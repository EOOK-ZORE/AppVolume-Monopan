# MonoPan —— 自定义 AudioEffect（合并声道）

> 从 AppVolume 拆出来的独立项目，**当前状态：搁置**。
> 记录做到哪一步、卡在哪、怎么继续。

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
| `process` 真正生效 | ❓ **卡在这里** | 已加首次调用日志，待确认效果是否进了处理链 |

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
# 注册是否成功（应看到 Library monopan + apiVersion 00020000 + flags 00000008）
su -c 'dumpsys media.audio_flinger | grep -B2 -A8 -i monop'

# 库侧日志（关键：process 有没有被调用）
su -c 'cat /dev/kmsg | grep -i "MonoPan:" | tail -40'
```

**期望看到**：

```
MonoPan: create_effect: session=NNN ioId=0
MonoPan: create_effect: OK
MonoPan: SET_CONFIG: rate=48000 channelsMask=0x3 channels=2 format=0x5 access=2
MonoPan: SET_PARAM: cmdSize=18 psize=4 vsize=2 param=0 value=1 (vsize=2)
MonoPan: SET_PARAM: OK
MonoPan: process 首次调用: frames=1920 channels=2 format=0x5 enabled=1 mono=1 ...
```

**如果只有 `SET_PARAM` 没有 `process 首次调用`**，说明效果没进 AudioFlinger 的处理链
——这是下一步要查的方向（HAL 的 effect chain 挂载 / `EFFECT_CMD_ENABLE` 是否真的转发到库）。

## 七、下一步建议

按优先级：

1. **确认 `process` 是否被调用**（2.5 已加日志）。若没有：
   - 检查 `EFFECT_CMD_ENABLE` 是否到达库（kmsg 里 `enabled` 那行）
   - 看 dumpsys 里该 effect 在链中的位置与 `In/Out buffer` 是否正常
2. 若 `process` 被调用但听感不对：
   - 检查 `access`（ACCUMULATE 时 in-place 会叠加，可能需要改成 WRITE 语义）
   - 检查 `SET_CONFIG` 的 format 是否被正确处理
3. 合并功能在 AppVolume 那边的集成已移除，恢复时需要：
   - 把 `cpp/` 接回 App 的源码树（或改成预编译 `.so` + 模块）
   - 恢复 `SessionEffectEngine` 里的 MonoPan 路径
   - **注意**：声道位置应由 DP 负责，MonoPan 只管合并（避免再次出现
     「新功能把旧功能当抵押」的回归）

## 八、历史

- 2026-12-02：从 AppVolume 拆出并搁置
- 期间共迭代 1.0 → 2.5，解决注册/创建/参数三层问题，卡在「process 是否真正生效」
