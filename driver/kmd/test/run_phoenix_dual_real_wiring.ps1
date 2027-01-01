# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = '',
    [string]$Kits = "$Root\toolchain\nuget",
    [string]$KitVersion = '10.0.26100.0',
    [string]$PhoenixLib = ''
)
# Cross-boundary real-wiring host integration test for Phoenix DCN 3.1.4
# multi-monitor display bring-up, teardown, external DP/USB-C link control,
# multi-OTG flip/VSync completion, and Linux v7.3 DML 3.1.4 + DMUB wiring.
# Links real phoenix_dcn314_dp.c + real phoenix_dcn314_dual.c + real dpaux.c +
# real display_io.c + real edid.c + real otg_vsync.h + real nagi_phoenix.lib
# under both MSVC cl.exe and clang-cl.
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$cleanup = $false
if (-not $Out) {
    $Out = Join-Path $Root ("scratch\tmp\phx-dual-rw-" + [guid]::NewGuid().ToString('N').Substring(0, 8))
    $cleanup = $true
}
$tmpDir = Join-Path $Out 'tmp'
$env:TEMP = $tmpDir
$env:TMP = $tmpDir
$env:INCLUDE = ''
$env:LIB = ''
New-Item -ItemType Directory -Force $Out, $tmpDir | Out-Null

. "$PSScriptRoot\host_native.ps1"

$summaryPattern = '^phoenix_dual_real_wiring_test: (?<checks>\d+) checks, (?<failures>\d+) failures$'

