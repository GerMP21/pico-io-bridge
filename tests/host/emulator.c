// SPDX-License-Identifier: CC0-1.0
/*
 * A Pico made of software. It runs this firmware with the real TinyUSB, and connects it to the USB
 * of Linux through vhci-hcd, so that the real drivers use it. See README.md.
 *
 * What is connected to it:
 *   I2C    a memory of 256 bytes at address 0x50, with one byte of register
 *   SPI    MISO joined to MOSI
 *   GPIO   GP3 joined to GP2
 *          GP7 is the output of a generator. When GP6 rises it sends 100 pulses at once, and when GP6 falls
 *          one that is so short that both of its edges arrive in the same interrupt.
 *   UART   RX joined to TX, in both ports. At some speeds everything arrives wrong: 300 baud with framing
 *          errors, 600 with parity errors, and 1200 with overruns.
 *   ADC    0.825 V, 1.65 V and 3.3 V in GP26, GP27 and GP28
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>

#include "tusb.h"
#include "device/dcd.h"
#include "pico/stdlib.h"
#include "pico/unique_id.h"
#include "dln2.h"
#include "cdc-uart.h"

static void die(const char *what)
{
    perror(what);
    exit(1);
}

/********************************************************************************************
 * USB/IP, as documented in Documentation/usb/usbip_protocol.rst
 */
enum { CMD_SUBMIT = 1, CMD_UNLINK = 2, RET_SUBMIT = 3, RET_UNLINK = 4 };

struct packet {
    uint32_t command, seqnum, devid, direction, ep;
    uint32_t u[5];          // submit: flags, length, start frame, packets, interval
    uint8_t setup[8];
} TU_ATTR_PACKED;
TU_VERIFY_STATIC(sizeof(struct packet) == 48, "wrong size");

struct urb {
    struct urb *next;
    uint32_t seqnum, len, done;
    uint8_t setup[8];
    uint8_t data[];
};

struct endpoint {
    struct urb *urbs;       // what the host asked for
    uint8_t *buf;           // what the firmware asked for
    uint16_t len, done;
    bool busy, stalled;
};

static int host;            // socket
static struct endpoint eps[16][2];
static bool setup_sent;     // the first request of endpoint 0 is being handled

static void transfer(bool out, void *buf, size_t len)
{
    for (uint8_t *p = buf; len;) {
        ssize_t n = out ? write(host, p, len) : read(host, p, len);
        if (n <= 0) {
            if (n < 0 && errno == EINTR)
                continue;
            fprintf(stderr, "disconnected\n");
            exit(0);
        }
        p += n;
        len -= n;
    }
}

static void give_back(struct endpoint *ep, bool in, int32_t status)
{
    struct urb *urb = ep->urbs;
    struct packet ret = { htonl(RET_SUBMIT), htonl(urb->seqnum), .u = { htonl(status), htonl(urb->done) } };

    ep->urbs = urb->next;
    transfer(true, &ret, sizeof(ret));
    if (in)
        transfer(true, urb->data, urb->done);
    free(urb);
}

static void receive(void)
{
    struct packet p;
    transfer(false, &p, sizeof(p));
    uint32_t seqnum = ntohl(p.seqnum);

    if (ntohl(p.command) == CMD_UNLINK) {
        uint32_t victim = ntohl(p.u[0]);
        struct packet ret = { htonl(RET_UNLINK), p.seqnum };
        for (int i = 0; i < 32; i++) {
            for (struct urb **u = &eps[i / 2][i % 2].urbs; *u; u = &(*u)->next) {
                if ((*u)->seqnum != victim)
                    continue;
                struct urb *gone = *u;
                *u = gone->next;
                free(gone);
                ret.u[0] = htonl(-ECONNRESET);
                if (i < 2)
                    setup_sent = false;
                break;
            }
        }
        transfer(true, &ret, sizeof(ret));
        return;
    }

    uint32_t len = ntohl(p.u[1]);
    bool in = ntohl(p.direction);
    uint32_t number = ntohl(p.ep) & 15;
    struct urb *urb = calloc(1, sizeof(*urb) + len);
    if (!urb)
        die("calloc");
    urb->seqnum = seqnum;
    urb->len = len;
    memcpy(urb->setup, p.setup, 8);
    if (!in)
        transfer(false, urb->data, len);
    // Every control request goes through one queue
    struct urb **last = &eps[number][number ? in : 0].urbs;
    while (*last)
        last = &(*last)->next;
    *last = urb;
}

