/* host_input.c — input pump that drives the NB input module. */

#include "host_input.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __linux__
#include <unistd.h>
#include <fcntl.h>
#include <termios.h>
#include <sys/select.h>
#endif

/* ─── Event queue (used by SCRIPTED backend) ──────────────────────── */

typedef enum {
    EV_KEY = 0, EV_MOUSE = 1, EV_CLICK = 2, EV_AXIS = 3, EV_BTN = 4,
} ev_kind;

typedef struct {
    ev_kind kind;
    int     a, b;  /* meaning depends on kind */
} ev;

#define HI_QUEUE_CAP 256

typedef struct hi_state {
    char*              module_name;     /* registration name */
    host_input_config  cfg;
    /* Scripted queue */
    ev                 queue[HI_QUEUE_CAP];
    int                qhead, qtail;
    /* stdin/evdev fds */
    int                fd_stdin;
    int                fds_evdev[32];
    int                n_fds_evdev;
#ifdef __linux__
    struct termios     tty_saved;
    int                tty_was_raw;
#endif
    struct hi_state*   next;
} hi_state;

static hi_state* g_states = NULL;

static hi_state* find_state(const char* nm) {
    if (!nm) return NULL;
    for (hi_state* s = g_states; s; s = s->next)
        if (!strcmp(s->module_name, nm)) return s;
    return NULL;
}

/* ─── Queue ops ───────────────────────────────────────────────────── */

static int q_push(hi_state* s, const ev* e) {
    int next = (s->qtail + 1) % HI_QUEUE_CAP;
    if (next == s->qhead) return -1;  /* full */
    s->queue[s->qtail] = *e;
    s->qtail = next;
    return 0;
}
static int q_pop(hi_state* s, ev* out) {
    if (s->qhead == s->qtail) return -1;  /* empty */
    *out = s->queue[s->qhead];
    s->qhead = (s->qhead + 1) % HI_QUEUE_CAP;
    return 0;
}

/* ─── Backend availability ────────────────────────────────────────── */

int host_input_backend_available(host_input_backend b) {
    switch (b) {
        case HOST_INPUT_BACKEND_SCRIPTED: return 1;
        case HOST_INPUT_BACKEND_NULL:     return 1;
#ifdef __linux__
        case HOST_INPUT_BACKEND_STDIN:    return 1;
#else
        case HOST_INPUT_BACKEND_STDIN:    return 0;
#endif
#ifdef HOST_INPUT_USE_EVDEV
        case HOST_INPUT_BACKEND_EVDEV:    return 1;
#else
        case HOST_INPUT_BACKEND_EVDEV:    return 0;
#endif
        default: return 0;
    }
}
const char* host_input_backend_name(host_input_backend b) {
    switch (b) {
        case HOST_INPUT_BACKEND_SCRIPTED: return "scripted";
        case HOST_INPUT_BACKEND_STDIN:    return "stdin";
        case HOST_INPUT_BACKEND_EVDEV:    return "evdev";
        case HOST_INPUT_BACKEND_NULL:     return "null";
        default: return "unknown";
    }
}

/* ─── Push one event into the NB input module ────────────────────── */

/* The events go to functions named input_set_key, input_set_mouse, ...
 * in whichever module provides them (found through the kernel by the
 * function's name); none is no error. */
static int call_input(hi_state* s, const char* fn,
                      const wasm_val* args, int n) {
    char mod[64];
    if (!s->cfg.kernel) return -1;
    if (kernel_provider(s->cfg.kernel, fn, mod, sizeof mod) != 1) return 0;
    if (kernel_get_state(s->cfg.kernel, mod) != MS_READY) return 0;
    return kernel_call(s->cfg.kernel, mod, fn, args, n, NULL);
}

static void apply_event(hi_state* s, const ev* e) {
    wasm_val v[4] = {0};
    switch (e->kind) {
        case EV_KEY:
            v[0].t = WT_I32; v[0].v.i32 = e->a;
            v[1].t = WT_I32; v[1].v.i32 = e->b;
            call_input(s, "input_set_key", v, 2);
            break;
        case EV_MOUSE:
            v[0].t = WT_I32; v[0].v.i32 = e->a;
            v[1].t = WT_I32; v[1].v.i32 = e->b;
            call_input(s, "input_set_mouse", v, 2);
            break;
        case EV_CLICK:
            v[0].t = WT_I32; v[0].v.i32 = e->a;
            v[1].t = WT_I32; v[1].v.i32 = e->b;
            call_input(s, "input_set_click", v, 2);
            break;
        case EV_AXIS:
            v[0].t = WT_I32; v[0].v.i32 = e->a;
            v[1].t = WT_I32; v[1].v.i32 = e->b;
            call_input(s, "input_set_axis", v, 2);
            break;
        case EV_BTN:
            v[0].t = WT_I32; v[0].v.i32 = e->a;
            v[1].t = WT_I32; v[1].v.i32 = e->b;
            call_input(s, "input_set_btn", v, 2);
            break;
    }
}

