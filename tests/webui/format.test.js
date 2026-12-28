'use strict';
/* global test, assert */
const path = require('path');
const F = require(path.join(__dirname, '../../module/webroot/format.js'));

const near = (a, b, eps, msg) => assert.ok(Math.abs(a - b) <= eps, (msg || '') + ` expected ${b} ±${eps}, got ${a}`);

/* ---- parse / serialize ---- */

const SAMPLE = `# Warm sound for the speaker
name=Warm
description=Gentle bass lift
preamp=-2
eq1=peak 120 3 0.9
mystery_key=keep me
eq1=peak 100 4 1.0

[speaker]
bass=virtual
vb_amount=40
# speaker-only note

[bluetooth]
width=120

[future_class]
foo=bar
`;

test('round-trip keeps comments, unknown keys and unknown sections', () => {
  const out = F.serialize(F.parse(SAMPLE));
  assert.ok(out.includes('# Warm sound for the speaker'));
  assert.ok(out.includes('mystery_key=keep me'));
  assert.ok(out.includes('[future_class]\nfoo=bar'));
  assert.ok(out.includes('# speaker-only note'));
  assert.strictEqual(F.serialize(F.parse(out)), out, 'serialize is stable');
});

test('later lines win', () => {
  const d = F.parse(SAMPLE);
  assert.strictEqual(F.getRaw(d, null, 'eq1'), 'peak 100 4 1.0');
});

test('sections override base for that class only', () => {
  const d = F.parse(SAMPLE);
  assert.strictEqual(F.effectiveRaw(d, 'speaker', 'bass'), 'virtual');
  assert.strictEqual(F.effectiveRaw(d, 'headphone', 'bass'), undefined);
  assert.strictEqual(F.effectiveRaw(d, 'bluetooth', 'preamp'), '-2');
  const s = F.settingsFor(d, 'speaker');
  assert.strictEqual(s.bass, 'virtual');
  assert.strictEqual(s.vb_amount, 40);
  assert.strictEqual(s.preamp, -2);
  assert.strictEqual(s.width, 100, 'default');
  assert.deepStrictEqual(F.overriddenKeys(d, 'speaker'), ['bass', 'vb_amount']);
  assert.deepStrictEqual(F.overriddenKeys(d, null), []);
});

test('key=value with spaces and = in values', () => {
  const d = F.parse('  name =  My = Profile  \n');
  assert.strictEqual(F.getRaw(d, null, 'name'), 'My = Profile');
});

test('setRaw updates the last occurrence and collapses duplicates', () => {
  const d = F.parse(SAMPLE);
  F.setRaw(d, null, 'eq1', 'peak 200 1 1');
  const out = F.serialize(d);
  assert.strictEqual(out.match(/^eq1=/gm).length, 1);
  assert.ok(out.includes('eq1=peak 200 1 1'));
  assert.ok(out.indexOf('mystery_key') < out.indexOf('eq1=peak 200'), 'kept in place of the last one');
});

test('setRaw on a missing section creates it; base keys go before sections', () => {
  const d = F.parse('[speaker]\nwidth=50\n');
  F.setRaw(d, 'headphone', 'crossfeed', 'cmoy');
  F.setRaw(d, null, 'preamp', '-3');
  const out = F.serialize(d);
  assert.strictEqual(out, 'preamp=-3\n\n[speaker]\nwidth=50\n\n[headphone]\ncrossfeed=cmoy\n');
});

test('removeKey drops a section that becomes empty', () => {
  const d = F.parse('preamp=1\n[sco]\nloudness=10\n');
  F.removeKey(d, 'sco', 'loudness');
  assert.strictEqual(F.serialize(d), 'preamp=1\n');
  F.removeKey(d, null, 'preamp');
  assert.strictEqual(F.serialize(d), '\n');
});

test('raw (non key=value) lines are preserved', () => {
  const d = F.parse('just some text\npreamp=1\n');
  assert.ok(F.serialize(d).startsWith('just some text\n'));
});

/* ---- typed values ---- */

