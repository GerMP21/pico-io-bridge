// SPDX-License-Identifier: CC0-1.0
/*
 * A Pico made of software. It runs this firmware with the real TinyUSB, and connects it to the USB
 * of Linux through vhci-hcd, so that the real drivers use it. See README.md.
 *
 * What is connected to it:
 *   I2C    a memory of 256 bytes at address 0x50, with one byte of register
 *          In the second bus there is another one, at the same address
 *   SPI    MISO joined to MOSI in the first chip. The others also invert the bits of their number: 0x01 in the
 *          second one, 0x02 in the third, and 0x03 in the last. With none or several selected, all ones.
 *   GPIO   GP3 joined to GP2
 *          GP7 is the output of a generator. When GP6 rises it sends 100 pulses at once, and when GP6 falls
 *          one that is so short that both of its edges arrive in the same interrupt.
 *          GP13 is another generator, which sends 1500 pulses at once when GP12 rises, more than what the board keeps.
 *          GP21 changes every 2 ms
 *          The board also announces a change in GP22 every 100 ms, which nobody asked for. Linux must ignore it.
 *   1-Wire two thermometers DS18B20, with 21.5 °C and -10.125 °C
 *   PWM    it says what it is in the error output
 *   UART   RX joined to TX, in the four ports. At some speeds everything arrives wrong: 300 baud with framing
 *          errors, 600 with parity errors, and 1200 with overruns.
 *   ADC    0.825 V, 1.65 V and 3.3 V in GP26, GP27 and GP28
 */
#include <time.h>
#include "tusb.h"
#include "usbip.h"
#include "pico/stdlib.h"
#include "pico/unique_id.h"
#include "i2c-bus.h"
#include "dln2.h"
#include "cdc-uart.h"
#include "pio-uart.h"
#include "adc-stream.h"
#include "onewire.h"
#include "pwm-out.h"
#include "logic/capture.h"
#include "logic/sump.h"

/********************************************************************************************
 * The circuit
 */
static struct { bool out, value, up; uint32_t irqs; } pins[32];
static gpio_irq_callback_t gpio_callback;

bool gpio_get(uint pin)
{
    uint other = pin == 2 ? 3 : pin == 3 ? 2 : pin;

    if (pins[pin].out)
        return pins[pin].value;
    if (pins[other].out)
        return pins[other].value;
    return pins[pin].up || pins[other].up;      // nobody drives it, so a resistor decides
}
uint32_t gpio_get_all(void)
{
    uint32_t all = 0;
    for (uint pin = 0; pin < 30; pin++)
        all |= (uint32_t)gpio_get(pin) << pin;
    return all;
}
bool gpio_get_out_level(uint pin) { return pins[pin].value; }
bool gpio_get_dir(uint pin) { return pins[pin].out; }
static void interrupt(uint pin, uint32_t edges)
{
    if (pins[pin].irqs & edges)
        gpio_callback(pin, pins[pin].irqs & edges);
}
static void change_pin_and_pull(uint pin, bool out, bool value, bool up)
{
    bool before = gpio_get(3);
    bool trigger = pins[6].out && pins[6].value, flood = pins[12].out && pins[12].value;
    pins[pin].out = out;
    pins[pin].value = value;
    pins[pin].up = up;
    if (pin == 6 && !trigger && out && value) {
        for (int i = 0; i < 200; i++)
            interrupt(7, i % 2 ? GPIO_IRQ_EDGE_FALL : GPIO_IRQ_EDGE_RISE);
    } else if (pin == 6 && trigger) {
        interrupt(7, GPIO_IRQ_EDGE_FALL | GPIO_IRQ_EDGE_RISE);
    }
    if (pin == 12 && !flood && out && value) {
        for (int i = 0; i < 3000; i++)
            interrupt(13, i % 2 ? GPIO_IRQ_EDGE_FALL : GPIO_IRQ_EDGE_RISE);
    }
    uint32_t edge = gpio_get(3) ? GPIO_IRQ_EDGE_RISE : GPIO_IRQ_EDGE_FALL;
    if (gpio_get(3) != before)
        interrupt(3, edge);
}
static void change_pin(uint pin, bool out, bool value) { change_pin_and_pull(pin, out, value, pins[pin].up); }
void gpio_put(uint pin, bool value) { change_pin(pin, pins[pin].out, value); }
void gpio_set_dir(uint pin, bool out) { change_pin(pin, out, pins[pin].value); }
void gpio_init(uint pin) { change_pin(pin, false, false); }
void gpio_deinit(uint pin) { change_pin(pin, false, false); }
void gpio_set_pulls(uint pin, bool up, bool down)
{
    (void)down;
    change_pin_and_pull(pin, pins[pin].out, pins[pin].value, up);
}
void gpio_pull_down(uint pin) { gpio_set_pulls(pin, false, true); }
void gpio_put_masked(uint32_t mask, uint32_t values)
{
    for (uint pin = 0; pin < 30; pin++) {
        if (mask >> pin & 1)
            gpio_put(pin, values >> pin & 1);
    }
}
uint32_t time_us_32(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec * 1000000ull + now.tv_nsec / 1000;
}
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
// The last two are 5 V and 27 °C
uint16_t adc_read(void) { return (uint16_t[]){ 1024, 2048, 4095, 2069, 876 }[adc_input % 5]; }
bool add_repeating_timer_us(int64_t us, repeating_timer_callback_t callback, void *data, repeating_timer_t *timer)
{
    (void)us; (void)callback; (void)data; (void)timer;
    return true;
}
bool cancel_repeating_timer(repeating_timer_t *timer) { (void)timer; return true; }

