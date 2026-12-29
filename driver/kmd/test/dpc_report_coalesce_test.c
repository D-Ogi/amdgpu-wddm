/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* The report path of driver/kmd/wddm.c, extracted verbatim: WddmReport, WddmPairingReport, WddmNotifyDpcNow,
 * WddmHasPendingReportLocked, WddmGpuFencesFromDpc, WddmPublishReports, WddmReportDpcRoutine and WddmDpc. The test plays
 * dxgkrnl: it takes the reports, counts the DPCs that the driver asks for and runs them in the order of the driver.
 * It checks which DPC makes the notification that belongs to a report, with NotifyDpcInReport on and off. */
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include "hang_recovery.h"
#include "log_rate.h"
#include "notify_pairing.h"

typedef long LONG, NTSTATUS;
#define NT_SUCCESS(x) ((x) >= 0)
#define STATUS_SUCCESS 0L
#define STATUS_UNSUCCESSFUL (-1L)
typedef long long LONG64;
typedef unsigned long ULONG;
typedef unsigned int UINT;
typedef bool BOOLEAN;
typedef void* PVOID;
typedef int KIRQL;
typedef int KDPC;
#define TRUE true
#define FALSE false
#ifndef _In_
#define _In_
#endif
#ifndef _Inout_
#define _Inout_
#endif
#ifndef _In_opt_
#define _In_opt_
#endif
#ifndef _Inout_opt_
#define _Inout_opt_
#endif
typedef struct _BC250_SOURCE_SCANOUT BC250_SOURCE_SCANOUT;
typedef struct _BC250_OTG_VSYNC BC250_OTG_VSYNC;
#define BC250_WDDM_NOTIFY_CHECK_SEQ 1u
#define BC250_WDDM_NOTIFY_CHECK_HW  2u
#define BC250_WDDM_NOTIFY_PAIR_PASS 4u
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define RtlZeroMemory(p, n) memset((p), 0, (n))
#define BC250_WDDM_NODE_COUNT_MAX 3u
#define BC250_WDDM_NODE_3D 0u
#define BC250_WDDM_NODE_COPY 1u
#define BC250_WDDM_NODE_COMPUTE 2u

typedef enum {
    DXGK_INTERRUPT_DMA_COMPLETED = 1,
    DXGK_INTERRUPT_DMA_PREEMPTED = 2,
} DXGK_INTERRUPT_TYPE;

typedef struct {
    DXGK_INTERRUPT_TYPE InterruptType;
    union {
        struct { UINT SubmissionFenceId; UINT NodeOrdinal; UINT EngineOrdinal; } DmaCompleted;
        struct { UINT PreemptionFenceId; UINT LastCompletedFenceId; UINT NodeOrdinal; UINT EngineOrdinal; } DmaPreempted;
    };
    UINT Flags;                              /* the driver does not name it: it must be 0 */
} DXGKARGCB_NOTIFY_INTERRUPT_DATA;

typedef struct {
    int Lock;
    BOOLEAN Stopping;
    BOOLEAN NotifyDpcInReport;
    BOOLEAN ReportActive;
    BOOLEAN ReportAgain;
    KDPC ReportDpc;
    volatile LONG CompletionPending[BC250_WDDM_NODE_COUNT_MAX];
    volatile LONG PreemptionPending[BC250_WDDM_NODE_COUNT_MAX];
    BOOLEAN RejectedPending[BC250_WDDM_NODE_COUNT_MAX];
    BOOLEAN RefusalPending[BC250_WDDM_NODE_COUNT_MAX];
    LONG ActiveSubmissions[BC250_WDDM_NODE_COUNT_MAX];
    LONG SubmittedFence[BC250_WDDM_NODE_COUNT_MAX];
    LONG PreemptionFence[BC250_WDDM_NODE_COUNT_MAX];
    UINT RejectedFence[BC250_WDDM_NODE_COUNT_MAX];
    volatile LONG LastCompletedFence;
    volatile LONG LastReportedFence[BC250_WDDM_NODE_COUNT_MAX];
    BOOLEAN LastReportedValid[BC250_WDDM_NODE_COUNT_MAX];
    volatile LONG CompletionRetries[BC250_WDDM_NODE_COUNT_MAX];
    volatile LONG CompletionsDropped[BC250_WDDM_NODE_COUNT_MAX];
    volatile LONG PreemptionReportsLost;
    BC250_LOG_RATE PreemptReportRate[BC250_WDDM_NODE_COUNT_MAX];
    BOOLEAN PagingHwPending;
    void* PagingHead;
    BOOLEAN WatchdogFaulted[BC250_WDDM_NODE_COUNT_MAX];
    BC250_HANG_NODE_STATE Recovery[BC250_WDDM_NODE_COUNT_MAX];
    BC250_NOTIFY_PAIRING NotifyPairing;
    volatile LONG NotifyDpcBusy;
    volatile LONG ReportFailures;
} BC250_WDDM;

