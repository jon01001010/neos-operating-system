#!/usr/bin/env python3
"""tls_server.py FD CERTDIR SIZE: a TLS 1.2 server on an inherited socket.

After the handshake it sends one application-data record of SIZE bytes
('A'..), then waits for the other end to close. Used by tlsread.c.
"""
import os, socket, ssl, sys

fd, certdir, size = int(sys.argv[1]), sys.argv[2], int(sys.argv[3])
s = socket.socket(fileno=fd)
ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
ctx.minimum_version = ctx.maximum_version = ssl.TLSVersion.TLSv1_2
ctx.load_cert_chain(os.path.join(certdir, "server.pem"), os.path.join(certdir, "server.key"))
t = ctx.wrap_socket(s, server_side=True)
t.sendall(bytes((65 + i // 1000 % 26) for i in range(size)))
try:
    t.recv(1)
except Exception:
    pass
