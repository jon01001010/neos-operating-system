#!/usr/bin/env node
//
// wasm2nb.js — translate a Wasm binary module back to NB source.
//
// Mirrors nb2wasm.js. Recognizes:
//   - Standard Wasm 1.0 instructions in the NB-mapping table
//   - The `local.tee N; local.get N` pattern (where N is the highest
//     i32 local in the function) → folds back to `dup`
//   - The "cas9" custom section → re-emits @-annotations interleaved
//     with the instructions at their original positions
//   - The "neos-manifest" custom section → re-emits module headers
//
// Usage:
//   node wasm2nb.js input.wasm > output.nb
//   node wasm2nb.js input.wasm output.nb
//
// Round-trip guarantee: for any NB source M,
//   nb2wasm(M) = nb2wasm(wasm2nb(nb2wasm(M)))
// (the second-iteration Wasm output should be byte-identical to the first)

'use strict';
const fs = require('fs');

// ──────────────────────────────────────────────────────────────────────
// LEB128 decode
// ──────────────────────────────────────────────────────────────────────

function decodeU(buf, p) {
  let result = 0;
  let shift = 0;
  while (true) {
    const b = buf[p++];
    result |= (b & 0x7F) << shift;
    if ((b & 0x80) === 0) break;
    shift += 7;
  }
  return { value: result >>> 0, next: p };
}

function decodeS(buf, p) {
  let result = 0;
  let shift = 0;
  let b;
  while (true) {
    b = buf[p++];
    result |= (b & 0x7F) << shift;
    shift += 7;
    if ((b & 0x80) === 0) break;
  }
  // Sign-extend if the sign bit of the last byte is set
  if (shift < 32 && (b & 0x40) !== 0) {
    result |= (~0 << shift);
  }
  return { value: result | 0, next: p };
}

function readBytes(buf, p, n) {
  return { value: buf.slice(p, p + n), next: p + n };
}

function readString(buf, p) {
  const lenR = decodeU(buf, p);
  const { value: bs, next } = readBytes(buf, lenR.next, lenR.value);
  return { value: bs.toString('utf8'), next };
}

function readF32(buf, p) {
  return { value: buf.readFloatLE(p), next: p + 4 };
}

// ──────────────────────────────────────────────────────────────────────
// Wasm → NB opcode reverse table
// ──────────────────────────────────────────────────────────────────────

const REV_OP = {
  0x01: 'nop',
  0x1A: 'drop',
  0x20: 'get',
  0x21: 'set',
  0x22: 'tee',
  0x41: 'push',     // i32.const
  0x43: 'pushf',    // f32.const
  0x6A: 'add',
  0x6B: 'sub',
  0x6C: 'mul',
  0x6D: 'div',      // div_s
  0x6F: 'mod',      // rem_s
  0x46: 'eq',
  0x47: 'ne',
  0x48: 'lt',       // lt_s
  0x4A: 'gt',       // gt_s
  0x4C: 'le',       // le_s
  0x4E: 'ge',       // ge_s
  0x45: 'eqz',
  0x71: 'and',
  0x72: 'or',
  0x73: 'xor',
  0x74: 'shl',
  0x75: 'shr',      // shr_s
  0x76: 'shr_u',    // i32.shr_u
  0x28: 'load',     // i32.load
  0x36: 'store',    // i32.store
  0x2D: 'load8',    // i32.load8_u
  0x3A: 'store8',   // i32.store8
  0x04: 'if',
  0x05: 'else',
  0x0B: 'end',
  0x02: 'block',
  0x03: 'loop',
  0x0D: 'branch',   // br_if
  0x0C: 'jump',     // br
  0x10: 'call',
  0x0F: 'return',
  0x23: 'global_get',
  0x24: 'global_set',
  0x92: 'fadd',
  0x93: 'fsub',
  0x94: 'fmul',
  0x95: 'fdiv',
  0x8C: 'fneg',
  0x91: 'fsqrt',    // f32.sqrt
  0x8B: 'fabs',     // f32.abs
  0xB2: 'i2f',      // f32.convert_i32_s
  0xA8: 'f2i',      // i32.trunc_f32_s
  0x2A: 'fload',
  0x38: 'fstore',
  0x5B: 'feq',
  0x5C: 'fne',
  0x5D: 'flt',
  0x5E: 'fgt',
  0x5F: 'fle',
  0x60: 'fge',
};

