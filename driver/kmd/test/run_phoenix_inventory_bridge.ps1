# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = "$Root\scratch\build\phoenix-inventory-bridge",
    [string]$Kits = "$Root\toolchain\nuget",
    [string]$KitVersion = '10.0.26100.0',
    [switch]$CopyNonPhoenixHwids,
    [switch]$SkipDuplicateCheck,
    [switch]$TruncateExcessBases,
    [switch]$AcceptUnverifiedMsi,
    [switch]$SkipTmrReserve
)
# Host control of phoenix_inventory_bridge.h: real ip_discovery.c (BC250_IP_TABLE) + KMD host resources
# -> NagiPhxInventory + runtime SMUIO base 1 -> GpuClockResolveDesc.
# Also compile-checks the header under isolated WDK /kernel /Zp8 flags alongside bc250_gfx.h in both orders.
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

$h = Get-Content "$repo\driver\kmd\phoenix_inventory_bridge.h" -Raw
if ($CopyNonPhoenixHwids) {
    $h = Edit-Count $h 'if (!Bc250PhxInvIsPhoenixHwid(block->HwId)) {' `
        'if (0 && !Bc250PhxInvIsPhoenixHwid(block->HwId)) {' `
        1 'CopyNonPhoenixHwids'
}
if ($SkipDuplicateCheck) {
    $h = Edit-Count $h 'if (Out->ip_rows[j].hw_id == block->HwId &&' `
        'if (0 && Out->ip_rows[j].hw_id == block->HwId &&' `
        1 'SkipDuplicateCheck'
}
if ($TruncateExcessBases) {
    $h = Edit-Count $h 'if (block->Bases > NAGI_PHX_MAX_BASES) {' `
        'if (0 && block->Bases > NAGI_PHX_MAX_BASES) {' `
        1 'TruncateExcessBases'
    $h = Edit-Count $h 'dst->base_count = block->Bases;' `
        'dst->base_count = (block->Bases > NAGI_PHX_MAX_BASES) ? (uint8_t)NAGI_PHX_MAX_BASES : block->Bases;' `
        1 'TruncateExcessBases-clamp'
    $h = Edit-Count $h 'for (b = 0u; b < block->Bases; b++) {' `
        'for (b = 0u; b < dst->base_count; b++) {' `
        1 'TruncateExcessBases-loop'
}
if ($AcceptUnverifiedMsi) {
    $h = Edit-Count $h 'if (Host->MsiCountState != NAGI_PHX_MSI_COUNT_UNKNOWN &&' `
        'if (0 && Host->MsiCountState != NAGI_PHX_MSI_COUNT_UNKNOWN &&' `
        1 'AcceptUnverifiedMsi'
}
if ($SkipTmrReserve) {
    $h = Edit-Count $h 'if (Host->ReserveIpDiscoveryTmr != 0u) {' `
        'if (0 && Host->ReserveIpDiscoveryTmr != 0u) {' `
        1 'SkipTmrReserve'
}
$h = Edit-Count $h '#include "../phoenix/include/nagi_phoenix_api.h"' '#include "nagi_phoenix_api.h"' 1 'stage-phx-api'
[IO.File]::WriteAllText((Join-Path $Out 'phoenix_inventory_bridge.h'), $h)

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

