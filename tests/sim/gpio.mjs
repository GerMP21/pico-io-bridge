// SPDX-License-Identifier: CC0-1.0
// The GPIO of the compiled firmware, with the interrupts of the simulated RP2040
import { Pico, check, finish } from './sim.mjs';

const HZ = 100e6, US = HZ / 1e6;
const pico = new Pico(process.argv[2], HZ);
const ENABLE = 0x10, DISABLE = 0x11, DIRECTION = 0x13, EVENTS = 0x1e, BIAS = 0x40, DEBOUNCE = 0x41, GET_ALL = 0x42, SET_ALL = 0x43;
const BOTH = 1, RISING = 2, FALLING = 3;
const le32 = (value) => [value & 255, (value >> 8) & 255, (value >> 16) & 255, value >>> 24];
const command = (id, ...data) => pico.dln2(2, 0x100 | id, data);
const line = (id, pin, ...data) => command(id, pin, 0, ...data).result;
const same = (a, b) => a.length === b.length && a.every((value, i) => value === b[i]);

let coming = [], watch = null;
pico.onCycle = () => {
  while (coming.length && coming[0][0] <= pico.cycle) {
    const [, pin, level] = coming.shift();
    pico.mcu.gpio[pin].setInputValue(Boolean(level));
  }
  watch?.();
};

// Changes the pin at those microseconds from now, starting with a rise, and returns the events: 1 rise, 0 fall
function edges(pin, times, ms = 3) {
  pico.from[9].length = 0;
  const now = pico.cycle + US;
  coming = times.map((us, i) => [now + us * US, pin, i % 2 ? 0 : 1]);
  pico.run((times.at(-1) ?? 0) / 1000 + ms);
  return parse();
}
function parse() {
  const all = pico.from[9], events = [];
  for (let at = 0; at < all.length; at += all[at] | (all[at + 1] << 8)) {
    const [, , id, high, , , , , , , lost, pin, , level] = all.slice(at, at + 14);
    if ((high << 8 | id) === 0x10f) events.push({ pin, level, lost });
  }
  return events;
}
const levels = (events) => events.map(({ level }) => level);
const times = (count, us) => Array.from({ length: count }, (_, i) => i * us);
const alternate = (count) => Array.from({ length: count }, (_, i) => (i + 1) % 2);

check('connects', pico.run(3000, () => pico.connected));
pico.run(5);

const pin = 20, gpio = pico.mcu.gpio[pin];
gpio.setInputValue(false);
check('takes a line', line(ENABLE, pin) === 0 && line(ENABLE, 24) !== 0);
const pulls = () => (gpio.padValue >> 2) & 3;           // 1 down, 2 up
check('pull down by default', pulls() === 1, pulls());
for (const [bias, expected] of [[1, 2], [0, 0], [2, 1], [1, 2]]) check(`  bias ${bias}`, line(BIAS, pin, bias) === 0 && pulls() === expected, pulls());
check('  refuses others', line(BIAS, pin, 3) !== 0 && line(BIAS, 21, 1) !== 0);
line(DISABLE, pin);
check('  back to the pull down when it is free', pulls() === 1, pulls());

for (const [type, name, pick] of [[BOTH, 'both edges', () => true], [RISING, 'rising', (level) => level], [FALLING, 'falling', (level) => !level]]) {
  line(ENABLE, pin);
  check(`${name}`, line(EVENTS, pin, type, 0, 0) === 0);
  for (const [count, us] of [[6, 1000], [200, 20], [1000, 10]]) {
    const got = edges(pin, times(count, us), 30), expected = alternate(count).filter(pick);
    check(`  ${count} edges, one each ${us} µs`, same(levels(got), expected) && !got.some(({ lost }) => lost), `${got.length} of ${expected.length}`);
  }
  const short = edges(pin, [0, 0.1]);
  check('  a pulse of 0.1 µs', same(levels(short), [1, 0].filter(pick)), levels(short));
  line(DISABLE, pin);
}

line(ENABLE, pin);
line(EVENTS, pin, BOTH, 0, 0);
const { usbCtrl } = pico.mcu, { indicateBufferReady } = usbCtrl, alarm = usbCtrl.endpointWriteAlarms[9], { schedule } = alarm;
// What happens while the computer doesn't read
function withoutReading(action) {
  const held = [];
  let ready = false;
  alarm.schedule = (buffer) => { held.unshift(buffer); };
  usbCtrl.indicateBufferReady = (endpoint, out) => { if (endpoint === 9 && !out) ready = true; else indicateBufferReady.call(usbCtrl, endpoint, out); };
  action();
  alarm.schedule = schedule;
  usbCtrl.indicateBufferReady = indicateBufferReady;
  pico.from[9].push(...held.flatMap((buffer) => [...buffer]));
  if (ready) usbCtrl.indicateBufferReady(9, false);
  pico.run(100);
}
withoutReading(() => edges(pin, times(1300, 10)));
const early = parse(), after = edges(pin, [0, 100]);
check('too many: the first ones arrive', early.length >= 1024 && early.length < 1100 && same(levels(early), alternate(early.length)) && !early.some(({ lost }) => lost), early.length);
check('  and the next one says that some were lost', same(after.map(({ level, lost }) => [level, lost].join()), ['1,1', '0,0']), JSON.stringify(after));

