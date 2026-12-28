// SPDX-License-Identifier: CC0-1.0
/*
 * Written in 2021 by Noralf Trønnes <noralf@tronnes.org>
 *
 * To the extent possible under law, the author(s) have dedicated all copyright and related and
 * neighboring rights to this software to the public domain worldwide. This software is
 * distributed without any warranty.
 *
 * You should have received a copy of the CC0 Public Domain Dedication along with this software.
 * If not, see <http://creativecommons.org/publicdomain/zero/1.0/>.
 */

#include <stdio.h>
#include "pico/stdlib.h"
#include "hardware/sync.h"
#include "hardware/timer.h"
#include "dln2.h"

#define LOG1    //printf
#define LOG2    //printf

#define DLN2_GPIO_CMD(cmd)       DLN2_CMD(cmd, DLN2_MODULE_GPIO)

#define DLN2_GPIO_GET_PIN_COUNT         DLN2_GPIO_CMD(0x01)
#define DLN2_GPIO_SET_DEBOUNCE          DLN2_GPIO_CMD(0x04)
#define DLN2_GPIO_PIN_GET_VAL           DLN2_GPIO_CMD(0x0B)
#define DLN2_GPIO_PIN_SET_OUT_VAL       DLN2_GPIO_CMD(0x0C)
#define DLN2_GPIO_PIN_GET_OUT_VAL       DLN2_GPIO_CMD(0x0D)
#define DLN2_GPIO_CONDITION_MET_EV      DLN2_GPIO_CMD(0x0F)
#define DLN2_GPIO_PIN_ENABLE            DLN2_GPIO_CMD(0x10)
#define DLN2_GPIO_PIN_DISABLE           DLN2_GPIO_CMD(0x11)
#define DLN2_GPIO_PIN_SET_DIRECTION     DLN2_GPIO_CMD(0x13)
#define DLN2_GPIO_PIN_GET_DIRECTION     DLN2_GPIO_CMD(0x14)
#define DLN2_GPIO_PIN_SET_EVENT_CFG     DLN2_GPIO_CMD(0x1E)

// The DLN-2 doesn't have these. They are for linux/pico-io.
#define PICO_GPIO_SET_BIAS              DLN2_GPIO_CMD(0x40)
#define PICO_GPIO_SET_DEBOUNCE          DLN2_GPIO_CMD(0x41)
#define PICO_GPIO_GET_ALL               DLN2_GPIO_CMD(0x42)
#define PICO_GPIO_SET_ALL               DLN2_GPIO_CMD(0x43)

#define DLN2_GPIO_EVENT_NONE            0
#define DLN2_GPIO_EVENT_CHANGE          1
#define DLN2_GPIO_EVENT_LVL_HIGH        2
#define DLN2_GPIO_EVENT_LVL_LOW         3

#define DLN2_GPIO_NUM_PINS  29
#define NO_PIN              0xff

#ifdef PICO_DEFAULT_LED_PIN
  #define LED_PIN   PICO_DEFAULT_LED_PIN
#else
  #define LED_PIN   0xff    // out of bounds value that will never match
#endif

#define get_bit(n, var)     ((var >> (n)) & 1U)

#define assign_bit(n, var, val)     \
    do{                             \
        if (val)                    \
            (var) |= 1U << (n);     \
        else                        \
            (var) &= ~(1U << (n));  \
    } while (0)

// The last value that was told to the host
static uint32_t prev_values;
// DLN2_GPIO_EVENT_*
static uint8_t event_types[DLN2_GPIO_NUM_PINS];

// How long a pin must stay without changes, and 0 to announce every edge
static uint32_t debounce_us[DLN2_GPIO_NUM_PINS];
static volatile uint32_t changed_at[DLN2_GPIO_NUM_PINS];
// Pins that have changed and may still be bouncing
static volatile uint32_t bouncing;

struct dln2_gpio_event {
    uint8_t gpio;
    uint8_t value : 1;
    uint8_t lost : 1;           // there was no room for some before this one
};