typedef struct {
    void* Wddm;
    struct {
        void* DeviceHandle;
        void (*DxgkCbNotifyDpc)(void*);
        void (*DxgkCbQueueDpc)(void*);
        void (*DxgkCbNotifyInterrupt)(void);
        NTSTATUS (*DxgkCbSynchronizeExecution)(void*, BOOLEAN (*)(PVOID), PVOID, ULONG, BOOLEAN*);
    } Dxgk;
} BC250_DEVICE;

typedef struct {
    BC250_DEVICE* Device;
    BC250_SOURCE_SCANOUT* Source;
    BC250_OTG_VSYNC* Otg;
    DXGKARGCB_NOTIFY_INTERRUPT_DATA Data;
    ULONG Sequence;
    LONG RouteGen;
    ULONG Flags;
    BOOLEAN CheckSequence;
    BOOLEAN CheckHardwareActive;
    BOOLEAN Suppressed;
} BC250_WDDM_NOTIFY;

static unsigned gfx_polls, paging_polls, compute_polls;
static unsigned gfx_queue_flags, paging_queue_flags, compute_queue_flags;
static unsigned report_calls, queue_dpc_calls, notify_dpc_calls, insert_report_dpc_calls;
static unsigned failing_reports;             /* the next n reports do not reach dxgkrnl */
static BOOLEAN suppress_report;              /* WddmNotifyRoutine drops the report at DIRQL */
static BOOLEAN other_processor;              /* a second processor notifies while the first is in the callback */
static enum { NOTHING, SECOND_PASS, STOP_BEGINS } during_report;   /* what happens while dxgkrnl takes a report */
static BC250_HANG_NODE_STATE* reset_after_report;                  /* a reset that begins when the report has ended */
static int lock_depth;
static UINT last_reported_fence;
static DXGKARGCB_NOTIFY_INTERRUPT_DATA last_data;
static unsigned test_checks, test_failures;
#define CHECK(cond) do { test_checks++; if (!(cond)) { test_failures++; printf("FAIL line %d: %s\n", __LINE__, #cond); } } while (0)

static void KeAcquireSpinLock(int* l, KIRQL* i) { (void)l; *i = 0; CHECK(lock_depth == 0); lock_depth++; }
static void KeReleaseSpinLock(int* l, KIRQL i)
{
    (void)l; (void)i;
    lock_depth--;
    CHECK(lock_depth == 0);
    if (reset_after_report && report_calls == 1 && !reset_after_report->ReportInFlight) {
        CHECK(Bc250HangResetBegin(reset_after_report, 0));
        reset_after_report = NULL;
    }
}
static LONG InterlockedCompareExchange(volatile LONG* p, LONG v, LONG expected)
{ LONG old = *p; if (old == expected) *p = v; return old; }
static LONG InterlockedExchange(volatile LONG* p, LONG v) { LONG old = *p; *p = v; return old; }
static LONG InterlockedIncrement(volatile LONG* p) { return ++*p; }
static BOOLEAN KeInsertQueueDpc(KDPC* d, PVOID a, PVOID b) { (void)d; (void)a; (void)b; insert_report_dpc_calls++; return TRUE; }
static BOOLEAN WddmStopping(const BC250_WDDM* w) { return w->Stopping; }
static BOOLEAN WddmRingPendingLocked(const BC250_WDDM* w, UINT n) { (void)w; (void)n; return FALSE; }
static void WddmReleasePreemptedPagingLocked(BC250_WDDM* w) { (void)w; }
static void GuardLog(const char* fmt, ...) { (void)fmt; }
static unsigned long long GuardLogMilliseconds(void) { return 0; }
#define ProgressEnter(site) ((void)0)
#define ProgressExit(site, value) ((void)0)

/* The two IB nodes read their fences through one function now, so this counts per node and a pass that asked the
 * wrong node for its fence is a wrong count here. */
static void WddmRingFenceCore(BC250_DEVICE* d, UINT node, BOOLEAN q)
{
    (void)d;
    if (node == BC250_WDDM_NODE_COMPUTE) { compute_polls++; if (q) compute_queue_flags++; }
    else { gfx_polls++; if (q) gfx_queue_flags++; }
}
static void WddmGpuFencePagingCore(BC250_DEVICE* d, BOOLEAN q) { (void)d; paging_polls++; if (q) paging_queue_flags++; }

