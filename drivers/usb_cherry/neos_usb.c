/* neos_usb.c — CherryUSB on NEos: a polled OS layer, the DWC2 glue, and
 * the pi_kbd / pi_mouse interface the kernel already uses.
 *
 * The USB driver of every NEos kernel since 2026-11-30 (LdB's pi_kbd.c
 * and pi_mouse.c are in attic/ldb-usb). CherryUSB expects an RTOS: a hub thread that waits on a
 * message queue, and transfers that wait on semaphores. NEos has no
 * threads here, so:
 *   - the hub "thread" is never started; neos_usb_poll() runs one step
 *     of it (take a queued hub, handle its events);
 *   - waiting on a semaphore runs the controller's interrupt handler in
 *     a loop until the semaphore is given or the time runs out;
 *   - timers are checked on each poll.
 * Nothing is taken from CherryUSB's own code: this file only supplies
 * what its port and OS layers ask for.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "usbh_core.h"
#include "usbh_hid.h"
#include "usb_dwc2_param.h"
#include "pi_timer.h"
#include "pi_mailbox.h"
#include "arch.h"
#include "pi_kbd.h"
#include "pi_mouse.h"

/* The hub code keeps usbh_hub_events() static; the hub thread is what
 * calls it. Built here, so the poll can call it in the thread's place. */
#include "usbh_hub.c"

#define DWC2_BASE 0x3F980000u

void USBH_IRQHandler(uint8_t busid);

/* ---------------- time ---------------- */

static uint32_t now_ms(void) { return (uint32_t)(pi_timer_us() / 1000); }

void usb_osal_msleep(uint32_t delay) {
    uint64_t end = pi_timer_us() + (uint64_t)delay * 1000;
    while (pi_timer_us() < end) { }
}

/* ---------------- interrupts, polled ---------------- */

static int g_in_irq;

/* What the reads do, for sysinfo (the LdB driver's counters, unused in
 * this build; host_input_stat 9-19, see init/kernel_main.c):
 *   9 "faults" T  reads answered NAK (nothing new)
 *  10 "faults" H  reads ended with an error     12 "faults" C  reads started
 *  14 "resets" E  the last error (a read that would not start, or ended so)
 *  16 "bits" X    reads that would not start    17 "bits" S  reads with data
 *  18 "bits" B    polls that found a channel interrupt (GINTSTS HCINT)
 *  19 "bits" D    polls that found any interrupt at all */
uint32_t neos_usb_timeouts, neos_usb_naks, neos_usb_hard, neos_usb_reclaims;
uint32_t neos_usb_xact, neos_usb_stall, neos_usb_babble, neos_usb_toggle;
int neos_usb_last_err;

static void run_irq(void) {
    if (g_in_irq) return;            /* a completion callback waiting: no nesting */
    {
        uint32_t st = ((volatile uint32_t*)(uintptr_t)DWC2_BASE)[0x14 / 4];   /* GINTSTS */
        if (st & ~1u) neos_usb_toggle++;                 /* bit 0 is only the mode */
        if (st & (1u << 25)) neos_usb_babble++;
    }
    g_in_irq = 1;
    USBH_IRQHandler(0);
    g_in_irq = 0;
}

size_t usb_osal_enter_critical_section(void) { return 0; }
void usb_osal_leave_critical_section(size_t flag) { (void)flag; }

/* ---------------- threads ---------------- */

static struct usbh_bus* g_hub_bus;   /* the bus whose hub thread we stand in for */

usb_osal_thread_t usb_osal_thread_create(const char* name, uint32_t stack_size, uint32_t prio,
                                         usb_thread_entry_t entry, void* args) {
    (void)name; (void)stack_size; (void)prio;
    if (entry == usbh_hub_thread) { g_hub_bus = (struct usbh_bus*)args; return (void*)1; }
    printf("[usb] no threads: %s not started\n", name);
    return NULL;
}
void usb_osal_thread_delete(usb_osal_thread_t thread) { (void)thread; }
void usb_osal_thread_schedule_other(void) { }

/* ---------------- semaphores and mutexes ---------------- */

typedef struct { volatile uint32_t count; } nsem;

usb_osal_sem_t usb_osal_sem_create(uint32_t initial_count) {
    nsem* s = malloc(sizeof *s);
    if (s) s->count = initial_count;
    return s;
}
usb_osal_sem_t usb_osal_sem_create_counting(uint32_t max_count) { (void)max_count; return usb_osal_sem_create(0); }
void usb_osal_sem_delete(usb_osal_sem_t sem) { free(sem); }

