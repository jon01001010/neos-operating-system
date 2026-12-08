/* test_universal.c: the shared behaviours (ONE PLACE PER BEHAVIOUR, "it
 * is all supposed to be universal") through the real parser and
 * interpreter, with the apps that use them:
 *   field.nb   a typed line: the cursor, Left/Right, Home/End, Backspace,
 *              Delete, Ctrl-U, hidden (stars), no blanks, the most
 *              characters, the shown window; then the same keys typed
 *              into the terminal, chat, wifi (password), send (the
 *              watch's address), settings (a value), the browser (an
 *              address) and repl
 *   list.nb    a list with a chosen item (when given)
 *   confirm.nb asking yes / no (when given)
 *   meter.nb   the rate clamps (pixels, card read/write, network
 *              in/out), built but not wired: off answers go ahead; on,
 *              an amount a second per module and kind, asked for more
 *              as memory is, the most, allowed, the HELD line
 *   openlist.nb the open windows (a hold on the badge): its rows from a
 *              stand-in desktop's table, a tap on a name brings that
 *              window to the front, more opens its parameter page,
 *              close closes it (never an unload)
 * A small stand-in for the kernel joins the modules: a call to a function
 * another module exports goes there, `buf`, `out` and `str` arguments
 * copied into the top of the callee's memory and back (all of an `out`
 * buffer, as the kernel's bridge). Footers are read from each file and
 * kept here (host_cas10_*); ~screen blocks are kept per module. Other host
 * functions answer 0.
 * usage: unitest DIR (the modules: DIR/field.nb, DIR/terminal.nb ...) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"

static int fails;
#define CHECK(c, msg) do { if (c) printf("  %-62s OK\n", msg); \
    else { printf("  %-62s FAILED\n", msg); fails++; } } while (0)

enum { T_I32, T_BUF, T_OUT, T_STR };
typedef struct { char name[64]; int np, ret, type[8]; } ext;
typedef struct { char k[40]; char v[200]; } kv;
typedef struct {
    char* src; nb_program* p; char name[64];
    ext ex[96]; int nex;
    char exports[160][64]; int nexp;
    kv foot[160]; int nfoot;
    char screen[40000]; int screen_n;
} module;
static module mods[16];
static int nmods;
typedef struct { module* m; ext* e; } bind_ctx;

static void rd(nb_program* p, uint32_t a, void* o, size_t n) { size_t g; nb_program_mem_read(p, a, o, n, &g); }
static void wr(nb_program* p, uint32_t a, const void* s, size_t n) { nb_program_mem_write(p, a, s, n); }
static void rds(nb_program* p, uint32_t a, char* o, int n) { rd(p, a, o, (size_t)n - 1); o[n - 1] = 0; }

static module* provider(const char* fn) {
    for (int i = 0; i < nmods; i++)
        for (int j = 0; j < mods[i].nexp; j++) if (!strcmp(mods[i].exports[j], fn)) return &mods[i];
    return NULL;
}
static module* by_name(const char* n) {
    for (int i = 0; i < nmods; i++) if (!strcmp(mods[i].name, n)) return &mods[i];
    return NULL;
}
static kv* foot(module* m, const char* k, int make) {
    for (int i = 0; i < m->nfoot; i++) if (!strcmp(m->foot[i].k, k)) return &m->foot[i];
    if (!make || m->nfoot >= 160) return NULL;
    kv* f = &m->foot[m->nfoot++]; snprintf(f->k, sizeof f->k, "%s", k); f->v[0] = 0; return f;
}
static const char* foot_get(const char* mod, const char* k) {
    module* m = by_name(mod); kv* f = m ? foot(m, k, 0) : NULL; return f ? f->v : "";
}

static int call_into(module* to, const char* fn, int32_t* args, int n);
static int fake_ms;
static int api_asking, api_granted = -1, kmod_n = 30;
/* a stand-in desktop's open windows (desktop_win ...): name, kind, open */
typedef struct { const char* name; int kind, open; } dwin;
static dwin dwins[12] = { { "calc", 1, 1 }, { "openlist", 1, 1 }, { "face_digital", 0, 1 }, { "calc", 2, 1 }, { "sysinfo", 0, 1 } };
static int dwin_front = -1, dlist_closed;
static char deditor[64];
static int dwin_nth(int n) { for (int i = 0; i < 12; i++) if (dwins[i].open && n-- == 0) return i; return -1; }
static char unloaded[64];

/* the n-th number of a footer value, or the default */
static int foot_num(module* m, const char* k, int idx, int def) {
    kv* f = foot(m, k, 0);
    if (!f || !f->v[0]) return def;
    const char* s = f->v;
    for (int i = 0; i < idx; i++) { while (*s && *s != ' ') s++; while (*s == ' ') s++; }
    if (!*s || !((*s >= '0' && *s <= '9') || *s == '-')) return def;
    return atoi(s);
}

