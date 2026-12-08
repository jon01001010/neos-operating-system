#!/bin/bash
# prepass v4: preprocess; keep lines from the target file and project headers
F="$(realpath "$1")"; D="$(dirname "$F")"; shift
gcc -E -nostdinc -DPACKEDATTR= "-D__attribute__(x)="  -I /home/claude/stubinc -I "$D" "$@" "$F" 2>/dev/null | \
awk -v tgt="$F" -v proj="$D/" '
  /^# [0-9]+ "/ {
    fn = $3; gsub(/"/, "", fn);
    keep = (fn == tgt) || (index(fn, proj) == 1);
    next }
  keep { print }' | \
clang-format -style="{BasedOnStyle: llvm, AllowShortFunctionsOnASingleLine: None, BreakBeforeBraces: Attach, ColumnLimit: 200}"
