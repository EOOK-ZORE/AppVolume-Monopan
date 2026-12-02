# AppVolume 1.9.2：setParameter 改为「运行时枚举重载」自动适配

> `-997`（反射拿不到方法）确认了：命令压根没发出去。但**根因不是「AOSP 里只有三参数签名」**——
> 那个签名在 AOSP 里并不存在。真实情况是这台 ROM 暴露的方法集和 AOSP 不同，所以我不再猜签名，
> 改成运行时枚举、按实际可用自动适配。

## 产物

| 文件 | 说明 |
| --- | --- |
| `dist/AppVolume-1.9.2-overload.apk` | versionCode 16 / 1.9.2，**只换了 APK** |
| `dist/MonoPanEffect-2.3.zip` | 库不用重出，2.3 继续用 |

---

## 1. 先做一次事实核查

你说「AOSP 里公开的只有 `setParameter(int psize, byte[] param, byte[] value)`」，我拉了
`android13-release` 分支的源码逐行核对：

```java
696: public int setParameter(byte[] param, byte[] value)
709: public int setParameter(int param, int value) throws IllegalStateException
723: public int setParameter(int param, short value)
738: public int setParameter(int param, byte[] value)
752: public int setParameter(int[] param, int[] value)
778: public int setParameter(int[] param, short[] value)
805: public int setParameter(int[] param, byte[] value)
```

来源：`frameworks/base/media/java/android/media/audiofx/AudioEffect.java`（android13-release）。

两点：

- **`setParameter(int, int)` 在 Android 13 确实存在**（第 709 行，API 9 起就是公开 API）
- **三参数 `(int psize, byte[] param, byte[] value)` 这个签名在 AOSP 里不存在**

所以「App 该改调三参数版本」这条路走不通。

但**设备上 `getMethod("setParameter", int, int)` 拿不到方法**也是事实（`-997` 不会说谎）。
这说明这台联想 ROM 暴露的方法集和 AOSP 不同——可能是 hidden API 名单、ROM 裁剪或定制。
具体是哪一种，1.9.2 的自检会直接把**设备上真实的重载列表**打出来。

---

## 2. 顺便澄清一个坑：不能「直接用公开 API」

你建议的写法

```kotlin
effect.setParameter(4, param, value)   // 直接调用
```

**编译不过**。我们之前 `javap` 过 compileSdk 36 的 `android.jar`：

```
public class android.media.audiofx.AudioEffect {
  public android.media.audiofx.AudioEffect$Descriptor getDescriptor();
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

SDK 36 把所有 `setParameter` 从公开 stub 里删了，所以**编译期只能用反射**。
这也解释了为什么这个项目从第一天起就是反射调用。

---

## 3. 新实现：枚举 + 自动分派

`SessionEffectEngine` 里不再硬编码签名，改成：

```kotlin
private val paramInvoker: ParamInvoker? by lazy {
    val methods = AudioEffect::class.java.methods.filter { it.name == "setParameter" }
    logMono("可用 setParameter 重载: " + methods.joinToString { "(${it.parameterTypes...})" })
    // 按优先级挑第一个能用的
    (int,int) → (int,byte[]) → (byte[],byte[]) → (int,byte[],byte[]) → (int,short)
}
```

调用时按选中的形态分派：

| 形态 | 传参 |
| --- | --- |
| `(int,int)` | `(param, value)` |
| `(int,short)` | `(param, value.toShort())` |
| `(int,byte[])` | `(param, 4字节小端 value)` |
| `(byte[],byte[])` | `(4字节 param, 4字节 value)` |
| `(int,byte[],byte[])` | `(4, 4字节 param, 4字节 value)` |

**三参数那种形态也兜住了**（psize 固定 4）。所以不管你看到的签名是哪种，只要它存在就能用。

日志里会记一行 `可用 setParameter 重载: (int,int)` 或 `(int,byte[],byte[])`——
下一次就能确定这台 ROM 到底给了什么。

---

## 4. 自检新增「实际重载列表」

首页「详情 → 合并声道自检 → 运行自检」的输出末尾，现在多一段：

```
===== AudioEffect.setParameter 实际重载 =====
(int,int); (int,short); (int,byte[]); (byte[],byte[]); (int[],int[])...
```

**这段是本轮最重要的诊断信息**：

- 如果列表里有 `(int,int)`，但 App 仍报 -997 → 说明是 hidden API 拦截（反射拿到方法但调用被拦）
- 如果列表里没有 `(int,int)`，只有别的形态 → 说明 ROM 裁剪，但我们已能自动适配
- 如果列表为空 → 这个 ROM 禁止反射，需要换方案（AIDL/直接构造 effect_param_t 走 native）

---

## 5. 验证

1. 装 `AppVolume-1.9.2-overload.apk`（versionCode 16 > 15，直接覆盖）
2. 打开「合并声道」开关
3. 跑一次自检，看输出末尾的「实际重载」段
4. 两条日志：

```sh
su -c 'logcat -d | grep -iE "setParameter|MonoPan 写" | tail -30'
su -c 'cat /dev/kmsg | grep -i "MonoPan:" | tail -30'
```

期望：App 不再报「反射拿不到 setParameter 方法」，而是出现 `setParameter(0,1) kind=N => ...` 或直接成功。
库侧 kmsg 应出现 `SET_PARAM: cmdSize=20 psize=4 vsize=4 param=0 value=1`。

---

## 6. 如果自检显示重载列表里有 `(int,int)` 却仍失败

那就不是签名问题，而是 **hidden API 拦截**（Android 会允许 `getMethod` 返回但调用时抛异常）。
届时日志里的异常类名会是 `NoSuchMethodError` 而不是 `NoSuchMethodException`，两者要分开看。

真遇到这种情况，退路是：
- 用 `setParameter(byte[], byte[])` 形态（如果它在允许列表里）
- 或走 AIDL/`IAudioFlinger` 直接下发 `EFFECT_CMD_SET_PARAM`（绕开 Java 层）

但这属于下一步的事，先看这次的日志。

---

## 7. 提交

- `SessionEffectEngine.kt`：`paramInvoker` 枚举 + 5 种形态分派；删除硬编码的 `setParameterMethod`；
  downmix 回退路径也复用同一套写入
- `EffectDiagnostics.kt`：新增 `describeSetParameterOverloads()`，自检输出末尾展示真实重载；
  探测写入同样改为枚举适配
- 版本：15/1.9.1 → **16/1.9.2**