/* A check inside CherryUSB failed (usb_log.h): said, and USB is given up
 * (pi_kbd_init sees it) instead of an endless loop. */
static volatile int g_usb_failed;
void neos_status(const char* text);      /* init/kernel_main.c: a line on the screen */
void usb_assert_failed(const char* what) {
    if (!g_usb_failed) {
        static char m[120];
        snprintf(m, sizeof m, "USB off: check failed: %s", what ? what : "?");
        printf("[usb] %s\n", m);
        neos_status(m);                 /* stays on the screen until it is drawn over */
    }
    g_usb_failed = 1;
}

/* a step of the USB start on the screen; not once a check failed (its
 * text stays) */
void neos_usb_step(const char* text) { if (!g_usb_failed) neos_status(text); }

int usb_osal_sem_take(usb_osal_sem_t sem, uint32_t timeout) {
    nsem* s = sem;
    uint32_t start = now_ms();
    /* nothing waits forever: with no thread to wake it, a wait for an
     * answer that never comes stopped the whole system */
    if (timeout == USB_OSAL_WAITING_FOREVER) timeout = 3000;
    int shown = 0;
    for (;;) {
        if (s->count) { s->count--; if (shown) neos_usb_step(""); return 0; }
        if (now_ms() - start >= timeout) { if (shown) neos_usb_step(""); return -USB_ERR_TIMEOUT; }
        if (!shown && now_ms() - start >= 500) {      /* a long wait: said on the screen */
            neos_usb_step("USB: waiting for an answer from a device (at most 3 s)");
            shown = 1;
        }
        if (g_in_irq) return -USB_ERR_TIMEOUT;   /* cannot wait inside a completion */
        run_irq();
    }
}
int usb_osal_sem_give(usb_osal_sem_t sem) { ((nsem*)sem)->count++; return 0; }
void usb_osal_sem_reset(usb_osal_sem_t sem) { ((nsem*)sem)->count = 0; }

usb_osal_mutex_t usb_osal_mutex_create(void) { return (void*)1; }
void usb_osal_mutex_delete(usb_osal_mutex_t mutex) { (void)mutex; }
int usb_osal_mutex_take(usb_osal_mutex_t mutex) { (void)mutex; return 0; }
int usb_osal_mutex_give(usb_osal_mutex_t mutex) { (void)mutex; return 0; }

/* ---------------- message queue ---------------- */

typedef struct { uint32_t n, head, count; uintptr_t* slot; } nmq;

usb_osal_mq_t usb_osal_mq_create(uint32_t max_msgs) {
    nmq* q = malloc(sizeof *q);
    if (!q) return NULL;
    q->slot = malloc(sizeof(uintptr_t) * (max_msgs ? max_msgs : 1));
    if (!q->slot) { free(q); return NULL; }
    q->n = max_msgs ? max_msgs : 1; q->head = q->count = 0;
    return q;
}
void usb_osal_mq_delete(usb_osal_mq_t mq) { nmq* q = mq; if (q) { free(q->slot); free(q); } }

int usb_osal_mq_send(usb_osal_mq_t mq, uintptr_t addr) {
    nmq* q = mq;
    if (q->count == q->n) return -USB_ERR_BUSY;
    q->slot[(q->head + q->count++) % q->n] = addr;
    return 0;
}

/* Never blocks: the poll is the only reader. */
int usb_osal_mq_recv(usb_osal_mq_t mq, uintptr_t* addr, uint32_t timeout) {
    nmq* q = mq;
    (void)timeout;
    if (!q->count) return -USB_ERR_TIMEOUT;
    *addr = q->slot[q->head];
    q->head = (q->head + 1) % q->n; q->count--;
    return 0;
}

/* ---------------- timers ---------------- */

#define MAX_TIMERS 8
static struct usb_osal_timer* g_timers[MAX_TIMERS];
static uint32_t g_timer_due[MAX_TIMERS];
static uint8_t g_timer_on[MAX_TIMERS];

static int timer_slot(struct usb_osal_timer* t) {
    for (int i = 0; i < MAX_TIMERS; i++) if (g_timers[i] == t) return i;
    return -1;
}

