#!/usr/bin/env node
// nb2arm.js — NB bytecode → ARM64 assembly text
// Emits text assembly (to be fed to aarch64-linux-gnu-as) following
// the convention from NB2ARM.md:
//
//   x0..x7  = NB stack slots (sp = stack depth)
//   x8+     = locals/params (saved in prologue if used as locals)
//   x16     = scratch for mod
//   x28     = linear memory base
//   x29/x30 = frame pointer / link register
//
// Calling convention: AAPCS64. Args in x0..x7, result in x0.

const fs = require('fs');

const OPCODES_BY_NUM = {
  0: 'nop', 1: 'push', 2: 'pushf', 3: 'get', 4: 'set', 5: 'tee', 6: 'drop', 7: 'dup',
  10: 'add', 11: 'sub', 12: 'mul', 13: 'div', 14: 'mod',
  20: 'eq', 21: 'ne', 22: 'lt', 23: 'gt', 24: 'le', 25: 'ge', 26: 'eqz',
  30: 'and', 31: 'or', 32: 'xor', 33: 'shl', 34: 'shr',
  40: 'load', 41: 'store', 42: 'load8', 43: 'store8',
  50: 'if', 51: 'else', 52: 'end', 53: 'block', 54: 'loop',
  55: 'branch', 56: 'jump', 57: 'call', 58: 'return',
  // Floating-point (f32)
  60: 'fadd', 61: 'fsub', 62: 'fmul', 63: 'fdiv', 64: 'fneg',
  65: 'i2f', 66: 'f2i',
  67: 'fload', 68: 'fstore',
  70: 'feq', 71: 'fne', 72: 'flt', 73: 'fgt', 74: 'fle', 75: 'fge',
};

// Parse the JSON module produced by nbasm.js
const modules = JSON.parse(fs.readFileSync(process.argv[2], 'utf8'));

