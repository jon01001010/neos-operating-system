#!/bin/bash
# Deep campaign: the fuzzer built against a locally-patched interpreter
# (the two already-found interpreter OOBs guarded) so a run is not cut
# short by them. Integer-overflow UB is reported but does not halt; only
# a real ASan memory error aborts a seed. Any abort here is a NEW finding.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
FUZZ="$HERE/build/fuzz_patched"
CORPUS=$(find "$ROOT/modules" -name '*.nb')
BUDGET="${1:-240}"; NPER="${2:-300000}"
mkdir -p "$HERE/crashes" "$HERE/found2"
export ASAN_OPTIONS=abort_on_error=1:halt_on_error=1:detect_leaks=0
export UBSAN_OPTIONS=halt_on_error=0:print_stacktrace=0:silence_unsigned_overflow=1
start=$(date +%s); seed=1; crashes=0
while true; do
  now=$(date +%s); [ $((now-start)) -ge "$BUDGET" ] && break
  dump="$HERE/found2/last_$seed.nb"
  NBFUZZ_DUMP="$dump" "$FUZZ" -r "$seed" -n "$NPER" $CORPUS >/dev/null 2>"$HERE/found2/err_$seed.txt"
  rc=$?
  if [ $rc -ne 0 ] && grep -q "AddressSanitizer" "$HERE/found2/err_$seed.txt"; then
    sig=$(grep -m1 -oE "AddressSanitizer: [a-z-]+" "$HERE/found2/err_$seed.txt")
    line=$(grep -m1 -oE "nb_[a-z_]+\.c:[0-9]+" "$HERE/found2/err_$seed.txt")
    echo "NEW seed=$seed $line $sig"
    cp "$dump" "$HERE/crashes/new_seed${seed}.nb" 2>/dev/null
    crashes=$((crashes+1))
  fi
  seed=$((seed+1))
done
echo "patched campaign: $((seed-1)) seeds, $crashes NEW memory crashes, $((now-start)) s"
