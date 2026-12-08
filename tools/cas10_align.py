#!/usr/bin/env python3
"""cas10_align.py: give every module file the full Cas10 footer.

The data block `defaults` of modules/shell/cas10.nb is the list of
shared parameters, in their order, each with its default ("key: value"
lines). Every module's footer carries all
of them, in that order, then the module's own parameters (the ones no
other module reads about it) in the order its file had them. A shared
parameter the file does not set gets the default written in; one it sets
keeps its value. `body` (the older name for `bg`) becomes `bg`.

Each line is written as the shell writes it (shell_host.c cas10_text):
"// key: value" padded with spaces to 40 characters, so a file the shell
saves again differs only where a value changed.

usage: cas10_align.py [--check] [FILE...]
  no FILE: every modules/*/*.nb. --check: change nothing, list the files
  that are not aligned and exit 1 if there are any.

Other tools import align_text() to write aligned files.
"""
import glob
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CANON_FILE = os.path.join(ROOT, 'modules', 'shell', 'cas10.nb')
LINE_PAD = 40           # CAS10_LINE_PAD in shell/shell_host.c
RENAMED = {'body': 'bg'}


def footer_start(text):
    """Offset of the last "// cas10:" line, or -1."""
    at = -1
    for m in re.finditer(r'(?m)^// cas10:', text):
        at = m.start()
    return at


def parse_footer(text):
    """(text before the footer, [(key, value)...]) in file order; a later
    line with the same key replaces the earlier value in place."""
    at = footer_start(text)
    if at < 0:
        return text, None
    pairs = []
    for line in text[at:].split('\n')[1:]:
        if not line.startswith('//'):
            if line.strip():
                raise ValueError('text after the footer: %r' % line)
            continue
        m = re.match(r'//\s*([^:\s]+)\s*:(.*)$', line)
        if not m:
            continue
        k, v = m.group(1), m.group(2).strip()
        for i, (k2, _) in enumerate(pairs):
            if k2 == k:
                pairs[i] = (k, v)
                break
        else:
            pairs.append((k, v))
    return text[:at], pairs


def load_canon(path=CANON_FILE):
    """[(key, default)...] from the data block `defaults` of cas10.nb."""
    with open(path, encoding='utf-8') as f:
        text = f.read()
    m = re.search(r'(?ms)^// data defaults\n(.*?)^// end defaults$', text)
    if not m:
        raise ValueError('%s has no data block defaults' % path)
    pairs = []
    for line in m.group(1).split('\n'):
        if not line.startswith('//|'):
            continue
        k, sep, v = line[3:].strip().partition(':')
        if sep and k:
            pairs.append((k.strip(), v.strip()))
    return pairs


def footer_line(k, v):
    line = '// %s: %s' % (k, v)
    return line + ' ' * (LINE_PAD - len(line)) if len(line) < LINE_PAD else line


def align_text(text, canon=None):
    """The module text with its footer made the full canonical one."""
    if canon is None:
        canon = load_canon()
    head, pairs = parse_footer(text)
    if pairs is None:
        head, pairs = text, []
    own = {}
    order = []
    for k, v in pairs:
        if k in RENAMED:
            continue
        own[k] = v
        order.append(k)
    for old, new in RENAMED.items():
        for k, v in pairs:
            if k == old:            # the old name was the one used
                own[new] = v
                if new not in order:
                    order.append(new)
    shared = [k for k, _ in canon]
    lines = ['// cas10: 1']
    for k, d in canon:
        lines.append(footer_line(k, own.get(k, d)))
    for k in order:
        if k not in shared:
            lines.append(footer_line(k, own[k]))
    head = head.rstrip('\n') + '\n\n'
    return head + '\n'.join(lines) + '\n'


def check_text(text, canon):
    """None if the footer is aligned, else why not."""
    _, pairs = parse_footer(text)
    if pairs is None:
        return 'no footer'
    keys = [k for k, _ in pairs]
    shared = [k for k, _ in canon]
    if keys[:len(shared)] != shared:
        return 'the shared keys are not all there in their order'
    extra = [k for k in keys[len(shared):] if k in shared or k in RENAMED]
    if extra:
        return 'a shared key again after the shared set: ' + ' '.join(extra)
    return None


def data_names(text):
    return re.findall(r'(?m)^// data (\S+)\s*$', text)


def main(argv):
    check = '--check' in argv
    files = [a for a in argv if a != '--check']
    if not files:
        files = sorted(glob.glob(os.path.join(ROOT, 'modules', '*', '*.nb')))
    canon = load_canon()
    bad = changed = 0
    for path in files:
        with open(path, encoding='utf-8') as f:
            text = f.read()
        new = align_text(text, canon)
        # the data list must name the blocks the file has
        _, pairs = parse_footer(new)
        listed = dict(pairs).get('data', '').split()
        blocks = data_names(new)
        if sorted(listed) != sorted(blocks):
            print('%s: data: %s, blocks in the file: %s' % (path, ' '.join(listed), ' '.join(blocks)))
        if new != text:
            changed += 1
            if check:
                bad += 1
                print('%s: %s' % (path, check_text(text, canon) or 'not written as the shell writes it'))
            else:
                with open(path, 'w', encoding='utf-8', newline='\n') as f:
                    f.write(new)
    if check:
        print('%d of %d module files aligned' % (len(files) - bad, len(files)))
        return 1 if bad else 0
    print('%d of %d module files rewritten' % (changed, len(files)))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
