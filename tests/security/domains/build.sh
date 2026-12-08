#!/bin/sh
# Build the hostile-module harness (aarch64 Linux, run with qemu-aarch64).
# Interpreter only (-DNEOS_NO_NATIVE): the native compiler needs EL1 (ic
# ialluis, an executable heap); native code is tested in QEMU raspi3b.
# usage: sh tests/security/domains/build.sh   (from the repository root)
set -e
D=tests/security/domains
OUT=build/secdom
mkdir -p $OUT
aarch64-linux-gnu-gcc -static -O1 -g -w -DNEOS_NO_NATIVE \
  -Inb -Ikernel -Ihost -Ilib -Ishell -Ifs -Idrivers/rpi -Idrivers/usb -Iarch/arm64 -I. -Inet \
  -o $OUT/harness $D/harness.c host/*.c kernel/kernel.c \
  nb/nb_parse.c nb/nb_emit_bytecode.c nb/nb_interp.c nb/nb_validate.c nb/nb_runtime.c nb/nb_native.c fs/fat.c -lm
echo "built $OUT/harness"
