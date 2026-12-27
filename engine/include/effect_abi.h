/*
 * Android audio effect library ABI (effect API 2.0 control, library API 3.0).
 *
 * Transcribed from the AOSP headers so the engine builds without an AOSP
 * tree. Field order, types and constant values match:
 *   system/media/audio/include/system/audio_effect.h
 *   system/media/audio/include/system/audio_effect-base.h
 *   system/media/audio/include/system/audio-hal-enums.h
 *   hardware/libhardware/include_all/hardware/audio_effect.h
 * Those headers are Apache-2.0 (The Android Open Source Project).
 */
#ifndef OVERTONE_EFFECT_ABI_H
#define OVERTONE_EFFECT_ABI_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#define EFFECT_MAKE_API_VERSION(M, m) (((M) << 16) | ((m) & 0xFFFF))
#define EFFECT_CONTROL_API_VERSION EFFECT_MAKE_API_VERSION(2, 0)
#define EFFECT_LIBRARY_API_VERSION EFFECT_MAKE_API_VERSION(3, 0)
#define AUDIO_EFFECT_LIBRARY_TAG ((('A') << 24) | (('E') << 16) | (('L') << 8) | ('T'))
#define EFFECT_STRING_LEN_MAX 64

typedef struct audio_uuid_s {
    uint32_t timeLow;
    uint16_t timeMid;
    uint16_t timeHiAndVersion;
    uint16_t clockSeq;
    uint8_t node[6];
} audio_uuid_t;
typedef audio_uuid_t effect_uuid_t;

typedef struct effect_descriptor_s {
    effect_uuid_t type;
    effect_uuid_t uuid;
    uint32_t apiVersion;
    uint32_t flags;
    uint16_t cpuLoad;
    uint16_t memoryUsage;
    char name[EFFECT_STRING_LEN_MAX];
    char implementor[EFFECT_STRING_LEN_MAX];
} effect_descriptor_t;

/* Descriptor flags (audio_effect-base.h) */
enum {
    EFFECT_FLAG_TYPE_MASK = 7,
    EFFECT_FLAG_TYPE_INSERT = 0,
    EFFECT_FLAG_TYPE_AUXILIARY = 1,
    EFFECT_FLAG_TYPE_REPLACE = 2,
    EFFECT_FLAG_TYPE_PRE_PROC = 3,
    EFFECT_FLAG_TYPE_POST_PROC = 4,
    EFFECT_FLAG_INSERT_MASK = 56,
    EFFECT_FLAG_INSERT_ANY = 0,
    EFFECT_FLAG_INSERT_FIRST = 8,
    EFFECT_FLAG_INSERT_LAST = 16,
    EFFECT_FLAG_INSERT_EXCLUSIVE = 24,
    EFFECT_FLAG_VOLUME_MASK = 448,
    EFFECT_FLAG_VOLUME_CTRL = 64,
    EFFECT_FLAG_VOLUME_IND = 128,
    EFFECT_FLAG_VOLUME_MONITOR = 192,
    EFFECT_FLAG_DEVICE_MASK = 3584,
    EFFECT_FLAG_DEVICE_IND = 512,
    EFFECT_FLAG_AUDIO_MODE_IND = 262144,
    EFFECT_FLAG_OFFLOAD_SUPPORTED = 4194304,
    EFFECT_FLAG_NO_PROCESS = 8388608,
};

typedef enum {
    EFFECT_BUFFER_ACCESS_WRITE = 0,
    EFFECT_BUFFER_ACCESS_READ = 1,
    EFFECT_BUFFER_ACCESS_ACCUMULATE = 2,
} effect_buffer_access_e;

/* Command codes (audio_effect.h, effect_command_e) */
enum effect_command_e {
    EFFECT_CMD_INIT,
    EFFECT_CMD_SET_CONFIG,
    EFFECT_CMD_RESET,
    EFFECT_CMD_ENABLE,
    EFFECT_CMD_DISABLE,
    EFFECT_CMD_SET_PARAM,
    EFFECT_CMD_SET_PARAM_DEFERRED,
    EFFECT_CMD_SET_PARAM_COMMIT,
    EFFECT_CMD_GET_PARAM,
    EFFECT_CMD_SET_DEVICE,
    EFFECT_CMD_SET_VOLUME,
    EFFECT_CMD_SET_AUDIO_MODE,
    EFFECT_CMD_SET_CONFIG_REVERSE,
    EFFECT_CMD_SET_INPUT_DEVICE,
    EFFECT_CMD_GET_CONFIG,
    EFFECT_CMD_GET_CONFIG_REVERSE,
    EFFECT_CMD_GET_FEATURE_SUPPORTED_CONFIGS,
    EFFECT_CMD_GET_FEATURE_CONFIG,
    EFFECT_CMD_SET_FEATURE_CONFIG,
    EFFECT_CMD_SET_AUDIO_SOURCE,
    EFFECT_CMD_OFFLOAD,
    EFFECT_CMD_DUMP,
    EFFECT_CMD_FIRST_PROPRIETARY = 0x10000,
};

typedef struct audio_buffer_s {
    size_t frameCount;
    union {
        void *raw;
        float *f32;
        int32_t *s32;
        int16_t *s16;
        uint8_t *u8;
    };
} audio_buffer_t;

typedef int32_t (*buffer_function_t)(void *cookie, audio_buffer_t *buffer);

typedef struct buffer_provider_s {
    buffer_function_t getBuffer;
    buffer_function_t releaseBuffer;
    void *cookie;
} buffer_provider_t;