static int h_bridge(void* u, int32_t* st, int* sp) {
    bind_ctx* c = u; ext* e = c->e;
    *sp -= e->np;
    int32_t* a = st + *sp;
    int32_t v = 0;
    nb_program* from = c->m->p;
    char s1[64] = { 0 }, s2[64] = { 0 };
    if (!strncmp(e->name, "host_cas10_", 11) || !strcmp(e->name, "host_providers") || !strcmp(e->name, "host_data_write"))
        rds(from, (uint32_t)a[0], s1, 64);
    if (!strcmp(e->name, "host_providers")) {
        v = provider(s1) != NULL || !strncmp(s1, "api_", 4);
    } else if (!strcmp(e->name, "host_cas10_num") || !strcmp(e->name, "host_cas10_get")) {
        module* m = by_name(s1); rds(from, (uint32_t)a[1], s2, 64);
        v = !strcmp(e->name, "host_cas10_num") ? (m ? foot_num(m, s2, a[2], a[3]) : a[3])
                                                : (m ? foot_num(m, s2, 0, a[2]) : a[2]);
    } else if (!strcmp(e->name, "host_cas10_str")) {
        module* m = by_name(s1); rds(from, (uint32_t)a[1], s2, 64);
        kv* f = m ? foot(m, s2, 0) : NULL;
        if (f) { int n = (int)strlen(f->v); if (n >= a[3]) n = a[3] - 1; wr(from, (uint32_t)a[2], f->v, (size_t)n); wr(from, (uint32_t)a[2] + (uint32_t)n, "", 1); v = n; }
        else v = -1;
    } else if (!strcmp(e->name, "host_cas10_set") || !strcmp(e->name, "host_cas10_put")) {
        module* m = by_name(s1); rds(from, (uint32_t)a[1], s2, 64);
        kv* f = m ? foot(m, s2, 1) : NULL;
        if (f) { if (!strcmp(e->name, "host_cas10_set")) snprintf(f->v, sizeof f->v, "%d", a[2]); else rds(from, (uint32_t)a[2], f->v, sizeof f->v); }
    } else if (!strcmp(e->name, "host_data_write")) {
        char b[32] = { 0 }; rds(from, (uint32_t)a[1], b, 32);
        module* m = by_name(s1);
        if (m && b[0] == '~' && a[3] >= 0 && a[3] < (int)sizeof m->screen) { rd(from, (uint32_t)a[2], m->screen, (size_t)a[3]); m->screen[a[3]] = 0; m->screen_n = a[3]; }
        v = a[3];
    } else if (!strcmp(e->name, "host_time_ms")) { v = fake_ms;
    } else if (!strcmp(e->name, "host_data_read")) {
        v = -1;
    } else if (!strcmp(e->name, "api_asking")) { v = api_asking;
    } else if (!strcmp(e->name, "api_grant")) { api_granted = a[0]; api_asking = 0;
    } else if (!strcmp(e->name, "host_kmod_count")) { v = kmod_n;
    } else if (!strcmp(e->name, "host_kmod_name")) { char n[16]; snprintf(n, sizeof n, "mod%d", a[0]); wr(from, (uint32_t)a[1], n, strlen(n) + 1); v = (int)strlen(n);
    } else if (!strcmp(e->name, "host_kfn_count")) { v = 2;
    } else if (!strcmp(e->name, "host_mod_unload")) { rds(from, (uint32_t)a[0], unloaded, sizeof unloaded); kmod_n--; v = 0;
    } else if (!strcmp(e->name, "desktop_win")) { int i = dwin_nth(a[0]);
        if (i < 0) v = -1; else { wr(from, (uint32_t)a[1], dwins[i].name, strlen(dwins[i].name) + 1); v = dwins[i].kind; }
    } else if (!strcmp(e->name, "desktop_win_front")) { int i = dwin_nth(a[0]); dwin_front = i; v = i >= 0;
    } else if (!strcmp(e->name, "desktop_win_close")) { int i = dwin_nth(a[0]); if (i >= 0) dwins[i].open = 0; v = i >= 0;
    } else if (!strcmp(e->name, "desktop_open_editor")) { rds(from, (uint32_t)a[0], deditor, sizeof deditor); v = 0;
    } else if (!strcmp(e->name, "desktop_close")) { char n[64]; rds(from, (uint32_t)a[0], n, sizeof n);
        if (!strcmp(n, "openlist")) { dlist_closed = 1; dwins[1].open = 0; } v = 1;
    } else if (!strcmp(e->name, "wl_state")) { v = 2;
    } else if (!strcmp(e->name, "wl_net_count")) { v = 2;
    } else if (!strcmp(e->name, "wl_net_name")) { const char* n = a[0] ? "cafe" : "home"; wr(from, (uint32_t)a[1], n, 5); v = 4;
    } else if (!strcmp(e->name, "wl_net_rssi")) { v = -40 - a[0];
    } else if (!strcmp(e->name, "desktop_again")) { static int k; v = ++k;
    } else if (!strcmp(e->name, "defaults_count")) { v = 1;
    } else if (!strcmp(e->name, "defaults_key")) { wr(from, (uint32_t)a[1], "label_color", 12); v = 11;
    } else if (!strcmp(e->name, "defaults_value")) { kv* f = foot(&mods[0], "~defval", 1); if (!f->v[0]) strcpy(f->v, "236 240 252");
        wr(from, (uint32_t)a[1], f->v, strlen(f->v) + 1); v = (int)strlen(f->v);
    } else if (!strcmp(e->name, "defaults_set")) { kv* f = foot(&mods[0], "~defval", 1); rds(from, (uint32_t)a[1], f->v, sizeof f->v);
    } else {
        module* to = provider(e->name);
        if (to && to != c->m) {
            uint32_t at = (uint32_t)nb_program_mem_size(to->p) - 16384;
            int32_t args[8]; uint32_t back_to[8] = { 0 }, back_at[8] = { 0 }, back_n[8] = { 0 };
            static uint8_t tmp[4096];
            for (int i = 0; i < e->np; i++) {
                args[i] = a[i];
                if (e->type[i] == T_I32) continue;
                int len = e->type[i] == T_STR ? 0 : a[i + 1];
                if (e->type[i] == T_STR) { rd(from, (uint32_t)a[i], tmp, 4095); tmp[4095] = 0; len = (int)strlen((char*)tmp) + 1; }
                else { if (len > 4096) len = 4096; if (len < 0) len = 0; if (e->type[i] == T_BUF) rd(from, (uint32_t)a[i], tmp, (size_t)len); }
                if (e->type[i] == T_OUT) { memset(tmp, 0, (size_t)len); back_to[i] = (uint32_t)a[i]; back_at[i] = at; back_n[i] = (uint32_t)len; }
                wr(to->p, at, tmp, (size_t)len);
                args[i] = (int32_t)at; at += 4096;
            }
            v = call_into(to, e->name, args, e->np);
            for (int i = 0; i < e->np; i++)
                if (back_n[i]) { rd(to->p, back_at[i], tmp, back_n[i]); wr(from, back_to[i], tmp, back_n[i]); }
        }
    }
    if (e->ret) st[(*sp)++] = v;
    return 0;
}

