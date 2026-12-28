/*
 * Overtone: Android effect library glue (library API 3.0, control API 2.0).
 */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <android/log.h>

#include "overtone.h"

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, OT_LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, OT_LOG_TAG, __VA_ARGS__)

/* Type 6a1d3b76-6644-4d39-b4e7-eeb8e094fba8, implementation dbe90e6c-a170-46a5-9ab5-b9531166827e */
static const effect_descriptor_t g_descriptor = {
    .type = {0x6a1d3b76, 0x6644, 0x4d39, 0xb4e7, {0xee, 0xb8, 0xe0, 0x94, 0xfb, 0xa8}},
    .uuid = {0xdbe90e6c, 0xa170, 0x46a5, 0x9ab5, {0xb9, 0x53, 0x11, 0x66, 0x82, 0x7e}},
    .apiVersion = EFFECT_CONTROL_API_VERSION,
    .flags = EFFECT_FLAG_TYPE_INSERT | EFFECT_FLAG_INSERT_ANY | EFFECT_FLAG_VOLUME_IND |
             EFFECT_FLAG_DEVICE_IND,
    .cpuLoad = 50,     /* 0.1 MIPS units; informational */
    .memoryUsage = 16, /* KB; informational */
    .name = "Overtone",
    .implementor = "Overtone",
};

static int uuid_eq(const effect_uuid_t *a, const effect_uuid_t *b) {
    return memcmp(a, b, sizeof(*a)) == 0;
}

static inline uint32_t bits_from_f(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof(u));
    return u;
}

/* Peak hold with a 20 dB/s fall, published for readers on other threads. */
static void meter(_Atomic uint32_t *slot, float *hold, float block_peak, float fall) {
    float h = *hold * fall;
    if (block_peak > h) h = block_peak;
    *hold = h;
    atomic_store_explicit(slot, bits_from_f(h), memory_order_relaxed);
}

/* ---- format conversion (one chunk at a time, into/out of scratch) ---- */

static void load_chunk(const ot_effect *e, const audio_buffer_t *in, size_t off, int n, float *dst) {
    if (e->config.inputCfg.format == AUDIO_FORMAT_PCM_FLOAT) {
        memcpy(dst, in->f32 + off * 2, (size_t)n * 2 * sizeof(float));
    } else {
        const int16_t *s = in->s16 + off * 2;
        for (int i = 0; i < n * 2; i++) dst[i] = (float)s[i] * (1.0f / 32768.0f);
    }
}

static int16_t to_s16(float v) {
    float s = v * 32768.0f;
    if (s > 32767.0f) return 32767;
    if (s < -32768.0f) return -32768;
    return (int16_t)lrintf(s);
}

static void store_chunk(ot_effect *e, audio_buffer_t *out, size_t off, int n, const float *src) {
    const int acc = e->config.outputCfg.accessMode == EFFECT_BUFFER_ACCESS_ACCUMULATE;
    if (e->config.outputCfg.format == AUDIO_FORMAT_PCM_FLOAT) {
        float *d = out->f32 + off * 2;
        if (acc) {
            for (int i = 0; i < n * 2; i++) d[i] += src[i];
        } else {
            memcpy(d, src, (size_t)n * 2 * sizeof(float));
        }
    } else {
        int16_t *d = out->s16 + off * 2;
        for (int i = 0; i < n * 2; i++) {
            float v = src[i];
            if (acc) v += (float)d[i] * (1.0f / 32768.0f);
            d[i] = to_s16(v);
        }
    }
}

static float chunk_peak(const float *x, int n2) {
    float p = 0.0f;
    for (int i = 0; i < n2; i++) {
        float a = fabsf(x[i]);
        if (a > p) p = a;
    }
    return p;
}

/* ---- effect interface ---- */

static double now_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

