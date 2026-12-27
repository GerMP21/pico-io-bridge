// SPDX-License-Identifier: CC0-1.0
#ifndef _ADC_STREAM_H_
#define _ADC_STREAM_H_

#include <stdbool.h>
#include <stdint.h>

// The ADC converts by itself, one input after the other, and DMA writes the results in a ring.
#define ADC_STREAM_SAMPLES 2048

// The clock of the ADC is 48 MHz, and `cycles` go from the start of a conversion to the next one, up to 65536. The
// inputs are already prepared.
void adc_stream_start(uint8_t inputs, uint32_t cycles);
void adc_stream_stop(void);
// How many there have been since the start. It wraps.
uint32_t adc_stream_count(void);
uint16_t adc_stream_sample(uint32_t number);

#endif