/* Moves packets of 64 bytes, as the bus does. A transfer ends when it is full or with a short packet. */
static void move(uint8_t number, bool in)
{
    struct endpoint *ep = &eps[number][in];

    while (ep->urbs && ep->busy) {
        struct urb *urb = ep->urbs;
        uint32_t urb_left = urb->len - urb->done;
        uint32_t left = ep->len - ep->done;
        uint32_t packet = TU_MIN(64, in ? left : urb_left);

        if (packet > (in ? urb_left : left)) {
            fprintf(stderr, "babble on endpoint %u\n", number);
            packet = in ? urb_left : left;
        }
        if (in)
            memcpy(urb->data + urb->done, ep->buf + ep->done, packet);
        else
            memcpy(ep->buf + ep->done, urb->data + urb->done, packet);
        urb->done += packet;
        ep->done += packet;

        if (ep->done == ep->len || packet < 64) {
            ep->busy = false;
            dcd_event_xfer_complete(0, number | (in ? 0x80 : 0), ep->done, XFER_RESULT_SUCCESS, true);
        }
        if (urb->done == urb->len || (in && packet < 64))
            give_back(ep, in, 0);
    }
}

static void move_control(void)
{
    struct endpoint *queue = &eps[0][0];
    struct urb *urb = queue->urbs;

    if (!urb)
        return;
    if (!setup_sent) {
        setup_sent = true;
        eps[0][0].busy = eps[0][1].busy = false;
        dcd_event_setup_received(0, urb->setup, true);
        return;
    }
    bool request_in = urb->setup[0] & 0x80;
    for (int in = 0; in < 2; in++) {
        struct endpoint *ep = &eps[0][in];
        if (ep->stalled) {
            ep->stalled = false;
            eps[0][!in].stalled = false;
            setup_sent = false;
            urb->done = 0;
            give_back(queue, false, -EPIPE);
            return;
        }
        if (!ep->busy)
            continue;
        ep->busy = false;
        if (ep->len) {
            uint16_t len = TU_MIN(ep->len, urb->len - urb->done);
            if (in)
                memcpy(urb->data + urb->done, ep->buf, len);
            else
                memcpy(ep->buf, urb->data + urb->done, len);
            urb->done += len;
            dcd_event_xfer_complete(0, in ? 0x80 : 0, len, XFER_RESULT_SUCCESS, true);
        } else {
            dcd_event_xfer_complete(0, in ? 0x80 : 0, 0, XFER_RESULT_SUCCESS, true);
            // The status goes in the other direction
            if (in != request_in || !urb->len) {
                setup_sent = false;
                give_back(queue, request_in, 0);
                return;
            }
        }
    }
}

