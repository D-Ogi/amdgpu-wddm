# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = "$Root\scratch\build\phoenix-dcn314-dp",
    [string]$Kits = "$Root\toolchain\nuget",
    [string]$KitVersion = '10.0.26100.0',
    [switch]$Mutations
)
# Host test suite for Phoenix DCN 3.1.4 external DisplayPort and USB-C DP
# Alt-Mode bring-up (driver/kmd/phoenix_dcn314_dp.c + dpaux.c + display_io.c +
# edid.c). Compiles and runs under BOTH clang-cl /W4 /WX and MSVC cl.exe /W4 /WX,
# with optional -Mutations verifying 4 real source-level negative controls.
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$env:TEMP = Join-Path $Root 'scratch\tmp'
$env:TMP = $env:TEMP
$env:INCLUDE = ''
$env:LIB = ''
New-Item -ItemType Directory -Force $Out, $env:TEMP | Out-Null

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$bin = Join-Path $msvc.FullName 'bin\Hostx64\x64'
$sdk = Join-Path $Kits 'microsoft.windows.sdk.cpp\c'
$libs = Join-Path $Kits 'microsoft.windows.sdk.cpp.x64\c'
$llvmDir = Get-ChildItem (Join-Path $Root 'toolchain') -Directory -Filter 'llvm-*-win64' -ErrorAction SilentlyContinue |
    Sort-Object Name | Select-Object -Last 1
if (-not $llvmDir) { throw 'clang-cl toolchain directory (llvm-*-win64) not found' }
$clang = Join-Path $llvmDir.FullName 'bin\clang-cl.exe'

$incClang = @(
    "/I$repo\driver\kmd",
    "/I$repo\driver\phoenix\include",
    "/I$repo\third_party\linux-amdgpu",
    "/imsvc$($msvc.FullName)\include",
    "/imsvc$sdk\Include\$KitVersion\ucrt",
    "/imsvc$sdk\Include\$KitVersion\um",
    "/imsvc$sdk\Include\$KitVersion\shared"
)
$incMsvc = @(
    "/I$repo\driver\kmd",
    "/I$repo\driver\phoenix\include",
    "/I$repo\third_party\linux-amdgpu",
    "/I$($msvc.FullName)\include",
    "/I$sdk\Include\$KitVersion\ucrt",
    "/I$sdk\Include\$KitVersion\um",
    "/I$sdk\Include\$KitVersion\shared"
)
$libPaths = @(
    "/LIBPATH:$($msvc.FullName)\lib\x64",
    "/LIBPATH:$libs\ucrt\x64",
    "/LIBPATH:$libs\um\x64"
)

$sources = @(
    "$PSScriptRoot\phoenix_dcn314_dp_test.c",
    "$repo\driver\kmd\phoenix_dcn314_dp.c",
    "$repo\driver\kmd\dpaux.c",
    "$repo\driver\kmd\display_io.c",
    "$repo\driver\kmd\edid.c"
)

# 1. Build & run under clang-cl /W4 /WX.
$clangObjDir = Join-Path $Out 'clang'
New-Item -ItemType Directory -Force $clangObjDir | Out-Null
$clangObjs = @()
foreach ($src in $sources) {
    $obj = Join-Path $clangObjDir (([IO.Path]::GetFileNameWithoutExtension($src)) + '.obj')
    & $clang /nologo /TC /std:c11 /W4 /WX /clang:-Wall /clang:-Wextra /clang:-Wno-unused-function /O2 /MT `
        @incClang "/Fo$obj" /c $src
    if ($LASTEXITCODE -ne 0) { throw "clang-cl compile failed for $src" }
    $clangObjs += $obj
}
& (Join-Path $bin 'link.exe') /nologo "/OUT:$Out\phoenix_dcn314_dp_test_clang.exe" @libPaths @clangObjs
if ($LASTEXITCODE -ne 0) { throw 'clang-cl link failed' }

# 2. Build & run under MSVC cl.exe /W4 /WX.
$msvcObjDir = Join-Path $Out 'msvc'
New-Item -ItemType Directory -Force $msvcObjDir | Out-Null
$msvcObjs = @()
foreach ($src in $sources) {
    $obj = Join-Path $msvcObjDir (([IO.Path]::GetFileNameWithoutExtension($src)) + '.obj')
    & (Join-Path $bin 'cl.exe') /nologo /TC /std:c11 /W4 /WX /wd4201 /wd4127 /O2 /MT `
        @incMsvc "/Fo$obj" /c $src
    if ($LASTEXITCODE -ne 0) { throw "MSVC compile failed for $src" }
    $msvcObjs += $obj
}
& (Join-Path $bin 'link.exe') /nologo "/OUT:$Out\phoenix_dcn314_dp_test_msvc.exe" @libPaths @msvcObjs
if ($LASTEXITCODE -ne 0) { throw 'MSVC link failed' }

. "$PSScriptRoot\host_native.ps1"
Invoke-NativeStep "$Out\phoenix_dcn314_dp_test_clang.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
Invoke-NativeStep "$Out\phoenix_dcn314_dp_test_msvc.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

