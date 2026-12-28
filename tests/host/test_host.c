// SPDX-License-Identifier: CC0-1.0
/*
 * Runs the protocol code of the firmware on the computer, without a Pico. It sends the messages
 * that the Linux drivers dln2, i2c-dln2 and spi-dln2 send, and checks what those drivers check.
 */
#include <stdlib.h>
#include "tusb.h"
#include "pico/stdlib.h"
#include "pico/unique_id.h"
#include "i2c-bus.h"
#include "dln2.h"
#include "cdc-uart.h"
#include "pio-uart.h"
#include "onewire.h"
#include "pwm-out.h"
#include "logic/trigger.h"

#define CMD(module, id) (((module) << 8) | (id))
#define EP_OUT 0x09
#define EP_IN  0x89

static int failures;
#define CHECK(cond) do { if (!(cond)) { failures++; printf("  FAILED line %d: %s\n", __LINE__, #cond); } } while (0)

/* USB: remembers the transfer that the firmware asked for on each endpoint */
static uint8_t *out_buf, *in_buf;
static size_t out_len, in_len;
static uint8_t notification[16];
static size_t notification_len;
static bool notification_busy;

bool usbd_edpt_claim(uint8_t rhport, uint8_t ep)
{
    (void)rhport;
    CHECK(ep == USBD_CDC_0_EP_CMD);
    return !notification_busy;
}

bool usbd_edpt_xfer(uint8_t rhport, uint8_t ep, uint8_t *buf, uint16_t len)
{
    (void)rhport;
    if (ep == USBD_CDC_0_EP_CMD) {
        CHECK(!notification_busy);
        memcpy(notification, buf, len);
        notification_len = len;
        notification_busy = true;
    } else if (ep == EP_OUT) {
        out_buf = buf;
        out_len = len;
    } else {
        in_buf = buf;
        in_len = len;
    }
    return true;
}

/* SPI: MISO is joined to MOSI, with every bit inverted. I2C: a memory that answers at 0x50 */
static uint8_t wire[512];
static size_t wire_len;

spi_hw_t spi_host;
int spi_write_read_blocking(spi_inst_t *spi, const uint8_t *src, uint8_t *dst, size_t len)
{
    (void)spi;
    for (size_t i = 0; i < len; i++)
        dst[i] = ~src[i];
    return len;
}
int spi_read_blocking(spi_inst_t *spi, uint8_t repeated, uint8_t *dst, size_t len)
{
    (void)spi; (void)repeated;
    memset(dst, 0x5a, len);
    return len;
}
int spi_write_blocking(spi_inst_t *spi, const uint8_t *src, size_t len)
{
    (void)spi;
    memcpy(wire, src, len);
    wire_len = len;
    return len;
}
int i2c_read_timeout_us(i2c_inst_t *i2c, uint8_t addr, uint8_t *dst, size_t len, bool nostop, uint us)
{
    (void)i2c; (void)nostop; (void)us;
    if (addr != 0x50)
        return -1;
    for (size_t i = 0; i < len; i++)
        dst[i] = i;
    return len;
}
int i2c_write_timeout_us(i2c_inst_t *i2c, uint8_t addr, const uint8_t *src, size_t len, bool nostop, uint us)
{
    (void)i2c; (void)nostop; (void)us;
    if (addr != 0x50)
        return -1;
    memcpy(wire, src, len);
    wire_len = len;
    return len;
}
uint8_t i2c_bus_transfer(i2c_inst_t *i2c, uint8_t addr, const uint8_t *messages, size_t size, uint8_t *rx, uint32_t timeout_us)
{
    (void)timeout_us; (void)i2c;
    memcpy(wire, messages, size);
    wire_len = size;
    memset(rx, 0x5a, 256);
    return addr == 0x50 ? I2C_BUS_OK : I2C_BUS_NO_ADDRESS;
}
static bool pins[32];
void gpio_put(uint pin, bool value) { pins[pin] = value; }
void gpio_init(uint pin) { (void)pin; }
void gpio_set_dir(uint pin, bool out) { (void)pin; (void)out; }
void gpio_set_function(uint pin, int func) { (void)pin; (void)func; }
void pico_get_unique_board_id(pico_unique_board_id_t *id) { memset(id, 0, sizeof(*id)); }
bool dln2_handle_gpio(struct dln2_slot *slot) { return dln2_handle_onewire(slot); }
void gpio_set_pulls(uint pin, bool up, bool down) { (void)pin; (void)up; (void)down; }

