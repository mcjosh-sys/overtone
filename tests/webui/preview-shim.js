/*
 * Browser preview only (never shipped): a fake `ksu` backed by mock-cli.js, plus query
 * parameters that drive the UI for screenshots, e.g.
 *   ?tab=profiles&open=bass&scope=speaker&band=3&modal=autoeq&loaded=0&active=none
 */
(function () {
  'use strict';
  const q = new URLSearchParams(location.search);
  const mock = OTMock.createMock({
    loaded: q.get('loaded') !== '0',
    active: q.get('active') === 'none' ? null : (q.get('active') || 'bluetooth'),
    enabled: q.get('enabled') !== '0',
    safe: q.get('safe') === '1',
    clips: Number(q.get('clips') || 0),
    warnings: q.get('warn') ? [q.get('warn')] : [],
  });
  window.ksu = {
    exec(cmd, opts, cb) { mock.exec(cmd).then(r => setTimeout(() => window[cb](r.errno, r.stdout, r.stderr), 5)); },
  };
  const wait = ms => new Promise(r => setTimeout(r, ms));
  const click = sel => { const el = document.querySelector(sel); if (el) el.click(); return !!el; };
  const type = (sel, value) => {
    const el = document.querySelector(sel);
    if (!el) return;
    el.value = value;
    el.dispatchEvent(new Event('input', { bubbles: true }));
  };
  window.addEventListener('load', async () => {
    await wait(150);
    if (q.get('tab')) click('[data-act="tab"][data-tab="' + q.get('tab') + '"]');
    await wait(150);
    if (q.get('open')) { click('[data-act="open"][data-id="' + q.get('open') + '"]'); await wait(200); }
    if (q.get('scope')) { click('[data-act="scope"][data-cls="' + q.get('scope') + '"]'); await wait(50); }
    if (q.get('band')) { click('[data-act="band-open"][data-slot="' + q.get('band') + '"]'); await wait(50); }
    if (q.get('modal')) {
      click('[data-act="' + q.get('modal') + '"]');
      await wait(50);
      if (q.get('modal') === 'autoeq') {
        type('[data-model="name"]', 'HD 600');
        const lines = ['Preamp: -6.2 dB', 'Filter 1: ON LSC Fc 105 Hz Gain 5.5 dB Q 0.70'];
        [[150, -2.1, 0.6], [1240, 2.3, 1.85], [2890, -3.9, 2.7], [5190, 4.4, 3.9], [7000, -2, 2], [9000, 1.5, 1.5],
          [60, 1, 1], [400, 0.8, 1.2], [600, -1, 1.2], [11000, 2, 1]].forEach((f, i) =>
          lines.push('Filter ' + (i + 2) + ': ON PK Fc ' + f[0] + ' Hz Gain ' + f[1] + ' dB Q ' + f[2]));
        lines.push('Filter 12: ON HSC Fc 10000 Hz Gain -2.6 dB Q 0.70', 'Filter 13: ON NO Fc 300 Hz');
        type('[data-model="text"]', lines.join('\n'));
      }
    }
    if (q.get('scroll')) window.scrollTo(0, Number(q.get('scroll')));
  });
})();
