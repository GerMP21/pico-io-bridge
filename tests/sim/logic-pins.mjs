// SPDX-License-Identifier: CC0-1.0
/*
 * For the checks of the logic analyzer. The pins GP0 to GP15 are a counter that advances with each sample, so
 * that a lost, repeated or moved sample is seen. The simulator ignores the divider of the clock of the PIO, so
 * only its register is checked.
 */
import { Pico, check } from './sim.mjs';

export const pico = new Pico(process.argv[2], 100e6);
// The counter
export const pins = { n: 0 };

export const machine = pico.pio.machines[0];
const step = machine.step.bind(machine);
machine.step = () => {
  if (!machine.enabled) return;
  for (let pin = 0; pin < 16; pin++) pico.mcu.gpio[pin].setInputValue(Boolean((pins.n >> pin) & 1));
  step();
  pins.n++;
};

export function capture(flags, divider, samples, bytes, ms, during = () => {}, after = samples) {
  const d = divider - 1, n = samples / 4 - 1;
  pico.received = [];
  pico.send(0x80, d & 255, (d >> 8) & 255, d >> 16, 0, 0x81, n & 255, n >> 8, (after / 4 - 1) & 255, (after / 4 - 1) >> 8, 0x82, flags & 255, flags >> 8, 0, 0, 1);
  during();
  pico.run(ms, () => pico.received.length >= samples * bytes);
  pico.run(1);
  const got = pico.received, all = [];
  // The last one arrives first
  for (let i = got.length - bytes; i >= 0; i -= bytes) all.push(bytes === 2 ? got[i] | (got[i + 1] << 8) : got[i]);
  return all;
}

check('connects', pico.run(3000, () => pico.connected));
pico.run(5);
