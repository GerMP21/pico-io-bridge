// SPDX-License-Identifier: CC0-1.0
#ifndef _I2C_BUS_H_
#define _I2C_BUS_H_

#include <stddef.h>
#include <stdint.h>
#include "hardware/i2c.h"

enum {
    I2C_BUS_OK = 0,
    I2C_BUS_NO_ADDRESS = 1,     // Nobody answered at the address
    I2C_BUS_NO_DATA = 2,        // The device refused a byte
    I2C_BUS_TIMEOUT = 3,        // Something holds SCL or SDA
    I2C_BUS_ARBITRATION = 4,    // Another master won the bus
    I2C_BUS_ERROR = 5,
};

/*
 * Messages, one after the other. Each one is 2 bytes, little endian, with its length and with
 * I2C_BUS_READ if it reads, and then the data if it writes.
 */
#define I2C_BUS_READ 0x8000

/*
 * Sends all the messages to one address with a repeated start in between, and a stop only at the end. They
 * must have been checked: none of them is empty, or longer than @size. The data that is read goes to @rx.
 */
uint8_t i2c_bus_transfer(i2c_inst_t *i2c, uint8_t addr, const uint8_t *messages, size_t size, uint8_t *rx,
                         uint32_t timeout_us);

#endif
