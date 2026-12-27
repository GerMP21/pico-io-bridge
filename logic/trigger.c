// SPDX-License-Identifier: CC0-1.0
#include <string.h>
#ifdef PICO_HOST
#define __not_in_flash_func(name) name
#else
#include <pico/platform.h>
#endif

#include "trigger.h"

// Several samples at a time: without the channels that don't matter, a sample is right if the difference is 0,
// and a word that has a 0 in it is found with a subtraction. That can be wrong about which one it is, but not
// about the word.
static const uint32_t *__not_in_flash_func(skip)(const uint32_t *word, const uint32_t *end, uint32_t mask,
                                                 uint32_t value, uint32_t ones)
{
    uint32_t highs = ones << (ones & 0x100 ? 7 : 15);

    while (word < end) {
        uint32_t different = (*word ^ value) & mask;
        if ((different - ones) & ~different & highs)
            break;
        word++;
    }
    return word;
}

uint32_t __not_in_flash_func(trigger_find)(struct trigger *trigger, const uint8_t *buffer, uint8_t sample_bytes,
                                           uint32_t from, uint32_t to)
{
    uint32_t ones = sample_bytes == 1 ? 0x01010101 : 0x00010001;

    while (from < to) {
        uint32_t mask = trigger->match[trigger->stage].mask * ones, value = trigger->match[trigger->stage].value * ones;

        if (!(from % 4)) {
            from = (const uint8_t *)skip((const uint32_t *)(buffer + from), (const uint32_t *)(buffer + to / 4 * 4),
                                         mask, value, ones) - buffer;
            if (from >= to)
                break;
        }
        uint16_t sample = sample_bytes == 1 ? buffer[from] : *(const uint16_t *)(buffer + from);
        if (!((sample ^ value) & mask & (sample_bytes == 1 ? 0xff : 0xffff)) && ++trigger->stage == trigger->stages)
            return from;
        from += sample_bytes;
    }
    return to;
}
