#!/bin/sh
# tests/pipeline/cjson.sh OUTDIR [TEST ...]
# Pipeline part 7: cJSON 1.7.18 (third_party/cjson, unchanged) and ITS OWN
# TEST SUITE (third_party/cjson/tests: 21 programs on Unity 2.4.3), each
# translated by tools/pipeline/c2nb.sh into a module of its own (the test,
# cJSON.c it includes, Unity, the C library pieces), run by NEos's parser,
# checker and interpreter (piperun), and compared line for line with the
# same C built natively (cJSON's tests print one line a test and a
# summary). Then modules/shell/cjson.nb (tools/pipeline/examples/
# cjson_neos.c around cJSON) on tests/pipeline/cjson.calls.
#
# Built as cJSON's CMakeLists builds them, Unity as shipped: with setjmp
# (part 8; part 7 built them with Unity's -DUNITY_EXCLUDE_SETJMP_H). A
# failing assertion longjmps out of its test; tests/pipeline/unity_fail.c
# fails on purpose (from 12 calls deep too) so the jump is taken.
# parse_examples and json_patch_tests read their inputs with fopen
# (tools/pipeline/libc/src/neos/neos_file.c): piperun answers the card's
# calls from third_party/cjson/tests (--files), the native C reads the
# same files. Writes OUTDIR/NAME.want for make check-native (QEMU virt:
# the same modules as AArch64 code). Exit 0 only if every test module
# printed what the native C printed.
set -u
OUT=$1; shift
HERE=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$HERE/../.." && pwd)
NODE=${NODE:-$(command -v node || echo /opt/node22/bin/node)}
[ -x "$NODE" ] || NODE=/opt/node22/bin/node
export NODE
if [ ! -x "$NODE" ] || ! clang --print-targets 2>/dev/null | grep -q wasm32 ||
   ! { command -v llvm-dwarfdump || command -v llvm-dwarfdump-18; } >/dev/null; then
  echo "cjson: skipped (needs node, clang with the wasm32 target, llvm-dwarfdump)"; exit 0
fi
mkdir -p "$OUT" && OUT=$(cd "$OUT" && pwd)
CJ="$ROOT/third_party/cjson"
cc -O1 -w -I"$ROOT/nb" -o "$OUT/piperun" "$HERE/pipeline_run.c" \
   "$ROOT/nb/nb_parse.c" "$ROOT/nb/nb_emit_bytecode.c" "$ROOT/nb/nb_interp.c" "$ROOT/nb/nb_validate.c" -rdynamic -lm -ldl || exit 1
TESTS=${*:-"parse_examples parse_number parse_hex4 parse_string parse_array parse_object parse_value
  print_string print_number print_array print_object print_value misc_tests parse_with_opts compare_tests
  cjson_add readme_examples minify_tests json_patch_tests old_utils_tests misc_utils_tests"}
UNITY="tests/unity/src/unity.c tests/unity/src/unity.h tests/unity/src/unity_internals.h tests/unity/examples/unity_config.h"
DEFS="-DCJSON_NESTING_LIMIT=100"
files() {
  echo "tests/$1.c tests/common.h cJSON.c cJSON.h $UNITY"
  case $1 in json_patch_tests|old_utils_tests|misc_utils_tests) echo "cJSON_Utils.c cJSON_Utils.h" ;; esac
}
# translate them all: the first alone (it builds the C library archive
# and c2nb's piperun if they are not there), the rest four at a time
for t in $TESTS; do echo "$t"; done | sed -n 1p >"$OUT/list1"
for t in $TESTS; do echo "$t"; done | sed 1d >"$OUT/list2"
for l in list1 list2; do xargs -P 4 -I{} sh -c '
  t={}; cd "'"$CJ"'" && sh "'"$ROOT"'/tools/pipeline/c2nb.sh" -o "'"$OUT"'/$t.nb" --name "$t" --root . '"$DEFS"' $(
    echo "tests/$t.c tests/common.h cJSON.c cJSON.h '"$UNITY"'";
    case $t in json_patch_tests|old_utils_tests|misc_utils_tests) echo "cJSON_Utils.c cJSON_Utils.h" ;; esac) >"'"$OUT"'/$t.conv" 2>&1' <"$OUT/$l"
