#!/bin/sh
# tests/pipeline/libm.sh OUTDIR [N]: modules/shell/libm.nb (musl's libm,
# translated) against the SAME musl C built natively for this computer:
# every answer must be equal bit for bit (a NaN only as a NaN). The calls:
# tests/pipeline/libm_calls.py N (edge values and N random arguments a
# function; default 120). Then how far musl (and so libm.nb) is from this
# computer's own libm (glibc), in units in the last place, a function:
# tests/pipeline/libm_ulp.c. The module is also checked against its
# carried C (c2nb.sh --check). Skipped where run.sh skips.
set -u
OUT=$1; N=${2:-120}
HERE=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$HERE/../.." && pwd)
NODE=${NODE:-$(command -v node || echo /opt/node22/bin/node)}
if [ ! -x "$NODE" ] || ! clang --print-targets 2>/dev/null | grep -q wasm32 ||
   ! { command -v llvm-dwarfdump || command -v llvm-dwarfdump-18; } >/dev/null; then
  echo "libm: skipped (needs node, clang with the wasm32 target, llvm-dwarfdump)"; exit 0
fi
mkdir -p "$OUT" && OUT=$(cd "$OUT" && pwd)
L="$ROOT/tools/pipeline/libc"
# musl's libm as this computer's code, with the same headers (they take
# the sizes from the compiler, so they suit both); -Bsymbolic: its calls
# inside stay inside (not glibc's functions of the same names)
( cd "$ROOT/tools/pipeline" && clang -O2 -fPIC -shared -Wl,-Bsymbolic -ffp-contract=off -std=c99 -fno-strict-aliasing \
    -D_XOPEN_SOURCE=700 -nostdinc -Ilibc/arch/neos -Ilibc/src/include -Ilibc/src/internal -isystem libc/include -w \
    -o "$OUT/libm_musl.so" libc/libm/*.c -lm ) || { echo "libm: the native build failed"; exit 1; }
cc -O1 -w -I"$ROOT/nb" -o "$OUT/piperun" "$HERE/pipeline_run.c" \
   "$ROOT/nb/nb_parse.c" "$ROOT/nb/nb_emit_bytecode.c" "$ROOT/nb/nb_interp.c" "$ROOT/nb/nb_validate.c" -rdynamic -lm -ldl || exit 1
python3 "$HERE/libm_calls.py" "$N" >"$OUT/libm.calls"
"$OUT/piperun" --with "$ROOT/modules/shell/i64.nb" --with "$ROOT/modules/shell/f64.nb" "$ROOT/modules/shell/libm.nb" \
    "$OUT/libm_musl.so" "$OUT/libm.calls" "$OUT/libm.want" >"$OUT/libm.log" 2>&1
rc=$?
grep -E '^(parse|checker|init|calls):' "$OUT/libm.log"
grep WRONG "$OUT/libm.log" | head -20
# NB instructions a call, a function (the module's own and in f64/i64.nb)
awk '/^  [a-z0-9_]+\(/ { fn = $1; sub(/\(.*/, "", fn); n = $0; sub(/.*\(/, "", n);
       a = n; sub(/ insns.*/, "", a); b = n; sub(/.*\+ /, "", b); sub(/ in .*/, "", b); t[fn] += a + b; c[fn]++ }
     END { for (f in t) printf "%s %d\n", f, t[f] / c[f] }' "$OUT/libm.log" | sort >"$OUT/libm.cost"
echo "NB instructions a call (average, with f64.nb and i64.nb):"; tr '\n' ' ' <"$OUT/libm.cost" | fold -w 110; echo
if [ -f "$HERE/libm_ulp.c" ]; then
  cc -O1 -w -o "$OUT/libm_ulp" "$HERE/libm_ulp.c" -lm -ldl && "$OUT/libm_ulp" "$OUT/libm_musl.so" "$OUT/libm.calls"
fi
sh "$ROOT/tools/pipeline/c2nb.sh" --check "$ROOT/modules/shell/libm.nb" || rc=1
grep -q '^PASSED' "$OUT/libm.log" || rc=1
[ $rc = 0 ] && echo "libm: PASSED" || echo "libm: FAILED"
exit $rc
