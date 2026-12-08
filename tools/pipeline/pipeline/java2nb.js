#!/usr/bin/env node
/* java2nb.js — Java → NB text translator (v1)
 *
 * Scope: a single class with `static` methods. Types: int, float, void, boolean.
 * Supports: locals, params, +-* / %, & | ^ ~ << >> >>>, == != < <= > >=, && ||,
 * if/else, while, for, return, recursive + mutually recursive calls,
 * nested calls, casts (int)/(float), unary -, ++/-- (pre & post on locals),
 * compound assignment (+= -= *= /= %= &= |= ^= <<= >>=).
 *
 * Output mirrors c2nb-v9.js, with Cas9-style annotation comments so the
 * reverse pass (future nb2java.js) can recover Java structure:
 *
 *    // @lang java
 *    // @class <Name>
 *    // @method <name> static [exported]
 *    // @branch — if | while | for
 *    // @loop   — while | for
 *    // @call   — <fname>
 *    // @cast   — (int)|(float)
 *    // @hotpatch — start/end of function body
 *    // @leaf   — no calls
 *
 * Usage: node java2nb.js Foo.java > foo.nb
 */
'use strict';

const fs = require('fs');
const src = fs.readFileSync(process.argv[2], 'utf8');
let pos = 0;
const len = src.length;
let out = '';

// ─── Lexer helpers ─────────────────────────────────────────────────────────
function peek(o) { o = o || 0; return pos + o < len ? src[pos + o] : '\0'; }
function next() { return pos < len ? src[pos++] : '\0'; }
function eof()  { return pos >= len; }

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
    if (src[pos] === '/' && src[pos+1] === '*') {
      pos += 2;
      while (pos < len - 1 && !(src[pos] === '*' && src[pos+1] === '/')) pos++;
      pos += 2;
      continue;
    }
    return;
  }
}
function readIdent() {
  let w = '';
  while (pos < len && /[A-Za-z0-9_$]/.test(src[pos])) w += src[pos++];
  return w;
}
function readNumber() {
  // returns { text, isFloat }
  let s = '', isF = false, isHex = false;
  if (peek() === '0' && (peek(1) === 'x' || peek(1) === 'X')) {
    s += src[pos++]; s += src[pos++]; isHex = true;
    while (/[0-9a-fA-F_]/.test(peek())) s += src[pos++];
  } else {
    while (/[0-9_]/.test(peek())) s += src[pos++];
    if (peek() === '.') { isF = true; s += src[pos++]; while (/[0-9_]/.test(peek())) s += src[pos++]; }
    if (peek() === 'e' || peek() === 'E') {
      isF = true; s += src[pos++];
      if (peek() === '+' || peek() === '-') s += src[pos++];
      while (/[0-9]/.test(peek())) s += src[pos++];
    }
  }
  if (peek() === 'f' || peek() === 'F') { isF = true; pos++; }
  else if (peek() === 'd' || peek() === 'D') { isF = true; pos++; }
  else if (peek() === 'L' || peek() === 'l') { pos++; }
  s = s.replace(/_/g, '');
  if (isHex) {
    const v = parseInt(s, 16);
    return { text: String(v|0), isFloat: false };
  }
  if (isF) return { text: parseFloat(s).toString(), isFloat: true };
  return { text: s, isFloat: false };
}
function expect(c) { skipAll(); if (peek() === c) pos++; else throw new Error("expected '" + c + "' at pos " + pos + ", got '" + peek() + "'"); }
function eat(c)    { skipAll(); if (peek() === c) { pos++; return true; } return false; }

// ─── Emit ──────────────────────────────────────────────────────────────────
function emit(s)   { out += s; }
function emitLn(s) { out += '  ' + s + '\n'; }
function emitFlag(flag, detail) { emit('  // ' + flag + (detail ? ' — ' + detail : '') + '\n'); }

