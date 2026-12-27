// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * ADC of the Pico USB I/O Board.
 *
 * The driver dln2-adc has a fixed resolution of 10 bits, and gives the scale in volts, when it should be
 * millivolts. This one has the 12 bits, the temperature of the chip and the supply of the board.
 *
 * It can also record without stopping, with the buffer of IIO. The board measures the time, so a program that
 * needs to know if something was lost has it in the timestamps.
 */
#include <linux/bitmap.h>
#include <linux/iio/buffer.h>
#include <linux/iio/iio.h>
#include <linux/iio/kfifo_buf.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/mfd/dln2.h>
#include "pico-io.h"

#define PICO_ADC_READ		DLN2_CMD(0x40, 0x06)
#define PICO_ADC_START		DLN2_CMD(0x41, 0x06)
#define PICO_ADC_STOP		DLN2_CMD(0x42, 0x06)
#define PICO_ADC_SAMPLES	DLN2_CMD(0x43, 0x06)

#define PICO_ADC_SUPPLY		3
#define PICO_ADC_TEMPERATURE	4

/* The supply of the ADC, which is also its reference */
#define PICO_ADC_MV		3300

#define PICO_ADC_CHANNELS	5
#define PICO_ADC_CLOCK_HZ	48000000
/* The clocks of a conversion, for 50,000 and 733 of them each second, with all the channels together */
#define PICO_ADC_MIN_CYCLES	960
#define PICO_ADC_MAX_CYCLES	65536
#define PICO_ADC_MAX_HZ		(PICO_ADC_CLOCK_HZ / PICO_ADC_MIN_CYCLES)
#define PICO_ADC_DEFAULT_HZ	1000

struct pico_adc {
	struct platform_device *pdev;
	u32 hz;
	/* While it records */
	u32 cycles;
	unsigned int channels;
	u32 next;		/* The number of the sample that should arrive now. It wraps. */
	u64 scans;
	s64 start;
	struct {
		__le16 values[PICO_ADC_CHANNELS];
		s64 timestamp __aligned(8);
	} scan;
};

static int pico_adc_read(struct platform_device *pdev, u8 channel, int *value)
{
	struct {
		u8 port;
		u8 channel;
	} __packed tx = { .channel = channel };
	__le16 rx;
	unsigned int len = sizeof(rx);
	int ret = dln2_transfer(pdev, PICO_ADC_READ, &tx, sizeof(tx), &rx, &len);

	/* The board only refuses it if the pin is in use as GPIO, or while it records */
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
	struct pico_adc *pico = iio_priv(iio);
	int ret;

	switch (mask) {
	case IIO_CHAN_INFO_RAW:
		ret = pico_adc_read(pico->pdev, chan->channel, val);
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
	case IIO_CHAN_INFO_SAMP_FREQ:
		*val = READ_ONCE(pico->hz);
		return IIO_VAL_INT;
	default:
		return -EINVAL;
	}
}

static int pico_adc_write_raw(struct iio_dev *iio, const struct iio_chan_spec *chan,
			      int val, int val2, long mask)
{
	struct pico_adc *pico = iio_priv(iio);

	/* It is for the next recording, which also depends on how many channels it has */
	if (mask != IIO_CHAN_INFO_SAMP_FREQ || val < 1 || val > PICO_ADC_MAX_HZ || val2)
		return -EINVAL;
	WRITE_ONCE(pico->hz, val);
	return 0;
}

/* It can't sleep */
static void pico_adc_event(struct platform_device *pdev, u16 echo, const void *data, int len)
{
	struct iio_dev *iio = platform_get_drvdata(pdev);
	struct pico_adc *pico = iio_priv(iio);
	const struct {
		__le32 number;
		__le16 values[];
	} __packed *message = data;
	unsigned int count = (len - (int)sizeof(*message)) / 2, i;
	u32 lost;

	if (len < (int)sizeof(*message) || !pico->channels)
		return;
	lost = le32_to_cpu(message->number) - pico->next;
	if (lost) {
		dev_warn_ratelimited(&pdev->dev, "the board was busy, and %u samples were lost\n", lost);
		pico->scans += lost / pico->channels;
	}
	pico->next = le32_to_cpu(message->number) + count;

	for (i = 0; i + pico->channels <= count; i += pico->channels) {
		u64 cycles = pico->scans++ * pico->cycles * pico->channels;

		memcpy(pico->scan.values, message->values + i, pico->channels * sizeof(__le16));
		iio_push_to_buffers_with_timestamp(iio, &pico->scan,
						   pico->start + mul_u64_u32_div(cycles, 125, 6));
	}
}

