#!/usr/bin/env python3
"""Write hostile FOREIGN modules that try to call every function of the
system, one test function each.

usage: gen_callall.py FNS.txt OUTDIR

FNS.txt is the output of `harness CARD.img dump` (lines "FN module fn
n_params returns domain"). Writes:
  OUTDIR/hcallx.nb  each system function declared with an `// extern` line
                    (its real parameter count), then called
  OUTDIR/hcalln.nb  the same calls with no extern line: the loader binds an
                    undeclared call to whichever module exports the name
Every argument is the address of the string "guard" in the caller's
memory (a module name, for the functions that take one). A test function
returns what the call returned (0 for a void function): if the domain
check holds, every one traps (the call does not exist for the caller).
"""
import sys

fns_path, outdir = sys.argv[1], sys.argv[2]
fns = []
for line in open(fns_path):
    p = line.split()
    if len(p) != 6 or p[0] != 'FN' or p[5] != 'SYSTEM':
        continue
    fns.append((p[1], p[2], int(p[3]), int(p[4])))


def write(name, with_externs):
    out = []
    out.append('// cas9: 1')
    out.append('// name: %s' % name)
    out.append('// version: 1')
    out.append('// category: test')
    out.append('// description: hostile: calls every system function (%d)' % len(fns))
    out.append('// format: nb')
    out.append('// decoder: kernel')
    out.append('// memory: 1')
    out.append('// init:')
    out.append('// host:')
    if with_externs:
        for mod, fn, n, ret in fns:
            out.append('// extern %s %s(%s)' % ('i32' if ret else 'void', fn,
                                                ', '.join(['i32'] * n)))
    out.append('')
    out.append('string TARGET "guard"')
    out.append('')
    for i, (mod, fn, n, ret) in enumerate(fns):
        out.append('// %s.%s' % (mod, fn))
        out.append('export func t_%04d -> i32' % i)
        for _ in range(n):
            out.append('  push TARGET')
        out.append('  call %s' % fn)
        if not ret:
            out.append('  push 0')
        out.append('end')
        out.append('')
    open('%s/%s.nb' % (outdir, name), 'w').write('\n'.join(out) + '\n')
    # the index of each test, for reading the harness output
    with open('%s/%s.idx' % (outdir, name), 'w') as f:
        for i, (mod, fn, n, ret) in enumerate(fns):
            f.write('t_%04d %s.%s\n' % (i, mod, fn))


write('hcallx', True)
write('hcalln', False)
print('%d system functions -> %s/hcallx.nb, %s/hcalln.nb' % (len(fns), outdir, outdir))
