# MonoPan HAL 研究结论（第一轮：源码侧定位 + 可验证产物）

> 结论先说：**还没到「白名单」这一步。** 从 AOSP 源码还原出的加载路径里，有两道**独立的
> 主版本校验**，而之前 1.0–1.9 全部用 2.0 —— 如果这台 HAL 要的是 3.0，无论怎么改 SELinux、
> 路径、配置都不会生效。这一轮先把这个可能性做成可直接验证的产物，再谈 patch。

---

## 1. 交付物

| 文件 | 用途 |
| --- | --- |
| `dist/MonoPanEffect-1.1-v2.zip` | 库声明 **API 2.0**（之前所有版本都是这个值） |
| `dist/MonoPanEffect-1.1-v3.zip` | 库声明 **API 3.0**（部分 Android 13+ 定制 HAL 要求） |
| `dist/hal-diag.sh` | 一次性取证脚本，输出 `/sdcard/Download/MonoPan-Go/hal-diag.txt` |

两个模块的差别只有 `.so` 里 `AELI.version` 与 `descriptor.apiVersion` 两个字段（已用脚本逐字节核验）：

```
libmonopan.so      AELI.version=0x20000  descriptor.apiVersion=0x20000
libmonopan-v3.so   AELI.version=0x30000  descriptor.apiVersion=0x30000
```

---

## 2. 从源码还原的加载路径（关键发现）

`frameworks/av/media/libeffects/factory/EffectsXmlConfigLoader.cpp`（HIDL 6.0 的 legacy 加载器
就是这个逻辑，`libeffectsconfig.so` 是厂商化的同一份实现）：

### 2.1 库级：`loadLibrary()` 五道关

```c
if (!resolveLibrary(relativePath, &absolutePath))        // ① 在 LD_EFFECT_LIBRARY_PATH 里按 access(R_OK) 找
    ALOGE("Could not find library in effect directories: %s", relativePath);
dlopen(path, RTLD_NOW)                                   // ② 加载
    ALOGE("Could not dlopen library %s: %s", path, dlerror());
dlsym(handle, "AELI")                                    // ③ 找入口符号
    ALOGE("Invalid effect library, failed not find symbol 'AELI' ...");
if (description->tag != AUDIO_EFFECT_LIBRARY_TAG)        // ④ 校验 tag
    ALOGE("Bad tag %#08x in description structure, expected %#08x ...");
#if ⑤ 主版本校验
if (EFFECT_API_VERSION_MAJOR(description->version) != EFFECT_API_VERSION_MAJOR(EFFECT_LIBRARY_API_VERSION_CURRENT))
    ALOGE("Unsupported major version %#08x, expected %#08x for library %s");
```

注意 `resolveLibrary` 是**编译期固定的目录表** `LD_EFFECT_LIBRARY_PATH`，不是从 XML 读的。
你 strings 里那四条 `/lib/soundfx/`、`/odm/lib/soundfx`、`/vendor/lib/soundfx`、`/system/lib/soundfx`
就是它。所以「放哪个目录」是死规定，1.9 铺四份是对的。

### 2.2 effect 级：`loadEffect()` 三道关

```c
findLibrary(effect->library->name, libList)              // ⑥ 只在**加载成功**的库列表里找
    ALOGE("Could not find library %s to load effect %s");   // 库失败时 effect 必然也失败
lib->desc->get_descriptor(&effect->uuid, desc)           // ⑦ 用 XML 的 uuid 问库要 descriptor
    ALOGE("Error querying effect %s on lib %s");
#if ⑧ 第二道版本校验（之前完全没注意到）
if (EFFECT_API_VERSION_MAJOR(desc->apiVersion) != EFFECT_API_VERSION_MAJOR(EFFECT_CONTROL_API_VERSION))
    ALOGE("Bad API version %#08x for effect %s in lib %s, expected major %#08x");
findEffect(...) == 0                                     // ⑨ uuid 重复检查
    ALOGE("Effect %s uuid %s already exist");
```

