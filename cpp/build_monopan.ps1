# 编译 MonoPan 自定义 AudioEffect 库（32/64 位各一份）。
#
# 用法（在任意目录执行）：
#   powershell -ExecutionPolicy Bypass -File build_monopan.ps1
#
# 产物：
#   <repo>/dist/build/arm64-v8a/libmonopan.so
#   <repo>/dist/build/armeabi-v7a/libmonopan.so
#
# 为什么要两份：这台机器的 `android.hardware.audio.service`（audio HAL）是 **32 位**进程，
# 只搜索 `/vendor/lib/soundfx/`；设备若跑 64 位 HAL 才用 `/vendor/lib64/soundfx/`。
# 少编哪一份，EffectsFactoryConfigLoader 都会报 `Could not find library ... libmonopan.so`。
#
# 这两个 .so 不进 APK，而是随 Magisk 模块安装。
#
# 这台联想 Y700 的 HAL 对两个版本字段要求不同，所以分开控制：
#   -LibApi  3 → AELI.version = 3.0（库级校验，实测要 3.0）
#   -DescApi 2 → descriptor.apiVersion = 2.0（effect 级校验，实测要 2.0）
# flags 固定为 0x8（HIDL 编码的 INSERT|INSERT_FIRST，见 monopan_api.h）。
param(
    [string]$Ndk = 'F:\Android\sdk\ndk\27.0.12077973',
    [string]$Api = '33',
    [string[]]$Abis = @('arm64-v8a', 'armeabi-v7a'),
    [ValidateSet('2', '3')]
    [string]$LibApi = '3',
    [ValidateSet('2', '3')]
    [string]$DescApi = '2',
    [switch]$DebugLog
)

$ErrorActionPreference = 'Stop'

$here = $PSScriptRoot
$root = Resolve-Path (Join-Path $here '..')
$llvmBin = Join-Path $Ndk 'toolchains\llvm\prebuilt\windows-x86_64\bin'

$libVer = if ($LibApi -eq '3') { '0x00030000u' } else { '0x00020000u' }
$descVer = if ($DescApi -eq '3') { '0x00030000u' } else { '0x00020000u' }
$defines = @(
    "-DMONOPAN_LIB_API_VERSION=$libVer",
    "-DMONOPAN_DESC_API_VERSION=$descVer"
)
if ($DebugLog) {
    $defines += '-DMONOPAN_DEBUG'
}

foreach ($abi in $Abis) {
    $prefix = switch ($abi) {
        'arm64-v8a' { "aarch64-linux-android$Api" }
        'armeabi-v7a' { "armv7a-linux-androideabi$Api" }
        default { throw "不支持的 ABI：$abi" }
    }
    $clang = Join-Path $llvmBin "$prefix-clang++.cmd"
    if (-not (Test-Path $clang)) {
        throw "找不到 NDK clang++：$clang`n请先安装 NDK（sdkmanager 'ndk;27.0.12077973'）"
    }

    $out = Join-Path $root "dist\build\$abi"
    New-Item -ItemType Directory -Force -Path $out | Out-Null
    $so = Join-Path $out 'libmonopan.so'

    # -static-libstdc++：设备 /vendor 里没有 libc++_shared.so，动态链接会直接加载失败
    $args = @(
        '-shared', '-fPIC', '-O2', '-Wall', '-Wextra', '-Wno-unused-parameter',
        '-static-libstdc++',
        $defines
        '-o', $so,
        (Join-Path $here 'monopan.cpp'),
        "-I$here",
        '-llog',
        '-Wl,-soname,libmonopan.so',
        '-Wl,--exclude-libs,ALL'
    )

    & $clang @args
    if ($LASTEXITCODE -ne 0) { throw "$abi 编译失败（exit $LASTEXITCODE）" }
    $mode = if ($DebugLog) { 'debug' } else { 'release' }
    Write-Host "产物: $so ($((Get-Item $so).Length) 字节, $mode, AELI=$LibApi.x, desc=$DescApi.x, flags=0x8)"

    # 核对架构与依赖，避免又混进 libc++_shared 或编错位数
    $readelf = Join-Path $llvmBin 'llvm-readelf.exe'
    if (Test-Path $readelf) {
        & $readelf -h $so | Select-String -Pattern 'Class:|Machine:'
        & $readelf -d $so | Select-String 'NEEDED'
        & (Join-Path $llvmBin 'llvm-nm.exe') -D --defined-only $so | Select-String 'AELI'
    }
}
