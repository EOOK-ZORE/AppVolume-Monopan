# MonoPan 模块 1.1 · 32 位库 + overlay 时机修复

构建时间：2026-12-02（Asia/Shanghai）
任务单：`MonoPan-修复任务单.md`

## 产物

| 项 | 文件 | 大小 | SHA-256 |
| --- | --- | --- | --- |
| Magisk 模块 | `dist/MonoPanEffect-1.1.zip` | 229,389 | `F61DAFF5…B4CDD86` |
| 32 位库 | `dist/monopan/armeabi-v7a/libmonopan.so` | 292,480 | — |
| 64 位库 | `dist/monopan/arm64-v8a/libmonopan.so` | 445,344 | — |

APK 不需要重新构建：这次只改模块，`AppVolume-1.9.0-monopan.apk`（versionCode 14）照用。

模块内布局：

```
module.prop
customize.sh
post-fs-data.sh
system/vendor/lib/soundfx/libmonopan.so        ELF32 ARM      ← 新增
system/vendor/lib64/soundfx/libmonopan.so      ELF64 AArch64
```

---

## 一、问题 1：HAL 是 32 位

确认你说的没错，`android.hardware.audio.service` 是 32 位进程，只会去 `/vendor/lib/soundfx/`
找库，而 1.0 模块只放进了 `lib64`，于是：

```
E EffectsFactoryConfigLoader: Could not find library in effect directories: libmonopan.so
```

修法两件：

1. **构建脚本改成双 ABI**：`build_monopan.ps1` 里 `-Abis @('arm64-v8a','armeabi-v7a')`
   循环编译，32 位用 `armv7a-linux-androideabi33-clang++`。
2. **模块两份都放**：`system/vendor/lib/soundfx/` + `system/vendor/lib64/soundfx/`。

两份产物都核对过：

| 路径 | Class | Machine | 依赖 | 导出 |
| --- | --- | --- | --- | --- |
| `lib/soundfx` | ELF32 | ARM | liblog/libm/libdl/libc | `AELI` |
| `lib64/soundfx` | ELF64 | AArch64 | liblog/libm/libdl/libc | `AELI` |

两份都**静态链接 libc++**（`-static-libstdc++`），依赖里没有 `libc++_shared.so`——
`/vendor` 里没有这个库，动态链接会直接加载失败。

---

## 二、问题 2：bind mount 晚于 HAL 启动

你的判断对：`post-fs-data.sh` 里的 `mount --bind` 执行时，HAL 已经读完配置了，
所以「重启 HAL 才生效」。

### 改法：安装时生成，开机靠 overlay

不再在开机脚本里挂载，改成 **Magisk 安装阶段（`customize.sh`）从设备读原文件、生成好放进模块**：

```
装模块时：读 /vendor/etc/audio_effects.xml → 注入两行 → 写 module/system/vendor/etc/audio_effects.xml
开机时：  Magisk 先做 overlay（早于 HAL）→ HAL 直接读到带 monopan 的配置
```

这样就绕开了时机问题，也**不需要你手动导出原文件**——安装那一刻设备是运行着的，
`customize.sh` 直接读 `/vendor` 就行。

注入逻辑和 1.0 一样：先 `sed 's/></>\n</g'` 展开成每标签一行（原文件单行也能插对位置），
再在 `<libraries>` / `<effects>` 后各插一行，`chmod 644`。SELinux 上下文交给 Magisk overlay 继承。

`post-fs-data.sh` 保留但**只写诊断日志**（`/dev/kmsg`），不再做任何挂载：

```
MonoPan: 32 位库已就位 (/vendor/lib/soundfx)
MonoPan: 64 位库已就位 (/vendor/lib64/soundfx)
MonoPan: overlay 生效：audio_effects.xml 里已有 monopan
```

开机后一条命令就能判断是「库没放对」还是「配置没进去」。

---

## 三、装机与验证

1. Magisk 里**先卸掉 1.0 的 MonoPanEffect**（避免两个版本并存），再装 `MonoPanEffect-1.1.zip`
2. **重启**（回到你说的「不要手动重启 HAL」的前提）
3. 不碰 HAL，直接验：

```sh
su -c 'dumpsys media.audio_flinger | grep -A6 -i monop'
```

期望看到：

```
 Library monopan
  path: libmonopan.so
  MonoPan / EOOK-ZORE
    UUID: 9a1b2c3d-1234-5678-9abc-def011223344
```

4. 开机日志（判断 overlay 是否生效）：

```sh
su -c 'cat /dev/kmsg | grep MonoPan'
```

5. 打开 App 首页「详情 → 合并声道自检 → 运行自检」，结论行应为
   「MonoPan 已注册，合并声道可用」，且 `setParameter(0=mono, 1) => 0 SUCCESS`
6. 听感四条：开合并两耳同内容 / 拉到最左只左耳 / 最右只右耳 / 两个 App 互不影响

---

## 四、如果还不生效

按日志分两种情况：

| `/dev/kmsg` 里看到 | 含义 | 下一步 |
| --- | --- | --- |
| `缺 32 位库` / `缺 64 位库` | 文件没进 `/vendor` | 检查 zip 结构、Magisk 是否真的装了 1.1 |
| `overlay 未生效：…没有 monopan` | 配置没覆盖上 | 手动把生成好的 `audio_effects.xml` 放进模块 `system/vendor/etc/` 再装一次 |
| 两者都正常但 dumpsys 没 MonoPan | HAL 启动更早（少数 ROM） | 退回 bind mount + `stop vendor.audio-hal; start vendor.audio-hal`（你任务单里的备选方案） |
| `Could not find library` 消失但仍报 `cannot create` | 库加载了、创建失败 | `logcat \| grep MonoPanEffect` 看 `create session=` 与 errno |

---

## 五、回滚

Magisk 里关掉/卸载模块 → 重启。overlay 自动消失，不写真实分区。

---

## 六、提交

- `app/src/main/cpp/build_monopan.ps1`：改为双 ABI 循环编译（UTF-8 BOM，PowerShell 5.1 可直接跑）
- 模块构建产物不进仓库（`dist/` 已在 `.gitignore`）
- App 代码与版本未变（仍是 1.9.0 / versionCode 14）