test('bands parse, clamp and format', () => {
  assert.deepStrictEqual(F.parseBand('peak 1000 3 1.41'), { type: 'peak', freq: 1000, gain: 3, q: 1.41 });
  assert.deepStrictEqual(F.parseBand('PEAK 5 40 99'), { type: 'peak', freq: 20, gain: 15, q: 10 });
  assert.deepStrictEqual(F.parseBand('lowshelf 105'), { type: 'lowshelf', freq: 105, gain: 0, q: 0.707 });
  assert.strictEqual(F.parseBand('notch 100 1 1'), null);
  assert.strictEqual(F.parseBand('peak abc'), null);
  assert.strictEqual(F.formatBand({ type: 'peak', freq: 1234.56, gain: -2.345, q: 0.7071 }), 'peak 1234.6 -2.35 0.707');
  assert.strictEqual(F.formatBand({ type: 'highpass', freq: 80, gain: 5, q: 0.707 }), 'highpass 80 0 0.707');
});

test('typed values follow contract ranges and defaults', () => {
  assert.strictEqual(F.typed('preamp', '-40'), -24);
  assert.strictEqual(F.typed('preamp', undefined), 0);
  assert.strictEqual(F.typed('auto_preamp', undefined), 1);
  assert.strictEqual(F.typed('hpf', '0'), 0);
  assert.strictEqual(F.typed('hpf', '10'), 20);
  assert.strictEqual(F.typed('hpf', '500'), 400);
  assert.strictEqual(F.typed('limiter', 'off'), 'off');
  assert.strictEqual(F.typed('limiter', 'OFF'), 'off');
  assert.strictEqual(F.typed('limiter', '3'), 0);
  assert.strictEqual(F.typed('limiter', undefined), -1);
  assert.strictEqual(F.typed('bass', 'Both'), 'both');
  assert.strictEqual(F.typed('bass', 'loud'), 'off');
  assert.strictEqual(F.typed('crossfeed', 'jmeier'), 'jmeier');
  assert.strictEqual(F.typed('width', '250'), 200);
  assert.strictEqual(F.typed('bypass', '1'), 1);
  assert.strictEqual(F.typed('eq3', undefined), null);
  assert.strictEqual(F.encodeValue('limiter', 'off'), 'off');
  assert.strictEqual(F.encodeValue('preamp', -2.5), '-2.5');
  assert.strictEqual(F.encodeValue('auto_preamp', 0), '0');
});

test('every contract key is known with the documented range', () => {
  const ranges = {
    preamp: [-24, 12], hpf: [20, 400], bass_freq: [40, 250], bass_gain: [0, 12], vb_cutoff: [60, 300],
    vb_amount: [0, 100], width: [0, 200], loudness: [0, 100], limiter: [-12, 0],
  };
  Object.keys(ranges).forEach(k => assert.deepStrictEqual([F.KEYS[k].min, F.KEYS[k].max], ranges[k], k));
  for (let i = 1; i <= 10; i++) assert.strictEqual(F.KEYS['eq' + i].kind, 'band');
  ['bypass', 'auto_preamp', 'bass', 'crossfeed', 'virtualizer', 'name', 'description', 'profile'].forEach(k => assert.ok(F.KEYS[k], k));
  assert.deepStrictEqual(F.KEYS.virtualizer.values, ['off', 'studio', 'room', 'live', 'warm']);
  assert.strictEqual(F.typed('virtualizer', 'room'), 'room');
});

/* ---- validation and command building ---- */

test('profile id validation', () => {
  ['warm', 'a', 'my-profile_2', 'x'.repeat(32)].forEach(id => assert.ok(F.validId(id), id));
  ['', 'Warm', 'a b', 'x'.repeat(33), "a'b", 'a;rm', '../x', 'é', null, 5].forEach(id => assert.ok(!F.validId(id), String(id)));
});

test('slugify makes unique, valid, non-reserved ids', () => {
  assert.strictEqual(F.slugify('Warm Bass!', []), 'warm-bass');
  assert.strictEqual(F.slugify('Warm Bass', ['warm-bass']), 'warm-bass-2');
  assert.strictEqual(F.slugify('Warm Bass', ['warm-bass', 'warm-bass-2']), 'warm-bass-3');
  assert.strictEqual(F.slugify('Off', []), 'profile');
  assert.strictEqual(F.slugify('çafé', []), 'cafe');
  assert.strictEqual(F.slugify('!!!', []), 'profile');
  const long = F.slugify('a'.repeat(60), ['a'.repeat(28)]);
  assert.ok(F.validId(long) && long.length <= 32, long);
});