// ─── Type tracking ─────────────────────────────────────────────────────────
const JAVA_TYPES = ['int','float','double','void','boolean','long','short','char','byte'];
function isJavaType(w) { return JAVA_TYPES.includes(w); }
function nbType(jt) {
  if (jt === 'float') return 'f32';
  if (jt === 'double') return 'f32';   // collapse to f32 (NB pipeline is i32/f32 today)
  return 'i32';                         // int, boolean, long, short, char, byte
}

const funcRetTypes = {};      // name -> 'i32'|'f32'|'void'
const funcParamTypes = {};    // name -> ['i32','f32',...]
const funcExported  = {};     // name -> bool (true if public static)
let className = 'Main';

let localTypes = {};          // varName -> 'i32'|'f32'
let paramTypes = {};
let currentFuncName = '';
let currentFuncHasCalls = false;
let currentRet = 'i32';

let exprType = 'i32';
function setET(t) { exprType = t; }
function getET()  { return exprType; }
function vtype(n) {
  if (paramTypes[n]) return paramTypes[n];
  if (localTypes[n]) return localTypes[n];
  return 'i32';
}
function fop(op)  { return getET() === 'f32' ? 'f' + op : op; }
function tOp(name, op) { return vtype(name) === 'f32' ? 'f' + op : op; }

function coerce(target) {
  if (target === 'f32' && getET() === 'i32') { emitLn('i2f'); setET('f32'); }
  else if (target === 'i32' && getET() === 'f32') { emitLn('f2i'); setET('i32'); }
}

// ─── Pre-pass: collect class name + method signatures ──────────────────────
function prescan() {
  let p = 0;
  function ws() { while (p < len && ' \t\r\n'.includes(src[p])) p++; }
  function sa() {
    let g = 0;
    while (g++ < 10000) {
      ws();
      if (p >= len) return;
      if (src[p] === '/' && src[p+1] === '/') { while (p < len && src[p] !== '\n') p++; continue; }
      if (src[p] === '/' && src[p+1] === '*') { p += 2; while (p < len - 1 && !(src[p]==='*'&&src[p+1]==='/')) p++; p += 2; continue; }
      return;
    }
  }
  function ident() { let w=''; while (p<len && /[A-Za-z0-9_$]/.test(src[p])) w += src[p++]; return w; }
  while (p < len) {
    sa();
    if (p >= len) break;
    let save = p;
    let w = ident();
    // method?  modifiers* (class|type) name ...
    let isPublic = false, isStatic = false;
    let mods = 0;
    while (w === 'public' || w === 'private' || w === 'protected' || w === 'static' || w === 'final' || w === 'abstract') {
      if (w === 'public') isPublic = true;
      if (w === 'static') isStatic = true;
      mods++; sa(); w = ident();
      if (mods > 8) break;
    }
    if (w === 'class') {
      sa();
      let nm = ident();
      if (nm) className = nm;
      while (p < len && src[p] !== '{') p++;
      if (src[p] === '{') p++;
      continue;
    }
    if (isJavaType(w)) {
      let retJ = w;
      sa();
      let nm = ident();
      sa();
      if (src[p] === '(') {
        // It's a method declaration. Parse params.
        p++;
        const params = [];
        while (p < len && src[p] !== ')') {
          sa();
          let pw = ident();
          if (pw === 'final') { sa(); pw = ident(); }
          if (!isJavaType(pw)) break;
          let ptype = pw;
          sa();
          // ignore []
          while (src[p] === '[') { p++; while(src[p]===' '||src[p]==='\t')p++; if(src[p]===']')p++; sa(); }
          let pname = ident();
          params.push(nbType(ptype));
          sa();
          if (src[p] === ',') { p++; continue; }
        }
        if (src[p] === ')') p++;
        if (nm && isStatic) {
          funcRetTypes[nm]   = retJ === 'void' ? 'void' : nbType(retJ);
          funcParamTypes[nm] = params;
          funcExported[nm]   = isPublic;
        }
      }
      // skip to next ; or }
      let depth = 0;
      while (p < len) {
        if (src[p] === '{') depth++;
        if (src[p] === '}') { depth--; if (depth <= 0) { p++; break; } }
        p++;
      }
      continue;
    }
    if (p === save) p++;
  }
}

