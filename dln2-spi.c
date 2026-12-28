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
#include "dln2.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/spi.h"

#define LOG1    //printf

#define DLN2_SPI_DEFAULT_FREQUENCY  (1 * 1000 * 1000) // 1MHz

#define DLN2_SPI_CMD(cmd)       DLN2_CMD(cmd, DLN2_MODULE_SPI)

/* SPI commands used by the Linux driver */
#define DLN2_SPI_ENABLE                         DLN2_SPI_CMD(0x11)
#define DLN2_SPI_DISABLE                        DLN2_SPI_CMD(0x12)
#define DLN2_SPI_SET_MODE                       DLN2_SPI_CMD(0x14)
#define DLN2_SPI_SET_FRAME_SIZE                 DLN2_SPI_CMD(0x16)
#define DLN2_SPI_SET_FREQUENCY                  DLN2_SPI_CMD(0x18)
#define DLN2_SPI_READ_WRITE                     DLN2_SPI_CMD(0x1A)
#define DLN2_SPI_READ                           DLN2_SPI_CMD(0x1B)
#define DLN2_SPI_WRITE                          DLN2_SPI_CMD(0x1C)
#define DLN2_SPI_SET_SS                         DLN2_SPI_CMD(0x26)
#define DLN2_SPI_SS_MULTI_ENABLE                DLN2_SPI_CMD(0x38)
#define DLN2_SPI_SS_MULTI_DISABLE               DLN2_SPI_CMD(0x39)
#define DLN2_SPI_GET_SUPPORTED_FRAME_SIZES      DLN2_SPI_CMD(0x43)
#define DLN2_SPI_GET_SS_COUNT                   DLN2_SPI_CMD(0x44)
// Only for linux/pico-io. It is not from the DLN-2 adapter: u8 chip select, u8 on
#define DLN2_SPI_PICO_ENABLE_SS                 DLN2_SPI_CMD(0x40)
#define DLN2_SPI_GET_MIN_FREQUENCY              DLN2_SPI_CMD(0x45)
#define DLN2_SPI_GET_MAX_FREQUENCY              DLN2_SPI_CMD(0x46)

#define DLN2_SPI_CPHA                           (1 << 0)
#define DLN2_SPI_CPOL                           (1 << 1)

#define DLN2_SPI_MAX_XFER_SIZE          256
// The hardware goes down to 1537 Hz, but the Linux driver only waits 200 ms for those 256 bytes. A later answer
// could be taken as the one of the next transfer.
#define DLN2_SPI_MIN_FREQUENCY          20000
// The hardware can do up to 16, but the transfers here move one byte per frame
#define DLN2_SPI_MIN_BPW                4
#define DLN2_SPI_MAX_BPW                8
#define DLN2_SPI_ATTR_LEAVE_SS_LOW      (1 << 0)

#define div_round_up(n,d)   (((n) + (d) - 1) / (d))

struct {
    uint32_t freq;      // the one that was asked for
    uint32_t real_freq;
    uint8_t mode;
    uint8_t bpw;
} dln2_spi_config = { .freq = DLN2_SPI_DEFAULT_FREQUENCY, .real_freq = DLN2_SPI_DEFAULT_FREQUENCY, .bpw = 8 };

static uint8_t dln2_spi_tmp_buf[DLN2_SPI_MAX_XFER_SIZE];

// Only the first one is always in use. linux/pico-io turns on the others, which are GPIO until then.
static const uint8_t dln2_spi_cs_pins[] = { PICO_DEFAULT_SPI_CSN_PIN, 20, 21, 22 };
#define DLN2_SPI_CS_COUNT   (sizeof(dln2_spi_cs_pins) / sizeof(dln2_spi_cs_pins[0]))
#define DLN2_SPI_CS_ALL     ((1 << DLN2_SPI_CS_COUNT) - 1)
static uint8_t dln2_spi_cs_enabled;     // a bit for each one
static uint8_t dln2_spi_cs;             // the selected one

