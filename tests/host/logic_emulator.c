// SPDX-License-Identifier: CC0-1.0
/*
 * The logic analyzer made of software, as emulator.c is the board. Its pins count: GP0 changes in every
 * sample, GP1 every 2, GP2 every 4, and so on. At 50 kHz it loses samples.
 */
#include "tusb.h"
#include "pico/unique_id.h"
#include "capture.h"
#include "sump.h"
#include "usbip.h"

static uint8_t buffer[CAPTURE_BYTES];
static enum capture_state state;

bool capture_start(uint8_t base, uint8_t sample_bytes, uint32_t divider, uint32_t count)
{
    if (!divider || divider > CAPTURE_MAX_DIVIDER || !count || count > CAPTURE_BYTES || count % 4)
        return false;
    for (uint32_t i = 0; i < count / sample_bytes; i++) {
        uint16_t pins = i >> base;
        memcpy(buffer + i * sample_bytes, &pins, sample_bytes);
    }
    state = divider == CAPTURE_CLOCK_HZ / 50000 ? CAPTURE_FAILED : CAPTURE_DONE;
    return true;
}
enum capture_state capture_get_state(void) { return state; }
void capture_stop(void) { state = CAPTURE_IDLE; }
const uint8_t *capture_data(void) { return buffer; }

void pico_get_unique_board_id_string(char *id, uint len) { snprintf(id, len, "E661000000000002"); }

int main(void)
{
    usbip_connect();
    for (;;) {
        usbip_wait();
        for (int i = 0; i < 64; i++) {
            usbip_move();
            tud_task();
            sump_task();
        }
    }
}