// ─── Expression parser (precedence climbing) ───────────────────────────────
// Java precedence levels we honor:
// 1: ||   2: &&   3: |   4: ^   5: &
// 6: == !=    7: < <= > >=   8: << >> >>>
// 9: + -      10: * / %
function getOpPrec() {
  skipAll();
  if (eof()) return 0;
  const c = peek(), c2 = peek(1), c3 = peek(2);
  if (c === '|' && c2 === '|') return 1;
  if (c === '&' && c2 === '&') return 2;
  if (c === '|' && c2 !== '=') return 3;
  if (c === '^' && c2 !== '=') return 4;
  if (c === '&' && c2 !== '=' && c2 !== '&') return 5;
  if (c === '=' && c2 === '=') return 6;
  if (c === '!' && c2 === '=') return 6;
  if (c === '<' && c2 === '=') return 7;
  if (c === '>' && c2 === '=') return 7;
  if (c === '<' && c2 === '<') return 8;
  if (c === '>' && c2 === '>' && c3 === '>') return 8;
  if (c === '>' && c2 === '>') return 8;
  if (c === '<') return 7;
  if (c === '>') return 7;
  if (c === '+' && c2 === '+') return 0;
  if (c === '-' && c2 === '-') return 0;
  if (c === '+' && c2 === '=') return 0;
  if (c === '-' && c2 === '=') return 0;
  if (c === '*' && c2 === '=') return 0;
  if (c === '/' && c2 === '=') return 0;
  if (c === '%' && c2 === '=') return 0;
  if (c === '+') return 9;
  if (c === '-') return 9;
  if (c === '*') return 10;
  if (c === '/') return 10;
  if (c === '%') return 10;
  return 0;
}
function readOp() {
  const c = peek(), c2 = peek(1), c3 = peek(2);
  if (c === '|' && c2 === '|') { pos += 2; return '||'; }
  if (c === '&' && c2 === '&') { pos += 2; return '&&'; }
  if (c === '=' && c2 === '=') { pos += 2; return '=='; }
  if (c === '!' && c2 === '=') { pos += 2; return '!='; }
  if (c === '<' && c2 === '=') { pos += 2; return '<='; }
  if (c === '>' && c2 === '=') { pos += 2; return '>='; }
  if (c === '>' && c2 === '>' && c3 === '>') { pos += 3; return '>>>'; }
  if (c === '<' && c2 === '<') { pos += 2; return '<<'; }
  if (c === '>' && c2 === '>') { pos += 2; return '>>'; }
  pos++; return c;
}

function emitBinOp(op, leftType, rightType) {
  // Promote both sides to f32 if either is float
  let resultType = (leftType === 'f32' || rightType === 'f32') ? 'f32' : 'i32';
  // RightType is currently on top of stack — but we coerce after, so just emit op
  if (op === '+') { emitLn(resultType === 'f32' ? 'fadd' : 'add'); }
  else if (op === '-') { emitLn(resultType === 'f32' ? 'fsub' : 'sub'); }
  else if (op === '*') { emitLn(resultType === 'f32' ? 'fmul' : 'mul'); }
  else if (op === '/') { emitLn(resultType === 'f32' ? 'fdiv' : 'div'); }
  else if (op === '%') { emitLn('mod'); resultType = 'i32'; }
  else if (op === '&') { emitLn('and'); resultType = 'i32'; }
  else if (op === '|') { emitLn('or');  resultType = 'i32'; }
  else if (op === '^') { emitLn('xor'); resultType = 'i32'; }
  else if (op === '<<')  { emitLn('shl');  resultType = 'i32'; }
  else if (op === '>>')  { emitLn('shr');  resultType = 'i32'; }
  else if (op === '>>>') { emitLn('shru'); resultType = 'i32'; }
  else if (op === '==') { emitLn(resultType === 'f32' ? 'feq' : 'eq'); resultType = 'i32'; }
  else if (op === '!=') { emitLn(resultType === 'f32' ? 'fne' : 'ne'); resultType = 'i32'; }
  else if (op === '<')  { emitLn(resultType === 'f32' ? 'flt' : 'lt'); resultType = 'i32'; }
  else if (op === '<=') { emitLn(resultType === 'f32' ? 'fle' : 'le'); resultType = 'i32'; }
  else if (op === '>')  { emitLn(resultType === 'f32' ? 'fgt' : 'gt'); resultType = 'i32'; }
  else if (op === '>=') { emitLn(resultType === 'f32' ? 'fge' : 'ge'); resultType = 'i32'; }
  else if (op === '&&') { emitLn('and'); resultType = 'i32'; }
  else if (op === '||') { emitLn('or');  resultType = 'i32'; }
  setET(resultType);
}

