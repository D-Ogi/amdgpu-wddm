# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = "$Root\scratch\build\phoenix-submit-ib-bridge",
    [string]$Kits = "$Root\toolchain\nuget",
    [string]$KitVersion = '10.0.26100.0',
    [switch]$IdentityNodeQueueMap,
    [switch]$AllowMesVmid,
    [switch]$SkipPdEncoding,
    [switch]$SkipBytesToDwords,
    [switch]$SkipSdmaAlign32,
    [switch]$SkipSeqMatch
)
# Host control of phoenix_submit_ib_bridge.h: real umd_blob.c (BC2S parser) + phoenix_submit_bridge.h
# -> NagiPhxIbDesc[] + WDDM/Phoenix node-queue bijection + MES VMID isolation + GFX11 PDE encoding.
# Also compile-checks the header under isolated WDK /kernel /Zp8 flags (both MSVC cl.exe and clang-cl)
# alongside bc250_gfx.h in both include orders.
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

$h = Get-Content "$repo\driver\kmd\phoenix_submit_ib_bridge.h" -Raw
if ($IdentityNodeQueueMap) {
    $h = Edit-Count $h '*OutQueueType = NAGI_PHX_QUEUE_SDMA;' '*OutQueueType = WddmNode;' 1 'IdentityNodeQueueMap-paging'
    $h = Edit-Count $h '*OutQueueType = NAGI_PHX_QUEUE_COMPUTE;' '*OutQueueType = WddmNode;' 1 'IdentityNodeQueueMap-compute'
}
if ($AllowMesVmid) {
    $h = Edit-Count $h 'if (Vmid < 1u || Vmid > 7u) {' 'if (Vmid < 1u || Vmid > 15u) {' 1 'AllowMesVmid-range'
    $h = Edit-Count $h '(DriverVmidMask & ~BC250_PHX_DRIVER_VMID_ALLOWED_BITS) != 0u' '(DriverVmidMask & ~0xFFFEu) != 0u' 1 'AllowMesVmid-mask'
}
if ($SkipPdEncoding) {
    $h = Edit-Count $h '*OutEncodedPd = VmPdPhysAddr | BC250_PHX_PDE_VALID;' '*OutEncodedPd = VmPdPhysAddr;' 1 'SkipPdEncoding-vram'
}
if ($SkipBytesToDwords) {
    $h = Edit-Count $h 'Out->Ibs[i].length_dw = lengthDw;' 'Out->Ibs[i].length_dw = bytes;' 1 'SkipBytesToDwords'
}
if ($SkipSdmaAlign32) {
    $h = Edit-Count $h 'if (IbGpuMcAddr == 0ull || (IbGpuMcAddr & 31ull) != 0ull) {' `
        'if (IbGpuMcAddr == 0ull || (IbGpuMcAddr & 3ull) != 0ull) {' `
        1 'SkipSdmaAlign32'
}
if ($SkipSeqMatch) {
    $h = Edit-Count $h 'if (!Ticket->Active || Ticket->Seq == 0u || ReturnedHwSeq == 0u || ReturnedHwSeq != Ticket->Seq) {' `
        'if (!Ticket->Active || Ticket->Seq == 0u || ReturnedHwSeq == 0u) {' `
        1 'SkipSeqMatch'
}
$h = Edit-Count $h '#include "../phoenix/include/nagi_phoenix_api.h"' '#include "nagi_phoenix_api.h"' 1 'stage-phx-api'
[IO.File]::WriteAllText((Join-Path $Out 'phoenix_submit_ib_bridge.h'), $h)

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

