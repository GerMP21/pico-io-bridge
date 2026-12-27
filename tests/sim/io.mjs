// SPDX-License-Identifier: CC0-1.0
/*
 * The commands of linux/pico-io in the compiled firmware, with the I2C and the ADC of the simulated RP2040.
 * Each byte of I2C takes what the registers of the clock say. There is a memory of 256 bytes at 0x50.
 */
import { Pico, check, finish } from './sim.mjs';

const HZ = 100e6;
const pico = new Pico(process.argv[2], HZ);
const i2c = pico.mcu.i2c[0], { clock } = pico.sim;

const memory = new Uint8Array(256).map((_, i) => i * 7 + 3);
let register, first, reading, bus = [], refuseAfter = Infinity, holds = false, written = 0;

// In the real one the queue stays empty from an error until the firmware has seen it
const TX_ABRT = 1 << 6, push = i2c.txFIFO.push.bind(i2c.txFIFO);
i2c.txFIFO.push = (value) => { if (!(i2c.intRaw & TX_ABRT)) push(value); };

// Something that happens after some bits
function after(bits, action) {
  if (holds) return;
  const alarm = clock.createAlarm(action);
  alarm.schedule((bits * (i2c.sclHighPeriod + i2c.sclLowPeriod) * 1e9) / HZ);
}
i2c.onStart = (again) => { bus.push(again ? 'restart' : 'start'); after(1, () => i2c.completeStart()); };
i2c.onStop = () => { bus.push('stop'); after(1, () => i2c.completeStop()); };
i2c.onConnect = (address, mode) => {
  reading = mode === 1;
  first = true;
  bus.push(`${address.toString(16)} ${reading ? 'r' : 'w'}`);
  after(9, () => i2c.completeConnect(address === 0x50));
};
i2c.onWriteByte = (byte) => {
  if (first) register = byte; else memory[register++ & 255] = byte;
  first = false;
  after(9, () => i2c.completeWrite(++written <= refuseAfter));
};
i2c.onReadByte = () => after(9, () => i2c.completeRead(memory[register++ & 255]));

const command = (id, ...data) => pico.dln2(3, 0x300 | id, data);
const adcCommand = (id, ...data) => pico.dln2(5, 0x600 | id, data);
const write = (...data) => [data.length & 255, data.length >> 8, ...data];
const read = (length) => [length & 255, (length >> 8) | 0x80];

function transfer(address, ...messages) {
  bus = [];
  written = 0;
  const start = clock.nanos;
  const { result, data } = command(0x41, 0, address, ...messages.flat());
  return { result, status: data[0], data: data.slice(1), bus: bus.join(', '), ms: (clock.nanos - start) / 1e6 };
}
const same = (a, b) => a.length === b.length && a.every((value, i) => value === b[i]);
const frequency = (hz) => command(0x40, 0, hz & 255, (hz >> 8) & 255, hz >> 16, 0);

check('connects', pico.run(3000, () => pico.connected));
pico.run(5);
check('is enabled', command(0x01, 0).result === 0);

for (const hz of [100000, 400000, 1000000, 50000]) {
  const { result, data } = frequency(hz);
  const real = Buffer.from(data).readUInt32LE();
  check(`${hz} Hz`, result === 0 && Math.abs(real / hz - 1) < 0.01, real);
  const got = transfer(0x50, write(0x10), read(200));
  check('  a write and a read, with a repeated start', got.status === 0 && got.bus === 'start, 50 w, restart, 50 r, stop' &&
    same(got.data, [...memory, ...memory].slice(0x10, 0x10 + 200)), JSON.stringify(got));
  // 203 bytes with their acknowledgement
  const least = (203 * 9 * 1000) / hz;
  check('  takes its time', got.ms > least && got.ms < least + 1, `${got.ms} ms instead of ${least}`);
}

const long = Array.from({ length: 255 }, (_, i) => i ^ 0x5a);
let got = transfer(0x50, write(0, ...long), read(256));
check('the longest one, at the lowest clock', got.status === 0 && got.data.length === 256 && same([...memory.slice(0, 255)], long), JSON.stringify(got));
frequency(400000);
got = transfer(0x50, write(9, 1, 2), write(9), read(2), read(1));
check('four messages', got.status === 0 && same(got.data, [1, 2, memory[11]]) &&
  got.bus === 'start, 50 w, restart, 50 w, restart, 50 r, restart, 50 r, stop', JSON.stringify(got));

