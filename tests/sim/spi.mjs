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
finish();
