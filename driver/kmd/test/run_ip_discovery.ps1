# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# The reader of the IP discovery table on the host: driver/kmd/ip_discovery.c and ip_discovery.h.
#
#   pwsh -NoProfile -File driver\kmd\test\run_ip_discovery.ps1 -Root P:\BC-250 -Out <dir> [-Mutation <name>]
#
# The positive control is the table of a BC-250 and the list that the amdgpu driver of Linux made of it, both from
# evidence/. Each mutation removes one rule from a copy of the source, and the test must then fail:
#   image    the checksum of the image does not count
#   table    the checksum of a table does not count
#   end      a table may end behind the image
#   record   a block may end behind the IP table, as long as it is in the image
#   die      a die may have another number than its place
#   cut      blocks behind the last place are left out, and the table is good
#   vcn      the capability bits of a VCN revision are part of the version
#   variant  the last byte of an old record is part of the version
#   wide     a base with 64 bits keeps its two high bits
param([Parameter(Mandatory=$true)][string]$Root,[Parameter(Mandatory=$true)][string]$Out,
      [ValidateSet('none','image','table','end','record','die','cut','vcn','variant','wide')][string]$Mutation='none')
$ErrorActionPreference='Stop'
$repo=(Resolve-Path "$PSScriptRoot/../../..").Path
New-Item -ItemType Directory -Force $Out | Out-Null
$Out=(Resolve-Path $Out).Path;$env:TEMP=$Out;$env:TMP=$Out
$source=(Get-Content -Raw "$repo/driver/kmd/ip_discovery.c").Replace("`r`n","`n")
function Edit([string]$Text,[string]$Old,[string]$New) {
    if($Text.Split(@($Old),[StringSplitOptions]::None).Count -ne 2){throw "The mutation '$Mutation' does not find its line one time"}
    return $Text.Replace($Old,$New)
}
switch($Mutation) {
    'image'   {$source=Edit $source '!= head.binary_checksum) return "the checksum of the image";' '== 0x10000u) return "the checksum of the image";'}
    'table'   {$source=Edit $source '!= Info->checksum) return "the checksum of a table";' '== 0x10000u) return "the checksum of a table";'}
    'end'     {$source=Edit $source 'if (length > Table->Bytes - Info->offset) return "a table ends behind the end of the image";' ''}
    'record'  {$source=Edit $source 'end = At + head.size;' 'end = Table->Bytes;'}
    'die'     {$source=Edit $source 'if (head.die_id != Die) return "the number of a die";' ''}
    'cut'     {$source=Edit $source 'return "more blocks than this driver holds";' 'return NULL;'}
    'vcn'     {$source=Edit $source 'record.hw_id == VCN_HWID ? record.revision & 0x3Fu : record.revision' 'record.revision'}
    'variant' {$source=Edit $source 'Table->Version < 3u ? ' 'Table->Version == 0xFFFFu ? '}
    'wide'    {$source=Edit $source 'low & 0x3FFFFFFFu' 'low'}
}
[IO.File]::WriteAllText("$Out/ip_discovery.c",$source)
$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$sdk="$Root\toolchain\nuget\microsoft.windows.sdk.cpp\c";$libs="$Root\toolchain\nuget\microsoft.windows.sdk.cpp.x64\c"
$env:INCLUDE='';$env:LIB=''
$flags='/nologo','/TC','/W4','/WX','/O2','/MT'
if($Mutation -ne 'none'){$flags+='/wd4189','/wd4702','/wd4101'}     # a removed line can leave an unused name
& "$($msvc.FullName)\bin\Hostx64\x64\cl.exe" $flags "/I$repo\driver\kmd" "/I$repo\third_party\linux-amdgpu" "/I$($msvc.FullName)\include" "/I$sdk\Include\10.0.26100.0\ucrt" "/I$sdk\Include\10.0.26100.0\um" "/I$sdk\Include\10.0.26100.0\shared" "/Fo$Out\" "/Fe$Out\ip_discovery_test.exe" "$PSScriptRoot\ip_discovery_test.c" "$Out\ip_discovery.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64" kernel32.lib
if($LASTEXITCODE -ne 0){throw 'IP discovery test compile failed'}
$linux="$repo\evidence\linux"
$lines=@(& "$Out/ip_discovery_test.exe" "$linux\2026-09-21-E01-recon-binaries\ip-discovery.bin" "$linux\2026-09-22-E21-linux-reference-4\ip_discovery.txt");$code=$LASTEXITCODE;$lines | Tee-Object "$Out/test.log"
if($Mutation -eq 'none'){exit $code}
if($code -eq 0 -or -not ($lines -match '^FAIL line')){throw "The test passes without the rule '$Mutation'"}
"mutation ${Mutation}: caught"
exit 0
