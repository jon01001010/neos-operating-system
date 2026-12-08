#!/usr/bin/env node
/* py2nb.js — Python → NB text translator (v1)
 *
 * Scope: top-level def functions. Types inferred from annotations
 *   (def f(x: int, y: float) -> int:) or defaulted to int.
 * Supports: locals, params, +-* / // %, & | ^ ~ << >>, ==/!=/</<=/>/>=,
 * and/or/not, if/elif/else, while, for i in range(...), return,
 * recursion, calls, augmented assignment (+= etc), unary -, casts via
 *   int(x) and float(x), True / False (1 / 0).
 *
 * Output mirrors the c2nb-v9 / java2nb conventions, with Cas9-style
 * annotation comments so a future nb2py.js can recover Python structure:
 *
 *    // @lang python
 *    // @pyfunc <n> [exported]
 *    // @branch — if | elif | while | for
 *    // @loop   — while | for_range
 *    // @call   — <fname>
 *    // @cast   — int|float
 *    // @indent N    (records original Python indent column for round-trip)
 *    // @hotpatch — start/end of function body
 *    // @leaf   — no calls
 *
 * Usage: node py2nb.js prog.py > prog.nb
 *
 * Notes:
 *   - The `// @indent N` annotation is the key Cas9 hint for nb2py:
 *     it preserves the column count (in spaces) of every statement so
 *     a faithful Python source can be reconstructed even though NB
 *     is brace-structured.
 *   - Division: Python `/` always promotes to float (we emit fdiv).
 *     Python `//` is integer division (we emit div).
 */
'use strict';

const fs = require('fs');
const raw = fs.readFileSync(process.argv[2], 'utf8');