// Ops that take an LEB128 unsigned arg
//   0x20 local.get, 0x21 local.set, 0x22 local.tee,
//   0x0D br_if, 0x0C br, 0x10 call,
//   0x23 global.get, 0x24 global.set
const REV_OPS_LEB_U = new Set([0x20, 0x21, 0x22, 0x0D, 0x0C, 0x10, 0x23, 0x24]);
// Ops that take an LEB128 signed arg (i32.const)
const REV_OPS_LEB_S = new Set([0x41]);
// Ops that take an f32 (4 bytes raw)
const REV_OPS_F32 = new Set([0x43]);
// Ops that take a memarg (align u32 + offset u32)
const REV_OPS_MEMARG = new Set([0x28, 0x36, 0x2D, 0x3A, 0x2A, 0x38]);
// Ops that take a blocktype (one byte 0x40 or a value type or a signed LEB128 type index)
const REV_OPS_BLOCKTYPE = new Set([0x02, 0x03, 0x04]);

// ──────────────────────────────────────────────────────────────────────
// Wasm parsing
// ──────────────────────────────────────────────────────────────────────

function parseWasm(buf) {
  // Magic + version
  if (buf[0] !== 0x00 || buf[1] !== 0x61 || buf[2] !== 0x73 || buf[3] !== 0x6D) {
    throw new Error('not a Wasm binary (magic mismatch)');
  }

  let p = 8;
  const types = [];        // [{ params: ['i32',...], results: ['i32'?] }]
  const imports = [];      // [{ module, name, kind, typeIndex }]
  const funcTypeIndexes = []; // [typeIndex] for each defined function (after imports)
  const exports = [];      // [{ name, kind, index }]
  const codes = [];        // [{ locals: [{count,type}], body: Buffer }]
  const globals = [];      // [{ valtype, mut, init }] — from Wasm Global section
  const customSections = {}; // name → Buffer payload
  let memory = null;

  while (p < buf.length) {
    const id = buf[p++];
    const sizeR = decodeU(buf, p);
    p = sizeR.next;
    const sectionEnd = p + sizeR.value;

    if (id === 0) {
      // custom
      const nameR = readString(buf, p);
      const payload = buf.slice(nameR.next, sectionEnd);
      customSections[nameR.value] = payload;
    } else if (id === 1) {
      // type
      const countR = decodeU(buf, p); p = countR.next;
      for (let i = 0; i < countR.value; i++) {
        if (buf[p++] !== 0x60) throw new Error('expected func type');
        const npR = decodeU(buf, p); p = npR.next;
        const params = [];
        for (let j = 0; j < npR.value; j++) {
          params.push(buf[p] === 0x7D ? 'f32' : 'i32');
          p++;
        }
        const nrR = decodeU(buf, p); p = nrR.next;
        const results = [];
        for (let j = 0; j < nrR.value; j++) {
          results.push(buf[p] === 0x7D ? 'f32' : 'i32');
          p++;
        }
        types.push({ params, results });
      }
    } else if (id === 2) {
      // import
      const countR = decodeU(buf, p); p = countR.next;
      for (let i = 0; i < countR.value; i++) {
        const modR = readString(buf, p); p = modR.next;
        const nameR = readString(buf, p); p = nameR.next;
        const kind = buf[p++];
        if (kind === 0) {
          const tiR = decodeU(buf, p); p = tiR.next;
          imports.push({ module: modR.value, name: nameR.value, kind, typeIndex: tiR.value });
        } else {
          // skip memory/table/global imports
          if (kind === 1) { // table: elem_type limits
            p++;
            const flagsR = decodeU(buf, p); p = flagsR.next;
            const minR = decodeU(buf, p); p = minR.next;
            if (flagsR.value & 1) { const maxR = decodeU(buf, p); p = maxR.next; }
          } else if (kind === 2) { // memory: limits
            const flagsR = decodeU(buf, p); p = flagsR.next;
            const minR = decodeU(buf, p); p = minR.next;
            if (flagsR.value & 1) { const maxR = decodeU(buf, p); p = maxR.next; }
          } else if (kind === 3) { // global: type + mut
            p++; p++;
          }
        }
      }
    } else if (id === 3) {
      // function (each entry is type index)
      const countR = decodeU(buf, p); p = countR.next;
      for (let i = 0; i < countR.value; i++) {
        const tiR = decodeU(buf, p); p = tiR.next;
        funcTypeIndexes.push(tiR.value);
      }
    } else if (id === 5) {
      // memory
      const countR = decodeU(buf, p); p = countR.next;
      for (let i = 0; i < countR.value; i++) {
        const flagsR = decodeU(buf, p); p = flagsR.next;
        const minR = decodeU(buf, p); p = minR.next;
        let max = null;
        if (flagsR.value & 1) { const maxR = decodeU(buf, p); p = maxR.next; max = maxR.value; }
        memory = { min: minR.value, max };
      }
    } else if (id === 6) {
      // global
      // Each entry: valtype (i32=0x7F / f32=0x7D) + mut (0/1) + init expr.
      // nb2wasm only emits mutable i32 globals with `i32.const N` initializers,
      // so we decode that shape specifically and leave room for f32 if needed.
      const countR = decodeU(buf, p); p = countR.next;
      for (let i = 0; i < countR.value; i++) {
        const valtype = buf[p++];     // 0x7F = i32 (only type nb2wasm emits)
        const mut = buf[p++];          // 0x01 = mutable
        // init expr: a constant instruction sequence ending in 0x0B.
        // For nb2wasm output, that's i32.const N (0x41 + sLEB128) end (0x0B).
        let init = 0;
        if (buf[p] === 0x41) {        // i32.const
          p++;
          const r = decodeS(buf, p); p = r.next;
          init = r.value;
        } else if (buf[p] === 0x43) { // f32.const — possible from a future emitter
          p++;
          const r = readF32(buf, p); p = r.next;
          init = r.value;
        } else {
          // Skip unknown init expr until end (0x0B). This loses precision but
          // keeps the parser advancing.
          while (p < sectionEnd && buf[p] !== 0x0B) p++;
        }
        if (buf[p] === 0x0B) p++;     // end of init expr
        globals.push({ valtype, mut, init });
      }
    } else if (id === 7) {
      // export
      const countR = decodeU(buf, p); p = countR.next;
      for (let i = 0; i < countR.value; i++) {
        const nameR = readString(buf, p); p = nameR.next;
        const kind = buf[p++];
        const idxR = decodeU(buf, p); p = idxR.next;
        exports.push({ name: nameR.value, kind, index: idxR.value });
      }
    } else if (id === 10) {
      // code
      const countR = decodeU(buf, p); p = countR.next;
      for (let i = 0; i < countR.value; i++) {
        const bodyR = decodeU(buf, p); p = bodyR.next;
        const bodyEnd = p + bodyR.value;
        const nlocalsR = decodeU(buf, p); p = nlocalsR.next;
        const locals = [];
        for (let j = 0; j < nlocalsR.value; j++) {
          const cntR = decodeU(buf, p); p = cntR.next;
          const ty = buf[p++];
          locals.push({ count: cntR.value, type: ty === 0x7D ? 'f32' : 'i32' });
        }
        const body = buf.slice(p, bodyEnd);
        codes.push({ locals, body });
        p = bodyEnd;
      }
    }

    p = sectionEnd;
  }

  return { types, imports, funcTypeIndexes, exports, codes, customSections, memory, globals };
}

