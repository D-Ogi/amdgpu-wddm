# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# The stored V/F curve on a disk that fails (dpm_curve_store_test.c). The functions under test come out of dpm.c, and
# marked_store.h and bc250_dpm.c are copied next to the build, so a negative control changes the copies and never the tree.
#  -Mutation no-mark         the values go to the disk without the pending mark before them.
#  -Mutation errors-ignored  a refused value does not stop the store, so the mark goes away over half a curve.
#  -Mutation mark-blessed    a later confirmation of the start takes away the mark that a failed store left.
#  -Mutation keep-first      the trial ends before the disk has answered.
#  -Mutation drop-not-said   the state keeps a curve that the next start will drop.
#  -Mutation old-not-said    the state drops a curve that the next start will run.
#  -Mutation new-not-said    the state drops the new curve when only the end of its store failed.
#  -Mutation pause-ignored   a trial that a power transition ended during the store leaves an older curve in force.
#  -Mutation any-adapter     the RESET of an adapter that is not the board deletes the board's curve.
#  -Mutation keep-any-trial  a KEEP stores the trial that runs, whichever trial it names.
#  -Mutation keep-own-trial  a KEEP is refused when it names the trial that runs, and stored when it names another.
#  -Mutation keep-serial-0   the serial of the trial steps to 0 when it wraps, so a keep of a named trial is a keep of none.
#  -Mutation published-generation  the reply names the generation of the last published snapshot,
#                            which is the generation of the start before it while a start runs.
#  -Source <file>            another dpm.c, to run the test against an earlier revision.
param([string]$Root=$(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),[string]$Out="$Root\scratch\build\dpm-curve-store",[ValidateSet('','no-mark','errors-ignored','mark-blessed','keep-first','drop-not-said','old-not-said','new-not-said','pause-ignored','any-adapter','keep-any-trial','keep-own-trial','keep-serial-0','published-generation')][string]$Mutation='',[string]$Source='')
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
$dpm=Use-Mutation $dpm 'mark-blessed' '        S->CurveMark = left == StoreLeftNew && Curve != NULL ?' '        if (left == StoreLeftNew) S->CurveMark = Curve != NULL ?'
$dpm=Use-Mutation $dpm 'keep-first' 'bc250_dpm_curve_kept(&S->Curve, NT_SUCCESS(status));' 'bc250_dpm_curve_kept(&S->Curve, 1);'
$dpm=Use-Mutation $dpm 'drop-not-said' '        S->Curve.stored = next;' '        if (left == StoreLeftNew) S->Curve.stored = next;'
$store=Use-Mutation $store 'old-not-said' 'DriverStateAbsent(Pending) ? StoreLeftOld : StoreLeftNothing' 'StoreLeftNothing'
$store=Use-Mutation $store 'new-not-said' 'if (NT_SUCCESS(status) || DriverStateAbsent(Pending))' 'if (NT_SUCCESS(status))'
$dpm=Use-Mutation $dpm 'any-adapter' 'if (!Device->Smu.BoardAllowed) return STATUS_NOT_SUPPORTED;' ''
$dpm=Use-Mutation $dpm 'published-generation' '        Data->Generation = generation;' '        Data->Generation = snap.Generation;'
$shim=(Get-Content "$repo\driver\shim\bc250_dpm.c" -Raw).Replace("`r`n","`n")
$shim=Use-Mutation $shim 'pause-ignored' "put the curve back that was stored then. */`n`tif (!s->trial) {" "*/`n`tif (!s->trial && on_disk) {"
$shim=Use-Mutation $shim 'keep-any-trial' "`tif (asked != 0u && asked != s->serial) return BC250_DPM_CURVE_KEEP_OTHER;" "`t(void)asked;"
$shim=Use-Mutation $shim 'keep-own-trial' "`tif (asked != 0u && asked != s->serial) return BC250_DPM_CURVE_KEEP_OTHER;" "`tif (asked != 0u && asked == s->serial) return BC250_DPM_CURVE_KEEP_OTHER;"
$shim=Use-Mutation $shim 'keep-serial-0' "`treturn serial + 1u != 0u ? serial + 1u : 1u;" "`treturn serial + 1u;"
[IO.File]::WriteAllText((Join-Path $Out 'marked_store.h'),$store)
[IO.File]::WriteAllText((Join-Path $Out 'bc250_dpm.c'),$shim)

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
& "$($msvc.FullName)\bin\Hostx64\x64\cl.exe" /nologo /TC /W4 /WX /wd4505 /O2 /MT @include "/Fo$Out\" "/Fe$Out\dpm_curve_store_test.exe" "$PSScriptRoot\dpm_curve_store_test.c" "$repo\driver\shim\bc250_clock.c" "$Out\bc250_dpm.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if($LASTEXITCODE -ne 0){throw 'dpm curve store host build failed'}
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\dpm_curve_store_test.exe"