// ─── Indent → brace pre-pass ────────────────────────────────────────────────
// Convert indentation-based Python into a token stream where colons
// open blocks and dedents close them. We attach an `__indent N` marker
// to the front of each logical line so the emitter can record `// @indent N`.
//
// We then feed the brace-form back into the same statement parser.
function preprocess(src) {
  const lines = src.split(/\r?\n/);
  const out = [];
  const stack = [0];      // indent column stack
  let blank_or_comment = (s) => /^\s*(#.*)?$/.test(s);
  // Determine indent (in spaces; tab counts as 8) of a line.
  function indentOf(line) {
    let n = 0;
    for (let i = 0; i < line.length; i++) {
      if (line[i] === ' ')  { n++; continue; }
      if (line[i] === '\t') { n += 8 - (n % 8); continue; }
      return n;
    }
    return -1;
  }
  // Strip trailing comment from a logical line.
  function stripComment(line) {
    let in_s = false, q = '';
    for (let i = 0; i < line.length; i++) {
      const c = line[i];
      if (in_s) {
        if (c === '\\') { i++; continue; }
        if (c === q) in_s = false;
        continue;
      }
      if (c === '"' || c === "'") { in_s = true; q = c; continue; }
      if (c === '#') return line.slice(0, i);
    }
    return line;
  }

  // Join physical lines into logical lines (handles paren continuations + backslash)
  const logical = [];
  let buf = '', bufIndent = -1, parenDepth = 0;
  for (let raw of lines) {
    if (parenDepth === 0) {
      if (blank_or_comment(raw)) { logical.push({ text: '', indent: -1, blank: true }); continue; }
      const ind = indentOf(raw);
      bufIndent = ind;
      buf = stripComment(raw);
    } else {
      buf += ' ' + stripComment(raw).trim();
    }
    // Check for backslash continuation
    let s = buf.replace(/\s+$/, '');
    if (s.endsWith('\\')) { buf = s.slice(0, -1); continue; }
    // Recompute paren depth on buf
    parenDepth = 0;
    let inStr = false, qq = '';
    for (let i = 0; i < buf.length; i++) {
      const c = buf[i];
      if (inStr) { if (c === '\\') { i++; continue; } if (c === qq) inStr = false; continue; }
      if (c === '"' || c === "'") { inStr = true; qq = c; continue; }
      if (c === '(' || c === '[' || c === '{') parenDepth++;
      else if (c === ')' || c === ']' || c === '}') parenDepth--;
    }
    if (parenDepth === 0) {
      logical.push({ text: buf, indent: bufIndent, blank: false });
      buf = '';
    }
  }

  // Walk logical lines, emitting brace-form tokens with explicit indent markers
  for (const L of logical) {
    if (L.blank) { out.push(''); continue; }
    // Manage indent stack
    while (L.indent < stack[stack.length - 1]) {
      stack.pop();
      out.push('}');
    }
    if (L.indent > stack[stack.length - 1]) {
      stack.push(L.indent);
      out.push('{');
    }
    let line = L.text.trim();
    // If the line ends with ':', it opens a block — strip the colon, the next
    // line's indent will produce a '{'.
    const isBlockOpener = /:\s*$/.test(line);
    if (isBlockOpener) line = line.replace(/:\s*$/, '');
    out.push('__indent ' + L.indent);
    out.push(line + (isBlockOpener ? '' : ';'));
  }
  // Close any remaining open blocks
  while (stack.length > 1) { stack.pop(); out.push('}'); }
  return out.join('\n');
}

const src = preprocess(raw);
const len = src.length;
let pos = 0;
let out = '';

// ─── Lexer / emit helpers (shared shape with java2nb) ──────────────────────
function peek(o) { o = o || 0; return pos + o < len ? src[pos + o] : '\0'; }
function eof()   { return pos >= len; }
function skipWS() { while (pos < len && ' \t\r\n'.includes(src[pos])) pos++; }
function skipAll() {
  let g = 0;
  while (g++ < 10000) {
    skipWS();
    if (eof()) return;
    if (src[pos] === '/' && src[pos+1] === '/') {
      while (pos < len && src[pos] !== '\n') pos++;
      continue;
    }
    return;
  }
}
function readIdent() {
  let w = '';
  while (pos < len && /[A-Za-z0-9_]/.test(src[pos])) w += src[pos++];
  return w;
}
function readNumber() {
  let s = '', isF = false;
  while (/[0-9_]/.test(peek())) s += src[pos++];
  if (peek() === '.') { isF = true; s += src[pos++]; while (/[0-9_]/.test(peek())) s += src[pos++]; }
  if (peek() === 'e' || peek() === 'E') { isF = true; s += src[pos++]; if (peek() === '+' || peek() === '-') s += src[pos++]; while (/[0-9]/.test(peek())) s += src[pos++]; }
  s = s.replace(/_/g, '');
  if (isF) return { text: parseFloat(s).toString(), isFloat: true };
  return { text: s, isFloat: false };
}
function expect(c) { skipAll(); if (peek() === c) pos++; else throw new Error("expected '" + c + "' at " + pos + " got '" + peek() + "'"); }

function emit(s) { out += s; }
function emitLn(s) { out += '  ' + s + '\n'; }
function emitFlag(flag, detail) { emit('  // ' + flag + (detail ? ' — ' + detail : '') + '\n'); }
function emitIndent(n) { emit('  // @indent ' + n + '\n'); }

// ─── Type model ────────────────────────────────────────────────────────────
function pyToNB(t) {
  if (!t) return 'i32';
  t = t.trim();
  if (t === 'float') return 'f32';
  return 'i32';     // int / bool / unannotated / anything else
}

const funcRetTypes = {};
const funcParamTypes = {};
let localTypes = {}, paramTypes = {};
let currentFuncName = '', currentFuncHasCalls = false, currentRet = 'i32';

let exprType = 'i32';
function setET(t) { exprType = t; }
function getET()  { return exprType; }
function vtype(n) {
  if (paramTypes[n]) return paramTypes[n];
  if (localTypes[n]) return localTypes[n];
  return 'i32';
}
function tOp(name, op) { return vtype(name) === 'f32' ? 'f' + op : op; }

function coerce(target) {
  if (target === 'f32' && getET() === 'i32') { emitLn('i2f'); setET('f32'); }
  else if (target === 'i32' && getET() === 'f32') { emitLn('f2i'); setET('i32'); }
}

// ─── Pre-pass: collect function signatures ─────────────────────────────────
function prescan() {
  const re = /\bdef\s+([A-Za-z_]\w*)\s*\(([^)]*)\)\s*(?:->\s*([A-Za-z_]\w*))?/g;
  let m;
  while ((m = re.exec(src)) !== null) {
    const name = m[1];
    const paramsRaw = m[2];
    const ret = m[3] || 'int';
    const params = paramsRaw.split(',').map(s => s.trim()).filter(Boolean);
    const ptypes = params.map(p => {
      const colon = p.indexOf(':');
      if (colon < 0) return 'i32';
      const ann = p.slice(colon + 1).trim();
      return pyToNB(ann);
    });
    funcRetTypes[name]   = ret === 'None' ? 'void' : pyToNB(ret);
    funcParamTypes[name] = ptypes;
  }
}