/* 1-Wire: each bit comes back, and tests/sim has the devices */
static int onewire_bits[8], onewire_count;
static bool onewire_on;
void pwm_out_set(uint8_t pin, uint8_t divider, uint16_t count, uint16_t high, bool inverted)
{ (void)pin; (void)divider; (void)count; (void)high; (void)inverted; }
void pwm_out_hold(uint8_t pin, bool level) { (void)pin; (void)level; }
void pwm_out_release(uint8_t pin) { (void)pin; }
void onewire_start(uint8_t pin) { CHECK(pin == 11 && !onewire_on); onewire_on = true; onewire_count = 0; }
void onewire_stop(void) { CHECK(onewire_on); onewire_on = false; }
bool onewire_is_idle(void) { return !onewire_count; }
void onewire_reset(void) { CHECK(onewire_on); onewire_bits[0] = 0; onewire_bits[1] = 1; onewire_count = 2; }
bool onewire_put(bool bit)
{
    if (onewire_count == 4)
        return false;
    onewire_bits[onewire_count++] = bit;
    return true;
}
int onewire_get(void)
{
    if (!onewire_count)
        return -1;
    int bit = onewire_bits[0];
    memmove(onewire_bits, onewire_bits + 1, --onewire_count * sizeof(int));
    return bit;
}
bool dln2_handle_adc(struct dln2_slot *slot) { return dln2_response(slot, 0); }

/* Sends a message as the host does, and returns the size of the reply, or -1 if there was none */
static uint8_t reply[1024];

static int transfer(uint16_t handle, uint16_t id, const uint8_t *data, size_t len)
{
    uint8_t msg[1024];
    struct dln2_header hdr = { .size = sizeof(hdr) + len, .id = id, .echo = 7, .handle = handle };
    memcpy(msg, &hdr, sizeof(hdr));
    if (len)
        memcpy(msg + sizeof(hdr), data, len);

    in_len = 0;
    for (size_t sent = 0; sent < hdr.size && !in_len;) {
        size_t part = hdr.size - sent < out_len ? hdr.size - sent : out_len;
        memcpy(out_buf, msg + sent, part);
        sent += part;
        dln2_xfer_out(part);
    }
    if (!in_len)
        return -1;
    int size = in_len;
    memcpy(reply, in_buf, size);
    // A message that fills its last packet needs an empty one, or the host doesn't know that it ended
    in_buf = reply;
    dln2_xfer_in(size);
    bool empty = !in_buf;
    CHECK(empty == !(size % CFG_DLN2_BULK_ENPOINT_SIZE));
    if (empty)
        dln2_xfer_in(0);
    return size;
}

static uint16_t reply_u16(size_t offset) { return reply[offset] | reply[offset + 1] << 8; }
#define RESULT      reply_u16(8)
#define REPLY_SIZE  reply_u16(10)
#define REPLY_DATA  (reply + 12)

static void spi_message(uint8_t *msg, uint16_t len)
{
    msg[0] = 0;
    msg[1] = len;
    msg[2] = len >> 8;
    msg[3] = 0;
    for (size_t i = 0; i < len; i++)
        msg[4 + i] = i * 3;
}

