/*
 * Overtone WebUI: state, CLI bridge, rendering and events.
 * Render functions are pure (state in, HTML string out) so the node tests can call them.
 * Every command goes through OTFormat.buildCommand, which only accepts validated tokens.
 */
(function (root, factory) {
  'use strict';
  const F = root.OTFormat || (typeof require === 'function' ? require('./format.js') : null);
  const api = factory(F, root);
  root.OTApp = api;
  if (typeof module !== 'undefined' && module.exports) module.exports = api;
  if (typeof document !== 'undefined') {
    if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', () => api.boot());
    else api.boot();
  }
})(typeof window !== 'undefined' ? window : globalThis, function (F, root) {
  'use strict';

  const hasDom = typeof document !== 'undefined';
  const NO_BRIDGE = 'Open this page from your root manager (APatch, KernelSU or WebUI X). Overtone’s controls run as root, and this browser can’t reach them.';
  const SAVE_DELAY = 650;
  const POLL_MS = 1000;

  /* ---------- state ---------- */

  function initialState() {
    return {
      tab: 'home',              // home | outputs | profiles | tools
      view: null,               // 'editor' (inside Profiles) or null
      bridge: true,
      status: null, statusErr: null,
      profiles: null, profilesErr: null,
      doctor: null, doctorErr: null,
      contents: {},             // id -> {content, builtin, overridden} from `show --json`
      editor: null,             // {id, loading, error, builtin, overridden, doc, scope, open, saving, dirty, saveErr, savedAt}
      modal: null,
      busy: {},
      useAll: '',
      toast: null,
    };
  }
  let S = initialState();

  /* ---------- helpers ---------- */

  function esc(v) {
    return String(v == null ? '' : v).replace(/[&<>"']/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
  }
  function later(fn, ms) {
    const t = setTimeout(fn, ms);
    if (t && typeof t.unref === 'function') t.unref();
    return t;
  }
  const classLabel = c => F.CLASS_LABELS[c] || String(c);
  const isPass = b => b && (b.type === 'lowpass' || b.type === 'highpass');
  const sig3 = f => Number(Number(f).toPrecision(3));
  const num = v => (typeof v === 'number' && isFinite(v) ? v : null);

  function profileName(s, id) {
    if (id === 'off') return 'Off';
    const p = (s.profiles || []).find(x => x.id === id);
    return (p && p.name) || id || '';
  }
  function profileDesc(s, id) {
    const p = (s.profiles || []).find(x => x.id === id);
    return (p && p.description) || '';
  }

  function fmtUptime(sec) {
    if (num(sec) === null) return '';
    sec = Math.max(0, Math.floor(sec));
    if (sec < 60) return sec + ' s';
    const m = Math.floor(sec / 60);
    if (m < 60) return m + ' min';
    const h = Math.floor(m / 60);
    if (h < 24) return h + ' h ' + (m % 60) + ' min';
    return Math.floor(h / 24) + ' d ' + (h % 24) + ' h';
  }

  function fmtSetting(key, v) {
    const spec = F.KEYS[key];
    if (key === 'limiter' && v === 'off') return 'Off';
    if (key === 'hpf' && !v) return 'Off';
    if (spec.unit === 'dB') return F.fmtDb(v);
    if (spec.unit === 'dBFS') return F.fmtDb(v).replace(' dB', ' dBFS');
    if (spec.unit === 'Hz') return F.fmtFreq(v);
    if (spec.unit === '%') return Math.round(v) + '%';
    return String(v);
  }

  function normStatus(d) {
    const o = d && typeof d === 'object' ? d : {};
    const assign = {};
    F.CLASSES.forEach(c => { assign[c] = o.assign && typeof o.assign[c] === 'string' ? o.assign[c] : 'off'; });
    return {
      module: Object.assign({ version: null, safe_mode: false }, o.module),
      engine: Object.assign({ loaded: false, version: null, pid: null, uptime_s: null, config_error: null }, o.engine),
      enabled: o.enabled === undefined ? true : !!o.enabled,
      assign,
      active_class: F.validClass(o.active_class) ? o.active_class : null,
      instances: Array.isArray(o.instances) ? o.instances.filter(x => x && typeof x === 'object') : [],
      warnings: Array.isArray(o.warnings)
        ? o.warnings.map(w => (typeof w === 'string' ? w : (w && (w.message || w.detail)) || JSON.stringify(w)))
        : [],
    };
  }

  function normProfiles(d) {
    const list = d && Array.isArray(d.profiles) ? d.profiles : [];
    return list.filter(p => p && typeof p.id === 'string').map(p => ({
      id: p.id, name: p.name ? String(p.name) : p.id, description: p.description ? String(p.description) : '',
      builtin: !!p.builtin, overridden: !!p.overridden,
    }));
  }

  /* ---------- CLI bridge ---------- */

  function bridgeAvailable() {
    return typeof root.ksu !== 'undefined' && root.ksu !== null && typeof root.ksu.exec === 'function';
  }

  // Callback-style ksu.exec, as in the KernelSU / APatch WebUI API.
  function ksuExec(cmd) {
    return new Promise(resolve => {
      if (!bridgeAvailable()) { resolve({ errno: 1, stdout: '', stderr: NO_BRIDGE }); return; }
      const cb = 'ot_' + Date.now() + '_' + Math.floor(Math.random() * 1e6);
      root[cb] = (errno, stdout, stderr) => {
        delete root[cb];
        resolve({ errno: Number(errno) || 0, stdout: stdout || '', stderr: stderr || '' });
      };
      try { root.ksu.exec(cmd, '{}', cb); } catch (e) { delete root[cb]; resolve({ errno: 1, stdout: '', stderr: String(e) }); }
    });
  }
  let execImpl = ksuExec;

  function errText(r) {
    const msg = String(r.stderr || '').trim() || String(r.stdout || '').trim();
    return msg || 'overtone.sh failed (exit ' + r.errno + ')';
  }

  async function run(name, args) {
    let cmd;
    try { cmd = F.buildCommand(name, args || []); } catch (e) { return { errno: 2, stdout: '', stderr: e.message }; }
    return execImpl(cmd);
  }

  // `doctor` may exit non-zero when a check fails; its JSON is still the answer.
  async function runJson(name, args) {
    const r = await run(name, args);
    let data = null;
    try { data = JSON.parse(r.stdout); } catch (e) { data = null; }
    if (data && typeof data === 'object' && (r.errno === 0 || name === 'doctor')) return data;
    throw new Error(r.errno === 0 ? 'Unexpected reply from overtone.sh' : errText(r));
  }

  /* ---------- loading ---------- */

  let statusInFlight = false;
  async function loadStatus() {
    if (statusInFlight || !S.bridge) return;
    statusInFlight = true;
    try { S.status = normStatus(await runJson('status', ['--json'])); S.statusErr = null; }
    catch (e) { S.statusErr = e.message; }
    finally { statusInFlight = false; }
    const id = activeProfileId(S);
    if (id) ensureContent(id);
    render();
  }

  async function loadProfiles() {
    if (!S.bridge) return;
    try { S.profiles = normProfiles(await runJson('profiles', ['--json'])); S.profilesErr = null; }
    catch (e) { S.profilesErr = e.message; }
    render();
  }

  async function loadDoctor() {
    if (!S.bridge) return;
    await withBusy('doctor', async () => {
      try {
        const d = await runJson('doctor', ['--json']);
        S.doctor = (Array.isArray(d.checks) ? d.checks : []).filter(c => c && typeof c === 'object');
        S.doctorErr = null;
      } catch (e) { S.doctorErr = e.message; }
    });
  }

  const contentPending = {};
  async function ensureContent(id) {
    if (!F.validId(id) || id === 'off' || S.contents[id] || contentPending[id]) return;
    contentPending[id] = true;
    try {
      const p = await runJson('show', [id, '--json']);
      S.contents[id] = { content: String(p.content || ''), builtin: !!p.builtin, overridden: !!p.overridden };
    } catch (e) { /* the home curve is optional */ }
    delete contentPending[id];
    render();
  }

  function activeProfileId(s) {
    const st = s.status;
    if (!st || !st.active_class) return null;
    const id = st.assign[st.active_class];
    return id && id !== 'off' ? id : null;
  }

  /* ---------- polling ---------- */

  let pollTimer = null;
  function shouldPoll() {
    return hasDom && S.bridge && S.tab === 'home' && document.visibilityState !== 'hidden';
  }
  function schedulePoll() {
    clearTimeout(pollTimer);
    pollTimer = null;
    if (!shouldPoll()) return;
    pollTimer = later(async () => { await loadStatus(); schedulePoll(); }, POLL_MS);
  }

  /* ---------- feedback ---------- */

  let toastTimer = null;
  function toast(text, kind) {
    S.toast = { text: String(text), kind: kind || 'info' };
    render();
    clearTimeout(toastTimer);
    toastTimer = later(() => { S.toast = null; render(); }, kind === 'bad' ? 6000 : 3000);
  }

  async function withBusy(key, fn) {
    if (S.busy[key]) return undefined;
    S.busy[key] = true;
    render();
    try { return await fn(); } finally { delete S.busy[key]; render(); }
  }

  async function cmd(name, args, okText) {
    const r = await run(name, args);
    if (r.errno !== 0) { toast(errText(r), 'bad'); return false; }
    if (okText) toast(okText, 'ok');
    return true;
  }

  function confirmModal(opts) {
    S.modal = Object.assign({ kind: 'confirm' }, opts);
    render();
  }

  /* ---------- editor model ---------- */

  function setKey(key, value) {
    const ed = S.editor;
    if (!ed || !ed.doc) return;
    F.setRaw(ed.doc, ed.scope, key, F.encodeValue(key, value));
    changed();
  }

  function resetKey(key) {
    const ed = S.editor;
    if (!ed || !ed.doc) return;
    F.removeKey(ed.doc, ed.scope, key);
    changed();
  }

  function setMeta(key, value) {
    const ed = S.editor;
    if (!ed || !ed.doc) return;
    const v = String(value).replace(/[\r\n]+/g, ' ').trim().slice(0, 120);
    if (v) F.setRaw(ed.doc, null, key, v); else F.removeKey(ed.doc, null, key);
    changed();
  }

  function bandAt(ed, slot) {
    return F.typed('eq' + slot, F.effectiveRaw(ed.doc, ed.scope, 'eq' + slot));
  }

  function editBand(slot, patch) {
    const ed = S.editor;
    if (!ed || !ed.doc || !(slot >= 1 && slot <= F.EQ_SLOTS)) return;
    const cur = bandAt(ed, slot) || { type: 'peak', freq: F.GRAPHIC_FREQS[slot - 1], gain: 0, q: F.GRAPHIC_Q };
    const b = Object.assign({}, cur, patch);
    if (!F.BAND_TYPES.includes(b.type)) b.type = 'peak';
    b.freq = F.clamp(Number(b.freq) || cur.freq, 20, 20000);
    b.gain = F.clamp(Number(b.gain) || 0, -15, 15);
    b.q = F.clamp(Number(b.q) || cur.q, 0.1, 10);
    setKey('eq' + slot, b);
  }

  function changed() {
    S.editor.dirty = true;
    scheduleSave();
  }

  let saveTimer = null, saving = null, saveAgain = false;
  function scheduleSave() {
    clearTimeout(saveTimer);
    saveTimer = later(() => { saveTimer = null; doSave(); }, SAVE_DELAY);
  }

  async function saveContent(id, content) {
    if (!F.validId(id) || F.RESERVED_IDS.includes(id)) return 'Profile ids use a–z, 0–9, - and _, up to 32 characters.';
    const n = F.byteLength(content);
    if (n > F.MAX_PROFILE_BYTES) return 'The profile is ' + n + ' bytes; the limit is ' + F.MAX_PROFILE_BYTES + '.';
    const r = await run('save', [id, F.base64Utf8(content)]);
    return r.errno === 0 ? null : errText(r);
  }

  async function doSave() {
    const ed = S.editor;
    if (!ed || !ed.doc || !ed.dirty) return;
    if (saving) { saveAgain = true; return; }
    const content = F.serialize(ed.doc);
    ed.dirty = false;
    ed.saving = true;
    ed.saveErr = null;
    render();
    saving = saveContent(ed.id, content);
    const err = await saving;
    saving = null;
    ed.saving = false;
    if (err) {
      ed.saveErr = err;
      ed.dirty = true;
    } else {
      if (ed.builtin) ed.overridden = true;
      ed.savedAt = Date.now();
      S.contents[ed.id] = { content, builtin: ed.builtin, overridden: ed.overridden };
      const p = (S.profiles || []).find(x => x.id === ed.id);
      if (p) {
        p.name = F.getRaw(ed.doc, null, 'name') || ed.id;
        p.description = F.getRaw(ed.doc, null, 'description') || '';
        if (p.builtin) p.overridden = true;
      }
    }
    render();
    if (saveAgain) { saveAgain = false; if (ed.dirty && !ed.saveErr) await doSave(); }
  }

  // Save now (leaving the editor). Resolves when nothing is pending.
  async function flushSave() {
    clearTimeout(saveTimer);
    saveTimer = null;
    if (saving) await saving.catch(() => {});
    while (saving) await saving.catch(() => {});
    const ed = S.editor;
    if (ed && ed.dirty) {
      ed.saveErr = null;
      await doSave();
      if (ed.saveErr) toast('Changes to ' + (F.getRaw(ed.doc, null, 'name') || ed.id) + ' weren’t saved: ' + ed.saveErr, 'bad');
    }
  }

  /* ---------- actions ---------- */

  async function openEditor(id) {
    if (!F.validId(id)) { toast('This profile has an invalid id and can’t be opened.', 'bad'); return; }
    await flushSave();
    const fromList = S.view !== 'editor';
    S.tab = 'profiles';
    S.view = 'editor';
    S.editor = { id, loading: true, scope: null, open: null };
    if (fromList && hasDom && root.history && root.history.pushState) root.history.pushState({ ot: 'editor' }, '');
    scrollTop();
    render();
    try {
      const p = await runJson('show', [id, '--json']);
      if (!S.editor || S.editor.id !== id) return;
      const content = String(p.content || '');
      S.contents[id] = { content, builtin: !!p.builtin, overridden: !!p.overridden };
      Object.assign(S.editor, { loading: false, error: null, builtin: !!p.builtin, overridden: !!p.overridden, doc: F.parse(content) });
    } catch (e) {
      if (S.editor && S.editor.id === id) Object.assign(S.editor, { loading: false, error: e.message });
    }
    render();
  }

  async function closeEditor(fromPop) {
    if (!fromPop && hasDom && root.history && root.history.state && root.history.state.ot === 'editor') {
      root.history.back(); // popstate closes the editor
      return;
    }
    await flushSave();
    S.view = null;
    S.editor = null;
    scrollTop();
    render();
  }

  async function switchTab(tab) {
    if (!['home', 'outputs', 'profiles', 'tools'].includes(tab)) return;
    if (S.view === 'editor') {
      await flushSave();
      S.view = null;
      S.editor = null;
      if (hasDom && root.history && root.history.state && root.history.state.ot === 'editor') root.history.replaceState(null, '');
    }
    S.tab = tab;
    S.modal = null;
    scrollTop();
    render();
    if (tab === 'home' || tab === 'outputs') loadStatus();
    if (tab === 'profiles' || tab === 'outputs' || tab === 'home') { if (!S.profiles) loadProfiles(); }
    if (tab === 'tools' && !S.doctor && !S.busy.doctor) loadDoctor();
    schedulePoll();
  }

  async function setPower(on) {
    await withBusy('power', async () => {
      if (S.status) S.status.enabled = on;
      await cmd(on ? 'on' : 'off', [], on ? 'Overtone is on' : 'Overtone is off');
      await loadStatus();
    });
  }

  async function useProfile(id, target) {
    if (!(F.validClass(target) || target === 'all')) return;
    await withBusy('use', async () => {
      if (S.status) {
        if (target === 'all') F.CLASSES.forEach(c => { S.status.assign[c] = id; });
        else S.status.assign[target] = id;
      }
      render();
      const where = target === 'all' ? 'every output' : classLabel(target);
      await cmd('use', [id, target], (id === 'off' ? 'Turned off for ' : profileName(S, id) + ' on ') + where);
      await loadStatus();
    });
  }

  function askDelete() {
    const ed = S.editor;
    if (!ed || ed.builtin) return;
    const name = F.getRaw(ed.doc, null, 'name') || ed.id;
    confirmModal({
      title: 'Delete ' + name + '?',
      body: 'This can’t be undone. Outputs using it switch to Balanced.',
      confirm: 'Delete profile',
      danger: true,
      run: async () => {
        clearTimeout(saveTimer);
        ed.dirty = false;
        if (await cmd('delete', [ed.id], 'Deleted ' + name)) {
          delete S.contents[ed.id];
          S.profiles = (S.profiles || []).filter(p => p.id !== ed.id);
          await closeEditor();
          loadProfiles();
          loadStatus();
        }
      },
    });
  }

  function askRestore() {
    const ed = S.editor;
    if (!ed || !ed.builtin || !ed.overridden) return;
    confirmModal({
      title: 'Restore the built-in profile?',
      body: 'Your changes to ' + (F.getRaw(ed.doc, null, 'name') || ed.id) + ' are deleted and the original comes back.',
      confirm: 'Restore built-in',
      danger: true,
      run: async () => {
        clearTimeout(saveTimer);
        ed.dirty = false;
        if (await cmd('delete', [ed.id], 'Restored the built-in profile')) {
          delete S.contents[ed.id];
          await openEditor(ed.id); // still in the editor, so no new history entry
          loadProfiles();
        }
      },
    });
  }

  function takenIds() { return (S.profiles || []).map(p => p.id).concat(F.RESERVED_IDS); }

  function idProblem(id) {
    if (!id) return 'Enter an id.';
    if (!F.validId(id)) return 'Use lowercase letters, digits, - and _ (up to 32).';
    if (F.RESERVED_IDS.includes(id)) return '“off” is reserved.';
    if ((S.profiles || []).some(p => p.id === id)) return 'A profile with this id already exists.';
    return '';
  }

  function openNew() {
    S.modal = { kind: 'new', name: '', id: '', idTouched: false };
    render();
  }

  function openDuplicate() {
    const ed = S.editor;
    if (!ed || !ed.doc) return;
    const name = (F.getRaw(ed.doc, null, 'name') || ed.id) + ' copy';
    S.modal = { kind: 'duplicate', name, id: F.slugify(name, takenIds()), idTouched: false, source: F.serialize(ed.doc) };
    render();
  }

  function openImport() {
    S.modal = { kind: 'import', text: '', id: '', idTouched: false };
    render();
  }

  function openAutoEq() {
    S.modal = { kind: 'autoeq', name: '', text: '', id: '', idTouched: false };
    render();
  }

  async function openExport() {
    const ed = S.editor;
    if (!ed || !ed.doc) return;
    await flushSave();
    S.modal = { kind: 'export', id: ed.id, text: F.serialize(ed.doc) };
    render();
  }

  function nameFromText(text) {
    return F.getRaw(F.parse(text), null, 'name') || '';
  }

  // Content a modal would save, or {error}.
  function modalContent(m) {
    if (m.kind === 'new') {
      const name = String(m.name || '').replace(/[\r\n]+/g, ' ').trim();
      if (!name) return { error: 'Enter a name.' };
      return { text: 'name=' + name + '\n' };
    }
    if (m.kind === 'duplicate') {
      const name = String(m.name || '').replace(/[\r\n]+/g, ' ').trim();
      if (!name) return { error: 'Enter a name.' };
      const doc = F.parse(m.source);
      F.setRaw(doc, null, 'name', name);
      return { text: F.serialize(doc) };
    }
    if (m.kind === 'import') {
      const text = String(m.text || '').replace(/\r\n?/g, '\n');
      if (!text.trim()) return { error: 'Paste a profile first.' };
      const doc = F.parse(text);
      const known = doc.blocks.some(b => b.lines.some(l => l.t === 'kv' && F.KEYS[l.k]));
      if (!known) return { error: 'No Overtone settings found in this text.' };
      return { text: text.endsWith('\n') ? text : text + '\n' };
    }
    if (m.kind === 'autoeq') {
      const r = F.autoEqToProfile(m.text, m.name || 'AutoEQ');
      if (!r.report.found) return { error: 'No filters found. Paste the contents of a ParametricEQ.txt file.' };
      return { text: r.text, report: r.report };
    }
    return { error: 'Nothing to save.' };
  }

  function autoIdFor(m) {
    if (m.kind === 'import') return F.slugify(nameFromText(m.text || '') || 'imported', takenIds());
    return F.slugify(m.name || (m.kind === 'autoeq' ? 'autoeq' : ''), takenIds());
  }

  async function submitModal() {
    const m = S.modal;
    if (!m || m.busy) return;
    if (m.kind === 'confirm') {
      S.modal = null;
      render();
      await m.run();
      return;
    }
    if (m.kind === 'export') { S.modal = null; render(); return; }
    const c = modalContent(m);
    const idErr = idProblem(m.id);
    if (c.error || idErr) { m.error = c.error || idErr; render(); return; }
    m.busy = true;
    m.error = null;
    render();
    const err = await saveContent(m.id, c.text);
    if (err) { m.busy = false; m.error = err; render(); return; }
    S.modal = null;
    toast('Saved ' + (nameFromText(c.text) || m.id), 'ok');
    await loadProfiles();
    await openEditor(m.id);
  }

  async function copyExport(btn) {
    const m = S.modal;
    if (!m || m.kind !== 'export') return;
    try {
      if (root.navigator && root.navigator.clipboard && root.navigator.clipboard.writeText) {
        await root.navigator.clipboard.writeText(m.text);
        toast('Copied', 'ok');
        return;
      }
    } catch (e) { /* fall through */ }
    const ta = btn && btn.closest('.sheet') && btn.closest('.sheet').querySelector('textarea');
    if (ta) {
      ta.focus();
      ta.select();
      try { if (document.execCommand('copy')) { toast('Copied', 'ok'); return; } } catch (e) { /* manual */ }
    }
    toast('Select the text and copy it by hand.', 'info');
  }

  async function runSafe() {
    confirmModal({
      title: 'Turn on safe mode?',
      body: 'This puts the stock effects config back for this boot and restarts audio, so sound stops for a few seconds. Overtone stays out of the audio path until you reboot.',
      confirm: 'Turn on safe mode',
      danger: true,
      run: () => withBusy('safe', async () => {
        await cmd('safe', [], 'Safe mode is on until reboot');
        await loadStatus();
      }),
    });
  }

  async function runRestart() {
    confirmModal({
      title: 'Restart audio?',
      body: 'Audio stops for about 3 seconds while the audio service and HAL restart.',
      confirm: 'Restart audio',
      danger: true,
      run: () => withBusy('restart', async () => {
        await cmd('restart-audio', [], 'Audio restarted');
        await loadStatus();
      }),
    });
  }

  async function runApply() {
    await withBusy('apply', async () => {
      await cmd('apply', [], 'Settings applied');
      await loadStatus();
    });
  }

  /* ---------- rendering: shared ---------- */

  const ICONS = {
    home: '<path d="M4 15v4M8 11v8M12 5v14M16 9v10M20 13v6"/>',
    outputs: '<path d="M4 14v-2a8 8 0 0 1 16 0v2"/><rect x="3" y="14" width="4" height="6" rx="1.5"/><rect x="17" y="14" width="4" height="6" rx="1.5"/>',
    profiles: '<path d="M5 4v16M12 4v16M19 4v16"/><circle cx="5" cy="14" r="2.2"/><circle cx="12" cy="8" r="2.2"/><circle cx="19" cy="16" r="2.2"/>',
    tools: '<path d="M9 12.5l2 2 4-4.5"/><circle cx="12" cy="12" r="8.5"/>',
    back: '<path d="M15 5l-7 7 7 7"/>',
    check: '<path d="M5 12.5l4.5 4.5L19 7.5"/>',
    cross: '<path d="M6 6l12 12M18 6L6 18"/>',
  };
  function icon(name, cls) {
    return '<svg class="ic ' + (cls || '') + '" viewBox="0 0 24 24" aria-hidden="true" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round">' + ICONS[name] + '</svg>';
  }

  function alertCard(kind, title, body, extra) {
    return '<div class="alert ' + kind + '" role="' + (kind === 'bad' ? 'alert' : 'status') + '"><strong>' + esc(title) + '</strong>' +
      (body ? '<p>' + esc(body) + '</p>' : '') + (extra || '') + '</div>';
  }

  function renderAlerts(s) {
    const out = [];
    if (!s.bridge) out.push(alertCard('bad', 'Not connected to root', NO_BRIDGE));
    else if (s.statusErr) out.push(alertCard('bad', 'Couldn’t read Overtone’s status', s.statusErr));
    const st = s.status;
    if (st && st.module.safe_mode) {
      out.push(alertCard('warn', 'Safe mode is on', 'The stock effects config is back until you reboot, so Overtone isn’t processing audio.'));
    }
    if (st && st.engine.config_error) out.push(alertCard('bad', 'The engine rejected the last config', String(st.engine.config_error)));
    return out.join('');
  }

  function renderNav(s) {
    const tabs = [['home', 'Home'], ['outputs', 'Outputs'], ['profiles', 'Profiles'], ['tools', 'Tools']];
    return tabs.map(([t, l]) => '<button class="tab" data-act="tab" data-tab="' + t + '"' + (s.tab === t ? ' aria-current="page"' : '') + '>' +
      icon(t) + '<span>' + l + '</span></button>').join('');
  }

  function renderToast(s) {
    return s.toast ? '<div class="toast ' + esc(s.toast.kind) + '">' + esc(s.toast.text) + '</div>' : '';
  }

  // Filled part of a range track, from zero (or the minimum) to the value.
  function fill(min, max, v) {
    min = Number(min); max = Number(max);
    const vv = F.clamp(Number(v), min, max);
    const zero = min < 0 && max > 0 ? 0 : min;
    const p = x => ((x - min) / (max - min) * 100).toFixed(1) + '%';
    return '--a:' + p(Math.min(zero, vv)) + ';--b:' + p(Math.max(zero, vv));
  }
  function setFill(input) { input.setAttribute('style', fill(input.min, input.max, input.value)); }

  function switchBtn(on, attrs, labelText, disabled) {
    return '<button class="switch" role="switch" aria-checked="' + (on ? 'true' : 'false') + '"' + (labelText ? ' aria-label="' + esc(labelText) + '"' : '') +
      ' ' + attrs + (disabled ? ' disabled' : '') + '><span class="knob"></span></button>';
  }

  /* ---------- graph ---------- */

  const G = { W: 360, H: 188, L: 30, R: 10, T: 10, B: 22, DB: 15 };
  const GMINI = { W: 360, H: 64, L: 0, R: 0, T: 4, B: 4, DB: 15 };
  const LOGSPAN = Math.log(1000); // 20 Hz to 20 kHz
  const PLOT_FREQS = F.logFreqs(150);

  function gx(f, g) { return g.L + Math.log(F.clamp(f, 20, 20000) / 20) / LOGSPAN * (g.W - g.L - g.R); }
  function gy(db, g) { return g.T + (g.DB - F.clamp(db, -g.DB, g.DB)) / (2 * g.DB) * (g.H - g.T - g.B); }
  function xToFreq(x, g) { return 20 * Math.pow(1000, F.clamp((x - g.L) / (g.W - g.L - g.R), 0, 1)); }
  function yToDb(y, g) { return F.clamp(g.DB - (y - g.T) / (g.H - g.T - g.B) * 2 * g.DB, -g.DB, g.DB); }

  // Tonal shape of the settings: the response without the level offset.
  function shapeAt(s, freqs) {
    if (s.bypass) return freqs.map(() => 0);
    const pre = F.effectivePreamp(s);
    return F.response(s, freqs).map(v => v - pre);
  }

  function renderGraph(s, opts) {
    opts = opts || {};
    const vals = shapeAt(s, PLOT_FREQS);
    let g = G;
    if (opts.mini) {
      // The small preview scales to its own curve so gentle profiles still read.
      const peak = vals.reduce((m, v) => Math.max(m, Math.abs(v)), 0);
      g = Object.assign({}, GMINI, { DB: F.clamp(Math.ceil(peak * 1.25), 4, 18) });
    }
    const pts = vals.map((v, i) => gx(PLOT_FREQS[i], g).toFixed(1) + ' ' + gy(v, g).toFixed(1));
    const line = 'M' + pts.join('L');
    const y0 = gy(0, g).toFixed(1);
    const area = line + 'L' + gx(20000, g).toFixed(1) + ' ' + y0 + 'L' + gx(20, g).toFixed(1) + ' ' + y0 + 'Z';
    let grid = '';
    if (!opts.mini) {
      [30, 50, 100, 200, 500, 1000, 2000, 5000, 10000].forEach(f => {
        const x = gx(f, g).toFixed(1);
        grid += '<line class="gl' + ([100, 1000, 10000].includes(f) ? ' major' : '') + '" x1="' + x + '" y1="' + g.T + '" x2="' + x + '" y2="' + (g.H - g.B) + '"/>';
      });
      [-12, -6, 0, 6, 12].forEach(d => {
        const y = gy(d, g).toFixed(1);
        grid += '<line class="gl' + (d === 0 ? ' zero' : '') + '" x1="' + g.L + '" y1="' + y + '" x2="' + (g.W - g.R) + '" y2="' + y + '"/>' +
          '<text class="gt" x="' + (g.L - 6) + '" y="' + (Number(y) + 3.5).toFixed(1) + '" text-anchor="end">' + (d > 0 ? '+' + d : d < 0 ? '−' + -d : '0') + '</text>';
      });
      [[30, '30'], [100, '100'], [1000, '1k'], [10000, '10k']].forEach(([f, t]) => {
        grid += '<text class="gt" x="' + gx(f, g).toFixed(1) + '" y="' + (g.H - 6) + '" text-anchor="middle">' + t + '</text>';
      });
    } else {
      grid = '<line class="gl zero" x1="0" y1="' + y0 + '" x2="' + g.W + '" y2="' + y0 + '"/>';
    }
    let nodes = '';
    (opts.nodes || []).forEach(n => {
      const b = n.band;
      const cy = isPass(b) ? gy(shapeAt(s, [b.freq])[0], g) : gy(b.gain, g);
      nodes += '<g class="node' + (opts.open === n.slot ? ' on' : '') + (n.own ? ' own' : '') + '" data-node="' + n.slot + '" transform="translate(' + gx(b.freq, g).toFixed(1) + ' ' + cy.toFixed(1) + ')">' +
        '<circle class="hit" r="20"/><circle class="dot" r="9.5"/><text y="3.6" text-anchor="middle">' + n.slot + '</text></g>';
    });
    const aria = opts.mini ? 'Frequency response' : 'Frequency response, 20 Hz to 20 kHz. Drag a numbered point to move that band.';
    return '<svg class="graph-svg' + (opts.mini ? ' mini' : '') + (s.bypass ? ' bypassed' : '') + '" viewBox="0 0 ' + g.W + ' ' + g.H + '" role="img" aria-label="' + aria + '">' +
      grid + '<path class="area" d="' + area + '"/><path class="curve" d="' + line + '"/>' + nodes + '</svg>';
  }

  /* ---------- Home ---------- */

  function homeRegions(s) {
    return [['alert', renderAlerts(s)], ['hero', renderHero(s)], ['live', renderLive(s)], ['warn', renderWarnings(s)]];
  }

  function renderHero(s) {
    const st = s.status;
    let sub;
    if (!s.bridge) sub = 'Not connected';
    else if (!st) sub = s.statusErr ? 'Status unavailable' : 'Reading status…';
    else if (st.engine.loaded) sub = 'Engine ' + esc(st.engine.version || '') + ' is running';
    else sub = 'Engine not loaded';
    const on = st ? st.enabled : false;
    let html = '<header class="top"><div><h1>Overtone</h1><p class="sub">' + sub + '</p></div>' +
      (st ? switchBtn(on, 'data-act="power"', 'Overtone on', !!s.busy.power) : '') + '</header>';
    if (!st) return html;

    if (!st.engine.loaded) {
      html += alertCard('warn', 'The engine isn’t loaded',
        'The audio effect service hasn’t picked up Overtone, so nothing is processed yet. Reboot once after installing. If it stays unloaded, run the checks in Tools.',
        '<button class="btn small" data-act="tab" data-tab="tools">Open Tools</button>');
    }

    const cls = st.active_class;
    let card = '';
    if (!on) {
      card = '<p class="np-label">Overtone is off</p><p class="np-name">Audio plays untouched</p><p class="np-desc">Turn it on to use your profiles.</p>';
    } else if (cls) {
      const id = st.assign[cls];
      card = '<p class="np-label">Playing on ' + esc(classLabel(cls)) + '</p><p class="np-name">' + esc(profileName(s, id)) + '</p>';
      const desc = id === 'off' ? 'No processing on this output.' : profileDesc(s, id);
      if (desc) card += '<p class="np-desc">' + esc(desc) + '</p>';
      const c = id !== 'off' && s.contents[id];
      if (c) card += '<div class="np-curve">' + renderGraph(F.settingsFor(F.parse(c.content), cls), { mini: true }) + '</div>';
      card += renderQuickChips(s, cls);
    } else {
      card = '<p class="np-label">Nothing is playing</p><p class="np-name">Ready</p>' +
        '<ul class="assign-list">' + F.CLASSES.map(c => '<li><span>' + esc(classLabel(c)) + '</span><span>' + esc(profileName(s, st.assign[c])) + '</span></li>').join('') + '</ul>' +
        '<button class="btn small" data-act="tab" data-tab="outputs">Change outputs</button>';
    }
    return html + '<section class="card now' + (on ? '' : ' is-off') + '">' + card + '</section>';
  }

  function renderQuickChips(s, cls) {
    const st = s.status;
    const list = (s.profiles || []).map(p => [p.id, p.name]).concat([['off', 'Off']]);
    if (list.length < 2) return '';
    return '<div class="chips" role="group" aria-label="Profile for ' + esc(classLabel(cls)) + '">' + list.map(([id, name]) =>
      '<button class="chip" data-act="use" data-id="' + esc(id) + '" data-cls="' + cls + '" aria-pressed="' + (st.assign[cls] === id) + '"' + (s.busy.use ? ' disabled' : '') + '>' + esc(name) + '</button>').join('') + '</div>';
  }

  function meter(labelText, db, kind) {
    const v = num(db);
    let pct;
    if (kind === 'gr') pct = v === null ? 0 : F.clamp(Math.abs(v) / 12 * 100, 0, 100);
    else pct = v === null ? 0 : F.clamp((v + 60) / 60 * 100, 0, 100);
    const val = v === null ? '–' : kind === 'gr' ? (Math.abs(v) < 0.05 ? '0 dB' : '−' + Math.abs(v).toFixed(1) + ' dB') : (v <= -60 ? '−∞' : F.fmtDb(v));
    return '<div class="meter ' + (kind || '') + '"><span class="m-label">' + labelText + '</span>' +
      '<div class="m-track"><div class="m-mask" style="width:' + (100 - pct).toFixed(1) + '%"></div></div>' +
      '<span class="m-val">' + val + '</span></div>';
  }

  function renderLive(s) {
    const st = s.status;
    if (!st || !st.engine.loaded) return '';
    let html = '<section class="sec"><h2>Live</h2>';
    if (!st.instances.length) {
      return html + '<p class="empty">Nothing is playing. Meters appear here when an app plays audio.</p></section>';
    }
    st.instances.forEach(i => {
      const rate = num(i.rate) ? (i.rate / 1000).toFixed(i.rate % 1000 ? 1 : 0) + ' kHz' : '';
      const vol = num(i.volume) !== null ? 'Volume ' + Math.round(F.clamp(i.volume, 0, 1) * 100) + '%' : '';
      const clips = num(i.clips) || 0;
      html += '<article class="card inst">' +
        '<div class="inst-head"><strong>' + esc(classLabel(i.class)) + '</strong><span>' + esc(profileName(s, i.profile)) + '</span></div>' +
        meter('In', i.peak_in_db) + meter('Out', i.peak_out_db) + meter('Limiter', i.gr_db, 'gr') +
        '<div class="inst-foot">' +
        (rate ? '<span>' + rate + '</span>' : '') + (vol ? '<span>' + vol + '</span>' : '') +
        (i.virtualizer && i.virtualizer !== 'off' ? '<span>Virtualizer: ' + esc(VZ_LABELS[i.virtualizer] || i.virtualizer) + '</span>' : '') +
        '<span>CPU ' + (num(i.cpu_pct) !== null ? i.cpu_pct.toFixed(1) : '–') + '%</span>' +
        '<span class="' + (clips ? 'clip' : '') + '">' + (clips === 1 ? '1 clip' : clips + ' clips') + '</span>' +
        '</div></article>';
    });
    return html + '</section>';
  }

  function renderWarnings(s) {
    const st = s.status;
    if (!st || !st.warnings.length) return '';
    return '<section class="sec"><h2>Warnings</h2><ul class="warns">' + st.warnings.map(w => '<li>' + esc(w) + '</li>').join('') + '</ul></section>';
  }

  /* ---------- Outputs ---------- */

  function outputsRegions(s) {
    return [['alert', renderAlerts(s)], ['outputs', renderOutputs(s)]];
  }

  function profileOptions(s, selected, includeOff) {
    const list = (s.profiles || []).map(p => [p.id, p.name]);
    if (selected && selected !== 'off' && !list.some(([id]) => id === selected)) list.push([selected, selected + ' (missing)']);
    if (includeOff) list.push(['off', 'Off, no processing']);
    return list.map(([id, name]) => '<option value="' + esc(id) + '"' + (id === selected ? ' selected' : '') + '>' + esc(name) + '</option>').join('');
  }

  function renderOutputs(s) {
    const st = s.status;
    let html = '<header class="top"><div><h1>Outputs</h1><p class="sub">Pick the profile each output uses. Changes apply right away.</p></div></header>';
    if (!st) return html + (s.bridge ? '<p class="empty">Reading outputs…</p>' : '');
    html += '<div class="card rows">';
    F.CLASSES.forEach(c => {
      const playing = st.active_class === c;
      html += '<div class="out-row"><div class="out-text"><label for="out-' + c + '">' + esc(classLabel(c)) + '</label>' +
        (playing ? '<span class="pill live">Playing</span>' : '') + '<p class="hint">' + esc(F.CLASS_HINTS[c]) + '</p></div>' +
        '<select id="out-' + c + '" class="select" data-sel="use" data-cls="' + c + '"' + (s.busy.use ? ' disabled' : '') + '>' + profileOptions(s, st.assign[c], true) + '</select></div>';
    });
    html += '</div>';
    const pick = s.useAll || ((s.profiles || [])[0] || {}).id || 'off';
    html += '<section class="sec"><h2>Same profile everywhere</h2><div class="card all-row">' +
      '<label class="vh" for="out-all">Profile for every output</label>' +
      '<select id="out-all" class="select" data-sel="use-all">' + profileOptions(s, pick, true) + '</select>' +
      '<button class="btn" data-act="use-all"' + (s.busy.use ? ' disabled' : '') + '>Use everywhere</button></div></section>';
    return html;
  }

  /* ---------- Profiles ---------- */

  function profilesRegions(s) {
    if (s.view === 'editor' && s.editor) return editorRegions(s);
    return [['alert', renderAlerts(s)], ['plist', renderProfileList(s)]];
  }

  function usedBy(s, id) {
    if (!s.status) return [];
    return F.CLASSES.filter(c => s.status.assign[c] === id).map(classLabel);
  }

  function badge(p) {
    if (p.builtin && p.overridden) return '<span class="badge mod">Modified</span>';
    if (p.builtin) return '<span class="badge">Built-in</span>';
    return '<span class="badge own">Custom</span>';
  }

  function renderProfileList(s) {
    let html = '<header class="top"><div><h1>Profiles</h1><p class="sub">Tap a profile to edit it.</p></div></header>' +
      '<div class="actions"><button class="btn primary" data-act="new">New profile</button>' +
      '<button class="btn" data-act="import">Import</button><button class="btn" data-act="autoeq">AutoEQ</button></div>';
    if (s.profilesErr) html += alertCard('bad', 'Couldn’t list profiles', s.profilesErr);
    if (!s.profiles) return html + (s.bridge && !s.profilesErr ? '<p class="empty">Loading profiles…</p>' : '');
    if (!s.profiles.length) return html + '<p class="empty">No profiles yet. Create one, or import one from text or AutoEQ.</p>';
    html += '<ul class="card plist">';
    s.profiles.forEach(p => {
      const used = usedBy(s, p.id);
      html += '<li><button class="p-row" data-act="open" data-id="' + esc(p.id) + '"><span class="p-main">' +
        '<span class="p-name">' + esc(p.name) + '</span>' +
        (p.description ? '<span class="p-desc">' + esc(p.description) + '</span>' : '') +
        (used.length ? '<span class="p-used">On ' + esc(used.join(', ')) + '</span>' : '') +
        '</span>' + badge(p) + '</button></li>';
    });
    return html + '</ul>';
  }

  /* ---------- Editor ---------- */

  function editorRegions(s) {
    const ed = s.editor;
    const regions = [['alert', renderAlerts(s)], ['ed-head', renderEdHead(s)]];
    if (ed.loading) return regions.concat([['ed-body', '<p class="empty">Loading profile…</p>']]);
    if (ed.error || !ed.doc) return regions.concat([['ed-body', alertCard('bad', 'Couldn’t open this profile', ed.error || '')]]);
    const st = F.settingsFor(ed.doc, ed.scope);
    return regions.concat([
      ['ed-scope', renderScope(s)],
      ['ed-graph', renderEdGraph(s, st)],
      ['ed-eq', renderEq(s)],
      ['ed-level', renderLevel(s, st)],
      ['ed-bass', renderBass(s, st)],
      ['ed-space', renderSpace(s, st)],
      ['ed-meta', renderMeta(s)],
    ]);
  }

  function renderEdHead(s) {
    const ed = s.editor;
    const name = ed.doc ? (F.getRaw(ed.doc, null, 'name') || ed.id) : profileName(s, ed.id);
    let state = '';
    if (ed.saveErr) state = '<span class="save bad" role="alert">Not saved</span>';
    else if (ed.saving || ed.dirty) state = '<span class="save">Saving…</span>';
    else if (ed.savedAt) state = '<span class="save ok">Saved</span>';
    const p = { builtin: ed.builtin, overridden: ed.overridden };
    let html = '<header class="ed-top"><button class="icon-btn" data-act="back" aria-label="Back to profiles">' + icon('back') + '</button>' +
      '<div class="ed-title"><h1>' + esc(name) + '</h1><p class="sub">' + esc(ed.id) + (ed.doc ? ' ' + badge(p) : '') + '</p></div>' + state + '</header>';
    if (ed.saveErr) html += alertCard('bad', 'Couldn’t save', ed.saveErr);
    if (ed.doc && ed.builtin && !ed.overridden) {
      html += '<p class="note">This is a built-in profile. Your first change saves your own copy under the same id, and you can restore the original at any time.</p>';
    } else if (ed.doc && ed.builtin && ed.overridden) {
      html += '<div class="note row-note"><span>You’ve changed this built-in profile.</span><button class="btn small" data-act="restore">Restore built-in</button></div>';
    }
    return html;
  }

  function renderScope(s) {
    const ed = s.editor;
    const chips = [['', 'All outputs']].concat(F.CLASSES.map(c => [c, classLabel(c)]));
    let html = '<div class="scope" role="group" aria-label="Which output to edit">';
    chips.forEach(([c, l]) => {
      const sel = (ed.scope || '') === c;
      const has = c && F.overriddenKeys(ed.doc, c).length > 0;
      html += '<button class="chip" data-act="scope" data-cls="' + c + '" aria-pressed="' + sel + '">' + esc(l) +
        (has ? '<span class="ovr-dot" title="Has its own settings"></span>' : '') + '</button>';
    });
    html += '</div><p class="hint scope-hint">' + (ed.scope
      ? 'Changes here apply only to ' + esc(classLabel(ed.scope)) + '. A dot marks a setting that differs from All outputs.'
      : 'Changes apply to every output, except settings an output overrides.') + '</p>';
    return html;
  }

  function renderEdGraph(s, st) {
    const ed = s.editor;
    const nodes = [];
    for (let i = 1; i <= F.EQ_SLOTS; i++) {
      const b = st['eq' + i];
      if (b) nodes.push({ slot: i, band: b, own: !!ed.scope && F.hasKey(ed.doc, ed.scope, 'eq' + i) });
    }
    const pre = st.bypass ? 0 : F.effectivePreamp(st);
    return '<div class="card graph"><div class="graph-head"><span>' + (st.bypass ? 'Bypassed: audio passes untouched' : 'Response' + (ed.scope ? ' on ' + esc(classLabel(ed.scope)) : '')) + '</span>' +
      '<span class="dim">Level ' + F.fmtDb(pre) + (st.auto_preamp && !st.bypass ? ', auto' : '') + '</span></div>' +
      renderGraph(st, { nodes, open: ed.open }) + '</div>';
  }

  function ovrMark(ed, key) {
    if (!ed.scope) {
      // Editing All outputs: say which outputs keep their own value, since a change here
      // doesn't reach them. Lead with the output that's playing.
      const over = F.CLASSES.filter(c => F.hasKey(ed.doc, c, key));
      if (!over.length) return '';
      const active = S.status && S.status.active_class;
      const target = over.includes(active) ? active : over[0];
      const live = target === active;
      return '<span class="ovr-other' + (live ? ' live' : '') + '">' +
        esc((live ? 'Not used on ' + classLabel(active) + ' (playing now): it has its own setting' : 'Own setting on ' + over.map(classLabel).join(', '))) +
        ' <button class="link" data-act="scope" data-cls="' + target + '">Edit ' + esc(classLabel(target)) + '</button></span>';
    }
    if (!F.hasKey(ed.doc, ed.scope, key)) return '';
    return '<span class="ovr" title="Differs from All outputs"><span class="ovr-dot"></span><button class="link" data-act="reset" data-key="' + key + '">Reset</button></span>';
  }

  function sliderRow(ed, st, key, labelText, hint, extra) {
    const spec = F.KEYS[key];
    const v = st[key];
    return '<div class="row"><div class="row-head"><label for="in-' + key + '">' + esc(labelText) + '</label>' + ovrMark(ed, key) +
      '<output data-out="' + key + '">' + esc(fmtSetting(key, v)) + '</output></div>' +
      '<input type="range" id="in-' + key + '" data-in="' + key + '" min="' + spec.min + '" max="' + spec.max + '" step="' + spec.step + '" value="' + v + '" style="' + fill(spec.min, spec.max, v) + '">' +
      (hint ? '<p class="hint">' + esc(hint) + '</p>' : '') + (extra || '') + '</div>';
  }

  function switchRow(ed, on, key, act, labelText, hint) {
    return '<div class="row sw"><div class="row-text"><span class="row-label" id="lb-' + key + '">' + esc(labelText) + '</span>' + ovrMark(ed, key) +
      (hint ? '<p class="hint">' + esc(hint) + '</p>' : '') + '</div>' +
      switchBtn(on, 'data-act="' + act + '" data-key="' + key + '" aria-labelledby="lb-' + key + '"') + '</div>';
  }

  function segRow(ed, st, key, labelText, labels, hint) {
    const spec = F.KEYS[key];
    return '<div class="row"><div class="row-head"><span class="row-label" id="lb-' + key + '">' + esc(labelText) + '</span>' + ovrMark(ed, key) + '</div>' +
      '<div class="seg" role="group" aria-labelledby="lb-' + key + '">' + spec.values.map(v =>
        '<button data-act="set-enum" data-key="' + key + '" data-value="' + v + '" aria-pressed="' + (st[key] === v) + '">' + esc(labels[v] || v) + '</button>').join('') + '</div>' +
      (hint ? '<p class="hint">' + esc(hint) + '</p>' : '') + '</div>';
  }

  function renderLevel(s, st) {
    const ed = s.editor;
    let html = '<section class="sec"><h2>Level</h2><div class="card rows">';
    html += sliderRow(ed, st, 'preamp', 'Preamp', 'Gain before everything else.');
    html += switchRow(ed, !!st.auto_preamp, 'auto_preamp', 'toggle', 'Automatic headroom', 'Lowers the level by half the largest boost so boosts don’t clip.');
    const lim = st.limiter !== 'off';
    html += switchRow(ed, lim, 'limiter', 'toggle-limiter', 'Limiter', 'Catches peaks before they clip, with 1.5 ms look-ahead.');
    if (lim) html += sliderRow(ed, st, 'limiter', 'Limiter ceiling', '');
    html += switchRow(ed, !!st.bypass, 'bypass', 'toggle', 'Bypass', 'Pass audio through untouched.');
    return html + '</div></section>';
  }

  function renderBass(s, st) {
    const ed = s.editor;
    let html = '<section class="sec"><h2>Bass</h2><div class="card rows">';
    html += switchRow(ed, st.hpf > 0, 'hpf', 'toggle-hpf', 'Low cut', 'Removes deep bass that small speakers can’t play (24 dB per octave).');
    if (st.hpf > 0) html += sliderRow(ed, st, 'hpf', 'Low cut below', '');
    html += segRow(ed, st, 'bass', 'Bass boost', { off: 'Off', shelf: 'Shelf', virtual: 'Virtual', both: 'Both' },
      'Shelf lifts the low end. Virtual re-creates bass as harmonics a small speaker can play.');
    if (st.bass === 'shelf' || st.bass === 'both') {
      html += sliderRow(ed, st, 'bass_gain', 'Shelf boost', '');
      html += sliderRow(ed, st, 'bass_freq', 'Shelf frequency', '');
    }
    if (st.bass === 'virtual' || st.bass === 'both') {
      html += sliderRow(ed, st, 'vb_amount', 'Virtual bass amount', '');
      html += sliderRow(ed, st, 'vb_cutoff', 'Re-create bass below', '');
    }
    return html + '</div></section>';
  }

  const VZ_LABELS = { off: 'Off', studio: 'Studio', room: 'Room', live: 'Live', warm: 'Warm' };
  const VZ_IGNORED = ['speaker', 'other']; /* the engine turns it off there */

  function renderSpace(s, st) {
    const ed = s.editor;
    let html = '<section class="sec"><h2>Stereo and loudness</h2><div class="card rows">';
    html += sliderRow(ed, st, 'width', 'Stereo width', '100% leaves it unchanged, 0% is mono. Above 100%, bass stays centred.');
    const vzIgnored = VZ_IGNORED.includes(ed.scope);
    if (vzIgnored) {
      html += '<div class="row"><div class="row-head"><span class="row-label">Virtualizer</span></div>' +
        '<p class="hint">For headphones only: ' + esc(classLabel(ed.scope)) + ' always plays without it.</p></div>';
    } else {
      html += segRow(ed, st, 'virtualizer', 'Virtualizer', VZ_LABELS,
        'For headphones: plays the music through two virtual speakers in front of you. Studio: a dry, treated room, speakers at ±45°. Room: a living room, speakers at ±30°. Live: the same room with more of its sound. Warm: Live with the darker tone of a real speaker in front of you. Replaces crossfeed while on; works at 44.1 and 48 kHz.' +
        (ed.scope ? '' : ' The phone speaker ignores it.'));
    }
    html += segRow(ed, st, 'crossfeed', 'Crossfeed', { off: 'Off', default: 'Default', cmoy: 'Cmoy', jmeier: 'Jmeier' },
      !vzIgnored && st.virtualizer && st.virtualizer !== 'off'
        ? 'Used only where the virtualizer can’t run (sample rates other than 44.1 and 48 kHz).'
        : 'For headphones: blends a little of each channel into the other, like speakers in a room. Default and Cmoy are mild, Jmeier is strongest.');
    html += sliderRow(ed, st, 'loudness', 'Loudness', 'Adds bass and treble as the volume goes down.');
    return html + '</div></section>';
  }

  function bandSlider(slot, field, b) {
    if (field === 'freq') return Math.round(Math.log(b.freq / 20) / LOGSPAN * 1000);
    if (field === 'q') return Math.round(Math.log(b.q / 0.1) / Math.log(100) * 100);
    return b.gain;
  }

  function fromBandSlider(field, v) {
    if (field === 'freq') return sig3(20 * Math.pow(1000, F.clamp(v, 0, 1000) / 1000));
    if (field === 'q') return F.round(0.1 * Math.pow(100, F.clamp(v, 0, 100) / 100), 2);
    return F.round(v, 1);
  }

  function bandSub(b) {
    if (!b) return 'Off';
    return F.BAND_LABELS[b.type];
  }

  function renderEq(s) {
    const ed = s.editor;
    let html = '<section class="sec"><div class="sec-head"><h2>Equalizer</h2></div>' +
      '<p class="hint">Ten bands. Slide to boost or cut, or drag the points on the graph. Tap a frequency for type, frequency and Q.</p><div class="card bands">';
    for (let i = 1; i <= F.EQ_SLOTS; i++) {
      const key = 'eq' + i;
      const b = bandAt(ed, i);
      const open = ed.open === i;
      const freq = b ? b.freq : F.GRAPHIC_FREQS[i - 1];
      const gain = b ? b.gain : 0;
      const pass = isPass(b);
      html += '<div class="band' + (open ? ' open' : '') + (b ? '' : ' empty') + '">' +
        '<div class="band-main"><button class="band-label" data-act="band-open" data-slot="' + i + '" aria-expanded="' + open + '" aria-controls="bd-' + i + '">' +
        '<span class="band-num">' + i + '</span><span class="band-text"><span class="band-f">' + F.fmtFreq(freq) + '</span><span class="band-t">' + esc(bandSub(b)) + '</span></span></button>' +
        '<span class="dot-slot">' + (ed.scope && F.hasKey(ed.doc, ed.scope, key) ? '<span class="ovr-dot" title="Differs from All outputs"></span>' : '') + '</span>' +
        '<input type="range" min="-15" max="15" step="0.5" value="' + gain + '" style="' + fill(-15, 15, pass ? 0 : gain) + '" data-band-in="' + i + '" data-field="gain" aria-label="Band ' + i + ' gain"' + (pass ? ' disabled' : '') + '>' +
        '<output data-out="eq' + i + '">' + (pass ? '' : F.fmtDb(gain)) + '</output></div>' +
        (open ? renderBandDetail(ed, i, b) : '') + '</div>';
    }
    return html + '</div></section>';
  }

  function renderBandDetail(ed, slot, b) {
    const key = 'eq' + slot;
    const cur = b || { type: 'peak', freq: F.GRAPHIC_FREQS[slot - 1], gain: 0, q: F.GRAPHIC_Q };
    const pass = isPass(b);
    const field = (f, labelText, min, max, step, unit, value) =>
      '<div class="field"><label for="bn-' + slot + f + '">' + labelText + '</label>' +
      '<input type="range" min="' + min + '" max="' + max + '" step="' + step + '" value="' + bandSlider(slot, f, cur) + '" style="' + fill(min, max, bandSlider(slot, f, cur)) + '" data-band-in="' + slot + '" data-field="' + f + '" data-part="detail" aria-label="Band ' + slot + ' ' + labelText.toLowerCase() + '">' +
      '<span class="num-wrap"><input type="number" id="bn-' + slot + f + '" class="num-in" inputmode="decimal" step="any" value="' + value + '" data-band-num="' + slot + '" data-field="' + f + '"><span class="unit">' + unit + '</span></span></div>';
    let html = '<div class="band-detail" id="bd-' + slot + '"><div class="seg wrap" role="group" aria-label="Band ' + slot + ' type">' +
      F.BAND_TYPES.map(t => '<button data-act="band-type" data-slot="' + slot + '" data-type="' + t + '" aria-pressed="' + (!!b && b.type === t) + '">' + F.BAND_LABELS[t] + '</button>').join('') + '</div>';
    html += field('freq', 'Frequency', 0, 1000, 1, 'Hz', F.round(cur.freq, 1));
    if (!pass) html += field('gain', 'Gain', -15, 15, 0.1, 'dB', F.round(cur.gain, 2));
    html += field('q', 'Q', 0, 100, 1, '', F.round(cur.q, 2));
    let action = '';
    if (ed.scope) {
      if (F.hasKey(ed.doc, ed.scope, key)) action = '<button class="btn small" data-act="reset" data-key="' + key + '">Use the All outputs band</button>';
      else if (b) action = '<button class="btn small" data-act="band-flat" data-slot="' + slot + '">Turn off for ' + esc(classLabel(ed.scope)) + '</button>';
    } else if (b) {
      action = '<button class="btn small" data-act="band-clear" data-slot="' + slot + '">Clear band</button>';
    }
    return html + (action ? '<div class="detail-actions">' + action + '</div>' : '') + '</div>';
  }

  function renderMeta(s) {
    const ed = s.editor;
    const name = F.getRaw(ed.doc, null, 'name') || '';
    const desc = F.getRaw(ed.doc, null, 'description') || '';
    let html = '<section class="sec"><h2>Details</h2><div class="card rows">' +
      '<div class="row"><label class="row-label" for="meta-name">Name</label><input class="text" id="meta-name" data-meta="name" maxlength="120" value="' + esc(name) + '" placeholder="' + esc(ed.id) + '"></div>' +
      '<div class="row"><label class="row-label" for="meta-description">Description</label><input class="text" id="meta-description" data-meta="description" maxlength="120" value="' + esc(desc) + '" placeholder="What this profile is for"></div>' +
      '</div><div class="actions"><button class="btn" data-act="duplicate">Duplicate</button><button class="btn" data-act="export">Export text</button>';
    if (!ed.builtin) html += '<button class="btn danger" data-act="delete">Delete</button>';
    else if (ed.overridden) html += '<button class="btn danger" data-act="restore">Restore built-in</button>';
    return html + '</div></section>';
  }

  /* ---------- Tools ---------- */

  function toolsRegions(s) {
    return [['alert', renderAlerts(s)], ['tools', renderTools(s)]];
  }

  function renderTools(s) {
    let html = '<header class="top"><div><h1>Tools</h1><p class="sub">Checks and recovery.</p></div></header>';
    html += '<section class="sec"><div class="sec-head"><h2>Checks</h2><button class="btn small" data-act="doctor"' + (s.busy.doctor || !s.bridge ? ' disabled' : '') + '>' + (s.busy.doctor ? 'Checking…' : 'Run again') + '</button></div>';
    if (s.doctorErr) html += alertCard('bad', 'Couldn’t run the checks', s.doctorErr);
    if (s.doctor) {
      const bad = s.doctor.filter(c => !c.ok).length;
      html += '<p class="hint">' + (bad ? bad + ' of ' + s.doctor.length + ' checks need attention.' : 'All ' + s.doctor.length + ' checks passed.') + '</p>';
      html += '<ul class="card checks">' + s.doctor.map(c => '<li class="check ' + (c.ok ? 'ok' : 'bad') + '">' + icon(c.ok ? 'check' : 'cross') +
        '<div><strong>' + esc(c.name) + '</strong>' + (c.detail ? '<p class="hint">' + esc(c.detail) + '</p>' : '') + '</div></li>').join('') + '</ul>';
    } else if (s.busy.doctor) {
      html += '<p class="empty">Running checks…</p>';
    }
    html += '</section>';
    const dis = !s.bridge ? ' disabled' : '';
    html += '<section class="sec"><h2>Recovery</h2><div class="card rows">' +
      '<div class="row tool"><div class="row-text"><span class="row-label">Apply settings</span><p class="hint">Rebuilds the engine config from your profiles and outputs.</p></div><button class="btn" data-act="apply"' + (s.busy.apply ? ' disabled' : dis) + '>Apply</button></div>' +
      '<div class="row tool"><div class="row-text"><span class="row-label">Restart audio</span><p class="hint">Restarts the audio service and HAL. Audio stops for about 3 seconds.</p></div><button class="btn" data-act="restart"' + (s.busy.restart ? ' disabled' : dis) + '>Restart</button></div>' +
      '<div class="row tool"><div class="row-text"><span class="row-label">Safe mode</span><p class="hint">Puts the stock effects config back until you reboot. Use it if audio breaks.</p></div><button class="btn danger" data-act="safe"' + (s.busy.safe ? ' disabled' : dis) + '>Turn on</button></div>' +
      '</div></section>';
    const st = s.status;
    if (st) {
      html += '<section class="sec"><h2>About</h2><div class="card rows about">' +
        '<div class="kv"><span>Module</span><span>' + esc(st.module.version || 'unknown') + '</span></div>' +
        '<div class="kv"><span>Engine</span><span>' + (st.engine.loaded ? esc(st.engine.version || 'unknown') : 'Not loaded') + '</span></div>' +
        (num(st.engine.uptime_s) !== null ? '<div class="kv"><span>Engine running for</span><span>' + fmtUptime(st.engine.uptime_s) + '</span></div>' : '') +
        (num(st.engine.pid) !== null ? '<div class="kv"><span>Audio HAL process</span><span>' + st.engine.pid + '</span></div>' : '') +
        '</div></section>';
    }
    return html;
  }

  /* ---------- modal ---------- */

  function renderModal(s) {
    const m = s.modal;
    if (!m) return '';
    let title = '', body = '', submit = '', danger = false;
    const idField = () => {
      const err = idProblem(m.id);
      return '<label class="field-label" for="m-id">Id</label><input class="text" id="m-id" data-model="id" value="' + esc(m.id) + '" autocapitalize="off" autocomplete="off" spellcheck="false" maxlength="32">' +
        '<p class="hint" data-live="id-err">' + esc(m.id ? err || 'Saved as ' + m.id + '.conf' : 'Lowercase letters, digits, - and _.') + '</p>';
    };
    if (m.kind === 'confirm') {
      title = m.title; body = '<p>' + esc(m.body) + '</p>'; submit = m.confirm; danger = !!m.danger;
    } else if (m.kind === 'new' || m.kind === 'duplicate') {
      title = m.kind === 'new' ? 'New profile' : 'Duplicate profile';
      body = '<label class="field-label" for="m-name">Name</label><input class="text" id="m-name" data-model="name" value="' + esc(m.name) + '" maxlength="120" placeholder="Night listening">' + idField();
      submit = m.kind === 'new' ? 'Create profile' : 'Duplicate';
    } else if (m.kind === 'import') {
      title = 'Import profile text';
      body = '<label class="field-label" for="m-text">Profile text</label><textarea id="m-text" class="text area" data-model="text" rows="9" spellcheck="false" placeholder="name=My profile&#10;eq1=peak 100 3 1">' + esc(m.text) + '</textarea>' +
        '<p class="hint" data-live="bytes">' + bytesHint(m.text) + '</p>' + idField();
      submit = 'Import';
    } else if (m.kind === 'autoeq') {
      title = 'Import from AutoEQ';
      body = '<label class="field-label" for="m-name">Headphone name</label><input class="text" id="m-name" data-model="name" value="' + esc(m.name) + '" maxlength="120" placeholder="Sony WH-1000XM4">' +
        '<label class="field-label" for="m-text">ParametricEQ.txt</label><textarea id="m-text" class="text area" data-model="text" rows="7" spellcheck="false" placeholder="Preamp: -6.4 dB&#10;Filter 1: ON LSC Fc 105 Hz Gain 5.5 dB Q 0.70">' + esc(m.text) + '</textarea>' +
        '<div data-live="report">' + renderAutoEqReport(m) + '</div>' + idField();
      submit = 'Create profile';
    } else if (m.kind === 'export') {
      title = 'Export ' + m.id;
      body = '<p class="hint">Copy this text to back up or share the profile. Import it on another phone with Import text.</p>' +
        '<textarea class="text area" rows="12" readonly spellcheck="false" aria-label="Profile text">' + esc(m.text) + '</textarea>';
      return sheet(title, body, '<button class="btn" data-act="copy">Copy</button><button class="btn primary" data-act="modal-close">Done</button>');
    }
    const err = m.error ? '<p class="form-err" role="alert">' + esc(m.error) + '</p>' : '';
    return sheet(title, body + err, '<button class="btn" data-act="modal-close">Cancel</button>' +
      '<button class="btn ' + (danger ? 'danger-solid' : 'primary') + '" data-act="modal-submit"' + (m.busy ? ' disabled' : '') + '>' + esc(m.busy ? 'Saving…' : submit) + '</button>');
  }

  function sheet(title, body, actions) {
    return '<div class="scrim" data-act="modal-close"></div><div class="sheet" role="dialog" aria-modal="true" aria-labelledby="sheet-title">' +
      '<h2 id="sheet-title">' + esc(title) + '</h2>' + body + '<div class="sheet-actions">' + actions + '</div></div>';
  }

  function bytesHint(text) {
    const n = F.byteLength(String(text || ''));
    return n + ' of ' + F.MAX_PROFILE_BYTES + ' bytes' + (n > F.MAX_PROFILE_BYTES ? ', too large' : '');
  }

  function renderAutoEqReport(m) {
    if (!String(m.text || '').trim()) return '<p class="hint">Paste the contents of a ParametricEQ.txt file from AutoEQ.</p>';
    const r = F.autoEqToProfile(m.text, m.name || 'AutoEQ');
    const rep = r.report;
    if (!rep.found) return '<p class="form-err">No filters found. Lines should look like “Filter 1: ON PK Fc 100 Hz Gain 3 dB Q 1.0”.</p>';
    const items = ['Uses ' + rep.used + ' of ' + rep.found + ' filters' + (rep.preamp !== null ? ', preamp ' + F.fmtDb(rep.preamp) : '') + '.'];
    if (rep.dropped.length) items.push('Left out, Overtone has 10 bands: ' + rep.dropped.join(', ') + '.');
    if (rep.unsupported.length) items.push('Not supported: ' + rep.unsupported.join(', ') + '.');
    if (rep.off.length) items.push('Switched off in the file: ' + rep.off.join(', ') + '.');
    if (rep.clamped.length) items.push('Limited to Overtone’s range: ' + rep.clamped.join(', ') + '.');
    const st = F.settingsFor(F.parse(r.text), null);
    return '<div class="report"><ul>' + items.map((t, i) => '<li' + (i ? ' class="warn"' : '') + '>' + esc(t) + '</li>').join('') + '</ul>' +
      '<div class="np-curve">' + renderGraph(st, { mini: true }) + '</div></div>';
  }

  // Update the parts of an open modal that depend on what's being typed, without re-rendering inputs.
  function modalLive() {
    const m = S.modal;
    if (!m || !hasDom) return;
    const box = document.getElementById('modal-root');
    if (!m.idTouched && (m.kind === 'new' || m.kind === 'duplicate' || m.kind === 'import' || m.kind === 'autoeq')) {
      m.id = autoIdFor(m);
      const idIn = box.querySelector('[data-model="id"]');
      if (idIn) idIn.value = m.id;
    }
    const idErr = box.querySelector('[data-live="id-err"]');
    if (idErr) idErr.textContent = m.id ? idProblem(m.id) || 'Saved as ' + m.id + '.conf' : 'Lowercase letters, digits, - and _.';
    const bytes = box.querySelector('[data-live="bytes"]');
    if (bytes) bytes.textContent = bytesHint(m.text);
    const rep = box.querySelector('[data-live="report"]');
    if (rep) rep.innerHTML = renderAutoEqReport(m);
  }

  /* ---------- DOM patching ---------- */

  function viewRegions(s) {
    if (s.tab === 'outputs') return outputsRegions(s);
    if (s.tab === 'profiles') return profilesRegions(s);
    if (s.tab === 'tools') return toolsRegions(s);
    return homeRegions(s);
  }

  function focusKey(el) {
    if (!el || !el.dataset) return '';
    return el.tagName + '|' + (el.id || '') + '|' + Object.keys(el.dataset).sort().map(k => k + '=' + el.dataset[k]).join('|');
  }

  // Replace only regions whose HTML changed; `lock` names a region being dragged.
  function patchRegions(container, regions, lock) {
    const active = document.activeElement;
    const fk = active && container.contains(active) ? focusKey(active) : '';
    const sel = fk && typeof active.selectionStart === 'number' ? [active.selectionStart, active.selectionEnd] : null;
    const layout = regions.map(r => r[0]).join('|');
    if (container.dataset.layout !== layout) {
      container.innerHTML = regions.map(([n]) => '<div class="region" data-region="' + n + '"></div>').join('');
      container.dataset.layout = layout;
    }
    regions.forEach(([n, html]) => {
      if (n === lock) return;
      const el = container.querySelector('[data-region="' + n + '"]');
      if (el && el._html !== html) { el.innerHTML = html; el._html = html; }
    });
    if (fk && !container.contains(document.activeElement)) {
      const again = Array.prototype.find.call(container.querySelectorAll('input,button,select,textarea'), e => focusKey(e) === fk);
      if (again) {
        again.focus({ preventScroll: true });
        if (sel) try { again.setSelectionRange(sel[0], sel[1]); } catch (e) { /* not a text input */ }
      }
    }
  }

  function render(lock) {
    if (!hasDom) return;
    const main = document.getElementById('main');
    if (!main) return;
    patchRegions(main, viewRegions(S), lock);
    const nav = document.getElementById('tabs');
    const navHtml = renderNav(S);
    if (nav._html !== navHtml) { nav.innerHTML = navHtml; nav._html = navHtml; }
    const modalRoot = document.getElementById('modal-root');
    const modalHtml = renderModal(S);
    if (modalRoot._html !== modalHtml) {
      const wasOpen = !!modalRoot._html;
      modalRoot.innerHTML = modalHtml;
      modalRoot._html = modalHtml;
      document.body.classList.toggle('modal-open', !!modalHtml);
      if (modalHtml && !wasOpen) {
        const first = modalRoot.querySelector('input:not([readonly]),textarea:not([readonly])') || modalRoot.querySelector('.sheet-actions .btn:last-child');
        if (first) first.focus({ preventScroll: true });
      }
    }
    const t = document.getElementById('toast');
    const toastHtml = renderToast(S);
    if (t._html !== toastHtml) { t.innerHTML = toastHtml; t._html = toastHtml; }
  }

  function scrollTop() { if (hasDom && root.scrollTo) root.scrollTo(0, 0); }

  /* ---------- events ---------- */

  const clicks = {
    tab: d => switchTab(d.tab),
    power: () => setPower(!(S.status && S.status.enabled)),
    use: d => useProfile(d.id, d.cls),
    'use-all': () => {
      const pick = S.useAll || ((S.profiles || [])[0] || {}).id || 'off';
      useProfile(pick, 'all');
    },
    open: d => openEditor(d.id),
    back: () => closeEditor(false),
    scope: d => { if (S.editor) { S.editor.scope = d.cls || null; render(); } },
    'band-open': d => { const ed = S.editor; if (ed) { const n = Number(d.slot); ed.open = ed.open === n ? null : n; render(); } },
    'band-type': d => { editBand(Number(d.slot), { type: d.type }); render(); },
    'band-clear': d => { if (S.editor && !S.editor.scope) { resetKey('eq' + Number(d.slot)); render(); } },
    'band-flat': d => {
      const ed = S.editor;
      const b = ed && bandAt(ed, Number(d.slot));
      // eqN=off in the class section drops the band for that output only.
      if (b) { F.setRaw(ed.doc, ed.scope, 'eq' + Number(d.slot), 'off'); changed(); render(); }
    },
    reset: d => { if (F.KEYS[d.key]) { resetKey(d.key); render(); } },
    toggle: d => {
      const ed = S.editor;
      if (!ed || !F.KEYS[d.key] || F.KEYS[d.key].kind !== 'bool') return;
      setKey(d.key, F.settingsFor(ed.doc, ed.scope)[d.key] ? 0 : 1);
      render();
    },
    'toggle-hpf': () => {
      const ed = S.editor;
      if (!ed) return;
      setKey('hpf', F.settingsFor(ed.doc, ed.scope).hpf > 0 ? 0 : 80);
      render();
    },
    'toggle-limiter': () => {
      const ed = S.editor;
      if (!ed) return;
      setKey('limiter', F.settingsFor(ed.doc, ed.scope).limiter === 'off' ? -1 : 'off');
      render();
    },
    'set-enum': d => {
      const spec = F.KEYS[d.key];
      if (spec && spec.kind === 'enum' && spec.values.includes(d.value)) { setKey(d.key, d.value); render(); }
    },
    new: () => openNew(),
    import: () => openImport(),
    autoeq: () => openAutoEq(),
    duplicate: () => openDuplicate(),
    export: () => openExport(),
    delete: () => askDelete(),
    restore: () => askRestore(),
    'modal-close': () => { if (S.modal && !S.modal.busy) { S.modal = null; render(); } },
    'modal-submit': () => submitModal(),
    copy: (d, el) => copyExport(el),
    doctor: () => loadDoctor(),
    apply: () => runApply(),
    restart: () => runRestart(),
    safe: () => runSafe(),
  };

  function onClick(e) {
    const el = e.target.closest('[data-act]');
    if (!el || el.disabled) return;
    if (drag && drag.moved) return;
    const h = clicks[el.dataset.act];
    if (h) { e.preventDefault(); h(el.dataset, el); }
  }

  function setOutput(input, text) {
    const row = input.closest('.row, .band-main, .field');
    const out = row && row.querySelector('output');
    if (out) out.textContent = text;
  }

  function onInput(e) {
    const t = e.target;
    const d = t.dataset || {};
    if (d.in && F.KEYS[d.in]) {
      const v = parseFloat(t.value);
      setKey(d.in, v);
      setFill(t);
      setOutput(t, fmtSetting(d.in, F.typed(d.in, String(v))));
      liveRender(t);
    } else if (d.bandIn) {
      const slot = Number(d.bandIn);
      const field = d.field;
      if (!['gain', 'freq', 'q'].includes(field)) return;
      const v = fromBandSlider(field, parseFloat(t.value));
      editBand(slot, { [field]: v });
      setFill(t);
      const fieldEl = t.closest('.field');
      if (fieldEl) {
        const n = fieldEl.querySelector('.num-in');
        if (n) n.value = v;
      } else {
        setOutput(t, F.fmtDb(v));
      }
      liveRender(t);
    } else if (d.model && S.modal) {
      if (!['id', 'name', 'text'].includes(d.model)) return;
      S.modal[d.model] = t.value;
      if (d.model === 'id') S.modal.idTouched = true;
      S.modal.error = null;
      modalLive();
    }
  }

  function liveRender(t) {
    const r = t.closest('[data-region]');
    render(r ? r.dataset.region : null);
  }

  function onChange(e) {
    const t = e.target;
    const d = t.dataset || {};
    if (d.in || d.bandIn) { render(); return; }
    if (d.bandNum) {
      const v = parseFloat(t.value);
      if (isFinite(v) && ['gain', 'freq', 'q'].includes(d.field)) editBand(Number(d.bandNum), { [d.field]: v });
      render();
    } else if (d.meta === 'name' || d.meta === 'description') {
      setMeta(d.meta, t.value);
      render();
    } else if (d.sel === 'use') {
      useProfile(t.value, d.cls);
    } else if (d.sel === 'use-all') {
      S.useAll = t.value;
    }
  }

  function onKey(e) {
    if (!S.modal) return;
    if (e.key === 'Escape') { e.preventDefault(); clicks['modal-close'](); }
    else if (e.key === 'Enter' && e.target.tagName === 'INPUT') { e.preventDefault(); submitModal(); }
  }

  /* Graph dragging: horizontal moves frequency, vertical moves gain (not for pass filters). */
  let drag = null;
  function onPointerDown(e) {
    const node = e.target.closest && e.target.closest('[data-node]');
    if (!node || !S.editor) return;
    const region = node.closest('[data-region]');
    drag = { slot: Number(node.dataset.node), id: e.pointerId, region, x0: e.clientX, y0: e.clientY, moved: false };
    try { region.setPointerCapture(e.pointerId); } catch (err) { /* older WebView */ }
    e.preventDefault();
  }
  function onPointerMove(e) {
    if (!drag || e.pointerId !== drag.id) return;
    if (!drag.moved && Math.hypot(e.clientX - drag.x0, e.clientY - drag.y0) < 4) return;
    drag.moved = true;
    const svg = drag.region.querySelector('svg');
    const ed = S.editor;
    if (!svg || !ed) return;
    const r = svg.getBoundingClientRect();
    const x = (e.clientX - r.left) / r.width * G.W;
    const y = (e.clientY - r.top) / r.height * G.H;
    const b = bandAt(ed, drag.slot);
    const patch = { freq: sig3(xToFreq(x, G)) };
    if (!isPass(b)) patch.gain = F.round(yToDb(y, G), 1);
    editBand(drag.slot, patch);
    ed.open = drag.slot;
    render();
  }
  function onPointerUp(e) {
    if (!drag || e.pointerId !== drag.id) return;
    const d = drag;
    try { d.region.releasePointerCapture(e.pointerId); } catch (err) { /* ignore */ }
    if (!d.moved && S.editor && e.type === 'pointerup') S.editor.open = S.editor.open === d.slot ? null : d.slot;
    // Let the click that follows this pointerup see the drag, then clear it.
    later(() => { if (drag === d) drag = null; }, 0);
    render();
  }

  function onVisibility() {
    if (document.visibilityState === 'hidden') { clearTimeout(pollTimer); pollTimer = null; flushSave(); return; }
    if (S.tab === 'home' || S.tab === 'outputs') loadStatus();
    schedulePoll();
  }

  function onPop() {
    if (S.modal && !S.modal.busy) {
      S.modal = null;
      if (S.view === 'editor' && root.history.pushState) root.history.pushState({ ot: 'editor' }, '');
      render();
      return;
    }
    if (S.view === 'editor') closeEditor(true);
  }

  function boot() {
    S.bridge = bridgeAvailable();
    document.addEventListener('click', onClick);
    document.addEventListener('input', onInput);
    document.addEventListener('change', onChange);
    document.addEventListener('keydown', onKey);
    document.addEventListener('pointerdown', onPointerDown);
    document.addEventListener('pointermove', onPointerMove);
    document.addEventListener('pointerup', onPointerUp);
    document.addEventListener('pointercancel', onPointerUp);
    document.addEventListener('visibilitychange', onVisibility);
    root.addEventListener('popstate', onPop);
    render();
    if (!S.bridge) return;
    loadProfiles();
    loadStatus().then(schedulePoll);
  }

  /* ---------- test hooks ---------- */

  return {
    boot,
    // pure renderers
    esc, normStatus, normProfiles, renderAlerts, renderNav, renderHero, renderLive, renderWarnings,
    renderOutputs, renderProfileList, renderEdHead, renderScope, renderEdGraph, renderEq, renderLevel,
    renderBass, renderSpace, renderMeta, renderTools, renderModal, renderAutoEqReport, renderGraph, viewRegions,
    fmtSetting, fmtUptime, fromBandSlider, bandSlider,
    // state and actions, for driving the app without a DOM
    get state() { return S; },
    reset() { S = initialState(); clearTimeout(saveTimer); saveTimer = null; saving = null; saveAgain = false; },
    setExec(fn) { execImpl = fn; },
    loadStatus, loadProfiles, loadDoctor, openEditor, closeEditor, switchTab, setPower, useProfile,
    setKey, resetKey, setMeta, editBand, flushSave, submitModal, modalContent, idProblem,
    openNew, openDuplicate, openImport, openAutoEq, openExport, clicks,
  };
});