static int pico_adc_start(struct iio_dev *iio)
{
	struct pico_adc *pico = iio_priv(iio);
	struct {
		u8 port;
		u8 inputs;
		__le32 cycles;
	} __packed tx = { };
	int ret;

	pico->channels = bitmap_weight(iio->active_scan_mask, PICO_ADC_CHANNELS);
	/* Only the time */
	if (!pico->channels)
		return -EINVAL;
	pico->cycles = DIV_ROUND_CLOSEST(PICO_ADC_CLOCK_HZ, READ_ONCE(pico->hz) * pico->channels);
	if (pico->cycles < PICO_ADC_MIN_CYCLES || pico->cycles > PICO_ADC_MAX_CYCLES)
		return -EINVAL;
	tx.inputs = *iio->active_scan_mask & GENMASK(PICO_ADC_CHANNELS - 1, 0);
	tx.cycles = cpu_to_le32(pico->cycles);
	pico->next = 0;
	pico->scans = 0;
	pico->start = iio_get_time_ns(iio);

	ret = dln2_register_event_cb(pico->pdev, PICO_ADC_SAMPLES, pico_adc_event);
	if (ret)
		return ret;
	ret = dln2_transfer_tx(pico->pdev, PICO_ADC_START, &tx, sizeof(tx));
	if (ret)
		dln2_unregister_event_cb(pico->pdev, PICO_ADC_SAMPLES);
	/* The board only refuses what is right if a pin is in use as GPIO */
	return ret == -EREMOTEIO ? -EBUSY : ret;
}

static int pico_adc_stop(struct iio_dev *iio)
{
	struct pico_adc *pico = iio_priv(iio);
	u8 port = 0;

	/* If the board has been disconnected there is nothing to stop */
	dln2_transfer_tx(pico->pdev, PICO_ADC_STOP, &port, sizeof(port));
	dln2_unregister_event_cb(pico->pdev, PICO_ADC_SAMPLES);
	return 0;
}

static const struct iio_buffer_setup_ops pico_adc_buffer_ops = {
	.postenable = pico_adc_start,
	.predisable = pico_adc_stop,
};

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
	.write_raw = pico_adc_write_raw,
	.read_label = pico_adc_read_label,
};

#define PICO_ADC_SCAN(_index)							\
	.info_mask_shared_by_all = BIT(IIO_CHAN_INFO_SAMP_FREQ),		\
	.scan_index = _index,							\
	.scan_type = { .sign = 'u', .realbits = 12, .storagebits = 16, .endianness = IIO_LE }

#define PICO_ADC_VOLTAGE(_channel) {						\
	.type = IIO_VOLTAGE,							\
	.indexed = 1,								\
	.channel = _channel,							\
	.info_mask_separate = BIT(IIO_CHAN_INFO_RAW) | BIT(IIO_CHAN_INFO_SCALE),	\
	PICO_ADC_SCAN(_channel),						\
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
		PICO_ADC_SCAN(PICO_ADC_TEMPERATURE),
	},
	IIO_CHAN_SOFT_TIMESTAMP(PICO_ADC_CHANNELS),
};

#if IS_REACHABLE(CONFIG_IIO_KFIFO_BUF)
static int pico_adc_add_buffer(struct device *dev, struct iio_dev *iio)
{
	return devm_iio_kfifo_buffer_setup(dev, iio, &pico_adc_buffer_ops);
}
#else
static int pico_adc_add_buffer(struct device *dev, struct iio_dev *iio)
{
	(void)pico_adc_buffer_ops;
	return 0;
}
#endif

static int pico_adc_probe(struct platform_device *pdev)
{
	struct iio_dev *iio = devm_iio_device_alloc(&pdev->dev, sizeof(struct pico_adc));
	struct pico_adc *pico;
	int ret;

	if (!iio)
		return -ENOMEM;
	pico = iio_priv(iio);
	pico->pdev = pdev;
	pico->hz = PICO_ADC_DEFAULT_HZ;
	platform_set_drvdata(pdev, iio);
	iio->name = "pico-adc";
	iio->info = &pico_adc_info;
	iio->modes = INDIO_DIRECT_MODE;
	iio->channels = pico_adc_channels;
	iio->num_channels = ARRAY_SIZE(pico_adc_channels);
	if (pico_version(&pdev->dev) >= 0x0015) {
		ret = pico_adc_add_buffer(&pdev->dev, iio);
		if (ret)
			return ret;
	}
	return devm_iio_device_register(&pdev->dev, iio);
}

struct platform_driver pico_adc_driver = {
	.probe = pico_adc_probe,
	.driver.name = "pico-adc",
};