static void test_spi(void)
{
    uint8_t msg[4 + 256];
    // Before it is on, the peripheral would never end
    spi_message(msg, 1);
    transfer(DLN2_HANDLE_SPI, CMD(DLN2_MODULE_SPI, 0x38), (uint8_t[]){ 0, 1 }, 2);
    for (uint id = 0x1a; id <= 0x1c; id++) {
        transfer(DLN2_HANDLE_SPI, CMD(DLN2_MODULE_SPI, id), msg, id == 0x1b ? 4 : 5);
        CHECK(RESULT == DLN2_RES_PIN_NOT_CONNECTED_TO_MODULE);
    }
    // As the driver does when it starts
    CHECK(transfer(DLN2_HANDLE_SPI, CMD(DLN2_MODULE_SPI, 0x44), (uint8_t[]){ 0 }, 1) == 12 && REPLY_SIZE == 4);
    transfer(DLN2_HANDLE_SPI, CMD(DLN2_MODULE_SPI, 0x38), (uint8_t[]){ 0, 0x0f }, 2);
    CHECK(RESULT == 0);
    transfer(DLN2_HANDLE_SPI, CMD(DLN2_MODULE_SPI, 0x11), (uint8_t[]){ 0 }, 1);
    CHECK(RESULT == 0);
    for (uint len = 1; len <= 256; len++) {
        spi_message(msg, len);
        int size = transfer(DLN2_HANDLE_SPI, CMD(DLN2_MODULE_SPI, 0x1a), msg, 4 + len);
        bool same = size == (int)(12 + len) && RESULT == 0 && REPLY_SIZE == len;
        for (uint i = 0; same && i < len; i++)
            same = REPLY_DATA[i] == (uint8_t)~msg[4 + i];
        if (!same) {
            printf("  SPI in both directions fails from %u bytes\n", len);
            CHECK(same);
            break;
        }
    }
    for (uint len = 1; len <= 256; len++) {
        spi_message(msg, len);
        wire_len = 0;
        transfer(DLN2_HANDLE_SPI, CMD(DLN2_MODULE_SPI, 0x1c), msg, 4 + len);
        bool same = RESULT == 0 && wire_len == len && !memcmp(wire, msg + 4, len);
        if (!same) {
            printf("  SPI write fails from %u bytes\n", len);
            CHECK(same);
            break;
        }
    }
    spi_message(msg, 256);
    CHECK(transfer(DLN2_HANDLE_SPI, CMD(DLN2_MODULE_SPI, 0x1b), msg, 4) == 12 + 256);
    CHECK(RESULT == 0 && REPLY_SIZE == 256 && REPLY_DATA[255] == 0x5a);

    // Linux waits 200 ms for 256 bytes, so the slowest clock has to leave some time
    uint32_t slowest;
    CHECK(transfer(DLN2_HANDLE_SPI, CMD(DLN2_MODULE_SPI, 0x45), (uint8_t[]){ 0 }, 1) == 14);
    memcpy(&slowest, reply + 10, 4);
    CHECK(slowest == 20000 && 256 * 8 * 1000 / slowest < 150);
    transfer(DLN2_HANDLE_SPI, CMD(DLN2_MODULE_SPI, 0x18), (uint8_t[]){ 0, 100, 0, 0, 0 }, 5);
    CHECK(spi_clock_hz() == slowest);
    // The nearest clock, but never a faster one
    for (uint32_t hz = slowest; hz <= 50000000; hz += hz / 1000 + 1) {
        uint8_t clock[] = { 0, hz, hz >> 8, hz >> 16, hz >> 24 };
        transfer(DLN2_HANDLE_SPI, CMD(DLN2_MODULE_SPI, 0x18), clock, 5);
        uint32_t real = spi_clock_hz();
        CHECK(real <= hz && (hz > 5000000 || real >= hz / 100 * 90));
        // The Linux driver enables it after that
        transfer(DLN2_HANDLE_SPI, CMD(DLN2_MODULE_SPI, 0x12), (uint8_t[]){ 0, 1 }, 2);
        transfer(DLN2_HANDLE_SPI, CMD(DLN2_MODULE_SPI, 0x11), (uint8_t[]){ 0 }, 1);
        CHECK(RESULT == 0 && spi_clock_hz() == real);
    }
}

