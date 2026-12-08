#!/bin/sh
# tests/pipeline/js.sh OUTDIR [NAME ...]
# Pipeline part 8: modules/shell/js.nb (MuJS 1.3.7, third_party/mujs,
# unchanged, with tools/pipeline/examples/js_neos.c) runs the JavaScript
# programs in tests/pipeline/js/*.js and tests/pipeline/js.calls, each
# compared with the same C built natively (MuJS with the same -D limits,
# read from js.nb's clang line). A program is handed over as the terminal
# would: js_clear, js_append in pieces of at most 1000 bytes, then
# js_eval("") printing its output (print() -> the C library's stdout ->
# term_print). Run with TZ=UTC: NEos's C library keeps UTC only.
# Writes OUTDIR/js.want and OUTDIR/js.calls for make check-native (QEMU
# virt: js.nb as AArch64 code). Exit 0 only if every call matched.
set -u
OUT=$1; shift
HERE=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$HERE/../.." && pwd)
NODE=${NODE:-$(command -v node || echo /opt/node22/bin/node)}
mkdir -p "$OUT" && OUT=$(cd "$OUT" && pwd)
NB="$ROOT/modules/shell/js.nb"
cc -O1 -w -I"$ROOT/nb" -o "$OUT/piperun" "$HERE/pipeline_run.c" \
   "$ROOT/nb/nb_parse.c" "$ROOT/nb/nb_emit_bytecode.c" "$ROOT/nb/nb_interp.c" "$ROOT/nb/nb_validate.c" -rdynamic -lm -ldl || exit 1
# the same C natively, with the module's own -D settings
DEFS=$(sed -n 's|^//   clang: *||p' "$NB" | head -1 | sed 's/ -Wl,.*//' | grep -o ' -D[^ ]*' | tr '\n' ' ')
# shellcheck disable=SC2086
cc -O2 -w -shared -fPIC $DEFS -I"$ROOT/third_party/mujs" -o "$OUT/js.so" "$ROOT/tools/pipeline/examples/js_neos.c" \
   "$ROOT/third_party/mujs/one.c" -lm || exit 1
NAMES=${*:-$(cd "$HERE/js" && ls *.js | sed 's/\.js$//')}
# the calls: tests/pipeline/js.calls, then each program in pieces
python3 -I - "$HERE/js" "$HERE/js.calls" $NAMES >"$OUT/js.calls" <<'EOF'
import sys
d, calls, names = sys.argv[1], sys.argv[2], sys.argv[3:]
print(open(calls).read().rstrip('\n'))
def q(s):
    o = ''
    for b in s.encode('utf-8'):
        c = chr(b)
        if c == '\\': o += '\\\\'
        elif c == '"': o += '\\"'
        elif c == '\n': o += '\\n'
        elif b < 32 or b > 126: o += '\\x%02x' % b
        else: o += c
    return o
for n in names:
    src = open('%s/%s.js' % (d, n), encoding='utf-8').read()
    print('# %s.js' % n)
    print('o reset')
    print('o clear')
    b = src.encode('utf-8')
    i = 0
    while i < len(b):
        j = min(len(b), i + 1000)
        while j < len(b) and (b[j] & 0xC0) == 0x80: j -= 1
        print('o append "%s"' % q(b[i:j].decode('utf-8')))
        i = j
    print('o eval "" 0 0')
EOF
W=$(sh "$ROOT/tools/pipeline/c2nb.sh" --with-mods "$NB")
# shellcheck disable=SC2086
TZ=UTC "$OUT/piperun" $W "$NB" "$OUT/js.so" "$OUT/js.calls" "$OUT/js.want" >"$OUT/js.log" 2>&1
rc=$?
grep WRONG "$OUT/js.log" | head -10
echo "js.nb: $(grep -E '^calls:' "$OUT/js.log") $(tail -1 "$OUT/js.log") (programs: $(echo $NAMES | wc -w))"
exit $rc
