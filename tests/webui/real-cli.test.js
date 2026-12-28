'use strict';
/* global test, assert */
// The WebUI against the real CLI (module/common/overtone.sh) in its test mode: the
// commands exactly as the UI builds them, run by sh in a scratch module, data and
// control directory. Catches drift between the mock and the real thing.
const path = require('path');
const fs = require('fs');
const os = require('os');
const { execFile } = require('child_process');
const F = require(path.join(__dirname, '../../module/webroot/format.js'));
const A = require(path.join(__dirname, '../../module/webroot/app.js'));

const ROOT = path.join(__dirname, '../..');
const REAL_CLI = path.join(ROOT, 'module/common/overtone.sh');

function sandbox() {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'ot-webui-'));
  const mod = path.join(dir, 'mod');
  fs.mkdirSync(mod);
  fs.cpSync(path.join(ROOT, 'module/profiles'), path.join(mod, 'profiles'), { recursive: true });
  fs.copyFileSync(path.join(ROOT, 'module/module.prop'), path.join(mod, 'module.prop'));
  const env = Object.assign({}, process.env, {
    OVERTONE_TEST: '1', OVERTONE_MODDIR: mod, OVERTONE_DATA: path.join(dir, 'data'),
    OVERTONE_CTL: path.join(dir, 'ctl'), OVERTONE_HAL_PID: 'none',
  });
  const log = [];
  const exec = cmd => new Promise(resolve => {
    log.push(cmd);
    assert.ok(cmd.startsWith(F.CLI + ' '), cmd);
    // Same tokens and quoting; only the script path differs.
    const line = 'sh ' + REAL_CLI + cmd.slice(F.CLI.length);
    execFile('sh', ['-c', line], { env }, (err, stdout, stderr) =>
      resolve({ errno: err ? (typeof err.code === 'number' ? err.code : 1) : 0, stdout, stderr }));
  });
  const cli = (...args) => new Promise((resolve, reject) =>
    execFile('sh', [REAL_CLI, ...args], { env }, (err, stdout, stderr) => (err ? reject(new Error(stderr)) : resolve(stdout))));
  const state = () => fs.readFileSync(path.join(dir, 'ctl', 'state.conf'), 'utf8');
  const section = (text, cls) => (text.split('[' + cls + ']\n')[1] || '').split('\n[')[0];
  return { dir, env, log, exec, cli, state, section, done: () => fs.rmSync(dir, { recursive: true, force: true }) };
}

async function start() {
  const sb = sandbox();
  A.reset();
  A.setExec(sb.exec);
  await A.loadProfiles();
  await A.loadStatus();
  return sb;
}

test('real CLI: profiles and status load', async () => {
  const sb = await start();
  try {
    const ids = A.state.profiles.map(p => p.id);
    assert.deepStrictEqual(ids, ['flat', 'balanced', 'bass', 'immersive', 'vocal', 'gaming', 'night', 'loud']);
    assert.ok(A.state.profiles.every(p => p.builtin && !p.overridden && p.name && p.description));
    const s = A.state.status;
    assert.strictEqual(s.engine.loaded, false);
    const prop = fs.readFileSync(path.join(ROOT, 'module/module.prop'), 'utf8');
    assert.strictEqual(s.module.version, prop.match(/^version=(.*)$/m)[1]);
    assert.strictEqual(s.assign.speaker, 'balanced');
    assert.strictEqual(s.assign.sco, 'off');
    assert.ok(s.warnings.length > 0, 'warns that the HAL is not running');
  } finally { sb.done(); }
});

test('real CLI: every built-in survives the editor round trip and the save validator', async () => {
  const sb = await start();
  try {
    for (const p of A.state.profiles) {
      await A.openEditor(p.id);
      const ed = A.state.editor;
      assert.ok(ed && ed.doc && !ed.error, p.id + ': ' + (ed && ed.error));
      const text = F.serialize(ed.doc);
      const r = await sb.exec(F.buildCommand('save', ['copy-' + p.id, F.base64Utf8(text)]));
      assert.strictEqual(r.errno, 0, p.id + ': ' + r.stderr);
      const back = JSON.parse(await sb.cli('show', 'copy-' + p.id, '--json'));
      assert.strictEqual(back.content, text, p.id);
      // Same settings for every output, read by the UI from both copies.
      for (const cls of [null].concat(F.CLASSES)) {
        assert.deepStrictEqual(F.settingsFor(F.parse(back.content), cls), F.settingsFor(ed.doc, cls), p.id + ' ' + cls);
      }
    }
  } finally { sb.done(); }
});

test('real CLI: editing a built-in saves an override that compiles per output', async () => {
  const sb = await start();
  try {
    await A.openEditor('balanced');
    A.state.editor.scope = 'speaker';
    A.clicks['band-flat']({ slot: '1' });
    A.state.editor.scope = null;
    A.setKey('loudness', 55);
    A.setMeta('name', 'Balanced, café');
    await A.flushSave();
    assert.ok(!A.state.editor.saveErr, A.state.editor.saveErr);
    const prof = JSON.parse(await sb.cli('profiles', '--json')).profiles.find(x => x.id === 'balanced');
    assert.ok(prof.builtin && prof.overridden);
    assert.strictEqual(prof.name, 'Balanced, café');
    const st = sb.state();
    assert.ok(/^eq1=off$/m.test(sb.section(st, 'speaker')), st);
    assert.ok(/^eq1=lowshelf /m.test(sb.section(st, 'headphone')), st);
    assert.ok(/^loudness=55$/m.test(sb.section(st, 'headphone')), st);
  } finally { sb.done(); }
});

test('real CLI: assign, power and doctor', async () => {
  const sb = await start();
  try {
    await A.useProfile('bass', 'bluetooth');
    assert.strictEqual(A.state.status.assign.bluetooth, 'bass');
    assert.ok(/^profile=bass$/m.test(sb.section(sb.state(), 'bluetooth')));
    await A.useProfile('off', 'all');
    assert.ok(F.CLASSES.every(c => A.state.status.assign[c] === 'off'));
    await A.setPower(false);
    assert.strictEqual(A.state.status.enabled, false);
    assert.ok(/^enabled=0$/m.test(sb.state()));
    await A.setPower(true);
    assert.strictEqual(A.state.status.enabled, true);
    await A.loadDoctor();
    assert.ok(Array.isArray(A.state.doctor) && A.state.doctor.length >= 8 && A.state.doctor.every(c => typeof c.ok === "boolean"), JSON.stringify(A.state.doctor));
    assert.ok(sb.log.every(c => /^sh \/data\/adb\/modules\/overtone\/common\/overtone\.sh( '[A-Za-z0-9+/=_-]+')+$/.test(c)), sb.log.join('\n'));
  } finally { sb.done(); }
});
