# NEos NB Pipeline — Multi-Language Forward, Round-Trip, Silicon

## Quick start

```bash
npm test           # 15/15. Auto-runs npm install + builds nbparse_native
npm run check-tools   # optional — surveys toolchain
```

`npm test` is the **truth function**. Returns 0 if every guarded path
works end-to-end; 1 if any regression. Boot logs and ad-hoc demos are
evidence; the test runner is verdict.

NB sits at the waist. Front ends fan in from various source languages
through a shared JSON AST (`.pars`); back ends fan out to bytecode,
native code, decompiled C, and synthesizable Verilog.

```
   C       ──→  c2nb-v9.js     ──┐
   Python  ──→  py2pars.js  ─┐   │                  ──→  bytecode (nbasm)
   JS      ──→  js2pars.js  ─┼──▶│                  ──→  ARM64 (nb2arm)
   Java    ──→  java2nb.js     ─┤    .pars   .nb    ──→  C decompiled (nb2c)
   ARM64   ──→  arm2nb.js       │  parstype──┐      ──→  Verilog (nb2verilog)
   WASM    ──→  wasm2c2nb.js    │  pars2nb ──┘
                                │
                                NB  (the waist)
```

The pipeline is currently **two-tier**: a unified `.pars` JSON-AST
shared by `js2pars` and `py2pars`, then `parstype` (type inference)
and `pars2nb` (NB emission) shared across both front-ends. The older
monolithic translators (`c2nb-v9.js`, `java2nb.js`, `wasm2c2nb.js`,
`arm2nb.js`) still emit NB directly.

## Files

### Shared backend (used by all `.pars`-emitting front-ends)

| File | What it does |
|------|--------------|
| `parstype.js` | Type inference + class-desugaring + push-typing on JSON AST |
| `pars2nb.js` | Typed JSON AST → NB source |
| `nbasm.js` | NB → bytecode |
| `nb2arm.js` | bytecode → ARM64 assembly |
| `nb2c.js` | NB → C decompile |
| `nb2verilog.js` | bytecode → synthesizable Verilog |

### `.pars`-emitting front-ends (multi-language pipeline)

| File | Source | What it does |
|------|--------|--------------|
| `js2pars.js` | JavaScript | ES2015+ subset (classes, arrow fns, `extends`, statics, `instanceof`); emits `.pars` |
| `py2pars.js` | Python | Typed defs, lists, classes, inheritance, `super().__init__`; emits `.pars` |

### Direct-to-NB front-ends (legacy monoliths)

| File | Source | What it does |
|------|--------|--------------|
| `c2nb-v9.js` | C | Parse C, emit NB source |
| `java2nb.js` | Java | Parse Java subset, emit NB source |
| `py2nb.js` | Python | Earlier monolith, superseded by `py2pars.js` for new work |
| `js2nb.js` | JavaScript | v0.4 monolith, superseded by `js2pars.js` chain |
| `wasm2c2nb.js` | WASM | Wraps wabt's `wasm2c` + `wasm-objdump`, post-processes, pipes through `c2nb-v9.js` |
| `arm2nb.js` | ARM64 | Decoder, recovers NB semantics |

### Tests, drivers, scripts

| File | Notes |
|------|-------|
| `roundtrip.sh` | End-to-end driver |
| `verilog_tests/` | iverilog-verified Verilog tests |
| `tests/` | regression suite — 15 pipeline tests, run with `npm test` |
| Per-feature `*.js` / `*.py` + `*_driver.c` | Test pairs across the v0.1–v1.1 progression |

## Requires

- `node` (JavaScript runtime)
- `aarch64-linux-gnu-as` + `aarch64-linux-gnu-gcc` (binutils cross)
- `qemu-aarch64` for execution
- `wabt` (only for `wasm2c2nb.js`)
- `iverilog` (only for `nb2verilog.js`)

```bash
sudo apt install nodejs binutils-aarch64-linux-gnu qemu-user gcc-aarch64-linux-gnu wabt iverilog
```

## Run

### Multi-language pipeline (`.pars`-based, v1.1)