static int call_into(module* to, const char* fn, int32_t* args, int n) {
    nb_interp_opts o = { 0 }; o.instructions_max = 500000000;
    nb_interp_result r = nb_interp_call(to->p, fn, args, n, &o);
    if (r.trapped) { printf("  trap in %s: %s\n", fn, o.trap_msg); fails++; }
    return r.value;
}

static char* slurp(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    char* s = malloc(1 << 21);
    size_t n = fread(s, 1, (1 << 21) - 1, f); s[n] = 0; fclose(f);
    return s;
}

static module* load(const char* dir, const char* file) {
    char path[512]; snprintf(path, sizeof path, "%s/%s", dir, file);
    char* src = slurp(path);
    if (!src) return NULL;
    module* m = &mods[nmods++];
    m->src = src;
    const char* nm = strstr(src, "// name: "); int k = 0;
    if (nm) for (nm += 9; nm[k] && nm[k] != '\n' && k < 63; k++) m->name[k] = nm[k];
    m->name[k] = 0;
    int in_foot = 0;
    for (const char* l = src; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL) {
        if (!strncmp(l, "// extern ", 10)) {
            ext* e = &m->ex[m->nex++];
            const char* q = l + 10;
            e->ret = strncmp(q, "void", 4) != 0;
            q = strchr(q, ' ') + 1; while (*q == ' ') q++;
            int j = 0; while (q[j] != '(') { e->name[j] = q[j]; j++; } e->name[j] = 0;
            q += j + 1;
            while (*q != ')') {
                while (*q == ' ' || *q == ',') q++;
                if (*q == ')') break;
                e->type[e->np++] = !strncmp(q, "buf", 3) ? T_BUF : !strncmp(q, "out", 3) ? T_OUT : !strncmp(q, "str", 3) ? T_STR : T_I32;
                while (*q != ',' && *q != ')') q++;
            }
        }
        if (!strncmp(l, "export func ", 12)) {
            int j = 0; const char* q = l + 12;
            while (q[j] && q[j] != ' ' && q[j] != '\n') { m->exports[m->nexp][j] = q[j]; j++; }
            m->exports[m->nexp++][j] = 0;
        }
        if (!strncmp(l, "// cas10:", 9)) in_foot = 1;
        else if (in_foot && !strncmp(l, "// ", 3)) {
            const char* c2 = strchr(l + 3, ':'), * e2 = strchr(l, '\n');
            if (c2 && (!e2 || c2 < e2)) {
                char key[40] = { 0 }; int kl = (int)(c2 - l - 3); if (kl > 39) kl = 39; memcpy(key, l + 3, (size_t)kl);
                kv* f = foot(m, key, 1);
                const char* v = c2 + 1; while (*v == ' ') v++;
                int vl = (int)((e2 ? e2 : v + strlen(v)) - v); if (vl > 199) vl = 199;
                memcpy(f->v, v, (size_t)vl); f->v[vl] = 0;
                while (vl > 0 && f->v[vl - 1] == ' ') f->v[--vl] = 0;
            }
        }
    }
    nb_host_binding* hb = calloc((size_t)m->nex + 1, sizeof *hb);
    for (int i = 0; i < m->nex; i++) {
        bind_ctx* c = calloc(1, sizeof *c); c->m = m; c->e = &m->ex[i];
        hb[i].name = m->ex[i].name; hb[i].n_params = m->ex[i].np; hb[i].returns = m->ex[i].ret;
        hb[i].fn = h_bridge; hb[i].user = c;
    }
    nb_module* pm = nb_parse(src, path);
    nb_bytecode* bc = nb_emit_bytecode(pm, 1);
    if (!bc) { printf("%s: emit failed\n", path); exit(1); }
    m->p = nb_program_link(bc, hb, m->nex);
    if (!m->p) { printf("%s: link failed\n", path); exit(1); }
    const nb_meta* meta = nb_module_meta(pm);
    nb_program_set_initial_pages(m->p, meta && meta->memory > 0 ? meta->memory : 1);
    { uint8_t z = 0; wr(m->p, 0, &z, 1); }
    return m;
}

static int key(module* m, const char* fn, int k) { int32_t a = k; return call_into(m, fn, &a, 1); }
static void keys(module* m, const char* fn, const char* s) { for (; *s; s++) key(m, fn, (unsigned char)*s); }
static void click(module* m, const char* fn, int col, int row) { int32_t a[2] = { col, row }; call_into(m, fn, a, 2); }
/* the screen with the field's cursor mark (byte 1) shown as | */
static const char* shown(module* m) {
    static char b[40000]; int i;
    for (i = 0; m->screen[i] && i < (int)sizeof b - 1; i++) b[i] = m->screen[i] == 1 ? '|' : m->screen[i];
    b[i] = 0; return b;
}
#define LEFT 4
#define RIGHT 3
#define HOME 256
#define END 257
#define DEL 262
#define BS 8

