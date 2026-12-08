#!/bin/bash
# Run every module and hand case through nbrun on an AArch64 core (QEMU
# user mode), comparing the interpreter against the native compiler for
# each zero-arg function. Prints only modules where they DIFF, plus a
# final tally. Uses the statically-linked arm64 nbrun directly.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
NB="$HERE/build/nbrun-arm64"
files=$(find "$ROOT/modules" -name '*.nb'; ls "$HERE"/cases/*.nb 2>/dev/null)
n=0; diffs=0; loadfail=0
for f in $files; do
  n=$((n+1))
  out=$(qemu-aarch64 "$NB" "$f" -q -b 2000000 2>/dev/null)
  rc=$?
  if [ $rc -eq 3 ]; then diffs=$((diffs+1)); echo "DIFF $f"; echo "$out" | grep -A2 DIFF; fi
  [ $rc -eq 1 ] && loadfail=$((loadfail+1))
done
echo "checked $n files: $diffs with native/interp diffs, $loadfail load-failed"
