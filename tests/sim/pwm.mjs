// SPDX-License-Identifier: CC0-1.0
// The PWM of the compiled firmware. The simulator changes the count and the level at once, so only the final signal is seen.
import { Pico, check, finish } from './sim.mjs';

const pico = new Pico(process.argv[2], 100e6);
const PINS = [2, 3, 10];
const command = (id, ...data) => pico.dln2(2, 0x100 | id, data).result;
const u32 = (value) => [value & 255, (value >> 8) & 255, (value >> 16) & 255, value >>> 24];
const request = (channel, on) => command(0x60, channel, on);
const set = (channel, period, high, inverted = 0) => command(0x61, channel, 1, inverted, ...u32(period), ...u32(high));
const hold = (channel, inverted = 0) => command(0x61, channel, 0, inverted, ...u32(0), ...u32(0));
const level = (pin) => { const { outputEnable, outputValue } = pico.mcu.gpio[pin]; return outputEnable ? Number(outputValue) : 'free'; };

// The nanoseconds of a period, and how long it is high
function measure(pin, ms) {
  const rises = [], falls = [];
  let was = level(pin);
  pico.onCycle = () => {
    const now = level(pin);
    if (now !== was) (now ? rises : falls).push(pico.cycle * 10);
    was = now;
  };
  pico.run(ms, () => rises.length > 2 && falls.length > 2);
  pico.onCycle = undefined;
  if (rises.length < 2) return was;
  const fall = falls.find((time) => time > rises[0]);
  return [rises[1] - rises[0], fall - rises[0]];
}

check('connects', pico.run(3000, () => pico.connected));
pico.run(5);
check('is off', set(0, 1000, 500) !== 0 && PINS.every((pin) => level(pin) === 'free'));
check('GPIO has a pin', command(0x10, 2, 0) === 0 && request(0, 1) !== 0);
command(0x11, 2, 0);
check('takes the pins', PINS.every((pin, i) => request(i, 1) === 0 && level(pin) === 'free' && command(0x10, pin, 0) !== 0));
check('there is no fourth one', request(3, 1) !== 0 && set(3, 1000, 1) !== 0);
for (const [period, high] of [[1000, 250], [1000000, 1000], [2500000, 1234560], [20, 10]]) {
  check(`${period} ns`, set(0, period, high) === 0);
  const slow = Math.ceil(period / 655350), got = measure(2, period / 1e6 * 5 + 1), near = (a, b) => a <= b && a > b - 10 * slow - period / 32000;
  check('  is right', near(got[0], period) && near(got[1], high), got);
}
const { channels } = pico.mcu.pwm, slice = channels[1];
check('20 ms, for a servo', set(0, 20000000, 1500000) === 0 && slice.div === 31 << 4 && slice.top === 64515 && (slice.cc & 0xffff) === 4838, [slice.div, slice.top, slice.cc]);
check('the longest one', set(0, 167114250, 167114250) === 0 && slice.div === 255 << 4 && slice.top === 65534 && (slice.cc & 0xffff) === 65535);
check('  and what is out of range', set(0, 167117000, 1) !== 0 && set(0, 19, 1) !== 0 && set(0, 1000, 1001) !== 0);
check('always high', set(0, 1000, 1000) === 0 && measure(2, 0.1) === 1);
check('always low', set(0, 1000, 0) === 0 && measure(2, 0.1) === 0);
set(0, 1000, 250);
check('GP3 can\'t have another period', set(1, 2000, 250) !== 0 && level(3) === 'free');
check('  but it can have another pulse', set(1, 1000, 600) === 0 && String([measure(2, 1), measure(3, 1)]) === '1000,250,1000,600');
check('GP10 can', set(2, 2000, 500) === 0 && String([measure(2, 1), measure(10, 1)]) === '1000,250,2000,500');
check('inverted', set(2, 2000, 500, 1) === 0 && channels[5].csr === 5, channels[5].csr);
check('stops at the level that means off', hold(2, 1) === 0 && level(10) === 1 && hold(0) === 0 && level(2) === 0 && String(measure(3, 1)) === '1000,600');
check('GP3 can change its period now', set(1, 2000, 600) === 0 && String(measure(3, 1)) === '2000,600');
check('leaves the pins', PINS.every((pin, i) => request(i, 0) === 0 && level(pin) === 'free' && ((pico.mcu.gpio[pin].padValue >> 2) & 3) === 1 && command(0x10, pin, 0) === 0));
finish();
