/* shell_host.h — shell integration scaffold. Glues kernel + NB toolchain
 * + all host driver modules into a runnable composition.
 *
 * This module is the first thing in the project that is NOT just a
 * library with a test suite — it's the main entry point of a runnable
 * host. It exposes:
 *
 *   shell_t*       shell_create(const shell_config*)
 *   int            shell_load_nb_source(shell_t*, name, nb_source)
 *   int            shell_load_nb_file  (shell_t*, name, path)
 *   int            shell_tick(shell_t*)     — one frame
 *   int            shell_run(shell_t*, int frames)  — frames loop, -1 = forever
 *   int            shell_call(shell_t*, mod, fn, args, n, out)
 *   void           shell_destroy(shell_t*)
 *
 * Apps register with the shell by being loaded as NB modules. An app
 * that exports a `tick` function will have it called once per frame.
 * An app that exports `init` will have it called once, at load time.
 *
 * The shell owns a kernel, a runtime, and the five driver modules:
 * log, draw, audio, input, persist, clipboard. It also owns the
 * trampolines that route host-extern calls from the interpreter back
 * into kernel_call.
 */
#ifndef SHELL_HOST_H
#define SHELL_HOST_H

#include "kernel.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct shell_t shell_t;

typedef struct {
    /* Canvas dimensions (passed to host_draw) */
    int   canvas_width;
    int   canvas_height;

    /* Frame pacing. 0 = as fast as possible (for tests); >0 = microseconds
     * to sleep between frames. Typical: 16000 (~60fps). */
    int   frame_interval_us;

    /* Which optional drivers to register. Default: all. */
    int   enable_draw;
    int   enable_audio;
    int   enable_input;
    int   enable_persist;
    int   enable_clipboard;

    /* For host_persist FILE backend. NULL means memory backend. */
    const char* persist_path;

    /* For host_persist BLOCK backend. If `persist_block_read` is set,
     * BLOCK backend is used (overriding the FILE/MEMORY default). */
    int (*persist_block_read) (void* ctx, uint64_t lba, uint32_t count, void* buf);
    int (*persist_block_write)(void* ctx, uint64_t lba, uint32_t count, const void* buf);
    void*    persist_block_ctx;
    uint64_t persist_block_start_lba;
    uint64_t persist_block_lba_count;

    /* For host_clipboard FILE backend. NULL means memory backend. */
    const char* clipboard_path;

    /* Log sink. 0 = stderr, 1 = stdout, 2 = silent. */
    int   log_sink;

    /* Non-blocking console byte read for key events (-1 if none). */
    int (*console_getc)(void);

    /* Load on demand (ramload): with park set, a module whose footer has
     * `park: 1` is parked once loaded (its program and memory freed, its
     * text, footer, blocks and functions kept) and built again on the
     * first call to it; at most park_awake such modules are awake at
     * once (the least recently used is parked for the next). 0: every
     * module stays loaded (the Pi, as before). */
    int   park;
    int   park_awake;

    /* The boot screen: before any module runs, the shell draws the
     * bootscreen module's picture (its footer says which and how) into
     * the canvas and puts the part it drew on the screen with
     * screen_put (the same call the port's frames use: the canvas
     * pointer and its width in pixels); sleep_ms paces the fade out.
     * Both NULL: no boot screen (tests, a port without a screen). */
    void (*screen_put)(int x0, int y0, int x1, int y1, const uint8_t* rgba, int stride_px);
    void (*sleep_ms)(int ms);
} shell_config;

/* Create a shell with all requested drivers wired up. Returns NULL on
 * error. A zero-init shell_config gets sensible defaults. */
shell_t* shell_create(const shell_config* cfg);

/* Load an NB module from in-memory source. `name` is the kernel
 * module name; must not already be taken. Returns 0 on success. The
 * module's init function runs on the next shell_init_modules call. */
int shell_load_nb_source(shell_t* sh, const char* name, const char* nb_src);

/* The kernel this shell owns. */
kernel_t* shell_kernel(shell_t* sh);

/* Run the init function of every module not yet initialised. */
int shell_init_modules(shell_t* sh);

/* Load a module from NB or Opcode source text, replacing any module of
 * the same name, and initialise it. */
int shell_load_source(shell_t* sh, const char* src, char* name_out, size_t name_max);

