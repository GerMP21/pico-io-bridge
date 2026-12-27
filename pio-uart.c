// SPDX-License-Identifier: CC0-1.0
#include <hardware/clocks.h>
#include <hardware/gpio.h>
#include <hardware/irq.h>
#include <hardware/pio.h>
#include <hardware/uart.h>

#include "cdc-uart.h"
#include "pio-uart.h"

// The logic analyzer uses the other one
#define PIO pio1
#define PIO_IRQ PIO1_IRQ_0

#define CYCLES_PER_BIT 16

#define TX_SM(port) (2 * (port))
#define RX_SM(port) (2 * (port) + 1)

// Each word has the number of bits minus 1, and then the bits: start, data, parity, and the first stop bit if
// there are two. The program adds the last stop bit, which also takes the time of the first two instructions.
enum { TX_PULL, TX_COUNT, TX_BIT, TX_NEXT, TX_STOP, TX_LENGTH };
static const uint16_t tx_instructions[TX_LENGTH] = {
    [TX_PULL]   = 0x80a0,                       // pull block
    [TX_COUNT]  = 0x6025,                       // out x, 5
    [TX_BIT]    = 0x6001 | (14 << 8),           // out pins, 1 [14]
    [TX_NEXT]   = 0x0040 | TX_BIT,              // jmp x-- TX_BIT
    [TX_STOP]   = 0xe001 | (13 << 8),           // set pins, 1 [13]
};

// Y has the number of bits minus 1: data, parity and the first stop bit. Each one is read in its middle, and
// the last one pushes the word. Then there is a bit less than half a bit left for the next start.
enum { RX_IDLE, RX_START, RX_COUNT, RX_CHECK, RX_WAIT, RX_BIT, RX_NEXT, RX_LENGTH };
static const uint16_t rx_instructions[RX_LENGTH] = {
    [RX_IDLE]   = 0x20a0,                       // wait 1 pin 0         a break doesn't start more bytes
    [RX_START]  = 0x2020,                       // wait 0 pin 0
    [RX_COUNT]  = 0xa022 | (7 << 8),            // mov x, y [7]
    [RX_CHECK]  = 0x00c0 | RX_IDLE,             // jmp pin RX_IDLE      it was only noise
    [RX_WAIT]   = 0xa042 | (13 << 8),           // nop [13]
    [RX_BIT]    = 0x4001,                       // in pins, 1
    [RX_NEXT]   = 0x0040 | RX_WAIT,             // jmp x-- RX_WAIT
};

static const struct pio_program tx_program = { .instructions = tx_instructions, .length = TX_LENGTH, .origin = -1 };
static const struct pio_program rx_program = { .instructions = rx_instructions, .length = RX_LENGTH, .origin = -1 };
static int tx_offset = -1, rx_offset;

// The FIFO of the PIO has 8 bytes, and the main loop stops during long I2C and SPI transfers, so an interrupt
// moves what arrives to a queue.
#define QUEUE_SIZE 512

static struct {
    uint8_t tx_pin, rx_pin;
    uint8_t data_bits, stop_bits, parity;
    uint8_t rx_bits;
    uint32_t baud;
    bool break_asked, in_break;
    bool overrun;
    uint16_t queue[QUEUE_SIZE];
    volatile uint32_t head, tail;               // written, and read
} ports[PIO_UARTS];

static void receive(uint8_t port)
{
    while (!pio_sm_is_rx_fifo_empty(PIO, RX_SM(port))) {
        uint32_t bits = pio_sm_get(PIO, RX_SM(port)) >> (32 - ports[port].rx_bits);
        uint32_t data = bits & ((1u << ports[port].data_bits) - 1);

        if (!(bits >> (ports[port].rx_bits - 1)))
            data |= bits ? CDC_UART_FRAMING_ERROR : CDC_UART_FRAMING_ERROR | CDC_UART_BREAK_ERROR;
        if (ports[port].parity != UART_PARITY_NONE) {
            bool sent = bits >> ports[port].data_bits & 1;
            if (sent != (__builtin_parity(data & 0xff) ^ (ports[port].parity == UART_PARITY_ODD)))
                data |= CDC_UART_PARITY_ERROR;
        }

        if (ports[port].head - ports[port].tail == QUEUE_SIZE) {
            ports[port].overrun = true;
            continue;
        }
        if (ports[port].overrun)
            data |= CDC_UART_OVERRUN_ERROR;
        ports[port].overrun = false;
        ports[port].queue[ports[port].head % QUEUE_SIZE] = data;
        ports[port].head++;
    }
}

static void pio_uart_irq(void)
{
    for (uint8_t port = 0; port < PIO_UARTS; port++) {
        if (ports[port].rx_bits)
            receive(port);
    }
}

