// MonoPan —— AppVolume 自定义 AudioEffect 库。
//
// 为什么自己写：设备自带的 AOSP downmix 是「多声道 → 立体声」，对已经 2 声道的
// 输入不做事，且 setParameter 会被拒（见 AppVolume-downmix排查-构建结果.md）。
// 这里实现一个 insert effect，把 (L+R)/2 复制到两声道，再各自乘左右增益，
// 一个效果同时完成「合并声道」和「声道位置」，不再依赖 DynamicsProcessing，
// 也绕开了它的 variant 兼容问题。
//
// 参数（param 编号 / 含义）：
//   0 = mono      0 关闭，1 开启（两耳输出 (L+R)/2）
//   1 = leftMb    左声道增益，单位 0.01 dB；<= -6000 视为静音
//   2 = rightMb   右声道增益，单位 0.01 dB
//
// 构建见同目录 build_monopan.ps1，产物 libmonopan.so 由 Magisk 模块放进
// /vendor/lib64/soundfx/ 并在 audio_effects.xml 注册。
#define LOG_TAG "MonoPanEffect"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

// NDK 里没有平台的 log/log.h，用公开的 android/log.h
#include <android/log.h>
#include <new>

#include "monopan_api.h"

namespace {

/**
 * 双通道日志。
 *
 * 为什么不能只用 logcat：实测这台联想 ROM 上，HAL 进程（
 * `/vendor/bin/hw/android.hardware.audio.service`）打的 I 级日志在 `logcat -d`
 * 里一条都看不到，但库确实被加载、实例也确实创建成功了。所以改用 E 级，
 * 并额外写一份到 `/dev/kmsg`（内核日志），哪条通路被过滤都能留痕。
 */
void logLine(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    __android_log_print(ANDROID_LOG_ERROR, "MonoPanEffect", "%s", buf);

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
}

/**
 * 把一段内存按十六进制逐字节打出来。
 *
 * 为什么要这个：这台 HAL 传下来的 `EFFECT_CMD_SET_CONFIG` 按 AOSP 的
 * `effect_config_t` 解析时字段全部错位（rate=0、format 读出 48000 这种荒谬值），
 * 说明实际布局与头文件定义不一致。光看解析后的值永远猜不出真实布局，
 * 必须看原始字节才能定位偏移。
 */
void logHex(const char *tag, const void *data, size_t len) {
    const uint8_t *p = static_cast<const uint8_t *>(data);
    char buf[512];
    int n = snprintf(buf, sizeof(buf), "%s len=%zu:", tag, len);
    const size_t kMax = 64;  // 这台 HAL 的 SET_CONFIG 是 64 字节，全部打出来
    for (size_t i = 0; i < len && i < kMax && n < (int) sizeof(buf) - 4; ++i) {
        n += snprintf(buf + n, sizeof(buf) - n, " %02x", p[i]);
    }
    logLine("%s", buf);
}

constexpr float kSilenceMb = -6000.0f;

/**
 * 这台 HAL 的 `EFFECT_CMD_SET_CONFIG` 实际发 64 字节（AOSP 的 effect_config_t 只有 32）。
 * 布局见 SET_CONFIG 分支里的说明。
 */
constexpr uint32_t kHalConfigSize = 64;

/** 从任意字节偏移读一个小端 uint32，memcpy 规避未对齐访问。 */
inline uint32_t readU32At(const uint8_t *p) {
    uint32_t v = 0;
    memcpy(&v, p, sizeof(v));
    return v;
}

const effect_uuid_t kMonoPanUuid = {
    0x9a1b2c3d, 0x1234, 0x5678, 0x9abc,
    { 0xde, 0xf0, 0x11, 0x22, 0x33, 0x44 }
};

struct MonoPanContext {
    // 必须是第一个成员：release_effect 拿到的 handle 就是它的地址
    const effect_interface_s *itfe = nullptr;
    effect_config_t config = {};
    bool enabled = false;
    bool mono = false;
    int32_t leftMb = 0;
    int32_t rightMb = 0;
    uint32_t channelCount = 2;
    // 只在第一次 process 时打一条日志：确认效果真的进了处理链，
    // 以及 HAL 实际给的格式/通道/访问模式（这些值决定了后面走哪个分支）
    bool processLogged = false;
    // 格式无法识别时只提示一次：否则每帧都打会把日志刷爆
    bool badFormatLogged = false;
};

inline float mbToLinear(int32_t mb) {
    if (mb <= static_cast<int32_t>(kSilenceMb)) return 0.0f;
    return powf(10.0f, static_cast<float>(mb) / 2000.0f);
}

inline float clampUnit(float v) {
    if (v > 1.0f) return 1.0f;
    if (v < -1.0f) return -1.0f;
    return v;
}

inline uint32_t channelCountOf(uint32_t mask) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < 32; ++i) {
        if (mask & (1u << i)) ++n;
    }
    return n == 0 ? 2u : n;
}

