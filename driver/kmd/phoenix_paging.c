/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/kmd/phoenix_paging.c - Phoenix (GC 11.0.1 / SDMA 6.0.1 / MES 11.0)
 * live WDDM 2.9 paging engine, UMD submission path, driver VMID pool, and
 * legacy engine reset (M5 Live WDDM 2.9 Runtime Plan Rev 3, Sections 2.4-2.5).
 *
 * Compiled and linked only in lab builds with AMDGPU_WDDM_PHOENIX_KMD enabled.
 *
 * Packet encodings verified against Linux v7.3 drivers/gpu/drm/amd/amdgpu/
 * sdma_v6_0.c & sdma_v6_0_0_pkt_open.h:
 *   - SDMA_OP_COPY_LINEAR (7 DW, sdma_v6_0_emit_copy_buffer, sdma_v6_0.c:1821):
 *       dw0 = 0x00000001u (OP=1, SUB_OP=0)
 *       dw1 = byte_count - 1u (30-bit COUNT, max 1u << 30)
 *       dw2 = 0u
 *       dw3 = lo(src_mc), dw4 = hi(src_mc)
 *       dw5 = lo(dst_mc), dw6 = hi(dst_mc)
 *   - SDMA_OP_CONST_FILL (5 DW, sdma_v6_0_emit_fill_buffer, sdma_v6_0.c:1848):
 *       dw0 = 0x0000000Bu (OP=11, FILLSIZE=0 byte granularity)
 *       dw1 = lo(dst_mc), dw2 = hi(dst_mc)
 *       dw3 = pattern
 *       dw4 = byte_count - 1u (30-bit COUNT, max 1u << 30)
 *   - IB tail padded with 0x00000000u (SDMA_OP_NOP) to 8-DW (32-byte) boundary.
 */
#include "bc250kmd.h"
#include <intrin.h>
#include "paging_private.h"
#include "phoenix_kmd.h"
#include "phoenix_paging.h"
#include "phoenix_submit_ib_bridge.h"
#include "vmid_pool.h"
#include "vm_flush_elide.h"
#include "umd_blob.h"

#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)

/* Implemented in driver/kmd/vidmm.c under AMDGPU_WDDM_LAB_FLAVOUR && AMDGPU_WDDM_PHOENIX_KMD. */
ULONGLONG VidMmLookupContextRoot(_In_ const BC250_DEVICE *Device, _In_opt_ HANDLE Context);
BOOLEAN VidMmTableMcToOffset(_In_ const BC250_DEVICE *Device,
                             ULONGLONG McAddress,
                             _Out_ ULONGLONG *OutOffset);
NTSTATUS VidMmCopyTablesBytesCpu(_Inout_ BC250_DEVICE *Device,
                                 ULONGLONG SrcTablePhysical,
                                 ULONGLONG DstTablePhysical,
                                 ULONGLONG SizeInBytes);
NTSTATUS VidMmWriteTablesFromSysCpu(_Inout_ BC250_DEVICE *Device,
                                    ULONGLONG DstTablePhysical,
                                    ULONGLONG SrcSysPhysical,
                                    ULONG SliceBytes);

#define PHOENIX_PAGING_TAG              'GPXB'

#define PHOENIX_WDDM_SEGMENT_VRAM       1u
#define PHOENIX_WDDM_SEGMENT_APERTURE   2u
#define PHOENIX_WDDM_SEGMENT_TABLES     3u

/* SDMA 6.0.1 verified packet constants (sdma_v6_0.c:1821-1868 & sdma_v6_0_0_pkt_open.h). */
#define PHX_SDMA6_OP_NOP                0x00000000u
#define PHX_SDMA6_OP_COPY_LINEAR        0x00000001u
#define PHX_SDMA6_OP_CONST_FILL         0x0000000Bu
#define PHX_SDMA6_COPY_DWORDS           7u
#define PHX_SDMA6_FILL_DWORDS           5u
#define PHX_SDMA6_MAX_BYTES             0x40000000u /* 1u << 30 (30-bit COUNT = bytes - 1) */
#define PHX_SDMA6_IB_ALIGN_DW           8u

/* GFX11 GART leaf PTE flags matching phoenix_host.c: VALID|SYSTEM|SNOOPED|EXEC|R|W|MTYPE_UC. */
#define PHX_PAGING_GART_PTE_SYS_FLAGS   0x0003000000000077ULL

/* Circular GTT IB pool, paging ring queue, and record stream limits. */
#define PHOENIX_SDMA_IB_POOL_SLOTS      16u
#define PHOENIX_SDMA_IB_MAX_DWORDS      (PAGE_SIZE / sizeof(uint32_t)) /* 1024 */
#define PHOENIX_SDMA_IB_USABLE_DWORDS   (PHOENIX_SDMA_IB_MAX_DWORDS - PHX_SDMA6_IB_ALIGN_DW)
#define PHOENIX_PAGING_QUEUE_CAPACITY   64u
#define PHOENIX_PAGING_JOB_MAX_BYTES    3840u
#define PHOENIX_PAGING_DMA_CAP_BYTES    3584u
#define PHOENIX_EARLY_BATCH_MAX         8u
#define PHOENIX_SYS_WINDOW_MAX_PAGES    64u /* 256 KiB GTT window for batched REC_SYS ops */

#define PHOENIX_VMID_WAIT_BUDGET_MS     2000u
#define PHOENIX_BRIDGE_WAIT_BUDGET_MS   5000u
#define PHOENIX_IB_SLOT_WAIT_BUDGET_MS  5000u
#define PHOENIX_SYS_IDLE_WAIT_BUDGET_MS 5000u
#define PHOENIX_WAIT_SLICE_MS           2u
#define PHOENIX_SDMA_SPIN_ITERS         40u /* 40 x 5 us = 200 us fast completion poll */
#define PHOENIX_SDMA_SPIN_US            5u
#define PHOENIX_SDMA_WAIT_SLICE_100NS   (-50000LL) /* 5 ms relative event wait */

#define PHOENIX_PAGING_JOB_MAGIC        0x4A505850u /* 'PXPJ' */
#define PHOENIX_PAGING_REC_SDMA           1u
#define PHOENIX_PAGING_REC_SYS            2u
#define PHOENIX_PAGING_REC_MAP_APERTURE   3u
#define PHOENIX_PAGING_REC_UNMAP_APERTURE 4u

typedef struct _PHOENIX_PAGING_JOB_HDR {
    uint32_t Magic;
    uint32_t Kind;
    uint32_t PayloadBytes;
    uint32_t DwordCount;
} PHOENIX_PAGING_JOB_HDR;

typedef struct _PHOENIX_PAGING_SYS_OP {
    uint64_t SrcAddr;  /* physical PA when SrcIsSys != 0, else GPU MC address */
    uint64_t DstAddr;  /* physical PA when DstIsSys != 0, else GPU MC address */
    uint32_t Bytes;    /* 1..PAGE_SIZE (within a single page for sys endpoints) */
    uint32_t Pattern;  /* fill value when IsFill != 0 */
    uint8_t  IsFill;
    uint8_t  SrcIsSys;
    uint8_t  DstIsSys;
    uint8_t  Reserved;
} PHOENIX_PAGING_SYS_OP;

/* Variable-length MAP_APERTURE record header: followed inline by uint64_t PagePas[PageCount].
 * Zero PMDL pointers are retained across BuildPagingBuffer -> worker. */
typedef struct _PHOENIX_PAGING_MAP_APERTURE_HDR {
    uint32_t OffsetInPages;
    uint32_t PageCount;
    uint8_t  CacheCoherent;
    uint8_t  Reserved[7];
} PHOENIX_PAGING_MAP_APERTURE_HDR;

typedef struct _PHOENIX_PAGING_UNMAP_APERTURE_OP {
    uint64_t DummyPagePa;
    uint32_t OffsetInPages;
    uint32_t NumberOfPages;
} PHOENIX_PAGING_UNMAP_APERTURE_OP;

#define PHOENIX_PAGING_MAP_APERTURE_MAX_PAGES \
    ((PHOENIX_PAGING_JOB_MAX_BYTES - (uint32_t)sizeof(PHOENIX_PAGING_JOB_HDR) - \
      (uint32_t)sizeof(PHOENIX_PAGING_MAP_APERTURE_HDR)) / (uint32_t)sizeof(uint64_t))

C_ASSERT((sizeof(PHOENIX_PAGING_JOB_HDR) & 3u) == 0u);
C_ASSERT((sizeof(PHOENIX_PAGING_SYS_OP) & 3u) == 0u);
C_ASSERT((sizeof(PHOENIX_PAGING_MAP_APERTURE_HDR) & 7u) == 0u);
C_ASSERT((sizeof(PHOENIX_PAGING_UNMAP_APERTURE_OP) & 3u) == 0u);
C_ASSERT(PHOENIX_PAGING_MAP_APERTURE_MAX_PAGES > 0u);

typedef struct _PHOENIX_SDMA_IB_SLOT {
    NagiPhxDmaBo Bo;
    uint64_t     LastResetEpoch;
    uint32_t     LastHwSeq;
    BOOLEAN      InUse;
    BOOLEAN      Allocated;
} PHOENIX_SDMA_IB_SLOT;

typedef struct _PHOENIX_PAGING_QUEUE_ITEM {
    UINT     FenceId;
    uint32_t PayloadBytes;
    uint8_t  Payload[PHOENIX_PAGING_JOB_MAX_BYTES];
} PHOENIX_PAGING_QUEUE_ITEM;

typedef struct _PHOENIX_UMD_NODE_SCRATCH {
    struct umd_submit_view View;
    BC250_PHX_SUBMIT_PLAN  Plan;
} PHOENIX_UMD_NODE_SCRATCH;

typedef struct _PHOENIX_LAST_SUBMIT {
    uint32_t Vmid;
    uint32_t IbCount;
    uint64_t VmPdAddr;
    uint64_t Ib0Va;
    uint32_t Ib0Dw;
    UINT     OsFence;
    uint32_t HwSeq;
    BOOLEAN  Valid;
} PHOENIX_LAST_SUBMIT;

typedef struct _PHOENIX_PAGING_STATE {
    BC250_DEVICE      *Device;
    PHOENIX_KMD_STATE *State;

    /* Driver VMID pool: strictly 0x00FAu (VMIDs 1, 3..7; never 0, 2, or MES 8..15). */
    KSPIN_LOCK              VmidLock;
    KEVENT                  VmidRetireEvent;    /* NotificationEvent (multi-waiter, synchronized by VmidLock) */
    KEVENT                  SdmaRetireEvent;    /* SynchronizationEvent (single-waiter under SdmaSubmitMutex) */
    KEVENT                  GfxRetireEvent;     /* SynchronizationEvent (single-waiter under GfxSubmitMutex) */
    KEVENT                  ComputeRetireEvent; /* SynchronizationEvent (single-waiter under ComputeSubmitMutex) */
    KEVENT                  VcnRetireEvent;     /* SynchronizationEvent (single-waiter under VcnSubmitMutex) */
    ULONG                   VmidMembers;
    volatile LONG           QuarantinedVmids; /* Set under BridgeLock, also read under VmidLock. */
    BC250_VMID_TABLE        VmidTable;
    BC250_VMID_HISTORY_RING VmidHistory;

    /* 16-slot circular 4 KiB GTT IB BO pool for SDMA 6.0.1 paging jobs. */
    PHOENIX_SDMA_IB_SLOT SdmaIbPool[PHOENIX_SDMA_IB_POOL_SLOTS];
    ULONG                NextIbSlot;

    /* Dedicated GTT window (up to 64 pages = 256 KiB) owned by the SDMA worker for batched REC_SYS ops. */
    NagiPhxDmaBo SysWindowBo;
    BOOLEAN      SysWindowAllocated;
    ULONG        SysWindowPages;
    ULONGLONG    SysWindowGartBasePage;

    /* Lock-protected 64-slot ring queue feeding the PASSIVE_LEVEL SDMA paging worker. */
    KSPIN_LOCK                QueueLock;
    KEVENT                    WakeEvent;
    KEVENT                    SpaceEvent;
    KEVENT                    DrainEvent;
    BOOLEAN                   Stopping;
    BOOLEAN                   WorkerBusy;
    ULONG                     QueueHead;
    ULONG                     QueueTail;
    ULONG                     QueueCount;
    PHOENIX_PAGING_QUEUE_ITEM Queue[PHOENIX_PAGING_QUEUE_CAPACITY];

    /* Dedicated PASSIVE_LEVEL worker thread + off-stack scratch storage. */
    HANDLE                    WorkerHandle;
    PVOID                     WorkerThreadObj;
    PHOENIX_PAGING_QUEUE_ITEM WorkerJob;
    uint32_t                  WorkerIbDwords[PHOENIX_SDMA_IB_MAX_DWORDS];
    uint64_t                  WorkerAperturePas[PHOENIX_PAGING_MAP_APERTURE_MAX_PAGES];
    PHOENIX_PAGING_SYS_OP     WorkerSysBatch[PHOENIX_SYS_WINDOW_MAX_PAGES];
    uint64_t                  WorkerSysPtes[PHOENIX_SYS_WINDOW_MAX_PAGES];
    BC250_PHX_SUBMIT_PLAN     WorkerPlan;

    /* Per-node off-stack UMD submit scratch (0=GFX, 1=COMPUTE, 2=VCN under node SubmitMutex). */
    PHOENIX_UMD_NODE_SCRATCH  UmdScratch[3];
    /* Last submitted UMD job per node (0=GFX, 1=COMPUTE, 2=VCN; protected by VmidLock). */
    PHOENIX_LAST_SUBMIT       LastSubmit[3];

    /* Per-ring VM-flush & context-control elision state (GfxFlushState under GfxSubmitMutex,
     * ComputeFlushState under ComputeSubmitMutex). EnableVmFlushElide default 1, 0 = force
     * full sync. SystemMtypeUcActive mirrors VidMm->Pte.system_mtype_uc (GFX11 GTT MTYPE_UC). */
    BOOLEAN                   RingVmFlushElideGate;
    BOOLEAN                   SystemMtypeUcActive;
    BC250_VM_FLUSH_RING_STATE GfxFlushState;
    BC250_VM_FLUSH_RING_STATE ComputeFlushState;
    volatile LONG             RingVmFlushes;
    volatile LONG             RingVmFlushesElided;
    volatile LONG             RingCtxSwitchesElided;
    volatile LONG             RingMemSyncsElided;
} PHOENIX_PAGING_STATE;

/* ---- Helpers ----------------------------------------------------------------------------------------------- */

static PHOENIX_KMD_STATE *
PhoenixPagingKmdState(_In_opt_ const BC250_DEVICE *Device)
{
    if (Device == NULL) {
        return NULL;
    }
    return (PHOENIX_KMD_STATE *)Device->PhoenixKmd;
}

static PHOENIX_PAGING_STATE *
PhoenixPagingStateOf(_In_opt_ const BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *state = PhoenixPagingKmdState(Device);
    if (state == NULL) {
        return NULL;
    }
    return (PHOENIX_PAGING_STATE *)state->PagingState;
}

static void
PhoenixPagingSignalVmid(_Inout_ PHOENIX_PAGING_STATE *Pg)
{
    KIRQL oldIrql;

    KeAcquireSpinLock(&Pg->VmidLock, &oldIrql);
    (void)KeSetEvent(&Pg->VmidRetireEvent, IO_NO_INCREMENT, FALSE);
    KeReleaseSpinLock(&Pg->VmidLock, oldIrql);
}

/* DISPATCH_LEVEL-safe helper invoked by PhoenixKmdDpc whenever any node retires a fence
 * or observes an SDMA trap / CP EOP. Pointer lifetime is guaranteed by PhoenixPagingStop
 * detaching State->PagingState atomically and calling KeFlushQueuedDpcs() before free. */
void
PhoenixPagingSignalRetire(_Inout_ PHOENIX_KMD_STATE *State, ULONG NodeMask)
{
    PHOENIX_PAGING_STATE *pg;

    if (State == NULL || NodeMask == 0u) {
        return;
    }
    pg = (PHOENIX_PAGING_STATE *)InterlockedCompareExchangePointer(&State->PagingState, NULL, NULL);
    if (pg == NULL) {
        return;
    }
    if ((NodeMask & PHOENIX_RETIRE_SDMA) != 0u) {
        (void)KeSetEvent(&pg->SdmaRetireEvent, IO_NO_INCREMENT, FALSE);
    }
    if ((NodeMask & PHOENIX_RETIRE_GFX) != 0u) {
        (void)KeSetEvent(&pg->GfxRetireEvent, IO_NO_INCREMENT, FALSE);
    }
    if ((NodeMask & PHOENIX_RETIRE_COMPUTE) != 0u) {
        (void)KeSetEvent(&pg->ComputeRetireEvent, IO_NO_INCREMENT, FALSE);
    }
    if ((NodeMask & PHOENIX_RETIRE_VCN) != 0u) {
        (void)KeSetEvent(&pg->VcnRetireEvent, IO_NO_INCREMENT, FALSE);
    }
    if ((NodeMask & (PHOENIX_RETIRE_GFX | PHOENIX_RETIRE_COMPUTE | PHOENIX_RETIRE_VCN)) != 0u) {
        PhoenixPagingSignalVmid(pg);
    }
}

static __inline ULONG
PhoenixUmdNodeSlot(UINT NodeOrdinal)
{
    if (NodeOrdinal == BC250_PHX_NODE_COMPUTE) {
        return 1u;
    }
    if (NodeOrdinal == BC250_PHX_NODE_VCN) {
        return 2u;
    }
    return 0u;
}

static __inline PKEVENT
PhoenixNodeRetireEvent(_Inout_ PHOENIX_PAGING_STATE *Pg, UINT NodeOrdinal)
{
    if (NodeOrdinal == BC250_PHX_NODE_VCN) {
        return &Pg->VcnRetireEvent;
    }
    if (NodeOrdinal == BC250_PHX_NODE_COMPUTE) {
        return &Pg->ComputeRetireEvent;
    }
    if (NodeOrdinal == BC250_PHX_NODE_PAGING) {
        return &Pg->SdmaRetireEvent;
    }
    return &Pg->GfxRetireEvent;
}

static __inline PKMUTEX
PhoenixNodeSubmitMutex(_Inout_ PHOENIX_KMD_STATE *State, UINT NodeOrdinal)
{
    if (NodeOrdinal == BC250_PHX_NODE_VCN) {
        return &State->VcnSubmitMutex;
    }
    if (NodeOrdinal == BC250_PHX_NODE_COMPUTE) {
        return &State->ComputeSubmitMutex;
    }
    if (NodeOrdinal == BC250_PHX_NODE_PAGING) {
        return &State->SdmaSubmitMutex;
    }
    return &State->GfxSubmitMutex;
}

/* DISPATCH_LEVEL-safe stop check for PhoenixKmdDpc burst re-queueing. */
BOOLEAN
PhoenixPagingIsStopping(_Inout_ PHOENIX_KMD_STATE *State)
{
    PHOENIX_PAGING_STATE *pg;

    if (State == NULL) {
        return TRUE;
    }
    pg = (PHOENIX_PAGING_STATE *)InterlockedCompareExchangePointer(&State->PagingState, NULL, NULL);
    if (pg == NULL) {
        return FALSE;
    }
    return pg->Stopping ? TRUE : FALSE;
}

void
PhoenixBridgeHoldCompletionsLocked(_Inout_ PHOENIX_KMD_STATE *State,
                                   _In_reads_(Count) const BC250_PHX_COMPLETION_EVENT *Events,
                                   ULONG Count)
{
    ULONG i;

    if (State == NULL || Events == NULL) {
        return;
    }
    for (i = 0u; i < Count; i++) {
        if (Events[i].NodeId < BC250_PHX_IRQ_QUEUE_COUNT) {
            State->UnreportedCompletions[Events[i].NodeId]++;
        }
    }
}

void
PhoenixBridgeHoldNodeCompletionLocked(_Inout_ PHOENIX_KMD_STATE *State,
                                      UINT NodeOrdinal,
                                      ULONG Count)
{
    if (State == NULL || NodeOrdinal >= BC250_PHX_IRQ_QUEUE_COUNT || Count == 0u) {
        return;
    }
    State->UnreportedCompletions[NodeOrdinal] += Count;
}

void
PhoenixBridgeReleaseCompletions(_Inout_ BC250_DEVICE *Device,
                                _Inout_ PHOENIX_KMD_STATE *State,
                                _In_reads_(Count) const BC250_PHX_COMPLETION_EVENT *Events,
                                ULONG Count)
{
    KIRQL oldIrql;
    ULONG zeroMask = 0u;
    ULONG i;

    if (State == NULL || Events == NULL || Count == 0u) {
        return;
    }
    KeAcquireSpinLock(&State->BridgeLock, &oldIrql);
    for (i = 0u; i < Count; i++) {
        uint32_t node = Events[i].NodeId;
        if (node < BC250_PHX_IRQ_QUEUE_COUNT && State->UnreportedCompletions[node] > 0u) {
            State->UnreportedCompletions[node]--;
            if (State->UnreportedCompletions[node] == 0u) {
                zeroMask |= (1u << node);
            }
        }
    }
    KeReleaseSpinLock(&State->BridgeLock, oldIrql);

    if (zeroMask != 0u && Device != NULL) {
        WddmKickPhoenixPendingReports(Device, zeroMask);
    }
}

void
PhoenixBridgeReleaseNodeCompletion(_Inout_ BC250_DEVICE *Device,
                                   _Inout_ PHOENIX_KMD_STATE *State,
                                   UINT NodeOrdinal,
                                   ULONG Count)
{
    KIRQL oldIrql;
    ULONG zeroMask = 0u;

    if (State == NULL || NodeOrdinal >= BC250_PHX_IRQ_QUEUE_COUNT || Count == 0u) {
        return;
    }
    KeAcquireSpinLock(&State->BridgeLock, &oldIrql);
    if (State->UnreportedCompletions[NodeOrdinal] > Count) {
        State->UnreportedCompletions[NodeOrdinal] -= Count;
    } else if (State->UnreportedCompletions[NodeOrdinal] > 0u) {
        State->UnreportedCompletions[NodeOrdinal] = 0u;
        zeroMask = (1u << NodeOrdinal);
    }
    KeReleaseSpinLock(&State->BridgeLock, oldIrql);

    if (zeroMask != 0u && Device != NULL) {
        WddmKickPhoenixPendingReports(Device, zeroMask);
    }
}

static void
PhoenixPagingReportBatch(_Inout_ BC250_DEVICE *Device,
                         _Inout_ PHOENIX_KMD_STATE *State,
                         _In_reads_(Count) const BC250_PHX_COMPLETION_EVENT *Events,
                         ULONG Count)
{
    ULONG i;
    for (i = 0u; i < Count; i++) {
        HipJournalComplete(Events[i].HipJournalId);
        WddmRecordPhoenixCompletion(Device,
                                    Events[i].NodeId,
                                    Events[i].SubmissionFenceId,
                                    TRUE);
    }
    PhoenixBridgeReleaseCompletions(Device, State, Events, Count);
}

/* Drain ready completions from NodeBridges[NodeOrdinal] in small 8-event stack batches.
 * Caller must NOT hold BridgeLock or any submission mutex. */
static ULONG
PhoenixPagingDrainBridge(_Inout_ BC250_DEVICE *Device,
                         _Inout_ PHOENIX_KMD_STATE *State,
                         UINT NodeOrdinal)
{
    BC250_PHX_COMPLETION_EVENT batch[PHOENIX_EARLY_BATCH_MAX];
    ULONG totalReported = 0u;
    uint32_t queueType = 0u;
    uint32_t obsComp = 0u;

    if (Bc250PhxWddmNodeToQueueType(NodeOrdinal, &queueType) != BC250_PHX_SUBIB_OK) {
        return 0u;
    }
    if (State->Adapter != NULL) {
        (void)nagi_phx_queue_read_fence(State->Adapter, queueType, &obsComp, NULL);
    }

    for (;;) {
        KIRQL oldIrql;
        unsigned int count = 0u;
        BC250_PHX_BRIDGE_STATUS st;

        KeAcquireSpinLock(&State->BridgeLock, &oldIrql);
        if (State->BridgeResetFrozen[NodeOrdinal]) {
            KeReleaseSpinLock(&State->BridgeLock, oldIrql);
            break;
        }
        if (obsComp != 0u) {
            st = Bc250PhxBridgeObserveIrq(&State->NodeBridges[NodeOrdinal],
                                          State->NodeBridges[NodeOrdinal].AdapterId,
                                          NodeOrdinal,
                                          State->NodeBridges[NodeOrdinal].ResetEpoch,
                                          obsComp,
                                          batch,
                                          PHOENIX_EARLY_BATCH_MAX,
                                          &count);
            if (st == BC250_PHX_BRIDGE_STALE) {
                st = Bc250PhxBridgeDrain(&State->NodeBridges[NodeOrdinal],
                                         batch,
                                         PHOENIX_EARLY_BATCH_MAX,
                                         &count);
            }
            obsComp = 0u;
        } else {
            st = Bc250PhxBridgeDrain(&State->NodeBridges[NodeOrdinal],
                                     batch,
                                     PHOENIX_EARLY_BATCH_MAX,
                                     &count);
        }
        if (count > 0u) {
            if (NodeOrdinal == BC250_PHX_NODE_PAGING) {
                (void)VidMmBumpPteGen(Device);
            }
            PhoenixBridgeHoldCompletionsLocked(State, batch, count);
        }
        KeReleaseSpinLock(&State->BridgeLock, oldIrql);

        if (count > 0u) {
            PhoenixPagingReportBatch(Device, State, batch, count);
            totalReported += count;
        }
        if (st != BC250_PHX_BRIDGE_MORE_DATA || count == 0u) {
            break;
        }
    }
    return totalReported;
}

