// clang++ -std=c++17 -Wall -Wextra -pedantic tests/test_monopan.cpp -o test_monopan
// 仅替换 Android 日志。所有请求经真实的 AELI 和 effect_interface_s 进入效果库。
#ifndef MONOPAN_HOST_TEST
#define MONOPAN_HOST_TEST
#endif
#include "../cpp/monopan.cpp"

#include <array>
#include <cstdio>
#include <cstdlib>

namespace {

#define CHECK(expr) do { \
    if (!(expr)) { \
        std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
        std::exit(EXIT_FAILURE); \
    } \
} while (false)

struct Effect {
    effect_handle_t handle = nullptr;

    Effect() {
        CHECK(AELI.create_effect(&kMonoPanUuid, 42, 1, &handle) == 0);
        CHECK(handle && *handle && !(*handle)->process_reverse);
        CHECK(status(EFFECT_CMD_INIT) == 0);
    }
    ~Effect() { CHECK(AELI.release_effect(handle) == 0); }

    int32_t command(uint32_t code, void *data, uint32_t bytes, void *reply, uint32_t &size) {
        return (*handle)->command(handle, code, bytes, data, &size, reply);
    }
    int32_t status(uint32_t code, void *data = nullptr, uint32_t bytes = 0) {
        int32_t reply = -1;
        uint32_t size = sizeof(reply);
        const auto rc = command(code, data, bytes, &reply, size);
        if (rc == 0) CHECK(size == sizeof(reply) && reply == 0);
        return rc;
    }
    int32_t configure(effect_config_t config) {
        return status(EFFECT_CMD_SET_CONFIG, &config, sizeof(config));
    }
    int32_t process(audio_buffer_t &in, audio_buffer_t &out) {
        return (*handle)->process(handle, &in, &out);
    }
    template <typename T>
    void set(int32_t param, T value) {
        // 故意令整个命令错开一个字节，包括头、参数编号和值。
        const effect_param_t header{0, sizeof(param), sizeof(value)};
        constexpr size_t bytes = sizeof(header) + sizeof(param) + sizeof(value);
        alignas(4) uint8_t wire[bytes + 1]{};
        memcpy(wire + 1, &header, sizeof(header));
        memcpy(wire + 1 + sizeof(header), &param, sizeof(param));
        memcpy(wire + 1 + sizeof(header) + sizeof(param), &value, sizeof(value));
        CHECK(status(EFFECT_CMD_SET_PARAM, wire + 1, bytes) == 0);
    }
};

effect_config_t configFor(uint8_t format, uint32_t mask = 3) {
    effect_config_t config{};
    auto &in = config.inputCfg;
    in.samplingRate = 48000;
    in.channels = mask;
    in.format = format;
    in.accessMode = EFFECT_BUFFER_ACCESS_READ;
    in.mask = 0x1f;
    config.outputCfg = in;
    config.outputCfg.accessMode = EFFECT_BUFFER_ACCESS_WRITE;
    return config;
}

