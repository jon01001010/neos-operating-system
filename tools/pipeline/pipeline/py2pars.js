#!/usr/bin/env node
/* py2pars.js — Python → .pars JSON AST
 *
 * First half of a shared multi-language pipeline:
 *
 *   foo.py   ──py2pars──▶  foo.pars  ──parstype──▶ ... ──pars2nb──▶  foo.nb
 *   foo.js   ──js2pars──▶  foo.pars  (same schema)
 *   foo.c    ──c2pars──▶   foo.pars  (planned)
 *
 * The .pars schema is shared across front-ends. Each language lowers
 * its idioms to the shared AST shape; downstream stages (parstype,
 * pars2nb) don't know or care which language the source was.
 *
 * Scope of py2pars (matches py2nb v1):
 *   - top-level def functions with type annotations
 *   - locals, assignments, augmented assignment (+=, -= etc)
 *   - arithmetic, bitwise, comparison, logical ops
 *   - if/elif/else, while, for i in range(...), return
 *   - recursion, calls, unary -, casts via int(x)/float(x)
 *   - True/False as 1/0
 *
 * NOT yet supported (deferred):
 *   - lists, dicts, tuples, comprehensions
 *   - classes (Python's class model is dynamic; rendering as a v0.9
 *     ClassDeclaration AST is doable but punted to py2pars-v2)
 *   - decorators, generators, with, try/except
 *   - slicing, multiple assignment, unpacking
 *
 * Usage: node py2pars.js prog.py > prog.pars
 */
'use strict';

const fs = require('fs');
const path = require('path');

if (process.argv.length < 3) {
  console.error('usage: node py2pars.js <input.py>');
  process.exit(2);
}
const SRC_PATH = process.argv[2];
const src = fs.readFileSync(SRC_PATH, 'utf8');
let pos = 0;
const len = src.length;

function lineColAt(p) {
  let line = 1, col = 1;
  for (let i = 0; i < p && i < len; i++) {
    if (src[i] === '\n') { line++; col = 1; }
    else col++;
  }
  return { line, col };
}
function loc() { return lineColAt(pos); }

// ─── Lexer (indent-aware) ─────────────────────────────────────────────────
//
// Python's grammar is significantly different from JS in that whitespace
// (indentation) is structural. We tokenize into a stream that includes
// INDENT/DEDENT/NEWLINE markers, then parse against that stream. The
// strategy:
//   1. Walk source line by line.
//   2. For each line, compute its leading-spaces count (after skipping
//      blank lines and comments).
//   3. Emit INDENT or DEDENT tokens as the indent count changes.
//   4. Within a line, tokenize identifiers/numbers/strings/operators
//      normally.

const tokens = [];

function tokError(msg, line) {
  throw new Error(`py2pars: ${msg} at line ${line}`);
}

