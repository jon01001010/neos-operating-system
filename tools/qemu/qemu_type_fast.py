#!/usr/bin/env python3
"""Same as qemu_type.py but 40ms drip — slightly faster bulk send."""
import os, sys, time, argparse

ap = argparse.ArgumentParser()
ap.add_argument("keys")
ap.add_argument("--id", type=int, default=0)
args = ap.parse_args()

suffix = f"-{args.id}" if args.id else ""
PIPE_IN = f"/tmp/neos-pipe{suffix}.in"

data = args.keys.encode("utf-8").decode("unicode_escape").encode("latin-1")
with open(PIPE_IN, "wb", buffering=0) as f:
    for b in data:
        f.write(bytes([b]))
        f.flush()
        time.sleep(0.04)
print(f"qemu[{args.id}] sent {len(data)} bytes")