/* ── field.nb by itself: a field in its own memory ── */
static module* F;
static int fkey(int k) { int32_t a[5] = { 0, 80, 0, 80, k }; return call_into(F, "field_key", a, 5); }
static const char* ftext(void) { static char b[80]; rds(F->p, 16, b, 64); return b; }
static int fword(int at) { int32_t v = 0; rd(F->p, (uint32_t)at, &v, 4); return v; }
static const char* fshow(int width) {
    static char b[200]; int32_t a[5] = { 0, 80, 1024, 120, width };
    int n = call_into(F, "field_show", a, 5); rds(F->p, 1024, b, 120);
    for (int i = 0; i < n; i++) if (b[i] == 1) b[i] = '|';
    return b;
}
static void fput(const char* s, int max, int flags) {
    wr(F->p, 2048, s, strlen(s) + 1);
    int32_t a[5] = { 0, 80, 2048, max, flags }; call_into(F, "field_put", a, 5);
}

static void test_field(void) {
    puts("field: a typed line");
    fput("", 0, 0);
    for (const char* s = "hello"; *s; s++) fkey(*s);
    CHECK(!strcmp(ftext(), "hello") && fword(0) == 5 && fword(4) == 5, "typed: the text, the cursor at its end");
    CHECK(!strcmp(fshow(0), "hello|"), "shown with the cursor mark after it");
    fkey(LEFT); fkey(LEFT); fkey('X');
    CHECK(!strcmp(ftext(), "helXlo") && fword(4) == 4, "Left twice, then a character: inserted at the cursor");
    CHECK(!strcmp(fshow(0), "helX|lo"), "the mark where the cursor is");
    fkey(HOME); fkey(DEL);
    CHECK(!strcmp(ftext(), "elXlo") && fword(4) == 0, "Home, Delete: the first character gone");
    fkey(BS);
    CHECK(!strcmp(ftext(), "elXlo"), "Backspace at the start: nothing");
    fkey(END); fkey(BS); fkey(127);
    CHECK(!strcmp(ftext(), "elX") && fword(0) == 3, "End, Backspace (8 and 127): the last two gone");
    fkey(RIGHT);
    CHECK(fword(4) == 3, "Right at the end: stays");
    CHECK(fkey(13) == 2 && fkey(10) == 2 && fkey(27) == 3, "Enter says done, Esc says cancel");
    CHECK(fkey(1) == 0 && fkey(2) == 0 && fkey(9) == 0, "Up, Down, Tab: not a typing key (the caller's)");
    fkey(21);
    CHECK(fword(0) == 0 && fword(4) == 0 && !strcmp(ftext(), ""), "Ctrl-U: cleared");
    fput("secret", 10, 1);
    CHECK(!strcmp(fshow(0), "******|") && !strcmp(ftext(), "secret"), "hidden: stars, the text kept");
    for (const char* s = "abcdefgh"; *s; s++) fkey(*s);
    CHECK(fword(0) == 10 && !strcmp(ftext(), "secretabcd"), "at most the field's own most (10)");
    fput("a", 0, 2);
    fkey(' '); fkey('b');
    CHECK(!strcmp(ftext(), "ab"), "no blanks: a space is not taken");
    fput("abcdefghijklmnopqrstuvwxyz", 40, 0);
    CHECK(!strcmp(fshow(10), "...uvwxyz|"), "width 10: the end, around the cursor");
    fkey(HOME);
    CHECK(!strcmp(fshow(10), "|abcdef..."), "the cursor at the start: the start");
    fput("", 0, 0);
    for (int i = 0; i < 100; i++) fkey('x');
    CHECK(fword(0) == 63, "no most given: as much as the field holds (80 - 17)");
    /* a paste: the desktop types it a character at a time */
    fput("key: ", 0, 0);
    for (const char* s = "sk-ant-PASTED"; *s; s++) fkey(*s);
    CHECK(!strcmp(ftext(), "key: sk-ant-PASTED"), "a paste (paste_char, a key at a time) lands at the cursor");
}