function tokenize() {
  const indentStack = [0];      // current indent levels; stack-grows as we INDENT
  let line = 1;
  let col = 1;
  let i = 0;
  const N = src.length;

  function emit(type, value, lineNo) {
    tokens.push({ type, value, line: lineNo == null ? line : lineNo });
  }

  while (i < N) {
    // Beginning of a line: count indent (spaces/tabs).
    let indent = 0;
    const lineStart = i;
    while (i < N && (src[i] === ' ' || src[i] === '\t')) {
      indent += src[i] === '\t' ? 4 : 1;       // tab as 4 spaces
      i++;
    }
    // Blank line or comment-only line: skip indent comparison
    if (i < N && (src[i] === '\n' || src[i] === '#')) {
      // skip to end of line
      while (i < N && src[i] !== '\n') i++;
      if (i < N) { i++; line++; }
      continue;
    }
    if (i >= N) break;

    // Compare against indent stack
    const top = indentStack[indentStack.length - 1];
    if (indent > top) {
      indentStack.push(indent);
      emit('INDENT', indent);
    } else {
      while (indent < indentStack[indentStack.length - 1]) {
        indentStack.pop();
        emit('DEDENT', indentStack[indentStack.length - 1]);
      }
      if (indent !== indentStack[indentStack.length - 1]) {
        tokError(`inconsistent indent (${indent})`, line);
      }
    }

    // Tokenize the rest of this line
    while (i < N && src[i] !== '\n') {
      const c = src[i];
      if (c === ' ' || c === '\t') { i++; continue; }
      if (c === '#') {
        // line comment to EOL
        while (i < N && src[i] !== '\n') i++;
        break;
      }
      // string literal
      if (c === '"' || c === "'") {
        const q = c;
        let s = '';
        i++;
        while (i < N && src[i] !== q) {
          if (src[i] === '\\' && i + 1 < N) {
            const e = src[i+1];
            if (e === 'n') s += '\n';
            else if (e === 't') s += '\t';
            else if (e === 'r') s += '\r';
            else if (e === '\\') s += '\\';
            else if (e === '"') s += '"';
            else if (e === "'") s += "'";
            else if (e === '0') s += '\0';
            else s += e;
            i += 2;
            continue;
          }
          s += src[i++];
        }
        if (i >= N) tokError('unterminated string', line);
        i++;     // skip closing quote
        emit('STRING', s);
        continue;
      }
      // number
      if (/[0-9]/.test(c)) {
        let n = '';
        let kind = 'int';
        while (i < N && /[0-9]/.test(src[i])) n += src[i++];
        if (i < N && src[i] === '.' && /[0-9]/.test(src[i+1] || '')) {
          kind = 'float';
          n += src[i++];
          while (i < N && /[0-9]/.test(src[i])) n += src[i++];
        }
        if (i < N && (src[i] === 'e' || src[i] === 'E')) {
          kind = 'float';
          n += src[i++];
          if (src[i] === '+' || src[i] === '-') n += src[i++];
          while (i < N && /[0-9]/.test(src[i])) n += src[i++];
        }
        emit('NUMBER', { value: parseFloat(n), kind, raw: n });
        continue;
      }
      // identifier / keyword
      if (/[A-Za-z_]/.test(c)) {
        let id = '';
        while (i < N && /[A-Za-z0-9_]/.test(src[i])) id += src[i++];
        // Keywords get their own type; everything else is IDENT.
        const kws = new Set([
          'def', 'return', 'if', 'elif', 'else', 'while', 'for', 'in',
          'break', 'continue', 'pass', 'and', 'or', 'not', 'True', 'False',
          'None', 'is', 'lambda', 'global', 'nonlocal', 'class',
        ]);
        if (kws.has(id)) emit('KW', id);
        else emit('IDENT', id);
        continue;
      }
      // multi-char operators
      const peek2 = src.substr(i, 2);
      const peek3 = src.substr(i, 3);
      if (peek3 === '**=' || peek3 === '//=' || peek3 === '<<=' ||
          peek3 === '>>=' || peek3 === '...') {
        emit('OP', peek3); i += 3; continue;
      }
      if (['==','!=','<=','>=','**','//','<<','>>','+=','-=','*=','/=',
           '%=','&=','|=','^=','->'].includes(peek2)) {
        emit('OP', peek2); i += 2; continue;
      }
      // single-char operators
      if ('+-*/%&|^~<>=,;:()[]{}.@'.includes(c)) {
        emit('OP', c); i++; continue;
      }
      tokError(`unexpected character '${c}'`, line);
    }

    // End of line
    emit('NEWLINE', null);
    if (i < N && src[i] === '\n') { i++; line++; }
  }

  // Emit trailing DEDENTs to close all open blocks
  while (indentStack.length > 1) {
    indentStack.pop();
    emit('DEDENT', indentStack[indentStack.length - 1]);
  }
  emit('EOF', null);
}

tokenize();

// ─── Parser ────────────────────────────────────────────────────────────────

let tIdx = 0;
function peekTok(o) { o = o || 0; return tokens[tIdx + o]; }
function nextTok() { return tokens[tIdx++]; }
function eatTok(type, value) {
  const t = peekTok();
  if (!t) return null;
  if (t.type !== type) return null;
  if (value !== undefined && t.value !== value) return null;
  return tokens[tIdx++];
}
function expectTok(type, value) {
  const t = peekTok();
  if (!t || t.type !== type || (value !== undefined && t.value !== value)) {
    throw new Error(`py2pars: expected ${type}${value ? `(${value})` : ''} at line ${t ? t.line : '?'}, got ${t && t.type}(${t && t.value})`);
  }
  return tokens[tIdx++];
}