**第 ⑧ 条是这次最重要的发现**：即使库加载成功，descriptor 里 `apiVersion` 的 major 也必须等于
HAL 编译时的 `EFFECT_CONTROL_API_VERSION` 的 major。之前我们把这个字段硬编码成 2.0，
与 library version 是分开的两处，只改一处没用。

### 2.3 `skipped N elements` 是上面这些失败的总数

`loadLibraries` 每失败一个就 `++nbSkippedElement`，`loadEffects` 同理，最后汇总成
`XML effect configuration partially loaded, skipped N elements.`。
所以 **N 本身不带信息，关键是紧挨着它前面的 ALOGE**。

---

## 3. 对任务单证据的重新解读

| 你的证据 | 我的解读 |
| --- | --- |
| `Libraries loaded` 里从来没有 `Library monopan` | 卡在 ①–⑤（**库级**），不是 ⑥–⑨。范围立刻收窄一半 |
| 一直 `skipped N elements` | 需要看紧邻的 ALOGE 才知道 N 里有没有我们 |
| `linker --list` 依赖全解析成功 | 排除 ② 的依赖缺失；但 ② 仍可能因 SELinux 执行权限失败（`avc denied` 在 dmesg，不在 logcat） |
| SELinux 改成 `system_lib_file` 仍失败 | 若真是 `avc denied`，dmesg 一定有；没有就说明不是 SELinux |
| 四份配置都含 monopan | 覆盖了 `/vendor/etc`、`sku_taro`、`.conf`；但**未必是 HAL 实际打开的那份** |

---

## 4. 现在就能做的判定（一条命令）

装 `v2` 那个模块、重启，然后：

```sh
su -c 'logcat -d | grep -iE "EffectsFactoryConfigLoader|EffectsXmlConfigLoader|monopan"'
su -c 'dmesg | grep -i avc | grep -i mono'
```

把输出对着下表看，**命中哪一行就说明卡在哪一关**：

| 日志 | 关卡 | 处理 |
| --- | --- | --- |
| `Could not find library in effect directories` | ① | 库没在固定目录里，或 32/64 位放错 |
| `Could not dlopen library ...: dlopen failed: ...` | ② | 依赖/SELinux/架构；看 dlerror 原文 |
| `Invalid effect library, failed not find symbol 'AELI'` | ③ | 符号被裁；`llvm-nm -D` 确认有 `AELI` |
| `Bad tag ... expected 0x41454c54` | ④ | 结构体布局不对（`audio_effect_library_t` 首字段必须是 tag） |
| **`Unsupported major version 0x00020000, expected 0x00030000`** | ⑤ | **换成 v3 模块，重启** |
| `Could not find library monopan to load effect monopan` | ⑥ | 库加载失败（回到 ①–⑤） |
| `Error querying effect 9a1b2c3d-... on lib monopan` | ⑦ | XML 的 uuid 与库里 descriptor 不一致，或 `get_descriptor` 没实现 |
| **`Bad API version 0x00020000 for effect monopan ..., expected major 0x00030000`** | ⑧ | **换成 v3 模块**（v3 同时改了这处） |
| `Effect ... uuid ... already exist` | ⑨ | 配置里有重复条目；v2/v3 的 `customize.sh` 已加 `grep -v name="monopan"` 去重 |

如果 ⑤ 或 ⑧ 命中 → 直接换 v3，这是本轮最可能一次解决的问题。

---

## 5. 如果版本不是原因，剩下的三个假设

### 假设 A：HAL 打开的不是那四份配置

`libeffectsconfig.so` 的字符串只能证明**候选路径**，不能证明它选了哪个（还可能有
`/vendor/etc/audio/audio_effects.xml` 这种不带 sku 子目录的形态，以及 `/odm`）。
任务单 1.5 说「发现 HAL 优先读 sku 目录」，但**没有 `ro.boot.product.vendor.sku` 的实际值**。

