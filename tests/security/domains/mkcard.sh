#!/bin/sh
# Make a card image: the given MODULES dirs (as `make card`) plus the
# given files in FOREIGN/ (loaded fenced, each in a domain of its own).
# usage: sh mkcard.sh OUT.img "MODDIR..." FOREIGN_FILE...
set -e
OUT=$1; DIRS=$2; shift 2
python3 tools/qemu/mkcard.py "$OUT" 64 build/kernel8.img $DIRS >/dev/null
if [ $# -gt 0 ]; then
  mmd -i "$OUT"@@1M ::FOREIGN
  mcopy -i "$OUT"@@1M "$@" ::FOREIGN/
fi
echo "$OUT: MODULES from $DIRS; FOREIGN: $*"