static void test_apps(void) {
    module* m;
    if ((m = by_name("terminal"))) {
        puts("field in the terminal");
        call_into(m, "term_init", 0, 0);
        keys(m, "term_handle_key", "hlp");
        key(m, "term_handle_key", LEFT); key(m, "term_handle_key", LEFT); key(m, "term_handle_key", 'e');
        CHECK(strstr(shown(m), "he|lp") != NULL, "Left, Left, e: he|lp (the mark at the cursor)");
        key(m, "term_handle_key", END); key(m, "term_handle_key", ' '); key(m, "term_handle_key", 'x');
        key(m, "term_handle_key", BS);
        key(m, "term_handle_key", HOME); key(m, "term_handle_key", DEL); key(m, "term_handle_key", 'h');
        CHECK(strstr(shown(m), "h|elp ") != NULL, "End, space, x, Backspace, Home, Delete, h: h|elp");
        key(m, "term_handle_key", END); key(m, "term_handle_key", BS);
        key(m, "term_handle_key", 13);
        CHECK(strstr(shown(m), "help\n") && strstr(shown(m), "commands") != NULL, "Enter runs it");
        CHECK(shown(m)[strlen(shown(m)) - 1] == '|', "a new empty line, the cursor on it");
    }
    if ((m = by_name("chat"))) {
        puts("field in chat");
        keys(m, "chat_key", "helo");
        key(m, "chat_key", LEFT); key(m, "chat_key", 'l');
        call_into(m, "chat_tick", 0, 0);
        CHECK(strstr(shown(m), "> hell|o") != NULL, "Left, then a character: > hell|o");
        click(m, "chat_click", 2, 0);                 /* [ Key ] */
        keys(m, "chat_key", "sk-ant-abcdefghijklmnopqrstuvwxyz0123");
        call_into(m, "chat_tick", 0, 0);
        CHECK(strstr(shown(m), "Key, characters 37 ...") && strstr(shown(m), "wxyz0123|"), "key mode: the count and its end");
        key(m, "chat_key", 27);
        call_into(m, "chat_tick", 0, 0);
        CHECK(strstr(shown(m), "[ New ]  [ Stop ]  [ Key ]") && !strstr(shown(m), "wxyz"), "Esc leaves key mode, the key wiped");
    }
    if ((m = by_name("wifi"))) {
        puts("field in wifi (the password)");
        for (int i = 0; i < 6; i++) call_into(m, "wifi_tick", 0, 0);
        key(m, "wifi_key", 13);
        call_into(m, "wifi_tick", 0, 0);
        keys(m, "wifi_key", "pasword");
        for (int i = 0; i < 4; i++) key(m, "wifi_key", LEFT);
        key(m, "wifi_key", 's');
        call_into(m, "wifi_tick", 0, 0);
        CHECK(strstr(shown(m), "Password for home:\n****|****") != NULL, "stars, the mark where the cursor is");
        char pw[16] = { 0 }; rds(m->p, 14352, pw, 16);
        CHECK(!strcmp(pw, "password"), "the text: password");
        CHECK(!strcmp(foot_get("wifi", "keyboard"), "1"), "keyboard: 1 while it asks");
        key(m, "wifi_key", 27);
        call_into(m, "wifi_tick", 0, 0);
        rds(m->p, 14352, pw, 16);
        CHECK(!strstr(shown(m), "Password") && pw[0] == 0, "Esc: back to the list, the password wiped");
    }
    if ((m = by_name("send"))) {
        puts("field in send (the watch's address)");
        click(m, "send_click", 0, 1);
        keys(m, "send_key", "10.0.0.7");
        key(m, "send_key", HOME); key(m, "send_key", DEL); key(m, "send_key", '9');
        call_into(m, "send_tick", 0, 0);
        CHECK(strstr(shown(m), "[> Watch: 9|0.0.0.7 ]") != NULL, "Home, Delete, 9: in the button, the mark at the cursor");
        key(m, "send_key", 13);
        CHECK(!strcmp(foot_get("send", "watch"), "90.0.0.7"), "Enter keeps it in the footer");
        click(m, "send_click", 1, 4);
        keys(m, "send_key", "sk ant");
        call_into(m, "send_tick", 0, 0);
        CHECK(strstr(shown(m), "Claude key (Enter sends it, Esc cancels): *****| ]") != NULL, "the key: stars, no blanks");
        key(m, "send_key", 27);
    }
    if ((m = by_name("settings"))) {
        puts("field in settings (a value)");
        int32_t one = 1; wr(m->p, 36, &one, 4);       /* All defaults */
        call_into(m, "settings_tick", 0, 0);
        key(m, "settings_key", 13);
        key(m, "settings_key", HOME); key(m, "settings_key", DEL); key(m, "settings_key", DEL); key(m, "settings_key", DEL);
        keys(m, "settings_key", "200");
        call_into(m, "settings_tick", 0, 0);
        CHECK(strstr(shown(m), "[200| 240 252]") != NULL, "Enter, Home, Delete x3, 200: [200| 240 252]");
        key(m, "settings_key", 13);
        CHECK(!strcmp(foot(&mods[0], "~defval", 1)->v, "200 240 252"), "Enter sets the default");
    }
    if ((m = by_name("browser"))) {
        puts("field in the browser (an address)");
        keys(m, "web_key", "exmple.com");
        for (int i = 0; i < 8; i++) key(m, "web_key", LEFT);
        key(m, "web_key", 'a');
        CHECK(strstr(shown(m), "example.com") == NULL && strstr(shown(m), "exa|mple.com") != NULL, "Left x8, a: exa|mple.com");
        key(m, "web_key", ' ');
        CHECK(strstr(shown(m), "exa|mple.com") != NULL, "no blanks in an address");
        key(m, "web_key", 27);
        CHECK(strstr(shown(m), "mple.com") == NULL, "Esc: the address gone");
    }
    if ((m = by_name("repl"))) {
        puts("field in repl");
        call_into(m, "repl_init", 0, 0);
        keys(m, "repl_key", "abd");
        key(m, "repl_key", LEFT); key(m, "repl_key", 'c');
        CHECK(strstr(shown(m), "> abc|d") != NULL, "Left, c: > abc|d");
    }
}

