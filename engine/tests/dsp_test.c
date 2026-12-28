/*
 * DSP and config unit tests: drives dsp.c and config.c directly with known
 * signals and checks measured gains against the designs.
 *   engine/tests/run.sh
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "overtone.h"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define FS 48000.0f
#define PI_D 3.14159265358979323846

static ot_dsp g_d; /* large; keep off the stack */

static float todb(float x) { return 20.0f * log10f(x > 1e-12f ? x : 1e-12f); }

/* Neutral settings with the limiter and auto preamp off, so gains are exact. */
static ot_settings plain(void) {
    ot_settings s;
    ot_settings_default(&s);
    s.auto_preamp = 0;
    s.limiter_on = 0;
    return s;
}

static void setup(const ot_settings *s, float rate) {
    ot_dsp_init(&g_d, rate);
    ot_dsp_configure(&g_d, s, 1);
}

/* Interleaved stereo sine; phase continues across calls through *ph. */
static void sine(float *x, int n, float f, float amp_l, float amp_r, float rate, double *ph) {
    for (int i = 0; i < n; i++) {
        float v = (float)sin(*ph);
        x[2 * i] = amp_l * v;
        x[2 * i + 1] = amp_r * v;
        *ph += 2.0 * PI_D * f / rate;
    }
}