// A message that says another size than the one that it has
static void test_sizes(void)
{
    for (uint size = 0; size <= 0xffff; size += size < 300 ? 1 : 999) {
        for (uint len = 0; len <= 64; len++) {
            struct dln2_header hdr = { .size = size, .id = CMD(0, 0x30), .handle = DLN2_HANDLE_CTRL };
            // It is right, or its rest comes later
            if (size == len || (len == 64 && size > 64 && size <= DLN2_BUF_SIZE))
                continue;
            memset(out_buf, 0, 64);
            memcpy(out_buf, &hdr, sizeof(hdr));
            in_len = 0;
            dln2_xfer_out(len);
            CHECK(in_len == 10 && in_buf[8] == DLN2_RES_INVALID_MESSAGE_SIZE && out_len == 64);
            if (!in_len)
                return;
            dln2_xfer_in(in_len);
        }
    }

    // The last packet is longer than the rest of the message
    struct dln2_header hdr = { .size = DLN2_BUF_SIZE, .id = CMD(0, 0x30), .handle = DLN2_HANDLE_CTRL };
    struct dln2_slot *slot = (struct dln2_slot *)out_buf;
    uint index = slot->index;
    memcpy(out_buf, &hdr, sizeof(hdr));
    dln2_xfer_out(64);
    CHECK(out_len == DLN2_BUF_SIZE - 64);
    memset(out_buf, 0xff, 256);
    in_len = 0;
    dln2_xfer_out(256);
    CHECK(slot->index == index && in_len == 10 && in_buf[8] == DLN2_RES_INVALID_MESSAGE_SIZE);
    dln2_xfer_in(in_len);
}

// A command is answered later, and the computer can leave before that
static void test_onewire(void)
{
    uint8_t msg[2 + 64] = { 0, 2 }, on = 1;
    size_t free_slots = 0;

    transfer(DLN2_HANDLE_GPIO, CMD(DLN2_MODULE_GPIO, 0x50), &on, 1);
    CHECK(RESULT == 0 && onewire_on);
    for (int i = 0; i < 64; i++)
        msg[2 + i] = i * 5;
    for (int again = 0; again < 40; again++) {
        CHECK(transfer(DLN2_HANDLE_GPIO, CMD(DLN2_MODULE_GPIO, 0x52), msg, sizeof(msg)) == -1);
        // Another one meanwhile is refused
        CHECK(transfer(DLN2_HANDLE_GPIO, CMD(DLN2_MODULE_GPIO, 0x51), NULL, 0) == 10 && RESULT != 0);
        while (!in_len || in_len == 10)
            dln2_onewire_task(), free_slots++;
        CHECK(in_len == 10 + 64 && !memcmp(in_buf + 10, msg + 2, 64) && free_slots < 100000);
        dln2_xfer_in(in_len);
    }
    CHECK(transfer(DLN2_HANDLE_GPIO, CMD(DLN2_MODULE_GPIO, 0x52), msg, sizeof(msg)) == -1);
    dln2_init(0, EP_OUT, EP_IN);
    CHECK(!onewire_on);
    in_len = 0;
    for (int i = 0; i < 1000; i++)
        dln2_onewire_task();
    CHECK(!in_len);
    transfer(DLN2_HANDLE_GPIO, CMD(DLN2_MODULE_GPIO, 0x51), NULL, 0);
    CHECK(RESULT != 0);
}

// Against the simplest way, with random samples, masks, stages and pieces
static void test_trigger(void)
{
    static uint8_t buffer[512] __attribute__((aligned(4)));

    srand(1);
    for (int again = 0; again < 20000; again++) {
        uint8_t bytes = 1 + rand() % 2;
        struct trigger trigger = { .stages = 1 + rand() % TRIGGER_STAGES }, slow;
        // Few different values, so that they are often right, and often only almost
        for (size_t i = 0; i < sizeof(buffer); i++)
            buffer[i] = rand() % 4 ? (uint8_t[]){ 0, 1, 0x80, 0xff }[rand() % 4] : rand();
        for (int i = 0; i < TRIGGER_STAGES; i++) {
            trigger.match[i].mask = (rand() % 3 ? 0xffff : rand()) & (bytes == 1 ? 0xff : 0xffff);
            trigger.match[i].value = (rand() % 2 ? buffer[rand() % 256] * 0x0101 : rand()) & trigger.match[i].mask;
        }
        slow = trigger;
        uint32_t start = rand() % 128 * bytes, expected = start;
        for (; expected < sizeof(buffer); expected += bytes) {
            uint16_t sample = buffer[expected] | (bytes == 2 ? buffer[expected + 1] << 8 : 0);
            if ((sample & slow.match[slow.stage].mask) == slow.match[slow.stage].value && ++slow.stage == slow.stages)
                break;
        }
        for (uint32_t from = start, to = start; to < sizeof(buffer); from = to) {
            to = from + rand() % 100 * bytes;
            to = to < sizeof(buffer) ? to : sizeof(buffer);
            uint32_t found = trigger_find(&trigger, buffer, bytes, from, to);
            if (found != to || to == sizeof(buffer)) {
                CHECK(found == expected);
                break;
            }
            CHECK(expected >= to);
        }
    }
}

