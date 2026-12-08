#!/bin/sh
# make_zip.sh — build the release zip dist/neos-sdcard.zip from a clean
# staging folder.
#
#   neos-sdcard/
#     kernel8.img          build/kernel8.img (make)
#     kernel8-4core.img    $KERNEL_4CORE, else dist/kernel8-4core.img, if it
#                          is a kernel that applies update/ (an older one
#                          would leave update/ untouched: it is left out).
#                          kernel8.img runs on one core; this one on all
#                          four, for testing the four-core freeze.
#     kernel8.elf          build/kernel8.elf, if there is one
#     config.txt           boot/config.txt
#     bootcode.bin, start.elf, fixup.dat   boot/firmware (the Pi's firmware)
#     README.txt           tools/README.txt
#     update/              every module file (modules/shell, genesis, demo,
#                          examples)
#
# There is no modules/ folder in the zip: unzipped over a card it can
# overwrite none of the user's module files. NEos merges update/ into
# modules/ at boot (shell_host.c, card_apply_updates) and empties it.
#
# usage: tools/make_zip.sh [OUT.zip]     (default dist/neos-sdcard.zip)
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=${1:-$ROOT/dist/neos-sdcard.zip}
case "$OUT" in /*) ;; *) OUT=$(pwd)/$OUT ;; esac
[ -f "$ROOT/build/kernel8.img" ] || { echo "make_zip: build/kernel8.img missing: run make"; exit 1; }

STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
Z=$STAGE/neos-sdcard
mkdir -p "$Z/update"
cp "$ROOT/build/kernel8.img" "$Z/"
FOUR=${KERNEL_4CORE:-$ROOT/dist/kernel8-4core.img}
if [ -f "$FOUR" ]; then
    if grep -q "in UPDATE" "$FOUR"; then cp "$FOUR" "$Z/kernel8-4core.img"
    else echo "make_zip: $FOUR predates update/ merging; left out (set KERNEL_4CORE)"; fi
fi
[ -f "$ROOT/build/kernel8.elf" ] && cp "$ROOT/build/kernel8.elf" "$Z/"
cp "$ROOT/boot/config.txt" "$Z/config.txt"
# the Pi's boot firmware (start.elf and fixup.dat are a matched pair):
# with it the zip alone makes a card that boots
cp "$ROOT/boot/firmware/bootcode.bin" "$ROOT/boot/firmware/start.elf" "$ROOT/boot/firmware/fixup.dat" "$Z/"
cp "$ROOT/tools/README.txt" "$Z/README.txt"
# whose work is in the kernel and the fonts, and their licences
mkdir -p "$Z/LICENSES"
cp "$ROOT"/LICENSES/*.txt "$Z/LICENSES/"
cp "$ROOT/docs/THIRD_PARTY.md" "$Z/THIRD_PARTY.md"
cp "$ROOT/LICENSE" "$ROOT/LICENSE-MIT" "$ROOT/LICENSE-APACHE" "$Z/"
for d in shell genesis demo examples; do
    cp "$ROOT"/modules/$d/*.nb "$Z/update/"
done

mkdir -p "$(dirname "$OUT")"
rm -f "$OUT"
(cd "$STAGE" && zip -qr -X "$OUT" neos-sdcard)
echo "$OUT: $(ls "$Z/update" | wc -l) module files in update/, $(du -k "$OUT" | cut -f1) KB"
