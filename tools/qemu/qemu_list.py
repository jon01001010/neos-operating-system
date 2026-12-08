#!/usr/bin/env python3
"""qemu_list.py — show status of all qemu instances."""
import os, socket
from pathlib import Path
import os as _os
ROOT = _os.path.dirname(_os.path.dirname(_os.path.dirname(_os.path.abspath(__file__))))

print(f"{'inst':<6}{'qemu_pid':<10}{'log_pid':<10}{'monitor':<10}{'log':<40}{'state'}")
print("-" * 100)

found = 0
for inst in range(0, 16):
    suffix = f"-{inst}" if inst else ""
    pidfile = f"/tmp/neos-qemu{suffix}.pid"
    log_pidfile = f"/tmp/neos-log{suffix}.pid"
    logfile = ROOT + f"/build/run{suffix}.log"
    monitor = 4445 + inst

    if not Path(pidfile).exists():
        continue
    try:
        qpid = int(Path(pidfile).read_text())
    except Exception:
        continue

    # Check if qemu is alive
    try:
        os.kill(qpid, 0)
        alive = "alive"
    except ProcessLookupError:
        alive = "dead"
    except PermissionError:
        alive = "alive"

    # Check [boot] ready in log
    state = alive
    if alive == "alive" and Path(logfile).exists():
        try:
            with open(logfile, "rb") as f:
                content = f.read()
            if b">>[boot] ready<<" in content:
                state = "ready"
        except Exception:
            pass

    log_pid = "?"
    if Path(log_pidfile).exists():
        try: log_pid = Path(log_pidfile).read_text().strip()
        except Exception: pass

    print(f"{inst:<6}{qpid:<10}{log_pid:<10}:{monitor:<9}{logfile:<40}{state}")
    found += 1

if found == 0:
    print("(no instances running)")