// Skip newlines (Python statement terminators)
function skipNewlines() {
  while (peekTok() && peekTok().type === 'NEWLINE') tIdx++;
}

function parseProgram() {
  const body = [];
  skipNewlines();
  while (peekTok() && peekTok().type !== 'EOF') {
    body.push(parseTopLevel());
    skipNewlines();
  }
  // Second pass: rewrite Call(C, ...) to NewExpression for any C that's a
  // known class. This is needed because Python uses Foo(args) for both
  // construction and regular function calls; we use _classNames to
  // disambiguate after parsing.
  rewriteConstructorCalls(body);
  return { type: 'Program', body, source: path.basename(SRC_PATH) };
}

const _classNames = new Set();

function rewriteConstructorCalls(programBody) {
  // Collect class names from this file
  for (const decl of programBody) {
    if (decl.type === 'ClassDeclaration') _classNames.add(decl.name);
  }
  function walk(n) {
    if (!n || typeof n !== 'object') return n;
    if (Array.isArray(n)) return n.map(walk);
    if (n.type === 'Call' && _classNames.has(n.callee)) {
      return { type: 'NewExpression', className: n.callee,
               arguments: n.arguments.map(walk), loc: n.loc };
    }
    const out = {};
    for (const k in n) {
      if (k === 'type' || k === 'loc') { out[k] = n[k]; continue; }
      out[k] = walk(n[k]);
    }
    return out;
  }
  for (let i = 0; i < programBody.length; i++) {
    programBody[i] = walk(programBody[i]);
  }
}

function parseTopLevel() {
  const t = peekTok();
  if (t.type === 'KW' && t.value === 'def') {
    return parseFunctionDeclaration();
  }
  if (t.type === 'KW' && t.value === 'class') {
    return parseClassDeclaration();
  }
  throw new Error(`py2pars: only top-level def/class allowed at line ${t.line}`);
}

function parseClassDeclaration() {
  // class Name:                       OR    class Name(Parent):
  //     def __init__(self, ...): ...
  //     def method(self, ...): ...
  const startLoc = { line: peekTok().line, col: 1 };
  expectTok('KW', 'class');
  const nameTok = expectTok('IDENT');
  let parent = null;
  if (eatTok('OP', '(')) {
    if (peekTok().type === 'IDENT') {
      parent = nextTok().value;
    }
    // Allow but ignore additional bases (multiple inheritance not supported).
    while (eatTok('OP', ',')) {
      if (peekTok().type === 'IDENT') tIdx++;
    }
    expectTok('OP', ')');
  }
  expectTok('OP', ':');
  expectTok('NEWLINE');
  expectTok('INDENT');
  const methods = [];
  skipNewlines();
  while (peekTok() && peekTok().type !== 'DEDENT' && peekTok().type !== 'EOF') {
    const t = peekTok();
    if (t.type !== 'KW' || t.value !== 'def') {
      throw new Error(`py2pars: only def allowed inside class body (line ${t.line})`);
    }
    const m = parseClassMethod();
    methods.push(m);
    skipNewlines();
  }
  if (peekTok() && peekTok().type === 'DEDENT') tIdx++;
  return {
    type: 'ClassDeclaration',
    name: nameTok.value,
    parent,
    methods,
    staticFields: [],     // not yet supported in Python frontend
    jsdoc: null,
    loc: startLoc,
  };
}

