> **v1.1.0 勘误说明**
> 实测的 64 字节是标准 AOSP 32 位 `effect_config_t` 的大小，每份 `buffer_config_t` 的 `+30` 为 `mask` 字段。64 位 `effect_config_t` 为 112 字节。早期自写头文件遗漏字段，导致布局误判。v1.1.0 已修正标准结构体并恢复原厂杜比注册，默认与 MonoPan 共存。下文保留当时的排查过程与原始数据。

# MonoPan HAL 研究全记录

> 汇总 2026-12-02 至 2026-12-05 期间从「库不加载」到「合并声道真正生效」的六轮排查。
> 原始的分轮记录与构建报告已合并至本文档。

## 时间线

| 轮次 | 版本 | 主题 | 结论 |
| --- | --- | --- | --- |
| 一 | 1.1-v2 / v3 | 库始终不被加载 | 两道独立主版本校验；`AELI.version` 需 3.0 |
| 二 | 2.2 | `createEffect` 返回 -3 | `flags` 用 legacy 编码被读成 `AUXILIARY` |
| 三 | 2.3 / 1.9.1 | `setParameter` 返回 -1 | HAL 进程 I 级日志被过滤；-1 有三种来源 |
| 四 | 1.9.2 | 重载签名不匹配 | SDK 36 删除公开 `setParameter`，只能反射 |
| 五 | 2.4 / 1.9.3 | 本机只剩 `(int[], short[])` | value 只有 2 字节，库须按 `vsize` 解析 |
| 六 | 2.5 / 1.9.4 | 声道位置回归 | 职责重新划分：MonoPan 只管合并 |
| 七 | 2.6 | 合并始终不生效 | `SET_CONFIG` 是 64 字节布局，`format` 错位 |

---

# 一、起点：库永远不被加载

## 1.1 从源码还原的加载路径

`frameworks/av/media/libeffects/factory/EffectsXmlConfigLoader.cpp` 是 HAL 的加载器
（HIDL 6.0 的 legacy 加载器与此同逻辑，`libeffectsconfig.so` 为厂商化的同一份实现）。

### 库级 `loadLibrary()` 五道关

```c
if (!resolveLibrary(relativePath, &absolutePath))        // ① 在 LD_EFFECT_LIBRARY_PATH 中按 access(R_OK) 查找
    ALOGE("Could not find library in effect directories: %s", relativePath);
dlopen(path, RTLD_NOW)                                   // ② 加载
    ALOGE("Could not dlopen library %s: %s", path, dlerror());
dlsym(handle, "AELI")                                    // ③ 查找入口符号
    ALOGE("Invalid effect library, failed not find symbol 'AELI' ...");
if (description->tag != AUDIO_EFFECT_LIBRARY_TAG)        // ④ 校验 tag
    ALOGE("Bad tag %#08x in description structure, expected %#08x ...");
#if ⑤ 主版本校验
if (EFFECT_API_VERSION_MAJOR(description->version) != EFFECT_API_VERSION_MAJOR(EFFECT_LIBRARY_API_VERSION_CURRENT))
    ALOGE("Unsupported major version %#08x, expected %#08x for library %s");
```

`resolveLibrary` 使用**编译期固定的目录表** `LD_EFFECT_LIBRARY_PATH`，不从 XML 读取。
其中包含 `/lib/soundfx/`、`/odm/lib/soundfx`、`/vendor/lib/soundfx`、`/system/lib/soundfx`。
因此「放在哪个目录」是硬性规定，四个位置全部铺满是对的做法。

### effect 级 `loadEffect()` 三道关

```c
findLibrary(effect->library->name, libList)              // ⑥ 只在**加载成功**的库列表里查找
    ALOGE("Could not find library %s to load effect %s");   // 库失败时 effect 必然也失败
lib->desc->get_descriptor(&effect->uuid, desc)           // ⑦ 用 XML 的 uuid 向库索取 descriptor
    ALOGE("Error querying effect %s on lib %s");
#if ⑧ 第二道版本校验
if (EFFECT_API_VERSION_MAJOR(desc->apiVersion) != EFFECT_API_VERSION_MAJOR(EFFECT_CONTROL_API_VERSION))
    ALOGE("Bad API version %#08x for effect %s in lib %s, expected major %#08x");
findEffect(...) == 0                                     // ⑨ uuid 重复检查
    ALOGE("Effect %s uuid %s already exist");
```

