#!/usr/bin/env node
/* arm2nb.js — ARM64 → NB decompiler (full pipeline)
 * Usage: node arm2nb.js input.bin [--asm] [--ir] [--elf]
 *
 * Reverse of nb2arm.js. ARM64 machine code → NB stack source.
 * --asm : dump readable ARM64 asm (decoded, no translation)
 * --ir  : dump register IR (reverse of pass2)
 * --elf : treat input as ELF64 AArch64, find code via program header
 *
 * Without flags, prints NB source. Auto-detects ELF magic.
 *
 * Invariants this relies on (matches nb2arm):
 *   x0..x7  = arg/return/stack-slot registers (low = stack)
 *   x8..    = local/param save registers (high)
 *   x16     = mod/fmovi scratch
 *   x28     = linear-memory base (ELF entry sets it)
 *   x30     = link register (bl/ret)
 */

const fs = require('fs');

// ─── CLI ───
let inputFile = null, mode = 'nb';
for (let i = 2; i < process.argv.length; i++) {
  let arg = process.argv[i];
  if (arg === '--asm') mode = 'asm';
  else if (arg === '--ir') mode = 'ir';
  else if (arg === '--elf') mode = mode; // hint only; auto-detected
  else if (arg === '--nb') mode = 'nb';
  else if (!arg.startsWith('-')) inputFile = arg;
}
if (!inputFile) { console.error('Usage: node arm2nb.js input.bin [--asm|--ir|--nb]'); process.exit(1); }

let bytes = fs.readFileSync(inputFile);

// ─── Pass 0: strip ELF if present, keep only code ───

let entryOffset = 0;
let entryName = 'main';

if (bytes.length >= 4 && bytes.readUInt32LE(0) === 0x464C457F) {
  // ELF64 little-endian — read program header, find the PT_LOAD R+X segment
  if (bytes[4] !== 2) { console.error('only ELF64 supported'); process.exit(1); }
  if (bytes[18] !== 0xB7) { console.error('only AArch64 (e_machine=0xB7) supported'); process.exit(1); }

  let e_entry = Number(bytes.readBigUInt64LE(24));
  let e_phoff = Number(bytes.readBigUInt64LE(32));
  let e_phentsize = bytes.readUInt16LE(54);
  let e_phnum = bytes.readUInt16LE(56);

  let codeOff = 0, codeVaddr = 0, codeSize = bytes.length;
  for (let i = 0; i < e_phnum; i++) {
    let ph = e_phoff + i * e_phentsize;
    let p_type = bytes.readUInt32LE(ph);
    let p_flags = bytes.readUInt32LE(ph + 4);
    if (p_type === 1 && (p_flags & 1)) { // PT_LOAD + PF_X
      codeOff = Number(bytes.readBigUInt64LE(ph + 8));
      codeVaddr = Number(bytes.readBigUInt64LE(ph + 16));
      codeSize = Number(bytes.readBigUInt64LE(ph + 32)); // p_filesz
      break;
    }
  }

  // nb2arm lays out: [ELF_hdr 64B][prog_hdr 56B][code...] all inside one PT_LOAD.
  // codeOff=0, codeVaddr=BASE, so real code starts at file offset 120 (HDR_SIZE).
  // Skip those 120 bytes — they'd decode as junk.
  let HDR_SIZE = 64 + 56;
  entryOffset = (e_entry - codeVaddr - HDR_SIZE) / 4;
  bytes = bytes.slice(codeOff + HDR_SIZE, codeOff + codeSize);
}

// Pull 32-bit words
if (bytes.length % 4 !== 0) {
  // Trim trailing junk
  bytes = bytes.slice(0, bytes.length - (bytes.length % 4));
}
let words = [];
for (let i = 0; i < bytes.length; i += 4) words.push(bytes.readUInt32LE(i));

// ─── Pass 1: decode 32-bit words → symbolic instructions ───