try {
    if (-not $PhoenixLib) {
        $libOut = Join-Path $Out 'phx-lib'
        $libPath = Join-Path $libOut 'nagi_phoenix.lib'
        & python -I -B "$repo\driver\phoenix\tools\build_phoenix_lib.py" --root "$Root" --out "$libOut"
        if ($LASTEXITCODE -ne 0) { throw 'build_phoenix_lib.py failed' }
    } else {
        $libPath = (Resolve-Path -LiteralPath $PhoenixLib).Path
    }
    if (-not (Test-Path -LiteralPath $libPath)) { throw "nagi_phoenix.lib not found at $libPath" }

    $vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
    if (-not $vs) { throw 'Visual Studio not found' }
    $msvc = Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
    if (-not $msvc) { throw 'MSVC toolset directory not found' }
    $bin = Join-Path $msvc.FullName 'bin\Hostx64\x64'
    $sdk = Join-Path $Kits 'microsoft.windows.sdk.cpp\c'
    $libs = Join-Path $Kits 'microsoft.windows.sdk.cpp.x64\c'

    $llvmDir = Get-ChildItem (Join-Path $Root 'toolchain') -Directory -Filter 'llvm-*-win64' -ErrorAction SilentlyContinue |
        Sort-Object Name | Select-Object -Last 1
    if (-not $llvmDir) { throw 'clang-cl toolchain directory (llvm-*-win64) not found' }
    $clang = Join-Path $llvmDir.FullName 'bin\clang-cl.exe'
    if (-not (Test-Path -LiteralPath $clang)) { throw "clang-cl.exe not found at $clang" }

    $sources = @(
        "$PSScriptRoot\phoenix_dual_real_wiring_test.c",
        "$repo\driver\kmd\phoenix_dcn314_dual.c",
        "$repo\driver\kmd\phoenix_dcn314_dp.c",
        "$repo\driver\kmd\dpaux.c",
        "$repo\driver\kmd\display_io.c",
        "$repo\driver\kmd\edid.c"
    )

    function Get-IncArgs([switch]$ClangSysInc) {
        $list = @(
            "/I$repo\driver\kmd",
            "/I$repo\driver\phoenix\include",
            "/I$repo\driver\contract",
            "/I$repo\driver\contract\third_party",
            "/I$repo\driver\contract\uapi-shim",
            "/I$repo\driver\amdgpu-import",
            "/I$repo\third_party\linux-amdgpu"
        )
        $sysFlag = if ($ClangSysInc) { '/imsvc' } else { '/I' }
        $list += @(
            "$sysFlag$($msvc.FullName)\include",
            "$sysFlag$sdk\Include\$KitVersion\ucrt",
            "$sysFlag$sdk\Include\$KitVersion\um",
            "$sysFlag$sdk\Include\$KitVersion\shared"
        )
        return $list
    }

    # 1. Build & run under MSVC cl.exe (/W4 /WX /Zp8 /MT)
    $msvcDir = Join-Path $Out 'msvc'
    New-Item -ItemType Directory -Force $msvcDir | Out-Null
    $msvcInc = Get-IncArgs
    $msvcExe = Join-Path $msvcDir 'phoenix_dual_rw_msvc.exe'
    $mOut = & (Join-Path $bin 'cl.exe') /nologo /TC /W4 /WX /wd4201 /wd4127 /O2 /Zp8 /MT /D_CRT_SECURE_NO_WARNINGS /D_AMD64_ `
        /DAMDGPU_WDDM_LAB_FLAVOUR /DAMDGPU_WDDM_PHOENIX_KMD @msvcInc `
        "/Fo$msvcDir\" "/Fe$msvcExe" @sources `
        /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64" $libPath 2>&1
    if ($LASTEXITCODE -ne 0) {
        Write-Host ($mOut -join "`n")
        throw 'MSVC build failed (phoenix_dual_rw_msvc.exe)'
    }
    $msvcRes = Invoke-HostTest -Exe $msvcExe -Log (Join-Path $msvcDir 'phoenix_dual_rw_msvc.log') -Summary $summaryPattern -TimeoutSeconds 60
    if ($msvcRes.Code -ne 0 -or $msvcRes.Failures -ne 0 -or $msvcRes.Checks -le 0) {
        throw "MSVC run failed: code=$($msvcRes.Code), checks=$($msvcRes.Checks), failures=$($msvcRes.Failures)"
    }
    Write-Host "MSVC real-wiring PASS: $($msvcRes.Checks) checks, 0 failures"

    # 2. Build & run under clang-cl (/W4 /WX -Wall -Wextra /Zp8 /MT)
    $clangDir = Join-Path $Out 'clang'
    New-Item -ItemType Directory -Force $clangDir | Out-Null
    $clangInc = Get-IncArgs -ClangSysInc
    $clangExe = Join-Path $clangDir 'phoenix_dual_rw_clang.exe'
    $objs = @()
    foreach ($src in $sources) {
        $obj = Join-Path $clangDir ([IO.Path]::GetFileNameWithoutExtension($src) + '.obj')
        $cOut = & $clang /nologo /c /TC /W4 /WX /clang:-Wall /clang:-Wextra /wd4201 /wd4127 /O2 /Zp8 /MT /D_CRT_SECURE_NO_WARNINGS /D_AMD64_ `
            /DAMDGPU_WDDM_LAB_FLAVOUR /DAMDGPU_WDDM_PHOENIX_KMD @clangInc `
            "/Fo$obj" $src 2>&1
        if ($LASTEXITCODE -ne 0) {
            Write-Host ($cOut -join "`n")
            throw "clang-cl compile failed ($src)"
        }
        $objs += $obj
    }
    $lOut = & (Join-Path $bin 'link.exe') /nologo /SUBSYSTEM:CONSOLE /MACHINE:X64 `
        "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64" `
        "/OUT:$clangExe" @objs $libPath 2>&1
    if ($LASTEXITCODE -ne 0) {
        Write-Host ($lOut -join "`n")
        throw 'clang-cl link failed (phoenix_dual_rw_clang.exe)'
    }
    $clangRes = Invoke-HostTest -Exe $clangExe -Log (Join-Path $clangDir 'phoenix_dual_rw_clang.log') -Summary $summaryPattern -TimeoutSeconds 60
    if ($clangRes.Code -ne 0 -or $clangRes.Failures -ne 0 -or $clangRes.Checks -ne $msvcRes.Checks) {
        throw "clang-cl run failed: code=$($clangRes.Code), checks=$($clangRes.Checks), failures=$($clangRes.Failures)"
    }
    Write-Host "clang-cl real-wiring PASS: $($clangRes.Checks) checks, 0 failures"
} finally {
    if ($cleanup -and (Test-Path -LiteralPath $Out)) {
        Remove-Item -Recurse -Force -LiteralPath $Out -ErrorAction SilentlyContinue
    }
}