**第 ⑧ 条是最关键的发现**：即使库加载成功，`descriptor.apiVersion` 的 major 也必须等于
HAL 编译时的 `EFFECT_CONTROL_API_VERSION` 的 major。这一字段与 library version 是**两个独立**的校验，
只改一处没有作用。

### `skipped N elements` 的含义

`loadLibraries` 每失败一个即 `++nbSkippedElement`，`loadEffects` 同理，最后汇总成：

```
XML effect configuration partially loaded, skipped N elements.
```

**N 本身不携带信息**，关键是紧邻它之前的 `ALOGE`。

## 1.2 现象与关卡对照

| 日志 | 关卡 | 处理 |
| --- | --- | --- |
| `Could not find library in effect directories` | ① | 库不在固定目录，或 32/64 位放错 |
| `Could not dlopen library ...: dlopen failed: ...` | ② | 依赖 / SELinux / 架构，看 dlerror 原文 |
| `Invalid effect library, failed not find symbol 'AELI'` | ③ | 符号被裁剪，用 `llvm-nm -D` 确认 |
| `Bad tag ... expected 0x41454c54` | ④ | 结构体布局错误，`audio_effect_library_t` 首字段必须是 tag |
| `Unsupported major version 0x00020000, expected 0x00030000` | ⑤ | 换 v3 模块 |
| `Could not find library monopan to load effect monopan` | ⑥ | 库加载失败，回到 ①–⑤ |
| `Error querying effect 9a1b2c3d-... on lib monopan` | ⑦ | XML uuid 与 descriptor 不一致，或 `get_descriptor` 未实现 |
| `Bad API version 0x00020000 for effect monopan ..., expected major 0x00030000` | ⑧ | 换 v3 模块（同时改了此处） |
| `Effect ... uuid ... already exist` | ⑨ | 配置有重复条目，`customize.sh` 以 `grep -v` 去重 |

第一轮的取证命令：

```sh
su -c 'logcat -d | grep -iE "EffectsFactoryConfigLoader|EffectsXmlConfigLoader|monopan"'
su -c 'dmesg | grep -i avc | grep -i mono'
```

## 1.3 当时的三个备选假设

**假设 A：HAL 打开的不是那四份配置**

`libeffectsconfig.so` 的字符串只能证明**候选路径**，不能证明实际选用了哪一份，
还可能存在 `/vendor/etc/audio/audio_effects.xml` 这种不带 sku 子目录的形态，以及 `/odm`。
关键在于 `ro.boot.product.vendor.sku` 的实际值。

**假设 B：XML 条目被 schema 校验丢弃**

AOSP 解析器为 `libxml2` + 命名空间校验。仅插入 `<library>` / `<effect>` 两行理论上安全，
但若原文件使用 v1.0 schema 而条目语法有差异，会被**静默**丢弃（计入 skipped）。

**假设 C：HAL 根本没走 `EffectsXmlConfigLoader`**

若 HAL 使用编译进去的**静态 effect 表**（部分高通/联想定制如此），XML 对它完全无效。
这一条只能靠反汇编确认。

## 1.4 反汇编所需的目标库

四个系统库可回答上述假设：

| 文件 | 用途 |
| --- | --- |
| `/vendor/lib/libeffectsconfig.so` | 还原路径拼接与 `EFFECT_LIBRARY_API_VERSION_CURRENT` 的实际值 |
| `/vendor/lib/libeffects.so` | 确认 `LD_EFFECT_LIBRARY_PATH` 的真实内容，是否存在静态 effect 表 |
| `/vendor/lib/hw/android.hardware.audio.effect@6.0-impl.so` | 确认 `createEffect` / `queryEffect` 是否有硬编码 UUID 表 |
| `/vendor/lib/hw/audio.primary.kona.so` | 主 HAL，确认配置加载入口 |

工具链：`llvm-objdump` / `llvm-readelf` / `llvm-nm`（NDK r27）、Python 3.12、`capstone` 5.0.7、`pyelftools` 0.33。
这一步只读常量，不改动任何系统文件。

## 1.5 改 HAL 库的风险判断

- 若只是**版本常量**问题 → 无需改 HAL，换模块即可，零风险
- 若是**静态表 / 白名单** → patch `libeffects.so` 属高危：该库被 audioserver 与 HAL 共用，
  patch 出错会整机无声。届时应以 Magisk overlay 提供修改后的 `.so`，并附带停用即恢复的开关
- 若 HAL 有签名 / 哈希校验（联想部分机型）→ 放弃 patch，改用替代方案

