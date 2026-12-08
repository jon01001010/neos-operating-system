#!/bin/bash
# Full round-trip: C → NB → bytecode → ARM64 → NB → C
# Usage: ./roundtrip.sh input.c
set -e

IN="${1:-orig.c}"
BASE="${IN%.c}"

echo "=== 1. C → NB ==="
node c2nb-v9.js "$IN" > "$BASE.1.nb"
echo "  wrote $BASE.1.nb"

echo "=== 2. NB → bytecode ==="
node nbasm.js "$BASE.1.nb" > "$BASE.2.json"
echo "  wrote $BASE.2.json"

echo "=== 3. bytecode → ARM64 asm ==="
node nb2arm.js "$BASE.2.json" > "$BASE.3.s"
echo "  wrote $BASE.3.s"

echo "=== 4. assemble to binary ==="
aarch64-linux-gnu-as -o "$BASE.4.o" "$BASE.3.s"
aarch64-linux-gnu-objcopy -O binary -j .text "$BASE.4.o" "$BASE.4.bin"
echo "  wrote $BASE.4.bin"

echo "=== 5. ARM64 → NB (arm2nb) ==="
node arm2nb.js "$BASE.4.bin" > "$BASE.5.nb"
echo "  wrote $BASE.5.nb"

echo "=== 6. NB → C (nb2c) ==="
node nb2c.js "$BASE.5.nb" > "$BASE.6.c"
echo "  wrote $BASE.6.c"

echo ""
echo "--- original ($IN) ---"
cat "$IN"
echo "--- recovered ($BASE.6.c) ---"
cat "$BASE.6.c"
