# MonoPan —— 自定义 AudioEffect（合并声道）

> 从 AppVolume 拆出来的独立项目，**当前状态：合并声道已真正生效（库 2.6）**。
> 完整排查历程见 `docs/MonoPan-2.6-合并声道修复.md`。

## 一、这是什么

一个 Android AudioEffect 库，插入到某个应用的音频会话里，做两件事：

| 参数 | 名称 | 值 |
| --- | --- | --- |
| 0 | mono | 1 = 两耳输出 `(L+R)/2` |
| 1 | leftMb | 左增益，0.01 dB（≤ -6000 视为静音） |
| 2 | rightMb | 右增益，同上 |

设计初衷：AppVolume 需要「把某个应用的立体声合并成单声道」，但设备自带的 AOSP `downmix`
只做「多声道 → 立体声」，对 2 声道输入不做事，而且 `setParameter` 会被拒。

## 二、当前进度

| 阶段 | 状态 | 关键结论 |
| --- | --- | --- |
| 库被 HAL 加载 | ✅ | `AELI.version` 必须是 **3.0** |
| effect 被 HAL 注册 | ✅ | `descriptor.apiVersion` 必须是 **2.0**（与库版本不同！） |
| `createEffect` | ✅ | `descriptor.flags` 必须是 HIDL 编码的 **0x8**（`INSERT \| INSERT_FIRST`） |
| `setParameter` | ⚠️ 已解决调用路径 | 本机 ROM 只暴露 `setParameter(int[], short[])`，value 只有 **2 字节** |
| `process` 真正生效 | ✅ **已解决** | 根因：`SET_CONFIG` 传 **64 字节**，`format`/`accessMode` 是各占 1 字节的紧凑枚举。按 AOSP 的 32 字节布局解析会把采样率 48000 读进 `format`，`process` 匹配不到分支、静默透传 |

### 已确认的设备事实（Lenovo TB-9707F / Android 13）

- audio HAL 是 **32 位**进程（`/vendor/bin/hw/android.hardware.audio.service`），只搜
  `/vendor/lib/soundfx/`，所以 `.so` 必须同时提供 32/64 位两套
- 加载器配置在 `/vendor/etc/audio_effects.xml`（`ro.boot.product.vendor.sku` 为空，
  不会走 `sku_*` 子目录）
- 该 ROM 的 `AudioEffect` 只暴露一个 `setParameter` 重载：`(int[], short[])`
- HAL 进程的 **I 级 logcat 被打不出来**，日志必须走 E 级或 `/dev/kmsg`

## 三、关键坑（都踩过了，别再踩）

1. **两道独立的版本校验**，且期望值不同：
   - `AELI.version` → 3.0（否则 `Unsupported major version`）
   - `descriptor.apiVersion` → 2.0（否则 `Bad API version`，effect 进 `Skipped effects`）
2. **flags 有两套编码**：
   - legacy：`TYPE_INSERT=0x1`、`INSERT_FIRST=0x10000`
   - HIDL：`TYPE_INSERT=0`、`INSERT_FIRST=0x8`
   - 写 legacy 的 `0x00010001` 会被新编码读成 `AUXILIARY`，AudioFlinger 直接返回
     `INVALID_OPERATION(-3)`，**而且是在调用库的 `create_effect` 之前**就拒绝
3. **`setParameter(int[], short[])` 的 value 是 2 字节**：
   - 库的 `effect_param_t` 解析必须按实际 `vsize` 读 int32 或 int16
   - 否则 `vsize < 4` 会被自己拒掉
4. **NDK 不带 `hardware/audio_effect.h`**，头文件是自包含抄的 AOSP 定义（`monopan_api.h`）
5. **必须静态链接 libc++**（`-static-libstdc++`），设备 `/vendor` 里没有 `libc++_shared.so`
6. **`SET_CONFIG` 是 64 字节，不是 AOSP 的 32 字节**（2.6 才定位）：
   - 每份 32 字节，input 在前、output 在后，两份同构
   - `+8`=采样率、`+12`=声道掩码、`+28`=`format`（**1 字节**）、`+29`=`accessMode`（**1 字节**）
   - 按 AOSP 定义 `memcpy` 会让 `format` 读到 48000(0xbb80)，`process` 的 `switch` 全部落空
   - 原始字节 dump 见 `docs/MonoPan-2.6-合并声道修复.md`
7. **`EFFECT_CMD_OFFLOAD` 必须返回 `-EINVAL`**：返回 0 等于声明"支持 offload"，
   AudioFlinger 会把效果排到 bypass 链上（offload 通路不调用 `process`）

## 四、目录

