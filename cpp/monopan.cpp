// MonoPan 是按会话挂载的 insert effect，负责 (L+R)/2 合并及可选左右增益。
// 配套 App 中的「声道位置」仍由 DynamicsProcessing (DP) 负责。
//
// 参数（param 编号 / 含义）：
//   0 = mono      0 关闭，1 开启（两耳输出 (L+R)/2）
//   1 = leftMb    左声道增益，单位 0.01 dB；<= -6000 视为静音
//   2 = rightMb   右声道增益，单位 0.01 dB
//
// build_monopan.ps1 将两套 ABI 打入 Magisk 模块。
#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <mutex>
#include <new>
#include <type_traits>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "monopan_api.h"

#ifndef MONOPAN_HOST_TEST
#ifdef MONOPAN_DEBUG
#include <fcntl.h>
#include <unistd.h>
#endif
#include <stdarg.h>
#include <android/log.h>
#endif

namespace {

#ifdef MONOPAN_HOST_TEST
void logLine(const char *, ...) {}
#else
/**
 * 关键状态日志（E 级）：HAL 进程的 I 级 logcat 在部分 ROM 上会被过滤。
 * 开启 MONOPAN_DEBUG 时额外同步写入 /dev/kmsg，便于排查新设备。
 */
void logLine(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    __android_log_print(ANDROID_LOG_ERROR, "MonoPanEffect", "%s", buf);

#ifdef MONOPAN_DEBUG
    int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        char line[600];
        int n = snprintf(line, sizeof(line), "MonoPan: %s\n", buf);
        if (n > 0) {
            ssize_t ignored = write(fd, line, static_cast<size_t>(n));
            (void) ignored;
        }
        close(fd);
    }
#endif
}

#endif

#ifdef MONOPAN_DEBUG
#define logDebug(...) logLine(__VA_ARGS__)

void logHex(const char *tag, const void *data, size_t len) {
    const uint8_t *p = static_cast<const uint8_t *>(data);
    char buf[512];
    int n = snprintf(buf, sizeof(buf), "%s len=%zu:", tag, len);
    const size_t kMax = sizeof(effect_config_t);
    for (size_t i = 0; i < len && i < kMax && n < (int) sizeof(buf) - 4; ++i) {
        n += snprintf(buf + n, sizeof(buf) - n, " %02x", p[i]);
    }
    logLine("%s", buf);
}
#else
#define logDebug(...) ((void) 0)
#define logHex(tag, data, len) ((void) 0)
#endif

const effect_uuid_t kMonoPanUuid = {
    0x9a1b2c3d, 0x1234, 0x5678, 0x9abc,
    { 0xde, 0xf0, 0x11, 0x22, 0x33, 0x44 }
};

using std::memory_order_relaxed;

// 单次原子读即可得到同一份配置的格式、声道数和输出模式。
struct alignas(4) ProcessConfig {
    uint8_t format;
    uint8_t channels;
    uint8_t access;
    uint8_t reserved;
};
static_assert(sizeof(ProcessConfig) == 4);
static_assert(std::atomic<ProcessConfig>::is_always_lock_free);
static_assert(std::atomic<bool>::is_always_lock_free);
static_assert(std::atomic<int32_t>::is_always_lock_free);
static_assert(std::atomic<float>::is_always_lock_free);

struct MonoPanContext {
    const effect_interface_s *itfe = nullptr;  // handle 指向首成员
    // 只有控制线程访问完整配置。串行化命令也保证同一声道的 mB 与增益更新顺序。
    std::mutex commandMutex;
    effect_config_t config{};
    std::atomic<ProcessConfig> processing{ProcessConfig{}};
    std::atomic<bool> enabled{false};
    std::atomic<bool> mono{false};
    std::atomic<int32_t> leftMb{0};
    std::atomic<int32_t> rightMb{0};
    std::atomic<float> leftGain{1.0f};
    std::atomic<float> rightGain{1.0f};
    std::atomic<bool> badFormatLogged{false};
#ifdef MONOPAN_DEBUG
    std::atomic<bool> processLogged{false};
#endif
};
static_assert(offsetof(MonoPanContext, itfe) == 0);

