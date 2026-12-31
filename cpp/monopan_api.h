// 自包含的 legacy Android AudioEffect 接口定义。
//
// 为什么不用 AOSP 头文件：NDK 只带 drivers/HAL 的一半，`hardware/audio_effect.h`
// 与 `system/audio_effect.h` 都不在 NDK sysroot 里，而 AOSP 那套头文件互相 include
// 了 audio.h / audio-base.h / HIDL 常量等一长串，拉进项目反而要维护整条依赖链。
// 效果库在 ABI 上只依赖下面这些 POD 结构和常量，所以按 AOSP（Apache-2.0）摘录，
// 保证结构体布局与 AudioFlinger 侧一致即可。
#ifndef MONOPAN_EFFECT_API_H
#define MONOPAN_EFFECT_API_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------- UUID 与描述符 ---------------- */

typedef struct effect_uuid_s {
    uint32_t timeLow;
    uint16_t timeMid;
    uint16_t timeHiAndVersion;
    uint16_t clockSeq;
    uint8_t node[6];
} effect_uuid_t;

#define EFFECT_STRING_LEN_MAX 64

typedef struct effect_descriptor_s {
    effect_uuid_t type;   /* 效果类型 UUID */
    effect_uuid_t uuid;   /* 具体实现 UUID */
    uint32_t apiVersion;  /* EFFECT_CONTROL_API_VERSION */
    uint32_t flags;
    uint16_t cpuLoad;
    uint16_t memoryUsage;
    char name[EFFECT_STRING_LEN_MAX];
    char implementor[EFFECT_STRING_LEN_MAX];
} effect_descriptor_t;

/* ---------------- 参数与配置 ---------------- */

/* 头部后跟 psize 字节的参数，按 32 位对齐，再跟 vsize 字节的值。
 * C++17 没有柔性数组，按字节从 sizeof(effect_param_t) 处访问负载。 */
typedef struct effect_param_s {
    int32_t status;
    uint32_t psize;
    uint32_t vsize;
#ifndef __cplusplus
    char data[];
#endif
} effect_param_t;

/* EFFECT_CMD_SET_CONFIG 的配置块。format 是 audio_format_t，accessMode 是下面这个枚举。 */
typedef enum {
    EFFECT_BUFFER_ACCESS_WRITE = 0,
    EFFECT_BUFFER_ACCESS_READ = 1,
    EFFECT_BUFFER_ACCESS_ACCUMULATE = 2,
} audio_buffer_access_mode_t;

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

/* 与 system/audio_effect.h 保持自然对齐，指针宽度由当前 HAL 进程决定。 */
typedef struct buffer_config_s {
    audio_buffer_t buffer;
    uint32_t samplingRate;
    uint32_t channels;    /* audio_channel_mask_t */
    buffer_provider_t bufferProvider;
    uint8_t format;
    uint8_t accessMode;
    uint16_t mask;        /* 有效配置字段位图 */
} buffer_config_t;

typedef struct effect_config_s {
    buffer_config_t inputCfg;
    buffer_config_t outputCfg;
} effect_config_t;

#ifdef __cplusplus
static_assert(sizeof(void*) == 4 || sizeof(void*) == 8);
static_assert(sizeof(effect_param_t) == 12);
static_assert(sizeof(audio_buffer_t) == (sizeof(void*) == 4 ? 8 : 16));
static_assert(sizeof(buffer_provider_t) == (sizeof(void*) == 4 ? 12 : 24));
static_assert(sizeof(buffer_config_t) == (sizeof(void*) == 4 ? 32 : 56));
static_assert(offsetof(buffer_config_t, samplingRate) == (sizeof(void*) == 4 ? 8 : 16));
static_assert(offsetof(buffer_config_t, channels) == (sizeof(void*) == 4 ? 12 : 20));
static_assert(offsetof(buffer_config_t, bufferProvider) == (sizeof(void*) == 4 ? 16 : 24));
static_assert(offsetof(buffer_config_t, format) == (sizeof(void*) == 4 ? 28 : 48));
static_assert(offsetof(buffer_config_t, accessMode) == (sizeof(void*) == 4 ? 29 : 49));
static_assert(offsetof(buffer_config_t, mask) == (sizeof(void*) == 4 ? 30 : 50));
static_assert(sizeof(effect_config_t) == (sizeof(void*) == 4 ? 64 : 112));
#endif

/* ---------------- 控制接口 ---------------- */

struct effect_interface_s;
typedef const struct effect_interface_s **effect_handle_t;

struct effect_interface_s {
    int32_t (*process)(effect_handle_t self, audio_buffer_t *inBuffer, audio_buffer_t *outBuffer);
    int32_t (*command)(effect_handle_t self, uint32_t cmdCode, uint32_t cmdSize,
                       void *pCmdData, uint32_t *replySize, void *pReplyData);
    int32_t (*get_descriptor)(effect_handle_t self, effect_descriptor_t *pDescriptor);
    int32_t (*process_reverse)(effect_handle_t self, audio_buffer_t *inBuffer,
                               audio_buffer_t *outBuffer);
};

#ifdef __cplusplus
static_assert(offsetof(effect_interface_s, process_reverse) == 3 * sizeof(void*));
#endif

