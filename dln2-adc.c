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
#include "hardware/adc.h"
#include "adc-stream.h"
#include "dln2.h"

#define LOG1    //printf

#define DLN2_ADC_CMD(cmd)   ((DLN2_MODULE_ADC << 8) | (cmd))

#define DLN2_ADC_GET_CHANNEL_COUNT      DLN2_ADC_CMD(0x01)
#define DLN2_ADC_ENABLE                 DLN2_ADC_CMD(0x02)
#define DLN2_ADC_DISABLE                DLN2_ADC_CMD(0x03)
#define DLN2_ADC_CHANNEL_ENABLE         DLN2_ADC_CMD(0x05)
#define DLN2_ADC_CHANNEL_DISABLE        DLN2_ADC_CMD(0x06)
#define DLN2_ADC_SET_RESOLUTION         DLN2_ADC_CMD(0x08)
#define DLN2_ADC_CHANNEL_GET_VAL        DLN2_ADC_CMD(0x0A)
#define DLN2_ADC_CHANNEL_GET_ALL_VAL    DLN2_ADC_CMD(0x0B)
#define DLN2_ADC_CHANNEL_SET_CFG        DLN2_ADC_CMD(0x0C)
#define DLN2_ADC_CONDITION_MET_EV       DLN2_ADC_CMD(0x10)
// Only for linux/pico-io. They are not from the DLN-2 adapter.
#define DLN2_ADC_PICO_READ              DLN2_ADC_CMD(0x40)
#define DLN2_ADC_PICO_START             DLN2_ADC_CMD(0x41)  // struct dln2_adc_start
#define DLN2_ADC_PICO_STOP              DLN2_ADC_CMD(0x42)
#define DLN2_ADC_PICO_SAMPLES_EV        DLN2_ADC_CMD(0x43)  // struct dln2_adc_samples

// The ADC has the pins, a third of the supply of the board in GP29, and the temperature
#define DLN2_ADC_PICO_SUPPLY            3
#define DLN2_ADC_PICO_TEMPERATURE       4
#define DLN2_ADC_PICO_SAMPLES           16
// 50,000 conversions per second in total
#define DLN2_ADC_MIN_CYCLES             960
#define DLN2_ADC_MAX_CYCLES             65536

#define DLN2_ADC_EVENT_NONE         0
#define DLN2_ADC_EVENT_ALWAYS       5

#define DLN2_ADC_NUM_CHANNELS   3
#define DLN2_ADC_MAX_CHANNELS   8
//#define DLN2_ADC_DATA_BITS      10

struct dln2_adc_port_chan {
    uint8_t port;
    uint8_t chan;
} TU_ATTR_PACKED;

struct dln2_adc_get_all_vals {
    uint16_t channel_mask;
    uint16_t values[DLN2_ADC_MAX_CHANNELS];
} TU_ATTR_PACKED;

static repeating_timer_t dln2_adc_event_timer;
static volatile bool dln2_adc_event_due;    // the timer asks for one, and dln2_adc_task() sends it

static uint16_t dln2_adc_read(uint input)
{
    // While it is off a reading never ends
    adc_init();
    adc_select_input(input);
    // The Linux driver has a fixed 10-bit resolution
    // It is possible to return the full value, but userspace might choke on the out of bounds value
    return adc_read() >> 2;
}

static void dln2_adc_disable(void)
{
    cancel_repeating_timer(&dln2_adc_event_timer);
    dln2_adc_event_due = false;
    for (uint pin = 26; pin <= 28; pin++) {
        if (dln2_pin_is_requested(pin, DLN2_MODULE_ADC))
            dln2_pin_free(pin, DLN2_MODULE_ADC);
    }
}

