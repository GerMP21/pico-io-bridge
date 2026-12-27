# SPDX-License-Identifier: GPL-2.0-only OR MIT
obj-m := pico-io.o
pico-io-y := core.o i2c.o adc.o gpio.o onewire.o pwm.o spi.o
KERNEL ?= $(shell uname -r)
KDIR ?= /lib/modules/$(KERNEL)/build

# A module needs the same compiler as its kernel
ifneq ($(shell grep -s '^CONFIG_CC_IS_CLANG=y' $(KDIR)/.config),)
export LLVM ?= 1
endif

# Linux 7.0 moved it from the platform devices to all of them, and distributions can have copied that
ifneq ($(shell grep -s 'const char \*driver_override;' $(srctree)/include/linux/platform_device.h),)
ccflags-y += -DPLATFORM_DRIVER_OVERRIDE
endif

# Linux 6.17 made it return the errors
ifneq ($(shell grep -sE 'int[[:space:]]+.\*set.{2}struct gpio_chip' $(srctree)/include/linux/gpio/driver.h),)
ccflags-y += -DGPIO_SET_RETURNS_INT
endif

all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) modules
clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean
