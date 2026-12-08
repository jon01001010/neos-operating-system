#!/usr/bin/env node
// nb2verilog.js — NB bytecode → synthesizable Verilog
//
// Sibling of nb2arm.js. Consumes the JSON produced by nbasm.js
// (modules keyed by function name) and emits one Verilog module
// per NB function, plus a top-level wrapper that wires them together.
//
// Conventions (match the spirit of nb2arm where reasonable):
//
//   • Each NB function becomes a Verilog `module nb_<name>`.
//   • Each NB function exposes a 4-wire handshake at its boundary:
//       input  start            pulse high to begin
//       output done             pulses high for one cycle when result valid
//       input  [31:0] arg0..N   parameters
//       output [31:0] result    return value (valid when done==1)
//   • The NB stack is materialized as registers s0, s1, ... up to the
//     compile-time-known max depth used by the function.
//   • Locals/params become named registers (and incoming param wires
//     are sampled into them on `start`).
//   • Each NB opcode that does work (arithmetic, set, call, branch
//     decision, memory) consumes one FSM state. Pure stack reshuffles
//     (push/get/dup/drop) consume zero states — they only update
//     the compile-time stack-tracking and rename which `s_k` register
//     a value lives in.
//   • Cross-function calls instantiate the callee submodule once and
//     drive its start/done handshake from a 3-state sequence in the
//     caller (LAUNCH → WAIT → COLLECT).
//   • `if`/`else`/`block`/`loop`/`branch`/`jump` map to FSM state
//     labels using the same ctrlStack discipline nb2arm uses for
//     ARM labels — replacing assembler labels with state numbers.
//
// Coverage (v1):
//   • Full integer NB op set: arithmetic, comparisons, bitwise, shifts,
//     control flow, calls, push/get/set/tee/drop/dup, eqz, return.
//   • Float ops (fadd/fmul/etc.) are emitted as TODO stubs that throw
//     at synthesis time — same as how the early nb2arm float work
//     would have started. Float synthesis needs an FPU IP block; not
//     the right thing to inline into a first cut.
//   • load/store/load8/store8 are emitted as TODO stubs. A real pass
//     wires these to a block-RAM port; we don't have memory layout
//     metadata yet, so the v1 output documents what's needed and bails.
//
// Synthesizability target: Yosys (open) and Vivado/Quartus (vendor).
// The output uses no SystemVerilog features — just plain Verilog-2001.

const fs = require('fs');

// ─── Opcode names by number, mirroring nbasm/nb2arm ───
const OPCODES_BY_NUM = {
  0: 'nop', 1: 'push', 2: 'pushf', 3: 'get', 4: 'set', 5: 'tee', 6: 'drop', 7: 'dup',
  10: 'add', 11: 'sub', 12: 'mul', 13: 'div', 14: 'mod',
  20: 'eq', 21: 'ne', 22: 'lt', 23: 'gt', 24: 'le', 25: 'ge', 26: 'eqz',
  30: 'and', 31: 'or', 32: 'xor', 33: 'shl', 34: 'shr',
  40: 'load', 41: 'store', 42: 'load8', 43: 'store8',
  50: 'if', 51: 'else', 52: 'end', 53: 'block', 54: 'loop',
  55: 'branch', 56: 'jump', 57: 'call', 58: 'return',
  60: 'fadd', 61: 'fsub', 62: 'fmul', 63: 'fdiv', 64: 'fneg',
  65: 'i2f', 66: 'f2i', 67: 'fload', 68: 'fstore',
  70: 'feq', 71: 'fne', 72: 'flt', 73: 'fgt', 74: 'fle', 75: 'fge',
};

const modules = JSON.parse(fs.readFileSync(process.argv[2], 'utf8'));

// ─── Disassemble (same shape as nb2arm) ───
function disasm(hex, callSites) {
  const b = Buffer.from(hex, 'hex');
  const callMap = {};
  for (const cs of (callSites || [])) callMap[cs.byteOffset] = cs.targetName;
  const out = [];
  let i = 0;
  while (i < b.length) {
    const opNum = b[i++];
    const op = OPCODES_BY_NUM[opNum];
    if (!op) throw new Error(`unknown opcode ${opNum} at ${i - 1}`);
    let arg = null;
    if (['push', 'pushf', 'get', 'set', 'tee', 'branch', 'jump'].includes(op)) {
      arg = b[i] | (b[i+1] << 8) | (b[i+2] << 16) | (b[i+3] << 24);
      i += 4;
    } else if (op === 'call') {
      arg = callMap[i];
      i += 4;
    }
    out.push([op, arg]);
  }
  return out;
}

const isFloat = (ty) => ty === 'f32' || ty === 'f64';