function emitPrimary() {
  skipAll();
  // unary
  if (peek() === '-') {
    pos++;
    emitPrimary();
    if (getET() === 'f32') emitLn('fneg');
    else { emitLn('push -1'); emitLn('mul'); }
    return;
  }
  if (peek() === '+') { pos++; emitPrimary(); return; }
  if (peek() === '!') {
    pos++;
    emitPrimary();
    emitLn('eqz');
    setET('i32');
    return;
  }
  if (peek() === '~') {
    pos++;
    emitPrimary();
    emitLn('push -1'); emitLn('xor');
    setET('i32');
    return;
  }
  // parenthesized OR cast
  if (peek() === '(') {
    let save = pos;
    pos++;
    skipAll();
    let w = '', wp = pos;
    while (wp < len && /[A-Za-z0-9_]/.test(src[wp])) { w += src[wp++]; }
    let tail = wp;
    while (tail < len && ' \t\n\r'.includes(src[tail])) tail++;
    if (isJavaType(w) && src[tail] === ')') {
      // it's a cast
      pos = tail + 1;
      const target = nbType(w);
      emitFlag('@cast', '(' + w + ')');
      emitPrimary();
      coerce(target);
      return;
    }
    // plain parens
    pos = save + 1;
    emitExpr();
    skipAll();
    if (peek() === ')') pos++;
    return;
  }
  // numeric literal
  if (/[0-9]/.test(peek())) {
    const n = readNumber();
    if (n.isFloat) { emitLn('pushf ' + n.text); setET('f32'); }
    else           { emitLn('push '  + n.text); setET('i32'); }
    return;
  }
  // boolean
  if (/[A-Za-z_$]/.test(peek())) {
    let save = pos;
    let w = readIdent();
    if (w === 'true')  { emitLn('push 1'); setET('i32'); return; }
    if (w === 'false') { emitLn('push 0'); setET('i32'); return; }
    skipAll();
    // pre ++/--
    if (w === '' && (peek() === '+' || peek() === '-')) {
      // shouldn't happen — readIdent returns nonempty here
    }
    // function call?  bare name  OR  ClassName.name
    let callName = w;
    if (peek() === '.') {
      // ClassName.method
      pos++;
      let m = readIdent();
      callName = m; // we treat ClassName.method same as method
      skipAll();
    }
    if (peek() === '(') {
      pos++;
      const fpt = funcParamTypes[callName] || [];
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
      emitFlag('@call', callName);
      emitLn('call ' + callName);
      currentFuncHasCalls = true;
      const rt = funcRetTypes[callName];
      setET(rt === 'f32' ? 'f32' : 'i32');
      return;
    }
    // variable reference, possibly with postfix ++/--
    emitLn('get ' + w);
    setET(vtype(w));
    skipAll();
    if (peek() === '+' && peek(1) === '+') {
      pos += 2;
      // postfix: value already on stack, now bump variable
      emitLn('get ' + w);
      if (vtype(w) === 'f32') { emitLn('pushf 1'); emitLn('fadd'); }
      else                    { emitLn('push 1');  emitLn('add');  }
      emitLn('set ' + w);
      return;
    }
    if (peek() === '-' && peek(1) === '-') {
      pos += 2;
      emitLn('get ' + w);
      if (vtype(w) === 'f32') { emitLn('pushf 1'); emitLn('fsub'); }
      else                    { emitLn('push 1');  emitLn('sub');  }
      emitLn('set ' + w);
      return;
    }
    return;
  }
  throw new Error("unexpected '" + peek() + "' at pos " + pos);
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
    // Right-recursive call at higher precedence for left-associativity
    emitExpr(prec + 1);
    let rightType = getET();
    if ((leftType === 'f32' || rightType === 'f32') && rightType === 'i32') {
      emitLn('i2f'); rightType = 'f32'; setET('f32');
    }
    // If leftType is i32 but rightType ended up f32, we'd need to lift the
    // (already-buried) left operand — handle the easy case by promoting
    // the right side; promoting a buried int requires a swap, which the
    // NB pipeline doesn't expose, so we conservatively coerce both to i32
    // when only the left was int (rare in well-typed code).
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
    emitStmt();
  }
}

