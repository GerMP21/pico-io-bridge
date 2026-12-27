// SPDX-License-Identifier: CC0-1.0
/*
 * The I2C functions of the pico-sdk turn the peripheral off and on before each message. Here it stays on
 * from the first message to the last one, so that the bus is never released in between.
 */
#include "hardware/i2c.h"
#include "pico/time.h"
#include "i2c-bus.h"

#define FIFO_DEPTH 16

struct transfer {
    i2c_hw_t *hw;
    uint8_t *rx;
    uint32_t waiting;   // Bytes that were requested and haven't arrived
    absolute_time_t end;
    uint8_t status;
};

// False when the transfer has to end, with the reason in the status
static bool go_on(struct transfer *t)
{
    while (t->hw->rxflr) {
        *t->rx++ = (uint8_t)t->hw->data_cmd;
        t->waiting--;
    }

    if (t->hw->raw_intr_stat & I2C_IC_RAW_INTR_STAT_TX_ABRT_BITS) {
        uint32_t source = t->hw->tx_abrt_source;
        if (source & I2C_IC_TX_ABRT_SOURCE_ARB_LOST_BITS)
            t->status = I2C_BUS_ARBITRATION;
        else if (source & I2C_IC_TX_ABRT_SOURCE_ABRT_7B_ADDR_NOACK_BITS)
            t->status = I2C_BUS_NO_ADDRESS;
        else if (source & I2C_IC_TX_ABRT_SOURCE_ABRT_TXDATA_NOACK_BITS)
            t->status = I2C_BUS_NO_DATA;
        else
            t->status = I2C_BUS_ERROR;
        return false;
    }
    if (time_reached(t->end)) {
        t->status = I2C_BUS_TIMEOUT;
        return false;
    }
    return true;
}

uint8_t i2c_bus_transfer(i2c_inst_t *i2c, uint8_t addr, const uint8_t *messages, size_t size, uint8_t *rx,
                         uint32_t timeout_us)
{
    const uint8_t *msg = messages, *last = messages + size;
    struct transfer t = {
        .hw = i2c_get_hw(i2c),
        .rx = rx,
        .end = make_timeout_time_us(timeout_us),
    };

    t.hw->enable = 0;
    t.hw->tar = addr;
    t.hw->enable = 1;
    // Reading them clears them
    (void)t.hw->clr_tx_abrt;
    (void)t.hw->clr_stop_det;

    while (msg < last) {
        uint16_t header = msg[0] | msg[1] << 8;
        uint16_t len = header & ~I2C_BUS_READ;
        bool read = header & I2C_BUS_READ;
        bool first = msg == messages;
        msg += 2;

        for (uint16_t i = 0; i < len; i++) {
            uint32_t cmd = read ? I2C_IC_DATA_CMD_CMD_BITS : *msg++;
            if (!i && !first)
                cmd |= I2C_IC_DATA_CMD_RESTART_BITS;
            if (i == len - 1 && msg == last)
                cmd |= I2C_IC_DATA_CMD_STOP_BITS;

            // Never more requests than what fits in the FIFO of what arrives
            do {
                if (!go_on(&t))
                    goto ended;
            } while (t.hw->txflr >= FIFO_DEPTH || (read && t.waiting >= FIFO_DEPTH));
            t.waiting += read;
            t.hw->data_cmd = cmd;
        }
    }

    while (!(t.hw->raw_intr_stat & I2C_IC_RAW_INTR_STAT_STOP_DET_BITS) || t.waiting) {
        if (!go_on(&t))
            goto ended;
    }
    // The last byte can be refused right before the stop
    go_on(&t);

ended:
    // The peripheral makes the stop by itself after an error. This waits for it, but the data doesn't matter
    while (t.status && t.status != I2C_BUS_TIMEOUT &&
           !(t.hw->raw_intr_stat & I2C_IC_RAW_INTR_STAT_STOP_DET_BITS) && !time_reached(t.end))
        tight_loop_contents();
    (void)t.hw->clr_tx_abrt;
    (void)t.hw->clr_stop_det;
    return t.status;
}
