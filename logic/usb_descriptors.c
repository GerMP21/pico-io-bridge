// SPDX-License-Identifier: CC0-1.0
#include <string.h>
#include "tusb.h"
#include "pico/unique_id.h"
#include "version.h"

enum { LANGUAGES, MANUFACTURER, PRODUCT, SERIAL };

static const tusb_desc_device_t device = {
    .bLength = sizeof(device),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = 0x1d50, // https://github.com/openmoko/openmoko-usb-oui#conditions
    .idProduct = 0x6170,
    .bcdDevice = FIRMWARE_VERSION,
    .iManufacturer = MANUFACTURER,
    .iProduct = PRODUCT,
    .iSerialNumber = SERIAL,
    .bNumConfigurations = 1,
};

#define TOTAL (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN)
static const uint8_t configuration[] = {
    TUD_CONFIG_DESCRIPTOR(1, 2, 0, TOTAL, 0, 100),
    TUD_CDC_DESCRIPTOR(0, PRODUCT, 0x81, 8, 0x02, 0x82, 64),
};

uint8_t const *tud_descriptor_device_cb(void) { return (const uint8_t *)&device; }
uint8_t const *tud_descriptor_configuration_cb(uint8_t index) { (void)index; return configuration; }

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t language)
{
    static uint16_t descriptor[32];
    char serial[2 * PICO_UNIQUE_BOARD_ID_SIZE_BYTES + 1];
    const char *text;
    size_t len;

    (void)language;
    switch (index) {
    case LANGUAGES:
        descriptor[0] = TUSB_DESC_STRING << 8 | 4;
        descriptor[1] = 0x0409;
        return descriptor;
    case MANUFACTURER:
        text = "Raspberry Pi";
        break;
    case PRODUCT:
        text = "Pico USB I/O Board Logic";
        break;
    case SERIAL:
        pico_get_unique_board_id_string(serial, sizeof(serial));
        text = serial;
        break;
    default:
        return NULL;
    }
    len = strlen(text);
    for (size_t i = 0; i < len; i++)
        descriptor[1 + i] = text[i];
    descriptor[0] = TUSB_DESC_STRING << 8 | (2 + 2 * len);
    return descriptor;
}
