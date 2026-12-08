/* UEFI probe for NEos (2026-12-05). Asks the firmware what NEos needs, then
   takes the machine over (ExitBootServices) and keeps drawing on its own:
   - the screen (GOP framebuffer), the disks (Block I/O, sector 0 read);
   - the memory map (what is free for modules, what the firmware keeps);
   - the firmware's tables: the device tree (U-Boot gives one: walked, the
     top nodes and their compatible strings printed), ACPI, SMBIOS;
   - ExitBootServices, then bars drawn and a line written to the serial
     port by our own code (QEMU virt's PL011 at 0x09000000).
   Built and run by tools/uefi/run.sh under edk2 (AAVMF) or U-Boot. */
typedef unsigned long long u64; typedef unsigned int u32; typedef unsigned short u16; typedef unsigned char u8;
typedef u64 (*fn)();
typedef struct { u32 a; u16 b, c; u8 d[8]; } guid;
typedef struct { guid g; void* table; } cfgtab;
typedef struct { u64 hdr[3]; u16* vendor; u32 rev; void* cin_h; struct cin* cin; void* cout_h; struct cout* cout; void* err_h; void* err; void* rt; u64* bs; u64 ntab; cfgtab* tab; } systab;
struct cout { fn reset, out; };
struct cin { fn reset, read; void* wait; };
typedef struct { u32 ver, hres, vres, fmt, mask[4], stride; } gop_info;
typedef struct { u32 maxmode, mode; gop_info* info; u64 sizeinfo, fb, fbsize; } gop_mode;
typedef struct { fn query, set, blt; gop_mode* mode; } gop;
typedef struct { u32 id; u8 rem, present, logical, ro, wc; u8 pad[3]; u32 bsize, align; u32 pad2; u64 last; } media;
typedef struct { u64 rev; media* m; fn reset, read, write, flush; } blockio;
typedef struct { u32 type, pad; u64 phys, virt, pages, attr; } memdesc;
static systab* ST;
#define BS(i) ((fn)ST->bs[3 + (i)])
static void put(const char* s) { u16 b[256]; int i = 0; for (; *s && i < 254; s++) { if (*s == '\n') b[i++] = '\r'; b[i++] = (u8)*s; } b[i] = 0; ST->cout->out(ST->cout, b); }
static void num(u64 v) { char b[24]; int i = 23; b[i] = 0; do { b[--i] = '0' + v % 10; v /= 10; } while (v); put(b + i); }
static void hex(u64 v) { char b[20]; int i = 19; b[i] = 0; do { b[--i] = "0123456789abcdef"[v & 15]; v >>= 4; } while (v); put("0x"); put(b + i); }
static int same(const guid* a, const guid* b) { const u8 *x = (const u8*)a, *y = (const u8*)b; for (int i = 0; i < 16; i++) if (x[i] != y[i]) return 0; return 1; }
static u32 be(const u8* p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static int eq(const char* a, const char* b) { while (*a && *a == *b) a++, b++; return *a == *b; }

/* The device tree: the root's model/compatible, then each top node with its
   compatible (what a driver would match), at most 40 lines. */
static void fdt(const u8* f) {
  if (be(f) != 0xd00dfeed) { put("  not a device tree\n"); return; }
  const u8* st = f + be(f + 8); const char* str = (const char*)f + be(f + 12);
  put("  size "); num(be(f + 4)); put(" bytes\n");
  int depth = 0, lines = 0, reps = 0; const char* node = ""; const char* last = "";
  for (const u8* p = st;;) {
    u32 t = be(p); p += 4;
    if (t == 1) {                                     /* a node begins */
      node = (const char*)p; int n = 0; while (p[n]) n++; p += (n + 4) & ~3;
      depth++;
    } else if (t == 2) depth--;                       /* a node ends */
    else if (t == 3) {                                /* a property */
      u32 len = be(p), off = be(p + 4); const char* v = (const char*)p + 8; p += 8 + ((len + 3) & ~3);
      const char* name = str + off;
      if (lines >= 40) continue;
      if (depth == 1 && (eq(name, "model") || eq(name, "compatible"))) { put("  / "); put(name); put(": "); put(v); put("\n"); lines++; }
      if (depth == 2 && eq(name, "compatible")) {           /* a run of the same kind: counted */
        if (eq(v, last)) { reps++; continue; }
        if (reps) { put("    ... and "); num(reps); put(" more of these\n"); reps = 0; }
        put("  "); put(node); put(": "); put(v); put("\n"); lines++; last = v;
      }
      if (depth == 2 && eq(name, "stdout-path")) { put("  chosen stdout-path: "); put(v); put("\n"); lines++; }
    } else if (t == 4) continue;                      /* nothing */
    else break;                                       /* 9: the end */
  }
}

static const char* TYPES[] = { "reserved", "loader code", "loader data", "boot code", "boot data",
  "runtime code", "runtime data", "free", "unusable", "ACPI reclaim", "ACPI NVS", "device memory", "device ports", "pal code", "persistent" };
static u8 MAP[64 * 1024];

static void uart(const char* s) { volatile u32* d = (volatile u32*)0x09000000; for (; *s; s++) { if (*s == '\n') *d = '\r'; *d = (u8)*s; } }

u64 efi_main(void* image, systab* st) {
  ST = st;
  guid gg = {0x9042a9de, 0x23dc, 0x4a38, {0x96,0xfb,0x7a,0xde,0xd0,0x80,0x51,0x6a}};
  guid bg = {0x964e5b21, 0x6459, 0x11d2, {0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b}};
  guid dtg = {0xb1b621d5, 0xf19c, 0x41a5, {0x83,0x0b,0xd9,0x15,0x2c,0x69,0xaa,0xe0}};
  guid a2g = {0x8868e871, 0xe4f1, 0x11d3, {0xbc,0x22,0x00,0x80,0xc7,0x3c,0x88,0x81}};
  guid s3g = {0xf2fd1544, 0x9794, 0x4a2c, {0x99,0x2e,0xe5,0xbb,0xcf,0x20,0xe3,0x94}};
  BS(29)(0, 0, 0, 0);                       /* the firmware's watchdog off */
  put("NEos UEFI probe\nfirmware: ");
  { char b[64]; int i = 0; for (u16* v = st->vendor; v && *v && i < 63; v++) b[i++] = (char)*v; b[i] = 0; put(b); }
  put(" rev "); hex(st->rev); put(", UEFI "); num(st->hdr[1] >> 16 & 0xffff); put("."); num((st->hdr[1] & 0xffff) / 10); put("\n");

  gop* g = 0; u32* fb = 0; u32 W = 0, H = 0, S = 0;
  if (BS(37)(&gg, 0, &g) == 0 && g) {
    gop_info* in = g->mode->info; W = in->hres; H = in->vres; S = in->stride; fb = (u32*)g->mode->fb;
    put("screen: "); num(W); put("x"); num(H); put(" stride "); num(S); put(" format "); num(in->fmt);
    put(" modes "); num(g->mode->maxmode); put(" framebuffer "); hex(g->mode->fb); put("\n");
    if (in->fmt > 1) { put("  no direct framebuffer (Blt only)\n"); fb = 0; }
    if (fb) for (u32 y = 0; y < H; y++) for (u32 x = 0; x < W; x++) fb[y * S + x] = 0x262626;
  } else put("screen: no GOP\n");

  u64 n = 0; void** hs = 0;
  if (BS(36)(2, &bg, 0, &n, &hs) == 0) {
    put("disks (Block I/O handles): "); num(n); put("\n");
    for (u64 i = 0; i < n; i++) {
      blockio* b = 0;
      if (BS(16)(hs[i], &bg, &b) || !b) continue;
      put("  "); num(i); put(": block "); num(b->m->bsize); put(", blocks "); num(b->m->last + 1);
      put(b->m->logical ? ", a partition" : ", whole disk"); put(", media "); num(b->m->id); put(", align "); num(b->m->align); put("\n");
      if (!b->m->logical && b->m->present) {
        static u8 sec[4096] __attribute__((aligned(4096)));
        u64 r = b->read(b, b->m->id, (u64)0, (u64)b->m->bsize, sec);
        put("     sector 0: "); if (r) { put("failed "); hex(r); } else put("read"); put(", ends "); hex(sec[510]); put(" "); hex(sec[511]); put("\n");
      }
    }
  } else put("disks: none\n");

  put("firmware tables: "); num(st->ntab); put("\n");
  for (u64 i = 0; i < st->ntab; i++) {
    cfgtab* t = &st->tab[i];
    if (same(&t->g, &dtg)) { put(" device tree at "); hex((u64)t->table); put("\n"); fdt((const u8*)t->table); }
    else if (same(&t->g, &a2g)) { put(" ACPI 2.0 at "); hex((u64)t->table); put("\n"); }
    else if (same(&t->g, &s3g)) { put(" SMBIOS 3 at "); hex((u64)t->table); put("\n"); }
    else { put(" other "); hex(t->g.a); put("\n"); }
  }

  u64 size = sizeof MAP, key = 0, ds = 0; u32 dv = 0;
  if (BS(4)(&size, MAP, &key, &ds, &dv)) { put("memory map: failed\n"); for (;;) BS(28)(1000000); }
  u64 pages[16] = {0}, big = 0, bigat = 0, cnt = size / ds;
  for (u64 i = 0; i < cnt; i++) {
    memdesc* d = (memdesc*)(MAP + i * ds); u32 t = d->type < 15 ? d->type : 0;
    pages[t] += d->pages;
    if (t == 7 && d->pages > big) big = d->pages, bigat = d->phys;
  }
  put("memory map: "); num(cnt); put(" pieces\n");
  for (int t = 0; t < 15; t++) if (pages[t]) { put("  "); put(TYPES[t]); put(": "); num(pages[t] * 4 / 1024); put(" MB ("); num(pages[t]); put(" pages)\n"); }
  put("  largest free piece: "); num(big * 4 / 1024); put(" MB at "); hex(bigat); put("\n");
  u64 after = pages[7] + pages[1] + pages[2] + pages[3] + pages[4];
  put("  NEos's after taking over (free + loader + boot services): "); num(after * 4 / 1024); put(" MB\n");

  put("taking over (ExitBootServices)...\n");
  u64 r = 1;
  for (int tries = 0; tries < 4 && r; tries++) {        /* the map may change: ask again */
    size = sizeof MAP;
    if (BS(4)(&size, MAP, &key, &ds, &dv)) break;
    r = BS(26)(image, key);
  }
  if (r) { put("ExitBootServices failed "); hex(r); put("\n"); for (;;); }
  /* From here the firmware is gone: no ConOut, no Stall. Our own code only. */
  uart("[neos] the firmware is gone: NEos alone (ExitBootServices ok)\n");
  u64 hz; __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(hz));
  for (u32 k = 0; k < 8 && fb; k++) {
    u64 t0, t1; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(t0));
    do __asm__ volatile("mrs %0, cntvct_el0" : "=r"(t1)); while (t1 - t0 < hz / 8);
    u32 c = k & 1 ? 0xe85a3a : 0x3a6ee8;
    for (u32 y = H / 3; y < H * 2 / 3; y++) for (u32 x = W * k / 8; x < W * (k + 1) / 8; x++) fb[y * S + x] = c;
  }
  uart(fb ? "[neos] drew 8 bars on the firmware's screen by itself, timer " : "[neos] no screen to draw on, timer ");
  { char b[24]; int i = 23; b[i] = 0; u64 v = hz; do b[--i] = '0' + v % 10, v /= 10; while (v); uart(b + i); }
  uart(" Hz\n[neos] probe done\n");
  for (;;) __asm__ volatile("wfi");
}
