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

/* The version of the firmware, such as 0x0015 for 0.15. Only for the functions of this board. */
u16 pico_version(struct device *dev);

/* 1-Wire is part of the GPIO device. Without it, or in a kernel that doesn't have it, this is NULL. */
struct pico_onewire;
struct pico_onewire *pico_onewire_create(struct platform_device *pdev);
struct pico_onewire *pico_gpio_onewire(struct device *dev);
extern const struct attribute_group *pico_gpio_groups[];

/* PWM is part of the GPIO device too */
int pico_pwm_create(struct platform_device *pdev);

/* SPI keeps the driver spi-dln2. These add and remove its devices, with the lock of the platform device. */
void pico_spi_add(struct device *dev);
void pico_spi_unbind(struct device *dev);
void pico_spi_remove(struct device *dev);

#endif