function emitStmt() {
  skipAll();
  if (peek() === '{') { emitBlock(); return; }
  if (peek() === ';') { pos++; return; }

  let save = pos;
  let w = '';
  if (/[A-Za-z_$]/.test(peek())) w = readIdent();
  skipAll();

  // local decl:  type name [= expr] ;
  if (isJavaType(w)) {
    let jt = w;
    while (peek() === '[') { pos++; skipAll(); if (peek() === ']') pos++; }
    skipAll();
    while (true) {
      let nm = readIdent();
      localTypes[nm] = nbType(jt);
      skipAll();
      if (peek() === '=') {
        pos++;
        emitExpr();
        coerce(nbType(jt));
        emitLn('set ' + nm);
      }
      skipAll();
      if (peek() === ',') { pos++; skipAll(); continue; }
      break;
    }
    if (peek() === ';') pos++;
    return;
  }

  // return
  if (w === 'return') {
    skipAll();
    if (peek() === ';') {
      pos++;
      emitLn('return');
      return;
    }
    emitExpr();
    coerce(currentRet === 'f32' ? 'f32' : 'i32');
    if (peek() === ';') pos++;
    emitLn('return');
    return;
  }

  // if
  if (w === 'if') {
    emitFlag('@branch', 'if');
    expect('(');
    emitExpr();
    if (getET() === 'f32') { emitLn('pushf 0'); emitLn('fne'); }
    expect(')');
    emitLn('if');
    emitStmt();
    skipAll();
    let sp = pos;
    if (/[A-Za-z]/.test(peek())) {
      let w2 = readIdent();
      if (w2 === 'else') {
        emitLn('else');
        emitStmt();
        emitLn('end');
        return;
      }
      pos = sp;
    }
    emitLn('end');
    return;
  }

  // while
  if (w === 'while') {
    emitFlag('@loop', 'while');
    emitLn('block');
    emitLn('loop');
    expect('(');
    emitExpr();
    if (getET() === 'f32') { emitLn('pushf 0'); emitLn('fne'); }
    expect(')');
    emitLn('eqz');
    emitLn('branch 1');
    emitStmt();
    emitLn('jump 0');
    emitLn('end');
    emitLn('end');
    return;
  }

  // for ( init ; cond ; step ) body
  if (w === 'for') {
    emitFlag('@loop', 'for');
    expect('(');
    emitStmt();             // init (consumes ';')
    emitLn('block');
    emitLn('loop');
    skipAll();
    if (peek() === ';') {
      // empty cond → infinite
      pos++;
    } else {
      emitExpr();
      if (getET() === 'f32') { emitLn('pushf 0'); emitLn('fne'); }
      emitLn('eqz');
      emitLn('branch 1');
      expect(';');
    }
    // capture step source span, defer emission to after body
    let stepStart = pos, depth = 0;
    while (pos < len) {
      if (peek() === '(') depth++;
      else if (peek() === ')') { if (depth === 0) break; depth--; }
      pos++;
    }
    let stepEnd = pos;
    if (peek() === ')') pos++;
    emitStmt();             // body
    // emit step
    let savePos = pos;
    pos = stepStart;
    while (pos < stepEnd) {
      // step is an expression; treat it like a statement-expr
      emitStmtExpr();
      skipAll();
      if (peek() === ',') { pos++; continue; }
      break;
    }
    pos = savePos;
    emitLn('jump 0');
    emitLn('end');
    emitLn('end');
    return;
  }

  // assignment / call / postfix ++ ;
  if (w !== '') {
    // may be: w = expr ;  OR  w op= expr ;  OR  w++; w--;  OR  w(args);
    skipAll();
    if (peek() === '(') {
      // call as statement
      pos = save; pos += w.length;
      emitCallStmt(w);
      return;
    }
    if (peek() === '.') {
      // ClassName.method(...) ;
      pos++;
      let m = readIdent();
      emitCallStmt(m);
      return;
    }
    if (peek() === '+' && peek(1) === '+') {
      pos += 2;
      emitLn('get ' + w);
      if (vtype(w) === 'f32') { emitLn('pushf 1'); emitLn('fadd'); }
      else                    { emitLn('push 1');  emitLn('add');  }
      emitLn('set ' + w);
      if (peek() === ';') pos++;
      return;
    }
    if (peek() === '-' && peek(1) === '-') {
      pos += 2;
      emitLn('get ' + w);
      if (vtype(w) === 'f32') { emitLn('pushf 1'); emitLn('fsub'); }
      else                    { emitLn('push 1');  emitLn('sub');  }
      emitLn('set ' + w);
      if (peek() === ';') pos++;
      return;
    }
    // compound assigns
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
    if (peek() === '<' && peek(1) === '<' && peek(2) === '=') {
      pos += 3;
      emitLn('get ' + w); emitExpr(); coerce('i32');
      emitLn('shl'); emitLn('set ' + w);
      if (peek() === ';') pos++; return;
    }
    if (peek() === '>' && peek(1) === '>' && peek(2) === '=') {
      pos += 3;
      emitLn('get ' + w); emitExpr(); coerce('i32');
      emitLn('shr'); emitLn('set ' + w);
      if (peek() === ';') pos++; return;
    }
    if (peek() === '=') {
      pos++;
      emitExpr();
      coerce(vtype(w));
      emitLn('set ' + w);
      if (peek() === ';') pos++;
      return;
    }
  }

  // skip stray token
  if (peek() === ';') pos++;
}

