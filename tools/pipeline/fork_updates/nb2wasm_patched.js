#!/usr/bin/env node
//
// nb2wasm.js — translate an NB source module into a Wasm binary module.
//
// Usage:
//   node nb2wasm.js input.nb > output.wasm
//   node nb2wasm.js input.nb output.wasm
//
// The mapping is specified in NB-WASM-MAPPING.md. The translation is
// nearly 1:1 — NB opcodes correspond directly to Wasm instructions,
// with one composite (`dup` → `local.tee; local.get` via scratch).
//
// Cas9 annotations from the NB source are preserved verbatim in a
// custom section named "cas9", structured by function and instruction
// offset. Module headers (name, version, public, etc.) are preserved
// in a custom section named "neos-manifest".
//
// What this preserves:
//   - Function signatures (params, return type)
//   - Locals (with their original indices)
//   - All control flow (if/else/end, block/loop, br/br_if)
//   - All arithmetic, comparison, bitwise, memory ops
//   - Cas9 annotations (every @-line is captured)
//   - Module manifest header
//
// What this assumes:
//   - The input is well-formed NB (passes nbasm.js)
//   - No i64/f64 or v128 (v0.1 of the mapping spec)

'use strict';
const fs = require('fs');

// ──────────────────────────────────────────────────────────────────────
// LEB128 encoding
// ──────────────────────────────────────────────────────────────────────

function lebU(n) {
  const out = [];
  let v = n >>> 0;
  do {
    let b = v & 0x7F;
    v >>>= 7;
    if (v !== 0) b |= 0x80;
    out.push(b);
  } while (v !== 0);
  return out;
}

function lebS(n) {
  const out = [];
  let more = true;
  let v = n | 0;
  while (more) {
    const b = v & 0x7F;
    // arithmetic shift right to preserve sign
    v >>= 7;
    const sign = (b & 0x40) !== 0;
    if ((v === 0 && !sign) || (v === -1 && sign)) {
      more = false;
      out.push(b);
    } else {
      out.push(b | 0x80);
    }
  }
  return out;
}

function f32Bytes(value) {
  const buf = Buffer.alloc(4);
  buf.writeFloatLE(value, 0);
  return Array.from(buf);
}

function bytes(s) {
  return Array.from(Buffer.from(s, 'utf8'));
}

function lenPrefixed(bs) {
  return [...lebU(bs.length), ...bs];
}

// ──────────────────────────────────────────────────────────────────────
// Parsing NB source — mirrors nbasm.js but keeps location info
// ──────────────────────────────────────────────────────────────────────

const NB_OPCODES = {
  nop: 0, push: 1, pushf: 2, get: 3, set: 4, tee: 5, drop: 6, dup: 7,
  add: 10, sub: 11, mul: 12, div: 13, mod: 14,
  eq: 20, ne: 21, lt: 22, gt: 23, le: 24, ge: 25, eqz: 26,
  and: 30, or: 31, xor: 32, shl: 33, shr: 34, shr_u: 35,
  load: 40, store: 41, load8: 42, store8: 43,
  if: 50, else: 51, end: 52, block: 53, loop: 54,
  branch: 55, jump: 56, call: 57, return: 58,
  fadd: 60, fsub: 61, fmul: 62, fdiv: 63, fneg: 64,
  i2f: 65, f2i: 66,
  fload: 67, fstore: 68,
  feq: 70, fne: 71, flt: 72, fgt: 73, fle: 74, fge: 75,
  fsqrt: 76, fabs: 77,
  global_get: 80, global_set: 81,
};

const OPS_WITH_ARG = new Set(['push','pushf','get','set','tee','branch','jump','call','global_get','global_set']);

