# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# The last step of the admission on the host: driver/kmd/inventory.c, with ip_discovery.c and the mapping of mmio.c.
#
#   pwsh -NoProfile -File driver\kmd\test\run_inventory.ps1 -Root P:\BC-250 -Out <dir> [-Mutation <name>]
#
# The table of the simulated card is the one of a BC-250 (evidence/). Before the test, the runner looks at each hardware
# block whose registers the driver names: it must be in the list of inventory.c. Each mutation removes one rule from a
# copy of the source, and the test must then fail:
#   high      the high part of the address is never written
#   aperture  the index selects a register and not video memory
#   place     the table is read from its length below the end of video memory
#   size      a size of all ones is a size
#   twice     the size is read while the message is still mapped
#   status    the status of an unmap does not count
#   wait      the firmware gets no time
#   limit     the firmware gets twenty seconds
#   version   the version of a block does not count
#   where     the die and the instance of a block do not count
#   second    a second block of one kind does not count
#   bases     the register bases do not count
#   zero      a register base of zero does not count
#   damaged   a damaged table is a good one
#   gate      the closed gate for register accesses does not count
#   fixed     a chip with a fixed list is asked for a table
#   memory    the memory of the table stays allocated
#   stop      a refused unmap ends the stop
# -Capture adds the lab path and the real report packer to the same simulated device.
#   attempt   the report uses its own clock instead of the active recording
#   write     a short transfer still gives the planned stop
#   recording capture starts without its own recording
#   skip      a closed register gate lets the inventory-only start continue
param([switch]$Plan, [switch]$Capture, [Parameter(Mandatory=$true)][string]$Root,[Parameter(Mandatory=$true)][string]$Out,
      [ValidateSet('none','high','aperture','place','size','twice','status','wait','limit','version','where','second','bases',
                   'zero','damaged','gate','fixed','memory','stop','attempt','write','recording','skip')][string]$Mutation='none')
$ErrorActionPreference='Stop'
if ($Mutation -in 'attempt','write','recording','skip') { $Capture = $true }
if ($Plan) { "Inventory test in $Out. Lab capture $Capture. Mutation $Mutation."; exit 0 }
$repo=(Resolve-Path "$PSScriptRoot/../../..").Path
New-Item -ItemType Directory -Force $Out | Out-Null
$Out=(Resolve-Path $Out).Path;$env:TEMP=$Out;$env:TMP=$Out
$source=(Get-Content -Raw "$repo/driver/kmd/inventory.c").Replace("`r`n","`n")
$mmio=(Get-Content -Raw "$repo/driver/kmd/mmio.c").Replace("`r`n","`n")

# The blocks of the generated register list and of the shim. Three of them have another name in the table.
$other=@{CLK='CLKB';DCN200='DMU';NBIO='NBIF'}
$listed=@([regex]::Matches($source,'(?m)^    \{ \w+_HWID, +"(\w+)"') | ForEach-Object {$_.Groups[1].Value})
$named=@([regex]::Matches((Get-Content -Raw "$repo/driver/kmd/regs.generated.h"),'(?m)^#define BC250_REG_([A-Z0-9]+)_\w+ 0x') | ForEach-Object {$_.Groups[1].Value})
foreach($file in Get-ChildItem "$repo/driver/shim","$repo/driver/amdgpu-import","$repo/driver/kmd" -File | Where-Object {$_.Extension -in '.c','.h','.inc'}) {
    $named+=[regex]::Matches((Get-Content -Raw $file.FullName),'\b\w*(?:SOC15|FIELD15)\w*\(\s*([A-Z][A-Z0-9]*[A-Z0-9])\s*,') | ForEach-Object {$_.Groups[1].Value}
}
$named=@($named | Sort-Object -Unique)
$missing=@($named | Where-Object {$(if($other[$_]){$other[$_]}else{$_}) -notin $listed})
if($listed.Count -ne 12 -or $named.Count -lt 8 -or $missing.Count){throw "inventory.c lists $($listed -join ' '), and the driver uses registers of $($named -join ' ')"}
"blocks with registers in the driver: $($named -join ' '), all in the list"

