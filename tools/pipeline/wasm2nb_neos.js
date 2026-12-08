#!/usr/bin/env node
// wasm2nb_neos.js: the translator's second half. clang's wasm32 output
// (.wasm, built from C) -> NEos NB text, a module a person can read.
//
// The pipeline TRANSLATES (transpiles), it does not compile: the .nb is
// source made from source. The C goes into the module (data blocks
// `source`, `source2` ...), every function keeps its C name, each one
// starts with a comment giving its C signature and the C lines it came
// from, statements carry the C line they come from, and the C's data
// (tables, strings, initial values) sits in named data blocks, one per
// C symbol, copied into memory by the module's init. tools/pipeline/
// c2nb.sh runs the whole road (C -> clang -> this -> cas10 footer ->
// NEos's checker) and checks that the carried source still translates
// to the same text.
//
// What it does with the WebAssembly (decisions in NEOS-STATUS.md):
//   - every i32 and f32 op NEos has, 1:1, memory offsets kept;
//   - ops NB lacks, lowered: load8_s/load16_s/extend (two shifts),
//     rotl/rotr, clz/ctz/popcnt, f32 floor/ceil/trunc/nearest/copysign,
//     unsigned and saturating f32<->i32 conversions (small helper
//     functions `__nb_...`, added once, only when used);
//   - the operand stack followed exactly (heights and types): a branch
//     that leaves more values than its label takes drops them first
//     (NB's branches do not drop, WASM's do); code after a branch that
//     can never run is left out; where NEos's checker would count a
//     different stack than the real one at a block's end, a line or two
//     that never runs keeps its count right (marked in a comment);
//   - nesting kept under NB's 32 levels (part 5): br_table is a binary
//     tree of compares over the index (no new blocks for the cases), cases
//     next to each other that go on in step one arithmetic run; a chain
//     of blocks nested only to give a switch its labels (clang's way) is
//     laid out flat: one block, then each case's code under a guard `if`
//     (in groups, groups of groups for big switches), a local saying
//     where to go on; a function still too deep has its deepest region
//     laid out as PARTS (one at a time in a loop, a local saying which
//     part runs next, found by halving; values carried across in locals);
//   - call_indirect (part 5): one dispatch function per C function
//     pointer type, finding the slot by halving (the table listed in its
//     comment, slot: C function), a bad or null pointer trapping in a
//     function whose name says so; every element segment form; table
//     instructions C does not use (table.get/set/grow, ref.func ...),
//     calls through another table, imported tables and function
//     pointers handed to another module refused with a message;
//   - imports: `// extern` lines, called by name through the kernel;
//   - exports: `<module>_<C name>` (the kernel's names are global);
//     with --public FILE (part 7) only the functions defined in FILE (a
//     wrapper around a library) are exported, the rest stay inside;
//   - 64-bit whole numbers (part 3): two NB values each (low, high);
//     moves, loads, stores, widening, and/or/xor inline, the maths a
//     call to i64.nb through the kernel (see "64-bit whole numbers"
//     below);
//   - doubles (part 4): the same two values (the 64-bit IEEE pattern,
//     low word, high word); constants, moves, loads, stores, select and
//     the sign bit (abs, neg, copysign) inline, the maths and the
//     conversions a call to f64.nb through the kernel (see "doubles"
//     below); C's fmod, round, fmin, fmax answered (f64.nb, or a few NB
//     lines), the rest of C's maths library (pow, exp, sin ...) not yet
//     (part 6, libc): a function calling it becomes a stub that traps
//     and the header says why.
//
// usage: node wasm2nb_neos.js IN.wasm --name NAME [--source FILE.c ...]
//            [--clang "THE CLANG COMMAND"] [--date YYYY-MM-DD]
//            [--description TEXT] [--public FILE.c] > NAME.nb
//   exit 0: every function translated; 2: some were stubbed.
'use strict';
const fs = require('fs');
const path = require('path');
const cp = require('child_process');

const VERSION = '8';
const NEST_MAX = 32;          // NB_MAX_NEST (nb/nb_interp.h): open blocks a function
const FLAT_AT = 20;
const CAS10_VAL_MAX = 78;     // the longest `data:` list the shell keeps and writes back (shell/shell_host.c
                              // CAS10_VAL 80 less its 0; merge_update adds a name only while the list stays under 79)
const PACK_FILES = 6;         // more program files than this: carried in one block (part 7)
const DATA_MAX = 12;          // data blocks the shell keeps a module (shell/shell_host.c DATA_MAX), the C's source among them           // a function nested deeper than this gets its block chains laid flat

// ── reading ─────────────────────────────────────────────────────────
function R(buf, p) { this.b = buf; this.p = p || 0; }
R.prototype.u8 = function () { return this.b[this.p++]; };
R.prototype.u = function () {
  let r = 0, s = 0, b;
  do { b = this.b[this.p++]; r += (b & 0x7f) * Math.pow(2, s); s += 7; } while (b & 0x80);
  return r;
};
R.prototype.s32 = function () {
  let r = 0, s = 0, b;
  do { b = this.b[this.p++]; r |= (b & 0x7f) << s; s += 7; } while (b & 0x80);
  if (s < 32 && (b & 0x40)) r |= (~0 << s);
  return r | 0;
};
R.prototype.s64 = function () {
  let r = 0n, s = 0n, b;
  do { b = this.b[this.p++]; r |= BigInt(b & 0x7f) << s; s += 7n; } while (b & 0x80);
  if (s < 64n && (b & 0x40)) r |= (~0n << s);
  return BigInt.asIntN(64, r);
};
R.prototype.str = function () { const n = this.u(); const s = this.b.slice(this.p, this.p + n).toString('utf8'); this.p += n; return s; };
R.prototype.f32bits = function () { const v = this.b.readInt32LE(this.p); this.p += 4; return v; };

const VT = { 0x7f: 'i32', 0x7e: 'i64', 0x7d: 'f32', 0x7c: 'f64', 0x7b: 'v128', 0x70: 'funcref', 0x6f: 'externref' };

function constExpr(r) {
  let v = 0;
  for (;;) {
    const op = r.u8();
    if (op === 0x0b) return v;
    if (op === 0x41) v = r.s32();
    else if (op === 0x42) v = r.s64();
    else if (op === 0x43) v = r.f32bits();
    else if (op === 0x44) { v = r.b.readBigInt64LE(r.p); r.p += 8; }
    else if (op === 0x23) r.u();
    else throw new Error('const expr op 0x' + op.toString(16));
  }
}

// an active element segment's offset: i32.const N, or global.get of a
// global defined here with a constant start value
function elemOffset(r, m) {
  const op = r.u8();
  let v;
  if (op === 0x41) v = r.s32();
  else if (op === 0x23) {
    const gi = r.u();
    const nImpG = m.importedGlobals || 0;
    if (gi < nImpG) throw new Error('an element segment placed by an imported global: the table must be laid out by clang (build without --import-table / -shared)');
    const g = m.globals[gi - nImpG];
    if (!g || typeof g.init !== 'number') throw new Error('an element segment placed by global ' + gi + ', which has no constant value');
    v = g.init;
  } else throw new Error('element segment offset op 0x' + op.toString(16));
  if (r.u8() !== 0x0b) throw new Error('element segment offset: more than one instruction');
  return v;
}
// an element expression: ref.func F (a function) or ref.null (an empty slot)
function elemExpr(r) {
  const op = r.u8();
  let f = null;
  if (op === 0xd2) f = r.u();
  else if (op === 0xd0) r.u8();
  else if (op === 0x23) throw new Error('an element given by global.get: not translated');
  else throw new Error('element expression op 0x' + op.toString(16));
  if (r.u8() !== 0x0b) throw new Error('element expression: more than one instruction');
  return f;
}

function parseWasm(buf) {
  if (buf.readUInt32LE(0) !== 0x6d736100) throw new Error('not a .wasm file');
  const m = { types: [], imports: [], funcs: [], tables: [], memory: null, globals: [], exports: [],
              elems: [], codes: [], datas: [], fnNames: {}, globalNames: {}, localNames: {}, dataNames: {},
              refused: [] };
  const r = new R(buf, 8);
  while (r.p < buf.length) {
    const id = r.u8(), size = r.u(), start = r.p, end = r.p + size;
    if (id === 0) {
      const name = r.str();
      if (name === 'name') {
        while (r.p < end) {
          const sub = r.u8(), ssz = r.u(), send = r.p + ssz;
          if (sub === 1 || sub === 7 || sub === 9) {
            const n = r.u();
            const into = sub === 1 ? m.fnNames : sub === 7 ? m.globalNames : m.dataNames;
            for (let i = 0; i < n; i++) { const idx = r.u(); into[idx] = r.str(); }
          } else if (sub === 2) {
            const n = r.u();
            for (let i = 0; i < n; i++) {
              const fi = r.u(), k = r.u(); const ln = {};
              for (let j = 0; j < k; j++) { const li = r.u(); ln[li] = r.str(); }
              m.localNames[fi] = ln;
            }
          }
          r.p = send;
        }
      }
    } else if (id === 1) {
      const n = r.u();
      for (let i = 0; i < n; i++) {
        if (r.u8() !== 0x60) throw new Error('type form');
        const np = r.u(); const params = []; for (let j = 0; j < np; j++) params.push(VT[r.u8()]);
        const nr = r.u(); const results = []; for (let j = 0; j < nr; j++) results.push(VT[r.u8()]);
        m.types.push({ params, results });
      }
    } else if (id === 2) {
      const n = r.u();
      for (let i = 0; i < n; i++) {
        const mod = r.str(), name = r.str(), kind = r.u8();
        if (kind === 0) m.imports.push({ mod, name, type: r.u() });
        else if (kind === 1) {
          r.u8(); const f = r.u(); r.u(); if (f & 1) r.u();
          m.refused.push('an imported table (' + mod + '.' + name + '): a C function pointer is a slot in THIS module\'s table, ' +
            'which the translation lays out and calls by name; build without --import-table');
        }
        else if (kind === 2) { const f = r.u(); r.u(); if (f & 1) r.u(); m.refused.push('an imported memory (' + mod + '.' + name + '): build without --import-memory'); }
        else if (kind === 3) { r.u8(); r.u8(); m.importedGlobals = (m.importedGlobals || 0) + 1; m.refused.push('an imported global (' + mod + '.' + name + ')'); }
      }
    } else if (id === 3) {
      const n = r.u(); for (let i = 0; i < n; i++) m.funcs.push(r.u());
    } else if (id === 4) {
      const n = r.u(); for (let i = 0; i < n; i++) { r.u8(); const f = r.u(); const min = r.u(); let max = null; if (f & 1) max = r.u(); m.tables.push({ min, max }); }
    } else if (id === 5) {
      const n = r.u(); for (let i = 0; i < n; i++) { const f = r.u(); const min = r.u(); let max = null; if (f & 1) max = r.u(); m.memory = { min, max }; }
    } else if (id === 6) {
      const n = r.u();
      for (let i = 0; i < n; i++) { const t = VT[r.u8()]; const mut = r.u8(); const init = constExpr(r); m.globals.push({ t, mut, init }); }
    } else if (id === 7) {
      const n = r.u(); for (let i = 0; i < n; i++) { const name = r.str(); const kind = r.u8(); const idx = r.u(); m.exports.push({ name, kind, idx }); }
    } else if (id === 9) {
      // element segments, all eight forms (WebAssembly 2.0, 5.5.12): bit 0
      // passive or declared (not placed in the table at start), bit 1 an
      // explicit table index (active) or declared (passive), bit 2 the
      // entries are expressions (ref.func F / ref.null) instead of plain
      // function indexes. Only active segments fill the table; a passive
      // one could be put there by table.init (refused where used), a
      // declared one only says which functions ref.func may name.
      const n = r.u();
      for (let i = 0; i < n; i++) {
        const flags = r.u();
        const passive = (flags & 1) !== 0, exprs = (flags & 4) !== 0;
        let table = 0, off = null;
        if (!passive) {
          if (flags & 2) table = r.u();
          off = elemOffset(r, m);
        }
        if (passive || (flags & 2)) { if (exprs) r.u8(); else if (r.u8() !== 0x00) throw new Error('element segment: an unknown element kind'); }
        const k = r.u(); const fns = [];
        for (let j = 0; j < k; j++) fns.push(exprs ? elemExpr(r) : r.u());
        m.elems.push({ off, fns, table, mode: passive ? ((flags & 2) ? 'declared' : 'passive') : 'active', form: flags });
      }
    } else if (id === 10) {
      const n = r.u();
      for (let i = 0; i < n; i++) {
        const fstart = r.p - start, sz = r.u(), bend = r.p + sz;
        const nl = r.u(); const locals = [];
        for (let j = 0; j < nl; j++) { const c = r.u(); const t = VT[r.u8()]; for (let k = 0; k < c; k++) locals.push(t); }
        // offsets as DWARF counts them: from the start of the code section's contents
        // (fstart: where the function starts, its size; DWARF's low_pc is there or
        // at its locals, which may take more than 5 bytes: musl's vfscanf, libm's acos)
        m.codes.push({ locals, body: buf.slice(r.p, bend), base: r.p - start, fstart });
        r.p = bend;
      }
    } else if (id === 11) {
      const n = r.u();
      for (let i = 0; i < n; i++) {
        const flags = r.u();
        if (flags === 1) throw new Error('a passive data segment (bulk memory): build with -mno-bulk-memory');
        if (flags === 2) r.u();
        const off = constExpr(r); const len = r.u();
        m.datas.push({ off, bytes: buf.slice(r.p, r.p + len) }); r.p += len;
      }
    }
    r.p = end;
  }
  return m;
}

