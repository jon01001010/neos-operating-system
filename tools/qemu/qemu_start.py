#!/usr/bin/env python3
"""qemu_start.py — launch QEMU in background.

Multi-instance: pass --id N to start the Nth instance. Default 0 keeps
backwards compatibility with the original single-instance scripts.

Per-instance files & ports:
  pipe:     /tmp/neos-pipe[-N]{.in,.out}
  log:      build/run[-N].log
  pidfile:  /tmp/neos-qemu[-N].pid
  monitor:  TCP 127.0.0.1:4445+N
"""
import os, subprocess, sys, argparse
from pathlib import Path
import os as _os
ROOT = _os.path.dirname(_os.path.dirname(_os.path.dirname(_os.path.abspath(__file__))))

ap = argparse.ArgumentParser()
ap.add_argument("--id", type=int, default=0)
ap.add_argument("--kernel", default=ROOT + "/build/kernel8.img")
ap.add_argument("--sd", default=None,
                help="raw SD card image (default: build/card.img, which "
                     "`make card` builds; the modules live on it)")
args = ap.parse_args()

inst = args.id
suffix = f"-{inst}" if inst else ""

KERNEL = args.kernel
SD = args.sd or (ROOT + "/build/card.img" if os.path.exists(ROOT + "/build/card.img") else None)
LOGFILE = ROOT + f"/build/run{suffix}.log"
PIPE_BASE = f"/tmp/neos-pipe{suffix}"
PIDFILE = f"/tmp/neos-qemu{suffix}.pid"
LOG_PIDFILE = f"/tmp/neos-log{suffix}.pid"
SCREENPPM = f"/tmp/neos-screen{suffix}.ppm"
MONITOR_PORT = 4445 + inst

for f in [LOGFILE, SCREENPPM, PIPE_BASE + ".in", PIPE_BASE + ".out"]:
    try: os.unlink(f)
    except FileNotFoundError: pass

os.mkfifo(PIPE_BASE + ".in")
os.mkfifo(PIPE_BASE + ".out")

qemu = subprocess.Popen([
    os.environ.get("NEOS_QEMU", "qemu-system-aarch64"), "-M", "raspi3b", "-kernel", KERNEL,
    "-global", "bcm2835-fb.xres=" + os.environ.get("NEOS_W", "800"), "-global", "bcm2835-fb.yres=" + os.environ.get("NEOS_H", "480"),
    "-chardev", f"pipe,id=ser,path={PIPE_BASE}",
    "-serial", "chardev:ser",
    "-monitor", f"tcp:127.0.0.1:{MONITOR_PORT},server,nowait",
    "-display", "none",
] + (["-usb", "-device", "usb-kbd"] if os.environ.get("NEOS_USB_KBD") else [])
  + (["-device", "usb-mouse"] if os.environ.get("NEOS_USB_MOUSE") else [])
  + (["-drive", f"file={SD},if=sd,format=raw"] if SD else [])
  + (["-append", os.environ["NEOS_CMDLINE"]] if os.environ.get("NEOS_CMDLINE") else []),
   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
   start_new_session=True)
Path(PIDFILE).write_text(str(qemu.pid))

log_proc = subprocess.Popen(
    ["cat", PIPE_BASE + ".out"],
    stdout=open(LOGFILE, "wb"),
    stderr=subprocess.DEVNULL,
    start_new_session=True)
Path(LOG_PIDFILE).write_text(str(log_proc.pid))

print(f"qemu[{inst}] pid={qemu.pid} log pid={log_proc.pid} "
      f"monitor=:{MONITOR_PORT} log={LOGFILE}")
