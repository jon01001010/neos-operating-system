#!/usr/bin/env python3
"""neos_relay.py: the network for NEos over the serial line.

NEos's relay module (modules/shell/relay.nb) writes a request on the
serial line as hex lines between marker lines; this program makes the
real connection (TLS for port 443, plain TCP otherwise), sends the
request, reads the whole answer and writes it back the same way:

    @@NEOS HELLO                      -> @@NEOS HI
    @@NEOS REQ <host> <port> <bytes>  hex lines  @@NEOS END
                                      -> @@NEOS RSP <bytes>  hex lines  @@NEOS END
                                         or @@NEOS ERR <text>

Every other line on the serial line (NEos's own log) is passed over.
Request bodies are never printed: a Claude request carries the API key.

    python3 tools/relay/neos_relay.py --serial /dev/ttyUSB0       a real Pi
    python3 tools/relay/neos_relay.py --qemu                      QEMU (tools/qemu)
    --map api.anthropic.com:443=127.0.0.1:9932   send one host:port elsewhere,
                                                 plain TCP (for testing)
"""
import argparse, os, socket, ssl, sys, time

ap = argparse.ArgumentParser()
ap.add_argument("--serial", help="serial device of a real Pi, e.g. /dev/ttyUSB0")
ap.add_argument("--baud", type=int, default=115200)
ap.add_argument("--qemu", action="store_true", help="QEMU started by tools/qemu/qemu_start.py")
ap.add_argument("--id", type=int, default=0, help="QEMU instance")
ap.add_argument("--map", action="append", default=[], help="HOST:PORT=HOST2:PORT2 (plain TCP)")
ap.add_argument("--timeout", type=float, default=170.0)
args = ap.parse_args()

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
maps = {}
for m in args.map:
    a, b = m.split("=")
    maps[a] = b


def log(*a):
    print("[relay]", *a, flush=True)


class QemuLine:
    """reads the guest's serial output from the log the QEMU tools keep,
    writes into the pipe QEMU reads from"""
    def __init__(self, inst):
        suffix = f"-{inst}" if inst else ""
        self.logf = open(os.path.join(ROOT, "build", f"run{suffix}.log"), "rb")
        self.logf.seek(0, 2)
        self.out = open(f"/tmp/neos-pipe{suffix}.in", "wb", buffering=0)

    def read(self):
        d = self.logf.read(65536)
        if not d:
            time.sleep(0.01)
        return d

    def write(self, b):
        self.out.write(b)


class SerialLine:
    def __init__(self, dev, baud):
        import serial  # pyserial
        self.s = serial.Serial(dev, baud, timeout=0.05)

    def read(self):
        return self.s.read(65536)

    def write(self, b):
        self.s.write(b)


def connect(host, port):
    key = f"{host}:{port}"
    if key in maps:
        h, p = maps[key].rsplit(":", 1)
        log(f"{key} -> {h}:{p} (plain, mapped)")
        return socket.create_connection((h, int(p)), timeout=args.timeout)
    s = socket.create_connection((host, port), timeout=args.timeout)
    if port == 443:
        s = ssl.create_default_context().wrap_socket(s, server_hostname=host)
    return s


def exchange(host, port, req):
    s = connect(host, port)
    s.sendall(req)
    chunks = []
    while True:
        d = s.recv(65536)
        if not d:
            break
        chunks.append(d)
    s.close()
    return b"".join(chunks)


def send_reply(line, data):
    out = [f"@@NEOS RSP {len(data)}\n".encode()]
    for i in range(0, len(data), 64):
        out.append(data[i:i + 64].hex().encode() + b"\n")
    out.append(b"@@NEOS END\n")
    line.write(b"".join(out))


def main():
    line = QemuLine(args.id) if args.qemu else SerialLine(args.serial, args.baud)
    log("listening" + (" to QEMU" if args.qemu else f" on {args.serial}"))
    buf = b""
    req = None  # (host, port, size, [hex lines])
    while True:
        d = line.read()
        if not d:
            continue
        buf += d
        while b"\n" in buf:
            raw, buf = buf.split(b"\n", 1)
            text = raw.replace(b"\r", b"").decode("latin-1")
            if req is not None:
                if text.startswith("@@NEOS END"):
                    host, port, size, hexl = req
                    req = None
                    body = bytes.fromhex("".join(hexl))
                    if len(body) != size:
                        log(f"request cut: {len(body)} of {size} bytes")
                        line.write(b"@@NEOS ERR the request arrived cut\n")
                        continue
                    t = time.time()
                    try:
                        ans = exchange(host, port, body)
                    except Exception as e:
                        log(f"{host}:{port} failed: {e}")
                        line.write(f"@@NEOS ERR {type(e).__name__}\n".encode())
                        continue
                    first = ans.split(b"\r\n", 1)[0].decode("latin-1")
                    log(f"{host}:{port}: {size} bytes out, {len(ans)} back ({first}), {time.time() - t:.1f} s")
                    send_reply(line, ans)
                else:
                    req[3].append(text.strip())
                continue
            if text.startswith("@@NEOS HELLO"):
                line.write(b"@@NEOS HI\n")
            elif text.startswith("@@NEOS REQ "):
                parts = text.split()
                try:
                    req = (parts[2], int(parts[3]), int(parts[4]), [])
                except (IndexError, ValueError):
                    line.write(b"@@NEOS ERR a request line that cannot be read\n")


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
