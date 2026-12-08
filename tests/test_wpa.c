/* test_wpa.c: cyw43.nb's WPA2 4-way handshake against an access point
 * written here, separately, from 802.11 (12.7.6), with no Pi and no chip.
 *
 * cyw43.nb and crypto.nb run in the real parser and interpreter. cyw43's
 * host functions are stubs, except: sdio_put records every frame it would
 * send, wifi_say prints, host_mmio_read is a clock that moves 1 ms per
 * read, and crypto_* call crypto.nb (copying buffers the way the kernel's
 * bridge does). The access point here builds messages 1 and 3 and checks
 * messages 2 and 4: framing, key info, replay counter, nonces, the RSN
 * element, the MICs, and the keys handed to the chip (wsec_key). The
 * PTK is derived here from the spec's PRF input, not with cyw43's code;
 * the group key is wrapped with this file's own AES (FIPS-197) and key
 * wrap (RFC 3394), both checked first against their published vectors.
 *
 * usage: wpatest modules/shell/crypto.nb modules/shell/cyw43.nb
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"

static int fails;
#define CHECK(c, msg) do { if (c) printf("  %-60s OK\n", msg); \
    else { printf("  %-60s FAILED\n", msg); fails++; } } while (0)

/* ── AES-128 encryption and RFC 3394 key wrap (the access point's) ── */
static uint8_t sbox[256];
static uint8_t xt(uint8_t a) { return (uint8_t)((a << 1) ^ ((a & 0x80) ? 0x1B : 0)); }
static uint8_t gmul(uint8_t a, uint8_t b) {
    uint8_t r = 0;
    while (b) { if (b & 1) r ^= a; a = xt(a); b >>= 1; }
    return r;
}
static void sbox_init(void) {
    for (int i = 0; i < 256; i++) {
        uint8_t inv = 0;
        if (i) for (int j = 1; j < 256; j++) if (gmul((uint8_t)i, (uint8_t)j) == 1) { inv = (uint8_t)j; break; }
        uint8_t s = inv, x = inv;
        for (int k = 0; k < 4; k++) { x = (uint8_t)((x << 1) | (x >> 7)); s ^= x; }
        sbox[i] = s ^ 0x63;
    }
}
static void aes128_enc(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]) {
    uint8_t w[176], s[16], t[16], rc = 1;
    memcpy(w, key, 16);
    for (int i = 16; i < 176; i += 4) {
        uint8_t k[4] = { w[i - 4], w[i - 3], w[i - 2], w[i - 1] };
        if (i % 16 == 0) {
            uint8_t f = k[0];
            k[0] = sbox[k[1]] ^ rc; k[1] = sbox[k[2]]; k[2] = sbox[k[3]]; k[3] = sbox[f];
            rc = xt(rc);
        }
        for (int j = 0; j < 4; j++) w[i + j] = w[i - 16 + j] ^ k[j];
    }
    for (int i = 0; i < 16; i++) s[i] = in[i] ^ w[i];
    for (int r = 1; r <= 10; r++) {
        for (int i = 0; i < 16; i++) s[i] = sbox[s[i]];
        for (int c = 0; c < 4; c++) for (int rw = 0; rw < 4; rw++) t[c * 4 + rw] = s[((c + rw) % 4) * 4 + rw];
        if (r < 10) for (int c = 0; c < 4; c++) {
            uint8_t* a = t + c * 4, b0 = a[0], b1 = a[1], b2 = a[2], b3 = a[3];
            a[0] = gmul(b0, 2) ^ gmul(b1, 3) ^ b2 ^ b3;
            a[1] = b0 ^ gmul(b1, 2) ^ gmul(b2, 3) ^ b3;
            a[2] = b0 ^ b1 ^ gmul(b2, 2) ^ gmul(b3, 3);
            a[3] = gmul(b0, 3) ^ b1 ^ b2 ^ gmul(b3, 2);
        }
        for (int i = 0; i < 16; i++) s[i] = t[i] ^ w[r * 16 + i];
    }
    memcpy(out, s, 16);
}
/* RFC 3394: n 64-bit blocks of p, out gets 8 more bytes */
static void aes_wrap(const uint8_t kek[16], const uint8_t* p, int n, uint8_t* out) {
    uint8_t a[8], b[16];
    memset(a, 0xA6, 8);
    memcpy(out + 8, p, (size_t)n * 8);
    for (int j = 0; j < 6; j++)
        for (int i = 1; i <= n; i++) {
            memcpy(b, a, 8); memcpy(b + 8, out + i * 8, 8);
            aes128_enc(kek, b, b);
            uint32_t tt = (uint32_t)(n * j + i);
            memcpy(a, b, 8);
            a[7] ^= tt & 0xFF; a[6] ^= (tt >> 8) & 0xFF; a[5] ^= (tt >> 16) & 0xFF; a[4] ^= tt >> 24;
            memcpy(out + i * 8, b + 8, 8);
        }
    memcpy(out, a, 8);
}
static int unhex(const char* h, uint8_t* o) {
    int n = 0;
    for (; h[0] && h[1]; h += 2) { unsigned v; sscanf(h, "%2x", &v); o[n++] = (uint8_t)v; }
    return n;
}

