# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# What a start of the clock governor reads and leaves on the disk (dpm_start_store_test.c). The functions under test
# come out of dpm.c as a copy, so a negative control changes the copy and never the tree. The decision is bc250_dpm.c.
#  -Mutation marker-ignored        the clock runs although the first death did not reach the disk.
#  -Mutation raise-forgets         the marker of a raised clock does not carry the death before it.
#  -Mutation lower-forgets         a clean end deletes the marker with the death before it.
#  -Mutation confirmation-ignored  a start that nobody confirmed does not close the clock.
#  -Mutation curve-ignored         a death with a stored voltage curve does not close the clock.
#  -Mutation restart-forgets       a driver restart makes the boot before it a clean one.
#  -Mutation curve-closes          a stored curve that is not valid closes the settings of a start that needs no curve.
param([string]$Root=$(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),[string]$Out="$Root\scratch\build\dpm-start-store",[ValidateSet('','marker-ignored','raise-forgets','lower-forgets','confirmation-ignored','curve-ignored','restart-forgets','curve-closes')][string]$Mutation='')
$ErrorActionPreference='Stop'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$env:TEMP=Join-Path $Root 'scratch\tmp';$env:TMP=$env:TEMP
New-Item -ItemType Directory -Force $Out | Out-Null
$dpm=(Get-Content "$repo\driver\kmd\dpm.c" -Raw).Replace("`r`n","`n")

function Use-Mutation([string]$Text,[string]$Name,[string]$Live,[string]$Broken){
    if($Mutation -ne $Name){return $Text}
    if(([regex]::Matches($Text,[regex]::Escape($Live))).Count -ne 1){throw "negative control ${Name}: its line moved"}
    return $Text.Replace($Live,$Broken)
}
$dpm=Use-Mutation $dpm 'marker-ignored' 'if (!NT_SUCCESS(marked))' 'if (!marked && 0)'
$dpm=Use-Mutation $dpm 'raise-forgets' 'end_marker_in_use(S->Decision.encoded, S->Decision.marker.unclean)' 'end_marker_in_use(S->Decision.encoded, 0)'
$dpm=Use-Mutation $dpm 'lower-forgets' 'return S->Decision.marker.unclean ? GuardStoreSetting(DPM_SETTING_SESSION, END_MARKER_UNCLEAN)' 'return !S ? GuardStoreSetting(DPM_SETTING_SESSION, END_MARKER_UNCLEAN)'
$dpm=Use-Mutation $dpm 'confirmation-ignored' 'R->starts_confirmed = Device->StartsConfirmed;' 'R->starts_confirmed = 1;'
$dpm=Use-Mutation $dpm 'curve-ignored' 'R->own_curve = R->session_present && DpmCurveStored();' 'R->own_curve = 0; (void)DpmCurveStored;'
$dpm=Use-Mutation $dpm 'restart-forgets' 'R->boot_confirmed = GuardBootConfirmed();' 'R->boot_confirmed = 0; (void)GuardBootConfirmed;'
$dpm=Use-Mutation $dpm 'curve-closes' 'if (!DriverStateAbsent(g_CurveSetting[i])) return TRUE;' 'if (!DriverStateAbsent(g_CurveSetting[i])) { unsigned int mv; return QueryPresent(g_CurveSetting[i], &mv); }'

function Get-Part([string]$Start,[string]$End){
    $at=$dpm.IndexOf($Start)
    if($at -lt 0 -or $dpm.IndexOf($Start,$at+1) -ge 0){throw "dpm.c does not have exactly one: $Start"}
    return $dpm.Substring($at,$dpm.IndexOf($End,$at)+$End.Length-$at)
}
$parts=@([regex]::Matches($dpm,'(?m)^#define DPM_SETTING_(MODE|MAX|PENDING|CONFIRMED|SESSION|LAST_MODE|LAST_REASON|CLOSED|CURVE_\w+) .*$').Value)
$parts+=Get-Part 'static const PCWSTR g_CurveSetting[BC250_CURVE_POINTS] = {' "`n};"
$parts+=foreach($f in 'static BOOLEAN QueryPresent(PCWSTR Name','static NTSTATUS StoreLogged(PCWSTR Name','static NTSTATUS DeleteLogged(PCWSTR Name',
                      'static void PersistFallback(','static BOOLEAN DpmCurveStored(','static void DpmReadRequest(','static void DpmDecideFixed(',
                      'static void DpmPersistDecision(','static NTSTATUS DpmSessionIn(','static NTSTATUS DpmSessionOut('){Get-Part $f "`n}`n"}
[IO.File]::WriteAllText((Join-Path $Out 'dpm-start-store.inc'),($parts -join "`n"))

$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$sdk=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp\c';$libs=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp.x64\c'
$include=@($Out,"$repo\driver\kmd","$repo\driver\shim\include","$repo\driver\shim\generated","$repo\driver\amdgpu-import","$($msvc.FullName)\include","$sdk\Include\10.0.26100.0\ucrt","$sdk\Include\10.0.26100.0\um","$sdk\Include\10.0.26100.0\shared") | ForEach-Object {"/I$_"}
& "$($msvc.FullName)\bin\Hostx64\x64\cl.exe" /nologo /TC /W4 /WX /O2 /MT @include "/Fo$Out\" "/Fe$Out\dpm_start_store_test.exe" "$PSScriptRoot\dpm_start_store_test.c" "$repo\driver\shim\bc250_clock.c" "$repo\driver\shim\bc250_dpm.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if($LASTEXITCODE -ne 0){throw 'dpm start store host build failed'}
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\dpm_start_store_test.exe"