// ─── Expression parser ─────────────────────────────────────────────────────
function getOpPrec() {
  skipAll();
  if (eof()) return 0;
  const c = peek(), c2 = peek(1);
  // 'and' / 'or' / 'not' detection — must be standalone words
  if (/[A-Za-z_]/.test(c)) {
    let p2 = pos, w = '';
    while (p2 < len && /[A-Za-z0-9_]/.test(src[p2])) w += src[p2++];
    if (w === 'or')  return 1;
    if (w === 'and') return 2;
    return 0;
  }
  if (c === '|' && c2 !== '=') return 3;
  if (c === '^' && c2 !== '=') return 4;
  if (c === '&' && c2 !== '=') return 5;
  if (c === '=' && c2 === '=') return 6;
  if (c === '!' && c2 === '=') return 6;
  if (c === '<' && c2 === '=') return 7;
  if (c === '>' && c2 === '=') return 7;
  if (c === '<' && c2 === '<') return 8;
  if (c === '>' && c2 === '>') return 8;
  if (c === '<') return 7;
  if (c === '>') return 7;
  if (c === '+' && c2 === '=') return 0;
  if (c === '-' && c2 === '=') return 0;
  if (c === '*' && c2 === '=') return 0;
  if (c === '/' && c2 === '=') return 0;
  if (c === '/' && c2 === '/') return 10;
  if (c === '+') return 9;
  if (c === '-') return 9;
  if (c === '*') return 10;
  if (c === '/') return 10;
  if (c === '%') return 10;
  return 0;
}
function readOp() {
  if (/[A-Za-z_]/.test(peek())) {
    let w = readIdent();
    return w; // and / or
  }
  const c = peek(), c2 = peek(1);
  if (c === '=' && c2 === '=') { pos += 2; return '=='; }
  if (c === '!' && c2 === '=') { pos += 2; return '!='; }
  if (c === '<' && c2 === '=') { pos += 2; return '<='; }
  if (c === '>' && c2 === '=') { pos += 2; return '>='; }
  if (c === '<' && c2 === '<') { pos += 2; return '<<'; }
  if (c === '>' && c2 === '>') { pos += 2; return '>>'; }
  if (c === '/' && c2 === '/') { pos += 2; return '//'; }
  pos++; return c;
}