static bool dln2_adc_channel_enable(struct dln2_slot *slot, bool enable)
{
    struct dln2_adc_port_chan *port_chan = dln2_slot_header_data(slot);

    DLN2_VERIFY_COMMAND_SIZE(slot, sizeof(*port_chan));
    LOG1("%s: port=%u chan=%u\n", enable ? "DLN2_ADC_CHANNEL_ENABLE" : "DLN2_ADC_CHANNEL_DISABLE", port_chan->port, port_chan->chan);

    if (port_chan->chan >= DLN2_ADC_NUM_CHANNELS)
        return dln2_response_error(slot, DLN2_RES_INVALID_CHANNEL_NUMBER);

    uint16_t pin = port_chan->chan + 26;

    if (enable) {
        int res = dln2_pin_request(pin, DLN2_MODULE_ADC);
        if (res)
            return dln2_response_error(slot, res);

        adc_gpio_init(pin);
    } else if (dln2_pin_is_requested(pin, DLN2_MODULE_ADC)) {
        int res = dln2_pin_free(pin, DLN2_MODULE_ADC);
        if (res)
            return dln2_response_error(slot, res);

        gpio_set_function(pin, GPIO_FUNC_NULL);
    }

    return dln2_response(slot, 0);
}

static bool dln2_adc_enable(struct dln2_slot *slot, bool enable)
{
    uint8_t *port = dln2_slot_header_data(slot);
    uint16_t conflict = 0;

    DLN2_VERIFY_COMMAND_SIZE(slot, sizeof(*port));
    LOG1("%s: port=%u\n", enable ? "DLN2_ADC_ENABLE" : "DLN2_ADC_DISABLE", *port);

    if (!enable)
        dln2_adc_disable();

    put_unaligned_le16(conflict, dln2_slot_response_data(slot));
    return dln2_response(slot, sizeof(conflict));
}

static bool dln2_adc_channel_get_val(struct dln2_slot *slot)
{
    struct dln2_adc_port_chan *port_chan = dln2_slot_header_data(slot);

    DLN2_VERIFY_COMMAND_SIZE(slot, sizeof(*port_chan));
    LOG1("DLN2_ADC_CHANNEL_GET_VAL: port=%u chan=%u\n", port_chan->port, port_chan->chan);

    if (port_chan->chan >= DLN2_ADC_NUM_CHANNELS)
        return dln2_response_error(slot, DLN2_RES_INVALID_CHANNEL_NUMBER);

    uint16_t value = dln2_adc_read(port_chan->chan);
    put_unaligned_le16(value, dln2_slot_response_data(slot));
    return dln2_response(slot, sizeof(value));
}

static bool dln2_adc_channel_get_all_val(struct dln2_slot *slot)
{
    uint8_t *port = dln2_slot_header_data(slot);
    uint16_t *channel_mask = dln2_slot_response_data(slot);
    uint16_t *values = channel_mask + 1;
    size_t len = sizeof(uint16_t) * (DLN2_ADC_MAX_CHANNELS + 1);

    DLN2_VERIFY_COMMAND_SIZE(slot, sizeof(*port));
    LOG1("DLN2_ADC_CHANNEL_GET_ALL_VAL: port=%u\n", *port);

    // zero the buffer to ease debugging
    memset(channel_mask, 0, len);

    // The Linux driver ignores channel_mask
    put_unaligned_le16(0x0000, channel_mask);

    // Sample time: 3x 2us ~= 6us
    for (uint i = 0; i < DLN2_ADC_NUM_CHANNELS; i++) {
        values[i] = dln2_adc_read(i);
    }

    return dln2_response(slot, len);
}

static void dln2_adc_send_event(void)
{
    // the Linux driver ignores these values entirely...
    struct {
        uint16_t count;
        uint8_t port;
        uint8_t chan;
        uint16_t value;
        uint8_t type;
    } TU_ATTR_PACKED *event;

    // Without a free slot it waits for the next time
    struct dln2_slot *slot = dln2_get_slot();
    if (!slot)
        return;
    dln2_adc_event_due = false;

    struct dln2_header *hdr = dln2_slot_header(slot);
    hdr->size = sizeof(*hdr) + sizeof(*event);
    hdr->id = DLN2_ADC_CONDITION_MET_EV;
    hdr->echo = 0;
    hdr->handle = DLN2_HANDLE_EVENT;

    event = dln2_slot_header_data(slot);
    event->count = 0;
    event->port = 0;
    event->chan = 0;
    event->value = 0;
    event->type = 0;

    dln2_print_slot(slot);
    dln2_queue_slot_in(slot);
}

