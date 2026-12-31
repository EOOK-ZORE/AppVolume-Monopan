# 默认构建两套 Android AudioEffect 库，校验后生成可刷入的 Magisk ZIP。
# 在仓库根目录运行 powershell -ExecutionPolicy Bypass -File cpp/build_monopan.ps1
# 单 ABI 调试示例：.\cpp\build_monopan.ps1 -Abis armeabi-v7a -DebugLog -NoPackage
# Lenovo TB-9707F 的 32 位 HAL 要求库 API 3.0、描述符 API 2.0，默认 flags 为 0x8。
param(
    [string]$Ndk = 'F:\Android\sdk\ndk\27.0.12077973',
    [string]$Api = '33',
    [ValidateSet('arm64-v8a', 'armeabi-v7a')]
    [string[]]$Abis = @('arm64-v8a', 'armeabi-v7a'),
    [ValidateSet('2', '3')]
    [string]$LibApi = '3',
    [ValidateSet('2', '3')]
    [string]$DescApi = '2',
    [switch]$DebugLog,
    [switch]$NoPackage
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$module = Join-Path $root 'module'
$dist = Join-Path $root 'dist'
$build = Join-Path $dist 'build'
$llvmBin = Join-Path $Ndk 'toolchains\llvm\prebuilt\windows-x86_64\bin'
$readelf = Join-Path $llvmBin 'llvm-readelf.exe'
$versions = @(Get-Content -LiteralPath (Join-Path $module 'module.prop') -Encoding UTF8 |
    Where-Object { $_ -cmatch '^version=' })
if ($versions.Count -ne 1 -or $versions[0] -cnotmatch '^version=(\d+\.\d+\.\d+)$') {
    throw 'module.prop 需要唯一的 version=x.y.z'
}
$version = $Matches[1]
if (-not (Test-Path -LiteralPath $readelf -PathType Leaf)) {
    throw "缺少 ELF 校验工具：$readelf"
}

function Assert-MonoPanLibrary {
    param([string]$Path, [string]$Abi)
    $class = if ($Abi -eq 'arm64-v8a') { 'ELF64' } else { 'ELF32' }
    $machine = if ($Abi -eq 'arm64-v8a') { 'AArch64' } else { 'ARM' }
    $report = & $readelf --wide --file-header --dynamic --dyn-syms $Path
    if ($LASTEXITCODE -ne 0) { throw "无法读取 ELF：$Path" }
    if (-not ($report -match "^\s*Class:\s+$class\s*$") -or
        -not ($report -match "^\s*Machine:\s+$machine\s*$") -or
        -not ($report -match '^\s*Type:\s+DYN\b')) {
        throw "期望 $class / $machine 动态库：$Path"
    }
    # 只认动态符号表中已定义、外部可见的同名对象，不能把 UND 当成导出。
    if (-not ($report -cmatch '\sOBJECT\s+GLOBAL\s+DEFAULT\s+\d+\s+AELI\s*$')) {
        throw "缺少 AELI 导出：$Path"
    }
    if ($report -match '\(NEEDED\).*libc\+\+_shared\.so') {
        throw "禁止依赖 libc++_shared.so：$Path"
    }
}

$defines = @(
    "-DMONOPAN_LIB_API_VERSION=0x000${LibApi}0000u"
    "-DMONOPAN_DESC_API_VERSION=0x000${DescApi}0000u"
)
if ($DebugLog) { $defines += '-DMONOPAN_DEBUG' }
$built = @{}
foreach ($abi in $Abis) {
    $prefix = switch ($abi) {
        'arm64-v8a' { "aarch64-linux-android$Api" }
        'armeabi-v7a' { "armv7a-linux-androideabi$Api" }
    }
    $clang = Join-Path $llvmBin "$prefix-clang++.cmd"
    if (-not (Test-Path -LiteralPath $clang -PathType Leaf)) {
        throw "找不到 NDK clang++：$clang"
    }
    $out = Join-Path $build $abi
    New-Item -ItemType Directory -Force -Path $out | Out-Null
    $so = Join-Path $out 'libmonopan.so'
    $compilerArgs = @(
        '-std=c++17', '-shared', '-fPIC', '-O2', '-Wall', '-Wextra', '-Wno-unused-parameter'
        '-static-libstdc++'
        $defines
        '-o', $so, (Join-Path $PSScriptRoot 'monopan.cpp'), "-I$PSScriptRoot"
        '-llog', '-Wl,-soname,libmonopan.so', '-Wl,--exclude-libs,ALL'
    )
    & $clang @compilerArgs
    if ($LASTEXITCODE -ne 0) { throw "$abi 编译失败（exit $LASTEXITCODE）" }
    Assert-MonoPanLibrary -Path $so -Abi $abi
    $built[$abi] = $so
    $mode = if ($DebugLog) { 'debug' } else { 'release' }
    Write-Host "已校验 $so ($((Get-Item -LiteralPath $so).Length) 字节, $mode, AELI=$LibApi.x, desc=$DescApi.x, flags=0x8)"
}

if ($NoPackage) { return }
if ($built.Count -ne 2) {
    Write-Warning '本次未同时构建两套 ABI，跳过打包，不使用以往的产物。'
    return
}

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$temp = Join-Path $build ([IO.Path]::GetRandomFileName())
$stage = Join-Path $temp 'module'
$archive = Join-Path $temp 'module.zip'
$destination = Join-Path $dist "MonoPanEffect-$version.zip"
New-Item -ItemType Directory -Path $temp | Out-Null
try {
    Copy-Item -LiteralPath $module -Destination $stage -Recurse
    $required = @(
        'META-INF/com/google/android/update-binary'
        'META-INF/com/google/android/updater-script'
        'module.prop'
        'customize.sh'
        'post-fs-data.sh'
        'system/vendor/etc/audio_effects.xml'
        'system/vendor/etc/audio/sku_taro/audio_effects.xml'
    )
    foreach ($abi in $built.Keys) {
        $lib = if ($abi -eq 'arm64-v8a') { 'lib64' } else { 'lib' }
        foreach ($base in @('system', 'system/vendor')) {
            $entry = "$base/$lib/soundfx/libmonopan.so"
            $target = Join-Path $stage $entry
            New-Item -ItemType Directory -Force -Path (Split-Path -Parent $target) | Out-Null
            Copy-Item -LiteralPath $built[$abi] -Destination $target -Force
            $required += $entry
        }
    }

    # Windows PowerShell 5.1 的 CreateFromDirectory 可能写入反斜杠，显式指定每个条目名。
    $zip = [IO.Compression.ZipFile]::Open($archive, [IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($file in Get-ChildItem -LiteralPath $stage -File -Recurse) {
            $name = $file.FullName.Substring($stage.Length + 1).Replace('\', '/')
            [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $file.FullName, $name) | Out-Null
        }
    } finally {
        $zip.Dispose()
    }

    $zip = [IO.Compression.ZipFile]::OpenRead($archive)
    try {
        foreach ($name in $required) {
            $item = $zip.GetEntry($name)
            if ($null -eq $item -or $item.Length -eq 0) { throw "ZIP 缺少有效文件：$name" }
        }
    } finally {
        $zip.Dispose()
    }
    Move-Item -LiteralPath $archive -Destination $destination -Force
    Write-Host "已打包 $destination ($((Get-Item -LiteralPath $destination).Length) 字节)"
    Write-Host "SHA-256 $((Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash)"
} finally {
    # 只清理由本次构建新建的 dist/build 直属临时目录。
    if ((Split-Path -Parent $temp) -eq $build) {
        Remove-Item -LiteralPath $temp -Force -Recurse
    }
}