// The interrupt writes and the main loop reads. The indexes only grow, and wrap at 2^32.
#define DLN2_GPIO_MAX_EVENTS    1024    // power of two
static struct dln2_gpio_event dln2_gpio_events[DLN2_GPIO_MAX_EVENTS];
static volatile uint32_t dln2_gpio_events_written;
static volatile uint32_t dln2_gpio_events_read;
// Whether some were lost since the last one in the queue
static bool dln2_gpio_events_lost;
uint16_t dln2_gpio_event_count;

static const char *dln2_gpio_id_to_name(uint16_t id)
{
    switch (id) {
    case DLN2_GPIO_GET_PIN_COUNT:
        return "GPIO_GET_PIN_COUNT";
    case DLN2_GPIO_SET_DEBOUNCE:
        return "GPIO_SET_DEBOUNCE";
    case DLN2_GPIO_PIN_GET_VAL:
        return "GPIO_PIN_GET_VAL";
    case DLN2_GPIO_PIN_SET_OUT_VAL:
        return "GPIO_PIN_SET_OUT_VAL";
    case DLN2_GPIO_PIN_GET_OUT_VAL:
        return "GPIO_PIN_GET_OUT_VAL";
    case DLN2_GPIO_CONDITION_MET_EV:
        return "GPIO_CONDITION_MET_EV";
    case DLN2_GPIO_PIN_ENABLE:
        return "GPIO_PIN_ENABLE";
    case DLN2_GPIO_PIN_DISABLE:
        return "GPIO_PIN_DISABLE";
    case DLN2_GPIO_PIN_SET_DIRECTION:
        return "GPIO_PIN_SET_DIRECTION";
    case DLN2_GPIO_PIN_GET_DIRECTION:
        return "GPIO_PIN_GET_DIRECTION";
    case DLN2_GPIO_PIN_SET_EVENT_CFG:
        return "GPIO_PIN_SET_EVENT_CFG";
    }
    return NULL;
}

static int dln2_gpio_slot_pin_val(struct dln2_slot *slot, uint8_t *val)
{
    size_t len = dln2_slot_header_data_size(slot);
    if ((!val && len != 2) || (val && len != 3))
        return -1;

    void *data = dln2_slot_header_data(slot);
    uint16_t *pin = data;
    if (*pin > (DLN2_GPIO_NUM_PINS - 1))
        return -1;

    if (val)
        *val = *(uint8_t *)(data + 2);

    const struct dln2_header *hdr = dln2_slot_header(slot);
    const char *name = dln2_gpio_id_to_name(hdr->id);
    if (name)
        LOG1("\n%s: ", name);
    else
        LOG1("DLN_GPIO UNKNOWN 0x%02x: ", hdr->id);
    LOG1("pin=%u val=%d\n", *pin, val ? *val : -1);

    return *pin;
}

#define DLN2_GPIO_GET_PIN_VERIFY(_slot, _pin, _val)                     \
    (_pin) = dln2_gpio_slot_pin_val((_slot), (_val));                   \
    if ((_pin) < 0 || !dln2_pin_is_requested((_pin), DLN2_MODULE_GPIO))     \
        return dln2_response_error((_slot), DLN2_RES_INVALID_PIN_NUMBER)

static bool dln2_gpio_response_pin_val(struct dln2_slot *slot, uint16_t pin, uint8_t *val)
{
    uint8_t *data = dln2_slot_response_data(slot);
    put_unaligned_le16(pin, data);
    if (val)
        data[2] = *val;

    LOG1("GPIO RSP: pin=%u val=%d\n", pin, val ? *val : -1);

    return dln2_response(slot, val ? 3 : 2);
}

