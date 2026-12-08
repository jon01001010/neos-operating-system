#!/usr/bin/env python3
"""check_icons.py: the footers' icon_show says what the desktop does.

THE ICON RULE (desktop.nb icon_wanted, the one place): icon_show 1 shows
a module's icon, 0 hides it on purpose, auto (cas10.nb's default) shows
it when it has a window and is an app, system tool, document, picture or
program (not a stub, in no folder group). So a 0 must be meant: a
folder's member (group set), or a module listed here with the reason.
Any other value is an error, and so is a 0 that is only a leftover of
the old default (0 for all).

usage: check_icons.py [FILE...]   (no FILE: every modules/*/*.nb)
"""
import glob
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# hidden on purpose (the Pi's desktop as it was before the rule)
MEANT_0 = {
    'browser': 'opened by `web` in the terminal (and a stub)',
    'chat': "the watch's agent window; the Pi has the terminal's agent "
            "(screenfit's watch profile sets 1)",
    'angel': "the wallpaper's picture",
    'openlist': 'the open windows list: a hold (or a right click) on the '
                'NEos badge, or Ctrl-K, opens it',
    'testpic': 'a test picture',
    'tinypic': 'a test picture',
    'program_math': 'a sample program',
    'program_text': 'a sample program',
    'program_time': 'a sample program',
}


def last(text, key):
    at = text.rfind('\n// cas10:')
    if at < 0:
        return None
    v = None
    for m in re.finditer(r'(?m)^// %s:[ \t]*(.*?)[ \t]*$' % re.escape(key), text[at:]):
        v = m.group(1)
    return v


def main(files):
    bad = 0
    for f in files:
        t = open(f, encoding='utf-8', errors='replace').read()
        m = re.search(r'(?m)^// name:\s*(\S+)', t)
        name = m.group(1) if m else os.path.basename(f)[:-3]
        v = last(t, 'icon_show')
        if v is None:
            continue
        if v not in ('0', '1', 'auto'):
            print('%s: icon_show %r: not 1, 0 or auto' % (f, v))
            bad += 1
        elif v == '0' and not last(t, 'group') and name not in MEANT_0:
            print('%s: icon_show 0 without a reason (a group, or MEANT_0 here)' % f)
            bad += 1
    print('icons: %d files checked, %d wrong' % (len(files), bad))
    return 1 if bad else 0


if __name__ == '__main__':
    fs = sys.argv[1:] or sorted(glob.glob(os.path.join(ROOT, 'modules', '*', '*.nb')))
    sys.exit(main(fs))
