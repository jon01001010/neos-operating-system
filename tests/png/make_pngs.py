#!/usr/bin/env python3
"""Make the PNG files and expected pixels for tests/test_pngfile.c.

usage: python3 tests/png/make_pngs.py      (from the repository root)

Writes into tests/png/:
  NAME.png      the picture (most made with PIL; 16 bits, interlaced and
                many IDAT chunks with the encoder in tests/make_testpics.py)
  NAME_sN.rgba  what the png module must draw for it at 1/N: red, green,
                blue, alpha bytes, each N x N square of pixels averaged
                the way the module does it (sums rounded to the nearest,
                a square cut by the picture's edge averaged over the
                pixels it has)
  cases.txt     one line a test: file, the rectangle w h, max_pixels,
                then the s, width and height expected and the .rgba file
                (or "-"), or a status and the text said for a refusal

Every picture is checked here against PIL's own decoding before it is
written, so the expected pixels are PIL's (for 16 bits a channel, the
high byte of the values written).
"""
import io, os, random, struct, sys, zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(ROOT, 'tests'))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
from PIL import Image
import make_testpics as mt


def pil_png(img, **kw):
    b = io.BytesIO()
    img.save(b, 'PNG', **kw)
    return b.getvalue()


def pil_rgba(data):
    """PIL's decoding of a PNG of 8 bits a channel, as RGBA tuples."""
    im = Image.open(io.BytesIO(data))
    im.load()
    im = im.convert('RGBA')
    return [im.getpixel((x, y)) for y in range(im.size[1]) for x in range(im.size[0])], im.size