/* The DIRQL half of a report, and the four callbacks of dxgkrnl. */
static BOOLEAN WddmPublishReports(BC250_DEVICE* device, BOOLEAN NotifyInPass);
static BOOLEAN WddmNotifyRoutine(PVOID context)
{
    BC250_WDDM_NOTIFY* notify = (BC250_WDDM_NOTIFY*)context;
    BC250_WDDM* w = (BC250_WDDM*)notify->Device->Wddm;
    const BOOLEAN completed = notify->Data.InterruptType == DXGK_INTERRUPT_DMA_COMPLETED;
    CHECK(lock_depth == 0);
    if (suppress_report) { notify->Suppressed = TRUE; return TRUE; }
    report_calls++;
    last_data = notify->Data;
    last_reported_fence = completed ? last_data.DmaCompleted.SubmissionFenceId : last_data.DmaPreempted.PreemptionFenceId;
    CHECK(last_data.Flags == 0);
    if (w->ReportActive)                     /* no reset of this node can begin before the report has ended */
        CHECK(!Bc250HangResetBegin(&w->Recovery[completed ? last_data.DmaCompleted.NodeOrdinal
                                                          : last_data.DmaPreempted.NodeOrdinal], 0));
    if (during_report == SECOND_PASS) {      /* another processor runs ReportDpc: it leaves the work to this pass */
        unsigned before = report_calls;
        during_report = NOTHING;
        w->SubmittedFence[BC250_WDDM_NODE_3D] = 71;
        w->CompletionPending[BC250_WDDM_NODE_3D] = 1;
        CHECK(!WddmPublishReports(notify->Device, TRUE));
        CHECK(report_calls == before && w->ReportAgain && w->CompletionPending[BC250_WDDM_NODE_3D] == 1);
    } else if (during_report == STOP_BEGINS) {
        during_report = NOTHING;
        w->Stopping = TRUE;
    }
    return TRUE;
}
static NTSTATUS mock_synchronize(void* h, BOOLEAN (*routine)(PVOID), PVOID context, ULONG message, BOOLEAN* returned)
{
    (void)h;
    CHECK(message == 0);
    if (failing_reports) { failing_reports--; return STATUS_UNSUCCESSFUL; }
    *returned = routine(context);
    return STATUS_SUCCESS;
}
static void mock_notify_interrupt(void) { }
static void mock_queue_dpc(void* h) { (void)h; CHECK(lock_depth == 0); queue_dpc_calls++; }
static void mock_notify_dpc(void* h);

#include "dpc_report_coalesce_actual.inc"

static void mock_notify_dpc(void* h)
{
    BC250_DEVICE* d = (BC250_DEVICE*)h;
    CHECK(lock_depth == 0);                  /* a lock held into dxgkrnl can deadlock */
    notify_dpc_calls++;
    if (other_processor) {
        unsigned before = notify_dpc_calls;
        other_processor = FALSE;
        WddmNotifyDpcNow(d, TRUE);
        CHECK(notify_dpc_calls == before);   /* never two processors in the callback */
    }
}

static void reset_mocks(BC250_DEVICE* d, BC250_WDDM* w)
{
    memset(w, 0, sizeof(*w));
    memset(&w->NotifyPairing, 0xA5, sizeof(w->NotifyPairing));
    Bc250NotifyPairingReset(&w->NotifyPairing);
    memset(d, 0, sizeof(*d));
    d->Wddm = w;
    d->Dxgk.DeviceHandle = d;
    d->Dxgk.DxgkCbNotifyDpc = mock_notify_dpc;
    d->Dxgk.DxgkCbQueueDpc = mock_queue_dpc;
    d->Dxgk.DxgkCbNotifyInterrupt = mock_notify_interrupt;
    d->Dxgk.DxgkCbSynchronizeExecution = mock_synchronize;
    gfx_polls = paging_polls = compute_polls = 0;
    gfx_queue_flags = paging_queue_flags = compute_queue_flags = 0;
    report_calls = queue_dpc_calls = notify_dpc_calls = insert_report_dpc_calls = 0;
    failing_reports = 0;
    suppress_report = other_processor = FALSE;
    during_report = NOTHING;
    reset_after_report = NULL;
    lock_depth = 0;
    last_reported_fence = 0;
    memset(&last_data, 0xA5, sizeof(last_data));
}

/* Leaves old values where the next call has its local variables. */
static __declspec(noinline) unsigned dirty_stack(void)
{
    volatile unsigned char used[2048];
    unsigned i, sum = 0;
    for (i = 0; i < sizeof(used); i++) used[i] = 0xA5;
    for (i = 0; i < sizeof(used); i++) sum += used[i];
    return sum;
}

static BOOLEAN completed_on(UINT node, UINT fence)
{
    return last_data.InterruptType == DXGK_INTERRUPT_DMA_COMPLETED && last_data.DmaCompleted.SubmissionFenceId == fence &&
           last_data.DmaCompleted.NodeOrdinal == node && last_data.DmaCompleted.EngineOrdinal == 0;
}

