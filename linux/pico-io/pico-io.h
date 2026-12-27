/* SPDX-License-Identifier: GPL-2.0-only OR MIT */
#ifndef _PICO_IO_H_
#define _PICO_IO_H_

#include <linux/platform_device.h>

/* The drivers that take the place of the ones of dln2, only in this board */
extern struct platform_driver pico_i2c_driver;
extern struct platform_driver pico_adc_driver;
extern struct platform_driver pico_gpio_driver;

/* If the platform device is a function of dln2 with this name, in this board */
bool pico_is_function(struct device *dev, const char *name);

/* SPI keeps the driver spi-dln2. These add and remove its device. */
void pico_spi_add(struct device *dev);
void pico_spi_remove(struct device *dev);

#endif
