# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = "$Root\scratch\build\wddm29-iommu-wiring",
    [string]$Kits = "$Root\toolchain\nuget",
    [string]$KitVersion = '10.0.26100.0',
    [ValidateSet('', 'AllowStartedBeginExclusive', 'SkipExclusiveBlockingSync', 'SkipEndRecoveryRefusal', 'SkipPowerExclusiveGuard', 'SkipPagingExclusiveGuard', 'SkipSubmitCmdExclusiveGuard', 'SkipSubmitVirtualExclusiveGuard', 'SkipStartEntryExclusiveGuard')]
    [string]$Mutation = ''
)
# Spliced production host control for WDDM 2.9 IOMMU exclusive-access wiring
# across driver/kmd/wddm.c, driver/kmd/pnp.c, and driver/kmd/bc250kmd.h.
# Verifies WddmBuildTable / WddmCheckReserved / readiness flags, compiles and
# executes spliced production DDIs and guards under BOTH MSVC cl.exe and
# clang-cl (/W4 /WX /clang:-Wall /clang:-Wextra), plus 8 independent single-site
# negative controls via host_native.ps1.
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$tmpDir = Join-Path $Out 'tmp'
$env:TEMP = $tmpDir
$env:TMP = $tmpDir
$env:INCLUDE = ''
$env:LIB = ''
New-Item -ItemType Directory -Force $Out, $tmpDir | Out-Null

. "$PSScriptRoot\host_native.ps1"

$summaryPattern = '^wddm29_iommu_wiring_test: (?<checks>\d+) checks, (?<failures>\d+) failures$'

function Edit-Count([string]$text, [string]$old, [string]$new, [int]$expected, [string]$label) {
    $hits = ([regex]::Matches($text, [regex]::Escape($old))).Count
    if ($hits -ne $expected) { throw "negative control ($label): expected $expected match(es), got $hits" }
    return $text.Replace($old, $new)
}

function SliceBetween([string]$text, [string]$startMarker, [string]$endMarker, [string]$label) {
    $a = $text.IndexOf($startMarker, [StringComparison]::Ordinal)
    if ($a -lt 0) { throw "slice start marker not found ($label): $startMarker" }
    $b = $text.IndexOf($endMarker, $a + $startMarker.Length, [StringComparison]::Ordinal)
    if ($b -lt 0) { throw "slice end marker not found ($label): $endMarker" }
    return $text.Substring($a, $b - $a)
}

$wddmSrc = (Get-Content "$repo\driver\kmd\wddm.c" -Raw).Replace("`r`n", "`n")
$pnpSrc = (Get-Content "$repo\driver\kmd\pnp.c" -Raw).Replace("`r`n", "`n")
$hdrSrc = (Get-Content "$repo\driver\kmd\bc250kmd.h" -Raw).Replace("`r`n", "`n")

# Static source-contract checks (only on positive run).
if (-not $Mutation) {
    foreach ($req in @(
        '#define BC250_WDDM_EXCLUSIVE_ACCESS_IMPLEMENTED 0',
        '#define BC250_WDDM_MAP_APERTURE2_IMPLEMENTED    0',
        'C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiBeginExclusiveAccess) >= BC250_WDDM_TABLE_TAIL_START);',
        'C_ASSERT(FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiEndExclusiveAccess) >= BC250_WDDM_TABLE_TAIL_START);',
        'offset != FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiBeginExclusiveAccess) &&',
        'offset != FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiEndExclusiveAccess) &&',
        'Data->DxgkDdiBeginExclusiveAccess = Bc250WddmBeginExclusiveAccess;',
        'Data->DxgkDdiEndExclusiveAccess = Bc250WddmEndExclusiveAccess;'
    )) {
        if (-not $wddmSrc.Contains($req)) { throw "wddm.c missing required WDDM 2.9 exclusive-access contract line: $req" }
    }
    foreach ($req in @(
        'ExInitializeFastMutex(&device->IommuLock);',
        'Bc250Wddm29IommuInit(&device->Iommu, Bc250DeviceProfileDmaAddressBits(profile));',
        'Bc250Wddm29SetAdapterStarted(&device->Iommu, 1u);',
        # One function holds the IOMMU part of every stop, and every stop path calls it.
        'static void IommuAdapterStop(_Inout_ BC250_DEVICE* Device)',
        'Bc250Wddm29SetAdapterStarted(&Device->Iommu, 0u);',
        'IommuAdapterStop(device);'
    )) {
        if (-not $pnpSrc.Contains($req)) { throw "pnp.c missing required WDDM 2.9 IOMMU lifecycle line: $req" }
    }
    if (-not $hdrSrc.Contains('#include "wddm29_iommu_bridge.h"')) {
        throw 'bc250kmd.h missing #include "wddm29_iommu_bridge.h"'
    }
}