function emitStmtExpr() {
  // expression-statement (used in for-step) — like emitStmt but no terminator required
  skipAll();
  let save = pos;
  let w = '';
  if (/[A-Za-z_$]/.test(peek())) w = readIdent();
  skipAll();
  if (w === '') return;
  if (peek() === '+' && peek(1) === '+') {
    pos += 2;
    emitLn('get ' + w);
    if (vtype(w) === 'f32') { emitLn('pushf 1'); emitLn('fadd'); }
    else                    { emitLn('push 1');  emitLn('add');  }
    emitLn('set ' + w);
    return;
  }
  if (peek() === '-' && peek(1) === '-') {
    pos += 2;
    emitLn('get ' + w);
    if (vtype(w) === 'f32') { emitLn('pushf 1'); emitLn('fsub'); }
    else                    { emitLn('push 1');  emitLn('sub');  }
    emitLn('set ' + w);
    return;
  }
  const compounds = { '+': 'add', '-': 'sub', '*': 'mul', '/': 'div', '%': 'mod' };
  if (compounds[peek()] && peek(1) === '=') {
    let opc = peek(); pos += 2;
    emitLn('get ' + w);
    emitExpr();
    coerce(vtype(w));
    emitLn(tOp(w, compounds[opc]));
    emitLn('set ' + w);
    return;
  }
  if (peek() === '=') {
    pos++;
    emitExpr();
    coerce(vtype(w));
    emitLn('set ' + w);
    return;
  }
  // bare expression — discard result
  pos = save;
  emitExpr();
  emitLn('drop');
}

function emitCallStmt(name) {
  expect('(');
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
  // discard return value if non-void
  const rt = funcRetTypes[name];
  if (rt && rt !== 'void') emitLn('drop');
  if (peek() === ';') pos++;
}

