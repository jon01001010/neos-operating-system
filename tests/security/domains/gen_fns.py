#!/usr/bin/env python3
"""Write a hostile FOREIGN module with N exported functions (each one
instruction), to fill the kernel's function table (K_MAX_FNS_TOTAL
16384 for all modules together).

usage: gen_fns.py N OUT.nb [NAME]
"""
import sys

n, out = int(sys.argv[1]), sys.argv[2]
name = sys.argv[3] if len(sys.argv) > 3 else 'hfns'
lines = ['// cas9: 1', '// name: %s' % name, '// version: 1', '// category: test',
         '// description: hostile (FOREIGN): %d exports, to fill the kernel function table' % n,
         '// format: nb', '// decoder: kernel', '// memory: 1', '// init:', '']
for i in range(n):
    lines.append('export func %s_%05d -> i32' % (name[:4], i))
    lines.append('  push %d' % i)
    lines.append('end')
open(out, 'w').write('\n'.join(lines) + '\n')
print('%s: %d exports' % (out, n))
