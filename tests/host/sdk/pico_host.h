// SPDX-License-Identifier: CC0-1.0
/* The few pico-sdk declarations that the firmware needs, implemented in the programs of this directory */
#ifndef _PICO_HOST_H_
#define _PICO_HOST_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef unsigned int uint;
#ifndef __unused
#define __unused __attribute__((unused))
#endif

#ifndef PICO_HOST
#define PICO_HOST
#endif

#define PICO_UNIQUE_BOARD_ID_SIZE_BYTES 8
typedef struct { uint8_t id[PICO_UNIQUE_BOARD_ID_SIZE_BYTES]; } pico_unique_board_id_t;
void pico_get_unique_board_id(pico_unique_board_id_t *id);
void pico_get_unique_board_id_string(char *id, uint len);

#define PICO_DEFAULT_LED_PIN 25
#define PICO_DEFAULT_I2C_SDA_PIN 4
#define PICO_DEFAULT_I2C_SCL_PIN 5
#define PICO_DEFAULT_SPI_RX_PIN 16
#define PICO_DEFAULT_SPI_CSN_PIN 17
#define PICO_DEFAULT_SPI_SCK_PIN 18
#define PICO_DEFAULT_SPI_TX_PIN 19

enum { GPIO_FUNC_SPI = 1, GPIO_FUNC_UART = 2, GPIO_FUNC_I2C = 3, GPIO_FUNC_NULL = 0x1f };
#define GPIO_OUT 1
enum gpio_function { GPIO_FUNC_XIP };
#define GPIO_IRQ_LEVEL_LOW  1u
#define GPIO_IRQ_LEVEL_HIGH 2u
#define GPIO_IRQ_EDGE_FALL  4u
#define GPIO_IRQ_EDGE_RISE  8u
typedef void (*gpio_irq_callback_t)(uint gpio, uint32_t events);
void gpio_init(uint pin);
void gpio_deinit(uint pin);
void gpio_set_dir(uint pin, bool out);
bool gpio_get(uint pin);
bool gpio_get_out_level(uint pin);
bool gpio_get_dir(uint pin);
void gpio_pull_down(uint pin);
void gpio_set_pulls(uint pin, bool up, bool down);
uint32_t gpio_get_all(void);
void gpio_put_masked(uint32_t mask, uint32_t values);
uint32_t time_us_32(void);
static inline void gpio_pull_up(uint pin) { (void)pin; }
static inline void busy_wait_us_32(uint32_t us) { (void)us; }
void gpio_set_function(uint pin, int func);
enum gpio_function gpio_get_function(uint pin);
void gpio_set_irq_enabled(uint pin, uint32_t events, bool enabled);
void gpio_set_irq_callback(gpio_irq_callback_t callback);
#define IO_IRQ_BANK0 13
static inline void irq_set_enabled(uint number, bool enabled) { (void)number; (void)enabled; }
static inline uint32_t save_and_disable_interrupts(void) { return 0; }
static inline void restore_interrupts(uint32_t status) { (void)status; }

#define __compiler_memory_barrier() __asm__ volatile ("" : : : "memory")

typedef struct { int64_t period; } repeating_timer_t;
typedef bool (*repeating_timer_callback_t)(repeating_timer_t *timer);
bool add_repeating_timer_us(int64_t us, repeating_timer_callback_t callback, void *data, repeating_timer_t *timer);
bool cancel_repeating_timer(repeating_timer_t *timer);

void adc_init(void);
void adc_gpio_init(uint pin);
void adc_select_input(uint input);
uint16_t adc_read(void);
static inline void adc_set_temp_sensor_enabled(bool enabled) { (void)enabled; }
static inline void adc_run(bool on) { (void)on; }
#define MIN(a, b) ((a) < (b) ? (a) : (b))
static inline void sleep_us(uint64_t us) { (void)us; }
void gpio_put(uint pin, bool value);

#define clk_peri 0
static inline uint32_t clock_get_hz(int clock) { (void)clock; return 100000000; }

typedef int i2c_inst_t;
#define i2c0 ((i2c_inst_t *)4)
#define i2c1 ((i2c_inst_t *)8)
#define i2c_default i2c0
static inline uint i2c_init(i2c_inst_t *i2c, uint baud) { (void)i2c; return baud; }
static inline uint i2c_set_baudrate(i2c_inst_t *i2c, uint baud) { (void)i2c; return baud; }
static inline void i2c_deinit(i2c_inst_t *i2c) { (void)i2c; }
int i2c_read_timeout_us(i2c_inst_t *i2c, uint8_t addr, uint8_t *dst, size_t len, bool nostop, uint us);
int i2c_write_timeout_us(i2c_inst_t *i2c, uint8_t addr, const uint8_t *src, size_t len, bool nostop, uint us);

typedef int spi_inst_t;
#define spi_default ((spi_inst_t *)0)
#define SPI_MSB_FIRST 1
typedef struct { uint32_t cr0, cr1, cpsr; } spi_hw_t;
extern spi_hw_t spi_host;
#define SPI_SSPCR0_SCR_LSB 8
#define SPI_SSPCR0_SCR_BITS 0xff00
#define SPI_SSPCR1_SSE_BITS 2
static inline void hw_set_bits(uint32_t *reg, uint32_t mask) { *reg |= mask; }
static inline void hw_clear_bits(uint32_t *reg, uint32_t mask) { *reg &= ~mask; }
static inline spi_hw_t *spi_get_hw(spi_inst_t *spi) { (void)spi; return &spi_host; }
static inline uint spi_clock_hz(void) { return 100000000 / (spi_host.cpsr * ((spi_host.cr0 >> SPI_SSPCR0_SCR_LSB) + 1)); }
static inline void hw_write_masked(uint32_t *reg, uint32_t values, uint32_t mask) { *reg = (*reg & ~mask) | (values & mask); }
static inline uint spi_init(spi_inst_t *spi, uint baud) { (void)spi; return baud; }
static inline void spi_set_format(spi_inst_t *spi, uint bits, int cpol, int cpha, int order)
{ (void)spi; (void)bits; (void)cpol; (void)cpha; (void)order; }
int spi_write_read_blocking(spi_inst_t *spi, const uint8_t *src, uint8_t *dst, size_t len);
int spi_read_blocking(spi_inst_t *spi, uint8_t repeated, uint8_t *dst, size_t len);
int spi_write_blocking(spi_inst_t *spi, const uint8_t *src, size_t len);

typedef struct { int number; } uart_inst_t;
extern uart_inst_t fake_uarts[4];
#define uart0 (&fake_uarts[0])
#define uart1 (&fake_uarts[1])
#define uart_get_instance(n) (&fake_uarts[n])
enum { UART_PARITY_NONE, UART_PARITY_EVEN, UART_PARITY_ODD };
static inline uint uart_init(uart_inst_t *u, uint baud) { (void)u; return baud; }
uint uart_set_baudrate(uart_inst_t *u, uint baud);
static inline void uart_set_format(uart_inst_t *u, uint d, uint s, int p) { (void)u; (void)d; (void)s; (void)p; }
static inline void uart_set_hw_flow(uart_inst_t *u, bool cts, bool rts) { (void)u; (void)cts; (void)rts; }
void uart_set_break(uart_inst_t *u, bool on);
bool uart_is_readable(uart_inst_t *u);
bool uart_is_writable(uart_inst_t *u);
void uart_putc_raw(uart_inst_t *u, char c);
/* Instead of the registers */
uint32_t uart_read_data(uart_inst_t *u);
bool uart_is_sending(uart_inst_t *u);

#endif
