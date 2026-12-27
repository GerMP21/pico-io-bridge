// SPDX-License-Identifier: CC0-1.0
/*
 * The 1-Wire commands of the compiled firmware, against simulated devices that are as fast or as slow as the
 * datasheet of the DS18B20 allows. It also checks that every pulse has a length that they accept.
 */
import { Pico, check, finish } from './sim.mjs';

const HZ = 100e6, US = HZ / 1e6, PIN = 11;
const pico = new Pico(process.argv[2], HZ);
const gpio = pico.mcu.gpio[PIN];

export function crc8(bytes) {
  let crc = 0;
  for (const byte of bytes) {
    for (let i = 0, value = byte ^ crc; i < 8; i++) value = value & 1 ? (value >> 1) ^ 0x8c : value >> 1, crc = value;
  }
  return crc;
}

class Device {
  low = 0;                                              // until that cycle
  events = [];
  // The microseconds from the start of a bit until it reads it, and that it holds a 0. When its answer to a
  // reset starts, and for how long.
  constructor(number, { reads, holds, presence, answers }) {
    this.times = { reads, holds, presence, answers };
    this.number = [...number, crc8(number)];
    this.memory = [0x91, 0x01, 0x4b, 0x46, 0x7f, 0xff, 0x0f, 0x10];
    this.memory.push(crc8(this.memory));
    this.converted = 0;
  }

  // Gives the bits that it sends, or undefined to receive one
  *talk() {
    const receive = function* () { let byte = 0; for (let i = 0; i < 8; i++) byte |= (yield) << i; return byte; };
    const bit = (bytes, i) => (bytes[i >> 3] >> (i & 7)) & 1;
    const command = yield* receive();
    if (command === 0xf0) {
      for (let i = 0; i < 64; i++) {
        yield bit(this.number, i);
        yield 1 - bit(this.number, i);
        if ((yield) !== bit(this.number, i)) return;
      }
      return;
    }
    if (command === 0x33) { for (let i = 0; i < 64; i++) yield bit(this.number, i); return; }
    if (command === 0x55) { for (let i = 0; i < 64; i++) if ((yield) !== bit(this.number, i)) return; }
    else if (command !== 0xcc) return;
    const action = yield* receive();
    if (action === 0x44) this.converted++;
    if (action === 0xbe) for (let i = 0; i < 72; i++) yield bit(this.memory, i);
  }

  falls(now) {
    if (!this.waits) return;
    if (this.waits.value === 0) this.low = now + this.times.holds * US;
    this.reads = now + this.times.reads * US;
  }
  rises(now, length) {
    if (length < 480 * US) return;
    this.reads = undefined;
    this.answer = now + this.times.presence * US;
    this.talking = this.talk();
    this.waits = this.talking.next();
  }
  tick(now, level) {
    if (this.answer !== undefined && now >= this.answer) {
      this.low = now + this.times.answers * US;
      this.answer = undefined;
    }
    if (this.reads !== undefined && now >= this.reads) {
      this.reads = undefined;
      this.waits = this.talking.next(level);
      if (this.waits.done) this.waits = undefined;
    }
  }
}

let devices = [], holds = false, was = true, since = 0, pulses = [];
pico.onCycle = () => {
  const now = pico.cycle, pulls = gpio.outputEnable && !gpio.outputValue;
  if (gpio.outputEnable && gpio.outputValue) check('never drives the line high', false);
  if (pulls === was) {
    if (pulls) { pulses.push({ high: (now - since) / US }); for (const device of devices) device.falls(now); }
    else { pulses.push({ low: (now - since) / US }); for (const device of devices) device.rises(now, now - since); }
    since = now;
    was = !pulls;
  }
  const level = !pulls && !holds && devices.every((device) => now >= device.low);
  gpio.setInputValue(level);
  for (const device of devices) device.tick(now, Number(level));
};

const command = (id, ...data) => pico.dln2(2, 0x100 | id, data);
const enable = (on) => command(0x50, on).result;
const reset = () => command(0x51).data[0];
const transfer = (...bytes) => command(0x52, (bytes.length * 8) & 255, (bytes.length * 8) >> 8, ...bytes).data;
const same = (a, b) => a.length === b.length && a.every((value, i) => value === b[i]);
function search(type = 0xf0) {
  const all = [];
  let branch = 64, number = Array(8).fill(0);
  for (;;) {
    const { result, data } = command(0x53, type, branch, ...number);
    if (result || data[0]) return { all, error: result || data[0] };
    [branch, number] = [data[1], data.slice(2)];
    all.push(number);
    if (branch === 0xff) return { all };
  }
}

