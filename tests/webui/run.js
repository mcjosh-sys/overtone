#!/usr/bin/env node
// Tests for the WebUI's pure modules and render paths. Run: node tests/webui/run.js
'use strict';

const fs = require('fs');
const path = require('path');
const assert = require('assert');

const queue = [];
global.test = (name, fn) => queue.push({ name, fn, file: current });
global.assert = assert;

let current = '';
const files = fs.readdirSync(__dirname).filter(f => f.endsWith('.test.js')).sort();
files.forEach(f => { current = f; require(path.join(__dirname, f)); });

(async () => {
  let passed = 0, failed = 0, file = '';
  for (const t of queue) {
    if (t.file !== file) { file = t.file; console.log('# ' + file); }
    try {
      await t.fn();
      passed++;
    } catch (e) {
      failed++;
      console.log('FAIL ' + t.name + '\n  ' + String((e && e.stack) || e).split('\n').slice(0, 5).join('\n  '));
    }
  }
  console.log(`\n${passed} passed, ${failed} failed`);
  process.exit(failed ? 1 : 0);
})();