/* ── the two modules ── */
static nb_program *A, *B;
static uint32_t clockv;

typedef struct { uint8_t d[2048]; int n; } frame;
static frame sent[32];
static int nsent;

static void rd(nb_program* p, uint32_t a, void* o, size_t n) { size_t g; nb_program_mem_read(p, a, o, n, &g); }
static void wr(nb_program* p, uint32_t a, const void* s, size_t n) { nb_program_mem_write(p, a, s, n); }
static uint32_t rd32(nb_program* p, uint32_t a) { uint32_t v = 0; rd(p, a, &v, 4); return v; }
static void wr32(nb_program* p, uint32_t a, uint32_t v) { wr(p, a, &v, 4); }

typedef struct { int np, ret; } shape;

static int h_stub(void* u, int32_t* st, int* sp) {
    shape* s = u; *sp -= s->np;
    if (s->ret) st[(*sp)++] = 0;
    return 0;
}
static int h_clock(void* u, int32_t* st, int* sp) {
    (void)u; *sp -= 1; clockv += 1000; st[(*sp)++] = (int32_t)clockv; return 0;
}
/* sdio_put(fn, block, addr, buf, len): keep what would go to the chip */
static int h_put(void* u, int32_t* st, int* sp) {
    (void)u; *sp -= 5;
    uint32_t a = (uint32_t)st[*sp + 3]; int n = st[*sp + 4];
    if (nsent < 32 && n > 0 && n <= 2048) { rd(B, a, sent[nsent].d, (size_t)n); sent[nsent].n = n; nsent++; }
    st[(*sp)++] = 0; return 0;
}
static int h_say(void* u, int32_t* st, int* sp) {
    (void)u; *sp -= 2;
    char t[512]; int n = st[*sp + 1]; if (n > 511) n = 511; if (n < 0) n = 0;
    rd(B, (uint32_t)st[*sp], t, (size_t)n); t[n] = 0;
    printf("    | %s\n", t);
    st[(*sp)++] = 0; return 0;
}
/* crypto_x(in1, l1, in2, l2, out, outlen) in crypto.nb */
static int crypto_call(const char* fn, const void* i1, int l1, const void* i2, int l2, void* out, int ol) {
    enum { X1 = 0x6000, X2 = 0x7000, XO = 0x8000 };
    if (l1) wr(A, X1, i1, (size_t)l1);
    if (l2) wr(A, X2, i2, (size_t)l2);
    int32_t args[6] = { X1, l1, X2, l2, XO, ol };
    nb_interp_opts o = { 0 }; o.instructions_max = 2000000000;
    nb_interp_result r = nb_interp_call(A, fn, args, 6, &o);
    if (r.trapped) { printf("  crypto trap in %s: %s\n", fn, o.trap_msg); fails++; }
    if (ol) rd(A, XO, out, (size_t)ol);
    return r.value;
}
/* crypto_sha1(buf, n, out, outlen) */
static int h_sha1(void* u, int32_t* st, int* sp) {
    *sp -= 4;
    int32_t* a = st + *sp;
    static uint8_t b1[4096], bo[20];
    int l1 = a[1] > 4096 ? 4096 : a[1] < 0 ? 0 : a[1];
    if (l1) rd(B, (uint32_t)a[0], b1, (size_t)l1);
    if (l1) wr(A, 0x6000, b1, (size_t)l1);
    int32_t args[4] = { 0x6000, l1, 0x8000, 20 };
    nb_interp_opts o = { 0 }; o.instructions_max = 2000000000;
    nb_interp_result r = nb_interp_call(A, (const char*)u, args, 4, &o);
    rd(A, 0x8000, bo, 20);
    wr(B, (uint32_t)a[2], bo, 20);
    st[(*sp)++] = r.value; return 0;
}

