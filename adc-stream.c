// SPDX-License-Identifier: CC0-1.0
#include <hardware/adc.h>
#include <hardware/dma.h>
#include <hardware/timer.h>

#include "adc-stream.h"

static uint16_t ring[ADC_STREAM_SAMPLES];
static uint16_t *const ring_start = ring;
// The first one fills the ring, and the second one starts it again
static int channel = -1, again_channel;
static uint32_t count, seen_at, conversion_cycles;

void adc_stream_start(uint8_t inputs, uint32_t cycles)
{
    if (channel < 0) {
        channel = dma_claim_unused_channel(true);
        again_channel = dma_claim_unused_channel(true);
    }
    conversion_cycles = cycles;
    count = 0;

    adc_select_input(__builtin_ctz(inputs));
    adc_set_round_robin(inputs);
    adc_fifo_setup(true, true, 1, false, false);
    adc_hw->div = (cycles - 1) << ADC_DIV_INT_LSB;

    dma_channel_config again = dma_channel_get_default_config(again_channel);
    channel_config_set_transfer_data_size(&again, DMA_SIZE_32);
    channel_config_set_read_increment(&again, false);
    dma_channel_configure(again_channel, &again, &dma_hw->ch[channel].al2_write_addr_trig, &ring_start, 1, false);

    dma_channel_config dma = dma_channel_get_default_config(channel);
    channel_config_set_transfer_data_size(&dma, DMA_SIZE_16);
    channel_config_set_read_increment(&dma, false);
    channel_config_set_write_increment(&dma, true);
    channel_config_set_dreq(&dma, DREQ_ADC);
    channel_config_set_chain_to(&dma, again_channel);
    dma_channel_configure(channel, &dma, ring, &adc_hw->fifo, ADC_STREAM_SAMPLES, true);

    seen_at = time_us_32();
    adc_run(true);
}

void adc_stream_stop(void)
{
    adc_run(false);
    // They start each other, so first none can start
    hw_clear_bits(&dma_hw->ch[channel].al1_ctrl, DMA_CH0_CTRL_TRIG_EN_BITS);
    hw_clear_bits(&dma_hw->ch[again_channel].al1_ctrl, DMA_CH0_CTRL_TRIG_EN_BITS);
    dma_channel_abort(channel);
    dma_channel_abort(again_channel);
    // The last conversion
    while (!(adc_hw->cs & ADC_CS_READY_BITS))
        tight_loop_contents();
    adc_set_round_robin(0);
    adc_fifo_drain();
    adc_fifo_setup(false, false, 0, false, false);
    adc_hw->div = 0;
}

uint32_t adc_stream_count(void)
{
    uint32_t now = time_us_32();
    uint32_t at = ((dma_hw->ch[channel].write_addr - (uintptr_t)ring) / sizeof(ring[0])) % ADC_STREAM_SAMPLES;
    uint32_t more = (at - count) % ADC_STREAM_SAMPLES;
    // If nobody has asked for a long time the ring can have been filled more than once. The clock of the ADC comes
    // from the same crystal as this time, so the rounding is always right.
    uint32_t expected = (uint64_t)(now - seen_at) * 48 / conversion_cycles;

    if (expected > more)
        more += (expected - more + ADC_STREAM_SAMPLES / 2) / ADC_STREAM_SAMPLES * ADC_STREAM_SAMPLES;
    count += more;
    seen_at = now;
    return count;
}

uint16_t adc_stream_sample(uint32_t number)
{
    return ring[number % ADC_STREAM_SAMPLES];
}