// Uses the nearest clock that isn't faster than the one in the configuration. spi_set_baudrate() can give almost the double of a slow one.
static void dln2_spi_set_clock(void)
{
    uint freq = dln2_spi_config.freq;
    uint freq_in = clock_get_hz(clk_peri), prescale = 2;

    while (prescale < 254 && freq_in > (uint64_t)prescale * 256 * freq)
        prescale += 2;
    uint postdiv = MIN(div_round_up(freq_in, (uint64_t)prescale * freq), 256);

    // The registers are changed with the peripheral off, as newer versions of the pico-sdk do
    uint32_t enabled = spi_get_hw(spi_default)->cr1 & SPI_SSPCR1_SSE_BITS;
    hw_clear_bits(&spi_get_hw(spi_default)->cr1, SPI_SSPCR1_SSE_BITS);
    spi_get_hw(spi_default)->cpsr = prescale;
    hw_write_masked(&spi_get_hw(spi_default)->cr0, (postdiv - 1) << SPI_SSPCR0_SCR_LSB, SPI_SSPCR0_SCR_BITS);
    hw_set_bits(&spi_get_hw(spi_default)->cr1, enabled);
    dln2_spi_config.real_freq = freq_in / (prescale * postdiv);
    LOG1("SPI: actual frequency: %uHz\n", dln2_spi_config.real_freq);
}

static bool dln2_spi_enable(struct dln2_slot *slot, bool enable)
{
    uint8_t *port = dln2_slot_header_data(slot);
    // wait_for_completion is always DLN2_TRANSFERS_WAIT_COMPLETE in the Linux driver
    //uint8_t *wait_for_completion = dln2_slot_header_data(slot) + 1;
    uint sck = PICO_DEFAULT_SPI_SCK_PIN;
    uint mosi = PICO_DEFAULT_SPI_TX_PIN;
    uint miso = PICO_DEFAULT_SPI_RX_PIN;
    int res;

    LOG1("%s: port=%u\n", enable ? "DLN2_SPI_ENABLE" : "DLN2_SPI_DISABLE", *port);

    if (enable)
        DLN2_VERIFY_COMMAND_SIZE(slot, 1);
    else
        DLN2_VERIFY_COMMAND_SIZE(slot, 2);

    if (*port)
        return dln2_response_error(slot, DLN2_RES_INVALID_PORT_NUMBER);

    if (enable) {
        res = dln2_pin_request(sck, DLN2_MODULE_SPI);
        if (res)
            return dln2_response_error(slot, res);

        res = dln2_pin_request(mosi, DLN2_MODULE_SPI);
        if (res) {
            dln2_pin_free(sck, DLN2_MODULE_SPI);
            return dln2_response_error(slot, res);
        }

        res = dln2_pin_request(miso, DLN2_MODULE_SPI);
        if (res) {
            dln2_pin_free(sck, DLN2_MODULE_SPI);
            dln2_pin_free(mosi, DLN2_MODULE_SPI);
            return dln2_response_error(slot, res);
        }

        spi_init(spi_default, dln2_spi_config.freq);
        // Off until the clock and the mode are set
        hw_clear_bits(&spi_get_hw(spi_default)->cr1, SPI_SSPCR1_SSE_BITS);
        dln2_spi_set_clock();

        // They must be 0 or 1, and the bit of CPOL is 2
        spi_set_format(spi_default, dln2_spi_config.bpw, !!(dln2_spi_config.mode & DLN2_SPI_CPOL),
                       !!(dln2_spi_config.mode & DLN2_SPI_CPHA), SPI_MSB_FIRST);
        hw_set_bits(&spi_get_hw(spi_default)->cr1, SPI_SSPCR1_SSE_BITS);

        gpio_set_function(sck, GPIO_FUNC_SPI);
        gpio_set_function(mosi, GPIO_FUNC_SPI);
        gpio_set_function(miso, GPIO_FUNC_SPI);
    } else {
        res = dln2_pin_free(sck, DLN2_MODULE_SPI);
        if (res)
            return dln2_response_error(slot, res);
        gpio_set_function(sck, GPIO_FUNC_NULL);

        res = dln2_pin_free(mosi, DLN2_MODULE_SPI);
        if (res)
            return dln2_response_error(slot, res);
        gpio_set_function(mosi, GPIO_FUNC_NULL);

        res = dln2_pin_free(miso, DLN2_MODULE_SPI);
        if (res)
            return dln2_response_error(slot, res);
        gpio_set_function(miso, GPIO_FUNC_NULL);
    }

    return dln2_response(slot, 0);
}

