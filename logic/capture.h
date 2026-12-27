// SPDX-License-Identifier: CC0-1.0
#ifndef _CAPTURE_H_
#define _CAPTURE_H_

#include <stdbool.h>
#include <stdint.h>
#include "trigger.h"

// The system clock is this one, so that every rate of the protocol is exact
#define CAPTURE_CLOCK_HZ    100000000
#define CAPTURE_CHANNELS    16      // GP0 to GP15
// The buffer is a ring of blocks while it waits for a trigger. A capture is one block shorter, because the
// ring can only stop at the end of a block.
#define CAPTURE_BLOCKS      64
#define CAPTURE_BLOCK_BYTES 3584
#define CAPTURE_RING_BYTES  (CAPTURE_BLOCKS * CAPTURE_BLOCK_BYTES)
#define CAPTURE_BYTES       (CAPTURE_RING_BYTES - CAPTURE_BLOCK_BYTES)
// The slowest rate is CAPTURE_CLOCK_HZ divided by this
#define CAPTURE_MAX_DIVIDER (65536 * 32)
// Each word of memory has to be compared with the trigger before the next ones fill the ring, and the rest of the
// board has to work meanwhile. This is 20 MHz with 8 channels, and 10 MHz with 16.
#define CAPTURE_TRIGGER_WORD_CYCLES 20

enum capture_state { CAPTURE_IDLE, CAPTURE_RUNNING, CAPTURE_DONE, CAPTURE_FAILED };

void capture_init(void);
// Takes `count` bytes, a multiple of 4, with samples of 1 or 2 bytes, starting at the pin `base`. There is
// a sample every `divider` cycles of the clock. Returns false if it can't.
bool capture_start(uint8_t base, uint8_t sample_bytes, uint32_t divider, uint32_t count);
// The same, with `before` of those bytes from before the sample where the trigger ends
bool capture_start_triggered(uint8_t base, uint8_t sample_bytes, uint32_t divider, uint32_t count,
                             const struct trigger *trigger, uint32_t before);
// CAPTURE_FAILED means that some samples were lost, so none is usable
enum capture_state capture_get_state(void);
void capture_stop(void);
// Of one byte of the capture. The whole sample is after it.
const uint8_t *capture_data(uint32_t offset);

#endif
