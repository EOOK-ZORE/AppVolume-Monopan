# MonoPan v1.1.0

Android **单声道合并音效**库。Magisk 模块注册自定义 `AudioEffect`，配套 App 将它挂载到目标音频会话。MonoPan 把立体声合并为单声道，并提供可选左右增益。配套 App 的「声道位置」仍由 DynamicsProcessing（DP）负责。

> **刷入前请核对机型。** 模块提供 32 位和 64 位库，两份静态 `audio_effects.xml` 仅针对 Lenovo TB-9707F / kona 适配。在其他设备上直接覆盖厂商配置可能导致音效丢失或无声。

![release](https://img.shields.io/github/v/release/EOOK-ZORE/AppVolume-Monopan) ![platform](https://img.shields.io/badge/platform-Android%2010%2B-green) ![abi](https://img.shields.io/badge/ABI-arm64--v8a%20%7C%20armeabi--v7a-orange) ![license](https://img.shields.io/badge/license-MIT-blue)

## 相关项目与版本选型

| 使用场景 | 推荐项目 | 权限要求 |
| --- | --- | --- |
| 只需每应用音量与左右声道平衡 | [TCBOMC/AppVolume](https://github.com/TCBOMC/AppVolume)（上游官方版） | 免 Root，需 Shizuku |
| 声道平衡失效、音效中断或播放会话识别不全 | [EOOK-ZORE/AppVolume](https://github.com/EOOK-ZORE/AppVolume)（全机型兼容适配版，`v1.7.6-compat` 线） | 免 Root，需 Shizuku |
| 将立体声合并为单声道 `(L+R)/2` | [EOOK-ZORE/AppVolume-Monopan](#下载)（本仓库，Magisk 模块 + 配套客户端） | 需 Root、Magisk 和 Shizuku |

## 功能

- **合并声道**：`(L+R)/2` 复制到两个声道，把只在单侧的内容送到两耳
- **左右声道增益**：每声道独立增益，单位 `0.01 dB`
- **三种格式支持**：`PCM_FLOAT` / `PCM_16_BIT` / `PCM_32_BIT`，并正确处理 `ACCUMULATE` 访问模式
- **按会话挂载**：只作用于指定音频会话，未配置的应用完全透明

| 参数 | 名称 | 含义 |
| --- | --- | --- |
| `0` | `mono` | `1` = 两耳输出 `(L+R)/2`，`0` = 保持声道分离（增益仍有效） |
| `1` | `leftMb` | 左声道增益，`0.01 dB`，`<= -6000` 视为静音 |
| `2` | `rightMb` | 右声道增益，同上 |

## 工作原理

`AudioEffect` 是 Android 平台提供的音频效果扩展点。本库实现为一个 insert effect，由 audio HAL 在开机时从 `/vendor/etc/audio_effects.xml` 加载：

1. Magisk 模块把 `libmonopan.so` 放进 `/vendor/lib*/soundfx/`，并在 `audio_effects.xml` 注册
2. 配套 App 通过 [Shizuku](https://shizuku.rikka.app/) 取得目标会话的 session id
3. 以 `AudioEffect` 挂载本效果并下发参数，音频链路中即插入 `(L+R)/2` 处理

```
App ──AudioEffect──► AudioFlinger ──► libmonopan.so(process) ──► HAL ──► 扬声器
```

合并逻辑本身只有一行——`(l + r) * 0.5f`，难点在系统集成层，见 [踩坑记录](#踩坑记录)。

## 关于杜比音效

自 **v1.1.0** 起，模块默认保留原厂杜比全景声（Dolby Atmos）注册，与 MonoPan 共存。在 Lenovo TB-9707F / kona 上实测，MonoPan 处理目标 track session，DAP 处理输出混音（session 0），两者串联播放正常。

主配置和 `sku_taro` 配置各恢复 17 行，包括 `dap`、`dvl`、`gamedap`、五个 `dlb_*_listener` 及其流绑定。原厂 `vqe` 状态保持不变，主配置中注释，`sku_taro` 中启用。

**从旧版升级**时，如果曾手动停用以下服务，请在设备终端中恢复相应的软件包并重启。模块不会自行更改软件包启用状态。未停用过的用户无需执行。

```sh
su -c 'pm enable --user 0 com.dolby.daxservice'
su -c 'pm enable --user 0 com.dolby.dolbyvisionservice'
```

## 使用要求

- Android 10+（minSdk 29）
- Magisk（模块以 overlay 方式注入，可随时卸载回滚）
- [Shizuku](https://shizuku.rikka.app/)（供配套 App 读取目标音频会话 ID）
- 配套 [AppVolume](#下载) 用于挂载效果与下发参数
- 已验证设备：Lenovo TB-9707F（Android 13 / SDK 33，高通 kona，32 位 HIDL audio HAL）

> 其他设备可能对 `AELI.version`（需 3.0）与 `descriptor.apiVersion`（需 2.0）有不同要求，
> 可用 `build_monopan.ps1` 的 `-LibApi` / `-DescApi` 参数重新编译；`module/system/vendor/etc/audio_effects.xml` 也需按目标设备的原厂配置适配。

## 下载

模块 [v1.1.0](https://github.com/EOOK-ZORE/AppVolume-Monopan/releases/tag/v1.1.0)（`versionCode=19`）与配套客户端分别下载。发布页提供更新日志与模块校验值。

| 文件 | 说明 |
| --- | --- |
| [`MonoPanEffect-1.1.0.zip`](https://github.com/EOOK-ZORE/AppVolume-Monopan/releases/download/v1.1.0/MonoPanEffect-1.1.0.zip) | Magisk 模块：音效库（32/64 位）与 `audio_effects.xml` 配置 |
| [`AppVolume-1.9.4-panrestore.apk`](https://github.com/EOOK-ZORE/AppVolume-Monopan/releases/download/v1.1.0/AppVolume-1.9.4-panrestore.apk) | 配套 App：提供「合并声道」开关，负责把效果挂到目标会话 |

模块负责音效本身，App 负责挂载与下发参数，**两者需要配合使用**。

> **配套客户端** `AppVolume-1.9.4-panrestore.apk` 基于上游 [AppVolume](https://github.com/TCBOMC/AppVolume) `1.9.4`（MIT）定制，独立于 [EOOK-ZORE/AppVolume](https://github.com/EOOK-ZORE/AppVolume) 的 `1.7.6-compat` 免 Root 分支。该客户端的源码既不在本仓库，也不在该分支中。上游官方版和免 Root 兼容版均不提供 MonoPan 的「合并声道」开关。

## 安装

1. 在 Magisk App 中刷入 `MonoPanEffect-1.1.0.zip`，重启设备
2. 启动 Shizuku，安装配套 `AppVolume-1.9.4-panrestore.apk`（`versionCode 18`）并授予 Shizuku 权限
3. 确认模块未处于禁用状态：`ls /data/adb/modules/monopan_effect/disable` 应不存在
4. 曾手动停用杜比服务的用户按「[关于杜比音效](#关于杜比音效)」恢复相应服务并重启

模块会把 `.so` 铺到四个位置（32/64 位 × `/system` `/vendor`）：

```
system/lib/soundfx/libmonopan.so
system/lib64/soundfx/libmonopan.so
system/vendor/lib/soundfx/libmonopan.so
system/vendor/lib64/soundfx/libmonopan.so
```

安装阶段校验四份库及两份 XML 并设置权限 `0644`。库优先使用 `system_lib_file`，失败时尝试 `vendor_file`。XML 使用 `vendor_configs_file`。开机挂载前仅在模块目录内重新设置 SELinux 上下文。

**卸载 / 回滚**：在 Magisk App 中停用或卸载模块并重启即可撤销文件覆盖。手动更改的软件包状态需单独恢复。

## 构建

在仓库根目录用 Windows PowerShell 和 Android NDK 构建。默认 NDK 路径为 `F:\Android\sdk\ndk\27.0.12077973`。

```powershell
# 双 ABI Release，一键编译、校验并打包
powershell -ExecutionPolicy Bypass -File cpp/build_monopan.ps1

# 双 ABI 只编译和校验
powershell -ExecutionPolicy Bypass -File cpp/build_monopan.ps1 -NoPackage

# 单 ABI 调试，指定本机 NDK 目录
powershell -ExecutionPolicy Bypass -File cpp/build_monopan.ps1 -Ndk "F:\Android\sdk\ndk\27.0.12077973" -Abis armeabi-v7a -DebugLog -NoPackage
```

脚本从 [module.prop](module/module.prop) 读取版本。默认 `-Api 33`、`-LibApi 3`、`-DescApi 2`，后两项可分别选 `2` 或 `3`。`-Abis` 默认包含 `arm64-v8a` 和 `armeabi-v7a`。只构建其中一种时自动跳过打包。

| 产物 | 用途 |
| --- | --- |
| `dist/build/arm64-v8a/libmonopan.so` | 64 位 HAL |
| `dist/build/armeabi-v7a/libmonopan.so` | 32 位 HAL，包括已验证设备 |
| `dist/MonoPanEffect-1.1.0.zip` | Magisk 模块，配套 APK 单独下载 |

脚本用 NDK 的 `llvm-readelf` 核对 ELF 位数、ARM 架构、动态库类型及 `AELI` 导出，并拒绝依赖 `libc++_shared.so` 的库。两套库都通过后，脚本在独立暂存目录合并模板与四份库，生成使用正斜杠路径的 ZIP，检查根目录及必需文件，最后输出字节数和 SHA-256。

## 验证

### 主机自测

[tests/test_monopan.cpp](tests/test_monopan.cpp) 通过 `MONOPAN_HOST_TEST` 屏蔽 Android 日志，直接包含真实的 [monopan.cpp](cpp/monopan.cpp)。用支持 C++17 的 clang++ 即可，无需 NDK 或 Android 运行时。以下命令在仓库根目录执行。

```powershell
New-Item -ItemType Directory -Force dist/build | Out-Null
clang++ -std=c++17 -Wall -Wextra -pedantic tests/test_monopan.cpp -o dist/build/test_monopan.exe
./dist/build/test_monopan.exe
```

成功时输出 `MonoPan tests passed`。覆盖配置往返与拒绝、两种参数宽度、短请求和短应答、启停、三种 PCM 原地与异地处理、单声道合并、左右增益、静音及饱和累加。主机自测只覆盖当前进程位宽，NDK 双 ABI 编译时分别检查两套布局断言。

### 设备验证

在配套 App 中为正在播放的应用启用「合并声道」，用左右声道内容不同的素材试听。在设备终端查看模块状态、效果链与日志。

```sh
su -c 'test -f /data/adb/modules/monopan_effect/module.prop && test ! -e /data/adb/modules/monopan_effect/disable && echo enabled'
su -c 'dumpsys media.audio_flinger | grep -i -B 2 -A 8 -E "monopan|dolby|dap"'
su -c 'logcat -d -s MonoPanEffect'
```

核对 MonoPan 位于目标 track session，杜比启用时 DAP 位于 session 0。合并后，原本只在一侧的内容应能在两耳听到。关闭合并后再次检查左右分离与 DP 声道位置。

32 位 HAL 使用 48 kHz 立体声浮点 PCM 时，Release 日志示例如下。

```text
SET_CONFIG: size=64 rate=48000 chMask=0x3 format=0x5 access(in=1 out=0)
enabled
```

64 位 HAL 对应 `size=112`。如需查看完整配置 hex dump、`SET_PARAM` 编号与值、`process` 首次调用日志，可加 `-DebugLog` 重新构建。调试库还会尝试写入 `/dev/kmsg`，是否成功取决于 HAL 权限。

## 踩坑记录

1. **配置大小由 HAL 进程位宽决定。** [AOSP 的 effect_config_t](https://android.googlesource.com/platform/system/media/+/refs/heads/main/audio/include/system/audio_effect.h) 包含输入和输出两份 `buffer_config_t`。早期自写头文件漏掉 `buffer`、`bufferProvider` 和 `mask`，也写错了字段宽度，导致标准 32 位 ABI 的 64 字节配置被误判为厂商私有布局。下表偏移均相对各自的 `buffer_config_t` 起点。

   | HAL 位宽 | 单份大小 | `effect_config_t` | `samplingRate` | `channels` | `format` | `accessMode` | `mask` |
   | --- | --- | --- | --- | --- | --- | --- | --- |
   | 32 位 | 32 | 64 | +8 | +12 | +28 | +29 | +30 |
   | 64 位 | 56 | 112 | +16 | +20 | +48 | +49 | +50 |

2. **库和效果分别校验版本。** 已验证设备要求 `AELI.version` 为 3.0，`descriptor.apiVersion` 为 2.0。使用 `INSERT | INSERT_FIRST`（`0x8`）。此前的 `0x00010001` 会被判为 `AUXILIARY`，在创建效果前即被拒绝。
3. **参数值有两种宽度。** `setParameter(int[], short[])` 传入 2 字节值，int 重载传入 4 字节值。读取前需检查头部、参数、对齐后的位置和值长度。
4. **处理依赖 PCM。** `EFFECT_CMD_OFFLOAD` 返回 `-EINVAL`。未启用时 `process` 返回 `-ENODATA`，未知格式或输出帧数不足时返回 `-EINVAL`，均不写输出。控制线程预计算增益，处理线程无锁读取配置快照和控制参数。
5. **NDK 不带完整平台头文件。** [monopan_api.h](cpp/monopan_api.h) 保留必要的 ABI 定义和编译期布局检查。

## 目录结构

```
monopan/
├── cpp/
│   ├── monopan.cpp           效果实现（process / command / 库入口）
│   ├── monopan_api.h         自包含的 legacy AudioEffect ABI 定义
│   └── build_monopan.ps1     双 ABI 构建、ELF 校验和 Magisk 打包
├── tests/
│   └── test_monopan.cpp      C++17 主机自测
├── module/                   Magisk 模块模板
│   ├── META-INF/             Magisk 刷机脚本（update-binary / updater-script）
│   ├── module.prop
│   ├── customize.sh          安装时设置权限与 SELinux 上下文
│   ├── post-fs-data.sh       挂载前修正模块文件的 SELinux 上下文
│   └── system/               audio_effects.xml 配置（打包时合入两套 .so）
├── docs/                     排查记录与实现说明
└── dist/                     构建产物（不进版本库）
```

## 文档

以下文档保留历史排查过程与原始数据，ABI 和杜比共存结论以各篇顶部的 v1.1.0 勘误为准。

| 文档 | 内容 |
| --- | --- |
| [MonoPan-HAL研究全记录.md](docs/MonoPan-HAL研究全记录.md) | 六轮 HAL 排查的完整技术记录、加载路径分析与约束汇总 |
| [MonoPan-2.6-合并声道修复.md](docs/MonoPan-2.6-合并声道修复.md) | 合并声道不生效的完整排查历程与根因 |
| [MonoPan-实现思路与反思.md](docs/MonoPan-实现思路与反思.md) | 设计取舍、实现步骤与复盘 |

## License

本项目以 **MIT** 许可发布，部分代码与思路衍生自
[TCBOMC/AppVolume](https://github.com/TCBOMC/AppVolume)（MIT，Copyright (c) 2026 TRSEIMC）。
按 MIT 要求，原始版权与许可声明一并保留于 [LICENSE](LICENSE)。

`cpp/monopan_api.h` 中的结构体与常量按 AOSP（Apache-2.0）定义摘录，仅保留 ABI 所需的 POD 布局。
`module/system/vendor/etc/audio_effects.xml` 为对应设备的厂商配置文件，仅供本机适配参考。

本项目为独立项目，并非 AppVolume 的官方分支。
