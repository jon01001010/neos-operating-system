/* targeted.c — single reproducers for what the fuzzers pointed at, each
 * run as the running module "t" through kernel_call, under ASan/UBSan.
 *
 * usage: targeted CASE
 *   cas9key    host_cas9_get with a key holding a newline ("x\n// y"):
 *              header_value (shell/shell_host.c) matches it across the
 *              line end, the value length goes negative, and 95 bytes are
 *              copied from near the end of the module's text (heap
 *              over-read; the bytes go to the caller's memory)
 *   drawhang   host_draw_stroke(100000) then host_draw_line(0,0,1,0): the
 *              C loop draws 100001^2 pixels per point (minutes, the core
 *              stuck); also host_draw_line over 2^31 pixels
 *   recurse    module ra's ping calls pong, module rb's pong calls ping:
 *              each call between modules goes through the kernel into a
 *              fresh interpreter (whose call depth limit, 256, is per
 *              invocation), so nothing bounds the C stack: it overflows
 *              (on the Pi: core 0's stack runs down into .bss)
 *   planloop   a plan whose one step is host_plan_run of itself: the same
 *              unbounded C recursion, with no NB code at all
 *   bridgeleak module sv stores nothing; module sa passes a secret to sv's
 *              keep(buf, n); module se then calls sv's peek(out, n) which
 *              writes nothing: the `out` room in sv's bridge region is not
 *              cleared, so se receives the bytes sa passed (shell_host.c
 *              bridge_prep: an out buffer is never written before the call)
 */
#include "../../../shell/shell_host.c"
#include <signal.h>
#include <time.h>

int mbox_call(volatile uint32_t* m) { (void)m; return -1; }
int pi_usb_describe(int i, char* o, int m) { (void)i; (void)o; (void)m; return -1; }
void pi_sdhost_clock_info(uint32_t* a, int* b, uint32_t* c) { *a = 0; *b = 0; *c = 0; }
int pi_block_init_sdhost(pi_block_dev* o) { (void)o; return -1; }
int pi_block_init_emmc(pi_block_dev* o) { (void)o; return -1; }
int nb_program_compile_native(nb_program* p, nb_native_info* info) { (void)p; (void)info; return -1; }
void arch_watchdog(int s) { (void)s; }
void arch_restart(void) {}
void arch_halt(void) {}

static void on_alarm(int s) { (void)s; fprintf(stderr, "*** still running after the alarm: the call does not return (hang)\n"); _exit(3); }

/* The module: short code after the header, so the text ends soon after
 * the second header line. */
static const char* T_SRC =
    "// cas9: 1\n// name: t\n// memory: 1\n// x\n// y: v\nfunc f -> i32\n push 0\nend\n";

