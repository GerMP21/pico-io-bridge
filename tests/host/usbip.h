// SPDX-License-Identifier: CC0-1.0
/* Connects a firmware with the real TinyUSB to the USB of Linux through vhci-hcd */
#ifndef _USBIP_H_
#define _USBIP_H_

void usbip_connect(void);   // also starts TinyUSB
void usbip_wait(void);      // until the host asks for something, or 1 ms. If it disconnects the board, connects it again
void usbip_move(void);      // the packets that are ready

#endif
