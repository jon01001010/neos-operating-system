#!/usr/bin/env python3
"""Make the test photos of tests/test_jpeg.c (run once; the results are
committed, so make check needs no Python).

For each NAME.jpg there is NAME.rgb: what libjpeg decodes (through
ImageMagick, with its colour smoothing off, as the decoder does it), red,
green, blue bytes a pixel, row by row. For the large one the .rgb files
are that picture made smaller by averaging (8 x 8, and 2 x 2 cut to a
part), to compare with the decoder's 1/8 and 1/2 sizes.

THE RIGHT WAY UP: oN.jpg (N 1-8) is one picture, 40 x 24 and not the
same any way round, with EXIF orientation N as PIL writes it (big-endian,
MM); iiN.jpg the same with an EXIF made here in Intel order (II). oN.rgb
is that picture as it should be shown: libjpeg's decode turned by PIL's
ImageOps.exif_transpose. bad1.jpg and bad2.jpg have broken EXIF (the list
of tags placed past the segment's end; the orientation cut off by the
segment's end, the next bytes looking like a 6): shown as stored (o1.rgb).

usage: python3 tests/jpeg/make_jpegs.py   (from the repository's top)
       python3 tests/jpeg/make_jpegs.py turns   (only the EXIF ones)
"""
import os, struct, subprocess, sys
import numpy as np
from PIL import Image, ImageOps

HERE = os.path.dirname(os.path.abspath(__file__))


def scene(w, h, seed=1):
    """Something like a photo: soft colour gradients, a few shapes with
    sharp edges, and a little noise."""
    rng = np.random.default_rng(seed)
    y, x = np.mgrid[0:h, 0:w].astype(np.float64)
    r = 128 + 100 * np.sin(x / w * 3.1 + 0.3) * np.cos(y / h * 2.0)
    g = 120 + 90 * np.cos(x / w * 2.0 - y / h * 1.5)
    b = 110 + 100 * np.sin((x + y) / (w + h) * 4.0)
    img = np.stack([r, g, b], -1)
    for _ in range(6):
        cx, cy = rng.uniform(0, w), rng.uniform(0, h)
        rad = rng.uniform(0.05, 0.25) * min(w, h)
        col = rng.uniform(0, 255, 3)
        m = (x - cx) ** 2 + (y - cy) ** 2 < rad * rad
        img[m] = img[m] * 0.3 + col * 0.7
    for _ in range(3):
        x0, y0 = rng.uniform(0, w), rng.uniform(0, h)
        m = (x > x0) & (x < x0 + w / 6) & (y > y0) & (y < y0 + h / 8)
        img[m] = rng.uniform(0, 255, 3)
    img += rng.normal(0, 4, img.shape)
    return Image.fromarray(np.clip(img, 0, 255).astype(np.uint8), 'RGB')


def save(name, im, **kw):
    path = os.path.join(HERE, name + '.jpg')
    im.save(path, 'JPEG', **kw)
    return path


def decoded(path):
    """libjpeg's picture (through ImageMagick), its colour samples not
    smoothed (fancy upsampling off), as the decoder here does it"""
    raw = subprocess.run(['convert', '-define', 'jpeg:fancy-upsampling=off', path,
                          '-depth', '8', 'rgb:-'], check=True, capture_output=True).stdout
    w, h = Image.open(path).size
    return np.frombuffer(raw, np.uint8).reshape(h, w, 3)


def ref(name, path):
    a = decoded(path)
    open(os.path.join(HERE, name + '.rgb'), 'wb').write(a.tobytes())
    return a


