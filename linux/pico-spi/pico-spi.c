// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * Adds the SPI device of the Pico USB I/O Board.
 *
 * The driver spi-dln2 only offers a controller. Linux expects somebody else to say what is connected
 * to it, such as the firmware of the computer, and has no way to do it from user space. This module
 * adds one device without a driver to the chip select of the board, and to no other controller.
 * A udev rule can then give it to spidev, or to any other driver.
 */
#include <linux/device.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/spi/spi.h>
#include <linux/usb.h>

#define PICO_VENDOR	0x1d50
#define PICO_PRODUCT	0x6170

static bool is_pico_spi(struct device *dev)
{
	struct usb_device *usb;

	/* dln2 is a driver of USB interfaces, and the parent of its functions */
	if (!dev->driver || strcmp(dev->driver->name, "dln2-spi") ||
	    !dev->parent || !dev->parent->type ||
	    strcmp(dev->parent->type->name ?: "", "usb_interface"))
		return false;

	usb = interface_to_usbdev(to_usb_interface(dev->parent));
	return le16_to_cpu(usb->descriptor.idVendor) == PICO_VENDOR &&
	       le16_to_cpu(usb->descriptor.idProduct) == PICO_PRODUCT;
}

/* With the lock of the device, so that its driver can't leave */
static void add_device(struct device *dev)
{
	struct spi_board_info info = {
		.modalias = "pico-spi",
		.max_speed_hz = 1000000,
	};
	struct spi_controller *host;

	if (!is_pico_spi(dev))
		return;

	/* Set by spi-dln2. The controller removes the device when it leaves. */
	host = dev_get_drvdata(dev);
	if (host && !spi_new_device(host, &info))
		dev_warn(dev, "the SPI device could not be added\n");
}

static int add_connected(struct device *dev, void *unused)
{
	device_lock(dev);
	add_device(dev);
	device_unlock(dev);
	return 0;
}

static int notify(struct notifier_block *nb, unsigned long action, void *data)
{
	if (action == BUS_NOTIFY_BOUND_DRIVER)
		add_device(data);
	return NOTIFY_DONE;
}

static struct notifier_block notifier = { .notifier_call = notify };

static int __init pico_spi_init(void)
{
	int ret = bus_register_notifier(&platform_bus_type, &notifier);

	if (ret)
		return ret;
	/*
	 * Boards that were already connected. If one is being connected right now both ways can find
	 * it, and the second device is refused because the chip select is in use.
	 */
	bus_for_each_dev(&platform_bus_type, NULL, NULL, add_connected);
	return 0;
}

static int remove_device(struct device *dev, void *unused)
{
	if (dev->bus == &spi_bus_type && !strcmp(to_spi_device(dev)->modalias, "pico-spi"))
		spi_unregister_device(to_spi_device(dev));
	return 0;
}

static int remove_from_host(struct device *dev, void *unused)
{
	struct spi_controller *host;

	device_lock(dev);
	if (is_pico_spi(dev)) {
		host = dev_get_drvdata(dev);
		if (host)
			device_for_each_child(&host->dev, NULL, remove_device);
	}
	device_unlock(dev);
	return 0;
}

static void __exit pico_spi_exit(void)
{
	bus_unregister_notifier(&platform_bus_type, &notifier);
	bus_for_each_dev(&platform_bus_type, NULL, NULL, remove_from_host);
}

module_init(pico_spi_init);
module_exit(pico_spi_exit);

MODULE_DESCRIPTION("SPI device of the Pico USB I/O Board");
MODULE_LICENSE("Dual MIT/GPL");
MODULE_SOFTDEP("pre: spi-dln2");