/* The controller, for TinyUSB */
void dcd_init(uint8_t rhport) { (void)rhport; }
void dcd_int_enable(uint8_t rhport) { (void)rhport; }
void dcd_int_disable(uint8_t rhport) { (void)rhport; }
void dcd_set_address(uint8_t rhport, uint8_t address) { (void)address; dcd_edpt_xfer(rhport, 0x80, NULL, 0); }
void dcd_remote_wakeup(uint8_t rhport) { (void)rhport; }
bool dcd_edpt_open(uint8_t rhport, tusb_desc_endpoint_t const *desc) { (void)rhport; (void)desc; return true; }
void dcd_edpt_close_all(uint8_t rhport) { (void)rhport; }
bool dcd_edpt_xfer(uint8_t rhport, uint8_t address, uint8_t *buffer, uint16_t len)
{
    (void)rhport;
    struct endpoint *ep = &eps[address & 15][address >> 7];
    ep->buf = buffer;
    ep->len = len;
    ep->done = 0;
    ep->busy = true;
    return true;
}
void dcd_edpt_stall(uint8_t rhport, uint8_t address) { (void)rhport; eps[address & 15][address >> 7].stalled = true; }
void dcd_edpt_clear_stall(uint8_t rhport, uint8_t address) { (void)rhport; eps[address & 15][address >> 7].stalled = false; }

/********************************************************************************************
 * The circuit
 */
static struct { bool out, value; uint32_t irqs; } pins[32];
static gpio_irq_callback_t gpio_callback;

bool gpio_get(uint pin)
{
    if (pin == 3 && !pins[3].out)
        pin = 2;
    return pins[pin].out && pins[pin].value;    // the pull down decides if nobody drives it
}
bool gpio_get_out_level(uint pin) { return pins[pin].value; }
bool gpio_get_dir(uint pin) { return pins[pin].out; }
static void change_pin(uint pin, bool out, bool value)
{
    bool before = gpio_get(3);
    bool trigger = pins[6].out && pins[6].value;
    pins[pin].out = out;
    pins[pin].value = value;
    if (pins[7].irqs) {
        if (pin == 6 && !trigger && out && value) {
            for (int i = 0; i < 200; i++)
                gpio_callback(7, i % 2 ? GPIO_IRQ_EDGE_FALL : GPIO_IRQ_EDGE_RISE);
        } else if (pin == 6 && trigger) {
            gpio_callback(7, GPIO_IRQ_EDGE_FALL | GPIO_IRQ_EDGE_RISE);
        }
    }
    uint32_t edge = gpio_get(3) ? GPIO_IRQ_EDGE_RISE : GPIO_IRQ_EDGE_FALL;
    if (gpio_get(3) != before && (pins[3].irqs & edge))
        gpio_callback(3, edge);
}
void gpio_put(uint pin, bool value) { change_pin(pin, pins[pin].out, value); }
void gpio_set_dir(uint pin, bool out) { change_pin(pin, out, pins[pin].value); }
void gpio_init(uint pin) { change_pin(pin, false, false); }
void gpio_deinit(uint pin) { change_pin(pin, false, false); }
void gpio_pull_down(uint pin) { (void)pin; }
void gpio_set_function(uint pin, int func) { (void)pin; (void)func; }
enum gpio_function gpio_get_function(uint pin) { (void)pin; return GPIO_FUNC_XIP; }
void gpio_set_irq_callback(gpio_irq_callback_t callback) { gpio_callback = callback; }
void gpio_set_irq_enabled(uint pin, uint32_t events, bool enabled)
{
    pins[pin].irqs = enabled ? pins[pin].irqs | events : pins[pin].irqs & ~events;
}

static uint adc_input;
void adc_init(void) {}
void adc_gpio_init(uint pin) { (void)pin; }
void adc_select_input(uint input) { adc_input = input; }
uint16_t adc_read(void) { return (uint16_t[]){ 1024, 2048, 4095 }[adc_input % 3]; }
bool add_repeating_timer_us(int64_t us, repeating_timer_callback_t callback, void *data, repeating_timer_t *timer)
{
    (void)us; (void)callback; (void)data; (void)timer;
    return true;
}
bool cancel_repeating_timer(repeating_timer_t *timer) { (void)timer; return true; }

