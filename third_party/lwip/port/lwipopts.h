/* lwipopts.h: lwIP for NEos. No threads (NO_SYS): the net module pumps
 * frames and the kernel calls sys_check_timeouts. IPv4, DHCP, DNS, TCP. */
#ifndef LWIPOPTS_H
#define LWIPOPTS_H
#define NO_SYS                  1
#define SYS_LIGHTWEIGHT_PROT    0
#define LWIP_SOCKET             0
#define LWIP_NETCONN            0
#define LWIP_IPV4               1
#define LWIP_IPV6               0
#define LWIP_ARP                1
#define LWIP_ETHERNET           1
#define LWIP_ICMP               1
#define LWIP_DHCP               1
#define LWIP_DNS                1
#define LWIP_UDP                1
#define LWIP_TCP                1
#define LWIP_RAW                0
#define LWIP_IGMP               0
#define LWIP_AUTOIP             0
#define LWIP_ACD                0
#define LWIP_NETIF_STATUS_CALLBACK 1
#define LWIP_NETIF_LINK_CALLBACK   1
#define MEM_LIBC_MALLOC         1
#define MEMP_MEM_MALLOC         1
#define MEM_ALIGNMENT           8
#define PBUF_POOL_SIZE          32
#define TCP_MSS                 1460
#define TCP_WND                 (8 * TCP_MSS)
#define TCP_SND_BUF             (8 * TCP_MSS)
#define TCP_SND_QUEUELEN        32
#define MEMP_NUM_TCP_PCB        8
#define MEMP_NUM_TCP_SEG        64
#define LWIP_STATS              0
#define LWIP_DHCP_DOES_ACD_CHECK 0
#define DNS_MAX_SERVERS         2
unsigned int neos_net_rand(void);
#define LWIP_RAND()             neos_net_rand()
#endif
