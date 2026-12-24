# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
param([string]$Root=$(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),[string]$Out="$Root\scratch\build\adapter-reset",[switch]$LastSampleOnly,[switch]$IgnoreSdmaIdle,[switch]$PartialBegin,[switch]$CompleteNonEmptyWindow,[switch]$ReorderWitnessTable,[switch]$CommitBeforeWitness,[switch]$PlanIgnoresMode,[switch]$PlanResetsRetired,[switch]$ReleaseInFlight,[switch]$QueueResetAfterWitness,[switch]$ReleaseBeforeBusyCheck,[switch]$NoResetProfileGuard,[switch]$NoResetEngineProfileGuard)
$ErrorActionPreference='Stop'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$env:TEMP=Join-Path $Root 'scratch\tmp';$env:TMP=$env:TEMP
New-Item -ItemType Directory -Force $Out | Out-Null
# TDR recovery S1. The header under test is copied next to the build, so that a
# negative control changes the copy and never the tree (the pattern of run_hang_recovery.ps1). Each control must
# fail by a check, not by a build error, or it proves nothing:
#   -LastSampleOnly          the witnesses look at the last register sample only, so a busy first sample passes.
#   -IgnoreSdmaIdle          SDMA0_STATUS_REG.IDLE is not a witness.
#   -PartialBegin            the begin of the reset sets ResetActive node by node, so a refusal leaves nodes begun.
#   -CompleteNonEmptyWindow  the restart completes a window packet that has commands, which never ran.
#   -ReorderWitnessTable     wddm.c's register table swaps two entries (the source check below).
#   -CommitBeforeWitness     wddm.c opens the window before it computes the witnesses (the source check below).
#   -PlanIgnoresMode         the queue resets of ResetFromTimeout also run in mode 1 (idle only) and mode 0.
#   -PlanResetsRetired       the SDMA0 queue reset also runs when the paging ring retired by itself.
#   -ReleaseInFlight         the commit releases the paging queue while a packet is still on SDMA0.
#   -QueueResetAfterWitness  wddm.c runs the queue resets after the witnesses (the source check below).
#   -ReleaseBeforeBusyCheck  wddm.c releases the paging queue before the busy refusal (the source check below).
#   -NoResetProfileGuard        wddm.c Bc250WddmResetFromTimeout enters WddmAdapterReset without checking GC 10.1.3 profile.
#   -NoResetEngineProfileGuard  wddm.c Bc250WddmResetEngine enters soft recovery without checking GC 10.1.3 profile.
$header=Get-Content "$repo\driver\kmd\adapter_reset.h" -Raw
if($LastSampleOnly){
    $live='    for (i = 0; i < count; i++) busy |= Bc250AdapterSampleBusy(&samples[i], sdmaRingInUse);'
    if(!$header.Contains($live)){throw 'negative control: the sample loop moved'}
    $header=$header.Replace($live,'    for (i = 0; i < count; i++) if (i + 1 == count) busy |= Bc250AdapterSampleBusy(&samples[i], sdmaRingInUse);')
}
if($IgnoreSdmaIdle){
    $live='        !(s->Value[BC250_ADAPTER_REG_SDMA0_STATUS] & SDMA0_STATUS_REG__IDLE_MASK))'
    if(!$header.Contains($live)){throw 'negative control: the SDMA0 idle test moved'}
    $header=$header.Replace($live,'        0)')
}
if($PartialBegin){
    $live='    if (reasons != 0) return reasons;'
    if(!$header.Contains($live)){throw 'negative control: the all-or-nothing return moved'}
    $header=$header.Replace($live,'    for (n = 0; n < nodeCount && n < 1; n++) states[n].ResetActive = 1;' + "`n" + $live)
}
if($CompleteNonEmptyWindow){
    $live='    if (nonEmpty != 0) return BC250_ADAPTER_WINDOW_CLOSE;'
    if(!$header.Contains($live)){throw 'negative control: the window close moved'}
    $header=$header.Replace($live,'    if (nonEmpty != 0) return BC250_ADAPTER_WINDOW_COMPLETE;')
}
if($PlanIgnoresMode){
    $live='    if (adapterRecovery != BC250_ADAPTER_RECOVERY_KILL || rings == 0) return 0;'
    if(!$header.Contains($live)){throw 'negative control: the mode test of the plan moved'}
    $header=$header.Replace($live,'    if (rings == 0) return 0;' + "`n" + '    (void)adapterRecovery;')
}
if($PlanResetsRetired){
    $live='    if (nodeCount > 1u && !rings->PagingRetired && (caps & BC250_QRESET_CAP_SDMA) != 0)'
    if(!$header.Contains($live)){throw 'negative control: the SDMA0 plan moved'}
    $header=$header.Replace($live,'    if (nodeCount > 1u && (caps & BC250_QRESET_CAP_SDMA) != 0)')
}
if($ReleaseInFlight){
    $live='    return pagingRingRetired != 0 && hwPacketPending == 0;'
    if(!$header.Contains($live)){throw 'negative control: the paging release moved'}
    $header=$header.Replace($live,'    (void)hwPacketPending;' + "`n" + '    return pagingRingRetired != 0;')
}
[IO.File]::WriteAllText((Join-Path $Out 'adapter_reset.h'),$header)

