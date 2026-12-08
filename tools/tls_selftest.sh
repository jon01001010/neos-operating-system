#!/bin/sh
# tls_selftest.sh: NEos's Mbed TLS configuration and root list in real
# handshakes on this computer (needs cc and openssl): a test CA and a
# server certificate (EC, then RSA), served by openssl s_server; the
# client must connect with the CA trusted and the right name, and must
# refuse the CA untrusted or the wrong name.
set -e
cd "$(dirname "$0")/.."
T=$(mktemp -d)
cc -O1 -w -DMBEDTLS_CONFIG_FILE='"neos_config.h"' -Ithird_party/mbedtls -Ithird_party/mbedtls/include \
   -Ithird_party/mbedtls/library -o $T/selftest tests/tls_selftest.c net/ca_roots.c third_party/mbedtls/library/*.c
cd $T
fail=0
for kind in ec rsa; do
  if [ $kind = ec ]; then
    openssl ecparam -name prime256v1 -genkey -noout -out ca.key; openssl ecparam -name prime256v1 -genkey -noout -out srv.key
  else
    openssl genrsa -out ca.key 2048 2>/dev/null; openssl genrsa -out srv.key 2048 2>/dev/null
  fi
  openssl req -x509 -new -key ca.key -subj "/CN=NEos test CA" -days 2 -out ca.pem
  openssl req -new -key srv.key -subj "/CN=neos.test" -out srv.csr
  printf "subjectAltName=DNS:neos.test\n" > ext.cnf
  openssl x509 -req -in srv.csr -CA ca.pem -CAkey ca.key -CAcreateserial -days 2 -extfile ext.cnf -out srv.pem 2>/dev/null
  openssl s_server -accept 18443 -cert srv.pem -key srv.key -www -quiet >/dev/null 2>&1 & S=$!
  sleep 1
  ./selftest 18443 neos.test ca.pem && echo "$kind: trusted: OK" || { echo "$kind: trusted: FAILED"; fail=1; }
  ./selftest 18443 neos.test >/dev/null && { echo "$kind: untrusted CA accepted: FAILED"; fail=1; } || echo "$kind: untrusted CA refused: OK"
  ./selftest 18443 other.test ca.pem >/dev/null && { echo "$kind: wrong name accepted: FAILED"; fail=1; } || echo "$kind: wrong name refused: OK"
  kill $S
done
rm -rf $T
exit $fail
