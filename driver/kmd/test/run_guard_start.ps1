# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = "$Root\scratch\build\guard144",
    [switch]$IgnoreDurability,
    [switch]$IgnoreConfirmEpoch,
    [switch]$IgnoreStageLock,
    [switch]$CutHistory,
    [switch]$IgnoreWaitingStarts
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$env:TEMP = Join-Path $Root 'scratch\tmp'; $env:TMP = $env:TEMP
New-Item -ItemType Directory -Force $Out | Out-Null

function Edit-Count([string]$Text, [string]$Old, [string]$New, [int]$Expected, [string]$Label) {
    $found = $Text.Split(@($Old), [StringSplitOptions]::None).Count - 1
    if ($found -ne $Expected) {
        throw "The mutation '$Label' expected $Expected match(es), found $found"
    }
    return $Text.Replace($Old, $New)
}

function Edit-One([string]$Text, [string]$Old, [string]$New, [string]$Label) {
    return Edit-Count $Text $Old $New 1 $Label
}

$source = (Get-Content (Join-Path $repo 'driver\kmd\guard.c') -Raw).Replace("`r`n", "`n")
$first = $source.IndexOf('ULONG GuardConsumeSetting(')
$last = $source.IndexOf('void GuardLog(', $first)
$code = $source.Substring($first, $last - $first)
if ($IgnoreDurability) {
    $code = Edit-Count $code 'return RequireDurable ? status : STATUS_SUCCESS;' 'return STATUS_SUCCESS;' 1 'IgnoreDurability-open'
    $code = Edit-Count $code 'if (RequireDurable) { ZwClose(key); KeReleaseMutex(&g_GuardBudgetLock, FALSE); return status; }' 'if (RequireDurable) { /* old ignored error */ }' 2 'IgnoreDurability-read-write'
    $code = Edit-Count $code 'if (RequireDurable) return status;' 'if (RequireDurable) { /* old ignored error */ }' 1 'IgnoreDurability-flush'
}
if ($IgnoreWaitingStarts) {
    $code = Edit-One $code 'Device->StartsConfirmed = countRead && starts == 0;' 'Device->StartsConfirmed = countRead;' 'IgnoreWaitingStarts'
}
[IO.File]::WriteAllText((Join-Path $Out 'guard_actual.inc'), $code)

# BD-090: the give-back after an orderly stop in a confirmed boot, to the stop record section.
$first = $source.IndexOf('// ---- BD-090:')
if ($first -lt 0) { throw 'guard.c has no BD-090 section' }
$last = $source.IndexOf('// StopDevice can follow', $first)
if ($last -lt 0) { $last = $source.Length }
$releaseCode = $source.Substring($first, $last - $first)
if ($IgnoreConfirmEpoch) {
    $releaseCode = Edit-One $releaseCode 'if (epoch == 0 || epoch != g_StartConfirmEpoch) {' 'if (epoch == 0) {' 'IgnoreConfirmEpoch'
}
[IO.File]::WriteAllText((Join-Path $Out 'release_actual.inc'), $releaseCode)

# Synchronized GuardStage / GuardLastStage slice (renamed so Bc250StartDevice still uses the admission counter mock).
$stageFirst = $source.IndexOf('static void StageHistoryAdd(BC250_STAGE Stage)')
$stageLast = $source.IndexOf('// A failed read is 0', $stageFirst)
if ($stageFirst -lt 0 -or $stageLast -lt 0) { throw 'guard.c GuardStage section not found' }
$stageCode = $source.Substring($stageFirst, $stageLast - $stageFirst)
$stageCode = $stageCode.Replace('void GuardStage(', 'static void RealGuardStage(').Replace('BC250_STAGE GuardLastStage(', 'static BC250_STAGE RealGuardLastStage(')
if ($IgnoreStageLock) {
    $stageCode = Edit-One $stageCode '    KeWaitForSingleObject(&g_GuardStageLock, Executive, KernelMode, FALSE, NULL);' '    (void)g_GuardStageLock;' 'IgnoreStageLock-acquire'
    $stageCode = $stageCode.Replace('KeReleaseMutex(&g_GuardStageLock, FALSE);', '(void)g_GuardStageLock;')
}
if ($CutHistory) {
    $stageCode = Edit-One $stageCode '        while (g_History[drop++] != L'' '') {}' '        drop += 64;' 'CutHistory'
}
[IO.File]::WriteAllText((Join-Path $Out 'stage_actual.inc'), $stageCode)

$source = (Get-Content (Join-Path $repo 'driver\kmd\wddm.c') -Raw).Replace("`r`n", "`n")
$first = $source.IndexOf('BOOLEAN WddmGateOpen('); $last = $source.IndexOf('// ---- the log ----', $first)
[IO.File]::WriteAllText((Join-Path $Out 'gate_actual.inc'), $source.Substring($first, $last - $first))

$source = (Get-Content (Join-Path $repo 'driver\kmd\pnp.c') -Raw).Replace("`r`n", "`n")
$first = $source.IndexOf('NTSTATUS Bc250StartDevice('); $last = $source.IndexOf('    device->StartInfo =', $first)
$pnp = $source.Substring($first, $last - $first)
# This gate ends at admission. The whole StartDevice/blank/unwind behavior is
# executed by run_start_record.ps1; its later-only local is unused in this slice.
$blankUse = if ($pnp -match '\bdisplayBlankOwned\b') { '    (void)displayBlankOwned;' } else { '' }
[IO.File]::WriteAllText((Join-Path $Out 'pnp_actual.inc'), $pnp + "    (void)DxgkStartInfo; (void)DxgkInterface;`n$blankUse`n    return STATUS_SUCCESS;`n}`n")
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'guard_start_test.c') -Destination (Join-Path $Out 'test.c') -Force

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$sdk = Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp\c'; $libs = Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp.x64\c'
$clFlags = @('/nologo', '/TC', '/W4', '/WX', '/O2', '/MT')
if ($IgnoreConfirmEpoch -or $IgnoreStageLock -or $IgnoreDurability) { $clFlags += @('/wd4189', '/wd4101') }
& "$($msvc.FullName)\bin\Hostx64\x64\cl.exe" $clFlags "/I$repo\driver\kmd" "/I$($msvc.FullName)\include" "/I$sdk\Include\10.0.26100.0\ucrt" "/Fo$Out\" "/Fe$Out\guard_test.exe" "$Out\test.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if ($LASTEXITCODE -ne 0) { throw 'guard host build failed' }
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\guard_test.exe"
