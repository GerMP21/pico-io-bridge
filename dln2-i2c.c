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
#include "hardware/gpio.h"
#include "hardware/i2c.h"
#include "dln2.h"
#include "dln2-devices.h"
#include "i2c-bus.h"

#define LOG1    //printf
#define LOG2    //printf

static struct dln2_i2c_device **dln2_i2c_devices;

// The second one is only for linux/pico-io
static struct dln2_i2c_port {
    i2c_inst_t *i2c;
    uint8_t sda, scl;
    uint32_t hz;        // zero while it is disabled
} dln2_i2c_ports[] = {
    { i2c0, PICO_DEFAULT_I2C_SDA_PIN, PICO_DEFAULT_I2C_SCL_PIN },
    { i2c1, 6, 7 },
};

static struct dln2_i2c_port *dln2_i2c_get_port(uint8_t port)
{
    return port < sizeof(dln2_i2c_ports) / sizeof(dln2_i2c_ports[0]) ? &dln2_i2c_ports[port] : NULL;
}

#define DLN2_I2C_CMD(cmd)       DLN2_CMD(cmd, DLN2_MODULE_I2C)

#define DLN2_I2C_ENABLE                 DLN2_I2C_CMD(0x01)
#define DLN2_I2C_DISABLE                DLN2_I2C_CMD(0x02)
#define DLN2_I2C_WRITE                  DLN2_I2C_CMD(0x06)
#define DLN2_I2C_READ                   DLN2_I2C_CMD(0x07)
// Only for linux/pico-io. They are not from the DLN-2 adapter.
#define DLN2_I2C_PICO_FREQUENCY         DLN2_I2C_CMD(0x40)
#define DLN2_I2C_PICO_TRANSFER          DLN2_I2C_CMD(0x41)

#define DLN2_I2C_DEFAULT_HZ     (100 * 1000)
// The longest transfer, of 256 bytes in each direction, takes 95 ms with the lowest one
#define DLN2_I2C_MIN_HZ         (50 * 1000)
#define DLN2_I2C_MAX_HZ         (1000 * 1000)
#define DLN2_I2C_MAX_READ       256

// Linux driver timeout is 200ms
#define DLN2_I2C_TIMEOUT_US     (150 * 1000)

static void dln2_i2c_disable(struct dln2_i2c_port *port)
{
    dln2_pin_free(port->sda, DLN2_MODULE_I2C);
    dln2_pin_free(port->scl, DLN2_MODULE_I2C);
    gpio_set_function(port->sda, GPIO_FUNC_NULL);
    gpio_set_function(port->scl, GPIO_FUNC_NULL);
    i2c_deinit(port->i2c);
    port->hz = 0;
}

void dln2_i2c_disconnect(void)
{
    if (dln2_i2c_ports[1].hz)
        dln2_i2c_disable(&dln2_i2c_ports[1]);
}

static bool dln2_i2c_enable(struct dln2_slot *slot, bool enable)
{
    uint8_t *number = dln2_slot_header_data(slot);
    int res;

    LOG1("    %s: port=%u enable=%u\n", __func__, *number, enable);

    if (dln2_slot_header_data_size(slot) != sizeof(*number))
        return dln2_response_error(slot, DLN2_RES_INVALID_COMMAND_SIZE);
    struct dln2_i2c_port *port = dln2_i2c_get_port(*number);
    if (!port)
        return dln2_response_error(slot, DLN2_RES_INVALID_PORT_NUMBER);

    if (enable) {
        res = dln2_pin_request(port->scl, DLN2_MODULE_I2C);
        if (res)
            return dln2_response_error(slot, res);

        res = dln2_pin_request(port->sda, DLN2_MODULE_I2C);
        if (res) {
            dln2_pin_free(port->scl, DLN2_MODULE_I2C);
            return dln2_response_error(slot, res);
        }

        port->hz = DLN2_I2C_DEFAULT_HZ;
        i2c_init(port->i2c, port->hz);
        gpio_set_function(port->scl, GPIO_FUNC_I2C);
        gpio_set_function(port->sda, GPIO_FUNC_I2C);
    } else if (port->hz) {
        dln2_i2c_disable(port);
    }

    return dln2_response(slot, 0);
}

