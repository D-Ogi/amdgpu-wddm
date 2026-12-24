# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = "$Root\scratch\build\phoenix-host-ops-bridge",
    [string]$Kits = "$Root\toolchain\nuget",
    [string]$KitVersion = '10.0.26100.0',
    [switch]$AcceptPositiveError,
    [switch]$SkipQuarantinePoison,
    [switch]$AllowAsymmetricBoPair,
    [switch]$SkipRecoverGartCheck,
    [switch]$IgnoreVcnGate,
    [switch]$SkipReservedOverlap,
    [switch]$AllowPrematureDisarm,
    [switch]$DrainWithoutGpuHalt
)
# Host control of phoenix_host_ops_bridge.h: NAGI_PHX_* -> NTSTATUS mapping, adapter
# health/poison policy, NagiPhxHostOps contract validation, BAR5/BAR2 bounds, firmware
# filename allowlist, and DMA BO reserved-range + quarantine ledger.
# Also compile-checks the REAL repo phoenix_host_ops_bridge.h together with ALL sibling
# Phoenix KMD bridges under isolated WDK /kernel /Zp8 flags (both MSVC cl.exe and
# clang-cl) WITHOUT /I driver\phoenix\include (matching driver\kmd\build.ps1) alongside
# bc250_gfx.h in both include orders, asserting real _Bool semantics ((bool)2 == 1) and
# exact <ntstatus.h> parity, plus <stdbool.h>-first user-mode probes.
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

