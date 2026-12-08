/* host_audio.c — oscillator synthesis + driver registration. */

#include "host_audio.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ─── State ────────────────────────────────────────────────────────── */

typedef struct ha_state {
    char*             module_name;
    host_audio_config cfg;
    int               owns_buffer;
    int               position;       /* current write position in samples */
    /* Continuous-phase tracking so successive tones don't pop. */
    double            phase;          /* radians, kept in [0, 2π) */
    struct ha_state*  next;
} ha_state;

static ha_state* g_states = NULL;

static ha_state* find_state(const char* nm) {
    if (!nm) return NULL;
    for (ha_state* s = g_states; s; s = s->next)
        if (!strcmp(s->module_name, nm)) return s;
    return NULL;
}

/* ─── Backend availability ────────────────────────────────────────── */

int host_audio_backend_available(host_audio_backend b) {
    switch (b) {
        case HOST_AUDIO_BACKEND_BUFFER: return 1;
        case HOST_AUDIO_BACKEND_NULL:   return 1;
#ifdef HOST_AUDIO_USE_SDL
        case HOST_AUDIO_BACKEND_SDL:    return 1;
#else
        case HOST_AUDIO_BACKEND_SDL:    return 0;
#endif
        default: return 0;
    }
}
const char* host_audio_backend_name(host_audio_backend b) {
    switch (b) {
        case HOST_AUDIO_BACKEND_BUFFER: return "buffer";
        case HOST_AUDIO_BACKEND_NULL:   return "null";
        case HOST_AUDIO_BACKEND_SDL:    return "sdl";
        default: return "unknown";
    }
}

/* ─── Synthesis ───────────────────────────────────────────────────── */

/* Render one tone of `n_samples` samples at `freq` Hz, waveform `wave`,
 * appending to s->cfg.samples[s->position..]. Updates s->phase to keep
 * continuity between tones. Clips to buffer capacity. */
static void synth_tone(ha_state* s, int freq, int n_samples, int wave) {
    if (s->cfg.backend != HOST_AUDIO_BACKEND_BUFFER) return;
    if (!s->cfg.samples) return;
    if (freq <= 0) freq = 440;
    if (n_samples <= 0) return;

    int cap_remaining = s->cfg.buffer_capacity - s->position;
    if (cap_remaining <= 0) return;
    if (n_samples > cap_remaining) n_samples = cap_remaining;

    double sample_rate = (double)s->cfg.sample_rate;
    double phase_inc = 2.0 * M_PI * (double)freq / sample_rate;
    double amp = 0.15 * 32767.0;  /* match the live host's gain of 0.15 */
    double phase = s->phase;

    int16_t* out = s->cfg.samples + s->position;

    for (int i = 0; i < n_samples; i++) {
        double v = 0.0;
        switch (wave) {
            case 0: /* sine */
                v = sin(phase);
                break;
            case 1: /* square */
                v = (sin(phase) >= 0.0) ? 1.0 : -1.0;
                break;
            case 2: /* sawtooth — phase 0..2π → -1..+1 */
                v = (phase / M_PI) - 1.0;
                break;
            case 3: { /* triangle */
                double t = phase / (2.0 * M_PI);   /* 0..1 */
                v = 4.0 * fabs(t - 0.5) - 1.0;
                break;
            }
            default:
                v = sin(phase);
                break;
        }
        /* Simple linear envelope: ramp down over the last 5% of samples
         * to avoid click at note end. Matches the JS host's
         * exponentialRampToValueAtTime approximately. */
        double env = 1.0;
        int tail = n_samples / 20;
        if (tail > 0 && i >= n_samples - tail) {
            env = (double)(n_samples - i) / (double)tail;
        }
        int32_t sample = (int32_t)(v * amp * env);
        if (sample >  32767) sample =  32767;
        if (sample < -32768) sample = -32768;
        out[i] = (int16_t)sample;

        phase += phase_inc;
        if (phase >= 2.0 * M_PI) phase -= 2.0 * M_PI;
    }

    s->position += n_samples;
    s->phase = phase;
}

/* ─── Native function adapters ────────────────────────────────────── */