static size_t i2c_message(uint8_t *msg, uint8_t addr, uint16_t len)
{
    memset(msg, 0, 9);
    msg[1] = addr;
    msg[7] = len;
    msg[8] = len >> 8;
    for (size_t i = 0; i < len; i++)
        msg[9 + i] = i * 5;
    return 9 + len;
}

static void test_i2c(void)
{
    uint8_t msg[9 + 256];
    for (uint len = 1; len <= 256; len++) {
        size_t size = i2c_message(msg, 0x50, len);
        wire_len = 0;
        transfer(DLN2_HANDLE_I2C, CMD(DLN2_MODULE_I2C, 0x06), msg, size);
        bool same = RESULT == 0 && wire_len == len && !memcmp(wire, msg + 9, len);
        if (!same) {
            printf("  I2C write fails from %u bytes\n", len);
            CHECK(same);
            break;
        }
    }
    i2c_message(msg, 0x50, 256);
    CHECK(transfer(DLN2_HANDLE_I2C, CMD(DLN2_MODULE_I2C, 0x07), msg, 9) == 12 + 256);
    CHECK(RESULT == 0 && REPLY_SIZE == 256 && REPLY_DATA[255] == 255);

    // More than what fits in a message, and more or less than what the message has
    i2c_message(msg, 0x50, 10);
    for (uint len = 257; len <= 0xffff; len += len < 300 ? 1 : 9999) {
        msg[7] = len;
        msg[8] = len >> 8;
        transfer(DLN2_HANDLE_I2C, CMD(DLN2_MODULE_I2C, 0x07), msg, 9);
        CHECK(RESULT == DLN2_RES_INVALID_BUFFER_SIZE);
    }
    for (uint len = 0; len <= 0xffff; len += len < 20 ? 1 : 9999) {
        msg[7] = len;
        msg[8] = len >> 8;
        wire_len = 0;
        transfer(DLN2_HANDLE_I2C, CMD(DLN2_MODULE_I2C, 0x06), msg, 9 + 10);
        CHECK(len == 10 ? RESULT == 0 && wire_len == 10 : RESULT == DLN2_RES_INVALID_BUFFER_SIZE && !wire_len);
    }

    // Nobody answers
    i2c_message(msg, 0x51, 1);
    transfer(DLN2_HANDLE_I2C, CMD(DLN2_MODULE_I2C, 0x07), msg, 9);
    CHECK(RESULT == DLN2_RES_I2C_MASTER_SENDING_ADDRESS_FAILED);
}

/* The commands of linux/pico-io */
static uint pico_i2c(const void *messages, size_t size)
{
    uint8_t msg[300] = { 0, 0x50 };
    memcpy(msg + 2, messages, size);
    wire_len = 0;
    transfer(DLN2_HANDLE_I2C, CMD(DLN2_MODULE_I2C, 0x41), msg, 2 + size);
    return RESULT;
}