/* Amplitude of frequency f in channel ch (Goertzel over n frames). */
static float goertzel(const float *x, int n, int ch, float f, float rate) {
    double w = 2.0 * PI_D * f / rate, c = 2.0 * cos(w), s1 = 0, s2 = 0;
    for (int i = 0; i < n; i++) {
        double s0 = x[2 * i + ch] + c * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    double re = s1 - s2 * cos(w), im = s2 * sin(w);
    return (float)(2.0 * sqrt(re * re + im * im) / n);
}

enum { SETTLE = 24000, MEAS = 9600 };
static float g_buf[(SETTLE + MEAS) * 2];

/* Steady-state gain in dB at frequency f (stereo, same signal both sides). */
static float gain_at(float f, float rate, int ch) {
    double ph = 0;
    const float amp = 0.1f;
    sine(g_buf, SETTLE + MEAS, f, amp, amp, rate, &ph);
    ot_dsp_process(&g_d, g_buf, SETTLE + MEAS);
    return todb(goertzel(g_buf + SETTLE * 2, MEAS, ch, f, rate) / amp);
}

/* Same, for a side-only signal (L = -R): gain of the left channel. */
static float gain_at_side(float f) {
    double ph = 0;
    const float amp = 0.1f;
    sine(g_buf, SETTLE + MEAS, f, amp, -amp, FS, &ph);
    ot_dsp_process(&g_d, g_buf, SETTLE + MEAS);
    return todb(goertzel(g_buf + SETTLE * 2, MEAS, 0, f, FS) / amp);
}

static void near(float got, float want, float tol, const char *what) {
    CHECK(fabsf(got - want) <= tol, "%s: got %.3f want %.3f (+-%.3f)", what, got, want, tol);
}

/* ---- tests ---- */

static void test_identity(void) {
    ot_settings s = plain();
    setup(&s, FS);
    double ph = 0;
    sine(g_buf, 4800, 997.0f, 0.3f, -0.2f, FS, &ph);
    static float ref[4800 * 2];
    memcpy(ref, g_buf, sizeof(ref));
    ot_dsp_process(&g_d, g_buf, 4800);
    float err = 0;
    for (int i = 0; i < 4800 * 2; i++) err = fmaxf(err, fabsf(g_buf[i] - ref[i]));
    CHECK(err < 1e-6f, "neutral settings should be identity, err %g", err);
}

static void test_eq(void) {
    ot_settings s = plain();
    s.eq[0] = (ot_band){OT_BAND_PEAK, 1000.0f, 6.0f, 1.0f};
    setup(&s, FS);
    near(gain_at(1000.0f, FS, 0), 6.0f, 0.05f, "peak +6 at 1 kHz");
    near(gain_at(1000.0f, FS, 1), 6.0f, 0.05f, "peak +6 at 1 kHz, right");
    near(gain_at(60.0f, FS, 0), 0.0f, 0.2f, "peak far below");
    near(ot_dsp_response_db(&g_d, 1000.0f), 6.0f, 0.01f, "response at centre");

    s.eq[0] = (ot_band){OT_BAND_PEAK, 3000.0f, -9.0f, 2.0f};
    setup(&s, FS);
    near(gain_at(3000.0f, FS, 0), -9.0f, 0.05f, "peak -9 at 3 kHz");

    s.eq[0] = (ot_band){OT_BAND_LOWSHELF, 200.0f, 5.0f, 0.7071f};
    s.eq[1] = (ot_band){OT_BAND_HIGHSHELF, 6000.0f, -4.0f, 0.7071f};
    setup(&s, FS);
    near(gain_at(30.0f, FS, 0), 5.0f, 0.15f, "low shelf plateau");
    near(gain_at(18000.0f, FS, 0), -4.0f, 0.15f, "high shelf plateau");
    near(gain_at(1500.0f, FS, 0), 0.0f, 0.3f, "between shelves");

    s = plain();
    s.eq[4] = (ot_band){OT_BAND_LOWPASS, 2000.0f, 0.0f, 0.7071f};
    setup(&s, FS);
    near(gain_at(2000.0f, FS, 0), -3.01f, 0.1f, "lowpass -3 dB at fc");
    CHECK(gain_at(16000.0f, FS, 0) < -30.0f, "lowpass stopband");

    /* A band with 0 dB gain is skipped entirely. */
    s = plain();
    s.eq[2] = (ot_band){OT_BAND_PEAK, 1000.0f, 0.0f, 1.0f};
    setup(&s, FS);
    CHECK(g_d.n_eq == 0, "0 dB band should be skipped");
}

static void test_hpf(void) {
    ot_settings s = plain();
    s.hpf_hz = 100.0f;
    setup(&s, FS);
    near(gain_at(100.0f, FS, 0), -3.01f, 0.1f, "HPF -3 dB at corner");
    float g25 = gain_at(25.0f, FS, 0);
    CHECK(g25 < -45.0f, "HPF 24 dB/oct: two octaves down should be < -45 dB, got %.1f", g25);
    near(gain_at(2000.0f, FS, 0), 0.0f, 0.05f, "HPF passband");
}

static void test_bass_shelf(void) {
    ot_settings s = plain();
    s.bass_mode = OT_BASS_SHELF;
    s.bass_freq = 100.0f;
    s.bass_gain = 6.0f;
    setup(&s, FS);
    near(gain_at(25.0f, FS, 0), 6.0f, 0.3f, "bass shelf plateau");
    near(gain_at(3000.0f, FS, 0), 0.0f, 0.1f, "bass shelf leaves mids");
}

static void test_auto_preamp(void) {
    ot_settings s = plain();
    s.auto_preamp = 1;
    s.eq[0] = (ot_band){OT_BAND_PEAK, 1000.0f, 8.0f, 1.0f};
    setup(&s, FS);
    near(todb(g_d.pre_target), -4.0f, 0.05f, "auto preamp is half the boost");
    near(gain_at(1000.0f, FS, 0), 4.0f, 0.1f, "net gain with auto preamp");
    s.preamp_db = -2.0f;
    setup(&s, FS);
    near(todb(g_d.pre_target), -6.0f, 0.05f, "manual preamp adds");
    /* Cuts only: no headroom needed. */
    s = plain();
    s.auto_preamp = 1;
    s.eq[0] = (ot_band){OT_BAND_PEAK, 1000.0f, -8.0f, 1.0f};
    setup(&s, FS);
    near(todb(g_d.pre_target), 0.0f, 0.01f, "auto preamp ignores cuts");
}

static void test_limiter(void) {
    ot_settings s = plain();
    s.limiter_on = 1;
    s.limiter_db = -1.0f;
    setup(&s, FS);
    /* Loud: +6 dBFS sine. */
    double ph = 0;
    const int n = SETTLE + MEAS;
    sine(g_buf, n, 440.0f, 2.0f, 2.0f, FS, &ph);
    ot_dsp_process(&g_d, g_buf, n);
    float pk = 0;
    for (int i = 0; i < n * 2; i++) pk = fmaxf(pk, fabsf(g_buf[i]));
    CHECK(pk <= powf(10.0f, -1.0f / 20.0f) + 1e-6f, "limiter ceiling: peak %.4f", pk);
    float gr = ot_dsp_take_gr_db(&g_d);
    near(gr, 7.0f, 0.3f, "gain reduction for +6 dBFS into -1 dB");
    near(ot_dsp_take_gr_db(&g_d), 0.0f, 0.0f, "gr resets after take");
    /* Steady state should be clean (not clipped): measure 3rd harmonic. */
    float h1 = goertzel(g_buf + 24000 * 2, 9600, 0, 440.0f, FS);
    float h3 = goertzel(g_buf + 24000 * 2, 9600, 0, 1320.0f, FS);
    CHECK(todb(h3 / h1) < -40.0f, "limited sine should be clean, h3 %.1f dB", todb(h3 / h1));

    /* Quiet: unchanged apart from the look-ahead delay. */
    setup(&s, FS);
    ph = 0;
    static float ref[4800 * 2];
    sine(ref, 4800, 440.0f, 0.5f, -0.25f, FS, &ph);
    memcpy(g_buf, ref, sizeof(ref));
    ot_dsp_process(&g_d, g_buf, 4800);
    int dly = g_d.lim_len;
    near((float)dly, 72.0f, 0.0f, "look-ahead is 1.5 ms");
    float err = 0;
    for (int i = dly; i < 4800; i++) {
        err = fmaxf(err, fabsf(g_buf[2 * i] - ref[2 * (i - dly)]));
        err = fmaxf(err, fabsf(g_buf[2 * i + 1] - ref[2 * (i - dly) + 1]));
    }
    CHECK(err < 1e-6f, "quiet signal through limiter: err %g", err);

    /* A single-sample spike must not get through. */
    setup(&s, FS);
    memset(g_buf, 0, 2000 * 2 * sizeof(float));
    g_buf[2 * 1000] = 4.0f;
    g_buf[2 * 1000 + 1] = -3.0f;
    ot_dsp_process(&g_d, g_buf, 2000);
    pk = 0;
    for (int i = 0; i < 2000 * 2; i++) pk = fmaxf(pk, fabsf(g_buf[i]));
    CHECK(pk <= powf(10.0f, -1.0f / 20.0f) + 1e-6f, "spike limited: %.4f", pk);
}

static void test_width(void) {
    ot_settings s = plain();
    s.width = 0.0f;
    setup(&s, FS);
    double ph = 0;
    sine(g_buf, 4800, 1000.0f, 0.5f, -0.1f, FS, &ph);
    ot_dsp_process(&g_d, g_buf, 4800);
    float err = 0;
    for (int i = 0; i < 4800; i++) err = fmaxf(err, fabsf(g_buf[2 * i] - g_buf[2 * i + 1]));
    CHECK(err < 1e-6f, "width 0 should be mono, err %g", err);

    /* Width 200%: side doubles at high frequencies, bass side stays near unity. */
    s.width = 2.0f;
    setup(&s, FS);
    float g_hi = gain_at_side(4000.0f);
    float g_lo = gain_at_side(40.0f);
    near(g_hi, 6.0f, 0.3f, "width 200 doubles side at 4 kHz");
    CHECK(g_lo < 1.5f, "width keeps bass side near unity, got %.2f dB", g_lo);

    /* Mid is untouched by width. */
    near(gain_at(1000.0f, FS, 0), 0.0f, 0.01f, "width leaves mid");
}

static void test_crossfeed(void) {
    ot_settings s = plain();
    s.crossfeed = OT_XFEED_DEFAULT;
    setup(&s, FS);
    /* Mono stays mono and keeps its level at low frequencies. */
    double ph = 0;
    sine(g_buf, SETTLE + MEAS, 100.0f, 0.2f, 0.2f, FS, &ph);
    ot_dsp_process(&g_d, g_buf, SETTLE + MEAS);
    float err = 0;
    for (int i = 0; i < SETTLE + MEAS; i++) err = fmaxf(err, fabsf(g_buf[2 * i] - g_buf[2 * i + 1]));
    CHECK(err < 1e-6f, "crossfeed keeps mono mono, err %g", err);
    near(todb(goertzel(g_buf + SETTLE * 2, MEAS, 0, 100.0f, FS) / 0.2f), 0.0f, 0.3f,
         "crossfeed mono level at 100 Hz");

    /* Hard left: the right ear hears the bass about 4.5 dB down, little of the treble. */
    ot_dsp_init(&g_d, FS);
    ot_dsp_configure(&g_d, &s, 1);
    ph = 0;
    sine(g_buf, SETTLE + MEAS, 100.0f, 0.2f, 0.0f, FS, &ph);
    ot_dsp_process(&g_d, g_buf, SETTLE + MEAS);
    float l = goertzel(g_buf + SETTLE * 2, MEAS, 0, 100.0f, FS);
    float r = goertzel(g_buf + SETTLE * 2, MEAS, 1, 100.0f, FS);
    near(todb(r / l), -4.5f, 0.6f, "crossfeed bass feed level");
    ph = 0;
    sine(g_buf, SETTLE + MEAS, 8000.0f, 0.2f, 0.0f, FS, &ph);
    ot_dsp_process(&g_d, g_buf, SETTLE + MEAS);
    l = goertzel(g_buf + SETTLE * 2, MEAS, 0, 8000.0f, FS);
    r = goertzel(g_buf + SETTLE * 2, MEAS, 1, 8000.0f, FS);
    CHECK(todb(r / l) < -15.0f, "crossfeed treble feed should be small, got %.1f dB", todb(r / l));
}

static void test_virtual_bass(void) {
    ot_settings s = plain();
    s.bass_mode = OT_BASS_VIRTUAL;
    s.vb_cutoff = 150.0f;
    s.vb_amount = 1.0f;
    setup(&s, FS);
    double ph = 0;
    const float f = 60.0f, amp = 0.2f;
    sine(g_buf, SETTLE + MEAS, f, amp, amp, FS, &ph);
    ot_dsp_process(&g_d, g_buf, SETTLE + MEAS);
    const float *m = g_buf + SETTLE * 2;
    float h2 = todb(goertzel(m, MEAS, 0, 2 * f, FS) / amp);
    float h3 = todb(goertzel(m, MEAS, 0, 3 * f, FS) / amp);
    float h4 = todb(goertzel(m, MEAS, 0, 4 * f, FS) / amp);
    printf("virtual bass harmonics re fundamental: h2 %.1f h3 %.1f h4 %.1f dB\n", h2, h3, h4);
    CHECK(h2 > -20.0f && h3 > -20.0f && h4 > -30.0f, "harmonics present");
    CHECK(h2 < 3.0f && h3 < 3.0f, "harmonics not louder than the fundamental");
    near(todb(goertzel(m, MEAS, 0, f, FS) / amp), 0.0f, 1.5f, "fundamental kept");

    /* Linear in level: -20 dB in, harmonics -20 dB. */
    setup(&s, FS);
    ph = 0;
    sine(g_buf, SETTLE + MEAS, f, amp * 0.1f, amp * 0.1f, FS, &ph);
    ot_dsp_process(&g_d, g_buf, SETTLE + MEAS);
    float q3 = todb(goertzel(g_buf + SETTLE * 2, MEAS, 0, 3 * f, FS) / amp);
    near(q3, h3 - 20.0f, 0.5f, "harmonic level tracks the input");

    /* Above the cutoff nothing is added. */
    setup(&s, FS);
    near(gain_at(1000.0f, FS, 0), 0.0f, 0.05f, "virtual bass leaves 1 kHz alone");
}

static void test_loudness(void) {
    ot_settings s = plain();
    s.loudness = 1.0f;
    setup(&s, FS);
    ot_dsp_set_volume(&g_d, 1.0f);
    near(gain_at(30.0f, FS, 0), 0.0f, 0.05f, "loudness flat at full volume");
    ot_dsp_set_volume(&g_d, 0.1f); /* -20 dB: +6 dB low shelf, +2 dB high shelf */
    near(gain_at(20.0f, FS, 0), 6.0f, 0.4f, "loudness bass lift at -20 dB");
    near(gain_at(20000.0f * 0.9f, FS, 0), 2.0f, 0.3f, "loudness treble lift at -20 dB");
    ot_dsp_set_volume(&g_d, 0.001f); /* -60 dB: capped */
    near(gain_at(20.0f, FS, 0), 12.0f, 0.6f, "loudness bass cap");
    s.loudness = 0.5f;
    setup(&s, FS);
    ot_dsp_set_volume(&g_d, 0.1f);
    near(gain_at(20.0f, FS, 0), 3.0f, 0.3f, "loudness amount scales");
}

static void test_bypass_fade(void) {
    ot_settings s = plain();
    s.preamp_db = -6.0f;
    setup(&s, FS);
    CHECK(g_d.wet == 1.0f && fabsf(todb(g_d.pre_gain) + 6.0f) < 0.01f, "first configure: no fade");
    for (int i = 0; i < 4800 * 2; i++) g_buf[i] = 0.5f;
    ot_dsp_process(&g_d, g_buf, 4800);
    near(g_buf[2 * 4799], 0.5f * powf(10.0f, -6.0f / 20.0f), 1e-4f, "active level");

    ot_settings b = s;
    b.bypass = 1;
    ot_dsp_configure(&g_d, &b, 1);
    for (int i = 0; i < 4800 * 2; i++) g_buf[i] = 0.5f;
    ot_dsp_process(&g_d, g_buf, 4800);
    float jump = 0;
    for (int i = 1; i < 4800; i++) jump = fmaxf(jump, fabsf(g_buf[2 * i] - g_buf[2 * i - 2]));
    CHECK(jump < 0.001f, "fade should be smooth, max step %g", jump);
    near(g_buf[2 * 959], 0.5f, 0.002f, "faded to dry after 20 ms");
    near(g_buf[2 * 4799], 0.5f, 0.0f, "bypass is exact");
    CHECK(g_d.wet == 0.0f, "wet reaches 0");

    /* Global switch off behaves like bypass. */
    setup(&s, FS);
    ot_dsp_configure(&g_d, &s, 0);
    CHECK(!g_d.active, "global off bypasses");
}

static void test_denormals(void) {
    ot_settings s = plain();
    s.eq[0] = (ot_band){OT_BAND_PEAK, 50.0f, 12.0f, 8.0f};
    s.hpf_hz = 20.0f;
    s.crossfeed = OT_XFEED_JMEIER;
    s.width = 1.5f;
    s.bass_mode = OT_BASS_VIRTUAL;
    s.vb_amount = 1.0f;
    setup(&s, FS);
    memset(g_buf, 0, sizeof(g_buf));
    g_buf[0] = 1.0f;
    ot_dsp_process(&g_d, g_buf, SETTLE + MEAS);
    for (int k = 0; k < 40; k++) {
        memset(g_buf, 0, sizeof(g_buf));
        ot_dsp_process(&g_d, g_buf, SETTLE + MEAS);
    }
    const ot_bq_state *e = &g_d.eq_s[0];
    CHECK(e->z1[0] == 0.0f && e->z2[0] == 0.0f && g_d.hpf_s[1].z1[0] == 0.0f &&
              g_d.xf_lo[0] == 0.0f && g_d.side_lp_z == 0.0f && g_d.vb_env == 0.0f,
          "states should flush to zero in silence");
}

static void noise(float *x, int n, float amp, unsigned *seed) {
    for (int i = 0; i < 2 * n; i++) {
        *seed = *seed * 1664525u + 1013904223u;
        x[i] = amp * (float)((int)(*seed >> 8) - (1 << 23)) / (float)(1 << 23);
    }
}

/* The biquad cascade (which pairs sections on NEON) against a double-precision run of
 * the same coefficients, for odd and even section counts, and the same input split
 * into odd-sized blocks must give bit-identical output. */
static void test_cascade(void) {
    enum { LEN = 9600 };
    static float in[LEN * 2], out[LEN * 2];
    for (int bands = 9; bands <= 10; bands++) {
        ot_settings s = plain();
        for (int i = 0; i < bands; i++)
            s.eq[i] = (ot_band){i % 3 == 0 ? OT_BAND_LOWSHELF : (i % 3 == 1 ? OT_BAND_PEAK : OT_BAND_HIGHSHELF),
                                40.0f * powf(1.9f, (float)i), (i & 1) ? 4.0f : -3.0f, 0.8f + 0.3f * (float)i};
        setup(&s, FS);
        CHECK(g_d.n_eq == bands, "%d bands active", bands);
        unsigned seed = 7;
        noise(in, LEN, 0.25f, &seed);

        /* Double reference with the engine's own (float) coefficients. */
        double z1[OT_EQ_BANDS][2] = {{0}}, z2[OT_EQ_BANDS][2] = {{0}}, err = 0, pk = 0;
        memcpy(out, in, sizeof(in));
        ot_dsp_process(&g_d, out, LEN);
        for (int i = 0; i < LEN; i++)
            for (int ch = 0; ch < 2; ch++) {
                double v = in[2 * i + ch];
                for (int k = 0; k < bands; k++) {
                    const ot_bq_coef *c = &g_d.eq_c[g_d.eq_map[k]];
                    const double y = c->b0 * v + z1[k][ch];
                    z1[k][ch] = c->b1 * v - c->a1 * y + z2[k][ch];
                    z2[k][ch] = c->b2 * v - c->a2 * y;
                    v = y;
                }
                err = fmax(err, fabs(out[2 * i + ch] - v));
                pk = fmax(pk, fabs(v));
            }
        CHECK(err < pk * 3e-4, "%d-section cascade off the double reference by %.1f dB", bands,
              20.0 * log10(err / pk));

        /* Same input, odd block sizes. */
        static float split[LEN * 2];
        memcpy(split, in, sizeof(in));
        setup(&s, FS);
        const int sizes[] = {1, 2, 3, 37, 255, 256, 257, 1000};
        int pos = 0, j = 0;
        while (pos < LEN) {
            int n = sizes[j++ % 8];
            if (n > LEN - pos) n = LEN - pos;
            ot_dsp_process(&g_d, split + 2 * pos, n);
            pos += n;
        }
        CHECK(memcmp(split, out, sizeof(out)) == 0, "%d sections: output depends on block size", bands);
    }

    /* The whole static chain (EQ, shelf, loudness, high-pass) split into blocks. */
    ot_settings s = plain();
    for (int i = 0; i < 4; i++) s.eq[i] = (ot_band){OT_BAND_PEAK, 100.0f * (float)(i + 1), 3.0f, 1.0f};
    s.bass_mode = OT_BASS_SHELF;
    s.bass_gain = 5.0f;
    s.loudness = 0.7f;
    s.hpf_hz = 60.0f;
    unsigned seed = 11;
    noise(in, LEN, 0.25f, &seed);
    memcpy(out, in, sizeof(in));
    setup(&s, FS);
    ot_dsp_set_volume(&g_d, 0.2f);
    ot_dsp_process(&g_d, out, LEN);
    setup(&s, FS);
    ot_dsp_set_volume(&g_d, 0.2f);
    for (int pos = 0, n = 1; pos < LEN; pos += n, n = n * 3 % 509 + 1) {
        if (n > LEN - pos) n = LEN - pos;
        ot_dsp_process(&g_d, in + 2 * pos, n);
    }
    CHECK(memcmp(in, out, sizeof(out)) == 0, "full chain: output depends on block size");
}

/* ---- virtualizer ---- */

enum { VZ_MAXTAPS = OT_VZ_MAXP * OT_VZ_B };
static float g_vzf[4][VZ_MAXTAPS];

static void vz_setup(int preset, float rate) {
    ot_settings s = plain();
    s.virtualizer = preset;
    setup(&s, rate);
}

static void test_virtualizer(void) {
    const int presets[] = {OT_VZ_STUDIO, OT_VZ_ROOM, OT_VZ_LIVE, OT_VZ_WARM};
    const float rates[] = {44100.0f, 48000.0f};
    static float buf[(VZ_MAXTAPS + 4 * OT_VZ_B) * 2];
    for (int pi = 0; pi < 4; pi++) {
        for (int ri = 0; ri < 2; ri++) {
            const int preset = presets[pi];
            const float rate = rates[ri];
            const ot_vz_table *t = ot_vz_find(preset, (int)rate);
            CHECK(t != NULL, "table for preset %d at %.0f Hz", preset, rate);
            if (t == NULL) continue;
            CHECK(t->parts == (t->taps + OT_VZ_B - 1) / OT_VZ_B && t->parts <= OT_VZ_MAXP, "partitions");
            for (int f = 0; f < 4; f++) CHECK(ot_vz_copy_filter(t, f, g_vzf[f], VZ_MAXTAPS) == t->taps, "copy");

            /* Impulses into each input at a block-aligned and an unaligned position: the output
             * is the two filters from that speaker, OT_VZ_B frames late, whatever the call sizes. */
            const int frames = t->taps + 3 * OT_VZ_B;
            const int offsets[] = {0, 1000 + 77};
            for (int oi = 0; oi < 2; oi++) {
                for (int in = 0; in < 2; in++) {
                    vz_setup(preset, rate);
                    CHECK(g_d.vz_tab == t && g_d.vz_mix == 1.0f, "starts wet");
                    memset(buf, 0, sizeof(buf));
                    buf[2 * offsets[oi] + in] = 1.0f;
                    for (int pos = 0, n = 1; pos < frames; pos += n, n = n * 7 % 601 + 1) {
                        if (n > frames - pos) n = frames - pos;
                        ot_dsp_process(&g_d, buf + 2 * pos, n);
                    }
                    double err = 0, pk = 0;
                    for (int i = 0; i < frames; i++) {
                        const int k = i - OT_VZ_B - offsets[oi];
                        for (int ear = 0; ear < 2; ear++) {
                            const double want = k >= 0 && k < t->taps ? g_vzf[2 * in + ear][k] : 0.0;
                            err = fmax(err, fabs(buf[2 * i + ear] - want));
                            pk = fmax(pk, fabs(want));
                        }
                    }
                    CHECK(err < 2e-5 * pk, "preset %d %.0f Hz: impulse into %d at %d off by %.1f dB", preset,
                          rate, in, offsets[oi], 20.0 * log10(err / pk + 1e-30));
                }
            }
        }
    }

    /* Noise against a direct 2x2 convolution in double (room, 48 kHz, first 3000 frames). */
    const ot_vz_table *t = ot_vz_find(OT_VZ_ROOM, 48000);
    if (t != NULL) {
        enum { LEN = 3000 };
        static float in[LEN * 2], out[LEN * 2];
        for (int f = 0; f < 4; f++) ot_vz_copy_filter(t, f, g_vzf[f], VZ_MAXTAPS);
        unsigned seed = 3;
        noise(in, LEN, 0.3f, &seed);
        memcpy(out, in, sizeof(in));
        vz_setup(OT_VZ_ROOM, 48000.0f);
        ot_dsp_process(&g_d, out, LEN);
        double err = 0, pk = 0;
        for (int i = OT_VZ_B; i < LEN; i++) {
            const int n = i - OT_VZ_B;
            for (int ear = 0; ear < 2; ear++) {
                double y = 0;
                for (int k = 0; k <= n && k < t->taps; k++)
                    y += in[2 * (n - k)] * (double)g_vzf[ear][k] + in[2 * (n - k) + 1] * (double)g_vzf[2 + ear][k];
                err = fmax(err, fabs(out[2 * i + ear] - y));
                pk = fmax(pk, fabs(y));
            }
        }
        CHECK(err < 1e-4 * pk, "noise vs direct convolution off by %.1f dB", 20.0 * log10(err / pk));

        /* A centred source keeps its tone: third-octave power averages of the mono response
         * stay near 0 dB from 100 Hz to 10 kHz. Warm keeps the head's darker frontal tone, so
         * above 6 kHz it has to be 1 to 8 dB down instead. */
        const float centres[] = {100, 250, 500, 1000, 2000, 4000, 8000, 10000};
        const int cpresets[] = {OT_VZ_ROOM, OT_VZ_LIVE, OT_VZ_WARM};
        for (int pi = 0; pi < 3; pi++) {
            const int preset = cpresets[pi];
            float worst = 0;
            for (int c = 0; c < 8; c++) {
                double p = 0;
                for (int j = -2; j <= 2; j++) {
                    const float f = centres[c] * powf(2.0f, (float)j / 15.0f);
                    vz_setup(preset, 48000.0f);
                    double ph = 0;
                    sine(g_buf, SETTLE + MEAS, f, 0.25f, 0.25f, 48000.0f, &ph);
                    ot_dsp_process(&g_d, g_buf, SETTLE + MEAS);
                    const float a = goertzel(g_buf + 2 * SETTLE, MEAS, 0, f, 48000.0f);
                    p += (double)(a / 0.25f) * (a / 0.25f) / 5.0;
                }
                const float db = 10.0f * log10f((float)p);
                if (preset == OT_VZ_WARM && centres[c] > 6000) {
                    CHECK(db < -1.0f && db > -8.0f, "%s: centre at %.0f Hz %+.1f dB", ot_vz_name(preset), centres[c], db);
                    continue;
                }
                if (fabsf(db) > fabsf(worst)) worst = db;
                CHECK(fabsf(db) < 4.0f, "%s: centre response at %.0f Hz: %+.1f dB", ot_vz_name(preset), centres[c], db);
            }
            printf("virtualizer: %s centre response within %+.1f dB (third-octave averages)\n", ot_vz_name(preset), worst);
        }

        /* Mono in: the direct sound is identical at both ears, the room isn't, so the
         * difference between the ears carries some energy but well below the sum. */
        memset(g_buf, 0, sizeof(g_buf));
        seed = 5;
        noise(g_buf, SETTLE, 0.3f, &seed);
        for (int i = 0; i < SETTLE; i++) g_buf[2 * i + 1] = g_buf[2 * i];
        vz_setup(OT_VZ_ROOM, 48000.0f);
        ot_dsp_process(&g_d, g_buf, SETTLE);
        double em = 0, es = 0;
        for (int i = 4800; i < SETTLE; i++) {
            const double m = g_buf[2 * i] + (double)g_buf[2 * i + 1], d = g_buf[2 * i] - (double)g_buf[2 * i + 1];
            em += m * m;
            es += d * d;
        }
        const double side_db = 10.0 * log10(es / em);
        CHECK(side_db > -30.0 && side_db < -3.0, "mono in: ear difference %.1f dB re the sum", side_db);
        printf("virtualizer: mono noise in, ear difference %.1f dB re the sum\n", side_db);
    }

    /* Switching: off fades to the exact dry signal; a preset change fades through dry. */
    vz_setup(OT_VZ_STUDIO, 48000.0f);
    ot_settings s = plain();
    s.virtualizer = OT_VZ_OFF;
    ot_dsp_configure(&g_d, &s, 1);
    double ph = 0;
    sine(g_buf, 4800, 700.0f, 0.4f, 0.2f, FS, &ph);
    ot_dsp_process(&g_d, g_buf, 2400);
    CHECK(g_d.vz_mix == 0.0f, "faded out after 50 ms (mix %.3f)", g_d.vz_mix);
    ot_dsp_process(&g_d, g_buf + 2 * 2400, 2400);
    CHECK(g_d.vz_tab == NULL, "switched off");
    ph = 0;
    sine(g_buf, 4800, 700.0f, 0.4f, 0.2f, FS, &ph);
    float tmp[4800 * 2];
    memcpy(tmp, g_buf, sizeof(tmp));
    ot_dsp_process(&g_d, g_buf, 4800);
    CHECK(memcmp(tmp, g_buf, sizeof(tmp)) == 0, "off is bit-exact dry");

    vz_setup(OT_VZ_STUDIO, 48000.0f);
    s.virtualizer = OT_VZ_ROOM;
    ot_dsp_configure(&g_d, &s, 1);
    float minmix = 1.0f;
    for (int b = 0; b < 40; b++) {
        ot_dsp_process(&g_d, g_buf, 120);
        minmix = fminf(minmix, g_d.vz_mix);
    }
    CHECK(minmix == 0.0f && g_d.vz_mix == 1.0f && g_d.vz_tab == ot_vz_find(OT_VZ_ROOM, 48000),
          "studio -> room fades through dry (min %.2f, now %.2f)", minmix, g_d.vz_mix);

    /* Unsupported rate: no table, crossfeed (if set) takes over. */
    s.crossfeed = OT_XFEED_DEFAULT;
    setup(&s, 96000.0f);
    CHECK(g_d.vz_next == NULL && g_d.vz_tab == NULL && g_d.xfeed_on, "96 kHz: virtualizer off, crossfeed on");
}

/* Every block at its limit, noise at 0 dBFS, several rates: finite and under the ceiling. */
static void test_stress(void) {
    const float rates[] = {44100.0f, 48000.0f, 96000.0f, 192000.0f};
    ot_settings s;
    ot_settings_default(&s);
    s.preamp_db = 12.0f;
    for (int i = 0; i < OT_EQ_BANDS; i++)
        s.eq[i] = (ot_band){OT_BAND_PEAK, 20.0f * powf(1000.0f, i / 9.0f), 15.0f, 10.0f};
    s.eq[9].type = OT_BAND_LOWPASS;
    s.bass_mode = OT_BASS_BOTH;
    s.bass_gain = 12.0f;
    s.vb_amount = 1.0f;
    s.vb_cutoff = 300.0f;
    s.width = 2.0f;
    s.crossfeed = OT_XFEED_JMEIER;
    s.loudness = 1.0f;
    s.hpf_hz = 400.0f;
    s.limiter_db = -3.0f;
    s.virtualizer = OT_VZ_ROOM; /* on at 44.1 and 48 kHz, no table at the others */
    unsigned seed = 1;
    for (int r = 0; r < 4; r++) {
        setup(&s, rates[r]);
        ot_dsp_set_volume(&g_d, 0.0f);
        float pk = 0;
        int finite = 1;
        for (int k = 0; k < 3; k++) {
            for (int i = 0; i < (SETTLE + MEAS) * 2; i++) {
                seed = seed * 1664525u + 1013904223u;
                g_buf[i] = (float)((int)(seed >> 8) - (1 << 23)) / (float)(1 << 23);
            }
            ot_dsp_process(&g_d, g_buf, SETTLE + MEAS);
            for (int i = 0; i < (SETTLE + MEAS) * 2; i++) {
                if (!isfinite(g_buf[i])) finite = 0;
                pk = fmaxf(pk, fabsf(g_buf[i]));
            }
        }
        CHECK(finite, "stress at %.0f Hz: non-finite output", rates[r]);
        CHECK(pk <= powf(10.0f, -3.0f / 20.0f) + 1e-6f, "stress at %.0f Hz: peak %.4f", rates[r], pk);
        CHECK(g_d.lim_len >= 1 && g_d.lim_len < OT_LIM_MAX, "limiter length %d", g_d.lim_len);
    }
}

/* Not a pass/fail test: how much of one core the full chain needs. */
static void bench(void) {
    ot_settings s;
    ot_settings_default(&s);
    for (int i = 0; i < OT_EQ_BANDS; i++)
        s.eq[i] = (ot_band){OT_BAND_PEAK, 31.25f * powf(2.0f, (float)i), 3.0f, 1.4f};
    s.bass_mode = OT_BASS_BOTH;
    s.bass_gain = 4.0f;
    s.vb_amount = 0.5f;
    s.hpf_hz = 80.0f;
    s.width = 1.3f;
    s.crossfeed = OT_XFEED_DEFAULT;
    s.loudness = 0.5f;
    setup(&s, FS);
    ot_dsp_set_volume(&g_d, 0.3f);
    double ph = 0;
    sine(g_buf, SETTLE + MEAS, 440.0f, 0.5f, 0.4f, FS, &ph);
    struct timespec t0, t1;
    const int blocks = 300; /* 1920-frame blocks: 12 s of audio */
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int b = 0; b < blocks; b++) ot_dsp_process(&g_d, g_buf + (b % 8) * 1920 * 2, 1920);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double secs = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) * 1e-9;
    double audio = blocks * 1920.0 / FS;
    printf("bench: every block on: %.1f us per 40 ms block, %.2f%% of one core\n",
           secs / blocks * 1e6, 100.0 * secs / audio);

    const int vzs[] = {OT_VZ_STUDIO, OT_VZ_ROOM}; /* live and warm cost the same as room */
    for (int v = 0; v < 2; v++) {
        s.virtualizer = vzs[v];
        setup(&s, FS);
        ot_dsp_set_volume(&g_d, 0.3f);
        clock_gettime(CLOCK_MONOTONIC, &t0);
        for (int b = 0; b < blocks; b++) ot_dsp_process(&g_d, g_buf + (b % 8) * 1920 * 2, 1920);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        secs = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) * 1e-9;
        printf("bench: with virtualizer %s instead of crossfeed: %.2f%% of one core\n",
               v ? "room" : "studio", 100.0 * secs / audio);
    }
}