struct dln2_i2c_read_msg_tx {
    uint8_t port;
    uint8_t addr;
    uint8_t mem_addr_len;
    uint32_t mem_addr;
    uint16_t buf_len;
} TU_ATTR_PACKED;

static bool dln2_i2c_read(struct dln2_slot *slot)
{
    struct dln2_i2c_read_msg_tx *msg = dln2_slot_header_data(slot);
    uint8_t *rx = dln2_slot_response_data(slot);
    size_t len = msg->buf_len;

    LOG1("    %s: port=%u addr=0x%02x buf_len=%u\n", __func__, msg->port, msg->addr, msg->buf_len);

    if (dln2_slot_header_data_size(slot) != sizeof(*msg))
        return dln2_response_error(slot, DLN2_RES_INVALID_COMMAND_SIZE);
    if (msg->port)
        return dln2_response_error(slot, DLN2_RES_INVALID_PORT_NUMBER);
    if (len > DLN2_I2C_MAX_READ)
        return dln2_response_error(slot, DLN2_RES_INVALID_BUFFER_SIZE);

    if (dln2_i2c_devices) {
        for (struct dln2_i2c_device **ptr = dln2_i2c_devices; *ptr; ptr++) {
            struct dln2_i2c_device *dev = *ptr;
            if (dev->address && dev->address != msg->addr)
                continue;

            if (!dev->read(dev, msg->addr, rx + 2, len))
                break;
            put_unaligned_le16(len, rx);
            return dln2_response(slot, len + 2);
        }
    }

    int ret = i2c_read_timeout_us(i2c_default, msg->addr, rx + 2, len, false, DLN2_I2C_TIMEOUT_US);
    if (ret < 0)
        return dln2_response_error(slot, DLN2_RES_I2C_MASTER_SENDING_ADDRESS_FAILED);
    // The linux driver returns -EPROTO if length differs, so use a descriptive error (there was no read error code)
    if (ret != len)
        return dln2_response_error(slot, DLN2_RES_I2C_MASTER_SENDING_DATA_FAILED);

    put_unaligned_le16(len, rx);
    return dln2_response(slot, len + 2);
}

struct dln2_i2c_write_msg {
    uint8_t port;
    uint8_t addr;
    uint8_t mem_addr_len;
    uint32_t mem_addr;
    uint16_t buf_len;
    uint8_t buf[];
} TU_ATTR_PACKED;

static bool dln2_i2c_write(struct dln2_slot *slot)
{
    struct dln2_i2c_write_msg *msg = dln2_slot_header_data(slot);

    LOG1("    %s: port=%u addr=0x%02x buf_len=%u\n", __func__, msg->port, msg->addr, msg->buf_len);

    if (dln2_slot_header_data_size(slot) < sizeof(*msg))
        return dln2_response_error(slot, DLN2_RES_INVALID_COMMAND_SIZE);
    if (msg->port)
        return dln2_response_error(slot, DLN2_RES_INVALID_PORT_NUMBER);
    if (msg->buf_len != dln2_slot_header_data_size(slot) - sizeof(*msg))
        return dln2_response_error(slot, DLN2_RES_INVALID_BUFFER_SIZE);

    if (dln2_i2c_devices) {
        for (struct dln2_i2c_device **ptr = dln2_i2c_devices; *ptr; ptr++) {
            struct dln2_i2c_device *dev = *ptr;
            if (dev->address && dev->address != msg->addr)
                continue;

            if (!dev->write(dev, msg->addr, msg->buf, msg->buf_len))
                break;
            return dln2_response(slot, msg->buf_len);
        }
    }

    int ret = i2c_write_timeout_us(i2c_default, msg->addr, msg->buf, msg->buf_len, false, DLN2_I2C_TIMEOUT_US);
    LOG2("        i2c_write_timeout_us: ret =%d\n", ret);
    if (ret < 0)
        return dln2_response_error(slot, DLN2_RES_I2C_MASTER_SENDING_ADDRESS_FAILED);
    if (ret != msg->buf_len)
        return dln2_response_error(slot, DLN2_RES_I2C_MASTER_SENDING_DATA_FAILED);

    return dln2_response(slot, msg->buf_len);
}

struct dln2_i2c_frequency_msg {
    uint8_t port;
    uint32_t hz;
} TU_ATTR_PACKED;

