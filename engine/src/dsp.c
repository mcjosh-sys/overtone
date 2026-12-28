/*
 * Overtone DSP chain (interleaved stereo float, in place):
 *
 *   preamp -> EQ bands -> bass shelf -> loudness -> virtual bass -> high-pass
 *          -> width -> virtualizer (vz.c) or crossfeed -> look-ahead limiter
 *
 * The high-pass comes after virtual bass so the harmonics are generated from the
 * bass the high-pass then removes. Biquads are RBJ cookbook designs in transposed
 * direct form II, coefficients computed in double.
 *
 * ot_dsp_configure and ot_dsp_set_volume run on the audio thread when settings or
 * the volume change: they compute coefficients only, with no allocation or I/O.
 */
#include <math.h>
#include <string.h>

#include "overtone.h"

/* NEON with fused multiply-add (ARMv8, or ARMv7 with VFPv4); OT_NO_NEON forces the
 * scalar path so the tests can check both. */
#if defined(__ARM_NEON) && defined(__ARM_FEATURE_FMA) && !defined(OT_NO_NEON)
#define OT_NEON 1
#include <arm_neon.h>
#else
#define OT_NEON 0
#endif

#define PI 3.14159265358979323846
#define DENORMAL 1e-20f
#define FADE_S 0.020   /* bypass crossfade */
#define PREAMP_S 0.010 /* preamp smoothing time constant */
#define LIM_LOOKAHEAD_S 0.0015
#define LIM_RELEASE_S 0.080
#define VB_RELEASE_S 0.050
#define WIDTH_BASS_HZ 200.0

/* ---- biquads ---- */

static const ot_bq_coef k_identity = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f};

static void bq_design(ot_bq_coef *c, int type, double fs, double f, double gain_db, double q) {
    if (f > 0.45 * fs) f = 0.45 * fs;
    if (f < 1.0) f = 1.0;
    if (q < 0.05) q = 0.05;
    const double w = 2.0 * PI * f / fs, cw = cos(w), sw = sin(w);
    const double alpha = sw / (2.0 * q);
    const double A = pow(10.0, gain_db / 40.0), sa = 2.0 * sqrt(A) * alpha;
    double b0, b1, b2, a0, a1, a2;
    switch (type) {
    case OT_BAND_PEAK:
        b0 = 1.0 + alpha * A; b1 = -2.0 * cw; b2 = 1.0 - alpha * A;
        a0 = 1.0 + alpha / A; a1 = -2.0 * cw; a2 = 1.0 - alpha / A;
        break;
    case OT_BAND_LOWSHELF:
        b0 = A * ((A + 1) - (A - 1) * cw + sa);
        b1 = 2 * A * ((A - 1) - (A + 1) * cw);
        b2 = A * ((A + 1) - (A - 1) * cw - sa);
        a0 = (A + 1) + (A - 1) * cw + sa;
        a1 = -2 * ((A - 1) + (A + 1) * cw);
        a2 = (A + 1) + (A - 1) * cw - sa;
        break;
    case OT_BAND_HIGHSHELF:
        b0 = A * ((A + 1) + (A - 1) * cw + sa);
        b1 = -2 * A * ((A - 1) + (A + 1) * cw);
        b2 = A * ((A + 1) + (A - 1) * cw - sa);
        a0 = (A + 1) - (A - 1) * cw + sa;
        a1 = 2 * ((A - 1) - (A + 1) * cw);
        a2 = (A + 1) - (A - 1) * cw - sa;
        break;
    case OT_BAND_LOWPASS:
        b0 = (1.0 - cw) / 2.0; b1 = 1.0 - cw; b2 = b0;
        a0 = 1.0 + alpha; a1 = -2.0 * cw; a2 = 1.0 - alpha;
        break;
    case OT_BAND_HIGHPASS:
        b0 = (1.0 + cw) / 2.0; b1 = -(1.0 + cw); b2 = b0;
        a0 = 1.0 + alpha; a1 = -2.0 * cw; a2 = 1.0 - alpha;
        break;
    default:
        *c = k_identity;
        return;
    }
    c->b0 = (float)(b0 / a0);
    c->b1 = (float)(b1 / a0);
    c->b2 = (float)(b2 / a0);
    c->a1 = (float)(a1 / a0);
    c->a2 = (float)(a2 / a0);
}

