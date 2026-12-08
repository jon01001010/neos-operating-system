#!/bin/sh
# Run the FAT tests on fresh FAT16 and FAT32 images and check each with
# fsck afterwards. Skipped if mkfs.vfat / mtools are not installed.
T="$1"
if ! command -v mkfs.vfat >/dev/null || ! command -v mcopy >/dev/null; then
    echo "fat: skipped (needs dosfstools and mtools)"; exit 0
fi
D="$T/fatwork"; rm -rf "$D"; mkdir -p "$D"
printf 'hello\n' > "$D/hello.nb"
printf 'keep me ok\n' > "$D/keep.nb"
printf 'long name\n' > "$D/a_rather_long_module_name.nb"
for kind in "16 32" "32 64" "32 300"; do
    set -- $kind
    img="$D/fat$1-$2.img"
    truncate -s "$2M" "$img"
    mkfs.vfat -F "$1" "$img" >/dev/null || exit 1
    mmd -i "$img" ::MODULES
    mcopy -i "$img" "$D/hello.nb" "$D/keep.nb" "$D/a_rather_long_module_name.nb" ::MODULES/
    "$T/fat" "$img" | grep -E "^FAT|FAIL|fat:" || exit 1
    if ! fsck.vfat -n "$img" >"$D/fsck.log" 2>&1; then
        cat "$D/fsck.log"; echo "fat: fsck found problems"; exit 1
    fi
    # fat_delete removed the long-named file with its long-name entries
    if mdir -i "$img" ::MODULES 2>/dev/null | grep -qi "a_rather_long"; then
        echo "fat: deleted long-name file still listed"; exit 1
    fi
    [ "$(mtype -i "$img" ::MODULES/keep.nb)" = "keep me ok" ] || { echo "fat: keep.nb damaged"; exit 1; }
done
# What a card is when it is not a FAT volume NEos can mount (fat_why, the
# watch's words on its TF card), and the partition tables it mounts: an
# MBR entry, a GPT (a Mac's GUID map), a FAT volume with no table.
python3 - "$D" <<'PY' || exit 1
import struct, sys, zlib, subprocess
d = sys.argv[1]
def mbr(t, start, n):
    m = bytearray(512); m[446 + 4] = t
    m[446 + 8:446 + 16] = struct.pack('<II', start, n); m[510:512] = b'\x55\xaa'; return bytes(m)
def img(name, first, at=None, data=b''):
    with open(f'{d}/{name}', 'wb') as f:
        f.truncate(8 << 20); f.write(first)
        if at is not None: f.seek(at * 512); f.write(data)
vbr = lambda tag: b'\xeb\x76\x90' + tag + bytes(499) + b'\x55\xaa'
img('blank.img', b'')
img('exfat.img', mbr(0x07, 2048, 8192), 2048, vbr(b'EXFAT   '))
img('ntfs0.img', vbr(b'NTFS    '))
img('linux.img', mbr(0x83, 2048, 8192))
# GPT with one FAT32 partition at 2048 (made by mkfs.vfat on its own file)
subprocess.run(['truncate', '-s', '40M', f'{d}/gptp.img'], check=True)
subprocess.run(['mkfs.vfat', '-F', '32', '-s', '1', f'{d}/gptp.img'], check=True, stdout=subprocess.DEVNULL)
subprocess.run(['mmd', '-i', f'{d}/gptp.img', '::MODULES'], check=True)
part = open(f'{d}/gptp.img', 'rb').read()
ent = bytearray(128); ent[0:16] = bytes.fromhex('a2a0d0ebe5b9334487c068b6b72699c7')
ent[32:48] = struct.pack('<QQ', 2048, 2048 + len(part) // 512 - 1)
ents = bytes(ent) + bytes(128 * 127)
h = bytearray(92); h[0:8] = b'EFI PART'; h[8:16] = struct.pack('<II', 0x10000, 92)
h[72:92] = struct.pack('<QIII', 2, 128, 128, zlib.crc32(ents))
with open(f'{d}/gpt.img', 'wb') as f:
    f.truncate(48 << 20); f.write(mbr(0xEE, 1, 0xFFFFFFFF))
    f.write(bytes(h) + bytes(420)); f.write(ents); f.seek(2048 * 512); f.write(part)
PY
want() { out=$("$T/fat" "$D/$1" --why); echo "$out" | grep -q -e "$2" || { echo "fat: $1: got '$out', want '$2'"; exit 1; }; }
want blank.img "-1 not formatted"
want exfat.img "the card is exFAT (partition 1): format it FAT32"
want ntfs0.img "the card is NTFS: format it FAT32"
want linux.img "no FAT partition (types 83)"
want gpt.img "0 FAT32"
want fat32-64.img "0 FAT32"
echo "fat: a card's words: blank, exFAT, NTFS, Linux, GPT (mounted), FAT32"
rm -rf "$D"
echo "fat: images pass fsck"