`hal-diag.sh` 第 1、5 节会打出 sku 值和所有 `audio_effects*` 文件；如果
`/vendor/etc/audio/audio_effects.xml` 存在而没被覆盖，这就是漏点。

### 假设 B：XML 条目被 schema 校验丢掉

AOSP 的解析器是 `libxml2` + 命名空间校验（`xmlNs`）。我们只插了 `<library>` / `<effect>` 两行，
理论上安全；但如果原文件用的是 v1.0 schema 而条目语法有差异，就会被**静默**丢弃（计入 skipped）。
诊断脚本会把每份配置里 `<libraries>` / `<effects>` 附近的原文打出来核对。

### 假设 C：HAL 根本没走 `EffectsXmlConfigLoader`

如果 HAL 用的是编译进去的**静态 effect 表**（部分高通/联想定制会这样做），那 XML 对它完全无效——
这也解释了「四份配置齐全仍然不加载」。**这一条只能靠反汇编确认**（见第 6 节）。

---

## 6. 反汇编需要的东西（已经准备好了工具链）

本机已就位：`llvm-objdump` / `llvm-readelf` / `llvm-nm`（NDK r27）、`python 3.12`、
`capstone 5.0.7`、`pyelftools 0.33`。

**请把这四个文件拷到电脑**（手机端）：

```sh
su -c 'mkdir -p /sdcard/Download/MonoPan-Go/hal && cp /vendor/lib/libeffects.so /vendor/lib/libeffectsconfig.so /vendor/lib/hw/android.hardware.audio.effect@6.0-impl.so /vendor/lib/hw/audio.primary.kona.so /sdcard/Download/MonoPan-Go/hal/'
```

然后电脑端 `adb pull /sdcard/Download/MonoPan-Go/hal`（或文件管理器拷出来），放到
`<workspace>\appvolume\.tmp\hal\`，我就能做任务 A/B：

1. `libeffectsconfig.so`：还原路径拼接与 `EFFECT_LIBRARY_API_VERSION_CURRENT` 的实际值
   （直接读常量就能确认 ⑤ 的 expected 到底是 2.0 还是 3.0）
2. `libeffects.so`：确认 `LD_EFFECT_LIBRARY_PATH` 的真实内容、是否有静态 effect 表
3. `effect@6.0-impl.so`：确认 `createEffect` / `queryEffect` 是否有硬编码 UUID 表（假设 C）

**这一步不需要改任何东西，只是读常量**，风险为零。拿到之后能否 patch、patch 哪一处，就能给出确定答案。

---

## 7. 关于「改 HAL 库」的风险判断（先说清楚）

- 如果只是**版本常量**问题 → 根本不用改 HAL，换 v3 模块即可，零风险。
- 如果是**静态表/白名单** → patch `libeffects.so` 属于高危：该库被 audioserver 与 HAL 共用，
  patch 出错会整机无声。届时我会用 Magisk overlay 提供修改后的 `.so`，并附停用即恢复的开关；
  但**不建议**在没有反汇编确认前动手。
- 如果 HAL 有签名/哈希校验（联想部分机型有）→ 放弃 patch，转替代方案（电脑端 Voicemeeter，
  或接受 AppVolume 现成的「分应用偏左/偏右」）。

---

## 8. 本轮结论

1. **不是「HAL 白名单」定论**。源码里存在两道独立的主版本校验，之前的 1.0–1.9 都用 2.0，
   这在逻辑上足以解释「库永远不被加载」，且成本最低。
2. 已产出 v2/v3 两个模块，替换 + 重启即可验证，不需要改系统文件。
3. 已产出取证脚本，一条命令能定位到 ①–⑨ 中的具体一关。
4. 真正的白名单/静态表判断，需要那四个 `.so`；工具链已备好，拿到后可直接出结论。

> 下一步最省事的顺序：**先跑 `hal-diag.sh`（或那条 grep）**。如果日志里出现
> `Unsupported major version` 或 `Bad API version`，换 v3 就结束了，反汇编都不用做。