int main(int argc, char** argv) {
    const char* c = argc > 1 ? argv[1] : "cas9key";
    signal(SIGALRM, on_alarm);
    shell_config cfg = {0};
    cfg.log_sink = 2; cfg.canvas_width = 320; cfg.canvas_height = 240;
    shell_t* sh = shell_create(&cfg);
    if (shell_load_nb_source(sh, "t", T_SRC) != 0) { fprintf(stderr, "t did not load\n"); return 1; }
    app_t* t = find_app_by_name(sh, "t");
    g_primary_rt = t->rt;
    wasm_val a[8], r;
    if (!strcmp(c, "cas9key")) {
        const char* key = "x\n// y";
        nb_runtime_mem_write(t->rt, 0x100, (const uint8_t*)"t", 2);
        nb_runtime_mem_write(t->rt, 0x200, (const uint8_t*)key, strlen(key) + 1);
        a[0].v.i32 = 0x100; a[1].v.i32 = 0x200; a[2].v.i32 = 0x400; a[3].v.i32 = 200;
        for (int i = 0; i < 4; i++) a[i].t = WT_I32;
        fprintf(stderr, "module text is %zu bytes; host_cas9_get(\"t\", \"x\\n// y\", buf, 200)\n", strlen(t->src));
        int rc = kernel_call(sh->k, "host_sys", "host_cas9_get", a, 4, &r);
        char out[200] = {0}; size_t got;
        nb_runtime_mem_read(t->rt, 0x400, (uint8_t*)out, sizeof out - 1, &got);
        fprintf(stderr, "rc %d, returned %d, value \"%s\"\n", rc, r.v.i32, out);
        return 0;
    }
    if (!strcmp(c, "drawhang")) {
        for (int i = 0; i < 4; i++) a[i].t = WT_I32;
        a[0].v.i32 = 100000;
        kernel_call(sh->k, "host_draw", "host_draw_stroke", a, 1, NULL);
        a[0].v.i32 = 10; a[1].v.i32 = 10; a[2].v.i32 = 11; a[3].v.i32 = 10;
        fprintf(stderr, "host_draw_stroke(100000); host_draw_line(10,10,11,10) with a 20 s alarm\n");
        alarm(20);
        clock_t t0 = clock();
        kernel_call(sh->k, "host_draw", "host_draw_line", a, 4, NULL);
        fprintf(stderr, "returned after %.1f s\n", (double)(clock() - t0) / CLOCKS_PER_SEC);
        return 0;
    }
    if (!strcmp(c, "drawline")) {
        for (int i = 0; i < 4; i++) a[i].t = WT_I32;
        a[0].v.i32 = 1;
        kernel_call(sh->k, "host_draw", "host_draw_stroke", a, 1, NULL);
        a[0].v.i32 = -2147483000; a[1].v.i32 = 5; a[2].v.i32 = 2147483000; a[3].v.i32 = 5;
        fprintf(stderr, "host_draw_line(-2147483000,5,2147483000,5) with a 60 s alarm\n");
        alarm(60);
        clock_t t0 = clock();
        kernel_call(sh->k, "host_draw", "host_draw_line", a, 4, NULL);
        fprintf(stderr, "returned after %.1f s\n", (double)(clock() - t0) / CLOCKS_PER_SEC);
        return 0;
    }
    if (!strcmp(c, "recurse")) {
        const char* A = "// cas9: 1\n// name: ra\n// memory: 1\n// public: ping\n// host:\n// extern i32 pong(i32)\n//\n"
                        "export func ping -> i32\n  param n\n  get n  push 1  add  call pong\nend\n";
        const char* B = "// cas9: 1\n// name: rb\n// memory: 1\n// public: pong\n// host:\n// extern i32 ping(i32)\n//\n"
                        "export func pong -> i32\n  param n\n  get n  push 1  add  call ping\nend\n";
        if (shell_load_nb_source(sh, "ra", A) || shell_load_nb_source(sh, "rb", B)) { fprintf(stderr, "load failed\n"); return 1; }
        a[0].t = WT_I32; a[0].v.i32 = 0;
        fprintf(stderr, "ra.ping(0): ping and pong call each other through the kernel\n");
        int rc = shell_call(sh, "ra", "ping", a, 1, &r);
        fprintf(stderr, "returned rc %d (bounded)\n", rc);
        return 0;
    }
    if (!strcmp(c, "planloop")) {
        uint32_t plan[5] = { 1, host_plan_hash("host_plan_run"), 2, 0x1000, 20 };
        nb_runtime_mem_write(t->rt, 0x1000, (const uint8_t*)plan, sizeof plan);
        a[0].t = a[1].t = WT_I32; a[0].v.i32 = 0x1000; a[1].v.i32 = 20;
        fprintf(stderr, "host_plan_run(plan that runs itself)\n");
        int rc = kernel_call(sh->k, "host_cortex", "host_plan_run", a, 2, &r);
        fprintf(stderr, "returned rc %d result %d (bounded)\n", rc, r.v.i32);
        return 0;
    }
    if (!strcmp(c, "bridgeleak")) {
        const char* V = "// cas9: 1\n// name: sv\n// memory: 1\n// public: keep peek\n//\n"
                        "export func keep -> i32\n  param p\n  param n\n  push 0\nend\n"
                        "export func peek -> i32\n  param p\n  param n\n  push 0\nend\n";
        const char* SA = "// cas9: 1\n// name: sa\n// memory: 1\n// host:\n// extern i32 keep(buf, i32)\n//\n"
                         "string SECRET \"sk-ant-THIS-IS-THE-SECRET-API-KEY\"\n"
                         "export func give -> i32\n  push SECRET  push 33  call keep\nend\n";
        const char* SE = "// cas9: 1\n// name: se\n// memory: 1\n// host:\n// extern i32 peek(out, i32)\n//\n"
                         "export func take -> i32\n  push 4096  push 4096  call peek\nend\n";
        if (shell_load_nb_source(sh, "sv", V) || shell_load_nb_source(sh, "sa", SA) ||
            shell_load_nb_source(sh, "se", SE)) { fprintf(stderr, "load failed\n"); return 1; }
        int rc1 = shell_call(sh, "sa", "give", NULL, 0, &r);
        int rc2 = 0;
        /* the region is 16 KB: the fourth 4 KB out buffer wraps to its start */
        for (int i = 0; i < 4; i++) rc2 |= shell_call(sh, "se", "take", NULL, 0, &r);
        app_t* se = find_app_by_name(sh, "se");
        char got[65] = {0}; size_t n = 0;
        nb_runtime_mem_read(se->rt, 4096, (uint8_t*)got, 64, &n);
        for (int i = 0; i < 64; i++) if (!got[i]) got[i] = '.';
        fprintf(stderr, "sa.give rc %d, se.take rc %d; se's out buffer now holds: \"%s\"\n", rc1, rc2, got);
        return strstr(got, "SECRET") ? 0 : 1;
    }
    fprintf(stderr, "unknown case\n");
    return 2;
}
