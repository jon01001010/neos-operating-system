/* host_time.c — host_time_ms: reads the ARM Generic Timer.
 *
 * On AArch64, every CPU has a 64-bit virtual counter (CNTVCT_EL0) ticking
 * at a frequency reported in CNTFRQ_EL0 (typically 19.2 MHz on Pi 3/4,
 * 62.5 MHz on QEMU's raspi3b emulation). We compute milliseconds-since-
 * boot as (cntvct * 1000) / cntfrq.
 *
 * The result is i32 — wraps at INT32_MAX ms ≈ 24.8 days, which is fine
 * for the use cases (clock, animation phase, timing). Callers wanting
 * 64-bit time can ask for an extra hi32 primitive later.
 */

#include "host_time.h"
#include "kernel.h"
#include <stdint.h>

#if defined(__aarch64__)
static inline uint64_t read_cntvct(void) {
    uint64_t v;
    __asm__ volatile ("mrs %0, cntvct_el0" : "=r"(v));
    return v;
}

static inline uint64_t read_cntfrq(void) {
    uint64_t f;
    __asm__ volatile ("mrs %0, cntfrq_el0" : "=r"(f));
    return f;
}
#else
/* Other chips (the ESP32-S3 watch): the port gives microseconds since
 * boot (ports/esp32s3-watch/neos). */
uint64_t neos_port_time_us(void);
static inline uint64_t read_cntvct(void) { return neos_port_time_us(); }
static inline uint64_t read_cntfrq(void) { return 1000000; }
#endif

/* Public C helper — returns ms since boot as i32, wrapping at ~24.8 days.
 * Same value the host_time_ms NB extern returns. Useful for native code
 * that needs to timestamp events (e.g. host_persist's activity ring). */
int32_t host_time_now_ms(void) {
    uint64_t cnt = read_cntvct();
    uint64_t frq = read_cntfrq();
    if (frq == 0) return 0;
    uint64_t ms = (cnt * 1000ULL) / frq;
    return (int32_t)(ms & 0x7FFFFFFFULL);
}

/* host_time_ms() -> i32 — milliseconds since boot (wraps at ~24.8 days) */
static int ht_time_ms(void* user, const wasm_val* args, int n_args,
                      wasm_val* result) {
    (void)user; (void)args; (void)n_args;
    if (result) {
        result->t = WT_I32;
        result->v.i32 = host_time_now_ms();
    }
    return K_OK;
}

/* host_input_stat(which) -> i32 — what the keyboard paths are doing:
 *   0 USB state (0 keyboard found, -1 no USB, -2 looking, -99 not started)
 *   1 USB reports read   2 USB report errors   3 USB keys delivered
 *   4 serial bytes read  5 serial bytes dropped as line noise
 *   6 USB mouse state (as 0)  7 USB mouse reports read
 *   8 USB mouse report errors  9 USB transfers timed out
 *   10 USB hard failures (no answer, stall, babble)  11 USB NAKs (idle)
 *   12 USB channels taken back  13 USB restarts by the recovery
 *   14 the last USB error (0 none)
 *   15 the firmware's power flags (bit 0 under-voltage now, bit 16 seen
 *      since boot; -1 no answer)
 *   16-19 USB hard failures by bit: no answer, stall, babble, data toggle */
int host_input_stats[20] = { -99, 0, 0, 0, 0, 0, -99, 0 };
/* Set by the boot code: brings the entry asked for up to date, on the
 * call (the firmware's power flags are read only when someone asks). */
void (*host_input_stat_refresh)(int which);
static int ht_input_stat(void* user, const wasm_val* args, int n_args,
                         wasm_val* result) {
    (void)user;
    int i = (n_args == 1) ? args[0].v.i32 : -1;
    if (host_input_stat_refresh && i >= 0 && i < 20) host_input_stat_refresh(i);
    if (result) {
        result->t = WT_I32;
        result->v.i32 = (i >= 0 && i < 20) ? host_input_stats[i] : 0;
    }
    return K_OK;
}

/* Pointer (mouse). The boot code fills these in from the USB mouse.
 *   host_pointer(which) -> i32    0 x, 1 y, 2 buttons held, 3 present,
 *                                 4 where the last pointer input came
 *                                   from: 0 none yet, 1 a mouse, 2 touch
 *                                   (the pointer module hides the
 *                                   pointer on touch: pointer_shape)
 *   host_pointer_event() -> i32   next queued event, 0 if none:
 *       (type << 24) | (y << 12) | x
 *       type 1 left press, 2 left release, 3 right press,
 *            4 wheel up, 5 wheel down */