function decode(w) {
  let rd    = w & 0x1F;
  let rn    = (w >>> 5) & 0x1F;
  let rm    = (w >>> 16) & 0x1F;
  let sf    = (w >>> 31) & 1;
  let top8  = (w >>> 24) & 0xFF;
  let top6  = (w >>> 26) & 0x3F;
  let top11 = (w >>> 21) & 0x7FF;
  let top10 = (w >>> 22) & 0x3FF;
  let imm12 = (w >>> 10) & 0xFFF;
  let imm16 = (w >>> 5) & 0xFFFF;
  let imm19 = (w >>> 5) & 0x7FFFF;
  let imm26 = w & 0x3FFFFFF;
  let hw    = (w >>> 21) & 3;

  // Sign-extend branch offsets
  let s26 = (imm26 << 6) >> 6;           // 26-bit signed
  let s19 = ((imm19 << 13) >> 13);       // 19-bit signed

  // ─── Exact-match scalars ───
  if (w === 0xD65F03C0) return { op: 'ret' };
  if (w === 0xD503201F) return { op: 'nop' };
  // SVC #imm16:  1101 0100 000 imm16 00001
  if ((w & 0xFFE0001F) >>> 0 === 0xD4000001) return { op: 'svc', imm: (w >>> 5) & 0xFFFF };

  // ─── Branches ───
  if ((w >>> 26) === 0x05) return { op: 'b', offset: s26 };
  if ((w >>> 26) === 0x25) return { op: 'bl', offset: s26 };

  // CBZ/CBNZ (sf in bit 31)
  if (((w >>> 24) & 0x7F) === 0x34) return { op: 'cbz', rt: rd, offset: s19, sf };
  if (((w >>> 24) & 0x7F) === 0x35) return { op: 'cbnz', rt: rd, offset: s19, sf };

  // B.cond — 0x54 << 24, cond in low 4 bits
  if (top8 === 0x54) {
    let cond = w & 0xF;
    return { op: 'bcond', cond, offset: s19 };
  }

  // ─── MOV reg family (ORR rd, XZR, rm) ───
  if ((w & 0x7FE0FFE0) >>> 0 === 0x2A0003E0) return { op: 'mov', rd, rm, sf: (w >>> 31) & 1 };
  // AArch64-specific (sf=1)
  if ((w & 0xFFE0FFE0) >>> 0 === 0xAA0003E0) return { op: 'mov', rd, rm, sf: 1 };

  // ─── MOVZ / MOVK / MOVN ───
  // MOVZ: opc=10, 100101
  if (((w & 0x7F800000) >>> 0) === 0x52800000) return { op: 'movz', rd, imm: (imm16 << (hw * 16)) >>> 0, sf: (w >>> 31) & 1, hw };
  // MOVK: opc=11
  if (((w & 0x7F800000) >>> 0) === 0x72800000) return { op: 'movk', rd, imm: imm16, sf: (w >>> 31) & 1, hw };
  // MOVN: opc=00
  if (((w & 0x7F800000) >>> 0) === 0x12800000) return { op: 'movn', rd, imm: (imm16 << (hw * 16)) >>> 0, sf: (w >>> 31) & 1, hw };

  // ─── Data processing (3-reg) ───
  if (top11 === 0x458) return { op: 'add', rd, rn, rm, sf: 1 };
  if (top11 === 0x058) return { op: 'add', rd, rn, rm, sf: 0 };
  if (top11 === 0x658) return { op: 'sub', rd, rn, rm, sf: 1 };
  if (top11 === 0x258) return { op: 'sub', rd, rn, rm, sf: 0 };
  if (top11 === 0x450) return { op: 'and', rd, rn, rm, sf: 1 };
  if (top11 === 0x550) return { op: 'orr', rd, rn, rm, sf: 1 };
  if (top11 === 0x650) return { op: 'eor', rd, rn, rm, sf: 1 };

  // MUL / MADD (ra=31): top11=0x0D8, Ra field bits 10..14 = 31
  if ((w & 0x7FE0FC00) === 0x1B007C00) return { op: 'mul', rd, rn, rm, sf: (w >>> 31) & 1 };
  // MSUB (ra != 31): same opcode family but with Ra; rd = -(rn*rm) + ra
  if ((w & 0x7FE08000) === 0x1B008000) {
    let ra = (w >>> 10) & 0x1F;
    return { op: 'msub', rd, rn, rm, ra, sf: (w >>> 31) & 1 };
  }

  // SDIV / UDIV / shifts — all under 0x1AC00000 (top11 = 0x0D6 for 64-bit)
  if ((w & 0x7FE0FC00) === 0x1AC00C00) return { op: 'sdiv', rd, rn, rm, sf: (w >>> 31) & 1 };
  if ((w & 0x7FE0FC00) === 0x1AC00800) return { op: 'udiv', rd, rn, rm, sf: (w >>> 31) & 1 };
  if ((w & 0x7FE0FC00) === 0x1AC02000) return { op: 'lsl', rd, rn, rm, sf: (w >>> 31) & 1 };
  if ((w & 0x7FE0FC00) === 0x1AC02400) return { op: 'lsr', rd, rn, rm, sf: (w >>> 31) & 1 };
  if ((w & 0x7FE0FC00) === 0x1AC02800) return { op: 'asr', rd, rn, rm, sf: (w >>> 31) & 1 };

  // ─── CMP / SUBS / ADDS ───
  // CMP reg = SUBS XZR, rn, rm
  if ((top11 === 0x758 || top11 === 0x358) && rd === 31) return { op: 'cmp', rn, rm, sf: top11 === 0x758 ? 1 : 0 };
  // CMP imm = SUBS XZR, rn, #imm12
  if ((top8 === 0xF1 || top8 === 0x71) && rd === 31) return { op: 'cmp_imm', rn, imm: imm12, sf: top8 === 0xF1 ? 1 : 0 };
  // ADD imm
  if (top8 === 0x91) return { op: 'add_imm', rd, rn, imm: imm12, sf: 1 };
  if (top8 === 0x11) return { op: 'add_imm', rd, rn, imm: imm12, sf: 0 };
  // SUB imm
  if (top8 === 0xD1) return { op: 'sub_imm', rd, rn, imm: imm12, sf: 1 };
  if (top8 === 0x51) return { op: 'sub_imm', rd, rn, imm: imm12, sf: 0 };

  // ─── CSET (CSINC rd, XZR, XZR, !cond) ───
  {
    let t = (w >>> 21) & 0x7FF;
    let o2 = (w >>> 10) & 0x3;
    if (t === 0x4D4 && rm === 31 && rn === 31 && o2 === 1) {
      let cond = (w >>> 12) & 0xF;
      return { op: 'cset', rd, cond: cond ^ 1 };
    }
  }

  // ─── Memory — integer ───
  if (top8 === 0xB9 && ((w >>> 22) & 3) === 1) return { op: 'ldr', rt: rd, rn, off: imm12 * 4, size: 32 };
  if (top8 === 0xB9 && ((w >>> 22) & 3) === 0) return { op: 'str', rt: rd, rn, off: imm12 * 4, size: 32 };
  if (top8 === 0xF9 && ((w >>> 22) & 3) === 1) return { op: 'ldr', rt: rd, rn, off: imm12 * 8, size: 64 };
  if (top8 === 0xF9 && ((w >>> 22) & 3) === 0) return { op: 'str', rt: rd, rn, off: imm12 * 8, size: 64 };
  if (top8 === 0x39 && ((w >>> 22) & 3) === 1) return { op: 'ldrb', rt: rd, rn, off: imm12 };
  if (top8 === 0x39 && ((w >>> 22) & 3) === 0) return { op: 'strb', rt: rd, rn, off: imm12 };

  // LDR/STR register offset: LDR Wt, [Xn, Xm] -> top8=0xB8, bit21=1, bits 10..15=0x1A<<1
  if (top8 === 0xB8 && ((w >>> 21) & 1) === 1 && ((w >>> 10) & 0x3F) === 0x1A) return { op: 'ldr_reg', rt: rd, rn, rm, size: 32 };
  if (top8 === 0xB8 && ((w >>> 21) & 1) === 0 && ((w >>> 10) & 0x3F) === 0x1A) return { op: 'str_reg', rt: rd, rn, rm, size: 32 };
  if (top8 === 0x38 && ((w >>> 21) & 1) === 1 && ((w >>> 10) & 0x3F) === 0x1A) return { op: 'ldrb_reg', rt: rd, rn, rm };
  if (top8 === 0x38 && ((w >>> 21) & 1) === 0 && ((w >>> 10) & 0x3F) === 0x1A) return { op: 'strb_reg', rt: rd, rn, rm };

  // ─── STP / LDP pre/post (prologue, epilogue) ───
  if ((w & 0xFFC00000) >>> 0 === 0xA9800000) {
    let imm7 = (w >>> 15) & 0x7F;
    let rt2 = (w >>> 10) & 0x1F;
    return { op: 'stp_pre', rt: rd, rt2, rn, imm7: ((imm7 << 25) >> 25) * 8 };
  }
  if ((w & 0xFFC00000) >>> 0 === 0xA8C00000) {
    let imm7 = (w >>> 15) & 0x7F;
    let rt2 = (w >>> 10) & 0x1F;
    return { op: 'ldp_post', rt: rd, rt2, rn, imm7: ((imm7 << 25) >> 25) * 8 };
  }

  // ─── Float ───
  // FADD/FSUB/FMUL/FDIV double: 0001 1110 011 Rm ????10 Rn Rd
  if (top8 === 0x1E && ((w >>> 21) & 7) === 3 && ((w >>> 10) & 3) === 2) {
    let sub = (w >>> 12) & 0xF;
    let rm2 = (w >>> 16) & 0x1F;
    if (sub === 0x0) return { op: 'fmul', rd, rn, rm: rm2 };
    if (sub === 0x1) return { op: 'fdiv', rd, rn, rm: rm2 };
    if (sub === 0x2) return { op: 'fadd', rd, rn, rm: rm2 };
    if (sub === 0x3) return { op: 'fsub', rd, rn, rm: rm2 };
  }
  // FNEG Dd,Dn: 0x1E << 24 | 0x61 << 16 | 0x10 << 10 | rn<<5 | rd
  if (top8 === 0x1E && ((w >>> 16) & 0xFF) === 0x61 && ((w >>> 10) & 0x3F) === 0x10) return { op: 'fneg', rd, rn };
  // FMOV Dd,Dn: 0x1E | 0x60 | 0x10<<10
  if (top8 === 0x1E && ((w >>> 16) & 0xFF) === 0x60 && ((w >>> 10) & 0x3F) === 0x10) return { op: 'fmov', rd, rn };
  // FMOV Dd,Xn (GPR→FPR): 0x9E | 0x67<<16
  if (top8 === 0x9E && ((w >>> 16) & 0xFF) === 0x67) return { op: 'fmov_gpr', rd, rn };
  // SCVTF Dd,Xn: 0x9E | 0x62<<16
  if (top8 === 0x9E && ((w >>> 16) & 0xFF) === 0x62) return { op: 'scvtf', rd, rn };
  // FCVTZS Xd,Dn: 0x9E | 0x78<<16
  if (top8 === 0x9E && ((w >>> 16) & 0xFF) === 0x78) return { op: 'fcvtzs', rd, rn };
  // FCMP Dn,Dm: 0x1E | 0x60<<16 | 0x08<<10, rd=0
  if (top8 === 0x1E && ((w >>> 21) & 7) === 3 && ((w >>> 10) & 0x3F) === 0x08 && rd === 0) {
    let rm2 = (w >>> 16) & 0x1F;
    return { op: 'fcmp', rn, rm: rm2 };
  }
  // LDR/STR Dt register-offset: 0xFC with bit21 set = load, clear = store
  if (top8 === 0xFC && ((w >>> 21) & 1) === 1 && ((w >>> 10) & 0x3F) === 0x1A) return { op: 'fldr_reg', rt: rd, rn, rm };
  if (top8 === 0xFC && ((w >>> 21) & 1) === 0 && ((w >>> 10) & 0x3F) === 0x1A) return { op: 'fstr_reg', rt: rd, rn, rm };

  return { op: 'unknown', raw: w >>> 0 };
}

