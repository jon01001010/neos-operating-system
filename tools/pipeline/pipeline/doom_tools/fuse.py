#!/usr/bin/env python3
# fuse.py v2 — merge per-file .nb with a cross-file symbol linker.
import sys, os, re, glob
SRC = sys.argv[1] if len(sys.argv) > 1 else 'fusion'
OUT = sys.argv[2] if len(sys.argv) > 2 else 'fusion/doom.nb'
STRIDE = 4 * 1024 * 1024
LO, HI = 0x100000, 0x2000000
files = sorted(f for f in glob.glob(os.path.join(SRC, '*.nb')) if os.path.basename(f) != 'doom.nb')

# Pass 1: per-file symbols
file_syms = []
defs = {}
for i, path in enumerate(files):
    txt = open(path).read()
    syms = {}          # name -> (def_addr_or_None, [all_local_addrs])
    def note(name, addr, is_def):
        d, alls = syms.get(name, (None, []))
        if addr not in alls: alls.append(addr)
        if is_def and d is None: d = addr
        syms[name] = (d, alls)
    for m in re.finditer(r'const (\w+)_(ADDR|BASE) (\d+)( // @extern-var)?', txt):
        note(m.group(1), int(m.group(3)), m.group(4) is None)
    for m in re.finditer(r'array (\w+) at 0x([0-9a-fA-F]+)', txt):
        note(m.group(1), int(m.group(2), 16), True)
    file_syms.append(syms)
    for name, (daddr, alls) in syms.items():
        if daddr is not None and name not in defs:
            defs[name] = (i, daddr)

# Pass 2: global addresses
global_addr = {}
for name, (fi, addr) in defs.items():
    global_addr[name] = addr + (fi + 1) * STRIDE

# Pass 3: rewrite
out = []
brick_seen = False
funcs = {}
unresolved = set()
for i, path in enumerate(files):
    name = os.path.basename(path)[:-3]
    txt = open(path).read()
    delta = (i + 1) * STRIDE
    syms = file_syms[i]
    remap = {}
    for nm, (daddr, alls) in syms.items():
        if nm in global_addr:
            for a in alls: remap[a] = global_addr[nm]   # all refs -> real def
        else:
            for a in alls: remap[a] = a + delta          # no global def: own window
    def reloc(n):
        if n in remap: return remap[n]
        if LO <= n < HI: return n + delta
        return n
    txt = re.sub(r'const (\w+)_(ADDR|BASE) (\d+)', lambda m: f'const {m.group(1)}_{m.group(2)} {reloc(int(m.group(3)))}', txt)
    txt = re.sub(r'data (\d+) ([0-9a-fA-F]+)', lambda m: f'data {reloc(int(m.group(1)))} {m.group(2)}', txt)
    txt = re.sub(r'datafunc (\d+) (\w+)', lambda m: f'datafunc {reloc(int(m.group(1)))} {m.group(2)}', txt)
    txt = re.sub(r'push (\d+)\b', lambda m: f'push {reloc(int(m.group(1)))}', txt)
    txt = re.sub(r'at 0x([0-9a-fA-F]+)', lambda m: f'at 0x{reloc(int(m.group(1),16)):x}', txt)
    buf = []
    skip = False
    for ln in txt.split('\n'):
        m = re.match(r'(?:export )?func (\w+)', ln)
        if m:
            fn = m.group(1)
            if fn == '__brick_init':
                skip = brick_seen; brick_seen = True
            else:
                skip = False; funcs.setdefault(fn, name)
        if re.match(r'\s*(struct \w+ \d+|field \w+ \d+)', ln): continue
        if not skip: buf.append(ln)
        if ln.strip() == 'end' and skip: skip = False
    out.append(f'// ===== {name} (delta +0x{delta:x}) =====')
    out.append('\n'.join(buf))
os.makedirs(os.path.dirname(OUT), exist_ok=True)
open(OUT, 'w').write('\n'.join(out) + '\n')
print(f'fused {len(files)} files, {len(funcs)} functions, {len(defs)} defs')
for i, syms in enumerate(file_syms):
    for nm, (daddr, alls) in syms.items():
        if daddr is None and nm not in global_addr: unresolved.add(nm)
print(f'unresolved externs: {len(unresolved)}' + (' -> '+' '.join(sorted(unresolved)[:15]) if unresolved else ' (all resolved)'))
