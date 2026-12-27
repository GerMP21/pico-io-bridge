// SPDX-License-Identifier: CC0-1.0
/*
 * Written in 2023 by Noralf Trønnes <noralf@tronnes.org>
 *
 * To the extent possible under law, the author(s) have dedicated all copyright and related and
 * neighboring rights to this software to the public domain worldwide. This software is
 * distributed without any warranty.
 *
 * You should have received a copy of the CC0 Public Domain Dedication along with this software.
 * If not, see <http://creativecommons.org/publicdomain/zero/1.0/>.
 */

#include "bsp/board.h"
#include <hardware/uart.h>
#include <pico/stdlib.h>
#include <tusb.h>
#include "device/usbd_pvt.h"

#include "dln2.h"
#include "cdc-uart.h"
#include "pio-uart.h"
#include "logic/sump.h"

#ifndef PICO_HOST
#include <hardware/sync.h>
#include <hardware/timer.h>

// The byte in bits 0 to 7, and what went wrong with it in the CDC_UART_*_ERROR bits
static inline uint32_t uart_read_data(uart_inst_t *uart)
{
    return uart_get_hw(uart)->dr;
}

// True until the last stop bit has been sent
static inline bool uart_is_sending(uart_inst_t *uart)
{
    return uart_get_hw(uart)->fr & UART_UARTFR_BUSY_BITS;
}
#endif

// What a port has received wrong, and hasn't been told to the host yet
enum { FRAMING, PARITY, BREAK, OVERRUN, NUM_ERRORS };

static const struct {
    uint32_t uart;      // bit of the data register
    uint8_t cdc;        // bit of the serial state, in CDC PSTN 1.2 table 31
} error_bits[NUM_ERRORS] = {
    [FRAMING] = { CDC_UART_FRAMING_ERROR, 1 << 4 },
    [PARITY] = { CDC_UART_PARITY_ERROR, 1 << 5 },
    [BREAK] = { CDC_UART_BREAK_ERROR, 1 << 2 },
    [OVERRUN] = { CDC_UART_OVERRUN_ERROR, 1 << 6 },
};

static const struct { uint8_t tx, rx, notifications; } ports[CDC_UARTS] = {
    { UART0_TX_PIN, UART0_RX_PIN, USBD_CDC_0_EP_CMD },
    { UART1_TX_PIN, UART1_RX_PIN, USBD_CDC_1_EP_CMD },
    { UART2_TX_PIN, UART2_RX_PIN, USBD_CDC_2_EP_CMD },
    { UART3_TX_PIN, UART3_RX_PIN, USBD_CDC_3_EP_CMD },
};

static uint32_t errors[CDC_UARTS][NUM_ERRORS];

struct cdc_serial_state {
    uint8_t request_type;
    uint8_t notification;
    uint16_t value;
    uint16_t index;
    uint16_t length;
    uint16_t state;
} TU_ATTR_PACKED;

static bool is_pio(uint8_t itf)
{
    return itf >= CDC_HARDWARE_UARTS;
}

static bool port_is_readable(uint8_t itf)
{
    return is_pio(itf) ? pio_uart_is_readable(itf - CDC_HARDWARE_UARTS) : uart_is_readable(uart_get_instance(itf));
}

static uint32_t port_read_data(uint8_t itf)
{
    return is_pio(itf) ? pio_uart_read_data(itf - CDC_HARDWARE_UARTS) : uart_read_data(uart_get_instance(itf));
}

static bool port_is_writable(uint8_t itf)
{
    return is_pio(itf) ? pio_uart_is_writable(itf - CDC_HARDWARE_UARTS) : uart_is_writable(uart_get_instance(itf));
}

static void port_write(uint8_t itf, uint8_t byte)
{
    if (is_pio(itf))
        pio_uart_write(itf - CDC_HARDWARE_UARTS, byte);
    else
        uart_putc_raw(uart_get_instance(itf), byte);
}

#if CDC_UART_RS485
// Set while the host sends a break
static volatile bool breaks[CDC_HARDWARE_UARTS];
static repeating_timer_t rs485_timers[CDC_HARDWARE_UARTS];
static volatile bool rs485_sending[CDC_HARDWARE_UARTS];

static uint rs485_pin(uint8_t itf)
{
    return !itf ? UART0_DE_PIN : UART1_DE_PIN;
}

// It runs in an interrupt because the main loop stops during long I2C and SPI transfers, and the answer
// of the other side can start 1.75 ms after the last byte.
static bool rs485_timer(repeating_timer_t *timer)
{
    uint8_t itf = timer - rs485_timers;

    if (breaks[itf] || uart_is_sending(uart_get_instance(itf)))
        return true;

    gpio_put(rs485_pin(itf), 0);
    rs485_sending[itf] = false;
    return false;
}

// Returns false if it can't be done now. Interrupts must be disabled until the byte is in the FIFO.
static bool rs485_send(uint8_t itf)
{
    if (is_pio(itf) || rs485_sending[itf])
        return true;

    // Without the timer the driver would stay on and block the bus
    if (!add_repeating_timer_us(RS485_POLL_US, rs485_timer, NULL, &rs485_timers[itf]))
        return false;

    rs485_sending[itf] = true;
    gpio_put(rs485_pin(itf), 1);
    // For the driver of the transceiver to turn on
    busy_wait_us_32(RS485_ENABLE_US);
    return true;
}