static int h_crypto(void* u, int32_t* st, int* sp) {
    *sp -= 6;
    int32_t* a = st + *sp;
    if (getenv("WPADEBUG")) printf("  host %s(%d, %d, %d, %d, %d, %d)\n", (const char*)u, a[0], a[1], a[2], a[3], a[4], a[5]);
    static uint8_t b1[4096], b2[4096], bo[4096];
    int l1 = a[1] > 4096 ? 4096 : a[1], l2 = a[3] > 4096 ? 4096 : a[3], ol = a[5] > 4096 ? 4096 : a[5];
    if (l1 > 0) rd(B, (uint32_t)a[0], b1, (size_t)l1);
    if (l2 > 0) rd(B, (uint32_t)a[2], b2, (size_t)l2);
    int v = crypto_call((const char*)u, b1, l1 > 0 ? l1 : 0, b2, l2 > 0 ? l2 : 0, bo, ol > 0 ? ol : 0);
    if (ol > 0) wr(B, (uint32_t)a[4], bo, (size_t)ol);
    st[(*sp)++] = v; return 0;
}

static char* slurp(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) { printf("cannot open %s\n", path); exit(1); }
    static char* bufs[8]; static int k;   /* three files are read: [2] wrote past it */
    char* s = bufs[k++] = malloc(1 << 22);
    size_t n = fread(s, 1, (1 << 22) - 1, f); s[n] = 0; fclose(f);
    return s;
}
static nb_program* load(const char* path, const nb_host_binding* hb, int nhb) {
    char* src = slurp(path);
    nb_module* m = nb_parse(src, path);
    nb_bytecode* bc = nb_emit_bytecode(m, 1);
    if (!bc) { printf("%s: emit failed\n", path); exit(1); }
    nb_program* p = nb_program_link(bc, hb, nhb);
    if (!p) { printf("%s: link failed\n", path); exit(1); }
    return p;
}
/* a `const NAME value` from cyw43.nb, so the test follows its layout */
static const char* cyw_src;
static uint32_t K(const char* name) {
    char pat[64]; snprintf(pat, sizeof pat, "\nconst %s ", name);
    const char* p = strstr(cyw_src, pat);
    if (!p) { printf("no const %s in cyw43.nb\n", name); exit(1); }
    return (uint32_t)strtoul(p + strlen(pat), 0, 0);
}
static int callB(const char* fn, const int32_t* args, int n) {
    nb_interp_opts o = { 0 }; o.instructions_max = 2000000000;
    nb_interp_result r = nb_interp_call(B, fn, args, n, &o);
    if (r.trapped) { printf("  trap in %s: %s\n", fn, o.trap_msg); fails++; }
    return r.value;
}

/* ── frames ── */
static const uint8_t AA[6] = { 0x0a, 0xbb, 0xcc, 0xdd, 0xee, 0xff };   /* the access point */
static const uint8_t SPA[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };  /* the Pi */
static const uint8_t RSN_PSK[22] = { 0x30, 0x14, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4,
                                     1, 0, 0, 0x0f, 0xac, 2, 0, 0 };

