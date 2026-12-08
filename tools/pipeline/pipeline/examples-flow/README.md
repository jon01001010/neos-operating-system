# Dataflow modules — phase 3 / Round 8

The architectural step beyond fetch-decode-execute. Instead of a CPU
running an instruction stream, programs are graphs of operations. Each
node fires when its inputs arrive. No PC. No decoder. No instruction
memory.

**Round 8** adds clocked feedback: REG nodes break combinational loops
so the graph can have cycles. Counter, accumulator, Fibonacci, IIR
filters — anything stateful or recurrent now expresses naturally.

## Modules

```
flow_graph.nb   — node and edge tables. 32 nodes × 24 bytes + 32 edges × 12 bytes
                  in 4KB. 3 inputs and 2 outputs per node. REG nodes
                  initialize out0 to their const_val (initial state).
flow_ops.nb     — op dispatcher. 21 ops:
                  CONST, ADD, SUB, MUL, DIV, MOD, PRINT,
                  AND, OR, XOR, SHL, SHR,
                  EQ, NE, LT, GT, LE, GE,
                  SELECT, DIVMOD, REG.
flow_engine.nb  — TWO entry points:
                  flow_engine_run    — fire-quiescent for DAGs (Rounds 7 v1-v3)
                  flow_engine_tick   — one clock cycle (Round 8)
                  flow_engine_run_n  — N ticks in sequence (Round 8)
```

The six demos exercise different capabilities:
- `flow_zzz_demo.nb`         — minimum viable: print((3+4)*2) = 14
- `flow_zzz_max_demo.nb`     — SELECT primitive: max(a,b)
- `flow_zzz_arith_demo.nb`   — composed expressions
- `flow_zzz_divmod_demo.nb`  — multi-output: ONE DIVMOD produces q and r
- `flow_zzz_counter_demo.nb` — **Round 8**: counter via REG feedback
- `flow_zzz_fib_demo.nb`     — **Round 8**: Fibonacci via two REGs

## Round 8 — clocked feedback

A REG node:
- Initializes its `out0` to a starting value at construction
- Outputs that value persistently (visible to downstream every tick)
- Samples its `in0` at tick end, stages it in `out1`
- Commits `out1 → out0` synchronously at end of tick

This is exactly how silicon flip-flops work. `always @(posedge clk) state <= next_state` translates directly.

Counter graph:
```
[CONST 1] ──┐
             ├── [ADD] ── [REG, init=0] ── output
             │              │
             └──────────────┘
             (feedback: REG.out → ADD.in1)
```

Each tick:
- REG.out0 (current state) flows to ADD.in1
- ADD computes 1 + state
- REG samples ADD's output for next state
- Clock edge: REG.state = sampled value

After N ticks, REG = N.

Fibonacci graph (two REGs):
```
                    [F_a, init=0] ── F_a.out
                    /        ▲
                   /          \
                  ▼            \
        F_b.out ─────────────┐  \
                              \  \
        F_a.out ───┐           \  \
                    \           \  \
                    [ADD] ───── F_b's next state
                                F_a's next state = F_b.out
```

After N ticks, F_a holds F(N).

## How tick works (engine perspective)

```
flow_engine_tick():
  1. Reset combinational outputs (every non-REG, non-CONST node out0 = SENTINEL)
  2. Propagate REG out0 to downstream inputs (state visible this tick)
  3. Propagate CONST out to downstream inputs (constants are eternal)
  4. Fire-quiescent on combinational subgraph
  5. Sample each REG's in0 into its out1 (next-state buffer)
  6. Commit: copy out1 → out0 for each REG
```

Phase 5/6 separation ensures all REGs sample their inputs **before** any commit — synchronous semantics. Otherwise REG A's next state could be affected by REG B's already-committed new value within the same tick.

## Outputs

Verified live (nbrun + device + test suite):

```
Counter:    80808 → 10 → 100 → 5 → 90808
Fibonacci:  81818 → 5 → 55 → 610 → 91818

Earlier rounds (still passing):
v1 basic:    70707 → 14 → 90909 → 6
v2 max:      71717 → 7 → 7 → 12 → 91919
v2 arith:    72727 → 14 → 2 → 1 → 92929
v3 divmod:   73737 → 1 → 14 → 2 → 93939
```

## What's still missing

Round 8 is feature-complete for synchronous clocked dataflow. Open
directions:

- **Asynchronous / streaming dataflow** — tokens move along edges
  independently of a global clock. Closer to MIT's Manchester machine.
- **Dynamic firing** — event-driven rather than walk-all-nodes per pass.
  Cheaper on big graphs.
- **More clocked primitives** — RESET (input → state on enable), MUX
  with valid signal, FIFO (multi-element buffer), counter primitive
  (one-op counter rather than ADD+REG composition).
