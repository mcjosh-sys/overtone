/*
 * Headphone virtualizer: stereo to two virtual speakers in a room, as a 2x2 convolution
 * (each speaker to each ear) with the filters in data/hrtf.bin (made by
 * tools/make-hrtf.py from the SADIE II database, University of York, Apache-2.0).
 *
 * Uniformly partitioned overlap-save convolution: blocks of OT_VZ_B frames, FFT size
 * 2 * OT_VZ_B, so the wet signal is OT_VZ_B frames late. Each filter is cut into
 * partitions of OT_VZ_B taps whose spectra are computed once (ot_vz_tables_init, on the
 * thread that creates the effect) and shared by every instance; each instance keeps the
 * spectra of its recent input blocks (the frequency-domain delay line).
 */
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "overtone.h"

#if defined(__ARM_NEON) && defined(__ARM_FEATURE_FMA) && !defined(OT_NO_NEON)
#define VZ_NEON 1
#include <arm_neon.h>
#else
#define VZ_NEON 0
#endif

#define B OT_VZ_B
#define N OT_VZ_N
#define M (N / 2) /* complex FFT size behind the real FFT */
#define S OT_VZ_STRIDE

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc23-extensions"
static const unsigned char k_blob[] __attribute__((aligned(16))) = {
#embed "../data/hrtf.bin"
};
#pragma clang diagnostic pop

/* ---- FFT ---- */

static float g_tw_re[M], g_tw_im[M];         /* per stage of half size h: e^(-pi i j / h) at h + j */
static float g_rt_re[M + 1], g_rt_im[M + 1]; /* e^(-2 pi i k / N), for the real-FFT split */
static uint16_t g_rev[M];

static void fft_init(void) {
    const double pi = 3.14159265358979323846;
    for (int h = 1; h < M; h <<= 1) {
        for (int j = 0; j < h; j++) {
            g_tw_re[h + j] = (float)cos(-pi * j / h);
            g_tw_im[h + j] = (float)sin(-pi * j / h);
        }
    }
    for (int k = 0; k <= M; k++) {
        g_rt_re[k] = (float)cos(-2.0 * pi * k / N);
        g_rt_im[k] = (float)sin(-2.0 * pi * k / N);
    }
    int bits = 0;
    while ((1 << bits) < M) bits++;
    for (int i = 0; i < M; i++) {
        int r = 0;
        for (int b = 0; b < bits; b++)
            if (i & (1 << b)) r |= 1 << (bits - 1 - b);
        g_rev[i] = (uint16_t)r;
    }
}

