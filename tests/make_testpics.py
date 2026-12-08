#!/usr/bin/env python3
"""Make the test pictures for the PNG decoder.

usage: make_testpics.py [--png DIR]

Writes, from the repository root:

  modules/demo/testpic.nb    64x48 RGB: gradient and shapes, every line
                             filter in turn
  modules/demo/tinypic.nb    the 32x32 "N" picture (a fixed PNG file)
  modules/tests/pic_*.nb     small pictures, one for each kind of PNG the
                             decoder understands, and some it must refuse

Each modules/tests picture also carries a data block `expect`: the
pixels it must decode to, as hex red, green, blue, alpha, written here
straight from the picture's definition and not by decoding. The host
test tests/test_png.c decodes every picture with the NB modules and
compares. For the two demo pictures it compares a checksum of the pixels,
which this script prints (see EXPECT in test_png.c).

The PNG files are written by the small encoder below, so the kind of
picture, the line filters, the number of IDAT chunks and the kind of
DEFLATE block are all chosen here. With --png the PNG files are also
saved in DIR.
"""
import os, struct, sys, zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import png2nb
import cas10_align


# ── a PNG encoder with everything chosen by the caller ──────────────
def paeth(a, b, c):
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    return a if pa <= pb and pa <= pc else (b if pb <= pc else c)


def filter_line(kind, line, prev, bpp):
    out = bytearray()
    for i, v in enumerate(line):
        a = line[i - bpp] if i >= bpp else 0
        b = prev[i]
        c = prev[i - bpp] if i >= bpp else 0
        pred = (0, a, b, (a + b) // 2, paeth(a, b, c))[kind]
        out.append((v - pred) & 255)
    return bytes(out)


def chunk(kind, data):
    return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))


# the seven passes of an interlaced picture: first column, first row, steps
ADAM7 = ((0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4), (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2))