/* ---- config ---- */

static int parse(const char *text, ot_config *c, char *err) {
    static char buf[8192];
    snprintf(buf, sizeof(buf), "%s", text);
    return ot_config_parse(buf, c, err, 128);
}

static void test_config(void) {
    ot_config c;
    char err[128] = "";

    CHECK(parse("", &c, err) == 0, "empty parses");
    CHECK(c.enabled == 1, "enabled by default");
    for (int i = 0; i < OT_CLASS_COUNT; i++) CHECK(c.cls[i].bypass, "missing section %d bypassed", i);

    const char *text =
        "version=1\n"
        "enabled=1\n"
        "[speaker]\n"
        "profile=bass\n"
        "name=Bass Boost\n"
        "bass=shelf\n"
        "bass_gain=6\n"
        "description=ignored\n"
        "future_key=whatever\n"
        "  # comment\n"
        "bass=virtual\n"
        "vb_amount=60\n"
        "hpf=150\n"
        "eq1=peak 1000 3 1.4\n"
        "eq3=highshelf 8000 -2\n"
        "eq10=lowpass 18000\n"
        "eq11=peak 100 3 1\n"
        "width=130\r\n"
        "limiter=off\n"
        "[headphone]\n"
        "crossfeed=cmoy\n"
        "virtualizer=room\n"
        "preamp=-40\n"
        "loudness=250\n"
        "limiter=5\n"
        "[mystery]\n"
        "preamp=-3\n"
        "[sco]\n"
        "bypass=1\n";
    CHECK(parse(text, &c, err) == 0, "full parse: %s", err);
    const ot_settings *sp = &c.cls[OT_CLASS_SPEAKER];
    CHECK(!sp->bypass, "speaker present, not bypassed");
    CHECK(strcmp(sp->profile, "bass") == 0 && strcmp(sp->name, "Bass Boost") == 0, "profile/name");
    CHECK(sp->bass_mode == OT_BASS_VIRTUAL, "later line wins");
    near(sp->bass_gain, 6.0f, 0, "bass_gain");
    near(sp->vb_amount, 0.6f, 1e-6f, "vb_amount percent");
    near(sp->hpf_hz, 150.0f, 0, "hpf");
    CHECK(sp->eq[0].type == OT_BAND_PEAK, "eq1 type");
    near(sp->eq[0].freq, 1000.0f, 0, "eq1 freq");
    near(sp->eq[0].gain, 3.0f, 0, "eq1 gain");
    near(sp->eq[0].q, 1.4f, 1e-6f, "eq1 q");
    CHECK(sp->eq[1].type == OT_BAND_OFF, "eq2 unset");
    CHECK(sp->eq[2].type == OT_BAND_HIGHSHELF, "eq3 type");
    near(sp->eq[2].gain, -2.0f, 0, "eq3 gain");
    near(sp->eq[2].q, 0.7071f, 1e-4f, "eq3 default q");
    CHECK(sp->eq[9].type == OT_BAND_LOWPASS, "eq10 lowpass without gain");
    near(sp->width, 1.3f, 1e-6f, "width with CRLF");
    CHECK(!sp->limiter_on, "limiter off");

    const ot_settings *hp = &c.cls[OT_CLASS_HEADPHONE];
    CHECK(hp->crossfeed == OT_XFEED_CMOY, "crossfeed");
    CHECK(hp->virtualizer == OT_VZ_ROOM, "virtualizer");
    CHECK(sp->virtualizer == OT_VZ_OFF, "virtualizer off by default");
    {
        ot_config c2;
        CHECK(parse("[headphone]\nvirtualizer=studio\n", &c2, err) == 0 &&
                  c2.cls[OT_CLASS_HEADPHONE].virtualizer == OT_VZ_STUDIO, "virtualizer=studio");
        CHECK(parse("[headphone]\nvirtualizer=hall\n", &c2, err) != 0, "unknown virtualizer rejected");
        CHECK(parse("[headphone]\nvirtualizer=live\n[bluetooth]\nvirtualizer=warm\n", &c2, err) == 0 &&
                  c2.cls[OT_CLASS_HEADPHONE].virtualizer == OT_VZ_LIVE &&
                  c2.cls[OT_CLASS_BLUETOOTH].virtualizer == OT_VZ_WARM && strcmp(ot_vz_name(OT_VZ_WARM), "warm") == 0,
              "virtualizer=live, warm");
        CHECK(parse("[speaker]\nvirtualizer=room\n[other]\nvirtualizer=room\n[bluetooth]\nvirtualizer=room\n"
                    "[sco]\nvirtualizer=studio\n", &c2, err) == 0 &&
                  c2.cls[OT_CLASS_SPEAKER].virtualizer == OT_VZ_OFF && c2.cls[OT_CLASS_OTHER].virtualizer == OT_VZ_OFF &&
                  c2.cls[OT_CLASS_BLUETOOTH].virtualizer == OT_VZ_ROOM && c2.cls[OT_CLASS_SCO].virtualizer == OT_VZ_STUDIO,
              "virtualizer: headphone outputs only");
    }
    near(hp->preamp_db, -24.0f, 0, "preamp clamped");
    near(hp->loudness, 1.0f, 0, "loudness clamped");
    CHECK(hp->limiter_on, "limiter on");
    near(hp->limiter_db, 0.0f, 0, "limiter clamped");
    near(hp->width, 1.0f, 0, "default width");
    CHECK(hp->auto_preamp == 1, "default auto preamp");

    CHECK(c.cls[OT_CLASS_SCO].bypass, "sco bypass");
    CHECK(c.cls[OT_CLASS_BLUETOOTH].bypass, "bluetooth missing: bypass");

    CHECK(parse("enabled=0\n[speaker]\n", &c, err) == 0 && c.enabled == 0, "enabled=0");

    /* A repeated section keeps what came before. */
    CHECK(parse("[speaker]\nbass_gain=4\n[headphone]\n[speaker]\nhpf=80\n", &c, err) == 0, "repeat");
    near(c.cls[0].bass_gain, 4.0f, 0, "repeated section keeps earlier keys");
    near(c.cls[0].hpf_hz, 80.0f, 0, "repeated section adds keys");

    /* Clamps */
    CHECK(parse("[speaker]\nhpf=5\neq2=peak 5 99 50\nbass_freq=1000\nvb_cutoff=10\nwidth=-5\n",
                &c, err) == 0, "clamps parse");
    near(c.cls[0].hpf_hz, 20.0f, 0, "hpf min");
    near(c.cls[0].eq[1].freq, 20.0f, 0, "eq freq min");
    near(c.cls[0].eq[1].gain, 15.0f, 0, "eq gain max");
    near(c.cls[0].eq[1].q, 10.0f, 0, "eq q max");
    near(c.cls[0].bass_freq, 250.0f, 0, "bass_freq max");
    near(c.cls[0].vb_cutoff, 60.0f, 0, "vb_cutoff min");
    near(c.cls[0].width, 0.0f, 0, "width min");
    CHECK(parse("[speaker]\nhpf=0\n", &c, err) == 0 && c.cls[0].hpf_hz == 0.0f, "hpf 0 is off");

    /* Errors leave *out alone and report the line. */
    ot_config keep;
    ot_config_default(&keep);
    keep.enabled = 7;
    c = keep;
    CHECK(parse("[speaker]\nbass=loud\n", &c, err) == -1 && strstr(err, "line 2"), "bad enum: %s", err);
    CHECK(c.enabled == 7, "failed parse leaves output untouched");
    CHECK(parse("[speaker\n", &c, err) == -1, "bad header");
    CHECK(parse("[speaker]\njunk\n", &c, err) == -1 && strstr(err, "missing"), "missing '='");
    CHECK(parse("[speaker]\npreamp=loud\n", &c, err) == -1, "bad number");
    CHECK(parse("[speaker]\npreamp=3dB\n", &c, err) == -1, "trailing junk in number");
    CHECK(parse("[speaker]\neq1=peak\n", &c, err) == -1, "eq without freq");
    CHECK(parse("[speaker]\neq1=wobble 100 1 1\n", &c, err) == -1, "eq bad type");
    CHECK(parse("[speaker]\npreamp=nan\n", &c, err) == 0 && c.cls[0].preamp_db == -24.0f, "nan clamps low");
    CHECK(parse("enabled=yes\n", &c, err) == -1, "bad enabled");
}

