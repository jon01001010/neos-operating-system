// syscalls.c — picolibc backend for neos-host on Pi 3B bare metal.
//
//   _write     -> PL011 UART0 at 0x3F201000 (translates LF -> CRLF)
//   _sbrk      -> bump pointer over the .heap region in link.ld
//   stdout/err -> tinystdio FILE objects driving _write
//   usleep     -> busy-wait on AArch64 generic timer (CNTPCT_EL0)
//   time       -> seconds since boot from CNTPCT_EL0
//   _exit      -> wfe loop on core 0
//
// fopen/fread paths drag in unprefixed POSIX names too — read, write,
// close, lseek — so we provide both the underscore and bare aliases.

#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>
#include <errno.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

#define MMIO_BASE   0x3F000000UL
#define UART0_DR    (*(volatile uint32_t*)(MMIO_BASE + 0x201000))
#define UART0_FR    (*(volatile uint32_t*)(MMIO_BASE + 0x201018))

#define UART0_IBRD  (*(volatile uint32_t*)(MMIO_BASE + 0x201024))
#define UART0_FBRD  (*(volatile uint32_t*)(MMIO_BASE + 0x201028))
#define UART0_LCRH  (*(volatile uint32_t*)(MMIO_BASE + 0x20102C))
#define UART0_CR    (*(volatile uint32_t*)(MMIO_BASE + 0x201030))
#define UART0_ICR   (*(volatile uint32_t*)(MMIO_BASE + 0x201044))
#define GPFSEL1     (*(volatile uint32_t*)(MMIO_BASE + 0x200004))
#define GPFSEL3     (*(volatile uint32_t*)(MMIO_BASE + 0x20000C))
#define GPPUD       (*(volatile uint32_t*)(MMIO_BASE + 0x200094))
#define GPPUDCLK0   (*(volatile uint32_t*)(MMIO_BASE + 0x200098))

/* The firmware may leave GPIO 14/15 on the mini-UART (or on nothing).
 * Put the PL011 on those pins and program it: 115200 8N1 from the
 * 48 MHz UART clock. */
void uart_init(void) {
    volatile int i;
    UART0_CR = 0;
    uint32_t sel = GPFSEL1;
    sel &= ~((7u << 12) | (7u << 15));
    sel |=  (4u << 12) | (4u << 15);          /* GPIO 14, 15 -> ALT0 */
    GPFSEL1 = sel;
    /* Pull-up on RX (GPIO 15): an unconnected pin then idles high
     * instead of floating and feeding noise in as key presses. */
    GPPUD = 0;
    for (i = 0; i < 150; i++) { }
    GPPUDCLK0 = (1u << 14);
    for (i = 0; i < 150; i++) { }
    GPPUDCLK0 = 0;
    GPPUD = 2;
    for (i = 0; i < 150; i++) { }
    GPPUDCLK0 = (1u << 15);
    for (i = 0; i < 150; i++) { }
    GPPUDCLK0 = 0;
    GPPUD = 0;
    /* GPIO 32/33 also carry the PL011 (to the Bluetooth chip) when the
     * firmware set them up that way; make them plain inputs so that
     * chip cannot talk into the keyboard line. */
    GPFSEL3 &= ~((7u << 6) | (7u << 9));
    UART0_ICR  = 0x7ff;
    UART0_IBRD = 26;
    UART0_FBRD = 3;
    UART0_LCRH = 0x70;                        /* 8 bits, FIFOs on */
    UART0_CR   = 0x301;                       /* enable, TX, RX */
}

static void uart_putc(char c) {
    /* Bounded wait: a dead serial port must never hang the system. */
    for (int n = 0; n < 1000000 && (UART0_FR & (1u << 5)); n++) { }
    UART0_DR = (uint32_t)(unsigned char)c;
}

