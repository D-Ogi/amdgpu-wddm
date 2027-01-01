# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# One tick of the clock governor (dpm_tick_test.c). DpmTick and everything it calls come out of dpm.c as a copy, so a
# negative control changes the copy and never the tree. The policies are bc250_dpm.c and bc250_dpm_ss.c themselves.
#  -Mutation paused-reads      a tick out of D0 reads the temperature all the same.
#  -Mutation marker-ignored    the clock is raised before the session marker is durable.
#  -Mutation curve-held-back   a curve that is due waits for the next level change.
#  -Mutation down-raises       the clock leaves the floor while the system goes down.
#  -Mutation mismatch-ignored  a read-back that is not the committed point asks for no resync.
#  -Mutation giveup-late       the governor gives up one failed transition late.
#  -Mutation giveup-confirmed  a governor that gave up still reports the confirmation that its fallback deleted.
#  -Mutation refused-pending   a start that refused its settings reports the pending mark of the request.
#  -Mutation fan-one-tick      the fan gets the share of one tick instead of the whole second.
#  -Mutation gave-up-governs   a governor that gave up still moves the clock.
#  -Mutation line-under-lock   the tick writes a log line while it holds a spin lock.
#  -Mutation lock-left-held    the tick returns with a spin lock held.
#  -Mutation one-policy        the classic policy decides also in a start with the state-space one.
#  -Mutation joint-unsaid      the CPU limit of the joint arm does not reach the CPU surface under the state-space policy.
#  -Mutation joint-stays       a governor that gave up leaves the CPU limit behind.
#  -Mutation compute-open      an open compute context counts as compute work.
#  -Mutation compute-forever   the last submission of a compute context counts for the rest of the start.
#  -Mutation compute-late      a submission later than the time of the tick counts as no work.
#  -Mutation compute-any       a submission of a graphics context counts as compute work (wddm.c).
#  -Mutation compute-outlives  the work of the last context stays after it closed.
param([string]$Root=$(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),[string]$Out="$Root\scratch\build\dpm-tick",[ValidateSet('','paused-reads','marker-ignored','curve-held-back','down-raises','mismatch-ignored','giveup-late','giveup-confirmed','refused-pending','fan-one-tick','gave-up-governs','line-under-lock','lock-left-held','one-policy','joint-unsaid','joint-stays','compute-open','compute-forever','compute-late','compute-any','compute-outlives')][string]$Mutation='')
$ErrorActionPreference='Stop'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$env:TEMP=Join-Path $Root 'scratch\tmp';$env:TMP=$env:TEMP
New-Item -ItemType Directory -Force $Out | Out-Null
$dpm=(Get-Content "$repo\driver\kmd\dpm.c" -Raw).Replace("`r`n","`n")

function Get-Part([string]$Text,[string]$Start,[string]$File){
    $at=$Text.IndexOf($Start)
    if($at -lt 0 -or $Text.IndexOf($Start,$at+1) -ge 0){throw "$File does not have exactly one: $Start"}
    $end=$Text.IndexOf("`n}",$at)
    return $Text.Substring($at,$Text.IndexOf("`n",$end+1)+1-$at)
}

# The types the tick needs from the driver's own headers, so that a change of either reaches this test.
$types=@(Get-Part ((Get-Content "$repo\driver\kmd\fan.h" -Raw).Replace("`r`n","`n")) 'typedef struct _BC250_FAN_LOAD {' 'fan.h')
$types+=[regex]::Match((Get-Content "$repo\driver\kmd\hwmon.h" -Raw),'(?m)^#define BC250_HWMON_PERIOD_MS .*$').Value
if(-not $types[1]){throw 'hwmon.h has no BC250_HWMON_PERIOD_MS'}
[IO.File]::WriteAllText((Join-Path $Out 'dpm-tick-types.inc'),($types -join "`n")+"`n")

