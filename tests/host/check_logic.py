#!/usr/bin/env python3
# SPDX-License-Identifier: CC0-1.0
"""Uses the logic analyzer of the emulator with sigrok-cli. Run it as root, in a virtual machine.

With captures or triggers it only checks those. It needs sigrok-cli and the modules vhci-hcd and cdc-acm. See README.md.
"""
import glob
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))


def capture(port, channels, rate, samples, *options, limit=20):
    """Returns the samples, with a bit for each channel in the order of its number, or None if nothing came."""
    command = ['sigrok-cli', '--driver', f'ols:conn={port}', '--channels', ','.join(map(str, channels)),
               '--config', f'samplerate={rate}', '--samples', str(samples), '-O', 'csv:header=false:label=no', *options]
    try:
        done = subprocess.run(command, capture_output=True, text=True, timeout=limit)
    except subprocess.TimeoutExpired:
        return None
    lines = [line for line in done.stdout.splitlines() if line and set(line) <= set('01,')]
    return [sum(int(bit) << i for i, bit in enumerate(line.split(','))) for line in lines] or None


def expected(channels, samples):
    return [sum((n >> channel & 1) << i for i, channel in enumerate(channels)) for n in range(samples)]


def main(chosen):
    emulator = subprocess.Popen([os.path.join(HERE, 'emulator')])
    failures = 0

    def check(name, right):
        nonlocal failures
        failures += not right
        print(' ', name, 'ok' if right else 'FAILED', flush=True)

    try:
        end = time.monotonic() + 15
        while not (ports := glob.glob('/sys/bus/usb/devices/*:1.9/tty/ttyACM*')) and time.monotonic() < end:
            time.sleep(0.2)
        port = '/dev/' + os.path.basename(ports[0])
        with open(os.path.join(ports[0], '../../interface')) as file:
            check('its name', file.read().strip() == 'Logic analyzer')
        time.sleep(0.5)
        if 'captures' in chosen:
            for channels, rate, samples in (
                    (range(16), '1m', 60000), (range(8), '100m', 200000), (range(8, 16), '20m', 1000),
                    ([0, 15], '1k', 100), ([3], '100', 40)):
                channels = list(channels)
                got = capture(port, channels, rate, samples)
                check(f'{len(channels)} channels, {rate}, {samples} samples',
                      got is not None and got == expected(channels, len(got)) and len(got) >= samples)
            # What can't be done gives nothing, instead of something wrong
            check('samples were lost', capture(port, [0], '50k', 100, limit=3) is None)
            check('200 MHz', capture(port, [0], '200m', 100, limit=3) is None)
        if 'triggers' in chosen:
            # With the counter in the pins, the first sample that is right is known
            for channels, rate, wait, ratio, at in (
                    (range(16), '1m', '10=1,3=1', 0, 1032), (range(8), '20m', '7=1', 0, 128),
                    (range(16), '10m', '12=1', 50, 4096), (range(8, 16), '1m', '8=1,9=1,15=0', 25, 768)):
                channels = list(channels)
                got = capture(port, channels, rate, 1000, '--triggers', wait, '--config', f'captureratio={ratio}')
                before = (250 - int(250 * (1 - ratio / 100))) * 4       # as sigrok does it
                first = at - max(before - 1, 0)
                check(f'{len(channels)} channels, {rate}, trigger {wait}, {ratio}% before it',
                      got is not None and got == expected(channels, first + len(got))[first:] and len(got) >= 999)
            check('a trigger that is too fast', capture(port, [0], '25m', 100, '--triggers', '0=1', limit=3) is None)
            # The counter of the emulator ends before that
            check('a trigger that never comes', capture(port, range(16), '1m', 112000, '--triggers', '14=1',
                                                        '--config', 'captureratio=99', limit=3) is None)
        # Not channels 0 and 1, because the names in the first line would look like a sample
        check('works after that', capture(port, [0, 2], '1m', 100) == expected([0, 2], 100))
    finally:
        emulator.terminate()
        emulator.wait()
    print(f'{failures} failures' if failures else 'all passed')
    return bool(failures)


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:] or ['captures', 'triggers']))
