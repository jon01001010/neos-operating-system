#!/usr/bin/env node
/* js2pars.js — JavaScript → .pars JSON AST
 *
 * First half of the new two-stage pipeline:
 *
 *   foo.js   ──js2pars──▶  foo.pars  ──pars2nb──▶  foo.nb
 *
 * .pars is JSON: a parsed (and later typed) representation of the JS
 * source. js2pars produces the structure; parstype annotates types;
 * pars2nb emits NB. Three small tools instead of one big one.
 *
 * Why split: the v0.1–v0.4 monolith mixed lex/parse/type-infer/emit
 * in one file. Type inference kept colliding with parsing because the
 * regex-on-source heuristics had to re-derive what parsing already
 * knew. Splitting makes each phase one job. Bugs become locatable.
 *
 * The .pars schema is ESTree-ish but trimmed to the JS subset js2nb
 * supports. Every node has:
 *   - type: string (the node kind)
 *   - loc:  { line, col }   source location for Cas9 source-line tags
 *   - extra fields per node type
 *
 * Top level:
 *   { type: "Program", body: [...] }
 *
 * Function declaration:
 *   { type: "FunctionDeclaration",
 *     name: "foo",
 *     params: [{ name, jsdocType?: string }, ...],
 *     body: [stmt, ...],
 *     loc, jsdoc?: string }
 *
 * Statements:
 *   { type: "VarDeclaration", kind: "let"|"const"|"var",
 *     name, init?: expr, loc }
 *   { type: "ExpressionStatement", expression: expr, loc }
 *   { type: "Assignment", target: lvalue, op: "="|"+="|..., value: expr, loc }
 *   { type: "If", test: expr, then: [stmt...], else?: [stmt...], loc }
 *   { type: "While", test: expr, body: [stmt...], loc }
 *   { type: "For", init?, test?, update?, body, loc }
 *   { type: "Return", argument?: expr, loc }
 *   { type: "Break", loc }
 *   { type: "Continue", loc }
 *   { type: "Block", body: [stmt...], loc }
 *
 * Expressions:
 *   { type: "NumberLiteral", value: number, kind: "int"|"float", loc }
 *   { type: "StringLiteral", value: string, loc }
 *   { type: "BoolLiteral", value: true|false, loc }
 *   { type: "NullLiteral", loc }
 *   { type: "UndefinedLiteral", loc }
 *   { type: "Identifier", name: string, loc }
 *   { type: "BinaryOp", op: "+"|"-"|"*"|"/"|...,
 *     left: expr, right: expr, loc }
 *   { type: "UnaryOp", op: "-"|"+"|"!"|"~", operand: expr, loc }
 *   { type: "LogicalOp", op: "&&"|"||", left: expr, right: expr, loc }
 *   { type: "Ternary", test: expr, then: expr, else: expr, loc }
 *   { type: "Call", callee: string, arguments: [expr, ...], loc }
 *   { type: "MemberAccess", object: expr, property: string, loc }
 *   { type: "IndexAccess", object: expr, index: expr, loc }
 *   { type: "MethodCall", object: expr, method: string,
 *     arguments: [expr, ...], loc }
 *   { type: "ObjectLiteral",
 *     properties: [{ name: string, value: expr, shorthand: bool }, ...], loc }
 *   { type: "ArrayLiteral", elements: [expr, ...], loc }
 *   { type: "PreUpdate"|"PostUpdate", op: "++"|"--", target: lvalue, loc }
 *
 * lvalue is one of: Identifier | MemberAccess | IndexAccess.
 *
 * jsdoc?: present on FunctionDeclaration if there was a /** ... *\/ block
 * directly preceding it. The string is raw — parstype interprets the
 * @param tags later.
 *
 * Usage: node js2pars.js prog.js > prog.pars
 */
'use strict';

const fs = require('fs');
const path = require('path');