## 1.6 本轮结论

1. 不是「HAL 白名单」的定论。源码中存在**两道独立的主版本校验**，此前版本均使用 2.0，
   足以解释「库永远不被加载」，且修复成本最低
2. 双模块（v2 / v3）替换 + 重启即可验证，无需修改系统文件
3. 一条 grep 命令即可定位到 ①–⑨ 中的具体一关
4. 真正的白名单 / 静态表判断需要反汇编，工具链已就绪

---

# 二、`createEffect` 返回 -3

> 结论：`-3` 不是参数问题，是 **AudioFlinger 在调用库之前**就拒绝了请求。
> 根因是 `descriptor.flags` 使用 legacy 编码，在新编码下低 3 位恰好等于 `AUXILIARY`。

## 2.1 根因

`frameworks/av/services/audioflinger/AudioFlinger.cpp` 的 `AudioFlinger::createEffect`：

```cpp
// Do not allow auxiliary effects on a session different from 0 (output mix)
if (sessionId != AUDIO_SESSION_OUTPUT_MIX &&
     (descOut.flags & EFFECT_FLAG_TYPE_MASK) == EFFECT_FLAG_TYPE_AUXILIARY) {
    lStatus = INVALID_OPERATION;   // ← 即 -3
    goto Exit;
}
```

会话为 57（普通 track session，≠ 0），而 `flags = 0x00010001` 在新编码下：

```
0x00010001 & TYPE_MASK = 0x1 = EFFECT_FLAG_TYPE_AUXILIARY  → 拒绝
```

这解释了两件事：

1. 为什么返回 `-3`（`INVALID_OPERATION`）
2. 为什么**库一行日志都没有**——AudioFlinger 在 `goto Exit` 处就结束了，
   根本没走到调用库 `create_effect` 的代码。logcat 中的
   `EffectsFactory: EffectCreate() create_effect` 属于 HAL 侧另一条路径（枚举/查询），
   不是真正创建实例

## 2.2 `0x00010000` 这一建议不能照做

在 HIDL 编码（`audio_effect-base.h`，由 `android.hardware.audio.effect@7.0` 生成）中：

```
EFFECT_FLAG_TYPE_INSERT     = 0
EFFECT_FLAG_TYPE_AUXILIARY  = 1
EFFECT_FLAG_INSERT_FIRST    = 8        (0x8)
EFFECT_FLAG_INSERT_LAST     = 16       (0x10)
EFFECT_FLAG_HW_ACC_SIMPLE   = 65536    (0x10000)   ← 就是这个
```

`0x00010000` 会把类型位清成 INSERT（正确），但同时声明了 `HW_ACC_SIMPLE`（硬件加速简单模式），
等于告诉 HAL「这个效果跑在硬件里」，很可能触发另一条拒绝路径。

**正确值取 `0x8`**：`TYPE_INSERT(0) | INSERT_FIRST(8)`。依据是设备自带的 `downmix`
编译出来即为 `flags: 00000008`，它能在同一 HAL 上正常创建。

## 2.3 三个字段的正确组合

| 字段 | 值 | 依据 |
| --- | --- | --- |
| `AELI.version` | `0x00030000`（3.0） | 库级校验 |
| `descriptor.apiVersion` | `0x00020000`（2.0） | effect 级校验 |
| `descriptor.flags` | `0x00000008` | INSERT + INSERT_FIRST，且避开 AUXILIARY |

源码中已拆成三个独立宏（`MONOPAN_LIB_API_VERSION` / `MONOPAN_DESC_API_VERSION` / `MONOPAN_DESC_FLAGS`）。

## 2.4 日志设计

`create_effect` 入口：

```cpp
ALOGI("create_effect: session=%d ioId=%d", sessionId, ioId);
```

`SET_CONFIG`：

```cpp
ALOGI("SET_CONFIG: rate=%u channelsMask=%#x channels=%u format=%#x access=%u", ...);
```

据日志分流：

| 现象 | 结论 |
| --- | --- |
| 有 `create_effect:` 但无 `OK` | 卡在库内部（uuid 不匹配 / 内存） |
| 有 `create_effect: OK` 但无 `SET_CONFIG` | 实例已建，HAL 未配置它（链挂载问题） |
| 两者都有但仍无声音 | 进入 process 逻辑或增益参数问题 |
| 一条都没有 | 仍被上层拦截 |

## 2.5 验证

