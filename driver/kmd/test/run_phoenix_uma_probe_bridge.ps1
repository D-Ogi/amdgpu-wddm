# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = "$Root\scratch\build\phoenix-uma-probe-bridge",
    [string]$Kits = "$Root\toolchain\nuget",
    [string]$KitVersion = '10.0.26100.0',
    [switch]$SkipMemsizeCheck,
    [switch]$AllowOsRamOverlap,
    [switch]$SkipBar0ClampOnRebar,
    [switch]$IgnoreReservedRange,
    [switch]$AllowSameMidHiPage,
    [switch]$AdmitOnAliasMismatch,
    [switch]$AdmitOnAboveBar0Fail,
    [switch]$IgnoreTopReservedHighRange
)
# Host control of phoenix_uma_probe_bridge.h: pure-C Phoenix M4 5-step
# FB_OFFSET << 24 UMA carve-out CPU-visibility probe contract and 3-segment vs
# 4-segment verdict evaluator.
# Also compile-checks under isolated WDK /kernel /Zp8 flags (both MSVC cl.exe and
# clang-cl) in both include orders with bc250_gfx.h and all sibling Phoenix/WDDM29
# bridges, asserting PHYSICAL_MEMORY_RANGE ABI parity, real _Bool preservation
# ((bool)2 == 1), and <stdbool.h>-first compatibility without /I driver\phoenix\include.
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$env:TEMP = Join-Path $Root 'scratch\tmp'
$env:TMP = $env:TEMP
$env:INCLUDE = ''
$env:LIB = ''
New-Item -ItemType Directory -Force $Out, $env:TEMP | Out-Null

function Edit-Count([string]$text, [string]$old, [string]$new, [int]$expected, [string]$label) {
    $normText = $text.Replace("`r`n", "`n")
    $normOld = $old.Replace("`r`n", "`n")
    $normNew = $new.Replace("`r`n", "`n")
    $hits = ([regex]::Matches($normText, [regex]::Escape($normOld))).Count
    if ($hits -ne $expected) { throw "negative control ($label): expected $expected match(es), got $hits" }
    return $normText.Replace($normOld, $normNew)
}

$h = Get-Content "$repo\driver\kmd\phoenix_uma_probe_bridge.h" -Raw
if ($SkipMemsizeCheck) {
    $h = Edit-Count $h 'if ((uint64_t)vramLen != memsizeBytes) {' '(void)memsizeBytes; if (0) {' 1 'SkipMemsizeCheck'
}
if ($AllowOsRamOverlap) {
    $h = Edit-Count $h 'if (Bc250PhxUmaU64RangesOverlap((uint64_t)vramPhys, (uint64_t)vramLen, osBase, osLen) ||' 'if (0 && (Bc250PhxUmaU64RangesOverlap((uint64_t)vramPhys, (uint64_t)vramLen, osBase, osLen) ||' 1 'AllowOsRamOverlap-open'
    $h = Edit-Count $h 'Bc250PhxUmaU64RangesOverlap(Input->Bar0Physical, Input->Bar0Length, osBase, osLen))' 'Bc250PhxUmaU64RangesOverlap(Input->Bar0Physical, Input->Bar0Length, osBase, osLen)))' 1 'AllowOsRamOverlap-close'
}
if ($SkipBar0ClampOnRebar) {
    $h = Edit-Count $h 'loWindowEnd = (effBar0Len < usableEnd) ? effBar0Len : usableEnd;' 'loWindowEnd = Geo->Bar0Length;' 1 'SkipBar0ClampOnRebar'
}
if ($IgnoreReservedRange) {
    $h = Edit-Count $h 'for (i = 0u; i < ReservedCount; ++i) {
        uint64_t rStart = ReservedRanges[i].start;
        uint64_t rSize = ReservedRanges[i].size;
        if (Bc250PhxUmaU64RangesOverlap(mcAddr, BC250_PHX_UMA_PAGE_BYTES, rStart, rSize) ||' '(void)mcAddr; (void)physAddr; (void)bar0Addr; (void)ReservedRanges; (void)ReservedCount; for (i = 0u; i < 0u; ++i) {
        uint64_t rStart = ReservedRanges[i].start;
        uint64_t rSize = ReservedRanges[i].size;
        if (Bc250PhxUmaU64RangesOverlap(mcAddr, BC250_PHX_UMA_PAGE_BYTES, rStart, rSize) ||' 1 'IgnoreReservedRange'
}
if ($AllowSameMidHiPage) {
    $h = Edit-Count $h 'if (!Bc250PhxUmaPickProbeOffset(Geo, aboveStart, offHi,
                                        prefMid, 0, ReservedRanges, ReservedCount, &offMid))
        {
            return BC250_PHX_UMA_ERR_NO_FREE_PAGE;
        }
        if (offHi <= offMid) {
            return BC250_PHX_UMA_ERR_NO_FREE_PAGE;
        }' '(void)prefMid; offMid = offHi; if (0) {' 1 'AllowSameMidHiPage-a'
    $h = Edit-Count $h '        OutPlan->RequiresAboveBar0Probe = 1u;' '        } OutPlan->RequiresAboveBar0Probe = 1u;' 1 'AllowSameMidHiPage-b'
}
if ($AdmitOnAliasMismatch) {
    $h = Edit-Count $h 'if (Results->AliasReadback != Plan->CanaryAlias) {' 'if (0) {' 1 'AdmitOnAliasMismatch'
}
if ($AdmitOnAboveBar0Fail) {
    $h = Edit-Count $h 'if (Results->HiGpuToCpuOk == 0u || Results->HiGpuToCpuReadback != Plan->CanaryGpuToCpu) {' 'if (0) {' 1 'AdmitOnAboveBar0Fail'
}
if ($IgnoreTopReservedHighRange) {
    $h = Edit-Count $h 'if (Bc250PhxUmaIntersectWindow(winBase, winLen, rStart, rSize, &relStart, &relEnd) &&
                relEnd > halfVram)' '(void)winBase; (void)winLen; (void)relStart; (void)relEnd; (void)halfVram; if (0)' 1 'IgnoreTopReservedHighRange'
}
# Normalize relative include only in the staged negative-control copy inside $Out.
$hStaged = $h.Replace('#include "../phoenix/include/nagi_phoenix_api.h"', '#include "nagi_phoenix_api.h"')
[IO.File]::WriteAllText((Join-Path $Out 'phoenix_uma_probe_bridge.h'), $hStaged)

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
    "/I$($msvc.FullName)\include",
    "/I$sdk\Include\$KitVersion\ucrt",
    "/I$sdk\Include\$KitVersion\um",
    "/I$sdk\Include\$KitVersion\shared"
)