void testConfig() {
    Effect fx;
    auto good = configFor(AUDIO_FORMAT_PCM_FLOAT);
    float samples[4]{};
    good.inputCfg.buffer = {2, {samples}};
    good.outputCfg.bufferProvider.cookie = samples;
    good.outputCfg.mask = 0x1e;
    CHECK(fx.status(EFFECT_CMD_SET_CONFIG, &good, sizeof(good)) == 0);
    CHECK(fx.status(EFFECT_CMD_SET_CONFIG, nullptr, sizeof(good)) == -EINVAL);
    CHECK(fx.status(EFFECT_CMD_SET_CONFIG, &good, sizeof(good) - 1) == -EINVAL);
    CHECK(fx.status(EFFECT_CMD_SET_CONFIG, &good, sizeof(good) + 1) == -EINVAL);
    CHECK(fx.configure(configFor(AUDIO_FORMAT_PCM_FLOAT, 7)) == -EINVAL);
    CHECK(fx.configure(configFor(AUDIO_FORMAT_PCM_FLOAT, 0)) == -EINVAL);
    CHECK(fx.configure(configFor(0xff)) == -EINVAL);
    auto bad = good;
    bad.outputCfg.format = AUDIO_FORMAT_PCM_16_BIT;
    CHECK(fx.configure(bad) == -EINVAL);
    bad = good;
    bad.outputCfg.channels = 1;
    CHECK(fx.configure(bad) == -EINVAL);
    bad = good;
    bad.inputCfg.samplingRate = bad.outputCfg.samplingRate = 0;
    CHECK(fx.configure(bad) == -EINVAL);
    bad.outputCfg.samplingRate = 44100;
    bad.inputCfg.samplingRate = 48000;
    CHECK(fx.configure(bad) == -EINVAL);

    std::array<uint8_t, sizeof(good) + 1> reply{};
    reply.fill(0xa5);
    const auto untouched = reply;
    uint32_t size = sizeof(good) - 1;
    CHECK(fx.command(EFFECT_CMD_GET_CONFIG, nullptr, 0, reply.data(), size) == -EINVAL);
    CHECK(reply == untouched);
    size = reply.size();
    CHECK(fx.command(EFFECT_CMD_GET_CONFIG, nullptr, 0, reply.data(), size) == 0);
    CHECK(size == sizeof(good) && reply.back() == 0xa5);
    CHECK(memcmp(&good, reply.data(), size) == 0);
}

void testParams() {
    Effect fx;
    fx.set(1, int16_t{-600});
    fx.set(2, int32_t{-70000});  // 超出 int16_t 范围，可识别被截断的 4 字节值
    // 以独立的 32 位字描述线格式，避免和实现共用偏移计算。
    int32_t request[] = {0, 4, 4, 1, 123};
    for (uint32_t n = 0; n < sizeof(request); ++n) {
        CHECK(fx.status(EFFECT_CMD_SET_PARAM, request, n) == -EINVAL);
    }
    CHECK(fx.status(EFFECT_CMD_SET_PARAM, nullptr, sizeof(request)) == -EINVAL);
    request[1] = -1;
    CHECK(fx.status(EFFECT_CMD_SET_PARAM, request, sizeof(request)) == -EINVAL);
    request[1] = 4;
    request[2] = 3;
    CHECK(fx.status(EFFECT_CMD_SET_PARAM, request, sizeof(request)) == -EINVAL);
    request[2] = 2;
    CHECK(fx.status(EFFECT_CMD_SET_PARAM, request, 17) == -EINVAL);
    request[2] = 4;

    std::array<uint8_t, 24> reply{};
    reply.fill(0xcc);
    const auto untouched = reply;
    uint32_t size = 3;
    CHECK(fx.command(EFFECT_CMD_SET_PARAM, request, sizeof(request), reply.data(), size) == -EINVAL);
    CHECK(fx.command(EFFECT_CMD_ENABLE, nullptr, 0, reply.data(), size) == -EINVAL);
    size = 19;
    CHECK(fx.command(EFFECT_CMD_GET_PARAM, request, 16, reply.data(), size) == -EINVAL);
    size = reply.size();
    CHECK(fx.command(EFFECT_CMD_GET_PARAM, request, 15, reply.data(), size) == -EINVAL);
    CHECK(fx.command(EFFECT_CMD_GET_PARAM, request, 11, reply.data(), size) == -EINVAL);
    CHECK(reply == untouched);
    for (int32_t param : {1, 2}) {
        request[3] = param;
        size = reply.size() - 1;
        CHECK(fx.command(EFFECT_CMD_GET_PARAM, request, 16, reply.data() + 1, size) == 0);
        const int32_t expected[] = {0, 4, 4, param, param == 1 ? -600 : -70000};
        CHECK(size == sizeof(expected) && memcmp(reply.data() + 1, expected, size) == 0);
        CHECK(reply.front() == 0xcc && reply[21] == 0xcc);
    }
    CHECK(fx.status(EFFECT_CMD_OFFLOAD) == -EINVAL);
    CHECK(fx.status(EFFECT_CMD_SET_PARAM_DEFERRED) == -EINVAL);
    CHECK(fx.status(0xffff) == -EINVAL);
    for (auto code : {EFFECT_CMD_SET_DEVICE, EFFECT_CMD_SET_VOLUME, EFFECT_CMD_SET_AUDIO_MODE,
                      EFFECT_CMD_SET_CONFIG_REVERSE, EFFECT_CMD_SET_INPUT_DEVICE,
                      EFFECT_CMD_SET_AUDIO_SOURCE}) {
        CHECK(fx.command(code, nullptr, 0, nullptr, size) == 0);
    }
}