# The source checks. The host model cannot compile wddm.c, so three of its properties are read from the text:
#  1. g_AdapterWitnessRegisters names the registers in the order of the BC250_ADAPTER_REG_* indexes (the test's own
#     table, whose offsets it checks against the read list, uses the same order).
#  2. WddmAdapterReset computes the witnesses, refuses on a busy mask, and only then opens the window and returns
#     TRUE. A success return before the witnesses would be a success without proof.
#  3. Bc250WddmResetFromTimeout, Bc250WddmResetEngine, and WddmAdapterSample gate Cyan Skillfish recovery and witness
#     MMIO behind Bc250DeviceProfileHasCyanSkillfishMmio so non-GC-10.1.3 profiles fail closed.
# The test-start and test-end lines mark the source checks as a test step: a negative control that must fail here
# names this step in tools\quality\quick.ps1 (Step), and gate_cache.py accepts only that failure (BD-237).
Write-Output 'test-start: source checks'
$wddm=Get-Content "$repo\driver\kmd\wddm.c" -Raw
$order=@('BC250_REG_GC_GRBM_STATUS,','BC250_REG_GC_CP_STAT,','BC250_REG_GC_CP_CPC_STATUS,','BC250_REG_GC_SDMA0_STATUS_REG,','BC250_REG_GC_SDMA0_GFX_RB_RPTR,','BC250_REG_GC_SDMA0_GFX_RB_RPTR_HI,','BC250_REG_GC_SDMA0_GFX_RB_WPTR,','BC250_REG_GC_SDMA0_GFX_RB_WPTR_HI,')
if($ReorderWitnessTable){
    $live='    BC250_REG_GC_GRBM_STATUS, BC250_REG_GC_CP_STAT, BC250_REG_GC_CP_CPC_STATUS,'
    if(!$wddm.Contains($live)){throw 'negative control: the witness table moved'}
    $wddm=$wddm.Replace($live,'    BC250_REG_GC_CP_STAT, BC250_REG_GC_GRBM_STATUS, BC250_REG_GC_CP_CPC_STATUS,')
}
$at=$wddm.IndexOf('static const ULONG g_AdapterWitnessRegisters[BC250_ADAPTER_SAMPLE_REGISTERS] = {')
if($at -lt 0){Write-Output 'FAIL source check: g_AdapterWitnessRegisters is not in wddm.c';Write-Output 'test-end: source checks exit 1';exit 1}
$end=$wddm.IndexOf('};',$at)
$table=$wddm.Substring($at,$end-$at)
$pos=0
foreach($o in $order){
    $i=$table.IndexOf($o,$pos)
    if($i -lt 0){Write-Output "FAIL source check: g_AdapterWitnessRegisters lacks '$o' after the entry before it (wddm.c)";Write-Output 'test-end: source checks exit 1';exit 1}
    $pos=$i+$o.Length
}
if($CommitBeforeWitness){
    $live='    InterlockedExchange(&Wddm->AdapterResetWindow, 1);'
    if(!$wddm.Contains($live)){throw 'negative control: the window open moved'}
    $wddm=$wddm.Replace($live,'')
    $wddm=$wddm.Replace('    GfxRingsRetired(Device, &rings, &sdmaRingInUse);',$live + "`n" + '    GfxRingsRetired(Device, &rings, &sdmaRingInUse);')
}
if($QueueResetAfterWitness){
    $live='        qresetPlan = WddmAdapterQueueResets(Device, Wddm, nodeCount, &killMicros);'
    if(!$wddm.Contains($live)){throw 'negative control: the queue reset call moved'}
    $wddm=$wddm.Replace($live,'')
    $wddm=$wddm.Replace('    busy = Bc250AdapterBusyReasons(',$live + "`n" + '    busy = Bc250AdapterBusyReasons(')
}
if($ReleaseBeforeBusyCheck){
    $live='    WddmReleasePreemptedPagingLocked(Wddm);'
    if(!$wddm.Contains($live)){throw 'negative control: the paging release moved'}
    $wddm=$wddm.Replace($live,'')
    $wddm=$wddm.Replace('    if (busy == 0 && Wddm->Stopping) busy |= BC250_ADAPTER_BUSY_STOPPING;',$live + "`n" + '    if (busy == 0 && Wddm->Stopping) busy |= BC250_ADAPTER_BUSY_STOPPING;')
}
if($NoResetProfileGuard){
    $live="        Bc250DeviceProfileHasCyanSkillfishMmio(device->Profile) &&`n        WddmAdapterReset(device, wddm)) return STATUS_SUCCESS;"
    if(!$wddm.Contains($live)){throw 'negative control: the ResetFromTimeout profile guard moved'}
    $wddm=$wddm.Replace($live,"        WddmAdapterReset(device, wddm)) return STATUS_SUCCESS;")
}
if($NoResetEngineProfileGuard){
    $live="        Bc250DeviceProfileHasCyanSkillfishMmio(device->Profile) &&`n        Bc250SoftRecoveryWanted(wddm->HangRecoveryMode, pResetEngine->NodeOrdinal))"
    if(!$wddm.Contains($live)){throw 'negative control: the ResetEngine profile guard moved'}
    $wddm=$wddm.Replace($live,"        Bc250SoftRecoveryWanted(wddm->HangRecoveryMode, pResetEngine->NodeOrdinal))")
}
$at=$wddm.IndexOf('static BOOLEAN WddmAdapterReset(')
if($at -lt 0){Write-Output 'FAIL source check: WddmAdapterReset is not in wddm.c';Write-Output 'test-end: source checks exit 1';exit 1}
$end=$wddm.IndexOf("`n}",$at)
$body=$wddm.Substring($at,$end-$at)
$steps=@('Bc250AdapterResetBeginAll(','WddmAdapterKill(Device, Wddm, BC250_WDDM_NODE_3D','qresetPlan = WddmAdapterQueueResets(','GfxRingsRetired(Device, &rings, &sdmaRingInUse);','busy = Bc250AdapterBusyReasons(','Bc250AdapterPagingQueueRelease(rings.PagingRetired, Wddm->PagingHwPending)','if (busy != 0) {','WddmReleasePreemptedPagingLocked(Wddm);','InterlockedExchange(&Wddm->AdapterResetWindow, 1);','return TRUE;')
$pos=0
foreach($s in $steps){
    $i=$body.IndexOf($s,$pos)
    if($i -lt 0){Write-Output "FAIL source check: WddmAdapterReset lacks '$s' after the step before it (wddm.c)";Write-Output 'test-end: source checks exit 1';exit 1}
    $pos=$i+$s.Length
}
$first=$body.IndexOf('return TRUE;')
if($first -ne $body.LastIndexOf('return TRUE;')){Write-Output 'FAIL source check: WddmAdapterReset has more than one success return (wddm.c)';Write-Output 'test-end: source checks exit 1';exit 1}
# 3. Non-GC10.1.3 adapters must fail closed before entering Cyan Skillfish soft recovery, S1 reset, or witness MMIO.
foreach($check in @(
    @{fn='static NTSTATUS Bc250WddmResetFromTimeout('; guard='Bc250DeviceProfileHasCyanSkillfishMmio(device->Profile)'; target='WddmAdapterReset(device, wddm)'},
    @{fn='static NTSTATUS Bc250WddmResetEngine('; guard='Bc250DeviceProfileHasCyanSkillfishMmio(device->Profile)'; target='Bc250SoftRecoveryWanted('},
    @{fn='static void WddmAdapterSample('; guard='Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile)'; target='MmioRead('}
)){
    $fnAt=$wddm.IndexOf($check.fn)
    if($fnAt -lt 0){Write-Output "FAIL source check: $($check.fn) is not in wddm.c";Write-Output 'test-end: source checks exit 1';exit 1}
    $fnBody=$wddm.Substring($fnAt,$wddm.IndexOf("`n}",$fnAt)-$fnAt)
    $gAt=$fnBody.IndexOf($check.guard)
    $tAt=$fnBody.IndexOf($check.target)
    if($gAt -lt 0 -or $tAt -lt 0 -or $gAt -gt $tAt){Write-Output "FAIL source check: $($check.fn) lacks '$($check.guard)' before '$($check.target)' (wddm.c)";Write-Output 'test-end: source checks exit 1';exit 1}
}
Write-Output 'test-end: source checks exit 0'
Copy-Item "$PSScriptRoot\adapter_reset_test.c" (Join-Path $Out 'adapter_reset_test.c') -Force
$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc=Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$sdk=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp\c';$libs=Join-Path $Root 'toolchain\nuget\microsoft.windows.sdk.cpp.x64\c'
# MSVC like run_hang_recovery.ps1: the header is kernel code, built by the KMD's own compiler.
& "$($msvc.FullName)\bin\Hostx64\x64\cl.exe" /nologo /TC /W4 /WX /wd4201 /wd4127 /O2 /MT "/I$Out" "/I$repo\driver\kmd" "/I$repo\driver\shim\include" "/I$repo\third_party\linux-amdgpu" "/I$($msvc.FullName)\include" "/I$sdk\Include\10.0.26100.0\ucrt" "/Fo$Out\" "/Fe$Out\adapter_reset_test.exe" "$Out\adapter_reset_test.c" /link "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$libs\ucrt\x64" "/LIBPATH:$libs\um\x64"
if($LASTEXITCODE -ne 0){throw 'adapter reset host build failed'}
. "$PSScriptRoot\host_native.ps1"
Exit-NativeTest "$Out\adapter_reset_test.exe"
