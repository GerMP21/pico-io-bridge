// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * Adds the SPI devices.
 *
 * The driver spi-dln2 only offers a controller. Linux expects somebody else to say what is connected
 * to it, such as the firmware of the computer, and has no way to do it from user space. This adds one
 * device without a driver to the chip select of the board, and to no other controller. A udev rule can
 * then give it to spidev, or to any other driver.
 *
 * The board has three more chip selects, which are GPIO until somebody writes their numbers in the file
 * "extra_chip_selects" of the platform device.
 */
#include <linux/bitmap.h>
#include <linux/device.h>
#include <linux/sched/signal.h>
#include <linux/spi/spi.h>
#include <linux/mfd/dln2.h>
#include "pico-io.h"

#define PICO_SPI	"pico-spi"

/* Only this board has it */
#define PICO_SPI_ENABLE_CS	DLN2_CMD(0x40, 0x02)

/* Set by spi-dln2 */
static struct spi_controller *controller(struct device *dev)
{
	if (!dev->driver || strcmp(dev->driver->name, "dln2-spi") || !pico_is_function(dev, "dln2-spi"))
		return NULL;
	return dev_get_drvdata(dev);
}

/* With the lock of the platform device, so that the controller can't leave */
static int add_device(struct spi_controller *host, unsigned int cs)
{
	struct spi_board_info info = {
		.modalias = PICO_SPI,
		.max_speed_hz = 1000000,
		.chip_select = cs,
	};

	/* The controller removes the device when it leaves */
	return spi_new_device(host, &info) ? 0 : -ENODEV;
}

struct wanted {
	unsigned int cs;
	struct device *found;
};

static int match_device(struct device *dev, void *data)
{
	struct wanted *wanted = data;

	if (dev->bus != &spi_bus_type || strcmp(to_spi_device(dev)->modalias, PICO_SPI) ||
	    spi_get_chipselect(to_spi_device(dev), 0) != wanted->cs)
		return 0;
	wanted->found = get_device(dev);
	return 1;
}

/* It has to be put later */
static struct device *find_device(struct spi_controller *host, unsigned int cs)
{
	struct wanted wanted = { .cs = cs };

	device_for_each_child(&host->dev, &wanted, match_device);
	return wanted.found;
}

static int enable_cs(struct device *dev, unsigned int cs, bool enable)
{
	u8 tx[] = { cs, enable };
	int ret = dln2_transfer_tx(to_platform_device(dev), PICO_SPI_ENABLE_CS, tx, sizeof(tx));

	/* The board only refuses it if the pin is in use as GPIO */
	return ret == -EREMOTEIO ? -EBUSY : ret;
}

static int set_cs(struct device *dev, struct spi_controller *host, unsigned int cs, bool enable)
{
	struct device *found = find_device(host, cs);
	int ret = 0;

	if (enable && !found) {
		ret = enable_cs(dev, cs, true);
		if (!ret) {
			ret = add_device(host, cs);
			if (ret)
				enable_cs(dev, cs, false);
		}
	} else if (!enable && found) {
		spi_unregister_device(to_spi_device(found));
		ret = enable_cs(dev, cs, false);
	}
	put_device(found);
	return ret;
}

/* These two don't wait for the lock, because whoever has it can be waiting for them, to remove the file */
static ssize_t extra_chip_selects_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	DECLARE_BITMAP(enabled, 8) = { };
	struct spi_controller *host;
	struct device *found;
	unsigned int cs;

	if (!device_trylock(dev))
		return restart_syscall();
	host = controller(dev);
	for (cs = 1; host && cs < min(host->num_chipselect, 8); cs++) {
		found = find_device(host, cs);
		if (found)
			__set_bit(cs, enabled);
		put_device(found);
	}
	device_unlock(dev);
	return sysfs_emit(buf, "%*pbl\n", 8, enabled);
}

/* A list, such as "1-2" or "1,3". The ones that aren't in it are turned off. */
static ssize_t extra_chip_selects_store(struct device *dev, struct device_attribute *attr,
					const char *buf, size_t count)
{
	DECLARE_BITMAP(wanted, 8);
	struct spi_controller *host;
	unsigned int cs;
	int ret = bitmap_parselist(buf, wanted, 8);

	if (ret)
		return ret;
	if (!device_trylock(dev))
		return restart_syscall();
	host = controller(dev);
	if (!host)
		ret = -ENODEV;
	else if (test_bit(0, wanted) || find_next_bit(wanted, 8, host->num_chipselect) < 8)
		ret = -EINVAL;
	for (cs = 1; !ret && cs < min(host->num_chipselect, 8); cs++)
		ret = set_cs(dev, host, cs, test_bit(cs, wanted));
	device_unlock(dev);
	return ret ?: count;
}
static DEVICE_ATTR_RW(extra_chip_selects);

void pico_spi_add(struct device *dev)
{
	struct spi_controller *host = controller(dev);

	if (!host)
		return;
	if (add_device(host, 0)) {
		dev_warn(dev, "the SPI device could not be added\n");
		return;
	}
	if (host->num_chipselect > 1 && device_create_file(dev, &dev_attr_extra_chip_selects))
		dev_warn(dev, "the other chip selects can't be used\n");
}

/* The driver is leaving, and it takes the devices with it */
void pico_spi_unbind(struct device *dev)
{
	if (controller(dev))
		device_remove_file(dev, &dev_attr_extra_chip_selects);
}

void pico_spi_remove(struct device *dev)
{
	struct spi_controller *host = controller(dev);
	unsigned int cs;

	pico_spi_unbind(dev);
	for (cs = 0; host && cs < host->num_chipselect; cs++) {
		struct device *found = find_device(host, cs);

		if (found) {
			spi_unregister_device(to_spi_device(found));
			if (cs)
				enable_cs(dev, cs, false);
		}
		put_device(found);
	}
}
