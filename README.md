# Raspberry Pi Pico USB I/O Board

This project turns the Raspberry Pi Pico into a USB I/O Board.

It implements the USB protocol used by the dln2 Linux drivers and in addition it supports 2 CDC UARTS.

<img src="./pinout.svg" width="50%">

This is a fork of [notro/pico-usb-io-board](https://github.com/notro/pico-usb-io-board), prepared to be used as a bridge by [Interpres](https://github.com/GerMP21/Interpres-Glossa). The [changelog](CHANGELOG.md) says what is different. The [wiki](https://github.com/notro/pico-usb-io-board/wiki) of the original project has more information.

> **This version hasn't been tried on a real Pico yet.** It was tested with an emulated one and the drivers of Linux 7.0.


# What it has

| Bus | Pins | Limits |
|---|---|---|
| I2C | SDA GP4, SCL GP5 | 100 kHz, 256 bytes at once. It needs external pull-up resistors |
| SPI | MISO GP16, CS GP17, SCK GP18, MOSI GP19 | One chip, modes 0 to 3, up to 62.5 MHz |
| UART | TX GP0, RX GP1 | No flow control |
| UART | TX GP8, RX GP9 | No flow control |
| ADC | GP26, GP27, GP28 | 10 bits, 0 to 3.3 V |
| GPIO | Any other from GP0 to GP22, and the LED in GP25 as an output | |

**All the pins are 3.3 V. 5 V destroys them.**


# Download

The [releases](https://github.com/GerMP21/pico-usb-io-board/releases) have the compiled firmware, the udev rule and the kernel module. There are none yet. The last run of [Firmware](https://github.com/GerMP21/pico-usb-io-board/actions/workflows/firmware.yml) also has them, for people with a GitHub account.


# Build

It needs Git, CMake, Make, Python 3, a C and C++ compiler for the computer and another one for ARM. In Arch Linux:
```
$ sudo pacman -S --needed git cmake make gcc python arm-none-eabi-gcc arm-none-eabi-newlib
```

In Debian and Ubuntu:
```
$ sudo apt install git cmake make g++ python3 gcc-arm-none-eabi libnewlib-arm-none-eabi libstdc++-arm-none-eabi-newlib
```

Then:
```
$ cd pico-usb-io-board
$ ./build.sh
```

The first time it also downloads the pico-sdk. The firmware is ```build/dln2.uf2```. The ```BUILD_DIR``` environment variable can be used to put the build files elsewhere.

It was built with GCC 13.2 for ARM, of Ubuntu 24.04. Newer ones haven't been tried.


# Install

1. Hold the BOOTSEL button of the Pico while connecting it. It appears as a drive called ```RPI-RP2```.
2. Copy ```dln2.uf2``` to it. The Pico restarts as the I/O board.

```lsusb``` shows it as ```1d50:6170```, and ```lsusb -v -d 1d50:6170``` has the version in ```bcdDevice```, which is ```0.13```.


# Use from Linux

**The serial ports** work by themselves, as ```/dev/ttyACM*```.

**I2C, GPIO and ADC** need a udev rule, because the ```dln2``` driver of Linux doesn't know this board:
```
$ sudo cp linux/60-pico-usb-io-board.rules /etc/udev/rules.d/
$ sudo udevadm control --reload
```

**SPI** also needs a small module, because Linux creates the controller but no device for it. Install DKMS and the headers of the kernel, and then:
```
$ sudo cp -r linux/pico-spi /usr/src/pico-spi-0.13
$ sudo dkms install pico-spi/0.13
```

If the kernel was built with clang, such as the one of CachyOS, it also needs clang, LLVM and LLD. That case hasn't been tried.

Then connect the board again. The nodes belong to root unless another rule gives them to a group.

[INTEGRATION.md](INTEGRATION.md) has every node, limit and error, for programs that use the board.


# Test

[tests/host](tests/host/README.md) tests the firmware without a Pico. The Python tests in ```tests``` need one.


# Release

1. The version must be the same in ```bcdDevice``` of ```usb_descriptors.c```, in ```linux/pico-spi/dkms.conf``` and in ```CHANGELOG.md```. ```./package.sh v0.13``` checks it.
2. Push a tag. GitHub compiles, tests and publishes it. ```v0.13-rc.1``` makes a preliminary release:
```
$ git tag v0.13-rc.1
$ git push origin v0.13-rc.1
```

A final one, such as ```v0.13```, is refused while the changelog says that the version is not released.


# License

Unless otherwise stated, all code and data is licensed under a [CC0 license](https://creativecommons.org/publicdomain/zero/1.0/). The kernel module in ```linux/pico-spi``` is GPL-2.0-only OR MIT.

The [Openmoko Product ID](https://github.com/openmoko/openmoko-usb-oui) [1d50:6170](https://github.com/openmoko/openmoko-usb-oui/pull/35) can only be used under a [FOSS license](https://github.com/openmoko/openmoko-usb-oui#conditions).

["Raspberry Pi Pico Pinout Diagram"](https://www.raspberrypi.com/documentation/microcontrollers/images/Pico-R3-SDK11-Pinout.svg) by [Raspberry Pi (Trading) Ltd](https://www.raspberrypi.com/), used under [CC BY-SA](https://creativecommons.org/licenses/by-sa/4.0/) / Pinout simplified from original