/* ─── stdin backend (raw mode, ASCII keys) ────────────────────────── */

#ifdef __linux__
static int set_raw(hi_state* s) {
    s->fd_stdin = STDIN_FILENO;
    if (!isatty(s->fd_stdin)) {
        /* OK to use stdin even if not a tty (for piped tests); just
         * don't try to set raw mode. */
        s->tty_was_raw = 0;
        int flags = fcntl(s->fd_stdin, F_GETFL);
        if (flags != -1) fcntl(s->fd_stdin, F_SETFL, flags | O_NONBLOCK);
        return 0;
    }
    if (tcgetattr(s->fd_stdin, &s->tty_saved) != 0) return -1;
    struct termios raw = s->tty_saved;
    raw.c_lflag &= ~(ICANON | ECHO);
    raw.c_cc[VMIN] = 0; raw.c_cc[VTIME] = 0;
    if (tcsetattr(s->fd_stdin, TCSANOW, &raw) != 0) return -1;
    int flags = fcntl(s->fd_stdin, F_GETFL);
    if (flags != -1) fcntl(s->fd_stdin, F_SETFL, flags | O_NONBLOCK);
    s->tty_was_raw = 1;
    return 0;
}
static void unset_raw(hi_state* s) {
    if (s->tty_was_raw) {
        tcsetattr(s->fd_stdin, TCSANOW, &s->tty_saved);
        s->tty_was_raw = 0;
    }
}

static int poll_stdin(hi_state* s) {
    int n = 0;
    unsigned char buf[64];
    int r;
    while ((r = (int)read(s->fd_stdin, buf, sizeof(buf))) > 0) {
        for (int i = 0; i < r; i++) {
            ev e = { EV_KEY, buf[i], 1 };
            apply_event(s, &e);
            /* immediate "release" — stdin doesn't give us key-up events */
            ev up = { EV_KEY, buf[i], 0 };
            apply_event(s, &up);
            n += 2;
        }
    }
    return n;
}
#endif /* __linux__ */

/* ─── evdev backend (Linux real input devices) ────────────────────── */

#ifdef HOST_INPUT_USE_EVDEV
#include <linux/input.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <dirent.h>

static int open_evdev_paths(hi_state* s) {
    s->n_fds_evdev = 0;
    if (s->cfg.evdev_paths && s->cfg.evdev_path_count > 0) {
        for (int i = 0; i < s->cfg.evdev_path_count && s->n_fds_evdev < 32; i++) {
            int fd = open(s->cfg.evdev_paths[i], O_RDONLY | O_NONBLOCK);
            if (fd >= 0) s->fds_evdev[s->n_fds_evdev++] = fd;
        }
    } else {
        char path[64];
        for (int i = 0; i < 32 && s->n_fds_evdev < 32; i++) {
            snprintf(path, sizeof(path), "/dev/input/event%d", i);
            int fd = open(path, O_RDONLY | O_NONBLOCK);
            if (fd >= 0) s->fds_evdev[s->n_fds_evdev++] = fd;
        }
    }
    return s->n_fds_evdev;
}

static void close_evdev(hi_state* s) {
    for (int i = 0; i < s->n_fds_evdev; i++) close(s->fds_evdev[i]);
    s->n_fds_evdev = 0;
}

static int poll_evdev(hi_state* s) {
    int n = 0;
    struct input_event ie;
    /* Per-state mouse position accumulators (REL_X / REL_Y deltas) */
    static int mouse_x = 0, mouse_y = 0;
    for (int i = 0; i < s->n_fds_evdev; i++) {
        ssize_t r;
        while ((r = read(s->fds_evdev[i], &ie, sizeof(ie))) == sizeof(ie)) {
            if (ie.type == EV_KEY) {
                /* ie.code is a Linux keycode; for our purposes treat as opaque
                 * (the input module just stores by code & 255). */
                ev e = { EV_KEY, ie.code & 0xFF, ie.value ? 1 : 0 };
                apply_event(s, &e);
                /* Mouse buttons (BTN_LEFT etc.) also generate clicks */
                if (ie.code == BTN_LEFT && ie.value) {
                    ev c = { EV_CLICK, mouse_x, mouse_y };
                    apply_event(s, &c);
                }
                n++;
            } else if (ie.type == EV_REL) {
                if (ie.code == REL_X) mouse_x += ie.value;
                if (ie.code == REL_Y) mouse_y += ie.value;
                ev e = { EV_MOUSE, mouse_x, mouse_y };
                apply_event(s, &e);
                n++;
            } else if (ie.type == EV_ABS) {
                if (ie.code == ABS_X) mouse_x = ie.value;
                if (ie.code == ABS_Y) mouse_y = ie.value;
                ev e = { EV_MOUSE, mouse_x, mouse_y };
                apply_event(s, &e);
                n++;
            }
            /* EV_SYN is intentionally ignored */
        }
    }
    return n;
}
#endif /* HOST_INPUT_USE_EVDEV */