/* Forward complex FFT of M points, in place, radix 2. */
static void cfft(float *re, float *im) {
    for (int i = 0; i < M; i++) {
        const int j = g_rev[i];
        if (i < j) {
            float t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    /* Stages of half size 1 and 2 need no multiplies (twiddles 1 and -i). */
    for (int a = 0; a < M; a += 2) {
        const float tr = re[a + 1], ti = im[a + 1];
        re[a + 1] = re[a] - tr;
        im[a + 1] = im[a] - ti;
        re[a] += tr;
        im[a] += ti;
    }
    for (int a = 0; a < M; a += 4) {
        float tr = re[a + 2], ti = im[a + 2];
        re[a + 2] = re[a] - tr;
        im[a + 2] = im[a] - ti;
        re[a] += tr;
        im[a] += ti;
        tr = im[a + 3]; /* (re + i im) * -i */
        ti = -re[a + 3];
        re[a + 3] = re[a + 1] - tr;
        im[a + 3] = im[a + 1] - ti;
        re[a + 1] += tr;
        im[a + 1] += ti;
    }
    for (int h = 4; h < M; h <<= 1) {
        const float *wre = g_tw_re + h, *wim = g_tw_im + h;
        for (int i = 0; i < M; i += 2 * h) {
#if VZ_NEON
            for (int j = 0; j < h; j += 4) {
                float *ar = re + i + j, *ai = im + i + j, *br = ar + h, *bi = ai + h;
                const float32x4_t wr = vld1q_f32(wre + j), wi = vld1q_f32(wim + j);
                const float32x4_t xr = vld1q_f32(br), xi = vld1q_f32(bi);
                const float32x4_t tr = vfmsq_f32(vmulq_f32(xr, wr), xi, wi);
                const float32x4_t ti = vfmaq_f32(vmulq_f32(xr, wi), xi, wr);
                const float32x4_t yr = vld1q_f32(ar), yi = vld1q_f32(ai);
                vst1q_f32(br, vsubq_f32(yr, tr));
                vst1q_f32(bi, vsubq_f32(yi, ti));
                vst1q_f32(ar, vaddq_f32(yr, tr));
                vst1q_f32(ai, vaddq_f32(yi, ti));
            }
#else
            for (int j = 0; j < h; j++) {
                const int a = i + j, b = a + h;
                const float tr = re[b] * wre[j] - im[b] * wim[j], ti = re[b] * wim[j] + im[b] * wre[j];
                re[b] = re[a] - tr;
                im[b] = im[a] - ti;
                re[a] += tr;
                im[a] += ti;
            }
#endif
        }
    }
}

/* Real FFT of N points to M + 1 bins: X[k] = E[k] + W^k O[k], with E and O the FFTs of
 * the even and odd samples, both read off one complex FFT of z[n] = x[2n] + i x[2n+1]. */
static void rfft(const float *x, float *xr, float *xi) {
    float zr[M], zi[M];
    for (int k = 0; k < M; k++) {
        zr[k] = x[2 * k];
        zi[k] = x[2 * k + 1];
    }
    cfft(zr, zi);
    for (int k = 0; k <= M; k++) {
        const int k1 = k & (M - 1), k2 = (M - k) & (M - 1);
        const float ar = zr[k1], ai = zi[k1], br = zr[k2], bi = -zi[k2];
        const float er = 0.5f * (ar + br), ei = 0.5f * (ai + bi);
        const float qr = 0.5f * (ai - bi), qi = -0.5f * (ar - br); /* -i (Z - conj Z') / 2 */
        xr[k] = er + qr * g_rt_re[k] - qi * g_rt_im[k];
        xi[k] = ei + qr * g_rt_im[k] + qi * g_rt_re[k];
    }
}

/* Inverse of rfft, unnormalised: returns N times the signal. */
static void irfft(const float *xr, const float *xi, float *x) {
    float zr[M], zi[M];
    for (int k = 0; k < M; k++) {
        const float ar = xr[k], ai = xi[k], br = xr[M - k], bi = -xi[M - k];
        const float er = ar + br, ei = ai + bi;                 /* 2 E[k] */
        const float dr = ar - br, di = ai - bi;                 /* 2 W^k O[k] */
        const float wr = g_rt_re[k], wi = -g_rt_im[k];          /* conj W^k */
        const float or_ = dr * wr - di * wi, oi = dr * wi + di * wr;
        /* Z = E + i O, conjugated for the inverse-by-forward trick */
        zr[k] = er - oi;
        zi[k] = -(ei + or_);
    }
    cfft(zr, zi);
    for (int k = 0; k < M; k++) {
        x[2 * k] = zr[k];
        x[2 * k + 1] = -zi[k];
    }
}

/* ---- filter tables ---- */

#define MAX_TABLES 16
static ot_vz_table g_tables[MAX_TABLES];
static int g_ntables;
static atomic_int g_ready;
static pthread_once_t g_once = PTHREAD_ONCE_INIT;

static uint32_t rd32(const unsigned char *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void tables_build(void) {
    fft_init();
    const size_t size = sizeof(k_blob);
    if (size < 12 || memcmp(k_blob, "OTVZ", 4) != 0 || rd32(k_blob + 4) != 1) return;
    const uint32_t count = rd32(k_blob + 8);
    if (count > MAX_TABLES || 12 + 16 * (size_t)count > size) return;
    const unsigned char *data = k_blob + 12 + 16 * count;
    const size_t floats = (size - 12 - 16 * count) / 4;
    float *seg = malloc(N * sizeof(float));
    if (seg == NULL) return;
    for (uint32_t i = 0; i < count; i++) {
        const unsigned char *e = k_blob + 12 + 16 * i;
        const uint32_t preset = rd32(e), rate = rd32(e + 4), taps = rd32(e + 8), off = rd32(e + 12);
        if (taps == 0 || taps > (uint32_t)OT_VZ_MAXP * B || off > floats || 4 * (size_t)taps > floats - off)
            continue;
        const int parts = (int)((taps + B - 1) / B);
        float *spec = calloc((size_t)parts * OT_VZ_GROUPS * 32, sizeof(float));
        if (spec == NULL) continue;
        for (int f = 0; f < 4; f++) {
            for (int p = 0; p < parts; p++) {
                float r[S] = {0}, m[S] = {0};
                memset(seg, 0, N * sizeof(float));
                const uint32_t first = (uint32_t)p * B, n = taps - first < B ? taps - first : B;
                memcpy(seg, data + 4 * ((size_t)off + (size_t)f * taps + first), n * sizeof(float));
                rfft(seg, r, m);
                for (int k = 0; k <= M; k++) { /* fold in the inverse FFT's 1/N */
                    float *g = spec + ((size_t)p * OT_VZ_GROUPS + k / 4) * 32 + f * 8 + k % 4;
                    g[0] = r[k] * (1.0f / N);
                    g[4] = m[k] * (1.0f / N);
                }
            }
        }
        g_tables[g_ntables++] = (ot_vz_table){(int)preset, (int)rate, parts, (int)taps,
                                              data + 4 * (size_t)off, spec};
    }
    free(seg);
    atomic_store_explicit(&g_ready, 1, memory_order_release);
}

void ot_vz_tables_init(void) {
    pthread_once(&g_once, tables_build);
}

const ot_vz_table *ot_vz_find(int preset, int rate) {
    if (preset <= OT_VZ_OFF || !atomic_load_explicit(&g_ready, memory_order_acquire)) return NULL;
    for (int i = 0; i < g_ntables; i++)
        if (g_tables[i].preset == preset && g_tables[i].rate == rate) return &g_tables[i];
    return NULL;
}

int ot_vz_copy_filter(const ot_vz_table *t, int f, float *out, int max) {
    if (t == NULL || f < 0 || f > 3) return 0;
    const int n = t->taps < max ? t->taps : max;
    memcpy(out, (const unsigned char *)t->src + 4 * (size_t)f * t->taps, (size_t)n * sizeof(float));
    return n;
}

/* ---- processing ---- */

static void vz_clear(ot_dsp *d) {
    memset(d->vz_in, 0, sizeof(d->vz_in));
    memset(d->vz_out, 0, sizeof(d->vz_out));
    memset(d->vz_fdl, 0, sizeof(d->vz_fdl));
    d->vz_pos = 0;
    d->vz_head = 0;
}

void ot_vz_reset(ot_dsp *d) {
    d->vz_tab = d->vz_next;
    d->vz_mix = d->vz_tab ? 1.0f : 0.0f;
    vz_clear(d);
}

/* Both ears' spectra for one block, in vz_acc: for every bin, the sum over partitions p of
 *   left ear  = X_L[slot p] H_LL[p] + X_R[slot p] H_RL[p]
 *   right ear = X_L[slot p] H_LR[p] + X_R[slot p] H_RR[p]
 * One partition at a time, so filter spectra and inputs stream through the cache in order
 * (the little cores' prefetcher needs that); each input load feeds two filters. */
static void vz_accumulate(ot_dsp *d, const float *const *slots) {
    const ot_vz_table *t = d->vz_tab;
    memset(d->vz_acc, 0, sizeof(d->vz_acc));
    const float *h = t->spec;
    for (int p = 0; p < t->parts; p++) {
        const float *x = slots[p];
        for (int g = 0; g < OT_VZ_GROUPS; g++, h += 32, x += 16) {
            float *a = d->vz_acc[g];
#if VZ_NEON
            const float32x4_t xlr = vld1q_f32(x), xli = vld1q_f32(x + 4);
            const float32x4_t xrr = vld1q_f32(x + 8), xri = vld1q_f32(x + 12);
            float32x4_t lr = vld1q_f32(a), li = vld1q_f32(a + 4);
            float32x4_t rr = vld1q_f32(a + 8), ri = vld1q_f32(a + 12);
            float32x4_t hr = vld1q_f32(h), hi = vld1q_f32(h + 4); /* LL */
            lr = vfmaq_f32(lr, xlr, hr); lr = vfmsq_f32(lr, xli, hi);
            li = vfmaq_f32(li, xlr, hi); li = vfmaq_f32(li, xli, hr);
            hr = vld1q_f32(h + 8); hi = vld1q_f32(h + 12); /* LR */
            rr = vfmaq_f32(rr, xlr, hr); rr = vfmsq_f32(rr, xli, hi);
            ri = vfmaq_f32(ri, xlr, hi); ri = vfmaq_f32(ri, xli, hr);
            hr = vld1q_f32(h + 16); hi = vld1q_f32(h + 20); /* RL */
            lr = vfmaq_f32(lr, xrr, hr); lr = vfmsq_f32(lr, xri, hi);
            li = vfmaq_f32(li, xrr, hi); li = vfmaq_f32(li, xri, hr);
            hr = vld1q_f32(h + 24); hi = vld1q_f32(h + 28); /* RR */
            rr = vfmaq_f32(rr, xrr, hr); rr = vfmsq_f32(rr, xri, hi);
            ri = vfmaq_f32(ri, xrr, hi); ri = vfmaq_f32(ri, xri, hr);
            vst1q_f32(a, lr);
            vst1q_f32(a + 4, li);
            vst1q_f32(a + 8, rr);
            vst1q_f32(a + 12, ri);
#else
            for (int k = 0; k < 4; k++) {
                const float xlr = x[k], xli = x[4 + k], xrr = x[8 + k], xri = x[12 + k];
                a[k] += xlr * h[k] - xli * h[4 + k] + xrr * h[16 + k] - xri * h[20 + k];
                a[4 + k] += xlr * h[4 + k] + xli * h[k] + xrr * h[20 + k] + xri * h[16 + k];
                a[8 + k] += xlr * h[8 + k] - xli * h[12 + k] + xrr * h[24 + k] - xri * h[28 + k];
                a[12 + k] += xlr * h[12 + k] + xli * h[8 + k] + xrr * h[28 + k] + xri * h[24 + k];
            }
#endif
        }
    }
}

static void vz_block(ot_dsp *d) {
    const int parts = d->vz_tab->parts, h = d->vz_head;
    float xr[S], xi[S];
    float *slot = d->vz_fdl[h][0];
    for (int c = 0; c < 2; c++) {
        rfft(d->vz_in[c], xr, xi);
        for (int k = 0; k <= M; k++) {
            slot[(k / 4) * 16 + c * 8 + k % 4] = xr[k];
            slot[(k / 4) * 16 + c * 8 + 4 + k % 4] = xi[k];
        }
        memmove(d->vz_in[c], d->vz_in[c] + B, B * sizeof(float));
    }
    const float *slots[OT_VZ_MAXP];
    for (int p = 0; p < parts; p++) slots[p] = d->vz_fdl[h - p >= 0 ? h - p : h - p + parts][0];
    vz_accumulate(d, slots);
    for (int c = 0; c < 2; c++) {
        for (int k = 0; k <= M; k++) {
            xr[k] = d->vz_acc[k / 4][c * 8 + k % 4];
            xi[k] = d->vz_acc[k / 4][c * 8 + 4 + k % 4];
        }
        irfft(xr, xi, d->vz_tmp);
        memcpy(d->vz_out[c], d->vz_tmp + B, B * sizeof(float));
    }
    d->vz_head = h + 1 < parts ? h + 1 : 0;
}

void ot_vz_run(ot_dsp *d, float *x, int n) {
    /* A different table (or off) waits for the fade-out, then starts clean. */
    if (d->vz_tab != d->vz_next && d->vz_mix <= 0.0f) {
        d->vz_tab = d->vz_next;
        vz_clear(d);
    }
    if (d->vz_tab == NULL) return;
    const float target = d->vz_tab == d->vz_next ? 1.0f : 0.0f;
    const float step = target > d->vz_mix ? d->vz_step : -d->vz_step;
    float mix = d->vz_mix;
    int i = 0;
    while (i < n) {
        const int k = n - i < B - d->vz_pos ? n - i : B - d->vz_pos;
        float *inl = d->vz_in[0] + B + d->vz_pos, *inr = d->vz_in[1] + B + d->vz_pos;
        const float *ol = d->vz_out[0] + d->vz_pos, *orr = d->vz_out[1] + d->vz_pos;
        float *p = x + 2 * i;
        if (mix == target && target == 1.0f) {
            for (int j = 0; j < k; j++) {
                inl[j] = p[2 * j];
                inr[j] = p[2 * j + 1];
                p[2 * j] = ol[j];
                p[2 * j + 1] = orr[j];
            }
        } else {
            for (int j = 0; j < k; j++) {
                const float l = p[2 * j], r = p[2 * j + 1];
                inl[j] = l;
                inr[j] = r;
                if (mix != target) mix = step > 0.0f ? fminf(mix + step, target) : fmaxf(mix + step, target);
                p[2 * j] = l + mix * (ol[j] - l);
                p[2 * j + 1] = r + mix * (orr[j] - r);
            }
        }
        d->vz_pos += k;
        i += k;
        if (d->vz_pos == B) {
            vz_block(d);
            d->vz_pos = 0;
        }
    }
    d->vz_mix = mix;
}
