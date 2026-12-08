# js2nb — sketch

A direct JavaScript → NB compiler. Skips QuickJS-via-WASM. Tries to be the
smallest defensible thing that can run real JS.

This is a sketch, not a spec. The hard parts are flagged honestly. Some of
them aren't solved here — they're scoped to versions.

## Scope by version

**v0.1 — "JS without the hard parts."** Numbers, strings, booleans, undefined.
`function`, `return`, `if/else`, `while`, `for`, `let`, `const`. Arithmetic,
comparison, logical ops. Function calls. Arrays as fixed-layout, no growth.
Strings as immutable byte sequences. No closures yet (functions are top-level
only). No objects. No prototypes. No `this`. No `eval`. No exceptions. No
regex. No `Date`, `Math`, `JSON` (or stub them as host calls).

That's enough to run the kind of JS that's a calculator, a small parser,
a simple game loop. About 30% of practical JS code. Probably 6-8 weeks.

**v0.2 — "Closures + objects."** Closures with captured variables. Plain
objects (no prototypes — just bags of named fields). Method calls (`obj.foo()`
where `foo` is a function field). Arrays grow dynamically. Strings concat.
`typeof`. Probably +4 weeks on top of v0.1.

**v0.3 — "Prototypes + GC."** Prototype chains. `new`. `class` syntax (which
is sugar over prototypes). Mark-and-sweep GC for objects/closures. `this`
binding rules. `Array.prototype.*` and `String.prototype.*` as built-ins.
+6-8 weeks.

**v0.4 — "Exceptions."** `try/catch/finally`, `throw`. Requires unwinding,
which means either two-pass codegen (collect handlers, emit branches) or a
host-managed handler stack. +3-4 weeks.

**v0.5 — "Eval + Function constructor."** Now js2nb has to be available at
runtime, not just at compile time. Either ship the compiler as a NEos
module that runs on NB itself (self-hosted) or do without `eval`. For most
use cases v0.5 is skippable.

**Not on the roadmap (probably never): regex JIT, async/await
(use callbacks), generators, Proxy, Symbol beyond well-known ones, BigInt.**
These are doable, but they add huge surface for marginal value. If a target
needs them, port that target via QuickJS instead.

---

## The shape of the runtime

NB has `i32`, `f32`, `f64`. JS has one number type (f64) and a bag of others
(string, boolean, undefined, null, object, function). They have to coexist.

### Tagged values

Every JS value is **64 bits** in memory, stored as two NB i32 slots
(low, high). The encoding uses NaN-boxing on f64:

```
f64 normal:    actual IEEE 754 double, any value where (high & 0x7FF80000) != 0x7FF80000
NaN-boxed tag: high half top 13 bits = 0xFFF8 (a quiet NaN), bottom bits classify:
  high=0xFFF80001 → undefined (low ignored)
  high=0xFFF80002 → null
  high=0xFFF80003 → false
  high=0xFFF80004 → true
  high=0xFFF80005 → string  (low = address of string header)
  high=0xFFF80006 → object  (low = address of object header)
  high=0xFFF80007 → function (low = address of function header)
  high=0xFFF80008 → array   (low = address of array header)
```

Why NaN-boxing: f64 has ~2^52 NaN bit patterns that all behave identically
as numbers. We hijack them as type tags. Numbers get full 64-bit precision
with zero overhead. Pointers fit in the low half (NEos addresses are 32-bit
in current Pi-3B + browser-NEos).

This is what V8 used to do (they've since moved to pointer-tagging, but
NaN-boxing is the right starting point — simpler, no alignment constraints).

### Stack representation

NB stack slots are i32. A JS value on the stack takes **two slots**: low
first, then high. So `push 0` `push 0x7FF80001` puts `undefined` on the
stack.

This doubles stack churn vs. monomorphic NB code. Acceptable cost.

### Types as runtime tags

Almost every JS operation needs a type check. `a + b` could be number+number
(fast path: f64 add), string+string (concat), string+number (coerce + concat),
or assorted object dances.

The compiler emits this pattern for every binary op:

```
; a + b, a and b on stack as 4 slots [a_lo, a_hi, b_lo, b_hi]
call __js_add        ; host or NB function, dispatches on tags, returns 2 slots
```

`__js_add` is a NB function in a `js_runtime` module. It does the type
dispatch in NB code. Slow but correct.

**Optimization for v0.6+**: type inference. If the compiler can prove `a`
and `b` are both numbers (because they came from `let n = 5` and `let m = 7`
and were never reassigned to non-numbers), emit direct `dadd` instead of
`call __js_add`. This is the "inline cache" idea from real JS engines, but
done at compile time when possible. JS code that's actually
monomorphic (most loops, most arithmetic) gets close to native speed.