function parseClassMethod() {
  // def NAME(self, args): body    →    MethodDeclaration with `self` stripped
  // (we add it back in the class-desugar pass; the shared schema expects
  //  methods WITHOUT a self param.)
  const startLoc = { line: peekTok().line, col: 1 };
  expectTok('KW', 'def');
  const nameTok = expectTok('IDENT');
  expectTok('OP', '(');
  const allParams = [];
  while (peekTok().type !== 'OP' || peekTok().value !== ')') {
    if (allParams.length > 0) expectTok('OP', ',');
    const pname = expectTok('IDENT').value;
    let pTsType = null;
    if (eatTok('OP', ':')) {
      const tt = expectTok('IDENT').value;
      const mapped = mapPyType(tt);
      if (mapped === 'number') pTsType = 'i32';
      else if (mapped === 'float') pTsType = 'f32';
      else if (mapped === 'string') pTsType = 'str';
    }
    const node = { name: pname };
    if (pTsType) node.tsType = pTsType;
    allParams.push(node);
  }
  expectTok('OP', ')');
  let returnTsType = null;
  if (eatTok('OP', '->')) {
    const tt = expectTok('IDENT').value;
    const mapped = mapPyType(tt);
    if (mapped === 'number') returnTsType = 'i32';
    else if (mapped === 'float') returnTsType = 'f32';
    else if (mapped === 'string') returnTsType = 'str';
  }
  expectTok('OP', ':');
  expectTok('NEWLINE');
  let body = parseBlock();

  // Drop the leading `self` param. Rewrite `self.X` → `this.X` in the body
  // so the shared class-desugar pass sees `this` (its expected form).
  // Also rename `__init__` to `constructor` and `super().__init__(...)` →
  // `super(...)`.
  const isInit = nameTok.value === '__init__';
  let methodName = isInit ? 'constructor' : nameTok.value;
  let params = allParams;
  if (allParams.length > 0 && allParams[0].name === 'self') {
    params = allParams.slice(1);
  }
  body = rewritePyMethodBody(body);

  const methodNode = {
    type: 'MethodDeclaration',
    name: methodName,
    isStatic: false,
    params,
    body,
    loc: startLoc,
  };
  if (returnTsType) methodNode.returnTsType = returnTsType;
  return methodNode;
}

// Within a Python method body, rewrite Pythonisms to the shared schema:
//   `self`                         → ThisExpression
//   `super().__init__(args)`       → SuperCall(args)
//   `super().method(args)`         → SuperMethodCall(method, args)
function rewritePyMethodBody(body) {
  function walk(n) {
    if (!n || typeof n !== 'object') return n;
    if (Array.isArray(n)) return n.map(walk);
    // self → ThisExpression
    if (n.type === 'Identifier' && n.name === 'self') {
      return { type: 'ThisExpression', loc: n.loc };
    }
    // super().__init__(args) — match MethodCall whose .object is a Call to
    // 'super' and whose .method is '__init__'
    if (n.type === 'MethodCall' &&
        n.object && n.object.type === 'Call' && n.object.callee === 'super' &&
        (!n.object.arguments || n.object.arguments.length === 0)) {
      const m = n.method;
      if (m === '__init__') {
        return { type: 'SuperCall', arguments: n.arguments.map(walk), loc: n.loc };
      }
      return { type: 'SuperMethodCall', method: m, arguments: n.arguments.map(walk), loc: n.loc };
    }
    const out = {};
    for (const k in n) {
      if (k === 'type' || k === 'loc') { out[k] = n[k]; continue; }
      out[k] = walk(n[k]);
    }
    return out;
  }
  return body.map(walk);
}

function parseFunctionDeclaration() {
  const startLoc = { line: peekTok().line, col: 1 };
  expectTok('KW', 'def');
  const nameTok = expectTok('IDENT');
  expectTok('OP', '(');
  const params = [];
  while (peekTok().type !== 'OP' || peekTok().value !== ')') {
    if (params.length > 0) expectTok('OP', ',');
    const pname = expectTok('IDENT').value;
    let pType = null;
    if (eatTok('OP', ':')) {
      // type annotation: int, float, str, bool
      const tt = expectTok('IDENT').value;
      pType = mapPyType(tt);
    }
    const paramNode = { name: pname };
    // Set tsType directly so parstype doesn't have to parse a JSDoc string.
    if (pType === 'number') paramNode.tsType = 'i32';
    else if (pType === 'float') paramNode.tsType = 'f32';
    else if (pType === 'string') paramNode.tsType = 'str';
    params.push(paramNode);
  }
  expectTok('OP', ')');
  let returnAnno = null;
  let returnTsType = null;
  if (eatTok('OP', '->')) {
    const tt = expectTok('IDENT').value;
    returnAnno = mapPyType(tt);
    if (returnAnno === 'number') returnTsType = 'i32';
    else if (returnAnno === 'float') returnTsType = 'f32';
    else if (returnAnno === 'string') returnTsType = 'str';
  }
  expectTok('OP', ':');
  expectTok('NEWLINE');
  const body = parseBlock();
  const fnDecl = {
    type: 'FunctionDeclaration',
    name: nameTok.value,
    params,
    body,
    jsdoc: null,
    loc: startLoc,
  };
  if (returnTsType) fnDecl.returns = returnTsType;
  return fnDecl;
}