/* |H(e^jw)|^2 of one biquad, given cos/sin of w and 2w. */
static double bq_mag2(const ot_bq_coef *c, double c1, double s1, double c2, double s2) {
    const double nr = c->b0 + c->b1 * c1 + c->b2 * c2, ni = -(c->b1 * s1 + c->b2 * s2);
    const double dr = 1.0 + c->a1 * c1 + c->a2 * c2, di = -(c->a1 * s1 + c->a2 * s2);
    return (nr * nr + ni * ni) / (dr * dr + di * di);
}

#if OT_NEON
/* One frame (both channels) through one section. */
static inline float32x2_t bq_step2(float32x2_t in, float32x2_t b0, float32x2_t b1, float32x2_t b2,
                                   float32x2_t na1, float32x2_t na2, float32x2_t *z1, float32x2_t *z2) {
    const float32x2_t y = vfma_f32(*z1, b0, in);
    *z1 = vfma_f32(vfma_f32(*z2, b1, in), na1, y);
    *z2 = vfma_f32(vmul_f32(b2, in), na2, y);
    return y;
}

static void bq_stereo(const ot_bq_coef *c, ot_bq_state *s, float *x, int n) {
    const float32x2_t b0 = vdup_n_f32(c->b0), b1 = vdup_n_f32(c->b1), b2 = vdup_n_f32(c->b2);
    const float32x2_t na1 = vdup_n_f32(-c->a1), na2 = vdup_n_f32(-c->a2);
    float32x2_t z1 = vld1_f32(s->z1), z2 = vld1_f32(s->z2);
    for (int i = 0; i < n; i++)
        vst1_f32(x + 2 * i, bq_step2(vld1_f32(x + 2 * i), b0, b1, b2, na1, na2, &z1, &z2));
    vst1_f32(s->z1, z1);
    vst1_f32(s->z2, z2);
}

/* Two sections in one pass. The lanes are {A.l, A.r, B.l, B.r} and B runs one frame
 * behind A, so the four lanes are independent within a step: the in-order little
 * cores the audio thread usually lands on get four chains to overlap instead of two.
 * The arithmetic per sample is the same as bq_stereo's, so the output doesn't depend
 * on how the frames are split into calls. */
static void bq_pair(const ot_bq_coef *ca, ot_bq_state *sa, const ot_bq_coef *cb, ot_bq_state *sb,
                    float *x, int n) {
    const float kb0[4] = {ca->b0, ca->b0, cb->b0, cb->b0}, kb1[4] = {ca->b1, ca->b1, cb->b1, cb->b1};
    const float kb2[4] = {ca->b2, ca->b2, cb->b2, cb->b2};
    const float ka1[4] = {-ca->a1, -ca->a1, -cb->a1, -cb->a1};
    const float ka2[4] = {-ca->a2, -ca->a2, -cb->a2, -cb->a2};
    const float32x4_t b0 = vld1q_f32(kb0), b1 = vld1q_f32(kb1), b2 = vld1q_f32(kb2);
    const float32x4_t na1 = vld1q_f32(ka1), na2 = vld1q_f32(ka2);

    /* Frame 0 through A alone. */
    float32x2_t za1 = vld1_f32(sa->z1), za2 = vld1_f32(sa->z2);
    float32x2_t ya = bq_step2(vld1_f32(x), vget_low_f32(b0), vget_low_f32(b1), vget_low_f32(b2),
                              vget_low_f32(na1), vget_low_f32(na2), &za1, &za2);
    float32x4_t z1 = vcombine_f32(za1, vld1_f32(sb->z1)), z2 = vcombine_f32(za2, vld1_f32(sb->z2));

    /* A on frame i while B takes A's output for frame i-1. */
    for (int i = 1; i < n; i++) {
        const float32x4_t in = vcombine_f32(vld1_f32(x + 2 * i), ya);
        const float32x4_t y = vfmaq_f32(z1, b0, in);
        z1 = vfmaq_f32(vfmaq_f32(z2, b1, in), na1, y);
        z2 = vfmaq_f32(vmulq_f32(b2, in), na2, y);
        vst1_f32(x + 2 * (i - 1), vget_high_f32(y));
        ya = vget_low_f32(y);
    }

    /* The last frame through B alone. */
    float32x2_t zb1 = vget_high_f32(z1), zb2 = vget_high_f32(z2);
    vst1_f32(x + 2 * (n - 1), bq_step2(ya, vget_high_f32(b0), vget_high_f32(b1), vget_high_f32(b2),
                                       vget_high_f32(na1), vget_high_f32(na2), &zb1, &zb2));
    vst1_f32(sa->z1, vget_low_f32(z1));
    vst1_f32(sa->z2, vget_low_f32(z2));
    vst1_f32(sb->z1, zb1);
    vst1_f32(sb->z2, zb2);
}
#else
static void bq_stereo(const ot_bq_coef *c, ot_bq_state *s, float *x, int n) {
    const float b0 = c->b0, b1 = c->b1, b2 = c->b2, a1 = c->a1, a2 = c->a2;
    float z1l = s->z1[0], z2l = s->z2[0], z1r = s->z1[1], z2r = s->z2[1];
    for (int i = 0; i < n; i++) {
        const float l = x[2 * i], r = x[2 * i + 1];
        const float yl = b0 * l + z1l, yr = b0 * r + z1r;
        z1l = b1 * l - a1 * yl + z2l;
        z2l = b2 * l - a2 * yl;
        z1r = b1 * r - a1 * yr + z2r;
        z2r = b2 * r - a2 * yr;
        x[2 * i] = yl;
        x[2 * i + 1] = yr;
    }
    s->z1[0] = z1l; s->z2[0] = z2l; s->z1[1] = z1r; s->z2[1] = z2r;
}