withoutReading(() => { edges(pin, times(500, 10)); line(EVENTS, pin, 0, 0, 0); });
const left = parse().length;
check('  who stops listening leaves none for the next one', left > 0 && left < 40, left);
line(EVENTS, pin, BOTH, 0, 0);
check('    and the next one works', same(levels(edges(pin, [0, 100])), [1, 0]));

// Debouncing
check('debounces', line(DEBOUNCE, pin, ...le32(2000)) === 0);
check('  an edge', same(levels(edges(pin, [0], 5)), [1]));
check('  a pulse that is long enough', same(levels(edges(pin, [0, 2500], 5)), [0]));
check('  a short one is nothing', edges(pin, [0, 1000], 5).length === 0);
check('  nothing before its time', edges(pin, [0], 1.5).length === 0);
pico.run(2);
check('    and then it comes', same(levels(parse()), [1]));
gpio.setInputValue(false);
pico.run(5);
const bouncy = edges(pin, [0, 50, 100, 1900, 2000, 3500, 5000], 5);
check('  one change of many edges', same(levels(bouncy), [1]), levels(bouncy));
line(EVENTS, pin, 0, 0, 0);
line(EVENTS, pin, FALLING, 0, 0);
gpio.setInputValue(false);
pico.run(5);
check('  only falling', same(levels(edges(pin, [0, 3000, 6000, 6100], 5)), [0]));
line(DISABLE, pin);
gpio.setInputValue(false);
line(ENABLE, pin);
line(EVENTS, pin, BOTH, 0, 0);
check('  not for the next one who takes the line', edges(pin, [0, 100], 1).length === 2);
line(DISABLE, pin);

// Several at once. GP22 is not taken.
for (const each of [20, 21]) { line(ENABLE, each); line(DIRECTION, each, 1); }
const changes = [];
let before = 0;
watch = () => {
  const now = [20, 21, 22].reduce((sum, each) => sum | (pico.mcu.gpio[each].outputEnable && pico.mcu.gpio[each].outputValue ? 1 << each : 0), 0);
  if (now !== before) changes.push(before = now);
};
command(SET_ALL, ...le32(7 << 20), ...le32(7 << 20));
command(SET_ALL, ...le32(1 << 20), ...le32(0));
check('changes several lines at once', same(changes, [3 << 20, 2 << 20]), changes);
for (const each of [20, 21]) pico.mcu.gpio[each].setInputValue(each === 21);
const all = command(GET_ALL);
check('reads all of them', all.result === 0 && ((Buffer.from(all.data).readUInt32LE() >> 20) & 3) === 2, all.data);

// The computer restarts without a word, and the board keeps its power
watch = null;
for (const each of [20, 21, 22]) line(DISABLE, each);
line(ENABLE, 20);
line(EVENTS, 20, BOTH, 0, 0);
line(ENABLE, 6);
line(DIRECTION, 6, 1);
command(SET_ALL, ...le32(1 << 6), ...le32(1 << 6));
check('there are events, and an output', edges(20, times(10, 20)).length === 10 && pico.mcu.gpio[6].outputEnable && pico.mcu.gpio[6].outputValue);
check('connects again', pico.reconnect());
coming = [];
check('  and there are no events', edges(20, times(10, 20)).length === 0);
check('  and the output is off', !pico.mcu.gpio[6].outputEnable);
check('  and other functions can take the pins', pico.dln2(3, 0x301, [1]).result === 0 && pico.dln2(4, 0x240, [1, 1]).result === 0);
pico.dln2(3, 0x302, [1]);
pico.dln2(4, 0x240, [1, 0]);
pico.mcu.gpio[21].setInputValue(false);
check('  and GPIO works', line(ENABLE, 21) === 0 && line(EVENTS, 21, BOTH, 0, 0) === 0 && same(levels(edges(21, times(10, 20))), alternate(10)));

// The board always has something to send when the reset comes, and while there are no endpoints
let changes_at = 0, level = 0, connected = 0;
pico.onCycle = () => {
  if (pico.cycle < changes_at) return;
  changes_at = pico.cycle + period * US;
  pico.mcu.gpio[20].setInputValue(Boolean(level ^= 1));
};
let period = 20;
for (; period < 100; period += 7) {
  if (line(ENABLE, 20) !== 0 || line(EVENTS, 20, BOTH, 0, 0) !== 0) break;
  pico.run(1 + period / 100);
  if (!pico.from[9].length || !pico.reconnect()) break;
  connected++;
}
check('connects again with events all the time', connected === 12, connected);

finish();
