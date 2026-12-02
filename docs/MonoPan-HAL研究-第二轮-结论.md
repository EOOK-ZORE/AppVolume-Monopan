# MonoPan 2.2：createEffect 返回 -3 的根因与修复

> 结论：`-3` 不是参数问题，是 **AudioFlinger 在调用库之前** 就把请求拒了。
> 根因是 `descriptor.flags` 用了 legacy 编码，在新编码下低 3 位恰好等于 `AUXILIARY`。

## 产物

| 文件 | 说明 |
| --- | --- |
| `dist/MonoPanEffect-2.2.zip` | 基于你验证通过的 2.1 结构，只换了 4 份 `.so` |

zip 内四份库（已逐字节抽验）：

```
system/lib/soundfx/libmonopan.so        AELI=0x30000 desc=0x20000 flags=0x8
system/lib64/soundfx/libmonopan.so      AELI=0x30000 desc=0x20000 flags=0x8
system/vendor/lib/soundfx/libmonopan.so    同上
system/vendor/lib64/soundfx/libmonopan.so  同上
```

配置、SELinux、目录结构**完全沿用 2.1**（你已验证注册成功），只换库。

---

## 1. 根因：AudioFlinger 拒绝 AUXILIARY 类型

`frameworks/av/services/audioflinger/AudioFlinger.cpp` 的 `AudioFlinger::createEffect`：

```cpp
// Do not allow auxiliary effects on a session different from 0 (output mix)
if (sessionId != AUDIO_SESSION_OUTPUT_MIX &&
     (descOut.flags & EFFECT_FLAG_TYPE_MASK) == EFFECT_FLAG_TYPE_AUXILIARY) {
    lStatus = INVALID_OPERATION;   // ← 就是 -3
    goto Exit;
}
```

我们的会话是 57（普通 track session，≠ 0），而 `flags = 0x00010001` 在新编码下：

```
0x00010001 & TYPE_MASK  = 0x1 = EFFECT_FLAG_TYPE_AUXILIARY   → 拒绝
```

**这完美解释了两件事**：

1. 为什么返回 `-3`（`INVALID_OPERATION`）
2. 为什么**库一行日志都没打**——AudioFlinger 在这行 `goto Exit` 就结束了，
   根本没走到 `EffectCreate` 里调用库的 `create_effect`。你看 logcat 里的
   `EffectsFactory: EffectCreate() create_effect` 是 HAL 侧另一条路径（枚举/查询），
   不是真正创建实例。

---

## 2. 任务单里 `0x00010000` 这个建议不能照做

任务单建议「最小改动是 `0x00010000`」。但在 HIDL 编码（`audio_effect-base.h`，由
`android.hardware.audio.effect@7.0` 生成）里：

```
EFFECT_FLAG_TYPE_INSERT     = 0
EFFECT_FLAG_TYPE_AUXILIARY  = 1
EFFECT_FLAG_INSERT_FIRST    = 8        (0x8)
EFFECT_FLAG_INSERT_LAST     = 16       (0x10)
EFFECT_FLAG_HW_ACC_SIMPLE   = 65536    (0x10000)   ← 就是这个
```

`0x00010000` 会把类型位清成 INSERT（对），但同时声明了 **`HW_ACC_SIMPLE`（硬件加速简单模式）**，
等于告诉 HAL「这个效果跑在硬件里」，很可能换来另一条拒绝路径。

**正确值取 `0x8`**：`TYPE_INSERT(0) | INSERT_FIRST(8)`。这不是猜的——你设备上自带的
`downmix` 编译出来就是 `flags: 00000008`，它能在同一个 HAL 上正常创建，所以 `0x8` 是这台
HAL 认的编码。

---

## 3. 三个字段的正确组合

| 字段 | 值 | 为什么 |
| --- | --- | --- |
| `AELI.version` | `0x00030000`（3.0） | 库级校验，你这台要求 3.0 |
| `descriptor.apiVersion` | `0x00020000`（2.0） | effect 级校验，你这台要求 2.0 |
| `descriptor.flags` | `0x00000008` | INSERT + INSERT_FIRST，且避开 AUXILIARY |

源码里已经拆成三个独立宏（`MONOPAN_LIB_API_VERSION` / `MONOPAN_DESC_API_VERSION` /
`MONOPAN_DESC_FLAGS`），不再共用一个值——上一版就是共用才错的。

---

## 4. 新增的日志（任务 2、3）

`create_effect` 入口：

```cpp
ALOGI("create_effect: session=%d ioId=%d", sessionId, ioId);
```

`SET_CONFIG`（HAL 把实际音频参数传进来时）：

```cpp
ALOGI("SET_CONFIG: rate=%u channelsMask=%#x channels=%u format=%#x access=%u",
      ...);
```

这两条就是为了回答「下次还失败，是卡在哪」：

- **有 `create_effect:` 但没有 `OK`** → 卡在我们的库内部（uuid 不匹配 / 内存）
- **有 `create_effect: OK` 但没有 `SET_CONFIG`** → 库建了实例，HAL 没配置它（链挂载问题）
- **两个都有但还是没声音** → 进入 process 逻辑或增益参数问题
- **一条都没有** → 还是被上层拦了（这次是 AudioFlinger 的其它检查）

---

## 5. 装机与验证

1. Magisk 里先用 2.2 覆盖 2.1（模块 id 相同，直接升级）
2. 重启
3. 确认注册没退步：

```sh
su -c "dumpsys media.audio_flinger | grep -B2 -A8 -i monop"
```

应看到 `flags: 00000008`（这次的关键变化）。

4. 打开 App 的「合并声道」开关，然后：

```sh
su -c "logcat -d | grep -iE 'MonoPanEffect|create_effect|SET_CONFIG' | tail -30"
```

期望至少出现：

```
MonoPanEffect: create_effect: session=NNN ioId=0
MonoPanEffect: create_effect: OK
MonoPanEffect: SET_CONFIG: rate=48000 channelsMask=0x3 channels=2 format=0x5 access=2
```

（`format=0x5` 是 `PCM_FLOAT`，`access=2` 是 `ACCUMULATE`，都是正常的 insert effect 配置。）

5. 听感：开合并后两耳内容相同；声道位置拉到最左只有左耳。

---

## 6. 如果这次仍然 -3

按第 4 节的「有没有 `create_effect:` 日志」分流：

- **没有** → 仍被 AudioFlinger 拦。下一步看 `logcat | grep -i createEffect` 里
  AudioFlinger 的 `ALOGE`，或者把 flags 再试 `0x10`（INSERT_LAST）与 `0x0`（INSERT_ANY）各一版；
  也可以把 `su -c "dumpsys media.audio_flinger | grep -A6 -i monop"` 的 `flags:` 实际值发我核对是否生效。
- **有但不 OK** → 库内部问题，日志会直接给出 `uuid mismatch` / `out of memory`。
- **OK 但无声** → 转 process 逻辑：看 `SET_CONFIG` 的 `format` 是否被支持
  （目前支持 `PCM_FLOAT(5)` / `PCM_16_BIT(1)` / `PCM_32_BIT(3)`，其它格式我们直接放行不处理）。

---

## 7. 提交

- `monopan_api.h`：版本与 flags 拆成三个宏，注释写明两套编码的差异与这台设备的实测值
- `monopan.cpp`：descriptor 用新宏；`create_effect` / `SET_CONFIG` 日志
- `build_monopan.ps1`：`-LibApi` / `-DescApi` 分别控制，默认 3.0 + 2.0
- 模块产物不进仓库（`dist/` 已忽略）
