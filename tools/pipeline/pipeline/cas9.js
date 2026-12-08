#!/usr/bin/env node
/* cas9.js — Cas9 v2 protocol library
 *
 * Translators and backends import this to validate Cas9 annotations
 * against cas9-registry.json. Provides:
 *   - loadRegistry(path)             read the registry from disk
 *   - setMode('strict'|'dev'|'off')  control validation behavior
 *   - declareEmitter(toolName)       register this tool as a producer
 *   - declareConsumer(tool, flags)   register this tool as consumer of these flags
 *   - emit(flag, detail)             validate + format an annotation line
 *   - parseLine(line)                extract {flag, detail} from a NB source line
 *   - saveRegistry()                 write back if mutated (called automatically on exit)
 *
 * Modes:
 *   strict — unknown flags throw. Use for production builds and CI.
 *   dev    — unknown flags auto-register with TODO placeholders. Use during development.
 *   off    — no validation, emit verbatim. Use for hot paths and debug builds.
 *
 * Honest-failure design: validation problems are loud (clear errors with
 * suggestions), the file format is minimal (JSON, no exotic types), and
 * the protocol degrades gracefully when the registry is missing.
 */
'use strict';

const fs = require('fs');

let registry = null;
let registryPath = null;
let mode = 'dev';
let emitterTool = null;
let dirty = false;

const VALID_FORMATS = new Set([
  'none', 'string', 'number', 'enum', 'function-name',
  'var-name', 'type-list', 'position', 'free'
]);

const VALID_CATEGORIES = new Set([
  'origin', 'control-flow', 'semantics', 'types', 'backend'
]);

function loadRegistry(path) {
  registryPath = path;
  if (!fs.existsSync(path)) {
    console.error('cas9: registry not found at ' + path + ', running with empty registry');
    registry = { version: '2.0', updated: nowIso(), namespaces: {}, flags: {} };
    return;
  }
  const raw = fs.readFileSync(path, 'utf8');
  registry = JSON.parse(raw);
  if (!registry.flags) registry.flags = {};
  if (!registry.namespaces) registry.namespaces = {};
}

function setMode(m) {
  if (m !== 'strict' && m !== 'dev' && m !== 'off') {
    throw new Error(`cas9: invalid mode '${m}', expected strict|dev|off`);
  }
  mode = m;
}

function declareEmitter(tool) {
  emitterTool = tool;
}

function declareConsumer(tool, flags) {
  if (!registry) {
    console.error('cas9: declareConsumer called before loadRegistry');
    return;
  }
  for (const flag of flags) {
    const entry = registry.flags[flag];
    if (!entry) {
      console.error(`cas9: ${tool} declares consumption of unknown flag '${flag}'`);
      continue;
    }
    if (!entry['consumed-by'].includes(tool)) {
      entry['consumed-by'].push(tool);
      dirty = true;
    }
  }
}

function emit(flag, detail) {
  if (mode === 'off') {
    return formatLine(flag, detail);
  }

  if (!registry) {
    if (mode === 'strict') {
      throw new Error('cas9: emit() called in strict mode without loaded registry');
    }
    return formatLine(flag, detail);
  }

  const entry = registry.flags[flag];

  if (!entry) {
    if (mode === 'strict') {
      const suggestion = suggestSimilarFlag(flag);
      const hint = suggestion ? ` Did you mean '${suggestion}'?` : '';
      throw new Error(
        `cas9: unknown flag '${flag}' (strict mode).${hint}\n` +
        `      Add to ${registryPath || 'cas9-registry.json'} or change mode to 'dev'.`
      );
    }
    autoRegister(flag, detail);
  } else {
    validateDetail(flag, detail, entry);
  }

  return formatLine(flag, detail);
}

function parseLine(line) {
  // Match `  // @flag detail` with optional indentation, ignore non-Cas9 comments
  const m = /^\s*\/\/\s*(@[a-z][a-z0-9-]*)(?:\s+(.+?))?\s*$/.exec(line);
  if (!m) return null;
  return { flag: m[1], detail: m[2] || '' };
}

function saveRegistry() {
  if (!dirty || !registryPath) return;
  registry.updated = nowIso();
  fs.writeFileSync(registryPath, JSON.stringify(registry, null, 2) + '\n');
  dirty = false;
}

// ─── internals ──────────────────────────────────────────────────────────

function formatLine(flag, detail) {
  return '  // ' + flag + (detail ? ' ' + detail : '') + '\n';
}

