#!/usr/bin/env python3
"""Make the watch's neosfs partition: a FAT16 volume (no partition
table; fat_mount takes a bare volume) with a MODULES folder holding the
modules listed in watch_modules.txt.
usage: mkneosfs.py OUT.img SIZE_BYTES LIST REPO_ROOT
       mkneosfs.py --dir OUT [LIST [REPO_ROOT]]   (--dir-all: also UPDATE)
The second form writes OUT/MODULES (a plain folder: the watch's own
set) for the TF card. --dir-all also writes OUT/UPDATE (every module,
as the Pi's zip: the shell merges UPDATE into MODULES at boot, keeping
what the person made). Not the default yet: watch QEMU 2026-12-07, all
216 on the card: 164 registered, 50 "no room", 5.3 MB taken, 1 MB left
(each module's footer table is 96 x 105 bytes, mostly shared defaults). LIST and REPO_ROOT
default to this port's watch_modules.txt and the repo.
Needs mkfs.vfat (dosfstools) and mcopy/mmd (mtools) for the image."""
import os, shutil, subprocess, sys

here = os.path.dirname(os.path.abspath(__file__))

def modules(lst):
    return [l.strip() for l in open(lst) if l.strip() and not l.startswith('#')]

if sys.argv[1] in ('--dir', '--dir-all'):
    every = sys.argv[1] == '--dir-all'
    out = sys.argv[2]
    lst = sys.argv[3] if len(sys.argv) > 3 else os.path.join(here, '..', 'watch_modules.txt')
    root = sys.argv[4] if len(sys.argv) > 4 else os.path.join(here, '..', '..', '..', '..')
    dst = os.path.join(out, 'MODULES')
    shutil.rmtree(dst, ignore_errors=True)
    os.makedirs(dst)
    mods = modules(lst)
    for m in mods:
        shutil.copy(os.path.join(root, m), dst)
    upd = os.path.join(out, 'UPDATE')
    shutil.rmtree(upd, ignore_errors=True)
    if not every:
        print(f"{dst}: {len(mods)} modules; copy this MODULES folder to the TF card")
        sys.exit(0)
    os.makedirs(upd)
    n = 0
    for d in ('shell', 'genesis', 'demo', 'examples'):
        src = os.path.join(root, 'modules', d)
        for f in sorted(os.listdir(src)):
            if f.endswith('.nb'):
                shutil.copy(os.path.join(src, f), upd); n += 1
    print(f"{dst}: {len(mods)} modules (the watch's own); {upd}: {n} (all, merged at boot)")
    sys.exit(0)

out, size, lst, root = sys.argv[1], int(sys.argv[2], 0), sys.argv[3], sys.argv[4]
mods = modules(lst)
with open(out, 'wb') as f:
    f.truncate(size)
subprocess.run(['mkfs.vfat', '-F', '16', '-s', '1', '-n', 'NEOS', out], check=True,
               stdout=subprocess.DEVNULL)
subprocess.run(['mmd', '-i', out, '::MODULES'], check=True)
paths = [os.path.join(root, m) for m in mods]
subprocess.run(['mcopy', '-i', out] + paths + ['::MODULES/'], check=True)
print(f"neosfs: {len(mods)} modules, {size // 1024} KB volume")