static bool dln2_spi_set_mode(struct dln2_slot *slot)
{
    struct {
        uint8_t port;
        uint8_t mode;
    } *cmd = dln2_slot_header_data(slot);
    uint8_t mask = DLN2_SPI_CPOL | DLN2_SPI_CPHA;

    DLN2_VERIFY_COMMAND_SIZE(slot, sizeof(*cmd));

    LOG1("DLN2_SPI_SET_MODE: port=%u mode=0x%02x\n", cmd->port, cmd->mode);

    if (cmd->port)
        return dln2_response_error(slot, DLN2_RES_INVALID_PORT_NUMBER);

    if (cmd->mode & ~mask)
        return dln2_response_error(slot, DLN2_RES_INVALID_MODE);

    dln2_spi_config.mode = cmd->mode;

    return dln2_response(slot, 0);
}

static bool dln2_spi_set_bpw(struct dln2_slot *slot)
{
    struct {
        uint8_t port;
        uint8_t bpw;
    } *cmd = dln2_slot_header_data(slot);

    DLN2_VERIFY_COMMAND_SIZE(slot, sizeof(*cmd));

    LOG1("DLN2_SPI_SET_BPW: port=%u bpw=%u\n", cmd->port, cmd->bpw);

    if (cmd->port)
        return dln2_response_error(slot, DLN2_RES_INVALID_PORT_NUMBER);

    if (cmd->bpw < DLN2_SPI_MIN_BPW || cmd->bpw > DLN2_SPI_MAX_BPW)
        return dln2_response_error(slot, DLN2_RES_INVALID_VALUE);

    dln2_spi_config.bpw = cmd->bpw;

    return dln2_response(slot, 0);
}

static uint dln2_spi_max_frequency(void)
{
    uint freq_in = clock_get_hz(clk_peri);
    uint prescale = 2, postdiv = 1;

    return freq_in / (prescale * postdiv);
}

static bool dln2_spi_set_frequency(struct dln2_slot *slot)
{
    struct {
        uint8_t port;
        uint32_t speed;
    } TU_ATTR_PACKED *cmd = dln2_slot_header_data(slot);

    DLN2_VERIFY_COMMAND_SIZE(slot, sizeof(*cmd));

    LOG1("DLN2_SPI_SET_FREQUENCY: port=%u speed=%u\n", cmd->port, cmd->speed);

    if (cmd->port)
        return dln2_response_error(slot, DLN2_RES_INVALID_PORT_NUMBER);

    if (cmd->speed < DLN2_SPI_MIN_FREQUENCY)
        cmd->speed = DLN2_SPI_MIN_FREQUENCY;
    else if (cmd->speed > dln2_spi_max_frequency())
        cmd->speed = dln2_spi_max_frequency();

    dln2_spi_config.freq = cmd->speed;
    dln2_spi_set_clock();

    // The Linux driver ignores the returned value
    return dln2_response_u32(slot, dln2_spi_config.real_freq);
}

static void dln2_spi_cs_active(bool active)
{
    // http://dlnware.com/dll/DlnSpiMasterSetDelayAfterSS
    // With a 0ns delay time, the actual delay will be equal to 1/2 of the period of the SPI clock
    uint64_t us = div_round_up(1000000, 2 * dln2_spi_config.real_freq);
    LOG1("    CS=%s wait=%llu\n", active ? "activate" : "deactivate", us);

    if (!active)
        sleep_us(us);

    gpio_put(dln2_spi_cs_pins[dln2_spi_cs], !active);

    if (active)
        sleep_us(us);
}