static void bq_pair(const ot_bq_coef *ca, ot_bq_state *sa, const ot_bq_coef *cb, ot_bq_state *sb,
                    float *x, int n) {
    bq_stereo(ca, sa, x, n);
    bq_stereo(cb, sb, x, n);
}
#endif

/* Runs sections in order over n >= 1 frames, two per pass where possible. */
static void bq_cascade(const ot_bq_coef *const *c, ot_bq_state *const *s, int count, float *x, int n) {
    int i = 0;
    for (; i + 1 < count; i += 2) bq_pair(c[i], s[i], c[i + 1], s[i + 1], x, n);
    if (i < count) bq_stereo(c[i], s[i], x, n);
}

static inline float bq_mono(const ot_bq_coef *c, ot_bq_state *s, float x) {
    const float y = c->b0 * x + s->z1[0];
    s->z1[0] = c->b1 * x - c->a1 * y + s->z2[0];
    s->z2[0] = c->b2 * x - c->a2 * y;
    return y;
}

static inline float flush(float v) {
    return fabsf(v) < DENORMAL ? 0.0f : v;
}

static void bq_flush(ot_bq_state *s) {
    for (int c = 0; c < 2; c++) {
        s->z1[c] = flush(s->z1[c]);
        s->z2[c] = flush(s->z2[c]);
    }
}

/* ---- setup ---- */

static float db_to_lin(float db) {
    return powf(10.0f, db / 20.0f);
}

static void limiter_clear(ot_dsp *d) {
    memset(d->lim_buf, 0, sizeof(d->lim_buf));
    d->lim_pos = 0;
    d->lim_q_head = d->lim_q_tail = 0;
    d->lim_n = 0;
    d->lim_gain = 1.0f;
}

static void clear_state(ot_dsp *d) {
    memset(d->hpf_s, 0, sizeof(d->hpf_s));
    memset(d->eq_s, 0, sizeof(d->eq_s));
    memset(&d->shelf_s, 0, sizeof(d->shelf_s));
    memset(&d->loud_lo_s, 0, sizeof(d->loud_lo_s));
    memset(&d->loud_hi_s, 0, sizeof(d->loud_hi_s));
    d->side_lp_z = 0.0f;
    memset(d->xf_lo, 0, sizeof(d->xf_lo));
    memset(d->xf_hi, 0, sizeof(d->xf_hi));
    memset(d->xf_prev, 0, sizeof(d->xf_prev));
    d->vb_env = 0.0f;
    memset(d->vb_in_s, 0, sizeof(d->vb_in_s));
    memset(d->vb_out_s, 0, sizeof(d->vb_out_s));
    limiter_clear(d);
}