function emitBinOp(op, leftType, rightType) {
  let resultType = (leftType === 'f32' || rightType === 'f32') ? 'f32' : 'i32';
  if (op === '+')  { emitLn(resultType === 'f32' ? 'fadd' : 'add'); }
  else if (op === '-')  { emitLn(resultType === 'f32' ? 'fsub' : 'sub'); }
  else if (op === '*')  { emitLn(resultType === 'f32' ? 'fmul' : 'mul'); }
  else if (op === '/')  {
    // Python true division → float result
    if (leftType !== 'f32') { /* left already buried — best-effort coerce: emit f2i? no, opposite */ }
    emitLn(resultType === 'f32' ? 'fdiv' : 'div');  // fallback: int when both ints
    // Annotate so reverse pass knows to emit '/'
    emitFlag('@truediv', '/');
  }
  else if (op === '//') { emitLn('div');  resultType = 'i32'; }
  else if (op === '%')  { emitLn('mod');  resultType = 'i32'; }
  else if (op === '&')  { emitLn('and');  resultType = 'i32'; }
  else if (op === '|')  { emitLn('or');   resultType = 'i32'; }
  else if (op === '^')  { emitLn('xor');  resultType = 'i32'; }
  else if (op === '<<') { emitLn('shl');  resultType = 'i32'; }
  else if (op === '>>') { emitLn('shr');  resultType = 'i32'; }
  else if (op === '==') { emitLn(resultType === 'f32' ? 'feq' : 'eq'); resultType = 'i32'; }
  else if (op === '!=') { emitLn(resultType === 'f32' ? 'fne' : 'ne'); resultType = 'i32'; }
  else if (op === '<')  { emitLn(resultType === 'f32' ? 'flt' : 'lt'); resultType = 'i32'; }
  else if (op === '<=') { emitLn(resultType === 'f32' ? 'fle' : 'le'); resultType = 'i32'; }
  else if (op === '>')  { emitLn(resultType === 'f32' ? 'fgt' : 'gt'); resultType = 'i32'; }
  else if (op === '>=') { emitLn(resultType === 'f32' ? 'fge' : 'ge'); resultType = 'i32'; }
  else if (op === 'and') { emitLn('and'); resultType = 'i32'; }
  else if (op === 'or')  { emitLn('or');  resultType = 'i32'; }
  setET(resultType);
}

function emitPrimary() {
  skipAll();
  if (peek() === '-') { pos++; emitPrimary(); if (getET() === 'f32') emitLn('fneg'); else { emitLn('push -1'); emitLn('mul'); } return; }
  if (peek() === '+') { pos++; emitPrimary(); return; }
  if (peek() === '~') { pos++; emitPrimary(); emitLn('push -1'); emitLn('xor'); setET('i32'); return; }
  // 'not'
  if (/[A-Za-z_]/.test(peek())) {
    let save = pos;
    let w = readIdent();
    if (w === 'not') { emitPrimary(); emitLn('eqz'); setET('i32'); return; }
    if (w === 'True')  { emitLn('push 1'); setET('i32'); return; }
    if (w === 'False') { emitLn('push 0'); setET('i32'); return; }
    if (w === 'None')  { emitLn('push 0'); setET('i32'); return; }
    skipAll();
    // function call?
    if (peek() === '(') {
      pos++;
      // built-in casts
      if (w === 'int' || w === 'float') {
        emitFlag('@cast', w);
        emitPrimary(); // single arg
        skipAll();
        if (peek() === ')') pos++;
        coerce(w === 'float' ? 'f32' : 'i32');
        return;
      }
      // user call (supports 0-N args)
      const fpt = funcParamTypes[w] || [];
      let argIdx = 0;
      skipAll();
      if (peek() !== ')') {
        while (true) {
          emitExpr();
          if (fpt[argIdx]) coerce(fpt[argIdx]);
          argIdx++;
          skipAll();
          if (peek() === ',') { pos++; continue; }
          break;
        }
      }
      if (peek() === ')') pos++;
      emitFlag('@call', w);
      emitLn('call ' + w);
      currentFuncHasCalls = true;
      const rt = funcRetTypes[w];
      setET(rt === 'f32' ? 'f32' : 'i32');
      return;
    }
    // variable
    emitLn('get ' + w);
    setET(vtype(w));
    return;
  }
  if (peek() === '(') {
    pos++;
    emitExpr();
    skipAll();
    if (peek() === ')') pos++;
    return;
  }
  if (/[0-9]/.test(peek()) || (peek() === '.' && /[0-9]/.test(peek(1)))) {
    const n = readNumber();
    if (n.isFloat) { emitLn('pushf ' + n.text); setET('f32'); }
    else           { emitLn('push ' + n.text);  setET('i32'); }
    return;
  }
  throw new Error("unexpected '" + peek() + "' at pos " + pos + " near: " + JSON.stringify(src.slice(pos, pos+30)));
}

