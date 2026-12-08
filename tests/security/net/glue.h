/* glue.h: net/neos_net.c on the host, for security tests.
 *
 * glue.c #includes the real net/neos_net.c (unchanged) and links it
 * with lwIP and Mbed TLS built for the host with ASan/UBSan. The module
 * memory the host functions read and write is a real NB program (the
 * real parser, linker and nb_program_mem_read/write of nb/nb_interp.c),
 * so the bounds checks are the ones the kernel has. The kernel itself is
 * a stand-in: kernel_register_function keeps a table, and calls go
 * straight to the native function, as kernel_call does for a system
 * module (every module that can call host_* is in the system domain).
 *
 * The "wire": frames lwIP sends are taken with host_net_output, frames
 * from the peer go in with host_net_input, exactly as ip.nb does.
 */
#ifndef SECNET_GLUE_H
#define SECNET_GLUE_H
#include <stdint.h>
#include <stddef.h>

/* our side: MAC 02:00:00:00:00:01, 10.0.0.2/24, gateway and DNS 10.0.0.1;
 * the peer (gateway) MAC 02:00:00:00:00:99 */
extern const uint8_t MY_MAC[6], PEER_MAC[6];
#define MY_IP   0x0200000aU   /* 10.0.0.2, network order as stored */
#define GW_IP   0x0100000aU   /* 10.0.0.1 */

/* the module memory (a real NB program); MEM_* are addresses in it */
#define MEM_HOST 0x100   /* a host name string */
#define MEM_BUF  0x1000  /* a 64 KiB scratch buffer */
void     g_init(int pages);                 /* load the module, register functions */
int32_t  g_call(const char* fn, int n, ...); /* call host_* by name with i32 args */
void     g_mem_put(uint32_t a, const void* s, size_t n);
void     g_mem_get(uint32_t a, void* o, size_t n);
void     g_str(uint32_t a, const char* s);
size_t   g_mem_size(void);

/* time and randomness */
void     g_tick(uint32_t ms);               /* advance the clock, run host_net_poll */
void     g_seed(uint32_t s);

/* the interface: up with DHCP stopped and a static address (static_ip=1),
 * or up with DHCP running (static_ip=0) */
void     g_ifup(int static_ip);

/* the wire */
int      g_take(uint8_t* f, int max);       /* next frame lwIP sent, or 0 */
void     g_give(const uint8_t* f, int n);   /* a frame from the peer */
int      g_answer_arp(void);                /* answer any queued ARP request; frames
                                             * that are not ARP stay in a side queue */
int      g_pending(uint8_t* f, int max);    /* next non-ARP frame (side queue first) */
void     g_flush(void);                     /* run 1 s of timers, drop every frame sent */

/* frame building (checksums filled) */
uint16_t csum(const void* d, int n, uint32_t init);
int      mk_eth(uint8_t* f, const uint8_t* dst, const uint8_t* src, uint16_t type);
int      mk_ip(uint8_t* f, uint32_t src, uint32_t dst, uint8_t proto, const uint8_t* pl, int pln);
int      mk_udp(uint8_t* f, uint32_t src, uint32_t dst, uint16_t sp, uint16_t dp, const uint8_t* pl, int pln);
int      mk_tcp(uint8_t* f, uint32_t src, uint32_t dst, uint16_t sp, uint16_t dp,
                uint32_t seq, uint32_t ack, uint8_t flags, uint16_t win,
                const uint8_t* opt, int optn, const uint8_t* pl, int pln);
int      mk_arp(uint8_t* f, int op, const uint8_t* sha, uint32_t spa, const uint8_t* tha, uint32_t tpa);

/* a TCP peer: completes the handshake for the next SYN lwIP sends */
typedef struct { uint32_t ip; uint16_t port, lport; uint32_t snd, rcv; uint16_t win, mss; } peer; /* win, mss: 0 = 65535, 1460 */
int      peer_accept(peer* p);              /* 0 ok: SYN seen, SYN-ACK given */
void     peer_send(peer* p, const void* d, int n, uint8_t flags);
int      peer_recv(peer* p, uint8_t* out, int max); /* data lwIP sent to this peer */

/* tlsread.c: handle h's Mbed TLS context over a local socket (see glue.c) */
int      g_tls_testpipe(int h, int fd, const char* ca_pem);
#endif