// ─── Compile one NB function to a Verilog module ───
function compileFunc(fn, allModules) {
  const instrs = disasm(fn.bytecode, fn.callSites);
  const paramCount = fn.paramCount;
  const localCount = fn.localCount;
  const totalVars = paramCount + localCount;

  // Per-slot type metadata (default i32)
  const slotTypes = [];
  for (let i = 0; i < totalVars; i++) {
    const t = (i < paramCount)
      ? (fn.paramTypes ? fn.paramTypes[i] : 'i32')
      : (fn.localTypes ? fn.localTypes[i - paramCount] : 'i32');
    slotTypes.push(t || 'i32');
  }

  // Names for params and locals — keep them stable for readability.
  // Format: arg0, arg1, ... for params; loc0, loc1, ... for locals.
  const slotName = (idx) => idx < paramCount ? `arg${idx}` : `loc${idx - paramCount}`;

  // ─── Pass 1: pre-walk to determine max stack depth and pre-assign
  //              FSM state numbers to each instruction that needs one.
  //
  // We model the NB stack at compile time: each `push`/`get`/`dup` adds
  // a slot, each `set`/`drop`/binop/etc. consumes slots. We don't emit
  // any Verilog yet — we just figure out two things:
  //   (a) maximum simultaneous stack depth (sizes the s0..sN registers)
  //   (b) which instruction indices need their own FSM state, so that
  //       `if`/`branch`/`jump`/`else`/`end` can resolve their targets.
  //
  // The rule: an instruction needs a state iff it actually does work
  // on a clock edge. Pure stack-reshape ops (push, get, dup, drop) are
  // free — they're just renames. Binops, set, call, comparisons,
  // memory ops, branches, returns all need states.

  let maxDepth = 0;
  let depth = 0;
  const stateOfInstr = new Array(instrs.length).fill(-1);
  let nextState = 1; // state 0 is the prologue / "idle waiting for start"
  const STATE_DONE = 0xFFFF; // sentinel; resolved at emit time

  for (let i = 0; i < instrs.length; i++) {
    const [op, arg] = instrs[i];
    // Work-doing ops get a state
    const isWork = (
      ['set', 'tee', 'add', 'sub', 'mul', 'div', 'mod',
       'and', 'or', 'xor', 'shl', 'shr',
       'eq', 'ne', 'lt', 'gt', 'le', 'ge', 'eqz',
       'load', 'store', 'load8', 'store8',
       'if', 'else', 'block', 'loop', 'end',
       'branch', 'jump', 'call', 'return',
       'fadd', 'fsub', 'fmul', 'fdiv', 'fneg', 'i2f', 'f2i',
       'fload', 'fstore', 'feq', 'fne', 'flt', 'fgt', 'fle', 'fge',
       'pushf'].includes(op)
    );
    if (isWork) {
      // Multi-cycle ops claim multiple states. div/mod is multi-cycle
      // logically (we use Verilog's `/` and `%`, which synthesize as
      // multi-cycle iterative dividers; we represent that as one state
      // here and let the synthesizer handle it. If you want explicit
      // pipelining, replace with a divider IP and split into states.)
      // call: 3 states (LAUNCH, WAIT, COLLECT)
      // return: 1 state
      // most others: 1 state
      stateOfInstr[i] = nextState;
      if (op === 'call') nextState += 3;
      else nextState += 1;
    }
    // Update compile-time stack depth tracking
    switch (op) {
      case 'nop': break;
      case 'push': case 'pushf': case 'get': case 'dup': depth++; break;
      case 'set': case 'drop': depth--; break;
      case 'tee': break; // peek, no change
      case 'add': case 'sub': case 'mul': case 'div': case 'mod':
      case 'and': case 'or': case 'xor': case 'shl': case 'shr':
      case 'eq': case 'ne': case 'lt': case 'gt': case 'le': case 'ge':
      case 'fadd': case 'fsub': case 'fmul': case 'fdiv':
      case 'feq': case 'fne': case 'flt': case 'fgt': case 'fle': case 'fge':
        depth--; break;
      case 'eqz': case 'fneg': case 'i2f': case 'f2i': break; // unary
      case 'load': case 'load8': case 'fload': break; // 1 in, 1 out
      case 'store': case 'store8': case 'fstore': depth -= 2; break;
      case 'if': depth--; break; // pops condition
      case 'branch': depth--; break; // br_if pops condition
      case 'jump': break;
      case 'else': case 'block': case 'loop': case 'end': break;
      case 'return': if (fn.returns) depth--; break;
      case 'call': {
        const target = allModules[arg];
        if (!target) throw new Error(`unknown call target: ${arg}`);
        depth -= target.paramCount;
        if (target.returns) depth++;
        break;
      }
      default: throw new Error(`stack model missing for op: ${op}`);
    }
    if (depth > maxDepth) maxDepth = depth;
  }
  const stackSize = Math.max(1, maxDepth);
  const totalStates = nextState;

  // ─── Pass 2: emit the Verilog module ───
  const out = [];
  const w = (s) => out.push(s);

  // Module header
  const argPorts = [];
  for (let i = 0; i < paramCount; i++) {
    argPorts.push(`  input  wire [31:0] ${slotName(i)}_in`);
  }
  w(`// ─── nb_${fn.name} ─────────────────────────────────────`);
  w(`module nb_${fn.name} (`);
  w(`  input  wire        clk,`);
  w(`  input  wire        rst,`);
  w(`  input  wire        start,`);
  w(`  output reg         done,`);
  w(`  output reg  [31:0] result`);
  if (argPorts.length > 0) {
    w(`  ,`);
    w(argPorts.join(',\n'));
  }
  w(`);`);
  w('');

  // Locals + params (registered)
  for (let i = 0; i < totalVars; i++) {
    const ty = slotTypes[i];
    if (isFloat(ty)) {
      w(`  reg [31:0] ${slotName(i)};  // f32 (raw bit pattern)`);
    } else {
      w(`  reg [31:0] ${slotName(i)};  // ${ty}`);
    }
  }
  // Stack registers
  for (let i = 0; i < stackSize; i++) {
    w(`  reg [31:0] s${i};`);
  }
  // FSM state register — width sized to fit
  const stateBits = Math.max(1, Math.ceil(Math.log2(Math.max(2, totalStates + 2))));
  w(`  reg [${stateBits-1}:0] state;`);

  // Per-function memory page (4KB = 4096 bytes).
  // Each NB function gets its own private memory if it uses load/store.
  // This implements local-memory semantics; cross-function sharing within
  // a .nb module is a future structural change (the wrapper-with-memory
  // pattern). For now: a function that load8/store8s its OWN page works.
  const usesMem = instrs.some(([op]) =>
    op === 'load' || op === 'store' || op === 'load8' || op === 'store8');
  if (usesMem) {
    w(`  reg [7:0]  mem [0:4095];  // 4KB byte-addressed local memory`);
    // Synthesizer-friendly init in reset
  }
  w('');

  // ─── Sub-module instances for calls ───
  // Find every distinct callee name, instantiate one of each.
  const callees = new Set();
  for (const [op, arg] of instrs) if (op === 'call') callees.add(arg);
  const calleeInfo = {}; // name -> { instName, startSig, doneSig, resultSig, argSigs[] }
  let callIdx = 0;
  for (const cn of callees) {
    const tgt = allModules[cn];
    const inst = `u_${cn}_${callIdx++}`;
    const startSig = `${inst}_start`;
    const doneSig  = `${inst}_done`;
    const resSig   = `${inst}_result`;
    const argSigs  = [];
    for (let k = 0; k < tgt.paramCount; k++) argSigs.push(`${inst}_arg${k}`);
    calleeInfo[cn] = { inst, startSig, doneSig, resSig, argSigs };

    w(`  reg         ${startSig};`);
    w(`  wire        ${doneSig};`);
    w(`  wire [31:0] ${resSig};`);
    for (const a of argSigs) w(`  reg  [31:0] ${a};`);
    let portList = `.clk(clk), .rst(rst), .start(${startSig}), .done(${doneSig}), .result(${resSig})`;
    for (let k = 0; k < tgt.paramCount; k++) {
      portList += `, .arg${k}_in(${argSigs[k]})`;
    }
    w(`  nb_${cn} ${inst} (${portList});`);
    w('');
  }

  // ─── Pass 3: walk instructions, emit state arms ───
  // We track which `s_k` register holds the top of the NB stack at
  // each point. Pure stack-reshape ops (push/get/dup) don't get their
  // own FSM state — instead, they accumulate as PENDING WRITES that
  // get flushed at the start of the next work-state.
  //
  // Example: `get a; get b; gt` becomes:
  //    state for `gt` first writes s0 <= arg0, s1 <= arg1, then on
  //    the SAME clock edge computes s0 <= $signed(s0) > $signed(s1).
  //    This works in Verilog non-blocking assignment semantics: all
  //    RHSes are sampled before any LHS is updated, so the comparison
  //    sees the OLD values of s0/s1 — but we want it to see the NEW
  //    values (arg0/arg1).
  //
  // To handle that correctly, the pending writes inline their RHS
  // expression directly into the work-op, rather than going through
  // the s_k register. We track, for each compile-time stack position,
  // what expression currently lives there, and substitute that
  // expression when a work-op consumes it. The s_k registers only
  // need to be physically written when:
  //   (a) a value crosses a state boundary (work-op produces it,
  //       a later work-op consumes it), OR
  //   (b) a value is needed across a control-flow merge point.
  //
  // For v1 simplicity: at the start of each work-state, we flush
  // pending writes for any value that wasn't produced earlier in
  // the same state. We use a symbolic stack tracker that maps each
  // depth slot to either "live in s_k" or "expression E".

  // Pending stack symbolic state, threaded through the walk.
  // Each entry: { kind: 'reg', regIdx } | { kind: 'expr', expr }
  // 'reg' means the value is already in s<regIdx> from a prior state.
  // 'expr' means the value is a pure expression we can inline.

  // Stack state at the start of each instruction (compile-time depth).
  //
  // This walk must be CONTROL-FLOW-AWARE, not linear. A linear walk
  // double-counts across an if/else: the then-branch's net stack growth
  // leaks into the else-branch, so the two arms compute their result
  // slots (dst = depth - N) at DIFFERENT indices. The merge after `end`
  // then reads one fixed s_k while the other arm wrote a different one —
  // producing an undefined/garbage result on whichever path didn't match.
  //
  // The structured fix: when we enter an `if`, remember the depth at the
  // start of its then-branch. At the matching `else`, RESET depth to that
  // remembered value (both arms start from the same height). At the
  // matching `end`, both arms have produced the same number of results,
  // so the join depth is well-defined and identical on both paths.
  // We also reset depth at `else`/`end` rather than trusting the linear
  // carry. `block`/`loop` don't reshape the stack at entry, so their
  // depth simply flows through, but we record their entry depth too so a
  // forward `branch`/`jump` target lands at a consistent height.
  const depthAtInstr = new Array(instrs.length + 1);
  depthAtInstr[0] = 0;
  {
    let d = 0;
    // ctrl stack entries: { kind, entryDepth, thenStartDepth }
    const ctrl = [];
    for (let i = 0; i < instrs.length; i++) {
      const [op, arg] = instrs[i];
      depthAtInstr[i] = d;
      switch (op) {
        case 'push': case 'pushf': case 'get': case 'dup': d++; break;
        case 'set': case 'drop': d--; break;
        case 'add': case 'sub': case 'mul': case 'div': case 'mod':
        case 'and': case 'or': case 'xor': case 'shl': case 'shr':
        case 'eq': case 'ne': case 'lt': case 'gt': case 'le': case 'ge':
        case 'fadd': case 'fsub': case 'fmul': case 'fdiv':
        case 'feq': case 'fne': case 'flt': case 'fgt': case 'fle': case 'fge':
          d--; break;
        case 'store': case 'store8': case 'fstore': d -= 2; break;
        case 'if':
          d--; // pop condition
          // then-branch starts at the post-pop depth; remember it so the
          // else-arm can restart from exactly the same height.
          ctrl.push({ kind: 'if', thenStartDepth: d });
          break;
        case 'else': {
          const c = ctrl[ctrl.length - 1];
          if (!c || c.kind !== 'if') throw new Error('else without if (depth walk)');
          // Both arms must start from the same stack height. Reset.
          d = c.thenStartDepth;
          break;
        }
        case 'block': case 'loop':
          ctrl.push({ kind: op, entryDepth: d });
          break;
        case 'end': {
          const c = ctrl.pop();
          // For an if/else, both arms converged to the same depth by
          // construction (the `else` reset guarantees it), so `d` already
          // holds the join depth — leave it. For block/loop the body is
          // stack-neutral at the boundary in well-formed NB; leave `d`.
          // (function-scope `end` closes nothing on ctrl — c===undefined.)
          void c;
          break;
        }
        case 'branch': d--; break;
        case 'return': if (fn.returns) d--; break;
        case 'call': {
          const t = allModules[arg];
          d -= t.paramCount;
          if (t.returns) d++;
          break;
        }
      }
    }
    depthAtInstr[instrs.length] = d;
  }

  // Resolve branch/jump/if-else/end targets to state numbers using a
  // ctrlStack mirroring nb2arm's approach. Each control construct
  // remembers the state it should resolve to on its closing `end`.
  //
  // We do a separate forward walk over instrs, identifying for each
  // if/else/block/loop/end/branch/jump where it goes.

  // For each instr index, the next-state to transition to after it
  // completes its work in the FSM. For branch targets, also a "taken"
  // next-state.
  const nextStateAfter = new Array(instrs.length).fill(null);
  const takenStateOf  = new Array(instrs.length).fill(null);
  const elseStateOf   = new Array(instrs.length).fill(null);

  // First, find the "next work state" reachable from each instr by
  // walking forward and skipping no-op (non-state) instrs.
  function nextWorkStateFrom(startIdx) {
    for (let j = startIdx; j < instrs.length; j++) {
      if (stateOfInstr[j] !== -1) return stateOfInstr[j];
    }
    return STATE_DONE; // fall off end → finish
  }

  // Resolve control flow
  {
    const cstack = [];
    // We'll walk and, for each work instr, set nextStateAfter[i] = next_work_state(i+1).
    // For if: also remember to set elseStateOf to point at where the else clause starts.
    // For branch/jump: takenStateOf[i] points at the surrounding ctx's target.
    // For end: closes the current ctx, possibly resolving labels on the
    // "join" location.
    //
    // To make `if` chase its else label correctly, we need a second pass:
    // first identify each if/else/end pairing and the index of the else
    // (if any) and end. Build pairing first.
    const pairing = new Array(instrs.length).fill(null);
    {
      const stk = [];
      for (let i = 0; i < instrs.length; i++) {
        const [op] = instrs[i];
        if (op === 'if' || op === 'block' || op === 'loop') {
          stk.push({ kind: op, ifIdx: i, elseIdx: -1 });
        } else if (op === 'else') {
          const t = stk[stk.length - 1];
          if (!t || t.kind !== 'if') throw new Error('else without if');
          t.elseIdx = i;
        } else if (op === 'end') {
          const t = stk.pop();
          if (!t) {
            // Unmatched `end` at function scope (nbasm emits one to close
            // `func ... end`). Treat as no-op — same approach as nb2arm.js.
            pairing[i] = { closes: 'func' };
            continue;
          }
          pairing[t.ifIdx] = { kind: t.kind, elseIdx: t.elseIdx, endIdx: i };
          if (t.elseIdx >= 0) pairing[t.elseIdx] = { matchingEndIdx: i };
          pairing[i] = { closes: t.kind, openerIdx: t.ifIdx };
        }
      }
    }

    // Now resolve transitions
    for (let i = 0; i < instrs.length; i++) {
      const [op, arg] = instrs[i];
      if (stateOfInstr[i] === -1) continue;
      const myState = stateOfInstr[i];
      // Default next-state: the next work state
      const dflt = nextWorkStateFrom(i + 1);

      switch (op) {
        case 'if': {
          // pop cond; if zero, jump to else (or end if no else); else fall through
          const pp = pairing[i];
          const taken = (pp.elseIdx >= 0)
            ? nextWorkStateFrom(pp.elseIdx + 1)  // skip the `else` op itself
            : nextWorkStateFrom(pp.endIdx + 1);  // skip the `end` op itself
          nextStateAfter[i] = dflt; // taken-true (cond != 0): fall into then-branch
          elseStateOf[i] = taken;
          // For if specifically, dflt is the very next work state after `if`,
          // which is the first instr inside the then-branch. Correct.
          break;
        }
        case 'else': {
          // Unconditional jump to end
          const pp = pairing[i];
          nextStateAfter[i] = nextWorkStateFrom(pp.matchingEndIdx + 1);
          break;
        }
        case 'block': {
          cstack.push({ kind: 'block', endIdx: pairing[i].endIdx, targetIdx: pairing[i].endIdx });
          nextStateAfter[i] = dflt;
          break;
        }
        case 'loop': {
          cstack.push({ kind: 'loop', endIdx: pairing[i].endIdx, targetIdx: i });
          nextStateAfter[i] = dflt;
          break;
        }
        case 'end': {
          // Pop matching ctx if it was a block/loop; nothing to do for if.
          const pp = pairing[i];
          if (pp.closes === 'block' || pp.closes === 'loop') cstack.pop();
          nextStateAfter[i] = dflt;
          break;
        }
        case 'branch': {
          // br_if depth — pop cond, if nonzero go to ctx.targetIdx
          const ctx = cstack[cstack.length - 1 - (arg | 0)];
          if (!ctx) throw new Error(`branch ${arg}: no enclosing block`);
          const tgt = (ctx.kind === 'loop')
            ? nextWorkStateFrom(ctx.targetIdx)        // loop: jump to top
            : nextWorkStateFrom(ctx.endIdx + 1);      // block: jump past end
          takenStateOf[i] = tgt;
          nextStateAfter[i] = dflt;
          break;
        }
        case 'jump': {
          const ctx = cstack[cstack.length - 1 - (arg | 0)];
          if (!ctx) throw new Error(`jump ${arg}: no enclosing block`);
          const tgt = (ctx.kind === 'loop')
            ? nextWorkStateFrom(ctx.targetIdx)
            : nextWorkStateFrom(ctx.endIdx + 1);
          nextStateAfter[i] = tgt;
          break;
        }
        case 'return': {
          nextStateAfter[i] = STATE_DONE;
          break;
        }
        default: {
          nextStateAfter[i] = dflt;
        }
      }
    }
  }

  // ─── FSM body ───
  w(`  always @(posedge clk) begin`);
  w(`    if (rst) begin`);
  w(`      state <= 0;`);
  w(`      done  <= 1'b0;`);
  for (const cn of callees) w(`      ${calleeInfo[cn].startSig} <= 1'b0;`);
  w(`    end else begin`);
  w(`      done <= 1'b0;`);
  for (const cn of callees) w(`      ${calleeInfo[cn].startSig} <= 1'b0;`);
  w(`      case (state)`);
  w(`        // STATE 0: idle / handshake intake`);
  w(`        ${stateBits}'d0: begin`);
  w(`          if (start) begin`);
  for (let i = 0; i < paramCount; i++) {
    w(`            ${slotName(i)} <= ${slotName(i)}_in;`);
  }
  for (let i = paramCount; i < totalVars; i++) {
    w(`            ${slotName(i)} <= 32'd0;`);
  }
  w(`            state <= ${stateBits}'d${nextWorkStateFrom(0)};`);
  w(`          end`);
  w(`        end`);

  // Symbolic stack: each entry describes how to compute the value at
  // that depth right now. Entries are either:
  //   { kind: 'imm',  expr: "32'd42" }           // constant
  //   { kind: 'var',  expr: "arg0" }             // a local/param register
  //   { kind: 'sreg', idx: 3 }                   // a value parked in s3
  //                                              // (written by an earlier state)
  //   { kind: 'expr', expr: "..." }              // arbitrary expression
  //
  // When we encounter a work-op, we pop the symbolic operands it needs,
  // turn them into Verilog expressions, and emit one `s_k <= ...`
  // assignment that writes the result into a real register at depth-1.
  // We then push { kind: 'sreg', idx: depth-1 } so subsequent ops know
  // where to find it.
  //
  // When we cross a state boundary, the values must already be in s_k
  // regs (the next state can't see expressions from this state). So at
  // every work-op we always materialize the produced value into an
  // s_k. For pure stack ops we don't emit anything; the next work-op
  // will inline the expressions.
  //
  // Special case: when control flow MERGES (an `end` after `if/else`,
  // a loop top, etc.), the stack content from one path must equal the
  // stack content on the other paths. The compile-time depth tracking
  // ensures depths match; for value reachability, the convention we use
  // is: at every state boundary, all stack values live in their canonical
  // s_k registers (sreg with idx==depth-1, idx==depth-2, ...). Work-op
  // emission already enforces this.

  let sym = []; // symbolic stack
  const exprOf = (e) => {
    switch (e.kind) {
      case 'imm':  return e.expr;
      case 'var':  return e.expr;
      case 'sreg': return `s${e.idx}`;
      case 'expr': return e.expr;
    }
  };

  // Control-flow snapshot stack for branch-join reconciliation.
  // When we enter an `if`, we snapshot the symbolic stack (after the
  // condition is popped). At the matching `else`, we discard the
  // then-arm's symbolic mutations and RESTORE that snapshot, so the
  // else-arm starts from the identical stack the then-arm did. Both
  // arms canonically spill their live values into s_0..s_{n-1} at their
  // exit (the existing spill loop in the else/end handler), so after the
  // join every stack slot k is guaranteed to live in s_k regardless of
  // which path executed. That is the phi resolution the v1 walk lacked.
  const emitCtrl = []; // { kind, symSnapshot }
  const snapshotSym = () => sym.map(e => ({ ...e }));

  // Walk instructions
  for (let i = 0; i < instrs.length; i++) {
    const [op, arg] = instrs[i];

    // Pure stack-reshape: just update sym
    if (op === 'push') {
      // 32-bit signed immediate. Use a wide constant form.
      const v = (arg | 0) >>> 0;
      sym.push({ kind: 'imm', expr: `32'h${v.toString(16).padStart(8, '0')}` });
      continue;
    }
    if (op === 'pushf') {
      // For now we treat float bits like an int constant. A real float
      // pipeline would carry an f32-typed entry; v1 just keeps the bits.
      const v = (arg | 0) >>> 0;
      sym.push({ kind: 'imm', expr: `32'h${v.toString(16).padStart(8, '0')}` });
      continue;
    }
    if (op === 'get') {
      sym.push({ kind: 'var', expr: slotName(arg) });
      continue;
    }
    if (op === 'dup') {
      const t = sym[sym.length - 1];
      sym.push(t);
      continue;
    }
    if (op === 'drop') {
      sym.pop();
      continue;
    }
    if (op === 'nop') continue;

    // Work-op: it has its own state. Emit assignments.
    const myState = stateOfInstr[i];
    const dIn = depthAtInstr[i];

    const goto = (st) => {
      if (st === STATE_DONE) {
        return `done <= 1'b1; state <= ${stateBits}'d0;`;
      }
      return `state <= ${stateBits}'d${st};`;
    };

    w(`        // ─── instr ${i}: ${op}${arg !== null ? ' ' + arg : ''}  (depth in=${dIn}) ───`);
    w(`        ${stateBits}'d${myState}: begin`);

    // Helper: pop one symbolic operand
    const pop1 = () => sym.pop();
    // Helper: write a value into s_<idx> (the register slot at compile depth idx)
    const writeS = (idx, expr) => {
      w(`          s${idx} <= ${expr};`);
      // Update sym so future ops know s_idx holds this value
      // (Actually we're at end-of-state; sym update happens after emission.)
    };

    switch (op) {
      case 'set': {
        const v = pop1();
        w(`          ${slotName(arg)} <= ${exprOf(v)};`);
        w(`          ${goto(nextStateAfter[i])}`);
        break;
      }
      case 'tee': {
        // peek (don't pop) and write to local
        const v = sym[sym.length - 1];
        w(`          ${slotName(arg)} <= ${exprOf(v)};`);
        // If the tee'd value isn't already in its canonical s_k slot,
        // park it there so the next state can find it.
        const slotIdx = dIn - 1;
        if (v.kind !== 'sreg' || v.idx !== slotIdx) {
          writeS(slotIdx, exprOf(v));
          sym[sym.length - 1] = { kind: 'sreg', idx: slotIdx };
        }
        w(`          ${goto(nextStateAfter[i])}`);
        break;
      }

      // Binary integer ops
      case 'add': case 'sub': case 'mul': case 'div': case 'mod':
      case 'and': case 'or':  case 'xor':
      case 'shl': case 'shr': {
        const opMap = { add:'+', sub:'-', mul:'*', div:'/', mod:'%',
                        and:'&', or:'|', xor:'^', shl:'<<', shr:'>>>' };
        const b = pop1(); // top
        const a = pop1(); // second-from-top
        const dst = dIn - 2; // result slot index
        writeS(dst, `${exprOf(a)} ${opMap[op]} ${exprOf(b)}`);
        sym.push({ kind: 'sreg', idx: dst });
        w(`          ${goto(nextStateAfter[i])}`);
        break;
      }

      // Comparisons
      case 'eq': case 'ne': case 'lt': case 'gt': case 'le': case 'ge': {
        const opMap = { eq:'==', ne:'!=', lt:'<', gt:'>', le:'<=', ge:'>=' };
        const b = pop1();
        const a = pop1();
        const dst = dIn - 2;
        const expr = (op === 'eq' || op === 'ne')
          ? `${exprOf(a)} ${opMap[op]} ${exprOf(b)}`
          : `$signed(${exprOf(a)}) ${opMap[op]} $signed(${exprOf(b)})`;
        writeS(dst, `(${expr}) ? 32'd1 : 32'd0`);
        sym.push({ kind: 'sreg', idx: dst });
        w(`          ${goto(nextStateAfter[i])}`);
        break;
      }
      case 'eqz': {
        const a = pop1();
        const dst = dIn - 1;
        writeS(dst, `(${exprOf(a)} == 32'd0) ? 32'd1 : 32'd0`);
        sym.push({ kind: 'sreg', idx: dst });
        w(`          ${goto(nextStateAfter[i])}`);
        break;
      }

      // Control flow
      case 'if': {
        // Pop cond. If nonzero → fall through; else → elseStateOf.
        const c = pop1();
        // Before the then-arm mutates `sym`, spill every live stack value
        // into its canonical s_k slot and snapshot that canonical view.
        // Spilling here (not just at the arm exits) guarantees both arms
        // observe identical incoming values in identical registers — the
        // then-arm can't leave a fresh expression that the else-arm would
        // mis-evaluate. After this, sym is all {sreg, idx==k}.
        for (let k = 0; k < sym.length; k++) {
          if (sym[k].kind !== 'sreg' || sym[k].idx !== k) {
            writeS(k, exprOf(sym[k]));
            sym[k] = { kind: 'sreg', idx: k };
          }
        }
        emitCtrl.push({ kind: 'if', symSnapshot: snapshotSym() });
        w(`          if (${exprOf(c)} != 32'd0) begin`);
        w(`            ${goto(nextStateAfter[i])}`);
        w(`          end else begin`);
        w(`            ${goto(elseStateOf[i])}`);
        w(`          end`);
        break;
      }
      case 'else': {
        // The then-arm just finished. Spill its live values to canonical
        // slots so they merge with the else-arm's values in the SAME regs.
        for (let k = 0; k < sym.length; k++) {
          if (sym[k].kind !== 'sreg' || sym[k].idx !== k) {
            writeS(k, exprOf(sym[k]));
            sym[k] = { kind: 'sreg', idx: k };
          }
        }
        // Restore the symbolic stack to what it was at `if`, so the
        // else-arm begins from the identical height/contents.
        const c = emitCtrl[emitCtrl.length - 1];
        if (!c || c.kind !== 'if') throw new Error('else without if (emit)');
        sym = c.symSnapshot.map(e => ({ ...e }));
        w(`          ${goto(nextStateAfter[i])}`);
        break;
      }
      case 'block':
      case 'loop':
      case 'end': {
        if (op === 'block' || op === 'loop') {
          emitCtrl.push({ kind: op });
        }
        // If this is the function-level final `end` (returning value left
        // on the symbolic stack), write it to `result` before transitioning
        // to done. NB allows implicit return-by-fall-off-end.
        if (op === 'end' && nextStateAfter[i] === STATE_DONE && fn.returns && sym.length > 0) {
          const v = sym[sym.length - 1];
          w(`          result <= ${exprOf(v)};`);
        }
        // Marker / unconditional transition.
        w(`          ${goto(nextStateAfter[i])}`);
        // The arm reaching this join must deposit its live stack values in
        // canonical s_k regs so the post-join code reads consistent
        // registers no matter which path ran. (For an if-join this fires
        // on the else-arm exit; the then-arm already spilled at `else`,
        // or here if the `if` had no `else`.)
        for (let k = 0; k < sym.length; k++) {
          if (sym[k].kind !== 'sreg' || sym[k].idx !== k) {
            writeS(k, exprOf(sym[k]));
            sym[k] = { kind: 'sreg', idx: k };
          }
        }
        if (op === 'end') emitCtrl.pop();
        break;
      }
      case 'branch': {
        const c = pop1();
        w(`          if (${exprOf(c)} != 32'd0) begin`);
        w(`            ${goto(takenStateOf[i])}`);
        w(`          end else begin`);
        w(`            ${goto(nextStateAfter[i])}`);
        w(`          end`);
        // Same merge concern as `end`: spill remaining sym to canonical slots
        for (let k = 0; k < sym.length; k++) {
          if (sym[k].kind !== 'sreg' || sym[k].idx !== k) {
            writeS(k, exprOf(sym[k]));
            sym[k] = { kind: 'sreg', idx: k };
          }
        }
        break;
      }
      case 'jump': {
        w(`          ${goto(nextStateAfter[i])}`);
        for (let k = 0; k < sym.length; k++) {
          if (sym[k].kind !== 'sreg' || sym[k].idx !== k) {
            writeS(k, exprOf(sym[k]));
            sym[k] = { kind: 'sreg', idx: k };
          }
        }
        break;
      }
      case 'return': {
        if (fn.returns) {
          const v = pop1();
          w(`          result <= ${exprOf(v)};`);
        } else {
          w(`          result <= 32'd0;`);
        }
        w(`          ${goto(STATE_DONE)}`);
        break;
      }

      case 'call': {
        const tgt = allModules[arg];
        const ci = calleeInfo[arg];
        const pc = tgt.paramCount;
        // Pop pc args off the symbolic stack (in reverse)
        const argExprs = [];
        for (let k = 0; k < pc; k++) argExprs.unshift(exprOf(pop1()));
        // STATE A: drive args + start
        for (let k = 0; k < pc; k++) {
          w(`          ${ci.argSigs[k]} <= ${argExprs[k]};`);
        }
        w(`          ${ci.startSig} <= 1'b1;`);
        w(`          state <= ${stateBits}'d${myState + 1};`);
        w(`        end`);
        // STATE B: wait for done; latch result
        w(`        ${stateBits}'d${myState + 1}: begin`);
        w(`          if (${ci.doneSig}) begin`);
        if (tgt.returns) {
          // Park into the slot at the new top-of-stack (depth grows by 1)
          const dst = dIn - pc;  // 0-based index of new top after consuming pc args + pushing 1
          w(`            s${dst} <= ${ci.resSig};`);
        }
        w(`            state <= ${stateBits}'d${myState + 2};`);
        w(`          end`);
        w(`        end`);
        // STATE C: continue
        w(`        ${stateBits}'d${myState + 2}: begin`);
        w(`          ${goto(nextStateAfter[i])}`);
        if (tgt.returns) {
          sym.push({ kind: 'sreg', idx: dIn - pc });
        }
        // (closer below adds the final 'end')
        break;
      }

      // Memory ops — load8/store8 use a per-function 4KB byte-addressed page.
      // load (32-bit) reads 4 bytes little-endian; store writes 4 bytes.
      case 'load8': {
        const a = sym.pop();
        const dst = dIn - 1;
        // Zero-extend the byte read into the 32-bit slot
        writeS(dst, `{24'd0, mem[${exprOf(a)}[11:0]]}`);
        sym.push({ kind: 'sreg', idx: dst });
        w(`          ${goto(nextStateAfter[i])}`);
        break;
      }
      case 'store8': {
        // Top of stack is value; below is address.
        // NB convention: push addr, push value, store8 → mem[addr] = value.
        const v = sym.pop();
        const a = sym.pop();
        w(`          mem[${exprOf(a)}[11:0]] <= ${exprOf(v)}[7:0];`);
        w(`          ${goto(nextStateAfter[i])}`);
        break;
      }
      case 'load': {
        // 32-bit load: 4 bytes little-endian. addr → read mem[a..a+3]
        const a = sym.pop();
        const dst = dIn - 1;
        const ax = exprOf(a);
        writeS(dst, `{mem[(${ax}+3)[11:0]], mem[(${ax}+2)[11:0]], mem[(${ax}+1)[11:0]], mem[${ax}[11:0]]}`);
        sym.push({ kind: 'sreg', idx: dst });
        w(`          ${goto(nextStateAfter[i])}`);
        break;
      }
      case 'store': {
        // 32-bit store: 4 bytes little-endian.
        const v = sym.pop();
        const a = sym.pop();
        const ax = exprOf(a);
        const vx = exprOf(v);
        w(`          mem[${ax}[11:0]]       <= ${vx}[7:0];`);
        w(`          mem[(${ax}+1)[11:0]]   <= ${vx}[15:8];`);
        w(`          mem[(${ax}+2)[11:0]]   <= ${vx}[23:16];`);
        w(`          mem[(${ax}+3)[11:0]]   <= ${vx}[31:24];`);
        w(`          ${goto(nextStateAfter[i])}`);
        break;
      }

      // Stubs (float and float-mem only — int load/store are real above)
      case 'fload': case 'fstore':
      case 'fadd': case 'fsub': case 'fmul': case 'fdiv': case 'fneg':
      case 'i2f': case 'f2i':
      case 'feq': case 'fne': case 'flt': case 'fgt': case 'fle': case 'fge': {
        // Conservatively pop the right number of operands and push placeholder
        // result so the symbolic stack stays consistent. Emit a TODO comment.
        const arities = {
          fload: [1,1], fstore: [2,0],
          fadd: [2,1], fsub: [2,1], fmul: [2,1], fdiv: [2,1],
          fneg: [1,1], i2f: [1,1], f2i: [1,1],
          feq: [2,1], fne: [2,1], flt: [2,1], fgt: [2,1], fle: [2,1], fge: [2,1],
        };
        const [popN, pushN] = arities[op];
        for (let k = 0; k < popN; k++) sym.pop();
        w(`          // TODO: ${op} unsupported in nb2verilog v1`);
        if (pushN > 0) {
          const dst = dIn - popN;
          writeS(dst, `32'd0`);
          sym.push({ kind: 'sreg', idx: dst });
        }
        w(`          ${goto(nextStateAfter[i])}`);
        break;
      }

      default:
        throw new Error(`unhandled op in emit: ${op}`);
    }

    w(`        end`);
  }

  w(`        default: begin`);
  w(`          // Fallthrough — synthesizer will optimize away unused states`);
  w(`          state <= ${stateBits}'d0;`);
  w(`        end`);
  w(`      endcase`);
  w(`    end`);
  w(`  end`);
  w(`endmodule`);
  w('');

  return out.join('\n');
}

// ─── Emit whole program ───
const lines = [];
lines.push('// ───────────────────────────────────────────────────────');
lines.push('// Generated by nb2verilog.js — do not edit by hand.');
lines.push('// One Verilog module per NB function; cross-calls are');
lines.push('// resolved by submodule instantiation with start/done');
lines.push('// handshakes. Synthesizable Verilog-2001.');
lines.push('// ───────────────────────────────────────────────────────');
lines.push('');

for (const name in modules) {
  if (name === '__externs__' || name === '__module__') continue;
  lines.push(compileFunc(modules[name], modules));
}

console.log(lines.join('\n'));
