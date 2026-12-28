// SPDX-License-Identifier: CC0-1.0
/*
 * When the computer resets the USB, an interrupt of TinyUSB closes the endpoints, but the main loop only knows
 * it in the next tud_task(). If something is sent before that, TinyUSB stops the board with a panic. So this
 * goes before its dcd_edpt_xfer(), for everything that sends.
 */
#include "tusb.h"
#include "device/dcd.h"
#include "hardware/structs/usb.h"
#include "hardware/sync.h"

bool __real_dcd_edpt_xfer(uint8_t rhport, uint8_t ep_addr, uint8_t *buffer, uint16_t total_bytes);

bool __wrap_dcd_edpt_xfer(uint8_t rhport, uint8_t ep_addr, uint8_t *buffer, uint16_t total_bytes)
{
    uint number = tu_edpt_number(ep_addr);
    bool ret = true;

    // The reset can't come between the check and the transfer
    uint32_t ints = save_and_disable_interrupts();
    // Without the endpoint the transfer is lost, and tud_task() is about to forget it
    if (!number || (tu_edpt_dir(ep_addr) ? usb_dpram->ep_ctrl[number - 1].in : usb_dpram->ep_ctrl[number - 1].out) & EP_CTRL_ENABLE_BITS)
        ret = __real_dcd_edpt_xfer(rhport, ep_addr, buffer, total_bytes);
    restore_interrupts(ints);
    return ret;
}