### Memory layout for objects

```
Object header (12 bytes):
  +0: type tag      (i32, = TAG_OBJECT marker)
  +4: shape ptr     (i32, → shape descriptor)
  +8: storage ptr   (i32, → field array)

Shape descriptor (cached, shared between objects with same field order):
  +0: field count   (i32)
  +4: parent shape  (i32, → previous shape before adding last field, or 0)
  +8: field name    (i32, string ptr)
  +12: field offset (i32, in storage)

Storage:
  An array of values (8 bytes each). Field at offset N lives at storage+N*8.
```

This is a **shape tree** (also called hidden classes / maps in V8 / SpiderMonkey).
When you do `obj.x = 5; obj.y = 6`, the object transitions through shapes:
  shape0 (empty) → shape1 (has x) → shape2 (has x, y)

Two objects created the same way share shapes. Field lookup becomes:
  1. Read object's shape ptr
  2. Walk shape's field list to find offset
  3. Read storage[offset]

With inline caching: remember "last time, shape was X, offset was 16." Next
time, check if shape == X, jump straight to offset 16. Fast path is 3-4
NB instructions.

For v0.2-0.3 we can skip the IC and just walk the shape every time. Still
much faster than naive hash-table lookup.

### Strings

JS strings are immutable, indexable by code unit (UTF-16), comparable.

```
String header (8 + N bytes):
  +0: length (i32, in UTF-16 code units)
  +4: hash   (i32, lazy, 0 = uncomputed)
  +8: data   (UTF-16 LE, length*2 bytes)
```

UTF-16 because JS strings are spec'd as UTF-16. Conversion to/from UTF-8 at
host boundaries (host functions take UTF-8, JS strings store UTF-16).

Concat: allocate new string of combined length, memcpy both halves. Old
strings stay live until GC. Don't try to be clever with ropes in v0.2 —
they help one benchmark and make everything else worse.

Interning: short strings (≤16 chars) get interned in a hashtable so equality
becomes pointer compare. Big enough win to be worth ~50 lines of NB.

### Closures

A closure is a function pointer + captured environment.

```
Closure header (16 + N*8 bytes):
  +0: type tag      (= TAG_FUNCTION)
  +4: code ptr      (i32, → NB function for this closure body)
  +8: env count     (i32, number of captured vars)
  +12: arity        (i32, declared parameter count)
  +16: env[0]       (8 bytes, captured value)
  +24: env[1]
   ...
```

When the compiler sees `let counter = (() => { let c = 0; return () => ++c; })()`,
it:
  1. Hoists the inner function body to a top-level NB function `__cls_42`
  2. At the IIFE call site, allocates a closure with `code=__cls_42`,
     env count = 1, env[0] = address of `c` (boxed in a heap cell so the
     inner function can mutate it)
  3. The inner function's NB body reads its captured vars from
     `env[0]`, `env[1]`, ... via `closure_get_env(N)` which is a host or
     runtime function that reads from the closure's environment array

GC has to know about closures: they're roots that point into the env array
of cells, each of which may point to other JS values. Standard mark phase
walks them.

### Arrays

JS arrays are objects with integer keys plus length tracking. For v0.1,
a fixed-layout dense array:

```
Array header (16 bytes):
  +0: type tag    (= TAG_ARRAY)
  +4: length      (i32)
  +8: capacity    (i32)
  +12: storage ptr (i32, → contiguous block of values)
```

For v0.2+, when a user does `a[100] = x` on a length-3 array, the array
becomes "holey" — engines like V8 transition the array to a sparser
representation. v0.2 can just resize-and-fill-with-undefined; transition
to sparse only if it becomes a problem.

### Garbage collection

v0.1: **no GC.** Allocate from a bump pointer. When the bump area fills,
panic. Workable for short-running programs; useless for anything real.

v0.2: **stop-the-world mark-and-sweep.**
  - Roots: globals, current call stack's local slots, registers (none — NB
    is a stack machine, so just the eval stack).
  - Mark: walk roots, follow pointers (every value has a known type from
    its tag, so we know which fields to follow), mark live cells.
  - Sweep: free cells, coalesce free space.

Triggering GC: when bump pointer crosses a watermark. Tunable.

Walking the eval stack is the tricky part. NB's stack contains both raw
i32s (loop counters, addresses, etc.) and JS values (which span 2 slots).
The compiler needs to emit a **safepoint table**: at each call site, what's
the layout of live values on the stack? GC only runs at call boundaries, so
it can read this table.

