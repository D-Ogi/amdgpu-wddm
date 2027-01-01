# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Builds and runs driver/contract/test/nagi_telemetry_test.c under BOTH x64 and x86
# clang-cl, and compile-checks driver/contract/nagi_telemetry.h under WDK /kernel flags.
#
#   pwsh -NoProfile -File driver\contract\test\run_nagi_telemetry.ps1 -Root P:\BC-250 -Out P:\BC-250\scratch\tmp\nagi-telemetry
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = '',
    [string]$Kits = '',
    [string]$KitVersion = '10.0.26100.0'
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = (Resolve-Path (Join-Path $here '..\..\..')).Path
$contract = Join-Path $repo 'driver\contract'
if (-not $Out) { $Out = Join-Path $Root 'scratch\build\nagi-telemetry' }
if (-not $Kits) { $Kits = Join-Path $Root 'toolchain\nuget' }

New-Item -ItemType Directory -Force $Out | Out-Null
$Out = [IO.Path]::GetFullPath($Out)
$env:TEMP = $Out; $env:TMP = $Out

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
if (-not $vs) { throw 'Visual Studio installation not found' }
$msvc = Get-ChildItem (Join-Path $vs 'VC\Tools\MSVC') -Directory | Sort-Object Name | Select-Object -Last 1
$clangCl = Join-Path $Root 'toolchain\llvm-23.1.4-win64\bin\clang-cl.exe'
if (-not (Test-Path -LiteralPath $clangCl)) { throw "clang-cl not found at $clangCl" }

$sdkInc = Join-Path $Kits "microsoft.windows.sdk.cpp\c\Include\$KitVersion"
$sdkLib64 = Join-Path $Kits 'microsoft.windows.sdk.cpp.x64\c'
$sdkLib32 = Join-Path $Kits 'microsoft.windows.sdk.cpp.x86\c'
$cl64 = Join-Path $msvc.FullName 'bin\Hostx64\x64\cl.exe'

$env:INCLUDE = ''; $env:LIB = ''

foreach ($arch in @('x64', 'x86')) {
    $sub = Join-Path $Out $arch
    New-Item -ItemType Directory -Force $sub | Out-Null
    $target = if ($arch -eq 'x64') { 'x86_64-pc-windows-msvc' } else { 'i686-pc-windows-msvc' }
    $msvcLib = Join-Path $msvc.FullName "lib\$arch"
    $sdkLibRoot = if ($arch -eq 'x64') { $sdkLib64 } else { $sdkLib32 }
    $exe = Join-Path $sub "nagi_telemetry_test_$arch.exe"

    Write-Host "build ($arch, clang-cl C)"
    & $clangCl /nologo "--target=$target" -fuse-ld=lld /TC /W4 /WX /O2 /MT `
        "/I$contract" `
        "/imsvc$($msvc.FullName)\include" "/imsvc$sdkInc\ucrt" "/imsvc$sdkInc\shared" "/imsvc$sdkInc\um" `
        "/Fo$sub\" "/Fe$exe" (Join-Path $here 'nagi_telemetry_test.c') `
        /link "/LIBPATH:$msvcLib" "/LIBPATH:$sdkLibRoot\ucrt\$arch" "/LIBPATH:$sdkLibRoot\um\$arch" kernel32.lib
    if ($LASTEXITCODE -ne 0) { throw "clang-cl C build failed ($arch)" }

    Write-Host "run ($arch, C)"
    & $exe
    if ($LASTEXITCODE -ne 0) { throw "nagi_telemetry_test ($arch, C) failed ($LASTEXITCODE)" }

    # Also verify pure C++ header inclusion with /TP on both architectures.
    $exeCpp = Join-Path $sub "nagi_telemetry_test_cpp_$arch.exe"
    Write-Host "build ($arch, clang-cl C++)"
    & $clangCl /nologo "--target=$target" -fuse-ld=lld /TP /W4 /WX /O2 /MT `
        "/I$contract" `
        "/imsvc$($msvc.FullName)\include" "/imsvc$sdkInc\ucrt" "/imsvc$sdkInc\shared" "/imsvc$sdkInc\um" `
        "/Fo$sub\cpp_" "/Fe$exeCpp" (Join-Path $here 'nagi_telemetry_test.c') `
        /link "/LIBPATH:$msvcLib" "/LIBPATH:$sdkLibRoot\ucrt\$arch" "/LIBPATH:$sdkLibRoot\um\$arch" kernel32.lib
    if ($LASTEXITCODE -ne 0) { throw "clang-cl C++ build failed ($arch)" }

    Write-Host "run ($arch, C++)"
    & $exeCpp
    if ($LASTEXITCODE -ne 0) { throw "nagi_telemetry_test ($arch, C++) failed ($LASTEXITCODE)" }
}

# Compile-check nagi_telemetry.h under WDK /kernel /Zp8 flags (zero WDK/SDK header includes).
Write-Host 'compile-check (kernel flags, nagi_telemetry.h)'
$kernDir = Join-Path $Out 'kernel'
New-Item -ItemType Directory -Force $kernDir | Out-Null
$kernProbe = Join-Path $kernDir 'probe.c'
@'
#include "nagi_telemetry.h"
unsigned int nagi_telemetry_kernel_probe(void *buf, unsigned int bytes);
unsigned int nagi_telemetry_kernel_probe(void *buf, unsigned int bytes)
{
    struct nagi_telemetry_writer w;
    if (!nagi_telemetry_writer_init(&w, buf, bytes)) return 0u;
    (void)nagi_telemetry_emit(&w, NAGI_TELEMETRY_GFX_TEMP, 0u, NAGI_TELEMETRY_UNIT_CENTI_C,
                              NAGI_TELEMETRY_VALID, 6200, 100u);
    (void)nagi_telemetry_emit_unavailable(&w, NAGI_TELEMETRY_CPU_TEMP, 0u, NAGI_TELEMETRY_UNIT_CENTI_C,
                                          NAGI_TELEMETRY_DERIVED, NAGI_TELEMETRY_AGE_UNKNOWN);
    (void)nagi_telemetry_writer_finish(&w);
    return w.total_count;
}
'@ | Set-Content -Encoding ascii $kernProbe

& $cl64 /nologo /c /TC /kernel /GS- /W4 /WX /O2 /Zp8 /D_AMD64_ /DAMD64 /D_WIN64 `
    "/I$contract" "/Fo$kernDir\probe.obj" $kernProbe
if ($LASTEXITCODE -ne 0) { throw 'WDK /kernel compile-check failed' }

Write-Host 'nagi_telemetry host tests: PASS (x64 C/C++, x86 C/C++, kernel /Zp8)'
exit 0
