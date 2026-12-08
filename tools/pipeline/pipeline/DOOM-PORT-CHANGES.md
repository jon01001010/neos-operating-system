# NEos pipeline changes (Doom port work)

Baseline: `neos_pipeline_fixed.zip` as uploaded. Three of its 142 files were changed; nothing else in the pipeline was touched.

| File | Original | Patched | Diff |
|---|---|---|---|
| `c2nb-v9.js` | 1047 lines | 1364 lines | +386 / -71 |
| `nbasm.js` | 203 lines | 224 lines | +23 / -4 |
| `nbrun.js` | 434 lines | 645 lines | +219 / -11 |

Layout of this zip:

- `patched/` holds the three changed files; drop them over the originals.
- `diffs/` holds a unified diff of each against the original.
- `tools/` holds helper scripts written alongside (not part of the original pipeline).

Checked after packaging: all three pass `node -c`; the seven `verilog_tests` produce Verilog byte-identical to the shipped `.v` files when assembled with the patched `nbasm.js`; the FixedMul/FixedDiv selftest returns 534270679, matching the gcc reference.

## Fix these before using the patched files on the kernel

1. **Opcode collision: `funcref` = 60 is already `fadd`.** I added `calli: 59, funcref: 60` to `nbasm.js`, but 60 is the documented code for `fadd` (NB-LANGUAGE.json). Doom is integer-only so it never showed, but patched `nbrun.js` now decodes every `fadd` as a 5-byte `funcref`, and the kernel would read Doom's `funcref` as `fadd`. Codes 59, 69 and 76 and up are free in NB-LANGUAGE.json; the kernel's `nb_interp.c` is the authority and I could not see it. Renumbering is one line in `nbasm.js` (OPCODES) plus `opHasArg` and the `case 60` in `nbrun.js`, after which every `.json` must be reassembled.
2. **The kernel VM has none of the new bytecode features.** `calli`, `funcref`, the `__data__` and `__functable__` JSON keys and the `data` / `datafunc` source lines exist only in `nbasm.js` and `nbrun.js`. Nothing here has run on NEos.
3. **Fifteen new Cas9 flags bypass the registry.** They are emitted as plain comment lines, not through the registry check, and 14 are not in `cas9-registry.json`: `@addr-of-region @array-decay @calli @data-origin @deref-store @enum-origin @extern-var @funcref @funcref-in-data @sizeof @spill-writeback @str-in-data @struct-local @struct-local-base` (`@cast` is registered).
4. **`M_StringJoin` host is wrong.** It treats the first argument as a destination buffer; the real function allocates and returns a new string.
5. **`M_snprintf` host assumes four arguments** when it cannot tell the count. The `callArgCounts` hook it looks for is never written by `nbasm.js`.

## nbasm.js

- New opcodes `calli` (59) and `funcref` (60, see above). `funcref NAME` resolves to an index in a per-module function table.
- New source lines: `data ADDR HEX` (initialized memory) and `datafunc ADDR NAME` (a function-table index stored in data).
- New JSON keys `__data__` and `__functable__`.
- The "unknown op" error now prints the offending line as `BADLINE:` on stderr and throws a shorter message.

## nbrun.js

Bytecode and memory:
- `calli` and `funcref` execution; loads `__data__` into module memory and `__functable__` for dispatch.
- Module memory raised from 4 KB to 288 MB.
- Bounds checks on `load`, `store`, `load8`, `store8` that name the faulting function.
- Traps and host errors now print a message instead of exiting silently.

Hosts added (all operate on VM memory):
- Files: `fopen`, `fread`, `fseek`, `ftell`, `fclose`. These open real host paths.
- Framebuffer: `host_dumpfb` writes an indexed framebuffer plus palette as a PPM.
- libc: `memset memcpy memmove strlen strcmp strncmp strcasecmp strncasecmp strcpy strncpy strcat strchr strrchr strstr strdup atoi toupper tolower isspace calloc malloc free` (bump allocator at 260 MB, `free` is a no-op).
- Doom helpers: `M_StringCopy M_StringDuplicate M_snprintf M_StringJoin M_FileExists M_MakeDirectory`.
- `host_trap` records which stub functions were hit, with names read from the file in `TRAPNAMES_FILE`.

Debugging aids that change behavior:
- A 500M-instruction step budget that throws when exceeded.
- A call counter on every function call, and an exit handler that prints the top functions and stub hits to stderr.

## c2nb-v9.js

Declarations and types:
- Qualifier chains (`static const unsigned char`), top-level `const` and typed arrays, pointer arrays (`char *x[]`), `[]` sizes inferred from the initializer, bracket sizes that are expressions.
- Typedef aliases, function-pointer typedefs, enum typedef names, forward `typedef struct X Y;`, bare `struct TAG {}`, self-referential structs, inline unions (as 4-byte slots), function-pointer struct fields.
- Struct layout now follows gcc natural alignment and padding.
- `byte`, `boolean`, `FILE`, `size_t`, `dboolean` are built-in type names.
- Plain top-level globals, `extern` variables, `extern` arrays and `extern` function-pointer variables are registered.
- Varargs prototypes and function-pointer parameters no longer hang the pre-scan.
- Enum values may be expressions; a single enum scan runs before data capture.

Data:
- Static initializers become `data` lines. Capture is struct-aware: inline `char[N]` fields, pooled string literals, enum and constant names, constant expressions, and function names (as `datafunc`).

Expressions and statements:
- `sizeof`, pointer casts (no-ops), array decay, `load8` / `store8` width tracking through field and index chains.
- `->` no longer parsed as minus; multi-hop `a->b.c->d` chains; `=` versus `==` inside chains.
- `*a->b = v`, embedded assignment `a = b = 0`, prefix `++` / `--` on field chains with a trailing index.
- `for` update clauses are emitted as expressions, so `++i` is no longer dropped.
- `&local` passed to a call is written back afterwards.
- Struct-by-value locals live in static regions; `&region` and `&region.field` work.
- `ptr[i]` strides by the pointee size.
- Function names used as values emit `funcref`; calls through variables emit `calli`.
- `(int64_t)` and `(uint64_t)` casts now fail with a `c2nb REFUSAL` error instead of translating to 32-bit math.

Known limits:
- Struct-by-value locals are not recursion-safe (one static region per function).
- `load8` is unsigned, so signed `char` arithmetic can differ from C.
- Not supported: anonymous struct arrays, a top-level struct global initialized with function names (the blocker the Doom run stopped on), real 64-bit arithmetic, `goto`, varargs function bodies.

## tools/

- `prepass.sh` runs `gcc -E` against stub headers, keeps only project lines, then `clang-format`. The stub path is hardcoded to `/home/claude/stubinc`; change it for your machine.
- `stubinc/` holds the stub system headers it needs.
- `batch.sh` runs prepass, translate and assemble for one file. It expects the pipeline at `pipeline/pipeline_only/pipeline`.
- `fuse.py` merges per-file `.nb` into one module and links cross-file symbols.

Not included because they were never saved out of the sandbox: the `batchall.sh` loop, the stub generator, and the one-off source edits used for `w_wad.c`.