$h = Get-Content "$repo\driver\kmd\phoenix_host_ops_bridge.h" -Raw
if ($AcceptPositiveError) {
    $h = Edit-Count $h 'if (PhxError > 0) {' 'if (PhxError > 0) { return BC250_PHX_NTSTATUS_SUCCESS; } if (0) {' 1 'AcceptPositiveError'
}
if ($SkipQuarantinePoison) {
    $h = Edit-Count $h 'poison = (rebindForbidden || ((quarantined || unwindFailed) && !gpuHalted)) ? 1 : 0;' 'poison = rebindForbidden;' 1 'SkipQuarantinePoison'
}
if ($AllowAsymmetricBoPair) {
    $h = Edit-Count $h 'if ((Ops->alloc_dma_bo != 0) != (Ops->free_dma_bo != 0)) {' 'if (0) {' 1 'AllowAsymmetricBoPair'
}
if ($SkipRecoverGartCheck) {
    $h = Edit-Count $h 'if (Ops->recover_gart == 0) {' 'if (0) {' 1 'SkipRecoverGartCheck'
}
if ($IgnoreVcnGate) {
    $h = Edit-Count $h 'uint32_t limit = (IncludeVcn != 0) ? 12u : 11u;' 'uint32_t limit = 12u; (void)IncludeVcn;' 1 'IgnoreVcnGate'
}
if ($SkipReservedOverlap) {
    $h = Edit-Count $h 'if (Bc250PhxHostU64RangesOverlap(Bo->gpu_mc_addr, Bo->size, rStart, rSize)) {' 'if (0) {' 1 'SkipReservedOverlap'
}
if ($AllowPrematureDisarm) {
    $h = Edit-Count $h 'if (Ledger->QuarantinedCount > 0u && Ledger->GpuHaltConfirmed == 0u) {' 'if (0) {' 1 'AllowPrematureDisarm'
}
if ($DrainWithoutGpuHalt) {
    $h = Edit-Count $h 'if (Ledger->GpuHaltConfirmed == 0u) {' 'if (0) {' 1 'DrainWithoutGpuHalt'
}
$h = Edit-Count $h '#include "../phoenix/include/nagi_phoenix_api.h"' '#include "nagi_phoenix_api.h"' 1 'stage-phx-api'
[IO.File]::WriteAllText((Join-Path $Out 'phoenix_host_ops_bridge.h'), $h)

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
    "/Fo$Out\" "/Fe$Out\phoenix_host_ops_bridge_test.exe" `
    "$PSScriptRoot\phoenix_host_ops_bridge_test.c" `
    /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if ($LASTEXITCODE -ne 0) { throw 'phoenix host ops bridge host build failed' }

if (-not ($AcceptPositiveError -or $SkipQuarantinePoison -or $AllowAsymmetricBoPair -or $SkipRecoverGartCheck -or $IgnoreVcnGate -or $SkipReservedOverlap -or $AllowPrematureDisarm -or $DrainWithoutGpuHalt)) {
    # Put probe TUs in a separate subdirectory so MSVC/clang-cl never picks up the
    # staged $Out\phoenix_host_ops_bridge.h; omit /I driver\phoenix\include so the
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

    $kernAfter = Join-Path $probeDir 'phoenix_host_ops_kernel_after_gfx.c'
    @'
#include <ntdef.h>
#include <ntstatus.h>
#include "bc250_gfx.h"
#include "phoenix_inventory_bridge.h"
#include "phoenix_caps_bridge.h"
#include "phoenix_irq_bridge.h"
#include "phoenix_host_ops_bridge.h"
typedef char phx_host_bool_ok[(sizeof(bool) == 1 && sizeof(((NagiPhxInventory *)0)->is_apu) == 1) ? 1 : -1];
typedef char phx_nt_ok_0[(BC250_PHX_NTSTATUS_SUCCESS == STATUS_SUCCESS) ? 1 : -1];
typedef char phx_nt_ok_1[(BC250_PHX_NTSTATUS_DEVICE_BUSY == STATUS_DEVICE_BUSY) ? 1 : -1];
typedef char phx_nt_ok_2[(BC250_PHX_NTSTATUS_UNSUCCESSFUL == STATUS_UNSUCCESSFUL) ? 1 : -1];
typedef char phx_nt_ok_3[(BC250_PHX_NTSTATUS_INVALID_PARAMETER == STATUS_INVALID_PARAMETER) ? 1 : -1];
typedef char phx_nt_ok_4[(BC250_PHX_NTSTATUS_ACCESS_DENIED == STATUS_ACCESS_DENIED) ? 1 : -1];
typedef char phx_nt_ok_5[(BC250_PHX_NTSTATUS_INTEGER_OVERFLOW == STATUS_INTEGER_OVERFLOW) ? 1 : -1];
typedef char phx_nt_ok_6[(BC250_PHX_NTSTATUS_INSUFFICIENT_RESOURCES == STATUS_INSUFFICIENT_RESOURCES) ? 1 : -1];
typedef char phx_nt_ok_7[(BC250_PHX_NTSTATUS_DEVICE_DATA_ERROR == STATUS_DEVICE_DATA_ERROR) ? 1 : -1];
typedef char phx_nt_ok_8[(BC250_PHX_NTSTATUS_DEVICE_NOT_READY == STATUS_DEVICE_NOT_READY) ? 1 : -1];
typedef char phx_nt_ok_9[(BC250_PHX_NTSTATUS_IO_TIMEOUT == STATUS_IO_TIMEOUT) ? 1 : -1];
typedef char phx_nt_ok_10[(BC250_PHX_NTSTATUS_NOT_SUPPORTED == STATUS_NOT_SUPPORTED) ? 1 : -1];
typedef char phx_nt_ok_11[(BC250_PHX_NTSTATUS_INTERNAL_ERROR == STATUS_INTERNAL_ERROR) ? 1 : -1];
typedef char phx_nt_ok_12[(BC250_PHX_NTSTATUS_DEVICE_CONFIGURATION_ERROR == STATUS_DEVICE_CONFIGURATION_ERROR) ? 1 : -1];
typedef char phx_nt_ok_13[(BC250_PHX_NTSTATUS_INVALID_DEVICE_STATE == STATUS_INVALID_DEVICE_STATE) ? 1 : -1];
typedef char phx_nt_ok_14[(BC250_PHX_NTSTATUS_IO_DEVICE_ERROR == STATUS_IO_DEVICE_ERROR) ? 1 : -1];
typedef char phx_nt_ok_15[(BC250_PHX_NTSTATUS_DEVICE_REMOVED == STATUS_DEVICE_REMOVED) ? 1 : -1];
int32_t bc250_phx_host_probe_after(const NagiPhxStatus *st,
                                   const NagiPhxAcquireJournal *j,
                                   BC250_PHX_ADAPTER_HEALTH *out);
int32_t bc250_phx_host_probe_after(const NagiPhxStatus *st,
                                   const NagiPhxAcquireJournal *j,
                                   BC250_PHX_ADAPTER_HEALTH *out)
{
    if (Bc250PhxEvalAdapterHealth(st, j, out) != BC250_PHX_HOST_OK) {
        return BC250_PHX_NTSTATUS_INVALID_PARAMETER;
    }
    return out->PrimaryStatus;
}
'@ | Set-Content -Encoding ascii $kernAfter
    & (Join-Path $bin 'cl.exe') @kernFlags @incKern "/Fo$Out\phoenix_host_ops_kernel_after_gfx.obj" $kernAfter
    if ($LASTEXITCODE -ne 0) { throw 'phoenix host ops bridge kernel compile-check (after bc250_gfx.h) failed' }

    $kernBefore = Join-Path $probeDir 'phoenix_host_ops_kernel_before_gfx.c'
    @'
#include "phoenix_host_ops_bridge.h"
#include "phoenix_inventory_bridge.h"
#include "phoenix_caps_bridge.h"
#include "phoenix_irq_bridge.h"
#include "bc250_gfx.h"
/* Verify bool stays real _Bool ((bool)2 == 1) and is not silently redefined to unsigned char by amdgpu.h. */
typedef char phx_host_before_bool_ok[(sizeof(bool) == 1 && ((bool)2 == 1) && sizeof(((NagiPhxInventory *)0)->is_apu) == 1) ? 1 : -1];
int bc250_phx_host_probe_before(BC250_PHX_HOST_BO_LEDGER *ledger,
                                const NagiPhxInventory *inv,
                                const NagiPhxDmaBo *bo);
int bc250_phx_host_probe_before(BC250_PHX_HOST_BO_LEDGER *ledger,
                                const NagiPhxInventory *inv,
                                const NagiPhxDmaBo *bo)
{
    return Bc250PhxHostBoLedgerTrackAlloc(ledger, inv, 4096ULL, 4096u, BC250_PHX_DMA_DOMAIN_GTT, bo);
}
'@ | Set-Content -Encoding ascii $kernBefore
    & (Join-Path $bin 'cl.exe') @kernFlags @incKern "/Fo$Out\phoenix_host_ops_kernel_before_gfx.obj" $kernBefore
    if ($LASTEXITCODE -ne 0) { throw 'phoenix host ops bridge kernel compile-check (before bc250_gfx.h) failed' }

    $stdboolProbe = Join-Path $probeDir 'phoenix_host_ops_stdbool_first.c'
    @'
#include <stdbool.h>
#include "phoenix_host_ops_bridge.h"
#include "phoenix_inventory_bridge.h"
#include "phoenix_caps_bridge.h"
#include "phoenix_irq_bridge.h"
typedef char phx_host_stdbool_ok[(sizeof(bool) == 1 && ((bool)2 == 1) && sizeof(((NagiPhxInventory *)0)->is_apu) == 1) ? 1 : -1];
bool bc250_phx_host_stdbool_probe(const char *fwName);
bool bc250_phx_host_stdbool_probe(const char *fwName)
{
    return Bc250PhxHostFwNameAllowed(fwName, 0) != 0;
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
        "/Fo$Out\phoenix_host_ops_stdbool_first_msvc.obj" $stdboolProbe
    if ($LASTEXITCODE -ne 0) { throw 'phoenix host ops bridge <stdbool.h>-first MSVC compile-check failed' }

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
    & $clang @clangKernFlags @incClangKern "/Fo$Out\phoenix_host_ops_clang_after_gfx.obj" $kernAfter
    if ($LASTEXITCODE -ne 0) { throw 'phoenix host ops bridge clang-cl kernel compile-check (after bc250_gfx.h) failed' }
    & $clang @clangKernFlags @incClangKern "/Fo$Out\phoenix_host_ops_clang_before_gfx.obj" $kernBefore
    if ($LASTEXITCODE -ne 0) { throw 'phoenix host ops bridge clang-cl kernel compile-check (before bc250_gfx.h) failed' }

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
        "/Fo$Out\phoenix_host_ops_stdbool_first_clang.obj" $stdboolProbe
    if ($LASTEXITCODE -ne 0) { throw 'phoenix host ops bridge <stdbool.h>-first clang-cl compile-check failed' }
}

. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\phoenix_host_ops_bridge_test.exe"
