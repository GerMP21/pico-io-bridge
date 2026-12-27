// SPDX-License-Identifier: CC0-1.0
/*
 * The commands of PWM, only for linux/pico-io. The DLN-2 adapter has PWM, but Linux has no driver for it, so these
 * are simpler, and among the ones of GPIO.
 */
#include "dln2.h"
#include "pwm-out.h"

#define DLN2_PWM_REQUEST    DLN2_CMD(0x60, DLN2_MODULE_GPIO)    // u8 channel, u8 on
#define DLN2_PWM_SET        DLN2_CMD(0x61, DLN2_MODULE_GPIO)    // struct dln2_pwm_set

// The system clock is 100 MHz
#define CYCLE_NS    10
#define MAX_COUNT   65535   // one less than the counter can do, so that the pin can always be high
#define MAX_DIVIDER 255

struct dln2_pwm_set {
    uint8_t channel;
    uint8_t enable;
    uint8_t inverted;
    uint32_t period_ns;
    uint32_t high_ns;       // low if it is inverted
} TU_ATTR_PACKED;

// GP2 and GP3 are of the same slice, so they have the same period
static struct {
    uint8_t pin, slice;
    bool requested, enabled;
    uint8_t divider;
    uint16_t count;
} channels[] = { { 2, 1 }, { 3, 1 }, { 10, 5 } };

#define CHANNELS (sizeof(channels) / sizeof(channels[0]))

static void release(uint8_t channel)
{
    if (!channels[channel].requested)
        return;
    pwm_out_release(channels[channel].pin);
    dln2_pin_free(channels[channel].pin, DLN2_MODULE_PWM);
    channels[channel].requested = channels[channel].enabled = false;
}

void dln2_pwm_disconnect(void)
{
    for (uint8_t channel = 0; channel < CHANNELS; channel++)
        release(channel);
}

static bool dln2_pwm_request(struct dln2_slot *slot)
{
    uint8_t *cmd = dln2_slot_header_data(slot);

    DLN2_VERIFY_COMMAND_SIZE(slot, 2);
    if (cmd[0] >= CHANNELS)
        return dln2_response_error(slot, DLN2_RES_INVALID_PIN_NUMBER);
    if (!cmd[1]) {
        release(cmd[0]);
        return dln2_response(slot, 0);
    }
    // The pin doesn't change until there is a signal
    int res = dln2_pin_request(channels[cmd[0]].pin, DLN2_MODULE_PWM);
    if (res)
        return dln2_response_error(slot, res);
    channels[cmd[0]].requested = true;
    return dln2_response(slot, 0);
}

// The period is never longer than what was asked, nor the pulse
static bool dln2_pwm_set(struct dln2_slot *slot)
{
    struct dln2_pwm_set cmd;

    DLN2_VERIFY_COMMAND_SIZE(slot, sizeof(cmd));
    memcpy(&cmd, dln2_slot_header_data(slot), sizeof(cmd));
    if (cmd.channel >= CHANNELS || !channels[cmd.channel].requested)
        return dln2_response_error(slot, DLN2_RES_INVALID_PIN_NUMBER);
    if (!cmd.enable) {
        channels[cmd.channel].enabled = false;
        pwm_out_hold(channels[cmd.channel].pin, cmd.inverted);
        return dln2_response(slot, 0);
    }

    uint32_t cycles = cmd.period_ns / CYCLE_NS;
    uint32_t divider = (cycles + MAX_COUNT - 1) / MAX_COUNT;
    if (cycles < 2 || divider > MAX_DIVIDER || cmd.high_ns > cmd.period_ns)
        return dln2_response_error(slot, DLN2_RES_INVALID_VALUE);
    uint32_t count = cycles / divider, high = cmd.high_ns / CYCLE_NS / divider;

    for (uint8_t i = 0; i < CHANNELS; i++) {
        if (i != cmd.channel && channels[i].enabled && channels[i].slice == channels[cmd.channel].slice &&
            (channels[i].divider != divider || channels[i].count != count))
            return dln2_response_error(slot, DLN2_RES_PIN_IN_USE);
    }
    channels[cmd.channel].enabled = true;
    channels[cmd.channel].divider = divider;
    channels[cmd.channel].count = count;
    pwm_out_set(channels[cmd.channel].pin, divider, count, high > count ? count : high, cmd.inverted);
    return dln2_response(slot, 0);
}

bool dln2_handle_pwm(struct dln2_slot *slot)
{
    switch (dln2_slot_header(slot)->id) {
    case DLN2_PWM_REQUEST:
        return dln2_pwm_request(slot);
    case DLN2_PWM_SET:
        return dln2_pwm_set(slot);
    default:
        return dln2_response_error(slot, DLN2_RES_COMMAND_NOT_SUPPORTED);
    }
}