/* Picks up new config, output device and volume. Audio thread only. */
static void sync_settings(ot_effect *e) {
    int changed = 0;
    if (atomic_exchange_explicit(&e->reset_req, 0, memory_order_acquire)) {
        ot_dsp_init(&e->dsp, (float)atomic_load_explicit(&e->rate, memory_order_relaxed));
        e->cur_vol_bits = 0; /* re-apply the volume */
        changed = 1;
    }
    if (ot_config_fetch(&e->seen_seq, &e->cfg)) changed = 1;
    const int cls = ot_class_for_device(atomic_load_explicit(&e->device, memory_order_relaxed));
    if (cls != e->cur_cls) {
        e->cur_cls = cls;
        atomic_store_explicit(&e->cls, cls, memory_order_relaxed);
        changed = 1;
    }
    if (changed) {
        const ot_settings *s = &e->cfg.cls[cls];
        ot_dsp_configure(&e->dsp, s, e->cfg.enabled);
        const char *id = (!e->cfg.enabled || s->bypass) ? "off" : (s->profile[0] ? s->profile : "custom");
        memcpy(e->profile, id, strlen(id) + 1);
        atomic_store_explicit(&e->param_seq, e->seen_seq, memory_order_relaxed);
    }
    uint32_t vl = atomic_load_explicit(&e->vol_l, memory_order_relaxed);
    uint32_t vr = atomic_load_explicit(&e->vol_r, memory_order_relaxed);
    uint32_t v = vl > vr ? vl : vr;
    if (v != e->cur_vol_bits) {
        e->cur_vol_bits = v;
        ot_dsp_set_volume(&e->dsp, (float)((double)v / 16777216.0));
    }
}

static int32_t fx_process(effect_handle_t self, audio_buffer_t *in, audio_buffer_t *out) {
    ot_effect *e = (ot_effect *)self;
    if (e == NULL || in == NULL || out == NULL || in->raw == NULL || out->raw == NULL ||
        in->frameCount != out->frameCount) {
        return -EINVAL;
    }
    const double t0 = now_s();
    const int active = atomic_load_explicit(&e->state, memory_order_acquire) == OT_STATE_ACTIVE;
    const size_t total = in->frameCount;
    const int acc = e->config.outputCfg.accessMode == EFFECT_BUFFER_ACCESS_ACCUMULATE;

    sync_settings(e);

    float pin = 0.0f, pout = 0.0f;
    uint32_t clips = 0;
    for (size_t off = 0; off < total; off += OT_CHUNK) {
        int n = (int)((total - off) < OT_CHUNK ? (total - off) : OT_CHUNK);
        load_chunk(e, in, off, n, e->scratch);
        float p = chunk_peak(e->scratch, n * 2);
        if (p > pin) pin = p;
        if (active) ot_dsp_process(&e->dsp, e->scratch, n);
        p = chunk_peak(e->scratch, n * 2);
        if (p > pout) pout = p;
        if (p > 1.0f) clips++;
        if (in->raw != out->raw || active || acc) store_chunk(e, out, off, n, e->scratch);
    }

    atomic_fetch_add_explicit(&e->blocks, 1, memory_order_relaxed);
    const ot_vz_table *vz = active && e->dsp.wet > 0.0f ? e->dsp.vz_tab : NULL;
    atomic_store_explicit(&e->vz, vz ? vz->preset : OT_VZ_OFF, memory_order_relaxed);
    const float rate = (float)atomic_load_explicit(&e->rate, memory_order_relaxed);
    const float secs = rate > 0.0f ? (float)total / rate : 0.0f;
    const float fall = powf(10.0f, -secs); /* 20 dB/s */
    meter(&e->peak_in, &e->hold_in, pin, fall);
    meter(&e->peak_out, &e->hold_out, pout, fall);
    float gr = ot_dsp_take_gr_db(&e->dsp), hg = e->hold_gr - 20.0f * secs;
    e->hold_gr = gr > hg ? gr : (hg > 0.0f ? hg : 0.0f);
    atomic_store_explicit(&e->gr, bits_from_f(e->hold_gr), memory_order_relaxed);
    if (clips) atomic_fetch_add_explicit(&e->clips, clips, memory_order_relaxed);
    if (secs > 0.0f) {
        float load = (float)(now_s() - t0) / secs;
        e->cpu_avg += 0.05f * (load - e->cpu_avg);
        atomic_store_explicit(&e->cpu, bits_from_f(e->cpu_avg), memory_order_relaxed);
    }

    /* When disabled we still pass audio through, then tell AudioFlinger the tail is done. */
    return active ? 0 : -ENODATA;
}