void ot_dsp_init(ot_dsp *d, float rate) {
    memset(d, 0, sizeof(*d));
    d->rate = rate > 0.0f ? rate : 48000.0f;
    ot_settings_default(&d->s);
    d->s.bypass = 1;
    d->fresh = 1;
    d->volume = 1.0f;
    d->pre_gain = d->pre_target = 1.0f;
    d->pre_coef = 1.0f - expf(-1.0f / (float)(PREAMP_S * d->rate));
    d->wet_step = 1.0f / (float)(FADE_S * d->rate);
    d->lim_gain = d->lim_min_gain = 1.0f;
}

static void loudness_update(ot_dsp *d) {
    if (!d->loud_on) return;
    float atten = d->volume > 1e-4f ? -20.0f * log10f(d->volume) : 80.0f;
    if (atten < 0.0f) atten = 0.0f;
    float lo = fminf(0.3f * atten, 12.0f) * d->s.loudness;
    float hi = fminf(0.1f * atten, 4.0f) * d->s.loudness;
    d->loud_atten_db = atten;
    bq_design(&d->loud_lo_c, OT_BAND_LOWSHELF, d->rate, 100.0, lo, 0.7071);
    bq_design(&d->loud_hi_c, OT_BAND_HIGHSHELF, d->rate, 8000.0, hi, 0.7071);
}

/* bs2b-style crossfeed: (cut-off Hz, feed dB) per preset. */
static void xfeed_design(ot_dsp *d, int preset) {
    static const float k_presets[][2] = {{0, 0}, {700, 4.5f}, {700, 6.0f}, {650, 9.5f}};
    const double fc_lo = k_presets[preset][0], feed = k_presets[preset][1];
    const double gb_lo = feed * -5.0 / 6.0 - 3.0, gb_hi = feed / 6.0 - 3.0;
    const double g_lo = pow(10.0, gb_lo / 20.0), g_hi = 1.0 - pow(10.0, gb_hi / 20.0);
    const double fc_hi = fc_lo * pow(2.0, (gb_lo - 20.0 * log10(g_hi)) / 12.0);
    double x = exp(-2.0 * PI * fc_lo / d->rate);
    d->xf_b1_lo = (float)x;
    d->xf_a0_lo = (float)(g_lo * (1.0 - x));
    x = exp(-2.0 * PI * fc_hi / d->rate);
    d->xf_b1_hi = (float)x;
    d->xf_a0_hi = (float)(1.0 - g_hi * (1.0 - x));
    d->xf_a1_hi = (float)-x;
    d->xf_gain = (float)(1.0 / (1.0 - g_hi + g_lo));
}

static void limiter_design(ot_dsp *d, int was_on) {
    int len = (int)lrint(LIM_LOOKAHEAD_S * d->rate);
    if (len < 1) len = 1;
    if (len > OT_LIM_MAX - 1) len = OT_LIM_MAX - 1; /* deque holds len+1 entries */
    if (!was_on || len != d->lim_len) limiter_clear(d);
    d->lim_len = len;
    d->lim_ceiling = db_to_lin(d->s.limiter_db);
    /* Attack settles within the look-ahead window (6 time constants). */
    d->lim_att = expf(-6.0f / (float)len);
    d->lim_rel = expf(-1.0f / (float)(LIM_RELEASE_S * d->rate));
}

float ot_dsp_response_db(const ot_dsp *d, float freq) {
    const double w = 2.0 * PI * freq / d->rate;
    const double c1 = cos(w), s1 = sin(w), c2 = cos(2 * w), s2 = sin(2 * w);
    double m2 = 1.0;
    for (int i = 0; i < d->n_eq; i++) m2 *= bq_mag2(&d->eq_c[d->eq_map[i]], c1, s1, c2, s2);
    if (d->shelf_on) m2 *= bq_mag2(&d->shelf_c, c1, s1, c2, s2);
    for (int i = 0; i < d->n_hpf; i++) m2 *= bq_mag2(&d->hpf_c[i], c1, s1, c2, s2);
    return (float)(10.0 * log10(m2 > 1e-30 ? m2 : 1e-30));
}