// Net stack effect [pops, pushes] for each op. Block-structured ops
// (if/else/end/block/loop) and call/return are handled specially by the
// simulator since their effect depends on context (signatures / block
// types). Branch/jump don't change the static stack here either.
const STACK_EFFECT = {
  nop:[0,0], push:[0,1], pushf:[0,1],
  get:[0,1], set:[1,0], tee:[1,1], drop:[1,0], dup:[1,2],
  add:[2,1], sub:[2,1], mul:[2,1], div:[2,1], mod:[2,1],
  eq:[2,1], ne:[2,1], lt:[2,1], gt:[2,1], le:[2,1], ge:[2,1], eqz:[1,1],
  and:[2,1], or:[2,1], xor:[2,1], shl:[2,1], shr:[2,1], shr_u:[2,1],
  load:[1,1], store:[2,0], load8:[1,1], store8:[2,0],
  fadd:[2,1], fsub:[2,1], fmul:[2,1], fdiv:[2,1], fneg:[1,1],
  i2f:[1,1], f2i:[1,1], fload:[1,1], fstore:[2,0],
  feq:[2,1], fne:[2,1], flt:[2,1], fgt:[2,1], fle:[2,1], fge:[2,1],
  fsqrt:[1,1], fabs:[1,1],
  global_get:[0,1], global_set:[1,0],
};

