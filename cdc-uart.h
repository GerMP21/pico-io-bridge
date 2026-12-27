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

#ifndef _CDC_UART_H_
#define _CDC_UART_H_

#ifndef UART0_TX_PIN
#define UART0_TX_PIN 0
#endif
#ifndef UART0_RX_PIN
#define UART0_RX_PIN 1
#endif
#ifndef UART1_TX_PIN
#define UART1_TX_PIN 8
#endif
#ifndef UART1_RX_PIN
#define UART1_RX_PIN 9
#endif

// The other two are made with a PIO
#ifndef UART2_TX_PIN
#define UART2_TX_PIN 12
#endif
#ifndef UART2_RX_PIN
#define UART2_RX_PIN 13
#endif
#ifndef UART3_TX_PIN
#define UART3_TX_PIN 14
#endif
#ifndef UART3_RX_PIN
#define UART3_RX_PIN 15
#endif

// The first CDC ports are serial ports, and the first of those are the UARTs of the RP2040
#define CDC_HARDWARE_UARTS 2
#define CDC_UARTS 4

// Turns the driver of an RS-485 transceiver on while sending, in the UARTs of the RP2040. See README.md.
#ifndef CDC_UART_RS485
#define CDC_UART_RS485 0
#endif
#ifndef UART0_DE_PIN
#define UART0_DE_PIN 2
#endif
#ifndef UART1_DE_PIN
#define UART1_DE_PIN 10
#endif
#define RS485_POLL_US 50
#define RS485_ENABLE_US 2

// Number of the USB interface that receives the notifications of a port
#define CDC_UART_INTERFACE(itf) (1 + 2 * (itf))

// Bits of the data register of the UART: RP2040 datasheet, UARTDR
#define CDC_UART_FRAMING_ERROR  (1 << 8)
#define CDC_UART_PARITY_ERROR   (1 << 9)
#define CDC_UART_BREAK_ERROR    (1 << 10)
#define CDC_UART_OVERRUN_ERROR  (1 << 11)

void cdc_uart_init(void);
void cdc_uart_task(void);

#endif