// Starts or stops the interrupts of a pin
static void dln2_gpio_configure_events(uint pin, uint8_t type)
{
    uint32_t edges = 0;

    gpio_set_irq_enabled(pin, GPIO_IRQ_LEVEL_LOW | GPIO_IRQ_LEVEL_HIGH | GPIO_IRQ_EDGE_FALL | GPIO_IRQ_EDGE_RISE, false);
    // The ones that are waiting are not for the next program that asks for events
    if (type == DLN2_GPIO_EVENT_NONE) {
        for (uint32_t i = dln2_gpio_events_read; i != dln2_gpio_events_written; i++) {
            if (dln2_gpio_events[i % DLN2_GPIO_MAX_EVENTS].gpio == pin)
                dln2_gpio_events[i % DLN2_GPIO_MAX_EVENTS].gpio = NO_PIN;
        }
    }
    uint32_t ints = save_and_disable_interrupts();
    bouncing &= ~(1u << pin);
    assign_bit(pin, prev_values, gpio_get(pin));
    event_types[pin] = type;
    restore_interrupts(ints);

    if (type == DLN2_GPIO_EVENT_CHANGE || type == DLN2_GPIO_EVENT_LVL_HIGH)
        edges |= GPIO_IRQ_EDGE_RISE;
    if (type == DLN2_GPIO_EVENT_CHANGE || type == DLN2_GPIO_EVENT_LVL_LOW)
        edges |= GPIO_IRQ_EDGE_FALL;
    // Any edge starts the time again
    if (edges && debounce_us[pin])
        edges = GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL;
    if (edges)
        gpio_set_irq_enabled(pin, edges, true);
}

// The pin is as when the board starts
static void dln2_gpio_reset_pin(uint pin)
{
    dln2_gpio_configure_events(pin, DLN2_GPIO_EVENT_NONE);
    debounce_us[pin] = 0;
    if (pin != LED_PIN) {
        gpio_deinit(pin);
        gpio_pull_down(pin);
    }
}

void dln2_gpio_disconnect(void)
{
    for (uint pin = 0; pin < DLN2_GPIO_NUM_PINS; pin++) {
        if (!dln2_pin_is_requested(pin, DLN2_MODULE_GPIO))
            continue;
        dln2_pin_free(pin, DLN2_MODULE_GPIO);
        dln2_gpio_reset_pin(pin);
        if (pin == LED_PIN)
            gpio_put(pin, 0);
    }
}

static bool dln2_gpio_pin_enable(struct dln2_slot *slot, bool enable)
{
    int pin = dln2_gpio_slot_pin_val(slot, NULL);
    if (pin < 0)
        return dln2_response_error(slot, DLN2_RES_INVALID_PIN_NUMBER);

    LOG1("%s: pin=%u enable=%u\n", __func__, pin, enable);
    if (enable) {
        int res = dln2_pin_request(pin, DLN2_MODULE_GPIO);
        if (res)
            return dln2_response_error(slot, res);

        enum gpio_function fn = gpio_get_function(pin);
        LOG1("    gpio_get_function=%u\n", fn);

        debounce_us[pin] = 0;
        if (pin != LED_PIN) {
            gpio_init(pin);
            gpio_pull_down(pin); // Some other function could have changed this (adc)
        }
    } else {
        int res = dln2_pin_free(pin, DLN2_MODULE_GPIO);
        if (res)
            return dln2_response_error(slot, res);
        dln2_gpio_reset_pin(pin);
    }
    return dln2_response(slot, 0);
}