static void test_pico_i2c(void)
{
    uint8_t port = 0, msg[300] = { 0 };
    #define FREQUENCY(hz) (transfer(DLN2_HANDLE_I2C, CMD(DLN2_MODULE_I2C, 0x40), \
                                    (uint8_t[]){ 0, (hz) & 255, (hz) >> 8 & 255, (hz) >> 16, 0 }, 5), RESULT)

    // Nothing works before it is enabled
    transfer(DLN2_HANDLE_I2C, CMD(DLN2_MODULE_I2C, 0x02), &port, 1);
    CHECK(FREQUENCY(400000) == DLN2_RES_INVALID_VALUE);
    CHECK(pico_i2c("\1\200", 2) == DLN2_RES_INVALID_VALUE);
    transfer(DLN2_HANDLE_I2C, CMD(DLN2_MODULE_I2C, 0x01), &port, 1);
    CHECK(RESULT == 0);

    CHECK(FREQUENCY(400000) == 0 && !memcmp(REPLY_DATA - 2, "\x80\x1a\x06\0", 4));
    CHECK(FREQUENCY(50000) == 0 && FREQUENCY(1000000) == 0);
    CHECK(FREQUENCY(49999) == DLN2_RES_INVALID_VALUE && FREQUENCY(1000001) == DLN2_RES_INVALID_VALUE);

    // The longest write, and then the longest read
    msg[1] = 1;
    memset(msg + 2, 0x33, 256);
    msg[258] = 0;
    msg[259] = 0x81;
    CHECK(pico_i2c(msg, 260) == 0 && wire_len == 260 && !memcmp(wire, msg, 260));
    CHECK(REPLY_DATA[-2] == 0 && REPLY_DATA[-1] == 0x5a && REPLY_DATA[254] == 0x5a);
    CHECK(transfer(DLN2_HANDLE_I2C, CMD(DLN2_MODULE_I2C, 0x41), "\0\x51\1\200", 4) == 11);
    CHECK(RESULT == 0 && REPLY_DATA[-2] == I2C_BUS_NO_ADDRESS);

    // Nothing, half a message, an empty one, one longer than the command, and too much to read
    CHECK(pico_i2c("", 0) == DLN2_RES_INVALID_VALUE);
    CHECK(pico_i2c("\1", 1) == DLN2_RES_INVALID_VALUE);
    CHECK(pico_i2c("\0\0", 2) == DLN2_RES_INVALID_VALUE);
    CHECK(pico_i2c("\0\200", 2) == DLN2_RES_INVALID_VALUE);
    CHECK(pico_i2c("\2\0x", 3) == DLN2_RES_INVALID_VALUE);
    CHECK(pico_i2c("\1\201", 2) == DLN2_RES_INVALID_VALUE);
    CHECK(pico_i2c("\0\201\1\200", 4) == DLN2_RES_INVALID_VALUE);
    CHECK(wire_len == 0);
}

/* Serial ports. The circuit sends `circuit`, and the host receives `host`. */
uart_inst_t fake_uarts[4] = { { 0 }, { 1 }, { 2 }, { 3 } };
static bool dtr[2];
static uint32_t circuit[4096];
static char host[4096], from_host[16], sent[16];
static size_t circuit_len, circuit_read, host_len, from_host_len, from_host_read, sent_len, tx_room;

bool tud_ready(void) { return true; }
bool tud_cdc_n_connected(uint8_t itf) { return dtr[itf]; }
void tud_cdc_n_get_line_coding(uint8_t itf, cdc_line_coding_t *c) { (void)itf; *c = (cdc_line_coding_t){ 115200, 0, 0, 8 }; }
uint32_t tud_cdc_n_read(uint8_t itf, void *buf, uint32_t len)
{
    if (itf || !len || from_host_read == from_host_len)
        return 0;
    *(char *)buf = from_host[from_host_read++];
    return 1;
}
uint32_t tud_cdc_n_write(uint8_t itf, const void *buf, uint32_t len)
{
    (void)itf;
    // With DTR low TinyUSB overwrites what does not fit, so asking for more is always a loss
    if (len > tx_room)
        len = tx_room;
    memcpy(host + host_len, buf, len);
    host_len += len;
    tx_room -= len;
    return len;
}
uint32_t tud_cdc_n_write_available(uint8_t itf) { (void)itf; return tx_room; }
uint32_t tud_cdc_n_write_flush(uint8_t itf) { (void)itf; return 0; }
bool tud_cdc_n_write_clear(uint8_t itf) { (void)itf; host_len = 0; tx_room = CFG_TUD_CDC_TX_BUFSIZE; return true; }
bool uart_is_readable(uart_inst_t *u) { return !u->number && circuit_read < circuit_len; }
bool uart_is_writable(uart_inst_t *u) { (void)u; return true; }
uint32_t uart_read_data(uart_inst_t *u) { (void)u; return circuit[circuit_read++]; }
uint uart_set_baudrate(uart_inst_t *u, uint baud) { (void)u; return baud; }
static bool in_break, sending;
void uart_set_break(uart_inst_t *u, bool on) { (void)u; in_break = on; }
bool uart_is_sending(uart_inst_t *u) { (void)u; return sending; }
uint32_t tud_cdc_n_available(uint8_t itf) { return itf ? 0 : from_host_len - from_host_read; }