struct usb_osal_timer* usb_osal_timer_create(const char* name, uint32_t timeout_ms,
                                             usb_timer_handler_t handler, void* argument, bool is_period) {
    (void)name;
    for (int i = 0; i < MAX_TIMERS; i++) {
        if (g_timers[i]) continue;
        struct usb_osal_timer* t = malloc(sizeof *t);
        if (!t) return NULL;
        t->handler = handler; t->argument = argument; t->is_period = is_period;
        t->timeout_ms = timeout_ms ? timeout_ms : 1; t->timer = NULL;
        g_timers[i] = t; g_timer_on[i] = 0;
        return t;
    }
    return NULL;
}
void usb_osal_timer_delete(struct usb_osal_timer* timer) {
    int i = timer_slot(timer);
    if (i >= 0) { g_timers[i] = NULL; g_timer_on[i] = 0; }
    free(timer);
}
void usb_osal_timer_start(struct usb_osal_timer* timer) {
    int i = timer_slot(timer);
    if (i >= 0) { g_timer_due[i] = now_ms() + timer->timeout_ms; g_timer_on[i] = 1; }
}
void usb_osal_timer_stop(struct usb_osal_timer* timer) {
    int i = timer_slot(timer);
    if (i >= 0) g_timer_on[i] = 0;
}

static void run_timers(void) {
    uint32_t now = now_ms();
    for (int i = 0; i < MAX_TIMERS; i++) {
        struct usb_osal_timer* t = g_timers[i];
        if (!t || !g_timer_on[i] || (int32_t)(now - g_timer_due[i]) < 0) continue;
        if (t->is_period) g_timer_due[i] = now + t->timeout_ms; else g_timer_on[i] = 0;
        t->handler(t->argument);
    }
}

/* ---------------- memory and caches ---------------- */

void* usb_osal_malloc(size_t size) { return malloc(size); }
void usb_osal_free(void* ptr) { free(ptr); }

/* Clean+invalidate in all three cases: a line the CPU has not touched
 * since is clean, so invalidating after a DMA write loses nothing. */
void usb_dcache_clean(uintptr_t addr, size_t size) { arch_cache_flush((const void*)addr, size); }
void usb_dcache_invalidate(uintptr_t addr, size_t size) { arch_cache_flush((const void*)addr, size); }
void usb_dcache_flush(uintptr_t addr, size_t size) { arch_cache_flush((const void*)addr, size); }

/* ---------------- DWC2 glue ---------------- */

void dwc2_get_user_params(uint32_t reg_base, struct dwc2_user_params* params) {
    volatile uint32_t* r = (volatile uint32_t*)(uintptr_t)reg_base;
    memset(params, 0, sizeof *params);
    /* The Pi's core has a UTMI high-speed PHY; QEMU's model reports none
     * (GHWCFG2 bits 6-7 zero), so use the full-speed path there. */
    params->phy_type = (r[0x48 / 4] >> 6) & 3 ? DWC2_PHY_TYPE_PARAM_UTMI : DWC2_PHY_TYPE_PARAM_FS;
    params->phy_utmi_width = 8;
    /* FIFO sizes, in words. Linux's dwc2 driver uses rx 774, np 256, p 512
     * on the BCM2835 (dwc2_set_bcm_params); each at most what the core
     * powers up with (CherryUSB checks that), and together within the
     * core's FIFO memory (GHWCFG3 bits 16-31). Taking the power-on values
     * as they were fitted QEMU (1024+1024+500 in 4096) but not the Pi,
     * whose are larger than its memory: CherryUSB stopped on its check. */
    uint32_t por_rx = r[0x24 / 4] & 0xFFFF;                     /* GRXFSIZ */
    uint32_t por_np = (r[0x28 / 4] >> 16) & 0xFFFF;             /* GNPTXFSIZ */
    uint32_t por_p = (r[0x100 / 4] >> 16) & 0xFFFF;             /* HPTXFSIZ */
    uint32_t total = (r[0x4C / 4] >> 16) & 0xFFFF;              /* GHWCFG3 */
    uint32_t rx = por_rx < 774 ? por_rx : 774;
    uint32_t np = por_np < 256 ? por_np : 256;
    uint32_t p = por_p < 512 ? por_p : 512;
    if (total && rx + np + p > total) {                         /* shrink to fit */
        uint32_t sum = rx + np + p;
        rx = rx * total / sum; np = np * total / sum; p = p * total / sum;
    }
#ifdef NEOS_FIFO_FAIL_TEST
    rx = total + 1;                     /* test builds: make CherryUSB's check fail */
#endif
    params->host_rx_fifo_size = rx;
    params->host_nperio_tx_fifo_size = np;
    params->host_perio_tx_fifo_size = p;
    params->total_fifo_size = total;
    printf("[usb] fifo rx %u np %u p %u of %u (power-on %u %u %u)\n", (unsigned)rx, (unsigned)np,
           (unsigned)p, (unsigned)total, (unsigned)por_rx, (unsigned)por_np, (unsigned)por_p);
}

