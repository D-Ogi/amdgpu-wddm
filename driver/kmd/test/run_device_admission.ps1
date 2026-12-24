# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# The device admission by the PCI identity, on the host: driver/kmd/device_admission.h and device_admission.c.
#
#   pwsh -NoProfile -File driver\kmd\test\run_device_admission.ps1 -Root P:\BC-250 -Out <dir> [-Mutation <name>]
#
# Each mutation removes one rule from a copy of the sources, and the test must then fail:
#   row        a function without a row in the table is admitted with the first row
#   subsystem  the subsystem that a row names is ignored
#   revision   the revision that a row names is ignored
#   procedure  a row without a start procedure for its block versions is admitted
#   topology   a row that leaves a part of its shader topology at zero is admitted
#   ending         text behind the revision is ignored, so an instance ID passes for a hardware ID
#   inventory-only lab-only InventoryOnly admission skips the == 1 and INVENTORY_TABLE bounds
param([switch]$Capture,[Parameter(Mandatory=$true)][string]$Root,[Parameter(Mandatory=$true)][string]$Out,
      [ValidateSet('none','row','subsystem','revision','procedure','topology','ending','inventory-only')][string]$Mutation='none')
$ErrorActionPreference='Stop'
if($Mutation -eq 'inventory-only'){$Capture=$true}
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
    'subsystem' {$profiles=Edit $profiles '(row->MatchFlags & BC250_MATCH_SUBSYSTEM) != 0u' '(row->MatchFlags & 0u) != 0u'}
    'revision'  {$profiles=Edit $profiles '(row->MatchFlags & BC250_MATCH_REVISION) != 0u' '(row->MatchFlags & 0u) != 0u'}
    'procedure' {
        if ($Capture) {
            $admission=Edit $admission 'if (Bc250StartProcedureOf(found) == BC250_PROCEDURE_NONE &&' 'if (found == NULL &&'
        } else {
            $admission=Edit $admission 'if (Bc250StartProcedureOf(found) == BC250_PROCEDURE_NONE) return BC250_ADMISSION_NO_PROCEDURE;' ''
        }
    }
    'topology'  {$profiles=Edit $profiles ' || row->ShaderEngines == 0u || row->ShPerSe == 0u || row->WgpsPerSa == 0u' ''}
    'ending'    {$admission=Edit $admission 'if (at >= characters || text[at] != 0) return 0;' ''}
    'inventory-only' {$admission=Edit $admission '!(found->InventoryOnly == 1u && found->Inventory == BC250_INVENTORY_TABLE)' '!(found->InventoryOnly != 0u)'}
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
$extra = @()
if($Capture){$extra += '/DAMDGPU_WDDM_LAB_FLAVOUR'}
& "$($msvc.FullName)\bin\Hostx64\x64\cl.exe" @extra /nologo /TC /W4 /WX /O2 /MT "/I$Out" "/I$repo\driver\kmd" "/I$($msvc.FullName)\include" "/I$sdk\Include\10.0.26100.0\ucrt" "/I$sdk\Include\10.0.26100.0\um" "/I$sdk\Include\10.0.26100.0\shared" "/Fo$Out\" "/Fe$Out\device_admission_test.exe" "$Out\actual.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64" kernel32.lib
if($LASTEXITCODE -ne 0){throw 'Device admission test compile failed'}
$lines=@(& "$Out/device_admission_test.exe");$code=$LASTEXITCODE;$lines | Tee-Object "$Out/test.log"
if($Mutation -eq 'none'){exit $code}
if($code -ne 1 -or -not ($lines -match '^FAIL')){throw "The test passes without the rule '$Mutation'"}
"mutation ${Mutation}: caught"
exit 0