// In an interrupt, so it can't touch the slots
static bool dln2_adc_event_timer_callback(repeating_timer_t *rt) {
    dln2_adc_event_due = true;
    return true; // keep repeating
}

static bool dln2_adc_channel_set_cfg(struct dln2_slot *slot)
{
    struct {
        struct dln2_adc_port_chan port_chan;
        uint8_t type;
        uint16_t period;
        uint16_t low;
        uint16_t high;
    } TU_ATTR_PACKED *cfg = dln2_slot_header_data(slot);

    DLN2_VERIFY_COMMAND_SIZE(slot, sizeof(*cfg));

    LOG1("DLN2_ADC_CHANNEL_SET_CFG: port=%u chan=%u type=%u period=%ums low=%u high=%u\n",
         cfg->port_chan.port, cfg->port_chan.chan, cfg->type, cfg->period, cfg->low, cfg->high);

    if (cfg->type != DLN2_ADC_EVENT_NONE && cfg->type != DLN2_ADC_EVENT_ALWAYS) {
        LOG1("ADC event type not implemented\n");
        return dln2_response_error(slot, DLN2_RES_NOT_IMPLEMENTED);
    }

    if (cfg->type == DLN2_ADC_EVENT_ALWAYS && !cfg->period)
        return dln2_response_error(slot, DLN2_RES_INVALID_EVENT_PERIOD);

    // Without this the last timer would go on forever
    cancel_repeating_timer(&dln2_adc_event_timer);
    // a single event
    dln2_adc_event_due = cfg->type == DLN2_ADC_EVENT_NONE && !cfg->period;

    if (cfg->type == DLN2_ADC_EVENT_ALWAYS) {
        // negative timeout means exact delay (rather than delay between callbacks)
        if (!add_repeating_timer_us(-1000 * cfg->period, dln2_adc_event_timer_callback, NULL, &dln2_adc_event_timer)) {
            LOG1("ADC: Failed to add timer\n");
            // what must happen for this to fail?
            return dln2_response_error(slot, DLN2_RES_FAIL);
        }
    }

    return dln2_response(slot, 0);
}

// With 12 bits, as the average of several samples
static bool dln2_adc_pico_read(struct dln2_slot *slot)
{
    struct dln2_adc_port_chan *port_chan = dln2_slot_header_data(slot);
    uint32_t sum = 0;

    DLN2_VERIFY_COMMAND_SIZE(slot, sizeof(*port_chan));
    uint8_t chan = port_chan->chan;
    if (port_chan->port)
        return dln2_response_error(slot, DLN2_RES_INVALID_PORT_NUMBER);
    if (chan > DLN2_ADC_PICO_TEMPERATURE)
        return dln2_response_error(slot, DLN2_RES_INVALID_CHANNEL_NUMBER);

    // The pin is only taken while it is read, so that it can be GPIO at any other time
    if (chan < DLN2_ADC_NUM_CHANNELS) {
        int res = dln2_pin_request(26 + chan, DLN2_MODULE_ADC);
        if (res)
            return dln2_response_error(slot, res);
    }
    adc_init();
    if (chan == DLN2_ADC_PICO_TEMPERATURE)
        adc_set_temp_sensor_enabled(true);
    else
        adc_gpio_init(26 + chan);
    adc_select_input(chan);
    // The pull resistor of the pin was just turned off, or the sensor turned on
    busy_wait_us_32(chan == DLN2_ADC_PICO_TEMPERATURE ? 1000 : 20);

    for (uint i = 0; i < DLN2_ADC_PICO_SAMPLES; i++)
        sum += adc_read();

    if (chan == DLN2_ADC_PICO_TEMPERATURE)
        adc_set_temp_sensor_enabled(false);
    if (chan < DLN2_ADC_NUM_CHANNELS)
        dln2_pin_free(26 + chan, DLN2_MODULE_ADC);
    return dln2_response_u16(slot, (sum + DLN2_ADC_PICO_SAMPLES / 2) / DLN2_ADC_PICO_SAMPLES);
}