// A recording has the number of the input in the highest 3 bits, and the lowest 9 count
static uint32_t stream_inputs, stream_cycles;
static uint64_t stream_start;
static uint64_t now_us(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec * 1000000ull + now.tv_nsec / 1000;
}
void adc_stream_start(uint8_t inputs, uint32_t cycles)
{
    stream_inputs = inputs;
    stream_cycles = cycles;
    stream_start = now_us();
    fprintf(stderr, "ADC inputs %x, %u cycles\n", inputs, cycles);
}
void adc_stream_stop(void) { fprintf(stderr, "ADC stops\n"); }
uint32_t adc_stream_count(void) { return (now_us() - stream_start) * 48 / stream_cycles; }
uint16_t adc_stream_sample(uint32_t number)
{
    uint32_t count = __builtin_popcount(stream_inputs), inputs = stream_inputs;
    for (uint32_t i = 0; i < number % count; i++)
        inputs &= inputs - 1;
    return __builtin_ctz(inputs) << 9 | (number / count & 511);
}

static uint8_t memories[2][256], registers[2];
int i2c_write_timeout_us(i2c_inst_t *i2c, uint8_t addr, const uint8_t *src, size_t len, bool nostop, uint us)
{
    int bus = i2c == i2c1;
    (void)nostop; (void)us;
    if (addr != 0x50)
        return -1;
    if (len)
        registers[bus] = src[0];
    for (size_t i = 1; i < len; i++)
        memories[bus][registers[bus]++] = src[i];
    return len;
}
int i2c_read_timeout_us(i2c_inst_t *i2c, uint8_t addr, uint8_t *dst, size_t len, bool nostop, uint us)
{
    int bus = i2c == i2c1;
    (void)nostop; (void)us;
    if (addr != 0x50)
        return -1;
    for (size_t i = 0; i < len; i++)
        dst[i] = memories[bus][registers[bus]++];
    return len;
}

