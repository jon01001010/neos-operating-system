#!/usr/bin/env python3
r"""qemu_keys.py — type into a running instance through its serial pipe.

usage: qemu_keys.py [--id N] 'TEXT'

TEXT uses Python escapes: \r Enter, \x0c Ctrl-L, \x1b[A/B/C/D arrows
(up/down/right/left), \x1b Escape. Arrow sequences are sent in one write,
as a real terminal does; everything else is paced a little.
"""
import argparse, re, time

ap = argparse.ArgumentParser()
ap.add_argument("--id", type=int, default=0)
ap.add_argument("text")
args = ap.parse_args()

suffix = f"-{args.id}" if args.id else ""
data = args.text.encode().decode("unicode_escape").encode("latin1")
with open(f"/tmp/neos-pipe{suffix}.in", "wb", buffering=0) as f:
    for part in re.findall(rb"\x1b\[[A-D]|.", data, re.S):
        f.write(part)
        time.sleep(0.03)