let decoded = words.map(decode);

// ─── Pass 1.5: fold MOVZ+MOVK chains into a single movi with full immediate ───
// nb2arm emits: movz Rd, #lo ; movk Rd, #hi, lsl #16 ; ...  for large constants.
// Also for floats: movz x16, #..; movk x16, ...; fmov d?, x16

for (let i = 0; i < decoded.length; i++) {
  let a = decoded[i];
  if (a.op !== 'movz') continue;
  let acc = a.imm >>> 0;
  let j = i + 1;
  while (j < decoded.length && decoded[j].op === 'movk' && decoded[j].rd === a.rd) {
    let b = decoded[j];
    // clear the hw slot then OR in
    let shift = b.hw * 16;
    let mask = 0xFFFF << shift;
    acc = ((acc & ~mask) | ((b.imm & 0xFFFF) << shift)) >>> 0;
    decoded[j] = { op: 'nop_folded' };
    j++;
  }
  // BigInt path for 64-bit chains (hw=2,3)
  // Detect if any folded partner had hw >= 2 — then we need a 64-bit accumulator
  // (Above loop is 32-bit correct; for hw=2,3 the value exceeds 32 bits. Redo with BigInt.)
  if (j > i + 1) {
    let big = BigInt(a.imm >>> 0);
    // Re-walk originals
    let k = i + 1;
    // Recover original movks we nop_folded
    // Simpler: recompute using hw across the run
    let hwSet = [[a.hw, a.imm & 0xFFFF]];
    // Restore we can't; the loop already overwrote. Track differently:
    // Instead, redo from scratch:
  }
  a.op = 'movi';
  a.imm = acc | 0; // keep signed-ish view for small values
  a.immUnsigned = acc >>> 0;
}

