/*
 * Overtone WebUI: pure logic, no DOM. Loaded by index.html and by the node tests.
 * Follows docs/config-format.md: profile format, settings keys, CLI commands.
 */
(function (root) {
  'use strict';

  const CLASSES = ['speaker', 'headphone', 'bluetooth', 'sco', 'other'];
  const CLASS_LABELS = {
    speaker: 'Speaker',
    headphone: 'Wired & USB',
    bluetooth: 'Bluetooth',
    sco: 'Bluetooth hands-free',
    other: 'HDMI & other',
  };
  const CLASS_HINTS = {
    speaker: 'The phone’s own speakers',
    headphone: 'Wired headphones, USB-C headsets and DACs',
    bluetooth: 'Bluetooth headphones and speakers (stereo)',
    sco: 'Bluetooth call link, used while an app holds call mode',
    other: 'HDMI, casting, screen recording',
  };
  const ID_RE = /^[a-z0-9_-]{1,32}$/;
  const RESERVED_IDS = ['off'];
  const MAX_PROFILE_BYTES = 8192;
  const CLI = 'sh /data/adb/modules/overtone/common/overtone.sh';

  const BAND_TYPES = ['peak', 'lowshelf', 'highshelf', 'lowpass', 'highpass'];
  const BAND_LABELS = { peak: 'Peak', lowshelf: 'Low shelf', highshelf: 'High shelf', lowpass: 'Low-pass', highpass: 'High-pass' };
  const GRAPHIC_FREQS = [31, 62, 125, 250, 500, 1000, 2000, 4000, 8000, 16000];
  const GRAPHIC_Q = 1.41;
  const EQ_SLOTS = 10;

  /* Settings keys from the contract. num: [min, max]; enum: values. */
  const KEYS = {
    bypass: { kind: 'bool', def: 0 },
    preamp: { kind: 'num', min: -24, max: 12, step: 0.5, def: 0, unit: 'dB' },
    auto_preamp: { kind: 'bool', def: 1 },
    hpf: { kind: 'num', min: 20, max: 400, step: 5, def: 0, unit: 'Hz', zeroOff: true },
    bass: { kind: 'enum', values: ['off', 'shelf', 'virtual', 'both'], def: 'off' },
    bass_freq: { kind: 'num', min: 40, max: 250, step: 5, def: 100, unit: 'Hz' },
    bass_gain: { kind: 'num', min: 0, max: 12, step: 0.5, def: 0, unit: 'dB' },
    vb_cutoff: { kind: 'num', min: 60, max: 300, step: 5, def: 150, unit: 'Hz' },
    vb_amount: { kind: 'num', min: 0, max: 100, step: 1, def: 0, unit: '%' },
    width: { kind: 'num', min: 0, max: 200, step: 5, def: 100, unit: '%' },
    crossfeed: { kind: 'enum', values: ['off', 'default', 'cmoy', 'jmeier'], def: 'off' },
    virtualizer: { kind: 'enum', values: ['off', 'studio', 'room', 'live', 'warm'], def: 'off' },
    loudness: { kind: 'num', min: 0, max: 100, step: 5, def: 0, unit: '%' },
    limiter: { kind: 'num', min: -12, max: 0, step: 0.5, def: -1, unit: 'dBFS', offValue: 'off' },
    name: { kind: 'text', def: '' },
    description: { kind: 'text', def: '' },
    profile: { kind: 'text', def: '' },
  };
  for (let i = 1; i <= EQ_SLOTS; i++) KEYS['eq' + i] = { kind: 'band', def: null };

  /* Keys that make sense to override per output (metadata excluded). */
  const OVERRIDABLE = Object.keys(KEYS).filter(k => !['name', 'description', 'profile'].includes(k));

  function clamp(v, lo, hi) { return v < lo ? lo : v > hi ? hi : v; }
  function round(v, digits) { const p = Math.pow(10, digits); return Math.round(v * p) / p; }
  function fmtNum(v, digits) {
    if (!isFinite(v)) return '0';
    const r = round(v, digits == null ? 2 : digits);
    return String(Object.is(r, -0) ? 0 : r);
  }

  /* ---- profile document: parse / serialize, preserving unknown content ---- */

  // A document is a list of blocks: [{name: null, lines}, {name: 'speaker', lines}, ...].
  // Lines are {t: 'kv', k, v} | {t: 'comment', text} | {t: 'blank'} | {t: 'raw', text}.
  function parse(text) {
    const blocks = [{ name: null, lines: [] }];
    let cur = blocks[0];
    String(text == null ? '' : text).replace(/\r\n?/g, '\n').split('\n').forEach(rawLine => {
      const line = rawLine.trim();
      if (line === '') { cur.lines.push({ t: 'blank' }); return; }
      if (line[0] === '#') { cur.lines.push({ t: 'comment', text: line }); return; }
      const sec = /^\[([^\]]*)\]$/.exec(line);
      if (sec) {
        cur = { name: sec[1].trim(), lines: [] };
        blocks.push(cur);
        return;
      }
      const eq = line.indexOf('=');
      if (eq <= 0) { cur.lines.push({ t: 'raw', text: line }); return; }
      cur.lines.push({ t: 'kv', k: line.slice(0, eq).trim(), v: line.slice(eq + 1).trim() });
    });
    blocks.forEach(trimBlanks);
    return { blocks };
  }

  function trimBlanks(b) {
    while (b.lines.length && b.lines[b.lines.length - 1].t === 'blank') b.lines.pop();
    while (b.lines.length && b.lines[0].t === 'blank') b.lines.shift();
  }

  function serialize(doc) {
    const out = [];
    doc.blocks.forEach((b, i) => {
      trimBlanks(b);
      if (b.name !== null) {
        if (out.length) out.push('');
        out.push('[' + b.name + ']');
      } else if (!b.lines.length) {
        return;
      }
      b.lines.forEach(l => {
        if (l.t === 'kv') out.push(l.k + '=' + l.v);
        else if (l.t === 'comment' || l.t === 'raw') out.push(l.text);
        else out.push('');
      });
      void i;
    });
    return out.join('\n') + '\n';
  }

  function block(doc, cls, create) {
    const name = cls || null;
    let b = doc.blocks.find(x => x.name === name);
    if (!b && create) {
      b = { name, lines: [] };
      if (name === null) doc.blocks.unshift(b); else doc.blocks.push(b);
    }
    return b || null;
  }

  // Raw value of a key in one block (later lines win), or undefined.
  function getRaw(doc, cls, key) {
    const b = block(doc, cls, false);
    if (!b) return undefined;
    let v;
    b.lines.forEach(l => { if (l.t === 'kv' && l.k === key) v = l.v; });
    return v;
  }

  function hasKey(doc, cls, key) { return getRaw(doc, cls, key) !== undefined; }

  // Effective raw value for an output class: base, overridden by the class section.
  function effectiveRaw(doc, cls, key) {
    if (cls) {
      const v = getRaw(doc, cls, key);
      if (v !== undefined) return v;
    }
    return getRaw(doc, null, key);
  }

  function setRaw(doc, cls, key, value) {
    const b = block(doc, cls, true);
    let idx = -1;
    b.lines.forEach((l, i) => { if (l.t === 'kv' && l.k === key) idx = i; });
    if (idx >= 0) {
      b.lines[idx].v = String(value);
      // Collapse earlier duplicates; the last one was the effective value.
      b.lines = b.lines.filter((l, i) => i === idx || !(l.t === 'kv' && l.k === key));
    } else {
      b.lines.push({ t: 'kv', k: key, v: String(value) });
    }
  }

  function removeKey(doc, cls, key) {
    const b = block(doc, cls, false);
    if (!b) return;
    b.lines = b.lines.filter(l => !(l.t === 'kv' && l.k === key));
    if (b.name !== null && !b.lines.some(l => l.t === 'kv' || l.t === 'comment' || l.t === 'raw')) {
      doc.blocks = doc.blocks.filter(x => x !== b);
    }
  }

  function overriddenKeys(doc, cls) {
    const b = block(doc, cls, false);
    if (!b || !cls) return [];
    const seen = [];
    b.lines.forEach(l => { if (l.t === 'kv' && !seen.includes(l.k)) seen.push(l.k); });
    return seen;
  }

  /* ---- typed values ---- */

  function parseBand(raw) {
    if (raw == null) return null;
    const p = String(raw).trim().split(/\s+/);
    const type = (p[0] || '').toLowerCase();
    if (!BAND_TYPES.includes(type)) return null;
    let freq = parseFloat(p[1]), gain = parseFloat(p[2]), q = parseFloat(p[3]);
    if (!isFinite(freq)) return null;
    if (!isFinite(gain)) gain = 0;
    if (!isFinite(q)) q = 0.707;
    return { type, freq: clamp(freq, 20, 20000), gain: clamp(gain, -15, 15), q: clamp(q, 0.1, 10) };
  }

  function formatBand(b) {
    const gain = (b.type === 'lowpass' || b.type === 'highpass') ? 0 : b.gain;
    return [b.type, fmtNum(b.freq, 1), fmtNum(gain, 2), fmtNum(b.q, 3)].join(' ');
  }

  // Typed value for a key, with contract defaults and clamping.
  function typed(key, raw) {
    const spec = KEYS[key];
    if (!spec) return raw;
    if (raw === undefined || raw === null || raw === '') {
      return spec.kind === 'band' ? null : spec.def;
    }
    switch (spec.kind) {
      case 'bool': return /^(1|on|true|yes)$/i.test(String(raw)) ? 1 : 0;
      case 'enum': return spec.values.includes(String(raw).toLowerCase()) ? String(raw).toLowerCase() : spec.def;
      case 'band': return parseBand(raw);
      case 'text': return String(raw);
      case 'num': {
        if (spec.offValue && String(raw).toLowerCase() === spec.offValue) return spec.offValue;
        const v = parseFloat(raw);
        if (!isFinite(v)) return spec.def;
        if (spec.zeroOff && v <= 0) return 0;
        return clamp(v, spec.min, spec.max);
      }
    }
    return raw;
  }

  function encodeValue(key, value) {
    const spec = KEYS[key];
    if (!spec) return String(value);
    switch (spec.kind) {
      case 'bool': return value ? '1' : '0';
      case 'band': return formatBand(value);
      case 'num':
        if (spec.offValue && value === spec.offValue) return spec.offValue;
        return fmtNum(value);
      default: return String(value);
    }
  }

  // All typed settings for an output class (null = base settings only).
  function settingsFor(doc, cls) {
    const s = {};
    Object.keys(KEYS).forEach(k => { s[k] = typed(k, effectiveRaw(doc, cls, k)); });
    return s;
  }

  /* ---- validation and command building ---- */

  function validId(id) { return typeof id === 'string' && ID_RE.test(id); }
  function validClass(c) { return CLASSES.includes(c); }

  function slugify(name, taken) {
    let base = String(name || '').toLowerCase().normalize('NFKD').replace(/[̀-ͯ]/g, '')
      .replace(/[^a-z0-9]+/g, '-').replace(/^-+|-+$/g, '').slice(0, 28);
    if (!base || RESERVED_IDS.includes(base)) base = 'profile';
    const set = new Set(taken || []);
    if (!set.has(base)) return base;
    for (let n = 2; n < 1000; n++) {
      const c = base.slice(0, 28) + '-' + n;
      if (!set.has(c)) return c;
    }
    return base;
  }

  const COMMANDS = {
    status: ['--json'], profiles: ['--json'], doctor: ['--json'],
    show: ['id', '--json'], save: ['id', 'b64'], delete: ['id'],
    use: ['assignable', 'target'], on: [], off: [], apply: [], cycle: [],
    safe: [], 'restart-audio': [],
  };

  // Builds a shell command from validated tokens only. Throws on anything unexpected.
  function buildCommand(name, args) {
    const shape = COMMANDS[name];
    if (!shape) throw new Error('unknown command ' + name);
    args = args || [];
    if (args.length !== shape.length) throw new Error('bad arguments for ' + name);
    const tokens = args.map((a, i) => {
      const kind = shape[i];
      const s = String(a);
      if (kind === '--json') { if (s !== '--json') throw new Error('bad flag'); return s; }
      if (kind === 'id') { if (!validId(s)) throw new Error('invalid profile id'); return s; }
      if (kind === 'assignable') { if (!validId(s)) throw new Error('invalid profile id'); return s; }
      if (kind === 'target') { if (!(validClass(s) || s === 'all')) throw new Error('invalid output'); return s; }
      if (kind === 'b64') {
        if (!/^[A-Za-z0-9+/]*={0,2}$/.test(s) || s.length === 0) throw new Error('invalid content');
        return s;
      }
      throw new Error('bad argument');
    });
    // Every token is from a strict character class; quote anyway as a second line of defence.
    return CLI + ' ' + [name].concat(tokens).map(t => "'" + t + "'").join(' ');
  }

  /* ---- UTF-8 + base64 (no reliance on btoa/TextEncoder quirks) ---- */

  function utf8Bytes(str) {
    const out = [];
    for (let i = 0; i < str.length; i++) {
      let c = str.charCodeAt(i);
      if (c >= 0xd800 && c <= 0xdbff && i + 1 < str.length) {
        const d = str.charCodeAt(i + 1);
        if (d >= 0xdc00 && d <= 0xdfff) { c = 0x10000 + ((c - 0xd800) << 10) + (d - 0xdc00); i++; }
      }
      if (c < 0x80) out.push(c);
      else if (c < 0x800) out.push(0xc0 | (c >> 6), 0x80 | (c & 63));
      else if (c < 0x10000) out.push(0xe0 | (c >> 12), 0x80 | ((c >> 6) & 63), 0x80 | (c & 63));
      else out.push(0xf0 | (c >> 18), 0x80 | ((c >> 12) & 63), 0x80 | ((c >> 6) & 63), 0x80 | (c & 63));
    }
    return out;
  }

  const B64 = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
  function base64Utf8(str) {
    const b = utf8Bytes(String(str));
    let out = '';
    for (let i = 0; i < b.length; i += 3) {
      const n = (b[i] << 16) | ((b[i + 1] || 0) << 8) | (b[i + 2] || 0);
      out += B64[(n >> 18) & 63] + B64[(n >> 12) & 63] +
        (i + 1 < b.length ? B64[(n >> 6) & 63] : '=') + (i + 2 < b.length ? B64[n & 63] : '=');
    }
    return out;
  }

  function byteLength(str) { return utf8Bytes(String(str)).length; }

  /* ---- AutoEQ ParametricEQ.txt import ---- */

  const AUTOEQ_TYPES = { PK: 'peak', PEQ: 'peak', LSC: 'lowshelf', LS: 'lowshelf', HSC: 'highshelf', HS: 'highshelf', LP: 'lowpass', LPQ: 'lowpass', HP: 'highpass', HPQ: 'highpass' };

  function parseAutoEq(text) {
    let preamp = null;
    const filters = [], unsupported = [], off = [];
    String(text || '').replace(/\r\n?/g, '\n').split('\n').forEach(line => {
      const l = line.trim();
      const pm = /^preamp\s*:\s*([-+]?\d+(?:\.\d+)?)\s*db/i.exec(l);
      if (pm) { preamp = parseFloat(pm[1]); return; }
      const fm = /^filter\s*(\d*)\s*:\s*(on|off)\s+([a-z]+)(?:\s+\d+\s*db)?\s+(.*)$/i.exec(l);
      if (!fm) return;
      const label = 'Filter' + (fm[1] ? ' ' + fm[1] : '');
      if (fm[2].toLowerCase() === 'off') { off.push(label); return; }
      const code = fm[3].toUpperCase();
      const type = AUTOEQ_TYPES[code];
      const rest = fm[4];
      const fc = /fc\s+([\d.]+)\s*hz/i.exec(rest);
      const gain = /gain\s+([-+]?[\d.]+)\s*db/i.exec(rest);
      const q = /\bq\s+([\d.]+)/i.exec(rest);
      if (!type || !fc) { unsupported.push(label + ' (' + code + ')'); return; }
      filters.push({
        label, type,
        freq: parseFloat(fc[1]),
        gain: gain ? parseFloat(gain[1]) : 0,
        q: q ? parseFloat(q[1]) : (type === 'peak' ? 1.41 : 0.707),
      });
    });
    return { preamp, filters, unsupported, off };
  }

  // Returns {text, report} for a new profile built from AutoEQ data.
  function autoEqToProfile(text, name) {
    const p = parseAutoEq(text);
    const used = p.filters.slice(0, EQ_SLOTS);
    const dropped = p.filters.slice(EQ_SLOTS).map(f => f.label);
    const clamped = [];
    const doc = parse('');
    setRaw(doc, null, 'name', String(name || 'AutoEQ').replace(/[\r\n]/g, ' ').trim() || 'AutoEQ');
    setRaw(doc, null, 'description', 'Imported from AutoEQ');
    if (p.preamp !== null) {
      const v = clamp(p.preamp, -24, 12);
      if (v !== p.preamp) clamped.push('Preamp');
      setRaw(doc, null, 'preamp', fmtNum(v));
    }
    // AutoEQ already computes its own preamp.
    setRaw(doc, null, 'auto_preamp', '0');
    used.forEach((f, i) => {
      const b = { type: f.type, freq: clamp(f.freq, 20, 20000), gain: clamp(f.gain, -15, 15), q: clamp(f.q, 0.1, 10) };
      if (b.freq !== f.freq || b.gain !== f.gain || b.q !== f.q) clamped.push(f.label);
      setRaw(doc, null, 'eq' + (i + 1), formatBand(b));
    });
    setRaw(doc, null, 'limiter', '-1');
    return {
      text: serialize(doc),
      report: { found: p.filters.length, used: used.length, dropped, unsupported: p.unsupported, off: p.off, clamped, preamp: p.preamp },
    };
  }

  /* ---- frequency response (mirrors the engine's RBJ biquads) ---- */

  function biquad(type, f0, gainDb, q, fs) {
    const A = Math.pow(10, gainDb / 40);
    const w0 = 2 * Math.PI * clamp(f0, 1, fs * 0.45) / fs; // the engine's limit
    const cw = Math.cos(w0), sw = Math.sin(w0);
    const alpha = sw / (2 * q);
    const sA = Math.sqrt(A);
    let b0, b1, b2, a0, a1, a2;
    switch (type) {
      case 'peak':
        b0 = 1 + alpha * A; b1 = -2 * cw; b2 = 1 - alpha * A;
        a0 = 1 + alpha / A; a1 = -2 * cw; a2 = 1 - alpha / A; break;
      case 'lowshelf':
        b0 = A * ((A + 1) - (A - 1) * cw + 2 * sA * alpha);
        b1 = 2 * A * ((A - 1) - (A + 1) * cw);
        b2 = A * ((A + 1) - (A - 1) * cw - 2 * sA * alpha);
        a0 = (A + 1) + (A - 1) * cw + 2 * sA * alpha;
        a1 = -2 * ((A - 1) + (A + 1) * cw);
        a2 = (A + 1) + (A - 1) * cw - 2 * sA * alpha; break;
      case 'highshelf':
        b0 = A * ((A + 1) + (A - 1) * cw + 2 * sA * alpha);
        b1 = -2 * A * ((A - 1) + (A + 1) * cw);
        b2 = A * ((A + 1) + (A - 1) * cw - 2 * sA * alpha);
        a0 = (A + 1) - (A - 1) * cw + 2 * sA * alpha;
        a1 = 2 * ((A - 1) - (A + 1) * cw);
        a2 = (A + 1) - (A - 1) * cw - 2 * sA * alpha; break;
      case 'lowpass':
        b0 = (1 - cw) / 2; b1 = 1 - cw; b2 = (1 - cw) / 2;
        a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha; break;
      case 'highpass':
        b0 = (1 + cw) / 2; b1 = -(1 + cw); b2 = (1 + cw) / 2;
        a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha; break;
      default:
        return null;
    }
    return { b0, b1, b2, a0, a1, a2 };
  }

  function magDb(c, f, fs) {
    const w = 2 * Math.PI * f / fs;
    const cw = Math.cos(w), c2 = Math.cos(2 * w);
    const num = c.b0 * c.b0 + c.b1 * c.b1 + c.b2 * c.b2 + 2 * (c.b0 * c.b1 + c.b1 * c.b2) * cw + 2 * c.b0 * c.b2 * c2;
    const den = c.a0 * c.a0 + c.a1 * c.a1 + c.a2 * c.a2 + 2 * (c.a0 * c.a1 + c.a1 * c.a2) * cw + 2 * c.a0 * c.a2 * c2;
    return 10 * Math.log10(Math.max(num, 1e-30) / Math.max(den, 1e-30));
  }

  // Largest boost auto_preamp compensates, computed as the engine does: the peak of
  // the static filters' combined response (EQ, bass shelf, high-pass) over 97
  // log-spaced points from 20 Hz to 20 kHz (or 0.45 fs). Overlapping boosts add up.
  function maxBoost(s, fs) {
    fs = fs || 48000;
    const filters = filtersFor(s, fs);
    if (!filters.length) return 0;
    const top = Math.min(20000, 0.45 * fs);
    let best = 0;
    for (let i = 0; i <= 96; i++) {
      const f = 20 * Math.pow(top / 20, i / 96);
      const g = filters.reduce((acc, c) => acc + magDb(c, f, fs), 0);
      if (g > best) best = g;
    }
    return best;
  }

  function effectivePreamp(s) {
    return (s.preamp || 0) - (s.auto_preamp ? 0.5 * maxBoost(s) : 0);
  }

  function filtersFor(s, fs) {
    const list = [];
    if (s.hpf > 0) {
      // 4th-order Butterworth high-pass as two biquads.
      list.push(biquad('highpass', s.hpf, 0, 0.5412, fs));
      list.push(biquad('highpass', s.hpf, 0, 1.3066, fs));
    }
    for (let i = 1; i <= EQ_SLOTS; i++) {
      const b = s['eq' + i];
      if (b) list.push(biquad(b.type, b.freq, b.gain, b.q, fs));
    }
    if ((s.bass === 'shelf' || s.bass === 'both') && s.bass_gain > 0) {
      list.push(biquad('lowshelf', s.bass_freq, s.bass_gain, 0.7071, fs));
    }
    return list.filter(Boolean);
  }

  // Linear frequency response in dB at each frequency (loudness, width, crossfeed,
  // virtual bass and the limiter are signal-dependent and not included).
  function response(s, freqs, fs) {
    fs = fs || 48000;
    if (s.bypass) return freqs.map(() => 0);
    const filters = filtersFor(s, fs);
    const pre = effectivePreamp(s);
    return freqs.map(f => filters.reduce((acc, c) => acc + magDb(c, f, fs), pre));
  }

  function logFreqs(n, lo, hi) {
    lo = lo || 20; hi = hi || 20000;
    const out = [];
    for (let i = 0; i < n; i++) out.push(lo * Math.pow(hi / lo, i / (n - 1)));
    return out;
  }

  function fmtFreq(f) {
    if (f >= 1000) {
      const k = f / 1000;
      return (k >= 10 ? Math.round(k) : round(k, 1)) + ' kHz';
    }
    return Math.round(f) + ' Hz';
  }

  function fmtDb(v, digits) {
    const r = round(v, digits == null ? 1 : digits);
    const z = Object.is(r, -0) ? 0 : r;
    return (z > 0 ? '+' : z < 0 ? '−' : '') + Math.abs(z) + ' dB';
  }

  const api = {
    CLASSES, CLASS_LABELS, CLASS_HINTS, ID_RE, RESERVED_IDS, MAX_PROFILE_BYTES, CLI,
    BAND_TYPES, BAND_LABELS, GRAPHIC_FREQS, GRAPHIC_Q, EQ_SLOTS, KEYS, OVERRIDABLE,
    clamp, round, fmtNum, fmtFreq, fmtDb,
    parse, serialize, getRaw, hasKey, effectiveRaw, setRaw, removeKey, overriddenKeys,
    parseBand, formatBand, typed, encodeValue, settingsFor,
    validId, validClass, slugify, buildCommand,
    utf8Bytes, base64Utf8, byteLength,
    parseAutoEq, autoEqToProfile,
    biquad, magDb, maxBoost, effectivePreamp, response, logFreqs,
  };
  root.OTFormat = api;
  if (typeof module !== 'undefined' && module.exports) module.exports = api;
})(typeof window !== 'undefined' ? window : globalThis);