void pio_uart_set_format(uint8_t port, uint32_t baud, uint8_t data_bits, uint8_t stop_bits, uint8_t parity)
{
    // Programs repeat the same settings, and that must not cut what is being sent
    if (ports[port].baud == baud && ports[port].data_bits == data_bits && ports[port].stop_bits == stop_bits &&
        ports[port].parity == parity)
        return;

    irq_set_enabled(PIO_IRQ, false);
    if (ports[port].rx_bits)
        receive(port);

    ports[port].baud = baud;
    ports[port].data_bits = data_bits;
    ports[port].stop_bits = stop_bits;
    ports[port].parity = parity;
    ports[port].rx_bits = data_bits + (parity != UART_PARITY_NONE) + 1;

    // The divider has 16 bits, and 8 of fraction. Like the UARTs of the RP2040, the slowest speed is 96 baud.
    uint32_t clock = clock_get_hz(clk_sys) * (256 / CYCLES_PER_BIT);
    uint32_t divider = baud ? (clock + baud / 2) / baud : UINT32_MAX;
    if (divider < 256)
        divider = 256;
    else if (divider > 0xffffff)
        divider = 0xffffff;

    pio_sm_config config = pio_get_default_sm_config();
    sm_config_set_clkdiv_int_frac(&config, divider >> 8, divider);
    sm_config_set_wrap(&config, tx_offset, tx_offset + TX_LENGTH - 1);
    sm_config_set_out_pins(&config, ports[port].tx_pin, 1);
    sm_config_set_set_pins(&config, ports[port].tx_pin, 1);
    sm_config_set_out_shift(&config, true, false, 32);
    sm_config_set_fifo_join(&config, PIO_FIFO_JOIN_TX);
    pio_sm_init(PIO, TX_SM(port), tx_offset, &config);
    // In case it was in the middle of a byte
    pio_sm_set_pins_with_mask(PIO, TX_SM(port), 1u << ports[port].tx_pin, 1u << ports[port].tx_pin);

    config = pio_get_default_sm_config();
    sm_config_set_clkdiv_int_frac(&config, divider >> 8, divider);
    sm_config_set_wrap(&config, rx_offset, rx_offset + RX_LENGTH - 1);
    sm_config_set_in_pins(&config, ports[port].rx_pin);
    sm_config_set_jmp_pin(&config, ports[port].rx_pin);
    sm_config_set_in_shift(&config, true, true, ports[port].rx_bits);
    sm_config_set_fifo_join(&config, PIO_FIFO_JOIN_RX);
    pio_sm_init(PIO, RX_SM(port), rx_offset, &config);
    pio_sm_exec(PIO, RX_SM(port), pio_encode_set(pio_y, ports[port].rx_bits - 1));

    pio_sm_set_enabled(PIO, TX_SM(port), true);
    pio_sm_set_enabled(PIO, RX_SM(port), true);
    pio_set_irq0_source_enabled(PIO, pis_sm0_rx_fifo_not_empty + RX_SM(port), true);
    irq_set_enabled(PIO_IRQ, true);
}

void pio_uart_init(uint8_t port, uint8_t tx_pin, uint8_t rx_pin, uint32_t baud)
{
    if (tx_offset < 0) {
        tx_offset = pio_add_program(PIO, &tx_program);
        rx_offset = pio_add_program(PIO, &rx_program);
        irq_set_exclusive_handler(PIO_IRQ, pio_uart_irq);
    }
    pio_sm_claim(PIO, TX_SM(port));
    pio_sm_claim(PIO, RX_SM(port));
    ports[port].tx_pin = tx_pin;
    ports[port].rx_pin = rx_pin;

    // High before the pin is an output, or the other side would see a start bit
    pio_sm_set_pins_with_mask(PIO, TX_SM(port), 1u << tx_pin, 1u << tx_pin);
    pio_sm_set_consecutive_pindirs(PIO, TX_SM(port), tx_pin, 1, true);
    pio_sm_set_consecutive_pindirs(PIO, RX_SM(port), rx_pin, 1, false);
    pio_gpio_init(PIO, tx_pin);
    pio_gpio_init(PIO, rx_pin);
    gpio_pull_up(rx_pin);

    pio_uart_set_format(port, baud, 8, 1, UART_PARITY_NONE);
}

bool pio_uart_is_readable(uint8_t port)
{
    return ports[port].head != ports[port].tail;
}

uint32_t pio_uart_read_data(uint8_t port)
{
    uint32_t data = ports[port].queue[ports[port].tail % QUEUE_SIZE];

    ports[port].tail++;
    return data;
}

bool pio_uart_is_writable(uint8_t port)
{
    return !ports[port].break_asked && !pio_sm_is_tx_fifo_full(PIO, TX_SM(port));
}

void pio_uart_write(uint8_t port, uint8_t byte)
{
    uint32_t data = byte & ((1u << ports[port].data_bits) - 1);
    // Everything after the data is a stop bit, except for the parity
    uint32_t bits = (data | ~0u << ports[port].data_bits) << 1;
    uint32_t count = 1 + ports[port].data_bits + ports[port].stop_bits - 1;

    if (ports[port].parity != UART_PARITY_NONE) {
        count++;
        if (!(__builtin_parity(data) ^ (ports[port].parity == UART_PARITY_ODD)))
            bits &= ~(1u << (1 + ports[port].data_bits));
    }
    pio_sm_put(PIO, TX_SM(port), bits << 5 | (count - 1));
}

void pio_uart_set_break(uint8_t port, bool on)
{
    ports[port].break_asked = on;
    if (!on && ports[port].in_break) {
        gpio_set_outover(ports[port].tx_pin, GPIO_OVERRIDE_NORMAL);
        ports[port].in_break = false;
    }
}

void pio_uart_task(uint8_t port)
{
    // The program waits in its first instruction when there is nothing else to send
    if (ports[port].break_asked && !ports[port].in_break && pio_sm_is_tx_fifo_empty(PIO, TX_SM(port)) &&
        pio_sm_get_pc(PIO, TX_SM(port)) == tx_offset + TX_PULL) {
        gpio_set_outover(ports[port].tx_pin, GPIO_OVERRIDE_LOW);
        ports[port].in_break = true;
    }
}