# DpmTick and its whole closure inside dpm.c, in the order the file has them, and the count of the compute contexts.
$names=@(
 'static const char* const g_Throttle[','static const char* const g_JointReason[',
 'static BOOLEAN ThermalEqual(','static BOOLEAN ZoneEqual(','static BOOLEAN ThresholdsEqual(','static BOOLEAN TuneEqual(',
 'static ULONG TuneFloorMHz(','static void DpmLogTune(','static void DpmTakeTune(',
 'static NTSTATUS StoreLogged(','static NTSTATUS DeleteLogged(',
 'static ULONG DpmLevelMvSerial(','static ULONG DpmLevelVid(','static void DpmLogCurve(','static void PersistFallback(',
 'static NTSTATUS DpmSessionIn(','static NTSTATUS DpmSessionOut(','static BOOLEAN Governing(','static const char* DpmModeName(',
 'static ULONGLONG DpmBusyTotal(','typedef struct _DPM_TICK {','static ULONG DpmMarkFlags(',
'static void DpmPublishTickFields(','static void DpmPublish(',
 'static void DpmLogLine(','static void DpmLogIdleLine(','static void DpmLogRecallLine(','static void DpmLogSustainLine(',
 'static void DpmLogComputeLine(','static const char* DpmJointReasonName(','static void DpmLogJointLine(',
 'static void DpmLogCurveLine(','static BOOLEAN DpmApplyEx(','static BOOLEAN DpmApply(','static void DpmCurveApplied(',
 'static void DpmGiveUp(','static void DpmInstallCurve(','static void DpmDecideFixed(','static void DpmHoldFloor(','static void DpmRefuseStart(','static void DpmResyncLevel(','static void DpmJointPublishWant(','static void DpmJointTick(',
 'static void DpmJointEnd(','static ULONG DpmAccountBusy(','static ULONG DpmCurveWindow(','typedef struct _DPM_POWER {',
 'static BOOLEAN DpmComputeWorking(','static void DpmFillInput(','static void DpmSsFillInput(','static void DpmSsMirror(','static void DpmSsJoint(',
 'static ULONG DpmSsStep(','static ULONG DpmClassicStep(','static void DpmLogComputeSet(','static ULONG DpmSessionMark(',
 'static const char* DpmLoadReason(','static void DpmApplyTarget(','static void DpmGovernTick(','static void DpmVerifyClock(','static void DpmHwmonTick(',
 'static void DpmLogBlock(','static void DpmTick(','void DpmComputeContextAdd(')
$parts=@([regex]::Matches($dpm,'(?m)^#define DPM_SETTING_(MODE|PENDING|CONFIRMED|SESSION|LAST_REASON|CLOSED) .*$').Value)
if($parts.Count -ne 6){throw "dpm.c: $($parts.Count) setting names, 6 expected"}
$parts+=foreach($n in $names){Get-Part $dpm $n 'dpm.c'}
# The one place that says which submissions are compute work.
$parts+=Get-Part ((Get-Content "$repo\driver\kmd\wddm.c" -Raw).Replace("`r`n","`n")) 'static NTSTATUS WddmSubmitUmd(' 'wddm.c'
$code=($parts -join "`n")+"`n"

