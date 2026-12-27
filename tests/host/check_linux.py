#!/usr/bin/env python3
# SPDX-License-Identifier: CC0-1.0
"""Uses every bus of the emulator through the drivers of Linux. Run it as root, in a virtual machine.

It needs the modules vhci-hcd, dln2 and its functions, cdc-acm, spidev and linux/pico-io, and udev with
linux/60-pico-usb-io-board.rules. See README.md.
"""
import ctypes
import errno
import fcntl
import glob
import os
import struct
import subprocess
import sys
import termios
import time
import traceback
import tty

HERE = os.path.dirname(os.path.abspath(__file__))
PATTERNS = {
    'i2c': '/sys/bus/usb/devices/*:1.0/dln2-i2c*/i2c-*/i2c-dev/i2c-*',
    'spi': '/sys/bus/usb/devices/*:1.0/dln2-spi*/spi_master/spi*/spi*/spidev/spidev*',
    'gpio': '/sys/bus/usb/devices/*:1.0/dln2-gpio*/gpiochip*',
    'adc': '/sys/bus/usb/devices/*:1.0/dln2-adc*/iio:device*',
    'uart0': '/sys/bus/usb/devices/*:1.1/tty/ttyACM*',
    'uart1': '/sys/bus/usb/devices/*:1.3/tty/ttyACM*',
    'uart2': '/sys/bus/usb/devices/*:1.5/tty/ttyACM*',
    'uart3': '/sys/bus/usb/devices/*:1.7/tty/ttyACM*',
}
UARTS = ('uart0', 'uart1', 'uart2', 'uart3')


# If the module pico-io is installed. Without it there is no SPI, and the rest has the drivers of dln2.
MODULE = (subprocess.run(['modinfo', 'pico-io'], capture_output=True).returncode == 0 and
          not os.path.exists('/etc/modprobe.d/no-pico-io.conf'))
if not MODULE:
    del PATTERNS['spi']


def nodes(limit=20):
    """Waits for every bus, and returns the name of each one."""
    end = time.monotonic() + limit
    while True:
        found = {}
        for bus, pattern in PATTERNS.items():
            names = [os.path.basename(path) for path in glob.glob(pattern)]
            # Only the driver of dln2 has a node of the ADC, for its buffer
            names = [name for name in names if bus == 'adc' or os.path.exists('/dev/' + name)]
            if names:
                found[bus] = names[0]
        if len(found) == len(PATTERNS) or time.monotonic() > end:
            return found
        time.sleep(0.2)


class I2cMsg(ctypes.Structure):
    _fields_ = [('addr', ctypes.c_uint16), ('flags', ctypes.c_uint16), ('len', ctypes.c_uint16),
                ('buf', ctypes.c_void_p)]


I2C_RDWR, I2C_M_RD = 0x0707, 1


def i2c(fd, address, write=b'', read=0):
    messages, out, into = [], ctypes.create_string_buffer(write, max(len(write), 1)), ctypes.create_string_buffer(max(read, 1))
    if write:
        messages.append(I2cMsg(address, 0, len(write), ctypes.addressof(out)))
    if read:
        messages.append(I2cMsg(address, I2C_M_RD, read, ctypes.addressof(into)))
    array = (I2cMsg * len(messages))(*messages)
    fcntl.ioctl(fd, I2C_RDWR, struct.pack('PI4x', ctypes.addressof(array), len(messages)))
    return into.raw[:read]


class Opened:
    """Linux can't finish removing a board while a node is open, so they are closed after a failure too."""

    def __init__(self):
        self.all = []

    def __call__(self, name, flags=os.O_RDWR):
        self.all.append(os.open('/dev/' + name, flags))
        return self.all[-1]

    def close(self):
        while self.all:
            os.close(self.all.pop())


opened = Opened()


