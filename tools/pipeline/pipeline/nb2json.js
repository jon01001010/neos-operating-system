#!/usr/bin/env node
/* nb2json.js — Reconstruct original JSON from NB.
 *
 * Walks the NB output of `json2pars | parstype | pars2nb` and pulls
 * out the data baked in by the get_data() function. Uses the @json-key
 * Cas9 annotations and the @js-string-literal pool to recover values.
 *
 * Pipeline:    foo.json → json2pars → parstype → pars2nb → foo.nb
 * Round-trip:                                     foo.nb  → nb2json → foo.json
 *
 * For round-trip correctness, the annotations preserve original key
 * spelling and order. NumberLiteral kind ('int' vs 'float') is recoverable
 * from whether the value emits as `push` (int) or `pushf` (float).
 *
 * Usage: node nb2json.js foo.nb > foo.json
 */
'use strict';

const fs = require('fs');
const path = require('path');

// ─── Cas9 consumer declaration ────────────────────────────────────────────
// nb2json reads several @-annotations that pars2nb emits, so it declares
// itself as a consumer. This populates the `consumed-by` columns in the
// registry, making the producer→consumer dependency explicit.
const cas9 = require('./cas9');
cas9.loadRegistry(path.join(__dirname, 'cas9-registry.json'));
cas9.declareConsumer('nb2json', [
  '@js-string-literal',
  '@json-key',
  '@js-string-pool-size',
]);
cas9.saveRegistry();

if (process.argv.length < 3) {
  console.error('usage: node nb2json.js <input.nb>');
  process.exit(2);
}
const SRC = process.argv[2];
const lines = fs.readFileSync(SRC, 'utf8').split('\n');

// ─── Pass 1: extract string literal pool and shape table ──────────────────

const stringPool = {};      // id → string value
const shapes = {};          // shape id → [{name, type, offset}, ...]
let totalSize = {};         // shape id → totalSize

for (let i = 0; i < lines.length; i++) {
  const line = lines[i].trim();
  // // @js-string-literal 0 "neos"
  let m = line.match(/^\/\/\s*@js-string-literal\s+(\d+)\s+"((?:[^"\\]|\\.)*)"$/);
  if (m) {
    const id = parseInt(m[1]);
    let s = m[2];
    s = s.replace(/\\(.)/g, (_, c) => c === 'n' ? '\n' : c === 't' ? '\t' : c === '"' ? '"' : c);
    stringPool[id] = s;
    continue;
  }
  // // @js-shape 0 { port:i32@0, name:str@4, limits:arr@12, debug:i32@16 } size=20
  m = line.match(/^\/\/\s*@js-shape\s+(\d+)\s*\{\s*(.+?)\s*\}\s*size=(\d+)$/);
  if (m) {
    const sid = parseInt(m[1]);
    const fieldsRaw = m[2];
    const sz = parseInt(m[3]);
    const fields = fieldsRaw.split(',').map(part => {
      const fm = part.trim().match(/^([A-Za-z_][A-Za-z0-9_]*):([a-z][a-z0-9]*)@(\d+)$/);
      if (!fm) throw new Error(`nb2json: bad shape field '${part}' on line ${i + 1}`);
      return { name: fm[1], type: fm[2], offset: parseInt(fm[3]) };
    });
    shapes[sid] = fields;
    totalSize[sid] = sz;
  }
}

// ─── Pass 2: find the get_data() function and walk its body ───────────────

let inGetData = false;
let funcLines = [];
for (let i = 0; i < lines.length; i++) {
  const line = lines[i];
  if (line.match(/^\s*(export\s+)?func\s+get_data\b/)) {
    inGetData = true;
    funcLines = [];
    continue;
  }
  if (inGetData) {
    if (line.match(/^end\s*$/)) {
      inGetData = false;
      break;
    }
    funcLines.push({ text: line, raw: line.trim(), num: i + 1 });
  }
}
if (funcLines.length === 0) {
  console.error('nb2json: no get_data() function found');
  process.exit(1);
}

// ─── Pass 3: walk the function body, tracking what value get_data returns ─
//
// The body is a sequence of NB ops. We interpret it as a tiny stack
// machine to reconstruct the JSON value. Each instruction either pushes
// a known value, performs a recognized operation, or is an annotation.

