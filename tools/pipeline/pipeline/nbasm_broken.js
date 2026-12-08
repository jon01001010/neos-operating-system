#!/usr/bin/env node
// nbasm.js — minimal NB source text → NB bytecode
// Handles: push, get, set, add, sub, mul, div, eq, ne, lt, gt,
//          eqz, if, else, end, return, call
// Not a full nbemit — just enough to compile our test function.

const fs = require('fs');
const src = fs.readFileSync(process.argv[2], 'utf8');

const OPCODES = {
  nop: 0, push: 1, pushf: 2, get: 3, set: 4, tee: 5, drop: 6, dup: 7,
  add: 10, sub: 11, mul: 12, div: 13, mod: 14,
  eq: 20, ne: 21, lt: 22, gt: 23, le: 24, ge: 25, eqz: 26,
  and: 30, or: 31, xor: 32, shl: 33, shr: 34,
  load: 40, store: 41, load8: 42, store8: 43,
  if: 50, else: 51, end: 52, block: 53, loop: 54,
  branch: 55, jump: 56, call: 57, return: 58,
  // Floating-point (f32) ops
  fadd: 60, fsub: 61, fmul: 62, fdiv: 63, fneg: 64,
  i2f: 65, f2i: 66,
  fload: 67, fstore: 68,
  feq: 70, fne: 71, flt: 72, fgt: 73, fle: 74, fge: 75,
};

// Pass 1: collect functions, parameter/local lists per function
const lines = src.split('\n');
const funcs = []; // { name, params: [], locals: [], body: [[op, arg?], ...], returns: bool }
let cur = null;
const constants = {};

// Pre-pass: scan the raw source for `// extern <ret> name(<types>)` lines.
// These declare cross-module / host call signatures that nb2arm needs to
// know about. Match the pars2nb v0.6 style; tolerate whitespace.
const externs = {};
{
  const externRe = /^\s*\/\/\s*extern\s+(\w+)\s+(\w+)\s*\(([^)]*)\)\s*$/;
  for (const raw of lines) {
    const m = externRe.exec(raw);
    if (!m) continue;
    const ret = m[1];
    const name = m[2];
    const paramsStr = m[3].trim();
    const paramTypes = paramsStr ? paramsStr.split(/\s*,\s*/) : [];
    externs[name] = {
      paramCount: paramTypes.length,
      paramTypes,
      returns: ret !== 'void',
      returnType: ret === 'void' ? 'void' : ret,
    };
  }
}

for (let raw of lines) {
  let line = raw.split('//')[0].trim();
  if (!line) continue;

  const tokens = line.split(/\s+/);

  if (tokens[0] === 'const') {
    constants[tokens[1]] = parseInt(tokens[2]);
    continue;
  }

  if (tokens[0] === 'export' && tokens[1] === 'func') {
    // `export func name -> <retType>`
    const retTy = tokens[3] === '->' ? (tokens[4] || 'i32') : null;
    cur = { name: tokens[2], params: [], paramTypes: [], locals: [], localTypes: [],
            body: [], returns: tokens[3] === '->', returnType: retTy };
    funcs.push(cur);
    continue;
  }
  if (tokens[0] === 'func') {
    const retTy = tokens[2] === '->' ? (tokens[3] || 'i32') : null;
    cur = { name: tokens[1], params: [], paramTypes: [], locals: [], localTypes: [],
            body: [], returns: tokens[2] === '->', returnType: retTy };
    funcs.push(cur);
    continue;
  }

  if (!cur) continue;

  if (tokens[0] === 'param') {
    cur.params.push(tokens[1]);
    cur.paramTypes.push(tokens[2] || 'i32');
    continue;
  }
  if (tokens[0] === 'local') {
    cur.locals.push(tokens[1]);
    cur.localTypes.push(tokens[2] || 'i32');
    continue;
  }

  // Opcodes
  const op = tokens[0];
  if (!(op in OPCODES)) {
    if (op === 'end' || op === 'export' || op === 'param' || op === 'local') continue;
    throw new Error(`unknown op: ${op} in line: ${line}`);
  }

  let arg = null;
  if (tokens.length > 1) {
    const t = tokens[1];
    if (op === 'pushf' && /^-?\d+(\.\d*)?([eE][-+]?\d+)?$/.test(t)) {
      // Reinterpret the float as its IEEE-754 f32 bit pattern, which
      // rides in the same 4-byte arg slot as `push <int>`. nb2arm reads
      // it back with the same trick.
      const f32 = new Float32Array(1);
      f32[0] = parseFloat(t);
      arg = new Int32Array(f32.buffer)[0];
    } else if (/^-?\d+$/.test(t) || /^0x[0-9a-fA-F]+$/.test(t)) {
      arg = parseInt(t);
    } else if (t in constants) {
      arg = constants[t];
    } else if (op === 'call') {
      // function name, resolve in pass 2
      arg = t;
    } else {
      // variable name — resolve to index
      const allVars = [...cur.params, ...cur.locals];
      const idx = allVars.indexOf(t);
      if (idx < 0) throw new Error(`unknown variable: ${t}`);
      arg = idx;
    }
  }
  cur.body.push([op, arg]);
}

// Pass 2: emit bytecode per function
function emitFunc(fn) {
  const bytes = [];
  const callSites = []; // [{ byteOffset, targetName }]
  function emit(b) { bytes.push(b & 0xFF); }
  function emitU32(v) { emit(v); emit(v >>> 8); emit(v >>> 16); emit(v >>> 24); }

  for (const [op, arg] of fn.body) {
    emit(OPCODES[op]);
    // opcodes that take a 4-byte LE arg
    if (['push', 'pushf', 'get', 'set', 'tee', 'branch', 'jump'].includes(op)) {
      emitU32(arg | 0);
    } else if (op === 'call') {
      // Record where the call is; emit 0 as placeholder, resolved later
      callSites.push({ byteOffset: bytes.length, targetName: arg });
      emitU32(0);
    }
  }
  return { bytecode: Buffer.from(bytes), callSites };
}

// Write module: { name, params_count, locals_count, bytecode } per function
const out = {};
for (const fn of funcs) {
  const { bytecode, callSites } = emitFunc(fn);
  out[fn.name] = {
    name: fn.name,
    paramCount: fn.params.length,
    localCount: fn.locals.length,
    returns: fn.returns,
    returnType: fn.returnType,
    paramTypes: fn.paramTypes,
    localTypes: fn.localTypes,
    bytecode: bytecode.toString('hex'),
    callSites: callSites,
  };
}

// Externs are emitted under a reserved key. nb2arm picks them up to
// resolve cross-module call targets without having to load the called
// module's source. Using a `__externs__` key keeps the per-function
// shape unchanged; nb2arm filters this out when iterating.
if (Object.keys(externs).length > 0) {
  out['__externs__'] = externs;
}

console.log(JSON.stringify(out, null, 2));
