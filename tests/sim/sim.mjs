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
// The data of the serial ports made with the PIO, from the computer and to it, and their interfaces
const PORTS = [{ out: 5, in: 6, interface: 5 }, { out: 7, in: 8, interface: 7 }];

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
    // The first state machine is the logic analyzer, which the simulator can run without its delays.
    const [pio, other] = this.mcu.pio;
    this.pio = pio;
    pio.run = other.run = () => {};
    pio.step = () => { pio.machines[0].step(); pio.checkChangedPins(); };
    // The rest have the delays of their instructions and their dividers, which the simulator ignores
    this.timed = [{ pio, machines: pio.machines.slice(1) }, { pio: other, machines: other.machines }];
    this.cycle = 0;

    this.received = [];
    this.cdc = new USBCDC(this.mcu.usbCtrl);
    this.connected = false;
    this.cdc.onDeviceConnected = () => { this.connected = true; };
    this.cdc.onSerialData = (data) => this.received.push(...data);

    // What waits to be sent to each endpoint, the room in it, and what came from each one
    this.to = {};
    this.room = {};
    this.from = {};
    this.control = null;
    // What dln2() has received that wasn't the answer
    this.others = [];
    const { usbCtrl } = this.mcu, { onEndpointRead, onEndpointWrite } = usbCtrl;
    // The simulator delivers the second one of two buffers first
    for (const { out, in: from } of [{ out: DLN2_ENDPOINT, in: DLN2_ENDPOINT }, ...PORTS]) {
      const alarm = usbCtrl.endpointWriteAlarms[from];
      alarm.schedule = (buffer) => { alarm.buffers.unshift(buffer); alarm.alarm.schedule(0); };
      this.to[out] = [];
      this.from[from] = [];
    }
    usbCtrl.onEndpointRead = (endpoint, size) => {
      if (endpoint === 0 && this.control) {
        usbCtrl.endpointReadDone(0, Uint8Array.from(this.control));
        this.control = null;
      }
      if (!this.to[endpoint]) return onEndpointRead(endpoint, size);
      this.room[endpoint] = size;
      this.#sendTo(endpoint);
    };
    usbCtrl.onEndpointWrite = (endpoint, data) => {
      if (this.from[endpoint]) this.from[endpoint].push(...data);
      else if (PORTS.some((port) => port.out === endpoint)) this.onNotification?.(endpoint, data);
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
          this.cycle++;
          this.onCycle?.();
          for (const timed of this.timed) if (!timed.pio.stopped) this.#stepTimed(timed);
          if (pio.machines[0].enabled) {
            for (this.#steps += this.stepsPerCycle; this.#steps >= 1; this.#steps--) pio.step();
          }
        }
      }
    }
    return condition();
  }

  #stepTimed({ pio, machines }) {
    let changed = false;
    for (const machine of machines) {
      if (!machine.enabled) { machine.due = undefined; continue; }
      if (machine.due === undefined) { machine.due = this.cycle; machine.seen = machine.cycles; }
      if (machine.due > this.cycle) continue;
      machine.step();
      changed = true;
      const divider = (machine.clockDivInt || 65536) + machine.clockDivFrac / 256;
      machine.due += Math.max(machine.cycles - machine.seen, 1) * divider;
      machine.seen = machine.cycles;
    }
    if (changed) pio.checkChangedPins();
  }

  // The computer leaves and comes back, and the board keeps its power
  reconnect() {
    for (const each of Object.keys(this.to)) { this.to[each] = []; this.room[each] = 0; }
    for (const each of Object.keys(this.from)) this.from[each].length = 0;
    this.others = [];
    this.connected = false;
    Object.assign(this.cdc, { initialized: false, descriptorsSize: null, descriptors: [], pendingReadSize: null });
    this.mcu.usbCtrl.resetDevice();
    const again = this.run(3000, () => this.connected);
    this.run(5);
    return again;
  }

  // When the firmware has room and there is something to send
  #sendTo(endpoint) {
    if (!this.room[endpoint] || !this.to[endpoint].length) return;
    const data = this.to[endpoint].splice(0, this.room[endpoint]);
    this.room[endpoint] = 0;
    this.mcu.usbCtrl.endpointReadDone(endpoint, Uint8Array.from(data));
  }

  // A request of the class of the serial ports, for one of the PIO
  request(port, request, value, data = []) {
    this.control = data.length ? data : null;
    this.mcu.usbCtrl.sendSetupPacket(Uint8Array.from([0x21, request, value & 255, value >> 8, PORTS[port].interface, 0, data.length, 0]));
    this.run(1);
  }

  sendTo(port, bytes) {
    this.to[PORTS[port].out].push(...bytes);
    this.#sendTo(PORTS[port].out);
  }

  // What has arrived since the last time
  receivedFrom(port) {
    return this.from[PORTS[port].in].splice(0);
  }

  // A command of the DLN2 protocol. The response has its result and its data.
  dln2(handle, id, data) {
    const size = 8 + data.length;
    this.others.push(...this.from[DLN2_ENDPOINT].splice(0));
    this.to[DLN2_ENDPOINT] = [size & 255, size >> 8, id & 255, id >> 8, 1, 0, handle, 0, ...data];
    this.#sendTo(DLN2_ENDPOINT);
    const got = () => this.from[DLN2_ENDPOINT], number = (at) => got()[at] | (got()[at + 1] << 8);
    const arrives = () => got().length >= 10 && got().length >= number(0);
    for (;;) {
      if (!this.run(400, arrives)) return { result: 'no answer', data: [] };
      if (number(6) === handle) break;
      // An event, which has the number 0
      this.others.push(...got().splice(0, number(0)));
    }
    return { result: number(8), data: got().splice(0, number(0)).slice(10) };
  }

  send(...bytes) {
    for (const byte of bytes) this.cdc.sendSerialByte(byte);
  }
}