if (process.argv.length < 3) {
  console.error('usage: node js2pars.js <input.js>');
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

// ─── Lexer helpers ─────────────────────────────────────────────────────────

function peek(o) { o = o || 0; return pos + o < len ? src[pos + o] : '\0'; }
function next() { return pos < len ? src[pos++] : '\0'; }
function eof()  { return pos >= len; }

// Skip whitespace and comments. We track JSDoc blocks separately so they
// can be attached to the next function declaration.
let pendingJSDoc = null;

function skipAll() {
  let g = 0;
  while (g++ < 100000) {
    while (pos < len && ' \t\r\n'.includes(src[pos])) pos++;
    if (eof()) return;
    if (src[pos] === '/' && src[pos+1] === '/') {
      while (pos < len && src[pos] !== '\n') pos++;
      continue;
    }
    if (src[pos] === '/' && src[pos+1] === '*') {
      const isJSDoc = src[pos+2] === '*' && src[pos+3] !== '/';
      pos += 2;
      const start = pos;
      while (pos < len - 1 && !(src[pos] === '*' && src[pos+1] === '/')) pos++;
      const end = pos;
      pos += 2;
      if (isJSDoc) {
        pendingJSDoc = src.slice(start, end);
      }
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
  if (peek() === '.' && /[0-9]/.test(peek(1))) {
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

function readString() {
  const quote = src[pos];
  if (quote === '`') throw new Error(`js2pars: template literals unsupported (${loc().line})`);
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
  if (pos >= len) throw new Error(`js2pars: unterminated string at line ${loc().line}`);
  pos++;
  return s;
}

function expect(c) {
  skipAll();
  if (peek() === c) pos++;
  else throw new Error(`js2pars: expected '${c}' at line ${loc().line}, got '${peek()}'`);
}
function eat(c) { skipAll(); if (peek() === c) { pos++; return true; } return false; }
function eatWord(w) {
  skipAll();
  for (let i = 0; i < w.length; i++) if (peek(i) !== w[i]) return false;
  if (isIdCont(peek(w.length))) return false;
  pos += w.length;
  return true;
}
function peekWord(w) {
  skipAll();
  for (let i = 0; i < w.length; i++) if (peek(i) !== w[i]) return false;
  if (isIdCont(peek(w.length))) return false;
  return true;
}

const OPS = [
  '>>>=', '>>>', '===', '!==', '**=',
  '<<=', '>>=', '&&=', '||=', '??=',
  '=>', '==', '!=', '<=', '>=', '&&', '||', '??',
  '<<', '>>', '++', '--',
  '+=', '-=', '*=', '/=', '%=', '&=', '|=', '^=', '**',
  '+', '-', '*', '/', '%', '&', '|', '^', '~', '!',
  '<', '>', '=', '?', ':', ',', ';', '(', ')', '{', '}', '[', ']', '.'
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
  if (!eatOp(op)) throw new Error(`js2pars: expected '${op}' at line ${loc().line}`);
}

// ─── Parser ────────────────────────────────────────────────────────────────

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
const LOGICAL_OPS = new Set(['&&', '||', '??']);

function parseProgram() {
  const body = [];
  while (true) {
    skipAll();
    if (eof()) break;
    body.push(parseTopLevel());
  }
  return { type: 'Program', body, source: path.basename(SRC_PATH) };
}

function parseTopLevel() {
  // Capture any pending JSDoc to attach to the next function/class.
  const jsdoc = pendingJSDoc;
  pendingJSDoc = null;
  if (peekWord('function')) {
    return parseFunctionDeclaration(jsdoc);
  }
  if (peekWord('class')) {
    return parseClassDeclaration(jsdoc);
  }
  throw new Error(`js2pars: only top-level function/class declarations allowed at line ${loc().line}`);
}

function parseClassDeclaration(jsdoc) {
  const startLoc = loc();
  expectStr('class');
  skipAll();
  const name = readIdent();
  if (!name) throw new Error(`js2pars: expected class name at line ${loc().line}`);
  // Optional `extends ParentName`
  let parent = null;
  skipAll();
  if (peekWord('extends')) {
    pos += 7;
    skipAll();
    parent = readIdent();
    if (!parent) throw new Error(`js2pars: expected parent class name after 'extends' at line ${loc().line}`);
  }
  skipAll();
  expect('{');
  const methods = [];
  const staticFields = [];      // { name, value (literal AST node) }
  while (true) {
    skipAll();
    if (peek() === '}') break;
    const methodLoc = loc();
    // Detect `static` keyword
    let isStatic = false;
    if (peekWord('static')) {
      pos += 6;
      skipAll();
      isStatic = true;
    }
    const memberName = readIdent();
    if (!memberName) throw new Error(`js2pars: expected member name at line ${methodLoc.line}`);
    skipAll();
    // Static field: `static NAME = expr`
    if (isStatic && peek() === '=' && peek(1) !== '=') {
      pos++;
      const value = parseExpression();
      eat(';');
      // Only literal initializers in v0.9 (compile-time constants)
      staticFields.push({ name: memberName, value, loc: methodLoc });
      continue;
    }
    // Method (static or instance)
    expect('(');
    const params = [];
    while (true) {
      skipAll();
      if (peek() === ')') break;
      if (params.length > 0) expectOp(',');
      skipAll();
      const pn = readIdent();
      if (!pn) break;
      params.push({ name: pn });
    }
    expect(')');
    expect('{');
    const body = parseStatements(true);
    expect('}');
    methods.push({
      type: 'MethodDeclaration',
      name: memberName,
      isStatic,
      params,
      body,
      loc: methodLoc,
    });
  }
  expect('}');
  return {
    type: 'ClassDeclaration',
    name,
    parent,                       // null or parent class name
    methods,
    staticFields,
    jsdoc: jsdoc || null,
    loc: startLoc,
  };
}

function parseFunctionDeclaration(jsdoc) {
  const startLoc = loc();
  expectStr('function');
  skipAll();
  const name = readIdent();
  if (!name) throw new Error(`js2pars: expected function name at line ${loc().line}`);
  expect('(');
  const params = [];
  while (true) {
    skipAll();
    if (peek() === ')') break;
    if (params.length > 0) expectOp(',');
    skipAll();
    const pname = readIdent();
    if (!pname) break;
    params.push({ name: pname });
  }
  expect(')');
  expect('{');
  const body = parseStatements(/*untilBrace=*/true);
  expect('}');
  return {
    type: 'FunctionDeclaration',
    name,
    params,
    body,
    jsdoc: jsdoc || null,
    loc: startLoc,
  };
}

function expectStr(w) {
  if (!eatWord(w)) throw new Error(`js2pars: expected '${w}' at line ${loc().line}`);
}

function parseStatements(untilBrace) {
  const out = [];
  while (true) {
    skipAll();
    if (eof()) break;
    if (untilBrace && peek() === '}') break;
    out.push(parseStatement());
  }
  return out;
}

function parseStatement() {
  skipAll();
  const startLoc = loc();

  if (peek() === '{') {
    pos++;
    const body = parseStatements(true);
    expect('}');
    return { type: 'Block', body, loc: startLoc };
  }
  if (peek() === ';') { pos++; return { type: 'EmptyStatement', loc: startLoc }; }

  if (eatWord('return')) {
    skipAll();
    if (peek() === ';' || peek() === '}') {
      eat(';');
      return { type: 'Return', argument: null, loc: startLoc };
    }
    const argument = parseExpression();
    eat(';');
    return { type: 'Return', argument, loc: startLoc };
  }

  if (eatWord('if')) {
    expect('(');
    const test = parseExpression();
    expect(')');
    const thenBranch = parseStatementOrBlock();
    let elseBranch = null;
    if (eatWord('else')) {
      elseBranch = parseStatementOrBlock();
    }
    return { type: 'If', test, then: thenBranch, else: elseBranch, loc: startLoc };
  }

  if (eatWord('while')) {
    expect('(');
    const test = parseExpression();
    expect(')');
    const body = parseStatementOrBlock();
    return { type: 'While', test, body, loc: startLoc };
  }

  if (eatWord('for')) {
    expect('(');
    skipAll();
    // Detect `for (let x of EXPR)` / `for (const x of EXPR)` / `for (var x of EXPR)`
    // by saving position and peeking. If matched, desugar to a counted loop.
    const saveTokenPos = pos;
    if (peekWord('let') || peekWord('const') || peekWord('var')) {
      const kw = readIdent();
      skipAll();
      const name = readIdent();
      skipAll();
      if (peekWord('of')) {
        eatWord('of');
        const seq = parseExpression();
        expect(')');
        const body = parseStatementOrBlock();
        // Desugar to: for (let __i_<line> = 0; __i_<line> < __seq_<line>.length; __i_<line>++) {
        //   let <name> = __seq_<line>[__i_<line>];
        //   <body>
        // }
        // We need a fresh seq variable since `seq` may have side effects.
        const idxName = '__forof_i_' + startLoc.line;
        const seqName = '__forof_seq_' + startLoc.line;
        // Hoist seq into a let, then a normal For
        // We can't return two statements from this branch easily, so we
        // wrap as a Block containing the let-decl and the For.
        const seqDecl = {
          type: 'VarDeclaration', kind: 'let', name: seqName, init: seq, loc: startLoc,
        };
        const idxInit = {
          type: 'VarDeclaration', kind: 'let', name: idxName,
          init: { type: 'NumberLiteral', value: 0, kind: 'int', raw: '0', loc: startLoc },
          loc: startLoc,
        };
        const idxId = { type: 'Identifier', name: idxName, loc: startLoc };
        const seqId = { type: 'Identifier', name: seqName, loc: startLoc };
        const test = {
          type: 'BinaryOp', op: '<', left: idxId,
          right: { type: 'MemberAccess', object: seqId, property: 'length', loc: startLoc },
          loc: startLoc,
        };
        const update = {
          type: 'AssignmentExpr', target: idxId, op: '+=',
          value: { type: 'NumberLiteral', value: 1, kind: 'int', raw: '1', loc: startLoc },
          loc: startLoc,
        };
        const elemDecl = {
          type: 'VarDeclaration', kind: kw, name,
          init: { type: 'IndexAccess', object: seqId, index: idxId, loc: startLoc },
          loc: startLoc,
        };
        // Body: prepend elemDecl to the existing body
        let bodyStmts;
        if (body.type === 'Block') bodyStmts = [elemDecl, ...body.body];
        else bodyStmts = [elemDecl, body];
        const newBody = { type: 'Block', body: bodyStmts, loc: startLoc };
        const forNode = {
          type: 'For', init: idxInit, test, update, body: newBody, loc: startLoc,
        };
        return { type: 'Block', body: [seqDecl, forNode], loc: startLoc };
      }
      // Not for-of; rewind
      pos = saveTokenPos;
    }
    let init = null;
    if (peek() !== ';') {
      // Could be a var decl or expression
      if (peekWord('let') || peekWord('const') || peekWord('var')) {
        init = parseVarDeclaration(/*allowMissingSemi=*/true);
      } else {
        init = { type: 'ExpressionStatement', expression: parseExpression(), loc: startLoc };
      }
    }
    eat(';');
    let test = null;
    if (peek() !== ';') test = parseExpression();
    eat(';');
    let update = null;
    if (peek() !== ')') update = parseExpression();
    expect(')');
    const body = parseStatementOrBlock();
    return { type: 'For', init, test, update, body, loc: startLoc };
  }

  if (eatWord('break'))    { eat(';'); return { type: 'Break',    loc: startLoc }; }
  if (eatWord('continue')) { eat(';'); return { type: 'Continue', loc: startLoc }; }

  if (peekWord('let') || peekWord('const') || peekWord('var')) {
    return parseVarDeclaration(false);
  }

  // Statement-level: parse an expression. If it came back as an
  // AssignmentExpr, hoist to a statement-level Assignment for cleaner
  // pars2nb consumption. Otherwise wrap as ExpressionStatement.
  const expr = parseExpression();
  eat(';');
  if (expr.type === 'AssignmentExpr') {
    return { type: 'Assignment', target: expr.target, op: expr.op, value: expr.value, loc: startLoc };
  }
  return { type: 'ExpressionStatement', expression: expr, loc: startLoc };
}

function isLValue(node) {
  return node.type === 'Identifier' ||
         node.type === 'MemberAccess' ||
         node.type === 'IndexAccess';
}

function parseStatementOrBlock() {
  skipAll();
  if (peek() === '{') {
    const startLoc = loc();
    pos++;
    const body = parseStatements(true);
    expect('}');
    return { type: 'Block', body, loc: startLoc };
  }
  return parseStatement();
}

function parseVarDeclaration(allowMissingSemi) {
  const startLoc = loc();
  const kw = readIdent();      // let/const/var
  skipAll();
  const name = readIdent();
  if (!name) throw new Error(`js2pars: expected name after '${kw}' at line ${loc().line}`);
  let init = null;
  if (eatOp('=')) {
    init = parseExpression();
  }
  if (!allowMissingSemi) eat(';');
  return { type: 'VarDeclaration', kind: kw, name, init, loc: startLoc };
}

// ─── Expression parser (Pratt) ─────────────────────────────────────────────

function parseExpression() {
  return parseAssignment();
}

// Assignment is right-associative and the lowest-precedence operator.
// JS actually treats assignment as an expression; we lift only the
// shape we need (lvalue = expr, lvalue OP= expr).
function parseAssignment() {
  const left = parseTernary();
  skipAll();
  const op = peekOp();
  const isAssignOp =
    (op === '=' && peek(1) !== '=') ||
    /^(\+=|-=|\*=|\/=|%=|&=|\|=|\^=|<<=|>>=|>>>=)$/.test(op);
  if (isAssignOp && isLValue(left)) {
    pos += op.length;
    const right = parseAssignment();   // right-assoc
    return { type: 'AssignmentExpr', target: left, op, value: right, loc: left.loc };
  }
  return left;
}

function parseTernary() {
  const test = parseBinary(0);
  skipAll();
  if (peekOp() === '?' && !isQuestionDotOrChain()) {
    pos++;
    const thenExpr = parseExpression();
    expectOp(':');
    const elseExpr = parseExpression();
    return { type: 'Ternary', test, then: thenExpr, else: elseExpr, loc: test.loc };
  }
  return test;
}

function isQuestionDotOrChain() {
  // Reserved for future: `?.` and `??`. We don't support `?.` yet.
  return false;
}

function parseBinary(minPrec) {
  let left = parseUnary();
  while (true) {
    skipAll();
    // `instanceof` is a keyword binary operator, same precedence as <, <=, >, >=
    if (peekWord('instanceof')) {
      const prec = 9;
      if (prec < minPrec) break;
      pos += 10;
      const right = parseBinary(prec + 1);
      left = { type: 'InstanceOf', value: left, className: right, loc: left.loc };
      continue;
    }
    const op = peekOp();
    if (!(op in PREC)) break;
    const prec = PREC[op];
    if (prec < minPrec) break;
    pos += op.length;
    const right = parseBinary(prec + 1);
    if (LOGICAL_OPS.has(op)) {
      left = { type: 'LogicalOp', op, left, right, loc: left.loc };
    } else {
      left = { type: 'BinaryOp', op, left, right, loc: left.loc };
    }
  }
  return left;
}

function parseUnary() {
  skipAll();
  const startLoc = loc();
  // prefix operators
  if (peekOp() === '+' && peek(1) !== '+' && peek(1) !== '=') {
    pos++;
    return { type: 'UnaryOp', op: '+', operand: parseUnary(), loc: startLoc };
  }
  if (peekOp() === '-' && peek(1) !== '-' && peek(1) !== '=') {
    pos++;
    return { type: 'UnaryOp', op: '-', operand: parseUnary(), loc: startLoc };
  }
  if (peekOp() === '!' && peek(1) !== '=') {
    pos++;
    return { type: 'UnaryOp', op: '!', operand: parseUnary(), loc: startLoc };
  }
  if (peekOp() === '~') {
    pos++;
    return { type: 'UnaryOp', op: '~', operand: parseUnary(), loc: startLoc };
  }
  // pre-increment / pre-decrement
  if (peekOp() === '++' || peekOp() === '--') {
    const op = peekOp();
    pos += 2;
    const target = parsePostfix();
    return { type: 'PreUpdate', op, target, loc: startLoc };
  }
  return parsePostfix();
}

function parsePostfix() {
  let node = parsePrimary();
  while (true) {
    skipAll();
    // .name member access
    if (peek() === '.' && peek(1) !== '.') {
      const startLoc = loc();
      pos++;
      const property = readIdent();
      if (!property) throw new Error(`js2pars: expected property name at line ${startLoc.line}`);
      // Could be a method call: obj.method(args)
      skipAll();
      if (peek() === '(') {
        pos++;
        const args = parseArgs();
        expect(')');
        node = { type: 'MethodCall', object: node, method: property, arguments: args, loc: startLoc };
      } else {
        node = { type: 'MemberAccess', object: node, property, loc: startLoc };
      }
      continue;
    }
    // [idx] index access
    if (peek() === '[') {
      const startLoc = loc();
      pos++;
      const index = parseExpression();
      expect(']');
      node = { type: 'IndexAccess', object: node, index, loc: startLoc };
      continue;
    }
    // postfix ++ / --
    if (peekOp() === '++' || peekOp() === '--') {
      const op = peekOp();
      const startLoc = loc();
      pos += 2;
      node = { type: 'PostUpdate', op, target: node, loc: startLoc };
      continue;
    }
    break;
  }
  return node;
}

function parseArgs() {
  const args = [];
  while (true) {
    skipAll();
    if (peek() === ')') break;
    if (args.length > 0) expectOp(',');
    args.push(parseExpression());
  }
  return args;
}

// ─── Arrow function detection ──────────────────────────────────────────────
// `(args) => body` and `x => body`.  We look ahead from the current pos
// without consuming. If we see `IDENT =>` or `( ... ) =>` (matched parens,
// possibly empty), it's an arrow. We deliberately do NOT support more
// complex destructuring or default-arg arrow-param forms in v0.6.

function isArrowAhead() {
  skipAll();
  let p = pos;
  // single-ident form:  x => body
  if (isIdStart(src[p])) {
    let q = p;
    while (q < len && isIdCont(src[q])) q++;
    let r = q;
    while (r < len && ' \t\r\n'.includes(src[r])) r++;
    if (src[r] === '=' && src[r+1] === '>') return true;
    return false;
  }
  // paren-form: ( ... ) =>
  if (src[p] !== '(') return false;
  let depth = 1;
  p++;
  while (p < len && depth > 0) {
    const c = src[p];
    if (c === '"' || c === "'") {
      const q = c; p++;
      while (p < len && src[p] !== q) { if (src[p] === '\\') p++; p++; }
      p++;
      continue;
    }
    if (c === '(') depth++;
    else if (c === ')') depth--;
    p++;
  }
  if (depth !== 0) return false;
  while (p < len && ' \t\r\n'.includes(src[p])) p++;
  return src[p] === '=' && src[p+1] === '>';
}

function parseArrowFunction() {
  const startLoc = loc();
  const params = [];
  if (isIdStart(peek())) {
    params.push({ name: readIdent() });
  } else {
    expect('(');
    while (true) {
      skipAll();
      if (peek() === ')') break;
      if (params.length > 0) expectOp(',');
      skipAll();
      const pn = readIdent();
      if (!pn) throw new Error(`js2pars: expected param name at line ${loc().line}`);
      params.push({ name: pn });
    }
    expect(')');
  }
  skipAll();
  expectOp('=>');
  skipAll();
  let body;
  if (peek() === '{') {
    pos++;
    body = parseStatements(true);
    expect('}');
  } else {
    // single-expression body — wrap in an implicit Return
    const expr = parseAssignment();
    body = [{ type: 'Return', argument: expr, loc: startLoc }];
  }
  return { type: 'ArrowFunction', params, body, loc: startLoc };
}

function parsePrimary() {
  skipAll();
  const startLoc = loc();

  // Arrow function: `(args) => body` or `x => body`. We detect this
  // before trying to parse as a paren-expression by looking ahead for
  // `=>` after the ident or matching `)`.
  if (isArrowAhead()) {
    return parseArrowFunction();
  }

  // Regex literal: /pattern/flags. Only recognized in expression-start
  // contexts (which is where parsePrimary is called). The `/` would
  // otherwise be a division operator, handled by parseBinaryOp not here.
  if (peek() === '/' && peek(1) !== '/' && peek(1) !== '*') {
    // Walk until closing slash, respecting char classes [] and escapes \.
    let p = pos + 1;
    let inClass = false;
    while (p < src.length) {
      const c = src[p];
      if (c === '\\') { p += 2; continue; }
      if (c === '[') inClass = true;
      else if (c === ']') inClass = false;
      else if (c === '/' && !inClass) break;
      else if (c === '\n') {
        // newline before close: not a regex, must be division. bail
        p = -1;
        break;
      }
      p++;
    }
    if (p > pos && p < src.length && src[p] === '/') {
      const pattern = src.substring(pos + 1, p);
      pos = p + 1;
      // optional flags (single chars)
      let flags = '';
      while (pos < src.length && /[gimsuy]/.test(src[pos])) {
        flags += src[pos];
        pos++;
      }
      return { type: 'RegexLiteral', pattern, flags, loc: startLoc };
    }
  }


  // parenthesized
  if (peek() === '(') {
    pos++;
    const e = parseExpression();
    expect(')');
    return e;
  }

  // array literal
  if (peek() === '[') {
    pos++;
    const elements = [];
    while (true) {
      skipAll();
      if (peek() === ']') break;
      if (elements.length > 0) expectOp(',');
      elements.push(parseExpression());
    }
    expect(']');
    return { type: 'ArrayLiteral', elements, loc: startLoc };
  }

  // object literal
  if (peek() === '{') {
    pos++;
    const properties = [];
    while (true) {
      skipAll();
      if (peek() === '}') break;
      if (properties.length > 0) expectOp(',');
      skipAll();
      // shorthand or name : value
      const propStart = pos;
      const name = readIdent();
      if (!name) {
        throw new Error(`js2pars: expected property name at line ${loc().line}`);
      }
      skipAll();
      if (peek() === ',' || peek() === '}') {
        // shorthand { x }
        properties.push({
          name,
          value: { type: 'Identifier', name, loc: lineColAt(propStart) },
          shorthand: true,
        });
      } else {
        expectOp(':');
        const value = parseExpression();
        properties.push({ name, value, shorthand: false });
      }
    }
    expect('}');
    return { type: 'ObjectLiteral', properties, loc: startLoc };
  }

  // number literal
  if (/[0-9]/.test(peek()) || (peek() === '.' && /[0-9]/.test(peek(1)))) {
    const n = readNumber();
    return { type: 'NumberLiteral', value: n.value, kind: n.kind, raw: n.text, loc: startLoc };
  }

  // string literal
  if (peek() === '"' || peek() === "'" || peek() === '`') {
    const s = readString();
    return { type: 'StringLiteral', value: s, loc: startLoc };
  }

  // boolean / null / undefined
  if (peekWord('true'))      { pos += 4; return { type: 'BoolLiteral', value: true, loc: startLoc }; }
  if (peekWord('false'))     { pos += 5; return { type: 'BoolLiteral', value: false, loc: startLoc }; }
  if (peekWord('null'))      { pos += 4; return { type: 'NullLiteral', loc: startLoc }; }
  if (peekWord('undefined')) { pos += 9; return { type: 'UndefinedLiteral', loc: startLoc }; }

  // `this` — within methods, refers to the implicit self param.
  if (peekWord('this')) {
    pos += 4;
    return { type: 'ThisExpression', loc: startLoc };
  }

  // `super(args)` — parent constructor call (only valid in derived ctor).
  // `super.method(args)` — explicit parent method dispatch.
  if (peekWord('super')) {
    pos += 5;
    skipAll();
    if (peek() === '(') {
      pos++;
      const args = parseArgs();
      expect(')');
      return { type: 'SuperCall', arguments: args, loc: startLoc };
    }
    if (peek() === '.') {
      pos++;
      const method = readIdent();
      if (!method) throw new Error(`js2pars: expected method name after 'super.' at line ${startLoc.line}`);
      skipAll();
      if (peek() !== '(') {
        throw new Error(`js2pars: super.${method} must be a method call (line ${startLoc.line})`);
      }
      pos++;
      const args = parseArgs();
      expect(')');
      return { type: 'SuperMethodCall', method, arguments: args, loc: startLoc };
    }
    throw new Error(`js2pars: bare 'super' not supported (line ${startLoc.line})`);
  }

  // `new C(args)` — constructor invocation. We lower to a regular Call
  // with a synthetic name `C__ctor`. The callee is required to be a
  // simple identifier in v0.7.
  if (peekWord('new')) {
    pos += 3;
    skipAll();
    const className = readIdent();
    if (!className) throw new Error(`js2pars: expected class name after 'new' at line ${startLoc.line}`);
    skipAll();
    let args = [];
    if (peek() === '(') {
      pos++;
      args = parseArgs();
      expect(')');
    }
    return { type: 'NewExpression', className, arguments: args, loc: startLoc };
  }

  // identifier — possibly a function call
  if (isIdStart(peek())) {
    const name = readIdent();
    skipAll();
    if (peek() === '(') {
      pos++;
      const args = parseArgs();
      expect(')');
      return { type: 'Call', callee: name, arguments: args, loc: startLoc };
    }
    return { type: 'Identifier', name, loc: startLoc };
  }

  throw new Error(`js2pars: unexpected '${peek()}' at line ${startLoc.line}`);
}

// ─── Main ──────────────────────────────────────────────────────────────────

const program = parseProgram();
process.stdout.write(JSON.stringify(program, null, 2) + '\n');
