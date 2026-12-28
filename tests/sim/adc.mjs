// SPDX-License-Identifier: CC0-1.0
// The recordings of the ADC of the compiled firmware, with DMA. Each conversion has a different value.
import { Pico, check, finish } from './sim.mjs';

const pico = new Pico(process.argv[2], 100e6);
const { adc } = pico.mcu;
const command = (id, ...data) => pico.dln2(5, 0x600 | id, data);
const gpio = (id, pin) => pico.dln2(2, 0x100 | id, [pin, 0]).result;
const start = (inputs, cycles) => command(0x41, 0, inputs, cycles & 255, (cycles >> 8) & 255, (cycles >> 16) & 255, 0).result;
const stop = () => command(0x42, 0).result;

// The simulator has mistakes in how it writes the input that is selected, and in which one goes after the last
Object.defineProperty(adc, 'activeChannel', {
  get: () => (adc.cs >> 12) & 7,
  set: (channel) => {
    const all = (adc.cs >> 16) & 31;
    if (adc.activeChannel === 4 && all & 1) channel = 0;
    adc.cs = (adc.cs & ~(7 << 12)) | (channel << 12);
  },
});
let converted = [];
adc.onADCRead = (channel) => {
  adc.currentChannel = channel;
  adc.channelValues[channel] = (channel << 9) | (converted.length & 511);
  converted.push({ channel, at: pico.sim.clock.nanos });
  adc.sampleAlarm.schedule(2000);
};

// Takes the messages of the recording from everything that the board has sent
let bytes = [];
function events() {
  bytes.push(...pico.others.splice(0), ...pico.from[9].splice(0));
  const all = [];
  while (bytes.length >= 2 && bytes.length >= (bytes[0] | (bytes[1] << 8))) {
    const message = Buffer.from(bytes.splice(0, bytes[0] | (bytes[1] << 8)));
    if (message.readUInt16LE(2) !== 0x643) continue;
    const values = [];
    for (let at = 12; at < message.length; at += 2) values.push(message.readUInt16LE(at));
    all.push({ number: message.readUInt32LE(8), values });
  }
  return all;
}

check('connects', pico.run(3000, () => pico.connected));
pico.run(5);
// The real one never ends a reading while it is off, and the simulator does
const ON = 1;
check('is off when the board starts', !(adc.cs & ON));
check('a reading turns it on', command(0x0a, 0, 0).result === 0 && !!(adc.cs & ON), adc.cs.toString(16));
for (const [inputs, cycles, ms] of [[1, 960, 100], [0b111, 960, 60], [0b11111, 1000, 60], [0b10010, 4800, 60], [0b100, 65536, 60]]) {
  const channels = [0, 1, 2, 3, 4].filter((channel) => inputs & (1 << channel));
  converted = [];
  events();
  bytes = [];
  check(`inputs ${channels}, ${Math.round(48e6 / cycles)} each second`, start(inputs, cycles) === 0);
  pico.run(ms);
  const all = events(), values = all.flatMap(({ values }) => values);
  // The answer to the start can arrive after the first ones, but they are all in order
  check('  nothing is lost', all.every(({ number }, i) => number === all.slice(0, i).reduce((sum, { values }) => sum + values.length, 0)), JSON.stringify(all.map(({ number }) => number)));
  check('  every value is right', values.every((value, i) => value === ((channels[i % channels.length] << 9) | (i & 511))), values.slice(0, 12));
  check('  they don\'t wait', values.length > ms * 48000 / cycles - 48000 * 14 / cycles - 122 * (cycles < 4000), [values.length, converted.length]);
  const wrong = converted.slice(1).filter(({ at }, i) => Math.abs(at - converted[i].at - cycles * 1000 / 48) > 25);
  check('  at its time', !wrong.length, wrong.length);
  check('  the messages have all the inputs', all.every(({ values }) => values.length % channels.length === 0 && values.length <= 120));
  check('  stops', stop() === 0);
  const count = converted.length;
  events();     // the ones from before the stop
  pico.run(5);
  check('  and there are no more conversions', converted.length === count && !events().length);
}

converted = [];
start(1, 960);
check('the ADC is busy', command(0x40, 0, 0).result !== 0 && command(0x0a, 0, 0).result !== 0 && gpio(0x10, 26) !== 0 && start(1, 960) !== 0);
check('  and GP27 isn\'t', gpio(0x10, 27) === 0);
stop();
check('GP27 is in use', start(0b11, 960) !== 0 && gpio(0x10, 26) === 0);
gpio(0x11, 26); gpio(0x11, 27);
check('refuses what it can\'t do', start(0, 960) !== 0 && start(32, 960) !== 0 && start(1, 959) !== 0 && start(1, 65537) !== 0);

// Something holds the I2C bus, so the firmware waits for 150 ms, and the ring is filled three times
converted = [];
events();
pico.dln2(3, 0x301, [0]);
start(0b11, 960);
pico.run(20);
const first = events();
pico.mcu.i2c[0].onStart = () => {};
const answer = pico.dln2(3, 0x341, [0, 0x50, 1, 0x80]);
pico.run(30);
const all = [...first, ...events()], jump = all.findIndex(({ number }, i) => i && number !== all[i - 1].number + all[i - 1].values.length);
check('after a long wait', answer.data[0] === 3 && jump > 0 && first.length > 0);
check('  some are missing', all[jump].number - all[jump - 1].number > 5000, all.map(({ number }) => number));
check('  and the number says how many', all.every(({ number, values }) => values.every((value, i) => value === (((i & 1) << 9) | ((number + i) & 511)))),
  JSON.stringify(all[jump]));
check('  only once', all.slice(jump + 1).every(({ number }, i) => number === all[jump + i].number + all[jump + i].values.length));
stop();

adc.onADCRead = (channel) => { adc.currentChannel = channel; adc.channelValues[channel] = 1234; adc.sampleAlarm.schedule(2000); };
check('a single reading works after that', Buffer.from(command(0x40, 0, 2).data).readUInt16LE() === 1234);

// The events of the driver of Linux, whose messages have 15 bytes
const period = (type, ms) => command(0x0c, 0, 0, type, ms & 255, ms >> 8, 0, 0, 0, 0).result;
const count = (ms) => { pico.run(5); pico.from[9].length = 0; pico.run(ms); return pico.from[9].length / 15; };
check('an event every 10 ms', period(5, 10) === 0 && Math.abs(count(200) - 20) <= 1);
check('  or every 20', period(5, 20) === 0 && Math.abs(count(200) - 10) <= 1);
check('  and none after the stop', command(0x03, 0).result === 0 && count(100) === 0);
period(5, 1);
check('  nor when the computer connects again', pico.reconnect() && count(100) === 0);
finish();
