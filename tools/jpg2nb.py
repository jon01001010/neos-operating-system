#!/usr/bin/env python3
"""Turn a JPEG file (a photo) into a NEos picture module.

usage: jpg2nb.py NAME file.jpg [-o out.nb] [--description TEXT]

A photo is a module like any other, as a PNG picture is (tools/png2nb.py):
a text file with a Cas9 header and a Cas10 footer. Its header says
`format: jpeg` and `decoder: jpeg`, it has no code, and the bytes of the
JPEG file are its data block `image`, written as hexadecimal text, 32
bytes a line. The `jpeg` module (modules/shell/jpeg.nb) decodes and
draws it, made smaller to fit the window (1/2, 1/4 or 1/8). The block may
be as large as the photo: a large block stays in the file on the card
and is read a piece at a time. Put the result in the card's MODULES
folder.

NAME is the module's name: letters, digits and underscores. Without -o
the file is written as NAME.nb in the current directory.

The tool refuses a file the decoder cannot show: progressive JPEG (save
it as baseline, "progressive" off), arithmetic coding, 12 bits, CMYK.
"""
import argparse, os, re, struct, sys

LINE_BYTES = 32


def inspect(data):
    """Return (width, height, components, sampling text) or raise ValueError."""
    if data[:2] != b'\xff\xd8':
        raise ValueError('not a JPEG file')
    pos = 2
    while pos + 4 <= len(data):
        if data[pos] != 0xFF:
            pos += 1
            continue
        m = data[pos + 1]
        if m == 0xFF:
            pos += 1
            continue
        if m in (0x00, 0x01, 0xD8) or 0xD0 <= m <= 0xD7:
            pos += 2
            continue
        length = struct.unpack('>H', data[pos + 2:pos + 4])[0]
        if m in (0xC2, 0xC6, 0xCA, 0xCE):
            raise ValueError('progressive JPEG is not supported yet; save it as baseline')
        if 0xC0 <= m <= 0xCF and m not in (0xC4, 0xC8, 0xCC):
            if m not in (0xC0, 0xC1):
                raise ValueError('this kind of JPEG (SOF%d) is not supported' % (m - 0xC0))
            p, h, w, n = struct.unpack('>BHHB', data[pos + 4:pos + 10])
            if p != 8:
                raise ValueError('%d bits per sample is not supported' % p)
            if n not in (1, 3):
                raise ValueError('%d colour components (CMYK?) is not supported' % n)
            if h == 0:
                raise ValueError('the height is given after the data (DNL): not supported')
            samp = []
            for i in range(n):
                hv = data[pos + 11 + 3 * i]
                if n == 3 and not (1 <= hv >> 4 <= 2 and 1 <= hv & 15 <= 2):
                    raise ValueError('sampling %dx%d is not supported' % (hv >> 4, hv & 15))
                samp.append('%dx%d' % (hv >> 4, hv & 15))
            return w, h, n, ','.join(samp)
        if m == 0xDA:
            break
        pos += 2 + length
    raise ValueError('no frame header (SOF) found')


def module_text(name, data, description=None):
    w, h, n, samp = inspect(data)
    if description is None:
        description = 'a %dx%d photo' % (w, h)
    # the window: the photo at the largest of 1, 1/2, 1/4, 1/8 that fits 616 x 432
    s = 1
    while s < 8 and ((w + s - 1) // s > 616 or (h + s - 1) // s > 432):
        s *= 2
    sw, sh = (w + s - 1) // s, (h + s - 1) // s
    out = [
        '// cas9: 1',
        '// name: ' + name,
        '// version: 1',
        '// category: picture',
        '// description: ' + description,
        '// format: jpeg',
        '// decoder: jpeg',
        '// memory: 1',
        '// init:',
        '// public:',
        '// host:',
        '//',
        '// A photo. This file has no code: the data block `image` is a JPEG',
        '// file (%dx%d, %s, sampling %s, %d bytes) written as hexadecimal'
        % (w, h, 'grey' if n == 1 else 'colour', samp, len(data)),
        '// text, and the header names the module that decodes and draws it.',
        '// Made by tools/jpg2nb.py.',
        '',
        '// data image',
    ]
    out += ['//| ' + data[i:i + LINE_BYTES].hex() for i in range(0, len(data), LINE_BYTES)]
    out += [
        '// end image',
        '',
        '// cas10: 1',
        '// data: image',
        '// w: %d' % min(max(sw + 24, 160), 640),
        '// h: %d' % min(max(sh + 48, 120), 480),
    ]
    return '\n'.join(out) + '\n'


def main():
    ap = argparse.ArgumentParser(description='Turn a JPEG file into a NEos picture module.')
    ap.add_argument('name')
    ap.add_argument('jpg')
    ap.add_argument('-o', '--out')
    ap.add_argument('--description')
    a = ap.parse_args()
    if not re.fullmatch(r'[a-z][a-z0-9_]{0,22}', a.name):
        sys.exit('jpg2nb: the name must be lower-case letters, digits and _, at most 23 long')
    with open(a.jpg, 'rb') as f:
        data = f.read()
    try:
        text = module_text(a.name, data, a.description)
    except ValueError as e:
        sys.exit('jpg2nb: %s: %s' % (a.jpg, e))
    out = a.out or a.name + '.nb'
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import cas10_align          # the full footer, as every module file has
    with open(out, 'w', newline='\n') as f:
        f.write(cas10_align.align_text(text))
    print('%s: module %s, %d bytes of JPEG' % (out, a.name, len(data)))


if __name__ == '__main__':
    main()
