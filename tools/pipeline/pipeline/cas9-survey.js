#!/usr/bin/env node
/* cas9-survey.js — audit utility for cas9-registry.json
 *
 * Usage:
 *   cas9-survey list                  list all flags
 *   cas9-survey list --namespace js   list flags in a namespace
 *   cas9-survey orphans               flags with empty consumed-by
 *   cas9-survey unknown <files...>    flags emitted in files but not in registry
 *   cas9-survey todos                 flags with TODO placeholders
 *   cas9-survey by-tool <tool>        flags introduced or consumed by tool
 *   cas9-survey check                 full health check, exits nonzero on issues
 */
'use strict';

const fs = require('fs');
const path = require('path');

const REGISTRY_PATH = path.join(__dirname, 'cas9-registry.json');

function loadRegistry() {
  if (!fs.existsSync(REGISTRY_PATH)) {
    console.error('cas9-survey: registry not found at ' + REGISTRY_PATH);
    process.exit(2);
  }
  return JSON.parse(fs.readFileSync(REGISTRY_PATH, 'utf8'));
}

function cmdList(args) {
  const reg = loadRegistry();
  const nsArg = args.indexOf('--namespace');
  const filterNs = nsArg >= 0 ? args[nsArg + 1] : null;

  const flags = Object.keys(reg.flags).sort();
  for (const flag of flags) {
    const entry = reg.flags[flag];
    if (filterNs && entry.namespace !== filterNs) continue;
    const detail = entry['detail-format'] === 'none'
      ? '(no detail)'
      : `<${entry['detail-format']}>${entry['detail-required'] ? '' : '?'}`;
    const consumers = entry['consumed-by'].length === 0
      ? '— ORPHAN'
      : `consumed by ${entry['consumed-by'].join(', ')}`;
    console.log(`${flag.padEnd(28)} ${entry.namespace.padEnd(8)} ${detail.padEnd(20)} ${consumers}`);
  }
}

function cmdOrphans() {
  const reg = loadRegistry();
  const orphans = Object.entries(reg.flags)
    .filter(([_, e]) => e['consumed-by'].length === 0)
    .map(([f, _]) => f);

  if (orphans.length === 0) {
    console.log('No orphan flags.');
    return 0;
  }
  console.log(`${orphans.length} orphan flag(s) (no declared consumers):`);
  for (const f of orphans) {
    const e = reg.flags[f];
    console.log(`  ${f.padEnd(28)} from ${e['introduced-by']}`);
  }
  return 0;
}

function cmdUnknown(args) {
  const reg = loadRegistry();
  const knownFlags = new Set(Object.keys(reg.flags));
  const files = args.filter(a => !a.startsWith('-'));

  if (files.length === 0) {
    console.error('cas9-survey unknown: provide source files to scan');
    return 2;
  }

  const found = {}; // flag → list of (file, line)
  const flagPattern = /\/\/\s*(@[a-z][a-z0-9-]*)/g;

  for (const file of files) {
    if (!fs.existsSync(file)) {
      console.error(`cas9-survey: file not found: ${file}`);
      continue;
    }
    const text = fs.readFileSync(file, 'utf8');
    const lines = text.split('\n');
    for (let i = 0; i < lines.length; i++) {
      let m;
      flagPattern.lastIndex = 0;
      while ((m = flagPattern.exec(lines[i])) !== null) {
        const flag = m[1];
        if (!knownFlags.has(flag)) {
          if (!found[flag]) found[flag] = [];
          found[flag].push(`${file}:${i+1}`);
        }
      }
    }
  }

  const unknownFlags = Object.keys(found).sort();
  if (unknownFlags.length === 0) {
    console.log(`Scanned ${files.length} file(s). No unknown flags.`);
    return 0;
  }

  console.log(`${unknownFlags.length} unknown flag(s) emitted in source:`);
  for (const f of unknownFlags) {
    console.log(`  ${f}  (${found[f].length} occurrence${found[f].length > 1 ? 's' : ''})`);
    const sample = found[f].slice(0, 3);
    for (const loc of sample) {
      console.log(`    ${loc}`);
    }
    if (found[f].length > 3) {
      console.log(`    ... and ${found[f].length - 3} more`);
    }
  }
  return 1;
}

function cmdTodos() {
  const reg = loadRegistry();
  const todos = Object.entries(reg.flags)
    .filter(([_, e]) => e.category === 'TODO' || (e.meaning && e.meaning.startsWith('TODO')))
    .map(([f, _]) => f);

  if (todos.length === 0) {
    console.log('No TODO entries in registry.');
    return 0;
  }
  console.log(`${todos.length} flag(s) with TODO placeholders:`);
  for (const f of todos) {
    const e = reg.flags[f];
    console.log(`  ${f.padEnd(28)} from ${e['introduced-by']} on ${e['introduced-at']}`);
  }
  return 1;
}

