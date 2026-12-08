#!/usr/bin/env python3
"""Turn a PNG file into a NEos picture module.

usage: png2nb.py NAME file.png [-o out.nb] [--scale N] [--description TEXT]

A picture is a module like any other: a text file with a Cas9 header and
a Cas10 footer. Its header says `format: png` and `decoder: png`, it has
no code, and the bytes of the PNG file are its one data block `image`,
of any size, written as hexadecimal text, 64 digits a line (as wrap.nb
writes it when a .png is dropped on the desktop). The `png` module
(modules/shell/png.nb) reads it a piece at a time, decodes and draws it,
made smaller to fit when it is large. Put the result in the card's
MODULES folder (in the repository: modules/demo/ or modules/shell/).

NAME is the module's name: letters, digits and underscores. Without -o
the file is written as NAME.nb in the current directory. --scale is how
many screen pixels one picture pixel takes; 0 (the default) lets the
decoder choose the largest whole number that fits the window.

The tool refuses a file the decoder cannot show: not a PNG, an unknown
kind, more than 16384 wide or 65536 tall (see inspect below).
"""
import argparse, os, re, struct, sys

LINE_BYTES = 32            # bytes of the PNG per line of text (64 digits)
WIDTH_MAX = 16384          # the png module's limits: it makes a picture
HEIGHT_MAX = 65536         # at most 16 times smaller to fit 1024 wide


def inspect(data):
    """Return (width, height, depth, colour type) or raise ValueError."""
    if data[:8] != b'\x89PNG\r\n\x1a\n':
        raise ValueError('not a PNG file')
    pos, head, idat = 8, None, 0
    while pos + 12 <= len(data):
        length, kind = struct.unpack('>I4s', data[pos:pos + 8])
        if kind == b'IHDR':
            head = struct.unpack('>IIBBBBB', data[pos + 8:pos + 21])
        elif kind == b'IDAT':
            idat += length
        elif kind == b'IEND':
            break
        pos += 12 + length
    if head is None:
        raise ValueError('no IHDR chunk')
    w, h, depth, ctype, comp, filt, lace = head
    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}.get(ctype)
    if channels is None or comp or filt:
        raise ValueError('unknown colour type or method')
    if lace > 1:
        raise ValueError('unknown interlace method')
    if not (depth in (8, 16) or (ctype in (0, 3) and depth in (1, 2, 4))) or (ctype == 3 and depth == 16):
        raise ValueError('%d bits with colour type %d is not a PNG kind' % (depth, ctype))
    if w < 1 or h < 1 or w > WIDTH_MAX or h > HEIGHT_MAX:
        raise ValueError('%dx%d is too large: at most %d wide and %d tall'
                         % (w, h, WIDTH_MAX, HEIGHT_MAX))
    if not idat:
        raise ValueError('no IDAT chunk')
    return w, h, depth, ctype


def module_text(name, data, scale=0, description=None):
    w, h, depth, ctype = inspect(data)
    lines = [data[i:i + LINE_BYTES].hex() for i in range(0, len(data), LINE_BYTES)]
    kind = {0: 'grey', 2: 'RGB', 3: 'palette', 4: 'grey + alpha', 6: 'RGBA'}[ctype]
    if description is None:
        description = 'a %dx%d picture' % (w, h)
    # a window that shows a small picture enlarged
    s = scale if scale > 0 else max(1, 192 // max(w, h))
    out = [
        '// cas9: 1',
        '// name: ' + name,
        '// version: 1',
        '// category: picture',
        '// description: ' + description,
        '// format: png',
        '// decoder: png',
        '// memory: 1',
        '// init:',
        '// public:',
        '// host:',
        '//',
        '// A picture. This file has no code: the data block `image` is a PNG',
        '// file (%dx%d, %s, %d bits, %d bytes) written as hexadecimal text, and'
        % (w, h, kind, depth, len(data)),
        '// the header names the module that decodes and draws it. Made by',
        '// tools/png2nb.py.',
        '',
    ]
    out += ['// data image'] + ['//| ' + l for l in lines] + ['// end image', '']
    out += [
        '// cas10: 1',
        '// data: image',
        '// scale: %d' % scale,
        '// w: %d' % min(max(w * s + 24, 160), 640),
        '// h: %d' % min(max(h * s + 48, 120), 420),
    ]
    return '\n'.join(out) + '\n'


def main():
    ap = argparse.ArgumentParser(description='Turn a PNG file into a NEos picture module.')
    ap.add_argument('name')
    ap.add_argument('png')
    ap.add_argument('-o', '--out')
    ap.add_argument('--scale', type=int, default=0)
    ap.add_argument('--description')
    a = ap.parse_args()
    if not re.fullmatch(r'[a-z][a-z0-9_]{0,22}', a.name):
        sys.exit('png2nb: the name must be lower-case letters, digits and _, at most 23 long')
    with open(a.png, 'rb') as f:
        data = f.read()
    try:
        text = module_text(a.name, data, a.scale, a.description)
    except ValueError as e:
        sys.exit('png2nb: %s: %s' % (a.png, e))
    out = a.out or a.name + '.nb'
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import cas10_align          # the full footer, as every module file has
    with open(out, 'w', newline='\n') as f:
        f.write(cas10_align.align_text(text))
    print('%s: module %s, %d bytes of PNG' % (out, a.name, len(data)))


if __name__ == '__main__':
    main()