static int set_config(ot_effect *e, const effect_config_t *c) {
    const buffer_config_t *i = &c->inputCfg, *o = &c->outputCfg;
    if (i->samplingRate == 0 || i->samplingRate != o->samplingRate) return -EINVAL;
    if (i->channels != AUDIO_CHANNEL_OUT_STEREO || o->channels != AUDIO_CHANNEL_OUT_STEREO)
        return -EINVAL;
    if (i->format != o->format) return -EINVAL;
    if (i->format != AUDIO_FORMAT_PCM_FLOAT && i->format != AUDIO_FORMAT_PCM_16_BIT) return -EINVAL;
    if (o->accessMode != EFFECT_BUFFER_ACCESS_WRITE &&
        o->accessMode != EFFECT_BUFFER_ACCESS_ACCUMULATE)
        return -EINVAL;

    e->config = *c;
    atomic_store(&e->rate, i->samplingRate);
    atomic_store(&e->format, i->format);
    atomic_store_explicit(&e->reset_req, 1, memory_order_release); /* DSP re-init on the audio thread */
    return 0;
}

static int reply_status(uint32_t *replySize, void *pReplyData, int32_t status) {
    if (pReplyData == NULL || replySize == NULL || *replySize < sizeof(int32_t)) return -EINVAL;
    *(int32_t *)pReplyData = status;
    *replySize = sizeof(int32_t);
    return 0;
}

enum { OT_PARAM_VERSION = 0, OT_PARAM_SEQ = 1 };

static int32_t fx_command(effect_handle_t self, uint32_t cmd, uint32_t cmdSize, void *pCmd,
                          uint32_t *replySize, void *pReply) {
    ot_effect *e = (ot_effect *)self;
    if (e == NULL) return -EINVAL;

    switch (cmd) {
    case EFFECT_CMD_INIT:
        atomic_store(&e->state, OT_STATE_READY);
        return reply_status(replySize, pReply, 0);

    case EFFECT_CMD_SET_CONFIG:
        if (pCmd == NULL || cmdSize != sizeof(effect_config_t)) return -EINVAL;
        return reply_status(replySize, pReply, set_config(e, (const effect_config_t *)pCmd));

    case EFFECT_CMD_GET_CONFIG:
        if (pReply == NULL || replySize == NULL || *replySize < sizeof(effect_config_t))
            return -EINVAL;
        memcpy(pReply, &e->config, sizeof(effect_config_t));
        *replySize = sizeof(effect_config_t);
        return 0;

    case EFFECT_CMD_RESET:
        atomic_store_explicit(&e->reset_req, 1, memory_order_release);
        return 0;

    case EFFECT_CMD_ENABLE:
        if (atomic_load(&e->state) == OT_STATE_UNINIT) return -ENOSYS;
        if (atomic_load(&e->state) != OT_STATE_ACTIVE)
            atomic_store_explicit(&e->reset_req, 1, memory_order_release); /* drop stale DSP state */
        atomic_store(&e->state, OT_STATE_ACTIVE);
        return reply_status(replySize, pReply, 0);

    case EFFECT_CMD_DISABLE:
        if (atomic_load(&e->state) == OT_STATE_UNINIT) return -ENOSYS;
        atomic_store(&e->state, OT_STATE_READY);
        return reply_status(replySize, pReply, 0);

    case EFFECT_CMD_SET_PARAM:
    case EFFECT_CMD_SET_PARAM_DEFERRED:
        /* Settings come from the config file; accept and ignore for now. */
        if (pCmd == NULL || cmdSize < sizeof(effect_param_t)) return -EINVAL;
        if (cmd == EFFECT_CMD_SET_PARAM) return reply_status(replySize, pReply, -EINVAL);
        return 0;

    case EFFECT_CMD_SET_PARAM_COMMIT:
        return reply_status(replySize, pReply, 0);

    case EFFECT_CMD_GET_PARAM: {
        if (pCmd == NULL || cmdSize < sizeof(effect_param_t) + sizeof(int32_t) || pReply == NULL ||
            replySize == NULL || *replySize < sizeof(effect_param_t) + 2 * sizeof(int32_t))
            return -EINVAL;
        const effect_param_t *q = (const effect_param_t *)pCmd;
        if (q->psize != sizeof(int32_t)) return -EINVAL;
        effect_param_t *r = (effect_param_t *)pReply;
        int32_t id;
        memcpy(&id, q->data, sizeof(id));
        memcpy(r->data, &id, sizeof(id));
        r->psize = sizeof(int32_t);
        r->vsize = sizeof(int32_t);
        int32_t v = 0;
        r->status = 0;
        if (id == OT_PARAM_VERSION) {
            v = 2;
        } else if (id == OT_PARAM_SEQ) {
            v = (int32_t)atomic_load(&e->param_seq);
        } else {
            r->status = -EINVAL;
            r->vsize = 0;
        }
        memcpy(r->data + sizeof(int32_t), &v, sizeof(v));
        *replySize = sizeof(effect_param_t) + r->psize + r->vsize;
        return 0;
    }

    case EFFECT_CMD_SET_DEVICE:
        if (pCmd == NULL || cmdSize < sizeof(uint32_t)) return -EINVAL;
        atomic_store(&e->device, *(const uint32_t *)pCmd);
        return 0;

    case EFFECT_CMD_SET_VOLUME:
        if (pCmd == NULL || cmdSize < 2 * sizeof(uint32_t)) return -EINVAL;
        atomic_store(&e->vol_l, ((const uint32_t *)pCmd)[0]);
        atomic_store(&e->vol_r, ((const uint32_t *)pCmd)[1]);
        /* Indication only: if asked for a reply, hand the volume back unchanged. */
        if (pReply != NULL && replySize != NULL && *replySize >= 2 * sizeof(uint32_t)) {
            memcpy(pReply, pCmd, 2 * sizeof(uint32_t));
            *replySize = 2 * sizeof(uint32_t);
        }
        return 0;

    case EFFECT_CMD_SET_AUDIO_MODE:
        return 0;

    case EFFECT_CMD_OFFLOAD: {
        if (pCmd == NULL || cmdSize < sizeof(effect_offload_param_t)) return -EINVAL;
        const effect_offload_param_t *op = (const effect_offload_param_t *)pCmd;
        return reply_status(replySize, pReply, op->isOffload ? -EINVAL : 0);
    }

    case EFFECT_CMD_DUMP:
        if (pCmd != NULL && cmdSize >= sizeof(int)) ot_dump_instance(*(const int *)pCmd, e);
        return 0;

    default:
        return -EINVAL;
    }
}