static void dln2_spi_release_cs(void)
{
    if (dln2_spi_cs_enabled & 1 << dln2_spi_cs)
        gpio_put(dln2_spi_cs_pins[dln2_spi_cs], 1);
}

// Zero, or the error
static uint16_t dln2_spi_can_transfer(void)
{
    // While the peripheral is off a transfer never ends
    if (!dln2_pin_is_requested(PICO_DEFAULT_SPI_SCK_PIN, DLN2_MODULE_SPI))
        return DLN2_RES_PIN_NOT_CONNECTED_TO_MODULE;
    return dln2_spi_cs_enabled & 1 << dln2_spi_cs ? 0 : DLN2_RES_SPI_MASTER_INVALID_SS_VALUE;
}

static bool dln2_spi_read_write(struct dln2_slot *slot)
{
    struct {
        uint8_t port;
        uint16_t size;
        uint8_t attr;
        uint8_t buf[DLN2_SPI_MAX_XFER_SIZE];
    } TU_ATTR_PACKED *cmd = dln2_slot_header_data(slot);
    uint8_t attr = cmd->attr;
    uint16_t *size = dln2_slot_response_data(slot);
    uint8_t *buf = dln2_slot_response_data(slot) + sizeof(*size);
    uint16_t xfer_size = cmd->size;

    size_t len = dln2_slot_header_data_size(slot);
    if (len < 4)
        return dln2_response_error(slot, DLN2_RES_INVALID_COMMAND_SIZE);

    LOG1("DLN2_SPI_READ_WRITE: port=%u size=%u attr=0x%02x\n", cmd->port, cmd->size, cmd->attr);

    if (cmd->port)
        return dln2_response_error(slot, DLN2_RES_INVALID_PORT_NUMBER);
    if (cmd->size > DLN2_SPI_MAX_XFER_SIZE)
        return dln2_response_error(slot, DLN2_RES_BAD_PARAMETER);
    uint16_t res = dln2_spi_can_transfer();
    if (res)
        return dln2_response_error(slot, res);
    if (cmd->size != (len - 4))
        return dln2_response_error(slot, DLN2_RES_INVALID_BUFFER_SIZE);

    dln2_spi_cs_active(true);

    // The buffer addresses are 32-bit aligned and can be used directly.
    // It looks like txbuf can move ahead 8 bytes on rxbuf so we can't use buf directly
    spi_write_read_blocking(spi_default, cmd->buf, dln2_spi_tmp_buf, cmd->size);

    if (!(attr & DLN2_SPI_ATTR_LEAVE_SS_LOW))
        dln2_spi_cs_active(false);

    // The response overlaps the command, so cmd can't be used from here on.
    // The Linux driver returns -EPROTO if this size differs from the requested one.
    put_unaligned_le16(xfer_size, size);
    memcpy(buf, dln2_spi_tmp_buf, xfer_size);

    return dln2_response(slot, sizeof(*size) + xfer_size);
}

