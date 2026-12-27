// SPDX-License-Identifier: CC0-1.0
#include <hardware/clocks.h>
#include <hardware/gpio.h>
#include <hardware/pio.h>

#include "onewire.h"

// The logic analyzer has the first state machine of this one
#define PIO pio0
#define SM  1

// Each instruction takes 1 us, and its delay. The line is only pulled low or released, never driven high.
// The times are the ones of the datasheet of the DS18B20.
#define DELAY(cycles) ((cycles) << 8)
enum {
    BIT_WAIT, BIT_LOW, BIT_IS_ZERO, BIT_RELEASE, BIT_READ, BIT_REST, BIT_END,
    RESET_COUNT, RESET_LOW, RESET_HOLD, RESET_RELEASE, RESET_COUNT_2, RESET_WAIT, RESET_READ, RESET_REST,
    RESET_LEVEL, RESET_END, LENGTH
};
static const uint16_t instructions[LENGTH] = {
    [BIT_WAIT]      = 0x6021,                           // out x, 1             with the line released
    [BIT_LOW]       = 0xe081 | DELAY(5),                // set pindirs, 1 [5]
    [BIT_IS_ZERO]   = 0x0020 | BIT_READ,                // jmp !x BIT_READ      a 0 stays low 65 us
    [BIT_RELEASE]   = 0xe080 | DELAY(6),                // set pindirs, 0 [6]   a 1 is low 7 us
    [BIT_READ]      = 0x4001 | DELAY(31),               // in pins, 1 [31]      14 us after the start of a 1
    [BIT_REST]      = 0xa042 | DELAY(25),               // nop [25]
    [BIT_END]       = 0xe080 | DELAY(9),                // set pindirs, 0 [9]
    // .wrap

    [RESET_COUNT]   = 0xe02f,                           // set x, 15
    [RESET_LOW]     = 0xe081,                           // set pindirs, 1
    [RESET_HOLD]    = 0x0040 | RESET_HOLD | DELAY(31),  // jmp x-- RESET_HOLD [31]      513 us in total
    [RESET_RELEASE] = 0xe080 | DELAY(31),               // set pindirs, 0 [31]
    [RESET_COUNT_2] = 0xe02d | DELAY(31),               // set x, 13 [31]
    [RESET_WAIT]    = 0xa042 | DELAY(5),                // nop [5]
    [RESET_READ]    = 0x4001,                           // in pins, 1           70 us after the release
    [RESET_REST]    = 0x0040 | RESET_REST | DELAY(31),  // jmp x-- RESET_REST [31]
    [RESET_LEVEL]   = 0x4001,                           // in pins, 1
    [RESET_END]     = 0x0000 | BIT_WAIT,                // jmp BIT_WAIT
};
static const struct pio_program program = { .instructions = instructions, .length = LENGTH, .origin = -1 };

// With a full queue the program would stop in the middle of a bit, maybe with the line low
#define MAX_PENDING 4

static int offset = -1;
static uint8_t line, pending;

void onewire_start(uint8_t pin)
{
    if (offset < 0) {
        offset = pio_add_program(PIO, &program);
        pio_sm_claim(PIO, SM);
    }
    line = pin;
    pending = 0;

    pio_sm_config config = pio_get_default_sm_config();
    sm_config_set_clkdiv_int_frac(&config, clock_get_hz(clk_sys) / 1000000, 0);
    sm_config_set_wrap(&config, offset + BIT_WAIT, offset + BIT_END);
    sm_config_set_set_pins(&config, pin, 1);
    sm_config_set_in_pins(&config, pin);
    // Each word has one bit
    sm_config_set_out_shift(&config, true, true, 1);
    sm_config_set_in_shift(&config, true, true, 1);
    pio_sm_init(PIO, SM, offset + BIT_WAIT, &config);
    pio_sm_set_pins_with_mask(PIO, SM, 0, 1u << pin);
    pio_sm_set_consecutive_pindirs(PIO, SM, pin, 1, false);
    pio_gpio_init(PIO, pin);
    // Too weak to work alone, but without any the line would have noise
    gpio_pull_up(pin);
    pio_sm_set_enabled(PIO, SM, true);
}

void onewire_stop(void)
{
    pio_sm_set_enabled(PIO, SM, false);
    pio_sm_set_consecutive_pindirs(PIO, SM, line, 1, false);
    gpio_set_function(line, GPIO_FUNC_NULL);
    gpio_pull_down(line);
}

bool onewire_is_idle(void)
{
    return !pending && pio_sm_is_tx_fifo_empty(PIO, SM) && pio_sm_get_pc(PIO, SM) == offset + BIT_WAIT;
}

void onewire_reset(void)
{
    pio_sm_set_enabled(PIO, SM, false);
    pio_sm_restart(PIO, SM);
    pio_sm_exec(PIO, SM, pio_encode_jmp(offset + RESET_COUNT));
    pending = 2;
    pio_sm_set_enabled(PIO, SM, true);
}

bool onewire_put(bool bit)
{
    if (pending == MAX_PENDING)
        return false;
    pending++;
    pio_sm_put(PIO, SM, bit);
    return true;
}

int onewire_get(void)
{
    if (pio_sm_is_rx_fifo_empty(PIO, SM))
        return -1;
    pending--;
    return pio_sm_get(PIO, SM) >> 31;
}