/* Largest boost of the static filters over a log grid, 20 Hz to 20 kHz (or Nyquist). */
static float max_boost_db(const ot_dsp *d) {
    float top = fminf(20000.0f, 0.45f * d->rate), best = 0.0f;
    const int n = 96;
    for (int i = 0; i <= n; i++) {
        float f = 20.0f * powf(top / 20.0f, (float)i / n);
        float g = ot_dsp_response_db(d, f);
        if (g > best) best = g;
    }
    return best;
}

void ot_dsp_configure(ot_dsp *d, const ot_settings *s, int global_enabled) {
    const struct {
        int n_hpf, shelf_on, loud_on, vb_on, xfeed_on, lim_on, width_on;
    } prev_on = {d->n_hpf, d->shelf_on, d->loud_on, d->vb_on, d->xfeed_on, d->lim_on, d->width_on};
    int eq_was_on[OT_EQ_BANDS] = {0};
    for (int i = 0; i < d->n_eq; i++) eq_was_on[d->eq_map[i]] = 1;
    const int was_active = d->active || d->wet > 0.0f;

    d->s = *s;
    d->active = global_enabled && !s->bypass;
    const double fs = d->rate;

    /* Starting from bypass: old filter state is stale, start clean. */
    if (d->active && !was_active) clear_state(d);

    /* EQ */
    d->n_eq = 0;
    for (int i = 0; i < OT_EQ_BANDS; i++) {
        const ot_band *b = &s->eq[i];
        const int pass = b->type == OT_BAND_LOWPASS || b->type == OT_BAND_HIGHPASS;
        if (b->type == OT_BAND_OFF || (!pass && fabsf(b->gain) < 0.01f)) continue;
        bq_design(&d->eq_c[i], b->type, fs, b->freq, b->gain, b->q);
        if (!eq_was_on[i]) memset(&d->eq_s[i], 0, sizeof(d->eq_s[i]));
        d->eq_map[d->n_eq++] = i;
    }

    /* Bass shelf */
    d->shelf_on = (s->bass_mode == OT_BASS_SHELF || s->bass_mode == OT_BASS_BOTH) &&
                  s->bass_gain > 0.01f;
    if (d->shelf_on) {
        bq_design(&d->shelf_c, OT_BAND_LOWSHELF, fs, s->bass_freq, s->bass_gain, 0.7071);
        if (!prev_on.shelf_on) memset(&d->shelf_s, 0, sizeof(d->shelf_s));
    }

    /* High-pass: 4th-order Butterworth as two biquads */
    d->n_hpf = s->hpf_hz > 0.0f ? 2 : 0;
    if (d->n_hpf) {
        bq_design(&d->hpf_c[0], OT_BAND_HIGHPASS, fs, s->hpf_hz, 0, 0.54119610);
        bq_design(&d->hpf_c[1], OT_BAND_HIGHPASS, fs, s->hpf_hz, 0, 1.30656296);
        if (!prev_on.n_hpf) memset(d->hpf_s, 0, sizeof(d->hpf_s));
    }

    /* Loudness */
    d->loud_on = s->loudness > 0.001f;
    if (d->loud_on) {
        if (!prev_on.loud_on) {
            memset(&d->loud_lo_s, 0, sizeof(d->loud_lo_s));
            memset(&d->loud_hi_s, 0, sizeof(d->loud_hi_s));
        }
        loudness_update(d);
    }

    /* Virtual bass */
    d->vb_on = (s->bass_mode == OT_BASS_VIRTUAL || s->bass_mode == OT_BASS_BOTH) &&
               s->vb_amount > 0.001f;
    if (d->vb_on) {
        bq_design(&d->vb_in_c[0], OT_BAND_HIGHPASS, fs, 20.0, 0, 0.7071);
        bq_design(&d->vb_in_c[1], OT_BAND_LOWPASS, fs, s->vb_cutoff, 0, 0.7071);
        bq_design(&d->vb_out_c[0], OT_BAND_HIGHPASS, fs, s->vb_cutoff, 0, 0.7071);
        bq_design(&d->vb_out_c[1], OT_BAND_LOWPASS, fs, 5.0 * s->vb_cutoff, 0, 0.7071);
        d->vb_gain = 1.2f * s->vb_amount;
        d->vb_rel = expf(-1.0f / (float)(VB_RELEASE_S * fs));
        if (!prev_on.vb_on) {
            d->vb_env = 0.0f;
            memset(d->vb_in_s, 0, sizeof(d->vb_in_s));
            memset(d->vb_out_s, 0, sizeof(d->vb_out_s));
        }
    }

    /* Width */
    d->width_on = fabsf(s->width - 1.0f) > 0.005f;
    d->width = s->width;
    d->side_lp_a = (float)(1.0 - exp(-2.0 * PI * WIDTH_BASS_HZ / fs));
    if (d->width_on && !prev_on.width_on) d->side_lp_z = 0.0f;

    /* Crossfeed */
    d->xfeed_on = s->crossfeed > OT_XFEED_OFF && s->crossfeed <= OT_XFEED_JMEIER;
    if (d->xfeed_on) {
        xfeed_design(d, s->crossfeed);
        if (!prev_on.xfeed_on) {
            memset(d->xf_lo, 0, sizeof(d->xf_lo));
            memset(d->xf_hi, 0, sizeof(d->xf_hi));
            memset(d->xf_prev, 0, sizeof(d->xf_prev));
        }
    }

    /* Virtualizer: ot_vz_run fades between tables; unsupported rates leave it off. */
    d->vz_next = ot_vz_find(s->virtualizer, (int)fs);
    d->vz_step = (float)(1.0 / (FADE_S * fs));
    if (d->active && !was_active) ot_vz_reset(d); /* the bypass fade covers the start */

    /* Limiter */
    d->lim_on = s->limiter_on;
    if (d->lim_on) limiter_design(d, prev_on.lim_on);

    /* Preamp, with auto headroom for the boosts */
    float pre = s->preamp_db;
    if (s->auto_preamp) pre -= 0.5f * max_boost_db(d);
    d->pre_target = db_to_lin(pre);

    if (d->fresh) {
        /* First configuration after init: no fade, no preamp ramp. */
        d->wet = d->active ? 1.0f : 0.0f;
        d->pre_gain = d->pre_target;
        ot_vz_reset(d);
        d->fresh = 0;
    }
}