function parseNB(src) {
  const lines = src.split('\n');
  const constants = {};
  const externs = [];
  const moduleMeta = {};
  const funcs = [];
  const globals = [];  // [{ name, init }] — i32 mutable globals
  // Cas9 annotations attach to the *next* opcode in the same function
  // (header annotations attach to the module). Track pending lines:
  const pendingCas9 = [];
  const moduleCas9 = [];

  // Pre-pass: externs + module headers
  const externRe = /^\s*\/\/\s*extern\s+(\w+)\s+(\w+)\s*\(([^)]*)\)\s*$/;
  const headerKeys = new Set(['name','version','category','description','init','tick','set_pos','set_size','requires','public','memory','app-type','app-shortcut','app-size','host']);
  for (const raw of lines) {
    const me = externRe.exec(raw);
    if (me) {
      const ret = me[1];
      const name = me[2];
      const ps = me[3].trim();
      const paramTypes = ps ? ps.split(/\s*,\s*/) : [];
      // If the name is already declared, keep the first signature. Modules
      // occasionally repeat an extern with a conflicting signature (a
      // copy-paste authoring artifact); deduping by first occurrence
      // matches how most assemblers handle redeclarations.
      if (!externs.some(e => e.name === name)) {
        externs.push({ name, ret, paramTypes });
      }
      continue;
    }
    const mh = /^\s*\/\/\s*([\w\-]+)\s*:\s*(.+?)\s*$/.exec(raw);
    if (mh && headerKeys.has(mh[1])) {
      moduleMeta[mh[1]] = mh[2];
    }
  }

  let cur = null;
  for (const raw of lines) {
    // Cas9: any comment line starting with "// @"
    const cas9Match = /^\s*\/\/\s*(@\S+)(?:\s+(.*))?$/.exec(raw);
    if (cas9Match) {
      const flag = cas9Match[1];
      const detail = (cas9Match[2] || '').trim();
      if (cur) {
        pendingCas9.push({ flag, detail });
      } else {
        moduleCas9.push({ flag, detail });
      }
      continue;
    }

    let line = raw.split('//')[0].trim();
    if (!line) continue;
    const tokens = line.split(/\s+/);

    if (tokens[0] === 'const') {
      constants[tokens[1]] = parseInt(tokens[2]);
      continue;
    }
    if (tokens[0] === 'global') {
      // Module-level mutable i32 global: `global <name> <init>`.
      // Modules sometimes place these between functions, so we accept
      // them regardless of whether `cur` is set — the function-scope
      // ops are `global_get` / `global_set`, never bare `global`.
      const name = tokens[1];
      const initRaw = tokens[2];
      const init = initRaw === undefined ? 0 : parseInt(initRaw);
      globals.push({ name, init });
      // A `global` declaration ends any in-progress function block.
      cur = null;
      continue;
    }
    if (tokens[0] === 'export' && tokens[1] === 'func') {
      const retTy = tokens[3] === '->' ? (tokens[4] || 'i32') : null;
      cur = { name: tokens[2], exported: true,
              params: [], paramTypes: [], locals: [], localTypes: [],
              body: [], returns: tokens[3] === '->', returnType: retTy };
      funcs.push(cur);
      continue;
    }
    if (tokens[0] === 'func') {
      const retTy = tokens[2] === '->' ? (tokens[3] || 'i32') : null;
      cur = { name: tokens[1], exported: false,
              params: [], paramTypes: [], locals: [], localTypes: [],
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
    if (tokens[0] === 'end' && !cur.body.length) {
      // empty function — end opcode handled below
    }

    // Walk tokens left-to-right. Multiple opcodes can share a line
    // (e.g. `if return end` for an early-exit pattern). Each opcode
    // consumes the next token as its argument if it's in OPS_WITH_ARG.
    let ti = 0;
    let firstOpOnLine = true;
    while (ti < tokens.length) {
      const op = tokens[ti++];
      if (!(op in NB_OPCODES)) {
        throw new Error(`unknown op ${op} in function ${cur.name}`);
      }
      let arg = null;
      if (OPS_WITH_ARG.has(op)) {
        const a = tokens[ti++];
        if (a === undefined) {
          throw new Error(`opcode ${op} needs arg in ${cur.name}`);
        }
        arg = a;
      }
      // Cas9 annotations attach to the next opcode — i.e., the first
      // op on this line. Subsequent ops on the same line get none.
      const cas9 = firstOpOnLine ? pendingCas9.splice(0) : [];
      firstOpOnLine = false;
      cur.body.push({ op, arg, cas9 });
    }
  }

  return { constants, externs, moduleMeta, funcs, moduleCas9, globals };
}

// Resolve a literal argument string to a number (may be a const name)
function resolveLit(s, constants) {
  if (s in constants) return constants[s];
  if (/^-?0x[0-9a-fA-F]+$/.test(s)) return parseInt(s, 16);
  if (/^-?\d+$/.test(s)) return parseInt(s, 10);
  if (/^-?[0-9]+(\.[0-9]+)?([eE][-+]?\d+)?[fF]?$/.test(s)) {
    return parseFloat(s);
  }
  throw new Error(`cannot resolve literal: ${s}`);
}

// ──────────────────────────────────────────────────────────────────────
// Wasm code emission
// ──────────────────────────────────────────────────────────────────────

// Wasm opcode hex for each NB op (composite ops handled separately)
const WASM_OP = {
  nop:    0x01,
  drop:   0x1A,
  get:    0x20, set:    0x21, tee:    0x22,
  push:   0x41,                                 // i32.const
  pushf:  0x43,                                 // f32.const
  add:    0x6A, sub:    0x6B, mul:    0x6C,
  div:    0x6D, mod:    0x6F,
  eq:     0x46, ne:     0x47,
  lt:     0x48, gt:     0x4A, le:     0x4C, ge: 0x4E,
  eqz:    0x45,
  and:    0x71, or:     0x72, xor:    0x73,
  shl:    0x74, shr:    0x75,                   // shr_s
  shr_u:  0x76,                                 // i32.shr_u
  load:   0x28, store:  0x36,                   // i32.load/store
  load8:  0x2D, store8: 0x3A,                   // i32.load8_u / store8
  if:     0x04, else:   0x05, end:    0x0B,
  block:  0x02, loop:   0x03,
  branch: 0x0D, jump:   0x0C, call:   0x10,
  return: 0x0F,
  global_get: 0x23, global_set: 0x24,
  fadd:   0x92, fsub:   0x93, fmul:   0x94, fdiv: 0x95,
  fneg:   0x8C,
  fsqrt:  0x91,                                 // f32.sqrt
  fabs:   0x8B,                                 // f32.abs
  i2f:    0xB2, f2i:    0xA8,
  fload:  0x2A, fstore: 0x38,
  feq:    0x5B, fne:    0x5C, flt: 0x5D, fgt: 0x5E, fle: 0x5F, fge: 0x60,
};

// Build the Wasm function body for one NB function.
// Returns { bytes, locals_decl, cas9 } where:
//   bytes = the code body up to and including the terminating 'end' (0x0B)
//   locals_decl = compressed (count, type) pairs for the locals section
//   cas9 = [{ offset, flag, detail }] capturing every annotation
function emitFunctionBody(fn, callSiteResolver, globalResolver) {
  const out = [];
  const cas9 = [];

  // Compute scratch local index for `dup` (appended to locals)
  // Plus separate scratch for f32 if needed. We'll always reserve
  // one i32 scratch at the end.
  const scratchIndex = fn.params.length + fn.locals.length;
  let usedDup = false;

  for (const ins of fn.body) {
    const instOffset = out.length;
    for (const c of ins.cas9) {
      cas9.push({ offset: instOffset, flag: c.flag, detail: c.detail });
    }
    emitInstruction(ins, fn, scratchIndex, out);
    if (ins.op === 'dup') usedDup = true;
  }

  // NB source includes the final `end` opcode that closes the function;
  // it maps to Wasm 0x0B which also closes the function body. Don't
  // double-emit.

  // Decide locals declaration. Wasm locals are run-length encoded
  // by type: vec of (count, valtype). We emit:
  //   For each local in fn.locals: 1 instance of its type
  //   Plus scratch i32 if dup was used
  const localsDecl = [];
  for (let i = 0; i < fn.locals.length; i++) {
    const ty = fn.localTypes[i];
    localsDecl.push({ count: 1, type: ty === 'f32' ? 0x7D : 0x7F });
  }
  if (usedDup) {
    localsDecl.push({ count: 1, type: 0x7F });
  }

  // Run-length compress adjacent same-type entries
  const compressed = [];
  for (const d of localsDecl) {
    if (compressed.length && compressed[compressed.length-1].type === d.type) {
      compressed[compressed.length-1].count += d.count;
    } else {
      compressed.push({ count: d.count, type: d.type });
    }
  }

  return { bytes: out, locals: compressed, cas9 };

  // ───── inner emitter ─────
  function emitInstruction(ins, fn, scratchIndex, out) {
    const { op, arg } = ins;
    if (op === 'dup') {
      // local.tee SCRATCH ; local.get SCRATCH
      out.push(0x22); out.push(...lebU(scratchIndex));
      out.push(0x20); out.push(...lebU(scratchIndex));
      return;
    }

    const opcode = WASM_OP[op];
    if (opcode === undefined) {
      throw new Error(`no wasm mapping for op ${op}`);
    }
    out.push(opcode);

    if (op === 'push') {
      // i32.const — signed LEB128
      const v = resolveLitOrSym(arg);
      out.push(...lebS(v | 0));
    } else if (op === 'pushf') {
      // f32.const — raw 4 LE bytes
      const v = resolveLitOrSym(arg);
      out.push(...f32Bytes(typeof v === 'number' ? v : parseFloat(v)));
    } else if (op === 'get' || op === 'set' || op === 'tee') {
      // local index
      const idx = resolveLocal(arg, fn);
      out.push(...lebU(idx));
    } else if (op === 'branch' || op === 'jump') {
      // depth
      const d = resolveLitOrSym(arg);
      out.push(...lebU(d | 0));
    } else if (op === 'call') {
      // function index — name → index via callSiteResolver
      const idx = callSiteResolver(arg);
      out.push(...lebU(idx));
    } else if (op === 'global_get' || op === 'global_set') {
      // global index — name → index via globalResolver
      const idx = globalResolver(arg);
      out.push(...lebU(idx));
    } else if (op === 'if' || op === 'block' || op === 'loop') {
      // blocktype: 0x40 = empty (no result)
      out.push(0x40);
    } else if (op === 'load' || op === 'store' || op === 'fload' || op === 'fstore') {
      // memarg: align (u32), offset (u32). NB always offset=0.
      // align: 2 for i32/f32 (2^2 = 4 bytes), 0 for byte ops
      out.push(...lebU(2));
      out.push(...lebU(0));
    } else if (op === 'load8' || op === 'store8') {
      out.push(...lebU(0));
      out.push(...lebU(0));
    }
    // Other opcodes have no arg.
  }

  function resolveLitOrSym(s) {
    if (typeof s === 'number') return s;
    // constants are resolved by the caller; we received the string
    return resolveLit(s, ARGS_CONSTANTS);
  }
  function resolveLocal(s, fn) {
    // Param or local lookup; otherwise treat as integer literal
    const allNames = [...fn.params, ...fn.locals];
    const idx = allNames.indexOf(s);
    if (idx !== -1) return idx;
    return resolveLit(s, ARGS_CONSTANTS);
  }
}

// Mutable shared constants table during emission. Set before
// emitFunctionBody is called for each function.
let ARGS_CONSTANTS = {};

// ──────────────────────────────────────────────────────────────────────
// Section assembly
// ──────────────────────────────────────────────────────────────────────

// Build the Type section: one type per unique signature, indexed.
function buildTypes(funcs, externs) {
  // Helper: signature key
  const sigKey = (paramTypes, retType) =>
    paramTypes.map(t => t).join(',') + '->' + (retType || 'void');

  const types = []; // [{paramTypes, retType}]
  const typeIndex = new Map();

  function addSig(paramTypes, retType) {
    const k = sigKey(paramTypes, retType);
    if (typeIndex.has(k)) return typeIndex.get(k);
    const idx = types.length;
    types.push({ paramTypes, retType });
    typeIndex.set(k, idx);
    return idx;
  }

  // Imports: each extern needs a type
  for (const ex of externs) {
    addSig(ex.paramTypes, ex.ret === 'void' ? null : ex.ret);
  }

  // Defined functions
  for (const fn of funcs) {
    addSig(fn.paramTypes, fn.returns ? fn.returnType : null);
  }

  // Encode the section
  const body = [];
  body.push(...lebU(types.length));
  for (const t of types) {
    body.push(0x60);  // func type
    body.push(...lebU(t.paramTypes.length));
    for (const pt of t.paramTypes) {
      body.push(pt === 'f32' ? 0x7D : 0x7F);  // i32 = 0x7F, f32 = 0x7D
    }
    if (t.retType) {
      body.push(...lebU(1));
      body.push(t.retType === 'f32' ? 0x7D : 0x7F);
    } else {
      body.push(...lebU(0));
    }
  }
  return { sectionId: 1, body, typeIndex, addSig, sigKey };
}

function buildImports(externs, typeIndex) {
  const body = [];
  body.push(...lebU(externs.length));
  for (const ex of externs) {
    const k = (ex.paramTypes.join(',')) + '->' + (ex.ret === 'void' ? 'void' : ex.ret);
    const tidx = typeIndex.get(k);
    body.push(...lenPrefixed(bytes("env")));
    body.push(...lenPrefixed(bytes(ex.name)));
    body.push(0x00);  // kind = function
    body.push(...lebU(tidx));
  }
  return { sectionId: 2, body };
}

function buildFunctionSection(funcs, typeIndex) {
  const body = [];
  body.push(...lebU(funcs.length));
  for (const fn of funcs) {
    const k = fn.paramTypes.join(',') + '->' + (fn.returns ? fn.returnType : 'void');
    const tidx = typeIndex.get(k);
    body.push(...lebU(tidx));
  }
  return { sectionId: 3, body };
}

function buildMemorySection(memoryTier) {
  // Tier → pages. All current tiers fit in 1 page (64 KiB)
  const pages = Math.max(1, memoryTier || 1);
  const body = [];
  body.push(...lebU(1));      // one memory
  body.push(0x01);            // flags: has max
  body.push(...lebU(pages));  // min
  body.push(...lebU(pages));  // max
  return { sectionId: 5, body };
}

function buildGlobalSection(globals) {
  // Wasm Global section (id 6). Each entry:
  //   valtype (0x7F=i32) | mutability (0x01=mut) | init expr (i32.const N, end)
  // NB only declares mutable i32 globals with integer initializers.
  const body = [];
  body.push(...lebU(globals.length));
  for (const g of globals) {
    body.push(0x7F);                       // i32
    body.push(0x01);                       // mutable
    body.push(0x41);                       // i32.const
    body.push(...lebS(g.init | 0));        // init value
    body.push(0x0B);                       // end (closes init expr)
  }
  return { sectionId: 6, body };
}

function buildExports(funcs, externs, memoryExportName) {
  // Exports: every exported NB function, plus the memory
  const exports = [];
  const importCount = externs.length;
  for (let i = 0; i < funcs.length; i++) {
    if (funcs[i].exported) {
      exports.push({ name: funcs[i].name, kind: 0x00, index: importCount + i });
    }
  }
  if (memoryExportName) {
    exports.push({ name: memoryExportName, kind: 0x02, index: 0 });
  }
  const body = [];
  body.push(...lebU(exports.length));
  for (const e of exports) {
    body.push(...lenPrefixed(bytes(e.name)));
    body.push(e.kind);
    body.push(...lebU(e.index));
  }
  return { sectionId: 7, body };
}

function buildCode(funcs, callSiteResolver, globalResolver) {
  // Each function body: vec(locals) + code + 0x0B
  const allCas9 = [];  // [{ funcIndex, offset, flag, detail }]
  const body = [];
  body.push(...lebU(funcs.length));

  for (let fi = 0; fi < funcs.length; fi++) {
    const fn = funcs[fi];
    const { bytes: codeBytes, locals, cas9 } = emitFunctionBody(fn, callSiteResolver, globalResolver);

    for (const c of cas9) {
      allCas9.push({ funcIndex: fi, offset: c.offset, flag: c.flag, detail: c.detail });
    }

    // Build the function body section: vec of locals + code
    const fnBody = [];
    fnBody.push(...lebU(locals.length));
    for (const l of locals) {
      fnBody.push(...lebU(l.count));
      fnBody.push(l.type);
    }
    fnBody.push(...codeBytes);

    body.push(...lebU(fnBody.length));
    body.push(...fnBody);
  }

  return { sectionId: 10, body, cas9: allCas9 };
}

function buildCas9Section(allCas9, moduleCas9) {
  // Build the flag-name dedup table
  const flagIndex = new Map();
  const flagTable = [];
  function getFlag(name) {
    if (flagIndex.has(name)) return flagIndex.get(name);
    const idx = flagTable.length;
    flagTable.push(name);
    flagIndex.set(name, idx);
    return idx;
  }
  for (const c of allCas9) getFlag(c.flag);
  for (const c of moduleCas9) getFlag(c.flag);

  // Group per-function annotations
  const byFunc = new Map();
  for (const c of allCas9) {
    if (!byFunc.has(c.funcIndex)) byFunc.set(c.funcIndex, []);
    byFunc.get(c.funcIndex).push(c);
  }

  // Build payload
  const payload = [];
  payload.push(...lebU(1));                       // cas9_version
  payload.push(...lebU(flagTable.length));
  for (const f of flagTable) {
    payload.push(...lenPrefixed(bytes(f)));
  }
  payload.push(...lebU(byFunc.size));
  for (const [fi, anns] of byFunc) {
    payload.push(...lebU(fi));
    payload.push(...lebU(anns.length));
    for (const a of anns) {
      payload.push(...lebU(a.offset));
      payload.push(...lebU(flagIndex.get(a.flag)));
      payload.push(...lenPrefixed(bytes(a.detail || '')));
    }
  }
  payload.push(...lebU(moduleCas9.length));
  for (const m of moduleCas9) {
    payload.push(...lebU(flagIndex.get(m.flag)));
    payload.push(...lenPrefixed(bytes(m.detail || '')));
  }

  // Custom section: 0x00 + size + name "cas9" + payload
  const sectionData = [];
  sectionData.push(...lenPrefixed(bytes("cas9")));
  sectionData.push(...payload);
  return { sectionId: 0, body: sectionData };
}

function buildManifestSection(moduleMeta, externs) {
  const payload = [];
  payload.push(...lebU(1));   // abi version 1

  payload.push(...lenPrefixed(bytes(moduleMeta.name || '')));

  // version as text — keep simple
  const ver = moduleMeta.version || '0';
  payload.push(...lenPrefixed(bytes(String(ver))));

  payload.push(...lenPrefixed(bytes(moduleMeta.category || '')));
  payload.push(...lenPrefixed(bytes(moduleMeta.description || '')));

  // public
  const pubs = (moduleMeta.public || '').trim().split(/\s+/).filter(Boolean);
  payload.push(...lebU(pubs.length));
  for (const p of pubs) payload.push(...lenPrefixed(bytes(p)));

  // requires
  const reqs = (moduleMeta.requires || '').trim().split(/\s+/).filter(Boolean);
  payload.push(...lebU(reqs.length));
  for (const r of reqs) payload.push(...lenPrefixed(bytes(r)));

  // init
  payload.push(...lenPrefixed(bytes(moduleMeta.init || '')));

  // memory tier
  payload.push(...lebU(parseInt(moduleMeta.memory || '1')));

  // host (free-form string for now)
  payload.push(...lenPrefixed(bytes(moduleMeta.host || '')));

  // import list — for round-trip preservation, write each extern's
  // ret type + param types
  payload.push(...lebU(externs.length));
  for (const ex of externs) {
    payload.push(...lenPrefixed(bytes(ex.name)));
    payload.push(...lenPrefixed(bytes(ex.ret)));
    payload.push(...lebU(ex.paramTypes.length));
    for (const pt of ex.paramTypes) payload.push(...lenPrefixed(bytes(pt)));
  }

  const sectionData = [];
  sectionData.push(...lenPrefixed(bytes("neos-manifest")));
  sectionData.push(...payload);
  return { sectionId: 0, body: sectionData };
}

// ──────────────────────────────────────────────────────────────────────
// Stack-shape rewriter — inserts `drop` instructions
// ──────────────────────────────────────────────────────────────────────
//
// NB's stack tracking is per-function (a single global stack across the
// whole function body); Wasm's is per-block (each block / loop / if
// opens a fresh local stack at entry depth, and must close with exactly
// its declared result arity).
//
// Most cross-language code translates 1:1 without trouble. But two NB
// patterns leak unbalanced stack into Wasm:
//
//   - A void function that calls an i32-returning function and ignores
//     the result. NB lets the value sit; Wasm rejects the function-end
//     fall-through with "expected 0 elements on the stack".
//
//   - A block / loop / if that produces values its enclosing code never
//     consumes. Wasm rejects the block-end (since we emit empty
//     blocktype) for the same reason.
//
// The rewriter simulates abstract stack depth across the function body,
// records the depth at each block's entry, and at each block-`end`
// inserts enough `drop` instructions to bring the block's local stack
// back to its entry depth. At function end, drops bring the stack down
// to the declared return arity.
//
// We do NOT yet handle the inverse case (block reaching for an outer
// stack value) — that's Option A / B from STATUS.md, separate work.
function rewriteWithDrops(fn, callSignature) {
  const out = [];
  let depth = 0;
  const blockStack = [];   // entryDepth at each open block / loop / if
  const wantReturn = fn.returns ? 1 : 0;

  for (let i = 0; i < fn.body.length; i++) {
    const ins = fn.body[i];
    const op = ins.op;

    if (op === 'block' || op === 'loop') {
      blockStack.push({ entryDepth: depth, kind: op });
      out.push(ins);
      continue;
    }
    if (op === 'if') {
      // `if` pops the condition first
      depth -= 1;
      blockStack.push({ entryDepth: depth, kind: 'if' });
      out.push(ins);
      continue;
    }
    if (op === 'else') {
      // Close the if-branch's surplus down to entry depth, then start
      // the else-branch at entry depth.
      const b = blockStack[blockStack.length - 1];
      while (depth > b.entryDepth) {
        out.push({ op: 'drop', arg: null, cas9: [] });
        depth -= 1;
      }
      out.push(ins);
      depth = b.entryDepth;
      continue;
    }
    if (op === 'end') {
      if (blockStack.length === 0) {
        // Function-end `end`. Drop surplus down to return arity.
        while (depth > wantReturn) {
          out.push({ op: 'drop', arg: null, cas9: [] });
          depth -= 1;
        }
        out.push(ins);
        // depth becomes irrelevant after function-end
        continue;
      }
      const b = blockStack.pop();
      // Drop surplus the block didn't consume.
      while (depth > b.entryDepth) {
        out.push({ op: 'drop', arg: null, cas9: [] });
        depth -= 1;
      }
      out.push(ins);
      depth = b.entryDepth;
      continue;
    }
    if (op === 'return') {
      // For our purposes the early-return resets the simulator: code
      // after a `return` until the next block boundary is unreachable
      // in Wasm anyway, so its depth tracking doesn't matter. Keep
      // depth at wantReturn for simplicity.
      out.push(ins);
      // Wasm marks subsequent code as unreachable; depth becomes
      // polymorphic. Reset to entry depth of the innermost enclosing
      // block (or 0 if none) so the simulator stays sane.
      depth = blockStack.length
        ? blockStack[blockStack.length - 1].entryDepth
        : 0;
      continue;
    }
    if (op === 'branch' || op === 'jump') {
      // Same reasoning as return: subsequent code is unreachable until
      // the next end/else.
      out.push(ins);
      depth = blockStack.length
        ? blockStack[blockStack.length - 1].entryDepth
        : 0;
      continue;
    }
    if (op === 'call') {
      const sig = callSignature(ins.arg);
      depth -= sig.pops;
      depth += sig.pushes;
      out.push(ins);
      continue;
    }
    const e = STACK_EFFECT[op];
    if (e) {
      depth -= e[0];
      depth += e[1];
    }
    out.push(ins);
  }

  return out;
}

// ──────────────────────────────────────────────────────────────────────

// ──────────────────────────────────────────────────────────────────────
// Main driver
// ──────────────────────────────────────────────────────────────────────

function nbToWasm(src) {
  const { constants, externs, moduleMeta, funcs, moduleCas9, globals } = parseNB(src);
  ARGS_CONSTANTS = constants;

  // Function index space: imports first (0..N-1), then defined functions
  // (N..N+M-1)
  const importCount = externs.length;
  const nameToIndex = new Map();
  for (let i = 0; i < externs.length; i++) nameToIndex.set(externs[i].name, i);
  for (let i = 0; i < funcs.length; i++) nameToIndex.set(funcs[i].name, importCount + i);

  function callSiteResolver(name) {
    if (!nameToIndex.has(name)) {
      throw new Error(`unresolved call: ${name}`);
    }
    return nameToIndex.get(name);
  }

  // Net stack effect for a call site: pops paramCount, pushes 1 if non-void
  function callSignature(name) {
    // Try imports first (they have explicit ret + paramTypes)
    for (const e of externs) {
      if (e.name === name) {
        return { pops: e.paramTypes.length, pushes: e.ret === 'void' ? 0 : 1 };
      }
    }
    for (const f of funcs) {
      if (f.name === name) {
        return { pops: f.params.length, pushes: f.returns ? 1 : 0 };
      }
    }
    throw new Error(`unresolved call signature: ${name}`);
  }

  // Global index space: defined globals 0..G-1 (no imported globals yet)
  const globalNameToIndex = new Map();
  for (let i = 0; i < globals.length; i++) globalNameToIndex.set(globals[i].name, i);
  function globalResolver(name) {
    // Accept numeric literals too (raw indices)
    if (/^\d+$/.test(name)) return parseInt(name, 10);
    if (!globalNameToIndex.has(name)) {
      throw new Error(`unresolved global: ${name}`);
    }
    return globalNameToIndex.get(name);
  }

  // Pass: rewrite each function body to insert `drop` instructions
  // where NB's looser stack discipline would leave Wasm dissatisfied.
  // This covers two cases:
  //   1. Void function with leftover stack values at end (e.g., calling
  //      a non-void function and ignoring the result).
  //   2. Block / loop / if that ends with stack items above its entry
  //      depth, when those items aren't consumed by the code after
  //      the block.
  // We do NOT yet handle cross-block stack reaches (Option A / B from
  // STATUS.md) — those modules still fail validation. Three modules
  // (ide, ide_inspect, wm) remain in that bucket.
  for (const fn of funcs) {
    fn.body = rewriteWithDrops(fn, callSignature);
  }

  // Build sections in order: Type(1) Import(2) Function(3) Memory(5) Global(6) Export(7) Code(10) Custom(0)
  const typeSec = buildTypes(funcs, externs);
  const importSec = buildImports(externs, typeSec.typeIndex);
  const funcSec = buildFunctionSection(funcs, typeSec.typeIndex);
  const memSec = buildMemorySection(parseInt(moduleMeta.memory || '1'));
  const globalSec = globals.length ? buildGlobalSection(globals) : null;
  const exportSec = buildExports(funcs, externs, "memory");
  const codeSec = buildCode(funcs, callSiteResolver, globalResolver);
  const cas9Sec = buildCas9Section(codeSec.cas9, moduleCas9);
  const manifestSec = buildManifestSection(moduleMeta, externs);

  // Assemble the binary
  const out = [];
  // Magic + version
  out.push(0x00, 0x61, 0x73, 0x6D);   // \0asm
  out.push(0x01, 0x00, 0x00, 0x00);   // version 1

  function emitSection(s) {
    out.push(s.sectionId);
    out.push(...lebU(s.body.length));
    out.push(...s.body);
  }

  emitSection(typeSec);
  emitSection(importSec);
  emitSection(funcSec);
  emitSection(memSec);
  if (globalSec) emitSection(globalSec);
  emitSection(exportSec);
  emitSection(codeSec);
  emitSection(cas9Sec);
  emitSection(manifestSec);

  return Buffer.from(out);
}

// CLI
if (require.main === module) {
  const args = process.argv.slice(2);
  if (args.length < 1) {
    console.error("usage: nb2wasm.js input.nb [output.wasm]");
    process.exit(1);
  }
  const inPath = args[0];
  const outPath = args[1];
  const src = fs.readFileSync(inPath, 'utf8');
  const wasm = nbToWasm(src);
  if (outPath) {
    fs.writeFileSync(outPath, wasm);
  } else {
    process.stdout.write(wasm);
  }
}

module.exports = { nbToWasm, parseNB };