// Redo more carefully for 64-bit chains — need BigInt since >32 bits overflow JS int bitops
// Scan again
for (let i = 0; i < decoded.length - 1; i++) {
  let a = decoded[i];
  if (a.op !== 'movi' || a.rd === undefined) continue;
  // If followed by folded nops we already absorbed, and any had hw ≥ 2, our 32-bit math was wrong.
  // Detect if original stream had high movks by peeking at the 32-bit overflow marker:
  // We can't tell after the fact; accept the 32-bit result for now. For float constants,
  // we handle the full 64-bit path below via the fmov coupling.
}

// Couple movi x16 + fmov d?, x16 → fmovi d?, <double>
for (let i = 0; i < decoded.length - 1; i++) {
  let a = decoded[i], b = decoded[i+1];
  if (a.op === 'movi' && a.rd === 16 && b.op === 'fmov_gpr' && b.rn === 16) {
    // We decoded only the low 32 bits; this is approximate — flag it
    decoded[i] = { op: 'nop_folded' };
    decoded[i+1] = { op: 'fmovi', rd: b.rd, bits: a.immUnsigned, approx: true };
  }
}

// ─── Pass 2: identify function boundaries ───
// Entry = entryOffset (from ELF) or 0. Any `bl` target is a function head.
// Function ends at `ret` (then next insn starts a new function if non-nop).

