// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * Everything that the Pico USB I/O Board can do and the drivers of Linux can't.
 *
 * The board works with the drivers for the DLN-2 adapter. dln2 stays, because it has the USB connection,
 * and makes one platform device for each function. This module gives some of them to its own drivers, which
 * use commands that only this board has. It doesn't touch the ones of other adapters.
 */
#include <linux/device.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/usb.h>
#include "pico-io.h"

#define PICO_VENDOR	0x1d50
#define PICO_PRODUCT	0x6170
/* The first version with the commands. Each function checks if it needs a later one. */
#define PICO_VERSION	0x0014

static const struct {
	const char *name;
	struct platform_driver *driver;
} functions[] = {
	{ "dln2-i2c", &pico_i2c_driver },
	{ "dln2-adc", &pico_adc_driver },
	{ "dln2-gpio", &pico_gpio_driver },
};

bool pico_is_function(struct device *dev, const char *name)
{
	struct usb_device *usb;

	/* They are children of a USB interface */
	if (strcmp(to_platform_device(dev)->name, name) || !dev->parent || !dev->parent->type ||
	    strcmp(dev->parent->type->name ?: "", "usb_interface"))
		return false;

	usb = interface_to_usbdev(to_usb_interface(dev->parent));
	return le16_to_cpu(usb->descriptor.idVendor) == PICO_VENDOR &&
	       le16_to_cpu(usb->descriptor.idProduct) == PICO_PRODUCT &&
	       le16_to_cpu(usb->descriptor.bcdDevice) >= PICO_VERSION;
}

u16 pico_version(struct device *dev)
{
	return le16_to_cpu(interface_to_usbdev(to_usb_interface(dev->parent))->descriptor.bcdDevice);
}

static struct device_driver *driver_for(struct device *dev)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(functions); i++)
		if (pico_is_function(dev, functions[i].name))
			return &functions[i].driver->driver;
	return NULL;
}

/* Which driver the device is for. Any, with an empty name. */
static int set_override(struct device *dev, const char *name)
{
#ifdef PLATFORM_DRIVER_OVERRIDE
	return driver_set_override(dev, &to_platform_device(dev)->driver_override, name, strlen(name));
#else
	return device_set_driver_override(dev, name);
#endif
}

static int notify(struct notifier_block *nb, unsigned long action, void *data)
{
	struct device *dev = data;
	struct device_driver *driver;

	if (action == BUS_NOTIFY_ADD_DEVICE) {
		/* Before Linux looks for its driver */
		driver = driver_for(dev);
		if (driver && set_override(dev, driver->name))
			dev_warn(dev, "it keeps the driver of dln2\n");
	} else if (action == BUS_NOTIFY_BOUND_DRIVER) {
		pico_spi_add(dev);
	} else if (action == BUS_NOTIFY_UNBIND_DRIVER) {
		pico_spi_unbind(dev);
	}
	return NOTIFY_DONE;
}

static struct notifier_block notifier = { .notifier_call = notify };

/* Boards that were already connected, probably with the drivers of dln2 */
static int take(struct device *dev, void *unused)
{
	struct device_driver *driver = driver_for(dev);

	if (driver && dev->driver != driver && !set_override(dev, driver->name)) {
		device_release_driver(dev);
		if (device_attach(dev) < 0)
			dev_warn(dev, "it could not be taken\n");
	}
	/* With the lock, so that the driver can't leave */
	device_lock(dev);
	pico_spi_add(dev);
	device_unlock(dev);
	return 0;
}

static int give_back(struct device *dev, void *unused)
{
	if (driver_for(dev) && !set_override(dev, "") && device_attach(dev) < 0)
		dev_warn(dev, "it could not be given back\n");
	device_lock(dev);
	pico_spi_remove(dev);
	device_unlock(dev);
	return 0;
}

static int __init pico_io_init(void)
{
	int i, ret;

	for (i = 0; i < ARRAY_SIZE(functions); i++) {
		ret = platform_driver_register(functions[i].driver);
		if (ret)
			goto unregister;
	}
	ret = bus_register_notifier(&platform_bus_type, &notifier);
	if (ret)
		goto unregister;
	/*
	 * If a board is being connected right now both ways can find it. The second SPI device is refused
	 * because the chip select is in use, and the rest already has its driver.
	 */
	bus_for_each_dev(&platform_bus_type, NULL, NULL, take);
	return 0;

unregister:
	while (i--)
		platform_driver_unregister(functions[i].driver);
	return ret;
}

static void __exit pico_io_exit(void)
{
	int i;

	bus_unregister_notifier(&platform_bus_type, &notifier);
	for (i = 0; i < ARRAY_SIZE(functions); i++)
		platform_driver_unregister(functions[i].driver);
	bus_for_each_dev(&platform_bus_type, NULL, NULL, give_back);
}

module_init(pico_io_init);
module_exit(pico_io_exit);

MODULE_DESCRIPTION("Pico USB I/O Board");
MODULE_LICENSE("Dual MIT/GPL");
MODULE_SOFTDEP("pre: spi-dln2");
