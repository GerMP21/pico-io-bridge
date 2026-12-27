// SPDX-License-Identifier: CC0-1.0
// Takes the samples with a state machine of the PIO, and DMA carries them to memory.
#include <hardware/clocks.h>
#include <hardware/dma.h>
#include <hardware/pio.h>
#include <pico/stdlib.h>

#include "capture.h"
#include "dln2.h"

#define PIO pio0
#define SM  0

static uint8_t buffer[CAPTURE_BYTES] __attribute__((aligned(4)));
static uint channel, end_channel;
// The state machine stops when the DMA is late, and then samples are missing. It also stops soon after the
// end, so another DMA channel copies its flags as soon as the first one ends.
#define RXSTALL     (1u << (PIO_FDEBUG_RXSTALL_LSB + SM))
#define NOT_ENDED   UINT32_MAX      // some bits of the register are always 0
static volatile uint32_t end_debug;
static int program = -1;
static bool started;

void capture_init(void)
{
    channel = dma_claim_unused_channel(true);
    end_channel = dma_claim_unused_channel(true);
    pio_sm_claim(PIO, SM);
}

// The pins that nothing else is using have a pull down, which would change a signal with weak pull ups. The
// others are only watched, and nothing changes in them.
static void set_pull_downs(bool on)
{
    for (uint pin = 0; pin < CAPTURE_CHANNELS; pin++) {
        if (dln2_pin_is_requested(pin, 0)) {
            gpio_set_input_enabled(pin, true);
            gpio_set_pulls(pin, false, on);
        }
    }
}

bool capture_start(uint8_t base, uint8_t sample_bytes, uint32_t divider, uint32_t count)
{
    static uint16_t instruction;
    static const struct pio_program code = { .instructions = &instruction, .length = 1, .origin = -1 };

    capture_stop();
    if (!divider || divider > CAPTURE_MAX_DIVIDER || !count || count > CAPTURE_BYTES || count % 4)
        return false;

    // Each sample is one instruction. The slowest rates also wait 31 cycles in it.
    uint32_t cycles = divider > 65536 ? 32 : 1;
    instruction = pio_encode_in(pio_pins, sample_bytes * 8) | pio_encode_delay(cycles - 1);
    program = pio_add_program(PIO, &code);

    pio_sm_config config = pio_get_default_sm_config();
    sm_config_set_wrap(&config, program, program);
    sm_config_set_in_pins(&config, base);
    // The first sample goes to the lowest byte of each word, and is the first one in memory
    sm_config_set_in_shift(&config, true, true, 32);
    sm_config_set_fifo_join(&config, PIO_FIFO_JOIN_RX);
    // 65536 is written as 0. The fraction is only used with 32 cycles, and moves a sample less than one of them.
    uint32_t fixed = (uint64_t)divider * 256 / cycles;
    sm_config_set_clkdiv_int_frac(&config, fixed >> 8, fixed);
    pio_sm_init(PIO, SM, program, &config);
    PIO->fdebug = RXSTALL;

    dma_channel_config end = dma_channel_get_default_config(end_channel);
    channel_config_set_transfer_data_size(&end, DMA_SIZE_32);
    channel_config_set_read_increment(&end, false);
    channel_config_set_high_priority(&end, true);
    end_debug = NOT_ENDED;
    dma_channel_configure(end_channel, &end, &end_debug, &PIO->fdebug, 1, false);

    dma_channel_config dma = dma_channel_get_default_config(channel);
    channel_config_set_transfer_data_size(&dma, DMA_SIZE_32);
    channel_config_set_read_increment(&dma, false);
    channel_config_set_write_increment(&dma, true);
    channel_config_set_dreq(&dma, pio_get_dreq(PIO, SM, false));
    channel_config_set_high_priority(&dma, true);
    channel_config_set_chain_to(&dma, end_channel);
    dma_channel_configure(channel, &dma, buffer, &PIO->rxf[SM], count / 4, true);

    set_pull_downs(false);
    // For the signals to reach their level
    busy_wait_us_32(10);

    started = true;
    pio_sm_set_enabled(PIO, SM, true);
    return true;
}

enum capture_state capture_get_state(void)
{
    if (!started)
        return CAPTURE_IDLE;

    uint32_t debug = end_debug;
    if (debug == NOT_ENDED)
        return CAPTURE_RUNNING;
    return debug & RXSTALL ? CAPTURE_FAILED : CAPTURE_DONE;
}

void capture_stop(void)
{
    if (!started)
        return;

    pio_sm_set_enabled(PIO, SM, false);
    // In this order, because the first one can start the second one
    dma_channel_abort(channel);
    dma_channel_abort(end_channel);
    // It ended waiting to push a word. Forget it, and what is in the FIFO, or they go to the next capture.
    pio_sm_restart(PIO, SM);
    while (!pio_sm_is_rx_fifo_empty(PIO, SM))
        (void)pio_sm_get(PIO, SM);
    static const struct pio_program code = { .length = 1 };
    pio_remove_program(PIO, &code, program);
    set_pull_downs(true);
    started = false;
}

const uint8_t *capture_data(void)
{
    return buffer;
}