def lengths_that_fail(transfer, lengths):
    failed = {}
    for length in lengths:
        try:
            if not transfer(length):
                failed[length] = 'wrong data'
        except OSError as error:
            failed[length] = errno.errorcode[error.errno]
    return failed


def check_i2c(found):
    fd = opened(found['i2c'])
    # From the module pico-io, if it is installed
    adapter = f"/sys/bus/i2c/devices/{found['i2c']}/"
    ours = os.path.exists(adapter + 'bus_frequency')
    with open(adapter + 'name') as file:
        print('  the driver is', file.read().strip())
    assert ours == MODULE
    answers, errors = [], set()
    for address in range(0x08, 0x78):
        try:
            i2c(fd, address, read=1)
            answers.append(address)
        except OSError as error:
            errors.add(errno.errorcode[error.errno])
    print('  no answer is', errors)
    assert answers == [0x50] and errors == ({'ENXIO', 'EIO', 'ETIMEDOUT'} if ours else {'EREMOTEIO'})

    data = os.urandom(256)
    i2c(fd, 0x50, b'\0' + data[:255])
    i2c(fd, 0x50, b'\xff' + data[255:])

    def read(length):
        return i2c(fd, 0x50, b'\0', length) == data[:length]
    failed = lengths_that_fail(read, range(1, 257))
    assert not failed, f'reads: {failed}'

    def write(length):
        i2c(fd, 0x50, b'\0' + data[:length - 1])
        return True
    failed = lengths_that_fail(write, range(1, 257))
    assert not failed, f'writes: {failed}'
    for name, transfer in (('read', read), ('write', write)):
        print('  257 bytes,', name, lengths_that_fail(transfer, [257]))
        assert lengths_that_fail(transfer, [257]) == {257: errno.errorcode[errno.EOPNOTSUPP]}
    if ours:
        check_pico_i2c(fd, adapter + 'bus_frequency')


def check_pico_i2c(fd, name):
    def frequency(value=None):
        if value is not None:
            with open(name, 'w') as file:
                file.write(value)
        with open(name) as file:
            return file.read().strip()
    assert frequency() == '100000'
    assert frequency('400000') == '400000'
    for wrong in ('49999', '1000001', '-1', 'fast', ''):
        try:
            frequency(wrong)
            assert wrong == '', wrong   # writing nothing does nothing
        except OSError as error:
            assert error.errno in (errno.EINVAL, errno.ERANGE), wrong
    assert frequency() == '400000'

    def messages(*all):
        buffers = [ctypes.create_string_buffer(data, len(data)) if isinstance(data, bytes) else
                   ctypes.create_string_buffer(data) for _, _, data in all]
        array = (I2cMsg * len(all))(*(I2cMsg(address, flags, len(buffer), ctypes.addressof(buffer))
                                      for (address, flags, _), buffer in zip(all, buffers)))
        try:
            fcntl.ioctl(fd, I2C_RDWR, struct.pack('PI4x', ctypes.addressof(array), len(all)))
        except OSError as error:
            return errno.errorcode[error.errno]
        return [buffer.raw for (_, flags, _), buffer in zip(all, buffers) if flags & I2C_M_RD]
    assert messages((0x50, 0, b'\0abcd'), (0x50, 0, b'\1'), (0x50, I2C_M_RD, 2), (0x50, I2C_M_RD, 1)) == [b'bc', b'd']
    data = os.urandom(255)     # the read starts at the last byte, which wasn't written
    assert messages((0x50, 0, b'\0' + data), (0x50, I2C_M_RD, 256))[0][1:] == data
    assert messages((0x51, 0, b'\0')) == 'EIO'
    assert messages((0x52, 0, b'\0')) == 'ETIMEDOUT'
    assert messages((0x53, 0, b'\0'), (0x53, I2C_M_RD, 1)) == 'ENXIO'
    # Two addresses, more than what fits, nothing, and a flag that the board can't do
    for wrong in (((0x50, 0, b'\0'), (0x51, I2C_M_RD, 1)), ((0x50, 0, bytes(200)), (0x50, 0, bytes(60))),
                  ((0x50, I2C_M_RD, 200), (0x50, I2C_M_RD, 57)), ((0x50, 0, b''),), ((0x50, 0x4000, b'\0'),)):
        assert messages(*wrong) == errno.errorcode[errno.EOPNOTSUPP], wrong


