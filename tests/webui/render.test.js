'use strict';
/* global test, assert */
// Smoke tests of app.js without a DOM: render paths with contract-shaped JSON, and the
// commands the actions send, through a fake overtone.sh.
const path = require('path');
const F = require(path.join(__dirname, '../../module/webroot/format.js'));
const A = require(path.join(__dirname, '../../module/webroot/app.js'));
const { createMock } = require(path.join(__dirname, 'mock-cli.js'));

// Every command must be the CLI plus single-quoted tokens from a strict alphabet.
const SAFE_CMD = /^sh \/data\/adb\/modules\/overtone\/common\/overtone\.sh( '[A-Za-z0-9+/=_-]+')+$/;

async function fresh(opts) {
  A.reset();
  const mock = createMock(opts);
  A.setExec(mock.exec);
  await A.loadProfiles();
  await A.loadStatus();
  await settle(); // let background fetches (the home curve) finish
  return mock;
}
const settle = () => new Promise(r => setTimeout(r, 0));
const html = regions => regions.map(r => r[1]).join('\n');
const lastSave = mock => {
  const c = mock.log.filter(x => x.includes(" 'save' ")).pop();
  const b64 = c.match(/'save' '([^']+)' '([^']+)'$/);
  return { id: b64[1], text: Buffer.from(b64[2], 'base64').toString('utf8') };
};

test('status normalisation tolerates missing fields', () => {
  const s = A.normStatus({ engine: { loaded: false }, assign: { speaker: 'bass' }, active_class: 'car' });
  assert.strictEqual(s.engine.loaded, false);
  assert.strictEqual(s.assign.speaker, 'bass');
  assert.strictEqual(s.assign.headphone, 'off');
  assert.strictEqual(s.active_class, null);
  assert.deepStrictEqual(s.instances, []);
  assert.strictEqual(s.enabled, true);
  assert.deepStrictEqual(A.normStatus(null).warnings, []);
  assert.deepStrictEqual(A.normStatus({ warnings: ['a', { message: 'b' }] }).warnings, ['a', 'b']);
});

test('home with a loaded engine and one instance', async () => {
  await fresh();
  const s = A.state;
  const out = html(A.viewRegions(s));
  assert.ok(out.includes('Playing on Bluetooth'));
  assert.ok(out.includes('class="np-name">Bass<'));
  assert.ok(out.includes('Engine 0.1.0 is running'));
  assert.ok(out.includes('48 kHz'));
  assert.ok(out.includes('Volume 44%'));
  assert.ok(out.includes('Limiter'));
  assert.ok(/data-act="use" data-id="bass" data-cls="bluetooth" aria-pressed="true"/.test(out));
  assert.ok(/data-id="off" data-cls="bluetooth" aria-pressed="false"/.test(out));
  assert.ok(out.includes('role="switch" aria-checked="true"'));
  assert.ok(out.includes('class="graph-svg mini'), 'mini curve for the active profile');
});

test('home when the engine is not loaded', async () => {
  await fresh({ loaded: false });
  const out = html(A.viewRegions(A.state));
  assert.ok(out.includes('The engine isn’t loaded'));
  assert.ok(out.includes('Engine not loaded'));
  assert.ok(!out.includes('<h2>Live</h2>'));
  assert.ok(out.includes('Nothing is playing'));
});

test('home with nothing playing, safe mode, warnings and a config error', async () => {
  await fresh({ active: null, safe: true, warnings: ['Dolby Atmos is enabled and may double-process audio'], configError: 'line 3: bad value' });
  const out = html(A.viewRegions(A.state));
  assert.ok(out.includes('Meters appear here when an app plays audio'));
  assert.ok(out.includes('Safe mode is on'));
  assert.ok(out.includes('Dolby Atmos is enabled'));
  assert.ok(out.includes('line 3: bad value'));
  assert.ok(out.includes('class="assign-list"'));
});

test('home when off', async () => {
  await fresh({ enabled: false });
  const out = A.renderHero(A.state);
  assert.ok(out.includes('Overtone is off'));
  assert.ok(out.includes('aria-checked="false"'));
});