static bool dln2_gpio_pin_set_event_cfg(struct dln2_slot *slot)
{
    struct {
        uint16_t pin;
        uint8_t type;
        uint16_t period;
    } TU_ATTR_PACKED *cmd = dln2_slot_header_data(slot);

    DLN2_VERIFY_COMMAND_SIZE(slot, sizeof(*cmd));

    LOG1("\nDLN2_GPIO_PIN_SET_EVENT_CFG: pin=%u type=%u period=%u\n", cmd->pin, cmd->type, cmd->period);

    if (!dln2_pin_is_requested(cmd->pin, DLN2_MODULE_GPIO))
        return dln2_response_error(slot, DLN2_RES_INVALID_PIN_NUMBER);

    if (cmd->period)
        return dln2_response_error(slot, DLN2_RES_INVALID_EVENT_PERIOD);

    if (cmd->pin == LED_PIN)
        return dln2_response_error(slot, DLN2_RES_INVALID_VALUE);

    // The Linux driver only uses CHANGE, so we don't know which edge(s) it actually cares about. It doesn't
    // use LVL_HIGH and LVL_LOW, maybe because they were mistaken to be only level interrupts, but with
    // period=0 they are actually edge interrupts according to the docs:
    // http://dlnware.com/dll/DLN_GPIO_EVENT_LEVEL_HIGH-Events
    if (cmd->type > DLN2_GPIO_EVENT_LVL_LOW)
        return dln2_response_error(slot, DLN2_RES_INVALID_EVENT_TYPE);
    dln2_gpio_configure_events(cmd->pin, cmd->type);

    return dln2_response(slot, 0);
}

static bool dln2_gpio_set_bias(struct dln2_slot *slot)
{
    uint8_t bias;
    int pin;

    DLN2_GPIO_GET_PIN_VERIFY(slot, pin, &bias);
    if (bias > 2)
        return dln2_response_error(slot, DLN2_RES_INVALID_VALUE);
    // 0 for none, 1 for up and 2 for down
    gpio_set_pulls(pin, bias == 1, bias == 2);
    return dln2_response(slot, 0);
}

static bool dln2_gpio_set_debounce(struct dln2_slot *slot)
{
    struct {
        uint16_t pin;
        uint32_t us;
    } TU_ATTR_PACKED *cmd = dln2_slot_header_data(slot);

    DLN2_VERIFY_COMMAND_SIZE(slot, sizeof(*cmd));
    if (!dln2_pin_is_requested(cmd->pin, DLN2_MODULE_GPIO))
        return dln2_response_error(slot, DLN2_RES_INVALID_PIN_NUMBER);
    // Half of what the clock counts, so that it is never confused with the past
    if (cmd->us > INT32_MAX)
        return dln2_response_error(slot, DLN2_RES_INVALID_VALUE);

    uint8_t type = event_types[cmd->pin];
    if (type != DLN2_GPIO_EVENT_NONE)
        gpio_set_irq_enabled(cmd->pin, GPIO_IRQ_EDGE_FALL | GPIO_IRQ_EDGE_RISE, false);
    debounce_us[cmd->pin] = cmd->us;
    if (type != DLN2_GPIO_EVENT_NONE)
        dln2_gpio_configure_events(cmd->pin, type);
    return dln2_response(slot, 0);
}

// Changes several pins in the same cycle. It ignores the ones that the host hasn't asked for.
static bool dln2_gpio_set_all(struct dln2_slot *slot)
{
    struct {
        uint32_t mask;
        uint32_t values;
    } TU_ATTR_PACKED *cmd = dln2_slot_header_data(slot);

    DLN2_VERIFY_COMMAND_SIZE(slot, sizeof(*cmd));
    uint32_t mask = 0;
    for (uint pin = 0; pin < DLN2_GPIO_NUM_PINS; pin++) {
        if (get_bit(pin, cmd->mask) && dln2_pin_is_requested(pin, DLN2_MODULE_GPIO))
            mask |= 1u << pin;
    }
    gpio_put_masked(mask, cmd->values);
    return dln2_response(slot, 0);
}

