# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Host test of wddm.c's flip path (BD-170 r7, docs/design/vidpn-flip.md section 7.2): generate_vidpn_flip_test.py
# extracts the actual source into vidpn_flip_test.c, which models L and drives each edge at PASSIVE_LEVEL and at DIRQL.
#
#   pwsh driver\kmd\test\run_vidpn_flip.ps1
#   pwsh driver\kmd\test\run_vidpn_flip.ps1 -Mutation all          (every negative control, each must fail)
#   pwsh driver\kmd\test\run_vidpn_flip.ps1 -Mutation end-in-faulting
#   pwsh driver\kmd\test\run_vidpn_flip.ps1 -Lab [-Mutation all]  (the lab flavour: the witnesses and their controls)
#   pwsh driver\kmd\test\run_vidpn_flip.ps1 -Mutation all -MaxParallel 4
#
# -Mutation changes one rule in a COPY of the extracted source, never the tree, and the test must then fail with a
# FAIL line. A changed rule keeps every static function in use, so that /W4 /WX still compiles it. A mutation whose
# text does not occur exactly once stops the run instead of passing quietly. -Mutation all runs every control and fails
# if any of them passes. The binaries go under -Out; nothing is written to drive C:. -Lab compiles the extracted source
# and the fixture with AMDGPU_WDDM_LAB_FLAVOUR (BD-167's switch), which adds BD-170's witnesses; -Mutation then takes
# the lab controls only.

