> **v1.1.0 勘误说明**
> 实测的 64 字节是标准 AOSP 32 位 `effect_config_t` 的大小，每份 `buffer_config_t` 的 `+30` 为 `mask` 字段。64 位 `effect_config_t` 为 112 字节。早期自写头文件遗漏字段，导致布局误判。v1.1.0 已修正标准结构体并恢复原厂杜比注册，默认与 MonoPan 共存。下文保留当时的排查过程与原始数据。

# MonoPan 2.6：合并声道不生效的根因与修复

> 一句话结论：这台 HAL 的 `EFFECT_CMD_SET_CONFIG` 发的是 **64 字节**，
> 与 AOSP 的 `effect_config_t`（32 字节、字段全按 `uint32` 排列）布局不同。
> 按 AOSP 定义去 `memcpy` 会把**采样率 48000（0xbb80）读进 `format` 字段**，
> 于是 `process()` 的 `switch` 匹配不到任何格式分支、直接 `return 0` 静默透传。
> 合并逻辑从头到尾**一次都没执行过**，但日志上却显示"实例已 Enabled"。

## 产物

| 文件 | 说明 |
| --- | --- |
| `dist/build/{arm64-v8a,armeabi-v7a}/libmonopan.so` | 按实测 HAL 布局解析 `SET_CONFIG`，合并真正生效 |
| `cpp/monopan.cpp` | 布局解析 + `OFFLOAD` 返回值修正 + 原始字节日志 |

---

## 1. 现象

- App 侧「合并声道自检」能识别到 MonoPan 已注册
- 打开合并开关后，App 日志出现 `MonoPan create OK session=NN`、`setParameter(0,1) 成功`
- `dumpsys media.audio_flinger` 里该 effect 明确 `Enabled=y`
- **但听感完全不变**：左耳有声音、右耳没有，合并后本该两耳都听得见

一句话：**所有"成功"的指标都齐了，声音却没变。**

---

## 2. 排查历程

### 第 0 步：模块根本没被挂载

`dumpsys` 里搜 `monop` 命中数 **0**，四个 `.so` 路径全不存在。
查模块目录发现一个 0 字节的 `disable` 文件：

```
/data/adb/modules/monopan_effect/disable
```

`module.prop` 的时间是 `11:35`，`disable` 是 `11:42`——装完 7 分钟就被禁用了，
与 README 里「项目搁置」的时间点吻合。`rm disable` + 重启后模块才真正挂载。

> **教训**：Magisk 模块"装了"不等于"启用了"。先看 `disable` 标志，再看 `dumpsys`。

### 第 1 步：确认注册是通的

重启后注册信息完全符合预期：

```
Library monopan
  path: /vendor/lib/soundfx/libmonopan.so
  MonoPan / EOOK-ZORE
    UUID: 9a1b2c3d-1234-5678-9abc-def011223344
    apiVersion: 00020000
    flags: 00000008
```

UUID、`apiVersion=2.0`、`flags=0x8` 三处全部正确，`create_effect` 也能成功返回。
**注册层没有任何问题**。

### 第 2 步：`process` 到底有没有被调用

打开合并开关后抓 logcat：

```
create_effect: session=57
SET_CONFIG: rate=0 channelsMask=0 channels=2 format=0xbb80 access=2031877
SET_PARAM: param=0 value=1 (vsize=2)
SET_PARAM: OK
enabled
process 首次调用: frames=1920 channels=2 format=0xbb80 ... inPlace=1
```

**`process` 被调用了！** README 里长期挂着的那句「待确认 process 是否被调用」到此可以划掉。

但注意到异常：`format=0xbb80`。

### 第 3 步：`0xbb80` 是什么

`0xbb80 = 48000`——**这是采样率，不是音频格式值**。

正常的 `SET_CONFIG` 应当解析出 `rate=48000 chMask=0x3 format=0x5 access=2`。
现在所有字段都串了位：采样率跑进了 `format`，`rate` 和 `channels` 都是 0。

后果在 `process()` 里立刻显现：

