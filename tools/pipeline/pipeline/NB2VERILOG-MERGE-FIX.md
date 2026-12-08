# nb2verilog — branch-merge (stack-phi) fix

## Symptom

`nb2verilog.js` produced incorrect hardware whenever a value was left on
the NB operand stack across a control-flow join (`if`/`else`/`end`). The
fault was invisible to the committed test suite because every committed
test's `if`/`else` arm ends in `return` — control never falls through
`end` to a merge with live stack values. Real frontend output (e.g. an
inline conditional expression `c ? x : y` whose result is then used) hits
this immediately.

## Two minimal reproducers

```
// test_phi.nb — both arms leave a value on the stack, consumed after end
export func phi -> i32
  param a
  param c
  get c
  if    get a  push 10  add
  else  get a  push 20  add
  end
  push 1  add
  return
end
```

Expected `phi(5,1)=16`, `phi(5,0)=26`. Before the fix `phi(5,1)`
returned `x` (undefined).

```
// test_ifonly.nb — bare if (no else) that rewrites top-of-stack
export func ifonly -> i32
  param a
  param c
  get a  push 100  get c
  if  drop  push 999  end
  add
  return
end
```

Expected `ifonly(5,1)=1004`, `ifonly(5,0)=105`. Before the fix
`ifonly(5,0)` returned `2003`.

## Root cause

Two coupled defects, both stemming from the v1 design treating the
stack-slot→register mapping as a purely linear compile-time rename with
no notion of join points:

1. **Linear depth walk.** `depthAtInstr` was computed by a single
   straight-line pass that never reset depth at `else`. The then-branch's
   net stack growth leaked into the else-branch, so the two arms computed
   their result slots (`dst = depth - N`) at *different* `s_k` indices —
   then-arm wrote `s0`, else-arm wrote `s1`. The merge after `end` read
   one fixed register; the other arm's value was lost.

2. **Single mutable symbolic stack across both arms.** The emit walk
   threaded one `sym` array through both arms sequentially, so the
   else-arm started from the then-arm's leftover symbolic state, and the
   `end` join could unconditionally hoist a value that only existed on
   the taken path.

## Fix

Two structural changes, no new opcodes, output stays Verilog-2001:

1. **Control-flow-aware depth walk.** A control stack records the depth
   at each `if`'s then-branch entry. `else` resets depth to that value;
   both arms therefore start from the same height and converge to the
   same join depth. Result slots now coincide across arms.

2. **Snapshot/restore + canonical spill = phi resolution.** The emit
   walk snapshots the (canonicalized) symbolic stack at each `if`,
   restores it at the matching `else`, and — on every arm exit
   (`else`, and `end`) — spills each live stack value into its canonical
   register `s_k` (value at depth `k` always lives in `s_k`). Because
   both arms run the same canonical spill into the same registers, the
   post-join code reads consistent registers regardless of which path
   executed. This is the SSA-style phi reconciliation the v1 walk lacked.
   The snapshot stack nests correctly, so if-inside-if merges work too.

## Verification

- `phi`, `ifonly`, and a nested-if stress (`nest`) now pass under
  iverilog simulation.
- No regressions: the original 20 FSM checks, the load/store `memtest`
  integration test, and the full 6-function Python→Verilog `prog` test
  all still pass.
- The three regression tests are added to
  `verilog_tests/run_verilog_tests.sh` (now 28 checks total) so the
  merge path is exercised going forward.

## Files touched

- `nb2verilog.js` — control-flow-aware depth walk; snapshot/restore in
  the if/else/end emit handlers.
- `verilog_tests/test_phi.nb`, `test_ifonly.nb`, `test_nest.nb` and
  matching `tb_*.v` testbenches.
- `verilog_tests/run_verilog_tests.sh` — runs the new tests.
