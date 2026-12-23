# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Step 0 of the device admission on the host: driver/kmd/device_admission.h and device_admission.c.
#
#   pwsh -NoProfile -File driver\kmd\test\run_device_admission.ps1 -Root P:\BC-250 -Out <dir> [-Mutation <name>]
#
# Each mutation removes one rule from a copy of the sources, and the test must then fail:
#   row        a function without a row in the table is admitted with the first row
#   board      the conditions of a row (subsystem, revision) are ignored
#   procedure  a row without a start procedure for its block versions is admitted
#   ending     text behind the revision is ignored, so an instance ID passes for a hardware ID
param([Parameter(Mandatory=$true)][string]$Root,[Parameter(Mandatory=$true)][string]$Out,
      [ValidateSet('none','row','board','procedure','ending')][string]$Mutation='none')
$ErrorActionPreference='Stop'
$repo=(Resolve-Path "$PSScriptRoot/../../..").Path
New-Item -ItemType Directory -Force $Out | Out-Null
$Out=(Resolve-Path $Out).Path;$env:TEMP=$Out;$env:TMP=$Out
$admission=Get-Content -Raw "$repo/driver/kmd/device_admission.h"
$profiles=Get-Content -Raw "$repo/driver/kmd/device_profile.h"
function Edit([string]$Text,[string]$Old,[string]$New) {
    if($Text.Split(@($Old),[StringSplitOptions]::None).Count -ne 2){throw "The mutation '$Mutation' does not find its line one time"}
    return $Text.Replace($Old,$New)
}
switch($Mutation) {
    'row'       {$admission=Edit $admission 'return BC250_ADMISSION_NO_ROW;' '{ *row = rows; return BC250_ADMISSION_ADMITTED; }'}
    'board'     {$profiles=Edit $profiles '(rows[i].MatchFlags & BC250_MATCH_SUBSYSTEM) != 0u' '(rows[i].MatchFlags & 0u) != 0u'}
    'procedure' {$admission=Edit $admission 'if (Bc250StartProcedureOf(found) == BC250_PROCEDURE_NONE) return BC250_ADMISSION_NO_PROCEDURE;' ''}
    'ending'    {$admission=Edit $admission 'if (at >= characters || text[at] != 0) return 0;' ''}
}
[IO.File]::WriteAllText("$Out/device_admission.h",$admission)
[IO.File]::WriteAllText("$Out/device_profile.h",$profiles)
$source=[regex]::Replace((Get-Content -Raw "$repo/driver/kmd/device_admission.c"),'(?m)^#include[^\r\n]*','')
$template=Get-Content -Raw "$PSScriptRoot/device_admission_test.c"
if($template.Split(@('/* ACTUAL_ADMISSION */'),[StringSplitOptions]::None).Count -ne 2){throw 'The test has no single place for the source'}
[IO.File]::WriteAllText("$Out/actual.c",$template.Replace('/* ACTUAL_ADMISSION */',$source))
$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$sdk="$Root\toolchain\nuget\microsoft.windows.sdk.cpp\c";$libs="$Root\toolchain\nuget\microsoft.windows.sdk.cpp.x64\c"
$env:INCLUDE='';$env:LIB=''
& "$($msvc.FullName)\bin\Hostx64\x64\cl.exe" /nologo /TC /W4 /WX /O2 /MT "/I$Out" "/I$repo\driver\kmd" "/I$($msvc.FullName)\include" "/I$sdk\Include\10.0.26100.0\ucrt" "/I$sdk\Include\10.0.26100.0\um" "/I$sdk\Include\10.0.26100.0\shared" "/Fo$Out\" "/Fe$Out\device_admission_test.exe" "$Out\actual.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64" kernel32.lib
if($LASTEXITCODE -ne 0){throw 'Device admission test compile failed'}
$lines=@(& "$Out/device_admission_test.exe");$code=$LASTEXITCODE;$lines | Tee-Object "$Out/test.log"
if($Mutation -eq 'none'){exit $code}
if($code -ne 1 -or -not ($lines -match '^FAIL')){throw "The test passes without the rule '$Mutation'"}
"mutation ${Mutation}: caught"
exit 0
