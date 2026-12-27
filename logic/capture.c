// SPDX-License-Identifier: CC0-1.0
// Takes the samples with a state machine of the PIO, and DMA carries them to memory.
#include <hardware/clocks.h>
#include <hardware/dma.h>
#include <hardware/exception.h>
#include <hardware/pio.h>
#include <hardware/structs/scb.h>
#include <hardware/structs/systick.h>
#include <hardware/sync.h>
#include <pico/stdlib.h>

#include "capture.h"
#include "dln2.h"

#define PIO pio0
#define SM  0

static uint8_t buffer[CAPTURE_RING_BYTES] __attribute__((aligned(4)));
static uint channel, end_channel;

/*
 * With a trigger, `channel` fills one block after the other. When it ends one, `next_channel` starts it again with
 * the next address of this list, which is a ring for that channel. A 0 doesn't start it.
 * An interrupt of the lowest priority compares what has arrived, and writes the 0 when it knows where the end is.
 */
static uint8_t *blocks[CAPTURE_BLOCKS] __attribute__((aligned(sizeof(uint8_t *) * CAPTURE_BLOCKS)));
static uint next_channel;
#define TICK_CYCLES (CAPTURE_CLOCK_HZ / 1000)

// These are bytes since the start, so that they don't wrap
static struct {
    struct trigger trigger;
    volatile enum capture_state state;
    uint8_t sample_bytes;
    bool found, will_stop;
    uint32_t before, count;
    uint64_t arrived, compared, start;
} ring;
static uint32_t first;      // where the capture starts in the buffer
// The state machine stops when the DMA is late, and then samples are missing. It also stops soon after the
// end, so another DMA channel copies its flags as soon as the first one ends.
#define RXSTALL     (1u << (PIO_FDEBUG_RXSTALL_LSB + SM))
#define NOT_ENDED   UINT32_MAX      // some bits of the register are always 0
static volatile uint32_t end_debug;
static int program = -1;
static bool started, waits;

void capture_init(void)
{
    channel = dma_claim_unused_channel(true);
    end_channel = dma_claim_unused_channel(true);
    next_channel = dma_claim_unused_channel(true);
    pio_sm_claim(PIO, SM);
}

static void set_tick(bool on)
{
    // Without its interrupt when it is off, even if it was already waiting
    systick_hw->csr = 0;
    scb_hw->icsr = M0PLUS_ICSR_PENDSTCLR_BITS;
    if (on) {
        systick_hw->rvr = TICK_CYCLES - 1;
        systick_hw->cvr = 0;
        systick_hw->csr = M0PLUS_SYST_CSR_CLKSOURCE_BITS | M0PLUS_SYST_CSR_TICKINT_BITS | M0PLUS_SYST_CSR_ENABLE_BITS;
    }
}

static void end_ring(uint64_t last, uint32_t debug)
{
    // It is only right if nothing was written over its start
    bool right = !(debug & RXSTALL) && last - ring.start <= CAPTURE_RING_BYTES;

    first = ring.start % CAPTURE_RING_BYTES;
    ring.state = right ? CAPTURE_DONE : CAPTURE_FAILED;
    set_tick(false);
}

static void __not_in_flash_func(see_arrived)(uint32_t address)
{
    uint32_t now = (address - (uintptr_t)buffer) % CAPTURE_RING_BYTES;
    uint32_t before = ring.arrived % CAPTURE_RING_BYTES;

    ring.arrived += now >= before ? now - before : now + CAPTURE_RING_BYTES - before;
}

