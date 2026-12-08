#!/usr/bin/env python3
"""Make a raw SD card image for QEMU laid out like a real NEos card:
a partition table and one FAT32 boot partition holding kernel8.img and
the MODULES folder with every .nb file from the given directories.

usage: mkcard.py [--update] OUT.img [SIZE_MB [KERNEL [MODULE_DIR ...]]]

--update puts the module files in UPDATE instead of MODULES, as a
release zip does: NEos moves them into MODULES at boot (merging each
with the card's file of the same module, if there is one).

SIZE_MB must be a power of two (QEMU requires it); default 64. Without
module directories, modules/shell, modules/genesis and modules/demo are
used. Needs mkfs.vfat (dosfstools) and mcopy (mtools). To look inside:

    mdir  -i OUT.img@@1M ::MODULES
    mtype -i OUT.img@@1M ::MODULES/notes.nb
"""
import glob, os, struct, subprocess, sys, tempfile

args = sys.argv[1:]
folder = 'MODULES'
if args and args[0] == '--update':
    folder = 'UPDATE'
    args = args[1:]
out = args[0]
mb = int(args[1]) if len(args) > 1 else 64
root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
kernel = args[2] if len(args) > 2 else os.path.join(root, 'build', 'kernel8.img')
dirs = args[3:] or [os.path.join(root, 'modules', d) for d in ('shell', 'genesis', 'demo')]
mods = sorted(f for d in dirs for f in glob.glob(os.path.join(d, '*.nb')))

start = 2048                       # partition begins at 1 MiB
blocks = mb * 2048 - start
with tempfile.TemporaryDirectory() as d:
    part = os.path.join(d, 'p.img')
    with open(part, 'wb') as f:
        f.truncate(blocks * 512)
    subprocess.run(['mkfs.vfat', '-F', '32', '-n', 'NEOS', part], check=True,
                   stdout=subprocess.DEVNULL)
    if os.path.exists(kernel):
        subprocess.run(['mcopy', '-i', part, kernel, '::kernel8.img'], check=True)
    subprocess.run(['mmd', '-i', part, '::' + folder], check=True)
    for i in range(0, len(mods), 40):
        subprocess.run(['mcopy', '-i', part] + mods[i:i + 40] + ['::%s/' % folder], check=True)
    mbr = bytearray(512)
    mbr[446:462] = struct.pack('<B3sB3sII', 0x80, b'\xfe\xff\xff', 0x0C,
                               b'\xfe\xff\xff', start, blocks)
    mbr[510:512] = b'\x55\xaa'
    with open(out, 'wb') as f, open(part, 'rb') as p:
        f.write(mbr)
        f.seek(start * 512)
        while True:
            chunk = p.read(1 << 20)
            if not chunk:
                break
            f.write(chunk)
        f.truncate(mb * 2048 * 512)
print(f'{out}: {mb} MB, FAT32 at block {start}, kernel8.img + {len(mods)} modules in {folder}')
