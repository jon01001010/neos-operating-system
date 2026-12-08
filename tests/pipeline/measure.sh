#!/bin/sh
# tests/pipeline/measure.sh OUTDIR: translate every test program with
# several clang optimisation settings and print, for each, how many pass,
# the NB code lines (instructions, not comments or data) and the NB
# instructions all the test calls ran (the interpreter's count). Used to
# choose c2nb.sh's default (NEOS-STATUS.md "Which -O").
#
# tests/pipeline/measure.sh OUTDIR part5 OLD_TRANSLATOR.js: calls through
# function pointers and switches, before and after (NEOS-STATUS.md part
# 5): the part-5 programs translated by an older wasm2nb_neos.js (e.g.
# `git show d453464:tools/pipeline/wasm2nb_neos.js > old.js`) and by this
# one; for each program the NB instructions all its calls ran, then the
# instructions of single calls (an indirect call, a switch case).
OUT=${1:-build/pipe-measure}
HERE=$(cd "$(dirname "$0")" && pwd)
if [ "${2:-}" = part5 ]; then
  OLD=$3
  PROGS="p9_fptr p17_fptable p32_fptable120 p33_objects p34_switch500 p16_switch200 p36_vm p37_exprcalc p35_deepnest"
  W2NB=$OLD sh "$HERE/run.sh" "$OUT/old" neos $PROGS >"$OUT.old.txt" 2>&1
  sh "$HERE/run.sh" "$OUT/new" neos $PROGS >"$OUT.new.txt" 2>&1
  for p in $PROGS; do
    o=$(grep -h '^calls:' "$OUT/old/$p.log" 2>/dev/null | sed 's/calls: *//'); n=$(grep -h '^calls:' "$OUT/new/$p.log" | sed 's/calls: *//')
    printf '%-16s before: %-48s after: %s\n' "$p" "${o:-(not translated)}" "$n"
  done
  echo "single calls (NB instructions, the module's own; before -> after):"
  for p in $PROGS; do
    grep -E '^  [a-z_0-9]+\(' "$OUT/new/$p.log" | while IFS= read -r l; do
      what=$(echo "$l" | sed 's/ = .*//; s/^ *//')
      n=$(echo "$l" | sed -n 's/.*(\([0-9]*\) insns.*/\1/p')
      o=$(grep -F "  $what = " "$OUT/old/$p.log" 2>/dev/null | head -1 | sed -n 's/.*(\([0-9]*\) insns.*/\1/p')
      printf '  %-16s %-36s %8s -> %s\n' "$p" "$what" "${o:--}" "$n"
    done
  done
  exit 0
fi
for opt in "-O1" "-O2" "-O2 -fno-inline -fno-unroll-loops" "-O1 -fno-inline" "-Os"; do
  d="$OUT/$(echo "$opt" | tr -d ' -')"; mkdir -p "$d"
  C2NB_OPT="$opt" sh "$HERE/run.sh" "$d" neos >"$d.txt" 2>&1
  pass=$(grep -c 'PASSED$' "$d.txt")
  all=$(grep -c . "$d.txt")
  ins=$(grep -h '^calls:' "$d"/*.log | sed 's/.*right, \([0-9]*\) NB.*/\1/' | awk '{s+=$1} END {print s}')
  code=$(cat "$d"/*.nb | sed '/^\/\/ data /,/^\/\/ end /d' | grep -v '^ *//' | grep -v '^ *$' | grep -vc '^\(param\|local\|string\|global\)' )
  printf '%-36s pass %2d/%-2d  code lines %6d  instructions run %9d\n' "$opt" "$pass" "$all" "$code" "$ins"
done