bool dln2_handle_gpio(struct dln2_slot *slot)
{
    struct dln2_header *hdr = dln2_slot_header(slot);
    uint8_t val;
    int pin;

    switch (hdr->id) {
    case DLN2_GPIO_GET_PIN_COUNT:
        LOG1("DLN2_GPIO_GET_PIN_COUNT\n");
        if (dln2_slot_header_data_size(slot))
            return dln2_response_error(slot, DLN2_RES_INVALID_COMMAND_SIZE);
        return dln2_response_u16(slot, DLN2_GPIO_NUM_PINS);
    case DLN2_GPIO_SET_DEBOUNCE:
        // The Linux driver can set the default debounce value, but it does not enable it for the pin?!
        // The DLN-2 adapter does not support debounce, but 4M and 4S do.
        LOG1("DLN2_GPIO_SET_DEBOUNCE\n");
        return dln2_response_error(slot, DLN2_RES_COMMAND_NOT_SUPPORTED);
    case DLN2_GPIO_PIN_GET_VAL:
        DLN2_GPIO_GET_PIN_VERIFY(slot, pin, NULL);
        val = gpio_get(pin);
        return dln2_gpio_response_pin_val(slot, pin, &val);
    case DLN2_GPIO_PIN_SET_OUT_VAL:
        DLN2_GPIO_GET_PIN_VERIFY(slot, pin, &val);
        gpio_put(pin, val);
        return dln2_gpio_response_pin_val(slot, pin, NULL);
    case DLN2_GPIO_PIN_GET_OUT_VAL:
        DLN2_GPIO_GET_PIN_VERIFY(slot, pin, NULL);
        val = gpio_get_out_level(pin);
        return dln2_gpio_response_pin_val(slot, pin, &val);
    case DLN2_GPIO_PIN_ENABLE:
        return dln2_gpio_pin_enable(slot, true);
    case DLN2_GPIO_PIN_DISABLE:
        return dln2_gpio_pin_enable(slot, false);
    case DLN2_GPIO_PIN_SET_DIRECTION:
        DLN2_GPIO_GET_PIN_VERIFY(slot, pin, &val);
        if (pin == LED_PIN && !val)
            return dln2_response_error(slot, DLN2_RES_INVALID_VALUE);
        gpio_set_dir(pin, val);
        return dln2_gpio_response_pin_val(slot, pin, NULL);
    case DLN2_GPIO_PIN_GET_DIRECTION:
        DLN2_GPIO_GET_PIN_VERIFY(slot, pin, NULL);
        val = gpio_get_dir(pin);
        return dln2_gpio_response_pin_val(slot, pin, &val);
    case DLN2_GPIO_PIN_SET_EVENT_CFG:
        return dln2_gpio_pin_set_event_cfg(slot);
    case PICO_GPIO_SET_BIAS:
        return dln2_gpio_set_bias(slot);
    case PICO_GPIO_SET_DEBOUNCE:
        return dln2_gpio_set_debounce(slot);
    case PICO_GPIO_GET_ALL:
        if (dln2_slot_header_data_size(slot))
            return dln2_response_error(slot, DLN2_RES_INVALID_COMMAND_SIZE);
        return dln2_response_u32(slot, gpio_get_all());
    case PICO_GPIO_SET_ALL:
        return dln2_gpio_set_all(slot);
    default:
        // The rest are 0x50 to 0x5f, and 0x60 to 0x6f
        return (hdr->id & 0xf0) == 0x60 ? dln2_handle_pwm(slot) : dln2_handle_onewire(slot);
    }
}

static bool dln2_gpio_queue_event(struct dln2_gpio_event *event)
{
    struct {
        uint16_t count;
        uint8_t type;
        uint16_t pin;
        uint8_t value;
    } TU_ATTR_PACKED *ev;

    LOG1("%s(gpio=%u, value=%u)\n", __func__, event->gpio, event->value);

    struct dln2_slot *slot = dln2_get_slot();
    if (!slot) {
        LOG1("Run out of slots!\n");
        LOG2("-\n");
        return false;
    }

    struct dln2_header *hdr = dln2_slot_header(slot);
    hdr->size = sizeof(*hdr) + sizeof(*ev);
    hdr->id = DLN2_GPIO_CONDITION_MET_EV;
    hdr->echo = 0;
    hdr->handle = DLN2_HANDLE_EVENT;

    ev = dln2_slot_header_data(slot);
    // The Linux driver ignores count and type. The one of linux/pico-io looks at the type.
    ev->count = dln2_gpio_event_count;
    ev->type = event->lost;
    ev->pin = event->gpio;
    ev->value = event->value;

    dln2_print_slot(slot);
    dln2_queue_slot_in(slot);

    return true;
}