param(
    [string]$Root = $(if ($env:BC250_ROOT) { $env:BC250_ROOT } else { (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path }),
    [string]$Out = "$Root\scratch\m9\vidpn-flip",
    [string]$Source = '',
    [ValidateSet('', 'all', 'high-takes-section', 'low-sync-ignored', 'even-during-program', 'inherited-even',
                 'refused-stays-immediate', 'writer-not-a-fact',
                 'gate-closed-immediate', 'wu-faults',
                 'vsync-program-clock', 'demoted-program-clock', 'flip-shape-lost',
                 'unproven-success', 'program-fault-success',
                 'refused-keeps-new-record', 'deposit-not-owed', 'resume-not-marked',
                 'end-ignores-otg', 'end-in-faulting', 'end-unlocked-fallback', 'invalidate-over-program',
                 'invalidate-gate-closed', 'flush-keeps-owed', 'owed-not-reported',
                 'end-drops-owed', 'unshown-blank-ignored', 'retire-reported-twice', 'flush-keeps-retire', 'fault-no-dpc', 'fault-no-reset',
                 'fault-no-blank', 'fault-notify-twice', 'node-unbounded', 'destroy-preflight-ignored',
                 'section-result-ignored', 'begin-without-bridge', 'begin-ignores-bridge-failure',
                 'begin-refusal-faults', 'retirement-failure-ignored', 'retirement-ready-too-soon', 'destroy-before-retirement',
                 'resume-unlocked-fallback', 'recovery-without-section', 'recovery-request-dropped',
                 'writer-untouched-after-write', 'writer-untouched-section', 'writer-touched-retry', 'writer-touched-irql', 'writer-fault-status',
                 'exclusive-refused-success', 'writer-refusal-uncounted', 'writer-wait-no-delay', 'writer-wait-qpc-ignored', 'writer-wait-backward-qpc',
                 'unsafe-next-vsync-deposit', 'unsafe-immediate-deposit',
                 'shape-not-a-change', 'null-drops-shape', 'shape-without-allocation',
                 'mpo3-report-off', 'mpo3-report-type', 'mpo3-legacy-kept', 'mpo3-refused-tracked', 'mpo3-not-converted',
                 'mpo3-keep-unlocked', 'mpo3-immediate-lost', 'mpo3-extra-layer-shown', 'mpo3-check-scanout-skipped',
                 'mpo3-check-gate-skipped', 'mpo3-busy-passed', 'scaled-release-enabled', 'scaled-ip-ignored',
                 'scaled-witness-release', 'scaled-desktop-gate-dropped', 'scaled-level20-enabled', 'scaled-level21-stretch',
                 'vsync-drops-owed', 'vsync-notify-no-suppress', 'vsync-ctrl2-no-phase',
                 'mpo3-gpu-clock-zero', 'mpo3-gpu-clock-no-ip',
                 'witness-before-decision', 'witness-changes-answer', 'witness-stale-compared',
                 'witness-lost-uncounted', 'scaled-plane-mask-dropped', 'scaled-lab-zero-override', 'planes-clamp-dropped',
                 'vrr-immediate-fixed', 'vrr-desktop-open', 'vrr-no-tearing-fixed', 'vrr-own-time-uncounted', 'vrr-refused-counted',
                 'mpo3-no-tearing-immediate', 'mpo3-no-tearing-hsync-dropped',
                 'mpo3-scaled-route-off', 'mpo3-scaled-dml-skipped', 'mpo3-scaled-scanout-skipped',
                 'mpo3-scaled-rule-unnamed', 'mpo3-scaled-shape-lost', 'mpo3-scaled-approval-skipped',
                 'mpo3-scaled-selector-skipped', 'mpo3-scaled-presentid-lost',
                 'mpo3-imm-cap-ignored', 'mpo3-imm-guard-dropped', 'mpo3-imm-restore-dropped',
                 'mpo3-imm-dcnfmt-dropped', 'mpo3-imm-hsync-dropped',
                 'mpo3-describe-scannable-dropped', 'flip-scannable-dropped',
                 'mpo-caps-render-only-guard', 'mpo3-flip-render-only-guard', 'vsync-ctrl-render-only-guard',
                 'mpo-caps-source-zero-only', 'mpo-caps-stretch-secondary',
                 'mpo-post-caps-source-zero-only', 'mpo3-postcomp-source-zero-only',
                 'mpo3-hdr10-secondary-allow', 'mpo3-hdrmeta-secondary-leak',
                 'mpo2-check-unmapped-secondary', 'mpo2-check-scaled-secondary', 'mpo2-set-scaled-secondary',
                 'group-colour-swapped', 'group-umd-nv12', 'group-flags-ignored', 'group-rgb-colour-ignored',
                 'group-post-ignored', 'group-source-ignored',
                 'source-notify-wrong-slot', 'source-destroy-only-zero', 'source-destroy-scan-only-zero',
                 'source-destroy-ignores-pending-record',
                 'source-wu-ignores-id', 'source-mpo3-id-dropped', 'source-late-vsync-same-addr',
                 'otg-skip-notify-route-check', 'otg-skip-hw-active-check', 'otg-only-zero-dpc',
                 'otg-skip-dpc-epoch-check', 'otg-no-clear-pending-ack',
                 'otg-sw-timer-blocked-by-hw-active', 'otg-detach-wddm-leaks-vsync',
                 'clone-retire-on-first-otg', 'clone-stopped-blocks-retire',
                 'clone-stopped-emits-vsync', 'clone-sw-timer-emits-stopped',
                 'clone-vsync-off-leaks-held', 'clone-mpo3-retires-early',
                 'clone-no-previous-fallback', 'clone-owed-return-keeps-previous', 'clone-stale-prev-same-addr',
                 'clone-retire-keeps-latches', 'clone-heldback-retires-owed',
                 'clone-set-running-keeps-latches', 'clone-set-running-no-epoch',
                 'clone-pending-ignores-otg', 'clone-scanout-ignores-otg', 'clone-blank-ignores-otg',
                 'otg-invalidate-unlocked-fallback', 'otg-invalidate-no-pending-marker',
                 'otg-invalidate-missing-sync-fallback', 'otg-dpc-ignores-pending-invalidation',
                 'otg-notify-ignores-pending-invalidation', 'otg-sw-timer-ignores-pending-invalidation',
                 'otg-isr-ignores-pending-invalidation', 'otg-flush-unlocked-fallback',
                 'otg-flush-skips-invalidate',
                 'otg-clone-latched-ignores-pending-invalidation',
                 'per-source-flush-clears-all',
                 'detach-retires-clone-source',
                 'writer-skip-admission-gate',
                 'writer-skip-stale-epoch-end',
                 'otg-bind-skips-last-target', 'otg-bind-swallows-sync-failure', 'stopped-route-drops-record',
                 'stopped-route-overwrites-plane-record', 'destroy-waits-for-stopped-latch',
                 'destroy-clears-live-record', 'destroy-ends-a-debt-without-a-report',
                 'detach-keeps-pending-record', 'promote-ignores-pending-address',
                 'writer-end-skips-promote', 'restore-promote-needs-success',
                 'pending-destroy-keeps-desired-owed', 'writer-end-failure-skips-promote',
                 'destroy-keeps-repeated-pending', 'destroy-drops-newer-pending', 'destroy-without-transition-barrier',
                 'pipe1-other-mode-stays-dark', 'pipe1-other-mode-drops-shared-primary',
                 'destroy-skip-section-failure',
                 'tdr-skip-otg-invalidate',
                 'tdr-skip-epoch-advance',
                 'tdr-lift-while-uncertain',
                 'tdr-timeout-skips-epoch',
                 'writer-stale-ignores-epoch-pending',
                 'tdr-release-flushes-in-d3',
                 'writer-end-clears-restore-while-uncertain')][string]$Mutation = '',
    [switch]$Lab,
    [ValidateRange(0, 32)][int]$MaxParallel = 0
)

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
if (-not $Source) { $Source = "$repo\driver\kmd\wddm.c" }

# Each control: the exact text of one rule in the extracted source (LF line ends), what replaces it, and the rule it
# breaks.
$mutations = [ordered]@{
    'high-takes-section' = @{ find = 'if (high)'; with = 'if (high && !high)'
        why = 'the DIRQL entry asks for a section inside L' }
    'low-sync-ignored' = @{ find = 'if (!NT_SUCCESS(section)) { InterlockedIncrement(&wddm->LowSyncFailed); return section; }'
        with = 'if (!NT_SUCCESS(section)) { InterlockedIncrement(&wddm->LowSyncFailed); }'
        why = 'a low call whose section ran nothing is answered as if it ran' }
    'even-during-program' = @{ find = "never cross it.`n    InterlockedExchange(&source->PrimarySequence, (LONG)(generation + 1u));"
        with = 'never cross it.'
        why = 'the generation stays even while the plane is written' }
    'inherited-even' = @{ find = "between the two exchanges.`n    InterlockedExchange(&source->PrimarySequence, (LONG)(Generation + 1u));"
        with = 'between the two exchanges.'
        why = 'the generation stays even while the primary of a kept mode is published' }
    'refused-stays-immediate' = @{ find = "else`n        flip->EffectiveImmediate = FALSE;"
        with = "else`n        (void)flip;"
        why = 'a refused flip reports the type that the request asked for' }
    'writer-not-a-fact' = @{ find = 'facts.WriterActive = source->WriterActive ? 1u : 0u;'
        with = 'facts.WriterActive = source->WriterActive && !source->WriterActive ? 1u : 0u;'
        why = 'a request during a writer is programmed under it' }
    'gate-closed-immediate' = @{ find = 'facts.Immediate = immediate && device->VidPnFlipEnabled ? 1u : 0u;'
        with = 'facts.Immediate = immediate ? 1u : 0u;'
        why = 'with the flip gate closed an immediate request reads the plane and can be U' }
    'wu-faults' = @{ find = "    case BC250_FLIP_EDGE_DEPOSIT_UNPROVEN:`n"
        with = "    case BC250_FLIP_EDGE_DEPOSIT_UNPROVEN:`n        if (edge == BC250_FLIP_EDGE_DEPOSIT_UNPROVEN) { WddmFlipFault(device, wddm, BC250_FLIP_FAULT_UNPROVEN, WddmFlipNode(args)); flip->Result = STATUS_DEVICE_HARDWARE_ERROR; return TRUE; }`n"
        why = 'a writer conflict (W-u) enters E5 as a hardware fault' }
    'unproven-success' = @{ find = 'if (Result == BC250_FLIP_RESULT_UNPROVEN)'
        with = 'if (Result == BC250_FLIP_RESULT_UNPROVEN && !immediate)'
        why = 'an immediate request without P'' is answered success' }
    'program-fault-success' = @{ find = 'if (result == BC250_FLIP_RESULT_FAULT_PROGRAM)'
        with = 'if (result == BC250_FLIP_RESULT_FAULT_PROGRAM && !wrote)'
        why = 'a failed write sequence is published as a programmed flip' }
    'refused-keeps-new-record' = @{ find = 'InterlockedCompareExchange64(&source->ScanoutObject, previous, record);'
        with = '(void)previous;'
        why = 'a refusal leaves the teardown record on a buffer the plane never had' }
    'deposit-not-owed' = @{ find = 'source->WriterDeposit = TRUE;'; with = ''
        why = 'a software-only deposit is lost when End invalidates the old Desired' }
    'resume-not-marked' = @{ find = 'if (NT_SUCCESS(w->Status)) source->WriterResumed = TRUE;'; with = ''
        why = 'a DRAINED readback counts after the writer resumed the plane' }
    'end-ignores-otg' = @{ find = 'DcnOtgRunning(device))'; with = 'DcnOtgRunning(device) | 1)'
        why = 'End restores an owed Desired with the OTG stopped, where no report follows' }
    'end-in-faulting' = @{ find = '(owes || restore) && device->VidPnFlipEnabled && wddm->Faulting == 0'
        with = '(owes || restore) && device->VidPnFlipEnabled'
        why = 'End programs the plane in FAULTING' }
    'end-unlocked-fallback' = @{ find = "status = WddmSection(Device, WddmWriterEndLocked, &w);`n    if (!NT_SUCCESS(status)) {"
        with = "status = WddmSection(Device, WddmWriterEndLocked, &w);`n    if (!NT_SUCCESS(status)) {`n        (void)WddmWriterEndLocked(&w);"
        why = 'a refused End performs its protected operation outside L' }
    'invalidate-over-program' = @{ find = 'if (w->Invalidate && !programmed && '
        with = 'if (w->Invalidate && (programmed || !programmed) && '
        why = 'End invalidates the Desired it has just programmed' }
    'invalidate-gate-closed' = @{ find = '!(owes && !device->VidPnFlipEnabled)'
        with = '!(owes && !device->VidPnFlipEnabled && !owes)'
        why = 'End invalidates a Desired owed to the software timer' }
    'flush-keeps-owed' = @{ find = 'w->Wddm->Source[s].DesiredOwed = FALSE;'; with = ''
        why = 'the D3 flush leaves a success owed, and the D3 writers program it' }
    'owed-not-reported' = @{ find = "            source->DesiredOwed = FALSE;`n            InterlockedIncrement(&wddm->OwedReported);"
        with = "            source->DesiredOwed = FALSE;`n            InterlockedIncrement(&wddm->OwedReported); source->DesiredOwed = TRUE;"
        why = 'the report that carries Desired does not complete the owed success' }
    # The pending destroy makes the same move, so the anchor carries End's own counter.
    'end-drops-owed' = @{
        find = "            InterlockedIncrement(&wddm->OwedInvalidated);`n            WddmFlipDebtRetireLocked(source);"
        with = "            InterlockedIncrement(&wddm->OwedInvalidated);`n            source->DesiredOwed = FALSE;"
        why = 'End drops the owed flip that it could not program, and no report ever carries it (BD-407)' }
    'unshown-blank-ignored' = @{ find = '             (DcnPlaneBlankedForOtg(Device, OtgIndex) == 1 || Source->PrimaryNeedsRestore))'
        with = '             (DcnPlaneBlankedForOtg(Device, OtgIndex) == 2 || Source->PrimaryNeedsRestore))'
        why = 'an owed flip on a blanked plane waits for a latch that never comes (BD-407)' }
    'retire-reported-twice' = @{ find = "            source->RetireOwed = FALSE;`n            InterlockedIncrement(&wddm->OwedReported);"
        with = '            InterlockedIncrement(&wddm->OwedReported);'
        why = 'the software report does not clear the debt, so every vblank reports the retired address again (BD-407)' }
    'flush-keeps-retire' = @{ find = '        w->Wddm->Source[s].RetireOwed = FALSE;'; with = ''
        why = 'the D3 flush leaves the unprogrammed debt, and a later vblank reports a flip the OS flushed (BD-407)' }
    'fault-no-dpc' = @{ find = "InterlockedExchange(&Wddm->FaultNotify, 1);`n    if (Device->Dxgk.DxgkCbQueueDpc != NULL) Device->Dxgk.DxgkCbQueueDpc(Device->Dxgk.DeviceHandle);"
        with = "InterlockedExchange(&Wddm->FaultNotify, 1);`n    if (Device->Dxgk.DxgkCbQueueDpc != NULL) (void)Device->Dxgk.DeviceHandle;"
        why = 'E5 asks for no DPC, so the OS is never told' }
    'fault-no-reset' = @{ find = 'DXGK_PAGE_FAULT_FENCE_INVALID | DXGK_PAGE_FAULT_ADAPTER_RESET_REQUIRED'
        with = 'DXGK_PAGE_FAULT_FENCE_INVALID'
        why = 'E5 does not ask for the adapter reset' }
    'fault-no-blank' = @{ find = 'Wddm->FaultBlank = DcnFaultBlank(Device);'
        with = 'Wddm->FaultBlank = Device == NULL ? DcnFaultBlank(Device) : 0;'
        why = 'E5 leaves the plane fetching' }
    'fault-notify-twice' = @{ find = 'if (InterlockedExchange(&wddm->FaultNotify, 0) == 0) return;'
        with = 'if (wddm == NULL) return;'
        why = 'every DPC repeats the fault notification' }
    'node-unbounded' = @{ find = 'context != NULL && context->NodeOrdinal < BC250_WDDM_NODE_COUNT_MAX ?'
        with = 'context != NULL ?'
        why = 'E5 names a node the adapter does not have' }
    'destroy-preflight-ignored' = @{ find = 'if (!NT_SUCCESS(retired)) return retired;'; with = '(void)retired;'
        why = 'destroy frees allocations although their retirement failed' }
    'section-result-ignored' = @{ find = 'return NT_SUCCESS(status) && !returned ? STATUS_UNSUCCESSFUL : status;'
        with = 'return status;'
        why = 'a callback that ran nothing grants its protected operation' }
    'begin-without-bridge' = @{ find = 'w->Status = w->Device->VidPnFlipEnabled ?'
        with = 'w->Status = w->Device->VidPnFlipEnabled && !w->Device->VidPnFlipEnabled ?'
        why = 'Begin authorizes a long writer without retiring the old application buffer' }
    'begin-ignores-bridge-failure' = @{ find = "if (!NT_SUCCESS(w->Status)) {`n        if (w->Wrote)"
        with = "if (!NT_SUCCESS(w->Status) && NT_SUCCESS(w->Status)) {`n        if (w->Wrote)"
        why = 'Begin grants a writer after the bridge refused or failed its proof' }
    'begin-refusal-faults' = @{ find = 'if (W->Claimed) WddmWriterSectionFailure(Device, wddm, status);'
        with = 'if (!W->Claimed || W->Claimed) WddmWriterSectionFailure(Device, wddm, status);'
        why = 'a refused Begin before any write enters E5 on the next DPC' }
    'retirement-failure-ignored' = @{ find = 'else if (!NT_SUCCESS(w->Status)) {'
        with = 'else if (!NT_SUCCESS(w->Status) && NT_SUCCESS(w->Status)) {'
        why = 'an unretired old application surface is made available to a long writer' }
    'retirement-ready-too-soon' = @{ find = "source->WriterActive = TRUE;`n    source->WriterReady = FALSE;"
        with = "source->WriterActive = TRUE;`n    source->WriterReady = TRUE;"
        why = 'the long operation is authorized before bridge programming and retirement' }
    'destroy-before-retirement' = @{ find = 'if (!source->WriterReady || wddm->Faulting) { d->Refused = TRUE; return TRUE; }'
        with = 'if (wddm->Faulting) { d->Refused = TRUE; return TRUE; }'
        why = 'a concurrent destroy frees the application surface before retirement' }
    'resume-unlocked-fallback' = @{ find = "status = WddmSection(Device, WddmWriterResumeLocked, &w);`n    if (!NT_SUCCESS(status)) {"
        with = "status = WddmSection(Device, WddmWriterResumeLocked, &w);`n    if (!NT_SUCCESS(status)) {`n        (void)WddmWriterResumeLocked(&w);"
        why = 'a refused Resume changes writer state outside L' }
    'recovery-without-section' = @{ find = '(void)WddmSection(Device, WddmWriterRecoveryLocked, Device);'
        with = '(void)WddmWriterRecoveryLocked(Device);'
        why = 'the DPC enters FAULTING and writes the plane without acquiring L' }
    'recovery-request-dropped' = @{ find = 'InterlockedExchange(&Wddm->WriterRecovery, 1);'
        with = 'InterlockedExchange(&Wddm->WriterRecovery, 0);'
        why = 'a refused writer section never reaches recovery at the next acquired section' }
    'exclusive-refused-success' = @{ find = "&wddm->ExclusiveRefused : &wddm->ExclusiveFailed);`n    return Status;"
        with = "&wddm->ExclusiveRefused : &wddm->ExclusiveFailed);`n    return Flip->Args->Flags.IndependentFlipExclusive && Flip->EffectiveImmediate ? STATUS_SUCCESS : Status;"
        why = 'an immediate refusal acknowledges a surface that the writer never accepted' }
    'writer-refusal-uncounted' = @{ find = "    if (W->Answer == BC250_WRITER_BEGIN_REFUSED) {`n        WddmWriterRefused(wddm, W, BC250_WRITER_REFUSED_BRIDGE, W->Status);"
        with = "    if (W->Answer == BC250_WRITER_BEGIN_REFUSED) {`n        (void)BC250_WRITER_REFUSED_BRIDGE;"
        why = 'a refused bridge admission (BD-195) leaves no count and no line, only the caller''s BUSY' }
    'writer-wait-no-delay' = @{ find = '        if (delayTries >= BC250_WDDM_EXCLUSIVE_DELAY_TRIES) break;'
        with = '        if (delayTries == 0 || delayTries >= BC250_WDDM_EXCLUSIVE_DELAY_TRIES) break;'
        why = 'BD-575: Begin gives up after the fast spin without waiting for a contending writer to retire' }
    'writer-wait-qpc-ignored' = @{ find = '            if (elapsedUs < 0 || elapsedUs >= (LONGLONG)BC250_WDDM_EXCLUSIVE_WAIT_US) break;'
        with = '            if (elapsedUs < 0) break;'
        why = 'BD-575: Begin ignores the 100 ms QPC wall-clock bound under coarse scheduler ticks' }
    'writer-wait-backward-qpc' = @{ find = '            if (elapsedUs < 0 || elapsedUs >= (LONGLONG)BC250_WDDM_EXCLUSIVE_WAIT_US) break;'
        with = '            if (elapsedUs >= (LONGLONG)BC250_WDDM_EXCLUSIVE_WAIT_US) break;'
        why = 'BD-575: Begin ignores a backward QPC jump instead of terminating cleanly' }
    'unsafe-next-vsync-deposit' = @{ find = "if (Flip->Device->VidPnFlipEnabled) {`n        InterlockedIncrement(&wddm->WriterBusy);"
        with = "if (Flip->Device->VidPnFlipEnabled && Flip->EffectiveImmediate) {`n        InterlockedIncrement(&wddm->WriterBusy);"
        why = 'a next-VSync request is accepted although the active writer can miss its target retrace' }
    'unsafe-immediate-deposit' = @{ find = "if (Flip->Device->VidPnFlipEnabled) {`n        InterlockedIncrement(&wddm->WriterBusy);"
        with = "if (Flip->Device->VidPnFlipEnabled && !Flip->EffectiveImmediate) {`n        InterlockedIncrement(&wddm->WriterBusy);"
        why = 'an immediate request is accepted without programming its requested surface in the call' }
    # The call stays and its answer is dropped: without a call the host mock is an unused function, and clang -Werror
    # refuses the build instead of running the mutant.
    # The blank-pending conjunct of 2026-12-21 put this one on a line of its own, so the text does not carry the
    # disjunction operator of the line before it any more.
    'shape-not-a-change' = @{ find = '!DcnPlaneShapeIs(device, Surface->Shape);'; with = '(DcnPlaneShapeIs(device, Surface->Shape), FALSE);'
        why = 'a flip to the same address in another pipe shape (BD-223) writes nothing' }
    # The OTG0-only conjunct of the dual-display work put the kept shape on a line of its own.
    'null-drops-shape' = @{ find = "DcnPlaneShapeCurrent(device, &Surface->Kept))`n        shape = &Surface->Kept;"
        with = "DcnPlaneShapeCurrent(device, &Surface->Kept))`n        shape = NULL;"
        why = 'a flip with no allocation drops the shape of the plane and reads past its smaller surface' }
    'shape-without-allocation' = @{ find = 'if (flip->Shape && (args->hAllocation == NULL || !device->VidPnFlipEnabled)) status = STATUS_NOT_SUPPORTED;'
        with = ''
        why = 'a shape is programmed with no allocation to hold it to' }
    # BD-307: plane 0 of the MPO3 DDIs.
    'mpo3-report-off' = @{ find = 'if (!WddmMpo3Notify(notify->Device, source, &notify->Data)) WddmNotifyCall(notify->Device, &notify->Data);'
        with = 'if (((void)WddmMpo3Notify, 1)) WddmNotifyCall(notify->Device, &notify->Data);'
        why = 'an MPO3 flip is reported by its address, which does not retire it' }
    'mpo3-report-type' = @{ find = 'mpo.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2;'
        with = 'mpo.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC;'
        why = 'the PresentId report goes out under the CRTC_VSYNC type' }
    'mpo3-legacy-kept' = @{ find = '            Bc250Mpo3Legacy(&flip->Source->Mpo3);'; with = '            (void)0;'
        why = 'a legacy flip leaves the MPO3 report on' }
    'mpo3-refused-tracked' = @{ find = '    if (NT_SUCCESS(flip->Result))'; with = '    if (((void)flip->Result, 1))'
        why = 'the PresentId of a flip the transaction refused is reported' }
    'mpo3-not-converted' = @{ find = 'p->OutputFlags.FlipConvertedToImmediate = 1;'
        with = 'p->OutputFlags.FlipConvertedToImmediate = 0;'
        why = 'a next-VSync disable completes on return without saying so' }
    'mpo3-keep-unlocked' = @{ find = '    section = WddmSection(Device, WddmMpo3KeepLocked, &keep);'
        with = '    section = ((void)Device, (void)WddmMpo3KeepLocked(&keep), STATUS_SUCCESS);'
        why = 'the tracker is written outside L at low IRQL' }
    'mpo3-immediate-lost' = @{ find = '    flip.Flags.FlipImmediate = plane->InputFlags.FlipImmediate && !plane->InputFlags.FlipImmediateNoTearing ? 1 : 0;'
        with = '    flip.Flags.FlipImmediate = 0;'
        why = 'an immediate MPO3 flip is programmed for the next VSync' }
    'mpo3-busy-passed' = @{ find = '    if (status == STATUS_DEVICE_BUSY) { InterlockedIncrement(&wddm->Mpo3Retries); status = STATUS_RETRY; }'
        with = '    if (((void)0, 0)) { InterlockedIncrement(&wddm->Mpo3Retries); status = STATUS_RETRY; }'
        why = 'an MPO3 flip refused during a writer returns STATUS_DEVICE_BUSY, outside the return set of the DDI' }
    'mpo3-extra-layer-shown' = @{ find = '        if (p->InputFlags.Enabled) { InterlockedIncrement(&wddm->Mpo3Refused); return STATUS_INVALID_PARAMETER; }'
        with = ''
        why = 'an enabled plane of another layer is answered as shown' }
    'mpo3-check-scanout-skipped' = @{ find = 'if (scanout != BC250_SCANOUT_ADMIT_OK) verdict = BC250_MPO3_SCANOUT;'
        with = 'if (((void)scanout, 0)) verdict = BC250_MPO3_SCANOUT;'
        why = 'Check approves an allocation the scan-out rule refuses' }
    'mpo3-check-gate-skipped' = @{ find = 'if (verdict == BC250_MPO3_OK && !device->VidPnFlipEnabled) verdict = BC250_MPO3_GATE;'
        with = 'if (((void)device, 0)) verdict = BC250_MPO3_GATE;'
        why = 'Check approves a plane with the flip gate closed' }
    'scaled-release-enabled' = @{ find = "        UNREFERENCED_PARAMETER(Raw);`n        UNREFERENCED_PARAMETER(RawSet);`n        return WddmScaledPlaneReleaseDefault(Level);"
        with = '        UNREFERENCED_PARAMETER(RawSet); UNREFERENCED_PARAMETER(Level); return Raw;'
        why = 'the release start admits a hostile raw selector instead of the level-gated release default' }
    'scaled-ip-ignored' = @{ find = '    if (IpState == BC250_DCN_SCALED_PLANE0_PROVEN) {'
        with = '    if (IpState != BC250_DCN_SCALED_PLANE0_WITNESS) {'
        why = 'scaled plane 0 turns on without display IP table proof' }
    'scaled-level20-enabled' = @{ find = '    if (Level >= BC250_WDDM_MPO3_DDI_LEVEL) {'
        with = '    if (Level >= 0x2000ul) {'
        why = 'release enables scaled MPO3 at WDDM 2.0 where MPO DDIs are NULL' }
    'scaled-level21-stretch' = @{ find = '        if (Level >= BC250_WDDM_MPO_CAPS_DDI_LEVEL)'
        with = '        if (Level >= BC250_WDDM_MPO3_DDI_LEVEL)'
        why = 'release emits STRETCH_CAPS at WDDM 2.1 before GetMultiPlaneOverlayCaps is live' }
    'vsync-drops-owed' = @{ find = '    if (!InterlockedCompareExchange(&wddm->VSyncEnabled, 0, 0) && !WddmHasOwedFlip(source)) return;'
        with = '    if (!InterlockedCompareExchange(&wddm->VSyncEnabled, 0, 0)) return;'
        why = 'WddmDcnVsync drops an owed next-VSync flip when VSyncEnabled is 0 (BD-439)' }
    'vsync-notify-no-suppress' = @{ find = "            if (!WddmHasOwedFlip(source))`n            {`n                notify->Suppressed = TRUE;`n                return TRUE;`n            }"
        with = '            if (!WddmHasOwedFlip(source)) (void)notify;'
        why = 'WddmNotifyRoutine emits a spurious CRTC_VSYNC interrupt when VSyncEnabled is 0 and no flip is owed' }
    'vsync-ctrl2-no-phase' = @{ find = "        case DXGK_VSYNC_DISABLE_KEEP_PHASE:`n        case DXGK_VSYNC_DISABLE_NO_PHASE:"
        with = '        case DXGK_VSYNC_DISABLE_KEEP_PHASE:'
        why = 'ControlInterrupt2 rejects DXGK_VSYNC_DISABLE_NO_PHASE instead of disabling notifications' }
    'mpo3-gpu-clock-zero' = @{ find = "    WddmReadGpuClockDirql(Device, &mpo.CrtcVsyncWithMultiPlaneOverlay2.GpuFrequency,`n                          &mpo.CrtcVsyncWithMultiPlaneOverlay2.GpuClockCounter);"
        with = '    (void)WddmReadGpuClockDirql;'
        why = 'WddmMpo3Notify leaves GpuFrequency and GpuClockCounter zero (BD-412)' }
    'source-notify-wrong-slot' = @{ find = '    BC250_SOURCE_SCANOUT* source = notify->Source;'
        with = '    BC250_SOURCE_SCANOUT* source = notify->Source != NULL && wddm != NULL ? &wddm->Source[0] : NULL;'
        why = 'VSync notification clears owed state on source 0 instead of the reported source' }
    'source-destroy-only-zero' = @{ find = "    ULONG s, count = WddmActiveSources(Wddm);`n    BOOLEAN anyTaken = FALSE;"
        with = "    ULONG s, count = WddmActiveSources(Wddm) > 0u ? 1u : 0u;`n    BOOLEAN anyTaken = FALSE;"
        why = 'WddmDestroyRestore retires only source 0 and leaves source 1 scanning freed memory' }
    'source-destroy-scan-only-zero' = @{ find = "    ULONG s, count = WddmActiveSources(Wddm);`n    for (s = 0; s < count; s++) {`n        if (InterlockedCompareExchange64((volatile LONG64*)&Wddm->Source[s].ScanoutObject"
        with = "    ULONG s, count = WddmActiveSources(Wddm) > 0u ? 1u : 0u;`n    for (s = 0; s < count; s++) {`n        if (InterlockedCompareExchange64((volatile LONG64*)&Wddm->Source[s].ScanoutObject"
        why = 'WddmAllocationScanned checks only source 0 and misses an allocation scanned by source 1' }
    'source-destroy-ignores-pending-record' = @{
        find = "        if (InterlockedCompareExchange64((volatile LONG64*)&Wddm->Source[s].PendingScanoutObject, 0, 0) ==`n            (LONG64)Serial)`n            return TRUE;"
        with = "        if (0)`n            return TRUE;"
        why = 'WddmAllocationScanned misses the surface a deferred restore is about to program' }
    'source-wu-ignores-id' = @{ find = 'if (r->Record == 0 || r->End != BC250_WU_OPEN || r->SourceId != sourceId || r->Generation != Generation) continue;'
        with = 'if (r->Record == 0 || r->End != BC250_WU_OPEN || ((void)sourceId, 0) || r->Generation != Generation) continue;'
        why = 'WddmWuClose matches equal generations across different sources' }
    'source-mpo3-id-dropped' = @{ find = "    RtlZeroMemory(&flip, sizeof(flip));`n    flip.VidPnSourceId = pSet->VidPnSourceId;`n    flip.hAllocation = data->hAllocation;"
        with = "    RtlZeroMemory(&flip, sizeof(flip));`n    flip.VidPnSourceId = 0;`n    flip.hAllocation = data->hAllocation;"
        why = 'MPO3 flip drops VidPnSourceId and always flips source 0' }
    'source-late-vsync-same-addr' = @{ find = 'if (notify->CheckSequence && (ULONG)source->PrimarySequence != notify->Sequence &&'
        with = 'if (((void)notify->CheckSequence, 0) && (ULONG)source->PrimarySequence != notify->Sequence &&'
        why = 'a late VSync sampled before detach retires a newly flipped surface at the same address' }
    'otg-skip-notify-route-check' = @{ find = 'notify->Otg->RouteGen != notify->RouteGen ||'
        with = '0 ||'
        why = 'WddmNotifyRoutine ignores OTG RouteGen change after DPC sample with unchanged SourceId and PrimarySequence' }
    'otg-skip-hw-active-check' = @{ find = '(notify->CheckHardwareActive && !WddmOtgHardwareActive(notify->Device))'
        with = '0'
        why = 'WddmNotifyRoutine ignores Phoenix Admitted/HwAccessLost inside L on a hardware ACK' }
    'otg-sw-timer-blocked-by-hw-active' = @{ find = '(notify->CheckHardwareActive && !WddmOtgHardwareActive(notify->Device))'
        with = '!WddmOtgHardwareActive(notify->Device)'
        why = 'WddmNotifyRoutine blocks Phoenix inherited-GOP software timer VSync when hardware flips are not admitted' }
    'otg-only-zero-dpc' = @{ find = "    if (active == 0u) return;`n    for (k = 0u; k < BC250_OTG_COUNT; k++)"
        with = "    if (active == 0u) return;`n    for (k = 0u; k < 1u; k++)"
        why = 'WddmDcnVsync consumes only OTG 0 and drops simultaneous OTG 1 VSync' }
    'otg-no-clear-pending-ack' = @{ find = 'ackGen = InterlockedExchange(&Device->Otg[k].PendingAckGen, 0);'
        with = 'ackGen = InterlockedCompareExchange(&Device->Otg[k].PendingAckGen, 0, 0);'
        why = 'WddmDcnVsync reads PendingAckGen without atomically clearing it, causing double delivery' }
    'otg-skip-dpc-epoch-check' = @{ find = 'if (!Bc250OtgIsRunning(otg) || Bc250OtgInvalidationPending(otg) || ReadAcquire(&otg->RouteGen) != AckGen || !WddmOtgHardwareActive(Device))'
        with = 'if (!Bc250OtgIsRunning(otg) || ((void)AckGen, 0))'
        why = 'WddmDcnVsyncOtg skips the pre-sample OTG epoch check and leaks stale ACKs' }
    'otg-detach-wddm-leaks-vsync' = @{ find = "    if (wddm == NULL && (notify->Otg != NULL || (notify->Flags & BC250_WDDM_NOTIFY_STOPPED_ROUTE) != 0u))`n    {`n        notify->Suppressed = TRUE;`n        return TRUE;`n    }"
        with = '    (void)0;'
        why = 'WddmNotifyRoutine emits a stale OTG VSync after WddmStop detaches Device->Wddm' }
    'clone-retire-on-first-otg' = @{ find = 'if (Bc250OtgAllRunningLatched(notify->Device->Otg, notify->Otg->SourceId, seq)) return FALSE;'
        with = 'if (Bc250OtgAllRunningLatched(notify->Device->Otg, notify->Otg->SourceId, seq) || 1) return FALSE;'
        why = 'WddmNotifyCloneGateLocked retires a cloned flip when only the first OTG latches' }
    'clone-stopped-blocks-retire' = @{ find = 'if (!Bc250OtgIsRunning(&Otgs[k]) || Otgs[k].SourceId != SourceId) continue;'
        with = 'if (!Bc250OtgIsBound(&Otgs[k]) || Otgs[k].SourceId != SourceId) continue;'
        why = 'Bc250OtgAllRunningLatched waits for a STOPPED OTG and hangs clone completion' }
    'clone-stopped-emits-vsync' = @{ find = 'return (!Bc250OtgIsRunning(notify->Otg) ||'
        with = 'return (!Bc250OtgIsBound(notify->Otg) ||'
        why = 'WddmNotifyOtgStaleLocked delivers VSync for a STOPPED OTG' }
    'clone-sw-timer-emits-stopped' = @{ find = 'if (!Bc250OtgIsRunning(otg)) continue;'
        with = 'if (!Bc250OtgIsBound(otg)) continue;'
        why = 'WddmVSyncDpcTick emits software timer VSync for a STOPPED OTG' }
    'clone-vsync-off-leaks-held' = @{ find = 'if (!VsyncEnabled) return TRUE;'
        with = 'if (!VsyncEnabled && 0) return TRUE;'
        why = 'WddmNotifyCloneGateLocked emits a non-retiring old-buffer interrupt while VSyncEnabled is 0' }
    'clone-mpo3-retires-early' = @{ find = '(source->Mpo3.PendingValid != 0u ? source->Mpo3.PendingAddress : addr) ^ 1LL;'
        with = '(source->Mpo3.PendingValid != 0u ? source->Mpo3.PendingAddress : addr);'
        why = 'WddmNotifyCloneGateLocked retires a cloned MPO3 PresentId on the first OTG latch' }
    'clone-no-previous-fallback' = @{ find = 'if (source->PreviousPrimaryAddress.QuadPart != 0 &&'
        with = 'if (0 && source->PreviousPrimaryAddress.QuadPart != 0 &&'
        why = 'WddmNotifyCloneGateLocked suppresses partial clone VSync instead of reporting PreviousPrimaryAddress' }
    'clone-stale-prev-same-addr' = @{ find = 'else if (!owed) Source->PreviousPrimaryAddress.QuadPart = (prev != 0 && prev != next) ? prev : 0;'
        with = 'else if (!owed) { if (prev != 0 && prev != next) Source->PreviousPrimaryAddress.QuadPart = prev; }'
        why = 'WddmFlipPublish keeps stale PreviousPrimaryAddress across a same-address flip' }
    'clone-owed-return-keeps-previous' = @{ find = 'if (Immediate || (owed && Source->PreviousPrimaryAddress.QuadPart == next))'
        with = 'if (Immediate)'
        why = 'WddmFlipPublish keeps the previous address when an owed flip goes back to that address' }
    'clone-retire-keeps-latches' = @{ find = 'if (retired && notify->Otg != NULL) Bc250OtgClearSourceLatches(notify->Device->Otg, notify->Otg->SourceId);'
        with = '(void)0;'
        why = 'WddmNotifyRetireOwedLocked leaves LatchedGenToken set after flip retirement' }
    'clone-heldback-retires-owed' = @{ find = 'if (wddm != NULL && source != NULL && !HeldBack)'
        with = 'if (wddm != NULL && source != NULL && ((void)HeldBack, 1))'
        why = 'WddmNotifyRetireOwedLocked retires owed/software debt on a held-back clone VSync' }
    'clone-set-running-keeps-latches' = @{ find = "    otg->SoftwareLastQpc.QuadPart = 0;`n    Bc250OtgClearSourceLatches(Otgs, otg->SourceId);"
        with = '    otg->SoftwareLastQpc.QuadPart = 0;'
        why = 'Bc250OtgSetRunning leaves stale LatchedGenToken on clone membership change' }
    'clone-set-running-no-epoch' = @{ find = "    otg->State = nextState;`n    nextGen = Bc250OtgNextGen(InterlockedCompareExchange(&otg->RouteGen, 0, 0));"
        with = "    otg->State = nextState;`n    nextGen = InterlockedCompareExchange(&otg->RouteGen, 0, 0);"
        why = 'Bc250OtgSetRunning does not advance RouteGen when stopping or resuming an OTG' }
    'clone-pending-ignores-otg' = @{ find = 'DcnFlipPendingForOtg(Device, OtgIndex, (ULONGLONG)address)'
        with = 'DcnFlipPendingForOtg(Device, 0u, (ULONGLONG)address)'
        why = 'WddmReadCompletedPrimary ignores OtgIndex and proves slow OTG completion from OTG 0' }
    'clone-scanout-ignores-otg' = @{ find = 'DcnReadScanoutAddressForOtg(Device, OtgIndex, &scanned)'
        with = 'DcnReadScanoutAddressForOtg(Device, 0u, &scanned)'
        why = 'WddmDcnVsyncOtg deferred scanout fallback ignores OtgIndex and reads OTG 0' }
    'clone-blank-ignores-otg' = @{ find = 'DcnPlaneBlankedForOtg(Device, OtgIndex) == 1'
        with = 'DcnPlaneBlankedForOtg(Device, 0u) == 1'
        why = 'WddmOwedUnshown ignores OtgIndex and applies OTG 0 blank state to another OTG' }
    'otg-invalidate-unlocked-fallback' = @{ find = "    req.Device = Device;`n    req.OtgIndex = OtgIndex;`n    return (NT_SUCCESS(Device->Dxgk.DxgkCbSynchronizeExecution(Device->Dxgk.DeviceHandle,`n                                                              WddmOtgInvalidateEpochLocked, &req, 0, &returned)) &&`n            returned) ? TRUE : FALSE;"
        with = "    req.Device = Device;`n    req.OtgIndex = OtgIndex;`n    if (NT_SUCCESS(Device->Dxgk.DxgkCbSynchronizeExecution(Device->Dxgk.DeviceHandle,`n                                                           WddmOtgInvalidateEpochLocked, &req, 0, &returned)) &&`n        returned) return TRUE;`n    Bc250OtgInvalidateEpoch(Device->Otg, OtgIndex);`n    return FALSE;"
        why = 'WddmOtgInvalidateEpoch mutates OTG and sibling latch state outside L after failed synchronization' }
    'otg-invalidate-no-pending-marker' = @{ find = '    Bc250OtgMarkInvalidationPending(Device->Otg, OtgIndex);'
        with = '    (void)Bc250OtgMarkInvalidationPending;'
        why = 'WddmOtgInvalidateEpoch does not latch EpochInvalidationPending before synchronizing' }
    'otg-invalidate-missing-sync-fallback' = @{ find = "    Bc250OtgMarkInvalidationPending(Device->Otg, OtgIndex);`n    if (KeGetCurrentIrql() > DISPATCH_LEVEL || Device->Dxgk.DxgkCbSynchronizeExecution == NULL)`n        return FALSE;"
        with = "    Bc250OtgMarkInvalidationPending(Device->Otg, OtgIndex);`n    if (KeGetCurrentIrql() > DISPATCH_LEVEL || Device->Dxgk.DxgkCbSynchronizeExecution == NULL) {`n        Bc250OtgInvalidateEpoch(Device->Otg, OtgIndex);`n        return FALSE;`n    }"
        why = 'WddmOtgInvalidateEpoch mutates OTG state outside L when sync is missing or IRQL > DISPATCH_LEVEL' }
    'otg-dpc-ignores-pending-invalidation' = @{ find = '        if (Bc250OtgInvalidationPending(&Device->Otg[k])) continue;'
        with = '        if (0 && Bc250OtgInvalidationPending(&Device->Otg[k])) continue;'
        why = 'WddmDcnVsync consumes PendingAckGen while EpochInvalidationPending is set' }
    'otg-notify-ignores-pending-invalidation' = @{ find = '            Bc250OtgInvalidationPending(notify->Otg) ||'
        with = '            0 ||'
        why = 'WddmNotifyOtgStaleLocked ignores EpochInvalidationPending inside L' }
    'otg-sw-timer-ignores-pending-invalidation' = @{ find = '        if (Bc250OtgInvalidationPending(otg)) continue;'
        with = '        if (0 && Bc250OtgInvalidationPending(otg)) continue;'
        why = 'WddmVSyncDpcTick emits software timer VSync while EpochInvalidationPending is set' }
    'otg-isr-ignores-pending-invalidation' = @{ find = '    if (!Bc250OtgIsRunning(Otg) || Bc250OtgInvalidationPending(Otg)) return FALSE;'
        with = '    if (!Bc250OtgIsRunning(Otg)) return FALSE;'
        why = 'Bc250OtgAckIsr accepts a VSync ACK while EpochInvalidationPending is set' }
    'otg-flush-unlocked-fallback' = @{ find = "    return (NT_SUCCESS(Device->Dxgk.DxgkCbSynchronizeExecution(Device->Dxgk.DeviceHandle,`n                                                              WddmOtgFlushPendingLocked, Device, 0, &returned)) &&`n            returned) ? TRUE : FALSE;"
        with = "    if (NT_SUCCESS(Device->Dxgk.DxgkCbSynchronizeExecution(Device->Dxgk.DeviceHandle,`n                                                           WddmOtgFlushPendingLocked, Device, 0, &returned)) &&`n        returned) return TRUE;`n    Bc250OtgFlushPendingLocked(Device->Otg);`n    return FALSE;"
        why = 'WddmOtgFlushPendingInvalidations mutates OTG state outside L after failed synchronization' }
    'otg-flush-skips-invalidate' = @{ find = "        if (Bc250OtgInvalidationPending(&Otgs[k]))`n            Bc250OtgInvalidateEpoch(Otgs, k);"
        with = "        if (Bc250OtgInvalidationPending(&Otgs[k]))`n            InterlockedExchange(&Otgs[k].EpochInvalidationPending, 0);"
        why = 'Bc250OtgFlushPendingLocked clears pending marker without invalidating OTG epoch or clearing stale ACK' }
    'otg-clone-latched-ignores-pending-invalidation' = @{ find = 'if (Bc250OtgInvalidationPending(&Otgs[k]) || Otgs[k].LatchedGenToken != token) return FALSE;'
        with = 'if (Otgs[k].LatchedGenToken != token) return FALSE;'
        why = 'Bc250OtgAllRunningLatched treats a sibling OTG with EpochInvalidationPending as latched and retires a cloned flip early' }
    'mpo3-gpu-clock-no-ip' = @{ find = "        Device->ClockTsc.MmioValid != 0 &&`n#else"
        with = "#else"
        why = 'WddmReadGpuClockDirql ignores ClockTsc.MmioValid and reads MMIO when no TSC descriptor is valid' }
    'per-source-flush-clears-all' = @{ find = "        if ((w->SourceMask & (1ul << s)) == 0ul) continue;`n        w->Wddm->Source[s].DesiredOwed = FALSE;"
        with = "        if (((void)w->SourceMask, 0)) continue;`n        w->Wddm->Source[s].DesiredOwed = FALSE;"
        why = 'WddmFlipFlushedLocked flushes all active sources instead of only SourceMask' }
    'detach-retires-clone-source' = @{ find = '    if (Bc250OtgRunningCloneCount(Device->Otg, SourceId) > 0u)'
        with = '    if (0 && Bc250OtgRunningCloneCount(Device->Otg, SourceId) > 0u)'
        why = 'WddmDetachOtgSourceLocked retires a cloned source while a sibling OTG is still running' }
    'writer-skip-admission-gate' = @{ find = '    if (!Bc250WriterGateAdmits(&w->Device->DisplayLifecycle.WriterGate, w->Kind)) {'
        with = '    if (0 && !Bc250WriterGateAdmits(&w->Device->DisplayLifecycle.WriterGate, w->Kind)) {'
        why = 'WddmWriterBeginLocked ignores closed writer admission barrier' }
    'writer-skip-stale-epoch-end' = @{ find = '    if (WddmWriterIsStaleLocked(device, w->ClaimEpoch)) {'
        with = '    if (0 && WddmWriterIsStaleLocked(device, w->ClaimEpoch)) {'
        why = 'WddmWriterEndLocked ignores stale lifecycle epoch and programs hardware on late End' }
    # The bind now runs inside a section, so the seeding reads the request and not the arguments.
    'otg-bind-skips-last-target' = @{ find = "        if (req->SourceId < count && req->TargetId != 0u &&`n            req->TargetId != (D3DDDI_VIDEO_PRESENT_TARGET_ID)0xFFFFFFFFu) {`n            wddm->Source[req->SourceId].LastTargetId = req->TargetId;`n        }"
        with = '        (void)count;'
        why = 'WddmOtgBindLocked fails to seed Source[SourceId].LastTargetId on route acceptance' }
    'stopped-route-drops-record' = @{
        find = "    WddmPendingScanoutTake(source, (ULONGLONG)WddmFlipScanoutSerial(Flip, Surface),`n                           (ULONGLONG)Flip->Args->PrimaryAddress.QuadPart);"
        with = "    WddmPendingScanoutTake(source, 0ull,`n                           (ULONGLONG)Flip->Args->PrimaryAddress.QuadPart);"
        why = 'a flip deferred by a stopped route loses the teardown record of the surface its restore programs' }
    'stopped-route-overwrites-plane-record' = @{
        find = "    WddmPendingScanoutTake(source, (ULONGLONG)WddmFlipScanoutSerial(Flip, Surface),`n                           (ULONGLONG)Flip->Args->PrimaryAddress.QuadPart);`n    WddmFlipPublish(source, Flip->Args, Surface, immediateComplete);"
        with = "    WddmPendingScanoutTake(source, (ULONGLONG)WddmFlipScanoutSerial(Flip, Surface),`n                           (ULONGLONG)Flip->Args->PrimaryAddress.QuadPart);`n    InterlockedExchange64(&source->ScanoutObject,`n                          (LONG64)(Surface->Scanout ? Surface->Scanout->Serial : 0ull));`n    WddmFlipPublish(source, Flip->Args, Surface, immediateComplete);"
        why = 'a flip deferred by a stopped route takes the record of the surface the plane is still reading' }
    'destroy-clears-live-record' = @{
        find = "        if ((ULONGLONG)source->PendingScanoutObject == d->Serial) {`n            WddmPrimaryDropLocked(source);"
        with = "        if ((ULONGLONG)source->PendingScanoutObject == d->Serial) {`n            WddmPrimaryInvalidate(source);"
        why = 'destroying the pending surface also clears the record of the surface the plane still reads' }
    'destroy-ends-a-debt-without-a-report' = @{
        find = "    if (Source->DesiredOwed) {`n        Source->RetireOwed = TRUE;`n        Source->RetireAddress = Source->PrimaryAddress;`n    }`n    Source->DesiredOwed = FALSE;"
        with = "    Source->DesiredOwed = FALSE;"
        why = 'the pending destroy cancels an owed flip, so no report ever carries that present (BD-407)' }
    'detach-keeps-pending-record' = @{
        find = "        // Drop: the address this block clears is the one a pending restore would have programmed.`n        WddmPendingScanoutDrop(src);`n"
        with = ''
        why = 'the detach leaves a pending record whose restore it just killed' }
    'writer-end-skips-promote' = @{
        find = "        if (wrote) WddmPendingScanoutPromote(source, (ULONGLONG)source->PrimaryAddress.QuadPart);`n"
        with = ''
        why = "a writer's End programs the deferred surface and leaves its record pending, so the destroy of that surface frees it unparked" }
    'restore-promote-needs-success' = @{
        find = "            if (wrote) WddmPendingScanoutPromote(src, (ULONGLONG)src->PrimaryAddress.QuadPart);"
        with = "            if (wrote && NT_SUCCESS(req->ProgramStatus))`n                WddmPendingScanoutPromote(src, (ULONGLONG)src->PrimaryAddress.QuadPart);"
        why = 'a restore that wrote the plane and then failed leaves the record of that surface pending' }
    'pending-destroy-keeps-desired-owed' = @{
        find = "    WddmFlipDebtRetireLocked(Source);`n    // Drop: the address that a pending restore would have programmed goes away here."
        with = "    // Drop: the address that a pending restore would have programmed goes away here."
        why = 'the pending destroy leaves the debt on DesiredOwed, whose report then carries the zeroed address' }
    'writer-end-failure-skips-promote' = @{
        find = "        if (wrote) WddmPendingScanoutPromote(source, (ULONGLONG)source->PrimaryAddress.QuadPart);`n"
        with = "        if (wrote && NT_SUCCESS(status))`n            WddmPendingScanoutPromote(source, (ULONGLONG)source->PrimaryAddress.QuadPart);`n"
        why = "a writer's End that wrote and then failed leaves the surface on the plane recorded as never received" }
    'destroy-keeps-repeated-pending' = @{
        find = "        if (pending == 0ull || pending == d->Serial) {"
        with = "        if (pending == 0ull) {"
        why = 'the destroy of a surface in both records leaves its address armed for the restore' }
    'destroy-drops-newer-pending' = @{
        find = "        if (pending == 0ull || pending == d->Serial) {"
        with = "        if (((void)pending, 1)) {"
        why = 'the destroy of the surface on the plane also cancels the newer flip that waits for the restore' }
    'destroy-without-transition-barrier' = @{
        find = "            PhoenixDcn314WaitPipe1Transition(Device);`n            return;"
        with = "            if (FALSE) { PhoenixDcn314WaitPipe1Transition(Device); }`n            return;"
        why = 'a destroy frees a surface that a teardown of Pipe 1 has not stopped fetching' }
    'pipe1-other-mode-stays-dark' = @{
        find = "    if (Req->ProgramStatus == STATUS_INVALID_PARAMETER && !wrote) {"
        with = "    if (((void)wrote, 0)) {"
        why = 'a retained primary of another mode keeps Pipe 1 stopped after its bring-up' }
    'pipe1-other-mode-drops-shared-primary' = @{
        find = "        if (Bc250OtgRunningCloneCount(device->Otg, SrcId) == 0u) WddmPrimaryDropLocked(Src);"
        with = "        WddmPrimaryDropLocked(Src);"
        why = 'Pipe 1 takes away the primary that Pipe 0 shows from the same source' }
    'promote-ignores-pending-address' = @{
        find = "    if (pending != 0 && Address != 0ULL && Source->PendingScanoutAddress == Address)"
        with = "    if (pending != 0 && Address != 0xFFFFFFFFFFFFFFFFULL)"
        why = 'a restore promotes a pending record that was taken for another address' }
    'destroy-waits-for-stopped-latch' = @{
        find = "    if (d->Device != NULL && Bc250OtgRunningCloneCount(d->Device->Otg, d->SourceId) == 0u) {"
        with = "    if (d->Device != NULL && Bc250OtgRunningCloneCount(d->Device->Otg, d->SourceId) == 0xFFFFFFFFu) {"
        why = 'a destroy on a source with no running route waits for the bridge latch of a stopped OTG' }
    'otg-bind-swallows-sync-failure' = @{
        find = "        return st;`n    }`n    (void)WddmOtgBindLocked(&req);"
        with = "        return STATUS_SUCCESS;`n    }`n    (void)WddmOtgBindLocked(&req);"
        why = 'WddmOtgBindWithState reports success for a binding that a refused section never made' }
    'destroy-skip-section-failure' = @{
        # The destroy path was split: the section after the claim now lives in WddmDestroyRestoreWithWriter.
        find = "    if (!NT_SUCCESS(status)) {`n        WddmWriterSectionFailure(Device, Wddm, status);`n        return status;`n    }`n    ended = WddmPrimaryExclusiveEndClaim(Device, &claim, D->Taken);"
        # Wddm is read only by the handoff, so the mutant keeps the parameter used and clang -Werror quiet.
        with = "    if (!NT_SUCCESS(status)) {`n        (void)Wddm;`n        return status;`n    }`n    ended = WddmPrimaryExclusiveEndClaim(Device, &claim, D->Taken);"
        why = 'WddmDestroyRestoreWithWriter skips WddmWriterSectionFailure recovery handoff after successful BeginClaim' }
    'tdr-skip-otg-invalidate' = @{ find = "    if (Device == NULL) return;`n    WddmOtgInvalidateAll(Device);"
        with = "    if (Device == NULL) return;"
        why = 'WddmTdrPreserveDisplayState skips multi-OTG epoch invalidation' }
    'tdr-skip-epoch-advance' = @{ find = '    if (!WddmWriterGatePause(Device, BC250_WRITER_BARRIER_TDR, BC250_WRITER_TDR_EXEMPT_MASK, TRUE, &epochRan))'
        with = '    if (0 && !WddmWriterGatePause(Device, BC250_WRITER_BARRIER_TDR, BC250_WRITER_TDR_EXEMPT_MASK, TRUE, &epochRan))'
        why = 'WddmTdrPreserveDisplayState skips LifecycleEpoch advance and lets stale End write hardware' }
    # The dual-display work added the OTG0 conjunct and wrapped the call onto its own line.
    'tdr-lift-while-uncertain' = @{ find = "    if (WddmDisplayReadyPictureAllowed(device) && WddmSourceDrivesOtg0(device, args->VidPnSourceId))`n        DcnCommitBlankLift(device);"
        with = "    if (WddmSourceDrivesOtg0(device, args->VidPnSourceId))`n        DcnCommitBlankLift(device);"
        why = 'WddmFlipProgrammed lifts CommitBlankPending while scanout sync state is uncertain' }
    'tdr-timeout-skips-epoch' = @{ find = "        if (!WddmWriterGatePause(Device, BC250_WRITER_BARRIER_TDR, BC250_WRITER_TDR_EXEMPT_MASK,`n                                 TRUE, &epochRan))"
        with = "        if (0 && !WddmWriterGatePause(Device, BC250_WRITER_BARRIER_TDR, BC250_WRITER_TDR_EXEMPT_MASK,`n                                      TRUE, &epochRan))"
        why = 'WddmTdrWriterBarrierEnter skips epoch advance on drain timeout before hardware reset' }
    'writer-stale-ignores-epoch-pending' = @{ find = '    if ((WddmSyncUncertainBits(Device) & BC250_SYNC_UNCERTAIN_EPOCH_PENDING) != 0ul) return TRUE;'
        with = '    if (0 && (WddmSyncUncertainBits(Device) & BC250_SYNC_UNCERTAIN_EPOCH_PENDING) != 0ul) return TRUE;'
        why = 'WddmWriterIsStaleLocked admits a pre-TDR claim while EPOCH_PENDING is latched' }
    'tdr-release-flushes-in-d3' = @{ find = "    allowRecover = (InterlockedCompareExchange(&Device->RetainedPowerPhase, 0, 0) == BC250_POWER_ACTIVE &&`n                    (wddm == NULL || !wddm->Stopping)) ? TRUE : FALSE;"
        with = '    allowRecover = TRUE; (void)wddm;'
        why = 'WddmTdrWriterBarrierRelease flushes D3 uncertainty and flips during D3 or Stopping' }
    'writer-end-clears-restore-while-uncertain' = @{
        find = "            if (WddmDisplayReadyPictureAllowed(device)) source->PrimaryNeedsRestore = FALSE;`n            WddmOtgPreserveRestoreIfStoppedLocked(device, srcId, source);"
        with = "            source->PrimaryNeedsRestore = FALSE;`n            WddmOtgPreserveRestoreIfStoppedLocked(device, srcId, source);"
        why = 'WddmWriterEndLocked clears PrimaryNeedsRestore while scanout sync state is uncertain' }
}

# The lab flavour's controls (-Lab): the witnesses read after the shipping decision and never change it.
$labMutations = [ordered]@{
    'witness-before-decision' = @{ find = "        outcome = DcnImmediateObserve(device, (ULONGLONG)address, physical, programStart, programEnd,"
        with = "        WddmWitness(device, wddm, &witnessArm, args, physical, Generation + 1u, outcome, BC250_FLIP_RESULTS);`n        outcome = DcnImmediateObserve(device, (ULONGLONG)address, physical, programStart, programEnd,"
        why = 'the witnesses are read before the shipping decision' }
    'witness-changes-answer' = @{ find = '        WddmWitness(device, wddm, &witnessArm, args, physical, Generation + 1u, outcome, result);'
        with = '        { WddmWitness(device, wddm, &witnessArm, args, physical, Generation + 1u, outcome, result); if (!wddm->WitnessLast.E) result = BC250_FLIP_RESULT_UNPROVEN; }'
        why = 'a witness changes the answer of the shipping decision' }
    'witness-stale-compared' = @{ find = 'if (r.Fresh && r.Q != r.E)'; with = 'if (r.Q != r.E)'
        why = 'an event the clear did not reset is compared with Q' }
    'witness-lost-uncounted' = @{ find = 'else InterlockedIncrement(&Wddm->WitnessLost);'; with = 'else (void)0;'
        why = 'a disagreement past the record bound is neither kept nor counted' }
    'scaled-plane-mask-dropped' = @{ find = '    const ULONG scaled = Raw & BC250_WDDM_SCALED_PLANE_MASK;'; with = '    const ULONG scaled = Raw;'
        why = 'WddmStart stores an unknown LabScaledPlane bit (the mask of WddmScaledPlaneLatch is gone)' }
    'vrr-immediate-fixed' = @{ find = '    frameTime = Bc250VrrFlipFrameTime(pSet->Duration, soon);'
        with = '    frameTime = pSet->Duration;'
        why = 'an immediate flip with no frame time leaves the variable range closed' }
    'vrr-desktop-open' = @{ find = '    frameTime = Bc250VrrFlipFrameTime(pSet->Duration, soon);'
        with = '    frameTime = Bc250VrrFlipFrameTime(pSet->Duration, TRUE);'
        why = 'a flip on the next vertical blank opens the variable range, so the desktop loses its fixed rate' }
    'vrr-no-tearing-fixed' = @{ find = '    frameTime = Bc250VrrFlipFrameTime(pSet->Duration, soon);'
        with = '    frameTime = Bc250VrrFlipFrameTime(pSet->Duration, soon && plane->InputFlags.FlipImmediate);'
        why = 'a flip that may not tear closes the variable range of its program' }
    'scaled-lab-zero-override' = @{ find = '        if (RawSet) return WddmScaledPlaneLatch(Raw, TRUE);'
        with = '        if (RawSet && Raw != 0) return WddmScaledPlaneLatch(Raw, TRUE);'
        why = 'explicit LabScaledPlane = 0 fails to override the release default to 0 in lab' }
    'planes-clamp-dropped' = @{ find = '(ScaledPlane & BC250_WDDM_SCALED_PLANE_TWO_PLANES) && Level < BC250_WDDM_MPO_CAPS_DDI_LEVEL'
        with = '(ScaledPlane & BC250_WDDM_SCALED_PLANE_TWO_PLANES) && (Level || 1)'
        why = 'DRIVERCAPS says 2 planes at level 2.2 or later, where the caps DDI says 1' }
    # BD-223 Part Y: the translation of the two planes of a Check3 call (WddmMpo3GroupDescribe, lab flavour).
    'group-colour-swapped' = @{ find = 'case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601: out->Color = BC250_INPUT_601_LIMITED; break;'
        with = 'case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601: out->Color = BC250_INPUT_601_FULL; break;'
        why = 'a studio-range 601 plane is described as full range' }
    'group-umd-nv12' = @{ find = 'if (s->Format == BC250_NV12_D3DDDI_FORMAT && !Storage[i].UmdAlloc &&'
        with = 'if (s->Format == BC250_NV12_D3DDDI_FORMAT && ((void)Storage[i].UmdAlloc, 1) &&'
        why = 'a UMD allocation is described as an NV12 plane' }
    'group-flags-ignored' = @{ find = 'out->UnsupportedFlags = a->Flags.Value || a->Blend.Value ||'
        with = 'out->UnsupportedFlags = ((void)a->Flags.Value, 0) || a->Blend.Value ||'
        why = 'a mirrored plane reaches the planner without its exclusion' }
    'group-rgb-colour-ignored' = @{ find = 'if ((UINT)a->ColorSpaceType != D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709) {'
        with = 'if (((void)a->ColorSpaceType, 0)) {'
        why = 'an RGB plane with a YCbCr colour space is described as full-range RGB' }
    'group-post-ignored' = @{ find = 'Description->PostCompositionChanged |= facts.PostPresent && (facts.PostFlags ||'
        with = 'Description->PostCompositionChanged |= 0 && facts.PostPresent && (facts.PostFlags ||'
        why = 'a mirrored post-composition is not reported to the planner' }
    'group-source-ignored' = @{ find = 'if (WddmSource(wddm, p->VidPnSourceId) == NULL || p->VidPnSourceId != sourceId) { RtlZeroMemory(Description, sizeof(*Description)); return STATUS_INVALID_PARAMETER; }'
        with = 'if (((void)wddm, (void)sourceId, (void)p->VidPnSourceId, 0)) { RtlZeroMemory(Description, sizeof(*Description)); return STATUS_INVALID_PARAMETER; }'
        why = 'a plane of an out-of-range or mismatched source is described' }
    'mpo2-check-unmapped-secondary' = @{ find = 'if (verdict == BC250_PLANE_OK && !WddmMpo3SourceRouteReady(device, p->VidPnSourceId))'
        with = 'if (verdict == BC250_PLANE_OK && ((void)WddmMpo3SourceRouteReady(device, p->VidPnSourceId), 0))'
        why = 'Check2 admits a secondary source with no mapped running OTG route' }
    'mpo2-check-scaled-secondary' = @{ find = 'if (verdict == BC250_PLANE_OK && !plan.Identity && p->VidPnSourceId != 0)'
        with = 'if (verdict == BC250_PLANE_OK && !plan.Identity && ((void)p->VidPnSourceId, 0))'
        why = 'Check2 admits a scaled plane on a secondary source and invokes DML' }
    'mpo2-set-scaled-secondary' = @{ find = 'if (pSet->VidPnSourceId != 0) { verdict = BC250_PLANE_ARGS; goto refused; }'
        with = 'if (((void)pSet->VidPnSourceId, 0)) { verdict = BC250_PLANE_ARGS; goto refused; }'
        why = 'SetAddress2 programs a scaled plane on a secondary source using source 0 approval' }}
# BD-223: both flavours compile and test the same Check3, SetAddress3 and WITNESS start-gate implementation.
$planeMutations = [ordered]@{
    # The programming call takes one request structure now; the plan rides in its third field.
    'flip-shape-lost' = @{ find = 'const BC250_FLIP_REQ flipReq = { (ULONGLONG)address, Surface->Bytes, Surface->Shape,'
        with = 'const BC250_FLIP_REQ flipReq = { (ULONGLONG)address, Surface->Bytes, NULL,'
        why = 'A scaled flip loses the plan when it reaches the common programming call' }
    'vsync-program-clock' = @{ find = 'programStart = immediate ? KeQueryPerformanceCounter(NULL).QuadPart : 0;'
        with = 'programStart = KeQueryPerformanceCounter(NULL).QuadPart;'
        why = 'A next-VSync flip takes a timestamp for an observation that cannot run' }
    'demoted-program-clock' = @{ find = 'programStart = immediate ? KeQueryPerformanceCounter(NULL).QuadPart : 0;'
        with = 'programStart = args->Flags.FlipImmediate ? KeQueryPerformanceCounter(NULL).QuadPart : 0;'
        why = 'A flip demoted to next VSync still takes the immediate timestamp' }
    'vrr-own-time-uncounted' = @{ find = '    if (FrameTime != Requested) InterlockedIncrement(&Wddm->Mpo3FrameTimeOwn);'
        with = '    (void)Requested;'
        why = 'the summary does not say that the driver chose the frame time itself' }
    'vrr-refused-counted' = @{ find = "        if (status == STATUS_DEVICE_BUSY) { InterlockedIncrement(&wddm->Mpo3Retries); status = STATUS_RETRY; }`n        if (NT_SUCCESS(status)) {`n            WddmMpo3CountFrameTime(wddm, frameTime, pSet->Duration);"
        with = "        WddmMpo3CountFrameTime(wddm, frameTime, pSet->Duration);`n        if (status == STATUS_DEVICE_BUSY) { InterlockedIncrement(&wddm->Mpo3Retries); status = STATUS_RETRY; }`n        if (NT_SUCCESS(status)) {"
        why = 'a flip that Windows sends again after STATUS_RETRY counts two times' }
    'mpo3-no-tearing-immediate' = @{ find = '    flip.Flags.FlipImmediate = plane->InputFlags.FlipImmediate && !plane->InputFlags.FlipImmediateNoTearing ? 1 : 0;'
        with = '    flip.Flags.FlipImmediate = soon ? 1 : 0;'
        why = 'a flip that may not tear is written in the middle of the picture' }
    'mpo3-no-tearing-hsync-dropped' = @{ find = '            if (soon && !effectiveImmediate &&'
        with = '            if (soon && plane->InputFlags.FlipImmediate && !effectiveImmediate &&'
        why = 'Windows takes a flip that may not tear as complete before the blank that shows it' }
    'scaled-desktop-gate-dropped' = @{ find = '    if (!Handshake || !DesktopMpoAdmitted) return 0;'
        with = '    if (!Handshake || ((void)DesktopMpoAdmitted, 0)) return 0;'
        why = 'WddmScaledPlaneStart enables MPO when the desktop compositor route does not admit it (BD-223)' }
    'scaled-witness-release' = @{ find = "    if (IpState == BC250_DCN_SCALED_PLANE0_WITNESS) {`n#if defined(AMDGPU_WDDM_LAB_FLAVOUR)`n        // WITNESS keeps scaled plane 0 off by default in both flavours and admits it in the lab flavour`n        // only when an explicit LabScaledPlane REG_DWORD opts in (BD-223).`n        return RawSet ? WddmScaledPlaneLatch(Raw, TRUE) : 0;`n#else`n        UNREFERENCED_PARAMETER(Raw);`n        UNREFERENCED_PARAMETER(RawSet);`n        UNREFERENCED_PARAMETER(Level);`n        return 0;"
        with = "    if (IpState == BC250_DCN_SCALED_PLANE0_WITNESS) {`n#if defined(AMDGPU_WDDM_LAB_FLAVOUR)`n        return RawSet ? WddmScaledPlaneLatch(Raw, TRUE) : WddmScaledPlaneReleaseDefault(Level);`n#else`n        UNREFERENCED_PARAMETER(Raw);`n        UNREFERENCED_PARAMETER(RawSet);`n        return WddmScaledPlaneReleaseDefault(Level);"
        why = 'WITNESS state enables scaled plane 0 by default instead of keeping default 0 until PROVEN' }
    'mpo3-scaled-route-off' = @{ find = 'scaled = verdict == BC250_MPO3_OK ? 1u : 0u;'; with = 'scaled = ((void)verdict, 0u);'
        why = 'with the lab bit, a scaled plane 0 never reaches the scaled-plane rule' }
    'mpo3-scaled-dml-skipped' = @{ find = 'if (verdict == BC250_PLANE_OK && !plan.Identity) { verdict = WddmPlaneDml(Device, &r, &plan, &dml); dmlRan = TRUE; }'
        with = 'if (((void)plan, 0)) { verdict = WddmPlaneDml(Device, &r, &plan, &dml); dmlRan = TRUE; }'
        why = 'Check3 approves a scaled plane that DML never fitted into the clocks and the global sync' }
    'mpo3-scaled-scanout-skipped' = @{ find = 'if (verdict == BC250_PLANE_OK && *Scanout != BC250_SCANOUT_ADMIT_OK) verdict = BC250_PLANE_SCANOUT;'
        with = 'if (((void)*Scanout, 0)) verdict = BC250_PLANE_SCANOUT;'
        why = 'Check3 approves a scaled plane whose allocation the scan-out rule refuses' }
    'mpo3-scaled-rule-unnamed' = @{ find = '            verdict = Bc250Mpo3PlaneRule(&plane, 1u);'
        with = '            verdict = Bc250Mpo3PlaneRule(&plane, 1u) == BC250_MPO3_OK ? BC250_MPO3_OK : BC250_MPO3_GEOMETRY;'
        why = 'a rotated or blended plane of another geometry is counted as a geometry refusal' }
    'mpo3-scaled-shape-lost' = @{ find = 'status = WddmFlipEntryEx(hAdapter, &flip, requestedShape, TRUE, plane->PresentId, &effectiveImmediate);'
        with = 'status = WddmFlipEntryEx(hAdapter, &flip, ((void)requestedShape, NULL), TRUE, plane->PresentId, &effectiveImmediate);'
        why = 'the approved scaler plan never reaches the flip transaction' }
    'mpo3-scaled-approval-skipped' = @{ find = 'else if (DcnPlaneApproved(device, &plan.Scaler, r.SurfacePitch)) {'
        with = 'else if (DcnPlaneApproved(device, &plan.Scaler, r.SurfacePitch) || 1) {'
        why = 'an unapproved shape, pitch or stale mode reaches the plane' }
    'mpo3-scaled-selector-skipped' = @{ find = "data->hAllocation != NULL &&`n        (wddm->ScaledPlane & BC250_WDDM_SCALED_PLANE_CHECK))"
        with = "data->hAllocation != NULL &&`n        ((wddm->ScaledPlane & BC250_WDDM_SCALED_PLANE_CHECK) || 1))"
        why = 'the scaled path takes a flip with its selector off' }
    'mpo3-scaled-presentid-lost' = @{ find = 'status = WddmFlipEntryEx(hAdapter, &flip, requestedShape, TRUE, plane->PresentId, &effectiveImmediate);'
        with = 'status = WddmFlipEntryEx(hAdapter, &flip, requestedShape, TRUE, 0, &effectiveImmediate);'
        why = 'the scaled flip reports another PresentId instead of the one Windows queued' }
    'mpo3-imm-cap-ignored' = @{ find = 'return (SupportMpo && FlipImmediateMmIo != 0u && Level >= BC250_WDDM_MPO3_DDI_LEVEL) ? TRUE : FALSE;'
        with = 'return (SupportMpo && FlipImmediateMmIo != 0u && ((void)Level, 1)) ? TRUE : FALSE;'
        why = 'WddmMpoImmediateFlipSupported ignores WDDM level gating' }
    # The dual-display work added a backend conjunct between the two, so each half has its own anchor now.
    'mpo3-imm-guard-dropped' = @{ find = '!DcnFlipIsAddressOnly(device, surface.Shape, surface.Pitch, surface.PlaneFormat)))'
        with = '((void)DcnFlipIsAddressOnly(device, surface.Shape, surface.Pitch, surface.PlaneFormat), 0)))'
        why = 'WddmFlipTransaction allows immediate flips across shape, pitch or format changes' }
    'mpo3-imm-restore-dropped' = @{ find = '(source->PrimaryNeedsRestore ||'
        with = '(((void)source->PrimaryNeedsRestore, 0) ||'
        why = 'WddmFlipTransaction allows immediate flips while PrimaryNeedsRestore is pending' }
    'mpo3-imm-dcnfmt-dropped' = @{ find = 'return (pipeMatches && currentPitch != 0u && Pitch == currentPitch && PlaneFormat == currentFormat)'
        with = 'return (pipeMatches && currentPitch != 0u && Pitch == currentPitch && ((void)PlaneFormat, (void)currentFormat, 1))'
        why = 'DcnFlipIsAddressOnly ignores hardware DcnPlaneFormat (retained D3/D0 resume divergence)' }
    'mpo3-imm-hsync-dropped' = @{ find = 'plane->OutputFlags.HsyncInterruptCompletion = 1;'
        with = '(void)effectiveImmediate;'
        why = 'demoted MPO3 immediate flip omits HsyncInterruptCompletion at WDDM 2.2+' }
    'mpo3-describe-scannable-dropped' = @{ find = "    Candidate->Scannable = allocation->Scannable ? 1 : 0;`n    Candidate->Segment = allocation->Scannable ? BC250_WDDM_SEGMENT_VRAM : BC250_WDDM_SEGMENT_APERTURE;"
        with = "    Candidate->Scannable = ((void)allocation->Scannable, 1);`n    Candidate->Segment = BC250_WDDM_SEGMENT_VRAM;"
        why = 'WddmScanoutDescribe ignores allocation->Scannable and approves aperture LB7A surfaces in Check3 (BD-223)' }
    'flip-scannable-dropped' = @{ find = 'Candidate->Scannable=Allocation->Scannable?1:0;'
        with = 'Candidate->Scannable=((void)Allocation->Scannable,1);'
        why = 'WddmFlipTransaction ignores allocation->Scannable and lets non-scannable allocations reach DcnFlipSourceAddress (BD-223)' }
    'mpo-caps-render-only-guard' = @{ find = "    if (pCaps == NULL || hAdapter == NULL) return STATUS_INVALID_PARAMETER;`n    wddm = WddmOf(hAdapter);`n    if (wddm == NULL) return STATUS_DEVICE_NOT_READY;`n    if (!Bc250DisplayBackendHasDisplay(device->DisplayBackend)) return STATUS_NOT_SUPPORTED;"
        with = "    if (pCaps == NULL || hAdapter == NULL) return STATUS_INVALID_PARAMETER;`n    wddm = WddmOf(hAdapter);`n    if (wddm == NULL) return STATUS_DEVICE_NOT_READY;"
        why = 'Bc250WddmGetMultiplaneOverlayCaps reports 1 plane on a render-only adapter with 0 VidPN sources' }
    'mpo3-flip-render-only-guard' = @{ find = "    pSet->OutputFlags.Value = 0;`n    if (!Bc250DisplayBackendHasDisplay(device->DisplayBackend)) return STATUS_INVALID_PARAMETER;"
        with = "    pSet->OutputFlags.Value = 0;"
        why = 'Bc250WddmSetVidPnSourceAddressWithMultiPlaneOverlay3 accepts a flip on a render-only adapter' }
    'vsync-ctrl-render-only-guard' = @{ find = "    case DXGK_INTERRUPT_CRTC_VSYNC:`n        if (device != NULL && !Bc250DisplayBackendHasDisplay(device->DisplayBackend))`n        {`n            status = STATUS_NOT_IMPLEMENTED;`n            break;`n        }"
        with = "    case DXGK_INTERRUPT_CRTC_VSYNC:"
        why = 'WddmControlInterruptCommon accepts CRTC_VSYNC and arms VSync on a render-only adapter' }
    'mpo-caps-source-zero-only' = @{ find = "    if (WddmSource(wddm, pCaps->VidPnSourceId) == NULL) return STATUS_INVALID_PARAMETER;`n    if (pCaps->VidPnSourceId == 0 && (wddm->ScaledPlane & BC250_WDDM_SCALED_PLANE_STRETCH_CAPS)) stretch = 1;"
        with = "    if (pCaps->VidPnSourceId != 0) return STATUS_INVALID_PARAMETER;`n    if (pCaps->VidPnSourceId == 0 && (wddm->ScaledPlane & BC250_WDDM_SCALED_PLANE_STRETCH_CAPS)) stretch = 1;"
        why = 'Bc250WddmGetMultiplaneOverlayCaps hardcodes VidPnSourceId == 0 instead of checking WddmSource' }
    'mpo-caps-stretch-secondary' = @{ find = '    if (pCaps->VidPnSourceId == 0 && (wddm->ScaledPlane & BC250_WDDM_SCALED_PLANE_STRETCH_CAPS)) stretch = 1;'
        with = '    if (wddm->ScaledPlane & BC250_WDDM_SCALED_PLANE_STRETCH_CAPS) stretch = 1;'
        why = 'Bc250WddmGetMultiplaneOverlayCaps advertises stretch caps on secondary sources' }
    'mpo-post-caps-source-zero-only' = @{ find = "    if (WddmSource(wddm, pCaps->VidPnSourceId) == NULL) return STATUS_INVALID_PARAMETER;`n    // A post-composition of anything but the identity is refused by the same check (BC250_MPO3_POST), so no"
        with = "    if (pCaps->VidPnSourceId != 0) return STATUS_INVALID_PARAMETER;`n    // A post-composition of anything but the identity is refused by the same check (BC250_MPO3_POST), so no"
        why = 'Bc250WddmGetPostCompositionCaps hardcodes VidPnSourceId == 0 instead of checking WddmSource' }
    'mpo3-postcomp-source-zero-only' = @{ find = '    post = WddmMpo3FindPost(pCheck, p ? p->VidPnSourceId : 0u);'
        with = '    post = WddmMpo3FindPost(pCheck, 0u);'
        why = 'Bc250WddmCheckMultiPlaneOverlaySupport3 matches post-composition against source 0 instead of the plane source' }
    'mpo3-hdr10-secondary-allow' = @{ find = '    P->AllowHdr10 = (SourceId == 0u && Bc250DcnCapsHdr10(Device->DcnCaps) &&'
        with = '    P->AllowHdr10 = (((void)SourceId, Bc250DcnCapsHdr10(Device->DcnCaps)) &&'
        why = 'WddmMpo3PlaneOf admits HDR10 planes on secondary sources when source 0 has CommittedHdr10' }
    'mpo3-hdrmeta-secondary-leak' = @{ find = '    if (SourceId != 0u || HdrMeta == NULL) return;'
        with = '    if (((void)SourceId, 0) || HdrMeta == NULL) return;'
        why = 'WddmMpo3ProcessHdrMeta lets secondary-source flips overwrite or clear target 0 HDR10 InfoFrame' }
}
# driver\kmd\build.ps1 defines AMDGPU_WDDM_PHOENIX_KMD for every flavour, so this test does the same.
$flavour = @('/DAMDGPU_WDDM_PHOENIX_KMD=1', '-Wno-multichar', "/I$repo\driver\kmd\test", "/I$repo\driver\shim\dml201")
# Both flavours link the actual translation, scaled-plane rule, scaler tables, display I/O and EDID sources.
[string[]]$sharedSources = @(
    "$repo\driver\kmd\dcn_translate.c",
    "$repo\driver\kmd\dcn_plane.c",
    "$repo\driver\kmd\dcn_scale.c",
    "$repo\driver\shim\bc250_scaler_buffer.c",
    "$repo\driver\shim\bc250_scaler_filter.c",
    "$repo\driver\kmd\display_io.c",
    "$repo\driver\kmd\edid.c"
)
if ($Lab) {
    $flavour += '/DAMDGPU_WDDM_LAB_FLAVOUR=1'
    $mutations = $labMutations
}
$mutations['writer-fault-status'] = @{
    find = 'NT_SUCCESS(W->Status) ? STATUS_DEVICE_HARDWARE_ERROR : W->Status);'
    with = 'W->Status);'
    why = 'an existing fault records success when the display writer refuses entry' }
$mutations['writer-untouched-after-write'] = @{
    find = '*Untouched = (BOOLEAN)(W->Answer == BC250_WRITER_BEGIN_REFUSED && !W->Wrote);'
    with = '*Untouched = TRUE;'
    why = 'a bridge failure after a write reports an unchanged picture' }
# The claim token replaced the generation out-parameter, so the refusals of the claim attempt, the failed section
# among them, now answer through the caller's untouched flag.
$mutations['writer-untouched-section'] = @{
    find = "        if (!WddmWriterTryClaim(&w)) return FALSE;"
    with = "        if (!WddmWriterTryClaim(&w)) { *untouchedOut = TRUE; return FALSE; }"
    why = 'a failed section claims the picture is intact' }
$mutations['writer-touched-retry'] = @{
    find = "    *untouchedOut = TRUE;`n    WddmWriterRefused(wddm, &w, BC250_WRITER_REFUSED_RETRY"
    with = "    *untouchedOut = FALSE;`n    WddmWriterRefused(wddm, &w, BC250_WRITER_REFUSED_RETRY"
    why = 'a busy writer invalidates the unchanged picture' }
$mutations['writer-touched-irql'] = @{
    find = "        *Untouched = TRUE;`n        WddmWriterRefused(Wddm, W, BC250_WRITER_REFUSED_IRQL"
    with = "        *Untouched = FALSE;`n        WddmWriterRefused(Wddm, W, BC250_WRITER_REFUSED_IRQL"
    why = 'a refusal above passive level invalidates the picture' }
foreach ($name in $planeMutations.Keys) { $mutations[$name] = $planeMutations[$name] }

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$msvc = Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name | Select-Object -Last 1
$cl = Join-Path $Root 'toolchain\llvm-23.1.4-win64\bin\clang-cl.exe'
& $cl --version
if ($LASTEXITCODE) { throw 'Explicit clang-cl unavailable' }
$sdk = "$Root\toolchain\nuget\microsoft.windows.sdk.cpp\c"
$libs = "$Root\toolchain\nuget\microsoft.windows.sdk.cpp.x64\c"
$tempDir = "$Root\scratch\tmp"
New-Item -ItemType Directory -Force $Out, $tempDir | Out-Null
$env:TEMP = $tempDir; $env:TMP = $tempDir
& python "$PSScriptRoot\generate_vidpn_flip_test.py" --source $Source --out "$Out\vidpn_flip_actual.c"
if ($LASTEXITCODE -ne 0) { throw 'Source extraction failed' }

$names = @()
$actual = ''
$workItems = @()
if ($Mutation) {
    $names = if ($Mutation -eq 'all') { @($mutations.Keys) } else { @($Mutation) }
    $actual = [IO.File]::ReadAllText("$Out\vidpn_flip_actual.c")
    foreach ($name in $names) {
        $m = $mutations[$name]
        $count = ([regex]::Matches($actual, [regex]::Escape($m.find))).Count
        if ($count -ne 1) { throw "mutation ${name}: its text occurs $count times in the extracted source, not once" }
        $workItems += [pscustomobject]@{
            Index = $workItems.Count
            Name  = $name
            Find  = $m.find
            With  = $m.with
            Why   = $m.why
            Dir   = Join-Path $Out "mutation-$name"
        }
    }
}

# /wd4201: the fixture declares DXGK_SETVIDPNSOURCEADDRESS_FLAGS, DXGK_FAULT_ERROR_CODE and the notification's union
# the way the WDK declares them, nameless, because the extracted driver source reads them that way. That is the same
# nonstandard extension driver\kmd\build.ps1 turns off for the WDK's own headers, and for the same reason.
[string[]]$commonCompileArgs = @('/nologo', '/TC', '/W4', '/WX', '/wd4201', '/O2', '/MT') + $flavour + @(
    "/I$repo\driver\kmd",
    "/I$repo\driver\contract",
    "/I$repo\third_party\linux-amdgpu",
    "/I$($msvc.FullName)\include",
    "/I$sdk\Include\10.0.26100.0\ucrt"
)
[string[]]$linkArgs = @(
    '/link',
    "/LIBPATH:$($msvc.FullName)\lib\x64",
    "/LIBPATH:$libs\ucrt\x64",
    "/LIBPATH:$libs\um\x64"
)

# Precompile the invariant driver sources once per run into a flavour-segregated directory.
# Strict /W4 /WX stays intact here (never pass -Wno-tautological-negation-compare).
$sharedObjDir = Join-Path $Out $(if ($Lab) { 'shared-obj-lab' } else { 'shared-obj-rel' })
New-Item -ItemType Directory -Force $sharedObjDir | Out-Null
Get-ChildItem -LiteralPath $sharedObjDir -Filter '*.obj' -ErrorAction SilentlyContinue | Remove-Item -Force
[string[]]$sharedObjs = @($sharedSources | ForEach-Object {
    Join-Path $sharedObjDir (([IO.Path]::GetFileNameWithoutExtension($_)) + '.obj')
})
$global:LASTEXITCODE = -1
& $cl @commonCompileArgs '/c' "/Fo$sharedObjDir\" @sharedSources | Out-Host
if ($LASTEXITCODE -ne 0) { throw "Shared host object build failed ($sharedObjDir)" }
foreach ($sharedObj in $sharedObjs) {
    if (-not (Test-Path -LiteralPath $sharedObj)) { throw "Missing shared host object: $sharedObj" }
}

# Builds and runs the test from the extracted file $Actual against the precompiled shared objects.
function Invoke-VidPnFlip(
    [string]$ClPath,
    [string[]]$CompileArgs,
    [string[]]$MutationWarnings,
    [string[]]$SharedObjPaths,
    [string[]]$LinkOptions,
    [string]$Dir,
    [string]$Actual,
    [switch]$CaptureBuild
) {
    $obj = Join-Path $Dir 'obj'
    $exe = Join-Path $Dir 'vidpn_flip_test.exe'
    New-Item -ItemType Directory -Force $Dir, $obj | Out-Null
    Get-ChildItem -LiteralPath $obj -Filter '*.obj' -ErrorAction SilentlyContinue | Remove-Item -Force
    Remove-Item -LiteralPath $exe -Force -ErrorAction SilentlyContinue
    if ($CaptureBuild) {
        $prevEap = $ErrorActionPreference
        try {
            $ErrorActionPreference = 'Continue'
            $global:LASTEXITCODE = -1
            $buildLines = & $ClPath @CompileArgs '-fuse-ld=lld' @MutationWarnings "/Fo$obj\" "/Fe$exe" $Actual @SharedObjPaths @LinkOptions 2>&1
            $buildOkFlag = $?
            $buildCode = $LASTEXITCODE
        } finally {
            $ErrorActionPreference = $prevEap
        }
        $buildOutput = (@($buildLines | ForEach-Object { "$_" }) -join "`n").Trim()
        if ($buildCode -ne 0 -or -not $buildOkFlag) {
            $failCode = if ($buildCode -ne 0) { $buildCode } else { -1 }
            return @{ BuildOk = $false; BuildCode = $failCode; BuildOutput = $buildOutput; Code = $failCode; Output = '' }
        }
        if (-not (Test-Path -LiteralPath $exe)) { throw "Host binary missing ($Dir)" }
        $prevEap = $ErrorActionPreference
        try {
            $ErrorActionPreference = 'Continue'
            $global:LASTEXITCODE = -1
            $rawOutput = & $exe 2>&1
            $runOkFlag = $?
            $runCode = $LASTEXITCODE
        } finally {
            $ErrorActionPreference = $prevEap
        }
        $output = @($rawOutput | ForEach-Object { "$_" })
        if (-not $runOkFlag -and ($runCode -eq 0 -or $runCode -eq -1)) {
            $errText = ($output -join "`n").Trim()
            throw "Host test execution failed ($Dir, exit $runCode): $errText"
        }
        return @{ BuildOk = $true; BuildCode = 0; BuildOutput = $buildOutput; Code = $runCode; Output = ($output -join "`n") }
    }
    $global:LASTEXITCODE = -1
    & $ClPath @CompileArgs '-fuse-ld=lld' @MutationWarnings "/Fo$obj\" "/Fe$exe" $Actual @SharedObjPaths @LinkOptions | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "Host build failed ($Dir)" }
    if (-not (Test-Path -LiteralPath $exe)) { throw "Host binary missing ($Dir)" }
    $global:LASTEXITCODE = -1
    $output = & $exe
    $runOkFlag = $?
    $runCode = $LASTEXITCODE
    if (-not $runOkFlag -and $runCode -eq 0) { throw "Host test execution failed ($Dir)" }
    return @{ BuildOk = $true; BuildCode = 0; BuildOutput = ''; Code = $runCode; Output = ($output -join "`n") }
}

# Intentional rule removal uses x && !x to keep variables in use. Require
# runtime rejection of these mutants, not a compiler-warning substitute.
[string[]]$mutationWarnings = if ($Mutation) { @('-Wno-tautological-negation-compare') } else { @() }

if (-not $Mutation) {
    $run = Invoke-VidPnFlip -ClPath $cl -CompileArgs $commonCompileArgs -MutationWarnings $mutationWarnings `
        -SharedObjPaths $sharedObjs -LinkOptions $linkArgs -Dir $Out -Actual "$Out\vidpn_flip_actual.c"
    Write-Output $run.Output
    exit $run.Code
}

$workerLimit = if ($MaxParallel -gt 0) { $MaxParallel } else { [Math]::Min(8, [Math]::Max(1, [Environment]::ProcessorCount)) }
$effectiveParallel = [Math]::Min($workerLimit, [Math]::Max(1, $workItems.Count))

if ($effectiveParallel -le 1) {
    $results = @(foreach ($item in $workItems) {
        try {
            New-Item -ItemType Directory -Force $item.Dir | Out-Null
            $mutPath = Join-Path $item.Dir 'vidpn_flip_actual.c'
            [IO.File]::WriteAllText($mutPath, $actual.Replace($item.Find, $item.With))
            $run = Invoke-VidPnFlip -ClPath $cl -CompileArgs $commonCompileArgs -MutationWarnings $mutationWarnings `
                -SharedObjPaths $sharedObjs -LinkOptions $linkArgs -Dir $item.Dir -Actual $mutPath -CaptureBuild
            [pscustomobject]@{
                Index       = $item.Index
                Name        = $item.Name
                Why         = $item.Why
                Dir         = $item.Dir
                BuildOk     = $run.BuildOk
                BuildCode   = $run.BuildCode
                BuildOutput = $run.BuildOutput
                RunCode     = $run.Code
                RunOutput   = $run.Output
            }
        } catch {
            [pscustomobject]@{
                Index       = $item.Index
                Name        = $item.Name
                Why         = $item.Why
                Dir         = $item.Dir
                BuildOk     = $false
                BuildCode   = -1
                BuildOutput = $_.Exception.ToString()
                RunCode     = -1
                RunOutput   = ''
            }
        }
    })
} else {
    $invokeFn = ${function:Invoke-VidPnFlip}.ToString()
    $results = @($workItems | ForEach-Object -ThrottleLimit $effectiveParallel -Parallel {
        $ErrorActionPreference = 'Stop'
        $item = $_
        try {
            ${function:Invoke-VidPnFlip} = $using:invokeFn
            New-Item -ItemType Directory -Force $item.Dir | Out-Null
            $mutPath = Join-Path $item.Dir 'vidpn_flip_actual.c'
            [IO.File]::WriteAllText($mutPath, ($using:actual).Replace($item.Find, $item.With))
            $run = Invoke-VidPnFlip -ClPath $using:cl -CompileArgs $using:commonCompileArgs -MutationWarnings $using:mutationWarnings `
                -SharedObjPaths $using:sharedObjs -LinkOptions $using:linkArgs -Dir $item.Dir -Actual $mutPath -CaptureBuild
            [pscustomobject]@{
                Index       = $item.Index
                Name        = $item.Name
                Why         = $item.Why
                Dir         = $item.Dir
                BuildOk     = $run.BuildOk
                BuildCode   = $run.BuildCode
                BuildOutput = $run.BuildOutput
                RunCode     = $run.Code
                RunOutput   = $run.Output
            }
        } catch {
            [pscustomobject]@{
                Index       = $item.Index
                Name        = $item.Name
                Why         = $item.Why
                Dir         = $item.Dir
                BuildOk     = $false
                BuildCode   = -1
                BuildOutput = $_.Exception.ToString()
                RunCode     = -1
                RunOutput   = ''
            }
        }
    })
}

$ordered = @($results | Sort-Object Index)
$buildFailures = @($ordered | Where-Object { -not $_.BuildOk })
if ($buildFailures.Count -gt 0) {
    $details = foreach ($f in $buildFailures) {
        $header = "Host build failed for mutation $($f.Name) (exit $($f.BuildCode)) in $($f.Dir)"
        if ($f.BuildOutput) { "$header`n$($f.BuildOutput)" } else { $header }
    }
    $fullError = $details -join "`n"
    Write-Host $fullError
    throw $fullError
}

$passed = @()
foreach ($res in $ordered) {
    $failed = $res.RunCode -ne 0 -and $res.RunOutput -match 'FAIL line'
    $failLines = @($res.RunOutput -split "`n" | Where-Object { $_ -match '^FAIL line' }).Count
    Write-Output ("mutation {0}: {1}, {2} FAIL lines ({3})" -f $res.Name, $(if ($failed) { 'caught' } else { 'NOT CAUGHT' }), $failLines, $res.Why)
    if (-not $failed) { $passed += $res.Name }
}
if ($passed.Count) { Write-Output "mutations not caught: $($passed -join ', ')"; exit 1 }
Write-Output "vidpn flip mutations: $($names.Count) caught"
exit 0