void cdc_uart_init(void)
{
    // The bus is listened to from the beginning, whether the ports are opened or not
    for (uint8_t itf = 0; itf < CDC_HARDWARE_UARTS; itf++) {
        dln2_pin_request(rs485_pin(itf), DLN2_MODULE_UART);
        gpio_init(rs485_pin(itf));
        gpio_put(rs485_pin(itf), 0);
        gpio_set_dir(rs485_pin(itf), GPIO_OUT);
    }
}
#else
void cdc_uart_init(void)
{
}
#endif

void tud_cdc_line_coding_cb(uint8_t itf, cdc_line_coding_t const* p_line_coding)
{
    // The speed of the logic analyzer means nothing
    if (itf >= CDC_UARTS)
        return;

    uint8_t data_bits = p_line_coding->data_bits;
    uint8_t stop_bits = p_line_coding->stop_bits;
    uint8_t parity;

    // tinyusb: can be 5, 6, 7, 8 or 16
    // RP2040:  Number of bits of data. 5..8
    if (data_bits < 5 || data_bits > 8)
        data_bits = 8;

    // tinyusb: 0: 1 stop bit - 1: 1.5 stop bits - 2: 2 stop bits
    // RP2040:  Number of stop bits 1..2
    if (stop_bits != 2)
        stop_bits = 1;

    // tinyusb: 0: None - 1: Odd - 2: Even - 3: Mark - 4: Space
    // RP2040:  UART_PARITY_NONE=0, UART_PARITY_EVEN=1, UART_PARITY_ODD=2
    switch (p_line_coding->parity) {
        case 1:
            parity = UART_PARITY_ODD;
            break;
        case 2:
            parity = UART_PARITY_EVEN;
            break;
        default:
            parity = UART_PARITY_NONE;
            break;
    }

    if (is_pio(itf)) {
        // Until the port is opened it has no pins, and then it takes these settings
        if (dln2_pin_is_requested(ports[itf].tx, DLN2_MODULE_UART))
            pio_uart_set_format(itf - CDC_HARDWARE_UARTS, p_line_coding->bit_rate, data_bits, stop_bits, parity);
        return;
    }

    uart_inst_t *uart = uart_get_instance(itf);
    // p_line_coding is const so looks like it's not expected to set the actual baud rate.
    // The Linux driver does not support USB_CDC_REQ_GET_LINE_CODING so it doesn't matter.
    uint __unused actual = uart_set_baudrate(uart, p_line_coding->bit_rate);
    uart_set_format(uart, data_bits, stop_bits, parity);
}

// When a port is opened using pyserial this function is called with dtr=true and rts=true.
// It is called before tud_cdc_line_coding_cb()
// When the port is closed it is called with dtr=false and rts=false.
//
// DTR going high means that the port was opened. DTR going low can mean that it was closed, but also
// that the program lowered the lines after opening it, which is common because they reset many boards.
// The port can't tell them apart, so once opened it keeps working whatever DTR does.
void tud_cdc_line_state_cb(uint8_t itf, bool dtr, bool rts)
{
    if (itf == CDC_LOGIC) {
        if (dtr)
            sump_open();
        else
            sump_close();
        return;
    }

    static bool prev_dtr[CDC_UARTS];
    const uint tx_pin = ports[itf].tx;
    const uint rx_pin = ports[itf].rx;
    cdc_line_coding_t line_coding;
    bool opened = dtr && !prev_dtr[itf];

    prev_dtr[itf] = dtr;

    if (dln2_pin_is_requested(tx_pin, DLN2_MODULE_UART)) {
        if (opened) {
            // Drop what arrived while the port was closed
            while (port_is_readable(itf))
                port_read_data(itf);
            tud_cdc_n_write_clear(itf);
            memset(errors[itf], 0, sizeof(errors[itf]));
        }
        return;
    }

    if (!dtr)
        return;

    // There's no way to tell the host that the pins are in use
    if (dln2_pin_request(tx_pin, DLN2_MODULE_UART))
        return;

    if (dln2_pin_request(rx_pin, DLN2_MODULE_UART)) {
        dln2_pin_free(tx_pin, DLN2_MODULE_UART);
        return;
    }

    tud_cdc_n_get_line_coding(itf, &line_coding);
    if (is_pio(itf)) {
        pio_uart_init(itf - CDC_HARDWARE_UARTS, tx_pin, rx_pin, line_coding.bit_rate);
        tud_cdc_line_coding_cb(itf, &line_coding);
        return;
    }

    uart_inst_t *uart = uart_get_instance(itf);

    gpio_set_function(tx_pin, GPIO_FUNC_UART);
    gpio_set_function(rx_pin, GPIO_FUNC_UART);
    // An idle line is high. Without this, a pin with nothing connected is an endless break.
    gpio_pull_up(rx_pin);

    uart_init(uart, line_coding.bit_rate);
    uart_set_hw_flow(uart, false, false);
    // TODO: This might not be necessary, maybe the host driver always sets the line coding when
    //       opening the port.
    tud_cdc_line_coding_cb(itf, &line_coding);
}

