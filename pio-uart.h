// SPDX-License-Identifier: CC0-1.0
// Two serial ports made with a PIO, for when the two of the RP2040 are not enough
#ifndef _PIO_UART_H_
#define _PIO_UART_H_

#include <stdbool.h>
#include <stdint.h>

#define PIO_UARTS 2

// Takes the pins, and starts at that speed with 8 data bits, no parity and 1 stop bit
void pio_uart_init(uint8_t port, uint8_t tx_pin, uint8_t rx_pin, uint32_t baud);
// The parity is one of the UART_PARITY_* of the SDK
void pio_uart_set_format(uint8_t port, uint32_t baud, uint8_t data_bits, uint8_t stop_bits, uint8_t parity);
bool pio_uart_is_readable(uint8_t port);
// The byte, and what went wrong with it in the CDC_UART_*_ERROR bits
uint32_t pio_uart_read_data(uint8_t port);
bool pio_uart_is_writable(uint8_t port);
void pio_uart_write(uint8_t port, uint8_t byte);
// A break starts when what is being sent ends
void pio_uart_set_break(uint8_t port, bool on);
void pio_uart_task(uint8_t port);

#endif