// ──────────────────────────────────────────────────────────────────────
// Decode a function body into NB instructions
// ──────────────────────────────────────────────────────────────────────

function decodeFunctionBody(body, numParams, numLocals, scratchIndex, importCount, funcIndexToName, globalIndexToName) {
  const ins = [];        // [{ offset, op, arg }]
  let p = 0;

  while (p < body.length) {
    const offset = p;
    const opcode = body[p++];
    const opName = REV_OP[opcode];
    if (!opName) {
      // Unsupported opcode in NB; record as raw
      throw new Error(`unsupported wasm opcode 0x${opcode.toString(16)} at offset ${offset}`);
    }

    if (opName === 'end' && p === body.length) {
      // Final end of function body — emit as 'end' opcode in NB source
      ins.push({ offset, op: 'end', arg: null });
      continue;
    }

    if (REV_OPS_LEB_S.has(opcode)) {
      const r = decodeS(body, p);
      ins.push({ offset, op: opName, arg: r.value });
      p = r.next;
    } else if (REV_OPS_F32.has(opcode)) {
      const r = readF32(body, p);
      ins.push({ offset, op: opName, arg: r.value });
      p = r.next;
    } else if (REV_OPS_LEB_U.has(opcode)) {
      const r = decodeU(body, p);
      let arg = r.value;
      p = r.next;
      if (opName === 'call') {
        // Resolve function index to name
        arg = funcIndexToName(r.value);
      } else if (opName === 'global_get' || opName === 'global_set') {
        // Resolve global index to name
        arg = globalIndexToName(r.value);
      }
      ins.push({ offset, op: opName, arg });
    } else if (REV_OPS_BLOCKTYPE.has(opcode)) {
      // Blocktype: 0x40 (empty), or value type, or signed LEB128 type index
      const bt = body[p];
      if (bt === 0x40 || bt === 0x7F || bt === 0x7D) {
        p++;
      } else {
        // signed LEB128 type index — skip for now (we always emit 0x40)
        const r = decodeS(body, p);
        p = r.next;
      }
      ins.push({ offset, op: opName, arg: null });
    } else if (REV_OPS_MEMARG.has(opcode)) {
      const a = decodeU(body, p); p = a.next;
      const o = decodeU(body, p); p = o.next;
      ins.push({ offset, op: opName, arg: null });
    } else {
      // No arg
      ins.push({ offset, op: opName, arg: null });
    }
  }

  // Pattern fold: detect `local.tee N; local.get N` where N === scratchIndex → dup
  const folded = [];
  for (let i = 0; i < ins.length; i++) {
    if (i + 1 < ins.length
        && ins[i].op === 'tee'
        && ins[i+1].op === 'get'
        && ins[i].arg === scratchIndex
        && ins[i+1].arg === scratchIndex) {
      folded.push({ offset: ins[i].offset, op: 'dup', arg: null });
      i++; // skip the get
    } else {
      folded.push(ins[i]);
    }
  }

  return folded;
}

