#!/usr/bin/env python3
"""libm_calls.py [N]: the calls tests/pipeline/libm.sh makes of libm.nb
(piperun's `l` lines), each function on its edge values and N random
arguments (default 120; a fixed seed, so the file is always the same).
Random arguments come three ways: plain numbers in the function's useful
range, numbers spread over every exponent (random bit patterns, finite),
and numbers near the function's hard spots (pi/2 multiples for the trig
functions, 1 for log, the overflow edge for exp)."""
import math
import random
import struct
import sys

N = int(sys.argv[1]) if len(sys.argv) > 1 else 120
R = random.Random(20261202)


def bits(x):
    return 'bits:0x%016x' % struct.unpack('<Q', struct.pack('<d', x))[0]


def fbits(x):
    return 'bits:0x%08x' % struct.unpack('<I', struct.pack('<f', x))[0]


def anyd():
    while True:
        b = R.getrandbits(64)
        x = struct.unpack('<d', struct.pack('<Q', b))[0]
        if math.isfinite(x):
            return x


def anyf():
    while True:
        b = R.getrandbits(32)
        x = struct.unpack('<f', struct.pack('<I', b))[0]
        if math.isfinite(x):
            return x


EDGE = [0.0, -0.0, 1.0, -1.0, 0.5, -0.5, 2.0, -2.0, 3.0, 10.0, 0.1, 1e-300, -1e-300, 5e-324, -5e-324,
        2.2250738585072014e-308, 1.7976931348623157e308, -1.7976931348623157e308, 1e300, 1e22, -1e22,
        math.pi, math.pi / 2, math.pi / 4, -math.pi / 2, 3 * math.pi / 2, 709.78, 709.79, -745.13, -745.14,
        710.0, 1.0000000000000002, 0.9999999999999999, 1e-10, 0.75, 1.5, 100.0, 1e8, 2 ** 52 + 0.5,
        float('inf'), float('-inf'), float('nan')]
EDGEF = [0.0, -0.0, 1.0, -1.0, 0.5, 2.0, 0.1, 1e-38, 1e-45, -1e-45, 3.4028234663852886e38, 1e10, 88.72, 88.73,
         -103.97, -103.98, 3.1415927, 1.5707964, 100.0, float('inf'), float('-inf'), float('nan')]

