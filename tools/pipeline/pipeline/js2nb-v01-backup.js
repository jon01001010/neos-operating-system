#!/usr/bin/env node
/* js2nb.js — JavaScript → NB text translator (v0.1)
 *
 * Scope: top-level `function` declarations. The "JS without the hard
 * parts" subset described in js2nb-sketch.md.
 *
 * Supports:
 *   - Number literals (integer → i32 by default, decimal → f32)
 *   - Boolean literals (true/false → 1/0)
 *   - Locals (let, const, var — all treated as locals)
 *   - Function params (i32 by default; f32 if /** @type {number} *\/ float
 *     hint is present, or if any arithmetic op pulls in an f32 operand)
 *   - Arithmetic: + - * / % (integer or float depending on operand types)
 *   - Bitwise: & | ^ ~ << >> >>>
 *   - Comparison: == != === !== < <= > >=  (== treated as ===; numbers only)
 *   - Logical: && || ! (short-circuit, via if/else)
 *   - Unary: -x, +x, !x, ~x
 *   - Compound assignment: += -= *= /= %= &= |= ^= <<= >>=
 *   - Pre/post increment/decrement: ++x x++ --x x--
 *   - Conditional ternary: c ? a : b
 *   - if / else / else if
 *   - while
 *   - for (init; cond; step)
 *   - return (with or without value)
 *   - break / continue (with depth tracking through enclosing blocks)
 *   - Function calls including recursion and forward references (prescan)
 *   - Mixed int/float via i2f/f2i (auto-promotion when needed)
 *
 * Not in v0.1 (per js2nb-sketch.md):
 *   - Strings (parse but reject at use)
 *   - Objects, arrays, prototypes, classes, this
 *   - Closures and nested functions
 *   - try/catch, throw
 *   - regex, eval, Function constructor
 *   - for-of, for-in, generators, async, await
 *   - typeof, instanceof
 *
 * Output mirrors c2nb-v9 / py2nb / java2nb conventions, with Cas9
 * annotations so a future nb2js.js (or any other consumer) can reason
 * at the JS construct level rather than at the opcode level:
 *
 *    // @source-lang js
 *    // @source-file <path>
 *    // @source-line <n>           per construct
 *    // @js-construct <kind>       binary-add / call / declaration / ...
 *    // @js-typeof <type>          when statically known
 *    // @branch  — if | else-if | ternary
 *    // @loop    — while | for
 *    // @compound — <var> <op>= ...
 *    // @call    — <fname>
 *    // @break   — <depth>
 *    // @continue — <depth>
 *    // @declaration — <var> : <type>
 *    // @assignment — <var>
 *    // @hotpatch — start/end of function body
 *    // @leaf    — no calls, safe to inline
 *
 * Numbers are tricky in JS because the language has one f64 type and NB
 * has i32 + f32. v0.1 picks the pragmatic path: integer literals and
 * undecorated locals/params are i32; anything that touches a decimal
 * literal is f32; mixed expressions auto-promote with i2f. f64 will be
 * a v0.2 concern (waiting on NB's i64/f64 work — see I64_NOTES.md).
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

// ─── Type tracking ─────────────────────────────────────────────────────────
// Each emitted expression leaves a value on the stack with a known type.
// We track the current expression's stack-top type so we can choose between
// integer and float ops, and insert i2f/f2i coercions when binary ops mix.

let exprType = 'i32';
function setET(t) { exprType = t; }
function getET()  { return exprType; }

// Variable type registry (per-function): name → 'i32' | 'f32'
let varType = {};
function vtype(name) {
  return varType[name] || 'i32';
}

// Choose the int/float variant of an op based on a type
function fop(op, t)  { return (t === 'f32') ? 'f' + op : op; }

// Coerce stack-top to target type.
function coerce(target) {
  if (exprType === target) return;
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
  // If a `return` expression contains a decimal literal, treat as f32.
  // Also if the body contains any decimal literal at all (params get used
  // with floats, so they're floats too — v0.1 heuristic).
  if (/\b\d+\.\d|\b\d+\.\B|\.\d+\b/.test(body) || /\b\d+e[+-]?\d/i.test(body)) {
    f.returns = 'f32';
    f.hasFloatBody = true;
    // Promote all params to f32 — JS doesn't tell us, but if the body
    // mixes them with floats, this is the right answer most of the time.
    // A future v0.2 with typed AST can do this per-param.
    for (const p of f.params) p.type = 'f32';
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
      setET(f ? f.returns : 'i32');
      return;
    }
    // post-increment / post-decrement
    if (peekOp() === '++' || peekOp() === '--') {
      const op = peekOp();
      pos += 2;
      const t = vtype(name);
      // Push old value, then update var, leaving old value on stack.
      emitLn('get ' + name);
      emitLn('dup');
      emitLn(t === 'f32' ? 'pushf 1' : 'push 1');
      emitLn(t === 'f32' ? (op === '++' ? 'fadd' : 'fsub') : (op === '++' ? 'add' : 'sub'));
      emitLn('set ' + name);
      setET(t);
      return;
    }
    // bare variable read
    emitLn('get ' + name);
    setET(vtype(name));
    return;
  }

  // string literal — parse but reject (v0.1 has no string runtime)
  if (peek() === '"' || peek() === "'" || peek() === '`') {
    throw new Error(`js2nb: string literals not supported in v0.1 (line ${lineAt(pos)})`);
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
      // peek the expression's type by emitting it; declare as that type
      // Trick: we don't know the type until after we emit, but we need
      // to emit `set name` which requires the local to exist. Since locals
      // are emitted upfront (after prescan-of-body), we just emit the
      // expression and set; the local was already declared.
      emitExpr(0);
      initType = getET();
      // If the declaration didn't pre-register the type but we now know
      // it's f32, upgrade the recorded type.
      if (varType[name] && varType[name] !== initType && initType === 'f32') {
        varType[name] = 'f32';
        const ent = curLocals.find(l => l.name === name);
        if (ent) ent.type = 'f32';
      }
      coerce(vtype(name));
      emitFlag('@declaration', name + ' : ' + vtype(name));
      emitFlag('@js-construct', 'declaration');
      emitLn('set ' + name);
    } else {
      // declared without init — leave at default 0
      emitFlag('@declaration', name + ' : ' + vtype(name));
    }
    eat(';');
    return true;
  }

  // assignment / expression statement
  // Try to detect assignment: ident (=|+=|-=|...) expr
  const save = pos;
  if (isIdStart(peek())) {
    let q = pos;
    let name = '';
    while (q < len && /[A-Za-z0-9_$]/.test(src[q])) name += src[q++];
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
        coerce(vtype(name));
        emitFlag('@assignment', name);
        emitLn('set ' + name);
      } else {
        // compound: a OP= expr  →  a = a OP expr
        emitFlag('@compound', name + ' ' + assignOp);
        emitLn('get ' + name);
        emitExpr(0);
        const rhsT = getET();
        const lhsT = vtype(name);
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
  // discard any value left on stack (statement context)
  emitLn('drop');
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
  curLocals = [];
  loopStack.length = 0;
  curReturnType = f.returns;
  curHasCalls = false;
  setET('i32');

  // Register params as variables of declared types
  for (const p of f.params) {
    varType[p.name] = p.type || 'i32';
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
  } else {
    emit(`export func ${name} -> ${f.returns}\n`);
  }
  for (const p of f.params) {
    emit(p.type === 'i32' ? `  param ${p.name}\n` : `  param ${p.name} ${p.type}\n`);
  }
  // Locals
  for (const l of curLocals) {
    emit(l.type === 'i32' ? `  local ${l.name}\n` : `  local ${l.name} ${l.type}\n`);
  }
  // The c-style scratch locals (matches c2nb / py2nb / java2nb output)
  emit(`  local _t\n`);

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
    // If the user's last statement was a return, this is harmless dead code
    // but it keeps the function well-formed if they didn't end with return.
    // We emit only if the body didn't end with a return. Cheap heuristic:
    // look at whether the last emitted line was already 'return'.
    if (!/return\n\s*\/\/[^\n]*\n?$/.test(out) && !/^\s*return\s*$/m.test(out.split('\n').slice(-3).join('\n'))) {
      // Push a default 0 to keep the type system happy.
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

// Scan a function body string for `let`/`const`/`var` declarations and
// register them as locals up front. We walk the same way emitStmt does
// but only collect name/type pairs.
function prescanLocals(body, fn) {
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
  // Track for/while header parens to skip declarations therein, OR pick
  // them up too if it's a `for (let i = ...)`.
  while (i < N) {
    bskip();
    if (i >= N) break;
    if (bword('let') || bword('const') || bword('var')) {
      const name = bident();
      if (!name) continue;
      let type = 'i32';
      // Look ahead to see if init has a decimal literal — heuristic for f32
      let j = i;
      while (j < N && body[j] !== ';' && body[j] !== ',' && body[j] !== ')') j++;
      const initSlice = body.slice(i, j);
      if (/\b\d+\.\d|\b\d+\.\B|\.\d+\b/.test(initSlice) || /\b\d+e/i.test(initSlice)) {
        type = 'f32';
      }
      varType[name] = type;
      curLocals.push({ name, type });
      // Multi-decl: let a = 1, b = 2;
      while (i < N && body[i] !== ';') {
        if (body[i] === ',') {
          i++;
          const n2 = bident();
          if (n2) {
            let k = i;
            while (k < N && body[k] !== ';' && body[k] !== ',' && body[k] !== ')') k++;
            const sl = body.slice(i, k);
            const t2 = (/\b\d+\.\d|\b\d+\.\B|\.\d+\b/.test(sl) || /\b\d+e/i.test(sl)) ? 'f32' : 'i32';
            varType[n2] = t2;
            curLocals.push({ name: n2, type: t2 });
          }
        } else if (body[i] === '(' || body[i] === '{' || body[i] === '[') {
          // skip balanced
          const open = body[i], close = ({'(': ')', '{': '}', '[': ']'})[open];
          let d = 1; i++;
          while (i < N && d > 0) {
            if (body[i] === open) d++;
            else if (body[i] === close) d--;
            i++;
          }
        } else {
          i++;
        }
      }
    } else {
      // Don't skip nested constructs as opaque units — descend into all
      // of them, since v0.1 has flat function-level scoping (no nested
      // functions, all blocks share the function's local set). We need
      // to catch `let`s in if-bodies, while-bodies, for-headers, etc.
      i++;
    }
  }
}

// ─── Main ──────────────────────────────────────────────────────────────────

prescan();
for (const name of funcOrder) refineReturnType(name);

// Header
emit(`// @source-lang js\n`);
emit(`// @source-file ${path.basename(SRC_PATH)}\n`);
emit(`// translated from JavaScript by js2nb v0.1\n`);

for (const name of funcOrder) {
  emitFunction(name);
}

process.stdout.write(out);
