#!/usr/bin/env python3
"""report.py: one table of what each module costs in RAM, from
memstatic's lines (the load) and a NEOS_MEM_TRACE run's serial log (what
its memory really holds after boot and the tour).

usage: report.py STATIC.tsv LOG [--stage tour] [--title T] [--set FILE]
  STATIC.tsv  tools/memuse/memstatic's output
  LOG         the serial log of a NEOS_MEM_TRACE run (Pi or watch QEMU)
  --set FILE  only the modules this list names (watch_modules.txt)
Writes Markdown on stdout: the table sorted by waste (declared minus
touched), then the totals.

Columns (KB unless said):
  file     the .nb file
  held     (since 2026-12-03) KB of memory it holds now, in 4 KB granules
  ram now  what the module holds now: text + blocks + its entry (app_t)
           + function names, and while it has pages: program + native
           code + pages (not counted: its kernel registration, extern
           stubs, the allocator's own overhead)
  text     its text held now (0 parked with the file on the card: header)
  blocks   its data blocks held apart
  load     the most the parser + bytecode + program held while loading
  prog     the linked program kept while awake (not its pages)
  native   AArch64 code (the Pi; from the log's [native] lines)
  D        declared pages (64 KB each); max = most it had (mem_grow)
  touched  4 KB pieces written: own data / strings / bridge ("no data
           written": built, only its strings in memory; it never wrote
           its own data and was passed nothing)
  own_hi   one past the highest byte of its own data written
  need     own data (to own_hi) + its strings + 16 KB bridge: what one
           block of memory in bytes would have to hold
  waste    D*64 (or max) - touched
  1pg      ok: fits one page as laid out today (own data below 40 KB,
           where a 1-page module's strings start); FIXED: writes above
           (fixed addresses: the module must be given more, or compute
           its addresses); hint: never ran here, a const above 40 KB
"""
import re, sys, os

args = sys.argv[1:]
stage = 'tour'; title = ''; only = None
def opt(name):
    global args
    if name in args:
        i = args.index(name); v = args[i + 1]; del args[i:i + 2]; return v
    return None
stage = opt('--stage') or stage
title = opt('--title') or title
setf = opt('--set')
static_path, log_path = args[0], args[1]

st = {}
byfile = {}
lines = open(static_path).read().splitlines()
hdr = lines[0].split('\t')
for l in lines[1:]:
    f = dict(zip(hdr, l.split('\t')))
    st[f['name']] = f
    byfile[os.path.basename(f['file'])] = f['name']
if setf:
    only = set(byfile.get(os.path.basename(l.strip()), '?')
               for l in open(setf) if l.strip().startswith('modules/'))

log = open(log_path, 'rb').read().decode('latin1')
native = {}
for m in re.finditer(r'\[native\] (\S+): .*?(\d+) KB', log):
    native[m.group(1)] = int(m.group(2))
mt = {}
entry = 0
blk = re.search(r'\[mt\] begin %s \(entry (\d+) bytes.*?\n(.*?)\[mt\] end %s' % (stage, stage), log, re.S)
if not blk:
    sys.exit('no [mt] %s report in %s' % (stage, log_path))
entry = int(blk.group(1))
for l in blk.group(2).splitlines():
    p = l.split()
    if len(p) not in (16, 18) or p[0] != '[mt]':
        continue
    k = ['name', 'cat', 'D', 'now', 'max', 'own_hi', 'own_pc', 'str_pc', 'br_pc', 'grown_pc',
         'src', 'blk', 'fn', 'parked', 'wakes']
    if len(p) == 18:      # since 2026-12-03: memory held in 4 KB granules
        k += ['held', 'hmost']
    r = dict(zip(k, p[1:]))
    for x in k[2:]:
        r[x] = int(r[x])
    mt[r['name']] = r
mem = [x.strip() for x in re.findall(r'\[mem\][^\n]*', log)]

