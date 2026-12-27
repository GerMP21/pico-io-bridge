# Tests without a Pico

## Protocol

```
$ make -C tests/host
```

Sends to the firmware the messages that the Linux drivers send, and checks the replies. It takes a second and needs nothing else.

## With the drivers of Linux

`emulator` is this firmware with the real TinyUSB, connected to the USB of Linux through `vhci-hcd`. Linux sees a Pico, and any program can use it. The top of `emulator.c` says what is connected to its pins.

`check_linux.py` runs it, uses every bus through its device node, disconnects it and does it again.

**Use a virtual machine.** It needs root and loads kernel modules. It also needs `linux/60-pico-usb-io-board.rules`, the `pico-spi` module, optionally `pico-i2c`, and the modules `vhci-hcd`, `dln2`, `cdc-acm` and `spidev`.

```
$ ./build.sh    # the first time, because it downloads TinyUSB
$ make -C tests/host all_emulators
# modprobe vhci-hcd
# tests/host/check_linux.py
# tests/host/check_logic.py
```

It passed with Linux 7.0 of Ubuntu.

`logic_emulator` and `check_logic.py` do the same with the logic analyzer and `sigrok-cli`. Their pins are a counter, so every sample can be checked.

## In a simulated RP2040

```
$ ./build.sh
$ tests/sim/run.sh
```

Runs the compiled logic analyzer in [rp2040js](https://github.com/wokwi/rp2040js), with its PIO, DMA and USB. It needs Node.js.

## What none of them proves

Electricity, the real clocks, and the real timing. Interrupts and the USB hardware are only proved for the logic analyzer, and only as the simulator imitates them. The Python tests in `tests` need a real Pico.
