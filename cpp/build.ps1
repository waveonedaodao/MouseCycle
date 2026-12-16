# Build C++ MouseCycle.exe and refresh the delivery folder.
# Requirements: zig toolchain (zig c++), Python 3.
# Usage: powershell -ExecutionPolicy Bypass -File cpp\build.ps1 -ZigExe "D:\tools\zig\zig.exe"
param(
    [string]$ZigExe = "zig",
    [string]$PythonExe = "python",
    [string]$OutDir = (Join-Path $PSScriptRoot "..\dist_cpp\MouseCycle")
)
$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $PSScriptRoot
$src  = Join-Path $PSScriptRoot "mouse_cycle.cpp"
$ico  = Join-Path $root "mouse.ico"
$work = Join-Path $env:TEMP "mousecycle_build_cpp"
New-Item -ItemType Directory -Force -Path $work | Out-Null
$exe = Join-Path $work "MouseCycle.exe"

$ccArgs = @(
    'c++', '-target', 'x86_64-windows-gnu', '-std=c++17', '-Os', '-municode', '-static',
    '-ffunction-sections', '-fdata-sections', '-fno-ident',
    '-DUNICODE', '-D_UNICODE', '-w', '-Wl,--subsystem,windows',
    '-Wl,--gc-sections', '-Wl,--strip-all',
    '-o', $exe, $src,
    '-luser32', '-lshell32', '-ladvapi32', '-lgdi32', '-lcomdlg32', '-lkernel32'
)
$zigLog = Join-Path $work "zig_build.log"
# zig 自带运行库在首次编译时可能往 stderr 打无害警告；避免 PS 5.1 把 stderr 当成终止错误。
$ErrorActionPreference = "Continue"
& $ZigExe @ccArgs 2> $zigLog
$zigExit = $LASTEXITCODE
$ErrorActionPreference = "Stop"
if ($zigExit -ne 0 -or -not (Test-Path $exe)) {
    if (Test-Path $zigLog) { Get-Content $zigLog -Tail 60 }
    throw "C++ build failed"
}

& $PythonExe (Join-Path $PSScriptRoot "embed_resources.py") $exe $ico
if ($LASTEXITCODE -ne 0) { throw "Resource embedding failed" }

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
Copy-Item $exe (Join-Path $OutDir "MouseCycle.exe") -Force
Copy-Item $ico (Join-Path $OutDir "mouse.ico") -Force
Get-ChildItem $root -Filter "*.txt" | Copy-Item -Destination $OutDir -Force
Write-Output ("Build OK: " + (Join-Path $OutDir "MouseCycle.exe"))
