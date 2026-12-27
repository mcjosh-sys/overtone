/*
 * Overtone audio effect engine: shared declarations.
 *
 * Threads:
 *   - Audio thread: calls process(). Must stay real-time safe: no locks,
 *     allocation, file I/O or logging.
 *   - Binder threads: call create/release/command.
 *   - Control thread (control.c): sleeps until the config file changes, a
 *     frontend pings, or instances change; publishes the config through a
 *     seqlock and writes the status file.
 *
 * Settings and file formats: docs/config-format.md.
 */
#ifndef OVERTONE_H
#define OVERTONE_H

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

#include "effect_abi.h"

#define OT_VERSION "0.1.0"
#define OT_LOG_TAG "overtone"
#ifndef OT_DIR /* the host tests point it elsewhere */
#define OT_DIR "/data/vendor/audio/overtone"
#endif
#define OT_MAX_INSTANCES 32
#define OT_CHUNK 256 /* frames processed per inner block */
#define OT_EQ_BANDS 10
#define OT_NAME_LEN 32
#define OT_LIM_MAX 256 /* look-ahead buffer (frames); 1.5 ms fits up to 170 kHz */

/* ---- settings (config.c) ---- */

enum ot_class {
    OT_CLASS_SPEAKER,
    OT_CLASS_HEADPHONE,
    OT_CLASS_BLUETOOTH,
    OT_CLASS_SCO,
    OT_CLASS_OTHER,
    OT_CLASS_COUNT
};

enum ot_band_type { OT_BAND_OFF, OT_BAND_PEAK, OT_BAND_LOWSHELF, OT_BAND_HIGHSHELF,
                    OT_BAND_LOWPASS, OT_BAND_HIGHPASS };

enum ot_bass_mode { OT_BASS_OFF, OT_BASS_SHELF, OT_BASS_VIRTUAL, OT_BASS_BOTH };

enum ot_crossfeed { OT_XFEED_OFF, OT_XFEED_DEFAULT, OT_XFEED_CMOY, OT_XFEED_JMEIER };

typedef struct {
    uint8_t type; /* enum ot_band_type */
    float freq, gain, q;
} ot_band;

typedef struct {
    int bypass;
    float preamp_db;
    int auto_preamp;
    float hpf_hz; /* 0 = off */
    ot_band eq[OT_EQ_BANDS];
    int bass_mode;
    float bass_freq, bass_gain;
    float vb_cutoff, vb_amount; /* Hz, 0..1 */
    float width;                /* 0..2 */
    int crossfeed;
    float loudness;   /* 0..1 */
    int limiter_on;
    float limiter_db; /* ceiling, dBFS */
    char name[OT_NAME_LEN];
    char profile[OT_NAME_LEN];
} ot_settings;

typedef struct {
    int enabled;
    ot_settings cls[OT_CLASS_COUNT];
} ot_config;

void ot_settings_default(ot_settings *s);
void ot_config_default(ot_config *c);
/* Parses state.conf text (modified in place). Returns 0, or -1 with a message in err. */
int ot_config_parse(char *text, ot_config *out, char *err, size_t errlen);
int ot_class_for_device(uint32_t device);
const char *ot_class_name(int cls);

/* ---- DSP (dsp.c) ---- */

typedef struct {
    float b0, b1, b2, a1, a2;
} ot_bq_coef;

typedef struct {
    float z1[2], z2[2]; /* per channel, transposed direct form II */
} ot_bq_state;

