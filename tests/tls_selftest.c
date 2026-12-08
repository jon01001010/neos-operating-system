/* tls_selftest.c: NEos's Mbed TLS configuration (third_party/mbedtls/
 * neos_config.h) and root list (net/ca_roots.c), in a real handshake on
 * the host, against a test server (see tools/tls_selftest.sh).
 *
 * usage: tls_selftest PORT HOSTNAME [EXTRA_CA.pem]
 * prints "handshake ok", a ciphersuite and the first line of the answer,
 * or "handshake failed -0x...". Exit 0 on success. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include "mbedtls/ssl.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/x509_crt.h"

extern const char neos_ca_roots[];
extern const unsigned neos_ca_roots_len;

int mbedtls_hardware_poll(void* d, unsigned char* out, size_t len, size_t* olen) {
    (void)d;
    int f = open("/dev/urandom", O_RDONLY);
    ssize_t n = f >= 0 ? read(f, out, len) : -1;
    if (f >= 0) close(f);
    *olen = n > 0 ? (size_t)n : 0;
    return n > 0 ? 0 : -1;
}
static int s_send(void* c, const unsigned char* b, size_t n) { return (int)send(*(int*)c, b, n, 0); }
static int s_recv(void* c, unsigned char* b, size_t n) { return (int)recv(*(int*)c, b, n, 0); }

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    mbedtls_entropy_context ent; mbedtls_ctr_drbg_context drbg; mbedtls_x509_crt roots;
    mbedtls_ssl_context ssl; mbedtls_ssl_config cfg;
    mbedtls_entropy_init(&ent); mbedtls_ctr_drbg_init(&drbg); mbedtls_x509_crt_init(&roots);
    mbedtls_ssl_init(&ssl); mbedtls_ssl_config_init(&cfg);
    if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &ent, (const unsigned char*)"t", 1)) { puts("drbg"); return 1; }
    int bad = mbedtls_x509_crt_parse(&roots, (const unsigned char*)neos_ca_roots, neos_ca_roots_len);
    printf("roots: %s (%d not read)\n", bad < 0 ? "FAILED" : "read", bad > 0 ? bad : 0);
    if (argc > 3) {
        static char pem[16384]; FILE* f = fopen(argv[3], "rb");
        size_t m = f ? fread(pem, 1, sizeof pem - 1, f) : 0; if (f) fclose(f); pem[m] = 0;
        if (!m || mbedtls_x509_crt_parse(&roots, (const unsigned char*)pem, m + 1) != 0) { puts("extra CA not read"); return 1; }
    }
    mbedtls_ssl_config_defaults(&cfg, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    mbedtls_ssl_conf_authmode(&cfg, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&cfg, &roots, NULL);
    mbedtls_ssl_conf_rng(&cfg, mbedtls_ctr_drbg_random, &drbg);
    mbedtls_ssl_setup(&ssl, &cfg);
    mbedtls_ssl_set_hostname(&ssl, argv[2]);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)atoi(argv[1])) };
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    if (connect(fd, (struct sockaddr*)&a, sizeof a)) { puts("no server"); return 1; }
    mbedtls_ssl_set_bio(&ssl, &fd, s_send, s_recv, NULL);
    int e = mbedtls_ssl_handshake(&ssl);
    if (e) { printf("handshake failed -0x%04x\n", -e); return 1; }
    printf("handshake ok: %s\n", mbedtls_ssl_get_ciphersuite(&ssl));
    const char* req = "GET / HTTP/1.0\r\n\r\n";
    mbedtls_ssl_write(&ssl, (const unsigned char*)req, strlen(req));
    unsigned char buf[512] = { 0 };
    int n = mbedtls_ssl_read(&ssl, buf, sizeof buf - 1);
    if (n > 0) { char* nl = strchr((char*)buf, '\r'); if (nl) *nl = 0; printf("answer: %s\n", buf); }
    return n > 0 ? 0 : 1;
}
