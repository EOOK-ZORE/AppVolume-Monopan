# AppVolume 1.9.4 + MonoPan 2.5：把声道位置还给 DP

> 这个回归是我的设计错误：上一版让 MonoPan 一并接管「合并 + 声道位置」，
> 而它在本机没真正出声时，DP 已被释放——**新功能把旧功能当了抵押**。

## 产物

| 文件 | 说明 |
| --- | --- |
| `dist/AppVolume-1.9.4-panrestore.apk` | versionCode 18 / 1.9.4，声道位置立即恢复 |
| `dist/MonoPanEffect-2.5.zip` | 库：新增 `process` 首次调用日志 |

---

## 1. 回归是怎么发生的

1.9.0~1.9.3 的逻辑：

```kotlin
if (useMonoPan) {
    handle.releaseChannelStage()        // ← 把 DP 释放了
    val ok = applyMonoPan(...)          // 让 MonoPan 做合并 + 左右增益
    if (!ok) applyBalance(...)          // 失败才回退 DP
}
```

问题在于 **`applyMonoPan` 返回 true 只代表「参数写进去了」，不代表「声音真的变了」**。
这台机器的 MonoPan 虽然注册成功、实例 Enabled，但 `process` 是否被调用、输出是否正确，
App 完全无法感知。于是：

- 参数写入成功 → App 认为接管成功 → DP 已被释放
- 但 MonoPan 实际没出声/输出不对 → **声道位置彻底消失**

这就是你看到的「连之前的声道转移都没了」。

---

## 2. 修复：职责重新分开

| 功能 | 由谁实现 | 依据 |
| --- | --- | --- |
| 合并声道 `(L+R)/2` | MonoPan | DP 做不到跨声道混合 |
| 声道位置（左右增益） | **DynamicsProcessing** | 本机已验证可靠（variant 0 修好之后） |
| 主音量 | LoudnessEnhancer | 一直可靠 |

新的调用顺序：

```kotlin
val monoOk = applyMonoPan(...)   // 只在 mono=1 时挂，左右增益恒 0dB
val balanceOk = applyBalance(...) // 声道位置始终由 DP 负责
```

MonoPan 的左右增益**永远传 0dB**（不衰减、不移动），把这路信号原样交给后面的 DP。
链路顺序（MonoPan 是 `insert first`）天然正确：先合并，再调左右。

**效果**：

- 不开合并 → MonoPan 完全不挂 → 和旧版行为**完全一致**，声道位置照旧
- 开合并 → MonoPan 做合并，DP 做位置 → 两个功能都在
- MonoPan 再次失效 → **只有合并无效，声道位置不受影响**

---

## 3. 文案也不再误导

旧文案：

```
已对 0 个会话下发音量，MonoPan 已接管合并声道与声道位置
```

音量满格时 `LoudnessEnhancer` 本来就不挂，`volumeApplied` 自然是 0，但这句会让人以为
「一个会话都没生效」。1.9.4 改成按实际动作逐项报告：

```
声道位置 1 个会话 已生效
合并声道 1 个会话，声道位置 1 个会话 已生效
配置已保存，等待下一次同步（当前监听 1 个会话）
```

---

## 4. 库新增：`process` 首次调用日志

这是「效果到底有没有进处理链」的唯一直接证据：

```
MonoPan: process 首次调用: frames=1920 channels=2 format=0x5 enabled=1 mono=1 \
         leftMb=0 rightMb=0 access=2 inPlace=1
```

| 字段 | 含义 |
| --- | --- |
| `format=0x5` | `PCM_FLOAT`，说明 `SET_CONFIG` 到达了库 |
| `enabled=1` | `EFFECT_CMD_ENABLE` 到达了库 |
| `mono=1` | 参数写入生效 |
| `access=2` | `ACCUMULATE` 模式（insert effect 在 in-place 时会叠加，需要留意） |
| `inPlace=1` | 输入输出是同一块 buffer |

**如果这条日志完全不出现**，就说明 `process` 从未被调用——那 dumpsys 里的 `Enabled y`
只是 AudioFlinger 的记录，效果并没有进实际处理链。

---

## 5. 验证

1. Magisk 用 `MonoPanEffect-2.5.zip` 覆盖 2.4，重启
2. 覆盖安装 `AppVolume-1.9.4-panrestore.apk`（versionCode 18）
3. **先只调声道位置（不要开合并）** → 应恢复之前的偏左/偏右行为
4. 再打开合并开关
5. 取证：

```sh
su -c 'cat /dev/kmsg | grep -i "MonoPan:" | tail -40'
su -c 'logcat -d | grep -iE "setParameter|MonoPan 写" | tail -30'
```

期望：

- `SET_PARAM: ... param=0 value=1` + `SET_PARAM: OK`（参数通了）
- **`process 首次调用:` 出现**（链路通了）

如果第 5 步只有 `SET_PARAM` 没有 `process`，说明库的参数收得到、但效果没进处理链，
那是 AudioFlinger/HAL 层面的问题，下一步我会往那个方向查。

---

## 6. 提交

- `SessionEffectEngine.kt`：MonoPan 只做合并（左右增益恒 0）、DP 始终负责声道位置；
  删除 `releaseChannelStage()`（不再需要摘除 DP）
- `SessionVolumeEngine.kt`：按实际动作逐项报告，不再写死「已对 N 个会话下发音量」
- `monopan.cpp`：`process` 首次调用日志（格式/通道/enabled/mono/access/inPlace）
- 版本：17/1.9.3 → **18/1.9.4**；模块 2.4 → **2.5**
