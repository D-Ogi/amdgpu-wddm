# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Builds and runs driver/kmd/test/telemetry_escape_test.c against the spliced production
# driver/kmd/telemetry.c and driver/kmd/nagi_telemetry_bc250.h under both MSVC and clang-cl.
#
#   pwsh -NoProfile -File driver\kmd\test\run_telemetry_escape.ps1 -Root P:\BC-250 -Out <dir>
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = ''
)

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
if (-not $Out) { $Out = Join-Path $Root 'scratch\build\telemetry-escape' }
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = [IO.Path]::GetFullPath($Out)
$env:TEMP = $Out; $env:TMP = $Out

# Splice production driver/kmd/telemetry.c (drop WDK headers bc250kmd.h / phoenix_kmd.h, keep serializers + all functions).
$prodSrc = (Get-Content -LiteralPath "$repo\driver\kmd\telemetry.c" -Raw).Replace("`r`n", "`n")
$needle = '#include "bc250kmd.h"'
if (-not $prodSrc.Contains($needle)) { throw 'driver/kmd/telemetry.c no longer includes bc250kmd.h' }
$prodInc = $prodSrc.Replace($needle, '/* bc250kmd.h mocked by test */').Replace('#include "phoenix_kmd.h"', '/* phoenix_kmd.h mocked by test */')
[IO.File]::WriteAllText("$Out\telemetry-prod.inc", $prodInc, [Text.UTF8Encoding]::new($false))

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
if (-not $vs) { throw 'Visual Studio installation not found' }
$msvc = Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$cl = "$($msvc.FullName)\bin\Hostx64\x64\cl.exe"
$clangCl = "$Root\toolchain\llvm-23.1.4-win64\bin\clang-cl.exe"
if (-not (Test-Path -LiteralPath $clangCl)) { throw "clang-cl not found at $clangCl" }
$sdk = "$Root\toolchain\nuget\microsoft.windows.sdk.cpp\c\Include\10.0.26100.0"
$lib = "$Root\toolchain\nuget\microsoft.windows.sdk.cpp.x64\c"

$sources = @(
    "$PSScriptRoot\telemetry_escape_test.c",
    "$repo\driver\shim\bc250_smu_metrics.c"
)
$incLocal = @("/I$Out", "/I$repo\driver\kmd", "/I$repo\driver\contract", "/I$repo\driver\shim\include", "/I$repo\driver\phoenix\include")
$incSysMsvc = @("/I$($msvc.FullName)\include", "/I$sdk\ucrt", "/I$sdk\shared", "/I$sdk\um")
$incSysClang = @("/imsvc$($msvc.FullName)\include", "/imsvc$sdk\ucrt", "/imsvc$sdk\shared", "/imsvc$sdk\um")
$env:INCLUDE = ''; $env:LIB = ''

$variants = @(
    @{ Name = 'release'; Defines = @('/DAMDGPU_WDDM_PHOENIX_KMD=1') },
    @{ Name = 'lab'; Defines = @('/DAMDGPU_WDDM_LAB_FLAVOUR=1', '/DAMDGPU_WDDM_PHOENIX_KMD=1') }
)

foreach ($v in $variants) {
    $vName = $v.Name
    $vDefs = $v.Defines
    New-Item -ItemType Directory -Force "$Out\msvc-$vName-obj", "$Out\clang-$vName-obj" | Out-Null

    Write-Host "build (MSVC, $vName)"
    & $cl /nologo /TC /W4 /WX /O2 /MT /wd4201 /wd4214 @vDefs @incLocal @incSysMsvc `
        "/Fo$Out\msvc-$vName-obj\" "/Fe$Out\telemetry_escape_msvc_$vName.exe" @sources `
        /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$lib\ucrt\x64" "/LIBPATH:$lib\um\x64" kernel32.lib
    if ($LASTEXITCODE -ne 0) { throw "MSVC ($vName) build of telemetry_escape_test failed" }
    & "$Out\telemetry_escape_msvc_$vName.exe"
    if ($LASTEXITCODE -ne 0) { throw "telemetry_escape_msvc_$vName.exe failed ($LASTEXITCODE)" }

    Write-Host "build (clang-cl, $vName)"
    & $clangCl /nologo --target=x86_64-pc-windows-msvc -fuse-ld=lld /TC /W4 /WX /O2 /MT `
        -Wno-unused-function -Wno-missing-field-initializers @vDefs @incLocal @incSysClang `
        "/Fo$Out\clang-$vName-obj\" "/Fe$Out\telemetry_escape_clang_$vName.exe" @sources `
        /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$lib\ucrt\x64" "/LIBPATH:$lib\um\x64" kernel32.lib
    if ($LASTEXITCODE -ne 0) { throw "clang-cl ($vName) build of telemetry_escape_test failed" }
    & "$Out\telemetry_escape_clang_$vName.exe"
    if ($LASTEXITCODE -ne 0) { throw "telemetry_escape_clang_$vName.exe failed ($LASTEXITCODE)" }
}
exit 0