function mapPyType(t) {
  // Python type annotation → js2pars-style hint string
  if (t === 'int') return 'number';
  if (t === 'float') return 'float';
  if (t === 'str') return 'string';
  if (t === 'bool') return 'number';
  return null;
}

function parseBlock() {
  // Expects an INDENT, then statements, then DEDENT
  expectTok('INDENT');
  const stmts = [];
  skipNewlines();
  while (peekTok() && peekTok().type !== 'DEDENT' && peekTok().type !== 'EOF') {
    stmts.push(parseStatement());
    skipNewlines();
  }
  if (peekTok() && peekTok().type === 'DEDENT') tIdx++;
  return stmts;
}

function parseStatement() {
  const t = peekTok();
  const startLoc = { line: t.line, col: 1 };

  if (t.type === 'KW') {
    if (t.value === 'return') {
      tIdx++;
      // optional expression then NEWLINE
      if (peekTok().type === 'NEWLINE') {
        eatTok('NEWLINE');
        return { type: 'Return', argument: null, loc: startLoc };
      }
      const arg = parseExpression();
      eatTok('NEWLINE');
      return { type: 'Return', argument: arg, loc: startLoc };
    }
    if (t.value === 'if')      return parseIf();
    if (t.value === 'while')   return parseWhile();
    if (t.value === 'for')     return parseFor();
    if (t.value === 'break')   { tIdx++; eatTok('NEWLINE'); return { type: 'Break', loc: startLoc }; }
    if (t.value === 'continue'){ tIdx++; eatTok('NEWLINE'); return { type: 'Continue', loc: startLoc }; }
    if (t.value === 'pass')    { tIdx++; eatTok('NEWLINE'); return { type: 'EmptyStatement', loc: startLoc }; }
  }

  // Expression / assignment statement
  // Look ahead: IDENT '=' or IDENT OP= or IDENT ':' TYPE '='
  if (t.type === 'IDENT') {
    // Type-annotated assignment: name: type = expr
    if (peekTok(1) && peekTok(1).type === 'OP' && peekTok(1).value === ':' &&
        peekTok(2) && peekTok(2).type === 'IDENT' &&
        peekTok(3) && peekTok(3).type === 'OP' && peekTok(3).value === '=') {
      const name = nextTok().value;
      tIdx++;     // ':'
      const tt = nextTok().value;     // type
      tIdx++;     // '='
      const init = parseExpression();
      eatTok('NEWLINE');
      return { type: 'VarDeclaration', kind: 'let', name, init, loc: startLoc, _annoType: mapPyType(tt) };
    }
  }

  // Plain expression-or-assignment
  const expr = parseExpression();
  // Compound or plain assignment?
  const op = peekTok();
  if (op && op.type === 'OP') {
    if (op.value === '=' && isLValue(expr)) {
      tIdx++;
      const value = parseExpression();
      eatTok('NEWLINE');
      // Python's `x = ...` for a never-declared `x` is both declaration
      // and assignment. We emit Assignment; parstype's prescan/inference
      // will treat unknown names as new locals.
      return { type: 'Assignment', target: expr, op: '=', value, loc: startLoc };
    }
    if (['+=','-=','*=','/=','%=','&=','|=','^=','<<=','>>=','//=','**='].includes(op.value)
        && isLValue(expr)) {
      tIdx++;
      const value = parseExpression();
      eatTok('NEWLINE');
      // `//=` and `**=` we don't have; leave for parstype to error if used
      let mappedOp = op.value;
      if (mappedOp === '//=') mappedOp = '/=';     // approximate as /=
      if (mappedOp === '**=') throw new Error(`py2pars: **= not yet supported (line ${t.line})`);
      return { type: 'Assignment', target: expr, op: mappedOp, value, loc: startLoc };
    }
  }
  eatTok('NEWLINE');
  return { type: 'ExpressionStatement', expression: expr, loc: startLoc };
}

function isLValue(node) {
  return node.type === 'Identifier' ||
         node.type === 'MemberAccess' ||
         node.type === 'IndexAccess';
}