/* ── list.nb: a list with a chosen item ── */
static void test_list(void) {
    module* L = by_name("list");
    if (!L) return;
    puts("list: the keys of every list");
#define LK(sel, n, k) (call_into(L, "list_key", (int32_t[]){ sel, n, k }, 3))
    CHECK(LK(3, 10, 1) == 2 && LK(3, 10, 2) == 4, "Up, Down: one before, one after");
    CHECK(LK(0, 10, 1) == 0 && LK(9, 10, 2) == 9, "at either end it stops");
    CHECK(LK(5, 10, HOME) == 0 && LK(5, 10, END) == 9, "Home, End: the first, the last");
    CHECK(LK(5, 30, 258) == 0 && LK(5, 30, 259) == 13 && LK(25, 30, 259) == 29, "Page Up / Down: 8 (footer page), stopping at the ends");
    CHECK(LK(5, 10, 13) == -2 && LK(5, 10, 10) == -2 && LK(5, 10, 27) == -3, "Enter takes it, Esc goes back");
    CHECK(LK(5, 10, 'a') == -1 && LK(5, 10, LEFT) == -1, "a letter, Left: the caller's");
    CHECK(LK(0, 0, 2) == 0, "an empty list: nothing chosen moves");
    strcpy(foot(L, "wrap", 1)->v, "1");
    CHECK(LK(0, 10, 1) == 9 && LK(9, 10, 2) == 0, "footer wrap 1: round from the ends");
    strcpy(foot(L, "wrap", 1)->v, "0");
    int32_t t1[3] = { 5, 2, 10 }, t2[3] = { 1, 2, 10 }, t3[3] = { 12, 2, 10 };
    CHECK(call_into(L, "list_tap", t1, 3) == 3 && call_into(L, "list_tap", t2, 3) == -1 && call_into(L, "list_tap", t3, 3) == -1,
          "a tap: the item on that line, none above or below");
    module* m;
    if ((m = by_name("wifi"))) {
        puts("list in wifi");
        key(m, "wifi_key", 2);
        call_into(m, "wifi_tick", 0, 0);
        CHECK(strstr(shown(m), "[> cafe") && strstr(shown(m), "[ home"), "Down: the second network chosen ([> cafe ...])");
        key(m, "wifi_key", 2);
        call_into(m, "wifi_tick", 0, 0);
        CHECK(strstr(shown(m), "[> cafe") != NULL, "Down on the last: stays");
        key(m, "wifi_key", HOME); key(m, "wifi_key", 13);
        call_into(m, "wifi_tick", 0, 0);
        CHECK(strstr(shown(m), "Password for home") != NULL, "Home, Enter: the first one's password asked");
        key(m, "wifi_key", 2);
        call_into(m, "wifi_tick", 0, 0);
        CHECK(strstr(shown(m), "Password for cafe") != NULL, "Down while asking: the next network");
        key(m, "wifi_key", 27);
        click(m, "wifi_click", 0, 5);
        call_into(m, "wifi_tick", 0, 0);
        CHECK(strstr(shown(m), "Password for home") != NULL, "a tap on the first network's line chooses it");
        key(m, "wifi_key", 27);
    }
    if ((m = by_name("settings"))) {
        puts("list in settings");
        int32_t zero = 0; wr(m->p, 36, &zero, 4);       /* the first page */
        call_into(m, "settings_tick", 0, 0);
        for (int i = 0; i < 30; i++) key(m, "settings_key", 2);
        call_into(m, "settings_tick", 0, 0);
        CHECK(strstr(shown(m), "[> All defaults ]") && strstr(shown(m), "[ Wifi ]"), "Down past the end: the last button chosen, marked");
        key(m, "settings_key", 13);
        call_into(m, "settings_tick", 0, 0);
        CHECK(strstr(shown(m), "> label_color") != NULL, "Enter: All defaults, its row chosen");
        key(m, "settings_key", 27);
        call_into(m, "settings_tick", 0, 0);
        CHECK(strstr(shown(m), "[> All defaults ]") != NULL, "Esc: back to the first page");
    }
}