/**
 * effect_param_t 里的 value 永远从 data 的 32 位边界开始（AOSP 明确约定），
 * 所以偏移是 psize 向上取整到 4。
 */
inline uint32_t valueOffset(uint32_t psize) {
    return (psize + 3u) & ~3u;
}

int32_t processFloat(const float *src, float *dst, uint32_t frames, uint32_t channels,
                     bool mono, float gl, float gr, bool accumulate) {
    const bool stereo = channels >= 2;
    for (uint32_t i = 0; i < frames; ++i) {
        float l;
        float r;
        if (stereo) {
            l = src[2 * i];
            r = src[2 * i + 1];
        } else {
            l = r = src[i];
        }
        if (mono) {
            const float m = (l + r) * 0.5f;
            l = m;
            r = m;
        }
        if (stereo) {
            const float outL = clampUnit(l * gl);
            const float outR = clampUnit(r * gr);
            if (accumulate) {
                dst[2 * i] = clampUnit(dst[2 * i] + outL);
                dst[2 * i + 1] = clampUnit(dst[2 * i + 1] + outR);
            } else {
                dst[2 * i] = outL;
                dst[2 * i + 1] = outR;
            }
        } else {
            const float outM = clampUnit(l * gl);
            if (accumulate) {
                dst[i] = clampUnit(dst[i] + outM);
            } else {
                dst[i] = outM;
            }
        }
    }
    return 0;
}