struct dln2_adc_start {
    uint8_t port;
    uint8_t inputs;     // a bit for each one, up to the temperature
    uint32_t cycles;    // of 48 MHz, for each conversion
} TU_ATTR_PACKED;

struct dln2_adc_samples {
    uint32_t number;    // of the first one, since the start. What is missing was lost
    uint16_t values[120];
} TU_ATTR_PACKED;

static uint8_t dln2_adc_inputs;     // zero while it doesn't record
static uint8_t dln2_adc_inputs_count;
static uint32_t dln2_adc_sent, dln2_adc_sent_at;

static void dln2_adc_free_inputs(uint8_t inputs)
{
    for (uint i = 0; i < DLN2_ADC_NUM_CHANNELS; i++) {
        if (inputs & 1 << i)
            dln2_pin_free(26 + i, DLN2_MODULE_ADC);
    }
    if (inputs & 1 << DLN2_ADC_PICO_TEMPERATURE)
        adc_set_temp_sensor_enabled(false);
}

static void dln2_adc_stop_recording(void)
{
    if (!dln2_adc_inputs)
        return;
    adc_stream_stop();
    dln2_adc_free_inputs(dln2_adc_inputs);
    dln2_adc_inputs = 0;
}

void dln2_adc_disconnect(void)
{
    dln2_adc_stop_recording();
    dln2_adc_disable();
}

static bool dln2_adc_pico_start(struct dln2_slot *slot)
{
    struct dln2_adc_start cmd;

    DLN2_VERIFY_COMMAND_SIZE(slot, sizeof(cmd));
    memcpy(&cmd, dln2_slot_header_data(slot), sizeof(cmd));
    if (cmd.port)
        return dln2_response_error(slot, DLN2_RES_INVALID_PORT_NUMBER);
    if (!cmd.inputs || cmd.inputs >> (DLN2_ADC_PICO_TEMPERATURE + 1))
        return dln2_response_error(slot, DLN2_RES_INVALID_CHANNEL_NUMBER);
    if (cmd.cycles < DLN2_ADC_MIN_CYCLES || cmd.cycles > DLN2_ADC_MAX_CYCLES)
        return dln2_response_error(slot, DLN2_RES_INVALID_VALUE);

    for (uint i = 0; i < DLN2_ADC_NUM_CHANNELS; i++) {
        int res = cmd.inputs & 1 << i ? dln2_pin_request(26 + i, DLN2_MODULE_ADC) : 0;
        if (res) {
            dln2_adc_free_inputs(cmd.inputs & ((1 << i) - 1));
            return dln2_response_error(slot, res);
        }
    }
    adc_init();
    for (uint i = 0; i < DLN2_ADC_PICO_TEMPERATURE; i++) {
        if (cmd.inputs & 1 << i)
            adc_gpio_init(26 + i);
    }
    if (cmd.inputs & 1 << DLN2_ADC_PICO_TEMPERATURE)
        adc_set_temp_sensor_enabled(true);
    busy_wait_us_32(cmd.inputs & 1 << DLN2_ADC_PICO_TEMPERATURE ? 1000 : 20);

    dln2_adc_inputs = cmd.inputs;
    dln2_adc_inputs_count = __builtin_popcount(cmd.inputs);
    dln2_adc_sent = 0;
    dln2_adc_sent_at = time_us_32();
    adc_stream_start(cmd.inputs, cmd.cycles);
    return dln2_response(slot, 0);
}

