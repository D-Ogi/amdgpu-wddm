/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Actual WddmHasPendingReportLocked, WddmGpuFencesFromDpc, WddmPublishReports and WddmDpc
 * extracted verbatim from driver/kmd/wddm.c. Verifies Wave 7A inline DPC coalescing and
 * NotifyDpcInReport == 0 rollback behavior. */
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include "hang_recovery.h"
#include "log_rate.h"

typedef long LONG, NTSTATUS;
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
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define RtlZeroMemory(p, n) memset((p), 0, (n))
#define BC250_WDDM_NODE_COUNT_MAX 3u
#define BC250_WDDM_NODE_3D 0u
#define BC250_WDDM_NODE_COPY 1u
#define BC250_WDDM_NODE_COMPUTE 2u
#define BC250_WDDM_REPORT_RETRY_MAX 3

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
} BC250_WDDM;

typedef struct {
    void* Wddm;
    struct {
        void* DeviceHandle;
        void (*DxgkCbNotifyDpc)(void*);
        void (*DxgkCbQueueDpc)(void*);
    } Dxgk;
} BC250_DEVICE;

static unsigned gfx_polls, paging_polls, compute_polls;
static unsigned gfx_queue_flags, paging_queue_flags, compute_queue_flags;
static unsigned report_calls, report_pair_flags, queue_dpc_calls, notify_dpc_calls, notify_same_pass_calls;
static unsigned insert_report_dpc_calls;
static BOOLEAN fail_report = FALSE;

static void KeAcquireSpinLock(int* l, KIRQL* i) { (void)l; *i = 0; }
static void KeReleaseSpinLock(int* l, KIRQL i) { (void)l; (void)i; }
static LONG InterlockedExchange(volatile LONG* p, LONG v) { LONG old = *p; *p = v; return old; }
static LONG InterlockedIncrement(volatile LONG* p) { return ++*p; }
static BOOLEAN KeInsertQueueDpc(KDPC* d, PVOID a, PVOID b) { (void)d; (void)a; (void)b; insert_report_dpc_calls++; return TRUE; }
static BOOLEAN WddmStopping(const BC250_WDDM* w) { return w->Stopping; }
static BOOLEAN WddmRingPendingLocked(const BC250_WDDM* w, UINT n) { (void)w; (void)n; return FALSE; }
static void WddmReleasePreemptedPagingLocked(BC250_WDDM* w) { (void)w; }
static void WddmPairingReport(BC250_WDDM* w, BOOLEAN v) { (void)w; (void)v; }
static void GuardLog(const char* fmt, ...) { (void)fmt; }
static unsigned long long GuardLogMilliseconds(void) { return 0; }

/* The two IB nodes read their fences through one function now, so this counts per node and a pass that asked the
 * wrong node for its fence is a wrong count here. */
static void WddmRingFenceCore(BC250_DEVICE* d, UINT node, BOOLEAN q)
{
    (void)d;
    if (node == BC250_WDDM_NODE_COMPUTE) { compute_polls++; if (q) compute_queue_flags++; }
    else { gfx_polls++; if (q) gfx_queue_flags++; }
}
static void WddmGpuFencePagingCore(BC250_DEVICE* d, BOOLEAN q) { (void)d; paging_polls++; if (q) paging_queue_flags++; }

static BOOLEAN WddmReport(BC250_DEVICE* d, const DXGKARGCB_NOTIFY_INTERRUPT_DATA* data, BOOLEAN pairInPass)
{
    (void)data;
    if (fail_report) return FALSE;
    report_calls++;
    if (pairInPass) report_pair_flags++;
    else if (d->Dxgk.DxgkCbQueueDpc) d->Dxgk.DxgkCbQueueDpc(d->Dxgk.DeviceHandle);
    return TRUE;
}

static void WddmNotifyDpcNow(BC250_DEVICE* d, BOOLEAN samePass)
{
    (void)d;
    notify_dpc_calls++;
    if (samePass) notify_same_pass_calls++;
}

static void mock_notify_dpc(void* h) { (void)h; }
static void mock_queue_dpc(void* h) { (void)h; queue_dpc_calls++; }

#include "dpc_report_coalesce_actual.inc"

static unsigned checks, failures;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #cond); } } while (0)

static void reset_mocks(BC250_DEVICE* d, BC250_WDDM* w)
{
    memset(w, 0, sizeof(*w));
    memset(d, 0, sizeof(*d));
    d->Wddm = w;
    d->Dxgk.DeviceHandle = d;
    d->Dxgk.DxgkCbNotifyDpc = mock_notify_dpc;
    d->Dxgk.DxgkCbQueueDpc = mock_queue_dpc;
    gfx_polls = paging_polls = compute_polls = 0;
    gfx_queue_flags = paging_queue_flags = compute_queue_flags = 0;
    report_calls = report_pair_flags = queue_dpc_calls = notify_dpc_calls = notify_same_pass_calls = 0;
    insert_report_dpc_calls = 0;
    fail_report = FALSE;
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
    CHECK(report_calls == 1 && report_pair_flags == 1 && queue_dpc_calls == 0);
    CHECK(notify_dpc_calls == 1 && notify_same_pass_calls == 1);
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
    CHECK(notify_dpc_calls == 1 && notify_same_pass_calls == 0);
    CHECK(wddm.CompletionPending[BC250_WDDM_NODE_3D] == 1);
    /* Separate ReportDpc pass delivers it and calls DxgkCbQueueDpc once (since NotifyDpcInReport == FALSE). */
    CHECK(!WddmPublishReports(&dev, TRUE));
    CHECK(report_calls == 1 && report_pair_flags == 0 && queue_dpc_calls == 1);
    CHECK(wddm.LastCompletedFence == 99);

    /* 4. Concurrent ReportActive handoff: WddmDpc sets ReportAgain without publishing or losing the completion. */
    reset_mocks(&dev, &wddm);
    wddm.NotifyDpcInReport = TRUE;
    wddm.ReportActive = TRUE;
    wddm.CompletionPending[BC250_WDDM_NODE_COMPUTE] = 1;
    wddm.SubmittedFence[BC250_WDDM_NODE_COMPUTE] = 77;
    WddmDpc(&dev);
    CHECK(wddm.ReportAgain == TRUE && report_calls == 0 && notify_dpc_calls == 1 && notify_same_pass_calls == 0);
    CHECK(wddm.CompletionPending[BC250_WDDM_NODE_COMPUTE] == 1);

    printf("DPC report coalescing: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
