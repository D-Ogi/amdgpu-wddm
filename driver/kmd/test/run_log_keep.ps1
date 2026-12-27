# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# The kept log file of driver\kmd\guard.c on the host: the real ring, the real writer and a model of the file system.
# log_keep_test.c says what the test holds.
#
#   pwsh -NoProfile -File driver\kmd\test\run_log_keep.ps1 -Root P:\BC-250 -Out <dir> [-NoLock]
#
# -NoLock is the negative control: the keep and the start of an episode do not take the lock.
param([Parameter(Mandatory=$true)][string]$Root,[Parameter(Mandatory=$true)][string]$Out,[switch]$NoLock)
$ErrorActionPreference='Stop'
$kmd=(Resolve-Path (Join-Path $PSScriptRoot '..')).Path
New-Item -ItemType Directory -Force $Out | Out-Null
$Out=(Resolve-Path $Out).Path;$env:TEMP=$Out;$env:TMP=$Out
$source=(Get-Content -Raw "$kmd\guard.c").Replace("`r`n","`n")
if(!$source.Contains('KeInitializeMutex(&g_KeepLock, 0);')){throw 'guard.c: g_KeepLock is not initialized'}
function Get-Part([string]$From,[string]$To) {
    $first=$source.IndexOf($From,[StringComparison]::Ordinal)
    $last=$source.IndexOf($To,[Math]::Max($first,0),[StringComparison]::Ordinal)
    if($first -lt 0 -or $last -lt 0){throw "guard.c has no part from '$From' to '$To'"}
    return $source.Substring($first,$last-$first)
}
$ring=(Get-Part '#define BC250_LOG_TAIL_LINES' 'ULONGLONG GuardLogMilliseconds(void)')+(Get-Part 'void GuardLog(_In_z_' 'BOOLEAN GuardLogSummaryBegin(void)')+
    (Get-Part 'ULONG GuardLogSequence(void)' '// For the bugcheck callback')+(Get-Part 'void GuardLogStats(' '// ---- the log, kept')
$keep=(Get-Part '#define BC250_LOG_KEEP_LINE' 'static void KeepStatus(')+(Get-Part '// A new episode:' "#ifdef AMDGPU_WDDM_LAB_FLAVOUR`n// A recording needs")
if($NoLock) {
    $lock='KeWaitForSingleObject(&g_KeepLock, Executive, KernelMode, FALSE, NULL);';$unlock='KeReleaseMutex(&g_KeepLock, FALSE);'
    if($keep.Split(@($lock),[StringSplitOptions]::None).Count -ne 3 -or $keep.Split(@($unlock),[StringSplitOptions]::None).Count -ne 3){throw 'the control does not find the two uses of the lock'}
    $keep=$keep.Replace($lock,'').Replace($unlock,'')
}
$test=(Get-Content -Raw "$PSScriptRoot\log_keep_test.c").Replace("`r`n","`n")
[IO.File]::WriteAllText("$Out\log_keep_test.c",$test.Replace('/* ACTUAL_RING */',$ring).Replace('/* ACTUAL_KEEP */',$keep))
$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=(Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1).FullName
$sdk="$Root\toolchain\nuget\microsoft.windows.sdk.cpp\c";$libs="$Root\toolchain\nuget\microsoft.windows.sdk.cpp.x64\c"
$env:INCLUDE='';$env:LIB=''
& "$msvc\bin\Hostx64\x64\cl.exe" /nologo /TC /W4 /WX /wd4505 /O2 /MT "/I$kmd" "/I$msvc\include" "/I$sdk\Include\10.0.26100.0\ucrt" `
    "/Fo$Out\" "/Fe$Out\log_keep_test.exe" "$Out\log_keep_test.c" /link "/LIBPATH:$msvc\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if($LASTEXITCODE){throw 'log keep host build failed'}
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\log_keep_test.exe"