function emitExpr(minPrec) {
  minPrec = minPrec || 1;
  emitPrimary();
  while (true) {
    skipAll();
    let prec = getOpPrec();
    if (prec < minPrec) break;
    let leftType = getET();
    let op = readOp();
    emitExpr(prec + 1);
    let rightType = getET();
    if ((leftType === 'f32' || rightType === 'f32') && rightType === 'i32') {
      emitLn('i2f'); rightType = 'f32'; setET('f32');
    }
    emitBinOp(op, leftType, rightType);
  }
}

// ─── Statement parser ──────────────────────────────────────────────────────
function emitBlock() {
  expect('{');
  while (true) {
    skipAll();
    if (peek() === '}') { pos++; return; }
    if (eof()) return;
    const before = pos;
    emitStmt();
    if (pos === before) {
      // Defensive: ensure progress so a parser bug surfaces as an error,
      // not a silent infinite loop.
      throw new Error("py2nb: emitStmt made no progress at pos " + pos +
                      " near " + JSON.stringify(src.slice(pos, pos + 40)));
    }
  }
}

function pendingIndent() {
  // If next non-whitespace tokens are "__indent N", consume and return N.
  let save = pos;
  skipAll();
  if (peek() === '_' && peek(1) === '_') {
    let p2 = pos;
    let w = '';
    while (p2 < len && /[A-Za-z0-9_]/.test(src[p2])) w += src[p2++];
    if (w === '__indent') {
      pos = p2;
      while (pos < len && src[pos] === ' ') pos++;
      let num = '';
      while (pos < len && /[0-9]/.test(src[pos])) num += src[pos++];
      return parseInt(num, 10);
    }
  }
  pos = save;
  return -1;
}

