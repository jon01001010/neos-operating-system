#!/usr/bin/env python3
"""sdk.py: writes modules/shell/sdk.nb, what someone making a NEos app
needs to know, from what the modules already say about themselves.

THE SDK (the person, 2026-12-06: "someone making an app for neos ...
would need to know that doc.nb exists and what clamps are needed ... how
do we make that a simple process?", "An .nb sdk?"). Nothing in it is
written by hand but the order of the behaviours and one line each saying
when to use it: the functions and their arguments come from each shared
module's `export func` lines, the settings from its footer, the clamps
from guard's and meter's footers. So it is never out of date: `make
check` runs `sdk.py --check` and fails while sdk.nb differs.

usage: sdk.py            write modules/shell/sdk.nb
       sdk.py --check    exit 1 if it is not what would be written
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SHELL = os.path.join(ROOT, 'modules', 'shell')
OUT = os.path.join(SHELL, 'sdk.nb')

# The behaviours, in the order an app meets them: (module, when to use it).
# A new shared module gets a line here; tools/check_apps.py points at them.
BEHAVIOURS = [
    ('winedit', "your window: write text lines; a line starting with [ is a row of buttons ([label], [> label] the chosen one); a click comes back as (item, line). Footer view: show ... and data: say what is shown"),
    ('button', "anything tapped or clicked that is not a [label] line: draw and hit-test it here (touch makes it bigger)"),
    ('list', "a list with a chosen item: what a key or a tap does; write every item, winedit keeps the chosen one in view"),
    ('field', "a text box: keep a field in your memory, hand it each key and each paint"),
    ('confirm', "asking yes or no: the answer row, its keys, its tap"),
    ('scroller', "scrolling: never yours; write all your content and the scroller moves it (finger, wheel, bars)"),
    ('keyboard', "the on-screen keyboard: say keyboard: 1 in your footer if you take typed text; the desktop shows it"),
    ('doc', "saving: New, the draft, Save as a module of its own, open again (a document, a sheet, a saved game)"),
    ('icon', "icons and grids of icons"),
    ('http', "the network: HTTP and HTTPS"),
    ('meter', "rate clamps (pixels, card, network a second): ask for more, never assume"),
    ('guard', "the calls-a-second clamp and its HELD line"),
]

# what an app gets without asking (the numbers from the footers)
CLAMP_TEXT = [
    "Every part has a clamp. You do not set them; the system hands every",
    "module its limits, and you ask only for more. Past the most, the",
    "person is asked (a HELD line in the guard's window); never assume.",
    "",
    "  calls a second   a new module: {new_budget} ({new_clamp}); a refused call",
    "                   fails (-1) and your module goes on",
    "  memory           memory: N in your header, N x 64 KB the most you may",
    "                   reach; held in 4 KB pieces as you touch it",
    "  call depth       32 module calls deep",
    "  a call's work    budget: N instructions in your header",
    "  between modules  4 text or buffer arguments a call, 4096 bytes each",
    "  data blocks      12 a module, any length (read in pieces)",
    "  per second (built, off until wired; the start, the most):",
]


def read(path):
    with open(path, encoding='utf-8', errors='replace') as f:
        return f.read()


def header(src, key):
    m = re.search(r'^// ' + key + r':[ \t]*(.*)$', src, re.M)
    return m.group(1).strip() if m else ''


def footer(src):
    i = src.rfind('\n// cas10:')
    keys = []
    if i < 0:
        return keys
    for line in src[i + 1:].split('\n'):
        m = re.match(r'^// ([A-Za-z0-9_]+):[ \t]*(.*?)\s*$', line)
        if m and m.group(1) != 'cas10':
            keys.append((m.group(1), m.group(2)))
    return keys


def shared_keys():
    """the keys every footer has (cas10.nb's block defaults)"""
    src = read(os.path.join(SHELL, 'cas10.nb'))
    m = re.search(r'^// data defaults\n(.*?)^// end defaults', src, re.M | re.S)
    keys = []
    for line in (m.group(1) if m else '').split('\n'):
        k = re.match(r'^//\| ([A-Za-z0-9_]+):', line)
        if k:
            keys.append(k.group(1))
    return keys


def functions(src):
    """export func NAME [-> T] and its param lines"""
    out = []
    lines = src.split('\n')
    for i, line in enumerate(lines):
        m = re.match(r'^export func (\w+)(\s*->\s*(\w+))?', line)
        if not m:
            continue
        params = []
        for nxt in lines[i + 1:]:
            p = re.match(r'^\s*param (\w+)', nxt)
            if not p:
                break
            params.append(p.group(1))
        out.append((m.group(1), params, m.group(3) or ''))
    return out


def wrap(text, width, lead):
    words, rows, cur = text.split(), [], ''
    for w in words:
        if cur and len(cur) + 1 + len(w) > width:
            rows.append(cur)
            cur = w
        else:
            cur = (cur + ' ' + w) if cur else w
    if cur:
        rows.append(cur)
    return [lead + r for r in rows]


def build():
    global SHARED
    SHARED = shared_keys()
    t = []
    t.append("NEos: making an app")
    t.append("")
    t.append("A module is one .nb file: a header (// cas9:), its code, data")
    t.append("blocks, a footer (// cas10:) of settings with defaults. Your app")
    t.append("writes only its content; every behaviour a person sees or uses is")
    t.append("one shared module, the same for every app. Use them; do not build")
    t.append("your own. tools/check_apps.py says where an app does.")
    t.append("Made by tools/sdk.py from the modules themselves; do not edit.")
    t.append("")
    t += wrap("EVERY FOOTER has the window settings, with the defaults in cas10.nb: "
              + " ".join(SHARED) + ". Your own keys go after them, each with a default.", 66, "")
    t.append("")
    t.append("THE SHARED MODULES")
    for name, when in BEHAVIOURS:
        path = os.path.join(SHELL, name + '.nb')
        if not os.path.exists(path):
            continue
        src = read(path)
        t.append("")
        t.append(name + ".nb")
        t += wrap(when, 66, "  ")
        fns = functions(src)
        if fns:
            t.append("  calls:")
            for fn, ps, ret in fns:
                t.append("    " + fn + "(" + ", ".join(ps) + ")" + (" -> " + ret if ret else ""))
        keys = [k for k in footer(src) if k[0] not in set(SHARED)]
        if keys:
            t += wrap("its footer (key default): " + ", ".join(k + (" " + v if v else "") for k, v in keys), 66, "  ")
    g = read(os.path.join(SHELL, 'guard.nb'))
    gk = dict(footer(g))
    t.append("")
    t.append("CLAMPS")
    for line in CLAMP_TEXT:
        t.append(line.format(new_budget=gk.get('new_budget', '?'), new_clamp=gk.get('new_clamp', '?')))
    mk = dict(footer(read(os.path.join(SHELL, 'meter.nb'))))
    for kind in ('pixels', 'read', 'write', 'net_in', 'net_out'):
        t.append("    %-8s on %s, start %s, most %s" % (kind, mk.get('on_' + kind, '?'),
                 mk.get('start_' + kind, '?'), mk.get('max_' + kind, '?')))
    t.append("")
    t.append("OTHER SERVICES AND LIBRARIES")
    shared = {b[0] for b in BEHAVIOURS}
    for fn in sorted(os.listdir(SHELL)):
        if not fn.endswith('.nb') or fn[:-3] in shared or fn == 'sdk.nb':
            continue
        src = read(os.path.join(SHELL, fn))
        if header(src, 'category') not in ('service', 'library'):
            continue
        names = [f[0] for f in functions(src)]
        t.append("")
        t += wrap(fn + ": " + header(src, 'description'), 66, "")
        if names:
            t += wrap(" ".join(names), 64, "    ")
    t.append("")
    t.append("A NEW APP, IN SHORT")
    t.append("  header: name, category: app, memory, public: what you export")
    t.append("  footer: view: show ... (winedit draws you), keyboard: 1 if typed")
    t.append("  saving: doc.nb; export NAME_launch(name) so a saved one opens in you")
    t.append("  ask for more than you are given; the person allows it")
    body = "".join("//| " + l + "\n" if l else "//|\n" for l in t)
    return ("// cas9: 1\n// name: sdk\n// version: 1\n// category: document\n"
            "// description: making a NEos app: the shared modules, their calls and settings, the clamps (made by tools/sdk.py)\n"
            "// format: nb\n// decoder: kernel\n// memory: 1\n// init:\n// public:\n// host:\n"
            "//\n// Written by tools/sdk.py from the modules' own headers and footers;\n"
            "// make check fails while it differs. Do not edit: run the tool.\n\n"
            "// data text\n" + body + "// end text\n\n"
            "// cas10: 1\n// open: 0\n// icon_show: 1\n// view: show text\n// data: text\n"
            "// wrap: 1\n// word_wrap: 1\n// cursor: 0\n// buttons: 0\n")


def strip_footer(s):
    i = s.rfind('\n// cas10:')
    return s[:i] if i >= 0 else s


def main():
    new = build()
    if '--check' in sys.argv:
        old = read(OUT) if os.path.exists(OUT) else ''
        if strip_footer(old) != strip_footer(new):
            print("sdk.nb is out of date: run python3 tools/sdk.py")
            return 1
        print("sdk: up to date")
        return 0
    old = read(OUT) if os.path.exists(OUT) else ''
    if strip_footer(old) != strip_footer(new):
        with open(OUT, 'w', encoding='utf-8') as f:
            f.write(new)
        print("sdk: written", OUT)
    else:
        print("sdk: unchanged")
    return 0


if __name__ == '__main__':
    sys.exit(main())
