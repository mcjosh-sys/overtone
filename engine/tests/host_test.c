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
#include <unistd.h>

#include "effect_abi.h"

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

    char path[] = "/data/data/com.termux/files/usr/tmp/ot_dumpXXXXXX";
    int fd = mkstemp(path);
    (*h)->command(h, EFFECT_CMD_DUMP, sizeof(fd), &fd, NULL, NULL);
    lseek(fd, 0, SEEK_SET);
    char dump[512] = {0};
    read(fd, dump, sizeof(dump) - 1);
    close(fd);
    unlink(path);
    printf("dump: %s", dump);
    CHECK(strstr(dump, "peak_in_db=-60") != NULL, "meter should read about -60 dB");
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

int main(void) {
    test_descriptor();
    test_reject_mono();
    test_passthrough();
    printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures != 0;
}