static int32_t fx_get_descriptor(effect_handle_t self, effect_descriptor_t *d) {
    if (self == NULL || d == NULL) return -EINVAL;
    *d = g_descriptor;
    return 0;
}

static const struct effect_interface_s g_interface = {
    .process = fx_process,
    .command = fx_command,
    .get_descriptor = fx_get_descriptor,
    .process_reverse = NULL,
};

/* ---- library entry points ---- */

static int32_t lib_create(const effect_uuid_t *uuid, int32_t session, int32_t io,
                          effect_handle_t *pHandle) {
    if (uuid == NULL || pHandle == NULL || !uuid_eq(uuid, &g_descriptor.uuid)) return -EINVAL;
    ot_vz_tables_init(); /* first call builds the virtualizer filters, here off the audio thread */
    ot_effect *e = calloc(1, sizeof(*e));
    if (e == NULL) return -ENOMEM;
    e->itfe = &g_interface;
    e->session = session;
    e->io = io;
    atomic_init(&e->state, OT_STATE_UNINIT);
    atomic_init(&e->rate, 48000u);
    atomic_init(&e->vol_l, 1u << 24);
    atomic_init(&e->vol_r, 1u << 24);
    atomic_init(&e->reset_req, 1);
    atomic_init(&e->cls, OT_CLASS_SPEAKER);
    ot_config_default(&e->cfg);
    e->cur_cls = -1; /* forces the first configure */
    memcpy(e->profile, "off", 4);
    ot_dsp_init(&e->dsp, 48000.0f);

    ot_control_start();
    ot_registry_add(e);
    *pHandle = (effect_handle_t)e;
    LOGI("create session=%d io=%d", session, io);
    return 0;
}

static int32_t lib_release(effect_handle_t h) {
    ot_effect *e = (ot_effect *)h;
    if (e == NULL) return -EINVAL;
    LOGI("release session=%d io=%d blocks=%u", e->session, e->io, atomic_load(&e->blocks));
    ot_registry_remove(e);
    free(e);
    return 0;
}

static int32_t lib_get_descriptor(const effect_uuid_t *uuid, effect_descriptor_t *d) {
    if (uuid == NULL || d == NULL || !uuid_eq(uuid, &g_descriptor.uuid)) return -EINVAL;
    *d = g_descriptor;
    return 0;
}

__attribute__((visibility("default"))) audio_effect_library_t AUDIO_EFFECT_LIBRARY_INFO_SYM = {
    .tag = AUDIO_EFFECT_LIBRARY_TAG,
    .version = EFFECT_LIBRARY_API_VERSION,
    .name = "Overtone",
    .implementor = "Overtone",
    .create_effect = lib_create,
    .release_effect = lib_release,
    .get_descriptor = lib_get_descriptor,
    .create_effect_3_1 = NULL,
};
