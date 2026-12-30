# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param([string]$Root=$(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),[string]$Out="$Root\scratch\m9\dcn-flip",[string]$Source='',[ValidateSet('','PendingOnly','AddressOnly','BoundAtStart','OverrunUncounted','PollAfterStall','PendingArmIgnored','SourceAddressLogs','BridgeProofIgnored','BridgeExtentIgnored','BridgeCurrentUnsafe','BridgeRetirePostStall','BridgeRetirePostDeadline','BridgeRetireAtDirql','BridgeRetireOneFrame','BridgeRetireOld30ms','BridgeAdoptIgnored','CursorPlaneLost','IpRowIgnored','ImmediateGuardDropped','BridgeStoppedIgnored','BridgeStoppedAlone')][string]$Mutation='')
$ErrorActionPreference='Stop'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
if(-not $Source){$Source="$repo\driver\kmd\dcn.c"}
$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$cl=Join-Path $Root 'toolchain\llvm-23.1.4-win64\bin\clang-cl.exe'
& $cl --version
if ($LASTEXITCODE) { throw 'Explicit clang-cl unavailable' }
$sdk="$Root\toolchain\nuget\microsoft.windows.sdk.cpp\c"
$libs="$Root\toolchain\nuget\microsoft.windows.sdk.cpp.x64\c"
New-Item -ItemType Directory -Force $Out | Out-Null
$env:TEMP="$Root\scratch\tmp"; $env:TMP=$env:TEMP
& python "$PSScriptRoot\generate_dcn_flip_test.py" --source $Source --out "$Out\dcn_flip_actual.c"
if($LASTEXITCODE -ne 0){throw 'Source extraction failed'}
# Each mutant must fail: either term of Q dropped; post-read or post-stall budget weakened; overrun omitted;
# witness qualification omitted; actual protected source-address helper calls the logger.
if($Mutation) {
    $path="$Out\dcn_flip_actual.c"
    $text=[IO.File]::ReadAllText($path)
    $p='if (NT_SUCCESS(status) && !pendingSet && primary == request)'
    $b='if (DcnQpcUs(now.QuadPart - ProgramStartQpc, frequency) - record.ProgramUs >= (LONG)BC250_DCN_IMMEDIATE_OBSERVE_US ||'
    $o='InterlockedIncrement(&Device->DcnImmediateOverruns);'
    $s='if (steps != 0 && (us - record.ProgramUs >= (LONG)BC250_DCN_IMMEDIATE_OBSERVE_US ||'
    $a='!((Arm->PendingBefore | Arm->PendingAfter) & HUBPREQ0_DCSURF_FLIP_CONTROL__SURFACE_FLIP_PENDING_MASK)'
    $l='InterlockedIncrement(&Device->DcnFlipsHardware);'
    $q='effective = DcnWriterBridgeCurrent(Device, Bridge->Physical, Bridge->Pitch) ||'
    $e='|| bytes > length ||'
    $c='scanned == Physical && again == Physical && primary == Physical &&'
    $r='if (elapsed < 0 || elapsed >= (LONG)BC250_DCN_WRITER_RETIRE_US) break;'
    $z='if (elapsed < 0 || elapsed > (LONG)BC250_DCN_WRITER_RETIRE_US) break;'
    $i='if (KeGetCurrentIrql() != PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;'
    $f='#define BC250_DCN_WRITER_RETIRE_US 45000u'
    # BD-195: a link writer that sets RuntimeDisplayChanged without adopting the reserved buffer (31v2's detach).
    $t='if (InterlockedCompareExchange(&Device->RuntimeDisplayChanged, 0, 0) || !Device->RuntimeFramebuffer'
    # BD-407: a start that decodes the firmware's plane format with no proven row of the display IP (dcn_caps.h).
    $g='!Bc250DcnCapsPrimary(Device->DcnCaps, 4u)'
    $m=@{PendingOnly=@($p,'if (NT_SUCCESS(status) && !pendingSet)');AddressOnly=@($p,'if (NT_SUCCESS(status) && primary == request)')
         BoundAtStart=@($b,'if (us - record.ProgramUs >= (LONG)BC250_DCN_IMMEDIATE_OBSERVE_US ||');OverrunUncounted=@($o,'(void)0;')
         PollAfterStall=@($s,'if (steps > BC250_DCN_IMMEDIATE_OBSERVE_US && (us - record.ProgramUs >= (LONG)BC250_DCN_IMMEDIATE_OBSERVE_US ||')
         PendingArmIgnored=@($a,'TRUE');SourceAddressLogs=@($l,('GuardLog("flip source under L"); '+$l))
         BridgeProofIgnored=@($q,'effective = TRUE ||')
         BridgeExtentIgnored=@($e,'|| length == 0 ||')
         BridgeCurrentUnsafe=@($c,'Physical != 0 && scanned == again && primary == scanned &&')
         BridgeRetirePostStall=@($r,'if (elapsed < 0) break;')
         BridgeRetirePostDeadline=@($z,'if (elapsed < 0) break;')
         BridgeRetireAtDirql=@($i,'if (KeGetCurrentIrql() < PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;')
         BridgeRetireOneFrame=@($f,'#define BC250_DCN_WRITER_RETIRE_US 50u')
         BridgeRetireOld30ms=@($f,'#define BC250_DCN_WRITER_RETIRE_US 30000u')
         BridgeAdoptIgnored=@($t,'if (Device != NULL || !Device->RuntimeFramebuffer'); CursorPlaneLost=@('if (cursorPlaneChanged) DcnCursorPlaneChanged(Device);','if (cursorPlaneChanged) (void)DcnCursorPlaneChanged;')
         BridgeStoppedIgnored=@('return DcnOtgRunning(Device) == 0 &&','return FALSE && DcnOtgRunning(Device) == 0 &&')
         BridgeStoppedAlone=@('DcnHubpDrained(Device) == 1 &&','((void)DcnHubpDrained(Device), 1) &&')
         IpRowIgnored=@($g,'0')
         ImmediateGuardDropped=@('if (Immediate && !DcnFlipIsAddressOnly(Device, Shape, Pitch, PlaneFormat))','if (Immediate && ((void)DcnFlipIsAddressOnly(Device, Shape, Pitch, PlaneFormat), 0))')}[$Mutation]
    $anchors=if($Mutation -eq 'OverrunUncounted'){2}else{1}
    if(([regex]::Matches($text,[regex]::Escape($m[0]))).Count -ne $anchors){throw "$Mutation mutation anchor changed"}
    [IO.File]::WriteAllText($path,$text.Replace($m[0],$m[1]))
}
& $cl /nologo /TC /W4 /WX /O2 /MT -fuse-ld=lld "/I$repo\driver\kmd" "/I$repo\third_party\linux-amdgpu" "/I$($msvc.FullName)\include" "/I$sdk\Include\10.0.26100.0\ucrt" "/Fo$Out\" "/Fe$Out\dcn_flip_test.exe" "$Out\dcn_flip_actual.c" "$repo\driver\kmd\dcn_translate.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if($LASTEXITCODE -ne 0){throw 'Host build failed'}
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\dcn_flip_test.exe"
