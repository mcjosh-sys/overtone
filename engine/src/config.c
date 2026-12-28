/*
 * state.conf parsing and output-class mapping. Pure functions (no I/O, no
 * globals) so the host tests can drive them directly. Format:
 * docs/config-format.md.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "overtone.h"

static const char *const k_class_names[OT_CLASS_COUNT] = {
    "speaker", "headphone", "bluetooth", "sco", "other"};

const char *ot_class_name(int cls) {
    return (cls >= 0 && cls < OT_CLASS_COUNT) ? k_class_names[cls] : "?";
}

int ot_class_for_device(uint32_t d) {
    /* LE Audio values reuse low bits, so match them exactly first. */
    if (d == AUDIO_DEVICE_OUT_BLE_HEADSET || d == AUDIO_DEVICE_OUT_BLE_SPEAKER ||
        d == AUDIO_DEVICE_OUT_BLE_BROADCAST)
        return OT_CLASS_BLUETOOTH;
    if (d == 0) return OT_CLASS_SPEAKER; /* nothing reported yet */
    if (d & (AUDIO_DEVICE_OUT_WIRED_HEADSET | AUDIO_DEVICE_OUT_WIRED_HEADPHONE |
             AUDIO_DEVICE_OUT_USB_DEVICE | AUDIO_DEVICE_OUT_USB_HEADSET |
             AUDIO_DEVICE_OUT_USB_ACCESSORY | AUDIO_DEVICE_OUT_LINE))
        return OT_CLASS_HEADPHONE;
    if (d & (AUDIO_DEVICE_OUT_BLUETOOTH_A2DP | AUDIO_DEVICE_OUT_BLUETOOTH_A2DP_HEADPHONES |
             AUDIO_DEVICE_OUT_BLUETOOTH_A2DP_SPEAKER | AUDIO_DEVICE_OUT_HEARING_AID))
        return OT_CLASS_BLUETOOTH;
    if (d & (AUDIO_DEVICE_OUT_BLUETOOTH_SCO | AUDIO_DEVICE_OUT_BLUETOOTH_SCO_HEADSET |
             AUDIO_DEVICE_OUT_BLUETOOTH_SCO_CARKIT))
        return OT_CLASS_SCO;
    if (d & (AUDIO_DEVICE_OUT_SPEAKER | AUDIO_DEVICE_OUT_SPEAKER_SAFE | AUDIO_DEVICE_OUT_EARPIECE))
        return OT_CLASS_SPEAKER;
    return OT_CLASS_OTHER;
}

void ot_settings_default(ot_settings *s) {
    memset(s, 0, sizeof(*s));
    s->auto_preamp = 1;
    s->bass_freq = 100.0f;
    s->vb_cutoff = 150.0f;
    s->width = 1.0f;
    s->limiter_on = 1;
    s->limiter_db = -1.0f;
    for (int i = 0; i < OT_EQ_BANDS; i++) {
        s->eq[i].freq = 1000.0f;
        s->eq[i].q = 1.0f;
    }
}

/* No state.conf, or no section for a class: leave that output untouched. */
void ot_config_default(ot_config *c) {
    c->enabled = 1;
    for (int i = 0; i < OT_CLASS_COUNT; i++) {
        ot_settings_default(&c->cls[i]);
        c->cls[i].bypass = 1;
    }
}

static const char *const k_vz_names[OT_VZ_COUNT] = {"off", "studio", "room", "live", "warm"};

const char *ot_vz_name(int preset) {
    return preset >= 0 && preset < OT_VZ_COUNT ? k_vz_names[preset] : "?";
}

static float clampf(float v, float lo, float hi) {
    if (!(v == v)) return lo; /* NaN */
    return v < lo ? lo : (v > hi ? hi : v);
}

static char *trim(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) *--e = '\0';
    return s;
}

/* Parses a float; returns 0 when the text isn't a number. */
static int num(const char *v, float *out) {
    char *end;
    float f = strtof(v, &end);
    if (end == v) return 0;
    while (*end == ' ' || *end == '\t') end++;
    if (*end != '\0') return 0;
    *out = f;
    return 1;
}

static int pick(const char *v, const char *const *names, int n) {
    for (int i = 0; i < n; i++)
        if (strcmp(v, names[i]) == 0) return i;
    return -1;
}

static int parse_band(char *v, ot_band *b) {
    static const char *const types[] = {"off", "peak", "lowshelf", "highshelf", "lowpass", "highpass"};
    char *save = NULL;
    char *t = strtok_r(v, " \t", &save);
    char *f = strtok_r(NULL, " \t", &save);
    char *g = strtok_r(NULL, " \t", &save);
    char *q = strtok_r(NULL, " \t", &save);
    if (t == NULL) return 0;
    int type = pick(t, types, 6);
    if (type < 0) return 0;
    ot_band n = {.type = (uint8_t)type, .freq = 1000.0f, .gain = 0.0f, .q = 0.7071f};
    if (type != OT_BAND_OFF) {
        float x;
        if (f == NULL || !num(f, &x)) return 0;
        n.freq = clampf(x, 20.0f, 20000.0f);
        if (g != NULL) {
            if (!num(g, &x)) return 0;
            n.gain = clampf(x, -15.0f, 15.0f);
        }
        if (q != NULL) {
            if (!num(q, &x)) return 0;
            n.q = clampf(x, 0.1f, 10.0f);
        }
    }
    *b = n;
    return 1;
}

