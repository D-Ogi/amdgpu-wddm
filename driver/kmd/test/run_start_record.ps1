# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# BD-122: the start record (guard.c, StartRecord in the state store) and the start path that writes it, on the host.
#
#   pwsh -NoProfile -File driver\kmd\test\run_start_record.ps1 [-Root P:\BC-250] [-Out <dir>] [-Repo <tree>]
#
# The real sources are extracted by text, like every other host test here: the BD-122 section of guard.c and the
# whole of Bc250StartDevice from pnp.c. -Repo runs the same test against another tree, which is how the negative
# control "this test fails on the base commit" is shown: a tree without the section gets the six recorder
# functions as no-ops, so the test compiles and reports what is missing instead of failing to build.
#
# Each mutation is one requirement's negative control and must make the test fail:
#   -GateOnKeepLog     the record behind Parameters\KeepLog, which is what BD-122 was: requirement 1.
#   -NoAttemptRecord   no "attempt" record at the start's entry, so an older boot's failure stays readable as
#                      this boot's reason: requirement 2.
#   -RecordBeforeCleanup  the record written before the failure path's cleanup: requirement 4 (the order).
#   -RecordAtAnyIrql   the PASSIVE_LEVEL check dropped: requirement 4 (the IRQL).
#   -LogAfterCleanup   the failure point ignored, so the kept lines are the teardown's and not the failing step's:
#                      requirement 1 (the log lines that lead up to the failure).
#   -NoInitialBlank / -NoFinalBlank  omit one hardware blank while keeping the
#                      rest of StartDevice intact: the sequencing cases must fail.
#   -KeepStopVisibilityHold  leave the startup hold set during stop: the rollback
#                      cases must fail before the modeled display handoff.
#   -NoColdReserveCheck  BD-341: the start ignores the answer of the cold scan-out reserve check, so a reserve in
#                      the top of VRAM passes silently: the ColdScanoutReserve cases must fail.
#   -NoChildBegin      BD-341: the start does not begin the child-event ring, so the first child event of a start
#                      goes into the ring of the start before it: the child ring cases must fail.
#   -NoStartOutput     BD-343: the start does not give the start-health witness its output state, so a start
#                      without a display has no rule that can confirm it: the output cases must fail.
#   -NoMemoryRecord    WDDM 2.6: a failure leaves no result in memory, so DxgkDdiCollectDiagnosticInfo reads the
#                      attempt and not the failure: the in-memory record cases must fail.
#   -AddIdentityFirst  WDDM 2.6: the AddDevice record names the new device object before its values are in, so a
#                      reader beside the writer pairs that object with the values of the record before: must fail.
#   -KeepStartAtAdd    WDDM 2.6: an added device object keeps the start record in memory of an earlier device
#                      object of the image, so the black box gives it a start that is not its own: must fail.
#   -NoIdentityCheck   ADR 0022: the start goes on when the function is not the admitted one, so BAR5 of an unknown
#                      card is mapped and written: the identity cases must fail.
#   -NoResourceCheck   ADR 0022: the start goes on when Windows gave other resources than the driver knows, so it reads
#                      a function that it does not know: the resource cases must fail.
#   -NoInventoryCheck  ADR 0022: the start goes on with other hardware blocks than the driver has code for, so it
#                      programs them with wrong addresses: the inventory cases must fail.
#   -NoRenderOnlyDisplaySkip  Render-only (DisplayBackend == NONE) takes UEFI POST display ownership and runs DCN 2.01
#                             startup blanking/connector steps: the render-only cases must fail.
#   -NoRecordLock             StartRecordWrite drops g_StartRecordLock acquisition/release: the lock checks must fail.
#   -MirrorIgnorePdo          GuardStartRecordView ignores PhysicalDeviceObject and returns the first non-NULL slot:
#                             the multi-adapter mirror isolation checks must fail.
#   -NoEarlyQuietInit         Bc250StartDevice omits pre-start IhQuiet initialization: an early M3/inventory unwind
#                             before GartStart must fail GpuStopUnconfirmed checks via real stop functions.
param([string]$Root=$(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
      [string]$Out="$Root\scratch\build\startrecord",
      [string]$Repo=(Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path,
      [switch]$GateOnKeepLog,[switch]$NoAttemptRecord,[switch]$RecordBeforeCleanup,[switch]$RecordAtAnyIrql,
      [switch]$LogAfterCleanup,[switch]$NoInitialBlank,[switch]$NoFinalBlank,
      [switch]$KeepStopVisibilityHold,[switch]$NoColdReserveCheck,[switch]$NoChildBegin,[switch]$NoStartOutput,
      [switch]$NoMemoryRecord,[switch]$AddIdentityFirst,[switch]$KeepStartAtAdd,[switch]$NoIdentityCheck,
      [switch]$NoResourceCheck,[switch]$NoInventoryCheck,[switch]$NoRenderOnlyDisplaySkip,
      [switch]$NoRecordLock,[switch]$MirrorIgnorePdo,[switch]$NoEarlyQuietInit)
$ErrorActionPreference='Stop'
$env:TEMP=Join-Path $Root 'scratch\tmp';$env:TMP=$env:TEMP
New-Item -ItemType Directory -Force $env:TEMP | Out-Null
New-Item -ItemType Directory -Force $Out | Out-Null

# ---- guard.c: the BD-122 section ---------------------------------------------------------------------------------
$source=Get-Content (Join-Path $Repo 'driver\kmd\guard.c') -Raw
$first=$source.IndexOf('// ---- BD-122:')
$last=$source.IndexOf('// ---- BD-090:')
if ($first -lt 0 -or $last -lt $first) {
    Write-Host "guard.c in $Repo has no BD-122 section: the recorders are stubbed, so this run is the control"
    $code=@'
/* No BD-122 section in this tree. The entry points exist so the test can run and report what is absent. Every
   function the test or the extracted Bc250StartDevice calls has to be here, or the control fails to build instead
   of reporting what the base tree does not do. */
void GuardStartStep(BC250_DEVICE* Device, PCWSTR Step){(void)Device;(void)Step;}
void GuardStartSubStep(BC250_DEVICE* Device, PCWSTR SubStep){(void)Device;(void)SubStep;}
void GuardStartDetail(BC250_DEVICE* Device, PCWSTR Format, ...){(void)Device;(void)Format;}
void GuardStartFailureMark(BC250_DEVICE* Device){(void)Device;}
void GuardRecordStartAttempt(BC250_DEVICE* Device){(void)Device;}
void GuardRecordStartRefused(BC250_DEVICE* Device, NTSTATUS Status){(void)Device;(void)Status;}
void GuardRecordStartFailed(BC250_DEVICE* Device, NTSTATUS Status){(void)Device;(void)Status;}
void GuardRecordStartStarted(BC250_DEVICE* Device){(void)Device;}
void GuardStartDisplay(BC250_DEVICE* Device, ULONG State){(void)Device;(void)State;}
void GuardStartRecordView(PVOID Pdo, BC250_START_RECORD_VIEW* View){(void)Pdo;memset(View,0,sizeof(*View));}
void GuardReleaseStartRecord(PVOID Pdo){(void)Pdo;}
void GuardRecordAddDevice(PVOID Pdo, PCWSTR Step, NTSTATUS Status){(void)Pdo;(void)Step;(void)Status;}
void GuardAddRecordView(PVOID Pdo, BC250_ADD_RECORD_VIEW* View){(void)Pdo;memset(View,0,sizeof(*View));}
'@
} else {
    if (!$source.Contains('KeInitializeMutex(&g_StartRecordLock, 0);')) { throw 'guard.c: g_StartRecordLock is not initialized' }
    $code=$source.Substring($first,$last-$first)
    if ($GateOnKeepLog) {
        $code=$code.Replace('    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !DriverStateReady()) {',
            "    if (GuardReadSetting(L`"KeepLog`", 0) == 0) return;`n    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !DriverStateReady()) {")
    }
    if ($RecordAtAnyIrql) {
        $code=$code.Replace('if (KeGetCurrentIrql() != PASSIVE_LEVEL || !DriverStateReady()) {',
                            'if (!DriverStateReady()) {')
    }
    function Set-ExactMutation([string]$Text,[string]$Live,[string]$Dead,[int]$Expected,[string]$What) {
        $count = ([regex]::Matches($Text, [regex]::Escape($Live))).Count
        if ($count -ne $Expected) { throw "negative control ($What): expected $Expected occurrence(s), found $count" }
        return $Text.Replace($Live, $Dead)
    }
    if ($LogAfterCleanup) {
        $code = Set-ExactMutation $code 'ULONG mark = Device->StartRecord.LogMark;' 'ULONG mark = 0;' 1 'LogAfterCleanup'
    }
    if ($NoMemoryRecord) {
        $code = Set-ExactMutation $code '    Device->StartRecord.Result = Bc250StartResultFailed;' '' 1 'NoMemoryRecord'
    }
    if ($AddIdentityFirst) {
        $code = Set-ExactMutation $code '    (void)InterlockedExchangePointer(&g_AddDevice, NULL);' '    (void)InterlockedExchangePointer(&g_AddDevice, PhysicalDeviceObject);' 1 'AddIdentityFirst'
    }
    if ($KeepStartAtAdd) {
        $code = Set-ExactMutation $code '    if (NT_SUCCESS(Status)) GuardReleaseStartRecord(PhysicalDeviceObject);' '' 1 'KeepStartAtAdd'
    }
    if ($NoRecordLock) {
        $code = Set-ExactMutation $code '    KeWaitForSingleObject(&g_StartRecordLock, Executive, KernelMode, FALSE, NULL);' '' 1 'NoRecordLock acquire'
        $code = Set-ExactMutation $code 'KeReleaseMutex(&g_StartRecordLock, FALSE);' '' 3 'NoRecordLock release'
    }
    if ($MirrorIgnorePdo) {
        $code = Set-ExactMutation $code '            if (pdo != PhysicalDeviceObject) continue;' '            if (pdo == NULL) continue;' 1 'MirrorIgnorePdo'
    }
}
[IO.File]::WriteAllText((Join-Path $Out 'record_actual.inc'),$code)

# ---- pnp.c: the whole of Bc250StartDevice ------------------------------------------------------------------------
$source=Get-Content (Join-Path $Repo 'driver\kmd\pnp.c') -Raw
$first=$source.IndexOf('NTSTATUS Bc250StartDevice(')
$last=$source.IndexOf('NTSTATUS Bc250StopDevice(',$first)
if ($first -lt 0 -or $last -lt $first) { throw 'pnp.c has no Bc250StartDevice' }
# The helper that StartDevice calls stands before it. An older tree (-Repo) does not have it.
$helper=$source.IndexOf('static void DisplayStartCounts(')
if ($helper -ge 0 -and $helper -lt $first) { $first=$helper }
$pnp=$source.Substring($first,$last-$first)
foreach($mutation in @(@{Enabled=$NoInitialBlank;Step='StartDisplayBlank';Call='DcnBeginStartVisibility\(device,\s*&displayBlankOwned\)'},
                       @{Enabled=$NoFinalBlank;Step='StartDisplayBlankConfirm';Call='DcnSetVisibility\(device,\s*FALSE\)'})) {
    if(!$mutation.Enabled){continue}
    $step='GuardStartStep(device, L"'+$mutation.Step+'");'
    $at=$pnp.IndexOf($step)
    if($at -lt 0){throw "pnp.c has no $step for the blanking control"}
    $call=[regex]::Match($pnp.Substring($at),'status\s*=\s*'+$mutation.Call+';')
    if(!$call.Success){throw "pnp.c has no visibility call after $step"}
    $at+=$call.Index
    $pnp=$pnp.Remove($at,$call.Length).Insert($at,'status=STATUS_SUCCESS; /* negative control */')
}
if ($NoAttemptRecord) {
    if ($pnp -notmatch '(?m)^\s*GuardRecordStartAttempt\(device\);') { throw 'pnp.c has no GuardRecordStartAttempt call to drop' }
    $pnp=$pnp -replace '(?m)^\s*GuardRecordStartAttempt\(device\);',''
}
if ($RecordBeforeCleanup) {
    if ($pnp -notmatch '(?m)^\s*GuardRecordStartFailed\(device, status\);') { throw 'pnp.c has no GuardRecordStartFailed(device, status) call to move' }
    $pnp=$pnp -replace '(?m)^\s*GuardRecordStartFailed\(device, status\);',''
    $pnp=$pnp.Replace("failed:`n","failed:`n    GuardRecordStartFailed(device, status);`n")
    $pnp=$pnp.Replace("failed:`r`n","failed:`r`n    GuardRecordStartFailed(device, status);`r`n")
}
if ($NoColdReserveCheck) {
    $check='status = VramFirmwareRangeBelowTop(device, topReserved);'
    if (!$pnp.Contains($check)) { throw 'pnp.c has no cold scan-out reserve check to drop' }
    $pnp=$pnp.Replace($check,'(void)VramFirmwareRangeBelowTop(device, topReserved); status=STATUS_SUCCESS; /* negative control */')
}
if ($NoIdentityCheck) {
    $check='status = PnpReadIdentity(device);'
    if (!$pnp.Contains($check)) { throw 'pnp.c has no identity check to drop' }
    $pnp=$pnp.Replace($check,'(void)PnpReadIdentity(device); status=STATUS_SUCCESS; /* negative control */')
}
if ($NoResourceCheck) {
    $check='status = MmioCheckResources(device);'
    if (!$pnp.Contains($check)) { throw 'pnp.c has no resource check to drop' }
    $pnp=$pnp.Replace($check,'(void)MmioCheckResources(device); status=STATUS_SUCCESS; /* negative control */')
}
if ($NoInventoryCheck) {
    $check='status = InventoryAdmit(device);'
    if (!$pnp.Contains($check)) { throw 'pnp.c has no inventory check to drop' }
    $pnp=$pnp.Replace($check,'(void)InventoryAdmit(device); status=STATUS_SUCCESS; /* negative control */')
}
if ($NoStartOutput) {
    $output='StartHealthOutput(device,device->DisplayStart,ConnectorChildConnected(device));'
    if (!$pnp.Contains($output)) { throw 'pnp.c has no StartHealthOutput call to drop' }
    $pnp=$pnp.Replace($output,'/* negative control: no output state */')
}
if ($NoChildBegin) {
    $begin='ConnectorChildBegin(device);'
    if (!$pnp.Contains($begin)) { throw 'pnp.c has no ConnectorChildBegin call to drop' }
    $pnp=$pnp.Replace($begin,'/* negative control: no child ring begin */')
}
if ($NoRenderOnlyDisplaySkip) {
    $guard='if (!Bc250DisplayBackendHasDisplay(device->DisplayBackend))'
    if (!$pnp.Contains($guard)) { throw 'pnp.c has no render-only display skip guard to drop' }
    $pnp=$pnp.Replace($guard,'if (device->Started && !device->Started)')
}
if ($NoEarlyQuietInit) {
    $quietInit='device->IhQuiet=TRUE;'
    if (($pnp.Split(@($quietInit),[StringSplitOptions]::None).Count - 1) -ne 1) { throw 'pnp.c has no unique early IhQuiet init to drop' }
    $pnp=$pnp.Replace($quietInit,'/* negative control: no early quiet init */')
}
[IO.File]::WriteAllText((Join-Path $Out 'pnp_actual.inc'),$pnp)
# Extract the six real stop-quiet retirement functions (ih.c, gfx.c, psp.c, gart.c) so early StartDevice
# unwinds before GartStart prove they never spuriously latch GpuStopUnconfirmed.
function Get-VoidFunc([string]$File,[string]$Name) {
    $txt=(Get-Content (Join-Path $Repo "driver\kmd\$File") -Raw)
    $m=[regex]::Matches($txt,"(?m)^void $Name\([^;{}]*\)\s*\{")
    if ($m.Count -ne 1) { throw "$File has $($m.Count) definitions of $Name" }
    $end=$m[0].Index+$m[0].Length;$depth=1
    while ($depth -gt 0 -and $end -lt $txt.Length) {
        if ($txt[$end] -eq '{') { $depth++ } elseif ($txt[$end] -eq '}') { $depth-- }
        $end++
    }
    if ($depth -ne 0) { throw "$File $Name unbalanced braces" }
    return $txt.Substring($m[0].Index,$end-$m[0].Index)
}
$stopQuiet = @(
    (Get-VoidFunc 'ih.c' 'IhStop'),
    (Get-VoidFunc 'gfx.c' 'GfxPrepareStop'),
    (Get-VoidFunc 'psp.c' 'PspStop'),
    (Get-VoidFunc 'gart.c' 'GartPrepareStop'),
    (Get-VoidFunc 'gfx.c' 'GfxStop'),
    (Get-VoidFunc 'gart.c' 'GartStop')
) -join "`n`n"
[IO.File]::WriteAllText((Join-Path $Out 'stop_quiet_actual.inc'),$stopQuiet)
# Execute the real stop admission and startup-hold release before the modeled
# hardware teardown. This catches a missing release without copying that policy
# into the mock. The remainder of StopDevice has separate teardown tests.
$stopFirst=$source.IndexOf('NTSTATUS Bc250StopDevice(')
$stopLast=$source.IndexOf('    wasStarted=device->Started;',$stopFirst)
if($stopFirst -lt 0 -or $stopLast -lt $stopFirst){throw 'pnp.c has no stop visibility prelude'}
$stop=$source.Substring($stopFirst,$stopLast-$stopFirst).Replace('NTSTATUS Bc250StopDevice(',
    'static NTSTATUS StartTestStopPrelude(')
if($KeepStopVisibilityHold){
    $release='InterlockedExchange(&device->StartVisibilityPending,0);'
    if(!$stop.Contains($release)){throw 'pnp.c has no startup visibility release in stop'}
    $stop=$stop.Replace($release,'/* negative control: startup hold kept */')
}
$stop+="    (void)wasStarted; (void)connectorStatus; return STATUS_SUCCESS;`n}`n"
[IO.File]::WriteAllText((Join-Path $Out 'stop_visibility_actual.inc'),$stop)
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'start_record_test.c') -Destination (Join-Path $Out 'test.c') -Force

$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$sdk=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp\c';$libs=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp.x64\c'
& "$($msvc.FullName)\bin\Hostx64\x64\cl.exe" /nologo /TC /W4 /WX /O2 /MT "/I$Repo\driver\kmd" "/I$($msvc.FullName)\include" "/I$sdk\Include\10.0.26100.0\ucrt" "/Fo$Out\" "/Fe$Out\start_record_test.exe" "$Out\test.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if($LASTEXITCODE -ne 0){throw 'start record host build failed'}
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\start_record_test.exe"