enum {
    EFFECT_CONFIG_BUFFER = 1 << 0,
    EFFECT_CONFIG_SMP_RATE = 1 << 1,
    EFFECT_CONFIG_CHANNELS = 1 << 2,
    EFFECT_CONFIG_FORMAT = 1 << 3,
    EFFECT_CONFIG_ACC_MODE = 1 << 4,
    EFFECT_CONFIG_ALL = 0x1F,
};

typedef struct buffer_config_s {
    audio_buffer_t buffer;
    uint32_t samplingRate;
    uint32_t channels;
    buffer_provider_t bufferProvider;
    uint8_t format;
    uint8_t accessMode;
    uint16_t mask;
} buffer_config_t;

typedef struct effect_config_s {
    buffer_config_t inputCfg;
    buffer_config_t outputCfg;
} effect_config_t;

typedef struct effect_param_s {
    int32_t status;
    uint32_t psize;
    uint32_t vsize;
    char data[];
} effect_param_t;

typedef struct effect_offload_param_s {
    bool isOffload;
    int ioHandle;
} effect_offload_param_t;

typedef struct effect_interface_s **effect_handle_t;

struct effect_interface_s {
    int32_t (*process)(effect_handle_t self, audio_buffer_t *inBuffer, audio_buffer_t *outBuffer);
    int32_t (*command)(effect_handle_t self, uint32_t cmdCode, uint32_t cmdSize, void *pCmdData,
                       uint32_t *replySize, void *pReplyData);
    int32_t (*get_descriptor)(effect_handle_t self, effect_descriptor_t *pDescriptor);
    int32_t (*process_reverse)(effect_handle_t self, audio_buffer_t *inBuffer,
                               audio_buffer_t *outBuffer);
};

typedef struct audio_effect_library_s {
    uint32_t tag;
    uint32_t version;
    const char *name;
    const char *implementor;
    int32_t (*create_effect)(const effect_uuid_t *uuid, int32_t sessionId, int32_t ioId,
                             effect_handle_t *pHandle);
    int32_t (*release_effect)(effect_handle_t handle);
    int32_t (*get_descriptor)(const effect_uuid_t *uuid, effect_descriptor_t *pDescriptor);
    int32_t (*create_effect_3_1)(const effect_uuid_t *uuid, int32_t sessionId, int32_t ioId,
                                 int32_t deviceId, effect_handle_t *pHandle);
} audio_effect_library_t;

/* audio_format_t values used in buffer_config_t.format */
enum {
    AUDIO_FORMAT_PCM_16_BIT = 0x1,
    AUDIO_FORMAT_PCM_32_BIT = 0x3,
    AUDIO_FORMAT_PCM_8_24_BIT = 0x4,
    AUDIO_FORMAT_PCM_FLOAT = 0x5,
    AUDIO_FORMAT_PCM_24_BIT_PACKED = 0x6,
};

#define AUDIO_CHANNEL_OUT_MONO 0x1u
#define AUDIO_CHANNEL_OUT_STEREO 0x3u

/* audio_devices_t output values (audio-hal-enums.h) */
#define AUDIO_DEVICE_OUT_EARPIECE 0x1u
#define AUDIO_DEVICE_OUT_SPEAKER 0x2u
#define AUDIO_DEVICE_OUT_WIRED_HEADSET 0x4u
#define AUDIO_DEVICE_OUT_WIRED_HEADPHONE 0x8u
#define AUDIO_DEVICE_OUT_BLUETOOTH_SCO 0x10u
#define AUDIO_DEVICE_OUT_BLUETOOTH_SCO_HEADSET 0x20u
#define AUDIO_DEVICE_OUT_BLUETOOTH_SCO_CARKIT 0x40u
#define AUDIO_DEVICE_OUT_BLUETOOTH_A2DP 0x80u
#define AUDIO_DEVICE_OUT_BLUETOOTH_A2DP_HEADPHONES 0x100u
#define AUDIO_DEVICE_OUT_BLUETOOTH_A2DP_SPEAKER 0x200u
#define AUDIO_DEVICE_OUT_HDMI 0x400u
#define AUDIO_DEVICE_OUT_USB_ACCESSORY 0x2000u
#define AUDIO_DEVICE_OUT_USB_DEVICE 0x4000u
#define AUDIO_DEVICE_OUT_REMOTE_SUBMIX 0x8000u
#define AUDIO_DEVICE_OUT_LINE 0x20000u
#define AUDIO_DEVICE_OUT_SPEAKER_SAFE 0x400000u
#define AUDIO_DEVICE_OUT_USB_HEADSET 0x4000000u
#define AUDIO_DEVICE_OUT_HEARING_AID 0x8000000u
#define AUDIO_DEVICE_OUT_BLE_HEADSET 0x20000000u
#define AUDIO_DEVICE_OUT_BLE_SPEAKER 0x20000001u
#define AUDIO_DEVICE_OUT_BLE_BROADCAST 0x20000002u

#define AUDIO_EFFECT_LIBRARY_INFO_SYM AELI

/* The effect HAL on the target is 32-bit; pin the layouts it expects. */
#if defined(__arm__)
_Static_assert(sizeof(effect_uuid_t) == 16, "effect_uuid_t");
_Static_assert(sizeof(effect_descriptor_t) == 172, "effect_descriptor_t");
_Static_assert(sizeof(audio_buffer_t) == 8, "audio_buffer_t");
_Static_assert(sizeof(buffer_config_t) == 32, "buffer_config_t");
_Static_assert(sizeof(effect_config_t) == 64, "effect_config_t");
_Static_assert(sizeof(effect_param_t) == 12, "effect_param_t");
_Static_assert(sizeof(audio_effect_library_t) == 32, "audio_effect_library_t");
#endif

#endif /* OVERTONE_EFFECT_ABI_H */