static bool dln2_spi_read(struct dln2_slot *slot)
{
    struct {
        uint8_t port;
        uint16_t size;
        uint8_t attr;
    } TU_ATTR_PACKED *cmd = dln2_slot_header_data(slot);
    size_t len = cmd->size;
    uint8_t attr = cmd->attr;
    uint16_t *size = dln2_slot_response_data(slot);
    uint8_t *buf = dln2_slot_response_data(slot) + sizeof(*size);

    DLN2_VERIFY_COMMAND_SIZE(slot, sizeof(*cmd));
    LOG1("DLN2_SPI_READ: port=%u size=%zu attr=0x%02x\n", cmd->port, len, cmd->attr);

    if (cmd->port)
        return dln2_response_error(slot, DLN2_RES_INVALID_PORT_NUMBER);
    if (len > DLN2_SPI_MAX_XFER_SIZE)
        return dln2_response_error(slot, DLN2_RES_BAD_PARAMETER);
    uint16_t res = dln2_spi_can_transfer();
    if (res)
        return dln2_response_error(slot, res);

    put_unaligned_le16(len, size);

    dln2_spi_cs_active(true);

    // The buffer address is 32-bit aligned and can be used directly
    spi_read_blocking(spi_default, 0, buf, len);

    if (!(attr & DLN2_SPI_ATTR_LEAVE_SS_LOW))
        dln2_spi_cs_active(false);

    return dln2_response(slot, sizeof(uint16_t) + len);
}

static bool dln2_spi_write(struct dln2_slot *slot)
{
    struct {
        uint8_t port;
        uint16_t size;
        uint8_t attr;
        uint8_t buf[DLN2_SPI_MAX_XFER_SIZE];
    } TU_ATTR_PACKED *cmd = dln2_slot_header_data(slot);

    size_t len = dln2_slot_header_data_size(slot);
    if (len < 4)
        return dln2_response_error(slot, DLN2_RES_INVALID_COMMAND_SIZE);

    LOG1("DLN2_SPI_WRITE: port=%u size=%u attr=0x%02x\n", cmd->port, cmd->size, cmd->attr);

    if (cmd->port)
        return dln2_response_error(slot, DLN2_RES_INVALID_PORT_NUMBER);
    if (cmd->size > DLN2_SPI_MAX_XFER_SIZE)
        return dln2_response_error(slot, DLN2_RES_BAD_PARAMETER);
    uint16_t res = dln2_spi_can_transfer();
    if (res)
        return dln2_response_error(slot, res);
    if (cmd->size != (len - 4))
        return dln2_response_error(slot, DLN2_RES_INVALID_BUFFER_SIZE);

    dln2_spi_cs_active(true);

    // The buffer address is 32-bit aligned and can be used directly
    spi_write_blocking(spi_default, cmd->buf, cmd->size);

    if (!(cmd->attr & DLN2_SPI_ATTR_LEAVE_SS_LOW))
        dln2_spi_cs_active(false);

    return dln2_response(slot, 0);
}

static bool dln2_spi_set_ss(struct dln2_slot *slot)
{
    struct {
        uint8_t port;
        uint8_t cs_mask;
    } *cmd = dln2_slot_header_data(slot);

    DLN2_VERIFY_COMMAND_SIZE(slot, sizeof(*cmd));

    LOG1("DLN2_SPI_SET_SS: port=%u cs_mask=0x%02x\n", cmd->port, cmd->cs_mask);

    if (cmd->port)
        return dln2_response_error(slot, DLN2_RES_INVALID_PORT_NUMBER);

    // The selected one is the only 0
    for (uint8_t cs = 0; cs < DLN2_SPI_CS_COUNT; cs++) {
        if (cmd->cs_mask != (uint8_t)~(1 << cs))
            continue;
        if (!(dln2_spi_cs_enabled & 1 << cs))
            break;
        // It can still be low, if the last transfer left it so
        dln2_spi_release_cs();
        dln2_spi_cs = cs;
        return dln2_response(slot, 0);
    }

    return dln2_response_error(slot, DLN2_RES_SPI_MASTER_INVALID_SS_VALUE);
}

static uint16_t dln2_spi_enable_cs(uint8_t cs, bool enable)
{
    uint pin = dln2_spi_cs_pins[cs];
    int res = enable ? dln2_pin_request(pin, DLN2_MODULE_SPI) : dln2_pin_free(pin, DLN2_MODULE_SPI);
    if (res)
        return res;

    if (enable && !(dln2_spi_cs_enabled & 1 << cs)) {
        // High before it is an output, or the chip would be selected for a moment
        gpio_init(pin);
        gpio_put(pin, 1);
        gpio_set_dir(pin, GPIO_OUT);
    } else if (!enable && (dln2_spi_cs_enabled & 1 << cs)) {
        gpio_set_function(pin, GPIO_FUNC_NULL);
        // The chip can still be there, and it must not be selected
        if (cs)
            gpio_pull_up(pin);
    }
    dln2_spi_cs_enabled = (dln2_spi_cs_enabled & ~(1 << cs)) | enable << cs;
    return 0;
}