```
monopan/
├── cpp/
│   ├── monopan.cpp          效果实现（process / command / 库入口）
│   ├── monopan_api.h        自包含的 legacy AudioEffect ABI 定义
│   └── build_monopan.ps1    双 ABI 编译脚本（UTF-8 BOM，PS 5.1 可跑）
├── module/                  Magisk 模块模板
│   ├── module.prop
│   ├── customize.sh         安装时读设备原 audio_effects.xml 并注入注册项
│   └── post-fs-data.sh      只写诊断日志（/dev/kmsg）
├── docs/                    从 AppVolume 拆出时的全部研究记录
│   ├── MonoPan-HAL研究-第一轮.md … 第六轮-声道位置回归修复.md
│   ├── MonoPan-修复-构建结果.md
│   └── AppVolume-monopan-构建结果.md
└── dist/
    ├── MonoPanEffect-2.5.zip        当前推荐模块
    ├── archive/                     历史版本模块（1.1-v2 / 1.1-v3 / 2.2 / 2.3 / 2.4 / 2.5）
    ├── apk/                         配套 App 版本（AppVolume 1.9.0 ~ 1.9.4，含 MonoPan 集成）
    └── build/<abi>/libmonopan.so    编译产物
```

> `dist/apk/` 里的 App 版本是当时在 AppVolume 中集成 MonoPan 的产物，留作对照与回退参考。
> AppVolume 主项目已回到「音量 + 声道位置（DP）」，不再包含 MonoPan 代码路径以外的改动。

## 五、构建与安装

```powershell
# 编译（产物进 dist/build/<abi>/）
powershell -ExecutionPolicy Bypass -File cpp/build_monopan.ps1
```

模块里 `.so` 要放**四处**（这套 ROM 上 HAL 是 32 位，但四处都铺最省事）：

```
system/lib/soundfx/libmonopan.so
system/lib64/soundfx/libmonopan.so
system/vendor/lib/soundfx/libmonopan.so
system/vendor/lib64/soundfx/libmonopan.so
```

SELinux 用 `system_lib_file`（`customize.sh` 里已处理）。

## 六、验证

```sh
# 0. 模块是否真的启用了（有 disable 文件就说明没挂载）
su -c 'ls /data/adb/modules/monopan_effect/disable'

# 1. 注册是否成功（应看到 Library monopan + apiVersion 00020000 + flags 00000008）
su -c 'dumpsys media.audio_flinger | grep -B2 -A8 -i monop'

# 2. 库侧日志（主力通路；HAL 进程写 /dev/kmsg 不一定有权限，logcat 更可靠）
adb logcat -s MonoPanEffect
```

**期望看到**：

```
SET_CONFIG: HAL64 rate=48000 chMask=0x3 format=0x5 access(in=1 out=0)
SET_PARAM: param=0 value=1 (vsize=2)
SET_PARAM: OK
enabled
process 首次调用: frames=1920 channels=2 format=0x5 enabled=1 mono=1 ... inPlace=1
```

关键判定：

| 现象 | 含义 |
| --- | --- |
| `format=0x5` | 布局解析正确（若看到 `0xbb80` 就是 64 字节布局错位） |
| 有 `enabled` 且 `enabled=1` | `EFFECT_CMD_ENABLE` 到达了库 |
| 有 `process 首次调用` | 效果真的进了处理链 |
| 有 `process` 但 `format` 匹配不到分支 | 会打 `未匹配已知分支，按 float 兜底处理`，说明布局又变了 |

## 七、遗留事项

1. **模块打包不完整**：`dist/*.zip` 缺 `META-INF/com/google/android/update-binary`，
   Magisk App 无法直接刷入；`build_monopan.ps1` 也只编 `.so`、不打包。
   目前靠直接替换 `/data/adb/modules/monopan_effect/` 下的文件生效
2. **`customize.sh` 与 README 描述不符**：脚本只做 `chmod/chcon`，
   不会"读设备原 XML 并注入"，XML 是 zip 里预置的静态文件
3. **`post-fs-data.sh` 版本号**仍打印 `1.9`，应随版本更新
4. **杜比已在 XML 层面移除**（`dap`/`dvl`/`gamedap` 成对注释，主 XML 与 `sku_taro` 各 17 行），
   原文件备份为同目录 `audio_effects.xml.bak`
5. **AppVolume 主干已无 MonoPan 集成**，平板上用的是 `dist/apk/AppVolume-1.9.4-panrestore.apk`；
   要恢复集成需接回 `SessionEffectEngine` 的 MonoPan 路径
   - **注意**：声道位置应由 DP 负责，MonoPan 只管合并（避免再次出现
     「新功能把旧功能当抵押」的回归）

## 八、历史

- 2026-12-02：从 AppVolume 拆出并搁置
- 期间共迭代 1.0 → 2.5，解决注册/创建/参数三层问题，卡在「process 是否真正生效」
- 2026-12-05：**合并声道真正生效（库 2.6）**。根因是 `SET_CONFIG` 的 64 字节 HAL 布局，
  详见 `docs/MonoPan-2.6-合并声道修复.md`
