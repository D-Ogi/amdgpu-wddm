# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = "$Root\scratch\build\wddm29-iommu-bridge",
    [string]$Kits = "$Root\toolchain\nuget",
    [string]$KitVersion = '10.0.26100.0',
    [switch]$AllowNestedBegin,
    [switch]$SkipEpochCheck,
    [switch]$AllowWorkDuringExclusive,
    [switch]$IgnoreAdlReservedFlags,
    [switch]$AllowZeroPfnMap,
    [switch]$AllowAbove44BitIova,
    [switch]$ValidUnmapZeroDummy,
    [switch]$AllowUninitState
)
# Host control of wddm29_iommu_bridge.h: WDDM 2.9 Begin/EndExclusiveAccess state
# machine and multi-pass DXGK_OPERATION_MAP_APERTURE_SEGMENT2 (DXGK_ADL) /
# UNMAP_APERTURE_SEGMENT GART PTE emitter.
# Also compile-checks under isolated WDK /kernel /Zp8 flags (both MSVC cl.exe and
# clang-cl) with compile-time ABI assertions against real WDK <d3dkmddi.h>
# (DXGK_ADL, DXGK_ADL_FLAGS, DXGK_MAPAPERTUREFLAGS, MAP_APERTURE_SEGMENT2,
# UNMAP_APERTURE_SEGMENT, BEGIN/ENDEXCLUSIVEACCESS) and upstream amdgpu.h /
# navi10_enum.h GART PTE flags.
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

$h = Get-Content "$repo\driver\kmd\wddm29_iommu_bridge.h" -Raw
if ($AllowNestedBegin) {
    $h = Edit-Count $h 'if (State->State != BC250_WDDM29_EXCL_NORMAL && State->State != BC250_WDDM29_EXCL_RECOVERING) {' 'if (0) {' 1 'AllowNestedBegin'
}
if ($SkipEpochCheck) {
    $h = Edit-Count $h 'State->State != BC250_WDDM29_EXCL_RECOVERING || ExpectedEpoch != State->DomainEpoch)' 'State->State != BC250_WDDM29_EXCL_RECOVERING) { (void)ExpectedEpoch; return BC250_WDDM29_ERR_INVALID_STATE; } (void)ExpectedEpoch; if (0)' 1 'SkipEpochCheck'
}
if ($AllowWorkDuringExclusive) {
    $h = Edit-Count $h 'return (State->AdapterStarted != 0u && State->State == BC250_WDDM29_EXCL_NORMAL &&' 'return (State->AdapterStarted != 0u && (1 || State->State == BC250_WDDM29_EXCL_NORMAL) &&' 1 'AllowWorkDuringExclusive'
}
if ($IgnoreAdlReservedFlags) {
    $h = Edit-Count $h 'if ((Adl->FlagsValue & ~1u) != 0u) {' 'if (0) {' 1 'IgnoreAdlReservedFlags-read'
    $h = Edit-Count $h 'if ((adl.FlagsValue & ~1u) != 0u ||' 'if (0 ||' 1 'IgnoreAdlReservedFlags-emit'
}
if ($AllowZeroPfnMap) {
    $h = Edit-Count $h 'if (addr == 0ULL || (addr & ~AddrMask) != 0ULL) {' 'if ((addr & ~AddrMask) != 0ULL) {' 1 'AllowZeroPfnMap'
}
if ($AllowAbove44BitIova) {
    $h = Edit-Count $h 'addrMask = Bc250ApertureValidAddrMask(Aperture->DmaAddressBits);' 'addrMask = Bc250ApertureValidAddrMask(48u);' 1 'AllowAbove44BitIova'
}
if ($ValidUnmapZeroDummy) {
    $h = Edit-Count $h 'unmapPte = BC250_WDDM29_GART_PTE_INVALID;' 'unmapPte = BC250_WDDM29_GART_FLAGS_COHERENT;' 1 'ValidUnmapZeroDummy'
}
if ($AllowUninitState) {
    $h = Edit-Count $h 'if (State->DomainEpoch == 0ULL ||' 'if (0 ||' 1 'AllowUninitState-epoch'
    $h = Edit-Count $h 'State->DmaAddressBits < 16u || State->DmaAddressBits > 48u ||' '0 ||' 1 'AllowUninitState-bits'
}
[IO.File]::WriteAllText((Join-Path $Out 'wddm29_iommu_bridge.h'), $h)

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$bin = Join-Path $msvc.FullName 'bin\Hostx64\x64'
$wdk = Join-Path $Kits 'microsoft.windows.wdk.x64\c'
$sdk = Join-Path $Kits 'microsoft.windows.sdk.cpp\c'
$libs = Join-Path $Kits 'microsoft.windows.sdk.cpp.x64\c'

$incUser = @(
    "/I$Out",
    "/I$repo\driver\kmd",
    "/I$($msvc.FullName)\include",
    "/I$sdk\Include\$KitVersion\ucrt",
    "/I$sdk\Include\$KitVersion\um",
    "/I$sdk\Include\$KitVersion\shared"
)

