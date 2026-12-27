// SPDX-License-Identifier: CC0-1.0
#ifndef _TRIGGER_H_
#define _TRIGGER_H_

#include <stdint.h>

#define TRIGGER_STAGES 4

// Finds a sample in the memory of a capture. Each stage looks for one where the channels of the mask have those
// values, after the sample of the previous stage.
struct trigger {
    uint8_t stages;
    uint8_t stage;              // the one that is being looked for
    struct {
        uint16_t mask, value;   // of one sample
    } match[TRIGGER_STAGES];
};

/*
 * Looks in the bytes between @from and @to of a buffer with words. Returns where the sample of the last stage
 * starts, or @to.
 */
uint32_t trigger_find(struct trigger *trigger, const uint8_t *buffer, uint8_t sample_bytes, uint32_t from, uint32_t to);

#endif
