# AppVolume 1.9.0 · MonoPan 自定义音效 + 三个 Bug 修复

构建时间：2026-12-02（Asia/Shanghai）
任务单：`AppVolume-自定义音效任务单.md`、`AppVolume-bug修复任务单.md`

## 产物

| 项 | 文件 | 大小 | SHA-256 |
| --- | --- | --- | --- |
| APK | `dist/AppVolume-1.9.0-monopan.apk` | 2,422,434 | `563DF0B7…F883C` |
| Magisk 模块 | `dist/MonoPanEffect-1.0.zip` | 126,168 | `793B4BC0…C8BC85` |
| effect 库 | `dist/monopan/arm64-v8a/libmonopan.so` | 445,344 | — |

- APK：`com.trseimc.appvolume`，versionCode **14** / versionName **1.9.0**，debug 签名 `91f130df…`
- 库：ELF64 AArch64，依赖只有 `liblog/libm/libdl/libc`（**已静态链接 libc++**，设备 `/vendor` 里没有 `libc++_shared.so`，动态链接会直接加载失败）

---

## 一、先纠正上一轮的一个判断

上一轮我说设备上 `flags: 00000008` 是 `PRE_PROC`（输出端预处理），**这是错的**。

新版 AOSP（`system/media/audio/include/system/audio_effect-base.h`，由 HIDL `android.hardware.audio.effect@7.0` 生成）把 flags 换了一套编码：

```
EFFECT_FLAG_TYPE_INSERT   = 0
EFFECT_FLAG_INSERT_FIRST  = 8      // 0x8
```

而 legacy `hardware/audio_effect.h` 是 `TYPE_INSERT = 0x1`、`INSERT_FIRST = 0x10000`。
设备 dumpsys 打出来的是**新版 HIDL 值**，所以 `0x8` 实际是 **`INSERT | INSERT_FIRST`**——它是正常的 insert 效果，能挂在应用会话上。

自检里现在把两套编码都标出来（`legacy=[...] hidl=[...]`），避免再误读。

---

## 二、MonoPan：一个效果同时做合并与声道位置

### 参数契约

| param | 名称 | 值 |
| --- | --- | --- |
| 0 | mono | 0 关 / 1 开（两耳输出 `(L+R)/2`） |
| 1 | leftMb | 左增益，0.01 dB（`-6000` 及以下视为静音） |
| 2 | rightMb | 右增益，同上 |

处理（`monopan.cpp`）：

```
if (mono) { m = (l + r) * 0.5f; l = m; r = m; }
outL = clamp(l * 10^(leftMb/2000))
outR = clamp(r * 10^(rightMb/2000))
```

支持 `PCM_FLOAT` / `PCM_16_BIT` / `PCM_32_BIT`，并处理 `ACCUMULATE` 访问模式（insert effect 常见）。

### 为什么不再需要 DynamicsProcessing

MonoPan 自己就能给左右声道各乘一个增益，所以「声道位置」不需要 DP 了，也顺带绕开了这台机器 `VARIANT_FAVOR_TIME_RESOLUTION` 不可用的老问题。

App 端的增益映射改了：**以居中为 0dB**。

原来的等功率律在正中间两侧都是 −3dB，而旧 DP 路径在 `pan=0` 时根本不挂效果（0dB 直通）——直接套用会让用户觉得「一开声道位置声音就小了」。所以 `AudioCurve.panToPanDb()` 把较大的一侧归一到 0dB：

- `pan=0` → 左 0dB / 右 0dB
- `pan=-1` → 左 0dB / 右 −∞
- `pan=+1` → 左 −∞ / 右 0dB

两端比值仍是 cos/sin，声像位置不变，也没有正向增益造成削波。

### 挂载方式

`AudioEffect(UUID, UUID, 0, sessionId)` 在 compileSdk 36 的 stub 里已经不是公开 API，仍用反射（运行时 Android 13 有）。MonoPan 的 type 与 uuid 相同（`9a1b2c3d-1234-5678-9abc-def011223344`）。

`AudioEffect.queryEffects()` 探测是否已注册，**10 秒节流重查**——装完模块不用重启 App。

### 回退策略

没装模块（MonoPan 未注册）时自动退回旧链路：`downmix` 做合并 + `DynamicsProcessing` 做声道位置。
MonoPan 挂载或写参数失败时，当次回退到 DP，至少保住声道位置，失败原因原样显示。

---

## 三、Magisk 模块

```
MonoPanEffect/
├── module.prop
├── post-fs-data.sh
└── system/vendor/lib64/soundfx/libmonopan.so
```

**关键设计：不预置整份 `audio_effects.xml`。**

任务单要求「必须基于设备原始 xml 修改，否则会丢杜比等厂商 effect」，而我在电脑端拿不到你手机上的原文件。所以改成开机时**就地注入**：

1. 读 `/vendor/etc/audio_effects.xml`
2. 先用 `sed 's/></>\n</g'` 把 XML 展开成每标签一行（原文件单行也能插到正确位置）
3. 在 `<libraries>` 后面插 `<library name="monopan" path="libmonopan.so"/>`
4. 在 `<effects>` 后面插 `<effect ... uuid="9a1b2c3d-1234-5678-9abc-def011223344"/>`
5. `chcon` 尽量延续 vendor 配置的 SELinux 类型，然后 `mount --bind` 覆盖原文件

