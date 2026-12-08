#!/bin/sh
# Builds netfuzz: net/neos_net.c with lwIP and Mbed TLS, for the host, ASan/UBSan.
# Run from the repository root:  sh tests/security/host/build_net.sh
set -e
H=tests/security/host
B=$H/bin
O=$B/net
mkdir -p $O
SAN="-fsanitize=address,undefined -fno-omit-frame-pointer"
NI="-Inb -Ikernel -Ihost -Ilib -Ithird_party/lwip/src/include -Ithird_party/lwip/port -Ithird_party/mbedtls -Ithird_party/mbedtls/include"
cc_one() { cc -O1 -g -w $SAN $NI '-DMBEDTLS_CONFIG_FILE="neos_config.h"' -c "$1" -o "$2"; }
for f in third_party/lwip/src/core/*.c third_party/lwip/src/core/ipv4/*.c third_party/lwip/src/netif/ethernet.c; do
  o=$O/lwip_$(basename $f .c).o; [ -f $o ] || cc_one $f $o & done; wait
for f in third_party/mbedtls/library/*.c; do
  o=$O/mb_$(basename $f .c).o; [ -f $o ] || cc_one $f $o & done; wait
cc -O1 -g -w $SAN $NI '-DMBEDTLS_CONFIG_FILE="neos_config.h"' -o $B/netfuzz $H/netfuzz.c net/ca_roots.c \
   nb/nb_parse.c nb/nb_emit_bytecode.c nb/nb_interp.c nb/nb_runtime.c $O/*.o -lm
echo built $B/netfuzz
