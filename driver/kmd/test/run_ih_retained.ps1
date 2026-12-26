# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# -OneEnableWrite is the negative control: the copy-out keeps only the first of the enable's writes, which is what it did
# before upstream 146b96974b33 made the enable write three registers. It must fail.
param([string]$Root=$(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),[string]$Out="$Root\scratch\m9\ih-retained",[string]$Source='',[switch]$OneEnableWrite)
$ErrorActionPreference='Stop'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
if(-not $Source){$Source="$repo\driver\kmd\ih.c"}
$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$cl="$($msvc.FullName)\bin\Hostx64\x64\cl.exe"
$sdk="$Root\toolchain\nuget\microsoft.windows.sdk.cpp\c"
$libs="$Root\toolchain\nuget\microsoft.windows.sdk.cpp.x64\c"
New-Item -ItemType Directory -Force $Out | Out-Null
$env:TEMP="$Root\scratch\tmp"; $env:TMP=$env:TEMP
& python "$PSScriptRoot\generate_ih_retained_test.py" --source $Source --out "$Out\ih_retained_actual.c"
if($LASTEXITCODE -ne 0){throw 'Source extraction failed'}
if($OneEnableWrite){
 $live='ULONG copied=made<BC250_IH_ENABLE_WRITES?made:BC250_IH_ENABLE_WRITES;'
 $generated=Get-Content "$Out\ih_retained_actual.c" -Raw
 if(-not $generated.Contains($live)){throw 'negative control: the copy count line moved'}
 [IO.File]::WriteAllText("$Out\ih_retained_actual.c",$generated.Replace($live,'ULONG copied=made?1u:0u;'))
}
& $cl /nologo /TC /W4 /WX /O2 /MT "/I$repo\driver\kmd" "/I$repo\third_party\linux-amdgpu" "/I$($msvc.FullName)\include" "/I$sdk\Include\10.0.26100.0\ucrt" "/Fo$Out\" "/Fe$Out\ih_retained_test.exe" "$Out\ih_retained_actual.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if($LASTEXITCODE -ne 0){throw 'Host build failed'}
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\ih_retained_test.exe"
