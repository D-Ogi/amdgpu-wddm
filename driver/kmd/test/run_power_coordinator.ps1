# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param([string]$Root=$(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),[string]$Out="$Root\scratch\m9\power-coordinator",[string]$Source='',[switch]$OldDisplayGate,[switch]$OldPostGate,[switch]$ForcedD1,[switch]$WitnessIgnored,[switch]$FailedRestoreActive,[switch]$LostBeforeWitness,[switch]$NoFirmwareHold,[switch]$NoResumeOutput,[switch]$NoProfileGuard,[switch]$NoDownProfileGuard,[switch]$NoDownDisplayGuard,[switch]$NoRestoreDisplayGuard,[switch]$NoResumeNotifyGuard,[switch]$NoThermalBoardGuard)
$ErrorActionPreference='Stop'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
if(-not $Source){$Source="$repo\driver\kmd\power.c"}
$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$cl="$($msvc.FullName)\bin\Hostx64\x64\cl.exe"
$sdk="$Root\toolchain\nuget\microsoft.windows.sdk.cpp\c"
$libs="$Root\toolchain\nuget\microsoft.windows.sdk.cpp.x64\c"
New-Item -ItemType Directory -Force $Out | Out-Null
# BD-343 negative control: the resume does not set the output state again from the reported child.
if($NoResumeOutput){
  $text=[IO.File]::ReadAllText($Source)
  $cut=[regex]::Replace($text,'(?m)^[ \t]*StartHealthOutput\(Device,Device->DisplayStart,ConnectorChildConnected\(Device\)\);\r?\n','')
  if($cut -eq $text){throw 'NoResumeOutput: the resume output call is not in the source'}
  $Source=Join-Path $Out 'power_no_resume_output.c';[IO.File]::WriteAllText($Source,$cut)
}
$env:TEMP="$Root\scratch\tmp"; $env:TMP=$env:TEMP
& python "$PSScriptRoot\generate_power_coordinator_test.py" --source $Source --out "$Out\power_coordinator_actual.c" @(if($OldDisplayGate){'--old-display-gate'}) @(if($OldPostGate){'--old-post-gate'}) @(if($ForcedD1){'--forced-d1'}) @(if($WitnessIgnored){'--witness-ignored'}) @(if($FailedRestoreActive){'--failed-restore-active'}) @(if($LostBeforeWitness){'--lost-before-witness'}) @(if($NoFirmwareHold){'--no-firmware-hold'}) @(if($NoProfileGuard){'--no-profile-guard'}) @(if($NoDownProfileGuard){'--no-down-profile-guard'}) @(if($NoDownDisplayGuard){'--no-down-display-guard'}) @(if($NoRestoreDisplayGuard){'--no-restore-display-guard'}) @(if($NoResumeNotifyGuard){'--no-resume-notify-guard'}) @(if($NoThermalBoardGuard){'--no-thermal-board-guard'})
if($LASTEXITCODE -ne 0){throw 'Source extraction failed'}
& $cl /nologo /TC /W4 /WX /O2 /MT "/I$repo\driver\kmd" "/I$repo\third_party\linux-amdgpu" "/I$($msvc.FullName)\include" "/I$sdk\Include\10.0.26100.0\ucrt" "/Fo$Out\" "/Fe$Out\power_coordinator_test.exe" "$Out\power_coordinator_actual.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if($LASTEXITCODE -ne 0){throw 'Host build failed'}
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\power_coordinator_test.exe"
