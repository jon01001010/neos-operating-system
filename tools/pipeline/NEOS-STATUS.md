# The pipeline and NEos: where it stands (2026-12-02)

The pipeline TRANSLATES C into NB (transpiles; it is not a compiler):
C (later lwIP, Mbed TLS, FAT, a JS engine) -> clang wasm32 -> NB
modules a person can read, that NEos's real parser, checker,
interpreter and native compiler accept. Part 1 (below, from "In one
paragraph" on) was the survey and a first proof; part 2 made plain
32-bit C work end to end; part 3 added C's 64-bit whole numbers;
part 4 C's doubles; part 5 function pointers, big switches and C nested
deeper than NB's 32 blocks; part 6 the C library (musl's and picolibc's
malloc, translated into each module that uses them) and libm.nb (musl's
libm, translated, one shared module); part 7 a real library nobody
wrote for NEos, cJSON, unchanged, with its own test suite passing
(modules/shell/cjson.nb); part 8 setjmp/longjmp and a JavaScript
engine, MuJS, unchanged (modules/shell/js.nb).

## Part 8: a JavaScript engine, MuJS, as js.nb (done 2026-12-02)

Translator version 8. MuJS 1.3.7 (Artifex, ISC licence; third_party/mujs:
the release's C files as they are, git tag 1.3.7, commit 05cd646; its
mujs.h still says 1.3.5) is a NEos module, modules/shell/js.nb, a
JavaScript (ECMAScript 5) interpreter. **No line of MuJS was changed.**
What it needed went into the pipeline, the C library and the test
runner, in general ways. First setjmp/longjmp, which MuJS uses for every
JavaScript exception (and Unity for every failing test).

### setjmp/longjmp: clang's Emscripten lowering, unwound by the translator

WebAssembly as NB has no way to leave several functions at once.
clang 18 here has `-mllvm -enable-emscripten-sjlj` (it builds for wasm32
without Emscripten): LLVM rewrites every function that calls setjmp
(saveSetjmp records the setjmp in a small table the function mallocs; a
call that may longjmp goes through an import `invoke_<sig>(fnptr,
args)`; after it LLVM's own code reads `__THREW__`, asks testSetjmp which
of its setjmps the jump is for and goes to that case, or passes it on),
and longjmp becomes `emscripten_longjmp(env, val)`. The wasm exception
proposal's lowering (`-wasm-enable-sjlj`) needs try/throw instructions NB
does not have, so this is the one that fits.

- The helpers are C, Emscripten's own (MIT): tools/pipeline/libc/src/
  emscripten/emscripten_setjmp.c (saveSetjmp, testSetjmp, setThrew,
  __THREW__, __threwValue, get/setTempRet0, emscripten_longjmp),
  translated into the module like the rest of the C library. One change,
  marked: emscripten_longjmp sets __THREW__ and RETURNS (Emscripten throws
  a JavaScript exception there). musl's setjmp.h with NEos's
  bits/setjmp.h (the jmp_buf keeps one word: the setjmp's number).
- c2nb.sh adds the flag when the program's C says setjmp or longjmp
  (decided from the C, so --check does the same).
- The translator (wasm2nb_neos.js 8):
  - writes each `invoke_<sig>`: keep the C stack pointer, call through
    the dispatch function, put the stack pointer back (the frames a
    longjmp skips never ran their ends);
  - finds, from the call graph, every function that can reach
    emscripten_longjmp (a call through a pointer counts the functions of
    its type), and after each such call writes `push 0 load __THREW__
    if ... return end`: emscripten_longjmp returns, and every function on
    the way returns at once (a value nobody reads), up to the invoke_*,
    where LLVM's code finds __THREW__ set;
  - an invoke_* whose function pointer is a constant (LLVM wraps the
    direct calls too in a function with a setjmp) becomes a direct call by
    name with the stack pointer kept around it: one NB frame instead of
    three (invoke, dispatch, the function). This matters for NEos's
    256-deep calls (below): MuJS's jsR_run has a setjmp (JavaScript's
    try), so every call it makes would cost three frames.
  - Cost: 3 instructions after each call that can longjmp (630 of js.nb's
    946 functions can); a longjmp never leaves its module.
- Tests: tests/pipeline/p44_sjlj.c (26 calls: longjmp through 1 to 21
  frames, longjmp(env, 0) gives 1, nested setjmps with a catch and a
  rethrow to the outer one, longjmp from a function called through a
  pointer, a loop jumping back to its setjmp with volatile counts, a
  setjmp at each level of a recursion with a jump to a chosen level, the
  C stack pointer back where it was after a jump past frames with arrays):
  every answer equal to glibc's real setjmp, interpreter and AArch64
  code. cJSON's own test suite now runs with **Unity as shipped**
  (setjmp on; part 7 built it with UNITY_EXCLUDE_SETJMP_H): 21 programs,
  158 tests, equal to native; and tests/pipeline/unity_fail.c fails ON
  PURPOSE (an assertion 12 calls deep, TEST_FAIL_MESSAGE, TEST_IGNORE;
  the lines after them must not run): 8 tests, 3 failures, 1 ignored,
  equal to native.

### What else the pipeline and the C library needed (all general)

- **time.h** (MuJS's Date): musl's gmtime(_r), localtime(_r), mktime,
  timegm, difftime, __secs_to_tm, __tm_to_secs ... unchanged
  (libc/src/time); NEos's tz.c (UTC only: stands in for musl's __tz.c,
  which reads TZ and zoneinfo files) and time.c: time() =
  host_time_unix() where a module or port provides it (the watch: from
  a time server; asked with host_providers first, as clock.nb does),
  else 0. On the Pi today Date.now() is therefore 0 (1970); Date
  arithmetic and formatting are all right.
- **strerror** (musl's, with its message table; locale_impl.h: messages
  not translated).
- **A private C function named like an export** (MuJS's own js_eval vs
  the wrapper's eval exported as js_eval): the private one is js_eval_2.
- **Every exported function starts the C stack afresh** (`push TOP
  global_set __stack_pointer`), where the module cannot be called back
  while it runs (its calls out go only to host_* services, term_print
  and the pipeline's libraries) and the export is not called by the
  module's own C. Why: a call NEos stops (a trap: the 256-deep calls,
  the instruction budget) never runs its functions' ends, so the C stack
  pointer stayed low, and after a few traps js.nb wrote past its stack
  (seen: "store OOB at 0xffffd7c8"). Now the next call starts clean.
- **c2nb.sh --budget N** (the header line `// budget: N`, kept by
  --check): js.nb has 2000000000, as wrap.nb and jpeg.nb (fib(20) alone
  is 133M NB instructions).
- **C2NB_STACK** for MuJS: 131072 (128 KB of C stack: MuJS's regexp
  compiler keeps a 33 KB state on the stack; 8 KB, the default, trapped).
- piperun: host_providers / host_time_unix answered (a fixed moment,
  2026-12-02 00:00 UTC, so runs repeat); `t` lines (must trap) take text
  and @N arguments.

### js.nb: what it offers (tools/pipeline/examples/js_neos.c, carried)

| call | gives |
|---|---|
| js_eval(code, out, max) | runs code; its value as MuJS's shell shows it (repr: "text" in quotes, [1, 2]; undefined: "" and 0); an error (syntax, an exception nobody caught): its text and -1 |
| js_result(off, out, max) | a piece of the last result |
| js_clear(), js_append(piece) | code longer than a call: kept in pieces; js_eval("") runs it (and forgets it) |
| js_reset() | a fresh interpreter |
| js_version() | prints MuJS's version, = 10305 |

The interpreter stays between calls (a script's globals are there for
the next). print(...) and console.log(...) print a line: the C library's
stdout, NEos's terminal (term_print). out 0 prints the result. Built
`c2nb.sh --name js --root third_party/mujs --public js_neos.c --flat
--budget 2000000000` (C2NB_STACK=1048576; MuJS's own limits, no -D)
on js_neos.c, one.c (MuJS's single-file build) and the 25 files it
includes, with the headers: every function under its C name with its C
lines, the MuJS files and the wrapper in block `source`, 78 C library
files in block `libc`; `c2nb.sh --check` gives the same text (PIPE_MODS).

### C recursion without NB recursion: c2nb.sh --flat (tools/pipeline/nb_flatcalls.js)

(The person: "NASA doesn't allow recursion in space programming, so there
is a way around it.") NEos runs NB calls at most 256 deep, and MuJS
recurses in C (below: 11 nested parentheses, 5 nested function
expressions, 37 JavaScript calls deep before the first measures). The
way round it, in the translator only, as an option per module:

- After translation, a pass over the module's NB text finds the call
  graph's cycles (Tarjan's strongly connected parts: the only functions
  that can recurse). Each cycle becomes ONE NB function, a machine
  (`__nb_flat`, `__nb_flat2` ...): its members' code is cut into parts at
  their calls to each other, and a loop runs the part `__pc` names,
  found by halving.
- A call to a member: the arguments into shared slots, the operand stack
  under them into the caller's spill locals, the part to come back to
  pushed on the flat calls' stack, then the callee's first part. That
  part keeps the callee's own locals (an earlier run of the same function
  may still need them) on the stack, takes the arguments, zeroes the rest
  (as WebAssembly starts locals) and runs. A return keeps the result,
  takes the locals back and goes to the part popped. So C recursion
  needs no NB call: its depth is bounded by memory.
- The flat stack: a global `__nb_fsp` growing UP from address 16 in the
  C stack's region while the C stack grows down to it (`push 0 load` of
  a frame never mixes with C's frames, which a longjmp's early returns
  leave behind); where they would meet, the call stops (a trap). So
  C2NB_STACK is the size for both.
- Kept structured (not cut): a block, loop or if with no member call in
  it; its branches out and its returns become "go to part N". A C loop
  without member calls stays an NB loop; calls to functions outside the
  cycle, to other modules and to the kernel are ordinary NB calls.
- Each member's own name stays as a small NB function that starts the
  machine at that member (other functions and modules call it); a call
  from outside while the machine runs starts a new machine (its own NB
  locals): re-entry works.
- setjmp/longjmp needed nothing new: the flag unwinding's early returns
  are returns like any other (the person's other idea, a longjmp as a
  stack reset, would skip them; not needed for correctness).
- c2nb.sh --flat writes `//   flat calls: __nb_flat (N functions, P
  parts) ...` in the header (--check repeats it); tests/pipeline/run.sh
  takes `// C2NB_ARGS: --flat` and `// C2NB_STACK: BYTES` lines.

Tests: tests/pipeline/p45_deeprec.c (--flat, 1 MB): recursion 20000
deep, mutual recursion (is_even/is_odd 10001), locals live across calls
5000 deep, a recursive-descent parser on 5000 nested parentheses,
Ackermann(3, 5), a longjmp from 5000 frames down, recursion through a
function pointer 3000 deep, a balanced tree of 4000 and a list-shaped one
3000 deep: 18 of 18 equal to native C, interpreter and AArch64 code
(make check-native). The earlier programs translated --flat by hand
(p15_recursion, p37_exprcalc, p44_sjlj): equal too.

Cost (interpreter, NB instructions): a call and return between members
is about 96 instructions (is_even/is_odd: 960k for 10001 calls; an NB
call is a handful) plus 3 a local kept: the halving (log2 of the parts,
twice), the frame, the spills. p15_recursion: 36k -> 208k; p37_exprcalc
1.58M -> 1.75M; p44_sjlj 97k -> 123k. js.nb's MuJS is one cycle of 562
functions in 10105 parts (16 machines in all): 3.6x to 5x the
instructions of the plain translation (fib(20) 119M -> 589M; the 10k
loop 70M -> 313M: jsR_run's opcode loop calls members for every opcode,
each a machine call), and its text 4.0 MB -> 8.5 MB. On the Pi's boot:
`[native] js: 962 of 963 functions, 608 KB (interpreted: __nb_flat16:
frame too big)`: the plain functions now compile to AArch64 code (the
whole module no longer does: code too big), the big machine (thousands
of locals) runs interpreted; modules' RAM at boot 58.8 MB -> 90.3 MB
(js.nb parked: `park: 1`). Next for speed: call a member as a plain NB
call while the NB depth is low (a depth counter), cutting over to the
machine only near NEos's limit; fewer parts in the halving (group by
function).

### NEos's 256-deep calls: what MuJS can nest

NEos's interpreter (and its AArch64 code) runs calls at most 256 deep
(nb_interp.c call_depth_max; the interpreter recurses in C, and the
kernel's stack is what it is). MuJS is a recursive-descent parser (about
17 C functions a level of nested parentheses), a recursive compiler and
an interpreter that recurses in C for every JavaScript call (jsR_run ->
js_call -> jsR_callfunction -> jsR_run, 3 frames a call after the
direct-invoke change; 5 before). Measured (tests/pipeline/js.calls and a
probe):