void ot_dsp_set_volume(ot_dsp *d, float volume) {
    if (!(volume >= 0.0f)) volume = 1.0f;
    if (volume > 1.0f) volume = 1.0f;
    d->volume = volume;
    loudness_update(d);
}

float ot_dsp_take_gr_db(ot_dsp *d) {
    float g = d->lim_min_gain;
    d->lim_min_gain = 1.0f;
    return g < 1.0f ? -20.0f * log10f(g) : 0.0f;
}

/* ---- processing blocks ---- */

static void run_preamp(ot_dsp *d, float *x, int n) {
    float g = d->pre_gain;
    const float t = d->pre_target, c = d->pre_coef;
    if (fabsf(g - t) < 1e-6f) {
        g = t;
        if (g == 1.0f) return;
        for (int i = 0; i < 2 * n; i++) x[i] *= g;
    } else {
        for (int i = 0; i < n; i++) {
            g += c * (t - g);
            x[2 * i] *= g;
            x[2 * i + 1] *= g;
        }
    }
    d->pre_gain = g;
}

/* Chebyshev polynomials of the band, normalised by its envelope, give the 2nd-4th
 * harmonics at a level that tracks the input linearly. */
static void run_virtual_bass(ot_dsp *d, float *x, int n) {
    float env = d->vb_env;
    const float rel = d->vb_rel, gain = d->vb_gain;
    for (int i = 0; i < n; i++) {
        float m = 0.5f * (x[2 * i] + x[2 * i + 1]);
        m = bq_mono(&d->vb_in_c[0], &d->vb_in_s[0], m);
        m = bq_mono(&d->vb_in_c[1], &d->vb_in_s[1], m);
        const float a = fabsf(m);
        env = a > env * rel ? a : env * rel;
        float h = 0.0f;
        if (env > 1e-6f) {
            const float u = m / env, u2 = u * u;
            const float t2 = 2.0f * u2 - 1.0f;
            const float t3 = u * (4.0f * u2 - 3.0f);
            const float t4 = 8.0f * u2 * (u2 - 1.0f) + 1.0f;
            h = env * (0.55f * t2 + 0.30f * t3 + 0.15f * t4);
        }
        h = bq_mono(&d->vb_out_c[0], &d->vb_out_s[0], h);
        h = bq_mono(&d->vb_out_c[1], &d->vb_out_s[1], h) * gain;
        x[2 * i] += h;
        x[2 * i + 1] += h;
    }
    d->vb_env = flush(env);
}