function parseIf() {
  const startLoc = { line: peekTok().line, col: 1 };
  // Accept either 'if' or 'elif' — the elif recursive case lands here.
  const head = peekTok();
  if (head && head.type === 'KW' && (head.value === 'if' || head.value === 'elif')) {
    tIdx++;
  } else {
    expectTok('KW', 'if');     // will throw with the proper message
  }
  const test = parseExpression();
  expectTok('OP', ':');
  expectTok('NEWLINE');
  const thenBranch = parseBlock();
  let elseBranch = null;
  skipNewlines();
  if (peekTok() && peekTok().type === 'KW' && peekTok().value === 'elif') {
    elseBranch = parseIf();
    return { type: 'If', test, then: { type: 'Block', body: thenBranch, loc: startLoc },
             else: elseBranch, loc: startLoc };
  }
  if (peekTok() && peekTok().type === 'KW' && peekTok().value === 'else') {
    tIdx++;
    expectTok('OP', ':');
    expectTok('NEWLINE');
    const eb = parseBlock();
    elseBranch = { type: 'Block', body: eb, loc: startLoc };
  }
  return { type: 'If', test, then: { type: 'Block', body: thenBranch, loc: startLoc },
           else: elseBranch, loc: startLoc };
}

function parseWhile() {
  const startLoc = { line: peekTok().line, col: 1 };
  expectTok('KW', 'while');
  const test = parseExpression();
  expectTok('OP', ':');
  expectTok('NEWLINE');
  const body = parseBlock();
  return { type: 'While', test, body: { type: 'Block', body, loc: startLoc }, loc: startLoc };
}

function parseFor() {
  // Two shapes:
  //   for IDENT in range(args):  →  For with init/test/update
  //   for IDENT in ITER:          →  For walking ITER (an array)
  const startLoc = { line: peekTok().line, col: 1 };
  expectTok('KW', 'for');
  const varName = expectTok('IDENT').value;
  expectTok('KW', 'in');
  // range(...) special case
  const iterTok = peekTok();
  if (iterTok.type === 'IDENT' && iterTok.value === 'range' &&
      peekTok(1) && peekTok(1).type === 'OP' && peekTok(1).value === '(') {
    tIdx++;
    expectTok('OP', '(');
    const args = [];
    while (peekTok().type !== 'OP' || peekTok().value !== ')') {
      if (args.length > 0) expectTok('OP', ',');
      args.push(parseExpression());
    }
    expectTok('OP', ')');
    expectTok('OP', ':');
    expectTok('NEWLINE');
    const body = parseBlock();

    let start, stop, step;
    if (args.length === 1) {
      start = { type: 'NumberLiteral', value: 0, kind: 'int', raw: '0', loc: startLoc };
      stop = args[0];
      step = { type: 'NumberLiteral', value: 1, kind: 'int', raw: '1', loc: startLoc };
    } else if (args.length === 2) {
      start = args[0]; stop = args[1];
      step = { type: 'NumberLiteral', value: 1, kind: 'int', raw: '1', loc: startLoc };
    } else if (args.length === 3) {
      start = args[0]; stop = args[1]; step = args[2];
    } else {
      throw new Error(`py2pars: range() needs 1-3 args at line ${startLoc.line}`);
    }
    const init = { type: 'VarDeclaration', kind: 'let', name: varName, init: start, loc: startLoc };
    const test = {
      type: 'BinaryOp', op: '<',
      left: { type: 'Identifier', name: varName, loc: startLoc },
      right: stop, loc: startLoc,
    };
    const update = {
      type: 'AssignmentExpr',
      target: { type: 'Identifier', name: varName, loc: startLoc },
      op: '+=', value: step, loc: startLoc,
    };
    return {
      type: 'For',
      init, test, update,
      body: { type: 'Block', body, loc: startLoc },
      loc: startLoc,
    };
  }

  // Generic `for x in seq:` — lower to indexed iteration.
  // Synthesize:
  //   for (let __i = 0; __i < (seq).length; __i += 1) {
  //     let x = seq[__i];
  //     <body>
  //   }
  // We use a fresh name __i_<line> to avoid clashes when nested.
  const seqExpr = parseExpression();
  expectTok('OP', ':');
  expectTok('NEWLINE');
  const body = parseBlock();
  const idxName = '__i_' + startLoc.line;
  const init = {
    type: 'VarDeclaration', kind: 'let', name: idxName,
    init: { type: 'NumberLiteral', value: 0, kind: 'int', raw: '0', loc: startLoc },
    loc: startLoc,
  };
  // We need seq's length — use MemberAccess(.length); pars2nb maps arr.length
  // to arr_len.
  const seqClone = JSON.parse(JSON.stringify(seqExpr));
  const lenExpr = { type: 'MemberAccess', object: seqClone, property: 'length', loc: startLoc };
  const test = {
    type: 'BinaryOp', op: '<',
    left: { type: 'Identifier', name: idxName, loc: startLoc },
    right: lenExpr, loc: startLoc,
  };
  const update = {
    type: 'AssignmentExpr',
    target: { type: 'Identifier', name: idxName, loc: startLoc },
    op: '+=',
    value: { type: 'NumberLiteral', value: 1, kind: 'int', raw: '1', loc: startLoc },
    loc: startLoc,
  };
  // Element binding: let x = seq[__i]
  const elemDecl = {
    type: 'VarDeclaration', kind: 'let', name: varName,
    init: {
      type: 'IndexAccess',
      object: JSON.parse(JSON.stringify(seqExpr)),
      index: { type: 'Identifier', name: idxName, loc: startLoc },
      loc: startLoc,
    },
    loc: startLoc,
  };
  const fullBody = [elemDecl, ...body];
  return {
    type: 'For',
    init, test, update,
    body: { type: 'Block', body: fullBody, loc: startLoc },
    loc: startLoc,
  };
}

