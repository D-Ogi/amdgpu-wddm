# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = "$Root\scratch\build\phoenix-dcn314-scanout",
    [string]$Kits = "$Root\toolchain\nuget",
    [string]$KitVersion = '10.0.26100.0',
    [switch]$SkipDmuVersionCheck,
    [switch]$AllowHarvestedBlock,
    [switch]$IgnoreNonZeroDie,
    [switch]$WrapPipeOffset32,
    [switch]$IgnorePartialBlank,
    [switch]$AllowNonZeroVmid,
    [switch]$AllowFlipPending,
    [switch]$IgnorePitchMaskBeforeZero,
    [switch]$SkipPrimaryVramBounds,
    [switch]$SkipEarliestInuseBounds,
    [switch]$SkipDccMetaBounds
)
# Host control of phoenix_dcn314_scanout.h: pure-C Phoenix 39-block IP discovery
# extractors (DMU 3.1.4, MMHUB 3.0.1, NBIO 7.7.0), DCN 3.1.4 pipe register offset
# checks, active-plane scanout decoder, and pinned 12-blob firmware manifest lookup.
# Compiles and runs under both MSVC cl.exe (/W4 /WX) and clang-cl (/W4 /WX
# /clang:-Wall /clang:-Wextra), plus isolated WDK /kernel /Zp8 dual-order header
# probes with bc250_gfx.h and <stdbool.h>-first checks without /I driver\phoenix\include.
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$env:TEMP = Join-Path $Root 'scratch\tmp'
$env:TMP = $env:TEMP
$env:INCLUDE = ''
$env:LIB = ''
New-Item -ItemType Directory -Force $Out, $env:TEMP | Out-Null

function Edit-Count([string]$text, [string]$old, [string]$new, [int]$expected, [string]$label) {
    $hits = ([regex]::Matches($text, [regex]::Escape($old))).Count
    if ($hits -ne $expected) { throw "negative control ($label): expected $expected match(es), got $hits" }
    return $text.Replace($old, $new)
}

$h = Get-Content "$repo\driver\kmd\phoenix_dcn314_scanout.h" -Raw
if ($SkipDmuVersionCheck) {
    # One helper now enforces the IP version of every extractor, so the control exempts the DMU hardware id from
    # it alone and leaves MMHUB and NBIO as they are.
    $h = Edit-Count $h 'if ((block->Version & 0xFFFFFF00u) != ExpectedVersion) {' `
        'if (HwId != (uint16_t)NAGI_PHX_HWID_DMU && (block->Version & 0xFFFFFF00u) != ExpectedVersion) {' 1 'SkipDmuVersionCheck'
}
if ($AllowHarvestedBlock) {
    $h = Edit-Count $h 'if (block->Harvest == BC250_IP_PRESENT) {' `
        'if (block->Harvest == BC250_IP_PRESENT || block->Harvest == BC250_IP_DISABLED) {' 1 'AllowHarvestedBlock'
}
if ($IgnoreNonZeroDie) {
    $h = Edit-Count $h 'if (block->Die != 0u || block->HwId != HwId || block->Instance != Instance) {' `
        'if (block->HwId != HwId || block->Instance != Instance) {' 1 'IgnoreNonZeroDie'
}
if ($WrapPipeOffset32) {
    $h = Edit-Count $h 'if (off >= (uint64_t)Bar5Dwords) {' `
        'if ((uint32_t)off >= Bar5Dwords) {' 1 'WrapPipeOffset32'
}
if ($IgnorePartialBlank) {
    $h = Edit-Count $h 'active = Bc250PhxDcn314PipeQuiet(Regs->DchubpCntl) ? 0u : 1u;' `
        'active = (!blankEn) ? 1u : 0u;' 1 'IgnorePartialBlank'
}
if ($AllowNonZeroVmid) {
    $h = Edit-Count $h 'if (vmid != 0u || width == 0u || height == 0u || surfaceBytes == 0ULL) {' `
        'if (width == 0u || height == 0u || surfaceBytes == 0ULL) {' 1 'AllowNonZeroVmid'
}
if ($AllowFlipPending) {
    $h = Edit-Count $h '} else if (flipPending != 0u) {' `
        '} else if (0 && flipPending != 0u) {' 1 'AllowFlipPending'
}
if ($IgnorePitchMaskBeforeZero) {
    $h = Edit-Count $h 'pitchPixels = (rawPitch != 0u) ? (rawPitch + 1u) : width;' `
        'pitchPixels = (Regs->SurfacePitch != 0u) ? (rawPitch + 1u) : width;' 1 'IgnorePitchMaskBeforeZero'
}
if ($SkipPrimaryVramBounds) {
    $h = Edit-Count $h '} else if (primaryAddr < VramMcBase || primaryAddr >= vramEnd ||' `
        '} else if (0 && (primaryAddr < VramMcBase || primaryAddr >= vramEnd ||' 1 'SkipPrimaryVramBounds'
    $h = Edit-Count $h 'surfaceBytes > (vramEnd - primaryAddr)) {' `
        'surfaceBytes > (vramEnd - primaryAddr))) {' 1 'SkipPrimaryVramBounds-end'
}
if ($SkipEarliestInuseBounds) {
    $h = Edit-Count $h '} else if (inuseAddr != 0ULL &&' `
        '} else if (0 && inuseAddr != 0ULL &&' 1 'SkipEarliestInuseBounds'
}
if ($SkipDccMetaBounds) {
    $h = Edit-Count $h '} else if (dccEnabled != 0u &&' `
        '} else if (0 && dccEnabled != 0u &&' 1 'SkipDccMetaBounds'
}
# Normalize relative include only in the staged copy inside $Out.
$hStaged = Edit-Count $h '#include "../phoenix/include/nagi_phoenix_api.h"' '#include "nagi_phoenix_api.h"' 1 'stage-phx-api'
[IO.File]::WriteAllText((Join-Path $Out 'phoenix_dcn314_scanout.h'), $hStaged)

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$bin = Join-Path $msvc.FullName 'bin\Hostx64\x64'
$wdk = Join-Path $Kits 'microsoft.windows.wdk.x64\c'
$sdk = Join-Path $Kits 'microsoft.windows.sdk.cpp\c'
$libs = Join-Path $Kits 'microsoft.windows.sdk.cpp.x64\c'

