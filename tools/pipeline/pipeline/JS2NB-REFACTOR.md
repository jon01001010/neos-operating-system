# js2nb refactor: monolith → three stages

As of this snapshot, the JavaScript front end exists in two forms:

## Monolith (still present, kept for reference)

`js2nb.js` (2338 lines, v0.4) does lex + parse + type-infer + emit
in one file. Reached numeric, strings, objects (with shapes),
strings-in-objects, and arrays. 31/31 end-to-end tests passing
through nbasm + nb2arm + qemu.

Kept for reference and for any environment that wants a single-file
translator. Not used in the new canonical path.

## Three-stage pipeline (canonical going forward)

```
foo.js  ──js2pars──▶  foo.pars  ──parstype──▶  foo.pars.typed  ──pars2nb──▶  foo.nb
        (parse)               (type infer)              (emit)
```

| Tool         | Lines | Job                                                     |
|--------------|-------|---------------------------------------------------------|
| `js2pars.js` | 693   | JS source → JSON AST. ESTree-ish. Source-loc tracking, JSDoc capture. |
| `parstype.js`| 631   | JSON AST → typed JSON AST. Usage-evidence + iterative cross-function inference. |
| `pars2nb.js` | 953   | typed JSON AST → NB text. Pure code generator.          |

Same 31/31 end-to-end coverage as the monolith. Output is byte-compatible
with what `js2nb.js` produces (same Cas9 conventions, same call signatures,
same headers).

### Why split

The monolith's regex-based type inference kept colliding with parsing.
Each new feature added a layer: prescan locals, prescan params, prescan
return types, plus a fixed-point iteration. The string-vs-array
ambiguity in v0.4 surfaced the limit — params that use `.length` and
`[i]` are syntactically identical between strings and arrays, and the
regex couldn't tell.

In the three-stage pipeline:
- **Parsing** doesn't need types.
- **Type inference** operates on the AST, with proper usage-evidence
  walking and call-site propagation. Converges in 2-3 iterations.
- **Emission** consumes a fully-typed AST. Each AST node maps to NB
  ops with no surprises.

Each phase is independently testable. `node js2pars foo.js | jq` is
useful by itself.

### Usage

```sh
# Three stages piped together
node js2pars.js prog.js | node parstype.js | node pars2nb.js > prog.nb

# Or with intermediate files (handy for debugging)
node js2pars.js  prog.js          > prog.pars
node parstype.js prog.pars        > prog.pars.typed
node pars2nb.js  prog.pars.typed  > prog.nb
```

### What's next

Cross-language pipeline reached v1.13 in this session:

