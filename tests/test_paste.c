/* test_paste.c: paste.nb (text from a phone over the local wifi) through
 * the real parser and interpreter, with the network played here: the
 * window's address, a wrong path refused, the form served, a paste sent
 * the way a browser sends it (text/plain, in two reads), what the
 * keyboard's paste key then reads (paste_char), Clear. The HTTP is
 * http.nb's (the request's head, Content-Length, target, the reply's
 * head): it runs beside paste, its calls bridged as the kernel does.
 * usage: pastetest paste.nb http.nb */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"
static nb_program* P;
static char screen[40000], sent[20000];
static const char* req[4];
static int reqn, reqi, conn, sentn, rnd = 0x1234567;
static int fails;
#define CHECK(c, what) do { int ok_ = (c); printf("  %-60s %s\n", what, ok_ ? "OK" : "FAILED"); if (!ok_) fails++; } while (0)
static void wr(uint32_t a, const void* s, size_t n) { nb_program_mem_write(P, a, (const uint8_t*)s, n); }
#define ARGS(k) (void)u; *sp -= k; int32_t* a = st + *sp
#define RET(v) do { st[(*sp)++] = (v); return 0; } while (0)
static int h_listen(void* u, int32_t* st, int* sp) { ARGS(1); (void)a; RET(1); }
static int h_accept(void* u, int32_t* st, int* sp) { ARGS(1); (void)a; if (!conn && reqi < reqn) { conn = 1; RET(2); } RET(-1); }
static int h_read(void* u, int32_t* st, int* sp) {
    ARGS(3);
    if (!conn || reqi >= reqn) RET(0);
    int n = (int)strlen(req[reqi]); if (n > a[2]) n = a[2];
    wr((uint32_t)a[1], req[reqi], (size_t)n); reqi++; RET(n);
}
static int h_write(void* u, int32_t* st, int* sp) {
    ARGS(3); size_t got = 0; int n = a[2];
    if (sentn + n < (int)sizeof sent - 1) { nb_program_mem_read(P, (uint32_t)a[1], (uint8_t*)sent + sentn, (size_t)n, &got); sentn += n; sent[sentn] = 0; }
    RET(n);
}
static int h_close(void* u, int32_t* st, int* sp) { ARGS(1); if (a[0] == 2) conn = 0; RET(0); }
static int h_addr(void* u, int32_t* st, int* sp) { ARGS(2); wr((uint32_t)a[0], "10.0.0.5", 8); RET(8); }
static int h_random(void* u, int32_t* st, int* sp) { ARGS(0); (void)a; rnd = rnd * 1103515245 + 12345; RET(rnd); }
static int h_get(void* u, int32_t* st, int* sp) { ARGS(3); RET(a[2]); }
static int h_data(void* u, int32_t* st, int* sp) {
    ARGS(4); int n = a[3] < (int)sizeof screen - 1 ? a[3] : (int)sizeof screen - 1;
    size_t got = 0; nb_program_mem_read(P, (uint32_t)a[2], (uint8_t*)screen, (size_t)n, &got); screen[n] = 0; RET(n);
}
static int h_time(void* u, int32_t* st, int* sp) { ARGS(0); (void)a; static int t; t += 10; RET(t); }
static int h_one(void* u, int32_t* st, int* sp) { ARGS(1); (void)a; RET(1); }
/* http.nb beside it: a call to http_* copies buf/str arguments into the
 * top 16 KB of http's memory and out buffers back, as the kernel's bridge */