- **A compiler from higher-level languages to graphs**. Currently graphs
  are constructed by hand in NB. A `pars2flow.js` would lower JS or
  Python expressions to graphs directly, bypassing bytecode.
- **nb2verilog for dataflow modules** — currently flow_*.nb don't compile
  to Verilog cleanly because they cross-module-call and share memory.
  Once that's fixed, a flow_graph could be directly flashed to FPGA.

## What this proves

A program is a graph. The engine doesn't know what kind of computation
it's running — it just fires nodes when their inputs arrive. The same
substrate that ran our 16-op CPU and the 6502 now runs a clocked
synchronous dataflow machine. **No CPU. Yet recurrence relations,
state machines, counters, and Fibonacci all execute correctly.**

Recursion through state, not through call stack. Iteration without
a loop construct. **Computation reduced to its irreducible elements:
operations and memory.**

The four demos prove different capabilities:
- `flow_zzz_demo.nb`         — minimum viable: print((3+4)*2) = 14
- `flow_zzz_max_demo.nb`     — SELECT primitive: max(a,b) via compute-both-pick-one
- `flow_zzz_arith_demo.nb`   — composed expressions: verify 14*7 + 100%7 == 100
- `flow_zzz_divmod_demo.nb`  — multi-output: ONE DIVMOD node produces both q and r

## v3 — multi-output nodes

A node's output is a channel, plural. Most ops produce one output (out0)
and leave out1 as sentinel. DIVMOD produces two: quotient in out0,
remainder in out1. Edges specify which source output they read via
`flow_add_edge_o(src, src_oi, dest, dest_idx)`.

This matches real silicon: a single divider produces both q and r in
the same cycles. Splitting into separate DIV and MOD nodes would
instantiate two dividers in hardware.

```c
// v1/v2 — separate DIV and MOD, two divider units in silicon:
add_node(OP_DIV, 0)   // → out0 = 14
add_node(OP_MOD, 0)   // → out0 = 2

// v3 — one DIVMOD, one divider in silicon:
n = add_node(OP_DIVMOD, 0)        // out0 = 14, out1 = 2
add_edge_o(n, 0, downstream1, 0)  // quotient
add_edge_o(n, 1, downstream2, 1)  // remainder
```

## The conditional pattern

Dataflow has no branches. To compute `if cond then x else y`:

```c
// Compute BOTH branches, then SELECT picks one based on cond.
cond_node = add_node(OP_GT, 0)       // some comparison
add_node(OP_SELECT, 0)               // ternary: cond, then-val, else-val
// edges:
//   cond_node      → SELECT.in0  (the boolean)
//   then-producer  → SELECT.in1
//   else-producer  → SELECT.in2
```

Both branches always compute. SELECT picks at the join. Wasteful on
sequential hardware (you computed the unused branch for nothing) but
**the natural fit for parallel hardware** — every node fires in parallel,
SELECT is just a mux at the end.

## Outputs

Verified live (nbrun + device + test suite):

```
v1 basic:    70707 → 14 → 90909 → 6
v2 max:      71717 → 7 → 7 → 12 → 91919
v2 arith:    72727 → 14 → 2 → 1 → 92929
v3 divmod:   73737 → 1 → 14 → 2 → 93939
```

## What this proves

A program is a graph. The engine doesn't know what kind of computation
it's running — it just fires nodes when their inputs arrive. The same
substrate that ran our 16-op CPU and the 6502 now runs a dataflow
machine instead. **No CPU at all** — yet a program still executes.

Multi-output nodes mean the architecture is **silicon-shaped**: each
node maps cleanly to a combinational unit that produces one or more
results from its inputs in a single fire. This is what `nb2verilog`
will eventually turn into.

## What's still missing

v3 is feature-complete for combinational dataflow. Open directions:

- **Cycles** — feedback loops for recurrence relations. Currently DAG-only;
  the quiescent condition assumes outputs are computed at most once.
  Requires a different engine model (streams, tokens, or epochs).
- **Dynamic firing** — event-driven rather than walk-all-nodes per pass.
  Cheaper on big graphs.
- **More multi-output ops** — MINMAX (both extremes), SPLIT (bit-field
  decompose), divmod-with-overflow, etc.
- **A compiler from higher-level languages to graphs**. Currently graphs
  are constructed by hand in NB. A `pars2flow.js` would lower JS or
  Python expressions to graphs directly, bypassing bytecode.

The foundation is in place. The CPU has been dissolved into modules.
Computation happens because the modules talk to each other, not because
some PC walks an instruction stream. Multiple outputs make the model
silicon-shaped. Next step is either silicon (`nb2verilog` wires a
`flow_graph` directly to FPGA) or feedback (Round 8: cycles, streams).
