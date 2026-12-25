# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = "$Root\scratch\build\phoenix-power-bridge",
    [string]$Kits = "$Root\toolchain\nuget",
    [string]$KitVersion = '10.0.26100.0',
    [switch]$AllowD1D2State,
    [switch]$MapHibernateToD3,
    [switch]$AllowResumeWhenPoisoned,
    [switch]$AllowTdrInD3,
    [switch]$SkipS0ixPowerVerify,
    [switch]$AllowWorkDuringIommu,
    [switch]$ClearD3FenceOnFail,
    [switch]$AllowGcMmioInGfxOff,
    [switch]$SkipSyncStartedCheck,
    [switch]$AllowGcMmioWhenPoisoned
)
# Host control of phoenix_power_bridge.h: pure-C WDDM power/TDR coordinator for
# Phoenix (GC 11.0.1 / SMU 13.0.4) adapters.
# Also compile-checks under isolated WDK /kernel /Zp8 flags (both MSVC cl.exe and
# clang-cl) in both include orders with bc250_gfx.h and all sibling Phoenix/WDDM29
# bridges (including phoenix_submit_bridge.h and phoenix_submit_ib_bridge.h),
# asserting exact <wdm.h> DEVICE_POWER_STATE and POWER_ACTION parity, real _Bool
# preservation ((bool)2 == 1), and <stdbool.h>-first compatibility.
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