def box(a, s):
    h, w = a.shape[0] // s * s, a.shape[1] // s * s
    a = a[:h, :w].astype(np.float64).reshape(h // s, s, w // s, s, 3).mean(axis=(1, 3))
    return np.rint(a).astype(np.uint8)


def app1(order, n, ifd=8, cut=0):
    """an EXIF APP1 segment by hand: the TIFF header in byte order `order`
    (b'II' or b'MM'), its first list at `ifd` with two tags (Make, then
    Orientation n); `cut` bytes taken off the end"""
    e = '<' if order == b'II' else '>'
    tiff = order + struct.pack(e + 'HI', 42, ifd)
    tiff += struct.pack(e + 'H', 2)
    tiff += struct.pack(e + 'HHI', 0x010f, 2, 4) + b'NEo\0'
    tiff += struct.pack(e + 'HHIHH', 0x0112, 3, 1, n, 0)
    tiff += struct.pack(e + 'I', 0)
    body = b'Exif\0\0' + tiff
    if cut:
        body = body[:-cut]
    return b'\xff\xe1' + struct.pack('>H', len(body) + 2) + body


def with_app1(name, plain, seg):
    """the JPEG `plain` (no EXIF) with segment `seg` just after its start"""
    data = open(plain, 'rb').read()
    path = os.path.join(HERE, name + '.jpg')
    open(path, 'wb').write(data[:2] + seg + data[2:])
    return path


def turns():
    pic = scene(40, 24, 9)
    plain = save('turn_plain', pic, quality=85, subsampling=2)
    stored = decoded(plain)
    for n in range(1, 9):
        ex = Image.Exif()
        ex[0x0112] = n
        p = save('o%d' % n, pic, quality=85, subsampling=2, exif=ex)
        assert b'Exif\0\0MM' in open(p, 'rb').read()[:40]
        a = decoded(p)
        assert (a == stored).all()
        im = Image.fromarray(a)
        im.info['exif'] = ex.tobytes()
        t = np.asarray(ImageOps.exif_transpose(im).convert('RGB'))
        open(os.path.join(HERE, 'o%d.rgb' % n), 'wb').write(t.tobytes())
        with_app1('ii%d' % n, plain, app1(b'II', n))
    # the list past the end; the orientation cut off, then a segment whose
    # first bytes would read as 6 (FF FE 00 06: a comment of 4 bytes)
    with_app1('bad1', plain, app1(b'II', 6, ifd=0xfffffff0))
    with_app1('bad2', plain, app1(b'MM', 3, cut=10) + b'\xff\xfe\x00\x06ab')
    os.remove(plain)


def main():
    pic = scene(64, 48)
    # with EXIF (APP1) and a comment (COM) to pass over
    ex = Image.Exif()
    ex[0x010e] = 'a test photo ' * 40
    ref('s420', save('s420', pic, quality=75, subsampling=2, exif=ex, comment=b'NEos'))
    ref('s422', save('s422', pic, quality=75, subsampling=1))
    ref('s444', save('s444', pic, quality=75, subsampling=0))
    ref('grey', save('grey', pic.convert('L'), quality=75))
    ref('q50', save('q50', scene(64, 48, 2), quality=50, subsampling=2))
    ref('q95', save('q95', scene(64, 48, 3), quality=95, subsampling=2))
    ref('odd37', save('odd37', scene(37, 23, 4), quality=80, subsampling=2))
    ref('odd61', save('odd61', scene(61, 45, 5), quality=80, subsampling=1))
    ref('restart', save('restart', scene(80, 56, 6), quality=75, subsampling=2,
                        restart_marker_blocks=3))
    # 4:4:0 (Cb, Cr half as tall): PIL cannot write it, ImageMagick can
    src = os.path.join(HERE, 's440.png')
    scene(48, 40, 7).save(src)
    out = os.path.join(HERE, 's440.jpg')
    subprocess.run(['convert', src, '-quality', '80', '-sampling-factor', '1x2,1x1,1x1', out], check=True)
    os.remove(src)
    ref('s440', out)
    # a progressive one, which must be refused
    save('prog', pic, quality=75, progressive=True)
    # the large one: 1600 x 1200, compared at 1/8 (all of it) and 1/2 (a part)
    p = save('big', scene(1600, 1200, 8), quality=70, subsampling=2)
    a = decoded(p)
    open(os.path.join(HERE, 'big_s8.rgb'), 'wb').write(box(a, 8).tobytes())
    # 1/2 size, x 320..447, y 240..335 of it
    open(os.path.join(HERE, 'big_s2part.rgb'), 'wb').write(box(a, 2)[240:336, 320:448].tobytes())
    turns()


if __name__ == '__main__':
    if sys.argv[1:] == ['turns']:
        turns()
    else:
        main()
