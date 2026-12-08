#!/bin/sh
# tests/pipeline/run.sh OUTDIR [CONVERTER] [p1_add ...]
# Each tests/pipeline/pN_*.c: translated to NB (tools/pipeline/c2nb.sh:
# clang -> wasm32 -> wasm2nb_neos.js -> cas10 footer), the same C as a
# native shared library, then piperun (NEos's parser, checker and
# interpreter; every call compared with the native C). The translated
# module is then checked against its carried C (c2nb.sh --check: the
# C inside must translate to exactly this text).
# CONVERTER: neos (the default), or the old ones for comparison: fork
# (fork_updates/wasm2nb_patched.js), w2c (pipeline/wasm2c2nb.js), c2nb
# (pipeline/c2nb-v9.js straight from the C).
# Prints one summary line a program; exit 0 only if all PASSED.
set -u
OUT=$1; CONV=${2:-neos}; shift; [ $# -gt 0 ] && shift
HERE=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$HERE/../.." && pwd)
NODE=${NODE:-$(command -v node || echo /opt/node22/bin/node)}
[ -x "$NODE" ] || NODE=/opt/node22/bin/node
export NODE
# make check runs this where node, clang's wasm32 target and llvm-dwarfdump
# exist, else skips
if [ ! -x "$NODE" ] || ! clang --print-targets 2>/dev/null | grep -q wasm32 ||
   ! { command -v llvm-dwarfdump || command -v llvm-dwarfdump-18; } >/dev/null; then
  echo "pipeline: skipped (needs node, clang with the wasm32 target, llvm-dwarfdump)"; exit 0
fi
mkdir -p "$OUT" && OUT=$(cd "$OUT" && pwd)
cc -O1 -w -I"$ROOT/nb" -o "$OUT/piperun" "$HERE/pipeline_run.c" \
   "$ROOT/nb/nb_parse.c" "$ROOT/nb/nb_emit_bytecode.c" "$ROOT/nb/nb_interp.c" "$ROOT/nb/nb_validate.c" -rdynamic -lm -ldl || exit 1
LIST=${*:-$(cd "$HERE" && ls p[0-9]*_*.c | sed 's/\.c$//' | sort -t_ -k1.2 -n)}
bad=0
for b in $LIST; do
  c="$HERE/$b.c"
  case $CONV in
    neos)
      # a program may ask for other clang flags: a line `// C2NB_OPT: FLAGS`
      # (part 8) `// C2NB_ARGS: --flat`, `// C2NB_STACK: BYTES`
      opt=$(sed -n 's|^// C2NB_OPT: *||p' "$c" | head -1)
      args=$(sed -n 's|^// C2NB_ARGS: *||p' "$c" | head -1)
      stk=$(sed -n 's|^// C2NB_STACK: *||p' "$c" | head -1)
      # shellcheck disable=SC2086
      if [ -n "$opt" ]; then C2NB_OPT=$opt C2NB_STACK=${stk:-8192} sh "$ROOT/tools/pipeline/c2nb.sh" -o "$OUT/$b.nb" $args "$c" >"$OUT/$b.conv" 2>&1
      else C2NB_STACK=${stk:-8192} sh "$ROOT/tools/pipeline/c2nb.sh" -o "$OUT/$b.nb" $args "$c" >"$OUT/$b.conv" 2>&1; fi ;;
    fork|w2c)
      clang --target=wasm32 -O2 -nostdlib -Wl,--no-entry -Wl,--export-all -Wl,--allow-undefined -o "$OUT/$b.wasm" "$c" 2>"$OUT/$b.clang"
      if [ $CONV = fork ]; then "$NODE" "$ROOT/tools/pipeline/fork_updates/wasm2nb_patched.js" "$OUT/$b.wasm" >"$OUT/$b.nb" 2>"$OUT/$b.conv"
      else "$NODE" "$ROOT/tools/pipeline/pipeline/wasm2c2nb.js" "$OUT/$b.wasm" >"$OUT/$b.nb" 2>"$OUT/$b.conv"; fi ;;
    c2nb) "$NODE" "$ROOT/tools/pipeline/pipeline/c2nb-v9.js" "$c" >"$OUT/$b.nb" 2>"$OUT/$b.conv" ;;
  esac
  conv=$?
  # a program that calls C's maths library through libm.nb (musl's libm,
  # translated) is built natively with the same musl libm (its objects
  # linked in, -Bsymbolic: its calls go there, not to this computer's
  # libm), so the answers must be equal bit for bit
  nat=""
  if grep -q '^// extern i32 libm_' "$OUT/$b.nb" 2>/dev/null; then
    if [ ! -f "$OUT/libm_musl.a" ]; then
      mkdir -p "$OUT/libm_musl"
      for f in "$ROOT"/tools/pipeline/libc/libm/*.c; do
        ( cd "$ROOT/tools/pipeline" && cc -O2 -fPIC -ffp-contract=off -std=c99 -fno-strict-aliasing -D_XOPEN_SOURCE=700 -nostdinc \
            -Ilibc/arch/neos -Ilibc/src/include -Ilibc/src/internal -isystem libc/include -w -c "$f" \
            -o "$OUT/libm_musl/$(basename "$f" .c).o" ) || exit 1
      done
      ar rc "$OUT/libm_musl.a" "$OUT"/libm_musl/*.o
    fi
    nat="$OUT/libm_musl.a -Wl,-Bsymbolic"
  fi
  # shellcheck disable=SC2086
  cc -O2 -w -shared -fPIC -o "$OUT/$b.so" "$c" $nat -lm || { echo "$b: native build failed"; bad=1; continue; }
  # the modules it calls through the kernel (i64.nb, f64.nb, libm.nb), loaded beside it
  w=$(sh "$ROOT/tools/pipeline/c2nb.sh" --with-mods "$OUT/$b.nb")
  # shellcheck disable=SC2086
  "$OUT/piperun" $w "$OUT/$b.nb" "$OUT/$b.so" "$HERE/$b.calls" "$OUT/$b.want" >"$OUT/$b.log" 2>&1
  rc=$?
  again=""
  if [ $CONV = neos ] && [ $rc -eq 0 ]; then
    if sh "$ROOT/tools/pipeline/c2nb.sh" --check "$OUT/$b.nb" >>"$OUT/$b.log" 2>&1; then again="source=same"
    else again="source=DIFFERS"; rc=1; fi
  fi
  sum=$(grep -E '^(parse|checker|calls):' "$OUT/$b.log" | sed 's/  */ /g' | tr '\n' ';')
  printf '%-14s convert=%s %s %s %s\n' "$b" "$conv" "$sum" "$again" "$(grep -E '^(PASSED|FAILED)' "$OUT/$b.log" | tail -1)"
  [ $rc -eq 0 ] || bad=1
done
exit $bad