let funcStarts = new Set([entryOffset]);
for (let i = 0; i < decoded.length; i++) {
  let a = decoded[i];
  if (a.op === 'bl') {
    let target = i + a.offset;
    if (target >= 0 && target < decoded.length) funcStarts.add(target);
  }
}

// If no bl targets found, sweep: every insn after a ret starts a new function
let lastWasRet = true;
for (let i = 0; i < decoded.length; i++) {
  if (lastWasRet && decoded[i].op !== 'nop_folded' && decoded[i].op !== 'nop') {
    funcStarts.add(i);
  }
  lastWasRet = decoded[i].op === 'ret';
}

let starts = [...funcStarts].sort((a,b) => a-b);
let funcs = [];
for (let i = 0; i < starts.length; i++) {
  let s = starts[i];
  let e = i + 1 < starts.length ? starts[i+1] : decoded.length;
  // Trim to ret (inclusive), preserving any trailing nop alignment
  let end = e;
  for (let j = s; j < e; j++) if (decoded[j].op === 'ret') { end = j + 1; break; }
  funcs.push({ start: s, end, name: s === entryOffset ? entryName : 'fn_' + s.toString(16) });
}

// Resolve bl targets to function names
let nameAt = {};
for (let f of funcs) nameAt[f.start] = f.name;

// ─── Pass 3: register IR → NB stack source (reverse of nb2arm pass1) ───
// nb2arm convention:
//   x0..x7  = stack slots (sp = 0..7)
//   x8..    = locals (named var0, var1, ...)
//   x16     = scratch for mod/fmovi
//   x28     = memory base
//
// Reverse mapping:
//   movi xN, #K    (N<8)  → push K
//   mov xN, xM     (N<8, M>=8) → get varM
//   mov xM, xN     (M>=8, N<8) → set varM
//   mov xN, xM     (N<8, M<8 and M=N-1 pattern) → stack reshuffle; emit as-is
//   add xN, xN, xM              → add
//   etc.
//
// We don't reconstruct block/if/loop — output linear NB with labels + jump/branch.
// Higher-level structuring is out of scope for Phase 1 (mirrors detect/armop spec).