```bash
# JavaScript:
node js2pars.js prog.js | node parstype.js | node pars2nb.js > prog.nb

# Python:
node py2pars.js prog.py | node parstype.js | node pars2nb.js > prog.nb

# Then the standard back end:
node nbasm.js prog.nb > prog.json
node nb2arm.js prog.json > prog.s
aarch64-linux-gnu-gcc -static driver.c prog.s shims.c -o prog.exe
qemu-aarch64 ./prog.exe
```

### Legacy direct-to-NB

```bash
./roundtrip.sh orig.c
node py2nb.js prog.py > prog.nb         # older Python path
```

### Verilog back end

```bash
node nbasm.js mymodule.nb > mymodule.json
node nb2verilog.js mymodule.json > mymodule.v
cd verilog_tests && ./run_verilog_tests.sh
```

## What works

### Multi-language pipeline (covered by `npm test`)

JS frontend (`js2pars` → shared backend), 77 tests across these features:

| Version | Feature | Tests |
|---------|---------|-------|
| v0.1 | i32/f32, control flow, recursion | 8 |
| v0.2 | strings (2-slot len+addr), concat, length, indexing, eq | 9 |
| v0.3 | objects (heap-alloc'd, shape-specialized), field rw, compound | 7 |
| v0.3.1 | strings inside objects, mixed-type fields | 4 |
| v0.4 | arrays (handle-based via `arr.nb`), push/pop/get/set/length | 3 |
| v0.5 | string prims: `fromCharCode`, `parseInt`, `toString`, `slice` | 9 |
| v0.6 | arrow fns + inlined HOFs (`map`/`filter`/`reduce`/`forEach`), captures | 10 |
| v0.7 | classes: ctor, methods, `this`, `new` | 6 |
| v0.8 | inheritance: `extends`, `super(...)`, `super.method`, multi-level | 5 |
| v0.9 | static methods + fields | 7 |
| v0.9b | `instanceof` (compile-time constant fold) | 9 |

Python frontend (`py2pars` → shared backend), 21 tests:

| Group | Feature | Tests |
|-------|---------|-------|
| prog | recursion, range-for, control flow, f32 | 8 |
| plist | list literals, `for x in lst`, `lst.append`, `len(lst)` | 4 |
| pclass | classes (`__init__`, `self`, methods) | 5 |
| pinherit | inheritance, `super().__init__`, multi-level chains | 4 |

The cross-language demo: same test programs in JS and Python compile
to identical-shape NB and produce identical results. Adding a feature
to `parstype` or `pars2nb` benefits all front-ends. A bug fixed in
the backend fixes both languages.

### Verilog back end (iverilog-verified)

20/20 cases pass across four representative tests:

- `test_if` (max function): get, gt, signed compare, if/else, return
- `test_chain` (composition): cross-module calls, sequential chaining
- `test_loop` (sum_to): block, loop, branch, jump, eqz, set
- `test_divmod`: div, mod, mul, add

See `verilog_tests/run_verilog_tests.sh` to reproduce.

### How nb2verilog.js works

- Each NB function → one Verilog `module nb_<name>` with a 4-wire
  `start`/`done`/`result`/args handshake.
- Each work-op (arithmetic, comparison, branch, set, call, return)
  becomes one FSM state on a single `case (state)` arm.
- Pure stack-reshape ops (push/get/dup/drop) emit zero states; their
  values accumulate as inlined expressions and fold into the next
  work-op.
- Cross-module calls become 3-state handshakes (LAUNCH → WAIT → COLLECT)
  on instantiated submodules; one submodule per distinct callee,
  deduplicated across call sites.

### What's stubbed in nb2verilog v1

Marked as `// TODO` in the generated Verilog — emitter pops the right
number of operands and pushes a placeholder so the symbolic stack
stays consistent, but no real circuit is generated:

- Float ops (`fadd`/`fmul`/etc., `pushf`, `i2f`/`f2i`, float compares).
- Memory ops (`load`/`store`/`load8`/`store8`/`fload`/`fstore`).

### Hardware constraints

- **Direct recursion does not synthesize.** Generates infinite nested
  submodule instances. Fundamental to fixed silicon; hardware recursion
  needs a bounded-depth stack in block RAM or static depth limits.
- **Multiple calls to the same function from one caller serialize.**
  One submodule instance per distinct callee, so a caller that calls
  `inc()` twice uses the same instance.

## What's NOT yet done in the pipeline

Still pure-pipeline work (no substrate blockers):

- More string methods: `s.indexOf`, `s.replace`, `s.split`
- More array methods: `arr.slice`, `arr.concat`, `arr.indexOf`,
  `arr.includes`, `arr.join`
- C frontend (`c2pars`) — substantial because of pointer/struct lowering
- Java frontend (`java2pars`) — closer in shape to JS classes
- Python: dicts, comprehensions, generators, decorators, exceptions
- JSON / HTML / CSS as data inputs (planned: `json2pars`, `html2json`,
  `css2json` with full Cas9 round-trip support — see "Planned: data
  front-ends" below)

Substrate-blocked (need NB or substrate work first):

- First-class closures (need `call_indirect` opcode in NB)
- Closures that escape (returned from a function and called later)
- Heterogeneous arrays (need tagged values or substrate work)
- Mutable static fields (need module globals)
- `JSON.parse` runtime (need `json.nb` to grow name-keyed accessor)

## Data front-ends (shipped)

For data inputs (config files, markup, stylesheets) the pipeline
treats them as compile-time constants embedded in the NB binary:

```
foo.html ──html2json──▶ foo.json ──json2pars──▶ foo.pars ──▶ foo.nb
foo.css  ──css2json───▶ foo.json
foo.json ──json2pars──▶ foo.pars
```

Each step is Cas9-clean (preserves source line, key order,
attributes) so `nb2json`, `json2html`, `json2css` round-trip back
to the original. The whole chain runs as a Unix pipeline:

```bash
cat foo.html | html2json | json2pars | parstype | pars2nb > foo.nb
```

**Status**: implemented and tested. `html2json.js`, `json2html.js`,
`css2json.js`, `json2css.js`, `json2pars.js`, `css2pars.js` all
ship and have regression tests (see `tests/html-*.test.json`,
`tests/theme-css.test.json`). Round-trip verified.

Not yet shipped: `html2pars.js` (direct HTML→pars without going
through json), YAML / XML / Markdown converters.

## Calling convention (emitted by nb2arm)

- x0..x7 / s0..s7  = NB stack slots (w/s depending on producer op)
- w19..w27         = int locals/params (callee-saved slice of x19..x28)
- s8..s15          = float locals/params (callee-saved d8..d15 bottom 64)
- w16              = scratch (immediate staging, mod temp, pushf bits)
- x29 / x30        = frame pointer / link register

## Verilog port convention (emitted by nb2verilog)

Every emitted module has the same envelope:

```verilog
module nb_<name> (
  input  wire        clk,
  input  wire        rst,
  input  wire        start,        // pulse high to begin
  output reg         done,         // pulses high for one cycle when result valid
  output reg  [31:0] result,       // valid when done==1
  input  wire [31:0] arg0_in,      // params (one input per param)
  input  wire [31:0] arg1_in,
  ...
);
```

This makes any NB function pluggable as a black box on a module bus —
which is the long-term direction (NB modules become tiles on an FPGA,
talking through a host router).

## Still rough

- Control-flow reconstruction on the reverse path (arm2nb → nb2c) —
  the forward path is solid; round-tripping structure through disassembly
  is a separate project.
- `load`/`store` in nb2arm assume the address is absolute (no x28 memory-base add).
- `nb2verilog.js` v1: float, memory, and recursion stubbed.
- The legacy monolith front-ends (`c2nb-v9.js`, `java2nb.js`) haven't
  been refactored to the `.pars` shape yet.

## Related docs

- **JS2NB-REFACTOR.md** — design + history of the three-stage refactor
  and cross-language extension; full feature-by-feature notes
- **CAS9.md / CAS9-PROTOCOL.md** — round-trip annotation conventions
  used throughout the pipeline
- **I64_NOTES.md** — 64-bit integer support notes
- **js2nb-sketch.md** — original design sketch for the JS front-end