const works = () => {
  const { status, data } = transfer(0x50, write(0), read(3));
  check('  works after that', status === 0 && same(data, [...memory.slice(0, 3)]), status);
};
for (const [name, message] of [['write', write(1, 2, 3)], ['read', read(40)]]) {
  got = transfer(0x51, message);
  check(`nobody answers a ${name}`, got.status === 1 && got.data.length === 0 && got.bus === `start, 51 ${name[0]}, stop`, JSON.stringify(got));
  works();
}
for (const [count, length] of [[0, 1], [1, 60], [59, 60], [60, 60]]) {
  refuseAfter = count;
  got = transfer(0x50, write(...long.slice(0, length)));
  check(`refuses a byte after ${count} of ${length}`, got.status === (count < length ? 2 : 0), JSON.stringify(got));
  refuseAfter = Infinity;
  works();
}
holds = true;
got = transfer(0x50, write(0), read(3));
check('something holds the bus', got.status === 3 && got.ms > 149 && got.ms < 170, JSON.stringify(got));
holds = false;
// The real peripheral is reset, and the simulated one ignores that
Object.assign(i2c, { state: 0, busy: false, stop: false, pendingRestart: false });
i2c.txFIFO.reset();
works();

// The second bus, with another peripheral
const other = pico.mcu.i2c[1], gpio = (id, pin) => pico.dln2(2, 0x100 | id, [pin, 0]).result;
let otherBus = [];
other.onStart = () => { otherBus.push('start'); other.completeStart(); };
other.onStop = () => { otherBus.push('stop'); other.completeStop(); };
other.onConnect = (address) => { otherBus.push(address.toString(16)); other.completeConnect(address === 0x50); };
other.onWriteByte = (byte) => { otherBus.push(byte); other.completeWrite(true); };
other.onReadByte = () => other.completeRead(99);
const onOther = (...data) => { otherBus = []; bus = []; return command(0x41, 1, 0x50, ...data); };
check('the second bus is off', onOther(...write(1)).result !== 0 && command(0x40, 1, 0, 0, 2, 0).result !== 0);
check('  and its pins are GPIO', gpio(0x10, 6) === 0 && command(0x01, 1).result !== 0);
gpio(0x11, 6);
check('  it turns on', command(0x01, 1).result === 0 && [6, 7].every((pin) => pico.mcu.gpio[pin].functionSelect === 3 && gpio(0x10, pin) !== 0));
got = onOther(...write(1, 2), ...read(2));
check('  and works alone', got.result === 0 && same(got.data, [0, 99, 99]) && !bus.length && otherBus.join() === 'start,50,1,2,start,50,stop', JSON.stringify([got, otherBus]));
command(0x40, 1, 0x40, 0x42, 0x0f, 0);                  // 1 MHz
check('  with its own clock', other.sclHighPeriod + other.sclLowPeriod === 100 && i2c.sclHighPeriod + i2c.sclLowPeriod === 250);
works();
check('there is no third one', command(0x01, 2).result !== 0);
check('  it turns off, and the first one stays', command(0x02, 1).result === 0 && command(0x02, 1).result === 0 && gpio(0x10, 6) === 0 && gpio(0x10, 7) === 0);
works();

const { adc } = pico.mcu;
adc.channelValues = [0, 1234, 4095, 2069, 876];
for (const [channel, value] of adc.channelValues.entries()) {
  const { result, data } = adcCommand(0x40, 0, channel);
  check(`ADC ${channel}`, result === 0 && Buffer.from(data).readUInt16LE() === value, JSON.stringify(data));
}
let sample = 0;
adc.onADCRead = (channel) => { adc.currentChannel = channel; adc.sampleAlarm.schedule(2000); adc.channelValues[0] = 1000 + (sample++ % 2) * 10; };
check('ADC averages', Buffer.from(adcCommand(0x40, 0, 0).data).readUInt16LE() === 1005 && sample === 16, sample);
check('ADC without that channel', adcCommand(0x40, 0, 5).result > 0x80);

finish();