& (Join-Path $bin 'cl.exe') /nologo /TC /W4 /WX /wd4127 /O2 /MT @incUser `
    "/Fo$Out\" "/Fe$Out\phoenix_inventory_bridge_test.exe" `
    "$PSScriptRoot\phoenix_inventory_bridge_test.c" "$repo\driver\kmd\ip_discovery.c" `
    /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if ($LASTEXITCODE -ne 0) { throw 'phoenix inventory bridge host build failed' }

if (-not ($CopyNonPhoenixHwids -or $SkipDuplicateCheck -or $TruncateExcessBases -or $AcceptUnverifiedMsi -or $SkipTmrReserve)) {
    $incKern = @(
        "/I$Out",
        "/I$repo\driver\kmd",
        "/I$repo\driver\shim\include",
        "/I$repo\driver\amdgpu-import",
        "/I$repo\third_party\linux-amdgpu",
        "/I$repo\driver\phoenix\include",
        "/I$wdk\Include\$KitVersion\km",
        "/I$wdk\Include\$KitVersion\km\crt",
        "/I$wdk\Include\$KitVersion\shared",
        "/I$sdk\Include\$KitVersion\shared",
        "/I$sdk\Include\$KitVersion\um"
    )
    $kernFlags = @(
        '/nologo', '/c', '/TC', '/kernel', '/GS-', '/W4', '/WX', '/O2', '/Zp8', '/GF', '/Gy',
        '/wd4201', '/wd4214', '/we4013', '/we4020', '/we4024',
        '/DBC250_SHIM_KERNEL',
        '/D_AMD64_', '/DAMD64', '/D_WIN64', '/DWINNT=1', '/DNTDDI_VERSION=0x0A00000C',
        '/D_WIN32_WINNT=0x0A00', '/DNDEBUG'
    )

    $kernAfter = Join-Path $Out 'phoenix_inventory_bridge_kernel_after_gfx.c'
    @'
#include "bc250_gfx.h"
#include "phoenix_inventory_bridge.h"
typedef char phx_inv_after_bool_size_ok[(sizeof(bool) == 1 && sizeof(((NagiPhxInventory *)0)->is_apu) == 1) ? 1 : -1];
unsigned long bc250_phx_inv_probe_after(const BC250_IP_TABLE *table,
                                        const BC250_PHX_INV_HOST_INPUT *host,
                                        NagiPhxInventory *out);
unsigned long bc250_phx_inv_probe_after(const BC250_IP_TABLE *table,
                                        const BC250_PHX_INV_HOST_INPUT *host,
                                        NagiPhxInventory *out)
{
    uint32_t base1 = 0u;
    if (Bc250PhxInvBuildFromIpTable(table, host, out) != BC250_PHX_INV_OK) {
        return 0ul;
    }
    return (Bc250PhxInvExtractSmuioBase1(out, &base1) == BC250_PHX_INV_OK) ? base1 : 0ul;
}
'@ | Set-Content -Encoding ascii $kernAfter
    & (Join-Path $bin 'cl.exe') @kernFlags @incKern "/Fo$Out\phoenix_inventory_bridge_kernel_after_gfx.obj" $kernAfter
    if ($LASTEXITCODE -ne 0) { throw 'phoenix inventory bridge kernel compile-check (after bc250_gfx.h) failed' }

    $kernBefore = Join-Path $Out 'phoenix_inventory_bridge_kernel_before_gfx.c'
    @'
#include "phoenix_inventory_bridge.h"
#include "bc250_gfx.h"
typedef char phx_inv_before_bool_size_ok[(sizeof(bool) == 1 && sizeof(((NagiPhxInventory *)0)->is_apu) == 1) ? 1 : -1];
unsigned long bc250_phx_inv_probe_before(const BC250_IP_TABLE *table,
                                         const BC250_PHX_INV_HOST_INPUT *host,
                                         NagiPhxInventory *out);
unsigned long bc250_phx_inv_probe_before(const BC250_IP_TABLE *table,
                                         const BC250_PHX_INV_HOST_INPUT *host,
                                         NagiPhxInventory *out)
{
    return (Bc250PhxInvBuildFromIpTable(table, host, out) == BC250_PHX_INV_OK) ? out->ip_row_count : 0ul;
}
'@ | Set-Content -Encoding ascii $kernBefore
    & (Join-Path $bin 'cl.exe') @kernFlags @incKern "/Fo$Out\phoenix_inventory_bridge_kernel_before_gfx.obj" $kernBefore
    if ($LASTEXITCODE -ne 0) { throw 'phoenix inventory bridge kernel compile-check (before bc250_gfx.h) failed' }

    $llvmDir = Get-ChildItem (Join-Path $Root 'toolchain') -Directory -Filter 'llvm-*-win64' -ErrorAction SilentlyContinue |
        Sort-Object Name | Select-Object -Last 1
    if (-not $llvmDir) { throw 'clang-cl toolchain directory (llvm-*-win64) not found' }
    $clang = Join-Path $llvmDir.FullName 'bin\clang-cl.exe'
    if (-not (Test-Path $clang)) { throw "clang-cl.exe not found at $clang" }
    $clangKernFlags = @(
        '/nologo', '/c', '/TC', '/kernel', '/GS-', '/W4', '/WX', '/O2', '/Zp8',
        '-Wno-unused-function', '-Wno-microsoft-anon-tag', '-Wno-pragma-pack',
        '/DBC250_SHIM_KERNEL',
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
        "/imsvc$wdk\Include\$KitVersion\km",
        "/imsvc$wdk\Include\$KitVersion\km\crt",
        "/imsvc$wdk\Include\$KitVersion\shared",
        "/imsvc$sdk\Include\$KitVersion\shared",
        "/imsvc$sdk\Include\$KitVersion\um"
    )
    & $clang @clangKernFlags @incClangKern "/Fo$Out\phoenix_inventory_bridge_clang_after_gfx.obj" $kernAfter
    if ($LASTEXITCODE -ne 0) { throw 'phoenix inventory bridge clang-cl kernel compile-check (after bc250_gfx.h) failed' }
    & $clang @clangKernFlags @incClangKern "/Fo$Out\phoenix_inventory_bridge_clang_before_gfx.obj" $kernBefore
    if ($LASTEXITCODE -ne 0) { throw 'phoenix inventory bridge clang-cl kernel compile-check (before bc250_gfx.h) failed' }
}

. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\phoenix_inventory_bridge_test.exe"