& (Join-Path $bin 'cl.exe') /nologo /TC /W4 /WX /wd4201 /wd4127 /O2 /MT @incUser `
    "/Fo$Out\" "/Fe$Out\wddm29_iommu_bridge_test.exe" `
    "$PSScriptRoot\wddm29_iommu_bridge_test.c" `
    /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if ($LASTEXITCODE -ne 0) { throw 'wddm29 iommu bridge host build failed' }

if (-not ($AllowNestedBegin -or $SkipEpochCheck -or $AllowWorkDuringExclusive -or $IgnoreAdlReservedFlags -or $AllowZeroPfnMap -or $AllowAbove44BitIova -or $ValidUnmapZeroDummy -or $AllowUninitState)) {
    # Verify BC250_WDDM29_SEGMENT_APERTURE matches bc250kmd.h's BC250_WDDM_SEGMENT_APERTURE.
    $kmdHdr = Get-Content "$repo\driver\kmd\bc250kmd.h" -Raw
    if ($kmdHdr -notmatch '#define\s+BC250_WDDM_SEGMENT_APERTURE\s+2u') {
        throw 'BC250_WDDM_SEGMENT_APERTURE in bc250kmd.h no longer matches BC250_WDDM29_SEGMENT_APERTURE (2u)'
    }

    $probeDir = Join-Path $Out 'kprobes'
    New-Item -ItemType Directory -Force $probeDir | Out-Null

    $incKern = @(
        "/I$repo\driver\kmd",
        "/I$repo\driver\shim\include",
        "/I$repo\driver\amdgpu-import",
        "/I$repo\third_party\linux-amdgpu",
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

    # Probe 1: WDK <dispmprt.h> / <d3dkmddi.h> DXGK_ADL, MAP_APERTURE_SEGMENT2,
    # UNMAP_APERTURE_SEGMENT, and BEGIN/ENDEXCLUSIVEACCESS ABI parity.
    $kernWdk = Join-Path $probeDir 'wddm29_iommu_wdk_abi.c'
    @'
#include <ntddk.h>
#include <dispmprt.h>
#include "wddm29_iommu_bridge.h"

C_ASSERT(sizeof(DXGK_ADL) == sizeof(BC250_WDDM29_ADL_RAW));
C_ASSERT(FIELD_OFFSET(DXGK_ADL, PageCount) == 0);
C_ASSERT(FIELD_OFFSET(DXGK_ADL, Flags) == 4);
C_ASSERT(FIELD_OFFSET(DXGK_ADL, BasePageNumber) == 8);
C_ASSERT(FIELD_OFFSET(DXGK_ADL, Pages) == 8);
C_ASSERT(sizeof(DXGK_ADL_FLAGS) == sizeof(unsigned));
C_ASSERT(sizeof(DXGK_PAGE_NUMBER) == sizeof(unsigned long long));
C_ASSERT(sizeof(DXGK_MAPAPERTUREFLAGS) == sizeof(unsigned));
C_ASSERT(sizeof(PHYSICAL_ADDRESS) == sizeof(unsigned long long));
C_ASSERT(DXGK_OPERATION_UNMAP_APERTURE_SEGMENT == 6);
C_ASSERT(DXGK_OPERATION_MAP_APERTURE_SEGMENT2 == 17);

int bc250_wddm29_wdk_probe(BC250_WDDM29_IOMMU_STATE *st,
                           const BC250_WDDM29_APERTURE_DESC *ap,
                           const DXGKARG_BUILDPAGINGBUFFER *build,
                           const DXGKARG_BEGINEXCLUSIVEACCESS *beginArg,
                           const DXGKARG_ENDEXCLUSIVEACCESS *endArg,
                           unsigned long long *outPtes,
                           unsigned maxPtes,
                           unsigned *outWritten,
                           unsigned *outNext);
int bc250_wddm29_wdk_probe(BC250_WDDM29_IOMMU_STATE *st,
                           const BC250_WDDM29_APERTURE_DESC *ap,
                           const DXGKARG_BUILDPAGINGBUFFER *build,
                           const DXGKARG_BEGINEXCLUSIVEACCESS *beginArg,
                           const DXGKARG_ENDEXCLUSIVEACCESS *endArg,
                           unsigned long long *outPtes,
                           unsigned maxPtes,
                           unsigned *outWritten,
                           unsigned *outNext)
{
    unsigned q = 0u, rec = 0u;
    if (beginArg != NULL) {
        int rc = Bc250Wddm29BeginExclusiveStart(st, &q);
        if (rc == BC250_WDDM29_OK && q != 0u) {
            (void)Bc250Wddm29BeginExclusiveCommit(st, 1);
        }
        return rc;
    }
    if (endArg != NULL) {
        int rc = Bc250Wddm29EndExclusive(st, &rec);
        if (rc == BC250_WDDM29_OK && rec != 0u) {
            (void)Bc250Wddm29CompleteRecovery(st, st->DomainEpoch);
        }
        return rc;
    }
    if (build->Operation == DXGK_OPERATION_UNMAP_APERTURE_SEGMENT) {
        BC250_WDDM29_UNMAP_REQ ureq;
        ureq.SegmentId = build->UnmapApertureSegment.SegmentId;
        ureq.Reserved = 0u;
        ureq.OffsetInPages = build->UnmapApertureSegment.OffsetInPages;
        ureq.NumberOfPages = build->UnmapApertureSegment.NumberOfPages;
        ureq.DummyPage = (unsigned long long)build->UnmapApertureSegment.DummyPage.QuadPart;
        return Bc250Wddm29EmitUnmapAperture(st, ap, &ureq, build->MultipassOffset, outPtes, maxPtes, outWritten, outNext);
    }
    {
        BC250_WDDM29_MAP2_REQ req;
        req.SegmentId = build->MapApertureSegment2.SegmentId;
        req.FlagsValue = build->MapApertureSegment2.Flags.Value;
        req.AdlOffset = build->MapApertureSegment2.AdlOffset;
        req.Reserved = 0u;
        req.OffsetInPages = build->MapApertureSegment2.OffsetInPages;
        req.NumberOfPages = build->MapApertureSegment2.NumberOfPages;
        req.RawAdl = &build->MapApertureSegment2.Adl;
        return Bc250Wddm29EmitMapAperture2(st, ap, &req, build->MultipassOffset, outPtes, maxPtes, outWritten, outNext);
    }
}
'@ | Set-Content -Encoding ascii $kernWdk
    & (Join-Path $bin 'cl.exe') @kernFlags @incKern "/Fo$Out\wddm29_iommu_wdk_abi_msvc.obj" $kernWdk
    if ($LASTEXITCODE -ne 0) { throw 'wddm29 iommu bridge WDK ABI MSVC probe failed' }

    # Probe 2: upstream amdgpu.h + navi10_enum.h GART PTE flag parity.
    $kernPte = Join-Path $probeDir 'wddm29_iommu_pte_parity.c'
    @'
#include "bc250_gfx.h"
#include "navi10_enum.h"
#include "wddm29_iommu_bridge.h"

typedef char pte_valid_ok[(BC250_WDDM29_PTE_VALID == AMDGPU_PTE_VALID) ? 1 : -1];
typedef char pte_sys_ok[(BC250_WDDM29_PTE_SYSTEM == AMDGPU_PTE_SYSTEM) ? 1 : -1];
typedef char pte_snoop_ok[(BC250_WDDM29_PTE_SNOOPED == AMDGPU_PTE_SNOOPED) ? 1 : -1];
typedef char pte_exec_ok[(BC250_WDDM29_PTE_EXECUTABLE == AMDGPU_PTE_EXECUTABLE) ? 1 : -1];
typedef char pte_rd_ok[(BC250_WDDM29_PTE_READABLE == AMDGPU_PTE_READABLE) ? 1 : -1];
typedef char pte_wr_ok[(BC250_WDDM29_PTE_WRITEABLE == AMDGPU_PTE_WRITEABLE) ? 1 : -1];
typedef char pte_uc_ok[(BC250_WDDM29_PTE_MTYPE_UC == AMDGPU_PTE_MTYPE_NV10(0ULL, MTYPE_UC)) ? 1 : -1];
typedef char pte_coh_ok[(BC250_WDDM29_GART_FLAGS_COHERENT == 0x0003000000000077ULL) ? 1 : -1];
typedef char pte_ncoh_ok[(BC250_WDDM29_GART_FLAGS_NONCOHERENT == 0x0003000000000073ULL) ? 1 : -1];

int bc250_wddm29_pte_probe(const BC250_WDDM29_IOMMU_STATE *st);
int bc250_wddm29_pte_probe(const BC250_WDDM29_IOMMU_STATE *st)
{
    return Bc250Wddm29AllowGpuWork(st);
}
'@ | Set-Content -Encoding ascii $kernPte
    & (Join-Path $bin 'cl.exe') @kernFlags @incKern "/Fo$Out\wddm29_iommu_pte_parity_msvc.obj" $kernPte
    if ($LASTEXITCODE -ne 0) { throw 'wddm29 iommu bridge PTE parity MSVC probe failed' }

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
        "/I$repo\driver\kmd",
        "/I$repo\driver\shim\include",
        "/I$repo\driver\amdgpu-import",
        "/I$repo\third_party\linux-amdgpu",
        "/imsvc$wdk\Include\$KitVersion\km",
        "/imsvc$wdk\Include\$KitVersion\km\crt",
        "/imsvc$wdk\Include\$KitVersion\shared",
        "/imsvc$sdk\Include\$KitVersion\shared",
        "/imsvc$sdk\Include\$KitVersion\um"
    )
    & $clang @clangKernFlags @incClangKern "/Fo$Out\wddm29_iommu_wdk_abi_clang.obj" $kernWdk
    if ($LASTEXITCODE -ne 0) { throw 'wddm29 iommu bridge WDK ABI clang-cl probe failed' }
    & $clang @clangKernFlags @incClangKern "/Fo$Out\wddm29_iommu_pte_parity_clang.obj" $kernPte
    if ($LASTEXITCODE -ne 0) { throw 'wddm29 iommu bridge PTE parity clang-cl probe failed' }
}

. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\wddm29_iommu_bridge_test.exe"
