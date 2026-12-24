# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = "$Root\scratch\build\phoenix-caps-bridge",
    [string]$Kits = "$Root\toolchain\nuget",
    [string]$KitVersion = '10.0.26100.0',
    [switch]$TrustConfigIdsFlags,
    [switch]$SkipIpTableMatch,
    [switch]$CopyComputeMaxIbsClosed,
    [switch]$AssumeAllVramVisible,
    [switch]$SkipExternalRevCheck
)
# Host control of phoenix_caps_bridge.h: NagiPhxGfxConfig + NagiPhxInventory -> bc250_phoenix_caps_input -> v3 BC25 blob.
# Also compile-checks the header under isolated WDK /kernel /Zp8 flags alongside driver/shim/include/bc250_gfx.h
# in both include orders.
# The header under test is staged into -Out (/I$Out comes first), so negative-control switches never touch the tree.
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

$h = Get-Content "$repo\driver\kmd\phoenix_caps_bridge.h" -Raw
if ($TrustConfigIdsFlags) {
    $h = Edit-Count $h 'Out->conformant_trunc_coord = Host->ConformantTruncCoordProven;' `
        'Out->conformant_trunc_coord = ((GfxCfg->ids_flags & AMDGPU_IDS_FLAGS_CONFORMANT_TRUNC_COORD) != 0u) ? 1u : Host->ConformantTruncCoordProven;' `
        1 'TrustConfigIdsFlags'
}
if ($SkipIpTableMatch) {
    $h = Edit-Count $h 'if (bc250_phx_ip_ver32_to_uapi(gcVer32) != GfxCfg->ip_discovery_version) {' `
        'if (0 && bc250_phx_ip_ver32_to_uapi(gcVer32) != GfxCfg->ip_discovery_version) {' `
        1 'SkipIpTableMatch'
}
if ($CopyComputeMaxIbsClosed) {
    $h = Edit-Count $h 'if ((nodeMask & (1u << 2u)) != 0u) {' `
        'if (1 || (nodeMask & (1u << 2u)) != 0u) {' `
        1 'CopyComputeMaxIbsClosed'
}
if ($AssumeAllVramVisible) {
    $h = Edit-Count $h 'if (Host->CpuVisibleVramBytes == Inv->vram_size) {' `
        'if (1 || Host->CpuVisibleVramBytes == Inv->vram_size) {' `
        1 'AssumeAllVramVisible'
}
if ($SkipExternalRevCheck) {
    $h = Edit-Count $h 'extRev = GfxCfg->external_rev;' `
        'extRev = (GfxCfg->external_rev != 0u) ? GfxCfg->external_rev : Inv->revision_id;' `
        1 'SkipExternalRevCheck'
}
# Rewrite relative includes to point cleanly at the repository when staged under -Out.
$h = Edit-Count $h '#include "../phoenix/include/nagi_phoenix_api.h"' '#include "nagi_phoenix_api.h"' 1 'stage-phx-api'
[IO.File]::WriteAllText((Join-Path $Out 'phoenix_caps_bridge.h'), $h)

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
    "/Fo$Out\" "/Fe$Out\phoenix_caps_bridge_test.exe" "$PSScriptRoot\phoenix_caps_bridge_test.c" "$repo\driver\kmd\umd_caps.c" `
    /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if ($LASTEXITCODE -ne 0) { throw 'phoenix caps bridge host build failed' }

