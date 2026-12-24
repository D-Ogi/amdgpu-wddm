# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param([string]$Root=$(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),[string]$Out="$Root\scratch\build\set-timings",[switch]$WriteSeamless,[switch]$CopyOnNoWrite)
# Host control of set_timings.h: the decision of one path of DxgkDdiSetTimingsFromVidPn (docs/archive/design/set-timings-from-vidpn.md).
# The header under test is copied next to the build, so that a negative control changes the copy and never the tree
# (/I$Out comes first, so the copy wins). connection_change.h comes from the tree.
# -WriteSeamless: a write reports glitch cause 255, as if nothing changed on the screen.
# -CopyOnNoWrite: a request that writes nothing copies the last link change instead of a new one.
# Each control must fail the test.
$ErrorActionPreference='Stop'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$env:TEMP=Join-Path $Root 'scratch\tmp';$env:TMP=$env:TEMP
New-Item -ItemType Directory -Force $Out | Out-Null
$h=Get-Content "$repo\driver\kmd\set_timings.h" -Raw
if($WriteSeamless){
    $live='    if (Outcome->Result == WDDM_TIMING_NO_WRITE || Outcome->Result == WDDM_TIMING_REFUSED) return g;'
    if(!$h.Contains($live)){throw 'negative control: the no-write rule moved'}
    $h=$h.Replace($live,'    if (Outcome->Result <= WDDM_TIMING_REFUSED) return g;')
}
if($CopyOnNoWrite){
    $live='    if (Request == WDDM_TIMING_REQUEST_NONE) {'
    if(!$h.Contains($live)){throw 'negative control: the copy rule moved'}
    $h=$h.Replace($live,'    if (Request == WDDM_TIMING_REQUEST_NONE || Outcome->Result == WDDM_TIMING_NO_WRITE) {')
}
[IO.File]::WriteAllText((Join-Path $Out 'set_timings.h'),$h)
$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$sdk=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp\c';$libs=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp.x64\c'
& "$($msvc.FullName)\bin\Hostx64\x64\cl.exe" /nologo /TC /W4 /WX /wd4127 /O2 /MT "/I$Out" "/I$repo\driver\kmd" "/I$($msvc.FullName)\include" "/I$sdk\Include\10.0.26100.0\ucrt" "/Fo$Out\" "/Fe$Out\set_timings_test.exe" "$PSScriptRoot\set_timings_test.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if($LASTEXITCODE -ne 0){throw 'set timings host build failed'}
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\set_timings_test.exe"
