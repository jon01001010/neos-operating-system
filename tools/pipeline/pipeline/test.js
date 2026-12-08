#!/usr/bin/env node
/* test.js — pipeline test runner.
 *
 * Reads tests/*.test.json. Each test specifies:
 *   - name           : human label
 *   - pipeline       : array of "cmd args" stages run in sequence
 *   - run            : { script, args } — what to execute to produce stdout
 *   - expect_stdout  : substring or regex that stdout must contain
 *   - expect_exit    : (optional) expected exit code; default 0
 *
 * Each stage's args may include $PIPELINE_OUT (the previous stage's stdout
 * captured to a temp file), $INPUT (the test's input file), $WORK (a
 * per-test work directory).
 *
 * Returns 0 if all tests pass, 1 if any fail.
 */

const fs = require('fs');
const path = require('path');
const { execSync, spawnSync } = require('child_process');

const ROOT = path.dirname(__filename);

function runStage(stage, env) {
  // Substitute env vars in stage string
  let cmd = stage;
  for (const [k, v] of Object.entries(env)) {
    cmd = cmd.split('$' + k).join(v);
  }
  const r = spawnSync('sh', ['-c', cmd], { cwd: ROOT, encoding: 'utf8' });
  return { stdout: r.stdout, stderr: r.stderr, code: r.status };
}

function runTest(testFile) {
  const t = JSON.parse(fs.readFileSync(testFile, 'utf8'));
  const workDir = fs.mkdtempSync('/tmp/nbtest-');
  const env = { WORK: workDir, INPUT: path.resolve(ROOT, t.input || '') };

  // Run pipeline stages
  if (t.pipeline) {
    for (let i = 0; i < t.pipeline.length; i++) {
      const r = runStage(t.pipeline[i], env);
      if (r.code !== 0) {
        return { name: t.name, pass: false, reason: `pipeline stage ${i+1} (${t.pipeline[i]}) exit ${r.code}: ${r.stderr.slice(0,200)}` };
      }
    }
  }

  // Run the test
  const r = runStage(t.run, env);
  const expectExit = t.expect_exit === undefined ? 0 : t.expect_exit;
  if (r.code !== expectExit) {
    return { name: t.name, pass: false, reason: `exit ${r.code} (expected ${expectExit}); stderr: ${r.stderr.slice(0,200)}` };
  }

  let result;
  // Check stdout
  if (t.expect_stdout) {
    let matches;
    if (t.expect_stdout_regex) {
      matches = new RegExp(t.expect_stdout).test(r.stdout);
    } else {
      matches = r.stdout.includes(t.expect_stdout);
    }
    if (!matches) {
      result = { name: t.name, pass: false, reason: `stdout did not contain '${t.expect_stdout}'.\nGot: ${r.stdout.slice(0, 300)}` };
    }
  }

  // Check expect_lines (each must appear in order)
  if (!result && t.expect_lines) {
    const lines = r.stdout.split('\n');
    let li = 0;
    let failed = false;
    for (const want of t.expect_lines) {
      while (li < lines.length && lines[li] !== String(want)) li++;
      if (li >= lines.length) {
        result = { name: t.name, pass: false, reason: `expected line '${want}' not found in order.\nGot:\n${r.stdout.slice(0, 500)}` };
        failed = true;
        break;
      }
      li++;
    }
    if (!failed && !result) {
      result = { name: t.name, pass: true };
    }
  }
  if (!result) result = { name: t.name, pass: true };

  // Invert flag: a "should-fail" test passes when the assertion fails.
  if (t.invert) {
    if (result.pass) {
      return { name: t.name, pass: false, reason: `expected assertion to FAIL (invert: true) but it passed` };
    } else {
      return { name: t.name, pass: true, reason: `correctly failed: ${result.reason}` };
    }
  }
  return result;
}

function main() {
  const testsDir = path.join(ROOT, 'tests');
  if (!fs.existsSync(testsDir)) {
    console.error(`No tests/ directory at ${testsDir}`);
    process.exit(2);
  }
  const testFiles = fs.readdirSync(testsDir).filter(f => f.endsWith('.test.json')).sort();
  if (testFiles.length === 0) {
    console.error('No tests found');
    process.exit(2);
  }
  let pass = 0, fail = 0;
  for (const tf of testFiles) {
    const res = runTest(path.join(testsDir, tf));
    if (res.pass) {
      console.log(`  PASS  ${res.name}`);
      pass++;
    } else {
      console.log(`  FAIL  ${res.name}`);
      console.log(`        ${res.reason.split('\n').join('\n        ')}`);
      fail++;
    }
  }
  console.log(`\n${pass}/${pass+fail} tests passed`);
  process.exit(fail === 0 ? 0 : 1);
}

if (require.main === module) main();
