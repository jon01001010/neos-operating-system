/* kernel_main.c — boot NEos on a Raspberry Pi 3B / 3B+.
 *
 * This file holds no policy and the image holds no modules. It brings up
 * the hardware, registers every module file found on the card, and then
 * runs the idle loop:
 *
 *     wait_ms = desktop_pump()     (whichever module provides it decides)
 *     copy the canvas to HDMI if a frame was presented
 *     sleep until a key arrives or wait_ms passes
 *
 * The other cores are started at boot and counted; they run the calls
 * the kernel queues for them (kernel.c). This loop runs on core 0 and
 * holds the kernel lock except while it sleeps or NB code runs.
 *
 * Windows, key routing, the launcher and everything else on screen live
 * in NB modules under modules/.
 */
#include <stdio.h>
#include <malloc.h>
#include <stdint.h>
#include <string.h>

#include "arch.h"
#include "shell_host.h"
#include "host_draw.h"
#include "host_sys.h"
#include "host_time.h"
#include "pi_mailbox.h"
#include "pi_fb.h"
#include "pi_block.h"
#include "pi_kbd.h"
#include "pi_mouse.h"
#include "hid_keymap.h"
#include "fat.h"
#include "font_8x16.h"

/* Screen size used when the firmware cannot say what is attached
 * (the 7" DSI panel is 800x480). */
#define SCREEN_W 800
#define SCREEN_H 480

/* The function the boot loop calls; whichever module provides it owns
 * the screen and the keyboard (the session). */
#define SESSION_PUMP   "desktop_pump"

/* Longest sleep between pumps, and the slice between key checks. */
#define MAX_WAIT_MS   60000
#define KEY_SLICE_MS  10

/* With more than one core: the slice, so calls queued for core 0 by
 * another core do not wait long. */
#define SMP_SLICE_MS  2

/* Changes are saved after this long without a key. */
#define SAVE_QUIET_MS 1500

extern int uart_try_getc(void);

/* ── Keyboard: the serial line, or a USB keyboard ─────────────────────
 * Arrow keys from USB arrive as 1 (up) 2 (down) 3 (right) 4 (left),
 * the same values the serial ESC[ sequences are turned into. */
extern int host_input_stats[20];
extern void (*host_input_stat_refresh)(int which);
extern int host_screen_info[10];
extern int uart_rx_good, uart_rx_noise;
static int g_caps;                   /* Caps Lock on (USB keyboard) */
static int g_usb_rc = -99;          /* 0 keyboard found, -1 no USB, -2 none yet */

/* USB is started a few seconds after power-on, from the idle loop (the
 * way the kernel this driver came from does it): the hub and anything
 * plugged into it need that long before they answer. */
#define USB_START_MS 4000

static void mouse_poll(void);
static void pointer_set(int x, int y, int buttons, int pressed, int released, int wheel);
extern int host_pointer_state[5];
static int g_drag_moved;

/* Which keys the USB keyboard holds down, as web key codes, for
 * host_key_held. */
extern unsigned char host_keys_held[256];
extern int host_keys_known;
static int hid_to_keycode(int h) {
    if (h >= 0x04 && h <= 0x1D) return 65 + (h - 0x04);         /* a-z */
    if (h >= 0x1E && h <= 0x26) return 49 + (h - 0x1E);         /* 1-9 */
    if (h == 0x27) return 48;                                   /* 0 */
    if (h >= 0x3A && h <= 0x45) return 112 + (h - 0x3A);        /* F1-F12 */
    switch (h) {
        case 0x28: return 13;  case 0x29: return 27;  case 0x2A: return 8;
        case 0x2B: return 9;   case 0x2C: return 32;  case 0x2D: return 189;
        case 0x2E: return 187; case 0x36: return 188; case 0x37: return 190;
        case 0x4F: return 39;  case 0x50: return 37;  case 0x51: return 40;
        case 0x52: return 38;
    }
    return -1;
}
static void usb_publish_held(void) {
    uint8_t r[8];
    pi_kbd_held(r);
    memset(host_keys_held, 0, sizeof host_keys_held);
    if (r[0] & 0x22) host_keys_held[16] = 1;                    /* Shift */
    if (r[0] & 0x11) host_keys_held[17] = 1;                    /* Ctrl */
    if (r[0] & 0x44) host_keys_held[18] = 1;                    /* Alt */
    for (int i = 2; i < 8; i++) {
        int k = hid_to_keycode(r[i]);
        if (k >= 0 && k < 256) host_keys_held[k] = 1;
    }
    host_keys_known = 1;
}