void dwc2_get_user_fifo_config(uint32_t reg_base, struct usb_dwc2_user_fifo_config* config) {
    (void)reg_base; (void)config;
}

/* Turn the USB block on: firmware power domain 3 (USB HCD). */
void usb_hc_low_level_init(struct usbh_bus* bus) {
    (void)bus;
    static volatile uint32_t __attribute__((aligned(16))) m[8];
    m[0] = sizeof m; m[1] = 0;
    m[2] = 0x28001; m[3] = 8; m[4] = 8; m[5] = 3; m[6] = 3;  /* on, wait */
    m[7] = 0;
    int ok = mbox_call(m) == 0;
    printf("[usb] power %s (state %x)\n", ok ? "on" : "call failed", (unsigned)m[6]);
}
void usb_hc_low_level_deinit(struct usbh_bus* bus) { (void)bus; }

/* ---------------- keyboard ---------------- */

static struct usbh_hid* g_kbd;
static uint8_t g_kbd_buf[64] __attribute__((aligned(64)));
static uint8_t g_rep_q[16][8];
static int g_rep_head, g_rep_n;
static uint8_t g_last[8];
static uint32_t g_reports, g_errors, g_polls;
static int g_state;                  /* 0 untouched, 1 up no kbd, 2 failed, 3 ready */

static void kbd_submit(struct usbh_hid* hid);

static uint32_t g_read_ends;          /* reads ended (data, NAK or error) */

/* a read's end, counted (see run_irq) */
static void read_count(int nbytes) {
    g_read_ends++;
    if (nbytes > 0) neos_usb_stall++;
    else if (nbytes == -USB_ERR_NAK) neos_usb_timeouts++;
    else if (nbytes < 0) { neos_usb_hard++; neos_usb_last_err = nbytes; }
}
/* a read started, counted; one that would not start is said once */
static void submit_count(int rc, const char* who) {
    if (rc == 0) { neos_usb_reclaims++; return; }
    neos_usb_xact++;
    neos_usb_last_err = rc;
    static int said;
    if (said++ < 4) printf("[usb] %s: a read would not start (%d)\n", who, rc);
}

static void kbd_done(void* arg, int nbytes) {
    struct usbh_hid* hid = arg;
    read_count(nbytes);
    if (nbytes >= 3) {
        if (g_rep_n < 16) {
            uint8_t* d = g_rep_q[(g_rep_head + g_rep_n++) % 16];
            memset(d, 0, 8);
            memcpy(d, g_kbd_buf, nbytes < 8 ? nbytes : 8);
        }
        g_reports++;
    } else if (nbytes < 0 && nbytes != -USB_ERR_NAK) {
        g_errors++;
        if (nbytes == -USB_ERR_NODEV || nbytes == -USB_ERR_SHUTDOWN) return;
    }
    if (g_kbd == hid) kbd_submit(hid);
}

static void kbd_submit(struct usbh_hid* hid) {
    usbh_int_urb_fill(&hid->intin_urb, hid->hport, hid->intin, g_kbd_buf,
                      USB_GET_MAXPACKETSIZE(hid->intin->wMaxPacketSize), 0, kbd_done, hid);
    submit_count(usbh_submit_urb(&hid->intin_urb), "keyboard");
}

static void mouse_start(struct usbh_hid* hid);
static void mouse_stop(struct usbh_hid* hid);

void usbh_hid_run(struct usbh_hid* hid) {
    printf("[usb] hid %04x:%04x protocol %u\n", hid->hport->device_desc.idVendor,
           hid->hport->device_desc.idProduct, hid->protocol);
    if (hid->protocol == HID_PROTOCOL_MOUSE) { mouse_start(hid); return; }
    if (hid->protocol != HID_PROTOCOL_KEYBOARD || g_kbd) return;
    usbh_hid_set_protocol(hid, HID_PROTOCOL_BOOT);
    usbh_hid_set_idle(hid, 0, 0);
    g_kbd = hid;
    g_state = 3;
    kbd_submit(hid);
}

