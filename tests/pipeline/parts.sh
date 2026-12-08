#!/bin/sh
# tests/pipeline/parts.sh OUTDIR: the translator's "parts" (a function
# nested deeper than NB's 32 blocks laid out as parts in a loop,
# wasm2nb_neos.js, NEOS-STATUS.md part 5) tested where C rarely goes:
#  1. parts_carry.wat: hand-written WebAssembly with values on the stack
#     across blocks, loops and ifs (block results, a value under a block,
#     a float and a 64-bit value carried, br_table with values), translated
#     plainly and with every function laid out as parts (W2NB_PARTS=3, 4),
#     against the answers of the same .wasm run by node's WebAssembly;
#  2. some C programs with every function laid out as parts (W2NB_PARTS=4:
#     every block, loop and if a part), against the C, as run.sh does.
# Skipped without node, wat2wasm (wabt), clang's wasm32 target.
set -u
OUT=${1:-build/pipe-parts}
HERE=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$HERE/../.." && pwd)
NODE=${NODE:-$(command -v node || echo /opt/node22/bin/node)}
if [ ! -x "$NODE" ] || ! command -v wat2wasm >/dev/null || ! clang --print-targets 2>/dev/null | grep -q wasm32; then
  echo "pipeline parts: skipped (needs node, wat2wasm, clang with the wasm32 target)"; exit 0
fi
mkdir -p "$OUT"
bad=0
cc -O1 -w -I"$ROOT/nb" -o "$OUT/piperun" "$HERE/pipeline_run.c" \
   "$ROOT/nb/nb_parse.c" "$ROOT/nb/nb_emit_bytecode.c" "$ROOT/nb/nb_interp.c" "$ROOT/nb/nb_validate.c" -rdynamic -lm -ldl || exit 1
wat2wasm "$HERE/parts_carry.wat" -o "$OUT/carry.wasm" || exit 1
"$NODE" "$HERE/parts_want.js" "$OUT/carry.wasm" >"$OUT/carry.want" || exit 1
for L in 0 3 4; do
  W2NB_PARTS=$L "$NODE" "$ROOT/tools/pipeline/wasm2nb_neos.js" "$OUT/carry.wasm" --name carry --no-dwarf >"$OUT/carry$L.nb" || bad=1
  "$OUT/piperun" --with "$ROOT/modules/shell/i64.nb" "$OUT/carry$L.nb" "$OUT/carry.want" >"$OUT/carry$L.log" 2>&1 || bad=1
  printf 'parts_carry level %s: %s parts regions, %s values kept in locals: %s\n' "$L" \
    "$(grep -c 'laid out as parts' "$OUT/carry$L.nb")" "$(grep -c 'set __s' "$OUT/carry$L.nb")" "$(tail -1 "$OUT/carry$L.log")"
done
W2NB_PARTS=4 sh "$HERE/run.sh" "$OUT/all4" neos ${PARTS_PROGS:-p16_switch200 p17_fptable p26_i64flow p33_objects p36_vm p37_exprcalc} || bad=1
exit $bad
