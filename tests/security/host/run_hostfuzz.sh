#!/bin/bash
# Runs hostfuzz over seeds; a function that hangs (>5 s in C) is recorded
# and skipped from then on; a sanitizer report stops that seed and its
# log is kept in crashes/. Run from the repository root.
#   tests/security/host/run_hostfuzz.sh FIRST_SEED LAST_SEED ITERS
H=tests/security/host
B=$H/bin
export ASAN_OPTIONS=detect_leaks=0:abort_on_error=0
export UBSAN_OPTIONS=print_stacktrace=1
MODS="modules/shell/clock.nb modules/shell/notes.nb modules/shell/ide.nb"
SKIP=${SKIP:-}
mkdir -p $H/crashes
for seed in $(seq $1 $2); do
  while :; do
    SKIP=$SKIP timeout 600 $B/hostfuzz $seed $3 - $MODS > $B/seed$seed.log 2>&1
    rc=$?
    h=$(grep -o 'HANG (>5s) in: [a-z_]*\.[a-z_0-9]*' $B/seed$seed.log | sed 's/.*\.//')
    if [ $rc = 3 ] && [ -n "$h" ]; then
      echo "seed $seed: hang in $h: $(grep 'HANG' $B/seed$seed.log)" | tee -a $H/crashes/hangs.txt
      SKIP=$SKIP,$h; continue
    fi
    if grep -q 'ERROR: AddressSanitizer' $B/seed$seed.log; then
      cp $B/seed$seed.log $H/crashes/hostfuzz-seed$seed.log
      echo "seed $seed: ASan report (rc $rc): $(grep -m1 'LAST CALL' $B/seed$seed.log)"
      grep -m3 'ERROR: AddressSanitizer\|runtime error' $B/seed$seed.log
    else
      echo "seed $seed: no ASan report (rc $rc), UBSan lines: $(grep -c 'runtime error' $B/seed$seed.log) $(grep -a 'done:' $B/seed$seed.log)"
    fi
    break
  done
done
echo "SKIP=$SKIP"
