/*
 * Host test: drives the engine through its public AELI entry points with
 * known signals. Builds for the Termux host (aarch64), not the phone's HAL.
 *   engine/tests/run.sh
 */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "effect_abi.h"
#include "overtone.h" /* OT_VERSION */

#ifndef OT_DIR
#error "build with -DOT_DIR=<scratch dir> (engine/tests/run.sh)"
#endif

extern audio_effect_library_t AELI;

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static const effect_uuid_t kUuid = {0xdbe90e6c, 0xa170, 0x46a5, 0x9ab5, {0xb9, 0x53, 0x11, 0x66, 0x82, 0x7e}};

static int32_t cmd_status(effect_handle_t h, uint32_t code, uint32_t size, void *data) {
    int32_t reply = -999;
    uint32_t rsize = sizeof(reply);
    int32_t r = (*h)->command(h, code, size, data, &rsize, &reply);
    return r != 0 ? r : reply;
}

static effect_handle_t make(uint8_t format, uint8_t access) {
    effect_handle_t h = NULL;
    CHECK(AELI.create_effect(&kUuid, 1234, 7, &h) == 0 && h, "create");
    CHECK(cmd_status(h, EFFECT_CMD_INIT, 0, NULL) == 0, "init");
    effect_config_t c;
    memset(&c, 0, sizeof(c));
    c.inputCfg.samplingRate = c.outputCfg.samplingRate = 48000;
    c.inputCfg.channels = c.outputCfg.channels = AUDIO_CHANNEL_OUT_STEREO;
    c.inputCfg.format = c.outputCfg.format = format;
    c.inputCfg.accessMode = EFFECT_BUFFER_ACCESS_READ;
    c.outputCfg.accessMode = access;
    c.inputCfg.mask = c.outputCfg.mask = EFFECT_CONFIG_ALL;
    CHECK(cmd_status(h, EFFECT_CMD_SET_CONFIG, sizeof(c), &c) == 0, "set_config");
    CHECK(cmd_status(h, EFFECT_CMD_ENABLE, 0, NULL) == 0, "enable");
    return h;
}

static void sleep_ms(int ms) {
    struct timespec t = {ms / 1000, (long)(ms % 1000) * 1000000L};
    nanosleep(&t, NULL);
}

/* Writes OT_DIR/name the way the CLI does: temp file in the same dir, then rename. */
static void put_file(const char *name, const char *text) {
    char tmp[512], dst[512];
    snprintf(tmp, sizeof(tmp), "%s/.%s.tmp", OT_DIR, name);
    snprintf(dst, sizeof(dst), "%s/%s", OT_DIR, name);
    FILE *f = fopen(tmp, "w");
    CHECK(f != NULL, "open %s", tmp);
    if (f == NULL) return;
    fputs(text, f);
    fclose(f);
    CHECK(rename(tmp, dst) == 0, "rename %s", dst);
}

static void dump(effect_handle_t h, char *out, size_t cap) {
    char path[] = "/data/data/com.termux/files/usr/tmp/ot_dumpXXXXXX";
    int fd = mkstemp(path);
    (*h)->command(h, EFFECT_CMD_DUMP, sizeof(fd), &fd, NULL, NULL);
    lseek(fd, 0, SEEK_SET);
    ssize_t n = read(fd, out, cap - 1);
    out[n > 0 ? n : 0] = '\0';
    close(fd);
    unlink(path);
}

static float peak(const float *x, int n) {
    float p = 0;
    for (int i = 0; i < n; i++) if (fabsf(x[i]) > p) p = fabsf(x[i]);
    return p;
}

static void test_descriptor(void) {
    effect_descriptor_t d;
    CHECK(AELI.get_descriptor(&kUuid, &d) == 0, "get_descriptor");
    CHECK(strcmp(d.name, "Overtone") == 0, "name");
    CHECK((d.flags & EFFECT_FLAG_TYPE_MASK) == EFFECT_FLAG_TYPE_INSERT, "insert type");
    effect_uuid_t other = kUuid;
    other.timeLow ^= 1;
    effect_handle_t h = NULL;
    CHECK(AELI.create_effect(&other, 1, 1, &h) == -EINVAL, "wrong uuid rejected");
}

