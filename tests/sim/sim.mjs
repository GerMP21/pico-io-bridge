// SPDX-License-Identifier: CC0-1.0
import fs from 'node:fs';
import { Simulator, USBCDC } from 'rp2040js';
import { bootromB1 } from './bootrom.mjs';

export class Pico {
  // Several machine steps for each clock cycle, or less than one
  stepsPerCycle = 1;
  #steps = 0;

  constructor(path, hz) {
    this.sim = new Simulator();
    this.mcu = this.sim.rp2040;
    this.nanos = 1e9 / hz;
    this.mcu.logger = { debug() {}, info() {}, warn() {}, error: (...text) => console.log('  simulator:', ...text) };
    this.mcu.loadBootrom(bootromB1);
    const uf2 = fs.readFileSync(path);
    for (let block = 0; block < uf2.length; block += 512) {
      const data = uf2.subarray(block + 32, block + 32 + uf2.readUInt32LE(block + 16));
      this.mcu.flash.set(data, uf2.readUInt32LE(block + 12) - 0x10000000);
    }
    this.mcu.core.PC = 0x10000000;
    // The simulator runs the PIO by itself, without relation to the clock. Here it goes with it.
    this.pio = this.mcu.pio[0];
    this.pio.run = () => {};

    this.received = [];
    this.cdc = new USBCDC(this.mcu.usbCtrl);
    this.connected = false;
    this.cdc.onDeviceConnected = () => { this.connected = true; };
    this.cdc.onSerialData = (data) => this.received.push(...data);
  }

  // Runs until the condition is true, or some milliseconds of the simulated clock
  run(ms, condition = () => false) {
    const { sim, mcu: { core }, pio } = this;
    const end = sim.clock.nanos + ms * 1e6;
    while (!condition() && sim.clock.nanos < end) {
      for (let i = 0; i < 500; i++) {
        const cycles = core.waiting ? 20 : core.executeInstruction();
        for (let cycle = 0; cycle < cycles; cycle++) {
          sim.clock.tick(this.nanos);
          if (!pio.stopped) {
            for (this.#steps += this.stepsPerCycle; this.#steps >= 1; this.#steps--) pio.step();
          }
        }
      }
    }
    return condition();
  }

  send(...bytes) {
    for (const byte of bytes) this.cdc.sendSerialByte(byte);
  }
}