& (Join-Path $bin 'cl.exe') /nologo /TC /W4 /WX /wd4201 /wd4127 /O2 /MT `
    /DAMDGPU_WDDM_LAB_FLAVOUR /DAMDGPU_WDDM_PHOENIX_KMD @incUser `
    "/Fo$Out\" "/Fe$Out\phoenix_submit_ib_bridge_test.exe" `
    "$PSScriptRoot\phoenix_submit_ib_bridge_test.c" "$repo\driver\kmd\umd_blob.c" `
    /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if ($LASTEXITCODE -ne 0) { throw 'phoenix submit IB bridge host build failed' }

if (-not ($IdentityNodeQueueMap -or $AllowMesVmid -or $SkipPdEncoding -or $SkipBytesToDwords -or $SkipSdmaAlign32 -or $SkipSeqMatch)) {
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

    $kernAfter = Join-Path $Out 'phoenix_submit_ib_bridge_kernel_after_gfx.c'
    @'
#include "bc250_gfx.h"
#include "phoenix_submit_ib_bridge.h"
typedef char phx_subib_after_bool_ok[(sizeof(bool) == 1 && sizeof(((NagiPhxInventory *)0)->is_apu) == 1) ? 1 : -1];
typedef char phx_subib_after_pde_ok[
    (BC250_PHX_PDE_VALID == AMDGPU_PTE_VALID &&
     BC250_PHX_PDE_SYSTEM == AMDGPU_PTE_SYSTEM &&
     BC250_PHX_PDE_SNOOPED == AMDGPU_PTE_SNOOPED) ? 1 : -1];
unsigned long bc250_phx_subib_probe_after(const struct umd_submit_view *view, BC250_PHX_SUBMIT_PLAN *out);
unsigned long bc250_phx_subib_probe_after(const struct umd_submit_view *view, BC250_PHX_SUBMIT_PLAN *out)
{
    int rc = Bc250PhxTranslateUmdSubmit(view, BC250_PHX_NODE_GFX, 3u, 1u,
                                        BC250_PHX_DRIVER_VMID_MASK_DEFAULT, 0x100000ull,
                                        BC250_PHX_PD_DOMAIN_VRAM, 44u, out);
    return (rc == BC250_PHX_SUBIB_OK) ? out->IbCount : 0ul;
}
'@ | Set-Content -Encoding ascii $kernAfter
    & (Join-Path $bin 'cl.exe') @kernFlags @incKern "/Fo$Out\phoenix_submit_ib_bridge_kernel_after_gfx.obj" $kernAfter
    if ($LASTEXITCODE -ne 0) { throw 'phoenix submit IB bridge kernel compile-check (after bc250_gfx.h) failed' }

    $kernBefore = Join-Path $Out 'phoenix_submit_ib_bridge_kernel_before_gfx.c'
    @'
#include "phoenix_submit_ib_bridge.h"
#include "bc250_gfx.h"
typedef char phx_subib_before_bool_ok[(sizeof(bool) == 1 && sizeof(((NagiPhxInventory *)0)->is_apu) == 1) ? 1 : -1];
typedef char phx_subib_before_pde_ok[
    (BC250_PHX_PDE_VALID == AMDGPU_PTE_VALID &&
     BC250_PHX_PDE_SYSTEM == AMDGPU_PTE_SYSTEM &&
     BC250_PHX_PDE_SNOOPED == AMDGPU_PTE_SNOOPED) ? 1 : -1];
unsigned long bc250_phx_subib_probe_before(BC250_PHX_SUBMIT_PLAN *out);
unsigned long bc250_phx_subib_probe_before(BC250_PHX_SUBMIT_PLAN *out)
{
    int rc = Bc250PhxPrepareKernelSdmaIb(0x1000ull, 64u, 0u, 0u, 0ull, BC250_PHX_PD_DOMAIN_NONE, 0u, out);
    return (rc == BC250_PHX_SUBIB_OK) ? out->QueueType : 0ul;
}
'@ | Set-Content -Encoding ascii $kernBefore
    & (Join-Path $bin 'cl.exe') @kernFlags @incKern "/Fo$Out\phoenix_submit_ib_bridge_kernel_before_gfx.obj" $kernBefore
    if ($LASTEXITCODE -ne 0) { throw 'phoenix submit IB bridge kernel compile-check (before bc250_gfx.h) failed' }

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
    & $clang @clangKernFlags @incClangKern "/Fo$Out\phoenix_submit_ib_bridge_clang_after_gfx.obj" $kernAfter
    if ($LASTEXITCODE -ne 0) { throw 'phoenix submit IB bridge clang-cl kernel compile-check (after bc250_gfx.h) failed' }
    & $clang @clangKernFlags @incClangKern "/Fo$Out\phoenix_submit_ib_bridge_clang_before_gfx.obj" $kernBefore
    if ($LASTEXITCODE -ne 0) { throw 'phoenix submit IB bridge clang-cl kernel compile-check (before bc250_gfx.h) failed' }
}

. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\phoenix_submit_ib_bridge_test.exe"