/* ─── Public API ──────────────────────────────────────────────────── */

int host_input_register(const char* module_name,
                        const host_input_config* cfg) {
    if (!module_name || !cfg) return K_ERR_BAD_ARGS;
    if (find_state(module_name)) return K_ERR_DUPLICATE;

    hi_state* s = calloc(1, sizeof(hi_state));
    if (!s) return K_ERR_OOM;
    s->module_name = strdup(module_name);
    if (!s->module_name) { free(s); return K_ERR_OOM; }
    s->cfg = *cfg;
    s->fd_stdin = -1;

#ifdef __linux__
    if (s->cfg.backend == HOST_INPUT_BACKEND_STDIN) {
        if (set_raw(s) != 0) { free(s->module_name); free(s); return K_ERR_INTERNAL; }
    }
#endif
#ifdef HOST_INPUT_USE_EVDEV
    if (s->cfg.backend == HOST_INPUT_BACKEND_EVDEV) {
        if (open_evdev_paths(s) == 0) {
            /* No devices opened — could be permissions; not fatal, just
             * means poll() will return 0 every time. */
        }
    }
#endif

    /* If a module provides input_init, call it. */
    call_input(s, "input_init", NULL, 0);

    s->next = g_states;
    g_states = s;
    return K_OK;
}

int host_input_poll(const char* module_name) {
    hi_state* s = find_state(module_name);
    if (!s) return -1;
    int n = 0;
    switch (s->cfg.backend) {
        case HOST_INPUT_BACKEND_SCRIPTED: {
            ev e;
            while (q_pop(s, &e) == 0) { apply_event(s, &e); n++; }
            break;
        }
#ifdef __linux__
        case HOST_INPUT_BACKEND_STDIN:
            n = poll_stdin(s);
            break;
#endif
#ifdef HOST_INPUT_USE_EVDEV
        case HOST_INPUT_BACKEND_EVDEV:
            n = poll_evdev(s);
            break;
#endif
        case HOST_INPUT_BACKEND_NULL:
        default:
            break;
    }
    return n;
}

int host_input_inject_key(const char* mn, int code, int down) {
    hi_state* s = find_state(mn);
    if (!s) return -1;
    ev e = { EV_KEY, code, down };
    return q_push(s, &e);
}
int host_input_inject_mouse(const char* mn, int x, int y) {
    hi_state* s = find_state(mn);
    if (!s) return -1;
    ev e = { EV_MOUSE, x, y };
    return q_push(s, &e);
}
int host_input_inject_click(const char* mn, int x, int y) {
    hi_state* s = find_state(mn);
    if (!s) return -1;
    ev e = { EV_CLICK, x, y };
    return q_push(s, &e);
}
int host_input_inject_axis(const char* mn, int id, int val) {
    hi_state* s = find_state(mn);
    if (!s) return -1;
    ev e = { EV_AXIS, id, val };
    return q_push(s, &e);
}
int host_input_inject_btn(const char* mn, int id, int val) {
    hi_state* s = find_state(mn);
    if (!s) return -1;
    ev e = { EV_BTN, id, val };
    return q_push(s, &e);
}

void host_input_shutdown(const char* module_name) {
    if (!module_name) return;
    hi_state** pp = &g_states;
    while (*pp) {
        if (!strcmp((*pp)->module_name, module_name)) {
            hi_state* dead = *pp;
            *pp = dead->next;
#ifdef __linux__
            if (dead->cfg.backend == HOST_INPUT_BACKEND_STDIN) unset_raw(dead);
#endif
#ifdef HOST_INPUT_USE_EVDEV
            if (dead->cfg.backend == HOST_INPUT_BACKEND_EVDEV) close_evdev(dead);
#endif
            free(dead->module_name);
            free(dead);
            return;
        }
        pp = &(*pp)->next;
    }
}