uint8_t channelCountOf(uint32_t mask) {
    // audio_channel_mask_t 的最高两位是表示方式，位置掩码 (0) 和索引掩码 (2) 有效。
    const uint32_t representation = mask >> 30;
    if (representation != 0 && representation != 2) return 0;
    mask &= 0x3fffffffu;
    uint8_t count = 0;
    while (mask) {
        mask &= mask - 1;
        ++count;
    }
    return count;
}

bool supportedFormat(uint8_t format) {
    return format == AUDIO_FORMAT_PCM_FLOAT || format == AUDIO_FORMAT_PCM_16_BIT ||
           format == AUDIO_FORMAT_PCM_32_BIT;
}

void logBadFormat(MonoPanContext *ctx, uint8_t format) {
    if (!ctx->badFormatLogged.exchange(true, memory_order_relaxed)) {
        logLine("不支持的 PCM 格式 %#x，拒绝处理", static_cast<unsigned>(format));
    }
}

// 包含头部在内的所有命令字段都可能未对齐。
template <typename T>
T readField(const void *data) {
    T value;
    memcpy(&value, data, sizeof(value));
    return value;
}

constexpr size_t valueOffset(uint32_t psize) {
    return (psize + 3u) & ~3u;
}

bool canReply(const uint32_t *size, const void *data, size_t required) {
    return size && data && *size >= required;
}

int32_t replyOk(uint32_t *size, void *data) {
    const int32_t status = 0;
    if (!canReply(size, data, sizeof(status))) return -EINVAL;
    memcpy(data, &status, sizeof(status));
    *size = sizeof(status);
    return 0;
}

int32_t setParam(MonoPanContext *ctx, int32_t param, int32_t value) {
    if (param == 0) {
        ctx->mono.store(value != 0, memory_order_relaxed);
        return 0;
    }
    if (param != 1 && param != 2) return -EINVAL;
    const float gain = value <= -6000 ? 0.0f : std::pow(10.0f, value / 2000.0f);
    if (!std::isfinite(gain)) return -EINVAL;
    (param == 1 ? ctx->leftMb : ctx->rightMb).store(value, memory_order_relaxed);
    (param == 1 ? ctx->leftGain : ctx->rightGain).store(gain, memory_order_relaxed);
    return 0;
}

int32_t paramCommand(MonoPanContext *ctx, bool set, uint32_t cmdSize, const void *cmd,
                     uint32_t *replySize, void *reply) {
    if (!cmd || cmdSize < sizeof(effect_param_t)) return -EINVAL;
    const auto header = readField<effect_param_t>(cmd);
    if (header.psize != sizeof(int32_t) || cmdSize < sizeof(header) + header.psize) {
        return -EINVAL;
    }
    const auto *payload = static_cast<const uint8_t *>(cmd) + sizeof(header);
    const int32_t param = readField<int32_t>(payload);
    const size_t offset = valueOffset(header.psize);
    if (set) {
        if ((header.vsize != sizeof(int16_t) && header.vsize != sizeof(int32_t)) ||
            cmdSize < sizeof(header) + offset + header.vsize ||
            !canReply(replySize, reply, sizeof(int32_t))) return -EINVAL;
        const int32_t value = header.vsize == sizeof(int16_t)
                ? readField<int16_t>(payload + offset) : readField<int32_t>(payload + offset);
        logDebug("SET_PARAM: param=%d value=%d vsize=%u", param, value, header.vsize);
        if (setParam(ctx, param, value) != 0) return -EINVAL;
        return replyOk(replySize, reply);
    }

    const uint32_t required = sizeof(header) + offset + sizeof(int32_t);
    if (!canReply(replySize, reply, required)) return -EINVAL;
    int32_t value;
    switch (param) {
        case 0: value = ctx->mono.load(memory_order_relaxed); break;
        case 1: value = ctx->leftMb.load(memory_order_relaxed); break;
        case 2: value = ctx->rightMb.load(memory_order_relaxed); break;
        default: return -EINVAL;
    }
    const effect_param_t response{0, sizeof(param), sizeof(value)};
    auto *dst = static_cast<uint8_t *>(reply) + sizeof(response);
    memcpy(reply, &response, sizeof(response));
    memcpy(dst, &param, sizeof(param));
    memcpy(dst + offset, &value, sizeof(value));
    *replySize = required;
    return 0;
}

