# MonoPan 2.3 + AppVolume 1.9.1：把 setParameter 的 -1 拆开看

> 这一轮的核心不是「猜一个修法」，而是**先把 -1 的真实来源逼出来**。
> 关键发现：库的日志不是没编进去，是这台 ROM 把 HAL 进程的 I 级日志过滤了。

## 产物

| 文件 | 用途 |
| --- | --- |
| `dist/MonoPanEffect-2.3.zip` | 库：日志改 E 级 + 写 `/dev/kmsg`，`SET_PARAM` 打全参数 |
| `dist/AppVolume-1.9.1-paramlog.apk` | App：区分 -1 的三种来源，加 `byte[]` 重载兜底 |

**两个都要刷**（这次 APK 确实需要更新，原因见第 3 节）。

---

## 1. 为什么库的日志一条都没有

先排除了「没编进去」：反汇编 `libmonopan.so` 确认

```
UND  __android_log_print          ← 动态符号表里有引用
0xa7b4  bl 0x271a0                ← monoPanCreate 里确实有 PLT 调用
MonoPanEffect -> 偏移 26572       ← 字符串在 .rodata
```

所以是**运行时被过滤**。这台联想 ROM 上，`/vendor/bin/hw/android.hardware.audio.service`
（HAL 进程）打的 I 级日志在 `logcat -d` 里不可见——你们看到的只有 `EffectsFactory:`
那几条 I 级日志，因为它们来自另一个 tag/进程路径。

改法：`logLine()` 双通道输出

```cpp
__android_log_print(ANDROID_LOG_ERROR, "MonoPanEffect", "%s", buf);   // 改 E 级
int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);                     // 同时写内核日志
```

E 级比 I 级更难被过滤；`/dev/kmsg` 是第二条完全独立的通路，用
`su -c 'cat /dev/kmsg | grep MonoPan'` 一定能看到。

**注意**：只在 `create_effect` / `SET_CONFIG` / `SET_PARAM` / 未处理命令这几处写，
`process()` 里一条都没有，不会拖慢音频线程。

---

## 2. `-1` 的三种来源（任务单任务 1、3）

App 原来的实现

```kotlin
runCatching { method.invoke(effect, param, value) as? Int }
    .getOrElse { AudioEffect.ERROR }   // ← 所有异常都变成 -1
```

**这就是任务单 Bug 3 批评过的老毛病又犯了一次**：把「反射拿不到方法」「调用抛异常」「HAL 真返回 -1」
全压成同一个 -1，等于没法诊断。

1.9.1 拆成三种哨兵：

```kotlin
RET_NO_METHOD = -997   // getMethod 失败
RET_THREW     = -998   // invoke 抛异常（含 IllegalStateException）
RET_BAD_RETURN= -999   // 返回非 int
其它          = HAL/框架返回的原值（-1、-22、-38…）
```

并且加了**双重重载兜底**：先试 `setParameter(int, int)`，失败再用
`setParameter(byte[], byte[])` 自己拼 4+4 字节。两条最终都走 HAL 的 `EFFECT_CMD_SET_PARAM`，
但如果设备上有一条被裁掉或行为异常，另一条能救场——成功时会写日志说明是哪条救的。

失败文案也重写成人话：

```
会话 57：MonoPan 写合并参数失败（反射拿不到 setParameter 方法）
会话 57：MonoPan 写合并参数失败（HAL 返回 -1 ERROR(通用失败)）
```

---

## 3. hal-diag 里的另一条线索：每秒 `FAILED_TRANSACTION`

`hal-diag.txt` 的 logcat 段有个很规律的组合：

```
12-02 10:48:44.345  1177  2306 E EffectsFactoryHalHidl: ... dumpEffects: Status(EX_TRANSACTION_FAILED): 'FAILED_TRANSACTION: ' (from rpc)
12-02 10:48:44.364  1003  2979 I EffectsFactory: EffectCreate() create_effect
12-02 10:48:45.896  1177 16381 E EffectsFactoryHalHidl: ... FAILED_TRANSACTION
12-02 10:48:45.910  1003  2979 I EffectsFactory: EffectCreate() create_effect
（每秒一组，43 秒没停）
```

两点值得注意：

1. **effects HAL 的 binder 事务在反复失败**。如果 `command` 走这条路失败，
   App 拿到的就是 -1，而库根本收不到 `SET_PARAM`。
2. **`create_effect` 每秒都在发生**，说明有东西在不停重建 effect——正常的 App 会缓存
   `AudioEffect` 句柄，不该每秒 create。

这两种可能都会让「库的日志」和「HAL 的返回」对不上。2.3 的 kmsg 日志能直接区分：

| kmsg 里看到 | 含义 |
| --- | --- |
| `create_effect: session=57` 反复出现 | 确实在反复创建（缓存失效或上层重建） |
| 有 `create_effect` 但**没有** `SET_PARAM` | `SET_PARAM` 没到达库 → 卡在 AudioFlinger/HAL 事务 |
| 有 `SET_PARAM: cmdSize=… psize=… vsize=…` | 参数到了库，看 psize/vsize 是否正确（应为 4/4） |
| `SET_PARAM: 未知 param=N` | App 与库的索引不一致（App 用 0/1/2） |
| `SET_PARAM: OK` 但 App 仍报 -1 | 问题在 HAL 的返回路径，不在库 |

---

## 4. 装机与取证步骤

1. Magisk 里用 `MonoPanEffect-2.3.zip` 覆盖 2.2，重启
2. 覆盖安装 `AppVolume-1.9.1-paramlog.apk`（versionCode 15 > 14）
3. 打开「合并声道」开关，等 5 秒
4. 两条命令取证：

```sh
# 库侧（最重要的，之前完全看不到的那条路）
su -c 'cat /dev/kmsg | grep -i "MonoPan:" | tail -50'

# App 侧
su -c 'logcat -d | grep -iE "MonoPanEffect|setParameter" | tail -50'
```

5. 把这两段发我，同时看 App 底部提示现在是哪种文案

---

## 5. 拿到日志后的分支

| 现象 | 结论 | 下一步 |
| --- | --- | --- |
| kmsg 有 `SET_PARAM: OK`，App 仍 -1 | HAL 返回路径问题 | 查 `EffectHalHidl::command` 的 HIDL 事务（`FAILED_TRANSACTION` 那条） |
| kmsg 有 `SET_PARAM` 但 psize/vsize 不是 4/4 | effect_param_t 布局不一致 | 按实际值调整解析 |
| kmsg 完全没 `SET_PARAM` | 命令没到库 | 说明 `ENABLE` 能过但 `SET_PARAM` 被拦，需要看 HAL 的 `Effect::command` |
| kmsg 连 `create_effect` 都没有 | 库没被调用（但 dumpsys 有实例） | 说明实例来自 HAL 缓存，重新完整刷一次 |
| App 提示「反射拿不到 setParameter 方法」 | 反射路径问题 | 用 `byte[]` 重载（已自动兜底），若也失败则改用 AIDL 方式 |
| App 提示「调用抛异常」 | effect 句柄失效 | 日志会带异常类名，据此定位 |

---

## 6. 关于「会不会又不行」

这一轮我没有改 `SET_PARAM` 的处理逻辑——因为从 AOSP 源码看，它的解析（`psize`/`vsize`/`valueOffset`）
是标准的，在库返回 0 的前提下不该被拒。真正不确定的是**命令有没有到库**、**HAL 返回了什么**。

所以这一轮的目标就是**把这两件不确定的事变成确定的日志**，而不是再猜一个参数改法。
拿到 kmsg 输出后，下一步就能一次到位。

---

## 7. 提交

- `monopan.cpp`：`logLine()` 双通道（E 级 + `/dev/kmsg`）；`SET_PARAM` 打 cmdSize/psize/vsize/param/value；
  未处理命令也留痕；`process()` 保持零日志
- `SessionEffectEngine.kt`：写参数结果三分（-997/-998/-999 vs HAL 原值），`int` 失败自动退 `byte[]` 重载
- 版本：14/1.9.0 → **15/1.9.1**
