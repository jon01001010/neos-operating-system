/* test_browser.c: browser.nb's HTML reader through the real parser and
 * interpreter: a sample page in, its text and links out. The links are
 * made absolute by http.nb (http_resolve), run beside it, its calls
 * bridged as the kernel does (str and out buffers in its top 16 KB).
 * usage: browsertest modules/shell/browser.nb modules/shell/http.nb */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"

static int fails;
#define CHECK(c, msg) do { if (c) printf("  %-58s OK\n", msg); \
    else { printf("  %-58s FAILED\n", msg); fails++; } } while (0)

typedef struct { int np, ret; char name[64]; char type[8]; } shape;
static int stub(void* u, int32_t* st, int* sp) { shape* s = u; *sp -= s->np; if (s->ret) st[(*sp)++] = 0; return 0; }
/* host_cas10_get(mod, key, default): the default (the footer as it ships) */
static int cas_get(void* u, int32_t* st, int* sp) { (void)u; *sp -= 3; st[*sp] = st[*sp + 2]; (*sp)++; return 0; }

static nb_program* P;
static nb_program* H;          /* http.nb */
static char asked[600];        /* the address the last http_begin was given */
static void cp(nb_program* to, uint32_t ta, nb_program* from, uint32_t fa, size_t n) {
    static uint8_t b[4096]; size_t g = 0; if (n > 4096) n = 4096;
    nb_program_mem_read(from, fa, b, n, &g); nb_program_mem_write(to, ta, b, n);
}
/* a call to http_*: buffers into http's top 16 KB, out buffers back */
static int bridge(void* u, int32_t* st, int* sp) {
    shape* s = u;
    *sp -= s->np;
    int32_t* a = st + *sp, b[8];
    uint32_t at = (uint32_t)nb_program_mem_size(H) - 16384, back[8] = { 0 }, from[8] = { 0 };
    for (int i = 0; i < s->np; i++) {
        b[i] = a[i];
        if (s->type[i] == 's') {
            uint8_t c = 1; uint32_t n = 0; size_t g;
            while (c && n < 4095) { nb_program_mem_read(P, (uint32_t)a[i] + n, &c, 1, &g); n++; }
            cp(H, at, P, (uint32_t)a[i], n);
            if (!strcmp(s->name, "http_begin") && i == 1) {
                size_t g2; memset(asked, 0, sizeof asked);
                nb_program_mem_read(P, (uint32_t)a[i], (uint8_t*)asked, n < 599 ? n : 599, &g2);
            }
        } else if (s->type[i] == 'b') cp(H, at, P, (uint32_t)a[i], (size_t)a[i + 1]);
        else if (s->type[i] == 'o') { back[i] = at; from[i] = (uint32_t)a[i]; }
        else continue;
        b[i] = (int32_t)at; at += 4096;
    }
    nb_interp_opts o = { 0 }; o.instructions_max = 200000000;
    nb_interp_result r = nb_interp_call(H, s->name, b, s->np, &o);
    if (r.trapped) { printf("  trap in %s: %s\n", s->name, o.trap_msg); fails++; }
    for (int i = 0; i < s->np; i++) if (back[i]) cp(P, from[i], H, back[i], (size_t)a[i + 1]);
    if (s->ret) st[(*sp)++] = r.value;
    return 0;
}
/* the button whose text starts with lab: its line and its place in that
 * row (as winedit gives a tap on it); 0 if not found */