// The timer that turns off the driver of RS-485
static repeating_timer_t *timer;
static repeating_timer_callback_t timer_callback;
static bool no_timers;
bool add_repeating_timer_us(int64_t us, repeating_timer_callback_t callback, void *data, repeating_timer_t *t)
{
    (void)us; (void)data;
    if (no_timers)
        return false;
    CHECK(!timer);
    timer = t;
    timer_callback = callback;
    return true;
}
static void timer_fires(void)
{
    if (timer && !timer_callback(timer))
        timer = NULL;
}
void uart_putc_raw(uart_inst_t *u, char c) { (void)u; CHECK(pins[UART0_DE_PIN] == CDC_UART_RS485); sent[sent_len++] = c; sending = true; }

// The emulator and the simulator use the ports of the PIO
void pio_uart_init(uint8_t p, uint8_t tx, uint8_t rx, uint32_t baud) { (void)p; (void)tx; (void)rx; (void)baud; CHECK(false); }
void pio_uart_set_format(uint8_t p, uint32_t b, uint8_t d, uint8_t s, uint8_t y) { (void)p; (void)b; (void)d; (void)s; (void)y; CHECK(false); }
bool pio_uart_is_readable(uint8_t p) { (void)p; CHECK(false); return false; }
uint32_t pio_uart_read_data(uint8_t p) { (void)p; CHECK(false); return 0; }
bool pio_uart_is_writable(uint8_t p) { (void)p; CHECK(false); return false; }
void pio_uart_write(uint8_t p, uint8_t byte) { (void)p; (void)byte; CHECK(false); }
void pio_uart_set_break(uint8_t p, bool on) { (void)p; (void)on; CHECK(false); }
void pio_uart_task(uint8_t p) { (void)p; CHECK(false); }
void sump_open(void) { CHECK(false); }
void sump_close(void) {}
void dln2_adc_disconnect(void) {}
void dln2_gpio_disconnect(void) {}
void tud_cdc_line_state_cb(uint8_t itf, bool dtr, bool rts);
void tud_cdc_send_break_cb(uint8_t itf, uint16_t duration_ms);

static void set_lines(bool on)
{
    dtr[0] = on;
    tud_cdc_line_state_cb(0, on, on);
}

static void circuit_sends(size_t len, char first)
{
    circuit_read = 0;
    circuit_len = len;
    for (size_t i = 0; i < len; i++)
        circuit[i] = (uint8_t)(first + i);
}

static void run(void)
{
    for (int i = 0; i < 200; i++)
        cdc_uart_task();
}

static void test_uart(void)
{
    // Nobody has opened the port, so its pins are not used
    tx_room = CFG_TUD_CDC_TX_BUFSIZE;
    circuit_sends(4, 'a');
    run();
    CHECK(host_len == 0);
    CHECK(!dln2_pin_is_requested(UART0_TX_PIN, DLN2_MODULE_UART));

    // Linux raises DTR and RTS to open the port. Some programs lower them immediately,
    // because they restart many boards. The port must still work.
    set_lines(true);
    set_lines(false);
    circuit_sends(5, 'k');
    memcpy(from_host, "hi", 2);
    from_host_len = 2;
    run();
    CHECK(host_len == 5 && !memcmp(host, "klmno", 5));
    CHECK(sent_len == 2 && !memcmp(sent, "hi", 2));

    // If the host does not read, what does not fit waits instead of being lost
    tx_room = 40;
    host_len = 0;
    circuit_sends(100, 0);
    run();
    CHECK(host_len == 40 && circuit_read == 40);
    tx_room = 100;
    run();
    CHECK(host_len == 100 && host[0] == 0 && host[99] == 99);

    // What arrived while the port was closed is not given to the next program
    host_len = 9;
    circuit_sends(3, 'x');
    set_lines(true);
    CHECK(host_len == 0);
    run();
    CHECK(host_len == 0);
    circuit_sends(3, 'p');
    run();
    CHECK(host_len == 3 && !memcmp(host, "pqr", 3));
}