function cmdByTool(args) {
  const reg = loadRegistry();
  const tool = args.find(a => !a.startsWith('-'));
  if (!tool) {
    console.error('cas9-survey by-tool: provide a tool name');
    return 2;
  }

  const introduced = [];
  const consumed = [];
  for (const [flag, entry] of Object.entries(reg.flags)) {
    if (entry['introduced-by'] === tool) introduced.push(flag);
    if (entry['consumed-by'].includes(tool)) consumed.push(flag);
  }

  console.log(`Tool: ${tool}`);
  console.log(`\nIntroduced ${introduced.length} flag(s):`);
  for (const f of introduced.sort()) console.log(`  ${f}`);
  console.log(`\nConsumes ${consumed.length} flag(s):`);
  for (const f of consumed.sort()) console.log(`  ${f}`);
  return 0;
}

function cmdCheck() {
  const reg = loadRegistry();
  let issues = 0;

  // 1. TODOs present?
  const todos = Object.entries(reg.flags)
    .filter(([_, e]) => e.category === 'TODO' || (e.meaning && e.meaning.startsWith('TODO')));
  if (todos.length > 0) {
    console.log(`✗ ${todos.length} flag(s) have TODO placeholders:`);
    for (const [f, _] of todos) console.log(`    ${f}`);
    issues++;
  } else {
    console.log('✓ No TODO placeholders.');
  }

  // 2. Validate every entry has required fields
  let badEntries = 0;
  const required = ['category', 'namespace', 'detail-format', 'detail-required', 'meaning', 'introduced-by', 'consumed-by'];
  for (const [flag, entry] of Object.entries(reg.flags)) {
    for (const f of required) {
      if (entry[f] === undefined) {
        console.log(`✗ ${flag} missing required field '${f}'`);
        badEntries++;
      }
    }
  }
  if (badEntries === 0) {
    console.log('✓ All entries have required fields.');
  } else {
    issues++;
  }

  // 3. Validate enum entries have detail-values
  let badEnums = 0;
  for (const [flag, entry] of Object.entries(reg.flags)) {
    if (entry['detail-format'] === 'enum' && (!entry['detail-values'] || entry['detail-values'].length === 0)) {
      console.log(`✗ ${flag} is enum but has no detail-values`);
      badEnums++;
    }
  }
  if (badEnums === 0) {
    console.log('✓ All enum flags have detail-values.');
  } else {
    issues++;
  }

  // 4. Validate namespaces are declared
  let badNs = 0;
  for (const [flag, entry] of Object.entries(reg.flags)) {
    if (!reg.namespaces[entry.namespace]) {
      console.log(`✗ ${flag} uses undeclared namespace '${entry.namespace}'`);
      badNs++;
    }
  }
  if (badNs === 0) {
    console.log('✓ All namespaces are declared.');
  } else {
    issues++;
  }

  // 5. Orphan count (warning only)
  const orphans = Object.entries(reg.flags).filter(([_, e]) => e['consumed-by'].length === 0);
  if (orphans.length > 0) {
    console.log(`⚠ ${orphans.length} orphan flag(s) with no consumers (run 'cas9-survey orphans')`);
  } else {
    console.log('✓ No orphan flags.');
  }

  console.log('');
  if (issues === 0) {
    console.log('cas9-survey: registry healthy.');
    return 0;
  } else {
    console.log(`cas9-survey: ${issues} issue(s) require attention.`);
    return 1;
  }
}

function usage() {
  console.error(`usage: cas9-survey <command> [args]
commands:
  list [--namespace <ns>]    list all flags
  orphans                    flags with no declared consumers
  unknown <files...>         flags emitted but not registered
  todos                      flags with TODO placeholders
  by-tool <tool>             flags introduced/consumed by a tool
  check                      full health check (exits nonzero on issues)`);
}

const cmd = process.argv[2];
const args = process.argv.slice(3);

let exitCode = 0;
switch (cmd) {
  case 'list':    cmdList(args); break;
  case 'orphans': exitCode = cmdOrphans(); break;
  case 'unknown': exitCode = cmdUnknown(args); break;
  case 'todos':   exitCode = cmdTodos(); break;
  case 'by-tool': exitCode = cmdByTool(args); break;
  case 'check':   exitCode = cmdCheck(); break;
  default:        usage(); exitCode = 2;
}
process.exit(exitCode);