static int usb_getc(void) {
    static int q[8], qn;
    static int32_t next_look;
    if (qn > 0) { int c = q[0]; qn--; for (int i = 0; i < qn; i++) q[i] = q[i + 1]; return c; }
    if (g_usb_rc == -1) return -1;
    if (g_usb_rc != 0) {
        int32_t now = host_time_now_ms();
        if (now < USB_START_MS || now < next_look) return -1;
        next_look = now + 500;                 /* look twice a second */
        int rc = pi_kbd_init();
        if (rc != g_usb_rc) {
            g_usb_rc = rc;
            printf("[usb] %s\n", rc == 0 ? "keyboard found"
                               : rc == -1 ? "no USB controller" : "looking for a keyboard");
        }
        host_input_stats[0] = rc;
        if (rc != 0) return -1;
    }
    pi_kbd_event ev[4];
    int n = pi_kbd_poll(ev, 4);
    for (int k = 0; k < n && qn < 8; k++) {
        if (!ev[k].down) continue;
        int code = ev[k].code, c;
        int shift = pi_kbd_modifier() & 0x22;
        if      (code == 0x52) c = 1;
        else if (code == 0x51) c = 2;
        else if (code == 0x4F) c = shift ? 261 : 3;  /* Shift-Right: 261 */
        else if (code == 0x50) c = shift ? 260 : 4;  /* Shift-Left: 260 */
        else if (code == 0x4A) c = 256;              /* Home */
        else if (code == 0x4D) c = 257;              /* End */
        else if (code == 0x4B) c = 258;              /* Page Up */
        else if (code == 0x4E) c = 259;              /* Page Down */
        else if (code == 0x28 || code == 0x58) c = 13;       /* Enter, keypad Enter */
        else if (code == 0x4C) c = 262;                      /* Delete (Backspace is 8; 127 from a serial terminal) */
        else if (code >= 0x59 && code <= 0x61) c = '1' + (code - 0x59);  /* keypad */
        else if (code == 0x62) c = '0';
        else if (code == 0x63) c = '.';
        else if (code == 0x54) c = '/';
        else if (code == 0x55) c = '*';
        else if (code == 0x56) c = '-';
        else if (code == 0x57) c = '+';
        else if (code == 0x39) {                     /* Caps Lock: letters flip */
            g_caps = !g_caps;
            pi_kbd_set_leds(g_caps ? 2 : 0);
            c = 0;
        } else {
            int mod = pi_kbd_modifier();
            if (g_caps && code >= 0x04 && code <= 0x1D)       /* a letter: */
                mod = (mod & 0x22) ? (mod & ~0x22) : (mod | 0x02);  /* shift flips */
            c = hid_to_ascii(code, mod);
        }
        if (c > 0) { q[qn++] = c; host_input_stats[3]++; }
    }
    usb_publish_held();
    {
        int st, dev; uint32_t rs, pl, ok, err;
        pi_kbd_status(&st, &dev, &rs, &pl, &ok, &err);
        host_input_stats[0] = st == 3 ? 0 : st == 2 ? -1 : -2;
        host_input_stats[1] = (int)ok; host_input_stats[2] = (int)err;
        if (st != 3) { g_usb_rc = -2; host_keys_known = 0; }  /* keyboard went away: look again */
    }
    if (qn > 0) { int c = q[0]; qn--; for (int i = 0; i < qn; i++) q[i] = q[i + 1]; return c; }
    return -1;
}

static int console_getc(void) {
    /* a module that talks over the serial line (relay) has it to itself */
    extern int g_serial_raw;
    int c = g_serial_raw ? -1 : uart_try_getc();
    host_input_stats[4] = uart_rx_good; host_input_stats[5] = uart_rx_noise;
#ifdef POINTER_TEST
    /* Test builds: serial bytes drive the pointer, so the click handling
     * can be exercised in QEMU. 28-31 move it left, right, up, down;
     * 24 switches the step between 20 pixels and 2; 26 toggles the left
     * button; 25 is a right press; 17 and 18 are the wheel up and down;
     * 19 says the last pointer input was a touch (the pointer hides). */
    if (c == 19) { host_pointer_state[4] = 2; return -1; }
    if (c == 17 || c == 18 || (c >= 24 && c <= 26) || (c >= 28 && c <= 31)) {
        static int tb, step = 20;
        int x = host_pointer_state[0], y = host_pointer_state[1], pr = 0, rl = 0, wh = 0;
        if (c == 24) step = step == 20 ? 2 : 20;
        if (c == 28) x -= step;
        if (c == 29) x += step;
        if (c == 30) y -= step;
        if (c == 31) y += step;
        if (c == 26) { tb ^= 1; if (tb) pr = 1; else rl = 1; }
        if (c == 25) pr = 2;
        if (c == 17) wh = 1;
        if (c == 18) wh = -1;
        if (x < 0) x = 0;
        if (y < 0) y = 0;
        {   /* the real screen, 800x480 until it is known */
            int sw = host_screen_info[0] > 0 ? host_screen_info[0] : 800;
            int sh = host_screen_info[1] > 0 ? host_screen_info[1] : 480;
            if (x > sw - 1) x = sw - 1;
            if (y > sh - 1) y = sh - 1;
        }
        pointer_set(x, y, tb, pr, rl, wh);
        return -1;
    }
#endif
    if (c >= 0) return c;
    c = usb_getc();
    mouse_poll();
    return c;
}

/* ── Pointer (USB mouse) ──────────────────────────────────────────────
 * The mouse is polled with the keyboard. Its position and buttons are
 * published through host_pointer / host_pointer_event for the desktop
 * module; the kernel only draws the pointer shape over the finished
 * screen. The shape comes from pointer_shape(dst, max), called by name
 * in whichever module provides it (rows of text: # filled, . outline,
 * anything else clear). */
extern int  host_pointer_state[5];
extern void host_pointer_push(int type, int x, int y);
extern int  host_pointer_pending(void);

/* Copy n pixels of the canvas to the framebuffer, 16 at a time in
 * vector registers. The C library's memcpy is the small one (a byte at
 * a time), and the framebuffer is uncached: wide stores matter there.
 * The attribute keeps the compiler from turning the loop back into a
 * call of memcpy. */