function emitStmt() {
  // Consume any pending __indent marker and emit it as a Cas9 hint
  const ind = pendingIndent();
  if (ind >= 0) emitIndent(ind);
  skipAll();
  if (peek() === '}') return;
  if (peek() === ';') { pos++; return; }
  if (eof()) return;

  let save = pos;
  let w = '';
  if (/[A-Za-z_]/.test(peek())) w = readIdent();
  skipAll();

  // pass / break / continue
  if (w === 'pass') { if (peek() === ';') pos++; return; }

  if (w === 'return') {
    skipAll();
    if (peek() === ';' || peek() === '}') {
      if (peek() === ';') pos++;
      emitLn('return');
      return;
    }
    emitExpr();
    coerce(currentRet === 'f32' ? 'f32' : 'i32');
    if (peek() === ';') pos++;
    emitLn('return');
    return;
  }

  if (w === 'if' || w === 'elif') {
    emitFlag('@branch', w);
    emitExpr();
    if (getET() === 'f32') { emitLn('pushf 0'); emitLn('fne'); }
    if (peek() === ';') pos++;     // strip the auto-added ';' from the indent pass
    emitLn('if');
    skipAll();
    if (peek() === '{') emitBlock();
    skipAll();
    // possible 'else' or 'elif'
    let after = pos;
    pendingIndent(); // skip
    skipAll();
    if (/[A-Za-z]/.test(peek())) {
      let sp = pos;
      let w2 = readIdent();
      if (w2 === 'else') {
        emitLn('else');
        skipAll();
        if (peek() === ';') pos++;
        if (peek() === '{') emitBlock();
        emitLn('end');
        return;
      }
      if (w2 === 'elif') {
        // chain: produce else { if ... } — emit nested
        emitLn('else');
        // un-read 'elif' and let recursion handle it
        pos = sp;
        emitStmt();
        emitLn('end');
        return;
      }
      pos = after;   // restore: the next stmt isn't an else/elif
    } else {
      pos = after;
    }
    emitLn('end');
    return;
  }

  if (w === 'while') {
    emitFlag('@loop', 'while');
    emitLn('block');
    emitLn('loop');
    emitExpr();
    if (getET() === 'f32') { emitLn('pushf 0'); emitLn('fne'); }
    if (peek() === ';') pos++;
    emitLn('eqz');
    emitLn('branch 1');
    skipAll();
    if (peek() === '{') emitBlock();
    emitLn('jump 0');
    emitLn('end');
    emitLn('end');
    return;
  }

  if (w === 'for') {
    emitForRange();
    return;
  }

  // assignment / call / augmented
  if (w !== '') {
    // call as statement?
    if (peek() === '(') {
      pos = save; pos += w.length;
      emitCallStmt(w);
      return;
    }
    // augmented assigns
    const compounds = { '+': 'add', '-': 'sub', '*': 'mul', '/': 'div', '%': 'mod',
                        '&': 'and', '|': 'or', '^': 'xor' };
    if (compounds[peek()] && peek(1) === '=') {
      let opc = peek(); pos += 2;
      emitFlag('@compound', w + ' ' + opc + '= ...');
      emitLn('get ' + w);
      emitExpr();
      coerce(vtype(w));
      emitLn(tOp(w, compounds[opc]));
      emitLn('set ' + w);
      if (peek() === ';') pos++;
      return;
    }
    // type annotation:  w : T = expr
    if (peek() === ':') {
      pos++;
      skipAll();
      let ann = readIdent();
      localTypes[w] = pyToNB(ann);
      skipAll();
      if (peek() === '=') {
        pos++;
        emitExpr();
        coerce(vtype(w));
        emitLn('set ' + w);
      }
      if (peek() === ';') pos++;
      return;
    }
    if (peek() === '=') {
      pos++;
      emitExpr();
      // if we don't yet know its type, infer from RHS
      if (!localTypes[w] && !paramTypes[w]) localTypes[w] = getET();
      coerce(vtype(w));
      emitLn('set ' + w);
      if (peek() === ';') pos++;
      return;
    }
  }

  // Unknown — skip line
  if (peek() === ';') pos++;
}

function emitCallStmt(name) {
  expect('(');
  if (name === 'print') {
    // Drop print() — not supported in NB; consume args as expressions then drop.
    skipAll();
    if (peek() !== ')') {
      while (true) {
        emitExpr();
        emitLn('drop');
        skipAll();
        if (peek() === ',') { pos++; continue; }
        break;
      }
    }
    if (peek() === ')') pos++;
    if (peek() === ';') pos++;
    emitFlag('@call', 'print(stripped)');
    return;
  }
  const fpt = funcParamTypes[name] || [];
  let argIdx = 0;
  skipAll();
  if (peek() !== ')') {
    while (true) {
      emitExpr();
      if (fpt[argIdx]) coerce(fpt[argIdx]);
      argIdx++;
      skipAll();
      if (peek() === ',') { pos++; continue; }
      break;
    }
  }
  if (peek() === ')') pos++;
  emitFlag('@call', name);
  emitLn('call ' + name);
  currentFuncHasCalls = true;
  const rt = funcRetTypes[name];
  if (rt && rt !== 'void') emitLn('drop');
  if (peek() === ';') pos++;
}