/* Saving. A module is saved into its own .nb file in the card's module
 * folder (code, data blocks and Cas10 footer). shell_use_card hands over
 * the mounted FAT volume (a fat_fs*) and loads every module file on it;
 * it returns how many were loaded. */
int shell_use_card(shell_t* sh, void* fat_volume);
int shell_rescan_card(shell_t* sh);
/* More volumes than the card in use (the watch: its flash and its TF
 * card): a mounted fat_fs* and its name; the card in use is volume 0
 * (naming it: pass the same fat_fs*). Modules reach volume N as the
 * folder "N:DIR" (host_card_list, host_card_read). The volume's index. */
int shell_add_volume(shell_t* sh, void* fat_volume, const char* name);
/* What the port found when it looked for its card at boot, in words
 * for the person (host_card_status; the SD inspector and sysinfo show
 * it). */
void shell_card_status(shell_t* sh, const char* text);
/* A port that counts its memory gives it here, in KB (which 0: free in
 * all, 1: the largest free block): a module file that would not fit is
 * then left on the card and said (host_load_failed). Weak: -1, not
 * counted (the Pi). */
int shell_mem_room_kb(int which);
/* The device's own modules, loaded first from a card that holds more
 * (the watch: the names of the modules in its flash volume's MODULES).
 * Call before shell_use_card. Returns how many names. */
int shell_first_from(shell_t* sh, void* fat_volume);
/* How many card files did not become modules (host_load_failed). */
int shell_not_loaded_count(void);
/* Line i of it, "NAME (FILE): why"; -1 past the last. */
int shell_not_loaded_line(int i, char* out, int max);
/* The first thing the boot's update merge could not do, 0 if none. */
int shell_update_note(char* out, int max);
/* A module's file in MODULES and the card's counts, in words. */
int shell_card_note(shell_t* sh, const char* name, char* out, int max);
/* Call the functions registered with host_on_change if something changed. */
void shell_change_run(shell_t* sh);
/* The user did something (key, click, pointer moved): the host_on_change
 * functions run (at most once a second while it goes on). */
void shell_note_input(void);
/* ms until those may run again after user activity; -1 nothing waiting */
int shell_change_wait(shell_t* sh);
int shell_cas10_pending(shell_t* sh);
int shell_cas10_flush(shell_t* sh);

/* Unload an NB module. */
int shell_unload(shell_t* sh, const char* name);

/* Load an NB module from a file on disk. */
int shell_load_nb_file(shell_t* sh, const char* name, const char* path);

/* Call any function in any loaded module (including drivers). Returns
 * kernel_call result. If fn returns void, pass NULL for out. */
int shell_call(shell_t* sh, const char* mod, const char* fn,
               const wasm_val* args, int n_args, wasm_val* out);

/* Run one tick: poll input, call tick() on every loaded app that has
 * one, clear per-frame input state. Returns number of apps ticked. */
int shell_tick(shell_t* sh);

/* Run the frame loop. If frames < 0, runs forever (until a signal in
 * the main binary); otherwise runs exactly that many frames. Sleeps
 * cfg.frame_interval_us between frames. Returns the number of frames
 * actually run. */
int shell_run(shell_t* sh, int frames);

/* Access to the canvas framebuffer. Returns NULL if draw disabled. */
const uint8_t* shell_framebuffer(shell_t* sh);
int            shell_framebuffer_width (shell_t* sh);
int            shell_framebuffer_height(shell_t* sh);

/* Snapshot the current framebuffer to a PPM file. 0 on success. */
int shell_save_screenshot(shell_t* sh, const char* path);

/* Call fn(dst, max) in whichever module provides it (found through the
 * kernel by the function's name): the function writes up to max bytes
 * of text at dst in its own memory and returns how many; they are copied
 * into buf (NUL-terminated). Returns that number, or -1 if no one module
 * provides fn or the call failed. */
int shell_call_text(shell_t* sh, const char* fn, char* buf, int max);

/* Inject input events (scripted backend — for tests). */
int shell_inject_key  (shell_t* sh, int code, int down);
int shell_inject_mouse(shell_t* sh, int x, int y);
int shell_inject_click(shell_t* sh, int x, int y);

void shell_destroy(shell_t* sh);

#ifdef __cplusplus
}
#endif
#endif