test('no bridge shows how to open the page', () => {
  A.reset();
  A.state.bridge = false;
  ['home', 'outputs', 'profiles', 'tools'].forEach(tab => {
    A.state.tab = tab;
    assert.ok(html(A.viewRegions(A.state)).includes('Open this page from your root manager'), tab);
  });
});

test('meters handle clips and missing values', async () => {
  await fresh({ clips: 3 });
  A.state.status.instances[0].peak_in_db = null;
  const out = A.renderLive(A.state);
  assert.ok(out.includes('3 clips'));
  assert.ok(out.includes('class="clip"'));
  assert.ok(out.includes('<span class="m-val">–</span>'));
});

test('profile text is escaped everywhere it is shown', async () => {
  const evil = '<img src=x onerror=alert(1)>"\'&';
  await fresh({ user: { x: 'name=' + evil + '\ndescription=' + evil + '\n' }, assign: { bluetooth: 'x' } });
  await A.openEditor('x');
  A.state.tab = 'home';
  const home = html(A.viewRegions(A.state));
  A.state.tab = 'profiles';
  const editor = html(A.viewRegions(A.state));
  A.state.view = null;
  const list = html(A.viewRegions(A.state));
  A.state.tab = 'outputs';
  const outputs = html(A.viewRegions(A.state));
  [home, editor, list, outputs].forEach((h, i) => {
    assert.ok(!h.includes('<img'), 'raw tag in view ' + i);
    assert.ok(h.includes('&lt;img src=x onerror=alert(1)&gt;'), 'escaped text in view ' + i);
  });
});

test('outputs list every class with Off and the assigned profile selected', async () => {
  await fresh();
  A.state.tab = 'outputs';
  const out = html(A.viewRegions(A.state));
  F.CLASSES.forEach(c => assert.ok(out.includes('id="out-' + c + '"'), c));
  ['Speaker', 'Wired &amp; USB', 'Bluetooth', 'Bluetooth hands-free', 'HDMI &amp; other'].forEach(l => assert.ok(out.includes(l), l));
  assert.ok(out.includes('<option value="off" selected>Off, no processing</option>'));
  assert.ok(out.includes('<option value="bass" selected>Bass</option>'));
  assert.ok(out.includes('Playing'));
});

test('profile list badges and where each profile is used', async () => {
  const mock = await fresh();
  await mock.exec(F.buildCommand('save', ['clear', F.base64Utf8('name=Clear\neq1=peak 100 1 1\n')]));
  await A.loadProfiles();
  A.state.tab = 'profiles';
  const out = A.renderProfileList(A.state);
  assert.ok(out.includes('data-id="balanced"') && out.includes('>Built-in<'));
  assert.ok(out.includes('>Modified<'));
  assert.ok(out.includes('>Custom<'));
  assert.ok(out.includes('On Speaker, Wired &amp; USB'));
});

test('editor renders every section for a built-in profile', async () => {
  await fresh();
  await A.openEditor('bass');
  const s = A.state;
  assert.strictEqual(s.editor.builtin, true);
  const names = A.viewRegions(s).map(r => r[0]);
  assert.deepStrictEqual(names, ['alert', 'ed-head', 'ed-scope', 'ed-graph', 'ed-eq', 'ed-level', 'ed-bass', 'ed-space', 'ed-meta']);
  const out = html(A.viewRegions(s));
  assert.ok(out.includes('This is a built-in profile'));
  assert.ok(out.includes('Shelf boost'));
  assert.ok(!out.includes('Virtual bass amount'), 'base scope uses the shelf');
  ['preamp', 'limiter', 'width', 'loudness', 'bass_freq', 'bass_gain'].forEach(k => assert.ok(out.includes('data-in="' + k + '"'), k));
  ['auto_preamp', 'bypass'].forEach(k => assert.ok(out.includes('data-key="' + k + '"'), k));
  assert.strictEqual((out.match(/data-band-in="\d+" data-field="gain"/g) || []).length, 10, 'ten band rows');
  assert.ok(out.includes('>31 Hz<') && out.includes('>16 kHz<'));
  assert.ok(!out.includes('data-act="delete"'), 'built-ins have no delete');
});

