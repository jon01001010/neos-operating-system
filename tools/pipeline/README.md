# NEos Pipeline — self-contained conversion tools

**C into NEos modules:** `sh tools/pipeline/c2nb.sh -o NAME.nb FILE.c`
(clang wasm32 -> `wasm2nb_neos.js` -> a readable `.nb` that carries its
C in a `source` block). It is a translator (transpile), not a compiler:
the module is source made from source, every function under its C
name with its C lines, the C's data in named data blocks.
`c2nb.sh --check NAME.nb` proves the module is what its C translates
to. Where it stands, what it does and what is left: NEOS-STATUS.md.

The complete set of off-device tools that convert source code in any
supported language into kernel-loadable `.nb` modules through the
universal `.pars` JSON AST.

**Self-contained:** vendored `node_modules/`, prebuilt `nbparse_native`,
all 26 tests passing in strict Cas9 mode.

## What it does

```
HTML ─┐                                            ┌─→ NB (kernel)
CSS  ─┤                                            ├─→ ARM assembly
JS   ─┼─→ .pars JSON AST ─→ parstype ─→ pars2nb ─→ ├─→ Verilog
Py   ─┤                                            ├─→ C
JSON ─┤                                            └─→ JSON (round-trip)
WASM ─┘
```

## What's needed to run it

### Required (must be installed)

| Dep | Why | How to install |
|---|---|---|
| **node** ≥ 18 | runs the pipeline | system package manager |
| **gcc** | builds `nbparse_native` (parser cross-check) | `apt install gcc` |

That's it for the base pipeline. The base test suite (`npm test`) needs
only these two.

### Optional (gated paths — only needed for specific outputs)

| Dep | Path it gates | Install |
|---|---|---|
| **iverilog** | `nb2verilog.js` simulation (2 of 26 tests) | `apt install iverilog` |
| **wabt (wasm2c)** | `wasm2c2nb.js` Wasm→C→NB translator | `apt install wabt` |
| **qemu-user** | Cross-execution of ARM output | `apt install qemu-user` |
| **aarch64-linux-gnu-gcc** | Cross-compile ARM output | `apt install gcc-aarch64-linux-gnu` |
| **qemu-system-aarch64** | Boot NEos kernel under emulation | `apt install qemu-system-arm` |

Run `node check_tools.js` to see what's available and what's missing.

### Vendored (included in this bundle, don't install yourself)

- `node_modules/acorn` — JavaScript parser (used by js2pars)
- `node_modules/parse5` — HTML parser (used by html2json)
- `node_modules/postcss` — CSS parser (used by css2json + css2pars)
- `nbparse_native` — prebuilt binary (rebuilt by INSTALL.sh if missing)

## Quick start

```bash
# Verify everything works
./INSTALL.sh
# Expect: 26/26 tests passed

# One-shot conversions
cd pipeline/

# CSS → NB
node css2pars.js examples-css/theme.css > /tmp/theme.pars.json
node pars2nb.js /tmp/theme.pars.json
# Or directly via the round-trip test
npm run test-css

# HTML → JSON tree → HTML (round-trip)
npm run test-html

# JS → NB
node js2nb.js mymodule.js > mymodule.nb

# Python → NB
node py2nb.js mymodule.py > mymodule.nb

# Wasm → NB (AOT, needs wabt installed)
node wasm2c2nb.js mymodule.wasm > mymodule.nb

# NB → Wasm (using the fork's patched version that handles shr_u/fsqrt/fabs/globals)
node ../fork_updates/nb2wasm_patched.js
# Or wrap as wasm-form .nb for the dual-load fork kernel:
node ../fork_updates/wasm_wrap_v2.js source.nb compiled.wasm output_wasm_form.nb

# NB → other backends
node nb2arm.js mymodule.nb > mymodule.S
node nb2c.js mymodule.nb > mymodule.c
node nb2verilog.js mymodule.nb > mymodule.v

# Round-trip introspection
node nb2json.js mymodule.nb > mymodule.json

# Off-device NB execution
node nbrun.js mymodule.nb
```

## Bundle layout

