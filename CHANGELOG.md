# Changelog

## 0.15

Not released yet, nor tried on a real Pico.

### Added

Everything except the triggers needs the kernel module. What uses pins that were GPIO is off until a program asks for it.

- **1-Wire:** in GP11, for thermometers such as the DS18B20. Linux doesn't look for devices by itself.
- **SPI:** up to three more chips, with their chip selects in GP20, GP21 and GP22.
- **I2C:** a second bus, in GP6 and GP7, with its own clock.
- **PWM:** in GP2, GP3 and GP10, from 6 Hz to 50 MHz. With Linux 6.17 or newer it also has the node `/dev/pwmchip*`, where the signal stops when the program ends.
- **GPIO:** the file `edges_lost` counts how many times some edges were lost.
- **ADC:** it can record without stopping, up to 50,000 samples per second between all the channels, with exact times.
- **Logic analyzer:** triggers, with the samples from before them, up to 20 MHz with 8 channels and 10 MHz with 16.

### Fixed

- **SPI:** the modes 2 and 3 worked as the mode 1, with the wrong idle level of the clock.
- **SPI:** a slow transfer timed out in Linux while the board was still making it, and the next one could receive its data without any error. The slowest clock is now 20 kHz, instead of 1537 Hz, and Linux refuses slower ones.
- **SPI:** the clock could be almost the double of what the program asked, such as 195 kHz for 100 kHz. Now it is never faster.
- **SPI:** the wait between the chip select and the data was longer for fast clocks and shorter for slow ones. Now it is half a clock.
- **SPI:** the clock and the mode are changed with the peripheral off, as newer versions of the pico-sdk do.
- **I2C:** Linux repeated a transfer up to three times if another master won the bus. Now the program gets `EAGAIN`.
- **Kernel module:** if the computer restarted or the USB was reset while the board kept its power, and a watched GPIO line changed, Linux could crash.
- **USB:** the board stopped, until it was unplugged, if it had something to send at the moment of a USB reset.
- **USB:** the board forgets everything when the computer resets the USB. Before, GPIO lines and SPI stayed in use, and outputs stayed on.
- **USB:** a message with a wrong size could write over the memory of the board, or send its memory to an I2C chip. Linux never sends those.
- **SPI and ADC:** a transfer or a reading before turning them on stopped the board. Linux never does that.
- **ADC:** with the driver of Linux, the events could go on after a recording ended.

### Changed

- **Name:** the project is now Pico IO Bridge. The computer still shows the board as `Pico USB I/O Board`, and the udev rule has the same file name.
- **Logic analyzer:** the longest capture is 221,760 samples, instead of 229,376. The ADC and the triggers use that memory.

## 0.14

Never released, nor tried on a real Pico.

### Added

- **UART:** two more serial ports, in GP12 to GP15, made with the PIO.
- **UART:** framing errors, parity errors, overruns and received breaks are reported to Linux, which counts them.
- **Logic analyzer:** 16 channels and up to 100 MHz, for `sigrok-cli` and PulseView. It works at the same time as the rest, in a port of its own.
- **I2C:** clocks from 50 kHz to 1 MHz, a repeated start between a write and a read, and a different error for each problem. It needs the kernel module.
- **ADC:** 12 bits, the right scale, the temperature of the chip and the supply of the board. It needs the kernel module.
- **GPIO:** every edge arrives with its direction, instead of a few of the fast ones. Also pull resistors, debouncing, reading the real level of an output, changing several lines at the same instant, and names for the lines. It needs the kernel module.
- **RS-485:** a second firmware, `dln2-rs485.uf2`, controls the direction of a transceiver in the first two serial ports.

### Fixed

- **GPIO:** a pulse shorter than the reaction of the firmware was lost, and now both of its edges are announced. Up to 1024 edges wait for the computer, instead of 32.
- **UART:** a break can be sent. Current versions of Linux refused, because the ports didn't announce it.

### Changed

- **SPI:** the fastest clock is 50 MHz, instead of 62.5, because the Pico runs at 100 MHz for the logic analyzer.
- **Linux:** the kernel module `linux/pico-spi` is now `linux/pico-io`, which does more. Remove the old one.
- **Linux:** the udev rules tell ModemManager to ignore the serial ports, so that it doesn't send bytes to the circuit.
- **UART:** RX has a pull-up resistor, so a port with nothing connected doesn't receive an endless break.
- **UART:** a received break is no longer also a zero sent by the board, because Linux adds it.

## 0.13

Never released, nor tried on a real Pico. The first version of this fork; 0.12 is the last one of [the original project](https://github.com/notro/pico-usb-io-board).

### Fixed

- **SPI:** every transfer in both directions failed with `EPROTO`, because the response didn't have its size. Those are the ones that most programs make through `spidev`.
- **I2C and SPI:** reads of 52, 116, 180 and 244 bytes timed out, and spoiled the next one. The response filled its last USB packet, and nothing told Linux that it had ended.
- **I2C and SPI:** I2C writes from 250 bytes, and SPI ones from 255, were refused. The buffer was smaller than the longest message of the Linux drivers.
- **UART:** a port stopped moving data when the program lowered DTR after opening it, which is common because that line resets many boards.
- **UART:** when the computer doesn't read fast enough, data waits in the board while it fits, instead of overwriting what was already received.
- **ADC:** a request for a channel that doesn't exist was answered twice. A period of zero for the events is now refused.
- **Build:** it compiles with the current newlib, and `build.sh` no longer fails while building tools of the pico-sdk that the firmware doesn't use.

### Changed

- **UART:** once a port has been opened it keeps its pins, and keeps working whatever DTR does. What arrived while it was closed is discarded when it is opened again.
- **SPI:** only 4 to 8 bits per word are offered. Up to 16 were announced, but they could not work, because the firmware moves one byte for each word.
- The version in the USB descriptor is `0013`.
- `build.sh` only downloads the part of the pico-sdk that is needed.

### Added

- A workflow that builds and tests the firmware, and publishes a release for each version tag.
- `linux/60-pico-usb-io-board.rules`: gives the board to the `dln2` driver, and its SPI device to `spidev`.
- `linux/pico-spi`: a kernel module that adds the SPI device that `spi-dln2` doesn't create.
- `INTEGRATION.md`: what a program needs to know to use the board.
- `tests/host`: tests without a Pico, and an emulator that connects the firmware to the drivers of Linux.