/* ── confirm.nb: asking yes / no ── */
static void test_confirm(void) {
    module* C = by_name("confirm");
    if (!C) return;
    puts("confirm: one way to answer");
    { uint32_t at = 8192; int32_t a[2] = { (int32_t)at, 100 }; char b[100];
      int n = call_into(C, "confirm_line", a, 2); rds(C->p, at, b, 100);
      CHECK(n == 15 && !strcmp(b, "[ Yes ]  [ No ]"), "the answer row: [ Yes ]  [ No ]"); }
    CHECK(key(C, "confirm_key", 'y') == 1 && key(C, "confirm_key", 'Y') == 1 && key(C, "confirm_key", 13) == 1, "y, Y, Enter: yes");
    CHECK(key(C, "confirm_key", 'n') == 0 && key(C, "confirm_key", 'N') == 0 && key(C, "confirm_key", 27) == 0, "n, N, Esc: no");
    CHECK(key(C, "confirm_key", 'x') == -1 && key(C, "confirm_key", 2) == -1, "another key: no answer");
    CHECK(key(C, "confirm_tap", 0) == 1 && key(C, "confirm_tap", 1) == 0 && key(C, "confirm_tap", 2) == -1, "a tap: the first button yes, the second no, a third the asker's");
    { const char* w[] = { "yes", "YES", "y", "no", "N", "maybe", "yesno" }; int want[] = { 1, 1, 1, 0, 0, -1, -1 }, ok = 1;
      for (int i = 0; i < 7; i++) { wr(C->p, 9000, w[i], strlen(w[i]) + 1); int32_t a = 9000; ok &= call_into(C, "confirm_word", &a, 1) == want[i]; }
      CHECK(ok, "typed words: yes, y (any case) / no, n; else none"); }
    strcpy(foot(C, "yes_text", 1)->v, "Allow");
    { int32_t a[2] = { 8192, 100 }; char b[100]; call_into(C, "confirm_line", a, 2); rds(C->p, 8192, b, 100);
      CHECK(!strcmp(b, "[ Allow ]  [ No ]"), "footer yes_text: every question's button changes"); }
    strcpy(foot(C, "yes_text", 1)->v, "Yes");
    module* m;
    if ((m = by_name("wifi"))) {
        puts("confirm in wifi (forget the saved network)");
        strcpy(foot(m, "saved_ssid", 1)->v, "home");
        strcpy(foot(m, "saved_key", 1)->v, "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff");
        call_into(m, "wifi_tick", 0, 0);
        CHECK(strstr(shown(m), "[ Forget saved: home ]") != NULL, "the saved network's button");
        click(m, "wifi_click", 0, 7);
        call_into(m, "wifi_tick", 0, 0);
        CHECK(strstr(shown(m), "Forget home?") && strstr(shown(m), "[ Yes ]  [ No ]") && foot_get("wifi", "saved_ssid")[0], "a tap asks first: Forget home? [ Yes ] [ No ]");
        key(m, "wifi_key", 'n');
        call_into(m, "wifi_tick", 0, 0);
        CHECK(strstr(shown(m), "[ Forget saved: home ]") && foot_get("wifi", "saved_ssid")[0], "n: kept");
        click(m, "wifi_click", 0, 7); call_into(m, "wifi_tick", 0, 0);
        click(m, "wifi_click", 0, 8);
        call_into(m, "wifi_tick", 0, 0);
        CHECK(!foot_get("wifi", "saved_ssid")[0] && !strstr(shown(m), "Forget"), "[ Yes ]: forgotten");
    }
    if ((m = by_name("tasks"))) {
        puts("confirm in tasks (unload a module)");
        call_into(m, "tasks_tick", 0, 0);
        CHECK(strstr(shown(m), "[> mod0]") && strstr(shown(m), "[mod29]"), "every module written, the chosen one marked");
        key(m, "tasks_key", END); key(m, "tasks_key", 1);
        call_into(m, "tasks_tick", 0, 0);
        CHECK(strstr(shown(m), "[> mod28]") != NULL, "End, Up: the list module's keys");
        key(m, "tasks_key", 'u'); call_into(m, "tasks_tick", 0, 0);
        CHECK(strstr(shown(m), "Unload mod28?\n[ Yes ]  [ No ]") && !unloaded[0], "u asks: Unload mod28? [ Yes ] [ No ]");
        key(m, "tasks_key", 27); call_into(m, "tasks_tick", 0, 0);
        CHECK(!strstr(shown(m), "Unload mod28?") && !unloaded[0], "Esc: not unloaded");
        key(m, "tasks_key", 'u'); key(m, "tasks_key", 'y');
        CHECK(!strcmp(unloaded, "mod28"), "u, y: unloaded");
        unloaded[0] = 0;
        click(m, "tasks_click", 0, 5);             /* line 5: mod2 */
        click(m, "tasks_click", 0, 1); call_into(m, "tasks_tick", 0, 0);
        CHECK(strstr(shown(m), "Unload mod2?") != NULL, "a tap on a module chooses it; [ Unload ] asks");
        click(m, "tasks_click", 0, 3);
        CHECK(!strcmp(unloaded, "mod2"), "[ Yes ]: unloaded");
    }
    if ((m = by_name("terminal"))) {
        puts("confirm in the terminal (the agent asks)");
        call_into(m, "term_init", 0, 0);
        uint32_t at = (uint32_t)nb_program_mem_size(m->p) - 16384;
        const char* q = "agent: allow?"; wr(m->p, at, q, strlen(q)); int32_t a[2] = { (int32_t)at, (int32_t)strlen(q) };
        call_into(m, "term_print", a, 2);
        q = "[ Yes ]  [ No ]"; wr(m->p, at, q, strlen(q)); a[1] = (int32_t)strlen(q);
        call_into(m, "term_print", a, 2);
        api_asking = 1; api_granted = -1;
        int row = 0; for (const char* t = m->screen; (t = strchr(t, '\n')) && strncmp(t + 1, "[ Yes ]", 7); t++) row++;
        row++;
        click(m, "term_click", 0, row - 1);
        CHECK(api_granted == -1, "a click on the question's line: nothing");
        click(m, "term_click", 1, row);
        CHECK(api_granted == 0 && strstr(shown(m), "\nagent no\n"), "a click on [ No ]: answered no, shown as typed");
        api_asking = 1;
        keys(m, "term_handle_key", "agent YES"); key(m, "term_handle_key", 13);
        CHECK(api_granted == 1, "typed agent YES (the confirm module's words): yes");
    }
}

/* ── openlist.nb: the open windows ── */
static void test_openlist(void) {
    module* m = by_name("openlist");
    if (!m) return;
    puts("openlist: the open windows (a hold on the NEos badge)");
    unloaded[0] = 0;
    call_into(m, "openlist_tick", 0, 0);
    CHECK(!strcmp(shown(m), "Open windows\n[> calc ]  [ ... ]  [ x ]\n[ face_digital ]  [ ... ]  [ x ]\n"
                            "[ calc parameters ]  [ ... ]  [ x ]\n[ sysinfo ]  [ ... ]  [ x ]"),
          "a row a window (its own left out): name, ... (more), x (close)");
    CHECK(foot_num(m, "button_fill", 0, 0) == 1, "button_fill 1: the name takes the room the short buttons leave");
    key(m, "openlist_key", 2); key(m, "openlist_key", 2); call_into(m, "openlist_tick", 0, 0);
    CHECK(strstr(shown(m), "[> calc parameters ]") != NULL, "Down, Down: the list module's keys");
    click(m, "openlist_click", 2, 2);                       /* face_digital's close */
    call_into(m, "openlist_tick", 0, 0);
    CHECK(!dwins[2].open && !dlist_closed && !strstr(shown(m), "face_digital") && !unloaded[0],
          "[ close ]: that window closed (no unload), the list stays");
    click(m, "openlist_click", 1, 3);                       /* sysinfo's more (now line 3) */
    CHECK(!strcmp(deditor, "sysinfo") && dlist_closed, "[ more ]: its parameter page, the list closes");
    dlist_closed = 0; dwins[1].open = 1;
    click(m, "openlist_click", 0, 2);                       /* calc parameters: the name */
    CHECK(dwin_front == 3 && dlist_closed, "a tap on a name: that window to the front, the list closes");
    dlist_closed = 0; dwins[1].open = 1;
    kv* f = foot(m, "name_row", 1); strcpy(f->v, "1");
    call_into(m, "openlist_tick", 0, 0);
    CHECK(strstr(shown(m), "\n[ sysinfo ]\n[ ... ]  [ x ]") != NULL, "name_row 1 (the watch): the name on a row of its own");
    click(m, "openlist_click", 1, 4);                       /* line 4: calc parameters' close */
    CHECK(!dwins[3].open && dwins[4].open, "name_row 1: a tap on the second row's close closes that window");
    key(m, "openlist_key", 27);
    CHECK(dlist_closed, "Esc: the list closes");
    strcpy(f->v, "0");
}


