# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# The admission that StartDevice makes, on the host: mmio.c MmioCheckResources and MmioFindRegisterBar, pnp.c PnpReadIdentity.
#
#   pwsh -NoProfile -File driver\kmd\test\run_start_admission.ps1 -Root P:\BC-250 -Out <dir> [-Mutation <name>]
#
# Each mutation removes one rule from a copy of the sources, and the test must then fail:
#   range     a device without the register range passes the check of the resources
#   length    a memory range of another length passes for the register range
#   list      a resource list that is not a WDM list is read as one
#   size      a field that is longer than its place is read
#   short     a read of the identity that gives fewer bytes counts as a good one
#   board          only the chip of the function is compared with the row, not its board
#   post-inventory post-InventoryAdmit start-procedure guard in pnp.c is bypassed
param([switch]$Capture, [Parameter(Mandatory=$true)][string]$Root,[Parameter(Mandatory=$true)][string]$Out,
      [ValidateSet('none','range','length','list','size','short','board','post-inventory')][string]$Mutation='none')
$ErrorActionPreference='Stop'
$repo=(Resolve-Path "$PSScriptRoot/../../..").Path
New-Item -ItemType Directory -Force $Out | Out-Null
$Out=(Resolve-Path $Out).Path;$env:TEMP=$Out;$env:TMP=$Out
function Body([string]$File,[string[]]$Names) {
    $source=Get-Content -Raw "$repo/driver/kmd/$File"
    foreach($name in $Names) {
        # The definition, not a prototype: the parameter list has the body behind it.
        $found=[regex]::Matches($source,'(?m)^[A-Za-z][^\r\n;{}]*\b'+$name+'\([^;{}]*\)\s*\{')
        if($found.Count -ne 1){throw "$File has $($found.Count) definitions of $name"}
        $end=$found[0].Index+$found[0].Length;$level=1
        while($level -gt 0 -and $end -lt $source.Length){if($source[$end] -eq '{'){$level++}elseif($source[$end] -eq '}'){$level--};$end++}
        if($level){throw "$name does not end"}
        $source.Substring($found[0].Index,$end-$found[0].Index)
    }
}
function Edit([string]$Text,[string]$Old,[string]$New) {
    if($Text.Split(@($Old),[StringSplitOptions]::None).Count -ne 2){throw "The mutation '$Mutation' does not find its line one time"}
    return $Text.Replace($Old,$New)
}
$resources=(Body 'mmio.c' 'HasRegisterRange','MmioCheckResources','MmioFindRegisterBar') -join "`n"
$identity=(Body 'pnp.c' 'PnpReadConfig','PnpReadIdentity') -join "`n"
$startFn=(Body 'pnp.c' 'Bc250StartDevice') -join "`n"
$invCall=$startFn.IndexOf('status = InventoryAdmit(device);')
if($invCall -lt 0){throw 'InventoryAdmit(device) not found in Bc250StartDevice'}
$invCheck=$startFn.IndexOf('if (!NT_SUCCESS(status)) goto failed;',$invCall)
if($invCheck -lt 0){throw 'InventoryAdmit status check not found in Bc250StartDevice'}
$piStart=$startFn.IndexOf('    if (Bc250StartProcedureOf(device->Profile) == BC250_PROCEDURE_NONE) {')
if($piStart -lt 0){throw 'post-inventory procedure guard not found in pnp.c'}
$between=$startFn.Substring($invCheck+'if (!NT_SUCCESS(status)) goto failed;'.Length,$piStart-($invCheck+'if (!NT_SUCCESS(status)) goto failed;'.Length))
if($between.Trim().Length -ne 0){throw 'post-inventory procedure guard does not immediately follow InventoryAdmit check'}
$dispSel=$startFn.IndexOf('Bc250DisplayBackendSelect(')
$mmioStart=$startFn.IndexOf('MmioStart(')
if($dispSel -lt 0 -or $piStart -gt $dispSel){throw 'post-inventory procedure guard must precede Bc250DisplayBackendSelect'}
if($mmioStart -lt 0 -or $piStart -gt $mmioStart){throw 'post-inventory procedure guard must precede MmioStart'}
$piEnd=$startFn.IndexOf("    }`r`n",$piStart)
if($piEnd -lt 0){$piEnd=$startFn.IndexOf("    }`n",$piStart)}
if($piEnd -lt 0){throw 'post-inventory procedure guard end not found in pnp.c'}
$postInventory=$startFn.Substring($piStart,($piEnd-$piStart)+5)
switch($Mutation) {
    'range' {$resources=Edit $resources 'GuardReadSetting(L"EnableMmio", 0) != 1 ||' 'GuardReadSetting(L"EnableMmio", 0) < 2 ||'}
    'length' {$resources=Edit $resources 'Bc250Bar5LengthValid(d->u.Memory.Length)' '(d->u.Memory.Length != 0)'}
    'list'  {$resources=Edit $resources 'list->Count != 1' 'list->Count == 0'}
    'size'  {$identity=Edit $identity 'if (Bytes > sizeof(value)) return STATUS_INVALID_PARAMETER;' ''}
    'short' {$identity=Edit $identity 'if (NT_SUCCESS(status) && read != Bytes) status = STATUS_DEVICE_DATA_ERROR;' ''}
    'board' {$identity=Edit $identity '!Bc250DeviceProfileTakes(Device->Profile, &id)' 'id.Device != Device->Profile->PciDevice'}
    'post-inventory' {$postInventory=Edit $postInventory 'if (Bc250StartProcedureOf(device->Profile) == BC250_PROCEDURE_NONE)' 'if (device->Profile == NULL)'}
}
$template=Get-Content -Raw "$PSScriptRoot/start_admission_test.c"
$template=Edit (Edit (Edit $template '/* ACTUAL_RESOURCES */' $resources) '/* ACTUAL_IDENTITY */' $identity) '/* ACTUAL_POST_INVENTORY */' $postInventory
[IO.File]::WriteAllText("$Out/actual.c",$template)
$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$sdk="$Root\toolchain\nuget\microsoft.windows.sdk.cpp\c";$libs="$Root\toolchain\nuget\microsoft.windows.sdk.cpp.x64\c"
$env:INCLUDE='';$env:LIB=''
$extra = @()
if ($Capture) { $extra += '/DAMDGPU_WDDM_LAB_FLAVOUR' }
& "$($msvc.FullName)\bin\Hostx64\x64\cl.exe" @extra /nologo /TC /W4 /WX /O2 /MT "/I$repo\driver\kmd" "/I$repo\driver\shim\include" "/I$($msvc.FullName)\include" "/I$sdk\Include\10.0.26100.0\ucrt" "/I$sdk\Include\10.0.26100.0\um" "/I$sdk\Include\10.0.26100.0\shared" "/Fo$Out\" "/Fe$Out\start_admission_test.exe" "$Out\actual.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64" kernel32.lib
if($LASTEXITCODE -ne 0){throw 'Start admission test compile failed'}
$lines=@(& "$Out/start_admission_test.exe");$code=$LASTEXITCODE;$lines | Tee-Object "$Out/test.log"
if($Mutation -eq 'none'){exit $code}
if($code -ne 1 -or -not ($lines -match '^FAIL')){throw "The test passes without the rule '$Mutation'"}
"mutation ${Mutation}: caught"
exit 0
