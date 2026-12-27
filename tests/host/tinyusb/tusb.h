// SPDX-License-Identifier: CC0-1.0
/* The few TinyUSB declarations that the firmware needs, implemented in test_host.c */
#ifndef _FAKE_TUSB_H_
#define _FAKE_TUSB_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define TU_ATTR_PACKED __attribute__((packed))
#define TU_ASSERT(cond) do { if (!(cond)) return false; } while (0)

#include "tusb_config.h"

/* USB device */
#define TUD_OPT_RHPORT 0
#define CFG_TUSB_MEM_ALIGN
bool usbd_edpt_claim(uint8_t rhport, uint8_t ep);
bool usbd_edpt_xfer(uint8_t rhport, uint8_t ep, uint8_t *buf, uint16_t len);
bool tud_ready(void);

typedef struct {
    uint32_t bit_rate;
    uint8_t stop_bits;
    uint8_t parity;
    uint8_t data_bits;
} cdc_line_coding_t;

bool tud_cdc_n_connected(uint8_t itf);
void tud_cdc_n_get_line_coding(uint8_t itf, cdc_line_coding_t *coding);
uint32_t tud_cdc_n_available(uint8_t itf);
uint32_t tud_cdc_n_read(uint8_t itf, void *buf, uint32_t len);
uint32_t tud_cdc_n_write(uint8_t itf, const void *buf, uint32_t len);
uint32_t tud_cdc_n_write_available(uint8_t itf);
uint32_t tud_cdc_n_write_flush(uint8_t itf);
bool tud_cdc_n_write_clear(uint8_t itf);

#endif
