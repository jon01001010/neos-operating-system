#!/bin/sh
# Builds the security harnesses under ASan/UBSan into tests/security/host/bin.
# Run from the repository root:  sh tests/security/host/build.sh
set -e
H=tests/security/host
B=$H/bin
mkdir -p $B
SAN="-fsanitize=address,undefined -fno-omit-frame-pointer"
I="-Iarch/arm64 -Iinit -Ikernel -Ihost -Inb -Ishell -Ifs -Idrivers/rpi -Idrivers/usb -Ilib -Inet -I."
CF="-O1 -g -w $SAN $I"
# host_time.c reads the ARM timer: a host copy reads the clock instead
sed -e 's/__asm__ volatile ("mrs %0, cntvct_el0" : "=r"(v));/v = (uint64_t)clock();/' \
    -e 's/__asm__ volatile ("mrs %0, cntfrq_el0" : "=r"(f));/f = CLOCKS_PER_SEC;/' \
    -e 's/#include <stdint.h>/#include <stdint.h>\n#include <time.h>/' host/host_time.c > $B/host_time_host.c
HOSTC="$(ls host/*.c | grep -v host_time.c) $B/host_time_host.c"
NB="nb/nb_parse.c nb/nb_emit_bytecode.c nb/nb_interp.c nb/nb_runtime.c nb/nb_validate.c"
cc $CF -o $B/hostfuzz $H/hostfuzz.c $HOSTC kernel/kernel.c $NB fs/fat.c -lm
[ -f $H/filefuzz.c ] && cc $CF -o $B/filefuzz $H/filefuzz.c $HOSTC kernel/kernel.c $NB fs/fat.c -lm
[ -f $H/fatfuzz.c ] && cc $CF -Ifs -o $B/fatfuzz $H/fatfuzz.c fs/fat.c
echo built: $B/hostfuzz $B/filefuzz $B/fatfuzz
cc $CF -o $B/targeted $H/targeted.c $HOSTC kernel/kernel.c $NB fs/fat.c -lm
echo built: $B/targeted