static void
PhoenixPagingRecordLastSubmit(_Inout_ PHOENIX_PAGING_STATE *Pg,
                              UINT NodeOrdinal,
                              _In_ const BC250_PHX_SUBMIT_PLAN *Plan,
                              UINT OsFenceId,
                              uint32_t HwSeq)
{
    ULONG idx;
    KIRQL oldIrql;

    if (Pg == NULL || Plan == NULL ||
        (NodeOrdinal != BC250_PHX_NODE_GFX &&
         NodeOrdinal != BC250_PHX_NODE_COMPUTE &&
         NodeOrdinal != BC250_PHX_NODE_VCN))
    {
        return;
    }
    idx = PhoenixUmdNodeSlot(NodeOrdinal);

    KeAcquireSpinLock(&Pg->VmidLock, &oldIrql);
    Pg->LastSubmit[idx].Vmid = Plan->Vmid;
    Pg->LastSubmit[idx].VmPdAddr = Plan->VmPdAddr;
    Pg->LastSubmit[idx].IbCount = Plan->IbCount;
    Pg->LastSubmit[idx].Ib0Va = (Plan->IbCount > 0u) ? Plan->Ibs[0].gpu_mc_addr : 0ULL;
    Pg->LastSubmit[idx].Ib0Dw = (Plan->IbCount > 0u) ? Plan->Ibs[0].length_dw : 0u;
    Pg->LastSubmit[idx].OsFence = OsFenceId;
    Pg->LastSubmit[idx].HwSeq = HwSeq;
    Pg->LastSubmit[idx].Valid = TRUE;
    KeReleaseSpinLock(&Pg->VmidLock, oldIrql);
}

/* Pre-reset hang snapshot (<= DISPATCH_LEVEL, ZERO GC MMIO): logs last submitted UMD job
 * for GFX/COMPUTE plus nagi_phx_queue_read_diag() and nagi_phx_get_status(). */
void
PhoenixPagingLogHangDiag(_In_ BC250_DEVICE *Device,
                         UINT NodeOrdinal,
                         _In_z_ const char *Tag)
{
    PHOENIX_KMD_STATE *state;
    PHOENIX_PAGING_STATE *pg;
    uint32_t queueType = 0u;
    NagiPhxQueueDiag diag;
    NagiPhxStatus st;
    int diagRc;
    int stRc;
    const char *tagStr = (Tag != NULL) ? Tag : "?";

    state = PhoenixPagingKmdState(Device);
    if (state == NULL || state->Adapter == NULL) {
        return;
    }
    if (Bc250PhxWddmNodeToQueueType(NodeOrdinal, &queueType) != BC250_PHX_SUBIB_OK) {
        return;
    }

    RtlZeroMemory(&diag, sizeof(diag));
    RtlZeroMemory(&st, sizeof(st));
    diagRc = nagi_phx_queue_read_diag(state->Adapter, queueType, &diag);
    stRc = nagi_phx_get_status(state->Adapter, &st);

    GuardLog("phx: hang[%s] n=%u q=%u drc=%d r=%llu w=%llu wb=%u/%u eop=%u cpf=%u vmf=%u ih=%u/%u",
             tagStr, NodeOrdinal, queueType, diagRc,
             (ULONGLONG)diag.rptr, (ULONGLONG)diag.wptr,
             diag.completed_seq, diag.submitted_seq,
             diag.eop_irq_count, diag.cp_fault_count, diag.vm_fault_count,
             diag.ih_rptr, diag.ih_wptr);
    GuardLog("phx: hang[%s] st rc=%d start=%u trap=%u(%u) pwr=%u err=%d/%d rebind=%u",
             tagStr, stRc,
             (ULONG)(st.started ? 1u : 0u),
             (ULONG)(st.trapped ? 1u : 0u),
             st.trap_count,
             (ULONG)st.gfx_power_state,
             st.first_error, st.last_error,
             (ULONG)(st.same_boot_rebind_forbidden ? 1u : 0u));

    pg = (PHOENIX_PAGING_STATE *)InterlockedCompareExchangePointer(&state->PagingState, NULL, NULL);
    if (pg != NULL &&
        (NodeOrdinal == BC250_PHX_NODE_GFX ||
         NodeOrdinal == BC250_PHX_NODE_COMPUTE ||
         NodeOrdinal == BC250_PHX_NODE_VCN))
    {
        PHOENIX_LAST_SUBMIT last;
        ULONG idx = PhoenixUmdNodeSlot(NodeOrdinal);
        KIRQL oldIrql;

        KeAcquireSpinLock(&pg->VmidLock, &oldIrql);
        last = pg->LastSubmit[idx];
        KeReleaseSpinLock(&pg->VmidLock, oldIrql);

        if (last.Valid) {
            GuardLog("phx: hang[%s] last n=%u vmid=%u pd=0x%llX ib0=0x%llX dw=%u cnt=%u f=%u seq=%u",
                     tagStr, NodeOrdinal, last.Vmid, (ULONGLONG)last.VmPdAddr,
                     (ULONGLONG)last.Ib0Va, last.Ib0Dw, last.IbCount,
                     last.OsFence, last.HwSeq);
        }
    }
}

/* DISPATCH_LEVEL-safe node busy query for WddmPublishReports preemption gate.
 * Lock order: caller may hold wddm->Lock; acquires only QueueLock and BridgeLock (never reversed).
 * Check QueueLock BEFORE BridgeLock so a paging job handing off from WorkerBusy to NodeBridges[1]
 * can never slip between the two checks, and include UnreportedCompletions[NodeOrdinal] so a
 * retired job popped from NodeBridges[n] cannot allow DMA_PREEMPTED(N-1) before DMA_COMPLETED(N). */
BOOLEAN
PhoenixKmdNodeBusy(_In_ BC250_DEVICE *Device, _In_ ULONG NodeOrdinal)
{
    PHOENIX_KMD_STATE *state;
    PHOENIX_PAGING_STATE *pg;
    KIRQL oldIrql;
    BOOLEAN busy = FALSE;

    if (Device == NULL || NodeOrdinal >= BC250_PHX_IRQ_QUEUE_COUNT) {
        return FALSE;
    }
    state = PhoenixPagingKmdState(Device);
    if (state == NULL) {
        return FALSE;
    }
    pg = (PHOENIX_PAGING_STATE *)InterlockedCompareExchangePointer(&state->PagingState, NULL, NULL);

    if (NodeOrdinal == BC250_PHX_NODE_PAGING && pg != NULL) {
        KeAcquireSpinLock(&pg->QueueLock, &oldIrql);
        if (pg->QueueCount != 0u || pg->WorkerBusy) {
            busy = TRUE;
        }
        KeReleaseSpinLock(&pg->QueueLock, oldIrql);
    }

    if (!busy) {
        KeAcquireSpinLock(&state->BridgeLock, &oldIrql);
        if (state->NodeBridges[NodeOrdinal].Pending.Count != 0u ||
            state->NodeBridges[NodeOrdinal].ReservedCount != 0u ||
            state->NodeBridges[NodeOrdinal].DeferredValid != 0 ||
            state->UnreportedCompletions[NodeOrdinal] != 0u ||
            state->BridgeResetFrozen[NodeOrdinal])
        {
            busy = TRUE;
        }
        KeReleaseSpinLock(&state->BridgeLock, oldIrql);
    }
    return busy;
}

BOOLEAN
PhoenixKmdNodeUnreported(_In_ BC250_DEVICE *Device, _In_ ULONG NodeOrdinal)
{
    PHOENIX_KMD_STATE *state;
    KIRQL oldIrql;
    BOOLEAN pending = FALSE;

    if (Device == NULL || NodeOrdinal >= BC250_PHX_IRQ_QUEUE_COUNT) {
        return FALSE;
    }
    state = PhoenixPagingKmdState(Device);
    if (state == NULL) {
        return FALSE;
    }
    KeAcquireSpinLock(&state->BridgeLock, &oldIrql);
    pending = (state->UnreportedCompletions[NodeOrdinal] != 0u) ? TRUE : FALSE;
    KeReleaseSpinLock(&state->BridgeLock, oldIrql);
    return pending;
}

/* Atomically verify UnreportedCompletions[NodeOrdinal] == 0 and latch BridgeResetFrozen[NodeOrdinal]
 * under BridgeLock while caller holds wddm->Lock (acyclic lock order: wddm->Lock -> BridgeLock).
 * Closes the window where PhoenixKmdDpc could drain & silently drop late completions between
 * WddmPhoenixResetBegin (ResetActive = 1) and Bc250PhxBridgeResetEpoch. */
BOOLEAN
PhoenixKmdTryFreezeForReset(_Inout_ BC250_DEVICE *Device, _In_ ULONG NodeOrdinal)
{
    PHOENIX_KMD_STATE *state;
    KIRQL oldIrql;
    BOOLEAN frozen = FALSE;

    if (Device == NULL || NodeOrdinal >= BC250_PHX_IRQ_QUEUE_COUNT) {
        return FALSE;
    }
    state = PhoenixPagingKmdState(Device);
    if (state == NULL) {
        return TRUE;
    }
    KeAcquireSpinLock(&state->BridgeLock, &oldIrql);
    if (!state->BridgeResetFrozen[NodeOrdinal] &&
        state->NodeBridges[NodeOrdinal].ReservedCount == 0u &&
        state->UnreportedCompletions[NodeOrdinal] == 0u) {
        state->BridgeResetFrozen[NodeOrdinal] = TRUE;
        frozen = TRUE;
    }
    KeReleaseSpinLock(&state->BridgeLock, oldIrql);
    return frozen;
}

void
PhoenixKmdUnfreezeReset(_Inout_ BC250_DEVICE *Device, _In_ ULONG NodeOrdinal)
{
    PHOENIX_KMD_STATE *state;
    KIRQL oldIrql;

    if (Device == NULL || NodeOrdinal >= BC250_PHX_IRQ_QUEUE_COUNT) {
        return;
    }
    state = PhoenixPagingKmdState(Device);
    if (state == NULL) {
        return;
    }
    KeAcquireSpinLock(&state->BridgeLock, &oldIrql);
    state->BridgeResetFrozen[NodeOrdinal] = FALSE;
    KeReleaseSpinLock(&state->BridgeLock, oldIrql);
}

/* Check whether any Phoenix SDMA paging job is queued, executing in the worker, or in flight on SDMA HW.
 * Lock order: QueueLock -> BridgeLock (identical to PhoenixKmdNodeBusy; acyclic under Gfx/ComputeSubmitMutex). */
static BOOLEAN
PhoenixPagingIsInFlight(_In_ PHOENIX_KMD_STATE *State,
                        _In_ PHOENIX_PAGING_STATE *Pg)
{
    KIRQL oldIrql;
    BOOLEAN inFlight = FALSE;

    KeAcquireSpinLock(&Pg->QueueLock, &oldIrql);
    if (Pg->QueueCount != 0u || Pg->WorkerBusy) {
        inFlight = TRUE;
    }
    KeReleaseSpinLock(&Pg->QueueLock, oldIrql);

    if (!inFlight) {
        KeAcquireSpinLock(&State->BridgeLock, &oldIrql);
        if (State->NodeBridges[BC250_PHX_NODE_PAGING].Pending.Count != 0u ||
            State->NodeBridges[BC250_PHX_NODE_PAGING].ReservedCount != 0u)
        {
            inFlight = TRUE;
        }
        KeReleaseSpinLock(&State->BridgeLock, oldIrql);
    }
    if (!inFlight && State->Adapter != NULL) {
        uint32_t sdmaComp = 0u;
        uint32_t sdmaSub = 0u;
        if (nagi_phx_queue_read_fence(State->Adapter, NAGI_PHX_QUEUE_SDMA, &sdmaComp, &sdmaSub) != NAGI_PHX_OK ||
            sdmaComp != sdmaSub)
        {
            inFlight = TRUE;
        }
    }
    return inFlight;
}

/* ---- VMID Pool Management (0x00FAu = VMIDs 1, 3..7) -------------------------------------------------------- */