```sh
su -c "dumpsys media.audio_flinger | grep -B2 -A8 -i monop"
su -c "logcat -d | grep -iE 'MonoPanEffect|create_effect|SET_CONFIG' | tail -30"
```

应看到 `flags: 00000008`，以及：

```
MonoPanEffect: create_effect: session=NNN ioId=0
MonoPanEffect: create_effect: OK
MonoPanEffect: SET_CONFIG: rate=48000 channelsMask=0x3 channels=2 format=0x5 access=2
```

---

# 三、`setParameter` 返回 -1 的三种来源

> 本轮目标不是猜一个修法，而是**先把 -1 的真实来源逼出来**。
> 关键发现：库的日志不是没编进去，而是这台 ROM 过滤了 HAL 进程的 I 级日志。

## 3.1 排除「日志没编进去」

反汇编 `libmonopan.so` 确认：

```
UND  __android_log_print          ← 动态符号表中有引用
0xa7b4  bl 0x271a0                ← monoPanCreate 内确实有 PLT 调用
MonoPanEffect -> 偏移 26572       ← 字符串在 .rodata
```

因此是**运行时被过滤**。在 `/vendor/bin/hw/android.hardware.audio.service`（HAL 进程）中，
I 级日志在 `logcat -d` 里不可见——能看到的只有 `EffectsFactory:` 那几条，它们来自另一进程路径。

改法：`logLine()` 双通道

```cpp
__android_log_print(ANDROID_LOG_ERROR, "MonoPanEffect", "%s", buf);   // E 级
int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);                     // 同时写内核日志
```

E 级更不易被过滤；`/dev/kmsg` 是第二条完全独立的通路。
仅在 `create_effect` / `SET_CONFIG` / `SET_PARAM` / 未处理命令处写日志，`process()` 内不写，避免拖慢音频线程。

## 3.2 `-1` 的三种来源

原有实现把所有异常压成同一个 `-1`：

```kotlin
runCatching { method.invoke(effect, param, value) as? Int }
    .getOrElse { AudioEffect.ERROR }   // ← 所有异常都变成 -1
```

改为三种哨兵值：

```kotlin
RET_NO_METHOD  = -997   // getMethod 失败
RET_THREW      = -998   // invoke 抛异常
RET_BAD_RETURN = -999   // 返回非 int
其他            = HAL/框架返回的原值（-1、-22、-38…）
```

并增加双重重载兜底：先试 `setParameter(int, int)`，失败再用 `setParameter(byte[], byte[])` 自行拼接。
两条路径最终都落到 HAL 的 `EFFECT_CMD_SET_PARAM`，但若某条被裁剪或行为异常，另一条可以救场。

## 3.3 每秒 `FAILED_TRANSACTION` 的线索

取证日志中存在很规律的组合：

```
E EffectsFactoryHalHidl: ... dumpEffects: Status(EX_TRANSACTION_FAILED): 'FAILED_TRANSACTION: ' (from rpc)
I EffectsFactory: EffectCreate() create_effect
（每秒一组，持续 43 秒未停）
```

两点值得注意：

1. **effects HAL 的 binder 事务在反复失败**。若 `command` 走这条路失败，上层拿到的就是 -1，
   而库根本收不到 `SET_PARAM`
2. **`create_effect` 每秒都在发生**，说明有组件在不停重建 effect——正常实现会缓存
   `AudioEffect` 句柄，不应每秒创建

kmsg 日志可以直接区分：

| kmsg 中看到 | 含义 |
| --- | --- |
| `create_effect: session=57` 反复出现 | 确实在反复创建（缓存失效或上层重建） |
| 有 `create_effect` 但无 `SET_PARAM` | 命令未到达库，卡在 AudioFlinger/HAL 事务 |
| 有 `SET_PARAM: cmdSize=… psize=… vsize=…` | 参数已到库，检查 psize/vsize（应为 4/4 或 4/2） |
| `SET_PARAM: 未知 param=N` | App 与库的索引不一致 |
| `SET_PARAM: OK` 但上层仍报 -1 | 问题在 HAL 返回路径 |

---

# 四、运行时枚举重载

> `-997`（反射拿不到方法）说明命令压根没有发出。
> 但根因**不是**「AOSP 里只有三参数签名」——那个签名在 AOSP 中并不存在。
> 真实情况是这台 ROM 暴露的方法集与 AOSP 不同，因此改为运行时枚举、按实际可用自动适配。

## 4.1 事实核查

`android13-release` 分支的 `AudioEffect.java` 中：