/* Applies one key. Returns 1 if handled (or ignored as unknown), 0 on a bad value. */
static int apply_key(ot_settings *s, const char *k, char *v) {
    static const char *const bass_modes[] = {"off", "shelf", "virtual", "both"};
    static const char *const xfeeds[] = {"off", "default", "cmoy", "jmeier"};
    float x;
    int i;

    if (strcmp(k, "name") == 0) {
        snprintf(s->name, sizeof(s->name), "%s", v);
    } else if (strcmp(k, "profile") == 0) {
        snprintf(s->profile, sizeof(s->profile), "%s", v);
    } else if (strcmp(k, "bypass") == 0 || strcmp(k, "auto_preamp") == 0) {
        if (!num(v, &x)) return 0;
        if (k[0] == 'b') s->bypass = x != 0.0f;
        else s->auto_preamp = x != 0.0f;
    } else if (strcmp(k, "preamp") == 0) {
        if (!num(v, &x)) return 0;
        s->preamp_db = clampf(x, -24.0f, 12.0f);
    } else if (strcmp(k, "hpf") == 0) {
        if (!num(v, &x)) return 0;
        s->hpf_hz = x <= 0.0f ? 0.0f : clampf(x, 20.0f, 400.0f);
    } else if (k[0] == 'e' && k[1] == 'q' && k[2] >= '1' && k[2] <= '9') {
        int n = atoi(k + 2);
        if (n < 1 || n > OT_EQ_BANDS) return 1; /* eq11+: unknown, ignore */
        return parse_band(v, &s->eq[n - 1]);
    } else if (strcmp(k, "bass") == 0) {
        if ((i = pick(v, bass_modes, 4)) < 0) return 0;
        s->bass_mode = i;
    } else if (strcmp(k, "bass_freq") == 0) {
        if (!num(v, &x)) return 0;
        s->bass_freq = clampf(x, 40.0f, 250.0f);
    } else if (strcmp(k, "bass_gain") == 0) {
        if (!num(v, &x)) return 0;
        s->bass_gain = clampf(x, 0.0f, 12.0f);
    } else if (strcmp(k, "vb_cutoff") == 0) {
        if (!num(v, &x)) return 0;
        s->vb_cutoff = clampf(x, 60.0f, 300.0f);
    } else if (strcmp(k, "vb_amount") == 0) {
        if (!num(v, &x)) return 0;
        s->vb_amount = clampf(x, 0.0f, 100.0f) / 100.0f;
    } else if (strcmp(k, "width") == 0) {
        if (!num(v, &x)) return 0;
        s->width = clampf(x, 0.0f, 200.0f) / 100.0f;
    } else if (strcmp(k, "crossfeed") == 0) {
        if ((i = pick(v, xfeeds, 4)) < 0) return 0;
        s->crossfeed = i;
    } else if (strcmp(k, "virtualizer") == 0) {
        if ((i = pick(v, k_vz_names, OT_VZ_COUNT)) < 0) return 0;
        s->virtualizer = i;
    } else if (strcmp(k, "loudness") == 0) {
        if (!num(v, &x)) return 0;
        s->loudness = clampf(x, 0.0f, 100.0f) / 100.0f;
    } else if (strcmp(k, "limiter") == 0) {
        if (strcmp(v, "off") == 0) {
            s->limiter_on = 0;
        } else {
            if (!num(v, &x)) return 0;
            s->limiter_on = 1;
            s->limiter_db = clampf(x, -12.0f, 0.0f);
        }
    }
    /* Anything else (description, version, future keys): ignored. */
    return 1;
}

int ot_config_parse(char *text, ot_config *out, char *err, size_t errlen) {
    ot_config c;
    ot_config_default(&c);
    int section = -1; /* -1 = global keys before any [class] */
    int seen[OT_CLASS_COUNT] = {0};
    int lineno = 0;
    char *save = NULL;
    for (char *line = strtok_r(text, "\n", &save); line != NULL; line = strtok_r(NULL, "\n", &save)) {
        lineno++;
        line = trim(line);
        if (*line == '\0' || *line == '#') continue;
        if (*line == '[') {
            char *end = strchr(line, ']');
            if (end == NULL) {
                snprintf(err, errlen, "line %d: bad section header", lineno);
                return -1;
            }
            *end = '\0';
            int idx = pick(trim(line + 1), k_class_names, OT_CLASS_COUNT);
            /* Unknown sections are skipped wholesale (section = OT_CLASS_COUNT). */
            section = idx < 0 ? OT_CLASS_COUNT : idx;
            if (idx >= 0 && !seen[idx]) {
                seen[idx] = 1;
                ot_settings_default(&c.cls[idx]); /* present: neutral, not bypassed */
            }
            continue;
        }
        char *eq = strchr(line, '=');
        if (eq == NULL) {
            snprintf(err, errlen, "line %d: missing '='", lineno);
            return -1;
        }
        *eq = '\0';
        char *k = trim(line), *v = trim(eq + 1);
        if (section == -1) {
            float x;
            if (strcmp(k, "enabled") == 0) {
                if (!num(v, &x)) {
                    snprintf(err, errlen, "line %d: bad value for enabled", lineno);
                    return -1;
                }
                c.enabled = x != 0.0f;
            }
            continue; /* version and unknown global keys */
        }
        if (section == OT_CLASS_COUNT) continue;
        if (!apply_key(&c.cls[section], k, v)) {
            snprintf(err, errlen, "line %d: bad value for %s", lineno, k);
            return -1;
        }
    }
    /* The virtualizer's filters are for headphones: on loudspeakers they colour the sound and
     * add a second room, so the speaker and other outputs ignore it. */
    c.cls[OT_CLASS_SPEAKER].virtualizer = OT_VZ_OFF;
    c.cls[OT_CLASS_OTHER].virtualizer = OT_VZ_OFF;
    *out = c;
    return 0;
}
