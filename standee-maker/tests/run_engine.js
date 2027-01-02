#!/usr/bin/env node
/*
 * Test helper: run the StandeeMaker JS library on a raw RGBA dump and write
 * the .sst. Called by tests/reference_compare.py.
 *
 * Usage: node run_engine.js <in.rgba> <width> <height> <options.json> <out.sst>
 */
'use strict';
const fs = require('fs');
const path = require('path');

const args = process.argv.slice(2);
if (args.length < 5) {
  console.error('usage: node run_engine.js <in.rgba> <width> <height> <options.json> <out.sst>');
  process.exit(2);
}
const [rgbaPath, wStr, hStr, optsPath, outPath] = args;
const w = parseInt(wStr, 10);
const h = parseInt(hStr, 10);
const opts = JSON.parse(fs.readFileSync(optsPath, 'utf8'));
const rgba = fs.readFileSync(rgbaPath);
const maker = require(path.join(__dirname, '..', 'standee_maker.js'));
const res = maker.convert(new Uint8Array(rgba.buffer, rgba.byteOffset, rgba.byteLength), w, h, opts);
fs.writeFileSync(outPath, Buffer.from(res.sst));
console.log(JSON.stringify(res.info));