typedef uint32_t px4 __attribute__((vector_size(16), may_alias, aligned(4)));
typedef uint32_t px1 __attribute__((may_alias));
__attribute__((optimize("no-tree-loop-distribute-patterns")))
static void copy_px(uint8_t* dst, const uint8_t* src, int n) {
    px4* d = (px4*)dst;
    const px4* s = (const px4*)src;
    for (; n >= 16; n -= 16, d += 4, s += 4) {
        px4 a = s[0], b = s[1], c = s[2], e = s[3];
        d[0] = a; d[1] = b; d[2] = c; d[3] = e;
    }
    for (; n >= 4; n -= 4) *d++ = *s++;
    px1* dw = (px1*)d;
    const px1* sw = (const px1*)s;
    for (; n > 0; n--) *dw++ = *sw++;
}

#define PTR_MAX_W 24
#define PTR_MAX_H 32
static char g_ptr_shape[PTR_MAX_H][PTR_MAX_W + 1];
static int  g_ptr_w, g_ptr_h;
static int  g_ptr_drawn, g_ptr_dx, g_ptr_dy;     /* where it is on screen now */
static int  g_ptr_dw, g_ptr_dh;                  /* and how big (the shape can change) */
static int  g_mouse_rc = -99;
static int  g_ptr_moved;

static void pointer_load_shape(shell_t* sh) {
    static char text[2048];
    static const char* fallback[] = {
        ".", "..", ".#.", ".##.", ".###.", ".####.", ".#####.", ".######.",
        ".#######.", ".########.", ".#####.....", ".##.##.", ".#. .##.",
        "..  .##.", ".    .##.", "     .##.", "      ..", 0 };
    int n = shell_call_text(sh, "pointer_shape", text, sizeof text);
    g_ptr_w = g_ptr_h = 0;
    if (n > 0) {
        int col = 0;
        for (int i = 0; i <= n && g_ptr_h < PTR_MAX_H; i++) {
            char c = i < n ? text[i] : '\n';
            if (c == '\n') {
                if (col > 0 || i < n) { g_ptr_shape[g_ptr_h][col] = 0; if (col > g_ptr_w) g_ptr_w = col; g_ptr_h++; }
                col = 0;
            } else if (col < PTR_MAX_W) g_ptr_shape[g_ptr_h][col++] = c;
        }
    }
    if (g_ptr_w == 0) {
        for (g_ptr_h = 0; fallback[g_ptr_h]; g_ptr_h++) {
            strcpy(g_ptr_shape[g_ptr_h], fallback[g_ptr_h]);
            int l = (int)strlen(fallback[g_ptr_h]);
            if (l > g_ptr_w) g_ptr_w = l;
        }
    }
}

/* Put back the screen under the pointer, then draw it at its new place. */
static void pointer_show(shell_t* sh, const pi_fb* fb) {
    const uint8_t* src = shell_framebuffer(sh);
    if (!src || !fb->pixels || !host_pointer_state[3]) return;
    int sw = shell_framebuffer_width(sh), shh = shell_framebuffer_height(sh);
    int W = sw < (int)fb->width ? sw : (int)fb->width;
    int H = shh < (int)fb->height ? shh : (int)fb->height;
    if (g_ptr_drawn) {
        for (int r = 0; r < g_ptr_dh; r++) {
            int y = g_ptr_dy + r;
            if (y < 0 || y >= H) continue;
            int x0 = g_ptr_dx, n = g_ptr_dw;
            if (x0 + n > W) n = W - x0;
            if (n > 0) copy_px(fb->pixels + y * fb->pitch + x0 * 4, src + ((size_t)y * sw + x0) * 4, n);
        }
    }
    int px = host_pointer_state[0], py = host_pointer_state[1];
    for (int r = 0; r < g_ptr_h; r++) {
        int y = py + r;
        if (y < 0 || y >= H) continue;
        for (int c = 0; g_ptr_shape[r][c]; c++) {
            int x = px + c;
            char ch = g_ptr_shape[r][c];
            if (x < 0 || x >= W || (ch != '#' && ch != '.')) continue;
            uint8_t* d = fb->pixels + y * fb->pitch + x * 4;
            uint8_t v = ch == '#' ? 0xFF : 0x00;
            d[0] = v; d[1] = v; d[2] = v; d[3] = 0xFF;
        }
    }
    g_ptr_dx = px; g_ptr_dy = py; g_ptr_drawn = 1;
    g_ptr_dw = g_ptr_w; g_ptr_dh = g_ptr_h;
    g_ptr_moved = 0;
}

static void pointer_set(int x, int y, int buttons, int pressed, int released, int wheel) {
    if (pressed || released || wheel) shell_note_input();
    if (x != host_pointer_state[0] || y != host_pointer_state[1]) {
        g_ptr_moved = 1;
        shell_note_input();
        if (buttons & 1) g_drag_moved = 1;      /* dragging: the desktop follows */
    }
    host_pointer_state[0] = x; host_pointer_state[1] = y;
    host_pointer_state[2] = buttons; host_pointer_state[3] = 1;
    host_pointer_state[4] = 1;                  /* a mouse (a touch driver sets 2) */
    if (pressed & 1)  host_pointer_push(1, x, y);
    if (released & 1) host_pointer_push(2, x, y);
    if (pressed & 2)  host_pointer_push(3, x, y);
    for (; wheel > 0; wheel--) host_pointer_push(4, x, y);
    for (; wheel < 0; wheel++) host_pointer_push(5, x, y);
}

