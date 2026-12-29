# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Host test of guard.c summary buffer, display.c LogEscape/LogSummaryNote, and wddm.c WddmSummary ordering.
#
#   pwsh -NoProfile -File driver\kmd\test\run_log_summary.ps1 -Root P:\BC-250 -Out <dir> [-Mutation <name>]
param(
    [Parameter(Mandatory=$true)][string]$Root,
    [Parameter(Mandatory=$true)][string]$Out,
    [ValidateSet('none','old-order','zero-dropped','no-ex-tail')][string]$Mutation='none'
)
$ErrorActionPreference='Stop'
$kmd=(Resolve-Path (Join-Path $PSScriptRoot '..')).Path
New-Item -ItemType Directory -Force $Out | Out-Null
$Out=(Resolve-Path $Out).Path;$env:TEMP=$Out;$env:TMP=$Out
function Get-Part([string]$Text,[string]$File,[string]$From,[string]$To) {
    $first=$Text.IndexOf($From,[StringComparison]::Ordinal)
    $last=$Text.IndexOf($To,[Math]::Max($first,0),[StringComparison]::Ordinal)
    if($first -lt 0 -or $last -lt 0){throw "$File has no part from '$From' to '$To'"}
    return $Text.Substring($first,$last-$first)
}
$guard=(Get-Content -Raw "$kmd\guard.c").Replace("`r`n","`n")
$display=(Get-Content -Raw "$kmd\display.c").Replace("`r`n","`n")
$wddm=(Get-Content -Raw "$kmd\wddm.c").Replace("`r`n","`n")
$guardRing=(Get-Part $guard 'guard.c' '#define BC250_LOG_TAIL_LINES' 'static NTSTATUS OpenParameters')+
    (Get-Part $guard 'guard.c' 'void GuardLog(_In_z_' '// For the bugcheck callback')+
    (Get-Part $guard 'guard.c' 'void GuardLogStats(' '// ---- the log, kept')
$displayLog=Get-Part $display 'display.c' 'static void LogSummaryNote(' 'static void WaveEscape('
$wddmDdi=Get-Part $wddm 'wddm.c' 'typedef enum _BC250_WDDM_DDI' '// CollectDbgInfo is a Level Zero DDI'
$wddmSummary=Get-Part $wddm 'wddm.c' 'static void WddmStdAllocSummary(' '// BC250_ESCAPE_GET_INFO'
$extraDefines=@('-DAMDGPU_WDDM_LAB_FLAVOUR')
if(!$guardRing.Contains('GuardLogSummaryDropped(')){
    $extraDefines+='-DBC250_TEST_NO_SUMMARY_DROPPED'
}
if($Mutation -eq 'zero-dropped'){
    $live='dropped = g_SummaryDropped;'
    if(!$guardRing.Contains($live)){throw 'negative control zero-dropped: GuardLogSummaryDropped body moved'}
    $guardRing=$guardRing.Replace($live,'dropped = 0ul;')
} elseif($Mutation -eq 'no-ex-tail'){
    $live='logEx->SummaryDropped = summaryDropped;'
    if(!$displayLog.Contains($live)){throw 'negative control no-ex-tail: LogEscape SummaryDropped store moved'}
    $displayLog=$displayLog.Replace($live,'logEx->SummaryDropped = 0ul;')
} elseif($Mutation -eq 'old-order'){
    $live='WddmSummaryCore(wddm);'
    if(!$wddmSummary.Contains($live)){throw 'negative control old-order: WddmSummaryCore call moved'}
    $wddmSummary=$wddmSummary.Replace($live,"Bd289ProbeSummary();`n    WddmSummaryRecords(wddm);`n    WddmSummaryCore(wddm);")
}
$test=(Get-Content -Raw "$PSScriptRoot\log_summary_test.c").Replace("`r`n","`n")
$combined=$test.Replace('/* ACTUAL_WDDM_DDI_ENUM */',$wddmDdi).Replace('/* ACTUAL_GUARD_RING */',$guardRing).Replace('/* ACTUAL_WDDM_SUMMARY */',$wddmSummary).Replace('/* ACTUAL_DISPLAY_LOG */',$displayLog)
[IO.File]::WriteAllText("$Out\log_summary_test.c",$combined)
$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=(Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1).FullName
$sdk="$Root\toolchain\nuget\microsoft.windows.sdk.cpp\c";$libs="$Root\toolchain\nuget\microsoft.windows.sdk.cpp.x64\c"
$env:INCLUDE='';$env:LIB=''
& "$msvc\bin\Hostx64\x64\cl.exe" /nologo /TC /W4 /WX /wd4505 /wd4127 /O2 /MT @extraDefines "/I$kmd" "/I$msvc\include" "/I$sdk\Include\10.0.26100.0\ucrt" `
    "/Fo$Out\" "/Fe$Out\log_summary_test.exe" "$Out\log_summary_test.c" /link "/LIBPATH:$msvc\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if($LASTEXITCODE){throw 'log summary host build failed'}
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\log_summary_test.exe"