// 0x51 refuses data, 0x52 holds the bus, 0x53 takes a long time, and in 0x54 another master
// always wins. The memory counts these in its last byte
uint8_t i2c_bus_transfer(i2c_inst_t *i2c, uint8_t addr, const uint8_t *messages, size_t size, uint8_t *rx, uint32_t timeout_us)
{
    (void)timeout_us;
    if (addr == 0x51)
        return I2C_BUS_NO_DATA;
    if (addr == 0x52)
        return I2C_BUS_TIMEOUT;
    if (addr == 0x53)
        usleep(100000);
    if (addr == 0x54) {
        memories[i2c == i2c1][255]++;
        return I2C_BUS_ARBITRATION;
    }
    if (addr != 0x50)
        return I2C_BUS_NO_ADDRESS;
    for (const uint8_t *msg = messages; msg < messages + size;) {
        size_t len = (msg[0] | msg[1] << 8) & ~I2C_BUS_READ;
        if (msg[1] & 0x80) {
            i2c_read_timeout_us(i2c, addr, rx, len, false, 0);
            rx += len;
            msg += 2;
        } else {
            i2c_write_timeout_us(i2c, addr, msg + 2, len, false, 0);
            msg += 2 + len;
        }
    }
    return I2C_BUS_OK;
}

// A transfer takes its time, because Linux doesn't wait forever
spi_hw_t spi_host;
static void spi_wait(size_t len) { usleep(len * 8 * 1000000ull / spi_clock_hz()); }
int spi_write_read_blocking(spi_inst_t *spi, const uint8_t *src, uint8_t *dst, size_t len)
{
    (void)spi;
    spi_wait(len);
    int selected = -1, count = 0;
    for (int cs = 0; cs < 4; cs++) {
        uint pin = (uint[]){ 17, 20, 21, 22 }[cs];
        if (pins[pin].out && !pins[pin].value)
            selected = cs, count++;
    }
    for (size_t i = 0; i < len; i++)
        dst[i] = count == 1 ? src[i] ^ selected : 0xff;
    return len;
}
int spi_read_blocking(spi_inst_t *spi, uint8_t repeated, uint8_t *dst, size_t len)
{
    (void)spi;
    spi_wait(len);
    memset(dst, repeated, len);
    return len;
}
int spi_write_blocking(spi_inst_t *spi, const uint8_t *src, size_t len) { (void)spi; (void)src; spi_wait(len); return len; }

