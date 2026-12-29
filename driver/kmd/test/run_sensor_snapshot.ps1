# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Compile the portable sensor cache and check the C layout in Rust. No device access.
param([Parameter(Mandatory)][string]$Root, [Parameter(Mandatory)][string]$Out,
      [string]$VsInstall = '', [switch]$Plan)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$inputs = @($PSCommandPath, "$PSScriptRoot\..\sensor_snapshot.h", "$PSScriptRoot\..\sensor_cache.h",
            "$PSScriptRoot\..\nagi_telemetry_phoenix.h", "$repo\driver\contract\nagi_telemetry.h",
            "$PSScriptRoot\sensor_layout_test.c", "$PSScriptRoot\sensor_cache_test.c",
            "$PSScriptRoot\..\phoenix_sensors.h", "$PSScriptRoot\..\phoenix_power_bridge.h",
            "$repo\driver\phoenix\include\nagi_phoenix_api.h")
$stamp = (Get-FileHash -LiteralPath $inputs).Hash -join ''
if ($Plan) {
    if (Test-Path -LiteralPath $Out) { throw 'Select a new output directory' }
    New-Item -ItemType Directory -ErrorAction Stop -Path $Out | Out-Null
    $stamp | Set-Content -LiteralPath "$Out\inputs.txt" -Encoding ascii
    return
}
if ((Get-Content -LiteralPath "$Out\inputs.txt") -cne $stamp) { throw 'Inputs changed after the plan' }
$Out = (Resolve-Path -LiteralPath $Out).Path
$env:TMP = $env:TEMP = $Out
. "$repo\tools\build\umd-compiler.ps1"
$tool = Resolve-Bc250Toolchain $VsInstall 'x64'
$msvc = $tool.Msvc
$sdk = "$Root\toolchain\nuget\microsoft.windows.sdk.cpp\c"
$libs = "$Root\toolchain\nuget\microsoft.windows.sdk.cpp.x64\c"
foreach ($case in 'layout', 'cache') {
    & $tool.Cl /nologo /TC /W4 /WX /O2 /MT "/I$msvc\include" "/I$sdk\Include\10.0.26100.0\ucrt" `
        "/Fo$Out\$case.obj" "/Fe$Out\$case.exe" "$PSScriptRoot\sensor_${case}_test.c" `
        /link "/LIBPATH:$msvc\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
    if ($LASTEXITCODE) { throw "Cannot compile $case" }
}
& "$Out\cache.exe"
if ($LASTEXITCODE) { throw 'Cache test failed' }
& "$Out\layout.exe" | Set-Content -LiteralPath "$Out\sensor_snapshot.rs" -Encoding ascii
if ($LASTEXITCODE) { throw 'Cannot emit the Rust layout' }
& rustc --edition 2021 --crate-type lib --emit metadata -D warnings --out-dir $Out "$Out\sensor_snapshot.rs"
if ($LASTEXITCODE) { throw 'Rust layout differs from C' }
Write-Output 'Sensor layout passed in C and Rust'