```cpp
switch (ctx->config.inputCfg.format) {
    case AUDIO_FORMAT_PCM_FLOAT:   // 0x5
    case AUDIO_FORMAT_PCM_16_BIT:  // 0x1
    case AUDIO_FORMAT_PCM_32_BIT:  // 0x3
    default:
        return 0;   // ← 48000 匹配不到任何分支，原样透传
}
```

**这就是"参数全成功、声音没变化"的全部原因。**

### 第 4 步：dump 原始字节

光看解析后的值只能猜布局，于是给 `SET_CONFIG` 加了逐字节 hex dump：

```
SET_CONFIG: cmdSize=64 (sizeof effect_config_t=32)
SET_CONFIG raw len=64:
  00 00 00 00  00 00 00 00  80 bb 00 00  03 00 00 00
  00 00 00 00  00 00 00 00  00 00 00 00  05 01 1f 00
  00 00 00 00  00 00 00 00  80 bb 00 00  03 00 00 00
  00 00 00 00  00 00 00 00  00 00 00 00  05 00 1f 00
```

两个关键事实：

1. **`cmdSize=64`**，是 AOSP `effect_config_t` 的两倍
2. 数据是**两份完全同构的 32 字节**，input 在前、output 在后

### 第 5 步：反推真实布局

用已知的正确值去定位偏移：

| 已知值 | 出现位置 |
| --- | --- |
| 采样率 48000 = `0xbb80` | `+8` 和 `+40` |
| 声道 3 | `+12` 和 `+44` |
| 格式 5（`PCM_FLOAT`） | `+28` = `05`、`+60` = `05` |
| accessMode | `+29` = `01`（input）、`+61` = `00`（output） |

于是布局确定：

| 偏移（每份内） | 字段 | 实测值 |
| --- | --- | --- |
| `+0` / `+4` | 保留，恒 0 | 0 |
| `+8` | `samplingRate` | 48000 |
| `+12` | `channels`（channel mask） | 3（立体声） |
| `+28` | `format`，**1 字节枚举** | `05` = `PCM_FLOAT` |
| `+29` | `accessMode`，**1 字节枚举** | input=`01` READ，output=`00` WRITE |
| `+30` | 未确认的保留字段 | `0x1f` |

**关键差异**：`format` 和 `accessMode` 是**各占 1 字节的紧凑枚举**，且整份结构比 AOSP 多出 8 字节前导。
AOSP 里它们是各占 4 字节的独立字段，从 `+8` 开始就是 `format`——所以必然错位。

---

## 3. 修复

`cpp/monopan.cpp` 的 `EFFECT_CMD_SET_CONFIG` 分支改为**按 `cmdSize` 分流**：

```cpp
if (cmdSize >= kHalConfigSize) {         // 64 字节：本机 HAL 布局
    const uint8_t *raw = static_cast<const uint8_t *>(pCmdData);
    const uint32_t out = kHalConfigSize / 2;   // 第二份（output）起点
    ctx->config.inputCfg.samplingRate = readU32At(raw + 8);
    ctx->config.inputCfg.channels     = readU32At(raw + 12);
    ctx->config.inputCfg.format       = raw[28];
    ctx->config.inputCfg.accessMode   = raw[29];
    // output 同构，偏移 +32
    ...
} else {
    memcpy(&ctx->config, pCmdData, sizeof(effect_config_t));  // 其他设备仍按 AOSP 32 字节
}
```

同时保留了两处防御：

- `process()` 的 `default` 分支**不再静默返回**，而是打一条 `format=%#x 未匹配已知分支`，
  并按 float 兜底——避免再次出现"调用了但什么都没做且毫无痕迹"
- `logHex()` 保留原始字节输出，后续换设备/换 ROM 时能一眼看出布局是否又变了

---

## 4. 验证

修复后的日志（`format` 终于对了）：

```
SET_CONFIG: HAL64 rate=48000 chMask=0x3 format=0x5 access(in=1 out=0)
process 首次调用: frames=1920 channels=2 format=0x5 enabled=1 mono=1 ... inPlace=1
```

对比修复前：

