#!/usr/bin/env node
/* cas9-annotate.js — add Cas9 provenance to bare .nb files
 *
 * Walks a directory tree, finds every .nb file with ZERO Cas9 @-annotations,
 * and inserts a minimum provenance block after the NEos module header lines:
 *
 *   //
 *   // @source-lang nb
 *   // @author <inferred or --author=>
 *   // @since <inferred or --since=>
 *   // @purpose <from `// description:` line, or --default-purpose=>
 *
 * Cas9 promise: preserves all existing formatting and content. Insert point
 * is after the last `// xxx: yyy` header line (the standard NEos header
 * block) and before any other content.
 *
 * Usage:
 *   node cas9-annotate.js <dir> [--author=NAME] [--since=TAG]
 *                               [--default-purpose=TEXT] [--dry-run]
 *
 * Examples:
 *   node cas9-annotate.js examples-flow/ --author=neos-team --since=pipeline-1.26
 *   node cas9-annotate.js ../neos-tree/neos-work/sd_payload/modules/ \
 *        --author=neos-team --since=neos-kernel --default-purpose='on-device module'
 *   node cas9-annotate.js . --dry-run        # list bare files without modifying
 *
 * Exit codes:
 *   0  success (with summary)
 *   1  no .nb files found / invalid args
 */
'use strict';

const fs = require('fs');
const path = require('path');

function walk(dir, out) {
  for (const e of fs.readdirSync(dir)) {
    if (e === 'node_modules' || e === '.git' || e === 'kernel_src') continue;
    const fp = path.join(dir, e);
    const st = fs.statSync(fp);
    if (st.isDirectory()) walk(fp, out);
    else if (e.endsWith('.nb')) out.push(fp);
  }
  return out;
}

function parseArgs(argv) {
  const args = { positional: [], author: 'unknown',
                 since: new Date().toISOString().slice(0, 10),
                 defaultPurpose: 'NB module', dryRun: false };
  for (const a of argv) {
    if (a === '--dry-run' || a === '-n') args.dryRun = true;
    else if (a.startsWith('--author=')) args.author = a.slice(9);
    else if (a.startsWith('--since=')) args.since = a.slice(8);
    else if (a.startsWith('--default-purpose=')) args.defaultPurpose = a.slice(18);
    else if (a === '--help' || a === '-h') {
      console.log(fs.readFileSync(__filename, 'utf8')
                    .split('\n').slice(2, 30).join('\n'));
      process.exit(0);
    } else args.positional.push(a);
  }
  return args;
}

function extractDescription(content) {
  for (const line of content.split('\n')) {
    const m = line.match(/^\s*\/\/\s*description\s*:\s*(.+?)\s*$/);
    if (m) return m[1];
  }
  return null;
}

function insertCas9Block(content, author, since, purpose) {
  const lines = content.split('\n');
  // Find the last consecutive header line. Header = `// word: value`
  let insertAfter = -1;
  let inHeader = true;
  for (let i = 0; i < lines.length; i++) {
    if (/^\s*\/\/\s*\w[\w\-]*\s*:/.test(lines[i])) {
      insertAfter = i;
    } else if (insertAfter >= 0) {
      break;
    }
  }
  if (insertAfter < 0) insertAfter = 0;
  const block = [
    '//',
    '// @source-lang nb',
    `// @author ${author}`,
    `// @since ${since}`,
    `// @purpose ${purpose}`,
  ];
  const out = lines.slice(0, insertAfter + 1)
                   .concat(block)
                   .concat(lines.slice(insertAfter + 1));
  return out.join('\n');
}

function hasCas9(content) {
  return /^\s*\/\/\s*@/m.test(content);
}

function main() {
  const args = parseArgs(process.argv.slice(2));
  if (args.positional.length === 0) {
    console.error('usage: cas9-annotate <dir> [options]   (try --help)');
    process.exit(1);
  }

  let totalFiles = 0;
  let bareFiles = 0;
  let annotated = 0;
  for (const root of args.positional) {
    if (!fs.existsSync(root)) {
      console.error(`(skip: ${root} does not exist)`);
      continue;
    }
    const files = fs.statSync(root).isDirectory() ? walk(root, []) : [root];
    for (const fp of files) {
      totalFiles++;
      const content = fs.readFileSync(fp, 'utf8');
      if (hasCas9(content)) continue;
      bareFiles++;
      const purpose = extractDescription(content) || args.defaultPurpose;
      if (args.dryRun) {
        console.log(`  bare       ${fp}  (purpose="${purpose}")`);
        continue;
      }
      const newContent = insertCas9Block(content, args.author, args.since, purpose);
      fs.writeFileSync(fp, newContent);
      annotated++;
      console.log(`  annotated  ${fp}`);
    }
  }
  console.log();
  console.log(`${totalFiles} .nb file(s) scanned`);
  console.log(`  ${bareFiles} bare`);
  if (args.dryRun) console.log(`  (dry-run: no changes made)`);
  else console.log(`  ${annotated} annotated`);
}

if (require.main === module) main();
