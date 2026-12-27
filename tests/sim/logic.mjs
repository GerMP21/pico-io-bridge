// SPDX-License-Identifier: CC0-1.0
// The compiled logic analyzer, with its PIO and DMA
import { pico, pins, machine, capture } from './logic-pins.mjs';
import { check, finish } from './sim.mjs';

pico.send(0, 0, 0, 0, 0, 2);
pico.run(5);
check('identifier', Buffer.from(pico.received).toString() === '1ALS', pico.received);

for (const [name, flags, bytes, shift] of [['GP0 to GP7', 0x38, 1, 0], ['GP8 to GP15', 0x34, 1, 8], ['GP0 to GP15', 0x30, 2, 0]]) {
  for (const [divider, samples] of [[1, 1024], [100, 1024], [65536, 64], [2097152, 64], [1, 20000]]) {
    pico.stepsPerCycle = divider === 1 ? 1 : 0.1;
    // GP8 to GP15 change soon after this value
    pins.n = 0x12f0;
    const got = capture(flags, divider, samples, bytes, 200);
    const mask = bytes === 2 ? 0xffff : 0xff;
    // The machine can start a few steps after the counter
    const right = got.length === samples && [0, 1, 2, 3].some((late) =>
      got.every((value, i) => value === (((0x12f0 + late + i) >> shift) & mask)));
    check(`${name}, divider ${divider}, ${samples} samples`, right, `${got.length} received: ${got.slice(0, 20)}`);
    const cycles = divider > 65536 ? 32 : 1;
    const register = (machine.clockDivInt || 65536) + machine.clockDivFrac / 256;
    check('  clock', register * cycles === divider, register);
  }
}

// The samples arrive faster than the DMA can move them
pico.stepsPerCycle = 40;
check('samples were lost, so none arrives', capture(0x38, 1, 4096, 1, 5).length === 0);
pico.stepsPerCycle = 1;
check('works after that', capture(0x38, 1, 1024, 1, 50).length === 1024);
check('refuses compression', capture(0x138, 1, 1024, 1, 5).length === 0);
check('refuses a rate that is too low', capture(0x38, 2097153, 1024, 1, 5).length === 0);
check('works after that', capture(0x38, 1, 1024, 1, 50).length === 1024);

// The other functions of the board work while it captures, and don't change the samples
pico.stepsPerCycle = 0.1;
pins.n = 0;
const answers = [];
const watched = capture(0x30, 100, 20000, 2, 300, () => {
  answers.push(pico.dln2(3, 0x301, [0]).result);                          // I2C, enabled
  for (let i = 0; i < 5; i++) {
    answers.push(pico.dln2(3, 0x341, [0, 0x50, 1, 0x80]).data[0]);        // nobody answers
    answers.push(pico.dln2(5, 0x640, [0, 0]).result);                     // ADC
  }
  answers.push(machine.enabled && pins.n < 20000);
});
check('other buses during a capture', String(answers) === `0,${'1,0,'.repeat(5)}true`, answers);
check('  and the capture', watched.length === 20000 && watched.every((value, i) => value === ((watched[0] + i) & 0xffff)), watched.length);

finish();