// Interrupts must be disabled, or be in one
static void dln2_gpio_add_event(uint gpio, bool value)
{
    assign_bit(gpio, prev_values, value);
    dln2_gpio_event_count++;

    if (dln2_gpio_events_written - dln2_gpio_events_read == DLN2_GPIO_MAX_EVENTS) {
        LOG1("dln2_gpio_events is FULL\n");
        dln2_gpio_events_lost = true;
        return;
    }

    struct dln2_gpio_event *event = &dln2_gpio_events[dln2_gpio_events_written % DLN2_GPIO_MAX_EVENTS];
    event->gpio = gpio;
    event->value = value;
    event->lost = dln2_gpio_events_lost;
    dln2_gpio_events_lost = false;
    // The event must be complete before the main loop can see it
    __compiler_memory_barrier();
    dln2_gpio_events_written++;
}

// Announces the pins that have stopped bouncing
static void dln2_gpio_debounce(void)
{
    for (uint pin = 0; bouncing >> pin; pin++) {
        uint32_t ints = save_and_disable_interrupts();
        if (get_bit(pin, bouncing) && time_us_32() - changed_at[pin] >= debounce_us[pin]) {
            bool value = gpio_get(pin);
            bouncing &= ~(1u << pin);
            if (value != get_bit(pin, prev_values)) {
                if (event_types[pin] == DLN2_GPIO_EVENT_CHANGE ||
                    event_types[pin] == (value ? DLN2_GPIO_EVENT_LVL_HIGH : DLN2_GPIO_EVENT_LVL_LOW))
                    dln2_gpio_add_event(pin, value);
                else
                    assign_bit(pin, prev_values, value);
            }
        }
        restore_interrupts(ints);
    }
}

void dln2_gpio_task(void)
{
    if (bouncing)
        dln2_gpio_debounce();

    while (dln2_gpio_events_read != dln2_gpio_events_written) {
        struct dln2_gpio_event *event = &dln2_gpio_events[dln2_gpio_events_read % DLN2_GPIO_MAX_EVENTS];
        // Without a free slot it waits for the next time
        if (event->gpio != NO_PIN && !dln2_gpio_queue_event(event))
            break;
        dln2_gpio_events_read++;
    }
}

static void dln2_gpio_irq_callback(uint gpio, uint32_t events)
{
    if (gpio >= DLN2_GPIO_NUM_PINS)
        return;

    bool rise = events & GPIO_IRQ_EDGE_RISE, fall = events & GPIO_IRQ_EDGE_FALL;

    LOG1("%s: gpio=%u events=0x%x\n", __func__, gpio, events);

    if (!rise && !fall)
        return;

    if (debounce_us[gpio]) {
        changed_at[gpio] = time_us_32();
        bouncing |= 1u << gpio;
        return;
    }

    if (event_types[gpio] != DLN2_GPIO_EVENT_CHANGE) {
        dln2_gpio_add_event(gpio, rise);
        return;
    }

    if (rise && fall) {
        // A pulse that was shorter than the time to get here
        bool prev = get_bit(gpio, prev_values);
        dln2_gpio_add_event(gpio, !prev);
        dln2_gpio_add_event(gpio, prev);
        // It has changed again
        rise = gpio_get(gpio);
    }

    // The previous event could have told this one already
    if (get_bit(gpio, prev_values) != rise)
        dln2_gpio_add_event(gpio, rise);
}

void dln2_gpio_init(void)
{
    gpio_set_irq_callback(&dln2_gpio_irq_callback);
    irq_set_enabled(IO_IRQ_BANK0, true);
}
