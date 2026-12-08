#!/usr/bin/env node
/* check_tools.js — verify the optional toolchain dependencies for the
 * pipeline's broader paths. Run via `npm run check-tools`.
 *
 * The base `npm test` suite is self-contained and doesn't need any of
 * these. They're required only for:
 *   - nb2arm.js + cross-execution: aarch64-linux-gnu-gcc, qemu-aarch64
 *   - nb2verilog.js execution: iverilog
 *   - wasm2c2nb.js: wabt (wasm2c)
 *   - on-device boot tests: qemu-system-aarch64
 */
const { execSync, spawnSync } = require('child_process');

const tools = [
  { name: 'gcc',                    why: 'build nbparse_native', required: true },
  { name: 'node',                   why: 'run pipeline + tests', required: true },
  { name: 'aarch64-linux-gnu-gcc',  why: 'cross-compile ARM output from nb2arm.js' },
  { name: 'qemu-aarch64',           why: 'execute ARM output under user-mode emulation' },
  { name: 'qemu-system-aarch64',    why: 'boot NEos kernel on emulated Pi 3B+' },
  { name: 'iverilog',               why: 'simulate Verilog output from nb2verilog.js' },
  { name: 'wasm2c',                 why: 'transpile WASM via wabt for wasm2c2nb.js' },
];

let missing_required = 0;
let missing_optional = 0;
for (const t of tools) {
  const r = spawnSync('which', [t.name]);
  if (r.status === 0) {
    console.log(`  OK   ${t.name.padEnd(28)}  ${t.why}`);
  } else {
    if (t.required) {
      console.log(`  MISSING (required) ${t.name.padEnd(20)}  ${t.why}`);
      missing_required++;
    } else {
      console.log(`  --   ${t.name.padEnd(28)}  ${t.why} (optional)`);
      missing_optional++;
    }
  }
}
console.log('');
if (missing_required > 0) {
  console.log(`${missing_required} required tool(s) missing. The pipeline may not work.`);
  process.exit(1);
}
if (missing_optional > 0) {
  console.log(`${missing_optional} optional tool(s) missing. Base pipeline (npm test) works; some paths are gated.`);
}
console.log('Base pipeline ready. npm test should pass.');
process.exit(0);
