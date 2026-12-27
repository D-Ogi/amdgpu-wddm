# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# The automatic fallbacks of the CU mode and of the clock governor on a disk that fails (guard_fallback_test.c). The
# functions under test come out of cumode.c and dpm.c, with a prefix because both files use the same names.
#  -Mutation mark-always-removed  the pending mark goes away also when the safe mode is not on the disk.
#  -Mutation no-mark-first        a running start falls back without a mark on the disk before the safe mode.
#  -Mutation marks-still-owned    after the governor gave up, a healthy or clean end takes the marks away.
#  -Source <dir>                  another cumode.c and dpm.c, to run the test against an earlier revision.
param([string]$Root=$(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),[string]$Out="$Root\scratch\build\guard-fallback",[ValidateSet('','mark-always-removed','no-mark-first','marks-still-owned')][string]$Mutation='',[string]$Source='')
$ErrorActionPreference='Stop'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
if(!$Source){$Source="$repo\driver\kmd"}
$env:TEMP=Join-Path $Root 'scratch\tmp';$env:TMP=$env:TEMP
New-Item -ItemType Directory -Force $Out | Out-Null
$same='StoreLogged(PCWSTR Name','DeleteLogged(PCWSTR Name','PersistFallback(ULONG Reason)'
$units=@{file='cumode.c';prefix='Cu';settings='CU';functions=$same+@('CuModeFinish(BC250_DEVICE* Device','CuModeConfirm(BC250_DEVICE* Device')},
       @{file='dpm.c';prefix='Dpm';settings='DPM';functions=$same+@('DpmCurveSeal(const','DpmGiveUp(BC250_DEVICE* Device','DpmSessionOut(const BC250_DPM_STATE* S','DpmSessionEndClean(BC250_DPM_STATE* S','DpmConfirm(BC250_DEVICE* Device')}
# Each negative control: the function, the line that it takes away or changes, and what stands there instead.
$mutations=@{
    'mark-always-removed'=@{'PersistFallback(ULONG Reason)'=@('if (NT_SUCCESS(mode))','if ((void)mode, 1)')}
    'no-mark-first'=@{'CuModeFinish(BC250_DEVICE* Device'=@('(void)StoreLogged(CU_SETTING_PENDING, s->Decision.encoded);','')
                      'DpmGiveUp(BC250_DEVICE* Device'=@('(void)StoreLogged(DPM_SETTING_PENDING, S->Decision.encoded);','')}
    'marks-still-owned'=@{'DpmGiveUp(BC250_DEVICE* Device'=@("S->Mark = BC250_START_MARK_NONE;`n    S->Session.marked = 0;",'')}
}
$parts=foreach($unit in $units){
    $c=(Get-Content "$Source\$($unit.file)" -Raw).Replace("`r`n","`n")
    [regex]::Matches($c,"(?m)^#define $($unit.settings)_SETTING_\w+ .*$").Value
    foreach($f in $unit.functions){
        $m=[regex]::Matches($c,'(?m)^(static )?(unsigned )?\w+ '+[regex]::Escape($f)+'[^;]*?\n\{')
        if($m.Count -ne 1){throw "$($unit.file) does not have exactly one: $f"}
        $text=$c.Substring($m[0].Index,$c.IndexOf("`n}`n",$m[0].Index)+3-$m[0].Index)
        $change=if($Mutation){$mutations[$Mutation][$f]}
        if($change){
            if(([regex]::Matches($text,[regex]::Escape($change[0]))).Count -ne 1){throw "negative control ${Mutation}: its line moved in $($unit.file)"}
            $text=$text.Replace($change[0],$change[1])
        }
        [regex]::Replace($text,'\b(StoreLogged|DeleteLogged|PersistFallback)\(',"$($unit.prefix)`$1(")
    }
}
[IO.File]::WriteAllText((Join-Path $Out 'guard-fallback.inc'),(($parts -join "`n")+"`n"))
$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$sdk=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp\c';$libs=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp.x64\c'
$include=@($Out,"$repo\driver\kmd","$repo\driver\shim\include","$repo\driver\shim\generated","$repo\driver\amdgpu-import","$repo\third_party\linux-amdgpu","$repo\driver\shim","$($msvc.FullName)\include","$sdk\Include\10.0.26100.0\ucrt","$sdk\Include\10.0.26100.0\um","$sdk\Include\10.0.26100.0\shared") | ForEach-Object {"/I$_"}
& "$($msvc.FullName)\bin\Hostx64\x64\cl.exe" /nologo /TC /W4 /WX /O2 /MT /D_CRT_SECURE_NO_WARNINGS @include "/Fo$Out\" "/Fe$Out\guard_fallback_test.exe" "$PSScriptRoot\guard_fallback_test.c" "$repo\driver\shim\bc250_cu_mode.c" "$repo\driver\shim\shim.c" "$repo\driver\shim\bc250_dpm.c" "$repo\driver\shim\bc250_clock.c" "$repo\driver\shim\bc250_oc.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if($LASTEXITCODE -ne 0){throw 'guard fallback host build failed'}
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\guard_fallback_test.exe"