static BOOLEAN preempted_on(UINT node, UINT fence, UINT last_completed)
{
    return last_data.InterruptType == DXGK_INTERRUPT_DMA_PREEMPTED && last_data.DmaPreempted.PreemptionFenceId == fence &&
           last_data.DmaPreempted.LastCompletedFenceId == last_completed &&
           last_data.DmaPreempted.NodeOrdinal == node && last_data.DmaPreempted.EngineOrdinal == 0;
}

static void complete(BC250_WDDM* w, UINT node, UINT fence)
{
    w->SubmittedFence[node] = (LONG)fence;
    w->CompletionPending[node] = 1;
}

/* One completion from the interrupt to the last DPC that it causes, in the order of Bc250DpcRoutine: the fences, then
 * WddmDpc. A device pass that dxgkrnl was asked for and a queued ReportDpc run after it. */
static void run_completion(BC250_DEVICE* d, BC250_WDDM* w, UINT node, UINT fence)
{
    unsigned queued = queue_dpc_calls, inserted;
    unsigned polls = gfx_queue_flags;

    WddmGpuFencesFromDpc(d);
    complete(w, node, fence);
    inserted = insert_report_dpc_calls;
    WddmDpc(d);
    if (gfx_queue_flags != polls || insert_report_dpc_calls != inserted) WddmReportDpcRoutine(NULL, d, NULL, NULL);
    if (queue_dpc_calls != queued) WddmDpc(d);
}

