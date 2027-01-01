# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param([string]$Root=$(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),[string]$Out="$Root\scratch\build\dpc-report-coalesce")
$ErrorActionPreference='Stop'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$env:TEMP=Join-Path $Root 'scratch\tmp';$env:TMP=$env:TEMP
New-Item -ItemType Directory -Force $Out|Out-Null

$text=Get-Content "$repo\driver\kmd\wddm.c" -Raw

function ExtractBlock([string]$src,[string]$start,[string]$end,[string]$label){
    $a=$src.IndexOf($start)
    if($a -lt 0){throw "$label start not found: $start"}
    $b=$src.IndexOf($end,$a)
    if($b -le $a){throw "$label end not found: $end"}
    return $src.Substring($a,$b-$a)
}

$retry = [regex]::Matches($text, '(?m)^#define BC250_WDDM_REPORT_RETRY_MAX [^\r\n]+')
if ($retry.Count -ne 1) { throw "BC250_WDDM_REPORT_RETRY_MAX: $($retry.Count) definitions in wddm.c, 1 expected" }
# The report path asks WddmNodeRingPendingLocked, which the Phoenix branch of wddm.c defines as a function over
# the node's ring and the other branch as a macro over the pending query of one ring. Both branches come out, so
# the host build takes the branch of its own flavour instead of a restated one.
$nodeRing = [regex]::Match($text, '(?s)#if defined\(AMDGPU_WDDM_LAB_FLAVOUR\) && defined\(AMDGPU_WDDM_PHOENIX_KMD\)\r?\nstatic BOOLEAN WddmNodeRingPendingLocked\(.*?#endif\r?\n')
if(-not $nodeRing.Success){throw 'wddm.c: the WddmNodeRingPendingLocked block is not there any more'}
$inc = $retry[0].Value + "`r`n" + $nodeRing.Value +
       (ExtractBlock $text 'static BOOLEAN WddmReportCore(' 'static BOOLEAN WddmReportOtgVsync(' 'WddmReport') + "`r`n" +
       (ExtractBlock $text 'static void WddmPairingReport(' '// The one place that calls DxgkCbNotifyDpc' 'WddmPairingReport') + "`r`n" +
       (ExtractBlock $text 'static void WddmNotifyDpcNow(' '// Caller holds Lock. TRUE when any node has a pending' 'WddmNotifyDpcNow') + "`r`n" +
       (ExtractBlock $text 'static BOOLEAN WddmHasPendingReportLocked(' 'static void WddmRecordCompletionLocked(' 'WddmHasPendingReportLocked') + "`r`n" +
       (ExtractBlock $text 'void WddmGpuFencesFromDpc(' '#if defined(AMDGPU_WDDM_LAB_FLAVOUR)' 'WddmGpuFencesFromDpc') + "`r`n" +
       (ExtractBlock $text 'static BOOLEAN WddmPublishReports(' 'static void WddmReportDpcRoutine(' 'WddmPublishReports') + "`r`n" +
       (ExtractBlock $text 'static void WddmReportDpcRoutine(' '// Sample one stable programming generation' 'WddmReportDpcRoutine') + "`r`n" +
       (ExtractBlock $text 'void WddmDpc(' '// ---- the memory segment' 'WddmDpc')

[IO.File]::WriteAllText("$Out\dpc_report_coalesce_actual.inc",$inc)
Copy-Item "$PSScriptRoot\dpc_report_coalesce_test.c" "$Out\test.c" -Force

$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$sdk=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp\c';$libs=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp.x64\c'
& "$($msvc.FullName)\bin\Hostx64\x64\cl.exe" /nologo /TC /W4 /WX /wd4201 /wd4127 /O2 /MT "/I$repo\driver\kmd" "/I$repo\driver\shim\include" "/I$($msvc.FullName)\include" "/I$sdk\Include\10.0.26100.0\ucrt" "/Fo$Out\" "/Fe$Out\dpc_report_coalesce_test.exe" "$Out\test.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if($LASTEXITCODE -ne 0){throw 'DPC report coalesce host build failed'}
& "$Out\dpc_report_coalesce_test.exe"
exit $LASTEXITCODE
