#!/bin/sh
# qr.sh OUT: modules/shell/qr.nb (Nayuki's QR Code generator, translated)
# against the same C built natively: the codes made from the texts in
# qr.calls, squares read back, the side drawn.
OUT=$1
HERE=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$HERE/../.." && pwd)
mkdir -p "$OUT" && OUT=$(cd "$OUT" && pwd)
cc -O1 -w -I"$ROOT/nb" -o "$OUT/piperun" "$HERE/pipeline_run.c" \
   "$ROOT/nb/nb_parse.c" "$ROOT/nb/nb_emit_bytecode.c" "$ROOT/nb/nb_interp.c" "$ROOT/nb/nb_validate.c" -rdynamic -lm -ldl || exit 1
printf 'void host_draw_fill(int r, int g, int b) {}\nvoid host_draw_rect(int x, int y, int w, int h) {}\n' >"$OUT/draw.c"
cc -O2 -w -shared -fPIC -DNDEBUG -I"$ROOT/third_party/qrcodegen" -o "$OUT/qr.so" \
   "$ROOT/tools/pipeline/examples/qr_neos.c" "$ROOT/third_party/qrcodegen/qrcodegen.c" "$OUT/draw.c" || exit 1
"$OUT/piperun" --with "$ROOT/modules/shell/i64.nb" "$ROOT/modules/shell/qr.nb" "$OUT/qr.so" "$HERE/qr.calls" >"$OUT/qr.log" 2>&1
r=$?
echo "qr: $(grep -E '^calls:' "$OUT/qr.log")"
[ $r = 0 ] && grep -q '^PASSED' "$OUT/qr.log" || { tail -20 "$OUT/qr.log"; exit 1; }
