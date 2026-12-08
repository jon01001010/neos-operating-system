/* test_timesync.c: timesync.nb (the Pi's time from a web server's Date
 * line) through the real parser and interpreter, with http.nb's calls,
 * the clock (host_time_ms) and the footer played here. Checked: nothing
 * known before the network is there; a HEAD to the footer's url; the
 * Date line read to the second for dates across months, a leap day and
 * a year's end (against the C library's timegm); the time runs on with
 * host_time_ms; a line that does not read leaves the time as it was;
 * the background job waits 30 s until it works, then `every` seconds.
 *   usage: timesynctest timesync.nb */
#define _DEFAULT_SOURCE
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"
static int fails;
#define CHECK(c, what) do { int ok_ = (c); printf("  %-62s %s\n", what, ok_ ? "OK" : "FAILED"); if (!ok_) fails++; } while (0)
#define ARGS(k) *sp -= k; int32_t* a = st + *sp
#define RET(v) do { st[(*sp)++] = (v); return 0; } while (0)

static nb_program* P;
static int32_t now_ms = 123456, ready, status = 200, asks, bg = -1;
static char date[80], url[256], method[16];

static void rds(uint32_t a, char* out, int max) {
    size_t g; int i = 0; uint8_t c = 1;
    while (c && i < max - 1) { nb_program_mem_read(P, a + (uint32_t)i, &c, 1, &g); out[i++] = (char)c; } out[i] = 0;
}
static int h_ms(void* u, int32_t* st, int* sp) { (void)u; RET(now_ms); }
static int h_cget(void* u, int32_t* st, int* sp) { (void)u; ARGS(3); RET(a[2]); }
static int h_cset(void* u, int32_t* st, int* sp) {
    (void)u; ARGS(3); char k[32]; rds((uint32_t)a[1], k, 32); if (!strcmp(k, "background")) bg = a[2]; return 0;
}
static int h_cstr(void* u, int32_t* st, int* sp) {
    (void)u; ARGS(4); const char* v = "http://time.test/"; size_t n = strlen(v);
    nb_program_mem_write(P, (uint32_t)a[2], (const uint8_t*)v, n + 1); RET((int32_t)n);
}
static int h_print(void* u, int32_t* st, int* sp) { (void)u; ARGS(1); char t[128]; rds((uint32_t)a[0], t, 128); printf("    (%s)", t); return 0; }
static int h_ready(void* u, int32_t* st, int* sp) { (void)u; RET(ready); }
static int h_begin(void* u, int32_t* st, int* sp) {
    (void)u; ARGS(3); rds((uint32_t)a[0], method, 16); rds((uint32_t)a[1], url, 256); asks++; RET(1);
}
static int h_status(void* u, int32_t* st, int* sp) { (void)u; ARGS(1); RET(status); }
static int h_hdr(void* u, int32_t* st, int* sp) {
    (void)u; ARGS(4); char nm[32]; rds((uint32_t)a[1], nm, 32);
    if (strcmp(nm, "date") || !date[0]) RET(-1);
    int n = (int)strlen(date); if (n > a[3] - 1) n = a[3] - 1;
    nb_program_mem_write(P, (uint32_t)a[2], (const uint8_t*)date, (size_t)n); uint8_t z = 0; nb_program_mem_write(P, (uint32_t)(a[2] + n), &z, 1);
    RET(n);
}
static int h_close(void* u, int32_t* st, int* sp) { (void)u; ARGS(1); RET(0); }

static int32_t call(const char* fn) {
    nb_interp_opts o = { 0 }; o.instructions_max = 10000000;
    nb_interp_result r = nb_interp_call(P, fn, 0, 0, &o);
    if (r.trapped) { printf("  trap in %s: %s\n", fn, o.trap_msg); fails++; }
    return r.value;
}
static long expect(int y, int mo, int d, int h, int mi, int s) {
    struct tm t = { 0 }; t.tm_year = y - 1900; t.tm_mon = mo - 1; t.tm_mday = d; t.tm_hour = h; t.tm_min = mi; t.tm_sec = s;
    return (long)timegm(&t);
}