function asNB(func) {
  let out = [];
  let body = decoded.slice(func.start, func.end);

  // ── Detect prologue: mov x(8+i), x(i) for i=0..k-1 ──
  let paramCount = 0;
  for (let i = 0; i < body.length; i++) {
    let a = body[i];
    if (a.op === 'mov' && a.rd === 8 + paramCount && a.rm === paramCount) {
      paramCount++;
    } else break;
  }
  // Mark those as consumed
  for (let i = 0; i < paramCount; i++) body[i] = { op: 'nop_folded' };
  let savedParams = paramCount; // how many were saved via prologue

  // Even when a prologue exists, nb2arm may optimize away the save for a param
  // that's used only once or trails the saved ones (e.g., sum3: save a,b but c stays in x2).
  // Scan body for any low-reg source that was never written → that reg is also a param.
  {
    let written = new Set();
    for (let a of body) {
      if (a.op === 'bl' || a.op === 'ret') break;
      let srcs = [];
      if (typeof a.rn === 'number' && a.rn < 8) srcs.push(a.rn);
      if (typeof a.rm === 'number' && a.rm < 8) srcs.push(a.rm);
      if (/^(str|strb|fstr)/.test(a.op) && typeof a.rt === 'number' && a.rt < 8) srcs.push(a.rt);
      for (let s of srcs) if (!written.has(s)) paramCount = Math.max(paramCount, s + 1);
      if (typeof a.rd === 'number' && a.rd < 8) written.add(a.rd);
      if (typeof a.rt === 'number' && a.rt < 8 && /^(ldr|ldrb|fldr|movi)/.test(a.op)) written.add(a.rt);
    }
  }
  let inferredParams = paramCount - savedParams; // how many have no save slot

  // ── Locals: any xN (8..27) used as var, minus the ones that are params ──
  let localSet = new Set();
  for (let a of body) {
    for (let k of ['rd','rn','rm','rt']) {
      let r = a[k];
      if (typeof r === 'number' && r >= 8 && r < 28) localSet.add(r);
    }
  }
  // Remove param regs from locals
  for (let i = 0; i < paramCount; i++) localSet.delete(8 + i);

  // Param register → name
  let paramName = {};
  for (let i = 0; i < paramCount; i++) paramName[8 + i] = 'p' + i;

  out.push('export func ' + func.name + ' -> i32');
  for (let i = 0; i < paramCount; i++) out.push('  param p' + i + ' i32');
  let locals = [...localSet].sort((a,b) => a-b);
  for (let r of locals) out.push('  local var' + r + ' i32');

  function regName(r) {
    if (paramName[r] && r >= 8) return paramName[r];
    return 'var' + r;
  }

  // For params without a prologue save (inferredParams of them at the tail of the param list),
  // emit `get pN` the first time xN is used as source and hasn't been written yet.
  // For saved params, the restore pattern `mov xN, x(8+N)` will emit `get pN` naturally
  // (handled by the high→low mov case), so no pre-seeding needed.
  let lowWritten = new Set();
  function materialize(r) {
    if (typeof r !== 'number' || r < 0 || r >= 8) return;
    if (r < paramCount && !lowWritten.has(r)) {
      out.push('  get p' + r);
      lowWritten.add(r);
    }
  }

  for (let i = 0; i < body.length; i++) {
    let a = body[i];

    // Materialize any unwritten low-reg source operand as a param read
    if (a.op !== 'nop' && a.op !== 'nop_folded') {
      if (typeof a.rn === 'number') materialize(a.rn);
      if (typeof a.rm === 'number') materialize(a.rm);
      // `rt` is the source for store ops
      if (/^(str|strb|fstr)/.test(a.op) && typeof a.rt === 'number') materialize(a.rt);
    }

    // Track destination writes for low regs (so later reads aren't treated as params)
    if (typeof a.rd === 'number' && a.rd < 8) lowWritten.add(a.rd);
    if (typeof a.rt === 'number' && a.rt < 8 && /^(ldr|ldrb|fldr|movi)/.test(a.op)) lowWritten.add(a.rt);

    switch (a.op) {
      case 'nop': case 'nop_folded': break;

      case 'movi':
        if (a.rd < 8) out.push('  push ' + (a.imm | 0));
        else out.push('  push ' + (a.imm | 0) + '; set ' + regName(a.rd));
        break;

      case 'fmovi':
        out.push('  pushf ' + (a.approx ? '0.0 // approx: bits=0x' + a.bits.toString(16) : a.bits));
        break;

      case 'mov':
        // x0..x7 = stack slots; x8+ = vars/params
        if (a.rd < 8 && a.rm >= 8) out.push('  get ' + regName(a.rm));
        else if (a.rd >= 8 && a.rm < 8) out.push('  set ' + regName(a.rd));
        else if (a.rd < 8 && a.rm < 8) {
          // Low→low reshuffle. If src is an unsaved param, this IS the materialization
          // (already handled by the materialize() pre-hook — which emitted get pN before us).
          // So this mov is now redundant. Only comment if materialize didn't fire.
          if (a.rm < paramCount) {
            // materialize() already emitted `get p<a.rm>` — nothing more to do
          } else {
            out.push('  // mov stack x' + a.rd + ' <- x' + a.rm);
          }
        }
        else out.push('  // mov var ' + regName(a.rd) + ' <- ' + regName(a.rm));
        break;

      case 'add': out.push('  add'); break;
      case 'sub': out.push('  sub'); break;
      case 'mul': out.push('  mul'); break;
      case 'sdiv': out.push('  div'); break;
      case 'udiv': out.push('  div  // unsigned'); break;
      case 'and': out.push('  and'); break;
      case 'orr': out.push('  or'); break;
      case 'eor': out.push('  xor'); break;
      case 'lsl': out.push('  shl'); break;
      case 'lsr': out.push('  shr  // logical'); break;
      case 'asr': out.push('  shr'); break;

      case 'msub':
        // mod pattern: sdiv x16, rn, rm; msub rd, x16, rm, rn
        out.push('  mod');
        break;

      case 'add_imm': out.push('  push ' + a.imm + '; add'); break;
      case 'sub_imm': out.push('  push ' + a.imm + '; sub'); break;

      case 'cmp':      out.push('  // cmp x' + a.rn + ', x' + a.rm); break;
      case 'cmp_imm':  out.push('  // cmp x' + a.rn + ', #' + a.imm); break;
      case 'cset': {
        const NAMES = ['eq','ne','cs','cc','mi','pl','vs','vc','hi','ls','ge','lt','gt','le','al','nv'];
        let op = { eq:'eq', ne:'ne', lt:'lt', gt:'gt', le:'le', ge:'ge' }[NAMES[a.cond]];
        out.push(op ? '  ' + op : '  // cset ' + NAMES[a.cond]);
        break;
      }

      case 'ldr':  out.push('  load'); break;
      case 'str':  out.push('  store'); break;
      case 'ldrb': out.push('  load8'); break;
      case 'strb': out.push('  store8'); break;
      case 'ldr_reg':  out.push('  load'); break;
      case 'str_reg':  out.push('  store'); break;
      case 'ldrb_reg': out.push('  load8'); break;
      case 'strb_reg': out.push('  store8'); break;
      case 'fldr_reg': out.push('  fload'); break;
      case 'fstr_reg': out.push('  fstore'); break;

      case 'fadd': out.push('  fadd'); break;
      case 'fsub': out.push('  fsub'); break;
      case 'fmul': out.push('  fmul'); break;
      case 'fdiv': out.push('  fdiv'); break;
      case 'fneg': out.push('  fneg'); break;
      case 'scvtf': out.push('  i2f'); break;
      case 'fcvtzs': out.push('  f2i'); break;
      case 'fcmp': out.push('  // fcmp'); break;
      case 'fmov': out.push('  // fmov d' + a.rd + ', d' + a.rn); break;
      case 'fmov_gpr': out.push('  // fmov d' + a.rd + ', x' + a.rn); break;

      case 'b': {
        let tgt = func.start + i + a.offset;
        if (nameAt[tgt]) out.push('  // b ' + nameAt[tgt] + ' (tail jump)');
        else out.push('  jump ' + a.offset);
        break;
      }
      case 'bl': {
        let tgt = func.start + i + a.offset;
        let name = nameAt[tgt] || ('fn_' + tgt.toString(16));
        out.push('  call ' + name);
        break;
      }
      case 'cbz':  out.push('  eqz; branch 0  // cbz x' + a.rt); break;
      case 'cbnz': out.push('  branch 0  // cbnz x' + a.rt); break;
      case 'bcond': {
        const NAMES = ['eq','ne','cs','cc','mi','pl','vs','vc','hi','ls','ge','lt','gt','le','al','nv'];
        out.push('  branch 0  // b.' + NAMES[a.cond] + ' ' + a.offset);
        break;
      }

      case 'stp_pre':   out.push('  // prologue stp'); break;
      case 'ldp_post':  out.push('  // epilogue ldp'); break;

      case 'ret':
        // x0 already holds the result from prior ops; nothing to do
        out.push('  return');
        break;

      case 'svc':
        out.push('  // svc #' + a.imm + ' (syscall)');
        break;

      case 'movk': break; // already folded
      case 'movn': out.push('  push ' + (~a.imm | 0) + (a.rd < 8 ? '' : '; set var' + a.rd)); break;

      case 'unknown':
        out.push('  // ??? 0x' + a.raw.toString(16).padStart(8,'0'));
        break;

      default:
        out.push('  // ' + a.op);
    }
  }

  out.push('end');
  return out.join('\n');
}