// ──────────────────────────────────────────────────────────────────────
// Decode the "cas9" custom section
// ──────────────────────────────────────────────────────────────────────

function decodeCas9Section(payload) {
  if (!payload) return { perFunction: new Map(), moduleCas9: [] };
  let p = 0;
  const vR = decodeU(payload, p); p = vR.next;
  // version (currently 1) — ignored

  const flagCountR = decodeU(payload, p); p = flagCountR.next;
  const flagTable = [];
  for (let i = 0; i < flagCountR.value; i++) {
    const fR = readString(payload, p); p = fR.next;
    flagTable.push(fR.value);
  }

  const fnCountR = decodeU(payload, p); p = fnCountR.next;
  const perFunction = new Map();
  for (let i = 0; i < fnCountR.value; i++) {
    const fiR = decodeU(payload, p); p = fiR.next;
    const annCountR = decodeU(payload, p); p = annCountR.next;
    const anns = [];
    for (let j = 0; j < annCountR.value; j++) {
      const offR = decodeU(payload, p); p = offR.next;
      const flagR = decodeU(payload, p); p = flagR.next;
      const detailR = readString(payload, p); p = detailR.next;
      anns.push({ offset: offR.value, flag: flagTable[flagR.value], detail: detailR.value });
    }
    perFunction.set(fiR.value, anns);
  }

  const modCountR = decodeU(payload, p); p = modCountR.next;
  const moduleCas9 = [];
  for (let i = 0; i < modCountR.value; i++) {
    const flagR = decodeU(payload, p); p = flagR.next;
    const detailR = readString(payload, p); p = detailR.next;
    moduleCas9.push({ flag: flagTable[flagR.value], detail: detailR.value });
  }

  return { perFunction, moduleCas9 };
}

// ──────────────────────────────────────────────────────────────────────
// Decode the "neos-manifest" custom section
// ──────────────────────────────────────────────────────────────────────

function decodeManifestSection(payload) {
  if (!payload) return null;
  let p = 0;
  const abiR = decodeU(payload, p); p = abiR.next;
  const nameR = readString(payload, p); p = nameR.next;
  const versionR = readString(payload, p); p = versionR.next;
  const categoryR = readString(payload, p); p = categoryR.next;
  const descR = readString(payload, p); p = descR.next;

  const pubCountR = decodeU(payload, p); p = pubCountR.next;
  const pubs = [];
  for (let i = 0; i < pubCountR.value; i++) {
    const r = readString(payload, p); p = r.next;
    pubs.push(r.value);
  }
  const reqCountR = decodeU(payload, p); p = reqCountR.next;
  const reqs = [];
  for (let i = 0; i < reqCountR.value; i++) {
    const r = readString(payload, p); p = r.next;
    reqs.push(r.value);
  }
  const initR = readString(payload, p); p = initR.next;
  const memR = decodeU(payload, p); p = memR.next;
  const hostR = readString(payload, p); p = hostR.next;

  // Externs list
  const extCountR = decodeU(payload, p); p = extCountR.next;
  const externs = [];
  for (let i = 0; i < extCountR.value; i++) {
    const nameR = readString(payload, p); p = nameR.next;
    const retR = readString(payload, p); p = retR.next;
    const npR = decodeU(payload, p); p = npR.next;
    const paramTypes = [];
    for (let j = 0; j < npR.value; j++) {
      const ptR = readString(payload, p); p = ptR.next;
      paramTypes.push(ptR.value);
    }
    externs.push({ name: nameR.value, ret: retR.value, paramTypes });
  }

  return {
    abi: abiR.value,
    name: nameR.value, version: versionR.value, category: categoryR.value,
    description: descR.value, public: pubs, requires: reqs,
    init: initR.value, memory: memR.value, host: hostR.value, externs,
  };
}

