#!/usr/bin/env python3
"""qemu_snap_keep.py — screendump WITHOUT quitting qemu.

Multi-instance: --id N targets the Nth qemu.
"""
import socket, time, sys, os, argparse
from pathlib import Path

ap = argparse.ArgumentParser()
ap.add_argument("output", nargs="?", default="/tmp/neos.png")
ap.add_argument("--id", type=int, default=0)
args = ap.parse_args()

inst = args.id
suffix = f"-{inst}" if inst else ""
SCREENPPM = f"/tmp/neos-screen{suffix}.ppm"
MONITOR_PORT = 4445 + inst

try: os.unlink(SCREENPPM)
except FileNotFoundError: pass

s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
s.settimeout(3)
s.connect(("127.0.0.1", MONITOR_PORT))
time.sleep(0.3)
try: s.recv(4096)
except socket.timeout: pass

s.sendall(b"stop\n")
time.sleep(0.5)
s.sendall(f"screendump {SCREENPPM}\n".encode())
time.sleep(2)
s.sendall(b"cont\n")
time.sleep(0.3)
s.close()

if Path(SCREENPPM).exists() and Path(SCREENPPM).stat().st_size > 1000:
    from PIL import Image
    Image.open(SCREENPPM).save(args.output)
    print(f"screenshot[{inst}]: {args.output}")
else:
    sz = Path(SCREENPPM).stat().st_size if Path(SCREENPPM).exists() else 0
    print(f"WARN[{inst}]: bad screendump size={sz}")
