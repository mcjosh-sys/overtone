/*
 * A fake overtone.sh for tests and the browser preview. It follows docs/config-format.md:
 * commands, exit codes and the JSON shapes. Commands arrive exactly as the WebUI builds them.
 */
(function (root) {
  'use strict';

  const CLI = 'sh /data/adb/modules/overtone/common/overtone.sh';
  const CLASSES = ['speaker', 'headphone', 'bluetooth', 'sco', 'other'];

  const BUILTINS = {
    balanced: 'name=Balanced\ndescription=Gentle clarity for every output\neq1=lowshelf 105 1.5 0.707\neq2=peak 3200 1 1.2\nlimiter=-1\n',
    bass: 'name=Bass\ndescription=Deep, punchy low end\nbass=shelf\nbass_freq=105\nbass_gain=6\nlimiter=-1\n\n[speaker]\n# Phone speakers can\'t play deep bass: synthesize it instead.\nbass=virtual\nvb_cutoff=180\nvb_amount=60\nhpf=150\n',
    clear: 'name=Clear\ndescription=Vocals forward, less boom\neq1=peak 250 -2 1\neq2=peak 2500 2.5 1.4\neq3=highshelf 9000 2 0.707\n',
  };

  function decodeB64(b64) {
    if (typeof Buffer !== 'undefined') return Buffer.from(b64, 'base64').toString('utf8');
    const bin = atob(b64);
    const bytes = new Uint8Array(bin.length);
    for (let i = 0; i < bin.length; i++) bytes[i] = bin.charCodeAt(i);
    return new TextDecoder().decode(bytes);
  }

  function nameOf(text) {
    let name = '';
    let inBase = true;
    String(text).split('\n').forEach(l => {
      const t = l.trim();
      if (/^\[.*\]$/.test(t)) inBase = false;
      const m = inBase && /^name\s*=(.*)$/.exec(t);
      if (m) name = m[1].trim();
    });
    return name;
  }
  function descOf(text) {
    const m = /^description\s*=(.*)$/m.exec(String(text).split(/^\[/m)[0]);
    return m ? m[1].trim() : '';
  }

  // Parses the single-quoted tokens the WebUI sends; anything else is rejected.
  function tokens(cmd) {
    if (cmd.indexOf(CLI + ' ') !== 0) return null;
    const rest = cmd.slice(CLI.length + 1);
    if (!/^('[A-Za-z0-9+/=_-]*')( '[A-Za-z0-9+/=_-]*')*$/.test(rest)) return null;
    return rest.split(' ').map(t => t.slice(1, -1));
  }

  function createMock(opts) {
    opts = opts || {};
    const st = {
      user: Object.assign({ night: 'name=Night\ndescription=Quiet listening, softer highs\nloudness=40\neq1=highshelf 6000 -3 0.707\nlimiter=-3\n' }, opts.user || {}),
      assign: Object.assign({ speaker: 'balanced', headphone: 'balanced', bluetooth: 'bass', sco: 'off', other: 'off' }, opts.assign || {}),
      enabled: opts.enabled !== undefined ? opts.enabled : true,
      loaded: opts.loaded !== undefined ? opts.loaded : true,
      active: opts.active !== undefined ? opts.active : 'bluetooth',
      safe: !!opts.safe,
      warnings: opts.warnings || [],
      configError: opts.configError || '',
      t: 0,
    };
    const log = [];
    const ok = obj => ({ errno: 0, stdout: typeof obj === 'string' ? obj : JSON.stringify(obj) + '\n', stderr: '' });
    const fail = msg => ({ errno: 1, stdout: '', stderr: msg + '\n' });
    const exists = id => !!(st.user[id] || BUILTINS[id]);

    function profiles() {
      const ids = Array.from(new Set(Object.keys(BUILTINS).concat(Object.keys(st.user))));
      return ids.map(id => {
        const text = st.user[id] || BUILTINS[id];
        return { id, name: nameOf(text) || id, description: descOf(text), builtin: !!BUILTINS[id], overridden: !!(BUILTINS[id] && st.user[id]) };
      });
    }

    function status() {
      st.t++;
      const wobble = Math.sin(st.t / 2) * 4;
      const instances = st.loaded && st.active ? [{
        session: 12321, class: st.active, profile: st.assign[st.active], device: '0x80', rate: 48000, volume: 0.435,
        peak_in_db: -8.1 + wobble, peak_out_db: -4.2 + wobble, gr_db: Math.max(0, 1.5 + wobble / 2), clips: opts.clips || 0, cpu_pct: 0.6,
      }] : [];
      return {
        module: { version: 'v0.1.0', safe_mode: st.safe },
        engine: st.loaded
          ? { loaded: true, version: '0.1.0', pid: 1234, uptime_s: 310 + st.t, config_error: st.configError }
          : { loaded: false, version: null, pid: null, uptime_s: null, config_error: null },
        enabled: st.enabled,
        assign: Object.assign({}, st.assign),
        active_class: st.loaded ? st.active : null,
        instances,
        warnings: st.warnings,
      };
    }

    function exec(cmd) {
      log.push(cmd);
      const tk = tokens(cmd);
      if (!tk) return Promise.resolve(fail('mock: malformed command'));
      const [name, a, b] = tk;
      let r;
      switch (name) {
        case 'status': r = ok(status()); break;
        case 'profiles': r = ok({ profiles: profiles() }); break;
        case 'show':
          r = exists(a) ? ok({ id: a, builtin: !!BUILTINS[a], overridden: !!(BUILTINS[a] && st.user[a]), content: st.user[a] || BUILTINS[a] }) : fail('no such profile: ' + a);
          break;
        case 'save': {
          const text = decodeB64(b);
          if (text.length > 8192) { r = fail('profile too large'); break; }
          st.user[a] = text;
          r = ok('');
          break;
        }
        case 'delete':
          if (!st.user[a]) { r = fail(BUILTINS[a] ? 'built-in profiles can’t be deleted' : 'no such profile: ' + a); break; }
          delete st.user[a];
          if (!BUILTINS[a]) CLASSES.forEach(c => { if (st.assign[c] === a) st.assign[c] = 'balanced'; });
          r = ok('');
          break;
        case 'use':
          if (a !== 'off' && !exists(a)) { r = fail('no such profile: ' + a); break; }
          (b === 'all' ? CLASSES : [b]).forEach(c => { st.assign[c] = a; });
          r = ok('');
          break;
        case 'on': st.enabled = true; r = ok(''); break;
        case 'off': st.enabled = false; r = ok(''); break;
        case 'apply': case 'cycle': case 'restart-audio': r = ok(''); break;
        case 'safe': st.safe = true; r = ok(''); break;
        case 'doctor':
          r = { errno: st.loaded ? 0 : 1, stdout: JSON.stringify({ checks: [
            { name: 'Module installed', ok: true, detail: '/data/adb/modules/overtone' },
            { name: 'Effects config mounted', ok: true, detail: 'audio_effects.xml lists overtone' },
            { name: 'Engine loaded', ok: st.loaded, detail: st.loaded ? 'listed by the effect factory' : 'not listed; reboot once after installing' },
            { name: 'No conflicting effects', ok: true, detail: '' },
          ] }) + '\n', stderr: '' };
          break;
        default: r = fail('unknown command: ' + name);
      }
      return Promise.resolve(r);
    }

    return { exec, log, state: st, BUILTINS };
  }

  const api = { createMock, CLI };
  root.OTMock = api;
  if (typeof module !== 'undefined' && module.exports) module.exports = api;
})(typeof window !== 'undefined' ? window : globalThis);
