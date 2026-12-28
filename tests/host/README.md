# Tests without a Pico

## Protocol

```
$ make -C tests/host
```

Sends to the firmware the messages that the Linux drivers send, and checks the replies. It takes a second and needs nothing else.

## With the drivers of Linux

`emulator` is this firmware with the real TinyUSB, connected to the USB of Linux through `vhci-hcd`. Linux sees a Pico, and any program can use it. The top of `emulator.c` says what is connected to its pins.

`check_linux.py` runs it, uses every bus through its device node, disconnects it and does it again.

**Use a virtual machine.** It needs root and loads kernel modules. It also needs `linux/60-pico-usb-io-board.rules`, the `pico-io` module and the modules `vhci-hcd`, `dln2`, `cdc-acm` and `spidev`.

```
$ ./build.sh    # the first time, because it downloads TinyUSB
$ make -C tests/host emulator
# modprobe vhci-hcd
# tests/host/check_linux.py
# tests/host/check_logic.py
```

With names, `check_linux.py` only does those checks: `i2c`, `second-i2c`, `spi`, `chip-selects`, `gpio`, `onewire`, `pwm`, `pwm-device`, `adc`, `adc-recording`, `uart`, `uart-errors` and `reconnect`. `check_logic.py` has two parts, `captures` and `triggers`.

It passed with Linux 7.0 of Ubuntu.

`check_logic.py` does the same with the logic analyzer and `sigrok-cli`. Its pins are a counter, so every sample can be checked.

## In a simulated RP2040

```
$ ./build.sh
$ tests/sim/run.sh
```

Runs the compiled firmware in [rp2040js](https://github.com/wokwi/rp2040js), with its USB: the commands of `linux/pico-io`, GPIO interrupts, USB resets, 1-Wire against thermometers with the fastest and the slowest times that they can have, the chip selects of SPI, PWM, the recordings of the ADC, the logic analyzer with its PIO, DMA and triggers, and the serial ports made with the PIO, against a UART with its own clock. It needs Node.js.

## What none of them proves

Electricity, the real clocks, and the real timing. The hardware of the RP2040 is only proved as the simulator imitates it, and the data of SPI and the first two serial ports not even that. The Python tests in `tests` need a real Pico.