test('speaker scope shows the section overrides', async () => {
  await fresh();
  await A.openEditor('bass');
  A.state.editor.scope = 'speaker';
  const out = html(A.viewRegions(A.state));
  assert.ok(out.includes('Virtual bass amount'));
  assert.ok(out.includes('Low cut below'));
  assert.ok(out.includes('data-act="reset" data-key="bass"'));
  assert.ok(out.includes('data-act="reset" data-key="hpf"'));
  assert.ok(!out.includes('data-act="reset" data-key="preamp"'));
  assert.ok(/data-cls="speaker" aria-pressed="true">Speaker<span class="ovr-dot"/.test(out));
});

test('editing a built-in saves a user copy with the same id, debounced', async () => {
  const mock = await fresh();
  await A.openEditor('bass');
  A.setKey('preamp', -3);
  A.setKey('preamp', -4);
  A.setKey('preamp', -4.5);
  await A.flushSave();
  const saves = mock.log.filter(c => c.includes(" 'save' "));
  assert.strictEqual(saves.length, 1, 'one save for three quick edits');
  const s = lastSave(mock);
  assert.strictEqual(s.id, 'bass');
  assert.ok(s.text.includes('preamp=-4.5\n'));
  assert.ok(s.text.includes('[speaker]\n# Phone speakers'), 'comments and sections kept');
  assert.strictEqual(A.state.editor.overridden, true);
  assert.ok(A.renderEdHead(A.state).includes('Restore built-in'));
  assert.ok(A.renderEdHead(A.state).includes('Saved'));
});

test('class-scoped edits go into that section; reset removes them', async () => {
  const mock = await fresh();
  await A.openEditor('balanced');
  A.state.editor.scope = 'headphone';
  A.setKey('crossfeed', 'cmoy');
  A.setKey('width', 120);
  await A.flushSave();
  let t = lastSave(mock).text;
  assert.ok(/\[headphone\]\ncrossfeed=cmoy\nwidth=120\n$/.test(t), t);
  A.resetKey('crossfeed');
  A.resetKey('width');
  await A.flushSave();
  t = lastSave(mock).text;
  assert.ok(!t.includes('[headphone]'), t);
});

test('virtualizer: selector in the editor, crossfeed hint follows it, live card shows it', async () => {
  const mock = await fresh();
  await A.openEditor('balanced');
  A.state.editor.scope = 'headphone';
  A.state.tab = 'profiles';
  let page = html(A.viewRegions(A.state));
  assert.ok(page.includes('data-key="virtualizer" data-value="room"'), 'room button');
  assert.ok(page.includes('Studio') && page.includes('Room'));
  assert.ok(/data-value="live" aria-pressed="false">Live</.test(page) && /data-value="warm" aria-pressed="false">Warm</.test(page), 'live and warm buttons');
  assert.ok(!page.includes('Used only where the virtualizer'), 'normal crossfeed hint while off');
  A.setKey('virtualizer', 'room');
  await A.flushSave();
  assert.ok(/\[headphone\]\nvirtualizer=room\n$/.test(lastSave(mock).text), lastSave(mock).text);
  page = html(A.viewRegions(A.state));
  assert.ok(page.includes('data-key="virtualizer" data-value="room" aria-pressed="true"'), 'room pressed');
  assert.ok(page.includes('Used only where the virtualizer'), 'crossfeed hint explains the fallback');
  A.state.status = Object.assign({}, A.state.status, {
    engine: { loaded: true, version: '0.2.0', pid: 1, uptime_s: 1, config_error: '' },
    instances: [{ session: 1, class: 'headphone', profile: 'balanced', rate: 48000, volume: 1, peak_in_db: -6,
      peak_out_db: -6, gr_db: 0, clips: 0, cpu_pct: 1.2, virtualizer: 'room' }],
  });
  assert.ok(A.renderLive(A.state).includes('Virtualizer: Room'));
  A.state.status.instances[0].virtualizer = 'off';
  assert.ok(!A.renderLive(A.state).includes('Virtualizer'));
});

