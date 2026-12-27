// SPDX-License-Identifier: CC0-1.0
/* The few TinyUSB and pico-sdk declarations that the firmware needs, implemented in test_host.c */
#ifndef _FAKE_TUSB_H_
#define _FAKE_TUSB_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define TU_ATTR_PACKED __attribute__((packed))
#define TU_ASSERT(cond) do { if (!(cond)) return false; } while (0)
#define __unused __attribute__((unused))

#include "tusb_config.h"

typedef unsigned int uint;

/* USB device */
bool usbd_edpt_xfer(uint8_t rhport, uint8_t ep, uint8_t *buf, uint16_t len);
bool tud_ready(void);

typedef struct {
    uint32_t bit_rate;
    uint8_t stop_bits;
    uint8_t parity;
    uint8_t data_bits;
} cdc_line_coding_t;

bool tud_cdc_n_connected(uint8_t itf);
void tud_cdc_n_get_line_coding(uint8_t itf, cdc_line_coding_t *coding);
uint32_t tud_cdc_n_read(uint8_t itf, void *buf, uint32_t len);
uint32_t tud_cdc_n_write(uint8_t itf, const void *buf, uint32_t len);
uint32_t tud_cdc_n_write_available(uint8_t itf);
uint32_t tud_cdc_n_write_flush(uint8_t itf);
bool tud_cdc_n_write_clear(uint8_t itf);

/* pico-sdk */
#define PICO_UNIQUE_BOARD_ID_SIZE_BYTES 8
typedef struct { uint8_t id[PICO_UNIQUE_BOARD_ID_SIZE_BYTES]; } pico_unique_board_id_t;
void pico_get_unique_board_id(pico_unique_board_id_t *id);

#define PICO_DEFAULT_LED_PIN 25
#define PICO_DEFAULT_I2C_SDA_PIN 4
#define PICO_DEFAULT_I2C_SCL_PIN 5
#define PICO_DEFAULT_SPI_RX_PIN 16
#define PICO_DEFAULT_SPI_CSN_PIN 17
#define PICO_DEFAULT_SPI_SCK_PIN 18
#define PICO_DEFAULT_SPI_TX_PIN 19

enum { GPIO_FUNC_SPI = 1, GPIO_FUNC_UART = 2, GPIO_FUNC_I2C = 3, GPIO_FUNC_NULL = 0x1f };
#define GPIO_OUT 1
static inline void gpio_init(uint pin) { (void)pin; }
static inline void gpio_set_dir(uint pin, bool out) { (void)pin; (void)out; }
static inline void gpio_set_function(uint pin, int func) { (void)pin; (void)func; }
static inline void sleep_us(uint64_t us) { (void)us; }
void gpio_put(uint pin, bool value);

#define clk_peri 0
static inline uint32_t clock_get_hz(int clock) { (void)clock; return 125000000; }

typedef int i2c_inst_t;
#define i2c_default ((i2c_inst_t *)0)
static inline uint i2c_init(i2c_inst_t *i2c, uint baud) { (void)i2c; return baud; }
static inline void i2c_deinit(i2c_inst_t *i2c) { (void)i2c; }
int i2c_read_timeout_us(i2c_inst_t *i2c, uint8_t addr, uint8_t *dst, size_t len, bool nostop, uint us);
int i2c_write_timeout_us(i2c_inst_t *i2c, uint8_t addr, const uint8_t *src, size_t len, bool nostop, uint us);

typedef int spi_inst_t;
#define spi_default ((spi_inst_t *)0)
#define SPI_MSB_FIRST 1
static inline uint spi_init(spi_inst_t *spi, uint baud) { (void)spi; return baud; }
static inline uint spi_set_baudrate(spi_inst_t *spi, uint baud) { (void)spi; return baud; }
static inline void spi_set_format(spi_inst_t *spi, uint bits, int cpol, int cpha, int order)
{ (void)spi; (void)bits; (void)cpol; (void)cpha; (void)order; }
int spi_write_read_blocking(spi_inst_t *spi, const uint8_t *src, uint8_t *dst, size_t len);
int spi_read_blocking(spi_inst_t *spi, uint8_t repeated, uint8_t *dst, size_t len);
int spi_write_blocking(spi_inst_t *spi, const uint8_t *src, size_t len);

typedef struct { int number; } uart_inst_t;
extern uart_inst_t fake_uarts[2];
#define uart0 (&fake_uarts[0])
#define uart1 (&fake_uarts[1])
#define uart_get_instance(n) (&fake_uarts[n])
enum { UART_PARITY_NONE, UART_PARITY_EVEN, UART_PARITY_ODD };
static inline uint uart_init(uart_inst_t *u, uint baud) { (void)u; return baud; }
static inline uint uart_set_baudrate(uart_inst_t *u, uint baud) { (void)u; return baud; }
static inline void uart_set_format(uart_inst_t *u, uint d, uint s, int p) { (void)u; (void)d; (void)s; (void)p; }
static inline void uart_set_hw_flow(uart_inst_t *u, bool cts, bool rts) { (void)u; (void)cts; (void)rts; }
static inline void uart_set_break(uart_inst_t *u, bool on) { (void)u; (void)on; }
bool uart_is_readable(uart_inst_t *u);
bool uart_is_writable(uart_inst_t *u);
char uart_getc(uart_inst_t *u);
void uart_putc_raw(uart_inst_t *u, char c);

#endif
