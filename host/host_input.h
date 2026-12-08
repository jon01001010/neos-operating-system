/* host_input.h — input pump that drives the NB `input` module.
 *
 * The live host's `input` module is itself NB code (shipped here as
 * modules/genesis/genesis_input.nb). It stores keyboard/mouse/gamepad/touch
 * state in its own linear memory and exposes query functions:
 *
 *   key_down(code) -> i32       mouse_x()  -> i32     mouse_y()  -> i32
 *   clicked() -> i32            click_x() -> i32      click_y() -> i32
 *   gamepad_axis(id) -> i32     gamepad_btn(id) -> i32
 *   touch_count() -> i32        touch_x(idx) -> i32   touch_y(idx) -> i32
 *
 * It also exposes mutation functions that the host calls to feed events:
 *
 *   input_set_key(code, val)         input_set_mouse(x, y)
 *   input_set_click(x, y)            input_clear_click()
 *   input_set_axis(id, val)          input_set_btn(id, val)
 *   input_set_touch_count(n)         input_set_touch(idx, id, x, y)
 *
 * This C module is the host-side pump. It picks up events from a
 * configured source and calls the `input` module's mutation functions
 * via the kernel. It does NOT register any native functions of its
 * own — it's purely a producer.
 *
 * Backends:
 *
 *   HOST_INPUT_BACKEND_SCRIPTED (default for tests)
 *     A queue. Caller pushes events via host_input_inject_*; the next
 *     poll drains them into the NB module. Deterministic, no OS deps.
 *
 *   HOST_INPUT_BACKEND_STDIN
 *     Raw-mode stdin: each keystroke becomes a key_down=1 / key_up=0
 *     event for the corresponding ASCII keycode. Mouse not supported.
 *
 *   HOST_INPUT_BACKEND_EVDEV (Linux only, if HOST_INPUT_USE_EVDEV defined)
 *     Reads /dev/input/event* directly. Gives real keyboard, mouse, and
 *     touch events from the kernel. The QEMU integration test exercises
 *     this path: a tiny Linux VM with a real kernel runs our host, and
 *     QEMU monitor commands generate the input events.
 *
 *   HOST_INPUT_BACKEND_NULL
 *     Drops everything.
 */
#ifndef HOST_INPUT_H
#define HOST_INPUT_H

#include "kernel.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    HOST_INPUT_BACKEND_SCRIPTED = 0,  /* default */
    HOST_INPUT_BACKEND_STDIN    = 1,
    HOST_INPUT_BACKEND_EVDEV    = 2,
    HOST_INPUT_BACKEND_NULL     = 3,
} host_input_backend;

typedef struct {
    host_input_backend backend;

    /* The kernel handle. Required — events are pushed via kernel_call. */
    kernel_t*   kernel;

    /* For evdev backend: optional list of /dev/input/event* paths.
     * If NULL, the backend probes /dev/input/event0..event31. */
    const char* const* evdev_paths;
    int                evdev_path_count;
} host_input_config;

int  host_input_backend_available(host_input_backend b);
const char* host_input_backend_name(host_input_backend b);

/* Bring the input pump up. Does NOT register native functions; it does
 * call input_init on the NB module if the module is READY at register
 * time (which it should be if the caller already loaded the input NB
 * module and marked it ready). */
int  host_input_register(const char* module_name,
                         const host_input_config* cfg);

/* Drain pending events into the NB input module. Call this once per
 * frame from the host. For the SCRIPTED backend, pulls from the queue.
 * For STDIN/EVDEV, polls the file descriptors. Returns the number of
 * events pumped. */
int  host_input_poll(const char* module_name);

/* For SCRIPTED backend: inject events to be pumped on next poll.
 * Returns 0 on success, non-zero if queue full. */
int  host_input_inject_key  (const char* module_name, int code, int down);
int  host_input_inject_mouse(const char* module_name, int x, int y);
int  host_input_inject_click(const char* module_name, int x, int y);
int  host_input_inject_axis (const char* module_name, int id, int val);
int  host_input_inject_btn  (const char* module_name, int id, int val);

void host_input_shutdown(const char* module_name);

/* Events are pushed by function name (input_set_key, input_set_mouse,
 * input_set_click, input_set_axis, input_set_btn, and input_init once)
 * to whichever module provides them, found through the kernel. */

#ifdef __cplusplus
}
#endif
#endif
