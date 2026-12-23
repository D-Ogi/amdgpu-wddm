/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Startup confirmation certifies the preceding healthy interval, not future work.
#include "bc250kmd.h"

static volatile LONG64 g_StartGeneration;

void StartHealthEnter(BC250_DEVICE* Device)
{
    KeWaitForSingleObject(&Device->StartHealth.Lifecycle, Executive, KernelMode, FALSE, NULL);
}
void StartHealthLeave(BC250_DEVICE* Device)
{
    KeReleaseMutex(&Device->StartHealth.Lifecycle, FALSE);
}
void StartHealthInitialize(BC250_DEVICE* Device)
{
    KeInitializeMutex(&Device->StartHealth.Lifecycle, 0);
    KeInitializeSpinLock(&Device->StartHealth.Lock);
    ExInitializeRundownProtection(&Device->StartHealth.Readers);
    Device->StartHealth.Closed=TRUE;
    // BD-120. Both are zero in the device context already and StartHealthBegin clears them before anything can
    // read them, but the two marks are stated here with Closed, like the rest of this file.
    Device->StartHealth.PendingReset=FALSE;
    Device->StartHealth.RefusedReset=FALSE;
    Device->StartHealth.Recovered=FALSE;
}
static void HealthInvalidate(BC250_START_HEALTH_STATE* H)
{
    ++H->Epoch;
    H->ReadySince=0;
    H->LastCompletion=0;
    H->LastSequence=0;
    H->Completed=0;
}
static BOOLEAN HealthReady(const BC250_START_HEALTH_STATE* H)
{
    return H->Full && H->Engines && !H->Closed;
}
// BD-343. The output side of the interval: a visible mode, or no output at all (NoOutput). A visible mode wins, so
// the display rule applies as soon as Windows commits one.
static BOOLEAN HealthVisible(const BC250_START_HEALTH_STATE* H)
{
    return H->Visible && H->Mode;
}
static BOOLEAN HealthHeadless(const BC250_START_HEALTH_STATE* H)
{
    return H->NoOutput && !HealthVisible(H);
}
static void HealthClock(BC250_START_HEALTH_STATE* H)
{
    if (HealthReady(H) && (HealthVisible(H) || HealthHeadless(H)) && H->ReadySince==0)
        H->ReadySince=KeQueryInterruptTime();
}
void StartHealthBegin(BC250_DEVICE* Device, BOOLEAN Full)
{
    BC250_START_HEALTH_STATE* h=&Device->StartHealth;
    LONGLONG previous, next;
    KIRQL irql;
    // QPC is boot-monotonic across reloads. A serialized device start/reload
    // takes more than a QPC tick; the CAS also separates repeated test ticks
    // and multiple starts in the same loaded image. No wall clock is used.
    do {
        previous=InterlockedCompareExchange64(&g_StartGeneration,0,0);
        next=KeQueryPerformanceCounter(NULL).QuadPart;
        if (next<=previous) next=previous+1;
    } while (InterlockedCompareExchange64(&g_StartGeneration,next,previous)!=previous);
    StartHealthEnter(Device);
    KeAcquireSpinLock(&h->Lock,&irql);
    h->Generation=(ULONGLONG)next;
    h->Epoch=0;
    HealthInvalidate(h);
    h->Full=Full;
    h->Engines=FALSE;
    h->Visible=FALSE;
    h->Mode=FALSE;
    h->Closed=FALSE;
    h->PendingReset=FALSE;
    h->RefusedReset=FALSE;
    h->Recovered=FALSE;
    h->NoOutput=FALSE;      // BD-343: StartHealthOutput sets it, from the display-start state of this start
    h->ConfirmedGeneration=0;
    h->ConfirmedEpoch=0;
    KeReleaseSpinLock(&h->Lock,irql);
    StartHealthLeave(Device);
}
// BD-343. The output state of the start, by its display-start state (display_start.h) and the child connection
// that the connector reports to Windows. Only a NO_POST start without a connected child has no output: the firmware
// found no monitor at POST, and none is connected now. An INHERITED start always keeps the display rule, so a
// display path that breaks after a lit POST is never confirmed as a start without output. pnp.c calls this before
// StartHealthReady, and connector.c at every child indication. A change starts a new interval. The spin lock only,
// like StartHealthFault: the connector worker calls it, and a CONFIRM in flight sees the new epoch and answers
// STATUS_RETRY.
void StartHealthOutput(BC250_DEVICE* Device, ULONG DisplayStart, BOOLEAN Connected)
{
    BC250_START_HEALTH_STATE* h=&Device->StartHealth;
    BOOLEAN none=DisplayStart==BC250_DISPLAY_START_NO_POST && !Connected;
    KIRQL irql;
    KeAcquireSpinLock(&h->Lock,&irql);
    if (h->NoOutput!=none) HealthInvalidate(h);
    h->NoOutput=none;
    HealthClock(h);
    KeReleaseSpinLock(&h->Lock,irql);
}
void StartHealthReady(BC250_DEVICE* Device, BOOLEAN Ready)
{
    BC250_START_HEALTH_STATE* h=&Device->StartHealth;
    KIRQL irql;
    StartHealthEnter(Device);
    KeAcquireSpinLock(&h->Lock,&irql);
    // A failure during startup remains sticky. A new StartDevice alone reopens.
    if (!h->Closed) h->Engines=Ready;
    HealthClock(h);
    KeReleaseSpinLock(&h->Lock,irql);
    StartHealthLeave(Device);
}
// Only the retained power coordinator calls this after actual restoration.
// Preserve the adapter generation but invalidate the entire pre-sleep witness.
// D0 arrival or a visibility request alone must never take this path.
// BD-120: the pending-reset mark goes with that witness, but Recovered does not. A resume does not make a
// clock/voltage or CU request that hung node 0 before the sleep safe to confirm; only a new start does.
void StartHealthResumeReady(BC250_DEVICE* Device, BOOLEAN Mode)
{
    BC250_START_HEALTH_STATE* h=&Device->StartHealth;
    KIRQL irql;
    StartHealthEnter(Device);
    KeAcquireSpinLock(&h->Lock,&irql);
    HealthInvalidate(h);
    h->ConfirmedGeneration=0;
    h->ConfirmedEpoch=0;
    h->Closed=FALSE;
    h->PendingReset=FALSE;
    h->RefusedReset=FALSE;
    h->Engines=TRUE;
    h->Visible=FALSE;
    h->Mode=Mode;
    h->NoOutput=FALSE;      // BD-343: power.c sets it again from the reported child, after this call
    KeReleaseSpinLock(&h->Lock,irql);
    StartHealthLeave(Device);
}
// BD-120. Every close of the witness, differing only in what it does to the pending-reset mark - the record of
// a close that a node-0 engine reset still owes an answer to:
//   Mark > 0  the node-0 hardware fence timeout latch's own close (wddm.c, WddmLatchSubmitTimeoutLocked). The
//             mark is taken only over a witness that was open with its engines up, so a close that a real
//             fault made first - including a startup engine failure, which StartHealthReady keeps sticky -
//             keeps that fault's stickiness and the reset finds nothing of its own to undo.
//   Mark == 0 every real fault. It takes the mark away as well, whichever of the two ran first, so an engine
//             reset never reopens a witness that has seen a fault of its own.
//   Mark < 0  the keep-mark close of a ResetEngine refusal (wddm.c, refuseReset): node 1, node 2, and node 0
//             with AdapterRecoveryMode on. The witness closes, as it always did on a refusal, but node 0's
//             own reset keeps the answer it is owed. Such a close never creates a mark.
//
// TDR recovery S1. Mark > 0 is today the close of DxgkDdiResetFromTimeout (wddm.c, WddmAdapterReset step 1):
// the private timers do not close the witness (BD-152), so the OS TDR usually finds it open. A ResetEngine
// refusal comes before that close (tester.34 lab, S1-C: node 1 refused twice, then ResetFromTimeout). The
// refusal closes an open witness with Mark < 0 and records RefusedReset; the adapter reset's close then adopts
// that close and takes the mark, as it does over an open witness. A real fault (Mark 0) between the two takes
// RefusedReset away, so the adapter reset finds a fault of its own and the witness stays closed. A refusal
// over a closed witness records nothing: whatever closed it first keeps its own answer.
static void HealthCloseLocked(BC250_START_HEALTH_STATE* H, int Mark)
{
    if (!H->Closed) {
        HealthInvalidate(H);
        if (Mark>0 && H->Engines) H->PendingReset=TRUE;
        if (Mark<0 && H->Engines) H->RefusedReset=TRUE;
    } else if (Mark>0 && H->RefusedReset) H->PendingReset=TRUE;
    if (Mark>=0) H->RefusedReset=FALSE;
    if (Mark==0) H->PendingReset=FALSE;
    H->Closed=TRUE;
    H->Engines=FALSE;
}
void StartHealthFault(BC250_DEVICE* Device)
{
    BC250_START_HEALTH_STATE* h=&Device->StartHealth;
    KIRQL irql;
    KeAcquireSpinLock(&h->Lock,&irql);
    HealthCloseLocked(h,0);
    KeReleaseSpinLock(&h->Lock,irql);
}
// BD-120. The timeout latch's close. No Lifecycle mutex, like StartHealthFault: the caller holds wddm->Lock at
// DISPATCH_LEVEL.
void StartHealthFaultPendingReset(BC250_DEVICE* Device)
{
    BC250_START_HEALTH_STATE* h=&Device->StartHealth;
    KIRQL irql;
    KeAcquireSpinLock(&h->Lock,&irql);
    HealthCloseLocked(h,1);
    KeReleaseSpinLock(&h->Lock,irql);
}
// BD-120. A RECOVERED engine reset (wddm.c, the DxgkDdiResetEngine success path, under wddm->Lock in the same
// transaction as the epoch validation and GfxReopenAfterAbort): node 0 takes work again and the display never
// stopped, so the witness reports the real state again instead of the flags=1 that asked the lab for a restart
// it did not need. A new epoch starts, READY comes back with the engines, VISIBLE comes back with it because
// Visible and Mode belong to the display and the hang never touched them, and StartHealthCompleted counts
// again, so the flags reach a healthy boot's value once the usual ready age and freshness hold.
//
// CONFIRMED survives. Three reasons, which is also why ConfirmedGeneration is not touched here:
//  - BD-098: CONFIRMED reports the start, not the current interval. A recovered reset advances Epoch exactly as
//    a mode set or a visibility change does, and those already keep a durably confirmed start confirmed.
//  - The boot guard counts starts that never reached a healthy desktop (guard.c, UnconfirmedStarts). This start
//    did reach one, the registry says so durably, and a hang hours later cannot make that false. Dropping
//    CONFIRMED would send the logon task to confirm a start that is already confirmed and tell the guard
//    nothing new.
//  - CONFIRM itself still certifies one interval only: it carries ExpectedGeneration/ExpectedEpoch, and the
//    re-check after the registry flush compares both again, so a CONFIRM in flight across this reopen returns
//    STATUS_RETRY and leaves ConfirmedEpoch on the interval it actually measured, never on the new epoch.
//
// What does not come back is the CU-mode and the DPM confirmation of this start (Recovered, read by
// StartHealthIsReady and by the confirmation tail of StartHealthRequest). The witness re-arms, so the desktop's
// own gate passes again without a restart, but a clock/voltage or CU request that hung node 0 does not become
// the durable default on the strength of the start it hung. Until this change that followed from the witness
// staying closed for the rest of the boot; it is now a rule of its own, so the next start still falls back.
//
// CONFIRMED does become visible again for a confirmation that returned STATUS_RETRY across this reopen: the
// start was durably confirmed before the hang (GuardConfirmStartDurable already wrote the registry), and
// CONFIRMED reports the start. Only ConfirmedEpoch stays on the interval that CONFIRM measured.
//
// Of the three answers, only REOPENED undoes a close, and only the one this reset owns (PendingReset). REARMED
// is the normal OS-owned ordering: BD-152's private timers do not close the witness.
// Nothing is there to reopen, but the interval contains a GPU hang that no
// epoch of ours ever recorded, so it ends here too: a new epoch, no completions, the ready age re-clocked. The
// epoch rule - a recovered reset always starts a new interval - therefore holds in both orderings, and a
// CONFIRM in flight cannot certify an interval that contained the hang. The new epoch is returned in Epoch for
// the caller's log line; STICKY changes nothing and reports the epoch as it stands.
BC250_START_HEALTH_RECOVERY StartHealthRecovered(BC250_DEVICE* Device, _Out_ ULONGLONG* Epoch)
{
    BC250_START_HEALTH_STATE* h=&Device->StartHealth;
    BC250_START_HEALTH_RECOVERY result;
    KIRQL irql;
    KeAcquireSpinLock(&h->Lock,&irql);
    // This start needed a GPU reset, whatever the witness was in. CU mode and DPM read this below.
    h->Recovered=TRUE;
    if (!h->Closed) {
        HealthInvalidate(h);
        HealthClock(h);     // Engines is left as it stands: a startup engine failure is not this reset's to fix
        result=BC250_START_HEALTH_RECOVERY_REARMED;
    } else if (h->PendingReset) {
        HealthInvalidate(h);
        h->Closed=FALSE;
        h->PendingReset=FALSE;
        h->RefusedReset=FALSE;
        h->Engines=TRUE;
        HealthClock(h);
        result=BC250_START_HEALTH_RECOVERY_REOPENED;
    } else result=BC250_START_HEALTH_RECOVERY_STICKY;   // RefusedReset stays: a recovered node-0 reset after a
                                                        // node-1 refusal reopens nothing, but the adapter reset
                                                        // that answers the refusal can still adopt that close
    *Epoch=h->Epoch;
    KeReleaseSpinLock(&h->Lock,irql);
    return result;
}
void StartHealthClose(BC250_DEVICE* Device)
{
    StartHealthEnter(Device);
    StartHealthFault(Device);
    StartHealthLeave(Device);
}
// BD-120. The close of a ResetEngine refusal on node 1 or node 2, and on node 0 with AdapterRecoveryMode on
// (wddm.c, refuseReset). It is a close
// like any other refusal's, but it leaves node 0's pending-reset mark standing: node 1 is never soft-recovered
// by policy (Bc250SoftRecoveryWanted), so its refusal is no evidence about node 0, and clearing the mark there
// would leave the node-0 reset that follows with nothing to reopen - the BD-120 symptom, unfixed.
// TDR recovery S1: over an open witness it also records RefusedReset, for the adapter reset that follows.
void StartHealthCloseKeepPendingReset(BC250_DEVICE* Device)
{
    BC250_START_HEALTH_STATE* h=&Device->StartHealth;
    KIRQL irql;
    StartHealthEnter(Device);
    KeAcquireSpinLock(&h->Lock,&irql);
    HealthCloseLocked(h,-1);
    KeReleaseSpinLock(&h->Lock,irql);
    StartHealthLeave(Device);
}
void StartHealthRemove(BC250_DEVICE* Device)
{
    StartHealthClose(Device);
    // Adapter storage outlives all admitted no-synchronization readers. OS
    // hAdapter dispatch lifetime is still required to enter an escape at all.
    ExWaitForRundownProtectionRelease(&Device->StartHealth.Readers);
}
void StartHealthDisplayLocked(BC250_DEVICE* Device, BOOLEAN Visible, BOOLEAN Mode)
{
    BC250_START_HEALTH_STATE* h=&Device->StartHealth;
    KIRQL irql;
    KeAcquireSpinLock(&h->Lock,&irql);
    if (h->Visible!=Visible || h->Mode!=Mode) HealthInvalidate(h);
    h->Visible=Visible;
    h->Mode=Mode;
    HealthClock(h);
    KeReleaseSpinLock(&h->Lock,irql);
}
void StartHealthVisibilityLocked(BC250_DEVICE* Device, BOOLEAN Visible)
{
    BC250_START_HEALTH_STATE* h=&Device->StartHealth;
    KIRQL irql;
    KeAcquireSpinLock(&h->Lock,&irql);
    if (h->Visible!=Visible) HealthInvalidate(h);
    h->Visible=Visible;
    // Only a successful commit may reopen mode/path-power admission.
    HealthClock(h);
    KeReleaseSpinLock(&h->Lock,irql);
}
void StartHealthCompleted(BC250_DEVICE* Device, ULONG Sequence)
{
    BC250_START_HEALTH_STATE* h=&Device->StartHealth;
    KIRQL irql;
    KeAcquireSpinLock(&h->Lock,&irql);
    if (HealthReady(h) && HealthVisible(h) && Sequence!=0 &&
        !(Sequence&1) && Sequence!=h->LastSequence) {
        h->LastSequence=Sequence;
        ++h->Completed;
        h->LastCompletion=KeQueryInterruptTime();
    }
    KeReleaseSpinLock(&h->Lock,irql);
}
// QUIET (0.7.216.104): the interval completed a flip, and the last primary programming that succeeded is the one
// the VSync path saw complete (StartHealthCompleted). Nothing is owed: a desktop with nothing to draw does not
// flip, and an idle GPU desktop flips about once a minute, for the taskbar clock (lab, 2026-10-22: completions at
// 02:00:01, 02:01:02 and 02:02:01 over 150 s). A flip programmed and not completed makes the sequences differ, so
// a hung presentation path is never quiet; a hung engine closes the witness through the fault paths above.
// Under h->Lock: an open witness orders this read before WddmStop frees the WDDM state (WddmPrimaryProgrammed).
static BOOLEAN HealthQuiet(const BC250_DEVICE* Device, const BC250_START_HEALTH_STATE* H)
{
    ULONG programmed;
    if (H->Closed || !H->Completed || H->LastSequence==0) return FALSE;
    return WddmPrimaryProgrammed(Device,&programmed) && programmed==H->LastSequence;
}
// The display milestone: the required flags, a completed flip in this interval, a minute of it, and a completion
// within FRESH_MS or nothing owed (QUIET). It is the rule of StartHealthIsReady (the CU mode and DPM milestones) and
// one of the two rules of CONFIRM.
static BOOLEAN HealthConfirmableDisplay(const BC250_START_HEALTH_STATE* H, const BC250_ESCAPE_START_HEALTH* Data)
{
    return (Data->Flags&BC250_START_HEALTH_REQUIRED)==BC250_START_HEALTH_REQUIRED && H->Completed &&
        Data->ReadyAgeMs>=BC250_START_HEALTH_MIN_MS &&
        (Data->LastCompletionAgeMs<=BC250_START_HEALTH_FRESH_MS || (Data->Flags&BC250_START_HEALTH_QUIET));
}
// BD-343. The milestone of a start without output: FULL, READY and NO_OUTPUT, never VISIBLE, and a minute of an
// open witness. No flip can complete, and no work is owed to a display. What the minute proves is what the display
// rule proves besides the flips: the start finished with its engines admitted after the CP and SDMA ring tests
// (pnp.c, GfxStartupResources), and no engine fault, fence timeout, reset, power transition or stop closed the
// witness since. A start that crashes or hangs inside that minute stays unconfirmed and keeps its count. It proves
// nothing about a display path, and nothing about a requested clock or CU count, because no workload ran: only
// CONFIRM takes this rule, never StartHealthIsReady.
static BOOLEAN HealthConfirmableHeadless(const BC250_ESCAPE_START_HEALTH* Data)
{
    // VISIBLE with NO_OUTPUT is a contradiction (HealthSnapshot never sets both), so it takes no branch here.
    const ULONG want=BC250_START_HEALTH_FULL|BC250_START_HEALTH_READY|BC250_START_HEALTH_NO_OUTPUT;
    const ULONG mask=want|BC250_START_HEALTH_VISIBLE;
    return (Data->Flags&mask)==want && Data->ReadyAgeMs>=BC250_START_HEALTH_MIN_MS;
}
// The rule of CONFIRM, which certifies the start for the boot-loop guard: either milestone.
static BOOLEAN HealthConfirmableStart(const BC250_START_HEALTH_STATE* H, const BC250_ESCAPE_START_HEALTH* Data)
{
    return HealthConfirmableDisplay(H,Data) || HealthConfirmableHeadless(Data);
}
static void HealthSnapshot(const BC250_DEVICE* Device, const BC250_START_HEALTH_STATE* H, BC250_ESCAPE_START_HEALTH* Data)
{
    ULONGLONG now=KeQueryInterruptTime();
    Data->Flags=(H->Full ? BC250_START_HEALTH_FULL : 0) |
        (HealthReady(H) ? BC250_START_HEALTH_READY : 0) |
        (HealthVisible(H) && !H->Closed ? BC250_START_HEALTH_VISIBLE : 0) |
        (HealthHeadless(H) && !H->Closed ? BC250_START_HEALTH_NO_OUTPUT : 0) |
        (HealthQuiet(Device,H) ? BC250_START_HEALTH_QUIET : 0);
    // CONFIRMED reports the start, not the interval (BD-098): a durably confirmed generation stays confirmed through
    // the mode sets and visibility changes that advance Epoch. A fault or a close (Closed) takes it away; a resume and
    // a new start zero ConfirmedGeneration. CONFIRM itself still certifies only the current interval (ExpectedEpoch).
    if (H->ConfirmedGeneration==H->Generation && H->Generation!=0 && !H->Closed)
        Data->Flags|=BC250_START_HEALTH_CONFIRMED;
    Data->Generation=H->Generation;
    Data->Epoch=H->Epoch;
    Data->Completed=H->Completed;
    Data->LastCompletionAgeMs=H->LastCompletion ? (now-H->LastCompletion)/10000ull : ~0ull;
    Data->ReadyAgeMs=H->ReadySince ? (now-H->ReadySince)/10000ull : 0;
}
// Serialize with CONFIRM, retain the pre-stop witness, then close admission in
// the same critical section. No registry access occurs under the spin lock.
void StartHealthStop(BC250_DEVICE* Device, BC250_ESCAPE_START_HEALTH* Snapshot)
{
    BC250_START_HEALTH_STATE* h=&Device->StartHealth;
    KIRQL irql;
    RtlZeroMemory(Snapshot,sizeof(*Snapshot));
    StartHealthEnter(Device);
    KeAcquireSpinLock(&h->Lock,&irql);
    HealthSnapshot(Device,h,Snapshot);
    // BD-120: a stop is a real close of this start, so it goes through the one close with Mark 0 and
    // takes the pending-reset mark away: a node-0 reset can never reopen a witness that a stop closed.
    HealthCloseLocked(h,0);
    h->NoOutput=FALSE;      // BD-343: the output state goes with the witness; the next start sets it again
    KeReleaseSpinLock(&h->Lock,irql);
    StartHealthLeave(Device);
}
// The display milestone of a CONFIRM, for the CU mode's own confirmation (cumode.c) and the DPM one (dpm.c):
// the flags, completions, age and freshness or QUIET (HealthConfirmableDisplay), without the durable start-counter
// write. BD-343: never the milestone of a start without output (HealthConfirmableHeadless). A minute of READY with no
// workload proves nothing about the requested clock/voltage or CU count, so those requests stay pending, and the
// next start falls back as it does after any start that nobody confirmed.
// BD-120: and never on a start that needed an engine reset (Recovered). The witness re-arms after a recovered
// reset, so this milestone would hold again a minute later, and these two callers would then write the very
// clock/voltage or CU request that hung node 0 as the next boot's default. The desktop's own confirmation is
// not affected; only these two hardware requests are held back, exactly as the closed witness held them back
// before the re-arm existed.
BOOLEAN StartHealthIsReady(BC250_DEVICE* Device, _Out_ ULONGLONG* Generation)
{
    BC250_START_HEALTH_STATE* h=&Device->StartHealth;
    BC250_ESCAPE_START_HEALTH data;
    BOOLEAN ready;
    KIRQL irql;
    RtlZeroMemory(&data,sizeof(data));
    KeAcquireSpinLock(&h->Lock,&irql);
    HealthSnapshot(Device,h,&data);
    ready=HealthConfirmableDisplay(h,&data) && !h->Recovered;
    *Generation=h->Generation;
    KeReleaseSpinLock(&h->Lock,irql);
    return ready;
}
// BD-369. TRUE while this start has recorded no fault: nothing closed the witness, and no engine reset recovered
// node 0. It is weaker than the milestone on purpose: it says nothing about age or flips. The one caller is the
// CPU surface at the notification of a system power transition (cpu.c CpuSystemPower), which takes its pending
// marks back on this answer.
BOOLEAN StartHealthUnfaulted(BC250_DEVICE* Device)
{
    BC250_START_HEALTH_STATE* h=&Device->StartHealth;
    BOOLEAN unfaulted;
    KIRQL irql;
    KeAcquireSpinLock(&h->Lock,&irql);
    unfaulted=h->Full && !h->Closed && !h->Recovered;
    KeReleaseSpinLock(&h->Lock,irql);
    return unfaulted;
}
void StartHealthRequest(BC250_DEVICE* Device, BC250_ESCAPE_START_HEALTH* Data, BOOLEAN Admin, ULONG EscapeFlags)
{
    BC250_START_HEALTH_STATE* h=&Device->StartHealth;
    KIRQL irql;
    NTSTATUS status=STATUS_INVALID_PARAMETER;
    ULONGLONG generation=0, epoch=0;
    // BD-120: whether this start needed an engine reset, read with the snapshot after the durable write.
    BOOLEAN recovered=FALSE;
    // BD-343: whether the confirmed interval met the display milestone. A start confirmed without output leaves
    // the CU mode and DPM requests pending (StartHealthIsReady).
    BOOLEAN display=FALSE;
    BOOLEAN confirm=Data->Op==BC250_START_HEALTH_CONFIRM;
    // Both operations take NoAdapterSynchronization=1 and every other flag zero (0.7.213). CONFIRM asked for
    // HardwareAccess up to 0.7.212, which buys the Level Two exclusion: dxgkrnl suspends the GPU scheduler for
    // up to one VSync while this handler holds Lifecycle across a registry flush (GuardConfirmStartDurable),
    // and an administrator logon retries it every 5.5 s for two minutes (tools/release/installer/start-confirm.ps1).
    // Nothing here is a register, a mailbox or state WddmStop frees: only StartHealth under its own spin lock,
    // mutex and rundown, then the registry. The CU mode's own CONFIRM has run the same milestone over the same
    // spin lock with NoAdapterSynchronization alone since it existed (cumode.c, StartHealthIsReady), and so has
    // the DPM one (dpm.c) - and the three share CuModeConfirm/DpmConfirm below.
    // The old flag word stays admitted for one release, so a CLI, DLL or overlay of 0.7.212 or older still
    // confirms a start; every other combination is refused, as before.
    D3DDDI_ESCAPEFLAGS expectedFlags={0}, legacyFlags={0};
    expectedFlags.NoAdapterSynchronization=1;
    legacyFlags.HardwareAccess=1;
    Data->Version=BC250_KMD_VERSION;
    Data->Flags=0;
    Data->Generation=Data->Epoch=Data->Completed=Data->ReadyAgeMs=0;
    Data->LastCompletionAgeMs=~0ull;
    Data->Status=BC250_ESCAPE_STATUS_REFUSED;
    Data->NtStatus=(ULONG)status;
    if (Data->AbiVersion!=BC250_START_HEALTH_ABI || Data->Reserved[0] || Data->Reserved[1] ||
        (Data->Op!=BC250_START_HEALTH_READ && !confirm) ||
        (EscapeFlags!=expectedFlags.Value && !(confirm && EscapeFlags==legacyFlags.Value))) return;
    if (confirm && !Admin) {
        Data->Status=BC250_ESCAPE_STATUS_NOT_ADMIN;
        Data->NtStatus=(ULONG)STATUS_ACCESS_DENIED;
        return;
    }
    if (!ExAcquireRundownProtection(&h->Readers)) {
        Data->NtStatus=(ULONG)STATUS_DELETE_PENDING;
        return;
    }
    if (confirm) StartHealthEnter(Device);
    KeAcquireSpinLock(&h->Lock,&irql);
    HealthSnapshot(Device,h,Data);
    status=STATUS_SUCCESS;
    if (confirm) {
        if (Data->ExpectedGeneration!=h->Generation || Data->ExpectedEpoch!=h->Epoch)
            status=STATUS_RETRY;
        else if (!HealthConfirmableStart(h,Data))
            status=STATUS_DEVICE_NOT_READY;
        else { generation=h->Generation; epoch=h->Epoch; display=HealthConfirmableDisplay(h,Data); }
    }
    // Confirmation linearizes here. No spin lock is held over registry I/O.
    // Passive transitions serialize on Lifecycle; an asynchronous engine fault
    // immediately closes the snapshot and advances Epoch even during the flush.
    KeReleaseSpinLock(&h->Lock,irql);
    if (confirm && NT_SUCCESS(status)) {
        status=GuardConfirmStartDurable();
        KeAcquireSpinLock(&h->Lock,&irql);
        if (NT_SUCCESS(status)) {
            h->ConfirmedGeneration=generation;
            h->ConfirmedEpoch=epoch;
            // The preceding interval was durably confirmed. Do not certify a
            // later epoch or restore the counter if a DPC fault followed it.
            if (h->Generation!=generation || h->Epoch!=epoch) status=STATUS_RETRY;
        }
        recovered=h->Recovered;
        HealthSnapshot(Device,h,Data);
        KeReleaseSpinLock(&h->Lock,irql);
        // A durably confirmed start also confirms its 40 CU request (cumode.c). Its own failure is
        // logged there and costs only a fallback at the next start, never this confirmation.
        // BD-120: not on a start that needed an engine reset. The desktop is confirmed - that is the line above
        // and the durable counter - but the request that hung node 0 is left pending, so the next start falls
        // back to the safe clock/voltage and 24 CU, as it did while the closed witness blocked this path.
        if (NT_SUCCESS(status) && recovered)
            GuardLog("health: start confirmed, CU mode and DPM left pending: this start needed a GPU reset");
        else if (NT_SUCCESS(status) && !display)
            GuardLog("health: start confirmed without output, CU mode and DPM left pending: no display interval");
        // The log line of the curve, if one runs, is DpmConfirmKnownCurve's own.
        if (NT_SUCCESS(status) && !recovered && display) (void)CuModeConfirm(Device,"start-health");
        // The same for a DPM start (dpm.c).
        if (NT_SUCCESS(status) && !recovered && display) (void)DpmConfirm(Device,"start-health");
        // BD-368: the CPU clock limit, undervolt and core mask. CpuConfirm clears the pending mark of each
        // (CpuPending for the settings, CoreMaskPending for the mask), so the next start keeps them. Without
        // this call each guard finds its mark at the second start and drops the stored values. This call does
        // not explain a processor count that stays at six: Windows fixes that count before the driver starts.
        if (NT_SUCCESS(status) && !recovered && display) (void)CpuConfirm(Device,"start-health");
        // BD-343: without output only a stored curve that a display start already confirmed keeps running; the
        // minute is the same witness for it as a display minute (dpm_curve_mark.h). Nothing new is confirmed.
        if (NT_SUCCESS(status) && !recovered && !display) (void)DpmConfirmKnownCurve(Device,"start-health");
    }
    if (confirm) StartHealthLeave(Device);
    ExReleaseRundownProtection(&h->Readers);
    Data->NtStatus=(ULONG)status;
    Data->Status=NT_SUCCESS(status) ? BC250_ESCAPE_STATUS_DONE : BC250_ESCAPE_STATUS_REFUSED;
}
