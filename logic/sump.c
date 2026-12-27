// SPDX-License-Identifier: CC0-1.0
/*
 * The protocol of the SUMP logic analyzers, with the metadata of the Openbench Logic Sniffer. sigrok speaks
 * it with its driver `ols`. Written from the description of the protocol:
 * https://www.sump.org/projects/analyzer/protocol/
 *
 * The protocol has no way to tell an error. What can't be done as asked is not done, and the computer
 * receives nothing.
 */
#include <string.h>
#include "tusb.h"

#include "capture.h"
#include "sump.h"
#include "version.h"

enum {
    CMD_RESET = 0x00,
    CMD_RUN = 0x01,
    CMD_ID = 0x02,
    CMD_METADATA = 0x04,
    // These have four more bytes
    CMD_LONG = 0x80,
    CMD_DIVIDER = 0x80,
    CMD_COUNTS = 0x81,
    CMD_FLAGS = 0x82,
    // For each one of the four stages, 4 more
    CMD_TRIGGER_MASK = 0xc0,
    CMD_TRIGGER_VALUE = 0xc1,
    CMD_TRIGGER_CONFIG = 0xc2,
};

// Demultiplexed channels, external clock, and compression
#define UNSUPPORTED_FLAGS (1 << 0 | 1 << 6 | 1 << 8)
#define FLAG_GROUP_DISABLED(group) (1 << (2 + (group)))
// Of the configuration of a stage. The rest is a delay, and a trigger with one channel.
#define STAGE_LEVEL(config) ((config) >> 16 & 3)
#define STAGE_IS_LAST (1 << 27)
#define STAGE_UNSUPPORTED (0xffff | 1 << 26)

static struct {
    uint32_t divider, samples, after, flags;
    struct {
        uint32_t mask, value, config;
    } stages[TRIGGER_STAGES];
} asked;

static uint8_t command[5];
static uint8_t command_len;
static uint32_t to_send;            // bytes of the capture
static uint8_t sample_bytes;

static void reset(void)
{
    capture_stop();
    memset(&asked, 0, sizeof(asked));
    asked.divider = 1;
    to_send = 0;
}

static void send_metadata(void)
{
    // Numbers have the highest byte first
#define NUMBER(n) (uint8_t)((n) >> 24), (uint8_t)((n) >> 16), (uint8_t)((n) >> 8), (uint8_t)(n)
    static const uint8_t metadata[] = {
        0x01, 'P', 'i', 'c', 'o', ' ', 'U', 'S', 'B', ' ', 'I', '/', 'O', ' ', 'B', 'o', 'a', 'r', 'd', 0,
        0x02, '0' + (FIRMWARE_VERSION >> 8), '.', '0' + (FIRMWARE_VERSION >> 4 & 15), '0' + (FIRMWARE_VERSION & 15), 0,
        0x21, NUMBER(CAPTURE_BYTES),
        0x23, NUMBER(CAPTURE_CLOCK_HZ),
        0x40, CAPTURE_CHANNELS,
        0x41, 2,                    // version of the protocol
        0,
    };
    tud_cdc_n_write(CDC_LOGIC, metadata, sizeof(metadata));
}

/*
 * Returns false if the trigger can't be done. Without any channel there are no stages, and nothing to wait for.
 * libsigrok 0.5.2 adds an empty stage at the end, which would move the trigger one sample, and with 4 stages it
 * says that the last one is the fifth, which doesn't exist.
 */
static bool get_trigger(struct trigger *trigger, uint8_t base, uint8_t bytes)
{
    uint32_t channels = (bytes == 2 ? 0xffff : 0xff) << base;

    memset(trigger, 0, sizeof(*trigger));
    for (uint32_t i = 0; i < TRIGGER_STAGES; i++) {
        uint32_t mask = asked.stages[i].mask, config = asked.stages[i].config;

        if (mask) {
            if ((mask & ~channels) || (config & STAGE_UNSUPPORTED) || STAGE_LEVEL(config) != i)
                return false;
            trigger->stages = i + 1;
        }
        trigger->match[i].mask = mask >> base;
        trigger->match[i].value = (asked.stages[i].value & mask) >> base;
        if (config & STAGE_IS_LAST)
            break;
    }
    return true;
}