/* ── meter.nb: the rate clamps (built, not wired) ── */
static int mcall(module* V, const char* fn, const char* name, int a1, int a2, int na) {
    wr(V->p, 20000, name, strlen(name) + 1);
    int32_t a[3] = { 20000, a1, a2 };
    return call_into(V, fn, a, na);
}
static void set_foot(module* V, const char* k, const char* v) { snprintf(foot(V, k, 1)->v, 200, "%s", v); }
static void test_meter(void) {
    module* V = by_name("meter");
    if (!V) return;
    puts("meter: amounts a second, handed out as memory is");
    char held[300];
    #define HELDTXT() do { int32_t h[2] = { 21000, 300 }; call_into(V, "meter_held", h, 2); rds(V->p, 21000, held, 300); } while (0)
    int ok = 1;
    for (int k = 0; k < 5; k++) for (int i = 0; i < 20; i++) ok &= mcall(V, "meter_use", "game", k, 1 << 30, 3) == 1;
    CHECK(ok, "off (the default, every kind): everything goes ahead");
    set_foot(V, "on_pixels", "1"); set_foot(V, "start_pixels", "1000"); set_foot(V, "max_pixels", "3000");
    set_foot(V, "on_write", "1"); set_foot(V, "start_write", "500");
    fake_ms = 5000;
    CHECK(mcall(V, "meter_use", "game", 0, 400, 3) == 1 && mcall(V, "meter_use", "game", 0, 400, 3) == 1,
          "pixels on: two frames of 400 in 1000 a second paint");
    CHECK(mcall(V, "meter_use", "game", 0, 400, 3) == 0, "the third (1200 > 1000) is held");
    HELDTXT();
    CHECK(strstr(held, "HELD: game pixels") && strstr(held, "1000"), "the HELD line names it, the kind and its amount");
    CHECK(mcall(V, "meter_use", "game", 1, 1 << 30, 3) == 1, "read is still off: goes ahead");
    CHECK(mcall(V, "meter_use", "game", 2, 300, 3) == 1 && mcall(V, "meter_use", "game", 2, 300, 3) == 0,
          "write on: 300 + 300 bytes in 500 a second, the second held");
    CHECK(mcall(V, "meter_use", "other", 0, 400, 3) == 1, "another module has its own amount");
    fake_ms = 6000;
    CHECK(mcall(V, "meter_use", "game", 0, 400, 3) == 1 && mcall(V, "meter_use", "game", 2, 300, 3) == 1,
          "the next second both go again");
    fake_ms = 7000;
    CHECK(mcall(V, "meter_use", "game", 0, 100000, 3) == 1, "a second's first use always goes (never stuck)");
    CHECK(mcall(V, "meter_ask", "game", 0, 2000, 3) == 2000 && mcall(V, "meter_got", "game", 0, 0, 2) == 2000,
          "asks for more under the most: given");
    CHECK(mcall(V, "meter_ask", "game", 0, 5000, 3) == 3000, "asks past the most: given the most");
    HELDTXT();
    CHECK(strstr(held, "game asked for 5000 pixels") && strstr(held, "3000 allowed"), "and the HELD line says so");
    CHECK(mcall(V, "meter_got", "game", 1, 0, 2) == 1048576, "an unasked kind has its default start (read 1 MB/s)");
    CHECK(mcall(V, "meter_allow", "game", 0, 0, 1) == 1 && !strcmp(foot_get("meter", "allowed"), "game"),
          "the person allows it: kept in the footer");
    mcall(V, "meter_allow", "racer", 0, 0, 1);
    CHECK(!strcmp(foot_get("meter", "allowed"), "game racer"), "a second one joins the list");
    CHECK(mcall(V, "meter_ask", "game", 0, 5000, 3) == 5000 && mcall(V, "meter_ask", "racer", 4, 9999999, 3) == 9999999,
          "allowed ones get what they ask, any kind");
    CHECK(mcall(V, "meter_ask", "gam", 0, 5000, 3) == 3000, "a name only part of an allowed one is not allowed");
    CHECK(mcall(V, "meter_use", "game", 9, 5, 3) == 1, "an unknown kind goes ahead");
    set_foot(V, "on_pixels", "0"); set_foot(V, "on_write", "0");
}

int main(int argc, char** argv) {
    if (argc < 2) { puts("usage: unitest MODULE_DIR"); return 2; }
    const char* d = argv[1];
    F = load(d, "field.nb");
    load(d, "terminal.nb"); load(d, "chat.nb"); load(d, "wifi.nb"); load(d, "send.nb");
    load(d, "settings.nb"); load(d, "browser.nb"); load(d, "repl.nb");
    load(d, "list.nb"); load(d, "confirm.nb"); load(d, "tasks.nb"); load(d, "openlist.nb"); load(d, "meter.nb");
    test_field();
    test_apps();
    test_list();
    test_confirm();
    test_openlist();
    test_meter();
    printf("%s\n", fails ? "SOME CHECKS FAILED" : "universal: all checks pass");
    return fails != 0;
}
