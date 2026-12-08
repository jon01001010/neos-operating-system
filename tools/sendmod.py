#!/usr/bin/env python3
"""Send a module to the watch's receive window from a computer: the same
protocol as the Pi's send module (modules/shell/send.nb); receive.nb says
why it is safe.

    python3 tools/sendmod.py --code "ABCD EFGH JKMN" FILE.nb ADDRESS[:PORT]

The code is the one the receive window shows (spaces and dashes are left
out); NEOS_CODE in the environment does as well. The port is 7457 unless
given. Prints the watch's answer ("OK name" or "NO why"); exits 0 when
the watch loaded the module.

The protocol:
  watch -> sender  "NEO1" and a 16-byte nonce, fresh for each transfer
  sender -> watch  pieces of at most 3072 bytes of the module's text:
                   'P', length (2 bytes, big endian), the bytes,
                   HMAC-SHA1(code, nonce || i (4 bytes BE, from 0) || bytes)
                   then 'E', total (4), count (4),
                   HMAC-SHA1(code, nonce || "end" || count || total)
  watch -> sender  "OK name\\n" or "NO why\\n", and it closes

Asking what the watch has (the Pi's send window does this to list only
what is missing):
    python3 tools/sendmod.py --code CODE --list ADDRESS
  sender -> watch  'L', HMAC-SHA1(code, nonce || "lst")
  watch -> sender  "HAVE name name ...\n" (or "NO why\n"), and it closes

Sending the Claude API key (the watch keeps it for the agent):
    python3 tools/sendmod.py --code CODE --key-file FILE ADDRESS
  sender -> watch  'K', length (2), the key XOR keystream (HMAC-SHA1(code,
                   nonce || "kst" || block number byte), 20 bytes a block),
                   HMAC-SHA1(code, nonce || "key" || the encrypted key)
  watch -> sender  "OK key\n" or "NO why\n"

For testing the watch's checks (each must be refused, nothing loaded):
  --tamper N       change one byte of piece N after its MAC is made
  --record FILE    keep what was sent (to play it again with --replay)
  --replay FILE    send those bytes again as they were (an old nonce)
"""
import argparse
import hashlib
import hmac
import os
import socket
import struct
import sys

ALPHA = "23456789ABCDEFGHJKLMNPQRSTUVWXYZ"
PIECE = 3072
LIMIT = 65535


def norm_code(code):
    c = "".join(ch for ch in code.upper() if ch not in " -")
    if len(c) != 12 or any(ch not in ALPHA for ch in c):
        raise SystemExit("sendmod: a code is 12 letters and digits, as the watch shows it")
    return c.encode()


def mac(key, *parts):
    return hmac.new(key, b"".join(parts), hashlib.sha1).digest()


def frames(key, nonce, text, tamper=None):
    """The messages for text under key and nonce, as bytes."""
    out = []
    count = 0
    for off in range(0, len(text), PIECE):
        data = text[off:off + PIECE]
        m = mac(key, nonce, struct.pack(">I", count), data)
        if tamper is not None and tamper == count:
            data = bytes([data[0] ^ 1]) + data[1:]
        out.append(b"P" + struct.pack(">H", len(data)) + data + m)
        count += 1
    total = len(text)
    out.append(b"E" + struct.pack(">II", total, count)
               + mac(key, nonce, b"end", struct.pack(">II", count, total)))
    return b"".join(out)


def recv_exact(s, n):
    b = b""
    while len(b) < n:
        k = s.recv(n - len(b))
        if not k:
            break
        b += k
    return b