#define A(i) args[i].v.i32

static int a_beep(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    ha_state* s = (ha_state*)user;
    if (s->cfg.backend == HOST_AUDIO_BACKEND_NULL) return K_OK;
    if (n_args != 2) return K_ERR_BAD_ARGS;
    int freq = A(0);
    int dur_ms = A(1);
    if (freq <= 0)   freq = 440;
    if (dur_ms <= 0) dur_ms = 200;
    int n = (int)((int64_t)dur_ms * s->cfg.sample_rate / 1000);
    synth_tone(s, freq, n, 1);  /* beep is always square */
    return K_OK;
}

static int a_tone(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    ha_state* s = (ha_state*)user;
    if (s->cfg.backend == HOST_AUDIO_BACKEND_NULL) return K_OK;
    if (n_args != 3) return K_ERR_BAD_ARGS;
    int freq = A(0);
    int dur_ms = A(1);
    int wave = A(2);
    if (freq <= 0)   freq = 440;
    if (dur_ms <= 0) dur_ms = 200;
    /* Match JS host's wave%4 with proper modulo for negatives */
    wave = ((wave % 4) + 4) % 4;
    int n = (int)((int64_t)dur_ms * s->cfg.sample_rate / 1000);
    synth_tone(s, freq, n, wave);
    return K_OK;
}

static int a_stop(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result; (void)args;
    if (n_args != 0) return K_ERR_BAD_ARGS;
    ha_state* s = (ha_state*)user;
    /* Reset write position; preserve already-rendered samples in case the
     * caller wants to inspect them. Phase resets to silence on resume. */
    s->position = 0;
    s->phase = 0.0;
    return K_OK;
}

#undef A

/* ─── Registration ────────────────────────────────────────────────── */

int host_audio_register(kernel_t* k, const char* module_name,
                        const host_audio_config* cfg) {
    if (!k || !module_name || !cfg) return K_ERR_BAD_ARGS;
    if (find_state(module_name)) return K_ERR_DUPLICATE;

    ha_state* s = calloc(1, sizeof(ha_state));
    if (!s) return K_ERR_OOM;
    s->module_name = strdup(module_name);
    if (!s->module_name) { free(s); return K_ERR_OOM; }
    s->cfg = *cfg;
    if (s->cfg.sample_rate <= 0)     s->cfg.sample_rate = 22050;
    if (s->cfg.buffer_capacity <= 0) s->cfg.buffer_capacity = s->cfg.sample_rate * 10;

    if (s->cfg.backend == HOST_AUDIO_BACKEND_BUFFER && !s->cfg.samples) {
        s->cfg.samples = calloc(s->cfg.buffer_capacity, sizeof(int16_t));
        if (!s->cfg.samples) {
            free(s->module_name); free(s);
            return K_ERR_OOM;
        }
        s->owns_buffer = 1;
    }

    int rc = kernel_register_module(k, module_name, MODULE_DRIVER_INPROC, NULL);
    if (rc != K_OK) goto fail_state;

    wasm_type p2[2] = { WT_I32, WT_I32 };
    wasm_type p3[3] = { WT_I32, WT_I32, WT_I32 };

    rc = kernel_register_function(k, module_name, "host_audio_beep",
                                  p2, 2, WT_VOID, a_beep, 0, s);
    if (rc != K_OK) goto fail_kernel;
    rc = kernel_register_function(k, module_name, "host_audio_tone",
                                  p3, 3, WT_VOID, a_tone, 0, s);
    if (rc != K_OK) goto fail_kernel;
    rc = kernel_register_function(k, module_name, "host_audio_stop",
                                  NULL, 0, WT_VOID, a_stop, 0, s);
    if (rc != K_OK) goto fail_kernel;

    rc = kernel_mark_ready(k, module_name);
    if (rc != K_OK) goto fail_kernel;

    s->next = g_states;
    g_states = s;
    return K_OK;

fail_kernel:
    kernel_unregister_module(k, module_name);
fail_state:
    if (s->owns_buffer) free(s->cfg.samples);
    free(s->module_name);
    free(s);
    return rc;
}