def check_spi(found):
    fd = opened(found['spi'])

    def transfer(length, hz=1000000, bits=8):
        out = ctypes.create_string_buffer(os.urandom(length), length)
        into = ctypes.create_string_buffer(length)
        message = struct.pack('QQIIHBBBBBB', ctypes.addressof(out), ctypes.addressof(into), length, hz,
                              0, bits, 0, 0, 0, 0, 0)
        fcntl.ioctl(fd, 0x40206b00, message)
        return into.raw == out.raw
    for mode in range(4):
        fcntl.ioctl(fd, 0x40016b01, struct.pack('B', mode))
        lengths = range(1, 300) if mode == 0 else [1, 256]
        failed = lengths_that_fail(transfer, [*lengths, 1000, 4096])
        assert not failed, f'mode {mode}: {failed}'
    print('  4097 bytes:', lengths_that_fail(transfer, [4097]))
    # Values that the hardware can't do are rejected
    for change in ({'hz': 1000}, {'bits': 9}, {'bits': 16}):
        try:
            transfer(2, **change)
        except OSError as error:
            print(' ', change, errno.errorcode[error.errno])
        else:
            raise AssertionError(f'{change} was accepted')


ACTIVE_LOW, INPUT, OUTPUT, RISING, FALLING = 1 << 1, 1 << 2, 1 << 3, 1 << 4, 1 << 5
OPEN_DRAIN, PULL_UP, PULL_DOWN = 1 << 6, 1 << 8, 1 << 9


def gpio_line(chip, offset, flags, debounce_us=0):
    """Takes a line, or several, and returns the file of the request."""
    offsets = offset if isinstance(offset, (list, tuple)) else [offset]
    # struct gpio_v2_line_request
    request = bytearray(592)
    struct.pack_into(f'{len(offsets)}I', request, 0, *offsets)
    request[256:261] = b'check'
    struct.pack_into('Q', request, 288, flags)
    if debounce_us:
        struct.pack_into('I', request, 296, 1)
        struct.pack_into('IIIIQ', request, 320, 3, 0, debounce_us, 0, 1)
    # Linux only keeps 16 events by default
    struct.pack_into('II', request, 560, len(offsets), 1024)
    fcntl.ioctl(chip, 0xc250b407, request)
    return struct.unpack_from('i', request, 588)[0]


def gpio_set(fd, value, mask=1):
    fcntl.ioctl(fd, 0xc010b40f, struct.pack('QQ', value, mask))


def gpio_get(fd, mask=1):
    return struct.unpack('QQ', fcntl.ioctl(fd, 0xc010b40e, struct.pack('QQ', 0, mask)))[0]


def gpio_events(fd, seconds=0.15):
    """The events until none arrives in that time: the nanosecond, 1 or 2 for rising or falling, and three numbers"""
    os.set_blocking(fd, False)
    events, end = [], time.monotonic() + seconds
    while time.monotonic() < end:
        try:
            data = os.read(fd, 48 * 256)
            events += [struct.unpack_from('QIIII', data, i) for i in range(0, len(data), 48)]
            end = time.monotonic() + seconds
        except BlockingIOError:
            time.sleep(0.001)
    return events