static void test_reject_mono(void) {
    effect_handle_t h = NULL;
    AELI.create_effect(&kUuid, 1, 1, &h);
    cmd_status(h, EFFECT_CMD_INIT, 0, NULL);
    effect_config_t c;
    memset(&c, 0, sizeof(c));
    c.inputCfg.samplingRate = c.outputCfg.samplingRate = 48000;
    c.inputCfg.channels = c.outputCfg.channels = AUDIO_CHANNEL_OUT_MONO;
    c.inputCfg.format = c.outputCfg.format = AUDIO_FORMAT_PCM_FLOAT;
    CHECK(cmd_status(h, EFFECT_CMD_SET_CONFIG, sizeof(c), &c) == -EINVAL, "mono rejected");
    AELI.release_effect(h);
}

/* Unity pass-through, in place and accumulate, float and s16. */
static void test_passthrough(void) {
    enum { N = 1000 };
    static float in[N * 2], out[N * 2];
    for (int i = 0; i < N * 2; i++) in[i] = 0.001f * sinf((float)i * 0.1f);

    effect_handle_t h = make(AUDIO_FORMAT_PCM_FLOAT, EFFECT_BUFFER_ACCESS_WRITE);
    memcpy(out, in, sizeof(in));
    audio_buffer_t b = {.frameCount = N, .f32 = out};
    CHECK((*h)->process(h, &b, &b) == 0, "process in place");
    float err = 0;
    for (int i = 0; i < N * 2; i++) err = fmaxf(err, fabsf(out[i] - in[i]));
    CHECK(err < 1e-6f, "in-place unity error %g", err);

    char d[700];
    dump(h, d, sizeof(d));
    printf("dump: %s", d);
    CHECK(strstr(d, "peak_in_db=-60") != NULL, "meter should read about -60 dB");
    CHECK(strstr(d, "class=speaker profile=off") != NULL, "no config: speaker, bypassed");
    AELI.release_effect(h);

    h = make(AUDIO_FORMAT_PCM_FLOAT, EFFECT_BUFFER_ACCESS_ACCUMULATE);
    for (int i = 0; i < N * 2; i++) out[i] = 0.5f;
    audio_buffer_t bi = {.frameCount = N, .f32 = in}, bo = {.frameCount = N, .f32 = out};
    CHECK((*h)->process(h, &bi, &bo) == 0, "process accumulate");
    err = 0;
    for (int i = 0; i < N * 2; i++) err = fmaxf(err, fabsf(out[i] - (0.5f + in[i])));
    CHECK(err < 1e-6f, "accumulate error %g", err);
    AELI.release_effect(h);

    static int16_t s_in[N * 2], s_out[N * 2];
    for (int i = 0; i < N * 2; i++) s_in[i] = (int16_t)(10000 * sinf((float)i * 0.1f));
    h = make(AUDIO_FORMAT_PCM_16_BIT, EFFECT_BUFFER_ACCESS_WRITE);
    audio_buffer_t si = {.frameCount = N, .s16 = s_in}, so = {.frameCount = N, .s16 = s_out};
    CHECK((*h)->process(h, &si, &so) == 0, "process s16");
    int serr = 0;
    for (int i = 0; i < N * 2; i++) serr = abs(s_out[i] - s_in[i]) > serr ? abs(s_out[i] - s_in[i]) : serr;
    CHECK(serr <= 1, "s16 unity error %d", serr);
    AELI.release_effect(h);
    (void)peak;
}

/* Runs one 20 ms block of a 1 kHz sine at 0.1 and returns the output peak. */
static float block_peak(effect_handle_t h) {
    enum { N = 960 };
    static float buf[N * 2];
    for (int i = 0; i < N; i++) buf[2 * i] = buf[2 * i + 1] = 0.1f * sinf(2.0f * 3.14159265f * 1000.0f * i / 48000.0f);
    audio_buffer_t b = {.frameCount = N, .f32 = buf};
    (*h)->process(h, &b, &b);
    return peak(buf, N * 2);
}

/* Waits up to 3 s for the output peak to reach want (within 1%). */
static float wait_level(effect_handle_t h, float want) {
    float p = 0;
    for (int i = 0; i < 150; i++) {
        p = block_peak(h);
        if (fabsf(p - want) < 0.01f * want) return p;
        sleep_ms(20);
    }
    return p;
}

static int read_status(char *out, size_t cap, const char *must_contain) {
    for (int i = 0; i < 150; i++) {
        FILE *f = fopen(OT_DIR "/status", "r");
        if (f != NULL) {
            size_t n = fread(out, 1, cap - 1, f);
            out[n] = '\0';
            fclose(f);
            if (strstr(out, must_contain) != NULL) return 1;
        }
        sleep_ms(20);
    }
    return 0;
}

