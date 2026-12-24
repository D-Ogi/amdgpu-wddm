# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param([string]$Root=$(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),[string]$Out="$Root\scratch\build\connection-change",[switch]$CounterReset,[switch]$KeepLastStates)
# Host control of connection_change.h: the queue of DxgkDdiQueryConnectionChange (docs/archive/design/set-timings-from-vidpn.md).
# The header under test is copied next to the build, so that a negative control changes the copy and never the tree
# (/I$Out comes first, so the copy wins).
# -CounterReset: a start sets the identifier counter back to the seed, so an identifier goes back.
# -KeepLastStates: a start keeps the last state of each target, so ENABLEHPD queues no unchanged monitor.
# Each control must fail the test.
$ErrorActionPreference='Stop'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$env:TEMP=Join-Path $Root 'scratch\tmp';$env:TMP=$env:TEMP
New-Item -ItemType Directory -Force $Out | Out-Null
$h=Get-Content "$repo\driver\kmd\connection_change.h" -Raw
if($CounterReset){
    $live='    Queue->Count = 0;'
    if(!$h.Contains($live)){throw 'negative control: the start reset moved'}
    $h=$h.Replace($live,"$live`n    Queue->NextId = Queue->Seed + 1;")
}
if($KeepLastStates){
    $live='    for (i = 0; i < WDDM_CONNECTION_TARGETS; i++) WddmConnectionForget(&Queue->Targets[i]);'
    if(!$h.Contains($live)){throw 'negative control: the target reset moved'}
    $h=$h.Replace($live,'    (void)i;')
}
[IO.File]::WriteAllText((Join-Path $Out 'connection_change.h'),$h)
Copy-Item "$repo\driver\kmd\set_timings.h" (Join-Path $Out 'set_timings.h') -Force
$src=(Get-Content "$repo\driver\kmd\connection_change.c" -Raw)
$start=$src.IndexOf('#define WDDM_DDCT_UNINITIALIZED')
if($start -lt 0){throw 'connection_change.c anchor moved'}
[IO.File]::WriteAllText((Join-Path $Out 'connection_change_actual.inc'),$src.Substring($start))
$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$sdk=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp\c';$libs=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp.x64\c'
& "$($msvc.FullName)\bin\Hostx64\x64\cl.exe" /nologo /TC /W4 /WX /wd4127 /O2 /MT "/I$Out" "/I$repo\driver\kmd" "/I$($msvc.FullName)\include" "/I$sdk\Include\10.0.26100.0\ucrt" "/Fo$Out\" "/Fe$Out\connection_change_test.exe" "$PSScriptRoot\connection_change_test.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if($LASTEXITCODE -ne 0){throw 'connection change host build failed'}
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\connection_change_test.exe"