// Answers with the real one
static bool dln2_i2c_pico_frequency(struct dln2_slot *slot)
{
    struct dln2_i2c_frequency_msg *msg = dln2_slot_header_data(slot);
    uint32_t hz = msg->hz;

    if (dln2_slot_header_data_size(slot) != sizeof(*msg))
        return dln2_response_error(slot, DLN2_RES_INVALID_COMMAND_SIZE);
    struct dln2_i2c_port *port = dln2_i2c_get_port(msg->port);
    if (!port)
        return dln2_response_error(slot, DLN2_RES_INVALID_PORT_NUMBER);
    if (!port->hz || hz < DLN2_I2C_MIN_HZ || hz > DLN2_I2C_MAX_HZ)
        return dln2_response_error(slot, DLN2_RES_INVALID_VALUE);

    port->hz = hz;
    return dln2_response_u32(slot, i2c_set_baudrate(port->i2c, hz));
}

struct dln2_i2c_transfer_msg {
    uint8_t port;
    uint8_t addr;
    uint8_t messages[];     // See i2c-bus.h
} TU_ATTR_PACKED;

// How much they read, or -1 if they are wrong
static int dln2_i2c_check_messages(const uint8_t *msg, size_t size)
{
    int read = 0;

    if (!size)
        return -1;
    while (size) {
        if (size < 2)
            return -1;
        uint16_t header = get_unaligned_le16(msg), len = header & ~I2C_BUS_READ;
        size_t used = 2;
        if (header & I2C_BUS_READ)
            read += len;
        else
            used += len;
        if (!len || used > size || read > DLN2_I2C_MAX_READ)
            return -1;
        msg += used;
        size -= used;
    }
    return read;
}

// Answers with the status, and then what was read
static bool dln2_i2c_pico_transfer(struct dln2_slot *slot)
{
    // The response goes in the same buffer as the command
    static uint8_t buf[DLN2_BUF_SIZE];
    struct dln2_i2c_transfer_msg *msg = (struct dln2_i2c_transfer_msg *)buf;
    uint8_t *status = dln2_slot_response_data(slot);
    size_t size = dln2_slot_header_data_size(slot);

    if (size < sizeof(*msg))
        return dln2_response_error(slot, DLN2_RES_INVALID_COMMAND_SIZE);
    memcpy(buf, dln2_slot_header_data(slot), size);
    size -= sizeof(*msg);
    struct dln2_i2c_port *port = dln2_i2c_get_port(msg->port);
    if (!port)
        return dln2_response_error(slot, DLN2_RES_INVALID_PORT_NUMBER);
    int read = dln2_i2c_check_messages(msg->messages, size);
    if (!port->hz || msg->addr > 0x7f || read < 0)
        return dln2_response_error(slot, DLN2_RES_INVALID_VALUE);

    *status = i2c_bus_transfer(port->i2c, msg->addr, msg->messages, size, status + 1, DLN2_I2C_TIMEOUT_US);
    if (*status == I2C_BUS_TIMEOUT) {
        // The peripheral can be in the middle of something
        i2c_init(port->i2c, port->hz);
    }
    return dln2_response(slot, 1 + (*status ? 0 : read));
}

bool dln2_handle_i2c(struct dln2_slot *slot)
{
    struct dln2_header *hdr = dln2_slot_header(slot);

    switch (hdr->id) {
    case DLN2_I2C_ENABLE:
        return dln2_i2c_enable(slot, true);
    case DLN2_I2C_DISABLE:
        return dln2_i2c_enable(slot, false);
    case DLN2_I2C_WRITE:
        return dln2_i2c_write(slot);
    case DLN2_I2C_READ:
        return dln2_i2c_read(slot);
    case DLN2_I2C_PICO_FREQUENCY:
        return dln2_i2c_pico_frequency(slot);
    case DLN2_I2C_PICO_TRANSFER:
        return dln2_i2c_pico_transfer(slot);
    default:
        LOG1("I2C: unknown command 0x%02x\n", hdr->id);
        return dln2_response_error(slot, DLN2_RES_COMMAND_NOT_SUPPORTED);
    }
}

void dln2_i2c_set_devices(struct dln2_i2c_device **devs)
{
    dln2_i2c_devices = devs;
}
