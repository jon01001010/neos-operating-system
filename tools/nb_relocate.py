#!/usr/bin/env python3
"""nb_relocate.py — move a fixed memory area of a converted .nb down.

    tools/nb_relocate.py IN.nb OUT.nb --from PAGE --to PAGE [--pages N] [--memory PAGES]

Converted programs can keep their globals and scratch at fixed addresses
far above the memory they really use (doom.nb keeps 41 of them just
above 64 MB, which forces it to declare 1028 pages while it uses 262).
This rewrites every `push` constant inside the area [--from, --from + --pages)
pages to the same offset inside the area starting at --to, and sets the
header's `// memory:` line to --memory (default: --to + --pages).

A constant is rewritten only if it falls inside the area, so pick an
area whose addresses cannot be ordinary numbers in the program. Check
the result: run both files and compare what they do.
"""
import argparse, re, sys

PAGE = 65536
ap = argparse.ArgumentParser()
ap.add_argument("src"); ap.add_argument("dst")
ap.add_argument("--from", dest="frm", type=int, required=True, help="first page of the area")
ap.add_argument("--to", type=int, required=True, help="first page to move it to")
ap.add_argument("--pages", type=int, default=4, help="size of the area in pages")
ap.add_argument("--memory", type=int, help="pages to declare")
a = ap.parse_args()

lo, hi, delta = a.frm * PAGE, (a.frm + a.pages) * PAGE, (a.to - a.frm) * PAGE
text = open(a.src, encoding="utf-8").read()
moved = 0

def fix(m):
    global moved
    v = int(m.group(2))
    if lo <= v < hi:
        moved += 1
        return f"{m.group(1)}{v + delta}"
    return m.group(0)

# A constant in the area is moved only where it is used as an address.
# It is left alone where it is an operand of arithmetic (64 MB is also
# bit 26, used in flags and fixed-point maths) or the value half of a
# `push ADDR / push VALUE / store` pair.
ARITH = {"add", "sub", "mul", "div", "div_u", "mod", "mod_u", "rem_u", "and", "or",
         "xor", "shl", "shr", "shr_u", "eq", "ne", "lt", "gt", "le", "ge",
         "lt_u", "gt_u", "le_u", "ge_u"}
# Calls whose arguments in the area are addresses: the hand-written shims.
KEEP_CALLEES = ("host_", "genesis_", "neos_", "fs_", "__nb_")
lines = text.split("\n")
skipped = 0
for i, line in enumerate(lines):
    m = re.fullmatch(r"(\s*push )(-?\d+)\s*", line)
    if not m or not (lo <= int(m.group(2)) < hi):
        continue
    nxt = lines[i + 1].split()[0] if i + 1 < len(lines) and lines[i + 1].split() else ""
    prev_push = i > 0 and re.fullmatch(r"\s*push -?\d+\s*", lines[i - 1])
    callee = lines[i + 1].split()[1] if nxt == "call" and len(lines[i + 1].split()) > 1 else ""
    # An argument to a translated function (w123_f) is a number as often
    # as an address; only the hand-written calls are known to take one.
    keep_arg = nxt == "call" and not callee.startswith(KEEP_CALLEES)
    if nxt in ARITH or (prev_push and nxt == "store") or keep_arg:
        skipped += 1
        continue
    lines[i] = fix(m)
text = "\n".join(lines)
mem = a.memory if a.memory else a.to + a.pages
text, n = re.subn(r"(?m)^// memory:.*$", f"// memory: {mem}", text, count=1)
if n == 0:
    sys.exit("no // memory: line in the header")
open(a.dst, "w", encoding="utf-8").write(text)
print(f"{skipped} left as numbers; {moved} constants moved from page {a.frm} to page {a.to}; memory: {mem} pages")
