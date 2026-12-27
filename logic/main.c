// SPDX-License-Identifier: CC0-1.0
// A logic analyzer of 16 channels. See README.md.
#include <hardware/clocks.h>
#include <pico/stdlib.h>
#include "tusb.h"

#include "capture.h"
#include "sump.h"

int main(void)
{
    // USB has its own clock
    set_sys_clock_khz(CAPTURE_CLOCK_HZ / 1000, true);
    capture_init();
    tusb_init();

    while (1) {
        tud_task();
        sump_task();
    }
}