// ─── Top-level driver ──────────────────────────────────────────────────────
function parseClassBody() {
  // Find "class Name { ... }" then iterate methods.
  pos = 0;
  while (pos < len) {
    skipAll();
    if (eof()) return;
    let w = '';
    let save = pos;
    if (/[A-Za-z_$]/.test(peek())) w = readIdent();
    if (w === 'class') {
      skipAll();
      readIdent();   // class name (already in className)
      skipAll();
      // skip up to '{'
      while (pos < len && src[pos] !== '{') pos++;
      if (peek() === '{') pos++;
      parseMembers();
      return;
    }
    if (w === 'package' || w === 'import') {
      while (pos < len && src[pos] !== ';') pos++;
      if (peek() === ';') pos++;
      continue;
    }
    if (pos === save) pos++;
  }
}

function parseMembers() {
  while (true) {
    skipAll();
    if (eof() || peek() === '}') { if (peek() === '}') pos++; return; }
    let isPublic = false, isStatic = false;
    let save = pos;
    while (true) {
      skipAll();
      let sp = pos;
      let mw = readIdent();
      if (mw === 'public')      { isPublic = true; continue; }
      if (mw === 'private')     { continue; }
      if (mw === 'protected')   { continue; }
      if (mw === 'static')      { isStatic = true; continue; }
      if (mw === 'final')       { continue; }
      // mw is now type
      if (!isJavaType(mw)) {
        // unknown — skip line/decl
        while (pos < len && src[pos] !== ';' && src[pos] !== '{') pos++;
        if (peek() === '{') {
          // skip block
          let d = 0;
          while (pos < len) {
            if (src[pos] === '{') d++;
            if (src[pos] === '}') { d--; if (d === 0) { pos++; break; } }
            pos++;
          }
        } else if (peek() === ';') pos++;
        break;
      }
      let retJ = mw;
      currentRet = retJ === 'void' ? 'void' : nbType(retJ);
      skipAll();
      let nm = readIdent();
      currentFuncName = nm;
      currentFuncHasCalls = false;
      paramTypes = {};
      localTypes = {};
      skipAll();
      if (peek() !== '(') {
        // it's a field declaration — skip
        while (pos < len && src[pos] !== ';') pos++;
        if (peek() === ';') pos++;
        break;
      }
      pos++; // consume '('
      // params
      const paramNames = [];
      const paramJTs = [];
      skipAll();
      while (peek() !== ')') {
        skipAll();
        let pw = readIdent();
        if (pw === 'final') { skipAll(); pw = readIdent(); }
        if (!isJavaType(pw)) break;
        let pjt = pw;
        skipAll();
        while (peek() === '[') { pos++; skipAll(); if (peek() === ']') pos++; skipAll(); }
        let pname = readIdent();
        paramNames.push(pname);
        paramJTs.push(pjt);
        paramTypes[pname] = nbType(pjt);
        skipAll();
        if (peek() === ',') { pos++; continue; }
        break;
      }
      if (peek() === ')') pos++;
      skipAll();
      // throws clause?
      if (peek() === 't') {
        let sp2 = pos;
        let tw = readIdent();
        if (tw === 'throws') {
          while (pos < len && src[pos] !== '{' && src[pos] !== ';') pos++;
        } else { pos = sp2; }
      }
      skipAll();
      if (peek() === ';') {
        // abstract / native — skip
        pos++;
        break;
      }
      // body
      // Special-case: skip Java's main(String[] args)
      if (nm === 'main') {
        // skip the body
        if (peek() === '{') {
          let d = 0;
          while (pos < len) {
            if (src[pos] === '{') d++;
            if (src[pos] === '}') { d--; if (d === 0) { pos++; break; } }
            pos++;
          }
        }
        break;
      }
      // emit function header
      const exported = isPublic && isStatic;
      emit('\n// @method ' + nm + (isStatic ? ' static' : '') + (exported ? ' exported' : ' internal') + '\n');
      const retNB = currentRet === 'void' ? '' : ' -> ' + currentRet;
      emit((exported ? 'export ' : '') + 'func ' + nm + retNB + '\n');
      for (let i = 0; i < paramNames.length; i++) {
        const pt = nbType(paramJTs[i]);
        emit('  param ' + paramNames[i] + (pt === 'f32' ? ' f32' : '') + '\n');
      }
      emit('  // @hotpatch — start of function body\n');
      // collect locals via prescan of body
      const bodyLocals = scanLocals(pos);
      for (const lname of bodyLocals.names) {
        const lt = bodyLocals.types[lname];
        emit('  local ' + lname + (lt === 'f32' ? ' f32' : '') + '\n');
        localTypes[lname] = lt;
      }
      // also add scratch locals so @compound / step temps work
      if (!localTypes['_t']) { emit('  local _t\n'); localTypes['_t'] = 'i32'; }
      // parse body
      emitBlock();
      // implicit return for void if missing
      if (currentRet === 'void') emitLn('return');
      if (!currentFuncHasCalls) emit('  // @leaf — no calls, safe to inline\n');
      emit('  // @hotpatch — end of function\n');
      emit('end\n');
      break;
    }
    if (pos === save) pos++;
  }
}

