// SPDX-License-Identifier: CC0-1.0
import fs from 'node:fs';
import { Simulator, USBCDC } from 'rp2040js';
import { bootromB1 } from './bootrom.mjs';

let failures = 0;
export function check(name, right, detail = '') {
  if (!right) failures++;
  console.log(' ', name, right ? 'ok' : `FAILED ${detail}`);
}
export function finish() {
  console.log(failures ? `${failures} failures` : 'all passed');
  process.exit(failures ? 1 : 0);
}

// Of the interface of dln2
const DLN2_ENDPOINT = 9;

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

    this.toDln2 = [];
    this.fromDln2 = [];
    const { usbCtrl } = this.mcu, { onEndpointRead, onEndpointWrite } = usbCtrl;
    // The simulator delivers the second one of two buffers first
    const alarm = usbCtrl.endpointWriteAlarms[DLN2_ENDPOINT];
    alarm.schedule = (buffer) => { alarm.buffers.unshift(buffer); alarm.alarm.schedule(0); };
    usbCtrl.onEndpointRead = (endpoint, size) => {
      if (endpoint !== DLN2_ENDPOINT) return onEndpointRead(endpoint, size);
      this.room = size;
      this.#sendToDln2();
    };
    usbCtrl.onEndpointWrite = (endpoint, data) => {
      if (endpoint === DLN2_ENDPOINT) this.fromDln2.push(...data);
      else onEndpointWrite(endpoint, data);
    };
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

  // When the firmware has room and there is something to send
  #sendToDln2() {
    if (!this.room || !this.toDln2.length) return;
    const data = this.toDln2.splice(0, this.room);
    this.room = 0;
    this.mcu.usbCtrl.endpointReadDone(DLN2_ENDPOINT, Uint8Array.from(data));
  }

  // A command of the DLN2 protocol. The response has its result and its data.
  dln2(handle, id, data) {
    const size = 8 + data.length;
    this.fromDln2 = [];
    this.toDln2 = [size & 255, size >> 8, id & 255, id >> 8, 1, 0, handle, 0, ...data];
    this.#sendToDln2();
    const got = () => this.fromDln2, number = (at) => got()[at] | (got()[at + 1] << 8);
    if (!this.run(400, () => got().length >= 10 && got().length >= number(0))) return { result: 'no answer', data: [] };
    return { result: number(8), data: got().slice(10, number(0)) };
  }

  send(...bytes) {
    for (const byte of bytes) this.cdc.sendSerialByte(byte);
  }
}