# Each control: the live text, how often the copy has it, and what replaces it.
$control=@{
    'paused-reads'     =@("    if (InterlockedCompareExchange(&S->Paused, 0, 0)) {",1,"    status = SmuReadTemperature(&Device->Smu, &T->TemperatureMc);`n    if (InterlockedCompareExchange(&S->Paused, 0, 0)) {")
    'marker-ignored'   =@("            T->SessionRefused = TRUE;`n            return BC250_DPM_FLOOR_LEVEL;",1,"            T->SessionRefused = TRUE;`n            return Target;")
    'curve-held-back'  =@('    } else if (CurveTake) {',1,'    } else if (CurveTake && Target == 0) {')
    'down-raises'      =@('bc250_dpm_system_down_target(target, InterlockedCompareExchange(&S->SystemDown, 0, 0) != 0)',1,'bc250_dpm_system_down_target(target, 0)')
    'mismatch-ignored' =@("                 bc250_dpm_level_mhz(S->Gov.level), DpmLevelVid(S, S->Gov.level));`n        InterlockedExchange(&S->Resync, 1);",1,"                 bc250_dpm_level_mhz(S->Gov.level), DpmLevelVid(S, S->Gov.level));")
    'giveup-late'      =@('        if (S->ErrorsInRow >= BC250_DPM_ERROR_LIMIT) DpmGiveUp(Device, S, T);',1,'        if (S->ErrorsInRow > BC250_DPM_ERROR_LIMIT) DpmGiveUp(Device, S, T);')
    'giveup-confirmed' =@("    S->Mark = BC250_START_MARK_NONE;`n    S->Session.marked = 0;",1,"    if (S->Mark == BC250_START_MARK_PENDING) S->Mark = BC250_START_MARK_NONE;`n    S->Session.marked = 0;")
    'refused-pending'  =@("    S->Mark = BC250_START_MARK_NONE;`n    S->JointOn = FALSE;",1,'    S->JointOn = FALSE;')
    'gave-up-governs'  =@('    return S->Decision.mode == BC250_DPM_MODE_DPM && !S->GaveUp;',1,'    return S->Decision.mode == BC250_DPM_MODE_DPM;')
    'line-under-lock'  =@('    reverted = bc250_dpm_curve_tick(&S->Curve, DtMs) ? TRUE : FALSE;',1,'    reverted = bc250_dpm_curve_tick(&S->Curve, DtMs) ? TRUE : FALSE; GuardLog("dpm: one line too many");')
    'lock-left-held'   =@('    reverted = bc250_dpm_curve_tick(&S->Curve, DtMs) ? TRUE : FALSE;',1,'    reverted = bc250_dpm_curve_tick(&S->Curve, DtMs) ? TRUE : FALSE; KeAcquireSpinLock(&S->SnapLock, &irql);')
    'one-policy'       =@('    target = S->SsOn ? DpmSsStep(Device, S, T, &in, &power) : DpmClassicStep(S, T, &in);',1,"    target = DpmClassicStep(S, T, &in);`n    if (target > BC250_DPM_OC_TOP_LEVEL) target = DpmSsStep(Device, S, T, &in, &power);")
    'joint-unsaid'     =@("    DpmJointPublishWant(Device, want, want != before ? TRUE : FALSE);`n    if (want != before)`n        GuardLog(`"dpm: ss joint",1,"    DpmJointPublishWant(Device, before, FALSE);`n    if (want != before)`n        GuardLog(`"dpm: ss joint")
    'joint-stays'      =@('        DpmJointEnd(Device, S, "the governor stopped governing");',1,'        if (S->Decision.mode != BC250_DPM_MODE_DPM) DpmJointEnd(Device, S, "the governor stopped governing");')
    'compute-open'     =@('    In->compute_work = DpmComputeWorking(S, T->Last);',1,'    In->compute_work = (unsigned int)InterlockedCompareExchange(&S->ComputeContexts, 0, 0);')
    'compute-forever'  =@('    return contexts > 0 && age <= 10000ll * BC250_DPM_COMPUTE_WORK_MS;',1,'    return contexts > 0 && age <= (LONG64)Now - 1;')
    'compute-late'     =@('    return contexts > 0 && age <= 10000ll * BC250_DPM_COMPUTE_WORK_MS;',1,'    return contexts > 0 && (ULONGLONG)age <= 10000ull * BC250_DPM_COMPUTE_WORK_MS;')
    'compute-any'      =@('    if (Context->ComputeContext) DpmComputeWork(&Device->Dpm);',1,'    DpmComputeWork(&Device->Dpm);')
    'compute-outlives' =@('    if (now <= 0) InterlockedExchange64(&s->ComputeWorkAt, 0);',1,'')
    'fan-one-tick'     =@('    load.BusyPermille = T->FanBusyMs != 0 ? (ULONG)(T->FanBusyWeighted / T->FanBusyMs) : T->Permille;',1,'    load.BusyPermille = T->Permille;')
}
if($Mutation){
    $live,$count,$broken=$control[$Mutation]
    if(([regex]::Matches($code,[regex]::Escape($live))).Count -ne $count){throw "negative control ${Mutation}: its line moved"}
    $code=$code.Replace($live,$broken)
}
[IO.File]::WriteAllText((Join-Path $Out 'dpm-tick.inc'),$code)

$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$sdk=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp\c';$libs=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp.x64\c'
$include=@($Out,"$repo\driver\kmd","$repo\driver\shim\include","$repo\driver\shim\generated","$repo\driver\amdgpu-import","$($msvc.FullName)\include","$sdk\Include\10.0.26100.0\ucrt","$sdk\Include\10.0.26100.0\um","$sdk\Include\10.0.26100.0\shared") | ForEach-Object {"/I$_"}
& "$($msvc.FullName)\bin\Hostx64\x64\cl.exe" /nologo /TC /W4 /WX /O2 /MT @include "/Fo$Out\" "/Fe$Out\dpm_tick_test.exe" "$PSScriptRoot\dpm_tick_test.c" "$repo\driver\shim\bc250_clock.c" "$repo\driver\shim\bc250_dpm.c" "$repo\driver\shim\bc250_dpm_ss.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if($LASTEXITCODE -ne 0){throw 'dpm tick host build failed'}
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\dpm_tick_test.exe"