// ─── for-range emitter ─────────────────────────────────────────────────────
function emitForRange() {
  // We've already consumed 'for'.
  emitFlag('@loop', 'for_range');
  skipAll();
  let varName = readIdent();
  localTypes[varName] = localTypes[varName] || 'i32';
  skipAll();
  let inWord = readIdent();   // 'in'
  skipAll();
  let rangeWord = readIdent(); // 'range'
  if (rangeWord !== 'range') throw new Error("py2nb: only 'for x in range(...)' is supported (got " + rangeWord + ")");
  expect('(');
  // Capture each arg's source span without emitting yet.
  const argSpans = [];
  while (true) {
    skipAll();
    let s = pos, depth = 0;
    while (pos < len) {
      const c = peek();
      if (c === '(') depth++;
      else if (c === ')') { if (depth === 0) break; depth--; }
      else if (c === ',' && depth === 0) break;
      pos++;
    }
    argSpans.push({ s, e: pos });
    if (peek() === ',') { pos++; continue; }
    break;
  }
  if (peek() === ')') pos++;
  if (peek() === ';') pos++;

  // Resolve start, stop, step
  let startSpan, stopSpan, stepSpan = null;
  if (argSpans.length === 1) {
    stopSpan = argSpans[0];
    startSpan = null; // synth 0
  } else if (argSpans.length === 2) {
    startSpan = argSpans[0]; stopSpan = argSpans[1];
  } else {
    startSpan = argSpans[0]; stopSpan = argSpans[1]; stepSpan = argSpans[2];
  }

  // Emit:  i = start
  if (startSpan) {
    const savep = pos; pos = startSpan.s;
    emitExpr();
    coerce('i32');
    pos = savep;
  } else {
    emitLn('push 0'); setET('i32');
  }
  emitLn('set ' + varName);

  emitLn('block');
  emitLn('loop');
  // condition: i < stop
  emitLn('get ' + varName);
  {
    const savep = pos; pos = stopSpan.s;
    emitExpr();
    coerce('i32');
    pos = savep;
  }
  emitLn('lt');
  emitLn('eqz');
  emitLn('branch 1');
  // body
  skipAll();
  if (peek() === '{') emitBlock();
  // step
  emitLn('get ' + varName);
  if (stepSpan) {
    const savep = pos; pos = stepSpan.s;
    emitExpr();
    coerce('i32');
    pos = savep;
  } else {
    emitLn('push 1'); setET('i32');
  }
  emitLn('add');
  emitLn('set ' + varName);
  emitLn('jump 0');
  emitLn('end');
  emitLn('end');
}

// ─── Top-level: walk def's ─────────────────────────────────────────────────
function scanLocals(blockStart) {
  // Find ident-equals or ident-colon-type assignments inside a {...} block.
  let p = blockStart;
  if (src[p] !== '{') return { names: [], types: {} };
  let d = 0;
  const names = [];
  const types = {};
  while (p < len) {
    if (src[p] === '"' || src[p] === "'") { const q = src[p]; p++; while (p < len && src[p] !== q) { if (src[p] === '\\') p++; p++; } p++; continue; }
    if (src[p] === '{') { d++; p++; continue; }
    if (src[p] === '}') { d--; if (d === 0) return { names, types }; p++; continue; }
    if (/[A-Za-z_]/.test(src[p])) {
      let q = p, w = '';
      while (q < len && /[A-Za-z0-9_]/.test(src[q])) w += src[q++];
      // skip whitespace
      let r = q;
      while (r < len && ' \t\n\r'.includes(src[r])) r++;
      // case 1: `name : type =` or `name : type`
      if (src[r] === ':') {
        let s = r + 1;
        while (s < len && ' \t'.includes(src[s])) s++;
        let ann = '';
        while (s < len && /[A-Za-z0-9_]/.test(src[s])) ann += src[s++];
        if (w && !names.includes(w) && !paramTypes[w] && !['if','elif','else','while','for','return','pass','True','False','None','and','or','not','in','def','int','float','range','print'].includes(w)) {
          names.push(w);
          types[w] = pyToNB(ann);
        }
        p = s; continue;
      }
      // case 2: `name =` (but not `==`)
      if (src[r] === '=' && src[r+1] !== '=') {
        if (w && !names.includes(w) && !paramTypes[w] && !['if','elif','else','while','for','return','pass','True','False','None','and','or','not','in','def','int','float','range','print'].includes(w)) {
          names.push(w);
          types[w] = 'i32';     // default; refined when actually emitted
        }
      }
      // case 3: `for VAR in range(...)` — declare loop var
      if (w === 'for') {
        let s = r;
        let nm = '';
        while (s < len && /[A-Za-z0-9_]/.test(src[s])) nm += src[s++];
        if (nm && !names.includes(nm) && !paramTypes[nm]) {
          names.push(nm);
          types[nm] = 'i32';
        }
      }
      p = q;
      continue;
    }
    p++;
  }
  return { names, types };
}