test('buildCommand quotes validated tokens', () => {
  assert.strictEqual(F.buildCommand('status', ['--json']), F.CLI + " 'status' '--json'");
  assert.strictEqual(F.buildCommand('use', ['warm', 'speaker']), F.CLI + " 'use' 'warm' 'speaker'");
  assert.strictEqual(F.buildCommand('use', ['off', 'all']), F.CLI + " 'use' 'off' 'all'");
  assert.strictEqual(F.buildCommand('save', ['warm', 'bmFtZT1XYXJt']), F.CLI + " 'save' 'warm' 'bmFtZT1XYXJt'");
  assert.strictEqual(F.buildCommand('restart-audio', []), F.CLI + " 'restart-audio'");
});

test('buildCommand rejects anything unexpected', () => {
  const bad = [
    ['show', ["warm'; reboot; '", '--json']],
    ['show', ['warm', '--yaml']],
    ['use', ['warm', 'car']],
    ['use', ['warm']],
    ['save', ['warm', 'not base64!']],
    ['save', ['warm', '']],
    ['delete', ['$(id)']],
    ['rm', []],
    ['on', ['extra']],
  ];
  bad.forEach(([n, a]) => assert.throws(() => F.buildCommand(n, a), undefined, n + ' ' + JSON.stringify(a)));
});

/* ---- UTF-8 + base64 ---- */

test('base64 of UTF-8 matches Buffer for ASCII and non-ASCII', () => {
  ['', 'a', 'ab', 'abc', 'name=Warm\neq1=peak 100 3 1\n', 'name=Café ☕ 低音 🎧\n', '\u0000\u007f\u0080߿ࠀ￿'].forEach(s => {
    assert.strictEqual(F.base64Utf8(s), Buffer.from(s, 'utf8').toString('base64'), JSON.stringify(s));
    assert.strictEqual(F.byteLength(s), Buffer.byteLength(s, 'utf8'));
  });
});

/* ---- AutoEQ ---- */

const AUTOEQ = `Preamp: -6.4 dB
Filter 1: ON LSC Fc 105 Hz Gain 5.5 dB Q 0.70
Filter 2: ON PK Fc 180 Hz Gain -2.1 dB Q 0.59
Filter 3: ON PK Fc 1240 Hz Gain 2.3 dB Q 1.85
Filter 4: ON PK Fc 2890 Hz Gain -3.9 dB Q 2.73
Filter 5: ON PK Fc 5190 Hz Gain 4.4 dB Q 3.86
Filter 6: ON HSC Fc 10000 Hz Gain -2.6 dB Q 0.70
Filter 7: ON PK Fc 30 Hz Gain 1.0 dB Q 1.00
Filter 8: ON PK Fc 60 Hz Gain 1.0 dB Q 1.00
Filter 9: OFF PK Fc 70 Hz Gain 1.0 dB Q 1.00
Filter 10: ON NO Fc 300 Hz
Filter 11: ON PK Fc 8000 Hz Gain -20 dB Q 0.5
Filter 12: ON LS Fc 90 Hz Gain 2 dB
Filter 13: ON PK Fc 400 Hz Gain 1.5 dB Q 1.20
Filter 14: ON PK Fc 600 Hz Gain 1.5 dB Q 1.20
`;

test('AutoEQ parse: types, defaults, unsupported and off filters', () => {
  const p = F.parseAutoEq(AUTOEQ);
  assert.strictEqual(p.preamp, -6.4);
  assert.strictEqual(p.filters.length, 12);
  assert.deepStrictEqual(p.filters[0], { label: 'Filter 1', type: 'lowshelf', freq: 105, gain: 5.5, q: 0.7 });
  assert.strictEqual(p.filters[5].type, 'highshelf');
  const ls = p.filters.find(f => f.label === 'Filter 12');
  assert.strictEqual(ls.type, 'lowshelf');
  assert.strictEqual(ls.q, 0.707, 'shelf without Q gets 0.707');
  assert.deepStrictEqual(p.unsupported, ['Filter 10 (NO)']);
  assert.deepStrictEqual(p.off, ['Filter 9']);
});