// Host extern signatures. Functions named `host_*` are kernel/host-provided;
// they don't appear in the module JSON. We hard-code their signatures here
// for nb2arm's call-site marshalling. Future work: replace with a manifest.
//
// We also list cross-module substrate calls that the pipeline needs to
// resolve before linking — pipeline-land has these implemented as C shims
// (alloc_shim.c, js_runtime.c). On the real substrate these come from the
// corresponding .nb modules (alloc.nb, etc.).
const HOST_EXTERNS = {
  // js2nb v0.2 string runtime (pipeline shim)
  host_js_str_intern:      { paramCount: 1, paramTypes: ['i32'], returns: true, returnType: 'i32' },
  host_js_str_concat_len:  { paramCount: 4, paramTypes: ['i32','i32','i32','i32'], returns: true, returnType: 'i32' },
  host_js_str_concat_addr: { paramCount: 4, paramTypes: ['i32','i32','i32','i32'], returns: true, returnType: 'i32' },
  host_js_str_eq:          { paramCount: 4, paramTypes: ['i32','i32','i32','i32'], returns: true, returnType: 'i32' },
  // alloc module (substrate: alloc.nb; pipeline: alloc_shim.c)
  mem_alloc:               { paramCount: 1, paramTypes: ['i32'], returns: true, returnType: 'i32' },
  mem_free:                { paramCount: 1, paramTypes: ['i32'], returns: false, returnType: 'void' },
  mem_init:                { paramCount: 0, paramTypes: [], returns: true, returnType: 'i32' },
  // array module (substrate: array.nb)
  arr_init:                { paramCount: 0, paramTypes: [], returns: false, returnType: 'void' },
  arr_new:                 { paramCount: 1, paramTypes: ['i32'], returns: true, returnType: 'i32' },
  arr_set:                 { paramCount: 3, paramTypes: ['i32','i32','i32'], returns: false, returnType: 'void' },
  arr_get:                 { paramCount: 2, paramTypes: ['i32','i32'], returns: true, returnType: 'i32' },
  arr_len:                 { paramCount: 1, paramTypes: ['i32'], returns: true, returnType: 'i32' },
  arr_push:                { paramCount: 2, paramTypes: ['i32','i32'], returns: false, returnType: 'void' },
  arr_pop:                 { paramCount: 1, paramTypes: ['i32'], returns: true, returnType: 'i32' },
  arr_fill:                { paramCount: 2, paramTypes: ['i32','i32'], returns: false, returnType: 'void' },
  // memcpy module (substrate: memcpy.nb)
  mcpy:                    { paramCount: 3, paramTypes: ['i32','i32','i32'], returns: false, returnType: 'void' },
  mset:                    { paramCount: 3, paramTypes: ['i32','i32','i32'], returns: false, returnType: 'void' },
  mmove:                   { paramCount: 3, paramTypes: ['i32','i32','i32'], returns: false, returnType: 'void' },
  mcmp:                    { paramCount: 3, paramTypes: ['i32','i32','i32'], returns: true,  returnType: 'i32' },
  mzero:                   { paramCount: 2, paramTypes: ['i32','i32'], returns: false, returnType: 'void' },
  // string module (substrate: string.nb)
  str_len:                 { paramCount: 1, paramTypes: ['i32'], returns: true, returnType: 'i32' },
  memset:                  { paramCount: 3, paramTypes: ['i32','i32','i32'], returns: false, returnType: 'void' },
  atoi:                    { paramCount: 1, paramTypes: ['i32'], returns: true, returnType: 'i32' },
  // fmt module (substrate: fmt.nb)
  fmt_init:                { paramCount: 0, paramTypes: [], returns: false, returnType: 'void' },
  fmt_int:                 { paramCount: 2, paramTypes: ['i32','i32'], returns: false, returnType: 'void' },
  fmt_hex:                 { paramCount: 2, paramTypes: ['i32','i32'], returns: false, returnType: 'void' },
  fmt_float:               { paramCount: 3, paramTypes: ['f32','i32','i32'], returns: false, returnType: 'void' },
  fmt_len:                 { paramCount: 0, paramTypes: [], returns: true, returnType: 'i32' },
  // hash module (substrate: hash.nb; pipeline: hash_shim.c)
  hash_init:               { paramCount: 0, paramTypes: [], returns: false, returnType: 'void' },
  hash_str:                { paramCount: 1, paramTypes: ['i32'], returns: true, returnType: 'i32' },
  hash_i32:                { paramCount: 1, paramTypes: ['i32'], returns: true, returnType: 'i32' },
  map_new:                 { paramCount: 1, paramTypes: ['i32'], returns: true, returnType: 'i32' },
  map_set:                 { paramCount: 3, paramTypes: ['i32','i32','i32'], returns: false, returnType: 'void' },
  map_get:                 { paramCount: 2, paramTypes: ['i32','i32'], returns: true, returnType: 'i32' },
  map_has:                 { paramCount: 2, paramTypes: ['i32','i32'], returns: true, returnType: 'i32' },
  map_del:                 { paramCount: 2, paramTypes: ['i32','i32'], returns: false, returnType: 'void' },
  map_count:               { paramCount: 1, paramTypes: ['i32'], returns: true, returnType: 'i32' },
  map_clear:               { paramCount: 1, paramTypes: ['i32'], returns: false, returnType: 'void' },
  // js str hash bridge for string-keyed dicts
  host_js_str_hash:        { paramCount: 2, paramTypes: ['i32','i32'], returns: true, returnType: 'i32' },
  // closure dispatch (substrate: host_call_by_name; pipeline: closure_shim.c)
  host_call_by_name:       { paramCount: 4, paramTypes: ['i32','i32','i32','i32'], returns: true, returnType: 'i32' },
  // json module (substrate: json.nb; pipeline: json_shim.c)
  json_init:               { paramCount: 0, paramTypes: [], returns: false, returnType: 'void' },
  json_reset:              { paramCount: 0, paramTypes: [], returns: false, returnType: 'void' },
  json_parse:              { paramCount: 2, paramTypes: ['i32','i32'], returns: false, returnType: 'void' },
  json_type:               { paramCount: 1, paramTypes: ['i32'], returns: true, returnType: 'i32' },
  json_int:                { paramCount: 1, paramTypes: ['i32'], returns: true, returnType: 'i32' },
  json_count:              { paramCount: 0, paramTypes: [], returns: true, returnType: 'i32' },
  json_key:                { paramCount: 1, paramTypes: ['i32'], returns: true, returnType: 'i32' },
  json_val:                { paramCount: 1, paramTypes: ['i32'], returns: true, returnType: 'i32' },
  json_str_len:            { paramCount: 1, paramTypes: ['i32'], returns: true, returnType: 'i32' },
  json_str_addr:           { paramCount: 1, paramTypes: ['i32'], returns: true, returnType: 'i32' },
  json_obj_field:          { paramCount: 3, paramTypes: ['i32','i32','i32'], returns: true, returnType: 'i32' },
  json_arr_get:            { paramCount: 2, paramTypes: ['i32','i32'], returns: true, returnType: 'i32' },
  json_arr_len:            { paramCount: 1, paramTypes: ['i32'], returns: true, returnType: 'i32' },
  // regex module (substrate: regex.nb; pipeline: regex_shim.c)
  rx_init:                 { paramCount: 0, paramTypes: [], returns: false, returnType: 'void' },
  rx_match:                { paramCount: 4, paramTypes: ['i32','i32','i32','i32'], returns: true, returnType: 'i32' },
  rx_find:                 { paramCount: 4, paramTypes: ['i32','i32','i32','i32'], returns: true, returnType: 'i32' },
  rx_count:                { paramCount: 4, paramTypes: ['i32','i32','i32','i32'], returns: true, returnType: 'i32' },
  rx_len:                  { paramCount: 0, paramTypes: [], returns: true, returnType: 'i32' },
  // host_draw — for UI modules
  host_draw_fill:          { paramCount: 3, paramTypes: ['i32','i32','i32'], returns: false, returnType: 'void' },
  host_draw_stroke_color:  { paramCount: 3, paramTypes: ['i32','i32','i32'], returns: false, returnType: 'void' },
  host_draw_stroke:        { paramCount: 1, paramTypes: ['i32'], returns: false, returnType: 'void' },
  host_draw_rect:          { paramCount: 4, paramTypes: ['i32','i32','i32','i32'], returns: false, returnType: 'void' },
  host_draw_rect_stroke:   { paramCount: 4, paramTypes: ['i32','i32','i32','i32'], returns: false, returnType: 'void' },
  host_draw_str:           { paramCount: 3, paramTypes: ['i32','i32','i32'], returns: false, returnType: 'void' },
  host_draw_clear:         { paramCount: 3, paramTypes: ['i32','i32','i32'], returns: false, returnType: 'void' },
  host_draw_line:          { paramCount: 4, paramTypes: ['i32','i32','i32','i32'], returns: false, returnType: 'void' },
  host_draw_circle:        { paramCount: 3, paramTypes: ['i32','i32','i32'], returns: false, returnType: 'void' },
  host_print_str:          { paramCount: 1, paramTypes: ['i32'], returns: false, returnType: 'void' },
  host_print:              { paramCount: 1, paramTypes: ['i32'], returns: false, returnType: 'void' },
  host_printnum:           { paramCount: 1, paramTypes: ['i32'], returns: false, returnType: 'void' },
  host_time_ms:            { paramCount: 0, paramTypes: [], returns: true, returnType: 'i32' },
};