function Body([string]$Text,[string[]]$Names) {
    foreach($name in $Names) {
        # The definition, not a prototype: the parameter list has the body behind it.
        $found=[regex]::Matches($Text,'(?m)^[A-Za-z][^\r\n;{}]*\b'+$name+'\([^;{}]*\)\s*\{')
        if($found.Count -ne 1){throw "$($found.Count) definitions of $name"}
        $end=$found[0].Index+$found[0].Length;$level=1
        while($level -gt 0 -and $end -lt $Text.Length){if($Text[$end] -eq '{'){$level++}elseif($Text[$end] -eq '}'){$level--};$end++}
        if($level){throw "$name does not end"}
        $Text.Substring($found[0].Index,$end-$found[0].Index)
    }
}
function Edit([string]$Text,[string]$Old,[string]$New) {
    if($Text.Split(@($Old),[StringSplitOptions]::None).Count -ne 2){throw "The mutation '$Mutation' does not find its line one time"}
    return $Text.Replace($Old,$New)
}
switch($Mutation) {
    'high'     {$source=Edit $source 'WRITE_REGISTER_ULONG(&Registers[AT_INDEX_HI], high);' ''}
    'aperture' {$source=Edit $source '(ULONG)At | BIF_BX_PF_MM_INDEX__MM_APER_MASK' '(ULONG)At'}
    'place'    {$source=Edit $source '*MiB << 20) - BC250_IP_IMAGE_BELOW_END' '*MiB << 20) - BC250_IP_IMAGE_BYTES'}
    'size'     {$source=Edit $source '*MiB == 0 || *MiB == ~0ul' '*MiB == 0'}
    'twice'    {$source=Edit $source 'return MmioUnmap(Device, message);' 'return STATUS_SUCCESS;'}
    'status'   {$source=Edit $source 'return MmioUnmap(Device, size);' '(void)MmioUnmap(Device, size); return STATUS_SUCCESS;'}
    'wait'     {$source=Edit $source '&& KeQueryInterruptTime() < end)' '&& end == 0)'}
    'limit'    {$source=Edit $source '(2ull * 1000' '(20ull * 1000'}
    'version'  {$source=Edit $source 'block->Version != known->Version || ' ''}
    'where'    {$source=Edit $source ' || block->Die != 0 || block->Instance != 0' ''}
    'second'   {$source=Edit $source 'block == NULL || count != 1' 'block == NULL'}
    'bases'    {$source=Edit $source ' || base != known->Bases->segment[n])' ')'}
    'zero'     {$source=Edit $source ' || base != known->Bases->segment[n])' ' || (known->Bases->segment[n] != 0 && base != known->Bases->segment[n]))'}
    'damaged'  {$source=Edit $source "    default:`n        status = Refuse(Device, STATUS_DATA_ERROR, `"the IP table is damaged: %s`", table->Fault);`n" "    default:`n"}
    'gate'     {$source=Edit $source 'if (GuardReadSetting(L"EnableMmio", 0) != 1)' 'if (0)'}
    'fixed'    {$source=Edit $source 'Device->Profile->Inventory == BC250_INVENTORY_FIXED' 'Device->Profile == NULL'}
    'attempt'  {$source=Edit $source 'input.Recorded = 1;' 'input.Attempt = input.Time100ns; input.Recorded = 1;'}
    'write'    {$source=Edit $source 'if (status != STATUS_SUCCESS) return Refuse(Device, STATUS_CANNOT_MAKE,' 'if (status != STATUS_SUCCESS && status != STATUS_UNEXPECTED_IO_ERROR) return Refuse(Device, STATUS_CANNOT_MAKE,'}
    'recording' {$source=Edit $source 'if (capture && !attempt) return Refuse(Device, STATUS_CANNOT_MAKE, "inventory needs an access recording");' ''}
    'skip'     {$source=Edit $source 'if (capture) return Refuse(Device, STATUS_CANNOT_MAKE,' 'if (!capture) return Refuse(Device, STATUS_CANNOT_MAKE,'}
    'memory'   {$source=Edit $source 'ExFreePoolWithTag(table, BC250_TAG);' ''}
    'stop'     {$mmio=Edit $mmio 'if (Device->Mmio != NULL) (void)MmioUnmap(Device, Device->Mmio);' 'if (Device->Mmio != NULL && !NT_SUCCESS(MmioUnmap(Device, Device->Mmio))) return;'}
}
$source=[regex]::Replace($source,'(?m)^#include (?:"bc250kmd\.h"|"state_kernel\.h"|<ntstrsafe\.h>)[^\n]*','')
$template=(Get-Content -Raw "$PSScriptRoot/inventory_test.c").Replace("`r`n","`n")
$template=Edit $template '/* ACTUAL_MMIO */' ((Body $mmio 'HasRegisterRange','MmioFindRegisterBar','MmioMap','MmioUnmap','MmioStop') -join "`n")
[IO.File]::WriteAllText("$Out/actual.c",(Edit $template '/* ACTUAL_INVENTORY */' $source))
$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$sdk="$Root\toolchain\nuget\microsoft.windows.sdk.cpp\c";$libs="$Root\toolchain\nuget\microsoft.windows.sdk.cpp.x64\c"
$env:INCLUDE='';$env:LIB=''
$flags='/nologo','/TC','/W4','/WX','/O2','/MT'
$cc = "$Root\toolchain\llvm-23.1.4-win64\bin\clang-cl.exe"
$flags += '/clang:-march=x86-64-v3','/clang:-fuse-ld=lld'
$extra = @()
if ($Capture) {
    $flags += '/DAMDGPU_WDDM_LAB_FLAVOUR'
    $extra += "$repo\driver\kmd\inventory_report.c"
}
if($Mutation -ne 'none'){$flags+='/clang:-Wno-unused-function','/clang:-Wno-unused-variable','/clang:-Wno-unused-but-set-variable'}     # a removed line can leave an unused name
& $cc $flags "/I$repo\driver\kmd" "/I$repo\driver\shim\include" "/I$repo\third_party\linux-amdgpu" "/imsvc$($msvc.FullName)\include" "/imsvc$sdk\Include\10.0.26100.0\ucrt" "/imsvc$sdk\Include\10.0.26100.0\um" "/imsvc$sdk\Include\10.0.26100.0\shared" "/Fo$Out\" "/Fe$Out\inventory_test.exe" "$Out\actual.c" "$repo\driver\kmd\ip_discovery.c" @extra /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64" kernel32.lib
if($LASTEXITCODE -ne 0){throw 'Inventory test compile failed'}
$lines=@(& "$Out/inventory_test.exe" "$repo\evidence\linux\2026-09-21-E01-recon-binaries\ip-discovery.bin");$code=$LASTEXITCODE;$lines | Tee-Object "$Out/test.log"
if($Mutation -eq 'none'){exit $code}
if($code -eq 0 -or -not ($lines -match '^FAIL line')){throw "The test passes without the rule '$Mutation'"}
"mutation ${Mutation}: caught"
exit 0