/* n bytes to the serial line as they are (no \r added before \n) */
void uart_write_raw(const void* p, int n) {
    const unsigned char* b = (const unsigned char*)p;
    for (int i = 0; i < n; i++) uart_putc((char)b[i]);
}

/* ─── POSIX-ish I/O backing for picolibc tinystdio ─────────────────── */

/* Set by the kernel while it shows the boot log on the screen (until the
 * desktop's first frame): each byte written also goes to it. */
void (*neos_write_hook)(const char* p, size_t n);

ssize_t _write(int fd, const void* buf, size_t len) {
    (void)fd;
    const char* p = (const char*)buf;
    if (neos_write_hook) neos_write_hook(p, len);
    for (size_t i = 0; i < len; i++) {
        if (p[i] == '\n') uart_putc('\r');
        uart_putc(p[i]);
    }
    return (ssize_t)len;
}
ssize_t write(int fd, const void* buf, size_t n) { return _write(fd, buf, n); }

ssize_t _read(int fd, void* buf, size_t len) {
    (void)fd;
    /* PL011 UART0: bit 4 of FR is RXFE (RX FIFO empty). Read DR for char. */
    if (len == 0) return 0;
    unsigned char* b = (unsigned char*)buf;
    size_t n = 0;
    while (n < len) {
        if (UART0_FR & (1u << 4)) break;   /* no more data right now */
        b[n++] = (unsigned char)(UART0_DR & 0xff);
    }
    return (ssize_t)n;
}

/* Single-char non-blocking poll. Returns -1 if nothing to read.
 * Bytes that arrive with a framing, parity, break or overrun error are
 * line noise (nothing connected to the pin) and are dropped. */
int uart_rx_good, uart_rx_noise;
int uart_try_getc(void) {
    while (!(UART0_FR & (1u << 4))) {
        uint32_t d = UART0_DR;
        if (d & 0xF00u) { uart_rx_noise++; continue; }
        uart_rx_good++;
        return (int)(d & 0xff);
    }
    return -1;
}
ssize_t read(int fd, void* buf, size_t n) { return _read(fd, buf, n); }

int _close(int fd)                              { (void)fd; return -1; }
int close(int fd)                               { return _close(fd); }

off_t _lseek(int fd, off_t off, int w)          { (void)fd; (void)off; (void)w; return -1; }
off_t lseek(int fd, off_t off, int w)           { return _lseek(fd, off, w); }

int _fstat(int fd, void* st)                    { (void)fd; (void)st; return -1; }
int _isatty(int fd)                             { (void)fd; return 1; }
int _getpid(void)                               { return 1; }
int _kill(int pid, int sig)                     { (void)pid; (void)sig; errno = EINVAL; return -1; }
int _open(const char* p, int flags, ...)        { (void)p; (void)flags; return -1; }
int open (const char* p, int flags, ...)        { (void)p; (void)flags; return -1; }

/* ─── Heap (bump pointer) ───────────────────────────────────────────── */

extern char __heap_start, __heap_end;
static char* heap_cur = &__heap_start;

void* _sbrk(intptr_t inc) {
    char* prev = heap_cur;
    if (heap_cur + inc > &__heap_end) {
        errno = ENOMEM;
        return (void*)-1;
    }
    heap_cur += inc;
    return prev;
}

/* How much of the heap has been taken from the system so far (malloc's
 * high-water mark: freed memory is reused inside malloc, not returned),
 * and its size. For the boot log and sysinfo. */
/* picolibc's malloc takes memory with its own sbrk (not _sbrk above):
 * sbrk(0) is where it has got to. */
extern void* sbrk(intptr_t);
size_t neos_heap_used(void) {
    char* top = (char*)sbrk(0);
    if (top == (char*)-1 || top < &__heap_start) top = heap_cur;
    return (size_t)(top - &__heap_start);
}
size_t neos_heap_size(void) { return (size_t)(&__heap_end - &__heap_start); }

/* ─── Exit / abort ──────────────────────────────────────────────────── */

