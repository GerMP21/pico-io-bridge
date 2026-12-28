# Using the board from another program

What a program needs to know to offer this board as a bridge. **Read [Functions](README.md#functions) first**, which explains what the board does, its pins and how each function is used. This has the details. It was written for [Interpres](https://github.com/GerMP21/Interpres-Glossa), but it is only about Linux.

**It hasn't been checked with a real Pico.** "Seen" means that it was seen with the drivers of Linux 7.0 and the [emulator](tests/host/README.md). "Read" means that it was read in the firmware or in the drivers of Linux 6.8.

## Identity

| | |
|---|---|
| USB identifier | `1d50:6170` |
| Serial number | Unique, from the flash memory of the Pico |
| `bcdDevice` | `0015`. **Refuse the ones older than `0014`**, and see [Versions](#versions) |

## What must be installed

| Bus | Needs |
|---|---|
| UART | Nothing |
| I2C, GPIO, ADC | `linux/60-pico-usb-io-board.rules` in `/etc/udev/rules.d`, or in `/usr/lib/udev/rules.d` for a package |
| SPI | The same, and the module `linux/pico-io` |
| I2C with another clock or a repeated start, ADC with 12 bits, and GPIO with every edge, pull resistors and debouncing | The same as SPI |
| 1-Wire, PWM, the second I2C, more SPI chips, recording the ADC | The same as SPI |

- **The rule** gives the board to the driver `dln2`, which only knows the identifier of another adapter, also in Linux 7.0.
- **The module** is needed because `spi-dln2` creates a controller without any device, so `/dev/spidev*` never appears, and Linux can't add one from user space. It also takes the place of `i2c-dln2`, `dln2-adc` and `gpio-dln2` in this board, and of no other one. It is licensed as GPL-2.0-only OR MIT, and has a `dkms.conf`. To compile it: `make -C linux/pico-io`. It uses clang if the kernel was built with it.
- **Permissions** are not in the rule. The program that uses the nodes must give them to its group.

## Buses

| Bus | Node, below the USB device | Pins |
|---|---|---|
| I2C | `:1.0/dln2-i2c*/i2c-*` | SDA GP4, SCL GP5 |
| Second I2C | The same. Its name is `pico-i2c2-*` | SDA GP6, SCL GP7 |
| SPI | `:1.0/dln2-spi*/…/spidev*.0` | MISO GP16, CS GP17, SCK GP18, MOSI GP19 |
| More SPI chips | `…/spidev*.1`, `.2` and `.3` | CS GP20, GP21, GP22 |
| 1-Wire | `/sys/bus/w1/devices/<name>`, with the name in `:1.0/dln2-gpio*/onewire_master` | GP11 |
| PWM | `:1.0/dln2-gpio*/pwm/pwmchip*` | GP2, GP3, GP10 |
| GPIO | `:1.0/dln2-gpio*/gpiochip*` | The number of the line is the one of the GP |
| ADC | `:1.0/dln2-adc*/iio:device*` | Channels 0 to 2 are GP26 to GP28 |
| UART | `:1.1/tty/ttyACM*` | TX GP0, RX GP1 |
| UART | `:1.3/tty/ttyACM*` | TX GP8, RX GP9 |
| UART | `:1.5/tty/ttyACM*` | TX GP12, RX GP13 |
| UART | `:1.7/tty/ttyACM*` | TX GP14, RX GP15 |

The serial ports are interfaces 1, 3, 5 and 7, so a program that numbers them by interface will not call them 0 to 3.

**All the pins are 3.3 V. 5 V destroys them.**

### What is off until it is asked for

These are written by root, and go back to off each time that the board is connected. All of it was seen.

| | File, below the USB device | Values |
|---|---|---|
| 1-Wire | `:1.0/dln2-gpio*/onewire` | `0`, `1` |
| Second I2C | `:1.0/dln2-i2c*/second_bus` | `0`, `1` |
| More SPI chips | `:1.0/dln2-spi*/extra_chip_selects` | A list, such as `1-2` or `1,3`. An empty one turns them off |
| PWM | `export` of its `pwmchip` | The channel |

- A pin in use as GPIO gives `EBUSY`. Once turned on, the pin gives `EBUSY` as GPIO.
- If the file doesn't exist, the firmware or the module is older than 0.15.
- The [README](README.md#use-from-linux) has the udev rules that turn them on at each connection.

## Limits

| | Value | |
|---|---|---|
| I2C clock | 100 kHz, fixed. With the module, 50 kHz to 1 MHz | Read; with the module, seen |
| I2C longest write, and longest read | 256 bytes each. More gives `EOPNOTSUPP` | Seen |
| I2C no answer | `EREMOTEIO`. With the module, `ENXIO` | Seen |
| SPI modes | 0, 1, 2 and 3, with CS active low | Seen in the simulator |
| SPI clock | 20 kHz to 50 MHz. Below that gives `EINVAL` | Read; the low end, seen with 1024 bytes |
| SPI bits per word | 4 to 8 | Read; 9 and 16 are refused, seen |
| SPI longest transfer | 4096 bytes, by `bufsiz` of `spidev`. The driver divides it in pieces of 256 without releasing CS | Seen; CS, read |
| ADC | 10 bits, or 12 with the module. The reference is the 3.3 V supply of the Pico | Seen |

### I2C

The name of the adapter says which driver it has: `dln2-i2c-*`, or `pico-i2c-*` with the module.

Without the module:

- **A write followed by a read releases the bus in between.** The driver sends two separate transfers, and the firmware can't know that they belong together. Most sensors accept it. A chip that requires a repeated start doesn't work, and another master could take the bus in the middle.
- **Silence and a stuck bus give the same error.** The driver turns every error of the board into `EREMOTEIO`.

With it:

- **All the messages of an `I2C_RDWR` go together**, with a repeated start in between. They must be for one address. They can read 256 bytes in total, and what they write plus 2 bytes for each message can't be more than 263. Anything else gives `EOPNOTSUPP`.
- **The errors are different:** `ENXIO` if nobody answers at the address, `EIO` if the device refuses a byte, `ETIMEDOUT` if something holds the bus, and `EAGAIN` if another master won it. **Nothing is repeated**, neither by the board nor by Linux, unless a program asks for it with `I2C_RETRIES`, which changes the bus for all of them.
- **Writes without data are refused** (`I2C_FUNC_SMBUS_QUICK` isn't announced), so look for devices with a read of one byte.
- **The clock** is in the file `bus_frequency` of the adapter, in Hz. It can be read by anybody, and written by root. The board rounds it, and reading it gives the real one.

Always:

- **It needs external pull-up resistors.** The firmware doesn't turn on the ones of the Pico.

**The second bus** has the same limits and errors. Turning it off waits until no program has its node open.

### SPI

- **The clock is the nearest one that isn't faster than what was asked**: 100 MHz divided by an even number. Linux doesn't tell the program which one it is.
- **Slower clocks than 20 kHz are refused**, because Linux only waits 200 ms for each block of 256 bytes. When that time passes the program gets `ETIMEDOUT`, but the board still sends the block, so it must be treated as an unknown result. The answer that arrives late could then be taken as the one of the next transfer.
- CS waits half a clock before the data and after it, and at least 1 µs.
- **Each extra CS needs an external pull-up resistor**, of about 10 kΩ. Until it is turned on, its pin has a pull-down, so without the resistor that chip is selected and answers over the others. Turn on every chip that is connected before using any.
- Turned off, the pin becomes an input with a pull-up.

### 1-Wire

- **Turning it on sends nothing, and Linux doesn't look for devices by itself**, unlike in its other buses. A program decides when: `w1_master_search` with 1 looks once, and `w1_master_add` adds a device by its number without sending a search.
- **Reading `temperature` writes to the bus**: a command to measure and another one to read. If the program tells reads from writes, this isn't only a read.
- A device needs its supply pin connected. There is no strong pull-up for parasite power, nor overdrive.
- 85000 means that the thermometer never measured.

### PWM

- **It drives the circuit, and can move something.** Treat `enable` as a write that needs permission, and the pins as outputs of 3.3 V.
- **It goes on after the program that started it ends**, until `enable` is 0, `unexport`, or a USB reset. A program that is responsible for it must turn it off itself.
- See also [when the computer sleeps or shuts down](#when-the-computer-sleeps-or-shuts-down).
- The period goes from 20 ns to 167,114,250 ns. Outside it gives `EINVAL`. The period and the pulse are rounded down to what the board can do: 20 ms are 19.99996 ms.
- Channels 0 and 1 share the period. A different one while the other is on gives `EBUSY`.
- In the RS-485 firmware, channels 0 and 2 give `EBUSY`.

### When the computer sleeps or shuts down

The board doesn't turn off its outputs by itself. If it did it while the computer sleeps, Linux would wake up believing that they are still on. If the USB port keeps its power:

| | GPIO output | PWM |
|---|---|---|
| The computer sleeps | **Stays as it was** | Linux turns off the exported channels, and turns them on again when it wakes up |
| The computer shuts down | **Stays as it was**, if the program didn't release the line | **Goes on** |
| The USB is reset, such as when the computer starts again | Goes off | Goes off |
| The board loses its power | Goes off | Goes off |

- **Turn off the outputs before the computer sleeps or shuts down**, if they can do any harm.
- **PWM can start to move something when the computer wakes up**, without any program asking for it.
- After a USB reset, also if it happens when the computer wakes up, a program has to ask for its lines and channels again.
- This comes from the code of the firmware and of Linux 6.8 and 7.0. It hasn't been tried with a real computer that sleeps.

### GPIO

- **An output goes off when the USB is reset**, such as when the computer restarts, even if the board keeps its power. A program has to ask for its lines again.
- There are 29 lines. GP23 and GP24 are used by the Pico, and GP25 is its LED, which can only be an output.
- GP4, GP5 and GP17 belong to I2C and SPI while the driver is loaded.
- **GP16, GP18 and GP19 are free while SPI is idle**, because the driver turns it off after a moment. A program that takes them as GPIO makes SPI fail. Don't offer them as GPIO if SPI is offered.
- GP2, GP3, GP6, GP7, GP10, GP11 and GP20 to GP22 are free until [what they can do](#what-is-off-until-it-is-asked-for) is turned on.
- GP0, GP1, GP8, GP9 and GP12 to GP15 are free until their serial port is opened for the first time. Then they stay taken until the board is disconnected. If GPIO took them before, the serial port opens but moves nothing, because USB has no way to say it.
- Inputs have a pull-down resistor unless the program asks for something else.

The `label` of the chip says which driver it has: `dln2`, or `pico-gpio` with the module.

With `pico-gpio`:

- **Every edge arrives, in order and with its own direction.** Of 100 pulses sent at once, the 200 edges were seen. In the simulator, 1000 edges with 10 µs between them were too. Pulses that are closer than the Pico can attend, a few microseconds, can still be missed. One that is alone can be as short as 0.1 µs.
- **Ask for room for the events**, with `event_buffer_size`. Linux only keeps 16 for each line by default, and forgets the oldest ones. `line_seqno` has a gap when that happens. The most is 1024.
- If the board had no room, the kernel log says `some edges were lost`. It keeps 1024, and the driver as many more.
- **The time of each event is when it reached the computer, not when it happened.** Linux writes it, and a driver can't change it. For exact times, use the logic analyzer.
- **Pull resistors** work: `BIAS_PULL_UP`, `BIAS_PULL_DOWN` and `BIAS_DISABLED`. They are of about 50 kΩ, too weak for I2C.
- **Open drain and open source** work, and reading the line gives its real level, so it can be seen if another device holds it.
- **The board debounces** with the period that the program asks. An edge is announced when the line has been quiet for that time.
- Several lines of one request change at the same instant.
- A line in use by another bus gives `EBUSY`. The lines have names, `GP0` to `GP28`.

With `dln2`:

- A line in use by another bus gives `EREMOTEIO`. Pull resistors are ignored without an error, and debouncing gives `EREMOTEIO`.
- **Linux loses edges, and doesn't say it:**
  - Asking for **one edge**, rising or falling: the direction is always right, but events that arrive before Linux finishes with the previous one are joined. Of 100 pulses sent at once, between 66 and 99 were seen.
  - Asking for **both edges**: Linux ignores which one the board announced, and reads the line again to decide it. **The direction can be wrong when the line changes fast**, and more are joined: of those 200 edges, 7 or 8 were seen, and many had the wrong direction.
  - So use it for buttons and slow signals. Don't present it as a count of pulses.

### ADC

The file `name` says which driver it has: `dln2-adc`, or `pico-adc` with the module.

- **`pico-adc`** has 4096 steps, and each voltage has its own scale, in the millivolts that IIO uses: `in_voltage0_scale` is 0.805664062. `in_voltage3` is the supply of the board, and `in_temp` the temperature of the chip. A pin in use as GPIO gives `EBUSY`. Each reading is the average of 16. Its node in `/dev` only gives recordings.
- **Recordings**, only with `pico-adc`, use the buffer of IIO. Seen without losing any sample at 50,000 per second.
  - `sampling_frequency` is how many times per second all the chosen channels are read, from 1 to 50,000. Multiplied by the channels it must be from 733 to 50,000, or `buffer/enable` gives `EINVAL`. It gives `EBUSY` if a pin is in use as GPIO.
  - Each value is `le:u12/16>>0`, in the order of the channels, with the temperature after them. If `in_timestamp_en` is on, the time follows in the next multiple of 8 bytes.
  - **The times are made from the clock of the board**, so they are even, and a gap in them is exactly what was lost. The first one is when the computer asked for it, some milliseconds early at most.
  - The board keeps 2048 samples while it does something else: 41 ms at the highest speed. An I2C transfer of 100 ms made it lose some, and the kernel log said it.
  - While it records, any other reading of the ADC gives `EBUSY`.
- **`dln2-adc`** has 1024 steps. Its scale is in a file called `scale`, not `in_voltage_scale`, and it is wrong: it says 0.003222656, which are volts. Ignore it and use 3300 / 1024 mV for each step.
- **Interpres needs a change for either:** `adc.rs` takes for granted 1024 steps, and that a scale of 1 mV or less is unknown.

### UART

- The port keeps working when DTR is lowered after opening it. The board has no DTR or RTS pins, nor flow control.
- **Reception errors are counted**, and Linux gives them with `TIOCGICOUNT`: framing, parity, overruns and breaks. Each wrong byte counts once.
  - **An overrun means that at least one byte was lost**, not how many.
  - The counter can advance some milliseconds after the byte, because at most one error of each kind arrives per millisecond.
  - Opening a port can count one more message of errors from before, if it was closed while they were arriving. Read the counters after opening it, and wait 10 ms first.
- A break can be sent and received.
- **RS-485:** the firmware `dln2-rs485.uf2` controls the direction by itself, with GP2 and GP10, which are not GPIO in it. It only does it in the first two ports. Its product name in USB ends in `RS-485`. With the normal one, use an adapter that changes direction by itself.
- The four ports do the same. The last two are made with the PIO of the RP2040.
- The slowest speed is 96 baud, and a slower one is changed to it without an error. 1 Mbaud was seen in the simulator, in both directions of the last two ports at once. Faster ones are untested.
- Only 5 to 8 data bits, with none, even or odd parity, and 1 or 2 stop bits. Other settings are changed without an error.

## Logic analyzer

It is the last serial port, `:1.9/tty/ttyACM*`, and works while everything else does. **It isn't a serial port of the circuit, so don't offer it as one.** The file `interface` of `:1.9` says `Logic analyzer`. It watches GP0 to GP15 without taking them, so it can also show the I2C and the serial ports of the board.

- `sigrok-cli` 0.7.2 uses it with `--driver ols:conn=/dev/ttyACM4`, where that is the port `:1.9`. Seen with captures of up to 200,000 samples at 100 MHz and 100,000 with 16 channels, where every sample was right. The most is 221,760, or 110,880 with 16 channels.
- The names of the channels are `0` to `15`, without a `D`.
- `--show` announces rates up to 200 MHz and compression, because the driver says it for every analyzer. **Don't offer them:** the board doesn't answer, and `sigrok-cli` waits forever. It does the same if the board lost samples, so every capture needs a time limit: the duration of the capture, and 5 seconds more.
- **Triggers** work since 0.15: `--triggers 4=0,5=1`, with `captureratio` as the percentage from before. Only the levels `0` and `1`, all at once. Up to 20 MHz with channels 0 to 7 or 8 to 15, and 10 MHz with both groups; above that nothing arrives. The time limit must include how long the trigger can take, because "it hasn't happened" and "it failed" look the same.
- Offer only rates that divide 100 MHz exactly. The driver rounds the others and only says it with `-l 3`.
- Nothing arrives until the capture ends, so there is no progress to show.
- Only one program can use the port, and its access is the one of `ttyACM*`, not the one of a USB device.

## An entry for Interpres

```rust
Bridge {
    name: "Pico USB I/O Board",
    slug: "pico",
    vendor: 0x1d50,
    products: &[0x6170],
    protocols: &[Protocol::I2c, Protocol::Gpio, Protocol::Adc, Protocol::Uart, Protocol::Spi, Protocol::Logic],
    i2c: Some(I2cLimits { clock_hz: 100_000, max_write: 256, max_read: 256, max_write_before_read: 256 }),
    spi: Some(SpiLimits {
        modes: &[0, 1, 2, 3],
        clock_hz: Some((20_000, 50_000_000)),
        cs_high: false,
        max_transfer: 4096,
        max_segment: 4096,
    }),
    no_answer: Some(Errno::NXIO),
    no_answer_is_ambiguous: false,
},
```

It is for the board with the module, which SPI needs anyway. Without it, `no_answer` is `Errno::REMOTEIO`, and `no_answer_is_ambiguous` is `true`.

This compiles nowhere yet. What that table can't express, and must be decided there:

1. `max_write_before_read` is described as "without releasing the bus", which this board can't do without the module. The clock is the initial one, and with the module `bus_frequency` can change it.
2. The notes of `adc.rs` are about the MCP2221. Without a declared reference it will show no volts.
3. The direction of RS-485 depends on the firmware, which only the product name tells.
4. This is the first bridge that announces edges, which `gpio.rs` says that none can. The label of the chip says if all of them arrive.
5. GP16, GP18 and GP19 must not be offered as GPIO.
6. A `bcdDevice` older than `0014` must be refused, and what is new in `0015` not offered with `0014`.
7. `logic.rs` always uses the driver `fx2lafw` and the USB address. The analyzer needs `ols` and the serial port `:1.9`, which must not appear as a UART.
8. Its `CLAUDE.md` says that the tool uses no custom microcontroller board, and ADR 0005 lists the bridges. Both need a decision first.
9. 1-Wire, PWM and recordings have no protocol there. PWM needs permission and a declared voltage, because it drives the circuit. 1-Wire needs permission too, also to read a temperature.
10. A board can have two I2C buses and four SPI chips, so one of each can't be taken for granted.

`tests/host/emulator` can replace the board in its `tests/vm`.

## Versions

**0.14 is the first one that is fit for this**, and 0.15 adds 1-Wire, PWM, the second I2C, more SPI chips, recordings of the ADC and triggers. Neither has been released. 0.13 was never released, and doesn't report the errors of the serial ports. With 0.12 and older, SPI transfers in both directions, some I2C reads and the serial ports fail. The [changelog](CHANGELOG.md) has the details.