// Disassemble bytecode to [op, arg?] list, using callSites to patch call targets
function disasm(hex, callSites) {
  const b = Buffer.from(hex, 'hex');
  const callMap = {};
  for (const cs of (callSites || [])) {
    callMap[cs.byteOffset] = cs.targetName;
  }
  const out = [];
  let i = 0;
  while (i < b.length) {
    const opNum = b[i++];
    const op = OPCODES_BY_NUM[opNum];
    if (!op) throw new Error(`unknown opcode ${opNum} at ${i-1}`);
    let arg = null;
    if (['push', 'pushf', 'get', 'set', 'tee', 'branch', 'jump'].includes(op)) {
      arg = b[i] | (b[i+1] << 8) | (b[i+2] << 16) | (b[i+3] << 24);
      i += 4;
    } else if (op === 'call') {
      arg = callMap[i]; // symbolic name
      i += 4;
    }
    out.push([op, arg]);
  }
  return out;
}

// Compile one function to ARM64 assembly
function compileFunc(fn) {
  const instrs = disasm(fn.bytecode, fn.callSites);
  const paramCount = fn.paramCount;
  const localCount = fn.localCount;
  const totalVars = paramCount + localCount;

  // Per-slot type info (default to i32 if the module didn't supply types).
  const slotTypes = [];
  for (let i = 0; i < totalVars; i++) {
    const t = (i < paramCount)
      ? (fn.paramTypes ? fn.paramTypes[i] : 'i32')
      : (fn.localTypes ? fn.localTypes[i - paramCount] : 'i32');
    slotTypes.push(t || 'i32');
  }
  const isFloat = (ty) => ty === 'f32' || ty === 'f64';

  // Separate register pools:
  //   int   slots -> w19..w27  (callee-saved in x19..x28)
  //   float slots -> s8..s15   (d8..d15 callee-saved bottom-64 bits)
  //
  // We track *int* local/param regs in saveRegs so the prologue knows
  // what to spill. Float slots use d8..d15 which AAPCS already preserves,
  // but we still need to save them (only low 64 bits are callee-saved, and
  // we happen to use them, so we spill to guarantee reentrance).
  const slotReg = [];        // slot idx -> register name (w.. or s..)
  const slotFpRaw = [];      // slot idx -> numeric fp reg (8..15) or null
  const slotIntRaw = [];     // slot idx -> numeric int reg (19..27) or null
  let nextInt = 19, nextFp = 8;
  for (let i = 0; i < totalVars; i++) {
    if (isFloat(slotTypes[i])) {
      slotReg.push(`s${nextFp}`);
      slotFpRaw.push(nextFp);
      slotIntRaw.push(null);
      nextFp++;
    } else {
      slotReg.push(`w${nextInt}`);
      slotFpRaw.push(null);
      slotIntRaw.push(nextInt);
      nextInt++;
    }
  }

  // Stack depth tracking
  let sp = 0;
  const emit = [];
  const asm = (s) => emit.push('  ' + s);
  const label = (s) => emit.push(s + ':');

  // Label counter for control flow
  let labelId = 0;
  const nextLabel = () => `.L${fn.name}_${labelId++}`;

  // Control flow stack: each block remembers the label to jump to on `branch`/`end`
  const ctrlStack = [];

  // Prologue: save LR + variables we'll use
  emit.push(`.global ${fn.name}`);
  emit.push(`.type ${fn.name}, %function`);
  label(fn.name);

  // Allocate stack frame: save x29, x30, and the int callee-saves we use.
  // Float callee-saves (d8..d15) are stored separately because they mix
  // poorly with x-reg pairs in stp.
  const saveIntRegs = slotIntRaw.filter(r => r !== null); // x19,x20,...
  const saveFpRegs  = slotFpRaw.filter(r => r !== null);  // 8,9,...
  // 16 bytes per int pair + 16 bytes per fp pair (stp on d is 2*8=16).
  // Plus 16 for x29/x30 (always present).
  const intPairs = Math.ceil(saveIntRegs.length / 2);
  const fpPairs  = Math.ceil(saveFpRegs.length / 2);
  const frameSize = 16 + intPairs * 16 + fpPairs * 16;

  asm(`stp x29, x30, [sp, #-${frameSize}]!`);
  asm(`mov x29, sp`);

  // Save int regs in pairs
  let offset = 16;
  for (let i = 0; i < saveIntRegs.length; i += 2) {
    const r1 = saveIntRegs[i];
    const r2 = saveIntRegs[i+1];
    if (r2 !== undefined) asm(`stp x${r1}, x${r2}, [sp, #${offset}]`);
    else                  asm(`str x${r1}, [sp, #${offset}]`);
    offset += 16;
  }
  // Save fp regs (d-regs, 8 bytes each; pair them up)
  for (let i = 0; i < saveFpRegs.length; i += 2) {
    const r1 = saveFpRegs[i];
    const r2 = saveFpRegs[i+1];
    if (r2 !== undefined) asm(`stp d${r1}, d${r2}, [sp, #${offset}]`);
    else                  asm(`str d${r1}, [sp, #${offset}]`);
    offset += 16;
  }

  // Move params into their home regs. AAPCS64 uses two separate sequences:
  // int params go to w0..w7 in declaration order, float params to s0..s7.
  let intArgIx = 0, fpArgIx = 0;
  for (let i = 0; i < paramCount; i++) {
    if (isFloat(slotTypes[i])) {
      // float param arrives in s<fpArgIx>, save to s<8+...>
      asm(`fmov ${slotReg[i]}, s${fpArgIx}`);
      fpArgIx++;
    } else {
      asm(`mov ${slotReg[i]}, w${intArgIx}`);
      intArgIx++;
    }
  }

  // Helper: emit a 32-bit immediate load into w<reg>, handling
  // the full int range including negatives via movn/movz+movk.
  // AArch64 movn encodes ~imm: `movn Wd, #imm16` -> Wd = (~imm16) & 0xFFFF_FFFF.
  // For negative values small enough (low-16 bits = 0xFFFF after invert),
  // a single movn is enough; otherwise fall back to movz+movk.
  const loadImm32 = (reg, arg) => {
    const v = (arg | 0) >>> 0;              // unsigned 32-bit view
    const lo = v & 0xFFFF;
    const hi = (v >>> 16) & 0xFFFF;
    if (hi === 0) {
      asm(`mov w${reg}, #${lo}`);
    } else if (hi === 0xFFFF) {
      // Pure negative pattern: use movn so the upper 16 bits of the
      // 32-bit value are set to 1s without a second op.
      asm(`movn w${reg}, #${(~lo) & 0xFFFF}`);
    } else {
      asm(`mov w${reg}, #${lo}`);
      asm(`movk w${reg}, #${hi}, lsl #16`);
    }
  };

  // Emit the epilogue (restore spills and ret). Shared by `return`
  // and (if needed) a synthesized fallthrough return at end-of-body.
  const emitEpilogue = () => {
    let off = 16;
    for (let k = 0; k < saveIntRegs.length; k += 2) {
      const r1 = saveIntRegs[k];
      const r2 = saveIntRegs[k+1];
      if (r2 !== undefined) asm(`ldp x${r1}, x${r2}, [sp, #${off}]`);
      else                  asm(`ldr x${r1}, [sp, #${off}]`);
      off += 16;
    }
    for (let k = 0; k < saveFpRegs.length; k += 2) {
      const r1 = saveFpRegs[k];
      const r2 = saveFpRegs[k+1];
      if (r2 !== undefined) asm(`ldp d${r1}, d${r2}, [sp, #${off}]`);
      else                  asm(`ldr d${r1}, [sp, #${off}]`);
      off += 16;
    }
    asm(`ldp x29, x30, [sp], #${frameSize}`);
    asm(`ret`);
  };

  // Translate instructions
  for (let i = 0; i < instrs.length; i++) {
    const [op, arg] = instrs[i];

    switch (op) {
      case 'nop':
        asm(`nop`);
        break;

      case 'push':
        loadImm32(sp, arg);
        sp++;
        break;

      case 'get': {
        const r = slotReg[arg];
        if (r.startsWith('s')) asm(`fmov s${sp}, ${r}`);
        else                    asm(`mov w${sp}, ${r}`);
        sp++;
        break;
      }

      case 'set': {
        sp--;
        const r = slotReg[arg];
        if (r.startsWith('s')) asm(`fmov ${r}, s${sp}`);
        else                    asm(`mov ${r}, w${sp}`);
        break;
      }

      case 'tee': {
        // peek + store (stack unchanged)
        const r = slotReg[arg];
        if (r.startsWith('s')) asm(`fmov ${r}, s${sp-1}`);
        else                    asm(`mov ${r}, w${sp-1}`);
        break;
      }

      case 'drop':
        sp--;
        break;

      case 'dup':
        asm(`mov w${sp}, w${sp-1}`);
        sp++;
        break;

      case 'add': sp--; asm(`add w${sp-1}, w${sp-1}, w${sp}`); break;
      case 'sub': sp--; asm(`sub w${sp-1}, w${sp-1}, w${sp}`); break;
      case 'mul': sp--; asm(`mul w${sp-1}, w${sp-1}, w${sp}`); break;
      case 'div': sp--; asm(`sdiv w${sp-1}, w${sp-1}, w${sp}`); break;
      case 'mod':
        sp--;
        asm(`sdiv w16, w${sp-1}, w${sp}`);
        asm(`msub w${sp-1}, w16, w${sp}, w${sp-1}`);
        break;

      case 'and': sp--; asm(`and w${sp-1}, w${sp-1}, w${sp}`); break;
      case 'or':  sp--; asm(`orr w${sp-1}, w${sp-1}, w${sp}`); break;
      case 'xor': sp--; asm(`eor w${sp-1}, w${sp-1}, w${sp}`); break;
      case 'shl': sp--; asm(`lsl w${sp-1}, w${sp-1}, w${sp}`); break;
      case 'shr': sp--; asm(`asr w${sp-1}, w${sp-1}, w${sp}`); break;

      case 'eq':  sp--; asm(`cmp w${sp-1}, w${sp}`); asm(`cset w${sp-1}, eq`); break;
      case 'ne':  sp--; asm(`cmp w${sp-1}, w${sp}`); asm(`cset w${sp-1}, ne`); break;
      case 'lt':  sp--; asm(`cmp w${sp-1}, w${sp}`); asm(`cset w${sp-1}, lt`); break;
      case 'gt':  sp--; asm(`cmp w${sp-1}, w${sp}`); asm(`cset w${sp-1}, gt`); break;
      case 'le':  sp--; asm(`cmp w${sp-1}, w${sp}`); asm(`cset w${sp-1}, le`); break;
      case 'ge':  sp--; asm(`cmp w${sp-1}, w${sp}`); asm(`cset w${sp-1}, ge`); break;
      case 'eqz': asm(`cmp w${sp-1}, #0`); asm(`cset w${sp-1}, eq`); break;

      // Loads/stores still use 64-bit x for the address (pointers are 64-bit).
      // The value transferred is 32-bit for plain load/store (i32) or 8-bit for load8/store8.
      case 'load':  asm(`ldr w${sp-1}, [x${sp-1}]`); break;
      case 'store': sp -= 2; asm(`str w${sp+1}, [x${sp}]`); break;
      case 'load8': asm(`ldrb w${sp-1}, [x${sp-1}]`); break;
      case 'store8': sp -= 2; asm(`strb w${sp+1}, [x${sp}]`); break;

      // ─── Float (f32) ───
      // The arg slot of `pushf` holds the raw 32-bit IEEE-754 bit
      // pattern (placed there by nbasm). Materialize it into a GPR
      // then fmov to the float stack register.
      case 'pushf': {
        loadImm32(16, arg);           // stage bits in w16 (scratch)
        asm(`fmov s${sp}, w16`);
        sp++;
        break;
      }

      case 'fadd': sp--; asm(`fadd s${sp-1}, s${sp-1}, s${sp}`); break;
      case 'fsub': sp--; asm(`fsub s${sp-1}, s${sp-1}, s${sp}`); break;
      case 'fmul': sp--; asm(`fmul s${sp-1}, s${sp-1}, s${sp}`); break;
      case 'fdiv': sp--; asm(`fdiv s${sp-1}, s${sp-1}, s${sp}`); break;
      case 'fneg':       asm(`fneg s${sp-1}, s${sp-1}`); break;

      // Float load/store mirror int ones but transfer 32-bit FP.
      case 'fload':  asm(`ldr s${sp-1}, [x${sp-1}]`); break;
      case 'fstore': sp -= 2; asm(`str s${sp+1}, [x${sp}]`); break;

      // Int <-> float conversions: the source lives on the stack as
      // one type, and the result replaces it as the other. Because
      // w and s are disjoint register files, we have to move across.
      case 'i2f':  asm(`scvtf s${sp-1}, w${sp-1}`); break;
      case 'f2i':  asm(`fcvtzs w${sp-1}, s${sp-1}`); break;

      // Float comparisons: produce 0/1 into w<sp-1>, crossing register
      // files since the result is consumed as an int condition.
      case 'feq': sp--; asm(`fcmp s${sp-1}, s${sp}`); asm(`cset w${sp-1}, eq`); break;
      case 'fne': sp--; asm(`fcmp s${sp-1}, s${sp}`); asm(`cset w${sp-1}, ne`); break;
      case 'flt': sp--; asm(`fcmp s${sp-1}, s${sp}`); asm(`cset w${sp-1}, mi`); break;
      case 'fgt': sp--; asm(`fcmp s${sp-1}, s${sp}`); asm(`cset w${sp-1}, gt`); break;
      case 'fle': sp--; asm(`fcmp s${sp-1}, s${sp}`); asm(`cset w${sp-1}, ls`); break;
      case 'fge': sp--; asm(`fcmp s${sp-1}, s${sp}`); asm(`cset w${sp-1}, ge`); break;

      case 'if': {
        // pop condition, branch to end/else if zero
        sp--;
        const endLbl = nextLabel();
        // Remember sp so that else can reset, ensuring both branches
        // start from the same stack depth.
        // targetLbl mirrors endLbl so that branch/jump from inside an `if`
        // body lands at the if's end (matches wasm semantics).
        ctrlStack.push({ type: 'if', endLbl, targetLbl: endLbl, hasElse: false, spAtIf: sp });
        asm(`cbz w${sp}, ${endLbl}`);
        break;
      }

      case 'else': {
        const ctx = ctrlStack[ctrlStack.length - 1];
        const newEnd = nextLabel();
        asm(`b ${newEnd}`);
        label(ctx.endLbl);
        ctx.endLbl = newEnd;
        ctx.targetLbl = newEnd;     // keep targetLbl in sync with the new endLbl
        ctx.hasElse = true;
        // Reset sp to the depth at `if` so the else branch starts fresh.
        sp = ctx.spAtIf;
        break;
      }

      case 'block': {
        // A block's branch-target is the label AFTER its `end`. We
        // emit the label on `end`.
        const endLbl = nextLabel();
        ctrlStack.push({ type: 'block', targetLbl: endLbl, placeAt: 'end' });
        break;
      }

      case 'loop': {
        // A loop's branch-target is the label AT the `loop` (start),
        // so that `branch 0` from inside re-enters from the top.
        const topLbl = nextLabel();
        label(topLbl);
        ctrlStack.push({ type: 'loop', targetLbl: topLbl, placeAt: 'start' });
        break;
      }

      case 'branch': {
        // wasm br_if: pop i32 condition; if nonzero, branch to label
        // of the Nth enclosing construct (0 = innermost).
        sp--;
        const depth = arg | 0;
        const ctx = ctrlStack[ctrlStack.length - 1 - depth];
        if (!ctx) throw new Error(`branch ${depth}: no enclosing block`);
        asm(`cbnz w${sp}, ${ctx.targetLbl}`);
        break;
      }

      case 'jump': {
        // wasm br: unconditional branch to Nth enclosing construct.
        const depth = arg | 0;
        const ctx = ctrlStack[ctrlStack.length - 1 - depth];
        if (!ctx) throw new Error(`jump ${depth}: no enclosing block`);
        asm(`b ${ctx.targetLbl}`);
        break;
      }

      case 'end': {
        const ctx = ctrlStack.pop();
        if (!ctx) break;
        // For if/block the label lands here. For loop the label was
        // already emitted at the top, so `end` is just a drop.
        if (ctx.type === 'if' || ctx.placeAt === 'end') {
          label(ctx.targetLbl || ctx.endLbl);
        }
        break;
      }

      case 'return': {
        // Result is on top of stack if there's one. Where it goes depends
        // on the declared return type: w0 for int, s0 for f32.
        if (sp > 0) {
          if (isFloat(fn.returnType)) {
            if (sp - 1 !== 0) asm(`fmov s0, s${sp-1}`);
          } else {
            if (sp - 1 !== 0) asm(`mov w0, w${sp-1}`);
          }
          sp--;
        }
        emitEpilogue();
        break;
      }

      case 'call': {
        // arg is function name (string). Need to know its param count & types.
        const target = modules[arg] || HOST_EXTERNS[arg];
        if (!target) throw new Error(`unknown call target: ${arg}`);
        const pc = target.paramCount;
        const paramTypes = target.paramTypes || new Array(pc).fill('i32');
        const retIsFloat = isFloat(target.returnType);
        // Args are on top of NB stack: slots (sp-pc) .. (sp-1).
        const base = sp - pc;

        // Spill any live NB stack slots below the args. We don't track
        // per-slot types here, so we conservatively save both the int
        // and the float view of each low slot as 64-bit values — harmless
        // and ensures correctness regardless of which file the slot lives in.
        // (In practice `base` is usually 0 and this is a no-op.)
        const savedSlots = [];
        for (let k = 0; k < base; k++) savedSlots.push(k);
        const spillSpace = Math.ceil(savedSlots.length / 2) * 16
                         + Math.ceil(savedSlots.length / 2) * 16; // int + float halves
        let spillOff = 0;
        if (spillSpace > 0) {
          asm(`sub sp, sp, #${spillSpace}`);
          // Save int view
          for (let k = 0; k < savedSlots.length; k += 2) {
            const r1 = savedSlots[k], r2 = savedSlots[k+1];
            if (r2 !== undefined) asm(`stp x${r1}, x${r2}, [sp, #${spillOff}]`);
            else                  asm(`str x${r1}, [sp, #${spillOff}]`);
            spillOff += 16;
          }
          // Save float view
          for (let k = 0; k < savedSlots.length; k += 2) {
            const r1 = savedSlots[k], r2 = savedSlots[k+1];
            if (r2 !== undefined) asm(`stp d${r1}, d${r2}, [sp, #${spillOff}]`);
            else                  asm(`str d${r1}, [sp, #${spillOff}]`);
            spillOff += 16;
          }
        }

        // Marshal args per AAPCS64: ints consume w0..w7 in declaration order,
        // floats consume s0..s7 independently. Source slot k is in w<base+k>
        // for int params and s<base+k> for float params.
        //
        // Aliasing: the source NB slot and the target arg reg share the same
        // numeric index when base==0 for the common (short) arg patterns —
        // but only in the same register file. Because ints and floats live
        // in disjoint files (w vs s), cross-type args never collide, and a
        // 2-pass staged move handles any same-file shuffles.
        const targetIntReg = [];   // for each arg k, destination int reg (or null)
        const targetFpReg  = [];   // ditto for float reg
        let iArg = 0, fArg = 0;
        for (let k = 0; k < pc; k++) {
          if (isFloat(paramTypes[k])) {
            targetFpReg.push(fArg++);
            targetIntReg.push(null);
          } else {
            targetIntReg.push(iArg++);
            targetFpReg.push(null);
          }
        }
        // Stage (two-pass): first move each arg into a scratch reg in its
        // file, then move from scratch into the final arg reg.
        //   int scratch: w8..w15
        //   float scratch: s16..s23  (these are caller-saved in AAPCS)
        for (let k = 0; k < pc; k++) {
          if (targetFpReg[k] !== null) {
            asm(`fmov s${16 + k}, s${base + k}`);
          } else {
            asm(`mov w${8 + k}, w${base + k}`);
          }
        }
        for (let k = 0; k < pc; k++) {
          if (targetFpReg[k] !== null) {
            asm(`fmov s${targetFpReg[k]}, s${16 + k}`);
          } else {
            asm(`mov w${targetIntReg[k]}, w${8 + k}`);
          }
        }

        asm(`bl ${arg}`);

        // Park the return value into the source slot (in the correct file)
        // before restoring spills — otherwise the load would clobber s0/w0.
        if (target.returns && base !== 0) {
          if (retIsFloat) asm(`fmov s${base}, s0`);
          else            asm(`mov w${base}, w0`);
        }

        // Restore spills in reverse order of how they were saved.
        if (spillSpace > 0) {
          let off = 0;
          for (let k = 0; k < savedSlots.length; k += 2) {
            const r1 = savedSlots[k], r2 = savedSlots[k+1];
            if (r2 !== undefined) asm(`ldp x${r1}, x${r2}, [sp, #${off}]`);
            else                  asm(`ldr x${r1}, [sp, #${off}]`);
            off += 16;
          }
          for (let k = 0; k < savedSlots.length; k += 2) {
            const r1 = savedSlots[k], r2 = savedSlots[k+1];
            if (r2 !== undefined) asm(`ldp d${r1}, d${r2}, [sp, #${off}]`);
            else                  asm(`ldr d${r1}, [sp, #${off}]`);
            off += 16;
          }
          asm(`add sp, sp, #${spillSpace}`);
        }

        sp = base;
        if (target.returns) sp++;
        break;
      }

      default:
        throw new Error(`unhandled op: ${op}`);
    }
  }

  // If we fell through without return, add implicit epilogue
  // (shouldn't happen for well-formed NB with `return`)

  emit.push(`.size ${fn.name}, . - ${fn.name}`);
  return emit.join('\n');
}

// Emit whole program
const out = [];
out.push('.text');
out.push('.align 2');
for (const name in modules) {
  out.push(compileFunc(modules[name]));
  out.push('');
}

console.log(out.join('\n'));