done
bad=0; nt=0; nf=0; nn=0
echo "o main 0 0" >"$OUT/main.calls"
for t in $TESTS; do
  # the same C natively, built where c2nb built it (Unity prints __FILE__)
  # shellcheck disable=SC2046
  ( cd "$CJ" && cc -O2 -w -shared -fPIC $DEFS -o "$OUT/$t.so" $(files "$t" | tr ' ' '\n' | grep '\.c$' | grep -v '^cJSON\.c$') -lm ) ||
    { echo "$t: native build failed"; bad=1; continue; }
  w=$(sh "$ROOT/tools/pipeline/c2nb.sh" --with-mods "$OUT/$t.nb")
  # shellcheck disable=SC2086
  ( cd "$CJ/tests" && "$OUT/piperun" --files . $w "$OUT/$t.nb" "$OUT/$t.so" "$OUT/main.calls" "$OUT/$t.want" ) >"$OUT/$t.log" 2>&1
  rc=$?
  # the summary Unity printed: "N Tests F Failures I Ignored"
  sum=$(grep -o '[0-9]* Tests [0-9]* Failures [0-9]* Ignored' "$OUT/$t.want" | head -1)
  insn=$(sed -n 's/.*right, \([0-9]*\) NB instructions.*/\1/p' "$OUT/$t.log")
  printf '%-18s %-36s %s %s NB instructions\n' "$t" "${sum:-?}" "$([ $rc = 0 ] && echo "same as native" || echo DIFFERS)" "${insn:-?}"
  set -- $sum
  if [ $# -ge 6 ]; then nt=$((nt + $1)); nf=$((nf + $3)); fi
  [ $rc = 0 ] && nn=$((nn + 1)) || { bad=1; grep -E 'WRONG|trap|FAILED|want:|got:' "$OUT/$t.log" | head -6; }
done
echo "cJSON's own tests: $(echo $TESTS | wc -w) programs, $nt tests ($nf failing natively), $nn programs print exactly what the native C prints"
# Unity's setjmp taken: tests that fail on purpose (pipeline part 8)
( cd "$CJ" && sh "$ROOT/tools/pipeline/c2nb.sh" -o "$OUT/unity_fail.nb" --name unity_fail --root . "$ROOT/tests/pipeline/unity_fail.c" \
    tests/unity/src/unity.c tests/unity/src/unity.h tests/unity/src/unity_internals.h tests/unity/examples/unity_config.h ) >"$OUT/unity_fail.conv" 2>&1
( cd "$ROOT/tests/pipeline" && cc -O2 -w -shared -fPIC -I"$CJ" -o "$OUT/unity_fail.so" unity_fail.c "$CJ/tests/unity/src/unity.c" -lm ) || bad=1
w=$(sh "$ROOT/tools/pipeline/c2nb.sh" --with-mods "$OUT/unity_fail.nb")
# shellcheck disable=SC2086
"$OUT/piperun" $w "$OUT/unity_fail.nb" "$OUT/unity_fail.so" "$OUT/main.calls" "$OUT/unity_fail.want" >"$OUT/unity_fail.log" 2>&1 || bad=1
echo "unity_fail (fails on purpose): $(grep -o '[0-9]* Tests [0-9]* Failures [0-9]* Ignored' "$OUT/unity_fail.want" | head -1), $(tail -1 "$OUT/unity_fail.log")"
# the module NEos ships, on its calls
cc -O2 -w -shared -fPIC -DENABLE_LOCALES -DCJSON_NESTING_LIMIT=100 -I"$CJ" -o "$OUT/cjson.so" "$ROOT/tools/pipeline/examples/cjson_neos.c" \
   "$CJ/cJSON.c" "$CJ/cJSON_Utils.c" -lm || exit 1
w=$(sh "$ROOT/tools/pipeline/c2nb.sh" --with-mods "$ROOT/modules/shell/cjson.nb")
# shellcheck disable=SC2086
"$OUT/piperun" $w "$ROOT/modules/shell/cjson.nb" "$OUT/cjson.so" "$HERE/cjson.calls" "$OUT/cjson.want" >"$OUT/cjson.log" 2>&1 || bad=1
echo "cjson.nb: $(grep -E '^calls:' "$OUT/cjson.log") $(tail -1 "$OUT/cjson.log")"
exit $bad