def encode(w, h, ctype, depth, lines, filters=(0, 1, 2, 3, 4), idats=1, level=9,
           strategy=zlib.Z_DEFAULT_STRATEGY, palette=None, trns=None, interlace=0):
    """lines: h byte strings, the packed samples of each line."""
    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[ctype]
    bpp = max(1, channels * depth // 8)
    raw = bytearray()
    if interlace:
        # Adam7: seven smaller pictures, each its own lines (8 bits or more)
        assert depth >= 8
        passes = []
        for x0, y0, dx, dy in ADAM7:
            sub = [b''.join(line[x * bpp:x * bpp + bpp] for x in range(x0, w, dx))
                   for line in lines[y0::dy]]
            if sub and sub[0]:
                passes.append(sub)
    else:
        passes = [lines]
    for sub in passes:
        prev = bytes(len(sub[0]))
        for y, line in enumerate(sub):
            f = filters[y % len(filters)]
            raw.append(f)
            raw += filter_line(f, line, prev, bpp)
            prev = line
    c = zlib.compressobj(level, zlib.DEFLATED, 15, 9, strategy)
    z = c.compress(bytes(raw)) + c.flush()
    out = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, depth, ctype, 0, 0, interlace))
    if palette:
        out += chunk(b'PLTE', b''.join(bytes(p) for p in palette))
    if trns is not None:
        out += chunk(b'tRNS', bytes(trns))
    step = -(-len(z) // idats)
    for i in range(0, len(z), step):
        out += chunk(b'IDAT', z[i:i + step])
    return out + chunk(b'IEND', b'')


def pack_bits(values, depth):
    """Pack samples of `depth` bits, the first in the highest bits."""
    out, acc, n = bytearray(), 0, 0
    for v in values:
        acc = (acc << depth) | v
        n += depth
        if n == 8:
            out.append(acc)
            acc = n = 0
    if n:
        out.append(acc << (8 - n))
    return bytes(out)


# ── the pictures ────────────────────────────────────────────────────
def testpic_pixel(x, y):
    """64x48: a gradient with shapes on it, so that a wrong line filter
    or a shifted byte is plain to see."""
    r, g, b = x * 4, y * 5, 255 - x * 2 - y
    if 8 <= x < 24 and 28 <= y < 44:                       # checkerboard
        r = g = b = 255 if ((x // 4) + (y // 4)) % 2 else 0
    if 36 <= x < 56 and 28 <= y < 44:                      # blue square, green cross
        r, g, b = 30, 60, 220
        if x in (45, 46) or y in (35, 36):
            r, g, b = 40, 230, 60
    if (x - 46) ** 2 + (y - 14) ** 2 <= 81:                # yellow disc
        r, g, b = 250, 220, 0
    if 4 <= x < 28 and 4 <= y < 20 and (x in (4, 27) or y in (4, 19)):   # white frame
        r = g = b = 255
    if 4 <= x < 28 and x - 4 == y - 24:                    # red diagonal
        r, g, b = 255, 0, 0
    return r, g, b, 255


def small_pixel(x, y):
    """Colours for the small pictures."""
    return (x * 12) & 255, (y * 15) & 255, (x * 7 + y * 31) & 255, 255


def fnv(pixels):
    hval = 2166136261
    for p in pixels:
        for v in p:
            hval = ((hval ^ v) * 16777619) & 0xffffffff
    return hval


def write(path, text):
    # the full Cas10 footer, as every module file has (tools/cas10_align.py)
    with open(os.path.join(ROOT, path), 'w', newline='\n') as f:
        f.write(cas10_align.align_text(text))


def with_expect(text, pixels):
    """Add the data block `expect` to a picture module's text."""
    hexs = ''.join('%02x%02x%02x%02x' % p for p in pixels)
    block = ['// data expect'] + ['//| ' + hexs[i:i + 64] for i in range(0, len(hexs), 64)] + ['// end expect', '']
    text = text.replace('// cas10: 1\n// data: image\n', '\n'.join(block) + '\n// cas10: 1\n// data: image expect\n')
    return text.replace('// icon_show: 1\n', '')


def main():
    pngdir = sys.argv[2] if len(sys.argv) > 2 and sys.argv[1] == '--png' else None
    made = {}

    # the demo pictures
    w, h = 64, 48
    px = [testpic_pixel(x, y) for y in range(h) for x in range(w)]
    lines = [b''.join(bytes(px[y * w + x][:3]) for x in range(w)) for y in range(h)]
    made['testpic'] = encode(w, h, 2, 8, lines)
    write('modules/demo/testpic.nb', png2nb.module_text(
        'testpic', made['testpic'], 0, 'a 64x48 test picture: gradient, shapes, every PNG line filter'))
    print('testpic  %dx%d  fnv %u' % (w, h, fnv(px)))

    tiny = bytes.fromhex(
        '89504e470d0a1a0a0000000d4948445200000020000000200802000000fc18ed'
        'a30000009749444154789cedd6c10d80200c0550319ef1eed1511cdc51dcc10d'
        'bc1203f4ff5f89d1d01b09f002252d21c665681963d3dd7f014ce9e0dcd6eca4'
        '793feabbdc16a6f3a113946024d02b920d22079ac12559306a4036b7ac619cc0'
        '6fd857e434a01c780c34c9b241bc22cde09ea960d0c5ceac4b5e8035c4728d1b'
        '7a3f000d57c3410c6f47338d075a66ddf87ed3ef8019a1ff4d5f072ea9522cae'
        '0129a70c0000000049454e44ae426082')
    made['tinypic'] = tiny
    write('modules/demo/tinypic.nb', png2nb.module_text(
        'tinypic', tiny, 0, 'a 32x32 picture: a red letter N on dark blue'))
    # its pixels, decoded here only to print the checksum
    raw = zlib.decompress(tiny[tiny.index(b'IDAT') + 4:tiny.index(b'IEND') - 8])
    tp, prev = [], bytes(96)
    for y in range(32):
        f, line = raw[y * 97], bytearray(raw[y * 97 + 1:y * 97 + 97])
        for i in range(96):
            a = line[i - 3] if i >= 3 else 0
            c = prev[i - 3] if i >= 3 else 0
            line[i] = (line[i] + (0, a, prev[i], (a + prev[i]) // 2, paeth(a, prev[i], c))[f]) & 255
        tp += [(line[i], line[i + 1], line[i + 2], 255) for i in range(0, 96, 3)]
        prev = bytes(line)
    print('tinypic  32x32  fnv %u' % fnv(tp))

    # one small picture for each kind of PNG
    w, h = 20, 14
    base = [small_pixel(x, y) for y in range(h) for x in range(w)]
    rows = lambda f: [b''.join(f(x, y) for x in range(w)) for y in range(h)]
    tests = []

    tests.append(('pic_rgb', 'RGB, fixed Huffman codes', base,
                  encode(w, h, 2, 8, rows(lambda x, y: bytes(base[y * w + x][:3])), strategy=zlib.Z_FIXED)))

    tests.append(('pic_stored', 'RGB in stored DEFLATE blocks', base,
                  encode(w, h, 2, 8, rows(lambda x, y: bytes(base[y * w + x][:3])), level=0)))

    px = [(r, g, b, (x * 29 + y * 17) & 255) for (r, g, b, _), (x, y) in
          zip(base, ((x, y) for y in range(h) for x in range(w)))]
    tests.append(('pic_rgba', 'RGBA in three IDAT chunks', px,
                  encode(w, h, 6, 8, rows(lambda x, y: bytes(px[y * w + x])), idats=3)))

    px = [(r, r, r, 255) for r, _, _, _ in base]
    tests.append(('pic_grey', '8-bit grey', px,
                  encode(w, h, 0, 8, rows(lambda x, y: bytes(px[y * w + x][:1])))))

    px = [(g, g, g, b) for _, g, b, _ in base]
    tests.append(('pic_greya', 'grey + alpha', px,
                  encode(w, h, 4, 8, rows(lambda x, y: bytes((px[y * w + x][0], px[y * w + x][3]))))))

    # grey, 2 bits, with the tRNS chunk naming level 1 as transparent
    idx = [(x + y * 3) % 4 for y in range(h) for x in range(w)]
    px = [(v * 85, v * 85, v * 85, 0 if v == 1 else 255) for v in idx]
    tests.append(('pic_grey2', '2-bit grey, one level transparent', px,
                  encode(w, h, 0, 2, [pack_bits(idx[y * w:y * w + w], 2) for y in range(h)], trns=(0, 1))))

    pal = [((i * 17) & 255, 255 - i * 17, (i * 53) & 255) for i in range(16)]
    alpha = [0, 60, 120, 180]
    idx = [((x >> 1) + (y >> 1) * 3) % 16 for y in range(h) for x in range(w)]
    px = [pal[i] + (alpha[i] if i < 4 else 255,) for i in idx]
    tests.append(('pic_pal4', '4-bit palette with transparency', px,
                  encode(w, h, 3, 4, [pack_bits(idx[y * w:y * w + w], 4) for y in range(h)],
                         palette=pal, trns=alpha)))

    pal = [(20, 20, 60), (240, 230, 120)]
    w1, h1 = 19, 9                                         # the last byte of a line is part used
    idx = [1 if (x * y) % 3 == 0 else 0 for y in range(h1) for x in range(w1)]
    px = [pal[i] + (255,) for i in idx]
    tests.append(('pic_pal1', '1-bit palette, 19 wide', px,
                  encode(w1, h1, 3, 1, [pack_bits(idx[y * w1:y * w1 + w1], 1) for y in range(h1)], palette=pal),
                  w1, h1))

    pal = [((i * 7) & 255, (i * 3) & 255, 255 - i) for i in range(256)]
    idx = [(x * 13 + y * 11) & 255 for y in range(h) for x in range(w)]
    px = [pal[i] + (255,) for i in idx]
    tests.append(('pic_pal8', '8-bit palette', px,
                  encode(w, h, 3, 8, rows(lambda x, y: bytes([idx[y * w + x]])), palette=pal)))

    # RGB with the tRNS chunk naming one colour as transparent
    key = base[5 * w + 7][:3]
    px = [p[:3] + (0 if p[:3] == key else 255,) for p in base]
    tests.append(('pic_rgbkey', 'RGB, one colour transparent', px,
                  encode(w, h, 2, 8, rows(lambda x, y: bytes(base[y * w + x][:3])),
                         trns=(0, key[0], 0, key[1], 0, key[2]))))

    # 16 bits a channel (the high byte is shown), and interlaced
    lines16 = rows(lambda x, y: b''.join(struct.pack('>H', v * 256 + (x * 13 & 255)) for v in base[y * w + x][:3]))
    tests.append(('pic_deep', 'RGB, 16 bits per channel', base, encode(w, h, 2, 16, lines16)))
    tests.append(('pic_laced', 'RGB, interlaced (Adam7)', base,
                  encode(w, h, 2, 8, rows(lambda x, y: bytes(base[y * w + x][:3])), interlace=1)))

    for t in tests:
        name, what, pixels, data = t[:4]
        tw, th = (t[4], t[5]) if len(t) > 4 else (w, h)
        assert len(pixels) == tw * th
        made[name] = data
        text = png2nb.module_text(name, data, 0, 'test picture: ' + what)
        write('modules/tests/%s.nb' % name, with_expect(text, pixels))
        print('%-10s %dx%d  %d bytes' % (name, tw, th, len(data)))

    # pictures the decoder must refuse without stopping: png2nb would not
    # make these, so their text is put together here
    def refused(name, what, data, status):
        text = png2nb.module_text(name, made['pic_rgb'], 0, 'test picture: ' + what)
        start, end = text.index('// data image\n'), text.index('// end image')
        lines = ['//| ' + data[i:i + 32].hex() for i in range(0, len(data), 32)]
        text = text[:start] + '// data image\n' + '\n'.join(lines) + '\n' + text[end:]
        text = text.rstrip('\n') + '\n// expect_status: %d\n' % status
        write('modules/tests/%s.nb' % name, text)
        print('%-10s must give status %d' % (name, status))

    good = made['pic_rgb']
    refused('pic_notpng', 'not a PNG file', b'This is not a picture.', -2)
    refused('pic_cut', 'a PNG file cut short', good[:len(good) - 40], -3)
    damaged = bytearray(good)
    damaged[good.index(b'IDAT') + 12] ^= 0x55
    refused('pic_damaged', 'a PNG file with a changed byte in its data', bytes(damaged), -6)

    if pngdir:
        os.makedirs(pngdir, exist_ok=True)
        for name, data in made.items():
            with open(os.path.join(pngdir, name + '.png'), 'wb') as f:
                f.write(data)


if __name__ == '__main__':
    main()
