# Pico IO Bridge

This project turns the Raspberry Pi Pico into a bridge between a computer with Linux and a circuit, through USB.

It implements the USB protocol used by the dln2 Linux drivers and in addition it has four serial ports, a logic analyzer, and [more](#what-it-has).

<img src="./pinout.svg" width="70%">

UART0 to UART3 in the picture are the serial ports 1 to 4. In the [RS-485](#rs-485) firmware, GP2 and GP10 control the transceivers instead of PWM.

This is a fork of [notro/pico-usb-io-board](https://github.com/notro/pico-usb-io-board), and [Why this fork exists](#why-this-fork-exists) says what is different. **The computer still shows it as ```Pico USB I/O Board```**, the name of the original. The [wiki](https://github.com/notro/pico-usb-io-board/wiki) of the original project has more information.

> **This version hasn't been tried on a real Pico yet.** It was tested with an emulated one and the drivers of Linux 7.0.


# Why this fork exists

[Interpres](https://github.com/GerMP21/Interpres-Glossa) needs a bridge between the computer and a circuit. A Raspberry Pi Pico is enough for that, and [the original project](https://github.com/notro/pico-usb-io-board), by Noralf Trønnes, already had the best idea: to speak the protocol of an adapter that Linux knows, so that programs find normal I2C, SPI, GPIO, ADC and serial devices. This fork keeps that idea, and most of its design.

It exists for three reasons:

1. **Some things failed with the drivers of Linux.** SPI transfers in both directions, I2C and SPI reads of some lengths, and serial ports whose program lowers DTR.
2. **The drivers of Linux are for another adapter**, and leave out much of what the Pico can do. They don't create any SPI device, and have a fixed I2C clock and an ADC of 10 bits. This fork has a kernel module of its own, ```pico-io```, for this board.
3. **The Pico can do much more by itself**, without adding any other board.

| | Original, 0.12 | This fork |
|---|---|---|
| I2C | One bus, 100 kHz | Two, up to 1 MHz, with a repeated start |
| SPI | Linux creates no device for it, and transfers in both directions fail | Works, with up to four chips |
| Serial ports | 2 | 4, which count reception errors, and a firmware for RS-485 |
| GPIO | Inputs and outputs. Linux loses fast edges | Every edge, pull resistors and debouncing |
| ADC | 10 bits | 12 bits, the supply, the temperature, and continuous recording |
| 1-Wire, PWM, logic analyzer | No | Yes |
| Tests | With a real Pico | Also without one, with the drivers of Linux and in a simulator |

Most of that needs the module, and [Functions](#functions) says what works without it. The tests of the original run on a real Pico, and **this fork hasn't been tried on one yet**. The [changelog](CHANGELOG.md) has every change.


# Why not just a Raspberry Pi?

The names are similar, but they are different things. A **Raspberry Pi** (3, 4, 5 or Zero) is a computer, which runs Raspberry Pi OS, the old Raspbian. A **Raspberry Pi Pico** is a microcontroller. It can't run Raspberry Pi OS, and does nothing without a firmware.

This firmware makes the Pico an accessory of the computer that is already there. The programs run in that computer, and Linux sees the pins of the Pico as its own devices.

| | Raspberry Pi with its OS | Pico with this firmware |
|---|---|---|
| What it is | Another computer | A USB accessory |
| Works without a computer | **Yes** | No |
| Network, screen and camera | **Yes**, it depends on the model | No |
| I2C, SPI, serial ports, 1-Wire and PWM | Yes. Most are off until they are configured | Yes. SPI, 1-Wire and PWM need the [kernel module](#use-from-linux) |
| GPIO | **Faster to answer**, because the pins are of the computer itself | Each change goes through USB |
| Analog inputs | No, it needs another chip | **3, of 12 bits** with the module |
| Logic analyzer | Not included | **16 channels, up to 100 MHz** |
| A wrong connection | Can break a computer | Most likely breaks a cheap board, but the computer isn't completely safe |
| Tested | **By many people, for years** | Not yet with a real Pico |

- **Use a Raspberry Pi** for something that works alone, such as a server or a weather station that is always on.
- **Use this** to connect, measure and diagnose circuits from the computer where the work is done, without having to maintain another one.


# What it has

| Bus | Pins | Limits |
|---|---|---|
| I2C | SDA GP4, SCL GP5 | 100 kHz, or up to 1 MHz with the kernel module. 256 bytes at once. It needs external pull-up resistors |
| Second I2C | SDA GP6, SCL GP7 | The same. **Off until it is asked for** |
| SPI | MISO GP16, SCK GP18, MOSI GP19, CS GP17 | Modes 0 to 3, up to 50 MHz |
| More SPI chips | CS GP20, GP21, GP22 | The same. **Off until they are asked for** |
| 1-Wire | GP11 | Thermometers such as the DS18B20. **Off until it is asked for.** It needs an external pull-up resistor |
| PWM | GP2, GP3, GP10 | 6 Hz to 50 MHz. **Off until it is asked for** |
| UART | TX GP0, RX GP1 | No flow control. It counts reception errors |
| UART | TX GP8, RX GP9 | The same |
| UART | TX GP12, RX GP13 | The same. It is made with the PIO |
| UART | TX GP14, RX GP15 | The same |
| ADC | GP26, GP27, GP28 | 10 bits, or 12 with the kernel module, which also records up to 50,000 samples per second. 0 to 3.3 V |
| GPIO | Any other from GP0 to GP22, and the LED in GP25 as an output | With the kernel module: every edge, pull resistors and debouncing |
| [Logic analyzer](#logic-analyzer) | GP0 to GP15, whatever they are doing | 16 channels, up to 100 MHz. With triggers, up to 20 MHz |

The second I2C, more than one SPI chip, 1-Wire and PWM need the kernel module. Until a program asks for them, their pins are GPIO.

**All the pins are 3.3 V. 5 V destroys them.**

[Functions](#functions) explains each one, for people and for programs.


# Functions

Everything that the board can do, how a program finds it, and how it is used. The examples were run with the emulated board. [INTEGRATION.md](INTEGRATION.md) has the details that a program needs: every error, and what was seen or only read.

All the functions work at the same time, and none of them needs another firmware. Only the direction of [RS-485](#rs-485) does. **"Module"** is the kernel module ```pico-io```, and [Use from Linux](#use-from-linux) says how to install it.

| Function | Interface of Linux | Without the module | With the module |
|---|---|---|---|
| [I2C](#i2c) | ```/dev/i2c-*``` | 100 kHz, no repeated start | 50 kHz to 1 MHz, repeated start, an error for each problem, and a second bus |
| [SPI](#spi) | ```/dev/spidev*``` | **Doesn't work** | Works, with up to four chips |
| [1-Wire](#1-wire) | Files of ```w1``` | **Doesn't work** | Works |
| [PWM](#pwm) | Files of ```pwm``` | **Doesn't work** | Works |
| [Serial ports](#serial-ports) | ```/dev/ttyACM*``` | Everything | The same |
| [GPIO](#gpio) | ```/dev/gpiochip*``` | Inputs and outputs. It loses fast edges | Every edge, pull resistors, debouncing |
| [ADC](#adc) | Files of IIO | 10 bits, 3 channels | 12 bits, the supply, the temperature, and continuous recording |
| [Logic analyzer](#logic-analyzer) | ```/dev/ttyACM*```, with ```sigrok-cli``` | Everything | The same |

## Finding the board

The USB identifier is ```1d50:6170```. The numbers of ```i2c-0```, ```ttyACM0``` and the others change, so a program must start from the USB device and look below it:

| Function | Below ```/sys/bus/usb/devices/<board>/``` | Name in ```/dev/serial/by-id``` |
|---|---|---|
| I2C | ```*:1.0/dln2-i2c*/i2c-*``` | |
| SPI | ```*:1.0/dln2-spi*/spi_master/spi*/spi*/spidev/spidev*``` | |
| GPIO | ```*:1.0/dln2-gpio*/gpiochip*``` | If there are two, the one that ```gpiodetect``` calls ```pico-gpio``` |
| ADC | ```*:1.0/dln2-adc*/iio:device*``` | |
| 1-Wire | The name of the bus is in the file ```*:1.0/dln2-gpio*/onewire_master``` | |
| PWM | ```*:1.0/dln2-gpio*/pwm/pwmchip*``` | |
| Serial port 1 | ```*:1.1/tty/ttyACM*``` | Ends in ```-if01``` |
| Serial port 2 | ```*:1.3/tty/ttyACM*``` | Ends in ```-if03``` |
| Serial port 3 | ```*:1.5/tty/ttyACM*``` | Ends in ```-if05``` |
| Serial port 4 | ```*:1.7/tty/ttyACM*``` | Ends in ```-if07``` |
| Logic analyzer | ```*:1.9/tty/ttyACM*``` | Ends in ```-if09``` |

- **Version:** ```bcdDevice``` is ```0015``` for 0.15. Older ones don't have all of this.
- **Firmware:** ```product``` is ```Pico USB I/O Board```, or ```Pico USB I/O Board RS-485```.
- **Module:** each function says which driver it has. With the module the names start with ```pico-```, and without it with ```dln2```: the ```name``` of the I2C adapter and of the ADC, and the label of the GPIO chip.

## Pins

| Pins | Used by | Free for GPIO |
|---|---|---|
| GP0, GP1 | Serial port 1: TX, RX | Until the port is opened for the first time |
| GP2, GP3 | PWM: channels 0, 1 | Until their channel is asked for. In the RS-485 firmware, GP2 never |
| GP4, GP5 | I2C: SDA, SCL | Never |
| GP6, GP7 | Second I2C: SDA, SCL | Until it is turned on |
| GP8, GP9 | Serial port 2: TX, RX | Until the port is opened for the first time |
| GP10 | PWM: channel 2 | Until its channel is asked for. In the RS-485 firmware, never |
| GP11 | 1-Wire | Until it is turned on |
| GP12, GP13 | Serial port 3: TX, RX | Until the port is opened for the first time |
| GP14, GP15 | Serial port 4: TX, RX | Until the port is opened for the first time |
| GP16 to GP19 | SPI: MISO, CS, SCK, MOSI | GP17 never. **Don't use the others**, or SPI stops working |
| GP20, GP21, GP22 | SPI: CS 1, 2, 3 | Until each one is turned on |
| GP23, GP24 | The Pico itself | Never |
| GP25 | The LED of the Pico | Only as an output |
| GP26, GP27, GP28 | ADC: channels 0, 1, 2 | Yes, but not while it is read as an ADC |

- The logic analyzer watches GP0 to GP15 without taking them.
- **What is "turned on" or "asked for" gives ```EBUSY``` if a program has its pin as GPIO**, and the other way around. It all goes back to GPIO when it is turned off or the board is disconnected.
- The pins of a serial port stay taken until the board is disconnected, also after closing the port.
- **All the pins are 3.3 V. 5 V destroys them.**

## When the computer sleeps or shuts down

**Don't connect anything that could be dangerous if it stays on.** If the USB port keeps its power, the board does too:

- **A GPIO output stays as it was** while the computer sleeps, and can stay so after it shuts down.
- **PWM goes on after a shutdown.** When the computer sleeps, Linux turns it off, and **turns it on again when it wakes up**. A program that uses ```/dev/pwmchip*``` leaves it on.
- Everything goes off when the USB is reset, such as when the computer starts again, or when the board is unplugged.

The board doesn't turn them off by itself because Linux would wake up believing that they are still on. To be sure, unplug the board. The details are in [INTEGRATION.md](INTEGRATION.md#when-the-computer-sleeps-or-shuts-down).

## I2C

Talks to sensors, memories, displays and other chips with two wires. It is the master of one bus, or of [two](#the-second-bus).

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

### The second bus

It is in GP6 (SDA) and GP7 (SCL), and only exists with the module. It is for chips that have the same address, or that need different speeds. It is 3.3 V, like the first one. It has the same limits, its own clock and its own pull-up resistors. This turns it on, and ```i2cdetect -l``` shows it with the name ```pico-i2c2-*```:
```
$ echo 1 | sudo tee /sys/bus/usb/devices/*:1.0/dln2-i2c*/second_bus
```
0 turns it off. If a program has the bus open, that waits until it closes it.

## SPI

Talks to flash memories, displays, converters and other fast chips. It is the master, of one chip or of [up to four](#more-than-one-chip). **It only exists with the module.**

| | |
|---|---|
| Pins | MISO GP16, CS GP17, SCK GP18, MOSI GP19 |
| Modes | 0, 1, 2 and 3. CS is active low, and the highest bit goes first |
| Clock | 20 kHz to 50 MHz. It is 1 MHz if the program doesn't say it, and never faster than what it says |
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

### More than one chip

All the chips share MISO, SCK and MOSI, and each one has its own CS:

| Chip | CS | Node |
|---|---|---|
| 0 | GP17 | ```/dev/spidev0.0```, always |
| 1 | GP20 | ```/dev/spidev0.1``` |
| 2 | GP21 | ```/dev/spidev0.2``` |
| 3 | GP22 | ```/dev/spidev0.3``` |

This turns on the chips 1 and 2. The list has all the ones that are wanted, such as ```1-3``` or ```1,3```, and an empty one turns them off:
```
$ echo 1-2 | sudo tee /sys/bus/usb/devices/*:1.0/dln2-spi*/extra_chip_selects
```

**Put a resistor of 10 kΩ from each CS to 3.3 V, and turn on all the chips that are connected before using any.** Until then their pins are inputs with a pull-down, so without the resistor those chips are selected, and answer at the same time as the others.

## 1-Wire

Talks to devices with one wire for the data, such as the DS18B20 thermometer. Many can share it, because each one has a number. It is **off until somebody turns it on**, and only exists with the module.

| | |
|---|---|
| Pin | GP11. **It needs a resistor of 4.7 kΩ to 3.3 V** |
| Devices | The ones that Linux knows (```w1_*```). The DS18B20 needs ```w1_therm``` |
| Doesn't have | Devices powered from the data wire (*parasite power*), nor the fast speed (*overdrive*). Connect their supply to 3.3 V |

This turns it on, and says which bus it is:
```
$ echo 1 | sudo tee /sys/bus/usb/devices/*:1.0/dln2-gpio*/onewire
$ cat /sys/bus/usb/devices/*:1.0/dln2-gpio*/onewire_master
w1_bus_master1
```

**Nothing is sent until somebody asks for it.** Linux looks for devices every ten seconds in any other bus, but not in this one. There are two ways to add a device. Looking for them once:
```
$ echo 1 | sudo tee /sys/bus/w1/devices/w1_bus_master1/w1_master_search
```
Or with its number, if it is known, without looking for the others:
```
$ echo 28-060504030201 | sudo tee /sys/bus/w1/devices/w1_bus_master1/w1_master_add
```
Then each device has its files. The temperature is in thousandths of a degree, and this is 21.5 °C:
```
$ ls /sys/bus/w1/devices
$ cat /sys/bus/w1/devices/28-*/temperature
21500
```

- **Reading the temperature sends commands**: one to measure, and another one to read it.
- A thermometer that says 85000 hasn't measured. Its supply is usually missing.
- If something holds the wire low, the kernel log says ```something holds the 1-Wire line low```. The resistor is usually missing.
- ```echo -1``` in ```w1_master_search``` makes Linux look for devices all the time, as in other buses.

## PWM

Makes a signal that repeats, and is high during a part of each period. It dims a LED, and controls a servo or the driver of a motor. It only exists with the module.

> **It moves and turns on real things.** Connect it only when it is known what will happen. The pins give 3.3 V and a few milliamperes, so a motor needs a driver, and a servo its own supply, with GND joined.

| | |
|---|---|
| Channels | 0 is GP2, 1 is GP3, and 2 is GP10 |
| Period | 20 ns to 167 ms, in steps of 10 ns or more. The board uses the nearest one that isn't longer |
| Polarity | Normal or inverted |

**GP2 and GP3 can't have different periods** while both are on. That gives ```EBUSY```. GP10 can have any.

It is in the files of Linux for PWM, with nanoseconds. This moves a servo in GP2 to its centre, with 1.5 ms every 20 ms:
```
$ cd /sys/bus/usb/devices/*:1.0/dln2-gpio*/pwm/pwmchip*
$ echo 0 | sudo tee export
$ echo 20000000 | sudo tee pwm0/period
$ echo 1500000 | sudo tee pwm0/duty_cycle
$ echo 1 | sudo tee pwm0/enable
```

- The pin doesn't change until ```enable```. With ```export``` it only stops being GPIO.
- ```enable``` with 0 leaves it low, or high if it is inverted. ```echo 0 | sudo tee unexport``` leaves it as an input with a pull-down.
- **The signal goes on when the program ends**, until it is turned off or the board is disconnected.
- **Since Linux 6.17 there is also ```/dev/pwmchip*```**, for programs that use its ```ioctl```. There the signal **stops when the program closes it or ends**, also if it fails.
- The RS-485 firmware uses GP2 and GP10, so it only has GP3.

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
- Each reading of these files is one request. For a signal that changes, record it.

### Recording

With the module, the board can measure without stopping, with exact times. It is the buffer of IIO, and its data comes out of ```/dev/iio:device*```.

| | |
|---|---|
| Channels | Any of the five |
| Speed | 733 to 50,000 samples per second, **between all the channels**: with two of them, up to 25,000 each |
| Bits | 12, without averaging |
| Time | Of each sample, in nanoseconds |

This records GP26, 10,000 times per second:
```
$ cd $(dirname $(grep -l pico-adc /sys/bus/iio/devices/*/name))
$ echo 10000 | sudo tee sampling_frequency
$ echo 1 | sudo tee scan_elements/in_voltage0_en scan_elements/in_timestamp_en
$ echo 4096 | sudo tee buffer/length
$ echo 1 | sudo tee buffer/enable
```
Each sample has 16 bytes: the value in the first two, and the time in the last eight. This shows them, as root:
```python
import struct
with open('/dev/iio:device0', 'rb') as file:
    while data := file.read(16):
        value, time = struct.unpack('<H6xq', data)
        print(time, value * 3300 / 4096, 'mV')
```
```echo 0 | sudo tee buffer/enable``` ends it. The channels can only be chosen before it starts.

- **If something was lost, the times have a gap**, of exactly what is missing, and the kernel log says it. The board can keep 40 ms at the highest speed, and a long I2C or SPI transfer can take more.
- A program that reads too slowly also loses samples, and the times show it too. Ask for a longer ```buffer/length```.
- While it records, the other files of the ADC give ```EBUSY```, and its pins can't be GPIO.
- A speed that is too low or too high for the channels gives ```EINVAL``` in ```buffer/enable```.
- It has no filter, so frequencies above half of the speed appear as others that don't exist. The analyzer of digital signals is [another one](#logic-analyzer).

## What it can't do

The board doesn't have these functions: CAN, JTAG, SWD, nor I2C or SPI as a slave.


# Download

The [releases](https://github.com/GerMP21/pico-io-bridge/releases) have the compiled firmware, the udev rule and the kernel module. There are none yet. The last run of [Firmware](https://github.com/GerMP21/pico-io-bridge/actions/workflows/firmware.yml) also has them, for people with a GitHub account.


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
| Longest capture | 221,760 samples with channels 0 to 7 or 8 to 15, and 110,880 with both groups |
| [Triggers](#triggers) | Up to 20 MHz with channels 0 to 7 or 8 to 15, and 10 MHz with both groups |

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
- **If something can't be done, sigrok waits forever**, because the protocol can't say why. That happens with a trigger above its highest rate, a rate above 100 MHz or below 48 Hz, compression, an external clock, or if samples were lost. Stop it with Ctrl+C.
- A pin that nothing uses has no pull resistor during the capture, so a channel with nothing connected shows noise.
- The program chooses the nearest rate that is possible. For example, 30 MHz becomes 33.3 MHz.

### Triggers

Without one, the capture starts at once. With one, the board waits until some channels have some values at the same time, for as long as it takes, and the capture has that moment. This waits until channel 4 is low, which in the I2C of the board is the start of a message:
```
$ sigrok-cli -d ols:conn=/dev/ttyACM4 -C 4,5 --config samplerate=4m:captureratio=10 --samples 10000 --triggers 4=0
```

- ```0``` and ```1``` are the only conditions, and several must be true at once: ```--triggers 4=0,5=1```. **It is a level, not an edge**, so a condition that is already true starts the capture at once.
- ```captureratio``` is the part of the capture that is from before the trigger, in percent. It is 0 if it isn't there.
- Ctrl+C stops waiting.
- If the capture fills nearly all the memory, almost everything is before the trigger, and the rate is one of the highest, some samples can be lost, and then nothing arrives. Ask for fewer samples.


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
$ git clone https://github.com/GerMP21/pico-io-bridge.git
$ cd pico-io-bridge
$ ./build.sh
```

The first time it also downloads the pico-sdk. The firmware is ```build/dln2.uf2```, and ```build/dln2-rs485.uf2``` for [RS-485](#rs-485). The ```BUILD_DIR``` environment variable can be used to put the build files elsewhere.

It was built with GCC 13.2 for ARM, of Ubuntu 24.04. Newer ones haven't been tried.


# Install

This puts the firmware **in the Pico**. The firmware is the program that the Pico runs, and it is one file: ```dln2.uf2```. If the file came from a release, its name is like ```pico-io-bridge-v0.15.uf2```. The name doesn't matter.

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

```lsusb -v -d 1d50:6170``` has the version in ```bcdDevice```, which is ```0.15```.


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
| 1-Wire, PWM, the second I2C, more than one SPI chip, and recording the ADC | The same |

The rule is needed because the ```dln2``` driver of Linux doesn't know this board. The ```pico-io``` module has what the drivers of Linux can't do: they create the SPI controller but no device for it, have a fixed I2C clock and release the bus between a write and a read, read the ADC with 10 bits, and lose GPIO edges. They have nothing for 1-Wire and PWM in this board. It only changes this board.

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
$ sudo cp -r linux/pico-io /usr/src/pico-io-0.15
$ sudo dkms install pico-io/0.15
```

If 0.14 was installed, remove it first: ```sudo dkms remove pico-io/0.14 --all```.

**3. Install the rule:**
```
$ sudo cp linux/60-pico-usb-io-board.rules /etc/udev/rules.d/
$ sudo udevadm control --reload
```

**4. Connect the board again and check it.** There must be one ```spidev```, five ```ttyACM```, one ```gpiochip```, or two since Linux 6.17, and two files called ```name```, of I2C and the ADC, besides the ones that the computer already had:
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

**To turn on 1-Wire, the second I2C or more SPI chips each time that the board is connected**, write a rule in ```/etc/udev/rules.d/62-pico-more.rules``` with the lines that are wanted:
```
ACTION=="bind", SUBSYSTEM=="platform", DRIVER=="pico-gpio", ATTR{onewire}="1"
ACTION=="bind", SUBSYSTEM=="platform", DRIVER=="pico-i2c", ATTR{second_bus}="1"
ACTION=="bind", SUBSYSTEM=="platform", DRIVER=="dln2-spi", ATTR{extra_chip_selects}="1-2"
```

Every bus can be used at the same time, but don't use GP16, GP18 or GP19 as GPIO, because SPI stops working. The nodes belong to root unless another rule gives them to a group.

Interpres doesn't recognize the board yet. [INTEGRATION.md](INTEGRATION.md) has every node, limit and error for any program that uses the board.

**To remove it:**
```
$ sudo rm /etc/udev/rules.d/60-pico-usb-io-board.rules
$ sudo dkms remove pico-io/0.15 --all
$ sudo rm -r /usr/src/pico-io-0.15
```


# Test

[tests/host](tests/host/README.md) tests the firmware without a Pico. The Python tests in ```tests``` need one.


# Release

1. The version must be the same in ```version.h```, in ```linux/pico-io/dkms.conf``` and in ```CHANGELOG.md```. ```./package.sh v0.15``` checks it.
2. Push a tag. GitHub compiles, tests and publishes it. ```v0.15-rc.1``` makes a preliminary release:
```
$ git tag v0.15-rc.1
$ git push origin v0.15-rc.1
```

A final one, such as ```v0.15```, is refused while the changelog says that the version is not released.


# License

Unless otherwise stated, all code and data is licensed under a [CC0 license](https://creativecommons.org/publicdomain/zero/1.0/). The kernel module in ```linux/pico-io``` is GPL-2.0-only OR MIT.

The [Openmoko Product ID](https://github.com/openmoko/openmoko-usb-oui) [1d50:6170](https://github.com/openmoko/openmoko-usb-oui/pull/35) can only be used under a [FOSS license](https://github.com/openmoko/openmoko-usb-oui#conditions).

["Raspberry Pi Pico Pinout Diagram"](https://www.raspberrypi.com/documentation/microcontrollers/images/Pico-R3-SDK11-Pinout.svg) by [Raspberry Pi (Trading) Ltd](https://www.raspberrypi.com/), used under [CC BY-SA](https://creativecommons.org/licenses/by-sa/4.0/) / Pinout simplified from original, and with the functions of this firmware
