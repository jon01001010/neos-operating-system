# Cas9 — the NEos annotation system

## What it is

Cas9 is the convention for **annotating NB code with semantic information
about where it came from and what it means**. Annotations are inert
comments at execution time; NB itself ignores them. They exist for
*other tools* — backends, debuggers, optimizers, AI plan composers —
to read.

A Cas9 annotation is a single line in NB source:

```
  // @<flag> <detail>
```

The `@` prefix marks it as a Cas9 annotation rather than a free-form
comment. Tools recognize the prefix and parse what follows. Free-form
comments (without `@`) are still allowed for human readers.

Named after the gene-editing protein because the parallel is genuine:
Cas9 binds to specific DNA sequences via a guide and marks them.
These annotations bind to specific NB instructions and mark them with
semantic information. Both systems work by *targeted, programmable
marking* without altering the underlying code's primary function.

## Why it exists

NB is the universal lowest common denominator. Every language goes
through NB, every backend reads NB, every FPGA tile is synthesized
from NB. That's the strength — one substrate, many sources, many
targets.

The cost: NB is *too low-level* to preserve everything that mattered
in the original source. A `while` loop and a `for` loop both compile
to the same `block` / `loop` / `branch` instructions. A `+=` and a
`= ... +` look the same. A function call from C looks the same as a
function call from JS.

Cas9 annotations recover that lost information *without* changing
the execution semantics. NB stays simple. Annotations carry
everything else.

This matters when:
  - **Round-tripping** — `nb2c` translating back to C wants to know
    whether a loop was `for`, `while`, or `do-while`. Without Cas9,
    it has to guess.
  - **Debugging** — a crash location can be traced to source line,
    function name, and language of origin.
  - **Optimization** — a backend (like `nb2verilog`) can use
    `@js-fast-path number+number` to know it's safe to synthesize a
    plain f64 adder instead of a polymorphic dispatcher.
  - **AI composition** — when AI reads NB to compose plans, semantic
    annotations let it reason at the source level rather than the
    instruction level.
  - **Provenance** — `@wasm-producer clang 18.1.3` records who
    built what, useful for reproducibility and audit.

## How tools should treat Cas9

**Producers** (translators emitting NB):
  - Emit annotations on a best-effort basis. Missing annotations are
    fine; wrong annotations are bugs.
  - Use existing flags where they apply. Add new flags only when
    existing ones don't fit.
  - Annotations describe what the source *was*, not what the NB *does*.

**Consumers** (backends reading NB):
  - Ignore unknown flags silently. Never error on an unrecognized `@`.
  - Never depend on annotation presence for correctness. NB without
    Cas9 must still execute correctly. Annotations are advisory.
  - Preserve annotations through transformations when possible. A
    backend that drops annotations breaks the round-trip story for
    everyone downstream.

**The execution layer** (cortex, kernel):
  - Skips annotation lines entirely. They cost nothing at runtime.

## Flag registry

This is the current set of canonical flags. Add new flags by extending
this document, not by inventing them silently.

### Origin flags (where the NB came from)

| Flag                | Detail format          | Emitted by      |
|---------------------|------------------------|-----------------|
| `@source-lang`      | `c` / `java` / `py` / `js` / `wasm` / `arm` | Header of every module |
| `@source-file`      | `path/to/orig.ext`     | All translators |
| `@source-line`      | `<line>` or `<line>:<col>` | All translators (per-construct) |

### Control flow flags (what construct produced these instructions)

| Flag         | Detail format          | Meaning                       |
|--------------|------------------------|-------------------------------|
| `@branch`    | `if` / `if-else` / `switch` / `ternary` | Where a branch came from |
| `@loop`      | `for` / `while` / `do-while` / `for-of` / `for-in` | Where a loop came from |
| `@compound`  | `<var> += ...` (or `-=`, `*=`, etc.) | Compound assignment |
| `@call`      | `<func-name>`          | Function call site |
| `@return`    | (none)                 | Return statement |
| `@break`     | `<depth>`              | Break out of N enclosing blocks |
| `@continue`  | `<depth>`              | Continue at N enclosing loops |

### Semantics flags (what the construct meant)

| Flag                | Detail format          | Meaning                       |
|---------------------|------------------------|-------------------------------|
| `@assignment`       | `<var>` or `<lhs>`     | Plain assignment              |
| `@declaration`      | `<var> : <type>`       | Variable declaration          |
| `@struct-access`    | `<struct>.<field>`     | Field access on a struct/object |
| `@array-access`     | `<arr>[<idx>]`         | Array indexing                |
| `@cast`             | `<from> -> <to>`       | Type coercion                 |

### Type-specialization flags (when a translator proved a fast path)

| Flag                | Detail format          | Meaning                       |
|---------------------|------------------------|-------------------------------|
| `@fast-path`        | `<types>`              | Compiler proved monomorphic types |
| `@runtime-dispatch` | (none)                 | Runtime helper called instead of inlined |
| `@types-known`      | `<types>`              | Statically inferred types     |
| `@types-unknown`    | (none)                 | Fully dynamic, runtime decides |

### Language-specific namespaces

When a flag only makes sense for one source language, prefix it with
the language name. This keeps the global namespace clean.