static int find_btn(const char* pg, const char* lab, int* row, int* item) {
    int r = 0, it = 0;
    for (const char* q = pg; *q; q++) {
        if (*q == '\n') { r++; it = 0; continue; }
        if (*q == '[') { if (!strncmp(q, lab, strlen(lab))) { *row = r; *item = it; return 1; } it++; }
    }
    return 0;
}
static const char* src;
static uint32_t K(const char* name) {
    char pat[64]; snprintf(pat, sizeof pat, "\nconst %s ", name);
    const char* p = strstr(src, pat);
    if (!p) { printf("no const %s\n", name); exit(1); }
    return (uint32_t)strtoul(p + strlen(pat), 0, 0);
}
static int call(const char* fn, int32_t* a, int n) {
    nb_interp_opts o = { 0 }; o.instructions_max = 2000000000;
    nb_interp_result r = nb_interp_call(P, fn, a, n, &o);
    if (r.trapped) { printf("  trap in %s: %s\n", fn, o.trap_msg); fails++; }
    return r.value;
}

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    FILE* f = fopen(argv[1], "rb"); static char s[1 << 22]; size_t n = fread(s, 1, sizeof s - 1, f); s[n] = 0; fclose(f);
    src = s;
    /* every extern a stub */
    static nb_host_binding hb[64]; static shape sh[64]; int nh = 0;
    for (const char* l = s; (l = strstr(l, "\n// extern ")); l++) {
        const char* q = l + 11; int ret = strncmp(q, "void", 4) != 0;
        q = strchr(q, ' ') + 1;
        char* name = calloc(1, 64); int k = 0; while (q[k] != '(') { name[k] = q[k]; k++; }
        int np = 0; const char* r = q + k + 1; if (*r != ')') { np = 1; for (; *r != ')'; r++) if (*r == ',') np++; }
        sh[nh].np = np; sh[nh].ret = ret; snprintf(sh[nh].name, 64, "%s", name);
        r = q + k + 1;
        for (int i = 0; i < np; i++) {
            while (*r == ' ' || *r == ',') r++;
            sh[nh].type[i] = !strncmp(r, "str", 3) ? 's' : !strncmp(r, "buf", 3) ? 'b' : !strncmp(r, "out", 3) ? 'o' : 'i';
            while (*r != ',' && *r != ')') r++;
        }
        hb[nh] = (nb_host_binding){ name, np, ret, !strcmp(name, "host_cas10_get") ? cas_get : strncmp(name, "http_", 5) ? stub : bridge, &sh[nh] }; nh++;
    }
    if (argc < 3) { puts("usage: browsertest browser.nb http.nb"); return 2; }
    {
        FILE* g = fopen(argv[2], "rb"); static char hs[1 << 20]; size_t k = fread(hs, 1, sizeof hs - 1, g); hs[k] = 0; fclose(g);
        static nb_host_binding hb2[64]; static shape sh2[64]; int n2 = 0;
        for (const char* l = hs; (l = strstr(l, "\n// extern ")); l++) {
            const char* q = strchr(l + 11, ' ') + 1; char* nm = calloc(1, 64); int j = 0;
            while (q[j] != '(') { nm[j] = q[j]; j++; }
            const char* r = q + j + 1; int np = 0; if (*r != ')') { np = 1; for (; *r != ')'; r++) if (*r == ',') np++; }
            sh2[n2].np = np; sh2[n2].ret = 1;
            hb2[n2] = (nb_host_binding){ nm, np, 1, stub, &sh2[n2] }; n2++;
        }
        nb_module* hm = nb_parse(hs, argv[2]);
        H = nb_program_link(nb_emit_bytecode(hm, 1), hb2, n2);
        if (!H) { puts("http: link failed"); return 1; }
        nb_program_set_initial_pages(H, nb_module_meta(hm)->memory);
        nb_interp_opts o = { 0 }; nb_interp_call(H, "http_ready", NULL, 0, &o);   /* its memory */
    }
    nb_module* m = nb_parse(s, argv[1]);
    nb_bytecode* bc = nb_emit_bytecode(m, 1);
    P = nb_program_link(bc, hb, nh);
    if (!P) { puts("link failed"); return 1; }
    nb_program_set_initial_pages(P, nb_module_meta(m)->memory);
    const char* url = "http://example.org/docs/index.html";
    if (argc > 4 && !strcmp(argv[3], "--page")) {
        /* a saved page, offline, through the module: its text, and every
         * link it has reachable as a button (navigation kept) */
        FILE* pf = fopen(argv[4], "rb"); if (!pf) { puts("no page"); return 2; }
        static char pgs[0x400000]; size_t fl = fread(pgs, 1, sizeof pgs - 1, pf), pl = 0; fclose(pf);
        call("web_key", (int32_t[]){ 0 }, 1);
        nb_program_mem_write(P, K("URLB"), (const uint8_t*)url, strlen(url) + 1);
        /* in pieces, as fetch takes them from the network */
        uint32_t v = 0;
        nb_program_mem_write(P, K("S_SQ"), (const uint8_t*)&v, 4);
        nb_program_mem_write(P, K("S_SQD"), (const uint8_t*)&v, 4);
        for (size_t o = 0; o < fl && pl + 4000 < 0x80000; o += 4000) {
            size_t r = fl - o < 4000 ? fl - o : 4000;
            nb_program_mem_write(P, K("RESP") + pl, (const uint8_t*)pgs + o, r);
            pl = (size_t)call("resp_take", (int32_t[]){ (int32_t)pl, (int32_t)r }, 2);
        }
        { uint8_t z = 0; nb_program_mem_write(P, K("RESP") + pl, &z, 1); }
        v = (uint32_t)pl; nb_program_mem_write(P, K("S_RESPN"), (const uint8_t*)&v, 4);
        v = 0; nb_program_mem_write(P, K("S_PLAIN"), (const uint8_t*)&v, 4);
        nb_program_mem_write(P, K("S_TITLEN"), (const uint8_t*)&v, 4);
        call("layout", (int32_t[]){ (int32_t)pl }, 1);
        size_t g; uint32_t n = 0, nl = 0, no = 0, np = 0;
        nb_program_mem_read(P, K("S_OUTN"), (uint8_t*)&n, 4, &g);
        nb_program_mem_read(P, K("S_NLINK"), (uint8_t*)&nl, 4, &g);
        nb_program_mem_read(P, K("S_NORD"), (uint8_t*)&no, 4, &g);
        nb_program_mem_read(P, K("S_NPIC"), (uint8_t*)&np, 4, &g);
        static char out[200000]; if (n > sizeof out - 1) n = sizeof out - 1;
        nb_program_mem_read(P, K("PAGE2"), (uint8_t*)out, n, &g); out[n] = 0;
        if (argc > 5) { uint32_t me = 0; nb_program_mem_read(P, K("S_MAINE"), (uint8_t*)&me, 4, &g); printf("main ends at %u\n", me); printf("%s\n----\n", out); }
        static int32_t ord[1024]; nb_program_mem_read(P, K("ORD"), (uint8_t*)ord, no * 4, &g);
        static char seen[256]; memset(seen, 0, sizeof seen);
        int brk = 0; for (char* q = out; *q; q++) if (*q == '[' ) brk++;
        for (uint32_t i = 0; i < no; i++) if (ord[i] >= 1 && ord[i] <= 255) seen[ord[i]] = 1;
        if (argc > 5) for (uint32_t i = 0; i < no; i++) { uint8_t ln = 0; char u[256] = { 0 }; if (ord[i] >= 1) { nb_program_mem_read(P, K("LINKS") + (ord[i] - 1) * 256, &ln, 1, &g); nb_program_mem_read(P, K("LINKS") + (ord[i] - 1) * 256 + 1, (uint8_t*)u, ln, &g); } printf("  ord %u: %d %s\n", i, ord[i], u); }
        int miss = 0; uint32_t pics_in_link = 0;
        for (uint32_t i = 0; i < np; i++) { int32_t lk = 0; nb_program_mem_read(P, K("PICS") + i * K("PIC_SZ") + K("P_LINK"), (uint8_t*)&lk, 4, &g); if (lk > 0 && lk <= 255) { seen[lk] = 1; pics_in_link++; } }
        for (uint32_t i = 1; i <= nl && i < 256; i++) if (!seen[i]) { miss++; if (miss <= 5) { uint8_t ln = 0; char u[256] = { 0 }; nb_program_mem_read(P, K("LINKS") + (i - 1) * 256, &ln, 1, &g); nb_program_mem_read(P, K("LINKS") + (i - 1) * 256 + 1, (uint8_t*)u, ln, &g); printf("  not reachable: link %u %s\n", i, u); } }
        printf("  %s: %u bytes, %u links and controls, %u buttons ([ %d on the page), %u pictures (%u linked), %d not reachable\n",
               argv[4], (unsigned)pl, nl, no, brk, np, pics_in_link, miss);
        return miss != 0 || (int)no != brk;
    }
    const char* html =
        "<!doctype html><html><head><title>A &amp; B test</title>"
        "<style>body{color:red}</style><script>var x = '<p>no</p>';</script></head>"
        "<body><h1>Hello   NEos</h1><!-- a comment -->"
        "<p>First   para with <a href=\"/about\">about</a> and <a href='page2.html'>next</a>.</p>"
        "<ul><li>one</li><li>two &lt;3&gt; &#233;&#x263A;</li></ul>"
        "<p>Out: <a href=\"https://other.net/x?y=1#frag\">other</a> <a href=\"#top\">top</a>"
        " <a href=\"mailto:a@b.c\">mail</a><br>line two</p>"
        "<pre>  keep   spaces\n  here</pre><img src=x alt=\"a picture\"></body></html>";
    call("web_key", (int32_t[]){ 0 }, 1);   /* memory comes with the first call */
    uint32_t U = 0x70000, H = 0x71000;
    nb_program_mem_write(P, U, (const uint8_t*)url, strlen(url));
    nb_program_mem_write(P, H, (const uint8_t*)html, strlen(html));
    nb_program_mem_write(P, K("URLB"), (const uint8_t*)url, strlen(url) + 1);   /* the page's address */
    puts("browser: a page's HTML into text");
    call("render_html", (int32_t[]){ (int32_t)H, (int32_t)(H + strlen(html)) }, 2);
    uint32_t outn = 0; size_t g;
    nb_program_mem_read(P, K("S_OUTN"), (uint8_t*)&outn, 4, &g);
    static char out[200000]; nb_program_mem_read(P, K("OUT"), (uint8_t*)out, outn, &g); out[outn] = 0;
    printf("----\n%s\n----\n", out);
    CHECK(strstr(out, "# Hello NEos\n") != NULL, "a heading, white space collapsed");
    CHECK(strstr(out, "First para with about and next.\n[ about ]  [ next ]\n") != NULL, "a paragraph: its links' words stay, their buttons under it");
    CHECK(strstr(out, "- one\n- two <3> e\n") != NULL, "a list; entities, decimal and hex (e as the font draws it, the smiley left out)");
    CHECK(strstr(out, "Out: other top mail\n[ other ]\nline two\n\n  keep") != NULL, "#top and mailto: are not links; <br>");
    CHECK(strstr(out, "  keep   spaces\n  here") != NULL, "pre kept as it is");
    CHECK(strstr(out, "\n\002" "10 0\n") != NULL, "a picture: a drawn line (byte 2, 10 rows, picture 0)");
    {
        char pu[256] = { 0 }, pa[128] = { 0 }; uint32_t np = 0;
        nb_program_mem_read(P, K("S_NPIC"), (uint8_t*)&np, 4, &g);
        nb_program_mem_read(P, K("PICS"), (uint8_t*)pu, 255, &g);
        nb_program_mem_read(P, K("PICS") + K("P_ALT"), (uint8_t*)pa, 127, &g);
        CHECK(np == 1 && !strcmp(pu, "http://example.org/docs/x") && !strcmp(pa, "a picture"), "its address made absolute, its words kept");
    }
    CHECK(!strstr(out, "color") && !strstr(out, "var x") && !strstr(out, "no") && !strstr(out, "comment"), "no style, script or comment");
    uint32_t nl = 0; nb_program_mem_read(P, K("S_NLINK"), (uint8_t*)&nl, 4, &g);
    char l[3][256] = { 0 };
    for (int i = 0; i < 3; i++) {
        uint8_t len = 0; nb_program_mem_read(P, K("LINKS") + (uint32_t)i * 256, &len, 1, &g);
        nb_program_mem_read(P, K("LINKS") + (uint32_t)i * 256 + 1, (uint8_t*)l[i], len, &g);
    }
    CHECK(nl == 3, "three links");
    CHECK(!strcmp(l[0], "http://example.org/about"), "/about made absolute");
    CHECK(!strcmp(l[1], "http://example.org/docs/page2.html"), "page2.html, relative to the page's folder");
    CHECK(!strcmp(l[2], "https://other.net/x?y=1#frag"), "a full address kept");
    uint32_t tn = 0; char t[256] = { 0 }; nb_program_mem_read(P, K("S_TITLEN"), (uint8_t*)&tn, 4, &g);
    nb_program_mem_read(P, K("TITLE"), (uint8_t*)t, tn, &g);
    CHECK(!strcmp(t, "A &amp; B test"), "the title");
    puts("browser: a tap on a button follows its link");
    call("show", NULL, 0);
    uint32_t pn = 0; nb_program_mem_read(P, K("S_OUTN"), (uint8_t*)&pn, 4, &g);
    static char page[40000]; nb_program_mem_read(P, K("PAGE2"), (uint8_t*)page, pn, &g); page[pn] = 0;
    int row = 0, at = -1;
    for (char* q = page; *q; q++) {
        if ((q == page || q[-1] == '\n') && !strncmp(q, "[ about ]", 9)) { at = row; break; }
        if (*q == '\n') row++;
    }
    CHECK(at > 0 && !strstr(page, "Links:"), "the row of buttons found; no list of links");
    char none[64] = { 0 };
    nb_program_mem_write(P, K("TMPU") + 1024, (const uint8_t*)none, sizeof none);
    call("web_click", (int32_t[]){ 0, 0 }, 2);
    char got[256] = { 0 }; nb_program_mem_read(P, K("TMPU") + 1024, (uint8_t*)got, 255, &g);
    CHECK(got[0] == 0, "a click on another line follows nothing");
    call("web_click", (int32_t[]){ 1, at }, 2);
    memset(got, 0, sizeof got); nb_program_mem_read(P, K("TMPU") + 1024, (uint8_t*)got, strlen(l[1]), &g);
    CHECK(!strcmp(got, l[1]), "the row's second button goes to its link (next)");
    for (int r = 0, i = 0; page[i]; i++) {
        if ((i == 0 || page[i - 1] == '\n') && !strncmp(page + i, "[ other ]", 9)) {
            call("web_click", (int32_t[]){ 0, r }, 2);
            memset(got, 0, sizeof got); nb_program_mem_read(P, K("TMPU") + 1024, (uint8_t*)got, strlen(l[2]), &g);
            CHECK(!strcmp(got, l[2]), "a button on a later row: its own link (other)");
            break;
        }
        if (page[i] == '\n') r++;
    }

    puts("browser: forms (a box, a tick box, a choice, buttons; GET and POST)");
    {
        const char* fp =
            "<html><body><h1>Find</h1>"
            "<form action=\"/search\" method=\"get\"><input type=\"hidden\" name=\"lang\" value=\"en\">"
            "<input name=\"q\" placeholder=\"Search\"><input type=\"checkbox\" name=\"safe\" checked> Safe"
            "<select name=\"size\"><option value=\"s\">Small</option><option value=\"l\" selected>Large</option></select>"
            "<button type=\"submit\" name=\"go\" value=\"1\">Find <b>it</b></button></form>"
            "<form action=\"login\" method=\"post\"><input name=\"user\" value=\"ann b\">"
            "<input type=\"password\" name=\"pw\" value=\"x&y\"><input type=\"submit\" value=\"Log in\"></form>"
            "<button type=\"button\" onclick=\"x()\">Script only</button></body></html>";
        size_t fl = strlen(fp);
        nb_program_mem_write(P, K("URLB"), (const uint8_t*)url, strlen(url) + 1);
        nb_program_mem_write(P, K("RESP"), (const uint8_t*)fp, fl);
        uint32_t v = (uint32_t)fl; nb_program_mem_write(P, K("S_RESPN"), (const uint8_t*)&v, 4);
        v = 0; nb_program_mem_write(P, K("S_PLAIN"), (const uint8_t*)&v, 4);
        nb_program_mem_write(P, K("S_TITLEN"), (const uint8_t*)&v, 4);
        call("layout", (int32_t[]){ (int32_t)fl }, 1);
        static char pg[40000]; uint32_t n2 = 0;
#define PAGE() do { nb_program_mem_read(P, K("S_OUTN"), (uint8_t*)&n2, 4, &g); \
        nb_program_mem_read(P, K("PAGE2"), (uint8_t*)pg, n2, &g); pg[n2] = 0; } while (0)
        PAGE();
        printf("----\n%s\n----\n", pg);
        CHECK(strstr(pg, "[ Search:  ]") != NULL, "a box: [1 Search: ] on a line of its own");
        CHECK(strstr(pg, "[ on Safe ]") != NULL, "a tick box, ticked, its words inside its button");
        CHECK(strstr(pg, "[ size: Large ]") != NULL, "a choice shows the one selected");
        CHECK(strstr(pg, "[ Find it ]") != NULL, "a button's words, its tags left out");
        CHECK(strstr(pg, "[ user: ann b ]") != NULL, "a box with a value");
        CHECK(strstr(pg, "[ pw: *** ]") != NULL, "a password shown as stars");
        CHECK(strstr(pg, "[ Log in ]") != NULL, "a submit input");
        CHECK(strstr(pg, "Script only") != NULL && !strstr(pg, "[ Script"), "a script's button: words only");
        CHECK(!strstr(pg, "Links:"), "no Links: heading when there are only controls");
        CHECK(!strstr(pg, "en") || !strstr(pg, "lang"), "a hidden value not shown");
        call("web_link", (int32_t[]){ 2 }, 1);
        PAGE();
        CHECK(strstr(pg, "[ off Safe ]") != NULL, "a tap on [2]: unticked, the page drawn again");
        {   /* a click on [3 ...]'s line, as the window gives it */
            int r3 = -1, i3 = 0;
            find_btn(pg, "[ size", &r3, &i3);
            call("web_click", (int32_t[]){ i3, r3 }, 2);
        }
        PAGE();
        CHECK(strstr(pg, "[ size: Small ]") != NULL, "a click on the choice's line: the next one");
        CHECK(strstr(pg, "[ off Safe ]") != NULL, "the tick box kept through the redraw");
        /* typed into the box (control 2: the hidden one is 1): as field.nb leaves it (16 bytes: length ...; the text) */
        v = 2; nb_program_mem_write(P, K("S_EDIT"), (const uint8_t*)&v, 4);
        v = 9; nb_program_mem_write(P, K("FLD2"), (const uint8_t*)&v, 4);
        nb_program_mem_write(P, K("FLD2") + 16, (const uint8_t*)"hello & ?", 9);
        call("web_link", (int32_t[]){ 4 }, 1);
        char u2[600] = { 0 }; nb_program_mem_read(P, K("URLB"), (uint8_t*)u2, 599, &g);
        printf("  GET -> %s\n", asked);
        CHECK(!strcmp(asked, "http://example.org/search?lang=en&q=hello+%26+%3F&size=s&go=1"),
              "GET: the typed text kept, the answers after ?, the button's name");
        CHECK(!strcmp(u2, url), "the ask failed (no network here): the page's own address kept");
        call("web_link", (int32_t[]){ 7 }, 1);
        uint32_t bn = 0; nb_program_mem_read(P, K("S_BODYN"), (uint8_t*)&bn, 4, &g);
        char body[600] = { 0 }; nb_program_mem_read(P, K("BODY"), (uint8_t*)body, bn < 599 ? bn : 599, &g);
        printf("  POST %s <- %s\n", asked, body);
        CHECK(!strcmp(body, "user=ann+b&pw=x%26y"), "POST: the answers encoded, no unnamed button");
        CHECK(!strcmp(asked, "http://example.org/docs/login"), "POST to the form's action, made absolute");
    }
    puts("browser: the main part first; menus, footers, notices after; hidden dropped");
    {
        const char* mp =
            "<html><body><header><a href=\"/\">SiteName</a><nav><a href=\"/m\">MenuOne</a></nav></header>"
            "<div class=\"cookie-banner\">AcceptAll</div><div hidden><p>SecretBit</p></div>"
            "<main><article><header><h1>TheTitle</h1></header><p>BodyText <span aria-hidden=\"true\">x</span></p>"
            "<div><div>Inner</div></div></article></main><aside>SideBit</aside><footer>FootBit</footer></body></html>";
        call("render_html", (int32_t[]){ (int32_t)H, (int32_t)H }, 2);
        nb_program_mem_write(P, H, (const uint8_t*)mp, strlen(mp));
        call("render_html", (int32_t[]){ (int32_t)H, (int32_t)(H + strlen(mp)) }, 2);
        nb_program_mem_read(P, K("S_OUTN"), (uint8_t*)&outn, 4, &g);
        nb_program_mem_read(P, K("OUT"), (uint8_t*)out, outn, &g); out[outn] = 0;
        printf("----\n%s\n----\n", out);
        char* more = strstr(out, "More on this page:");
        CHECK(more != NULL, "the side parts under \"More on this page:\"");
        CHECK(strstr(out, "# TheTitle") && strstr(out, "# TheTitle") < more && strstr(out, "BodyText") < more
              && strstr(out, "Inner") < more, "the article (its own header too) first, nested divs whole");
        CHECK(more && strstr(more, "SiteName") && strstr(more, "MenuOne") && strstr(more, "AcceptAll")
              && strstr(more, "SideBit") && strstr(more, "FootBit"), "banner, menu, cookie notice, aside, footer after it");
        CHECK(!strstr(out, "SecretBit") && !strstr(out, "BodyText x"), "what the page hides is dropped (hidden, aria-hidden)");
        CHECK(more && strstr(more, "\n[ SiteName ] [ MenuOne ]\n"), "the links in the side parts: one row of buttons");
    }
    puts("browser: what the font draws; radios as one choice; banners");
    {
        const char* up =
            "<html><body><p>Fran\xc3\xa7" "ais Espa\xc3\xb1" "ol Stra\xc3\x9f" "e Ti\xe1\xba\xbf" "ng Vi\xe1\xbb\x87" "t \xe2\x80\x94 \xe2\x80\x9c" "q\xe2\x80\x9d &#233;t&#233;</p>"
            "<ul><li><a href=\"https://ru.wikipedia.org/\">\xd0\xa0\xd1\x83\xd1\x81\xd1\x81\xd0\xba\xd0\xb8\xd0\xb9</a></li>"
            "<li><a href=\"https://zh.wikipedia.org/\">\xe4\xb8\xad\xe6\x96\x87 1,528,000+</a></li></ul>"
            "<div id=\"centralNotice\"><p>Please give money</p></div>"
            "<form action=\"/give\"><p>Amount:</p>"
            "<div><input type=radio name=amount id=a1 value=5><label for=a1>$5</label></div>"
            "<div><input type=radio name=amount id=a2 value=10 checked><label for=a2>$10</label></div>"
            "<input type=radio name=amount value=20> $20<br>"
            "<input type=checkbox name=keep id=k><label for=k>Remember me</label></form></body></html>";
        nb_program_mem_write(P, K("URLB"), (const uint8_t*)url, strlen(url) + 1);
        nb_program_mem_write(P, H, (const uint8_t*)up, strlen(up));
        call("render_html", (int32_t[]){ (int32_t)H, (int32_t)(H + strlen(up)) }, 2);
        nb_program_mem_read(P, K("S_OUTN"), (uint8_t*)&outn, 4, &g);
        nb_program_mem_read(P, K("OUT"), (uint8_t*)out, outn, &g); out[outn] = 0;
        printf("----\n%s\n----\n", out);
        CHECK(strstr(out, "Francais Espanol Strasse Tieng Viet - \"q\" ete") != NULL, "accented letters as plain ones, quotes and dashes as ASCII");
        CHECK(strstr(out, "\n[ ru.wikipedia.org ] [ zh.wikipedia.org ]\n") != NULL, "a list of links: one row; words the font lacks: the site");
        CHECK(strstr(out, "[ amount: $10 ]") != NULL && !strstr(out, "[ amount: $5"), "three radios one choice, the checked one shown");
        CHECK(!strstr(out, "$5\n") && !strstr(out, "\n$20"), "their words only inside the choice");
        CHECK(strstr(out, "[ off Remember me ]") != NULL, "a tick box with its label inside");
        char* more = strstr(out, "More on this page:");
        CHECK(more && strstr(more, "Please give money"), "a notice (centralNotice) after the main part");
        call("web_link", (int32_t[]){ 3 }, 1);
        (void)0;
    }
    puts("browser: a page in a script the font lacks (the person's hy.wikipedia search)");
    {
        /* Armenian words (U+0531...) in a label and a button; a thumbnail inside a link */
        const char* hy =
            "<html><body><form action=\"/w/index.php\"><label>\xd5\x8a\xd5\xa1\xd5\xbe <input name=\"search\" value=\"moon\"></label>"
            "<input type=\"submit\" value=\"\xd5\x8a\xd5\xa1\xd5\xbe\"></form>"
            "<ul><li><a href=\"/wiki/M\"><img src=\"/t.jpg\" alt=\"Thumbnail for Moon River\"></a>"
            "<a href=\"/wiki/M\">Moon River</a></li></ul>"
            "<p><img alt=\"no src\"> words [edit]</p>"
            "<p><a href=\"/wiki/Moon\">Moon</a> is round.</p><div><a href=\"/a\">Aa</a> <a href=\"/b\">Bb</a></div>"
            "<img src=\"/big.png\" width=\"480\" height=\"480\"><img src=\"/px.gif\" width=1 height=1>"
            "<img src=\"/logo.svg\" alt=\"logo\"></body></html>";
        nb_program_mem_write(P, K("URLB"), (const uint8_t*)url, strlen(url) + 1);
        nb_program_mem_write(P, H, (const uint8_t*)hy, strlen(hy));
        call("render_html", (int32_t[]){ (int32_t)H, (int32_t)(H + strlen(hy)) }, 2);
        nb_program_mem_read(P, K("S_OUTN"), (uint8_t*)&outn, 4, &g);
        nb_program_mem_read(P, K("OUT"), (uint8_t*)out, outn, &g); out[outn] = 0;
        printf("----\n%s\n----\n", out);
        int high = 0; for (char* q = out; *q; q++) if ((unsigned char)*q >= 128) high = 1;
        CHECK(!high, "no byte the font cannot draw (labels folded too)");
        CHECK(strstr(out, "[ search: moon ]") != NULL, "a box whose words the font lacks: its name");
        CHECK(strstr(out, "[ Go ]") != NULL, "a button with neither words nor name: Go");
        CHECK(strstr(out, "\n\002" "10 0\n[ Moon River ]\n") != NULL, "a picture that is a link: the picture, then the next link's button");
        CHECK(strstr(out, "\nMoon is round.\n[ Moon ]\n") != NULL, "a link starting a sentence: words in it, its button under it");
        CHECK(strstr(out, "\n[ Aa ] [ Bb ]\n") != NULL, "links side by side: one row of buttons");
        CHECK(strstr(out, "\n\002" "10 1\n") != NULL && !strstr(out, "\002" "1 ") && !strstr(out, " 2\n") && strstr(out, "(logo)"),
              "480x480 fitted to 160 high (10 rows); a 1-pixel one left out, an SVG its words");
        nb_program_mem_write(P, K("S_HEADN"), (const uint8_t*)"\0\0\0\0", 4);
        call("redraw", NULL, 0);
        static char pg2[40000]; uint32_t n3 = 0; nb_program_mem_read(P, K("S_OUTN"), (uint8_t*)&n3, 4, &g);
        nb_program_mem_read(P, K("PAGE2"), (uint8_t*)pg2, n3, &g); pg2[n3] = 0;
        int rp = -1, rb = -1; for (int r = 0, i = 0; pg2[i]; i++) {
            if (i == 0 || pg2[i - 1] == '\n') { if (pg2[i] == 2 && rp < 0) rp = r; if (!strncmp(pg2 + i, "[ Aa ]", 6)) rb = r; }
            if (pg2[i] == '\n') r++;
        }
        char got[256];
        call("web_click", (int32_t[]){ 0, rp }, 2);
        memset(got, 0, sizeof got); nb_program_mem_read(P, K("TMPU") + 1024, (uint8_t*)got, 255, &g);
        CHECK(!strncmp(got, "http://example.org/wiki/M", 25), "a tap on the picture follows its link");
        call("web_click", (int32_t[]){ 1, rb }, 2);
        memset(got, 0, sizeof got); nb_program_mem_read(P, K("TMPU") + 1024, (uint8_t*)got, 255, &g);
        CHECK(!strncmp(got, "http://example.org/b", 20), "a tap on Bb in its row follows Bb");
        CHECK(strstr(out, "(no src)") != NULL, "a picture with no address: its words in ( )");
        {   /* pictures side by side: one drawn line while they fit pic_row (480) */
            const char* gp = "<p>x</p><img src=/a.png width=200 height=100><img src=/b.png width=200 height=100>"
                             "<img src=/c.png width=200 height=100><p>y</p>";
            nb_program_mem_write(P, H, (const uint8_t*)gp, strlen(gp));
            call("render_html", (int32_t[]){ (int32_t)H, (int32_t)(H + strlen(gp)) }, 2);
            nb_program_mem_read(P, K("S_OUTN"), (uint8_t*)&outn, 4, &g);
            nb_program_mem_read(P, K("OUT"), (uint8_t*)out, outn, &g); out[outn] = 0;
            CHECK(strstr(out, "\n\002" "7  0 1\n\002" "7  2\n") != NULL, "pictures side by side, two to a row of 480");
        }
    }
    puts("browser: the host of an address");
    {
        nb_program_mem_write(P, K("TMPU"), (const uint8_t*)"https://User@Shop.Example.org:8443/a?b", 39);
        int hn = call("host_of", (int32_t[]){ (int32_t)K("TMPU") }, 1);
        char hb3[64] = { 0 }; nb_program_mem_read(P, K("HOSTB"), (uint8_t*)hb3, 63, &g);
        CHECK(hn > 0 && !strcmp(hb3, "user@shop.example.org"), "host_of: small letters, no port or path");
    }
    printf("browser: %s\n", fails ? "FAILED" : "the HTML reader passes");
    return fails != 0;
}