function autoRegister(flag, detail) {
  if (!emitterTool) {
    console.error(`cas9: auto-registering '${flag}' but no emitter declared; using 'unknown'`);
  }
  const inferredFormat = inferFormat(detail);
  registry.flags[flag] = {
    category: 'TODO',
    namespace: inferNamespace(flag),
    'detail-format': inferredFormat,
    'detail-required': detail !== undefined && detail !== null && detail !== '',
    meaning: `TODO: registered automatically by ${emitterTool || 'unknown'} on ${nowIso()}, please fill in`,
    'introduced-by': emitterTool || 'unknown',
    'introduced-at': nowIso().split('T')[0],
    'consumed-by': [],
    examples: [formatLine(flag, detail).trim()]
  };
  dirty = true;
  console.error(
    `cas9: auto-registered new flag '${flag}' with TODO placeholders.\n` +
    `      Please fill in ${registryPath || 'cas9-registry.json'} before commit.`
  );
}

function inferFormat(detail) {
  if (detail === undefined || detail === null || detail === '') return 'none';
  if (/^\d+$/.test(detail)) return 'number';
  if (/^\d+(:\d+)?$/.test(detail)) return 'position';
  if (/^[a-zA-Z_][a-zA-Z0-9_]*$/.test(detail)) return 'var-name';
  return 'free';
}

function inferNamespace(flag) {
  // Flag names like @wasm-shape → wasm namespace
  const m = /^@([a-z]+)-/.exec(flag);
  if (m && registry.namespaces[m[1]]) return m[1];
  return 'general';
}

function validateDetail(flag, detail, entry) {
  const required = entry['detail-required'];
  const format = entry['detail-format'];
  const present = detail !== undefined && detail !== null && detail !== '';

  if (required && !present) {
    fail(flag, `requires a detail value, none given`);
  }
  if (!required && present && format === 'none') {
    fail(flag, `does not accept a detail value, got '${detail}'`);
  }
  if (!present) return;

  switch (format) {
    case 'none':
      fail(flag, `does not accept a detail value, got '${detail}'`);
      break;
    case 'string':
    case 'free':
      // any non-empty string is ok
      break;
    case 'number':
      if (!/^-?\d+$/.test(String(detail).trim())) {
        fail(flag, `expected number, got '${detail}'`);
      }
      break;
    case 'enum':
      if (!entry['detail-values'] || !entry['detail-values'].includes(detail)) {
        const valid = entry['detail-values'] ? entry['detail-values'].join('|') : '<no values defined>';
        fail(flag, `expected one of [${valid}], got '${detail}'`);
      }
      break;
    case 'function-name':
    case 'var-name':
      if (!/^[a-zA-Z_][a-zA-Z0-9_]*$/.test(detail)) {
        fail(flag, `expected identifier, got '${detail}'`);
      }
      break;
    case 'type-list':
      if (!/^[a-z][a-z0-9_]*(\s+[a-z][a-z0-9_]*)*$/.test(detail.trim())) {
        fail(flag, `expected space-separated type list, got '${detail}'`);
      }
      break;
    case 'position':
      if (!/^\d+(:\d+)?$/.test(detail.trim())) {
        fail(flag, `expected line or line:col, got '${detail}'`);
      }
      break;
    default:
      console.error(`cas9: unknown detail-format '${format}' for flag '${flag}'`);
  }
}

function fail(flag, msg) {
  if (mode === 'strict') {
    throw new Error(`cas9: ${flag} ${msg}`);
  } else {
    console.error(`cas9: ${flag} ${msg} (warning, dev mode)`);
  }
}

function suggestSimilarFlag(flag) {
  if (!registry || !registry.flags) return null;
  const candidates = Object.keys(registry.flags);
  let best = null, bestDist = Infinity;
  for (const c of candidates) {
    const d = levenshtein(flag, c);
    if (d < bestDist && d <= 3) {
      best = c;
      bestDist = d;
    }
  }
  return best;
}

function levenshtein(a, b) {
  if (a.length === 0) return b.length;
  if (b.length === 0) return a.length;
  const m = [];
  for (let i = 0; i <= b.length; i++) m[i] = [i];
  for (let j = 0; j <= a.length; j++) m[0][j] = j;
  for (let i = 1; i <= b.length; i++) {
    for (let j = 1; j <= a.length; j++) {
      m[i][j] = b[i-1] === a[j-1]
        ? m[i-1][j-1]
        : Math.min(m[i-1][j-1] + 1, m[i][j-1] + 1, m[i-1][j] + 1);
    }
  }
  return m[b.length][a.length];
}

function nowIso() {
  return new Date().toISOString().replace(/\.\d+Z$/, 'Z');
}

// Save on exit if mutated
process.on('exit', saveRegistry);

module.exports = {
  loadRegistry,
  setMode,
  declareEmitter,
  declareConsumer,
  emit,
  parseLine,
  saveRegistry
};