test('virtualizer: the speaker scope says it is headphones only, All outputs says the speaker ignores it', async () => {
  await fresh({ user: { v: 'name=V\ndescription=x\nvirtualizer=room\n' } });
  await A.openEditor('v');
  A.state.tab = 'profiles';
  let page = html(A.viewRegions(A.state));
  assert.ok(page.includes('data-key="virtualizer" data-value="room" aria-pressed="true"'), 'selector in All outputs');
  assert.ok(page.includes('The phone speaker ignores it.'), 'All outputs hint');
  A.state.editor.scope = 'speaker';
  page = html(A.viewRegions(A.state));
  assert.ok(!page.includes('data-key="virtualizer"'), 'no selector for the speaker');
  assert.ok(page.includes('For headphones only: Speaker always plays without it.'), 'speaker note');
  assert.ok(!page.includes('Used only where the virtualizer'), 'normal crossfeed hint on the speaker');
});

test('All outputs: a setting an output overrides says so, loudest for the output playing', async () => {
  await fresh({ user: { imm: 'name=Imm\ndescription=x\nvirtualizer=off\n\n[bluetooth]\nvirtualizer=room\n' }, assign: { bluetooth: 'imm' } });
  await A.openEditor('imm');
  A.state.tab = 'profiles';
  A.state.editor.scope = null;
  A.state.status = Object.assign({}, A.state.status, { active_class: 'bluetooth' });
  let page = html(A.viewRegions(A.state));
  assert.ok(page.includes('class="ovr-other live">Not used on Bluetooth (playing now): it has its own setting'), 'live note');
  assert.ok(page.includes('data-act="scope" data-cls="bluetooth">Edit Bluetooth</button>'), 'jump to Bluetooth');
  A.state.status = Object.assign({}, A.state.status, { active_class: 'speaker' });
  page = html(A.viewRegions(A.state));
  assert.ok(/class="ovr-other">Own setting on [^<]*Bluetooth/.test(page), 'quiet note when another output plays');
  A.state.editor.scope = 'bluetooth';
  page = html(A.viewRegions(A.state));
  assert.ok(!page.includes('ovr-other'), 'no note inside an output');
});

test('band edits: graphic slot, type change, clear, per-output flatten', async () => {
  const mock = await fresh();
  await A.openEditor('night');
  A.editBand(5, { gain: 3 });
  A.editBand(1, { type: 'lowpass' });
  await A.flushSave();
  let t = lastSave(mock).text;
  assert.ok(t.includes('eq5=peak 500 3 1.41'), t);
  assert.ok(t.includes('eq1=lowpass 6000 0 0.707'), t);
  A.clicks['band-clear']({ slot: '5' });
  A.state.editor.scope = 'speaker';
  A.clicks['band-flat']({ slot: '1' });
  await A.flushSave();
  t = lastSave(mock).text;
  assert.ok(!t.includes('eq5='), t);
  assert.ok(/\[speaker\]\neq1=off\n/.test(t), t);
  assert.strictEqual(F.settingsFor(F.parse(t), 'speaker').eq1, null, 'band gone for the speaker');
  assert.ok(F.settingsFor(F.parse(t), null).eq1, 'band kept for the other outputs');
});

test('toggles: hpf, limiter, bool keys and enums', async () => {
  const mock = await fresh();
  await A.openEditor('night');
  A.clicks['toggle-hpf']();
  A.clicks['toggle-limiter']();
  A.clicks.toggle({ key: 'auto_preamp' });
  A.clicks['set-enum']({ key: 'bass', value: 'both' });
  A.clicks['set-enum']({ key: 'bass', value: 'loud' });
  await A.flushSave();
  const t = lastSave(mock).text;
  assert.ok(t.includes('hpf=80'));
  assert.ok(t.includes('limiter=off'));
  assert.ok(t.includes('auto_preamp=0'));
  assert.ok(t.includes('bass=both'));
  assert.ok(!t.includes('bass=loud'));
});

test('name and description stay on one line', async () => {
  const mock = await fresh();
  await A.openEditor('night');
  A.setMeta('name', 'Late\nnight\r\n[speaker]');
  await A.flushSave();
  const t = lastSave(mock).text;
  assert.ok(t.includes('name=Late night [speaker]\n'), t);
  assert.strictEqual(F.parse(t).blocks.length, 1);
});

