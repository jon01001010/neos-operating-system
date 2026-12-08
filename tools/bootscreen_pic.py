#!/usr/bin/env python3
"""bootscreen_pic.py: put the person's boot frames into bootscreen.nb.

The person drew the boot screen as 30 frames (neos_boot_00.png ..
neos_boot_29.png, 410x502, the watch's screen; kept out of the repo,
they are the source). Each frame is one picture blended toward the
background:

    frame_i = bg + a_i * (peak - bg)

This tool checks that (per pixel, every frame), finds a_i, compares it
with the curve the module's footer carries (`fade`, thousandths), and
writes the one full-brightness picture into the module:

  - cropped to the smallest box CENTRED on the screen that holds every
    pixel not the background, so a centred box on any screen puts the
    picture where the person put it (on 410x502: exactly there);
  - as a PNG in block `image` (hex, 64 digits a line, as png2nb and
    wrap.nb write pictures), so the boot picture is an ordinary
    picture module and png.nb draws it (png_paint_blend);
  - footer key screen_bg.

usage: bootscreen_pic.py FRAME_DIR [MODULE]   (MODULE: modules/shell/bootscreen.nb)
       bootscreen_pic.py --check FRAME_DIR    (only the fade check)
Needs Pillow and numpy. Run tools/cas10_align.py on the module after.
"""
import os
import re
import sys

import numpy as np
from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def load(frame_dir):
    names = sorted(f for f in os.listdir(frame_dir) if re.match(r'neos_boot_\d+\.png$', f))
    if not names:
        sys.exit('no neos_boot_NN.png in ' + frame_dir)
    return [np.asarray(Image.open(os.path.join(frame_dir, n)).convert('RGB')).astype(np.int32)
            for n in names]


def footer_fade(module):
    """The module's `fade` key: alphas in thousandths, frame 0 first."""
    try:
        text = open(module).read()
    except OSError:
        return None
    m = None
    for m in re.finditer(r'(?m)^// fade:(.*)$', text):
        pass
    return [int(v) for v in m.group(1).split()] if m else None


def check(frames, fade):
    """Find a_i for each frame and compare with the curve. Returns
    (bg, peak) and prints the table."""
    bg = frames[0][0, 0].copy()
    if not (frames[0] == bg).all():
        print('frame 0 is not one colour')
    # the brightest frame: furthest from the background
    dist = [int(np.abs(f - bg).sum()) for f in frames]
    peak = frames[int(np.argmax(dist))]
    D = (peak - bg).astype(np.float64)
    worst = 0
    print('frame  a (least squares)  curve   pixels off  most off')
    for i, f in enumerate(frames):
        y = (f - bg).astype(np.float64)
        a = float((D * y).sum() / max((D * D).sum(), 1))
        curve = None
        if fade:
            # fade in over frames 0..n, mirror out over the last n frames
            n = len(fade) - 1
            curve = fade[min(i, n)] if i <= n else (fade[min(len(frames) - i, n)] if len(frames) - i <= n else 1000)
        use = curve / 1000 if curve is not None else a
        r = np.round(bg + use * D).astype(np.int32)    # half to even, as the C
        off = int((r != f).any(axis=2).sum())
        most = int(np.abs(r - f).max())
        worst = max(worst, most)
        print(f'{i:5d}  {a:17.4f}  {"" if curve is None else curve:>6}  {off:10d}  {most:8d}')
    print(f'background {tuple(int(v) for v in bg)}; every frame within {worst} of '
          f'bg + a*(peak - bg) with the footer curve' if fade else '')
    return bg, peak


def crop_centred(peak, bg):
    H, W, _ = peak.shape
    ink = (peak != bg).any(axis=2)
    ys, xs = np.nonzero(ink)
    mx = min(xs.min(), W - 1 - xs.max())
    my = min(ys.min(), H - 1 - ys.max())
    return peak[my:H - my, mx:W - mx], mx, my


def png_bytes(pic):
    import io
    b = io.BytesIO()
    Image.fromarray(pic.astype(np.uint8), 'RGB').save(b, 'PNG', optimize=True)
    return b.getvalue()


def set_key(text, key, value):
    pat = re.compile(r'(?m)^// %s:.*$' % re.escape(key))
    line = f'// {key}: {value}'
    if pat.search(text):
        return pat.sub(line, text)
    return text.rstrip('\n') + '\n' + line + '\n'


def main():
    args = sys.argv[1:]
    only_check = args and args[0] == '--check'
    if only_check:
        args = args[1:]
    if not args:
        sys.exit(__doc__)
    module = args[1] if len(args) > 1 else os.path.join(ROOT, 'modules', 'shell', 'bootscreen.nb')
    frames = load(args[0])
    bg, peak = check(frames, footer_fade(module))
    if only_check:
        return
    pic, mx, my = crop_centred(peak, bg)
    h, w, _ = pic.shape
    data = png_bytes(pic)
    hexs = data.hex()
    lines = ''.join('//| ' + hexs[i:i + 64] + '\n' for i in range(0, len(hexs), 64))
    block = '// data image\n' + lines + '// end image\n'
    text = open(module).read()
    if '// data image\n' in text:
        text = re.sub(r'(?s)// data image\n.*?// end image\n', lambda _m: block, text)
    else:
        at = text.rfind('\n// cas10:')
        text = text[:at + 1] + '\n' + block + text[at + 1:]
    text = set_key(text, 'screen_bg', ' '.join(str(int(v)) for v in bg))
    open(module, 'w').write(text)
    print(f'{module}: picture {w}x{h} (box at {mx},{my} of {peak.shape[1]}x{peak.shape[0]}), '
          f'PNG {len(data)} bytes, {len(hexs)} hex digits')


if __name__ == '__main__':
    main()
