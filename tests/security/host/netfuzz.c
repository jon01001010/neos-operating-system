/* netfuzz.c — the network host services (net/neos_net.c) called with a
 * hostile length, as a module would, under ASan.
 *
 * usage: netfuzz CASE
 *   output   host_net_up, then host_net_output(buf, -1): the DHCP frame
 *            lwIP queued is copied into the caller with length (size_t)-1
 *   tlsread  host_tls_read(h, buf, -1) on a connection whose TLS layer
 *            holds a decrypted 16000-byte record (set up by hand: the
 *            handshake itself needs a server; the state after it is the
 *            same): mbedtls_ssl_read copies the record into a 4096-byte
 *            stack buffer
 *   sweep    every net service with many hostile argument sets (no
 *            sanitizer report expected)
 */
#define MBEDTLS_ALLOW_PRIVATE_ACCESS
#include "../../../net/neos_net.c"
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"
#include <stdlib.h>
#include <time.h>

uint32_t arch_random32(void) { return (uint32_t)rand(); }
#include "nb_native.h"
int nb_program_compile_native(nb_program* p, nb_native_info* i) { (void)p; (void)i; return -1; }
void* g_ctx_one;
void** kernel_ctx_slot(void) { return &g_ctx_one; }
int kernel_register_function(kernel_t* k, const char* m, const char* f, const wasm_type* p, int n,
                             wasm_type r, native_fn fp, uint32_t wi, void* u) {
    (void)k; (void)m; (void)f; (void)p; (void)n; (void)r; (void)fp; (void)wi; (void)u; return K_OK;
}

static const char* SRC = "// cas9: 1\n// name: n\n// memory: 1\n//\nfunc f -> i32\n  push 0\nend\n";

int main(int argc, char** argv) {
    const char* c = argc > 1 ? argv[1] : "output";
    nb_module* m = nb_parse(SRC, "n");
    nb_bytecode* bc = nb_emit_bytecode(m, 1);
    nb_runtime* rt = nb_runtime_load(NB_RT_BACKEND_INTERP, bc, NULL, 0, NULL);
    if (!rt) { fprintf(stderr, "runtime did not load\n"); return 1; }
    nb_runtime_mem_grow(rt, 0);
    g_ctx_one = rt;
    fprintf(stderr, "module memory: %zu bytes\n", nb_runtime_mem_size(rt));
    wasm_val a[4], r;
    uint8_t mac[6] = { 2, 0, 0, 0, 0, 1 };
    nb_runtime_mem_write(rt, 0x10, mac, 6);
    a[0].v.i32 = 0x10;
    hn_up(NULL, a, 1, &r);
    fprintf(stderr, "host_net_up -> %d, frames queued %d\n", r.v.i32, g_outc);
    if (!strcmp(c, "output")) {
        a[0].v.i32 = 0x100; a[1].v.i32 = -1;
        fprintf(stderr, "host_net_output(0x100, -1) ...\n");
        hn_output(NULL, a, 2, &r);
        fprintf(stderr, "returned %d (no crash)\n", r.v.i32);
        return 0;
    }
    if (!strcmp(c, "tlsread")) {
        if (!tls_ready()) { fprintf(stderr, "tls not ready\n"); return 1; }
        tlsc* t = &g_tls[0];
        mbedtls_ssl_init(&t->ssl);
        mbedtls_ssl_config_init(&t->cfg);
        mbedtls_ssl_config_defaults(&t->cfg, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
        mbedtls_ssl_conf_rng(&t->cfg, mbedtls_ctr_drbg_random, &g_drbg);
        if (mbedtls_ssl_setup(&t->ssl, &t->cfg)) { fprintf(stderr, "setup failed\n"); return 1; }
        t->used = 1; t->done = 1;
        /* what a finished handshake and one received record leave: the
         * plaintext (here 'A' * 16000, the server's choice) waiting */
        t->ssl.state = MBEDTLS_SSL_HANDSHAKE_OVER;
        t->ssl.in_offt = t->ssl.in_msg;
        t->ssl.in_msglen = 16000;
        memset(t->ssl.in_msg, 'A', 16000);
        a[0].v.i32 = 1; a[1].v.i32 = 0x100; a[2].v.i32 = -1;
        fprintf(stderr, "host_tls_read(1, 0x100, -1) ...\n");
        hs_read(NULL, a, 3, &r);
        fprintf(stderr, "returned %d (no crash)\n", r.v.i32);
        return 0;
    }
    /* sweep */
    static const int32_t v[] = { 0, 1, -1, 2, 4, 5, 13, 14, 1599, 1600, 1601, 4095, 4096, 4097, 65535,
                                 65536, 65537, 0x7fffffff, (int32_t)0x80000000, 0xfff0 };
    int nv = sizeof v / sizeof v[0]; long calls = 0;
    native_fn fns[] = { hn_input, hn_ip, ht_state, ht_write, ht_read, ht_close, hs_state, hs_error, hs_write, hs_read };
    for (int f = 0; f < (int)(sizeof fns / sizeof fns[0]); f++)
        for (int i = 0; i < nv; i++) for (int j = 0; j < nv; j++) for (int k = 0; k < nv; k++) {
            a[0].v.i32 = v[i]; a[1].v.i32 = v[j]; a[2].v.i32 = v[k];
            for (int n = 0; n <= 3; n++) { fns[f](NULL, a, n, &r); calls++; }
        }
    /* output with every non-negative max */
    for (int i = 0; i < nv; i++) if (v[i] >= 0) { a[0].v.i32 = v[i]; a[1].v.i32 = 1600; hn_output(NULL, a, 2, &r); calls++; }
    fprintf(stderr, "sweep: %ld calls, no sanitizer report\n", calls);
    return 0;
}