static void run_width(ot_dsp *d, float *x, int n) {
    const float w = d->width, wl = (w < 1.0f ? w : 1.0f) - w, a = d->side_lp_a;
    float z = d->side_lp_z;
    for (int i = 0; i < n; i++) {
        const float l = x[2 * i], r = x[2 * i + 1];
        const float mid = 0.5f * (l + r), side = 0.5f * (l - r);
        z += a * (side - z);
        const float s2 = w * side + wl * z;
        x[2 * i] = mid + s2;
        x[2 * i + 1] = mid - s2;
    }
    d->side_lp_z = flush(z);
}

static void run_crossfeed(ot_dsp *d, float *x, int n) {
    const float a0l = d->xf_a0_lo, b1l = d->xf_b1_lo;
    const float a0h = d->xf_a0_hi, a1h = d->xf_a1_hi, b1h = d->xf_b1_hi, g = d->xf_gain;
    float lo0 = d->xf_lo[0], lo1 = d->xf_lo[1], hi0 = d->xf_hi[0], hi1 = d->xf_hi[1];
    float p0 = d->xf_prev[0], p1 = d->xf_prev[1];
    for (int i = 0; i < n; i++) {
        const float l = x[2 * i], r = x[2 * i + 1];
        lo0 = a0l * l + b1l * lo0;
        lo1 = a0l * r + b1l * lo1;
        hi0 = a0h * l + a1h * p0 + b1h * hi0;
        hi1 = a0h * r + a1h * p1 + b1h * hi1;
        p0 = l;
        p1 = r;
        x[2 * i] = (hi0 + lo1) * g;
        x[2 * i + 1] = (hi1 + lo0) * g;
    }
    d->xf_lo[0] = flush(lo0); d->xf_lo[1] = flush(lo1);
    d->xf_hi[0] = flush(hi0); d->xf_hi[1] = flush(hi1);
    d->xf_prev[0] = p0; d->xf_prev[1] = p1;
}

/*
 * Look-ahead limiter. Each frame needs gain min(1, ceiling/peak). A monotonic deque
 * keeps the minimum of that over the frames in the delay line plus the incoming one,
 * so the gain has lim_len frames to get down before a peak leaves the delay. The
 * smoothed gain attacks within the window and releases over LIM_RELEASE_S; a final
 * clamp to the ceiling catches what the smoothing leaves.
 */