def main():
    ap = argparse.ArgumentParser(description="send a module to the watch's receive window")
    ap.add_argument("file", nargs="?", help="the module's .nb file")
    ap.add_argument("address", nargs="?", help="the address the receive window shows, [:port]")
    ap.add_argument("--list", action="store_true", help="ask which modules the watch has")
    ap.add_argument("--key-file", help="send the Claude API key in this file (encrypted)")
    ap.add_argument("--code", default=os.environ.get("NEOS_CODE"), help="the pairing code")
    ap.add_argument("--tamper", type=int, help="change a byte of this piece (a test)")
    ap.add_argument("--record", help="keep the bytes sent in this file (a test)")
    ap.add_argument("--replay", help="send the bytes in this file as they are (a test)")
    ap.add_argument("--timeout", type=float, default=60.0)
    ap.add_argument("--frames", metavar="NONCE",
                    help="print what would be sent for this nonce (hex), as hex; send nothing "
                         "(make check: tests/test_sendmod.c)")
    a = ap.parse_args()
    if a.frames:
        print(frames(norm_code(a.code), bytes.fromhex(a.frames), open(a.file, "rb").read()).hex())
        return
    if a.key_file and a.file and not a.address:
        a.address, a.file = a.file, None
    if a.key_file:
        host, _, port = a.address.partition(":")
        key = open(a.key_file, "rb").read().strip()
        code = norm_code(a.code)
        s = socket.create_connection((host, int(port) if port else 7457), timeout=a.timeout)
        hello = recv_exact(s, 20)
        if len(hello) != 20 or hello[:4] != b"NEO1":
            raise SystemExit("sendmod: no answer from the receive window (is it open?)")
        nonce = hello[4:]
        enc = bytearray()
        for i in range(len(key)):
            if i % 20 == 0:
                ks = mac(code, nonce, b"kst", bytes([i // 20]))
            enc.append(key[i] ^ ks[i % 20])
        enc = bytes(enc)
        s.sendall(b"K" + struct.pack(">H", len(enc)) + enc + mac(code, nonce, b"key", enc))
        reply = b""
        while not reply.endswith(b"\n"):
            k = s.recv(256)
            if not k:
                break
            reply += k
        s.close()
        line = reply.decode("utf-8", "replace").strip()
        print("sendmod: the watch says: %s" % (line or "(nothing)"))
        sys.exit(0 if line.startswith("OK") else 1)
    if a.list and a.file and not a.address:
        a.address, a.file = a.file, None
    if not a.address:
        ap.error("the address is needed")
    if a.list:
        host, _, port = a.address.partition(":")
        s = socket.create_connection((host, int(port) if port else 7457), timeout=a.timeout)
        hello = recv_exact(s, 20)
        if len(hello) != 20 or hello[:4] != b"NEO1":
            raise SystemExit("sendmod: no answer from the receive window (is it open?)")
        s.sendall(b"L" + mac(norm_code(a.code), hello[4:], b"lst"))
        reply = b""
        while not reply.endswith(b"\n"):
            k = s.recv(4096)
            if not k:
                break
            reply += k
        s.close()
        line = reply.decode("utf-8", "replace").strip()
        print(line or "(nothing)")
        sys.exit(0 if line.startswith("HAVE") else 1)

    host, _, port = a.address.partition(":")
    port = int(port) if port else 7457
    text = open(a.file, "rb").read()
    if len(text) > LIMIT:
        raise SystemExit("sendmod: more than 64 KB (%d bytes)" % len(text))
    if not a.replay and not a.code:
        raise SystemExit("sendmod: no code: --code CODE (the receive window shows it)")

    s = socket.create_connection((host, port), timeout=a.timeout)
    hello = recv_exact(s, 20)
    if len(hello) != 20 or hello[:4] != b"NEO1":
        raise SystemExit("sendmod: no answer from the receive window (is it open?)")
    nonce = hello[4:]
    if a.replay:
        body = open(a.replay, "rb").read()
    else:
        body = frames(norm_code(a.code), nonce, text, a.tamper)
    if a.record:
        open(a.record, "wb").write(body)
    print("sendmod: sending %s, %d bytes, to %s:%d" % (a.file, len(text), host, port))
    try:
        s.sendall(body)
    except OSError as e:
        print("sendmod: the connection was lost (%s)" % e)
    reply = b""
    try:
        while not reply.endswith(b"\n"):
            k = s.recv(256)
            if not k:
                break
            reply += k
    except OSError:
        pass
    s.close()
    line = reply.decode("utf-8", "replace").strip()
    print("sendmod: the watch says: %s" % (line or "(nothing)"))
    sys.exit(0 if line.startswith("OK") else 1)


if __name__ == "__main__":
    main()