let idx = 0;
function nextOp() {
  while (idx < funcLines.length) {
    const l = funcLines[idx];
    const r = l.raw;
    if (r.startsWith('//') || r === '') { idx++; continue; }
    return l;
  }
  return null;
}

// Parse an ObjectLiteral construction. Returns {type:'object', fields: ...}
// representing the JSON, with fields in the original key order.
//
// The expected NB sequence:
//   push <size>
//   call mem_alloc
//   set _objbaseN
//   <per-field: optional @json-key annotation, then field-write code>
//   get _objbaseN          ← returns the object addr
function parseObjectLiteral(shapeId) {
  const shape = shapes[shapeId];
  if (!shape) throw new Error(`nb2json: unknown shape ${shapeId}`);
  const fieldByName = {};
  // Skip alloc preamble: push N, call mem_alloc, set _objbaseN
  expect(/^push\s+\d+$/);
  expect(/^call\s+mem_alloc$/);
  const baseLine = expect(/^set\s+(_objbase\d+|_t)$/);
  const baseLocal = baseLine.match[1];

  // Now read fields. Each field is preceded by `@json-key NAME` and ends
  // with a store. The value pattern depends on the field's type.
  const fieldsOut = [];
  while (true) {
    // Look for next @json-key annotation OR `get _objbaseN` (end-of-object).
    const peek = nextRawWithComment();
    if (!peek) break;
    if (peek.raw.startsWith('//')) {
      const m = peek.raw.match(/^\/\/\s*@json-key\s+—\s+(\S+)/);
      if (m) {
        idx++;     // consume the annotation
        const fieldName = m[1];
        const fieldDecl = shape.find(f => f.name === fieldName);
        if (!fieldDecl) throw new Error(`nb2json: unknown field '${fieldName}' in shape`);
        const value = parseFieldValue(fieldDecl, baseLocal);
        fieldsOut.push({ name: fieldName, value });
        continue;
      }
      // Skip other comments
      idx++;
      continue;
    }
    // Non-comment instruction: should be `get baseLocal` (sentinel for return)
    if (peek.raw === 'get ' + baseLocal) {
      idx++;     // consume
      break;
    }
    // unknown — skip
    idx++;
  }
  return { kind: 'object', shapeId, fields: fieldsOut };
}

function nextRawWithComment() {
  return idx < funcLines.length ? funcLines[idx] : null;
}

function expect(re) {
  while (idx < funcLines.length) {
    const l = funcLines[idx];
    if (l.raw.startsWith('//') || l.raw === '') { idx++; continue; }
    const m = l.raw.match(re);
    if (!m) throw new Error(`nb2json: expected ${re} but got '${l.raw}' at line ${l.num}`);
    idx++;
    return { match: m, line: l };
  }
  throw new Error(`nb2json: ran off end while expecting ${re}`);
}