test('use, power and the safety of every command sent', async () => {
  const mock = await fresh();
  await A.useProfile('clear', 'speaker');
  assert.strictEqual(mock.state.assign.speaker, 'clear');
  await A.useProfile('off', 'all');
  assert.ok(Object.values(mock.state.assign).every(v => v === 'off'));
  await A.setPower(false);
  assert.strictEqual(mock.state.enabled, false);
  const before = mock.log.length;
  await A.useProfile("x'; reboot; '", 'speaker');
  await A.useProfile('bass', 'car');
  assert.strictEqual(mock.log.filter((c, i) => i >= before && c.includes("'use'")).length, 0, 'invalid input never reaches the shell');
  mock.log.forEach(c => assert.ok(SAFE_CMD.test(c), c));
  assert.ok(mock.log.includes(F.CLI + " 'use' 'clear' 'speaker'"));
  assert.ok(mock.log.includes(F.CLI + " 'use' 'off' 'all'"));
  assert.ok(mock.log.includes(F.CLI + " 'off'"));
});

test('new profile modal validates the id and creates the profile', async () => {
  const mock = await fresh();
  A.openNew();
  const m = A.state.modal;
  m.name = 'Night';
  m.id = 'night';
  await A.submitModal();
  assert.strictEqual(A.state.modal.error, 'A profile with this id already exists.');
  m.id = 'Bad Id';
  await A.submitModal();
  assert.ok(/lowercase/.test(A.state.modal.error));
  m.id = 'off';
  await A.submitModal();
  assert.ok(A.state.modal.error);
  m.id = 'night-2';
  await A.submitModal();
  assert.strictEqual(A.state.modal, null);
  assert.strictEqual(mock.state.user['night-2'], 'name=Night\n');
  assert.strictEqual(A.state.editor.id, 'night-2');
});

test('duplicate copies sections and renames', async () => {
  const mock = await fresh();
  await A.openEditor('bass');
  A.openDuplicate();
  assert.strictEqual(A.state.modal.name, 'Bass copy');
  assert.strictEqual(A.state.modal.id, 'bass-copy');
  await A.submitModal();
  const t = mock.state.user['bass-copy'];
  assert.ok(t.startsWith('name=Bass copy\n'));
  assert.ok(t.includes('[speaker]\n'));
});

test('import rejects text without settings and saves real profiles', async () => {
  const mock = await fresh();
  A.openImport();
  const m = A.state.modal;
  m.text = 'hello world';
  m.id = 'imp';
  await A.submitModal();
  assert.ok(/No Overtone settings/.test(A.state.modal.error));
  m.text = 'name=Imported\r\neq1=peak 1000 2 1';
  await A.submitModal();
  assert.strictEqual(mock.state.user.imp, 'name=Imported\neq1=peak 1000 2 1\n');
  const big = 'name=Big\n' + '# x\n'.repeat(3000);
  A.openImport();
  Object.assign(A.state.modal, { text: big, id: 'big' });
  await A.submitModal();
  assert.ok(/limit is 8192/.test(A.state.modal.error), A.state.modal.error);
  assert.ok(!mock.state.user.big);
});

test('AutoEQ modal reports dropped and unsupported filters, then saves', async () => {
  const mock = await fresh();
  A.openAutoEq();
  const m = A.state.modal;
  const lines = ['Preamp: -5.2 dB'];
  for (let i = 1; i <= 12; i++) lines.push('Filter ' + i + ': ON PK Fc ' + (i * 500) + ' Hz Gain 1.5 dB Q 1.00');
  lines.push('Filter 13: ON BP Fc 300 Hz Gain 1 dB Q 1');
  m.text = lines.join('\n');
  m.name = 'HD 600';
  const rep = A.renderAutoEqReport(m);
  assert.ok(rep.includes('Uses 10 of 12 filters'));
  assert.ok(rep.includes('Left out, Overtone has 10 bands: Filter 11, Filter 12.'));
  assert.ok(rep.includes('Not supported: Filter 13 (BP).'));
  m.id = 'hd-600';
  await A.submitModal();
  const t = mock.state.user['hd-600'];
  assert.ok(t.includes('name=HD 600\n') && t.includes('preamp=-5.2\n') && t.includes('eq10=peak 5000 1.5 1\n'), t);
  assert.ok(!t.includes('eq11'));
});