static nb_program* H;
static int32_t hcall(const char* fn, int32_t* args, int n) {
    nb_interp_opts o = { 0 }; o.instructions_max = 200000000;
    nb_interp_result r = nb_interp_call(H, fn, args, n, &o);
    if (r.trapped) { printf("  trap in %s: %s\n", fn, o.trap_msg); fails++; }
    return r.value;
}
static void cp(nb_program* to, uint32_t ta, nb_program* from, uint32_t fa, size_t n) {
    static uint8_t b[4096]; size_t g = 0; if (n > 4096) n = 4096;
    nb_program_mem_read(from, fa, b, n, &g); nb_program_mem_write(to, ta, b, n);
}
static uint32_t sl(nb_program* p, uint32_t a) { uint8_t c = 1; uint32_t n = 0; size_t g; while (c && n < 4095) { nb_program_mem_read(p, a + n, &c, 1, &g); n++; } return n; }
static int h_http(void* u, int32_t* st, int* sp) {
    const char* fn = u;
    uint32_t top = (uint32_t)nb_program_mem_size(H) - 16384;
    int32_t r = 0;
    if (!strcmp(fn, "http_head_end")) {
        ARGS(2); int32_t b[2] = { (int32_t)top, a[1] }; cp(H, top, P, (uint32_t)a[0], (size_t)a[1]);
        r = hcall(fn, b, 2); RET(r);
    } else if (!strcmp(fn, "http_head_num")) {
        ARGS(3); int32_t b[3] = { (int32_t)top, a[1], (int32_t)top + 4096 };
        cp(H, top, P, (uint32_t)a[0], (size_t)a[1]); cp(H, top + 4096, P, (uint32_t)a[2], sl(P, (uint32_t)a[2]));
        r = hcall(fn, b, 3); RET(r);
    } else if (!strcmp(fn, "http_target")) {
        ARGS(4); int32_t b[4] = { (int32_t)top, a[1], (int32_t)top + 4096, a[3] };
        cp(H, top, P, (uint32_t)a[0], (size_t)a[1]);
        r = hcall(fn, b, 4); cp(P, (uint32_t)a[2], H, top + 4096, (size_t)a[3]); RET(r);
    } else {
        ARGS(5); int32_t b[5] = { a[0], (int32_t)top, a[2], (int32_t)top + 4096, a[4] };
        cp(H, top, P, (uint32_t)a[1], sl(P, (uint32_t)a[1]));
        r = hcall(fn, b, 5); cp(P, (uint32_t)a[3], H, top + 4096, (size_t)a[4]); RET(r);
    }
}
/* qr.nb, desktop and chat: what paste asked of them */
static char qr_text[256], opened[32], said[4096]; static int qr_box[4], said_n;
static void rd(uint32_t a, char* out, int max) { size_t g; int i = 0; uint8_t c = 1; while (c && i < max - 1) { nb_program_mem_read(P, a + i, &c, 1, &g); out[i++] = (char)c; } out[i] = 0; }
static int h_qr_make(void* u, int32_t* st, int* sp) { ARGS(1); rd((uint32_t)a[0], qr_text, sizeof qr_text); RET(25); }
static int h_qr_draw(void* u, int32_t* st, int* sp) { ARGS(4); memcpy(qr_box, a, sizeof qr_box); RET(a[2]); }
static int h_open(void* u, int32_t* st, int* sp) { ARGS(1); rd((uint32_t)a[0], opened, sizeof opened); RET(1); }
static int h_say(void* u, int32_t* st, int* sp) {
    ARGS(2); size_t g; said_n = a[1] < 4095 ? a[1] : 4095;
    nb_program_mem_read(P, (uint32_t)a[0], (uint8_t*)said, (size_t)said_n, &g); said[said_n] = 0; *sp -= 0; return 0;
}
static int h_stub(void* u, int32_t* st, int* sp) { *sp -= *(int*)u; st[(*sp)++] = 0; return 0; }
static int32_t call(const char* fn, int32_t* args, int n) {
    nb_interp_opts o = { 0 }; o.instructions_max = 200000000;
    nb_interp_result r = nb_interp_call(P, fn, args, n, &o);
    if (r.trapped) { printf("  trap in %s: %s\n", fn, o.trap_msg); fails++; }
    return r.value;
}
static void tick(void) { call("paste_tick", 0, 0); }
static void serve(const char* a, const char* b) {
    req[0] = a; req[1] = b; reqn = b ? 2 : 1; reqi = 0; sentn = 0; sent[0] = 0;
    for (int i = 0; i < 6; i++) tick();
}
static void code_now(char* c) { const char* p = strstr(screen, "10.0.0.5/"); c[0] = 0; if (p) { memcpy(c, p + 9, 6); c[6] = 0; } }
int main(int argc, char** argv) {
    if (argc < 3) { printf("usage: pastetest paste.nb http.nb\n"); return 2; }
    {
        FILE* g = fopen(argv[2], "rb"); static char hs[1 << 20]; size_t k = fread(hs, 1, sizeof hs - 1, g); hs[k] = 0; fclose(g);
        nb_module* hm = nb_parse(hs, argv[2]);
        /* its network externs: stubs (a server's helpers use none) */
        static nb_host_binding hb2[64]; static int np2[64]; int nh = 0;
        for (const char* l = hs; (l = strstr(l, "\n// extern ")) && nh < 64; l++) {
            const char* q = strchr(l + 11, ' ') + 1; char* nm = calloc(1, 64); int j = 0;
            while (q[j] != '(') { nm[j] = q[j]; j++; }
            const char* r = q + j + 1; np2[nh] = 0; if (*r != ')') { np2[nh] = 1; for (; *r != ')'; r++) if (*r == ',') np2[nh]++; }
            hb2[nh] = (nb_host_binding){ nm, np2[nh], 1, h_stub, &np2[nh] }; nh++;
        }
        H = nb_program_link(nb_emit_bytecode(hm, 1), hb2, nh);
        if (!H) { printf("http: link failed\n"); return 1; }
        nb_program_set_initial_pages(H, nb_module_meta(hm)->memory);
        hcall("http_head_end", (int32_t[]){ 0, 0 }, 2);     /* memory comes with the first call */
    }
    FILE* f = fopen(argv[1], "rb"); static char src[1 << 20]; size_t n = fread(src, 1, sizeof src - 1, f); src[n] = 0; fclose(f);
    nb_module* m = nb_parse(src, argv[1]); nb_bytecode* bc = nb_emit_bytecode(m, 1);
    nb_host_binding hb[] = {
        { "net_listen", 1, 1, h_listen, 0 }, { "net_accept", 1, 1, h_accept, 0 }, { "net_read", 3, 1, h_read, 0 },
        { "net_write", 3, 1, h_write, 0 }, { "net_close", 1, 1, h_close, 0 }, { "net_addr", 2, 1, h_addr, 0 },
        { "host_random", 0, 1, h_random, 0 }, { "host_cas10_get", 3, 1, h_get, 0 }, { "host_data_write", 4, 1, h_data, 0 },
        { "host_time_ms", 0, 1, h_time, 0 }, { "host_providers", 1, 1, h_one, 0 }, { "power_hold", 1, 1, h_one, 0 },
        { "http_head_end", 2, 1, h_http, "http_head_end" }, { "http_head_num", 3, 1, h_http, "http_head_num" },
        { "http_target", 4, 1, h_http, "http_target" }, { "http_reply", 5, 1, h_http, "http_reply" },
        { "qr_make", 1, 1, h_qr_make, 0 }, { "qr_draw", 4, 1, h_qr_draw, 0 },
        { "desktop_open", 1, 1, h_open, 0 }, { "chat_say", 2, 0, h_say, 0 },
    };
    P = nb_program_link(bc, hb, 20);
    if (!P) { printf("link failed\n"); return 1; }
    const nb_meta* meta = nb_module_meta(m); if (meta && meta->memory > 0) nb_program_set_initial_pages(P, meta->memory);
    printf("paste from a phone\n");
    tick(); tick();
    char code[8], low[8], path[64];
    code_now(code);
    CHECK(strlen(code) == 6 && strstr(screen, "[ Clear ]") && strstr(screen, "Nothing held"), "the window: the address with a 6-character path");
    serve("GET /ZZZZZZ HTTP/1.1\r\nHost: x\r\n\r\n", 0);
    CHECK(strstr(sent, "404") && !strstr(sent, "<form"), "a wrong path: not here");
    for (int i = 0; i < 7; i++) low[i] = (char)(code[i] >= 'A' && code[i] <= 'Z' ? code[i] + 32 : code[i]);
    snprintf(path, sizeof path, "GET /%s HTTP/1.1\r\nHost: x\r\n\r\n", low);
    serve(path, 0);
    CHECK(strstr(sent, "200 OK\r\n") && strstr(sent, "<form method=post action='?copy' enctype=text/plain"), "the path (any case): the form, CR LF in the header");
    const char* key = "sk-ant-api03-Ab_cD-xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx-ZZ9";
    static char hdr[256], body[256];
    snprintf(body, sizeof body, "t=  %s\r\n", key);
    snprintf(hdr, sizeof hdr, "POST /%s HTTP/1.1\r\nHost: x\r\ncontent-type: text/plain\r\nContent-Length: %d\r\n\r\n", code, (int)strlen(body));
    serve(hdr, body);
    char want[64]; snprintf(want, sizeof want, "has it: %d characters", (int)strlen(key));
    CHECK(strstr(sent, want) != 0, "a paste in two reads: all of it taken");
    int len = call("paste_len", 0, 0), same = len == (int)strlen(key);
    for (int i = 0; same && i < len; i++) { int32_t ai = i; same = call("paste_char", &ai, 1) == key[i]; }
    int32_t past = len;
    CHECK(same && call("paste_char", &past, 1) == 0, "paste_char: exactly the text (blanks and CR LF dropped)");
    tick();
    char code2[8]; code_now(code2);
    CHECK(strcmp(code, code2) == 0 && strstr(screen, "Held: 103") && !strstr(screen, "xxxxxxx"), "after it: the same path (send again); only its start shown");
    CHECK(strstr(sent, "<form method=post action='?copy'") != 0, "the answer page has the form again");
    snprintf(body, sizeof body, "t=second\r\n");
    snprintf(hdr, sizeof hdr, "POST /%s?copy HTTP/1.1\r\nHost: x\r\nContent-Length: %d\r\n\r\n", code, (int)strlen(body));
    serve(hdr, body);
    CHECK(strstr(sent, "has it: 6 characters") && call("paste_len", 0, 0) == 6 && !said_n, "a second send on the same page: Copy, not chat");
    int32_t c0[2] = { 0, 0 }; call("paste_click", c0, 2);
    CHECK(call("paste_len", 0, 0) == 0 && strstr(screen, "Nothing held"), "[ Clear ]: nothing held");
    /* the QR code: a drawn line (byte 2, qr_rows) under the address */
    tick(); code_now(code);
    char url[64]; snprintf(url, sizeof url, "http://10.0.0.5/%s\n", code);
    CHECK(!strncmp(screen, "[ Clear ]  [ New code ]\n\0029\n", 27) && strstr(screen, url), "the window: the buttons, a drawn line of 9 rows, the address");
    int32_t box[5] = { 10, 40, 300, 192, 4 }; call("paste_draw_line", box, 5);
    snprintf(url, sizeof url, "http://10.0.0.5/%s", code);
    CHECK(!strcmp(qr_text, url) && qr_box[0] == 10 && qr_box[1] == 40 && qr_box[2] == 300 && qr_box[3] == 192,
          "paste_draw_line: qr_make(the address), qr_draw in the box");
    /* [ Send to chat ]: /CODE?chat */
    snprintf(body, sizeof body, "t=what is the time in Tokyo?\r\n");
    snprintf(hdr, sizeof hdr, "POST /%s?chat HTTP/1.1\r\nHost: x\r\nContent-Length: %d\r\n\r\n", code, (int)strlen(body));
    serve(hdr, body);
    CHECK(!strcmp(said, "what is the time in Tokyo?") && !strcmp(opened, "chat") && strstr(sent, "Sent to chat: 26 characters") && strstr(sent, "<textarea"),
          "Send to chat: chat opened, the line said, the page says so");
    tick();
    CHECK(strstr(screen, "Sent to chat.") && call("paste_len", 0, 0) == 26, "the window says it; the text is also held");
    if (fails) printf("%s\n---\n%s\n", screen, sent);
    printf("%s\n", fails ? "SOME CHECKS FAILED" : "paste: all checks pass");
    return fails != 0;
}
