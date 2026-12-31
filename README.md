# MonoPan

Android **单声道合并音效**库。通过 Magisk 模块注入自定义 `AudioEffect`，把任意音频会话的立体声合并为单声道，并可独立控制左右声道增益——用于补足 AOSP 自带 `downmix` 只做「多声道 → 立体声」、对已是 2 声道的输入不做处理的缺口。

![release](https://img.shields.io/github/v/release/EOOK-ZORE/AppVolume-Monopan) ![platform](https://img.shields.io/badge/platform-Android%2010%2B-green) ![abi](https://img.shields.io/badge/ABI-arm64--v8a%20%7C%20armeabi--v7a-orange) ![license](https://img.shields.io/badge/license-MIT-blue)

## 相关项目与版本选型

| 使用场景 | 推荐项目 | 权限要求 |
| --- | --- | --- |
| 只需每应用音量与左右声道平衡 | [TCBOMC/AppVolume](https://github.com/TCBOMC/AppVolume)（上游官方版） | 免 Root，需 Shizuku |
| 声道平衡失效，日志提示 `variant 1 not available` | [EOOK-ZORE/AppVolume](https://github.com/EOOK-ZORE/AppVolume)（同作者的 `variant 0` 适配版） | 免 Root，需 Shizuku |
| 在系统音频链路中合并为单声道 `(L+R)/2` | [EOOK-ZORE/AppVolume-Monopan](#下载)（本仓库 Release 中的 Magisk 模块 + 配套 APK） | 需 Root、Magisk 和 Shizuku |

## 功能

- **合并声道**：`(L+R)/2` 复制到两个声道，把只在单侧的内容送到两耳
- **左右声道增益**：每声道独立增益，单位 `0.01 dB`
- **三种格式支持**：`PCM_FLOAT` / `PCM_16_BIT` / `PCM_32_BIT`，并正确处理 `ACCUMULATE` 访问模式
- **按会话挂载**：只作用于指定音频会话，未配置的应用完全透明

| 参数 | 名称 | 含义 |
| --- | --- | --- |
| `0` | `mono` | `1` = 两耳输出 `(L+R)/2`，`0` = 直通 |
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

本模块默认**移除系统自带杜比音效（Dolby Atmos）的音频效果注册**：

- **模块自动处理**：`audio_effects.xml` 中 `dap` / `dvl` / `gamedap` 的注册已成对注释（主配置与 `sku_taro` 各 17 行）
- **建议手动停用**（可选，避免系统服务反复尝试加载杜比效果）：
  ```sh
  su -c 'pm disable-user --user 0 com.dolby.daxservice'
  su -c 'pm disable-user --user 0 com.dolby.dolbyvisionservice'
  ```

**原因**：本机实测杜比 DAP 与 MonoPan 共存时状态不稳定——

- 扬声器模式下杜比由 ROM 强制启用且无法关闭
- DAP 句柄时有时无（`AudioFlinger: Dolby Effect is NULL`）
- `vendor.dolby.dap.param.tee` 参数读不到，DAP 空跑
- 有线耳机与蓝牙场景下同样无法可靠控制

这些会干扰合并声道的挂载与参数下发，因此默认移除。

**影响**：扬声器、有线耳机、蓝牙场景均不再有杜比音效，输出为设备原始音质。

**恢复杜比**：卸载模块（或在 XML 中取消注释），若此前手动停用过服务再执行 `su -c 'pm enable com.dolby.daxservice'` 并重启即可，但可能重新引入上述不稳定。

## 使用要求

- Android 10+（minSdk 29）
- Magisk（模块以 overlay 方式注入，可随时卸载回滚）
- [Shizuku](https://shizuku.rikka.app/)（供配套 App 读取目标音频会话 ID）
- 配套 [AppVolume](#下载) 用于挂载效果与下发参数
- 已验证设备：Lenovo TB-9707F（Android 13 / SDK 33，高通 taro，32 位 HIDL audio HAL）

> 其他设备可能对 `AELI.version`（需 3.0）与 `descriptor.apiVersion`（需 2.0）有不同要求，
> 可用 `build_monopan.ps1` 的 `-LibApi` / `-DescApi` 参数重新编译；`module/system/vendor/etc/audio_effects.xml` 也需按目标设备的原厂配置适配。

## 下载

前往 [Releases](https://github.com/EOOK-ZORE/AppVolume-Monopan/releases/latest) 查看校验值与更新日志，或直接下载最新版组件：

| 文件 | 说明 |
| --- | --- |
| [`MonoPanEffect-1.0.0.zip`](https://github.com/EOOK-ZORE/AppVolume-Monopan/releases/latest/download/MonoPanEffect-1.0.0.zip) | Magisk 模块：音效库（32/64 位）与 `audio_effects.xml` 配置 |
| [`AppVolume-1.9.4-panrestore.apk`](https://github.com/EOOK-ZORE/AppVolume-Monopan/releases/latest/download/AppVolume-1.9.4-panrestore.apk) | 配套 App：提供「合并声道」开关，负责把效果挂到目标会话 |

模块负责音效本身，App 负责挂载与下发参数，**两者需要配合使用**。

> **模块版本**自 `v1.0.0` 起采用独立的语义化版本号（早期排查编号 `v2.6` 已归档，`1.0.0` 的 `versionCode=18` 可直接覆盖升级旧 `2.6`）。
>
> **配套 APK** 基于上游 [AppVolume](https://github.com/TCBOMC/AppVolume) `1.9.4` 定制（MIT），沿用上游版本号。上游项目本身不含 MonoPan 代码路径。**配套 APK 的源码不在本仓库，也不在 [EOOK-ZORE/AppVolume](https://github.com/EOOK-ZORE/AppVolume) 的 `v1.7.6-variant0` 适配版中。**

## 安装

1. 在 Magisk App 中刷入 `MonoPanEffect-1.0.0.zip`，重启设备
2. 启动 Shizuku，安装配套 `AppVolume-1.9.4-panrestore.apk`（`versionCode 18`）并授予 Shizuku 权限
3. 确认模块未处于禁用状态：`ls /data/adb/modules/monopan_effect/disable` 应不存在
4. （可选）按「[关于杜比音效](#关于杜比音效)」停用 `com.dolby.daxservice`

模块会把 `.so` 铺到四个位置（32/64 位 × `/system` `/vendor`）：

```
system/lib/soundfx/libmonopan.so
system/lib64/soundfx/libmonopan.so
system/vendor/lib/soundfx/libmonopan.so
system/vendor/lib64/soundfx/libmonopan.so
```

SELinux 使用 `system_lib_file`（`customize.sh` 与 `post-fs-data.sh` 中处理）。

**卸载 / 回滚**：在 Magisk App 中停用或卸载模块并重启即可完全还原系统原始音频配置。

## 构建

需要 Android NDK（默认 `F:\Android\sdk\ndk\27.0.12077973`，可用 `-Ndk` 覆盖）：

```powershell
# 默认构建（Release：仅保留关键状态与错误日志）
powershell -ExecutionPolicy Bypass -File cpp/build_monopan.ps1

# 调试构建（开启 SET_CONFIG 原始十六进制转储、SET_PARAM 逐字段日志与 /dev/kmsg 写入）
powershell -ExecutionPolicy Bypass -File cpp/build_monopan.ps1 -DebugLog
```

常用参数：`-Ndk <路径>`、`-Api <级别>`（默认 `33`）、`-Abis arm64-v8a,armeabi-v7a`、`-LibApi 2|3`（默认 `3`）、`-DescApi 2|3`（默认 `2`）、`-DebugLog`。

产物：

```
dist/build/arm64-v8a/libmonopan.so      # 64 位 HAL 用
dist/build/armeabi-v7a/libmonopan.so    # 32 位 HAL 用
```

必须同时提供两套：本机 HAL 是 32 位进程，只搜 `/vendor/lib/soundfx/`。
库必须静态链接 libc++（`-static-libstdc++`），设备 `/vendor` 里没有 `libc++_shared.so`。

## 验证

```sh
# 0. 模块是否真的启用（存在 disable 文件说明没挂载）
su -c 'ls /data/adb/modules/monopan_effect/disable'

# 1. 注册是否成功
su -c 'dumpsys media.audio_flinger | grep -B2 -A8 -i monop'

# 2. 库侧日志
adb logcat -s MonoPanEffect
```

期望输出（默认 Release 构建）：

```
SET_CONFIG: HAL64 rate=48000 chMask=0x3 format=0x5 access(in=1 out=0)
enabled
process 首次调用: frames=1920 channels=2 format=0x5 enabled=1 mono=1 ... inPlace=1
```

> 如需排查新设备并查看 `SET_CONFIG` 原始 64 字节 hex dump、`SET_PARAM` 逐字段日志或 `/dev/kmsg` 留痕，请使用 `-DebugLog` 重新编译。

| 现象 | 含义 |
| --- | --- |
| `format=0x5` | 布局解析正确（若为 `0xbb80` 说明 64 字节布局解析错位） |
| `enabled` 且 `enabled=1` | `EFFECT_CMD_ENABLE` 到达库 |
| `process 首次调用` | 效果真的进了处理链 |
| `未匹配已知分支，按 float 兜底` | 布局又变了，需重新 dump 原始字节 |

## 踩坑记录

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

## 目录结构

```
monopan/
├── cpp/
│   ├── monopan.cpp           效果实现（process / command / 库入口）
│   ├── monopan_api.h         自包含的 legacy AudioEffect ABI 定义
│   └── build_monopan.ps1     双 ABI 编译脚本
├── module/                   Magisk 模块模板
│   ├── META-INF/             Magisk 刷机脚本（update-binary / updater-script）
│   ├── module.prop
│   ├── customize.sh          安装时设置权限与 SELinux 上下文
│   ├── post-fs-data.sh       开机再次修正权限
│   └── system/               audio_effects.xml 配置（打包时合入两套 .so）
├── docs/                     排查记录与实现说明
└── dist/                     构建产物（不进版本库）
```

## 文档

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