/* Called every idle slice once the USB stack is running. */
static void mouse_poll(void) {
    static int32_t next_look;
    if (g_usb_rc == -99 || g_usb_rc == -1 || g_mouse_rc == -1) return;
    if (g_mouse_rc != 0) {
        int32_t now = host_time_now_ms();
        if (now < next_look) return;
        next_look = now + 500;
        int rc = pi_mouse_init();
        if (rc != g_mouse_rc) {
            g_mouse_rc = rc;
            if (rc == 0) printf("[usb] mouse found\n");
        }
        host_input_stats[6] = rc;
        if (rc != 0) return;
    }
    if (pi_mouse_poll() < 0) { g_mouse_rc = -1; return; }
    int x, y, b, wheel, pr, rl, st, dev; uint32_t pl, ok, err;
    pi_mouse_state(&x, &y, &b, &wheel);
    pi_mouse_consume_edges(&pr, &rl);
    if (wheel) pi_mouse_clear_wheel();
    pointer_set(x, y, b, pr, rl, wheel);
    pi_mouse_status(&st, &dev, &pl, &ok, &err);
    host_input_stats[6] = st == 3 ? 0 : -2;
    host_input_stats[7] = (int)ok;
    host_input_stats[8] = (int)err;
    if (st != 3) g_mouse_rc = -2;
}

/* ── USB counters for sysinfo ────────────────────────────────────────
 * CherryUSB reads keyboard and mouse on their interrupt endpoints and
 * handles a device that leaves and comes back itself, so the kernel
 * restarts nothing (the restart and power cycle written for LdB's polled
 * driver went to the attic with it, 2026-12-02). The counters, kept by
 * drivers/usb_cherry/neos_usb.c, go to sysinfo (host_input_stat 8-19);
 * the firmware's power flags are read when sysinfo asks (15). */
extern uint32_t neos_usb_timeouts, neos_usb_naks, neos_usb_hard, neos_usb_reclaims;
extern uint32_t neos_usb_xact, neos_usb_stall, neos_usb_babble, neos_usb_toggle;
extern int      neos_usb_last_err;

/* The firmware's "throttled" flags (tag 0x00030046): bit 0 under-voltage
 * now, bit 16 under-voltage seen since boot; 2/18 throttled, 1/17 the
 * ARM clock capped. -1 if the firmware did not answer. */
static int32_t power_flags(void) {
    static volatile uint32_t __attribute__((aligned(16))) m[8];
    m[0] = 7 * 4; m[1] = 0;
    m[2] = 0x00030046; m[3] = 4; m[4] = 0; m[5] = 0;
    m[6] = 0;
    if (mbox_call(m) != 0) return -1;
    return (int32_t)m[5];
}

/* host_input_stat asks for entry `which`: the counters are copied and
 * the power flags read then, not on a timer (nothing runs while nobody
 * looks; a change is said on serial when it is seen). */
static void input_stat_refresh(int which) {
    host_input_stats[9]  = (int)neos_usb_timeouts;
    host_input_stats[10] = (int)neos_usb_hard;
    host_input_stats[11] = (int)neos_usb_naks;
    host_input_stats[12] = (int)neos_usb_reclaims;
    host_input_stats[14] = neos_usb_last_err;
    host_input_stats[16] = (int)neos_usb_xact;
    host_input_stats[17] = (int)neos_usb_stall;
    host_input_stats[18] = (int)neos_usb_babble;
    host_input_stats[19] = (int)neos_usb_toggle;
    if (which != 15) return;
    static int32_t power_at, last_flags = -2;
    int32_t now = host_time_now_ms();
    if (last_flags != -2 && now - power_at < 500) return;   /* asked twice in a frame */
    power_at = now;
    int32_t f = power_flags();
    host_input_stats[15] = f;
    if (f != last_flags) {
        if (last_flags != -2 || f != 0)
            printf("[power] firmware flags 0x%05x%s%s\n", (unsigned)f,
                   (f & 1) ? " UNDER-VOLTAGE NOW" : "",
                   (f & 0x10000) ? " (under-voltage seen since boot)" : "");
        last_flags = f;
    }
}

/* Copy to the screen only what was drawn since the last frame (the
 * canvas's dirty part): a program animating its window costs its window,
 * not the whole screen. */
static void present(shell_t* sh, const pi_fb* fb) {
    const uint8_t* src = shell_framebuffer(sh);
    if (!src || !fb->pixels) return;
    int sw = shell_framebuffer_width(sh), sh_h = shell_framebuffer_height(sh);
    int w = sw < (int)fb->width ? sw : (int)fb->width;
    int h = sh_h < (int)fb->height ? sh_h : (int)fb->height;
    int x0, y0, x1, y1;
    if (!host_draw_take_dirty("host_draw", &x0, &y0, &x1, &y1)) return;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > w) x1 = w;
    if (y1 > h) y1 = h;
    for (int y = y0; y < y1; y++)
        copy_px(fb->pixels + y * fb->pitch + x0 * 4, src + ((size_t)y * sw + x0) * 4, x1 - x0);
}

#ifdef NEOS_IDLE_TRACE
/* Debug build only: every 5 s, how often the main loop woke and which
 * modules received calls meanwhile (to see what runs while idle). */