& (Join-Path $bin 'cl.exe') /nologo /TC /W4 /WX /wd4201 /wd4127 /O2 /MT @incUser `
    "/Fo$Out\" "/Fe$Out\phoenix_uma_probe_bridge_test.exe" `
    "$PSScriptRoot\phoenix_uma_probe_bridge_test.c" `
    /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if ($LASTEXITCODE -ne 0) { throw 'phoenix uma probe bridge host build failed' }

if (-not ($SkipMemsizeCheck -or $AllowOsRamOverlap -or $SkipBar0ClampOnRebar -or $IgnoreReservedRange -or $AllowSameMidHiPage -or $AdmitOnAliasMismatch -or $AdmitOnAboveBar0Fail -or $IgnoreTopReservedHighRange)) {
    # Put probe TUs in a separate subdirectory so MSVC/clang-cl never picks up the
    # staged $Out\phoenix_uma_probe_bridge.h; omit /I driver\phoenix\include so the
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

    $kernAfter = Join-Path $probeDir 'phoenix_uma_probe_kernel_after_gfx.c'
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

C_ASSERT(sizeof(bool) == 1 && sizeof(((NagiPhxInventory *)0)->is_apu) == 1);
C_ASSERT(sizeof(BC250_PHX_UMA_OS_RANGE) == sizeof(PHYSICAL_MEMORY_RANGE));
C_ASSERT(FIELD_OFFSET(BC250_PHX_UMA_OS_RANGE, BaseAddress) == FIELD_OFFSET(PHYSICAL_MEMORY_RANGE, BaseAddress));
C_ASSERT(FIELD_OFFSET(BC250_PHX_UMA_OS_RANGE, NumberOfBytes) == FIELD_OFFSET(PHYSICAL_MEMORY_RANGE, NumberOfBytes));
C_ASSERT(sizeof(((PHYSICAL_MEMORY_RANGE *)0)->BaseAddress) == sizeof(uint64_t));
C_ASSERT(sizeof(((PHYSICAL_MEMORY_RANGE *)0)->NumberOfBytes) == sizeof(uint64_t));

int bc250_phx_uma_probe_after(const BC250_PHX_UMA_GEO_INPUT *in,
                              const BC250_PHX_UMA_OS_RANGE *os,
                              uint32_t osCount,
                              BC250_PHX_UMA_GEOMETRY *geo);
int bc250_phx_uma_probe_after(const BC250_PHX_UMA_GEO_INPUT *in,
                              const BC250_PHX_UMA_OS_RANGE *os,
                              uint32_t osCount,
                              BC250_PHX_UMA_GEOMETRY *geo)
{
    return Bc250PhxUmaValidateGeometry(in, os, osCount, geo);
}
'@ | Set-Content -Encoding ascii $kernAfter
    & (Join-Path $bin 'cl.exe') @kernFlags @incKern "/Fo$Out\phoenix_uma_probe_kernel_after_gfx.obj" $kernAfter
    if ($LASTEXITCODE -ne 0) { throw 'phoenix uma probe bridge kernel compile-check (after bc250_gfx.h) failed' }

    $kernBefore = Join-Path $probeDir 'phoenix_uma_probe_kernel_before_gfx.c'
    @'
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
typedef char phx_uma_before_bool_ok[(sizeof(bool) == 1 && ((bool)2 == 1) && sizeof(((NagiPhxInventory *)0)->is_apu) == 1) ? 1 : -1];
int bc250_phx_uma_probe_before(const BC250_PHX_UMA_GEOMETRY *geo,
                               const NagiPhxInventory *inv,
                               BC250_PHX_UMA_PROBE_PLAN *plan);
int bc250_phx_uma_probe_before(const BC250_PHX_UMA_GEOMETRY *geo,
                               const NagiPhxInventory *inv,
                               BC250_PHX_UMA_PROBE_PLAN *plan)
{
    return Bc250PhxUmaPlanProbePagesFromInventory(geo, inv, plan);
}
'@ | Set-Content -Encoding ascii $kernBefore
    & (Join-Path $bin 'cl.exe') @kernFlags @incKern "/Fo$Out\phoenix_uma_probe_kernel_before_gfx.obj" $kernBefore
    if ($LASTEXITCODE -ne 0) { throw 'phoenix uma probe bridge kernel compile-check (before bc250_gfx.h) failed' }

    $stdboolProbe = Join-Path $probeDir 'phoenix_uma_probe_stdbool_first.c'
    @'
#include <stdbool.h>
#include "phoenix_uma_probe_bridge.h"
#include "phoenix_power_bridge.h"
#include "phoenix_host_ops_bridge.h"
#include "phoenix_inventory_bridge.h"
#include "phoenix_caps_bridge.h"
#include "phoenix_submit_bridge.h"
#include "phoenix_submit_ib_bridge.h"
#include "phoenix_irq_bridge.h"
#include "wddm29_iommu_bridge.h"
typedef char phx_uma_stdbool_ok[(sizeof(bool) == 1 && ((bool)2 == 1) && sizeof(((NagiPhxInventory *)0)->is_apu) == 1) ? 1 : -1];
bool bc250_phx_uma_stdbool_probe(const BC250_PHX_UMA_GEOMETRY *geo);
bool bc250_phx_uma_stdbool_probe(const BC250_PHX_UMA_GEOMETRY *geo)
{
    return Bc250PhxUmaGeoSelfValid(geo) != 0;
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
        "/Fo$Out\phoenix_uma_probe_stdbool_first_msvc.obj" $stdboolProbe
    if ($LASTEXITCODE -ne 0) { throw 'phoenix uma probe bridge <stdbool.h>-first MSVC compile-check failed' }

    $llvmDir = Get-ChildItem (Join-Path $Root 'toolchain') -Directory -Filter 'llvm-*-win64' -ErrorAction SilentlyContinue |
        Sort-Object Name | Select-Object -Last 1
    if (-not $llvmDir) { throw 'clang-cl toolchain directory (llvm-*-win64) not found' }
    $clang = Join-Path $llvmDir.FullName 'bin\clang-cl.exe'
    if (-not (Test-Path $clang)) { throw "clang-cl.exe not found at $clang" }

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
    & $clang @clangKernFlags @incClangKern "/Fo$Out\phoenix_uma_probe_clang_after_gfx.obj" $kernAfter
    if ($LASTEXITCODE -ne 0) { throw 'phoenix uma probe bridge clang-cl kernel compile-check (after bc250_gfx.h) failed' }
    & $clang @clangKernFlags @incClangKern "/Fo$Out\phoenix_uma_probe_clang_before_gfx.obj" $kernBefore
    if ($LASTEXITCODE -ne 0) { throw 'phoenix uma probe bridge clang-cl kernel compile-check (before bc250_gfx.h) failed' }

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
        "/Fo$Out\phoenix_uma_probe_stdbool_first_clang.obj" $stdboolProbe
    if ($LASTEXITCODE -ne 0) { throw 'phoenix uma probe bridge <stdbool.h>-first clang-cl compile-check failed' }
}

. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\phoenix_uma_probe_bridge_test.exe"
