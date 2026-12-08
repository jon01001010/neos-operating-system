/* fuzz.c: hostile frames into host_net_input, the same entry ip.nb uses.
 *
 * A bounded, seeded campaign (no libFuzzer on this machine): each step
 * builds one frame of a chosen kind, often well formed with the right
 * addresses, ports, DHCP xid, DNS id and TCP sequence numbers (taken
 * from what lwIP sent), then maybe mutates it (bit flips, cuts, random
 * bytes), and maybe fixes the checksums again; or makes a host call
 * (open, read, write, close, state on any handle, TLS open and state).
 * lwIP and neos_net.c run with ASan and UBSan; any report stops the run.
 * "[lwip] assert" lines (lwIP's checks print and go on, see port/arch/cc.h)
 * are counted by the README's grep.
 *
 * usage: fuzz SEED STEPS [dhcp]   (dhcp: keep DHCP running and answer it)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "glue.h"

static uint32_t rs;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static int R(int n) { return n > 0 ? (int)(rnd() % (unsigned)n) : 0; }
static void rbytes(uint8_t* p, int n) { for (int i = 0; i < n; i++) p[i] = (uint8_t)rnd(); }
static void be16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void be32(uint8_t* p, uint32_t v) { be16(p, (uint16_t)(v >> 16)); be16(p + 2, (uint16_t)v); }
static uint16_t g16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t g32(const uint8_t* p) { return (uint32_t)g16(p) << 16 | g16(p + 2); }

/* what lwIP last sent that a peer would answer */
static int n_syn, n_dnsq, n_dhcpq, n_readok, n_estab;
static uint32_t dhcp_xid; static int have_xid;
static uint16_t dns_port, dns_id; static uint8_t dns_q[300]; static int dns_qn;
typedef struct { uint32_t ip; uint16_t lport, port; uint32_t snd, rcv; int up; } tpeer;
static tpeer tp[8];

static void watch(const uint8_t* f, int n) {
    if (n < 34 || f[12] != 8 || f[13] != 0) return;
    int hl = (f[14] & 15) * 4; const uint8_t* l4 = f + 14 + hl;
    if (f[23] == 17 && n >= 14 + hl + 8) {
        uint16_t sp = g16(l4), dp = g16(l4 + 2);
        if (dp == 67 && n >= 14 + hl + 8 + 240) { dhcp_xid = g32(l4 + 8 + 4); have_xid = 1; n_dhcpq++; }
        if (dp == 53) {
            dns_port = sp; dns_id = g16(l4 + 8); n_dnsq++;
            dns_qn = n - (14 + hl + 8); if (dns_qn > 300) dns_qn = 300;
            memcpy(dns_q, l4 + 8, (size_t)dns_qn);
        }
    }
    if (f[23] == 6 && n >= 14 + hl + 20) {
        uint32_t dst; memcpy(&dst, f + 30, 4);
        uint16_t sp = g16(l4), dp = g16(l4 + 2);
        uint8_t fl = l4[13];
        int iplen = g16(f + 16), thl = (l4[12] >> 4) * 4, dl = iplen - hl - thl;
        tpeer* p = NULL;
        for (int i = 0; i < 8; i++) if (tp[i].up && tp[i].lport == sp && tp[i].port == dp && tp[i].ip == dst) p = &tp[i];
        if (!p && (fl & 0x02)) {          /* a SYN: a new peer, which answers SYN-ACK */
            int i = R(8); p = &tp[i];
            p->ip = dst; p->lport = sp; p->port = dp; p->rcv = g32(l4 + 4) + 1; p->snd = rnd(); p->up = 1;
            uint8_t a[100]; uint8_t mss[4] = { 2, 4, 5, 0xb4 };
            int m = mk_tcp(a, p->ip, MY_IP, p->port, p->lport, p->snd, p->rcv, 0x12, 65535, mss, 4, NULL, 0);
            p->snd++; n_syn++;
            g_give(a, m);
            return;
        }
        if (p && dl > 0) p->rcv = g32(l4 + 4) + (uint32_t)dl;
        if (p && (fl & 0x04)) p->up = 0;
    }
}
static void drain(void) {
    uint8_t f[1600]; int n, k = 0;
    while (k++ < 64 && (n = g_take(f, sizeof f)) > 0) {
        if (n >= 42 && f[12] == 8 && f[13] == 6 && g16(f + 20) == 1) {
            uint32_t tpa; memcpy(&tpa, f + 38, 4);
            uint8_t r[64]; int m = mk_arp(r, 2, PEER_MAC, tpa, MY_MAC, MY_IP);
            g_give(r, m);
        } else watch(f, n);
    }
}

