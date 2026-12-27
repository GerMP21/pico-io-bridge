// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * Adds the SPI device.
 *
 * The driver spi-dln2 only offers a controller. Linux expects somebody else to say what is connected
 * to it, such as the firmware of the computer, and has no way to do it from user space. This adds one
 * device without a driver to the chip select of the board, and to no other controller. A udev rule can
 * then give it to spidev, or to any other driver.
 */
#include <linux/device.h>
#include <linux/spi/spi.h>
#include "pico-io.h"

#define PICO_SPI	"pico-spi"

/* Set by spi-dln2 */
static struct spi_controller *controller(struct device *dev)
{
	if (!dev->driver || strcmp(dev->driver->name, "dln2-spi") || !pico_is_function(dev, "dln2-spi"))
		return NULL;
	return dev_get_drvdata(dev);
}

void pico_spi_add(struct device *dev)
{
	struct spi_board_info info = {
		.modalias = PICO_SPI,
		.max_speed_hz = 1000000,
	};
	struct spi_controller *host = controller(dev);

	/* The controller removes the device when it leaves */
	if (host && !spi_new_device(host, &info))
		dev_warn(dev, "the SPI device could not be added\n");
}

static int remove_device(struct device *dev, void *unused)
{
	if (dev->bus == &spi_bus_type && !strcmp(to_spi_device(dev)->modalias, PICO_SPI))
		spi_unregister_device(to_spi_device(dev));
	return 0;
}

void pico_spi_remove(struct device *dev)
{
	struct spi_controller *host = controller(dev);

	if (host)
		device_for_each_child(&host->dev, NULL, remove_device);
}