This is real work. Maybe a week of v0.2's time goes to "make GC actually
correct."

v0.3+: **generational.** Most objects die young. Allocating a young
generation in a small bump area, copying survivors to old generation, is
~3x faster on real JS workloads. Worth it once GC pause becomes noticeable.

---

## Compilation strategy

### Pipeline shape

```
JS source
  ↓ lex
tokens
  ↓ parse
AST (estree-ish)
  ↓ desugar (class → prototype, => → function, etc.)
canonical AST
  ↓ scope analysis (which vars are captured, which are local, hoisting)
annotated AST
  ↓ codegen
NB text
  ↓ nbasm
.nb (compiled)
```

### Lexer / parser

Use a small handwritten recursive descent parser. Don't pull in
acorn/esprima — they're huge and bring assumptions you don't need. The
spec is big but the practical subset is manageable.

Reference: QuickJS's parser is ~3K lines of C. js2nb's parser, written
in something self-hosting (let's say C, then run through c2nb), is
probably ~2K lines for v0.1's subset. Maybe 4K for v0.3.

Yes — **the compiler itself goes through c2nb**. js2nb is a NEos module
written in C, compiled to NB, runs inside NEos. That's the right shape:
makes self-hosting natural, keeps the system "just modules."

### Scope analysis

Walk the AST, for each function determine:
  - List of locals (var/let/const)
  - List of captured vars (used here, declared in outer scope)
  - List of vars that need to be heap-boxed (mutated by inner closures)
  - Hoisted `var` and function declarations

The "needs to be heap-boxed" check is the trick that makes closures work
without retaining whole frames. If a var is captured but only read, it
can stay on the stack and the closure copies its value at creation time.
If it's captured and written, it has to live on the heap so all closures
share the cell.

### Codegen — example

JS:
```js
function add(a, b) {
  return a + b;
}
let x = add(3.0, 4.0);
```

After scope analysis: `add` is a top-level function with 2 params, no
captures. `x` is a top-level let.

Generated NB (with `_jsr_add` being the runtime add helper):
```
; ─── function: add (2 params, returns 1 value as 2 slots) ───
fn add a_lo a_hi b_lo b_hi
  loc result_lo
  loc result_hi
  get a_lo
  get a_hi
  get b_lo
  get b_hi
  call _jsr_add        ; pops 4, pushes 2
  set result_hi
  set result_lo
  get result_lo
  get result_hi
  ret
end

; ─── top-level: let x = add(3.0, 4.0) ───
fn _main
  loc x_lo
  loc x_hi
  ; push 3.0 as f64 (low, high halves)
  push 0x00000000      ; low half of 3.0
  push 0x40080000      ; high half of 3.0
  ; push 4.0
  push 0x00000000
  push 0x40100000
  call add
  set x_hi
  set x_lo
  ret
end
```

The runtime helper `_jsr_add` lives in `js_runtime.nb`:

```
fn _jsr_add a_lo a_hi b_lo b_hi
  loc tmp
  ; check if both are numbers (high half top 13 bits != 0xFFF8)
  get a_hi
  push 0x7FF80000
  and
  push 0x7FF80000
  eq
  brnz a_is_special      ; a is undefined/null/string/etc

  get b_hi
  push 0x7FF80000
  and
  push 0x7FF80000
  eq
  brnz b_is_special

  ; both numbers — fast path
  ; reconstruct doubles and add
  get a_lo
  get a_hi
  ; (NB needs a way to bit-cast 2 i32s to f64; assume ji2d / two-i32-to-f64
  ;  exists or is implemented via memory store-then-dload)
  ji2d
  get b_lo
  get b_hi
  ji2d
  dadd
  ; bit-cast result back to 2 i32s
  jd2i_pair             ; pushes high, low
  ret

label a_is_special
  ; ... handle string concat, undefined → NaN, etc.
  ; calls _jsr_to_primitive, then _jsr_add_strings, etc.
  ; (full body is ~80 lines)
end
```

The bit-casts `ji2d` and `jd2i_pair` are ops that don't exist in NB
today — they'd need to be added, OR done via a tiny scratch buffer:

```
; "ji2d": [lo, hi] on stack → f64 on stack
push <scratch_addr>
get a_lo                 ; oops, need to move things — easier with proper bitcast op
```

Probably simpler to just **add `ji2d` and `jd2i_pair` to NB** as primitives.
They're free at the FPGA level (it's the same wire), and the alternative is
a memory round-trip on every numeric op.

This is the kind of thing where adding a small primitive to NB is worth it
because of how often it's used. Same way x86 added MMX/SSE — heavy users
deserve dedicated ops.

### Why through C-then-c2nb instead of direct AST→NB?