void usbh_hid_stop(struct usbh_hid* hid) {
    mouse_stop(hid);
    if (hid != g_kbd) return;
    g_kbd = NULL;
    g_state = 1;
    memset(g_last, 0, sizeof g_last);
    printf("[usb] keyboard gone\n");
}

static const char* event_name(uint8_t e) {
    switch (e) {
    case USBH_EVENT_DEVICE_CONNECTED: return "connected";
    case USBH_EVENT_DEVICE_DISCONNECTED: return "disconnected";
    case USBH_EVENT_DEVICE_CONFIGURED: return "configured";
    case USBH_EVENT_INTERFACE_START: return "interface start";
    case USBH_EVENT_INTERFACE_STOP: return "interface stop";
    case USBH_EVENT_INTERFACE_UNSUPPORTED: return "interface unsupported";
    case USBH_EVENT_INIT: return "init";
    default: return NULL;
    }
}

static void on_event(uint8_t busid, uint8_t hub, uint8_t port, uint8_t intf, uint8_t event) {
    const char* n = event_name(event);
    (void)busid;
    if (n) printf("[usb] hub %u port %u intf %u: %s\n", hub, port, intf, n);
}

/* NEos: step 1 of the split-timing plan (CLAUDE.md, RESEARCH 2026-11-29).
 * A keyboard or mouse behind the Pi's LAN7515 hub is read with split
 * transactions: after the start-split the complete-split must follow
 * within a few 125 us microframes, but the controller is only tended
 * here, every 10 ms, so the hub had long dropped it (NYET, given up).
 * While a device's read is in flight, keep tending the controller until
 * one read ends (data, NAK or error) or SPLIT_WAIT_US has passed. Costs
 * up to that much CPU per poll; if keys now arrive, timing is confirmed
 * and step 2 (wake on the USB interrupt) replaces the spin. */
#define SPLIT_WAIT_US 3000
extern struct usbh_hid* g_mouse_hid;
static void split_wait(void) {
    if (!g_kbd && !g_mouse_hid) return;
    uint32_t ends = g_read_ends;
    uint64_t end = pi_timer_us() + SPLIT_WAIT_US;
    while (g_read_ends == ends && pi_timer_us() < end) run_irq();
}

/* One step of the hub thread, plus the controller and the timers. */
static void neos_usb_poll(void) {
    uintptr_t hub;
    run_irq();
    split_wait();
    run_timers();
    while (g_hub_bus && usb_osal_mq_recv(g_hub_bus->hub_mq, &hub, 0) == 0) {
        if (hub) usbh_hub_events((struct usbh_hub*)hub);
        run_irq();
    }
}

int pi_kbd_init(void) {
    if (g_state == 2) return -1;
    if (g_state == 0) {
        volatile uint32_t* r = (volatile uint32_t*)(uintptr_t)DWC2_BASE;
        uint32_t id = r[0x40 / 4];                    /* GSNPSID */
        if ((id & 0xFFFFF000u) != 0x4F542000u && (id & 0xFFFF0000u) != 0x4F540000u) {
            printf("[usb] no DWC2 (GSNPSID %08x)\n", (unsigned)id);
            g_state = 2;
            return -1;
        }
        printf("[usb] CherryUSB on DWC2 %08x\n", (unsigned)id);
        neos_usb_step("USB: starting (CherryUSB)");
#ifdef NEOS_STATUS_TEST
        usb_osal_msleep(6000);          /* test builds: time to see the line */
#endif
        usbh_initialize(0, DWC2_BASE, on_event);
        if (!g_hub_bus || g_usb_failed) { g_state = 2; return -1; }
        /* What the hub thread does first. */
        g_hub_bus->event_handler(g_hub_bus->busid, USB_HUB_INDEX_ANY, USB_HUB_PORT_ANY,
                                 USB_INTERFACE_ANY, USBH_EVENT_INIT);
        usb_hc_init(g_hub_bus);
        if (g_usb_failed) { g_state = 2; return -1; }
        g_state = 1;
        neos_usb_step("");
    }
    neos_usb_poll();
    if (g_usb_failed) { g_state = 2; return -1; }
    return g_state == 3 ? 0 : -2;
}

int pi_kbd_modifier(void) { return g_last[0]; }
void pi_kbd_set_leds(int leds) {
    static uint8_t buf[64] __attribute__((aligned(64)));
    if (!g_kbd) return;
    buf[0] = (uint8_t)leds;
    usbh_hid_set_report(g_kbd, 0x02 /* output */, 0, buf, 1);
}
void pi_kbd_held(uint8_t out[8]) { memcpy(out, g_last, 8); }

