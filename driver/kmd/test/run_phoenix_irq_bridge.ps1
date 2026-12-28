# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = "$Root\scratch\build\phoenix-irq-bridge",
    [string]$Kits = "$Root\toolchain\nuget",
    [string]$KitVersion = '10.0.26100.0',
    [switch]$IdentityQueueToNode,
    [switch]$DropFaultMask,
    [switch]$StopOnMoreData,
    [switch]$IgnoreStaleEpoch,
    [switch]$SkipDesyncCheck
)
# Host control of phoenix_irq_bridge.h: IH 6.0 DPC drain stats + per-queue fence snapshots
# -> WDDM node completion queues + fault/desync routing.
# Also compile-checks ALL 4 Phoenix KMD bridge headers together under isolated WDK /kernel /Zp8
# flags (both MSVC cl.exe and clang-cl) alongside bc250_gfx.h in both include orders, plus a
# <stdbool.h>-first user-mode C probe under both MSVC and clang-cl.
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

$h = Get-Content "$repo\driver\kmd\phoenix_irq_bridge.h" -Raw
if ($IdentityQueueToNode) {
    $h = Edit-Count $h '(void)Bc250PhxQueueTypeToWddmNode(q, &wddmNode);' 'wddmNode = q;' 3 'IdentityQueueToNode'
}
if ($DropFaultMask) {
    $h = Edit-Count $h 'OutResult->FaultMask = Bc250PhxIrqClassifyFaults(DrainStats);' 'OutResult->FaultMask = 0u;' 1 'DropFaultMask'
}
if ($StopOnMoreData) {
    $h = Edit-Count $h 'OutResult->MoreDataQueueMask |= (1u << q);' 'OutResult->MoreDataQueueMask |= (1u << q); break;' 1 'StopOnMoreData'
}
if ($IgnoreStaleEpoch) {
    $h = Edit-Count $h 'ObservedEpochs[wddmNode],' 'bridge->ResetEpoch,' 1 'IgnoreStaleEpoch'
}
if ($SkipDesyncCheck) {
    $h = Edit-Count $h 'submittedSeq != bridge->LastIssuedSeq)' '0)' 1 'SkipDesyncCheck'
}
[IO.File]::WriteAllText((Join-Path $Out 'phoenix_irq_bridge.h'), $h)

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
    "/I$repo\driver\contract",
    "/I$repo\driver\contract\third_party",
    "/I$repo\driver\contract\uapi-shim",
    "/I$($msvc.FullName)\include",
    "/I$sdk\Include\$KitVersion\ucrt",
    "/I$sdk\Include\$KitVersion\um",
    "/I$sdk\Include\$KitVersion\shared"
)

