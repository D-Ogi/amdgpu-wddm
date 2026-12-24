# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# CPU-only tests; callbacks operate on an in-memory block, never hardware.
param([Parameter(Mandatory)][string]$Root, [string]$Out = "$Root\scratch\uma-windows\host",
      [ValidateSet("none","write-range","mapping")][string]$Mutation = "none")
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$cl = "$($msvc.FullName)\bin\Hostx64\x64\cl.exe"
$sdk = "$Root\toolchain\nuget\microsoft.windows.sdk.cpp\c"
$libs = "$Root\toolchain\nuget\microsoft.windows.sdk.cpp.x64\c"
New-Item -ItemType Directory -Force $Out | Out-Null
$env:TEMP = "$Root\scratch\tmp"; $env:TMP = $env:TEMP
$policySource = "$repo\driver\shim\bc250_uma.c"
[IO.File]::WriteAllText("$Out\ntddk.h", '#pragma once
typedef unsigned long ULONG;
typedef unsigned __int64 ULONG_PTR;
typedef unsigned char* PUCHAR;
#define PASSIVE_LEVEL 0u
unsigned char KeGetCurrentIrql(void);
void WRITE_PORT_UCHAR(PUCHAR,unsigned char);
unsigned char READ_PORT_UCHAR(PUCHAR);
')
$transportSource = "$repo\driver\kmd\uma_transport.c"
if ($Mutation -ne 'none') {
    $text = [IO.File]::ReadAllText($transportSource)
    $old = if ($Mutation -eq 'write-range') { 'if (offset >= 6 && offset != 26 && offset != 27) return 0;' } else { '#define BC250_ABL_CMOS_INDEX_PORT 0x72u' }
    $new = if ($Mutation -eq 'write-range') { '/* injected missing write-range guard */' } else { '#define BC250_ABL_CMOS_INDEX_PORT 0x70u' }
    if ($text.Split(@($old), [StringSplitOptions]::None).Count -ne 2) { throw 'Mutation anchor changed' }
    $transportSource = "$Out\uma_transport_mutated.c"
    [IO.File]::WriteAllText($transportSource, $text.Replace($old, $new))
}
& $cl /nologo /TC /W4 /WX /O2 /MT "/I$Out" "/I$repo\driver\kmd" "/I$repo\driver\shim\include" "/I$($msvc.FullName)\include" "/I$sdk\Include\10.0.26100.0\ucrt" "/Fo$Out\" "/Fe$Out\uma_transport_test.exe" $policySource $transportSource "$PSScriptRoot\uma_transport_test.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if ($LASTEXITCODE -ne 0) { throw 'UMA policy host build failed' }
$output = @(& "$Out\uma_transport_test.exe")
$code = $LASTEXITCODE
$output | Set-Content "$Out\checks.txt"
$output | Select-Object -First 8 | ForEach-Object { Write-Output $_ }
if ($output.Count -gt 8) { Write-Output $output[-1] }
if ($Mutation -eq 'none') {
    if ($code -ne 0) { throw 'UMA policy tests failed' }
} elseif ($code -ne 1 -or -not ($output -match '^FAIL line')) {
    throw 'Compiled mutation did not fail a runtime CHECK'
}
[pscustomobject]@{mutation=$Mutation;exit=$code;summary=$output[-1]} | ConvertTo-Json | Set-Content "$Out\result.json"
Get-FileHash $transportSource,$policySource,"$PSCommandPath","$repo\driver\shim\include\bc250_uma.h","$repo\driver\kmd\uma_transport.c","$repo\driver\kmd\uma_transport.h","$PSScriptRoot\uma_transport_test.c","$Out\uma_transport_test.exe" | Select-Object Path,Hash | ConvertTo-Json | Set-Content "$Out\pins.json"
