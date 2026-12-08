#!/bin/sh
# mkcerts.sh DIR: a test CA and a server certificate for test.local (RSA 2048)
set -e
d=${1:-build/secnet/certs}
mkdir -p "$d"
openssl req -x509 -newkey rsa:2048 -nodes -keyout "$d/ca.key" -out "$d/ca.pem" -days 3650 \
    -subj "/CN=secnet test CA" -addext "basicConstraints=critical,CA:TRUE" -addext "keyUsage=keyCertSign" 2>/dev/null
openssl req -newkey rsa:2048 -nodes -keyout "$d/server.key" -out "$d/server.csr" -subj "/CN=test.local" 2>/dev/null
printf "subjectAltName=DNS:test.local\n" > "$d/ext.cnf"
openssl x509 -req -in "$d/server.csr" -CA "$d/ca.pem" -CAkey "$d/ca.key" -CAcreateserial \
    -out "$d/server.pem" -days 3650 -extfile "$d/ext.cnf" 2>/dev/null
echo "certs in $d"