test('delete and restore built-in go through a confirm step', async () => {
  const mock = await fresh({ assign: { speaker: 'night' } });
  await A.openEditor('night');
  A.clicks.delete();
  assert.strictEqual(A.state.modal.kind, 'confirm');
  assert.ok(A.renderModal(A.state).includes('Outputs using it switch to Balanced'));
  assert.ok(!mock.log.some(c => c.includes("'delete'")), 'nothing deleted before confirming');
  await A.submitModal();
  assert.ok(!mock.state.user.night);
  assert.strictEqual(mock.state.assign.speaker, 'balanced');
  assert.strictEqual(A.state.view, null);

  await A.openEditor('clear');
  A.setKey('width', 150);
  await A.flushSave();
  assert.ok(mock.state.user.clear);
  A.clicks.restore();
  await A.submitModal();
  assert.ok(!mock.state.user.clear);
  assert.strictEqual(A.state.editor.overridden, false);
  assert.ok(!F.serialize(A.state.editor.doc).includes('width=150'));
});

test('safe mode and restart audio need confirmation', async () => {
  const mock = await fresh();
  A.clicks.safe();
  assert.strictEqual(A.state.modal.kind, 'confirm');
  assert.ok(!mock.log.some(c => c.endsWith("'safe'")));
  await A.submitModal();
  assert.ok(mock.log.includes(F.CLI + " 'safe'"));
  A.clicks.restart();
  assert.ok(A.renderModal(A.state).includes('about 3 seconds'));
  A.clicks['modal-close']();
  assert.ok(!mock.log.some(c => c.endsWith("'restart-audio'")), 'cancel sends nothing');
});

test('doctor results render, including a failing check with non-zero exit', async () => {
  await fresh({ loaded: false });
  await A.loadDoctor();
  A.state.tab = 'tools';
  const out = html(A.viewRegions(A.state));
  assert.ok(out.includes('1 of 4 checks need attention.'));
  assert.ok(out.includes('class="check bad"'));
  assert.ok(out.includes('reboot once after installing'));
  assert.ok(out.includes('Engine</span><span>Not loaded'));
});

test('home header stays the same between polls, so taps on it are not lost', async () => {
  await fresh();
  const a = A.renderHero(A.state);
  await A.loadStatus();
  await A.loadStatus();
  assert.strictEqual(A.renderHero(A.state), a);
  A.state.tab = 'tools';
  assert.ok(A.renderTools(A.state).includes('Engine running for'));
});

test('export modal shows the current text', async () => {
  await fresh();
  await A.openEditor('bass');
  await A.openExport();
  const out = A.renderModal(A.state);
  assert.ok(out.includes('readonly') && out.includes('name=Bass'));
});

test('response graph draws one node per band', async () => {
  await fresh();
  await A.openEditor('clear');
  const out = A.renderEdGraph(A.state, F.settingsFor(A.state.editor.doc, null));
  assert.strictEqual((out.match(/data-node="/g) || []).length, 3);
  assert.ok(/<path class="curve" d="M[\d. L]+"/.test(out));
});

test('band slider mappings round-trip', () => {
  [20, 31, 1000, 16000, 20000].forEach(f => {
    const v = A.bandSlider(1, 'freq', { freq: f });
    assert.ok(Math.abs(A.fromBandSlider('freq', v) - f) / f < 0.01, String(f));
  });
  [0.1, 0.707, 1.41, 10].forEach(q => {
    const v = A.bandSlider(1, 'q', { q });
    assert.ok(Math.abs(A.fromBandSlider('q', v) - q) / q < 0.03, String(q));
  });
});

test('failed CLI calls surface the stderr message', async () => {
  await fresh();
  A.setExec(() => Promise.resolve({ errno: 3, stdout: '', stderr: 'overtone: profile store is read-only\n' }));
  await A.openEditor('bass');
  assert.strictEqual(A.state.editor.error, 'overtone: profile store is read-only');
  await A.loadStatus();
  assert.strictEqual(A.state.statusErr, 'overtone: profile store is read-only');
  assert.ok(A.renderAlerts(A.state).includes('profile store is read-only'));
});