// ── DWARF (through llvm-dwarfdump, when it is there) ────────────────
function findDwarfdump() {
  for (const c of ['llvm-dwarfdump', 'llvm-dwarfdump-18', 'llvm-dwarfdump-19', 'llvm-dwarfdump-17']) {
    try { cp.execFileSync(c, ['--version'], { stdio: 'ignore' }); return c; } catch (e) { /* next */ }
  }
  return null;
}
function readDwarf(wasmPath) {
  const tool = findDwarfdump();
  if (!tool) return null;
  let lineTxt, infoTxt;
  try {
    lineTxt = cp.execFileSync(tool, ['--debug-line', wasmPath], { maxBuffer: 1 << 28 }).toString();
    infoTxt = cp.execFileSync(tool, ['--debug-info', wasmPath], { maxBuffer: 1 << 28 }).toString();
  } catch (e) { return null; }
  const rows = [];
  let files = {}, cur = null;
  for (const l of lineTxt.split('\n')) {
    let mm;
    if (/^debug_line\[/.test(l)) { files = {}; continue; }
    if ((mm = /^file_names\[\s*(\d+)\]:/.exec(l))) { cur = +mm[1]; continue; }
    if (cur !== null && (mm = /^\s+name: "(.*)"/.exec(l))) { files[cur] = path.basename(mm[1]); cur = null; continue; }
    if ((mm = /^0x([0-9a-f]+)\s+(\d+)\s+(\d+)\s+(\d+)\s+\d+\s+\d+\s+\d+\s*(.*)$/.exec(l))) {
      rows.push({ addr: parseInt(mm[1], 16), line: +mm[2], file: files[+mm[4]] || '?', stmt: /is_stmt/.test(mm[5]),
                  end: /end_sequence/.test(mm[5]) });
    }
  }
  rows.sort((a, b) => a.addr - b.addr);
  // DIEs: tag, depth, attributes (a location list may run over several lines)
  const dies = [];
  let die = null, lastAttr = null;
  for (const l of infoTxt.split('\n')) {
    let mm;
    if ((mm = /^0x([0-9a-f]+):(\s+)(DW_TAG_\w+|NULL)/.exec(l))) {
      die = { off: parseInt(mm[1], 16), depth: mm[2].length, tag: mm[3], a: {} };
      dies.push(die); lastAttr = null; continue;
    }
    if (!die) continue;
    if ((mm = /^\s+(DW_AT_\w+)\s*\((.*)$/.exec(l))) { lastAttr = mm[1]; die.a[lastAttr] = mm[2]; continue; }
    if (lastAttr && /^\s+\S/.test(l)) die.a[lastAttr] += ' ' + l.trim();
  }
  const byOff = {};
  for (const d of dies) byOff[d.off] = d;
  const q = (s) => { const mm = /"((?:[^"\\]|\\.)*)"/.exec(s || ''); return mm ? mm[1] : null; };
  const ref = (s) => { const mm = /^\s*0x([0-9a-f]+)/.exec(s || ''); return mm ? byOff[parseInt(mm[1], 16)] : null; };
  const nameOf = (d) => d ? (q(d.a.DW_AT_name) || nameOf(ref(d.a.DW_AT_abstract_origin)) || nameOf(ref(d.a.DW_AT_specification))) : null;
  const typeOf = (d) => {
    if (!d) return null;
    if (d.a.DW_AT_type) return q(d.a.DW_AT_type);
    return typeOf(ref(d.a.DW_AT_abstract_origin));
  };
  const hex = (s) => { const mm = /0x([0-9a-f]+)/.exec(s || ''); return mm ? parseInt(mm[1], 16) : null; };
  const subs = [], vars = [], decls = {};
  // a type that is a pointer to a function (through typedefs and const)
  const bare = (d, n) => (d && n < 16 && /DW_TAG_(typedef|const_type|volatile_type|restrict_type)/.test(d.tag) ? bare(ref(d.a.DW_AT_type), n + 1) : d);
  const isFnPtr = (d) => { const t = bare(d, 0); return !!t && t.tag === 'DW_TAG_pointer_type' && !!bare(ref(t.a.DW_AT_type), 0) &&
    bare(ref(t.a.DW_AT_type), 0).tag === 'DW_TAG_subroutine_type'; };
  // a pointer to neos_buf / neos_out (libc/include/neos.h): memory the
  // kernel copies to (buf) or back from (out) the module called
  const bufKind = (d) => {
    const t = bare(d, 0);
    if (!t || t.tag !== 'DW_TAG_pointer_type') return null;
    for (let u = ref(t.a.DW_AT_type), n = 0; u && n < 8; u = ref(u.a.DW_AT_type), n++) {
      if (u.tag === 'DW_TAG_typedef') { const nm = q(u.a.DW_AT_name); return nm === 'neos_buf' ? 'buf' : nm === 'neos_out' ? 'out' : null; }
      if (!/DW_TAG_(const_type|volatile_type|restrict_type)/.test(u.tag)) return null;
    }
    return null;
  };
  const stack = [];
  for (const d of dies) {
    while (stack.length && stack[stack.length - 1].depth >= d.depth) stack.pop();
    if (d.tag === 'NULL') continue;
    stack.push(d);
    // a function declared, not defined here (an import): which parameters are function pointers
    if (d.tag === 'DW_TAG_subprogram' && /true/.test(d.a.DW_AT_declaration || '') && nameOf(d)) { d.decl = { fp: [], buf: [] }; decls[nameOf(d)] = d.decl; }
    if (d.tag === 'DW_TAG_formal_parameter' && stack.length >= 2 && stack[stack.length - 2].decl) {
      stack[stack.length - 2].decl.fp.push(isFnPtr(ref(d.a.DW_AT_type)));
      stack[stack.length - 2].decl.buf.push(bufKind(ref(d.a.DW_AT_type)));
    }
    if (d.tag === 'DW_TAG_subprogram' && d.a.DW_AT_low_pc) {
      const lo = hex(d.a.DW_AT_low_pc); let hi = hex(d.a.DW_AT_high_pc);
      if (!/^\s*\(?0x/.test(d.a.DW_AT_high_pc || '') && hi !== null) hi += lo;
      const origin = ref(d.a.DW_AT_abstract_origin) || ref(d.a.DW_AT_specification);
      d.sub = { lo, hi, name: nameOf(d), ret: typeOf(d) || (origin && typeOf(origin)) || 'void',
                file: path.basename(q(d.a.DW_AT_decl_file) || q(origin && origin.a.DW_AT_decl_file) || '?'),
                path: q(d.a.DW_AT_decl_file) || q(origin && origin.a.DW_AT_decl_file) || '',
                line: +(/\((\d+)\)/.exec(d.a.DW_AT_decl_line || (origin && origin.a.DW_AT_decl_line) || '') || [0, 0])[1],
                params: [], locals: {} };
      subs.push(d.sub);
    }
    const owner = stack.find((s) => s.sub);
    if (owner && (d.tag === 'DW_TAG_formal_parameter' || d.tag === 'DW_TAG_variable')) {
      const nm = nameOf(d), ty = typeOf(d);
      if (d.tag === 'DW_TAG_formal_parameter' && stack[stack.length - 2] === owner) owner.sub.params.push({ name: nm, type: ty });
      const loc = d.a.DW_AT_location || '';
      const re = /DW_OP_WASM_location 0x0 0x([0-9a-f]+)/g; let mm;
      while ((mm = re.exec(loc))) {
        const li = parseInt(mm[1], 16);
        (owner.sub.locals[li] = owner.sub.locals[li] || []);
        if (nm && !owner.sub.locals[li].includes(nm)) owner.sub.locals[li].push(nm);
      }
    }
    if (!owner && d.tag === 'DW_TAG_variable' && /DW_OP_addr/.test(d.a.DW_AT_location || '')) {
      vars.push({ addr: hex(/DW_OP_addr\s+(0x[0-9a-f]+)/.exec(d.a.DW_AT_location)[1]), name: nameOf(d), type: typeOf(d) });
    }
  }
  return { rows, subs, vars, decls };
}

// ── names ───────────────────────────────────────────────────────────
const NB_WORDS = new Set(('nop push pushf get set tee drop dup global_get global_set add sub mul div mod div_u mod_u rem_u ' +
  'eq ne lt gt le ge eqz lt_u gt_u le_u ge_u and or xor shl shr shr_u load store load8 store8 load16 store16 ' +
  'if else end block loop branch jump call return select fadd fsub fmul fdiv fneg i2f f2i fload fstore fabs ' +
  'feq fne flt fgt fle fge fsqrt fmin fmax mem_size mem_grow func export param local global const string struct ' +
  'field i32 f32 f64 i64 void str buf out unreachable').split(' '));
function word(s) {
  let t = String(s).replace(/[^A-Za-z0-9_]/g, '_');
  if (/^[0-9]/.test(t)) t = '_' + t;
  return t;
}
function ident(s) {
  const t = word(s);
  return NB_WORDS.has(t) ? t + '_' : t;
}

function f32text(bits) {
  const b = Buffer.alloc(4); b.writeInt32LE(bits); const v = b.readFloatLE(0);
  if (!isFinite(v)) return null;
  if (Object.is(v, -0)) return '-0.0';
  let s = String(v); if (!/[.e]/.test(s)) s += '.0';
  return s;
}

// ── a function body as a tree ───────────────────────────────────────
// items: {op, off, ...} for plain ops; {ctl:'block'|'loop'|'if', bt, body, els, off}
// branch targets are the nodes themselves ('func' for the function's label)
function decode(body, base, types) {
  const r = new R(body, 0);
  const root = { ctl: 'func', body: [], bt: null };
  const frames = [{ node: root, list: root.body }];
  const blocktype = () => {
    const b = r.b[r.p];
    if (b === 0x40) { r.p++; return []; }
    if (VT[b]) { r.p++; return [VT[b]]; }
    const ti = r.s32(); if (types[ti].params.length) throw new Error('a block with parameters (multi-value)');
    return types[ti].results.slice();
  };
  const target = (d) => (d >= frames.length - 1 ? 'func' : frames[frames.length - 1 - d].node);
  while (r.p < body.length) {
    const off = base + r.p;
    const op = r.u8();
    const top = frames[frames.length - 1];
    const it = { op, off };
    switch (op) {
      case 0x02: case 0x03: case 0x04: {
        const node = { ctl: op === 0x02 ? 'block' : op === 0x03 ? 'loop' : 'if', bt: blocktype(), body: [], els: null, off };
        top.list.push(node); frames.push({ node, list: node.body });
        continue;
      }
      case 0x05: top.node.els = []; top.list = top.node.els; top.node.elseOff = off; continue;
      case 0x0b:
        if (frames.length === 1) { r.p = body.length; continue; }
        top.node.endOff = off; frames.pop(); continue;
      case 0x0c: case 0x0d: it.t = target(r.u()); break;
      case 0x0e: {
        const n = r.u(); it.ts = []; for (let i = 0; i < n; i++) it.ts.push(target(r.u())); it.def = target(r.u());
        break;
      }
      case 0x10: it.fn = r.u(); break;
      case 0x11: it.type = r.u(); it.table = r.u(); break;
      case 0x25: case 0x26: it.table = r.u(); break;           // table.get / table.set
      case 0xd0: r.u8(); break;                                 // ref.null
      case 0xd2: it.fn = r.u(); break;                          // ref.func
      case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: it.idx = r.u(); break;
      case 0x28: case 0x29: case 0x2a: case 0x2b: case 0x2c: case 0x2d: case 0x2e: case 0x2f:
      case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x35: case 0x36: case 0x37:
      case 0x38: case 0x39: case 0x3a: case 0x3b: case 0x3c: case 0x3d: case 0x3e:
        r.u(); it.moff = r.u(); break;
      case 0x3f: case 0x40: r.u8(); break;
      case 0x41: it.v = r.s32(); break;
      case 0x42: it.v64 = r.s64(); break;
      case 0x43: it.v = r.f32bits(); break;
      case 0x44: it.v64 = r.b.readBigInt64LE(r.p); r.p += 8; break;
      case 0x1c: { const k = r.u(); for (let i = 0; i < k; i++) r.u8(); it.op = 0x1b; break; }
      case 0xfc:
        it.sub = r.u();
        if (it.sub >= 8 && it.sub <= 11) throw new Error('bulk memory (0xfc ' + it.sub + '): build with -mno-bulk-memory');
        if (it.sub === 12 || it.sub === 14) { it.a = r.u(); it.b = r.u(); }      // table.init seg table / table.copy dst src
        else if (it.sub === 13) it.a = r.u();                                    // elem.drop
        else if (it.sub >= 15 && it.sub <= 17) it.table = r.u();                 // table.grow / size / fill
        else if (it.sub > 17) throw new Error('op 0xfc ' + it.sub);
        break;
      case 0xfd: throw new Error('SIMD: build without -msimd128');
      default: break;
    }
    top.list.push(it);
  }
  return root;
}

// how many levels of group ifs the codes of a chain laid flat get
const groupLevels = (m) => (m > 300 ? 3 : m > 9 ? 2 : 1);
// the deepest nesting of a tree (a flat chain counts as one level)
function depthOf(list) {
  let d = 0;
  for (const it of list) {
    if (!it.ctl) continue;
    if (it.flat) {
      let x = depthOf(it.flat[it.flat.length - 1].body);
      for (let j = 1; j < it.flat.length; j++) x = Math.max(x, depthOf(it.flat[j - 1].body.slice(1)) + groupLevels(it.flat.length - 1) - 1);
      d = Math.max(d, 1 + x);
    } else d = Math.max(d, 1 + depthOf(it.body), it.els ? 1 + depthOf(it.els) : 0);
  }
  return d;
}
// mark chains of void blocks, each the first thing in the one before it
function markChains(list) {
  for (const it of list) {
    if (!it.ctl) continue;
    if (it.ctl === 'block' && it.bt.length === 0 && !it.flat) {
      const chain = [it];
      let b = it;
      while (b.body.length && b.body[0].ctl === 'block' && b.body[0].bt.length === 0) { b = b.body[0]; chain.push(b); }
      if (chain.length >= 3) {
        it.flat = chain;
        for (let j = 1; j < chain.length; j++) markChains(chain[j - 1].body.slice(1));
        markChains(chain[chain.length - 1].body);
        continue;
      }
    }
    markChains(it.body); if (it.els) markChains(it.els);
  }
}

// ── the ops ─────────────────────────────────────────────────────────
const I = 'i32', F = 'f32';
// op -> [NB text, pops, pushes]
const SIMPLE = {
  0x01: ['nop', [], []],
  0x45: ['eqz', [I], [I]],
  0x46: ['eq', [I, I], [I]], 0x47: ['ne', [I, I], [I]], 0x48: ['lt', [I, I], [I]], 0x49: ['lt_u', [I, I], [I]],
  0x4a: ['gt', [I, I], [I]], 0x4b: ['gt_u', [I, I], [I]], 0x4c: ['le', [I, I], [I]], 0x4d: ['le_u', [I, I], [I]],
  0x4e: ['ge', [I, I], [I]], 0x4f: ['ge_u', [I, I], [I]],
  0x5b: ['feq', [F, F], [I]], 0x5c: ['fne', [F, F], [I]], 0x5d: ['flt', [F, F], [I]], 0x5e: ['fgt', [F, F], [I]],
  0x5f: ['fle', [F, F], [I]], 0x60: ['fge', [F, F], [I]],
  0x6a: ['add', [I, I], [I]], 0x6b: ['sub', [I, I], [I]], 0x6c: ['mul', [I, I], [I]], 0x6d: ['div', [I, I], [I]],
  0x6e: ['div_u', [I, I], [I]], 0x6f: ['mod', [I, I], [I]], 0x70: ['mod_u', [I, I], [I]],
  0x71: ['and', [I, I], [I]], 0x72: ['or', [I, I], [I]], 0x73: ['xor', [I, I], [I]],
  0x74: ['shl', [I, I], [I]], 0x75: ['shr', [I, I], [I]], 0x76: ['shr_u', [I, I], [I]],
  0x8b: ['fabs', [F], [F]], 0x8c: ['fneg', [F], [F]], 0x91: ['fsqrt', [F], [F]],
  0x92: ['fadd', [F, F], [F]], 0x93: ['fsub', [F, F], [F]], 0x94: ['fmul', [F, F], [F]], 0x95: ['fdiv', [F, F], [F]],
  0x96: ['fmin', [F, F], [F]], 0x97: ['fmax', [F, F], [F]],
  0xa8: ['f2i', [F], [I]], 0xb2: ['i2f', [I], [F]],
};
// lowered to a helper call: op -> [helper, pops, pushes]
const HELPED = {
  0x67: ['clz', [I], [I]], 0x68: ['ctz', [I], [I]], 0x69: ['popcnt', [I], [I]],
  0x8d: ['ceil', [F], [F]], 0x8e: ['floor', [F], [F]], 0x8f: ['trunc', [F], [F]], 0x90: ['nearest', [F], [F]],
  0x98: ['copysign', [F, F], [F]], 0xa9: ['f2u', [F], [I]], 0xb3: ['u2f', [I], [F]],
  0xbc: ['fbits', [F], [I]], 0xbe: ['bitsf', [I], [F]],
};
const LOADS = { 0x28: ['load', I], 0x2a: ['fload', F], 0x2d: ['load8', I], 0x2f: ['load16', I] };
const STORES = { 0x36: ['store', I], 0x38: ['fstore', F], 0x3a: ['store8', I], 0x3b: ['store16', I] };
function opName(op) {
  if (op === 0x12 || op === 0x13) return 'tail calls: build without -mtail-call';
  return 'op 0x' + op.toString(16);
}
const NOTYET = (t) => 'a ' + t + ' value';
// the table instructions C never needs: a C function pointer is a plain
// number (the function's slot in the table, laid out once by clang), so
// clang writes them only for its __funcref extension or hand-written
// WebAssembly; the translation has no table at run time to change
const TABLE_OPS = { 12: 'table.init', 13: 'elem.drop', 14: 'table.copy', 15: 'table.grow', 16: 'table.size', 17: 'table.fill' };
const TABLE_WHY = ': the function pointer table as a value (clang\'s __funcref, or hand-written WebAssembly) is not ' +
  'translated; C\'s own function pointers are plain numbers and need none of this (part 5)';

// ── 64-bit whole numbers (part 3) ───────────────────────────────────
// An i64 is two NB values, the low half under the high half: on the
// stack two slots (marked L and H here; both i32 to NB), a local or
// global two (`x_lo`, `x_hi`), a parameter two. A function whose result
// is 64-bit returns the low half and leaves the high half in the
// module's global `__hi` (i64.nb's rule, kept inside the module).
// Written inline: what only moves or cuts bits (constants, locals,
// globals, loads and stores, widening and narrowing, select, eqz, and,
// or, xor). Everything that computes calls i64.nb through the kernel
// (one copy of the code at run time), the high half of a 64-bit result
// then from i64_hi().
const L = 'L', H = 'H';
const is64 = (t) => t === 'i64' || t === 'f64';    // two NB values: whole numbers and doubles alike
const slots = (t) => (is64(t) ? [L, H] : [t]);
const slotsOf = (ts) => [].concat(...ts.map(slots));
const okType = (t) => t === I || t === F || is64(t);
// op -> [i64.nb function, kind, what it is in C]; kind: bin (a, b -> 64-bit),
// cmp (a, b -> 0/1), shift (a, count -> 64-bit), count (a -> a number)
const I64CALL = {
  0x51: ['i64_eq', 'cmp', 'a == b'], 0x52: ['i64_ne', 'cmp', 'a != b'],
  0x53: ['i64_lt_s', 'cmp', 'a < b, signed'], 0x54: ['i64_lt_u', 'cmp', 'a < b, unsigned'],
  0x55: ['i64_gt_s', 'cmp', 'a > b, signed'], 0x56: ['i64_gt_u', 'cmp', 'a > b, unsigned'],
  0x57: ['i64_le_s', 'cmp', 'a <= b, signed'], 0x58: ['i64_le_u', 'cmp', 'a <= b, unsigned'],
  0x59: ['i64_ge_s', 'cmp', 'a >= b, signed'], 0x5a: ['i64_ge_u', 'cmp', 'a >= b, unsigned'],
  0x79: ['i64_clz', 'count', 'leading zero bits'], 0x7a: ['i64_ctz', 'count', 'trailing zero bits'],
  0x7b: ['i64_popcnt', 'count', 'bits set'],
  0x7c: ['i64_add', 'bin', 'a + b'], 0x7d: ['i64_sub', 'bin', 'a - b'], 0x7e: ['i64_mul', 'bin', 'a * b'],
  0x7f: ['i64_div_s', 'bin', 'a / b, signed'], 0x80: ['i64_div_u', 'bin', 'a / b, unsigned'],
  0x81: ['i64_rem_s', 'bin', 'a % b, signed'], 0x82: ['i64_rem_u', 'bin', 'a % b, unsigned'],
  0x86: ['i64_shl', 'shift', 'a << n'], 0x87: ['i64_shr_s', 'shift', 'a >> n, signed'],
  0x88: ['i64_shr_u', 'shift', 'a >> n, unsigned'], 0x89: ['i64_rotl', 'shift', 'rotate left'],
  0x8a: ['i64_rotr', 'shift', 'rotate right'],
};
const I64_NARGS = { bin: 4, cmp: 4, shift: 3, count: 2 };
const i64text = (v) => { const lo = Number(BigInt.asIntN(32, v)), hi = Number(BigInt.asIntN(32, v >> 32n)); return [lo, hi]; };

// ── doubles (part 4) ────────────────────────────────────────────────
// A double (C's double, WebAssembly f64) is its 64-bit pattern held as an
// i64 is: two NB values, the low word first, then the high word (sign,
// exponent, top of the fraction); the same slots (L, H), locals x_lo
// x_hi, the same __hi for a result. Written inline: what only moves bits
// or touches the sign bit (constants, locals, globals, loads, stores,
// select, abs, neg, copysign, reinterpret). Everything that computes
// calls f64.nb through the kernel, the high half of a double result then
// from f64_hi().
// op -> [f64.nb function, kind, what it is in C]; kind: bin (a, b -> a
// double), un (a -> a double), cmp (a, b -> 0/1)
const F64CALL = {
  0x61: ['f64_eq', 'cmp', 'a == b'], 0x63: ['f64_lt', 'cmp', 'a < b'], 0x64: ['f64_gt', 'cmp', 'a > b'],
  0x65: ['f64_le', 'cmp', 'a <= b'], 0x66: ['f64_ge', 'cmp', 'a >= b'],
  0x9b: ['f64_ceil', 'un', 'ceil'], 0x9c: ['f64_floor', 'un', 'floor'], 0x9d: ['f64_trunc', 'un', 'trunc'],
  0x9e: ['f64_nearest', 'un', 'rint: the nearest whole number, a half to the even one'], 0x9f: ['f64_sqrt', 'un', 'sqrt'],
  0xa0: ['f64_add', 'bin', 'a + b'], 0xa1: ['f64_sub', 'bin', 'a - b'], 0xa2: ['f64_mul', 'bin', 'a * b'],
  0xa3: ['f64_div', 'bin', 'a / b'], 0xa4: ['f64_min', 'bin', 'the smaller (a NaN wins, -0 below +0)'],
  0xa5: ['f64_max', 'bin', 'the larger (a NaN wins, +0 above -0)'],
};
const F64_NARGS = { bin: 4, un: 2, cmp: 4 };
// a double's bits as its decimal value, for the comment by a constant
const f64text = (v) => {
  const b = Buffer.alloc(8); b.writeBigInt64LE(v); const d = b.readDoubleLE(0);
  if (Number.isNaN(d)) return 'NaN';
  if (Object.is(d, -0)) return '-0.0';
  if (!isFinite(d)) return d > 0 ? 'infinity' : '-infinity';
  const t = String(d); return /[.e]/.test(t) ? t : t + '.0';
};
// C's maths library (libm), called by name: those f64.nb answers are
// called there straight away (name -> [f64.nb function, number of
// doubles, what]); fmin/fmax (C's rule: a NaN is passed over) are written
// in NB below (BUILTINS); the rest wait for part 6 (libc).
const LIBM = {
  fmod: ['f64_rem', 2, 'fmod: the remainder of a / b, exact, with the sign of a'],
  round: ['f64_round_away', 1, 'round: the nearest whole number, halves away from zero'],
  sqrt: ['f64_sqrt', 1, 'sqrt'], floor: ['f64_floor', 1, 'floor'], ceil: ['f64_ceil', 1, 'ceil'],
  trunc: ['f64_trunc', 1, 'trunc'], rint: ['f64_nearest', 1, 'rint: halves to the even one'],
  nearbyint: ['f64_nearest', 1, 'nearbyint: halves to the even one'], fabs: ['f64_abs', 1, 'fabs'],
};
// C's maths library beyond those: ONE shared module, libm.nb (musl's libm
// translated by this pipeline, tools/pipeline/libc/libm): a call goes to
// libm_<name> through the kernel, a double result's high word then from
// libm__hi(). Only functions of plain values are there (a function that
// writes through a pointer, frexp modf ..., is translated into the
// module itself from tools/pipeline/libc/src/math).
const LIBM_SHARED = new Set(('acos acosh asin asinh atan atan2 atanh cbrt cos cosh erf erfc exp exp2 expm1 fdim hypot ' +
  'log log10 log1p log2 logb pow remainder sin sinh tan tanh tgamma nextafter ilogb ' +
  'acosf asinf atanf atan2f cbrtf cosf coshf expf exp2f expm1f hypotf logf log10f log1pf log2f powf sinf sinhf tanf tanhf').split(' '));
const LIBM_LATER = new Set(('pow exp exp2 expm1 log log2 log10 log1p sin cos tan asin acos atan atan2 sinh cosh tanh ' +
  'asinh acosh atanh hypot cbrt ldexp frexp modf scalbn erf erfc tgamma lgamma fdim fma remainder nextafter ' +
  'lround llround lrint llrint ilogb logb').split(' '));

// ── deep nests laid out as parts (part 5) ───────────────────────────
// NB allows 32 open blocks in a function (the interpreter's NB_MAX_NEST).
// C nests deeper than that in two ways: a switch (clang: one block a
// case; a chain of them, laid flat above) and plain nesting (loops in
// loops in ifs: each C loop is one or two blocks). When a function is
// still too deep, the deepest parts of it (a "region": one block, loop or
// if with what is inside) are laid out as PARTS: a loop that runs one
// part at a time, a number (`__stN`) saying which part runs next, found
// by halving (a compare a level), so a region is at most about 2 + log2
// (parts) deep inside, however deep the C was. Each loop's start, each
// else, and each place after an if or after a block that a branch leaves
// to, starts a part; going there sets the number and goes round the loop.
// Values the WebAssembly had on its stack across such a place are kept in
// locals (`__s0`, `__s1` ...; `__sf0` for a float) on the way. Shallow
// code inside a region stays as it was (NB blocks, ifs and loops). Tried
// level by level (each lays out more), only when the plain translation is
// too deep: the deepest regions first, from 12 levels down, then 6, 2, 0.
const REGION_LIMIT = 24;                        // aim: no more than this deep before a region is laid out
// a test of the parts themselves: W2NB_PARTS=L (1-4) lays out every
// function at level L at least, as if each were too deep (tests/pipeline/
// run.sh with it: every program must still give C's answers)
const ctx_force = +(process.env.W2NB_PARTS || 0);
const LEVELS = [null, { T: 12, keep: 3 }, { T: 6, keep: 2 }, { T: 2, keep: 1 }, { T: 0, keep: 0 }];
function forCtl(list, fn) {
  for (const it of list) {
    if (!it.ctl) continue;
    fn(it);
    forCtl(it.body, fn); if (it.els) forCtl(it.els, fn);
  }
}
function prepRegion(root, keep) {
  forCtl([root], (x) => { delete x.flat; });
  forCtl([root], (x) => { x.conv = x === root || depthOf([x]) > keep; });
  root.region = true;
}
function pickRegions(list, d, lv) {
  for (const it of list) {
    if (!it.ctl) continue;
    if (d + depthOf([it]) <= (ctx_force ? 0 : REGION_LIMIT)) continue;
    if (it.flat) {   // a chain laid flat: its pieces sit inside its block, a group if and a guard if
      const ch = it.flat;
      if (d >= lv.T) { prepRegion(it, lv.keep); continue; }
      for (let j = 1; j < ch.length; j++) pickRegions(ch[j - 1].body.slice(1), d + 3, lv);
      pickRegions(ch[ch.length - 1].body, d + 1, lv);
      continue;
    }
    if (d >= lv.T) { prepRegion(it, lv.keep); continue; }
    pickRegions(it.body, d + 1, lv); if (it.els) pickRegions(it.els, d + 1, lv);
  }
}
// the blocks, loops and ifs some branch goes to
function targetsOf(list, into) {
  for (const it of list) {
    if (it.ctl) { targetsOf(it.body, into); if (it.els) targetsOf(it.els, into); continue; }
    if (it.op === 0x0c || it.op === 0x0d) into.add(it.t);
    if (it.op === 0x0e) { for (const t of it.ts) into.add(t); into.add(it.def); }
  }
  return into;
}

// ── one function ────────────────────────────────────────────────────
// opts.level: 0 the plain translation; 1-4 lay deep regions out as parts
// (LEVELS); opts.plan: the parts' order from a first pass at that level
// (region number -> the parts' keys in the order they start)
function translateFunction(ctx, fi, opts) {
  opts = opts || { level: 0, plan: null };
  const m = ctx.m, code = m.codes[fi], type = m.types[m.funcs[fi]];
  const all = type.params.concat(code.locals);
  for (const t of all) if (!okType(t)) throw new Error(NOTYET(t) + ' in a parameter or local');
  for (const t of type.results) if (!okType(t)) throw new Error(NOTYET(t) + ' as the result');
  if (type.results.length > 1) throw new Error('several results (multi-value)');
  const ret = type.results[0] || null;
  if (is64(ret)) ctx.needHi = true;
  const retEnd = ret ? [ret === F ? F : I] : [];    // what NB's function leaves: an i64's low half (its high half in __hi)
  const root = decode(code.body, code.base, m.types);
  if (depthOf(root.body) > FLAT_AT) markChains(root.body);
  if (opts.level) pickRegions(root.body, 0, LEVELS[opts.level]);
  const targeted = targetsOf(root.body, new Set());

  // names: from the C (DWARF), else p0 / l0
  const sub = ctx.subOf(code);
  const names = [];
  const used = new Set();
  for (let i = 0; i < all.length; i++) {
    let nm = null;
    const wn = m.localNames[ctx.nImp + fi];
    if (wn && wn[i]) nm = wn[i];
    else if (sub && sub.locals[i] && sub.locals[i].length) nm = sub.locals[i].slice(0, 3).join('_');
    else if (sub && i < type.params.length && sub.params[i] && sub.params[i].name) nm = sub.params[i].name;
    nm = nm ? ident(nm) : (i < type.params.length ? 'p' + i : 'l' + (i - type.params.length));
    if (/^__/.test(nm)) nm = nm.replace(/^_+/, '');
    if (!nm) nm = 'v' + i;
    let u = nm, k = 2;
    const taken = (x) => used.has(x) || (is64(all[i]) && (used.has(x + '_lo') || used.has(x + '_hi')));
    while (taken(u)) u = nm + '_' + k++;
    used.add(u); names.push(u);
    if (is64(all[i])) { used.add(u + '_lo'); used.add(u + '_hi'); }
  }
  const scratch = new Map();          // name -> type
  const S = (nm, t) => { scratch.set(nm, t || I); return nm; };

  const out = [];
  let stk = [];                       // the operand stack (types); the checker's count while reach is 0
  let reach = true;
  let cterm = 0;                      // the checker's "after a terminator"
  const nb = [];                      // open NB blocks
  const wf = new Map();               // WASM block node -> its frame
  let maxDepth = 0;
  let lastLine = -1;
  const E = (s) => out.push('  ' + '  '.repeat(nb.length) + s);
  const C = (s) => E('// ' + s);
  const eqStack = (a, b) => a.length === b.length && a.every((t, i) => t === b[i]);
  const pop = (ts) => {
    for (let i = ts.length - 1; i >= 0; i--) {
      if (!stk.length) throw new Error('internal: the operand stack ran empty');
      stk.pop();
    }
  };
  const op = (text, pops, pushes) => { E(text); pop(pops); for (const t of pushes) { consts[stk.length] = null; stk.push(t); } };
  // constants pushed (stack position -> {line, v, at}), for an invoke_*
  // whose function pointer is a constant (part 8): valid while no block
  // opened, closed or left since (blockOps) and nothing else was pushed there
  const consts = [];
  let blockOps = 0;
  const dummy = (t) => (t === F ? 'pushf 0.0' : 'push 0');
  // lines that never run, so the checker counts the stack the end needs
  const padTo = (want) => {
    let k = 0;
    while (k < stk.length && k < want.length && stk[k] === want[k]) k++;
    if (k === stk.length && k === want.length) return;
    C('(never runs: keeps the checker\'s count of the stack)');
    while (stk.length > k) { E('drop'); stk.pop(); }
    for (let i = k; i < want.length; i++) { E(dummy(want[i])); stk.push(want[i]); }
  };
  const openNB = (kind, outStack, note) => {
    blockOps++;
    if (kind === 'if') pop([I]);
    if (nb.length >= NEST_MAX) throw new Error('nested deeper than ' + NEST_MAX + ' blocks even after laying switches flat');
    E(kind + (note ? '    // ' + note : ''));
    const fr = { kind, stackIn: stk.slice(), savedTerm: cterm, outStack: outStack || stk.slice(), targeted: false,
                 thenFell: false, thenBareTerm: false };
    nb.push(fr); maxDepth = Math.max(maxDepth, nb.length);
    cterm = 0;
    return fr;
  };
  const elseNB = (fr) => {
    blockOps++;
    if (!reach && !cterm) padTo(fr.outStack);
    fr.thenFell = reach; fr.thenBareTerm = !!cterm;
    nb.pop(); E('else'); nb.push(fr);
    fr.kind = 'else'; stk = fr.stackIn.slice(); cterm = 0; reach = true;
  };
  const endNB = (fr) => {
    blockOps++;
    if (nb[nb.length - 1] !== fr) throw new Error('internal: blocks out of order');
    if (!reach && !cterm) padTo(fr.outStack);
    nb.pop(); E('end');
    // the checker's rule at end
    let restored = fr.savedTerm;
    if (fr.kind === 'if' && cterm) stk = fr.stackIn.slice();
    if (fr.kind === 'else' && fr.thenBareTerm && cterm) restored = 1;
    const wasReach = reach;
    reach = fr.kind === 'loop' ? wasReach : (wasReach || fr.targeted || fr.kind === 'if' || (fr.kind === 'else' && fr.thenFell));
    cterm = restored;
    if (reach && (!eqStack(stk, fr.outStack) || cterm)) throw new Error('internal: the checker would count ' + stk.length + ' values where there are ' + fr.outStack.length);
    if (reach) stk = fr.outStack.slice();
  };
  const rel = (fr) => { const i = nb.indexOf(fr); if (i < 0) throw new Error('internal: branch to a closed block'); return nb.length - 1 - i; };
  // a terminator: jump to fr, or return (fr null)
  const terminate = (fr) => {
    blockOps++;
    const T = nb[nb.length - 1];
    const bare = !T || T.kind === 'if' || (!(T.kind === 'else' && T.thenBareTerm) && eqStack(stk, T.outStack));
    if (fr) {
      if (fr.kind !== 'loop') fr.targeted = true;
      if (bare) E('jump ' + rel(fr));
      else { E('push 1'); E('branch ' + rel(fr) + '    // (always: a jump the checker can follow)'); }
    } else {
      if (bare) E('return');
      else {
        if (nb.length >= NEST_MAX) throw new Error('nested deeper than ' + NEST_MAX + ' blocks');
        E('push 1'); E('if    // (always: a return the checker can follow)'); E('  return'); E('end');
        maxDepth = Math.max(maxDepth, nb.length + 1);
      }
    }
    reach = false; cterm = bare ? 1 : 0;
  };
  // setjmp/longjmp (part 8): after a call that can reach longjmp, leave
  // at once while __THREW__ (Emscripten's flag, in memory) is set: the
  // way out, function by function, to the invoke_* the jump is caught in
  const unwind = () => {
    op('push 0  load ' + ctx.sjlj.addr + '    // __THREW__: a longjmp on its way out? then leave (setjmp/longjmp)', [], [I]);
    const w = openNB('if', null);
    if (ret) op(dummy(retEnd[0]) + '    // (a value nobody reads)', [], [retEnd[0]]);
    else dropUnder(0, stk.length);
    terminate(null);
    endNB(w);
  };
  // an invoke_* whose function pointer is a constant (LLVM wraps every
  // call in a function with a setjmp, direct calls too): the function
  // called by its name, the C stack pointer kept around it, as invoke_*
  // does; the `push SLOT` line becomes a comment. One frame instead of
  // three (invoke, dispatch, the function), which NB's 256-deep calls need
  const invokeDirect = (t) => {
    const at = stk.length - slotsOf(t.params).length;
    const c = consts[at];
    if (!c || c.at !== blockOps || at < 0) return false;
    const f = ctx.slots.get(c.v);
    if (f === undefined || f === null) return false;
    const callee = { params: t.params.slice(1), results: t.results.slice() };
    if (JSON.stringify(ctx.typeOfFn(f)) !== JSON.stringify(callee)) return false;
    const fim = f < ctx.nImp ? m.imports[f] : null;
    if (fim && (BUILTINS[fim.name] || isInvoke(fim) || ((!fim.mod || fim.mod === 'env') && (LIBM[fim.name] || LIBM_SHARED.has(fim.name) || LIBM_LATER.has(fim.name))))) return false;
    if (fim && is64(t.results[0])) return false;
    out[c.line] = out[c.line].replace(/push (-?\d+)$/, '// (slot $1: ' + ctx.fname(f) + ', called below by name)');
    stk.splice(at, 1); consts.splice(at, 1);
    const sp = S('__invoke_sp');
    E('global_get __stack_pointer  set ' + sp + '    // invoke: the C stack pointer kept (setjmp/longjmp)');
    if (is64(t.results[0])) { ctx.needHi = true; op('call ' + ctx.fname(f) + '  global_get __hi    // a 64-bit result: low, then high', slotsOf(callee.params), [L, H]); }
    else op('call ' + ctx.fname(f), slotsOf(callee.params), t.results);
    E('get ' + sp + '  global_set __stack_pointer');
    return true;
  };
  const tmpFor = (t, j) => S((t === F ? '__tf' : '__ti') + (j ? j + 1 : ''), t === F ? F : I);
  // drop `extras` values from under the top `keep` ones
  const dropUnder = (keep, extras) => {
    if (extras <= 0) return;
    if (keep === 0) { for (let i = 0; i < extras; i++) op('drop', [stk[stk.length - 1]], []); return; }
    const kept = stk.slice(stk.length - keep), tmps = kept.map((t, j) => tmpFor(t, keep - 1 - j));
    for (let j = keep - 1; j >= 0; j--) op('set ' + tmps[j], [kept[j]], []);
    for (let i = 0; i < extras; i++) op('drop', [stk[stk.length - 1]], []);
    for (let j = 0; j < keep; j++) op('get ' + tmps[j], [], [kept[j]]);
  };
  // a 64-bit result's high half into __hi before NB's return (the low half is returned)
  const hiOut = () => { if (is64(ret)) op('global_set __hi    // the high half of the result', [H], []); };
  // a branch to WASM label `t` (a node or 'func'); cond: the condition is on the stack
  const branchTo = (t, cond) => {
    if (t === 'func') {
      if (cond) {
        const w = openNB('if', null);
        if (!ret) dropUnder(0, stk.length);
        hiOut();
        terminate(null);
        endNB(w);
      } else {
        if (!ret) dropUnder(0, stk.length);
        hiOut();
        terminate(null);
      }
      return;
    }
    const f = wf.get(t);
    if (!f) throw new Error('internal: branch to an unknown block');
    if (f.state) return transfer(f, cond);
    const arity = f.label.length;
    if (f.flat) {   // a block of a chain laid flat: say where to go on, leave the chain's block
      const go = () => { dropUnder(0, stk.length - f.entryH); op('push ' + f.j, [], [I]); op('set ' + f.chain.s, [I], []); terminate(f.chain.exit); };
      if (cond) { const w = openNB('if', null); go(); endNB(w); } else go();
      return;
    }
    const extras = stk.length - (cond ? 1 : 0) - (f.entryH + arity);
    if (cond && extras === 0) {
      pop([I]); E('branch ' + rel(f.nb)); if (f.nb.kind !== 'loop') f.nb.targeted = true;
      return;
    }
    if (cond) { const w = openNB('if', null); dropUnder(arity, extras); terminate(f.nb); endNB(w); return; }
    dropUnder(arity, extras);
    terminate(f.nb);
  };
  const lineAt = (off) => ctx.lineAt(off);
  // the C line a statement comes from, said where the stack is back at
  // its block's base (between statements, not inside an expression)
  let pending = null;
  const note = (it, cond) => {
    const L = lineAt(it.off);
    if (L && L.line && L.line !== lastLine) { pending = L; lastLine = L.line; }
    const base = nb.length ? nb[nb.length - 1].stackIn.length : 0;
    if (pending && stk.length - (cond ? 1 : 0) <= base) {
      const text = ctx.srcLine(pending.file, pending.line);
      C(pending.file + ':' + pending.line + (text ? '  ' + text : ''));
      pending = null;
    }
  };

  const emitBody = (list) => {
    for (const it of list) {
      if (!reach) return;
      if (it.ctl) emitCtl(it); else emitOp(it);
    }
  };
  const emitCtl = (it) => {
    note(it, it.ctl === 'if');
    if (it.region) return emitRegion(it);
    if (it.flat) return emitFlat(it);
    const entry = it.ctl === 'if' ? stk.slice(0, -1) : stk.slice();
    const outStack = entry.concat(slotsOf(it.bt));
    // `block  ... cond br_if 0  rest  end` (C's "if (!cond) { rest }") reads
    // better as `... cond eqz if rest end`: the same depth, the same end
    const k = it.ctl === 'block' && !it.bt.length ? it.body.findIndex((x) => x.ctl || [0x0c, 0x0d, 0x0e, 0x0f, 0x00].includes(x.op)) : -1;
    if (k >= 0 && it.body[k].op === 0x0d && it.body[k].t === it) {
      emitBody(it.body.slice(0, k));
      if (!reach) return;
      if (stk.length === entry.length + 1) {
        note(it.body[k], true);
        op('eqz', [I], [I]);
        const fr = openNB('if', entry);
        wf.set(it, { nb: fr, entryH: entry.length, label: [] });
        emitBody(it.body.slice(k + 1));
        endNB(fr);
        return;
      }
      const fr = openNB('block', outStack);
      wf.set(it, { nb: fr, entryH: entry.length, label: [] });
      emitBody(it.body.slice(k));
      endNB(fr);
      return;
    }
    const fr = openNB(it.ctl, outStack);
    wf.set(it, { nb: fr, entryH: entry.length, label: it.ctl === 'loop' ? [] : slotsOf(it.bt) });
    emitBody(it.body);
    if (it.els) elseNB(fr), emitBody(it.els);
    else if (it.ctl === 'if' && it.bt.length) throw new Error('an if with a result and no else');
    endNB(fr);
  };
  // ── a region laid out as parts (see "deep nests" above) ──
  let regionN = 0;
  const planOut = new Map();
  const where = (it) => { const l = lineAt(it.off); return l && l.line ? l.file + ':' + l.line : 'byte ' + it.off; };
  const keyOf = (it, k) => it.off + k;
  const idOf = (R, key) => {
    if (R.ids.has(key)) return R.ids.get(key);
    if (opts.plan) throw new Error('internal: a part the first pass did not see');
    return '?';
  };
  const spill = (k, t) => S((t === F ? '__sf' : '__s') + k, t === F ? F : I);
  // go to part f (a wf entry with .state): the label's values kept, the
  // rest above it dropped, everything above the region's base into the
  // spill locals, then round the loop
  const transfer = (f, cond) => {
    const R = f.region;
    let w = null;
    if (cond) w = openNB('if', null);
    const arity = f.label.length, extras = stk.length - (f.entryH + arity);
    if (extras < 0) throw new Error('internal: a branch to a part with too few values');
    dropUnder(arity, extras);
    for (let k = stk.length - 1; k >= R.base; k--) op('set ' + spill(k - R.base, stk[k]), [stk[k]], []);
    op('push ' + idOf(R, f.key), [], [I]); op('set ' + R.st, [I], []);
    terminate(R.loop);
    R.refs.add(f.key);
    if (w) endNB(w);
  };
  // a part starts: (pass 2) the halving ifs down to it; its values back from the spill locals
  const startLeaf = (R, f, first) => {
    if (!first && reach) throw new Error('internal: a part starts where the one before runs on');
    let id;
    if (!opts.plan) {
      if (R.leafIf) endNB(R.leafIf);
      id = R.keys.length; R.keys.push(f.key); R.ids.set(f.key, id);
      op('get ' + R.st, [], [I]); op('push ' + id, [], [I]); op('eq', [I, I], [I]);
      R.leafIf = openNB('if', R.entry);
    } else {
      id = R.ids.get(f.key);
      if (id !== R.next) throw new Error('internal: parts out of order');
      R.next++;
      while (R.tree.length && id >= R.tree[R.tree.length - 1].hi) { const t = R.tree.pop(); endNB(t.fr); R.range = t.rest; }
      while (R.range[1] - R.range[0] > 1) {
        const [lo, hi] = R.range, B = lo + ((hi - lo) >> 1);
        op('get ' + R.st, [], [I]); op('push ' + B, [], [I]); op('lt_u', [I, I], [I]);
        const fr = openNB('if', R.entry, B - lo === 1 ? 'part ' + lo : 'parts ' + lo + ' to ' + (B - 1));
        R.tree.push({ fr, hi: B, rest: [B, hi] });
        R.range = [lo, B];
      }
    }
    reach = true; cterm = 0; stk = R.entry.slice();
    C('part ' + id + ': ' + f.desc + (f.want.length ? ' (its values from ' + f.want.map((t, k) => spill(k, t)).join(' ') + ')' : ''));
    f.want.forEach((t, k) => op('get ' + spill(k, t), [], [t]));
  };
  const emitRegionBody = (list) => {
    for (const it of list) {
      if (!reach) return;
      if (it.ctl && it.conv) emitConv(it); else if (it.ctl) emitCtl(it); else emitOp(it);
    }
  };
  let curR = null;
  const emitConv = (it) => {
    note(it, it.ctl === 'if');
    const R = curR;
    const entry = it.ctl === 'if' ? stk.slice(0, -1) : stk.slice();
    const res = slotsOf(it.bt), mid = entry.slice(R.base);
    const part = (k, label, want, desc) => ({ state: true, region: R, key: keyOf(it, k), entryH: entry.length, label, want, desc });
    if (it.ctl === 'block') {
      if (!targeted.has(it)) { emitRegionBody(it.body); return; }   // never left by a branch: its code runs on in this part
      const fe = part('e', res, mid.concat(res), 'after the block at ' + where(it));
      wf.set(it, fe);
      emitRegionBody(it.body);
      if (reach) transfer(fe, false);
      wf.delete(it);
      if (R.refs.has(fe.key)) startLeaf(R, fe); else reach = false;
      return;
    }
    if (it.ctl === 'loop') {
      if (!targeted.has(it)) { emitRegionBody(it.body); return; }   // never branched back to: runs once, in this part
      const fs = part('s', [], mid, 'the loop at ' + where(it));
      wf.set(it, fs);
      transfer(fs, false);
      startLeaf(R, fs);
      emitRegionBody(it.body);
      wf.delete(it);
      return;
    }
    // if: the then-part runs on here; not taken: the else part (or after)
    const fe = part('e', res, mid.concat(res), 'after the if at ' + where(it));
    const fl = it.els ? part('l', [], mid, 'the else of the if at ' + where(it)) : fe;
    if (!it.els && res.length) throw new Error('an if with a result and no else');
    op('eqz', [I], [I]);
    transfer(fl, true);
    wf.set(it, fe);
    emitRegionBody(it.body);
    if (reach) transfer(fe, false);
    if (it.els) {
      startLeaf(R, fl);
      emitRegionBody(it.els);
      if (reach) transfer(fe, false);
    }
    wf.delete(it);
    if (R.refs.has(fe.key)) startLeaf(R, fe); else reach = false;
  };
  const emitRegion = (root) => {
    if (curR) throw new Error('internal: a region in a region');
    const id = ++regionN;
    const isIf = root.ctl === 'if';
    const entry = isIf ? stk.slice(0, -1) : stk.slice();
    const res = slotsOf(root.bt);
    const keys = opts.plan && opts.plan.get(id);
    if (opts.plan && !keys) throw new Error('internal: a region the first pass did not see');
    const R = { id, base: entry.length, entry, st: S('__st' + id), keys: [], refs: new Set(),
                ids: new Map(keys ? keys.map((k, i) => [k, i]) : []), next: 0, tree: [], range: [0, keys ? keys.length : 0],
                loop: null, leafIf: null };
    C('the ' + root.ctl + ' at ' + where(root) + ' is nested too deep for NB (32 blocks): laid out as parts,');
    C('one at a time in a loop; `' + R.st + '` says which part runs next (found by halving)');
    const XN = {};
    const exitTo = { nb: null, entryH: R.base, label: res };
    const first = { state: true, region: R, key: keyOf(root, '0'), entryH: R.base, label: [], want: [], desc: 'the ' + root.ctl + ' at ' + where(root) };
    const thenP = { ...first, key: keyOf(root, 't'), desc: 'the if at ' + where(root) + ', taken' };
    const elseP = { ...first, key: keyOf(root, 'l'), desc: root.els ? 'the else of the if at ' + where(root) : 'the if at ' + where(root) + ', not taken' };
    if (isIf) {
      const c = S('__c');
      op('set ' + c, [I], []);
      op('push ' + idOf(R, thenP.key), [], [I]); op('push ' + idOf(R, elseP.key), [], [I]); op('get ' + c, [], [I]);
      op('select    // taken: the first part, else the second', [I, I, I], [I]);
    } else op('push ' + idOf(R, root.ctl === 'loop' ? keyOf(root, 's') : first.key), [], [I]);
    op('set ' + R.st, [I], []);
    const X = openNB('block', entry.concat(res));
    exitTo.nb = X;
    wf.set(XN, exitTo);
    R.loop = openNB('loop', entry);
    curR = R;
    if (root.ctl === 'block') {
      wf.set(root, exitTo);
      startLeaf(R, first, true);
      emitRegionBody(root.body);
      if (reach) branchTo(root, false);
    } else if (root.ctl === 'loop') {
      const fs = { ...first, key: keyOf(root, 's'), desc: 'the loop at ' + where(root) };
      wf.set(root, fs);
      // the loop starts as part 0, so no branch is needed to get there
      startLeaf(R, fs, true);
      emitRegionBody(root.body);
      if (reach) branchTo(XN, false);
    } else {
      wf.set(root, exitTo);
      startLeaf(R, thenP, true);
      emitRegionBody(root.body);
      if (reach) branchTo(root, false);
      startLeaf(R, elseP);
      if (root.els) emitRegionBody(root.els);
      if (reach) branchTo(root, false);
    }
    if (R.leafIf) endNB(R.leafIf);
    while (R.tree.length) endNB(R.tree.pop().fr);
    // past the last part nothing runs (every part ends by going on); the
    // checker cannot know that the halving always finds a part
    if (reach) { C('(never runs: every part above goes on elsewhere)'); terminate(R.loop); }
    curR = null;
    wf.delete(root); wf.delete(XN);
    endNB(R.loop);
    endNB(X);
    if (opts.plan && R.next !== keys.length) throw new Error('internal: a part the first pass saw is missing');
    planOut.set(id, R.keys);
  };

  // B1 .. Bk, each the first thing in the one before: one block X for
  // the innermost body, then each Bj's rest under `if s >= j`
  const emitFlat = (head) => {
    const chain = head.flat, k = chain.length;
    const s = S('__go' + (ctx.flatN = (ctx.flatN || 0) + 1));
    const entry = stk.slice();
    const info = { s, exit: null };
    C('a switch laid flat (' + k + ' nested blocks in the WebAssembly): `' + s + '` says which case code runs next');
    op('push ' + k, [], [I]); op('set ' + s, [I], []);
    for (let j = 0; j < k; j++) wf.set(chain[j], { flat: true, j: j + 1, chain: info, entryH: entry.length, label: [] });
    const X = openNB('block', entry); info.exit = X;
    emitBody(chain[k - 1].body);
    endNB(X);
    wf.delete(chain[k - 1]);
    // the codes after each inner block, innermost first, in groups
    const codes = [];
    for (let j = k; j >= 2; j--) codes.push({ j, list: chain[j - 2].body.slice(1) });
    // in groups, each under one `if` (and big switches groups of groups:
    // GROUP_LEVELS), so a case passes about levels * root(cases) tests on
    // its way, not one a case before it
    const L = groupLevels(codes.length), g = Math.ceil(Math.pow(codes.length, 1 / L) - 1e-9);
    const emitGroup = (list, lv) => {
      if (lv === 1 || list.length <= g) {
        for (const c of list) {
          if (!reach) break;
          if (c.list.length) {
            op('get ' + s, [], [I]); op('push ' + c.j, [], [I]); op('ge', [I, I], [I]);
            const Gd = openNB('if', entry, 'go ' + c.j + ': the code after the ' + c.j + '. block of the chain');
            info.exit = Gd;
            emitBody(c.list);
            endNB(Gd);
          }
          wf.delete(chain[c.j - 2]);
        }
        return;
      }
      const size = Math.ceil(list.length / g);
      for (let a = 0; a < list.length && reach; a += size) {
        const grp = list.slice(a, a + size);
        const lo = grp[grp.length - 1].j;
        op('get ' + s, [], [I]); op('push ' + lo, [], [I]); op('ge', [I, I], [I]);
        const G = openNB('if', entry, 'cases ' + grp[0].j + ' to ' + lo);
        emitGroup(grp, lv - 1);
        endNB(G);
      }
    };
    emitGroup(codes, L);
    for (const b of chain) wf.delete(b);
  };
  const emitOp = (it) => {
    const o = it.op;
    if (it.off !== undefined) note(it);
    if (SIMPLE[o]) { const [t, a, b] = SIMPLE[o]; op(t, a, b); return; }
    if (HELPED[o]) { const [h, a, b] = HELPED[o]; ctx.helpers.add(h); op('call __nb_' + h, a, b); return; }
    if (LOADS[o]) { const [t, ty] = LOADS[o]; op(t + (it.moff ? ' ' + it.moff : ''), [I], [ty]); return; }
    if (STORES[o]) { const [t, ty] = STORES[o]; op(t + (it.moff ? ' ' + it.moff : ''), [I, ty], []); return; }
    if (emitI64(it)) return;
    if (emitF64(it)) return;
    switch (o) {
      case 0x00: C('unreachable: C said this never happens; NB traps (divide by 0)');
        op('push 1', [], [I]); op('push 0', [], [I]); op('div', [I, I], [I]); op('drop', [I], []);
        reach = false; cterm = 0; return;
      case 0x0c: branchTo(it.t, false); return;
      case 0x0d: branchTo(it.t, true); return;
      case 0x0e: return brTable(it);
      case 0x0f: branchTo('func', false); return;
      case 0x10: {
        const t = ctx.typeOfFn(it.fn);
        for (const x of t.params.concat(t.results)) if (!okType(x)) throw new Error('calls ' + ctx.fname(it.fn) + ', which takes or gives ' + NOTYET(x));
        const im = it.fn < ctx.nImp ? m.imports[it.fn] : null;
        const lib = im && (!im.mod || im.mod === 'env') && LIBM[im.name];
        if (lib && t.params.length === lib[1] && t.params.every((x) => x === 'f64') && t.results[0] === 'f64') {
          useF(lib[0], 2 * lib[1]); useF('f64_hi', 0);
          op('call ' + lib[0] + '  call f64_hi    // C\'s ' + lib[2] + ' (double), from f64.nb', slotsOf(t.params), [L, H]);
          return;
        }
        if (im && (!im.mod || im.mod === 'env') && LIBM_SHARED.has(im.name)) {
          const fn = 'libm_' + im.name;
          const r64 = is64(t.results[0]);
          ctx.libm.set(fn, '// extern ' + (t.results.length ? (r64 ? I : t.results[0]) : 'void') + ' ' + fn + '(' +
            t.params.map((x) => (is64(x) ? 'i32, i32' : x)).join(', ') + ')');
          if (r64) ctx.libm.set('libm__hi', '// extern i32 libm__hi()');
          op('call ' + fn + (r64 ? '  call libm__hi' : '') + '    // C\'s ' + im.name + ', from libm.nb (musl\'s, translated)',
             slotsOf(t.params), r64 ? [L, H] : t.results);
          return;
        }
        if (im && (!im.mod || im.mod === 'env') && LIBM_LATER.has(im.name))
          throw new Error('calls ' + im.name + ', from C\'s maths library: not yet, part 6 (libc)');
        const fpArg = im && ctx.fnPtrParams(im.name);
        if (fpArg) throw new Error('passes a C function pointer to ' + im.name + ' (its parameter ' + fpArg + '), a function in another ' +
          'module: a function pointer is a slot in THIS module\'s table and means nothing there (not translated; part 5)');
        if (im && isInvoke(im) && invokeDirect(t)) return;
        const inside = !im || BUILTINS[im.name] || isInvoke(im);
        if (is64(t.results[0])) {
          const getHi = inside ? 'global_get __hi' : 'call ' + ctx.importHi(it.fn);
          if (inside) ctx.needHi = true;
          op('call ' + ctx.fname(it.fn) + '  ' + getHi + '    // a 64-bit result: low, then high', slotsOf(t.params), [L, H]);
        } else op('call ' + ctx.fname(it.fn), slotsOf(t.params), t.results);
        if (ctx.sjlj && ctx.sjlj.throws.has(it.fn)) unwind();
        return;
      }
      case 0x11: {
        if (it.table !== 0) throw new Error('a call through table ' + it.table + ': only table 0 (C\'s function pointers) is translated');
        const t = m.types[it.type];
        for (const x of t.params.concat(t.results)) if (!okType(x)) throw new Error('a call through a pointer with ' + NOTYET(x));
        ctx.needDispatch.add(it.type);
        if (is64(t.results[0])) {
          ctx.needHi = true;
          op('call __nb_dispatch_' + it.type + '  global_get __hi    // a 64-bit result: low, then high', slotsOf(t.params).concat([I]), [L, H]);
        } else op('call __nb_dispatch_' + it.type, slotsOf(t.params).concat([I]), t.results);
        if (ctx.sjlj && ctx.sjlj.throwsType(it.type)) unwind();
        return;
      }
      case 0x1a:
        if (stk[stk.length - 1] === H) { op('drop  drop    // a 64-bit value', [L, H], []); return; }
        op('drop', [stk[stk.length - 1]], []); return;
      case 0x1b: {
        const t = stk[stk.length - 2];
        if (t === H) {
          const c = S('__c'), bl = S('__ylo'), bh = S('__yhi'), ah = S('__xhi');
          op('set ' + c + '  set ' + bh + '  set ' + bl + '  set ' + ah + '  get ' + bl + '  get ' + c + '  select  get ' + ah +
             '  get ' + bh + '  get ' + c + '  select    // select of two 64-bit values, half by half', [L, H, L, H, I], [L, H]);
          return;
        }
        op('select', [t, t, I], [t]); return;
      }
      case 0x20:
        if (is64(all[it.idx])) { op('get ' + names[it.idx] + '_lo  get ' + names[it.idx] + '_hi', [], [L, H]); return; }
        op('get ' + names[it.idx], [], [all[it.idx]]); return;
      case 0x21:
        if (is64(all[it.idx])) { op('set ' + names[it.idx] + '_hi  set ' + names[it.idx] + '_lo', [L, H], []); return; }
        op('set ' + names[it.idx], [all[it.idx]], []); return;
      case 0x22:
        if (is64(all[it.idx])) {
          op('set ' + names[it.idx] + '_hi  tee ' + names[it.idx] + '_lo  get ' + names[it.idx] + '_hi', [L, H], [L, H]); return;
        }
        op('tee ' + names[it.idx], [all[it.idx]], [all[it.idx]]); return;
      case 0x23: {
        const g = ctx.global(it.idx);
        if (is64(g.t)) { op('global_get ' + g.name + '_lo  global_get ' + g.name + '_hi', [], [L, H]); return; }
        op('global_get ' + g.name, [], [g.t]); return;
      }
      case 0x24: {
        const g = ctx.global(it.idx);
        if (is64(g.t)) { op('global_set ' + g.name + '_hi  global_set ' + g.name + '_lo', [L, H], []); return; }
        op('global_set ' + g.name, [g.t], []); return;
      }
      case 0x2c: case 0x2e: {   // load8_s, load16_s
        const sh = o === 0x2c ? 24 : 16;
        op((o === 0x2c ? 'load8' : 'load16') + (it.moff ? ' ' + it.moff : ''), [I], [I]);
        op('push ' + sh, [], [I]); op('shl', [I, I], [I]); op('push ' + sh, [], [I]); op('shr', [I, I], [I]); return;
      }
      case 0xc0: case 0xc1: {
        const sh = o === 0xc0 ? 24 : 16;
        op('push ' + sh, [], [I]); op('shl', [I, I], [I]); op('push ' + sh, [], [I]); op('shr', [I, I], [I]); return;
      }
      case 0x3f: op('mem_size', [], [I]); return;
      case 0x40: op('mem_grow', [I], [I]); return;
      case 0x41: op('push ' + it.v, [], [I]); consts[stk.length - 1] = { line: out.length - 1, v: it.v, at: blockOps }; return;
      case 0x43: {
        const t = f32text(it.v);
        if (t) op('pushf ' + t, [], [F]);
        else { ctx.helpers.add('bitsf'); op('push ' + it.v, [], [I]); op('call __nb_bitsf', [I], [F]); }
        return;
      }
      case 0x77: case 0x78: {
        const a = S('__r0'), b = S('__r1');
        op('set ' + b, [I], []); op('set ' + a, [I], []);
        const [x, y] = o === 0x77 ? ['shl', 'shr_u'] : ['shr_u', 'shl'];
        op('get ' + a, [], [I]); op('get ' + b, [], [I]); op(x, [I, I], [I]);
        op('get ' + a, [], [I]); op('push 32', [], [I]); op('get ' + b, [], [I]); op('sub', [I, I], [I]);
        op('push 31', [], [I]); op('and', [I, I], [I]); op(y, [I, I], [I]); op('or', [I, I], [I]);
        return;
      }
      case 0xfc:
        if (it.sub === 0) { ctx.helpers.add('f2i_sat'); op('call __nb_f2i_sat', [F], [I]); return; }
        if (it.sub === 1) { ctx.helpers.add('f2u'); op('call __nb_f2u', [F], [I]); return; }
        if (it.sub === 16 && it.table === 0) {
          // the table never grows (table.grow is not translated), so its size is the one clang gave it
          op('push ' + ctx.tableSize + '    // table.size: the function pointer table\'s slots (it never grows)', [], [I]); return;
        }
        if (it.sub >= 12 && it.sub <= 17) throw new Error(TABLE_OPS[it.sub] + TABLE_WHY);
        throw new Error('op 0xfc ' + it.sub);
      case 0x25: case 0x26: throw new Error((o === 0x25 ? 'table.get' : 'table.set') + TABLE_WHY);
      case 0xd0: case 0xd1: case 0xd2: throw new Error((o === 0xd0 ? 'ref.null' : o === 0xd1 ? 'ref.is_null' : 'ref.func') + TABLE_WHY);
      default: throw new Error(opName(o));
    }
  };
  // the 64-bit ops (see I64CALL above): true if `it` was one
  let lastConst = null;
  const mo = (it, k) => { const v = (it.moff || 0) + (k || 0); return v ? ' ' + v : ''; };
  const sext = 'dup  push 31  shr';       // a low half's sign as the high half
  const emitI64 = (it) => {
    const o = it.op;
    const c = I64CALL[o];
    if (c) {
      const [fn, kind, what] = c;
      ctx.maths.set(fn, I64_NARGS[kind]);
      if (kind === 'cmp') { op('call ' + fn + '    // ' + what + ' (64-bit)', [L, H, L, H], [I]); return true; }
      if (kind === 'count') { op('call ' + fn + '  push 0    // ' + what + ' (64-bit), as a 64-bit number', [L, H], [L, H]); return true; }
      ctx.maths.set('i64_hi', 0);
      if (kind === 'shift') {
        // a constant count just written: only its low half (i64.nb takes the count as one number)
        if (lastConst && lastConst.at === out.length - 1) {
          out[lastConst.at] = out[lastConst.at].replace(/push (-?\d+)  push -?\d+    \/\/ .*$/, 'push $1    // the count');
          pop([H]);
          op('call ' + fn + '  call i64_hi    // ' + what + ' (64-bit)', [L, H, L], [L, H]);
          return true;
        }
        op('drop  call ' + fn + '  call i64_hi    // ' + what + ' (64-bit; the count\'s high half dropped)', [L, H, L, H], [L, H]); return true;
      }
      op('call ' + fn + '  call i64_hi    // ' + what + ' (64-bit)', [L, H, L, H], [L, H]);
      return true;
    }
    switch (o) {
      case 0x42: {
        const [lo, hi] = i64text(it.v64);
        op('push ' + lo + '  push ' + hi + '    // ' + it.v64 + ' (64-bit)', [], [L, H]);
        lastConst = { at: out.length - 1 };
        return true;
      }
      case 0x50: op('or  eqz    // == 0 (64-bit)', [L, H], [I]); return true;
      case 0x83: case 0x84: case 0x85: {
        const w = o === 0x83 ? 'and' : o === 0x84 ? 'or' : 'xor';
        const yl = S('__ylo'), yh = S('__yhi'), xh = S('__xhi');
        op('set ' + yh + '  set ' + yl + '  set ' + xh + '  get ' + yl + '  ' + w + '  get ' + xh + '  get ' + yh + '  ' + w +
           '    // ' + w + ' (64-bit), half by half', [L, H, L, H], [L, H]);
        return true;
      }
      case 0xa7: op('drop    // (32-bit) of a 64-bit value: its low half', [L, H], [I]); return true;
      case 0xac: op(sext + '    // a signed 32-bit value widened to 64 bits', [I], [L, H]); return true;
      case 0xad: op('push 0    // an unsigned 32-bit value widened to 64 bits', [I], [L, H]); return true;
      case 0xc2: op('drop  push 24  shl  push 24  shr  ' + sext + '    // the low 8 bits, sign-extended to 64', [L, H], [L, H]); return true;
      case 0xc3: op('drop  push 16  shl  push 16  shr  ' + sext + '    // the low 16 bits, sign-extended to 64', [L, H], [L, H]); return true;
      case 0xc4: op('drop  ' + sext + '    // the low 32 bits, sign-extended to 64', [L, H], [L, H]); return true;
      case 0x29: {
        const a = S('__a');
        op('tee ' + a + '  load' + mo(it) + '  get ' + a + '  load' + mo(it, 4) + '    // a 64-bit load: low word, high word', [I], [L, H]);
        return true;
      }
      case 0x30: op('load8' + mo(it) + '  push 24  shl  push 24  shr  ' + sext + '    // a signed byte, to 64 bits', [I], [L, H]); return true;
      case 0x31: op('load8' + mo(it) + '  push 0    // a byte, to 64 bits', [I], [L, H]); return true;
      case 0x32: op('load16' + mo(it) + '  push 16  shl  push 16  shr  ' + sext + '    // a signed 16-bit value, to 64 bits', [I], [L, H]); return true;
      case 0x33: op('load16' + mo(it) + '  push 0    // an unsigned 16-bit value, to 64 bits', [I], [L, H]); return true;
      case 0x34: op('load' + mo(it) + '  ' + sext + '    // a signed 32-bit value, to 64 bits', [I], [L, H]); return true;
      case 0x35: op('load' + mo(it) + '  push 0    // an unsigned 32-bit value, to 64 bits', [I], [L, H]); return true;
      case 0x37: {
        const a = S('__a'), vl = S('__ylo'), vh = S('__yhi');
        op('set ' + vh + '  set ' + vl + '  tee ' + a + '  get ' + vl + '  store' + mo(it) + '  get ' + a + '  get ' + vh + '  store' + mo(it, 4) +
           '    // a 64-bit store: low word, high word', [I, L, H], []);
        return true;
      }
      case 0x3c: op('drop  store8' + mo(it) + '    // the low byte of a 64-bit value', [I, L, H], []); return true;
      case 0x3d: op('drop  store16' + mo(it) + '    // the low 16 bits of a 64-bit value', [I, L, H], []); return true;
      case 0x3e: op('drop  store' + mo(it) + '    // the low 32 bits of a 64-bit value', [I, L, H], []); return true;
      default: return false;
    }
  };

  // the double ops (see F64CALL above): true if `it` was one
  const useF = (fn, n) => { ctx.maths.set(fn, n); ctx.usesF64 = true; };
  const emitF64 = (it) => {
    const o = it.op;
    const c = F64CALL[o];
    if (c) {
      const [fn, kind, what] = c;
      useF(fn, F64_NARGS[kind]);
      if (kind === 'cmp') { op('call ' + fn + '    // ' + what + ' (double; false if either is NaN)', [L, H, L, H], [I]); return true; }
      useF('f64_hi', 0);
      op('call ' + fn + '  call f64_hi    // ' + what + ' (double)', kind === 'un' ? [L, H] : [L, H, L, H], [L, H]);
      return true;
    }
    const call1 = (fn, n, text, pops, pushes) => { useF(fn, n); if (/f64_hi/.test(text)) useF('f64_hi', 0); op(text, pops, pushes); return true; };
    const fsub = o === 0xfc ? it.sub : -1;
    if (o === 0xaa || fsub === 2) return call1('f64_to_s32_trunc', 2, 'call f64_to_s32_trunc    // (int) of a double: toward zero (NaN 0, beyond the range its end)', [L, H], [I]);
    if (o === 0xab || fsub === 3) return call1('f64_to_u32_trunc', 2, 'call f64_to_u32_trunc    // (unsigned) of a double: toward zero (NaN and below 0 give 0, beyond the range its end)', [L, H], [I]);
    if (o === 0xb0 || fsub === 6) return call1('f64_to_i64_trunc', 2, 'call f64_to_i64_trunc  call f64_hi    // (long long) of a double: toward zero (NaN 0, beyond the range its end)', [L, H], [L, H]);
    if (o === 0xb1 || fsub === 7) return call1('f64_to_u64_trunc', 2, 'call f64_to_u64_trunc  call f64_hi    // (unsigned long long) of a double: toward zero (NaN and below 0 give 0)', [L, H], [L, H]);
    if (o === 0xae || o === 0xaf || fsub === 4 || fsub === 5) {
      const u = o === 0xaf || fsub === 5;
      ctx.helpers.add('fbits'); useF('f64_from_f32bits', 1);
      return call1(u ? 'f64_to_u64_trunc' : 'f64_to_i64_trunc', 2, 'call __nb_fbits  call f64_from_f32bits  call f64_hi  call ' +
        (u ? 'f64_to_u64_trunc' : 'f64_to_i64_trunc') + '  call f64_hi    // (' + (u ? 'unsigned ' : '') +
        'long long) of a float: exactly to a double, then toward zero', [F], [L, H]);
    }
    if (o === 0xb4 || o === 0xb5) {
      const h = o === 0xb4 ? 'i64_to_f32' : 'u64_to_f32';
      ctx.helpers.add(h);
      op('call __nb_' + h + '    // (float) of a' + (o === 0xb5 ? 'n unsigned' : '') + ' 64-bit number, rounded once', [L, H], [F]);
      return true;
    }
    switch (o) {
      case 0x44: {
        const [lo, hi] = i64text(it.v64);
        ctx.usesF64 = true;
        op('push ' + lo + '  push ' + hi + '    // ' + f64text(it.v64) + ' (double)', [], [L, H]);
        return true;
      }
      case 0x62:
        useF('f64_eq', 4);
        op('call f64_eq  eqz    // a != b (double; true if either is NaN)', [L, H, L, H], [I]); return true;
      case 0x99: ctx.usesF64 = true; op('push 2147483647  and    // fabs: the sign bit cleared (double)', [L, H], [L, H]); return true;
      case 0x9a: ctx.usesF64 = true; op('push -2147483648  xor    // -a: the sign bit flipped (double)', [L, H], [L, H]); return true;
      case 0xa6: {
        const yh = S('__yhi');
        ctx.usesF64 = true;
        op('set ' + yh + '  drop  push 2147483647  and  get ' + yh + '  push -2147483648  and  or    // copysign: a\'s size, b\'s sign bit (double)',
           [L, H, L, H], [L, H]);
        return true;
      }
      case 0xb6:
        ctx.helpers.add('bitsf');
        return call1('f64_to_f32bits', 2, 'call f64_to_f32bits  call __nb_bitsf    // (float) of a double: the nearest float', [L, H], [F]);
      case 0xb7: return call1('f64_from_s32', 1, 'call f64_from_s32  call f64_hi    // (double) of an int (exact)', [I], [L, H]);
      case 0xb8: return call1('f64_from_u32', 1, 'call f64_from_u32  call f64_hi    // (double) of an unsigned int (exact)', [I], [L, H]);
      case 0xb9: return call1('f64_from_i64', 2, 'call f64_from_i64  call f64_hi    // (double) of a long long (rounded)', [L, H], [L, H]);
      case 0xba: return call1('f64_from_u64', 2, 'call f64_from_u64  call f64_hi    // (double) of an unsigned long long (rounded)', [L, H], [L, H]);
      case 0xbb:
        ctx.helpers.add('fbits');
        return call1('f64_from_f32bits', 1, 'call __nb_fbits  call f64_from_f32bits  call f64_hi    // (double) of a float (exact)', [F], [L, H]);
      case 0xbd: ctx.usesF64 = true; C('(the double\'s 64 bits taken as a 64-bit number: nothing to do)'); return true;
      case 0xbf: ctx.usesF64 = true; C('(a 64-bit number\'s bits taken as a double: nothing to do)'); return true;
      case 0x2b: {
        const a = S('__a');
        ctx.usesF64 = true;
        op('tee ' + a + '  load' + mo(it) + '  get ' + a + '  load' + mo(it, 4) + '    // a double load: low word, high word', [I], [L, H]);
        return true;
      }
      case 0x39: {
        const a = S('__a'), vl = S('__ylo'), vh = S('__yhi');
        ctx.usesF64 = true;
        op('set ' + vh + '  set ' + vl + '  tee ' + a + '  get ' + vl + '  store' + mo(it) + '  get ' + a + '  get ' + vh + '  store' + mo(it, 4) +
           '    // a double store: low word, high word', [I, L, H], []);
        return true;
      }
      default: return false;
    }
  };

  // br_table: a binary tree of compares over the index, no new blocks for the cases
  const brTable = (it) => {
    const bt = S('__case');
    op('set ' + bt, [I], []);
    const n = it.ts.length;
    const ranges = [];
    for (let i = 0; i < n; i++) {
      const last = ranges[ranges.length - 1];
      if (last && last.t === it.ts[i]) last.hi = i; else ranges.push({ lo: i, hi: i, t: it.ts[i] });
    }
    const lastR = ranges[ranges.length - 1];
    if (lastR && lastR.t === it.def) lastR.hi = 0xffffffff; else ranges.push({ lo: n, hi: 0xffffffff, t: it.def });
    const simple = (t) => t !== 'func' && wf.get(t) && !wf.get(t).flat && !wf.get(t).state &&
      stk.length === wf.get(t).entryH + wf.get(t).label.length;
    // where to go on is a number for a case that leaves to a block of a
    // switch laid flat (`__goN`) or to a part of a region (`__stN`, once
    // the parts are numbered): cases next to each other whose numbers go
    // up (or down) in step are one ARITHMETIC run, no compares between
    // them (clang's 500 cases are one run, its first case often apart)
    const numOf = (t) => {
      const f = t !== 'func' && wf.get(t);
      if (!f) return null;
      if (f.flat && stk.length === f.entryH) return { grp: f.chain, v: f.j, f };
      if (f.state && opts.plan && !f.want.length && !f.label.length && stk.length === f.region.base)
        return { grp: f.region, v: f.region.ids.get(f.key), f };
      return null;
    };
    const segs = [];
    for (const r of ranges) {
      const k = r.lo === r.hi && r.lo < n ? numOf(r.t) : null;
      const last = segs[segs.length - 1];
      if (k && last && last.run && last.run.grp === k.grp && last.hi + 1 === r.lo) {
        const d = last.run.d === null ? k.v - last.run.v0 : last.run.d;
        if (d !== 0 && k.v === last.run.v0 + d * (r.lo - last.lo)) { last.run.d = d; last.hi = r.lo; last.run.items.push(r); continue; }
        if (last.run.items.length === 2) {
          // the second case may start a run with this one instead
          const r2 = last.run.items.pop(), k2 = numOf(r2.t), d2 = k.v - k2.v;
          last.hi = last.lo; last.run.d = null;
          if (d2 !== 0) { segs.push({ lo: r2.lo, hi: r.lo, t: r2.t, run: { grp: k.grp, v0: k2.v, d: d2, items: [r2, r], f: k2.f } }); continue; }
          segs.push({ lo: r2.lo, hi: r2.hi, t: r2.t, run: { grp: k2.grp, v0: k2.v, d: null, items: [r2], f: k2.f } });
        }
      }
      segs.push(k ? { lo: r.lo, hi: r.hi, t: r.t, run: { grp: k.grp, v0: k.v, d: null, items: [r], f: k.f } } : r);
    }
    // a run of fewer than 3 cases is no gain: back to plain cases
    const rs0 = [];
    for (const sg of segs) {
      if (sg.run && sg.run.items.length < 3) rs0.push(...sg.run.items); else rs0.push(sg);
    }
    const runs = rs0.filter((x) => x.run).length;
    C('switch over `' + bt + '`: ' + n + ' cases, ' + ranges.length + ' targets' + (runs ? ', ' + runs + ' run' + (runs > 1 ? 's' : '') + ' in step' : ''));
    const arith = (sg) => {
      const { grp, v0, d, f } = sg.run, c = v0 - d * sg.lo, s0 = f.flat ? grp.s : grp.st;
      C('cases ' + sg.lo + ' to ' + sg.hi + ' go on at ' + s0 + ' = ' + (d === -1 ? c + ' - ' + bt :
        (d === 1 ? '' : d + ' * ') + bt + (c > 0 ? ' + ' + c : c < 0 ? ' - ' + (-c) : '')));
      if (d === -1) { op('push ' + c, [], [I]); op('get ' + bt, [], [I]); op('sub', [I, I], [I]); }
      else {
        op('get ' + bt, [], [I]);
        if (d !== 1) { op('push ' + d, [], [I]); op('mul', [I, I], [I]); }
        if (c) { op('push ' + c, [], [I]); op('add', [I, I], [I]); }
      }
      op('set ' + s0, [I], []);
      if (f.flat) terminate(grp.exit);
      else { for (const x of sg.run.items) grp.refs.add(wf.get(x.t).key); terminate(grp.loop); }
    };
    const tree = (rs) => {
      if (rs.length === 1) { if (rs[0].run) arith(rs[0]); else branchTo(rs[0].t, false); return; }
      const mid = rs.length >> 1, L = rs.slice(0, mid), B = rs[mid].lo;
      op('get ' + bt, [], [I]); op('push ' + B, [], [I]); op('lt_u', [I, I], [I]);
      if (L.length === 1 && !L[0].run && simple(L[0].t)) branchTo(L[0].t, true);
      else { const w = openNB('if', null, 'cases below ' + B); tree(L); endNB(w); }
      tree(rs.slice(mid));
    };
    tree(rs0);
  };

  emitBody(root.body);
  // the function's end
  if (reach && is64(ret)) { if (!eqStack(stk, [L, H])) throw new Error('internal: the function ends with ' + stk.length + ' values'); hiOut(); stk = [I]; }
  if (!reach && !cterm) padTo(retEnd);
  if (reach && !eqStack(stk, retEnd)) throw new Error('internal: the function ends with ' + stk.length + ' values');
  if (maxDepth > NEST_MAX) throw new Error('nested ' + maxDepth + ' deep');
  return { out, names, scratch, type, code, sub, all, maxDepth, plan: planOut, regions: regionN, level: opts.level };
}

// ── helper functions, added when used ───────────────────────────────
function helperText(h, SCR) {
  const T = {
    fbits: ['// the bits of an f32 as an i32 (f32 -> i32 reinterpret), through the scratch word',
      'func __nb_fbits -> i32', '  param x f32', '  push ' + SCR + ' get x fstore', '  push ' + SCR + ' load', 'end'],
    bitsf: ['// an i32\'s bits as an f32 (i32 -> f32 reinterpret), through the scratch word',
      'func __nb_bitsf -> f32', '  param x', '  push ' + SCR + ' get x store', '  push ' + SCR + ' fload', 'end'],
    copysign: ['// C copysignf: the size of a with the sign of b',
      'func __nb_copysign -> f32', '  param a f32', '  param b f32',
      '  get a call __nb_fbits push 2147483647 and', '  get b call __nb_fbits push -2147483648 and', '  or call __nb_bitsf', 'end'],
    trunc: ['// C truncf: toward zero (from 2^23 up every f32 is whole already)',
      'func __nb_trunc -> f32', '  param x f32', '  get x fabs pushf 8388608.0 flt', '  if',
      '    get x f2i i2f get x call __nb_copysign', '    return', '  end', '  get x', 'end'],
    floor: ['// C floorf', 'func __nb_floor -> f32', '  param x f32', '  local t f32', '  get x call __nb_trunc set t',
      '  get t get x fgt', '  if', '    get t pushf 1.0 fsub set t', '  end', '  get t', 'end'],
    ceil: ['// C ceilf', 'func __nb_ceil -> f32', '  param x f32', '  local t f32', '  get x call __nb_trunc set t',
      '  get t get x flt', '  if', '    get t pushf 1.0 fadd get x call __nb_copysign set t', '  end', '  get t', 'end'],
    nearest: ['// C rintf / nearbyintf: to the nearest whole number, a half to the even one',
      'func __nb_nearest -> f32', '  param x f32', '  local t f32', '  local d f32',
      '  get x fabs pushf 8388608.0 flt eqz', '  if', '    get x', '    return', '  end',
      '  get x call __nb_trunc set t', '  get x get t fsub fabs set d',
      '  get d pushf 0.5 fgt', '  get d pushf 0.5 feq get t f2i push 1 and and', '  or', '  if',
      '    get t pushf 1.0 get x call __nb_copysign fadd set t', '  end', '  get t get x call __nb_copysign', 'end'],
    u2f: ['// an unsigned i32 to f32, rounded as C does',
      'func __nb_u2f -> f32', '  param x', '  get x push 0 ge', '  if', '    get x i2f', '    return', '  end',
      '  get x push 1 shr_u get x push 1 and or i2f pushf 2.0 fmul', 'end'],
    f2u: ['// f32 to an unsigned i32, toward zero; below 0 or NaN gives 0, too large gives 4294967295',
      'func __nb_f2u -> i32', '  param x f32', '  get x pushf 0.0 fgt eqz', '  if', '    push 0', '    return', '  end',
      '  get x pushf 4294967296.0 fge', '  if', '    push -1', '    return', '  end',
      '  get x pushf 2147483648.0 flt', '  if', '    get x f2i', '    return', '  end',
      '  get x pushf 2147483648.0 fsub f2i push -2147483648 add', 'end'],
    f2i_sat: ['// f32 to i32, toward zero, saturating (NaN gives 0)',
      'func __nb_f2i_sat -> i32', '  param x f32', '  get x get x fne', '  if', '    push 0', '    return', '  end',
      '  get x pushf 2147483648.0 fge', '  if', '    push 2147483647', '    return', '  end',
      '  get x pushf -2147483648.0 flt', '  if', '    push -2147483648', '    return', '  end', '  get x f2i', 'end'],
    clz: ['// leading zero bits (32 for 0), by halves',
      'func __nb_clz -> i32', '  param x', '  local n', '  get x eqz', '  if', '    push 32', '    return', '  end',
      '  get x push -65536 and eqz', '  if', '    get n push 16 add set n', '    get x push 16 shl set x', '  end',
      '  get x push -16777216 and eqz', '  if', '    get n push 8 add set n', '    get x push 8 shl set x', '  end',
      '  get x push -268435456 and eqz', '  if', '    get n push 4 add set n', '    get x push 4 shl set x', '  end',
      '  get x push -1073741824 and eqz', '  if', '    get n push 2 add set n', '    get x push 2 shl set x', '  end',
      '  get x push 0 ge', '  if', '    get n push 1 add set n', '  end', '  get n', 'end'],
    ctz: ['// trailing zero bits (32 for 0): the lowest bit alone, then its place',
      'func __nb_ctz -> i32', '  param x', '  get x eqz', '  if', '    push 32', '    return', '  end',
      '  push 31 push 0 get x sub get x and call __nb_clz sub', 'end'],
    u64_to_f32: ['// an unsigned 64-bit number to the nearest f32, rounded once: its top 32',
      '// bits, every bit below kept as one "sticky" bit, rounded by __nb_u2f,',
      '// then scaled by 2^s (exact: only the exponent changes)',
      'func __nb_u64_to_f32 -> f32', '  param lo', '  param hi', '  local s', '  local v',
      '  get hi eqz', '  if', '    get lo call __nb_u2f', '    return', '  end',
      '  push 32 get hi call __nb_clz sub set s',
      '  get s push 32 eq', '  if', '    get hi get lo push 0 ne or set v', '  else',
      '    get hi push 32 get s sub shl get lo get s shr_u or get lo push 32 get s sub shl push 0 ne or set v', '  end',
      '  get v call __nb_u2f call __nb_fbits get s push 23 shl add call __nb_bitsf', 'end'],
    i64_to_f32: ['// a signed 64-bit number to the nearest f32: its size, then the sign',
      'func __nb_i64_to_f32 -> f32', '  param lo', '  param hi', '  get hi push 0 lt', '  if',
      '    push 0 get lo sub push 0 get hi sub get lo push 0 ne sub call __nb_u64_to_f32 fneg', '    return', '  end',
      '  get lo get hi call __nb_u64_to_f32', 'end'],
    popcnt: ['// bits set, counted in parallel',
      'func __nb_popcnt -> i32', '  param x',
      '  get x get x push 1 shr_u push 1431655765 and sub set x',
      '  get x push 858993459 and get x push 2 shr_u push 858993459 and add set x',
      '  get x get x push 4 shr_u add push 252645135 and set x',
      '  get x push 16843009 mul push 24 shr_u', 'end'],
  };
  return T[h];
}
// compiler-rt's functions clang calls for some 64-bit C (an import in the
// .wasm): written here in NB, so the module needs nothing more; name ->
// [the i64.nb functions it calls with their argument counts, its text]
const BUILTINS = {
  fmin: [{ f64_isnan: 2, f64_min: 4, f64_hi: 0 }, [
    '// C\'s fmin: the smaller of a and b; a NaN is passed over (the other one',
    '// is the answer; both NaN: NaN), as C says. (WebAssembly\'s f64.min, and',
    '// f64.nb\'s f64_min, let a NaN win instead.)',
    'func fmin_ -> i32',
    '  param a_lo', '  param a_hi', '  param b_lo', '  param b_hi',
    '  get a_lo  get a_hi  call f64_isnan',
    '  if', '    get b_hi  global_set __hi  get b_lo', '    return', '  end',
    '  get b_lo  get b_hi  call f64_isnan',
    '  if', '    get a_hi  global_set __hi  get a_lo', '    return', '  end',
    '  get a_lo  get a_hi  get b_lo  get b_hi  call f64_min  call f64_hi  global_set __hi',
    'end'], 'double'],
  fmax: [{ f64_isnan: 2, f64_max: 4, f64_hi: 0 }, [
    '// C\'s fmax: the larger of a and b; a NaN is passed over (the other one',
    '// is the answer; both NaN: NaN), as C says. (WebAssembly\'s f64.max, and',
    '// f64.nb\'s f64_max, let a NaN win instead.)',
    'func fmax_ -> i32',
    '  param a_lo', '  param a_hi', '  param b_lo', '  param b_hi',
    '  get a_lo  get a_hi  call f64_isnan',
    '  if', '    get b_hi  global_set __hi  get b_lo', '    return', '  end',
    '  get b_lo  get b_hi  call f64_isnan',
    '  if', '    get a_hi  global_set __hi  get a_lo', '    return', '  end',
    '  get a_lo  get a_hi  get b_lo  get b_hi  call f64_max  call f64_hi  global_set __hi',
    'end'], 'double'],
  __multi3: [{ i64_mul_u32: 2, i64_add: 4, i64_mul: 4, i64_hi: 0 }, [
    '// compiler-rt\'s __multi3: the low 128 bits of a * b (C\'s __int128; clang',
    '// also uses it for some 64-bit sums, e.g. 1 + 2 + ... + n), written at r',
    '// as four words, low first. a = a0 a1 a2 a3 and b = b0 b1 b2 b3 are',
    '// 32-bit words, low first: the 64 x 64 product of the low halves from',
    '// four 32 x 32 ones (i64.nb), the high halves\' products only add to',
    '// the top 64 bits.',
    'func __multi3',
    '  param r', '  param a0', '  param a1', '  param a2', '  param a3', '  param b0', '  param b1', '  param b2', '  param b3',
    '  local p00_lo', '  local p00_hi', '  local p01_lo', '  local p01_hi', '  local p10_lo', '  local p10_hi',
    '  local m_lo', '  local m_hi', '  local h_lo', '  local h_hi',
    '  get a0  get b0  call i64_mul_u32  set p00_lo  call i64_hi  set p00_hi',
    '  get a0  get b1  call i64_mul_u32  set p01_lo  call i64_hi  set p01_hi',
    '  get a1  get b0  call i64_mul_u32  set p10_lo  call i64_hi  set p10_hi',
    '  // the second word and its carry: p00\'s high + p01\'s low + p10\'s low',
    '  get p00_hi  push 0  get p01_lo  push 0  call i64_add  set m_lo  call i64_hi  set m_hi',
    '  get m_lo  get m_hi  get p10_lo  push 0  call i64_add  set m_lo  call i64_hi  set m_hi',
    '  // the top 64 bits: a1 * b1 + the high words + the carry + the cross products',
    '  get a1  get b1  call i64_mul_u32  set h_lo  call i64_hi  set h_hi',
    '  get h_lo  get h_hi  get p01_hi  push 0  call i64_add  set h_lo  call i64_hi  set h_hi',
    '  get h_lo  get h_hi  get p10_hi  push 0  call i64_add  set h_lo  call i64_hi  set h_hi',
    '  get h_lo  get h_hi  get m_hi  push 0  call i64_add  set h_lo  call i64_hi  set h_hi',
    '  get h_lo  get h_hi  get a0  get a1  get b2  get b3  call i64_mul  call i64_hi  call i64_add  set h_lo  call i64_hi  set h_hi',
    '  get h_lo  get h_hi  get a2  get a3  get b0  get b1  call i64_mul  call i64_hi  call i64_add  set h_lo  call i64_hi  set h_hi',
    '  get r  get p00_lo  store', '  get r  get m_lo  store 4', '  get r  get h_lo  store 8', '  get r  get h_hi  store 12',
    'end']],
};
const HELPER_NEEDS = { copysign: ['fbits', 'bitsf'], trunc: ['copysign'], floor: ['trunc'], ceil: ['trunc', 'copysign'],
  nearest: ['trunc', 'copysign'], ctz: ['clz'], u64_to_f32: ['u2f', 'clz', 'fbits', 'bitsf'], i64_to_f32: ['u64_to_f32'] };

// the data loader: a block's text into memory, hex digits or text with \xx
function dataLoaderText(BUF) {
  return [
    '// The module\'s init calls this for each data block: the block\'s text is',
    '// read 4 KB at a time (host_data_read_at) into the spare page and turned',
    '// into bytes at dst: hex: pairs of hex digits (anything else is passed',
    '// over); text: each character is its byte, a backslash and two hex',
    '// digits one byte, line ends are not bytes.',
    'func __nb_data',
    '  param blk', '  param dst', '  param n', '  param hex',
    '  local off', '  local got', '  local i', '  local c', '  local d', '  local v', '  local k',
    '  block',
    '    loop',
    '      get n push 0 le branch 1',
    '      push __nb_self get blk get off push ' + BUF + ' push 4096 call host_data_read_at set got',
    '      get got push 0 le branch 1',
    '      get off get got add set off',
    '      push 0 set i',
    '      block',
    '        loop',
    '          get i get got ge branch 1',
    '          get n push 0 le branch 1',
    '          push ' + BUF + ' get i add load8 set c',
    '          get i push 1 add set i',
    '          get c call __nb_hexval set d',
    '          get hex get k or',
    '          if',
    '            get d push 0 ge',
    '            if',
    '              get v push 4 shl get d or set v',
    '              get k push 1 add set k',
    '              get k get hex push 2 mul get hex eqz push 3 mul add eq',
    '              if',
    '                get dst get v store8',
    '                get dst push 1 add set dst',
    '                get n push 1 sub set n',
    '                push 0 set k',
    '                push 0 set v',
    '              end',
    '            end',
    '          else',
    '            get c push 92 eq',
    '            if',
    '              push 1 set k',
    '              push 0 set v',
    '            else',
    '              get c push 10 ne',
    '              if',
    '                get dst get c store8',
    '                get dst push 1 add set dst',
    '                get n push 1 sub set n',
    '              end',
    '            end',
    '          end',
    '          jump 0',
    '        end',
    '      end',
    '      get got push 4096 lt branch 1',
    '      jump 0',
    '    end',
    '  end',
    'end',
    '',
    '// a hex digit\'s value, -1 for anything else',
    'func __nb_hexval -> i32',
    '  param c',
    '  get c push 48 ge get c push 57 le and',
    '  if', '    get c push 48 sub', '    return', '  end',
    '  get c push 97 ge get c push 102 le and',
    '  if', '    get c push 87 sub', '    return', '  end',
    '  get c push 65 ge get c push 70 le and',
    '  if', '    get c push 55 sub', '    return', '  end',
    '  push -1',
    'end',
  ];
}

// a data segment's bytes as block lines: text where it reads as text, else hex
function blockLines(bytes, strings) {
  // text: nearly all printable, few zero bytes (a string ends with one;
  // a table of numbers or pointers has many), and letters in it; C's
  // string constants (strings: every part one) whenever all but their
  // ends are printable
  let printable = 0, zeros = 0;
  for (const b of bytes) { if ((b >= 32 && b < 127) || b === 10 || b === 9) printable++; if (b === 0) zeros++; }
  const asText = bytes.length > 0 && (strings ? printable === bytes.length - zeros :
    printable >= 0.9 * (bytes.length - zeros) && zeros <= Math.max(1, bytes.length >> 3) &&
    bytes.filter((b) => (b >= 65 && b <= 90) || (b >= 97 && b <= 122)).length * 2 >= bytes.length - zeros);
  const lines = [];
  if (asText) {
    let cur = '';
    for (let i = 0; i < bytes.length; i++) {
      const b = bytes[i];
      const atEdge = cur.length === 0 || i + 1 === bytes.length || bytes[i + 1] === 10;
      let s;
      if (b === 92) s = '\\5c';
      else if (b === 32 && atEdge) s = '\\20';
      else if (b >= 33 && b < 127) s = String.fromCharCode(b);
      else if (b === 32) s = ' ';
      else s = '\\' + (b < 16 ? '0' : '') + b.toString(16);
      cur += s;
      if (b === 10 || b === 0 || cur.length >= 64) { lines.push(cur); cur = ''; }
    }
    if (cur.length) lines.push(cur);
    return { hex: 0, lines };
  }
  for (let i = 0; i < bytes.length; i += 32) {
    const words = [];
    for (let j = i; j < Math.min(i + 32, bytes.length); j += 4)
      words.push(Buffer.from(bytes.slice(j, Math.min(j + 4, i + 32, bytes.length))).toString('hex'));
    lines.push(words.join(' '));
  }
  return { hex: 1, lines };
}

// ── calls through C function pointers (part 5) ──────────────────────
// In C compiled for WebAssembly a function pointer is a number: the
// function's slot in the table (clang lays it out once: slot 0 stays
// empty, so NULL is no function). A call through a pointer becomes a
// call to the dispatch function of its type (C: the function's
// parameters and result), with the slot as the last argument. The
// dispatch function finds the slot by halving the table (a compare a
// level: log2 of the functions of that type, not one compare each) and
// calls the function by its name. A slot that holds no function of that
// type traps, as WebAssembly does (in C it is undefined): in
// __nb_trap_call_through_bad_function_pointer (or ..._null_... for 0),
// so the trap message names it.
function slotTable(m) {
  const slots = new Map();                  // slot -> function index (null: an empty slot)
  for (const el of m.elems) {
    if (el.mode !== 'active' || el.table !== 0) continue;
    el.fns.forEach((f, j) => { if (f === null) slots.delete(el.off + j); else slots.set(el.off + j, f); });
  }
  return slots;
}
function dispatchFunctions(ctx, warn) {
  const m = ctx.m, L = [];
  if (!ctx.needDispatch.size) return L;
  const slots = slotTable(m);
  const sig = (t) => '(' + (t.params.join(', ') || 'void') + ')' + (t.results.length ? ' -> ' + t.results[0] : '');
  const cname = (f) => m.fnNames[f] || ctx.fname(f);
  for (const ti of [...ctx.needDispatch].sort((x, y) => x - y)) {
    const t = m.types[ti];
    const ret = t.results.length ? (is64(t.results[0]) ? I : t.results[0]) : null;
    const same = JSON.stringify(t);
    const cand = [...slots.keys()].filter((k) => JSON.stringify(ctx.typeOfFn(slots.get(k))) === same).sort((x, y) => x - y);
    const args = [];
    const head = [];
    t.params.forEach((pt, j) => {
      if (is64(pt)) { head.push('  param a' + j + '_lo', '  param a' + j + '_hi'); args.push('get a' + j + '_lo', 'get a' + j + '_hi'); }
      else { head.push('  param a' + j + (pt === F ? ' f32' : '')); args.push('get a' + j); }
    });
    head.push('  param slot');
    const A = args.length ? args.join(' ') + ' ' : '';
    // the call of one slot's function: leaves NB's result (a 64-bit one's
    // low half, its high half in __hi, as every function here does)
    const callOf = (f) => {
      const im = f < ctx.nImp ? m.imports[f] : null;
      const env = im && (!im.mod || im.mod === 'env');
      if (im && env && LIBM[im.name]) {
        const lib = LIBM[im.name];
        ctx.maths.set(lib[0], 2 * lib[1]); ctx.maths.set('f64_hi', 0); ctx.usesF64 = true; ctx.needHi = true;
        return [A + 'call ' + lib[0] + '  call f64_hi  global_set __hi    // C\'s ' + im.name + ', from f64.nb'];
      }
      if (im && env && LIBM_SHARED.has(im.name)) {
        const fn = 'libm_' + im.name, r64 = is64(t.results[0]);
        ctx.libm.set(fn, '// extern ' + (t.results.length ? (r64 ? I : t.results[0]) : 'void') + ' ' + fn + '(' +
          t.params.map((x) => (is64(x) ? 'i32, i32' : x)).join(', ') + ')');
        if (r64) { ctx.libm.set('libm__hi', '// extern i32 libm__hi()'); ctx.needHi = true; }
        return [A + 'call ' + fn + (r64 ? '  call libm__hi  global_set __hi' : '') + '    // C\'s ' + im.name + ', from libm.nb'];
      }
      if (im && env && LIBM_LATER.has(im.name)) {
        warn.push('__nb_dispatch_' + ti + ': slot holds ' + im.name + ' (C\'s maths library: not yet, part 6); a call there traps');
        return ['call __nb_trap_call_through_bad_function_pointer    // ' + im.name + ': C\'s maths library, not yet (part 6)'];
      }
      if (im && !BUILTINS[im.name] && is64(t.results[0])) {
        let hi;
        try { hi = ctx.importHi(f); } catch (e) {
          warn.push('__nb_dispatch_' + ti + ': ' + e.message + '; a call there traps');
          return ['call __nb_trap_call_through_bad_function_pointer    // ' + im.name + ': its high half has no module to come from'];
        }
        return [A + 'call ' + ctx.fname(f) + '  call ' + hi + '  global_set __hi    // in another module: its high half from there'];
      }
      if (im && BUILTINS[im.name] && BUILTINS[im.name][2]) ctx.needHi = true;
      return [A + 'call ' + ctx.fname(f) + (im ? '    // in another module, called by name through the kernel' : '')];
    };
    L.push('// A call through a C function pointer of type ' + sig(t) + (is64(t.results[0]) ? ' (the high half of the result: __hi)' : '') + '.');
    L.push('// The pointer is the function\'s slot in the table; ' + cand.length + ' function' + (cand.length === 1 ? '' : 's') +
           ' of this type, found by halving (' + (cand.length > 1 ? 'at most ' + Math.ceil(Math.log2(cand.length)) + ' compares, then the call' : 'one compare') + '):');
    const tab = cand.map((k) => k + ': ' + cname(slots.get(k)));
    for (let i = 0; i < tab.length; i += 4) L.push('//   ' + tab.slice(i, i + 4).map((x) => x.padEnd(22)).join('').trimEnd());
    L.push('// Any other slot (empty, or a function of another type) traps, as WebAssembly does (C: undefined).');
    L.push('func __nb_dispatch_' + ti + (ret ? ' -> ' + ret : ''));
    for (const x of head) L.push(x);
    ctx.needTrapFp = true;
    const E = (d, x) => L.push('  ' + '  '.repeat(d) + x);
    if (!cand.length) {
      E(0, 'get slot call __nb_trap_call_through_bad_function_pointer');
    } else {
      // halving over the slots of this type; a leaf checks its slot only
      // where the halving left other numbers possible (the first and last,
      // and where slots of another type or empty ones lie between)
      const tree = (a, b, lo, hi, d) => {       // cand[a..b), the slot known to be in [lo, hi)
        if (b - a === 1) {
          const k = cand[a], f = slots.get(k);
          if (!(lo === k && hi === k + 1)) {
            E(d, 'get slot push ' + k + ' ne');
            E(d, 'if');
            E(d + 1, 'get slot call __nb_trap_call_through_bad_function_pointer');
            E(d, 'end');
          }
          const c = callOf(f);
          E(d, '// slot ' + k + ': ' + cname(f));
          for (const x of c) E(d, x);
          if (b < cand.length) E(d, 'return');     // the last one is the function's end
          return;
        }
        const mid = a + ((b - a) >> 1), B = cand[mid];
        E(d, 'get slot push ' + B + ' lt_u');
        E(d, 'if    // ' + (mid - a === 1 ? 'slot ' + cand[a] : 'slots ' + cand[a] + ' to ' + cand[mid - 1]));
        tree(a, mid, lo, B, d + 1);
        E(d, 'end');
        tree(mid, b, B, hi, d);
      };
      tree(0, cand.length, 0, 4294967296, 0);
    }
    // never reached (every way above returns or traps): what the checker needs
    if (!cand.length) { if (ret === F) E(0, 'pushf 0.0    // (never runs)'); else if (ret) E(0, 'push 0    // (never runs)'); }
    L.push('end');
    L.push('');
  }
  if (ctx.needTrapFp) {
    L.push('// A call through a function pointer that holds no function of the type');
    L.push('// called: an empty slot, a function of another type, or a number that was');
    L.push('// never a function\'s address. C leaves it undefined; WebAssembly traps;');
    L.push('// so does this, and the trap message carries this function\'s name.');
    L.push('func __nb_trap_call_through_bad_function_pointer');
    L.push('  param slot');
    L.push('  get slot eqz');
    L.push('  if');
    L.push('    call __nb_trap_call_through_null_function_pointer');
    L.push('  end');
    L.push('  push 1 push 0 div drop');
    L.push('end');
    L.push('');
    L.push('// The same for a NULL function pointer (slot 0 is always empty).');
    L.push('func __nb_trap_call_through_null_function_pointer');
    L.push('  push 1 push 0 div drop');
    L.push('end');
    L.push('');
  }
  return L;
}

// a function, plainly; if it nests too deep, again with more of it laid
// out as parts (LEVELS), each level in two passes (the first finds the
// order of the parts, the second writes them with the halving)
function translateDeep(ctx, i) {
  const keep = () => ({ helpers: new Set(ctx.helpers), maths: new Map(ctx.maths), needDispatch: new Set(ctx.needDispatch),
                        needHi: ctx.needHi, usesF64: ctx.usesF64, flatN: ctx.flatN });
  const back = (k) => Object.assign(ctx, k);
  let err = null;
  for (let level = Math.min(ctx_force, LEVELS.length - 1); level < LEVELS.length; level++) {
    const k = keep();
    try {
      let res = translateFunction(ctx, i, { level, plan: null });
      if (res.regions) { back(k); res = translateFunction(ctx, i, { level, plan: res.plan }); }
      return res;
    } catch (e) {
      back(k);
      if (!err) err = e.message;
      if (!/nested|deep/.test(e.message)) break;
      if (level === LEVELS.length - 1) err = e.message + ' (even with all of it laid out as parts)';
    }
  }
  return { err, sub: ctx.subOf(ctx.m.codes[i]) };
}

// ── setjmp/longjmp (part 8) ─────────────────────────────────────────
// clang's Emscripten lowering (-mllvm -enable-emscripten-sjlj; c2nb.sh
// asks for it when the C uses setjmp): LLVM rewrites each function that
// calls setjmp (saveSetjmp records the setjmp, a call that may longjmp
// goes through an import invoke_<sig>(fnptr, args), then LLVM's code
// reads __THREW__ and asks testSetjmp which setjmp returns); longjmp
// becomes emscripten_longjmp(env, val). The helpers are C, Emscripten's
// (libc/src/emscripten/emscripten_setjmp.c), translated with the module.
// What the translator adds, since WebAssembly as NB has no way to leave
// several functions at once:
//   - invoke_<sig>, written here: save the C stack pointer, call the
//     function through its pointer (the dispatch function), put the stack
//     pointer back (a longjmp leaves the frames between without their
//     ends), return; LLVM's code after it sees __THREW__;
//   - after every call that can reach emscripten_longjmp (found from the
//     call graph, a call through a pointer counted by the functions of
//     its type that can), `push 0 load __THREW__ if ... return end`:
//     emscripten_longjmp only sets __THREW__ and returns, and each
//     function on the way leaves at once, up to the invoke_*.
// A longjmp never leaves the module (a jmp_buf is this module's memory).
const isInvoke = (im) => (!im.mod || im.mod === 'env') && /^invoke_[a-z]+$/.test(im.name);
function sjljPlan(m, nImp, fnames, typeOfFn, g) {
  const lj = fnames.indexOf('emscripten_longjmp');
  if (lj < nImp) return null;
  const addr = g('__THREW__');
  if (addr === null) throw new Error('setjmp/longjmp: no __THREW__ in the module (libc/src/emscripten/emscripten_setjmp.c)');
  // the calls each function makes: direct (function index) and through a pointer (type index)
  const direct = [], indirect = [];
  for (let i = 0; i < m.codes.length; i++) {
    const d = new Set(), t = new Set();
    let root = null;
    try { root = decode(m.codes[i].body, m.codes[i].base, m.types); } catch (e) { root = null; }
    const walk = (list) => { for (const it of list) {
      if (it.ctl) { walk(it.body); if (it.els) walk(it.els); continue; }
      if (it.op === 0x10) d.add(it.fn); else if (it.op === 0x11) t.add(it.type);
    } };
    if (root) walk(root.body);
    direct.push(d); indirect.push(t);
  }
  const slots = slotTable(m);
  const throws = new Set([lj]);
  const typeKey = (t) => JSON.stringify(t);
  const throwsType = (ti) => { const k = typeKey(m.types[ti]); for (const f of slots.values()) if (throws.has(f) && typeKey(typeOfFn(f)) === k) return true; return false; };
  for (let changed = true; changed;) {
    changed = false;
    for (let i = 0; i < m.codes.length; i++) {
      const fi = nImp + i;
      if (throws.has(fi)) continue;
      if ([...direct[i]].some((f) => throws.has(f)) || [...indirect[i]].some(throwsType)) { throws.add(fi); changed = true; }
    }
  }
  const memo = new Map();
  return { addr, throws, count: throws.size,
           throwsType: (ti) => { if (!memo.has(ti)) memo.set(ti, throwsType(ti)); return memo.get(ti); } };
}
// invoke_<sig>(fnptr, args): the call through the pointer, the C stack
// pointer kept
function invokeText(ctx, im, spName) {
  const m = ctx.m, t = m.types[im.type];
  if (!t.params.length || t.params[0] !== I) throw new Error(im.name + ': not an invoke (its first parameter is not a function pointer)');
  const callee = { params: t.params.slice(1), results: t.results.slice() };
  let ti = m.types.findIndex((x) => JSON.stringify(x) === JSON.stringify(callee));
  if (ti < 0) { m.types.push(callee); ti = m.types.length - 1; }
  ctx.needDispatch.add(ti);
  const ret = t.results.length ? (t.results[0] === F ? F : I) : null;
  const L = [], args = [];
  L.push('// ' + im.name + ': LLVM\'s setjmp/longjmp lowering calls a function that may longjmp');
  L.push('// through this (fnptr, then its arguments): the call through the pointer, then');
  L.push('// the C stack pointer put back where it was (a longjmp leaves the frames');
  L.push('// between without their ends). LLVM\'s code after the call reads __THREW__.');
  L.push('func ' + ident(im.name) + (ret ? ' -> ' + ret : ''));
  L.push('  param fnptr');
  callee.params.forEach((pt, j) => {
    if (is64(pt)) { L.push('  param a' + j + '_lo', '  param a' + j + '_hi'); args.push('get a' + j + '_lo', 'get a' + j + '_hi'); }
    else { L.push('  param a' + j + (pt === F ? ' f32' : '')); args.push('get a' + j); }
  });
  L.push('  local sp');
  L.push('  global_get ' + spName + '  set sp');
  L.push('  ' + (args.length ? args.join('  ') + '  ' : '') + 'get fnptr  call __nb_dispatch_' + ti +
         (is64(t.results[0]) ? '    // a 64-bit result: its high half stays in __hi' : ''));
  L.push('  get sp  global_set ' + spName);
  L.push('end');
  L.push('');
  if (is64(t.results[0])) ctx.needHi = true;
  return L;
}

// ── the whole module ────────────────────────────────────────────────
// a file of tools/pipeline/libc (the C library pieces): its path from
// libc/ on (libc/src/string/memcpy.c), else null
function libcPath(f) {
  const i = Math.max(f.lastIndexOf('libc/src/'), f.lastIndexOf('libc/libm/'), f.lastIndexOf('libc/arch/'));
  return i >= 0 && (i === 0 || f[i - 1] === '/') ? f.slice(i) : null;
}
// where a C library file comes from, and its licence
function libcOrigin(rel) {
  if (/^libc\/(src\/neos|arch\/neos)\//.test(rel)) return 'NEos';
  if (/^libc\/src\/malloc\//.test(rel)) return 'picolibc 1.8.9, BSD licence above';
  if (/^libc\/src\/emscripten\//.test(rel)) return 'Emscripten, MIT licence above';
  return 'musl 1.2.5, MIT licence: libc/COPYRIGHT.musl';
}
function translate(buf, opt) {
  const m = parseWasm(buf);
  const modName = ident(opt.name);
  const dwarf = opt.dwarf || null;
  const nImp = m.imports.length;
  const sources = {};                       // file name -> lines
  for (const s of opt.sources || []) sources[path.basename(s.file)] = s.text.split('\n');
  // the program's own C (a block each: source, source2 ...) and the C
  // library pieces carried with it (tools/pipeline/libc: one block, libc)
  const progSrc = (opt.sources || []).filter((s) => !libcPath(s.file));
  const libcSrc = (opt.sources || []).filter((s) => libcPath(s.file));
  // more than PACK_FILES program files (a library's test: the test, the
  // library it includes, Unity): all in ONE block `source`, each file
  // starting with a line `==== FILE (the program's C) ====`, as block
  // libc carries the C library's (the shell keeps 12 blocks a module and
  // their names in 79 characters)
  const packed = progSrc.length > PACK_FILES;
  const srcNames = (packed ? ['source'] : progSrc.map((x, i) => (i ? 'source' + (i + 1) : 'source'))).concat(libcSrc.length ? ['libc'] : []);

  const fnames = [];
  for (let i = 0; i < nImp; i++) fnames.push(ident(m.imports[i].name));
  for (let i = 0; i < m.codes.length; i++) fnames.push(ident(m.fnNames[nImp + i] || ('fn_' + (nImp + i))));
  // C's static functions of the same name in two files (a static inline
  // helper in a header, say): the second is name_2, the third name_3
  { const seen = new Map();
    for (let i = nImp; i < fnames.length; i++) {
      const k = seen.get(fnames[i]) || 0; seen.set(fnames[i], k + 1);
      if (k) { let n = k + 1; while (seen.has(fnames[i] + '_' + n)) n++; fnames[i] += '_' + n; seen.set(fnames[i], 1); }
    } }
  // exported C functions: <module>_<name>; clang's own (__...) stay inside
  const exported = new Map();
  // the C library's functions (tools/pipeline/libc, translated into the
  // module with the program) stay inside: the program's are exported
  const subAt = (code) => dwarf && dwarf.subs.find((x) => x.lo !== null && x.lo >= code.fstart && x.lo < code.base + code.body.length);
  const fromLibc = (idx) => { const sb = subAt(m.codes[idx - nImp]); return !!(sb && libcPath(sb.path || '')) && !opt.exportLibc; };
  // (a function exported under two names, C's weak_alias: its own name wins)
  // --public FILE (c2nb.sh --public): only the functions defined in those
  // files are exported; the program's other C (a library it wraps) stays
  // inside like the C library's
  const pubFiles = opt.publicFiles || [];
  const inPublic = (idx) => { if (!pubFiles.length) return true; const sb = subAt(m.codes[idx - nImp]); const f = sb && sb.path || '';
    return pubFiles.some((x) => f === x || f.endsWith('/' + x) || path.basename(f) === path.basename(x)); };
  for (const e of m.exports) if (e.kind === 0 && e.idx >= nImp && !/^__/.test(e.name) && !fromLibc(e.idx) && inPublic(e.idx) &&
                                 (!exported.has(e.idx) || e.name === m.fnNames[e.idx])) exported.set(e.idx, e.name);
  for (const [idx, nm] of exported) fnames[idx] = modName + '_' + word(nm);
  // a private C function already named as an export (MuJS's own js_eval
  // inside js.nb, whose wrapper exports eval as js_eval): the private one
  // is name_2 (part 8)
  { const ex = new Set([...exported.keys()].map((i) => fnames[i]));
    for (let i = nImp; i < fnames.length; i++) {
      if (exported.has(i) || !ex.has(fnames[i])) continue;
      let n = 2; while (fnames.includes(fnames[i] + '_' + n)) n++;
      fnames[i] += '_' + n;
    } }
  const typeOfFn = (i) => m.types[i < nImp ? m.imports[i].type : m.funcs[i - nImp]];

  const clangPages = m.memory ? m.memory.min : 0;
  const SPARE = clangPages * 65536;         // the page NEos adds on top
  const SCR = SPARE, BUF = SPARE + 16;
  const usedGlobals = new Map();
  for (const e of m.exports) if (e.kind === 3 && m.globalNames[e.idx] === undefined) m.globalNames[e.idx] = e.name;
  const gnames = m.globals.map((_, i) => ident(m.globalNames[i] || ('g' + i)));
  const rows = dwarf ? dwarf.rows : [];
  const ctx = {
    m, nImp, needDispatch: new Set(), helpers: new Set(), maths: new Map(), libm: new Map(), needHi: false,
    tableSize: m.tables.length ? m.tables[0].min : 0,
    slots: slotTable(m),
    // the high half of an imported 64-bit result: <its import module>__hi (a translated module's getter)
    importHi: (i) => {
      const im = m.imports[i];
      if (!im.mod || im.mod === 'env') throw new Error('calls ' + im.name + ', an import with a 64-bit result: say whose it is in the C ' +
        '(__attribute__((import_module("MODULE")))), its high half then comes from MODULE__hi()');
      return ident(im.mod) + '__hi';
    },
    fname: (i) => fnames[i], typeOfFn,
    // an import whose C declaration takes a function pointer: its first such parameter (1, 2 ...), else 0
    fnPtrParams: (name) => { const d = dwarf && dwarf.decls && dwarf.decls[name]; return d ? d.fp.indexOf(true) + 1 : 0; },
    global: (i) => { usedGlobals.set(i, true); return { name: gnames[i], t: m.globals[i].t }; },
    subOf: (code) => {
      if (!dwarf) return null;
      const lo = code.base;
      return dwarf.subs.find((s) => s.lo !== null && s.lo >= code.fstart && s.lo < lo + code.body.length) || null;
    },
    lineAt: (off) => {   // the last row at or before off, if it starts a statement there
      let lo = 0, hi = rows.length - 1, at = -1;
      while (lo <= hi) { const mid = (lo + hi) >> 1; if (rows[mid].addr <= off) { at = mid; lo = mid + 1; } else hi = mid - 1; }
      if (at < 0 || rows[at].end) return null;
      let k = at; while (k > 0 && rows[k - 1].addr === rows[at].addr) k--;
      for (let j = k; j <= at; j++) if (rows[j].stmt && rows[j].line) return rows[j];
      return rows[at].addr === off && rows[at].line ? rows[at] : null;
    },
    srcLine: (file, line) => {
      const l = sources[file] && sources[file][line - 1];
      if (!l) return '';
      const t = l.trim().replace(/\s+/g, ' ');
      return t.length > 90 ? t.slice(0, 87) + '...' : t;
    },
  };

  const warn = [];
  const funcs = [];
  { const gg = (nm) => { const i = Object.keys(m.globalNames).find((k) => m.globalNames[k] === nm); return i === undefined ? null : m.globals[i].init; };
    ctx.sjlj = sjljPlan(m, nImp, fnames, typeOfFn, gg); }
  const invokeLines = [];
  for (const im of m.imports) if (isInvoke(im)) invokeLines.push(...invokeText(ctx, im, gnames[gnames.indexOf('__stack_pointer')] || '__stack_pointer'));
  for (let i = 0; i < m.codes.length; i++) {
    let res;
    res = translateDeep(ctx, i);
    funcs.push(res);
    if (res.err) warn.push(fnames[nImp + i] + ': ' + res.err);
  }
  for (const r of m.refused) warn.push('the module: ' + r);
  const libImport = (im) => (!im.mod || im.mod === 'env') && (LIBM[im.name] || LIBM_LATER.has(im.name) || LIBM_SHARED.has(im.name));
  for (const im of m.imports) {
    const t = m.types[im.type];
    if (BUILTINS[im.name] || libImport(im) || isInvoke(im)) continue;
    for (const x of t.params.concat(t.results)) if (!okType(x)) warn.push('import ' + im.name + ': ' + NOTYET(x));
    if (is64(t.results[0]) && (!im.mod || im.mod === 'env'))
      warn.push('import ' + im.name + ': a 64-bit result from an import needs __attribute__((import_module("MODULE")))');
  }
  for (const h of [...ctx.helpers]) for (const n of HELPER_NEEDS[h] || []) ctx.helpers.add(n);
  for (const h of [...ctx.helpers]) for (const n of HELPER_NEEDS[h] || []) ctx.helpers.add(n);

  // data blocks: one per segment, named after its C symbol
  const isStr = (seg) => /\.L\.?str/.test(seg);
  const blocks = [];
  const bnames = new Set(['source']);
  for (let i = 2; i < 10; i++) bnames.add('source' + i);
  m.datas.forEach((d, i) => {
    const seg = m.dataNames[i] || ('.data.' + d.off);
    let base = seg.replace(/^\.(rodata|data|bss|tdata)\./, '').replace(/^\.L\./, '').replace(/^\.L/, '');
    base = word(base).replace(/^_+/, '').replace(/_+$/, '') || 'data';
    if (base.length > 20) base = base.slice(0, 20);
    let nm = base, k = 2;
    while (bnames.has(nm)) nm = base.slice(0, 18) + '_' + k++;
    bnames.add(nm);
    const v = dwarf && dwarf.vars.find((x) => x.addr === d.off);
    blocks.push({ name: nm, seg, off: d.off, bytes: d.bytes, cvar: v, ...blockLines(d.bytes, isStr(seg)) });
  });
  // The shell keeps at most DATA_MAX (12) blocks a module (shell/shell_host.c),
  // the C's source among them: with more C symbols than that, neighbours
  // share a block (the two smallest next to each other first, so the big
  // tables keep theirs), the bytes between them (alignment) zeros, and the
  // comment above the block names each symbol in it and where it starts.
  const room = DATA_MAX - Math.max(1, srcNames.length);
  blocks.sort((a, b) => a.off - b.off);
  for (const b of blocks) b.parts = [{ name: b.name, seg: b.seg, cvar: b.cvar, at: 0, size: b.bytes.length }];
  while (blocks.length > room && blocks.length > 1) {
    let best = 0;
    for (let i = 1; i + 1 < blocks.length; i++)
      if (blocks[i + 1].off + blocks[i + 1].bytes.length - blocks[i].off < blocks[best + 1].off + blocks[best + 1].bytes.length - blocks[best].off) best = i;
    const a = blocks[best], b = blocks[best + 1];
    const bytes = Buffer.alloc(b.off + b.bytes.length - a.off);
    Buffer.from(a.bytes).copy(bytes, 0); Buffer.from(b.bytes).copy(bytes, b.off - a.off);
    const parts = a.parts.concat(b.parts.map((x) => ({ ...x, at: x.at + b.off - a.off })));
    blocks.splice(best, 2, { name: a.name, seg: a.seg, off: a.off, bytes, cvar: null, parts,
                             ...blockLines(bytes, parts.every((x) => isStr(x.seg))) });
  }
  // the footer's `data:` line lists the blocks' names in one value of at
  // most 79 characters (CAS10_VAL in shell/shell_host.c): shorter names
  // where they would not fit (the comment above each block still names
  // its C symbols)
  const listLen = () => blocks.map((b) => b.name).concat(srcNames).join(' ').length;
  for (let n = 19; n >= 2 && listLen() > CAS10_VAL_MAX; n--) {
    const taken = new Set(srcNames);
    for (const b of blocks) {
      const full = b.full || (b.full = b.name);
      let nm = full.slice(0, n).replace(/_+$/, '') || 'd', k = 2;
      while (taken.has(nm)) nm = full.slice(0, Math.max(1, n - String(k).length - 1)).replace(/_+$/, '') + '_' + k++;
      taken.add(nm); b.name = nm;
    }
  }

  const pages = clangPages + 1;
  const pub = [...exported.keys()].map((i) => fnames[i]);
  const hiExport = [...exported.keys()].some((i) => is64(typeOfFn(i).results[0]) && !funcs[i - nImp].err);
  if (hiExport) { ctx.needHi = true; pub.push(modName + '__hi'); }
  const builtinsUsed = m.imports.filter((im) => BUILTINS[im.name]).map((im) => im.name);
  for (const b of builtinsUsed) for (const [fn, n] of Object.entries(BUILTINS[b][0])) ctx.maths.set(fn, n);
  for (const b of builtinsUsed) if (BUILTINS[b][2]) { ctx.needHi = true; ctx.usesF64 = true; }
  const has = (t) => m.types.some((ty) => ty.params.concat(ty.results).includes(t)) || m.codes.some((c) => c.locals.includes(t)) ||
    m.globals.some((gl) => gl.t === t);
  const usesI64 = has('i64') || [...ctx.maths.keys()].some((k) => /^i64_/.test(k)) || builtinsUsed.includes('__multi3');
  const usesF64 = has('f64') || ctx.usesF64;
  const hasData = blocks.length > 0;
  const dispatchLines = dispatchFunctions(ctx, warn);
  const externs = [];
  if (hasData) externs.push('// extern i32 host_data_read_at(i32, i32, i32, i32, i32)');
  const hiGetters = new Set();
  for (const im of m.imports) {
    if (BUILTINS[im.name] || libImport(im) || isInvoke(im)) continue;
    const t = m.types[im.type];
    const ret = t.results.length ? (is64(t.results[0]) ? I : t.results[0]) : 'void';
    // a parameter declared `const neos_buf *` / `neos_out *` (neos.h): the kernel copies that memory over
    const bk = dwarf && dwarf.decls && dwarf.decls[im.name] && dwarf.decls[im.name].buf;
    const bufAt = (j) => (bk && bk.length === t.params.length && bk[j] && t.params[j] === I ? bk[j] : null);
    externs.push('// extern ' + ret + ' ' + ident(im.name) + '(' + t.params.map((x, j) => (is64(x) ? 'i32, i32' : bufAt(j) || x)).join(', ') + ')');
    if (is64(t.results[0]) && im.mod && im.mod !== 'env') hiGetters.add(ident(im.mod) + '__hi');
  }
  for (const h of hiGetters) externs.push('// extern i32 ' + h + '()');
  for (const fn of [...ctx.libm.keys()].sort()) externs.push(ctx.libm.get(fn));
  for (const fn of [...ctx.maths.keys()].sort())
    externs.push('// extern i32 ' + fn + '(' + Array(ctx.maths.get(fn)).fill('i32').join(', ') + ')');
  const g = (nm) => { const i = m.globalNames ? Object.keys(m.globalNames).find((k) => m.globalNames[k] === nm) : undefined; return i === undefined ? null : m.globals[i].init; };
  const files = progSrc.map((s) => s.file);
  const L = [];
  L.push('// cas9: 1');
  L.push('// name: ' + modName);
  L.push('// version: 1');
  L.push('// category: library');
  L.push('// description: ' + (opt.description || 'translated from C (' + (files.join(' ') || 'WebAssembly') + ') by tools/pipeline'));
  L.push('// format: nb');
  L.push('// decoder: kernel');
  L.push('// memory: ' + pages);
  L.push('// init: ' + modName + '__nb_init');
  if (opt.budget) L.push('// budget: ' + opt.budget);
  L.push('// public: ' + pub.join(' '));
  L.push('// host:');
  for (const x of externs) L.push(x);
  L.push('//');
  L.push('// TRANSLATED FROM C, not compiled: this is the C below (data block' + (srcNames.length > 1 ? 's' : ''));
  L.push('// ' + (packed ? ['`source`: ' + files.length + ' files'] : files.map((f, i) => '`' + (i ? 'source' + (i + 1) : 'source') + '`: ' + f)).concat(libcSrc.length ?
    ['`libc`: the C library pieces it uses, ' + libcSrc.length + ' files'] : []).join(', ') + ') written as NB, function by function.');
  L.push('// Each function keeps its C name and starts with its C signature and');
  L.push('// the lines it came from; a comment gives the C line a statement came');
  L.push('// from. The C\'s data are the data blocks at the end, one per C symbol,');
  L.push('// copied into memory at the same addresses by ' + modName + '__nb_init.');
  L.push('//   from:       ' + (files.join(' ') || (libcSrc.length ? '(the C library pieces only)' : '(no C files given)')));
  if (opt.clang) L.push('//   clang:      ' + opt.clang);
  if (pubFiles.length) L.push('//   public:     ' + pubFiles.join(' ') + ' (only the functions of ' + (pubFiles.length > 1 ? 'these files' : 'this file') + ' are exported; the rest stay inside)');
  if (libcSrc.length) {
    L.push('//   C library:  ' + libcSrc.length + ' files (block libc), from tools/pipeline/libc: musl 1.2.5 (MIT,');
    L.push('//               libc/COPYRIGHT.musl), picolibc 1.8.9\'s malloc (BSD, the licence in each');
    L.push('//               file), NEos\'s glue (libc/src/neos); headers from libc/include,');
    L.push('//               not carried; built with: ' + (opt.libcFlags || ''));
  }
  if (opt.clangVersion) L.push('//   clang is:   ' + opt.clangVersion);
  L.push('//   translator: tools/pipeline/wasm2nb_neos.js ' + VERSION + ' (tools/pipeline/c2nb.sh)');
  L.push('//   translated: ' + (opt.date || new Date().toISOString().slice(0, 10)));
  L.push('//   again:      sh tools/pipeline/c2nb.sh --check THIS.nb (the source must give this text)');
  L.push('//');
  L.push('// Memory (as clang laid it out; NB memory is the same addresses):');
  const sp = g('__stack_pointer'), hb = g('__heap_base'), de = g('__data_end'), gb = g('__global_base');
  if (gb !== null && sp !== null && gb >= sp) L.push('//   0 .. ' + sp + '  the C stack (grows down from ' + sp + '; below 0 NB traps)');
  else if (sp !== null) L.push('//   the C stack grows down from ' + sp);
  if (gb !== null && de !== null) L.push('//   ' + gb + ' .. ' + de + '  the C\'s data (the blocks below, and zeroed data)');
  if (hb !== null) L.push('//   ' + hb + ' .. ' + SPARE + '  free for a heap (__heap_base .. __heap_end)');
  L.push('//   ' + SPARE + ' .. ' + (SPARE + 65536) + '  the page NEos adds (memory: is clang\'s pages + 1): a scratch');
  L.push('//       word at ' + SCR + ', the loader\'s buffer at ' + BUF + ' (4 KB, used only by the init),');
  L.push('//       the `string` constants and the bridge (callers\' strings) in its top 24 KB.');
  L.push('//   A heap ends at __heap_end; memory.grow adds pages above the added one.');
  if (usesI64) {
    L.push('//');
    L.push('// 64-bit numbers (C\'s long long, int64_t; tools/pipeline/NEOS-STATUS.md part 3):');
    L.push('//   - each is two NB values, the low half first, then the high half: two');
    L.push('//     values on the stack, two locals or globals (x_lo, x_hi), two');
    L.push('//     parameters;');
    L.push('//   - a function whose result is 64-bit returns the LOW half and leaves');
    L.push('//     the HIGH half in the global __hi' + (hiExport ? '; from another module ask' : ''));
    if (hiExport) L.push('//     ' + modName + '__hi() right after the call (one number: one caller at a time);');
    else L.push('//     (the caller reads it right after the call);');
    L.push('//   - written inline: constants (push lo  push hi), moving them (locals,');
    L.push('//     globals, loads and stores as two words, select), widening (sign:');
    L.push('//     dup push 31 shr; unsigned: push 0) and narrowing (drop the high');
    L.push('//     half), == 0, and, or, xor;');
    L.push('//   - everything that computes (+ - * / %, shifts, rotations, compares,');
    L.push('//     counting bits) calls i64.nb through the kernel, a 64-bit result\'s');
    L.push('//     high half then from i64_hi(). Division by 0 does not trap (i64.nb');
    L.push('//     gives 0); in C it is undefined anyway.');
  }
  if (usesF64) {
    L.push('//');
    L.push('// Doubles (C\'s double; tools/pipeline/NEOS-STATUS.md part 4):');
    L.push('//   - each is its 64-bit IEEE pattern as two NB values, the low word');
    L.push('//     first, then the high word (sign, exponent, top of the fraction):');
    L.push('//     two values on the stack, two locals or globals (x_lo, x_hi), two');
    L.push('//     parameters; a function whose result is a double returns the LOW');
    L.push('//     word and leaves the HIGH word in the global __hi' + (hiExport ? ' (from another' : ''));
    if (hiExport) L.push('//     module: ' + modName + '__hi() right after the call);');
    else L.push('//     (the caller reads it right after the call);');
    L.push('//   - written inline: constants (push lo  push hi, the value in a');
    L.push('//     comment), moving them (locals, globals, loads and stores as two');
    L.push('//     words, select), and the sign bit alone (fabs: and 0x7FFFFFFF,');
    L.push('//     -x: xor 0x80000000, copysign) on the high word;');
    L.push('//   - everything that computes (+ - * /, sqrt, min, max, compares,');
    L.push('//     floor, ceil, trunc, rint, conversions to and from int, unsigned,');
    L.push('//     long long and float) calls f64.nb through the kernel, a double');
    L.push('//     result\'s high word then from f64_hi(). Correctly rounded (to');
    L.push('//     nearest, ties to even), as C\'s double. A double to an integer');
    L.push('//     goes toward zero and saturates (NaN gives 0) where WebAssembly');
    L.push('//     would trap; C leaves those cases undefined.');
  }
  if (libcSrc.length || ctx.libm.size) {
    L.push('//');
    L.push('// The C library (tools/pipeline/NEOS-STATUS.md part 6, tools/pipeline/libc/README):');
    if (libcSrc.length) {
      L.push('//   - its pieces this C uses are translated into this module (block libc),');
      L.push('//     private: string.h, ctype.h, stdlib.h, stdio.h, malloc, frexp ... as used;');
    }
    if (libcSrc.some((x) => /src\/neos\/sbrk\.c$/.test(x.file))) {
      L.push('//   - malloc (picolibc\'s nano-malloc) takes memory from __heap_base to');
      L.push('//     __heap_end first, then from memory.grow\'s pages, which lie above the');
      L.push('//     page NEos adds (never handed out: the bridge is there);');
    }
    if (libcSrc.some((x) => /src\/neos\/neos_stdio\.c$/.test(x.file)))
      L.push('//   - stdout and stderr go to the terminal a line at a time (term_print);');
    if (ctx.libm.size) {
      L.push('//   - C\'s maths functions of plain values (pow, exp, sin ...) call libm.nb');
      L.push('//     (musl\'s libm, translated) through the kernel: libm_<name>, a double');
      L.push('//     result\'s high word then from libm__hi().');
    }
  }
  if (ctx.sjlj) {
    L.push('//');
    L.push('// setjmp/longjmp (tools/pipeline/NEOS-STATUS.md part 8): clang\'s Emscripten');
    L.push('// lowering (-mllvm -enable-emscripten-sjlj) with Emscripten\'s helpers (block');
    L.push('// libc: saveSetjmp, testSetjmp, emscripten_longjmp); longjmp sets __THREW__');
    L.push('// (at ' + ctx.sjlj.addr + ') and returns, and each of the ' + ctx.sjlj.count + ' functions that can reach it');
    L.push('// leaves at once after such a call while __THREW__ is set (`push 0 load');
    L.push('// ' + ctx.sjlj.addr + ' if ... return end`), up to the invoke_* (written here) that');
    L.push('// called it from the function with the setjmp.');
  }
  // A call from outside starts with the C stack at its top (part 8), so
  // a call that trapped (NEos's 256-deep calls, the instruction budget)
  // leaves no C stack used for the next one. Only where this module cannot
  // be called back while it runs: its calls out go only to the kernel's
  // services (host_*), the terminal and the pipeline's libraries.
  const leafOut = (nm) => /^(host_|i64_|f64_|libm_)/.test(nm) || nm === 'term_print' || /__hi$/.test(nm);
  const freshStack = sp !== null && m.imports.every((im) => BUILTINS[im.name] || libImport(im) || isInvoke(im) || leafOut(im.name));
  // (an exported function the module itself calls, directly or through a
  // pointer, may run with frames of its caller on the C stack: not reset)
  const calledInside = new Set(ctx.slots.values());
  if (freshStack) for (const c of m.codes) {
    let root = null;
    try { root = decode(c.body, c.base, m.types); } catch (e) { continue; }
    const walk = (list) => { for (const it of list) { if (it.ctl) { walk(it.body); if (it.els) walk(it.els); } else if (it.op === 0x10) calledInside.add(it.fn); } };
    walk(root.body);
  }
  if (freshStack) {
    L.push('//');
    L.push('// Each exported function (but one this C calls itself) starts by setting');
    L.push('// the C stack pointer to its top (' + sp + '): every call out of this module goes to the kernel\'s services or');
    L.push('// the pipeline\'s libraries, none of which call back, so no call into it is');
    L.push('// running then; a call that trapped (NEos\'s 256-deep calls, the budget)');
    L.push('// leaves nothing on the C stack for the next one.');
  }
  for (const w of warn) L.push('// NOT TRANSLATED: ' + w + ' (a stub that traps)');
  L.push('');
  if (hasData) {
    L.push('string __nb_self "' + modName + '"');
    for (const b of blocks) L.push('string __nb_b_' + b.name + ' "' + b.name + '"');
    L.push('');
  }
  const spIdx = gnames.indexOf('__stack_pointer');
  if (spIdx >= 0) usedGlobals.set(spIdx, true);
  for (let i = 0; i < m.globals.length; i++) {
    if (!usedGlobals.has(i)) continue;
    const gl = m.globals[i];
    if (is64(gl.t)) {
      const [lo, hi] = i64text(BigInt(gl.init));
      L.push('global ' + gnames[i] + '_lo i32 ' + lo + '    // ' + (gl.t === 'f64' ? 'a double: ' + f64text(BigInt(gl.init)) : '64-bit: ' + gl.init));
      L.push('global ' + gnames[i] + '_hi i32 ' + hi);
      continue;
    }
    if (gl.t !== I && gl.t !== F) { L.push('// global ' + gnames[i] + ': ' + NOTYET(gl.t)); continue; }
    L.push('global ' + gnames[i] + ' ' + gl.t + ' ' + (gl.t === F ? (f32text(gl.init) || '0.0') : (gl.init | 0)));
  }
  if (ctx.needHi) L.push('global __hi 0    // the high half of the last 64-bit result');
  L.push('');

  // init: the data blocks into memory, then C's constructors
  L.push('// The module\'s start: the C\'s data into memory, then C\'s constructors.');
  L.push('export func ' + modName + '__nb_init');
  for (const b of blocks)
    L.push('  push __nb_b_' + b.name + ' push ' + b.off + ' push ' + b.bytes.length + ' push ' + b.hex + ' call __nb_data');
  const ctorIdx = fnames.indexOf('__wasm_call_ctors');
  if (ctorIdx >= nImp && !funcs[ctorIdx - nImp].err) L.push('  call __wasm_call_ctors');
  L.push('end');
  L.push('');
  if (hiExport) {
    L.push('// The high half of the last 64-bit result, for callers in other modules');
    L.push('// (a 64-bit result comes back as its low half; ask this right after).');
    L.push('export func ' + modName + '__hi -> i32');
    L.push('  global_get __hi');
    L.push('end');
    L.push('');
  }

  for (let i = 0; i < m.codes.length; i++) {
    const fi = nImp + i, name = fnames[fi], res = funcs[i];
    const type = m.types[m.funcs[i]];
    const ret = type.results.length ? (type.results[0] === F ? F : I) : null;   // a 64-bit result: the stub says i32
    const sub = res.sub;
    if (sub) {
      const ps = sub.params.map((p) => (p.type || '?') + (p.name ? ' ' + p.name : '')).join(', ') || 'void';
      const lines = rows.filter((r) => r.addr >= sub.lo && r.addr < sub.hi && r.line > 0 && !r.end).map((r) => r.line);
      const lo = Math.min(sub.line || Infinity, ...lines), hi = Math.max(sub.line || 0, ...lines);
      L.push('// C: ' + sub.ret + ' ' + (sub.name || name) + '(' + ps + ')');
      L.push('//    ' + sub.file + (isFinite(lo) ? ' lines ' + lo + (hi > lo ? '-' + hi : '') : ''));
    } else if (/^__wasm|^__/.test(m.fnNames[fi] || '')) L.push('// (clang\'s own: ' + (m.fnNames[fi] || name) + ')');
    else L.push('// (no C line information: build with -g)');
    const head = (exported.has(fi) ? 'export func ' : 'func ') + name + (ret ? ' -> ' + ret : '');
    L.push(head);
    if (res.err) {
      for (let j = 0; j < type.params.length; j++) {
        if (is64(type.params[j])) L.push('  param p' + j + '_lo', '  param p' + j + '_hi');
        else L.push('  param p' + j + (type.params[j] === F ? ' f32' : ''));
      }
      L.push('  // NOT TRANSLATED: ' + res.err);
      L.push('  push 1 push 0 div drop');
      if (ret === F) L.push('  pushf 0.0'); else if (ret) L.push('  push 0');
      L.push('end');
      L.push('');
      continue;
    }
    for (let j = 0; j < res.all.length; j++) {
      const kw = '  ' + (j < type.params.length ? 'param ' : 'local ');
      if (is64(res.all[j])) L.push(kw + res.names[j] + '_lo', kw + res.names[j] + '_hi');
      else L.push(kw + res.names[j] + (res.all[j] === F ? ' f32' : ''));
    }
    for (const [s, t] of res.scratch) L.push('  local ' + s + (t === F ? ' f32' : ''));
    if (freshStack && exported.has(fi) && !calledInside.has(fi)) L.push('  push ' + sp + '  global_set __stack_pointer    // a call from outside: the C stack starts at its top' +
      (opt.flat ? '\n  push 16  global_set __nb_fsp    // (and the flat calls\' frames at their start)' : ''));
    for (const x of res.out) L.push(x);
    L.push('end');
    L.push('');
  }

  for (const x of invokeLines) L.push(x);
  for (const x of dispatchLines) L.push(x);
  if (hasData) for (const x of dataLoaderText(BUF)) L.push(x);
  if (hasData) L.push('');
  for (const b of builtinsUsed) { for (const x of BUILTINS[b][1]) L.push(x); L.push(''); }
  const order = ['fbits', 'bitsf', 'copysign', 'trunc', 'floor', 'ceil', 'nearest', 'u2f', 'f2u', 'f2i_sat', 'clz', 'ctz', 'popcnt',
    'u64_to_f32', 'i64_to_f32'];
  for (const h of order) if (ctx.helpers.has(h)) { for (const x of helperText(h, SCR)) L.push(x); L.push(''); }

  // the data
  const whatOf = (x) => (x.cvar && x.cvar.name ? 'C: ' + (x.cvar.type ? x.cvar.type + ' ' : '') + x.cvar.name :
    /\.L\.?str/.test(x.seg) ? 'C: a string constant' : 'C: ' + x.seg);
  for (const b of blocks) {
    if (b.parts.length > 1) {
      L.push('// ' + b.name + ': ' + b.bytes.length + ' bytes at ' + b.off + ', ' + b.parts.length + ' C symbols together' +
             (b.hex ? ', hex' : ', text: \\xx is a byte, line ends are not') + ' (the shell keeps 12 blocks a module):');
      for (const x of b.parts) L.push('//   +' + x.at + ' (at ' + (b.off + x.at) + '): ' + x.size + ' bytes, ' + whatOf(x) + '; segment ' + x.seg);
    } else
    L.push('// ' + b.name + ': ' + b.bytes.length + ' bytes at ' + b.off + ' (' + whatOf(b) + '; segment ' + b.seg + ')' +
           (b.hex ? ', hex' : ', text: \\xx is a byte, line ends are not'));
    L.push('// data ' + b.name);
    for (const l of b.lines) L.push('//| ' + l);
    L.push('// end ' + b.name);
    L.push('');
  }
  // the C itself
  if (packed) {
    L.push('// The C this module was translated from, ' + files.length + ' files (block source), each starting');
    L.push('// with a line `==== FILE (the program\'s C) ====` (c2nb.sh --check takes them');
    L.push('// out again by those lines):');
    L.push('// data source');
    for (const s of progSrc) {
      L.push('//| ==== ' + s.file + ' (the program\'s C) ====');
      for (const l of s.text.replace(/\n$/, '').split('\n')) L.push(l.replace(/\s+$/, '').length ? '//| ' + l.replace(/\s+$/, '') : '//|');
    }
    L.push('// end source');
    L.push('');
  } else progSrc.forEach((s, i) => {
    const bn = i ? 'source' + (i + 1) : 'source';
    L.push('// The C this module was translated from: ' + s.file + ' (block ' + bn + ')');
    L.push('// data ' + bn);
    const ls = s.text.replace(/\n$/, '').split('\n');
    for (const l of ls) L.push(l.replace(/\s+$/, '').length ? '//| ' + l.replace(/\s+$/, '') : '//|');
    L.push('// end ' + bn);
    L.push('');
  });
  if (libcSrc.length) {
    L.push('// The C library pieces this module carries (block libc), ' + libcSrc.length + ' files, each starting');
    L.push('// with a line `==== FILE (where it is from) ====` (c2nb.sh --check takes them');
    L.push('// out again by those lines):');
    L.push('// data libc');
    for (const s of libcSrc) {
      const rel = libcPath(s.file);
      L.push('//| ==== ' + rel + ' (' + libcOrigin(rel) + ') ====');
      for (const l of s.text.replace(/\n$/, '').split('\n')) L.push(l.replace(/\s+$/, '').length ? '//| ' + l.replace(/\s+$/, '') : '//|');
    }
    L.push('// end libc');
    L.push('');
  }
  L.push('// cas10: 1');
  L.push('// data: ' + blocks.map((b) => b.name).concat(srcNames).join(' '));
  return { text: L.join('\n') + '\n', warn };
}

if (require.main === module) {
  const a = process.argv.slice(2);
  const opt = { sources: [] };
  let inp = null;
  for (let i = 0; i < a.length; i++) {
    if (a[i] === '--name') opt.name = a[++i];
    else if (a[i] === '--source') { const f = a[++i]; opt.sources.push({ file: f, text: fs.readFileSync(f, 'utf8') }); }
    else if (a[i] === '--clang') opt.clang = a[++i];
    else if (a[i] === '--clang-version') opt.clangVersion = a[++i];
    else if (a[i] === '--date') opt.date = a[++i];
    else if (a[i] === '--libc-flags') opt.libcFlags = a[++i];
    else if (a[i] === '--export-libc') opt.exportLibc = true;
    else if (a[i] === '--public') (opt.publicFiles = opt.publicFiles || []).push(a[++i]);
    else if (a[i] === '--description') opt.description = a[++i];
    else if (a[i] === '--budget') opt.budget = a[++i];
    else if (a[i] === '--flat') opt.flat = true;
    else if (a[i] === '--no-dwarf') opt.noDwarf = true;
    else if (!inp) inp = a[i];
    else if (!opt.name) opt.name = a[i];
  }
  if (!inp) { console.error('usage: node wasm2nb_neos.js IN.wasm --name NAME [--source FILE.c ...] [--clang CMD] > NAME.nb'); process.exit(1); }
  if (!opt.name) opt.name = path.basename(inp, '.wasm');
  if (!opt.noDwarf) opt.dwarf = readDwarf(inp);
  let { text, warn } = translate(fs.readFileSync(inp), opt);
  if (opt.flat) {
    // c2nb.sh --flat (part 8): C recursion without NB recursion
    const r = require('./nb_flatcalls.js').flatten(text);
    text = r.text.replace(/^\/\/   translated: .*$/m, (l) => l + '\n//   flat calls: ' + (r.machines.length ?
      r.machines.map((x) => x.name + ' (' + x.members + ' functions, ' + x.parts + ' parts)').join(', ') :
      'none (no function recursion)') + ' (c2nb.sh --flat: tools/pipeline/nb_flatcalls.js)');
  }
  process.stdout.write(text);
  for (const w of warn) console.error('wasm2nb_neos: not translated: ' + w);
  process.exit(warn.length ? 2 : 0);
}
module.exports = { translate, parseWasm, readDwarf };