test('AutoEQ to profile keeps 10 filters and reports the rest', () => {
  const r = F.autoEqToProfile(AUTOEQ, 'Sony WH-1000XM4\nx');
  assert.strictEqual(r.report.found, 12);
  assert.strictEqual(r.report.used, 10);
  assert.deepStrictEqual(r.report.dropped, ['Filter 13', 'Filter 14']);
  assert.deepStrictEqual(r.report.clamped, ['Filter 11']);
  const d = F.parse(r.text);
  assert.strictEqual(F.getRaw(d, null, 'name'), 'Sony WH-1000XM4 x');
  assert.strictEqual(F.getRaw(d, null, 'preamp'), '-6.4');
  assert.strictEqual(F.getRaw(d, null, 'auto_preamp'), '0');
  assert.strictEqual(F.getRaw(d, null, 'eq1'), 'lowshelf 105 5.5 0.7');
  assert.strictEqual(F.getRaw(d, null, 'eq9'), 'peak 8000 -15 0.5');
  assert.strictEqual(F.getRaw(d, null, 'eq10'), 'lowshelf 90 2 0.707');
  assert.strictEqual(F.getRaw(d, null, 'eq11'), undefined);
  assert.ok(F.byteLength(r.text) < F.MAX_PROFILE_BYTES);
});

test('AutoEQ with nothing usable', () => {
  const r = F.autoEqToProfile('hello\nworld', 'X');
  assert.strictEqual(r.report.found, 0);
  assert.strictEqual(r.report.preamp, null);
});

/* ---- response ---- */

const flat = () => F.settingsFor(F.parse(''), null);
const at = (s, f) => F.response(s, [f])[0];

test('flat profile is 0 dB everywhere', () => {
  F.response(flat(), F.logFreqs(64)).forEach(v => near(v, 0, 1e-9));
});

test('+6 dB peak at 1 kHz with auto preamp reads about +3 dB', () => {
  const s = F.settingsFor(F.parse('eq1=peak 1000 6 1.41\n'), null);
  near(F.maxBoost(s), 6, 0.05);
  near(F.effectivePreamp(s), -3, 0.03);
  near(at(s, 1000), 3, 0.05);
  near(at(s, 50), -3, 0.1);
  s.auto_preamp = 0;
  near(at(s, 1000), 6, 0.05);
});

test('shelves reach their gain away from the corner', () => {
  const s = F.settingsFor(F.parse('auto_preamp=0\neq1=lowshelf 100 6 0.707\neq2=highshelf 8000 -4 0.707\n'), null);
  near(at(s, 20), 6, 0.3);
  near(at(s, 1000), 0, 0.3);
  near(at(s, 20000), -4, 0.4);
});

test('hpf is 4th order: about -3 dB at the corner and -24 dB an octave below', () => {
  const s = F.settingsFor(F.parse('hpf=100\n'), null);
  near(at(s, 100), -3, 0.2);
  near(at(s, 50), -24, 1.5);
  near(at(s, 1000), 0, 0.05);
});

test('bass shelf counts toward auto preamp; bypass is flat', () => {
  const s = F.settingsFor(F.parse('bass=both\nbass_gain=8\nbass_freq=80\neq1=peak 1000 4 1\n'), null);
  near(F.maxBoost(s), 8, 0.3);
  const o = F.settingsFor(F.parse('bass=shelf\nbass_gain=6\nbass_freq=100\neq1=lowshelf 100 6 0.707\n'), null);
  near(F.maxBoost(o), 12, 0.3, 'overlapping boosts add up, as in the engine');
  const v = F.settingsFor(F.parse('bass=virtual\nbass_gain=8\n'), null);
  near(F.maxBoost(v), 0, 1e-9, 'virtual-only bass does not use the shelf');
  s.bypass = 1;
  F.response(s, F.logFreqs(16)).forEach(x => near(x, 0, 1e-9));
});

test('formatting helpers', () => {
  assert.strictEqual(F.fmtFreq(31), '31 Hz');
  assert.strictEqual(F.fmtFreq(1000), '1 kHz');
  assert.strictEqual(F.fmtFreq(2500), '2.5 kHz');
  assert.strictEqual(F.fmtFreq(16000), '16 kHz');
  assert.strictEqual(F.fmtDb(2.54), '+2.5 dB');
  assert.strictEqual(F.fmtDb(-3), '−3 dB');
  assert.strictEqual(F.fmtDb(-0.01), '0 dB');
});
