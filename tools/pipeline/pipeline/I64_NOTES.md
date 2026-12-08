# i64 in NB — Read Before You Convert

## The short version

NB has i32, f32, f64. It does not have i64. You don't need to add one to
work with 64-bit integers — you just have to remember that an i64 in
memory is 8 contiguous bytes, and NB can read those 8 bytes as two
4-byte i32 loads. No conversion happens. No precision is lost. You're
just accessing the value at the granularity NB natively supports.

## The mechanics

Given an i64 stored at `addr` (little-endian, 8 bytes):

```
get addr
load            // low 4 bytes  → low_i32 on stack
get addr
push 4
add
load            // high 4 bytes → high_i32 on stack
```

Stack is now `[low_i32, high_i32]`. That's the entire 64-bit value,
in two halves, available as native NB stack slots. No `load64` opcode
needed. No type system change needed.

To write an i64 back to memory, the inverse — two `store`s at `addr`
and `addr+4`.

## Why this is the right move

The "convert i32 to f32 to f64 to i64" path technically works as a
sequence of legal ops, but f32 in the middle silently truncates any
i32 value above 2^23 (~8 million). Once that precision is lost,
widening back to f64 or i64 doesn't recover it. The bytes were never
the problem — the float intermediate was.

Reading the bytes directly skips the float ladder entirely. The i64
value never leaves integer space. Whatever bit pattern is in memory
is exactly what ends up in the two i32 halves.

## Endianness

NB inherits WASM's little-endian convention. The low 4 bytes are at
the lower address. The first `load` gives you the low half; the second
`load` (at `addr+4`) gives you the high half. Stay consistent across
the system, convert at boundaries when talking to big-endian sources
(network byte order, some legacy protocols).

## What you can do with the pair without recombining

Most i64 questions decompose cleanly into i32 ops on the halves:

| Operation         | How                                                    |
|-------------------|--------------------------------------------------------|
| Is zero           | `low == 0 && high == 0`                                |
| Is negative       | `(high >> 31) != 0` (high bit of high half = sign bit) |
| Is equal to other | `lo_a == lo_b && hi_a == hi_b`                         |
| Less than (signed)| Compare highs as signed; if equal compare lows unsigned|
| Add               | Add lows, detect carry, add highs + carry              |
| Subtract          | Subtract lows, detect borrow, subtract from highs      |
| Negate            | Bitwise-NOT both halves, add 1 to low with carry       |
| Shift left by N<32| `(high<<N)|(low>>(32-N))`, `low<<N`                    |

Multiply and divide are uglier but doable as schoolbook routines on
the halves. The general pattern: 32-bit machines did 64-bit arithmetic
this way for decades before native 64-bit support became common, and
NB is in the same position.

## Sign extension when widening i32 → i64

When you want to widen an i32 to i64:

- **Low half** = the original i32
- **High half** = `i32 >> 31` (arithmetic shift)
  → `0x00000000` if i32 was non-negative
  → `0xFFFFFFFF` if i32 was negative

For unsigned widening, just use `0` for the high half.

## Truncating i64 → i32

Drop the high half. Keep the low. Done.

The result is correct mod 2^32, which is the standard "truncate"
semantics. If you want to detect that the i64 didn't actually fit in
i32, check that the high half equals the sign-extension of the low's
top bit before discarding.

## f64 in memory

Same trick works for reading f64 bit patterns: two `load`s give you
the 64 bits as two i32s. You **cannot** do float math on the halves —
they're a bit-level view. But you can move, store, copy, hash, or
serialize the pair without ever invoking float ops.

When you actually need to compute, NB has native `dload`, `dstore`,
`dadd`, `dsub`, `dmul`, `ddiv` for f64. Use those. The two-i32 trick is
for cases where you want to handle the bytes without caring about the
numerical interpretation.

## The one rough edge: i64 on the stack

NB stack slots are i32-sized. If a function wants to return an i64,
it can't put both halves in a single return slot. Three options:

1. **Pair-on-stack:** return both halves; caller pops two values.
   Cleanest for inline use. Requires a calling-convention rule that
   "i64 result = two slots, low first."
2. **Out-pointer:** caller passes an address; callee writes both
   halves to that address; function returns nothing (or returns a
   status). Good when the caller wants the result in memory anyway.
3. **Memory-only:** keep i64s in memory always, never on the stack.
   Functions take and return addresses, not values. Slowest but
   simplest — no calling-convention changes needed.

For a v1 implementation, option 3 (memory-only) avoids touching the
calling convention at all. Option 1 is the right answer once i64 is
common enough to deserve first-class treatment.

## Does this need an NB module?

Yes — wrapping the patterns above as named functions in a `i64`
module (`i64_load`, `i64_store`, `i64_add`, `i64_mul`, `i64_eq`,
`i64_lt`, `i64_widen_i32`, `i64_truncate_to_i32`, etc.) is the natural
move. Then any module that needs 64-bit integers `requires: i64` and
calls the routines. NB itself doesn't grow. The IR stays at three
numeric types. The capability is added by composition, the way every
other capability in the system is added.

That's also the cleanest answer for the FPGA target: `nb2verilog`
synthesizes the i64 module's functions as ordinary tiles with the
standard 4-wire envelope. No special-case codegen. The "type" is
implemented in user code, not in the compiler, which keeps the backend
simple and keeps the abstraction at the level the system already
operates at.

## Summary

You don't convert an i64. You read it. The bytes are already the
value. NB sees them as two i32s, which is exactly what a 32-bit
stack machine should see. Everything else — arithmetic, comparison,
widening, truncation — is a routine you can write in NB once and call
from anywhere.

The i32 → f32 → f64 → i64 ladder is a workaround for a problem you
don't actually have. The right move is two `load`s.