static void idle_trace(kernel_t* k, int wait_ms) {
    static int32_t t0;
    static int wakes, waits[4];
    static uint32_t last_in[2048];
    wakes++;
    waits[wait_ms <= 20 ? 0 : wait_ms <= 200 ? 1 : wait_ms <= 1000 ? 2 : 3]++;
    int32_t now = host_time_now_ms();
    if (now - t0 < 5000) return;
    t0 = now;
    static module_info mi[2048];
    int n = 2048;
    kernel_list_modules(k, mi, &n);
    printf("[idle] 5 s: %d wakes (wait <=20ms %d, <=200 %d, <=1s %d, more %d):",
           wakes, waits[0], waits[1], waits[2], waits[3]);
    wakes = 0; waits[0] = waits[1] = waits[2] = waits[3] = 0;
    for (int i = 0; i < n && i < 2048; i++) {
        uint32_t in = (uint32_t)kernel_stat(k, i, KS_IN);
        if (in != last_in[i]) printf(" %s:%u", mi[i].name, (unsigned)(in - last_in[i]));
        last_in[i] = in;
    }
    printf("\n");
    /* what each module called, by function (counts since the last report) */
    static char tn[256][8][32];
    static int tc[256][8];
    for (int i = 0; i < n && i < 256; i++) {
        char line[400]; int len = 0;
        line[0] = 0;
        for (int j = 0; j < 8; j++) {
            char nm[32];
            int c = kernel_stat_top(k, i, j, nm, sizeof nm);
            if (c < 0) break;
            int prev = 0;
            for (int q = 0; q < 8; q++) if (!strcmp(tn[i][q], nm)) prev = tc[i][q];
            if (c != prev && len < 330) len += snprintf(line + len, sizeof line - len, " %s:%d", nm, c - prev);
        }
        for (int j = 0; j < 8; j++) {
            char nm[32];
            int c = kernel_stat_top(k, i, j, nm, sizeof nm);
            if (c < 0) { tn[i][j][0] = 0; tc[i][j] = 0; continue; }
            snprintf(tn[i][j], 32, "%s", nm); tc[i][j] = c;
        }
        if (len) printf("[idle]   %s calls%s\n", mi[i].name, line);
    }
}
#endif

/* ── A status line drawn straight onto the screen ─────────────────────
 * For steps that could stop the system (today: starting USB): the
 * text is drawn into the framebuffer at once, bottom left, white on
 * dark red, with no module involved, so if the system stops there the
 * last step stays readable on the screen (most cards have no serial
 * cable). An empty text clears it at the next frame. */
static const pi_fb* g_status_fb;
static int g_status_clear;          /* the line to be painted over from the canvas */
static char g_status_text[128];     /* drawn again after each frame, for a minute */
static char g_status_prev[200];
static char g_card_st[160];         /* the card's outcome at boot, in words */     /* a failure kept on the row above (the desktop's) */
static int32_t g_status_at;
static void status_draw(const char* text);
static int g_status_from_log;
void neos_status(const char* text) {
    if (text && text[0]) printf("[status] %s\n", text);
    g_status_from_log = 0;
    snprintf(g_status_text, sizeof g_status_text, "%s", text ? text : "");
    g_status_at = host_time_now_ms();
    status_draw(g_status_text);
}
/* one line of the status box: row 0 the bottom, 1 the one above */
static void status_row(const char* text, int rowi) {
    const pi_fb* fb = g_status_fb;
    int y0 = fb->height - (FONT_CELL_H + 4) * (rowi + 1), x0 = 4;
    int n = text ? (int)strlen(text) : 0;
    if (n > (fb->width - 8) / FONT_CELL_W) n = (fb->width - 8) / FONT_CELL_W;
    static int wide[2];             /* cells the box had: a shorter text covers them */
    if (!n) { wide[rowi] = 0; return; }
    if (n > wide[rowi]) wide[rowi] = n;
    uint32_t bg = fb->is_bgra ? 0xFF000080u : 0xFF800000u;   /* dark red either way */
    /* each pixel written once with its last colour (box or letter):
     * filling the box, then the letters, showed as lines that pulsed
     * on the Pi's screen (the person's photos, 2026-12-03) */
    for (int y = y0 - 2; y < y0 + FONT_CELL_H + 2 && y < fb->height; y++) {
        uint32_t* row = (uint32_t*)(fb->pixels + y * fb->pitch);
        int r = y - y0;
        for (int x = x0 - 2; x < x0 + wide[rowi] * FONT_CELL_W + 2 && x < fb->width; x++) {
            uint32_t px = bg;
            int i = (x - x0) / FONT_CELL_W, b = (x - x0) % FONT_CELL_W;
            if (r >= 0 && r < FONT_CELL_H && x >= x0 && i < n) {
                int c = (unsigned char)text[i];
                if (c >= FONT_FIRST && c <= FONT_LAST && (font_8x16[c - FONT_FIRST][r] & (0x80 >> b)))
                    px = 0xFFFFFFFFu;
            }
            if (row[x] != px) row[x] = px;
        }
    }
    arch_cache_flush(fb->pixels + (size_t)(y0 - 2) * fb->pitch, (size_t)(FONT_CELL_H + 4) * fb->pitch);
}
/* the status: the text on the bottom row, a kept failure above it (so
 * the USB steps after it do not hide the desktop's failure) */
static void status_draw(const char* text) {
    const pi_fb* fb = g_status_fb;
    if (!fb || !fb->pixels) return;
    if (g_status_prev[0]) status_row(g_status_prev, 1);
    if (!text || !text[0]) { if (!g_status_prev[0]) g_status_clear = 1; status_row("", 0); return; }
    status_row(text, 0);
}

/* Until the desktop's first frame, each line written to the serial log
 * is also the status line on the screen: a card that stops or stays
 * black before the desktop shows where (most cards have no serial
 * cable). The [status] lines neos_status writes are skipped (they
 * are drawn already). */
extern void (*neos_write_hook)(const char* p, size_t n);
static char g_logline[128];
static int g_logn;                  /* g_status_from_log: the line shown is a log line */
static void boot_log_hook(const char* p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        char c = p[i];
        if (c == '\n') {
            g_logline[g_logn] = 0;
            if (g_logn && strncmp(g_logline, "[status]", 8)) {
                snprintf(g_status_text, sizeof g_status_text, "%s", g_logline);
                g_status_from_log = 1;
                g_status_at = host_time_now_ms();
                status_draw(g_status_text);
            }
            g_logn = 0;
        } else if (c != '\r' && g_logn < (int)sizeof g_logline - 1) {
            g_logline[g_logn++] = c;
        }
    }
}

