#!/usr/bin/env python3
"""qemu_wait_sentinel.py — wait until the kernel prints "[boot] ready".

usage: qemu_wait_sentinel.py [--id N] [--timeout SECONDS]
"""
import argparse, os, sys, time
from pathlib import Path

ap = argparse.ArgumentParser()
ap.add_argument("--id", type=int, default=0)
ap.add_argument("--timeout", type=int, default=40)
args = ap.parse_args()

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
suffix = f"-{args.id}" if args.id else ""
LOGFILE = ROOT + f"/build/run{suffix}.log"
SENTINEL = b"[boot] ready"

start = time.time()
while time.time() - start < args.timeout:
    time.sleep(0.5)
    if Path(LOGFILE).exists() and SENTINEL in Path(LOGFILE).read_bytes():
        print(f"sentinel at t={time.time()-start:.1f}s")
        sys.exit(0)
print(f"NOT seen within {args.timeout}s")
sys.exit(1)
