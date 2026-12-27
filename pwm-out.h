// SPDX-License-Identifier: CC0-1.0
#ifndef _PWM_OUT_H_
#define _PWM_OUT_H_

#include <stdbool.h>
#include <stdint.h>

/*
 * The PWM of a pin. It counts to `count`, one every `divider` cycles of the system clock, and the pin is high
 * during the first `high`, or low if it is inverted. Two pins of the same slice have the same divider and count.
 */
void pwm_out_set(uint8_t pin, uint8_t divider, uint16_t count, uint16_t high, bool inverted);
// Stays at a level
void pwm_out_hold(uint8_t pin, bool level);
// As it was before, with a pull down
void pwm_out_release(uint8_t pin);

#endif
