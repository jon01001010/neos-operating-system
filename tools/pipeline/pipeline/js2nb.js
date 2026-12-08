#!/usr/bin/env node
/* js2nb.js — JavaScript → NB text translator (v0.4)
 *
 * v0.4 adds arrays to the v0.3 numeric+string+object subset. Arrays are
 * handle-based: an array value is one i32 slot holding an id assigned
 * by the substrate's `array` module. All operations go through the
 * array module's exported functions: arr_new, arr_get, arr_set,
 * arr_push, arr_pop, arr_len, arr_fill.
 *
 * The .nb output declares `// requires: array` whenever arrays are
 * used. On the substrate, the loader resolves arr_* against array.nb.
 *
 * Element type in v0.4: i32 only (the substrate array module exposes
 * i32 get/set). String elements, float elements, object elements need
 * either a different array module or tagged-value support — deferred
 * to v0.4.1+.
 *
 * Scope of v0.4 (additions over v0.3):
 *   - Array literals [a, b, c]
 *   - arr.length
 *   - arr[i] read and arr[i] = v write
 *   - arr.push(x), arr.pop()
 *   - Array as function param and return value
 *   - Empty array []
 *
 * Not in v0.4:
 *   - Mixed-type arrays (string elements, object elements)
 *   - Array methods: map, filter, reduce, slice, splice, concat,
 *     indexOf, includes, sort, reverse, forEach, etc. (deferred)
 *   - Array destructuring: const [a, b] = arr
 *   - Spread: [...arr]
 *   - Multi-dimensional shorthand: arr[i][j] works (recursive lookup)
 *     but arr[i] must be a known array type at compile time
 *
 * v0.3 carryover: objects, field access, shape inference.
 * v0.2 carryover: strings, concat, eq, length, indexing.
 * v0.1 carryover: numeric subset.
 *
 * Cas9 additions:
 *   // @js-construct array-literal | array-index | array-set | array-push | array-pop | array-length
 *   // @js-typeof array
 *
 * Usage: node js2nb.js prog.js > prog.nb
 */
'use strict';

const fs = require('fs');
const path = require('path');

// ─── Source ────────────────────────────────────────────────────────────────

if (process.argv.length < 3) {
  console.error('usage: node js2nb.js <input.js>');
  process.exit(2);
}

const SRC_PATH = process.argv[2];
const src = fs.readFileSync(SRC_PATH, 'utf8');
let pos = 0;
const len = src.length;
let out = '';

// Track current source line for @source-line annotations.
function lineAt(p) {
  let n = 1;
  for (let i = 0; i < p && i < len; i++) if (src[i] === '\n') n++;
  return n;
}

// ─── String literal pool ──────────────────────────────────────────────────
// Each unique JS string literal gets an id. The harness/host loads them
// at module init; the module looks them up by id via host_js_str_intern.

const stringPool = [];           // id → { bytes: Buffer, escaped: string }
const stringPoolByValue = {};    // bytes (utf-8 string) → id

function internLiteral(jsString) {
  if (stringPoolByValue.hasOwnProperty(jsString)) return stringPoolByValue[jsString];
  const id = stringPool.length;
  stringPool.push({
    bytes: Buffer.from(jsString, 'utf8'),
    escaped: escapeForCas9(jsString),
    raw: jsString,
  });
  stringPoolByValue[jsString] = id;
  return id;
}

function escapeForCas9(s) {
  let out = '';
  for (let i = 0; i < s.length; i++) {
    const c = s.charCodeAt(i);
    if (c === 0x5c) out += '\\\\';
    else if (c === 0x22) out += '\\"';
    else if (c === 0x0a) out += '\\n';
    else if (c === 0x0d) out += '\\r';
    else if (c === 0x09) out += '\\t';
    else if (c >= 0x20 && c < 0x7f) out += s[i];
    else out += '\\x' + c.toString(16).padStart(2, '0');
  }
  return out;
}

// Parse a JS string literal at current `pos` (which points at the opening
// quote). Returns the decoded JS string. Advances pos past the closing quote.
function readStringLiteral() {
  const quote = src[pos];
  if (quote !== '"' && quote !== "'" && quote !== '`') {
    throw new Error(`js2nb: expected string literal at line ${lineAt(pos)}`);
  }
  if (quote === '`') {
    throw new Error(`js2nb: template literals not in v0.2 (line ${lineAt(pos)})`);
  }
  pos++;
  let s = '';
  while (pos < len && src[pos] !== quote) {
    if (src[pos] === '\\') {
      pos++;
      const esc = src[pos++];
      switch (esc) {
        case 'n': s += '\n'; break;
        case 'r': s += '\r'; break;
        case 't': s += '\t'; break;
        case '\\': s += '\\'; break;
        case '"': s += '"'; break;
        case "'": s += "'"; break;
        case '0': s += '\0'; break;
        case 'x': {
          const hex = src.slice(pos, pos + 2);
          pos += 2;
          s += String.fromCharCode(parseInt(hex, 16));
          break;
        }
        default: s += esc;
      }
    } else {
      s += src[pos++];
    }
  }
  if (pos >= len) throw new Error(`js2nb: unterminated string literal at line ${lineAt(pos)}`);
  pos++; // closing quote
  return s;
}

// ─── Lexer helpers ─────────────────────────────────────────────────────────
// We lex on demand. JS lexing is mostly whitespace+identifier/number/string
// /punctuator/operator. Regex literals are NOT supported in v0.1 — `/` is
// always division.

function peek(o) { o = o || 0; return pos + o < len ? src[pos + o] : '\0'; }
function next() { return pos < len ? src[pos++] : '\0'; }
function eof()  { return pos >= len; }

function skipWS() { while (pos < len && ' \t\r\n'.includes(src[pos])) pos++; }
function skipAll() {
  let g = 0;
  while (g++ < 100000) {
    skipWS();
    if (eof()) return;
    if (src[pos] === '/' && src[pos+1] === '/') {
      while (pos < len && src[pos] !== '\n') pos++;
      continue;
    }
    if (src[pos] === '/' && src[pos+1] === '*') {
      pos += 2;
      while (pos < len - 1 && !(src[pos] === '*' && src[pos+1] === '/')) pos++;
      pos += 2;
      continue;
    }
    return;
  }
}

function isIdStart(c) { return /[A-Za-z_$]/.test(c); }
function isIdCont(c)  { return /[A-Za-z0-9_$]/.test(c); }

function readIdent() {
  skipAll();
  if (!isIdStart(peek())) return '';
  let s = '';
  while (isIdCont(peek())) s += next();
  return s;
}

// Returns { kind: 'int'|'float', text: '...', value: number }
function readNumber() {
  skipAll();
  let s = '';
  let kind = 'int';
  if (peek() === '0' && (peek(1) === 'x' || peek(1) === 'X')) {
    s += next(); s += next();
    while (/[0-9a-fA-F]/.test(peek())) s += next();
    return { kind: 'int', text: s, value: parseInt(s, 16) };
  }
  while (/[0-9]/.test(peek())) s += next();
  if (peek() === '.') {
    kind = 'float';
    s += next();
    while (/[0-9]/.test(peek())) s += next();
  }
  if (peek() === 'e' || peek() === 'E') {
    kind = 'float';
    s += next();
    if (peek() === '+' || peek() === '-') s += next();
    while (/[0-9]/.test(peek())) s += next();
  }
  return { kind, text: s, value: parseFloat(s) };
}

function expect(c) {
  skipAll();
  if (peek() === c) pos++;
  else throw new Error(`js2nb: expected '${c}' at line ${lineAt(pos)}, got '${peek()}'`);
}
function eat(c) { skipAll(); if (peek() === c) { pos++; return true; } return false; }
function eatWord(w) {
  skipAll();
  const save = pos;
  for (let i = 0; i < w.length; i++) {
    if (peek(i) !== w[i]) return false;
  }
  if (isIdCont(peek(w.length))) return false;
  pos += w.length;
  return true;
}
function peekWord(w) {
  skipAll();
  for (let i = 0; i < w.length; i++) {
    if (peek(i) !== w[i]) return false;
  }
  if (isIdCont(peek(w.length))) return false;
  return true;
}

// Multi-char punctuator peek — returns the operator string or '' at this position.
// Order matters: longest first.
const OPS = [
  '>>>=', '>>>', '===', '!==', '**=',
  '<<=', '>>=', '&&=', '||=', '??=',
  '==', '!=', '<=', '>=', '&&', '||', '??',
  '<<', '>>', '++', '--',
  '+=', '-=', '*=', '/=', '%=', '&=', '|=', '^=', '**',
  '+', '-', '*', '/', '%', '&', '|', '^', '~', '!',
  '<', '>', '=', '?', ':', ',', ';', '(', ')', '{', '}', '[', ']'
];
function peekOp() {
  skipAll();
  for (const op of OPS) {
    let ok = true;
    for (let i = 0; i < op.length; i++) {
      if (peek(i) !== op[i]) { ok = false; break; }
    }
    if (ok) return op;
  }
  return '';
}
function eatOp(op) {
  if (peekOp() === op) { pos += op.length; return true; }
  return false;
}
function expectOp(op) {
  if (!eatOp(op)) throw new Error(`js2nb: expected '${op}' at line ${lineAt(pos)}`);
}

// ─── Output helpers ────────────────────────────────────────────────────────
function emit(s)   { out += s; }
function emitLn(s) { out += '  ' + s + '\n'; }
function emitFlag(flag, detail) {
  // Match house style: ' — ' separator like py2nb/java2nb
  out += '  // ' + flag + (detail ? ' — ' + detail : '') + '\n';
}

// ─── Shape table (for objects) ─────────────────────────────────────────────
// Each distinct object literal layout becomes a "shape": a list of named
// fields with types and offsets. Variables of type 'obj' carry their
// shape id in addition to the type tag. Two object literals with the
// same field names and types share a shape (deduped by signature).
//
// v0.3 supports only i32 fields. v0.3.1 will widen to str/f32 fields,
// which means fields can be multi-slot and the offset arithmetic changes.

const shapes = [];                    // id → { name, fields, totalSize, sig }
const shapeBySig = {};                // sig → id

function shapeSig(fields) {
  // Canonical signature: sorted by field name, name:type pairs joined.
  // Two literals { x:1, y:2 } and { y:2, x:1 } produce the same shape.
  return fields.map(f => f.name + ':' + f.type).sort().join('|');
}