static void run_limiter(ot_dsp *d, float *x, int n) {
    const int len = d->lim_len, cap = OT_LIM_MAX + 1;
    const float ceil = d->lim_ceiling, att = d->lim_att, rel = d->lim_rel;
    float g = d->lim_gain, gmin = d->lim_min_gain;
    int head = d->lim_q_head, tail = d->lim_q_tail, pos = d->lim_pos;
    uint32_t idx = d->lim_n;
    for (int i = 0; i < n; i++) {
        const float l = x[2 * i], r = x[2 * i + 1];
        const float pk = fmaxf(fabsf(l), fabsf(r));
        const float need = pk > ceil ? ceil / pk : 1.0f;
        /* expire the front: the window is this frame and the len frames in the delay */
        while (head != tail && idx - d->lim_q_idx[head] > (uint32_t)len)
            head = head + 1 == cap ? 0 : head + 1;
        /* push back, dropping entries that can no longer be the minimum */
        while (head != tail) {
            int last = tail == 0 ? cap - 1 : tail - 1;
            if (d->lim_q_val[last] < need) break;
            tail = last;
        }
        d->lim_q_val[tail] = need;
        d->lim_q_idx[tail] = idx;
        tail = tail + 1 == cap ? 0 : tail + 1;
        const float target = d->lim_q_val[head];
        g = target < g ? target + att * (g - target) : target + rel * (g - target);
        if (g < gmin) gmin = g;
        /* delay line */
        const float dl = d->lim_buf[pos][0], dr = d->lim_buf[pos][1];
        d->lim_buf[pos][0] = l;
        d->lim_buf[pos][1] = r;
        pos = pos + 1 == len ? 0 : pos + 1;
        idx++;
        float ol = dl * g, orr = dr * g;
        ol = ol > ceil ? ceil : (ol < -ceil ? -ceil : ol);
        orr = orr > ceil ? ceil : (orr < -ceil ? -ceil : orr);
        x[2 * i] = ol;
        x[2 * i + 1] = orr;
    }
    d->lim_gain = g;
    d->lim_min_gain = gmin;
    d->lim_q_head = head;
    d->lim_q_tail = tail;
    d->lim_pos = pos;
    d->lim_n = idx;
}

static void run_chain(ot_dsp *d, float *x, int n) {
    run_preamp(d, x, n);

    /* EQ bands, bass shelf and loudness shelves are back to back: one cascade. */
    const ot_bq_coef *c[OT_EQ_BANDS + 3];
    ot_bq_state *s[OT_EQ_BANDS + 3];
    int k = 0;
    for (int i = 0; i < d->n_eq; i++) {
        const int b = d->eq_map[i];
        c[k] = &d->eq_c[b]; s[k++] = &d->eq_s[b];
    }
    if (d->shelf_on) { c[k] = &d->shelf_c; s[k++] = &d->shelf_s; }
    if (d->loud_on) {
        c[k] = &d->loud_lo_c; s[k++] = &d->loud_lo_s;
        c[k] = &d->loud_hi_c; s[k++] = &d->loud_hi_s;
    }
    bq_cascade(c, s, k, x, n);

    if (d->vb_on) run_virtual_bass(d, x, n);
    if (d->n_hpf) bq_pair(&d->hpf_c[0], &d->hpf_s[0], &d->hpf_c[1], &d->hpf_s[1], x, n);
    if (d->width_on) run_width(d, x, n);
    if (d->vz_tab || d->vz_next) ot_vz_run(d, x, n);
    else if (d->xfeed_on) run_crossfeed(d, x, n);
    if (d->lim_on) run_limiter(d, x, n);

    for (int i = 0; i < d->n_eq; i++) bq_flush(&d->eq_s[d->eq_map[i]]);
    for (int i = 0; i < d->n_hpf; i++) bq_flush(&d->hpf_s[i]);
    bq_flush(&d->shelf_s);
    bq_flush(&d->loud_lo_s);
    bq_flush(&d->loud_hi_s);
    for (int i = 0; i < 2; i++) {
        bq_flush(&d->vb_in_s[i]);
        bq_flush(&d->vb_out_s[i]);
    }
}

void ot_dsp_process(ot_dsp *d, float *lr, int frames) {
    while (frames > 0) {
        const int n = frames < OT_CHUNK ? frames : OT_CHUNK;
        const float target = d->active ? 1.0f : 0.0f;
        if (d->wet == target) {
            if (d->active) run_chain(d, lr, n);
        } else {
            /* Crossfade between the untouched input and the processed signal. */
            memcpy(d->dry, lr, (size_t)n * 2 * sizeof(float));
            run_chain(d, lr, n);
            float w = d->wet;
            const float step = d->active ? d->wet_step : -d->wet_step;
            for (int i = 0; i < n; i++) {
                w += step;
                w = w > 1.0f ? 1.0f : (w < 0.0f ? 0.0f : w);
                lr[2 * i] = d->dry[2 * i] + w * (lr[2 * i] - d->dry[2 * i]);
                lr[2 * i + 1] = d->dry[2 * i + 1] + w * (lr[2 * i + 1] - d->dry[2 * i + 1]);
            }
            d->wet = w;
        }
        lr += 2 * n;
        frames -= n;
    }
}