def check_gpio_module(found):
    """What only the driver of pico-io can do"""
    chip = opened(found['gpio'])

    # Every edge, with its direction, in order
    for flags, pulses, short in ((RISING, [1] * 100, [1]), (FALLING, [2] * 100, [2]), (RISING | FALLING, [1, 2] * 100, [1, 2])):
        out, into = gpio_line(chip, 6, OUTPUT), gpio_line(chip, 7, INPUT | flags)
        for value, expected in ((1, pulses), (0, short)):
            gpio_set(out, value)
            events = gpio_events(into)
            assert [event[1] for event in events] == expected, f'{len(events)} events of {len(expected)}'
        assert [event[4] for event in events][-1] == len(pulses) + len(short)
        # Inverted, the directions too
        os.close(into)
        into = gpio_line(chip, 7, INPUT | flags | ACTIVE_LOW)
        gpio_set(out, 1)
        # Which are the edges of the other direction, when it is only one
        assert [event[1] for event in gpio_events(into)] == ([2, 1] * 100 if len(pulses) == 200 else pulses)
        os.close(into)
        os.close(out)
    print('  every edge arrived')

    # Nobody drives the line, so the resistor decides
    for flags, level in ((PULL_UP, 1), (PULL_DOWN, 0), (0, 0)):
        into = gpio_line(chip, 3, INPUT | flags)
        assert gpio_get(into) == level, flags
        os.close(into)

    # Open drain: nobody drives a 1, and the other side can make it a 0
    drain, other = gpio_line(chip, 2, OUTPUT | OPEN_DRAIN), gpio_line(chip, 3, INPUT | PULL_UP)
    for value in (1, 0, 1):
        gpio_set(drain, value)
        assert gpio_get(other) == gpio_get(drain) == value
    os.close(other)
    other = gpio_line(chip, 3, OUTPUT)
    gpio_set(other, 0)
    assert gpio_get(drain) == 0
    os.close(other)
    os.close(drain)

    # The board waits until the line is quiet
    out = gpio_line(chip, 6, OUTPUT)
    into = gpio_line(chip, 7, INPUT | RISING | FALLING, 20000)
    gpio_set(out, 1)
    assert not gpio_events(into, 0.2), '100 pulses are not a change'
    os.close(into)
    os.close(out)
    out, into = gpio_line(chip, 2, OUTPUT), gpio_line(chip, 3, INPUT | RISING | FALLING, 50000)
    for value in (1, 0, 1, 0, 1):
        gpio_set(out, value)
        last = time.monotonic_ns()
    events = gpio_events(into)
    assert [event[1] for event in events] == [1] and events[0][0] - last > 45e6, events
    gpio_set(out, 0)
    assert [event[1] for event in gpio_events(into)] == [2]
    os.close(into)
    os.close(out)

    lines = gpio_line(chip, [10, 11, 20], OUTPUT)
    for value in (0b101, 0b010, 0b111, 0):
        gpio_set(lines, value, 0b111)
        assert gpio_get(lines, 0b111) == value
    gpio_set(lines, 0b111, 0b010)
    assert gpio_get(lines, 0b111) == 0b010
    os.close(lines)

    try:
        gpio_line(chip, 4, INPUT)
        assert False, 'GP4 belongs to I2C'
    except OSError as error:
        assert error.errno == errno.EBUSY, error
    # struct gpio_v2_line_info
    info = bytearray(256)
    struct.pack_into('I', info, 64, 7)
    fcntl.ioctl(chip, 0xc100b405, info)
    assert info[:4] == b'GP7\0', info[:32]
    opened.close()