// ─── Expression parsing (Pratt) ────────────────────────────────────────────

const PREC = {
  'or': 3,
  'and': 4,
  '|':  5,
  '^':  6,
  '&':  7,
  '==': 8, '!=': 8,
  '<':  9, '<=': 9, '>': 9, '>=': 9,
  '<<': 10, '>>': 10,
  '+': 11, '-': 11,
  '*': 12, '/': 12, '%': 12, '//': 12,
};
const LOGICAL_OPS = new Set(['and', 'or']);

function parseExpression() {
  return parseTernary();
}

function parseTernary() {
  const e = parseBinary(0);
  // Python's `a if cond else b` ternary
  if (peekTok() && peekTok().type === 'KW' && peekTok().value === 'if') {
    tIdx++;
    const test = parseBinary(0);
    expectTok('KW', 'else');
    const els = parseExpression();
    return { type: 'Ternary', test, then: e, else: els, loc: e.loc };
  }
  return e;
}

function parseBinary(minPrec) {
  let left = parseUnary();
  while (true) {
    const t = peekTok();
    if (!t) break;
    let op = null;
    if (t.type === 'OP' && PREC[t.value] !== undefined) op = t.value;
    else if (t.type === 'KW' && (t.value === 'and' || t.value === 'or')) op = t.value;
    else break;
    const prec = PREC[op];
    if (prec < minPrec) break;
    tIdx++;
    const right = parseBinary(prec + 1);
    let nodeType = 'BinaryOp';
    let mappedOp = op;
    if (LOGICAL_OPS.has(op)) {
      nodeType = 'LogicalOp';
      mappedOp = op === 'and' ? '&&' : '||';
    }
    if (mappedOp === '//') mappedOp = '/';     // floor-div as int /
    left = { type: nodeType, op: mappedOp, left, right, loc: left.loc };
  }
  return left;
}

function parseUnary() {
  const t = peekTok();
  const startLoc = { line: t.line, col: 1 };
  if (t.type === 'OP' && (t.value === '-' || t.value === '+' || t.value === '~')) {
    tIdx++;
    return { type: 'UnaryOp', op: t.value, operand: parseUnary(), loc: startLoc };
  }
  if (t.type === 'KW' && t.value === 'not') {
    tIdx++;
    return { type: 'UnaryOp', op: '!', operand: parseUnary(), loc: startLoc };
  }
  return parsePostfix();
}

