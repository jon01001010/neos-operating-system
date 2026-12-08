# NB ↔ Wasm Mapping (spec v0.1)

## Purpose

NB is semantically a Wasm dialect with extra annotations. This document
specifies the exact mapping in both directions, including how Cas9
annotations survive a round trip.

The goal: every kernel module survives `nb → wasm → nb` byte-identical
modulo whitespace normalization, with all Cas9 annotations intact and a
valid `.wasm` produced at the midpoint.

## Opcode mapping

NB has 35 opcodes. The mapping below is exact.

| NB op  | NB code | Wasm op           | Wasm hex | Arg semantics |
|--------|---------|-------------------|----------|---------------|
| nop    | 0       | nop               | 0x01     | — |
| push   | 1       | i32.const         | 0x41     | signed LEB128 |
| pushf  | 2       | f32.const         | 0x43     | 4 LE bytes |
| get    | 3       | local.get         | 0x20     | LEB128 index |
| set    | 4       | local.set         | 0x21     | LEB128 index |
| tee    | 5       | local.tee         | 0x22     | LEB128 index |
| drop   | 6       | drop              | 0x1A     | — |
| dup    | 7       | (composite)       | —        | local.tee SCRATCH; local.get SCRATCH |
| add    | 10      | i32.add           | 0x6A     | — |
| sub    | 11      | i32.sub           | 0x6B     | — |
| mul    | 12      | i32.mul           | 0x6C     | — |
| div    | 13      | i32.div_s         | 0x6D     | signed |
| mod    | 14      | i32.rem_s         | 0x6F     | signed |
| eq     | 20      | i32.eq            | 0x46     | — |
| ne     | 21      | i32.ne            | 0x47     | — |
| lt     | 22      | i32.lt_s          | 0x48     | signed |
| gt     | 23      | i32.gt_s          | 0x4A     | signed |
| le     | 24      | i32.le_s          | 0x4C     | signed |
| ge     | 25      | i32.ge_s          | 0x4E     | signed |
| eqz    | 26      | i32.eqz           | 0x45     | — |
| and    | 30      | i32.and           | 0x71     | — |
| or     | 31      | i32.or            | 0x72     | — |
| xor    | 32      | i32.xor           | 0x73     | — |
| shl    | 33      | i32.shl           | 0x74     | — |
| shr    | 34      | i32.shr_s         | 0x75     | signed (NB shr_s by convention) |
| load   | 40      | i32.load          | 0x28     | align=2, offset=0 |
| store  | 41      | i32.store         | 0x36     | align=2, offset=0 |
| load8  | 42      | i32.load8_u       | 0x2D     | align=0, offset=0 |
| store8 | 43      | i32.store8        | 0x3A     | align=0, offset=0 |
| if     | 50      | if (blocktype)    | 0x04     | blocktype 0x40 (no result) |
| else   | 51      | else              | 0x05     | — |
| end    | 52      | end               | 0x0B     | — |
| block  | 53      | block (blocktype) | 0x02     | blocktype 0x40 |
| loop   | 54      | loop (blocktype)  | 0x03     | blocktype 0x40 |
| branch | 55      | br_if             | 0x0D     | LEB128 depth |
| jump   | 56      | br                | 0x0C     | LEB128 depth |
| call   | 57      | call              | 0x10     | LEB128 function index |
| return | 58      | return            | 0x0F     | — |
| fadd   | 60      | f32.add           | 0x92     | — |
| fsub   | 61      | f32.sub           | 0x93     | — |
| fmul   | 62      | f32.mul           | 0x94     | — |
| fdiv   | 63      | f32.div           | 0x95     | — |
| fneg   | 64      | f32.neg           | 0x8C     | — |
| i2f    | 65      | f32.convert_i32_s | 0xB2     | — |
| f2i    | 66      | i32.trunc_f32_s   | 0xA8     | — |
| fload  | 67      | f32.load          | 0x2A     | align=2, offset=0 |
| fstore | 68      | f32.store         | 0x38     | align=2, offset=0 |
| feq    | 70      | f32.eq            | 0x5B     | — |
| fne    | 71      | f32.ne            | 0x5C     | — |
| flt    | 72      | f32.lt            | 0x5D     | — |
| fgt    | 73      | f32.gt            | 0x5E     | — |
| fle    | 74      | f32.le            | 0x5F     | — |
| fge    | 75      | f32.ge            | 0x60     | — |

The mapping is 1:1 with one exception: `dup` lowers to two Wasm
instructions using a scratch local. On the way back (`wasm2nb`), we
recognize the pattern `local.tee N; local.get N` where N is the
scratch index and re-fold it to `dup`.

## Function structure

### NB function
```
export func name -> i32
  param a
  param b
  local c
  <body>
end
```

### Wasm function (textual)
```
(func $name (export "name") (param $a i32) (param $b i32) (result i32)
  (local $c i32)
  <body>
)
```

Functions without `-> type` map to functions with no result. Internal
NB functions (no `export` keyword) become Wasm functions without
`(export ...)`.

## Locals

NB has a flat numbered local space where params come first, then
locals. NB local references are by integer index (the `get`/`set`/`tee`
arg). Wasm uses the same scheme: locals are numbered 0..N-1 where
params come first.