#### `@wasm-*` (from wasm2c2nb)

| Flag                  | Detail format          | Meaning                       |
|-----------------------|------------------------|-------------------------------|
| `@wasm-shape`         | `simple` / `oneloop` / `complex` | Original WASM control flow shape |
| `@wasm-func-index`    | `<n>`                  | Original function index in WASM module |
| `@wasm-sig`           | `<params> -> <returns>`| Original WASM type signature  |
| `@wasm-code-size`     | `<n> bytes`            | Original WASM body size       |
| `@wasm-locals`        | `<types>`              | Original WASM locals declaration |
| `@wasm-calls`         | `<func>, <func>, ...`  | What functions this WASM function called |
| `@wasm-export`        | `<name>`               | Original export name          |
| `@wasm-private`       | `<func>, ...`          | Functions present but not exported |
| `@wasm-memory`        | `<min> <max>`          | Original memory declaration   |
| `@wasm-globals`       | `<n>`                  | Number of globals             |
| `@wasm-customs`       | `<section>, ...`       | Custom sections present       |
| `@wasm-producer`      | `<tool> <version>`     | Producers custom section data |

#### `@js-*` (reserved for js2nb)

| Flag                  | Detail format          | Meaning                       |
|-----------------------|------------------------|-------------------------------|
| `@js-construct`       | `binary-add` / `member-access` / `call` / `new` / etc. | What JS construct |
| `@js-typeof`          | `number` / `string` / `object` / etc. | Statically known type, when known |
| `@js-closure`         | `captures: <var>, <var>` | Captured variables in a closure |
| `@js-this`            | `bound` / `dynamic` / `arrow` | How `this` is bound |
| `@js-shape`           | `<shape-id>`           | Object shape (hidden class) at this site |
| `@js-ic`              | `mono` / `poly` / `mega` | Inline cache state at this site |

#### `@java-*`, `@py-*`, `@arm-*`

Reserved namespaces for `java2nb`, `py2nb`, `arm2nb`. Add flags as
those translators discover what they need to record.

### Backend flags (added by backends, not translators)

| Flag                  | Detail format          | Emitted by                    |
|-----------------------|------------------------|-------------------------------|
| `@verilog-tile`       | `<tile-name>`          | nb2verilog (which tile this synthesized to) |
| `@verilog-pipeline`   | `<n> stages`           | nb2verilog (pipeline depth)   |
| `@arm-reg`            | `<register>`           | nb2arm (register allocated)   |
| `@c-decl`             | `<line>`               | nb2c (regenerated declaration) |

## Conventions for new flags

When adding a new flag:

1. **Use existing flags first.** If `@call` works, don't invent
   `@function-call`. If `@loop` works, don't invent `@iteration`.

2. **Pick a namespace.** General flags (`@call`, `@loop`) are
   language-agnostic. Language-specific flags use the language
   prefix (`@js-*`, `@wasm-*`). Backend-specific flags use the
   backend prefix (`@verilog-*`, `@arm-*`).

3. **Be specific in the detail.** `@loop while` is more useful than
   `@loop yes`. Detail should answer the question "which kind?"

4. **Document here.** New flags go in this file before they go in a
   translator. That way the registry stays the single source of truth
   and translators don't fragment.

5. **Don't over-annotate.** Every NB instruction doesn't need a flag.
   Annotate constructs (loops, branches, calls), not individual ops
   (every `add`, every `push`). The signal-to-noise ratio matters.

## Format conventions

Cas9 annotations are one line, indented to match the NB they describe:

```
fn add a b
  loc result
  // @assignment result
  get a
  get b
  add
  set result
  // @return
  get result
  ret
end
```

Multiple annotations on the same construct are separate lines:

```
  // @call _jsr_add
  // @js-construct binary-add
  // @js-fast-path number+number
  call _jsr_add
```

Header annotations (origin, lang) go at the top of a `.nb` file
before any function definitions:

```
// @source-lang js
// @source-file counter.js
// @source-line 1:1

fn _main
  ...
end
```

## What Cas9 is not

It's not a type system. NB still has `i32`, `f32`, `f64`. Annotations
describe what *was* there in source; they don't constrain what NB does.

It's not a security model. Annotations are unverified — a translator
can lie, a producer can omit. Anything that requires verified properties
needs a real mechanism, not annotations.

It's not required. NB without annotations executes identically to NB
with them. The system degrades gracefully when annotations are absent
or unrecognized.

It's not a debugger. It's *information* a debugger can use, but
debugging itself is a separate tool.

## Future directions

Things this convention enables that aren't built yet:

- **Cas9-aware nb2c** — round-trip C → NB → C with structure preserved
  (`@loop while` becomes `while`, not a synthesized `for`)
- **Cas9-aware debugger** — break on construct ("break at every JS
  function call"), not just at NB instruction
- **Cas9-aware optimizer** — backends that fuse or specialize based on
  `@fast-path` annotations
- **Cas9-aware AI** — plans composed over NB are easier to reason about
  with semantic annotations than without
- **Cas9 statistics** — count how many `@runtime-dispatch` sites a JS
  module has; high count means slow code, opportunity to optimize
