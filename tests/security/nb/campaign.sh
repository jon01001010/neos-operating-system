#!/bin/bash
# Fuzz campaign: run the ASan/UBSan fuzzer over the module corpus with a
# series of seeds. On each crash, save the triggering input (the dump
# file) into crashes/ with the seed in its name, record a one-line
# classification, then continue with the next seed. Stops after MAX
# seeds or SECONDS_BUDGET seconds.
#
# Usage: campaign.sh [SECONDS_BUDGET] [N_PER_SEED]
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
FUZZ="$HERE/build/fuzz"
CORPUS=$(find "$ROOT/modules" -name '*.nb')
BUDGET="${1:-240}"
NPER="${2:-200000}"
mkdir -p "$HERE/crashes" "$HERE/found"
export ASAN_OPTIONS=abort_on_error=1:halt_on_error=1:detect_leaks=0
export UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=0
start=$(date +%s)
seed=1
crashes=0
while true; do
  now=$(date +%s); [ $((now - start)) -ge "$BUDGET" ] && break
  dump="$HERE/found/last_$seed.nb"
  NBFUZZ_DUMP="$dump" "$FUZZ" -r "$seed" -n "$NPER" $CORPUS >/dev/null 2>"$HERE/found/err_$seed.txt"
  rc=$?
  if [ $rc -ne 0 ]; then
    sig=$(grep -m1 -oE 'ERROR: AddressSanitizer: [a-z-]+|runtime error: [^
]+|SUMMARY: [^
]+' "$HERE/found/err_$seed.txt" | head -1)
    line=$(grep -m1 -oE 'nb_[a-z_]+\.c:[0-9]+' "$HERE/found/err_$seed.txt" | head -1)
    echo "seed=$seed rc=$rc $line $sig"
    cp "$dump" "$HERE/crashes/crash_seed${seed}.nb" 2>/dev/null
    crashes=$((crashes+1))
  fi
  seed=$((seed+1))
done
echo "campaign: $((seed-1)) seeds, $crashes crashing seeds, $(( (now-start) )) s"