function Generate-ActualInc([string]$mutName, [string]$stageDir) {
    New-Item -ItemType Directory -Force $stageDir | Out-Null
    $w = $wddmSrc
    $p = $pnpSrc

    switch ($mutName) {
        '' { }
        'AllowStartedBeginExclusive' {
            $w = Edit-Count $w '(void)Bc250Wddm29BeginExclusiveCommit(&device->Iommu, 0);' '(void)Bc250Wddm29BeginExclusiveCommit(&device->Iommu, 1);' 1 $mutName
        }
        'SkipExclusiveBlockingSync' {
            $old = "        beginCount = device->Iommu.BeginCount;`n        InterlockedExchange(&device->IommuExclusiveBlocking, Bc250Wddm29ExclusiveBlocking(&device->Iommu));"
            $new = "        beginCount = device->Iommu.BeginCount;"
            $w = Edit-Count $w $old $new 1 $mutName
        }
        'SkipEndRecoveryRefusal' {
            $old = "    GuardLog(`"wddm: EndExclusiveAccess recovery backend not wired (epoch %llu)`", domainEpoch);`n    return STATUS_NOT_SUPPORTED;"
            $new = "    GuardLog(`"wddm: EndExclusiveAccess recovery backend not wired (epoch %llu)`", domainEpoch);`n    return STATUS_SUCCESS;"
            $w = Edit-Count $w $old $new 1 $mutName
        }
        'SkipPowerExclusiveGuard' {
            $p = Edit-Count $p 'if (iommuBlocking != 0) {' 'if (0 && iommuBlocking != 0) {' 1 $mutName
        }
        'SkipPagingExclusiveGuard' {
            $old = "    if (device != NULL && InterlockedCompareExchange(&device->IommuExclusiveBlocking, 0, 0) != 0) {`n        if (wddm != NULL) InterlockedIncrement(&wddm->PagingInnerFailures);"
            $new = "    if (0 && device != NULL && InterlockedCompareExchange(&device->IommuExclusiveBlocking, 0, 0) != 0) {`n        if (wddm != NULL) InterlockedIncrement(&wddm->PagingInnerFailures);"
            $w = Edit-Count $w $old $new 1 $mutName
        }
        'SkipSubmitCmdExclusiveGuard' {
            $old = "    if (device != NULL && InterlockedCompareExchange(&device->IommuExclusiveBlocking, 0, 0) != 0) {`n        if (pSubmitCommand->DmaBufferSubmissionStartOffset != pSubmitCommand->DmaBufferSubmissionEndOffset)"
            $new = "    if (0 && device != NULL && InterlockedCompareExchange(&device->IommuExclusiveBlocking, 0, 0) != 0) {`n        if (pSubmitCommand->DmaBufferSubmissionStartOffset != pSubmitCommand->DmaBufferSubmissionEndOffset)"
            $w = Edit-Count $w $old $new 1 $mutName
        }
        'SkipSubmitVirtualExclusiveGuard' {
            $old = "    if (device != NULL && InterlockedCompareExchange(&device->IommuExclusiveBlocking, 0, 0) != 0)`n    {"
            $new = "    if (0 && device != NULL && InterlockedCompareExchange(&device->IommuExclusiveBlocking, 0, 0) != 0)`n    {"
            $w = Edit-Count $w $old $new 1 $mutName
        }
        'SkipStartEntryExclusiveGuard' {
            $old = "    if (InterlockedCompareExchange(&device->IommuExclusiveBlocking, 0, 0) != 0) {`n        GuardLog(`"start: refused while IOMMU exclusive access active`");"
            $new = "    if (0 && InterlockedCompareExchange(&device->IommuExclusiveBlocking, 0, 0) != 0) {`n        GuardLog(`"start: refused while IOMMU exclusive access active`");"
            $p = Edit-Count $p $old $new 1 $mutName
        }
        default { throw "unknown mutation: $mutName" }
    }

    $exclDdis = SliceBetween $w 'static DXGKDDI_BEGINEXCLUSIVEACCESS Bc250WddmBeginExclusiveAccess;' 'void WddmBuildTable(_Out_ DRIVER_INITIALIZATION_DATA* Data)' 'exclusive-ddis'
    $pagingGuard = SliceBetween $w '    // WDDM 2.9 IOMMU exclusive-access guard: refuse paging buffer builds' '    // Which operations VidMm asks for' 'paging-guard'
    $submitCmdBody = SliceBetween $w 'static NTSTATUS Bc250WddmSubmitCommandImpl(' 'static DXGKDDI_SUBMITCOMMAND Bc250WddmSubmitCommand;' 'submit-cmd-body'
    $submitCmdAnchor = "                 node, pSubmitCommand->Flags.Value, pSubmitCommand->DmaBufferSegmentId, pSubmitCommand->DmaBufferSize);`n"
    $submitCmdGuard = (SliceBetween $submitCmdBody $submitCmdAnchor '    // Physical submission offsets and private-record offsets' 'submit-cmd-guard').Substring($submitCmdAnchor.Length)
    $submitVirtGuard = SliceBetween $w '    // WDDM 2.9 IOMMU exclusive-access guard: never touch GPU hardware' '    // Node 1 retrieves commands only' 'submit-virt-guard'
    # A power state of a child goes to its own path now, so the guard of the adapter starts at that branch.
    $powerGuard = SliceBetween $p "    if (DeviceUid != DISPLAY_ADAPTER_HW_ID)`n        return PnpHandleChildPowerState(" '    if (device->FullWddm && device->Started &&' 'power-guard'
    $powerBlocked = SliceBetween $p 'static BOOLEAN PnpIommuPowerBlocked(' "`nNTSTATUS Bc250SetPowerState(" 'power-blocked'
    $startAnchor = "    if (!device || !AdapterOwnerIs(device->PhysicalDeviceObject)) return STATUS_DEVICE_BUSY;`n"
    $startEntryGuard = (SliceBetween $p $startAnchor '    // M455: durable admission belongs to StartDevice' 'start-entry-guard').Substring($startAnchor.Length)
    # The stop block of pnp.c became one function. The whole function comes out, and the harness calls it under
    # the name its own checks use.
    $stopIommuBlock = SliceBetween $p "static void IommuAdapterStop(_Inout_ BC250_DEVICE* Device)`n{" "`nNTSTATUS Bc250StopDevice(" 'stop-iommu-cleanup'

    $inc = @"
/* Generated from driver/kmd/wddm.c and driver/kmd/pnp.c by run_wddm29_iommu_wiring.ps1 */
$exclDdis

static NTSTATUS ProductionBuildPagingExclusiveGuard(BC250_DEVICE *device, BC250_WDDM *wddm)
{
$pagingGuard
    (void)device;
    (void)wddm;
    return STATUS_SUCCESS;
}

static NTSTATUS ProductionSubmitCmdExclusiveGuard(BC250_DEVICE *device, const MOCK_SUBMIT_CMD *pSubmitCommand, UINT node)
{
$submitCmdGuard
    (void)device;
    (void)pSubmitCommand;
    (void)node;
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS ProductionSubmitVirtExclusiveGuard(BC250_DEVICE *device, const BC250_WDDM_OBJECT *context,
                                                   const MOCK_SUBMIT_VIRT *pSubmitCommand, UINT node)
{
$submitVirtGuard
    (void)device;
    (void)context;
    (void)pSubmitCommand;
    (void)node;
    return STATUS_NOT_SUPPORTED;
}

/* The power state of a child is another contract. Here the path only shows that the guard did not refuse it. */
typedef int HOST_POWER_ACTION_TYPE;
static NTSTATUS PnpHandleChildPowerState(BC250_DEVICE *device, ULONG DeviceUid, DEVICE_POWER_STATE DevicePowerState,
                                         HOST_POWER_ACTION_TYPE ActionType)
{
    (void)device;
    (void)DeviceUid;
    (void)DevicePowerState;
    (void)ActionType;
    return STATUS_SUCCESS;
}

$powerBlocked
static NTSTATUS ProductionSetPowerExclusiveGuard(BC250_DEVICE *device, ULONG DeviceUid, DEVICE_POWER_STATE DevicePowerState)
{
    const HOST_POWER_ACTION_TYPE ActionType = 0;
$powerGuard
    (void)device;
    (void)DeviceUid;
    (void)DevicePowerState;
    return STATUS_SUCCESS;
}

static NTSTATUS ProductionStartEntryExclusiveGuard(BC250_DEVICE *device)
{
$startEntryGuard
    (void)device;
    return STATUS_SUCCESS;
}

$stopIommuBlock

static void ProductionStopIommuCleanup(BC250_DEVICE *device)
{
    IommuAdapterStop(device);
}
"@
    [IO.File]::WriteAllText((Join-Path $stageDir 'wddm29_iommu_wiring_actual.inc'), $inc)
}

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
if (-not $vs) { throw 'Visual Studio not found' }
$msvc = Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
if (-not $msvc) { throw 'MSVC toolset directory not found' }
$bin = Join-Path $msvc.FullName 'bin\Hostx64\x64'
$sdk = Join-Path $Kits 'microsoft.windows.sdk.cpp\c'
$libs = Join-Path $Kits 'microsoft.windows.sdk.cpp.x64\c'

$llvmDir = Get-ChildItem (Join-Path $Root 'toolchain') -Directory -Filter 'llvm-*-win64' -ErrorAction SilentlyContinue |
    Sort-Object Name | Select-Object -Last 1
if (-not $llvmDir) { throw 'clang-cl toolchain directory (llvm-*-win64) not found' }
$clang = Join-Path $llvmDir.FullName 'bin\clang-cl.exe'
if (-not (Test-Path -LiteralPath $clang)) { throw "clang-cl.exe not found at $clang" }

function Get-IncArgs([string]$stageDir, [switch]$ClangSysInc) {
    $sysFlag = if ($ClangSysInc) { '/imsvc' } else { '/I' }
    return @(
        "/I$stageDir",
        "/I$repo\driver\kmd",
        "$sysFlag$($msvc.FullName)\include",
        "$sysFlag$sdk\Include\$KitVersion\ucrt",
        "$sysFlag$sdk\Include\$KitVersion\um",
        "$sysFlag$sdk\Include\$KitVersion\shared"
    )
}

function Build-Msvc([string]$workDir, [string]$exeName) {
    $inc = Get-IncArgs $workDir
    $exe = Join-Path $workDir $exeName
    $outTxt = & (Join-Path $bin 'cl.exe') /nologo /TC /W4 /WX /wd4201 /wd4127 /O2 /Zp8 /MT /D_CRT_SECURE_NO_WARNINGS @inc `
        "/Fo$workDir\" "/Fe$exe" "$PSScriptRoot\wddm29_iommu_wiring_test.c" `
        /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64" 2>&1
    if ($LASTEXITCODE -ne 0) {
        Write-Host ($outTxt -join "`n")
        throw "MSVC build failed ($exeName)"
    }
    return $exe
}

function Build-Clang([string]$workDir, [string]$exeName) {
    $inc = Get-IncArgs $workDir -ClangSysInc
    $exe = Join-Path $workDir $exeName
    $obj = Join-Path $workDir 'wddm29_iommu_wiring_test.obj'
    $cOut = & $clang /nologo /c /TC /W4 /WX /clang:-Wall /clang:-Wextra /wd4201 /wd4127 /O2 /Zp8 /MT /D_CRT_SECURE_NO_WARNINGS @inc `
        "/Fo$obj" "$PSScriptRoot\wddm29_iommu_wiring_test.c" 2>&1
    if ($LASTEXITCODE -ne 0) {
        Write-Host ($cOut -join "`n")
        throw "clang-cl compile failed ($exeName)"
    }
    $lOut = & (Join-Path $bin 'link.exe') /nologo /SUBSYSTEM:CONSOLE /MACHINE:X64 `
        "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64" `
        "/OUT:$exe" $obj 2>&1
    if ($LASTEXITCODE -ne 0) {
        Write-Host ($lOut -join "`n")
        throw "clang-cl link failed ($exeName)"
    }
    return $exe
}

if ($Mutation) {
    $mutDir = Join-Path $Out ("neg-$Mutation")
    Generate-ActualInc $Mutation $mutDir
    $mutExe = Build-Msvc $mutDir "wddm29_iommu_wiring_neg_$Mutation.exe"
    Exit-NativeTest $mutExe
}

$msvcDir = Join-Path $Out 'msvc'
Generate-ActualInc '' $msvcDir
$msvcExe = Build-Msvc $msvcDir 'wddm29_iommu_wiring_msvc.exe'
$msvcRes = Invoke-HostTest -Exe $msvcExe -Log (Join-Path $msvcDir 'wddm29_iommu_wiring_msvc.log') -Summary $summaryPattern -TimeoutSeconds 60
if ($msvcRes.Code -ne 0 -or $msvcRes.Failures -ne 0 -or $msvcRes.Checks -le 0) {
    throw "MSVC positive run failed: code=$($msvcRes.Code), checks=$($msvcRes.Checks), failures=$($msvcRes.Failures)"
}

$clangDir = Join-Path $Out 'clang'
Generate-ActualInc '' $clangDir
$clangExe = Build-Clang $clangDir 'wddm29_iommu_wiring_clang.exe'
$clangRes = Invoke-HostTest -Exe $clangExe -Log (Join-Path $clangDir 'wddm29_iommu_wiring_clang.log') -Summary $summaryPattern -TimeoutSeconds 60
if ($clangRes.Code -ne 0 -or $clangRes.Failures -ne 0 -or $clangRes.Checks -ne $msvcRes.Checks) {
    throw "clang-cl positive run failed: code=$($clangRes.Code), checks=$($clangRes.Checks), failures=$($clangRes.Failures)"
}

$allMutations = @(
    'AllowStartedBeginExclusive',
    'SkipExclusiveBlockingSync',
    'SkipEndRecoveryRefusal',
    'SkipPowerExclusiveGuard',
    'SkipPagingExclusiveGuard',
    'SkipSubmitCmdExclusiveGuard',
    'SkipSubmitVirtualExclusiveGuard',
    'SkipStartEntryExclusiveGuard'
)
foreach ($m in $allMutations) {
    $mutDir = Join-Path $Out ("neg-$m")
    Generate-ActualInc $m $mutDir
    $mutExe = Build-Msvc $mutDir "wddm29_iommu_wiring_neg_$m.exe"
    $nres = Invoke-HostTest -Exe $mutExe -Log (Join-Path $mutDir "wddm29_iommu_wiring_neg_$m.log") -Summary $summaryPattern -TimeoutSeconds 60
    if ($nres.Code -ne 1 -or $nres.Failures -le 0) {
        throw "NEGATIVE CONTROL FAILED ($m): code=$($nres.Code), failures=$($nres.Failures)"
    }
    Write-Host "[NEG-CTRL PASS] $m -> caught ($($nres.Failures) failure(s), exit 1)"
}

Write-Host "wddm29_iommu_wiring: MSVC ($($msvcRes.Checks)/0) + clang-cl ($($clangRes.Checks)/0) + $($allMutations.Count)/$($allMutations.Count) negative controls PASS"
exit 0
