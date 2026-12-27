# SPDX-License-Identifier: GPL-2.0-only OR MIT
obj-m := pico-spi.o
KERNEL ?= $(shell uname -r)
KDIR ?= /lib/modules/$(KERNEL)/build

# A module needs the same compiler as its kernel
ifneq ($(shell grep -s '^CONFIG_CC_IS_CLANG=y' $(KDIR)/.config),)
export LLVM ?= 1
endif

all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) modules
clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean
