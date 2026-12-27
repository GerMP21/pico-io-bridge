// SPDX-License-Identifier: CC0-1.0
/*
 * The commands of 1-Wire, only for linux/pico-io. The DLN-2 adapter has nothing like it, so they are among the
 * ones of GPIO. A bus is slow, so each command is answered when it ends, and the rest of the board continues.
 */
#include "dln2.h"
#include "onewire.h"

#define ONEWIRE_PIN 11

#define DLN2_ONEWIRE_ENABLE     DLN2_CMD(0x50, DLN2_MODULE_GPIO)    // u8 on
#define DLN2_ONEWIRE_RESET      DLN2_CMD(0x51, DLN2_MODULE_GPIO)    // returns u8 status
#define DLN2_ONEWIRE_TRANSFER   DLN2_CMD(0x52, DLN2_MODULE_GPIO)    // u16 bits, and them. Returns the ones read
#define DLN2_ONEWIRE_SEARCH     DLN2_CMD(0x53, DLN2_MODULE_GPIO)    // struct search. Returns struct found

#define MAX_BYTES 64

enum { ONEWIRE_PRESENT, ONEWIRE_NOBODY, ONEWIRE_LOW, ONEWIRE_NO_ANSWER };

#define NO_BRANCH 0xff

struct search {
    uint8_t command;
    uint8_t branch;     // the bit of the number where the other way is taken now. 64 the first time
    uint8_t number[8];  // the one found before
} TU_ATTR_PACKED;

struct found {
    uint8_t status;
    uint8_t branch;     // the last bit where there was another way, for the next search
    uint8_t number[8];
} TU_ATTR_PACKED;

static bool enabled;
static struct dln2_slot *pending;       // the command that is waiting for the bus
static enum { WAITING, RESETTING, TRANSFERRING, SEARCHING } state;
static bool in_search;
static struct search search;
static struct found found;
static uint8_t data[MAX_BYTES], levels;
static uint16_t bits, sent, received;

static bool get_bit(const uint8_t *from, uint n) { return from[n / 8] >> (n % 8) & 1; }
static void set_bit(uint8_t *to, uint n, bool value)
{
    to[n / 8] = (to[n / 8] & ~(1 << (n % 8))) | value << (n % 8);
}

static void start_transfer(uint16_t count)
{
    bits = count;
    sent = received = 0;
    state = TRANSFERRING;
}

static void answer(const void *reply, size_t len)
{
    struct dln2_slot *slot = pending;

    pending = NULL;
    memcpy(dln2_slot_response_data(slot), reply, len);
    dln2_response(slot, len);
}

static void end_search(uint8_t status)
{
    found.status = status;
    answer(&found, sizeof(found));
}

// Every device sends each bit of its number, and then its opposite. If both are 0 there are devices of the two
// kinds. Then the ones that don't match the bit that is sent stay quiet.
static void continue_search(void)
{
    uint n = received / 3;
    int bit;

    while (sent < 64 * 3 && sent < received + 3 && sent % 3 < 2 && onewire_put(true))
        sent++;
    if ((bit = onewire_get()) < 0)
        return;
    levels = levels << 1 | bit;
    received++;
    if (received % 3 == 2) {
        bool way = levels >> 1 & 1;

        if ((levels & 3) == 3) {
            end_search(ONEWIRE_NO_ANSWER);
            return;
        }
        if (!(levels & 3)) {
            way = n == search.branch || (n < search.branch && get_bit(search.number, n));
            if (!way)
                found.branch = n;
        }
        set_bit(found.number, n, way);
        onewire_put(way);
        sent++;
    } else if (received == 64 * 3) {
        end_search(ONEWIRE_PRESENT);
    }
}

void dln2_onewire_task(void)
{
    int bit;

    if (!pending)
        return;

    switch (state) {
    case WAITING:
        if (!onewire_is_idle())
            break;
        onewire_reset();
        received = 0;
        state = RESETTING;
        break;
    case RESETTING:
        if ((bit = onewire_get()) < 0)
            break;
        levels = levels << 1 | bit;
        if (++received < 2)
            break;
        uint8_t status = !(levels & 1) ? ONEWIRE_LOW : levels & 2 ? ONEWIRE_NOBODY : ONEWIRE_PRESENT;
        if (!in_search) {
            answer(&status, 1);
        } else if (status != ONEWIRE_PRESENT) {
            end_search(status);
        } else {
            data[0] = search.command;
            start_transfer(8);
        }
        break;
    case TRANSFERRING:
        while (sent < bits && onewire_put(get_bit(data, sent)))
            sent++;
        while ((bit = onewire_get()) >= 0)
            set_bit(data, received++, bit);
        if (received < bits)
            break;
        if (in_search) {
            sent = received = 0;
            state = SEARCHING;
        } else {
            answer(data, (bits + 7) / 8);
        }
        break;
    case SEARCHING:
        continue_search();
        break;
    }
}

static void stop(void)
{
    if (enabled) {
        onewire_stop();
        dln2_pin_free(ONEWIRE_PIN, DLN2_MODULE_ONEWIRE);
    }
    enabled = false;
}

void dln2_onewire_disconnect(void)
{
    // The message that was waiting is no longer valid
    pending = NULL;
    stop();
}

static bool enable(struct dln2_slot *slot)
{
    uint8_t *on = dln2_slot_header_data(slot);

    DLN2_VERIFY_COMMAND_SIZE(slot, sizeof(*on));
    if (*on && !enabled) {
        int res = dln2_pin_request(ONEWIRE_PIN, DLN2_MODULE_ONEWIRE);
        if (res)
            return dln2_response_error(slot, res);
        onewire_start(ONEWIRE_PIN);
        enabled = true;
    } else if (!*on) {
        stop();
    }
    return dln2_response(slot, 0);
}

bool dln2_handle_onewire(struct dln2_slot *slot)
{
    uint8_t *command = dln2_slot_header_data(slot);
    size_t len = dln2_slot_header_data_size(slot);
    uint16_t id = dln2_slot_header(slot)->id;

    if (pending)
        return dln2_response_error(slot, DLN2_RES_FAIL);
    if (id == DLN2_ONEWIRE_ENABLE)
        return enable(slot);
    if (!enabled)
        return dln2_response_error(slot, DLN2_RES_PIN_NOT_CONNECTED_TO_MODULE);

    switch (id) {
    case DLN2_ONEWIRE_RESET:
        DLN2_VERIFY_COMMAND_SIZE(slot, 0);
        in_search = false;
        state = WAITING;
        break;
    case DLN2_ONEWIRE_TRANSFER:
        if (len < 3)
            return dln2_response_error(slot, DLN2_RES_INVALID_COMMAND_SIZE);
        uint16_t count = get_unaligned_le16(command);
        if (!count || count > MAX_BYTES * 8 || len != 2 + (count + 7) / 8)
            return dln2_response_error(slot, DLN2_RES_INVALID_BUFFER_SIZE);
        memset(data, 0, sizeof(data));
        memcpy(data, command + 2, len - 2);
        in_search = false;
        start_transfer(count);
        break;
    case DLN2_ONEWIRE_SEARCH:
        DLN2_VERIFY_COMMAND_SIZE(slot, sizeof(search));
        memcpy(&search, command, sizeof(search));
        memset(&found, 0, sizeof(found));
        found.branch = NO_BRANCH;
        in_search = true;
        state = WAITING;
        break;
    default:
        return dln2_response_error(slot, DLN2_RES_COMMAND_NOT_SUPPORTED);
    }
    pending = slot;
    return true;
}