```java
696: public int setParameter(byte[] param, byte[] value)
709: public int setParameter(int param, int value) throws IllegalStateException
723: public int setParameter(int param, short value)
738: public int setParameter(int param, byte[] value)
752: public int setParameter(int[] param, int[] value)
778: public int setParameter(int[] param, short[] value)
805: public int setParameter(int[] param, byte[] value)
```

两点：

- **`setParameter(int, int)` 在 Android 13 确实存在**（第 709 行，自 API 9 起为公开 API）
- **三参数 `(int psize, byte[] param, byte[] value)` 在 AOSP 中不存在**

但设备上 `getMethod("setParameter", int, int)` 取不到方法也是事实（`-997` 不会说谎）。
说明该 ROM 暴露的方法集与 AOSP 不同——可能是 hidden API 名单、ROM 裁剪或定制。

## 4.2 不能直接调用公开 API

```kotlin
effect.setParameter(4, param, value)   // 编译不通过
```

`compileSdk 36` 的 `android.jar` 中：

```
public class android.media.audiofx.AudioEffect {
  public AudioEffect$Descriptor getDescriptor();
  public boolean getEnabled();
  public int getId();
  public boolean hasControl();
  public static AudioEffect$Descriptor[] queryEffects();
  public void release();
  public void setControlStatusListener(...);
  public void setEnableStatusListener(...);
  public int setEnabled(boolean);
  // ← 没有任何 setParameter
}
```

SDK 36 把所有 `setParameter` 从公开 stub 中移除了，因此**编译期只能使用反射**。

## 4.3 枚举 + 自动分派

```kotlin
private val paramInvoker: ParamInvoker? by lazy {
    val methods = AudioEffect::class.java.methods.filter { it.name == "setParameter" }
    logMono("可用 setParameter 重载: " + methods.joinToString { "(${it.parameterTypes...})" })
    // 按优先级挑选
    (int,int) → (int,byte[]) → (byte[],byte[]) → (int,byte[],byte[]) → (int,short)
}
```

| 形态 | 传参 |
| --- | --- |
| `(int,int)` | `(param, value)` |
| `(int,short)` | `(param, value.toShort())` |
| `(int,byte[])` | `(param, 4 字节小端 value)` |
| `(byte[],byte[])` | `(4 字节 param, 4 字节 value)` |
| `(int,byte[],byte[])` | `(4, 4 字节 param, 4 字节 value)` |

自检输出末尾增加「实际重载列表」，用于确定该 ROM 到底提供了哪些形态：

```
===== AudioEffect.setParameter 实际重载 =====
(int,int); (int,short); (int,byte[]); (byte[],byte[]); (int[],int[])...
```

判读：

- 列表中有 `(int,int)` 但仍报 -997 → hidden API 拦截（方法可取到，调用被拦）
- 列表中没有 `(int,int)`，只有其他形态 → ROM 裁剪，已可自动适配
- 列表为空 → 该 ROM 禁止反射，需换方案（AIDL / 直接构造 `effect_param_t` 走 native）

---

# 五、本机唯一的 `setParameter(int[], short[])`

> 自检输出确定了关键事实：这台 ROM **只暴露一个** `setParameter` 重载——`(int[], short[])`，
> 标准形态 `(int,int)` 根本不存在。上一版的枚举确实遗漏了它。

## 5.1 被遗漏的重载

1.9.2 的枚举列表：

```
(int,int) → (int,short) → (int,byte[]) → (byte[],byte[]) → (int,byte[],byte[])
```

没有 `(int[], short[])`（`IntArray` + `ShortArray`）——即 `AudioEffect.java` 第 778 行的
vendor 扩展形态。AOSP 中存在，但少见使用，因此被遗漏。

更关键的是：**该 ROM 把其他 7 个全部裁掉，只留这一个**，于是枚举全部落空，直接落到 `-997`。

改为「**保留全部候选、逐个尝试**」：

```kotlin
(int,int) → (int,short) → (int,byte[]) → (byte[],byte[]) → (int,byte[],byte[]) → (int[],short[])
```

第一个返回 0 的算成功，日志写明是哪个形态：

```
setParameter(0,1) 由 kind=5 写入成功
```

## 5.2 连带问题：该重载的 `vsize` 只有 2 字节

这是它与标准形态的**本质区别**，只改 App 端不够。

`setParameter(int[], short[])` 在 AOSP 中的实现：

```java
byte[] p = intToByteArray(param);     // int[]  → 4 * N 字节
byte[] v = shortToByteArray(value);   // short[] → 2 * N 字节
return setParameter(p, v);
```