static void run(void)
{
    struct trigger trigger;
    bool low = !(asked.flags & FLAG_GROUP_DISABLED(0)), high = !(asked.flags & FLAG_GROUP_DISABLED(1));
    // Channels 16 to 31 don't exist
    bool others = ~asked.flags & (FLAG_GROUP_DISABLED(2) | FLAG_GROUP_DISABLED(3));

    if ((asked.flags & UNSUPPORTED_FLAGS) || others || !(low || high))
        return;

    sample_bytes = low + high;
    to_send = asked.samples * sample_bytes;
    uint8_t base = low ? 0 : 8;
    bool right = get_trigger(&trigger, base, sample_bytes);
    if (right && trigger.stages) {
        // sigrok says that the trigger was in the last sample of the ones before it. If there is none, it is the first one.
        uint32_t before = asked.after < asked.samples ? asked.samples - asked.after - 1 : 0;
        right = capture_start_triggered(base, sample_bytes, asked.divider, to_send, &trigger, before * sample_bytes);
    } else if (right) {
        right = capture_start(base, sample_bytes, asked.divider, to_send);
    }
    if (!right)
        to_send = 0;
}

static void execute(void)
{
    uint32_t value = command[1] | command[2] << 8 | command[3] << 16 | (uint32_t)command[4] << 24;

    switch (command[0]) {
    case CMD_RESET:
        reset();
        tud_cdc_n_write_clear(CDC_LOGIC);
        break;
    case CMD_RUN:
        run();
        break;
    case CMD_ID:
        tud_cdc_n_write(CDC_LOGIC, "1ALS", 4);
        break;
    case CMD_METADATA:
        send_metadata();
        break;
    case CMD_DIVIDER:
        asked.divider = (value & 0xffffff) + 1;
        break;
    case CMD_COUNTS:
        asked.samples = ((value & 0xffff) + 1) * 4;
        asked.after = ((value >> 16) + 1) * 4;
        break;
    case CMD_FLAGS:
        asked.flags = value;
        break;
    default:
        uint8_t stage = command[0] >> 2 & 3;
        switch (command[0] & 0xf3) {
        case CMD_TRIGGER_MASK:
            asked.stages[stage].mask = value;
            break;
        case CMD_TRIGGER_VALUE:
            asked.stages[stage].value = value;
            break;
        case CMD_TRIGGER_CONFIG:
            asked.stages[stage].config = value;
            break;
        }
        break;
    }
    tud_cdc_n_write_flush(CDC_LOGIC);
}

// The last sample goes first
static void send_capture(void)
{
    while (to_send && tud_cdc_n_write_available(CDC_LOGIC) >= sample_bytes) {
        to_send -= sample_bytes;
        tud_cdc_n_write(CDC_LOGIC, capture_data(to_send), sample_bytes);
    }
    tud_cdc_n_write_flush(CDC_LOGIC);

    if (!to_send)
        capture_stop();
}

void sump_task(void)
{
    uint8_t byte;

    // Before the board is configured, TinyUSB would read from the control endpoint
    if (!tud_ready())
        return;

    while (tud_cdc_n_read(CDC_LOGIC, &byte, 1)) {
        command[command_len++] = byte;
        if (command_len < ((command[0] & CMD_LONG) ? 5 : 1))
            continue;
        execute();
        memset(command, 0, sizeof(command));
        command_len = 0;
    }

    switch (capture_get_state()) {
    case CAPTURE_DONE:
        send_capture();
        break;
    case CAPTURE_FAILED:
        capture_stop();
        to_send = 0;
        break;
    default:
        break;
    }
}

void sump_open(void)
{
    // A program that ended in the middle of a command doesn't spoil the next one
    command_len = 0;
    reset();
    tud_cdc_n_write_clear(CDC_LOGIC);
}

void sump_close(void)
{
    reset();
}