Three reasons:
  1. **c2nb is debugged.** Reusing it means JS-bugs don't compound NB-bugs.
  2. **The runtime is naturally written in C.** Tagged value ops, GC, the
     parser itself — all comfortable in C, not pleasant in NB text.
  3. **The compiled artifact is the same.** From NEos's view, js2nb produces
     a `.nb` file like any other module. No special handling needed.

Direct codegen-to-NB-text is also possible but adds a layer to debug. Through
C means the compiler is "C code that emits JS-runtime calls," which is the
same shape as a Lua-to-C transpiler or a Scheme-to-C translator — well-trodden
ground.

---

## What this looks like in NEos

```
modules/
  js2nb.nb         ← the compiler. Exports js2nb_compile(src_addr, src_len) → nb_addr, nb_len
  js_runtime.nb    ← the runtime. Exports _jsr_add, _jsr_lookup, _jsr_alloc, etc.
  js_gc.nb         ← the GC. Exports gc_alloc, gc_collect, gc_mark_root, etc.
```

User flow:
  1. User writes `myapp.js`
  2. NEos sees `.js` extension, dispatches to `js2nb` module
  3. `js2nb_compile` returns NB source
  4. NB source goes through `nbasm` → bytecode
  5. Module loads, links against `js_runtime` and `js_gc`
  6. Runs

The `js_runtime` and `js_gc` modules are dependencies. Every JS-derived
module's manifest says `requires: js_runtime, js_gc`. Just like every C
module says `requires: libcshim`.

For browser-NEos, the same pipeline runs in the browser (since the whole
NEos is in the browser tab). For Pi-NEos, same pipeline on Pi.

---

## Honest cost estimate

Ranges, not points, because guessing alone-time is unreliable.

| Phase | Description | Time |
|-------|-------------|------|
| v0.1 | Lex/parse, simple codegen, fixed values, no GC | 6-10 weeks |
| v0.2 | Closures, objects, arrays, mark-sweep GC | 4-6 weeks |
| v0.3 | Prototypes, classes, full prototype chain, this binding | 6-8 weeks |
| v0.4 | Exceptions | 2-4 weeks |
| Built-ins | Math, JSON, Array.proto.*, String.proto.*, Date | 4-6 weeks (parallel) |
| Polish | Bug fixes, real JS programs, performance tuning | open-ended |

Total to "runs most non-async JS, slowly": ~6 months solo.

A good comparison is **QuickJS itself**: Bellard wrote it in maybe 6
months as one-author work, and it's the gold standard for "small JS
engine that runs real JS." js2nb won't beat that. But it doesn't have to —
it has to **integrate with NEos's module system and trampoline**, which
QuickJS-via-WASM doesn't.

---

## When js2nb wins vs. QuickJS-via-WASM

**QuickJS-via-WASM wins when:** you want JS support fast, with minimal
new code, leveraging Bellard's testing. Once wasm2c2nb v1 lands, this is
~weeks of work, not months. The result is "good JS support" sandboxed
inside a WASM blob.

**js2nb wins when:** you want JS values to compose with NEos modules
directly. A JS function should be able to call any NEos host function,
pass an array to a C-derived module, receive a result — without crossing
a WASM/host boundary. js2nb's compiled output IS native NB; everything
composes.

Concretely: in QuickJS-via-WASM, calling a NEos module from JS goes
JS → QuickJS → WASM/NB boundary → NB. In js2nb, JS → NB. No boundary.

This matters for the *AI-writes-plans* future: if AI is composing plans
that use both JS-defined and C-defined modules, you don't want a fat
bridge between them. You want them both speaking native NB.

---

## My honest recommendation for ordering

Given everything else competing for attention:

1. **Don't start js2nb until wasm2c2nb v1 is solid.** Same problem (NB
   doesn't have what real-runtime code needs — memory, calls, globals,
   indirect calls); fix it once for both.

2. **Once wasm2c2nb v1 lands**, pull QuickJS through it as the FIRST JS
   answer. You get JS in a few weeks. You learn what real JS programs
   need from your runtime. That informs js2nb's design.

3. **js2nb v0.1 starts when QuickJS-on-NEos is running but inadequate**
   for some specific reason — most likely "the boundary cost between JS
   and other NEos modules is too high for what we want to do."

4. js2nb is then a 6-month project that you start with eyes open about
   what JS actually does in practice.

The temptation is to start js2nb now because it's cooler. The discipline
is to do the leverage work first (wasm2c2nb v1) and let real demand pull
js2nb into existence rather than building it speculatively.

But — sketch is here. When the time comes, this is the rough shape.