def check_gpio(found):
    chip = opened(found['gpio'])

    def line(offset, flags):
        return gpio_line(chip, offset, flags)

    def get(fd):
        return struct.unpack('QQ', fcntl.ioctl(fd, 0xc010b40e, struct.pack('QQ', 0, 1)))[0]

    info = fcntl.ioctl(chip, 0x8044b401, bytes(68))
    print('  lines:', struct.unpack_from('I', info, 64)[0])
    out, into = line(2, OUTPUT), line(3, INPUT | RISING)
    opened.all += [out, into]
    for value in (1, 0, 1):
        fcntl.ioctl(out, 0xc010b40f, struct.pack('QQ', value, 1))
        assert get(into) == value
    events = os.read(into, 48 * 4)
    assert len(events) == 48 * 2, f'{len(events) / 48} events'
    opened.close()

    # What Linux makes of 100 pulses at once, and of one that is too short
    for name, flags in (('rising', RISING), ('falling', FALLING), ('both', RISING | FALLING)):
        chip = opened(found['gpio'])
        out, into = line(6, OUTPUT), line(7, INPUT | flags)
        opened.all += [out, into]
        os.set_blocking(into, False)
        for value, what in ((1, '100 pulses'), (0, 'a short pulse')):
            fcntl.ioctl(out, 0xc010b40f, struct.pack('QQ', value, 1))
            events, end = [], time.monotonic() + 0.4
            while time.monotonic() < end:
                try:
                    data = os.read(into, 48 * 256)
                    events += [struct.unpack_from('QIIII', data, i) for i in range(0, len(data), 48)]
                except BlockingIOError:
                    time.sleep(0.001)
            rise, fall = (sum(event[1] == kind for event in events) for kind in (1, 2))
            print(f'  {what}, {name}: {rise} rise, {fall} fall')
            # Linux joins events that arrive too fast, so not all of them are required
            assert 1 <= rise + fall <= (100 if value else 1) * (2 if name == 'both' else 1)
            assert name == 'both' or not (fall if name == 'rising' else rise)
        opened.close()

    chip = opened(found['gpio'])
    time.sleep(3)  # the SPI driver frees its pins when it is idle
    refused = lengths_that_fail(lambda pin: os.close(line(pin, INPUT)) is None, range(29))
    print('  lines that are not available:', refused)
    # I2C, the chip select, and the ones that the Pico uses itself. The LED can't be an input.
    assert sorted(refused) == [4, 5, 17, 23, 24, 25]
    opened.close()
    if MODULE:
        check_gpio_module(found)


def check_adc(found):
    path = f'/sys/bus/iio/devices/{found["adc"]}/'
    values = {}
    for name in sorted(os.listdir(path)):
        if name.endswith(('_raw', 'scale', 'offset')):
            with open(path + name) as file:
                values[name] = file.read().strip()
    print(' ', values)
    if not MODULE:
        assert [values[f'in_voltage{i}_raw'] for i in range(3)] == ['256', '512', '1023']
        assert 'in_voltage3_raw' not in values
        return
    for name, volts in (('0', 0.825), ('1', 1.65), ('2', 3.299), ('3', 5.0)):
        read = int(values[f'in_voltage{name}_raw']) * float(values[f'in_voltage{name}_scale']) / 1000
        assert abs(read - volts) < 0.002, (name, read)
    degrees = (int(values['in_temp_raw']) + int(values['in_temp_offset'])) * float(values['in_temp_scale']) / 1000
    assert abs(degrees - 27) < 0.5, degrees

    # A pin that GPIO uses can't be read, and it can again later
    chip = opened(found['gpio'])
    line = gpio_line(chip, 26, INPUT)
    try:
        with open(path + 'in_voltage0_raw') as file:
            file.read()
        assert False, 'GP26 was read while GPIO used it'
    except OSError as error:
        assert error.errno == errno.EBUSY
    os.close(line)
    with open(path + 'in_voltage0_raw') as file:
        assert file.read().strip() == '1024'