static void test_uart_errors(void)
{
    // Every kind, and a byte with two. Each message tells one of each kind.
    const uint32_t arrives[] = {
        'a', 'b' | CDC_UART_FRAMING_ERROR, 'c' | CDC_UART_FRAMING_ERROR, 'd' | CDC_UART_PARITY_ERROR | CDC_UART_OVERRUN_ERROR,
        CDC_UART_BREAK_ERROR | CDC_UART_FRAMING_ERROR | CDC_UART_PARITY_ERROR, 'e',
    };
    const uint8_t first[] = { 0xa1, 0x20, 0, 0, 1, 0, 2, 0, 0x74, 0 }, second[] = { 0xa1, 0x20, 0, 0, 1, 0, 2, 0, 0x10, 0 };

    tx_room = CFG_TUD_CDC_TX_BUFSIZE;
    host_len = 0;
    memcpy(circuit, arrives, sizeof(arrives));
    circuit_read = 0;
    circuit_len = 6;
    notification_len = 0;
    run();
    CHECK(host_len == 5 && !memcmp(host, "abcde", 5));
    CHECK(notification_len == 10 && !memcmp(notification, first, 10));
    // It waits until the host reads the first one
    notification_busy = false;
    notification_len = 0;
    run();
    CHECK(notification_len == 10 && !memcmp(notification, second, 10));
    notification_busy = false;
    notification_len = 0;
    run();
    CHECK(notification_len == 0);

    // The errors of when the port was closed are not of the next program
    notification_busy = true;
    circuit[0] = 'x' | CDC_UART_FRAMING_ERROR;
    circuit_read = 0;
    circuit_len = 1;
    run();
    set_lines(false);
    set_lines(true);
    notification_busy = false;
    run();
    CHECK(notification_len == 0);
}

static void host_sends(const char *text)
{
    from_host_read = sent_len = 0;
    from_host_len = strlen(text);
    memcpy(from_host, text, from_host_len);
    run();
}

static void test_rs485(void)
{
    if (!CDC_UART_RS485) {
        CHECK(!dln2_pin_is_requested(UART0_DE_PIN, DLN2_MODULE_UART));
        return;
    }
    sending = false;
    timer_fires();
    CHECK(!pins[UART0_DE_PIN]);
    // GPIO can't take the pin
    CHECK(dln2_pin_request(UART0_DE_PIN, DLN2_MODULE_GPIO) == DLN2_RES_PIN_IN_USE);

    // The driver stays on until the last stop bit
    host_sends("one");
    CHECK(sent_len == 3 && pins[UART0_DE_PIN]);
    timer_fires();
    CHECK(pins[UART0_DE_PIN]);
    sending = false;
    timer_fires();
    CHECK(!pins[UART0_DE_PIN] && !timer);
    host_sends("two");
    CHECK(sent_len == 3 && pins[UART0_DE_PIN]);
    sending = false;
    timer_fires();
    CHECK(!pins[UART0_DE_PIN]);

    // Nothing is sent if nobody could turn the driver off, and it isn't lost
    no_timers = true;
    host_sends("wait");
    CHECK(sent_len == 0 && !pins[UART0_DE_PIN]);
    no_timers = false;
    run();
    CHECK(sent_len == 4);
    sending = false;
    timer_fires();

    // A break
    tud_cdc_send_break_cb(0, 0xffff);
    timer_fires();
    CHECK(in_break && pins[UART0_DE_PIN]);
    tud_cdc_send_break_cb(0, 0);
    timer_fires();
    CHECK(!in_break && !pins[UART0_DE_PIN]);
}

int main(void)
{
    struct { const char *name; void (*run)(void); } tests[] = {
        { "sizes", test_sizes }, { "spi", test_spi }, { "onewire", test_onewire }, { "trigger", test_trigger }, { "i2c", test_i2c }, { "pico-i2c", test_pico_i2c }, { "uart", test_uart },
        { "uart errors", test_uart_errors }, { "rs485", test_rs485 },
    };
    cdc_uart_init();
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        printf("%s\n", tests[i].name);
        dln2_init(0, EP_OUT, EP_IN);
        tests[i].run();
    }
    printf(failures ? "%d checks failed\n" : "all passed\n", failures);
    return failures != 0;
}