- **v1.13** closed the output gap. **`console.log()` now prints on
  NEos.** A JS-authored module can produce visible serial output when
  loaded.

  **What was added to pars2nb:**

  1. **`console.log()` detection** in MethodCall handling.
     - `console.log("string literal")` → records the literal in a
       cstring pool, emits `push __cstr_<id>__; call host_print_str`
     - `console.log(<int expr>)` → emits expression then
       `call host_print`

  2. **Init-function generation.** After all functions are emitted,
     pars2nb assigns each cstring a memory offset (starting at byte
     256 in the module's memory window), generates a `<module>_init`
     function that writes each byte via `push addr; push byte;
     store8`, NUL-terminates, then rewrites the `__cstr_<id>__`
     placeholders in the emitted code with the real offsets.

  3. **`--entry=<fn>` CLI flag.** Pars2nb appends a `call <fn>` to
     the end of the init function so a fresh-loaded module actually
     runs its main code at module load time. The `// init: <module>_init`
     header tells nb_parse to invoke it.

  4. **`host_print` and `host_printnum` added** to EXTERN_SIGS table
     so void return type flows correctly through emitDrop.

  **Verified live on NEos:**

  Wrote `hello.js`:
  ```js
  function hello_run() {
    console.log("hello, world");
    console.log(42);
  }
  ```

  Built with:
  ```sh
  node acorn2pars.js hello.js | node parstype.js | \
    node pars2nb.js --module=hello --entry=hello_run > hello.nb
  ```

  The emitted .nb declares `// init: hello_init`, `// extern void
  host_print(i32)`, `// extern void host_print_str(i32)`. The init
  function writes "hello, world\0" byte-by-byte into module memory
  starting at offset 256, then calls `hello_run`. `hello_run`'s
  console.log lowers to `push 256; call host_print_str` (string) and
  `push 42; call host_print` (int).

  Booted under qemu-system-aarch64 -M raspi3b. **Boot log shows the
  actual output:**

  ```
  [sdload]   hello ... ok
  [sdload]   hello exports 3 functions
  hello, world
  42
  ```

  **JavaScript source running on a bare-metal Pi 3B emulation,
  producing visible output via the substrate's host_log module.**

  **Gap 5 from the audit closed.** The "no string output method"
  problem from the audit is solved for literal strings; computed
  strings still need substrate-side js_string.nb work.

  **The path that's now traversable:**

  ```
  hello.js
    │
    ▼ acorn → ESTree
    │
    ▼ .pars JSON
    │
    ▼ typed .pars (parstype)
    │
    ▼ NEos .nb with cstring init + entry call
    │
    ▼ FAT32 SD image (mkfs.fat, mcopy)
    │
    ▼ qemu-system-aarch64 -M raspi3b
    │
    ▼ NEos kernel: fatfs mount, nb_parse, extern resolution,
    │              init function execution
    │
  "hello, world" + "42" out the UART
  ```

Total: **175/175** off-device tests still passing. Plus **first JS-
authored output visible on the device** ("hello, world" and "42").

Examples shipped: `pipeline/examples-neos/{hello.js, hello.nb}` plus
updated README.

### What this opens

Now that output works, the pipeline can produce **observable** programs
on NEos. Up to this version, modules loaded and registered but
visibility was through `[sdload]   foo exports N functions` log lines
only. Now a pipeline module's actual behavior is reachable from JS.

This is enough surface for a meaningful round of demos:

- Number formatting (lower a JS function that prints a sequence)
- Math computations with logged steps
- Simple state machines that print transitions
- A clock that prints the current `host_time_ms()`

What's NOT yet done (in priority order):
- Substrate-side js_string.nb (gap 3) — computed strings, concat,
  string vars in console.log
- Tree-sitter for C / Java / Rust / Go
- A real NEos app from JS — registering via `// app-type:` /
  `// app-shortcut:` headers, drawing via host_draw_*
- Cortex calling pipeline-produced modules
- `s.split` / `s.replace`, async, exceptions, regex capture groups

- **v1.12** added **`css2pars.js`** — CSS becomes a NEos UI module via
  the same pipeline that handles JS and Python.

  **What this is:** CSS, the world's most widely-known UI declaration
  language, now lowers to `.nb` modules NEos can load and render with.
  A CSS file becomes a module exposing a getter per declaration plus a
  render function that emits the right `host_draw_*` calls.

  **Lowering:**
  - Each rule `.foo { prop: val; ... }` produces:
    - `foo_<prop>() → i32` getters returning resolved color/length values
    - `foo_render(x, y)` (when bg is set): calls `host_draw_fill(r,g,b)`
      then `host_draw_rect(x, y, w, h)`
  - Width/height baked in if set in CSS, else passed as render parameters
  - Colors normalized to packed RGB integers (named, `#rgb`, `#rrggbb`, `rgb()`)
  - Padding / margin expanded to four getters (top, right, bottom, left)

  **Verified live on NEos (qemu-system-aarch64):**

  ```
  [fatfs] mounted, FAT type: FAT32
  [sdload] found 1 .nb files in /modules
  [sdload]   theme ... ok
  [sdload]   theme exports 21 functions
  ```

  A `theme.css` with three rules (.card, .title, .button) compiled to
  a 7199-byte `.nb` exposing 21 functions covering all properties +
  render functions for the two rules with backgrounds.

  **Bugs found and fixed during this work:**

  1. **`emitDrop(t)` was unconditionally emitting `drop` after every
     expression statement.** When the expression was a void-returning
     call (`host_draw_fill(255, 255, 255)` as a statement), this
     emitted a bogus drop that desynced the stack tracker in nb2arm,
     causing later operations to use `w-1` (invalid register index).
     Fixed: emitDrop now returns silently when `t === 'void'`.

  2. **Extern call return type was always `'i32'`** even for void
     externs. The `Call` case now consults `EXTERN_SIGS` to know
     whether the extern returns a value. Required hoisting
     `EXTERN_SIGS` to before the emit loop runs (it was defined later,
     after function emission, so the lookup was undefined when
     emitExpr needed it).

  3. **CSS render function param indexing.** The `Identifier` AST node
     for `x` / `y` parameters resolved correctly through varTable; the
     register-allocation bug above was masking this and went away once
     the stack-drop bug was fixed.

  **The pipeline now accepts six input languages:** JavaScript (via
  acorn), Python, JSON, HTML (parse5), CSS (postcss), and the legacy
  hand-written js2pars as fallback. All converge on the same `.pars`
  shape and produce NEos-compatible `.nb` files.

  Examples shipped: `pipeline/examples-css/{theme.css, theme.nb, README.md}`.

Total: **175/175** off-device tests still passing. Plus **CSS → NEos
loads cleanly** with all 21 exports registered.

### The bigger picture this opens

CSS is now a substrate-targeting language. Combined with a future
html2pars (using the existing html2json work as the front), the
pipeline becomes a **full web stack pointed at NEos**:

- HTML → `.pars` (structure)
- CSS → `.pars` (style)
- JS → `.pars` (behavior — already works)

All three lower to `.nb` modules that load on the same kernel,
cross-call each other via the kernel function registry, and render via
the existing `canvas.nb` / `wm.nb` / `desktop.nb` substrate modules.

The substrate gains the world's most-known UI authoring stack without
having to invent or implement any of it. The pipeline supplies the
translation; the substrate supplies the rendering primitives; CSS,
HTML, JS supply the syntax everyone already knows.

What's NOT yet done (in priority order):
- html2pars (already have html2json; lower to a render function the
  same way css2pars does)
- CSS `:hover` / `:active` pseudo-states (substrate event-state hooks)
- Multi-selector rules (`.foo, .bar`) emitting one shared body
- Descendant combinators (`.card h1`) — needs scoped function naming
- Flex layout (substrate would need a layout engine, or we lower to absolute coords)
- Tree-sitter for C / Java / Rust / Go
- Cortex calling pipeline-produced modules
- `s.split` / `s.replace`, async, exceptions, regex capture groups

- **v1.11** is the moment the pipeline meets the substrate. Pipeline-
  produced `.nb` modules now load directly on a running NEos kernel
  under QEMU.

  **What was added to pars2nb:**

  1. **NEos-compatible header block** at the top of every emitted .nb:
     ```
     // name: <module>
     // version: 1
     // category: <app|data|system|...>
     // description: <text>
     // public: <fn1 fn2 fn3>
     // memory: 1
     // requires: <list>
     // init:
     // host: <list>
     ```
     `nb_parse` in NEos reads these to identify the module, register
     its exports, and wire its dependencies.

  2. **Extern declarations** for every cross-module call:
     ```
     // extern i32 arr_new(i32)
     // extern void arr_push(i32, i32)
     // extern i32 arr_get(i32, i32)
     ```
     NEos's binding builder walks these and calls
     `kernel_find_function_owner(name)` to resolve each one to the
     loaded module that exports it.

  3. **CLI flags** for module metadata: `--module=foo`,
     `--category=app`, `--description="..."`, `--version=N`. With no
     flags, the module name derives from the source file's basename.

  **End-to-end verified on a live NEos kernel under QEMU:**

  Built a FAT32 SD image with substrate modules (`alloc.nb`, `array.nb`)
  plus two pipeline-produced modules (`guaranteed.nb` from
  `guaranteed.js`, `calc_demo.nb` from `calc_demo.js`). Booted under
  `qemu-system-aarch64 -M raspi3b` with `-drive if=sd,...`. Boot log:

  ```
  [fatfs] mounted, FAT type: FAT32
  [sdload] found 4 .nb files in /modules
  [sdload]   alloc      ... ok
  [sdload]   array      ... ok
  [sdload]   guaranteed ... ok
  [sdload]   calc_demo  ... ok
  [sdload] 4/4 modules loaded from SD
  [sdload]   guaranteed exports 3 functions
  [sdload]   calc_demo  exports 3 functions
  ```

  `calc_demo` cross-calls `arr_new`, `arr_push`, `arr_get`, `arr_len`
  in `array.nb`. The kernel's `kernel_find_function_owner` resolves
  each call site to `array.nb`'s exported functions. The pipeline-
  produced module integrates with substrate modules exactly the same
  way substrate modules integrate with each other.

  Examples shipped: `pipeline/examples-neos/{guaranteed.js,
  guaranteed.nb, calc_demo.js, calc_demo.nb, README.md}`.

Total: **175/175** off-device tests still passing. Plus **4/4 modules
loaded on real NEos** (2 substrate dependencies + 2 pipeline-produced).
No regressions.

### The architectural moment

The off-device pipeline and the on-device substrate are now the same
system. Pipeline `.nb` output drops onto NEos with no translation step,
no adapter layer, no conversion — it's the same file format,
the same opcode set, the same headers, the same extern convention.

What this unlocks:
- Any program the pipeline can compile becomes a NEos module
- Substrate modules and pipeline-produced modules cross-call each
  other transparently
- The "all to NB" ambition now has a working end-to-end demonstration
- Cortex's plans, when they target pipeline output, will produce
  modules that load on the same kernel that runs Cortex

The thing we've been building toward for sessions is now live.

### Substrate convergence (unchanged from v1.8)

| Substrate module | Pipeline shim       | What it provides            |
|------------------|---------------------|-----------------------------|
| `alloc.nb`       | `alloc_shim.c`      | `mem_alloc`                 |
| `arr.nb`         | `array_shim.c`      | array ops                   |
| `memcpy.nb`      | `substrate_shim.c`  | `mcpy`, `mcmp`              |
| `string.nb`      | `substrate_shim.c`  | `mset`, `str_len`, `atoi`   |
| `fmt.nb`         | `substrate_shim.c`  | `fmt_int`, `fmt_float`      |
| `hash.nb`        | `hash_shim.c`       | `map_*`, `hash_*`           |
| `json.nb`        | `json_shim.c`       | `json_parse`, `json_*`      |
| `regex.nb`       | `regex_shim.c`      | `rx_match`, `rx_find`       |
| `(host)`         | `closure_shim.c`    | `host_call_by_name`         |
| `js_string`*     | `js_runtime.c`      | `host_js_str_*`             |

*not yet a real substrate module; future opportunity. Note that for
device runs, the substrate's own implementations are used — the shims
exist for off-device testing only.

What's NOT yet done (in priority order):
- Tree-sitter for C / Java / Rust / Go (one walker per language)
- Cortex calling pipeline-produced modules from device-side plans
- More substantial pipeline modules running on NEos (a small app
  with UI bindings via host_draw_*, an actual NEos app entry)
- `s.split` / `s.replace`, async via `task.nb`, exceptions via
  `signal.nb`, regex capture groups, substrate-side `js_string.nb`

- **v1.10** added **`acorn2pars.js`** — a drop-in replacement for
  `js2pars.js` built on the `acorn` ESTree parser. Roughly **1500 lines
  of hand-written JS parser replaced with ~440 lines of tree-walker.**

  **What this is:** acorn is the reference ESTree-emitting JavaScript
  parser (~5K stars, used by webpack, rollup, babel core, escodegen,
  etc.). It accepts full ES2022+ and emits a standard AST shape we walk
  into our own `.pars` JSON shape. Same architectural move as parse5
  (HTML) and postcss (CSS) in v1.9: delegate parsing to a battle-tested
  library, keep ownership of the .pars → NB lowering work that's
  actually ours.

  **Bit-for-bit parity** with `js2pars.js`: **175/175 tests pass** via
  acorn, same as via the hand-written parser. Parity established by
  running every test through both parsers and confirming identical
  qemu output (282/282 parity invocations: 141 tests × 2 parsers).

  **Five bugs fixed during the migration** (shape mismatches between
  ESTree's standard names and the conventions our pars2nb expects):

  1. **`ConditionalExpression` → `Ternary`** must use `then`/`else`,
     not `consequent`/`alternate` (ESTree's standard names). pars2nb
     reads `node.then` for the consequent branch.
  2. **`NewExpression`** must use `className`, not `callee`. Different
     from `CallExpression` which does use `callee`.
  3. **`ObjectLiteral` property** must use `name`, not `key`, plus
     needs a `shorthand` field. pars2nb reads `prop.name` for the
     property name and uses `shorthand` to decide whether to emit
     concise object syntax in serialization.
  4. **Static field initializer** in `ClassDeclaration` must use
     `value`, not `init`. parstype reads `sf.value.type` in
     `MemberAccess` typing when resolving static-field references.
  5. **`instanceof`** must become an `InstanceOf` node with `value`
     + `className` fields, not a `BinaryOp` with `op:"instanceof"`.
     pars2nb has special handling for InstanceOf (walks the class
     hierarchy via `parent` chain) that wouldn't trigger on a generic
     BinaryOp.

  **JSDoc preservation** via acorn's `onComment` callback. The walker
  collects `/** ... */` blocks in source order, indexed by end-offset;
  when emitting a FunctionDeclaration or ClassDeclaration, it looks up
  the immediately-preceding JSDoc block (allowing only whitespace
  between) and attaches it as the `jsdoc` field. parstype reads
  `@param {number[]} a` to type a parameter as `arr`.

  **Tangible new capability from the swap:** template literals work.
  `js2pars.js` rejected them outright (`throw new Error("template
  literals unsupported")`). `acorn2pars.js` parses them and lowers them
  to string concatenation:
  ```js
  let msg = `hello, ${name}!`;     // → "hello, " + name + "!"
  ```
  Verified end-to-end on a new `jmodern.js` test — qemu output: 13.

  **What else acorn handles that js2pars didn't:** destructuring,
  spread, optional chaining (`?.`), nullish coalescing (`??`), async
  syntax, classes with private fields (`#`), static blocks, dynamic
  imports, numeric separators, etc. **Parsing them now costs zero
  extra code**; what's still needed is `pars2nb` lowering for each
  construct as we want to use it. The parser side is solved.

  **Both parsers shipped.** `js2pars.js` is kept in the pipeline as
  the original (no npm dependency, fully self-contained). `acorn2pars.js`
  is the recommended primary. Off-device users with `npm install` get
  the modern path; users who can't install npm packages still have the
  hand-written fallback.

Total: **175/175** end-to-end tests passing with `acorn2pars`. No
regressions. New parser is the default going forward.

### Substrate convergence (unchanged from v1.8)

| Substrate module | Pipeline shim       | What it provides            |
|------------------|---------------------|-----------------------------|
| `alloc.nb`       | `alloc_shim.c`      | `mem_alloc`                 |
| `arr.nb`         | `array_shim.c`      | array ops                   |
| `memcpy.nb`      | `substrate_shim.c`  | `mcpy`, `mcmp`              |
| `string.nb`      | `substrate_shim.c`  | `mset`, `str_len`, `atoi`   |
| `fmt.nb`         | `substrate_shim.c`  | `fmt_int`, `fmt_float`      |
| `hash.nb`        | `hash_shim.c`       | `map_*`, `hash_*`           |
| `json.nb`        | `json_shim.c`       | `json_parse`, `json_*`      |
| `regex.nb`       | `regex_shim.c`      | `rx_match`, `rx_find`       |
| `(host)`         | `closure_shim.c`    | `host_call_by_name`         |
| `js_string`*     | `js_runtime.c`      | `host_js_str_*`             |

*not yet a real substrate module; future opportunity

### Off-device dependencies (v1.10)

| Package  | Used by             | Replaces                           |
|----------|---------------------|------------------------------------|
| acorn    | acorn2pars.js       | ~1500 lines of hand-written parser |
| parse5   | html2json.js        | a hand-written HTML5 parser        |
| postcss  | css2json.js         | a hand-written CSS parser          |

On-device versions of these don't exist yet on NEos. The off-device
pipeline races ahead; on-device port catches up at substrate pace.

What's NOT yet done (in priority order):
- Tree-sitter for C / Java / Rust / Go (one walker per language)
- C frontend (`c2pars`) — could be tree-sitter-based now
- Java frontend (`java2pars`) — same
- `s.split` / `s.replace` (need string-array design)
- Async via `task.nb`
- Exceptions via `signal.nb`
- Regex capture groups (substrate-side extension)
- Substrate-side `js_string.nb` to absorb the `host_js_str_*` shims
- pars2nb lowering for new acorn-parsed constructs (destructuring,
  spread, optional chaining, async/await — parser accepts them, but
  the lowering rules need to be written)

- **v1.9** added **html2json + css2json** using third-party parsers.

  This is the first session that pulls in npm dependencies. The reason:
  HTML and CSS are the worst languages to parse by hand. HTML5 has quirks
  mode, attribute parsing rules, namespace handling, self-closing
  variations. CSS has selector combinators, at-rules, vendor prefixes,
  calc(), nested rules. Writing these from scratch would be many
  sessions and would still get edge cases wrong. **parse5** (the
  reference HTML5 parser used by jsdom and most JS tooling) and
  **postcss** (the parser the entire web build ecosystem uses) handle
  all of that correctly. Off-device the pipeline uses them via npm;
  on-device a future port would need real parsers in opcode language.
  The off-device side can race ahead.

  **html2json.js** uses parse5. Walks parse5's tree (which has circular
  parentNode refs), strips circulars, emits clean JSON of the shape:
  ```
  document → { type:"document", children:[...] }
  element  → { type:"element",  tag, attrs:{}, children:[...] }
  text     → { type:"text", value }
  comment  → { type:"comment", value }
  doctype  → { type:"doctype", name }
  ```
  Each node carries `_meta.line` and `_meta.lang:"html"` for Cas9
  attribution.

  **css2json.js** uses postcss. Walks postcss's `root → rule → decl`
  tree, splits comma-separated selectors into arrays, emits:
  ```
  stylesheet  → { type:"stylesheet", rules:[...] }
  rule        → { type:"rule", selectors:[], declarations:[], nested:[] }
  atrule      → { type:"atrule", name, params, rules:[...] }
  declaration → { type:"declaration", prop, value, important }
  comment     → { type:"comment", value }
  ```
  Each node carries `_meta.line` and `_meta.lang:"css"`.

  **json2html.js** and **json2css.js** are round-trip companions.
  Both round-trip structurally clean: html → json → html → json
  produces identical second-pass JSON, and same for css.

  **Tests:**
  - `sample.html` (card with h1, p, em, a, ul/li, img): round-trips
    cleanly. Re-parse of regenerated HTML matches first parse modulo
    `_meta.line` (which obviously shifts with reformatting).
  - `sample.css` (rules, media query, keyframes, comments,
    comma-separated selectors): round-trips cleanly.

  **package.json** added to declare the two npm dependencies. Pipeline
  consumers run `npm install` once and have parse5+postcss available.

  **Module standalone discipline still honored:** html2json and css2json
  are pipeline-stage tools that run on the development host. They don't
  emit .nb. They emit JSON that becomes input to `json2pars` if you want
  to bake the HTML/CSS structure into an .nb constant, or input to a
  future on-device HTML/CSS renderer that takes .pars JSON. Either path
  preserves the "all modules standalone" rule because the .nb produced
  on the back end only depends on the substrate modules it declares.

  **Architectural note:** Pipeline now accepts **five input languages**
  (JS, Python, JSON, HTML, CSS) all converging on the same .pars JSON
  AST shape and the same pars2nb backend. Adding any further data
  language (YAML, XML, Markdown, etc.) is now ~one converter file
  pulling in one npm package — same shape as html2json/css2json.

Total: **175/175** end-to-end tests still passing — no regressions
(v1.9's converters are independent of the lowering chain).

### Tooling philosophy

Off-device the pipeline now uses three categories of dependency:

1. **Built-in Node**: fs, util — for I/O and tree walks
2. **npm packages**: parse5, postcss — for parsers we shouldn't write
3. **Hand-written**: js2pars, py2pars, json2pars, parstype, pars2nb,
   nbasm, nb2arm — because these encode the .pars → NB pipeline shape
   we own

On-device the pipeline (when ported to NB) uses only substrate modules
(see convergence table). The off-device side races ahead by leveraging
existing parsers; the on-device port catches up at substrate pace.

The bigger lesson: **the pipeline doesn't have to write its own
parsers.** It's at the right size to delegate to existing parsers and
focus on the .pars → NB lowering — which is the work that's actually
ours. Acorn for JS, tree-sitter for C/Java/Rust/Go, are the next moves
along this same line. Each costs a tree-walker (~300 lines) and gains
years of parser maturity for free.

What's NOT yet done (in priority order):
- Retire js2pars.js in favor of acorn → ESTree walker (biggest leverage swap)
- Tree-sitter for C / Java / Rust / Go (one walker per language)
- C frontend (`c2pars`) — could be tree-sitter-based now
- Java frontend (`java2pars`) — same
- `s.split` / `s.replace` (need string-array design)
- Async via `task.nb`
- Exceptions via `signal.nb`
- Regex capture groups (substrate-side extension)
- Substrate-side `js_string.nb` to absorb the `host_js_str_*` shims

- **v1.8** added **regex** via the substrate's `regex.nb`.

  **New `regex` type:** a 2-slot value `(pattern_len, pattern_addr)`,
  same shape as `str` but typed `regex` so methods dispatch through
  `rx_*` calls.

  **Lowering:**
  - `/pattern/flags` → RegexLiteral; pattern interned into the
    string pool; emit pushes `(byteLen, poolId, host_js_str_intern)`
  - `r.test(s)` → `rx_match(txt, tlen, pat, plen)` → i32 (0/1)
  - `r.exec(s)` → `rx_find(...)` → i32 (offset or -1)
  - `s.search(r)` → `rx_find(...)` → i32 (offset or -1)
  - `s.match(r)` → `rx_match(...)` then `if {rx_len} else {0}` → i32
    (matched length, 0 if no match)

  **Parser detection of regex literals:** in `parsePrimary` (which
  is the expression-start context), a `/` not followed by another
  `/` or `*` (which would be comments) is interpreted as the start
  of a regex literal. Walks until the closing `/` respecting character
  classes `[...]` and escapes `\.`. Newlines abort, falling through
  to division. Optional flags `gimsuy` consumed after.

  **`regex_shim.c`**: pipeline-side stand-in for regex.nb. Mirror of
  the 4 documented functions (`rx_match`, `rx_find`, `rx_count`,
  `rx_len`) plus the init. Implements a recursive-backtracking
  matcher supporting the standard subset:
  ```
  literal, ., *, +, ?, ^, $, [abc], [a-z], [^abc],
  \d \D \w \W \s \S \n \t \<lit>
  ```

  Greedy with backtracking. Anchors handled. State (`g_last_match_len`)
  set by every successful match for `rx_len()` to read.

  **Tests pass** (all qemu-verified):
  - Literal match / no-match
  - `\d+` digit class
  - `\w+` word class
  - `^anchor` / `$anchor` start/end
  - `.*` with backtracking
  - `s.search(r)` returning offset
  - `s.match(r)` returning matched length
  - `[a-z]+` character class
  - `colou?r` optional quantifier

Total: **175/175** end-to-end tests passing — 77 JS + 21 Python + 5
JSON cfg exec + 2 JSON round-trip + 30 string/array methods + 7 for-of
+ 6 dicts + 6 closures + 9 JSON.parse runtime + 12 regex.

### Substrate convergence (updated)

| Substrate module | Pipeline shim       | What it provides            |
|------------------|---------------------|-----------------------------|
| `alloc.nb`       | `alloc_shim.c`      | `mem_alloc`                 |
| `arr.nb`         | `array_shim.c`      | array ops                   |
| `memcpy.nb`      | `substrate_shim.c`  | `mcpy`, `mcmp`              |
| `string.nb`      | `substrate_shim.c`  | `mset`, `str_len`, `atoi`   |
| `fmt.nb`         | `substrate_shim.c`  | `fmt_int`, `fmt_float`      |
| `hash.nb`        | `hash_shim.c`       | `map_*`, `hash_*`           |
| `json.nb`        | `json_shim.c`       | `json_parse`, `json_*`      |
| `regex.nb`       | `regex_shim.c`      | `rx_match`, `rx_find`, etc  |
| `(host)`         | `closure_shim.c`    | `host_call_by_name`         |
| `js_string`*     | `js_runtime.c`      | `host_js_str_*`             |

*not yet a real substrate module; future opportunity

What's NOT yet done (in priority order):
- html2json + json2html, css2json + json2css
- C frontend (`c2pars`)
- Java frontend (`java2pars`)
- `s.split` / `s.replace` (need string-array design)
- Async via `task.nb`
- Exceptions via `signal.nb`
- Regex capture groups (substrate's `rx_*` doesn't expose groups)
- Substrate-side `js_string.nb` to absorb the `host_js_str_*` shims

- **v1.7** added **runtime `JSON.parse`** via the substrate's `json.nb`.
  Where v1.2's `json2pars` was compile-time bake-in (data baked into
  the .nb at translation time), v1.7 enables programs to parse JSON
  strings at runtime — fetched from network, read from input, etc.

  **New `json` type:** a single i32 holding a token index into the
  json.nb token table. Operations on json values:
  - `j.field` → `json_obj_field(j, key_len, key_addr)` → `json`
  - `j[i]`    → `json_arr_get(j, i)` → `json` (integer index)
  - `j[k]`    → `json_obj_field(j, ...)` → `json` (string index)
  - `j.length` → `json_arr_len(j)` → `i32`
  - `j.intValue()` → `json_int(j)` → `i32` (explicit primitive extract)
  - `j.strValue()` → returns `(len, addr)` via `json_str_len`/`_addr` → `str`
  - `j.boolValue()` → → `i32` (1 or 0)
  - `j.typeOf()` → `json_type(j)` → `i32` (type code)
  - Auto-coerce: when a `json` flows into a numeric context
    (BinaryOp arithmetic/compare, `return` of an i32-typed function),
    `json_int` is inserted automatically. So `j.a + j.b` reads
    naturally without explicit `.intValue()`.

  **Lowering: `JSON.parse(s)`:**
  - Pop `(len, addr)` from string
  - Call `json_parse(addr, length)` (void)
  - Push 0 (root token index)
  - Result type: `json`

  **`json_shim.c`**: pipeline-side stand-in for json.nb. Implements
  the 8 documented exports (json_init, json_parse, json_type, json_int,
  json_count, json_key, json_val, json_reset) plus 5 pipeline-side
  extensions (json_str_len, json_str_addr, json_obj_field, json_arr_get,
  json_arr_len) that the substrate would need to add — or the pipeline
  can lower obj_field as a loop walking children, comparing keys with
  mcmp, when the substrate-side json.nb doesn't have the helper.

  **Type codes in json_shim (assumed convention):**
  ```
  1 = null     2 = bool        3 = int       4 = float
  5 = string   6 = array       7 = object    8 = property
  ```

  **Tests pass** (all qemu-verified):
  - Simple field lookup (`j.port.intValue()`)
  - Nested drill (`j.server.port.intValue()`)
  - Array length and indexing
  - Arithmetic with auto-coerce (`j.a + j.b`)
  - For-loop iteration over a JSON array
  - Boolean extraction
  - Type discrimination via `typeOf()`

Total: **163/163** end-to-end tests passing — 77 JS + 21 Python + 5
JSON cfg exec + 2 JSON round-trip + 30 string/array methods + 7 for-of
+ 6 dicts + 6 closures + 9 JSON.parse runtime.

### Substrate convergence (updated)

| Substrate module | Pipeline shim       | What it provides            |
|------------------|---------------------|-----------------------------|
| `alloc.nb`       | `alloc_shim.c`      | `mem_alloc`                 |
| `arr.nb`         | `array_shim.c`      | array ops                   |
| `memcpy.nb`      | `substrate_shim.c`  | `mcpy`, `mcmp`              |
| `string.nb`      | `substrate_shim.c`  | `mset`, `str_len`, `atoi`   |
| `fmt.nb`         | `substrate_shim.c`  | `fmt_int`, `fmt_float`      |
| `hash.nb`        | `hash_shim.c`       | `map_*`, `hash_*`           |
| `json.nb`        | `json_shim.c`       | `json_parse`, `json_*`      |
| `(host)`         | `closure_shim.c`    | `host_call_by_name`         |
| `js_string`*     | `js_runtime.c`      | `host_js_str_*`             |

*not yet a real substrate module; future opportunity

What's NOT yet done (in priority order):
- Regex via `regex.nb`
- html2json + json2html, css2json + json2css (now easier given JSON.parse runtime works)
- C frontend (`c2pars`)
- Java frontend (`java2pars`)
- `s.split` / `s.replace` (need string-array design)
- Async via `task.nb`
- Exceptions via `signal.nb`
- Substrate-side `js_string.nb` to absorb the `host_js_str_*` shims
- Substrate-side `json.nb` extensions for `json_str_len`/`_addr`/`_obj_field`/`_arr_get`/`_arr_len`

- **v1.6** added **first-class closures** via `host_call_by_name`.
  Closures escape their lexical scope, capture variables by value at
  creation time, and dispatch indirectly at call time. Substrate path
  uses `host_call_by_name(hash, a0, a1, env_addr)`; pipeline-side
  shim is `closure_shim.c`.

  **Closure representation:**
  - A `fn`-typed value is a 1-slot i32 handle pointing to an 8-byte
    block: `[name_hash:i32@0, env_addr:i32@4]`
  - Captures live in a separately allocated env struct, one i32 slot
    per captured variable, populated at closure-creation time

  **Lowering:**
  - parstype marks each ArrowFunction as either `_isInlinedHOFArg`
    (direct arg to .map/.filter/.reduce/.forEach — stays inlined) or
    `_escapes` (gets hoisted)
  - Each escaping arrow gets a unique `_hoistName: __closure_N` and
    pushed onto `program.closures`
  - pars2nb's main loop, after emitting user functions, emits each
    escaping closure as a top-level `__closure_N` function with
    fixed signature `(arg0:i32, arg1:i32, _env_addr:i32) → i32`
  - Capture-loading prologue auto-inserted: each capture starts with
    `let cap = *(env_addr + offset)`
  - The arrow expression site emits: alloc env, populate captures,
    alloc 8-byte handle, store `(hash, env_addr)`, return handle
  - `f(args)` where `f: fn` dispatches as
    `host_call_by_name(handle[0], a0, a1, handle[4])`

  **FNV-1a precision fix.** JS `Number * Number` loses precision past
  2^53, so `(h * 16777619) >>> 0` silently produces wrong low bits.
  Fixed by multiplying via two 16-bit halves:
  ```js
  const hLo = h & 0xffff, hHi = (h >>> 16) & 0xffff;
  h = (hLo * prime + ((hHi * prime) << 16)) >>> 0;
  ```
  Now matches C's `unsigned int` multiply exactly. Same shape will be
  needed any time the pipeline emits hashes that must agree with
  substrate-side hashing.

  **Closure shim** (`closure_shim.c`): `register_closure(name, fn)` +
  `host_call_by_name(hash, a0, a1, env)` via FNV-1a hash table.
  Programs register each `__closure_N` at startup; subsequent indirect
  calls resolve through the hash. Mirrors what NEos's `host_call_by_name`
  does via the kernel function registry — same API, same convention.

  **Tests pass** (all qemu-verified):
  - `make_adder(3)` and `make_adder(10)` capture different `n`,
    each callable independently — real closure independence
  - 2-arg closure (`(a, b) => a + b` and `(a, b) => a * b`)
  - Zero-capture closure
  - Closure passed to user-defined function (`apply(f, x)`)
  - Multi-capture closure (`make_linear(m, b) → (x) => m * x + b`)

Total: **154/154** end-to-end tests passing — 77 JS + 21 Python + 5
JSON cfg exec + 2 JSON round-trip + 30 string/array methods + 7 for-of
+ 6 dicts + 6 closures.

### Substrate convergence

The pipeline now uses six substrate modules' APIs directly through
shims that mirror NEos's real exports:

| Substrate module | Pipeline shim       | What it provides            |
|------------------|---------------------|-----------------------------|
| `alloc.nb`       | `alloc_shim.c`      | `mem_alloc`                 |
| `arr.nb`         | `array_shim.c`      | array ops                   |
| `memcpy.nb`      | `substrate_shim.c`  | `mcpy`, `mcmp`              |
| `string.nb`      | `substrate_shim.c`  | `mset`, `str_len`           |
| `fmt.nb`         | `substrate_shim.c`  | `fmt_int`, `fmt_float`      |
| `hash.nb`        | `hash_shim.c`       | `map_*`, `hash_*`           |
| `(host)`         | `closure_shim.c`    | `host_call_by_name`         |
| `js_string`*     | `js_runtime.c`      | `host_js_str_*` (not yet a real substrate module) |

The pipeline emits .nb modules that talk to these via `requires:` and
`host:` header lines. Each shim has the same function signatures the
substrate would provide. Off-device the shim is the implementation;
on-device the substrate's module is.

What's NOT yet done (in priority order):
- `JSON.parse` runtime via `json_parse`/`json_key`/`json_val`
- Regex via `regex.nb`
- html2json + json2html, css2json + json2css
- C frontend (`c2pars`)
- Java frontend (`java2pars`)
- `s.split` / `s.replace` (need string-array design)
- Async via `task.nb`
- Exceptions via `signal.nb`
- Substrate-side `js_string.nb` to absorb the `host_js_str_*` shims

- **v1.5** added Python dicts using the substrate's `hash.nb` module.

  **Lowering:** Python `{k: v}` → DictLiteral node → `map_new(cap)`,
  then `map_set(map_id, key, val)` per entry. String keys are auto-
  hashed via `host_js_str_hash(len, addr)`; integer keys pass through
  (`map_set` hashes internally via `hash_i32`). `d[k]` reads → `map_get`.
  `d[k] = v` writes → `map_set`. `len(d)` → `map_count`.

  **New `dict` type** in parstype: 1-slot i32 handle, similar to `arr`.

  **`hash_shim.c`** is the pipeline-side stand-in for `hash.nb` —
  linear-probing FNV-1a hashtable with auto-grow. Mirrors the substrate
  API exactly: `hash_init`, `hash_str`, `hash_i32`, `map_new`,
  `map_set`, `map_get`, `map_has`, `map_del`, `map_count`, `map_clear`.

  **`host_js_str_hash(la, aa)`** added to `js_runtime.c`: length-aware
  FNV-1a, since pipeline-emitted strings are length-prefixed not
  null-terminated.

  **Headers now declare dependencies.** Emitted `.nb` files now include
  `// requires: hash` (or `array`, `alloc`, etc) and `// host: ...`
  lines naming every cross-module reference. Loader/linker can use
  these to resolve.

Total: **148/148** end-to-end tests passing — 77 JS + 21 Python + 5
JSON cfg exec + 2 JSON round-trip + 30 string/array methods + 7 for-of
+ 6 dict.

### Module standalone constraint

**NEos rule:** every `.nb` module is standalone. It talks to the rest
of the system only through (a) host calls listed in `header.host`,
or (b) public exports of peer modules listed in `header.requires`.
It does NOT reach into other modules' internals or assume their data
layouts.

The pipeline's emitted .nb headers now declare both. So:
- `requires: hash` means this module calls `map_new`/`map_set`/etc as
  hash.nb's public API
- `host: host_js_str_intern host_js_str_hash ...` means this module
  uses these host hooks

**Current entanglement to clean up later:** `host_js_str_*` calls are
pipeline-host-side conveniences (implemented in `js_runtime.c`); on
NEos they'd need either a real substrate module (`js_string.nb`?) that
exposes the same API, or pipeline-side desugaring into calls against
the substrate's existing `string.nb` + `alloc.nb` + `hash.nb`. The
emit chain is correct — only public names crossed — but the destination
of those names on NEos is not yet fully wired.

Other potential entanglements being watched:
- Class shapes use `mem_alloc` from `alloc.nb` directly — clean
- Array literals call `arr.nb`'s public exports — clean
- Object field reads/writes are `load`/`store` against pointers
  returned by `mem_alloc` — clean
- Inline HOFs (`map`/`filter`/`reduce`/`forEach`) emit their loop
  bodies inline, not as separate functions — clean

What's NOT yet done (in priority order):
- Closures via `fnreg` + `host_call_by_name` (substrate paths exist)
- `JSON.parse` runtime via `json_parse`/`json_key`/`json_val`
- html2json + json2html, css2json + json2css
- C frontend (`c2pars`)
- Java frontend (`java2pars`)
- `s.split` / `s.replace` (need string-array design)
- `key in d` Python operator
- Python `for k in d:` (substrate needs `map_keys` extension)
- Substrate-side `js_string.nb` to absorb the host_js_str_* shims

- **v1.4** added `for...of` to JS plus surfaced and fixed three real
  control-flow bugs in pars2nb and nb2arm.

  **`for...of`** lowering: `for (let x of seq)` desugars to a counted
  loop with a synthesized `__forof_seq_<line>` (to capture the sequence
  expression once, in case it has side effects) and `__forof_i_<line>`
  index. Works for both arrays (`arr.length`/`arr[i]`) and strings
  (`s.length`/`s[i]` returning the byte). The desugar is wrapped in a
  `Block` so it returns a single statement.

  **Three bugs found and fixed:**

  1. **Latent `break` bug.** `case 'Break'` was emitting `branch 1`,
     but `branch` is conditional (pops a value — wasm `br_if`). It
     never crashed before because no test in the suite used `break`.
     Fixed to `jump`.
  2. **`if` had no `targetLbl` in nb2arm's ctrlStack.** Any `jump N`
     that crossed an `if` boundary emitted `b undefined`. Fixed by
     pushing `targetLbl: endLbl` on `if` entry and updating it on
     `else`. Symmetrical with `block`.
  3. **`continue` skipped the for-loop's update step.** A normal
     `for(init; test; update)` with `continue` in the body would
     `jump 0` to the loop top — bypassing the update — causing an
     infinite loop. Fixed by wrapping the body in an inner `block`
     so `continue` lands at the inner block's end (just before
     update). For-loop now emits `block { loop { test; block { body
     } update; jump 0 } }`.

  **`break`/`continue` now track if-nesting depth correctly.** Each
  loop's `loopStack` entry has an `ifDepth` counter, incremented when
  emitting an If body (around `then` and `else`), decremented after.
  `Break` emits `jump (ifDepth + 2)` if there's a continue-block (for),
  `jump (ifDepth + 1)` if not (while). `Continue` emits `jump (ifDepth)`
  in both cases — for, that's the inner block's end (so update runs);
  for while, that's the loop top (which re-runs the test).

Total: **142/142** end-to-end tests passing — 77 JS (v0.1-v0.9b) +
21 Python (v1.0-v1.1) + 5 JSON cfg execution + 2 JSON round-trip +
30 string/array methods (v1.3) + 7 for-of (v1.4 with break/continue/
return).

What's NOT yet done (in priority order):
- Python dicts via `hash.nb` (substrate path exists)
- Closures via `fnreg` + `host_call_by_name` (substrate paths exist)
- `JSON.parse` runtime via `json_parse`/`json_key`/`json_val`
- html2json + json2html, css2json + json2css
- C frontend (`c2pars`)
- Java frontend (`java2pars`)
- `s.split` / `s.replace` (need string-array design)

- **v1.3** added a thorough sweep of JS string and array methods plus
  fixed a real control-flow bug found while building them.

  **New string methods** (all qemu-verified):
  - `s.charCodeAt(i)` — load8 at addr+i
  - `s.startsWith(p)` / `s.endsWith(p)` — mcmp at offset 0 / (len-plen)
  - `s.includes(sub)` / `s.indexOf(sub)` — linear scan with mcmp
  - `s.repeat(n)` — alloc(len*n), copy n times
  - `s.toUpperCase()` / `s.toLowerCase()` — alloc + byte transform with
    inline ASCII-range check
  - `s.trim()` — find first/last non-whitespace, slice

  **New array methods** (all qemu-verified):
  - `arr.indexOf(x)` / `arr.includes(x)` — linear scan
  - `arr.slice(a, b)` — new arr, copy range with arr_get/arr_push
  - `arr.concat(other)` — new arr, copy from both
  - `arr.reverse()` — in-place swap loop, returns self
  - `arr.sort()` — insertion sort using arr_get/arr_set

  **Real bug fixed:** the `branch N` op in NB is conditional (it pops
  the top of stack as the branch condition — wasm `br_if` semantics).
  For unconditional exits from inside `if` blocks nested in `loop`+`block`,
  must use `jump N`, and depth must skip past every enclosing construct.
  From inside `if → loop → block`, exit needs `jump 2` (not 1, which
  re-enters the loop, causing infinite loops). All four trim() exit
  jumps and the includes/indexOf success-exit jumps now use the right
  depth.

  **New scratch class:** `_str_i` and `_str_n` for methods with inline
  byte/element loops. Scanner detects which methods need them and
  emits the locals only when needed. Pattern scales — each new method
  declares which scratch class it needs.

  **Object literals can now have richer field types** (carryover from
  v1.2): `{i32, f32, str, arr, obj}`. The fix means JS code with
  arrays inside objects compiles correctly; it was latent before
  because no test had exercised the case.

  **Deferred to a future version:**
  - `s.split(sep)` and `s.replace(a, b)` — both need either string-
    handle (single i32 referring to a {len, addr} pair) or a separate
    "string array" type. Currently arrays hold i32-only slots and
    strings are 2-slot {len, addr}, so an array-of-strings doesn't
    fit cleanly. Worth a substrate-design conversation.

Total: **135/135** end-to-end tests passing — 77 JS (v0.1-v0.9b) +
21 Python (v1.0-v1.1) + 5 JSON cfg execution + 2 JSON round-trip +
30 new method tests (10 jstr2 + 7 jstr3 + 13 jarr2).

What's NOT yet done:
- `s.split` / `s.replace` (need string-array design)
- `for...of` in JS (parser addition)
- Python dicts via `hash.nb` (substrate path exists)
- Closures via `fnreg` + `host_call_by_name` (substrate paths exist)
- `JSON.parse` runtime via `json_parse`/`json_key`/`json_val`
- html2json + json2html, css2json + json2css
- C frontend (`c2pars`)
- Java frontend (`java2pars`)

- **v1.0** (prior): py2pars produced shared `.pars` AST; 8 Python tests
  ran end-to-end through the JS-built parstype + pars2nb stages.
- **v1.1** extended py2pars with lists, classes, multi-level inheritance
  (21 Python tests, same suite as JS).
- **v1.2** added a third front-end (data, not language): **json2pars**
  reads a JSON file and emits `.pars` baking the data into a constant
  `get_data()` function. **nb2json** walks the NB output and reconstructs
  the original JSON byte-identically. Full Cas9 round-trip is the explicit
  goal: `cfg.json → cfg.nb → cfg.roundtrip.json` with `diff` returning
  zero.

  Cas9 annotations added:
  - `// @json-key NAME` on each field-write site (preserves the
    original key spelling and order)
  - `// @js-bool true` / `// @js-bool false` distinguishing booleans
    from i32 0/1
  - `// @js-null` distinguishing null from i32 0

  Real fixes in pars2nb, surfaced because JSON exercises shapes that
  JS code didn't:
  1. **Object-literal field types extended** beyond `i32`/`str` to
     also include `arr`, `obj`, and `f32`. Previously the type lattice
     restricted obj fields; nobody had hit it because no JS test put
     an array or nested object in a struct field. JSON does this
     constantly.
  2. **Nested-literal `_t` clobbering bug fixed.** Each ObjectLiteral
     now uses its own depth-numbered `_objbaseN` local. Before, a
     parent object's base was held in `_t`, but emitting a child array
     or object literal would clobber `_t` mid-way through the parent's
     field initialization, with later fields stored at wrong addresses.
     Latent in JS because no test had a nested obj-with-arr field.

  json2pars currently restricts object keys to identifier-style names
  (no spaces or special chars) because the substrate doesn't yet
  support arbitrary string-keyed lookup. A future JSON extension or
  substrate addition can lift this. Arrays must be homogeneous (all
  i32, all str, etc.) because heterogeneous arrays need substrate
  work.

Total: **105/105** end-to-end tests passing — 77 JS + 21 Python +
5 JSON-config execution + 2 JSON round-trip.

What this enables: HTML and CSS (next) can be reduced to JSON files
by separate `html2json` and `css2json` tools, then funneled through
`json2pars` into NB. The shared backend doesn't need to know about
HTML or CSS at all — it just sees nested object literals.

```bash
cat foo.html | html2json | json2pars | parstype | pars2nb > foo.nb
cat foo.css  | css2json  | json2pars | parstype | pars2nb > foo.nb
```

Each step is round-trip clean.

What's NOT yet done:
- html2json + json2html (planned, design complete)
- css2json + json2css (planned)
- C frontend (`c2pars`)
- Java frontend (`java2pars`)
- Arbitrary-string JSON keys (need substrate or string-pool keyed lookup)
- Heterogeneous arrays (substrate-blocked)
- First-class closures (substrate-blocked)

The monolith retires once each environment has been deployed; the
regression suite shows JS at parity for v0.4 and running ahead at
v0.9b, plus Python now substantially exceeding py2nb's capabilities,
plus a brand-new JSON data-language path.