static void __not_in_flash_func(tick)(void)
{
    uint64_t end = ring.start + ring.count;
    // At 20 MHz one block takes 179 us, and the ring takes 11 ms
    uint32_t address = dma_hw->ch[channel].write_addr;

    // It found the 0
    if (!address) {
        // For the copy of the flags to arrive
        busy_wait_at_least_cycles(100);
        end_ring((end + CAPTURE_BLOCK_BYTES - 1) / CAPTURE_BLOCK_BYTES * CAPTURE_BLOCK_BYTES, end_debug);
        return;
    }

    see_arrived(address);
    if (!ring.found) {
        // The last words can still be on their way to the memory
        uint64_t to = ring.arrived < 8 ? 0 : ring.arrived - 8;

        while (ring.compared < to) {
            uint32_t from = ring.compared % CAPTURE_RING_BYTES;
            uint32_t bytes = MIN(to - ring.compared, CAPTURE_RING_BYTES - from);
            uint32_t at = trigger_find(&ring.trigger, buffer, ring.sample_bytes, from, from + bytes);
            ring.compared += at - from;
            if (at < from + bytes) {
                ring.found = true;
                break;
            }
        }
        if (!ring.found)
            return;

        ring.start = ring.compared - ring.before;
        end = ring.start + ring.count;
        // The comparison took some time. The list can only be changed far enough from where it goes.
        uint32_t saved = save_and_disable_interrupts();
        see_arrived(dma_hw->ch[channel].write_addr);
        uint64_t last = (end + CAPTURE_BLOCK_BYTES - 1) / CAPTURE_BLOCK_BYTES;
        if (last >= ring.arrived / CAPTURE_BLOCK_BYTES + 2) {
            blocks[last % CAPTURE_BLOCKS] = NULL;
            ring.will_stop = true;
        }
        restore_interrupts(saved);
    }

    // It ends too soon for the list, so it is stopped here. It writes a little more than it should.
    if (!ring.will_stop && ring.arrived >= end + 8) {
        pio_sm_set_enabled(PIO, SM, false);
        see_arrived(dma_hw->ch[channel].write_addr);
        // What the queue still has is less than this
        end_ring(ring.arrived + 64, PIO->fdebug);
    }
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

static bool start(uint8_t base, uint8_t sample_bytes, uint32_t divider, uint32_t count, bool as_ring)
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

    if (as_ring) {
        for (uint i = 0; i < CAPTURE_BLOCKS; i++)
            blocks[i] = buffer + i * CAPTURE_BLOCK_BYTES;
        dma_channel_config next = dma_channel_get_default_config(next_channel);
        channel_config_set_transfer_data_size(&next, DMA_SIZE_32);
        channel_config_set_read_increment(&next, true);
        channel_config_set_ring(&next, false, __builtin_ctz(sizeof(blocks)));
        channel_config_set_high_priority(&next, true);
        // The flags are copied after each block, so the last copy is right after the last one
        channel_config_set_chain_to(&next, end_channel);
        dma_channel_configure(next_channel, &next, &dma_hw->ch[channel].al2_write_addr_trig, &blocks[1], 1, false);
    }

    dma_channel_config dma = dma_channel_get_default_config(channel);
    channel_config_set_transfer_data_size(&dma, DMA_SIZE_32);
    channel_config_set_read_increment(&dma, false);
    channel_config_set_write_increment(&dma, true);
    channel_config_set_dreq(&dma, pio_get_dreq(PIO, SM, false));
    channel_config_set_high_priority(&dma, true);
    channel_config_set_chain_to(&dma, as_ring ? next_channel : end_channel);
    dma_channel_configure(channel, &dma, buffer, &PIO->rxf[SM], (as_ring ? CAPTURE_BLOCK_BYTES : count) / 4, true);

    set_pull_downs(false);
    // For the signals to reach their level
    busy_wait_us_32(10);

    first = 0;
    waits = as_ring;
    started = true;
    if (as_ring)
        set_tick(true);
    pio_sm_set_enabled(PIO, SM, true);
    return true;
}

bool capture_start(uint8_t base, uint8_t sample_bytes, uint32_t divider, uint32_t count)
{
    return start(base, sample_bytes, divider, count, false);
}

bool capture_start_triggered(uint8_t base, uint8_t sample_bytes, uint32_t divider, uint32_t count,
                             const struct trigger *trigger, uint32_t before)
{
    static bool has_handler;

    capture_stop();
    if ((uint64_t)divider * (4 / sample_bytes) < CAPTURE_TRIGGER_WORD_CYCLES || before >= count)
        return false;
    if (!has_handler) {
        exception_set_exclusive_handler(SYSTICK_EXCEPTION, tick);
        *(io_rw_32 *)(PPB_BASE + M0PLUS_SHPR3_OFFSET) |= M0PLUS_SHPR3_PRI_15_BITS;
        has_handler = true;
    }
    ring = (typeof(ring)){
        .trigger = *trigger,
        .state = CAPTURE_RUNNING,
        .sample_bytes = sample_bytes,
        .before = before,
        .compared = before,
        .count = count,
    };
    return start(base, sample_bytes, divider, count, true);
}

enum capture_state capture_get_state(void)
{
    if (!started)
        return CAPTURE_IDLE;
    if (waits)
        return ring.state;

    uint32_t debug = end_debug;
    if (debug == NOT_ENDED)
        return CAPTURE_RUNNING;
    return debug & RXSTALL ? CAPTURE_FAILED : CAPTURE_DONE;
}

void capture_stop(void)
{
    if (!started)
        return;

    set_tick(false);
    pio_sm_set_enabled(PIO, SM, false);
    // They start each other, so first none can start
    const uint channels[] = { channel, next_channel, end_channel };
    for (uint i = 0; i < count_of(channels); i++)
        hw_clear_bits(&dma_hw->ch[channels[i]].al1_ctrl, DMA_CH0_CTRL_TRIG_EN_BITS);
    for (uint i = 0; i < count_of(channels); i++)
        dma_channel_abort(channels[i]);
    // It ended waiting to push a word. Forget it, and what is in the FIFO, or they go to the next capture.
    pio_sm_restart(PIO, SM);
    while (!pio_sm_is_rx_fifo_empty(PIO, SM))
        (void)pio_sm_get(PIO, SM);
    static const struct pio_program code = { .length = 1 };
    pio_remove_program(PIO, &code, program);
    set_pull_downs(true);
    started = false;
}

const uint8_t *capture_data(uint32_t offset)
{
    return buffer + (first + offset) % CAPTURE_RING_BYTES;
}
