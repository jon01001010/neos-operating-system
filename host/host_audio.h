/* host_audio.h — native host-function module for audio.
 *
 * Three functions matching the live host's extPC table:
 *
 *   host_audio_beep(freq, dur)        — square wave, freq Hz, dur ms
 *   host_audio_tone(freq, dur, wave)  — wave: 0=sine 1=square 2=saw 3=tri
 *   host_audio_stop()                 — silence, free playback context
 *
 * Backends:
 *
 *   HOST_AUDIO_BACKEND_BUFFER (default, always available)
 *     Renders requested tones into an int16 mono PCM buffer at the
 *     configured sample rate (default 22050 Hz). Useful for tests
 *     (assert peak frequency), for offline rendering to WAV files,
 *     and as the source signal for a forwarding backend like SDL.
 *
 *   HOST_AUDIO_BACKEND_NULL
 *     Drops every call.
 *
 *   HOST_AUDIO_BACKEND_SDL (compile with -DHOST_AUDIO_USE_SDL)
 *     Plays through SDL2 audio. Reserved seam; not implemented in
 *     this baseline.
 *
 * The synthesis backend is straight oscillator math: each call appends
 * `dur * sample_rate / 1000` samples to the buffer at the requested
 * frequency. No mixing of overlapping tones — successive calls extend
 * the buffer linearly. host_audio_stop resets the write position.
 */
#ifndef HOST_AUDIO_H
#define HOST_AUDIO_H

#include "kernel.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    HOST_AUDIO_BACKEND_BUFFER = 0,  /* default */
    HOST_AUDIO_BACKEND_NULL   = 1,
    HOST_AUDIO_BACKEND_SDL    = 2,  /* needs -DHOST_AUDIO_USE_SDL */
} host_audio_backend;

typedef struct {
    host_audio_backend backend;
    int                sample_rate;     /* default 22050 */
    int                buffer_capacity; /* default sample_rate*10 = 10s */
    /* Optional: caller-provided sample buffer. If NULL and backend is
     * BUFFER, we allocate buffer_capacity int16 samples. */
    int16_t*           samples;

    /* SDL backend reserved opaque (handle to playback device). */
    void*              sdl_device;
} host_audio_config;

int  host_audio_backend_available(host_audio_backend b);
const char* host_audio_backend_name(host_audio_backend b);

/* Register host_audio functions with a kernel under module_name
 * (typically "host_audio"). Registers MODULE_DRIVER_INPROC and marks
 * READY. */
int  host_audio_register(kernel_t* k, const char* module_name,
                         const host_audio_config* cfg);

int  host_audio_reconfigure(const char* module_name,
                            const host_audio_config* cfg);

void host_audio_shutdown(kernel_t* k, const char* module_name);

/* Direct sample-buffer access for the synthesis backend. */
const int16_t* host_audio_samples (const char* module_name);
int            host_audio_position(const char* module_name);  /* sample index */
int            host_audio_rate    (const char* module_name);  /* Hz */

/* Save the buffer (samples 0..position-1) as a 16-bit mono WAV file.
 * Returns 0 on success. Useful for ear-checking and for wav-diff testing. */
int  host_audio_save_wav(const char* module_name, const char* path);

#ifdef __cplusplus
}
#endif
#endif
