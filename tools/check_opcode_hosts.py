#!/usr/bin/env python3
"""Every host function the Opcode compiler's programs call (the HOSTS
list in tests/test_opcode.c) must be in the shell's shared list (externs[]
in shell/shell_host.c), with the same parameter count and return: else a
program the IDE makes is refused on the device although the tests pass."""
import re, sys
oc = dict()
src = open("tests/test_opcode.c").read()
block = src[src.index("static const host_def HOSTS"):]
block = block[:block.index("};")]
for n, p, r in re.findall(r'\{\s*"(host_\w+)",\s*(\d+),\s*(\d+)', block):
    oc[n] = (int(p), int(r))
sh = dict()
for n, p, r in re.findall(r'\{\s*"host_\w+",\s*"(host_\w+)",\s*(\d+),\s*(\d+)\s*\}',
                          open("shell/shell_host.c").read()):
    sh[n] = (int(p), int(r))
bad = [f"{n}: compiler {v}, shell {sh.get(n, 'missing')}" for n, v in oc.items() if sh.get(n) != v]
for b in bad: print("opcode hosts:", b)
print(f"opcode hosts: {len(oc)} checked, {len(bad)} wrong")
sys.exit(1 if bad else 0)
