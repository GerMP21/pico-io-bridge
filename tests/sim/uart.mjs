// SPDX-License-Identifier: CC0-1.0
/*
 * The serial ports made with the PIO, in the compiled firmware. Another UART, written here, reads what they
 * send and sends what they receive, with the times of its own clock.
 */
import { Pico, check, finish } from './sim.mjs';

const HZ = 100e6;
const pico = new Pico(process.argv[2], HZ);
const PINS = [[12, 13], [14, 15]];              // TX and RX
const PARITIES = ['N', 'O', 'E'];
const SET_LINE_CODING = 0x20, SET_CONTROL_LINE_STATE = 0x22, SEND_BREAK = 0x23;
const same = (a, b) => a.length === b.length && a.every((value, i) => value === b[i]);
const odd = (value) => { let bits = 0; for (; value; value >>= 1) bits += value & 1; return bits & 1; };
const parityBit = (value, parity) => parity === 'N' ? [] : [odd(value) ^ (parity === 'O' ? 1 : 0)];

// Each change of the TX pins, with its cycle, and each change that the RX pins will have
const changes = [[], []], coming = [[], []], levels = [1, 1];
const watchedPin = (port) => { const pin = pico.mcu.gpio[PINS[port][0]]; return pin.outputEnable && !pin.outputValue ? 0 : 1; };
pico.onCycle = () => {
  for (const port of [0, 1]) {
    const level = watchedPin(port);
    if (level !== levels[port]) changes[port].push([pico.cycle, levels[port] = level]);
    while (coming[port].length && coming[port][0][0] <= pico.cycle)
      pico.mcu.gpio[PINS[port][1]].setInputValue(Boolean(coming[port].shift()[1]));
  }
};
for (const [, rx] of PINS) pico.mcu.gpio[rx].setInputValue(true);

const notifications = [[], []];
pico.onNotification = (endpoint, data) => notifications[endpoint === 5 ? 0 : 1].push(data[8]);

function open(port, baud, format) {
  const [bits, parity, stop] = format;
  pico.request(port, SET_LINE_CODING, 0,
    [baud & 255, (baud >> 8) & 255, (baud >> 16) & 255, 0, stop === '2' ? 2 : 0, PARITIES.indexOf(parity), Number(bits)]);
  pico.request(port, SET_CONTROL_LINE_STATE, 3);
}

// Reads the bytes in the changes of the pin. Every edge must be where a perfect clock would put it.
function decode(port, baud, [dataBits, parity, stop]) {
  const bit = HZ / baud, bytes = [], list = changes[port];
  const count = 1 + Number(dataBits) + (parity === 'N' ? 0 : 1);
  let worst = 0, end = 0, gap = 0;
  const levelAt = (cycle) => list.reduce((level, [when, now]) => (when <= cycle ? now : level), 1);
  for (let i = 0; i < list.length; ) {
    const [start] = list[i];
    if (start < end - bit / 4) return { error: `a start inside of a byte, ${bytes.length}` };
    if (bytes.length) gap = Math.max(gap, start - end);
    const values = [];
    for (let n = 0; n < count + Number(stop); n++) values.push(levelAt(start + (n + 0.5) * bit));
    end = start + (count + Number(stop)) * bit;
    for (; i < list.length && list[i][0] < end - bit / 2; i++) {
      const place = (list[i][0] - start) / bit;
      worst = Math.max(worst, Math.abs(place - Math.round(place)));
    }
    const value = values.slice(1, 1 + Number(dataBits)).reduce((sum, level, n) => sum | (level << n), 0);
    if (values[0] || values.slice(count).includes(0)) return { error: 'start or stop' };
    if (!same(values.slice(1 + Number(dataBits), count), parityBit(value, parity))) return { error: 'parity' };
    bytes.push(value);
  }
  return { bytes, worst, gap: gap / bit };
}

// The bytes go to the RX pin one after another. Returns when the last one ends.
function circuitSends(port, baud, [dataBits, parity, stop], bytes, spoil = (levels) => levels) {
  const bit = HZ / baud;
  let at = pico.cycle + bit;
  for (const byte of bytes) {
    const bits = [0, ...Array.from({ length: Number(dataBits) }, (_, i) => (byte >> i) & 1), ...parityBit(byte, parity), ...(stop === '2' ? [1, 1] : [1])];
    for (const level of spoil(bits, byte)) { coming[port].push([at, level]); at += bit; }
  }
  coming[port].push([at, 1]);
  return (at - pico.cycle) / HZ * 1000 + 3;
}

const mask = (format) => (1 << Number(format[0])) - 1;
const everyByte = Array.from({ length: 256 }, (_, i) => (i * 167 + 85) & 255);

check('connects', pico.run(3000, () => pico.connected));
pico.run(5);
check('the pins are free until the ports are opened', PINS.flat().every((pin) => (pico.mcu.gpio[pin].functionSelect & 31) === 31));