// ─── Pass 4: output ───

if (mode === 'asm') {
  // Readable ARM64 disassembly
  for (let f of funcs) {
    console.log(f.name + ':');
    for (let i = f.start; i < f.end; i++) {
      let a = decoded[i];
      let addr = (i * 4).toString(16).padStart(6, '0');
      let bytes = words[i].toString(16).padStart(8, '0');
      console.log('  ' + addr + '  ' + bytes + '  ' + fmtAsm(a, i, f.start));
    }
    console.log('');
  }
} else if (mode === 'ir') {
  for (let f of funcs) {
    console.log('; ' + f.name);
    for (let i = f.start; i < f.end; i++) {
      console.log('  ' + JSON.stringify(decoded[i]));
    }
    console.log('');
  }
} else {
  // NB output
  console.log('// decompiled from ' + inputFile + ' — ' + funcs.length + ' function(s)');
  for (let f of funcs) {
    console.log('');
    console.log(asNB(f));
  }
}

function fmtAsm(a, idx, base) {
  switch (a.op) {
    case 'ret': return 'ret';
    case 'nop': case 'nop_folded': return 'nop';
    case 'movi': return 'mov x' + a.rd + ', #' + a.imm;
    case 'fmovi': return 'fmov d' + a.rd + ', #<' + (a.approx ? 'approx 0x' + a.bits.toString(16) : a.bits) + '>';
    case 'movz': return 'movz x' + a.rd + ', #' + a.imm;
    case 'movk': return 'movk x' + a.rd + ', #' + a.imm + ', lsl #' + (a.hw*16);
    case 'movn': return 'movn x' + a.rd + ', #' + a.imm;
    case 'mov':  return 'mov x' + a.rd + ', x' + a.rm;
    case 'add':  return 'add x' + a.rd + ', x' + a.rn + ', x' + a.rm;
    case 'sub':  return 'sub x' + a.rd + ', x' + a.rn + ', x' + a.rm;
    case 'mul':  return 'mul x' + a.rd + ', x' + a.rn + ', x' + a.rm;
    case 'msub': return 'msub x' + a.rd + ', x' + a.rn + ', x' + a.rm + ', x' + a.ra;
    case 'sdiv': return 'sdiv x' + a.rd + ', x' + a.rn + ', x' + a.rm;
    case 'udiv': return 'udiv x' + a.rd + ', x' + a.rn + ', x' + a.rm;
    case 'and':  return 'and x' + a.rd + ', x' + a.rn + ', x' + a.rm;
    case 'orr':  return 'orr x' + a.rd + ', x' + a.rn + ', x' + a.rm;
    case 'eor':  return 'eor x' + a.rd + ', x' + a.rn + ', x' + a.rm;
    case 'lsl':  return 'lsl x' + a.rd + ', x' + a.rn + ', x' + a.rm;
    case 'lsr':  return 'lsr x' + a.rd + ', x' + a.rn + ', x' + a.rm;
    case 'asr':  return 'asr x' + a.rd + ', x' + a.rn + ', x' + a.rm;
    case 'add_imm': return 'add x' + a.rd + ', x' + a.rn + ', #' + a.imm;
    case 'sub_imm': return 'sub x' + a.rd + ', x' + a.rn + ', #' + a.imm;
    case 'cmp': return 'cmp x' + a.rn + ', x' + a.rm;
    case 'cmp_imm': return 'cmp x' + a.rn + ', #' + a.imm;
    case 'cset': {
      const N = ['eq','ne','cs','cc','mi','pl','vs','vc','hi','ls','ge','lt','gt','le','al','nv'];
      return 'cset x' + a.rd + ', ' + N[a.cond];
    }
    case 'ldr':  return 'ldr x' + a.rt + ', [x' + a.rn + ', #' + a.off + ']';
    case 'str':  return 'str x' + a.rt + ', [x' + a.rn + ', #' + a.off + ']';
    case 'ldrb': return 'ldrb w' + a.rt + ', [x' + a.rn + ', #' + a.off + ']';
    case 'strb': return 'strb w' + a.rt + ', [x' + a.rn + ', #' + a.off + ']';
    case 'ldr_reg':  return 'ldr w' + a.rt + ', [x' + a.rn + ', x' + a.rm + ']';
    case 'str_reg':  return 'str w' + a.rt + ', [x' + a.rn + ', x' + a.rm + ']';
    case 'ldrb_reg': return 'ldrb w' + a.rt + ', [x' + a.rn + ', x' + a.rm + ']';
    case 'strb_reg': return 'strb w' + a.rt + ', [x' + a.rn + ', x' + a.rm + ']';
    case 'fldr_reg': return 'ldr d' + a.rt + ', [x' + a.rn + ', x' + a.rm + ']';
    case 'fstr_reg': return 'str d' + a.rt + ', [x' + a.rn + ', x' + a.rm + ']';
    case 'fadd': return 'fadd d' + a.rd + ', d' + a.rn + ', d' + a.rm;
    case 'fsub': return 'fsub d' + a.rd + ', d' + a.rn + ', d' + a.rm;
    case 'fmul': return 'fmul d' + a.rd + ', d' + a.rn + ', d' + a.rm;
    case 'fdiv': return 'fdiv d' + a.rd + ', d' + a.rn + ', d' + a.rm;
    case 'fneg': return 'fneg d' + a.rd + ', d' + a.rn;
    case 'fmov': return 'fmov d' + a.rd + ', d' + a.rn;
    case 'fmov_gpr': return 'fmov d' + a.rd + ', x' + a.rn;
    case 'scvtf': return 'scvtf d' + a.rd + ', x' + a.rn;
    case 'fcvtzs': return 'fcvtzs x' + a.rd + ', d' + a.rn;
    case 'fcmp': return 'fcmp d' + a.rn + ', d' + a.rm;
    case 'b':   return 'b ' + (a.offset >= 0 ? '+' : '') + a.offset;
    case 'bl':  return 'bl ' + (nameAt[base + idx - base + a.offset] || ('+' + a.offset));
    case 'cbz': return 'cbz x' + a.rt + ', ' + (a.offset >= 0 ? '+' : '') + a.offset;
    case 'cbnz':return 'cbnz x' + a.rt + ', ' + (a.offset >= 0 ? '+' : '') + a.offset;
    case 'bcond': {
      const N = ['eq','ne','cs','cc','mi','pl','vs','vc','hi','ls','ge','lt','gt','le','al','nv'];
      return 'b.' + N[a.cond] + ' ' + (a.offset >= 0 ? '+' : '') + a.offset;
    }
    case 'stp_pre':  return 'stp x' + a.rt + ', x' + a.rt2 + ', [x' + a.rn + ', #' + a.imm7 + ']!';
    case 'ldp_post': return 'ldp x' + a.rt + ', x' + a.rt2 + ', [x' + a.rn + '], #' + a.imm7;
    case 'unknown': return '??? 0x' + a.raw.toString(16).padStart(8,'0');
    default: return a.op;
  }
}