因此 `intArrayOf(0)` + `shortArrayOf(1)` 到达库时：

```
psize = 4   (一个 int)
vsize = 2   (一个 short)   ← 不是 4
```

而库原有校验：

```cpp
if (p->psize < sizeof(int32_t) || p->vsize < sizeof(int32_t)) return -EINVAL;
```

`vsize=2 < 4` → 直接拒绝。

改为按实际 `vsize` 读取：

```cpp
int32_t value;
if (p->vsize >= sizeof(int32_t)) {
    value = *(const int32_t *)(p->data + valueOffset(p->psize));   // int 重载
} else {
    value = *(const int16_t *)(p->data + valueOffset(p->psize));   // short 重载
}
```

`short` 的 `-32768..32767` 范围足以覆盖所有参数（`mono` 为 0/1，增益 mB 为 `-6000..0`），无精度损失。

日志同时打印 `vsize`：

```
SET_PARAM: cmdSize=18 psize=4 vsize=2 param=0 value=1 (vsize=2)
```

（`cmdSize = 12 + 4 + 2 = 18`，与 `vsize=2` 自洽。）

## 5.3 自检字段的信息量为零

```
· MonoPan MonoPan / EOOK-ZORE
    api=读不到 flags=读不到
```

所有条目的 `api` 与 `flags` 都是「读不到」——SDK 36 的 `Descriptor` 类删除了这两个字段
（只剩 name / implementor / connectMode / type / uuid），反射兜底在 `methods` 层面也取不到。
不影响功能，但这两个字段可考虑移除，或改为从 `dumpsys` 获取。

---

# 六、把声道位置还给 DynamicsProcessing

> 这一轮的回归是设计错误：上一版让 MonoPan 一并接管「合并 + 声道位置」，
> 而它在本机没有真正出声时，DP 已被释放——**新功能把旧功能当了抵押**。

## 6.1 回归的成因

1.9.0~1.9.3 的逻辑：

```kotlin
if (useMonoPan) {
    handle.releaseChannelStage()        // ← 释放了 DP
    val ok = applyMonoPan(...)          // 让 MonoPan 做合并 + 左右增益
    if (!ok) applyBalance(...)          // 失败才回退 DP
}
```

问题在于 **`applyMonoPan` 返回 true 只代表「参数写进去了」，不代表「声音真的变了」**。
MonoPan 虽然注册成功、实例 Enabled，但 `process` 是否被调用、输出是否正确，上层完全无法感知。于是：

- 参数写入成功 → 上层认为接管成功 → DP 已被释放
- 但 MonoPan 实际未出声或输出不对 → **声道位置彻底消失**

## 6.2 修复：职责重新划分

| 功能 | 由谁实现 | 依据 |
| --- | --- | --- |
| 合并声道 `(L+R)/2` | MonoPan | DP 无法做跨声道混合 |
| 声道位置（左右增益） | **DynamicsProcessing** | 本机已验证可靠 |
| 主音量 | LoudnessEnhancer | 一直可靠 |

```kotlin
val monoOk = applyMonoPan(...)    // 只在 mono=1 时挂载，左右增益恒 0dB
val balanceOk = applyBalance(...) // 声道位置始终由 DP 负责
```

MonoPan 的左右增益**永远传 0dB**，把信号原样交给后面的 DP。
链路顺序（MonoPan 为 `insert first`）天然正确：先合并，再调左右。

效果：

- 不开合并 → MonoPan 完全不挂 → 与旧版行为**完全一致**
- 开合并 → MonoPan 做合并，DP 做位置 → 两个功能都在
- MonoPan 再次失效 → **只有合并无效，声道位置不受影响**

## 6.3 文案修正

旧文案：

```
已对 0 个会话下发音量，MonoPan 已接管合并声道与声道位置
```

音量满格时 `LoudnessEnhancer` 本来就不挂，`volumeApplied` 自然为 0，但这句话会让人误解为
「一个会话都没生效」。改为按实际动作逐项报告：

```
声道位置 1 个会话 已生效
合并声道 1 个会话，声道位置 1 个会话 已生效
配置已保存，等待下一次同步（当前监听 1 个会话）
```

## 6.4 `process` 首次调用日志

这是「效果是否进入处理链」的唯一直接证据：

```
MonoPan: process 首次调用: frames=1920 channels=2 format=0x5 enabled=1 mono=1 \
         leftMb=0 rightMb=0 access=2 inPlace=1
```