def shrink(px, w, h, s):
    ow, oh = -(-w // s), -(-h // s)
    out = bytearray()
    for by in range(oh):
        for bx in range(ow):
            ys = range(by * s, min(h, by * s + s))
            xs = range(bx * s, min(w, bx * s + s))
            n = len(ys) * len(xs)
            for c in range(4):
                t = sum(px[y * w + x][c] for y in ys for x in xs)
                out.append((t + n // 2) // n)
    return bytes(out), ow, oh


def split_idat(data, piece):
    """The same PNG with its IDAT data cut into pieces of `piece` bytes
    and an empty IDAT chunk in the middle."""
    pos, out, z = 8, data[:8], b''
    while pos < len(data):
        n, kind = struct.unpack('>I4s', data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + n]
        if kind == b'IDAT':
            z += body
        elif kind == b'IEND':
            parts = [z[i:i + piece] for i in range(0, len(z), piece)]
            parts.insert(len(parts) // 2, b'')
            out += b''.join(mt.chunk(b'IDAT', p) for p in parts)
            out += mt.chunk(b'IEND', b'')
        else:
            out += data[pos:pos + 12 + n]
        pos += 12 + n
    return out


def main():
    rnd = random.Random(7)
    cases, files = [], {}

    def case(name, data, px, w, h, rw, rh, maxpix, s, check_pil=True, ref_as=None):
        if check_pil:
            got, size = pil_rgba(data)
            assert size == (w, h) and got == px, name + ': PIL decodes it otherwise'
        files[name + '.png'] = data
        ref, ow, oh = shrink(px, w, h, s)
        rname = '%s_s%d.rgba' % (ref_as or name, s)
        files[rname] = ref
        cases.append('%s.png %d %d %d  %d %d %d %s' % (name, rw, rh, maxpix, s, ow, oh, rname))

    # noise: more than 64 KB of file (it does not compress)
    w, h = 200, 120
    px = [(rnd.randrange(256), rnd.randrange(256), rnd.randrange(256), 255) for _ in range(w * h)]
    im = Image.new('RGB', (w, h))
    im.putdata([p[:3] for p in px])
    noise = pil_png(im)
    assert len(noise) > 65536
    case('noise', noise, px, w, h, 100, 60, 307200, 2)
    # max_pixels 1000: 200 x 120 fits only at 1/5 (40 x 24)
    cases.append('noise.png 1000 1000 1000  5 40 24 %s' % 'noise_s5.rgba')
    files['noise_s5.rgba'] = shrink(px, w, h, 5)[0]
    # max_pixels 10: not even at 1/16
    cases.append('noise.png 1000 1000 10  -5 too big')

    # wider than 1024: drawn at 1/2
    w, h = 1100, 12
    px = [((x * 7) & 255, (y * 20 + x // 5) & 255, (x * x // 300) & 255, 255) for y in range(h) for x in range(w)]
    im = Image.new('RGB', (w, h))
    im.putdata([p[:3] for p in px])
    case('wide', pil_png(im, optimize=True), px, w, h, 2000, 100, 307200, 2)

    # RGBA, then the same file in 1/2 and 1/3
    w, h = 90, 60
    px = [((x * 3) & 255, (y * 4) & 255, (x * y) & 255, (x * 5 + y * 9) & 255) for y in range(h) for x in range(w)]
    im = Image.new('RGBA', (w, h))
    im.putdata(px)
    rgba = pil_png(im)
    case('rgba', rgba, px, w, h, 400, 300, 307200, 1)
    case('rgba', rgba, px, w, h, 45, 30, 307200, 2)
    case('rgba', rgba, px, w, h, 30, 20, 307200, 3)

    # many IDAT chunks (and an empty one): RGBA cut into 100-byte pieces
    case('idats', split_idat(rgba, 100), px, w, h, 400, 300, 307200, 1, ref_as='rgba')

    # 8-bit grey
    w, h = 64, 48
    g = [(x * 4 + y * 2) & 255 for y in range(h) for x in range(w)]
    im = Image.new('L', (w, h))
    im.putdata(g)
    case('grey', pil_png(im), [(v, v, v, 255) for v in g], w, h, 400, 300, 307200, 1)

    # 1-bit grey, 70 wide (the last byte of a line part used)
    w, h = 70, 20
    g = [255 if (x * y + x) % 7 < 3 else 0 for y in range(h) for x in range(w)]
    im = Image.new('1', (w, h))
    im.putdata(g)
    case('grey1', pil_png(im), [(v, v, v, 255) for v in g], w, h, 400, 300, 307200, 1)

    # 8-bit palette with transparency
    w, h = 64, 48
    pal = [((i * 7) & 255, (i * 3) & 255, 255 - i) for i in range(256)]
    idx = [(x * 5 + y * 3) & 255 for y in range(h) for x in range(w)]
    im = Image.new('P', (w, h))
    im.putpalette([c for p in pal for c in p])
    im.putdata(idx)
    alpha = bytes((i * 11) & 255 for i in range(256))
    case('pal', pil_png(im, transparency=alpha), [pal[i] + (alpha[i],) for i in idx], w, h, 400, 300, 307200, 1)

    # 16 bits a channel: grey (PIL), RGB and RGBA (the encoder); the high
    # byte is what is shown
    w, h = 40, 30
    g16 = [(x * 1500 + y * 700) & 65535 for y in range(h) for x in range(w)]
    im = Image.new('I;16', (w, h))
    im.putdata(g16)
    grey16 = pil_png(im)
    assert grey16[24] == 16 and grey16[25] == 0
    case('grey16', grey16, [(v >> 8, v >> 8, v >> 8, 255) for v in g16], w, h, 400, 300, 307200, 1, False)

    w, h = 37, 23
    p16 = [((x * 1771) & 65535, (y * 2900 + x) & 65535, (x * y * 97) & 65535, (x * 1000 + y * 900) & 65535)
           for y in range(h) for x in range(w)]
    lines = [b''.join(struct.pack('>HHH', *p16[y * w + x][:3]) for x in range(w)) for y in range(h)]
    hi = [tuple(v >> 8 for v in p[:3]) + (255,) for p in p16]
    case('rgb16', mt.encode(w, h, 2, 16, lines), hi, w, h, 400, 300, 307200, 1, False)
    lines = [b''.join(struct.pack('>HHHH', *p16[y * w + x]) for x in range(w)) for y in range(h)]
    hi = [tuple(v >> 8 for v in p) for p in p16]
    case('rgba16', mt.encode(w, h, 6, 16, lines), hi, w, h, 400, 300, 307200, 1, False)

    # interlaced (Adam7): RGB, whole and at 1/2; RGBA of 16 bits at 1/3
    w, h = 61, 47
    px = [((x * 9) & 255, (y * 11) & 255, (x * y * 3) & 255, 255) for y in range(h) for x in range(w)]
    lines = [b''.join(bytes(px[y * w + x][:3]) for x in range(w)) for y in range(h)]
    laced = mt.encode(w, h, 2, 8, lines, interlace=1)
    case('laced', laced, px, w, h, 400, 300, 307200, 1)
    case('laced', laced, px, w, h, 31, 24, 307200, 2)
    w, h = 29, 19
    lines = [b''.join(struct.pack('>HHHH', *p16[y * 37 + x]) for x in range(w)) for y in range(h)]
    hi = [tuple(v >> 8 for v in p16[y * 37 + x]) for y in range(h) for x in range(w)]
    case('laced16', mt.encode(w, h, 6, 16, lines, interlace=1), hi, w, h, 10, 7, 307200, 3, False)

    # refused: not a PNG
    files['notpng.png'] = b'This is not a picture at all, only some words.'
    cases.append('notpng.png 400 300 307200  -2 not a PNG file')

    for n, d in files.items():
        with open(os.path.join(HERE, n), 'wb') as f:
            f.write(d)
    with open(os.path.join(HERE, 'cases.txt'), 'w') as f:
        f.write('\n'.join(cases) + '\n')
    total = sum(len(d) for d in files.values())
    print('%d files, %d bytes; %d cases' % (len(files), total, len(cases)))


if __name__ == '__main__':
    main()
