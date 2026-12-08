# NEos Pipeline Tests

Strict pipeline tests. Run with `node test.js` from the parent directory.

## How it works

`test.js` reads every `*.test.json` in this directory. Each test specifies:
- `name`: human label
- `pipeline`: array of shell commands (run with `$WORK` = temp dir, `$INPUT` = test input path)
- `run`: command that produces stdout
- `expect_stdout` / `expect_lines` / `expect_stdout_regex`: what stdout must contain
- `expect_exit`: expected exit code (default 0)
- `invert`: pass when the assertion fails (for negative tests)

Returns 0 if every test passes, 1 if any fail.

## Current tests (14)

| Test | What it catches |
|------|------|
| `factorial.test.json` | cpu_asm → nbasm → nbrun produces 720. The end-to-end regression test for v1.16's multi-op-per-line bug. |
| `factorial-broken-nbasm.test.json` | Negative test: confirms `nbasm_broken.js` (pre-v1.19) FAILS to produce 720. Proves the runner can detect regression. |
| `cpu-reentrant.test.json` | cpu_zzz_twice runs factorial three times back-to-back. Each must produce r1=720 after reset. |
| `cpu-breakpoint.test.json` | cpu_bp_demo sets BP at PC=5; cpu_zzz_demo runs but PRT never fires. r1=720 in final regs but no print between markers. |
| `cpu-cycle-bounded.test.json` | cpu_zzz_bounded runs in batches of 10 cycles. Catches scheduler/yield regressions. |
| `cpu-6502-sum.test.json` | 6502 ISA: swap cpu_exec for cpu_exec_6502. Same substrate. 6502 sum program produces A=55, X=11. Proves ISA-as-module. |
| `hello-js.test.json` | hello.js → acorn2pars → parstype → pars2nb → nbasm → nbrun prints "hello, world". Full JS frontend. |
| `theme-css.test.json` | theme.css → css2pars → parstype → pars2nb → nbasm → nbrun. Calls card_bg, card_width, button_bg; asserts CSS values reach runtime. Full CSS frontend. |
| `python-frontend.test.json` | prog.py → py2pars → parstype → pars2nb → nbasm → nbrun. Calls sq, fact, sum_range, classify, gcd; asserts each returns the right value. Full Python frontend with type annotations, recursion, conditionals, loops. |
| `html-round-trip.test.json` | sample.html → html2json → json2html. Asserts roundtrip preserves the document (normalized). Catches html2json/json2html drift. |
| `html-structural-fields.test.json` | Parse sample.html; assert div.class='card', div.id='main', link.href, 3 list items. Catches attribute/tree handling regressions. |
| `parser-bytecode-shape.test.json` | Structural test: factorial.nb compiles to 58 pushes + 29 store8s. Catches parser drift even without runtime comparison. |
| `parser-cross-check.test.json` | **THE DEEPEST TEST**: nbasm.js vs nbparse_native (kernel's nb_parse.c + nb_emit_bytecode.c compiled standalone) byte-for-byte across every cpu_*.nb. Catches parser drift the moment it appears. |
| `parser-cross-check-broken-should-fail.test.json` | Negative test: confirms cross-check detects divergence when using nbasm_broken.js. |

## Adding a test

For an end-to-end test:
1. Write the input (.asm, .js, .css, .py, .html, or hand .nb)
2. Decide expected output (lines / substring / regex)
3. Write a `.test.json` here with pipeline stages and assertion
4. Run `node test.js` and confirm it passes
5. Briefly break the assertion (change the expected output) and confirm it fails — proves the test actually exercises the path

For a structural test:
1. Identify the property (bytecode shape, header presence, etc.)
2. Write a one-line `node -e` script that exits 0 if true, 1 if false
3. Use that as `run`; set `expect_stdout` to a sentinel string

## Notes on the negative test

`factorial-broken-nbasm.test.json` uses `nbasm_broken.js` (the pre-v1.19 version of nbasm preserved in the pipeline directory). Without this test, there's no way to verify that the test runner catches the actual bug pattern. Keep this test even after the bug is long-gone — it documents the failure mode.

## Lessons from existing tests

- `cpu-cycle-bounded.test.json` caught a real pre-existing bug in `cpu_zzz_bounded.nb`: a `branch 1` inside `if/else` targeted the wrong block frame, causing trap after factorial completed. Fix: store a `done` flag, check at top of loop. The test forced the fix to ship.
- `parser-bytecode-shape.test.json` is the structural sibling of the e2e test. They overlap on the multi-op-per-line bug; either alone would catch it. Both together because: e2e catches more bugs, structural is fast and pinpoint.

## Parser cross-check (the deepest test)

`parser-cross-check.test.json` runs both nbasm.js AND a native binary built from the kernel's own parser, and asserts byte-for-byte agreement on the emitted bytecode for every .nb module.

The native binary lives at `pipeline/nbparse_native` and is built from:
- `kernel_src/nb_parse.c` — the kernel's text→AST parser (lifted from neos-work/src)
- `kernel_src/nb_emit_bytecode.c` — emits JSON in nbasm.js's format
- `nbparse_native.c` — thin CLI wrapper

Build:
```sh
gcc -Ikernel_src nbparse_native.c kernel_src/nb_parse.c kernel_src/nb_emit_bytecode.c -o nbparse_native
```

The test pipeline auto-builds if the binary is missing.

This is **the only test that compares against the kernel itself**, not against an expected output. Everything else is "did we get the right answer." This is "did we get the SAME answer as the kernel."

If the kernel parser changes (a new opcode, a different encoding), the native binary needs to be rebuilt from updated sources, and the cross-check will catch any nbasm.js that hasn't been updated. Equally: if nbasm.js changes ahead of the kernel, the cross-check fails until the kernel catches up. **Both directions of drift are detected.**