int host_pointer_state[5];
static int g_pev[32], g_pev_head, g_pev_n;
void host_pointer_push(int type, int x, int y) {
    if (g_pev_n >= 32) return;
    g_pev[(g_pev_head + g_pev_n++) % 32] = (type << 24) | ((y & 0xFFF) << 12) | (x & 0xFFF);
}
int host_pointer_pending(void) { return g_pev_n; }
static int ht_pointer(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)user;
    int i = (n_args == 1) ? args[0].v.i32 : -1;
    if (result) { result->t = WT_I32; result->v.i32 = (i >= 0 && i < 5) ? host_pointer_state[i] : 0; }
    return K_OK;
}
static int ht_pointer_event(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)user; (void)args; (void)n_args;
    int v = 0;
    if (g_pev_n > 0) { v = g_pev[g_pev_head]; g_pev_head = (g_pev_head + 1) % 32; g_pev_n--; }
    if (result) { result->t = WT_I32; result->v.i32 = v; }
    return K_OK;
}

/* host_key_held(code) -> i32 — is a key held down right now?
 * code is the common web key code: 37-40 arrows (left, up, right, down),
 * 65-90 letters, 48-57 digits, 13 Enter, 27 Esc, 32 space, 9 Tab,
 * 8 Backspace, 16 Shift, 17 Ctrl, 18 Alt, 112-123 F1-F12.
 * 1 held, 0 not held, -1 when no keyboard reports held keys (the serial
 * line only sends presses). The boot code fills host_keys_held from the
 * USB keyboard's reports. */
unsigned char host_keys_held[256];
int host_keys_known;
static int ht_key_held(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)user;
    int c = (n_args == 1) ? args[0].v.i32 : -1;
    int v = !host_keys_known ? -1 : (c >= 0 && c < 256 && host_keys_held[c]) ? 1 : 0;
    if (result) { result->t = WT_I32; result->v.i32 = v; }
    return K_OK;
}

/* host_screen_stat(which) -> i32 — what the display was set to, as
 * filled in by the boot code:
 *   0,1 size asked for   2,3 physical (sent to the screen)
 *   4,5 virtual (framebuffer)   6 bytes per row   7 rows the buffer holds
 *   8,9 the screen's own size from its EDID (0 if none) */
int host_screen_info[10];
static int ht_screen_stat(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)user;
    int i = (n_args == 1) ? args[0].v.i32 : -1;
    if (result) { result->t = WT_I32; result->v.i32 = (i >= 0 && i < 10) ? host_screen_info[i] : 0; }
    return K_OK;
}

int host_time_register(kernel_t* k, const char* module_name) {
    if (!k || !module_name) return K_ERR_BAD_ARGS;
    int rc = kernel_register_module(k, module_name, MODULE_DRIVER_INPROC, NULL);
    if (rc != K_OK) return rc;

    rc = kernel_register_function(k, module_name, "host_time_ms",
                                  NULL, 0, WT_I32, ht_time_ms, 0, NULL);
    if (rc != K_OK) goto fail;
    wasm_type one_i32 = WT_I32;
    rc = kernel_register_function(k, module_name, "host_input_stat",
                                  &one_i32, 1, WT_I32, ht_input_stat, 0, NULL);
    if (rc != K_OK) goto fail;
    rc = kernel_register_function(k, module_name, "host_screen_stat",
                                  &one_i32, 1, WT_I32, ht_screen_stat, 0, NULL);
    if (rc != K_OK) goto fail;
    rc = kernel_register_function(k, module_name, "host_key_held",
                                  &one_i32, 1, WT_I32, ht_key_held, 0, NULL);
    if (rc != K_OK) goto fail;
    rc = kernel_register_function(k, module_name, "host_pointer",
                                  &one_i32, 1, WT_I32, ht_pointer, 0, NULL);
    if (rc != K_OK) goto fail;
    rc = kernel_register_function(k, module_name, "host_pointer_event",
                                  NULL, 0, WT_I32, ht_pointer_event, 0, NULL);
    if (rc != K_OK) goto fail;

    rc = kernel_mark_ready(k, module_name);
    if (rc != K_OK) goto fail;
    return K_OK;

fail:
    kernel_unregister_module(k, module_name);
    return rc;
}

void host_time_shutdown(kernel_t* k, const char* module_name) {
    if (!k || !module_name) return;
    kernel_unregister_module(k, module_name);
}
