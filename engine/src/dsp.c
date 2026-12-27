/*
 * Overtone DSP chain. Spike version: a smoothed gain stage only.
 * Buffers are interleaved stereo float, processed in place.
 */
#include <math.h>

#include "overtone.h"

static float db_to_lin(float db) {
    return powf(10.0f, db / 20.0f);
}

void ot_dsp_reset(ot_dsp *d, float rate) {
    d->rate = rate > 0.0f ? rate : 48000.0f;
    d->gain_cur = 1.0f;
    d->gain_target = 1.0f;
}

void ot_dsp_apply_params(ot_dsp *d, const ot_params *p) {
    d->gain_target = p->enabled ? db_to_lin(p->gain_db) : 1.0f;
}

void ot_dsp_process(ot_dsp *d, float *lr, int frames) {
    /* One-pole smoothing, ~10 ms time constant, so gain changes never click. */
    const float k = 1.0f - expf(-1.0f / (0.010f * d->rate));
    float g = d->gain_cur;
    const float t = d->gain_target;
    for (int i = 0; i < frames; i++) {
        g += k * (t - g);
        lr[2 * i] *= g;
        lr[2 * i + 1] *= g;
    }
    d->gain_cur = g;
}