void _exit(int code) {
    (void)code;
    for (;;) { __asm__ volatile ("wfe"); }
}

/* ─── Time ──────────────────────────────────────────────────────────── */

time_t time(time_t* t) {
    uint64_t cnt;
    __asm__ volatile ("mrs %0, cntpct_el0" : "=r"(cnt));
    time_t s = (time_t)(cnt / 62500000ULL);  /* QEMU: 62.5 MHz */
    if (t) *t = s;
    return s;
}

/* Busy-wait usleep using the generic timer. Cooperative - no scheduler. */
int usleep(useconds_t us) {
    uint64_t cnt0;
    __asm__ volatile ("mrs %0, cntpct_el0" : "=r"(cnt0));
    uint64_t target = cnt0 + ((uint64_t)us * 625ULL) / 10ULL;
    uint64_t cnt;
    do {
        __asm__ volatile ("mrs %0, cntpct_el0" : "=r"(cnt));
    } while (cnt < target);
    return 0;
}

/* ─── stdout / stderr / stdin via picolibc tinystdio ───────────────── */

static int s_putc(char c, FILE* f) { (void)f; _write(1, &c, 1); return c; }
static int s_getc(FILE* f)         { (void)f; return EOF; }

static FILE __stdio = FDEV_SETUP_STREAM(s_putc, s_getc, NULL, _FDEV_SETUP_RW);
FILE* const stdin  = &__stdio;
FILE* const stdout = &__stdio;
FILE* const stderr = &__stdio;

/* Init array hooks (we don't run constructors). */
void __libc_init_array(void) { }
void __libc_fini_array(void) { }

/* ─── Locks for picolibc (malloc, free, realloc, ...) ──────────────────
 * picolibc takes __lock___libc_recursive_mutex around the heap. Once the
 * other cores run (g_kernel_smp), this is a recursive spin lock owned by
 * a core; before that only core 0 runs and no atomic is needed (and
 * exclusive loads are not safe before the MMU and caches are on). */
extern volatile int g_kernel_smp;

struct __lock { int v; int owner; int depth; };
struct __lock __lock___libc_recursive_mutex = { 0, -1, 0 };

static inline int core_id(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(v));
    return (int)(v & 3);
}

void __retarget_lock_acquire_recursive(struct __lock* l) {
    int me = core_id();
    if (l->owner == me) { l->depth++; return; }
    if (g_kernel_smp)
        while (__atomic_exchange_n(&l->v, 1, __ATOMIC_ACQUIRE))
            while (__atomic_load_n(&l->v, __ATOMIC_RELAXED)) __asm__ volatile("wfe");
    l->owner = me;
    l->depth = 1;
}
void __retarget_lock_release_recursive(struct __lock* l) {
    if (--l->depth > 0) return;
    l->owner = -1;
    if (g_kernel_smp) {
        __atomic_store_n(&l->v, 0, __ATOMIC_RELEASE);
        __asm__ volatile("dsb ish\n sev");
    }
}
int __retarget_lock_try_acquire_recursive(struct __lock* l) {
    __retarget_lock_acquire_recursive(l);
    return 1;
}
/* Other locks picolibc may create all share the one recursive lock. */
void __retarget_lock_init(struct __lock** l)           { *l = &__lock___libc_recursive_mutex; }
void __retarget_lock_init_recursive(struct __lock** l) { *l = &__lock___libc_recursive_mutex; }
void __retarget_lock_close(struct __lock* l)           { (void)l; }
void __retarget_lock_close_recursive(struct __lock* l) { (void)l; }
void __retarget_lock_acquire(struct __lock* l)         { __retarget_lock_acquire_recursive(l); }
void __retarget_lock_release(struct __lock* l)         { __retarget_lock_release_recursive(l); }
int  __retarget_lock_try_acquire(struct __lock* l)     { __retarget_lock_acquire_recursive(l); return 1; }
