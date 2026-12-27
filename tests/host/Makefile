# SPDX-License-Identifier: CC0-1.0
# Tests of the firmware on the computer, without a Pico. See README.md.
ROOT = ../..
TINYUSB = $(ROOT)/pico-sdk/lib/tinyusb/src
FIRMWARE = $(addprefix $(ROOT)/,dln2.c dln2-pin.c dln2-i2c.c dln2-spi.c dln2-adc.c dln2-gpio.c dln2-onewire.c dln2-pwm.c cdc-uart.c)
CFLAGS = -std=gnu11 -g -O1 -Isdk -I$(ROOT) -DPICO_HOST=1
SANITIZE = -fsanitize=address,undefined -fno-sanitize=alignment
HEADERS = $(wildcard $(ROOT)/*.h $(ROOT)/logic/*.h) $(shell find sdk tinyusb -name '*.h')

.PHONY: test clean
test: test_host test_host_rs485
	./test_host
	./test_host_rs485

test_host_rs485: CFLAGS += -DCDC_UART_RS485=1
test_host test_host_rs485: test_host.c $(FIRMWARE) $(ROOT)/logic/trigger.c $(HEADERS)
	$(CC) $(CFLAGS) $(SANITIZE) -Itinyusb -o $@ $(filter-out %dln2-adc.c %dln2-gpio.c,$(filter %.c,$^))

# The emulator has the real TinyUSB, from the submodule of the pico-sdk
USB = usbip.c $(addprefix $(TINYUSB)/,tusb.c common/tusb_fifo.c device/usbd.c device/usbd_control.c class/cdc/cdc_device.c)
FLAGS = -w -I$(TINYUSB) -DCFG_TUSB_MCU=OPT_MCU_RP2040 -DCFG_TUSB_OS=OPT_OS_NONE

emulator: emulator.c $(USB) $(ROOT)/logic/sump.c $(ROOT)/logic/trigger.c $(ROOT)/driver.c $(ROOT)/usb_descriptors.c $(FIRMWARE) $(HEADERS)
	$(CC) $(CFLAGS) $(FLAGS) -o $@ $(filter %.c,$^)

clean:
	rm -f test_host test_host_rs485 emulator