| 字段 | 含义 |
| --- | --- |
| `format=0x5` | `PCM_FLOAT`，说明 `SET_CONFIG` 到达了库 |
| `enabled=1` | `EFFECT_CMD_ENABLE` 到达了库 |
| `mono=1` | 参数写入生效 |
| `access=2` | `ACCUMULATE` 模式 |
| `inPlace=1` | 输入输出是同一块 buffer |

**若这条日志完全不出现**，说明 `process` 从未被调用——dumpsys 中的 `Enabled y`
只是 AudioFlinger 的记录，效果并未进入实际处理链。

---

# 七、合并声道始终不生效（2.6）

> 结论：这台 HAL 的 `EFFECT_CMD_SET_CONFIG` 发送 **64 字节**，与 AOSP 的
> `effect_config_t`（32 字节）布局不同。按 AOSP 定义解析会让采样率 `48000`(`0xbb80`)
> 落进 `format` 字段，`process()` 的 `switch` 全部落空、静默透传。

完整排查历程见 [MonoPan-2.6-合并声道修复.md](MonoPan-2.6-合并声道修复.md)，此处只记结论：

| 偏移（每份内） | 字段 | 实测值 |
| --- | --- | --- |
| `+8` | `samplingRate` | 48000 |
| `+12` | `channels` | 3 |
| `+28` | `format`（1 字节） | `05` = `PCM_FLOAT` |
| `+29` | `accessMode`（1 字节） | input=`01` READ，output=`00` WRITE |

每份 32 字节，input 在前、output 在后，两份同构，总长 64。

---

# 八、附：模块与构建记录

## 8.1 首版集成（AppVolume 1.9.0 + MonoPanEffect 1.0）

### 参数契约

| param | 名称 | 值 |
| --- | --- | --- |
| 0 | mono | 0 关 / 1 开（两耳输出 `(L+R)/2`） |
| 1 | leftMb | 左增益，0.01 dB（`-6000` 及以下视为静音） |
| 2 | rightMb | 右增益，同上 |

处理逻辑：

```
if (mono) { m = (l + r) * 0.5f; l = m; r = m; }
outL = clamp(l * 10^(leftMb/2000))
outR = clamp(r * 10^(rightMb/2000))
```

支持 `PCM_FLOAT` / `PCM_16_BIT` / `PCM_32_BIT`，并处理 `ACCUMULATE` 访问模式。

### flags 编码的初次纠正

早期曾把设备上的 `flags: 00000008` 误读为 `PRE_PROC`。实际上新版
（`system/media/audio/include/system/audio_effect-base.h`）使用另一套编码：

```
EFFECT_FLAG_TYPE_INSERT   = 0
EFFECT_FLAG_INSERT_FIRST  = 8
```

而 legacy `hardware/audio_effect.h` 为 `TYPE_INSERT = 0x1`、`INSERT_FIRST = 0x10000`。
dumpsys 输出的是**新版 HIDL 值**，因此 `0x8` 实为 `INSERT | INSERT_FIRST`。

### 增益映射

App 端增益映射**以居中为 0dB**。原等功率律在正中间两侧均为 −3dB，而旧 DP 路径在 `pan=0`
时不挂效果（0dB 直通），直接套用会让人觉得「一开声道位置声音就变小」。因此 `panToPanDb()` 将较大一侧归一到 0dB：

- `pan=0` → 左 0dB / 右 0dB
- `pan=-1` → 左 0dB / 右 −∞
- `pan=+1` → 左 −∞ / 右 0dB

两端比值仍为 cos/sin，声像位置不变，且无正向增益造成削波。

### 挂载与回退

`AudioEffect(UUID, UUID, 0, sessionId)` 在 compileSdk 36 的 stub 中不是公开 API，仍用反射。
MonoPan 的 type 与 uuid 相同（`9a1b2c3d-1234-5678-9abc-def011223344`）。
`AudioEffect.queryEffects()` 探测是否已注册，**10 秒节流重查**，装完模块无需重启 App。

未装模块时自动退回旧链路：`downmix` 做合并 + `DynamicsProcessing` 做声道位置。
MonoPan 挂载或写参数失败时，当次回退到 DP。

### 模块设计：不预置整份 XML

早期版本为在开机时就地注入，避免丢失设备的厂商 effect：

