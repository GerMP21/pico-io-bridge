# SPDX-License-Identifier: CC0-1.0
# Tests of the firmware on the computer, without a Pico. See README.md.
ROOT = ../..
TINYUSB = $(ROOT)/pico-sdk/lib/tinyusb/src
FIRMWARE = $(addprefix $(ROOT)/,dln2.c dln2-pin.c dln2-i2c.c dln2-spi.c dln2-adc.c dln2-gpio.c cdc-uart.c)
CFLAGS = -std=gnu11 -g -O1 -Isdk -I$(ROOT)
SANITIZE = -fsanitize=address,undefined -fno-sanitize=alignment
HEADERS = $(wildcard $(ROOT)/*.h) $(shell find sdk tinyusb -name '*.h')

.PHONY: test clean all_emulators
test: test_host test_host_rs485
	./test_host
	./test_host_rs485

test_host_rs485: CFLAGS += -DCDC_UART_RS485=1
test_host test_host_rs485: test_host.c $(FIRMWARE) $(HEADERS)
	$(CC) $(CFLAGS) $(SANITIZE) -Itinyusb -o $@ $(filter-out %dln2-adc.c %dln2-gpio.c,$(filter %.c,$^))

# With the real TinyUSB, from the submodule of the pico-sdk
all_emulators: emulator logic_emulator
USB = usbip.c $(addprefix $(TINYUSB)/,tusb.c common/tusb_fifo.c device/usbd.c device/usbd_control.c class/cdc/cdc_device.c)
FLAGS = -w -I$(TINYUSB) -DCFG_TUSB_MCU=OPT_MCU_RP2040 -DCFG_TUSB_OS=OPT_OS_NONE

logic_emulator: logic_emulator.c $(ROOT)/logic/sump.c $(ROOT)/logic/usb_descriptors.c $(USB) $(wildcard $(ROOT)/logic/*.h) $(HEADERS)
	$(CC) -I$(ROOT)/logic $(CFLAGS) $(FLAGS) -o $@ $(filter %.c,$^)

emulator: emulator.c $(USB) $(ROOT)/driver.c $(ROOT)/usb_descriptors.c $(FIRMWARE) $(HEADERS)
	$(CC) $(CFLAGS) $(FLAGS) -o $@ $(filter %.c,$^)

clean:
	rm -f test_host test_host_rs485 emulator logic_emulator