function parsePostfix() {
  let node = parsePrimary();
  while (true) {
    const t = peekTok();
    if (!t) break;
    if (t.type === 'OP' && t.value === '(') {
      // Function call.
      if (node.type === 'Identifier') {
        tIdx++;
        const args = parseArgs();
        expectTok('OP', ')');
        // Lower Python built-ins:
        //   len(x)   → MemberAccess(x, 'length')
        //   int(x)   → keep as Call (parstype/pars2nb treats unknown calls
        //              as i32 and does no coercion — fine for our subset)
        //   float(x) → same
        if (node.name === 'len' && args.length === 1) {
          node = { type: 'MemberAccess', object: args[0], property: 'length', loc: node.loc };
          continue;
        }
        node = { type: 'Call', callee: node.name, arguments: args, loc: node.loc };
        continue;
      }
      if (node.type === 'MemberAccess') {
        // Method call: obj.method(args)
        tIdx++;
        const args = parseArgs();
        expectTok('OP', ')');
        let methodName = node.property;
        // Lower Python list methods to JS equivalents:
        //   lst.append(x) → arr.push(x)
        if (methodName === 'append') methodName = 'push';
        node = {
          type: 'MethodCall',
          object: node.object,
          method: methodName,
          arguments: args,
          loc: node.loc,
        };
        continue;
      }
      break;
    }
    if (t.type === 'OP' && t.value === '[') {
      tIdx++;
      const index = parseExpression();
      expectTok('OP', ']');
      node = { type: 'IndexAccess', object: node, index, loc: t };
      continue;
    }
    if (t.type === 'OP' && t.value === '.') {
      tIdx++;
      const property = expectTok('IDENT').value;
      node = { type: 'MemberAccess', object: node, property, loc: t };
      continue;
    }
    break;
  }
  return node;
}

function parseArgs() {
  const args = [];
  while (peekTok().type !== 'OP' || peekTok().value !== ')') {
    if (args.length > 0) expectTok('OP', ',');
    args.push(parseExpression());
  }
  return args;
}

function parsePrimary() {
  const t = peekTok();
  if (!t) throw new Error('py2pars: unexpected end of input');
  const startLoc = { line: t.line, col: 1 };

  if (t.type === 'OP' && t.value === '(') {
    tIdx++;
    const e = parseExpression();
    expectTok('OP', ')');
    return e;
  }

  // List literal: [a, b, c]
  if (t.type === 'OP' && t.value === '[') {
    tIdx++;
    const elements = [];
    while (peekTok().type !== 'OP' || peekTok().value !== ']') {
      if (elements.length > 0) expectTok('OP', ',');
      // allow trailing comma
      if (peekTok().type === 'OP' && peekTok().value === ']') break;
      elements.push(parseExpression());
    }
    expectTok('OP', ']');
    return { type: 'ArrayLiteral', elements, loc: startLoc };
  }

  // Dict literal: {k: v, ...}  (Python 3 only — no set literal yet)
  if (t.type === 'OP' && t.value === '{') {
    tIdx++;
    const entries = [];
    while (peekTok().type !== 'OP' || peekTok().value !== '}') {
      if (entries.length > 0) expectTok('OP', ',');
      if (peekTok().type === 'OP' && peekTok().value === '}') break;
      const k = parseExpression();
      expectTok('OP', ':');
      const v = parseExpression();
      entries.push({ key: k, value: v });
    }
    expectTok('OP', '}');
    return { type: 'DictLiteral', entries, loc: startLoc };
  }

  if (t.type === 'NUMBER') {
    tIdx++;
    return {
      type: 'NumberLiteral',
      value: t.value.value,
      kind: t.value.kind,
      raw: t.value.raw,
      loc: startLoc,
    };
  }

  if (t.type === 'STRING') {
    tIdx++;
    return { type: 'StringLiteral', value: t.value, loc: startLoc };
  }

  if (t.type === 'KW') {
    if (t.value === 'True')  { tIdx++; return { type: 'BoolLiteral', value: true,  loc: startLoc }; }
    if (t.value === 'False') { tIdx++; return { type: 'BoolLiteral', value: false, loc: startLoc }; }
    if (t.value === 'None')  { tIdx++; return { type: 'NullLiteral', loc: startLoc }; }
  }

  if (t.type === 'IDENT') {
    tIdx++;
    return { type: 'Identifier', name: t.value, loc: startLoc };
  }

  throw new Error(`py2pars: unexpected token ${t.type}(${t.value}) at line ${t.line}`);
}

// ─── Main ──────────────────────────────────────────────────────────────────

const program = parseProgram();
process.stdout.write(JSON.stringify(program, null, 2) + '\n');
