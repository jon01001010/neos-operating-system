/* The restart note: why the watch last restarted, said after it is up.
 *
 * A crash (a fault, abort, a watchdog) goes through ESP-IDF's panic
 * handler, which this file wraps (-Wl,--wrap=esp_panic_handler): before
 * the handler prints and restarts, the note is written into RTC memory
 * that a restart keeps:
 *   - the chip's words for it (reason, e.g. "LoadProhibited"),
 *   - the NEos calls in progress (kernel_call_path: "core 0:
 *     desktop.desktop_pump > agentdo.agent_run > host_x.host_y"),
 *   - the code addresses (pc and up to 12 return addresses; decoded with
 *     the build's symbol map: dist/watch/neos-watch.sym, tools in
 *     FLASH.txt).
 * At the next boot the note, or the restart's reason when it was no
 * crash (power, brownout, watchdog...), is kept in NVS (survives power
 * off) and said on serial as "[restart] ...". Modules read it with
 * host_restart_note(out, max) (module host_port): sysinfo's "restart"
 * row, agentdo's `restart` line. Reads only after boot; nothing runs
 * until a crash. */
#include <stdio.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_debug_helpers.h"
#include "esp_cpu.h"
#include "esp_cpu_utils.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_private/panic_internal.h"
#include "xtensa_context.h"
#include "kernel.h"
#include "nb_runtime.h"

#define NOTE_MAGIC 0x4E454F53u          /* "NEOS" */
#define NOTE_PCS   12

typedef struct {
    uint32_t magic;
    uint32_t n_pc;
    uint32_t pc[NOTE_PCS];
    char     reason[64];
    char     path[400];
} crash_note;

static RTC_NOINIT_ATTR crash_note s_crash;
static char s_note[640];                /* what host_restart_note gives */

void __real_esp_panic_handler(panic_info_t *info);

void __wrap_esp_panic_handler(panic_info_t *info)
{
    crash_note *c = &s_crash;
    c->magic = 0;
    c->n_pc = 0;
    snprintf(c->reason, sizeof c->reason, "%s%s%s",
             info->reason ? info->reason : "crash",
             info->description ? ": " : "", info->description ? info->description : "");
    kernel_call_path(c->path, sizeof c->path);
    if (info->frame) {
        const XtExcFrame *f = info->frame;
        esp_backtrace_frame_t fr = {
            .pc = (uint32_t)f->pc, .sp = (uint32_t)f->a1, .next_pc = (uint32_t)f->a0,
            .exc_frame = (void *)f,
        };
        c->pc[c->n_pc++] = esp_cpu_process_stack_pc(fr.pc);
        while (c->n_pc < NOTE_PCS && fr.next_pc && esp_backtrace_get_next_frame(&fr))
            c->pc[c->n_pc++] = esp_cpu_process_stack_pc(fr.pc);
    }
    c->magic = NOTE_MAGIC;
    __real_esp_panic_handler(info);
}

static const char *reset_words(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON:   return "power on";
    case ESP_RST_EXT:       return "the reset pin";
    case ESP_RST_SW:        return "restarted by software";
    case ESP_RST_PANIC:     return "a crash";
    case ESP_RST_INT_WDT:   return "the interrupt watchdog (stuck with interrupts off)";
    case ESP_RST_TASK_WDT:  return "the task watchdog (a task did not let go)";
    case ESP_RST_WDT:       return "a watchdog";
    case ESP_RST_DEEPSLEEP: return "waking from deep sleep";
    case ESP_RST_BROWNOUT:  return "low power (brownout)";
    case ESP_RST_SDIO:      return "SDIO";
    case ESP_RST_USB:       return "USB";
    case ESP_RST_JTAG:      return "JTAG";
    default:                return "unknown";
    }
}

/* At boot, before the modules: make the note, keep it in NVS. A plain
 * power on keeps the last note (that is when you read it). */
void port_crash_boot(void)
{
    esp_reset_reason_t r = esp_reset_reason();
    int crash = s_crash.magic == NOTE_MAGIC;
    s_crash.magic = 0;
    nvs_handle_t h;
    int fresh = 0;

    if (crash) {
        int n = snprintf(s_note, sizeof s_note, "%s (%s). NEos was running: %s. pc",
                         reset_words(r), s_crash.reason,
                         s_crash.path[0] ? s_crash.path : "no module call");
        for (uint32_t i = 0; i < s_crash.n_pc && i < NOTE_PCS && n < (int)sizeof s_note - 12; i++)
            n += snprintf(s_note + n, sizeof s_note - (size_t)n, " %08lx", (unsigned long)s_crash.pc[i]);
        fresh = 1;
    } else if (r != ESP_RST_POWERON && r != ESP_RST_SW && r != ESP_RST_DEEPSLEEP) {
        snprintf(s_note, sizeof s_note, "%s", reset_words(r));
        fresh = 1;
    }

    nvs_flash_init();                       /* again later by wifi: no harm */
    if (nvs_open("neos", NVS_READWRITE, &h) != ESP_OK) {
        if (!fresh) snprintf(s_note, sizeof s_note, "%s", reset_words(r));
    } else {
        if (fresh) {
            nvs_set_str(h, "restart", s_note);
            nvs_commit(h);
        } else {
            size_t len = sizeof s_note;
            if (nvs_get_str(h, "restart", s_note, &len) != ESP_OK)
                snprintf(s_note, sizeof s_note, "none noted (this start: %s)", reset_words(r));
        }
        nvs_close(h);
    }
    printf("[restart] %s\n", s_note);
}

#define g_rt (*(nb_runtime **)kernel_ctx_slot())

/* host_restart_note(out, max) -> length: the note in words, "" never */
static int hr_note(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u;
    int32_t len = -1;
#ifdef NEOS_CRASH_TEST
    /* a test build only (idf.py -D NEOS_CRASH_TEST=1): the first ask
     * crashes, so the next boot's note can be checked */
    if (!s_note[0] || !strstr(s_note, "crash")) *(volatile int *)0 = 1;
#endif
    if (n == 2 && a[1].v.i32 > 0 && g_rt) {
        char t[sizeof s_note];
        len = (int32_t)strlen(s_note);
        if (len > a[1].v.i32 - 1) len = a[1].v.i32 - 1;
        memcpy(t, s_note, (size_t)len);
        t[len] = 0;
        if (nb_runtime_mem_write(g_rt, (uint32_t)a[0].v.i32, (const uint8_t *)t, (size_t)len + 1) != 0) len = -1;
    }
    if (r) { r->t = WT_I32; r->v.i32 = len; }
    return K_OK;
}

int port_crash_register(kernel_t *k)
{
    static const wasm_type p2[2] = { WT_I32, WT_I32 };
    return kernel_register_function(k, "host_port", "host_restart_note", p2, 2, WT_I32,
                                     hr_note, 0, NULL);
}