static uint8_t memory[256], memory_register;
int i2c_write_timeout_us(i2c_inst_t *i2c, uint8_t addr, const uint8_t *src, size_t len, bool nostop, uint us)
{
    (void)i2c; (void)nostop; (void)us;
    if (addr != 0x50)
        return -1;
    if (len)
        memory_register = src[0];
    for (size_t i = 1; i < len; i++)
        memory[memory_register++] = src[i];
    return len;
}
int i2c_read_timeout_us(i2c_inst_t *i2c, uint8_t addr, uint8_t *dst, size_t len, bool nostop, uint us)
{
    (void)i2c; (void)nostop; (void)us;
    if (addr != 0x50)
        return -1;
    for (size_t i = 0; i < len; i++)
        dst[i] = memory[memory_register++];
    return len;
}

int spi_write_read_blocking(spi_inst_t *spi, const uint8_t *src, uint8_t *dst, size_t len)
{
    (void)spi;
    memmove(dst, src, len);
    return len;
}
int spi_read_blocking(spi_inst_t *spi, uint8_t repeated, uint8_t *dst, size_t len)
{
    (void)spi;
    memset(dst, repeated, len);
    return len;
}
int spi_write_blocking(spi_inst_t *spi, const uint8_t *src, size_t len) { (void)spi; (void)src; return len; }

uart_inst_t fake_uarts[2] = { { 0 }, { 1 } };
static struct { uint32_t data[32]; uint read, written, baud; } fifos[2];
bool uart_is_readable(uart_inst_t *u) { return fifos[u->number].read != fifos[u->number].written; }
bool uart_is_writable(uart_inst_t *u) { return fifos[u->number].written - fifos[u->number].read < 32; }
uint32_t uart_read_data(uart_inst_t *u) { return fifos[u->number].data[fifos[u->number].read++ % 32]; }
static void uart_arrives(uart_inst_t *u, uint32_t data) { fifos[u->number].data[fifos[u->number].written++ % 32] = data; }
void uart_putc_raw(uart_inst_t *u, char c)
{
    uint baud = fifos[u->number].baud;
    uart_arrives(u, (uint8_t)c | (baud == 300 ? CDC_UART_FRAMING_ERROR : baud == 600 ? CDC_UART_PARITY_ERROR :
                                  baud == 1200 ? CDC_UART_OVERRUN_ERROR : 0));
}
void uart_set_break(uart_inst_t *u, bool on)
{
    if (on)
        uart_arrives(u, CDC_UART_BREAK_ERROR | CDC_UART_FRAMING_ERROR);
}
uint uart_set_baudrate(uart_inst_t *u, uint baud) { return fifos[u->number].baud = baud; }
bool uart_is_sending(uart_inst_t *u) { (void)u; return false; }

void pico_get_unique_board_id(pico_unique_board_id_t *id) { memcpy(id->id, "\xe6\x61\x00\x00\x00\x00\x00\x01", 8); }
void pico_get_unique_board_id_string(char *id, uint len) { snprintf(id, len, "E661000000000001"); }

/********************************************************************************************/
int main(void)
{
    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets))
        die("socketpair");
    host = sockets[0];

    // The same as main.c
    dln2_pin_set_available(~((1u << 29) | (1 << 24) | (1 << 23)));
    cdc_uart_init();
    dln2_gpio_init();
    tusb_init();
    dcd_event_bus_reset(0, TUSB_SPEED_FULL, true);

    const char *path = "/sys/devices/platform/vhci_hcd.0/attach";
    int attach = open(path, O_WRONLY);
    if (attach < 0)
        die(path);
    // Port, socket, device and speed, which is USB_SPEED_FULL
    if (dprintf(attach, "0 %d 1 2", sockets[1]) < 0)
        die("attach");
    close(attach);
    close(sockets[1]);

    for (;;) {
        struct pollfd wait = { .fd = host, .events = POLLIN };
        if (poll(&wait, 1, 1) > 0)
            receive();
        for (int i = 0; i < 8; i++) {
            move_control();
            for (int ep = 1; ep < 16; ep++) {
                move(ep, false);
                move(ep, true);
            }
            tud_task();
            dln2_gpio_task();
            cdc_uart_task();
        }
    }
}