void dln2_spi_disconnect(void)
{
    static const uint8_t pins[] = { PICO_DEFAULT_SPI_SCK_PIN, PICO_DEFAULT_SPI_TX_PIN, PICO_DEFAULT_SPI_RX_PIN };

    for (uint8_t cs = 0; cs < DLN2_SPI_CS_COUNT; cs++) {
        if (dln2_spi_cs_enabled & 1 << cs)
            dln2_spi_enable_cs(cs, false);
    }
    dln2_spi_cs = 0;
    for (uint i = 0; i < sizeof(pins); i++) {
        if (!dln2_pin_is_requested(pins[i], DLN2_MODULE_SPI))
            continue;
        dln2_pin_free(pins[i], DLN2_MODULE_SPI);
        gpio_set_function(pins[i], GPIO_FUNC_NULL);
    }
}

static bool dln2_spi_pico_enable_ss(struct dln2_slot *slot)
{
    struct {
        uint8_t cs;
        uint8_t enable;
    } *cmd = dln2_slot_header_data(slot);

    DLN2_VERIFY_COMMAND_SIZE(slot, sizeof(*cmd));
    if (!cmd->cs || cmd->cs >= DLN2_SPI_CS_COUNT)
        return dln2_response_error(slot, DLN2_RES_SPI_MASTER_INVALID_SS_VALUE);

    uint16_t res = dln2_spi_enable_cs(cmd->cs, cmd->enable);
    return res ? dln2_response_error(slot, res) : dln2_response(slot, 0);
}

static bool dln2_spi_ss_multi_enable(struct dln2_slot *slot, bool enable)
{
    struct {
        uint8_t port;
        uint8_t cs_mask;
    } *cmd = dln2_slot_header_data(slot);
    DLN2_VERIFY_COMMAND_SIZE(slot, sizeof(*cmd));

    LOG1("%s: port=%u cs_mask=0x%02x\n", enable ? "DLN2_SPI_SS_MULTI_ENABLE" : "DLN2_SPI_SS_MULTI_DISABLE", cmd->port, cmd->cs_mask);

    if (cmd->port)
        return dln2_response_error(slot, DLN2_RES_INVALID_PORT_NUMBER);

    if (!(cmd->cs_mask & 0x01) || cmd->cs_mask & ~DLN2_SPI_CS_ALL)
        return dln2_response_error(slot, DLN2_RES_SPI_MASTER_INVALID_SS_VALUE);

    // The Linux driver asks for all of them, but the others need DLN2_SPI_PICO_ENABLE_SS
    uint16_t res = dln2_spi_enable_cs(0, enable);
    return res ? dln2_response_error(slot, res) : dln2_response(slot, 0);
}

static bool dln2_spi_get_supported_frame_sizes(struct dln2_slot *slot)
{
    uint8_t *port = dln2_slot_header_data(slot);
    uint8_t *data = dln2_slot_response_data(slot);
    int i, j;

    LOG1("DLN2_SPI_GET_SUPPORTED_FRAME_SIZES: port=%u\n", *port);
    DLN2_VERIFY_COMMAND_SIZE(slot, sizeof(*port));

    if (*port)
        return dln2_response_error(slot, DLN2_RES_INVALID_PORT_NUMBER);

    memset(data, 0, 1 + 36);
    j = 1;
    for (i = DLN2_SPI_MIN_BPW; i <= DLN2_SPI_MAX_BPW; i++)
        data[j++] = i;
    data[0] = j - 1;

    return dln2_response(slot, 1 + 36);
}