// ──────────────────────────────────────────────────────────────────────
// Top-level: wasm → NB source string
// ──────────────────────────────────────────────────────────────────────

function wasmToNb(buf) {
  const m = parseWasm(buf);
  const importCount = m.imports.length;

  // Function index → name table
  // First the imports (in order, indices 0..importCount-1)
  // Then defined functions. We learn their names from exports; non-exported
  // get synthetic names.
  const funcNames = new Array(importCount + m.codes.length);
  for (let i = 0; i < importCount; i++) {
    funcNames[i] = m.imports[i].name;
  }
  for (const e of m.exports) {
    if (e.kind === 0x00) {
      funcNames[e.index] = e.name;
    }
  }
  // Fill non-exported function names
  for (let i = importCount; i < funcNames.length; i++) {
    if (!funcNames[i]) funcNames[i] = `_fn_${i}`;
  }

  function funcIndexToName(idx) {
    return funcNames[idx] || `_fn_${idx}`;
  }

  // Globals: synthesize names. The encoder will re-emit them in the same
  // order with the same initial values, so any choice of names round-trips.
  // We use g0, g1, ... for stability.
  const globalNames = (m.globals || []).map((_, i) => `g${i}`);
  function globalIndexToName(idx) {
    return globalNames[idx] !== undefined ? globalNames[idx] : `_g_${idx}`;
  }

  // Decode Cas9
  const cas9 = decodeCas9Section(m.customSections['cas9']);
  const manifest = decodeManifestSection(m.customSections['neos-manifest']);

  // Determine which type indexes the exports cover; track exported set
  const exportedFuncs = new Set();
  for (const e of m.exports) {
    if (e.kind === 0x00) exportedFuncs.add(e.index);
  }

  // Build NB source
  const out = [];

  // Manifest as header
  if (manifest) {
    out.push(`// name: ${manifest.name}`);
    if (manifest.version) out.push(`// version: ${manifest.version}`);
    if (manifest.category) out.push(`// category: ${manifest.category}`);
    if (manifest.description) out.push(`// description: ${manifest.description}`);
    if (manifest.public.length) out.push(`// public: ${manifest.public.join(' ')}`);
    out.push(`// memory: ${manifest.memory || 1}`);
    if (manifest.requires.length) out.push(`// requires: ${manifest.requires.join(' ')}`);
    if (manifest.init) out.push(`// init: ${manifest.init}`);
    if (manifest.host !== '') out.push(`// host: ${manifest.host}`); else out.push(`// host:`);
    out.push(`//`);
    // Extern declarations
    for (const ex of manifest.externs) {
      out.push(`// extern ${ex.ret} ${ex.name}(${ex.paramTypes.join(',')})`);
    }
    out.push(`//`);
  }

  // Module-level Cas9 annotations
  for (const c of cas9.moduleCas9) {
    out.push(`// ${c.flag}${c.detail ? ' ' + c.detail : ''}`);
  }

  out.push('');

  // Globals (i32, mutable, with integer initializers — the shape nb2wasm
  // produces). Names are synthetic g0, g1, ...; the initial value comes
  // from the Wasm Global section so re-encoding produces a byte-identical
  // Global section.
  if (m.globals && m.globals.length) {
    for (let i = 0; i < m.globals.length; i++) {
      out.push(`global ${globalNames[i]} ${m.globals[i].init | 0}`);
    }
    out.push('');
  }

  // Helper: format an argument for an instruction
  function fmtArg(op, arg, paramLocals) {
    if (arg === null || arg === undefined) return '';
    if (op === 'get' || op === 'set' || op === 'tee') {
      // index → name if within range
      if (typeof arg === 'number' && arg >= 0 && arg < paramLocals.length) {
        return ' ' + paramLocals[arg];
      }
      return ' ' + arg;
    }
    if (op === 'pushf') {
      // Float
      return ' ' + (typeof arg === 'number' ? arg : String(arg));
    }
    return ' ' + arg;
  }

  // Emit each defined function
  for (let i = 0; i < m.codes.length; i++) {
    const fnIdx = importCount + i;
    const typeIdx = m.funcTypeIndexes[i];
    const type = m.types[typeIdx];
    const code = m.codes[i];
    const isExported = exportedFuncs.has(fnIdx);
    const name = funcNames[fnIdx];

    // Determine return type
    const retType = type.results.length > 0 ? type.results[0] : null;

    // Function signature
    const sig = (isExported ? 'export func ' : 'func ')
      + name
      + (retType ? ` -> ${retType}` : '');
    out.push(sig);

    // Params (generate synthetic names p0, p1, ...; we don't recover original names)
    const paramNames = [];
    for (let j = 0; j < type.params.length; j++) {
      const pn = `p${j}`;
      paramNames.push(pn);
      if (type.params[j] === 'f32') out.push(`  param ${pn} f32`);
      else out.push(`  param ${pn}`);
    }

    // Locals: expand the run-length encoded locals list, but skip the
    // very last i32 if it was added as a scratch for dup (we'll detect
    // this heuristically by checking if any tee+get N pattern is in
    // the body where N is the highest i32 local index)
    const expandedLocals = [];
    for (const l of code.locals) {
      for (let j = 0; j < l.count; j++) expandedLocals.push(l.type);
    }

    // Detect scratch index used by dup pattern
    const totalLocalSlots = type.params.length + expandedLocals.length;
    const scratchIndex = totalLocalSlots - 1;

    // Decode body
    let bodyIns;
    try {
      bodyIns = decodeFunctionBody(
        code.body,
        type.params.length,
        expandedLocals.length,
        scratchIndex,
        importCount,
        funcIndexToName,
        globalIndexToName,
      );
    } catch (e) {
      out.push(`  // DECODE ERROR: ${e.message}`);
      out.push('end');
      out.push('');
      continue;
    }

    // Was dup actually used? If so, drop the trailing scratch local.
    const dupUsed = bodyIns.some(i => i.op === 'dup');
    const locals = (dupUsed && expandedLocals.length > 0
                    && expandedLocals[expandedLocals.length - 1] === 'i32')
                   ? expandedLocals.slice(0, -1)
                   : expandedLocals;

    const localNames = [];
    for (let j = 0; j < locals.length; j++) {
      const ln = `l${j}`;
      localNames.push(ln);
      if (locals[j] === 'f32') out.push(`  local ${ln} f32`);
      else out.push(`  local ${ln}`);
    }

    const allNames = [...paramNames, ...localNames];

    // Get Cas9 annotations for this function
    const fnCas9 = cas9.perFunction.get(i) || [];
    const cas9ByOffset = new Map();
    for (const c of fnCas9) {
      if (!cas9ByOffset.has(c.offset)) cas9ByOffset.set(c.offset, []);
      cas9ByOffset.get(c.offset).push(c);
    }

    // Emit body instructions, interleaved with Cas9
    for (const ins of bodyIns) {
      const anns = cas9ByOffset.get(ins.offset);
      if (anns) {
        for (const a of anns) {
          out.push(`  // ${a.flag}${a.detail ? ' ' + a.detail : ''}`);
        }
      }
      if (ins.op === 'end' && ins === bodyIns[bodyIns.length - 1]) {
        // Final end is the function close
        out.push('end');
      } else {
        out.push(`  ${ins.op}${fmtArg(ins.op, ins.arg, allNames)}`);
      }
    }
    out.push('');
  }

  return out.join('\n');
}

// ──────────────────────────────────────────────────────────────────────
// CLI
// ──────────────────────────────────────────────────────────────────────

if (require.main === module) {
  const args = process.argv.slice(2);
  if (args.length < 1) {
    console.error("usage: wasm2nb.js input.wasm [output.nb]");
    process.exit(1);
  }
  const inPath = args[0];
  const outPath = args[1];
  const buf = fs.readFileSync(inPath);
  const src = wasmToNb(buf);
  if (outPath) {
    fs.writeFileSync(outPath, src);
  } else {
    process.stdout.write(src);
  }
}

module.exports = { wasmToNb, parseWasm };