static int has(const uint8_t* r, int code) {
    for (int i = 2; i < 8; i++) if (r[i] == code) return 1;
    return 0;
}

int pi_kbd_poll(pi_kbd_event* out, int max) {
    int n = 0;
    g_polls++;
    neos_usb_poll();
    while (g_rep_n && n < max) {
        uint8_t* r = g_rep_q[g_rep_head];
        /* Count what this report changes; leave it queued if it does not fit. */
        int need = 0;
        for (int i = 2; i < 8; i++) {
            if (g_last[i] > 3 && !has(r, g_last[i])) need++;
            if (r[i] > 3 && !has(g_last, r[i])) need++;
        }
        if (n + need > max && n > 0) break;
        for (int i = 2; i < 8 && n < max; i++)
            if (g_last[i] > 3 && !has(r, g_last[i])) { out[n].code = g_last[i]; out[n].down = 0; n++; }
        for (int i = 2; i < 8 && n < max; i++)
            if (r[i] > 3 && !has(g_last, r[i])) { out[n].code = r[i]; out[n].down = 1; n++; }
        if (r[2] != 1) memcpy(g_last, r, 8);     /* 1 = too many keys: keep the last good one */
        g_rep_head = (g_rep_head + 1) % 16; g_rep_n--;
    }
    return n;
}

void pi_kbd_status(int* state, int* kbd_dev, uint32_t* rescans, uint32_t* polls,
                   uint32_t* report_ok, uint32_t* report_err) {
    if (state) *state = g_state;
    if (kbd_dev) *kbd_dev = g_kbd ? g_kbd->hport->dev_addr : 0;
    if (rescans) *rescans = 0;
    if (polls) *polls = g_polls;
    if (report_ok) *report_ok = g_reports;
    if (report_err) *report_err = g_errors;
}

int pi_usb_describe(int index, char* out, int max) {
    if (index == 0) return snprintf(out, max, "root hub\t0000:0000");
    if (index == 1 && g_kbd)
        return snprintf(out, max, "keyboard\t%04x:%04x", g_kbd->hport->device_desc.idVendor,
                        g_kbd->hport->device_desc.idProduct);
    extern struct usbh_hid* g_mouse_hid;
    if (index == 2 && g_mouse_hid)
        return snprintf(out, max, "mouse\t%04x:%04x", g_mouse_hid->hport->device_desc.idVendor,
                        g_mouse_hid->hport->device_desc.idProduct);
    return -1;
}

/* ---------------- mouse ----------------
 * Read as the keyboard is: an interrupt IN transfer always waiting, put
 * back each time it completes. Report protocol with the layout from the
 * mouse's report descriptor (below); boot protocol ([buttons][dx][dy],
 * maybe [wheel]) when the descriptor cannot be read. Movement is added up into a position kept inside the screen;
 * button edges are collected until the kernel takes them. */
struct usbh_hid* g_mouse_hid;
static uint8_t g_mouse_buf[64] __attribute__((aligned(64)));
static int g_mx, g_my, g_mb, g_mwheel, g_mpressed, g_mreleased;
static int g_mview_w = 800, g_mview_h = 600;
static uint32_t g_mreports, g_merrors, g_mpolls;

static void mouse_submit(struct usbh_hid* hid);

/* Where each part sits in the mouse's report, from its report
 * descriptor (HID 1.11, 6.2.2). Boot protocol is [buttons][dx][dy] and
 * many mice drop the wheel there, so the mouse is read in report
 * protocol when its descriptor names X and Y; boot is the fallback.
 * Offsets in bits after the report ID byte (if the mouse uses IDs). */
struct mfield { uint16_t off; uint8_t size; uint8_t sign; };
static struct {
    int ok, id;                         /* layout known; report ID or 0 */
    struct mfield b, x, y, w;           /* buttons, X, Y, wheel (size 0: none) */
} g_ml;
static uint8_t g_rdesc[512] __attribute__((aligned(64)));