/* recompute IP and L4 checksums of a frame in place (as far as it holds together) */
static void fix(uint8_t* f, int n) {
    if (n < 34 || f[12] != 8 || f[13] != 0) return;
    int hl = (f[14] & 15) * 4; if (hl < 20 || 14 + hl > n) return;
    f[24] = f[25] = 0; be16(f + 24, csum(f + 14, hl, 0));
    int len = g16(f + 16) - hl; if (len < 0 || 14 + hl + len > n) len = n - 14 - hl;
    uint8_t* l = f + 14 + hl; uint32_t src, dst; memcpy(&src, f + 26, 4); memcpy(&dst, f + 30, 4);
    uint8_t ph[12]; memcpy(ph, &src, 4); memcpy(ph + 4, &dst, 4); ph[8] = 0; ph[9] = f[23]; be16(ph + 10, (uint16_t)len);
    uint32_t s = 0; for (int i = 0; i < 12; i += 2) s += (uint32_t)(ph[i] << 8 | ph[i + 1]);
    if (f[23] == 6 && len >= 20) { l[16] = l[17] = 0; be16(l + 16, csum(l, len, s)); }
    if (f[23] == 17 && len >= 8) { l[6] = l[7] = 0; uint16_t c = csum(l, len, s); be16(l + 6, c ? c : 0xffff); }
    if (f[23] == 1 && len >= 4) { l[2] = l[3] = 0; be16(l + 2, csum(l, len, 0)); }
}
static void mutate(uint8_t* f, int* n) {
    int k = 1 + R(8);
    for (int i = 0; i < k; i++) {
        switch (R(6)) {
        case 0: case 1: f[14 + R(*n - 14)] ^= (uint8_t)(1 << R(8)); break;
        case 2: f[14 + R(*n - 14)] = (uint8_t)rnd(); break;
        case 3: { int a = 14 + R(*n - 14); be16(f + (a < *n - 1 ? a : 14), (uint16_t)(R(4) == 0 ? 0xffff : R(3) == 0 ? 0 : rnd())); } break;
        case 4: *n = 14 + R(*n - 14 + 1); if (*n < 14) *n = 14; break;
        case 5: { int add = R(200); if (*n + add > 1600) add = 1600 - *n; rbytes(f + *n, add); *n += add; } break;
        }
    }
}

