#!/usr/bin/env python3
"""Put binary files into a NEos module as data blocks.

usage: bin2nb.py NAME OUT.nb [--description TEXT] [--category CAT]
                 BLOCK=FILE[:hex|:text] [BLOCK=FILE ...]

Each BLOCK becomes a data block of module NAME. A binary file is written
as hexadecimal, 32 bytes (64 digits) a line, every line the same length
but the last: a block of more than 64 KB of text is then not read into
memory when the module loads; the kernel leaves it in the file and a
module reads any range of it (host_data_size, host_data_read_at). A text
file (:text) is written line by line. The module has no code; its footer
lists the blocks (data:).
"""
import argparse, os, sys

ap = argparse.ArgumentParser()
ap.add_argument('name')
ap.add_argument('out')
ap.add_argument('blocks', nargs='+')
ap.add_argument('--description', default='data')
ap.add_argument('--category', default='data')
ap.add_argument('--note', action='append', default=[])
a = ap.parse_args()

out = ['// cas9: 1', '// name: ' + a.name, '// version: 1', '// category: ' + a.category,
       '// description: ' + a.description, '// format: nb', '// decoder: kernel',
       '// memory: 1', '// init:', '// public:', '// host:', '//']
for n in a.note:
    out.append('// ' + n if n else '//')
names = []
for spec in a.blocks:
    bname, _, rest = spec.partition('=')
    path, _, kind = rest.rpartition(':') if rest.endswith((':hex', ':text')) else (rest, '', 'hex')
    data = open(path, 'rb').read()
    names.append(bname)
    out += ['', '// data ' + bname]
    if kind == 'text':
        for line in data.decode('latin-1').splitlines():
            out.append('//| ' + line)
    else:
        for i in range(0, len(data), 32):
            out.append('//| ' + data[i:i + 32].hex())
    out.append('// end ' + bname)
    print('%s: block %s, %d bytes (%s)' % (a.out, bname, len(data), kind))
out += ['', '// cas10: 1', '// data: ' + ' '.join(names)]
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cas10_align
with open(a.out, 'w', newline='\n') as f:
    f.write(cas10_align.align_text('\n'.join(out) + '\n'))
