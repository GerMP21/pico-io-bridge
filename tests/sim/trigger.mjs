// SPDX-License-Identifier: CC0-1.0
// The triggers of the compiled logic analyzer
import { pico, pins, machine, capture } from './logic-pins.mjs';
import { check, finish } from './sim.mjs';

// Triggers. The buffer goes round while it waits, and the samples say which ones they are.
const long = (command, value) => [command, value & 255, (value >> 8) & 255, (value >> 16) & 255, value >>> 24];
function arm(...stages) {
  pico.send(0);
  for (const [i, [mask, value]] of stages.entries()) {
    pico.send(...long(0xc0 + 4 * i, mask), ...long(0xc1 + 4 * i, value), ...long(0xc2 + 4 * i, (i << 16) | (i === stages.length - 1 ? 1 << 27 : 0)));
  }
}
let idle = 0;
const execute = pico.mcu.core.executeInstruction.bind(pico.mcu.core);
pico.mcu.core.executeInstruction = () => { const cycles = execute(); if (pico.mcu.core.IPSR === 15) idle -= cycles; return cycles; };
// `from` is the counter when it starts, and `at` when the trigger has to be
for (const [name, flags, divider, samples, after, from, stages, at] of [
  ['the first sample', 0x30, 100, 1024, 1024, 0, [[0x8000, 0]], undefined],
  ['a value, with 16 channels', 0x30, 10, 1024, 1024, 0, [[0xffff, 0x1235]], 0x1235],
  ['half before it', 0x30, 10, 1024, 512, 0, [[0xffff, 0x2002]], 0x2002],
  ['nearly all before it', 0x30, 10, 1024, 4, 0, [[0xffff, 0x2003]], 0x2003],
  ['two stages', 0x30, 10, 1024, 512, 0, [[0xffff, 0x3000], [0x00ff, 0x0042]], 0x3042],
  ['four stages, one after the other', 0x30, 10, 512, 256, 0, [[0xffff, 0x1000], [0xffff, 0x1001], [0xffff, 0x1002], [0xffff, 0x1003]], 0x1003],
  ['after more than a turn', 0x30, 10, 4096, 2048, 0x100, [[0xffff, 0x00f0], [0xffff, 0x00ef], [0xffff, 0x8000]], 0x8000],
  ['the longest one', 0x30, 10, 110880, 55440, 0, [[0xffff, 0xf001]], 0xf001],
  ['8 channels at the highest rate', 0x38, 5, 1024, 512, 0, [[0xff, 0xff]], undefined],
  ['the highest 8 channels', 0x34, 10, 1024, 512, 0, [[0xff00, 0x5500]], 0x5500],
]) {
  pico.stepsPerCycle = 1 / divider;
  arm(...stages);
  pins.n = from;
  const got = capture(flags, divider, samples, flags === 0x30 ? 2 : 1, 60 + samples / 100, () => {}, after);
  const index = after < samples ? samples - after - 1 : 0, mask = flags === 0x30 ? 0xffff : 0xff, shift = flags === 0x34 ? 8 : 0;
  const start = at === undefined ? got[0] : at - index;
  check(`trigger: ${name}`, got.length === samples && (flags === 0x34
    ? got[index] === 0x55 && got[index - 1] === 0x54
    : got.every((value, i) => value === (((start + i) >> shift) & mask))) &&
    stages.at(-1).reduce((wanted, value) => wanted && value !== undefined, true) &&
    ((got[index] << shift) & stages.at(-1)[0]) === stages.at(-1)[1], `${got.length}: ${got.slice(0, 5)}, ${got[index]}`);
}
pico.stepsPerCycle = 0.1;
arm([0xffff, 7], [0xffff, 6], [0xffff, 5], [0xffff, 4]);
idle = 0;
const cycle = pico.cycle;
check('a trigger that hasn\'t come', capture(0x30, 10, 1024, 2, 20).length === 0 && machine.enabled);
check('  leaves time for the rest', -idle / (pico.cycle - cycle) < 0.6, -idle / (pico.cycle - cycle));
check('  and the rest works', pico.dln2(5, 0x640, [0, 0]).result === 0);
pico.send(0);
pico.run(1);
check('  and stops when it is asked', !machine.enabled);
pico.stepsPerCycle = 1 / 9;
arm([1, 1]);
check('refuses a trigger that is too fast', capture(0x30, 9, 1024, 2, 5).length === 0);
arm([0x100, 0x100]);
check('refuses a trigger in a channel that isn\'t captured', capture(0x38, 100, 1024, 1, 5).length === 0);
// The state machine is faster than the DMA
pico.stepsPerCycle = 30;
arm([0xffff, 0x7000]);
check('samples were lost, so none arrives', capture(0x30, 10, 4096, 2, 10).length === 0);
pico.stepsPerCycle = 1;
pico.send(0);
check('works after that', capture(0x38, 1, 1024, 1, 50).length === 1024);

finish();