static int kinds[16];
static int mk_dhcp(uint8_t* f) {
    uint8_t d[800]; memset(d, 0, sizeof d);
    d[0] = 2; d[1] = 1; d[2] = 6; be32(d + 4, have_xid && R(8) ? dhcp_xid : rnd());
    memcpy(d + 16, "\x0a\x00\x00", 3); d[19] = (uint8_t)(2 + R(3));   /* yiaddr 10.0.0.x */
    memcpy(d + 28, MY_MAC, 6);
    if (R(4) == 0) rbytes(d + 44, 192);                    /* sname, file */
    be32(d + 236, 0x63825363);
    int o = 240;
    uint8_t type = (uint8_t)(R(3) == 0 ? 5 : R(2) ? 2 : 1 + R(8));
    d[o++] = 53; d[o++] = 1; d[o++] = type;
    d[o++] = 54; d[o++] = 4; memcpy(d + o, "\x0a\x00\x00\x01", 4); o += 4;
    int nopt = R(12);
    static const uint8_t codes[] = { 1, 3, 6, 15, 28, 42, 51, 52, 58, 59, 12, 0, 255, 119, 121, 66, 67, 50, 61 };
    for (int i = 0; i < nopt && o < 560; i++) {
        uint8_t c = R(3) ? codes[R(sizeof codes)] : (uint8_t)rnd();
        int l = R(4) == 0 ? R(256) : c == 52 ? 1 : 4 * (1 + R(4));
        if (o + 2 + l > 590) l = 590 - o - 2;
        d[o++] = c; d[o++] = (uint8_t)l;
        rbytes(d + o, l);
        if (c == 52 && l >= 1) d[o] = (uint8_t)R(4);            /* overload: file/sname hold options */
        if ((c == 1 || c == 3 || c == 6) && l >= 4 && R(2)) memcpy(d + o, "\x0a\x00\x00\x01", 4);
        o += l;
    }
    if (R(4)) d[o++] = 255;
    if (R(3) == 0) { int add = R(40); rbytes(d + o, add); o += add; }
    return mk_udp(f, GW_IP, R(3) ? 0xffffffffU : MY_IP, 67, 68, d, o);
}
static int put_name(uint8_t* p, int max) {
    int o = 0;
    switch (R(5)) {
    case 0: p[o++] = 0xc0; p[o++] = 12; break;                                    /* a pointer to the question */
    case 1: p[o++] = (uint8_t)(0xc0 | R(64)); p[o++] = (uint8_t)rnd(); break;      /* any pointer */
    case 2: { int labels = R(70); for (int i = 0; i < labels && o + 66 < max; i++) { int l = R(64); p[o++] = (uint8_t)l; rbytes(p + o, l); o += l; } p[o++] = 0; } break;
    case 3: p[o++] = (uint8_t)(64 + R(128)); rbytes(p + o, 10); o += 10; break;   /* reserved label types */
    default: memcpy(p, "\x04" "evil" "\x04" "test", 10); o = 10; p[o++] = 0; break;
    }
    return o;
}
static int mk_dns(uint8_t* f) {
    uint8_t d[1400]; int o;
    if (dns_qn >= 12 && R(4)) { memcpy(d, dns_q, (size_t)dns_qn); o = dns_qn; }
    else { memset(d, 0, 12); o = 12; o += put_name(d + o, 300); be16(d + o, 1); be16(d + o + 2, 1); o += 4; be16(d + 4, 1); }
    if (R(8)) be16(d, dns_id);
    d[2] = (uint8_t)(0x80 | R(2) * 4); d[3] = (uint8_t)(R(4) == 0 ? rnd() : 0x80);
    int an = R(6); be16(d + 6, (uint16_t)(R(6) == 0 ? rnd() : an));
    if (R(6) == 0) be16(d + 4, (uint16_t)R(5));
    for (int i = 0; i < an && o < 1200; i++) {
        o += put_name(d + o, 1300 - o);
        uint16_t type = R(3) ? 1 : R(2) ? 5 : (uint16_t)rnd();
        be16(d + o, type); be16(d + o + 2, R(6) ? 1 : (uint16_t)rnd()); be32(d + o + 4, rnd()); o += 8;
        int rl = type == 1 && R(4) ? 4 : R(300);
        if (o + 2 + rl > 1350) rl = 1350 - o - 2;
        be16(d + o, (uint16_t)(R(8) ? rl : rnd())); o += 2;
        rbytes(d + o, rl); o += rl;
    }
    return mk_udp(f, GW_IP, MY_IP, 53, R(8) ? dns_port : (uint16_t)rnd(), d, o);
}
static int mk_tcpseg(uint8_t* f) {
    tpeer* p = NULL; int i0 = R(8);
    for (int i = 0; i < 8 && !p; i++) if (tp[(i0 + i) % 8].up) p = &tp[(i0 + i) % 8];
    uint8_t opt[40]; int on = 0;
    int nopt = R(4);
    for (int i = 0; i < nopt && on < 36; i++) {
        switch (R(7)) {
        case 0: opt[on++] = 2; opt[on++] = 4; be16(opt + on, (uint16_t)(R(3) ? R(64) : rnd())); on += 2; break;  /* MSS, often tiny */
        case 1: opt[on++] = 3; opt[on++] = 3; opt[on++] = (uint8_t)R(256); break;                          /* window scale */
        case 2: opt[on++] = 4; opt[on++] = 2; break;
        case 3: opt[on++] = 8; opt[on++] = 10; rbytes(opt + on, 8); on += 8; break;
        case 4: opt[on++] = (uint8_t)rnd(); opt[on++] = (uint8_t)R(3); break;                              /* length 0, 1, 2 */
        case 5: opt[on++] = (uint8_t)rnd(); opt[on++] = (uint8_t)(30 + R(200)); break;                    /* past the header */
        default: opt[on++] = 1; break;
        }
    }
    uint8_t pl[1400]; int pn = R(3) == 0 ? 0 : R(1400); rbytes(pl, pn);
    if (pn && R(2)) memcpy(pl, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n", pn < 48 ? pn : 48);
    uint8_t fl = (uint8_t)(R(3) == 0 ? rnd() : 0x10 | (R(4) == 0 ? 0x01 : 0) | (R(2) ? 0x08 : 0) | (R(10) == 0 ? 0x04 : 0) | (R(10) == 0 ? 0x20 : 0) | (R(15) == 0 ? 0x02 : 0));
    if (!p) {
        return mk_tcp(f, GW_IP, MY_IP, (uint16_t)rnd(), (uint16_t)rnd(), rnd(), rnd(), fl, (uint16_t)rnd(), opt, on, pl, pn);
    }
    uint32_t seq = p->snd, ack = p->rcv;
    switch (R(6)) { case 0: seq += (uint32_t)(R(70000) - 35000); break; case 1: seq = rnd(); break;
                    case 2: ack += (uint32_t)(R(20000) - 10000); break; default: break; }
    int m = mk_tcp(f, p->ip, MY_IP, p->port, p->lport, seq, ack, fl, (uint16_t)(R(5) == 0 ? R(4) : rnd()), opt, on, pl, pn);
    if (seq == p->snd && !(fl & 0x04)) p->snd += (uint32_t)pn + ((fl & 1) ? 1 : 0) + ((fl & 2) ? 1 : 0);
    if (fl & 0x04) p->up = 0;
    return m;
}
static int mk_ipraw(uint8_t* f) {
    uint8_t pl[1500]; int pn = R(1480); rbytes(pl, pn);
    uint8_t proto = (uint8_t)(R(4) == 0 ? rnd() : (uint8_t[]){ 1, 6, 17 }[R(3)]);
    if (proto == 1 && pn >= 8) { pl[0] = (uint8_t)(R(2) ? 8 : R(20)); pl[1] = 0; }
    int m = mk_ip(f, R(4) ? GW_IP : rnd(), R(5) ? MY_IP : R(2) ? 0xffffffffU : rnd(), proto, pl, pn);
    uint8_t* h = f + 14;
    switch (R(6)) {
    case 0: h[0] = (uint8_t)(0x40 | R(16)); break;                           /* IHL: options or nonsense */
    case 1: be16(h + 6, (uint16_t)((R(2) ? 0x2000 : 0) | R(0x2000))); break;  /* fragment: MF and offset */
    case 2: be16(h + 2, (uint16_t)rnd()); break;                             /* total length */
    case 3: be16(h + 6, (uint16_t)(0x2000 | (R(4) * 185))); be16(h + 4, 77); break; /* overlapping fragments of one id */
    default: break;
    }
    return m;
}
static void host_call(void) {
    static const char* hosts[] = { "10.0.0.1", "10.0.0.5", "evil.test", "a.b", "255.255.255.255", "10.0.0.2", "" };
    int h = R(8) - 1;
    switch (R(9)) {
    case 0: g_str(MEM_HOST, hosts[R(7)]); g_call("host_tcp_open", 2, MEM_HOST, R(3) ? 80 : (int32_t)rnd()); break;
    case 1: if (g_call("host_tcp_read", 3, h, MEM_BUF, R(5000)) > 0) n_readok++; break;
    case 2: { int n = R(5000); g_call("host_tcp_write", 3, h, MEM_BUF, n); } break;
    case 3: g_call("host_tcp_close", 1, h); break;
    case 4: if (g_call("host_tcp_state", 1, h) == 3) n_estab++; break;
    case 5: g_str(MEM_HOST, hosts[R(7)]); g_call("host_tls_open", 2, MEM_HOST, 443); break;
    case 6: g_call("host_tls_state", 1, h); break;
    case 7: g_call("host_tls_read", 3, h, MEM_BUF, R(5000)); break;
    case 8: g_call("host_tls_close", 1, h); break;
    }
}

int main(int argc, char** argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    rs = argc > 1 ? (uint32_t)strtoul(argv[1], 0, 0) : 1; if (!rs) rs = 1;
    long steps = argc > 2 ? atol(argv[2]) : 10000;
    int dhcp = argc > 3 && !strcmp(argv[3], "dhcp");
    g_seed(rs * 2654435761u);
    g_init(4);
    g_ifup(!dhcp);
    static const char* names[] = { "eth-random", "arp", "ip-raw", "dhcp", "dns", "tcp", "host-call", "tick" };
    for (long s = 0; s < steps; s++) {
        uint8_t f[1700]; int n = 0, k = R(dhcp ? 9 : 8);
        if (dhcp && k == 8) k = 3;
        switch (k) {
        case 0: n = 14 + R(1587); rbytes(f, n); memcpy(f, R(2) ? MY_MAC : (const uint8_t*)"\xff\xff\xff\xff\xff\xff", 6);
                if (R(2)) be16(f + 12, R(2) ? 0x0800 : 0x0806); break;
        case 1: { uint8_t sha[6]; rbytes(sha, 6); uint32_t spa = R(2) ? GW_IP : rnd();
                  n = mk_arp(f, R(3) ? 1 + R(2) : (int)(rnd() & 0xffff), sha, spa, R(2) ? MY_MAC : sha, R(3) ? MY_IP : rnd());
                  if (R(4) == 0) { f[18] = (uint8_t)rnd(); f[19] = (uint8_t)rnd(); } } break;
        case 2: n = mk_ipraw(f); break;
        case 3: n = mk_dhcp(f); break;
        case 4: n = mk_dns(f); break;
        case 5: n = mk_tcpseg(f); break;
        case 6: host_call(); break;
        default: g_tick((uint32_t)(R(10) == 0 ? R(60000) : R(500))); break;
        }
        kinds[k]++;
        if (n) {
            if (R(4) == 0) { mutate(f, &n); if (R(2)) fix(f, n); }
            if (n > 1600) n = 1600;
            g_give(f, n);
        }
        drain();
        if (s % 2000 == 0 && !dhcp) {   /* keep some connections to fuzz */
            g_str(MEM_HOST, "10.0.0.1"); g_call("host_tcp_open", 2, MEM_HOST, 80 + R(4));
            g_str(MEM_HOST, "evil.test"); g_call("host_tcp_open", 2, MEM_HOST, 80);
            drain();
        }
    }
    printf("fuzz: seed %u, %ld steps:", (unsigned)(argc > 1 ? strtoul(argv[1], 0, 0) : 1), steps);
    for (int i = 0; i < 8; i++) printf(" %s %d", names[i], kinds[i]);
    printf("; address %s; seen: SYNs answered %d, DNS queries %d, DHCP requests %d, state==open %d, reads with data %d, DHCP address %s\n",
           dhcp ? "by DHCP" : "static", n_syn, n_dnsq, n_dhcpq, n_estab, n_readok, g_call("host_net_poll", 0) ? "yes" : "no");
    return 0;
}
