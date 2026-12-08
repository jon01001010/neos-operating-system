#!/usr/bin/env python3
"""qemu_type.py — drip-feed keys to QEMU via the named pipe.

Multi-instance: pass --id N to target the Nth instance.
Default 0 = original /tmp/neos-pipe.in.
"""
import os, sys, time, argparse

ap = argparse.ArgumentParser()
ap.add_argument("keys", help="key string with python escape sequences")
ap.add_argument("--id", type=int, default=0)
ap.add_argument("--delay", type=float, default=0.05,
                help="seconds between bytes (default 0.05)")
args = ap.parse_args()

suffix = f"-{args.id}" if args.id else ""
PIPE_IN = f"/tmp/neos-pipe{suffix}.in"

data = args.keys.encode("utf-8").decode("unicode_escape").encode("latin-1")
with open(PIPE_IN, "wb", buffering=0) as f:
    for b in data:
        f.write(bytes([b]))
        f.flush()
        time.sleep(args.delay)
print(f"qemu[{args.id}] sent {len(data)} bytes")