static void mouse_layout(const uint8_t* d, int n) {
    uint16_t page = 0, usages[16], umin = 0;
    int nu = 0, range = 0, rsize = 0, rcount = 0, id = 0, lmin_neg = 0;
    uint16_t off[256] = { 0 };          /* bits so far per report ID */
    memset(&g_ml, 0, sizeof g_ml);
    for (int i = 0; i < n;) {
        int sz = d[i] & 3, tag = d[i] & 0xFC;
        if (sz == 3) sz = 4;
        if (d[i] == 0xFE) { if (i + 1 < n) i += 3 + d[i + 1]; else break; continue; } /* long item */
        if (i + 1 + sz > n) break;
        uint32_t v = 0;
        for (int k = 0; k < sz; k++) v |= (uint32_t)d[i + 1 + k] << (8 * k);
        int32_t sv = sz == 1 ? (int8_t)v : sz == 2 ? (int16_t)v : (int32_t)v;
        i += 1 + sz;
        switch (tag) {
        case 0x04: page = v; break;                       /* usage page */
        case 0x14: lmin_neg = sv < 0; break;              /* logical min */
        case 0x74: rsize = v; break;                      /* report size */
        case 0x94: rcount = v; break;                     /* report count */
        case 0x84: id = v & 0xFF; break;                  /* report ID */
        case 0x08: if (nu < 16) usages[nu++] = sz == 4 ? v & 0xFFFF : v; break;
        case 0x18: umin = v; range = 1; break;
        case 0x28: range = 1; break;                     /* usage max */
        case 0x80: {                                      /* input */
            if (!(v & 1)) {                               /* data, not constant */
                for (int f = 0; f < rcount; f++) {
                    int u = range ? umin + f : nu ? usages[f < nu ? f : nu - 1] : 0;
                    struct mfield m = { off[id] + f * rsize, rsize, lmin_neg };
                    if (page == 9 && f == 0 && !g_ml.b.size) {
                        g_ml.b = m; g_ml.b.size = rcount > 8 ? 8 : rcount; g_ml.b.sign = 0;
                        if (!g_ml.id) g_ml.id = id;
                    }
                    if (page == 1 && u == 0x30 && !g_ml.x.size) { g_ml.x = m; g_ml.id = id; }
                    if (page == 1 && u == 0x31 && !g_ml.y.size) g_ml.y = m;
                    if (page == 1 && u == 0x38 && !g_ml.w.size) g_ml.w = m;
                }
            }
            off[id] += rsize * rcount;
            nu = 0; range = 0;
            break;
        }
        case 0x90: case 0xB0: case 0xA0: nu = 0; range = 0; break; /* output, feature, collection */
        }
    }
    g_ml.ok = g_ml.x.size && g_ml.y.size && g_ml.x.size <= 32 && g_ml.y.size <= 32;
}

static int mfield_get(const uint8_t* r, int len, struct mfield f) {
    if (!f.size || f.off + f.size > len * 8) return 0;
    uint32_t v = 0;
    for (int k = 0; k < f.size; k++) {
        int bit = f.off + k;
        v |= (uint32_t)((r[bit / 8] >> (bit % 8)) & 1) << k;
    }
    if (f.sign && f.size < 32 && (v & (1u << (f.size - 1)))) v |= ~0u << f.size;
    return (int)v;
}

static void mouse_done(void* arg, int nbytes) {
    struct usbh_hid* hid = arg;
    read_count(nbytes);
    if (nbytes >= 3) {
        int b, dx, dy, dw;
        const uint8_t* r = g_mouse_buf;
        int len = nbytes;
        if (g_ml.ok) {
            if (g_ml.id) {
                if (r[0] != g_ml.id) goto again;          /* another report */
                r++; len--;
            }
            b = mfield_get(r, len, g_ml.b) & 0x1F;
            dx = mfield_get(r, len, g_ml.x);
            dy = mfield_get(r, len, g_ml.y);
            dw = mfield_get(r, len, g_ml.w);
        } else {
            b = r[0] & 0x1F; dx = (int8_t)r[1]; dy = (int8_t)r[2];
            dw = nbytes >= 4 ? (int8_t)r[3] : 0;
        }
        g_mpressed  |= b & ~g_mb;
        g_mreleased |= ~b & g_mb;
        g_mb = b;
        g_mx += dx;
        g_my += dy;
        g_mwheel += dw;
        if (g_mx < 0) g_mx = 0;
        if (g_my < 0) g_my = 0;
        if (g_mx >= g_mview_w) g_mx = g_mview_w - 1;
        if (g_my >= g_mview_h) g_my = g_mview_h - 1;
        g_mreports++;
    } else if (nbytes < 0 && nbytes != -USB_ERR_NAK) {
        g_merrors++;
        if (nbytes == -USB_ERR_NODEV || nbytes == -USB_ERR_SHUTDOWN) return;
    }
again:
    if (g_mouse_hid == hid) mouse_submit(hid);
}