function parseFieldValue(fieldDecl, baseLocal) {
  // Each field-write is one of these patterns. Skip ahead until we see a
  // store/fstore that ends the field. Track what was pushed last as the
  // value to emit.
  //
  // For i32: get base; [push offset; add;] push V; store
  // For f32: get base; [push offset; add;] pushf V; fstore
  // For str: <emit value into _s_la/_s_aa>; get base; ...; store; get base; ...; store
  // For arr: get base; [push offset; add;] <arr literal: push cap; arr_new; tee _t; drop; arr_push×N>; store
  // For obj: get base; [push offset; add;] <nested object literal>; store

  const t = fieldDecl.type;
  if (t === 'str') {
    // String-literal emit pattern (the value):
    //   push <len>         ; literal length (pushed first, ignored — we'll use pool)
    //   push <id>           ; literal id
    //   call host_js_str_intern
    //   set _s_aa
    //   set _s_la
    // Then two stores (len at offset, addr at offset+4):
    //   get baseLocal; (push offset; add;)? get _s_la; store
    //   get baseLocal; push offset+4; add; get _s_aa; store
    expect(/^push\s+\d+$/);                             // length
    const idLine = expect(/^push\s+(\d+)$/);             // id
    const literalId = parseInt(idLine.match[1]);
    expect(/^call\s+host_js_str_intern$/);
    expect(/^set\s+_s_aa$/);
    expect(/^set\s+_s_la$/);
    // Skip the two store sequences: each is `get base; (push N; add)?; get _s_X; store`.
    let stores = 0;
    while (idx < funcLines.length && stores < 2) {
      const l = funcLines[idx];
      if (l.raw.startsWith('//') || l.raw === '') { idx++; continue; }
      if (l.raw === 'store') { stores++; idx++; continue; }
      idx++;
    }
    return { kind: 'string', value: stringPool[literalId] || '' };
  }
  if (t === 'i32' || t === 'f32') {
    // get base; (push offset; add); push V; store
    expect(new RegExp(`^get\\s+${baseLocal}$`));
    // optional offset
    while (idx < funcLines.length) {
      const l = funcLines[idx];
      if (l.raw.startsWith('//') || l.raw === '') { idx++; continue; }
      break;
    }
    if (funcLines[idx].raw.match(/^push\s+\d+$/)) {
      const peek = funcLines[idx + 1];
      const isOffset = peek && peek.raw === 'add';
      if (isOffset) { idx += 2; }       // consume push offset; add
    }
    // Peek ahead for type-discriminator annotations: @js-bool, @js-null,
    // @js-undefined. They sit between the offset push and the value push.
    let kindHint = null;
    while (idx < funcLines.length) {
      const l = funcLines[idx];
      if (l.raw === '' || (l.raw.startsWith('//') && !l.raw.match(/^\/\/\s*@js-(bool|null|undefined)/))) {
        idx++;
        continue;
      }
      const bm = l.raw.match(/^\/\/\s*@js-bool\s+—\s+(true|false)/);
      if (bm) { kindHint = { kind: 'bool', value: bm[1] === 'true' }; idx++; continue; }
      if (l.raw.match(/^\/\/\s*@js-null/))      { kindHint = { kind: 'null' }; idx++; continue; }
      if (l.raw.match(/^\/\/\s*@js-undefined/)) { kindHint = { kind: 'null' }; idx++; continue; }
      break;
    }
    // Now the value push.
    const pushLine = expect(/^(push|pushf)\s+(\S+)$/);
    const op = pushLine.match[1];
    let v;
    if (op === 'pushf') {
      const bits = parseInt(pushLine.match[2]);
      const buf = Buffer.alloc(4);
      buf.writeUInt32LE(bits, 0);
      v = buf.readFloatLE(0);
    } else {
      v = parseInt(pushLine.match[2]);
    }
    expect(/^(store|fstore)$/);
    if (kindHint && kindHint.kind === 'bool') return { kind: 'bool', value: kindHint.value };
    if (kindHint && kindHint.kind === 'null') return { kind: 'null' };
    if (t === 'f32') return { kind: 'number-float', value: v };
    return { kind: 'number-int', value: v };
  }
  if (t === 'arr') {
    // get base; [push offset; add]; push cap; arr_new; tee _t; drop; (get _t; push X; arr_push)*; get _t; store
    expect(new RegExp(`^get\\s+${baseLocal}$`));
    while (idx < funcLines.length) {
      const l = funcLines[idx];
      if (l.raw.startsWith('//') || l.raw === '') { idx++; continue; }
      break;
    }
    if (funcLines[idx].raw.match(/^push\s+\d+$/)) {
      const peek = funcLines[idx + 1];
      if (peek && peek.raw === 'add') { idx += 2; }
    }
    expect(/^push\s+\d+$/);                 // cap
    expect(/^call\s+arr_new$/);
    expect(/^tee\s+_t$/);
    expect(/^drop$/);
    const elements = [];
    // Loop: get _t; push V; call arr_push  (until we see get _t followed by store)
    while (true) {
      while (idx < funcLines.length) {
        const l = funcLines[idx];
        if (l.raw.startsWith('//') || l.raw === '') { idx++; continue; }
        break;
      }
      if (funcLines[idx].raw === 'get _t') {
        // Check what follows: push V; call arr_push  → element
        //                     store                  → end of array
        const peek1 = funcLines[idx + 1];
        const peek2 = funcLines[idx + 2];
        if (peek1 && peek1.raw === 'store') {
          idx += 2;     // consume get _t; store
          break;
        }
        if (peek1 && peek1.raw.match(/^push\s+(-?\d+)$/) &&
            peek2 && peek2.raw === 'call arr_push') {
          const v = parseInt(peek1.raw.match(/^push\s+(-?\d+)$/)[1]);
          elements.push({ kind: 'number-int', value: v });
          idx += 3;
          continue;
        }
        // unknown — bail
        break;
      } else {
        // shouldn't happen
        break;
      }
    }
    return { kind: 'array', elements };
  }
  if (t === 'obj') {
    // Nested object literal at the field site.
    expect(new RegExp(`^get\\s+${baseLocal}$`));
    while (idx < funcLines.length) {
      const l = funcLines[idx];
      if (l.raw.startsWith('//') || l.raw === '') { idx++; continue; }
      break;
    }
    if (funcLines[idx].raw.match(/^push\s+\d+$/)) {
      const peek = funcLines[idx + 1];
      if (peek && peek.raw === 'add') { idx += 2; }
    }
    // The nested object literal — find its shape from the @js-shape annotation
    // that immediately precedes the nested literal's push/alloc. Scan forward
    // through upcoming comments (we haven't consumed them yet).
    let sid = -1;
    for (let k = idx; k < funcLines.length; k++) {
      const f = funcLines[k];
      if (!f) break;
      const r = f.raw;
      // Stop scanning if we hit a non-comment instruction other than what
      // a literal preamble would contain. We're tolerant: just look for
      // the @js-shape annotation; if we don't find it before the alloc,
      // bail.
      const m = r.match(/^\/\/\s*@js-shape\s+—\s+(\d+)/);
      if (m) { sid = parseInt(m[1]); break; }
      if (r === '' || r.startsWith('//')) continue;
      // First non-comment instruction without finding shape: bail
      break;
    }
    if (sid < 0) throw new Error('nb2json: cannot determine nested obj shape');
    const obj = parseObjectLiteral(sid);
    expect(/^store$/);
    return obj;
  }
  throw new Error(`nb2json: unknown field type ${t}`);
}