for (const [baud, format, length] of [[115200, '8N1', 256], [115200, '8E1', 64], [115200, '8O2', 64], [57600, '7E1', 40],
  [250000, '5N2', 64], [1000000, '8N1', 256], [921600, '8E1', 256], [300, '7O1', 3]]) {
  const data = everyByte.slice(0, length).map((byte) => byte & mask(format));
  for (const port of [0, 1]) { open(port, baud, format); changes[port] = []; pico.receivedFrom(port); notifications[port] = []; }
  // The two ports at the same time, in both directions, and with other bytes
  const other = data.map((byte) => byte ^ mask(format));
  pico.sendTo(0, data);
  pico.sendTo(1, other);
  const ms = Math.max(circuitSends(0, baud, format, other), circuitSends(1, baud, format, data));
  pico.run(ms * 1.1 + 1);
  for (const [port, sent, arrives] of [[0, data, other], [1, other, data]]) {
    const { bytes = [], worst, gap, error } = decode(port, baud, format);
    check(`port ${port}, ${baud} ${format}, sends`, !error && same(bytes, sent) && worst < 0.07, error ?? `${bytes.length} bytes, edges ${worst}, gaps ${gap}`);
    const received = pico.receivedFrom(port);
    check('  receives', same(received, arrives) && !notifications[port].length, `${received.length}, ${notifications[port]}`);
  }
}

// The clock of the other side is never the same
for (const wrong of [0.97, 1.03]) {
  open(0, 115200, '8N1');
  pico.receivedFrom(0);
  pico.run(circuitSends(0, 115200 * wrong, '8N1', everyByte));
  check(`receives from a clock at ${wrong}`, same(pico.receivedFrom(0), everyByte) && !notifications[0].length);
}

// Errors: bits of the state of the port, one message for each error of the same kind
function errors(name, format, spoil, bytes, expectedBytes, expected) {
  open(0, 115200, format);
  pico.receivedFrom(0);
  notifications[0] = [];
  pico.run(circuitSends(0, 115200, format, bytes, spoil));
  const received = pico.receivedFrom(0);
  check(name, same(received, expectedBytes) && same(notifications[0], expected), `${received}; ${notifications[0]}`);
}
errors('a framing error', '8N1', (bits, byte) => byte === 0x55 ? [...bits.slice(0, 9), 0, 1] : bits, [0x41, 0x55, 0x42], [0x41, 0x55, 0x42], [0x10]);
errors('a parity error', '8E1', (bits, byte) => byte === 0x55 ? [...bits.slice(0, 9), 1, 1] : bits, [0x41, 0x55, 0x42], [0x41, 0x55, 0x42], [0x20]);
errors('a break is only one', '8N1', (bits, byte) => byte === 0 ? [...Array(50).fill(0), 1, 1] : bits, [0x41, 0, 0x42], [0x41, 0x42], [0x04]);
errors('noise', '8N1', (bits, byte) => byte === 0 ? [1, 1] : bits, [0x41, 0, 0x42], [0x41, 0x42], []);
coming[0].push([pico.cycle + 10, 0], [pico.cycle + 200, 1]);
pico.run(1);
check('  a fifth of a bit is not a byte', !pico.receivedFrom(0).length && !notifications[0].length);

// The computer doesn't read, so the queues fill. What was lost is told, and the rest is in order.
const { usbCtrl } = pico.mcu, many = Array.from({ length: 3000 }, (_, i) => (i * 7) & 255);
open(1, 1000000, '8N1');
pico.run(2);
pico.receivedFrom(1);
notifications[1] = [];
const alarm = usbCtrl.endpointWriteAlarms[8], { schedule } = alarm, held = [];
alarm.schedule = (buffer) => { held.push(buffer); };
const { indicateBufferReady } = usbCtrl;
usbCtrl.indicateBufferReady = (endpoint, out) => { if (endpoint === 8 && !out) held.push('ready'); else indicateBufferReady.call(usbCtrl, endpoint, out); };
pico.run(circuitSends(1, 1000000, '8N1', many));
usbCtrl.indicateBufferReady = indicateBufferReady;
alarm.schedule = schedule;
for (const item of held) if (item !== 'ready') pico.from[8].push(...item);
if (held.includes('ready')) usbCtrl.indicateBufferReady(8, false);
pico.run(5);
pico.run(circuitSends(1, 1000000, '8N1', [1, 2, 3]) + 5);
const kept = pico.receivedFrom(1), good = kept.slice(0, -3);
check('an overrun', good.length >= 1500 && good.length < 3000 && same(good, many.slice(0, good.length)) && same(kept.slice(-3), [1, 2, 3]) &&
  same(notifications[1], [0x40]), `${kept.length}, ${kept.slice(-6)}; ${notifications[1]}`);

// A break waits for what is being sent
open(0, 9600, '8N1');
changes[0] = [];
pico.sendTo(0, [0x55, 0xaa]);
pico.run(0.3);
pico.request(0, SEND_BREAK, 0xffff);
pico.run(5);
pico.request(0, SEND_BREAK, 0);
pico.run(1);
const last = changes[0].slice(-2), broken = (last[1][0] - last[0][0]) / HZ * 1000;
changes[0] = changes[0].slice(0, -2);
check('sends a break', last[0][1] === 0 && broken > 3.5 && broken < 6.5 && same(decode(0, 9600, '8N1').bytes ?? [], [0x55, 0xaa]), broken);
changes[0] = [];
pico.sendTo(0, [0x31]);
pico.run(2);
check('  sends after it', same(decode(0, 9600, '8N1').bytes ?? [], [0x31]));

// Repeating the same settings doesn't cut a byte
changes[0] = [];
pico.sendTo(0, [0x31, 0x32]);
pico.run(0.5);
open(0, 9600, '8N1');
pico.run(3);
check('the same settings again', same(decode(0, 9600, '8N1').bytes ?? [], [0x31, 0x32]));

// GPIO can't take the pins of an open port
check('the pins are taken', pico.dln2(2, 0x110, [12, 0]).result !== 0 && pico.dln2(2, 0x110, [11, 0]).result === 0);

finish();