/* 命令码：顺序与 AOSP effect_command_e 完全一致（RESET 在 ENABLE 之前） */
enum effect_command_e {
    EFFECT_CMD_INIT = 0,
    EFFECT_CMD_SET_CONFIG = 1,
    EFFECT_CMD_RESET = 2,
    EFFECT_CMD_ENABLE = 3,
    EFFECT_CMD_DISABLE = 4,
    EFFECT_CMD_SET_PARAM = 5,
    EFFECT_CMD_SET_PARAM_DEFERRED = 6,
    EFFECT_CMD_SET_PARAM_COMMIT = 7,
    EFFECT_CMD_GET_PARAM = 8,
    EFFECT_CMD_SET_DEVICE = 9,
    EFFECT_CMD_SET_VOLUME = 10,
    EFFECT_CMD_SET_AUDIO_MODE = 11,
    EFFECT_CMD_SET_CONFIG_REVERSE = 12,
    EFFECT_CMD_SET_INPUT_DEVICE = 13,
    EFFECT_CMD_GET_CONFIG = 14,
    EFFECT_CMD_GET_CONFIG_REVERSE = 15,
    EFFECT_CMD_GET_FEATURE_SUPPORTED_CONFIGS = 16,
    EFFECT_CMD_GET_FEATURE_CONFIG = 17,
    EFFECT_CMD_SET_FEATURE_CONFIG = 18,
    EFFECT_CMD_SET_AUDIO_SOURCE = 19,
    EFFECT_CMD_OFFLOAD = 20,
    EFFECT_CMD_DUMP = 21,
};

/* ---------------- 效果库入口 ---------------- */

typedef struct audio_effect_library_s {
    uint32_t tag;
    uint32_t version;
    const char *name;
    const char *implementor;
    int32_t (*create_effect)(const effect_uuid_t *uuid, int32_t sessionId, int32_t ioId,
                             effect_handle_t *pHandle);
    int32_t (*release_effect)(effect_handle_t handle);
    int32_t (*get_descriptor)(const effect_uuid_t *uuid, effect_descriptor_t *pDescriptor);
} audio_effect_library_t;

/* 'A'<<24 | 'E'<<16 | 'L'<<8 | 'T' —— 与 AOSP AUDIO_EFFECT_LIBRARY_TAG 一致 */
#define AUDIO_EFFECT_LIBRARY_TAG ((('A') << 24) | (('E') << 16) | (('L') << 8) | ('T'))

/* ---------------- 版本与 flags（这台设备的实测要求）----------------
 *
 * 加载时有两道**独立**的主版本校验，而且这台 HAL 对它们的期望值**不同**：
 *
 *   1) loadLibrary():  EFFECT_LIBRARY_API_VERSION_CURRENT 的 major == AELI.version 的 major
 *                      → 实测要求 3.0，否则
 *                        "Unsupported major version 0x00020000, expected 0x00030000"
 *   2) loadEffect():   EFFECT_CONTROL_API_VERSION 的 major == descriptor.apiVersion 的 major
 *                      → 实测要求 2.0，否则 effect 进 "Skipped effects"
 *
 * 所以两个字段必须分开控制，不能共用一个宏（上一版就是这么错的）。
 */
#ifndef MONOPAN_LIB_API_VERSION
#define MONOPAN_LIB_API_VERSION ((uint32_t)0x00030000)   /* AELI.version = 3.0 */
#endif

#ifndef MONOPAN_DESC_API_VERSION
#define MONOPAN_DESC_API_VERSION ((uint32_t)0x00020000)  /* descriptor.apiVersion = 2.0 */
#endif

/* descriptor.flags 必须用 HIDL/AIDL 那套编码（audio_effect-base.h），
 * 不是 legacy 的 hardware/audio_effect.h 编码：
 *
 *   HIDL:  TYPE_INSERT=0  TYPE_AUXILIARY=1  TYPE_REPLACE=2  TYPE_PRE_PROC=3
 *          INSERT_ANY=0   INSERT_FIRST=8   INSERT_LAST=16
 *   legacy: TYPE_INSERT=1 INSERT_FIRST=0x10000
 *
 * 用 legacy 值 0x00010001 时，新编码会把它读成 AUXILIARY(1)，AudioFlinger 直接拒绝：
 *   "Do not allow auxiliary effects on a session different from 0 (output mix)"
 *   → 返回 INVALID_OPERATION(-3)，而且**在库的 create_effect 被调用之前**就返回了。
 *
 * 这台设备自带的 downmix 编译出来的 flags 正是 0x00000008（INSERT|INSERT_FIRST），
 * 照它取同一个值，兼容性最有保证。 */
#ifndef MONOPAN_DESC_FLAGS
#define MONOPAN_DESC_FLAGS ((uint32_t)0x00000008)
#endif

#define AUDIO_EFFECT_LIBRARY_INFO_SYM AELI

/* audio_format_t 的稳定公开值 */
#define AUDIO_FORMAT_PCM_16_BIT 0x00000001
#define AUDIO_FORMAT_PCM_32_BIT 0x00000003
#define AUDIO_FORMAT_PCM_FLOAT 0x00000005

#ifdef __cplusplus
}
#endif

#endif /* MONOPAN_EFFECT_API_H */
