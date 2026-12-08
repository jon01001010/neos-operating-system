#!/usr/bin/env python3
"""The code addresses of a watch restart note, as function names.

    tools/crashpc.py dist/watch/neos-watch.sym 4200ed96 42012843 ...
    tools/crashpc.py dist/watch/neos-watch.sym "a crash (...) ... pc 4200ed96 ..."

The note (sysinfo's "restart" row, agentdo's `restart`, the serial log's
[restart] line) ends with "pc" and the addresses. neos-watch.sym is made
with each image (`nm -n` of its code: FLASH.txt), so the addresses of the
image the watch runs are named without the build's ELF. Only the same
image's .sym names them right."""
import bisect
import re
import sys


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    syms = []
    for line in open(sys.argv[1]):
        p = line.split()
        if len(p) >= 3:
            syms.append((int(p[0], 16), p[2]))
    syms.sort()
    starts = [a for a, _ in syms]
    text = " ".join(sys.argv[2:])
    if " pc " in text:
        text = text.split(" pc ", 1)[1]
    for h in re.findall(r"\b(?:0x)?([0-9a-fA-F]{8})\b", text):
        a = int(h, 16)
        i = bisect.bisect_right(starts, a) - 1
        name = f"{syms[i][1]} +{a - syms[i][0]}" if i >= 0 else "?"
        print(f"{a:08x}  {name}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