int32_t processS16(const int16_t *src, int16_t *dst, uint32_t frames, uint32_t channels,
                   bool mono, float gl, float gr, bool accumulate) {
    const bool stereo = channels >= 2;
    for (uint32_t i = 0; i < frames; ++i) {
        float l;
        float r;
        if (stereo) {
            l = src[2 * i] / 32768.0f;
            r = src[2 * i + 1] / 32768.0f;
        } else {
            l = r = src[i] / 32768.0f;
        }
        if (mono) {
            const float m = (l + r) * 0.5f;
            l = m;
            r = m;
        }
        if (stereo) {
            const int32_t outL = static_cast<int32_t>(l * gl * 32767.0f);
            const int32_t outR = static_cast<int32_t>(r * gr * 32767.0f);
            if (accumulate) {
                dst[2 * i] = static_cast<int16_t>(
                    dst[2 * i] + (outL > 32767 ? 32767 : (outL < -32768 ? -32768 : outL)));
                dst[2 * i + 1] = static_cast<int16_t>(
                    dst[2 * i + 1] + (outR > 32767 ? 32767 : (outR < -32768 ? -32768 : outR)));
            } else {
                dst[2 * i] = static_cast<int16_t>(outL);
                dst[2 * i + 1] = static_cast<int16_t>(outR);
            }
        } else {
            const int32_t outM = static_cast<int32_t>(l * gl * 32767.0f);
            if (accumulate) {
                dst[i] = static_cast<int16_t>(
                    dst[i] + (outM > 32767 ? 32767 : (outM < -32768 ? -32768 : outM)));
            } else {
                dst[i] = static_cast<int16_t>(outM);
            }
        }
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
};

const effect_descriptor_t kDescriptor = {
    { 0x9a1b2c3d, 0x1234, 0x5678, 0x9abc, { 0xde, 0xf0, 0x11, 0x22, 0x33, 0x44 } },
    { 0x9a1b2c3d, 0x1234, 0x5678, 0x9abc, { 0xde, 0xf0, 0x11, 0x22, 0x33, 0x44 } },
    // 这台 HAL：库级要 3.0、effect 级要 2.0，两者分开
    MONOPAN_DESC_API_VERSION,
    // 必须是 HIDL 编码的 INSERT|INSERT_FIRST(0x8)；
    // 写成 legacy 的 0x00010001 会被 AudioFlinger 当成 AUXILIARY 并返回 -3
    MONOPAN_DESC_FLAGS,
    0,
    0,
    "MonoPan",
    "DSH / AppVolume",
};

int32_t monoPanProcess(effect_handle_t self, audio_buffer_t *inBuffer, audio_buffer_t *outBuffer) {
    if (self == nullptr) return -EINVAL;
    MonoPanContext *ctx = reinterpret_cast<MonoPanContext *>(self);
    if (!ctx->enabled) return 0;
    if (inBuffer == nullptr || inBuffer->raw == nullptr) return -EINVAL;

    const uint32_t frames = static_cast<uint32_t>(inBuffer->frameCount);
    if (frames == 0) return 0;

    audio_buffer_t *out = (outBuffer != nullptr && outBuffer->raw != nullptr) ? outBuffer : inBuffer;
    const float gl = mbToLinear(ctx->leftMb);
    const float gr = mbToLinear(ctx->rightMb);
    const bool accumulate =
            (ctx->config.outputCfg.accessMode == EFFECT_BUFFER_ACCESS_ACCUMULATE);

    if (!ctx->processLogged) {
        ctx->processLogged = true;
        // 这条日志回答「效果到底有没有进处理链」：
        // 有 = 链路正常；没有 = 即使 dumpsys 显示 Enabled 也只是挂了名字，没被调用
        logLine("process 首次调用: frames=%u channels=%u format=%#x enabled=%d mono=%d "
                "leftMb=%d rightMb=%d access=%u inPlace=%d",
                frames, ctx->channelCount, ctx->config.inputCfg.format,
                ctx->enabled ? 1 : 0, ctx->mono ? 1 : 0, ctx->leftMb, ctx->rightMb,
                ctx->config.outputCfg.accessMode,
                (inBuffer->raw == out->raw) ? 1 : 0);
    }

    switch (ctx->config.inputCfg.format) {
        case AUDIO_FORMAT_PCM_FLOAT:
            return processFloat(inBuffer->f32, out->f32, frames, ctx->channelCount,
                                ctx->mono, gl, gr, accumulate);
        case AUDIO_FORMAT_PCM_16_BIT:
            return processS16(inBuffer->s16, out->s16, frames, ctx->channelCount,
                              ctx->mono, gl, gr, accumulate);
        case AUDIO_FORMAT_PCM_32_BIT: {
            // 32 位整型先折到 float 再写回，避免不同设备的定点缩放差异
            const int32_t *src = inBuffer->s32;
            int32_t *dst = out->s32;
            const bool stereo = ctx->channelCount >= 2;
            for (uint32_t i = 0; i < frames; ++i) {
                float l;
                float r;
                if (stereo) {
                    l = static_cast<float>(src[2 * i]) / 2147483648.0f;
                    r = static_cast<float>(src[2 * i + 1]) / 2147483648.0f;
                } else {
                    l = r = static_cast<float>(src[i]) / 2147483648.0f;
                }
                if (ctx->mono) {
                    const float m = (l + r) * 0.5f;
                    l = m;
                    r = m;
                }
                if (stereo) {
                    const int32_t outL = static_cast<int32_t>(clampUnit(l * gl) * 2147483520.0f);
                    const int32_t outR = static_cast<int32_t>(clampUnit(r * gr) * 2147483520.0f);
                    if (accumulate) {
                        dst[2 * i] += outL;
                        dst[2 * i + 1] += outR;
                    } else {
                        dst[2 * i] = outL;
                        dst[2 * i + 1] = outR;
                    }
                } else {
                    const int32_t outM = static_cast<int32_t>(clampUnit(l * gl) * 2147483520.0f);
                    if (accumulate) {
                        dst[i] += outM;
                    } else {
                        dst[i] = outM;
                    }
                }
            }
            return 0;
        }
        default:
            // 走到这里说明 SET_CONFIG 给出的 format 不在已知集合内（正常情况应命中
            // 上面的 float/s16/s32 分支）。这台 HAL 的格式在实测布局里能正确读出，
            // 所以这里只是最后一道保护：绝不产出噪声，但留下证据。
            // 按 float 兜底——本机 dumpsys 里该 effect 的 data 就是 float。
            if (!ctx->badFormatLogged) {
                ctx->badFormatLogged = true;
                logLine("process: format=%#x 未匹配已知分支，按 float 兜底处理",
                        ctx->config.inputCfg.format);
            }
            return processFloat(inBuffer->f32, out->f32, frames, ctx->channelCount,
                                ctx->mono, gl, gr, accumulate);
    }
}

int32_t monoPanCommand(effect_handle_t self, uint32_t cmdCode, uint32_t cmdSize,
                       void *pCmdData, uint32_t *replySize, void *pReplyData) {
    MonoPanContext *ctx = reinterpret_cast<MonoPanContext *>(self);
    if (ctx == nullptr) return -EINVAL;

    switch (cmdCode) {
        case EFFECT_CMD_INIT:
            if (replySize != nullptr && pReplyData != nullptr &&
                *replySize >= sizeof(int32_t)) {
                *reinterpret_cast<int32_t *>(pReplyData) = 0;
            }
            return 0;

        case EFFECT_CMD_SET_CONFIG: {
            if (pCmdData == nullptr || cmdSize < sizeof(effect_config_t)) {
                logLine("SET_CONFIG: bad cmdSize=%u", cmdSize);
                return -EINVAL;
            }
            logHex("SET_CONFIG raw", pCmdData, cmdSize);
            if (cmdSize >= kHalConfigSize) {
                // 这台 HAL（android.hardware.audio.service）发 64 字节，与 AOSP 的
                // effect_config_t（32 字节、字段全是 uint32）布局不同。实测原始字节：
                //   每份 32 字节，input 在前、output 在后，两份结构完全一致
                //     +0 / +4   保留，恒 0
                //     +8        samplingRate      （48000 → 80 bb 00 00）
                //     +12       channels          （立体声 → 03 00 00 00）
                //     +28       format            （1 字节枚举，05 = PCM_FLOAT）
                //     +29       accessMode        （1 字节：input=01 READ，output=00 WRITE）
                //
                // 照 AOSP 定义 memcpy 会把采样率(48000=0xbb80)读进 format 字段，
                // process 的 switch 匹配不到任何格式分支、静默 return 0 ——
                // 这就是「效果已 Enabled 但听感毫无变化」的根因。
                const uint8_t *raw = static_cast<const uint8_t *>(pCmdData);
                const uint32_t out = kHalConfigSize / 2;  // 第二份（output）起点
                ctx->config.inputCfg.samplingRate = readU32At(raw + 8);
                ctx->config.inputCfg.channels = readU32At(raw + 12);
                ctx->config.inputCfg.format = raw[28];
                ctx->config.inputCfg.accessMode = raw[29];
                ctx->config.outputCfg.samplingRate = readU32At(raw + out + 8);
                ctx->config.outputCfg.channels = readU32At(raw + out + 12);
                ctx->config.outputCfg.format = raw[out + 28];
                ctx->config.outputCfg.accessMode = raw[out + 29];
                logLine("SET_CONFIG: HAL64 rate=%u chMask=%#x format=%#x access(in=%u out=%u)",
                        ctx->config.inputCfg.samplingRate, ctx->config.inputCfg.channels,
                        ctx->config.inputCfg.format, ctx->config.inputCfg.accessMode,
                        ctx->config.outputCfg.accessMode);
            } else {
                // 其他设备若按 AOSP 的 32 字节布局传来，照原样解析
                memcpy(&ctx->config, pCmdData, sizeof(effect_config_t));
                logLine("SET_CONFIG: AOSP32 rate=%u chMask=%#x format=%#x access=%u",
                        ctx->config.inputCfg.samplingRate, ctx->config.inputCfg.channels,
                        ctx->config.inputCfg.format, ctx->config.outputCfg.accessMode);
            }
            ctx->channelCount = channelCountOf(ctx->config.inputCfg.channels);
            if (replySize != nullptr && pReplyData != nullptr &&
                *replySize >= sizeof(int32_t)) {
                *reinterpret_cast<int32_t *>(pReplyData) = 0;
            }
            return 0;
        }

        case EFFECT_CMD_GET_CONFIG:
            if (pReplyData == nullptr || replySize == nullptr ||
                *replySize < sizeof(effect_config_t)) {
                return -EINVAL;
            }
            memcpy(pReplyData, &ctx->config, sizeof(effect_config_t));
            return 0;

        case EFFECT_CMD_RESET:
            return 0;

        case EFFECT_CMD_ENABLE:
            ctx->enabled = true;
            logLine("enabled");
            if (replySize != nullptr && pReplyData != nullptr &&
                *replySize >= sizeof(int32_t)) {
                *reinterpret_cast<int32_t *>(pReplyData) = 0;
            }
            return 0;

        case EFFECT_CMD_DISABLE:
            ctx->enabled = false;
            if (replySize != nullptr && pReplyData != nullptr &&
                *replySize >= sizeof(int32_t)) {
                *reinterpret_cast<int32_t *>(pReplyData) = 0;
            }
            return 0;

        case EFFECT_CMD_SET_PARAM: {
            // 全参数落日志：cmdSize / psize / vsize 三者对不上时，就是 App 与库的
            // effect_param_t 布局不一致；把原始值打出来才能一次定位
            logLine("SET_PARAM: cmdSize=%u", cmdSize);
            if (pCmdData == nullptr || cmdSize < sizeof(effect_param_t)) {
                logLine("SET_PARAM: 数据太短 (cmdSize=%u needs %zu)", cmdSize,
                        sizeof(effect_param_t));
                return -EINVAL;
            }
            const effect_param_t *p = static_cast<const effect_param_t *>(pCmdData);
            logLine("SET_PARAM: status=%d psize=%u vsize=%u", p->status, p->psize, p->vsize);
            if (p->psize < sizeof(int32_t) || p->vsize < sizeof(int16_t)) {
                logLine("SET_PARAM: psize/vsize 不足");
                return -EINVAL;
            }
            const int32_t param = *reinterpret_cast<const int32_t *>(p->data);
            // value 可能是 4 字节（int 重载）或 2 字节（short 重载）。
            // 这台 ROM 只暴露 setParameter(int[], short[])，传下来的 vsize 就是 2；
            // 照旧的 >= sizeof(int32_t) 判断会把合法的参数拒掉。
            int32_t value;
            if (p->vsize >= sizeof(int32_t)) {
                value = *reinterpret_cast<const int32_t *>(p->data + valueOffset(p->psize));
            } else {
                value = *reinterpret_cast<const int16_t *>(p->data + valueOffset(p->psize));
            }
            logLine("SET_PARAM: param=%d value=%d (vsize=%u)", param, value, p->vsize);
            switch (param) {
                case 0:
                    ctx->mono = (value != 0);
                    break;
                case 1:
                    ctx->leftMb = value;
                    break;
                case 2:
                    ctx->rightMb = value;
                    break;
                default:
                    logLine("SET_PARAM: 未知 param=%d，返回 -EINVAL", param);
                    return -EINVAL;
            }
            if (replySize != nullptr && pReplyData != nullptr &&
                *replySize >= sizeof(int32_t)) {
                *reinterpret_cast<int32_t *>(pReplyData) = 0;
            }
            logLine("SET_PARAM: OK");
            return 0;
        }

        case EFFECT_CMD_GET_PARAM: {
            if (pCmdData == nullptr || pReplyData == nullptr || replySize == nullptr) {
                return -EINVAL;
            }
            effect_param_t *reply = static_cast<effect_param_t *>(pReplyData);
            const effect_param_t *req = static_cast<const effect_param_t *>(pCmdData);
            if (req->psize < sizeof(int32_t)) return -EINVAL;
            const int32_t param = *reinterpret_cast<const int32_t *>(req->data);
            int32_t value = 0;
            switch (param) {
                case 0: value = ctx->mono ? 1 : 0; break;
                case 1: value = ctx->leftMb; break;
                case 2: value = ctx->rightMb; break;
                default: return -EINVAL;
            }
            reply->status = 0;
            reply->psize = sizeof(int32_t);
            reply->vsize = sizeof(int32_t);
            memcpy(reply->data, &param, sizeof(int32_t));
            memcpy(reply->data + valueOffset(reply->psize), &value, sizeof(int32_t));
            *replySize = sizeof(effect_param_t) + valueOffset(sizeof(int32_t)) +
                    sizeof(int32_t);
            return 0;
        }

        case EFFECT_CMD_OFFLOAD:
            // 这个效果必须拿到 PCM 才能做 (L+R)/2 合并，offload 通路里 process
            // 根本不会被调用。以前和下面那组一起 return 0，等于向 AudioFlinger
            // 声明「我支持 offload」，会让效果被排到 bypass 链上。
            // 明确拒绝：应答需要 audio_offload_info_t，我们填不出来，按 AOSP 约定
            // 不支持就返回 -EINVAL。
            logLine("OFFLOAD: 不支持，返回 -EINVAL");
            return -EINVAL;

        case EFFECT_CMD_SET_DEVICE:
        case EFFECT_CMD_SET_VOLUME:
        case EFFECT_CMD_SET_AUDIO_MODE:
        case EFFECT_CMD_SET_CONFIG_REVERSE:
        case EFFECT_CMD_SET_INPUT_DEVICE:
        case EFFECT_CMD_SET_AUDIO_SOURCE:
            // 这些对本效果没有意义，返回 0 让 AudioFlinger 继续走
            return 0;

        default:
            // 任何未处理命令都留一条：如果 SET_PARAM 没走到上面的分支，
            // 这里会打印意外到达的命令码，能直接看出 HAL 传了什么
            logLine("command: 未处理 cmdCode=%u cmdSize=%u", cmdCode, cmdSize);
            return 0;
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
    ctx->enabled = false;
    ctx->mono = false;
    ctx->leftMb = 0;
    ctx->rightMb = 0;
    ctx->channelCount = 2;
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

extern "C" __attribute__((visibility("default")))
audio_effect_library_t AUDIO_EFFECT_LIBRARY_INFO_SYM = {
    AUDIO_EFFECT_LIBRARY_TAG,
    MONOPAN_LIB_API_VERSION,
    "MonoPan",
    "DSH / AppVolume",
    monoPanCreate,
    monoPanRelease,
    monoPanLibGetDescriptor,
};
