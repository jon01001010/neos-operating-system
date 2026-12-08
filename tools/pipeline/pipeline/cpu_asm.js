#!/usr/bin/env node
/* cpu_asm.js — assembler for the module-CPU ISA.
 *
 * Reads assembly text. Emits a .nb module whose init function writes
 * the assembled bytecode into module memory starting at offset 0,
 * matching the layout cpu_fetch reads from via cpu_mem_load8.
 *
 * The resulting .nb is a drop-in replacement for cpu_mem.nb: same
 * exports (module_init, cpu_mem_load8) — well actually we keep the
 * module name parameterizable so multiple programs can coexist on
 * the SD if needed.
 *
 * For now this generates a module that exports its own cpu_mem_load8
 * — which means only one program-holder module can be present, since
 * cpu_fetch resolves cpu_mem_load8 via the kernel function registry
 * by name.
 *
 * Usage:
 *   node cpu_asm.js factorial.asm > factorial.nb
 *
 * Syntax supported:
 *   ; comment to end of line
 *   label:                — define a label at current offset
 *   OPNAME arg1, arg2     — instruction
 *   OPNAME arg            — instruction
 *   .byte 0xFF            — emit raw byte
 *
 * Mnemonics:
 *   HALT, LDI r,imm, MOV r,rs, ADD r,rs, SUB r,rs, PRT r, JMP label,
 *   JNZ r,label, CALL label, RET, PUSH r, POP r,
 *   MUL r,rs / DIV r,rs / MOD r,rs / AND r,rs / OR r,rs / XOR r,rs /
 *     SHL r,rs / SHR r,rs   — all ALU2 sub-ops
 *   CMP r,rs,
 *   JEQ label, JNE label, JLT label, JGT label, JLE label, JGE label,
 *   LOAD r,addr / STORE r,addr
 */
const fs = require('fs');

const ALU2_SUB = {
  MUL: 0, DIV: 1, MOD: 2, AND: 3, OR: 4, XOR: 5, SHL: 6, SHR: 7,
};
const JCC_CODE = {
  JEQ: 0, JNE: 1, JLT: 2, JGT: 3, JLE: 4, JGE: 5,
};

function parseNum(s) {
  s = s.trim();
  if (/^0x[0-9a-fA-F]+$/.test(s)) return parseInt(s, 16);
  if (/^-?\d+$/.test(s)) return parseInt(s, 10);
  return null;
}
function parseReg(s) {
  s = s.trim();
  const m = /^r([0-7])$/.exec(s);
  return m ? parseInt(m[1], 10) : null;
}