# 3. Optional source-level mutation checks (4 real mutations).
if ($Mutations) {
    $mutDir = Join-Path $Out 'mutations'
    New-Item -ItemType Directory -Force $mutDir | Out-Null
    $dpSrcOrig = Get-Content -Raw -LiteralPath (Join-Path $repo 'driver\kmd\phoenix_dcn314_dp.c')
    $sharedObjs = @(
        (Join-Path $clangObjDir 'phoenix_dcn314_dp_test.obj'),
        (Join-Path $clangObjDir 'dpaux.obj'),
        (Join-Path $clangObjDir 'display_io.obj'),
        (Join-Path $clangObjDir 'edid.obj')
    )

    function Invoke-DpMutation([string]$Name, [string]$MutatedSrc, [string]$ExpectPattern) {
        $d = Join-Path $mutDir $Name
        New-Item -ItemType Directory -Force $d | Out-Null
        $mutC = Join-Path $d 'phoenix_dcn314_dp.c'
        $mutObj = Join-Path $d 'phoenix_dcn314_dp.obj'
        $mutExe = Join-Path $d 'test.exe'
        [IO.File]::WriteAllText($mutC, $MutatedSrc)

        $cOut = (& $clang /nologo /TC /std:c11 /W4 /WX /clang:-Wno-unused-function /O2 /MT `
            @incClang "/Fo$mutObj" /c $mutC 2>&1) -join "`n"
        if ($LASTEXITCODE -ne 0) {
            throw "MUTATION SETUP ERROR ($Name): mutated compile failed unexpectedly:`n$cOut"
        }
        $lOut = (& (Join-Path $bin 'link.exe') /nologo "/OUT:$mutExe" @libPaths $mutObj @sharedObjs 2>&1) -join "`n"
        if ($LASTEXITCODE -ne 0) {
            throw "MUTATION SETUP ERROR ($Name): link failed unexpectedly:`n$lOut"
        }
        $rOut = (& $mutExe 2>&1) -join "`n"
        if ($LASTEXITCODE -eq 0) {
            throw "MUTATION FAILED ($Name): suite passed despite injected defect!"
        }
        if ($rOut -notmatch $ExpectPattern) {
            throw "MUTATION FAILED ($Name): runtime failed without expected pattern '$ExpectPattern':`n$rOut"
        }
        Write-Host "  MUTATION PASS ($Name): caught at runtime (matched '$ExpectPattern', rc=$LASTEXITCODE)"
    }

    Write-Host '=== Running 4 source-level mutation checks ==='
    # Mutation 1: AUX write clobbers shared DC_GPIO_AUX_CTRL_5 (clears eDP bit 12).
    $m1 = $dpSrcOrig.Replace(
        'return phx_dp_reg2_update(Ops, regOff, padMask, desired);',
        '(void)padMask; return (Ops->WriteSeg2(Ops->Ctx, regOff, desired) == 0) ? PHX_EXT_LINK_OK : PHX_EXT_LINK_ERR_IO;')
    if ($m1 -eq $dpSrcOrig) { throw 'Mutation 1 anchor not found' }
    Invoke-DpMutation 'aux_clobbers_edp_bit12' $m1 'FAIL: AUX_EDP_BIT12_NEVER_CLOBBERED'

    # Mutation 2: USB-C Alt-Mode ignores 2-lane hub clamp (is_usb != 0 && is_dp4 == 0).
    $m2 = $dpSrcOrig.Replace(
        'if (OutAlt->IsUsb != 0u && OutAlt->IsDp4 == 0u && OutAlt->ClampedMaxLanes > 2u) {',
        'if (0 && OutAlt->IsUsb != 0u && OutAlt->IsDp4 == 0u && OutAlt->ClampedMaxLanes > 2u) {')
    if ($m2 -eq $dpSrcOrig) { throw 'Mutation 2 anchor not found' }
    Invoke-DpMutation 'usbc_ignores_2lane_clamp' $m2 'FAIL: USBC_2LANE_HUB_CLAMP'

    # Mutation 3: Unblank skips enc314_enable_fifo (DIG_FIFO_ENABLE).
    $m3 = $dpSrcOrig.Replace(
        'rc = phx_dp_enable_dig_fifo(Ops, se);',
        'rc = PHX_EXT_LINK_OK;')
    if ($m3 -eq $dpSrcOrig) { throw 'Mutation 3 anchor not found' }
    Invoke-DpMutation 'stream_skips_dig_fifo_enable' $m3 'FAIL: STREAM_UNBLANK_DIG_FIFO_ENABLED_AFTER_VID_STREAM'

    # Mutation 4: Short-HPD retrains on CP_IRQ instead of ignoring cleanly.
    $m4 = $dpSrcOrig.Replace(
        'OutEvent->Action = PHX_EXT_HPD_CP_IGNORED;',
        'OutEvent->Action = PHX_EXT_HPD_RETRAIN_NEEDED;')
    if ($m4 -eq $dpSrcOrig) { throw 'Mutation 4 anchor not found' }
    Invoke-DpMutation 'short_hpd_retrains_on_cp_irq' $m4 'FAIL: SHORT_HPD_STD_CP_IRQ_IGNORED'
    Write-Host 'ALL 4 MUTATIONS CAUGHT!'
}

exit 0