```
INSTALL.sh                          one-shot install + verify
README.md                           this file

pipeline/                           THE PIPELINE (140 entries, untouched from upload)
  package.json                      npm metadata, dependencies, scripts
  package-lock.json                 deterministic dep tree
  node_modules/                     VENDORED (acorn, parse5, postcss, deps)
  nbparse_native                    PREBUILT (rebuild via gcc if needed)
  kernel_src/                       C source for the parser (nb_parse.{c,h}, nb_emit_bytecode.{c,h})

  *.js                              60 conversion tools (frontends, IR, backends, NB toolchain, Cas9)
  *.c                               42 C helpers for JS-runtime modules (closures, classes, arrays, ...)
  examples-*/                       worked examples for each frontend
  tests/                            26 JSON test specs

  README.md, CAS9.md, CAS9-PROTOCOL.md, JS2NB-REFACTOR.md,
  I64_NOTES.md, NB-LANGUAGE.json, BROWSER-ROADMAP.json,
  cas9-audit-2026-05-17.md          docs

fork_updates/                       Patches produced during the dual-load fork
  nb2wasm_patched.js                Adds shr_u, fsqrt, fabs, globals, multi-op parser.
                                    158/160 modules round-trip byte-identically.
  wasm2nb_patched.js                Matching reverse patches
  wasm_wrap_v2.js                   Preserves // extern lines when wrapping .wasm as wasm-form .nb
  nb2wasm_STATUS.md                 Round-trip test status (158/160 PASS)
  NB-WASM-MAPPING.md                NB op → Wasm instruction reference
```

## Tool inventory

### Frontends (source → .pars or .nb)

| Tool | Input | What it wraps |
|---|---|---|
| `js2pars.js`, `js2nb.js`, `acorn2pars.js` | JavaScript | acorn |
| `py2pars.js`, `py2nb.js` | Python | hand-written parser |
| `css2pars.js` (315 lines) | CSS | css2json + own mapper |
| `css2json.js` (95 lines) | CSS | postcss |
| `html2json.js` (69 lines) | HTML | parse5 |
| `c2nb-v9.js` | C | own C frontend |
| `java2nb.js` | Java | hand-written |
| `arm2nb.js` | ARM asm | own asm lowering |
| `cpu_asm.js` | generic CPU asm | universal asm lowering |
| `wasm2c2nb.js` | .wasm | wabt's wasm2c + c2nb-v9 (AOT) |

### IR processing

| Tool | Role |
|---|---|
| `parstype.js` | Type inference on the .pars AST |
| `pars2nb.js` | .pars → NB lowering (the workhorse) |

### Backends (.nb → other targets)

| Tool | Output |
|---|---|
| `nb2arm.js` | ARM assembly (with optional cross-execution via qemu-aarch64) |
| `nb2c.js` | C source |
| `nb2verilog.js` | Verilog HDL (the ASIC arc) |
| `nb2json.js` | JSON introspection |
| `json2css.js` | CSS (round-trip) |
| `json2html.js` | HTML (round-trip) |
| `json2pars.js` | .pars |

### NB toolchain

- `nbasm.js` — NB assembler
- `nbrun.js` — off-device NB interpreter
- `nbparse_native` (C) — native NB parser, used for cross-checks

### Cas9 (provenance + audit)

- `cas9.js` — core
- `cas9-annotate.js` — annotate output
- `cas9-survey.js` — pre-flight survey
- `cas9-registry.json` — declared schema
- `cas9-audit-2026-05-17.md` — audit report

### JS-runtime helpers

The `j*.js` family plus matching `j*_driver.c` files for when JS output
needs heavier runtime support (closures, classes, prototype chains,
arrays, strings, regex, JSON). 12 modules, each ~100-500 lines.

## Status (v1.34)

- 26/26 tests pass in strict Cas9 mode (with iverilog + wasm2c installed; 24/26 without)
- 158/160 kernel modules round-trip through `fork_updates/nb2wasm_patched.js` byte-identically
- The two failures (`ide.nb`, `wm.nb`) need multi-value blocktypes in nb2wasm; ~100 LOC fix
- BROWSER-ROADMAP.json plans a static-content browser in 18-34 weeks; the pars/json substrate makes that more achievable than first glance

## What's NOT in this bundle

- The NEos kernel itself (the C kernel that *runs* `.nb` modules)
- The dual-load fork (wasm3 vendored, full Wasm runtime support)
- QEMU/Pi 3B+ artifacts, SD images, kernel binaries
- The 12 wasm-form modules produced by the fork

If you want those, the full bundle is `neos_complete_state_2026-05-20.zip`
(takes everything: pipeline + kernel + journals + binaries + evidence).
This zip is just the off-device pipeline tools, self-contained.