check('connects', pico.run(3000, () => pico.connected));
pico.run(5);
check('nothing without turning it on', command(0x51).result !== 0 && command(0x53, 0xf0, 64, ...Array(8).fill(0)).result !== 0);
check('GP11 is free', command(0x10, PIN, 0).result === 0);
check('  and refused while GPIO has it', enable(1) !== 0);
command(0x11, PIN, 0);
pulses = [];
check('turns on', enable(1) === 0);
pico.run(5);
check('  without a pulse', pulses.length === 0, JSON.stringify(pulses));
check('  and GPIO can\'t have it', command(0x10, PIN, 0).result !== 0);
check('nobody', reset() === 1 && search().error === 1);
holds = true;
check('something holds the line', reset() === 2 && search().error === 2);
holds = false;

const fast = { reads: 15, holds: 15.1, presence: 15, answers: 60 }, slow = { reads: 60, holds: 60, presence: 60, answers: 240 };
const numbers = [[0x28, 1, 2, 3, 4, 5, 6], [0x28, 1, 2, 3, 4, 5, 7], [0x28, 0xff, 0x64, 1, 0, 0x80, 0], [0x10, 9, 9, 9, 9, 9, 9], [0x28, 1, 2, 3, 0x84, 5, 6]];
for (const [name, times] of [['fast', [fast]], ['slow', [slow]], ['mixed', [fast, slow]]]) {
  devices = [new Device(numbers[0], times[0])];
  pulses = [];
  check(`${name}: somebody`, reset() === 0);
  check('  reads its number', same(transfer(0x33, ...Array(8).fill(0xff)).slice(1), devices[0].number));
  reset();
  check('  reads its memory', same(transfer(0xcc, 0xbe, ...Array(9).fill(0xff)).slice(2), devices[0].memory));
  check('  finds it alone', JSON.stringify(search()) === JSON.stringify({ all: [devices[0].number] }));

  devices = numbers.map((number, i) => new Device(number, times[i % times.length]));
  const { all, error } = search();
  check('  finds the five', !error && all.length === 5 && devices.every(({ number }) => all.some((found) => same(found, number))), JSON.stringify({ all, error }));
  reset();
  transfer(0x55, ...devices[2].number, 0x44);
  pico.run(1);                                          // the slowest one reads the last bit after the answer
  check('  talks to one', same(devices.map(({ converted }) => converted), [0, 0, 1, 0, 0]));

  const lows = pulses.filter(({ low }) => low).map(({ low }) => low), highs = pulses.slice(1).filter(({ high }) => high).map(({ high }) => high);
  const wrong = lows.filter((low) => !((low >= 1 && low < 15) || (low >= 60 && low <= 120) || (low >= 480 && low < 960)));
  check('  every pulse is right', lows.length > 1000 && !wrong.length && Math.min(...highs) >= 1, JSON.stringify([wrong.slice(0, 5), Math.min(...highs)]));
}
check('no device in alarm', search(0xec).error === 3);

// The longest one, and the rest of the board meanwhile
const long = Array.from({ length: 64 }, (_, i) => (i * 37) & 255);
devices = [];
check('64 bytes', same(transfer(...long), long));
check('65 bytes are refused', command(0x52, 8, 2, ...long, 0).result !== 0);
check('no bits are refused', command(0x52, 0, 0, 0).result !== 0);
check('one bit', command(0x52, 1, 0, 1).data[0] === 1 && command(0x52, 1, 0, 0).data[0] === 0);
const start = pico.cycle;
pico.from[9].length = 0;
pico.to[9].push(...[8 + 66, 0, 0x52, 1, 5, 0, 2, 0, 0, 2, ...long]);
const loops = pico.dln2(2, 0x142, []);
check('GPIO answers meanwhile', loops.result === 0 && (pico.cycle - start) / US < 3000, (pico.cycle - start) / US);
pico.run(60);

check('turns off', enable(0) === 0 && command(0x10, PIN, 0).result === 0);
pulses = [];
pico.run(2);
check('  without a pulse', pulses.length === 0);
finish();
