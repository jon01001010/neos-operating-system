# NEos pipeline-produced examples

These are real `.nb` modules produced by the pipeline that have been
verified to **load, run, and produce visible output on a live NEos
kernel under QEMU**.

## hello.nb — first end-to-end demonstration

`hello.js`:
```js
function hello_run() {
  console.log("hello, world");
  console.log(42);
}
function hello_count() {
  console.log("counting:");
  console.log(1);
  console.log(2);
  console.log(3);
}
```

Build:
```sh
node acorn2pars.js hello.js \
  | node parstype.js \
  | node pars2nb.js --module=hello --category=app \
                    --description="JS console.log on NEos" \
                    --entry=hello_run \
  > hello.nb
```

Boot:
```
[sdload]   hello ... ok
[sdload]   hello exports 3 functions
hello, world
42
```

**This is the first JS-authored output visible on NEos.** Console.log
of a string literal lowers to byte writes into module memory at init
time plus a `host_print_str(addr)` call. Console.log of an int lowers
to `host_print(value)`. Both work end-to-end with the substrate's
existing host_log module providing the implementations.

How it works:
1. pars2nb collects every `console.log("literal")` call's poolId into
   a cstring pool
2. After all functions emit, pars2nb appends an init function that
   `store8`s each string's bytes into module memory at offset 256+
   (one byte per opcode pair), followed by a NUL terminator
3. The `// init:` header points at this init function so NEos runs
   it at module load
4. `--entry=hello_run` causes init to also `call hello_run` at the
   end, so a fresh-loaded module actually executes
5. `console.log("hello, world")` lowers to `push 256; call host_print_str`
   where 256 is the memory offset where init placed the bytes
6. `console.log(42)` lowers to `push 42; call host_print`

## guaranteed.nb — pure arithmetic

`guaranteed.js`:
```js
function gtd_add(a, b) { return a + b; }
function gtd_square(x) { return x * x; }
function gtd_fact(n) { if (n <= 1) return 1; return n * gtd_fact(n - 1); }
```

Loads on NEos, registers 3 exports. Pure arithmetic, no substrate deps.

## calc_demo.nb — uses array.nb

`calc_demo.js`:
```js
function calc_sum_arr() { let arr = [1,2,3,4,5]; let total = 0;
                          for (let x of arr) total = total + x; return total; }
function calc_max() { let arr = [3,1,4,1,5,9,2,6]; let m = arr[0];
                      for (let x of arr) if (x > m) m = x; return m; }
function calc_squares_sum(n) { let s = 0;
                              for (let i = 0; i < n; i = i + 1) s = s + i*i;
                              return s; }
```

Compiles to a module with `// requires: array` and `// extern i32
arr_new(i32)` declarations. Loads alongside `array.nb` on NEos with
cross-module externs resolved by the kernel function registry.

## Verifying on NEos

```sh
# Build the kernel
cd neos-work && make

# Create SD image
dd if=/dev/zero of=sd.img bs=1M count=64
mkfs.fat -F32 -n NEOS sd.img
mmd -i sd.img ::modules

# Copy substrate + pipeline modules
mcopy -i sd.img alloc.nb array.nb ::modules/       # substrate
mcopy -i sd.img hello.nb ::modules/                # pipeline

# Boot
qemu-system-aarch64 -M raspi3b -kernel kernel8.img \
  -serial stdio -display none \
  -drive if=sd,index=0,file=sd.img,format=raw
```

## What this proves

- Pipeline `.nb` output matches NEos's nb_parse format exactly
- `// name:`, `// public:`, `// requires:`, `// host:`, `// extern`,
  `// init:` headers all wire correctly
- Cross-module calls into substrate modules resolve via kernel
  function registry
- `console.log` of string literals and integers produces visible
  output on the device
- Module init can populate memory with literal bytes (no static-data
  segment needed) and chain into an entry function

## The architecture in one frame

```
hello.js
   │
   ▼  acorn        (ESTree)
   │
   ▼  acorn2pars   (.pars JSON)
   │
   ▼  parstype     (.pars + type annotations)
   │
   ▼  pars2nb      (NEos .nb with init function that fills memory
   │                with literal bytes, then calls entry)
   │
   ▼  FAT32 SD image
   │
   ▼  qemu-system-aarch64 -M raspi3b
   │
   ▼  NEos kernel: fatfs mount → /modules walk → nb_parse → resolve
   │                externs → register exports → call init
   │
hello, world
42
```

JavaScript source running on a bare-metal Pi 3B emulation.

