# MonoPan

![platform](https://img.shields.io/badge/platform-Android%2010%2B-green)
![license](https://img.shields.io/badge/license-MIT-blue)
![version](https://img.shields.io/badge/version-2.6-orange)
![release](https://img.shields.io/github/v/release/EOOK-ZORE/AppVolume-Monopan?label=release)

一个自定义 Android `AudioEffect` 库：把任意音频会话的立体声**合并为单声道**，并可独立控制左右声道增益。

> 用于补足 AOSP 自带 `downmix` 的能力缺口——它只做「多声道 → 立体声」，
> 对已经是 2 声道的输入不做任何处理，且 `setParameter` 在本类 ROM 上会被拒。

- **状态**：合并声道已在 Lenovo TB-9707F / Android 13 上验证生效
- **许可证**：[MIT](LICENSE)
- **上游**：[TCBOMC/AppVolume](https://github.com/TCBOMC/AppVolume)

---

## 1. 功能

| 参数 | 名称 | 含义 |
| --- | --- | --- |
| `0` | `mono` | `1` = 两耳输出 `(L+R)/2`，`0` = 直通 |
| `1` | `leftMb` | 左声道增益，单位 `0.01 dB`，`<= -6000` 视为静音 |
| `2` | `rightMb` | 右声道增益，单位 `0.01 dB` |

合并与左右增益由同一个 effect 完成，不依赖 `DynamicsProcessing`，也绕开了它的 variant 兼容问题。

支持 `PCM_FLOAT` / `PCM_16_BIT` / `PCM_32_BIT` 三种格式，并正确处理 `ACCUMULATE` 访问模式。

---

## 2. 工作原理

通过 Magisk 模块把 `libmonopan.so` 放进 `/vendor/lib*/soundfx/`，并在
`/vendor/etc/audio_effects.xml` 中注册 `<library>` 与 `<effect>`，由 audio HAL 在开机时加载。

上层应用（如 AppVolume）通过 Shizuku 等取得目标会话的 session id，再以
`AudioEffect` 挂载本效果并下发参数，即可在音频链路中插入 `(L+R)/2` 处理。

```
App ──AudioEffect──► AudioFlinger ──► libmonopan.so(process) ──► HAL ──► 扬声器
```

---

## 3. 兼容性

### 已验证

| 项目 | 值 |
| --- | --- |
| 设备 | Lenovo TB-9707F（拯救者 Y700） |
| 系统 | Android 13（SDK 33） |
| 平台 | 高通 taro（`ro.boot.product.vendor.sku` 为空） |
| audio HAL | 32 位 HIDL，`/vendor/bin/hw/android.hardware.audio.service` |
| Root | Magisk |

### 关键版本要求（本机实测）

| 字段 | 要求 | 说明 |
| --- | --- | --- |
| `AELI.version` | **3.0** | 库级校验，否则 `Unsupported major version` |
| `descriptor.apiVersion` | **2.0** | effect 级校验，与库版本不同，否则进 `Skipped effects` |
| `descriptor.flags` | **0x8** | HIDL 编码的 `INSERT \| INSERT_FIRST` |

> 其他设备/ROM 可能要求不同值，可用 `build_monopan.ps1` 的 `-LibApi` / `-DescApi` 参数调整。

---

## 4. 构建

需要 Android NDK（默认路径 `F:\Android\sdk\ndk\27.0.12077973`，可用 `-Ndk` 覆盖）。

```powershell
powershell -ExecutionPolicy Bypass -File cpp/build_monopan.ps1
```

产物：

```
dist/build/arm64-v8a/libmonopan.so      # 64 位 HAL 用
dist/build/armeabi-v7a/libmonopan.so    # 32 位 HAL 用
```

> 必须同时提供两套：本机 HAL 是 32 位进程，只搜 `/vendor/lib/soundfx/`。
> 库必须静态链接 libc++（`-static-libstdc++`），设备 `/vendor` 里没有 `libc++_shared.so`。

---

## 5. 安装

Release 提供两个文件，**需要配合使用**：

| 文件 | 作用 |
| --- | --- |
| `MonoPanEffect-2.6.zip` | Magisk 模块：音效库（32/64 位）与 `audio_effects.xml` 配置 |
| `AppVolume-1.9.4-panrestore.apk` | 配套 App：提供「合并声道」开关，负责把效果挂到目标会话 |

模块负责音效本身，App 负责挂载与下发参数。只装模块不会自动生效，需要 App 侧对目标应用开启开关。

安装步骤：

1. 在 Magisk App 中安装模块包，重启设备
2. 安装配套 APK（覆盖安装即可，`versionCode 18`）

> 配套 App 基于上游 [AppVolume](https://github.com/TCBOMC/AppVolume) 1.9.4 定制，
> 源码不在本仓库，仅提供编译产物作为配套组件。

模块会把 `.so` 铺到四个位置（32/64 位 × `/system` `/vendor`）：

```
system/lib/soundfx/libmonopan.so
system/lib64/soundfx/libmonopan.so
system/vendor/lib/soundfx/libmonopan.so
system/vendor/lib64/soundfx/libmonopan.so
```

SELinux 使用 `system_lib_file`（`customize.sh` 中处理）。

---

## 6. 验证

```sh
# 0. 模块是否真的启用（存在 disable 文件说明没挂载）
su -c 'ls /data/adb/modules/monopan_effect/disable'

# 1. 注册是否成功
su -c 'dumpsys media.audio_flinger | grep -B2 -A8 -i monop'

# 2. 库侧日志
adb logcat -s MonoPanEffect
```

**期望输出**：

```
SET_CONFIG: HAL64 rate=48000 chMask=0x3 format=0x5 access(in=1 out=0)
SET_PARAM: param=0 value=1 (vsize=2)
SET_PARAM: OK
enabled
process 首次调用: frames=1920 channels=2 format=0x5 enabled=1 mono=1 ... inPlace=1
```

| 现象 | 含义 |
| --- | --- |
| `format=0x5` | 布局解析正确（若为 `0xbb80` 说明 64 字节布局解析错位） |
| `enabled` 且 `enabled=1` | `EFFECT_CMD_ENABLE` 到达库 |
| `process 首次调用` | 效果真的进了处理链 |
| `未匹配已知分支，按 float 兜底` | 布局又变了，需重新 dump 原始字节 |

---

## 7. 踩坑记录

调试中确认过的关键约束，换设备时优先复核：

1. **两道独立版本校验**，期望值不同：`AELI.version` → 3.0，`descriptor.apiVersion` → 2.0
2. **`flags` 有两套编码**：legacy 的 `0x00010001` 会被新编码读成 `AUXILIARY`，
   AudioFlinger 直接返回 `INVALID_OPERATION(-3)`，且**在库的 `create_effect` 之前**就拒绝
3. **`setParameter(int[], short[])` 的 value 只有 2 字节**，解析必须按实际 `vsize` 取 `int32` 或 `int16`
4. **`SET_CONFIG` 是 64 字节，不是 AOSP 的 32 字节**：每份 32 字节、input 在前 output 在后，
   `+8`=采样率、`+12`=声道掩码、`+28`=`format`（**1 字节**）、`+29`=`accessMode`（**1 字节**）。
   按 AOSP 定义 `memcpy` 会让 `format` 读到采样率 `0xbb80`，`process` 静默透传
5. **`EFFECT_CMD_OFFLOAD` 必须返回 `-EINVAL`**：返回 0 等于声明支持 offload，
   AudioFlinger 会把效果排到 bypass 链上，`process` 不会被执行
6. **HAL 进程的 I 级 logcat 打不出来**，日志走 E 级（`__android_log_print`）；
   `cat /dev/kmsg` 会阻塞且 HAL 进程未必有写权限，查内核日志用 `dmesg`
7. **NDK 不带 `hardware/audio_effect.h`**，头文件为自包含摘录（`monopan_api.h`）

---

## 8. 目录结构

```
monopan/
├── cpp/
│   ├── monopan.cpp           效果实现（process / command / 库入口）
│   ├── monopan_api.h         自包含的 legacy AudioEffect ABI 定义
│   └── build_monopan.ps1     双 ABI 编译脚本
├── module/                   Magisk 模块模板
│   ├── module.prop
│   ├── customize.sh          安装时设置权限与 SELinux 上下文
│   ├── post-fs-data.sh       开机再次修正权限
│   └── system/               audio_effects.xml 与 .so 的挂载源
├── docs/                     排查记录与实现说明
└── dist/                     构建产物（不进版本库）
```

---

## 9. 文档

| 文档 | 内容 |
| --- | --- |
| [MonoPan-HAL研究全记录.md](docs/MonoPan-HAL研究全记录.md) | 六轮 HAL 排查的完整技术记录、加载路径分析与约束汇总 |
| [MonoPan-2.6-合并声道修复.md](docs/MonoPan-2.6-合并声道修复.md) | 合并声道不生效的完整排查历程与根因 |
| [MonoPan-实现思路与反思.md](docs/MonoPan-实现思路与反思.md) | 设计取舍、实现步骤与复盘 |

---

## 10. 上游与许可

本项目以 **MIT** 许可发布，部分代码与思路衍生自
[TCBOMC/AppVolume](https://github.com/TCBOMC/AppVolume)（MIT，Copyright (c) 2026 TRSEIMC）。
按 MIT 要求，原始版权与许可声明一并保留于 [LICENSE](LICENSE)。

`cpp/monopan_api.h` 中的结构体与常量按 AOSP（Apache-2.0）定义摘录，仅保留 ABI 所需的 POD 布局。
`module/system/vendor/etc/audio_effects.xml` 为对应设备的厂商配置文件，仅供本机适配参考。

本项目为独立项目，并非 AppVolume 的官方分支。
