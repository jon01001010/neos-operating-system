#!/usr/bin/env python3
"""qemu_stop.py — stop a running instance. usage: qemu_stop.py [--id N]"""
import argparse, os, signal
from pathlib import Path

ap = argparse.ArgumentParser()
ap.add_argument("--id", type=int, default=0)
args = ap.parse_args()
suffix = f"-{args.id}" if args.id else ""
for name in (f"/tmp/neos-qemu{suffix}.pid", f"/tmp/neos-log{suffix}.pid"):
    try:
        os.kill(int(Path(name).read_text()), signal.SIGTERM)
    except (FileNotFoundError, ProcessLookupError, ValueError):
        pass
