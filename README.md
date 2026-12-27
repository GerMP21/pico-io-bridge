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

[Functions](#functions) explains each one, for people and for programs.


# Functions

Everything that the board can do, how a program finds it, and how it is used. The examples were run with the emulated board. [INTEGRATION.md](INTEGRATION.md) has the details that a program needs: every error, and what was seen or only read.

All the functions work at the same time, and none of them needs another firmware. Only the direction of [RS-485](#rs-485) does. **"Module"** is the kernel module ```pico-io```, and [Use from Linux](#use-from-linux) says how to install it.

| Function | Interface of Linux | Without the module | With the module |
|---|---|---|---|
| [I2C](#i2c) | ```/dev/i2c-*``` | 100 kHz, no repeated start | 50 kHz to 1 MHz, repeated start, and an error for each problem |
| [SPI](#spi) | ```/dev/spidev*``` | **Doesn't work** | Works |
| [Serial ports](#serial-ports) | ```/dev/ttyACM*``` | Everything | The same |
| [GPIO](#gpio) | ```/dev/gpiochip*``` | Inputs and outputs. It loses fast edges | Every edge, pull resistors, debouncing |
| [ADC](#adc) | Files of IIO | 10 bits, 3 channels | 12 bits, and also the supply and the temperature |
| [Logic analyzer](#logic-analyzer) | ```/dev/ttyACM*```, with ```sigrok-cli``` | Everything | The same |

## Finding the board

The USB identifier is ```1d50:6170```. The numbers of ```i2c-0```, ```ttyACM0``` and the others change, so a program must start from the USB device and look below it:

| Function | Below ```/sys/bus/usb/devices/<board>/``` | Name in ```/dev/serial/by-id``` |
|---|---|---|
| I2C | ```*:1.0/dln2-i2c*/i2c-*``` | |
| SPI | ```*:1.0/dln2-spi*/spi_master/spi*/spi*/spidev/spidev*``` | |
| GPIO | ```*:1.0/dln2-gpio*/gpiochip*``` | |
| ADC | ```*:1.0/dln2-adc*/iio:device*``` | |
| Serial port 1 | ```*:1.1/tty/ttyACM*``` | Ends in ```-if01``` |
| Serial port 2 | ```*:1.3/tty/ttyACM*``` | Ends in ```-if03``` |
| Serial port 3 | ```*:1.5/tty/ttyACM*``` | Ends in ```-if05``` |
| Serial port 4 | ```*:1.7/tty/ttyACM*``` | Ends in ```-if07``` |
| Logic analyzer | ```*:1.9/tty/ttyACM*``` | Ends in ```-if09``` |

- **Version:** ```bcdDevice``` is ```0014``` for 0.14. Older ones don't have all of this.
- **Firmware:** ```product``` is ```Pico USB I/O Board```, or ```Pico USB I/O Board RS-485```.
- **Module:** each function says which driver it has. With the module the names start with ```pico-```, and without it with ```dln2```: the ```name``` of the I2C adapter and of the ADC, and the label of the GPIO chip.

## Pins

| Pins | Used by | Free for GPIO |
|---|---|---|
| GP0, GP1 | Serial port 1: TX, RX | Until the port is opened for the first time |
| GP2, GP3 | | Always. In the RS-485 firmware, GP2 never |
| GP4, GP5 | I2C: SDA, SCL | Never |
| GP6, GP7 | | Always |
| GP8, GP9 | Serial port 2: TX, RX | Until the port is opened for the first time |
| GP10, GP11 | | Always. In the RS-485 firmware, GP10 never |
| GP12, GP13 | Serial port 3: TX, RX | Until the port is opened for the first time |
| GP14, GP15 | Serial port 4: TX, RX | Until the port is opened for the first time |
| GP16 to GP19 | SPI: MISO, CS, SCK, MOSI | GP17 never. **Don't use the others**, or SPI stops working |
| GP20, GP21, GP22 | | Always |
| GP23, GP24 | The Pico itself | Never |
| GP25 | The LED of the Pico | Only as an output |
| GP26, GP27, GP28 | ADC: channels 0, 1, 2 | Yes, but not while it is read as an ADC |

- The logic analyzer watches GP0 to GP15 without taking them.
- The pins of a serial port stay taken until the board is disconnected, also after closing the port.
- **All the pins are 3.3 V. 5 V destroys them.**

## I2C

Talks to sensors, memories, displays and other chips with two wires. It is the master of one bus.

| | |
|---|---|
| Pins | SDA GP4, SCL GP5. **It needs external pull-up resistors**, such as 4.7 kΩ |
| Clock | 100 kHz. With the module, 50 kHz to 1 MHz, in the file ```bus_frequency``` |
| Longest transfer | 256 bytes written, and 256 read |
| Addresses | 7 bits |

```
$ i2cdetect -l                                    # which one is the board
$ i2cdetect -y -r 0                               # who answers in the bus 0
$ i2ctransfer -y 0 w2@0x50 0x10 0xaa              # writes 0xaa in the register 0x10
$ i2ctransfer -y 0 w1@0x50 0x10 r4                # reads 4 bytes from the register 0x10
```

- **With the module, look for devices with a read of one byte** (```-r```). It refuses writes without data (*quick write*), because the RP2040 can't send them.
- Without the module, a write followed by a read releases the bus in between. With it there is a repeated start, as some chips require.
- With the module, nobody at the address is ```ENXIO```, a refused byte ```EIO```, and a bus that something holds ```ETIMEDOUT```. Without it, all of them are ```EREMOTEIO```.

## SPI

Talks to flash memories, displays, converters and other fast chips. It is the master, with one chip select. **It only exists with the module.**

| | |
|---|---|
| Pins | MISO GP16, CS GP17, SCK GP18, MOSI GP19 |
| Modes | 0, 1, 2 and 3. CS is active low, and the highest bit goes first |
| Clock | 1537 Hz to 50 MHz. It is 1 MHz if the program doesn't say it |
| Bits per word | 4 to 8 |
| Longest transfer | 4096 bytes |

With ```spidev``` for Python, where the node is ```/dev/spidev0.0```:
```python
import spidev
spi = spidev.SpiDev(0, 0)
spi.max_speed_hz = 1000000
spi.mode = 0
print(spi.xfer2([0x9f, 0, 0, 0]))    # the identifier of a flash memory
```

## Serial ports

Four UARTs, which are independent and work at the same time.

| | |
|---|---|
| Pins | TX and RX: GP0 and GP1, GP8 and GP9, GP12 and GP13, GP14 and GP15 |
| Speed | From 96 baud. Tested up to 1 Mbaud, in the simulator |
| Format | 5 to 8 data bits, parity none, even or odd, 1 or 2 stop bits |
| Errors | Framing, parity, overrun and break. Linux counts them, and ```TIOCGICOUNT``` reads them |
| Break | Sent and received |
| Doesn't have | RTS, CTS, DTR and the other lines, nor flow control |

```python
import serial
port = serial.Serial('/dev/ttyACM2', 115200, timeout=1)
port.write(b'hello')
print(port.read(5))
```

- The TX of the board goes to the RX of the other device, and the RX to its TX. GND also has to be joined.
- With the [RS-485](#rs-485) firmware, the first two ports control the direction of a transceiver.

## GPIO

Reads and writes pins one by one. The number of the line is the one of the GP.

| | Without the module | With the module |
|---|---|---|
| Inputs and outputs | Yes | Yes, and the lines have names: ```GP0``` to ```GP28``` |
| Edges | **It loses the fast ones**, and the direction can be wrong | All of them, in order and with their direction |
| Pull resistors | Always a pull-down in the inputs | Pull-up, pull-down or none. The pull-down is the default |
| Debouncing | No | Yes, done by the board, with the time that the program asks |
| Open drain and open source | Yes | Yes, and reading the line gives its real level |
| Several lines at the same instant | No | Yes |

With libgpiod 2 and the module:
```
$ gpiodetect                                                  # pico-gpio is the board
$ gpioget --bias pull-up GP20                                 # reads a pin
$ gpioset GP20=1 GP21=0                                       # keeps these levels until Ctrl+C
$ gpioset --drive open-drain GP20=0
$ gpiomon --edges rising GP20                                 # shows each rise
$ gpiomon --bias pull-up --debounce-period 5ms GP20           # a button between GP20 and GND
```

- **The time of an edge is when it reached the computer**, not when it happened. For exact times, use the logic analyzer.
- Pulses with a few microseconds between them, or less, can be missed.
- **```gpioinfo``` doesn't say which lines are taken by a bus.** It is known when asking for the line: ```EBUSY```, or ```EREMOTEIO``` without the module.
- A program that listens to fast edges must ask for a larger ```event_buffer_size```, because Linux only keeps 16 for each line by default.

## ADC

Measures voltages from 0 to 3.3 V.

| Channel | Measures | Without the module | With the module |
|---|---|---|---|
| 0, 1, 2 | GP26, GP27, GP28 | 10 bits | 12 bits, the average of 16 |
| 3 | VSYS, the supply of the Pico | No | Yes |
| Temperature | The chip | No | Yes, but it can be wrong by several degrees |

With the module, millivolts are ```in_voltageN_raw``` × ```in_voltageN_scale```, and thousandths of a degree are (```in_temp_raw``` + ```in_temp_offset```) × ```in_temp_scale```:
```
$ cd $(dirname $(grep -l pico-adc /sys/bus/iio/devices/*/name))
$ cat in_voltage0_raw in_voltage0_scale
1024
0.805664062
```
Here GP26 has 1024 × 0.805664062 = 825 mV.

- Without the module the scale that Linux gives is wrong. Each step is 3300 / 1024 mV.
- Each reading is one request. It can't record a signal continuously.

## What it can't do

The board doesn't have these functions: CAN, 1-Wire, PWM, JTAG, SWD, I2C or SPI as a slave, more than one SPI chip, triggers in the logic analyzer, nor continuous recording of the ADC.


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

This puts the firmware **in the Pico**. The firmware is the program that the Pico runs, and it is one file: ```dln2.uf2```. If the file came from a release, its name is like ```pico-usb-io-board-v0.14.uf2```. The name doesn't matter.

While the Pico is in its installation mode, the computer sees it as a USB drive, like a pen drive. Installing is copying the file to that drive. Nothing has to be soldered, and no program is needed.

**1. Have the file in the computer.** It comes from [Download](#download) or from [Build](#build). For an RS-485 transceiver, use the file with ```rs485``` in its name instead.

**2. Disconnect the Pico** from the USB.

**3. Hold the BOOTSEL button**, the only white button on the Pico, **and connect the USB cable to the computer without releasing it.** Release it a second later.

**4. A new drive called ```RPI-RP2``` appears in the computer**, in the file manager, next to the other drives. It is the Pico. It has two files, ```INDEX.HTM``` and ```INFO_UF2.TXT```, which can be ignored.

**5. Copy the ```.uf2``` file to the ```RPI-RP2``` drive.** To copy means the same as with any file and a pen drive:

   1. In the file manager, open the folder where the ```.uf2``` file is, for example Downloads.
   2. Click the file with the right button, and choose *Copy*.
   3. Open the ```RPI-RP2``` drive, in the list of drives at the side of the window.
   4. Click an empty place inside it with the right button, and choose *Paste*.

   Dragging the file from the folder to the drive does the same. Don't open the file, and don't put it in a folder of the drive.

**6. The drive disappears by itself.** That means that it worked: the Pico saved the firmware and restarted with it. The file manager can say that the drive was removed without ejecting it, and that is normal.

**7. Check it.** This must show a line:
```
$ lsusb -d 1d50:6170
```

The firmware stays in the Pico, also without power, so this is done only once. To install a newer version, repeat it. It replaces the program that the Pico had before.

Now the computer has to be prepared to use it: [Use from Linux](#use-from-linux).

**From a terminal**, steps 4 and 5 are these. Most desktops of Linux put the drive in ```/run/media```, and Ubuntu in ```/media```:
```
$ lsblk -o NAME,LABEL,MOUNTPOINT          # look for RPI-RP2, and where it is
$ cp dln2.uf2 /run/media/$USER/RPI-RP2/
```
If the drive is there but MOUNTPOINT is empty, it has to be mounted first:
```
$ sudo mount /dev/disk/by-label/RPI-RP2 /mnt
$ sudo cp dln2.uf2 /mnt/
$ sudo umount /mnt
```

**If the drive doesn't appear:**

- The cable is the most common reason. Many only charge, and don't have the data wires. Try another one.
- The button must be held *before* connecting the cable, and until it is connected.
- Connect it directly to the computer, without a hub.

```lsusb -v -d 1d50:6170``` has the version in ```bcdDevice```, which is ```0.14```.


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