| what | plain translation | with --flat (js.nb now) |
|---|---|---|
| JavaScript recursion f(n-1) | 37 levels (then MuJS's "call stack overflow", JS_ENVLIMIT=40) | 1000+ (MuJS's own limit, 1024 calls, as natively) |
| recursion through map/toString/getters | 12-18 levels | 300+ |
| nested ( ), [ ], { } in one expression | 11 (then a trap) | 150+ (MuJS's JS_ASTLIMIT 400) |
| nested function expressions | 5 (trap) | 30+ |
| /(a|b)*c/ on a string | ~40 characters (REG_MAXREC=64) | as natively |
| JSON.parse / stringify nesting | 100 / 100 | 100 / 100 |

Before --flat (the first js.nb of this part):

With the plain translation, JS_ENVLIMIT=40 and REG_MAXREC=64 (MuJS's
own build settings, like part 7's CJSON_NESTING_LIMIT) made MuJS refuse
with its own error before NEos stopped it. The parser has no such limit that fits: JS_ASTLIMIT
counts about one level for 17 frames, and a value low enough to refuse
before the trap (12) refused ordinary programs (a call with function
expressions as arguments), so it is left at MuJS's 400: a too-deep
expression is stopped by NEos. After such a trap the next js_eval gets
a fresh interpreter (js_neos.c `busy`: MuJS's state is not trusted half
way) and a fresh C stack (above); js.calls checks both. Then --flat (above)
took the limit away without an nb/ or kernel change: js.nb is built with
it and MuJS's own limits.

### Tests (tests/pipeline/js.sh, make check; check-native)

tests/pipeline/js/*.js, ten programs, each handed over as the terminal
would (js_clear, js_append in 1000-byte pieces, js_eval("") printing):
numbers (0.1+0.2, 1/3, 1e21, -0, toFixed/toExponential/toPrecision,
parseInt/parseFloat, Math.*), closures (counters, loops, bind, call/apply,
arguments, a memoised fib(50)), objects (prototypes, Object.create,
defineProperty, getters/setters, freeze), exceptions (try/catch/finally,
rethrow, finally on return, errors from deep recursion, eval's
SyntaxError), JSON (parse/stringify with indent, replacer, reviver,
toJSON, a round trip), regex (exec/test/match/replace with $n and
functions, split, lookahead, lastIndex), strings (case, slice, split,
trim, URI encoding, UTF-8 text), arrays (sort with and without a compare,
map/filter/reduce/some/every, splice, 1000 numbers sorted, sparse),
dates (UTC fixed moments, ISO strings, Date.UTC/parse, setDate), programs
(fib, a sieve, a loop of 10k, recursion 30 deep and 1000 refused,
hanoi, quicksort, gcd); and tests/pipeline/js.calls (every export, the
kept code, js_result pieces, js_reset, errors, the limits above, two
traps and the calls after them). All compared with the same C (MuJS with
the same -D settings) built natively, run with TZ=UTC:

**Interpreter: 92 of 92 calls equal to native MuJS** (11 programs, with
tests/pipeline/js/deep.js: recursion 900 deep, 100 nested parentheses
and literals, 30 nested function expressions, JSON 100 deep, Ackermann;
1.55G NB instructions; js.sh takes about 10 s). (Before --flat: 87 of 87,
the two 12- and 20-deep expressions in js.calls checked as traps and
the calls after them as recovered.)
AArch64 code (make check-native, QEMU virt, every function as AArch64
code): js.nb as shipped (--flat): 962 of its 963 functions as AArch64
code (the 562-function machine interpreted: "frame too big"), 92 of 92
equal; p44_sjlj (69 functions), p45_deeprec (66, its machines
included: 20000-deep recursion as AArch64 code) and unity_fail (141):
equal. make check-native took 17m26s here. (The plain js.nb was over
nb_native.c's 1 MB of code, 2^18 words, so not compiled at all: 87 of 87
interpreted.)

MuJS's own tests: MuJS ships none in its release (tools/test262 is a
runner for the separate test262 suite, not vendored); the programs above
stand in.

Seen on the way (MuJS's own, the same natively): 0.1+0.2 prints
0.30000000000000007 (MuJS's number printing is not the shortest round
trip; the value is right); `substr` and `escape` are not there (Annex B);
an inconsistent compare function makes MuJS's sort loop for ever.

### In the real shell (QEMU raspi3b, make card: js.nb is in modules/shell)

Boot: `[native] js: interpreted (code too big)`: nb_native.c compiles a
module's code into at most 2^18 words (1 MB of AArch64 code; its
branches' reach), and js.nb's 946 functions are more, so on the Pi
js.nb runs in the interpreter (an nb/ limit: a module's code in more
than one piece would lift it). Everything below ran interpreted. From
the terminal (screenshots part8_boot.png, part8_1.png ... part8_4.png in
the session's scratchpad):
- `call js_version`: "MuJS 1.3.5 (translated by tools/pipeline)",
  = 10305.
- `call js_eval "0.1 + 0.2" 0 0`: 0.30000000000000007, = 19.
- a function kept between calls: `call js_eval "function fib(n){return
  n<2?n:fib(n-1)+fib(n-2)}" 0 0`, then `call js_eval "fib(15)" 0 0`: 610.
- `print('hi from', 'MuJS', [1,2,3].map(Math.sqrt))`: printed "hi from
  MuJS 1,1.4142135623730952,1.7320508075688772" (through the C library's
  stdout to term_print); JSON.stringify of an object with Math.PI;
  `null.x`: "TypeError: cannot convert null to object", = -1.
- a longer program in pieces: `call js_clear`, four `call js_append
  "..."` (a word-length count with split/forEach, then print and
  toUpperCase), `call js_eval "" 0 0`: printed {"3":4,"4":2,"5":3} and
  "THE QUICK BROWN FOX JUMPS OVER THE LAZY DOG"; try/catch of an unknown
  function: "ReferenceError".
- `new Date().toISOString()`: "1970-01-01T00:00:00.000Z" (no time
  provider on the Pi yet: time() is 0).
- js.nb as shipped (--flat, part8_5_flat.png): `r(800)` 800, 30 nested
  parentheses 7, 20 nested array literals; boot `[native] js: 962 of 963
  functions, 608 KB (interpreted: __nb_flat16: frame too big)`.
- (the plain translation) 20 nested parentheses: the shell said "the call stopped: a fault ..."
  (serial: "trap in js: call depth exceeded 256"); the next calls ran:
  `typeof fib` "undefined" (a fresh interpreter), `6 * 7` 42.

### Sizes and costs

| module | NB text | carried C | code lines | functions | AArch64 |
|---|---|---|---|---|---|
| js.nb | 4.0 MB | 476 KB MuJS + wrapper (34 files), 116 KB C library (78 files) | 125k | 946 | over 1 MB: not compiled on the Pi (above) |
| js.nb --flat (shipped) | 8.5 MB | the same | 290k lines in all | 963 (16 machines) | 962 functions, 608 KB; the 562-function machine interpreted |
| cjson.nb (part 7) | 1.0 MB | 276 KB | 26.7k | 300 | 332 KB |

The init copies 60 KB of C data (Unicode tables, opcode names ...) in at
6.6M NB instructions (part 7's slow data load, ~110 instructions a
byte); the first js_eval makes the interpreter (1.8M; a js_reset 2.5M).

NB instructions (interpreter, in js.nb + in f64.nb/i64.nb/libm.nb)
against the same MuJS built natively for x86-64 (valgrind's instruction
count, the setup subtracted):

| script | NB | native x86-64 | NB / native |
|---|---|---|---|
| fib(20) (21891 calls) | 118.9M + 14.0M | 23.4M | 5.7 |
| JSON.stringify(JSON.parse(a 120-byte document)) | 181k + 14k | 71k | 2.7 |
| for (i < 10000) s += i | 70.1M + 6.2M | 18.8M | 4.0 |
| for (i < 10000) s = (s + i*7) % 1000 | 85.1M + 15.0M | 21.7M | 4.6 |

(Those are the plain translation. js.nb as shipped (--flat): fib(20)
589M + 14M, the JSON round trip 0.95M, the loops 313M and 400M: 4-5x
more again; see "C recursion without NB recursion".)

So a translated MuJS executes 3-6 NB instructions for each instruction
the same MuJS does natively; an NB instruction costs more than a machine
instruction (interpreted many times more; as AArch64 code a few). MuJS
itself is a slow interpreter (a loop of 10k additions is ~1900 native
instructions an iteration: every number a double through its value
stack); here every double operation is also a kernel call to f64.nb
(the "+ M" column). The pipefast question (doubles inline, not by call)
is the first speed step.

### Next, toward the browser target (CLAUDE.md "THE TARGET")

The target: any page (HTML, CSS, JS) taken and rebuilt as a .nb module,
interpreted as it comes and fast enough. Honestly sized from here:

1. **Call depth**: done in the translator (--flat), at a price in speed
   (3.6-5x) and size; the hybrid (plain NB calls while shallow) would
   take most of the price back.
2. **Speed**: doubles inline (f64 add/mul/compare as NB code or as new
   native helpers instead of a kernel call each), then measuring
   AArch64 js.nb on the Pi. Today fib(20) is ~130M NB instructions.
3. **ES5 is old**: pages today use ES2015+ (let/const, arrow functions,
   classes, promises, modules). MuJS stops at ES5. Options: a bigger
   engine through the same pipeline (QuickJS: ES2020, C, several times
   MuJS's size; expect well over 10 MB of NB text, so the loader must leave large blocks in
   the file: ramload), or a transpile step (ES2015 -> ES5) as JS run by
   js.nb itself.
4. **HTML and CSS**: no engine yet. Candidates through the pipeline: an
   HTML5 tokenizer/parser in C (lexbor: MIT, also has CSS; or gumbo:
   Apache-2) and a layout engine (no small one covers CSS fully; litehtml
   is C++, which the pipeline does not take; lexbor has no layout).
   Layout is the hardest part and has no ready C to translate: a
   NEos-written box/inline layout over lexbor's tree would be the
   honest plan.
5. **The DOM bridge**: js.nb's C API (js_newcfunction, js_newuserdata)
   is where a DOM would be wired: a C file beside js_neos.c giving
   document/element objects backed by the HTML parser's tree, translated
   into the same module (both in one module: no pointers across).
6. **Fetching**: the browser module's TCP/TLS (net/neos_net.c) already
   gives bytes; a page and its scripts would be fetched there and handed
   to js.nb piecewise (js_append exists for that).
7. **The .nb a page becomes**: once 1-6 exist, a page module = its text
   and scripts in blocks + a footer naming the engine modules; js.nb
   and the HTML/CSS modules shared (one place per behaviour).

Rough size: 1 is a focused nb/kernel change; 2 a translator change; 3-5
each larger than parts 1-8 together; the memory of the Pi (1 GB) is
enough, the watch's is not (it is not the end product).

## Part 7: a real C library end to end, cJSON (done 2026-12-02)

Translator version 7. cJSON 1.7.18 (Dave Gamble, MIT; third_party/cjson:
cJSON.c, cJSON.h, cJSON_Utils.c, cJSON_Utils.h, LICENSE, and its tests/
with Unity 2.4.3, its inputs and the JSON Patch test files), a library
nobody wrote for NEos, is a NEos module and passes ITS OWN TEST SUITE
through the pipeline. **No line of cJSON or of its tests was changed**;
everything it needed went into the pipeline, the C library glue and the
test runner, in general ways.

### What ran unchanged, and how it is built

- modules/shell/cjson.nb: `c2nb.sh --name cjson --public cjson_neos.c
  -DENABLE_LOCALES -DCJSON_NESTING_LIMIT=100 tools/pipeline/examples/
  cjson_neos.c third_party/cjson/cJSON.c cJSON.h cJSON_Utils.c
  cJSON_Utils.h`. Every function under its C name with its C lines, the
  four cJSON files and the wrapper carried (blocks source .. source5),
  56 C library files (block libc); `c2nb.sh --check` gives the same
  text (in PIPE_MODS, make check).
- Two build settings, both cJSON's own (no edit): ENABLE_LOCALES (what
  its CMakeLists sets by default: it asks localeconv() for the decimal
  point) and CJSON_NESTING_LIMIT=100 (default 1000). NEos's interpreter
  runs calls 256 deep (nb_interp.c call_depth_max, nb_native.c the
  same); cJSON parses and prints recursively, two calls a level, so 1000
  levels would trap where cJSON means to refuse. With 100, 101 levels
  are refused as cJSON refuses them (cjson.calls: 100 valid, 101 not).
- The wrapper, tools/pipeline/examples/cjson_neos.c (NEos's, carried in
  the module): another module has its own memory, so a cJSON pointer
  means nothing to it; the exports take and give text, cJSON's API stays
  inside (--public: only the wrapper's functions are exported):

  | call | gives |
  |---|---|
  | cjson_valid(text) | 1 JSON, 0 not |
  | cjson_pretty(text, out, max) | cJSON_Print (tabs; printed: two spaces) |
  | cjson_minify(text, out, max) | cJSON_PrintUnformatted |
  | cjson_get(text, path, out, max) | the value at path: a string's characters, else its JSON |
  | cjson_set(text, path, value, out, max) | the document with the value set (value: JSON, other text a string) |
  | cjson_count(text, path) | items of the array/object at path, -2 not one |
  | cjson_patch(text, patch, out, max) | RFC 6902 JSON Patch applied (cJSON_Utils) |
  | cjson_diff(from, to, out, max) | the JSON Patch from -> to |
  | cjson_merge(text, patch, out, max) | RFC 7386 merge patch applied |
  | cjson_result(off, out, max) | a piece of the last result |
  | cjson_clear(), cjson_append(piece) | the kept document |
  | cjson_version() | prints cJSON's version, = 10718 |

  A path is `a.b[2].c` ("" the whole) or a JSON Pointer `/a/b/2/c`
  (cJSON_Utils's). Results: the whole length returned, at most max-1
  bytes and a 0 in out; out 0 prints the result (the terminal). Errors
  -1 not JSON, -2 no such path, -3 failed, -4 out of memory.
  LONGER THAN ONE CALL (the kernel copies 4 KB a buffer; NEos's
  terminal passes 63 characters a text argument, terminal.nb STR_ARGS
  + a*64): cjson_clear, then cjson_append(piece) as often as needed;
  "" as the text then means the kept document (set/patch/merge on ""
  change it too); a long result is read with cjson_result(off, ...).
  A text with no double quote may use 'single quotes' (the terminal).

### What the pipeline needed (all general, with tests)

- **sscanf** (cJSON prints a double with "%1.15g" and reads it back with
  sscanf("%lg") to decide whether 17 digits are needed): musl's sscanf,
  vsscanf, vfscanf (edited like vfprintf: the value read is a double),
  mbrtowc, mbsinit, multibyte/internal.c; headers wctype.h.
- **localeconv** (ENABLE_LOCALES): musl's localeconv.c and locale.h.
- **Reading files** (cJSON's tests read their inputs with fopen):
  libc/src/neos/neos_file.c, fopen(name, "r") from NEos's card through
  the SD inspector's host_card_read/host_card_list (system modules), and
  musl's own fread fgets fgetc getc ungetc fseek ftell rewind fgetpos
  fsetpos feof ferror clearerr fclose unchanged, through the FILE's
  read/seek/close functions as musl's fmemopen does. "NAME" or
  "DIR/NAME" (the card: 8.3 names); writing fails with EROFS.
- **c2nb.sh**: `--root DIR` (files keep their paths below DIR, carried
  so: tests/x.c includes "../cJSON.c" and "unity/src/unity.h"); a .c
  file another one #includes is not compiled by itself (clang -M;
  cJSON's tests include cJSON.c); `--public FILE.c`; `-DNAME[=V]` (in
  the clang line); all three in the module's header, which --check
  reads. `--again` now takes the new text's `data:` line (it kept the
  old footer's, wrong when block names change).
- **wasm2nb_neos.js 7**: `--public` (and the header line `public:`);
  more than 6 program files are carried in ONE block `source`, each
  starting `==== FILE (the program's C) ====` (a test is 8-10 files:
  10 blocks would leave no room under the shell's 12 nor in the 78
  characters of `data:`); `data:` lists to 78 characters (the shell's
  merge_update writes a name back only while the list stays under 79;
  make check's updatetest caught cjson.nb at exactly 79); and a BUG
  FIXED: a function whose local declarations take more than 5 bytes
  (many locals of mixed types) was not matched to its DWARF entry, so
  it lost its C name, parameter names, line comments and its "C
  library: not exported" mark (musl's vfscanf came out exported). 39
  functions in the shipped modules had it (libm.nb 31: acos asin atan
  ..., jsonfmt 3, dstats 4, hash64 1); all PIPE_MODS translated again.
- **piperun** (tests/pipeline/pipeline_run.c): a text argument "..."
  (written into the module's memory as the kernel bridges a string, a
  char * for the native C), an out buffer `@N` (its text compared after
  the call), up to 6 arguments; `--files DIR` and host_card_read/list
  answered from DIR (QEMU virt: semihosting).
- Not needed after all: strcasecmp (cJSON has its own), fabs/floor
  (part 4's inline/f64.nb), isnan/isinf (musl's math.h macros).

### cJSON's own test suite (tests/pipeline/cjson.sh, make check)

The 21 programs cJSON's CMakeLists runs (18 + the 3 cJSON_Utils ones),
each translated into a module of its own (the test, cJSON.c it
includes, Unity, the C library pieces; `--root third_party/cjson
-DUNITY_EXCLUDE_SETJMP_H -DCJSON_NESTING_LIMIT=100`) and its main run
by the real parser, checker and interpreter, everything it prints
compared with the same C built natively (glibc). UNITY_EXCLUDE_SETJMP_H
is Unity's own switch: no setjmp yet (part 8); a failing assertion then
returns from its test instead of jumping out, which matters only when a
test fails.

| program | tests | NB instructions (+ in f64/i64) |
|---|---|---|
| parse_examples (reads inputs/ with fopen) | 15 | 2.26M |
| parse_number | 5 | 0.54M |
| parse_hex4 (all 65536 hex numbers) | 2 | 394M |
| parse_string / parse_array / parse_object / parse_value | 6 / 4 / 4 / 7 | 80k / 70k / 87k / 64k |
| print_string / print_number / print_array / print_object / print_value | 3 / 6 (1 ignored, as natively) / 3 / 3 / 7 | 133k / 766k / 102k / 142k / 81k |
| misc_tests | 27 | 0.47M |
| parse_with_opts / compare_tests / cjson_add | 6 / 10 / 31 | 72k / 0.88M / 0.30M |
| readme_examples / minify_tests | 3 / 7 | 0.20M / 93k |
| json_patch_tests (reads json-patch-tests/*.json) | 3 (each a file of cases) | 9.7M |
| old_utils_tests / misc_utils_tests | 5 / 1 | 0.68M / 26k |

**Interpreter: 21 of 21 programs print exactly what the native C prints:
158 tests, 157 pass and 1 ignored, as natively.** AArch64 code (make
check-native, QEMU virt, nb/nb_native.c, every function as AArch64
code: 308 to 356 functions a test module): the same, 21 of 21, the
tests' input files read through semihosting (about 35 s in QEMU virt).
cjson.nb itself on tests/pipeline/cjson.calls (every export, paths,
pointers, errors, the kept document, pieces, 101-deep nesting, out
buffers): 64 of 64 equal to the native C, interpreter and AArch64 code
(300 functions). cjson.sh adds about 40 s to make check (the 21
translations four at a time; make check took 2.4 minutes in all here).

### In the real shell (QEMU raspi3b, make card: cjson.nb is in modules/shell)

Boot: `[native] cjson: 300 functions, 332 KB`. From the terminal
(screenshots part7_*.png in the session's scratchpad):
- `call cjson_version`: "cJSON 1.7.18 (translated by tools/pipeline)",
  = 10718.
- `call cjson_pretty "{'a': [1, 2, 3], 'b': 'text'}" 0 0`: printed
  indented, = 33.
- a longer document in pieces: `call cjson_clear`, three `call
  cjson_append "..."`, then `call cjson_pretty "" 0 0` printed the
  whole object (name, cores, ok, list [1, 2.5, -3e-07, null], board
  {model, ram}), = 129; `call cjson_get "" "board.model" 0 0` printed
  Pi 3B+ (= 6), `"/list/1"` 2.5, `"board"` {"model":"Pi 3B+","ram":2048}
  after `call cjson_set "" "board.ram" "2048" 0 0`, `call cjson_count ""
  "list"` = 4, `"nothing"` = -2; `call cjson_diff "{'a': 1, 'b': [1]}"
  "{'a': 2, 'b': [1, 3]}" 0 0` printed the patch (= 77).
- Seen there: a text argument over 63 characters is cut by the
  terminal (the first long pretty said -1: not JSON); the pieces are
  the way. A printed line that starts with `[` is drawn by the
  terminal's window as a button row (winedit's rule; the terminal's
  footer has no `buttons: 0`), so cjson_diff's line looks like a button.

### Sizes and costs

| module | NB text | carried C | code lines | functions | AArch64 |
|---|---|---|---|---|---|
| cjson.nb | 993 KB | 276 KB (4 cJSON files, the wrapper, 56 C library files) | 26.7k | 300 | 332 KB |
| jsonfmt.nb (part 6) | 510 KB | 106 KB | 15.2k | 138 | 198 KB |

Parse and print, NB instructions in the module + in f64.nb/i64.nb
(interpreter; documents from tests/pipeline: 72 bytes; 3.9 KB of 26
objects {id, name, price 12.75 ..., tags, ok}; the same with whole
numbers):

| document | cjson_valid (parse) | cjson_minify (parse + print) | cjson_pretty | jsonfmt_pretty (parse + printf to the terminal) |
|---|---|---|---|---|
| 72 bytes | 26k + 11k | 60k + 26k | 61k + 26k | 78k + 17k |
| 3.9 KB, doubles | 0.98M + 0.18M | 1.72M + 0.36M | 1.75M + 0.36M | 3.06M + 0.27M |
| 3.8 KB, whole numbers | 0.80M + 0.08M | 1.34M + 0.10M | 1.41M + 0.10M | 2.89M + 0.17M |

cJSON takes about half of jsonfmt's instructions on the bigger
documents (jsonfmt prints every piece through printf to the terminal). A double printed by cJSON costs most: "%1.15g",
then sscanf back to compare, then maybe "%1.17g" (the 9-number line in
cjson.calls: 1.4M + 1.5M in f64.nb; 1e21 and DBL_MAX cost the most, as
part 6's printf table says).

### Would a NEos module benefit?

claudeapi.nb reads the API's JSON answers with its own small reader
(jkey, jskip, jstr: "reading JSON where it is"), and builds requests by
hand; cjson_get with JSON Pointers (fed by cjson_append, answers are
longer than 4 KB) could replace that reader. Not rewired (only noted);
it would also want cjson.nb parked (`park: 1`) when idle, as it is 1 MB
of text and 332 KB of code.

## Part 6: the C library (done 2026-12-02)

Translator version 6. Translated C can now use the C library: string.h,
ctype.h, stdlib.h (malloc, qsort, strtol, strtod ...), stdio.h (printf
and its family) and math.h. Nothing of it is written here: the C library
is musl 1.2.5 (MIT), the allocator picolibc 1.8.9's nano-malloc (BSD),
both translated by the pipeline like the program's own C; NEos's glue is
6 small files. tools/pipeline/libc/README lists every file, where it is
from and the edits.

### The design: what goes into the module, what is shared

Every module has its own memory and a shared module cannot touch it
(buffers between modules are copied, at most 4 KB a call). So:

- **Into the module** (translated with the program, private: inside it
  `malloc` is just `malloc`, not exported): every function that works on
  the caller's memory or keeps state for it. string.h, strings.h,
  ctype.h; malloc free calloc realloc; qsort bsearch; atoi atol atoll
  atof strtol strtoul strtoll strtoull strtod strtof; abs labs llabs div
  ldiv lldiv; snprintf sprintf vsnprintf vsprintf printf vprintf
  fprintf puts putchar fputs fputc fwrite fflush (stdout, stderr); the
  maths functions that write through a pointer (frexp modf) or that the
  library itself uses (ldexp scalbn __fpclassify); errno; abort, exit,
  assert's failure (a trap: a module is not a process).
- **Only what is used.** c2nb.sh finds the pieces as a linker does: the
  program's objects linked against the C library as an archive (one
  member a C file, built once in build/pipe/libc-*); the members wasm-ld
  pulls in (`--trace`) are the files the module gets, and nothing else.
  A program using strlen carries 1 file, one using printf 16-18.
- **Readable and checked**, like the program's C: every libc function
  under its C name with its C signature and line comments; the C files
  carried in ONE block `libc` (the shell keeps 12 blocks a module; a
  block held in memory may be larger than 32 KB), each file starting
  with `==== libc/src/... (musl 1.2.5, MIT licence: libc/COPYRIGHT.musl)
  ====` (picolibc's files carry their own BSD licence text);
  `c2nb.sh --check` takes them out and must get the same text. The
  shared headers (libc/include, musl's internal ones) are not carried;
  the module's header names them and the exact clang line for the
  library files.
- **Shared, one module: libm.nb** (modules/shell/libm.nb): C's maths
  functions of plain values, musl's libm translated by the pipeline
  itself (`c2nb.sh --name libm ... tools/pipeline/libc/libm/*.c *.h`;
  no program file: every function exported). acos acosh asin asinh
  atan atan2 atanh cbrt cos cosh erf erfc exp exp2 expm1 fdim hypot log
  log10 log1p log2 logb pow remainder sin sinh tan tanh tgamma nextafter
  ilogb, and acosf asinf atanf atan2f cbrtf cosf coshf expf exp2f expm1f
  hypotf logf log10f log1pf log2f powf sinf sinhf tanf tanhf. The
  translator sends a call to one of these to `libm_<name>` through the
  kernel; a double result's high word then from `libm__hi()` (part 4's
  rule, as f64.nb's). libm.nb itself calls f64.nb and i64.nb (musl's
  modern exp/log/pow work on the bits as 64-bit integers). sqrt floor
  ceil trunc rint fabs fmod round fmin fmax still go straight to f64.nb
  or a few NB lines (part 4).
- **Output, one place**: libc/src/neos/neos_stdio.c. Everything printf,
  puts, putchar, fputs, fwrite, fprintf(stdout/stderr) writes ends in
  one function that hands the terminal a line at a time:
  `term_print(buf, n)` (terminal.nb's, as other modules print; a line
  over 255 characters in pieces). stdout is line buffered (musl's 1 KB
  buffer: out at '\n', fflush(stdout), or full), stderr not. The module
  lists `// extern void term_print(buf, i32)`: the `buf` comes from a
  general rule added to the translator, a parameter of type
  `const neos_buf *` (libc/include/neos.h) is memory the kernel copies
  (`neos_out *` for `out`), read from the C's debug information.
- **malloc and NEos's memory** (libc/src/neos/sbrk.c, the rule): the
  heap is `__heap_base .. __heap_end` (clang's pages) first; more comes
  from memory.grow (NB's mem_grow), whose pages lie ABOVE the page NEos
  adds to every translated module (its top 24 KB: the bridge and the
  `string` constants; never handed out). So the heap is two regions;
  the grown pages follow one another. What is left of the first region
  when the first grow comes is not used (the free list keeps what it had
  taken). picolibc's nano-malloc: first fit from a free list in address
  order, neighbours joined on free, memory from sbrk, malloc zeroes.
  Tested: a 600 KB block, 400 blocks freed in a mixed order, realloc
  growth to 256 KB past other blocks.
- **long double is double** in the C library (wasm32's long double is
  binary128, which the translation has no maths for): musl's vfprintf,
  floatscan and strtod are written for any long double and run here as
  on arm or mips, where long double is double (4 files edited, marked).
  %Lf prints a double; strtold is left out.
- clang's own calls (memset/memcpy for a loop it recognises, struct
  copies) are now just calls to the module's translated memset/memcpy
  (p36's zeroing loop no longer needs avoiding).

The translator (wasm2nb_neos.js 6) changed only in general ways: the
`libc` block (files in tools/pipeline/libc are carried there, their
functions private); `buf`/`out` extern parameters from the types
neos_buf/neos_out; calls to libm's functions -> libm_<name>; C's static
functions of the same name in two files (a static inline helper in a
header) get _2, _3; a function exported under two names (weak_alias)
keeps its own; the header says where the C library pieces come from.
c2nb.sh: the library's files found and compiled (musl's flags), and
`c2nb.sh --again MOD.nb` translates a module anew from its carried C
(after a translator change; all PIPE_MODS were, their clang line now
names `-nostdinc -isystem libc/include`).

### Tests

- tests/pipeline/libm.sh (make check): libm.nb against the SAME musl C
  built natively for this computer (same headers; -Bsymbolic), on
  tests/pipeline/libm_calls.py's 7322 calls (every function on ~40 edge
  values: 0, -0, subnormals, the overflow edges, multiples of pi/2,
  infinities, NaN; and 120 random arguments each, a third of them random
  bit patterns over every exponent): **7322 of 7322 equal bit for bit**
  (a NaN only as a NaN). Interpreter: 40M NB instructions for all.
- musl against this computer's glibc on the same arguments (a report,
  tests/pipeline/libm_ulp.c): at most 1 ulp apart for every function but
  cbrt (2 ulp; glibc's cbrt is the less exact one) and tgamma (4 ulp);
  exp exp2 expm1 log log2 log1p pow and most float functions identical
  on all of them.
- Six new programs, every answer against the same C built natively with
  glibc (libm: with the same musl libm linked in), interpreter:
  - p38_libstring: string.h, strings.h, ctype.h (every class on every
    byte value, overlapping memmove both ways, strtok/strtok_r, strdup,
    strndup, stpcpy ...): 46 calls.
  - p39_printf: 22 integer formats on 0, ±1, 42, INT_MIN, INT_MAX ...;
    long long (LLONG_MIN ...); 20 double formats (%f %.0f %.2f %.17g %g
    %e %.3e %E %G %10.4f %-12.3e %+.1f %#.0f %.20f %.10g %#g %015.3f
    % .5e %.0e %.30g) on 20 values (0.1, 1e21, 5e-324, NaN, ±inf, -0.0,
    DBL_MAX, 2.2250738585072014e-308, 1/3, 9.5, 0.05 ...); %a on normal
    numbers; strings, %c, %%, %*.*s; snprintf's truncation and return
    value; %n; printf/puts/putchar/fputs/fprintf to stdout (`o` calls:
    the lines printed compared): **607 of 607 equal to glibc's text**.
  - p40_malloc: many small blocks, a big one (40, 200, 600 KB: past the
    first region), mixed-order frees, realloc doubling 15 times, calloc
    zeroing over a freed dirty block, a linked list of 1000, malloc(0),
    huge sizes, calloc's overflow: 14 calls.
  - p41_stdlib: strtol/strtoll/strtoull in bases 0 2 8 10 16 36 on 25
    inputs (overflow, "0x", spaces, signs, empty), atoi, strtod/strtof/
    atof on 33 inputs (subnormals, "1e-400", "1.8e308", "inf", "nan",
    hex floats, the halfway cases 9007199254740993 and
    1.00000000000000011102230246251565404236316680908203125, 30 digits),
    qsort up to 1000 ints both ways, qsort+bsearch on strings, abs/div,
    assert (a false one traps in __assert_fail): 459 calls.
  - p42_libm: pow exp log sin cos tan atan2 asin acos hypot cbrt sinh
    cosh tanh asinh acosh atanh log2 log10 log1p expm1 exp2 erf erfc
    tgamma sinf cosf expf logf powf atan2f through libm.nb, frexp ldexp
    modf scalbn in the module, a compound-interest table and a Simpson
    integral: 75 calls, bit for bit.
  - p43_jsonfmt: the demo's C and bad/edge JSON, the printed lines
    compared: 27 calls.
- piperun learned `s` calls (a char * result compared as text), `o`
  calls (what the call printed: NB through term_print, the native C's
  stdout captured), and runs a `--with` module's init with its own data
  blocks (libm.nb's tables) and links it to the modules before it.
- tests/pipeline/libc_sizes.sh: the sizes below.

### The demo: modules/demo/jsonfmt.nb

tools/pipeline/examples/jsonfmt.c: a JSON pretty-printer with a numbers
report, ordinary C: a recursive-descent parser building a tree of
calloc'd nodes (strdup'd strings, realloc'd member arrays), printf with
`%*s` indentation and `%.15g`, strtod for the numbers, qsort for the
median, sqrt/pow/exp/log for the standard deviation and geometric mean.
138 functions in the module (41 C library files carried), 506 KB of NB
text. In the real shell (Pi QEMU, `make card`; libm.nb on the card in
modules/shell): `[native] jsonfmt: 138 functions, 198 KB`, `[native]
libm: 150 functions, 447 KB`; from the terminal:
`call jsonfmt_example 1` printed the indented JSON and the report
(numbers 8, sum 100.6000, mean 12.5750, median 13.0000, std dev 2.2747,
geo mean 12.3074, range 7 .. 15) and returned 13;
`call jsonfmt_report "[3, 1, 4, 1, 5, 9, 2, 6, 5, 3]"` (the string
bridged into the module's memory, read by the C as a char *): numbers
10, sum 39, mean 3.9, median 3.5, std dev 2.3431, geo mean 3.1533 (all
right); `call jsonfmt_pretty "{'pi': 3.14159, 'tags': ['c', 'nb'],
'ok': true}"` printed it indented (= 6).

### Sizes: what each piece adds to a module (tests/pipeline/libc_sizes.sh)

A one-function program using one piece; C library files pulled in, NB
code lines (instructions), the module's bytes without the carried C,
and the bytes of the carried C library:

| uses | files | code lines | NB bytes | libc block |
|---|---|---|---|---|
| nothing (the base) | 0 | 10 | 4.9 KB | 0 |
| strlen | 1 | 106 | 7.4 KB | 0.7 KB |
| memcpy (a size known at run time) | 1 | 705 | 23 KB | 3.2 KB |
| ctype (isalpha, toupper) | 1 | 33 | 6.3 KB | 0.3 KB |
| atoi | 1 | 139 | 7.8 KB | 0.5 KB |
| strstr (two-way search) | 6 | 1381 | 32 KB | 7.3 KB |
| strtol | 8 | 1384 | 49 KB | 10 KB |
| qsort (smoothsort) | 3 | 1514 | 41 KB | 9.8 KB |
| malloc + free | 7 | 669 | 23 KB | 25 KB |
| calloc + realloc | 10 | 1548 | 46 KB | 35 KB |
| snprintf (any format: musl's printf is one function, doubles included) | 16 | 6160 | 186 KB | 37 KB |
| printf to the terminal | 18 | 6184 | 187 KB | 38 KB |
| strtod | 9 | 3563 | 106 KB | 20 KB |
| frexp | 1 | 80 | 11 KB | 0.6 KB |
| pow (libm.nb: only the call) | 0 | 23 | 6.8 KB | 0 |
| all of the above together | 30 | 10948 | 308 KB | 82 KB |

libm.nb: 89 musl files, 150 functions, 730 KB of NB text (210 KB of it
the carried C), 447 KB of AArch64 code; its init copies 12 data blocks
(musl's tables) in 2.8M NB instructions, once at load.

### Costs (NB instructions, interpreter; "+ out": in f64.nb/i64.nb)

| call | NB instructions |
|---|---|
| strlen + strnlen of 5 characters (p38 lens) | ~300 |
| malloc + free (the list of 1000: 391k for all, work included) | ~350 |
| snprintf "%d" | 2.3k |
| snprintf "%f" / "%.17g" of 0.1 | 4.3k + 3.3k out / 5.3k + 3.3k out |
| snprintf "%e" of DBL_MAX | 38k + 227k out |
| strtod("0.1") | 2.1k + 4.3k out (78 calls) |
| strtod of DBL_MAX's 17 digits | 367k + 3.5k out |
| strtol("42") | ~430 |
| qsort of 1000 ints | 3.6M |
| libm: log(3.14) | 245 + 5.6k out (61 kernel calls) |
| libm: exp(18.3) | 232 + 4.9k out (50 calls) |
| libm: sin(80.3) | 363 + 8.0k out (76 calls) |
| libm: sin(1e109) (Payne-Hanek reduction) | 3.7k + 34k out (341 calls) |
| libm: pow(11.2, -11.8) | 712 + 15.9k out (164 calls) |
| libm: cbrt(3.14) | 174 + 6.3k out (50 calls) |
| jsonfmt_example 1 (parse, print, report) | 238k + 158k out |

Averages over libm.sh's arguments a function are in its output. Every
double op is a kernel call to f64.nb (the pipefast stub's subject); a
libm call is 50-350 of them.

### Left (part 8, and later)

- setjmp/longjmp: not in this part; part 5's plan stands (clang's
  `-mllvm -enable-emscripten-sjlj`, the four helpers in C with the C
  library, translator-written invoke_* and the threw flag). Needs
  nothing new from part 6 but malloc, which is here now.
- Not in the C library: files (fopen), time, locale functions,
  strerror, the scanf family, wide-character functions beyond printf's
  %lc/%ls, long double maths. (Part 7 added sscanf and its family,
  localeconv, and reading files with fopen.) A program calling one gets an extern
  nobody answers; the libc README says what is there.
- On the watch: term_print is the Pi's terminal; a translated program's
  stdout there needs chat.nb's agent_print or a window (one line in
  neos_stdio.c, or a second glue file chosen per device).
- The size of printf (186 KB of NB for any snprintf) is musl's one
  printf_core with fmt_fp; a module that prints only integers could
  take a smaller printf (picolibc's tinystdio has an integer-only one)
  if it matters.

### Part 7: candidates for a real library end to end (part 7 took cJSON)

Given what now works (the C library, libm, function pointers, 64-bit
numbers, doubles; not yet setjmp):
1. **cJSON** (MIT, one 3k-line file + header): malloc/free through
   hooks (function pointers), strtod, sprintf("%1.15g"/"%1.17g"),
   string.h, fabs/floor; no setjmp, no files. It is the closest to
   jsonfmt, has its own test suite (tests/ with Unity: translate the
   tests too), and is used as is by real C programs. The first choice:
   proves a library nobody wrote for NEos runs unchanged.
2. **miniz's inflate (tinfl) / zlib's inflate** (MIT / zlib licence):
   big tables, bit twiddling, large buffers, speed: a streaming
   deflate.nb that png.nb and the genesis modules could share (png.nb
   now has its own streaming DEFLATE: "to move into deflate.nb"), and a
   real measure of translated C against hand-written NB on the same job.
3. **Lua 5.4** (MIT, ~30k lines): the stepping stone to MuJS: doubles,
   printf("%.14g"), strtod, function pointers everywhere, malloc via its
   allocator hook, and setjmp/longjmp for errors: the part 8 machinery on
   a smaller, very well tested engine. After part 8's sjlj.
(A regex library, e.g. musl's TRE regcomp/regexec, is a good small
alternative to 2: malloc-heavy, recursive, tables.)

## Part 5: function pointers, switches, deep nesting (done 2026-12-02)

Translator version 5. C's function pointers (WebAssembly call_indirect)
and switches (br_table) done properly, and C nested deeper than NB's 32
blocks no longer refused.

### Calls through function pointers

In C built for WebAssembly a function pointer is a number: the
function's slot in the table clang lays out (slot 0 empty, so NULL is no
function). A call through one is a call of the dispatch function of its
type (the C type: parameters and result), the slot the last argument:

```
// A call through a C function pointer of type (i32) -> i32.
// The pointer is the function's slot in the table; 120 functions of this type, found by halving (at most 7 compares, then the call):
//   1: i0                 2: i1                 3: i2                 4: i3
//   ...
// Any other slot (empty, or a function of another type) traps, as WebAssembly does (C: undefined).
func __nb_dispatch_0 -> i32
  param a0
  param slot
  get slot push 61 lt_u
  if    // slots 1 to 60
    get slot push 31 lt_u
    if    // slots 1 to 30
      ...
        if    // slot 1
          get slot push 1 ne
          if
            get slot call __nb_trap_call_through_bad_function_pointer
          end
          // slot 1: i0
          get a0 call i0
          return
        end
        // slot 2: i1
        get a0 call i1
        return
```

- Halving over the slots that hold a function of that type (a balanced
  if-tree: no jump tables in NB), each leaf naming its C function. A
  leaf checks its slot only where the halving left other numbers
  possible (the first and last slot, and where slots of another type or
  empty ones lie between): a table of one type in a row needs no check
  but at its ends.
- Wrong type, empty slot, any other number: a trap in
  `__nb_trap_call_through_bad_function_pointer` (0: in
  `__nb_trap_call_through_null_function_pointer`), so the message reads
  `__nb_trap_call_through_null_function_pointer: div by zero` (NB has no
  trap with a text; the function's name is the text). C calls this
  undefined; WebAssembly traps; so does the translation.
- 64-bit and double parameters and results as everywhere (two values,
  the result's high half in `__hi`).
- All eight element segment forms are read (WebAssembly 2.0: active with
  an offset `i32.const` or `global.get` of a constant global, passive,
  declared, function indexes or `ref.func` / `ref.null` expressions);
  only active segments of table 0 fill the table. `table.size` is a
  constant (the table never grows). `table.get/set/grow/fill/copy/init`,
  `elem.drop`, `ref.func/null/is_null` as values, and a call_indirect
  through any table but 0 are refused with a message: C's own function
  pointers never need them (clang writes them only for its __funcref
  extension or hand-written WebAssembly). An imported table is refused.
- Function pointers and other modules (decided, for now):
  - a pointer TO an imported function works: the table holds the import
    like any function and the dispatch calls it by name through the
    kernel (`// in another module, called by name`; a 64-bit result's
    high half from `MODULE__hi()`); tests p11 `via_ptr`.
  - a function pointer handed TO another module cannot work (it is a
    slot in this module's table; the other module would read it as one
    of its own): refused where the C says so. The translator reads the
    import's C declaration from the DWARF (-g, which c2nb.sh always
    gives) and a call passing a function pointer parameter makes the
    calling function a stub: "passes a C function pointer to host_apply
    (its parameter 1), a function in another module ... (not translated;
    part 5)" (p11 `give_cb`, a `t` line). Without DWARF, or a pointer
    hidden in an int or a struct, it cannot be seen: the number arrives
    and means nothing. A callback across modules would need a name
    (module + function), not a number: a later design, if ever wanted.
  - an exported function may return a function pointer and take it back
    (an opaque number, called inside the module): works.

### Switches (br_table)

- A balanced binary tree of `lt_u` compares over the case number, with
  cases next to each other going to the same place one range, and (new)
  ARITHMETIC RUNS: cases next to each other whose targets are blocks of
  a switch laid flat (`__goN`) or parts of a region (`__stN`, below) in
  step become one leaf `__goN = c - __case` (no compares between them).
  clang's 500-case switch is one run (its case 0 often apart: a run may
  start at any case).
- A switch laid flat (part 2: clang's chain of nested blocks, one a
  case, laid out as one block and a guard `if __goN >= j` a case) now
  groups its guards in up to three levels (groups of groups above 300
  cases), so a case passes about 3 x cube root of the cases tests, not
  2 x square root: a 1000-case switch's last case 147 instructions, was
  218.
- A switch on strings (p34: FNV-1a hash, the cases the words' hashes)
  is sparse: clang writes compares, the translation follows them.

### C nested deeper than 32 blocks: parts

When a function is still deeper than NB allows after switches are laid
flat, its deepest region (a block, loop or if with all inside it) is
laid out as PARTS: one loop that runs one part at a time, a local
`__stN` saying which part runs next, found by halving (the same tree as
the dispatch). Each loop's start, each else, and each place after an if
or after a block that a branch leaves to, starts a part; going there
sets `__stN` and goes round the loop:

```
  // the block at p35_deepnest.c:17 is nested too deep for NB (32 blocks): laid out as parts,
  // one at a time in a loop; `__st1` says which part runs next (found by halving)
  push 0
  set __st1
  block
    loop
      get __st1 push 8 lt_u
      if    // parts 0 to 7
        ...
          // part 3: the loop at p35_deepnest.c:19
          ...
          push 4  set __st1  jump 2
```

- Values the WebAssembly had on its stack across such a place (a block
  result, a value under a loop) go through locals `__s0 __s1 ...`
  (`__sf0` a float; a 64-bit value two), named in the part's comment.
- Shallow code inside a region stays as it was (NB blocks, ifs, loops);
  only what is deeper than a level's `keep` becomes parts. Levels tried
  in turn, only when the plain translation is too deep: regions from
  12 deep (keep 3), 6 (keep 2), 2 (keep 1), 0 (everything a part). Each
  level in two passes: the first finds the parts in the order they
  start, the second writes them with the halving tree.
- A region is about 2 + log2(parts) deep inside, plus a switch's tree
  in a part (log2 of its targets): with the region at the top of the
  function, more than 2^27 parts and cases together would be too deep.
  In practice nothing valid that clang writes from C is refused for
  nesting now.
- Cost of a part change: 3 instructions + 4 a halving level (+ 2 a
  carried value). Everything laid out as parts (`W2NB_PARTS=4`, a test
  setting: every block, loop and if a part) costs 22-32% more
  instructions on whole programs (p36 4.45M -> 5.56M, p33 120k -> 158k,
  p37 1.58M -> 1.92M, p26 0.90M -> 1.15M); a real deep function lays
  out only its deep region.
- `W2NB_PARTS=L` (1-4) forces level L for every function: all 37 test
  programs give C's answers at every level (checked by hand); make check
  runs tests/pipeline/parts.sh: hand-written WebAssembly carrying values
  across blocks, loops and ifs (parts_carry.wat: an i32, an f32 and an
  i64 under blocks, block results, a br_table with values; 15 values
  through locals at level 4) against node's own WebAssembly, and six C
  programs at level 4.

### Still refused (each with a message in the module's header, the function a stub that traps)

Tail calls (-mtail-call), SIMD, bulk memory (-mno-bulk-memory is
given), exceptions (try/catch/throw: setjmp below), multi-value blocks
and results, the table instructions above, imported tables, memories
and globals, an i64/f64 result from an import without a module name
(part 3), C's maths library beyond fmod/round/fmin/fmax/sqrt/floor/...
(part 6), and calls of libc functions not in the module (memset, memcpy
from a loop clang recognises: part 6; p36 avoids one).

### Data blocks: the shell's limits (found here)

exprcalc's C has 35 symbols with data (tables, 24 strings); the shell
keeps 12 data blocks a module (DATA_MAX in shell/shell_host.c) and the
footer's `data:` list in 79 characters (CAS10_VAL): NEos would have
loaded 12 and never copied the rest in (the update test caught the list).
Now: more symbols than 11 (12 less the C's source) share blocks,
neighbours with the smallest span first (big tables keep their own),
the comment above a shared block naming each C symbol in it and where
(`//   +38 (at 8951): 15 bytes, C: a string constant`); names shortened
where the list would not fit; C's string constants always as text.
piperun now fails a module with more than 12 blocks or a longer list.

### Tests

Six new programs, every answer against the same C compiled natively:
- p32_fptable120: 120 int functions, 24 of long long, 24 of double, 8
  of float in one table; each through its type's dispatch; every int
  function once; pointers in a struct chosen at run time, compared,
  passed on; a NULL pointer, a made-up number, -1 and a pointer of the
  wrong type trap (`t` lines: piperun's new kind, `t fn args ~ TEXT`:
  the call must trap with TEXT in the message): 35 calls.
- p33_objects: a small object system (a class is a struct of method
  pointers, area/perimeter/scale/id (long long)/ratio (double); a square
  and a triangle override and call the parent's), a qsort written in C
  with comparison callbacks (ints up, down, by size; structs with long
  long values by key; strings), callbacks with a context pointer, an
  event table filled at run time: 49 calls.
- p34_switch500: a state machine driven by a 500-case switch (each case
  calls one of five functions: no lookup table), a 1000-case switch, a
  switch on strings by FNV-1a hash, GNU case ranges: 40 calls.
- p35_deepnest: 24 nested loops each with an if, 45 nested ifs with
  elses, 12 nested loops with continue and a goto out of the middle, a
  switch at the bottom of 14 nested loops with ?: calls: 16 calls (the
  translator before part 5 refused 2 of the 4 functions, 7 of 16).
- p36_vm: a bytecode machine (push, arithmetic, compare, jumps, calls
  with frames, locals) run three ways: computed goto (GNU `&&label`,
  `goto *ops[op]`; clang makes it a switch in a loop), a switch, a table
  of handler functions; factorial, recursive fib, gcd printing, a
  program built at run time, a bad opcode: 20 calls. The shape of a
  script engine's inner loop (part 8).
- p37_exprcalc: the demo's C (below): 50 calls.
- p11_import grew: a pointer to the imported function in the table, and
  the refused one (a function pointer handed to an import).

Results:
- Interpreter (make check): 37/37 programs, 1016 calls, checker 0
  errors 0 warnings, each module's carried C translates to the same
  text; tests/pipeline/parts.sh passes.
- AArch64 code (make check-native, QEMU virt): 37/37, every function
  compiled by nb/nb_native.c (p32: 202 functions), the same answers,
  the traps included.
- The real shell (QEMU raspi3b, `make card`): modules/demo/exprcalc.nb
  loads at boot (`[native] exprcalc: 61 functions, 34 KB`); from the
  terminal, strings bridged into the module's memory:
  `call exprcalc_calc "x = 7; y = x * (x + 1) / 2; y % 10"` = 8,
  `call exprcalc_calc "max(3, 9) ** 2 - gcd(84, 36)"` = 69,
  `call exprcalc_calc "a = 5; a > 3 && a < 10 ? a * 100 : -1"` = 500,
  `call exprcalc_example 6` = 69, `call exprcalc_calc "x * 6 + y"` = 70
  (the variables kept between calls), `calc_code_size` = 8,
  `call exprcalc_calc "foo(1)"` = 0 and `calc_error` = 4 (no such
  function), `sqrt(1000000) + abs(-12) + min(4, -4)` = 1008,
  `2 ** 3 ** 2` = 512 (to the right).

### The demo: modules/demo/exprcalc.nb

A small calculator in the way real interpreters are written: a Pratt
parser (each token's prefix and infix parse functions and precedence in
a table of function pointers, as clox in "Crafting Interpreters"),
compiling to bytecode for a machine whose instructions are a table of
handler functions, and named functions (abs min max gcd sqrt pow) in a
table of their own. 61 functions, two dispatch functions (30 void
functions: the parse functions and the handlers; 6 named functions,
int -> int), 12 data blocks (the tables, the examples' text), the C in
block `source`. In PIPE_MODS (make check checks it against its C).

### Costs, before (translator 4) and after (5): NB instructions, interpreter

`sh tests/pipeline/measure.sh OUT part5 OLD.js` (OLD.js: `git show
d453464:tools/pipeline/wasm2nb_neos.js`) prints all of it.

| call | before | after |
|---|---|---|
| through a pointer, 120 functions of a type (call_i, slot 1 .. 120) | 24 .. 506 (a compare a slot before it) | 44 .. 58 |
| every one of the 120 once (sum_i, loop and callee included) | 33210 | 7506 |
| 24 long long functions, through a pointer | 45 .. 150 | 61 .. 78 |
| 24 double functions, through a pointer | 30 .. 126 | 46 .. 54 |
| 5 functions of a type (p17, all calls) | 1399 | 1375 |
| 3 functions of a type (p9, all calls) | 116 | 120 |
| a 500-case switch, one case (one_step) | 60 .. 214 | 64 .. 134 |
| its default | 127 | 71 |
| 5000 steps of the state machine | 722644 | 532040 |
| a 1000-case switch, one case (sel1000) | 64 .. 218 | 38 .. 147 |
| 144 of its cases (sel_sum) | 28298 | 14701 |
| the bytecode machine, all 20 calls (p36) | 5145594 | 4452202 |
| the calculator, all 50 calls (p37) | 1602586 | 1575962 |

The dispatch itself: 4 instructions a halving level (log2 of the
functions of that type) + 4 where the leaf checks + the arguments; a
small table (3 functions) costs a little more than the compare chain
did, from about 5 functions on it costs less, and the most a call costs
grows with log2, not with the table. A switch case: 4 a tree level to
find its run or range, 4-5 for the run, then the flat chain's guards (up
to 3 x cube root of the cases).

### Left for part 6 (the libc pieces), and setjmp/longjmp for part 8

Part 6, unchanged in scope: memcpy memset memmove memcmp strlen strcmp
strchr ... (clang also calls memset/memcpy for loops it recognises, as
p36's zeroing loop: today that is an import with no one to answer it),
malloc/free over `__heap_base .. __heap_end` and memory.grow (the rules
in part 2's "Memory"), printf-style output through one imported
function, compiler-rt pieces; C's maths library (pow exp log sin ...,
musl's or picolibc's, translated with the rest: doubles through f64.nb).
Large C sources: the shell keeps 12 blocks a module and a block's text
is meant to be at most 32 KB (DATA_BLOCK_MAX) unless the shell leaves it
in the file (lazy): a big library's source (MuJS ~15k lines) needs
several source blocks or the lazy path, to check in part 7.

setjmp/longjmp (MuJS's errors, part 8): WebAssembly has no way to leave
several functions at once except its exception proposal, which NB does
not have, and clang's own `-mllvm -wasm-enable-sjlj` needs exactly that
(a `tag`, `throw`, `try_table`). But clang 18 here also has
`-mllvm -enable-emscripten-sjlj` (checked: it builds for wasm32 without
Emscripten): LLVM itself rewrites every function that calls setjmp
(splits it at the setjmp, a switch on "which setjmp returned" after each
call) and turns each call that might longjmp into an import
`invoke_vii(fnptr, args)`; longjmp becomes `emscripten_longjmp(env,
val)`; it also needs `saveSetjmp`, `testSetjmp`, `getTempRet0`,
`setTempRet0` and malloc/free (the table of active setjmps). So it can be
built on what exists, as a translated exception: (1) the four helpers in
C (Emscripten's are ~60 lines), translated with the module; (2) the
translator writes `emscripten_longjmp` as: set module globals `__THREW__`
and `__threwValue` (the jmp_buf and the value), and return; (3) after
every call in a function that can reach longjmp (from the call graph;
calls through pointers counted as all), `global_get __THREW__ if return
end` (3 instructions a call): the unwinding, function by function, back
to the nearest `invoke_*`; (4) `invoke_*` written by the translator: the
call through the dispatch function, then the threw flag left for LLVM's
rewritten code, which asks testSetjmp and jumps to its setjmp's case.
No NB or kernel change; a longjmp never leaves the module (MuJS is one
module). Cost: the flag check after calls in the functions that can
throw, and invoke_* calls on the try paths. The other road (MuJS's
js_throw/js_try rewritten to return codes) touches the engine's C;
the translated way keeps MuJS as it is.

## Part 4: doubles (done 2026-12-01)

C's `double` (WebAssembly f64) is translated, on part 3's two-slot
machinery; the maths calls modules/shell/f64.nb through the kernel (the
person's decision, as for i64: one copy of the code at run time,
nothing copied into the module).

### The rule (also in every translated module's header that uses doubles)

- A double is its 64-bit IEEE pattern as two NB values, the LOW word
  first, then the HIGH word (sign, exponent, top 20 bits of the
  fraction): the same two stack slots as an i64 (marked L, H in the
  translator), two locals or globals (`x_lo`, `x_hi`), two parameters.
  So everything part 3 does with a 64-bit value (drops, selects, block
  results, branches, call_indirect dispatch, __hi) works for a double
  unchanged, and a double reinterpreted as a 64-bit number (or back) is
  nothing at all (a comment line).
- ONE RULE FOR BOTH: a function whose result is a double returns the low
  word and leaves the high word in the module's global `__hi`; an
  exported one makes the module export `<module>__hi`. A caller in the
  same module reads `global_get __hi` right after the call.
- WRITTEN INLINE (only moves bits or touches the sign bit, each one line
  with a comment): `f64.const` -> `push LO  push HI    // 3.5 (double)`
  (the decimal value in the comment, shortest text that reads back;
  NaN, infinity); local/global get/set/tee; loads and stores as two words
  (`tee __a  load OFF  get __a  load OFF+4`); select (half by half);
  `fabs` (`push 2147483647  and` on the high word), `-x` (`push
  -2147483648  xor`), `copysign` (`set __yhi  drop  push 2147483647 and
  get __yhi  push -2147483648  and  or`); f64 <-> i64 reinterpret
  (nothing); `!=` is `call f64_eq  eqz`.
- CALLS f64.nb (everything that computes): `+ - * /`, sqrt, min, max
  (WebAssembly's: a NaN wins, -0 below +0, which is what f64_min/max do),
  floor, ceil, trunc, nearest (`call f64_add  call f64_hi`); == < > <= >=
  (`call f64_lt`: a plain 0/1, false with a NaN); conversions: int,
  unsigned, long long, unsigned long long to double (`f64_from_s32`,
  `_u32`, `_i64`, `_u64`), double to them (`f64_to_s32_trunc`,
  `f64_to_u32_trunc`, `f64_to_i64_trunc`, `f64_to_u64_trunc`), float <->
  double (`call __nb_fbits  call f64_from_f32bits  call f64_hi`, `call
  f64_to_f32bits  call __nb_bitsf`: an f32's bits through the scratch
  word, part 2's helpers), float -> long long (exactly to a double first,
  then truncated). Each module lists what it uses as `// extern i32
  f64_add(i32, i32, i32, i32)` lines.
- Long long -> float (`f32.convert_i64_s/u`) is NOT done through a
  double (that rounds twice: 2^63 + 2^39 + 1 would come out low): a
  helper in the module, `__nb_u64_to_f32`, keeps the top 32 bits with
  every lower bit as one sticky bit, rounds once with part 2's `__nb_u2f`
  and adds the shift to the exponent (f32 work, NB's own f32 unit).
- Trapping: WebAssembly's i32/i64.trunc_f64 trap on NaN and out of
  range; C leaves those undefined. The translation follows C's practice
  on most machines and the saturating forms: toward zero, NaN gives 0,
  beyond the range the nearest end (unsigned: below 0 gives 0). The
  trunc_sat ops (clang's -mnontrapping-fptoint) call the same functions.
  clang itself puts range checks around `(int)x` (as compares, so the
  saturating answer is rarely reached).
- C's maths library: what clang writes as WebAssembly instructions
  (sqrt fabs floor ceil trunc rint nearbyint copysign) is above. What it calls by name: `fmod` ->
  `f64_rem` (exact, the sign of a), `round` -> `f64_round_away` (halves
  away from zero), and sqrt/floor/ceil/trunc/rint/nearbyint/fabs if
  they come as calls (-O0) -> f64.nb straight away; `fmin`/`fmax` (C's
  rule: a NaN is passed over, unlike f64.min) are written by the
  translator in NB (`fmin_`, `fmax_`: f64_isnan, then f64_min), only
  when the C uses them. The rest (pow exp log sin cos atan2 hypot ...):
  the function calling it becomes a stub that traps, "calls pow, from
  C's maths library: not yet, part 6 (libc)".

f64.nb got (each tested in tests/test_f64.c against the C library, on
the specials, every pair, and 100000 random cases): `f64_nearest`
(halves to even: WebAssembly nearest, C rint), `f64_round_away` (C
round), `f64_to_u32_trunc` and `f64_to_u64_trunc` (unsigned, toward
zero, saturating). f64_min/f64_max already followed WebAssembly's rule
(NaN wins, -0 < +0), checked.

### What it looks like (tests/pipeline/p27_f64math.c, -O2)

```
// C: double horner(double x)
//    p27_f64math.c lines 10
export func p27_f64math_horner -> i32
  param x_lo
  param x_hi
  // p27_f64math.c:10  double horner(double x) { return (((3.5 * x - 2.25) * x + 0.125) * x - 7.0) * x + 1e-3; }
  get x_lo  get x_hi
  push 0  push 1074528256    // 3.5 (double)
  call f64_mul  call f64_hi    // a * b (double)
  push 0  push -1073610752    // -2.25 (double)
  call f64_add  call f64_hi    // a + b (double)
  get x_lo  get x_hi
  call f64_mul  call f64_hi    // a * b (double)
  ...
  push -755914244  push 1062232653    // 0.001 (double)
  call f64_add  call f64_hi    // a + b (double)
  global_set __hi    // the high half of the result
end
```

and a conversion C guarded itself (p29, `(unsigned)x`):

```
  get x_lo  get x_hi
  push 0  push 1106247680    // 4294967296.0 (double)
  call f64_lt    // a < b (double; false if either is NaN)
  get x_lo  get x_hi
  push 0  push 0    // 0.0 (double)
  call f64_ge    // a >= b (double; false if either is NaN)
  and
  ...
    call f64_to_u32_trunc    // (unsigned) of a double: toward zero (NaN and below 0 give 0, beyond the range its end)
```

### Tests

- p10 (float and double) now passes, and five new programs, every
  answer compared with the same C compiled natively, a double by its 64
  bits (a NaN only as a NaN: f64.nb gives the positive default NaN, x86
  the negative one): p27_f64math (+ - * / on 0.1, 1e308, inf, -0,
  subnormals, 2^53 + 1; a Horner polynomial, the harmonic sum, a
  product, Kahan's sum, int/unsigned/float mixed in, x^n by squaring to
  2^1024 and 2^-1074, a static double between calls: 62 calls),
  p28_f64round (sqrt fabs floor ceil trunc rint nearbyint round copysign
  fmod fmin fmax on halves, -0, NaN, 2^52 - 0.5, inf; the six compares
  and isunordered as bits on NaN, -0, subnormals; clamp, max, three-way
  compare: 98 calls), p29_f64conv (double <-> int, unsigned, long long,
  unsigned long long, float, both ways: 2^31, 2^32, 2^53 + 1, 2^63,
  2^64 - 2048, -2^63, NaN, inf, subnormal floats, 1e40 to float, the
  double-rounding case 2^63 + 2^39 + 1 to float; saturating C versions;
  the bits both ways; round trips; float averaged in double: 117 calls),
  p30_f64sat (built with -mnontrapping-fptoint, a program may now say
  `// C2NB_OPT: FLAGS` and run.sh uses them: the trunc_sat ops: 19
  calls), p31_f64prog (Newton's square root, mean and variance of a
  table of doubles, a struct with double fields moved and measured,
  a polygon's area, C function pointers double -> double through the
  dispatch function, Simpson's rule through a pointer, a double written
  as decimal text by C (fixed point, 6 places) and hashed, float lerp in
  double: 47 calls).
- tests/pipeline/pipeline_run.c: the `l` lines take `d` (double: two NB
  arguments, low word first) and `f` (float: one) letters in SIG beside
  `l` and `i`; a double argument is any text strtod reads (nan, inf, -0)
  or `bits:0x...`; the native C is called with whole numbers in the
  integer registers and doubles/floats in the floating-point ones (as
  both x86-64 and AArch64 pass them); the WANT file keeps doubles as
  their bits. `--with` takes f64.nb beside i64.nb; run.sh, c2nb.sh and
  make check-native pass it to modules that call f64_*.
- Interpreter (make check): 31/31 programs, 833 calls, every one equal
  to the C, checker 0 errors 0 warnings, each module's carried C
  translates to the same text. test_f64: 0 failed of 8.8 million checks
  (the new functions included).
- AArch64 code (make check-native, QEMU virt): 31/31 programs, every
  function of each module and of i64.nb and f64.nb compiled by
  nb/nb_native.c (p29: 33 functions), the same answers and counts;
  test_f64 as native code passes too.
- The real shell (QEMU raspi3b, `make card`): modules/demo/dstats.nb
  (p31's C, translated with `--name dstats`; in PIPE_MODS) loads at boot
  (`[native] dstats: 30 functions, 29 KB`, f64.nb 77 functions, parked
  until its first call). From the terminal: `call dstats_sqrt_milli 2`
  = 1414; `call dstats_newton_sqrt 0 1073741824` (2.0) = 1719614412 and
  `call dstats__hi` = 1073127582 (0x3FF6A09E 667F3BCC, what the C's
  Newton loop gives); `call dstats_stddev_milli 10` = 4124; `call
  dstats_simpson_milli 1 0 3` = 9000 (the integral of x^2 from 0 to 3);
  `call dstats_fmt6_hash 1413754136 1074340347` (pi) = 308772371 (the
  C's hash of "3.141593"). `calls dstats`: f64_hi 567, f64_add 234,
  f64_mul 227, f64_from_s32 71, i64_hi 41, i64_sub 29, i64_div_s 28,
  i64_mul 28 (fmt6's digits are long long).

### Costs (NB instructions, interpreter; f64.nb's own counts from test_f64)

| op | through the kernel (caller + f64.nb) | 
|---|---|
| + - | 2 + ~180-190 + 2 (f64_hi) |
| * | 2 + ~290 + 2 |
| / | 2 + ~520 + 2 |
| sqrt | 2 + ~500 + 2 |
| compare | 1 + ~40-46 |
| floor ceil trunc nearest | 2 + ~90-110 + 2 |
| int -> double | 2 + ~63 + 2; double -> int: 1 + ~25 |
| float <-> double | 2-3 + ~30-70 (+2) |
| fmod | 2 + ~240 for close exponents, up to ~2000 far apart |
| const, load, store, move, abs, neg, copysign | inline: 1-10 |

Per program: newton_sqrt(2): 212 instructions in the module + 6208 in
f64.nb over 44 calls; the mean of 10 doubles 259 + 2357 in 24 calls;
Simpson's rule over 64 steps through a pointer to newton_sqrt 17590 +
472813 in 3555 calls. In NEos each of those calls is also a pass through
the kernel's trampoline (domain check, arguments copied): two passes a
double result (the op and f64_hi). So double-heavy C is correct and
slow: about 100x a native double op in instructions, more with the
trampoline. What would make it faster, when wanted (not done; the
person's call): an f64 op returning the high word through an `out` word
or a two-value return (one kernel pass, not two), compares and
conversions written inline, or (bigger) a double unit in NB itself (an
NB toolchain change).

### Left (for part 5 and on)

- C's maths library beyond fmod/round/fmin/fmax (pow exp log sin ...):
  part 6 (libc: musl's or picolibc's libm translated with the rest).
- Printing doubles from translated C: the C's own code (as fmt6), or
  f64.nb's f64_str (shortest round trip): calling it needs a buffer
  across two modules (the kernel's `out` bridge), not tried from a
  translated module.
- An extern whose result is a double must name its module (as part
  3's i64 rule) to get its high word.
- trunc_sat and the trapping truncation give the same (saturating)
  answer; WebAssembly would trap on NaN / out of range.
- Part 5 (call_indirect and br_table done properly) is unchanged by
  doubles: dispatch functions already carry double parameters and
  results.

## Part 3: 64-bit whole numbers (done 2026-12-01)

C's `long long` / `int64_t` (WebAssembly i64) is translated; the maths
calls modules/shell/i64.nb through the kernel (the person's decision:
one copy of the code at run time, nothing copied into the module).

### The rule (also in every translated module's header that uses i64)

- An i64 is two NB values, the LOW half first, then the HIGH half: two
  stack slots, two locals or globals (`x_lo`, `x_hi`, from the C name),
  two parameters. The translator follows the stack with the two slots
  marked (L, H), so drops, selects, block results and branches that
  carry a 64-bit value move both halves.
- A function whose result is 64-bit returns the low half and leaves the
  high half in the module's global `__hi` (`global_set __hi` before each
  return); a caller in the same module reads `global_get __hi` right
  after the call. If an exported function returns 64 bits, the module
  exports `<module>__hi` (callers in other modules ask it right after
  the call; one number, one caller at a time, as i64.nb's i64_hi).
- An imported function with a 64-bit result must say whose it is in the
  C (`__attribute__((import_module("MOD")))`): its high half then comes
  from `MOD__hi()` (a translated module's getter). Without it the import
  is refused with that message. 64-bit parameters of imports are two
  `i32`s in the extern line.
- WRITTEN INLINE (only moves or cuts bits, each one line with a comment):
  `i64.const` -> `push LO  push HI    // VALUE (64-bit)`; local/global
  get/set/tee; loads (`tee __a  load OFF  get __a  load OFF+4`, the 8/16/
  32-bit loads widened: signed `... dup push 31 shr`, unsigned `push 0`);
  stores (two words; store8/16/32 drop the high half first); select
  (half by half); `extend_i32_s` (`dup push 31 shr`), `extend_i32_u`
  (`push 0`), `extend8/16/32_s`, `wrap` (`drop`); `eqz` (`or eqz`);
  and/or/xor (half by half through scratch locals). A call through a
  pointer (call_indirect) with i64 parameters or result: the dispatch
  function takes the halves and the result's high half is the callee's
  `__hi`.
- CALLS i64.nb (everything that computes): add sub mul div_s div_u rem_s
  rem_u (`call i64_add  call i64_hi`), shl shr_s shr_u rotl rotr (the
  count is one number: a constant count is written `push N    // the
  count`, a computed one has its high half dropped), eq ne lt/gt/le/ge
  signed and unsigned (`call i64_lt_s`: a plain 0/1), clz ctz popcnt
  (`call i64_clz  push 0`). Each module lists the ones it uses as
  `// extern i32 i64_add(i32, i32, i32, i32)` lines.
- compiler-rt's `__multi3` (128-bit multiply; clang also uses it for the
  closed form of a 64-bit sum loop, 1 + ... + n) is written in NB by the
  translator (four i64_mul_u32, adds, two i64_mul), only when the C needs it.
- Not trapping: i64.nb gives 0 for a division by 0 and wraps INT64_MIN /
  -1 (WebAssembly traps; in C both are undefined).
- Not translated until part 4 (done there): conversions between i64 and floats
  (`(float)x` of a long long, `(long long)f`, reinterpret, trunc_sat):
  the function becomes a stub that traps, the header says so.

i64.nb got `i64_rotl` and `i64_rotr` (count mod 64), tested in
tests/test_i64.c with the shifts (every count 0..70 on every edge value,
past 64, random).

### What it looks like (tests/pipeline/p24_i64data.c, -O2)

```
// C: i64 via_ptr(i64 v)
//    p24_i64data.c lines 61
export func p24_i64data_via_ptr -> i32
  param v_lo
  param v_hi
  local l0
  local __a
  // p24_i64data.c:61  i64 via_ptr(i64 v) { i64 x; put(&x, v); return x + 1; }
  global_get __stack_pointer
  push 16
  sub
  tee l0
  global_set __stack_pointer
  get l0
  push 8
  add
  get v_lo  get v_hi
  call put
  get l0
  tee __a  load 8  get __a  load 12    // a 64-bit load: low word, high word
  set v_hi  set v_lo
  ...
  get v_lo  get v_hi
  push 1  push 0    // 1 (64-bit)
  call i64_add  call i64_hi    // a + b (64-bit)
  global_set __hi    // the high half of the result
end
```

### Tests

- p8 now passes, and four new programs: p23_i64math (add sub mul, div
  and rem signed and unsigned on INT64_MIN, -1, 0, UINT64_MAX, by
  constants, shifts by variable and constant counts, rotations, every
  compare, three-way compares, min/max, clz/ctz/popcnt, bit ops: 107
  calls), p24_i64data (64-bit counters and globals, sums over arrays, a
  struct with 64-bit fields, narrow loads widened, 8/16/32-bit stores of
  a 64-bit value, 8-byte struct copies (one i64 load/store; swap became
  a 64-bit rotate), select, a pointer to a 64-bit local, int64 <-> int32
  conversions, the `__multi3` sum: 36 calls), p25_i64hash (FNV-1a 64,
  xorshift64*, splitmix64, unsigned long long to decimal text in C and
  back: 21 calls), p26_i64flow (function pointers taking and giving
  64-bit numbers, recursion, a loop that breaks, a switch of 64-bit
  constants, gcd, modular power: 26 calls).
- tests/pipeline/pipeline_run.c: `l fn SIG args` lines (SIG: the
  result's letter then one an argument, l 64-bit or i 32-bit); a 64-bit
  result is the low half returned and the high half from
  `<module>__hi()`, compared whole with the C. `--with
  modules/shell/i64.nb` loads i64.nb beside the module and answers each
  of the module's externs with i64.nb's function of that name (a
  separate program, its own memory, plain-number arguments: what the
  kernel's call between modules does); the instructions run there are
  counted apart ("+ N in K calls out"). run.sh, c2nb.sh and make
  check-native pass `--with` to modules that call i64_*.
- Interpreter (make check): 25/25 programs (p10 waits for part 4), 486
  calls, every one equal to the C, checker 0 errors 0 warnings, the
  carried C translates to the same text.
- AArch64 code (make check-native, QEMU virt): 25/25 programs, every
  function of each module AND of i64.nb compiled by nb/nb_native.c (p23:
  34 functions, i64.nb 51), the same 486 answers and instruction counts.
- The real shell (QEMU raspi3b, `make card`): modules/demo/hash64.nb
  (p25's C, translated with `--name hash64`; in PIPE_MODS, so make check
  checks it against its carried C) loads at boot (`[native] hash64: 17
  functions, 11 KB`, i64.nb 51 functions) and from the terminal: `call
  hash64_fnv_text 43` = -404459248 and `call hash64__hi` = -201738251
  (together -866459186506731248, the C's FNV-1a of "The quick brown
  fox..."), `call hash64_utoa_check -1 -1` = 20889 (UINT64_MAX as text:
  20 digits), `call hash64_itoa_check 0 -2147483648` = 2011126
  (INT64_MIN), `call hash64_splitmix 1 0` then `call hash64__hi` =
  -1996333887, -1861603860 (the C's), `call hash64_xs_many 20000` =
  802178068 (the C's low half). `calls hash64` lists what went through
  the kernel: i64_hi 167, i64_mul 84, i64_sub 40, i64_div_u 39, i64_gt_u
  39, i64_shr_u 4, i64_add 1. The 20000 xorshift steps (160000 calls
  through the kernel) took under 5 s of QEMU's emulated time (QEMU, not
  the Pi: a rough bound of ~30 us a call there).

### Costs (NB instructions, interpreter; i64.nb's own counts from test_i64)

| op | through the kernel (caller + i64.nb) | inline would be |
|---|---|---|
| add, sub | 2 + 14 + 2 (i64_hi) | ~10 |
| mul | 2 + 64 + 2 | ~60 |
| div/rem by a 32-bit number | 2 + ~76-257 + 2 | the same |
| div/rem 64 by 64 | 2 + ~424 + 2 | the same |
| shl/shr by a constant | 2 + 14 + 2 | ~6 |
| compare | 1 + 12 | ~8 |
| clz/ctz/popcnt | 2 + ~35-70 | the same |
| and/or/xor, eqz, extend, wrap, load, store, const | inline: 1-12 | |

Per program: fnv_text over 43 bytes: 1238 instructions in the module +
2838 in i64.nb over 86 calls (one i64_mul and its i64_hi a byte);
xorshift64* one step 77 + 144 in 8 calls; fib(20) in 64-bit 530553 +
350256 in 43782 calls. In NEos each of those calls is also one pass
through the kernel's trampoline (extern_tramp -> kernel_call_prep:
domain check, arguments copied): that, not the NB instructions, is what
makes call-heavy 64-bit code slow (a 64-bit add is 2 calls: the
operation and i64_hi). What would make it faster, when wanted (asked of
the person, not done): shifts by a constant and compares inline (no
call, both cheap and readable), or an `i64_add` that returns the high
half by an `out` word instead of a second call.

## Part 2: plain 32-bit C end to end (done 2026-12-01)

One command: `sh tools/pipeline/c2nb.sh -o NAME.nb FILE.c [FILE.h ...]`
(C -> clang wasm32 with its line table -> tools/pipeline/
wasm2nb_neos.js 2 -> tools/cas10_align.py -> NEos's parser and checker,
the module's init run). `sh tools/pipeline/c2nb.sh --check NAME.nb`
takes the C out of the module, translates it again with the flags its
header names and compares: a module and its carried C cannot drift
(make check does it for modules/demo/cdemo.nb, and run.sh for every
test program).

### What a translated module looks like (modules/demo/cdemo.nb)

- A full cas9 header (name, version, category library, description,
  format nb, decoder kernel, memory, init, public, the extern lines),
  then the provenance: the C file(s), the exact clang command, clang's
  version, the translator and its version, the date, how to check it
  again, and the memory map (C stack, C data, heap, the added page).
- The C itself, carried: data block `source` (one block per file:
  `source`, `source2` ..., each with a comment naming the file), as the
  watch faces carry their Opcode.
- Every function under its C name; exports as `<module>_<C name>`
  (`cdemo_gcd`: the kernel's names are global), clang's own and the
  translator's helpers (`__wasm_call_ctors`, `__nb_...`) private. Before
  each function: `// C: int gcd(int a, int b)` and
  `//    cdemo.c lines 8-16` (from the DWARF of a -g build, read with
  llvm-dwarfdump). Parameters and locals carry the C variable names
  where the DWARF maps a WebAssembly local to them (`param a`,
  `local b_2` when two locals held `b`), else p0 / l3.
- Statements carry the C line they came from, with its text:
  `// cdemo.c:11  while (b) {` (put where the stack is back at its
  block's base, so never inside an expression).
- The C's data as NAMED data blocks, one per C symbol (clang's
  `--no-merge-data-segments` keeps a segment per symbol: `crc8_table`,
  `days`, a string constant `str_3` ...), each with a comment naming
  the C symbol, its type, address and size. Readable text where the
  bytes are text (`Wednesday\00`: a backslash and two hex digits is one
  byte, line ends are not bytes), else hex in 4-byte words. The init
  `<module>__nb_init` (exported: the shell runs only an exported init)
  copies each block to its address with
  host_data_read_at(module, block, off, dst, n) through the small
  loader `__nb_data` (4 KB at a time into the added page), then runs
  C's constructors. No store-instruction blobs any more.
- A cas10 footer (tools/cas10_align.py).

### The translation (wasm2nb_neos.js 2)

- Read into a tree first (blocks, loops, ifs with their bodies;
  branches point at their target block), then written out while
  following the WebAssembly operand stack exactly: heights and types
  at every instruction.
- Branches that leave more on the stack than the label takes get
  `drop`s first (one value kept through a scratch local when the label
  carries one): NB's branches do not drop, WASM's do. A conditional
  branch that needs drops becomes `if <drops> jump N+1 end`.
- Code after an unconditional branch, return or unreachable is left
  out (it can never run).
- NEos's checker follows branches only roughly: at a block's end it
  keeps the count of the stack it saw last. The translator keeps a
  copy of the checker's rules (its count of the stack and its
  "after a terminator" state) beside the real stack, and where the two
  would differ at a block's end it writes the terminator so the
  checker can follow it (`push 1 branch N`, or `push 1 if return
  end`) and a line or two that never runs to fix the count (marked
  `// (never runs: keeps the checker's count of the stack)`). In the 20
  test programs that happens 3 times. All 20 pass the checker with 0
  errors and 0 warnings (part 1: warnings in 4 of 9).
- `block ... cond br_if 0 rest end` (C's `if (!cond) {...}`) is written
  `cond eqz if rest end`: the same depth, reads as the C did.
- Nesting stays within NB's 32 (the interpreter's NB_MAX_NEST; the
  checker refuses more): br_table is a binary tree of `lt_u` compares
  over the index (no blocks for the cases; a single case on the left is
  a plain `branch`). clang's switch is a chain of nested blocks, one a
  case (201 for a 200-case switch); in a function nested deeper than
  20, every chain of 3 or more void blocks, each the first thing in
  the one before, is laid flat: one block for the innermost body, then
  each block's remaining code under a guard `if __goN >= j`, and a
  branch to block j sets `__goN = j` and leaves to the end of the flat
  block or of its guard. Guards come in groups (an outer `if` per
  group of about the square root) so a case does not test them all. A
  br_table whose cases are the chain's blocks in step is arithmetic:
  `__go1 = 201 - case`. The 200-case switch: 1 level instead of 201.
- f32 ops NB lacks, as small helpers (added only when used, each with
  a comment): `__nb_floor ceil trunc nearest copysign` (correct for
  -0, halves to even, NaN, infinities, |x| >= 2^23), `__nb_u2f` (an
  unsigned i32 to f32, rounded as C does), `__nb_f2u` and
  `__nb_f2i_sat` (saturating), `__nb_fbits` / `__nb_bitsf` (the
  reinterprets). clz/ctz/popcnt are now binary search / parallel bit
  counts (~25 instructions, were loops of up to ~430).
- The scratch word for reinterprets moved from address 8 (inside the C
  stack once `--stack-first` is used) to the added page.
- Imports become `// extern RET name(i32, f32, ...)` lines; i64/f64 in
  an import, or an imported memory, table or global, are refused with
  a clear line in the header.
- 64-bit values: still not translated, as decided: the function
  becomes a stub that traps and the header says `not yet, part 3 (i64)`
  / `part 4 (f64)`; the stubs pass the checker too.

### Memory

clang lays out (c2nb.sh's flags `-Wl,--stack-first -Wl,-z,stack-size=
8192`): the C stack at 0 .. 8192 (an overflow runs below 0 and NB traps
instead of overwriting data), the C's data from 8192, the heap from
`__heap_base` to `__heap_end` = clang's pages * 64 KB. The module's
`memory:` is clang's pages + 1: the added page holds the scratch word,
the loader's 4 KB buffer (used only by the init), and in its top 24 KB
the `string` constants and the bridge (callers' strings). Rules for a
C allocator (part 6): the heap ends at `__heap_end`, never at
`memory.size * 64K` (that is the added page); `memory.grow` returns
the old size, and the new pages lie above the added page, so a grown
heap is a new region starting at the returned page, not a continuation
of the old one. C2NB_STACK sets the stack size.

### Which -O (the person: readable, functions as written, loops as loops)

tests/pipeline/measure.sh translates all 22 test programs with each
setting (pass = programs right; code lines = NB instructions in the
modules, not comments or data; run = NB instructions all test calls
executed in the interpreter):

| clang setting | pass | code lines | run |
|---|---|---|---|
| -O1 | 20/22 | 7613 | 310431 |
| -O2 | 20/22 | 8246 | 234136 |
| **-O2 -fno-inline -fno-unroll-loops** | 20/22 | **7237** | 260504 |
| -O1 -fno-inline | 20/22 | 7522 | 310516 |
| -Os | 20/22 | 7277 | 265154 |

(20/22: p8 i64 and p10 double, parts 3 and 4.) Chosen:
**-O2 -fno-inline -fno-unroll-loops** (C2NB_OPT overrides). Every C
function stays a function under its own name (-O2 and -Os inline the
small static ones: `my_strlen`, `my_strcmp`, `sq`, `is_odd` vanish),
loops stay loops (-O2 unrolls p2's sum four times: 486 lines against
214), the smallest code, and 11% more instructions than -O2 (and 16%
fewer than -O1, whose code is also harder to read: more copies between
locals). One thing it shows: a small struct passed by value, or an
8-byte struct copied, becomes one 64-bit value once the function is
kept; that waits for part 3.

### Tests (tests/pipeline, make check)

22 programs, 20 pass (p8, p10 are parts 3, 4): the 12 of part 1 (now
with p12's 40-case switch) and p13 structs and arrays of structs, p14
string functions written in the test (strlen, strcmp, strcpy,
reverse, atoi, itoa), p15 recursion (200 deep with a C stack frame
each, fib, Ackermann, mutual), p16 a 200-case switch + fall-through
cases + a sparse switch, p17 tables of function pointers of two types,
a callback, a pointer table changed at run time, p18 a CRC table built
at run time, constant tables, a constant string table, initialised
mutable data, p19 char/short loads and stores signed and unsigned, p20
unsigned compares and division/remainder by constants, p21 nested
loops with break/continue, a goto out of two loops, p22 every f32
helper on edge values (halves, -0, 2^23, 1e30, infinities, unsigned
limits). Each: parsed, checker 0 errors 0 warnings, init run (the data
copied from the blocks), every call equal to the same C compiled for
this computer, and the carried C translates to the same text again.

- Interpreter (make check): 20/20, 287 calls.
- AArch64 code (make check-native: tests/pipeline/pipeline_run.c built
  for QEMU virt with -DPIPE_VIRT -DNB_NATIVE_AT_LINK, every function
  compiled by nb/nb_native.c, against C's answers recorded on the host
  in a .want file): 20/20, every function compiled to
  native code (p22: 27 functions), the same 287 answers. nativediff
  (interpreter against native code, step by step) on cdemo, p16, p18,
  p22: 51/51 functions native, 0 mismatches. QEMU virt runs one
  program in ~2 s.
- In NEos itself (QEMU raspi3b, the real shell): modules/demo/cdemo.nb
  is on the card (make card), loads at boot (`[native] cdemo: 9
  functions, 5 KB` in the serial log), its init copies the data blocks
  in, and from the terminal: `call cdemo_gcd 84 36` = 12, `call
  cdemo_isqrt 1000000` = 1000, `call cdemo_day_letters 2` = 9
  (Wednesday, from the string table block), `call cdemo_day_letters -1`
  = 6, `call cdemo_crc8 305419896` = 8 (the table block; the same as the
  C), `call cdemo_add_to_total 5` then `37` = 5, 42. `read cdemo` shows
  the NB with its C line comments (the gcd loop under
  `// cdemo.c:10  if (b < 0) b = -b;`). One thing learned there: the
  shell runs a module's init only if it is EXPORTED, so the init is
  `<module>__nb_init`, exported (the first try, private, left the
  tables empty: `day_letters` gave 0).

### Left after part 2

- Part 3, i64: done (see the top).
- Part 4, f64.
- Part 5 (call_indirect and br_table done properly): br_table is now a
  tree and deep switch chains are flat; still linear: the dispatch
  function per signature (one compare per table slot), element segment
  forms 1-7, table imports. A block chain whose blocks carry values,
  or one that is not "first thing in the one before", is not laid
  flat; a function nested deeper than 32 some other way is refused.
- Parameter names: DWARF maps a WebAssembly local to a C variable only
  where clang kept the location; locals that hold temporaries stay
  l0, l1 ... Line comments follow clang's code motion (a loop's
  increment can carry the line of the loop's test).
- The pipeline's own stale copies (kernel_src, nbasm.js op numbers)
  are still there, unused by this road.
- Large C data: each block goes through the init once (12.5k NB
  instructions for cdemo's 108 bytes, ~110 instructions a byte); a
  100 KB table would take ~11M instructions at load. A data line in
  nb_parse.c (part 1 gap 1, an NB toolchain change, asked of the
  person first) or a hex loader in C behind a host call would make that
  instant.

## Part 1 (the survey and first proof): in one paragraph

None of the existing converters turns clang's output into NB that NEos
runs: wasm2c2nb.js only does straight-line functions, c2nb-v9.js parses
a C subset and emits the pipeline's own NB dialect (data lines, dload,
calli ...) that NEos refuses or gets wrong, and fork_updates/
wasm2nb_patched.js only reads back what nb2wasm wrote. But NB is WASM
in text (one mnemonic per WASM opcode), so the short road is a direct
.wasm -> NB translator. One was written for this proof,
**tools/pipeline/wasm2nb_neos.js** (424 lines, built on
wasm2nb_patched.js's reader and opcode table). With it, 9 of 12 test
programs (plain 32-bit C: loops, arrays in memory, calls, recursion,
unsigned math, static strings, a global counter, a 16-bit table, a C
stack array, function pointers, an imported function, popcount/clz/
rotate) parse, pass the checker, run in NEos's interpreter and give the
same answers as the same C compiled natively, and NEos's AArch64
compiler gives the same results as the interpreter on all of them. The
3 that fail are the known gaps: 64-bit integers, doubles, and more
than 32 nested blocks. **Build on wasm2nb_neos.js.**

## 1. Inventory

| Tool | What it does | Needs | State for clang output |
|---|---|---|---|
| `pipeline/c2nb-v9.js` (1364 lines) | its own C parser -> NB | node | C subset only; pipeline dialect (see 2). 2 of 10 test programs right (add, the switch) |
| `pipeline/wasm2c2nb.js` (725) | .wasm -> wabt `wasm2c` -> regex clean-up -> c2nb-v9 | node, wabt (`wasm2c`, `wasm-objdump`) | only functions with no gotos or one loop; memory accesses come out as `get instance get u64 call i32_load`. 2 of 10 right |
| `fork_updates/wasm2nb_patched.js` (712) | .wasm -> NB, the inverse of nb2wasm | node | throws away memory offsets (`i32.load offset=1036` becomes `load`), no data segments, no lt_u/ge_u/div_u/select/load16_s/call_indirect (the function is left empty), may fold `tee N; get N` to `dup` and drop local N even when N is used elsewhere. 1 of 10 right |
| `fork_updates/nb2wasm_patched.js` | NB -> .wasm (the other way) | node | not needed for this road |
| `pipeline/js2nb.js`, `py2nb.js`, `pars2nb.js`, `java2nb.js`, `arm2nb.js`, `cpu_asm.js` | other languages through `.pars` | node, acorn/parse5/postcss | not for C; pars2nb emits `data` lines too |
| **`wasm2nb_neos.js`** (new, this proof) | .wasm -> NEos NB directly | node, clang 18 `--target=wasm32` | 9 of 12 right (below) |

Installed and run here:
- node 22 (/opt/node22/bin/node), clang 18.1.3 with wasm32 and wasm-ld:
  present. wabt 1.0.34 (`wasm2c`, `wasm2wat`, `wasm-objdump`) and
  iverilog: not present, `apt-get install wabt iverilog` worked (the
  network allowed it).
- `node_modules` is NOT in git (.gitignore), although the README says
  "vendored": `npm install` in tools/pipeline/pipeline fetched acorn,
  parse5, postcss. `nbparse_native` is built by INSTALL.sh.
- `node check_tools.js`: all OK once wabt and iverilog were installed.
- `npm test` (`CAS9_MODE=strict node test.js`): **25/26 pass**. The one
  failure, cas9-every-nb-has-provenance, is 3 tracked files without
  Cas9 provenance lines (verilog_tests/test_ifonly.nb, test_nest.nb,
  test_phi.nb). None of the 26 tests touches WASM or C.
- The pipeline's own NB tools are an OLD dialect: `pipeline/kernel_src/
  nb_parse.c` and `nb_emit_bytecode.c` are stale copies of nb/ (165
  lines differ) where `global_get` is `get`, `div_u` is `div`, `lt_u` is
  `lt`, `shr_u` is `shr`; and `nbasm.js` gives `calli` 59 (NEos: select)
  and `funcref` 60 (the same code as `fadd`). Its "parser cross-check"
  tests compare against those copies, not against NEos.

## 2. Dialect check

NEos's NB (nb/nb_emit_bytecode.c's table, nb/nb_parse.c):
`nop push pushf get set tee drop dup global_get global_set add sub mul
div mod div_u mod_u/rem_u eq ne lt gt le ge eqz lt_u gt_u le_u ge_u and
or xor shl shr shr_u load store load8 store8 load16 store16 (each with
an optional offset: "load 1036") if else end block loop branch jump call
return select fadd fsub fmul fdiv fneg i2f f2i fload fstore fabs feq fne
flt fgt fle fge fsqrt fmin fmax mem_size mem_grow`; top level: `//`
header (cas9 keys, `// extern RET name(types)` with str/buf/out),
`const`, `global NAME [i32|f32] INIT`, `string NAME "text"` (placed in
the string area under the top 16 KB, no escapes), `struct`/`field`
(notes only), `func`/`export func NAME [-> i32|f32]`, `param`, `local`.
Not there: any i64/f64 op or value, `call_indirect`/`calli`/`funcref`,
`br_table`, `unreachable`, a data line at an address, load8_s/load16_s,
rotl/rotr, clz/ctz/popcnt, f32 floor/ceil/trunc/nearest/copysign,
unsigned float conversions, reinterpret. Branches (`branch`/`jump`)
never touch the operand stack, so a block's result value just stays on
it (this is why WASM blocks with results work as they are). Nesting:
32 blocks a function in the interpreter (NB_MAX_NEST), 64 in the
native compiler.

What each converter emits, against that:

| Construct | c2nb-v9 | pars2nb | wasm2c2nb (via c2nb) | wasm2nb_patched | wasm2nb_neos | NEos |
|---|---|---|---|---|---|---|
| i32 arithmetic, compares (signed) | yes | yes | yes | yes | yes | yes |
| unsigned div/rem/compares, shr_u | no (signed) | no | no | shr_u only | yes | yes |
| load/store 8/16/32 | yes | 8/32 | as calls (wrong) | 8u/32, offset lost | all, offsets kept | yes |
| load8_s / load16_s | no | no | no | no | lowered (shifts) | no op |
| select | no | no | no | no | yes | yes |
| globals | `global` + memory words | no | no | `global gN` | `global __stack_pointer ...` | yes |
| `data ADDR HEX` / `datafunc` | **emits** | **emits** | (c2nb) | no | no (init stores) | **refused** ("unexpected token at top level") |
| `string` | emits (addr 0x1F00000) | emits | | no | no | yes |
| f32 ops | yes | yes | yes | yes | yes + fmin/fmax | yes |
| f64 (`dload dstore dadd ... i2d f2d d2i pushd`) | **emits** | no | | no | no (stub) | **no**: unknown opcodes, dropped with a warning |
| i64 | no | no | | no | no (stub) | no |
| `calli` / `funcref` (pointers) | **emits** | no | | no | dispatch function | **no** |
| call_indirect | | | | no | dispatch function | no |
| br_table | switch as if-chain | | | no | compare chain | no |
| memory.size / grow | no | no | | no | yes | yes |
| imports | `// extern` | `// extern` | no | names only | `// extern` lines | yes |
| cas9 header | partial | yes | yes | from its own custom section | yes | needed |

## 3. The proof

Files: tests/pipeline/pN_*.c (the C), pN_*.calls (calls to make),
tests/pipeline/pipeline_run.c (the harness: nb_parse, nb_validate,
nb_emit_bytecode, nb_program_link with one host binding, the module's
init, nb_interp_call; each call also made on the same C built as a
native shared library and compared), tests/pipeline/run.sh (clang ->
converter -> native .so -> harness, one line a program; the second
argument picks the converter: neos, fork, w2c, c2nb).

clang flags: `--target=wasm32 -O2 -nostdlib -Wl,--no-entry
-Wl,--export-all -Wl,--allow-undefined`.

With wasm2nb_neos.js (`sh tests/pipeline/run.sh OUT neos`):

| Program | What | Converts | Parses | Checker | Runs, right |
|---|---|---|---|---|---|
| p1_add | add two ints | yes | yes | ok | 3/3 |
| p2_sum | loop over an array in memory; .bss array | yes | yes | ok (2 warnings) | 5/5 |
| p3_calls | calls, recursion, unsigned divide, gcd | yes | yes | ok (2 warnings) | 8/8 |
| p4_str | static string in a data segment | yes | yes | ok | 5/5 |
| p5_counter | global counter between calls, a `short` table (load16_s) | yes | yes | ok | 8/8 |
| p6_stack | local array on the C stack (__stack_pointer) | yes | yes | ok | 4/4 |
| p7_switch | dense switch (clang made it a table lookup) | yes | yes | ok | 5/5 |
| p8_i64 | 64-bit multiply | stubbed | yes | ok | 0/2 (gap: i64) |
| p9_fptr | function pointers (call_indirect) | yes | yes | ok | 4/4 |
| p10_float | float multiply-add; double | f32 yes, f64 stubbed | yes | ok | 2/4 (gap: f64) |
| p11_import | an imported function, popcount, clz, ctz, rotate, sign-extend | yes | yes | ok | 15/15 |
| p12_bigswitch | switch kept as br_table: 20 cases / 40 cases | yes | yes | **40 cases: 9 errors "nested deeper than 32"** | 5/9 (gap: nesting) |

The checker's warnings ("function -> i32 ends with 2 value(s) on
stack") come from blocks that return a value: the checker does not
follow branches out of a block with a value. They are warnings only;
the runs are right.

NEos's native compiler, too: tests/test_native.c (nativediff) built
for QEMU's virt machine and run on the 12 generated modules: 59/59
functions compiled to native code, 236 calls, the same results,
instruction counts, globals and memory as the interpreter, except
p12's `bigger`, which the interpreter refuses (32 levels) and the
native code runs (64 levels): the two limits differ.

The other converters on the same programs: wasm2nb_patched (fork) 1/10
right (functions with an unsupported op are emitted empty; offsets
lost), wasm2c2nb 2/10 (4 fail the checker), c2nb-v9 2/10 (`data` lines
refused by the parser, `static`/`__attribute__` functions lose their
name, arrays placed at 0x100000, out of the module's memory).

In make check: the 9 passing programs (`PIPE_PASS` in the Makefile,
2.3 s). Skipped, with a line saying so, where node or clang's wasm32
target is missing.

### What wasm2nb_neos.js did in part 1 (part 2 changed: br_table, data, the scratch word, clz/ctz/popcnt, the init; see the top)
- 1:1 ops where NB has them; memory offsets kept (`load 1036`).
- Missing i32 ops lowered in place: load8_s/load16_s/extend8_s/
  extend16_s as two shifts; rotl/rotr with two scratch locals;
  clz/ctz/popcnt as small helper functions added once (loops: clz of 1
  takes ~430 instructions; a binary search would be ~25).
- `br N` to the function's own label -> `return` (NB refuses a label
  past the outermost block). `unreachable` -> divide by zero (a trap).
- br_table -> `get _bt push i eq branch L` for each entry, then `jump
  default`: no new blocks, so every depth stays as it was. Linear: case
  k costs ~5k instructions.
- call_indirect -> `__nb_dispatch_<type>(args..., index)`, one per
  signature, from the element section: compares the index with each
  table slot of that type and calls the function.
- f32.reinterpret / i32.reinterpret: through a scratch word at address
  8 (the checker types the stack, so a no-op would fail it; clang's data
  starts at 1024, so 0..1023 is free).
- Data segments -> `__nb_init` (the module's `// init:`), a `push 0
  push WORD store ADDR` for each non-zero word, then
  `__wasm_call_ctors`. Fine for small data; a 100 KB table becomes 25k
  lines. See part 2.
- Imports -> `// extern RET name(types)` lines, called by name.
- Exports: only the C's own names. clang's `__wasm_call_ctors` and
  friends are not exported (the kernel's calls name only the function,
  so two converted modules both exporting it clashed in modcheck).
- Not handled -> the function becomes a stub that traps, the op is
  named in the header (`// NOT HANDLED: mul64: i64 local or param`) and
  on stderr; exit status 2.

## 4. Memory, the C stack and the bridge

clang's layout (wasm-ld defaults): data from 1024 (`__global_base`),
then a 64 KB stack growing down (`__stack_pointer` starts at
`__stack_high`, e.g. 66576), then the heap from `__heap_base` to
`__heap_end` = the initial pages * 64 KB. The converter makes
`__stack_pointer` an ordinary NB global and every other address is
the same number in NB memory, so nothing moves.

NEos's rule: the top 16 KB of a module's memory (as loaded) is the
bridge, where callers' strings and out-buffers land, and the `string`
area is the 8 KB under it. If NB memory were exactly clang's pages,
the bridge would sit on the top of clang's heap (and of its stack with
`--stack-first`). So the converter declares `// memory: clang's pages
+ 1`: the spare page on top holds the bridge and string area, clear of
everything clang placed. Checked: p6's stack array and p2's .bss array
work; nothing was overwritten.

A good side: a bridged string is just an address in the same linear
memory, so C code can take it as a `char *` without copying.

Still open (part 2/6):
- memory.grow: the bridge is fixed at load (shell/shell_host.c: top 16
  KB of the memory then). After `mem_grow` the bridge stays in the old
  top page, which is then in the middle of memory. A C allocator that
  takes `memory.size * 64K` as "end of heap" would hand out the
  reserve page. The allocator (part 6) must use `__heap_end` and grow
  from the end, never touch the page under the first top.
- Stack size: `-Wl,-z,stack-size=8192 -Wl,--initial-memory=65536`
  gives 1 clang page (NB memory 2) and p6 still passes; `--stack-first`
  puts the stack at 0..N, so an overflow runs below 0 and NB traps
  (out of bounds) instead of silently overwriting data. Use both.
- Address 8 is the converter's scratch word (reinterpret); clang never
  uses 0..1023 with the default global base.

## 5. Gaps found (exact)

1. **No data line in NEos's NB.** nb_parse.c already keeps data
   (`nb_data`, offset + bytes, copied into memory at link: that is how
   `string` works), but only `string NAME "text"` makes one, at a fixed
   address near the top, with no escapes. A `data ADDR HEX` line would
   be a general mechanism in the parser (~30 lines, no new op, the
   emitter and interpreter already handle it). Until then: init stores.
2. **Nesting: 32 blocks in the interpreter, 64 in the native compiler.**
   clang puts one block per distinct br_table target; a 40-case switch
   fails. Either the interpreter's block stack grows (it is on the C
   stack, 32 was chosen for bare-metal recursion depth: allocate it with
   the locals, sized by the function's real depth, found once at link),
   or the converter rewrites deep br_table nests (a loop with a state
   variable). The two limits should at least agree.
3. **Stack heights at branches.** NB's branches leave the operand
   stack as it is; WASM drops anything above the label's results. clang
   rarely leaves extra values (none in these tests), but a branch that
   does, inside a loop, would grow the stack each turn. The converter
   should track the WASM stack height (it is known statically) and
   insert `drop`s where a branch leaves more than the label takes.
   The same tracking gives the types needed for i64/f64 (parts 3, 4).
4. **The checker and block results**: warnings, not errors, today.
   With the height tracking the converter can be checked against
   itself; the checker could learn block result types later.
5. **i64, f64**: not representable (parts 3, 4).
6. **f32 ops NB lacks**: floor, ceil, trunc, nearest, copysign,
   convert_i32_u, trunc_f32_u: helper functions (part 2).
7. **The pipeline's stale copies** (kernel_src, nbasm.js op numbers):
   its tests do not test NEos's NB. Point them at nb/ or drop them.
8. Header: the generated module has a cas9 header but no cas10 footer;
   modcheck passes it, but a module for the card should go through
   tools/cas10_align.py and get a real name prefix for its exports
   (`<module>_...`: the kernel's names are global).

## 6. Part list (build on wasm2nb_neos.js)

Sizes are rough: lines of converter JavaScript (JS) and C/NB.

**Part 2: plain 32-bit C end to end. DONE 2026-12-01 (see the top).** Was: Stack-height and type tracking
in the converter (drops at branches; the base for parts 3-4); the data
line in nb_parse.c (general, ~30 C lines; asked of the person first,
it is the NB toolchain) or keep init stores; the nesting limit (interp
block stack sized per function, ~40 C lines, or a converter rewrite);
f32 helpers (floor ceil trunc nearest copysign, unsigned conversions);
an export list and a name prefix option; memory: `--stack-first`, a
chosen stack size, the reserve page; a cas10 footer; imports of memory/
table/globals refused with a clear message. Tests: more programs,
including one with every i32 and f32 op against native C (as
test_wasm_semantics does). **~500 JS, ~70 C. 1 session.**

**Part 3: i64 lowering. DONE 2026-12-01 (see the top; decided: the maths
through i64.nb by the kernel, not copied in).** Was: An i64 value is two stack slots (low, high),
an i64 local two locals, an i64 param two params, an i64 result the low
half plus a module-local `__hi` global (the i64.nb calling rule, but
inside the module: no kernel call for i64_hi). Inline the cheap ops
(add/sub with carry ~14 NB instructions, and/or/xor/not, eq/ne/eqz,
compares, shifts by a constant, extend_i32_s/u, wrap, load/store as two
words, i64.const as two pushes); call for mul, div/rem s/u, clz/ctz/
popcnt, variable shifts. Calls: either i64.nb through the kernel
(one place, but a kernel trampoline per op and its shared i64_hi), or
i64.nb's functions copied into the module at convert time from
i64.nb's text (still one source; faster). Decide with the person.
Tests: every i64 op against C on edge values (as test_i64.c).
**~800 JS. 1-2 sessions.**

**Part 4: f64 lowering. DONE 2026-12-01 (see the top).** Was: Left from part 3 for it: the i64 <-> float
conversions (trunc, convert, reinterpret, trunc_sat; f64.nb has them for
i64 and f32 through f64), and imports/exports with f64. The same two-slot machinery as part 3; every
f64 op a call into f64.nb (add ~181 NB instructions, mul ~290, div
~522: slow but exact), f64.const as two words, conversions to and from
i32/u32/i64/f32 (f64.nb has them), f64 load/store as two words. f32
stays native. Tests: f64 ops against C bit for bit. **~400 JS on top
of part 3. 1 session.**

**Part 5: call_indirect and br_table, done properly. DONE 2026-12-02 (see the top).** Was: (br_table's tree and flat switch chains came with part 2.) Built for the
proof: a dispatch function per signature, a linear compare chain per
br_table. Left: element segment forms 1-7, table imports, function
pointers to imported functions, a binary if-tree for long tables and
dispatch functions (log2 n compares instead of n), deep br_table nests
under the nesting limit. **~250 JS. Under 1 session.**

**Part 6: the libc pieces.** memcpy, memset, memmove, memcmp, strlen,
strcmp, strchr ... compiled in from C (a small libc, e.g. picolibc's
or musl's string functions, or Ubuntu's `wasi-libc` package, which
installs here with apt) and converted with the rest; build with
`-mno-bulk-memory` so memcpy stays a function. malloc/free: a small
allocator over `__heap_base..__heap_end`, growing with memory.grow and
never using the page under the bridge (section 4). printf-style output
through one imported function to the terminal (`// extern`). The
compiler-rt builtins for wasm32 (`libclang-rt-18-dev-wasm32`) for the
odd helper. **~100 JS, the C borrowed. 1 session.**

**Part 7: a real small C library, end to end.** Candidates: a hash
(xxhash32, crc32), a JSON parser (cJSON or jsmn), miniz/zlib's inflate
(also gives a streaming deflate.nb), or lwIP's checksum code first.
Differential tests: the same inputs through the native C and the NB
module (interpreter and native compiler), compared byte for byte; the
instruction counts measured. **Mostly test code; 1-2 sessions.**

**Part 8: a JS engine as js.nb.** MuJS (~15k lines C, ES5, small,
uses doubles throughout and setjmp/longjmp for errors) or Duktape
(~100k lines in one file, ES5.1, also doubles, its own longjmp). Needs
parts 2-7 and: setjmp/longjmp (WASM has none: clang needs
`-mllvm -wasm-enable-sjlj` with the exception-handling proposal, which
NB lacks; or rewrite the engine's error path to return codes; MuJS's
is smaller to change), function pointers everywhere (part 5's
dispatch), a large data segment (the data line), a few hundred KB of
code (NB text size and load time to measure; parking). Doubles in
software make every number op ~200-500 NB instructions: correct, slow.
**Several sessions; MuJS first.**

## How to run

```
sh tools/pipeline/c2nb.sh -o NAME.nb FILE.c [FILE.h ...]   # translate (C2NB_OPT, C2NB_STACK)
sh tools/pipeline/c2nb.sh --check NAME.nb                  # does its carried C still give this text?
sh tests/pipeline/run.sh /tmp/pipe                         # the 43 test programs
sh tests/pipeline/libm.sh /tmp/lm [N]                      # libm.nb bit for bit against musl natively (N random a function)
sh tests/pipeline/libc_sizes.sh /tmp/sz                    # what each C library piece adds to a module
sh tools/pipeline/c2nb.sh --again NAME.nb                  # translate a module anew from its carried C
sh tests/pipeline/parts.sh /tmp/pp                         # deep nests laid out as parts (WAT + C)
W2NB_PARTS=4 sh tests/pipeline/run.sh /tmp/p4              # every function laid out as parts
sh tests/pipeline/measure.sh /tmp/pm                       # the -O table
sh tests/pipeline/measure.sh /tmp/pm part5 OLD.js          # part 5's costs, before (OLD.js) and after
make check-native                                          # also as AArch64 code under QEMU virt
```

Part 1's commands:

```
apt-get install wabt              # only for the old converters / wasm2wat
cd tools/pipeline/pipeline && npm install && CAS9_MODE=strict node test.js
sh tests/pipeline/run.sh /tmp/pipe neos        # all 12 programs
sh tests/pipeline/run.sh /tmp/pipe fork        # the same with wasm2nb_patched (or w2c, c2nb)
node tools/pipeline/wasm2nb_neos.js in.wasm name > name.nb
```
