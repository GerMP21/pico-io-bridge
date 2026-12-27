// SPDX-License-Identifier: CC0-1.0
#ifndef _CAPTURE_H_
#define _CAPTURE_H_

#include <stdbool.h>
#include <stdint.h>

// The system clock is this one, so that every rate of the protocol is exact
#define CAPTURE_CLOCK_HZ    100000000
#define CAPTURE_CHANNELS    16      // GP0 to GP15
#define CAPTURE_BYTES       (224 * 1024)
// The slowest rate is CAPTURE_CLOCK_HZ divided by this
#define CAPTURE_MAX_DIVIDER (65536 * 32)

enum capture_state { CAPTURE_IDLE, CAPTURE_RUNNING, CAPTURE_DONE, CAPTURE_FAILED };

void capture_init(void);
// Takes `count` bytes, a multiple of 4, with samples of 1 or 2 bytes, starting at the pin `base`. There is
// a sample every `divider` cycles of the clock. Returns false if it can't.
bool capture_start(uint8_t base, uint8_t sample_bytes, uint32_t divider, uint32_t count);
// CAPTURE_FAILED means that some samples were lost, so none is usable
enum capture_state capture_get_state(void);
void capture_stop(void);
const uint8_t *capture_data(void);

#endif