typedef struct {
    float rate;
    ot_settings s; /* active settings */
    int active;    /* target: processing (1) or bypassed (0) */
    int fresh;     /* just initialised: skip the bypass fade */
    float volume;  /* linear, from EFFECT_CMD_SET_VOLUME */

    float pre_gain, pre_target, pre_coef; /* smoothed preamp, linear */

    int n_hpf; ot_bq_coef hpf_c[2]; ot_bq_state hpf_s[2];
    /* EQ: coefficients and state per band; eq_map lists the active bands in order */
    int n_eq; int eq_map[OT_EQ_BANDS];
    ot_bq_coef eq_c[OT_EQ_BANDS]; ot_bq_state eq_s[OT_EQ_BANDS];
    int shelf_on; ot_bq_coef shelf_c; ot_bq_state shelf_s;

    /* loudness: two shelves recomputed when the volume moves */
    int loud_on; float loud_atten_db;
    ot_bq_coef loud_lo_c, loud_hi_c; ot_bq_state loud_lo_s, loud_hi_s;

    /* width: side = w*S + (min(w,1)-w)*LP(S) */
    int width_on; float width, side_lp_a, side_lp_z;

    /* crossfeed (Bauer/bs2b-style) */
    int xfeed_on;
    float xf_a0_lo, xf_b1_lo, xf_a0_hi, xf_a1_hi, xf_b1_hi, xf_gain;
    float xf_lo[2], xf_hi[2], xf_prev[2];

    /* virtual bass: harmonics of the band below the cutoff (mono, channel 0 of the states) */
    int vb_on; float vb_gain, vb_env, vb_rel;
    ot_bq_coef vb_in_c[2]; ot_bq_state vb_in_s[2];   /* HP 20 Hz + LP cutoff */
    ot_bq_coef vb_out_c[2]; ot_bq_state vb_out_s[2]; /* HP cutoff + LP 5x cutoff */

    /* look-ahead limiter: delay line + sliding minimum of the gain each frame needs */
    int lim_on; float lim_ceiling;
    int lim_len, lim_pos;
    float lim_buf[OT_LIM_MAX][2];
    float lim_q_val[OT_LIM_MAX + 1]; uint32_t lim_q_idx[OT_LIM_MAX + 1];
    int lim_q_head, lim_q_tail; uint32_t lim_n;
    float lim_gain, lim_att, lim_rel, lim_min_gain;

    /* bypass crossfade: wet goes 0..1 */
    float wet, wet_step;
    float dry[OT_CHUNK * 2];
} ot_dsp;

void ot_dsp_init(ot_dsp *d, float rate);
/* Applies settings (computes coefficients). Keeps filter state when possible.
 * Runs on the audio thread: no allocation or I/O. */
void ot_dsp_configure(ot_dsp *d, const ot_settings *s, int global_enabled);
/* Updates volume-dependent parts; volume is linear (0..1). */
void ot_dsp_set_volume(ot_dsp *d, float volume);
/* Processes interleaved stereo float in place. */
void ot_dsp_process(ot_dsp *d, float *lr, int frames);
/* Largest limiter gain reduction since the last call, in dB (>= 0). */
float ot_dsp_take_gr_db(ot_dsp *d);
/* Combined magnitude of the static filters (EQ, bass shelf, HPF) at freq, in dB. */
float ot_dsp_response_db(const ot_dsp *d, float freq);

/* ---- effect instance (effect.c) ---- */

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
    _Atomic uint32_t device;
    _Atomic uint32_t vol_l; /* 8.24 fixed point */
    _Atomic uint32_t vol_r;
    _Atomic int reset_req;  /* binder thread asks the audio thread to reinitialise DSP */

    /* Published by the audio thread for the control thread. Peak meters are float
     * bits holding a peak that falls 20 dB/s; readers just load them. */
    _Atomic uint32_t blocks;
    _Atomic uint32_t peak_in;
    _Atomic uint32_t peak_out;
    _Atomic uint32_t gr;      /* float bits, dB, peak hold */
    _Atomic uint32_t cpu;     /* float bits, share of real time (0..1), smoothed */
    _Atomic uint32_t clips;
    _Atomic int cls;          /* active output class */
    _Atomic uint32_t param_seq;
    char profile[OT_NAME_LEN]; /* written by the audio thread; status reads may tear harmlessly */

    /* Audio-thread private. */
    uint32_t seen_seq;
    int cur_cls;
    uint32_t cur_vol_bits;
    ot_config cfg;
    float hold_in, hold_out, hold_gr, cpu_avg;
    ot_dsp dsp;
    float scratch[OT_CHUNK * 2];
} ot_effect;

/* ---- control (control.c) ---- */

void ot_control_start(void);
int ot_config_fetch(uint32_t *seen_seq, ot_config *out); /* RT-safe; 1 if updated */
void ot_registry_add(ot_effect *e);
void ot_registry_remove(ot_effect *e);
void ot_dump_instance(int fd, ot_effect *e);

#endif /* OVERTONE_H */
