# SPDX-License-Identifier: GPL-2.0-only OR MIT
# Kernels built with clang need: make LLVM=1
obj-m := pico-spi.o
KERNEL ?= $(shell uname -r)
KDIR ?= /lib/modules/$(KERNEL)/build

all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) modules
clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean
