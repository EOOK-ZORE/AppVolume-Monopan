# AppVolume 1.9.3 + MonoPan 2.4：适配本机唯一的 `setParameter(int[], short[])`

> 你贴的自检输出是决定性的：这台 ROM **只暴露了一个** `setParameter` 重载
> —— `(int[], short[])`，标准形态 `(int,int)` 根本不存在。我上一版枚举确实漏了它（承认）。

## 产物

| 文件 | 说明 |
| --- | --- |
| `dist/AppVolume-1.9.3-shortparam.apk` | versionCode 17 / 1.9.3 |
| `dist/MonoPanEffect-2.4.zip` | 库同步改：`SET_PARAM` 接受 2 字节 value |

**两个都要刷**，原因见第 2 节。

---

## 1. 漏掉的那个重载

1.9.2 的枚举列表：

```
(int,int) → (int,short) → (int,byte[]) → (byte[],byte[]) → (int,byte[],byte[])
```

唯独没有 `(int[], short[])`（`IntArray` + `ShortArray`）。而这是 `AudioEffect.java`
第 778 行那个 vendor 扩展形态——AOSP 里有，但平时没人用，我就漏了。

更关键的是：**这台 ROM 把其他 7 个全裁掉了，只留这一个**。所以枚举完一个都没匹配上，
直接落到 `-997`。你的判断完全正确。

1.9.3 改成「**保留全部候选、逐个尝试**」，而不是「选一个」：

```kotlin
(int,int) → (int,short) → (int,byte[]) → (byte[],byte[]) → (int,byte[],byte[]) → (int[],short[])
```

每个候选都试一次，第一个返回 0 的算成功，日志会写明是哪个形态成功的：

```
setParameter(0,1) 由 kind=5 写入成功
```

这样不管 ROM 剩下哪一个，都能命中，不用再猜。

---

## 2. 连带问题：这个重载传下去 `vsize` 只有 2 字节

这是它和标准形态的**本质区别**，只改 App 还不够。

`setParameter(int[], short[])` 在 AOSP 里的实现是：

```java
byte[] p = intToByteArray(param);     // int[]  → 4 * N 字节
byte[] v = shortToByteArray(value);   // short[] → 2 * N 字节
return setParameter(p, v);
```

所以传 `intArrayOf(0)` + `shortArrayOf(1)` 时，最终到达库的 `effect_param_t` 是：

```
psize = 4   (一个 int)
vsize = 2   (一个 short)   ← 不是 4！
```

而库原来的校验是：

```cpp
if (p->psize < sizeof(int32_t) || p->vsize < sizeof(int32_t)) return -EINVAL;
```

`vsize=2 < 4` → **直接拒掉**。也就是说：即使 App 现在能调通方法，库也会返回 `-EINVAL`，
最后还是失败。

2.4 改成按实际 `vsize` 读：

```cpp
int32_t value;
if (p->vsize >= sizeof(int32_t)) {
    value = *(const int32_t *)(p->data + valueOffset(p->psize));   // int 重载
} else {
    value = *(const int16_t *)(p->data + valueOffset(p->psize));   // short 重载
}
```

`short` 的 `-32768..32767` 范围足够覆盖我们的所有参数（mono 是 0/1，增益 mB 是 `-6000..0`），
所以没有精度损失。

日志里会同时打 `vsize`，一眼能看出走的是哪条：

```
SET_PARAM: cmdSize=18 psize=4 vsize=2 param=0 value=1 (vsize=2)
```

（`cmdSize` 是 `12 + 4 + 2 = 18`，与 `vsize=2` 自洽。）

---

## 3. 装机与验证

1. Magisk 用 `MonoPanEffect-2.4.zip` 覆盖 2.3，重启
2. 覆盖安装 `AppVolume-1.9.3-shortparam.apk`（versionCode 17 > 16）
3. 打开「合并声道」开关，等 5 秒
4. 取证：

```sh
su -c 'cat /dev/kmsg | grep -i "MonoPan:" | tail -40'
su -c 'logcat -d | grep -iE "setParameter|MonoPan 写" | tail -40'
```

**成功的样子**：

```
# App 侧
setParameter(0,1) 由 kind=5 写入成功
setParameter(1,0) 由 kind=5 写入成功
setParameter(2,-6000) 由 kind=5 写入成功

# 库侧（kmsg）
MonoPan: SET_PARAM: cmdSize=18 psize=4 vsize=2 param=0 value=1 (vsize=2)
MonoPan: SET_PARAM: OK
```

5. 听感：开合并后两耳内容相同；声道位置拉到最左只有左耳。

---

## 4. 如果这次还有问题

| 现象 | 含义 | 下一步 |
| --- | --- | --- |
| App 报 `kind=5 => -997` | 方法调用抛异常（不是找不到） | 看日志里的异常类名，可能是 hidden API 拦在调用层 |
| kmsg 有 `SET_PARAM` 但 `param`/`value` 数值不对 | 数组封装语义与预期不同 | 按日志里的实际值调整（比如 `intArrayOf` 需要两个元素） |
| kmsg 完全没 `SET_PARAM` | 命令还是没到库 | 回到 `FAILED_TRANSACTION` 那条线，查 HIDL 事务 |
| kmsg 有 `SET_PARAM: OK`，但没声音变化 | 参数已到库，问题在 process | 看 `SET_CONFIG` 的 format/channels，以及 mono 是否真的置 1 |

---

## 5. 补充说明

你给的完整自检输出里，我注意到一个以前没注意的细节：

```
· MonoPan MonoPan / DSH / AppVolume
    api=读不到 flags=读不到
```

所有条目的 `api` 和 `flags` 都是「读不到」——因为 SDK 36 的 `Descriptor` 类删了这两个字段
（只剩 name/implementor/connectMode/type/uuid），我写的反射兜底在 `methods` 层面也拿不到。
这不影响功能，但自检里这两个字段的信息量为零，下一版可以顺手去掉或者从 `dumpsys` 取。

---

## 6. 提交

- `SessionEffectEngine.kt`：`paramInvokers` 列表化 + 逐个尝试；新增 `KIND_INT_ARRAY_SHORT_ARRAY`
- `EffectDiagnostics.kt`：探测同样支持 `(int[], short[])`
- `monopan.cpp`：`SET_PARAM` 按 `vsize` 读 int32 或 int16
- 版本：16/1.9.2 → **17/1.9.3**；模块 2.3 → **2.4**