static bool dln2_spi_get_ss_count(struct dln2_slot *slot)
{
    uint8_t *port = dln2_slot_header_data(slot);

    LOG1("DLN2_SPI_GET_SS_COUNT: port=%u\n", *port);
    DLN2_VERIFY_COMMAND_SIZE(slot, sizeof(*port));

    if (*port)
        return dln2_response_error(slot, DLN2_RES_INVALID_PORT_NUMBER);

    // set defaults
    dln2_spi_config.freq = DLN2_SPI_DEFAULT_FREQUENCY;
    dln2_spi_config.bpw = 8;
    // A driver starts, so nobody uses the ones that were turned on before
    for (uint8_t cs = 1; cs < DLN2_SPI_CS_COUNT; cs++) {
        if (dln2_spi_cs_enabled & 1 << cs)
            dln2_spi_enable_cs(cs, false);
    }
    dln2_spi_cs = 0;

    return dln2_response_u16(slot, DLN2_SPI_CS_COUNT);
}

static uint dln2_spi_get_frequency(struct dln2_slot *slot, uint32_t freq)
{
    struct dln2_header *hdr = dln2_slot_header(slot);
    uint8_t *port = dln2_slot_header_data(slot);

    LOG1("%s: port=%u freq=%u\n",
         hdr->id == DLN2_SPI_GET_MIN_FREQUENCY ? "DLN2_SPI_GET_MIN_FREQUENCY" : "DLN2_SPI_GET_MAX_FREQUENCY" , *port, freq);
    DLN2_VERIFY_COMMAND_SIZE(slot, 1);

    if (*port)
        return dln2_response_error(slot, DLN2_RES_INVALID_PORT_NUMBER);

    return dln2_response_u32(slot, freq);
}

bool dln2_handle_spi(struct dln2_slot *slot)
{
    struct dln2_header *hdr = dln2_slot_header(slot);

    switch (hdr->id) {
    case DLN2_SPI_ENABLE:
        return dln2_spi_enable(slot, true);
    case DLN2_SPI_DISABLE:
        return dln2_spi_enable(slot, false);
    case DLN2_SPI_SET_MODE:
        return dln2_spi_set_mode(slot);
    case DLN2_SPI_SET_FRAME_SIZE:
        return dln2_spi_set_bpw(slot);
    case DLN2_SPI_SET_FREQUENCY:
        return dln2_spi_set_frequency(slot);
    case DLN2_SPI_READ_WRITE:
        return dln2_spi_read_write(slot);
    case DLN2_SPI_READ:
        return dln2_spi_read(slot);
    case DLN2_SPI_WRITE:
        return dln2_spi_write(slot);
    case DLN2_SPI_SET_SS:
        return dln2_spi_set_ss(slot);
    case DLN2_SPI_SS_MULTI_ENABLE:
        return dln2_spi_ss_multi_enable(slot, true);
    case DLN2_SPI_SS_MULTI_DISABLE:
        return dln2_spi_ss_multi_enable(slot, false);
    case DLN2_SPI_GET_SUPPORTED_FRAME_SIZES:
        return dln2_spi_get_supported_frame_sizes(slot);
    case DLN2_SPI_GET_SS_COUNT:
        return dln2_spi_get_ss_count(slot);
    case DLN2_SPI_PICO_ENABLE_SS:
        return dln2_spi_pico_enable_ss(slot);
    case DLN2_SPI_GET_MIN_FREQUENCY:
        return dln2_spi_get_frequency(slot, DLN2_SPI_MIN_FREQUENCY);
    case DLN2_SPI_GET_MAX_FREQUENCY:
        return dln2_spi_get_frequency(slot, dln2_spi_max_frequency());
    default:
        LOG1("SPI: unknown command 0x%02x\n", hdr->id);
        return dln2_response_error(slot, DLN2_RES_COMMAND_NOT_SUPPORTED);
    }
}
