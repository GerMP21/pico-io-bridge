# Raspberry Pi Pico USB I/O Board

This project turns the Raspberry Pi Pico into a USB I/O Board.

It implements the USB protocol used by the dln2 Linux drivers and in addition it supports 2 CDC UARTS.

<img src="./pinout.svg" width="50%">

This is a fork of [notro/pico-usb-io-board](https://github.com/notro/pico-usb-io-board), prepared to be used as a bridge by [Interpres](https://github.com/GerMP21/Interpres-Glossa). The [changelog](CHANGELOG.md) says what is different. The [wiki](https://github.com/notro/pico-usb-io-board/wiki) of the original project has more information.

> **This version hasn't been tried on a real Pico yet.** It was tested with an emulated one and the drivers of Linux 7.0.


# What it has

| Bus | Pins | Limits |
|---|---|---|
| I2C | SDA GP4, SCL GP5 | 100 kHz, or up to 1 MHz with the kernel module. 256 bytes at once. It needs external pull-up resistors |
| SPI | MISO GP16, CS GP17, SCK GP18, MOSI GP19 | One chip, modes 0 to 3, up to 50 MHz |
| UART | TX GP0, RX GP1 | No flow control. It counts reception errors |
| UART | TX GP8, RX GP9 | The same |
| UART | TX GP12, RX GP13 | The same. It is made with the PIO |
| UART | TX GP14, RX GP15 | The same |
| ADC | GP26, GP27, GP28 | 10 bits, or 12 with the kernel module. 0 to 3.3 V |
| GPIO | Any other from GP0 to GP22, and the LED in GP25 as an output | With the kernel module: every edge, pull resistors and debouncing |
| [Logic analyzer](#logic-analyzer) | GP0 to GP15, whatever they are doing | 16 channels, up to 100 MHz |

**All the pins are 3.3 V. 5 V destroys them.**


# Download

The [releases](https://github.com/GerMP21/pico-usb-io-board/releases) have the compiled firmware, the udev rule and the kernel module. There are none yet. The last run of [Firmware](https://github.com/GerMP21/pico-usb-io-board/actions/workflows/firmware.yml) also has them, for people with a GitHub account.


# RS-485

There are two firmwares. ```dln2.uf2``` is the normal one. ```dln2-rs485.uf2``` also turns on the driver of an RS-485 transceiver while it sends, so it works with the cheap ones that have a pin for it.

| Transceiver | First port | Second port |
|---|---|---|
| DI | GP0 | GP8 |
| RO | GP1 | GP9 |
| DE and /RE, joined | GP2 | GP10 |

- **Use a transceiver of 3.3 V**, such as the MAX3485 or the SP3485. The RO of a 5 V one, such as the MAX485, can destroy the Pico.
- GP2 and GP10 are outputs from the moment that the Pico starts, so they aren't GPIO in this firmware. **Don't load it in a circuit that uses them for something else.**
- The other two serial ports, in GP12 to GP15, don't control any direction.
- The driver turns off about 0.05 ms after the last bit, even if the computer is slow.
- Linux shows this firmware as ```Pico USB I/O Board RS-485```.


# Logic analyzer

It is always there, as the last ```ttyACM``` of the board, and works at the same time as everything else.

| | |
|---|---|
| Channels | 16, GP0 to GP15. **3.3 V only** |
| Rate | 48 Hz to 100 MHz. It is exact if it is 100 MHz divided by an integer |
| Longest capture | 229,376 samples with channels 0 to 7 or 8 to 15, and 114,688 with both groups |
| Triggers | None. The capture starts at once |

It works with the ```sigrok-cli``` 0.7.2 and the PulseView that distributions have, with the driver ```ols```. ```if09``` is its port:
```
$ ls /dev/serial/by-id/*Pico_USB_I_O_Board*-if09
```
Here it is ```/dev/ttyACM4```:
```
$ sigrok-cli -d ols:conn=/dev/ttyACM4 --show
$ sigrok-cli -d ols:conn=/dev/ttyACM4 -C 0,1 --config samplerate=1m --samples 100000 -o capture.sr
```

- **It only watches the pins**, so it can also show what the board itself sends and receives: channels 4 and 5 are its I2C, and 0, 1, 8, 9 and 12 to 15 its serial ports. SPI is in GP16 to GP19, which it doesn't see.
- **The memory of the Pico holds the whole capture**, and it is sent at the end. So it is good for fast signals and short times: at 1 MHz it lasts 0.2 seconds.
- **If something can't be done, sigrok waits forever**, because the protocol can't say why. That happens with a trigger, a rate above 100 MHz or below 48 Hz, compression, an external clock, or if samples were lost. Stop it with Ctrl+C.
- A pin that nothing uses has no pull resistor during the capture, so a channel with nothing connected shows noise.
- The program chooses the nearest rate that is possible. For example, 30 MHz becomes 33.3 MHz.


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
$ git clone https://github.com/GerMP21/pico-usb-io-board.git
$ cd pico-usb-io-board
$ ./build.sh
```

The first time it also downloads the pico-sdk. The firmware is ```build/dln2.uf2```, and ```build/dln2-rs485.uf2``` for [RS-485](#rs-485). The ```BUILD_DIR``` environment variable can be used to put the build files elsewhere.

It was built with GCC 13.2 for ARM, of Ubuntu 24.04. Newer ones haven't been tried.


# Install

1. Hold the BOOTSEL button of the Pico while connecting it. It appears as a drive called ```RPI-RP2```.
2. Copy ```dln2.uf2``` to it, or the one for RS-485. The Pico restarts as the I/O board.

```lsusb``` shows it as ```1d50:6170```, and ```lsusb -v -d 1d50:6170``` has the version in ```bcdDevice```, which is ```0.14```.


# Use from Linux

The firmware goes in the Pico, and this goes in the computer. Both are done only once.

| To use | The computer needs |
|---|---|
| Serial ports | Nothing, but the udev rule stops ModemManager from sending bytes to them |
| I2C, GPIO and ADC | The udev rule |
| SPI | The udev rule and the ```pico-io``` module |
| I2C faster than 100 kHz, or with a repeated start | The same |
| ADC with 12 bits, the temperature of the chip, and the supply of the board | The same |
| Every GPIO edge, pull resistors and debouncing | The same |

The rule is needed because the ```dln2``` driver of Linux doesn't know this board. The ```pico-io``` module has what the drivers of Linux can't do: they create the SPI controller but no device for it, have a fixed I2C clock and release the bus between a write and a read, read the ADC with 10 bits, and lose GPIO edges. It only changes this board.

**1. Check that the kernel has the drivers.** This must show five paths. The bus of a missing one will not work:
```
$ modinfo -n dln2 i2c-dln2 spi-dln2 gpio-dln2 dln2-adc
```

**2. Install the module.** It needs DKMS and the headers of the kernel, and also clang, LLVM and LLD if the kernel was built with clang. In CachyOS, which hasn't been tried, they are these, or ```linux-cachyos-lts-headers``` for its LTS kernel:
```
$ sudo pacman -S --needed dkms clang llvm lld linux-cachyos-headers
```
Then, in any distribution:
```
$ sudo cp -r linux/pico-io /usr/src/pico-io-0.14
$ sudo dkms install pico-io/0.14
```

**3. Install the rule:**
```
$ sudo cp linux/60-pico-usb-io-board.rules /etc/udev/rules.d/
$ sudo udevadm control --reload
```

**4. Connect the board again and check it.** There must be one ```spidev```, five ```ttyACM```, one ```gpiochip``` and two files called ```name```, of I2C and the ADC, besides the ones that the computer already had:
```
$ ls /dev/spidev* /dev/ttyACM* /dev/gpiochip*
$ grep -lE 'dln2|pico' /sys/bus/i2c/devices/i2c-*/name /sys/bus/iio/devices/*/name
```

**The I2C clock**, only with the module, goes from 50 kHz to 1 MHz. It is 100 kHz each time that the board is connected. Here ```i2c-7``` is the bus:
```
$ echo 400000 | sudo tee /sys/bus/i2c/devices/i2c-7/bus_frequency
```
Most devices only go up to 400 kHz, and need stronger pull-up resistors than at 100 kHz, such as 2.2 kΩ. To set it always, write a rule in ```/etc/udev/rules.d/61-pico-i2c.rules```:
```
ACTION=="add", SUBSYSTEM=="i2c", ATTR{name}=="pico-i2c-*", ATTR{bus_frequency}="400000"
```

**GPIO**, with the module, doesn't lose fast edges, and has pull resistors, open drain and debouncing. For example, for a button between GP20 and GND, with libgpiod 2:
```
$ gpiomon --bias pull-up --debounce-period 5ms GP20
```

**The ADC**, with the module, has these files in its directory of ```/sys/bus/iio/devices```:

| | |
|---|---|
| ```in_voltage0_raw``` to ```in_voltage2_raw``` | GP26 to GP28. Multiplied by ```in_voltage0_scale```, millivolts |
| ```in_voltage3_raw``` | VSYS, which is about 0.3 V less than USB. It has its own scale |
| ```in_temp_raw``` | The chip. Add ```in_temp_offset``` and multiply by ```in_temp_scale```: thousandths of a degree Celsius. It can be wrong by several degrees |

The reference is the 3.3 V supply of the Pico, which isn't exact.

Every bus can be used at the same time, but don't use GP16, GP18 or GP19 as GPIO, because SPI stops working. The nodes belong to root unless another rule gives them to a group.

Interpres doesn't recognize the board yet. [INTEGRATION.md](INTEGRATION.md) says what it needs, and has every node, limit and error for any program that uses the board.

**To remove it:**
```
$ sudo rm /etc/udev/rules.d/60-pico-usb-io-board.rules
$ sudo dkms remove pico-io/0.14 --all
$ sudo rm -r /usr/src/pico-io-0.14
```


# Test

[tests/host](tests/host/README.md) tests the firmware without a Pico. The Python tests in ```tests``` need one.


# Release

1. The version must be the same in ```version.h```, in ```linux/pico-io/dkms.conf``` and in ```CHANGELOG.md```. ```./package.sh v0.14``` checks it.
2. Push a tag. GitHub compiles, tests and publishes it. ```v0.14-rc.1``` makes a preliminary release:
```
$ git tag v0.14-rc.1
$ git push origin v0.14-rc.1
```

A final one, such as ```v0.14```, is refused while the changelog says that the version is not released.


# License

Unless otherwise stated, all code and data is licensed under a [CC0 license](https://creativecommons.org/publicdomain/zero/1.0/). The kernel module in ```linux/pico-io``` is GPL-2.0-only OR MIT.

The [Openmoko Product ID](https://github.com/openmoko/openmoko-usb-oui) [1d50:6170](https://github.com/openmoko/openmoko-usb-oui/pull/35) can only be used under a [FOSS license](https://github.com/openmoko/openmoko-usb-oui#conditions).

["Raspberry Pi Pico Pinout Diagram"](https://www.raspberrypi.com/documentation/microcontrollers/images/Pico-R3-SDK11-Pinout.svg) by [Raspberry Pi (Trading) Ltd](https://www.raspberrypi.com/), used under [CC BY-SA](https://creativecommons.org/licenses/by-sa/4.0/) / Pinout simplified from original