1. 读 `/vendor/etc/audio_effects.xml`
2. 用 `sed 's/></>\n</g'` 展开成每标签一行（原文件为单行时也能插到正确位置）
3. 在 `<libraries>` 后插入 `<library name="monopan" path="libmonopan.so"/>`
4. 在 `<effects>` 后插入 `<effect ... uuid="9a1b2c3d-1234-5678-9abc-def011223344"/>`
5. `chcon` 延续 vendor 配置的 SELinux 类型，然后 `mount --bind` 覆盖原文件

已知风险：

- 改动的是 `/vendor` 的挂载视图，Magisk 卸载模块 + 重启即完全回滚，不动真实分区
- 若该 ROM 的 `audio_policy_configuration.xml` 指向的不是 `/vendor/etc/audio_effects.xml`
  （部分机型在 `/odm/etc/`），脚本会打印「不存在，跳过」，需手工改路径
- 若 bind 被 SELinux 拦截，自检中看不到 MonoPan

## 8.2 32 位库与 overlay 时机（MonoPanEffect 1.1）

### 问题一：HAL 是 32 位

`android.hardware.audio.service` 是 32 位进程，只会在 `/vendor/lib/soundfx/` 中查找库，
而 1.0 模块只放进了 `lib64`：

```
E EffectsFactoryConfigLoader: Could not find library in effect directories: libmonopan.so
```

修法：

1. **构建脚本改为双 ABI**：`build_monopan.ps1` 中 `-Abis @('arm64-v8a','armeabi-v7a')` 循环编译，
   32 位使用 `armv7a-linux-androideabi33-clang++`
2. **模块两份都放**：`system/vendor/lib/soundfx/` + `system/vendor/lib64/soundfx/`

| 路径 | Class | Machine | 依赖 | 导出 |
| --- | --- | --- | --- | --- |
| `lib/soundfx` | ELF32 | ARM | liblog/libm/libdl/libc | `AELI` |
| `lib64/soundfx` | ELF64 | AArch64 | liblog/libm/libdl/libc | `AELI` |

两份均**静态链接 libc++**（`-static-libstdc++`），依赖中没有 `libc++_shared.so`——
`/vendor` 中不存在该库，动态链接会直接加载失败。

### 问题二：bind mount 晚于 HAL 启动

`post-fs-data.sh` 中的 `mount --bind` 执行时，HAL 已经读完配置。

改为**安装时生成、开机靠 overlay**：

```
安装阶段：读 /vendor/etc/audio_effects.xml → 注入两行 → 写入 module/system/vendor/etc/audio_effects.xml
开机阶段：Magisk 先做 overlay（早于 HAL）→ HAL 直接读到含 monopan 的配置
```

这样绕开了时机问题，也无需手动导出原文件——安装时设备处于运行状态，`customize.sh`
直接读 `/vendor` 即可。`post-fs-data.sh` 保留但**只写诊断日志**，不再做任何挂载。

---

# 九、关键结论汇总

| # | 约束 | 值 / 做法 | 若违反 |
| --- | --- | --- | --- |
| 1 | `AELI.version` | 3.0 | `Unsupported major version` |
| 2 | `descriptor.apiVersion` | 2.0 | 进 `Skipped effects` |
| 3 | `descriptor.flags` | `0x8`（HIDL 编码） | 被读成 `AUXILIARY`，`createEffect` 返回 -3 |
| 4 | 库文件位置 | 四处铺满（32/64 × system/vendor） | `Could not find library` |
| 5 | C++ 运行时 | 静态链接 libc++ | `/vendor` 缺 `libc++_shared.so`，加载失败 |
| 6 | `setParameter` 重载 | 运行时枚举、逐个尝试 | 本机仅 `(int[], short[])`，硬编码必失败 |
| 7 | `effect_param_t` 的 value | 按实际 `vsize` 读 `int32` 或 `int16` | `vsize=2 < 4` 被库自身拒绝 |
| 8 | `EFFECT_CMD_OFFLOAD` | 返回 `-EINVAL` | 返回 0 等于声明支持 offload，效果被排到 bypass 链 |
| 9 | `SET_CONFIG` 布局 | 64 字节，`format` 在 `+28`（1 字节） | 采样率串位进 `format`，`process` 静默透传 |
| 10 | 模块启用状态 | 无 `disable` 文件 | Magisk 不挂载，外观一切正常却完全不加载 |
| 11 | 模块包结构 | 含 `META-INF/com/google/android/update-binary` | Magisk App 无法刷入 |
| 12 | HAL 进程日志 | E 级 + `/dev/kmsg` | I 级日志在 `logcat` 中不可见 |
