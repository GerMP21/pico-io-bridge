// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * ADC of the Pico USB I/O Board.
 *
 * The driver dln2-adc has a fixed resolution of 10 bits, and gives the scale in volts, when it should be
 * millivolts. This one has the 12 bits, the temperature of the chip and the supply of the board.
 */
#include <linux/iio/iio.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/mfd/dln2.h>
#include "pico-io.h"

#define PICO_ADC_READ		DLN2_CMD(0x40, 0x06)

#define PICO_ADC_SUPPLY		3
#define PICO_ADC_TEMPERATURE	4

/* The supply of the ADC, which is also its reference */
#define PICO_ADC_MV		3300

static int pico_adc_read(struct platform_device *pdev, u8 channel, int *value)
{
	struct {
		u8 port;
		u8 channel;
	} __packed tx = { .channel = channel };
	__le16 rx;
	unsigned int len = sizeof(rx);
	int ret = dln2_transfer(pdev, PICO_ADC_READ, &tx, sizeof(tx), &rx, &len);

	/* The board only refuses it if the pin is in use as GPIO */
	if (ret == -EREMOTEIO)
		return -EBUSY;
	if (ret < 0)
		return ret;
	if (len != sizeof(rx))
		return -EPROTO;
	*value = le16_to_cpu(rx);
	return 0;
}

static int pico_adc_read_raw(struct iio_dev *iio, const struct iio_chan_spec *chan,
			     int *val, int *val2, long mask)
{
	struct platform_device *pdev = *(struct platform_device **)iio_priv(iio);
	int ret;

	switch (mask) {
	case IIO_CHAN_INFO_RAW:
		ret = pico_adc_read(pdev, chan->channel, val);
		return ret ?: IIO_VAL_INT;
	case IIO_CHAN_INFO_SCALE:
		if (chan->type == IIO_TEMP) {
			/* 1.721 mV less for each degree, in thousandths of a degree */
			*val = -468;
			*val2 = 136000;
			return IIO_VAL_INT_PLUS_MICRO;
		}
		/* A divider gives a third of the supply to the ADC */
		*val = chan->channel == PICO_ADC_SUPPLY ? 3 * PICO_ADC_MV : PICO_ADC_MV;
		*val2 = 12;
		return IIO_VAL_FRACTIONAL_LOG2;
	case IIO_CHAN_INFO_OFFSET:
		/* It would be 752.467 mV at 0 °C: 706 mV at 27 °C, from the datasheet of the RP2040 */
		*val = -934;
		return IIO_VAL_INT;
	default:
		return -EINVAL;
	}
}

static int pico_adc_read_label(struct iio_dev *iio, const struct iio_chan_spec *chan, char *label)
{
	if (chan->channel == PICO_ADC_TEMPERATURE)
		return sysfs_emit(label, "RP2040\n");
	if (chan->channel == PICO_ADC_SUPPLY)
		return sysfs_emit(label, "VSYS\n");
	return sysfs_emit(label, "GP%d\n", 26 + chan->channel);
}

static const struct iio_info pico_adc_info = {
	.read_raw = pico_adc_read_raw,
	.read_label = pico_adc_read_label,
};

#define PICO_ADC_VOLTAGE(_channel) {						\
	.type = IIO_VOLTAGE,							\
	.indexed = 1,								\
	.channel = _channel,							\
	.info_mask_separate = BIT(IIO_CHAN_INFO_RAW) | BIT(IIO_CHAN_INFO_SCALE),	\
}

static const struct iio_chan_spec pico_adc_channels[] = {
	PICO_ADC_VOLTAGE(0),
	PICO_ADC_VOLTAGE(1),
	PICO_ADC_VOLTAGE(2),
	PICO_ADC_VOLTAGE(PICO_ADC_SUPPLY),
	{
		.type = IIO_TEMP,
		.channel = PICO_ADC_TEMPERATURE,
		.info_mask_separate = BIT(IIO_CHAN_INFO_RAW) | BIT(IIO_CHAN_INFO_SCALE) |
				      BIT(IIO_CHAN_INFO_OFFSET),
	},
};

static int pico_adc_probe(struct platform_device *pdev)
{
	struct iio_dev *iio = devm_iio_device_alloc(&pdev->dev, sizeof(pdev));

	if (!iio)
		return -ENOMEM;
	*(struct platform_device **)iio_priv(iio) = pdev;
	iio->name = "pico-adc";
	iio->info = &pico_adc_info;
	iio->modes = INDIO_DIRECT_MODE;
	iio->channels = pico_adc_channels;
	iio->num_channels = ARRAY_SIZE(pico_adc_channels);
	return devm_iio_device_register(&pdev->dev, iio);
}

struct platform_driver pico_adc_driver = {
	.probe = pico_adc_probe,
	.driver.name = "pico-adc",
};