int host_audio_reconfigure(const char* module_name,
                           const host_audio_config* cfg) {
    if (!module_name || !cfg) return K_ERR_BAD_ARGS;
    ha_state* s = find_state(module_name);
    if (!s) return K_ERR_NO_SUCH_MODULE;
    if (s->owns_buffer) { free(s->cfg.samples); s->owns_buffer = 0; }
    s->cfg = *cfg;
    s->position = 0; s->phase = 0.0;
    if (s->cfg.sample_rate <= 0)     s->cfg.sample_rate = 22050;
    if (s->cfg.buffer_capacity <= 0) s->cfg.buffer_capacity = s->cfg.sample_rate * 10;
    if (s->cfg.backend == HOST_AUDIO_BACKEND_BUFFER && !s->cfg.samples) {
        s->cfg.samples = calloc(s->cfg.buffer_capacity, sizeof(int16_t));
        if (!s->cfg.samples) return K_ERR_OOM;
        s->owns_buffer = 1;
    }
    return K_OK;
}

void host_audio_shutdown(kernel_t* k, const char* module_name) {
    if (!module_name) return;
    ha_state** pp = &g_states;
    while (*pp) {
        if (!strcmp((*pp)->module_name, module_name)) {
            ha_state* dead = *pp;
            *pp = dead->next;
            if (k) kernel_unregister_module(k, module_name);
            if (dead->owns_buffer) free(dead->cfg.samples);
            free(dead->module_name);
            free(dead);
            return;
        }
        pp = &(*pp)->next;
    }
}

const int16_t* host_audio_samples(const char* module_name) {
    ha_state* s = find_state(module_name);
    if (!s || s->cfg.backend != HOST_AUDIO_BACKEND_BUFFER) return NULL;
    return s->cfg.samples;
}
int host_audio_position(const char* module_name) {
    ha_state* s = find_state(module_name);
    return s ? s->position : 0;
}
int host_audio_rate(const char* module_name) {
    ha_state* s = find_state(module_name);
    return s ? s->cfg.sample_rate : 0;
}

/* ─── WAV writer (16-bit mono PCM) ───────────────────────────────── */

static void wav_write_u16(FILE* fp, uint16_t v) {
    fputc(v & 0xFF, fp);
    fputc((v >> 8) & 0xFF, fp);
}
static void wav_write_u32(FILE* fp, uint32_t v) {
    fputc(v & 0xFF, fp);
    fputc((v >> 8) & 0xFF, fp);
    fputc((v >> 16) & 0xFF, fp);
    fputc((v >> 24) & 0xFF, fp);
}

int host_audio_save_wav(const char* module_name, const char* path) {
    ha_state* s = find_state(module_name);
    if (!s || s->cfg.backend != HOST_AUDIO_BACKEND_BUFFER) return -1;
    if (!s->cfg.samples) return -1;

    FILE* fp = fopen(path, "wb");
    if (!fp) return -1;

    int n_samples = s->position;
    int sample_rate = s->cfg.sample_rate;
    uint32_t data_size = (uint32_t)(n_samples * sizeof(int16_t));
    uint32_t fmt_size = 16;
    uint32_t riff_size = 4 + (8 + fmt_size) + (8 + data_size);

    /* RIFF header */
    fwrite("RIFF", 1, 4, fp);
    wav_write_u32(fp, riff_size);
    fwrite("WAVE", 1, 4, fp);

    /* fmt chunk */
    fwrite("fmt ", 1, 4, fp);
    wav_write_u32(fp, fmt_size);
    wav_write_u16(fp, 1);                /* PCM */
    wav_write_u16(fp, 1);                /* mono */
    wav_write_u32(fp, (uint32_t)sample_rate);
    wav_write_u32(fp, (uint32_t)(sample_rate * 2));  /* byte rate */
    wav_write_u16(fp, 2);                /* block align */
    wav_write_u16(fp, 16);               /* bits per sample */

    /* data chunk */
    fwrite("data", 1, 4, fp);
    wav_write_u32(fp, data_size);
    fwrite(s->cfg.samples, sizeof(int16_t), (size_t)n_samples, fp);

    fclose(fp);
    return 0;
}