$incUser = @(
    "/I$Out",
    "/I$repo\driver\kmd",
    "/I$repo\driver\phoenix\include",
    "/I$repo\third_party\linux-amdgpu",
    "/I$($msvc.FullName)\include",
    "/I$sdk\Include\$KitVersion\ucrt",
    "/I$sdk\Include\$KitVersion\um",
    "/I$sdk\Include\$KitVersion\shared"
)

& (Join-Path $bin 'cl.exe') /nologo /TC /W4 /WX /wd4201 /wd4127 /O2 /MT @incUser `
    "/Fo$Out\" "/Fe$Out\phoenix_dcn314_scanout_test.exe" `
    "$PSScriptRoot\phoenix_dcn314_scanout_test.c" "$repo\driver\kmd\ip_discovery.c" `
    /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if ($LASTEXITCODE -ne 0) { throw 'phoenix dcn314 scanout MSVC host build failed' }

. "$PSScriptRoot\host_native.ps1"

$isNegControl = ($SkipDmuVersionCheck -or $AllowHarvestedBlock -or $IgnoreNonZeroDie -or
                 $WrapPipeOffset32 -or $IgnorePartialBlank -or $AllowNonZeroVmid -or
                 $AllowFlipPending -or $IgnorePitchMaskBeforeZero -or
                 $SkipPrimaryVramBounds -or $SkipEarliestInuseBounds -or $SkipDccMetaBounds)

if (-not $isNegControl) {
    $llvmDir = Get-ChildItem (Join-Path $Root 'toolchain') -Directory -Filter 'llvm-*-win64' -ErrorAction SilentlyContinue |
        Sort-Object Name | Select-Object -Last 1
    if (-not $llvmDir) { throw 'clang-cl toolchain directory (llvm-*-win64) not found' }
    $clang = Join-Path $llvmDir.FullName 'bin\clang-cl.exe'
    if (-not (Test-Path $clang)) { throw "clang-cl.exe not found at $clang" }

    # Build and run the host unit test binary under clang-cl (/W4 /WX /clang:-Wall /clang:-Wextra).
    $incClangHost = @(
        "/I$Out",
        "/I$repo\driver\kmd",
        "/I$repo\driver\phoenix\include",
        "/I$repo\third_party\linux-amdgpu",
        "/imsvc$($msvc.FullName)\include",
        "/imsvc$sdk\Include\$KitVersion\ucrt",
        "/imsvc$sdk\Include\$KitVersion\um",
        "/imsvc$sdk\Include\$KitVersion\shared"
    )
    & $clang /nologo /TC /W4 /WX /clang:-Wall /clang:-Wextra /clang:-Wno-unused-function /O2 /MT @incClangHost `
        "/Fo$Out\phoenix_dcn314_scanout_test_clang.obj" /c "$PSScriptRoot\phoenix_dcn314_scanout_test.c"
    if ($LASTEXITCODE -ne 0) { throw 'phoenix dcn314 scanout clang-cl host test compile failed' }
    & $clang /nologo /TC /W4 /WX /clang:-Wall /clang:-Wextra /clang:-Wno-unused-function /O2 /MT @incClangHost `
        "/Fo$Out\ip_discovery_clang.obj" /c "$repo\driver\kmd\ip_discovery.c"
    if ($LASTEXITCODE -ne 0) { throw 'phoenix dcn314 scanout clang-cl ip_discovery compile failed' }
    & (Join-Path $bin 'link.exe') /nologo "/OUT:$Out\phoenix_dcn314_scanout_test_clang.exe" `
        "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64" `
        "$Out\phoenix_dcn314_scanout_test_clang.obj" "$Out\ip_discovery_clang.obj"
    if ($LASTEXITCODE -ne 0) { throw 'phoenix dcn314 scanout clang-cl host link failed' }

    Invoke-NativeStep "$Out\phoenix_dcn314_scanout_test_clang.exe"
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

    # Put probe TUs in a separate subdirectory so MSVC/clang-cl never picks up the
    # staged $Out\phoenix_dcn314_scanout.h; omit /I driver\phoenix\include so the
    # real repo headers prove KMD relative include resolution matching build.ps1.
    $probeDir = Join-Path $Out 'kprobes'
    New-Item -ItemType Directory -Force $probeDir | Out-Null

    $incKern = @(
        "/I$repo\driver\kmd",
        "/I$repo\driver\shim\include",
        "/I$repo\driver\amdgpu-import",
        "/I$repo\third_party\linux-amdgpu",
        "/I$repo\driver\contract",
        "/I$repo\driver\contract\third_party",
        "/I$repo\driver\contract\uapi-shim",
        "/I$wdk\Include\$KitVersion\km",
        "/I$wdk\Include\$KitVersion\km\crt",
        "/I$wdk\Include\$KitVersion\shared",
        "/I$sdk\Include\$KitVersion\shared",
        "/I$sdk\Include\$KitVersion\um"
    )
    $kernFlags = @(
        '/nologo', '/c', '/TC', '/kernel', '/GS-', '/W4', '/WX', '/O2', '/Zp8', '/GF', '/Gy',
        '/wd4201', '/wd4214', '/we4013', '/we4020', '/we4024',
        '/DBC250_SHIM_KERNEL', '/DBC250_CONTRACT_KERNEL',
        '/D_AMD64_', '/DAMD64', '/D_WIN64', '/DWINNT=1', '/DNTDDI_VERSION=0x0A00000C',
        '/D_WIN32_WINNT=0x0A00', '/DNDEBUG'
    )

    $kernAfter = Join-Path $probeDir 'phoenix_dcn314_kernel_after_gfx.c'
    @'
#include <ntddk.h>
#include "bc250_gfx.h"
#include "phoenix_inventory_bridge.h"
#include "phoenix_caps_bridge.h"
#include "phoenix_submit_bridge.h"
#include "phoenix_submit_ib_bridge.h"
#include "phoenix_irq_bridge.h"
#include "phoenix_host_ops_bridge.h"
#include "wddm29_iommu_bridge.h"
#include "phoenix_power_bridge.h"
#include "phoenix_uma_probe_bridge.h"
#include "phoenix_dcn314_scanout.h"
#define BC250_PHX_DCN314_HOST_TRIAL 1
#include "phoenix_dcn314_trial.h"

C_ASSERT(sizeof(bool) == 1 && sizeof(((NagiPhxInventory *)0)->is_apu) == 1);

int bc250_phx_dcn314_probe_after(const BC250_IP_TABLE *tbl,
                                 const BC250_PHX_DCN314_PIPE_REGS *regs,
                                 uint64_t vramBase,
                                 uint64_t vramSize,
                                 BC250_PHX_DCN314_PLANE *outPlane);
int bc250_phx_dcn314_probe_after(const BC250_IP_TABLE *tbl,
                                 const BC250_PHX_DCN314_PIPE_REGS *regs,
                                 uint64_t vramBase,
                                 uint64_t vramSize,
                                 BC250_PHX_DCN314_PLANE *outPlane)
{
    uint32_t dmuSeg2 = 0u;
    uint32_t fwBytes = 0u;
    const uint8_t *fwSha = 0;
    if (!Bc250PhxDcn314ExtractDmuSeg2(tbl, &dmuSeg2)) {
        return 0;
    }
    if (!Bc250PhxFwManifestLookup("dcn_3_1_4_dmcub.bin", &fwBytes, &fwSha) || fwBytes == 0u || fwSha == 0) {
        return 0;
    }
    return Bc250PhxDcn314DecodePipe(regs, vramBase, vramSize, outPlane);
}
'@ | Set-Content -Encoding ascii $kernAfter
    & (Join-Path $bin 'cl.exe') @kernFlags @incKern "/Fo$Out\phoenix_dcn314_kernel_after_gfx.obj" $kernAfter
    if ($LASTEXITCODE -ne 0) { throw 'phoenix dcn314 scanout MSVC kernel compile-check (after bc250_gfx.h) failed' }

    $kernBefore = Join-Path $probeDir 'phoenix_dcn314_kernel_before_gfx.c'
    @'
#include "phoenix_dcn314_scanout.h"
#define BC250_PHX_DCN314_HOST_TRIAL 1
#include "phoenix_dcn314_trial.h"
#include "phoenix_uma_probe_bridge.h"
#include "phoenix_power_bridge.h"
#include "phoenix_host_ops_bridge.h"
#include "phoenix_inventory_bridge.h"
#include "phoenix_caps_bridge.h"
#include "phoenix_submit_bridge.h"
#include "phoenix_submit_ib_bridge.h"
#include "phoenix_irq_bridge.h"
#include "wddm29_iommu_bridge.h"
#include "bc250_gfx.h"
/* Verify bool stays real _Bool ((bool)2 == 1) and is not silently redefined to unsigned char by amdgpu.h. */
typedef char phx_dcn314_before_bool_ok[(sizeof(bool) == 1 && ((bool)2 == 1) && sizeof(((NagiPhxInventory *)0)->is_apu) == 1) ? 1 : -1];
int bc250_phx_dcn314_probe_before(const BC250_IP_TABLE *tbl,
                                  uint32_t pipe,
                                  uint32_t bar5Dwords,
                                  uint32_t *outRegOff);
int bc250_phx_dcn314_probe_before(const BC250_IP_TABLE *tbl,
                                  uint32_t pipe,
                                  uint32_t bar5Dwords,
                                  uint32_t *outRegOff)
{
    uint32_t dmuSeg2 = 0u;
    uint32_t mmhubSeg1 = 0u;
    uint32_t nb0 = 0u;
    uint32_t nb1 = 0u;
    uint32_t nb2 = 0u;
    if (!Bc250PhxDcn314ExtractDmuSeg2(tbl, &dmuSeg2) ||
        !Bc250PhxDcn314ExtractMmhubSeg1(tbl, &mmhubSeg1) ||
        !Bc250PhxDcn314ExtractNbioSegs(tbl, &nb0, &nb1) ||
        !Bc250PhxDcn314ExtractNbioSeg2(tbl, &nb2)) {
        return 0;
    }
    return Bc250PhxDcn314PipeRegOffset(dmuSeg2, pipe, BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL,
                                       bar5Dwords, outRegOff);
}
'@ | Set-Content -Encoding ascii $kernBefore
    & (Join-Path $bin 'cl.exe') @kernFlags @incKern "/Fo$Out\phoenix_dcn314_kernel_before_gfx.obj" $kernBefore
    if ($LASTEXITCODE -ne 0) { throw 'phoenix dcn314 scanout MSVC kernel compile-check (before bc250_gfx.h) failed' }

    $stdboolProbe = Join-Path $probeDir 'phoenix_dcn314_stdbool_first.c'
    @'
#include <stdbool.h>
#include "phoenix_dcn314_scanout.h"
#define BC250_PHX_DCN314_HOST_TRIAL 1
#include "phoenix_dcn314_trial.h"
#include "phoenix_uma_probe_bridge.h"
#include "phoenix_power_bridge.h"
#include "phoenix_host_ops_bridge.h"
#include "phoenix_inventory_bridge.h"
#include "phoenix_caps_bridge.h"
#include "phoenix_submit_bridge.h"
#include "phoenix_submit_ib_bridge.h"
#include "phoenix_irq_bridge.h"
#include "wddm29_iommu_bridge.h"
typedef char phx_dcn314_stdbool_ok[(sizeof(bool) == 1 && ((bool)2 == 1) && sizeof(((NagiPhxInventory *)0)->is_apu) == 1) ? 1 : -1];
bool bc250_phx_dcn314_stdbool_probe(const char *name);
bool bc250_phx_dcn314_stdbool_probe(const char *name)
{
    return Bc250PhxFwManifestLookup(name, 0, 0) != 0;
}
'@ | Set-Content -Encoding ascii $stdboolProbe
    $incUserAll = @(
        "/I$repo\driver\kmd",
        "/I$repo\driver\contract",
        "/I$repo\driver\contract\third_party",
        "/I$repo\driver\contract\uapi-shim",
        "/I$($msvc.FullName)\include",
        "/I$sdk\Include\$KitVersion\ucrt",
        "/I$sdk\Include\$KitVersion\um",
        "/I$sdk\Include\$KitVersion\shared"
    )
    & (Join-Path $bin 'cl.exe') /nologo /c /TC /W4 /WX /wd4201 /wd4127 /O2 @incUserAll `
        "/Fo$Out\phoenix_dcn314_stdbool_first_msvc.obj" $stdboolProbe
    if ($LASTEXITCODE -ne 0) { throw 'phoenix dcn314 scanout <stdbool.h>-first MSVC compile-check failed' }

    $clangKernFlags = @(
        '/nologo', '/c', '/TC', '/kernel', '/GS-', '/W4', '/WX', '/O2', '/Zp8',
        '-Wno-unused-function', '-Wno-microsoft-anon-tag', '-Wno-pragma-pack',
        '/DBC250_SHIM_KERNEL', '/DBC250_CONTRACT_KERNEL',
        '/D_AMD64_', '/DAMD64', '/D_WIN64', '/DWINNT=1', '/DNTDDI_VERSION=0x0A00000C',
        '/D_WIN32_WINNT=0x0A00', '/DNDEBUG'
    )
    $incClangKern = @(
        "/I$repo\driver\kmd",
        "/I$repo\driver\shim\include",
        "/I$repo\driver\amdgpu-import",
        "/I$repo\third_party\linux-amdgpu",
        "/I$repo\driver\contract",
        "/I$repo\driver\contract\third_party",
        "/I$repo\driver\contract\uapi-shim",
        "/imsvc$wdk\Include\$KitVersion\km",
        "/imsvc$wdk\Include\$KitVersion\km\crt",
        "/imsvc$wdk\Include\$KitVersion\shared",
        "/imsvc$sdk\Include\$KitVersion\shared",
        "/imsvc$sdk\Include\$KitVersion\um"
    )
    & $clang @clangKernFlags @incClangKern "/Fo$Out\phoenix_dcn314_clang_after_gfx.obj" $kernAfter
    if ($LASTEXITCODE -ne 0) { throw 'phoenix dcn314 scanout clang-cl kernel compile-check (after bc250_gfx.h) failed' }
    & $clang @clangKernFlags @incClangKern "/Fo$Out\phoenix_dcn314_clang_before_gfx.obj" $kernBefore
    if ($LASTEXITCODE -ne 0) { throw 'phoenix dcn314 scanout clang-cl kernel compile-check (before bc250_gfx.h) failed' }

    $incClangUser = @(
        "/I$repo\driver\kmd",
        "/I$repo\driver\contract",
        "/I$repo\driver\contract\third_party",
        "/I$repo\driver\contract\uapi-shim",
        "/imsvc$($msvc.FullName)\include",
        "/imsvc$sdk\Include\$KitVersion\ucrt",
        "/imsvc$sdk\Include\$KitVersion\um",
        "/imsvc$sdk\Include\$KitVersion\shared"
    )
    & $clang /nologo /c /TC /W4 /WX /clang:-Wall /clang:-Wextra /clang:-Wno-unused-function /O2 @incClangUser `
        "/Fo$Out\phoenix_dcn314_stdbool_first_clang.obj" $stdboolProbe
    if ($LASTEXITCODE -ne 0) { throw 'phoenix dcn314 scanout <stdbool.h>-first clang-cl compile-check failed' }
}

Exit-NativeTest "$Out\phoenix_dcn314_scanout_test.exe"