void tud_cdc_send_break_cb(uint8_t itf, uint16_t duration_ms)
{
    if (itf >= CDC_UARTS)
        return;

    // Until the port is opened there is nothing to stop
    if (is_pio(itf)) {
        if (dln2_pin_is_requested(ports[itf].tx, DLN2_MODULE_UART))
            pio_uart_set_break(itf - CDC_HARDWARE_UARTS, duration_ms != 0);
        return;
    }

    uart_inst_t *uart = uart_get_instance(itf);

    // Linux handles the duration by first sending 0xffff, wait and then sending 0.
    // drivers/tty/tty_io.c:send_break()
    // drivers/usb/class/cdc-acm.c:acm_tty_break_ctl()
    if (duration_ms == 0xffff) {
#if CDC_UART_RS485
        uint32_t ints = save_and_disable_interrupts();
        breaks[itf] = rs485_send(itf);
        restore_interrupts(ints);
        if (!breaks[itf])
            return;
#endif
        uart_set_break(uart, true);
    } else if (duration_ms == 0) {
        uart_set_break(uart, false);
#if CDC_UART_RS485
        breaks[itf] = false;
#endif
    }
}

static void uart_write_bytes(uint8_t itf)
{
    uint8_t chr;

    while (port_is_writable(itf) && tud_cdc_n_available(itf)) {
#if CDC_UART_RS485
        uint32_t ints = save_and_disable_interrupts();
        bool ready = rs485_send(itf);
        // The timer can't turn the driver off between these two
        if (ready && tud_cdc_n_read(itf, &chr, 1))
            port_write(itf, chr);
        restore_interrupts(ints);
        if (!ready)
            return;
#else
        if (tud_cdc_n_read(itf, &chr, 1))
            port_write(itf, chr);
#endif
    }
}

static void cdc_write_bytes(uint8_t itf)
{
    unsigned int uart_count = 0, cdc_count;
    uint8_t buf[32];
    // While DTR is low TinyUSB overwrites the oldest data when its FIFO is full, so don't exceed it
    uint32_t room = tud_cdc_n_write_available(itf);

    if (room > sizeof(buf))
        room = sizeof(buf);

    while (port_is_readable(itf) && uart_count < room) {
        uint32_t data = port_read_data(itf);

        // A break is also a zero with a framing error. The host adds the zero itself.
        if (data & CDC_UART_BREAK_ERROR)
            data &= ~(CDC_UART_FRAMING_ERROR | CDC_UART_PARITY_ERROR);
        for (int i = 0; i < NUM_ERRORS; i++) {
            if (data & error_bits[i].uart)
                errors[itf][i]++;
        }
        if (!(data & CDC_UART_BREAK_ERROR))
            buf[uart_count++] = data;
    }

    if (!uart_count)
        return;

    // Light up the onboard LED as an RX FIFO overflow warning
    if (uart_count == 32)
        gpio_put(PICO_DEFAULT_LED_PIN, 1);

    cdc_count = tud_cdc_n_write(itf, buf, uart_count);
    if (cdc_count)
        tud_cdc_n_write_flush(itf);
}

// Tells the host about the errors. Linux adds one to each counter for each message, so a message has at
// most one error of each kind, and the rest wait for the next ones.
static void cdc_send_errors(uint8_t itf)
{
    static CFG_TUSB_MEM_ALIGN struct cdc_serial_state messages[CDC_UARTS];
    const uint8_t ep = ports[itf].notifications;
    uint16_t state = 0;

    for (int i = 0; i < NUM_ERRORS; i++) {
        if (errors[itf][i])
            state |= error_bits[i].cdc;
    }

    // It can't be claimed while the previous message hasn't been read
    if (!state || !usbd_edpt_claim(TUD_OPT_RHPORT, ep))
        return;

    messages[itf] = (struct cdc_serial_state) {
        .request_type = 0xa1,
        .notification = 0x20,   // SERIAL_STATE
        .index = CDC_UART_INTERFACE(itf),
        .length = sizeof(state),
        .state = state,
    };
    if (!usbd_edpt_xfer(TUD_OPT_RHPORT, ep, (uint8_t *)&messages[itf], sizeof(messages[itf])))
        return;

    for (int i = 0; i < NUM_ERRORS; i++) {
        if (errors[itf][i])
            errors[itf][i]--;
    }
}

void cdc_uart_task(void)
{
    for (int itf = 0; itf < CDC_UARTS; itf++) {
        // The pins are requested when the port is opened for the first time
        if (!tud_ready() || !dln2_pin_is_requested(ports[itf].tx, DLN2_MODULE_UART))
            continue;
        cdc_write_bytes(itf);
        cdc_send_errors(itf);
        uart_write_bytes(itf);
        if (is_pio(itf))
            pio_uart_task(itf - CDC_HARDWARE_UARTS);
    }
}