// 在原始采样单位内运算。double 可精确表示 S32 及两路之和，0 dB 直通不丢低位。
template <typename Sample>
Sample mixSample(double sample, float gain, Sample previous) {
    const double mixed = sample * gain + previous;
    if constexpr (std::is_same_v<Sample, float>) {
        return static_cast<float>(std::clamp(mixed, -1.0, 1.0));
    } else {
        using Limits = std::numeric_limits<Sample>;
        const double limited = std::clamp<double>(mixed, Limits::min(), Limits::max());
        return static_cast<Sample>(std::round(limited));
    }
}

template <typename Sample>
int32_t processPcm(const void *input, void *output, size_t frames, ProcessConfig config,
                   bool mono, float gl, float gr) {
    const auto *src = static_cast<const Sample *>(input);
    auto *dst = static_cast<Sample *>(output);
    const bool stereo = config.channels == 2;
    const bool accumulate = config.access == EFFECT_BUFFER_ACCESS_ACCUMULATE;
    if (frames > SIZE_MAX / sizeof(Sample) / config.channels) return -EINVAL;
    if constexpr (std::is_integral_v<Sample>) {
        if (!accumulate && (!stereo || !mono) && gl == 1.0f && (!stereo || gr == 1.0f)) {
            if (src != dst) memmove(dst, src, frames * config.channels * sizeof(Sample));
            return 0;
        }
    }
    for (size_t i = 0; i < frames; ++i, src += config.channels, dst += config.channels) {
        double l = src[0];
        double r = stereo ? src[1] : l;
        if (mono && stereo) l = r = (l + r) * 0.5;
        dst[0] = mixSample<Sample>(l, gl, accumulate ? dst[0] : Sample{});
        if (stereo) dst[1] = mixSample<Sample>(r, gr, accumulate ? dst[1] : Sample{});
    }
    return 0;
}

/* ---------------- 控制接口实现 ---------------- */

int32_t monoPanProcess(effect_handle_t self, audio_buffer_t *inBuffer, audio_buffer_t *outBuffer);

int32_t monoPanCommand(effect_handle_t self, uint32_t cmdCode, uint32_t cmdSize,
                       void *pCmdData, uint32_t *replySize, void *pReplyData);

int32_t monoPanGetDescriptor(effect_handle_t self, effect_descriptor_t *pDescriptor);

const effect_interface_s kInterface = {
    monoPanProcess,
    monoPanCommand,
    monoPanGetDescriptor,
    nullptr,  // process_reverse
};

const effect_descriptor_t kDescriptor = {
    kMonoPanUuid,
    kMonoPanUuid,
    // 这台 HAL：库级要 3.0、effect 级要 2.0，两者分开
    MONOPAN_DESC_API_VERSION,
    // 必须是 HIDL 编码的 INSERT|INSERT_FIRST(0x8)；
    // 写成 legacy 的 0x00010001 会被 AudioFlinger 当成 AUXILIARY 并返回 -3
    MONOPAN_DESC_FLAGS,
    0,
    0,
    "MonoPan",
    "EOOK-ZORE",
};

