# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# The automatic fallbacks of the CU mode and of the clock governor on a disk that fails (guard_fallback_test.c). The
# functions under test come out of cumode.c and dpm.c, with a prefix because both files use the same names.
#  -MarkAlwaysRemoved  the pending mark goes away also when the safe mode is not on the disk.
param([string]$Root=$(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),[string]$Out="$Root\scratch\build\guard-fallback",[switch]$MarkAlwaysRemoved)
$ErrorActionPreference='Stop'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$env:TEMP=Join-Path $Root 'scratch\tmp';$env:TMP=$env:TEMP
New-Item -ItemType Directory -Force $Out | Out-Null
$parts=foreach($unit in @{file='cumode.c';prefix='Cu';settings='CU'},@{file='dpm.c';prefix='Dpm';settings='DPM'}){
    $c=(Get-Content "$repo\driver\kmd\$($unit.file)" -Raw).Replace("`r`n","`n")
    [regex]::Matches($c,"(?m)^#define $($unit.settings)_SETTING_\w+ .*$").Value
    foreach($f in 'StoreLogged(PCWSTR Name','DeleteLogged(PCWSTR Name','PersistFallback(ULONG Reason)'){
        $m=[regex]::Matches($c,'(?m)^static \w+ '+[regex]::Escape($f))
        if($m.Count -ne 1){throw "$($unit.file) does not have exactly one: $f"}
        $text=$c.Substring($m[0].Index,$c.IndexOf("`n}`n",$m[0].Index)+3-$m[0].Index)
        if($MarkAlwaysRemoved -and $f -like 'PersistFallback*'){
            if(([regex]::Matches($text,'if \(NT_SUCCESS\(mode\)\)')).Count -ne 1){throw "negative control: the condition moved in $($unit.file)"}
            $text=$text.Replace('if (NT_SUCCESS(mode))','if ((void)mode, 1)')
        }
        [regex]::Replace($text,'\b(StoreLogged|DeleteLogged|PersistFallback)\(',"$($unit.prefix)`$1(")
    }
}
[IO.File]::WriteAllText((Join-Path $Out 'guard-fallback.inc'),(($parts -join "`n")+"`n"))
$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$sdk=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp\c';$libs=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp.x64\c'
$include=@($Out,"$repo\driver\shim\include","$repo\driver\shim\generated","$repo\driver\amdgpu-import","$repo\third_party\linux-amdgpu","$repo\driver\shim","$($msvc.FullName)\include","$sdk\Include\10.0.26100.0\ucrt","$sdk\Include\10.0.26100.0\um","$sdk\Include\10.0.26100.0\shared") | ForEach-Object {"/I$_"}
& "$($msvc.FullName)\bin\Hostx64\x64\cl.exe" /nologo /TC /W4 /WX /O2 /MT /D_CRT_SECURE_NO_WARNINGS @include "/Fo$Out\" "/Fe$Out\guard_fallback_test.exe" "$PSScriptRoot\guard_fallback_test.c" "$repo\driver\shim\bc250_cu_mode.c" "$repo\driver\shim\shim.c" "$repo\driver\shim\bc250_dpm.c" "$repo\driver\shim\bc250_clock.c" "$repo\driver\shim\bc250_oc.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if($LASTEXITCODE -ne 0){throw 'guard fallback host build failed'}
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\guard_fallback_test.exe"