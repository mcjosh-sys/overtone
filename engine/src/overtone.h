/*
 * Overtone audio effect engine: shared declarations.
 *
 * Threads:
 *   - Audio thread: calls process(). Must stay real-time safe: no locks,
 *     allocation, file I/O or logging.
 *   - Binder threads: call create/release/command.
 *   - Control thread (control.c): sleeps until the config file changes, a
 *     frontend pings, or instances change; publishes parameters through a
 *     seqlock and writes the status file.
 */
#ifndef OVERTONE_H
#define OVERTONE_H

#include <stdatomic.h>
#include <stdint.h>

#include "effect_abi.h"

#define OT_VERSION "0.1.0-spike"
#define OT_LOG_TAG "overtone"
#define OT_DIR "/data/vendor/audio/overtone"
#define OT_MAX_INSTANCES 32
#define OT_CHUNK 256 /* frames processed per inner block */

/* Parameters published by the control thread. Plain data, copied whole. */
typedef struct {
    int enabled;   /* 0 = transparent pass-through */
    float gain_db; /* spike test gain, clamped to [-24, +6] */
} ot_params;

/* Per-instance DSP state; owned by the audio thread. */
typedef struct {
    float rate;
    float gain_cur;
    float gain_target;
} ot_dsp;

enum { OT_STATE_UNINIT = 0, OT_STATE_READY, OT_STATE_ACTIVE };

typedef struct ot_effect {
    const struct effect_interface_s *itfe; /* must be first: effect_handle_t points here */
    int32_t session;
    int32_t io;
    effect_config_t config;

    /* Written on binder threads, read by audio + control threads. */
    _Atomic int state;
    _Atomic uint32_t rate;
    _Atomic uint32_t format;
    _Atomic uint32_t channels;
    _Atomic uint32_t device;
    _Atomic uint32_t vol_l; /* 8.24 fixed point */
    _Atomic uint32_t vol_r;

    /* Statistics: written by the audio thread, read by the control thread. */
    _Atomic uint32_t blocks;
    _Atomic uint32_t frames;
    /* Peak meters as float bits: a peak hold that falls 20 dB/s, so any number of
     * readers can load them without resetting anything. */
    _Atomic uint32_t peak_in;
    _Atomic uint32_t peak_out;
    _Atomic uint32_t peak_mix; /* output buffer before we write (accumulate mode) */
    _Atomic uint32_t layout;   /* bit0 = in-place, bit1 = accumulate (last process call) */
    _Atomic uint32_t clips;
    _Atomic uint32_t param_seq;

    /* Audio-thread private. */
    uint32_t seen_seq;
    float hold_in, hold_out, hold_mix;
    ot_params params;
    ot_dsp dsp;
    float scratch[OT_CHUNK * 2];
} ot_effect;

/* control.c */
void ot_control_start(void);
int ot_params_fetch(uint32_t *seen_seq, ot_params *out); /* RT-safe; 1 if updated */
void ot_registry_add(ot_effect *e);
void ot_registry_remove(ot_effect *e);
void ot_dump_instance(int fd, ot_effect *e);

/* dsp.c */
void ot_dsp_reset(ot_dsp *d, float rate);
void ot_dsp_apply_params(ot_dsp *d, const ot_params *p);
void ot_dsp_process(ot_dsp *d, float *lr, int frames);

#endif /* OVERTONE_H */