static NTSTATUS
PhoenixPagingVmidAcquire(_Inout_ PHOENIX_KMD_STATE *State,
                         _Inout_ PHOENIX_PAGING_STATE *Pg,
                         ULONGLONG RootPhysical,
                         _Out_ uint32_t *OutVmid,
                         _Out_ BOOLEAN *OutClaimed,
                         _Out_ ULONGLONG *OutClaimGen)
{
    ULONGLONG startTicks;
    ULONGLONG budgetTicks = (ULONGLONG)PHOENIX_VMID_WAIT_BUDGET_MS * 10000ULL;

    *OutVmid = 0u;
    *OutClaimed = TRUE;
    *OutClaimGen = 0ULL;
    if (RootPhysical == 0ULL || State->Adapter == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    startTicks = KeQueryInterruptTime();
    for (;;) {
        uint32_t obsGfx = 0u;
        uint32_t obsCompute = 0u;
        uint32_t obsVcn = 0u;
        KIRQL oldIrql;
        unsigned vmid;
        ULONG eligible;
        int claim = 0;

        if (Pg->Stopping) {
            return STATUS_DEVICE_NOT_READY;
        }
        (void)nagi_phx_queue_read_fence(State->Adapter, NAGI_PHX_QUEUE_GFX, &obsGfx, NULL);
        (void)nagi_phx_queue_read_fence(State->Adapter, NAGI_PHX_QUEUE_COMPUTE, &obsCompute, NULL);
        if (State->VcnLive) {
            (void)nagi_phx_queue_read_fence(State->Adapter, NAGI_PHX_QUEUE_VCN, &obsVcn, NULL);
        }

        KeAcquireSpinLock(&Pg->VmidLock, &oldIrql);
        Bc250VmidSweepEx(&Pg->VmidTable, obsGfx, obsCompute, obsVcn);
        eligible = Pg->VmidMembers & ~(ULONG)ReadAcquire(&Pg->QuarantinedVmids);
        vmid = Bc250VmidChooseEx(&Pg->VmidTable, eligible, RootPhysical,
                                 obsGfx, obsCompute, obsVcn, &claim);
        if (vmid != BC250_VMID_NONE &&
            Bc250PhxVmidAllowedForUmd(vmid, eligible) &&
            Bc250VmidMayProgramEx(&Pg->VmidTable, vmid, RootPhysical, obsGfx, obsCompute, obsVcn))
        {
            ULONGLONG claimGen;
            if (claim) {
                Bc250VmidClaim(&Pg->VmidTable, &Pg->VmidHistory, vmid, RootPhysical);
            }
            claimGen = Pg->VmidTable.ClaimGen[vmid];
            Bc250VmidBeginSubmit(&Pg->VmidTable, vmid);
            KeReleaseSpinLock(&Pg->VmidLock, oldIrql);
            *OutVmid = (uint32_t)vmid;
            *OutClaimed = claim ? TRUE : FALSE;
            *OutClaimGen = claimGen;
            return STATUS_SUCCESS;
        }
        KeClearEvent(&Pg->VmidRetireEvent);
        KeReleaseSpinLock(&Pg->VmidLock, oldIrql);

        if ((KeQueryInterruptTime() - startTicks) >= budgetTicks) {
            return STATUS_DEVICE_BUSY;
        }
        {
            LARGE_INTEGER timeout;
            timeout.QuadPart = -((LONGLONG)PHOENIX_WAIT_SLICE_MS * 10000LL);
            (void)KeWaitForSingleObject(&Pg->VmidRetireEvent,
                                        Executive,
                                        KernelMode,
                                        FALSE,
                                        &timeout);
        }
    }
}

static void
PhoenixPagingVmidReleaseAbort(_Inout_ PHOENIX_PAGING_STATE *Pg, uint32_t Vmid)
{
    KIRQL oldIrql;

    KeAcquireSpinLock(&Pg->VmidLock, &oldIrql);
    Bc250VmidEndSubmit(&Pg->VmidTable, Vmid);
    KeSetEvent(&Pg->VmidRetireEvent, IO_NO_INCREMENT, FALSE);
    KeReleaseSpinLock(&Pg->VmidLock, oldIrql);
}

static void
PhoenixPagingVmidRecordSubmitted(_Inout_ PHOENIX_PAGING_STATE *Pg,
                                 UINT NodeOrdinal,
                                 uint32_t Vmid,
                                 uint32_t HwSeq)
{
    KIRQL oldIrql;
    ULONG pid = (ULONG)(ULONG_PTR)PsGetCurrentProcessId();

    KeAcquireSpinLock(&Pg->VmidLock, &oldIrql);
    if (NodeOrdinal == BC250_PHX_NODE_VCN) {
        Bc250VmidSubmittedVcn(&Pg->VmidTable, Vmid, HwSeq, pid);
    } else if (NodeOrdinal == BC250_PHX_NODE_COMPUTE) {
        Bc250VmidSubmittedCompute(&Pg->VmidTable, Vmid, HwSeq, pid);
    } else {
        Bc250VmidSubmitted(&Pg->VmidTable, Vmid, HwSeq, pid);
    }
    Bc250VmidEndSubmit(&Pg->VmidTable, Vmid);
    KeReleaseSpinLock(&Pg->VmidLock, oldIrql);
}

/* ---- SDMA 6.0.1 IB Pool & Worker Submission (PASSIVE_LEVEL under SdmaSubmitMutex) -------------------------- */

static BOOLEAN
PhoenixSdmaSlotIsFree(_In_ const PHOENIX_SDMA_IB_SLOT *Slot,
                      uint64_t CurEpoch,
                      uint32_t ObsCompSeq)
{
    if (!Slot->Allocated) {
        return FALSE;
    }
    if (!Slot->InUse || Slot->LastHwSeq == 0u || Slot->LastResetEpoch != CurEpoch) {
        return TRUE;
    }
    if (ObsCompSeq != 0u && Bc250PhxBridgeSeqReached(ObsCompSeq, Slot->LastHwSeq)) {
        return TRUE;
    }
    return FALSE;
}

static NTSTATUS
PhoenixSdmaAcquireIbSlot(_Inout_ PHOENIX_KMD_STATE *State,
                         _Inout_ PHOENIX_PAGING_STATE *Pg,
                         _Out_ ULONG *OutSlotIndex)
{
    ULONG spin = 0u;
    BOOLEAN waitStarted = FALSE;
    ULONGLONG startTicks = 0ULL;
    ULONGLONG budgetTicks = (ULONGLONG)PHOENIX_IB_SLOT_WAIT_BUDGET_MS * 10000ULL;

    *OutSlotIndex = 0u;
    for (;;) {
        uint32_t hwComp = 0u;
        uint32_t bridgeObs = 0u;
        uint64_t curEpoch = 0ULL;
        uint32_t effectiveObs;
        KIRQL oldIrql;
        ULONG i;

        if (Pg->Stopping || State->Adapter == NULL) {
            return STATUS_DEVICE_NOT_READY;
        }
        (void)nagi_phx_queue_read_fence(State->Adapter, NAGI_PHX_QUEUE_SDMA, &hwComp, NULL);

        KeAcquireSpinLock(&State->BridgeLock, &oldIrql);
        curEpoch = State->NodeBridges[BC250_PHX_NODE_PAGING].ResetEpoch;
        if (State->NodeBridges[BC250_PHX_NODE_PAGING].EarlyObservedValid) {
            bridgeObs = State->NodeBridges[BC250_PHX_NODE_PAGING].EarlyObservedSeq;
        }
        KeReleaseSpinLock(&State->BridgeLock, oldIrql);

        effectiveObs = hwComp;
        if (bridgeObs != 0u &&
            (effectiveObs == 0u || Bc250PhxBridgeSeqReached(bridgeObs, effectiveObs)))
        {
            effectiveObs = bridgeObs;
        }

        for (i = 0u; i < PHOENIX_SDMA_IB_POOL_SLOTS; i++) {
            ULONG idx = (Pg->NextIbSlot + i) % PHOENIX_SDMA_IB_POOL_SLOTS;
            if (PhoenixSdmaSlotIsFree(&Pg->SdmaIbPool[idx], curEpoch, effectiveObs)) {
                Pg->NextIbSlot = (idx + 1u) % PHOENIX_SDMA_IB_POOL_SLOTS;
                *OutSlotIndex = idx;
                return STATUS_SUCCESS;
            }
        }

        if (spin < PHOENIX_SDMA_SPIN_ITERS) {
            KeStallExecutionProcessor(PHOENIX_SDMA_SPIN_US);
            spin++;
            continue;
        }
        if (!waitStarted) {
            startTicks = KeQueryInterruptTime();
            waitStarted = TRUE;
        } else if ((KeQueryInterruptTime() - startTicks) >= budgetTicks) {
            return STATUS_IO_TIMEOUT;
        }
        {
            LARGE_INTEGER wait5ms;
            wait5ms.QuadPart = PHOENIX_SDMA_WAIT_SLICE_100NS;
            (void)KeWaitForSingleObject(&Pg->SdmaRetireEvent,
                                        Executive,
                                        KernelMode,
                                        FALSE,
                                        &wait5ms);
        }
    }
}

static NTSTATUS
PhoenixSdmaWaitIdleLocked(_Inout_ PHOENIX_KMD_STATE *State,
                          _Inout_ PHOENIX_PAGING_STATE *Pg)
{
    ULONG spin;
    ULONGLONG startTicks;
    ULONGLONG budgetTicks = (ULONGLONG)PHOENIX_SYS_IDLE_WAIT_BUDGET_MS * 10000ULL;

    /* Fast spin-poll up to ~200 us (40 x 5 us) so typical 4 KiB-256 KiB SDMA ops
     * retire immediately without sleeping for a 15.625 ms Windows timer tick. */
    for (spin = 0u; spin <= PHOENIX_SDMA_SPIN_ITERS; spin++) {
        uint32_t comp = 0u;
        uint32_t sub = 0u;
        int rc;

        if (Pg->Stopping || State->Adapter == NULL) {
            return STATUS_DEVICE_NOT_READY;
        }
        rc = nagi_phx_queue_read_fence(State->Adapter, NAGI_PHX_QUEUE_SDMA, &comp, &sub);
        if (rc != NAGI_PHX_OK) {
            return (NTSTATUS)Bc250PhxErrorToNtStatus(rc);
        }
        if (comp == sub) {
            return STATUS_SUCCESS;
        }
        if (spin < PHOENIX_SDMA_SPIN_ITERS) {
            KeStallExecutionProcessor(PHOENIX_SDMA_SPIN_US);
        }
    }

    startTicks = KeQueryInterruptTime();
    for (;;) {
        LARGE_INTEGER wait5ms;
        uint32_t comp = 0u;
        uint32_t sub = 0u;
        int rc;

        wait5ms.QuadPart = PHOENIX_SDMA_WAIT_SLICE_100NS;
        (void)KeWaitForSingleObject(&Pg->SdmaRetireEvent,
                                    Executive,
                                    KernelMode,
                                    FALSE,
                                    &wait5ms);

        if (Pg->Stopping || State->Adapter == NULL) {
            return STATUS_DEVICE_NOT_READY;
        }
        rc = nagi_phx_queue_read_fence(State->Adapter, NAGI_PHX_QUEUE_SDMA, &comp, &sub);
        if (rc != NAGI_PHX_OK) {
            return (NTSTATUS)Bc250PhxErrorToNtStatus(rc);
        }
        if (comp == sub) {
            return STATUS_SUCCESS;
        }
        if ((KeQueryInterruptTime() - startTicks) >= budgetTicks) {
            return STATUS_IO_TIMEOUT;
        }
    }
}

/* Submit Pg->WorkerIbDwords[0..IbDwords-1] on NAGI_PHX_QUEUE_SDMA using a free GTT IB slot.
 * Caller holds State->SdmaSubmitMutex at PASSIVE_LEVEL. Early completions are appended to
 * OutEarlyEvents[0..*InOutEarlyCount-1] for reporting after SdmaSubmitMutex is released. */
static NTSTATUS
PhoenixSdmaSubmitWorkerIbLocked(_Inout_ PHOENIX_KMD_STATE *State,
                                _Inout_ PHOENIX_PAGING_STATE *Pg,
                                uint32_t IbDwords,
                                BOOLEAN IsSelfTest,
                                UINT OsFenceId,
                                _Out_writes_(MaxEarly) BC250_PHX_COMPLETION_EVENT *OutEarly,
                                ULONG MaxEarly,
                                _Inout_ ULONG *InOutEarlyCount)
{
    ULONG slotIdx = 0u;
    PHOENIX_SDMA_IB_SLOT *slot;
    uint32_t paddedDw;
    uint32_t i;
    int rc;
    NTSTATUS status;
    BC250_PHX_SUBMIT_TICKET ticket;
    uint64_t resetEpoch = 0ULL;
    uint32_t hwSeq = 0u;
    ULONG spin = 0u;
    BOOLEAN waitStarted = FALSE;
    ULONGLONG startTicks = 0ULL;
    ULONGLONG budgetTicks = (ULONGLONG)PHOENIX_BRIDGE_WAIT_BUDGET_MS * 10000ULL;
    KIRQL oldIrql;

    if (IbDwords == 0u || IbDwords > PHOENIX_SDMA_IB_USABLE_DWORDS) {
        return STATUS_INVALID_PARAMETER;
    }
    paddedDw = (IbDwords + (PHX_SDMA6_IB_ALIGN_DW - 1u)) & ~(PHX_SDMA6_IB_ALIGN_DW - 1u);
    if (paddedDw > PHOENIX_SDMA_IB_MAX_DWORDS) {
        return STATUS_INVALID_PARAMETER;
    }
    for (i = IbDwords; i < paddedDw; i++) {
        Pg->WorkerIbDwords[i] = PHX_SDMA6_OP_NOP;
    }

    status = PhoenixSdmaAcquireIbSlot(State, Pg, &slotIdx);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    slot = &Pg->SdmaIbPool[slotIdx];
    RtlCopyMemory(slot->Bo.cpu_va, Pg->WorkerIbDwords, (SIZE_T)paddedDw * sizeof(uint32_t));
    KeMemoryBarrier();

    rc = Bc250PhxPrepareKernelSdmaIb(slot->Bo.gpu_mc_addr,
                                     paddedDw * (uint32_t)sizeof(uint32_t),
                                     0u,
                                     BC250_PHX_DRIVER_VMID_MASK_DEFAULT,
                                     0ULL,
                                     BC250_PHX_PD_DOMAIN_NONE,
                                     44u,
                                     &Pg->WorkerPlan);
    if (rc != BC250_PHX_SUBIB_OK) {
        return STATUS_INVALID_PARAMETER;
    }

    RtlZeroMemory(&ticket, sizeof(ticket));
    for (;;) {
        BC250_PHX_BRIDGE_STATUS bst;

        if (Pg->Stopping) {
            return STATUS_DEVICE_NOT_READY;
        }
        KeAcquireSpinLock(&State->BridgeLock, &oldIrql);
        bst = Bc250PhxBridgeReserve(&State->NodeBridges[BC250_PHX_NODE_PAGING],
                                    IsSelfTest ? 1 : 0,
                                    &ticket);
        resetEpoch = State->NodeBridges[BC250_PHX_NODE_PAGING].ResetEpoch;
        KeReleaseSpinLock(&State->BridgeLock, oldIrql);

        if (bst == BC250_PHX_BRIDGE_OK) {
            break;
        }
        if (bst != BC250_PHX_BRIDGE_FULL) {
            return STATUS_DEVICE_BUSY;
        }
        {
            uint32_t obsComp = 0u;
            unsigned int drained = 0u;
            ULONG space = (*InOutEarlyCount < MaxEarly) ? (MaxEarly - *InOutEarlyCount) : 0u;

            if (State->Adapter != NULL) {
                (void)nagi_phx_queue_read_fence(State->Adapter, NAGI_PHX_QUEUE_SDMA, &obsComp, NULL);
            }
            if (obsComp != 0u) {
                KeAcquireSpinLock(&State->BridgeLock, &oldIrql);
                (void)Bc250PhxBridgeObserveIrq(&State->NodeBridges[BC250_PHX_NODE_PAGING],
                                               State->NodeBridges[BC250_PHX_NODE_PAGING].AdapterId,
                                               BC250_PHX_NODE_PAGING,
                                               State->NodeBridges[BC250_PHX_NODE_PAGING].ResetEpoch,
                                               obsComp,
                                               (space > 0u) ? &OutEarly[*InOutEarlyCount] : NULL,
                                               space,
                                               &drained);
                if (drained > 0u && space > 0u) {
                    PhoenixBridgeHoldCompletionsLocked(State, &OutEarly[*InOutEarlyCount], drained);
                }
                KeReleaseSpinLock(&State->BridgeLock, oldIrql);
                *InOutEarlyCount += drained;
                if (drained > 0u) {
                    continue;
                }
            }
        }
        if (spin < PHOENIX_SDMA_SPIN_ITERS) {
            KeStallExecutionProcessor(PHOENIX_SDMA_SPIN_US);
            spin++;
            continue;
        }
        if (!waitStarted) {
            startTicks = KeQueryInterruptTime();
            waitStarted = TRUE;
        } else if ((KeQueryInterruptTime() - startTicks) >= budgetTicks) {
            return STATUS_DEVICE_BUSY;
        }
        {
            LARGE_INTEGER wait5ms;
            wait5ms.QuadPart = PHOENIX_SDMA_WAIT_SLICE_100NS;
            (void)KeWaitForSingleObject(&Pg->SdmaRetireEvent,
                                        Executive,
                                        KernelMode,
                                        FALSE,
                                        &wait5ms);
        }
    }

    (void)VidMmBumpPteGen(Pg->Device);
    rc = nagi_phx_queue_submit_ibs(State->Adapter,
                                   Pg->WorkerPlan.QueueType,
                                   Pg->WorkerPlan.Vmid,
                                   Pg->WorkerPlan.VmPdAddr,
                                   Pg->WorkerPlan.Ibs,
                                   Pg->WorkerPlan.IbCount,
                                   &hwSeq);
    (void)VidMmBumpPteGen(Pg->Device);
    if (rc != NAGI_PHX_OK) {
        unsigned int abortCount = 0u;
        ULONG space = (*InOutEarlyCount < MaxEarly) ? (MaxEarly - *InOutEarlyCount) : 0u;

        KeAcquireSpinLock(&State->BridgeLock, &oldIrql);
        (void)Bc250PhxBridgeAbort(&State->NodeBridges[BC250_PHX_NODE_PAGING],
                                  &ticket,
                                  (space > 0u) ? &OutEarly[*InOutEarlyCount] : NULL,
                                  space,
                                  &abortCount);
        if (abortCount > 0u && space > 0u) {
            (void)VidMmBumpPteGen(Pg->Device);
            PhoenixBridgeHoldCompletionsLocked(State, &OutEarly[*InOutEarlyCount], abortCount);
        }
        KeReleaseSpinLock(&State->BridgeLock, oldIrql);
        *InOutEarlyCount += abortCount;
        GuardLog("phx: paging sdma submit fail rc=%d fence=%u", rc, OsFenceId);
        return (NTSTATUS)Bc250PhxErrorToNtStatus(rc);
    }

    slot->LastHwSeq = hwSeq;
    slot->LastResetEpoch = resetEpoch;
    slot->InUse = TRUE;

    /* Never call Bc250PhxBridgeAbort() after nagi_phx_queue_submit_ibs() succeeded
     * (doorbell already rung; phoenix_submit_ib_bridge.h:420-427). */
    if (Bc250PhxVerifySubmittedSeq(&ticket, hwSeq) != BC250_PHX_SUBIB_OK) {
        GuardLog("phx: paging sdma seq mismatch exp=%u got=%u", ticket.Seq, hwSeq);
        return STATUS_DEVICE_DATA_ERROR;
    }

    {
        unsigned int pubCount = 0u;
        ULONG space = (*InOutEarlyCount < MaxEarly) ? (MaxEarly - *InOutEarlyCount) : 0u;

        KeAcquireSpinLock(&State->BridgeLock, &oldIrql);
        (void)Bc250PhxBridgePublish(&State->NodeBridges[BC250_PHX_NODE_PAGING],
                                    &ticket,
                                    IsSelfTest ? 0u : OsFenceId,
                                    (space > 0u) ? &OutEarly[*InOutEarlyCount] : NULL,
                                    space,
                                    &pubCount);
        if (pubCount > 0u && space > 0u) {
            (void)VidMmBumpPteGen(Pg->Device);
            PhoenixBridgeHoldCompletionsLocked(State, &OutEarly[*InOutEarlyCount], pubCount);
        }
        KeReleaseSpinLock(&State->BridgeLock, oldIrql);
        *InOutEarlyCount += pubCount;
    }
    return STATUS_SUCCESS;
}

/* Wait for all queued paging worker jobs to finish and for SDMA hardware to go idle.
 * PASSIVE_LEVEL only; caller must NOT hold SdmaSubmitMutex, BridgeLock, or QueueLock. */
static NTSTATUS
PhoenixPagingDrainQueue(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *state = PhoenixPagingKmdState(Device);
    PHOENIX_PAGING_STATE *pg = PhoenixPagingStateOf(Device);
    BOOLEAN waitStarted = FALSE;
    ULONGLONG startTicks = 0ULL;
    ULONGLONG budgetTicks = (ULONGLONG)PHOENIX_SYS_IDLE_WAIT_BUDGET_MS * 10000ULL;
    NTSTATUS status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (state == NULL || pg == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }

    for (;;) {
        KIRQL oldIrql;
        BOOLEAN idle;

        KeAcquireSpinLock(&pg->QueueLock, &oldIrql);
        if (pg->Stopping) {
            KeReleaseSpinLock(&pg->QueueLock, oldIrql);
            return STATUS_DEVICE_NOT_READY;
        }
        idle = (pg->QueueCount == 0u && !pg->WorkerBusy) ? TRUE : FALSE;
        if (!idle) {
            KeClearEvent(&pg->DrainEvent);
        }
        KeReleaseSpinLock(&pg->QueueLock, oldIrql);

        if (idle) {
            break;
        }
        if (!waitStarted) {
            startTicks = KeQueryInterruptTime();
            waitStarted = TRUE;
        } else if ((KeQueryInterruptTime() - startTicks) >= budgetTicks) {
            return STATUS_IO_TIMEOUT;
        }
        {
            LARGE_INTEGER timeout;
            timeout.QuadPart = -((LONGLONG)PHOENIX_WAIT_SLICE_MS * 10000LL);
            (void)KeWaitForSingleObject(&pg->DrainEvent, Executive, KernelMode, FALSE, &timeout);
        }
    }

    (void)KeWaitForSingleObject(&state->SdmaSubmitMutex, Executive, KernelMode, FALSE, NULL);
    status = PhoenixSdmaWaitIdleLocked(state, pg);
    (void)KeReleaseMutex(&state->SdmaSubmitMutex, FALSE);
    return status;
}

static void
PhoenixSdmaUnmapSysWindowLocked(_Inout_ PHOENIX_KMD_STATE *State,
                                _In_ const PHOENIX_PAGING_STATE *Pg,
                                ULONG MappedPages)
{
    KIRQL oldIrql;
    BOOLEAN wrote = FALSE;
    ULONG count;

    if (State == NULL || Pg == NULL || !Pg->SysWindowAllocated || Pg->SysWindowPages == 0u) {
        return;
    }
    count = (MappedPages == 0u || MappedPages > Pg->SysWindowPages)
                ? Pg->SysWindowPages
                : MappedPages;

    KeAcquireSpinLock(&State->BoLock, &oldIrql);
    if (State->GartPdBo.cpu_va != NULL) {
        uint64_t maxPtes = State->GartPdBo.size / sizeof(uint64_t);
        if (Pg->SysWindowGartBasePage <= maxPtes &&
            (uint64_t)count <= (maxPtes - Pg->SysWindowGartBasePage))
        {
            volatile uint64_t *gartPtes = (volatile uint64_t *)State->GartPdBo.cpu_va;
            uint64_t dummyPa = (State->DummyBo.phys_addr != 0ULL)
                                   ? State->DummyBo.phys_addr
                                   : State->Inventory.dummy_page_pa;
            uint64_t dummyPte = (dummyPa != 0ULL)
                                    ? ((dummyPa & ~0xFFFULL) | PHX_PAGING_GART_PTE_SYS_FLAGS)
                                    : 0ULL;
            ULONG i;

            for (i = 0u; i < count; i++) {
                gartPtes[Pg->SysWindowGartBasePage + (uint64_t)i] = dummyPte;
            }
            PhoenixHostFlushCacheLines((const void *)&gartPtes[Pg->SysWindowGartBasePage],
                                       (SIZE_T)count * sizeof(uint64_t));
            KeMemoryBarrier();
            wrote = TRUE;
        }
    }
    KeReleaseSpinLock(&State->BoLock, oldIrql);

    if (wrote) {
        (void)PhoenixHostFlushGartTlb(State);
    }
}

/* Execute a homogeneous batch of up to Pg->SysWindowPages (64) system-memory paging ops
 * in ONE GART PTE program + ONE GART TLB flush + ONE coalesced SDMA IB + ONE idle wait +
 * ONE GART unmap + ONE GART TLB flush. All scratch storage lives in PHOENIX_PAGING_STATE. */
static NTSTATUS
PhoenixSdmaExecSysBatchLocked(_Inout_ PHOENIX_KMD_STATE *State,
                              _Inout_ PHOENIX_PAGING_STATE *Pg,
                              _In_reads_(BatchCount) const PHOENIX_PAGING_SYS_OP *Ops,
                              ULONG BatchCount,
                              _Out_writes_(MaxEarly) BC250_PHX_COMPLETION_EVENT *OutEarly,
                              ULONG MaxEarly,
                              _Inout_ ULONG *InOutEarlyCount)
{
    ULONG mappedPages = 0u;
    uint32_t ibDw = 0u;
    BOOLEAN hasPrev = FALSE;
    BOOLEAN prevIsFill = FALSE;
    uint64_t prevSrcMc = 0ULL;
    uint64_t prevDstMc = 0ULL;
    uint32_t prevBytes = 0u;
    uint32_t prevPattern = 0u;
    uint32_t prevPktDwOff = 0u;
    ULONG i;
    KIRQL oldIrql;
    NTSTATUS status;
    int rc;

    if (!Pg->SysWindowAllocated ||
        Pg->SysWindowPages < 2u ||
        BatchCount == 0u ||
        BatchCount > PHOENIX_SYS_WINDOW_MAX_PAGES)
    {
        return STATUS_INVALID_PARAMETER;
    }

    for (i = 0u; i < BatchCount; i++) {
        const PHOENIX_PAGING_SYS_OP *op = &Ops[i];
        uint64_t srcMc = op->SrcAddr;
        uint64_t dstMc = op->DstAddr;

        if (op->Bytes == 0u || op->Bytes > PAGE_SIZE) {
            return STATUS_INVALID_PARAMETER;
        }
        if (!op->IsFill && op->SrcIsSys) {
            uint64_t paOff = op->SrcAddr & (uint64_t)(PAGE_SIZE - 1u);
            uint64_t srcPaPage = op->SrcAddr & ~(uint64_t)(PAGE_SIZE - 1u);
            if (srcPaPage == 0ULL ||
                srcPaPage >= BC250_PHX_DMA_PA_LIMIT ||
                paOff + op->Bytes > PAGE_SIZE)
            {
                return STATUS_ACCESS_DENIED;
            }
            if (mappedPages >= Pg->SysWindowPages) {
                return STATUS_INVALID_PARAMETER;
            }
            Pg->WorkerSysPtes[mappedPages] = srcPaPage | PHX_PAGING_GART_PTE_SYS_FLAGS;
            srcMc = Pg->SysWindowBo.gpu_mc_addr + ((uint64_t)mappedPages << PAGE_SHIFT) + paOff;
            mappedPages++;
        }
        if (op->DstIsSys) {
            uint64_t paOff = op->DstAddr & (uint64_t)(PAGE_SIZE - 1u);
            uint64_t dstPaPage = op->DstAddr & ~(uint64_t)(PAGE_SIZE - 1u);
            if (dstPaPage == 0ULL ||
                dstPaPage >= BC250_PHX_DMA_PA_LIMIT ||
                paOff + op->Bytes > PAGE_SIZE)
            {
                return STATUS_ACCESS_DENIED;
            }
            if (mappedPages >= Pg->SysWindowPages) {
                return STATUS_INVALID_PARAMETER;
            }
            Pg->WorkerSysPtes[mappedPages] = dstPaPage | PHX_PAGING_GART_PTE_SYS_FLAGS;
            dstMc = Pg->SysWindowBo.gpu_mc_addr + ((uint64_t)mappedPages << PAGE_SHIFT) + paOff;
            mappedPages++;
        }

        if (op->IsFill) {
            if (hasPrev &&
                prevIsFill &&
                prevPattern == op->Pattern &&
                prevDstMc + (uint64_t)prevBytes == dstMc &&
                prevBytes <= (PHX_SDMA6_MAX_BYTES - op->Bytes))
            {
                prevBytes += op->Bytes;
                Pg->WorkerIbDwords[prevPktDwOff + 4u] = prevBytes - 1u;
            } else {
                if (ibDw + PHX_SDMA6_FILL_DWORDS > PHOENIX_SDMA_IB_USABLE_DWORDS) {
                    return STATUS_INVALID_PARAMETER;
                }
                prevPktDwOff = ibDw;
                Pg->WorkerIbDwords[ibDw + 0u] = PHX_SDMA6_OP_CONST_FILL;
                Pg->WorkerIbDwords[ibDw + 1u] = (uint32_t)(dstMc & 0xFFFFFFFFULL);
                Pg->WorkerIbDwords[ibDw + 2u] = (uint32_t)(dstMc >> 32);
                Pg->WorkerIbDwords[ibDw + 3u] = op->Pattern;
                Pg->WorkerIbDwords[ibDw + 4u] = op->Bytes - 1u;
                ibDw += PHX_SDMA6_FILL_DWORDS;
                hasPrev = TRUE;
                prevIsFill = TRUE;
                prevDstMc = dstMc;
                prevBytes = op->Bytes;
                prevPattern = op->Pattern;
            }
        } else {
            if (hasPrev &&
                !prevIsFill &&
                prevSrcMc + (uint64_t)prevBytes == srcMc &&
                prevDstMc + (uint64_t)prevBytes == dstMc &&
                prevBytes <= (PHX_SDMA6_MAX_BYTES - op->Bytes))
            {
                prevBytes += op->Bytes;
                Pg->WorkerIbDwords[prevPktDwOff + 1u] = prevBytes - 1u;
            } else {
                if (ibDw + PHX_SDMA6_COPY_DWORDS > PHOENIX_SDMA_IB_USABLE_DWORDS) {
                    return STATUS_INVALID_PARAMETER;
                }
                prevPktDwOff = ibDw;
                Pg->WorkerIbDwords[ibDw + 0u] = PHX_SDMA6_OP_COPY_LINEAR;
                Pg->WorkerIbDwords[ibDw + 1u] = op->Bytes - 1u;
                Pg->WorkerIbDwords[ibDw + 2u] = 0u;
                Pg->WorkerIbDwords[ibDw + 3u] = (uint32_t)(srcMc & 0xFFFFFFFFULL);
                Pg->WorkerIbDwords[ibDw + 4u] = (uint32_t)(srcMc >> 32);
                Pg->WorkerIbDwords[ibDw + 5u] = (uint32_t)(dstMc & 0xFFFFFFFFULL);
                Pg->WorkerIbDwords[ibDw + 6u] = (uint32_t)(dstMc >> 32);
                ibDw += PHX_SDMA6_COPY_DWORDS;
                hasPrev = TRUE;
                prevIsFill = FALSE;
                prevSrcMc = srcMc;
                prevDstMc = dstMc;
                prevBytes = op->Bytes;
            }
        }
    }

    if (ibDw == 0u) {
        return STATUS_INVALID_PARAMETER;
    }

    if (mappedPages > 0u) {
        /* Quiesce prior SDMA use of SysWindowBo before rewriting its GART PTEs. */
        status = PhoenixSdmaWaitIdleLocked(State, Pg);
        if (!NT_SUCCESS(status)) {
            return status;
        }

        /* Lock order: SdmaSubmitMutex (PASSIVE) -> BoLock (DISPATCH), matching PhxOpRecoverGart. */
        KeAcquireSpinLock(&State->BoLock, &oldIrql);
        if (State->GartPdBo.cpu_va == NULL ||
            Pg->SysWindowGartBasePage > (State->GartPdBo.size / sizeof(uint64_t)) ||
            (uint64_t)mappedPages > ((State->GartPdBo.size / sizeof(uint64_t)) - Pg->SysWindowGartBasePage))
        {
            KeReleaseSpinLock(&State->BoLock, oldIrql);
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        }
        {
            volatile uint64_t *gartPtes = (volatile uint64_t *)State->GartPdBo.cpu_va;

            for (i = 0u; i < mappedPages; i++) {
                gartPtes[Pg->SysWindowGartBasePage + (uint64_t)i] = Pg->WorkerSysPtes[i];
            }
            PhoenixHostFlushCacheLines((const void *)&gartPtes[Pg->SysWindowGartBasePage],
                                       (SIZE_T)mappedPages * sizeof(uint64_t));
            KeMemoryBarrier();
        }
        KeReleaseSpinLock(&State->BoLock, oldIrql);

        rc = PhoenixHostFlushGartTlb(State);
        if (rc != NAGI_PHX_OK) {
            PhoenixSdmaUnmapSysWindowLocked(State, Pg, mappedPages);
            return (NTSTATUS)Bc250PhxErrorToNtStatus(rc);
        }
    }

    /* Submit as internal self-test and wait for SDMA idle before unmapping SysWindowBo so
     * VidMm can never free the underlying MDL pages while they remain mapped in GART. */
    status = PhoenixSdmaSubmitWorkerIbLocked(State, Pg, ibDw,
                                             TRUE, 0u,
                                             OutEarly, MaxEarly, InOutEarlyCount);
    if (NT_SUCCESS(status)) {
        status = PhoenixSdmaWaitIdleLocked(State, Pg);
    }

    /* Always unmap SysWindowBo back to DummyBo and flush GART TLB before returning. */
    if (mappedPages > 0u) {
        PhoenixSdmaUnmapSysWindowLocked(State, Pg, mappedPages);
    }
    return status;
}

static void
PhoenixPagingProcessWorkerJob(_Inout_ PHOENIX_PAGING_STATE *Pg)
{
    BC250_DEVICE *device = Pg->Device;
    PHOENIX_KMD_STATE *state = Pg->State;
    UINT fenceId = Pg->WorkerJob.FenceId;
    uint32_t payloadBytes = Pg->WorkerJob.PayloadBytes;
    BC250_PHX_COMPLETION_EVENT early[PHOENIX_EARLY_BATCH_MAX];
    ULONG earlyCount = 0u;
    BOOLEAN immediateComplete = FALSE;
    BOOLEAN osFenceAttached = FALSE;
    BOOLEAN submittedSelfTest = FALSE;
    NTSTATUS jobStatus = STATUS_SUCCESS;

    (void)KeWaitForSingleObject(&state->SdmaSubmitMutex, Executive, KernelMode, FALSE, NULL);

    if (payloadBytes == 0u) {
        uint32_t obsComp = 0u;
        KIRQL oldIrql;
        int immediate = 0;
        BC250_PHX_BRIDGE_STATUS bst;

        if (state->Adapter != NULL) {
            (void)nagi_phx_queue_read_fence(state->Adapter, NAGI_PHX_QUEUE_SDMA, &obsComp, NULL);
        }
        KeAcquireSpinLock(&state->BridgeLock, &oldIrql);
        if (obsComp != 0u) {
            unsigned int drained = 0u;
            (void)Bc250PhxBridgeObserveIrq(&state->NodeBridges[BC250_PHX_NODE_PAGING],
                                           state->NodeBridges[BC250_PHX_NODE_PAGING].AdapterId,
                                           BC250_PHX_NODE_PAGING,
                                           state->NodeBridges[BC250_PHX_NODE_PAGING].ResetEpoch,
                                           obsComp,
                                           early,
                                           PHOENIX_EARLY_BATCH_MAX,
                                           &drained);
            if (drained > 0u) {
                PhoenixBridgeHoldCompletionsLocked(state, early, drained);
            }
            earlyCount = drained;
        }
        bst = Bc250PhxBridgeDeferSoftwareFence(&state->NodeBridges[BC250_PHX_NODE_PAGING],
                                               fenceId,
                                               &immediate);
        if (bst == BC250_PHX_BRIDGE_OK && immediate != 0) {
            PhoenixBridgeHoldNodeCompletionLocked(state, BC250_PHX_NODE_PAGING, 1u);
        }
        KeReleaseSpinLock(&state->BridgeLock, oldIrql);
        if (bst != BC250_PHX_BRIDGE_OK) {
            jobStatus = STATUS_INVALID_DEVICE_STATE;
        } else {
            immediateComplete = (immediate != 0) ? TRUE : FALSE;
            osFenceAttached = TRUE;
        }
    } else {
        uint32_t off = 0u;
        uint32_t ibDw = 0u;

        while (off + sizeof(PHOENIX_PAGING_JOB_HDR) <= payloadBytes) {
            PHOENIX_PAGING_JOB_HDR hdr;
            uint32_t nextOff;

            RtlCopyMemory(&hdr, &Pg->WorkerJob.Payload[off], sizeof(hdr));
            if (hdr.Magic != PHOENIX_PAGING_JOB_MAGIC ||
                hdr.PayloadBytes == 0u ||
                (hdr.PayloadBytes & 3u) != 0u ||
                hdr.PayloadBytes > payloadBytes - (off + (uint32_t)sizeof(hdr)))
            {
                jobStatus = STATUS_INVALID_PARAMETER;
                break;
            }
            nextOff = off + (uint32_t)sizeof(hdr) + hdr.PayloadBytes;

            if (hdr.Kind == PHOENIX_PAGING_REC_SDMA) {
                uint32_t dwCount = hdr.DwordCount;
                if (dwCount == 0u ||
                    dwCount > (hdr.PayloadBytes / sizeof(uint32_t)) ||
                    dwCount > PHOENIX_SDMA_IB_USABLE_DWORDS)
                {
                    jobStatus = STATUS_INVALID_PARAMETER;
                    break;
                }
                if (ibDw + dwCount > PHOENIX_SDMA_IB_USABLE_DWORDS) {
                    jobStatus = PhoenixSdmaSubmitWorkerIbLocked(state, Pg, ibDw, TRUE, 0u,
                                                                early, PHOENIX_EARLY_BATCH_MAX, &earlyCount);
                    if (!NT_SUCCESS(jobStatus)) {
                        break;
                    }
                    submittedSelfTest = TRUE;
                    ibDw = 0u;
                }
                RtlCopyMemory(&Pg->WorkerIbDwords[ibDw],
                              &Pg->WorkerJob.Payload[off + sizeof(hdr)],
                              (SIZE_T)dwCount * sizeof(uint32_t));
                ibDw += dwCount;
            } else if (hdr.Kind == PHOENIX_PAGING_REC_SYS &&
                       hdr.PayloadBytes == sizeof(PHOENIX_PAGING_SYS_OP))
            {
                ULONG batchCount = 0u;
                ULONG batchPages = 0u;
                uint32_t batchDw = 0u;
                uint32_t curOff = off;

                if (ibDw > 0u) {
                    jobStatus = PhoenixSdmaSubmitWorkerIbLocked(state, Pg, ibDw, TRUE, 0u,
                                                                early, PHOENIX_EARLY_BATCH_MAX, &earlyCount);
                    if (!NT_SUCCESS(jobStatus)) {
                        break;
                    }
                    submittedSelfTest = TRUE;
                    ibDw = 0u;
                }

                /* Coalesce consecutive homogeneous REC_SYS records up to Pg->SysWindowPages
                 * (64 pages = 256 KiB). Break across direction/op-kind changes or Sys->Sys
                 * copies so RAW hazards and overlapping physical pages remain strictly ordered. */
                while (curOff + (uint32_t)sizeof(PHOENIX_PAGING_JOB_HDR) <= payloadBytes) {
                    PHOENIX_PAGING_JOB_HDR curHdr;
                    PHOENIX_PAGING_SYS_OP sysOp;
                    ULONG opPages;
                    uint32_t opDw;

                    RtlCopyMemory(&curHdr, &Pg->WorkerJob.Payload[curOff], sizeof(curHdr));
                    if (curHdr.Magic != PHOENIX_PAGING_JOB_MAGIC ||
                        curHdr.Kind != PHOENIX_PAGING_REC_SYS ||
                        curHdr.PayloadBytes != sizeof(PHOENIX_PAGING_SYS_OP) ||
                        curHdr.PayloadBytes > payloadBytes - (curOff + (uint32_t)sizeof(curHdr)))
                    {
                        break;
                    }
                    RtlCopyMemory(&sysOp, &Pg->WorkerJob.Payload[curOff + sizeof(curHdr)], sizeof(sysOp));
                    opPages = ((!sysOp.IsFill && sysOp.SrcIsSys) ? 1u : 0u) +
                              (sysOp.DstIsSys ? 1u : 0u);
                    opDw = sysOp.IsFill ? PHX_SDMA6_FILL_DWORDS : PHX_SDMA6_COPY_DWORDS;

                    if (batchCount > 0u) {
                        const PHOENIX_PAGING_SYS_OP *first = &Pg->WorkerSysBatch[0];
                        if (batchCount >= PHOENIX_SYS_WINDOW_MAX_PAGES ||
                            (batchPages + opPages) > Pg->SysWindowPages ||
                            (batchDw + opDw) > PHOENIX_SDMA_IB_USABLE_DWORDS ||
                            sysOp.IsFill != first->IsFill ||
                            sysOp.SrcIsSys != first->SrcIsSys ||
                            sysOp.DstIsSys != first->DstIsSys ||
                            (!sysOp.IsFill && sysOp.SrcIsSys && sysOp.DstIsSys))
                        {
                            break;
                        }
                    }

                    Pg->WorkerSysBatch[batchCount++] = sysOp;
                    batchPages += opPages;
                    batchDw += opDw;
                    curOff += (uint32_t)sizeof(curHdr) + curHdr.PayloadBytes;

                    if (!sysOp.IsFill && sysOp.SrcIsSys && sysOp.DstIsSys) {
                        break;
                    }
                }

                jobStatus = PhoenixSdmaExecSysBatchLocked(state, Pg,
                                                          Pg->WorkerSysBatch,
                                                          batchCount,
                                                          early, PHOENIX_EARLY_BATCH_MAX, &earlyCount);
                if (!NT_SUCCESS(jobStatus)) {
                    break;
                }
                nextOff = curOff;
            } else if (hdr.Kind == PHOENIX_PAGING_REC_MAP_APERTURE &&
                       hdr.PayloadBytes > sizeof(PHOENIX_PAGING_MAP_APERTURE_HDR))
            {
                PHOENIX_PAGING_MAP_APERTURE_HDR mapHdr;
                SIZE_T paBytes;

                if (ibDw > 0u) {
                    jobStatus = PhoenixSdmaSubmitWorkerIbLocked(state, Pg, ibDw, TRUE, 0u,
                                                                early, PHOENIX_EARLY_BATCH_MAX, &earlyCount);
                    if (!NT_SUCCESS(jobStatus)) {
                        break;
                    }
                    submittedSelfTest = TRUE;
                    ibDw = 0u;
                }
                /* Ensure ALL prior SDMA transfers (both earlier jobs and earlier records in
                 * this buffer) have completely retired before mutating OS aperture GART PTEs. */
                jobStatus = PhoenixSdmaWaitIdleLocked(state, Pg);
                if (!NT_SUCCESS(jobStatus)) {
                    break;
                }
                submittedSelfTest = FALSE;
                RtlCopyMemory(&mapHdr, &Pg->WorkerJob.Payload[off + sizeof(hdr)], sizeof(mapHdr));
                if (mapHdr.PageCount == 0u ||
                    mapHdr.PageCount > PHOENIX_PAGING_MAP_APERTURE_MAX_PAGES)
                {
                    jobStatus = STATUS_INVALID_PARAMETER;
                    break;
                }
                paBytes = (SIZE_T)mapHdr.PageCount * sizeof(uint64_t);
                if ((SIZE_T)hdr.PayloadBytes != sizeof(mapHdr) + paBytes) {
                    jobStatus = STATUS_INVALID_PARAMETER;
                    break;
                }
                RtlCopyMemory(Pg->WorkerAperturePas,
                              &Pg->WorkerJob.Payload[off + sizeof(hdr) + sizeof(mapHdr)],
                              paBytes);
                (void)VidMmBumpPteGen(device);
                jobStatus = PhoenixHostProgramOsAperturePages(state,
                                                              (SIZE_T)mapHdr.OffsetInPages,
                                                              (SIZE_T)mapHdr.PageCount,
                                                              Pg->WorkerAperturePas,
                                                              0ULL,
                                                              (mapHdr.CacheCoherent != 0u) ? TRUE : FALSE,
                                                              FALSE);
                (void)VidMmBumpPteGen(device);
                if (!NT_SUCCESS(jobStatus)) {
                    break;
                }
            } else if (hdr.Kind == PHOENIX_PAGING_REC_UNMAP_APERTURE &&
                       hdr.PayloadBytes == sizeof(PHOENIX_PAGING_UNMAP_APERTURE_OP))
            {
                PHOENIX_PAGING_UNMAP_APERTURE_OP unmapOp;

                if (ibDw > 0u) {
                    jobStatus = PhoenixSdmaSubmitWorkerIbLocked(state, Pg, ibDw, TRUE, 0u,
                                                                early, PHOENIX_EARLY_BATCH_MAX, &earlyCount);
                    if (!NT_SUCCESS(jobStatus)) {
                        break;
                    }
                    submittedSelfTest = TRUE;
                    ibDw = 0u;
                }
                /* Ensure ALL prior SDMA transfers (both earlier jobs and earlier records in
                 * this buffer) have completely retired before unmapping OS aperture GART PTEs. */
                jobStatus = PhoenixSdmaWaitIdleLocked(state, Pg);
                if (!NT_SUCCESS(jobStatus)) {
                    break;
                }
                submittedSelfTest = FALSE;
                RtlCopyMemory(&unmapOp, &Pg->WorkerJob.Payload[off + sizeof(hdr)], sizeof(unmapOp));
                if (unmapOp.NumberOfPages == 0u) {
                    jobStatus = STATUS_INVALID_PARAMETER;
                    break;
                }
                (void)VidMmBumpPteGen(device);
                jobStatus = PhoenixHostProgramOsAperturePages(state,
                                                              (SIZE_T)unmapOp.OffsetInPages,
                                                              (SIZE_T)unmapOp.NumberOfPages,
                                                              NULL,
                                                              unmapOp.DummyPagePa,
                                                              FALSE,
                                                              TRUE);
                (void)VidMmBumpPteGen(device);
                if (!NT_SUCCESS(jobStatus)) {
                    break;
                }
            } else {
                jobStatus = STATUS_INVALID_PARAMETER;
                break;
            }
            off = nextOff;
        }
        if (NT_SUCCESS(jobStatus) && off != payloadBytes) {
            jobStatus = STATUS_INVALID_PARAMETER;
        }

        if (NT_SUCCESS(jobStatus) && ibDw > 0u && !osFenceAttached) {
            jobStatus = PhoenixSdmaSubmitWorkerIbLocked(state, Pg, ibDw, FALSE, fenceId,
                                                        early, PHOENIX_EARLY_BATCH_MAX, &earlyCount);
            if (NT_SUCCESS(jobStatus)) {
                osFenceAttached = TRUE;
            }
        }
        if (NT_SUCCESS(jobStatus) && !osFenceAttached) {
            KIRQL oldIrql;
            int immediate = 0;
            BC250_PHX_BRIDGE_STATUS bst;

            KeAcquireSpinLock(&state->BridgeLock, &oldIrql);
            bst = Bc250PhxBridgeDeferSoftwareFence(&state->NodeBridges[BC250_PHX_NODE_PAGING],
                                                   fenceId,
                                                   &immediate);
            if (bst == BC250_PHX_BRIDGE_OK && immediate != 0) {
                PhoenixBridgeHoldNodeCompletionLocked(state, BC250_PHX_NODE_PAGING, 1u);
            }
            KeReleaseSpinLock(&state->BridgeLock, oldIrql);
            if (bst != BC250_PHX_BRIDGE_OK) {
                jobStatus = STATUS_INVALID_DEVICE_STATE;
            } else {
                immediateComplete = (immediate != 0) ? TRUE : FALSE;
            }
        }
    }

    if (!NT_SUCCESS(jobStatus) && submittedSelfTest) {
        /* Drain any previously submitted overflow self-test SDMA IB before WorkerBusy clears. */
        (void)PhoenixSdmaWaitIdleLocked(state, Pg);
        (void)VidMmBumpPteGen(device);
    }

    (void)KeReleaseMutex(&state->SdmaSubmitMutex, FALSE);

    if (earlyCount > 0u) {
        PhoenixPagingReportBatch(device, state, early, earlyCount);
    }
    if (!NT_SUCCESS(jobStatus)) {
        if (immediateComplete) {
            PhoenixBridgeReleaseNodeCompletion(device, state, BC250_PHX_NODE_PAGING, 1u);
        }
        GuardLog("phx: paging worker job failed fence=%u st=0x%08X", fenceId, (ULONG)jobStatus);
        WddmPhoenixFailSubmission(device, fenceId, BC250_PHX_NODE_PAGING);
        return;
    }
    if (immediateComplete) {
        WddmRecordPhoenixCompletion(device, BC250_PHX_NODE_PAGING, fenceId, TRUE);
        PhoenixBridgeReleaseNodeCompletion(device, state, BC250_PHX_NODE_PAGING, 1u);
    }
    (void)PhoenixPagingDrainBridge(device, state, BC250_PHX_NODE_PAGING);
}

static KSTART_ROUTINE PhoenixPagingWorkerThread;
static void
PhoenixPagingWorkerThread(_In_ PVOID Context)
{
    PHOENIX_PAGING_STATE *pg = (PHOENIX_PAGING_STATE *)Context;

    for (;;) {
        KIRQL oldIrql;

        KeAcquireSpinLock(&pg->QueueLock, &oldIrql);
        while (pg->QueueCount == 0u && !pg->Stopping) {
            KeClearEvent(&pg->WakeEvent);
            KeReleaseSpinLock(&pg->QueueLock, oldIrql);
            (void)KeWaitForSingleObject(&pg->WakeEvent, Executive, KernelMode, FALSE, NULL);
            KeAcquireSpinLock(&pg->QueueLock, &oldIrql);
        }
        if (pg->QueueCount == 0u && pg->Stopping) {
            KeReleaseSpinLock(&pg->QueueLock, oldIrql);
            break;
        }

        pg->WorkerJob.FenceId = pg->Queue[pg->QueueHead].FenceId;
        pg->WorkerJob.PayloadBytes = pg->Queue[pg->QueueHead].PayloadBytes;
        if (pg->WorkerJob.PayloadBytes > 0u) {
            RtlCopyMemory(pg->WorkerJob.Payload,
                          pg->Queue[pg->QueueHead].Payload,
                          pg->WorkerJob.PayloadBytes);
        }
        pg->QueueHead = (pg->QueueHead + 1u) % PHOENIX_PAGING_QUEUE_CAPACITY;
        pg->QueueCount--;
        pg->WorkerBusy = TRUE;
        KeClearEvent(&pg->DrainEvent);
        KeSetEvent(&pg->SpaceEvent, IO_NO_INCREMENT, FALSE);
        KeReleaseSpinLock(&pg->QueueLock, oldIrql);

        PhoenixPagingProcessWorkerJob(pg);

        /* Bump PTE generation BEFORE clearing WorkerBusy (Dekker ordering with PhoenixWddmSubmitUmd). */
        (void)VidMmBumpPteGen(pg->Device);
        {
            BOOLEAN kickPending = FALSE;
            KeAcquireSpinLock(&pg->QueueLock, &oldIrql);
            pg->WorkerBusy = FALSE;
            if (pg->QueueCount == 0u) {
                KeSetEvent(&pg->DrainEvent, IO_NO_INCREMENT, FALSE);
                if (!pg->Stopping) {
                    kickPending = TRUE;
                }
            }
            KeReleaseSpinLock(&pg->QueueLock, oldIrql);
            if (kickPending && pg->Device != NULL) {
                WddmKickPhoenixPendingReports(pg->Device, 1u << BC250_PHX_NODE_PAGING);
            }
        }
    }

    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* ---- BuildPagingBuffer Record Emitters --------------------------------------------------------------------- */

static NTSTATUS
PhoenixPagingEmitRecord(_Inout_ DXGKARG_BUILDPAGINGBUFFER *Args,
                        uint32_t Kind,
                        uint32_t DwordCount,
                        _In_reads_bytes_(PayloadBytes) const void *Payload,
                        uint32_t PayloadBytes,
                        uint32_t DmaAdvanceBytes)
{
    uint32_t recBytes;
    uint32_t usedPrivate;
    PHOENIX_PAGING_JOB_HDR hdr;
    PUCHAR priv;

    if (Args == NULL || Payload == NULL || PayloadBytes == 0u || (PayloadBytes & 3u) != 0u) {
        return STATUS_INVALID_PARAMETER;
    }
    if (Args->DmaBufferPrivateDataSize > PAGING_PRIVATE_BUFFER_BYTES) {
        return STATUS_INVALID_PARAMETER;
    }
    recBytes = (uint32_t)sizeof(PHOENIX_PAGING_JOB_HDR) + PayloadBytes;
    if (Args->pDmaBufferPrivateData == NULL || Args->DmaBufferPrivateDataSize < recBytes) {
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    }
    usedPrivate = PAGING_PRIVATE_BUFFER_BYTES - Args->DmaBufferPrivateDataSize;
    if (recBytes > PHOENIX_PAGING_JOB_MAX_BYTES ||
        usedPrivate > (PHOENIX_PAGING_JOB_MAX_BYTES - recBytes))
    {
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    }
    if (DmaAdvanceBytes > 0u) {
        if (Args->DmaBufferWriteOffset >= PHOENIX_PAGING_DMA_CAP_BYTES ||
            DmaAdvanceBytes > (PHOENIX_PAGING_DMA_CAP_BYTES - Args->DmaBufferWriteOffset))
        {
            return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
        }
        if (Args->pDmaBuffer != NULL && Args->DmaSize < DmaAdvanceBytes) {
            return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
        }
    }

    hdr.Magic = PHOENIX_PAGING_JOB_MAGIC;
    hdr.Kind = Kind;
    hdr.PayloadBytes = PayloadBytes;
    hdr.DwordCount = DwordCount;

    priv = (PUCHAR)Args->pDmaBufferPrivateData;
    RtlCopyMemory(priv, &hdr, sizeof(hdr));
    RtlCopyMemory(priv + sizeof(hdr), Payload, PayloadBytes);

    Args->pDmaBufferPrivateData = priv + recBytes;
    Args->DmaBufferPrivateDataSize -= recBytes;
    if (Args->DmaBufferPrivateDataSize >= sizeof(uint32_t)) {
        *(uint32_t *)Args->pDmaBufferPrivateData = 0u;
    }
    if (Args->pDmaBuffer != NULL && DmaAdvanceBytes > 0u) {
        if (Kind == PHOENIX_PAGING_REC_SDMA && DmaAdvanceBytes == PayloadBytes) {
            RtlCopyMemory(Args->pDmaBuffer, Payload, DmaAdvanceBytes);
        } else {
            RtlZeroMemory(Args->pDmaBuffer, DmaAdvanceBytes);
        }
        Args->pDmaBuffer = (PUCHAR)Args->pDmaBuffer + DmaAdvanceBytes;
        Args->DmaSize -= DmaAdvanceBytes;
        Args->DmaBufferWriteOffset += DmaAdvanceBytes;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
PhoenixPagingEmitSdmaFill(_Inout_ DXGKARG_BUILDPAGINGBUFFER *Args,
                          uint64_t DstMc,
                          uint32_t Pattern,
                          uint32_t ByteCount)
{
    uint32_t pkt[PHX_SDMA6_FILL_DWORDS];

    if (ByteCount == 0u || ByteCount > PHX_SDMA6_MAX_BYTES) {
        return STATUS_INVALID_PARAMETER;
    }
    /* Exact Linux v7.3 sdma_v6_0_emit_fill_buffer (sdma_v6_0.c:1848-1858). */
    pkt[0] = PHX_SDMA6_OP_CONST_FILL;
    pkt[1] = (uint32_t)(DstMc & 0xFFFFFFFFULL);
    pkt[2] = (uint32_t)(DstMc >> 32);
    pkt[3] = Pattern;
    pkt[4] = ByteCount - 1u;

    return PhoenixPagingEmitRecord(Args,
                                   PHOENIX_PAGING_REC_SDMA,
                                   PHX_SDMA6_FILL_DWORDS,
                                   pkt,
                                   (uint32_t)sizeof(pkt),
                                   (uint32_t)sizeof(pkt));
}

static NTSTATUS
PhoenixPagingEmitSdmaCopy(_Inout_ DXGKARG_BUILDPAGINGBUFFER *Args,
                          uint64_t SrcMc,
                          uint64_t DstMc,
                          uint32_t ByteCount)
{
    uint32_t pkt[PHX_SDMA6_COPY_DWORDS];

    if (ByteCount == 0u || ByteCount > PHX_SDMA6_MAX_BYTES) {
        return STATUS_INVALID_PARAMETER;
    }
    /* Exact Linux v7.3 sdma_v6_0_emit_copy_buffer (sdma_v6_0.c:1821-1836). */
    pkt[0] = PHX_SDMA6_OP_COPY_LINEAR;
    pkt[1] = ByteCount - 1u;
    pkt[2] = 0u;
    pkt[3] = (uint32_t)(SrcMc & 0xFFFFFFFFULL);
    pkt[4] = (uint32_t)(SrcMc >> 32);
    pkt[5] = (uint32_t)(DstMc & 0xFFFFFFFFULL);
    pkt[6] = (uint32_t)(DstMc >> 32);

    return PhoenixPagingEmitRecord(Args,
                                   PHOENIX_PAGING_REC_SDMA,
                                   PHX_SDMA6_COPY_DWORDS,
                                   pkt,
                                   (uint32_t)sizeof(pkt),
                                   (uint32_t)sizeof(pkt));
}

static NTSTATUS
PhoenixPagingEmitSysOp(_Inout_ DXGKARG_BUILDPAGINGBUFFER *Args,
                       _In_ const PHOENIX_PAGING_SYS_OP *Op)
{
    return PhoenixPagingEmitRecord(Args,
                                   PHOENIX_PAGING_REC_SYS,
                                   0u,
                                   Op,
                                   (uint32_t)sizeof(*Op),
                                   (uint32_t)sizeof(PHOENIX_PAGING_SYS_OP));
}

static BOOLEAN
PhoenixPagingValidateLocalMc(_In_ const BC250_DEVICE *Device,
                             UINT SegmentId,
                             ULONGLONG SegmentAddress,
                             ULONGLONG Bytes)
{
    if (Bytes == 0ULL || SegmentAddress > MAXULONGLONG - Bytes) {
        return FALSE;
    }
    if (SegmentId == PHOENIX_WDDM_SEGMENT_VRAM || SegmentId == PHOENIX_WDDM_SEGMENT_TABLES) {
        if (SegmentAddress < Device->VramMcBase) {
            return FALSE;
        }
        return ((SegmentAddress - Device->VramMcBase) <= Device->VramLength &&
                Bytes <= Device->VramLength - (SegmentAddress - Device->VramMcBase)) ? TRUE : FALSE;
    }
    if (SegmentId == PHOENIX_WDDM_SEGMENT_APERTURE) {
        if (Device->WddmAperture.bytes == 0ULL || SegmentAddress < Device->WddmAperture.mc) {
            return FALSE;
        }
        return ((SegmentAddress - Device->WddmAperture.mc) <= Device->WddmAperture.bytes &&
                Bytes <= Device->WddmAperture.bytes - (SegmentAddress - Device->WddmAperture.mc)) ? TRUE : FALSE;
    }
    return FALSE;
}

static BOOLEAN
PhoenixPagingVramPaToMc(_In_ const BC250_DEVICE *Device,
                        ULONGLONG PhysAddr,
                        ULONGLONG Bytes,
                        _Out_ ULONGLONG *OutMc)
{
    ULONGLONG vramBase = (ULONGLONG)Device->VramPhysical.QuadPart;
    ULONGLONG off;

    *OutMc = 0ULL;
    if (Bytes == 0ULL || PhysAddr < vramBase) {
        return FALSE;
    }
    off = PhysAddr - vramBase;
    if (off >= Device->VramLength || Bytes > Device->VramLength - off) {
        return FALSE;
    }
    if (off > MAXULONGLONG - Device->VramMcBase) {
        return FALSE;
    }
    *OutMc = Device->VramMcBase + off;
    return TRUE;
}

static BOOLEAN
PhoenixPagingResolveMdlPage(_In_ PMDL Mdl,
                            SIZE_T MdlOffsetInPages,
                            ULONGLONG ByteOffset,
                            ULONGLONG RemainingBytes,
                            _Out_ ULONGLONG *OutPhysAddr,
                            _Out_ ULONG *OutSliceBytes)
{
    ULONGLONG startInMdl;
    ULONGLONG mdlBytes;
    ULONGLONG mdlOffsetBytes;
    ULONGLONG mdlRem;
    ULONGLONG mdlPageSpan;
    ULONGLONG totalBytes;
    ULONGLONG pageDelta;
    ULONGLONG pageIndex;
    ULONGLONG inPageOff;
    ULONGLONG pfn;
    ULONG slice;

    *OutPhysAddr = 0ULL;
    *OutSliceBytes = 0u;
    if (Mdl == NULL || RemainingBytes == 0ULL) {
        return FALSE;
    }
    mdlBytes = (ULONGLONG)MmGetMdlByteCount(Mdl);
    startInMdl = (ULONGLONG)MmGetMdlByteOffset(Mdl);
    if (mdlBytes == 0ULL || startInMdl >= PAGE_SIZE) {
        return FALSE;
    }
    if (ByteOffset >= mdlBytes || ByteOffset > MAXULONGLONG - startInMdl) {
        return FALSE;
    }
    if ((ULONGLONG)MdlOffsetInPages > (MAXULONGLONG >> PAGE_SHIFT)) {
        return FALSE;
    }
    mdlOffsetBytes = (ULONGLONG)MdlOffsetInPages << PAGE_SHIFT;
    if (mdlOffsetBytes >= (mdlBytes - ByteOffset)) {
        return FALSE;
    }
    mdlRem = (mdlBytes - ByteOffset) - mdlOffsetBytes;
    totalBytes = startInMdl + ByteOffset;
    pageDelta = totalBytes >> PAGE_SHIFT;
    inPageOff = totalBytes & (PAGE_SIZE - 1ULL);
    if ((ULONGLONG)MdlOffsetInPages > MAXULONGLONG - pageDelta) {
        return FALSE;
    }
    pageIndex = (ULONGLONG)MdlOffsetInPages + pageDelta;
    mdlPageSpan = (startInMdl + mdlBytes + PAGE_SIZE - 1ULL) >> PAGE_SHIFT;
    if (pageIndex >= mdlPageSpan) {
        return FALSE;
    }
    slice = (ULONG)(PAGE_SIZE - inPageOff);
    if ((ULONGLONG)slice > mdlRem) {
        slice = (ULONG)mdlRem;
    }
    if ((ULONGLONG)slice > RemainingBytes) {
        slice = (ULONG)RemainingBytes;
    }
    pfn = (ULONGLONG)MmGetMdlPfnArray(Mdl)[pageIndex];
    if (pfn == 0ULL || pfn >= (BC250_PHX_DMA_PA_LIMIT >> PAGE_SHIFT)) {
        return FALSE;
    }
    *OutPhysAddr = (pfn << PAGE_SHIFT) + inPageOff;
    *OutSliceBytes = slice;
    return TRUE;
}

static NTSTATUS
PhoenixPagingBuildPhysicalFill(_Inout_ BC250_DEVICE *Device,
                               _Inout_ DXGKARG_BUILDPAGINGBUFFER *Args)
{
    ULONGLONG total = (ULONGLONG)Args->Fill.FillSize;
    UINT segId = Args->Fill.Destination.SegmentId;
    ULONGLONG baseMc = (ULONGLONG)Args->Fill.Destination.SegmentAddress.QuadPart;
    ULONG pattern = Args->Fill.FillPattern;
    ULONGLONG progress;
    ULONG origWriteOff;

    if (total == 0ULL) {
        Args->MultipassOffset = 0u;
        return STATUS_SUCCESS;
    }
    if (total > (ULONGLONG)MAXULONG || !PhoenixPagingValidateLocalMc(Device, segId, baseMc, total)) {
        return STATUS_INVALID_PARAMETER;
    }

    /* Segment 3 (TABLES) is updated synchronously on CPU under CpuUpdateLock so table
     * zeroing never races with synchronous CPU UPDATE_PAGE_TABLE / COPY_PAGE_TABLE_ENTRIES. */
    if (segId == PHOENIX_WDDM_SEGMENT_TABLES) {
        ULONGLONG tableOffset = 0ULL;
        NTSTATUS st;
        if (!VidMmTableMcToOffset(Device, baseMc, &tableOffset)) {
            return STATUS_INVALID_PARAMETER;
        }
        st = VidMmFillTablesCpu(Device, tableOffset, total, pattern);
        if (NT_SUCCESS(st)) {
            Args->MultipassOffset = 0u;
        }
        return st;
    }

    progress = (ULONGLONG)Args->MultipassOffset;
    if (progress > total) {
        return STATUS_INVALID_PARAMETER;
    }

    origWriteOff = Args->DmaBufferWriteOffset;
    while (progress < total) {
        ULONGLONG rem = total - progress;
        uint32_t chunk = (rem > PHX_SDMA6_MAX_BYTES) ? PHX_SDMA6_MAX_BYTES : (uint32_t)rem;
        NTSTATUS st = PhoenixPagingEmitSdmaFill(Args, baseMc + progress, pattern, chunk);

        if (!NT_SUCCESS(st)) {
            Args->DmaBufferWriteOffset = origWriteOff;
            return st;
        }
        progress += chunk;
        Args->MultipassOffset = (UINT)progress;
    }
    Args->DmaBufferWriteOffset = origWriteOff;
    Args->MultipassOffset = 0u;
    return STATUS_SUCCESS;
}

static NTSTATUS
PhoenixPagingBuildVirtualFill(_Inout_ BC250_DEVICE *Device,
                              _Inout_ DXGKARG_BUILDPAGINGBUFFER *Args)
{
    ULONGLONG total = Args->FillVirtual.FillSizeInBytes;
    ULONGLONG baseVa = Args->FillVirtual.DestinationVirtualAddress;
    ULONG pattern = Args->FillVirtual.FillPattern;
    ULONGLONG rootPhys;
    ULONGLONG progress;
    ULONG origWriteOff;

    if (total == 0ULL) {
        Args->MultipassOffset = 0u;
        return STATUS_SUCCESS;
    }
    if (total > (ULONGLONG)MAXULONG || baseVa > MAXULONGLONG - total) {
        return STATUS_INVALID_PARAMETER;
    }
    rootPhys = VidMmLookupContextRoot(Device, Args->hSystemContext);
    if (rootPhys == 0ULL) {
        return STATUS_INVALID_PARAMETER;
    }
    progress = (ULONGLONG)Args->MultipassOffset;
    if (progress > total) {
        return STATUS_INVALID_PARAMETER;
    }

    origWriteOff = Args->DmaBufferWriteOffset;
    while (progress < total) {
        ULONGLONG curVa = baseVa + progress;
        ULONGLONG rem = total - progress;
        ULONGLONG pa = 0ULL;
        BOOLEAN isSys = FALSE;
        ULONG pageStep;
        NTSTATUS st;

        if (!VidMmTranslate(Device, rootPhys, curVa, &pa, &isSys)) {
            Args->DmaBufferWriteOffset = origWriteOff;
            return STATUS_INVALID_PARAMETER;
        }
        pageStep = (ULONG)(PAGE_SIZE - (curVa & (PAGE_SIZE - 1ULL)));
        if ((ULONGLONG)pageStep > rem) {
            pageStep = (ULONG)rem;
        }

        if (!isSys) {
            ULONGLONG dstMc = 0ULL;
            ULONGLONG span = pageStep;

            /* Coalesce physically contiguous VRAM pages into a single SDMA fill packet. */
            while (span < rem && span < PHX_SDMA6_MAX_BYTES) {
                ULONGLONG nextVa = curVa + span;
                ULONGLONG nextPa = 0ULL;
                BOOLEAN nextSys = FALSE;
                ULONG nextStep;

                if (!VidMmTranslate(Device, rootPhys, nextVa, &nextPa, &nextSys) ||
                    nextSys || nextPa != pa + span)
                {
                    break;
                }
                nextStep = (ULONG)(PAGE_SIZE - (nextVa & (PAGE_SIZE - 1ULL)));
                if ((ULONGLONG)nextStep > rem - span) {
                    nextStep = (ULONG)(rem - span);
                }
                if (span + nextStep > PHX_SDMA6_MAX_BYTES) {
                    break;
                }
                span += nextStep;
            }
            if (!PhoenixPagingVramPaToMc(Device, pa, span, &dstMc)) {
                Args->DmaBufferWriteOffset = origWriteOff;
                return STATUS_INVALID_PARAMETER;
            }
            st = PhoenixPagingEmitSdmaFill(Args, dstMc, pattern, (uint32_t)span);
            if (!NT_SUCCESS(st)) {
                Args->DmaBufferWriteOffset = origWriteOff;
                return st;
            }
            progress += span;
        } else {
            PHOENIX_PAGING_SYS_OP sysOp;

            if ((pa & ~(PAGE_SIZE - 1ULL)) == 0ULL || pa >= BC250_PHX_DMA_PA_LIMIT) {
                Args->DmaBufferWriteOffset = origWriteOff;
                return STATUS_ACCESS_DENIED;
            }
            RtlZeroMemory(&sysOp, sizeof(sysOp));
            sysOp.DstAddr = pa;
            sysOp.Bytes = pageStep;
            sysOp.Pattern = pattern;
            sysOp.IsFill = 1u;
            sysOp.DstIsSys = 1u;
            st = PhoenixPagingEmitSysOp(Args, &sysOp);
            if (!NT_SUCCESS(st)) {
                Args->DmaBufferWriteOffset = origWriteOff;
                return st;
            }
            progress += pageStep;
        }
        Args->MultipassOffset = (UINT)progress;
    }
    Args->DmaBufferWriteOffset = origWriteOff;
    Args->MultipassOffset = 0u;
    return STATUS_SUCCESS;
}

static NTSTATUS
PhoenixPagingBuildPhysicalTransfer(_Inout_ BC250_DEVICE *Device,
                                   _Inout_ DXGKARG_BUILDPAGINGBUFFER *Args)
{
    ULONGLONG total = (ULONGLONG)Args->Transfer.TransferSize;
    UINT srcSeg = Args->Transfer.Source.SegmentId;
    UINT dstSeg = Args->Transfer.Destination.SegmentId;
    ULONGLONG xferOff = (ULONGLONG)Args->Transfer.TransferOffset;
    ULONGLONG srcBase = (ULONGLONG)Args->Transfer.Source.SegmentAddress.QuadPart;
    ULONGLONG dstBase = (ULONGLONG)Args->Transfer.Destination.SegmentAddress.QuadPart;
    ULONGLONG progress;
    ULONG origWriteOff;

    if (total == 0ULL) {
        Args->MultipassOffset = 0u;
        return STATUS_SUCCESS;
    }
    if (total > (ULONGLONG)MAXULONG ||
        Args->Transfer.Flags.Swizzle || Args->Transfer.Flags.Unswizzle ||
        Args->Transfer.Flags.Reserved)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (srcSeg != 0u) {
        if (srcBase > MAXULONGLONG - xferOff) {
            return STATUS_INVALID_PARAMETER;
        }
        srcBase += xferOff;
        if (!PhoenixPagingValidateLocalMc(Device, srcSeg, srcBase, total)) {
            return STATUS_INVALID_PARAMETER;
        }
    }
    if (dstSeg != 0u) {
        if (dstBase > MAXULONGLONG - xferOff) {
            return STATUS_INVALID_PARAMETER;
        }
        dstBase += xferOff;
        if (!PhoenixPagingValidateLocalMc(Device, dstSeg, dstBase, total)) {
            return STATUS_INVALID_PARAMETER;
        }
    }

    /* Never issue async SDMA writes targeting Segment 3 (TABLES): keep CPU page-table
     * updates and Segment 3 storage strictly coherent and race-free. */
    if (dstSeg == PHOENIX_WDDM_SEGMENT_TABLES) {
        ULONGLONG dstTablePa = (ULONGLONG)Device->VramPhysical.QuadPart +
                               (dstBase - Device->VramMcBase);
        if (srcSeg == PHOENIX_WDDM_SEGMENT_TABLES) {
            ULONGLONG srcTablePa = (ULONGLONG)Device->VramPhysical.QuadPart +
                                   (srcBase - Device->VramMcBase);
            NTSTATUS st = VidMmCopyTablesBytesCpu(Device, srcTablePa, dstTablePa, total);
            if (NT_SUCCESS(st)) {
                Args->MultipassOffset = 0u;
            }
            return st;
        }
        if (srcSeg == 0u) {
            NTSTATUS st = PhoenixPagingDrainQueue(Device);
            ULONGLONG done = 0ULL;
            if (!NT_SUCCESS(st)) {
                return st;
            }
            while (done < total) {
                ULONGLONG rem = total - done;
                ULONGLONG srcPa = 0ULL;
                ULONG sSlice = 0u;
                ULONG dSlice = (ULONG)(PAGE_SIZE - ((dstTablePa + done) & (PAGE_SIZE - 1ULL)));
                ULONG slice;

                if (!PhoenixPagingResolveMdlPage(Args->Transfer.Source.pMdl,
                                                 Args->Transfer.MdlOffset,
                                                 done, rem, &srcPa, &sSlice))
                {
                    return STATUS_INVALID_PARAMETER;
                }
                slice = (sSlice < dSlice) ? sSlice : dSlice;
                if ((ULONGLONG)slice > rem) {
                    slice = (ULONG)rem;
                }
                st = VidMmWriteTablesFromSysCpu(Device, dstTablePa + done, srcPa, slice);
                if (!NT_SUCCESS(st)) {
                    return st;
                }
                done += slice;
            }
            Args->MultipassOffset = 0u;
            return STATUS_SUCCESS;
        }
        GuardLog("phx: paging transfer to TABLES from seg=%u refused", srcSeg);
        return STATUS_NOT_SUPPORTED;
    }

    progress = (ULONGLONG)Args->MultipassOffset;
    if (progress > total) {
        return STATUS_INVALID_PARAMETER;
    }

    origWriteOff = Args->DmaBufferWriteOffset;
    if (srcSeg != 0u && dstSeg != 0u) {
        BOOLEAN overlapReverse = (dstBase > srcBase && (dstBase - srcBase) < total) ? TRUE : FALSE;

        while (progress < total) {
            ULONGLONG rem = total - progress;
            uint32_t chunk;
            ULONGLONG sAddr;
            ULONGLONG dAddr;
            NTSTATUS st;

            if (overlapReverse) {
                ULONGLONG gap = dstBase - srcBase;
                ULONGLONG step = (gap < rem) ? gap : rem;
                chunk = (step > PHX_SDMA6_MAX_BYTES) ? PHX_SDMA6_MAX_BYTES : (uint32_t)step;
                sAddr = srcBase + (rem - chunk);
                dAddr = dstBase + (rem - chunk);
            } else {
                chunk = (rem > PHX_SDMA6_MAX_BYTES) ? PHX_SDMA6_MAX_BYTES : (uint32_t)rem;
                sAddr = srcBase + progress;
                dAddr = dstBase + progress;
            }
            st = PhoenixPagingEmitSdmaCopy(Args, sAddr, dAddr, chunk);
            if (!NT_SUCCESS(st)) {
                Args->DmaBufferWriteOffset = origWriteOff;
                return st;
            }
            progress += chunk;
            Args->MultipassOffset = (UINT)progress;
        }
    } else {
        while (progress < total) {
            ULONGLONG rem = total - progress;
            ULONGLONG srcAddr = srcBase + progress;
            ULONGLONG dstAddr = dstBase + progress;
            ULONG slice = (rem > PAGE_SIZE) ? PAGE_SIZE : (ULONG)rem;
            PHOENIX_PAGING_SYS_OP sysOp;
            NTSTATUS st;

            if (srcSeg == 0u) {
                ULONG sSlice = 0u;
                if (!PhoenixPagingResolveMdlPage(Args->Transfer.Source.pMdl,
                                                 Args->Transfer.MdlOffset,
                                                 progress, rem, &srcAddr, &sSlice))
                {
                    Args->DmaBufferWriteOffset = origWriteOff;
                    return STATUS_INVALID_PARAMETER;
                }
                if (sSlice < slice) {
                    slice = sSlice;
                }
            }
            if (dstSeg == 0u) {
                ULONG dSlice = 0u;
                if (!PhoenixPagingResolveMdlPage(Args->Transfer.Destination.pMdl,
                                                 Args->Transfer.MdlOffset,
                                                 progress, rem, &dstAddr, &dSlice))
                {
                    Args->DmaBufferWriteOffset = origWriteOff;
                    return STATUS_INVALID_PARAMETER;
                }
                if (dSlice < slice) {
                    slice = dSlice;
                }
            }

            RtlZeroMemory(&sysOp, sizeof(sysOp));
            sysOp.SrcAddr = srcAddr;
            sysOp.DstAddr = dstAddr;
            sysOp.Bytes = slice;
            sysOp.IsFill = 0u;
            sysOp.SrcIsSys = (srcSeg == 0u) ? 1u : 0u;
            sysOp.DstIsSys = (dstSeg == 0u) ? 1u : 0u;

            st = PhoenixPagingEmitSysOp(Args, &sysOp);
            if (!NT_SUCCESS(st)) {
                Args->DmaBufferWriteOffset = origWriteOff;
                return st;
            }
            progress += slice;
            Args->MultipassOffset = (UINT)progress;
        }
    }
    Args->DmaBufferWriteOffset = origWriteOff;
    Args->MultipassOffset = 0u;
    return STATUS_SUCCESS;
}

static NTSTATUS
PhoenixPagingEmitVirtualChunk(_Inout_ BC250_DEVICE *Device,
                              _Inout_ DXGKARG_BUILDPAGINGBUFFER *Args,
                              ULONGLONG SrcPa,
                              BOOLEAN SrcSys,
                              ULONGLONG DstPa,
                              BOOLEAN DstSys,
                              ULONGLONG SpanBytes)
{
    if (SpanBytes == 0ULL || SpanBytes > PHX_SDMA6_MAX_BYTES) {
        return STATUS_INVALID_PARAMETER;
    }
    if (SrcSys == DstSys && SrcPa == DstPa) {
        return STATUS_SUCCESS;
    }

    if (!SrcSys && !DstSys) {
        ULONGLONG srcMc = 0ULL;
        ULONGLONG dstMc = 0ULL;
        if (!PhoenixPagingVramPaToMc(Device, SrcPa, SpanBytes, &srcMc) ||
            !PhoenixPagingVramPaToMc(Device, DstPa, SpanBytes, &dstMc))
        {
            return STATUS_INVALID_PARAMETER;
        }
        /* Guard against aliased upward physical overlap within this span. */
        if (dstMc > srcMc && (dstMc - srcMc) < SpanBytes) {
            ULONGLONG gap = dstMc - srcMc;
            ULONGLONG rem = SpanBytes;
            while (rem > 0ULL) {
                uint32_t sub = (rem > gap) ? (uint32_t)gap : (uint32_t)rem;
                NTSTATUS st = PhoenixPagingEmitSdmaCopy(Args,
                                                        srcMc + (rem - sub),
                                                        dstMc + (rem - sub),
                                                        sub);
                if (!NT_SUCCESS(st)) {
                    return st;
                }
                rem -= sub;
            }
            return STATUS_SUCCESS;
        }
        return PhoenixPagingEmitSdmaCopy(Args, srcMc, dstMc, (uint32_t)SpanBytes);
    }

    if (SpanBytes > PAGE_SIZE) {
        return STATUS_INVALID_PARAMETER;
    }
    if (SrcSys && ((SrcPa & ~(PAGE_SIZE - 1ULL)) == 0ULL || SrcPa >= BC250_PHX_DMA_PA_LIMIT)) {
        return STATUS_ACCESS_DENIED;
    }
    if (DstSys && ((DstPa & ~(PAGE_SIZE - 1ULL)) == 0ULL || DstPa >= BC250_PHX_DMA_PA_LIMIT)) {
        return STATUS_ACCESS_DENIED;
    }

    /* Guard against intra-page system physical overlap when DstPa > SrcPa. */
    if (SrcSys && DstSys && DstPa > SrcPa && (DstPa - SrcPa) < SpanBytes) {
        ULONGLONG gap = DstPa - SrcPa;
        ULONGLONG rem = SpanBytes;
        while (rem > 0ULL) {
            uint32_t sub = (rem > gap) ? (uint32_t)gap : (uint32_t)rem;
            PHOENIX_PAGING_SYS_OP sysOp;
            NTSTATUS st;

            RtlZeroMemory(&sysOp, sizeof(sysOp));
            sysOp.SrcAddr = SrcPa + (rem - sub);
            sysOp.DstAddr = DstPa + (rem - sub);
            sysOp.Bytes = sub;
            sysOp.IsFill = 0u;
            sysOp.SrcIsSys = 1u;
            sysOp.DstIsSys = 1u;
            st = PhoenixPagingEmitSysOp(Args, &sysOp);
            if (!NT_SUCCESS(st)) {
                return st;
            }
            rem -= sub;
        }
        return STATUS_SUCCESS;
    }

    {
        PHOENIX_PAGING_SYS_OP sysOp;

        RtlZeroMemory(&sysOp, sizeof(sysOp));
        if (SrcSys) {
            sysOp.SrcAddr = SrcPa;
            sysOp.SrcIsSys = 1u;
        } else if (!PhoenixPagingVramPaToMc(Device, SrcPa, SpanBytes, &sysOp.SrcAddr)) {
            return STATUS_INVALID_PARAMETER;
        }
        if (DstSys) {
            sysOp.DstAddr = DstPa;
            sysOp.DstIsSys = 1u;
        } else if (!PhoenixPagingVramPaToMc(Device, DstPa, SpanBytes, &sysOp.DstAddr)) {
            return STATUS_INVALID_PARAMETER;
        }
        sysOp.Bytes = (uint32_t)SpanBytes;
        sysOp.IsFill = 0u;
        return PhoenixPagingEmitSysOp(Args, &sysOp);
    }
}

static NTSTATUS
PhoenixPagingBuildVirtualTransfer(_Inout_ BC250_DEVICE *Device,
                                  _Inout_ DXGKARG_BUILDPAGINGBUFFER *Args)
{
    ULONGLONG total = Args->TransferVirtual.TransferSizeInBytes;
    ULONGLONG srcBaseVa = Args->TransferVirtual.SourceVirtualAddress;
    ULONGLONG dstBaseVa = Args->TransferVirtual.DestinationVirtualAddress;
    ULONGLONG rootPhys;
    ULONGLONG progress;
    ULONG origWriteOff;
    BOOLEAN overlapReverse;

    if (total == 0ULL || srcBaseVa == dstBaseVa) {
        Args->MultipassOffset = 0u;
        return STATUS_SUCCESS;
    }
    if (total > (ULONGLONG)MAXULONG ||
        srcBaseVa > MAXULONGLONG - total ||
        dstBaseVa > MAXULONGLONG - total)
    {
        return STATUS_INVALID_PARAMETER;
    }
    rootPhys = VidMmLookupContextRoot(Device, Args->hSystemContext);
    if (rootPhys == 0ULL) {
        return STATUS_INVALID_PARAMETER;
    }
    progress = (ULONGLONG)Args->MultipassOffset;
    if (progress > total) {
        return STATUS_INVALID_PARAMETER;
    }

    overlapReverse = (dstBaseVa > srcBaseVa && (dstBaseVa - srcBaseVa) < total) ? TRUE : FALSE;
    origWriteOff = Args->DmaBufferWriteOffset;

    if (overlapReverse) {
        ULONGLONG vaGap = dstBaseVa - srcBaseVa;

        while (progress < total) {
            ULONGLONG rem = total - progress;
            ULONGLONG srcEndVa = srcBaseVa + rem;
            ULONGLONG dstEndVa = dstBaseVa + rem;
            ULONG srcStep = (ULONG)(((srcEndVa - 1ULL) & (PAGE_SIZE - 1ULL)) + 1ULL);
            ULONG dstStep = (ULONG)(((dstEndVa - 1ULL) & (PAGE_SIZE - 1ULL)) + 1ULL);
            ULONG step = (srcStep < dstStep) ? srcStep : dstStep;
            ULONGLONG curSrcVa;
            ULONGLONG curDstVa;
            ULONGLONG srcPa = 0ULL;
            ULONGLONG dstPa = 0ULL;
            BOOLEAN srcSys = FALSE;
            BOOLEAN dstSys = FALSE;
            ULONGLONG span;
            NTSTATUS st;

            if ((ULONGLONG)step > rem) {
                step = (ULONG)rem;
            }
            if ((ULONGLONG)step > vaGap) {
                step = (ULONG)vaGap;
            }
            curSrcVa = srcEndVa - step;
            curDstVa = dstEndVa - step;
            if (!VidMmTranslate(Device, rootPhys, curSrcVa, &srcPa, &srcSys) ||
                !VidMmTranslate(Device, rootPhys, curDstVa, &dstPa, &dstSys))
            {
                Args->DmaBufferWriteOffset = origWriteOff;
                return STATUS_INVALID_PARAMETER;
            }

            span = step;
            if (!srcSys && !dstSys) {
                while (span < rem && span < vaGap && span < PHX_SDMA6_MAX_BYTES) {
                    ULONGLONG pSrcEnd = srcEndVa - span;
                    ULONGLONG pDstEnd = dstEndVa - span;
                    ULONG ps = (ULONG)(((pSrcEnd - 1ULL) & (PAGE_SIZE - 1ULL)) + 1ULL);
                    ULONG pd = (ULONG)(((pDstEnd - 1ULL) & (PAGE_SIZE - 1ULL)) + 1ULL);
                    ULONG pStep = (ps < pd) ? ps : pd;
                    ULONGLONG pSrcPa = 0ULL;
                    ULONGLONG pDstPa = 0ULL;
                    BOOLEAN pSrcSys = FALSE;
                    BOOLEAN pDstSys = FALSE;

                    if ((ULONGLONG)pStep > rem - span) {
                        pStep = (ULONG)(rem - span);
                    }
                    if ((ULONGLONG)pStep > vaGap - span) {
                        pStep = (ULONG)(vaGap - span);
                    }
                    if (span + pStep > PHX_SDMA6_MAX_BYTES) {
                        break;
                    }
                    if (!VidMmTranslate(Device, rootPhys, pSrcEnd - pStep, &pSrcPa, &pSrcSys) ||
                        !VidMmTranslate(Device, rootPhys, pDstEnd - pStep, &pDstPa, &pDstSys) ||
                        pSrcSys || pDstSys ||
                        pSrcPa + pStep != srcPa || pDstPa + pStep != dstPa)
                    {
                        break;
                    }
                    srcPa = pSrcPa;
                    dstPa = pDstPa;
                    span += pStep;
                }
            }

            st = PhoenixPagingEmitVirtualChunk(Device, Args, srcPa, srcSys, dstPa, dstSys, span);
            if (!NT_SUCCESS(st)) {
                Args->DmaBufferWriteOffset = origWriteOff;
                return st;
            }
            progress += span;
            Args->MultipassOffset = (UINT)progress;
        }
    } else {
        while (progress < total) {
            ULONGLONG curSrcVa = srcBaseVa + progress;
            ULONGLONG curDstVa = dstBaseVa + progress;
            ULONGLONG rem = total - progress;
            ULONGLONG srcPa = 0ULL;
            ULONGLONG dstPa = 0ULL;
            BOOLEAN srcSys = FALSE;
            BOOLEAN dstSys = FALSE;
            ULONG srcStep;
            ULONG dstStep;
            ULONG step;
            ULONGLONG span;
            NTSTATUS st;

            if (!VidMmTranslate(Device, rootPhys, curSrcVa, &srcPa, &srcSys) ||
                !VidMmTranslate(Device, rootPhys, curDstVa, &dstPa, &dstSys))
            {
                Args->DmaBufferWriteOffset = origWriteOff;
                return STATUS_INVALID_PARAMETER;
            }
            srcStep = (ULONG)(PAGE_SIZE - (curSrcVa & (PAGE_SIZE - 1ULL)));
            dstStep = (ULONG)(PAGE_SIZE - (curDstVa & (PAGE_SIZE - 1ULL)));
            step = (srcStep < dstStep) ? srcStep : dstStep;
            if ((ULONGLONG)step > rem) {
                step = (ULONG)rem;
            }

            span = step;
            if (!srcSys && !dstSys) {
                while (span < rem && span < PHX_SDMA6_MAX_BYTES) {
                    ULONGLONG nSrcPa = 0ULL;
                    ULONGLONG nDstPa = 0ULL;
                    BOOLEAN nSrcSys = FALSE;
                    BOOLEAN nDstSys = FALSE;
                    ULONG ns, nd, nStep;

                    if (!VidMmTranslate(Device, rootPhys, curSrcVa + span, &nSrcPa, &nSrcSys) ||
                        !VidMmTranslate(Device, rootPhys, curDstVa + span, &nDstPa, &nDstSys) ||
                        nSrcSys || nDstSys ||
                        nSrcPa != srcPa + span || nDstPa != dstPa + span)
                    {
                        break;
                    }
                    ns = (ULONG)(PAGE_SIZE - ((curSrcVa + span) & (PAGE_SIZE - 1ULL)));
                    nd = (ULONG)(PAGE_SIZE - ((curDstVa + span) & (PAGE_SIZE - 1ULL)));
                    nStep = (ns < nd) ? ns : nd;
                    if ((ULONGLONG)nStep > rem - span) {
                        nStep = (ULONG)(rem - span);
                    }
                    if (span + nStep > PHX_SDMA6_MAX_BYTES) {
                        break;
                    }
                    /* Do not coalesce across an aliased upward physical overlap. */
                    if (dstPa > srcPa && (dstPa - srcPa) < (span + nStep)) {
                        break;
                    }
                    span += nStep;
                }
            }

            st = PhoenixPagingEmitVirtualChunk(Device, Args, srcPa, srcSys, dstPa, dstSys, span);
            if (!NT_SUCCESS(st)) {
                Args->DmaBufferWriteOffset = origWriteOff;
                return st;
            }
            progress += span;
            Args->MultipassOffset = (UINT)progress;
        }
    }

    Args->DmaBufferWriteOffset = origWriteOff;
    Args->MultipassOffset = 0u;
    return STATUS_SUCCESS;
}

/* ---- Public Phoenix Paging / UMD Submit / Reset Entry Points ----------------------------------------------- */

NTSTATUS
PhoenixPagingStart(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *state;
    PHOENIX_PAGING_STATE *pg;
    OBJECT_ATTRIBUTES oa;
    NTSTATUS status;
    ULONG i;
    int rc;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    state = PhoenixPagingKmdState(Device);
    if (Device == NULL || state == NULL || state->Adapter == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (state->PagingState != NULL) {
        return STATUS_SUCCESS;
    }

    /* The old paging pool can be detached before the halt verdict. */
    {
        KIRQL irql;
        BOOLEAN held;
        KeAcquireSpinLock(&state->BridgeLock, &irql);
        held = (BOOLEAN)(state->HipRecovery[BC250_PHX_NODE_GFX].HeldVmid ||
                         state->HipRecovery[BC250_PHX_NODE_COMPUTE].HeldVmid ||
                         state->HipRecovery[BC250_PHX_NODE_VCN].HeldVmid);
        KeReleaseSpinLock(&state->BridgeLock, irql);
        if (held) return STATUS_DEVICE_NOT_READY;
    }
    pg = (PHOENIX_PAGING_STATE *)ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                                 sizeof(*pg),
                                                 PHOENIX_PAGING_TAG);
    if (pg == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    pg->Device = Device;
    pg->State = state;
    pg->VmidMembers = BC250_PHX_DRIVER_VMID_MASK_DEFAULT; /* 0x00FAu: VMIDs 1, 3..7 only */
    pg->RingVmFlushElideGate = (GuardReadSetting(L"EnableVmFlushElide", 1) != 0) ? TRUE : FALSE;
    pg->SystemMtypeUcActive = VidMmSystemMtypeUc(Device);
    Bc250VmFlushRingReset(&pg->GfxFlushState);
    Bc250VmFlushRingReset(&pg->ComputeFlushState);
    (void)VidMmBumpPteGen(Device);
    KeInitializeSpinLock(&pg->VmidLock);
    KeInitializeEvent(&pg->VmidRetireEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&pg->SdmaRetireEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&pg->GfxRetireEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&pg->ComputeRetireEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&pg->VcnRetireEvent, SynchronizationEvent, FALSE);

    KeInitializeSpinLock(&pg->QueueLock);
    KeInitializeEvent(&pg->WakeEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&pg->SpaceEvent, NotificationEvent, TRUE);
    KeInitializeEvent(&pg->DrainEvent, NotificationEvent, TRUE);
    pg->Stopping = FALSE;
    pg->WorkerBusy = FALSE;

    for (i = 0u; i < PHOENIX_SDMA_IB_POOL_SLOTS; i++) {
        rc = PhoenixHostAllocDmaBo(state,
                                   PAGE_SIZE,
                                   PAGE_SIZE,
                                   BC250_PHX_DMA_DOMAIN_GTT,
                                   &pg->SdmaIbPool[i].Bo);
        if (rc != NAGI_PHX_OK ||
            pg->SdmaIbPool[i].Bo.cpu_va == NULL ||
            (pg->SdmaIbPool[i].Bo.gpu_mc_addr & 31ULL) != 0ULL)
        {
            status = (rc != NAGI_PHX_OK)
                         ? (NTSTATUS)Bc250PhxErrorToNtStatus(rc)
                         : STATUS_DEVICE_CONFIGURATION_ERROR;
            goto Fail;
        }
        pg->SdmaIbPool[i].Allocated = TRUE;
    }

    {
        static const ULONG kSysWinCandidates[] = { PHOENIX_SYS_WINDOW_MAX_PAGES, 16u, 2u };
        ULONG wi;

        rc = NAGI_PHX_ERR_NOMEM;
        for (wi = 0u; wi < RTL_NUMBER_OF(kSysWinCandidates); wi++) {
            ULONG pages = kSysWinCandidates[wi];
            rc = PhoenixHostAllocDmaBo(state,
                                       (uint64_t)pages * PAGE_SIZE,
                                       PAGE_SIZE,
                                       BC250_PHX_DMA_DOMAIN_GTT,
                                       &pg->SysWindowBo);
            if (rc == NAGI_PHX_OK) {
                pg->SysWindowPages = pages;
                break;
            }
        }
    }
    if (rc != NAGI_PHX_OK || pg->SysWindowPages < 2u) {
        status = (rc != NAGI_PHX_OK)
                     ? (NTSTATUS)Bc250PhxErrorToNtStatus(rc)
                     : STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Fail;
    }
    pg->SysWindowAllocated = TRUE;
    if (pg->SysWindowBo.gpu_mc_addr < state->Inventory.gart_start) {
        status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Fail;
    }
    pg->SysWindowGartBasePage =
        (pg->SysWindowBo.gpu_mc_addr - state->Inventory.gart_start) >> PAGE_SHIFT;

    rc = PhoenixHostFlushGartTlb(state);
    if (rc != NAGI_PHX_OK) {
        status = (NTSTATUS)Bc250PhxErrorToNtStatus(rc);
        goto Fail;
    }

    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    status = PsCreateSystemThread(&pg->WorkerHandle,
                                  THREAD_ALL_ACCESS,
                                  &oa,
                                  NULL,
                                  NULL,
                                  PhoenixPagingWorkerThread,
                                  pg);
    if (!NT_SUCCESS(status)) {
        goto Fail;
    }
    status = ObReferenceObjectByHandle(pg->WorkerHandle,
                                       THREAD_ALL_ACCESS,
                                       *PsThreadType,
                                       KernelMode,
                                       &pg->WorkerThreadObj,
                                       NULL);
    if (!NT_SUCCESS(status)) {
        KIRQL oldIrql;
        KeAcquireSpinLock(&pg->QueueLock, &oldIrql);
        pg->Stopping = TRUE;
        KeSetEvent(&pg->WakeEvent, IO_NO_INCREMENT, FALSE);
        KeSetEvent(&pg->DrainEvent, IO_NO_INCREMENT, FALSE);
        KeReleaseSpinLock(&pg->QueueLock, oldIrql);
        KeSetEvent(&pg->SdmaRetireEvent, IO_NO_INCREMENT, FALSE);
        (void)ZwWaitForSingleObject(pg->WorkerHandle, FALSE, NULL);
        (void)ZwClose(pg->WorkerHandle);
        pg->WorkerHandle = NULL;
        goto Fail;
    }

    (void)InterlockedExchangePointer(&state->PagingState, pg);
    GuardLog("phx: paging start ok ibs=%u syswin=%lu vmid_mask=0x%04X vm_flush_elide=%u sys_mtype_uc=%u",
             PHOENIX_SDMA_IB_POOL_SLOTS, pg->SysWindowPages, pg->VmidMembers,
             pg->RingVmFlushElideGate ? 1u : 0u, pg->SystemMtypeUcActive ? 1u : 0u);
    return STATUS_SUCCESS;

Fail:
    if (pg->SysWindowAllocated) {
        PhoenixHostFreeDmaBo(state, &pg->SysWindowBo);
        pg->SysWindowAllocated = FALSE;
    }
    for (i = 0u; i < PHOENIX_SDMA_IB_POOL_SLOTS; i++) {
        if (pg->SdmaIbPool[i].Allocated) {
            PhoenixHostFreeDmaBo(state, &pg->SdmaIbPool[i].Bo);
            pg->SdmaIbPool[i].Allocated = FALSE;
        }
    }
    ExFreePoolWithTag(pg, PHOENIX_PAGING_TAG);
    return status;
}

void
PhoenixPagingStop(_Inout_ BC250_DEVICE *Device)
{
    PHOENIX_KMD_STATE *state = PhoenixPagingKmdState(Device);
    PHOENIX_PAGING_STATE *pg;
    BOOLEAN sdmaIdle = FALSE;
    KIRQL oldIrql;
    ULONG i;

    if (state == NULL || state->PagingState == NULL) {
        return;
    }
    pg = (PHOENIX_PAGING_STATE *)state->PagingState;

    KeAcquireSpinLock(&pg->QueueLock, &oldIrql);
    pg->Stopping = TRUE;
    KeSetEvent(&pg->WakeEvent, IO_NO_INCREMENT, FALSE);
    KeSetEvent(&pg->SpaceEvent, IO_NO_INCREMENT, FALSE);
    KeSetEvent(&pg->DrainEvent, IO_NO_INCREMENT, FALSE);
    KeReleaseSpinLock(&pg->QueueLock, oldIrql);

    KeSetEvent(&pg->SdmaRetireEvent, IO_NO_INCREMENT, FALSE);
    KeSetEvent(&pg->GfxRetireEvent, IO_NO_INCREMENT, FALSE);
    KeSetEvent(&pg->ComputeRetireEvent, IO_NO_INCREMENT, FALSE);
    KeSetEvent(&pg->VcnRetireEvent, IO_NO_INCREMENT, FALSE);
    PhoenixPagingSignalVmid(pg);

    if (pg->WorkerThreadObj != NULL) {
        (void)KeWaitForSingleObject(pg->WorkerThreadObj, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(pg->WorkerThreadObj);
        pg->WorkerThreadObj = NULL;
    }
    if (pg->WorkerHandle != NULL) {
        (void)ZwClose(pg->WorkerHandle);
        pg->WorkerHandle = NULL;
    }

    /* Detach state->PagingState atomically and flush all queued/running DPCs BEFORE
     * freeing pg so no concurrent WddmReportDpcRoutine / PhoenixKmdNodeBusy /
     * PhoenixKmdDpc still dereferences pg. */
    (void)InterlockedExchangePointer(&state->PagingState, NULL);
    KeFlushQueuedDpcs();

    /* Confirm SDMA hardware has retired all in-flight IBs before freeing SdmaIbPool[]
     * or SysWindowBo. If SDMA is not confirmed idle within 500 ms (or adapter is already
     * stopping), leave the BOs tracked in state->BoLedger so PhoenixKmdStop's
     * PhoenixHostReleaseTrackedBos(state, gpuHaltOk) frees or quarantines them safely. */
    if (state->Adapter != NULL && PhoenixKmdIsActive(Device)) {
        ULONGLONG startTicks = KeQueryInterruptTime();
        ULONGLONG budgetTicks = 500ULL * 10000ULL;
        ULONG spin = 0u;

        (void)KeWaitForSingleObject(&state->SdmaSubmitMutex, Executive, KernelMode, FALSE, NULL);
        for (;;) {
            uint32_t comp = 0u;
            uint32_t sub = 0u;
            int rc = nagi_phx_queue_read_fence(state->Adapter, NAGI_PHX_QUEUE_SDMA, &comp, &sub);
            if (rc != NAGI_PHX_OK) {
                break;
            }
            if (comp == sub) {
                sdmaIdle = TRUE;
                break;
            }
            if ((KeQueryInterruptTime() - startTicks) >= budgetTicks) {
                break;
            }
            if (spin < 20u) {
                KeStallExecutionProcessor(50u);
                spin++;
            } else {
                LARGE_INTEGER delay;
                delay.QuadPart = -10000LL; /* 1 ms */
                (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
            }
        }
        (void)KeReleaseMutex(&state->SdmaSubmitMutex, FALSE);
    }

    if (sdmaIdle) {
        if (pg->SysWindowAllocated) {
            PhoenixHostFreeDmaBo(state, &pg->SysWindowBo);
            pg->SysWindowAllocated = FALSE;
        }
        for (i = 0u; i < PHOENIX_SDMA_IB_POOL_SLOTS; i++) {
            if (pg->SdmaIbPool[i].Allocated) {
                PhoenixHostFreeDmaBo(state, &pg->SdmaIbPool[i].Bo);
                pg->SdmaIbPool[i].Allocated = FALSE;
            }
        }
    } else {
        if (pg->SysWindowAllocated) {
            PhoenixKmdDeferPagingBo(state, &pg->SysWindowBo);
            pg->SysWindowAllocated = FALSE;
        }
        for (i = 0u; i < PHOENIX_SDMA_IB_POOL_SLOTS; i++) {
            if (pg->SdmaIbPool[i].Allocated) {
                PhoenixKmdDeferPagingBo(state, &pg->SdmaIbPool[i].Bo);
                pg->SdmaIbPool[i].Allocated = FALSE;
            }
        }
        GuardLog("phx: paging stop sdma not confirmed idle; deferred BO release until GPU halt");
    }

    Bc250VmFlushRingReset(&pg->GfxFlushState);
    Bc250VmFlushRingReset(&pg->ComputeFlushState);
    (void)VidMmBumpPteGen(Device);
    GuardLog("phx: paging stop ok flushes=%ld elided=%ld ctx_elided=%ld mem_sync_elided=%ld",
             pg->RingVmFlushes, pg->RingVmFlushesElided,
             pg->RingCtxSwitchesElided, pg->RingMemSyncsElided);
    ExFreePoolWithTag(pg, PHOENIX_PAGING_TAG);
}

static NTSTATUS
PhoenixPagingBuildApertureOp(_Inout_ BC250_DEVICE *Device,
                             _Inout_ PHOENIX_KMD_STATE *State,
                             _Inout_ DXGKARG_BUILDPAGINGBUFFER *Args,
                             BOOLEAN IsUnmap)
{
    SIZE_T offsetInPages;
    SIZE_T numPages;
    SIZE_T aperturePages;

    if (State->OsApertureGartOffset == 0ULL || State->OsApertureBytes == 0ULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    aperturePages = (SIZE_T)(State->OsApertureBytes >> PAGE_SHIFT);

    if (IsUnmap) {
        ULONGLONG dummyPa;

        if (Args->UnmapApertureSegment.SegmentId != PHOENIX_WDDM_SEGMENT_APERTURE) {
            return STATUS_INVALID_PARAMETER;
        }
        offsetInPages = Args->UnmapApertureSegment.OffsetInPages;
        numPages = Args->UnmapApertureSegment.NumberOfPages;
        dummyPa = (ULONGLONG)Args->UnmapApertureSegment.DummyPage.QuadPart;
        if (numPages == 0u) {
            return STATUS_SUCCESS;
        }
        if (offsetInPages >= aperturePages || numPages > (aperturePages - offsetInPages)) {
            return STATUS_INVALID_PARAMETER;
        }
        if (!Bc250DmaPageAddressValid(dummyPa, 44u)) {
            return STATUS_ACCESS_DENIED;
        }

        if (Args->pDmaBuffer != NULL && Args->pDmaBufferPrivateData != NULL) {
            PHOENIX_PAGING_UNMAP_APERTURE_OP op;
            ULONG origWriteOff = Args->DmaBufferWriteOffset;
            NTSTATUS st;

            if (offsetInPages > MAXULONG || numPages > MAXULONG) {
                return STATUS_INVALID_PARAMETER;
            }
            RtlZeroMemory(&op, sizeof(op));
            op.DummyPagePa = dummyPa;
            op.OffsetInPages = (uint32_t)offsetInPages;
            op.NumberOfPages = (uint32_t)numPages;

            st = PhoenixPagingEmitRecord(Args,
                                         PHOENIX_PAGING_REC_UNMAP_APERTURE,
                                         0u,
                                         &op,
                                         (uint32_t)sizeof(op),
                                         4u);
            Args->DmaBufferWriteOffset = origWriteOff;
            return st;
        }

        {
            NTSTATUS st = PhoenixPagingDrainQueue(Device);
            if (!NT_SUCCESS(st)) {
                return st;
            }
            (void)VidMmBumpPteGen(Device);
            st = PhoenixHostProgramOsAperturePages(State,
                                                   offsetInPages,
                                                   numPages,
                                                   NULL,
                                                   dummyPa,
                                                   FALSE,
                                                   TRUE);
            (void)VidMmBumpPteGen(Device);
            return st;
        }
    }

    /* MAP_APERTURE_SEGMENT: extract and validate 64-bit page PAs directly here while pMdl
     * is guaranteed valid, emitting them inline with MultipassOffset chunking (never storing
     * PMDL pointers in PrivateData). */
    {
        PMDL mdl;
        SIZE_T mdlOffset;
        SIZE_T mdlPages;
        const PFN_NUMBER *pfns;
        BOOLEAN cacheCoherent;
        SIZE_T progress;
        SIZE_T i;

        if (Args->MapApertureSegment.SegmentId != PHOENIX_WDDM_SEGMENT_APERTURE ||
            Args->MapApertureSegment.Flags.Reserved != 0u)
        {
            return STATUS_INVALID_PARAMETER;
        }
        offsetInPages = Args->MapApertureSegment.OffsetInPages;
        numPages = Args->MapApertureSegment.NumberOfPages;
        mdl = Args->MapApertureSegment.pMdl;
        mdlOffset = (SIZE_T)Args->MapApertureSegment.MdlOffset;
        cacheCoherent = Args->MapApertureSegment.Flags.CacheCoherent ? TRUE : FALSE;

        if (numPages == 0u) {
            Args->MultipassOffset = 0u;
            return STATUS_SUCCESS;
        }
        if (offsetInPages >= aperturePages || numPages > (aperturePages - offsetInPages)) {
            return STATUS_INVALID_PARAMETER;
        }
        if (mdl == NULL) {
            return STATUS_INVALID_PARAMETER;
        }
        mdlPages = (SIZE_T)ADDRESS_AND_SIZE_TO_SPAN_PAGES(MmGetMdlVirtualAddress(mdl),
                                                          MmGetMdlByteCount(mdl));
        if (mdlOffset >= mdlPages || numPages > (mdlPages - mdlOffset)) {
            return STATUS_INVALID_PARAMETER;
        }
        pfns = MmGetMdlPfnArray(mdl);
        if (pfns == NULL) {
            return STATUS_INVALID_PARAMETER;
        }

        progress = (SIZE_T)Args->MultipassOffset;
        if (progress > numPages) {
            return STATUS_INVALID_PARAMETER;
        }
        if (progress == numPages) {
            Args->MultipassOffset = 0u;
            return STATUS_SUCCESS;
        }

        for (i = progress; i < numPages; i++) {
            ULONGLONG pfn = (ULONGLONG)pfns[mdlOffset + i];
            if (pfn == 0ULL || pfn >= (BC250_PHX_DMA_PA_LIMIT >> PAGE_SHIFT)) {
                return STATUS_ACCESS_DENIED;
            }
        }

        if (Args->pDmaBuffer != NULL && Args->pDmaBufferPrivateData != NULL) {
            uint32_t usedPrivate;
            uint32_t jobAvail;
            uint32_t privAvail;
            uint32_t hdrOverhead;
            SIZE_T maxPages;
            SIZE_T remPages;
            SIZE_T chunkPages;
            uint32_t payloadBytes;
            uint32_t recBytes;
            PHOENIX_PAGING_JOB_HDR hdr;
            PHOENIX_PAGING_MAP_APERTURE_HDR mapHdr;
            PUCHAR priv;

            if (offsetInPages > MAXULONG || numPages > MAXULONG) {
                return STATUS_INVALID_PARAMETER;
            }
            if (Args->DmaBufferPrivateDataSize > PAGING_PRIVATE_BUFFER_BYTES) {
                return STATUS_INVALID_PARAMETER;
            }
            usedPrivate = PAGING_PRIVATE_BUFFER_BYTES - Args->DmaBufferPrivateDataSize;
            if (usedPrivate >= PHOENIX_PAGING_JOB_MAX_BYTES) {
                return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
            }
            if (Args->DmaBufferWriteOffset >= PHOENIX_PAGING_DMA_CAP_BYTES ||
                4u > (PHOENIX_PAGING_DMA_CAP_BYTES - Args->DmaBufferWriteOffset) ||
                Args->DmaSize < 4u)
            {
                return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
            }

            jobAvail = PHOENIX_PAGING_JOB_MAX_BYTES - usedPrivate;
            privAvail = (Args->DmaBufferPrivateDataSize < jobAvail)
                            ? Args->DmaBufferPrivateDataSize
                            : jobAvail;
            hdrOverhead = (uint32_t)sizeof(PHOENIX_PAGING_JOB_HDR) +
                          (uint32_t)sizeof(PHOENIX_PAGING_MAP_APERTURE_HDR);
            if (privAvail < hdrOverhead + (uint32_t)sizeof(uint64_t)) {
                return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
            }

            maxPages = (SIZE_T)((privAvail - hdrOverhead) / (uint32_t)sizeof(uint64_t));
            if (maxPages > PHOENIX_PAGING_MAP_APERTURE_MAX_PAGES) {
                maxPages = PHOENIX_PAGING_MAP_APERTURE_MAX_PAGES;
            }
            remPages = numPages - progress;
            chunkPages = (remPages < maxPages) ? remPages : maxPages;
            payloadBytes = (uint32_t)sizeof(PHOENIX_PAGING_MAP_APERTURE_HDR) +
                           (uint32_t)(chunkPages * sizeof(uint64_t));
            recBytes = (uint32_t)sizeof(PHOENIX_PAGING_JOB_HDR) + payloadBytes;

            hdr.Magic = PHOENIX_PAGING_JOB_MAGIC;
            hdr.Kind = PHOENIX_PAGING_REC_MAP_APERTURE;
            hdr.PayloadBytes = payloadBytes;
            hdr.DwordCount = (uint32_t)chunkPages;

            RtlZeroMemory(&mapHdr, sizeof(mapHdr));
            mapHdr.OffsetInPages = (uint32_t)(offsetInPages + progress);
            mapHdr.PageCount = (uint32_t)chunkPages;
            mapHdr.CacheCoherent = cacheCoherent ? 1u : 0u;

            priv = (PUCHAR)Args->pDmaBufferPrivateData;
            RtlCopyMemory(priv, &hdr, sizeof(hdr));
            RtlCopyMemory(priv + sizeof(hdr), &mapHdr, sizeof(mapHdr));
            for (i = 0u; i < chunkPages; i++) {
                uint64_t pa = ((uint64_t)pfns[mdlOffset + progress + i]) << PAGE_SHIFT;
                RtlCopyMemory(priv + sizeof(hdr) + sizeof(mapHdr) + (i * sizeof(uint64_t)),
                              &pa,
                              sizeof(pa));
            }

            Args->pDmaBufferPrivateData = priv + recBytes;
            Args->DmaBufferPrivateDataSize -= recBytes;
            if (Args->DmaBufferPrivateDataSize >= sizeof(uint32_t)) {
                *(uint32_t *)Args->pDmaBufferPrivateData = 0u;
            }
            RtlZeroMemory(Args->pDmaBuffer, 4u);
            Args->pDmaBuffer = (PUCHAR)Args->pDmaBuffer + 4u;
            Args->DmaSize -= 4u;

            progress += chunkPages;
            if (progress < numPages) {
                Args->MultipassOffset = (UINT)progress;
                return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
            }
            Args->MultipassOffset = 0u;
            return STATUS_SUCCESS;
        }

        /* Synchronous non-DMA fallback: drain all queued paging work and SDMA hardware first,
         * then program extracted page PAs in bounded stack batches. */
        {
            NTSTATUS st = PhoenixPagingDrainQueue(Device);
            uint64_t pageBatch[64];
            SIZE_T done = progress;

            if (!NT_SUCCESS(st)) {
                return st;
            }
            while (done < numPages) {
                SIZE_T batch = numPages - done;
                if (batch > RTL_NUMBER_OF(pageBatch)) {
                    batch = RTL_NUMBER_OF(pageBatch);
                }
                for (i = 0u; i < batch; i++) {
                    pageBatch[i] = ((uint64_t)pfns[mdlOffset + done + i]) << PAGE_SHIFT;
                }
                (void)VidMmBumpPteGen(Device);
                st = PhoenixHostProgramOsAperturePages(State,
                                                       offsetInPages + done,
                                                       batch,
                                                       pageBatch,
                                                       0ULL,
                                                       cacheCoherent,
                                                       FALSE);
                (void)VidMmBumpPteGen(Device);
                if (!NT_SUCCESS(st)) {
                    return st;
                }
                done += batch;
            }
            Args->MultipassOffset = 0u;
            return STATUS_SUCCESS;
        }
    }
}

NTSTATUS
PhoenixWddmBuildPagingBuffer(_Inout_ BC250_DEVICE *Device,
                             _Inout_ DXGKARG_BUILDPAGINGBUFFER *Args)
{
    PHOENIX_KMD_STATE *state;
    PHOENIX_PAGING_STATE *pg;
    NTSTATUS status;

    if (Device == NULL || Args == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    state = PhoenixPagingKmdState(Device);
    if (state == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    pg = PhoenixPagingStateOf(Device);
    if (!PhoenixKmdIsLiveWddm(Device) || state->Adapter == NULL || pg == NULL || pg->Stopping) {
        /* TDR window (between ResetFromTimeout and RestartFromTimeout) or stopped adapter:
         * complete CPU-side GART/Segment-3 teardown and metadata ops with ZERO HW commands
         * or HW TLB flushes so VidMm never hits Bug Check 0x10E. */
        switch (Args->Operation) {
        case DXGK_OPERATION_UNMAP_APERTURE_SEGMENT:
            if (Args->UnmapApertureSegment.SegmentId == PHOENIX_WDDM_SEGMENT_APERTURE &&
                Args->UnmapApertureSegment.NumberOfPages > 0u &&
                InterlockedCompareExchange(&state->Phase, 0L, 0L) != (LONG)PHOENIX_PHASE_STARTED &&
                state->GartPdBo.cpu_va != NULL &&
                state->OsApertureGartOffset != 0ULL &&
                state->OsApertureBytes != 0ULL)
            {
                (void)PhoenixHostProgramOsAperturePages(
                    state,
                    Args->UnmapApertureSegment.OffsetInPages,
                    Args->UnmapApertureSegment.NumberOfPages,
                    NULL,
                    (ULONGLONG)Args->UnmapApertureSegment.DummyPage.QuadPart,
                    FALSE,
                    TRUE);
            }
            return STATUS_SUCCESS;

        case DXGK_OPERATION_UPDATE_PAGE_TABLE:
            status = VidMmUpdatePageTable(Device, &Args->UpdatePageTable);
            if (NT_SUCCESS(status)) {
                KeMemoryBarrier();
                (void)VidMmBumpPteGen(Device);
            }
            return status;

        case DXGK_OPERATION_COPY_PAGE_TABLE_ENTRIES:
            return VidMmCopyPageTableCpu(Device, Args);

        case DXGK_OPERATION_FLUSH_TLB:
            (void)VidMmBumpPteGen(Device);
            return STATUS_SUCCESS;

        case DXGK_OPERATION_MAP_APERTURE_SEGMENT:
        case DXGK_OPERATION_FILL:
        case DXGK_OPERATION_VIRTUAL_FILL:
        case DXGK_OPERATION_TRANSFER:
        case DXGK_OPERATION_VIRTUAL_TRANSFER:
            Args->MultipassOffset = 0u;
            return STATUS_SUCCESS;

        case DXGK_OPERATION_SIGNAL_MONITORED_FENCE:
        case DXGK_OPERATION_NOTIFY_RESIDENCY:
        case DXGK_OPERATION_DISCARD_CONTENT:
        case DXGK_OPERATION_INIT_CONTEXT_RESOURCE:
        case DXGK_OPERATION_UPDATE_CONTEXT_ALLOCATION:
            return STATUS_SUCCESS;

        case DXGK_OPERATION_MAP_APERTURE_SEGMENT2:
            return STATUS_NOT_SUPPORTED;

        default:
            return STATUS_SUCCESS;
        }
    }

    switch (Args->Operation) {
    case DXGK_OPERATION_MAP_APERTURE_SEGMENT:
        return PhoenixPagingBuildApertureOp(Device, state, Args, FALSE);

    case DXGK_OPERATION_UNMAP_APERTURE_SEGMENT:
        return PhoenixPagingBuildApertureOp(Device, state, Args, TRUE);

    case DXGK_OPERATION_MAP_APERTURE_SEGMENT2:
        return STATUS_NOT_SUPPORTED;

    case DXGK_OPERATION_UPDATE_PAGE_TABLE:
        /* Phase 1 Option A: Segment 3 (TABLES) is CPU-visible; update both CPU_VIRTUAL
         * and GPU_PHYSICAL synchronously via VidMmUpdatePageTable. */
        status = VidMmUpdatePageTable(Device, &Args->UpdatePageTable);
        if (NT_SUCCESS(status)) {
            KeMemoryBarrier();
            (void)VidMmBumpPteGen(Device);
        }
        return status;

    case DXGK_OPERATION_COPY_PAGE_TABLE_ENTRIES:
        return VidMmCopyPageTableCpu(Device, Args);

    case DXGK_OPERATION_FLUSH_TLB:
        if (state->FlushInvEngAllocated || state->MmhubFlushInvEngAllocated) {
            ULONGLONG rootPhys = 0ULL;
            unsigned flushMask;
            KIRQL oldIrql;
            uint32_t v;

            (void)VidMmRootPhysical(Device, &Args->FlushTlb.RootPageTableAddress, &rootPhys);
            KeAcquireSpinLock(&pg->VmidLock, &oldIrql);
            flushMask = Bc250VmidFlushMask(&pg->VmidTable, pg->VmidMembers, rootPhys) &
                        pg->VmidMembers;
            KeReleaseSpinLock(&pg->VmidLock, oldIrql);

            /* Flush ONLY driver user VMIDs (subset of 0x00FAu) via the allocated non-MES
             * invalidation engines (GFXHUB0 and, when VCN is live, MMHUB0). */
            for (v = 1u; v <= 7u; v++) {
                if ((flushMask & (1u << v)) != 0u) {
                    if (state->FlushInvEngAllocated) {
                        (void)nagi_phx_addr_flush_gpu_tlb(state->Adapter,
                                                          v,
                                                          NAGI_PHX_HUB_GFX0,
                                                          state->FlushInvEng);
                    }
                    if (state->MmhubFlushInvEngAllocated) {
                        (void)nagi_phx_addr_flush_gpu_tlb(state->Adapter,
                                                          v,
                                                          NAGI_PHX_HUB_MM0,
                                                          state->MmhubFlushInvEng);
                    }
                }
            }
        }
        (void)VidMmBumpPteGen(Device);
        return STATUS_SUCCESS;

    case DXGK_OPERATION_FILL:
        return PhoenixPagingBuildPhysicalFill(Device, Args);

    case DXGK_OPERATION_VIRTUAL_FILL:
        return PhoenixPagingBuildVirtualFill(Device, Args);

    case DXGK_OPERATION_TRANSFER:
        return PhoenixPagingBuildPhysicalTransfer(Device, Args);

    case DXGK_OPERATION_VIRTUAL_TRANSFER:
        return PhoenixPagingBuildVirtualTransfer(Device, Args);

    case DXGK_OPERATION_SIGNAL_MONITORED_FENCE:
    case DXGK_OPERATION_NOTIFY_RESIDENCY:
    case DXGK_OPERATION_DISCARD_CONTENT:
    case DXGK_OPERATION_INIT_CONTEXT_RESOURCE:
    case DXGK_OPERATION_UPDATE_CONTEXT_ALLOCATION:
        return STATUS_SUCCESS;

    default:
        GuardLog("phx: paging build op=%u st=0x%08X",
                 (ULONG)Args->Operation, (ULONG)STATUS_SUCCESS);
        return STATUS_SUCCESS;
    }
}

/* Measure contiguous valid PHOENIX_PAGING_JOB_HDR records at the start of PrivateData. */
static NTSTATUS
PhoenixPagingScanPrivateData(_In_opt_ const VOID *PrivateData,
                             UINT PrivateDataSize,
                             _Out_ uint32_t *OutValidBytes)
{
    const uint8_t *buf;
    uint32_t off = 0u;

    *OutValidBytes = 0u;
    if (PrivateData == NULL || PrivateDataSize < sizeof(PHOENIX_PAGING_JOB_HDR)) {
        return STATUS_SUCCESS;
    }
    buf = (const uint8_t *)PrivateData;

    while (off + (uint32_t)sizeof(PHOENIX_PAGING_JOB_HDR) <= PrivateDataSize) {
        PHOENIX_PAGING_JOB_HDR hdr;
        uint32_t recEnd;

        RtlCopyMemory(&hdr, buf + off, sizeof(hdr));
        if (hdr.Magic != PHOENIX_PAGING_JOB_MAGIC) {
            break;
        }
        if (hdr.PayloadBytes == 0u ||
            (hdr.PayloadBytes & 3u) != 0u ||
            hdr.PayloadBytes > PrivateDataSize - (off + (uint32_t)sizeof(hdr)))
        {
            return STATUS_INVALID_PARAMETER;
        }
        if (hdr.Kind == PHOENIX_PAGING_REC_SDMA) {
            if (hdr.DwordCount == 0u ||
                hdr.DwordCount > (hdr.PayloadBytes / sizeof(uint32_t)) ||
                hdr.DwordCount > PHOENIX_SDMA_IB_USABLE_DWORDS)
            {
                return STATUS_INVALID_PARAMETER;
            }
        } else if (hdr.Kind == PHOENIX_PAGING_REC_SYS) {
            if (hdr.PayloadBytes != sizeof(PHOENIX_PAGING_SYS_OP)) {
                return STATUS_INVALID_PARAMETER;
            }
        } else if (hdr.Kind == PHOENIX_PAGING_REC_MAP_APERTURE) {
            PHOENIX_PAGING_MAP_APERTURE_HDR mapHdr;
            if (hdr.PayloadBytes <= sizeof(mapHdr)) {
                return STATUS_INVALID_PARAMETER;
            }
            RtlCopyMemory(&mapHdr, buf + off + sizeof(hdr), sizeof(mapHdr));
            if (mapHdr.PageCount == 0u ||
                mapHdr.PageCount > PHOENIX_PAGING_MAP_APERTURE_MAX_PAGES ||
                hdr.PayloadBytes != (uint32_t)sizeof(mapHdr) +
                                    (mapHdr.PageCount * (uint32_t)sizeof(uint64_t)))
            {
                return STATUS_INVALID_PARAMETER;
            }
        } else if (hdr.Kind == PHOENIX_PAGING_REC_UNMAP_APERTURE) {
            PHOENIX_PAGING_UNMAP_APERTURE_OP unmapOp;
            if (hdr.PayloadBytes != sizeof(unmapOp)) {
                return STATUS_INVALID_PARAMETER;
            }
            RtlCopyMemory(&unmapOp, buf + off + sizeof(hdr), sizeof(unmapOp));
            if (unmapOp.NumberOfPages == 0u) {
                return STATUS_INVALID_PARAMETER;
            }
        } else {
            return STATUS_INVALID_PARAMETER;
        }
        recEnd = off + (uint32_t)sizeof(hdr) + hdr.PayloadBytes;
        if (recEnd > PHOENIX_PAGING_JOB_MAX_BYTES) {
            return STATUS_INVALID_PARAMETER;
        }
        off = recEnd;
    }
    *OutValidBytes = off;
    return STATUS_SUCCESS;
}

NTSTATUS
PhoenixWddmSubmitPaging(_Inout_ BC250_DEVICE *Device,
                        _In_opt_ const VOID *PrivateData,
                        UINT PrivateDataSize,
                        UINT SubmissionFenceId)
{
    PHOENIX_PAGING_STATE *pg;
    uint32_t validBytes = 0u;
    NTSTATUS status;
    BOOLEAN waitStarted = FALSE;
    ULONGLONG startTicks = 0ULL;
    ULONGLONG budgetTicks = (ULONGLONG)PHOENIX_BRIDGE_WAIT_BUDGET_MS * 10000ULL;

    /* Safe at BOTH PASSIVE_LEVEL and DISPATCH_LEVEL (zero PASSIVE-only calls at DISPATCH). */
    if (Device == NULL || SubmissionFenceId == 0u || !PhoenixKmdIsLiveWddm(Device)) {
        return STATUS_DEVICE_NOT_READY;
    }
    pg = PhoenixPagingStateOf(Device);
    if (pg == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }

    status = PhoenixPagingScanPrivateData(PrivateData, PrivateDataSize, &validBytes);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    for (;;) {
        KIRQL oldIrql;

        KeAcquireSpinLock(&pg->QueueLock, &oldIrql);
        if (pg->Stopping) {
            KeReleaseSpinLock(&pg->QueueLock, oldIrql);
            return STATUS_DEVICE_NOT_READY;
        }
        if (pg->QueueCount < PHOENIX_PAGING_QUEUE_CAPACITY) {
            PHOENIX_PAGING_QUEUE_ITEM *slot = &pg->Queue[pg->QueueTail];
            slot->FenceId = SubmissionFenceId;
            slot->PayloadBytes = validBytes;
            if (validBytes > 0u) {
                RtlCopyMemory(slot->Payload, PrivateData, validBytes);
            }
            pg->QueueTail = (pg->QueueTail + 1u) % PHOENIX_PAGING_QUEUE_CAPACITY;
            pg->QueueCount++;
            if (validBytes > 0u) {
                (void)VidMmBumpPteGen(Device);
            }
            KeClearEvent(&pg->DrainEvent);
            if (pg->QueueCount >= PHOENIX_PAGING_QUEUE_CAPACITY) {
                KeClearEvent(&pg->SpaceEvent);
            }
            KeSetEvent(&pg->WakeEvent, IO_NO_INCREMENT, FALSE);
            KeReleaseSpinLock(&pg->QueueLock, oldIrql);
            return STATUS_SUCCESS;
        }
        KeReleaseSpinLock(&pg->QueueLock, oldIrql);

        if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
            return STATUS_DEVICE_BUSY;
        }
        if (!waitStarted) {
            startTicks = KeQueryInterruptTime();
            waitStarted = TRUE;
        } else if ((KeQueryInterruptTime() - startTicks) >= budgetTicks) {
            return STATUS_DEVICE_BUSY;
        }
        {
            LARGE_INTEGER timeout;
            timeout.QuadPart = -((LONGLONG)PHOENIX_WAIT_SLICE_MS * 10000LL);
            (void)KeWaitForSingleObject(&pg->SpaceEvent, Executive, KernelMode, FALSE, &timeout);
        }
    }
}

NTSTATUS
PhoenixWddmSubmitUmd(_Inout_ BC250_DEVICE *Device,
                     UINT NodeOrdinal,
                     ULONGLONG RootPhysical,
                     ULONGLONG ContextId,
                     _In_ const BC250_HIP_JOURNAL_OWNER *Owner,
                     _In_ const VOID *PrivateData,
                     UINT PrivateDataSize,
                     UINT SubmissionFenceId)
{
    PHOENIX_KMD_STATE *state;
    PHOENIX_PAGING_STATE *pg;
    PKMUTEX submitMutex;
    PKEVENT nodeRetireEvent;
    PHOENIX_UMD_NODE_SCRATCH *scratch;
    BC250_VM_FLUSH_RING_STATE *flushState;
    BC250_PHX_COMPLETION_EVENT early[PHOENIX_EARLY_BATCH_MAX];
    ULONG earlyCount = 0u;
    BC250_PHX_SUBMIT_TICKET ticket;
    ULONGLONG hipId = 0;
    BOOLEAN admitted;
    BC250_PHX_BRIDGE_STATUS published;
    uint32_t vmid = 0u;
    BOOLEAN claimed = TRUE;
    ULONGLONG claimGen = 0ULL;
    BOOLEAN pagingBefore = FALSE;
    LONG64 pteGenBefore = 0LL;
    BOOLEAN vmFlushNeeded = TRUE;
    BOOLEAN ctxSwitchNeeded = TRUE;
    BOOLEAN memSyncElided = FALSE;
    uint64_t submitPdAddr = 0ULL;
    uint32_t submitFlags = 0u;
    uint32_t hwSeq = 0u;
    NagiPhxSubmitOutcome outcome = {0};
    int blobSt;
    int rc;
    NTSTATUS status;
    ULONG spin = 0u;
    BOOLEAN waitStarted = FALSE;
    ULONGLONG startTicks = 0ULL;
    ULONGLONG budgetTicks = (ULONGLONG)PHOENIX_BRIDGE_WAIT_BUDGET_MS * 10000ULL;
    KIRQL oldIrql;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (Device == NULL || PrivateData == NULL || PrivateDataSize == 0u ||
        RootPhysical == 0ULL || SubmissionFenceId == 0u ||
        (NodeOrdinal != BC250_PHX_NODE_GFX &&
         NodeOrdinal != BC250_PHX_NODE_COMPUTE &&
         NodeOrdinal != BC250_PHX_NODE_VCN))
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (!PhoenixKmdIsLiveWddm(Device)) {
        return STATUS_DEVICE_NOT_READY;
    }
    state = PhoenixPagingKmdState(Device);
    pg = PhoenixPagingStateOf(Device);
    if (state == NULL || state->Adapter == NULL || pg == NULL || pg->Stopping) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (NodeOrdinal == BC250_PHX_NODE_VCN && !state->VcnLive) {
        return STATUS_INVALID_PARAMETER;
    }

    submitMutex = PhoenixNodeSubmitMutex(state, NodeOrdinal);
    nodeRetireEvent = PhoenixNodeRetireEvent(pg, NodeOrdinal);
    scratch = &pg->UmdScratch[PhoenixUmdNodeSlot(NodeOrdinal)];
    flushState = (NodeOrdinal == BC250_PHX_NODE_GFX)
                     ? &pg->GfxFlushState
                     : ((NodeOrdinal == BC250_PHX_NODE_COMPUTE)
                            ? &pg->ComputeFlushState
                            : NULL);

    /* Acquire a non-MES driver VMID (subset of 0x00FAu) before taking the node submit mutex. */
    status = PhoenixPagingVmidAcquire(state, pg, RootPhysical, &vmid, &claimed, &claimGen);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    (void)KeWaitForSingleObject(submitMutex, Executive, KernelMode, FALSE, NULL);

    /* Commit drops the submit mutex before resolving replay. A submitter
     * that passed the outer WDDM check must not consume a retry here. */
    KeAcquireSpinLock(&state->BridgeLock, &oldIrql);
    admitted = (BOOLEAN)!state->BridgeResetFrozen[NodeOrdinal];
    KeReleaseSpinLock(&state->BridgeLock, oldIrql);
    if (!admitted) {
        status = STATUS_DEVICE_BUSY;
        goto rejected;
    }

    RtlZeroMemory(&scratch->View, sizeof(scratch->View));
    blobSt = UmdBlobParseSubmit(PrivateData, PrivateDataSize, &scratch->View);
    if (blobSt != UMD_BLOB_OK) {
        (void)KeReleaseMutex(submitMutex, FALSE);
        PhoenixPagingVmidReleaseAbort(pg, vmid);
        GuardLog("phx: umd submit bad blob st=%d node=%u fence=%u",
                 blobSt, NodeOrdinal, SubmissionFenceId);
        return STATUS_INVALID_PARAMETER;
    }

    rc = Bc250PhxTranslateUmdSubmit(&scratch->View,
                                    NodeOrdinal,
                                    state->VcnLive ? 4u : 3u,
                                    vmid,
                                    BC250_PHX_DRIVER_VMID_MASK_DEFAULT,
                                    RootPhysical,
                                    BC250_PHX_PD_DOMAIN_VRAM,
                                    44u,
                                    &scratch->Plan);
    if (rc != BC250_PHX_SUBIB_OK ||
        !NT_SUCCESS(PhoenixHipBind(Owner, &scratch->View, NodeOrdinal, SubmissionFenceId, &hipId))) {
        status = STATUS_INVALID_PARAMETER;
        goto rejected;
    }

    RtlZeroMemory(&ticket, sizeof(ticket));
    for (;;) {
        BC250_PHX_BRIDGE_STATUS bst;

        if (pg->Stopping) {
            status = STATUS_DEVICE_NOT_READY;
            goto rejected;
        }
        KeAcquireSpinLock(&state->BridgeLock, &oldIrql);
        bst = state->BridgeResetFrozen[NodeOrdinal] ? BC250_PHX_BRIDGE_STALE :
            Bc250PhxBridgeReserve(&state->NodeBridges[NodeOrdinal], 0, &ticket);
        KeReleaseSpinLock(&state->BridgeLock, oldIrql);

        if (bst == BC250_PHX_BRIDGE_OK) {
            ticket.HipJournalId = hipId;
            break;
        }
        if (bst != BC250_PHX_BRIDGE_FULL) {
            status = STATUS_DEVICE_BUSY;
            goto rejected;
        }
        {
            uint32_t obsComp = 0u;
            unsigned int drained = 0u;
            ULONG space = (earlyCount < PHOENIX_EARLY_BATCH_MAX)
                              ? (PHOENIX_EARLY_BATCH_MAX - earlyCount)
                              : 0u;

            (void)nagi_phx_queue_read_fence(state->Adapter, scratch->Plan.QueueType, &obsComp, NULL);
            if (obsComp != 0u) {
                KeAcquireSpinLock(&state->BridgeLock, &oldIrql);
                if (state->BridgeResetFrozen[NodeOrdinal]) {
                    KeReleaseSpinLock(&state->BridgeLock, oldIrql);
                    status = STATUS_DEVICE_BUSY;
                    goto rejected;
                }
                (void)Bc250PhxBridgeObserveIrq(&state->NodeBridges[NodeOrdinal],
                                               state->NodeBridges[NodeOrdinal].AdapterId,
                                               NodeOrdinal,
                                               state->NodeBridges[NodeOrdinal].ResetEpoch,
                                               obsComp,
                                               (space > 0u) ? &early[earlyCount] : NULL,
                                               space,
                                               &drained);
                if (drained > 0u && space > 0u) {
                    PhoenixBridgeHoldCompletionsLocked(state, &early[earlyCount], drained);
                }
                KeReleaseSpinLock(&state->BridgeLock, oldIrql);
                earlyCount += drained;
                if (drained > 0u) {
                    continue;
                }
            }
        }
        if (spin < PHOENIX_SDMA_SPIN_ITERS) {
            KeStallExecutionProcessor(PHOENIX_SDMA_SPIN_US);
            spin++;
            continue;
        }
        if (!waitStarted) {
            startTicks = KeQueryInterruptTime();
            waitStarted = TRUE;
        } else if ((KeQueryInterruptTime() - startTicks) >= budgetTicks) {
            status = STATUS_DEVICE_BUSY;
            goto rejected;
        }
        {
            LARGE_INTEGER wait5ms;
            wait5ms.QuadPart = PHOENIX_SDMA_WAIT_SLICE_100NS;
            (void)KeWaitForSingleObject(nodeRetireEvent,
                                        Executive,
                                        KernelMode,
                                        FALSE,
                                        &wait5ms);
        }
    }

    if (NodeOrdinal == BC250_PHX_NODE_VCN) {
        /* VCN unified queue always emits MMHUB0 VM flush (skip_vm_flush = FALSE), no GFX ctx switch. */
        vmFlushNeeded = TRUE;
        ctxSwitchNeeded = FALSE;
        submitPdAddr = scratch->Plan.VmPdAddr;
        submitFlags = 0u;
    } else {
        /* Dekker reader ordering (vm_flush_elide.h): read PagingInFlight BEFORE VidMmReadPteGen. */
        pagingBefore = PhoenixPagingIsInFlight(state, pg);
        pteGenBefore = VidMmReadPteGen(Device);
        vmFlushNeeded = Bc250VmFlushNeeded(flushState,
                                           pg->RingVmFlushElideGate,
                                           claimed,
                                           pagingBefore,
                                           vmid,
                                           RootPhysical,
                                           claimGen,
                                           pteGenBefore);
        ctxSwitchNeeded = Bc250RingCtxSwitchNeeded(flushState,
                                                   pg->RingVmFlushElideGate,
                                                   claimed,
                                                   ContextId,
                                                   vmid,
                                                   RootPhysical,
                                                   claimGen);

        /* Per-submit barrier and opt-in GL2 preservation policy:
         *   - VM flush or cross-context switch always emits PIPELINE_SYNC | MEM_SYNC (plus
         *     CTX_SWITCH on GFX only).
         *   - Same-VMID, same-context, zero-PTE-change submits elide MEM_SYNC (submitFlags = 0)
         *     ONLY when EnableVmFlushElide is on, GTT leaf PTEs use MTYPE_UC (SystemMtypeUcActive),
         *     and the UMD explicitly opted in with BC250_SUBMIT_FLAG_NO_MEM_SYNC (guaranteeing all
         *     CPU-written IB1s, gang semaphores, events, and coherent uploads reside in MTYPE_UC GTT).
         *   - Older UMDs, HIP, and any caller omitting BC250_SUBMIT_FLAG_NO_MEM_SYNC keep
         *     NAGI_PHX_SUBMIT_MEM_SYNC so CPU WC writes into MTYPE_NC VRAM remain coherent. */
        if (vmFlushNeeded) {
            submitPdAddr = scratch->Plan.VmPdAddr;
            submitFlags = NAGI_PHX_SUBMIT_PIPELINE_SYNC | NAGI_PHX_SUBMIT_MEM_SYNC |
                          ((NodeOrdinal == BC250_PHX_NODE_GFX && ctxSwitchNeeded)
                               ? NAGI_PHX_SUBMIT_CTX_SWITCH
                               : 0u);
        } else if (ctxSwitchNeeded) {
            submitPdAddr = 0ULL;
            submitFlags = NAGI_PHX_SUBMIT_PIPELINE_SYNC | NAGI_PHX_SUBMIT_MEM_SYNC |
                          ((NodeOrdinal == BC250_PHX_NODE_GFX)
                               ? NAGI_PHX_SUBMIT_CTX_SWITCH
                               : 0u);
        } else if (Bc250PhxMemSyncElideAllowed(
                       pg->RingVmFlushElideGate,
                       pg->SystemMtypeUcActive,
                       vmFlushNeeded,
                       ctxSwitchNeeded,
                       ((scratch->View.flags & BC250_SUBMIT_FLAG_NO_MEM_SYNC) != 0u) ? TRUE : FALSE)) {
            submitPdAddr = 0ULL;
            submitFlags = 0u;
            memSyncElided = TRUE;
        } else {
            submitPdAddr = 0ULL;
            submitFlags = NAGI_PHX_SUBMIT_MEM_SYNC;
        }
    }

    KeAcquireSpinLock(&state->BridgeLock, &oldIrql);
    /* A different queue can quarantine a shared VMID after we acquire it.
     * Order final admission against publication failure on every queue. */
    admitted = (BOOLEAN)(!pg->Stopping && !state->BridgeResetFrozen[NodeOrdinal] &&
                         !((ULONG)ReadAcquire(&pg->QuarantinedVmids) & (1u << vmid)) &&
                         ticket.ResetEpoch == state->NodeBridges[NodeOrdinal].ResetEpoch);
    KeReleaseSpinLock(&state->BridgeLock, oldIrql);
    rc = admitted ? nagi_phx_queue_submit_ibs_tracked(state->Adapter,
                                                 scratch->Plan.QueueType,
                                                 scratch->Plan.Vmid,
                                                 submitPdAddr,
                                                 scratch->Plan.Ibs,
                                                 scratch->Plan.IbCount,
                                                 submitFlags,
                                                 &outcome) : NAGI_PHX_ERR_IO;
    hwSeq = outcome.seq;
    if (rc != NAGI_PHX_OK && !outcome.commit_possible) {
        unsigned int abortCount = 0u;
        ULONG space = (earlyCount < PHOENIX_EARLY_BATCH_MAX)
                          ? (PHOENIX_EARLY_BATCH_MAX - earlyCount)
                          : 0u;

        if (flushState != NULL) {
            Bc250VmFlushClearVmid(flushState, vmid);
            Bc250RingCtxClear(flushState);
        }

        KeAcquireSpinLock(&state->BridgeLock, &oldIrql);
        (void)Bc250PhxBridgeAbort(&state->NodeBridges[NodeOrdinal],
                                  &ticket,
                                  (space > 0u) ? &early[earlyCount] : NULL,
                                  space,
                                  &abortCount);
        if (abortCount > 0u && space > 0u) {
            PhoenixBridgeHoldCompletionsLocked(state, &early[earlyCount], abortCount);
        }
        KeReleaseSpinLock(&state->BridgeLock, oldIrql);
        earlyCount += abortCount;

        GuardLog("phx: umd submit fail node=%u rc=%d fence=%u",
                 NodeOrdinal, rc, SubmissionFenceId);
        status = admitted ? (NTSTATUS)Bc250PhxErrorToNtStatus(rc) : STATUS_DEVICE_NOT_READY;
        goto rejected;
    }

    /* A trap at commit cannot prove that the GPU missed the job. */
    HipJournalSubmitted(hipId, hwSeq, vmid, RootPhysical);
    if (rc != NAGI_PHX_OK) {
        if (flushState != NULL) {
            Bc250VmFlushClearVmid(flushState, vmid);
            Bc250RingCtxClear(flushState);
        }
        goto publish;
    }

    if (flushState != NULL) {
        if (vmFlushNeeded) {
            BOOLEAN pagingAfter = PhoenixPagingIsInFlight(state, pg);
            LONG64 pteGenAfter = VidMmReadPteGen(Device);
            Bc250VmFlushRecord(flushState,
                               pagingBefore,
                               pagingAfter,
                               vmid,
                               RootPhysical,
                               claimGen,
                               pteGenBefore,
                               pteGenAfter);
            (void)InterlockedIncrement(&pg->RingVmFlushes);
        } else {
            (void)InterlockedIncrement(&pg->RingVmFlushesElided);
        }
        Bc250RingCtxRecord(flushState, ContextId, vmid, RootPhysical, claimGen);
        if (!ctxSwitchNeeded) {
            (void)InterlockedIncrement(&pg->RingCtxSwitchesElided);
        }
        if (memSyncElided) {
            (void)InterlockedIncrement(&pg->RingMemSyncsElided);
        }
    }

    PhoenixPagingRecordLastSubmit(pg, NodeOrdinal, &scratch->Plan, SubmissionFenceId, hwSeq);

    /* Never call Bc250PhxBridgeAbort() after nagi_phx_queue_submit_ibs() succeeded
     * (doorbell already rung; phoenix_submit_ib_bridge.h:420-427). */
publish:
    status = STATUS_SUCCESS;

    {
        unsigned int pubCount = 0u;
        ULONG space = (earlyCount < PHOENIX_EARLY_BATCH_MAX)
                          ? (PHOENIX_EARLY_BATCH_MAX - earlyCount)
                          : 0u;

        KeAcquireSpinLock(&state->BridgeLock, &oldIrql);
        if (rc != NAGI_PHX_OK || Bc250PhxVerifySubmittedSeq(&ticket, hwSeq) != BC250_PHX_SUBIB_OK) {
            published = BC250_PHX_BRIDGE_INVALID;
        } else {
            published = Bc250PhxBridgePublish(&state->NodeBridges[NodeOrdinal],
                                               &ticket, SubmissionFenceId,
                                               (space > 0u) ? &early[earlyCount] : NULL,
                                               space, &pubCount);
        }
        if (!PhoenixHipPublished(&state->HipRecovery[NodeOrdinal], &ticket, published, vmid)) {
            /* Retain the bit until the paging pool is replaced after a confirmed halt.
             * The allocator reads it under a different lock. Do not nest the locks. */
            InterlockedOr(&pg->QuarantinedVmids, (LONG)(1u << vmid));
            state->BridgeResetFrozen[NodeOrdinal] = TRUE;
            status = STATUS_DEVICE_DATA_ERROR;
        }
        if (pubCount > 0u && space > 0u) {
            PhoenixBridgeHoldCompletionsLocked(state, &early[earlyCount], pubCount);
        }
        KeReleaseSpinLock(&state->BridgeLock, oldIrql);
        earlyCount += pubCount;
    }
    PhoenixPagingVmidRecordSubmitted(pg, NodeOrdinal, vmid, hwSeq);

    (void)KeReleaseMutex(submitMutex, FALSE);

    /* Report early completions strictly outside locks via ReportDpc (never synchronous NotifyInterrupt). */
    if (earlyCount > 0u) {
        PhoenixPagingReportBatch(Device, state, early, earlyCount);
        KeSetEvent(nodeRetireEvent, IO_NO_INCREMENT, FALSE);
        PhoenixPagingSignalVmid(pg);
    }
    if (PhoenixPagingDrainBridge(Device, state, NodeOrdinal) > 0u) {
        KeSetEvent(nodeRetireEvent, IO_NO_INCREMENT, FALSE);
        PhoenixPagingSignalVmid(pg);
    }
    /* Schedule throttled (<= once per 2 s) async SMU telemetry off the VidSch submit thread. */
    if (!NT_SUCCESS(status)) {
        GuardLog("phx: umd publication failed node=%u exp=%u got=%u result=%d",
                 NodeOrdinal, ticket.Seq, hwSeq, (int)published);
        return status;
    }
    PhoenixKmdQueueSmuSampleAsync(state);
    return STATUS_SUCCESS;

rejected:
    /* Only before hardware acceptance. Abort can have released older jobs. */
    HipJournalFailed(hipId, status);
    (void)KeReleaseMutex(submitMutex, FALSE);
    PhoenixPagingVmidReleaseAbort(pg, vmid);
    if (earlyCount > 0u)
        PhoenixPagingReportBatch(Device, state, early, earlyCount);
    if (status != STATUS_INVALID_PARAMETER && !pg->Stopping &&
        (PhoenixPagingDrainBridge(Device, state, NodeOrdinal) > 0u || earlyCount > 0u)) {
        KeSetEvent(nodeRetireEvent, IO_NO_INCREMENT, FALSE);
        PhoenixPagingSignalVmid(pg);
    }
    return status;
}

NTSTATUS
PhoenixWddmResetEngine(_In_ BC250_DEVICE *Device,
                       _Inout_ DXGKARG_RESETENGINE *ResetEngine)
{
    PHOENIX_KMD_STATE *state;
    PHOENIX_PAGING_STATE *pg;
    PKMUTEX submitMutex;
    UINT nodeOrdinal;
    uint32_t queueType = 0u;
    uint32_t preResetComp = 0u;
    uint64_t sensorToken;
    uint32_t postComp = 0u;
    uint32_t postSub = 0u;
    uint32_t resetVmid = 0u;
    uint32_t obsGfx = 0u;
    uint32_t obsCompute = 0u;
    uint32_t obsVcn = 0u;
    PKEVENT nodeRetireEvent;
    BC250_PHX_COMPLETION_EVENT compBatch[PHOENIX_EARLY_BATCH_MAX];
    BC250_PHX_RESUBMIT_ITEM resubBatch[PHOENIX_EARLY_BATCH_MAX];
    UINT compFences[BC250_GFX_PENDING_MAX + 1u];
    ULONG compTotal = 0u;
    UINT firstResubFence = 0u;
    BOOLEAN hasResub = FALSE;
    UINT candidateFence = 0u;
    BOOLEAN hasCandidate = FALSE;
    UINT abortedFence = 0u;
    BOOLEAN committed;
    KIRQL oldIrql;
    int rc;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (Device == NULL || ResetEngine == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!PhoenixKmdIsLiveWddm(Device)) {
        return STATUS_DEVICE_NOT_READY;
    }
    state = PhoenixPagingKmdState(Device);
    pg = PhoenixPagingStateOf(Device);
    if (state == NULL || state->Adapter == NULL || pg == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }

    nodeOrdinal = ResetEngine->NodeOrdinal;
    if (Bc250PhxWddmNodeToQueueType(nodeOrdinal, &queueType) != BC250_PHX_SUBIB_OK) {
        return STATUS_INVALID_PARAMETER;
    }
    if (nodeOrdinal == BC250_PHX_NODE_VCN && !state->VcnLive) {
        return STATUS_INVALID_PARAMETER;
    }
    nodeRetireEvent = PhoenixNodeRetireEvent(pg, nodeOrdinal);

    PhoenixPagingLogHangDiag(Device, nodeOrdinal, "reset-engine");

    /* Match BC-250 WDDM contract: paging node (SDMA) is never soft-reset in ResetEngine
     * because dxgkrnl follows a paging-packet engine reset with an adapter reset anyway and
     * returning STATUS_NOT_SUPPORTED leaves LastAbortedFenceId untouched (zero 0x119 risk). */
    if (nodeOrdinal == BC250_PHX_NODE_PAGING) {
        GuardLog("phx: reset node=%u (paging): unsupported, escalating to adapter reset",
                 nodeOrdinal);
        KeSetEvent(&pg->SdmaRetireEvent, IO_NO_INCREMENT, FALSE);
        KeSetEvent(&Device->GfxRetireEvent, IO_NO_INCREMENT, FALSE);
        return STATUS_NOT_SUPPORTED;
    }

    /* Drain any already-retired completions before entering reset admission (outside mutex). */
    (void)PhoenixPagingDrainBridge(Device, state, nodeOrdinal);

    if (!WddmPhoenixResetBegin(Device, nodeOrdinal)) {
        GuardLog("phx: reset node=%u admission refused", nodeOrdinal);
        KeSetEvent(nodeRetireEvent, IO_NO_INCREMENT, FALSE);
        PhoenixPagingSignalVmid(pg);
        KeSetEvent(&Device->GfxRetireEvent, IO_NO_INCREMENT, FALSE);
        return STATUS_NOT_SUPPORTED;
    }

    sensorToken = PhoenixKmdSensorsPause(state);
    submitMutex = PhoenixNodeSubmitMutex(state, nodeOrdinal);

    (void)KeWaitForSingleObject(submitMutex, Executive, KernelMode, FALSE, NULL);

    (void)nagi_phx_queue_read_fence(state->Adapter, queueType, &preResetComp, NULL);

    {
        uint32_t v;
        ULONG idx = PhoenixUmdNodeSlot(nodeOrdinal);
        resetVmid = 1u;
        KeAcquireSpinLock(&pg->VmidLock, &oldIrql);
        if (pg->LastSubmit[idx].Valid &&
            pg->LastSubmit[idx].Vmid >= 1u &&
            pg->LastSubmit[idx].Vmid <= 7u &&
            (pg->VmidMembers & (1u << pg->LastSubmit[idx].Vmid)) != 0u)
        {
            resetVmid = pg->LastSubmit[idx].Vmid;
        } else {
            for (v = 1u; v <= 7u; v++) {
                if ((pg->VmidMembers & (1u << v)) == 0u) {
                    continue;
                }
                if ((nodeOrdinal == BC250_PHX_NODE_GFX && pg->VmidTable.LiveSeq[v] != 0u) ||
                    (nodeOrdinal == BC250_PHX_NODE_COMPUTE && pg->VmidTable.LiveSeqCompute[v] != 0u) ||
                    (nodeOrdinal == BC250_PHX_NODE_VCN && pg->VmidTable.LiveSeqVcn[v] != 0u))
                {
                    resetVmid = v;
                    break;
                }
            }
        }
        KeReleaseSpinLock(&pg->VmidLock, oldIrql);
    }

    rc = nagi_phx_queue_reset_legacy(state->Adapter, queueType, resetVmid);
    if (nodeOrdinal == BC250_PHX_NODE_GFX) {
        Bc250VmFlushRingReset(&pg->GfxFlushState);
    } else if (nodeOrdinal == BC250_PHX_NODE_COMPUTE) {
        Bc250VmFlushRingReset(&pg->ComputeFlushState);
    }
    (void)VidMmBumpPteGen(Device);
    GuardLog("phx: reset node=%u q=%u vmid=%u rc=%d", nodeOrdinal, queueType, resetVmid, rc);
    if (rc != NAGI_PHX_OK) {
        (void)KeReleaseMutex(submitMutex, FALSE);
        WddmPhoenixResetAbort(Device, nodeOrdinal);
        KeSetEvent(nodeRetireEvent, IO_NO_INCREMENT, FALSE);
        PhoenixPagingSignalVmid(pg);
        KeSetEvent(&Device->GfxRetireEvent, IO_NO_INCREMENT, FALSE);
        return (NTSTATUS)Bc250PhxErrorToNtStatus(rc);
    }

    (void)nagi_phx_queue_read_fence(state->Adapter, queueType, &postComp, &postSub);

    /* Drain already-completed jobs and capture head uncompleted job across MORE_DATA loops.
     * Never call WDDM completion reporting (which acquires wddm->Lock) while holding submitMutex.
     * Hold UnreportedCompletions[nodeOrdinal] if any completed fences were drained so a refused
     * ResetCommit cannot open a preemption window before those fences are re-recorded. */
    {
        BOOLEAN heldResetComp = FALSE;
        for (;;) {
            unsigned int compCount = 0u;
            unsigned int resubCount = 0u;
            unsigned int i;
            BC250_PHX_BRIDGE_STATUS bst;

            KeAcquireSpinLock(&state->BridgeLock, &oldIrql);
            bst = Bc250PhxBridgeResetEpoch(&state->NodeBridges[nodeOrdinal],
                                           preResetComp,
                                           compBatch,
                                           PHOENIX_EARLY_BATCH_MAX,
                                           &compCount,
                                           resubBatch,
                                           PHOENIX_EARLY_BATCH_MAX,
                                           &resubCount);
            if (compCount > 0u && !heldResetComp) {
                PhoenixBridgeHoldNodeCompletionLocked(state, nodeOrdinal, 1u);
                heldResetComp = TRUE;
            }
            KeReleaseSpinLock(&state->BridgeLock, oldIrql);

            for (i = 0; i < compCount; ++i)
                HipJournalComplete(compBatch[i].HipJournalId);
            PhoenixHipCollect(&state->HipRecovery[nodeOrdinal], resubBatch, resubCount);
            for (i = 0u; i < compCount && compTotal < (ULONG)RTL_NUMBER_OF(compFences); i++) {
                compFences[compTotal++] = compBatch[i].SubmissionFenceId;
            }
            if (!hasResub && resubCount > 0u) {
                firstResubFence = resubBatch[0].OldSubmissionFenceId;
                hasResub = TRUE;
            }
            if (bst != BC250_PHX_BRIDGE_MORE_DATA) {
                break;
            }
        }

        KeAcquireSpinLock(&state->BridgeLock, &oldIrql);
        (void)Bc250PhxBridgeSyncIdleSeq(&state->NodeBridges[nodeOrdinal], postSub);
        KeReleaseSpinLock(&state->BridgeLock, oldIrql);

        {
            uint32_t v;
            int ringKind = (nodeOrdinal == BC250_PHX_NODE_VCN)
                               ? BC250_VMID_RING_VCN
                               : ((nodeOrdinal == BC250_PHX_NODE_COMPUTE)
                                      ? BC250_VMID_RING_COMPUTE
                                      : BC250_VMID_RING_GFX);
            (void)nagi_phx_queue_read_fence(state->Adapter, NAGI_PHX_QUEUE_GFX, &obsGfx, NULL);
            (void)nagi_phx_queue_read_fence(state->Adapter, NAGI_PHX_QUEUE_COMPUTE, &obsCompute, NULL);
            if (state->VcnLive) {
                (void)nagi_phx_queue_read_fence(state->Adapter, NAGI_PHX_QUEUE_VCN, &obsVcn, NULL);
            }
            KeAcquireSpinLock(&pg->VmidLock, &oldIrql);
            for (v = 1u; v <= 7u; v++) {
                if ((pg->VmidMembers & (1u << v)) != 0u) {
                    (void)Bc250VmidForgetRingEx(&pg->VmidTable,
                                                &pg->VmidHistory,
                                                v,
                                                ringKind,
                                                obsGfx,
                                                obsCompute,
                                                obsVcn);
                }
            }
            KeReleaseSpinLock(&pg->VmidLock, oldIrql);
        }

        /* Release submitMutex BEFORE touching wddm->Lock (WddmPhoenixResetCommit / completions). */
        (void)KeReleaseMutex(submitMutex, FALSE);

        if (hasResub) {
            candidateFence = firstResubFence;
            hasCandidate = TRUE;
        } else if (compTotal > 0u) {
            candidateFence = compFences[compTotal - 1u];
            hasCandidate = TRUE;
        }

        committed = WddmPhoenixResetCommit(Device,
                                           nodeOrdinal,
                                           candidateFence,
                                           hasCandidate,
                                           &abortedFence);
        /* Keep admission closed through commit. A refused reset leaves
         * every retry pinned for the adapter reset. */
        if (committed) {
            PhoenixHipResolve(&state->HipRecovery[nodeOrdinal],
                              (BOOLEAN)(hasResub && abortedFence == firstResubFence));
            PhoenixKmdUnfreezeReset(Device, nodeOrdinal);
            PhoenixKmdSensorsResume(state, sensorToken);
        }
        if (!committed) {
            ULONG i;
            for (i = 0u; i < compTotal; i++) {
                WddmRecordPhoenixCompletion(Device, nodeOrdinal, compFences[i], TRUE);
            }
            if (heldResetComp) {
                PhoenixBridgeReleaseNodeCompletion(Device, state, nodeOrdinal, 1u);
            }
            KeSetEvent(nodeRetireEvent, IO_NO_INCREMENT, FALSE);
            PhoenixPagingSignalVmid(pg);
            KeSetEvent(&Device->GfxRetireEvent, IO_NO_INCREMENT, FALSE);
            GuardLog("phx: reset node=%u fence guard refused cand=%u has=%u",
                     nodeOrdinal, candidateFence, hasCandidate ? 1u : 0u);
            return STATUS_NOT_SUPPORTED;
        }
        if (heldResetComp) {
            PhoenixBridgeReleaseNodeCompletion(Device, state, nodeOrdinal, 1u);
        }
        KeSetEvent(nodeRetireEvent, IO_NO_INCREMENT, FALSE);
        PhoenixPagingSignalVmid(pg);
        KeSetEvent(&Device->GfxRetireEvent, IO_NO_INCREMENT, FALSE);
    }

    ResetEngine->LastAbortedFenceId = abortedFence;
    GuardLog("phx: reset node=%u ok aborted_fence=%u resub=%u comp=%lu",
             nodeOrdinal, abortedFence, hasResub ? 1u : 0u, compTotal);
    return STATUS_SUCCESS;
}

/* Complete or strictly FIFO-defer a software-only WDDM submission on Phoenix GFX (0) or
 * COMPUTE (2) nodes. Caller must NOT hold wddm->Lock (safe at <= DISPATCH_LEVEL). */
BOOLEAN
PhoenixWddmCompleteSoftware(_Inout_ BC250_DEVICE *Device,
                            UINT NodeOrdinal,
                            UINT FenceId)
{
    PHOENIX_KMD_STATE *state;
    BC250_PHX_COMPLETION_EVENT early[PHOENIX_EARLY_BATCH_MAX];
    unsigned int earlyCount = 0u;
    ULONG preDrained = 0u;
    uint32_t queueType = 0u;
    uint32_t obsComp = 0u;
    BC250_PHX_BRIDGE_STATUS bst;
    int immediate = 0;
    KIRQL oldIrql;

    if (Device == NULL || FenceId == 0u || !PhoenixKmdIsLiveWddm(Device)) {
        return FALSE;
    }
    state = PhoenixPagingKmdState(Device);
    if (state == NULL || !state->LiveWddmActive) {
        return FALSE;
    }
    if (NodeOrdinal != BC250_PHX_NODE_GFX &&
        NodeOrdinal != BC250_PHX_NODE_COMPUTE &&
        NodeOrdinal != BC250_PHX_NODE_VCN)
    {
        return FALSE;
    }
    if (NodeOrdinal == BC250_PHX_NODE_VCN && !state->VcnLive) {
        return FALSE;
    }
    if (Bc250PhxWddmNodeToQueueType(NodeOrdinal, &queueType) != BC250_PHX_SUBIB_OK) {
        return FALSE;
    }

    /* Drain any already-retired hardware/deferred completions first (handles MORE_DATA). */
    preDrained = PhoenixPagingDrainBridge(Device, state, NodeOrdinal);

    if (state->Adapter != NULL) {
        (void)nagi_phx_queue_read_fence(state->Adapter, queueType, &obsComp, NULL);
    }

    KeAcquireSpinLock(&state->BridgeLock, &oldIrql);
    if (state->BridgeResetFrozen[NodeOrdinal]) {
        KeReleaseSpinLock(&state->BridgeLock, oldIrql);
        return FALSE;
    }
    if (obsComp != 0u) {
        (void)Bc250PhxBridgeObserveIrq(&state->NodeBridges[NodeOrdinal],
                                       state->NodeBridges[NodeOrdinal].AdapterId,
                                       NodeOrdinal,
                                       state->NodeBridges[NodeOrdinal].ResetEpoch,
                                       obsComp,
                                       early,
                                       PHOENIX_EARLY_BATCH_MAX,
                                       &earlyCount);
        if (earlyCount > 0u) {
            PhoenixBridgeHoldCompletionsLocked(state, early, earlyCount);
        }
    }
    bst = Bc250PhxBridgeDeferSoftwareFence(&state->NodeBridges[NodeOrdinal],
                                           FenceId,
                                           &immediate);
    if (bst == BC250_PHX_BRIDGE_OK && immediate != 0) {
        PhoenixBridgeHoldNodeCompletionLocked(state, NodeOrdinal, 1u);
    }
    KeReleaseSpinLock(&state->BridgeLock, oldIrql);

    if (earlyCount > 0u) {
        PhoenixPagingReportBatch(Device, state, early, earlyCount);
        if (earlyCount == PHOENIX_EARLY_BATCH_MAX) {
            (void)PhoenixPagingDrainBridge(Device, state, NodeOrdinal);
        }
    }
    if (preDrained > 0u || earlyCount > 0u) {
        ULONG rMask = (NodeOrdinal == BC250_PHX_NODE_VCN)
                          ? PHOENIX_RETIRE_VCN
                          : ((NodeOrdinal == BC250_PHX_NODE_GFX)
                                 ? PHOENIX_RETIRE_GFX
                                 : PHOENIX_RETIRE_COMPUTE);
        PhoenixPagingSignalRetire(state, rMask);
    }

    if (bst != BC250_PHX_BRIDGE_OK) {
        return FALSE;
    }
    if (immediate != 0) {
        WddmRecordPhoenixCompletion(Device, NodeOrdinal, FenceId, TRUE);
        PhoenixBridgeReleaseNodeCompletion(Device, state, NodeOrdinal, 1u);
    }
    return TRUE;
}

#endif /* defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD) */