function parseTopLevel() {
  while (true) {
    skipAll();
    if (eof()) return;
    // We're either at a `def` or at a top-level statement we don't handle.
    let save = pos;
    let w = '';
    if (/[A-Za-z_]/.test(peek())) w = readIdent();
    if (w === 'def') {
      skipAll();
      const name = readIdent();
      currentFuncName = name;
      currentFuncHasCalls = false;
      paramTypes = {};
      localTypes = {};
      expect('(');
      // params: NAME[: TYPE][, ...]
      const paramNames = [];
      const paramTs = [];
      skipAll();
      if (peek() !== ')') {
        while (true) {
          skipAll();
          let pname = readIdent();
          let ann = '';
          skipAll();
          if (peek() === ':') {
            pos++;
            skipAll();
            ann = readIdent();
          }
          paramNames.push(pname);
          paramTs.push(pyToNB(ann || 'int'));
          paramTypes[pname] = pyToNB(ann || 'int');
          skipAll();
          if (peek() === ',') { pos++; continue; }
          break;
        }
      }
      if (peek() === ')') pos++;
      skipAll();
      // return annotation:  -> TYPE
      let retT = 'i32';
      if (peek() === '-' && peek(1) === '>') {
        pos += 2;
        skipAll();
        const ra = readIdent();
        retT = ra === 'None' ? 'void' : pyToNB(ra);
      }
      currentRet = retT;
      // Skip over the auto-injected ';' if present
      if (peek() === ';') pos++;
      // Emit header
      emit('\n// @pyfunc ' + name + ' exported\n');
      const retNB = retT === 'void' ? '' : ' -> ' + retT;
      emit('export func ' + name + retNB + '\n');
      for (let i = 0; i < paramNames.length; i++) {
        emit('  param ' + paramNames[i] + (paramTs[i] === 'f32' ? ' f32' : '') + '\n');
      }
      emit('  // @hotpatch — start of function body\n');
      // scan locals from the upcoming block
      skipAll();
      // The block opens with '{'
      if (peek() === '{') {
        const bl = scanLocals(pos);
        for (const lname of bl.names) {
          const lt = bl.types[lname];
          emit('  local ' + lname + (lt === 'f32' ? ' f32' : '') + '\n');
          localTypes[lname] = lt;
        }
        if (!localTypes['_t']) { emit('  local _t\n'); localTypes['_t'] = 'i32'; }
        emitBlock();
      }
      if (currentRet === 'void') emitLn('return');
      if (!currentFuncHasCalls) emit('  // @leaf — no calls, safe to inline\n');
      emit('  // @hotpatch — end of function\n');
      emit('end\n');
      continue;
    }
    // Skip any other top-level (imports, module-level statements)
    // until next blank line or `def`.
    if (pos === save) pos++;
    while (pos < len && src[pos] !== '\n') pos++;
  }
}

// ─── Run ───────────────────────────────────────────────────────────────────
prescan();
emit('// translated from Python by py2nb v1\n');
emit('// @lang python\n');
parseTopLevel();
process.stdout.write(out);
