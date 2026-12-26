# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# The start of the graphics hardware on the host: GfxInitializeHardware and SdmaIbStartupControl of driver/kmd/gfx.c, cut
# from the source. A stage or a step of the command processor that fails ends the start, and the report names it.
#
#   pwsh -NoProfile -File driver\kmd\test\run_cp_startup.ps1 -Root P:\BC-250 -Out <dir> [-Flavour lab] [-FailedStepIgnored]
#
# The lab flavour also has the SDMA copies before publication; the release flavour must not start one.
# -FailedStepIgnored removes the end of the start after a failed step, and the test must then fail.
param([string]$Root=$(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out="$Root\scratch\build\cp-startup",[ValidateSet('release','lab')][string]$Flavour='release',[switch]$FailedStepIgnored)
$ErrorActionPreference='Stop'
. "$PSScriptRoot\host_native.ps1"
$repo=(Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$sdk="$Root\toolchain\nuget\microsoft.windows.sdk.cpp\c"
$libs="$Root\toolchain\nuget\microsoft.windows.sdk.cpp.x64\c"
New-Item -ItemType Directory -Force $Out | Out-Null
$Out=(Resolve-Path $Out).Path
$env:TEMP="$Root\scratch\tmp"; $env:TMP=$env:TEMP
$arguments=@("$PSScriptRoot\generate_cp_startup_test.py","$Out\cp_startup_test.c")
if($FailedStepIgnored){$arguments+='--failed-step-ignored'}
& python @arguments
if($LASTEXITCODE -ne 0){throw 'Source extraction failed'}
$define=@(if($Flavour -eq 'lab'){'/DAMDGPU_WDDM_LAB_FLAVOUR'})
& "$($msvc.FullName)\bin\Hostx64\x64\cl.exe" /nologo /std:c11 /TC /W4 /WX /O2 /MT @define "/I$($msvc.FullName)\include" "/I$sdk\Include\10.0.26100.0\ucrt" "/Fo$Out\" "/Fe$Out\cp_startup_test.exe" "$Out\cp_startup_test.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if($LASTEXITCODE -ne 0){throw 'Host build failed'}
Exit-NativeTest "$Out\cp_startup_test.exe"