# name: (signature, a random argument)
D1 = {
    'acos': lambda: R.uniform(-1, 1), 'asin': lambda: R.uniform(-1, 1), 'atan': lambda: R.uniform(-20, 20),
    'acosh': lambda: R.uniform(1, 50), 'asinh': lambda: R.uniform(-50, 50), 'atanh': lambda: R.uniform(-1, 1),
    'cbrt': lambda: R.uniform(-1e6, 1e6), 'cos': lambda: R.uniform(-100, 100), 'sin': lambda: R.uniform(-100, 100),
    'tan': lambda: R.uniform(-100, 100), 'cosh': lambda: R.uniform(-20, 20), 'sinh': lambda: R.uniform(-20, 20),
    'tanh': lambda: R.uniform(-10, 10), 'erf': lambda: R.uniform(-6, 6), 'erfc': lambda: R.uniform(-6, 27),
    'exp': lambda: R.uniform(-745, 710), 'exp2': lambda: R.uniform(-1075, 1024), 'expm1': lambda: R.uniform(-40, 710),
    'log': lambda: R.uniform(0, 1e6), 'log10': lambda: R.uniform(0, 1e6), 'log2': lambda: R.uniform(0, 1e6),
    'log1p': lambda: R.uniform(-1, 100), 'logb': lambda: anyd(), 'tgamma': lambda: R.uniform(-30, 172),
}
NEAR = {
    'sin': lambda: R.randint(-20, 20) * math.pi / 2 + R.uniform(-1e-6, 1e-6),
    'cos': lambda: R.randint(-20, 20) * math.pi / 2 + R.uniform(-1e-6, 1e-6),
    'tan': lambda: R.randint(-20, 20) * math.pi / 2 + R.uniform(-1e-6, 1e-6),
    'log': lambda: 1 + R.uniform(-1e-3, 1e-3), 'log2': lambda: 1 + R.uniform(-1e-3, 1e-3),
    'log10': lambda: 1 + R.uniform(-1e-3, 1e-3), 'log1p': lambda: R.uniform(-1e-5, 1e-5),
    'exp': lambda: R.uniform(700, 710), 'expm1': lambda: R.uniform(-1e-5, 1e-5),
}
D2 = {
    'atan2': lambda: (R.uniform(-10, 10), R.uniform(-10, 10)),
    'hypot': lambda: (R.uniform(-1e3, 1e3), R.uniform(-1e3, 1e3)),
    'pow': lambda: (R.uniform(0, 20), R.uniform(-30, 30)),
    'fdim': lambda: (R.uniform(-10, 10), R.uniform(-10, 10)),
    'remainder': lambda: (R.uniform(-1e3, 1e3), R.uniform(-10, 10)),
    'nextafter': lambda: (anyd(), anyd()),
}
F1 = {
    'acosf': lambda: R.uniform(-1, 1), 'asinf': lambda: R.uniform(-1, 1), 'atanf': lambda: R.uniform(-20, 20),
    'cbrtf': lambda: R.uniform(-1e6, 1e6), 'cosf': lambda: R.uniform(-100, 100), 'sinf': lambda: R.uniform(-100, 100),
    'tanf': lambda: R.uniform(-100, 100), 'coshf': lambda: R.uniform(-20, 20), 'sinhf': lambda: R.uniform(-20, 20),
    'tanhf': lambda: R.uniform(-10, 10), 'expf': lambda: R.uniform(-103, 88), 'exp2f': lambda: R.uniform(-150, 128),
    'expm1f': lambda: R.uniform(-20, 88), 'logf': lambda: R.uniform(0, 1e6), 'log10f': lambda: R.uniform(0, 1e6),
    'log2f': lambda: R.uniform(0, 1e6), 'log1pf': lambda: R.uniform(-1, 100),
}
F2 = {
    'atan2f': lambda: (R.uniform(-10, 10), R.uniform(-10, 10)),
    'hypotf': lambda: (R.uniform(-1e3, 1e3), R.uniform(-1e3, 1e3)),
    'powf': lambda: (R.uniform(0, 20), R.uniform(-30, 30)),
}

out = ['# tests/pipeline/libm_calls.py %d: libm.nb against musl\'s same C built natively' % N]
for fn, g in D1.items():
    for x in EDGE:
        out.append('l %s dd %s' % (fn, bits(x)))
    for i in range(N):
        x = g() if i % 3 else anyd()
        if i % 5 == 4 and fn in NEAR:
            x = NEAR[fn]()
        out.append('l %s dd %s' % (fn, bits(x)))
for x in EDGE:
    out.append('l ilogb id %s' % bits(x))
for i in range(N // 4):
    out.append('l ilogb id %s' % bits(anyd()))
for fn, g in D2.items():
    for x in EDGE[::3]:
        for y in EDGE[1::4]:
            out.append('l %s ddd %s %s' % (fn, bits(x), bits(y)))
    for i in range(N):
        x, y = g() if i % 3 else (anyd(), anyd())
        out.append('l %s ddd %s %s' % (fn, bits(x), bits(y)))
for fn, g in F1.items():
    for x in EDGEF:
        out.append('l %s ff %s' % (fn, fbits(x)))
    for i in range(N // 2):
        x = g() if i % 3 else anyf()
        out.append('l %s ff %s' % (fn, fbits(x)))
for fn, g in F2.items():
    for x in EDGEF[::3]:
        for y in EDGEF[1::4]:
            out.append('l %s fff %s %s' % (fn, fbits(x), fbits(y)))
    for i in range(N // 2):
        x, y = g() if i % 3 else (anyf(), anyf())
        out.append('l %s fff %s %s' % (fn, fbits(x), fbits(y)))
print('\n'.join(out))