def check_uart(found):
    for name in UARTS:
        for size in (5, 64, 5000):
            fd = opened(found[name], os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
            tty.setraw(fd)
            modes = termios.tcgetattr(fd)
            modes[2] |= termios.CLOCAL | termios.CREAD
            modes[4] = modes[5] = termios.B115200
            termios.tcsetattr(fd, termios.TCSANOW, modes)
            # As Interpres does, because these lines reset some boards
            fcntl.ioctl(fd, termios.TIOCMBIC, struct.pack('i', termios.TIOCM_DTR | termios.TIOCM_RTS))
            data, received, sent = os.urandom(size), b'', 0
            end = time.monotonic() + 10
            while len(received) < size and time.monotonic() < end:
                if sent < size:
                    try:
                        sent += os.write(fd, data[sent:sent + 256])
                    except BlockingIOError:
                        pass
                try:
                    received += os.read(fd, 4096)
                except BlockingIOError:
                    time.sleep(0.01)
            opened.close()
            assert received == data, f'{name}: {len(received)} of {size} bytes'


def check_uart_errors(found):
    def counters(fd):
        # struct serial_icounter_struct: cts, dsr, rng, dcd, rx, tx, frame, overrun, parity, brk
        values = struct.unpack('20i', fcntl.ioctl(fd, 0x545d, bytes(80)))
        return dict(zip(('frame', 'overrun', 'parity', 'brk'), values[6:10]))

    none = {'frame': 0, 'overrun': 0, 'parity': 0, 'brk': 0}
    for name in UARTS:
        fd = opened(found[name], os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        tty.setraw(fd)
        for speed, expected in ((termios.B9600, none), ('break', {**none, 'brk': 1}),
                                (termios.B300, {**none, 'frame': 100}),
                                (termios.B600, {**none, 'parity': 100}),
                                (termios.B1200, {**none, 'overrun': 100})):
            before, data = counters(fd), b'U' * 100
            if speed == 'break':
                termios.tcsendbreak(fd, 0)
                data = b'U'
            else:
                modes = termios.tcgetattr(fd)
                modes[2] |= termios.CLOCAL | termios.CREAD
                modes[4] = modes[5] = speed
                termios.tcsetattr(fd, termios.TCSANOW, modes)
            os.write(fd, data)
            received, end = b'', time.monotonic() + 5
            while time.monotonic() < end:
                try:
                    received += os.read(fd, 4096)
                except BlockingIOError:
                    pass
                now = counters(fd)
                result = {kind: now[kind] - before[kind] for kind in now}
                if result == expected and received.endswith(data):
                    break
                time.sleep(0.02)
            time.sleep(0.1)     # nothing else must arrive
            now = counters(fd)
            result = {kind: now[kind] - before[kind] for kind in now}
            assert result == expected, f'{name}: {result} instead of {expected}'
            if speed == 'break':
                print('  a break and a byte are read as', received)
                assert received in (b'\0U', b'U')
            else:
                assert received == data, f'{name}: {received}'
        opened.close()


def main():
    failures = 0
    # The second time, the board is connected again
    for connection in (1, 2):
        emulator = subprocess.Popen([os.path.join(HERE, 'emulator')])
        try:
            found = nodes()
            print(f'connection {connection}:', found, flush=True)
            missing = PATTERNS.keys() - found.keys()
            failures += len(missing)
            for bus, check in (('i2c', check_i2c), ('spi', check_spi), ('gpio', check_gpio),
                               ('adc', check_adc), ('uart0', check_uart),
                               ('uart1', check_uart_errors)):
                if bus not in PATTERNS:
                    continue
                if bus not in found:
                    print(bus, 'MISSING')
                    continue
                try:
                    print(bus, flush=True)
                    check(found)
                except (AssertionError, OSError):
                    failures += 1
                    print(f'{bus} FAILED:', traceback.format_exc(limit=-1).strip().splitlines()[-1][:600])
                finally:
                    opened.close()
        finally:
            emulator.terminate()
            emulator.wait()
        time.sleep(1)
    with open('/sys/bus/usb/drivers/dln2/new_id') as file:
        known = file.read()
    print('identifiers of dln2:', known.split('\n'))
    failures += known.count('1d50') != 1
    print(f'{failures} failures' if failures else 'all passed')
    return bool(failures)


if __name__ == '__main__':
    sys.exit(main())