template <typename T>
void testPcm(uint8_t format, T peak, T floor, T half) {
    Effect fx;
    auto config = configFor(format);
    using Samples = std::array<T, 4>;
    const Samples original{peak, floor, T{1}, T{-1}};
    Samples src = original;
    Samples dst{T{1}, T{1}, T{1}, T{1}};
    const auto guard = dst;
    audio_buffer_t in{2, {src.data()}};
    audio_buffer_t out{2, {dst.data()}};
    CHECK(fx.process(in, out) == -ENODATA && dst == guard);
    CHECK(fx.status(EFFECT_CMD_ENABLE) == 0);
    CHECK(fx.process(in, out) == -EINVAL && dst == guard);  // 未配置
    CHECK(fx.configure(config) == 0);
    out.frameCount = 1;
    CHECK(fx.process(in, out) == -EINVAL && dst == guard);
    out.frameCount = 2;
    CHECK(fx.process(in, out) == 0 && dst == original && src == original);
    CHECK(fx.process(in, in) == 0 && src == original);

    fx.set(0, int16_t{1});
    src = {half, 0, 0, static_cast<T>(-half)};
    const T quarter = static_cast<T>(half / 2);
    const T negative = static_cast<T>(-quarter);
    const Samples mono{quarter, quarter, negative, negative};
    CHECK(fx.process(in, out) == 0 && dst == mono);
    CHECK(fx.process(in, in) == 0 && src == mono);

    fx.set(1, int32_t{-2000});  // -20 dB
    fx.set(2, int16_t{-6000});
    CHECK(fx.process(in, out) == 0);
    CHECK(std::abs(dst[0] - quarter * 0.1) < 0.00001 && dst[2] == -dst[0]);
    CHECK(dst[1] == 0 && dst[3] == 0);
    fx.set(1, int16_t{-6000});
    fx.set(2, int32_t{0});
    CHECK(fx.process(in, out) == 0);
    CHECK(dst[0] == 0 && dst[2] == 0 && dst[1] == quarter && dst[3] == negative);

    fx.set(0, int32_t{0});
    fx.set(1, int16_t{0});
    config.outputCfg.accessMode = EFFECT_BUFFER_ACCESS_ACCUMULATE;
    CHECK(fx.configure(config) == 0);
    src = dst = {peak, floor, quarter, negative};
    const Samples saturated{peak, floor, half, static_cast<T>(-half)};
    CHECK(fx.process(in, out) == 0 && dst == saturated);
    CHECK(fx.process(in, in) == 0 && src == saturated);

    CHECK(fx.configure(configFor(format, 1)) == 0);
    dst = guard;
    CHECK(fx.process(in, out) == 0);
    CHECK(dst[0] == peak && dst[1] == floor && dst[2] == guard[2] && dst[3] == guard[3]);
    CHECK(fx.status(EFFECT_CMD_DISABLE) == 0);
    dst = guard;
    CHECK(fx.process(in, out) == -ENODATA && dst == guard);
    CHECK(fx.process(in, in) == -ENODATA && src == saturated);
}

}  // namespace

int main() {
    testConfig();
    testParams();
    testPcm<float>(AUDIO_FORMAT_PCM_FLOAT, 1.0f, -1.0f, 0.5f);
    testPcm<int16_t>(AUDIO_FORMAT_PCM_16_BIT, INT16_MAX, INT16_MIN, 10000);
    testPcm<int32_t>(AUDIO_FORMAT_PCM_32_BIT, INT32_MAX, INT32_MIN, 200000000);
    std::puts("MonoPan tests passed");
}