/* The control thread: config reload, class switching by device, status on ping. */
static void test_control(void) {
    effect_handle_t h = make(AUDIO_FORMAT_PCM_FLOAT, EFFECT_BUFFER_ACCESS_WRITE);
    put_file("state.conf",
             "version=1\nenabled=1\n"
             "[speaker]\nprofile=quiet\nname=Quiet\npreamp=-6\nauto_preamp=0\nlimiter=off\n"
             "[headphone]\nprofile=hp\npreamp=-12\nauto_preamp=0\nlimiter=off\n");
    float p = wait_level(h, 0.1f * 0.501187f);
    CHECK(fabsf(p - 0.0501f) < 0.001f, "speaker profile -6 dB, got %.4f", p);

    uint32_t dev = AUDIO_DEVICE_OUT_WIRED_HEADPHONE;
    (*h)->command(h, EFFECT_CMD_SET_DEVICE, sizeof(dev), &dev, NULL, NULL);
    p = wait_level(h, 0.1f * 0.251189f);
    CHECK(fabsf(p - 0.0251f) < 0.001f, "headphone profile -12 dB, got %.4f", p);
    char d[700];
    dump(h, d, sizeof(d));
    CHECK(strstr(d, "class=headphone profile=hp") != NULL, "dump shows class/profile: %s", d);

    char st[4096];
    put_file("ping", "");
    CHECK(read_status(st, sizeof(st), "profile=hp"), "status after ping: %s", st);
    CHECK(strstr(st, "engine=" OT_VERSION "\n") && strstr(st, "config_error=\n") && strstr(st, "enabled=1\n") &&
              strstr(st, "class=headphone") && strstr(st, "instances=1\n") && strstr(st, "cpu_pct=") &&
              strstr(st, " vz=off"),
          "status fields: %s", st);

    /* The running virtualizer shows in the status. */
    put_file("state.conf",
             "version=1\nenabled=1\n"
             "[speaker]\nprofile=quiet\nname=Quiet\npreamp=-6\nauto_preamp=0\nlimiter=off\n"
             "[headphone]\nprofile=hp\npreamp=-12\nauto_preamp=0\nlimiter=off\nvirtualizer=room\n");
    int seen = 0;
    for (int i = 0; i < 150 && !seen; i++) {
        block_peak(h);
        put_file("ping", "");
        sleep_ms(20);
        FILE *f = fopen(OT_DIR "/status", "r");
        if (f != NULL) {
            size_t n = fread(st, 1, sizeof(st) - 1, f);
            st[n] = '\0';
            fclose(f);
            seen = strstr(st, " vz=room") != NULL;
        }
    }
    CHECK(seen, "status shows vz=room: %s", st);
    put_file("state.conf",
             "version=1\nenabled=1\n"
             "[speaker]\nprofile=quiet\nname=Quiet\npreamp=-6\nauto_preamp=0\nlimiter=off\n"
             "[headphone]\nprofile=hp\npreamp=-12\nauto_preamp=0\nlimiter=off\n");
    p = wait_level(h, 0.1f * 0.251189f);
    CHECK(fabsf(p - 0.0251f) < 0.001f, "virtualizer off again, got %.4f", p);

    /* A bad file is rejected and the last good config stays. */
    put_file("state.conf", "enabled=1\n[headphone]\npreamp=loud\n");
    put_file("ping", "");
    CHECK(read_status(st, sizeof(st), "config_error=line 3"), "config error reported: %s", st);
    p = block_peak(h);
    CHECK(fabsf(p - 0.0251f) < 0.001f, "bad config keeps the old one, got %.4f", p);

    /* Global off, then a removed file: both bypass. */
    put_file("state.conf", "enabled=0\n[headphone]\npreamp=-12\n");
    p = wait_level(h, 0.1f);
    CHECK(fabsf(p - 0.1f) < 0.001f, "enabled=0 bypasses, got %.4f", p);
    put_file("state.conf", "enabled=1\n[headphone]\npreamp=-12\nauto_preamp=0\nlimiter=off\n");
    wait_level(h, 0.0251f);
    unlink(OT_DIR "/state.conf");
    p = wait_level(h, 0.1f);
    CHECK(fabsf(p - 0.1f) < 0.001f, "removed state.conf bypasses, got %.4f", p);
    AELI.release_effect(h);
}

int main(void) {
    /* Fresh control dir, no state.conf: everything bypassed. */
    mkdir(OT_DIR, 0755);
    unlink(OT_DIR "/state.conf");
    unlink(OT_DIR "/status");
    unlink(OT_DIR "/ping");
    test_descriptor();
    test_reject_mono();
    test_passthrough();
    test_control();
    printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures != 0;
}