/* The shell's boot screen puts what it drew on the screen through this
 * (shell_config.screen_put): canvas rows straight to the framebuffer. */
static void boot_screen_put(int x0, int y0, int x1, int y1, const uint8_t* rgba, int stride_px) {
    const pi_fb* fb = g_status_fb;
    if (!fb || !fb->pixels) return;
    if (x1 > (int)fb->width) x1 = (int)fb->width;
    if (y1 > (int)fb->height) y1 = (int)fb->height;
    for (int y = y0 < 0 ? 0 : y0; y < y1; y++)
        if (x1 > x0) copy_px(fb->pixels + y * fb->pitch + x0 * 4, rgba + ((size_t)y * stride_px + x0) * 4, x1 - x0);
}

void kernel_main(void) {
    uart_init();
    host_input_stat_refresh = input_stat_refresh;
    arch_mmu_init();
    printf("\nNEos — Raspberry Pi 3B/3B+\n\n");
    printf("[cpu] caches %s\n", arch_mmu_is_on() ? "on" : "off");
    {
        uint32_t hz = mbox_arm_full_speed();
        if (hz) printf("[cpu] ARM clock %u MHz\n", (unsigned)(hz / 1000000));
        else    printf("[cpu] ARM clock unknown (firmware did not answer)\n");
    }

    /* ── Display ──────────────────────────────────────────────────── */
    pi_fb fb = {0};
    uint32_t fw = mbox_firmware_rev();
    if (fw) {
        uint32_t ov[4] = {0};
        int rc = pi_fb_no_overscan(ov);
        printf("[fb] overscan was top %u bottom %u left %u right %u; %s\n",
               (unsigned)ov[0], (unsigned)ov[1], (unsigned)ov[2], (unsigned)ov[3],
               rc == 0 ? "now 0" : "firmware refused to change it");
    }
    int scr_w = SCREEN_W, scr_h = SCREEN_H;
    if (fw) {
        /* The screen's own size (EDID) first: the firmware reports what
         * config.txt asked for, and a scaler board then stretches that. */
        int ew, eh;
        int have_edid = pi_fb_edid_size(&ew, &eh) == 0;
        if (have_edid) {
            printf("[fb] screen says it is %dx%d\n", ew, eh);
            host_screen_info[8] = ew; host_screen_info[9] = eh;
        }
        /* The screen's own size when it is one we draw at; otherwise
         * (no EDID, or a made-up one: with hdmi_ignore_edid the firmware
         * reports 1920x1080) the size the firmware was configured for. */
        if (have_edid && ew <= 1280 && eh <= 800) {
            scr_w = ew; scr_h = eh;
        } else {
            pi_fb_display_size(&scr_w, &scr_h);
        }
    }
    if (scr_w > 1280 || scr_h > 800) { scr_w = SCREEN_W; scr_h = SCREEN_H; }
    int have_fb = fw && pi_fb_init(&fb, scr_w, scr_h) == 0;
    if (!have_fb && fw && (scr_w != SCREEN_W || scr_h != SCREEN_H))
        have_fb = pi_fb_init(&fb, SCREEN_W, SCREEN_H) == 0;
    if (have_fb) g_status_fb = &fb;
    if (have_fb) neos_write_hook = boot_log_hook;   /* the boot log on the screen */
    if (have_fb) {
        scr_w = (int)fb.width; scr_h = (int)fb.height;
        arch_mmu_uncache(fb.pixels, (unsigned long)fb.pitch * (unsigned long)fb.height);
        memset(fb.pixels, 0, (size_t)fb.pitch * (size_t)fb.height);
        printf("[fb] display %dx%d\n", scr_w, scr_h);
        int pw = 0, ph = 0, vw = 0, vh = 0;
        pi_fb_query(&pw, &ph, &vw, &vh);
        host_screen_info[0] = scr_w; host_screen_info[1] = scr_h;
        host_screen_info[2] = pw;    host_screen_info[3] = ph;
        host_screen_info[4] = vw;    host_screen_info[5] = vh;
        host_screen_info[6] = fb.pitch;
        host_screen_info[7] = fb.pitch ? fb.size / fb.pitch : 0;
        printf("[fb] firmware: physical %dx%d, virtual %dx%d, %d bytes a row, %d rows\n",
               pw, ph, vw, vh, fb.pitch, host_screen_info[7]);
    } else {
        memset(&fb, 0, sizeof fb);
        printf("[fb] no display (serial only)\n");
    }

    /* ── Cores ────────────────────────────────────────────────────
     * Release the other cores and count those that check in; the
     * kernel places modules on the ones that run. */
    {
        int ids[K_MAX_CORES];
        int n = arch_smp_start(ids, K_MAX_CORES);
        kernel_set_cores(ids, n);
        for (int i = 1; i < n; i++) arch_smp_go(ids[i]);
        printf("[cpu] %d core%s", n, n == 1 ? "" : "s");
        if (n > 1) {
            printf(" (");
            for (int i = 0; i < n; i++) printf(i ? " %d" : "%d", ids[i]);
            printf(")");
        }
        printf("\n");
    }

    /* ── Storage ──────────────────────────────────────────────────
     * The card's FAT partition holds kernel8.img and, beside it, the
     * MODULES folder: every module is a .nb file there, and each module
     * saves into its own file. */
    static pi_block_dev disk;
    static fat_fs card;
    int have_card = 0;
    const char* via = "";
    if (fw && pi_block_init_card(&disk, &via) == 0) {
        printf("[disk] SD card (%s), %llu MB\n", via,
               (unsigned long long)(disk.total_blocks / 2048));
        if (fat_mount(&card, &disk) == 0) {
            printf("[disk] FAT%d volume found; modules are saved to it\n", card.bits);
            have_card = 1;
        } else {
            printf("[disk] no FAT volume on the card\n");
        }
    }
    if (!have_card) printf("[disk] no card: there are no modules to load\n");

    /* ── Kernel, host services ────────────────────────────────────── */
    shell_config cfg = {0};
    cfg.canvas_width = scr_w;
    cfg.canvas_height = scr_h;
    cfg.enable_draw = 1; cfg.enable_audio = 1; cfg.enable_input = 1;
    cfg.enable_persist = 1; cfg.enable_clipboard = 1;
    cfg.log_sink = 1;
    cfg.console_getc = console_getc;
    if (have_fb) { cfg.screen_put = boot_screen_put; cfg.sleep_ms = arch_sleep_ms; }
    shell_t* sh = shell_create(&cfg);
    if (!sh) { printf("kernel: startup failed\n"); return; }
    kernel_t* k = shell_kernel(sh);
    kernel_lock();

    /* ── Modules ──────────────────────────────────────────────────
     * The kernel image contains no modules. They are the .nb files in
     * the card's MODULES folder; each one found is compiled and
     * registered. */
    extern size_t neos_heap_used(void), neos_heap_size(void);
    size_t heap_before = neos_heap_used();
    int loaded = have_card ? shell_use_card(sh, &card) : 0;
    {   /* what was found, for the SD inspector (host_card_status) */
        char why[96], st[160];
        if (have_card) {
            shell_add_volume(sh, &card, "SD card");
            snprintf(st, sizeof st, "SD card (%s), FAT%d, %u MB: in use", via, card.bits,
                     (unsigned)((uint64_t)card.n_clusters * card.spc / 2048));
        } else if (fw && disk.read) {
            fat_why(&disk, why, sizeof why);
            snprintf(st, sizeof st, "SD card: %s", why);
        } else if (!fw) snprintf(st, sizeof st, "SD card: no firmware answer, card not tried");
        else snprintf(st, sizeof st, "SD card: none found (%s)", pi_block_why);
        shell_card_status(sh, st);
        snprintf(g_card_st, sizeof g_card_st, "%s", st);
    }
    printf("[mem] modules took %u KB of RAM (heap %u KB used of %u MB)\n",
           (unsigned)((neos_heap_used() - heap_before) >> 10), (unsigned)(neos_heap_used() >> 10),
           (unsigned)(neos_heap_size() >> 20));
    {   /* what stays held, not the highest the heap reached while loading */
        struct mallinfo mi = mallinfo();
        printf("[mem] held now %u KB (free inside the heap %u KB)\n",
               (unsigned)(mi.uordblks >> 10), (unsigned)(mi.fordblks >> 10));
    }
    printf("[modules] %d loaded from the card\n", loaded);
    if (loaded == 0)
        printf("[modules] none found: put the .nb files in a MODULES folder "
               "next to kernel8.img\n");
    /* The session is the module that provides SESSION_PUMP; it stays on
     * core 0 with the drawing. */
    char session[64] = "";
    if (kernel_provider(k, SESSION_PUMP, session, sizeof session) != 1) session[0] = 0;
    if (session[0]) kernel_pin(k, session, 0);
    shell_init_modules(sh);

    arch_idle_init();
    printf("[idle] %s\n", arch_idle_is_wfi() ? "CPU sleeps between events"
                                             : "timer wake-up unavailable; polling");
    printf("[boot] ready (heap %u KB used)\n", (unsigned)(neos_heap_used() >> 10));

    pointer_load_shape(sh);
    if (have_fb) pi_mouse_set_viewport(scr_w, scr_h);
    host_pointer_state[0] = scr_w / 2; host_pointer_state[1] = scr_h / 2;

    /* ── Idle loop ────────────────────────────────────────────────── */
    int complained = 0;
    int32_t last_key_ms = 0;
    for (;;) {
        wasm_val r = {0};
        int wait_ms = 1000;
        int rc = K_ERR_NO_SUCH_FN;
        if (!session[0]) {
            /* Found by the function's name: exactly one module must have it. */
            int n = kernel_provider(k, SESSION_PUMP, session, sizeof session);
            if (n != 1) session[0] = 0;
            if (n > 1) rc = K_ERR_DUPLICATE;
            if (session[0]) kernel_pin(k, session, 0);
        }
        if (session[0]) rc = shell_call(sh, session, SESSION_PUMP, NULL, 0, &r);
        if (rc == K_OK) {
            wait_ms = r.v.i32;
            complained = 0;
        } else {
            if (!complained) {
                char why[120];
                snprintf(why, sizeof why, "the desktop (%s): %s", SESSION_PUMP,
                         rc == K_ERR_DUPLICATE ? "more than one module provides it"
                                               : kernel_strerror(rc));
                printf("[session] %s\n", why);
                snprintf(g_status_prev, sizeof g_status_prev, "%s", why);   /* kept on the screen */
                if (rc == K_ERR_NO_SUCH_FN || rc == K_ERR_NO_SUCH_MODULE) {
                    /* say why: the desktop's own line from the modules
                     * that did not load, else how many did not, else
                     * that no desktop file was there */
                    char line[140];
                    int nl = shell_not_loaded_count(), found = 0;
                    for (int i = 0; shell_not_loaded_line(i, line, sizeof line) >= 0; i++)
                        if (strstr(line, "desktop") || strstr(line, "DESKTOP")) { found = 1; break; }
                    if (found)
                        snprintf(g_status_prev, sizeof g_status_prev, "did not load: %s", line);
                    else if (nl > 0 && shell_not_loaded_line(0, line, sizeof line) >= 0)
                        snprintf(g_status_prev, sizeof g_status_prev,
                                 "no desktop; %d files did not load, first %s", nl, line);
                    else if (kernel_module_index(k, "desktop") >= 0)
                        snprintf(g_status_prev, sizeof g_status_prev,
                                 "desktop loaded without desktop_pump: MODULES/DESKTOP.NB cut short? copy it again");
                    else {
                        char cn[160];
                        shell_card_note(sh, "desktop", cn, sizeof cn);
                        if (!strcmp(cn, "no card in use")) snprintf(cn, sizeof cn, "%s", g_card_st);
                        snprintf(g_status_prev, sizeof g_status_prev,
                                 "no desktop: %s; heap %u/%u MB", cn,
                                 (unsigned)(neos_heap_used() >> 20), (unsigned)(neos_heap_size() >> 20));
                    }
                    char un[120];                   /* and what the update could not do */
                    if (shell_update_note(un, sizeof un) > 0) {
                        size_t L = strlen(g_status_prev);
                        snprintf(g_status_prev + L, sizeof g_status_prev - L, "; %s", un);
                    }
                    printf("[session] %s\n", g_status_prev);
                }
                status_draw(g_status_text);
            }
            complained = 1;
            if (rc == K_ERR_NO_SUCH_MODULE || rc == K_ERR_NO_SUCH_FN) session[0] = 0;
        }
        if (wait_ms < 0) wait_ms = 0;
        if (wait_ms > MAX_WAIT_MS) wait_ms = MAX_WAIT_MS;

        /* the pointer's old place is put back from the canvas and it is
         * drawn again, whether or not the copied part reached it */
        int framed = 0;                             /* a new frame: the status goes over it again */
        if (host_draw_take_present("host_draw")) {
            framed = 1;
            present(sh, &fb); pointer_show(sh, &fb);
            if (g_status_prev[0]) { g_status_prev[0] = 0; g_status_clear = 1; status_row("", 1); }
            if (neos_write_hook) {                  /* the desktop is up: the log leaves the screen */
                neos_write_hook = NULL;
                if (g_status_from_log) neos_status("");
            }
        }
        if (framed && g_status_prev[0] && !g_status_text[0]) status_draw("");
        if (g_status_text[0]) {                     /* the status line over the new frame */
            if (host_time_now_ms() - g_status_at > 60000) neos_status("");
            else if (framed) status_draw(g_status_text);
        }
        if (g_status_clear && fb.pixels) {          /* the status line done with: the desktop back */
            g_status_clear = 0;
            const uint8_t* src = shell_framebuffer(sh);
            int sw = shell_framebuffer_width(sh), shh = shell_framebuffer_height(sh);
            int w = sw < (int)fb.width ? sw : (int)fb.width;
            for (int y = (int)fb.height - 2 * (FONT_CELL_H + 4) - 4; src && y < (int)fb.height && y < shh; y++)
                if (y >= 0) copy_px(fb.pixels + y * fb.pitch, src + (size_t)y * sw * 4, w);
            pointer_show(sh, &fb);
        }
        else if (g_ptr_moved) pointer_show(sh, &fb);
        {   /* the pointer's source changed (mouse, touch): the pointer
             * module says the shape again (blank on touch, if it wants) */
            static int src_was;
            if (host_pointer_state[4] != src_was) {
                src_was = host_pointer_state[4];
                pointer_load_shape(sh);
                pointer_show(sh, &fb);
            }
        }

        /* A changed module is saved into its file once the keyboard has
         * been quiet for a moment, so typing a note is one write, not one
         * per key. */
        if (shell_cas10_pending(sh)) {
            int32_t quiet = host_time_now_ms() - last_key_ms;
            if (quiet >= SAVE_QUIET_MS) shell_cas10_flush(sh);
            else if (wait_ms > SAVE_QUIET_MS - quiet) wait_ms = SAVE_QUIET_MS - quiet;
        }

        arch_watchdog_feed();
#ifdef NEOS_IDLE_TRACE
        idle_trace(k, wait_ms);
#endif

        /* Measure the modules and move them between cores now and then. */
        kernel_balance(k);

        /* Functions modules asked to have called when something has
         * changed (host_on_change): no timer, only a counter looked at. */
        shell_change_run(sh);
        {   /* user activity waiting for its check: wake for it */
            int cw = shell_change_wait(sh);
            if (cw >= 0 && wait_ms > cw) wait_ms = cw;
        }

        int32_t deadline = host_time_now_ms() + wait_ms;
        int slice = kernel_cores() > 1 ? SMP_SLICE_MS : KEY_SLICE_MS;
        g_drag_moved = 0;
        while (!host_sys_key_pending() && !host_pointer_pending() && !g_drag_moved) {
            if (g_ptr_moved) pointer_show(sh, &fb);
            int32_t left = deadline - host_time_now_ms();
            if (left <= 0) break;
            arch_watchdog_feed();
            kernel_unlock();
            kernel_service();
            arch_sleep_ms(left < slice ? left : slice);
            kernel_lock();
        }
        if (host_sys_key_pending()) { last_key_ms = host_time_now_ms(); shell_note_input(); }
    }
}