KB = lambda b: (b + 1023) // 1024
rows = []
for name, r in mt.items():
    if only is not None and name not in only:
        continue
    s = st.get(name, {})
    D, mx = r['D'], max(r['max'], r['D'])
    ran = r['max'] > 0 and (r['own_pc'] + r['br_pc']) > 0
    built = r['max'] > 0
    touched = (r['own_pc'] + r['str_pc'] + r['br_pc']) * 4
    strings = int(s.get('strings', 0) or 0)
    need = (((r['own_hi'] + 4095) // 4096) * 4096 + strings + 16384) if ran else None
    decl_kb = mx * 64
    waste = decl_kb - touched if built else None
    cm = int(s.get('const_max', -1) or -1)
    if ran:
        one = 'ok' if r['own_hi'] <= 40960 and r['grown_pc'] == 0 else 'FIXED'
    else:
        one = 'hint' if cm > 40960 else '-'
    held = r.get('held', r['now'] * 65536)      # bytes of memory held now
    ram = r['src'] + r['blk'] + r['fn'] + entry + (int(s.get('program', 0) or 0) + native.get(name, 0) * 1024
                                                     + held if r['now'] else 0)
    tight = (((r['own_hi'] + 4095) // 4096) * 4096 + strings + max(4096, r['br_pc'] * 4096)) if ran else None
    rows.append(dict(name=name, ram=ram, tight=tight, cat=r['cat'], file=int(s.get('bytes', 0) or 0), text=r['src'],
                     blocks=r['blk'], load=int(s.get('load_pk', 0) or 0),
                     prog=int(s.get('program', 0) or 0), native=native.get(name, 0),
                     D=D, mx=mx, now=r['now'], ran=ran, own=r['own_pc'] * 4, strk=r['str_pc'] * 4,
                     br=r['br_pc'] * 4, own_hi=r['own_hi'], touched=touched, need=need,
                     waste=waste, one=one, built=built, parked=r['parked'], wakes=r['wakes'], cm=cm,
                     held=held if r['now'] else 0, hmost=r.get('hmost', mx * 65536)))

rows.sort(key=lambda x: (-(x['waste'] if x['waste'] is not None else -1), x['name']))
out = []
if title:
    out.append('### ' + title + '\n')
granules = any('held' in r for r in mt.values())
out.append('| module | cat | file | ram now | text | blocks | load | prog | native | D | max | now | '
           + ('held | ' if granules else '') + 'touched own/str/br | own_hi | need | waste | 1pg |')
out.append('|' + '---|' * (18 if granules else 17))
for x in rows:
    out.append(('| %s | %s | %d | %d | %d | %d | %d | %d | %s | %d | %d | %d | ' + ('%d | ' if granules else '%s') +
                '%s | %s | %s | %s | %s |') % (
        x['name'], x['cat'], KB(x['file']), KB(x['ram']), KB(x['text']), KB(x['blocks']), KB(x['load']),
        KB(x['prog']), x['native'] or '-', x['D'], x['mx'], x['now'], KB(x['held']) if granules else '',
        '%d/%d/%d' % (x['own'], x['strk'], x['br']) if x['ran'] else
        ('no data written' if x['built'] else 'never built'),
        '%.1f' % (x['own_hi'] / 1024) if x['ran'] else '-',
        '%.1f' % (x['need'] / 1024) if x['need'] is not None else '-',
        x['waste'] if x['waste'] is not None else '-', x['one']))

ran = [x for x in rows if x['ran']]
awake = [x for x in rows if x['now'] > 0]
tot = lambda k, rs=rows: sum(x[k] for x in rs)
out.append('')
out.append('Totals (%d modules; %d wrote data of their own or were passed some; %d built but wrote '
           'nothing past their strings; %d hold pages now; entry %d bytes each):' %
           (len(rows), len(ran), sum(1 for x in rows if x['built'] and not x['ran']), len(awake), entry))
out.append('')
out.append('- files: %d KB; text held now: %d KB; blocks held: %d KB; entries: %d KB' %
           (KB(tot('file')), KB(tot('text')), KB(tot('blocks')), KB(entry * len(rows))))
out.append('- programs of the modules awake now: %d KB; native code (all compiled): %d KB' %
           (KB(sum(x['prog'] for x in awake)), sum(x['native'] for x in rows)))
out.append('- largest load peak (one module at a time): %d KB (%s), %.1f x its file' % (
    KB(max(x['load'] for x in rows)), max(rows, key=lambda x: x['load'])['name'],
    max(rows, key=lambda x: x['load'])['load'] / max(1, max(rows, key=lambda x: x['load'])['file'])))
fl = [x for x in rows if x['file'] > 0 and x['load'] > 0]
if fl:
    out.append('- load peak / file size: median %.1f x, mean %.1f x' % (
        sorted(x['load'] / x['file'] for x in fl)[len(fl) // 2],
        sum(x['load'] for x in fl) / sum(x['file'] for x in fl)))
    out.append('- program kept / file size: %.2f x (all), text held / file: %.2f x' % (
        sum(x['prog'] for x in fl) / sum(x['file'] for x in fl),
        sum(x['text'] for x in fl) / sum(x['file'] for x in fl)))
out.append('- pages held now: %d (%d KB); of them touched: %d KB; needed in bytes (own+strings+16 KB): %d KB' % (
    sum(x['now'] for x in awake), 64 * sum(x['now'] for x in awake),
    sum(x['touched'] for x in awake), KB(sum(x['need'] for x in awake if x['need'] is not None))))
if any('held' in r for r in mt.values()):
    out.append('- memory held now in 4 KB granules (what the pages above would be): %d KB; the most held: %d KB' % (
        KB(sum(x['held'] for x in awake)), KB(sum(x['hmost'] for x in rows if x['built']))))
out.append('- the same with the bridge only as big as what was passed into it (at least 4 KB): %d KB' %
           KB(sum(x['tight'] for x in awake if x['tight'] is not None)))
out.append('- RAM held now for the modules (ram now: text + blocks + entry + names, and while awake '
           'program + native + pages): %d KB for %d KB of files (%.1f x)' % (
    KB(tot('ram')), KB(tot('file')), tot('ram') / max(1, tot('file'))))
out.append('- pages declared, those that wrote: %d KB; touched: %d KB; needed in bytes: %d KB' % (
    sum(x['mx'] * 64 for x in ran), sum(x['touched'] for x in ran),
    KB(sum(x['need'] for x in ran))))
out.append('- fit one page as laid out today: %d of %d that wrote; FIXED (own data above 40 KB): %s' % (
    sum(1 for x in ran if x['one'] == 'ok'), len(ran),
    ', '.join('%s (%.0f KB)' % (x['name'], x['own_hi'] / 1024) for x in ran if x['one'] == 'FIXED') or 'none'))
hint = [x for x in rows if x['one'] == 'hint']
if hint:
    out.append('- wrote nothing here, a const above 40 KB (likely a fixed address): %s' %
               ', '.join('%s (%d)' % (x['name'], x['cm']) for x in hint))
out.append('- log: ' + ' | '.join(mem[:4]))
print('\n'.join(out))