static void be16(uint8_t* p, int v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static int get16(const uint8_t* p) { return p[0] << 8 | p[1]; }

/* an EAPOL-Key frame from the AP, inside SDPCM (channel 2) and BDC
 * headers, as the chip hands it up; written to RXB. Returns its length. */
static int ap_frame(uint8_t* out, int info, const uint8_t replay[8], const uint8_t* nonce,
                    const uint8_t* rsc, const uint8_t* kd, int kdlen, const uint8_t* kck) {
    memset(out, 0, 2048);
    uint8_t* eth = out + 12 + 4;
    uint8_t* e = eth + 14;
    out[5] = 2; out[7] = 12;                 /* channel 2, data at 12 */
    out[12] = 0x20;                          /* BDC version 2, data offset 0 */
    memcpy(eth, SPA, 6); memcpy(eth + 6, AA, 6); eth[12] = 0x88; eth[13] = 0x8E;
    e[0] = 2; e[1] = 3; be16(e + 2, 95 + kdlen); e[4] = 2;
    be16(e + 5, info); be16(e + 7, 16);
    memcpy(e + 9, replay, 8);
    if (nonce) memcpy(e + 17, nonce, 32);
    if (rsc) memcpy(e + 65, rsc, 8);
    be16(e + 97, kdlen);
    if (kdlen) memcpy(e + 99, kd, (size_t)kdlen);
    int elen = 99 + kdlen;
    if (kck) {
        uint8_t mic[20];
        crypto_call("crypto_hmac_sha1", kck, 16, e, elen, mic, 20);
        memcpy(e + 81, mic, 16);
    }
    int n = 12 + 4 + 14 + elen;
    out[0] = (uint8_t)n; out[1] = (uint8_t)(n >> 8);
    out[2] = (uint8_t)~n; out[3] = (uint8_t)(~n >> 8);
    return n;
}

/* the last data frame (channel 2) sent: its EAPOL part, or NULL */
static uint8_t* last_eapol(int from, int* elen) {
    for (int i = nsent - 1; i >= from; i--) {
        uint8_t* f = sent[i].d;
        if ((f[5] & 15) != 2) continue;
        uint8_t* eth = f + f[7]; eth += 4 + eth[3] * 4;
        if (get16(eth + 12) != 0x888E) continue;
        *elen = 4 + get16(eth + 14 + 2);
        return eth;
    }
    return NULL;
}
static int mic_ok(const uint8_t* e, int elen, const uint8_t* kck) {
    uint8_t c[1024], mic[20];
    memcpy(c, e, (size_t)elen); memset(c + 81, 0, 16);
    crypto_call("crypto_hmac_sha1", kck, 16, c, elen, mic, 20);
    return memcmp(mic, e + 81, 16) == 0;
}
/* the wsec_key payloads sent (iovar "wsec_key\0" + 164 bytes) */
static uint8_t* wsec_key(int from, int which) {
    int k = 0;
    for (int i = from; i < nsent; i++) {
        uint8_t* f = sent[i].d;
        if ((f[5] & 15) != 0) continue;
        uint8_t* cdc = f + f[7];
        if (memcmp(cdc + 16, "wsec_key", 9) == 0 && k++ == which) return cdc + 16 + 9;
    }
    return NULL;
}

int main(int argc, char** argv) {
    if (argc < 3) { printf("usage: wpatest crypto.nb cyw43.nb\n"); return 2; }
    sbox_init();
    puts("wpa: the access point's own AES and key wrap");
    {
        uint8_t k[16], p[16], c[16], want[32], w[24];
        unhex("000102030405060708090a0b0c0d0e0f", k);
        unhex("00112233445566778899aabbccddeeff", p);
        unhex("69c4e0d86a7b0430d8cdb78070b4c55a", want);
        aes128_enc(k, p, c);
        CHECK(!memcmp(c, want, 16), "AES-128 (FIPS-197 C.1)");
        unhex("1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5", want);
        aes_wrap(k, p, 2, w);
        CHECK(!memcmp(w, want, 24), "key wrap (RFC 3394 4.1)");
    }

    {
        /* crypto.nb asks host_providers for a device PBKDF2: none here */
        static shape c1 = { 1, 1 }, c5 = { 5, 1 };
        static nb_host_binding chb[] = {
            { "host_providers", 1, 1, h_stub, &c1 },
            { "host_pbkdf2", 5, 1, h_stub, &c5 },
        };
        A = load(argv[1], chb, 2);
    }
    { int32_t z[4] = { 0x6000, 0, 0x8000, 20 }; nb_interp_opts o = { 0 }; nb_interp_call(A, "crypto_sha1", z, 4, &o); }
    cyw_src = slurp(argv[2]);
    static shape s00 = { 0, 1 }, s1 = { 1, 1 }, s2 = { 2, 1 }, s2v = { 2, 0 }, s3 = { 3, 1 },
                 s4 = { 4, 1 }, s5 = { 5, 1 };
    nb_host_binding hb[] = {
        { "host_mmio_read", 1, 1, h_clock, 0 },
        { "host_mmio_write", 2, 0, h_stub, &s2v },
        { "host_fw_prop", 3, 1, h_stub, &s3 },
        { "host_data_size", 2, 1, h_stub, &s2 },
        { "host_data_read_at", 5, 1, h_stub, &s5 },
        { "sdio_setup", 0, 1, h_stub, &s00 },
        { "sdio_start", 0, 1, h_stub, &s00 },
        { "sdio_rw8", 4, 1, h_stub, &s4 },
        { "sdio_get", 5, 1, h_stub, &s5 },
        { "sdio_put", 5, 1, h_put, 0 },
        { "sdio_clock", 1, 1, h_stub, &s1 },
        { "sdio_err", 0, 1, h_stub, &s00 },
        { "sdio_status", 0, 1, h_stub, &s00 },
        { "wifi_say", 2, 1, h_say, 0 },
        { "crypto_sha1", 4, 1, h_sha1, "crypto_sha1" },
        { "crypto_hmac_sha1", 6, 1, h_crypto, "crypto_hmac_sha1" },
        { "crypto_prf", 6, 1, h_crypto, "crypto_prf" },
        { "crypto_pmk", 6, 1, h_crypto, "crypto_pmk" },
        { "crypto_aes_unwrap", 6, 1, h_crypto, "crypto_aes_unwrap" },
    };
    B = load(argv[2], hb, (int)(sizeof hb / sizeof hb[0]));

    const uint32_t RXB = K("RXB"), MACB = K("MACB"), WPMK = K("WPMK"), WST = K("WST"),
                   WRSN = K("WRSN"), WRSNL = K("WRSNL"), S_EQN = K("S_EQN"), EQB = K("EQB");
    uint8_t f[2048], t[2048];

    puts("wpa: the RSN element given to the chip before the join (wpaie)");
    callB("rsn_default", 0, 0);
    rd(B, WRSN, t, 22);
    CHECK(rd32(B, WRSNL) == 22 && !memcmp(t, RSN_PSK, 22), "WPA2-PSK, CCMP: 30 14 ... 00 0f ac 02 00 00");

    /* the network: its key, the Pi's address */
    const char* ssid = "neos-test";
    const char* pass = "correct horse battery";
    uint8_t pmk[32];
    crypto_call("crypto_pmk", pass, (int)strlen(pass), ssid, (int)strlen(ssid), pmk, 32);
    wr(B, WPMK, pmk, 32);
    wr(B, MACB, SPA, 6);
    wr32(B, WST, 0);
    wr32(B, WRSNL, 0);              /* as join_run leaves it: message 1 reads it from the chip */

    puts("wpa: message 1 in, message 2 out");
    uint8_t anonce[32], replay[8] = { 0, 0, 0, 0, 0, 0, 0, 1 };
    for (int i = 0; i < 32; i++) anonce[i] = (uint8_t)(0xA0 + i);
    int n = ap_frame(f, 0x008A, replay, anonce, 0, 0, 0, 0);
    wr(B, RXB, f, (size_t)n);
    int from = nsent;
    int32_t a1[1] = { n };
    callB("eapol_rx", a1, 1);
    int elen = 0;
    if (getenv("WPADEBUG")) for (int i = from; i < nsent; i++) printf("  sent %d: %d bytes, channel %d\n", i, sent[i].n, sent[i].d[5] & 15);
    uint8_t* m2 = last_eapol(from, &elen);
    CHECK(m2 != NULL, "message 2 sent (channel 2, type 0x888E)");
    if (!m2) goto done;
    uint8_t* eth = m2;
    uint8_t* e = eth + 14;
    CHECK(!memcmp(eth, AA, 6) && !memcmp(eth + 6, SPA, 6), "to the AP, from the Pi");
    CHECK(e[1] == 3 && e[4] == 2, "EAPOL-Key, RSN descriptor");
    CHECK(get16(e + 5) == 0x010A, "key info 0x010A (pairwise, MIC, HMAC-SHA1/AES)");
    CHECK(!memcmp(e + 9, replay, 8), "replay counter echoed");
    CHECK(get16(e + 97) == 22 && !memcmp(e + 99, RSN_PSK, 22), "key data: the same RSN element as wpaie");
    uint8_t snonce[32];
    memcpy(snonce, e + 17, 32);
    int zero = 1;
    for (int i = 0; i < 32; i++) if (snonce[i]) zero = 0;
    if (getenv("WPADEBUG")) { printf("  snonce "); for (int i = 0; i < 32; i++) printf("%02x", snonce[i]); printf("\n"); }
    CHECK(!zero && memcmp(snonce, anonce, 32), "a nonce of its own");

    /* the PTK, from 802.11's PRF input */
    uint8_t ab[99], ptk[48];
    memcpy(ab, "Pairwise key expansion", 22); ab[22] = 0;
    int aafirst = memcmp(AA, SPA, 6) < 0;
    memcpy(ab + 23, aafirst ? AA : SPA, 6); memcpy(ab + 29, aafirst ? SPA : AA, 6);
    int afirst = memcmp(anonce, snonce, 32) < 0;
    memcpy(ab + 35, afirst ? anonce : snonce, 32); memcpy(ab + 67, afirst ? snonce : anonce, 32);
    crypto_call("crypto_prf", pmk, 32, ab, 99, ptk, 48);
    CHECK(mic_ok(e, elen, ptk), "its MIC, with the KCK of the PTK made here");

    puts("wpa: message 3 in (group key wrapped), message 4 out, keys to the chip");
    uint8_t gtk[16], kd[64], wrapped[72], rsc[8] = { 1, 2, 3, 4, 5, 6, 0, 0 };
    for (int i = 0; i < 16; i++) gtk[i] = (uint8_t)(0x30 + i);
    int k = 0;
    memcpy(kd, RSN_PSK, 22); k = 22;                         /* the AP's RSN element */
    kd[k++] = 0xDD; kd[k++] = 22; kd[k++] = 0; kd[k++] = 0x0f; kd[k++] = 0xac; kd[k++] = 1;
    kd[k++] = 1; kd[k++] = 0;                                /* key id 1, tx 0 */
    memcpy(kd + k, gtk, 16); k += 16;
    while (k % 8) { kd[k++] = 0xDD; if (k % 8) kd[k++] = 0; }  /* padding: dd 00 ... */
    aes_wrap(ptk + 16, kd, k / 8, wrapped);
    replay[7] = 2;
    n = ap_frame(f, 0x13CA, replay, anonce, rsc, wrapped, k + 8, ptk);
    memcpy(t, f, (size_t)n);                                  /* kept for the bad-MIC case */
    wr(B, RXB, f, (size_t)n);
    from = nsent;
    callB("eapol_rx", (int32_t[]){ n }, 1);
    uint8_t* m4 = last_eapol(from, &elen);
    CHECK(m4 != NULL, "message 4 sent");
    if (m4) {
        e = m4 + 14;
        CHECK(get16(e + 5) == 0x030A, "key info 0x030A (pairwise, MIC, secure)");
        CHECK(!memcmp(e + 9, replay, 8), "replay counter of message 3");
        CHECK(get16(e + 97) == 0, "no key data");
        CHECK(mic_ok(e, elen, ptk), "its MIC");
    }
    uint8_t* pk = wsec_key(from, 0);
    uint8_t* gk = wsec_key(from, 1);
    CHECK(pk && rd32(B, 0) == rd32(B, 0), "pairwise key sent (wsec_key)");
    if (pk) {
        uint32_t v[2]; memcpy(v, pk, 8);
        uint32_t algo, flags; memcpy(&algo, pk + 112, 4); memcpy(&flags, pk + 116, 4);
        CHECK(v[0] == 0 && v[1] == 16 && !memcmp(pk + 8, ptk + 32, 16), "  index 0, 16 bytes: the TK (PTK 32-47)");
        CHECK(algo == 4 && flags == 0 && !memcmp(pk + 156, AA, 6), "  AES-CCM, flags 0, the AP's address");
    }
    CHECK(gk != NULL, "group key sent (wsec_key)");
    if (gk) {
        uint32_t v[2]; memcpy(v, gk, 8);
        uint32_t algo, flags, ivi, hi; uint16_t lo;
        memcpy(&algo, gk + 112, 4); memcpy(&flags, gk + 116, 4); memcpy(&ivi, gk + 132, 4);
        memcpy(&hi, gk + 140, 4); memcpy(&lo, gk + 144, 2);
        uint8_t z[6] = { 0 };
        CHECK(v[0] == 1 && v[1] == 16 && !memcmp(gk + 8, gtk, 16), "  index 1, 16 bytes: the GTK, unwrapped");
        CHECK(algo == 4 && flags == 2 && !memcmp(gk + 156, z, 6), "  AES-CCM, flags 2 (primary), no address");
        CHECK(ivi == 1 && hi == 0x06050403 && lo == 0x0201, "  receive counter from the RSC");
    }
    CHECK((int32_t)rd32(B, WST) == 2, "state: keys in place (WST 2)");

    puts("wpa: message 3 with a wrong MIC is refused");
    t[12 + 4 + 14 + 81] ^= 1;
    wr32(B, WST, 1);
    wr(B, RXB, t, (size_t)n);
    from = nsent;
    callB("eapol_rx", (int32_t[]){ n }, 1);
    CHECK((int32_t)rd32(B, WST) == -1 && last_eapol(from, &elen) == NULL, "no message 4, state -1");

    puts("wpa: an EAPOL frame that comes while a command waits is kept");
    n = ap_frame(f, 0x008A, replay, anonce, 0, 0, 0, 0);
    wr(B, RXB, f, (size_t)n);
    wr32(B, S_EQN, 0);
    callB("hold_frame", (int32_t[]){ n }, 1);
    rd(B, EQB, t, (size_t)n);
    CHECK(rd32(B, S_EQN) == (uint32_t)n && !memcmp(t, f, (size_t)n), "kept whole in EQB");
    f[12 + 4 + 12] = 0x08; f[12 + 4 + 13] = 0x00;            /* IPv4, not EAPOL */
    wr(B, RXB, f, (size_t)n);
    wr32(B, S_EQN, 0);
    callB("hold_frame", (int32_t[]){ n }, 1);
    CHECK(rd32(B, S_EQN) == 0, "other data is not kept");

    puts("wpa: Ethernet frames on the data channel (wl_send, wl_recv)");
    {
        uint8_t fr[60], got[200];
        memcpy(fr, AA, 6); memcpy(fr + 6, SPA, 6); fr[12] = 0x08; fr[13] = 0x06;   /* ARP */
        for (int i = 14; i < 60; i++) fr[i] = (uint8_t)i;
        uint32_t S_STATE = K("S_STATE"), RXB2 = K("RXB");
        wr32(B, S_STATE, 0);
        wr(B, 50000, fr, 60);
        CHECK(callB("wl_send", (int32_t[]){ 50000, 60 }, 2) == -1, "not linked: refused");
        wr32(B, S_STATE, 3);
        from = nsent;
        CHECK(callB("wl_send", (int32_t[]){ 50000, 60 }, 2) == 60 && nsent == from + 1, "linked: sent");
        uint8_t* f2 = sent[from].d;
        CHECK((f2[5] & 15) == 2 && f2[7] == 12 && f2[12] == 0x20 && (f2[0] | f2[1] << 8) == 76 && !memcmp(f2 + 16, fr, 60),
              "channel 2, BDC version 2, the frame after the headers");
        /* in: as the Pi showed it, data at offset 14, BDC 0x620 */
        memset(got, 0, sizeof got);
        memset(t, 0, 200); t[5] = 2; t[7] = 14; t[14] = 0x20; t[15] = 6;
        memcpy(t + 18, fr, 60);
        wr(B, RXB2, t, 78);
        int k = callB("rx_eth", (int32_t[]){ 78, 50200, 200 }, 3);
        rd(B, 50200, got, 60);
        CHECK(k == 60 && !memcmp(got, fr, 60), "a received frame: the Ethernet frame past the headers");
        t[5] = 1; wr(B, RXB2, t, 78);
        CHECK(callB("rx_eth", (int32_t[]){ 78, 50200, 200 }, 3) == 0, "an event is not a data frame");
    }

done:
    printf("wpa: %s\n", fails ? "FAILED" : "the handshake passes");
    return fails != 0;
}
