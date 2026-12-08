#!/usr/bin/env node
/* cross_check.js — compare nbasm.js output against nbparse_native binary
 * (the kernel's parser, compiled standalone) for every .nb in a directory.
 *
 * Usage:
 *   node cross_check.js [--quiet] <dir-or-files...>
 *
 * Exits 0 if every function in every module produces byte-identical
 * bytecode through both parsers, 1 if any drift is detected.
 *
 * This is the deepest pipeline test we have: it certifies that the
 * off-device toolchain agrees with the on-device kernel parser on
 * every byte of bytecode. Any divergence is a bug in nbasm.js,
 * nb_parse.c, or the build (e.g., wrong native binary).
 */

const fs = require('fs');
const path = require('path');
const { execFileSync } = require('child_process');

const ROOT = path.dirname(__filename);
const NBASM = path.join(ROOT, 'nbasm.js');
const NATIVE = path.join(ROOT, 'nbparse_native');

function gatherFiles(args) {
  const files = [];
  for (const a of args) {
    if (a.startsWith('--')) continue;
    const st = fs.statSync(a);
    if (st.isDirectory()) {
      for (const f of fs.readdirSync(a)) {
        if (f.endsWith('.nb')) files.push(path.join(a, f));
      }
    } else {
      files.push(a);
    }
  }
  return files.sort();
}

function parseJSON(s, source) {
  try { return JSON.parse(s); }
  catch (e) { throw new Error(`bad JSON from ${source}: ${e.message}\nFirst 200 chars: ${s.slice(0,200)}`); }
}

function compareModule(modPath, quiet) {
  const nbasmOut  = execFileSync('node', [NBASM, modPath], { encoding: 'utf8' });
  const nativeOut = execFileSync(NATIVE, [modPath], { encoding: 'utf8' });
  const a = parseJSON(nbasmOut, 'nbasm.js');
  const n = parseJSON(nativeOut, 'nbparse_native');
  const aFns = Object.fromEntries(Object.entries(a).filter(([k]) => !k.startsWith('__')));
  const nFns = Object.fromEntries(Object.entries(n).filter(([k]) => !k.startsWith('__')));
  const aSet = new Set(Object.keys(aFns));
  const nSet = new Set(Object.keys(nFns));
  if (aSet.size !== nSet.size || [...aSet].some(k => !nSet.has(k))) {
    return { ok: false, reason: `function sets differ: nbasm=[${[...aSet]}] native=[${[...nSet]}]` };
  }
  const mismatches = [];
  for (const fn of aSet) {
    if (aFns[fn].bytecode !== nFns[fn].bytecode) {
      mismatches.push({
        fn,
        nbasm:  aFns[fn].bytecode,
        native: nFns[fn].bytecode,
      });
    }
  }
  if (mismatches.length > 0) {
    let reason = `${mismatches.length} function(s) diverged:\n`;
    for (const m of mismatches) {
      reason += `  ${m.fn}\n`;
      reason += `    nbasm:  ${m.nbasm.slice(0, 100)}${m.nbasm.length > 100 ? '...' : ''}\n`;
      reason += `    native: ${m.native.slice(0, 100)}${m.native.length > 100 ? '...' : ''}\n`;
    }
    return { ok: false, reason };
  }
  return { ok: true, fnCount: aSet.size };
}

function main() {
  const argv = process.argv.slice(2);
  const quiet = argv.includes('--quiet');
  const positional = argv.filter(a => !a.startsWith('--'));
  if (positional.length === 0) {
    console.error('usage: cross_check.js [--quiet] <dir-or-files...>');
    process.exit(2);
  }
  const files = gatherFiles(positional);
  if (files.length === 0) {
    console.error('no .nb files found');
    process.exit(2);
  }
  let pass = 0, fail = 0;
  for (const f of files) {
    let r;
    try {
      r = compareModule(f, quiet);
    } catch (e) {
      r = { ok: false, reason: e.message };
    }
    const tag = path.basename(f);
    if (r.ok) {
      if (!quiet) console.log(`  OK   ${tag}  (${r.fnCount} fns)`);
      pass++;
    } else {
      console.log(`  FAIL ${tag}`);
      console.log(`       ${r.reason.split('\n').join('\n       ')}`);
      fail++;
    }
  }
  console.log(`\n${pass}/${pass+fail} modules match`);
  process.exit(fail === 0 ? 0 : 1);
}

if (require.main === module) main();
