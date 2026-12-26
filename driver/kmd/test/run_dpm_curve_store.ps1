# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# The stored V/F curve on a disk that fails (dpm_curve_store_test.c). The functions under test come out of dpm.c, and
# marked_store.h is copied next to the build, so a negative control changes the copies and never the tree.
#  -Mutation no-mark         the values go to the disk without the pending mark before them.
#  -Mutation errors-ignored  a refused value does not stop the store, so the mark goes away over half a curve.
#  -Mutation mark-blessed    a later confirmation of the start takes away the mark that a failed store left.
#  -Mutation keep-first      the trial ends before the disk has answered.
#  -Mutation not-read-back   after an error the state does not say what the next start will run.
#  -Mutation any-adapter     the RESET of an adapter that is not the board deletes the board's curve.
#  -Source <file>            another dpm.c, to run the test against an earlier revision.
param([string]$Root=$(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),[string]$Out="$Root\scratch\build\dpm-curve-store",[ValidateSet('','no-mark','errors-ignored','mark-blessed','keep-first','not-read-back','any-adapter')][string]$Mutation='',[string]$Source='')
$ErrorActionPreference='Stop'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
if(!$Source){$Source="$repo\driver\kmd\dpm.c"}
$env:TEMP=Join-Path $Root 'scratch\tmp';$env:TMP=$env:TEMP
New-Item -ItemType Directory -Force $Out | Out-Null
$dpm=(Get-Content -LiteralPath $Source -Raw).Replace("`r`n","`n")
$store=(Get-Content "$repo\driver\kmd\marked_store.h" -Raw).Replace("`r`n","`n")

function Use-Mutation([string]$Text,[string]$Name,[string]$Live,[string]$Broken){
    if($Mutation -ne $Name){return $Text}
    if(([regex]::Matches($Text,[regex]::Escape($Live))).Count -ne 1){throw "negative control ${Name}: its line moved"}
    return $Text.Replace($Live,$Broken)
}
$store=Use-Mutation $store 'no-mark' 'NTSTATUS status = GuardStoreSetting(Pending, Mark);' 'NTSTATUS status = STATUS_SUCCESS; (void)Mark;'
$store=Use-Mutation $store 'errors-ignored' 'i < Count && NT_SUCCESS(status); i++' 'i < Count; i++'
$dpm=Use-Mutation $dpm 'mark-blessed' "    S->CurvePending = FALSE;`n    S->CurveConfirmed = NT_SUCCESS(status) && Curve != NULL;" '    S->CurveConfirmed = NT_SUCCESS(status) && Curve != NULL;'
$dpm=Use-Mutation $dpm 'keep-first' 'bc250_dpm_curve_kept(&S->Curve, NT_SUCCESS(status));' 'bc250_dpm_curve_kept(&S->Curve, 1);'
$dpm=Use-Mutation $dpm 'not-read-back' '    S->Curve.stored = next;' '    if (NT_SUCCESS(status)) S->Curve.stored = next;'
$dpm=Use-Mutation $dpm 'any-adapter' 'if (!Device->Smu.BoardAllowed) return STATUS_NOT_SUPPORTED;' ''
[IO.File]::WriteAllText((Join-Path $Out 'marked_store.h'),$store)

function Get-Part([string]$Start,[string]$End){
    $at=$dpm.IndexOf($Start)
    if($at -lt 0 -or $dpm.IndexOf($Start,$at+1) -ge 0){throw "dpm.c does not have exactly one: $Start"}
    return $dpm.Substring($at,$dpm.IndexOf($End,$at)+$End.Length-$at)
}
$parts=@('#include "dpm_curve_mark.h"','#include "marked_store.h"')
$parts+=[regex]::Matches($dpm,'(?m)^#define (DPM_SETTING_(CURVE_\w+|WIDE_UV|PENDING|CONFIRMED)|DPM_CURVE_REASON_\w+) .*$').Value
$parts+=Get-Part 'static const PCWSTR g_CurveSetting[BC250_CURVE_POINTS] = {' "`n};"
$parts+=foreach($f in 'static BOOLEAN QueryPresent(PCWSTR Name','static NTSTATUS StoreLogged(PCWSTR Name','static NTSTATUS DeleteLogged(PCWSTR Name',
                      'static void DpmLogCurve(','static void DpmReadCurve(','static unsigned int DpmCurveSeal(','static NTSTATUS DpmStoreCurve(',
                      'static void DpmInstallCurve(','static void DpmConfigureCurve(','NTSTATUS DpmConfirm(BC250_DEVICE* Device',
                      'static NTSTATUS DpmKeepCurveLocked(','static NTSTATUS DpmResetCurveLocked(','static NTSTATUS DpmAdmitCurveLocked(','void DpmCurveRequest(BC250_DEVICE* Device'){Get-Part $f "`n}`n"}
[IO.File]::WriteAllText((Join-Path $Out 'dpm-curve-store.inc'),($parts -join "`n"))

$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$sdk=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp\c';$libs=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp.x64\c'
$include=@($Out,"$repo\driver\kmd","$repo\driver\shim\include","$repo\driver\shim\generated","$repo\driver\amdgpu-import","$($msvc.FullName)\include","$sdk\Include\10.0.26100.0\ucrt","$sdk\Include\10.0.26100.0\um","$sdk\Include\10.0.26100.0\shared") | ForEach-Object {"/I$_"}
# /wd4505: DeleteLogged has callers in dpm.c that are not under test here.
& "$($msvc.FullName)\bin\Hostx64\x64\cl.exe" /nologo /TC /W4 /WX /wd4505 /O2 /MT @include "/Fo$Out\" "/Fe$Out\dpm_curve_store_test.exe" "$PSScriptRoot\dpm_curve_store_test.c" "$repo\driver\shim\bc250_clock.c" "$repo\driver\shim\bc250_dpm.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if($LASTEXITCODE -ne 0){throw 'dpm curve store host build failed'}
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\dpm_curve_store_test.exe"