function internShape(fields) {
  // fields: [{ name, type }] — type ∈ 'i32' | 'f32' | 'str'.
  const sig = shapeSig(fields);
  if (sig in shapeBySig) return shapeBySig[sig];
  const id = shapes.length;
  // Compute offsets sequentially based on field type widths.
  //   i32, f32: 4 bytes
  //   str    : 8 bytes (length i32 + address i32, length first at lower addr)
  let off = 0;
  const layoutFields = fields.map(f => {
    const size = (f.type === 'str') ? 8 : 4;
    const entry = { name: f.name, type: f.type, offset: off };
    off += size;
    return entry;
  });
  shapes.push({
    id,
    name: 'shape' + id,
    fields: layoutFields,
    totalSize: off,
    sig,
  });
  shapeBySig[sig] = id;
  return id;
}

function shapeFieldOffset(shapeId, fieldName) {
  const sh = shapes[shapeId];
  const f = sh.fields.find(f => f.name === fieldName);
  if (!f) throw new Error(`shape ${shapeId} (${sh.sig}) has no field '${fieldName}'`);
  return { offset: f.offset, type: f.type };
}

function shapeCas9(shapeId) {
  const sh = shapes[shapeId];
  const inner = sh.fields.map(f => `${f.name}:${f.type}@${f.offset}`).join(', ');
  return `${shapeId} { ${inner} }  size=${sh.totalSize}`;
}

// ─── Type tracking ─────────────────────────────────────────────────────────
// Each emitted expression leaves one or more values on the stack with a
// known type. We track the current expression's stack-top type; for strings
// the layout on the stack is [..., len, addr] (length deeper, address on top),
// so a single 'str' type tag implies two stack slots. For objects, a
// single 'obj' type tag implies one slot (the heap address) plus an
// associated shape id tracked separately. For arrays, a single 'arr' type
// tag implies one slot (the array id from the substrate's array module).
//
// Types: 'i32' | 'f32' | 'str' | 'obj' | 'arr'

let exprType = 'i32';
let exprShape = -1;          // shape id when exprType === 'obj', else ignored
function setET(t, shape) { exprType = t; exprShape = (shape === undefined ? -1 : shape); }
function getET()  { return exprType; }
function getES()  { return exprShape; }

// Track substrate dependencies needed for the // requires: header
let usesAlloc = false;
let usesArray = false;

// Slot count of a value type on the NB stack
function slotsOfType(t) { return t === 'str' ? 2 : 1; }

// Variable type registry (per-function): name → 'i32' | 'f32' | 'str' | 'obj'.
// For 'str' the function declares two NB locals: NAME_len and NAME_addr.
// For 'obj' the function declares one NB local (the address) and the
// shape id is recorded in varShape.
let varType = {};
let varShape = {};           // name → shape id (for obj-typed vars)
function vtype(name) {
  return varType[name] || 'i32';
}
function vshape(name) {
  return varShape[name];
}

// Emit a `get NAME` for a variable, expanding to two ops for strings.
function emitGet(name) {
  const t = vtype(name);
  if (t === 'str') {
    emitLn('get ' + name + '_len');
    emitLn('get ' + name + '_addr');
  } else {
    emitLn('get ' + name);
  }
}

// Emit a `set NAME` for a variable, expanding to two ops for strings.
// Stack must have the value's slots in canonical order: [..., len, addr]
// for strings, just [..., val] for primitives. set pops top first, so
// for strings we pop addr first, then len.
function emitSet(name) {
  const t = vtype(name);
  if (t === 'str') {
    emitLn('set ' + name + '_addr');
    emitLn('set ' + name + '_len');
  } else {
    emitLn('set ' + name);
  }
}

// Drop a value of known type from the stack (one or two slots).
function emitDrop(t) {
  emitLn('drop');
  if (t === 'str') emitLn('drop');
}

// Choose the int/float variant of an op based on a type
function fop(op, t)  { return (t === 'f32') ? 'f' + op : op; }

// Coerce stack-top to target type.
function coerce(target) {
  if (exprType === target) return;
  // Strings don't auto-convert to numbers in v0.2; require user to be explicit.
  if (exprType === 'str' || target === 'str') {
    if (exprType !== target) {
      throw new Error(`js2nb: cannot coerce ${exprType} → ${target} (no String/Number in v0.2)`);
    }
    return;
  }
  if (exprType === 'i32' && target === 'f32') {
    emitLn('i2f');
    setET('f32');
  } else if (exprType === 'f32' && target === 'i32') {
    emitLn('f2i');
    setET('i32');
  }
}

// Promote two operands on stack to a common type (the wider of the two).
// Stack layout: [..., left, right].
function promotePair(leftType, rightType) {
  if (leftType === rightType) return leftType;
  // f32 wins
  // We have: [left, right]. If right is i32 and left is f32 we need to
  // promote right (top of stack). If right is f32 and left is i32 we need
  // a stack-juggle: the cleanest way without dup/swap is to convert left
  // before pushing right. But by this point right is already pushed.
  // Workaround: we only support same-type binops at the AST level by
  // checking before-and-emitting; mixed pairs come through here only when
  // the right operand is the one to convert.
  if (rightType === 'i32' && leftType === 'f32') {
    emitLn('i2f'); // convert top
    return 'f32';
  }
  // Otherwise we have a mixed expression we can't fix post-hoc; warn.
  if (rightType === 'f32' && leftType === 'i32') {
    // The left is buried under right. Caller should have pre-converted.
    // We can't easily fix this without dup/swap; emit a TODO comment.
    emit('  // TODO: promote i32 operand under f32 — caller should pre-coerce\n');
    return 'f32';
  }
  return leftType;
}

// ─── Function table (prescan) ──────────────────────────────────────────────
// Maps function name → { params: [{name, type}], returns: 'i32'|'f32'|'void',
//                        exported: bool, hasFloatBody: bool, body: {start, end} }
// We prescan once so calls can resolve forward references and we know each
// function's declared/inferred return type.

const funcs = {};
const funcOrder = [];

function prescan() {
  let p = 0;
  while (p < len) {
    // skip whitespace + comments
    while (p < len) {
      while (p < len && ' \t\r\n'.includes(src[p])) p++;
      if (src[p] === '/' && src[p+1] === '/') {
        while (p < len && src[p] !== '\n') p++;
        continue;
      }
      if (src[p] === '/' && src[p+1] === '*') {
        p += 2;
        while (p < len - 1 && !(src[p] === '*' && src[p+1] === '/')) p++;
        p += 2;
        continue;
      }
      break;
    }
    if (p >= len) break;
    // match `function NAME(`
    if (src.startsWith('function', p) && /\s/.test(src[p+8] || '')) {
      let q = p + 8;
      while (q < len && /\s/.test(src[q])) q++;
      // read name
      let name = '';
      while (q < len && /[A-Za-z0-9_$]/.test(src[q])) name += src[q++];
      while (q < len && /\s/.test(src[q])) q++;
      if (src[q] !== '(') { p = q; continue; }
      q++;
      // read params
      const params = [];
      while (q < len && src[q] !== ')') {
        while (q < len && /\s/.test(src[q])) q++;
        let pname = '';
        while (q < len && /[A-Za-z0-9_$]/.test(src[q])) pname += src[q++];
        if (pname) params.push({ name: pname, type: 'i32' });
        while (q < len && /\s/.test(src[q])) q++;
        if (src[q] === ',') q++;
      }
      // find body open '{'
      while (q < len && src[q] !== '{') q++;
      const bodyStart = q;
      // find matching '}' (depth-counted, ignoring strings/comments well enough for v0.1)
      let depth = 0, bodyEnd = q;
      while (q < len) {
        const c = src[q];
        if (c === '/' && src[q+1] === '/') {
          while (q < len && src[q] !== '\n') q++;
          continue;
        }
        if (c === '/' && src[q+1] === '*') {
          q += 2;
          while (q < len - 1 && !(src[q] === '*' && src[q+1] === '/')) q++;
          q += 2;
          continue;
        }
        if (c === '"' || c === "'" || c === '`') {
          const quote = c; q++;
          while (q < len && src[q] !== quote) {
            if (src[q] === '\\') q++;
            q++;
          }
          q++;
          continue;
        }
        if (c === '{') depth++;
        else if (c === '}') { depth--; if (depth === 0) { bodyEnd = q; break; } }
        q++;
      }
      // Default return type i32; we'll refine after a body scan.
      funcs[name] = {
        params,
        returns: 'i32', // refined by body scan
        exported: true, // every top-level function is exported in v0.1
        body: { start: bodyStart, end: bodyEnd },
        hasFloatBody: false,
      };
      funcOrder.push(name);
      p = bodyEnd + 1;
    } else {
      p++;
    }
  }
}

