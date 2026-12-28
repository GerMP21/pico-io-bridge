#!/usr/bin/env python3
# SPDX-License-Identifier: CC0-1.0
"""Uses every bus of the emulator through the drivers of Linux. Run it as root, in a virtual machine.

It needs the modules vhci-hcd, dln2 and its functions, cdc-acm, spidev and linux/pico-io, and udev with
linux/60-pico-usb-io-board.rules. See README.md. With names, such as spi and onewire, it only checks those.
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
# What the emulator says
LOG = '/tmp/pico-emulator.log'
UARTS = ('uart0', 'uart1', 'uart2', 'uart3')


# If the module pico-io is installed. Without it there is no SPI, and the rest has the drivers of dln2.
MODULE = (subprocess.run(['modinfo', 'pico-io'], capture_output=True).returncode == 0 and
          not os.path.exists('/etc/modprobe.d/no-pico-io.conf'))
if not MODULE:
    del PATTERNS['spi']


def gpio_label(name):
    """Since Linux 6.17 the channels of PWM can be another chip of the same device."""
    try:
        with open('/dev/' + name, 'rb') as chip:
            # struct gpiochip_info
            return fcntl.ioctl(chip, 0x8044b401, bytes(68))[32:64].split(b'\0')[0].decode()
    except OSError:
        return None


def nodes(limit=20):
    """Waits for every bus, and returns the name of each one."""
    end = time.monotonic() + limit
    while True:
        found = {}
        for bus, pattern in PATTERNS.items():
            names = [os.path.basename(path) for path in glob.glob(pattern)]
            # Only the driver of dln2 has a node of the ADC, for its buffer
            names = [name for name in names if bus == 'adc' or os.path.exists('/dev/' + name)]
            if bus == 'gpio':
                names = [name for name in names if gpio_label(name) == ('pico-gpio' if MODULE else 'dln2')]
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
    assert answers == [0x50] and errors == ({'ENXIO', 'EIO', 'ETIMEDOUT', 'EAGAIN'} if ours else {'EREMOTEIO'})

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
    # Linux doesn't repeat by itself what another master interrupted
    messages((0x50, 0, b'\xff\0'))
    assert messages((0x54, 0, b'\0')) == 'EAGAIN'
    assert messages((0x50, 0, b'\xff'), (0x50, I2C_M_RD, 1)) == [b'\1']
    # Two addresses, more than what fits, nothing, and a flag that the board can't do
    for wrong in (((0x50, 0, b'\0'), (0x51, I2C_M_RD, 1)), ((0x50, 0, bytes(200)), (0x50, 0, bytes(60))),
                  ((0x50, I2C_M_RD, 200), (0x50, I2C_M_RD, 57)), ((0x50, 0, b''),), ((0x50, 0x4000, b'\0'),)):
        assert messages(*wrong) == errno.errorcode[errno.EOPNOTSUPP], wrong


def check_second_i2c(found):
    path = glob.glob('/sys/bus/usb/devices/*:1.0/dln2-i2c*/second_bus')[0]

    def write(text):
        try:
            with open(path, 'w') as file:
                file.write(text)
        except OSError as error:
            return errno.errorcode[error.errno]
        subprocess.run(['udevadm', 'settle'])
        with open(path) as file:
            return file.read().strip()

    def buses():
        return {os.path.basename(name) for name in glob.glob(PATTERNS['i2c'])}

    assert buses() == {found['i2c']}
    chip = opened(found['gpio'])
    line = gpio_line(chip, 7, INPUT)
    assert write('1') == 'EBUSY'
    os.close(line)
    os.close(gpio_line(chip, 6, INPUT))     # it isn't left half taken
    for again in range(2):
        assert write('1') == '1' and write('1') == '1'
        name, = buses() - {found['i2c']}
        assert lengths_that_fail(lambda pin: gpio_line(chip, pin, INPUT), (6, 7)) == {6: 'EBUSY', 7: 'EBUSY'}
        first, second = opened(found['i2c']), opened(name)
        # The same address in both
        i2c(first, 0x50, b'\0first')
        i2c(second, 0x50, b'\0second')
        assert i2c(first, 0x50, b'\0', 5) == b'first' and i2c(second, 0x50, b'\0', 6) == b'second'
        data = os.urandom(255)
        i2c(second, 0x50, b'\0' + data)
        assert i2c(second, 0x50, b'\0', 255) == data and i2c(first, 0x50, b'\0', 5) == b'first'
        clocks = [f'/sys/bus/i2c/devices/{bus}/bus_frequency' for bus in (found['i2c'], name)]
        with open(clocks[0]) as file:
            before = file.read()
        with open(clocks[1], 'w') as file:
            file.write('1000000')
        assert [open(clock).read() for clock in clocks] == [before, '1000000\n']
        opened.all.remove(first), opened.all.remove(second)
        os.close(first), os.close(second)
        assert write('0') == '0' and buses() == {found['i2c']}
        os.close(gpio_line(chip, 6, INPUT))
    assert write('1') == '1'                # it is on when the board is disconnected


def spi_transfer(fd, data):
    out, into = ctypes.create_string_buffer(data, len(data)), ctypes.create_string_buffer(len(data))
    fcntl.ioctl(fd, 0x40206b00, struct.pack('QQIIHBBBBBB', ctypes.addressof(out), ctypes.addressof(into),
                                           len(data), 1000000, 0, 8, 0, 0, 0, 0, 0))
    return into.raw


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
    # The slowest clock, where each block of 256 bytes takes the longest
    slowest = lengths_that_fail(lambda length: transfer(length, hz=20000), [1, 256, 1024])
    assert not slowest, f'at 20 kHz: {slowest}'
    # Values that the board can't do are rejected
    for change in ({'hz': 19999}, {'bits': 9}, {'bits': 16}):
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

    def lost():
        with open(glob.glob('/sys/bus/usb/devices/*:1.0/dln2-gpio*/edges_lost')[0]) as file:
            return int(file.read())

    # The board only says that it lost some with the next edge that arrives
    assert lost() == 0, lost()
    out, into = gpio_line(chip, 12, OUTPUT), gpio_line(chip, 13, INPUT | RISING | FALLING)
    for value in (1, 0, 1):
        gpio_set(out, value)
        time.sleep(0.5)
    print('  edges_lost:', lost())
    assert lost() >= 1
    os.close(into)
    os.close(out)
    opened.close()


def check_reconnect(found):
    """The computer restarts, so Linux tells nothing to the board, which keeps its power."""
    def second_bus(value):
        with open(glob.glob('/sys/bus/usb/devices/*:1.0/dln2-i2c*/second_bus')[0], 'w') as file:
            file.write(value)

    second_bus('0')     # another check leaves it on
    # The node of PWM too, with a signal
    for path in glob.glob('/dev/pwmchip*'):
        if os.path.basename(path) in ' '.join(glob.glob('/sys/bus/usb/devices/*:1.0/dln2-gpio*/pwm/pwmchip*')):
            pwm = opened(os.path.basename(path))
            fcntl.ioctl(pwm, PWM_REQUEST, 2)
            pwm_waveform(pwm, PWM_SET, 2, 1000, 500)
            assert pwm_said()[-1] == 'GP10 500 ns of 1000'
    chip = opened(found['gpio'])
    lines = [gpio_line(chip, 21, INPUT | RISING | FALLING), gpio_line(chip, 6, OUTPUT), gpio_line(chip, 20, INPUT)]
    assert len(os.read(lines[0], 48))
    said = len(pwm_said())
    with open('/sys/devices/platform/vhci_hcd.0/detach', 'w') as file:
        file.write('0')
    for line in lines:
        os.close(line)
    opened.close()
    end = time.monotonic() + 10
    while nodes(0) and time.monotonic() < end:
        time.sleep(0.05)
    again = nodes()
    assert again.keys() == PATTERNS.keys(), again
    time.sleep(0.5)
    assert said == 0 or pwm_said()[-1] == 'GP10 free', pwm_said()[-1]
    # Nobody uses those pins now
    second_bus('1')
    second_bus('0')
    chip = opened(again['gpio'])
    line = gpio_line(chip, 21, INPUT | RISING | FALLING)
    assert len(os.read(line, 48))
    os.close(line)


def check_chip_selects(found):
    """The ones that are GPIO until they are asked for. Each chip of the emulator answers in its own way."""
    path = glob.glob('/sys/bus/usb/devices/*:1.0/dln2-spi*/extra_chip_selects')[0]

    def write(text):
        try:
            with open(path, 'w') as file:
                file.write(text)
        except OSError as error:
            return errno.errorcode[error.errno]
        subprocess.run(['udevadm', 'settle'])
        with open(path) as file:
            return file.read().strip()

    def chips():
        return sorted(os.path.basename(name) for name in glob.glob(PATTERNS['spi']))

    bus = found['spi'][:-1]
    assert chips() == [bus + '0']
    for wrong in ('0', '4', '0-3', 'one', '9'):
        assert write(wrong) in ('EINVAL', 'ERANGE'), wrong
    chip = opened(found['gpio'])
    line = gpio_line(chip, 21, INPUT)
    assert write('2') == 'EBUSY' and chips() == [bus + '0']
    os.close(line)
    assert write('1-3') == '1-3' and chips() == [bus + str(cs) for cs in range(4)]
    assert lengths_that_fail(lambda pin: os.close(gpio_line(chip, pin, INPUT)) is None, (20, 21, 22)) == {
        pin: 'EBUSY' for pin in (20, 21, 22)}
    files = [opened(bus + str(cs)) for cs in range(4)]
    for cs in (0, 1, 2, 3, 1, 0, 3, 0):
        assert spi_transfer(files[cs], bytes(range(256)) * 2) == bytes(i ^ cs for i in range(256)) * 2, cs
    # Turning one off while a program has it
    assert write('1,3') == '1,3' and chips() == [bus + str(cs) for cs in (0, 1, 3)]
    assert lengths_that_fail(lambda _: spi_transfer(files[2], b'1'), [1]) == {1: 'ESHUTDOWN'}
    assert spi_transfer(files[3], b'abc') == bytes(i ^ 3 for i in b'abc')
    os.close(gpio_line(chip, 21, INPUT))
    assert write('\n') == '' and chips() == [bus + '0']
    assert spi_transfer(files[0], b'abc') == b'abc'
    os.close(gpio_line(chip, 20, INPUT))


def check_onewire(found):
    path = glob.glob('/sys/bus/usb/devices/*:1.0/dln2-gpio*/onewire')[0]

    def read(name):
        with open(name) as file:
            return file.read().strip()

    def write(name, text):
        try:
            with open(name, 'w') as file:
                file.write(text)
            return 'ok'
        except OSError as error:
            return errno.errorcode[error.errno]

    def devices():
        return sorted(os.path.basename(name) for name in glob.glob('/sys/bus/w1/devices/28-*'))

    def resets():
        with open(LOG) as file:
            return file.read().count('1-Wire reset')

    def wait(condition, seconds=5):
        end = time.monotonic() + seconds
        while not condition() and time.monotonic() < end:
            time.sleep(0.05)
        return condition()

    assert read(path) == '0' and read(path + '_master') == ''
    chip = opened(found['gpio'])
    line = gpio_line(chip, 11, INPUT)
    assert write(path, '1') == 'EBUSY'
    os.close(line)
    assert write(path, '1') == 'ok' and read(path) == '1'
    assert lengths_that_fail(lambda pin: gpio_line(chip, pin, INPUT), [11]) == {11: 'EBUSY'}
    master = f'/sys/bus/w1/devices/{read(path + "_master")}/'
    print('  the bus is', master)
    # Linux would look for devices every ten seconds
    time.sleep(12)
    assert read(master + 'w1_master_search') == '0' and devices() == [] and resets() == 0, resets()

    # One by its number, without looking for it
    numbers = ['28-040302' + '0164ff', '28-060504030201']
    assert write(master + 'w1_master_add', numbers[1]) == 'ok' and wait(lambda: devices() == numbers[1:]), devices()
    before = resets()
    temperature = f'/sys/bus/w1/devices/{numbers[1]}/temperature'
    assert wait(lambda: os.path.exists(temperature)), 'w1_therm did not take it'
    assert read(temperature) == '21500' and resets() > before, read(temperature)
    # Looks for them once
    assert write(master + 'w1_master_search', '1') == 'ok' and wait(lambda: devices() == numbers), devices()
    assert wait(lambda: read(master + 'w1_master_search') == '0')
    values = {number: read(f'/sys/bus/w1/devices/{number}/temperature') for number in numbers}
    print(' ', values)
    assert values == {numbers[0]: '-10125', numbers[1]: '21500'}

    assert write(path, '0') == 'ok' and read(path) == '0' and devices() == []
    os.close(gpio_line(chip, 11, INPUT))
    # It is on when the board is disconnected
    assert write(path, '1') == 'ok'
    master = f'/sys/bus/w1/devices/{read(path + "_master")}/'
    assert write(master + 'w1_master_search', '-1') == 'ok' and wait(lambda: devices() == numbers)


def pwm_said():
    with open(LOG) as file:
        return [line[4:].strip() for line in file if line.startswith('PWM')]


# struct pwmchip_waveform
PWM_REQUEST, PWM_FREE, PWM_ROUND, PWM_GET, PWM_SET, PWM_SET_EXACT = 0x7501, 0x7502, 0xc0207503, 0xc0207504, 0x40207505, 0x40207506


def pwm_waveform(fd, command, channel, period=0, duty=0, offset=0):
    try:
        return struct.unpack('IIQQQ', fcntl.ioctl(fd, command, struct.pack('IIQQQ', channel, 0, period, duty, offset)))[2:]
    except OSError as error:
        return errno.errorcode[error.errno]


def check_pwm_device(found):
    """The node that Linux has since 6.17, which turns the signal off when it is closed."""
    chip = os.path.basename(glob.glob('/sys/bus/usb/devices/*:1.0/dln2-gpio*/pwm/pwmchip*')[0])
    if not os.path.exists('/dev/' + chip):
        assert tuple(map(int, os.uname().release.split('.')[:2])) < (6, 17), 'there is no node'
        print('  this Linux has no node')
        return
    fd = opened(chip)
    before = len(pwm_said())
    assert pwm_waveform(fd, PWM_SET, 0, 20000000, 1500000) == 'EINVAL', 'it was not requested'
    for channel in (0, 1, 2):
        fcntl.ioctl(fd, PWM_REQUEST, channel)
    assert pwm_waveform(fd, PWM_GET, 0) == (0, 0, 0) and len(pwm_said()) == before
    # The program can know the real one before and after
    servo = (19999960, 1499780, 0)
    assert pwm_waveform(fd, PWM_ROUND, 0, 20000000, 1500000) == servo and len(pwm_said()) == before
    assert pwm_waveform(fd, PWM_SET_EXACT, 0, 20000000, 1500000) == 'EDOM' and len(pwm_said()) == before
    pwm_waveform(fd, PWM_SET, 0, 20000000, 1500000)
    assert pwm_said()[-1] == 'GP2 1499780 ns of 19999960' and pwm_waveform(fd, PWM_GET, 0) == servo
    # The limits, and the counter that GP2 and GP3 share
    for period in (1, 19, 167114251, 10 ** 12):
        assert pwm_waveform(fd, PWM_SET, 2, period) == 'EINVAL', period
    assert pwm_waveform(fd, PWM_SET, 1, 1000, 500) == 'EBUSY' and pwm_waveform(fd, PWM_GET, 1) == (0, 0, 0)
    # Pulses at the end of the period, of the whole period, and none
    for asked, real, said in (((1000, 300, 700), (1000, 300, 700), 'GP10 700 ns of 1000 inverted'),
                              ((1000, 1000, 0), (1000, 1000, 0), 'GP10 1000 ns of 1000'),
                              ((1000, 0, 0), (1000, 0, 0), 'GP10 0 ns of 1000'),
                              ((167114250, 167114250, 0), (167114250, 167114250, 0), 'GP10 167114250 ns of 167114250')):
        pwm_waveform(fd, PWM_SET, 2, *asked)
        assert pwm_said()[-1] == said and pwm_waveform(fd, PWM_GET, 2) == real, (asked, pwm_said()[-1])
    pwm_waveform(fd, PWM_SET, 2)
    assert pwm_said()[-1] == 'GP10 stays low' and pwm_waveform(fd, PWM_GET, 2) == (0, 0, 0)
    # After a pulse at the end, it stays high. Any other offset is ignored.
    pwm_waveform(fd, PWM_SET, 2, 1000, 300, 700)
    pwm_waveform(fd, PWM_SET, 2)
    assert pwm_said()[-1] == 'GP10 stays high', pwm_said()[-1]
    pwm_waveform(fd, PWM_SET, 2, 1000, 300, 200)
    assert pwm_said()[-1] == 'GP10 300 ns of 1000' and pwm_waveform(fd, PWM_GET, 2) == (1000, 300, 0), pwm_said()[-1]
    # A channel in use here can't be used in /sys
    try:
        with open(f'/sys/class/pwm/{chip}/export', 'w') as file:
            file.write('0')
        assert False, 'it was exported'
    except OSError as error:
        assert error.errno == errno.EBUSY, error
    # Closing it turns off what is on
    before = len(pwm_said())
    opened.close()
    assert sorted(pwm_said()[before:]) == ['GP10 free', 'GP2 free', 'GP3 free'], pwm_said()[before:]

    # And so does the end of a program that couldn't
    before = len(pwm_said())
    program = subprocess.Popen([sys.executable, '-c', 'import sys, time; sys.path.insert(0, sys.argv[1]); import check_linux as c\n'
                                'fd = c.opened(sys.argv[2]); c.fcntl.ioctl(fd, c.PWM_REQUEST, 0)\n'
                                'c.pwm_waveform(fd, c.PWM_SET, 0, 20000000, 1500000); time.sleep(60)', HERE, chip])
    end = time.monotonic() + 15
    while len(pwm_said()) == before and time.monotonic() < end:
        time.sleep(0.05)
    program.kill()
    program.wait()
    assert pwm_said()[before:] == ['GP2 1499780 ns of 19999960', 'GP2 free'], pwm_said()[before:]

    # The other chip of GPIO takes the pins, and can't change them
    others = [os.path.basename(path) for path in glob.glob(PATTERNS['gpio'])]
    others.remove(found['gpio'])
    for name in others:
        assert gpio_label(name).startswith('dln2-gpio'), gpio_label(name)
        try:
            os.close(gpio_line(opened(name), 0, OUTPUT))
            assert False, 'it works'
        except OSError as error:
            print(f'  the other chip, {name}: {errno.errorcode[error.errno]}')
    os.close(gpio_line(opened(found['gpio']), 2, INPUT))
    opened.close()


def check_pwm(found):
    root = glob.glob('/sys/bus/usb/devices/*:1.0/dln2-gpio*/pwm/pwmchip*/')[0]
    print('  the chip is', root)

    def write(name, text):
        try:
            with open(root + name, 'w') as file:
                file.write(str(text))
            return 'ok'
        except OSError as error:
            return errno.errorcode[error.errno]

    before = len(pwm_said())

    def said():
        return pwm_said()[before:]

    with open(root + 'npwm') as file:
        assert file.read() == '3\n'
    chip = opened(found['gpio'])
    line = gpio_line(chip, 2, INPUT)
    assert write('export', 0) == 'EBUSY'
    os.close(line)
    assert write('export', 0) == 'ok' and write('export', 1) == 'ok' and write('export', 2) == 'ok'
    assert lengths_that_fail(lambda pin: gpio_line(chip, pin, INPUT), (2, 3, 10)) == dict.fromkeys((2, 3, 10), 'EBUSY')
    node = '/dev/' + os.path.basename(root.rstrip('/'))
    if os.path.exists(node):
        try:
            fcntl.ioctl(opened(node[5:]), PWM_REQUEST, 0)
            assert False, 'it is in use in /sys'
        except OSError as error:
            assert error.errno == errno.EBUSY, error
    # The first signal is of a servo
    assert write('pwm0/period', 20000000) == 'ok' and write('pwm0/duty_cycle', 1500000) == 'ok' and said() == []
    assert write('pwm0/enable', 1) == 'ok' and said() == ['GP2 1499780 ns of 19999960'], said()
    assert write('pwm0/duty_cycle', 0) == 'ok' and said()[-1] == 'GP2 0 ns of 19999960'
    # GP3 has the same counter, and GP10 its own
    assert write('pwm1/period', 1000) == 'ok' and write('pwm1/enable', 1) == 'EBUSY'
    assert write('pwm1/period', 20000000) == 'ok' and write('pwm1/enable', 1) == 'ok'
    assert write('pwm0/period', 1000) == 'EBUSY'
    assert write('pwm2/period', 1000) == 'ok' and write('pwm2/polarity', 'inversed') == 'ok'
    assert write('pwm2/duty_cycle', 1000) == 'ok' and write('pwm2/enable', 1) == 'ok'
    assert said()[-1] == 'GP10 1000 ns of 1000 inverted'
    assert write('pwm2/enable', 0) == 'ok' and said()[-1] == 'GP10 stays high'
    # Also when it was always high, or what is connected would be turned on
    assert write('pwm2/duty_cycle', 0) == 'ok' and write('pwm2/enable', 1) == 'ok'
    assert write('pwm2/enable', 0) == 'ok' and said()[-1] == 'GP10 stays high', said()[-2:]
    assert write('pwm2/period', 19) == 'EINVAL' or write('pwm2/enable', 1) == 'EINVAL'
    assert write('pwm0/enable', 0) == 'ok' and said()[-1] == 'GP2 stays low'
    assert write('unexport', 0) == 'ok' and said()[-1] == 'GP2 free'
    os.close(gpio_line(chip, 2, INPUT))
    assert write('unexport', 2) == 'ok'
    # GP3 has a signal when the board is disconnected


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


def check_adc_recording(found):
    root = f'/sys/bus/iio/devices/{found["adc"]}/'
    names = {0: 'in_voltage0', 1: 'in_voltage1', 2: 'in_voltage2', 3: 'in_voltage3', 4: 'in_temp'}

    def write(name, text):
        try:
            with open(root + name, 'w') as file:
                file.write(str(text))
            return 'ok'
        except OSError as error:
            return errno.errorcode[error.errno]

    def read(name):
        with open(root + name) as file:
            return file.read().strip()

    def record(inputs, hz, during=lambda: None, seconds=0.6):
        for number, name in names.items():
            assert write(f'scan_elements/{name}_en', int(number in inputs)) == 'ok'
        assert write('scan_elements/in_timestamp_en', 1) == 'ok'
        assert write('sampling_frequency', hz) == 'ok' and read('sampling_frequency') == str(hz)
        assert write('buffer/length', 65536) == 'ok'
        before = time.time_ns()
        result = write('buffer/enable', 1)
        if result != 'ok':
            return result
        fd = os.open('/dev/' + found['adc'], os.O_RDONLY | os.O_NONBLOCK)
        time.sleep(seconds / 2)
        during()
        time.sleep(seconds / 2)
        size = (len(inputs) * 2 + 7) // 8 * 8 + 8
        data = bytearray()
        while True:
            try:
                data += os.read(fd, size * 1024)
            except BlockingIOError:
                break
        assert write('buffer/enable', 0) == 'ok'
        os.close(fd)
        scans = [struct.unpack_from(f'<{len(inputs)}H', data, at) + struct.unpack_from('<q', data, at + size - 8)
                 for at in range(0, len(data), size)]
        assert abs(scans[0][-1] - before) < 1e9
        return scans

    assert read('scan_elements/in_voltage0_type') == 'le:u12/16>>0'
    for inputs, hz in (([0], 50000), ([0, 1, 2, 3, 4], 10000), ([1, 4], 1000), ([2], 733)):
        cycles = round(48e6 / (hz * len(inputs)))
        scans = record(inputs, hz)
        print(f'  {len(inputs)} channels, {hz} Hz: {len(scans)} scans')
        # Nothing is lost, each value is of its channel, and the times are the ones of the board
        assert abs(len(scans) / (0.6 * hz) - 1) < 0.15, len(scans)
        for n, scan in enumerate(scans):
            assert scan[:-1] == tuple(i << 9 | n & 511 for i in inputs), (n, scan)
            assert abs(scan[-1] - scans[0][-1] - n * cycles * len(inputs) * 1000 / 48) <= 1, (n, scan)

    # While it records nobody can read the ADC in another way, and the rest of the board works
    def during():
        assert lengths_that_fail(lambda _: read('in_voltage0_raw'), [1]) == {1: 'EBUSY'}
        assert lengths_that_fail(lambda pin: gpio_line(opened(found['gpio']), pin, INPUT), [26]) == {26: 'EBUSY'}
        assert lengths_that_fail(lambda _: i2c(opened(found['i2c']), 0x53, b'\0'), [1]) == {1: 'ENXIO'}
    scans = record([0], 50000, during)
    gaps = [(b[-1] - a[-1]) / 20000 for a, b in zip(scans, scans[1:]) if b[-1] - a[-1] > 20001]
    print('  lost during a long I2C transfer:', gaps)
    # The board was busy for 100 ms and the ring has 41, so some are missing, and the times say how many
    assert len(gaps) == 1 and 2000 < gaps[0] < 6000
    assert all(scan[0] == round((scan[-1] - scans[0][-1]) / 20000) & 511 for scan in scans)
    assert read('in_voltage0_raw') == '1024'

    # What can't be done
    assert record([0, 1], 50000) == 'EINVAL' and record([0], 732) == 'EINVAL' and record([], 1000) == 'EINVAL'
    assert write('sampling_frequency', 0) == 'EINVAL' and write('sampling_frequency', 50001) == 'EINVAL'
    line = gpio_line(opened(found['gpio']), 27, INPUT)
    assert record([0, 1], 1000) == 'EBUSY'
    os.close(line)
    os.close(gpio_line(opened(found['gpio']), 26, INPUT))
    # It is recording when the board is disconnected
    assert write('sampling_frequency', 1000) == 'ok' and write('buffer/enable', 1) == 'ok'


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


CHECKS = {
    'i2c': ('i2c', check_i2c), 'spi': ('spi', check_spi), 'chip-selects': ('spi', check_chip_selects),
    'gpio': ('gpio', check_gpio), 'onewire': ('gpio', check_onewire), 'pwm-device': ('gpio', check_pwm_device), 'pwm': ('gpio', check_pwm),
    'adc': ('adc', check_adc),
    'adc-recording': ('adc', check_adc_recording),
    'uart': ('uart0', check_uart), 'uart-errors': ('uart1', check_uart_errors),
    # It leaves the bus on, in pins of the GPIO check
    'second-i2c': ('i2c', check_second_i2c),
    # The last one, because the nodes change
    'reconnect': ('gpio', check_reconnect),
}


ONLY_MODULE = ('second-i2c', 'onewire', 'pwm', 'pwm-device', 'adc-recording', 'reconnect')


def main(chosen):
    failures = 0
    assert not set(chosen) - CHECKS.keys(), f'the checks are {", ".join(CHECKS)}'
    # The second time, the board is connected again
    for connection in (1, 2):
        with open(LOG, 'w') as log:
            emulator = subprocess.Popen([os.path.join(HERE, 'emulator')], stderr=log)
        try:
            found = nodes()
            print(f'connection {connection}:', found, flush=True)
            missing = PATTERNS.keys() - found.keys()
            failures += len(missing)
            for name, (bus, check) in CHECKS.items():
                if bus not in PATTERNS or (chosen and name not in chosen) or (name in ONLY_MODULE and not MODULE):
                    continue
                if bus not in found:
                    print(bus, 'MISSING')
                    continue
                try:
                    print(name, flush=True)
                    check(found)
                except (AssertionError, OSError):
                    failures += 1
                    print(f'{name} FAILED:', traceback.format_exc(limit=-1).strip().splitlines()[-1][:600])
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
    sys.exit(main(sys.argv[1:]))