int32_t monoPanProcess(effect_handle_t self, audio_buffer_t *in, audio_buffer_t *out) {
    if (!self) return -EINVAL;
    auto *ctx = reinterpret_cast<MonoPanContext *>(self);
    if (!ctx->enabled.load(std::memory_order_acquire)) return -ENODATA;
    if (!in || !in->raw) return -EINVAL;
    if (!out) out = in;
    if (!out->raw || out->frameCount < in->frameCount) return -EINVAL;

    const auto config = ctx->processing.load(memory_order_relaxed);
    const bool mono = ctx->mono.load(memory_order_relaxed);
    const float gl = ctx->leftGain.load(memory_order_relaxed);
    const float gr = ctx->rightGain.load(memory_order_relaxed);
#ifdef MONOPAN_DEBUG
    if (!ctx->processLogged.load(memory_order_relaxed) &&
        !ctx->processLogged.exchange(true, memory_order_relaxed)) {
        logDebug("process 首次调用: frames=%zu channels=%u format=%#x mono=%d inPlace=%d",
                 in->frameCount, config.channels, config.format, mono, in->raw == out->raw);
    }
#endif
    switch (config.format) {
        case AUDIO_FORMAT_PCM_FLOAT:
            return processPcm<float>(in->raw, out->raw, in->frameCount, config, mono, gl, gr);
        case AUDIO_FORMAT_PCM_16_BIT:
            return processPcm<int16_t>(in->raw, out->raw, in->frameCount, config, mono, gl, gr);
        case AUDIO_FORMAT_PCM_32_BIT:
            return processPcm<int32_t>(in->raw, out->raw, in->frameCount, config, mono, gl, gr);
        default:
            logBadFormat(ctx, config.format);
            return -EINVAL;
    }
}

int32_t monoPanCommand(effect_handle_t self, uint32_t cmdCode, uint32_t cmdSize,
                       void *pCmdData, uint32_t *replySize, void *pReplyData) {
    if (!self) return -EINVAL;
    auto *ctx = reinterpret_cast<MonoPanContext *>(self);
    std::lock_guard<std::mutex> lock(ctx->commandMutex);

    switch (cmdCode) {
        case EFFECT_CMD_INIT:
            return replyOk(replySize, pReplyData);

        case EFFECT_CMD_SET_CONFIG: {
            if (!pCmdData || cmdSize != sizeof(effect_config_t) ||
                !canReply(replySize, pReplyData, sizeof(int32_t))) return -EINVAL;
            logHex("SET_CONFIG raw", pCmdData, cmdSize);
            effect_config_t config;
            memcpy(&config, pCmdData, sizeof(config));
            const auto &in = config.inputCfg;
            const auto &out = config.outputCfg;
            const uint8_t channels = channelCountOf(in.channels);
            if (!supportedFormat(in.format) || !supportedFormat(out.format)) {
                logBadFormat(ctx, supportedFormat(in.format) ? out.format : in.format);
                return -EINVAL;
            }
            if (in.format != out.format || in.channels != out.channels ||
                (channels != 1 && channels != 2) || !in.samplingRate ||
                in.samplingRate != out.samplingRate ||
                (out.accessMode != EFFECT_BUFFER_ACCESS_WRITE &&
                 out.accessMode != EFFECT_BUFFER_ACCESS_ACCUMULATE)) return -EINVAL;

            memcpy(&ctx->config, &config, sizeof(config));
            ctx->processing.store({in.format, channels, out.accessMode, 0}, memory_order_relaxed);
            logLine("SET_CONFIG: size=%u rate=%u chMask=%#x format=%#x access(in=%u out=%u)",
                    cmdSize, in.samplingRate, in.channels, in.format, in.accessMode, out.accessMode);
            return replyOk(replySize, pReplyData);
        }
        case EFFECT_CMD_GET_CONFIG:
            if (!canReply(replySize, pReplyData, sizeof(ctx->config))) return -EINVAL;
            memcpy(pReplyData, &ctx->config, sizeof(ctx->config));
            *replySize = sizeof(ctx->config);
            return 0;

        case EFFECT_CMD_RESET:
            return 0;
        case EFFECT_CMD_ENABLE:
        case EFFECT_CMD_DISABLE: {
            if (replyOk(replySize, pReplyData) != 0) return -EINVAL;
            const bool enable = cmdCode == EFFECT_CMD_ENABLE;
            ctx->enabled.store(enable, std::memory_order_release);
            logLine("%s", enable ? "enabled" : "disabled");
            return 0;
        }
        case EFFECT_CMD_SET_PARAM:
        case EFFECT_CMD_GET_PARAM:
            return paramCommand(ctx, cmdCode == EFFECT_CMD_SET_PARAM, cmdSize, pCmdData,
                                replySize, pReplyData);

        case EFFECT_CMD_SET_DEVICE:
        case EFFECT_CMD_SET_VOLUME:
        case EFFECT_CMD_SET_AUDIO_MODE:
        case EFFECT_CMD_SET_CONFIG_REVERSE:
        case EFFECT_CMD_SET_INPUT_DEVICE:
        case EFFECT_CMD_SET_AUDIO_SOURCE:
            return 0;
        case EFFECT_CMD_OFFLOAD:  // 合并需要 PCM，不能声明支持硬件 offload。
        default:
            return -EINVAL;
    }
}

