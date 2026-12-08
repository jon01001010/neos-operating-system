#!/usr/bin/env python3
"""Run a bare-metal AArch64 test program under QEMU's `virt` machine.

The program is built with picolibc's semihosting library (see the
Makefile's check-native target): it reads files, prints and exits through
semihosting, so it runs like a host program but on an AArch64 core
(Cortex-A53, as on the Pi 3B). Used to test the NB native compiler, which
generates AArch64 code and so cannot run in the x86 host tests.

Usage: virt_run.py [--timeout S] PROGRAM.elf [ARG...]
Exit status: the program's.
"""
import os
import shutil
import subprocess
import sys


def qemu_copy():
    """A private copy of the QEMU binary, so that a `pkill qemu-system...`
    run by something else on this machine does not stop the tests."""
    here = os.path.dirname(os.path.abspath(__file__))
    dst = os.path.join(here, "..", "..", "build", "nvirt-aarch64")
    src = shutil.which("qemu-system-aarch64")
    try:
        if not os.path.exists(dst):
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            shutil.copy2(src, dst)
        return dst
    except OSError:
        return src


def main():
    args = sys.argv[1:]
    timeout = 600
    if len(args) >= 2 and args[0] == "--timeout":
        timeout = int(args[1])
        args = args[2:]
    if not args:
        print(__doc__)
        return 2
    elf = args[0]
    semi = "enable=on,target=native"
    for a in [elf] + args[1:]:
        if "," in a:
            print("virt_run: argument with a comma: " + a)
            return 2
        semi += ",arg=" + a
    cmd = [qemu_copy(), "-M", "virt", "-cpu", "cortex-a53", "-m", "1G",
           "-nographic",
           "-semihosting-config", semi, "-kernel", elf]
    try:
        return subprocess.run(cmd, timeout=timeout).returncode
    except subprocess.TimeoutExpired:
        print("virt_run: %s timed out after %d s" % (elf, timeout))
        return 124


if __name__ == "__main__":
    sys.exit(main())