$h = Get-Content "$repo\driver\kmd\phoenix_power_bridge.h" -Raw
if ($AllowD1D2State) {
    $h = Edit-Count $h 'if (DevicePowerState == BC250_PHX_POWER_DEVICE_D1 ||' 'if (0 && (DevicePowerState == BC250_PHX_POWER_DEVICE_D1 ||' 1 'AllowD1D2State-open'
    $h = Edit-Count $h 'DevicePowerState == BC250_PHX_POWER_DEVICE_D2)' 'DevicePowerState == BC250_PHX_POWER_DEVICE_D2))' 1 'AllowD1D2State-close'
}
if ($MapHibernateToD3) {
    $h = Edit-Count $h 'BC250_PHX_POWER_OP_ORDER_HIBERNATE,
            BC250_PHX_POWER_PHASE_HIBERNATE,' 'BC250_PHX_POWER_OP_ORDER_D3,
            BC250_PHX_POWER_PHASE_D3,' 1 'MapHibernateToD3'
}
if ($AllowResumeWhenPoisoned) {
    $h = Edit-Count $h 'if (State->Phase == BC250_PHX_POWER_PHASE_D3 ||
            State->Phase == BC250_PHX_POWER_PHASE_HIBERNATE)
        {
            if (Bc250PhxPowerIsPoisoned(State)) {
                return BC250_PHX_POWER_ERR_REBIND_FORBIDDEN;
            }' 'if (State->Phase == BC250_PHX_POWER_PHASE_D3 ||
            State->Phase == BC250_PHX_POWER_PHASE_HIBERNATE)
        {
            if (0) {
                return BC250_PHX_POWER_ERR_REBIND_FORBIDDEN;
            }' 1 'AllowResumeWhenPoisoned'
}
if ($AllowTdrInD3) {
    $h = Edit-Count $h 'if (Bc250PhxPowerIsHwAccessLost(State)) {
        return BC250_PHX_POWER_ERR_HW_ACCESS_LOST;
    }
    if (State->Phase == BC250_PHX_POWER_PHASE_STOPPED ||' 'if (0) {
        return BC250_PHX_POWER_ERR_HW_ACCESS_LOST;
    }
    if (State->Phase == BC250_PHX_POWER_PHASE_STOPPED ||' 1 'AllowTdrInD3'
}
if ($SkipS0ixPowerVerify) {
    $h = Edit-Count $h '/* nagi_phx_order_modern_standby_exit() sets GFX_POWER_UNKNOWN until POWER_ON is re-verified. */
            if (PowerOnVerified != 0 && (!hasStatus || statusGfx == NAGI_PHX_GFX_POWER_ON)) {
                State->Phase = BC250_PHX_POWER_PHASE_ACTIVE_ON;
            } else {
                State->Phase = BC250_PHX_POWER_PHASE_POWER_UNKNOWN;
            }' '/* negative control: skip POWER_ON verify on S0ix exit */
            (void)PowerOnVerified;
            State->Phase = BC250_PHX_POWER_PHASE_ACTIVE_ON;' 1 'SkipS0ixPowerVerify'
}
if ($AllowWorkDuringIommu) {
    $h = Edit-Count $h 'if (IommuExclusiveActive != 0) {
        return BC250_PHX_POWER_ERR_IOMMU_BUSY;
    }

    if (DevicePowerState == BC250_PHX_POWER_DEVICE_D0) {' '(void)IommuExclusiveActive;
    if (0) {
        return BC250_PHX_POWER_ERR_IOMMU_BUSY;
    }

    if (DevicePowerState == BC250_PHX_POWER_DEVICE_D0) {' 1 'AllowWorkDuringIommu'
}
if ($ClearD3FenceOnFail) {
    $h = Edit-Count $h '/* ADR 0022: nagi_phx_order_d3() ALWAYS arms the D3 zero-MMIO fence even on error. */
        if (statusLostHib) {
            State->Phase = BC250_PHX_POWER_PHASE_HIBERNATE;
            State->HwAccessLostFence = BC250_PHX_FENCE_HIBERNATE;
        } else {
            State->Phase = BC250_PHX_POWER_PHASE_D3;
            State->HwAccessLostFence = BC250_PHX_FENCE_D3;
        }' '/* negative control: clear D3 fence on failure */
        if (Succeeded != 0) {
            State->Phase = statusLostHib ? BC250_PHX_POWER_PHASE_HIBERNATE : BC250_PHX_POWER_PHASE_D3;
            State->HwAccessLostFence = statusLostHib ? BC250_PHX_FENCE_HIBERNATE : BC250_PHX_FENCE_D3;
        } else {
            State->Phase = prior;
        }' 1 'ClearD3FenceOnFail'
}
if ($AllowGcMmioInGfxOff) {
    $h = Edit-Count $h 'return (State->Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON) ? 1 : 0;' 'return (State->Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON || State->Phase == BC250_PHX_POWER_PHASE_ACTIVE_GFXOFF) ? 1 : 0;' 1 'AllowGcMmioInGfxOff'
}
if ($SkipSyncStartedCheck) {
    $h = Edit-Count $h '} else if (!Status->started) {' '} else if (0 && !Status->started) {' 1 'SkipSyncStartedCheck'
}
if ($AllowGcMmioWhenPoisoned) {
    $h = Edit-Count $h 'if (State->InTransition != 0u || State->Trapped != 0u || Bc250PhxPowerIsPoisoned(State)) {
        return 0;
    }
    return (State->Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON) ? 1 : 0;' 'if (State->InTransition != 0u || State->Trapped != 0u) {
        return 0;
    }
    return (State->Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON) ? 1 : 0;' 1 'AllowGcMmioWhenPoisoned'
}
# Normalize relative include only in the staged negative-control copy inside $Out.
$hStaged = $h.Replace('#include "../phoenix/include/nagi_phoenix_api.h"', '#include "nagi_phoenix_api.h"')
[IO.File]::WriteAllText((Join-Path $Out 'phoenix_power_bridge.h'), $hStaged)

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
    "/Fo$Out\" "/Fe$Out\phoenix_power_bridge_test.exe" `
    "$PSScriptRoot\phoenix_power_bridge_test.c" `
    /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if ($LASTEXITCODE -ne 0) { throw 'phoenix power bridge host build failed' }

if (-not ($AllowD1D2State -or $MapHibernateToD3 -or $AllowResumeWhenPoisoned -or $AllowTdrInD3 -or $SkipS0ixPowerVerify -or $AllowWorkDuringIommu -or $ClearD3FenceOnFail -or $AllowGcMmioInGfxOff -or $SkipSyncStartedCheck -or $AllowGcMmioWhenPoisoned)) {
    # Put probe TUs in a separate subdirectory so MSVC/clang-cl never picks up the
    # staged $Out\phoenix_power_bridge.h; omit /I driver\phoenix\include so the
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

    $kernAfter = Join-Path $probeDir 'phoenix_power_kernel_after_gfx.c'
    @'
#include <wdm.h>
#include "bc250_gfx.h"
#include "phoenix_inventory_bridge.h"
#include "phoenix_caps_bridge.h"
#include "phoenix_submit_bridge.h"
#include "phoenix_submit_ib_bridge.h"
#include "phoenix_irq_bridge.h"
#include "phoenix_host_ops_bridge.h"
#include "wddm29_iommu_bridge.h"
#include "phoenix_power_bridge.h"

C_ASSERT(sizeof(bool) == 1 && sizeof(((NagiPhxInventory *)0)->is_apu) == 1);
C_ASSERT(BC250_PHX_POWER_DEVICE_UNSPECIFIED == (unsigned)PowerDeviceUnspecified);
C_ASSERT(BC250_PHX_POWER_DEVICE_D0 == (unsigned)PowerDeviceD0);
C_ASSERT(BC250_PHX_POWER_DEVICE_D1 == (unsigned)PowerDeviceD1);
C_ASSERT(BC250_PHX_POWER_DEVICE_D2 == (unsigned)PowerDeviceD2);
C_ASSERT(BC250_PHX_POWER_DEVICE_D3 == (unsigned)PowerDeviceD3);
C_ASSERT(BC250_PHX_POWER_DEVICE_MAXIMUM == (unsigned)PowerDeviceMaximum);
C_ASSERT(BC250_PHX_POWER_ACTION_NONE == (unsigned)PowerActionNone);
C_ASSERT(BC250_PHX_POWER_ACTION_RESERVED == (unsigned)PowerActionReserved);
C_ASSERT(BC250_PHX_POWER_ACTION_SLEEP == (unsigned)PowerActionSleep);
C_ASSERT(BC250_PHX_POWER_ACTION_HIBERNATE == (unsigned)PowerActionHibernate);
C_ASSERT(BC250_PHX_POWER_ACTION_SHUTDOWN == (unsigned)PowerActionShutdown);
C_ASSERT(BC250_PHX_POWER_ACTION_SHUTDOWN_RESET == (unsigned)PowerActionShutdownReset);
C_ASSERT(BC250_PHX_POWER_ACTION_SHUTDOWN_OFF == (unsigned)PowerActionShutdownOff);
C_ASSERT(BC250_PHX_POWER_ACTION_WARM_EJECT == (unsigned)PowerActionWarmEject);
C_ASSERT(BC250_PHX_POWER_ACTION_DISPLAY_OFF == (unsigned)PowerActionDisplayOff);

int bc250_phx_power_probe_after(BC250_PHX_POWER_STATE *st,
                                const BC250_WDDM29_IOMMU_STATE *iommu,
                                DEVICE_POWER_STATE devState,
                                POWER_ACTION action,
                                BC250_PHX_POWER_PLAN *plan);
int bc250_phx_power_probe_after(BC250_PHX_POWER_STATE *st,
                                const BC250_WDDM29_IOMMU_STATE *iommu,
                                DEVICE_POWER_STATE devState,
                                POWER_ACTION action,
                                BC250_PHX_POWER_PLAN *plan)
{
    int excl = (iommu != 0 && iommu->State != BC250_WDDM29_EXCL_NORMAL) ? 1 : 0;
    return Bc250PhxPowerBeginSetPowerState(st, (uint32_t)devState, (uint32_t)action, excl, plan);
}
'@ | Set-Content -Encoding ascii $kernAfter
    & (Join-Path $bin 'cl.exe') @kernFlags @incKern "/Fo$Out\phoenix_power_kernel_after_gfx.obj" $kernAfter
    if ($LASTEXITCODE -ne 0) { throw 'phoenix power bridge kernel compile-check (after bc250_gfx.h) failed' }

    $kernBefore = Join-Path $probeDir 'phoenix_power_kernel_before_gfx.c'
    @'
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
typedef char phx_power_before_bool_ok[(sizeof(bool) == 1 && ((bool)2 == 1) && sizeof(((NagiPhxInventory *)0)->is_apu) == 1) ? 1 : -1];
int bc250_phx_power_probe_before(BC250_PHX_POWER_STATE *st, BC250_PHX_POWER_PLAN *plan);
int bc250_phx_power_probe_before(BC250_PHX_POWER_STATE *st, BC250_PHX_POWER_PLAN *plan)
{
    return Bc250PhxPowerBeginAdapterReset(st, 0, plan);
}
'@ | Set-Content -Encoding ascii $kernBefore
    & (Join-Path $bin 'cl.exe') @kernFlags @incKern "/Fo$Out\phoenix_power_kernel_before_gfx.obj" $kernBefore
    if ($LASTEXITCODE -ne 0) { throw 'phoenix power bridge kernel compile-check (before bc250_gfx.h) failed' }

    $stdboolProbe = Join-Path $probeDir 'phoenix_power_stdbool_first.c'
    @'
#include <stdbool.h>
#include "phoenix_power_bridge.h"
#include "phoenix_host_ops_bridge.h"
#include "phoenix_inventory_bridge.h"
#include "phoenix_caps_bridge.h"
#include "phoenix_submit_bridge.h"
#include "phoenix_submit_ib_bridge.h"
#include "phoenix_irq_bridge.h"
#include "wddm29_iommu_bridge.h"
typedef char phx_power_stdbool_ok[(sizeof(bool) == 1 && ((bool)2 == 1) && sizeof(((NagiPhxInventory *)0)->is_apu) == 1) ? 1 : -1];
bool bc250_phx_power_stdbool_probe(const BC250_PHX_POWER_STATE *st);
bool bc250_phx_power_stdbool_probe(const BC250_PHX_POWER_STATE *st)
{
    return Bc250PhxPowerAllowGcMmio(st) != 0;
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
        "/Fo$Out\phoenix_power_stdbool_first_msvc.obj" $stdboolProbe
    if ($LASTEXITCODE -ne 0) { throw 'phoenix power bridge <stdbool.h>-first MSVC compile-check failed' }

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
    & $clang @clangKernFlags @incClangKern "/Fo$Out\phoenix_power_clang_after_gfx.obj" $kernAfter
    if ($LASTEXITCODE -ne 0) { throw 'phoenix power bridge clang-cl kernel compile-check (after bc250_gfx.h) failed' }
    & $clang @clangKernFlags @incClangKern "/Fo$Out\phoenix_power_clang_before_gfx.obj" $kernBefore
    if ($LASTEXITCODE -ne 0) { throw 'phoenix power bridge clang-cl kernel compile-check (before bc250_gfx.h) failed' }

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
        "/Fo$Out\phoenix_power_stdbool_first_clang.obj" $stdboolProbe
    if ($LASTEXITCODE -ne 0) { throw 'phoenix power bridge <stdbool.h>-first clang-cl compile-check failed' }
}

. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\phoenix_power_bridge_test.exe"