if (-not ($TrustConfigIdsFlags -or $SkipIpTableMatch -or $CopyComputeMaxIbsClosed -or $AssumeAllVramVisible -or $SkipExternalRevCheck)) {
    # Prove phoenix_caps_bridge.h compiles cleanly under exact isolated KMD /kernel flags
    # both AFTER and BEFORE driver/shim/include/bc250_gfx.h (amdgpu.h bool macro coexistence).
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

    $kernProbeAfter = Join-Path $Out 'phoenix_caps_bridge_kernel_after_gfx.c'
    @'
#include "bc250_gfx.h"
#include "phoenix_caps_bridge.h"
typedef char phx_caps_after_bool_ok[(sizeof(bool) == 1 && sizeof(((NagiPhxInventory *)0)->is_apu) == 1) ? 1 : -1];
unsigned long bc250_phx_caps_probe_after(const NagiPhxGfxConfig *cfg,
                                         const NagiPhxInventory *inv,
                                         const BC250_PHX_CAPS_HOST_INFO *host,
                                         struct bc250_phoenix_caps_input *capsIn,
                                         struct bc250_umd_private *scratch,
                                         void *out, unsigned long bytes);
unsigned long bc250_phx_caps_probe_after(const NagiPhxGfxConfig *cfg,
                                         const NagiPhxInventory *inv,
                                         const BC250_PHX_CAPS_HOST_INFO *host,
                                         struct bc250_phoenix_caps_input *capsIn,
                                         struct bc250_umd_private *scratch,
                                         void *out, unsigned long bytes)
{
    int rc = Bc250PhxCapsTranslate(cfg, inv, host, capsIn);
    if (rc != BC250_PHX_BRIDGE_CAPS_OK) {
        return 0ul;
    }
    return (Bc250UmdCapsFillPhoenix(capsIn, host->NodeCount, scratch, out, bytes) == BC250_PHX_CAPS_OK)
               ? capsIn->pci_device_id
               : 0ul;
}
'@ | Set-Content -Encoding ascii $kernProbeAfter
    & (Join-Path $bin 'cl.exe') @kernFlags @incKern "/Fo$Out\phoenix_caps_bridge_kernel_after_gfx.obj" $kernProbeAfter
    if ($LASTEXITCODE -ne 0) { throw 'phoenix caps bridge kernel compile-check (after bc250_gfx.h) failed' }

    $kernProbeBefore = Join-Path $Out 'phoenix_caps_bridge_kernel_before_gfx.c'
    @'
#include "phoenix_caps_bridge.h"
#include "bc250_gfx.h"
typedef char phx_caps_before_bool_ok[(sizeof(bool) == 1 && sizeof(((NagiPhxInventory *)0)->is_apu) == 1) ? 1 : -1];
unsigned long bc250_phx_caps_probe_before(const NagiPhxGfxConfig *cfg,
                                          const NagiPhxInventory *inv,
                                          const BC250_PHX_CAPS_HOST_INFO *host,
                                          struct bc250_phoenix_caps_input *capsIn);
unsigned long bc250_phx_caps_probe_before(const NagiPhxGfxConfig *cfg,
                                          const NagiPhxInventory *inv,
                                          const BC250_PHX_CAPS_HOST_INFO *host,
                                          struct bc250_phoenix_caps_input *capsIn)
{
    int rc = Bc250PhxCapsTranslate(cfg, inv, host, capsIn);
    return (rc == BC250_PHX_BRIDGE_CAPS_OK) ? capsIn->pci_device_id : 0ul;
}
'@ | Set-Content -Encoding ascii $kernProbeBefore
    & (Join-Path $bin 'cl.exe') @kernFlags @incKern "/Fo$Out\phoenix_caps_bridge_kernel_before_gfx.obj" $kernProbeBefore
    if ($LASTEXITCODE -ne 0) { throw 'phoenix caps bridge kernel compile-check (before bc250_gfx.h) failed' }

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
    & $clang @clangKernFlags @incClangKern "/Fo$Out\phoenix_caps_bridge_clang_after_gfx.obj" $kernProbeAfter
    if ($LASTEXITCODE -ne 0) { throw 'phoenix caps bridge clang-cl kernel compile-check (after bc250_gfx.h) failed' }
    & $clang @clangKernFlags @incClangKern "/Fo$Out\phoenix_caps_bridge_clang_before_gfx.obj" $kernProbeBefore
    if ($LASTEXITCODE -ne 0) { throw 'phoenix caps bridge clang-cl kernel compile-check (before bc250_gfx.h) failed' }
}

. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\phoenix_caps_bridge_test.exe"