// Refine a function's return type by scanning its body for any decimal
// literals or float-typed return expressions. Cheap heuristic; v0.2 will
// do it properly with a typed AST.
function refineReturnType(name) {
  const f = funcs[name];
  const body = src.slice(f.body.start, f.body.end + 1);
  // Float detection (existing v0.1 heuristic)
  if (/\b\d+\.\d|\b\d+\.\B|\.\d+\b/.test(body) || /\b\d+e[+-]?\d/i.test(body)) {
    f.returns = 'f32';
    f.hasFloatBody = true;
    for (const p of f.params) p.type = 'f32';
  }
  // JSDoc-style param hints: parse `/** @param {type} name */` immediately
  // before the function declaration.
  //
  //   /** @param {number[]} arr */
  //   /** @param {string} s */
  //   /** @param {{x:number, y:number}} p */
  //
  // Scan back from the function's body-start through the `function` keyword
  // and any preceding whitespace/comments to find a JSDoc block.
  // f.body.start points at the `{`; we walk back to find any /** ... */
  // attached to this function.
  const beforeFuncEnd = f.body.start;
  let beforeFuncStart = beforeFuncEnd;
  // Find the previous non-comment/non-whitespace stretch — just take a
  // generous window of 2KB before the function's body.
  beforeFuncStart = Math.max(0, beforeFuncEnd - 2048);
  const beforeFunc = src.slice(beforeFuncStart, beforeFuncEnd);
  const jsdocRe = /@param\s*\{([^}]+)\}\s*([A-Za-z_$][A-Za-z0-9_$]*)/g;
  let jm;
  while ((jm = jsdocRe.exec(beforeFunc))) {
    const hintType = jm[1].trim();
    const paramName = jm[2];
    const param = f.params.find(p => p.name === paramName);
    if (!param) continue;
    if (/\[\]$/.test(hintType) || /^Array/.test(hintType)) {
      param.type = 'arr';
    } else if (hintType === 'string') {
      param.type = 'str';
    } else if (hintType === 'number') {
      param.type = 'i32';
    } else if (/^\{.*\}$/.test(hintType)) {
      param.type = 'obj';
      const inner = hintType.slice(1, -1);
      const fieldNames = [];
      for (const part of inner.split(',')) {
        const fm = /\b([A-Za-z_$][A-Za-z0-9_$]*)\s*:/.exec(part);
        if (fm) fieldNames.push(fm[1]);
      }
      if (fieldNames.length > 0) {
        param.shape = internShape(fieldNames.map(n => ({ name: n, type: 'i32' })));
      }
    }
  }

  // Param array-typing FIRST: look for paramName.push, paramName.pop,
  // or paramName[idx]= patterns. These are unambiguous array signals.
  for (const p of f.params) {
    if (p.type !== 'i32') continue; // already typed (jsdoc, prior pass)
    const strongArrayRe = new RegExp(
      `\\b${p.name}\\.push\\s*\\(` +
      `|\\b${p.name}\\.pop\\s*\\(` +
      `|\\b${p.name}\\s*\\[[^\\]]*\\]\\s*=`
    );
    if (strongArrayRe.test(body)) {
      p.type = 'arr';
      continue;
    }
    // Weaker array signal: .length or read-only [i]. Use call sites to
    // disambiguate vs string. Look across the whole source for calls
    // F(arg, ...) and infer from the arg expression's type.
    const weakArrayRe = new RegExp(`\\b${p.name}\\.length\\b|\\b${p.name}\\s*\\[`);
    if (weakArrayRe.test(body)) {
      const stringMixRe = new RegExp(
        `\\b${p.name}\\s*(?:===|!==|==|!=|\\+)\\s*["']` +
        `|["']\\s*\\+\\s*${p.name}\\b`
      );
      const objFieldRe2 = new RegExp(`\\b${p.name}\\.([A-Za-z_$][A-Za-z0-9_$]*)\\b`, 'g');
      let hasOtherField = false, mm;
      while ((mm = objFieldRe2.exec(body))) {
        if (!['length', 'push', 'pop'].includes(mm[1])) { hasOtherField = true; break; }
      }
      if (!stringMixRe.test(body) && !hasOtherField) {
        // Ambiguous in this function's body. Check call sites across the
        // whole module: any call F(arg) where arg is a string literal,
        // a known str-typed local, or a string-returning call → str.
        // If arg is an array literal or arr-typed local → arr.
        // Default to str (v0.2 backward-compat) if no call sites help.
        const paramIdx = f.params.indexOf(p);
        const fullSrc = src;
        const callRe = new RegExp(`\\b${name}\\s*\\(`, 'g');
        let cm;
        let votes = { str: 0, arr: 0 };
        while ((cm = callRe.exec(fullSrc))) {
          // walk to find arg paramIdx
          let i = cm.index + cm[0].length;
          let depth = 0;
          let argStart = i;
          let argIdx = 0;
          while (i < fullSrc.length) {
            const c = fullSrc[i];
            if (c === '"' || c === "'") {
              const q = c; i++;
              while (i < fullSrc.length && fullSrc[i] !== q) { if (fullSrc[i] === '\\') i++; i++; }
              i++;
              continue;
            }
            if (c === '(' || c === '[' || c === '{') depth++;
            else if (c === ')') {
              if (depth === 0) {
                if (argIdx === paramIdx) {
                  const arg = fullSrc.slice(argStart, i).trim();
                  if (/^["']/.test(arg)) votes.str++;
                  else if (/^\[/.test(arg)) votes.arr++;
                  else {
                    // identifier — check known type
                    const id = /^[A-Za-z_$][A-Za-z0-9_$]*$/.exec(arg);
                    if (id) {
                      // Look across funcs for any local of this name with known type
                      // (cheap: scan funcs for params of that name)
                      for (const otherName of funcOrder) {
                        const ofn = funcs[otherName];
                        const op = ofn.params.find(pp => pp.name === arg);
                        if (op && op.type === 'arr') { votes.arr++; break; }
                        if (op && op.type === 'str') { votes.str++; break; }
                      }
                    }
                  }
                }
                break;
              }
              depth--;
            } else if (c === ']' || c === '}') depth--;
            else if (depth === 0 && c === ',') {
              if (argIdx === paramIdx) {
                const arg = fullSrc.slice(argStart, i).trim();
                if (/^["']/.test(arg)) votes.str++;
                else if (/^\[/.test(arg)) votes.arr++;
              }
              argIdx++;
              argStart = i + 1;
            }
            i++;
          }
        }
        if (votes.arr > votes.str) p.type = 'arr';
        else p.type = 'str';   // default: backward-compat with v0.2
      }
    }
  }
  // Param string-typing fallback: catch any param NOT yet typed by the
  // array-disambiguation block above that has strong string evidence.
  for (const p of f.params) {
    if (p.type !== 'i32') continue;
    const stringStrong = new RegExp(
      `\\b${p.name}\\s*(?:===|!==|==|!=|\\+)\\s*["']` +
      `|["']\\s*\\+\\s*${p.name}\\b`
    );
    if (stringStrong.test(body)) p.type = 'str';
  }
  // Param object-typing: look for paramName.field patterns (any field
  // other than .length, which is string-only). Collect all distinct
  // field names accessed on this param and synthesize a shape.
  for (const p of f.params) {
    if (p.type === 'str' || p.type === 'f32' || p.type === 'arr') continue;
    const fieldRe = new RegExp(`\\b${p.name}\\.([A-Za-z_$][A-Za-z0-9_$]*)\\b`, 'g');
    const fieldNames = new Set();
    let m;
    while ((m = fieldRe.exec(body))) {
      if (m[1] === 'length') continue; // string property, not object field
      fieldNames.add(m[1]);
    }
    if (fieldNames.size > 0) {
      p.type = 'obj';
      const fields = [...fieldNames].map(name => ({ name, type: 'i32' }));
      p.shape = internShape(fields);
    }
  }
  // Return-type detection for strings: a function returns a string if any
  // `return EXPR;` has EXPR that is a string literal alone, a string-typed
  // local, or a string concat.
  const returns = [...body.matchAll(/\breturn\b([^;]*);/g)];
  for (const m of returns) {
    const expr = m[1].trim();
    if (!expr) continue;
    if (/===|!==|==|!=|<=|>=|<|>|\?|&&|\|\|/.test(expr)) {
      continue;
    }
    if (/["']/.test(expr)) {
      f.returns = 'str';
      break;
    }
    // Array literal in return: return [ ... ]
    if (/^\s*\[/.test(expr)) {
      f.returns = 'arr';
      break;
    }
    // Object literal in return: return { ... }
    if (/^\s*\{/.test(expr)) {
      f.returns = 'obj';
      const literalMatch = /^\s*\{([^{}]*)\}/.exec(expr);
      if (literalMatch) {
        const inner = literalMatch[1];
        const fieldNames = [];
        for (const part of inner.split(',')) {
          const fm = /^\s*([A-Za-z_$][A-Za-z0-9_$]*)\s*[:,]?/.exec(part);
          if (fm) fieldNames.push(fm[1]);
        }
        if (fieldNames.length > 0) {
          const fields = fieldNames.map(name => ({ name, type: 'i32' }));
          f.returnShape = internShape(fields);
        }
      }
      break;
    }
    const idMatch = /^[A-Za-z_$][A-Za-z0-9_$]*$/.exec(expr);
    if (idMatch) {
      const stringParam = f.params.find(p => p.name === expr && p.type === 'str');
      if (stringParam) {
        f.returns = 'str';
        break;
      }
      const objParam = f.params.find(p => p.name === expr && p.type === 'obj');
      if (objParam) {
        f.returns = 'obj';
        f.returnShape = objParam.shape;
        break;
      }
      const arrParam = f.params.find(p => p.name === expr && p.type === 'arr');
      if (arrParam) {
        f.returns = 'arr';
        break;
      }
      // Also: return a; where `a` is a local initialized from `[...]` or
      // `arr_*`-returning call. Cheap text scan.
      const localArrRe = new RegExp(
        `\\b(?:let|const|var)\\s+${expr}\\s*=\\s*\\[`
      );
      if (localArrRe.test(body)) {
        f.returns = 'arr';
        break;
      }
      // Or local initialized from a known arr-returning call.
      const localCallRe = new RegExp(
        `\\b(?:let|const|var)\\s+${expr}\\s*=\\s*([A-Za-z_$][A-Za-z0-9_$]*)\\s*\\(`
      );
      const lcm = localCallRe.exec(body);
      if (lcm && funcs[lcm[1]] && funcs[lcm[1]].returns === 'arr') {
        f.returns = 'arr';
        break;
      }
    }
  }
}

// ─── Statement / expression emit ───────────────────────────────────────────
// Pratt-style operator precedence climbing for expressions.

const PREC = {
  '||': 3, '??': 3,
  '&&': 4,
  '|':  5,
  '^':  6,
  '&':  7,
  '==': 8, '!=': 8, '===': 8, '!==': 8,
  '<':  9, '<=': 9, '>': 9, '>=': 9,
  '<<': 10, '>>': 10, '>>>': 10,
  '+': 11, '-': 11,
  '*': 12, '/': 12, '%': 12,
};
const RIGHT_ASSOC = new Set([]);

// Local declaration list for the current function. We use this to
// emit `local NAME [TYPE]` decls in order. Params come first.
let curLocals = []; // [{name, type}]
function declareLocal(name, type) {
  if (varType[name]) return;
  varType[name] = type || 'i32';
  curLocals.push({ name, type: type || 'i32' });
}

// Track the loop/block label depth for break/continue.
// Each entry: { kind: 'while'|'for', breakDepth, continueDepth }.
// Depths are NB-stack depths (block/loop pushes), used by `branch N` / `jump N`.
const loopStack = [];
function loopPush(entry) { loopStack.push(entry); }
function loopPop() { loopStack.pop(); }

// Emit a primary expression — literal, ident, parenthesized, prefix unary,
// or function call. Updates exprType to the type of the value left on stack.
function emitPrimary() {
  skipAll();

  // unary +
  if (peekOp() === '+' && !/[+=]/.test(peek(1))) {
    pos++;
    emitPrimary();
    // unary + is identity for numbers
    return;
  }
  // unary -
  if (peekOp() === '-' && !/[-=]/.test(peek(1))) {
    pos++;
    emitPrimary();
    if (getET() === 'f32') {
      emitLn('fneg');
    } else {
      // i32 negate: 0 - x. The cleanest emit is push -1 mul.
      emitLn('push -1');
      emitLn('mul');
    }
    return;
  }
  // logical not
  if (peekOp() === '!' && peek(1) !== '=') {
    pos++;
    emitPrimary();
    if (getET() === 'f32') {
      // !x for float: x == 0.0
      emitLn('pushf 0');
      emitLn('feq');
      setET('i32');
    } else {
      emitLn('eqz');
    }
    return;
  }
  // bitwise not
  if (peekOp() === '~') {
    pos++;
    emitPrimary();
    emitLn('push -1');
    emitLn('xor');
    return;
  }
  // pre-increment / pre-decrement
  if (peekOp() === '++' || peekOp() === '--') {
    const op = peekOp();
    pos += 2;
    skipAll();
    const name = readIdent();
    if (!name) throw new Error(`js2nb: expected identifier after ${op} at line ${lineAt(pos)}`);
    const t = vtype(name);
    emitLn('get ' + name);
    emitLn(t === 'f32' ? 'pushf 1' : 'push 1');
    emitLn(t === 'f32' ? (op === '++' ? 'fadd' : 'fsub') : (op === '++' ? 'add' : 'sub'));
    emitLn('tee ' + name); // leave new value on stack
    setET(t);
    return;
  }

  // parenthesized
  if (peek() === '(') {
    pos++;
    emitExpr(0);
    expect(')');
    return;
  }

  // array literal [e1, e2, e3]   (or empty [])
  if (peek() === '[') {
    const lineStart = lineAt(pos);
    pos++;
    skipAll();
    // Parse elements without emitting (we need to alloc the array first
    // and remember its id, then push each element).
    const elements = []; // [{start, end}]
    if (peek() !== ']') {
      while (true) {
        skipAll();
        if (peek() === ']') break;
        const elStart = pos;
        let depth = 0;
        while (pos < len) {
          const c = peek();
          if (c === '"' || c === "'") {
            const q = c; pos++;
            while (pos < len && peek() !== q) { if (peek() === '\\') pos++; pos++; }
            pos++;
            continue;
          }
          if (c === '(' || c === '[' || c === '{') depth++;
          else if (c === ')' || c === ']' || c === '}') {
            if (depth === 0) break;
            depth--;
          }
          else if (depth === 0 && c === ',') break;
          pos++;
        }
        elements.push({ start: elStart, end: pos });
        if (peek() === ',') { pos++; continue; }
        break;
      }
    }
    expect(']');

    emitFlag('@js-construct', 'array-literal');
    emitFlag('@source-line', String(lineStart));

    // Allocate the array. Capacity = element count, or 16 if empty (so
    // small empty arrays don't grow on first push).
    const cap = Math.max(elements.length, 16);
    emitLn('push ' + cap);
    emitLn('call arr_new');
    usesArray = true;
    // Stack: [arr_id]. Stash in _t so we can use it for each push.
    emitLn('tee _t');
    emitLn('drop');

    // Push each element via arr_push(id, val)
    for (const el of elements) {
      emitLn('get _t');
      const savedPos = pos;
      pos = el.start;
      emitExpr(0);
      coerce('i32');           // v0.4: i32 elements only
      pos = savedPos;
      emitLn('call arr_push');
    }

    emitLn('get _t');
    setET('arr');
    return;
  }

  // object literal { name: expr, name: expr, ... }
  if (peek() === '{') {
    const lineStart = lineAt(pos);
    pos++;
    skipAll();
    // Collect field names + value expressions. We have to emit the
    // alloc first (so we have an addr to store into), but we need to
    // know the size before we can alloc. So we do a two-step:
    //   1. parse the literal into a list of (name, valueStart, valueEnd, type)
    //      by lookahead — we don't emit during parse.
    //   2. intern the shape, allocate, then emit each value's init
    //      followed by `store` at the right offset.
    const literalFields = [];
    if (peek() !== '}') {
      while (true) {
        skipAll();
        if (peek() === '}') break;
        // read field name (identifier or string literal — v0.3 ident only)
        const fname = readIdent();
        if (!fname) {
          throw new Error(`js2nb: expected field name in object literal at line ${lineAt(pos)}`);
        }
        skipAll();
        // shorthand `{ x }` for `{ x: x }` — v0.3 supports it
        let isShorthand = false;
        if (peek() === ',' || peek() === '}') {
          isShorthand = true;
        } else {
          expectOp(':');
        }
        const valueStart = pos;
        // Scan the value expression up to the next , or } at depth 0.
        let depth = 0;
        while (pos < len) {
          const c = peek();
          if (c === '"' || c === "'") {
            const q = c; pos++;
            while (pos < len && peek() !== q) { if (peek() === '\\') pos++; pos++; }
            pos++;
            continue;
          }
          if (c === '(' || c === '[' || c === '{') depth++;
          else if (c === ')' || c === ']' || c === '}') {
            if (depth === 0) break;
            depth--;
          }
          else if (depth === 0 && c === ',') break;
          pos++;
        }
        const valueEnd = pos;
        literalFields.push({
          name: fname,
          valueStart: isShorthand ? -1 : valueStart,
          valueEnd: isShorthand ? -1 : valueEnd,
          shorthandFor: isShorthand ? fname : null,
        });
        if (peek() === ',') { pos++; continue; }
        break;
      }
    }
    expect('}');

    // First pass: infer each field's type from its initializer expression.
    // Uses the same heuristics as inferLocalType.
    const shapeFields = literalFields.map(f => {
      let fieldType = 'i32';
      if (f.shorthandFor) {
        fieldType = vtype(f.shorthandFor) || 'i32';
        if (fieldType === 'obj') fieldType = 'i32'; // obj fields stored as addr only — v0.3.2
      } else {
        const valText = src.slice(f.valueStart, f.valueEnd);
        const inferred = inferLocalType(valText);
        if (inferred === 'str') fieldType = 'str';
        else if (inferred === 'f32') fieldType = 'f32';
        else if (inferred === 'obj') fieldType = 'i32'; // store nested obj as addr
        else fieldType = 'i32';
      }
      return { name: f.name, type: fieldType };
    });
    const shapeId = internShape(shapeFields);
    const sh = shapes[shapeId];

    emitFlag('@js-construct', 'object-literal');
    emitFlag('@js-shape', shapeCas9(shapeId));
    emitFlag('@source-line', String(lineStart));

    // Allocate
    emitLn('push ' + sh.totalSize);
    emitLn('call mem_alloc');
    usesAlloc = true;
    emitLn('tee _t');
    emitLn('drop');

    // Store each field. For string fields we store length at offset+0 and
    // address at offset+4 (length first because that matches the shape
    // layout we computed above).
    for (const f of literalFields) {
      const layout = shapeFieldOffset(shapeId, f.name);
      if (layout.type === 'str') {
        // Push value first; result is [..., len, addr]
        if (f.shorthandFor) {
          emitGet(f.shorthandFor);
        } else {
          const savedPos = pos;
          pos = f.valueStart;
          emitExpr(0);
          if (getET() !== 'str') {
            throw new Error(`js2nb: object field '${f.name}' declared str but got ${getET()}`);
          }
          pos = savedPos;
        }
        // Stack: [len, addr]. Store addr at offset+4, then len at offset+0.
        // store consumes [addr_to_store_at, val]. We have len buried.
        // Easier: stash both into scratches.
        emitLn('set _s_aa');             // pop value-addr → _s_aa
        emitLn('set _s_la');             // pop value-len  → _s_la
        // Store addr at obj+offset+4
        emitLn('get _t');
        emitLn('push ' + (layout.offset + 4));
        emitLn('add');
        emitLn('get _s_aa');
        emitLn('store');
        // Store len at obj+offset+0
        emitLn('get _t');
        if (layout.offset !== 0) {
          emitLn('push ' + layout.offset);
          emitLn('add');
        }
        emitLn('get _s_la');
        emitLn('store');
      } else {
        emitLn('get _t');
        if (layout.offset !== 0) {
          emitLn('push ' + layout.offset);
          emitLn('add');
        }
        if (f.shorthandFor) {
          emitGet(f.shorthandFor);
        } else {
          const savedPos = pos;
          pos = f.valueStart;
          emitExpr(0);
          coerce(layout.type);
          pos = savedPos;
        }
        emitLn(layout.type === 'f32' ? 'fstore' : 'store');
      }
    }

    // Result of expression is the address
    emitLn('get _t');
    setET('obj', shapeId);
    return;
  }

  // number literal
  if (/[0-9]/.test(peek()) || (peek() === '.' && /[0-9]/.test(peek(1)))) {
    const n = readNumber();
    if (n.kind === 'float') {
      emitLn('pushf ' + n.text);
      setET('f32');
    } else {
      emitLn('push ' + n.text);
      setET('i32');
    }
    return;
  }

  // boolean / keyword literals
  if (peekWord('true'))  { pos += 4; emitLn('push 1'); setET('i32'); return; }
  if (peekWord('false')) { pos += 5; emitLn('push 0'); setET('i32'); return; }
  if (peekWord('null'))  { pos += 4; emitLn('push 0'); setET('i32'); return; }
  if (peekWord('undefined')) { pos += 9; emitLn('push 0'); setET('i32'); return; }

  // identifier — variable read, function call, or post-increment
  if (isIdStart(peek())) {
    const lineStart = lineAt(pos);
    const name = readIdent();
    skipAll();
    if (peek() === '(') {
      // function call
      pos++;
      const f = funcs[name];
      const expectedParams = f ? f.params : null;
      const args = [];
      let argIdx = 0;
      while (peek() !== ')') {
        if (argIdx > 0) expectOp(',');
        // emit each arg, coerce to declared param type if known
        emitExpr(0);
        if (expectedParams && expectedParams[argIdx]) {
          coerce(expectedParams[argIdx].type);
        }
        argIdx++;
      }
      expect(')');
      emitFlag('@call', name);
      emitFlag('@js-construct', 'call');
      emitFlag('@source-line', String(lineStart));
      emitLn('call ' + name);
      curHasCalls = true;
      // Propagate the return type AND, for obj returns, the declared
      // return shape. This is what lets `make_pt(a, b).x` or
      // `let p = make_pt(a, b); p.x` resolve cleanly.
      if (f && f.returns === 'obj') {
        setET('obj', f.returnShape);
      } else {
        setET(f ? f.returns : 'i32');
      }
      return;
    }
    // post-increment / post-decrement
    if (peekOp() === '++' || peekOp() === '--') {
      const op = peekOp();
      pos += 2;
      const t = vtype(name);
      if (t === 'str') throw new Error(`js2nb: ++/-- on string '${name}' (line ${lineStart})`);
      // Push old value, then update var, leaving old value on stack.
      emitLn('get ' + name);
      emitLn('dup');
      emitLn(t === 'f32' ? 'pushf 1' : 'push 1');
      emitLn(t === 'f32' ? (op === '++' ? 'fadd' : 'fsub') : (op === '++' ? 'add' : 'sub'));
      emitLn('set ' + name);
      setET(t);
      return;
    }
    // bare variable read; may be followed by .length or [i] postfixes
    emitGet(name);
    setET(vtype(name), vtype(name) === 'obj' ? vshape(name) : undefined);
    // Handle postfix .length, [idx], .field
    while (true) {
      skipAll();
      if (peek() === '.' && peek(1) !== '.') {
        const savePos = pos;
        pos++;
        const prop = readIdent();
        // string .length
        if (prop === 'length' && getET() === 'str') {
          // Stack: [..., len, addr]. Drop addr, keep len.
          emitLn('drop');
          emitFlag('@js-construct', 'string-length');
          setET('i32');
          continue;
        }
        // array .length, .push(x), .pop()
        if (getET() === 'arr') {
          if (prop === 'length') {
            // Stack: [..., id]. Call arr_len(id).
            emitLn('call arr_len');
            usesArray = true;
            emitFlag('@js-construct', 'array-length');
            setET('i32');
            continue;
          }
          if (prop === 'push') {
            // arr.push(x) — must be followed by (...)
            skipAll();
            if (peek() !== '(') {
              throw new Error(`js2nb: arr.push requires call syntax (line ${lineAt(pos)})`);
            }
            pos++;
            // Stack: [..., id]. Push the arg.
            emitExpr(0);
            coerce('i32');
            expect(')');
            emitLn('call arr_push');
            usesArray = true;
            emitFlag('@js-construct', 'array-push');
            // arr.push returns new length per JS spec, but the substrate's
            // arr_push returns void. v0.4 treats arr.push as a statement-
            // shaped void call; if used in expression position, the stack
            // is empty (not what JS expects). Workaround: re-push id so
            // chains like `arr.push(x)` in expression position have
            // *something*, though the value is wrong per spec. v0.5 fixes.
            setET('i32');         // pretend we returned an i32 (length)
            // We don't actually have it on stack, so push 0 as placeholder.
            // This is honest: we documented that arr.push as expression is
            // wrong in v0.4.
            emitLn('push 0');
            continue;
          }
          if (prop === 'pop') {
            skipAll();
            if (peek() !== '(') {
              throw new Error(`js2nb: arr.pop requires call syntax (line ${lineAt(pos)})`);
            }
            pos++;
            expect(')');
            emitLn('call arr_pop');
            usesArray = true;
            emitFlag('@js-construct', 'array-pop');
            setET('i32');
            continue;
          }
          // Unknown array method, restore and bail
          pos = savePos;
          break;
        }
        // object field read
        if (getET() === 'obj') {
          const sid = getES();
          if (sid < 0) {
            throw new Error(`js2nb: field access '.${prop}' on object of unknown shape (line ${lineAt(savePos)})`);
          }
          let layout;
          try {
            layout = shapeFieldOffset(sid, prop);
          } catch (e) {
            throw new Error(`js2nb: shape ${sid} (${shapes[sid].sig}) has no field '${prop}' (line ${lineAt(savePos)})`);
          }
          if (layout.type === 'str') {
            // Stack: [..., addr]. Need [..., len, addr]: load len at offset+0,
            // then load addr at offset+4.
            emitLn('tee _t');         // [..., addr], _t=addr
            emitLn('drop');
            // Push len
            emitLn('get _t');
            if (layout.offset !== 0) {
              emitLn('push ' + layout.offset);
              emitLn('add');
            }
            emitLn('load');
            // Push addr
            emitLn('get _t');
            emitLn('push ' + (layout.offset + 4));
            emitLn('add');
            emitLn('load');
            emitFlag('@js-construct', 'field-read');
            setET('str');
            continue;
          }
          // Stack: [..., addr]. Want load at addr+offset.
          if (layout.offset !== 0) {
            emitLn('push ' + layout.offset);
            emitLn('add');
          }
          emitLn(layout.type === 'f32' ? 'fload' : 'load');
          emitFlag('@js-construct', 'field-read');
          setET(layout.type);
          continue;
        }
        // Unknown property, restore and bail
        pos = savePos;
        break;
      }
      if (peek() === '[') {
        if (getET() === 'arr') {
          // arr[i] — call arr_get(id, idx)
          pos++;
          // Stack: [..., id]. Push idx.
          emitExpr(0);
          coerce('i32');
          expect(']');
          emitLn('call arr_get');
          usesArray = true;
          emitFlag('@js-construct', 'array-index');
          setET('i32');           // v0.4: i32 elements only
          continue;
        }
        if (getET() === 'str') {
          pos++;
          emitLn('set _t');
          emitLn('drop');
          emitLn('get _t');
          emitExpr(0);
          coerce('i32');
          expect(']');
          emitLn('add');
          emitLn('load8');
          emitFlag('@js-construct', 'string-index');
          setET('i32');
          continue;
        }
        throw new Error(`js2nb: indexing on ${getET()} not supported (line ${lineAt(pos)})`);
      }
      break;
    }
    return;
  }

  // string literal — intern into the pool, then emit a host call to look
  // up the address. The length is a constant, so push it directly.
  if (peek() === '"' || peek() === "'" || peek() === '`') {
    const lineStart2 = lineAt(pos);
    const s = readStringLiteral();
    const id = internLiteral(s);
    const byteLen = Buffer.byteLength(s, 'utf8');
    emitFlag('@js-construct', 'string-literal');
    emitFlag('@source-line', String(lineStart2));
    // Stack convention: [..., len, addr]
    emitLn('push ' + byteLen);
    emitLn('push ' + id);
    emitLn('call host_js_str_intern');
    setET('str');
    return;
  }

  throw new Error(`js2nb: unexpected '${peek()}' at line ${lineAt(pos)}`);
}

// Pratt expression emit. After this returns, the value is on the stack and
// exprType reflects its type.
function emitExpr(minPrec) {
  if (minPrec === undefined) minPrec = 0;

  // Special-case: ternary `a ? b : c` is right-associative at low prec.
  // We handle assignment + ternary at the top level before the binop loop,
  // because they can't be confused with primary tokens.
  emitPrimary();
  let leftType = getET();

  while (true) {
    skipAll();
    const op = peekOp();

    // ternary
    if (op === '?' && minPrec <= 1) {
      pos++;
      emitFlag('@branch', 'ternary');
      emitFlag('@js-construct', 'ternary');
      emitLn('if');
      emitExpr(1);
      const thenType = getET();
      expectOp(':');
      emitLn('else');
      emitExpr(1);
      const elseType = getET();
      // Coerce to common type
      let resultType = thenType;
      if (thenType !== elseType) {
        // Convert the else branch's value (top of stack right now)
        if (thenType === 'f32' && elseType === 'i32') {
          emitLn('i2f');
          resultType = 'f32';
        } else if (thenType === 'i32' && elseType === 'f32') {
          // The then branch already executed; its f32 result was lost.
          // We can't retroactively coerce; v0.1 limitation.
          resultType = 'f32';
        }
      }
      emitLn('end');
      setET(resultType);
      leftType = resultType;
      continue;
    }

    if (!(op in PREC)) break;
    const prec = PREC[op];
    if (prec < minPrec) break;
    pos += op.length;

    // Short-circuit logical ops compile to if/else, not stack ops.
    if (op === '&&') {
      emitFlag('@js-construct', 'logical-and');
      // Stack: [left]. If left == 0, leave 0; else evaluate right.
      // Encoding: dup; if (left) drop; eval right; end
      emitLn('dup');
      emitLn('eqz');
      emitLn('if');
      // left was 0 — already on stack, leave it
      emitLn('else');
      emitLn('drop');
      emitExpr(prec + 1);
      coerce('i32');
      emitLn('end');
      setET('i32');
      leftType = 'i32';
      continue;
    }
    if (op === '||') {
      emitFlag('@js-construct', 'logical-or');
      emitLn('dup');
      emitLn('if');
      // left was nonzero — already on stack, leave it
      emitLn('else');
      emitLn('drop');
      emitExpr(prec + 1);
      coerce('i32');
      emitLn('end');
      setET('i32');
      leftType = 'i32';
      continue;
    }

    // Regular binary op: emit right operand, then op.
    // If left is f32 we must promote int rights; if right turns out f32
    // we'd need to promote left, which requires juggle (rare; warn).
    emitExpr(prec + 1);
    let rightType = getET();
    let resultType = leftType;

    // String-string binary ops. Stack at this point: [..., la, aa, lb, ab].
    if (leftType === 'str' && rightType === 'str') {
      if (op === '+') {
        // Concat: needs both length and address of the result. We get
        // them from two host calls with the same arg shape. The second
        // call would need the args again, but they're already consumed
        // by the first call. So we duplicate them upfront, run the addr
        // call, then run the len call. Convention: result on stack as
        // [..., len, addr].
        // Stack: [la, aa, lb, ab]
        // We need to make two copies of the four-arg sequence. The
        // cleanest path: stash all four into scratch locals.
        emitFlag('@js-construct', 'string-concat');
        // Pop into scratch (in reverse): _t holds ab last, but we only
        // have one scratch local. Use four scratches: _s_la _s_aa _s_lb _s_ab.
        // These are declared globally per-function (see emitFunction).
        emitLn('set _s_ab');
        emitLn('set _s_lb');
        emitLn('set _s_aa');
        emitLn('set _s_la');
        // Call _len first, then _addr (order matters because both share
        // the host's last-call cache and either order gives the same
        // result; we leave [len, addr] on stack)
        emitLn('get _s_la');
        emitLn('get _s_aa');
        emitLn('get _s_lb');
        emitLn('get _s_ab');
        emitLn('call host_js_str_concat_len');
        emitLn('get _s_la');
        emitLn('get _s_aa');
        emitLn('get _s_lb');
        emitLn('get _s_ab');
        emitLn('call host_js_str_concat_addr');
        setET('str');
        leftType = 'str';
        continue;
      }
      if (op === '===' || op === '==') {
        emitFlag('@js-construct', 'string-eq');
        emitLn('call host_js_str_eq');
        setET('i32');
        leftType = 'i32';
        continue;
      }
      if (op === '!==' || op === '!=') {
        emitFlag('@js-construct', 'string-ne');
        emitLn('call host_js_str_eq');
        emitLn('eqz');
        setET('i32');
        leftType = 'i32';
        continue;
      }
      throw new Error(`js2nb: unsupported string-string op '${op}' (line ${lineAt(pos)})`);
    }
    // Mixed string + non-string is a JS coercion case (number→string for `+`).
    // v0.2 doesn't handle it; require explicit String() in user code.
    if (leftType === 'str' || rightType === 'str') {
      throw new Error(`js2nb: mixed string/non-string '${op}' not in v0.2 (line ${lineAt(pos)})`);
    }

    if (leftType !== rightType) {
      if (leftType === 'f32' && rightType === 'i32') {
        emitLn('i2f');
        rightType = 'f32';
      } else if (leftType === 'i32' && rightType === 'f32') {
        emit('  // TODO: i32 op f32 needs left-side promotion (precoerce in v0.2)\n');
        resultType = 'f32';
      }
      resultType = 'f32';
    }

    switch (op) {
      case '+': emitLn(fop('add', resultType)); break;
      case '-': emitLn(fop('sub', resultType)); break;
      case '*': emitLn(fop('mul', resultType)); break;
      case '/': emitLn(fop('div', resultType)); break;
      case '%':
        if (resultType === 'f32') throw new Error(`js2nb: f32 % not supported (line ${lineAt(pos)})`);
        emitLn('mod');
        break;
      case '&': emitLn('and'); resultType = 'i32'; break;
      case '|': emitLn('or'); resultType = 'i32'; break;
      case '^': emitLn('xor'); resultType = 'i32'; break;
      case '<<': emitLn('shl'); resultType = 'i32'; break;
      case '>>': emitLn('shr'); resultType = 'i32'; break;
      case '>>>': emitLn('shr'); resultType = 'i32'; break; // approximation
      case '==': case '===': emitLn(fop('eq', resultType)); resultType = 'i32'; break;
      case '!=': case '!==': emitLn(fop('ne', resultType)); resultType = 'i32'; break;
      case '<':  emitLn(fop('lt', resultType)); resultType = 'i32'; break;
      case '<=': emitLn(fop('le', resultType)); resultType = 'i32'; break;
      case '>':  emitLn(fop('gt', resultType)); resultType = 'i32'; break;
      case '>=': emitLn(fop('ge', resultType)); resultType = 'i32'; break;
      default: throw new Error(`js2nb: unhandled op '${op}'`);
    }
    setET(resultType);
    leftType = resultType;
  }
}

// Emit a single statement.
function emitStmt() {
  skipAll();
  if (eof()) return false;

  const lineStart = lineAt(pos);

  // block
  if (peek() === '{') {
    pos++;
    while (true) {
      skipAll();
      if (peek() === '}') { pos++; break; }
      emitStmt();
    }
    return true;
  }

  // empty statement
  if (peek() === ';') { pos++; return true; }

  // return
  if (eatWord('return')) {
    skipAll();
    if (peek() === ';' || peek() === '}') {
      eat(';');
      emitFlag('@return');
      emitLn('return');
      return true;
    }
    emitExpr(0);
    coerce(curReturnType);
    eat(';');
    emitFlag('@return');
    emitFlag('@source-line', String(lineStart));
    emitLn('return');
    return true;
  }

  // if / else
  if (eatWord('if')) {
    expect('(');
    emitExpr(0);
    coerce('i32');
    expect(')');
    emitFlag('@branch', 'if');
    emitFlag('@js-construct', 'if');
    emitFlag('@source-line', String(lineStart));
    emitLn('if');
    emitStmt();
    if (eatWord('else')) {
      emitLn('else');
      emitFlag('@branch', 'else');
      emitStmt();
    }
    emitLn('end');
    return true;
  }

  // while
  if (eatWord('while')) {
    expect('(');
    emitFlag('@loop', 'while');
    emitFlag('@js-construct', 'while');
    emitFlag('@source-line', String(lineStart));
    emitLn('block');
    emitLn('loop');
    loopPush({ kind: 'while', breakDepth: 1, continueDepth: 0 });
    emitExpr(0);
    coerce('i32');
    expect(')');
    emitLn('eqz');
    emitLn('branch 1'); // exit when condition false
    emitStmt();
    emitLn('jump 0'); // continue
    emitLn('end');
    emitLn('end');
    loopPop();
    return true;
  }

  // for (init; cond; step) body
  if (eatWord('for')) {
    expect('(');
    emitFlag('@loop', 'for');
    emitFlag('@js-construct', 'for');
    emitFlag('@source-line', String(lineStart));
    // init: declaration or expression statement or empty
    skipAll();
    if (peek() !== ';') {
      emitStmt(); // consumes its own ';' if it's a let-decl or expr-stmt
    } else {
      pos++;
    }
    // Now we want: block { loop { cond eqz branch 1; body; step; jump 0 } }
    emitLn('block');
    emitLn('loop');
    // capture step source range so we can emit it before each jump
    skipAll();
    let condStart = pos, condEnd, stepStart, stepEnd;
    // scan to ; (cond end)
    let depth = 0;
    while (pos < len && !(depth === 0 && src[pos] === ';')) {
      if (src[pos] === '(') depth++;
      else if (src[pos] === ')') depth--;
      pos++;
    }
    condEnd = pos; // points at ';'
    pos++; // skip ';'
    stepStart = pos;
    depth = 0;
    while (pos < len && !(depth === 0 && src[pos] === ')')) {
      if (src[pos] === '(') depth++;
      else if (src[pos] === ')') depth--;
      pos++;
    }
    stepEnd = pos; // points at ')'
    pos++; // skip ')'
    // body start = pos
    const bodyStart = pos;

    // Emit cond: re-parse from condStart..condEnd
    if (condStart < condEnd) {
      const savedPos = pos;
      pos = condStart;
      emitExpr(0);
      coerce('i32');
      pos = savedPos;
      emitLn('eqz');
      emitLn('branch 1');
    }
    loopPush({ kind: 'for', breakDepth: 1, continueDepth: 0 });
    // Emit body
    emitStmt();
    // Emit step. The step is most commonly `i++`, `i = i+1`, `i += 1`,
    // which is an expression statement (the assignments here are statement-
    // level in our grammar). Re-enter emitStmt with the cursor pointed at
    // the step text and a synthetic ';' terminator so it stops cleanly.
    if (stepStart < stepEnd) {
      const savedPos = pos;
      const savedLen = len;
      const savedSrc = src;
      // Splice: rewrite src so that the step substring is followed by ';'
      // We can't easily do that with const src, so use a sub-parse approach:
      // run emitStmt with pos set into the step range, and rely on its
      // assignment-detection or expr+drop behavior. To make `i = i+1` work,
      // we already handle assignment in emitStmt.
      pos = stepStart;
      // emitStmt expects to terminate on ';' or '}' or end of stmt; we
      // patch by temporarily ensuring there's a ';' at stepEnd.
      // Hack: we know stepEnd points at ')' which is not a stmt terminator.
      // Run emitStmt but cap our cursor advance using a guard.
      const cap = stepEnd;
      // emitStmt consumes optional trailing ';'. If the step is plain `i++`
      // it'll be parsed as expression-statement which calls emitExpr; emitExpr
      // advances to the ')'-bounded text and stops because ')' is not in PREC.
      // Then emitStmt will try `eat(';')` which fails harmlessly.
      try {
        emitStmt();
      } finally {
        if (pos > cap) pos = cap; // shouldn't happen, but guard
      }
      pos = savedPos;
    }
    emitLn('jump 0');
    emitLn('end');
    emitLn('end');
    loopPop();
    return true;
  }

  // break
  if (eatWord('break')) {
    eat(';');
    if (loopStack.length === 0) throw new Error(`js2nb: break outside loop (line ${lineStart})`);
    emitFlag('@break', '1');
    emitLn('branch 1');
    return true;
  }
  // continue
  if (eatWord('continue')) {
    eat(';');
    if (loopStack.length === 0) throw new Error(`js2nb: continue outside loop (line ${lineStart})`);
    emitFlag('@continue', '0');
    emitLn('jump 0');
    return true;
  }

  // let / const / var declaration
  if (peekWord('let') || peekWord('const') || peekWord('var')) {
    const kw = readIdent();
    skipAll();
    const name = readIdent();
    if (!name) throw new Error(`js2nb: expected ident after ${kw} (line ${lineStart})`);
    let initType = 'i32';
    if (eatOp('=')) {
      emitExpr(0);
      initType = getET();
      // If the declaration's prescan got the type wrong, fix it now.
      if (varType[name] !== initType) {
        varType[name] = initType;
        const ent = curLocals.find(l => l.name === name);
        if (ent) ent.type = initType;
      }
      // Record shape for obj-typed locals
      if (initType === 'obj') {
        varShape[name] = getES();
      }
      coerce(vtype(name));
      emitFlag('@declaration', name + ' : ' + vtype(name) +
        (initType === 'obj' ? ' shape ' + getES() : ''));
      emitFlag('@js-construct', 'declaration');
      emitSet(name);
    } else {
      emitFlag('@declaration', name + ' : ' + vtype(name));
    }
    eat(';');
    return true;
  }

  // assignment / expression statement
  // Try to detect assignment: ident (=|+=|-=|...) expr  OR  ident.field = expr
  const save = pos;
  if (isIdStart(peek())) {
    let q = pos;
    let name = '';
    while (q < len && /[A-Za-z0-9_$]/.test(src[q])) name += src[q++];

    // Array index write: ident [ idx ] = expr
    let rb = q;
    while (rb < len && ' \t'.includes(src[rb])) rb++;
    if (src[rb] === '[' && vtype(name) === 'arr') {
      // Walk to matching ] and check what follows is =
      let bdepth = 1;
      let bq = rb + 1;
      while (bq < len && bdepth > 0) {
        const c = src[bq];
        if (c === '[') bdepth++;
        else if (c === ']') bdepth--;
        if (bdepth > 0) bq++;
      }
      let after = bq + 1;
      while (after < len && ' \t'.includes(src[after])) after++;
      // Check for plain `=` (not `==` or `===`)
      if (src[after] === '=' && src[after+1] !== '=') {
        // ident [ idx ] = expr
        pos = rb + 1;
        emitGet(name);                  // [id]
        emitExpr(0);                    // [id, idx]
        coerce('i32');
        expect(']');
        skipAll();
        expectOp('=');
        emitExpr(0);                    // [id, idx, val]
        coerce('i32');
        emitLn('call arr_set');
        usesArray = true;
        emitFlag('@js-construct', 'array-set');
        emitFlag('@assignment', name + '[…]');
        eat(';');
        return true;
      }
    }

    // Field write: ident . field (= | += | ...) expr
    let r0 = q;
    while (r0 < len && ' \t'.includes(src[r0])) r0++;
    if (src[r0] === '.' && /[A-Za-z_$]/.test(src[r0+1] || '')) {
      // We have ident . — try to parse field write.
      let fq = r0 + 1;
      let fname = '';
      while (fq < len && /[A-Za-z0-9_$]/.test(src[fq])) fname += src[fq++];
      let fr = fq;
      while (fr < len && ' \t'.includes(src[fr])) fr++;
      const ftxt = src.slice(fr, fr + 4);
      let fAssign = null, fLen = 0;
      if (ftxt.startsWith('>>>=')) { fAssign = '>>>='; fLen = 4; }
      else if (ftxt.startsWith('<<=') || ftxt.startsWith('>>=')) { fAssign = ftxt.slice(0,3); fLen = 3; }
      else if (ftxt[0] === '=' && ftxt[1] !== '=') { fAssign = '='; fLen = 1; }
      else if ('+-*/%&|^'.includes(ftxt[0]) && ftxt[1] === '=') { fAssign = ftxt.slice(0,2); fLen = 2; }

      if (fAssign && vtype(name) === 'obj') {
        const sid = vshape(name);
        if (sid < 0) {
          throw new Error(`js2nb: field write to '${name}.${fname}' on object of unknown shape (line ${lineStart})`);
        }
        const layout = shapeFieldOffset(sid, fname);
        pos = fr + fLen;
        if (fAssign === '=') {
          // [addr] then [addr, val] then store
          emitGet(name);
          if (layout.offset !== 0) {
            emitLn('push ' + layout.offset);
            emitLn('add');
          }
          emitExpr(0);
          coerce(layout.type);
          emitLn(layout.type === 'f32' ? 'fstore' : 'store');
          emitFlag('@js-construct', 'field-write');
          emitFlag('@assignment', name + '.' + fname);
        } else {
          // compound: read field, op rhs, store back
          // Path: get addr; dup; load (cur); rhs; OP; addr; rhs?; store
          // Simpler: stash addr in _t.
          const baseOp = fAssign.slice(0, fAssign.length - 1);
          emitGet(name);
          if (layout.offset !== 0) {
            emitLn('push ' + layout.offset);
            emitLn('add');
          }
          emitLn('tee _t');                    // [addr], _t=addr
          emitLn(layout.type === 'f32' ? 'fload' : 'load'); // [cur_val]
          emitExpr(0);                          // [cur_val, rhs]
          coerce(layout.type);
          // op
          switch (baseOp) {
            case '+': emitLn(fop('add', layout.type)); break;
            case '-': emitLn(fop('sub', layout.type)); break;
            case '*': emitLn(fop('mul', layout.type)); break;
            case '/': emitLn(fop('div', layout.type)); break;
            case '%': emitLn('mod'); break;
            case '&': emitLn('and'); break;
            case '|': emitLn('or'); break;
            case '^': emitLn('xor'); break;
            case '<<': emitLn('shl'); break;
            case '>>': case '>>>': emitLn('shr'); break;
            default: throw new Error(`js2nb: unhandled compound op ${fAssign}`);
          }
          // [new_val]; we need [addr, new_val]
          emitLn('get _t');
          // Now stack is [new_val, addr] but store wants [addr, val].
          // Need to swap. NB has no swap; we juggle through scratch.
          emitLn('set _s_la');                // pop addr → _s_la (reuse string scratch)
          emitLn('set _s_aa');                // pop val → _s_aa
          emitLn('get _s_la');                // [addr]
          emitLn('get _s_aa');                // [addr, val]
          emitLn(layout.type === 'f32' ? 'fstore' : 'store');
          emitFlag('@js-construct', 'field-write-compound');
          emitFlag('@compound', name + '.' + fname + ' ' + fAssign);
        }
        eat(';');
        return true;
      }
      // Not a field write we handle — fall through to expression statement.
    }

    let r = q;
    while (r < len && ' \t'.includes(src[r])) r++;
    const restOp = src.slice(r, r + 4);
    let assignOp = null;
    let opLen = 0;
    if (restOp.startsWith('>>>=')) { assignOp = '>>>='; opLen = 4; }
    else if (restOp.startsWith('<<=') || restOp.startsWith('>>=')) { assignOp = restOp.slice(0,3); opLen = 3; }
    else if (restOp[0] === '=' && restOp[1] !== '=') { assignOp = '='; opLen = 1; }
    else if ('+-*/%&|^'.includes(restOp[0]) && restOp[1] === '=') { assignOp = restOp.slice(0,2); opLen = 2; }

    if (assignOp && (varType[name] !== undefined || true)) {
      pos = r + opLen;
      if (assignOp === '=') {
        emitExpr(0);
        const rhsType = getET();
        if (rhsType !== vtype(name)) {
          if (rhsType === 'str' || vtype(name) === 'str' || rhsType === 'obj' || vtype(name) === 'obj') {
            // strict — no auto coercion for str/obj
            if (rhsType === vtype(name)) {
              // both same string-like — handled below
            } else {
              throw new Error(`js2nb: type mismatch on '${name}': ${vtype(name)} = ${rhsType} (line ${lineStart})`);
            }
          }
          coerce(vtype(name));
        }
        emitFlag('@assignment', name);
        emitSet(name);
      } else {
        // compound: a OP= expr  →  a = a OP expr
        emitFlag('@compound', name + ' ' + assignOp);
        const lhsT = vtype(name);
        // String concat compound: s += t
        if (lhsT === 'str' && assignOp === '+=') {
          // Push current value
          emitGet(name);
          // Push RHS
          emitExpr(0);
          if (getET() !== 'str') {
            throw new Error(`js2nb: '+=' on string requires string RHS (line ${lineStart})`);
          }
          // Concat sequence (mirrors binary +): stash four args, two host calls
          emitLn('set _s_ab');
          emitLn('set _s_lb');
          emitLn('set _s_aa');
          emitLn('set _s_la');
          emitLn('get _s_la'); emitLn('get _s_aa'); emitLn('get _s_lb'); emitLn('get _s_ab');
          emitLn('call host_js_str_concat_len');
          emitLn('get _s_la'); emitLn('get _s_aa'); emitLn('get _s_lb'); emitLn('get _s_ab');
          emitLn('call host_js_str_concat_addr');
          emitSet(name);
          eat(';');
          return true;
        }
        if (lhsT === 'str') {
          throw new Error(`js2nb: compound op ${assignOp} not supported on string (line ${lineStart})`);
        }
        emitLn('get ' + name);
        emitExpr(0);
        const rhsT = getET();
        if (lhsT !== rhsT) {
          if (lhsT === 'f32' && rhsT === 'i32') { emitLn('i2f'); }
        }
        const baseOp = assignOp.slice(0, assignOp.length - 1);
        switch (baseOp) {
          case '+': emitLn(fop('add', lhsT)); break;
          case '-': emitLn(fop('sub', lhsT)); break;
          case '*': emitLn(fop('mul', lhsT)); break;
          case '/': emitLn(fop('div', lhsT)); break;
          case '%': emitLn('mod'); break;
          case '&': emitLn('and'); break;
          case '|': emitLn('or'); break;
          case '^': emitLn('xor'); break;
          case '<<': emitLn('shl'); break;
          case '>>': case '>>>': emitLn('shr'); break;
          default: throw new Error(`js2nb: unhandled compound op ${assignOp}`);
        }
        emitLn('set ' + name);
      }
      eat(';');
      return true;
    }
    pos = save;
  }

  // expression statement
  emitExpr(0);
  // discard any value left on stack (statement context); strings need 2 drops
  emitDrop(getET());
  eat(';');
  return true;
}

// ─── Function emitter ──────────────────────────────────────────────────────

let curReturnType = 'i32';
let curHasCalls = false;

function emitFunction(name) {
  const f = funcs[name];

  // Reset per-function state
  varType = {};
  varShape = {};
  curLocals = [];
  loopStack.length = 0;
  curReturnType = f.returns;
  curHasCalls = false;
  setET('i32');

  // Register params as variables of declared types
  for (const p of f.params) {
    varType[p.name] = p.type || 'i32';
    if (p.type === 'obj' && p.shape !== undefined) {
      varShape[p.name] = p.shape;
    }
  }

  // Prescan body for local declarations so we can emit `local NAME` lines
  // up front. NB requires all locals declared before any opcodes.
  const body = src.slice(f.body.start + 1, f.body.end);
  prescanLocals(body, f);

  // Emit header
  out += '\n';
  emit(`// @js-func ${name}${f.exported ? ' exported' : ''}\n`);
  if (f.returns === 'void') {
    emit(`export func ${name}\n`);
  } else if (f.returns === 'str') {
    throw new Error(`js2nb: string return values not in v0.3 (${name})`);
  } else if (f.returns === 'obj') {
    // Object returns are a single i32 slot (the heap address). Shape is
    // tracked at compile time via f.returnShape.
    emit(`export func ${name} -> i32\n`);
    if (f.returnShape !== undefined) {
      emitFlag('@js-return-shape', String(f.returnShape));
    }
  } else if (f.returns === 'arr') {
    // Array returns are a single i32 slot (the array id from arr_new).
    emit(`export func ${name} -> i32\n`);
    emitFlag('@js-return-type', 'arr');
  } else {
    emit(`export func ${name} -> ${f.returns}\n`);
  }
  // Params: a 'str' param expands to two NB params; 'obj' and 'arr' are one i32 slot.
  for (const p of f.params) {
    if (p.type === 'str') {
      emit(`  param ${p.name}_len\n`);
      emit(`  param ${p.name}_addr\n`);
    } else if (p.type === 'obj') {
      emit(`  param ${p.name}\n`);
      if (p.shape !== undefined) {
        emit(`  // @js-param-shape ${p.name} = ${p.shape}\n`);
      }
    } else if (p.type === 'arr') {
      emit(`  param ${p.name}\n`);
      emit(`  // @js-param-type ${p.name} = arr\n`);
    } else if (p.type === 'i32') {
      emit(`  param ${p.name}\n`);
    } else {
      emit(`  param ${p.name} ${p.type}\n`);
    }
  }
  // Locals
  for (const l of curLocals) {
    emit(l.type === 'i32' ? `  local ${l.name}\n` : `  local ${l.name} ${l.type}\n`);
  }
  // The c-style scratch locals (matches c2nb / py2nb / java2nb output)
  emit(`  local _t\n`);
  // String-runtime scratch locals: only emitted if the function body
  // contains string ops; cheap to always emit since unused locals are free.
  emit(`  local _s_la\n`);
  emit(`  local _s_aa\n`);
  emit(`  local _s_lb\n`);
  emit(`  local _s_ab\n`);

  emitFlag('@hotpatch', 'start of function body');

  // Now actually emit the body, parsing from after the {
  const savedPos = pos;
  pos = f.body.start + 1;
  while (true) {
    skipAll();
    if (pos >= f.body.end) break;
    if (peek() === '}') break;
    emitStmt();
  }
  pos = savedPos;

  // Implicit `return` for void functions, or in case the user fell
  // through. NB's `nbasm` is fine with a trailing return.
  if (f.returns !== 'void') {
    if (!/return\n\s*\/\/[^\n]*\n?$/.test(out) && !/^\s*return\s*$/m.test(out.split('\n').slice(-3).join('\n'))) {
      emitLn(curReturnType === 'f32' ? 'pushf 0' : 'push 0');
      emitLn('return');
    }
  } else {
    emitLn('return');
  }

  if (!curHasCalls) emitFlag('@leaf', 'no calls, safe to inline');
  emitFlag('@hotpatch', 'end of function body');
  emit('end\n');
}

// Determine the type a local should be declared as, given the text of its
// initializer (the slice between `=` and `;` / `,` / `)`).
// Returns one of 'i32' | 'f32' | 'str' or null if undetermined.
function inferLocalType(initSlice) {
  let i = 0;
  while (i < initSlice.length && /\s/.test(initSlice[i])) i++;
  if (initSlice[i] === '"' || initSlice[i] === "'") return 'str';
  // Object literal init?  let p = { ... }
  if (initSlice[i] === '{') return 'obj';
  // Array literal init? let a = [ ... ]
  if (initSlice[i] === '[') return 'arr';
  // Function call to a known string-/object-/array-returning function?
  const m = /^\s*([A-Za-z_$][A-Za-z0-9_$]*)\s*\(/.exec(initSlice);
  if (m && funcs[m[1]]) {
    if (funcs[m[1]].returns === 'str') return 'str';
    if (funcs[m[1]].returns === 'obj') return 'obj';
    if (funcs[m[1]].returns === 'arr') return 'arr';
  }
  // String concat: any string literal in the slice OR any reference to
  // an already-known string local/param.
  if (/["']/.test(initSlice)) return 'str';
  // Search for identifier references that are already typed as str/obj/arr
  const idRe = /[A-Za-z_$][A-Za-z0-9_$]*/g;
  let mm;
  while ((mm = idRe.exec(initSlice))) {
    if (varType[mm[0]] === 'str') return 'str';
    if (varType[mm[0]] === 'obj') return 'obj';
    if (varType[mm[0]] === 'arr') return 'arr';
  }
  // Decimal literal → f32
  if (/\b\d+\.\d|\b\d+\.\B|\.\d+\b/.test(initSlice) || /\b\d+e[+-]?\d/i.test(initSlice)) return 'f32';
  return 'i32';
}

function declarePrescannedLocal(name, type) {
  varType[name] = type;
  if (type === 'str') {
    curLocals.push({ name: name + '_len', type: 'i32' });
    curLocals.push({ name: name + '_addr', type: 'i32' });
  } else {
    // For 'obj' and 'arr' the slot holds an i32 (heap address or array id).
    curLocals.push({ name, type: (type === 'obj' || type === 'arr') ? 'i32' : type });
  }
}

// Scan a function body string for `let`/`const`/`var` declarations and
// register them as locals up front. We walk the same way emitStmt does
// but only collect name/type pairs.
//
// Iterates to a fixed point so string-typing can propagate. Example:
//   let g = "hi";
//   let c = g + " world";
// First pass detects g as str. Second pass sees `g` referenced in c's
// init and types c as str too.
function prescanLocals(body, fn) {
  // Iterate until varType stops growing. Cheap: bounded by # locals.
  let prevSize = -1, iterations = 0;
  while (iterations < 16) {
    iterations++;
    const before = JSON.stringify(varType);
    // Reset curLocals at the start of each pass — we redo the walk.
    curLocals = [];
    // But preserve param types in varType:
    const paramVars = {};
    for (const p of fn.params) paramVars[p.name] = p.type;
    varType = Object.assign({}, paramVars);

    prescanLocalsOnce(body, fn);
    const after = JSON.stringify(varType);
    if (before === after) break;
  }
}

function prescanLocalsOnce(body, fn) {
  let i = 0;
  const N = body.length;
  function bskip() {
    while (i < N) {
      while (i < N && ' \t\r\n'.includes(body[i])) i++;
      if (body[i] === '/' && body[i+1] === '/') {
        while (i < N && body[i] !== '\n') i++;
        continue;
      }
      if (body[i] === '/' && body[i+1] === '*') {
        i += 2;
        while (i < N - 1 && !(body[i] === '*' && body[i+1] === '/')) i++;
        i += 2;
        continue;
      }
      break;
    }
  }
  function bword(w) {
    bskip();
    if (body.startsWith(w, i) && !/[A-Za-z0-9_$]/.test(body[i + w.length] || '')) {
      i += w.length; return true;
    }
    return false;
  }
  function bident() {
    bskip();
    let s = '';
    while (i < N && /[A-Za-z0-9_$]/.test(body[i])) s += body[i++];
    return s;
  }
  while (i < N) {
    bskip();
    if (i >= N) break;
    if (bword('let') || bword('const') || bword('var')) {
      const name = bident();
      if (!name) continue;
      // Walk the initializer slice up to ; , or ) at depth 0
      let j = i;
      let depth = 0;
      while (j < N) {
        const c = body[j];
        if (c === '"' || c === "'") {
          const q = c; j++;
          while (j < N && body[j] !== q) { if (body[j] === '\\') j++; j++; }
          j++;
          continue;
        }
        if (c === '(' || c === '{' || c === '[') depth++;
        else if (c === ')' || c === '}' || c === ']') {
          if (depth === 0) break;
          depth--;
        }
        else if (depth === 0 && (c === ';' || c === ',')) break;
        j++;
      }
      const initSlice = body.slice(i, j);
      const initText = initSlice.replace(/^\s*=/, '');
      const t = inferLocalType(initText) || 'i32';
      declarePrescannedLocal(name, t);
      // Multi-decl: let a = 1, b = 2;
      while (i < N && body[i] !== ';') {
        if (body[i] === ',') {
          i++;
          const n2 = bident();
          if (n2) {
            let k = i;
            let d2 = 0;
            while (k < N) {
              const c = body[k];
              if (c === '"' || c === "'") {
                const q = c; k++;
                while (k < N && body[k] !== q) { if (body[k] === '\\') k++; k++; }
                k++;
                continue;
              }
              if (c === '(' || c === '{' || c === '[') d2++;
              else if (c === ')' || c === '}' || c === ']') {
                if (d2 === 0) break;
                d2--;
              }
              else if (d2 === 0 && (c === ';' || c === ',')) break;
              k++;
            }
            const sl = body.slice(i, k).replace(/^\s*=/, '');
            declarePrescannedLocal(n2, inferLocalType(sl) || 'i32');
          }
        } else if (body[i] === '(' || body[i] === '{' || body[i] === '[') {
          const open = body[i], close = ({'(': ')', '{': '}', '[': ']'})[open];
          let d = 1; i++;
          while (i < N && d > 0) {
            if (body[i] === open) d++;
            else if (body[i] === close) d--;
            i++;
          }
        } else if (body[i] === '"' || body[i] === "'") {
          const q = body[i]; i++;
          while (i < N && body[i] !== q) { if (body[i] === '\\') i++; i++; }
          i++;
        } else {
          i++;
        }
      }
    } else {
      i++;
    }
  }
}

// ─── Main ──────────────────────────────────────────────────────────────────

prescan();
for (const name of funcOrder) refineReturnType(name);

// First, emit all functions to the buffer. This populates the string pool.
let bodyOut = '';
const realOut = { push: (s) => { bodyOut += s; } };
// Swap `out` accumulator: we want function emission to go into a buffer,
// then we prepend the header (with the pool) on top.
{
  const savedAppend = (s) => { out += s; };
  // We can't actually swap `out` since it's a top-level let; instead,
  // emit everything, then we'll prepend the header at output time.
}
for (const name of funcOrder) {
  emitFunction(name);
}

// Compose the final output: header (including string pool, shape table,
// substrate dependencies) then body.
let header = '';
header += `// @source-lang js\n`;
header += `// @source-file ${path.basename(SRC_PATH)}\n`;
header += `// translated from JavaScript by js2nb v0.3\n`;
// Substrate dependencies — declared in module header so the kernel/loader
// resolves cross-module calls correctly at load time.
const requires = [];
if (usesAlloc) requires.push('alloc');
if (usesArray) requires.push('array');
if (requires.length > 0) {
  header += `// requires: ${requires.join(' ')}\n`;
}
if (stringPool.length > 0) {
  header += `// @js-string-pool-size ${stringPool.length}\n`;
  for (let i = 0; i < stringPool.length; i++) {
    header += `// @js-string-literal ${i} "${stringPool[i].escaped}"\n`;
  }
}
if (shapes.length > 0) {
  header += `// @js-shape-count ${shapes.length}\n`;
  for (const sh of shapes) {
    const inner = sh.fields.map(f => `${f.name}:${f.type}@${f.offset}`).join(', ');
    header += `// @js-shape ${sh.id} { ${inner} } size=${sh.totalSize}\n`;
  }
}
header += '\n';

process.stdout.write(header + out);