| 字段 | 修复前 | 修复后 |
| --- | --- | --- |
| `rate` | 0 | 48000 |
| `chMask` | 0 | 0x3 |
| `format` | **0xbb80** | **0x5**（`PCM_FLOAT`） |
| `access` | 2031877 | in=1 / out=0 |
| `process` 实际处理 | 走 `default`，透传 | 走 `processFloat`，真正合并 |

听感确认：打开合并后，原本只在左耳的声音**在右耳也能听到**，音像居中。

---

## 5. 顺带修掉的问题

排查过程中还发现并处理了几处独立问题：

### 5.1 `EFFECT_CMD_OFFLOAD` 返回 0

```cpp
case EFFECT_CMD_OFFLOAD:
    return 0;   // ← 等于声明"我支持 offload"
```

AOSP 约定：offload 的应答是 `audio_offload_info_t`，**不支持就返回 `-EINVAL`**。
返回 0 会让 AudioFlinger 认为该 effect 能工作在 offload 通路，
而 offload 通路里 `process` 根本不会被调用。已改为 `-EINVAL`。

> 本次的根因不是 offload（`process` 确实被调用了），但这个返回值迟早会踩坑。

### 5.2 杜比 DAP 与 effect 链路

本机 `audio_effects.xml` 里有完整的杜比链路（`dap` / `dvl` / `gamedap`），
DAP 以 `insert pref: first` 挂在 session 0。为排除干扰，已在模块的 `audio_effects.xml`
里把杜比的 `<library>` / `<effect>` / `<postprocess>` 引用**成对注释**（主 XML 与
`sku_taro` 各 17 行），重启后 `dumpsys` 里 DAP 命中数为 0。

> 注意：`pm disable-user com.dolby.daxservice` **只能停 App，卸不掉 effect**。
> effect 由 HAL 按 XML 加载，必须在 XML 层面移除。

### 5.3 模块包结构缺陷

- `dist/MonoPanEffect-*.zip` **都没有 `META-INF/com/google/android/update-binary`**，
  Magisk App 其实刷不进去（历史包同样缺失），实际是手工放文件生效的
- `build_monopan.ps1` 只编译 `.so`，**不负责打包 zip**
- `customize.sh` 只做 `chmod/chcon`，与 README 里"安装时读设备原 XML 并注入"的描述不符
  ——XML 是 zip 里预置的静态文件

> 本次调试改为直接替换 `/data/adb/modules/monopan_effect/` 下的文件，绕开打包问题。
> 后续若要发布可分发的模块，需补 `META-INF` 并让脚本真正打包。

### 5.4 `post-fs-data.sh` 版本号未更新

脚本里仍打印 `MonoPan: boot 1.9`，与 2.5/2.6 不符，排查时容易误判，待顺手修正。

---

## 6. 调试方法沉淀

几条这次真正省了时间的做法：

1. **先确认模块是否启用**——`ls /data/adb/modules/<id>/disable`，比看 `dumpsys` 快得多
2. **日志双通道**：`__android_log_print`（E 级）+ `/dev/kmsg`。本机 HAL 进程写 kmsg 不一定成功，
   `logcat -s MonoPanEffect` 才是主力
3. **不要只信 App 侧的"成功"**：`setParameter` 返回 0 只代表参数进了缓冲区，
   不代表 `process` 被调用，更不代表输出被改写
4. **怀疑结构体布局时，直接 dump 原始字节**，比反复猜偏移快一个数量级
5. **用已知值反查偏移**：拿采样率 48000、声道数 3 这些确定值去数据里找位置，布局立刻清晰

---

## 7. 提交

- `cpp/monopan.cpp`
  - `SET_CONFIG` 按 `cmdSize` 分流：64 字节走实测 HAL 布局，其余走 AOSP 布局
  - 新增 `readU32At()` / `logHex()` / `kHalConfigSize`
  - `EFFECT_CMD_OFFLOAD` 改为返回 `-EINVAL`
  - `process()` 的 `default` 分支不再静默透传，按 float 兜底并留日志
- `module/system/vendor/etc/audio_effects.xml`：注释掉杜比 `dap`/`dvl`/`gamedap`
- `module/system/vendor/etc/audio/sku_taro/audio_effects.xml`：同上
- 版本：库 2.5 → **2.6**（模块 `versionCode` 待随打包脚本一并更新）