This means **local indices map identically**. NB's `get 0` is Wasm's
`local.get 0`.

The scratch local for `dup` lowering is appended at the highest
index, so user-visible indices are preserved.

## Memory model

NB modules have a private memory page (16 KiB or larger by tier). Wasm
modules declare memory via `(memory)`. The mapping:

```
NB module memory: <size> bytes private    →    Wasm: (memory 1) (one 64KiB page)
```

For NB tier 1 (4 KiB) through tier 4 (heavy), all fit in 1 Wasm page.
If a future NB tier exceeds 64 KiB, the Wasm memory is sized in 64 KiB
multiples (rounded up).

NB has no equivalent of Wasm's memory growth; modules are static. Wasm
memory is declared with min=max=N to match.

## Imports (NB host functions)

NB declares host fns by extern comment:
```
// extern void host_mmio_w32(i32, i32)
```

Wasm imports via structured section:
```
(import "env" "host_mmio_w32" (func $host_mmio_w32 (param i32 i32)))
```

The mapping is direct. Convention: all host fns live in the Wasm import
namespace `"env"` (matching emscripten convention). The function name
matches verbatim.

Imports come first in the function index space, so a module with 3
imports and 5 internal functions has indices 0,1,2 = imports, 3..7 =
defined functions.

`call <name>` in NB resolves to a function index. nb2wasm builds a name
→ index map by walking all imports then all defined functions.

## Cas9 in Wasm: the `"cas9"` custom section

Wasm allows arbitrary custom sections. We define one named `"cas9"`
that carries every annotation from the NB source.

### Section format

A custom section in Wasm is `0x00` followed by section size (LEB128),
then `0x04 "cas9"` (the name length-prefixed), then the payload.

Payload structure (all integers LEB128 unless noted):

```
header:
  cas9_version: u32       (currently 1)
  flag_count:   u32       number of distinct flags in this module
  flag_table:
    for each flag:
      name_len: u32
      name_bytes
  function_count: u32     number of functions with annotations
  per_function:
    func_index: u32
    annotation_count: u32
    for each annotation:
      instruction_offset: u32   (byte offset into function body)
      flag_index: u32           (into flag_table)
      detail_len: u32
      detail_bytes              (UTF-8, can be empty)
  module_count: u32       number of module-level annotations
  module_annotations:
    for each:
      flag_index: u32
      detail_len: u32
      detail_bytes
```

### Why this shape

- **Flag table dedup** — most modules have ≤ 20 distinct flag names but
  may have hundreds of uses. Interning by index keeps the section small.
- **Instruction offset is byte offset into function body** — this is the
  canonical location in Wasm. Tools can map it back to instruction count
  by decoding once.
- **Module-level annotations** — for header annotations like
  `@source-lang nb` that don't attach to a specific instruction.
- **Detail bytes are UTF-8** — Cas9 detail strings stay as-is.

### Why custom sections work

The Wasm spec mandates: validators MUST NOT reject unknown custom
sections. Producers MUST NOT alter them. This makes `"cas9"`
preservable across any Wasm tool that respects the spec — wabt,
binaryen, wasmtime, browsers all pass them through.

Tools that *understand* Cas9 read the section and use the annotations
the same way the NB pipeline does. Tools that don't, ignore it. Exactly
the Cas9 contract.

## Module manifest in Wasm

NB modules declare metadata in comment headers:
```
// name: wm
// version: 3
// public: wm_init wm_open
// memory: 1
```

The Wasm equivalent uses a second custom section, `"neos-manifest"`:

```
manifest:
  abi_version: u32
  name_len, name_bytes
  version_major, version_minor, version_patch: u32 each
  category_len, category_bytes
  public_count: u32
  public_names:
    name_len, name_bytes
  requires_count: u32
  requires:
    name_len, name_bytes, version_min_major, version_min_minor, version_min_patch
  memory_tier: u32
  capabilities_count: u32
  capability_indices: u32[]
  binds_count: u32
  bind_entries: [type, criteria-bytes]
```

This section is the structured manifest the driver ABI work needs. The
free-form `host:` comments in NB get parsed and emitted here as
structured imports rather than text.

## Round trip guarantees

For any NB module M:
- `nb2wasm(M) → W` produces a valid Wasm module
- `wasm2nb(W) → M'` produces an NB source
- `nbasm(M') → bytecode'` and `nbasm(M) → bytecode` produce identical
  function bodies (after dropping comments)
- Cas9 annotations in M appear identically in M'
- `nb2wasm(M') = nb2wasm(M)` byte-identical

The one place round-trip isn't byte-identical: comment formatting,
spacing, indentation. The bytecode is identical; the source-text
serialization is canonicalized.

## What's not in v0.1

- **i64 / f64** — NB plans them (I64_NOTES.md); when they land,
  add to the table.
- **SIMD (v128)** — Wasm has it; NB doesn't. v0.1 doesn't translate.
- **Multi-value blocks** — Wasm allows blocks producing multiple
  values; NB doesn't use this.
- **Reference types / GC** — Wasm proposals NB doesn't need.
- **Memory growth** — NB modules are static-sized.

All of these are *additions* to the spec without breaking v0.1.
Modules using only v0.1 features survive any future revision.