function skipUntilMatch(re) {
  while (idx < funcLines.length) {
    const l = funcLines[idx];
    if (l.raw.startsWith('//') || l.raw === '') { idx++; continue; }
    if (l.raw.match(re)) return l;
    idx++;
  }
  return null;
}

// ─── Pass 4: drive parsing — find the top-level object literal ────────────

// Find the top-level @js-shape — annotation in the function body.
let topShape = -1;
for (const l of funcLines) {
  const m = l.raw.match(/^\/\/\s*@js-shape\s+—\s+(\d+)/);
  if (m) { topShape = parseInt(m[1]); break; }
}
if (topShape < 0) {
  console.error('nb2json: no top-level @js-shape annotation found');
  process.exit(1);
}

// Skip past any leading comments to the first push instruction.
while (idx < funcLines.length) {
  const l = funcLines[idx];
  if (l.raw.startsWith('//') || l.raw === '') { idx++; continue; }
  if (l.raw.match(/^push\s+\d+$/)) break;
  idx++;
}

const result = parseObjectLiteral(topShape);

// ─── Render the recovered structure as JSON ───────────────────────────────

function render(node, indent) {
  const pad = '  '.repeat(indent);
  if (node.kind === 'object') {
    if (node.fields.length === 0) return '{}';
    const lines = node.fields.map(f =>
      pad + '  "' + f.name + '": ' + render(f.value, indent + 1));
    return '{\n' + lines.join(',\n') + '\n' + pad + '}';
  }
  if (node.kind === 'array') {
    if (node.elements.length === 0) return '[]';
    const items = node.elements.map(e => render(e, indent + 1));
    return '[' + items.join(', ') + ']';
  }
  if (node.kind === 'string')       return JSON.stringify(node.value);
  if (node.kind === 'number-int')   return String(node.value);
  if (node.kind === 'number-float') return String(node.value);
  if (node.kind === 'bool')         return node.value ? 'true' : 'false';
  if (node.kind === 'null')         return 'null';
  return '/* unknown */';
}

process.stdout.write(render(result, 0) + '\n');
