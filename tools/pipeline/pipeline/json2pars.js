#!/usr/bin/env node
/* json2pars.js — JSON → .pars JSON AST
 *
 * Treats JSON as data, baking it into the NB binary as a constant.
 * Output is a Program with a single function `get_data` that returns
 * the JSON value as an ObjectLiteral / ArrayLiteral / primitive.
 *
 * Cas9 discipline: every node carries source-line metadata and
 * preserves original key order. nb2json walks the NB output and
 * reconstructs identical JSON.
 *
 * Usage: node json2pars.js foo.json > foo.pars
 *
 * Constraints in v1:
 *   - Object keys must be valid identifiers (no spaces or special
 *     chars). Real JSON allows arbitrary string keys; we'll relax
 *     this when we have a substrate path for keyed lookup.
 *   - Arrays are homogeneous (all i32, all str, or all-objects-of-
 *     same-shape). Mixed-type arrays defer to a tagged-value layout
 *     which the substrate doesn't support yet.
 *   - Numbers: integer literals → i32, with-dot/exponent → f32. JSON
 *     doesn't distinguish int and float; we infer from formatting.
 *
 * Function emitted:
 *   function get_data() { return <the data>; }
 *
 * Future: also emit accessor functions per top-level key (e.g.
 * get_data_port() returning the .port value) so callers don't have
 * to traverse the object.
 */
'use strict';

const fs = require('fs');
const path = require('path');

if (process.argv.length < 3) {
  console.error('usage: node json2pars.js <input.json>');
  process.exit(2);
}
const SRC_PATH = process.argv[2];
const src = fs.readFileSync(SRC_PATH, 'utf8');
let pos = 0;
const len = src.length;
let line = 1;

function lineAt(p) {
  let l = 1;
  for (let i = 0; i < p && i < len; i++) {
    if (src[i] === '\n') l++;
  }
  return l;
}

function err(msg) {
  throw new Error(`json2pars: ${msg} at line ${lineAt(pos)} of ${path.basename(SRC_PATH)}`);
}

// ─── Lexer / parser combined (recursive descent over JSON) ─────────────────

function skipWhitespace() {
  while (pos < len && /\s/.test(src[pos])) pos++;
}

function parseValue() {
  skipWhitespace();
  if (pos >= len) err('unexpected end of input');
  const startLine = lineAt(pos);
  const c = src[pos];

  if (c === '{') return parseObject(startLine);
  if (c === '[') return parseArray(startLine);
  if (c === '"') return parseString(startLine);
  if (c === '-' || /[0-9]/.test(c)) return parseNumber(startLine);
  if (src.substr(pos, 4) === 'true')  { pos += 4; return { type: 'BoolLiteral', value: true,  loc: { line: startLine } }; }
  if (src.substr(pos, 5) === 'false') { pos += 5; return { type: 'BoolLiteral', value: false, loc: { line: startLine } }; }
  if (src.substr(pos, 4) === 'null')  { pos += 4; return { type: 'NullLiteral', loc: { line: startLine } }; }
  err(`unexpected character '${c}'`);
}

function parseObject(startLine) {
  pos++;     // consume '{'
  const properties = [];
  skipWhitespace();
  if (src[pos] === '}') { pos++; return { type: 'ObjectLiteral', properties, loc: { line: startLine } }; }
  while (true) {
    skipWhitespace();
    if (src[pos] !== '"') err('expected string key');
    const keyLine = lineAt(pos);
    const keyStart = pos;
    const keyNode = parseString(keyLine);
    const key = keyNode.value;
    // Validate the key fits our identifier constraint
    if (!/^[A-Za-z_][A-Za-z0-9_]*$/.test(key)) {
      err(`object key '${key}' must be a valid identifier (no spaces or special chars) — substrate doesn't yet support arbitrary string keys`);
    }
    skipWhitespace();
    if (src[pos] !== ':') err("expected ':'");
    pos++;
    skipWhitespace();
    const value = parseValue();
    properties.push({
      name: key,
      value,
      shorthand: false,
      _jsonLine: keyLine,        // Cas9: preserves original line of this key
    });
    skipWhitespace();
    if (src[pos] === ',') { pos++; continue; }
    if (src[pos] === '}') { pos++; break; }
    err("expected ',' or '}'");
  }
  return { type: 'ObjectLiteral', properties, loc: { line: startLine } };
}

function parseArray(startLine) {
  pos++;     // consume '['
  const elements = [];
  skipWhitespace();
  if (src[pos] === ']') { pos++; return { type: 'ArrayLiteral', elements, loc: { line: startLine } }; }
  while (true) {
    skipWhitespace();
    elements.push(parseValue());
    skipWhitespace();
    if (src[pos] === ',') { pos++; continue; }
    if (src[pos] === ']') { pos++; break; }
    err("expected ',' or ']'");
  }
  return { type: 'ArrayLiteral', elements, loc: { line: startLine } };
}

function parseString(startLine) {
  if (src[pos] !== '"') err('expected string');
  pos++;
  let s = '';
  while (pos < len && src[pos] !== '"') {
    if (src[pos] === '\\') {
      const e = src[pos + 1];
      if (e === 'n') s += '\n';
      else if (e === 't') s += '\t';
      else if (e === 'r') s += '\r';
      else if (e === '"') s += '"';
      else if (e === '\\') s += '\\';
      else if (e === '/') s += '/';
      else if (e === 'b') s += '\b';
      else if (e === 'f') s += '\f';
      else if (e === 'u') {
        const hex = src.substr(pos + 2, 4);
        if (!/^[0-9a-fA-F]{4}$/.test(hex)) err('bad \\u escape');
        s += String.fromCharCode(parseInt(hex, 16));
        pos += 6;
        continue;
      }
      else err(`unknown escape '\\${e}'`);
      pos += 2;
      continue;
    }
    s += src[pos++];
  }
  if (pos >= len) err('unterminated string');
  pos++;       // closing quote
  return { type: 'StringLiteral', value: s, loc: { line: startLine } };
}

function parseNumber(startLine) {
  const start = pos;
  if (src[pos] === '-') pos++;
  while (pos < len && /[0-9]/.test(src[pos])) pos++;
  let kind = 'int';
  if (src[pos] === '.') {
    kind = 'float';
    pos++;
    while (pos < len && /[0-9]/.test(src[pos])) pos++;
  }
  if (src[pos] === 'e' || src[pos] === 'E') {
    kind = 'float';
    pos++;
    if (src[pos] === '+' || src[pos] === '-') pos++;
    while (pos < len && /[0-9]/.test(src[pos])) pos++;
  }
  const raw = src.substring(start, pos);
  const value = parseFloat(raw);
  return { type: 'NumberLiteral', value, kind, raw, loc: { line: startLine } };
}

// ─── Build the .pars program ───────────────────────────────────────────────

const dataNode = parseValue();
skipWhitespace();
if (pos < len) err('extra input after JSON value');

// Wrap in a function: `function get_data() { return <data>; }`
// With JSDoc comment carrying the lang + source metadata.

const program = {
  type: 'Program',
  source: path.basename(SRC_PATH),
  _jsonSource: path.basename(SRC_PATH),    // Cas9: original source file
  body: [{
    type: 'FunctionDeclaration',
    name: 'get_data',
    params: [],
    body: [{
      type: 'Return',
      argument: dataNode,
      loc: { line: 1 },
    }],
    jsdoc: '@lang json @source ' + path.basename(SRC_PATH),
    loc: { line: 1 },
    _jsonSource: path.basename(SRC_PATH),
  }],
};

process.stdout.write(JSON.stringify(program, null, 2) + '\n');
