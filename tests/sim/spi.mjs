// SPDX-License-Identifier: CC0-1.0
// The chip selects of the compiled firmware, with the SPI of the simulated RP2040. MISO is MOSI inverted.
import { Pico, check, finish } from './sim.mjs';

const pico = new Pico(process.argv[2], 100e6);
const PINS = [17, 20, 21, 22];
const command = (id, ...data) => pico.dln2(4, 0x200 | id, data);
const gpio = (id, pin) => pico.dln2(2, 0x100 | id, [pin, 0]).result;
const state = (pin) => { const { outputEnable, outputValue } = pico.mcu.gpio[pin]; return outputEnable ? Number(outputValue) : 'free'; };
const states = () => PINS.map(state).join();
const same = (a, b) => a.length === b.length && a.every((value, i) => value === b[i]);

const spi = pico.mcu.spi[0];
let seen = [], changes = [], last;
spi.onTransmit = (byte) => { seen.push(states()); spi.completeTransmit(~byte & 255); };
pico.onCycle = () => { const now = states(); if (now !== last) changes.push(last = now); };

check('connects', pico.run(3000, () => pico.connected));
pico.run(5);
// While it is off nothing is sent, as in the real one, and the board must not wait for it
const { doTX } = spi;
spi.doTX = function () { if (this.control1 & 2) doTX.call(this); };
command(0x38, 0, 1);
check('refuses a transfer while it is off', command(0x1c, 0, 1, 0, 0, 5).result > 0 && command(0x44, 0).result === 0);
command(0x39, 0, 1);
// What spi-dln2 does
command(0x12, 0, 1);
check('four chip selects', command(0x44, 0).data[0] === 4);
check('starts', command(0x38, 0, 0x0f).result === 0 && command(0x11, 0).result === 0);
check('  and only takes the first one', states() === '1,free,free,free', states());

const select = (cs) => command(0x26, 0, ~(1 << cs) & 255).result;
const enable = (cs, on) => command(0x40, cs, on).result;
function transfer(stay = 0) {
  seen = [];
  const { result, data } = command(0x1a, 0, 3, 0, stay, 1, 2, 3);
  return result === 0 && same(data, [3, 0, 254, 253, 252]) ? seen : `error ${result}`;
}
const all = (value) => JSON.stringify(Array(3).fill(value));
check('the first one', select(0) === 0 && JSON.stringify(transfer()) === all('0,free,free,free'), JSON.stringify(seen));
check('the others are refused until then', select(1) !== 0 && select(4) !== 0);
check('GPIO can use them', gpio(0x10, 20) === 0);
check('  and then SPI can\'t', enable(1, 1) !== 0);
gpio(0x11, 20);

changes = [];
check('turns on two', enable(1, 1) === 0 && enable(3, 1) === 0);
check('  high from the start', changes.join(' ') === '1,1,free,free 1,1,free,1', changes.join(' '));
check('  and GPIO can\'t use them', gpio(0x10, 20) !== 0 && gpio(0x10, 22) !== 0 && gpio(0x10, 21) === 0);
gpio(0x11, 21);
check('the second one', select(1) === 0 && JSON.stringify(transfer()) === all('1,0,free,1'), JSON.stringify(seen));
check('the last one', select(3) === 0 && JSON.stringify(transfer(1)) === all('1,1,free,0'), JSON.stringify(seen));
check('  stays low when it is asked', states() === '1,1,free,0');
changes = [];
check('  until another one is selected', select(0) === 0 && states() === '1,1,free,1', states());
check('never two at once', !changes.some((change) => change.split(',').filter((value) => value === '0').length > 1));
select(3);
check('turns one off', enable(3, 0) === 0 && states() === '1,1,free,free');
check('  with a pull up', ((pico.mcu.gpio[22].padValue >> 2) & 3) === 2);
check('  and it can\'t transfer', transfer() !== seen && !seen.length);
check('there is no fifth one, and the first can\'t be turned off so', enable(4, 1) !== 0 && enable(0, 0) !== 0);
command(0x44, 0);
check('all are free when a driver starts', states() === '1,free,free,free', states());
select(0);
check('  and it works', JSON.stringify(transfer()) === all('0,free,free,free'));

// Half a clock from the chip select to the data, and from the data to the chip select, but at least 1 us
const frequency = (hz) => command(0x18, 0, hz & 255, (hz >> 8) & 255, (hz >> 16) & 255, hz >> 24);
check('the slowest clock', Buffer.from(command(0x45, 0).data).readUInt32LE() === 20000);
for (const hz of [1000, 20000, 100000, 1000000, 50000000]) {
  const real = Buffer.from(frequency(hz).data).readUInt32LE(), half = Math.max(1, 5e5 / real);
  const times = [];
  const now = () => pico.sim.clock.nanos / 1000;
  let low = false;
  pico.onCycle = () => { if ((state(17) === 0) !== low) { low = !low; times.push(now()); } };
  spi.onTransmit = (byte) => { times.push(now()); spi.completeTransmit(~byte & 255); };
  transfer();
  const before = times[1] - times[0], after = times.at(-1) - times.at(-2);
  check(`${hz} Hz isn't faster`, real <= Math.max(hz, 20000) && real > hz * 0.98, real);
  check(`${hz} Hz waits half a clock`, times.length === 5 && [before, after].every((us) => us >= half - 0.1 && us < half + 6), [real, before, after]);
}

// The clock and the mode are only changed with the peripheral off. The simulator doesn't reset it.
const ENABLED = 2, resets = pico.mcu.peripherals[0x4000c];
const reset = resets.writeUint32.bind(resets), write = spi.writeUint32.bind(spi);
resets.writeUint32 = (offset, value) => {
  if (offset === 0 && value & (1 << 16)) spi.control0 = spi.control1 = spi.clockDivisor = 0;
  reset(offset, value);
};
let writes = 0, wrong = 0;
spi.writeUint32 = (offset, value) => {
  if (offset === 0 || offset === 0x10) {
    writes++;
    if (spi.control1 & ENABLED) wrong++;
  }
  write(offset, value);
};
for (const [mode, hz] of [[0, 1000000], [3, 100000], [2, 20000], [1, 50000000]]) {
  command(0x12, 0, 1);
  frequency(hz);
  command(0x14, 0, mode);
  writes = wrong = 0;
  frequency(hz);
  command(0x11, 0);
  check(`mode ${mode} is set with the peripheral off`, writes > 0 && wrong === 0, [writes, wrong]);
  // The idle level of the clock is the bit 6, and the edge is the bit 7
  const idle = (spi.control0 >> 6) & 1, edge = (spi.control0 >> 7) & 1;
  check('  it is the right one', idle === mode >> 1 && edge === (mode & 1), [idle, edge]);
  check('  and then it is on', !!(spi.control1 & ENABLED) && Array.isArray(transfer()));
}
finish();
