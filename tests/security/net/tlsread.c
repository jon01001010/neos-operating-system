/* tlsread.c: host_tls_read(h, out, max) with a negative max.
 *
 * hs_read (net/neos_net.c) clamps max only from above:
 *     int max = a[2].v.i32 > 4096 ? 4096 : a[2].v.i32;
 *     uint8_t t[4096];
 *     int e = mbedtls_ssl_read(&ssl, t, (size_t)max);
 * so max = -1 asks Mbed TLS for SIZE_MAX bytes into a 4 KiB stack
 * buffer; a server's record (up to 16 KiB) is decrypted over the stack.
 *
 * A real TLS 1.2 server (tls_server.py, Python's ssl) answers over a
 * socketpair; only the transport under Mbed TLS is the socket
 * (g_tls_testpipe), the handshake and the read are the real functions.
 *
 * usage: tlsread CERTDIR MAX [SIZE]   (MAX 4096: control; MAX -1: the bug)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include "glue.h"

static char* slurp(const char* p) {
    FILE* f = fopen(p, "rb"); if (!f) { perror(p); exit(2); }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char* b = malloc((size_t)n + 1); fread(b, 1, (size_t)n, f); b[n] = 0; fclose(f); return b;
}

int main(int argc, char** argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc < 3) { printf("usage: tlsread CERTDIR MAX [SIZE]\n"); return 2; }
    const char* dir = argv[1]; int max = atoi(argv[2]); int size = argc > 3 ? atoi(argv[3]) : 12000;
    char cap[512]; snprintf(cap, sizeof cap, "%s/ca.pem", dir);
    char* ca = slurp(cap);
    int sv[2]; if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv)) { perror("socketpair"); return 2; }
    if (fork() == 0) {
        close(sv[0]);
        char fd[16], sz[16]; snprintf(fd, sizeof fd, "%d", sv[1]); snprintf(sz, sizeof sz, "%d", size);
        execlp("python3", "python3", "tests/security/net/tls_server.py", fd, dir, sz, (char*)NULL);
        _exit(127);
    }
    close(sv[1]);
    g_init(4); g_ifup(1);
    g_str(MEM_HOST, "test.local");
    int h = g_call("host_tls_open", 2, MEM_HOST, 443);
    if (h < 1 || g_tls_testpipe(h, sv[0], ca)) { printf("tlsread: setup failed (h=%d)\n", h); return 2; }
    int st = 0;
    for (int i = 0; i < 20000 && (st = g_call("host_tls_state", 1, h)) == 2; i++) usleep(200);
    printf("tlsread: handshake state %d (3 ready), error %d\n", st, g_call("host_tls_error", 1, h));
    if (st != 3) return 1;
    int k = 0;
    for (int i = 0; i < 20000 && k == 0; i++) {
        k = g_call("host_tls_read", 3, h, MEM_BUF, max);
        if (!k) usleep(200);
    }
    printf("tlsread: host_tls_read(h, buf, %d) -> %d\n", max, k);
    return 0;
}
