// SPDX-License-Identifier: CC0-1.0
// A 1-Wire bus made with the PIO, so that interrupts don't change its times. One bit at a time.
#ifndef _ONEWIRE_H_
#define _ONEWIRE_H_

#include <stdbool.h>
#include <stdint.h>

void onewire_start(uint8_t pin);
void onewire_stop(void);

// Nothing is being sent, and the last bit has ended
bool onewire_is_idle(void);

// Only when it is idle. It gives two bits: 0 if a device answered, and the level of the line at the end
void onewire_reset(void);

// Sends a bit, if there is room for it. Each one also reads the line: to read, send a 1
bool onewire_put(bool bit);

// The next bit that was read, or -1
int onewire_get(void);

#endif