function assemble(src) {
  const bytes = [];
  const labels = {};      // name → addr
  const fixups = [];      // { name, pos, size:2 }
  const lines = src.split('\n');
  for (let ln = 0; ln < lines.length; ln++) {
    let line = lines[ln];
    /* Strip comment */
    const semi = line.indexOf(';');
    if (semi >= 0) line = line.slice(0, semi);
    line = line.trim();
    if (!line) continue;

    /* Label */
    if (line.endsWith(':')) {
      const name = line.slice(0, -1).trim();
      if (labels[name] !== undefined) {
        throw new Error(`line ${ln+1}: duplicate label '${name}'`);
      }
      labels[name] = bytes.length;
      continue;
    }

    /* Instruction. Split on whitespace + commas, keep tokens. */
    const tokens = line.split(/[\s,]+/).filter(Boolean);
    const op = tokens[0].toUpperCase();
    const args = tokens.slice(1);

    const emitU8  = b => bytes.push(b & 0xFF);
    const emitU16 = w => { bytes.push(w & 0xFF); bytes.push((w >> 8) & 0xFF); };
    const emitLabel = name => {
      fixups.push({ name, pos: bytes.length, size: 2, line: ln+1 });
      emitU16(0);
    };
    const needReg = (s, ln) => {
      const r = parseReg(s);
      if (r === null) throw new Error(`line ${ln+1}: expected register, got '${s}'`);
      return r;
    };
    const needImm = (s, ln) => {
      const n = parseNum(s);
      if (n === null) throw new Error(`line ${ln+1}: expected number, got '${s}'`);
      return n;
    };

    switch (op) {
      case 'HALT': emitU8(0x00); break;
      case 'LDI': {
        const r = needReg(args[0], ln);
        const imm = needImm(args[1], ln);
        emitU8(0x10 | r);
        emitU8(imm);
        break;
      }
      case 'MOV': case 'ADD': case 'SUB': {
        const opMap = { MOV: 0x20, ADD: 0x30, SUB: 0x40 };
        const r = needReg(args[0], ln);
        const rs = needReg(args[1], ln);
        emitU8(opMap[op] | r);
        emitU8(rs);
        break;
      }
      case 'PRT': {
        const r = needReg(args[0], ln);
        emitU8(0x50 | r);
        break;
      }
      case 'JMP': {
        emitU8(0x60);
        emitLabel(args[0]);
        break;
      }
      case 'JNZ': {
        const r = needReg(args[0], ln);
        emitU8(0x70 | r);
        emitLabel(args[1]);
        break;
      }
      case 'CALL': {
        emitU8(0x80);
        emitLabel(args[0]);
        break;
      }
      case 'RET': emitU8(0x90); break;
      case 'PUSH': {
        const r = needReg(args[0], ln);
        emitU8(0xA0 | r);
        break;
      }
      case 'POP': {
        const r = needReg(args[0], ln);
        emitU8(0xB0 | r);
        break;
      }
      case 'MUL': case 'DIV': case 'MOD':
      case 'AND': case 'OR':  case 'XOR':
      case 'SHL': case 'SHR': {
        const r = needReg(args[0], ln);
        const rs = needReg(args[1], ln);
        emitU8(0xC0 | r);
        emitU8(rs);
        emitU8(ALU2_SUB[op]);
        break;
      }
      case 'CMP': {
        const r = needReg(args[0], ln);
        const rs = needReg(args[1], ln);
        emitU8(0xD0 | r);
        emitU8(rs);
        break;
      }
      case 'JEQ': case 'JNE': case 'JLT': case 'JGT':
      case 'JLE': case 'JGE': {
        emitU8(0xE0);
        emitU8(JCC_CODE[op]);
        emitLabel(args[0]);
        break;
      }
      case 'LOAD': case 'STORE': {
        const r = needReg(args[0], ln);
        const addr = needImm(args[1], ln);
        emitU8(0xF0 | r);
        emitU8(op === 'LOAD' ? 0 : 1);
        emitU16(addr);
        break;
      }
      case '.BYTE': {
        const v = needImm(args[0], ln);
        emitU8(v);
        break;
      }
      default:
        throw new Error(`line ${ln+1}: unknown mnemonic '${op}'`);
    }
  }

  /* Resolve fixups */
  for (const fx of fixups) {
    const addr = labels[fx.name];
    if (addr === undefined) {
      throw new Error(`line ${fx.line}: undefined label '${fx.name}'`);
    }
    bytes[fx.pos]     = addr & 0xFF;
    bytes[fx.pos + 1] = (addr >> 8) & 0xFF;
  }

  return { bytes, labels };
}

/* Emit a .nb module that, at init, stores the bytes into module memory
 * and exports cpu_mem_load8. Replaces the hand-written cpu_mem.nb. */
function emitNb(bytes, moduleName) {
  const lines = [];
  lines.push(`// name: ${moduleName}`);
  lines.push(`// version: 1`);
  lines.push(`// category: cpu`);
  lines.push(`// description: assembled program — drop-in replacement for cpu_mem.nb`);
  lines.push(`// public: cpu_mem_init cpu_mem_load8`);
  lines.push(`// memory: 1`);
  lines.push(`// requires:`);
  lines.push(`// init: cpu_mem_init`);
  lines.push(`// host:`);
  lines.push(`//`);
  lines.push(`// Assembled by cpu_asm.js — ${bytes.length} bytes`);
  lines.push(``);
  lines.push(`export func cpu_mem_init`);
  for (let i = 0; i < bytes.length; i++) {
    lines.push(`  push ${i}   push 0x${bytes[i].toString(16).padStart(2,'0')}  store8`);
  }
  lines.push(`end`);
  lines.push(``);
  lines.push(`export func cpu_mem_load8 -> i32`);
  lines.push(`  param addr`);
  lines.push(`  get addr`);
  lines.push(`  load8`);
  lines.push(`end`);
  return lines.join('\n') + '\n';
}

/* CLI */
const args = process.argv.slice(2);
let inputFile = null;
let moduleName = 'cpu_mem';
for (let i = 0; i < args.length; i++) {
  const a = args[i];
  if (a.startsWith('--module=')) moduleName = a.slice('--module='.length);
  else if (!a.startsWith('-')) inputFile = a;
}
if (!inputFile) {
  console.error('usage: cpu_asm.js [--module=NAME] <input.asm>');
  process.exit(2);
}

const src = fs.readFileSync(inputFile, 'utf8');
const { bytes, labels } = assemble(src);

/* Print summary to stderr */
process.stderr.write(`cpu_asm: ${bytes.length} bytes assembled\n`);
const labelNames = Object.keys(labels).sort((a,b) => labels[a] - labels[b]);
for (const n of labelNames) {
  process.stderr.write(`  ${labels[n].toString().padStart(4)}  ${n}:\n`);
}

/* Emit .nb to stdout */
process.stdout.write(emitNb(bytes, moduleName));
