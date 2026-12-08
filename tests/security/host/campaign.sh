#!/bin/bash
# A bounded campaign of every fuzzer (about 15 minutes on 4 cores).
# Run from the repository root after build.sh (and build_net.sh):
#   tests/security/host/campaign.sh
H=tests/security/host
B=$H/bin
export ASAN_OPTIONS=detect_leaks=0
MODS="modules/shell/*.nb modules/genesis/*.nb modules/demo/*.nb modules/examples/*.nb"
# FAT images for fatfuzz and for lazy blocks
for k in "16 4" "32 40"; do set -- $k; img=$H/corpus/fat$1.img
  [ -f $img ] && continue
  truncate -s ${2}M $img; mkfs.vfat -F $1 -s 1 $img >/dev/null
  mmd -i $img ::MODULES ::UPDATE ::FOREIGN
  mcopy -i $img modules/shell/clock.nb modules/shell/notes.nb ::MODULES/
  mcopy -i $img modules/shell/clock.nb ::UPDATE/; mcopy -i $img modules/shell/notes.nb ::FOREIGN/
done
for w in 1 2; do img=$B/lazy$w.img; rm -f $img; truncate -s 64M $img; mkfs.vfat -F 16 $img >/dev/null; mmd -i $img ::MODULES; done
( FATIMG=$B/lazy1.img timeout 900 $B/filefuzz 31 40000 $MODS > $B/c_ff31.log 2>&1 ) &
( FATIMG=$B/lazy2.img timeout 900 $B/filefuzz 32 40000 $MODS > $B/c_ff32.log 2>&1 ) &
( timeout 900 $B/fatfuzz 41 40000 $H/corpus/fat16.img > $B/c_fat16.log 2>&1;
  timeout 900 $B/fatfuzz 42 20000 $H/corpus/fat32.img > $B/c_fat32.log 2>&1 ) &
( SKIP=host_draw_rect_stroke,host_draw_line,host_draw_poly,host_draw_circle,host_draw_rrect,host_draw_circle_stroke \
  $H/run_hostfuzz.sh 6 9 150 > $B/c_host.log 2>&1 ) &
wait
for f in $B/c_*.log; do echo "== $f"; grep -a -m3 'ERROR: AddressSanitizer\|HANG\|done:\|seed .*:' $f; done