`audioserver` 在 `post-fs-data` 之后才启动，所以能读到注入后的配置。日志写 `/dev/kmsg`，格式 `MonoPan: ...`。

**风险**（必须知道）：
- 改的是 `/vendor` 的挂载视图，Magisk 卸载模块 + 重启即完全回滚，不动真实分区
- 如果这台 ROM 的 `audio_policy_configuration.xml` 指向的不是 `/vendor/etc/audio_effects.xml`（有些机型在 `/odm/etc/`），脚本会打印「不存在，跳过」，此时需要手工改路径
- 若 bind 被 SELinux 拦下，自检里看不到 MonoPan，见下文排错

---

## 四、Bug 修复

### Bug 1（P0）：`killall audioserver` 后读不到会话

根因没法在电脑端复现，所以按「不猜、给三条独立的路」来修：

1. **备用数据源**：新增 `SessionScanner.scanPlaybackFromAudioDump()`，解析 `dumpsys audio` 的
   `AudioPlaybackConfiguration … sessionId:N` 行。这份数据由 **system_server** 输出，
   audioserver 重启不影响它，正好绕开原来的单点。
2. **自愈**：`AudioControlService.rescan()` 发现「会话表为空 且 `AudioManager.isMusicActive()==true`」时，
   释放全部陈旧句柄、重建播放回调，再用上面那条兜底重新取会话。10 秒防抖，避免每 1.5 秒重建。
3. **手动入口**：诊断卡片加了「重连音频服务」，发 `ACTION_RESCAN` 让服务立刻重扫。

### Bug 2（P2）：自检反射全错

任务单说得对，两处都错了：

- `getParameter(int, int[])` **不存在**，正确签名是 `getParameter(int, byte[])`；上次永远 `NoSuchMethodException`
- 现在把「方法不存在」和「调用抛异常」分开报（不再都塞 −995/−997 一个哨兵值），并用 `ByteBuffer` 解 4 字节返回值

另外 `setParameter(int,int)` 之前报 −997 是调用抛异常，最可能的原因是 **type UUID 传错导致句柄不完整**（上一轮已修），本轮修完后 MonoPan 路径下参数写入已按返回值逐项校验。

### Bug 3（P1）：`-1` 被写成 EPERM

抽出 `Errno.describe()` 统一映射：`-1 → ERROR(通用失败)`、`-22 → EINVAL`、`-38 → ENOSYS` 等，
并保留原始数字。日志里也保留了 `EffectsFactoryHalHidl … FAILED_TRANSACTION` 那类 HAL 层报错的上下文（不去拦截/吞掉）。

---

## 五、怎么装、怎么验

1. 手机 Magisk → 模块 → 从本地安装 `MonoPanEffect-1.0.zip` → **重启**
2. 覆盖安装 `AppVolume-1.9.0-monopan.apk`（versionCode 14 > 13）
3. 验证注册（应能看到 `MonoPan` 和 `9a1b2c3d…`）：

```sh
su -c 'dumpsys media.audio_flinger | grep -A6 -i monop'
```

4. 播放左右分明的音频（奥术魔刃这类），App 里开「合并声道」→ 两耳内容应相同
5. 声道位置拉到最左：左耳有声、右耳静音；拉到最右反之
6. 首页「详情 → 合并声道自检 → 运行自检」，结果里应看到：
   - `★ MonoPan` 在库清单里
   - `setParameter(0=mono, 1) => 0 SUCCESS`
   - 结论行「MonoPan 已注册，合并声道可用」

### 排错

| 现象 | 检查 |
| --- | --- |
| 自检里没有 MonoPan | `su -c 'cat /dev/kmsg \| grep MonoPan'` 看注入日志；确认 `/vendor/etc/audio_effects.xml` 路径 |
| 有 MonoPan 但挂不上 | `logcat \| grep MonoPanEffect`，看 `create session=` 是否出现 |
| 开了合并但没变化 | 确认 App 版本是 1.9.0（自检结论行会写），以及当前是否有活跃会话 |
| 突然没声音 | Magisk 里关掉模块重启即可回滚；库本身不做任何系统级改动 |

---

## 六、提交内容

- 新增 `app/src/main/cpp/`：`monopan.cpp`、`monopan_api.h`、`build_monopan.ps1`
  - 头文件是自包含的（NDK 不带 `hardware/audio_effect.h`，抄自 AOSP，Apache-2.0）
  - 构建脚本带 UTF-8 BOM，PowerShell 5.1 下直接可跑
- App 端：`SessionEffectEngine`（MonoPan 路径 + 回退）、`AudioCurve.panToPanDb`、`Errno`、
  `EffectDiagnostics`（重写）、`SessionScanner`（dumpsys audio 兜底）、`AudioControlService`（自愈 + ACTION_RESCAN）、
  `AppVolumeViewModel`、`AppListScreen`、`VolumeSheet`
- 版本：13 / 1.8.1 → **14 / 1.9.0**
