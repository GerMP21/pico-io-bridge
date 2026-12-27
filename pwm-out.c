// SPDX-License-Identifier: CC0-1.0
#include <hardware/gpio.h>
#include <hardware/pwm.h>

#include "pwm-out.h"

void pwm_out_set(uint8_t pin, uint8_t divider, uint16_t count, uint16_t high, bool inverted)
{
    uint slice = pwm_gpio_to_slice_num(pin);
    pwm_slice_hw_t *hw = &pwm_hw->slice[slice];
    uint32_t div = divider << PWM_CH0_DIV_INT_LSB;
    uint32_t invert = PWM_CH0_CSR_A_INV_BITS << pwm_gpio_to_channel(pin);

    // The count and the level wait for the end of the period, so that no pulse is cut, but the divider doesn't
    if (hw->div != div || !(hw->csr & PWM_CH0_CSR_EN_BITS)) {
        hw_clear_bits(&hw->csr, PWM_CH0_CSR_EN_BITS);
        hw->div = div;
        hw->ctr = 0;
    }
    hw->top = count - 1;
    pwm_set_chan_level(slice, pwm_gpio_to_channel(pin), high);
    if (inverted)
        hw_set_bits(&hw->csr, invert);
    else
        hw_clear_bits(&hw->csr, invert);
    hw_set_bits(&hw->csr, PWM_CH0_CSR_EN_BITS);
    gpio_set_function(pin, GPIO_FUNC_PWM);
}

void pwm_out_hold(uint8_t pin, bool level)
{
    gpio_put(pin, level);
    gpio_set_dir(pin, GPIO_OUT);
    gpio_set_function(pin, GPIO_FUNC_SIO);
}

void pwm_out_release(uint8_t pin)
{
    gpio_deinit(pin);
    gpio_set_dir(pin, GPIO_IN);
    gpio_pull_down(pin);
}
