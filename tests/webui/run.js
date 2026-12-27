#!/usr/bin/env node
// Unit tests for the WebUI's pure modules. Run: node tests/webui/run.js
'use strict';

const path = require('path');
const assert = require('assert');

const fs = require('fs');
const files = fs.readdirSync(__dirname).filter(f => f.endsWith('.test.js')).sort();
let passed = 0, failed = 0;

global.test = function (name, fn) {
  try {
    fn();
    passed++;
  } catch (e) {
    failed++;
    console.log('FAIL ' + name + '\n  ' + String(e && e.stack || e).split('\n').slice(0, 4).join('\n  '));
  }
};
global.assert = assert;

files.forEach(f => {
  console.log('# ' + f);
  require(path.join(__dirname, f));
});

console.log(`\n${passed} passed, ${failed} failed`);
process.exit(failed ? 1 : 0);