static void test_classes(void) {
    struct { uint32_t dev; int cls; } t[] = {
        {0, OT_CLASS_SPEAKER},
        {AUDIO_DEVICE_OUT_SPEAKER, OT_CLASS_SPEAKER},
        {AUDIO_DEVICE_OUT_SPEAKER_SAFE, OT_CLASS_SPEAKER},
        {AUDIO_DEVICE_OUT_EARPIECE, OT_CLASS_SPEAKER},
        {AUDIO_DEVICE_OUT_WIRED_HEADSET, OT_CLASS_HEADPHONE},
        {AUDIO_DEVICE_OUT_WIRED_HEADPHONE, OT_CLASS_HEADPHONE},
        {AUDIO_DEVICE_OUT_USB_HEADSET, OT_CLASS_HEADPHONE},
        {AUDIO_DEVICE_OUT_USB_DEVICE, OT_CLASS_HEADPHONE},
        {AUDIO_DEVICE_OUT_USB_ACCESSORY, OT_CLASS_HEADPHONE},
        {AUDIO_DEVICE_OUT_LINE, OT_CLASS_HEADPHONE},
        {AUDIO_DEVICE_OUT_BLUETOOTH_A2DP, OT_CLASS_BLUETOOTH},
        {AUDIO_DEVICE_OUT_BLUETOOTH_A2DP_HEADPHONES, OT_CLASS_BLUETOOTH},
        {AUDIO_DEVICE_OUT_HEARING_AID, OT_CLASS_BLUETOOTH},
        {AUDIO_DEVICE_OUT_BLE_HEADSET, OT_CLASS_BLUETOOTH},
        {AUDIO_DEVICE_OUT_BLE_SPEAKER, OT_CLASS_BLUETOOTH},
        {AUDIO_DEVICE_OUT_BLE_BROADCAST, OT_CLASS_BLUETOOTH},
        {AUDIO_DEVICE_OUT_BLUETOOTH_SCO, OT_CLASS_SCO},
        {AUDIO_DEVICE_OUT_BLUETOOTH_SCO_HEADSET, OT_CLASS_SCO},
        {AUDIO_DEVICE_OUT_BLUETOOTH_SCO_CARKIT, OT_CLASS_SCO},
        {AUDIO_DEVICE_OUT_HDMI, OT_CLASS_OTHER},
        {AUDIO_DEVICE_OUT_REMOTE_SUBMIX, OT_CLASS_OTHER},
        {AUDIO_DEVICE_OUT_SPEAKER | AUDIO_DEVICE_OUT_WIRED_HEADSET, OT_CLASS_HEADPHONE},
    };
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++)
        CHECK(ot_class_for_device(t[i].dev) == t[i].cls, "device 0x%x -> %s, want %s", t[i].dev,
              ot_class_name(ot_class_for_device(t[i].dev)), ot_class_name(t[i].cls));
    CHECK(strcmp(ot_class_name(OT_CLASS_BLUETOOTH), "bluetooth") == 0, "class name");
    CHECK(strcmp(ot_class_name(99), "?") == 0, "bad class name");
}

int main(void) {
    ot_vz_tables_init();
    test_identity();
    test_eq();
    test_hpf();
    test_bass_shelf();
    test_auto_preamp();
    test_limiter();
    test_width();
    test_crossfeed();
    test_virtual_bass();
    test_loudness();
    test_bypass_fade();
    test_denormals();
    test_cascade();
    test_virtualizer();
    test_stress();
    test_config();
    test_classes();
    bench();
    printf(failures ? "dsp: %d FAILED\n" : "dsp: all passed\n", failures);
    return failures != 0;
}