static void mouse_submit(struct usbh_hid* hid) {
    usbh_int_urb_fill(&hid->intin_urb, hid->hport, hid->intin, g_mouse_buf,
                      USB_GET_MAXPACKETSIZE(hid->intin->wMaxPacketSize), 0, mouse_done, hid);
    submit_count(usbh_submit_urb(&hid->intin_urb), "mouse");
}

static void mouse_start(struct usbh_hid* hid) {
    if (g_mouse_hid) return;
    {   /* report protocol if the descriptor says where X, Y and the wheel are */
        int want = hid->report_size ? hid->report_size : 128, got;
        if (want > (int)sizeof g_rdesc) want = sizeof g_rdesc;
        got = usbh_hid_get_report_descriptor(hid, g_rdesc, want);
        g_ml.ok = 0;
        if (got > 0) mouse_layout(g_rdesc, got);
        if (g_ml.ok && usbh_hid_set_protocol(hid, HID_PROTOCOL_REPORT) < 0) g_ml.ok = 0;
        if (!g_ml.ok) usbh_hid_set_protocol(hid, HID_PROTOCOL_BOOT);
        printf("[usb] mouse: %s protocol, wheel %s\n", g_ml.ok ? "report" : "boot",
               g_ml.ok ? (g_ml.w.size ? "found" : "none") : "byte 4 if sent");
    }
    usbh_hid_set_idle(hid, 0, 0);
    g_mouse_hid = hid;
    g_mb = g_mpressed = g_mreleased = g_mwheel = 0;
    printf("[usb] mouse found\n");
    mouse_submit(hid);
}

static void mouse_stop(struct usbh_hid* hid) {
    if (hid != g_mouse_hid) return;
    g_mouse_hid = NULL;
    g_mb = 0;
    printf("[usb] mouse gone\n");
}

/* 0 a mouse is there, -2 not yet, -1 no USB. The stack is brought up by
 * pi_kbd_init (the kernel calls it first); this only runs it. */
int pi_mouse_init(void) {
    if (g_state == 2) return -1;
    if (g_state == 0) return -2;
    neos_usb_poll();
    return g_mouse_hid ? 0 : -2;
}
void pi_mouse_set_viewport(int w, int h) {
    if (w > 0) g_mview_w = w;
    if (h > 0) g_mview_h = h;
    if (g_mx >= g_mview_w) g_mx = g_mview_w - 1;
    if (g_my >= g_mview_h) g_my = g_mview_h - 1;
}
int pi_mouse_poll(void) {
    if (g_state == 2) return -1;
    g_mpolls++;
    neos_usb_poll();
    return 0;
}
void pi_mouse_state(int* x, int* y, int* buttons, int* wheel_delta) {
    if (x) *x = g_mx;
    if (y) *y = g_my;
    if (buttons) *buttons = g_mb;
    if (wheel_delta) *wheel_delta = g_mwheel;
}
void pi_mouse_clear_wheel(void) { g_mwheel = 0; }
void pi_mouse_consume_edges(int* pressed, int* released) {
    if (pressed) *pressed = g_mpressed;
    if (released) *released = g_mreleased;
    g_mpressed = g_mreleased = 0;
}
void pi_mouse_status(int* state, int* dev, uint32_t* polls, uint32_t* reports_ok, uint32_t* reports_err) {
    if (state) *state = g_mouse_hid ? 3 : (g_state == 2 ? 2 : 1);
    if (dev) *dev = g_mouse_hid ? g_mouse_hid->hport->dev_addr : 0;
    if (polls) *polls = g_mpolls;
    if (reports_ok) *reports_ok = g_mreports;
    if (reports_err) *reports_err = g_merrors;
}
void pi_mouse_layout_info(int* proto, int* report_bytes, int* wheel_bit, int* wheel_width) {
    if (proto) *proto = g_ml.ok ? 0 : 1;        /* 0 report, 1 boot */
    if (report_bytes) *report_bytes = 4;
    if (wheel_bit) *wheel_bit = g_ml.ok ? g_ml.w.off + (g_ml.id ? 8 : 0) : 24;
    if (wheel_width) *wheel_width = g_ml.ok ? g_ml.w.size : 8;
}