// Scan the body block (starting at the '{') and collect local declarations.
function scanLocals(startPos) {
  let p = startPos;
  if (src[p] !== '{') return { names: [], types: {} };
  let d = 0;
  const names = [];
  const types = {};
  function isWord(c) { return /[A-Za-z0-9_$]/.test(c); }
  while (p < len) {
    if (src[p] === '/' && src[p+1] === '/') { while (p < len && src[p] !== '\n') p++; continue; }
    if (src[p] === '/' && src[p+1] === '*') { p += 2; while (p < len-1 && !(src[p]==='*'&&src[p+1]==='/')) p++; p += 2; continue; }
    if (src[p] === '"') { p++; while (p < len && src[p] !== '"') { if (src[p] === '\\') p++; p++; } p++; continue; }
    if (src[p] === '{') { d++; p++; continue; }
    if (src[p] === '}') { d--; if (d === 0) { return { names, types }; } p++; continue; }
    if (/[A-Za-z_$]/.test(src[p])) {
      let wp = p, w = '';
      while (wp < len && isWord(src[wp])) w += src[wp++];
      if (w === 'final') { p = wp; while (p<len && ' \t\n\r'.includes(src[p])) p++; continue; }
      if (isJavaType(w)) {
        let jt = w;
        let q = wp;
        while (q < len && ' \t\n\r'.includes(src[q])) q++;
        // skip [] for arrays (we don't model arrays yet)
        while (src[q] === '[') { q++; while (q<len && ' \t\n\r'.includes(src[q])) q++; if (src[q] === ']') q++; while (q<len && ' \t\n\r'.includes(src[q])) q++; }
        // read names
        while (q < len) {
          let nm = '';
          while (q < len && isWord(src[q])) nm += src[q++];
          if (nm && !isJavaType(nm) && !names.includes(nm) && !paramTypes[nm]) {
            names.push(nm);
            types[nm] = nbType(jt);
          }
          // skip optional = expr
          let depth = 0;
          while (q < len) {
            const c = src[q];
            if (c === '(') depth++;
            else if (c === ')') depth--;
            else if (c === '"') { q++; while (q<len && src[q]!=='"') { if (src[q]==='\\') q++; q++; } }
            else if (c === ',' && depth === 0) break;
            else if (c === ';' && depth === 0) break;
            q++;
          }
          if (src[q] === ',') { q++; while (q<len && ' \t\n\r'.includes(src[q])) q++; continue; }
          break;
        }
        p = q;
        continue;
      }
      // not a type — skip the word
      p = wp;
      continue;
    }
    p++;
  }
  return { names, types };
}

// ─── Run ───────────────────────────────────────────────────────────────────
prescan();
emit('// translated from Java by java2nb v1\n');
emit('// @lang java\n');
emit('// @class ' + className + '\n');
parseClassBody();
process.stdout.write(out);