int main(int argc, char** argv) {
    if (argc < 2) { printf("usage: timesynctest timesync.nb\n"); return 2; }
    static char src[1 << 16];
    FILE* f = fopen(argv[1], "rb"); if (!f) return 2; size_t n = fread(src, 1, sizeof src - 1, f); src[n] = 0; fclose(f);
    nb_host_binding hb[] = {
        { "host_time_ms", 0, 1, h_ms, 0 }, { "host_cas10_get", 3, 1, h_cget, 0 }, { "host_cas10_set", 3, 0, h_cset, 0 },
        { "host_cas10_str", 4, 1, h_cstr, 0 }, { "host_print_str", 1, 0, h_print, 0 },
        { "http_ready", 0, 1, h_ready, 0 }, { "http_begin", 3, 1, h_begin, 0 }, { "http_status", 1, 1, h_status, 0 },
        { "http_get_header", 4, 1, h_hdr, 0 }, { "http_close", 1, 1, h_close, 0 },
    };
    nb_module* m = nb_parse(src, argv[1]);
    P = nb_program_link(nb_emit_bytecode(m, 1), hb, (int)(sizeof hb / sizeof hb[0]));
    if (!P) { printf("link failed\n"); return 1; }
    nb_program_set_initial_pages(P, 1);
    printf("timesync:\n");

    call("timesync_init");
    CHECK(bg == 30000, "init starts the background job (30 s)");
    CHECK(call("host_time_ok") == 0 && call("host_time_unix") == 0, "nothing known at first");
    call("timesync_background");
    CHECK(asks == 0 && bg == 30000, "no network: nothing asked, again in 30 s");

    ready = 1;
    strcpy(date, "Mon, 07 Dec 2026 20:31:05 GMT");
    call("timesync_background");
    CHECK(asks == 1 && !strcmp(method, "HEAD") && !strcmp(url, "http://time.test/"), "a HEAD to the footer's url");
    CHECK(call("host_time_ok") == 1, "the time is known");
    CHECK(call("host_time_unix") == expect(2026, 12, 7, 20, 31, 5), "Mon, 07 Dec 2026 20:31:05 GMT read to the second");
    CHECK(bg == 3600000, "then again in `every` (3600 s)");
    now_ms += 65432;
    CHECK(call("host_time_unix") == expect(2026, 12, 7, 20, 32, 10), "the time runs on with host_time_ms");

    struct { const char* d; int y, mo, dd, h, mi, s; } cases[] = {
        { "Tue, 29 Feb 2028 12:00:00 GMT", 2028, 2, 29, 12, 0, 0 },
        { "Thu, 31 Dec 2026 23:59:59 GMT", 2026, 12, 31, 23, 59, 59 },
        { "Fri, 01 Jan 2027 00:00:00 GMT", 2027, 1, 1, 0, 0, 0 },
        { "Sun, 01 Mar 2026 07:08:09 GMT", 2026, 3, 1, 7, 8, 9 },
        { "Wed, 15 Jul 2037 18:45:30 GMT", 2037, 7, 15, 18, 45, 30 },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        strcpy(date, cases[i].d); call("timesync_now");
        char w[96]; snprintf(w, sizeof w, "%s", cases[i].d);
        CHECK(call("host_time_unix") == expect(cases[i].y, cases[i].mo, cases[i].dd, cases[i].h, cases[i].mi, cases[i].s), w);
    }
    int32_t before = call("host_time_unix");
    strcpy(date, "garbage");
    CHECK(call("timesync_now") == 0 && call("host_time_unix") == before, "a line that does not read: the time stays");
    date[0] = 0; status = -5; call("timesync_background");
    CHECK(bg == 30000 && call("host_time_ok") == 1, "a failed ask: again in 30 s, the time kept");

    printf("timesync: %s\n", fails ? "FAILED" : "all passed");
    return fails ? 1 : 0;
}
