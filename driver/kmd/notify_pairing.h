/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* notify_pairing.h - counters that show whether each DxgkCbNotifyInterrupt report gets its DxgkCbNotifyDpc call.
 *
 * The contract (ref/ddi-display/d3dkmddi.md:2392, DXGKCB_NOTIFY_DPC remarks): "The display miniport driver's DPC
 * callback routine calls DXGKCB_NOTIFY_DPC to inform the GPU scheduler about an update to a fence". The
 * DXGKCB_NOTIFY_INTERRUPT page gives the recipe from an ISR ("after the driver calls DXGKCB_NOTIFY_INTERRUPT but
 * before the driver exits its ISR, the driver must queue a DPC").
 *
 * NotifyDpcInReport on (the default, read once in WddmStart): the DPC that makes a report also makes the
 * notification. WddmDpc publishes the completions that the device pass found and then calls DxgkCbNotifyDpc one
 * time. A pass of ReportDpc does the same for a report that a submit or a preemption queued.
 *
 * NotifyDpcInReport 0: the device pass publishes nothing. ReportDpc makes the report and asks dxgkrnl for a DPC, and
 * the device pass of that DPC makes the notification. The scheduler then hears of a completion one DPC later, 12 to
 * 20 us on the lab unit. That is 0.03 to 0.05 ms of a 70 Hz frame at the 187 completions a second of Rise of the
 * Tomb Raider. It is not the cause of the 8 ms idle times of the ring that end at a VSync: there the scheduler woke a
 * median 19 us after the completion and had no context that was ready.
 *
 * The VSync reports have their own counters. They are DxgkCbNotifyInterrupt calls too, so a notification that
 * carries one of them is not idle.
 *
 * The caller holds the WDDM lock over the counters, because DPCs on two processors reach them.
 * test/dpc_report_coalesce_test.c drives them through the real functions of wddm.c.
 */
#ifndef BC250_NOTIFY_PAIRING_H
#define BC250_NOTIFY_PAIRING_H

typedef struct _BC250_NOTIFY_PAIRING {
    unsigned long Reports;       /* completion/preemption DxgkCbNotifyInterrupt calls that reached dxgkrnl */
    unsigned long Pairings;      /* DxgkCbNotifyDpc calls that carried at least one unpaired report */
    unsigned long SamePass;      /* reports paired inside the pass that made them: the contract's shape */
    unsigned long Deferred;      /* reports whose pairing needed a later pass: the hop */
    unsigned long Unpaired;      /* reports still waiting for a DxgkCbNotifyDpc right now */
    unsigned long MaxUnpaired;   /* the worst backlog reached */
    unsigned long IdleNotifies;  /* DxgkCbNotifyDpc calls with nothing of either kind to pair */
    unsigned long VsyncReports;  /* CRTC_VSYNC DxgkCbNotifyInterrupt calls: the flip path's own reports */
    unsigned long VsyncPending;  /* of them, the ones still waiting for a DxgkCbNotifyDpc */
    unsigned long MaxVsyncPending;
    unsigned long Contended;     /* notifications handed to DxgkCbQueueDpc because another CPU held the call */
} BC250_NOTIFY_PAIRING;

static __inline void Bc250NotifyPairingReset(BC250_NOTIFY_PAIRING* State)
{
    State->Reports = State->Pairings = State->SamePass = State->Deferred = 0u;
    State->Unpaired = State->MaxUnpaired = State->IdleNotifies = 0u;
    State->VsyncReports = State->VsyncPending = State->MaxVsyncPending = State->Contended = 0u;
}

/* WddmReport returned TRUE for a completion or a preemption: the report has reached dxgkrnl at DIRQL and now owes
 * a DPC-level notification. A report that failed must not be counted - it never reached dxgkrnl. */
static __inline void Bc250NotifyPairingReport(BC250_NOTIFY_PAIRING* State)
{
    State->Reports++;
    State->Unpaired++;
    if (State->Unpaired > State->MaxUnpaired) State->MaxUnpaired = State->Unpaired;
}

/* The same, for a CRTC_VSYNC report. Kept on its own counters: the flip path's pairing is a correctness question
 * of its own, and a notification that carries one of these is not an idle notification. */
static __inline void Bc250NotifyPairingVsyncReport(BC250_NOTIFY_PAIRING* State)
{
    State->VsyncReports++;
    State->VsyncPending++;
    if (State->VsyncPending > State->MaxVsyncPending) State->MaxVsyncPending = State->VsyncPending;
}

/* DxgkCbNotifyDpc pairs all reports that wait, of both kinds. SamePass classifies only the completion and preemption
 * reports: a VSync report has no such classification, because the two paths that make one are a DPC of their own (the
 * software timer) and the device pass itself (the hardware vblank). */
static __inline void Bc250NotifyPairingNotifyDpc(BC250_NOTIFY_PAIRING* State, int SamePass)
{
    unsigned long paired = State->Unpaired;

    if (paired == 0u && State->VsyncPending == 0u) { State->IdleNotifies++; return; }
    State->Unpaired = 0u;
    State->VsyncPending = 0u;
    State->Pairings++;
    if (SamePass) State->SamePass += paired; else State->Deferred += paired;
}

/* A notification that found another processor inside DxgkCbNotifyDpc for this adapter and handed the work to
 * DxgkCbQueueDpc instead. Nothing is paired, nothing is lost: the queued dxgkrnl DPC pairs it next. */
static __inline void Bc250NotifyPairingContend(BC250_NOTIFY_PAIRING* State)
{
    State->Contended++;
}

#endif /* BC250_NOTIFY_PAIRING_H */