void dln2_adc_task(void)
{
    if (dln2_adc_event_due)
        dln2_adc_send_event();
    if (!dln2_adc_inputs)
        return;

    // The last ones can still be on their way to the memory
    uint32_t arrived = adc_stream_count(), waiting = arrived - dln2_adc_sent;
    waiting = waiting < 2 ? 0 : waiting - 2;
    if (waiting > ADC_STREAM_SAMPLES - 64) {
        // The board was busy with something else. The rest are the newest ones, from the first input.
        dln2_adc_sent += (waiting - ADC_STREAM_SAMPLES / 2) / dln2_adc_inputs_count * dln2_adc_inputs_count;
        waiting = arrived - 2 - dln2_adc_sent;
    }

    // Always all the inputs of each time. A slow recording isn't kept until the message is full.
    const uint most = sizeof(((struct dln2_adc_samples *)0)->values) / sizeof(uint16_t);
    uint32_t len = MIN(waiting, most) / dln2_adc_inputs_count * dln2_adc_inputs_count;
    if (!len || (len < most && time_us_32() - dln2_adc_sent_at < 10000))
        return;
    struct dln2_slot *slot = dln2_get_slot();
    if (!slot)
        return;

    struct dln2_header *hdr = dln2_slot_header(slot);
    struct dln2_adc_samples *event = dln2_slot_header_data(slot);
    hdr->size = sizeof(*hdr) + sizeof(event->number) + len * sizeof(uint16_t);
    hdr->id = DLN2_ADC_PICO_SAMPLES_EV;
    hdr->echo = 0;
    hdr->handle = DLN2_HANDLE_EVENT;
    event->number = dln2_adc_sent;
    for (uint32_t i = 0; i < len; i++)
        event->values[i] = adc_stream_sample(dln2_adc_sent + i);
    dln2_adc_sent += len;
    dln2_adc_sent_at = time_us_32();
    dln2_queue_slot_in(slot);
}

bool dln2_handle_adc(struct dln2_slot *slot)
{
    struct dln2_header *hdr = dln2_slot_header(slot);

    if (hdr->id == DLN2_ADC_PICO_STOP) {
        DLN2_VERIFY_COMMAND_SIZE(slot, 1);
        dln2_adc_stop_recording();
        return dln2_response(slot, 0);
    }
    // Any other reading would mix with the ones of the recording
    if (dln2_adc_inputs)
        return dln2_response_error(slot, DLN2_RES_FAIL);

    switch (hdr->id) {
    case DLN2_ADC_GET_CHANNEL_COUNT:
        LOG1("DLN2_ADC_GET_CHANNEL_COUNT\n");
        DLN2_VERIFY_COMMAND_SIZE(slot, 1);
        // TODO: check port
        adc_init();
        return dln2_response_u8(slot, DLN2_ADC_NUM_CHANNELS);
    case DLN2_ADC_ENABLE:
        return dln2_adc_enable(slot, true);
    case DLN2_ADC_DISABLE:
        return dln2_adc_enable(slot, false);
    case DLN2_ADC_CHANNEL_ENABLE:
        return dln2_adc_channel_enable(slot, true);
    case DLN2_ADC_CHANNEL_DISABLE:
        return dln2_adc_channel_enable(slot, false);
    case DLN2_ADC_SET_RESOLUTION:
        LOG1("DLN2_ADC_SET_RESOLUTION\n");
        DLN2_VERIFY_COMMAND_SIZE(slot, 2);
        // TODO: check port and resolution
        return dln2_response(slot, 0);
    case DLN2_ADC_CHANNEL_GET_VAL:
        return dln2_adc_channel_get_val(slot);
    case DLN2_ADC_CHANNEL_GET_ALL_VAL:
        return dln2_adc_channel_get_all_val(slot);
    case DLN2_ADC_CHANNEL_SET_CFG:
        return dln2_adc_channel_set_cfg(slot);
    case DLN2_ADC_PICO_READ:
        return dln2_adc_pico_read(slot);
    case DLN2_ADC_PICO_START:
        return dln2_adc_pico_start(slot);
    default:
        LOG1("ADC command not supported: 0x%04x\n", hdr->id);
        return dln2_response_error(slot, DLN2_RES_COMMAND_NOT_SUPPORTED);
    }
}