// Each thermometer sends or receives a bit at a time. The line is low if any of them says so.
struct thermometer {
    uint8_t number[8], memory[9];
    int16_t sixteenths;
    enum { QUIET, COMMAND, SEARCHED, MATCHED, NUMBER, FUNCTION, READ } state;
    uint8_t command;
    uint bit;
};
static struct thermometer thermometers[] = {
    { .number = { 0x28, 1, 2, 3, 4, 5, 6 }, .sixteenths = 21.5 * 16 },
    { .number = { 0x28, 0xff, 0x64, 1, 2, 3, 4 }, .sixteenths = -10.125 * 16 },
};
static uint8_t crc8(const uint8_t *from, uint len)
{
    uint8_t crc = 0;
    for (uint i = 0; i < len * 8; i++)
        crc = (crc >> 1) ^ (((crc ^ from[i / 8] >> (i % 8)) & 1) ? 0x8c : 0);
    return crc;
}
static bool bit_of(const uint8_t *from, uint n) { return from[n / 8] >> (n % 8) & 1; }
// What it sends in this bit. To receive one is to send a 1.
static bool thermometer_sends(struct thermometer *t)
{
    switch (t->state) {
    case SEARCHED:  return t->bit % 3 == 2 || bit_of(t->number, t->bit / 3) ^ (t->bit % 3);
    case NUMBER:    return bit_of(t->number, t->bit);
    case READ:      return bit_of(t->memory, t->bit);
    default:        return true;
    }
}
static void thermometer_ends_bit(struct thermometer *t, bool line)
{
    uint bit = t->bit++;
    switch (t->state) {
    case COMMAND:
    case FUNCTION:
        t->command = t->command >> 1 | line << 7;
        if (bit < 7)
            break;
        t->bit = 0;
        if (t->state == COMMAND) {
            t->state = t->command == 0xf0 ? SEARCHED : t->command == 0x55 ? MATCHED : t->command == 0x33 ? NUMBER :
                       t->command == 0xcc ? FUNCTION : QUIET;
        } else {
            if (t->command == 0x44) {
                memcpy(t->memory, &t->sixteenths, 2);
                t->memory[8] = crc8(t->memory, 8);
            }
            t->state = t->command == 0xbe ? READ : QUIET;
        }
        break;
    case SEARCHED:
        if ((bit % 3 == 2 && line != bit_of(t->number, bit / 3)) || bit == 191)
            t->state = QUIET;
        break;
    case MATCHED:
        if (line != bit_of(t->number, bit))
            t->state = QUIET;
        else if (bit == 63)
            t->state = FUNCTION, t->bit = 0;
        break;
    case NUMBER:
        if (bit == 63)
            t->state = QUIET;
        break;
    case READ:
        if (bit == 71)
            t->state = QUIET;
        break;
    case QUIET:
        break;
    }
}
static int onewire_bits[4], onewire_count;
void onewire_start(uint8_t pin)
{
    (void)pin;
    for (uint i = 0; i < 2; i++) {
        struct thermometer *t = &thermometers[i];
        t->number[7] = crc8(t->number, 7);
        // 85 °C until it measures, as the real one, with 12 bits
        memcpy(t->memory, (uint8_t[]){ 0x50, 0x05, 0x4b, 0x46, 0x7f, 0xff, 0x0c, 0x10 }, 8);
        t->memory[8] = crc8(t->memory, 8);
    }
    onewire_count = 0;
    fprintf(stderr, "1-Wire on\n");
}
void onewire_stop(void) { fprintf(stderr, "1-Wire off\n"); }
bool onewire_is_idle(void) { return !onewire_count; }
void onewire_reset(void)
{
    fprintf(stderr, "1-Wire reset\n");
    for (uint i = 0; i < 2; i++)
        thermometers[i].state = COMMAND, thermometers[i].bit = 0;
    onewire_bits[0] = 0;
    onewire_bits[1] = 1;
    onewire_count = 2;
}
bool onewire_put(bool bit)
{
    if (onewire_count == 4)
        return false;
    for (uint i = 0; i < 2; i++)
        bit &= thermometer_sends(&thermometers[i]);
    for (uint i = 0; i < 2; i++)
        thermometer_ends_bit(&thermometers[i], bit);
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

void pwm_out_set(uint8_t pin, uint8_t divider, uint16_t count, uint16_t high, bool inverted)
{
    fprintf(stderr, "PWM GP%u %u ns of %u%s\n", pin, high * divider * 10, count * divider * 10, inverted ? " inverted" : "");
}
void pwm_out_hold(uint8_t pin, bool level) { fprintf(stderr, "PWM GP%u stays %s\n", pin, level ? "high" : "low"); }
void pwm_out_release(uint8_t pin) { fprintf(stderr, "PWM GP%u free\n", pin); }

uart_inst_t fake_uarts[4] = { { 0 }, { 1 }, { 2 }, { 3 } };
static struct { uint32_t data[32]; uint read, written, baud; } fifos[4];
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

// The ports of the PIO are the same
void pio_uart_init(uint8_t p, uint8_t tx, uint8_t rx, uint32_t baud) { (void)tx; (void)rx; pio_uart_set_format(p, baud, 8, 1, 0); }
void pio_uart_set_format(uint8_t p, uint32_t baud, uint8_t data, uint8_t stop, uint8_t parity)
{
    (void)data; (void)stop; (void)parity;
    uart_set_baudrate(&fake_uarts[2 + p], baud);
}
bool pio_uart_is_readable(uint8_t p) { return uart_is_readable(&fake_uarts[2 + p]); }
uint32_t pio_uart_read_data(uint8_t p) { return uart_read_data(&fake_uarts[2 + p]); }
bool pio_uart_is_writable(uint8_t p) { return uart_is_writable(&fake_uarts[2 + p]); }
void pio_uart_write(uint8_t p, uint8_t byte) { uart_putc_raw(&fake_uarts[2 + p], byte); }
void pio_uart_set_break(uint8_t p, bool on) { uart_set_break(&fake_uarts[2 + p], on); }
void pio_uart_task(uint8_t p) { (void)p; }

void pico_get_unique_board_id(pico_unique_board_id_t *id) { memcpy(id->id, "\xe6\x61\x00\x00\x00\x00\x00\x01", 8); }
void pico_get_unique_board_id_string(char *id, uint len) { snprintf(id, len, "E661000000000001"); }

// The pins of the logic analyzer count: GP0 changes in every sample, GP1 every 2, GP2 every 4, and so on.
// At 50 kHz it loses samples.
static uint8_t captured[CAPTURE_BYTES] __attribute__((aligned(4)));
static enum capture_state capture;
bool capture_start(uint8_t base, uint8_t sample_bytes, uint32_t divider, uint32_t count)
{
    if (!divider || divider > CAPTURE_MAX_DIVIDER || !count || count > CAPTURE_BYTES || count % 4)
        return false;
    for (uint32_t i = 0; i < count / sample_bytes; i++) {
        uint16_t value = i >> base;
        memcpy(captured + i * sample_bytes, &value, sample_bytes);
    }
    capture = divider == CAPTURE_CLOCK_HZ / 50000 ? CAPTURE_FAILED : CAPTURE_DONE;
    return true;
}
enum capture_state capture_get_state(void) { return capture; }
void capture_stop(void) { capture = CAPTURE_IDLE; }
const uint8_t *capture_data(uint32_t offset) { return captured + offset; }
// What comes after the first CAPTURE_BYTES isn't looked at, so the trigger never comes
bool capture_start_triggered(uint8_t base, uint8_t sample_bytes, uint32_t divider, uint32_t count,
                             const struct trigger *trigger, uint32_t before)
{
    struct trigger looking = *trigger;
    if ((uint64_t)divider * (4 / sample_bytes) < CAPTURE_TRIGGER_WORD_CYCLES || !capture_start(base, sample_bytes, divider, CAPTURE_BYTES))
        return false;
    uint32_t at = trigger_find(&looking, captured, sample_bytes, before, CAPTURE_BYTES);
    if (at == CAPTURE_BYTES) {
        capture = CAPTURE_RUNNING;
        return true;
    }
    for (uint32_t i = 0; i < count / sample_bytes; i++) {
        uint16_t value = ((at - before) / sample_bytes + i) >> base;
        memcpy(captured + i * sample_bytes, &value, sample_bytes);
    }
    return true;
}

/********************************************************************************************/
// What changes by itself
static void change_inputs(void)
{
    static uint32_t last_21, last_22;
    static bool level_21, level_22;
    uint32_t now = time_us_32();

    if (now - last_21 >= 2000) {
        last_21 = now;
        level_21 = !level_21;
        interrupt(21, level_21 ? GPIO_IRQ_EDGE_RISE : GPIO_IRQ_EDGE_FALL);
    }
    if (now - last_22 >= 100000) {
        last_22 = now;
        level_22 = !level_22;
        gpio_callback(22, level_22 ? GPIO_IRQ_EDGE_RISE : GPIO_IRQ_EDGE_FALL);
    }
}

int main(void)
{
    // The same as main.c
    dln2_pin_set_available(~((1u << 29) | (1 << 24) | (1 << 23)));
    cdc_uart_init();
    dln2_gpio_init();
    usbip_connect();

    for (;;) {
        usbip_wait();
        change_inputs();
        for (int i = 0; i < 64; i++) {
            usbip_move();
            tud_task();
            dln2_gpio_task();
            dln2_onewire_task();
            dln2_adc_task();
            cdc_uart_task();
            sump_task();
        }
    }
}