int32_t monoPanGetDescriptor(effect_handle_t self, effect_descriptor_t *pDescriptor) {
    (void) self;
    if (pDescriptor == nullptr) return -EINVAL;
    memcpy(pDescriptor, &kDescriptor, sizeof(effect_descriptor_t));
    return 0;
}

/* ---------------- 库入口 ---------------- */

int32_t monoPanCreate(const effect_uuid_t *uuid, int32_t sessionId, int32_t ioId,
                      effect_handle_t *pHandle) {
    // 这条日志是判断「HAL 到底有没有调到库」的唯一依据：
    // 如果 AudioFlinger 层就拒绝了（比如 flags 被读成 AUXILIARY），这里一行都不会打
    logLine("create_effect: session=%d ioId=%d", sessionId, ioId);
    if (pHandle == nullptr) {
        logLine("create_effect: pHandle == nullptr");
        return -EINVAL;
    }
    if (uuid != nullptr && memcmp(uuid, &kMonoPanUuid, sizeof(effect_uuid_t)) != 0) {
        logLine("create_effect: uuid mismatch");
        return -EINVAL;
    }
    MonoPanContext *ctx = new (std::nothrow) MonoPanContext();
    if (ctx == nullptr) {
        logLine("create_effect: out of memory");
        return -ENOMEM;
    }
    ctx->itfe = &kInterface;
    *pHandle = &ctx->itfe;
    logLine("create_effect: OK");
    return 0;
}

int32_t monoPanRelease(effect_handle_t handle) {
    if (handle == nullptr) return -EINVAL;
    delete reinterpret_cast<MonoPanContext *>(handle);
    return 0;
}

int32_t monoPanLibGetDescriptor(const effect_uuid_t *uuid, effect_descriptor_t *pDescriptor) {
    if (pDescriptor == nullptr) return -EINVAL;
    if (uuid != nullptr && memcmp(uuid, &kMonoPanUuid, sizeof(effect_uuid_t)) != 0) {
        return -EINVAL;
    }
    memcpy(pDescriptor, &kDescriptor, sizeof(effect_descriptor_t));
    return 0;
}

}  // namespace

extern "C" {
#ifndef MONOPAN_HOST_TEST
__attribute__((visibility("default")))
#endif
audio_effect_library_t AUDIO_EFFECT_LIBRARY_INFO_SYM = {
    AUDIO_EFFECT_LIBRARY_TAG,
    MONOPAN_LIB_API_VERSION,
    "MonoPan",
    "EOOK-ZORE",
    monoPanCreate,
    monoPanRelease,
    monoPanLibGetDescriptor,
};
}  // extern "C"