& (Join-Path $bin 'cl.exe') /nologo /TC /W4 /WX /wd4201 /wd4127 /O2 /MT @incUser `
    "/Fo$Out\" "/Fe$Out\phoenix_irq_bridge_test.exe" `
    "$PSScriptRoot\phoenix_irq_bridge_test.c" `
    /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if ($LASTEXITCODE -ne 0) { throw 'phoenix irq bridge host build failed' }

if (-not ($IdentityQueueToNode -or $DropFaultMask -or $StopOnMoreData -or $IgnoreStaleEpoch -or $SkipDesyncCheck)) {
    $incKern = @(
        "/I$Out",
        "/I$repo\driver\kmd",
        "/I$repo\driver\shim\include",
        "/I$repo\driver\amdgpu-import",
        "/I$repo\third_party\linux-amdgpu",
        "/I$repo\driver\phoenix\include",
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

    $kernAfter = Join-Path $Out 'phoenix_all_bridges_kernel_after_gfx.c'
    @'
#include "bc250_gfx.h"
#include "phoenix_inventory_bridge.h"
#include "phoenix_caps_bridge.h"
#include "phoenix_irq_bridge.h"
typedef char phx_all_after_bool_ok[(sizeof(bool) == 1 && sizeof(((NagiPhxInventory *)0)->is_apu) == 1) ? 1 : -1];
int bc250_phx_all_probe_after(uint64_t adapterId,
                              const uint64_t epochs[BC250_PHX_IRQ_QUEUE_COUNT],
                              BC250_PHX_QUEUE_BRIDGE *const bridges[BC250_PHX_IRQ_QUEUE_COUNT],
                              const NagiPhxIrqDrainStats *st,
                              const BC250_PHX_QUEUE_FENCE_SNAPSHOT *snap,
                              BC250_PHX_COMPLETION_EVENT *ev,
                              uint32_t maxEv,
                              BC250_PHX_IRQ_DPC_RESULT *res);
int bc250_phx_all_probe_after(uint64_t adapterId,
                              const uint64_t epochs[BC250_PHX_IRQ_QUEUE_COUNT],
                              BC250_PHX_QUEUE_BRIDGE *const bridges[BC250_PHX_IRQ_QUEUE_COUNT],
                              const NagiPhxIrqDrainStats *st,
                              const BC250_PHX_QUEUE_FENCE_SNAPSHOT *snap,
                              BC250_PHX_COMPLETION_EVENT *ev,
                              uint32_t maxEv,
                              BC250_PHX_IRQ_DPC_RESULT *res)
{
    uint32_t cnt = 0u, more = 0u;
    int rc = Bc250PhxIrqProcessDpc(adapterId, epochs, bridges, st, snap, ev, maxEv, res);
    if (rc == BC250_PHX_IRQ_OK && res->MoreDataQueueMask != 0u) {
        (void)Bc250PhxIrqDrainPending(bridges, ev, maxEv, &cnt, &more);
    }
    return rc;
}
'@ | Set-Content -Encoding ascii $kernAfter
    & (Join-Path $bin 'cl.exe') @kernFlags @incKern "/Fo$Out\phoenix_all_bridges_kernel_after_gfx.obj" $kernAfter
    if ($LASTEXITCODE -ne 0) { throw 'phoenix irq bridge kernel compile-check (after bc250_gfx.h) failed' }

    $kernBefore = Join-Path $Out 'phoenix_all_bridges_kernel_before_gfx.c'
    @'
#include "phoenix_inventory_bridge.h"
#include "phoenix_caps_bridge.h"
#include "phoenix_irq_bridge.h"
#include "bc250_gfx.h"
typedef char phx_all_before_bool_ok[(sizeof(bool) == 1 && sizeof(((NagiPhxInventory *)0)->is_apu) == 1) ? 1 : -1];
int bc250_phx_all_probe_before(BC250_PHX_QUEUE_BRIDGE *const bridges[BC250_PHX_IRQ_QUEUE_COUNT],
                               BC250_PHX_COMPLETION_EVENT *ev,
                               uint32_t maxEv,
                               uint32_t *outCnt,
                               uint32_t *outMore);
int bc250_phx_all_probe_before(BC250_PHX_QUEUE_BRIDGE *const bridges[BC250_PHX_IRQ_QUEUE_COUNT],
                               BC250_PHX_COMPLETION_EVENT *ev,
                               uint32_t maxEv,
                               uint32_t *outCnt,
                               uint32_t *outMore)
{
    return Bc250PhxIrqDrainPending(bridges, ev, maxEv, outCnt, outMore);
}
'@ | Set-Content -Encoding ascii $kernBefore
    & (Join-Path $bin 'cl.exe') @kernFlags @incKern "/Fo$Out\phoenix_all_bridges_kernel_before_gfx.obj" $kernBefore
    if ($LASTEXITCODE -ne 0) { throw 'phoenix irq bridge kernel compile-check (before bc250_gfx.h) failed' }

    # Verify <stdbool.h>-first C TU compiles cleanly across all 4 Phoenix bridge headers!
    $stdboolProbe = Join-Path $Out 'phoenix_all_bridges_stdbool_first.c'
    @'
#include <stdbool.h>
#include "phoenix_inventory_bridge.h"
#include "phoenix_caps_bridge.h"
#include "phoenix_irq_bridge.h"
typedef char phx_stdbool_first_ok[(sizeof(bool) == 1 && sizeof(((NagiPhxInventory *)0)->is_apu) == 1) ? 1 : -1];
bool bc250_phx_stdbool_probe(const NagiPhxIrqDrainStats *st);
bool bc250_phx_stdbool_probe(const NagiPhxIrqDrainStats *st)
{
    return Bc250PhxIrqClassifyFaults(st) != 0u;
}
'@ | Set-Content -Encoding ascii $stdboolProbe
    & (Join-Path $bin 'cl.exe') /nologo /c /TC /W4 /WX /wd4201 /wd4127 /O2 @incUser `
        "/Fo$Out\phoenix_all_bridges_stdbool_first_msvc.obj" $stdboolProbe
    if ($LASTEXITCODE -ne 0) { throw 'phoenix irq bridge <stdbool.h>-first MSVC compile-check failed' }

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
        "/I$Out",
        "/I$repo\driver\kmd",
        "/I$repo\driver\shim\include",
        "/I$repo\driver\amdgpu-import",
        "/I$repo\third_party\linux-amdgpu",
        "/I$repo\driver\phoenix\include",
        "/I$repo\driver\contract",
        "/I$repo\driver\contract\third_party",
        "/I$repo\driver\contract\uapi-shim",
        "/imsvc$wdk\Include\$KitVersion\km",
        "/imsvc$wdk\Include\$KitVersion\km\crt",
        "/imsvc$wdk\Include\$KitVersion\shared",
        "/imsvc$sdk\Include\$KitVersion\shared",
        "/imsvc$sdk\Include\$KitVersion\um"
    )
    & $clang @clangKernFlags @incClangKern "/Fo$Out\phoenix_all_bridges_clang_after_gfx.obj" $kernAfter
    if ($LASTEXITCODE -ne 0) { throw 'phoenix irq bridge clang-cl kernel compile-check (after bc250_gfx.h) failed' }
    & $clang @clangKernFlags @incClangKern "/Fo$Out\phoenix_all_bridges_clang_before_gfx.obj" $kernBefore
    if ($LASTEXITCODE -ne 0) { throw 'phoenix irq bridge clang-cl kernel compile-check (before bc250_gfx.h) failed' }

    $incClangUser = @(
        "/I$Out",
        "/I$repo\driver\kmd",
        "/I$repo\driver\phoenix\include",
        "/I$repo\driver\contract",
        "/I$repo\driver\contract\third_party",
        "/I$repo\driver\contract\uapi-shim",
        "/imsvc$($msvc.FullName)\include",
        "/imsvc$sdk\Include\$KitVersion\ucrt",
        "/imsvc$sdk\Include\$KitVersion\um",
        "/imsvc$sdk\Include\$KitVersion\shared"
    )
    & $clang /nologo /c /TC /W4 /WX /clang:-Wall /clang:-Wextra /clang:-Wno-unused-function /O2 @incClangUser `
        "/Fo$Out\phoenix_all_bridges_stdbool_first_clang.obj" $stdboolProbe
    if ($LASTEXITCODE -ne 0) { throw 'phoenix irq bridge <stdbool.h>-first clang-cl compile-check failed' }
}

. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\phoenix_irq_bridge_test.exe"