int main(void)
{
    BC250_DEVICE dev;
    BC250_WDDM wddm;

    /* 1. WddmHasPendingReportLocked covers all 3 nodes and all 3 pending flags. */
    reset_mocks(&dev, &wddm);
    CHECK(!WddmHasPendingReportLocked(&wddm));
    wddm.CompletionPending[BC250_WDDM_NODE_3D] = 1;
    CHECK(WddmHasPendingReportLocked(&wddm));
    wddm.CompletionPending[BC250_WDDM_NODE_3D] = 0;
    wddm.PreemptionPending[BC250_WDDM_NODE_COPY] = 1;
    CHECK(WddmHasPendingReportLocked(&wddm));
    wddm.PreemptionPending[BC250_WDDM_NODE_COPY] = 0;
    wddm.RejectedPending[BC250_WDDM_NODE_COMPUTE] = TRUE;
    CHECK(WddmHasPendingReportLocked(&wddm));
    wddm.RejectedPending[BC250_WDDM_NODE_COMPUTE] = FALSE;
    CHECK(!WddmHasPendingReportLocked(&wddm));

    /* 2. Default (NotifyDpcInReport == TRUE): WddmGpuFencesFromDpc skips ReportDpc; WddmDpc publishes inline
     *    with PairInThisPass=TRUE, 0 DxgkCbQueueDpc calls, and 1 WddmNotifyDpcNow(samePass=TRUE). */
    reset_mocks(&dev, &wddm);
    wddm.NotifyDpcInReport = TRUE;
    WddmGpuFencesFromDpc(&dev);
    CHECK(gfx_polls == 1 && paging_polls == 1 && compute_polls == 1);
    CHECK(gfx_queue_flags == 0 && paging_queue_flags == 0 && compute_queue_flags == 0);
    wddm.CompletionPending[BC250_WDDM_NODE_3D] = 1;
    wddm.SubmittedFence[BC250_WDDM_NODE_3D] = 42;
    WddmDpc(&dev);
    CHECK(report_calls == 1 && last_reported_fence == 42 && queue_dpc_calls == 0);
    CHECK(notify_dpc_calls == 1 && wddm.NotifyPairing.SamePass == 1 && wddm.NotifyPairing.IdleNotifies == 0);
    CHECK(wddm.LastCompletedFence == 42 && wddm.LastReportedFence[BC250_WDDM_NODE_3D] == 42);
    CHECK(insert_report_dpc_calls == 0);

    /* 3. Rollback (NotifyDpcInReport == FALSE): WddmGpuFencesFromDpc preserves QueueReport=TRUE; WddmDpc does
     *    NOT publish inline and triggers 0 redundant DxgkCbQueueDpc calls. */
    reset_mocks(&dev, &wddm);
    wddm.NotifyDpcInReport = FALSE;
    WddmGpuFencesFromDpc(&dev);
    CHECK(gfx_polls == 1 && paging_polls == 1 && compute_polls == 1);
    CHECK(gfx_queue_flags == 1 && paging_queue_flags == 1 && compute_queue_flags == 1);
    wddm.CompletionPending[BC250_WDDM_NODE_3D] = 1;
    wddm.SubmittedFence[BC250_WDDM_NODE_3D] = 99;
    WddmDpc(&dev);
    CHECK(report_calls == 0 && queue_dpc_calls == 0);
    CHECK(notify_dpc_calls == 1 && wddm.NotifyPairing.IdleNotifies == 1);
    CHECK(wddm.CompletionPending[BC250_WDDM_NODE_3D] == 1);
    /* Separate ReportDpc pass delivers it and calls DxgkCbQueueDpc once (since NotifyDpcInReport == FALSE). */
    CHECK(!WddmPublishReports(&dev, TRUE));
    CHECK(report_calls == 1 && last_reported_fence == 99 && queue_dpc_calls == 1);
    CHECK(notify_dpc_calls == 1 && wddm.NotifyPairing.Unpaired == 1);
    CHECK(wddm.LastCompletedFence == 99);

    /* 4. Concurrent ReportActive handoff: WddmDpc sets ReportAgain without publishing or losing the completion. */
    reset_mocks(&dev, &wddm);
    wddm.NotifyDpcInReport = TRUE;
    wddm.ReportActive = TRUE;
    wddm.CompletionPending[BC250_WDDM_NODE_COMPUTE] = 1;
    wddm.SubmittedFence[BC250_WDDM_NODE_COMPUTE] = 77;
    WddmDpc(&dev);
    CHECK(wddm.ReportAgain == TRUE && report_calls == 0 && notify_dpc_calls == 1);
    CHECK(wddm.NotifyPairing.IdleNotifies == 1 && wddm.NotifyPairing.SamePass == 0);
    CHECK(wddm.CompletionPending[BC250_WDDM_NODE_COMPUTE] == 1);

    /* 5. What a completion costs. On: one notification, in the pass that made the report, and no DPC of dxgkrnl. Off:
     *    one DPC of dxgkrnl and two notifications, of which the first carries nothing. */
    {
        UINT fence;
        reset_mocks(&dev, &wddm);
        wddm.NotifyDpcInReport = TRUE;
        for (fence = 1; fence <= 5; fence++) run_completion(&dev, &wddm, BC250_WDDM_NODE_3D, fence);
        CHECK(report_calls == 5 && notify_dpc_calls == 5 && queue_dpc_calls == 0 && last_reported_fence == 5);
        CHECK(wddm.NotifyPairing.Reports == 5 && wddm.NotifyPairing.Pairings == 5 && wddm.NotifyPairing.SamePass == 5);
        CHECK(wddm.NotifyPairing.Deferred == 0 && wddm.NotifyPairing.IdleNotifies == 0);
        CHECK(wddm.NotifyPairing.Unpaired == 0 && wddm.NotifyPairing.MaxUnpaired == 1);

        reset_mocks(&dev, &wddm);
        for (fence = 1; fence <= 5; fence++) run_completion(&dev, &wddm, BC250_WDDM_NODE_3D, fence);
        CHECK(report_calls == 5 && notify_dpc_calls == 10 && queue_dpc_calls == 5 && last_reported_fence == 5);
        CHECK(wddm.NotifyPairing.Reports == 5 && wddm.NotifyPairing.Pairings == 5 && wddm.NotifyPairing.Deferred == 5);
        CHECK(wddm.NotifyPairing.SamePass == 0 && wddm.NotifyPairing.IdleNotifies == 5);
        CHECK(wddm.NotifyPairing.Unpaired == 0 && wddm.NotifyPairing.MaxUnpaired == 1);
    }

    /* 6. Two nodes in one pass get one notification. */
    reset_mocks(&dev, &wddm);
    wddm.NotifyDpcInReport = TRUE;
    complete(&wddm, BC250_WDDM_NODE_3D, 7);
    complete(&wddm, BC250_WDDM_NODE_COMPUTE, 8);
    WddmDpc(&dev);
    CHECK(report_calls == 2 && notify_dpc_calls == 1 && wddm.NotifyPairing.Pairings == 1);
    CHECK(completed_on(BC250_WDDM_NODE_COMPUTE, 8) && wddm.LastReportedFence[BC250_WDDM_NODE_3D] == 7);
    CHECK(wddm.LastReportedValid[BC250_WDDM_NODE_3D] && wddm.LastReportedValid[BC250_WDDM_NODE_COMPUTE] &&
          !wddm.LastReportedValid[BC250_WDDM_NODE_COPY]);
    CHECK(wddm.NotifyPairing.SamePass == 2 && wddm.NotifyPairing.MaxUnpaired == 2 && wddm.NotifyPairing.Unpaired == 0);
    complete(&wddm, BC250_WDDM_NODE_3D, 9);
    WddmDpc(&dev);                           /* one report in a later pass: the largest number stays */
    CHECK(wddm.NotifyPairing.SamePass == 3 && wddm.NotifyPairing.MaxUnpaired == 2);

    /* 7. A report of ReportDpc, for example of a preemption: that pass notifies by itself. With nothing to report it
     *    does not notify. When the stop begins after the report, it asks for the DPC of dxgkrnl. A pass that begins
     *    after the stop reports nothing. */
    reset_mocks(&dev, &wddm);
    wddm.NotifyDpcInReport = TRUE;
    WddmReportDpcRoutine(NULL, &dev, NULL, NULL);
    CHECK(report_calls == 0 && notify_dpc_calls == 0 && queue_dpc_calls == 0);
    complete(&wddm, BC250_WDDM_NODE_COMPUTE, 30);
    wddm.PreemptionPending[BC250_WDDM_NODE_COMPUTE] = 1;
    wddm.PreemptionFence[BC250_WDDM_NODE_COMPUTE] = 31;
    CHECK(dirty_stack() != 0);
    WddmReportDpcRoutine(NULL, &dev, NULL, NULL);
    /* The completion first, so that the preemption names a fence that dxgkrnl knows. */
    CHECK(report_calls == 2 && preempted_on(BC250_WDDM_NODE_COMPUTE, 31, 30));
    CHECK(notify_dpc_calls == 1 && queue_dpc_calls == 0 && wddm.PreemptionPending[BC250_WDDM_NODE_COMPUTE] == 0);
    CHECK(wddm.NotifyPairing.Reports == 2 && wddm.NotifyPairing.SamePass == 2);
    wddm.PreemptionPending[BC250_WDDM_NODE_COMPUTE] = 1;
    wddm.PreemptionFence[BC250_WDDM_NODE_COMPUTE] = 32;
    during_report = STOP_BEGINS;
    CHECK(dirty_stack() != 0);
    WddmReportDpcRoutine(NULL, &dev, NULL, NULL);
    CHECK(report_calls == 3 && preempted_on(BC250_WDDM_NODE_COMPUTE, 32, 30) && notify_dpc_calls == 1 && queue_dpc_calls == 1);
    complete(&wddm, BC250_WDDM_NODE_3D, 33);
    WddmReportDpcRoutine(NULL, &dev, NULL, NULL);
    CHECK(report_calls == 3 && wddm.CompletionPending[BC250_WDDM_NODE_3D] == 1 && notify_dpc_calls == 1 && queue_dpc_calls == 1);
    wddm.CompletionPending[BC250_WDDM_NODE_3D] = 0;
    wddm.Stopping = FALSE;
    failing_reports = 1;
    wddm.PreemptionPending[BC250_WDDM_NODE_COMPUTE] = 1;
    WddmReportDpcRoutine(NULL, &dev, NULL, NULL);
    CHECK(wddm.PreemptionReportsLost == 1 && report_calls == 3 && notify_dpc_calls == 1 && queue_dpc_calls == 1);
    CHECK(wddm.NotifyPairing.Reports == 3 && !wddm.Recovery[BC250_WDDM_NODE_COMPUTE].ReportInFlight);

    /* 8. A VSync report that waits: the next device pass carries it, and that notification is not idle. It is neither
     *    "same pass" nor "deferred", because those two classify the completion path only. */
    reset_mocks(&dev, &wddm);
    wddm.NotifyDpcInReport = TRUE;
    WddmPairingReport(&wddm, TRUE);
    WddmPairingReport(&wddm, TRUE);
    CHECK(wddm.NotifyPairing.VsyncReports == 2 && wddm.NotifyPairing.VsyncPending == 2 && wddm.NotifyPairing.Reports == 0);
    WddmDpc(&dev);
    CHECK(wddm.NotifyPairing.VsyncPending == 0 && wddm.NotifyPairing.MaxVsyncPending == 2);
    CHECK(wddm.NotifyPairing.Pairings == 1 && wddm.NotifyPairing.IdleNotifies == 0);
    CHECK(wddm.NotifyPairing.SamePass == 0 && wddm.NotifyPairing.Deferred == 0);
    WddmPairingReport(&wddm, TRUE);
    complete(&wddm, BC250_WDDM_NODE_3D, 9);
    WddmDpc(&dev);
    CHECK(wddm.NotifyPairing.Pairings == 2 && wddm.NotifyPairing.SamePass == 1 && wddm.NotifyPairing.VsyncPending == 0 &&
          wddm.NotifyPairing.MaxVsyncPending == 2);
    WddmDpc(&dev);
    CHECK(wddm.NotifyPairing.IdleNotifies == 1 && notify_dpc_calls == 3);

    /* 9. A second processor reaches WddmNotifyDpcNow while the first is in the callback: it does not enter, it asks for
     *    a DPC, and the report that waits is not lost. */
    reset_mocks(&dev, &wddm);
    wddm.NotifyDpcInReport = TRUE;
    other_processor = TRUE;
    WddmDpc(&dev);
    CHECK(notify_dpc_calls == 1 && queue_dpc_calls == 1 && wddm.NotifyPairing.Contended == 1);
    CHECK(wddm.NotifyDpcBusy == 0);
    wddm.NotifyDpcBusy = 1;
    complete(&wddm, BC250_WDDM_NODE_3D, 12);
    WddmDpc(&dev);
    CHECK(notify_dpc_calls == 1 && queue_dpc_calls == 2 && wddm.NotifyPairing.Contended == 2);
    CHECK(wddm.NotifyPairing.Unpaired == 1 && wddm.NotifyPairing.SamePass == 0 && wddm.NotifyDpcBusy == 1);
    wddm.NotifyDpcBusy = 0;
    WddmDpc(&dev);
    CHECK(notify_dpc_calls == 2 && wddm.NotifyPairing.Unpaired == 0 && wddm.NotifyPairing.Deferred == 1);

    /* 10. A report that does not reach dxgkrnl is no report: no counter, no fence, no DPC. The completion stays pending
     *     for four more passes and is then dropped and counted. The runner takes the limit from wddm.c, and the numbers
     *     here are written out, so a change of the limit fails. */
    {
        unsigned pass;
        reset_mocks(&dev, &wddm);
        wddm.NotifyDpcInReport = TRUE;
        failing_reports = 5;
        complete(&wddm, BC250_WDDM_NODE_3D, 50);
        for (pass = 1; pass <= 4; pass++) {
            WddmDpc(&dev);
            CHECK(wddm.CompletionPending[BC250_WDDM_NODE_3D] == 1 && insert_report_dpc_calls == pass);
            CHECK(wddm.CompletionRetries[BC250_WDDM_NODE_3D] == (LONG)pass && !wddm.ReportAgain && !wddm.ReportActive);
            CHECK(!wddm.Recovery[BC250_WDDM_NODE_3D].ReportLost);
        }
        WddmDpc(&dev);
        CHECK(wddm.CompletionPending[BC250_WDDM_NODE_3D] == 0 && insert_report_dpc_calls == 4);
        CHECK(wddm.CompletionsDropped[BC250_WDDM_NODE_3D] == 1 && wddm.ReportFailures == 5);
        CHECK(wddm.Recovery[BC250_WDDM_NODE_3D].ReportLost && wddm.Recovery[BC250_WDDM_NODE_3D].ReportLostFence == 50);
        CHECK(report_calls == 0 && queue_dpc_calls == 0 && wddm.LastCompletedFence == 0);
        CHECK(wddm.NotifyPairing.Reports == 0 && wddm.NotifyPairing.IdleNotifies == 5);
        /* The next completion reaches dxgkrnl and starts a new count of retries. */
        complete(&wddm, BC250_WDDM_NODE_3D, 51);
        CHECK(dirty_stack() != 0);
        WddmDpc(&dev);
        CHECK(report_calls == 1 && completed_on(BC250_WDDM_NODE_3D, 51));
        CHECK(wddm.CompletionRetries[BC250_WDDM_NODE_3D] == 0 && !wddm.Recovery[BC250_WDDM_NODE_3D].ReportLost);
        CHECK(wddm.NotifyPairing.SamePass == 1 && wddm.LastReportedFence[BC250_WDDM_NODE_3D] == 51);
    }
    {
        /* The DIRQL half can drop a report, and each of the three callbacks can be absent. */
        DXGKARGCB_NOTIFY_INTERRUPT_DATA data;
        memset(&data, 0, sizeof(data));
        data.InterruptType = DXGK_INTERRUPT_DMA_COMPLETED;
        reset_mocks(&dev, &wddm);
        suppress_report = TRUE;
        CHECK(!WddmReport(&dev, &data, NULL, FALSE) && queue_dpc_calls == 0 && wddm.ReportFailures == 0);
        suppress_report = FALSE;
        CHECK(WddmReport(&dev, &data, NULL, FALSE) && queue_dpc_calls == 1);
        CHECK(WddmReport(&dev, &data, NULL, TRUE) && queue_dpc_calls == 1 && report_calls == 2);
        dev.Dxgk.DxgkCbSynchronizeExecution = NULL;
        CHECK(!WddmReport(&dev, &data, NULL, FALSE));
        reset_mocks(&dev, &wddm);
        dev.Dxgk.DxgkCbNotifyInterrupt = NULL;
        CHECK(!WddmReport(&dev, &data, NULL, FALSE) && report_calls == 0);
        reset_mocks(&dev, &wddm);
        dev.Dxgk.DxgkCbQueueDpc = NULL;
        CHECK(!WddmReport(&dev, &data, NULL, FALSE) && report_calls == 0);
    }

    /* 11. No state yet, or no callback: nothing runs. */
    reset_mocks(&dev, &wddm);
    dev.Wddm = NULL;
    WddmDpc(&dev);
    CHECK(notify_dpc_calls == 0);
    WddmNotifyDpcNow(&dev, FALSE);
    CHECK(notify_dpc_calls == 1);
    reset_mocks(&dev, &wddm);
    dev.Dxgk.DxgkCbNotifyDpc = NULL;
    complete(&wddm, BC250_WDDM_NODE_3D, 60);
    WddmDpc(&dev);
    CHECK(report_calls == 0 && wddm.CompletionPending[BC250_WDDM_NODE_3D] == 1);
    WddmNotifyDpcNow(&dev, TRUE);
    CHECK(wddm.NotifyDpcBusy == 0 && wddm.NotifyPairing.IdleNotifies == 0);

    /* 12. ReportDpc runs on a second processor while the first one reports: the first pass asks for one more pass, and
     *     that pass reports what came in. */
    reset_mocks(&dev, &wddm);
    wddm.NotifyDpcInReport = TRUE;
    complete(&wddm, BC250_WDDM_NODE_3D, 70);
    during_report = SECOND_PASS;
    WddmDpc(&dev);
    CHECK(report_calls == 1 && last_reported_fence == 70 && insert_report_dpc_calls == 1);
    CHECK(!wddm.ReportActive && !wddm.ReportAgain);
    WddmReportDpcRoutine(NULL, &dev, NULL, NULL);
    CHECK(report_calls == 2 && completed_on(BC250_WDDM_NODE_3D, 71) && insert_report_dpc_calls == 1);

    /* 13. A node in reset reports nothing and keeps what is pending; the other nodes go on. The same for a reset that
     *     begins between the completion report and the preemption report of one pass. */
    reset_mocks(&dev, &wddm);
    wddm.NotifyDpcInReport = TRUE;
    wddm.Recovery[BC250_WDDM_NODE_3D].ResetActive = 1;
    complete(&wddm, BC250_WDDM_NODE_3D, 80);
    complete(&wddm, BC250_WDDM_NODE_COMPUTE, 81);
    WddmDpc(&dev);
    CHECK(report_calls == 1 && completed_on(BC250_WDDM_NODE_COMPUTE, 81) && wddm.CompletionPending[BC250_WDDM_NODE_3D] == 1);
    reset_mocks(&dev, &wddm);
    wddm.NotifyDpcInReport = TRUE;
    complete(&wddm, BC250_WDDM_NODE_3D, 82);
    wddm.PreemptionPending[BC250_WDDM_NODE_3D] = 1;
    wddm.PreemptionFence[BC250_WDDM_NODE_3D] = 83;
    reset_after_report = &wddm.Recovery[BC250_WDDM_NODE_3D];
    WddmDpc(&dev);
    CHECK(report_calls == 1 && completed_on(BC250_WDDM_NODE_3D, 82) && wddm.PreemptionPending[BC250_WDDM_NODE_3D] == 1);
    CHECK(wddm.Recovery[BC250_WDDM_NODE_3D].ResetActive);

    /* 14. A fence that SubmitCommandVirtual rejected moves the boundary of the scheduler without a report, and only
     *     forward. It waits while a paging buffer is queued ahead of it. */
    {
        static const struct { BOOLEAN known; UINT boundary, rejected, after; } rows[] = {
            { FALSE, 0, 35, 35 }, { FALSE, 90, 35, 35 }, { TRUE, 34, 35, 35 }, { TRUE, 36, 35, 36 },
            { TRUE, 0xFFFFFFF0u, 5, 5 }, { TRUE, 5, 0xFFFFFFF0u, 5 },
        };
        unsigned i;
        for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
            BC250_HANG_NODE_STATE* state = &wddm.Recovery[BC250_WDDM_NODE_COPY];
            reset_mocks(&dev, &wddm);
            wddm.NotifyDpcInReport = TRUE;
            wddm.RejectedPending[BC250_WDDM_NODE_COPY] = TRUE;
            wddm.RejectedFence[BC250_WDDM_NODE_COPY] = rows[i].rejected;
            state->BoundaryKnown = rows[i].known;
            state->BoundaryFence = rows[i].boundary;
            wddm.PagingHead = &wddm;
            WddmReportDpcRoutine(NULL, &dev, NULL, NULL);
            CHECK(wddm.RejectedPending[BC250_WDDM_NODE_COPY] && state->BoundaryFence == rows[i].boundary);
            wddm.PagingHead = NULL;
            WddmReportDpcRoutine(NULL, &dev, NULL, NULL);
            CHECK(!wddm.RejectedPending[BC250_WDDM_NODE_COPY] && state->BoundaryKnown && state->BoundaryFence == rows[i].after);
            CHECK(report_calls == 0 && notify_dpc_calls == 0);
        }
    }
    CHECK(lock_depth == 0);

    printf("DPC report coalescing: %u checks, %u failures\n", test_checks, test_failures);
    return test_failures ? 1 : 0;
}
