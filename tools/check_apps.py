#!/usr/bin/env python3
"""check_apps.py: an app does not build what a shared module does.

ONE PLACE PER BEHAVIOUR (CLAUDE.md; the SDK, modules/shell/sdk.nb, lists
the shared modules). An app, face or game writes its content; these are
the shared modules' work, and a module that does one of them itself is
named here with the module to use instead:

  card       writes card files itself (host_card_append / _delete)  doc.nb
  yesno      draws its own [ Yes ] [ No ]                            confirm.nb
  textbox    edits typed text itself (Backspace 127, no field_)      field.nb
  scroll     keeps its own scroll offset (scroll_y)                  scroller.nb
  button     draws and hit-tests its own buttons (a *hit* function,
             host_draw_rect, no button_)                             button.nb

A module that does one on purpose is listed in MEANT with the reason, as
check_icons.py does. make check fails on any other.

usage: check_apps.py [FILE...]   (no FILE: every modules/*/*.nb)
"""
import glob
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KINDS = ('app', 'face', 'game', 'system')

# (module, rule): why it is so
MEANT = {
    ('sdinspect', 'textbox'): 'no typed line: Backspace goes up a folder',
    ('ide', 'textbox'): 'a multi-line editor: keeps its own (field.nb is one line)',
    ('browser', 'card'): 'a fetched picture goes to WEB/ a piece at a time for wrap.nb (the one way a file becomes a module); not a saved document',
}

RULES = {
    'card': 'doc.nb (saving: New, draft, Save as a module)',
    'yesno': 'confirm.nb (confirm_line, confirm_key, confirm_tap)',
    'textbox': 'field.nb (field_put, field_key, field_show)',
    'scroll': 'scroller.nb (write all the content; never scroll)',
    'button': 'button.nb (button_draw, button_hit) or [label] lines',
}


def findings(src):
    ext = set(re.findall(r'^// extern \S+ (\w+)\(', src, re.M))
    code = src.split('\n// cas10:')[0]
    out = []
    if ext & {'host_card_append', 'host_card_delete'}:
        out.append('card')
    if re.search(r'\[ ?Yes ?\]', code) and not any(e.startswith('confirm_') for e in ext):
        out.append('yesno')
    if re.search(r'push 127\s+eq', code) and not any(e.startswith('field_') for e in ext):
        out.append('textbox')
    if re.search(r'"scroll_y"', code):
        out.append('scroll')
    if (re.search(r'^(export )?func \w*hit\w*', code, re.M) and 'host_draw_rect' in ext
            and not any(e.startswith('button_') for e in ext)):
        out.append('button')
    return out


def main(argv):
    files = argv or sorted(glob.glob(os.path.join(ROOT, 'modules', '*', '*.nb')))
    bad = 0
    seen = 0
    for path in files:
        with open(path, encoding='utf-8', errors='replace') as f:
            src = f.read()
        m = re.search(r'^// category:\s*(\w+)', src, re.M)
        if not m or m.group(1) not in KINDS:
            continue
        seen += 1
        name = os.path.basename(path)[:-3].lower()
        for rule in findings(src):
            if (name, rule) in MEANT:
                continue
            print('%s: %s -> use %s' % (os.path.relpath(path, ROOT), rule, RULES[rule]))
            bad += 1
    print('apps: %d checked, %d doing a shared module\'s work' % (seen, bad))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
