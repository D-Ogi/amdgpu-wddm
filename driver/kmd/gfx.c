/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// RLC, CP, KIQ, the queues, the ring tests and SDMA (milestone M5 second part, ADR 0002 and 0007). The sequence is
// driver/shim/bc250_gfx.c, bc250_sdma.c and bc250_nbio.c: amdgpu's gfx_v10_0_hw_init() and sdma_v5_0_hw_init()
// transcribed against AMD's imported tables and structures, which a host test replays against amdgpu's recorded
// register traffic of unit A. This file is the command around it; the memory is gpumem.c.
//
//   <service key>\Parameters
//     EnableGfx        REG_DWORD  1 = allow the GFX command. Needs EnableMmio, EnableVram, EnableGart, EnablePsp. Default 0.
//     EnableGpuSubmit  REG_DWORD  1 = GfxSubmitIbs() may write the gfx ring (ADR 0008 stage C). Needs EnableGfx and a
//                                 bring-up that reached stage 8, i.e. EnableIh as well. Default 0.
//     EnableVmidPool   REG_DWORD  0 = every WDDM job at VMID 1, a job of another root waits for the ring to drain
//                                 (0.7.213.1). Absent or 1 = a VMID per page-table root from a pool (vmid_pool.h).
//                                 Default 1 from 0.7.214.1.
//     EnableRingVmFlush  REG_DWORD  Absent or 1 = a job's root write and invalidation are packets in front of its
//                                 frame, on the gfx ring's own invalidation engine. 0 = the MMIO flush ahead of the
//                                 frame, byte for byte as 0.7.216.24: the rollback. Default 1 from train b31.
//     EnableVmFlushElide REG_DWORD  Absent or 1 = elide the per-submit ring VM flush when the ring already flushed
//                                 (VMID, RootPhysical) at the current VidMmPteGen with no paging in flight. 0 = flush
//                                 every ring submit (rollback). Default 1.
//
// One escape (BC250_ESCAPE_RUN_GFX), four operations:
//   PLAN    set up (allocates memory and zeroes it, the GART table untouched; reads registers), run stages 1..LastStage against the real registers
//           without executing a register or doorbell write, tear down again. What would be written is returned. From
//           the first poll on a plan and the hardware part ways (nothing answers a write that was not made), so a
//           plan ends where the first ring test would.
//   RUN     needs the GART enabled and the firmware loaded through the PSP in this driver instance. Runs the stages
//           that have not run yet, up to LastStage, and stops at the first that fails.
//   FINI    amdgpu's hw_fini order: SDMA, then CP and MEC halted; memory given back if the engines read halted.
//   STATE   the out fields only.
// Stage 8 (M6) enables the interrupt sources as amdgpu does at 1.56 s of its init; it needs ih.c's ring enabled first,
// which is amdgpu's order. A second escape (BC250_ESCAPE_RUN_FENCE) emits fences on one ring: the smallest submission
// that writes a value we can read and raises an end-of-pipe interrupt (experiment E12 part C). Its two newest modes are
// ADR 0008 stage C: BC250_FENCE_MODE_IB submits the ring test as an indirect buffer the driver builds itself, and
// BC250_FENCE_MODE_IB_AT submits the caller's, through the same GfxSubmitIbs() that wddm.c uses.
// The driver does FINI by itself when the device stops, before the PSP unload and the GART restore.
//
// Registers only through g_MmioGfxAllow: what amdgpu itself read or wrote on unit A in these steps (E03 trace).
#include "bc250kmd.h"
#include "bc250_dma.h"         // BD-029 step 3: typed DMA addresses for SDMA PTE consumers
#include "memory_limits.h"     // ADR 0022: per-profile DMA address mask for aperture GART PTEs
#include "lab_gate.h"          // BD-167: GfxEscape/GfxFenceEscape are the lab-only user GFX/FENCE submit entries
#include "bc250_fence_order.h"
#include "hang_recovery.h"
#include "queue_reset.h"     // stage 2 of the hang recovery: the wave proof and the step numbers
#include "adapter_reset.h"   // TDR recovery S1: the ring witnesses of DxgkDdiResetFromTimeout
#include "power_loss.h"      // BD-188 D-2: the witness ids
#include "vmid_pool.h"
#include "vm_flush_elide.h"
#include "bc250_sdma_virtual_ptes.h"
#include "paging_intervals.h"
#include "paging_permutation.h"
#include "log_rate.h"
#include "bc250kmd_escape.h"
#include "regs.generated.h"
#include "bc250_gmc.h"
#include "bc250_gfx.h"
#include "bc250_wave.h"
#include "bc250_sdma.h"
#include "bc250_sdma_paging.h"
#include "bc250_pte.h"
#include "paging_mc.h"
#include "paging_stream.h"
#include "paging_window.h"
#include "bc250_gart.h"
#include "paging_private.h"
#include "bc250_dispatch.h"
#include "bc250_nbio.h"
#include "bc250_irq.h"
#include "adapter_owner.h"

#define BC250_GFX_TAG 'xG2B'

// The halt bits as the firmware leaves them and as hw_fini leaves them again (MEASURED: CP_ME_CNTL 0x15000000,
// CP_MEC_CNTL 0x50000000, SDMAn_F32_CNTL 1 in every sweep of E10 before a load).
#define BC250_CP_ME_HALTED      0x15000000ul
#define BC250_CP_MEC_HALTED     0x50000000ul
#define BC250_SDMA_HALTED       0x00000001ul

typedef int (*BC250_GFX_STAGE_FUNCTION)(struct amdgpu_device* adev);

static int StageDoorbellAperture(struct amdgpu_device* adev) { bc250_nbio_enable_doorbell_aperture(adev, true); return 0; }
static int StageCamProbe(struct amdgpu_device* adev) { bool remapped = false; return bc250_gfx_grbm_cam_probe(adev, &remapped); }

// The E03 trace's 35 writes of 1.560 to 1.562 s, in the order the host replay compares them in (driver/shim/test).
static int StageInterrupts(struct amdgpu_device* adev)
{
    int result = bc250_irq_init_mec_pipes(adev);

    if (result == 0) result = bc250_irq_hw_init(adev);
    if (result == 0) result = bc250_nbio_enable_doorbell_selfring_aperture(adev, true);     // refuses a doorbell base of 0
    if (result == 0) result = bc250_irq_late_init(adev);
    return result;
}

static int StageSdma(struct amdgpu_device* adev);       // below: it needs BC250_GFX

// Stage numbers are part of the escape's interface (bc250kmd_cli prints the names).
static const struct { const char* Name; BC250_GFX_STAGE_FUNCTION Run; } g_Stages[] = {
    { NULL, NULL },
    { "doorbell aperture", StageDoorbellAperture },             // 1  nv_common_hw_init(): nbio_v2_3_enable_doorbell_aperture
    { "golden registers", bc250_gfx_init_golden_registers },    // 2  gfx_v10_0_init_golden_registers
    { "GRBM CAM probe", StageCamProbe },                        // 3  gfx_v10_0_check_grbm_cam_remapping
    { "constants", bc250_gfx_constants_init },                  // 4  gfx_v10_0_constants_init
    { "RLC", bc250_gfx_rlc_resume },                            // 5  gfx_v10_0_rlc_resume
    { "CP", bc250_gfx_cp_resume },                              // 6  gfx_v10_0_cp_resume: KIQ, MEC, queues, ring tests
    { "SDMA", StageSdma },                                      // 7  sdma_v5_0_hw_init, with the ring tests upstream ends it with
    { "interrupt sources", StageInterrupts },                   // 8  amdgpu_fence_driver_hw_init, gfx_v10_0_late_init, amdkfd
};
#define BC250_GFX_STAGE_COUNT (RTL_NUMBER_OF(g_Stages) - 1)
#define BC250_GFX_STAGE_CP 6
#define BC250_GFX_STAGE_SDMA 7
#define BC250_GFX_STAGE_INTERRUPTS 8
#define BC250_FENCE_BUDGET_US 1000000     // all fences of one call
#define BC250_FENCE_TIMEOUT_US 100000ul
// ADR 0008 stage C. FenceRing() gives the fence escape slots 0..9, one per CP ring, so the submission path takes one
// of the six the page has left (BC250_GFX_FENCE_SLOTS is 16). The poll budget is the `ib` escape verb's alone:
// GfxSubmitIbs() never waits, and wddm.c will hear about the fence from the interrupt.
#define BC250_SUBMIT_FENCE_SLOT 10u
#define BC250_SUBMIT_POLL_US 500000ul
// M15.12 stage 1: how long GfxSoftRecover re-issues the wave kill while waiting for the newest sequence to retire.
// amdgpu_ring_soft_recovery uses 10000 us (10 ms); we match it. Bounded so DxgkDdiResetEngine returns promptly.
#define BC250_SOFT_RECOVER_US 10000ul
// WDDM node 2 (docs/design/compute-node.md): one MEC compute ring of the eight that the CP brings up. compute_ring[0]
// is the high-priority queue (bc250_is_high_priority_compute_queue, MEASURED in the Linux MQD dumps), so node 2 takes
// compute_ring[1]. Its fence slot is the one after node 0's submission slot, on the same gfx fence page.
#define BC250_COMPUTE_RING_INDEX 1u
#define BC250_COMPUTE_FENCE_SLOT 11u
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
// Lab rows Q3 and Q6 (queue-reset.md): the gfx fence slot that the LabGfxHang wait polls. The CPU writes 0 into it
// first, and nothing writes the value the wait needs.
#define BC250_GFX_LAB_HANG_SLOT 12u
#define BC250_GFX_LAB_HANG_VALUE 0x51u
#endif

// ADR 0008 stage D: node 1, DXGK_ENGINE_TYPE_COPY on SDMA0, the paging node.
// Its own fence slot on the SDMA fence page (BC250_SDMA_FENCE_SLOTS = 16, bc250_sdma.h): 0/1 are the ring
// tests', 2/3 are SdmaCopyEscape's and GfxFenceEscape's SDMA arm's - one past what the escapes use.
#define BC250_PAGING_FENCE_SLOT 4u
#define BC250_PAGING_MARKER_SLOT 5u // private CPU-reset marker; never the OS completion fence
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
// Lab row Q5 (queue-reset.md): the slot that the LabPagingHang poll waits on. The CPU writes 0 into it before the
// poll and nothing writes the value the poll waits for, so SDMA0 stays at the poll until a reset.
#define BC250_PAGING_LAB_HANG_SLOT 6u
#define BC250_PAGING_LAB_HANG_VALUE 0x51u
#endif
#define BC250_PAGING_POLL_US 500000ul       // node 1's own watchdog budget, same shape as BC250_SUBMIT_POLL_US
// OS command-buffer capacity; live-ring reservation further limits each batch.
#define BC250_GFX_PAGING_BUFFER_BYTES 0x10000ul

typedef struct _BC250_GFX {
    BC250_SEQUENCE Sequence;
    BOOLEAN PagingCpuBootstrap;     // one-way close before first RUN, under GfxPagingLock
    BOOLEAN SetUp;                  // bc250_gfx_setup and bc250_sdma_setup have allocated
    BOOLEAN PowerSuspended;         // hardware halted, owners retained; under GartLock
    // BD-188 D-2, under GartLock: the retained halt failed (it set Failed and
    // GpuStopUnconfirmed), and GfxPowerLost found jobs in flight that went with the power. Only the witness of a
    // power loss (GfxPowerLost) uses them: the first lets Failed go, the second lets the restore run with those jobs
    // in flight, for the adapter reset after D0 to retire.
    BOOLEAN PowerHaltFailed;
    BOOLEAN PowerLostWork;
    BOOLEAN Failed;                 // a stage failed on the hardware: only FINI from here
    BOOLEAN FencePage;              // bc250_gfx_fence_page_alloc has allocated
    BOOLEAN SdmaFencePage;          // bc250_sdma_fence_page_alloc has
    BOOLEAN Dispatch;               // bc250_gfx_dispatch_setup has
    // volatile LONG, not ULONG: ADR 0008 stage D added a writer (GfxSubmitPaging) that runs at DISPATCH_LEVEL,
    // outside GartLock - review 23 MUST-FIX. Every increment goes through InterlockedIncrement now, so the
    // PASSIVE_LEVEL/GartLock-serialized writers (GfxSubmitIbs, GfxFenceEscape, SdmaCopyEscape) and the new
    // DISPATCH_LEVEL one share the counter safely instead of racing a plain "++" across two IRQL domains.
    volatile LONG FenceSeq;         // last fence value emitted
    // Per BC250_FENCE_RING_*: the value a submission that timed out still owes its slot, 0 when none. The shim's
    // amdgpu_ring_alloc() does not look at the read pointer (upstream's scheduler bounds what is in flight); here the
    // synchronous poll does, and a timeout would break that. A ring that owes a fence takes no new submission.
    ULONG RingOwes[BC250_FENCE_RING_SDMA0 + 2];
    ULONG RingOwesSlot[BC250_FENCE_RING_SDMA0 + 2];
    ULONG StagesDone;               // last stage attempted on hardware in this driver instance
    ULONG CpStepDone;               // completed startup CP checkpoint, under GartLock
    // ---- stage C: one indirect buffer at a time on the gfx ring (ADR 0008) ----
    BOOLEAN SubmitGate;             // EnableGpuSubmit, read once at GfxStart
    // D5 (C48 review of the log ring): three uncapped guard-log calls per node-0 submit, inside GartLock, wrote
    // 3871 lines a second on the lab, of which 75 % was overwritten before anything read it - the cost of
    // DbgPrintEx and a global lock paid in the hot path, and the evidence lost anyway. HotSubmitLog brings them
    // back for a run that wants them (a fault hunt reads exactly these three lines), and the summary counts what
    // was left out, so a quiet log is never mistaken for a quiet ring.
    BOOLEAN HotSubmitLog;           // HotSubmitLog, read once at GfxStart; default off
    volatile LONG HotSubmitLinesSkipped;
    BOOLEAN IbPage;                 // bc250_gfx_ib_page_alloc has allocated
    volatile LONG SubmitFailed;     // sticky: nothing goes to the ring through GfxSubmitIbs again this device start
    volatile LONG PipelineSamples;     // first 16 submissions only; no hot-path printf after that
    ULONG SubmitVmid;                  // last submitted VMID on GFX ring (under GfxRingLock); diagnostic VMID0 uses Vmid.LiveSeq[0]
    volatile LONG SubmitInFlight;   // latest outstanding sequence; CAS protects a newer producer from an old DPC
    volatile LONG SubmitSeq;        // its sequence number, 0 when none was ever emitted
    // The DPC reads the fence slot without the lock, so it needs a device pointer it can use there. It is this
    // sequence's own adev, set under GfxRingLock/GartLock at the submission and never freed before GfxStop: pnp.c
    // stops ih.c first, and IhStop() clears Active and drains the DPCs, so by the time TearDown() releases the fence
    // page no consumer of this field can still be running.
    struct amdgpu_device* SubmitAdev;
    // Perf Wave 3B: lock-free GFX & Compute submission off GartLock, matching PagingDevicePtr. Published in GfxExecute
    // once stage 8 succeeds with FencePage allocated and VmidProbe complete; cleared in TearDown after GfxAccessClose.
    // Lock order: GfxPagingLock -> GartLock -> GfxRingLock -> ComputeRingLock -> VmidLock.
    // GfxAccessAcquire holders (fast-path GFX/Compute submits, paging submit, DPCs) never take GartLock/GfxPagingLock.
    struct amdgpu_device* SubmitDevicePtr;
    FAST_MUTEX GfxRingLock;
    FAST_MUTEX ComputeRingLock;
    // The VMID pool (vmid_pool.h). Vmid.Root is the page directory
    // root each VMID was last given (the VmidRoot array of 0.7.213.1); the rest of Vmid says which job last ran at
    // each VMID and for whom. Index 0 is unused for pool claims: VMID 0 is the GART aperture and tracks diagnostic
    // VMID 0 jobs in LiveSeq[0]/PendingSubmit[0]. Every read and change of Vmid/VmidHistory happens under VmidLock
    // (submitters on GfxRingLock/ComputeRingLock, DISPATCH_LEVEL fault/timeout reports, and FLUSH_TLB under
    // GfxPagingLock). Both resets of the table run with GfxAccessClose done and GfxPagingLock held exclusively.
    BOOLEAN VmidPoolGate;           // EnableVmidPool, read once at GfxStart; absent = on
    // The ring VM flush: the root change and the invalidation of a job
    // whose root differs from the VMID's current root go into the command stream instead of MMIO ahead of it.
    // Read once at GfxStart; 0 = the MMIO flush of 0.7.216.24, byte for byte (the rollback). The admission decision
    // (Bc250VmidAdmit) does not change with the gate: only how the root reaches the register.
    BOOLEAN RingVmFlushGate;        // EnableRingVmFlush, read once at GfxStart; absent = on, 0 = off
    BOOLEAN RingVmFlushElideGate;   // EnableVmFlushElide, read once at GfxStart; absent = on, 0 = off
    volatile LONG RingVmFlushes;    // jobs whose flush was emitted on the ring
    volatile LONG RingVmFlushSame;  // of those, the ones whose VMID already held the root
    volatile LONG RingVmFlushesElided; // jobs whose ring VM flush was safely elided (unchanged VMID/root/PteGen)
    BC250_VM_FLUSH_RING_STATE GfxFlushState;     // under GfxRingLock: last flushed (root, ClaimGen, PteGen) per VMID on GFX ring
    BC250_VM_FLUSH_RING_STATE ComputeFlushState; // under ComputeRingLock: last flushed (root, ClaimGen, PteGen) per VMID on compute ring
    BOOLEAN VmidProbed;             // the bring-up read ran; once per device start, a teardown does not clear it
    USHORT VmidMembers;             // the pool: VMIDs 1 and 3..15 less what the bring-up read found programmed
    USHORT VmidExcluded;            // the VMIDs that read found programmed by something else
    KSPIN_LOCK VmidLock;
    BC250_VMID_TABLE Vmid;
    BC250_VMID_HISTORY_RING VmidHistory;    // tenancies that ended, for fault attribution; survives a teardown
    volatile LONG VmidClaims;       // a VMID given a root it did not hold
    volatile LONG VmidReuses;       // a job at the VMID that already held its root
    volatile LONG VmidBusy;         // the pool had no VMID free: STATUS_DEVICE_BUSY, the old wait
    volatile LONG VmidRuleRefusals; // the rule check refused a root change of a live VMID (must stay 0)
    volatile LONG VmidRuleLogged;
    volatile LONG VmidFlushes;      // FLUSH_TLB operations built with the pool open
    volatile LONG VmidFlushVmids;   // the VMID invalidations they carried
    // ---- WDDM node 2: one compute ring (docs/design/compute-node.md) ----
    // The same shape as the node 0 fields above, on compute_ring[1] and fence slot 11. The VMID table is shared: a
    // root keeps one VMID on both rings, and Vmid.LiveSeqCompute holds what the compute ring owes each VMID.
    BOOLEAN ComputeGate;            // EnableComputeQueue (absent = on, 0 = off) and every gate node 2 rests on; GfxStart
    BOOLEAN ComputeOffBySetting;    // EnableComputeQueue 0 is the only gate that keeps node 2 closed; GfxStart
    volatile LONG ComputeFailed;    // sticky like SubmitFailed, node 2's own: a fault of node 2 leaves node 0 open
    volatile LONG ComputeInFlight;  // newest outstanding compute sequence; the CAS rule of SubmitInFlight
    volatile LONG ComputeSeq;       // its sequence, 0 when none was ever emitted
    struct amdgpu_device* ComputeAdev; // the device pointer the DPC reads slot 11 through, the SubmitAdev rule
    volatile LONG ComputeSubmits;   // jobs committed to the compute ring
    // ADR 0013: the two VRAM scratch regions BC250_ESCAPE_RUN_SDMACOPY copies between. Allocated once from the
    // same VRAM pool the rest of this file's memory comes from (gpumem.c), on the first call, and freed with
    // everything else in TearDown - not by the escape itself, so that two calls in a row need not pay for the
    // allocation twice.
    BOOLEAN SdmaCopyRegions;
    struct bc250_mem SdmaCopySrc, SdmaCopyDst;
    struct bc250_mem SdmaCopyIb; // retained until retirement, including after a diagnostic timeout
    struct bc250_mem SdmaVaTables, SdmaVaData; // unpublished VMID2 control backing

    // ---- ADR 0008 stage D: node 1, the paging node on SDMA0 ---------------------------------
    BOOLEAN PagingGate;                   // EnablePagingNode, read once at GfxStart
    // GfxEscape's RUN arm has captured PagingRing/PagingDevicePtr. Read with no lock by
    // the GfxPagingBuild* functions (PASSIVE_LEVEL, BuildPagingBuffer - under GfxPagingLock, this field's own
    // publish/clear stays under GartLock) and by the DISPATCH_LEVEL trio (GfxSubmitPaging/GfxPagingFenceArrived/
    // GfxPagingSubmitReady), the ih.c DpcAdev shape.
    struct bc250_mem PagingCopyStaging; // private VRAM page, retained across copy submissions
    PAGING_WINDOW PagingWindow;
    BOOLEAN PagingWindowReady;
    BOOLEAN PagingReady;
    struct amdgpu_ring* PagingRing;       // &adev->sdma.instance[0].ring: a pointer into the live, persistent adev,
                                           // never a copy (section 4: forking .wptr into two counters is the bug this avoids)
    struct amdgpu_device* PagingDevicePtr; // the same adev; GfxPagingFenceArrived reads bc250_sdma_fence_read through it,
                                           // with no lock, the same shape as SubmitAdev above
    KSPIN_LOCK Sdma0RingLock;             // every direct writer of the live SDMA0 ring takes this narrowly (section 4)
    // Device->GfxPagingLock protects PASSIVE_LEVEL builders against all engine
    // setup/teardown and the lifetime of this object. Unlike GartLock it preserves
    // PASSIVE_LEVEL while VidMmTranslate maps page tables. Lock order: this lock
    // first, GartLock second; builders never acquire GartLock.
    volatile LONG PagingSubmitFailed;     // sticky, like SubmitFailed, but independent: node 1 fails on its own hardware
    volatile LONG PagingSubmitInFlight;   // SDMA paging retains its independent one-in-flight rule
    ULONG PagingSubmitSeq;
    // BD-097: the one line a successful paging submit writes, rate limited (log_rate.h). An idle desktop submits
    // paging work about twice a second, and the uncapped line was 708 of the ring's 768 rotating lines in the
    // b23 lab read: the mode sets of an hour before were gone. Its own spin lock, because the decision runs at
    // DISPATCH_LEVEL on any processor, outside GartLock and outside Sdma0RingLock (the log call itself happens
    // after the lock is released, as it did before). A few instructions under the lock, no GuardLog inside it.
    KSPIN_LOCK PagingLogLock;
    BC250_LOG_RATE PagingLogRate;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    volatile LONG LabCrossed[2];    // bit 31 and bit 32 wptr receipts logged (once per adapter start)
#endif
} BC250_GFX;

// DPC-safe CPU lifetime references. Admission and pointer lookup share a device
// spin lock; users release it before touching rings/fences. No reference holder
// waits for GPU progress or acquires GartLock. Lifecycle writers already own
// GfxPagingLock then GartLock, close admission and wait at <= APC_LEVEL for these
// bounded CPU accesses before changing/freeing the engine state. This is not a
// hardware-DMA drain and does not replace halt/reset or retained backing pages.
static BC250_GFX* GfxAccessAcquire(_In_ const BC250_DEVICE* Device)
{
    BC250_DEVICE* device = (BC250_DEVICE*)Device;
    BC250_GFX* gfx = NULL;
    KIRQL irql;
    KeAcquireSpinLock(&device->GfxAccessLock, &irql);
    if (!device->GfxAccessClosed && device->Gfx != NULL)
    {
        gfx = (BC250_GFX*)device->Gfx;
        if (device->GfxAccessUsers++ == 0) KeClearEvent(&device->GfxAccessDrained);
    }
    KeReleaseSpinLock(&device->GfxAccessLock, irql);
    return gfx;
}

static void GfxAccessRelease(_In_ const BC250_DEVICE* Device)
{
    BC250_DEVICE* device = (BC250_DEVICE*)Device;
    KIRQL irql;
    KeAcquireSpinLock(&device->GfxAccessLock, &irql);
    NT_ASSERT(device->GfxAccessUsers != 0);
    if (--device->GfxAccessUsers == 0) KeSetEvent(&device->GfxAccessDrained, IO_NO_INCREMENT, FALSE);
    KeReleaseSpinLock(&device->GfxAccessLock, irql);
}

static void GfxAccessClose(_Inout_ BC250_DEVICE* Device)
{
    KIRQL irql;
    KeAcquireSpinLock(&Device->GfxAccessLock, &irql);
    Device->GfxAccessClosed = TRUE;
    KeReleaseSpinLock(&Device->GfxAccessLock, irql);
    (void)KeWaitForSingleObject(&Device->GfxAccessDrained, Executive, KernelMode, FALSE, NULL);
}

static void GfxAccessOpen(_Inout_ BC250_DEVICE* Device)
{
    KIRQL irql;
    KeAcquireSpinLock(&Device->GfxAccessLock, &irql);
    Device->GfxAccessClosed = FALSE;
    KeReleaseSpinLock(&Device->GfxAccessLock, irql);
}

// sdma_v5_0_gfx_resume_instance() ends with amdgpu_ring_test_helper(ring); the shim leaves that to the miniport, because an
// SDMA ring test touches no register (bc250_sdma.h). Without it stage 7 proves that registers can be written and nothing
// more: in E15 run 001 both engines were dead after a re-init behind an rc 0 in 56 us (facts M59). Not in a plan, where
// nothing executes and the slot would never change.
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
static void GfxLabSdmaBringupReceipt(_Inout_ BC250_DEVICE* Device, _In_ struct amdgpu_device* Adev, int Result);
#endif

static int StageSdma(struct amdgpu_device* adev)
{
    BC250_GFX* gfx = CONTAINING_RECORD(adev->backend, BC250_GFX, Sequence);
    int result, i;

#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    if (!gfx->Sequence.Plan && gfx->Sequence.Device->LabSdmaRingStart != 0) {
        adev->sdma.lab_ring_start = gfx->Sequence.Device->LabSdmaRingStart;
        gfx->Sequence.Device->LabSdmaRingStart = 0;
    }
#endif
    result = bc250_sdma_hw_init(adev);

    // A faulted sequence executes nothing any more: two ring tests could only time out, with the GART lock held.
    if (result != 0 || gfx->Sequence.Plan || !NT_SUCCESS(gfx->Sequence.Fault)) return result;
    result = bc250_sdma_fence_page_alloc(adev);
    if (result != 0) return result;
    gfx->SdmaFencePage = TRUE;
    // Sdma0RingLock, narrowly around the push, exactly as every other writer of the live SDMA0 ring takes it
    // (the ring-test escape, GfxFenceEscape's SDMA arm, SdmaCopyEscape, GfxSubmitPaging) - the
    // paging node design already claimed this stage took it and it did not (E24 run 001, "What run 001
    // hung on"). Node 1 cannot be ready this early in the same RUN (PagingReady is only ever set after stage 8,
    // below this stage in GfxEscape's loop), so nothing contends for it here today; taking it anyway is what
    // makes "every writer, no exceptions" true by construction instead of by an argument about call order that
    // the next change to this file might quietly break.
    for (i = 0; i < adev->sdma.num_instances && result == 0; i++)
    {
        struct amdgpu_ring* ring = &adev->sdma.instance[i].ring;
        volatile u32* slotCpu = NULL;
        KIRQL irql;

        KeAcquireSpinLock(&gfx->Sdma0RingLock, &irql);
        result = bc250_sdma_ring_test_submit(ring, &slotCpu);
        KeReleaseSpinLock(&gfx->Sdma0RingLock, irql);
        if (result == 0) result = bc250_sdma_ring_test_wait(adev, slotCpu);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
        if (i == 0) GfxLabSdmaBringupReceipt(gfx->Sequence.Device, adev, result);   // BD-235 seed receipt
#endif
    }
    return result;
}

static ULONG Microseconds(LARGE_INTEGER From, LARGE_INTEGER Frequency)
{
    LARGE_INTEGER now = KeQueryPerformanceCounter(NULL);

    return (ULONG)(((now.QuadPart - From.QuadPart) * 1000000ll) / Frequency.QuadPart);
}

// Called before any engine stage can reference the page. The VRAM allocator's
// reserved pool is outside the VidMm segment and has its own teardown ownership.
static int PagingCopyStorageInit(_Inout_ BC250_GFX* Gfx, _In_ struct amdgpu_device* Adev)
{
    int result;
    if (!Gfx->PagingGate) return 0;
    if (Gfx->PagingCopyStaging.size!=0) return 0;
    result=bc250_shim_mem_alloc(Adev,BC250_MEM_VRAM,PAGE_SIZE,PAGE_SIZE,&Gfx->PagingCopyStaging);
    if (result!=0) return result;
    if (Gfx->PagingCopyStaging.size<PAGE_SIZE || (Gfx->PagingCopyStaging.mc & (PAGE_SIZE-1))!=0 ||
        Gfx->PagingCopyStaging.mc>~(u64)0-(PAGE_SIZE-1)) {
        bc250_shim_mem_free(Adev,&Gfx->PagingCopyStaging);
        return BC250_EINVAL;
    }
    return 0;
}

// Engine halt/retirement is the enclosing Fini/GpuMemRelease responsibility.
// The shared builder lock and CPU-access drain alone do not prove GPU quiescence.
static void PagingCopyStorageFree(_Inout_ BC250_GFX* Gfx, _In_ struct amdgpu_device* Adev)
{
    if (Gfx->PagingCopyStaging.size!=0) bc250_shim_mem_free(Adev,&Gfx->PagingCopyStaging);
}

static int SetUp(_Inout_ BC250_GFX* Gfx, _In_ struct amdgpu_device* Adev)
{
    const BC250_DEVICE_PROFILE* profile;
    struct bc250_gfx_inputs inputs;
    int result;

    if (Gfx->SetUp) return 0;
    profile = Gfx->Sequence.Device->Profile;
    // amdgpu's kernel log on unit A (E03 dmesg): "SE 2, SH per SE 2, CU per SH 10". Backends per SE is not in the log
    // and in no register amdgpu touched; it only scales a software mask (bc250_gfx.h). 2 is the value of every other
    // GC 10.1 part with this SE/SH layout; docs/linux-session-wishlist.md asks for the discovery table.
    // The row that admitted this device has the shader topology: without it a row has no start procedure (device_profile.h).
    inputs.max_shader_engines = profile->ShaderEngines;
    inputs.max_sh_per_se = profile->ShPerSe;
    inputs.max_cu_per_sh = profile->WgpsPerSa * 2u;
    inputs.max_backends_per_se = 2;
    inputs.async_gfx_ring = true;       // the trace: no CP_RB0 programming, a KIQ MAP_QUEUES for the gfx queue
    // Full WDDM uses AMD's no-GFXOFF startup policy until its power lifecycle
    // is implemented. This selects the original RLC-SMU handshake-off branch;
    // diagnostic replay keeps the E03 feature-mask policy for trace comparison.
    inputs.pp_gfxoff = !Gfx->Sequence.Device->FullWddm;
    GuardLog("gfx: RLC startup policy pp_gfxoff %u",(ULONG)inputs.pp_gfxoff);
    Adev->ring_boundary_pad_disabled = (GuardPagingBoundaryMode() == 0) ? 1u : 0u;
    result = bc250_gfx_setup(Adev, &inputs);
    if (result != 0) return result;
    result = bc250_sdma_setup(Adev);
    if (result != 0) { bc250_gfx_teardown(Adev); return result; }
    result=PagingCopyStorageInit(Gfx,Adev);
    if (result!=0) {
        bc250_sdma_teardown(Adev);
        bc250_gfx_teardown(Adev);
        return result;
    }
    // For the self-ring aperture of stage 8: the doorbell BAR's bus address, which is its CPU physical address here
    // (facts M37). 0 if unknown, and then the shim refuses the stage.
    Adev->doorbell.base = GpuMemDoorbellBase(Gfx->Sequence.Device);
    Gfx->SetUp = TRUE;
    return 0;
}

static void TearDown(_Inout_ BC250_GFX* Gfx, _In_ struct amdgpu_device* Adev)
{
    GfxAccessClose(Gfx->Sequence.Device);
    if (!Gfx->SetUp) return;
    Gfx->SubmitAdev = NULL;             // first: GfxFenceArrived reads the fence page through it, without a lock
    Gfx->ComputeAdev = NULL;            // the same for GfxComputeFenceArrived
    InterlockedExchangePointer((PVOID*)&Gfx->SubmitDevicePtr, NULL); // fast-path submitters drained by GfxAccessClose
    // The caller holds GfxPagingLock exclusively before touching engine state.
    // All admitted builders have exited and no new builder can enter. The DPC
    // readers require their separate interrupt/timer rundown; this lock is passive.
    Gfx->PagingReady = FALSE;
    Gfx->PagingRing = NULL;
    Gfx->PagingDevicePtr = NULL;
    PagingCopyStorageFree(Gfx,Adev);
    if (Gfx->FencePage) { bc250_gfx_fence_page_free(Adev); Gfx->FencePage = FALSE; }
    if (Gfx->SdmaFencePage) { bc250_sdma_fence_page_free(Adev); Gfx->SdmaFencePage = FALSE; }
    if (Gfx->IbPage) { bc250_gfx_ib_page_free(Adev); Gfx->IbPage = FALSE; }
    if (Gfx->SdmaVaTables.size != 0) bc250_shim_mem_free(Adev, &Gfx->SdmaVaTables);
    if (Gfx->SdmaVaData.size != 0) bc250_shim_mem_free(Adev, &Gfx->SdmaVaData);
    if (Gfx->SdmaCopyIb.size != 0) bc250_shim_mem_free(Adev, &Gfx->SdmaCopyIb);
    if (Gfx->SdmaCopyRegions)
    {
        bc250_sdma_copy_regions_free(Adev, &Gfx->SdmaCopySrc, &Gfx->SdmaCopyDst);
        Gfx->SdmaCopyRegions = FALSE;
    }
    RtlZeroMemory(Gfx->RingOwes, sizeof(Gfx->RingOwes));          // the rings go with the pages
    RtlZeroMemory(Gfx->RingOwesSlot, sizeof(Gfx->RingOwesSlot));
    // The fence page is gone, so nothing may read a slot in it any more, and the rings are gone, so no VMID root this
    // instance programmed describes anything the next one will submit. SubmitFailed is NOT cleared: it is sticky for
    // the whole device start by design, and a teardown is not a reason to trust the path again.
    InterlockedExchange(&Gfx->SubmitSeq, 0);
    InterlockedExchange(&Gfx->SubmitInFlight, 0);
    InterlockedExchange(&Gfx->ComputeSeq, 0);                // ComputeFailed stays, as SubmitFailed does
    InterlockedExchange(&Gfx->ComputeInFlight, 0);
    // PagingSubmitFailed is left exactly like SubmitFailed above, for the same reason and on its own hardware.
    Gfx->PagingSubmitSeq = 0;
    InterlockedExchange(&Gfx->PagingSubmitInFlight, 0);
    // GfxAccessClose ran first and the caller holds GfxPagingLock exclusively: no reader of the table is left.
    Bc250VmidResetAll(&Gfx->Vmid, &Gfx->VmidHistory);
    Bc250VmFlushRingReset(&Gfx->GfxFlushState);
    Bc250VmFlushRingReset(&Gfx->ComputeFlushState);
    (void)VidMmBumpPteGen(Gfx->Sequence.Device);
    if (Gfx->Dispatch) { bc250_gfx_dispatch_teardown(Adev); Gfx->Dispatch = FALSE; }
    bc250_sdma_teardown(Adev);
    bc250_gfx_teardown(Adev);
    Gfx->SetUp = FALSE;
}

// Halted as the firmware had them? Read through the sequence's table, like everything else.
static BOOLEAN EnginesHalted(_In_ const BC250_DEVICE* Device)
{
    ULONG me = 0, mec = 0, sdma0 = 0, sdma1 = 0;

    if (!NT_SUCCESS(MmioGfxRead(Device, BC250_REG_GC_CP_ME_CNTL, &me)) || !NT_SUCCESS(MmioGfxRead(Device, BC250_REG_GC_CP_MEC_CNTL, &mec)) ||
        !NT_SUCCESS(MmioGfxRead(Device, BC250_REG_GC_SDMA0_F32_CNTL, &sdma0)) || !NT_SUCCESS(MmioGfxRead(Device, BC250_REG_GC_SDMA1_F32_CNTL, &sdma1)))
        return FALSE;
    GuardLog("gfx: CP_ME_CNTL 0x%08X, CP_MEC_CNTL 0x%08X, SDMA0/1_F32_CNTL 0x%X 0x%X", me, mec, sdma0, sdma1);
    return (me & BC250_CP_ME_HALTED) == BC250_CP_ME_HALTED && (mec & BC250_CP_MEC_HALTED) == BC250_CP_MEC_HALTED &&
           (sdma0 & BC250_SDMA_HALTED) != 0 && (sdma1 & BC250_SDMA_HALTED) != 0;
}

// Startup exclusively owns this unpublished device. No engine may consume
// new GTT mappings until the stage5 visibility commit completes.
NTSTATUS GfxBeginTranslationBootstrap(BC250_DEVICE* Device)
{
    BC250_GFX* gfx=(BC250_GFX*)Device->Gfx;
    if (Device->Started || Device->Wddm || !Device->FullWddm ||
        Device->GfxTlbBootstrap || !gfx || gfx->SetUp || gfx->StagesDone ||
        !EnginesHalted(Device)) return STATUS_INVALID_DEVICE_STATE;
    Device->GfxTlbBootstrap=TRUE;
    GuardLog("gfx: unpublished translation bootstrap entered with engines halted");
    return STATUS_SUCCESS;
}

// Runs under GfxPagingLock/GartLock. The barrier is inside the stage loop, so
// both incremental traced startup and a single full RUN obey the same order.
static int RunEngineStage(BC250_DEVICE* Device, struct amdgpu_device* Adev, ULONG Stage,
                          bc250_gfx_checkpoint_fn Checkpoint)
{
    BC250_SEQUENCE* sequence=(BC250_SEQUENCE*)Adev->backend;
    int result;
    if (Device->GfxTlbBootstrap && Stage>=BC250_GFX_STAGE_CP) return BC250_EINVAL;
    if (Checkpoint && Stage==BC250_GFX_STAGE_CP-1) Checkpoint("before-rlc-resume");
    result=g_Stages[Stage].Run(Adev);
    if (Checkpoint && Stage==BC250_GFX_STAGE_CP-1) Checkpoint("after-rlc-resume");
    if (result==0 && NT_SUCCESS(sequence->Fault) &&
        Stage==BC250_GFX_STAGE_CP-1 && Device->GfxTlbBootstrap) {
        if (Checkpoint) Checkpoint("before-gfx-visibility");
        result=GpuMemCompleteGfxBootstrap(Adev);
        if (Checkpoint) Checkpoint("after-gfx-visibility");
    }
    return result;
}

// Diagnostic observation, not a DMA-retirement predicate. AMD gfx_v10_0_soft_reset
// inspects GRBM_STATUS2.RLC_BUSY; a cleared RLC_ENABLE alone does not provide it.
// Existing safe-read allow-list only; failures remain explicit in the log.
void GfxTraceRlcState(_In_ const BC250_DEVICE* Device, _In_ const char* Phase)
{
    ULONG control=0, status2=0;
    NTSTATUS controlStatus, busyStatus;
    if (Device == NULL || !Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile)) return;
    controlStatus=MmioRead(Device,BC250_REG_GC_RLC_CNTL,&control);
    busyStatus=MmioRead(Device,BC250_REG_GC_GRBM_STATUS2,&status2);
    GuardLog("gfx: RLC %s CNTL 0x%08X read 0x%08X STATUS2 0x%08X read 0x%08X",
             Phase,control,(ULONG)controlStatus,status2,(ULONG)busyStatus);
    // AMD gfx_v10_0_soft_reset also classifies CP/GFX from GRBM_STATUS.
    // Keep the raw input and access status; this observation authorizes no reset.
    {
        ULONG status = 0;
        NTSTATUS readStatus = MmioRead(Device,BC250_REG_GC_GRBM_STATUS,&status);
        GuardLog("gfx: GRBM %s STATUS 0x%08X read 0x%08X",Phase,status,(ULONG)readStatus);
    }
}

// Experimental, default off. Only the unpublished automatic startup calls this;
// it is not a generic escape or an admission/retirement predicate.
NTSTATUS GfxPreparePspReload(_Inout_ BC250_DEVICE* Device)
{
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    BC250_GFX* gfx;
    struct amdgpu_device* adev = NULL;
    BOOLEAN enabled = FALSE;
    NTSTATUS status = STATUS_SUCCESS;
    int result = 0;
    ULONG mode = GuardReadSetting(L"EnableRlcReloadReset",0);
    if (!Device->FullWddm || (mode != 1 && mode != 2)) return STATUS_SUCCESS;
    KeEnterCriticalRegion();
    ExAcquirePushLockExclusive(&Device->GfxPagingLock);
    ExAcquireFastMutex(&Device->GartLock);
    gfx = (BC250_GFX*)Device->Gfx;
    if (Device->Wddm != NULL || gfx == NULL || gfx->SetUp || gfx->StagesDone != 0)
        status = STATUS_INVALID_DEVICE_STATE;
    else {
        status = GartDevice(Device,&adev,&enabled);
        if (NT_SUCCESS(status) && !enabled) status = STATUS_DEVICE_NOT_READY;
        if (NT_SUCCESS(status)) {
            void* previousBackend = adev->backend;
            adev->backend = &gfx->Sequence;
            SequenceBegin(&gfx->Sequence,Device,FALSE,NULL,0);
            result = mode == 2 ? bc250_gfx_rlc_reload_reset_readback(adev) : bc250_gfx_rlc_reload_reset(adev);
            status = gfx->Sequence.Fault;
            if (NT_SUCCESS(status) && result < 0) status = STATUS_IO_DEVICE_ERROR;
            adev->backend = previousBackend;
            GfxTraceRlcState(Device,"after-reload-reset-check");
        }
    }
    GuardLog("gfx: opt-in RLC reload reset mode %u result %d status 0x%08X",mode,result,status);
    ExReleaseFastMutex(&Device->GartLock);
    ExReleasePushLockExclusive(&Device->GfxPagingLock);
    KeLeaveCriticalRegion();
    return status;
#else
    UNREFERENCED_PARAMETER(Device);
    return STATUS_SUCCESS;
#endif
}

// A stage that stopped between nv_grbm_select(me, pipe, queue) and nv_grbm_select(0, 0, 0, 0) leaves GRBM_GFX_CNTL selecting
// a queue, and every later read of a per-queue register, the witness's sweeps included, would be of that queue. After a
// failed stage: back to 0, the value amdgpu leaves there after every selection (gfx_v10_0.c, nv.c nv_grbm_select). Outside the
// sequence, because a faulted sequence writes nothing any more; the register is in the sequence's table.
static void GrbmSelectDefault(_In_ const BC250_DEVICE* Device)
{
    ULONG select = 0;

    if (!NT_SUCCESS(MmioGfxRead(Device, BC250_REG_GC_GRBM_GFX_CNTL, &select))) return;
    if (select == 0) return;
    GuardLog("gfx: GRBM_GFX_CNTL was left at 0x%08X, back to 0: 0x%08X", select, MmioGfxWrite(Device, BC250_REG_GC_GRBM_GFX_CNTL, 0));
}

// Hardware halt only, SDMA before GFX. Storage ownership is unchanged. Returns whether engines read halted; Undo gets what
// the shim's undo returned (BC250_ETIME: the MEC did not let go of the KIQ's queue, facts M44; BC250_EBUSY: an SDMA
// engine halted with its read pointer still behind its write pointer, so it stopped holding packets that name pages of
// ours). GFX first if both failed, because the KIQ is the one whose recovery the next bring-up has a branch for.
static BOOLEAN HaltEngines(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_GFX* Gfx, _In_ struct amdgpu_device* Adev, _Out_ long* Undo)
{
    BOOLEAN quiet;
    long sdma = 0;

    *Undo = 0;
    GfxAccessClose(Device);

    if (Gfx->StagesDone >= BC250_GFX_STAGE_CP)
    {
        sdma = bc250_sdma_hw_fini(Adev);
        // Disables the three fault sources of late_init. The end-of-pipe enables of stage 8 stay set: harmless with the
        // queues unmapped and both CPs halted, but a second run to stage 8 meets them enabled.
        *Undo = bc250_gfx_hw_fini(Adev);
        if (*Undo == 0) *Undo = sdma;
        // nv_common_hw_fini(): the self-ring aperture goes last.
        if (Gfx->StagesDone >= BC250_GFX_STAGE_INTERRUPTS) (void)bc250_nbio_enable_doorbell_selfring_aperture(Adev, false);
        // The undo selects queues as well (the KIQ's dequeue), and a sequence that faults in between writes nothing any more.
        GrbmSelectDefault(Device);
        GfxTraceRlcState(Device,"after-stop");
    }
    // Before the CP stage no engine was released by us and no queue was mapped: nothing of ours is in use. (The PSP
    // releases SDMA by itself, facts M35, but an SDMA engine without a ring has no address of ours.)
    quiet = (Gfx->StagesDone < BC250_GFX_STAGE_CP) || EnginesHalted(Device);
    return quiet;
}

// PnP retirement of fully initialized engines: invalidate this owner's GTT
// while RLC, its VRAM CSB and PSP firmware remain owned. No backing is freed.
// Diagnostic Fini and pre-CP unwind keep their existing sequence.
static void GfxVmidProbe(_Inout_ BC250_GFX* Gfx, _In_ struct amdgpu_device* Adev);
static BOOLEAN GfxFenceArrivedAccess(_Inout_ BC250_DEVICE* Device, ULONG Seq);
static BOOLEAN GfxComputeFenceArrivedAccess(_Inout_ BC250_DEVICE* Device, ULONG Seq);

static BOOLEAN HaltForMappingRetirement(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_GFX* Gfx,
                                       _In_ struct amdgpu_device* Adev, _Out_ long* Undo)
{
    long sdma;
    BOOLEAN quiet;
    if (Gfx->StagesDone < BC250_GFX_STAGE_CP) return HaltEngines(Device,Gfx,Adev,Undo);
    GfxAccessClose(Device);
    sdma = bc250_sdma_hw_fini(Adev);
    *Undo = bc250_gfx_hw_fini_keep_rlc(Adev);
    if (*Undo == 0) *Undo = sdma;
    if (Gfx->StagesDone >= BC250_GFX_STAGE_INTERRUPTS)
        (void)bc250_nbio_enable_doorbell_selfring_aperture(Adev,false);
    GrbmSelectDefault(Device);
    quiet = EnginesHalted(Device) && *Undo == 0 && NT_SUCCESS(Gfx->Sequence.Fault);
    GfxTraceRlcState(Device,"after-cp-stop-before-mapping-retirement");
    if (quiet) {
        *Undo=bc250_sdma_reset_for_reload(Adev);
        quiet=*Undo==0 && NT_SUCCESS(Gfx->Sequence.Fault);
        GuardLog("gfx: SDMA reload reset result %ld fault 0x%08X",*Undo,Gfx->Sequence.Fault);
        GfxTraceRlcState(Device,"after-sdma-reload-reset");
    }
    if (quiet) {
        Gfx->Sequence.TraceRlcRetirement = TRUE;
        *Undo = GpuMemRetireGttMappings(Adev);
        Gfx->Sequence.TraceRlcRetirement = FALSE;
        quiet = *Undo == 0 && NT_SUCCESS(Gfx->Sequence.Fault);
        GfxTraceRlcState(Device,"after-owner-mapping-retirement");
    }
    // Even when mapping retirement failed, attempt the original RLC stop.
    // A faulted backend preserves its no-further-writes rule; caller retains
    // all owners on failure and never treats this attempt as a quiet verdict.
    bc250_gfx_rlc_stop(Adev);
    GfxTraceRlcState(Device,"after-stop");
    return quiet && NT_SUCCESS(Gfx->Sequence.Fault);
}

// Storage remains owned after HaltEngines. The caller must establish the
// applicable consumer/translation retirement before reaching this phase.
// Fini retains the original combined diagnostic behavior. PnP and startup
// unwind reach this helper only after PSP and GART hardware retirement.
static void ReleaseStoppedStorage(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_GFX* Gfx,
                                  _In_ struct amdgpu_device* Adev, BOOLEAN Quiet, long Undo)
{
    Gfx->Sequence.TraceRlcRetirement = !Gfx->Sequence.Plan && Gfx->StagesDone >= BC250_GFX_STAGE_CP;
    if (Gfx->Sequence.TraceRlcRetirement) GfxTraceRlcState(Device,"before-gfx-teardown");
    TearDown(Gfx, Adev);
    if (Gfx->Sequence.TraceRlcRetirement) GfxTraceRlcState(Device,"before-gfx-memory-release");
    Gfx->Sequence.TraceRlcRetirement = FALSE;
    // An undo that failed leaves an engine that may still hold an address of ours: its pages stay (they go back with a
    // later undo that succeeds, or never), but the state is reset all the same, because the way out of this is the next
    // bring-up's recovery branch (bc250_kiq_init_register), not a second undo on a halted MEC.
    Device->GfxStopQuiet=Quiet && Undo==0 && NT_SUCCESS(Gfx->Sequence.Fault);
    GpuMemRelease(Device, &Gfx->Sequence, Device->GfxStopQuiet);
    if (Gfx->StagesDone >= BC250_GFX_STAGE_CP) GfxTraceRlcState(Device,"after-gfx-memory-release");
    if (Quiet) { Gfx->StagesDone = 0; Gfx->CpStepDone = 0; Gfx->Failed = FALSE; }
}

static BOOLEAN Fini(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_GFX* Gfx, _In_ struct amdgpu_device* Adev, _Out_ long* Undo)
{
    BOOLEAN quiet = HaltEngines(Device, Gfx, Adev, Undo);
    ReleaseStoppedStorage(Device, Gfx, Adev, quiet, *Undo);
    return quiet;
}

// Diagnostic-only synchronous snapshots during unpublished CP1 startup. The
// caller retains both locks at PASSIVE_LEVEL, with special APCs enabled.
static void GfxStartupCheckpoint(const char* Phase)
{
    NT_ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL && !KeAreAllApcsDisabled());
    GuardLog("startup: CP1 checkpoint %s", Phase);
    GuardLogKeep();
}

// Same PASSIVE_LEVEL/special-APC contract as the CP1 checkpoint above.
static void GfxRlcCheckpoint(const char* Phase)
{
    NT_ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL && !KeAreAllApcsDisabled());
    GuardLog("startup: RLC boundary %s", Phase);
    GuardLogKeep();
}

// ---- one BC250_ESCAPE_RUN_GFX call, step by step ---------------------------------------------------------------------
//
// GfxExecute() at the end of this block is the list of these steps, in the order the escape's contract fixes:
//
//   the cleared reply -> GfxPagingLock, then GartLock -> the admission rules -> the GART device ->
//   the sequence (SequenceBegin, GpuMemBeginSequence) -> the rules of the operation itself -> the stages of a PLAN
//   or a RUN with the vsync re-arm, the submit device and the paging node published, or the halt of a FINI ->
//   what the sequence recorded -> GfxAccessOpen -> the summary line -> GartLock and GfxPagingLock released
//
// The admission rules read state and nothing else, so they are a decision over values: GFX_EXECUTE_RULES holds
// every value they read, and driver/kmd/test/gfx_execute_rules_test.c enumerates their whole input space.

// Every value the admission rules read. GfxPresent FALSE stands for Device->Gfx == NULL, and then no field of the
// engine object is meaningful: GfxExecuteAdmitCall refuses on it before any later rule reads one.
typedef struct _GFX_EXECUTE_RULES {
    ULONG Op;                   // BC250_GFX_OP_*
    ULONG LastStage;
    ULONG CpStep;               // internal to the unpublished startup; an escape never supplies one
    ULONG StagesDone;
    ULONG CpStepDone;
    BOOLEAN GfxPresent;         // Device->Gfx
    BOOLEAN GpuMemPresent;      // Device->GpuMem
    BOOLEAN PowerSuspended;
    BOOLEAN TlbBootstrap;       // Device->GfxTlbBootstrap
    BOOLEAN SetUp;
    BOOLEAN Failed;
    BOOLEAN GartEnabled;        // GartDevice()'s answer: the one value the state alone cannot give
    BOOLEAN PspLoaded;          // PspIsLoaded(), a read of psp->Loaded
    BOOLEAN IhActive;           // IhIsActive(), a read of ih->SetUp or ih->Enabled
} GFX_EXECUTE_RULES;

// One call of the GFX escape, as its steps see it. GfxExecuteBegin fixes every field but Gfx, Adev and Result.
typedef struct _GFX_EXECUTE {
    BC250_DEVICE* Device;
    BC250_ESCAPE_GFX* Data;
    BC250_GFX* Gfx;                     // Device->Gfx, read once the locks are held; NULL is a refusal
    struct amdgpu_device* Adev;         // GartDevice()'s, NULL until it has answered
    ULONG CpStep;
    BOOLEAN Plan;
    // The two persisted startups of the unpublished device. Both take GartLock in its unsafe form, which keeps
    // PASSIVE_LEVEL and special APC delivery, so that their checkpoints can write their files.
    BOOLEAN Kiq;                        // the KIQ CP step: GfxStartupCheckpoint
    BOOLEAN Rlc;                        // the RLC boundary of the first full-WDDM RUN: GfxRlcCheckpoint
    BOOLEAN Unsafe;                     // either of the two
    LARGE_INTEGER Frequency;
    long Result;                        // the operation's first failing return code, 0 if none
} GFX_EXECUTE;

// The out fields only. A refused call and a STATE write no more than a few of them again, so without this the caller
// would find the numbers of the call before it.
static void GfxExecuteClearReply(_Inout_ BC250_ESCAPE_GFX* Data)
{
    Data->Version = BC250_KMD_VERSION;
    Data->Result = 0;
    Data->FailedStage = 0;
    Data->FaultOffset = 0;
    Data->StagesDone = 0;
    Data->WriteCount = 0;
    Data->DoorbellCount = 0;
    Data->StageCount = 0;
    Data->VramBytes = 0;
    Data->GttBytes = 0;
    RtlZeroMemory(Data->Stages, sizeof(Data->Stages));
    RtlZeroMemory(Data->Doorbells, sizeof(Data->Doorbells));
    RtlZeroMemory(Data->Writes, sizeof(Data->Writes));
}

// The context and the cleared reply, before any lock is held.
static void GfxExecuteBegin(_Out_ GFX_EXECUTE* E, _Inout_ BC250_DEVICE* Device, _Inout_ BC250_ESCAPE_GFX* Data,
                            ULONG CpStep)
{
    RtlZeroMemory(E, sizeof(*E));
    E->Device = Device;
    E->Data = Data;
    E->CpStep = CpStep;
    E->Plan = (Data->Op == BC250_GFX_OP_PLAN);
    E->Kiq = CpStep == BC250_CP_KIQ_INIT &&
             KeGetCurrentIrql() == PASSIVE_LEVEL && !KeAreAllApcsDisabled();
    E->Rlc = !CpStep && Data->Op == BC250_GFX_OP_RUN &&
             Device->FullWddm && !Device->Started &&
             Data->LastStage == BC250_GFX_STAGE_CP-1 &&
             KeGetCurrentIrql() == PASSIVE_LEVEL && !KeAreAllApcsDisabled();
    E->Unsafe = E->Kiq || E->Rlc;
    GfxExecuteClearReply(Data);
    KeQueryPerformanceCounter(&E->Frequency);
}

// Both forms of the persisted startup write the same phase names, each on its own channel. They never both apply:
// the KIQ step has a CP step and the RLC boundary has none.
static void GfxExecuteCheckpoint(_In_ const GFX_EXECUTE* E, _In_ const char* Phase)
{
    if (E->Kiq) GfxStartupCheckpoint(Phase);
    if (E->Rlc) GfxRlcCheckpoint(Phase);
}

// GfxPagingLock first, GartLock second, held for the whole call. GfxExecuteLockLeave below releases them in the
// opposite order and reads the same E->Unsafe, so the two forms of the fast mutex stay paired.
static void GfxExecuteLockEnter(_In_ const GFX_EXECUTE* E)
{
    GfxExecuteCheckpoint(E, "acquire-paging-lock");
    KeEnterCriticalRegion();
    ExAcquirePushLockExclusive(&E->Device->GfxPagingLock);
    if (!E->Unsafe) { ExAcquireFastMutex(&E->Device->GartLock); return; }
    GfxExecuteCheckpoint(E, "acquire-gart-lock");
    // ExAcquireFastMutexUnsafe is permitted inside KeEnterCriticalRegion.
    // It preserves PASSIVE_LEVEL and special APC delivery for Zw file I/O.
    // The same mutex and lock order remain held throughout the sequence.
    ExAcquireFastMutexUnsafe(&E->Device->GartLock);
    GfxExecuteCheckpoint(E, "locks-acquired");
}

static void GfxExecuteLockLeave(_In_ const GFX_EXECUTE* E)
{
    if (E->Unsafe) ExReleaseFastMutexUnsafe(&E->Device->GartLock);
    else ExReleaseFastMutex(&E->Device->GartLock);
    ExReleasePushLockExclusive(&E->Device->GfxPagingLock);
    KeLeaveCriticalRegion();
}

// Everything the rules read, taken once. GartEnabled stays FALSE here, because GartDevice() answers it only after
// the rules that do not need it have passed. PspIsLoaded and IhIsActive are field reads with no side effect, so the
// view may hold them for every operation, the ones whose rules never look at them included.
static void GfxExecuteRules(_In_ const GFX_EXECUTE* E, _Out_ GFX_EXECUTE_RULES* R)
{
    const BC250_GFX* gfx = E->Gfx;

    RtlZeroMemory(R, sizeof(*R));
    R->Op = E->Data->Op;
    R->LastStage = E->Data->LastStage;
    R->CpStep = E->CpStep;
    R->GfxPresent = gfx != NULL;
    R->GpuMemPresent = E->Device->GpuMem != NULL;
    R->TlbBootstrap = E->Device->GfxTlbBootstrap;
    R->PspLoaded = PspIsLoaded(E->Device);
    R->IhActive = IhIsActive(E->Device);
    if (gfx == NULL) return;
    R->StagesDone = gfx->StagesDone;
    R->CpStepDone = gfx->CpStepDone;
    R->PowerSuspended = gfx->PowerSuspended;
    R->SetUp = gfx->SetUp;
    R->Failed = gfx->Failed;
}

// Which call the device admits at all. STATUS_INVALID_PARAMETER says the request itself is malformed,
// STATUS_INVALID_DEVICE_STATE that the device is not where the operation needs it, and STATUS_DEVICE_NOT_READY
// that there is no engine object to ask. The rules are in the order of the refusals the escape's contract names.
static NTSTATUS GfxExecuteAdmitCall(_In_ const GFX_EXECUTE_RULES* R)
{
    if (R->Op > BC250_GFX_OP_STATE) return STATUS_INVALID_PARAMETER;
    if (!R->GfxPresent || !R->GpuMemPresent) return STATUS_DEVICE_NOT_READY;
    if (R->PowerSuspended && R->Op != BC250_GFX_OP_STATE) return STATUS_INVALID_DEVICE_STATE;
    if (R->Op <= BC250_GFX_OP_RUN && (R->LastStage == 0 || R->LastStage > BC250_GFX_STAGE_COUNT))
        return STATUS_INVALID_PARAMETER;
    // A startup that stopped between two CP steps owns stage 6: a whole RUN would run a step of it again.
    if (!R->CpStep && R->Op == BC250_GFX_OP_RUN &&
        R->CpStepDone != 0 && R->CpStepDone < BC250_CP_COMPUTE_TEST)
        return STATUS_INVALID_DEVICE_STATE;
    // A CP step is one step of stage 6, in order, for the unpublished startup, and never inside the TLB bootstrap.
    if (R->CpStep &&
        (R->TlbBootstrap || R->Op != BC250_GFX_OP_RUN || R->LastStage != BC250_GFX_STAGE_CP ||
         R->CpStep > BC250_CP_COMPUTE_TEST || R->CpStep != R->CpStepDone + 1 ||
         R->StagesDone != (ULONG)(R->CpStep == BC250_CP_KIQ_INIT ? BC250_GFX_STAGE_CP - 1 : BC250_GFX_STAGE_CP)))
        return STATUS_INVALID_DEVICE_STATE;
    return STATUS_SUCCESS;
}

// What the operation itself needs of the device. A plan is about hardware this driver instance has not touched; a
// run needs what amdgpu had at this point, and interrupt sources only behind an enabled IH ring (amdgpu's order:
// navi10_ih_irq_init at 0.25 s, the sources at 1.56 s); a FINI needs something to give back.
static NTSTATUS GfxExecuteAdmitWork(_In_ const GFX_EXECUTE_RULES* R)
{
    if (R->Op == BC250_GFX_OP_PLAN)
        return (R->StagesDone != 0 || R->SetUp) ? STATUS_INVALID_DEVICE_STATE : STATUS_SUCCESS;
    if (R->Op == BC250_GFX_OP_RUN)
        return (!R->GartEnabled || !R->PspLoaded || R->Failed ||
                (!R->CpStep && R->LastStage <= R->StagesDone) ||
                (R->LastStage >= BC250_GFX_STAGE_INTERRUPTS && !R->IhActive))
               ? STATUS_INVALID_DEVICE_STATE : STATUS_SUCCESS;
    if (R->Op == BC250_GFX_OP_FINI)
        return (R->StagesDone == 0 && !R->SetUp) ? STATUS_INVALID_DEVICE_STATE : STATUS_SUCCESS;
    return STATUS_SUCCESS;              // STATE never reaches the work phase
}

// The engine object, the rules that read state only, and then the GART device, which every operation needs and
// which may still set the GART up on its first call.
static NTSTATUS GfxExecuteAdmitted(_Inout_ GFX_EXECUTE* E, _Out_ GFX_EXECUTE_RULES* Rules)
{
    BOOLEAN gartEnabled = FALSE;
    NTSTATUS status;

    E->Gfx = (BC250_GFX*)E->Device->Gfx;
    GfxExecuteRules(E, Rules);
    status = GfxExecuteAdmitCall(Rules);
    if (!NT_SUCCESS(status)) return status;
    status = GartDevice(E->Device, &E->Adev, &gartEnabled);
    Rules->GartEnabled = gartEnabled;
    return status;
}

// One stage of the bring-up, or one CP step of stage 6. A run counts the stage as done before its first write,
// because from there on this driver instance has touched the hardware. Answers whether a next stage may follow.
static BOOLEAN GfxExecuteStage(_Inout_ GFX_EXECUTE* E, ULONG Stage)
{
    BC250_GFX* gfx = E->Gfx;
    BC250_ESCAPE_GFX_STAGE* got = &E->Data->Stages[E->Data->StageCount++];
    LARGE_INTEGER start;

    got->Stage = Stage;
    got->FirstWrite = gfx->Sequence.WriteCount;
    start = KeQueryPerformanceCounter(NULL);
    if (!E->Plan) gfx->StagesDone = Stage;
    gfx->Sequence.TraceBootstrapTlb = E->Rlc;
    got->Result = E->CpStep ? bc250_gfx_cp_resume_step_traced(E->Adev, E->CpStep,
        E->Kiq ? GfxStartupCheckpoint : NULL) : RunEngineStage(E->Device, E->Adev, Stage,
            E->Rlc ? GfxRlcCheckpoint : NULL);
    gfx->Sequence.TraceBootstrapTlb = FALSE;
    if (E->CpStep && got->Result == 0 && NT_SUCCESS(gfx->Sequence.Fault)) gfx->CpStepDone = E->CpStep;
    got->Microseconds = Microseconds(start, E->Frequency);
    if (E->CpStep) GuardLog("gfx: CP step %lu: rc %d, %u writes, %u us", E->CpStep,
                            got->Result, gfx->Sequence.WriteCount, got->Microseconds);
    else GuardLog("gfx: stage %u (%s)%s: rc %d, %u writes so far, %u us", Stage, g_Stages[Stage].Name,
                  E->Plan ? " planned" : "", got->Result, gfx->Sequence.WriteCount, got->Microseconds);
    if (got->Result == 0 && NT_SUCCESS(gfx->Sequence.Fault)) return TRUE;
    E->Result = got->Result;
    E->Data->FailedStage = Stage;
    if (!E->Plan) { gfx->Failed = TRUE; GrbmSelectDefault(E->Device); }
    return FALSE;
}

// ControlInterrupt often arms VUPDATE_NO_LOCK during StartDevice, before this bring-up's IH
// ring exists, so the enable bit is set and nothing is delivered (the picture run's 0 acks).
// Writing it again once stage 8 has enabled the sources is idempotent if the bit survived.
// Independent of the two publications below: a run opens all the gates it can.
static void GfxExecuteRearmVsync(_Inout_ GFX_EXECUTE* E)
{
    if (!E->Device->VidPnFlipEnabled || !E->Device->DcnVsyncArmed ||
        E->Gfx->StagesDone < BC250_GFX_STAGE_INTERRUPTS || E->Gfx->Failed) return;
    (void)DcnVsyncEnable(E->Device, TRUE);
    GuardLog("gfx: hardware vsync re-armed after the interrupt sources");
}

// ADR 0008 stage C and D: the first RUN to reach stage 8 with the gate open captures what the fast-path submitters
// and GfxSubmitPaging need at DISPATCH_LEVEL - a live device, a live ring pointer and the engine state - the same
// place as ih.c's DpcAdev. Once, not on every call: SubmitDevicePtr and PagingReady stay set until the next
// TearDown, which clears them first of everything (matching SubmitAdev's own comment above).
static void GfxExecutePublishSubmit(_Inout_ GFX_EXECUTE* E)
{
    BC250_GFX* gfx = E->Gfx;

    if (!gfx->SubmitGate || !gfx->FencePage ||
        InterlockedCompareExchangePointer((PVOID*)&gfx->SubmitDevicePtr, NULL, NULL) != NULL ||
        gfx->StagesDone < BC250_GFX_STAGE_INTERRUPTS || gfx->Failed || !NT_SUCCESS(gfx->Sequence.Fault)) return;
    if (gfx->VmidPoolGate) GfxVmidProbe(gfx, E->Adev);
    InterlockedExchangePointer((PVOID*)&gfx->SubmitDevicePtr, E->Adev);
}

static void GfxExecutePublishPaging(_Inout_ GFX_EXECUTE* E)
{
    BC250_GFX* gfx = E->Gfx;
    struct amdgpu_device* adev = E->Adev;

    if (!gfx->PagingGate || gfx->PagingCopyStaging.size < PAGE_SIZE || gfx->PagingReady ||
        gfx->StagesDone < BC250_GFX_STAGE_INTERRUPTS || gfx->Failed || !NT_SUCCESS(gfx->Sequence.Fault)) return;
    gfx->PagingRing = &adev->sdma.instance[0].ring;
    gfx->PagingDevicePtr = adev;
    gfx->PagingWindowReady = adev->gart.bo != NULL &&
        PagingWindowInit(adev->gmc.gart_start, adev->gmc.gart_size,
                         adev->gart.bo->gpu_addr, adev->gart.table_size, &gfx->PagingWindow);
    gfx->PagingReady = TRUE;
    GuardLog("gfx: paging node ready, SDMA0 doorbell 0x%X, per-buffer private commands",
             gfx->PagingRing->doorbell_index);
}

// A plan or a run: the memory, the completion page of OS submission, the stages, and then either the plan's
// complete unwind or the publications a successful run opens.
static NTSTATUS GfxExecuteBringUp(_Inout_ GFX_EXECUTE* E)
{
    BC250_GFX* gfx = E->Gfx;
    ULONG stage, first;

    if (!E->Plan) gfx->PagingCpuBootstrap = FALSE;
    E->Result = SetUp(gfx, E->Adev);
    if (E->Result != 0) return STATUS_INSUFFICIENT_RESOURCES;
    // OS submission needs its completion page before adapter admission.
    // The diagnostic IB page is unrelated: OS jobs carry their own IB.
    if (!E->Plan && gfx->SubmitGate && !gfx->FencePage) {
        E->Result = bc250_gfx_fence_page_alloc(E->Adev);
        if (E->Result != 0) return STATUS_INSUFFICIENT_RESOURCES;
        gfx->FencePage = TRUE;
    }
    first = E->CpStep ? BC250_GFX_STAGE_CP : (E->Plan ? 1 : gfx->StagesDone + 1);
    for (stage = first; stage <= E->Data->LastStage; stage++)
        if (!GfxExecuteStage(E, stage)) break;
    if (E->Plan)
    {
        TearDown(gfx, E->Adev);
        // The GPU never heard of this memory: no register or doorbell write was executed, and a PLAN's pages
        // are not entered into the GART table (gpumem.c).
        GpuMemRelease(E->Device, &gfx->Sequence, TRUE);
        return STATUS_SUCCESS;
    }
    GfxExecuteRearmVsync(E);
    GfxExecutePublishSubmit(E);
    GfxExecutePublishPaging(E);
    return STATUS_SUCCESS;
}

// Nothing of node 0 and nothing of node 2 is still on a ring. The caller closed GfxAccess first, so no fast-path
// GFX or Compute submit can slip in between this check and the halt. A refusal names the submission that holds the
// halt back; the two sequence numbers are read before the first fence question, which may itself report a fence.
static BOOLEAN GfxExecuteRingsIdle(_Inout_ GFX_EXECUTE* E)
{
    BC250_GFX* gfx = E->Gfx;
    ULONG submitSeq = (ULONG)InterlockedCompareExchange(&gfx->SubmitSeq, 0, 0);
    ULONG computeSeq = (ULONG)InterlockedCompareExchange(&gfx->ComputeSeq, 0, 0);

    if (InterlockedCompareExchange(&gfx->SubmitInFlight, 0, 0) != 0 &&
        InterlockedCompareExchange(&gfx->SubmitFailed, 0, 0) == 0 &&
        !GfxFenceArrivedAccess(E->Device, submitSeq))
    {
        GuardLog("gfx: fini refused, submission %lu is still on the ring", submitSeq);
        return FALSE;
    }
    if (InterlockedCompareExchange(&gfx->ComputeInFlight, 0, 0) != 0 &&
        InterlockedCompareExchange(&gfx->ComputeFailed, 0, 0) == 0 &&
        !GfxComputeFenceArrivedAccess(E->Device, computeSeq))
    {
        GuardLog("gfx: fini refused, compute submission %lu is still on the ring", computeSeq);
        return FALSE;
    }
    return TRUE;
}

// amdgpu's hw_fini order. Review 13 + Perf Wave 3B: report arrived GFX and Compute fences while GfxAccess is still
// open, then close GfxAccess BEFORE the idle check, and reopen it on a BUSY refusal.
static NTSTATUS GfxExecuteFini(_Inout_ GFX_EXECUTE* E)
{
    WddmGpuFence(E->Device);            // a fence that has arrived is reported as one, not by the watchdog later
    WddmGpuFenceCompute(E->Device);
    GfxAccessClose(E->Device);
    if (!GfxExecuteRingsIdle(E))
    {
        GfxAccessOpen(E->Device);
        return STATUS_DEVICE_BUSY;
    }
    if (!Fini(E->Device, E->Gfx, E->Adev, &E->Result)) return STATUS_IO_DEVICE_ERROR;
    return STATUS_SUCCESS;
}

// What the sequence recorded, and the caller's write buffer given back. A refused register access outranks a
// success: an operation can return 0 with the sequence's own table having refused a write.
static NTSTATUS GfxExecuteSequenceReport(_Inout_ GFX_EXECUTE* E, NTSTATUS Status)
{
    BC250_ESCAPE_GFX* data = E->Data;
    BC250_GFX* gfx = E->Gfx;

    if (NT_SUCCESS(Status)) Status = gfx->Sequence.Fault;
    data->FaultOffset = gfx->Sequence.FaultOffset;
    data->WriteCount = gfx->Sequence.WriteCount;
    data->DoorbellCount = GpuMemEndSequence(E->Device, &data->VramBytes, &data->GttBytes);
    gfx->Sequence.Writes = NULL;            // the caller's buffer goes away with this call
    gfx->Sequence.MaxWrites = 0;
    return Status;
}

// The work of one operation, inside the sequence that records its register writes and its doorbells. The shim's
// backend pointer is taken for this call only and is given back on every path out.
static NTSTATUS GfxExecuteOperation(_Inout_ GFX_EXECUTE* E, _In_ const GFX_EXECUTE_RULES* Rules)
{
    void* previousBackend = E->Adev->backend;
    NTSTATUS status;

    E->Adev->backend = &E->Gfx->Sequence;
    SequenceBegin(&E->Gfx->Sequence, E->Device, E->Plan, E->Data->Writes, BC250_GFX_MAX_WRITES);
    GpuMemBeginSequence(E->Device, E->Data->Doorbells, BC250_GFX_MAX_DOORBELLS);
    status = GfxExecuteAdmitWork(Rules);
    if (NT_SUCCESS(status))
        status = Rules->Op == BC250_GFX_OP_FINI ? GfxExecuteFini(E) : GfxExecuteBringUp(E);
    status = GfxExecuteSequenceReport(E, status);
    E->Adev->backend = previousBackend;
    return status;
}

static void GfxExecute(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_ESCAPE_GFX* Data, ULONG CpStep)
{
    GFX_EXECUTE e;
    GFX_EXECUTE_RULES rules;
    NTSTATUS status;

    GfxExecuteBegin(&e, Device, Data, CpStep);
    GfxExecuteLockEnter(&e);
    status = GfxExecuteAdmitted(&e, &rules);
    if (NT_SUCCESS(status) && Data->Op != BC250_GFX_OP_STATE) status = GfxExecuteOperation(&e, &rules);
    if (Data->Op == BC250_GFX_OP_RUN && NT_SUCCESS(status) && e.Gfx != NULL && !e.Gfx->Failed &&
        e.Gfx->StagesDone >= BC250_GFX_STAGE_INTERRUPTS) GfxAccessOpen(Device);
    if (e.Gfx != NULL) Data->StagesDone = e.Gfx->StagesDone;
    GuardLog("gfx: op %u to stage %u -> 0x%08X, result %d, %u writes, %u doorbells", Data->Op, Data->LastStage,
             status, e.Result, Data->WriteCount, Data->DoorbellCount);
    GfxExecuteLockLeave(&e);

    Data->Result = e.Result;
    Data->NtStatus = (unsigned long)status;
    Data->Status = (NT_SUCCESS(status) && e.Result == 0) ? BC250_ESCAPE_STATUS_DONE : BC250_ESCAPE_STATUS_REFUSED;
}

// Diagnostic commands and device startup share the same implementation.
// BD-167: the user-reachable GFX escape entry (arbitrary RUN_GFX op) exists only in the lab flavour. GfxExecute()
// stays in every build because GfxInitializeHardware (startup.c) drives it with driver-built state during
// bring-up and the gfx ring test; the release removes this user-data entry, also unreachable because display.c
// compiles out its arm.
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
void GfxEscape(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_ESCAPE_GFX* Data)
{
    GfxExecute(Device,Data,0);
}
#endif

// Opt-in hardware control before WDDM publication, never alongside OS submissions.
// Keep the external full-WDDM escape allow-list observational. A failure takes
// the ordinary startup unwind, which owns all resources until engine retirement.
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
static NTSTATUS SdmaVaStartupControl(BC250_DEVICE* Device);
#endif

static NTSTATUS SdmaIbStartupControl(BC250_DEVICE* Device)
{
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    BC250_ESCAPE_SDMACOPY control;
    ULONG trial;
    if (GuardReadSetting(L"EnableSdmaIbControl",0)==0 &&
        GuardReadSetting(L"EnableSdmaVaControl",0)==0) return STATUS_SUCCESS;
    if (!Device->FullWddm || Device->Started || Device->Wddm != NULL)
        return STATUS_INVALID_DEVICE_STATE;
    for (trial=0;trial<4;trial++) {
        RtlZeroMemory(&control,sizeof(control));
        control.Magic=BC250_ESCAPE_MAGIC;
        control.Command=(trial==0 || trial==3) ? BC250_ESCAPE_RUN_SDMACOPY : BC250_ESCAPE_RUN_SDMAIB;
        control.Bytes=trial<2 ? BC250_SDMACOPY_DEFAULT_BYTES : BC250_SDMACOPY_MAX_BYTES;
        GuardLog("startup: SDMA control %lu command %lu bytes %lu begin",trial,control.Command,control.Bytes);
        GuardLogKeep();
        SdmaCopyEscape(Device,&control);
        GuardLog("startup: SDMA control %lu status %lu NT 0x%08lX result %ld fence %lu/%lu compare %lu matched %lu",
                 trial,control.Status,control.NtStatus,control.Result,control.LastSeq,control.LastValue,
                 control.BytesCompared,control.Matched);
        GuardLogKeep();
        if (!NT_SUCCESS((NTSTATUS)control.NtStatus)) return (NTSTATUS)control.NtStatus;
        if (control.Status!=BC250_ESCAPE_STATUS_DONE || control.Result!=0 ||
            control.LastSeq==0 || control.LastValue!=control.LastSeq ||
            control.BytesCompared!=control.Bytes || !control.Matched) return STATUS_IO_DEVICE_ERROR;
    }
    if (GuardReadSetting(L"EnableSdmaVaControl",0)!=0) {
        NTSTATUS status;
        GuardLog("startup: SDMA VMID2 translated control begin");
        GuardLogKeep();
        status=SdmaVaStartupControl(Device);
        GuardLogKeep();
        return status;
    }
    return STATUS_SUCCESS;
#else
    UNREFERENCED_PARAMETER(Device);
    return STATUS_SUCCESS;
#endif
}

// PASSIVE_LEVEL. Caller owns nonpaged report storage through this synchronous
// call. Keep detailed partial-progress output for the eventual startup unwind.
NTSTATUS GfxInitializeHardware(BC250_DEVICE* Device, BC250_ESCAPE_GFX* Report)
{
    NTSTATUS status;
    ULONG stage, first, cp;
    BOOLEAN trace;
    if (!Report) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Report,sizeof(*Report));
    Report->Magic=BC250_ESCAPE_MAGIC;Report->Command=BC250_ESCAPE_RUN_GFX;
    Report->Op=BC250_GFX_OP_RUN;
    Report->LastStage=BC250_GFX_STAGE_INTERRUPTS;
    if (!Device) status=STATUS_INVALID_PARAMETER;
    else if (KeGetCurrentIrql()!=PASSIVE_LEVEL) status=STATUS_INVALID_DEVICE_STATE;
    else if (Device->GpuStopUnconfirmed) status=STATUS_DEVICE_HARDWARE_ERROR;
    else {
        trace=GuardReadSetting(L"KeepLog",0)!=0;
        first=trace?1:BC250_GFX_STAGE_INTERRUPTS;
        status=STATUS_SUCCESS;
        // Startup owns the unpublished device. Incremental RUN already preserves
        // setup and completed stages. Outer snapshots run outside GfxExecute's
        // locks. Selected CP1/RLC boundaries keep PASSIVE_LEVEL and special APCs
        // inside the same locks via the unsafe-fast-mutex path.
        // In trace mode Report describes the last attempted
        // stage; the persisted snapshots retain earlier detailed stage reports.
        for (stage=first;stage<=BC250_GFX_STAGE_INTERRUPTS;stage++) {
            Report->LastStage=stage;
            if (trace) {
                GuardLog("startup: entering GFX stage %lu",stage);
                GuardLogKeep();
            }
            if (trace && stage == BC250_GFX_STAGE_CP) {
                for (cp=BC250_CP_KIQ_INIT;cp<=BC250_CP_COMPUTE_TEST;cp++) {
                    GuardLog("startup: entering CP step %lu",cp);
                    GuardLogKeep();
                    GfxExecute(Device,Report,cp);
                    GuardLog("startup: CP step %lu returned 0x%08X result %ld",cp,Report->NtStatus,Report->Result);
                    GuardLogKeep();
                    if (!NT_SUCCESS((NTSTATUS)Report->NtStatus) || Report->Status!=BC250_ESCAPE_STATUS_DONE ||
                        Report->Result!=0 || Report->FailedStage) break;
                }
            } else GfxExecute(Device,Report,0);
            status=(NTSTATUS)Report->NtStatus;
            if (NT_SUCCESS(status) && (Report->Status!=BC250_ESCAPE_STATUS_DONE || Report->Result!=0 ||
                Report->FailedStage || Report->StagesDone<stage)) status=STATUS_IO_DEVICE_ERROR;
            if (trace) GuardLogKeep();
            if (!NT_SUCCESS(status)) break;
        }
    }
    if (NT_SUCCESS(status)) status=SdmaIbStartupControl(Device);
    Report->NtStatus=(unsigned long)status;
    Report->Status=NT_SUCCESS(status)?BC250_ESCAPE_STATUS_DONE:BC250_ESCAPE_STATUS_REFUSED;
    return status;
}


// ---- stage C: one indirect buffer on the gfx ring (ADR 0008) --------------------------------------------------------------
//
// The ring side of a submission, so that wddm.c keeps its distance from the shim's types. Everything it does is in
// driver/shim: bc250_gmc_set_vmid_pd() points a VMID's page directory at the submitting process's root and invalidates
// it by MMIO, bc250_gfx_submit_ib() writes PACKET3_INDIRECT_BUFFER and an interrupting RELEASE_MEM into the gfx ring
// and rings the doorbell. What is here is the policy around them.
//
// GFX jobs now reserve aligned space against the CP read pointer. The completion
// queue in wddm.c owns scheduler fences; this layer keeps a cumulative HW sequence.
// VMID root changes still drain prior work because the flush is CPU MMIO.
//
// Nothing here waits for the GPU. GfxSubmitIbs() returns as soon as the doorbell is rung; the completion is the
// end-of-pipe interrupt, which ih.c's DPC turns into a GfxFenceArrived() call.

static BOOLEAN GfxSubmitArmed(_In_ const BC250_GFX* gfx)
{
    // Stage 8 and not 6: the fence carries AMDGPU_FENCE_FLAG_INT, and without the interrupt sources of stage 8 the
    // completion would never be reported, only polled. Without the IH ring stage 8 cannot have run at all (GfxEscape).
    return gfx != NULL && gfx->SubmitGate && gfx->SetUp && !gfx->PowerSuspended && !gfx->Failed && gfx->SubmitFailed == 0 &&
           gfx->StagesDone >= BC250_GFX_STAGE_INTERRUPTS;
}

static BOOLEAN GfxSubmitReadyAccess(_In_ const BC250_DEVICE* Device)
{
    const BC250_GFX* gfx = (const BC250_GFX*)Device->Gfx;

    return GfxSubmitArmed(gfx) && gfx->SubmitInFlight == 0;
}

BOOLEAN GfxSubmitReady(_In_ const BC250_DEVICE* Device)
{
    BOOLEAN result;
    if (GfxAccessAcquire(Device) == NULL)
    {
        return FALSE;
    }
    result = GfxSubmitReadyAccess(Device);
    GfxAccessRelease(Device);
    return result;
}

static BOOLEAN GfxSubmitBusyAccess(_In_ const BC250_DEVICE* Device)
{
    const BC250_GFX* gfx = (const BC250_GFX*)Device->Gfx;

    // Outstanding GPU work on either ring. It says nothing about the next submission: only the status of
    // GfxSubmitIbs or GfxSubmitComputeIbs does.
    return GfxSubmitArmed(gfx) && (gfx->SubmitInFlight != 0 || gfx->ComputeInFlight != 0);
}

BOOLEAN GfxSubmitBusy(_In_ const BC250_DEVICE* Device)
{
    BOOLEAN result;
    if (GfxAccessAcquire(Device) == NULL)
    {
        return FALSE;
    }
    result = GfxSubmitBusyAccess(Device);
    GfxAccessRelease(Device);
    return result;
}

static void GfxSubmitFailAccess(_Inout_ BC250_DEVICE* Device)
{
    BC250_GFX* gfx = (BC250_GFX*)Device->Gfx;

    if (gfx == NULL) return;
    // Once, however often the caller says it: a watchdog that fires twice should not fill the log ring. The write
    // pointer is left where it stands, because facts M59/M60 say a hardware pointer only counts up and a re-init has
    // to adopt it, so abandoning the ring is the safe act and rewinding it is not.
    if (InterlockedExchange(&gfx->SubmitFailed, 1) == 0)
    {
        struct amdgpu_device* adev = gfx->SubmitAdev;
        ULONG seq = (ULONG)InterlockedCompareExchange(&gfx->SubmitSeq, 0, 0);
        GuardLog("gfx: submission gate closed pending recovery (seq %lu in flight, slot 0x%X)",
                 seq, adev != NULL ? (ULONG)bc250_gfx_fence_read(adev, BC250_SUBMIT_FENCE_SLOT) : 0);
    }
    // KMD196: signal on every closure, so a held submission retests the closed
    // gate rather than waiting out its whole 500 ms budget. A recovery admission
    // has already drained those callers; its extra wake is harmless.
    GfxRetireSignal(Device);
}

// D5: the count of per-submit lines HotSubmitLog left out. Read through the same access gate as every other
// answer about gfx state, so a stop in flight gives 0 rather than touching freed state.
ULONG GfxHotSubmitLinesSkipped(_In_ const BC250_DEVICE* Device)
{
    BC250_GFX* gfx = GfxAccessAcquire(Device);
    ULONG skipped;

    if (gfx == NULL) return 0;
    skipped = (ULONG)InterlockedCompareExchange(&gfx->HotSubmitLinesSkipped, 0, 0);
    GfxAccessRelease(Device);
    return skipped;
}

// BD-097: the paging submit line's own tally - submits, lines left out and summary lines - for the log summary,
// through the same access gate. Read under PagingLogLock, so the three numbers are one moment.
void GfxPagingLogCounts(_In_ const BC250_DEVICE* Device, _Out_ ULONG* Submits, _Out_ ULONG* Skipped,
                        _Out_ ULONG* Summaries)
{
    BC250_GFX* gfx = GfxAccessAcquire(Device);
    KIRQL irql;

    *Submits = *Skipped = *Summaries = 0;
    if (gfx == NULL) return;
    KeAcquireSpinLock(&gfx->PagingLogLock, &irql);
    *Submits = gfx->PagingLogRate.Calls;
    *Skipped = gfx->PagingLogRate.Skipped;
    *Summaries = gfx->PagingLogRate.Summaries;
    KeReleaseSpinLock(&gfx->PagingLogLock, irql);
    GfxAccessRelease(Device);
}

// Temporary admission closure for an OS-requested engine reset. A successful
// reset need not fault StartHealth; a prior real fault is never cleared here.
void GfxSubmitClose(_Inout_ BC250_DEVICE* Device)
{
    if (GfxAccessAcquire(Device) == NULL)
    {
        return;
    }
    GfxSubmitFailAccess(Device);
    GfxAccessRelease(Device);
}

void GfxSubmitFail(_Inout_ BC250_DEVICE* Device)
{
    StartHealthFault(Device);
    GfxSubmitClose(Device);
}

// KMD196. The generation is bumped before the event is set, so a waiter that cleared the event and then found
// the generation moved retests instead of sleeping through its own wake, and a second waiter's clear cannot
// swallow the first one's. IO_NO_INCREMENT: a submit thread owes nothing to the DPC that woke it.
void GfxRetireSignal(_Inout_ BC250_DEVICE* Device)
{
    InterlockedIncrement(&Device->GfxRetireGeneration);
    KeSetEvent(&Device->GfxRetireEvent, IO_NO_INCREMENT, FALSE);
}

// M15.12 stage 1 (docs/archive/design/hang-recovery.md). Drain only: the WDDM reset transaction
// reopens both gates together later. Called from DxgkDdiResetEngine at PASSIVE_LEVEL,
// with WDDM submission admission frozen and active submitters drained, under HangRecoveryMode,
// never on the normal path, after the caller has put a pending
// record on the disk (GuardRecordHangRecovery).
//
// amdgpu_ring_soft_recovery's loop (hang_recovery.h Bc250HangKillLoop): while the fence has not signalled and the
// 10 ms budget lasts, issue amdgpu's gfx_v10_0_ring_soft_recovery (bc250_gfx_soft_recover_vmid: SQ_CMD KILL
// broadcast on Vmid). Like upstream it looks before it kills, so a sequence that retired on its own gets no kill at
// all. The sequence waited for is the newest one emitted: the ring runs in order, so its retiring means every job
// before it retired too - the end-of-pipe behind the killed waves fired and the ring drained to idle, and only then
// may the node take new work. Deviation from upstream: a 100 us stall between kills (umr's retry cadence) where
// amdgpu spins; same 10 ms bound.
//
// The register path. Every MMIO access of the shim goes through adev->backend, and the backend checks the offset
// against its sequence's table. SQ_CMD is in the GFX table only (gen_regs.py), so the kill runs the way every other
// GFX operation runs (GfxSubmitIbs): under GartLock, with the gfx sequence installed as the backend for the loop and
// put back after it. 0.7.216.16 issued the kill through whatever backend was installed, which is the GART
// sequence: lab trial D1 (2026-10-07) logged "gart: register 0x08DEC refused (0xC0000022), sequence stopped" at
// the first kill and 95 kills of which none reached the register. A kill counts only when the sequence has
// recorded no fault after it, and the first refusal ends the loop with its own log line.
//
// Vmid is the hung job's VMID, chosen by the caller out of the completion-queue entry and checked against
// Bc250KillVmidValid: with the VMID pool (0.7.214, vmid_pool.h) there is no single application VMID any more, so
// this function must not assume one. ALREADY_RETIRED or DRAINED means the newest
// sequence retired. The caller must still validate and commit both gates under
// WDDM Lock, then signal held submissions. NOT_DRAINED leaves the gates closed.
typedef struct _GFX_KILL_CONTEXT {
    BC250_GFX* Gfx;
    struct amdgpu_device* Adev;
    ULONG Seq;
    ULONG Vmid;
    ULONG Slot;                         // the fence slot of the ring being recovered: node 0's or node 2's
    ULONGLONG Deadline;
} GFX_KILL_CONTEXT;

static int GfxKillRetired(void* Context)
{
    GFX_KILL_CONTEXT* c = (GFX_KILL_CONTEXT*)Context;
    return bc250_fence_reached((ULONG)bc250_gfx_fence_read(c->Adev, c->Slot), c->Seq);
}

// KeQueryInterruptTime is 100 ns units. KeStallExecutionProcessor, not KeDelayExecutionThread: the kill must be
// re-issued in a tight loop and the total is bounded to 10 ms, which a stall at APC_LEVEL (GartLock) may hold.
static int GfxKillExpired(void* Context)
{
    return KeQueryInterruptTime() >= ((GFX_KILL_CONTEXT*)Context)->Deadline;
}

// The fence page is memory, not a register: GfxKillRetired reads it whatever the backend. The kill is a register
// write, and the gfx sequence's Fault says whether it reached the register (sequence.c drops every write after
// the first refusal).
static int GfxKillIssue(void* Context)
{
    GFX_KILL_CONTEXT* c = (GFX_KILL_CONTEXT*)Context;
    bc250_gfx_soft_recover_vmid(c->Adev, c->Vmid);
    return NT_SUCCESS(c->Gfx->Sequence.Fault);
}

static void GfxKillStall(void* Context)
{
    UNREFERENCED_PARAMETER(Context);
    KeStallExecutionProcessor(100);     // 100 us, like umr's retry cadence
}

static const BC250_HANG_KILL_OPS g_GfxKillOps = { GfxKillRetired, GfxKillExpired, GfxKillIssue, GfxKillStall };

// Compute TRUE is node 2: the newest sequence of the compute ring, against its own slot. The kill is the same
// broadcast SQ_CMD on the VMID, so it also ends any wave of that VMID on the gfx ring. One VMID is one page-table
// root, which is one process, and dxgkrnl puts the whole device of that process into the removed state after a
// TDR, so no other process loses work by it.
static ULONG GfxSoftRecoverRing(_Inout_ BC250_DEVICE* Device, ULONG Vmid, BOOLEAN Compute, _Out_ ULONG* Seq,
                                _Out_ ULONG* Kills, _Out_ ULONG* Micros)
{
    BC250_GFX* gfx;
    const char* ringName = Compute ? "compute" : "gfx";
    ULONG ringSeq;
    struct amdgpu_device* ringAdev;
    struct amdgpu_device* adev = NULL;
    void* previousBackend;
    BOOLEAN gartEnabled = FALSE;
    GFX_KILL_CONTEXT kill;
    NTSTATUS status, fault;
    ULONG faultOffset;
    ULONG wedgedGrbmStatus = 0;
    ULONGLONG start;
    unsigned kills = 0;
    int refused = 0;
    ULONG verdict;

    *Seq = 0;
    *Kills = 0;
    *Micros = 0;
    // The caller checked this, but the kill is a broadcast register write: never issue one on a VMID this file
    // cannot name as an application's (0 is the GART domain, 2 is SDMA paging's). Unreachable from wddm.c, whose
    // pre-kill verdict refuses first; the same verdict is returned so the record cannot read as a failed kill.
    if (!Bc250KillVmidValid(Vmid))
    {
        GuardLog("gfx: soft recovery refused: vmid %lu is not an application VMID; nothing changed", Vmid);
        return BC250_HANG_VERDICT_VMID_GUARD;
    }
    // GfxSubmitIbs's preamble. GartLock, not GfxAccessAcquire: lifecycle writers hold GartLock while they change
    // Device->Gfx, and a GfxAccess holder may not take GartLock (the rule above GfxAccessAcquire).
    ExAcquireFastMutex(&Device->GartLock);
    gfx = (BC250_GFX*)Device->Gfx;
    if (gfx == NULL || Device->GpuMem == NULL) status = STATUS_DEVICE_NOT_READY;
    else status = GartDevice(Device, &adev, &gartEnabled);
    if (NT_SUCCESS(status) && !gartEnabled) status = STATUS_INVALID_DEVICE_STATE;
    if (!NT_SUCCESS(status))
    {
        ExReleaseFastMutex(&Device->GartLock);
        GuardLog("gfx: soft recovery found no ring to kill on (0x%08lX); nothing changed", (ULONG)status);
        return BC250_HANG_VERDICT_NOT_DRAINED;
    }
    // Hold BOTH ring locks in documented order (GartLock -> GfxRingLock -> ComputeRingLock) across the kill loop:
    // if the hung job retires mid-loop, the other ring must not claim Vmid for an unrelated healthy process before
    // SQ_CMD KILL is broadcast to Vmid.
    ExAcquireFastMutex(&gfx->GfxRingLock);
    ExAcquireFastMutex(&gfx->ComputeRingLock);
    ringSeq = (ULONG)InterlockedCompareExchange(Compute ? &gfx->ComputeSeq : &gfx->SubmitSeq, 0, 0);
    ringAdev = Compute ? gfx->ComputeAdev : gfx->SubmitAdev;
    *Seq = ringSeq;
    // SubmitAdev is the adev of the last submission, which SubmitIbsLocked got from SubmitDevicePtr/GartDevice.
    // ComputeAdev is SubmitComputeIbsLocked's, by the same rule.
    if (ringSeq == 0 || ringAdev != adev)
    {
        ExReleaseFastMutex(&gfx->ComputeRingLock);
        ExReleaseFastMutex(&gfx->GfxRingLock);
        ExReleaseFastMutex(&Device->GartLock);
        GuardLog("gfx: soft recovery found no %s submission to retire (seq %lu); nothing changed", ringName, *Seq);
        return BC250_HANG_VERDICT_NOT_DRAINED;
    }

    kill.Gfx = gfx;
    kill.Adev = adev;
    kill.Seq = ringSeq;
    kill.Vmid = Vmid;
    kill.Slot = Compute ? BC250_COMPUTE_FENCE_SLOT : BC250_SUBMIT_FENCE_SLOT;
    // amdgpu's own 10 ms budget (amdgpu_ring_soft_recovery: ktime_add_us(.., 10000)).
    start = KeQueryInterruptTime();
    kill.Deadline = start + (ULONGLONG)BC250_SOFT_RECOVER_US * 10ull;
    previousBackend = adev->backend;
    adev->backend = &gfx->Sequence;
    SequenceBegin(&gfx->Sequence, Device, FALSE, NULL, 0);
    verdict = Bc250HangKillLoop(&g_GfxKillOps, &kill, &kills, &refused);
    if (!Compute && verdict == BC250_HANG_VERDICT_DRAINED)
    {
        ULONG grbmStatus = 0;
        ULONG poll;
        for (poll = 0; poll < 10u; poll++)
        {
            if (!NT_SUCCESS(MmioGfxRead(Device, BC250_REG_GC_GRBM_STATUS, &grbmStatus)))
            {
                grbmStatus = 0;
                break;
            }
            if (!Bc250Gfx3dPipeWedged(grbmStatus))
                break;
            KeStallExecutionProcessor(100);
        }
        verdict = Bc250GfxSoftRecoverPostDrainVerdict(Compute, verdict, grbmStatus);
        if (verdict == BC250_HANG_VERDICT_NOT_DRAINED)
            wedgedGrbmStatus = grbmStatus;
    }
    fault = gfx->Sequence.Fault;
    faultOffset = gfx->Sequence.FaultOffset;
    adev->backend = previousBackend;
    *Kills = kills;
    *Micros = (ULONG)((KeQueryInterruptTime() - start) / 10ull);

    // Do not reopen or signal here. ResetEngine still has to commit its WDDM queue
    // and scheduler boundary under the same lock as the private timeout latch.
    Bc250VmFlushRingReset(Compute ? &gfx->ComputeFlushState : &gfx->GfxFlushState);
    (void)VidMmBumpPteGen(Device);
    ExReleaseFastMutex(&gfx->ComputeRingLock);
    ExReleaseFastMutex(&gfx->GfxRingLock);
    ExReleaseFastMutex(&Device->GartLock);

    // A refusal says which register and why, because a refused kill and a kill the waves outlived look the same
    // in the record (verdict 2): only Kills tells them apart.
    if (refused)
        GuardLog("gfx: soft recovery kill refused: register 0x%05lX (0x%08lX) after %lu kill(s) of VMID %lu",
                 faultOffset, (ULONG)fault, *Kills, Vmid);
    if (wedgedGrbmStatus != 0)
        GuardLog("gfx: soft recovery gfx seq %lu retired after %lu kill(s) of VMID %lu, but 3D pipe stayed wedged (GRBM_STATUS 0x%08lX); escalating",
                 *Seq, *Kills, Vmid, wedgedGrbmStatus);
    if (verdict != BC250_HANG_VERDICT_NOT_DRAINED)
        GuardLog("gfx: soft recovery %s: seq %lu retired after %lu kill(s) of VMID %lu in %lu us; awaiting commit",
                 ringName, *Seq, *Kills, Vmid, *Micros);
    else
        GuardLog("gfx: soft recovery %s seq %lu did not drain: %lu kill(s) of VMID %lu in %lu us; ring stays closed",
                 ringName, *Seq, *Kills, Vmid, *Micros);
    return verdict;
}

ULONG GfxSoftRecover(_Inout_ BC250_DEVICE* Device, ULONG Vmid, _Out_ ULONG* Seq, _Out_ ULONG* Kills,
                     _Out_ ULONG* Micros)
{
    return GfxSoftRecoverRing(Device, Vmid, FALSE, Seq, Kills, Micros);
}

ULONG GfxComputeSoftRecover(_Inout_ BC250_DEVICE* Device, ULONG Vmid, _Out_ ULONG* Seq, _Out_ ULONG* Kills,
                            _Out_ ULONG* Micros)
{
    return GfxSoftRecoverRing(Device, Vmid, TRUE, Seq, Kills, Micros);
}
// Stage 2 of the hang recovery (docs/design/queue-reset.md section 5). The shim's steps (bc250_gfx_reset_kcq and
// bc250_gfx_reset_kgq) run as GfxSoftRecoverRing's kill runs: under GartLock, with the gfx sequence as the backend,
// so that every register the shim touches is checked against the Gfx table and a refusal stops the sequence. Then,
// outside GartLock, the wave proof (GfxCaptureWaves takes GartLock itself), and last the VMID under VmidLock.
//
// What a success leaves: the queue is mapped again on a clean ring, its fence slot holds the ring's newest sequence
// (no end-of-pipe will write the old ones), and the hung VMID holds no root. The gates stay closed: wddm.c's commit
// opens them under the WDDM lock, as after a stage-1 drain.
C_ASSERT(BC250_QRESET_STEP_UNMAP == 2 && BC250_QRESET_STEP_VMID_RESET == 4 && BC250_QRESET_STEP_MAP == 6);
C_ASSERT(BC250_QRESET_STEP_DONE == 8 && BC250_QRESET_STEP_WAVES > BC250_QRESET_STEP_DONE);
C_ASSERT(BC250_QRESET_STEP_KIQ_DEAD == 11 && BC250_QRESET_STEP_KIQ_DEAD > BC250_QRESET_STEP_SEQUENCE &&
         BC250_QRESET_STEP_KIQ_DEAD < BC250_SDMA_QRESET_STEP_BASE);

ULONG GfxQueueReset(_Inout_ BC250_DEVICE* Device, ULONG Vmid, BOOLEAN Compute, _Out_ ULONG* Step,
                    _Out_ ULONG* Micros)
{
    const char* ringName = Compute ? "compute" : "gfx";
    BC250_GFX* gfx;
    struct amdgpu_device* adev = NULL;
    struct amdgpu_device* ringAdev;
    struct amdgpu_ring* ring;
    struct bc250_qreset_result res;
    BC250_WAVE_SNAPSHOT* snapshot;
    BOOLEAN gartEnabled = FALSE, vmidPinned = FALSE;
    void* previousBackend;
    NTSTATUS status, fault;
    ULONG faultOffset, ringSeq, slot, proof, kiqRptr = 0, kiqWptr = 0;
    ULONGLONG start;
    KIRQL irql;
    int r;

    *Step = BC250_QRESET_STEP_NONE;
    *Micros = 0;
    RtlZeroMemory(&res, sizeof(res));
    if (!Bc250KillVmidValid(Vmid) || KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        *Step = BC250_QRESET_STEP_ARGS;
        GuardLog("gfx: queue reset %s refused: vmid %lu, IRQL %u; nothing changed", ringName, Vmid,
                 (ULONG)KeGetCurrentIrql());
        return BC250_HANG_VERDICT_QUEUE_RESET_FAILED;
    }
    // Allocated before anything changes: without it the proof of step 7 cannot run, and a reset whose proof
    // cannot run is not reported.
    snapshot = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*snapshot), BC250_GFX_TAG);
    if (snapshot == NULL)
    {
        *Step = BC250_QRESET_STEP_WAVES;
        GuardLog("gfx: queue reset %s refused: no memory for the wave proof; nothing changed", ringName);
        return BC250_HANG_VERDICT_QUEUE_RESET_FAILED;
    }

    ExAcquireFastMutex(&Device->GartLock);
    gfx = (BC250_GFX*)Device->Gfx;
    if (gfx == NULL || Device->GpuMem == NULL) status = STATUS_DEVICE_NOT_READY;
    else status = GartDevice(Device, &adev, &gartEnabled);
    if (NT_SUCCESS(status) && !gartEnabled) status = STATUS_INVALID_DEVICE_STATE;
    ringSeq = 0;
    ringAdev = NULL;
    if (NT_SUCCESS(status))
    {
        // Hold BOTH ring locks (GartLock -> GfxRingLock -> ComputeRingLock) across hardware reset and fence advance
        // so the other ring cannot submit to or reclaim Vmid during CP_VMID_RESET / HQD unmap.
        ExAcquireFastMutex(&gfx->GfxRingLock);
        ExAcquireFastMutex(&gfx->ComputeRingLock);
        ringSeq = (ULONG)InterlockedCompareExchange(Compute ? &gfx->ComputeSeq : &gfx->SubmitSeq, 0, 0);
        ringAdev = Compute ? gfx->ComputeAdev : gfx->SubmitAdev;
        if (ringSeq == 0 || ringAdev != adev)
        {
            ExReleaseFastMutex(&gfx->ComputeRingLock);
            ExReleaseFastMutex(&gfx->GfxRingLock);
            status = STATUS_INVALID_DEVICE_STATE;
        }
    }
    if (!NT_SUCCESS(status))
    {
        ExReleaseFastMutex(&Device->GartLock);
        ExFreePoolWithTag(snapshot, BC250_GFX_TAG);
        *Step = BC250_QRESET_STEP_ARGS;
        GuardLog("gfx: queue reset %s found no ring (0x%08lX, seq %lu); nothing changed", ringName, (ULONG)status,
                 ringSeq);
        return BC250_HANG_VERDICT_QUEUE_RESET_FAILED;
    }
    ring = Compute ? &adev->gfx.compute_ring[BC250_COMPUTE_RING_INDEX] : &adev->gfx.gfx_ring[0];
    slot = Compute ? BC250_COMPUTE_FENCE_SLOT : BC250_SUBMIT_FENCE_SLOT;

    start = KeQueryInterruptTime();
    previousBackend = adev->backend;
    adev->backend = &gfx->Sequence;
    SequenceBegin(&gfx->Sequence, Device, FALSE, NULL, 0);
    r = Compute ? bc250_gfx_reset_kcq(ring, &res) : bc250_gfx_reset_kgq(ring, Vmid, &res);
    fault = gfx->Sequence.Fault;
    faultOffset = gfx->Sequence.FaultOffset;
    if (adev->gfx.kiq[0].ring.rptr_cpu_addr != NULL) kiqRptr = *adev->gfx.kiq[0].ring.rptr_cpu_addr;
    kiqWptr = (ULONG)adev->gfx.kiq[0].ring.wptr;
    // Step 9's first half: the ring restarts empty, so its fence slot takes the newest sequence it held. Only after
    // a proven reset: a failed one leaves the slot as the hardware wrote it, which is what S1 reads next.
    // Pin Vmid under VmidLock BEFORE advancing the fence slot so the other ring cannot reclaim Vmid for a different
    // process while GfxCaptureWaves (step 7) runs outside GartLock.
    if (r == 0 && NT_SUCCESS(fault))
    {
        KeAcquireSpinLock(&gfx->VmidLock, &irql);
        Bc250VmidBeginSubmit(&gfx->Vmid, Vmid);
        KeReleaseSpinLock(&gfx->VmidLock, irql);
        vmidPinned = TRUE;
        (void)bc250_gfx_fence_write(adev, slot, ringSeq);
    }
    adev->backend = previousBackend;
    // Section 7: a KIQ that did not answer is not trusted by the next stop either.
    if (r != 0 && Bc250QueueResetKiqStep(res.step)) Device->GpuStopUnconfirmed = TRUE;
    Bc250VmFlushRingReset(Compute ? &gfx->ComputeFlushState : &gfx->GfxFlushState);
    (void)VidMmBumpPteGen(Device);
    ExReleaseFastMutex(&gfx->ComputeRingLock);
    ExReleaseFastMutex(&gfx->GfxRingLock);
    ExReleaseFastMutex(&Device->GartLock);
    *Micros = (ULONG)((KeQueryInterruptTime() - start) / 10ull);

    GuardLog("gfx: queue reset %s witnesses: hqd active 0x%lX rptr 0x%lX wptr 0x%lX, poll %lu us", ringName,
             res.hqd_active_before, res.rptr_before, res.wptr_before, res.hqd_poll_us);
    if (Compute)
    {
        // The full HQD before the unmap and after the poll (bc250_gfx.h, struct bc250_hqd_witness), and what the
        // fallback of queue-reset.md 5.3 did. The ring's own base is logged next to PQ_BASE, so a select of
        // another HQD shows at once.
        const struct bc250_hqd_witness* w[2] = { &res.before, &res.after };
        ULONG i;
        GuardLog("gfx: queue reset compute ring base 0x%llX (PQ_BASE wants 0x%llX)", (ULONGLONG)ring->gpu_addr,
                 (ULONGLONG)(ring->gpu_addr >> 8));
        for (i = 0; i < 2; i++)
        {
            GuardLog("gfx: queue reset compute hqd %s: active 0x%lX vmid 0x%lX persist 0x%lX base 0x%lX:%08lX "
                     "ctl 0x%lX", i == 0 ? "before" : "after", w[i]->active, w[i]->vmid, w[i]->persistent_state,
                     w[i]->pq_base_hi, w[i]->pq_base, w[i]->pq_control);
            GuardLog("gfx: queue reset compute hqd %s: rptr 0x%lX wptr 0x%lX:%08lX db 0x%lX",
                     i == 0 ? "before" : "after", w[i]->pq_rptr, w[i]->pq_wptr_hi, w[i]->pq_wptr_lo,
                     w[i]->doorbell_control);
            GuardLog("gfx: queue reset compute hqd %s: ib 0x%lX:%08lX rptr 0x%lX ctl 0x%lX dequeue req 0x%lX "
                     "status 0x%lX", i == 0 ? "before" : "after", w[i]->ib_base_hi, w[i]->ib_base, w[i]->ib_rptr,
                     w[i]->ib_control, w[i]->dequeue_request, w[i]->dequeue_status);
        }
        GuardLog("gfx: queue reset compute fallback %lu (0 not run, 1 idle, 2 still active), poll %lu us",
                 res.fallback, res.fallback_poll_us);
    }
    else
    {
        GuardLog("gfx: queue reset gfx after: hqd active 0x%lX vmid_reset 0x%lX->0x%lX, kiq rptr 0x%lX wptr 0x%lX",
                 res.hqd_active_after, res.vmid_reset_before, res.vmid_reset_after, kiqRptr, kiqWptr);
        GuardLog("gfx: queue reset gfx fallback %lu (0 not run, 1 idle, 2 still active), poll %lu us",
                 res.fallback, res.fallback_poll_us);
        if (res.soft_reset != BC250_QRESET_SRESET_NONE)
        {
            GuardLog("gfx: queue reset gfx soft_reset %lu (1 skipped, 2 idle, 3 active, 4 kiq_dead) mask 0x%lX poll %lu us",
                     res.soft_reset, res.soft_reset_mask, res.soft_reset_poll_us);
            GuardLog("gfx: queue reset gfx sreset before: GRBM 0x%08lX/%08lX CP 0x%08lX CPC 0x%08lX ME 0x%08lX VMID 0x%lX HQD 0x%lX/%lX/%lX",
                     res.sreset_before.grbm_status, res.sreset_before.grbm_status2, res.sreset_before.cp_stat,
                     res.sreset_before.cp_cpc_status, res.sreset_before.cp_me_cntl, res.sreset_before.cp_vmid_reset,
                     res.sreset_before.hqd_active, res.sreset_before.hqd_dequeue_request, res.sreset_before.hqd_status0);
            if (res.soft_reset != BC250_QRESET_SRESET_SKIPPED)
            {
                GuardLog("gfx: queue reset gfx sreset after:  GRBM 0x%08lX/%08lX CP 0x%08lX CPC 0x%08lX ME 0x%08lX VMID 0x%lX HQD 0x%lX/%lX/%lX",
                         res.sreset_after.grbm_status, res.sreset_after.grbm_status2, res.sreset_after.cp_stat,
                         res.sreset_after.cp_cpc_status, res.sreset_after.cp_me_cntl, res.sreset_after.cp_vmid_reset,
                         res.sreset_after.hqd_active, res.sreset_after.hqd_dequeue_request, res.sreset_after.hqd_status0);
            }
        }
    }
    if (!NT_SUCCESS(fault))
    {
        ExFreePoolWithTag(snapshot, BC250_GFX_TAG);
        *Step = BC250_QRESET_STEP_SEQUENCE;
        GuardLog("gfx: queue reset %s stopped: register 0x%05lX refused (0x%08lX) at step %lu; node stays closed",
                 ringName, faultOffset, (ULONG)fault, res.step);
        return BC250_HANG_VERDICT_QUEUE_RESET_FAILED;
    }
    if (r != 0)
    {
        ExFreePoolWithTag(snapshot, BC250_GFX_TAG);
        *Step = res.step;
        GuardLog("gfx: queue reset %s failed at step %lu (%d) after %lu us; node stays closed", ringName, res.step,
                 r, *Micros);
        return BC250_HANG_VERDICT_QUEUE_RESET_FAILED;
    }

    // Step 7: no wave of the hung VMID is left on the hardware.
    RtlZeroMemory(&snapshot->Header, sizeof(snapshot->Header));
    snapshot->Header.Kind = BC250_WAVE_KIND_LIVE;
    snapshot->Header.Seq = ringSeq;
    snapshot->Header.Vmid = Vmid;
    status = GfxCaptureWaves(Device, snapshot);
    proof = Bc250QueueResetWaveProof(&snapshot->Header, snapshot->Waves, NT_SUCCESS(status), Vmid);
    GuardLog("gfx: queue reset %s wave proof: capture 0x%08lX flags 0x%lX count %lu, verdict %lu", ringName,
             (ULONG)status, (ULONG)snapshot->Header.Flags, (ULONG)snapshot->Header.WaveCount, proof);
    ExFreePoolWithTag(snapshot, BC250_GFX_TAG);
    if (proof != 0)
    {
        if (vmidPinned)
        {
            BC250_GFX* accessGfx = GfxAccessAcquire(Device);
            if (accessGfx != NULL)
            {
                KeAcquireSpinLock(&accessGfx->VmidLock, &irql);
                Bc250VmidEndSubmit(&accessGfx->Vmid, Vmid);
                KeReleaseSpinLock(&accessGfx->VmidLock, irql);
                GfxAccessRelease(Device);
            }
        }
        *Step = proof;
        GuardLog("gfx: queue reset %s not proven: a wave of VMID %lu, or no complete capture; node stays closed",
                 ringName, Vmid);
        return BC250_HANG_VERDICT_QUEUE_RESET_FAILED;
    }

    // Step 8: release the VMID pin and forget this ring's tenancy (preserving Root[Vmid] if the other ring still
    // holds a live job or pending submit on Vmid, while bumping ClaimGen to force a fresh VM flush on next use).
    {
        BC250_GFX* accessGfx = GfxAccessAcquire(Device);
        if (accessGfx != NULL)
        {
            struct amdgpu_device* fenceAdev =
                (struct amdgpu_device*)InterlockedCompareExchangePointer((PVOID*)&accessGfx->SubmitDevicePtr, NULL, NULL);
            ULONG obsGfx = 0, obsCompute = 0;
            if (fenceAdev == NULL) fenceAdev = Compute ? accessGfx->ComputeAdev : accessGfx->SubmitAdev;
            if (fenceAdev != NULL)
            {
                obsGfx = (ULONG)bc250_gfx_fence_read(fenceAdev, BC250_SUBMIT_FENCE_SLOT);
                obsCompute = (ULONG)bc250_gfx_fence_read(fenceAdev, BC250_COMPUTE_FENCE_SLOT);
            }
            KeAcquireSpinLock(&accessGfx->VmidLock, &irql);
            if (vmidPinned) Bc250VmidEndSubmit(&accessGfx->Vmid, Vmid);
            (void)Bc250VmidForgetRing(&accessGfx->Vmid, &accessGfx->VmidHistory, Vmid, Compute ? 1 : 0,
                                      obsGfx, obsCompute);
            KeReleaseSpinLock(&accessGfx->VmidLock, irql);
            GfxAccessRelease(Device);
        }
    }

    *Step = BC250_QRESET_STEP_DONE;
    GuardLog("gfx: queue reset %s: seq %lu ended in %lu us, VMID %lu released; awaiting commit", ringName, ringSeq,
             *Micros, Vmid);
    return BC250_HANG_VERDICT_QUEUE_RESET;
}

// The node-1 half of the queue reset (queue-reset.md section 13), for DxgkDdiResetFromTimeout. Until tester.38 a
// paging job that did not retire ended every adapter reset with a refusal and the system with 0x116 (BD-188).
//
// The sequence is amdgpu's sdma_v5_0_reset_queue through the shim (bc250_sdma_reset_retained_instance): stop the
// instance, pulse its GRBM soft reset, check that it is halted and frozen, clear the ring and its write-back slots,
// and restart it with sdma_v5_0_gfx_resume_instance. Deviations from Linux, each with its reason:
//   - amdgpu declares the SDMA queue reset for 5.0.0, 5.0.2 and 5.0.5 only. This part is 5.0.1. The capability comes
//     from queue_reset_caps.h, where M943 (the same sequence on SDMA0 of unit A) is the evidence.
//   - amdgpu then runs its ring test (amdgpu_ring_test_helper) and lets the scheduler re-submit the jobs it did not
//     cancel. This driver runs the same ring test, but re-submits nothing: the adapter-reset contract of WDDM
//     ("the last completed fence on all nodes advances to the last submitted fence") makes the paging fence slot
//     take PagingSubmitSeq instead, and VidMm purges what the lost jobs were to move.
//   - amdgpu uses its scheduler's lock. Here node 1 is closed (GfxPagingSubmitClose) before this runs, GartLock holds
//     every other register sequence off, and Sdma0RingLock is taken around the ring-test push, as for every direct
//     writer of the live SDMA0 ring.
// SDMA1 is not touched: it carries no WDDM node.
ULONG GfxPagingQueueReset(_Inout_ BC250_DEVICE* Device, _Out_ ULONG* Step, _Out_ ULONG* Micros)
{
    BC250_GFX* gfx;
    struct amdgpu_device* adev = NULL;
    struct bc250_sdma_reset_receipt receipt;
    BOOLEAN gartEnabled = FALSE;
    void* previousBackend;
    NTSTATUS status, fault;
    ULONG faultOffset, pagingSeq = 0;
    ULONGLONG start;
    int r, ringTest = 0;

    *Step = BC250_SDMA_QRESET_STEP_ARGS;
    *Micros = 0;
    RtlZeroMemory(&receipt, sizeof(receipt));
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        GuardLog("gfx: paging queue reset refused at IRQL %u; nothing changed", (ULONG)KeGetCurrentIrql());
        return BC250_HANG_VERDICT_QUEUE_RESET_FAILED;
    }

    ExAcquireFastMutex(&Device->GartLock);
    gfx = (BC250_GFX*)Device->Gfx;
    if (gfx == NULL || Device->GpuMem == NULL) status = STATUS_DEVICE_NOT_READY;
    else status = GartDevice(Device, &adev, &gartEnabled);
    if (NT_SUCCESS(status) && !gartEnabled) status = STATUS_INVALID_DEVICE_STATE;
    // The paging ring is a pointer into this adev (gfx->PagingRing's comment). Another adev, or none, means that
    // node 1 never ran on this device start, and there is nothing to reset.
    if (NT_SUCCESS(status) && (!gfx->PagingReady || gfx->PagingDevicePtr != adev ||
                               gfx->PagingRing != &adev->sdma.instance[0].ring))
        status = STATUS_INVALID_DEVICE_STATE;
    if (!NT_SUCCESS(status))
    {
        ExReleaseFastMutex(&Device->GartLock);
        GuardLog("gfx: paging queue reset found no paging ring (0x%08lX); nothing changed", (ULONG)status);
        return BC250_HANG_VERDICT_QUEUE_RESET_FAILED;
    }
    pagingSeq = gfx->PagingSubmitSeq;

    start = KeQueryInterruptTime();
    previousBackend = adev->backend;
    adev->backend = &gfx->Sequence;
    SequenceBegin(&gfx->Sequence, Device, FALSE, NULL, 0);
    r = bc250_sdma_reset_retained_instance(adev, 0, &receipt);
    // amdgpu_ring_test_helper of sdma_v5_0_gfx_resume_instance: one fence write through the restored ring. StageSdma
    // runs the same test at bring-up; it is the only proof that the engine executes again (facts M59: a restore
    // with rc 0 left both engines dead in E15). Not after a refused register: a faulted sequence executes nothing.
    if (r == 0 && NT_SUCCESS(gfx->Sequence.Fault))
    {
        volatile u32* slotCpu = NULL;
        KIRQL irql;

        KeAcquireSpinLock(&gfx->Sdma0RingLock, &irql);
        ringTest = bc250_sdma_ring_test_submit(gfx->PagingRing, &slotCpu);
        KeReleaseSpinLock(&gfx->Sdma0RingLock, irql);
        if (ringTest == 0) ringTest = bc250_sdma_ring_test_wait(adev, slotCpu);
    }
    fault = gfx->Sequence.Fault;
    faultOffset = gfx->Sequence.FaultOffset;
    // The WDDM adapter-reset contract: the paging fence slot takes the newest sequence written to the ring, so
    // GfxRingsRetired reads node 1 as retired and GfxPagingReopenAfterReset can open it again. Only after a proven
    // reset: a failed one leaves the slot as the engine wrote it, which is what the S1 witnesses read next.
    if (r == 0 && ringTest == 0 && NT_SUCCESS(fault))
        (void)bc250_sdma_fence_write(adev, BC250_PAGING_FENCE_SLOT, (u64)pagingSeq);
    adev->backend = previousBackend;

    if (!NT_SUCCESS(fault)) *Step = BC250_SDMA_QRESET_STEP_SEQUENCE;
    else if (r != 0) *Step = BC250_SDMA_QRESET_STEP_BASE + receipt.stage;
    else if (ringTest != 0) *Step = BC250_SDMA_QRESET_STEP_RING_TEST;
    else *Step = BC250_SDMA_QRESET_STEP_DONE;
    // Section 7: an engine that the reset touched and did not prove is not trusted by the next stop either.
    if (Bc250SdmaQueueResetUnconfirmed(*Step)) Device->GpuStopUnconfirmed = TRUE;
    (void)VidMmBumpPteGen(Device);
    ExReleaseFastMutex(&Device->GartLock);
    *Micros = (ULONG)((KeQueryInterruptTime() - start) / 10ull);

    GuardLog("gfx: paging queue reset: stage %lu stop %d rc %d ring test %d, %lu us", receipt.stage,
             receipt.stop_result, r, ringTest, *Micros);
    GuardLog("gfx: paging queue reset: old wptr 0x%llX, rptr 0x%llX wptr 0x%llX", (ULONGLONG)receipt.previous_wptr,
             (ULONGLONG)receipt.rptr, (ULONGLONG)receipt.wptr);
    if (!NT_SUCCESS(fault))
    {
        GuardLog("gfx: paging queue reset stopped: register 0x%05lX refused (0x%08lX) at stage %lu; node 1 stays "
                 "closed", faultOffset, (ULONG)fault, receipt.stage);
        return BC250_HANG_VERDICT_QUEUE_RESET_FAILED;
    }
    if (*Step != BC250_SDMA_QRESET_STEP_DONE)
    {
        GuardLog("gfx: paging queue reset failed at step 0x%lX; node 1 stays closed", *Step);
        return BC250_HANG_VERDICT_QUEUE_RESET_FAILED;
    }
    GuardLog("gfx: paging queue reset: SDMA0 restarted, paging seq %lu retired by the reset; awaiting commit",
             pagingSeq);
    return BC250_HANG_VERDICT_QUEUE_RESET;
}

// Wave observation never uses the live submission sequence: a refused debug read
// must not poison later GPU work. The only writes select registers, not wave state.
// A counted reader gate protects the watchdog's lockless samples against bank
// changes. Samplers never wait. The capture takes the writer only after readers
// drain, and releases it only after both selector restoration attempts.
static void GfxWaveSamplingReset(BC250_DEVICE* Device)
{
    // Only a new device start, after prior consumers have drained, may clear a
    // failed-restore quarantine. A later diagnostic request cannot clear it.
    InterlockedExchange(&Device->WaveRegisterAccess, 0);
}

BOOLEAN GfxWaveSampleBegin(BC250_DEVICE* Device)
{
    LONG readers = InterlockedCompareExchange(&Device->WaveRegisterAccess, 0, 0);
    for (;;) {
        LONG observed;
        if (readers < 0 || readers == MAXLONG) return FALSE;
        observed = InterlockedCompareExchange(&Device->WaveRegisterAccess, readers + 1, readers);
        if (observed == readers) return TRUE;
        readers = observed;
    }
}

void GfxWaveSampleEnd(BC250_DEVICE* Device)
{
    LONG remaining = InterlockedDecrement(&Device->WaveRegisterAccess);
    NT_ASSERT(remaining >= 0);
    UNREFERENCED_PARAMETER(remaining);
}

BOOLEAN GfxWaveCaptureActive(const BC250_DEVICE* Device)
{
    return InterlockedCompareExchange((volatile LONG*)&Device->WaveRegisterAccess, 0, 0) < 0;
}

typedef struct GFX_WAVE_CONTEXT {
    BC250_SEQUENCE Sequence;
    ULONGLONG Deadline;
} GFX_WAVE_CONTEXT;

static NTSTATUS GfxWaveWrite(const BC250_DEVICE* Device, ULONG Offset, ULONG Value)
{
    if (Offset != BC250_REG_GC_GRBM_GFX_INDEX && Offset != BC250_REG_GC_SQ_IND_INDEX)
        return STATUS_ACCESS_DENIED;
    return MmioGfxWrite(Device, Offset, Value);
}

static unsigned int GfxWaveStop(void* Context)
{
    GFX_WAVE_CONTEXT* c = (GFX_WAVE_CONTEXT*)Context;
    if (!NT_SUCCESS(c->Sequence.Fault)) return BC250_WAVE_READ_ERROR;
    if (KeQueryInterruptTime() >= c->Deadline) return BC250_WAVE_BUDGET_EXPIRED;
    return 0;
}

// GRBM_GFX_INDEX is write-only for readback on this part: it reads 0 before the driver, after amdgpu's init
// (docs/archive/prior-art-vs-hardware.md) and after our own broadcast write (BD-180 A6/A8, tester.36 A7 and 3DMark
// dumps: "requested 0xE0000000 read 1 value 0x00000000"). amdgpu never reads it back. A readback check of that
// register therefore fails on every capture and quarantined sampling for the rest of the device start. Only a
// failed write proves a lost restore of it; SQ_IND_INDEX reads back and keeps its check.
static NTSTATUS GfxWaveRestore(BC250_DEVICE* Device, ULONG Offset, ULONG Value)
{
    ULONG readback = 0;
    BOOLEAN read = FALSE;
    NTSTATUS status = GfxWaveWrite(Device, Offset, Value);
    if (NT_SUCCESS(status) && Offset == BC250_REG_GC_GRBM_GFX_INDEX) {
        GuardLog("waves: restore reg 0x%05lX wrote 0x%08lX (write-only readback) status 0x%08lX",
                 Offset, Value, (ULONG)status);
        return status;
    }
    if (NT_SUCCESS(status)) {
        status = MmioGfxRead(Device, Offset, &readback);
        read = NT_SUCCESS(status);
    }
    if (NT_SUCCESS(status) && readback != Value) status = STATUS_DEVICE_DATA_ERROR;
    GuardLog("waves: restore reg 0x%05lX requested 0x%08lX read %u value 0x%08lX status 0x%08lX",
             Offset, Value, (ULONG)read, readback, (ULONG)status);
    return status;
}

NTSTATUS GfxCaptureWaves(BC250_DEVICE* Device, BC250_WAVE_SNAPSHOT* Snapshot)
{
    GFX_WAVE_CONTEXT context = {0};
    BC250_GFX* gfx;
    struct amdgpu_device* adev = NULL;
    void* backend;
    BOOLEAN enabled = FALSE;
    ULONG savedIndex = 0;
    BOOLEAN indexSaved = FALSE, captureOwned = FALSE, broadcastRestored = TRUE;
    NTSTATUS status = STATUS_DEVICE_NOT_READY, cleanup;
    BC250_WAVE_HEADER* h;

    if (Snapshot == NULL) return STATUS_INVALID_PARAMETER;
    h = &Snapshot->Header;
    h->AbiVersion = BC250_WAVE_ABI_VERSION;
    h->DriverVersion = BC250_KMD_VERSION;
    h->Bytes = sizeof(*h);
    h->Flags = BC250_WAVE_READ_ERROR;
    h->StartTime100ns = KeQueryInterruptTime();
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        h->EndTime100ns = h->StartTime100ns;
        h->Result = STATUS_INVALID_DEVICE_STATE;
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (Device == NULL || !Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile)) {
        h->EndTime100ns = h->StartTime100ns;
        h->Result = STATUS_NOT_SUPPORTED;
        return STATUS_NOT_SUPPORTED;
    }
    // Lifecycle takes these in this order, exclusively for GFX teardown. GartLock
    // also excludes the SQ_CMD kill, the other shim sequences and selector users.
    // Do not acquire GfxAccess here: its holder may never wait for GartLock.
    KeEnterCriticalRegion();
    ExAcquirePushLockShared(&Device->GfxPagingLock);
    ExAcquireFastMutex(&Device->GartLock);
    gfx = (BC250_GFX*)Device->Gfx;
    if (!AdapterOwnerIs(Device->PhysicalDeviceObject) || !Device->Started ||
        gfx == NULL || Device->GpuMem == NULL ||
        InterlockedCompareExchange(&Device->RetainedPowerPhase, 0, 0) != 0)
        goto Unlock;
    status = GartDevice(Device, &adev, &enabled);
    if (!NT_SUCCESS(status)) goto Unlock;
    if (!enabled || !gfx->SetUp || gfx->PowerSuspended || gfx->Failed ||
        gfx->StagesDone < BC250_GFX_STAGE_INTERRUPTS) {
        status = STATUS_DEVICE_NOT_READY; goto Unlock;
    }

    context.Sequence.Name = "waves";
    context.Sequence.Read = MmioGfxRead;
    context.Sequence.Write = GfxWaveWrite;
    SequenceBegin(&context.Sequence, Device, FALSE, NULL, 0);
    // The deadline includes sampler drain and the register loop, not mutex
    // admission or registry I/O. Readers never acquire GartLock while admitted.
    context.Deadline = KeQueryInterruptTime() + 250ull * 10000ull;
    while (InterlockedCompareExchange(&Device->WaveRegisterAccess, -1, 0) != 0) {
        // GartLock excludes another capture here: a negative state belongs to
        // a prior failed restore, and remains quarantined until a new start.
        if (GfxWaveCaptureActive(Device)) {
            status = STATUS_DEVICE_DATA_ERROR;
            GuardLog("waves: refused after failed bank restore; device restart required");
            goto Unlock;
        }
        if (KeQueryInterruptTime() >= context.Deadline) {
            h->Flags = BC250_WAVE_BUDGET_EXPIRED;
            status = STATUS_IO_TIMEOUT;
            goto Unlock;
        }
        KeStallExecutionProcessor(1);
    }
    captureOwned = TRUE;
    backend = adev->backend;
    adev->backend = &context.Sequence;
    status = MmioGfxRead(Device, BC250_REG_GC_SQ_IND_INDEX, &savedIndex);
    if (NT_SUCCESS(status) && savedIndex == MAXULONG) status = STATUS_DEVICE_DATA_ERROR;
    if (NT_SUCCESS(status)) {
        indexSaved = TRUE;
        status = bc250_gfx_read_waves(adev, Snapshot, GfxWaveStop, &context) == 0
                     ? STATUS_SUCCESS : STATUS_DEVICE_DATA_ERROR;
        if (!NT_SUCCESS(context.Sequence.Fault)) status = context.Sequence.Fault;
        else if (h->Flags & BC250_WAVE_BUDGET_EXPIRED) status = STATUS_IO_TIMEOUT;
        h->FaultOffset = context.Sequence.FaultOffset;
    }
    // Sequence writes stop after a fault. Cleanup therefore uses the same checked
    // MMIO backend directly. Restore the bank before the indirect selector:
    // the saved selector was read at entry, when the driver owned broadcast.
    cleanup = GfxWaveRestore(Device, BC250_REG_GC_GRBM_GFX_INDEX, bc250_gfx_wave_broadcast_value());
    if (!NT_SUCCESS(cleanup)) {
        broadcastRestored = FALSE;
        h->Flags |= BC250_WAVE_READ_ERROR;
        if (NT_SUCCESS(status)) { status = cleanup; h->FaultOffset = BC250_REG_GC_GRBM_GFX_INDEX; }
    }
    if (indexSaved) {
        cleanup = GfxWaveRestore(Device, BC250_REG_GC_SQ_IND_INDEX, savedIndex);
        if (!NT_SUCCESS(cleanup)) {
            h->Flags |= BC250_WAVE_READ_ERROR;
            if (NT_SUCCESS(status)) { status = cleanup; h->FaultOffset = BC250_REG_GC_SQ_IND_INDEX; }
        }
    }
    adev->backend = backend;
Unlock:
    if (captureOwned) {
        if (broadcastRestored) InterlockedExchange(&Device->WaveRegisterAccess, 0);
        else GuardLog("waves: bank restore failed; sampler admission retained until device restart");
    }
    ExReleaseFastMutex(&Device->GartLock);
    ExReleasePushLockShared(&Device->GfxPagingLock);
    KeLeaveCriticalRegion();
    if (!NT_SUCCESS(status)) {
        h->Flags &= ~BC250_WAVE_COMPLETE;
        if (!(h->Flags & (BC250_WAVE_TRUNCATED | BC250_WAVE_BUDGET_EXPIRED)))
            h->Flags |= BC250_WAVE_READ_ERROR;
    }
    h->Result = status;
    h->Bytes = (ULONG)(sizeof(*h) + h->WaveCount * sizeof(Snapshot->Waves[0]));
    h->EndTime100ns = KeQueryInterruptTime();
    return status;
}

void GfxRecordWavesBeforeKill(BC250_DEVICE* Device, ULONG Seq, ULONG Fence, ULONG Vmid)
{
    BC250_WAVE_SNAPSHOT* snapshot;
    BC250_WAVE_HEADER failure = {0};
    ULONGLONG now;
    NTSTATUS status;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    snapshot = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*snapshot), BC250_GFX_TAG);
    if (snapshot != NULL) {
        snapshot->Header.Kind = BC250_WAVE_KIND_PRE_KILL;
        snapshot->Header.Seq = Seq;
        snapshot->Header.Fence = Fence;
        snapshot->Header.Vmid = Vmid;
        (void)GfxCaptureWaves(Device, snapshot);
        status = GuardRecordWaveSnapshot(&snapshot->Header);
        GuardLog("waves: pre-kill seq %lu vmid %lu count %u flags 0x%X read 0x%08X persisted 0x%08X",
                 Seq, Vmid, snapshot->Header.WaveCount, snapshot->Header.Flags,
                 snapshot->Header.Result, status);
        ExFreePoolWithTag(snapshot, BC250_GFX_TAG);
        return;
    }
    // A fresh error record replaces the last successful dump on allocation failure.
    failure.AbiVersion = BC250_WAVE_ABI_VERSION;
    failure.Bytes = sizeof(failure);
    failure.DriverVersion = BC250_KMD_VERSION;
    failure.Kind = BC250_WAVE_KIND_PRE_KILL;
    failure.Result = STATUS_INSUFFICIENT_RESOURCES;
    failure.Flags = BC250_WAVE_READ_ERROR;
    failure.Seq = Seq; failure.Fence = Fence; failure.Vmid = Vmid;
    now = KeQueryInterruptTime();
    failure.StartTime100ns = failure.EndTime100ns = now;
    status = GuardRecordWaveSnapshot(&failure);
    GuardLog("waves: allocation failed for pre-kill seq %lu; error persisted 0x%08X", Seq, status);
}

static BOOLEAN GfxFenceArrivedAccess(_Inout_ BC250_DEVICE* Device, ULONG Seq)
{
    BC250_GFX* gfx = (BC250_GFX*)Device->Gfx;

    // One read of a GTT page the CP writes. The outer lifetime reference protects
    // the device and fence page against concurrent FINI or Stop. SubmitAdev is only ever non-NULL between a submission and the teardown that frees
    // the page, and pnp.c drains ih.c's DPCs before that teardown runs (see the field's comment).
    if (gfx == NULL || gfx->SubmitAdev == NULL || Seq == 0) return FALSE;
    {
        ULONG observed = (ULONG)bc250_gfx_fence_read(gfx->SubmitAdev, BC250_SUBMIT_FENCE_SLOT);
        LONG pending = InterlockedCompareExchange(&gfx->SubmitInFlight, 0, 0);
        if (!bc250_fence_reached(observed, Seq)) return FALSE;
        // Store the outstanding sequence, not a boolean. An old DPC may not
        // clear a newer producer's marker after observing an earlier fence.
        if (pending && bc250_fence_reached(observed, (ULONG)pending) &&
            InterlockedCompareExchange(&gfx->SubmitInFlight, 0, pending) == pending)
        {
            // The ring went idle: the end of the DPM governor's busy share (dpm.h), unless the compute ring is still
            // busy. Both CASes are full barriers and each side reads the other after its own, so when the two rings
            // go idle together at least one of them ends the share; a second end finds BusySince 0 and adds nothing.
            if (InterlockedCompareExchange(&gfx->ComputeInFlight, 0, 0) == 0) DpmBusyEnd(&Device->Dpm);
            // KMD196: this CAS is the one place that turns "a job is in flight" into "none is", which is exactly
            // the condition SubmitIbsLocked refuses a foreign root on. Whoever observed the fence - the IH DPC,
            // the watchdog, a submit - the waiters are woken from here.
            GfxRetireSignal(Device);
        }
    }
    return TRUE;
}

BOOLEAN GfxFenceArrived(_Inout_ BC250_DEVICE* Device, ULONG Seq)
{
    BOOLEAN result;
    if (GfxAccessAcquire(Device) == NULL)
    {
        return FALSE;
    }
    result = GfxFenceArrivedAccess(Device, Seq);
    GfxAccessRelease(Device);
    return result;
}

// BD-114 (ANALYSIS.md 7.2): the raw submission fence slot, for the submit watchdog's progress token. The same
// read GfxFenceArrivedAccess does, without its comparison and without any of its side effects: a progress check
// must not retire anything, end a DPM busy share or wake a waiter. FALSE means there was nothing to read (no
// device, no fence page yet), which the caller reads as "no progress observed from this source".
BOOLEAN GfxFenceObserved(_Inout_ BC250_DEVICE* Device, _Out_ ULONG* Value)
{
    BC250_GFX* gfx;
    BOOLEAN observed;

    *Value = 0;
    if (GfxAccessAcquire(Device) == NULL) return FALSE;
    gfx = (BC250_GFX*)Device->Gfx;
    observed = gfx != NULL && gfx->SubmitAdev != NULL;
    if (observed)
        *Value = (ULONG)bc250_gfx_fence_read(gfx->SubmitAdev, BC250_SUBMIT_FENCE_SLOT);
    GfxAccessRelease(Device);
    return observed;
}

// BD-114: final stage of every successful ResetEngine, after a late completion or
// a proven drain. Caller holds WDDM Lock across this gate change and its own gate
// change. This helper cannot wait, take GartLock or call back into the scheduler.
// WatchdogFaulted[3D] is still TRUE when SubmitFailed is cleared: every node-0
// WDDM ring entry tests that gate under this same lock. ResetActive also excludes
// new submit Impl calls until both gates and the queue are committed together.
//
// Refused unless the ring is provably idle: either nothing is marked in flight, or the marked sequence's fence
// has arrived. A ring that still holds work is never reopened, because the next submission would then share a
// VMID with a job this driver has not accounted for. TRUE: the gate is open again.
//
// Neither this helper nor GfxSoftRecover wakes waiters. The caller signals only
// after both gates and the queue have committed and its lock has been released.
//
// The other difference from GfxSoftRecover is the lock, and it is deliberate too: that function takes GartLock
// because it installs the GFX register path and writes SQ_CMD, and a holder of the GfxAccess reference must not
// take GartLock. This one writes no register at all - one fence-page read, one interlocked compare-exchange on
// SubmitInFlight and one on SubmitFailed - so the lifetime reference is the whole protection it needs, and the
// CAS is what makes the one dangerous write (clearing the in-flight marker) safe against a concurrent observer.
BOOLEAN GfxReopenAfterAbort(_Inout_ BC250_DEVICE* Device)
{
    BC250_GFX* gfx;
    struct amdgpu_device* adev;
    LONG pending;
    BOOLEAN idle;

    if (GfxAccessAcquire(Device) == NULL) return FALSE;
    gfx = (BC250_GFX*)Device->Gfx;
    adev = (gfx != NULL) ? gfx->SubmitAdev : NULL;
    if (gfx == NULL || adev == NULL) { GfxAccessRelease(Device); return FALSE; }
    pending = InterlockedCompareExchange(&gfx->SubmitInFlight, 0, 0);
    idle = pending == 0 ||
           bc250_fence_reached((ULONG)bc250_gfx_fence_read(adev, BC250_SUBMIT_FENCE_SLOT), (ULONG)pending);
    if (idle && pending != 0 &&
        InterlockedCompareExchange(&gfx->SubmitInFlight, 0, pending) == pending &&
        InterlockedCompareExchange(&gfx->ComputeInFlight, 0, 0) == 0)
        DpmBusyEnd(&Device->Dpm);       // the ring went idle: the share the normal fence path would have ended
    if (idle)
    {
        InterlockedExchange(&gfx->SubmitFailed, 0);      // only the locked recovery commit reopens admission
        GuardLog("gfx: ring reopened after an aborted fence was reported (seq %lu was in flight, slot 0x%X)",
                 (ULONG)pending, (ULONG)bc250_gfx_fence_read(adev, BC250_SUBMIT_FENCE_SLOT));
    }
    else
        GuardLog("gfx: ring NOT reopened after an aborted fence: seq %lu is still in flight (slot 0x%X)",
                 (ULONG)pending, (ULONG)bc250_gfx_fence_read(adev, BC250_SUBMIT_FENCE_SLOT));
    GfxAccessRelease(Device);
    return idle;
}

// The bring-up read's reader. The gfx table holds the page-table base pairs of VMIDs 1..15 and the GART table the
// pair of VMID 0, which gart.c programs; both lists are generated from the register headers, and the offsets come
// from the shim's hub table (bc250_gmc_get_vmid_pd), so nothing here names an address.
static NTSTATUS GfxVmidProbeRead(_In_ const BC250_DEVICE* Device, ULONG Offset, _Out_ ULONG* Value)
{
    if (NT_SUCCESS(MmioGfxRead(Device, Offset, Value))) return STATUS_SUCCESS;
    return MmioGartRead(Device, Offset, Value);
}

// Once per device start and before this driver writes the page-table base of any VMID in the pool: the first
// SubmitIbsLocked with the pool open is that point, because nothing else in this driver programs VMIDs 1 or 3..15
// (VMID 0 is the GART aperture, programmed by bc250_gmc_gart_enable; VMID 2 is node 1's, programmed per paging
// buffer). Reads only. A VMID in 3..15 that reads non-zero was programmed by something that is not this instance
// of the driver (firmware, or an earlier start in the same boot), and it stays out of the pool. VMID 1 stays in:
// it is the single-VMID driver's own and every earlier start of ours wrote it. A pair that cannot be read is
// treated as programmed. The caller holds GartLock and the gfx sequence is Adev->backend with no fault recorded;
// a refused read would record one, so each is undone here - a read changes nothing on the hardware.
static void GfxVmidProbe(_Inout_ BC250_GFX* Gfx, _In_ struct amdgpu_device* Adev)
{
    BC250_SEQUENCE* sequence = (BC250_SEQUENCE*)Adev->backend;
    NTSTATUS (*read)(_In_ const BC250_DEVICE* Device, ULONG Offset, _Out_ ULONG* Value);
    unsigned long long value[BC250_VMID_COUNT];
    unsigned excluded = 0, members, set = 0, unread = 0, v;
    KIRQL irql;

    if (Gfx->VmidProbed || sequence == NULL || !NT_SUCCESS(sequence->Fault)) return;
    Gfx->VmidProbed = TRUE;
    read = sequence->Read;
    sequence->Read = GfxVmidProbeRead;
    for (v = 0; v < BC250_VMID_COUNT; v++)
    {
        u64 pair = 0;
        if (bc250_gmc_get_vmid_pd(Adev, v, &pair) != 0 || !NT_SUCCESS(sequence->Fault))
        {
            pair = 0;
            unread |= 1u << v;
            sequence->Fault = STATUS_SUCCESS;
            sequence->FaultOffset = 0;
        }
        value[v] = pair;
        if (pair != 0) set |= 1u << v;
    }
    sequence->Read = read;
    members = (Bc250VmidPoolFromProbe(value, &excluded) & ~unread) | (1u << BC250_VMID_LEGACY);
    excluded |= unread & BC250_VMID_CANDIDATES & ~(1u << BC250_VMID_LEGACY);
    KeAcquireSpinLock(&Gfx->VmidLock, &irql);
    Gfx->VmidMembers = (USHORT)members;
    Gfx->VmidExcluded = (USHORT)excluded;
    KeReleaseSpinLock(&Gfx->VmidLock, irql);
    GuardLog("gfx: VMID bring-up read: non-zero 0x%04lX unread 0x%04lX, pool 0x%04lX (%lu VMIDs), excluded 0x%04lX",
             (ULONG)set, (ULONG)unread, (ULONG)members, (ULONG)Bc250VmidCount(members), (ULONG)excluded);
    for (v = 0; v < BC250_VMID_COUNT; v++)
        if (value[v] != 0)
            GuardLog("gfx: VMID %lu base 0x%llX at bring-up: %s", (ULONG)v, value[v],
                     v == BC250_VMID_GART ? "GART aperture, reserved" :
                     v == BC250_VMID_SDMA_PAGING ? "SDMA paging, reserved" :
                     v == BC250_VMID_LEGACY ? "VMID 1, kept" : "excluded from the pool");
}

// ---- one submission, step by step (node 0 below, node 2 further down) ----------------------
//
// Both rings run the same list of steps: admission, the IB conversion, the fence page, the VMID
// under VmidLock, the root (by MMIO or on the ring), the sequence, the emission with the doorbell,
// and the commit. The steps a ring does not share with the other one say which ring they belong to.
// FORCEINLINE marks the steps that the compiler kept as calls in each job. Without it a job took more
// time than in the two long functions that these steps come from.

// One submission, as the steps pass it along. Ibs is the caller's descriptors in the shim's form;
// the rest is what each step needs from the ones before it. It is not cleared first: each field gets
// its value before the first step that reads it, and a clear of the whole costs time in every job.
typedef struct _GFX_SUBMIT {
    struct amdgpu_device* Adev;
    struct amdgpu_ring* Ring;
    const struct bc250_gfx_ib* Ibs;     // NumIbs entries
    ULONG NumIbs;
    ULONG Vmid;                         // the VMID the IB packets carry, after the decision
    ULONGLONG RootPhysical;
    const BC250_GFX_SUBMIT_IDENTITY* Identity;
    BOOLEAN DirectDoorbell;             // the caller rings the doorbell: no GartLock, no sequence
    u64 FenceAddress;
    ULONG Seq;
    ULONGLONG ClaimGen;                 // of the VMID, for the elide decision (vm_flush_elide.h)
    int Claim;                          // the VMID is given this root
    ULONGLONG FirstGpuAddress;          // the first IB, for the log lines and the journal
    ULONG FirstSizeBytes;
} GFX_SUBMIT;

// What the VMID decision of one submission left behind: the decision, the claim generation of the
// VMID it names, the two fence slots it read, and the tenant of a rule refusal for its log line. The
// Rule fields have a value only after a refusal (GfxVmidRuleTenant); GfxVmidRefusal reads them then.
typedef struct _GFX_SUBMIT_VMID {
    BC250_VMID_DECISION Decision;
    ULONGLONG ClaimGen;
    ULONG Observed;
    ULONG ObservedCompute;
    ULONGLONG RuleRoot;
    ULONG RuleLive;
    ULONG RuleLiveCompute;
    ULONG RulePending;
} GFX_SUBMIT_VMID;

// The caller's IB descriptors in the shim's form. The shim refuses the same things, but a size in
// bytes is this file's unit, so the division is checked here: an odd length would otherwise become
// a shorter IB rather than an error.
static NTSTATUS GfxSubmitIbsConvert(_In_reads_(NumIbs) const BC250_GFX_IB_DESC* Ibs, ULONG NumIbs,
                                    _Out_writes_(NumIbs) struct bc250_gfx_ib* Out)
{
    ULONG i;

    C_ASSERT(BC250_GFX_SUBMIT_MAX_IBS == BC250_GFX_MAX_SUBMIT_IBS);
    for (i = 0; i < NumIbs; i++)
    {
        if (Ibs[i].SizeBytes == 0 || (Ibs[i].SizeBytes & 3u) != 0 || (Ibs[i].GpuAddress & 3ull) != 0)
            return STATUS_INVALID_PARAMETER;
        Out[i].gpu_addr = Ibs[i].GpuAddress;
        Out[i].length_dw = Ibs[i].SizeBytes / 4u;
    }
    return STATUS_SUCCESS;
}

// The fence page, allocated by the first submission that needs it. Probe asks for the VMID bring-up
// read first: its reads go into the sequence before the first write of a pool VMID's root.
static NTSTATUS GfxSubmitFencePage(_Inout_ BC250_GFX* Gfx, _In_ struct amdgpu_device* Adev, BOOLEAN Probe)
{
    if (Probe) GfxVmidProbe(Gfx, Adev);
    if (!Gfx->FencePage)
    {
        if (bc250_gfx_fence_page_alloc(Adev) != 0) return STATUS_INSUFFICIENT_RESOURCES;
        Gfx->FencePage = TRUE;
    }
    return STATUS_SUCCESS;
}

// The tenant a rule refusal names, read under VmidLock for the one line it logs.
static void GfxVmidRuleTenant(_In_ const BC250_GFX* Gfx, _Inout_ GFX_SUBMIT_VMID* V)
{
    V->RuleRoot = 0;
    V->RuleLive = V->RuleLiveCompute = V->RulePending = 0;
    if (V->Decision.Verdict != BC250_VMID_REFUSE_RULE || V->Decision.Vmid >= BC250_VMID_COUNT) return;
    V->RuleRoot = Gfx->Vmid.Root[V->Decision.Vmid];
    V->RuleLive = (ULONG)Gfx->Vmid.LiveSeq[V->Decision.Vmid];
    V->RuleLiveCompute = (ULONG)Gfx->Vmid.LiveSeqCompute[V->Decision.Vmid];
    V->RulePending = (ULONG)Gfx->Vmid.PendingSubmit[V->Decision.Vmid];
}

// What a refused VMID decision answers, with its counter and the one line a rule refusal logs. Tag
// names the ring in that line. STATUS_SUCCESS means the job has its VMID.
static NTSTATUS GfxVmidRefusal(_Inout_ BC250_GFX* Gfx, _In_ const GFX_SUBMIT_VMID* V,
                               ULONGLONG RootPhysical, _In_z_ const char* Tag)
{
    if (V->Decision.Verdict == BC250_VMID_REFUSE_PARAM) return STATUS_INVALID_PARAMETER;
    if (V->Decision.Verdict == BC250_VMID_REFUSE_BUSY)
    {
        if (V->Decision.Pool) InterlockedIncrement(&Gfx->VmidBusy);
        return STATUS_DEVICE_BUSY;
    }
    if (V->Decision.Verdict == BC250_VMID_REFUSE_RULE)
    {
        InterlockedIncrement(&Gfx->VmidRuleRefusals);
        if (InterlockedExchange(&Gfx->VmidRuleLogged, 1) == 0)
            GuardLog("gfx: %sVMID %lu 0x%llX->0x%llX REFUSED: live %lu/%lu/%lu f %lu/%lu",
                     Tag, (ULONG)V->Decision.Vmid, V->RuleRoot, RootPhysical, V->RuleLive,
                     V->RuleLiveCompute, V->RulePending, V->Observed, V->ObservedCompute);
        return STATUS_DEVICE_BUSY;
    }
    return STATUS_SUCCESS;
}

// A VMID given this root, or one that held it already: the two counters of the pool. A decision the
// caller made itself (an explicit VMID from the escape) counts in neither.
static void GfxVmidClaimCount(_Inout_ BC250_GFX* Gfx, _In_ const BC250_VMID_DECISION* Decision)
{
    if (!Decision->Pool) return;
    if (Decision->Claim) InterlockedIncrement(&Gfx->VmidClaims);
    else InterlockedIncrement(&Gfx->VmidReuses);
}

// The root is already where the job needs it, or the flush goes on the ring in front of the job:
// nothing to write here, one line to say so, and the two counters of the pool.
static void GfxSubmitRootOnRing(_Inout_ BC250_GFX* Gfx, _In_ const GFX_SUBMIT* S,
                                _In_ const BC250_VMID_DECISION* Decision, _In_z_ const char* Tag)
{
    if (Gfx->HotSubmitLog)
        GuardLog("gfx: %sVMID %lu root 0x%llX flush on the ring", Tag, S->Vmid, S->RootPhysical);
    else InterlockedIncrement(&Gfx->HotSubmitLinesSkipped);
    GfxVmidClaimCount(Gfx, Decision);
}

// The sequence of the next job of either ring. 0 means "nothing in flight" to GfxFenceArrived.
static ULONG GfxSubmitSequence(_Inout_ BC250_GFX* Gfx)
{
    ULONG seq = (ULONG)InterlockedIncrement(&Gfx->FenceSeq);

    if (seq == 0) seq = (ULONG)InterlockedIncrement(&Gfx->FenceSeq);
    return seq;
}

// The pin of a VMID (Bc250VmidBeginSubmit), released on every path out of a submission that took it.
static void GfxVmidUnpin(_Inout_ BC250_GFX* Gfx, ULONG Vmid)
{
    KIRQL irql;

    KeAcquireSpinLock(&Gfx->VmidLock, &irql);
    Bc250VmidEndSubmit(&Gfx->Vmid, Vmid);
    KeReleaseSpinLock(&Gfx->VmidLock, irql);
}

// One job for the shim, out of the submission and the three things the ring decides per job.
static FORCEINLINE void GfxSubmitJobOf(_Out_ struct bc250_gfx_job* Job, _In_ const GFX_SUBMIT* S,
                                       unsigned int JobFlags, int Flush, ULONG Eng)
{
    Job->ibs = S->Ibs;
    Job->num_ibs = S->NumIbs;
    Job->vmid = S->Vmid;
    Job->fence_addr = S->FenceAddress;
    Job->seq = S->Seq;
    Job->fence_flags = AMDGPU_FENCE_FLAG_INT;
    Job->job_flags = JobFlags;
    Job->flush = Flush;
    Job->root_phys = S->RootPhysical;
    Job->eng = Eng;
}

// What one committed job leaves behind, in this order: the journal record is the evidence that the
// job reached the ring, and the busy share of the governor starts when it is there (dpm.h).
static void GfxSubmitJournal(_Inout_ BC250_DEVICE* Device, _In_ const GFX_SUBMIT* S)
{
    if (S->Identity != NULL)
        PagingJournalGfxSubmit(Device, S->Seq, S->Identity->Fence, S->FirstGpuAddress, S->RootPhysical,
                               S->Identity->Context, S->Identity->Node, S->Identity->ProcessId,
                               S->Identity->ContextFlags, S->Vmid);
    DpmBusyBegin(&Device->Dpm);     // committed: the ring is busy from here (dpm.h)
}

// ---- node 0: the graphics ring ---------------------------------------------------------------

// The gates and the parameters of a graphics submission, before anything is read or written.
static NTSTATUS GfxSubmitAdmit(_In_ const BC250_GFX* Gfx, ULONG Vmid,
                               _In_opt_ const BC250_GFX_IB_DESC* Ibs, ULONG NumIbs,
                               BOOLEAN DirectDoorbell)
{
    // VMID2 belongs to SDMA paging; graphics and IB_AT must not change its root.
    if (Vmid == BC250_SDMA_PAGING_VMID) return STATUS_ACCESS_DENIED;
    if (Gfx->SubmitFailed) return STATUS_DEVICE_HARDWARE_ERROR;
    if (!Gfx->SubmitGate) return STATUS_ACCESS_DENIED;
    if (Gfx->PowerSuspended || Gfx->Failed || !Gfx->SetUp || Gfx->StagesDone < BC250_GFX_STAGE_INTERRUPTS)
        return STATUS_INVALID_DEVICE_STATE;
    if (Ibs == NULL || NumIbs == 0 || NumIbs > BC250_GFX_SUBMIT_MAX_IBS ||
        (Vmid != BC250_VMID_AUTO && Vmid >= BC250_VMID_COUNT))
        return STATUS_INVALID_PARAMETER;
    if (Vmid == 0 && NumIbs != 1) return STATUS_INVALID_PARAMETER;
    if (DirectDoorbell && (!Gfx->RingVmFlushGate || Vmid == 0 || !Gfx->FencePage ||
                           (Gfx->VmidPoolGate && !Gfx->VmidProbed)))
        return STATUS_INVALID_DEVICE_STATE;
    return STATUS_SUCCESS;
}

// The VMID of a graphics job. One read of each ring's fence slot answers "has the last job of VMID v
// retired" for every v, because each ring's fence is in order (vmid_pool.h). Sweep, admit, pin
// (PendingSubmit) and the ring-flush claim run atomically under VmidLock, so concurrent GFX and
// Compute submissions cannot race to evict the same VMID.
static FORCEINLINE void GfxVmidTake(_Inout_ BC250_GFX* Gfx, _In_ struct amdgpu_device* Adev, ULONG Vmid,
                                    ULONGLONG RootPhysical, BOOLEAN InFlight, _Out_ GFX_SUBMIT_VMID* V)
{
    KIRQL irql;

    V->ClaimGen = 0;
    V->Observed = (ULONG)bc250_gfx_fence_read(Adev, BC250_SUBMIT_FENCE_SLOT);
    V->ObservedCompute = (ULONG)bc250_gfx_fence_read(Adev, BC250_COMPUTE_FENCE_SLOT);
    KeAcquireSpinLock(&Gfx->VmidLock, &irql);
    Bc250VmidSweep(&Gfx->Vmid, V->Observed, V->ObservedCompute);
    V->Decision = Bc250VmidAdmit(&Gfx->Vmid, Gfx->VmidMembers, Gfx->VmidPoolGate, Vmid, RootPhysical,
                                 InFlight, Gfx->SubmitVmid, V->Observed, V->ObservedCompute);
    if (V->Decision.Verdict == BC250_VMID_ADMIT)
    {
        Bc250VmidBeginSubmit(&Gfx->Vmid, V->Decision.Vmid);
        if (V->Decision.Vmid != 0 && Gfx->RingVmFlushGate)
        {
            if (V->Decision.Claim)
                Bc250VmidClaim(&Gfx->Vmid, &Gfx->VmidHistory, V->Decision.Vmid, RootPhysical);
            V->ClaimGen = Gfx->Vmid.ClaimGen[V->Decision.Vmid];
        }
    }
    else GfxVmidRuleTenant(Gfx, V);
    KeReleaseSpinLock(&Gfx->VmidLock, irql);
}

// The root of a pool VMID written by MMIO, with EnableRingVmFlush 0: the rollback of 0.7.216.24.
// VMID 0 is the GART aperture, whose root bc250_gmc_gart_enable() programmed and which
// bc250_gmc_set_vmid_pd() refuses to touch; a caller submitting at VMID 0 is submitting out of the
// driver's own GTT pages, so it does not come here. The VMID is pinned: a refusal releases it.
static NTSTATUS GfxSubmitRootMmio(_Inout_ BC250_GFX* Gfx, _In_ const GFX_SUBMIT* S,
                                  _In_ const BC250_VMID_DECISION* Decision)
{
    long result;

    ProgressEnterInput(ProgressSiteVmFlush, (LONG)S->Vmid);
    result = bc250_gmc_set_vmid_pd(S->Adev, S->Vmid, S->RootPhysical, 0);
    ProgressExit(ProgressSiteVmFlush, (LONG)result);
    if (Gfx->HotSubmitLog || result != 0 || !NT_SUCCESS(Gfx->Sequence.Fault))
        GuardLog("gfx: VMID %lu root 0x%llX flush -> %d", S->Vmid, S->RootPhysical, result);
    else InterlockedIncrement(&Gfx->HotSubmitLinesSkipped);
    if (result != 0 || !NT_SUCCESS(Gfx->Sequence.Fault))
    {
        GfxVmidUnpin(Gfx, S->Vmid);
        return NT_SUCCESS(Gfx->Sequence.Fault) ? STATUS_DEVICE_HARDWARE_ERROR : Gfx->Sequence.Fault;
    }
    if (Decision->Claim)
    {
        KIRQL irql;

        KeAcquireSpinLock(&Gfx->VmidLock, &irql);
        Bc250VmidClaim(&Gfx->Vmid, &Gfx->VmidHistory, S->Vmid, S->RootPhysical);
        KeReleaseSpinLock(&Gfx->VmidLock, irql);
    }
    GfxVmidClaimCount(Gfx, Decision);
    return STATUS_SUCCESS;
}

// The sequence of this job, published so that every reader that sees it sees its device too.
static void GfxSubmitPublish(_Inout_ BC250_GFX* Gfx, _Inout_ GFX_SUBMIT* S, _Out_ ULONG* PreviousSeq,
                             _Out_ LONG* PreviousPending)
{
    S->Seq = GfxSubmitSequence(Gfx);
    // Set Adev before InterlockedExchange on SubmitSeq/SubmitInFlight so any reader seeing non-zero Seq sees Adev.
    *PreviousSeq = (ULONG)InterlockedCompareExchange(&Gfx->SubmitSeq, 0, 0);
    *PreviousPending = InterlockedCompareExchange(&Gfx->SubmitInFlight, 0, 0);
    Gfx->SubmitAdev = S->Adev;
    InterlockedExchange(&Gfx->SubmitSeq, (LONG)S->Seq);
    InterlockedExchange(&Gfx->SubmitInFlight, (LONG)S->Seq);
}

// The two lines of one graphics job frame, when HotSubmitLog is on; what they would have said is
// counted when it is off. The frame of the MMIO rollback is the frame of a job with both flags.
static FORCEINLINE void GfxSubmitLogFrame(_Inout_ BC250_GFX* Gfx, _In_ const GFX_SUBMIT* S,
                                          BOOLEAN EmitPfpSync, BOOLEAN NeedCtxSwitch)
{
    if (!Gfx->HotSubmitLog)
    {
        InterlockedExchangeAdd(&Gfx->HotSubmitLinesSkipped, (S->Identity != NULL) ? 2 : 1);
        return;
    }
    GuardLog("gfx: job frame %sC0012800 %08X 00000000  C0009000 00000000  IB*%lu  C0009000 10000000  fence  C0008B00 00000000",
             EmitPfpSync ? "C0004200 00000000  " : "",
             NeedCtxSwitch ? BC250_JOB_CONTEXT_CONTROL : BC250_JOB_CONTEXT_CONTROL_SAME,
             S->NumIbs);
    if (S->Identity != NULL)
        GuardLog("gfx: seq %lu vm %lu f %lu ib 0x%llX x%lu n%lu ctx 0x%llX pid %lu fl 0x%lX",
                 S->Seq, S->Vmid, S->Identity->Fence, S->FirstGpuAddress, S->FirstSizeBytes / 4,
                 S->NumIbs, S->Identity->Context, S->Identity->ProcessId, S->Identity->ContextFlags);
}

#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
// Lab rows Q3 and Q6 (queue-reset.md): the job waits first on a gfx fence slot that holds 0 and
// that nothing writes, so the engine stays at that wait until a reset.
static void GfxSubmitLabHang(_Inout_ BC250_DEVICE* Device, _In_ const GFX_SUBMIT* S)
{
    u64 hangAddr = bc250_gfx_fence_addr(S->Adev, BC250_GFX_LAB_HANG_SLOT);
    u64 hangWptr = 0;
    int hang = -1;

    if (hangAddr != 0 && bc250_gfx_fence_write(S->Adev, BC250_GFX_LAB_HANG_SLOT, 0) == 0)
    {
        if (S->DirectDoorbell)
        {
            hang = bc250_gfx_prepare_mem_wait(S->Ring, hangAddr, BC250_GFX_LAB_HANG_VALUE, 0xFFFFFFFFu,
                                              &hangWptr);
            if (hang == 0) { KeMemoryBarrier(); GpuMemDoorbellWrite(Device, S->Ring->doorbell_index, hangWptr); }
        }
        else hang = bc250_gfx_submit_mem_wait(S->Ring, hangAddr, BC250_GFX_LAB_HANG_VALUE, 0xFFFFFFFFu);
    }
    GuardLog("gfx: lab gfx hang: seq %lu waits on gfx fence slot %u for 0x%X, which nothing writes (rows Q3, Q6), "
             "result %d", S->Seq, BC250_GFX_LAB_HANG_SLOT, BC250_GFX_LAB_HANG_VALUE, hang);
}
#endif

// The frame of a graphics job with the ring VM flush, and the doorbell behind it. Whether this job
// needs the flush and the context control at all is the decision of vm_flush_elide.h, out of the
// state this ring recorded for the VMID; what it decides is recorded again when the job is on the
// ring, and dropped when it is not.
static FORCEINLINE long GfxSubmitEmitFrame(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_GFX* Gfx,
                                           _In_ const GFX_SUBMIT* S)
{
    const BOOLEAN pagingBefore = (InterlockedCompareExchange(&Gfx->PagingSubmitInFlight, 0, 0) != 0);
    const LONG64 pteGenBefore = VidMmReadPteGen(Device);
    const BOOLEAN needFlush = Bc250VmFlushNeeded(&Gfx->GfxFlushState, Gfx->RingVmFlushElideGate,
                                                 S->Claim ? TRUE : FALSE, pagingBefore,
                                                 S->Vmid, S->RootPhysical, S->ClaimGen, pteGenBefore);
    const ULONGLONG submitCtx = S->Identity != NULL ? S->Identity->ContextSerial : 0ull;
    const BOOLEAN needCtxSwitch = Bc250RingCtxSwitchNeeded(&Gfx->GfxFlushState, Gfx->RingVmFlushElideGate,
                                                           S->Claim ? TRUE : FALSE, submitCtx,
                                                           S->Vmid, S->RootPhysical, S->ClaimGen);
    const BOOLEAN emitPfpSync = needFlush || needCtxSwitch;
    struct bc250_gfx_job job;
    u64 wptr = 0;
    long result;

    GfxSubmitJobOf(&job, S, (emitPfpSync ? BC250_GFX_JOB_PFP_SYNC : 0u) |
                            (needCtxSwitch ? BC250_GFX_JOB_CTX_SWITCH : 0u),
                   needFlush ? 1 : 0, BC250_INV_ENG_GFX_RING);
    GfxSubmitLogFrame(Gfx, S, emitPfpSync, needCtxSwitch);
    result = bc250_gfx_ring_job(S->Ring, &job, S->DirectDoorbell ? &wptr : NULL);
    if (result == 0 && S->DirectDoorbell) { KeMemoryBarrier(); GpuMemDoorbellWrite(Device, S->Ring->doorbell_index, wptr); }
    if (result != 0 || (!S->DirectDoorbell && !NT_SUCCESS(Gfx->Sequence.Fault)))
    {
        Bc250VmFlushClearVmid(&Gfx->GfxFlushState, S->Vmid);
        Bc250RingCtxClear(&Gfx->GfxFlushState);
        return result;
    }
    if (needFlush)
    {
        const BOOLEAN pagingAfter = (InterlockedCompareExchange(&Gfx->PagingSubmitInFlight, 0, 0) != 0);

        Bc250VmFlushRecord(&Gfx->GfxFlushState, pagingBefore, pagingAfter,
                           S->Vmid, S->RootPhysical, S->ClaimGen, pteGenBefore, VidMmReadPteGen(Device));
        Bc250RingCtxRecord(&Gfx->GfxFlushState, submitCtx, S->Vmid, S->RootPhysical, S->ClaimGen);
        InterlockedIncrement(&Gfx->RingVmFlushes);
        if (!S->Claim) InterlockedIncrement(&Gfx->RingVmFlushSame);
    }
    else
    {
        Bc250RingCtxRecord(&Gfx->GfxFlushState, submitCtx, S->Vmid, S->RootPhysical, S->ClaimGen);
        InterlockedIncrement(&Gfx->RingVmFlushesElided);
    }
    return result;
}

// The job on the graphics ring. VMID 0 is the diagnostic escape running the driver's own GTT buffer:
// one IB and no frame. With EnableRingVmFlush 0 the root went in by MMIO above, so the frame carries
// the whole context control and the PFP sync that belongs to a flush, and nothing is elided.
static FORCEINLINE long GfxSubmitEmit(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_GFX* Gfx, _In_ const GFX_SUBMIT* S)
{
    struct bc250_gfx_job job;
    long result;

    if (S->Vmid == 0)
    {
        result = bc250_gfx_submit_ib(S->Ring, S->FirstGpuAddress, S->FirstSizeBytes / 4, S->Vmid,
                                     S->FenceAddress, S->Seq, AMDGPU_FENCE_FLAG_INT);
        Bc250RingCtxClear(&Gfx->GfxFlushState);
        return result;
    }
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    if (S->Identity != NULL && GuardLabTakeEngineHang(0)) GfxSubmitLabHang(Device, S);
#endif
    if (Gfx->RingVmFlushGate) return GfxSubmitEmitFrame(Device, Gfx, S);
    GfxSubmitJobOf(&job, S, BC250_GFX_JOB_FLAGS_ALL, 0, BC250_INV_ENG_GFX_RING);
    GfxSubmitLogFrame(Gfx, S, TRUE, TRUE);
    result = bc250_gfx_ring_job(S->Ring, &job, NULL);
    Bc250RingCtxClear(&Gfx->GfxFlushState);
    return result;
}

// The job did not reach the ring: the sequence goes back to what it was, the VMID pin goes, and one
// line says what was refused.
static NTSTATUS GfxSubmitRefused(_Inout_ BC250_GFX* Gfx, _In_ const GFX_SUBMIT* S, ULONG PreviousSeq,
                                 LONG PreviousPending, long Result)
{
    (void)InterlockedCompareExchange(&Gfx->SubmitInFlight, PreviousPending, (LONG)S->Seq);
    InterlockedExchange(&Gfx->SubmitSeq, (LONG)PreviousSeq);
    GfxVmidUnpin(Gfx, S->Vmid);
    GuardLog("gfx: IB 0x%llX x%lu dwords (%lu ibs) at VMID %lu refused, result %d",
             S->FirstGpuAddress, S->FirstSizeBytes / 4, S->NumIbs, S->Vmid, Result);
    if (!S->DirectDoorbell && !NT_SUCCESS(Gfx->Sequence.Fault)) return Gfx->Sequence.Fault;
    return Result == BC250_EBUSY ? STATUS_DEVICE_BUSY : STATUS_INVALID_PARAMETER;
}

// The job is on the ring: the VMID holds it, and the pin goes.
static FORCEINLINE void GfxSubmitVmidDone(_Inout_ BC250_GFX* Gfx, _In_ const GFX_SUBMIT* S)
{
    KIRQL irql;

    Gfx->SubmitVmid = S->Vmid;
    KeAcquireSpinLock(&Gfx->VmidLock, &irql);
    Bc250VmidSubmitted(&Gfx->Vmid, S->Vmid, S->Seq, S->Identity != NULL ? S->Identity->ProcessId : 0);
    Bc250VmidEndSubmit(&Gfx->Vmid, S->Vmid);
    KeReleaseSpinLock(&Gfx->VmidLock, irql);
}

// With GfxRingLock held (plus either GfxAccessAcquire when DirectDoorbell is TRUE, or GartLock with the gfx sequence
// installed as adev->backend and a GpuMem sequence open when DirectDoorbell is FALSE).
//
// Vmid is BC250_VMID_AUTO from the WDDM path and an explicit 0..15 from the IB_AT escape. Which VMID the job runs
// at, and whether it may run now, is Bc250VmidAdmit's decision (vmid_pool.h). With EnableVmidPool 0, AUTO is VMID 1
// and the decision is the predicate of 0.7.213.1, checked at the same point as before. With the pool, a root keeps
// its VMID while it keeps submitting, and a new root takes the least recently used VMID whose last job has retired.
// *VmidUsed is the VMID that the IB packet carries, 0 when nothing was submitted.
static NTSTATUS SubmitIbsLocked(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_GFX* Gfx, _In_ struct amdgpu_device* Adev,
                                ULONG Vmid, ULONGLONG RootPhysical,
                                _In_reads_(NumIbs) const BC250_GFX_IB_DESC* Ibs, ULONG NumIbs,
                                _In_opt_ const BC250_GFX_SUBMIT_IDENTITY* Identity, BOOLEAN DirectDoorbell,
                                _Out_ ULONG* Seq, _Out_opt_ ULONG* VmidUsed)
{
    struct bc250_gfx_ib shimIbs[BC250_GFX_SUBMIT_MAX_IBS];
    GFX_SUBMIT s;
    GFX_SUBMIT_VMID v;
    NTSTATUS status;
    ULONG previousSeq;
    LONG previousPending;
    BOOLEAN inFlight;
    long result;

    *Seq = 0;
    if (VmidUsed != NULL) *VmidUsed = 0;
    status = GfxSubmitAdmit(Gfx, Vmid, Ibs, NumIbs, DirectDoorbell);
    if (!NT_SUCCESS(status)) return status;
    status = GfxSubmitIbsConvert(Ibs, NumIbs, shimIbs);
    if (!NT_SUCCESS(status)) return status;
    s.Adev = Adev;
    s.Ring = &Adev->gfx.gfx_ring[0];    // BC250_FENCE_RING_GFX; the only ring that takes an IB here
    s.Ibs = shimIbs;
    s.NumIbs = NumIbs;
    s.RootPhysical = RootPhysical;
    s.Identity = Identity;
    s.DirectDoorbell = DirectDoorbell;
    s.FirstGpuAddress = Ibs[0].GpuAddress;
    s.FirstSizeBytes = Ibs[0].SizeBytes;

    // Whether a job is still running. GfxFenceArrivedAccess avoids nested GfxAccessAcquire on the fast path.
    inFlight = InterlockedCompareExchange(&Gfx->SubmitInFlight, 0, 0) != 0 &&
               !GfxFenceArrivedAccess(Device, (ULONG)InterlockedCompareExchange(&Gfx->SubmitSeq, 0, 0));
    // GFX10 writeback is a 32-bit dword pointer; use a full aligned slot for
    // either frame. Do this before root writes or sequence publication.
    if (!bc250_ring_has_space(s.Ring, s.Ring->funcs->align_mask + 1u)) return STATUS_DEVICE_BUSY;
    if (!DirectDoorbell)
    {
        status = GfxSubmitFencePage(Gfx, Adev, (BOOLEAN)(Vmid == BC250_VMID_AUTO && Gfx->VmidPoolGate));
        if (!NT_SUCCESS(status)) return status;
    }
    s.Ring->track_rptr = true;
    s.FenceAddress = bc250_gfx_fence_addr(Adev, BC250_SUBMIT_FENCE_SLOT);
    if (s.FenceAddress == 0) return STATUS_INSUFFICIENT_RESOURCES;

    GfxVmidTake(Gfx, Adev, Vmid, RootPhysical, inFlight, &v);
    status = GfxVmidRefusal(Gfx, &v, RootPhysical, "");
    if (!NT_SUCCESS(status)) return status;
    s.Vmid = v.Decision.Vmid;
    s.ClaimGen = v.ClaimGen;
    s.Claim = v.Decision.Claim;

    if (s.Vmid != 0)
    {
        if (!Gfx->RingVmFlushGate)
        {
            status = GfxSubmitRootMmio(Gfx, &s, &v.Decision);
            if (!NT_SUCCESS(status)) return status;
        }
        else GfxSubmitRootOnRing(Gfx, &s, &v.Decision, "");
    }

    GfxSubmitPublish(Gfx, &s, &previousSeq, &previousPending);
    result = GfxSubmitEmit(Device, Gfx, &s);
    if (result != 0 || (!DirectDoorbell && !NT_SUCCESS(Gfx->Sequence.Fault)))
        return GfxSubmitRefused(Gfx, &s, previousSeq, previousPending, result);

    GfxSubmitVmidDone(Gfx, &s);
    if (VmidUsed != NULL) *VmidUsed = s.Vmid;
    GfxSubmitJournal(Device, &s);
    if (Bc250LogFirst(InterlockedIncrement(&Gfx->PipelineSamples), 16)) {
        ULONG after = (ULONG)bc250_gfx_fence_read(Adev, BC250_SUBMIT_FENCE_SLOT);
        GuardLog("gfx: pipeline queued seq%lu prior%lu observed_after_doorbell%lu overlap%u vmid%lu",
                 s.Seq, previousSeq, after,
                 previousSeq != 0 && !bc250_fence_reached(after, previousSeq), s.Vmid);
    }
    *Seq = s.Seq;
    return STATUS_SUCCESS;
}

NTSTATUS GfxSubmitIbs(_Inout_ BC250_DEVICE* Device, ULONG Vmid, ULONGLONG RootPhysical,
                      _In_reads_(NumIbs) const BC250_GFX_IB_DESC* Ibs, ULONG NumIbs,
                      _In_opt_ const BC250_GFX_SUBMIT_IDENTITY* Identity, _Out_ ULONG* Seq,
                      _Out_opt_ ULONG* VmidUsed)
{
    BC250_GFX* gfx;
    struct amdgpu_device* adev = NULL;
    void* previousBackend = NULL;
    BOOLEAN gartEnabled = FALSE;
    NTSTATUS status;
    ULONG vram, gtt;

    *Seq = 0;
    if (VmidUsed != NULL) *VmidUsed = 0;
    ProgressEnter(ProgressSiteGfxSubmit);   // before lock: a wait for it counts as inside

    // Fast path (Perf Wave 3B): normal WDDM submission with ring VM flush runs under GfxAccessAcquire + GfxRingLock,
    // never touching GartLock or adev->backend, so GFX submits run in parallel with Compute submits and GART/SMU work.
    if (Vmid == BC250_VMID_AUTO)
    {
        gfx = GfxAccessAcquire(Device);
        if (gfx != NULL)
        {
            struct amdgpu_device* submitAdev =
                (struct amdgpu_device*)InterlockedCompareExchangePointer((PVOID*)&gfx->SubmitDevicePtr, NULL, NULL);
            if (Device->GpuMem != NULL && gfx->RingVmFlushGate && submitAdev != NULL &&
                gfx->FencePage && (!gfx->VmidPoolGate || gfx->VmidProbed))
            {
                ExAcquireFastMutex(&gfx->GfxRingLock);
                status = SubmitIbsLocked(Device, gfx, submitAdev, Vmid, RootPhysical, Ibs, NumIbs, Identity,
                                         TRUE, Seq, VmidUsed);
                ExReleaseFastMutex(&gfx->GfxRingLock);
                GfxAccessRelease(Device);
                ProgressExit(ProgressSiteGfxSubmit, (LONG)*Seq);
                return status;
            }
            GfxAccessRelease(Device);
        }
    }

    // Fallback path: explicit VMID diagnostics, EnableRingVmFlush 0 (MMIO root write), or pre-publish calls.
    ExAcquireFastMutex(&Device->GartLock);
    gfx = (BC250_GFX*)Device->Gfx;
    if (gfx == NULL || Device->GpuMem == NULL) status = STATUS_DEVICE_NOT_READY;
    else status = GartDevice(Device, &adev, &gartEnabled);
    if (NT_SUCCESS(status) && !gartEnabled) status = STATUS_INVALID_DEVICE_STATE;
    if (NT_SUCCESS(status))
    {
        ExAcquireFastMutex(&gfx->GfxRingLock);
        previousBackend = adev->backend;
        adev->backend = &gfx->Sequence;
        SequenceBegin(&gfx->Sequence, Device, FALSE, NULL, 0);
        GpuMemBeginSequence(Device, NULL, 0);
        status = SubmitIbsLocked(Device, gfx, adev, Vmid, RootPhysical, Ibs, NumIbs, Identity, FALSE, Seq, VmidUsed);
        (void)GpuMemEndSequence(Device, &vram, &gtt);
        adev->backend = previousBackend;
        ExReleaseFastMutex(&gfx->GfxRingLock);
    }
    ExReleaseFastMutex(&Device->GartLock);
    ProgressExit(ProgressSiteGfxSubmit, (LONG)*Seq);
    return status;
}

// ---- WDDM node 2: the compute ring (docs/design/compute-node.md) ----
//
// The same contract as node 0's submission above, on compute_ring[1] and fence slot 11. What the two rings share,
// and why:
//   - FenceSeq. One counter numbers the jobs of both rings, so a VMID's FirstSeq and LastSeq still name one job each.
//     Each ring's fence is in order on its own slot; nothing compares a sequence of one ring with the other's slot.
//   - The VMID table. A root keeps one VMID on both rings, and a VMID is free only when its last job retired on both
//     (Bc250VmidRetired). A claim on either ring writes the root pair that both rings read.
//   - GfxRetireEvent. A retirement on either ring can free the VMID that a submission on the other one waits for.
//   - The DPM busy share. It is one interval: it ends when neither ring has a job in flight.
// What node 2 has of its own: ComputeFailed, so a fault or reset of node 2 leaves node 0 open and the reverse, its
// invalidation engine (BC250_INV_ENG_COMPUTE_RING), and its fence slot.

static BOOLEAN GfxComputeArmed(_In_ const BC250_GFX* gfx)
{
    // GfxSubmitArmed without SubmitFailed: node 0's recovery does not close node 2. ComputeGate holds SubmitGate.
    return gfx != NULL && gfx->ComputeGate && gfx->SetUp && !gfx->PowerSuspended && !gfx->Failed &&
           gfx->ComputeFailed == 0 && gfx->StagesDone >= BC250_GFX_STAGE_INTERRUPTS;
}

// Node 2's gate as WddmStart sees it. Fixed for the life of the start: GfxStart latched it.
BOOLEAN GfxComputeNodeGate(_In_ const BC250_DEVICE* Device)
{
    const BC250_GFX* gfx = GfxAccessAcquire(Device);
    BOOLEAN result;

    if (gfx == NULL) return FALSE;
    result = gfx->ComputeGate;
    GfxAccessRelease(Device);
    return result;
}

// Whether EnableComputeQueue 0 alone keeps node 2 closed for this start (GfxStart latched it).
BOOLEAN GfxComputeNodeOffBySetting(_In_ const BC250_DEVICE* Device)
{
    const BC250_GFX* gfx = GfxAccessAcquire(Device);
    BOOLEAN result;

    if (gfx == NULL) return FALSE;
    result = gfx->ComputeOffBySetting;
    GfxAccessRelease(Device);
    return result;
}

// GfxSubmitClose for node 2. No StartHealthFault, also on a real fault: the start's health is node 0's witness, and
// a compute job that faults says nothing about whether the desktop runs. Node 2's fault stays in its own gate.
void GfxComputeClose(_Inout_ BC250_DEVICE* Device)
{
    BC250_GFX* gfx = GfxAccessAcquire(Device);

    if (gfx == NULL) return;
    if (InterlockedExchange(&gfx->ComputeFailed, 1) == 0)
    {
        struct amdgpu_device* adev = gfx->ComputeAdev;
        ULONG seq = (ULONG)InterlockedCompareExchange(&gfx->ComputeSeq, 0, 0);
        GuardLog("gfx: compute gate closed pending recovery (seq %lu in flight, slot 0x%X)", seq,
                 adev != NULL ? (ULONG)bc250_gfx_fence_read(adev, BC250_COMPUTE_FENCE_SLOT) : 0);
    }
    GfxRetireSignal(Device);
    GfxAccessRelease(Device);
}

static BOOLEAN GfxComputeFenceArrivedAccess(_Inout_ BC250_DEVICE* Device, ULONG Seq)
{
    BC250_GFX* gfx = (BC250_GFX*)Device->Gfx;

    // GfxFenceArrivedAccess on slot 11, with the same lifetime argument for ComputeAdev.
    if (gfx == NULL || gfx->ComputeAdev == NULL || Seq == 0) return FALSE;
    {
        ULONG observed = (ULONG)bc250_gfx_fence_read(gfx->ComputeAdev, BC250_COMPUTE_FENCE_SLOT);
        LONG pending = InterlockedCompareExchange(&gfx->ComputeInFlight, 0, 0);
        if (!bc250_fence_reached(observed, Seq)) return FALSE;
        if (pending && bc250_fence_reached(observed, (ULONG)pending) &&
            InterlockedCompareExchange(&gfx->ComputeInFlight, 0, pending) == pending)
        {
            // The rule of GfxFenceArrivedAccess, from the other side: end the busy share only when the gfx ring is
            // idle too.
            if (InterlockedCompareExchange(&gfx->SubmitInFlight, 0, 0) == 0) DpmBusyEnd(&Device->Dpm);
            GfxRetireSignal(Device);
        }
    }
    return TRUE;
}

BOOLEAN GfxComputeFenceArrived(_Inout_ BC250_DEVICE* Device, ULONG Seq)
{
    BOOLEAN result;

    if (GfxAccessAcquire(Device) == NULL) return FALSE;
    result = GfxComputeFenceArrivedAccess(Device, Seq);
    GfxAccessRelease(Device);
    return result;
}

// GfxReopenAfterAbort for node 2: the final stage of a successful ResetEngine of node 2, under the WDDM Lock, with
// the same refusal: a ring that still holds work is never reopened.
BOOLEAN GfxComputeReopenAfterAbort(_Inout_ BC250_DEVICE* Device)
{
    BC250_GFX* gfx;
    struct amdgpu_device* adev;
    LONG pending;
    BOOLEAN idle;

    if (GfxAccessAcquire(Device) == NULL) return FALSE;
    gfx = (BC250_GFX*)Device->Gfx;
    adev = (gfx != NULL) ? gfx->ComputeAdev : NULL;
    if (gfx == NULL || adev == NULL) { GfxAccessRelease(Device); return FALSE; }
    pending = InterlockedCompareExchange(&gfx->ComputeInFlight, 0, 0);
    idle = pending == 0 ||
           bc250_fence_reached((ULONG)bc250_gfx_fence_read(adev, BC250_COMPUTE_FENCE_SLOT), (ULONG)pending);
    if (idle && pending != 0 &&
        InterlockedCompareExchange(&gfx->ComputeInFlight, 0, pending) == pending &&
        InterlockedCompareExchange(&gfx->SubmitInFlight, 0, 0) == 0)
        DpmBusyEnd(&Device->Dpm);
    if (idle)
    {
        InterlockedExchange(&gfx->ComputeFailed, 0);
        GuardLog("gfx: compute ring reopened after an aborted fence (seq %lu was in flight, slot 0x%X)",
                 (ULONG)pending, (ULONG)bc250_gfx_fence_read(adev, BC250_COMPUTE_FENCE_SLOT));
    }
    else
        GuardLog("gfx: compute ring NOT reopened: seq %lu is still in flight (slot 0x%X)",
                 (ULONG)pending, (ULONG)bc250_gfx_fence_read(adev, BC250_COMPUTE_FENCE_SLOT));
    GfxAccessRelease(Device);
    return idle;
}

// ---- node 2: the compute ring ----------------------------------------------------------------

// The gates and the parameters of a compute submission. ComputeGate holds SubmitGate, the VMID pool
// and the ring VM flush, so this ring has no gate of its own for those three.
static NTSTATUS GfxComputeAdmit(_In_ const BC250_GFX* Gfx, _In_ const struct amdgpu_device* Adev,
                                _In_opt_ const BC250_GFX_IB_DESC* Ibs, ULONG NumIbs,
                                BOOLEAN DirectDoorbell)
{
    if (Gfx->ComputeFailed) return STATUS_DEVICE_HARDWARE_ERROR;
    if (!Gfx->ComputeGate) return STATUS_ACCESS_DENIED;
    if (Gfx->PowerSuspended || Gfx->Failed || !Gfx->SetUp || Gfx->StagesDone < BC250_GFX_STAGE_INTERRUPTS)
        return STATUS_INVALID_DEVICE_STATE;
    if (Adev->gfx.num_compute_rings <= BC250_COMPUTE_RING_INDEX) return STATUS_INVALID_DEVICE_STATE;
    if (Ibs == NULL || NumIbs == 0 || NumIbs > BC250_GFX_SUBMIT_MAX_IBS) return STATUS_INVALID_PARAMETER;
    if (DirectDoorbell && (!Gfx->FencePage || !Gfx->VmidProbed)) return STATUS_INVALID_DEVICE_STATE;
    return STATUS_SUCCESS;
}

// The VMID of a compute job: GfxVmidTake with the three differences of node 2. The request is always
// AUTO with the pool open, the job never runs at VMID 0, and what holds it off is a VMID 0 job of the
// gfx ring, tracked race-free in Vmid.LiveSeq[0]/PendingSubmit[0] and read here under the lock.
static FORCEINLINE void GfxComputeVmidTake(_Inout_ BC250_GFX* Gfx, _In_ struct amdgpu_device* Adev,
                                           ULONGLONG RootPhysical, _Out_ GFX_SUBMIT_VMID* V)
{
    BOOLEAN vmid0InFlight;
    KIRQL irql;

    V->ClaimGen = 0;
    V->Observed = (ULONG)bc250_gfx_fence_read(Adev, BC250_SUBMIT_FENCE_SLOT);
    V->ObservedCompute = (ULONG)bc250_gfx_fence_read(Adev, BC250_COMPUTE_FENCE_SLOT);
    KeAcquireSpinLock(&Gfx->VmidLock, &irql);
    Bc250VmidSweep(&Gfx->Vmid, V->Observed, V->ObservedCompute);
    vmid0InFlight = (BOOLEAN)!Bc250VmidRetired(&Gfx->Vmid, 0, V->Observed, V->ObservedCompute);
    V->Decision = Bc250VmidAdmit(&Gfx->Vmid, Gfx->VmidMembers, TRUE, BC250_VMID_AUTO, RootPhysical,
                                 vmid0InFlight, 0, V->Observed, V->ObservedCompute);
    if (V->Decision.Verdict == BC250_VMID_ADMIT && V->Decision.Vmid != 0 &&
        V->Decision.Vmid < BC250_VMID_COUNT)
    {
        Bc250VmidBeginSubmit(&Gfx->Vmid, V->Decision.Vmid);
        if (V->Decision.Claim)
            Bc250VmidClaim(&Gfx->Vmid, &Gfx->VmidHistory, V->Decision.Vmid, RootPhysical);
        V->ClaimGen = Gfx->Vmid.ClaimGen[V->Decision.Vmid];
    }
    else GfxVmidRuleTenant(Gfx, V);
    KeReleaseSpinLock(&Gfx->VmidLock, irql);
}

// The sequence of this compute job, the GfxSubmitPublish rule on node 2's own fields.
static FORCEINLINE void GfxComputePublish(_Inout_ BC250_GFX* Gfx, _Inout_ GFX_SUBMIT* S, _Out_ ULONG* PreviousSeq,
                                          _Out_ LONG* PreviousPending)
{
    S->Seq = GfxSubmitSequence(Gfx);
    *PreviousSeq = (ULONG)InterlockedCompareExchange(&Gfx->ComputeSeq, 0, 0);
    *PreviousPending = InterlockedCompareExchange(&Gfx->ComputeInFlight, 0, 0);
    Gfx->ComputeAdev = S->Adev;
    InterlockedExchange(&Gfx->ComputeSeq, (LONG)S->Seq);
    InterlockedExchange(&Gfx->ComputeInFlight, (LONG)S->Seq);
}

// The one line of a compute job, when HotSubmitLog is on; what it would have said is counted when it
// is off.
static void GfxComputeLogJob(_Inout_ BC250_GFX* Gfx, _In_ const GFX_SUBMIT* S)
{
    if (Gfx->HotSubmitLog && S->Identity != NULL)
        GuardLog("gfx: compute job seq %lu vmid %lu fence %lu ib 0x%llX x%lu (%lu) ctx 0x%llX pid %lu",
                 S->Seq, S->Vmid, S->Identity->Fence, S->FirstGpuAddress, S->FirstSizeBytes / 4,
                 S->NumIbs, S->Identity->Context, S->Identity->ProcessId);
    else InterlockedIncrement(&Gfx->HotSubmitLinesSkipped);
}

// The job on the compute ring and the doorbell behind it. The flush of this job is the decision of
// vm_flush_elide.h out of node 2's own state; there is no context control to elide on this ring.
static FORCEINLINE long GfxComputeEmit(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_GFX* Gfx, _In_ const GFX_SUBMIT* S)
{
    const BOOLEAN pagingBefore = (InterlockedCompareExchange(&Gfx->PagingSubmitInFlight, 0, 0) != 0);
    const LONG64 pteGenBefore = VidMmReadPteGen(Device);
    const BOOLEAN needFlush = Bc250VmFlushNeeded(&Gfx->ComputeFlushState, Gfx->RingVmFlushElideGate,
                                                 S->Claim ? TRUE : FALSE, pagingBefore,
                                                 S->Vmid, S->RootPhysical, S->ClaimGen, pteGenBefore);
    struct bc250_gfx_job job;
    u64 wptr = 0;
    long result;

    GfxSubmitJobOf(&job, S, 0u, needFlush ? 1 : 0, BC250_INV_ENG_COMPUTE_RING);
    result = bc250_gfx_compute_ring_job(S->Ring, &job, S->DirectDoorbell ? &wptr : NULL);
    if (result == 0 && S->DirectDoorbell) { KeMemoryBarrier(); GpuMemDoorbellWrite(Device, S->Ring->doorbell_index, wptr); }
    if (result != 0 || (!S->DirectDoorbell && !NT_SUCCESS(Gfx->Sequence.Fault)))
    {
        Bc250VmFlushClearVmid(&Gfx->ComputeFlushState, S->Vmid);
        return result;
    }
    if (needFlush)
    {
        const BOOLEAN pagingAfter = (InterlockedCompareExchange(&Gfx->PagingSubmitInFlight, 0, 0) != 0);

        Bc250VmFlushRecord(&Gfx->ComputeFlushState, pagingBefore, pagingAfter,
                           S->Vmid, S->RootPhysical, S->ClaimGen, pteGenBefore, VidMmReadPteGen(Device));
        InterlockedIncrement(&Gfx->RingVmFlushes);
        if (!S->Claim) InterlockedIncrement(&Gfx->RingVmFlushSame);
    }
    else InterlockedIncrement(&Gfx->RingVmFlushesElided);
    return result;
}

// The compute job did not reach the ring: the GfxSubmitRefused rule on node 2's own fields.
static NTSTATUS GfxComputeRefused(_Inout_ BC250_GFX* Gfx, _In_ const GFX_SUBMIT* S, ULONG PreviousSeq,
                                  LONG PreviousPending, long Result)
{
    (void)InterlockedCompareExchange(&Gfx->ComputeInFlight, PreviousPending, (LONG)S->Seq);
    InterlockedExchange(&Gfx->ComputeSeq, (LONG)PreviousSeq);
    GfxVmidUnpin(Gfx, S->Vmid);
    GuardLog("gfx: compute IB 0x%llX x%lu dwords (%lu ibs) at VMID %lu refused, result %d",
             S->FirstGpuAddress, S->FirstSizeBytes / 4, S->NumIbs, S->Vmid, Result);
    if (!S->DirectDoorbell && !NT_SUCCESS(Gfx->Sequence.Fault)) return Gfx->Sequence.Fault;
    return Result == BC250_EBUSY ? STATUS_DEVICE_BUSY : STATUS_INVALID_PARAMETER;
}

// The compute job is on the ring: the VMID holds it on this ring, and the pin goes. Node 2 has no
// SubmitVmid of its own: the single-VMID predicate of node 0 is what that field answers.
static FORCEINLINE void GfxComputeVmidDone(_Inout_ BC250_GFX* Gfx, _In_ const GFX_SUBMIT* S)
{
    KIRQL irql;

    KeAcquireSpinLock(&Gfx->VmidLock, &irql);
    Bc250VmidSubmittedCompute(&Gfx->Vmid, S->Vmid, S->Seq, S->Identity != NULL ? S->Identity->ProcessId : 0);
    Bc250VmidEndSubmit(&Gfx->Vmid, S->Vmid);
    KeReleaseSpinLock(&Gfx->VmidLock, irql);
}

// SubmitIbsLocked for node 2, under ComputeRingLock (with GfxAccessAcquire on the fast path, or GartLock fallback).
// Always the VMID pool (ComputeGate holds VmidPoolGate) and always the flush on the ring (it holds RingVmFlushGate).
static NTSTATUS SubmitComputeIbsLocked(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_GFX* Gfx,
                                       _In_ struct amdgpu_device* Adev, ULONGLONG RootPhysical,
                                       _In_reads_(NumIbs) const BC250_GFX_IB_DESC* Ibs, ULONG NumIbs,
                                       _In_opt_ const BC250_GFX_SUBMIT_IDENTITY* Identity, BOOLEAN DirectDoorbell,
                                       _Out_ ULONG* Seq, _Out_opt_ ULONG* VmidUsed)
{
    struct bc250_gfx_ib shimIbs[BC250_GFX_SUBMIT_MAX_IBS];
    GFX_SUBMIT s;
    GFX_SUBMIT_VMID v;
    NTSTATUS status;
    ULONG previousSeq;
    LONG previousPending;
    long result;

    *Seq = 0;
    if (VmidUsed != NULL) *VmidUsed = 0;
    status = GfxComputeAdmit(Gfx, Adev, Ibs, NumIbs, DirectDoorbell);
    if (!NT_SUCCESS(status)) return status;
    status = GfxSubmitIbsConvert(Ibs, NumIbs, shimIbs);
    if (!NT_SUCCESS(status)) return status;
    s.Adev = Adev;
    s.Ring = &Adev->gfx.compute_ring[BC250_COMPUTE_RING_INDEX];
    s.Ibs = shimIbs;
    s.NumIbs = NumIbs;
    s.RootPhysical = RootPhysical;
    s.Identity = Identity;
    s.DirectDoorbell = DirectDoorbell;
    s.FirstGpuAddress = Ibs[0].GpuAddress;
    s.FirstSizeBytes = Ibs[0].SizeBytes;

    (void)GfxComputeFenceArrivedAccess(Device, (ULONG)InterlockedCompareExchange(&Gfx->ComputeSeq, 0, 0));
    if (!bc250_ring_has_space(s.Ring, s.Ring->funcs->align_mask + 1u)) return STATUS_DEVICE_BUSY;
    if (!DirectDoorbell)
    {
        status = GfxSubmitFencePage(Gfx, Adev, TRUE);
        if (!NT_SUCCESS(status)) return status;
    }
    s.Ring->track_rptr = true;
    s.FenceAddress = bc250_gfx_fence_addr(Adev, BC250_COMPUTE_FENCE_SLOT);
    if (s.FenceAddress == 0) return STATUS_INSUFFICIENT_RESOURCES;

    GfxComputeVmidTake(Gfx, Adev, RootPhysical, &v);
    status = GfxVmidRefusal(Gfx, &v, RootPhysical, "comp ");
    if (!NT_SUCCESS(status)) return status;
    s.Vmid = v.Decision.Vmid;
    s.ClaimGen = v.ClaimGen;
    s.Claim = v.Decision.Claim;
    if (s.Vmid == 0 || s.Vmid >= BC250_VMID_COUNT) return STATUS_INVALID_PARAMETER;   // the chooser never gives VMID 0
    GfxSubmitRootOnRing(Gfx, &s, &v.Decision, "compute ");

    GfxComputePublish(Gfx, &s, &previousSeq, &previousPending);
    GfxComputeLogJob(Gfx, &s);
    result = GfxComputeEmit(Device, Gfx, &s);
    if (result != 0 || (!DirectDoorbell && !NT_SUCCESS(Gfx->Sequence.Fault)))
        return GfxComputeRefused(Gfx, &s, previousSeq, previousPending, result);

    GfxComputeVmidDone(Gfx, &s);
    if (VmidUsed != NULL) *VmidUsed = s.Vmid;
    GfxSubmitJournal(Device, &s);
    if (Bc250LogFirst(InterlockedIncrement(&Gfx->ComputeSubmits), 4))
        GuardLog("gfx: compute queued seq%lu prior%lu vmid%lu claim%d", s.Seq, previousSeq, s.Vmid, s.Claim);
    *Seq = s.Seq;
    return STATUS_SUCCESS;
}

// GfxSubmitIbs for node 2: runs off GartLock under GfxAccessAcquire + ComputeRingLock, fully parallel with GFX ring.
NTSTATUS GfxSubmitComputeIbs(_Inout_ BC250_DEVICE* Device, ULONGLONG RootPhysical,
                             _In_reads_(NumIbs) const BC250_GFX_IB_DESC* Ibs, ULONG NumIbs,
                             _In_opt_ const BC250_GFX_SUBMIT_IDENTITY* Identity, _Out_ ULONG* Seq,
                             _Out_opt_ ULONG* VmidUsed)
{
    BC250_GFX* gfx;
    struct amdgpu_device* adev = NULL;
    void* previousBackend = NULL;
    BOOLEAN gartEnabled = FALSE;
    NTSTATUS status;
    ULONG vram, gtt;

    *Seq = 0;
    if (VmidUsed != NULL) *VmidUsed = 0;
    ProgressEnter(ProgressSiteGfxSubmit);

    gfx = GfxAccessAcquire(Device);
    if (gfx != NULL)
    {
        struct amdgpu_device* submitAdev =
            (struct amdgpu_device*)InterlockedCompareExchangePointer((PVOID*)&gfx->SubmitDevicePtr, NULL, NULL);
        if (Device->GpuMem != NULL && submitAdev != NULL && gfx->FencePage && gfx->VmidProbed)
        {
            ExAcquireFastMutex(&gfx->ComputeRingLock);
            status = SubmitComputeIbsLocked(Device, gfx, submitAdev, RootPhysical, Ibs, NumIbs, Identity,
                                            TRUE, Seq, VmidUsed);
            ExReleaseFastMutex(&gfx->ComputeRingLock);
            GfxAccessRelease(Device);
            ProgressExit(ProgressSiteGfxSubmit, (LONG)*Seq);
            return status;
        }
        GfxAccessRelease(Device);
    }

    ExAcquireFastMutex(&Device->GartLock);
    gfx = (BC250_GFX*)Device->Gfx;
    if (gfx == NULL || Device->GpuMem == NULL) status = STATUS_DEVICE_NOT_READY;
    else status = GartDevice(Device, &adev, &gartEnabled);
    if (NT_SUCCESS(status) && !gartEnabled) status = STATUS_INVALID_DEVICE_STATE;
    if (NT_SUCCESS(status))
    {
        ExAcquireFastMutex(&gfx->ComputeRingLock);
        previousBackend = adev->backend;
        adev->backend = &gfx->Sequence;
        SequenceBegin(&gfx->Sequence, Device, FALSE, NULL, 0);
        GpuMemBeginSequence(Device, NULL, 0);
        status = SubmitComputeIbsLocked(Device, gfx, adev, RootPhysical, Ibs, NumIbs, Identity, FALSE, Seq, VmidUsed);
        (void)GpuMemEndSequence(Device, &vram, &gtt);
        adev->backend = previousBackend;
        ExReleaseFastMutex(&gfx->ComputeRingLock);
    }
    ExReleaseFastMutex(&Device->GartLock);
    ProgressExit(ProgressSiteGfxSubmit, (LONG)*Seq);
    return status;
}

// Who ran at Vmid, for the reports that read a fault latch (ih.c) or a timeout (wddm.c): the tenant now, and the
// newest earlier tenant from the history. A latch names a VMID, not a job, and a latch read late can describe a
// VMID that was recycled since. Any IRQL up to DISPATCH_LEVEL; values are copied under VmidLock and logged after.
void GfxVmidReport(_In_ const BC250_DEVICE* Device, _In_z_ const char* Who, ULONG Vmid)
{
    BC250_GFX* gfx = GfxAccessAcquire(Device);
    BC250_VMID_TENANT live, before;
    int haveLive = 0, haveBefore = 0;
    KIRQL irql;

    RtlZeroMemory(&live, sizeof(live));
    RtlZeroMemory(&before, sizeof(before));
    if (gfx != NULL)
    {
        KeAcquireSpinLock(&gfx->VmidLock, &irql);
        Bc250VmidDescribe(&gfx->Vmid, &gfx->VmidHistory, Vmid, &live, &haveLive, &before, &haveBefore);
        KeReleaseSpinLock(&gfx->VmidLock, irql);
        GfxAccessRelease(Device);
    }
    if (haveLive)
        GuardLog("%s vmid %lu now: root 0x%llX pid %lu seq %lu-%lu", Who, Vmid, live.Root, live.Process,
                 live.FirstSeq, live.LastSeq);
    if (haveBefore)
        GuardLog("%s vmid %lu before: root 0x%llX pid %lu seq %lu-%lu", Who, Vmid, before.Root, before.Process,
                 before.FirstSeq, before.LastSeq);
    if (!haveLive && !haveBefore) GuardLog("%s vmid %lu: no tenant on record", Who, Vmid);
}

// For the wddm summary: the pool's gate, membership and counters. Zeros when the graphics state is gone.
void GfxVmidCounters(_In_ const BC250_DEVICE* Device, _Out_ BC250_GFX_VMID_COUNTERS* Counters)
{
    BC250_GFX* gfx = GfxAccessAcquire(Device);

    RtlZeroMemory(Counters, sizeof(*Counters));
    if (gfx == NULL) return;
    Counters->Gate = gfx->VmidPoolGate;
    Counters->Members = gfx->VmidMembers;
    Counters->Excluded = gfx->VmidExcluded;
    Counters->Claims = (ULONG)InterlockedCompareExchange(&gfx->VmidClaims, 0, 0);
    Counters->Reuses = (ULONG)InterlockedCompareExchange(&gfx->VmidReuses, 0, 0);
    Counters->Busy = (ULONG)InterlockedCompareExchange(&gfx->VmidBusy, 0, 0);
    Counters->RuleRefusals = (ULONG)InterlockedCompareExchange(&gfx->VmidRuleRefusals, 0, 0);
    Counters->Flushes = (ULONG)InterlockedCompareExchange(&gfx->VmidFlushes, 0, 0);
    Counters->FlushVmids = (ULONG)InterlockedCompareExchange(&gfx->VmidFlushVmids, 0, 0);
    Counters->RingFlushGate = gfx->RingVmFlushGate;
    Counters->RingFlushes = (ULONG)InterlockedCompareExchange(&gfx->RingVmFlushes, 0, 0);
    Counters->RingFlushSame = (ULONG)InterlockedCompareExchange(&gfx->RingVmFlushSame, 0, 0);
    Counters->RingFlushElideGate = gfx->RingVmFlushElideGate;
    Counters->RingFlushesElided = (ULONG)InterlockedCompareExchange(&gfx->RingVmFlushesElided, 0, 0);
    GfxAccessRelease(Device);
}

// ---- fences (E12 part C) ------------------------------------------------------------------------------------------------

static struct amdgpu_ring* FenceRing(_In_ struct amdgpu_device* Adev, ULONG Ring)
{
    if (Ring == BC250_FENCE_RING_GFX) return &Adev->gfx.gfx_ring[0];
    if (Ring >= BC250_FENCE_RING_COMPUTE0 && Ring < BC250_FENCE_RING_COMPUTE0 + 8) return &Adev->gfx.compute_ring[Ring - BC250_FENCE_RING_COMPUTE0];
    if (Ring == BC250_FENCE_RING_KIQ) return &Adev->gfx.kiq[0].ring;
    if (Ring >= BC250_FENCE_RING_SDMA0 && Ring < BC250_FENCE_RING_SDMA0 + 2) return &Adev->sdma.instance[Ring - BC250_FENCE_RING_SDMA0].ring;
    return NULL;
}

// Count fences on one ring, one after the other: emit (RELEASE_MEM, or two WRITE_DATA on the KIQ), ring the doorbell, poll
// the slot in GTT memory for the value. Whether an interrupt came with each is ih.c's to say (`ih state`).
// BD-167: the fence/IB_AT escape takes the caller's Vmid and RootPhysical and submits an IB on a chosen ring; it
// is a raw submit primitive with no release consumer and no bring-up caller, so it is compiled only into the lab
// flavour. The shared submit machinery it calls (FenceRing, GfxSubmitIbs, SubmitIbsLocked) stays in every build.
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
void GfxFenceEscape(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_ESCAPE_FENCE* Data)
{
    BC250_GFX* gfx;
    struct amdgpu_device* adev = NULL;
    struct amdgpu_ring* ring = NULL;
    void* previousBackend = NULL;
    BOOLEAN gartEnabled = FALSE;
    NTSTATUS status = STATUS_SUCCESS;
    LARGE_INTEGER frequency, start;
    ULONG i, waited, vram, gtt, flags = Data->Interrupt == BC250_FENCE_MODE_INTERRUPT ? AMDGPU_FENCE_FLAG_INT : 0;
    BOOLEAN sdma = Data->Ring >= BC250_FENCE_RING_SDMA0;
    // ADR 0008 stage D: SDMA0 specifically, not "any SDMA ring" - node 1 only ever touches instance 0,
    // so only this ring's escape traffic needs Sdma0RingLock.
    BOOLEAN sdma0 = Data->Ring == BC250_FENCE_RING_SDMA0;
    BOOLEAN dispatch = Data->Interrupt == BC250_FENCE_MODE_DISPATCH;
    BOOLEAN compute = Data->Ring >= BC250_FENCE_RING_COMPUTE0 && Data->Ring < BC250_FENCE_RING_COMPUTE0 + 8;
    BOOLEAN ib = Data->Interrupt == BC250_FENCE_MODE_IB;            // the driver's own ring-test IB, VMID 0
    BOOLEAN ibAt = Data->Interrupt == BC250_FENCE_MODE_IB_AT;       // the caller's IB, through GfxSubmitIbs
    ULONG slot = sdma ? 2 + (Data->Ring - BC250_FENCE_RING_SDMA0) : Data->Ring;     // SDMA slots 0 and 1 are the ring tests'
    // Acquired and released under the same "if (sdma0)" each time (two call sites below), so the two are always
    // paired at run time; the initializer is only to satisfy /W4's flow analysis, which does not correlate two
    // separate "if" statements testing the same variable.
    KIRQL sdmaIrql = PASSIVE_LEVEL;
    long result = 0;

    Data->Version = BC250_KMD_VERSION;
    Data->Result = 0;
    Data->FaultOffset = 0;
    Data->Completed = 0;
    Data->DoorbellCount = 0;
    Data->LastSeq = 0;
    Data->LastValue = 0;
    Data->Microseconds = 0;
    Data->SlowestMicroseconds = 0;
    Data->DispatchCheck = 0;
    Data->DispatchBadOffset = 0;
    Data->IbFetched = 0;
    Data->Seq = 0;
    Data->Padding = 0;
    KeQueryPerformanceCounter(&frequency);

    ExAcquireFastMutex(&Device->GartLock);
    gfx = (BC250_GFX*)Device->Gfx;
    if (gfx == NULL || Device->GpuMem == NULL) status = STATUS_DEVICE_NOT_READY;
    else if (Data->Count == 0 || Data->Count > BC250_FENCE_MAX_COUNT) status = STATUS_INVALID_PARAMETER;
    else if (Data->Interrupt > BC250_FENCE_MODE_IB_AT || (Data->Interrupt == BC250_FENCE_MODE_RING_TEST && !sdma)) status = STATUS_INVALID_PARAMETER;
    else if (dispatch && (!compute || Data->Count > BC250_DISPATCH_MAX_GROUPS)) status = STATUS_INVALID_PARAMETER;
    // Both IB modes are one submission on the gfx ring: the ring because that is the only one bc250_gfx_emit_ib()
    // emits for, one because the ring holds eight unanswered submissions and nothing here reads the read pointer.
    else if ((ib || ibAt) && (Data->Ring != BC250_FENCE_RING_GFX || Data->Count != 1)) status = STATUS_INVALID_PARAMETER;
    // An explicit VMID 0..15 only: BC250_VMID_AUTO is the WDDM path's, never the escape's (KMD214).
    else if (ibAt && (Data->Dwords == 0 || Data->Dwords > BC250_FENCE_IB_MAX_DWORDS || (Data->IbAddress & 3) != 0 ||
                      Data->Vmid >= BC250_VMID_COUNT ||
                      (Data->RootPhysical & (AMDGPU_GPU_PAGE_SIZE - 1)) != 0)) status = STATUS_INVALID_PARAMETER;
    else if (gfx->Failed || !gfx->SetUp || gfx->StagesDone < (ULONG)(sdma ? BC250_GFX_STAGE_SDMA : BC250_GFX_STAGE_CP)) status = STATUS_INVALID_DEVICE_STATE;
    if (NT_SUCCESS(status)) status = GartDevice(Device, &adev, &gartEnabled);
    if (NT_SUCCESS(status) && !gartEnabled) status = STATUS_INVALID_DEVICE_STATE;
    if (NT_SUCCESS(status) && (ring = FenceRing(adev, Data->Ring)) == NULL) status = STATUS_INVALID_PARAMETER;
    if (NT_SUCCESS(status))
    {
        BOOLEAN lockGfxRing = (Data->Ring == BC250_FENCE_RING_GFX);
        BOOLEAN lockComputeRing = (Data->Ring == BC250_FENCE_RING_COMPUTE0 + BC250_COMPUTE_RING_INDEX);
        if (lockGfxRing) ExAcquireFastMutex(&gfx->GfxRingLock);
        if (lockComputeRing) ExAcquireFastMutex(&gfx->ComputeRingLock);
        previousBackend = adev->backend;
        adev->backend = &gfx->Sequence;
        SequenceBegin(&gfx->Sequence, Device, FALSE, NULL, 0);
        GpuMemBeginSequence(Device, NULL, 0);
        if (sdma && !gfx->SdmaFencePage)
        {
            result = bc250_sdma_fence_page_alloc(adev);
            if (result == 0) gfx->SdmaFencePage = TRUE; else status = STATUS_INSUFFICIENT_RESOURCES;
        }
        if (!sdma && !gfx->FencePage)
        {
            result = bc250_gfx_fence_page_alloc(adev);
            if (result == 0) gfx->FencePage = TRUE; else status = STATUS_INSUFFICIENT_RESOURCES;
        }
        // The page the driver builds its own IB in. Like the fence page it belongs to this sequence, so gpumem.c gives
        // it back with everything else at the FINI; unlike it, nothing but this mode ever asks for it.
        if (NT_SUCCESS(status) && ib && !gfx->IbPage)
        {
            result = bc250_gfx_ib_page_alloc(adev);
            if (result == 0) gfx->IbPage = TRUE; else status = STATUS_INSUFFICIENT_RESOURCES;
        }
        // Before the dispatch's reseed: a refused call must leave the destination as the pending dispatch may still fill it.
        if (NT_SUCCESS(status) && gfx->RingOwes[Data->Ring] != 0)
        {
            ULONG owedSlot = gfx->RingOwesSlot[Data->Ring];
            ULONG now = (ULONG)(sdma ? bc250_sdma_fence_read(adev, owedSlot) : bc250_gfx_fence_read(adev, owedSlot));

            if (now == gfx->RingOwes[Data->Ring]) gfx->RingOwes[Data->Ring] = 0;        // late, but it came
            else
            {
                Data->LastSeq = gfx->RingOwes[Data->Ring];
                Data->LastValue = now;
                result = -16;
                status = STATUS_DEVICE_BUSY;
            }
        }
        if (NT_SUCCESS(status) && dispatch)
        {
            // Its own two allocations (the shader, 256-byte aligned, and the destination), seeded again before every run.
            result = bc250_gfx_dispatch_setup(adev);
            if (result == 0) { gfx->Dispatch = TRUE; result = bc250_gfx_dispatch_reseed(adev); }
            if (result != 0) status = STATUS_INSUFFICIENT_RESOURCES;
        }
        start = KeQueryPerformanceCounter(NULL);
        if (NT_SUCCESS(status) && dispatch)
        {
            // The M6 exit criterion: ACQUIRE_MEM, libdrm's 18 packets, a partial flush and a fence, straight into the
            // compute ring; then the destination is read back, the part behind the last workgroup included.
            ULONG seq = (ULONG)InterlockedIncrement(&gfx->FenceSeq);
            u64 address = bc250_gfx_fence_addr(adev, slot);
            u32 bad = 0;

            if (address == 0) result = -62;
            else result = bc250_gfx_dispatch_memset(ring, BC250_DISPATCH_FILL, Data->Count, address, seq, AMDGPU_FENCE_FLAG_INT);
            if (result == 0 && NT_SUCCESS(gfx->Sequence.Fault))
            {
                Data->LastSeq = seq;
                for (waited = 0; waited < BC250_FENCE_TIMEOUT_US; waited += 10)
                {
                    Data->LastValue = (unsigned long)bc250_gfx_fence_read(adev, slot);
                    if (Data->LastValue == seq) break;
                    KeStallExecutionProcessor(10);
                }
                if (Data->LastValue != seq) { result = -62; gfx->RingOwes[Data->Ring] = seq; gfx->RingOwesSlot[Data->Ring] = slot; }
                // Read back even after a timeout: "nothing written" and "written, no fence" are different failures.
                Data->DispatchCheck = bc250_gfx_dispatch_check(adev, BC250_DISPATCH_FILL, Data->Count, &bad);
                Data->DispatchBadOffset = bad;
                if (result == 0 && Data->DispatchCheck == 0) Data->Completed = 1;
                else if (result == 0) result = Data->DispatchCheck;
            }
            GuardLog("gfx: dispatch %u groups, shader 0x%llX, destination 0x%llX, check %d at 0x%X", Data->Count,
                     bc250_gfx_dispatch_shader_addr(adev), bc250_gfx_dispatch_dst_addr(adev), Data->DispatchCheck, Data->DispatchBadOffset);
        }
        if (NT_SUCCESS(status) && ib)
        {
            // Stage C step C3: the ring test as an indirect buffer, at VMID 0, straight through the shim - the same
            // alloc, emit, commit and poll the modes above use, with one PACKET3_INDIRECT_BUFFER in front of the
            // fence. None of GfxSubmitIbs's policy is involved, so this runs before EnableGpuSubmit is ever opened and
            // before stage 8: what it asks is only whether the CP fetches a buffer it was pointed at.
            ULONG seq = (ULONG)InterlockedIncrement(&gfx->FenceSeq);
            u64 address = bc250_gfx_fence_addr(adev, slot);
            u32 dwords = 0;

            result = bc250_gfx_ib_ring_test_build(adev, &dwords);
            // Every one of these is the driver's, not the caller's, so they are reported as the driver set them and
            // not as they arrived: this mode takes no input at all.
            Data->IbAddress = bc250_gfx_ib_addr(adev);
            Data->Dwords = dwords;
            Data->Vmid = 0;
            Data->RootPhysical = 0;
            if (result == 0 && (address == 0 || Data->IbAddress == 0)) result = -62;
            if (result == 0)
            {
                result = bc250_gfx_submit_ib(&adev->gfx.gfx_ring[0], Data->IbAddress, dwords, 0, address, seq,
                                             AMDGPU_FENCE_FLAG_INT);
                Bc250RingCtxClear(&gfx->GfxFlushState);
            }
            if (result == 0 && NT_SUCCESS(gfx->Sequence.Fault))
            {
                Data->LastSeq = seq;
                Data->Seq = seq;
                for (waited = 0; waited < BC250_FENCE_TIMEOUT_US; waited += 10)
                {
                    Data->LastValue = (unsigned long)bc250_gfx_fence_read(adev, slot);
                    if (Data->LastValue == seq) break;
                    KeStallExecutionProcessor(10);
                }
                if (Data->LastValue != seq) { result = -62; gfx->RingOwes[Data->Ring] = seq; gfx->RingOwesSlot[Data->Ring] = slot; }
                // Read back after a timeout as well: "the fence never came" and "the fence came but the CP never read
                // the buffer" are different failures and want different next steps.
                Data->IbFetched = (bc250_gfx_ib_ring_test_result(adev) == 0) ? 1 : 0;
                if (result == 0 && Data->IbFetched) Data->Completed = 1;
                else if (result == 0) result = -5;      // the fence arrived, the scratch register did not take the IB
            }
            GuardLog("gfx: IB 0x%llX x%lu dwords at VMID 0: fetched %lu, fence 0x%lX/0x%lX, result %d", Data->IbAddress,
                     Data->Dwords, Data->IbFetched, Data->LastValue, Data->LastSeq, result);
        }
        if (NT_SUCCESS(status) && ibAt)
        {
            // Steps C4 and C6: the caller's buffer through the path wddm.c will use, with GfxSubmitIbs's policy in
            // full - the gate, stage 8, the VMID root and exclusive diagnostic rule - and then a bounded wait, which is
            // the one thing a DDI must not do. The lock and the sequence are already ours, so the inner call is the
            // one that runs; GfxSubmitIbs itself would deadlock on GartLock here.
            ULONG seq = 0;
            BC250_GFX_IB_DESC ibDesc;
            ibDesc.GpuAddress = Data->IbAddress;
            ibDesc.SizeBytes = Data->Dwords * 4u;

            // No identity: the IB_AT escape has no WDDM context and no OS fence, so it writes no
            // BC250_PJ_GFX_SUBMIT record (KMD193). GfxRingLock is held above when Data->Ring == BC250_FENCE_RING_GFX.
            status = SubmitIbsLocked(Device, gfx, adev, Data->Vmid, Data->RootPhysical, &ibDesc, 1u, NULL, FALSE,
                                     &seq, NULL);
            if (NT_SUCCESS(status))
            {
                Data->LastSeq = seq;
                Data->Seq = seq;
                for (waited = 0; waited < BC250_SUBMIT_POLL_US; waited += 10)
                {
                    if (GfxFenceArrived(Device, seq)) break;
                    KeStallExecutionProcessor(10);
                }
                Data->LastValue = (unsigned long)bc250_gfx_fence_read(adev, BC250_SUBMIT_FENCE_SLOT);
                if (Data->LastValue == seq) Data->Completed = 1;
                else result = -62;      // the submission stands; the next one is refused until its value arrives
            }
            GuardLog("gfx: IB 0x%llX x%lu dwords at VMID %lu, root 0x%llX -> 0x%08X, fence 0x%lX/0x%lX", Data->IbAddress,
                     Data->Dwords, Data->Vmid, Data->RootPhysical, status, Data->LastValue, Data->LastSeq);
        }
        if (NT_SUCCESS(status) && Data->Interrupt == BC250_FENCE_MODE_RING_TEST)
        {
            // sdma_v5_0_ring_test_ring(): one WRITE_LINEAR of 0xDEADBEEF into the engine's scratch slot, polled by the shim.
            // Sdma0RingLock: unlike StageSdma's own ring-test calls (bring-up only, before node 1 can ever be
            // ready), this escape is reachable at any time after stage 7, so it can race a node-1 submission.
            // Review 23 MUST-FIX: only the push (bc250_sdma_ring_test_submit) goes under the lock, narrowly, the
            // same way the signal_fence/copy_test call sites below already do it - the original single call
            // held the lock across bc250_sdma_ring_test's own internal poll too, up to adev->usec_timeout
            // (100 ms) of KeStallExecutionProcessor at DISPATCH_LEVEL, far longer than a spinlock should ever
            // be held and inconsistent with this file's own pattern two call sites down.
            if (sdma0)
            {
                volatile u32* slotCpu = NULL;

                KeAcquireSpinLock(&gfx->Sdma0RingLock, &sdmaIrql);
                result = bc250_sdma_ring_test_submit(ring, &slotCpu);
                KeReleaseSpinLock(&gfx->Sdma0RingLock, sdmaIrql);
                if (result == 0) result = bc250_sdma_ring_test_wait(adev, slotCpu);
            }
            else result = bc250_sdma_ring_test(ring);
            Data->LastSeq = 0xDEADBEEF;
            Data->LastValue = (unsigned long)bc250_sdma_fence_read(adev, Data->Ring - BC250_FENCE_RING_SDMA0);
            if (result == 0) Data->Completed = 1;
            else { gfx->RingOwes[Data->Ring] = 0xDEADBEEF; gfx->RingOwesSlot[Data->Ring] = Data->Ring - BC250_FENCE_RING_SDMA0; }
        }
        for (i = 0; NT_SUCCESS(status) && !dispatch && !ib && !ibAt && Data->Interrupt != BC250_FENCE_MODE_RING_TEST && i < Data->Count; i++)
        {
            LARGE_INTEGER one = KeQueryPerformanceCounter(NULL);
            ULONG seq = (ULONG)InterlockedIncrement(&gfx->FenceSeq), took;
            u64 address = sdma ? bc250_sdma_fence_addr(adev, slot) : bc250_gfx_fence_addr(adev, slot);

            // The whole call holds GartLock and stalls: a run of slow fences ends here, not after Count timeouts.
            if (address == 0 || Microseconds(start, frequency) > BC250_FENCE_BUDGET_US) { result = -62; break; }
            if (sdma0) KeAcquireSpinLock(&gfx->Sdma0RingLock, &sdmaIrql);
            result = sdma ? bc250_sdma_signal_fence(ring, address, seq, flags) : bc250_gfx_signal_fence(ring, address, seq, flags);
            if (sdma0) KeReleaseSpinLock(&gfx->Sdma0RingLock, sdmaIrql);
            if (result != 0 || !NT_SUCCESS(gfx->Sequence.Fault)) break;
            Data->LastSeq = seq;
            for (waited = 0; waited < BC250_FENCE_TIMEOUT_US; waited += 10)
            {
                Data->LastValue = (unsigned long)(sdma ? bc250_sdma_fence_read(adev, slot) : bc250_gfx_fence_read(adev, slot));
                if (Data->LastValue == seq) break;
                KeStallExecutionProcessor(10);
            }
            if (Data->LastValue != seq) { result = -62; gfx->RingOwes[Data->Ring] = seq; gfx->RingOwesSlot[Data->Ring] = slot; break; }
            Data->Completed++;
            took = Microseconds(one, frequency);
            if (took > Data->SlowestMicroseconds) Data->SlowestMicroseconds = took;
        }
        Data->Microseconds = Microseconds(start, frequency);
        if (NT_SUCCESS(status)) status = gfx->Sequence.Fault;
        Data->FaultOffset = gfx->Sequence.FaultOffset;
        Data->DoorbellCount = GpuMemEndSequence(Device, &vram, &gtt);
        adev->backend = previousBackend;
        if (lockComputeRing) ExReleaseFastMutex(&gfx->ComputeRingLock);
        if (lockGfxRing) ExReleaseFastMutex(&gfx->GfxRingLock);
    }
    GuardLog("gfx: fence ring %u x%u int %u -> 0x%08X, result %d, %u completed, last 0x%X/0x%X, %u us", Data->Ring, Data->Count,
             Data->Interrupt, status, result, Data->Completed, Data->LastValue, Data->LastSeq, Data->Microseconds);
    ExReleaseFastMutex(&Device->GartLock);

    Data->Result = result;
    Data->NtStatus = (unsigned long)status;
    Data->Status = (NT_SUCCESS(status) && result == 0) ? BC250_ESCAPE_STATUS_DONE : BC250_ESCAPE_STATUS_REFUSED;
}
#endif /* AMDGPU_WDDM_LAB_FLAVOUR (GfxFenceEscape) */

// ---- ADR 0013: the SDMA copy/fill positive control (BC250_ESCAPE_RUN_SDMACOPY) -----------------------------------------
//
// One linear copy and one constant fill on SDMA0, checked by the CPU, that never goes near the WDDM table - the
// positive control ADR 0013 asks for before BuildPagingBuffer is written. The source is seeded by the CPU with a
// counting pattern first (byte i = i & 0xFF, wrapping every 256 bytes), not left at whatever a previous call left
// behind or at zero: bc250_sdma_copy_test()'s own SDMA_OP_CONST_FILL packet then overwrites it with
// BC250_SDMACOPY_PATTERN before the copy runs, so a fill that silently did not execute leaves this byte-varying
// content for the copy to move instead of the flat pattern - which the comparison below catches and a check
// against "not zero" or "not the CPU seed" would not. The destination is poisoned to a third value first
// (0xEE, neither the seed nor the pattern), so "nothing ran at all" fails the comparison exactly as a real
// mismatch would. What the escape actually asks: does SDMA0 execute both packets, in that order, and does the
// copy really move what the fill wrote.

// gpumem.c's VRAM pool can only ever hand out addresses inside the top of the carve-out (BC250_GPUMEM_POOL_BELOW/
// _LENGTH, both well inside Device->VramMcBase/VramLength); checked again here rather than trusted by
// construction, the same doubled check vram.c's Access() makes against MmGetPhysicalMemoryRanges() for its own
// writes. Allocates once and keeps the two regions for later calls; TearDown() gives them back with everything
// else, not this function, so that a second call need not pay for the allocation again.
static NTSTATUS SdmaCopyAllocateRegions(_Inout_ BC250_GFX* Gfx, _In_ struct amdgpu_device* Adev, _In_ const BC250_DEVICE* Device)
{
    int r;

    if (Gfx->SdmaCopyRegions) return STATUS_SUCCESS;
    r = bc250_sdma_copy_regions_alloc(Adev, BC250_SDMACOPY_MAX_BYTES, &Gfx->SdmaCopySrc, &Gfx->SdmaCopyDst);
    if (r != 0) return STATUS_INSUFFICIENT_RESOURCES;
    if (Gfx->SdmaCopySrc.mc < Device->VramMcBase || Gfx->SdmaCopySrc.mc + BC250_SDMACOPY_MAX_BYTES > Device->VramMcBase + Device->VramLength ||
        Gfx->SdmaCopyDst.mc < Device->VramMcBase || Gfx->SdmaCopyDst.mc + BC250_SDMACOPY_MAX_BYTES > Device->VramMcBase + Device->VramLength)
    {
        bc250_sdma_copy_regions_free(Adev, &Gfx->SdmaCopySrc, &Gfx->SdmaCopyDst);
        return STATUS_ACCESS_DENIED;
    }
    Gfx->SdmaCopyRegions = TRUE;
    return STATUS_SUCCESS;
}

// The same AMD fill/copy emitters as the direct-ring control, in retained GTT.
// Call only after the prior owed fence has arrived, before overwriting its IB.
static NTSTATUS SdmaCopyBuildIb(BC250_GFX* Gfx, struct amdgpu_device* Adev, ULONG Bytes, ULONG* Dwords)
{
    u32* words;
    unsigned int fillDw=0, copyDw=0, length, capacity;
    int result;
    *Dwords=0;
    if (Gfx->SdmaCopyIb.size==0) {
        result=bc250_shim_mem_alloc(Adev,BC250_MEM_GTT,4*PAGE_SIZE,PAGE_SIZE,&Gfx->SdmaCopyIb);
        if (result!=0) return STATUS_INSUFFICIENT_RESOURCES;
    }
    if (!Gfx->SdmaCopyIb.cpu || Gfx->SdmaCopyIb.size<PAGE_SIZE || (Gfx->SdmaCopyIb.mc & 31u)!=0)
        return STATUS_INVALID_DEVICE_STATE;
    words=(u32*)Gfx->SdmaCopyIb.cpu;
    capacity=Gfx->SdmaCopyIb.size/sizeof(*words);
    result=bc250_sdma_paging_fill(Adev,words,capacity,Gfx->SdmaCopySrc.mc,
                                 BC250_SDMACOPY_PATTERN,Bytes,&fillDw);
    if (result!=BC250_SDMA_PAGING_OK) return STATUS_INVALID_BUFFER_SIZE;
    result=bc250_sdma_paging_copy(Adev,words+fillDw,capacity-fillDw,
                                 Gfx->SdmaCopySrc.mc,Gfx->SdmaCopyDst.mc,Bytes,&copyDw);
    if (result!=BC250_SDMA_PAGING_OK) return STATUS_INVALID_BUFFER_SIZE;
    length=fillDw+copyDw;
    // AMD sdma_v5_0_ring_pad_ib: pad payload to8DWORD, using ordinary NOPs.
    if (((length+7u)&~7u)>capacity) return STATUS_INVALID_BUFFER_SIZE;
    while (length & 7u) words[length++]=bc250_sdma_ring_funcs()->nop;
    KeMemoryBarrier();
    *Dwords=length;
    GuardLog("gfx: sdmaib buffer 0x%llX length %lu DWORD VMID0 CSA0",Gfx->SdmaCopyIb.mc,*Dwords);
    return STATUS_SUCCESS;
}

void SdmaCopyEscape(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_ESCAPE_SDMACOPY* Data)
{
    BC250_GFX* gfx;
    struct amdgpu_device* adev = NULL;
    struct amdgpu_ring* ring = NULL;
    void* previousBackend = NULL;
    BOOLEAN gartEnabled = FALSE;
    NTSTATUS status = STATUS_SUCCESS;
    LARGE_INTEGER frequency, start = { 0 };
    ULONG bytes, i, waited, vram, gtt;
    u32 seq = 0;
    KIRQL sdmaIrql;
    long result = 0;
    ULONG ibDwords = 0;
    BOOLEAN indirect = Data->Command == BC250_ESCAPE_RUN_SDMAIB;

    Data->Version = BC250_KMD_VERSION;
    Data->Result = 0;
    Data->FaultOffset = 0;
    Data->BytesCompared = 0;
    Data->Matched = 0;
    Data->FirstMismatchOffset = 0;
    Data->FirstMismatchGot = 0;
    Data->FirstMismatchWant = 0;
    Data->LastSeq = 0;
    Data->LastValue = 0;
    Data->Microseconds = 0;
    Data->Padding = 0;
    Data->SrcMc = 0;
    Data->DstMc = 0;
    KeQueryPerformanceCounter(&frequency);

    bytes = (Data->Bytes == 0) ? BC250_SDMACOPY_DEFAULT_BYTES : Data->Bytes;

    ExAcquireFastMutex(&Device->GartLock);
    gfx = (BC250_GFX*)Device->Gfx;
    if (gfx == NULL || Device->GpuMem == NULL) status = STATUS_DEVICE_NOT_READY;
    else if (bytes > BC250_SDMACOPY_MAX_BYTES) status = STATUS_INVALID_PARAMETER;
    // The CPU seed and read-back below are raw VRAM writes/reads of the kind vram.c's EnableVramWrite gate already
    // exists for, not the bring-up's own buffers that the gates below cover.
    else if (!Device->VramWriteEnabled) status = STATUS_ACCESS_DENIED;
    // The same stage the SDMA ring test needs (this file's BC250_FENCE_MODE_RING_TEST arm, above): stage 7 done,
    // nothing failed. Not stage 8 (EnableIh): the fence here carries no interrupt bit and is polled in memory
    // exactly as the ring test's own scratch dword is, so the IH ring is not part of what this needs.
    else if (gfx->Failed || !gfx->SetUp || gfx->StagesDone < (ULONG)BC250_GFX_STAGE_SDMA) status = STATUS_INVALID_DEVICE_STATE;
    if (NT_SUCCESS(status)) status = GartDevice(Device, &adev, &gartEnabled);
    if (NT_SUCCESS(status) && !gartEnabled) status = STATUS_INVALID_DEVICE_STATE;
    if (NT_SUCCESS(status) && (ring = FenceRing(adev, BC250_FENCE_RING_SDMA0)) == NULL) status = STATUS_INVALID_PARAMETER;
    if (NT_SUCCESS(status))
    {
        previousBackend = adev->backend;
        adev->backend = &gfx->Sequence;
        SequenceBegin(&gfx->Sequence, Device, FALSE, NULL, 0);
        GpuMemBeginSequence(Device, NULL, 0);

        if (!gfx->SdmaFencePage)
        {
            result = bc250_sdma_fence_page_alloc(adev);
            if (result == 0) gfx->SdmaFencePage = TRUE; else status = STATUS_INSUFFICIENT_RESOURCES;
        }
        // As GfxFenceEscape checks before every ring's next submission: a fence this ring still owes from an
        // earlier timed-out call must be seen before a new one is sent, or a late arrival could be read as this
        // call's own.
        if (NT_SUCCESS(status) && gfx->RingOwes[BC250_FENCE_RING_SDMA0] != 0)
        {
            ULONG owedSlot = gfx->RingOwesSlot[BC250_FENCE_RING_SDMA0];
            ULONG now = (ULONG)bc250_sdma_fence_read(adev, owedSlot);

            if (now == gfx->RingOwes[BC250_FENCE_RING_SDMA0]) gfx->RingOwes[BC250_FENCE_RING_SDMA0] = 0;
            else { result = -16; status = STATUS_DEVICE_BUSY; }
        }
        if (NT_SUCCESS(status)) status = SdmaCopyAllocateRegions(gfx, adev, Device);
        if (NT_SUCCESS(status) && indirect) status = SdmaCopyBuildIb(gfx, adev, bytes, &ibDwords);

        if (NT_SUCCESS(status))
        {
            u64 fenceAddr = bc250_sdma_fence_addr(adev, 2);       // slot 2: the first fence slot (0, 1 are the ring tests')

            Data->SrcMc = gfx->SdmaCopySrc.mc;
            Data->DstMc = gfx->SdmaCopyDst.mc;
            if (fenceAddr == 0) { result = -62; status = STATUS_INSUFFICIENT_RESOURCES; }
            else
            {
                UCHAR* src = (UCHAR*)gfx->SdmaCopySrc.cpu;
                UCHAR* dst = (UCHAR*)gfx->SdmaCopyDst.cpu;

                for (i = 0; i < bytes; i++) WRITE_REGISTER_UCHAR(&src[i], (UCHAR)(i & 0xFFu));
                for (i = 0; i < bytes; i++) WRITE_REGISTER_UCHAR(&dst[i], 0xEEu);

                start = KeQueryPerformanceCounter(NULL);
                seq = (ULONG)InterlockedIncrement(&gfx->FenceSeq);
                // Sdma0RingLock: this escape always names BC250_FENCE_RING_SDMA0 (FenceRing() call above), the
                // same physical ring node 1 submits to (design note section 4).
                KeAcquireSpinLock(&gfx->Sdma0RingLock, &sdmaIrql);
                if (indirect)
                    result = bc250_sdma_submit_ib(ring, gfx->SdmaCopyIb.mc, ibDwords, 0, 0, fenceAddr, seq, 0);
                else result = bc250_sdma_copy_test(ring, gfx->SdmaCopySrc.mc, gfx->SdmaCopyDst.mc, bytes,
                                              BC250_SDMACOPY_PATTERN, fenceAddr, seq, 0);
                KeReleaseSpinLock(&gfx->Sdma0RingLock, sdmaIrql);
                if (result == 0 && NT_SUCCESS(gfx->Sequence.Fault))
                {
                    Data->LastSeq = seq;
                    for (waited = 0; waited < BC250_FENCE_TIMEOUT_US; waited += 10)
                    {
                        Data->LastValue = (unsigned long)bc250_sdma_fence_read(adev, 2);
                        if (Data->LastValue == seq) break;
                        KeStallExecutionProcessor(10);
                    }
                    if (Data->LastValue != seq)
                    {
                        result = -62;
                        gfx->RingOwes[BC250_FENCE_RING_SDMA0] = seq;
                        gfx->RingOwesSlot[BC250_FENCE_RING_SDMA0] = 2;
                    }
                }
                Data->Microseconds = Microseconds(start, frequency);

                // Read back and compare whatever the fence says, timeout included: "the copy never ran" and "the
                // copy ran and moved the wrong bytes" are different failures and want different next steps, as the
                // dispatch and IB modes of GfxFenceEscape already read back after a timeout.
                Data->BytesCompared = bytes;
                Data->Matched = 1;
                for (i = 0; i < bytes; i++)
                {
                    UCHAR got = READ_REGISTER_UCHAR(&dst[i]);
                    if (got != (UCHAR)(BC250_SDMACOPY_PATTERN & 0xFFu))
                    {
                        Data->Matched = 0;
                        Data->FirstMismatchOffset = i;
                        Data->FirstMismatchGot = got;
                        Data->FirstMismatchWant = BC250_SDMACOPY_PATTERN & 0xFFu;
                        break;
                    }
                }
                if (result == 0 && !Data->Matched) result = -5;       // the fence arrived, the destination did not
            }
        }
        if (NT_SUCCESS(status)) status = gfx->Sequence.Fault;
        Data->FaultOffset = gfx->Sequence.FaultOffset;
        (void)GpuMemEndSequence(Device, &vram, &gtt);
        adev->backend = previousBackend;
    }
    GuardLog("gfx: %s %lu bytes -> 0x%08X, result %d, matched %lu, first mismatch at 0x%lX (got 0x%02lX want 0x%02lX), %lu us",
             indirect ? "sdmaib" : "sdmacopy", bytes, status, result, Data->Matched, Data->FirstMismatchOffset, Data->FirstMismatchGot, Data->FirstMismatchWant, Data->Microseconds);
    ExReleaseFastMutex(&Device->GartLock);

    Data->Result = result;
    Data->NtStatus = (unsigned long)status;
    Data->Status = (NT_SUCCESS(status) && result == 0) ? BC250_ESCAPE_STATUS_DONE : BC250_ESCAPE_STATUS_REFUSED;
}

// Private pre-publication control. All backing is retained by BC250_GFX until
// engine retirement. VA deliberately differs from both GART MC and physical PA.
// Linux amdgpu_sdma_get_csa_mc_addr uses64bytes per engine. Map a zeroed full
// page for this SDMA0 CSA rather than assuming CSA0 is valid for nonzero VMID.

// Pre-publication positive control: change BOTH PTE mappings on the GPU after
// building the native copy, then execute the unchanged IB in VMID2. Backing
// belongs to this startup owner through the real fence, including timeout.
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
static NTSTATUS SdmaPteStartupControl(BC250_DEVICE* Device,BC250_GFX* gfx,
    struct amdgpu_device* adev,struct amdgpu_ring* ring,u64* tables,u64 rootPhys)
{
    const u64 baseVa=0x40000000ull,dmaVa=0x40004000ull;
    UCHAR* sourceA=(UCHAR*)gfx->SdmaCopySrc.cpu;
    UCHAR* sourceB=(UCHAR*)gfx->SdmaVaData.cpu;
    UCHAR* oldDestination=sourceB+PAGE_SIZE;
    UCHAR* destination=(UCHAR*)gfx->SdmaCopyDst.cpu;
    u64 sourcePhys=amdgpu_gmc_vram_mc2pa(adev,gfx->SdmaCopySrc.mc);
    u64 destinationPhys=amdgpu_gmc_vram_mc2pa(adev,gfx->SdmaCopyDst.mc);
    u64 systemPhys=(u64)Bc250LegacyDmaAddress(sourceB);
    u64 marker=bc250_sdma_fence_addr(adev,BC250_PAGING_MARKER_SLOT);
    u64 fence=bc250_sdma_fence_addr(adev,2);
    unsigned trial,i,words,length,seq,arrived,waited;
    u32 prelude[64];
    NTSTATUS status=STATUS_SUCCESS;
    KIRQL irql;
    int result;
    (void)Device;
    if(gfx->SdmaCopyIb.size<4*PAGE_SIZE || !marker || !fence)return STATUS_INVALID_DEVICE_STATE;
    for(i=0;i<4;i++) {
        u64 physical=(u64)Bc250LegacyDmaAddress((UCHAR*)gfx->SdmaCopyIb.cpu+i*PAGE_SIZE);
        WRITE_REGISTER_ULONG64(&tables[3*512+4+i],physical|bc250_pte_vm_flags(1,1,1,1));
    }
    for(trial=0;trial<3;trial++) {
        struct bc250_sdma_virtual_ptes built;
        u64 entries[2];
        unsigned sourceOffset=trial==2?8u:0u,destinationOffset=trial==1?8u:0u;
        for(i=0;i<PAGE_SIZE;i++) {
            WRITE_REGISTER_UCHAR(sourceA+i,(UCHAR)(i^0x5Au));
            sourceB[i]=(UCHAR)(i^0xC3u);
            WRITE_REGISTER_UCHAR(destination+i,(UCHAR)((i*13u)^0x39u));
        }
        RtlFillMemory(oldDestination,PAGE_SIZE,0xEE);
        // Old identities deliberately differ from the later GPU update.
        WRITE_REGISTER_ULONG64(&tables[3*512],sourcePhys|bc250_pte_vm_flags(1,1,0,0));
        WRITE_REGISTER_ULONG64(&tables[3*512+1],(systemPhys+PAGE_SIZE)|bc250_pte_vm_flags(1,1,1,1));
        result=bc250_sdma_build_virtual_ptes(adev,gfx->SdmaCopyIb.cpu,gfx->SdmaCopyIb.size,
            dmaVa,baseVa+sourceOffset,baseVa+PAGE_SIZE+destinationOffset,trial?511u:512u,&built);
        if(result)return STATUS_INVALID_BUFFER_SIZE;
        entries[0]=trial ? destinationPhys|bc250_pte_vm_flags(1,1,0,0) :
            systemPhys|bc250_pte_vm_flags(1,1,1,1);
        entries[1]=destinationPhys|bc250_pte_vm_flags(1,1,0,0);
        words=0;
        result=bc250_sdma_paging_update_ptes(adev,prelude,RTL_NUMBER_OF(prelude),
            gfx->SdmaVaTables.mc+3*PAGE_SIZE,entries,2,marker,32u+trial,&words);
        if(result)return STATUS_INVALID_BUFFER_SIZE;
        KeMemoryBarrier();
        seq=(ULONG)InterlockedIncrement(&gfx->FenceSeq);
        length=words+BC250_SDMA_VM_FLUSH_DWORDS+7u+6u+bc250_sdma_fence_size(ring,0);
        KeAcquireSpinLock(&gfx->Sdma0RingLock,&irql);
        result=amdgpu_ring_alloc(ring,length);
        if(!result) {
            amdgpu_ring_write_multiple(ring,prelude,(int)words);
            result=bc250_sdma_emit_vm_flush(ring,BC250_SDMA_PAGING_VMID,rootPhys);
            if(!result)result=bc250_sdma_emit_ib(ring,dmaVa+built.ib_offset,built.ib_dwords,
                BC250_SDMA_PAGING_VMID,dmaVa+built.csa_offset);
            if(!result)result=bc250_sdma_emit_fence(ring,fence,seq,0);
            if(!result)amdgpu_ring_commit(ring);
            else amdgpu_ring_undo(ring);
        }
        KeReleaseSpinLock(&gfx->Sdma0RingLock,irql);
        if(result || !NT_SUCCESS(gfx->Sequence.Fault))return STATUS_IO_DEVICE_ERROR;
        for(waited=0;waited<BC250_FENCE_TIMEOUT_US;waited+=10) {
            arrived=(ULONG)bc250_sdma_fence_read(adev,2);
            if(arrived==seq)break;
            KeStallExecutionProcessor(10);
        }
        if(arrived!=seq) {
            gfx->RingOwes[BC250_FENCE_RING_SDMA0]=seq;gfx->RingOwesSlot[BC250_FENCE_RING_SDMA0]=2;
            GuardLog("gfx: sdmapte trial%u fence%u/%u TIMEOUT",trial,seq,arrived);
            return STATUS_IO_TIMEOUT;
        }
        KeMemoryBarrier();
        for(i=0;i<PAGE_SIZE;i++) {
            unsigned index=trial==1 && i>=8?i-8:trial==2 && i<PAGE_SIZE-8?i+8:i;
            UCHAR want=trial ? (UCHAR)((index*13u)^0x39u) : (UCHAR)(i^0xC3u);
            if(READ_REGISTER_UCHAR(destination+i)!=want || oldDestination[i]!=0xEE ||
               READ_REGISTER_UCHAR(sourceA+i)!=(UCHAR)(i^0x5Au) || sourceB[i]!=(UCHAR)(i^0xC3u)) {
                status=STATUS_DATA_ERROR;break;
            }
        }
        GuardLog("gfx: sdmapte trial%u GPU-remap %s fence%u/%u compared%u status0x%08X",trial,
            trial==0?"system-to-VRAM":trial==1?"alias-forward":"alias-backward",seq,arrived,i,status);
        GuardLogKeep();
        if(!NT_SUCCESS(status))return status;
    }
    return status;
}

static NTSTATUS SdmaVaStartupControl(BC250_DEVICE* Device)
{
    const u64 baseVa=0x40000000ULL;
    BC250_GFX* gfx=(BC250_GFX*)Device->Gfx;
    struct amdgpu_device* adev=NULL;
    struct amdgpu_ring* ring;
    void* previousBackend;
    BOOLEAN enabled=FALSE;
    NTSTATUS status;
    u64 rootPhys,systemPhys,ibPhys,sourcePhys,fenceAddr;
    u64* tables;
    u32* ib;
    UCHAR *sourceA,*sourceB,*dest;
    ULONG i,trial,vram,gtt,seq=0,arrived=0,waited;
    unsigned int fillDw,copyDw,length;
    int result=0;
    BOOLEAN runPteControl=(GuardReadSetting(L"EnableSdmaPteControl",0)==1);
    KIRQL irql;
    if (!Device->FullWddm || Device->Wddm || Device->Started || !gfx || !gfx->SdmaCopyIb.cpu)
        return STATUS_INVALID_DEVICE_STATE;
    ExAcquireFastMutex(&Device->GartLock);
    status=GartDevice(Device,&adev,&enabled);
    if (!NT_SUCCESS(status) || !enabled) {
        ExReleaseFastMutex(&Device->GartLock);
        return NT_SUCCESS(status)?STATUS_INVALID_DEVICE_STATE:status;
    }
    previousBackend=adev->backend;adev->backend=&gfx->Sequence;
    SequenceBegin(&gfx->Sequence,Device,FALSE,NULL,0);GpuMemBeginSequence(Device,NULL,0);
    if (adev->vm_manager.num_level!=3 || adev->vm_manager.block_size!=9 ||
        gfx->RingOwes[BC250_FENCE_RING_SDMA0]!=0) {status=STATUS_INVALID_DEVICE_STATE;goto Done;}
    if (!gfx->SdmaVaTables.size)
        result=bc250_shim_mem_alloc(adev,BC250_MEM_VRAM,4*PAGE_SIZE,PAGE_SIZE,&gfx->SdmaVaTables);
    if (!result && !gfx->SdmaVaData.size)
        result=bc250_shim_mem_alloc(adev,BC250_MEM_GTT,3*PAGE_SIZE,PAGE_SIZE,&gfx->SdmaVaData);
    if (result || !gfx->SdmaVaTables.cpu || !gfx->SdmaVaData.cpu) {status=STATUS_INSUFFICIENT_RESOURCES;goto Done;}
    rootPhys=amdgpu_gmc_vram_mc2pa(adev,gfx->SdmaVaTables.mc);
    sourcePhys=amdgpu_gmc_vram_mc2pa(adev,gfx->SdmaCopySrc.mc);
    systemPhys=(u64)Bc250LegacyDmaAddress(gfx->SdmaVaData.cpu);
    ibPhys=(u64)Bc250LegacyDmaAddress(gfx->SdmaCopyIb.cpu);
    fenceAddr=bc250_sdma_fence_addr(adev,2);
    if (!fenceAddr) {status=STATUS_INVALID_DEVICE_STATE;goto Done;}
    tables=(u64*)gfx->SdmaVaTables.cpu;ib=(u32*)gfx->SdmaCopyIb.cpu;
    sourceA=(UCHAR*)gfx->SdmaCopySrc.cpu;sourceB=(UCHAR*)gfx->SdmaVaData.cpu;dest=sourceB+PAGE_SIZE;
    ring=&adev->sdma.instance[0].ring;
    for(i=0;i<4*PAGE_SIZE/sizeof(u64);i++) WRITE_REGISTER_ULONG64(&tables[i],0);
    // Established WDDM four-level/512-entry layout, physical PDEs in local VRAM.
    for(i=0;i<3;i++) {
        ULONG index=(ULONG)((baseVa>>(12+9*(3-i)))&511u);
        WRITE_REGISTER_ULONG64(&tables[i*512+index],(rootPhys+(i+1)*PAGE_SIZE)|AMDGPU_PTE_VALID);
    }
    WRITE_REGISTER_ULONG64(&tables[3*512+1],(systemPhys+PAGE_SIZE)|bc250_pte_vm_flags(1,1,1,1));
    WRITE_REGISTER_ULONG64(&tables[3*512+2],ibPhys|bc250_pte_vm_flags(1,1,1,1));
    WRITE_REGISTER_ULONG64(&tables[3*512+3],(systemPhys+2*PAGE_SIZE)|bc250_pte_vm_flags(1,1,1,1));
    RtlZeroMemory(sourceB+2*PAGE_SIZE,PAGE_SIZE);
    for(i=0;i<PAGE_SIZE;i++) {WRITE_REGISTER_UCHAR(&sourceA[i],(UCHAR)(i^0x5Au));sourceB[i]=(UCHAR)(i^0xC3u);}
    GuardLog("gfx: sdmava root PA0x%llX IB PA0x%llX system PA0x%llX source PA0x%llX VA0x%llX CSA0x%llX VMID%u",
             rootPhys,ibPhys,systemPhys,sourcePhys,baseVa,baseVa+3*PAGE_SIZE,BC250_SDMA_PAGING_VMID);
    for(trial=0;trial<2;trial++) {
        UCHAR fill=(UCHAR)(trial?0x66u:0x33u);
        // Remap the same source VA from local VRAM to a differently patterned
        // system page. The first real fence has arrived before changing the PTE.
        u64 sourcePte=trial ? systemPhys|bc250_pte_vm_flags(1,1,1,1) : sourcePhys|bc250_pte_vm_flags(1,1,0,0);
        WRITE_REGISTER_ULONG64(&tables[3*512],sourcePte);
        RtlFillMemory(dest,PAGE_SIZE,0xEE);
        fillDw=copyDw=0;
        result=bc250_sdma_paging_fill(adev,ib,PAGE_SIZE/4,baseVa+PAGE_SIZE,(u32)fill*0x01010101u,PAGE_SIZE,&fillDw);
        if (!result) result=bc250_sdma_paging_copy(adev,ib+fillDw,PAGE_SIZE/4-fillDw,baseVa,
                                                 baseVa+PAGE_SIZE,PAGE_SIZE/2,&copyDw);
        if (result) {status=STATUS_INVALID_BUFFER_SIZE;break;}
        length=fillDw+copyDw;while(length&7u) ib[length++]=ring->funcs->nop;
        KeMemoryBarrier();
        seq=(ULONG)InterlockedIncrement(&gfx->FenceSeq);
        KeAcquireSpinLock(&gfx->Sdma0RingLock,&irql);
        result=bc250_sdma_submit_vm_ib(ring,rootPhys,baseVa+2*PAGE_SIZE,length,BC250_SDMA_PAGING_VMID,
                                      baseVa+3*PAGE_SIZE,fenceAddr,seq,0);
        KeReleaseSpinLock(&gfx->Sdma0RingLock,irql);
        if (result || !NT_SUCCESS(gfx->Sequence.Fault)) {status=STATUS_IO_DEVICE_ERROR;break;}
        for(waited=0;waited<BC250_FENCE_TIMEOUT_US;waited+=10) {
            arrived=(ULONG)bc250_sdma_fence_read(adev,2);
            if (arrived==seq) break;
            KeStallExecutionProcessor(10);
        }
        if (arrived!=seq) {
            gfx->RingOwes[BC250_FENCE_RING_SDMA0]=seq;gfx->RingOwesSlot[BC250_FENCE_RING_SDMA0]=2;
            status=STATUS_IO_TIMEOUT;
            GuardLog("gfx: sdmava trial%lu fence%lu/%lu TIMEOUT",trial,seq,arrived);break;
        }
        KeMemoryBarrier();
        for(i=0;i<PAGE_SIZE;i++) {
            UCHAR want=i<PAGE_SIZE/2 ? (UCHAR)(i^(trial?0xC3u:0x5Au)) : fill;
            UCHAR got=READ_REGISTER_UCHAR(&dest[i]);
            if (got!=want) {
                GuardLog("gfx: sdmava trial%lu mismatch offset%lu got%u want%u",trial,i,(ULONG)got,(ULONG)want);
                status=STATUS_DATA_ERROR;break;
            }
        }
        GuardLog("gfx: sdmava trial%lu source%s fence%lu/%lu compared%lu status0x%08X",trial,
                 trial?"system-remap":"VRAM",seq,arrived,i,status);
        if (!NT_SUCCESS(status)) break;
    }
    if(NT_SUCCESS(status) && runPteControl)
        status=SdmaPteStartupControl(Device,gfx,adev,ring,tables,rootPhys);
Done:
    if (NT_SUCCESS(status)) status=gfx->Sequence.Fault;
    GuardLog("gfx: sdmava end status0x%08X result%d fault0x%lX",status,result,gfx->Sequence.FaultOffset);
    (void)GpuMemEndSequence(Device,&vram,&gtt);adev->backend=previousBackend;
    ExReleaseFastMutex(&Device->GartLock);
    return status;
}
#endif /* AMDGPU_WDDM_LAB_FLAVOUR (SdmaPteStartupControl, SdmaVaStartupControl) */


// ---- ADR 0008 stage D: node 1, the paging node on SDMA0 --------------------------------------------------------
//
// PASSIVE_LEVEL builder emits into OS-owned per-buffer nonpaged private records.
// DISPATCH_LEVEL submit validates those records, then copies selected words into
// the live SDMA ring. No command storage is shared across OS DMA buffers.

static BOOLEAN GfxPagingSubmitReadyAccess(_In_ const BC250_DEVICE* Device)
{
    const BC250_GFX* gfx = (const BC250_GFX*)Device->Gfx;

    // The node-1 twin of GfxSubmitReady: gated, set up, not failed, nothing outstanding, and PagingReady - the
    // RUN escape has reached stage 8 with the gate open and captured a live ring to write to.
    return gfx != NULL && gfx->PagingGate && gfx->SetUp && !gfx->PowerSuspended && !gfx->Failed && gfx->PagingSubmitFailed == 0 &&
           gfx->PagingSubmitInFlight == 0 && gfx->PagingReady;
}

BOOLEAN GfxPagingSubmitReady(_In_ const BC250_DEVICE* Device)
{
    BOOLEAN result;
    if (GfxAccessAcquire(Device) == NULL)
    {
        return FALSE;
    }
    result = GfxPagingSubmitReadyAccess(Device);
    GfxAccessRelease(Device);
    return result;
}

// Startup owns the unpublished device lifecycle; no diagnostic escape or stop
// may run concurrently. Shared builder ownership protects the object while this
// checks the resources used by both local and system-memory paging.
BOOLEAN GfxStartupResources(BC250_DEVICE* Device, BOOLEAN Initialized)
{
    const BC250_GFX* gfx;
    BOOLEAN ready = FALSE;
    if (!Device || KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    KeEnterCriticalRegion();
    ExAcquirePushLockShared(&Device->GfxPagingLock);
    gfx=(const BC250_GFX*)Device->Gfx;
    if (!gfx || !gfx->SubmitGate || !gfx->PagingGate || gfx->Failed ||
        gfx->SubmitFailed || gfx->PagingSubmitFailed ||
        gfx->SubmitInFlight || gfx->PagingSubmitInFlight) goto Done;
    if (!Initialized) {
        ready=!gfx->SetUp && gfx->StagesDone==0 && gfx->PagingCpuBootstrap;
        goto Done;
    }
    ready=!Device->GfxTlbBootstrap && GfxSubmitReadyAccess(Device) && GfxPagingSubmitReadyAccess(Device) &&
        gfx->PagingWindowReady && gfx->PagingRing && gfx->PagingRing->funcs &&
        gfx->PagingRing->max_dw && gfx->PagingDevicePtr &&
        gfx->FencePage && gfx->SdmaFencePage &&
        gfx->PagingCopyStaging.size>=PAGE_SIZE && gfx->PagingCopyStaging.mc &&
        gfx->PagingDevicePtr->sdma.fence_mem.cpu &&
        bc250_sdma_fence_addr(gfx->PagingDevicePtr,BC250_PAGING_FENCE_SLOT)!=0 &&
        bc250_sdma_fence_addr(gfx->PagingDevicePtr,BC250_PAGING_MARKER_SLOT)!=0;
Done:
    ExReleasePushLockShared(&Device->GfxPagingLock);
    KeLeaveCriticalRegion();
    return ready;
}

static void GfxPagingSubmitFailAccess(_Inout_ BC250_DEVICE* Device)
{
    BC250_GFX* gfx = (BC250_GFX*)Device->Gfx;

    if (gfx == NULL) return;
    // Once, independent of node 0's own SubmitFailed (GfxSubmitFail): the two nodes fail on their own hardware
    // (design note section 5). The write pointer is left where it stands, for the same reason GfxSubmitFail leaves
    // node 0's: M59/M60 say a hardware pointer only counts up. Only an adapter reset that proved the engines idle
    // opens the path again in this device start (GfxPagingReopenAfterReset, TDR recovery S1).
    if (InterlockedExchange(&gfx->PagingSubmitFailed, 1) == 0)
        GuardLog("gfx: paging submission path failed, ring closed until an adapter recovery (seq %lu in flight, slot 0x%X)",
                 gfx->PagingSubmitSeq,
                 gfx->PagingDevicePtr != NULL ? (ULONG)bc250_sdma_fence_read(gfx->PagingDevicePtr, BC250_PAGING_FENCE_SLOT) : 0);
}

// The temporary close of DxgkDdiResetFromTimeout (TDR recovery S1): GfxPagingSubmitFail without StartHealthFault.
// An adapter reset that succeeds must not make a health fault only because it closed the path for its duration. A
// real fault that came first keeps its own StartHealthFault.
void GfxPagingSubmitClose(_Inout_ BC250_DEVICE* Device)
{
    if (GfxAccessAcquire(Device) == NULL)
    {
        return;
    }
    GfxPagingSubmitFailAccess(Device);
    GfxAccessRelease(Device);
}

void GfxPagingSubmitFail(_Inout_ BC250_DEVICE* Device)
{
    StartHealthFault(Device);
    GfxPagingSubmitClose(Device);
}

// GfxReopenAfterAbort for node 1, at the end of a DxgkDdiResetFromTimeout that proved every engine idle (TDR
// recovery S1), at DISPATCH_LEVEL under the WDDM lock. The same refusal: a ring that still holds work is never reopened. One packet at a time is
// in flight on this ring (GfxSubmitPaging), so the witness is the fence slot against PagingSubmitSeq. No register
// is written. TRUE: the path is open again.
BOOLEAN GfxPagingReopenAfterReset(_Inout_ BC250_DEVICE* Device)
{
    BC250_GFX* gfx;
    BOOLEAN idle;
    LONG pending;
    ULONG observed;

    if (GfxAccessAcquire(Device) == NULL) return FALSE;
    gfx = (BC250_GFX*)Device->Gfx;
    if (gfx == NULL) { GfxAccessRelease(Device); return FALSE; }
    pending = InterlockedCompareExchange(&gfx->PagingSubmitInFlight, 0, 0);
    observed = gfx->PagingDevicePtr != NULL ? (ULONG)bc250_sdma_fence_read(gfx->PagingDevicePtr, BC250_PAGING_FENCE_SLOT) : 0;
    idle = pending == 0 || (gfx->PagingDevicePtr != NULL && bc250_fence_reached(observed, gfx->PagingSubmitSeq));
    if (idle && pending != 0)
    {
        (void)VidMmBumpPteGen(Device);
        (void)InterlockedCompareExchange(&gfx->PagingSubmitInFlight, 0, pending);
    }
    if (idle)
    {
        InterlockedExchange(&gfx->PagingSubmitFailed, 0);
        GuardLog("gfx: paging ring reopened after an adapter reset (seq %lu, slot 0x%X)", gfx->PagingSubmitSeq, observed);
    }
    else
        GuardLog("gfx: paging ring NOT reopened: seq %lu is still in flight (slot 0x%X)", gfx->PagingSubmitSeq, observed);
    GfxAccessRelease(Device);
    return idle;
}

// The software witnesses of DxgkDdiResetFromTimeout (TDR recovery S1, adapter_reset.h): for each ring, has the fence
// slot reached the newest sequence this driver wrote to it? A ring that never ran (sequence 0, or no device of its
// own yet) has nothing outstanding. Reads of fence memory only. SdmaRingInUse: node 1 has its SDMA0 ring, so the
// SDMA0 ring pointers are a witness too.
void GfxRingsRetired(_Inout_ BC250_DEVICE* Device, _Out_ BC250_ADAPTER_RINGS* Rings, _Out_ BOOLEAN* SdmaRingInUse)
{
    BC250_GFX* gfx;

    Rings->GfxRetired = Rings->ComputeRetired = Rings->PagingRetired = 1;
    *SdmaRingInUse = FALSE;
    if (GfxAccessAcquire(Device) == NULL) return;
    gfx = (BC250_GFX*)Device->Gfx;
    if (gfx != NULL)
    {
        LONG gfxPending = InterlockedCompareExchange(&gfx->SubmitInFlight, 0, 0);
        LONG computePending = InterlockedCompareExchange(&gfx->ComputeInFlight, 0, 0);
        ULONG gfxSeq = (ULONG)InterlockedCompareExchange(&gfx->SubmitSeq, 0, 0);
        ULONG computeSeq = (ULONG)InterlockedCompareExchange(&gfx->ComputeSeq, 0, 0);
        struct amdgpu_device* gfxAdev = gfx->SubmitAdev;
        struct amdgpu_device* computeAdev = gfx->ComputeAdev;

        if (gfxAdev != NULL && gfxSeq != 0)
            Rings->GfxRetired = bc250_fence_reached((ULONG)bc250_gfx_fence_read(gfxAdev, BC250_SUBMIT_FENCE_SLOT),
                                                    gfxSeq);
        else if (gfxPending != 0) Rings->GfxRetired = 0;
        if (computeAdev != NULL && computeSeq != 0)
            Rings->ComputeRetired = bc250_fence_reached(
                (ULONG)bc250_gfx_fence_read(computeAdev, BC250_COMPUTE_FENCE_SLOT), computeSeq);
        else if (computePending != 0) Rings->ComputeRetired = 0;
        if (InterlockedCompareExchange(&gfx->PagingSubmitInFlight, 0, 0) != 0)
            Rings->PagingRetired = gfx->PagingDevicePtr != NULL &&
                bc250_fence_reached((ULONG)bc250_sdma_fence_read(gfx->PagingDevicePtr, BC250_PAGING_FENCE_SLOT),
                                    gfx->PagingSubmitSeq);
        *SdmaRingInUse = gfx->PagingDevicePtr != NULL;
    }
    GfxAccessRelease(Device);
}

static BOOLEAN GfxPagingFenceArrivedAccess(_Inout_ BC250_DEVICE* Device, ULONG Seq)
{
    BC250_GFX* gfx = (BC250_GFX*)Device->Gfx;

    // One read of a GTT page SDMA0 writes, under the outer CPU lifetime reference - the node-1 twin of
    // GfxFenceArrived. PagingDevicePtr is only ever non-NULL between GfxEscape's capture and the teardown that
    // frees the fence page, and pnp.c drains ih.c's DPCs before that teardown runs, exactly as SubmitAdev's own
    // comment states.
    if (gfx == NULL || gfx->PagingDevicePtr == NULL || Seq == 0) return FALSE;
    if ((ULONG)bc250_sdma_fence_read(gfx->PagingDevicePtr, BC250_PAGING_FENCE_SLOT) != Seq) return FALSE;
    // Bump PTE generation BEFORE clearing PagingSubmitInFlight so any submit that observes
    // PagingSubmitInFlight == 0 also observes the post-retirement generation and flushes TLB.
    (void)VidMmBumpPteGen(Device);
    if (gfx->PagingSubmitSeq == Seq) InterlockedExchange(&gfx->PagingSubmitInFlight, 0);
    return TRUE;
}

#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
// BD-235 (lab flavour only): the two paging slots of the fence page, as the CPU sees them now, for the paging timeout
// snapshot (wddm.c). The fence slot holds the last paging sequence that the SDMA completed. The marker slot holds the
// value of the last fence/poll barrier of the update and copy packets (bc250_sdma_paging.c PagingPipelineSync), or the
// 0 that GfxSubmitPaging writes before it starts a submission.
// BD-235 seed receipt (lab flavour only). SDMA0's RB_RPTR(_HI) and RB_WPTR(_HI) through MmioRead (READ_REG list),
// the WPTR poll slot, the RPTR write-back slot and ring->wptr in dwords, and the paging fence slot (the last
// retired paging sequence). Sequential CPU reads, not one atomic sample; the text says so. Adev must be live:
// the bring-up holds it, and the other callers take GfxAccessAcquire first.
static void GfxLabSdmaReceiptAdev(_Inout_ BC250_DEVICE* Device, _In_ struct amdgpu_device* Adev,
                                  _In_z_ const char* When, ULONG Pending)
{
    static const ULONG offsets[4] = { BC250_REG_GC_SDMA0_GFX_RB_RPTR_HI, BC250_REG_GC_SDMA0_GFX_RB_RPTR,
                                      BC250_REG_GC_SDMA0_GFX_RB_WPTR_HI, BC250_REG_GC_SDMA0_GFX_RB_WPTR };
    struct amdgpu_ring* ring = &Adev->sdma.instance[0].ring;
    ULONG v[4], valid = 0, i;
    u64 poll = 0, rptrWb = 0;

    for (i = 0; i < 4; i++) {
        if (NT_SUCCESS(MmioRead(Device, offsets[i], &v[i]))) valid |= 1ul << i;
        else v[i] = 0;
    }
    if (ring->wptr_cpu_addr != NULL) poll = *(volatile u64*)ring->wptr_cpu_addr;
    if (Adev->sdma.wb_mem.cpu != NULL && ring->rptr_gpu_addr >= Adev->sdma.wb_mem.mc &&
        ring->rptr_gpu_addr - Adev->sdma.wb_mem.mc + sizeof(u64) <= Adev->sdma.wb_mem.size)
        rptrWb = *(volatile u64*)((char*)Adev->sdma.wb_mem.cpu + (SIZE_T)(ring->rptr_gpu_addr - Adev->sdma.wb_mem.mc));
    GuardLog("lab: sdma0 receipt %s: RPTR 0x%08X_%08X WPTR 0x%08X_%08X valid 0x%lX (sequential reads)", When,
             v[0], v[1], v[2], v[3], valid);
    GuardLog("lab: sdma0 receipt %s: poll 0x%llX rptr_wb 0x%llX sw wptr 0x%llX dw", When, poll, rptrWb, (u64)ring->wptr);
    GuardLog("lab: sdma0 receipt %s: retired %lu pending %lu", When,
             (ULONG)bc250_sdma_fence_read(Adev, BC250_PAGING_FENCE_SLOT), Pending);
}

// The bring-up receipt that bc250_sdma_gfx_resume_instance() filled, then the same set read now, after the
// bring-up ring test of SDMA0 completed (Result 0) or failed.
static void GfxLabSdmaBringupReceipt(_Inout_ BC250_DEVICE* Device, _In_ struct amdgpu_device* Adev, int Result)
{
    const struct bc250_sdma_lab_receipt* r = &Adev->sdma.lab_bringup;

    GuardLog("lab: sdma0 receipt bring-up: requested 0x%llX applied 0x%llX refused %lu adopted %lu, bring-ups %lu",
             r->requested, r->applied, (ULONG)r->refused, (ULONG)r->adopted, (ULONG)r->bringups);
    GuardLog("lab: sdma0 receipt bring-up: RPTR 0x%08X_%08X WPTR 0x%08X_%08X (read back after the writes)",
             r->rptr_hi, r->rptr_lo, r->wptr_hi, r->wptr_lo);
    GuardLog("lab: sdma0 receipt bring-up: poll 0x%llX rptr_wb 0x%llX sw wptr 0x%llX dw (sequential reads)",
             r->poll, r->rptr_wb, r->sw_wptr_dw);
    GuardLog("lab: sdma0 receipt ring test: result %d", Result);
    GfxLabSdmaReceiptAdev(Device, Adev, "ring test", 0);
}

void GfxLabSdmaReceipt(_Inout_ BC250_DEVICE* Device, _In_z_ const char* When, ULONG Pending)
{
    BC250_GFX* gfx;

    if (GfxAccessAcquire(Device) == NULL) return;
    gfx = (BC250_GFX*)Device->Gfx;
    if (gfx != NULL && gfx->PagingDevicePtr != NULL) GfxLabSdmaReceiptAdev(Device, gfx->PagingDevicePtr, When, Pending);
    GfxAccessRelease(Device);
}

BOOLEAN GfxPagingSlots(_Inout_ BC250_DEVICE* Device, _Out_ ULONG* Fence, _Out_ ULONG* Marker)
{
    BC250_GFX* gfx;
    BOOLEAN result = FALSE;

    *Fence = 0;
    *Marker = 0;
    if (GfxAccessAcquire(Device) == NULL) return FALSE;
    gfx = (BC250_GFX*)Device->Gfx;
    if (gfx != NULL && gfx->PagingDevicePtr != NULL) {
        *Fence = (ULONG)bc250_sdma_fence_read(gfx->PagingDevicePtr, BC250_PAGING_FENCE_SLOT);
        *Marker = (ULONG)bc250_sdma_fence_read(gfx->PagingDevicePtr, BC250_PAGING_MARKER_SLOT);
        result = TRUE;
    }
    GfxAccessRelease(Device);
    return result;
}
#endif

BOOLEAN GfxPagingFenceArrived(_Inout_ BC250_DEVICE* Device, ULONG Seq)
{
    BOOLEAN result;
    if (GfxAccessAcquire(Device) == NULL)
    {
        return FALSE;
    }
    result = GfxPagingFenceArrivedAccess(Device, Seq);
    GfxAccessRelease(Device);
    return result;
}

// Translation/emission adapters: local pages use direct MC addresses; system pages
// use the reserved GART window with GPU-ordered mapping and cleanup. Hardware
// validation of this new path remains separate from host packet/stream tests.
// MDL PFNs describe OS system RAM for legacy physical paging. This adapter
// borrows the MDL only during construction; the OS owns its pinning/lifetime.
// ByteOffset is measured from PFN[FirstPage], not from TransferOffset and not
// implicitly adjusted by MDL ByteOffset. The described byte interval is checked.
BOOLEAN GfxPagingMdlAddress(_In_ PMDL Mdl, ULONG FirstPage, ULONGLONG ByteOffset,
                           ULONG Bytes, _Out_ ULONGLONG* Address)
{
    ULONGLONG begin,end,start,pages;
    if (Address==NULL) return FALSE;
    *Address=0;
    if (Mdl==NULL || sizeof(PFN_NUMBER)!=sizeof(PAGING_U64)) return FALSE;
    begin=MmGetMdlByteOffset(Mdl);
    if (begin>=PAGE_SIZE || MmGetMdlByteCount(Mdl)==0) return FALSE;
    end=begin+(ULONGLONG)MmGetMdlByteCount(Mdl);
    pages=(end+PAGE_SIZE-1)>>PAGE_SHIFT;
    start=(ULONGLONG)FirstPage<<PAGE_SHIFT;
    if (ByteOffset>MAXULONGLONG-start) return FALSE;
    start+=ByteOffset;
    if (!Bytes || start<begin || start>=end || Bytes>end-start) return FALSE;
    return PagingPageListAddress((const PAGING_U64*)MmGetMdlPfnArray(Mdl),
        (unsigned)pages,0,0,FirstPage,ByteOffset,Bytes,Address)!=0;
}

typedef struct _BC250_PAGING_STREAM {
    BC250_DEVICE* Device;
    BC250_GFX* Gfx;
    ULONGLONG Root;
    BOOLEAN Fill;
    ULONG Pattern;
    ULONGLONG StagingMc;
    ULONG CommandOffset;
    unsigned* Payload;
    BC250_WDDM_PAGING_UNSUPPORTED Unsupported;
} BC250_PAGING_STREAM;

static int PagingResolve(void* Context, PAGING_U64 Va, unsigned Bytes, PAGING_U64* Mc)
{
    BC250_PAGING_STREAM* stream = (BC250_PAGING_STREAM*)Context;
    ULONGLONG physical = 0;
    BOOLEAN system = FALSE;
    if (!VidMmTranslatePaging(stream->Device, stream->Root, Va, &physical, &system)) {
        stream->Unsupported = BC250PagingNoTranslation; return 0;
    }
    if (system) {
        ULONGLONG page=physical & ~(ULONGLONG)(PAGE_SIZE-1);
        if (!stream->Gfx->PagingWindowReady || (page & ~AMDGPU_PTE_ADDR_MASK) != 0) {
            stream->Unsupported = BC250PagingSystemMemory; return 0;
        }
        *Mc=physical | PAGING_SYSTEM_ADDRESS; return 1;
    }
    if (!PagingPhysicalToMc(physical, Bytes, (ULONGLONG)stream->Device->VramPhysical.QuadPart,
                            stream->Device->VramMcBase, stream->Device->VramLength, Mc)) {
        stream->Unsupported = BC250PagingNoTranslation; return 0;
    }
    return 1;
}

static int PagingEmit(void* Context, unsigned* Buffer, unsigned Capacity, PAGING_U64 Src,
                      PAGING_U64 Dst, unsigned Bytes, unsigned* Written)
{
    BC250_PAGING_STREAM* stream = (BC250_PAGING_STREAM*)Context;
    if ((Src | Dst) & PAGING_SYSTEM_ADDRESS) {
        struct amdgpu_device* adev=stream->Gfx->PagingDevicePtr;
        struct bc250_sdma_paging_mapping map;
        u64 ptes[2]={0,0};
        RtlZeroMemory(&map,sizeof(map));
        map.table_mc=stream->Gfx->PagingWindow.table;
        map.ptes=ptes; map.page_count=2;
        map.scratch_mc=bc250_sdma_fence_addr(adev,BC250_PAGING_MARKER_SLOT);
        if (map.scratch_mc==0) return BC250_SDMA_PAGING_EINVAL;
        // Command position is unique within the OS buffer, including earlier build calls.
        // Submit resets scratch only after the previous actual hardware fence.
        map.first_sequence=1u+3u*(stream->CommandOffset/4u+(unsigned)(Buffer-stream->Payload));
        map.src_mc=Src; map.dst_mc=Dst; map.bytes=Bytes;
        map.fill=stream->Fill; map.pattern=stream->Pattern;map.staging_mc=stream->StagingMc;
        if (Src & PAGING_SYSTEM_ADDRESS) {
            u64 physical=Src & ~PAGING_SYSTEM_ADDRESS;
            ptes[0]=bc250_gart_pte(physical & ~(u64)4095,bc250_gart_pte_flags(adev));
            map.src_mc=stream->Gfx->PagingWindow.mc+(physical & 4095);
        }
        if (Dst & PAGING_SYSTEM_ADDRESS) {
            u64 physical=Dst & ~PAGING_SYSTEM_ADDRESS;
            ptes[1]=bc250_gart_pte(physical & ~(u64)4095,bc250_gart_pte_flags(adev));
            map.dst_mc=stream->Gfx->PagingWindow.mc+PAGE_SIZE+(physical & 4095);
        }
        return bc250_sdma_paging_mapped_transfer(adev,Buffer,Capacity,&map,Written);
    }
    return stream->Fill ? bc250_sdma_paging_fill(stream->Gfx->PagingDevicePtr, Buffer, Capacity,
                                               Dst, stream->Pattern, Bytes, Written)
                        : bc250_sdma_paging_copy(stream->Gfx->PagingDevicePtr, Buffer, Capacity,
                                               Src, Dst, Bytes, Written);
}

typedef struct _BC250_PHYSICAL_STREAM {
    BC250_PAGING_STREAM Common; // First member: PagingEmit uses the common state.
    const BC250_PAGING_ENDPOINT* Source;
    const BC250_PAGING_ENDPOINT* Destination;
} BC250_PHYSICAL_STREAM;

static int PagingResolvePhysical(BC250_PHYSICAL_STREAM* Stream,
    const BC250_PAGING_ENDPOINT* Endpoint, PAGING_U64 Address, unsigned Bytes, PAGING_U64* Mc)
{
    ULONGLONG offset,physical;
    *Mc=0;
    if (Endpoint==NULL) return 0;
    if (Endpoint->Mdl!=NULL) offset=Address;
    else {
        if (Address<Endpoint->Address) return 0;
        offset=Address-Endpoint->Address;
    }
    if (!Bytes || offset>=Endpoint->Length || Bytes>Endpoint->Length-offset) return 0;
    if (Endpoint->Aperture) {
        if (Endpoint->Mdl || !Stream->Common.Gfx->PagingWindowReady ||
            !VidMmResolveAperture(Stream->Common.Device,Address,Bytes,&physical) ||
            ((physical & ~(ULONGLONG)(PAGE_SIZE-1)) & ~AMDGPU_PTE_ADDR_MASK)!=0) return 0;
        *Mc=physical | PAGING_SYSTEM_ADDRESS;
    } else if (Endpoint->Mdl!=NULL) {
        if (!Stream->Common.Gfx->PagingWindowReady ||
            !GfxPagingMdlAddress(Endpoint->Mdl,Endpoint->FirstPage,offset,Bytes,&physical) ||
            ((physical & ~(ULONGLONG)(PAGE_SIZE-1)) & ~AMDGPU_PTE_ADDR_MASK)!=0) return 0;
        *Mc=physical | PAGING_SYSTEM_ADDRESS;
    } else {
        ULONGLONG base=Stream->Common.Device->VramMcBase;
        ULONGLONG length=Stream->Common.Device->VramLength;
        if (Address<base || Address-base>=length || Bytes>length-(Address-base) ||
            (Address & PAGING_SYSTEM_ADDRESS)!=0) return 0;
        *Mc=Address;
    }
    return 1;
}

static int PagingResolveSource(void* Context, PAGING_U64 Address, unsigned Bytes, PAGING_U64* Mc)
{
    BC250_PHYSICAL_STREAM* stream=(BC250_PHYSICAL_STREAM*)Context;
    return PagingResolvePhysical(stream,stream->Source,Address,Bytes,Mc);
}

static int PagingResolveDestination(void* Context, PAGING_U64 Address, unsigned Bytes, PAGING_U64* Mc)
{
    BC250_PHYSICAL_STREAM* stream=(BC250_PHYSICAL_STREAM*)Context;
    return PagingResolvePhysical(stream,stream->Destination,Address,Bytes,Mc);
}

static int PagingSourceIdentity(void* Context,PAGING_U64 Address,unsigned Bytes,PAGING_U64* Physical)
{
    BC250_PHYSICAL_STREAM* stream=(BC250_PHYSICAL_STREAM*)Context;
    PAGING_U64 mc;
    if (!PagingResolveSource(Context,Address,Bytes,&mc)) return 0;
    if (mc&PAGING_SYSTEM_ADDRESS) *Physical=mc&~PAGING_SYSTEM_ADDRESS;
    else *Physical=mc-stream->Common.Device->VramMcBase+(ULONGLONG)stream->Common.Device->VramPhysical.QuadPart;
    return 1;
}
static int PagingDestinationIdentity(void* Context,PAGING_U64 Address,unsigned Bytes,PAGING_U64* Physical)
{
    BC250_PHYSICAL_STREAM* stream=(BC250_PHYSICAL_STREAM*)Context;
    PAGING_U64 mc;
    if (!PagingResolveDestination(Context,Address,Bytes,&mc)) return 0;
    if (mc&PAGING_SYSTEM_ADDRESS) *Physical=mc&~PAGING_SYSTEM_ADDRESS;
    else *Physical=mc-stream->Common.Device->VramMcBase+(ULONGLONG)stream->Common.Device->VramPhysical.QuadPart;
    return 1;
}

// Classification only. Workspace never reaches hardware and is released before
// packets are built. Sorting physical spans avoids quadratic all-pairs PFN checks.
NTSTATUS GfxPagingCheckDisjoint(BC250_DEVICE* Device,const BC250_PAGING_ENDPOINT* Source,
    const BC250_PAGING_ENDPOINT* Destination,ULONGLONG Bytes,BOOLEAN* Disjoint)
{
    BC250_PHYSICAL_STREAM stream;BC250_GFX* gfx;PAGING_INTERVAL* work;
    ULONGLONG src=Source->Mdl?0:Source->Address,dst=Destination->Mdl?0:Destination->Address;
    unsigned count=PagingIntervalCapacity(src,Bytes);int separate=0;
    NTSTATUS status=STATUS_INVALID_PARAMETER;
    *Disjoint=FALSE;
    if (!count) return status;
    work=(PAGING_INTERVAL*)ExAllocatePool2(POOL_FLAG_PAGED,(SIZE_T)count*sizeof(*work),BC250_GFX_TAG);
    if (!work) return STATUS_INSUFFICIENT_RESOURCES;
    KeEnterCriticalRegion();ExAcquirePushLockShared(&Device->GfxPagingLock);
    gfx=(BC250_GFX*)Device->Gfx;
    if (gfx && gfx->PagingReady && gfx->PagingWindowReady) {
        RtlZeroMemory(&stream,sizeof(stream));stream.Common.Device=Device;stream.Common.Gfx=gfx;
        stream.Source=Source;stream.Destination=Destination;
        if (PagingIntervalsDisjoint(&stream,PagingSourceIdentity,PagingDestinationIdentity,
                src,dst,Bytes,work,count,&separate)) {status=STATUS_SUCCESS;*Disjoint=(BOOLEAN)separate;}
    }
    ExReleasePushLockShared(&Device->GfxPagingLock);KeLeaveCriticalRegion();
    ExFreePoolWithTag(work,BC250_GFX_TAG);
    return status;
}

// Complete cycles of system-page permutations fit in each submission. Scratch is
// driver-owned through engine retirement; no value must survive another paging
// job. Equal in-page offsets use independent byte bands for partial ranges.
static NTSTATUS PagingBuildPageGraphCore(BC250_DEVICE* Device,ULONGLONG Root,const BC250_PAGING_ENDPOINT* Source,
    const BC250_PAGING_ENDPOINT* Destination,ULONGLONG Bytes,PVOID Buffer,
    ULONG Offset,ULONG Free,ULONG FreshBytes,unsigned Resume,ULONG* Written,unsigned* NextResume)
{
    BC250_PHYSICAL_STREAM stream;
    BC250_GFX* gfx;
    PAGING_U64 *sources,*destinations,*physical;
    PAGING_PAGE_IDENTITY* identities;
    PAGING_PAGE_MOVE* moves;
    unsigned *sourceIndex,*destinationIndex,*readers,*writer,*queue,*forward;
    unsigned identityCount=0,bandCount=0,bandIndex=0,startOffset;
    PAGING_PAGE_BAND bands[3];
    ULONGLONG position=0;
    unsigned char* storage=NULL;
    unsigned pages,moveCapacity,moveCount=0,i,required=0,budget,maxBudget,used=0;
    unsigned first=0,last=0,cycleSize=0,nextResume=Resume;
    int batch;
    ULONGLONG src,dst,scratchPhysical;
    NTSTATUS status=STATUS_INVALID_PARAMETER;
    int result;
    *Written=0;*NextResume=Resume;
    if(!Device || !Source || !Destination || !Buffer || !Bytes ||
       (Offset&3) || Offset>BC250_GFX_PAGING_BUFFER_BYTES || Bytes/PAGE_SIZE>0x0aaaaaa9u ||
       (!Root && (!(Source->Mdl || Source->Aperture) || !(Destination->Mdl || Destination->Aperture))))return status;
    src=Source->Mdl?0:Source->Address;dst=Destination->Mdl?0:Destination->Address;
    startOffset=(unsigned)(src&4095);
    if(startOffset!=(dst&4095) || !PagingPageBands(startOffset,Bytes,bands,&bandCount))return status;
    if(Root) {
        if(Source->Mdl || Destination->Mdl || Source->Aperture || Destination->Aperture ||
           Bytes>MAXULONGLONG-src || Bytes>MAXULONGLONG-dst)return status;
    } else if(!GfxPagingEndpointValid(Device,Source,Bytes) || !GfxPagingEndpointValid(Device,Destination,Bytes))return status;
    pages=(unsigned)((Bytes+startOffset+4095)/PAGE_SIZE);moveCapacity=pages*3;
    KeEnterCriticalRegion();ExAcquirePushLockShared(&Device->GfxPagingLock);
    gfx=(BC250_GFX*)Device->Gfx;
    if(!gfx || !gfx->PagingReady || !gfx->PagingRing ||
       !gfx->PagingDevicePtr)goto Done;
    RtlZeroMemory(&stream,sizeof(stream));stream.Common.Device=Device;stream.Common.Gfx=gfx;
    stream.Common.Payload=(unsigned*)Buffer;stream.Common.CommandOffset=Offset;
    stream.Source=Source;stream.Destination=Destination;stream.Common.Root=Root;
    if(Root) {
        PAGING_U64 sourceMc,destinationMc;
        unsigned chunk=(unsigned)(PAGE_SIZE-startOffset);
        if(chunk>Bytes)chunk=(unsigned)Bytes;
        if(!PagingResolve(&stream.Common,src,chunk,&sourceMc) ||
           !PagingResolve(&stream.Common,dst,chunk,&destinationMc))goto Done;
        if(!(sourceMc&PAGING_SYSTEM_ADDRESS) || !(destinationMc&PAGING_SYSTEM_ADDRESS)) {
            status=STATUS_NOT_SUPPORTED;goto Done;
        }
    }
    if(!gfx->PagingWindowReady || gfx->PagingCopyStaging.size<PAGE_SIZE)goto Done;
    if(gfx->PagingCopyStaging.mc<Device->VramMcBase ||
       gfx->PagingCopyStaging.mc-Device->VramMcBase>MAXULONGLONG-(ULONGLONG)Device->VramPhysical.QuadPart)goto Done;
    scratchPhysical=gfx->PagingCopyStaging.mc-Device->VramMcBase+(ULONGLONG)Device->VramPhysical.QuadPart;

    // 128 bytes/page: captures, identity union, graph workspace and moves. All typed arrays stay aligned.
    storage=ExAllocatePool2(POOL_FLAG_PAGED,(SIZE_T)pages*128,BC250_GFX_TAG);
    if(!storage){status=STATUS_INSUFFICIENT_RESOURCES;goto Done;}
    sources=(PAGING_U64*)storage;destinations=sources+pages;
    identities=(PAGING_PAGE_IDENTITY*)(destinations+pages);
    physical=(PAGING_U64*)(identities+pages*2);
    sourceIndex=(unsigned*)(physical+pages*2);destinationIndex=sourceIndex+pages;
    readers=destinationIndex+pages;writer=readers+pages*2;
    queue=writer+pages*2;forward=queue+pages*2;
    moves=(PAGING_PAGE_MOVE*)(forward+pages*2);
    for(i=0;i<pages;i++) {
        unsigned chunk=(unsigned)(PAGE_SIZE-((src+position)&4095));
        if(chunk>Bytes-position)chunk=(unsigned)(Bytes-position);
        if(Root) {
            if(!PagingResolve(&stream.Common,src+position,chunk,sources+i) ||
               !PagingResolve(&stream.Common,dst+position,chunk,destinations+i))goto Done;
            // Only system/system graphs use this publication path. Local/table
            // destinations also require ordered logical table-shadow commits.
            // Classification finishes before any packet or progress is published.
            if(!(sources[i]&PAGING_SYSTEM_ADDRESS) || !(destinations[i]&PAGING_SYSTEM_ADDRESS)) {
                status=STATUS_NOT_SUPPORTED;goto Done;
            }
            sources[i]&=~PAGING_SYSTEM_ADDRESS;destinations[i]&=~PAGING_SYSTEM_ADDRESS;
        } else if(!PagingSourceIdentity(&stream,src+position,chunk,sources+i) ||
                  !PagingDestinationIdentity(&stream,dst+position,chunk,destinations+i))goto Done;
        sources[i]&=~4095ull;destinations[i]&=~4095ull;
        if(sources[i]==scratchPhysical || destinations[i]==scratchPhysical)goto Done;
        position+=chunk;
    }
    if(Resume && Resume!=pages && !(Resume&PAGING_PERMUTATION_RESUME))goto Done;
    if(Resume==pages){*NextResume=pages;status=STATUS_SUCCESS;goto Done;}
    // Every action contains at least one system endpoint, using the same two-PTE
    // transaction. Ask the real packet builder for its aligned cost without writes.
    result=PagingEmit(&stream,(unsigned*)Buffer,0,sources[0]|PAGING_SYSTEM_ADDRESS,
        gfx->PagingCopyStaging.mc,PAGE_SIZE,&required);
    if(result!=BC250_SDMA_PAGING_INSUFFICIENT || !required)goto Done;
    if(FreshBytes>BC250_GFX_PAGING_BUFFER_BYTES)FreshBytes=BC250_GFX_PAGING_BUFFER_BYTES;
    maxBudget=PagingStreamCapacity(FreshBytes,0,BC250_GFX_PAGING_BUFFER_BYTES,
        gfx->PagingRing->max_dw,gfx->PagingRing->funcs->align_mask,
        bc250_sdma_fence_size(gfx->PagingRing,AMDGPU_FENCE_FLAG_INT));
    if(maxBudget/required<3){status=Root?STATUS_INVALID_PARAMETER:STATUS_NOT_SUPPORTED;goto Done;}
    // Physical identities are independent of the byte band. Normalize the full
    // captured union once per callback; each band selects its logical edge span.
    // This preserves physical ordering while avoiding repeated O(N log N) sorts
    // during validation and emission. No endpoint or plan survives this callback.
    if(!PagingPageGraphNormalize(sources,destinations,pages,identities,physical,
         sourceIndex,destinationIndex,&identityCount))goto Done;
    // Validate all bands before publishing any prefix. Separate bands touch
    // disjoint byte offsets even when the same physical pages appear in each.
    for(bandIndex=0;bandIndex<bandCount;bandIndex++) {
        PAGING_PAGE_BAND* band=&bands[bandIndex];
        if(!PagingPageGraphPlan(sourceIndex+band->FirstPage,destinationIndex+band->FirstPage,
             (unsigned)band->PageCount,identityCount,
             readers,writer,queue,forward,moves,moveCapacity,maxBudget/required,&moveCount))goto Done;
    }
    bandIndex=Resume&PAGING_PERMUTATION_RESUME ? (Resume>>PAGING_GRAPH_BAND_SHIFT)&3u : 0;
    first=Resume&PAGING_PERMUTATION_RESUME ? Resume&PAGING_GRAPH_ACTION_MASK : 0;
    if(bandIndex>=bandCount)goto Done;
    budget=PagingStreamCapacity(Free,Offset,BC250_GFX_PAGING_BUFFER_BYTES,
        gfx->PagingRing->max_dw,gfx->PagingRing->funcs->align_mask,
        bc250_sdma_fence_size(gfx->PagingRing,AMDGPU_FENCE_FLAG_INT));
    for(;bandIndex<bandCount;bandIndex++,first=0) {
        PAGING_PAGE_BAND* band=&bands[bandIndex];
        if(!PagingPageGraphPlan(sourceIndex+band->FirstPage,destinationIndex+band->FirstPage,
             (unsigned)band->PageCount,identityCount,
             readers,writer,queue,forward,moves,moveCapacity,maxBudget/required,&moveCount))goto Done;
        if(first>moveCount || (first==moveCount && first))goto Done;
        if(!moveCount)continue;
        batch=PagingPermutationBatch(moves,moveCount,first,(budget-used)/required,&last,&cycleSize);
        if(batch==PagingPermutationInvalid)goto Done;
        for(i=first;i<last;i++) {
            PAGING_U64 from=moves[i].source==PAGING_PERMUTATION_SCRATCH ? gfx->PagingCopyStaging.mc :
                (physical[moves[i].source]+band->Offset)|PAGING_SYSTEM_ADDRESS;
            PAGING_U64 to=moves[i].destination==PAGING_PERMUTATION_SCRATCH ? gfx->PagingCopyStaging.mc :
                (physical[moves[i].destination]+band->Offset)|PAGING_SYSTEM_ADDRESS;
            unsigned written=0;
            // StagingMc remains zero; each SAVE/RESTORE group owns cycle scratch.
            result=PagingEmit(&stream,(unsigned*)Buffer+used,budget-used,from,to,band->Bytes,&written);
            if(result!=BC250_SDMA_PAGING_OK || !written || written>required)goto Done;
            used+=written;
        }
        if(last<moveCount) {
            nextResume=PAGING_PERMUTATION_RESUME|(bandIndex<<PAGING_GRAPH_BAND_SHIFT)|last;
            *Written=used;*NextResume=used?nextResume:Resume;
            status=STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;goto Done;
        }
    }
    *Written=used;*NextResume=pages;status=STATUS_SUCCESS;
Done:
    ExReleasePushLockShared(&Device->GfxPagingLock);KeLeaveCriticalRegion();
    if(storage)ExFreePoolWithTag(storage,BC250_GFX_TAG);return status;
}

NTSTATUS GfxPagingBuildPageGraph(BC250_DEVICE* Device,const BC250_PAGING_ENDPOINT* Source,
    const BC250_PAGING_ENDPOINT* Destination,ULONGLONG Bytes,PVOID Buffer,
    ULONG Offset,ULONG Free,ULONG FreshBytes,unsigned Resume,ULONG* Written,unsigned* NextResume)
{
    return PagingBuildPageGraphCore(Device,0,Source,Destination,Bytes,Buffer,Offset,Free,FreshBytes,Resume,Written,NextResume);
}

NTSTATUS GfxPagingBuildVirtualPageGraph(BC250_DEVICE* Device,ULONGLONG Root,
    ULONGLONG Source,ULONGLONG Destination,ULONGLONG Bytes,PVOID Buffer,
    ULONG Offset,ULONG Free,ULONG FreshBytes,unsigned Resume,ULONG* Written,unsigned* NextResume)
{
    BC250_PAGING_ENDPOINT source={0},destination={0};
    *Written=0;*NextResume=Resume;
    if(!Root)return STATUS_INVALID_PARAMETER;
    source.Address=Source;destination.Address=Destination;source.Length=destination.Length=Bytes;
    return PagingBuildPageGraphCore(Device,Root,&source,&destination,Bytes,Buffer,Offset,Free,FreshBytes,Resume,Written,NextResume);
}

// Exact caller-owned storage requirement, including unaligned endpoints. The
// system paging context can reserve its documented VA bound before admission.
SIZE_T GfxPagingCaptureStorageSize(ULONGLONG Source,ULONGLONG Destination,ULONGLONG Bytes)
{
    SIZE_T work,capture;unsigned pages,sourceCount,destinationCount;
    if(!Bytes || Bytes>MAXULONGLONG-Source || Bytes>MAXULONGLONG-Destination ||
       Bytes/PAGE_SIZE>0x0aaaaaa9u)return 0;
    sourceCount=(unsigned)((Bytes+(Source&4095)+4095)/4096);
    destinationCount=(unsigned)((Bytes+(Destination&4095)+4095)/4096);
    pages=sourceCount>destinationCount?sourceCount:destinationCount;
    work=(SIZE_T)pages*(8*sizeof(unsigned)+3*sizeof(PAGING_PAGE_MOVE));
    capture=(SIZE_T)pages*(2*sizeof(PAGING_U64)+2*sizeof(PAGING_PAGE_IDENTITY));
    if(work<capture)work=capture;
    return sizeof(PAGING_GRAPH_CAPTURE)+work+(SIZE_T)pages*(2*sizeof(PAGING_U64)+2*sizeof(unsigned)+4);
}

// Capture once, before any table-changing copy can be accepted. Later batches
// use physical identities; neither the root nor an OS pointer is resolved again.
NTSTATUS GfxPagingCaptureVirtualGraphInPlace(BC250_DEVICE* Device,ULONGLONG Root,
    ULONGLONG Source,ULONGLONG Destination,ULONGLONG Bytes,ULONG FreshBytes,PVOID Storage,SIZE_T StorageBytes,
    PAGING_GRAPH_CAPTURE** Capture)
{
    PAGING_GRAPH_CAPTURE* c=NULL;BC250_PHYSICAL_STREAM stream;
    BC250_GFX* gfx;PAGING_PAGE_IDENTITY* identities;
    PAGING_U64 *sources,*destinations;unsigned char *sourceSystem,*destinationSystem;
    unsigned pages,i,j,offset=(unsigned)(Source&4095),query=0,required=0,capacity,moves=0;
    unsigned sourceCount,destinationCount;
    ULONGLONG position=0,scratchPhysical,probe=0;SIZE_T workBytes,captureBytes;int result;
    NTSTATUS status=STATUS_INVALID_PARAMETER;
    *Capture=NULL;
    captureBytes=GfxPagingCaptureStorageSize(Source,Destination,Bytes);
    if(!Device || !Root || !captureBytes || !Storage || StorageBytes<captureBytes ||
       ((SIZE_T)Storage&(sizeof(ULONGLONG)-1)))return status;
    sourceCount=(unsigned)((Bytes+offset+4095)/4096);
    destinationCount=(unsigned)((Bytes+(Destination&4095)+4095)/4096);
    pages=sourceCount>destinationCount?sourceCount:destinationCount;
    // Capture temporaries die after normalization. Reuse that storage for the
    // planner arrays and cached moves; persistent identities remain disjoint.
    workBytes=(SIZE_T)pages*(8*sizeof(unsigned)+3*sizeof(PAGING_PAGE_MOVE));
    captureBytes=(SIZE_T)pages*(2*sizeof(PAGING_U64)+2*sizeof(PAGING_PAGE_IDENTITY));
    if(workBytes<captureBytes)workBytes=captureBytes;
    captureBytes=sizeof(*c)+workBytes+(SIZE_T)pages*(2*sizeof(PAGING_U64)+2*sizeof(unsigned)+4);
    // Caller owns the storage on both success and failure. Reused storage must
    // not carry old tokens, cursors, domain flags or planner state into a capture.
    c=(PAGING_GRAPH_CAPTURE*)Storage;
    RtlZeroMemory(c,captureBytes);
    c->Linear=offset!=(Destination&4095);c->SourcePageCount=sourceCount;c->DestinationPageCount=destinationCount;
    c->PageCount=pages;c->Owner.Root=Root;c->Owner.Source=Source;c->Owner.Destination=Destination;c->Owner.Bytes=Bytes;
    sources=(PAGING_U64*)(c+1);destinations=sources+pages;
    identities=(PAGING_PAGE_IDENTITY*)(destinations+pages);
    c->Readers=(unsigned*)(c+1);c->Writer=c->Readers+pages*2;
    c->Queue=c->Writer+pages*2;c->Forward=c->Queue+pages*2;c->Moves=(PAGING_PAGE_MOVE*)(c->Forward+pages*2);
    c->Pages=(PAGING_U64*)((PUCHAR)(c+1)+workBytes);
    c->SourceIndex=(unsigned*)(c->Pages+pages*2);c->DestinationIndex=c->SourceIndex+pages;
    sourceSystem=(unsigned char*)(c->DestinationIndex+pages);destinationSystem=sourceSystem+pages;c->SystemPages=destinationSystem+pages;
    KeEnterCriticalRegion();ExAcquirePushLockShared(&Device->GfxPagingLock);
    gfx=(BC250_GFX*)Device->Gfx;
    if(!gfx || !gfx->PagingReady || !gfx->PagingRing || !gfx->PagingDevicePtr || gfx->PagingCopyStaging.size<PAGE_SIZE ||
       gfx->PagingCopyStaging.mc<Device->VramMcBase ||
       gfx->PagingCopyStaging.mc-Device->VramMcBase>MAXULONGLONG-(ULONGLONG)Device->VramPhysical.QuadPart)goto Done;
    scratchPhysical=gfx->PagingCopyStaging.mc-Device->VramMcBase+(ULONGLONG)Device->VramPhysical.QuadPart;
    c->ScratchMc=gfx->PagingCopyStaging.mc;c->VramMcBase=Device->VramMcBase;c->VramPhysical=(ULONGLONG)Device->VramPhysical.QuadPart;
    RtlZeroMemory(&stream,sizeof(stream));stream.Common.Device=Device;stream.Common.Gfx=gfx;stream.Common.Root=Root;
    stream.Common.Payload=&query;
    for(j=0;j<2;j++) {
        ULONGLONG address=j?Destination:Source;
        PAGING_U64* addresses=j?destinations:sources;
        unsigned char* systems=j?destinationSystem:sourceSystem;
        unsigned count=j?destinationCount:sourceCount;
        position=0;
        for(i=0;i<count;i++) {
            unsigned chunk=(unsigned)(4096-((address+position)&4095));
            if(chunk>Bytes-position)chunk=(unsigned)(Bytes-position);
            if(!PagingResolve(&stream.Common,address+position,chunk,addresses+i))goto Done;
            systems[i]=(unsigned char)((addresses[i]&PAGING_SYSTEM_ADDRESS)!=0);
            if(systems[i])probe=addresses[i]&~4095ull;
            addresses[i]=systems[i]?addresses[i]&~PAGING_SYSTEM_ADDRESS:
                addresses[i]-Device->VramMcBase+(ULONGLONG)Device->VramPhysical.QuadPart;
            addresses[i]&=~4095ull;
            if(addresses[i]==scratchPhysical)goto Done;
            position+=chunk;
        }
        // Normalize accepts equal-length lists; padding aliases the final real
        // page and is excluded from direction analysis and slice selection.
        for(;i<pages;i++){addresses[i]=addresses[count-1];systems[i]=systems[count-1];}
    }
    if(!PagingPageGraphNormalize(sources,destinations,pages,identities,c->Pages,c->SourceIndex,c->DestinationIndex,&c->Identities))goto Done;
    if(!c->Linear && !PagingPageBands(offset,Bytes,c->Bands,&c->BandCount))goto Done;
    for(i=0;i<c->Identities;i++)c->SystemPages[i]=2;
    for(i=0;i<pages;i++)for(j=0;j<2;j++) {
        unsigned at=j?c->DestinationIndex[i]:c->SourceIndex[i];
        unsigned char system=j?destinationSystem[i]:sourceSystem[i];
        // A single physical identity must have a consistent access/cache domain.
        // Supporting conflicting local/system views needs a proven alias policy.
        if(c->SystemPages[at]!=2 && c->SystemPages[at]!=system){status=STATUS_NOT_SUPPORTED;goto Done;}
        c->SystemPages[at]=system;
    }
    if(c->Linear) {
        int backward=0;
        // Readers and Writer are contiguous: together hold at least 2*Identities.
        if(!PagingPageAliasDirection(c->SourceIndex,sourceCount,c->DestinationIndex,destinationCount,
            c->Identities,c->Readers,offset,(unsigned)(Destination&4095),&backward)) {
            status=STATUS_NOT_SUPPORTED;goto Done;
        }
        c->Backward=(unsigned)backward;
        *Capture=c;c=NULL;status=STATUS_SUCCESS;goto Done;
    }
    if(!probe)probe=sources[0]-(ULONGLONG)Device->VramPhysical.QuadPart+Device->VramMcBase;
    result=PagingEmit(&stream,&query,0,probe,gfx->PagingCopyStaging.mc,PAGE_SIZE,&required);
    if(result!=BC250_SDMA_PAGING_INSUFFICIENT || !required)goto Done;
    if(FreshBytes>BC250_GFX_PAGING_BUFFER_BYTES)FreshBytes=BC250_GFX_PAGING_BUFFER_BYTES;
    capacity=PagingStreamCapacity(FreshBytes,0,BC250_GFX_PAGING_BUFFER_BYTES,
        gfx->PagingRing->max_dw,gfx->PagingRing->funcs->align_mask,
        bc250_sdma_fence_size(gfx->PagingRing,AMDGPU_FENCE_FLAG_INT));
    c->RequiredDwords=required;c->MaxAtomicMoves=capacity/required;
    if(c->MaxAtomicMoves<3){status=STATUS_NOT_SUPPORTED;goto Done;}
    for(i=0;i<c->BandCount;i++) {
        PAGING_PAGE_BAND* band=c->Bands+i;
        if(!PagingPageGraphPlan(c->SourceIndex+band->FirstPage,c->DestinationIndex+band->FirstPage,
            (unsigned)band->PageCount,c->Identities,c->Readers,c->Writer,c->Queue,c->Forward,
            c->Moves,pages*3,c->MaxAtomicMoves,&moves))goto Done;
        c->PlannedBand=i;c->MoveCount=moves;
    }
    *Capture=c;c=NULL;status=STATUS_SUCCESS;
Done:
    ExReleasePushLockShared(&Device->GfxPagingLock);KeLeaveCriticalRegion();
    return status;
}

// Transitional allocating adapter. Context reservation will call the in-place
// core directly; the current DDI route still owns this allocation/failure policy.
NTSTATUS GfxPagingCaptureVirtualGraph(BC250_DEVICE* Device,ULONGLONG Root,
    ULONGLONG Source,ULONGLONG Destination,ULONGLONG Bytes,ULONG FreshBytes,PAGING_GRAPH_CAPTURE** Capture)
{
    SIZE_T bytes=GfxPagingCaptureStorageSize(Source,Destination,Bytes);
    PVOID storage;NTSTATUS status;
    *Capture=NULL;
    if(!Device || !Root || !bytes)return STATUS_INVALID_PARAMETER;
    storage=ExAllocatePool2(POOL_FLAG_PAGED,bytes,BC250_GFX_TAG);
    if(!storage)return STATUS_INSUFFICIENT_RESOURCES;
    status=GfxPagingCaptureVirtualGraphInPlace(Device,Root,Source,Destination,Bytes,FreshBytes,storage,bytes,Capture);
    if(NT_SUCCESS(status))(*Capture)->Owner.PoolTag=BC250_GFX_TAG;
    else ExFreePoolWithTag(storage,BC250_GFX_TAG);
    return status;
}

// Progress counts accepted bytes in traversal order, not a VA offset.
BOOLEAN GfxPagingCapturedLinearSlice(const PAGING_GRAPH_CAPTURE* Capture,ULONGLONG Progress,
    BC250_PAGING_COPY_SLICE* Slice,ULONGLONG* NextProgress)
{
    ULONGLONG position,source,destination,left;
    unsigned count,room,si,di;
    RtlZeroMemory(Slice,sizeof(*Slice));*NextProgress=Progress;
    if(!Capture || !Capture->Linear || Progress>=Capture->Owner.Bytes)return FALSE;
    left=Capture->Owner.Bytes-Progress;
    position=Capture->Backward?left:Progress;
    source=(Capture->Owner.Source&4095)+position;
    destination=(Capture->Owner.Destination&4095)+position;
    if(Capture->Backward) {
        count=(unsigned)((source-1)&4095)+1;room=(unsigned)((destination-1)&4095)+1;
    } else {count=4096-(unsigned)(source&4095);room=4096-(unsigned)(destination&4095);}
    if(count>room)count=room;if(count>left)count=(unsigned)left;
    if(Capture->Backward){source-=count;destination-=count;}
    if(source/4096>=Capture->SourcePageCount || destination/4096>=Capture->DestinationPageCount)return FALSE;
    si=Capture->SourceIndex[(unsigned)(source/4096)];di=Capture->DestinationIndex[(unsigned)(destination/4096)];
    Slice->SourcePhysical=Capture->Pages[si]+(source&4095);
    Slice->DestinationPhysical=Capture->Pages[di]+(destination&4095);
    Slice->SourceSystem=Capture->SystemPages[si];Slice->DestinationSystem=Capture->SystemPages[di];
    Slice->Bytes=count;*NextProgress=Progress+count;return TRUE;
}

NTSTATUS GfxPagingEmitCapturedLinear(BC250_DEVICE* Device,const PAGING_GRAPH_CAPTURE* Capture,
    PVOID Buffer,ULONG Offset,ULONG Free,ULONG* Written,BC250_PAGING_COPY_SLICE* Slice,ULONGLONG* NextProgress)
{
    BC250_PHYSICAL_STREAM stream;BC250_GFX* gfx;BC250_PAGING_COPY_SLICE candidate;
    ULONGLONG next,mc[2],pa[2];unsigned budget,written=0,i;int overlap,result;
    NTSTATUS status=STATUS_INVALID_PARAMETER;
    *Written=0;RtlZeroMemory(Slice,sizeof(*Slice));*NextProgress=Capture?Capture->Progress:0;
    if(!Device || !Buffer || (Offset&3) || Offset>BC250_GFX_PAGING_BUFFER_BYTES ||
       !GfxPagingCapturedLinearSlice(Capture,Capture?Capture->Progress:0,&candidate,&next))return status;
    KeEnterCriticalRegion();ExAcquirePushLockShared(&Device->GfxPagingLock);
    gfx=(BC250_GFX*)Device->Gfx;
    if(!gfx || !gfx->PagingReady || !gfx->PagingRing || !gfx->PagingDevicePtr ||
       gfx->PagingCopyStaging.size<PAGE_SIZE || gfx->PagingCopyStaging.mc!=Capture->ScratchMc ||
       Device->VramMcBase!=Capture->VramMcBase || (ULONGLONG)Device->VramPhysical.QuadPart!=Capture->VramPhysical)goto Done;
    pa[0]=candidate.SourcePhysical;pa[1]=candidate.DestinationPhysical;
    for(i=0;i<2;i++) {
        if(i?candidate.DestinationSystem:candidate.SourceSystem)mc[i]=pa[i]|PAGING_SYSTEM_ADDRESS;
        else if(!PagingPhysicalToMc(pa[i],candidate.Bytes,Capture->VramPhysical,Capture->VramMcBase,Device->VramLength,mc+i))goto Done;
    }
    overlap=pa[0]<=pa[1]?pa[1]-pa[0]<candidate.Bytes:pa[0]-pa[1]<candidate.Bytes;
    RtlZeroMemory(&stream,sizeof(stream));stream.Common.Device=Device;stream.Common.Gfx=gfx;
    stream.Common.Payload=(unsigned*)Buffer;stream.Common.CommandOffset=Offset;
    budget=PagingStreamCapacity(Free,Offset,BC250_GFX_PAGING_BUFFER_BYTES,gfx->PagingRing->max_dw,
        gfx->PagingRing->funcs->align_mask,bc250_sdma_fence_size(gfx->PagingRing,AMDGPU_FENCE_FLAG_INT));
    if(overlap && !candidate.SourceSystem && !candidate.DestinationSystem) {
        ULONGLONG marker=bc250_sdma_fence_addr(gfx->PagingDevicePtr,BC250_PAGING_MARKER_SLOT);
        if(!marker)goto Done;
        result=bc250_sdma_paging_copy_bytes(gfx->PagingDevicePtr,(u32*)Buffer,budget,mc[0],mc[1],candidate.Bytes,
            gfx->PagingCopyStaging.mc,marker,1u+3u*(Offset/4u),&written);
    } else {
        if(overlap)stream.Common.StagingMc=gfx->PagingCopyStaging.mc;
        result=PagingEmit(&stream,(unsigned*)Buffer,budget,mc[0],mc[1],candidate.Bytes,&written);
    }
    if(result==BC250_SDMA_PAGING_INSUFFICIENT){status=STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;goto Done;}
    if(result!=BC250_SDMA_PAGING_OK)goto Done;
    *Written=written;*Slice=candidate;*NextProgress=next;status=STATUS_SUCCESS;
Done:
    ExReleasePushLockShared(&Device->GfxPagingLock);KeLeaveCriticalRegion();return status;
}

int GfxPagingPlanCapturedGraph(PAGING_GRAPH_CAPTURE* Capture,unsigned Band,unsigned Action,
    unsigned MaxMoves,PAGING_GRAPH_BATCH* Batch,unsigned* NextBand,unsigned* NextAction)
{
    unsigned count=0,next=0,required=0;int result;
    RtlZeroMemory(Batch,sizeof(*Batch));*NextBand=Band;*NextAction=Action;
    if(!Capture || Band>Capture->BandCount || (Band==Capture->BandCount && Action))return PagingPermutationInvalid;
    for(;Band<Capture->BandCount;Band++,Action=0) {
        PAGING_PAGE_BAND* band=Capture->Bands+Band;
        // A resumed batch uses the same immutable graph and atomic budget.
        // Rebuild only when moving to a different byte band, never per DMA buffer.
        if(Capture->PlannedBand!=Band) {
            if(!PagingPageGraphPlan(Capture->SourceIndex+band->FirstPage,Capture->DestinationIndex+band->FirstPage,
                (unsigned)band->PageCount,Capture->Identities,Capture->Readers,Capture->Writer,Capture->Queue,Capture->Forward,
                Capture->Moves,Capture->PageCount*3,Capture->MaxAtomicMoves,&count))return PagingPermutationInvalid;
            Capture->PlannedBand=Band;Capture->MoveCount=count;
        }
        count=Capture->MoveCount;
        if(Action>count)return PagingPermutationInvalid;
        if(!count)continue;
        result=PagingPermutationBatch(Capture->Moves,count,Action,MaxMoves,&next,&required);
        if(result==PagingPermutationInvalid || result==PagingPermutationNeedCycle)return result;
        Batch->Pages=Capture->Pages;Batch->SystemPages=Capture->SystemPages;Batch->Identities=Capture->Identities;
        Batch->Moves=Capture->Moves+Action;Batch->Count=next-Action;Batch->Offset=band->Offset;Batch->Bytes=band->Bytes;
        *NextBand=next==count?Band+1:Band;*NextAction=next==count?0:next;
        return *NextBand==Capture->BandCount?PagingPermutationDone:PagingPermutationMore;
    }
    *NextBand=Band;*NextAction=0;return PagingPermutationDone;
}

// Emit only from retained identities. Batch and proposed cursor become usable
// together on success; publication, not construction, advances the owner cursor.
NTSTATUS GfxPagingEmitCapturedGraph(BC250_DEVICE* Device,PAGING_GRAPH_CAPTURE* Capture,
    unsigned Band,unsigned Action,PVOID Buffer,ULONG Offset,ULONG Free,ULONG FreshBytes,ULONG* Written,
    PAGING_GRAPH_BATCH* Batch,unsigned* NextBand,unsigned* NextAction)
{
    BC250_PHYSICAL_STREAM stream;BC250_GFX* gfx;
    PAGING_GRAPH_BATCH batch;unsigned nextBand=Band,nextAction=Action;
    unsigned budget,fresh,i,used=0;int result;
    NTSTATUS status=STATUS_INVALID_PARAMETER;
    *Written=0;*NextBand=Band;*NextAction=Action;RtlZeroMemory(Batch,sizeof(*Batch));
    if(!Device || !Capture || !Buffer || (Offset&3) || Offset>BC250_GFX_PAGING_BUFFER_BYTES || !Capture->RequiredDwords)return status;
    KeEnterCriticalRegion();ExAcquirePushLockShared(&Device->GfxPagingLock);
    gfx=(BC250_GFX*)Device->Gfx;
    if(!gfx || !gfx->PagingReady || !gfx->PagingRing || !gfx->PagingDevicePtr ||
       gfx->PagingCopyStaging.size<PAGE_SIZE || gfx->PagingCopyStaging.mc!=Capture->ScratchMc ||
       Device->VramMcBase!=Capture->VramMcBase || (ULONGLONG)Device->VramPhysical.QuadPart!=Capture->VramPhysical)goto Done;
    if(FreshBytes>BC250_GFX_PAGING_BUFFER_BYTES)FreshBytes=BC250_GFX_PAGING_BUFFER_BYTES;
    fresh=PagingStreamCapacity(FreshBytes,0,BC250_GFX_PAGING_BUFFER_BYTES,
        gfx->PagingRing->max_dw,gfx->PagingRing->funcs->align_mask,
        bc250_sdma_fence_size(gfx->PagingRing,AMDGPU_FENCE_FLAG_INT));
    if(Capture->MaxAtomicMoves>fresh/Capture->RequiredDwords)goto Done;
    budget=PagingStreamCapacity(Free,Offset,BC250_GFX_PAGING_BUFFER_BYTES,
        gfx->PagingRing->max_dw,gfx->PagingRing->funcs->align_mask,
        bc250_sdma_fence_size(gfx->PagingRing,AMDGPU_FENCE_FLAG_INT));
    result=GfxPagingPlanCapturedGraph(Capture,Band,Action,budget/Capture->RequiredDwords,&batch,&nextBand,&nextAction);
    if(result==PagingPermutationNeedCycle){status=STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;goto Done;}
    if(result!=PagingPermutationDone && result!=PagingPermutationMore)goto Done;
    RtlZeroMemory(&stream,sizeof(stream));stream.Common.Device=Device;stream.Common.Gfx=gfx;
    stream.Common.Payload=(unsigned*)Buffer;stream.Common.CommandOffset=Offset;
    for(i=0;i<batch.Count;i++) {
        unsigned ids[2]={batch.Moves[i].source,batch.Moves[i].destination};
        PAGING_U64 mc[2];unsigned side,written=0;
        for(side=0;side<2;side++) {
            if(ids[side]==PAGING_PERMUTATION_SCRATCH)mc[side]=gfx->PagingCopyStaging.mc;
            else if(batch.SystemPages[ids[side]]) {
                if(!gfx->PagingWindowReady)goto Done;
                mc[side]=(batch.Pages[ids[side]]+batch.Offset)|PAGING_SYSTEM_ADDRESS;
            } else if(!PagingPhysicalToMc(batch.Pages[ids[side]]+batch.Offset,batch.Bytes,
                Capture->VramPhysical,Capture->VramMcBase,Device->VramLength,&mc[side]))goto Done;
        }
        result=PagingEmit(&stream,(unsigned*)Buffer+used,budget-used,mc[0],mc[1],batch.Bytes,&written);
        if(result!=BC250_SDMA_PAGING_OK || !written || written>Capture->RequiredDwords)goto Done;
        used+=written;
    }
    *Written=used;*Batch=batch;*NextBand=nextBand;*NextAction=nextAction;status=STATUS_SUCCESS;
Done:
    ExReleasePushLockShared(&Device->GfxPagingLock);KeLeaveCriticalRegion();
    return status;
}

// Validate the complete requested interval before the first batch can escape.
// O(1): PFN contents are still checked page by page under the OS MDL lifetime.
BOOLEAN GfxPagingEndpointValid(const BC250_DEVICE* Device,
    const BC250_PAGING_ENDPOINT* Endpoint, ULONGLONG Bytes)
{
    ULONGLONG start,end,begin;
    if (!Endpoint || !Bytes || Bytes>Endpoint->Length) return FALSE;
    if (Endpoint->Aperture) {
        ULONGLONG base=Device->WddmAperture.mc,length=Device->WddmAperture.bytes;
        return !Endpoint->Mdl && Endpoint->Address>=base && Endpoint->Address-base<length &&
            Bytes<=length-(Endpoint->Address-base) && Bytes<=MAXULONGLONG-Endpoint->Address;
    }
    if (Endpoint->Mdl) {
        begin=MmGetMdlByteOffset(Endpoint->Mdl);
        if (sizeof(PFN_NUMBER)!=sizeof(PAGING_U64) ||
            begin>=PAGE_SIZE || !MmGetMdlByteCount(Endpoint->Mdl)) return FALSE;
        end=begin+(ULONGLONG)MmGetMdlByteCount(Endpoint->Mdl);
        start=(ULONGLONG)Endpoint->FirstPage<<PAGE_SHIFT;
        return start>=begin && start<end && Bytes<=end-start;
    }
    start=Endpoint->Address;
    if (start<Device->VramMcBase || start-Device->VramMcBase>=Device->VramLength ||
        Bytes>Device->VramLength-(start-Device->VramMcBase) ||
        Bytes>MAXULONGLONG-start) return FALSE;
    // The high bit is reserved for the internal system-page route marker.
    return ((start | (start+Bytes-1)) & PAGING_SYSTEM_ADDRESS)==0;
}

// PASSIVE_LEVEL. Endpoint selection/segment bounds and external resume encoding
// belong to the WDDM adapter. This builder never maps MDLs or takes ownership.
NTSTATUS GfxPagingBuildPhysical(_Inout_ BC250_DEVICE* Device,
    _In_opt_ const BC250_PAGING_ENDPOINT* Source, _In_ const BC250_PAGING_ENDPOINT* Destination,
    BOOLEAN Fill, ULONGLONG Bytes, ULONG Pattern, _Inout_ PVOID DmaBuffer,
    ULONG DmaBufferOffset, ULONG DmaBufferFree, ULONGLONG StartByte,
    _Out_ ULONG* DwordsWritten, _Out_ ULONGLONG* NextByte)
{
    BC250_PHYSICAL_STREAM stream;
    BC250_GFX* gfx;
    unsigned budget,written=0;
    PAGING_U64 next=StartByte,src=0,dst;
    NTSTATUS status=STATUS_INVALID_PARAMETER;
    int result;
    *DwordsWritten=0; *NextByte=StartByte;
    if (!DmaBuffer || !Destination || (!Fill && !Source) || !Bytes || StartByte>Bytes ||
        !GfxPagingEndpointValid(Device,Destination,Bytes) ||
        (!Fill && !GfxPagingEndpointValid(Device,Source,Bytes)) ||
        (DmaBufferOffset & 3u)!=0 || DmaBufferOffset>BC250_GFX_PAGING_BUFFER_BYTES)
        return status;
    dst=Destination->Mdl ? 0 : Destination->Address;
    if (!Fill) src=Source->Mdl ? 0 : Source->Address;
    KeEnterCriticalRegion();
    ExAcquirePushLockShared(&Device->GfxPagingLock);
    gfx=(BC250_GFX*)Device->Gfx;
    if (!gfx || !gfx->PagingReady || !gfx->PagingDevicePtr || !gfx->PagingRing) goto Done;
    RtlZeroMemory(&stream,sizeof(stream));
    stream.Common.Device=Device;stream.Common.Gfx=gfx;
    stream.Common.Fill=Fill;stream.Common.Pattern=Pattern;
    stream.Common.Payload=(unsigned*)DmaBuffer;stream.Common.CommandOffset=DmaBufferOffset;
    stream.Source=Source;stream.Destination=Destination;
    budget=PagingStreamCapacity(DmaBufferFree,DmaBufferOffset,BC250_GFX_PAGING_BUFFER_BYTES,
        gfx->PagingRing->max_dw,gfx->PagingRing->funcs->align_mask,
        bc250_sdma_fence_size(gfx->PagingRing,AMDGPU_FENCE_FLAG_INT));
    result=PagingStreamBuildEndpoints64(&stream,PagingResolveSource,PagingResolveDestination,
        PagingEmit,Fill,src,dst,Bytes,StartByte,(unsigned*)DmaBuffer,budget,&written,&next);
    if (result!=PagingStreamDone && result!=PagingStreamMore) goto Done;
    *DwordsWritten=written;*NextByte=next;
    status=result==PagingStreamMore ? STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER : STATUS_SUCCESS;
Done:
    ExReleasePushLockShared(&Device->GfxPagingLock);
    KeLeaveCriticalRegion();
    return status;
}

// Capture the same identities used by this one-page packet transaction. No
// shadow change occurs here; publication owns the later logical commit.
static NTSTATUS PagingBuildCopyPageCore(BC250_DEVICE* Device, ULONGLONG Root, const BC250_PAGING_ENDPOINT* Source,
    const BC250_PAGING_ENDPOINT* Destination, ULONGLONG Progress, ULONG Bytes, BOOLEAN ForceSnapshot,
    PVOID Buffer, ULONG Offset, ULONG Free, ULONG* Written, BC250_PAGING_COPY_SLICE* Slice)
{
    BC250_PHYSICAL_STREAM stream;
    BC250_PAGING_COPY_SLICE candidate;
    BC250_GFX* gfx;
    PAGING_U64 src,dst,srcMc,dstMc;
    unsigned budget,written=0;
    NTSTATUS status=STATUS_INVALID_PARAMETER;
    int overlap,result;
    *Written=0;RtlZeroMemory(Slice,sizeof(*Slice));
    if (!Buffer || !Source || !Destination || !Bytes || Progress>MAXULONGLONG-Bytes ||
        (Offset&3)!=0 || Offset>BC250_GFX_PAGING_BUFFER_BYTES) return status;
    if (Root) {
        if (Source->Mdl || Destination->Mdl ||
            Source->Address>MAXULONGLONG-(Progress+Bytes) ||
            Destination->Address>MAXULONGLONG-(Progress+Bytes)) return status;
    } else if (!GfxPagingEndpointValid(Device,Source,Progress+Bytes) ||
               !GfxPagingEndpointValid(Device,Destination,Progress+Bytes)) return status;
    src=(Source->Mdl?0:Source->Address)+Progress;
    dst=(Destination->Mdl?0:Destination->Address)+Progress;
    if (Bytes>PAGE_SIZE-(src&(PAGE_SIZE-1)) || Bytes>PAGE_SIZE-(dst&(PAGE_SIZE-1))) return status;
    KeEnterCriticalRegion();
    ExAcquirePushLockShared(&Device->GfxPagingLock);
    gfx=(BC250_GFX*)Device->Gfx;
    if (!gfx || !gfx->PagingReady || !gfx->PagingRing || !gfx->PagingDevicePtr) goto Done;
    RtlZeroMemory(&stream,sizeof(stream));RtlZeroMemory(&candidate,sizeof(candidate));
    stream.Common.Device=Device;stream.Common.Gfx=gfx;stream.Common.Payload=(unsigned*)Buffer;
    stream.Common.CommandOffset=Offset;stream.Source=Source;stream.Destination=Destination;
    stream.Common.Root=Root;
    if (Root) {
        if (!PagingResolve(&stream.Common,src,Bytes,&srcMc) ||
            !PagingResolve(&stream.Common,dst,Bytes,&dstMc)) goto Done;
    } else if (!PagingResolveSource(&stream,src,Bytes,&srcMc) ||
               !PagingResolveDestination(&stream,dst,Bytes,&dstMc)) goto Done;
    candidate.SourceSystem=(srcMc&PAGING_SYSTEM_ADDRESS)!=0;
    candidate.DestinationSystem=(dstMc&PAGING_SYSTEM_ADDRESS)!=0;
    candidate.SourcePhysical=candidate.SourceSystem ? srcMc&~PAGING_SYSTEM_ADDRESS : srcMc-Device->VramMcBase;
    candidate.DestinationPhysical=candidate.DestinationSystem ? dstMc&~PAGING_SYSTEM_ADDRESS : dstMc-Device->VramMcBase;
    if (!candidate.SourceSystem) {
        if (candidate.SourcePhysical>MAXULONGLONG-(ULONGLONG)Device->VramPhysical.QuadPart) goto Done;
        candidate.SourcePhysical+=(ULONGLONG)Device->VramPhysical.QuadPart;
    }
    if (!candidate.DestinationSystem) {
        if (candidate.DestinationPhysical>MAXULONGLONG-(ULONGLONG)Device->VramPhysical.QuadPart) goto Done;
        candidate.DestinationPhysical+=(ULONGLONG)Device->VramPhysical.QuadPart;
    }
    overlap=candidate.SourcePhysical<=candidate.DestinationPhysical ?
        candidate.DestinationPhysical-candidate.SourcePhysical<Bytes :
        candidate.SourcePhysical-candidate.DestinationPhysical<Bytes;
    // Preserve aliased system data while both GART mappings remain active.
    if ((overlap || ForceSnapshot) && (candidate.SourceSystem || candidate.DestinationSystem)) {
        if (gfx->PagingCopyStaging.size<PAGE_SIZE || !gfx->PagingCopyStaging.mc) goto Done;
        stream.Common.StagingMc=gfx->PagingCopyStaging.mc;
    }
    budget=PagingStreamCapacity(Free,Offset,BC250_GFX_PAGING_BUFFER_BYTES,gfx->PagingRing->max_dw,
        gfx->PagingRing->funcs->align_mask,bc250_sdma_fence_size(gfx->PagingRing,AMDGPU_FENCE_FLAG_INT));
    if ((overlap || ForceSnapshot) && !candidate.SourceSystem && !candidate.DestinationSystem) {
        ULONGLONG marker=bc250_sdma_fence_addr(gfx->PagingDevicePtr,BC250_PAGING_MARKER_SLOT);
        if (!marker || gfx->PagingCopyStaging.size<PAGE_SIZE) goto Done;
        result=bc250_sdma_paging_copy_bytes(gfx->PagingDevicePtr,(u32*)Buffer,budget,srcMc,dstMc,Bytes,
            gfx->PagingCopyStaging.mc,marker,1u+3u*(Offset/4u),&written);
    } else result=PagingEmit(&stream,(unsigned*)Buffer,budget,srcMc,dstMc,Bytes,&written);
    if (result==BC250_SDMA_PAGING_INSUFFICIENT) {status=STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;goto Done;}
    if (result!=BC250_SDMA_PAGING_OK) goto Done;
    candidate.Bytes=Bytes;*Slice=candidate;*Written=written;status=STATUS_SUCCESS;
Done:
    ExReleasePushLockShared(&Device->GfxPagingLock);
    KeLeaveCriticalRegion();
    return status;
}

NTSTATUS GfxPagingBuildCopyPageEx(BC250_DEVICE* Device, const BC250_PAGING_ENDPOINT* Source,
    const BC250_PAGING_ENDPOINT* Destination, ULONGLONG Progress, ULONG Bytes, BOOLEAN ForceSnapshot,
    PVOID Buffer, ULONG Offset, ULONG Free, ULONG* Written, BC250_PAGING_COPY_SLICE* Slice)
{
    return PagingBuildCopyPageCore(Device,0,Source,Destination,Progress,Bytes,ForceSnapshot,
        Buffer,Offset,Free,Written,Slice);
}

// Resolve both VAs under the same engine lifetime lock and return exactly the
// identities encoded in the packet. Whole-transfer ordering belongs to the caller.
NTSTATUS GfxPagingBuildVirtualCopyPage(BC250_DEVICE* Device, ULONGLONG Root,
    ULONGLONG SourceVa, ULONGLONG DestinationVa, ULONG Bytes, BOOLEAN ForceSnapshot,
    PVOID Buffer, ULONG Offset, ULONG Free, ULONG* Written, BC250_PAGING_COPY_SLICE* Slice)
{
    BC250_PAGING_ENDPOINT source,destination;
    *Written=0;RtlZeroMemory(Slice,sizeof(*Slice));
    if (!Root) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(&source,sizeof(source));RtlZeroMemory(&destination,sizeof(destination));
    source.Address=SourceVa;destination.Address=DestinationVa;
    return PagingBuildCopyPageCore(Device,Root,&source,&destination,0,Bytes,ForceSnapshot,
        Buffer,Offset,Free,Written,Slice);
}

// Build in OS-owned aperture DMA memory. CSA is outside the executable IB.
// A192-byte minimum span pays for the worst34DWORD root/TLB/IB ring expansion,
// so the existing whole-DMA ring budget also bounds mixed native/direct work.
NTSTATUS GfxPagingBuildNative(BC250_DEVICE* Device, BOOLEAN Fill, ULONGLONG Source,
    ULONGLONG Destination, ULONGLONG Total, ULONG Pattern, PVOID Buffer,
    ULONGLONG DmaBase, ULONG Offset, ULONG Free, ULONG Token, PAGING_NATIVE_RESULT* Built)
{
    BC250_GFX* gfx;
    ULONGLONG progress,startVa,begin;
    unsigned budget,minimum,capacity,used=0,next=Token;
    u32* ib;
    NTSTATUS status=STATUS_INVALID_PARAMETER;
    if(!Built)return status;
    RtlZeroMemory(Built,sizeof(*Built));Built->NextToken=Token;
    if(!Device || !Buffer || !DmaBase || ((DmaBase|Offset)&3u) ||
       DmaBase>MAXULONGLONG-Offset ||
       !PagingStreamTokenDecode(Fill,Source,Destination,Total,Token,&progress))return status;
    if(progress==Total)return STATUS_SUCCESS;
    startVa=DmaBase+Offset;begin=progress;
    KeEnterCriticalRegion();ExAcquirePushLockShared(&Device->GfxPagingLock);
    gfx=(BC250_GFX*)Device->Gfx;
    if(!gfx || !gfx->PagingReady || !gfx->PagingDevicePtr || !gfx->PagingRing)goto Done;
    budget=4u*PagingStreamCapacity(Free,Offset,BC250_GFX_PAGING_BUFFER_BYTES,gfx->PagingRing->max_dw,
        gfx->PagingRing->funcs->align_mask,bc250_sdma_fence_size(gfx->PagingRing,AMDGPU_FENCE_FLAG_INT));
    if(startVa>MAXULONGLONG-budget)goto Done;
    minimum=192u+((0u-(ULONG)(startVa+192u))&31u);
    if(budget<minimum){status=STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;goto Done;}
    Built->CsaOffset=(0u-(ULONG)startVa)&63u;
    Built->IbOffset=Built->CsaOffset+PAGING_PRIVATE_CSA_BYTES;
    capacity=((budget-Built->IbOffset)/4u)&~7u;
    ib=(u32*)((UCHAR*)Buffer+Built->IbOffset);
    RtlZeroMemory(Buffer,Built->IbOffset);
    while(progress<Total) {
        unsigned count=(unsigned)((Total-progress)>0x400000u ? 0x400000u : Total-progress);
        unsigned written=0,token;
        int result;
        // A partial packet boundary must be representable by the stateless
        // page-slice token. The final packet may finish inside a page.
        if(count<Total-progress)count-=(unsigned)((Destination+progress+count)&4095u);
        if(!count || !PagingStreamTokenEncode(Fill,Source,Destination,Total,progress+count,&token))goto Done;
        result=Fill ? bc250_sdma_paging_fill(gfx->PagingDevicePtr,ib+used,capacity-used,
                     Destination+progress,Pattern,count,&written) :
                     bc250_sdma_paging_copy(gfx->PagingDevicePtr,ib+used,capacity-used,
                     Source+progress,Destination+progress,count,&written);
        if(result==BC250_SDMA_PAGING_INSUFFICIENT)break;
        if(result!=BC250_SDMA_PAGING_OK)goto Done;
        used+=written;progress+=count;next=token;
    }
    if(!used){status=STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;goto Done;}
    while(used&7u)ib[used++]=gfx->PagingRing->funcs->nop;
    Built->IbDwords=used;Built->Bytes=Built->IbOffset+used*4u;
    if(Built->Bytes<minimum) {
        RtlZeroMemory((UCHAR*)Buffer+Built->Bytes,minimum-Built->Bytes);Built->Bytes=minimum;
    }
    Built->Moved=progress-begin;Built->NextToken=next;
    status=progress==Total ? STATUS_SUCCESS : STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
Done:
    ExReleasePushLockShared(&Device->GfxPagingLock);KeLeaveCriticalRegion();
    return status;
}

// Resolve exactly one page slice and return the identity used by its packets.
// The caller publishes its logical table effect before constructing another slice.
NTSTATUS GfxPagingBuildFillPage(BC250_DEVICE* Device, ULONGLONG Root, ULONGLONG Va,
    ULONG Bytes, ULONG Pattern, PVOID Buffer, ULONG Offset, ULONG Free,
    ULONG* Written, ULONGLONG* Physical, BOOLEAN* System)
{
    BC250_PAGING_STREAM stream;
    BC250_GFX* gfx;
    PAGING_U64 mc;
    unsigned budget,written=0;
    int result;
    NTSTATUS status=STATUS_INVALID_PARAMETER;
    *Written=0;*Physical=0;*System=FALSE;
    if (!Root || !Buffer || !Bytes || Bytes>PAGE_SIZE-(Va&(PAGE_SIZE-1)) ||
        ((Va|Bytes|Offset)&3)!=0 || Va>MAXULONGLONG-Bytes || Offset>BC250_GFX_PAGING_BUFFER_BYTES)
        return status;
    KeEnterCriticalRegion();
    ExAcquirePushLockShared(&Device->GfxPagingLock);
    gfx=(BC250_GFX*)Device->Gfx;
    if (!gfx || !gfx->PagingReady || !gfx->PagingDevicePtr || !gfx->PagingRing) goto Done;
    RtlZeroMemory(&stream,sizeof(stream));
    stream.Device=Device;stream.Gfx=gfx;stream.Root=Root;stream.Fill=TRUE;stream.Pattern=Pattern;
    stream.Payload=(unsigned*)Buffer;stream.CommandOffset=Offset;
    if (!PagingResolve(&stream,Va,Bytes,&mc)) goto Done;
    budget=PagingStreamCapacity(Free,Offset,BC250_GFX_PAGING_BUFFER_BYTES,gfx->PagingRing->max_dw,
        gfx->PagingRing->funcs->align_mask,bc250_sdma_fence_size(gfx->PagingRing,AMDGPU_FENCE_FLAG_INT));
    result=PagingEmit(&stream,(unsigned*)Buffer,budget,0,mc,Bytes,&written);
    if (result==BC250_SDMA_PAGING_INSUFFICIENT) { status=STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;goto Done; }
    if (result!=BC250_SDMA_PAGING_OK) goto Done;
    *System=(mc&PAGING_SYSTEM_ADDRESS)!=0;
    *Physical=*System ? mc&~PAGING_SYSTEM_ADDRESS :
        (ULONGLONG)Device->VramPhysical.QuadPart+(mc-Device->VramMcBase);
    *Written=written;status=STATUS_SUCCESS;
Done:
    ExReleasePushLockShared(&Device->GfxPagingLock);
    KeLeaveCriticalRegion();
    return status;
}

// Build one permanent aperture batch. OS MDLs describe page identities here,
// including partial boundary pages; byte-copy interval rules do not apply.
C_ASSERT(AMDGPU_PTE_ADDR_MASK == 0x0000FFFFFFFFF000ull);

NTSTATUS GfxPagingBuildAperture(BC250_DEVICE* Device, const BC250_PAGING_APERTURE_OP* Operation,
    ULONG StartPage, PVOID Buffer, ULONG Offset, ULONG Free, ULONG* Written, ULONG* NextPage)
{
    BC250_GFX* gfx;
    struct amdgpu_device* adev;
    PAGING_APERTURE live;
    ULONGLONG mc,table,pages=0,physical,flags,marker,addrMask;
    u64 entries[256];
    unsigned budget,count,i,written=0;
    NTSTATUS status=STATUS_INVALID_PARAMETER;
    int result;
    *Written=0;*NextPage=StartPage;
    if (!Device || !Operation || !Buffer || (Offset&3u) || Offset>BC250_GFX_PAGING_BUFFER_BYTES) return status;
    if (!Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile)) return STATUS_NOT_SUPPORTED;
    if (!PagingApertureRange(&Device->WddmAperture,Operation->FirstPage,Operation->PageCount,&mc,&table) ||
        StartPage>Operation->PageCount) return status;
    addrMask=Bc250ApertureValidAddrMask(Bc250DeviceProfileDmaAddressBits(Device->Profile));
    if (Operation->Unmap) {
        if ((Operation->DummyPhysical&~addrMask)!=0) return status;
    } else {
        ULONGLONG begin,end;
        if (!Operation->Mdl || sizeof(PFN_NUMBER)!=sizeof(PAGING_U64)) return status;
        begin=MmGetMdlByteOffset(Operation->Mdl);
        if (begin>=PAGE_SIZE || !MmGetMdlByteCount(Operation->Mdl)) return status;
        end=begin+(ULONGLONG)MmGetMdlByteCount(Operation->Mdl);
        pages=(end+PAGE_SIZE-1)>>PAGE_SHIFT;
        if (Operation->MdlOffset>=pages || Operation->PageCount>pages-Operation->MdlOffset) return status;
    }
    if (StartPage==Operation->PageCount) return STATUS_SUCCESS;
    KeEnterCriticalRegion();ExAcquirePushLockShared(&Device->GfxPagingLock);
    gfx=(BC250_GFX*)Device->Gfx;
    if (!gfx || !gfx->PagingReady || !gfx->PagingRing || !gfx->PagingDevicePtr) {
        status=STATUS_DEVICE_NOT_READY;goto Done;
    }
    adev=gfx->PagingDevicePtr;
    // The live GART must still hold the geometry this start advertised, at this start's size.
    if (!adev->gart.bo || !PagingApertureInit(adev->gmc.gart_start,adev->gmc.gart_size,
            adev->gart.bo->gpu_addr,adev->gart.table_size,Device->WddmAperture.bytes,&live) ||
        live.mc!=Device->WddmAperture.mc || live.table!=Device->WddmAperture.table ||
        live.bytes!=Device->WddmAperture.bytes) goto Done;
    budget=PagingStreamCapacity(Free,Offset,BC250_GFX_PAGING_BUFFER_BYTES,gfx->PagingRing->max_dw,
        gfx->PagingRing->funcs->align_mask,bc250_sdma_fence_size(gfx->PagingRing,AMDGPU_FENCE_FLAG_INT));
    budget &= ~gfx->PagingRing->funcs->align_mask;
    if (budget<32u) {status=STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;goto Done;}
    count=(budget-29u)/2u;
    if (count>RTL_NUMBER_OF(entries)) count=RTL_NUMBER_OF(entries);
    if (count>Operation->PageCount-StartPage) count=(unsigned)(Operation->PageCount-StartPage);
    flags=bc250_gart_pte_flags(adev);
    // Match amdgpu cached TT flags. Noncoherent map requests need no host snoop;
    // dummy pages retain the cached-page default, independently of previous flags.
    if (!Operation->Unmap && !Operation->CacheCoherent) flags &= ~AMDGPU_PTE_SNOOPED;
    for (i=0;i<count;i++) {
        if (Operation->Unmap) physical=Operation->DummyPhysical;
        else if (!PagingPageListAddress((const PAGING_U64*)MmGetMdlPfnArray(Operation->Mdl),
                (unsigned)pages,0,0,Operation->MdlOffset,
                ((ULONGLONG)StartPage+i)*PAGE_SIZE,PAGE_SIZE,&physical) ||
                 (physical&~addrMask)!=0) goto Done;
        entries[i]=bc250_gart_pte(physical,flags);
    }
    marker=bc250_sdma_fence_addr(adev,BC250_PAGING_MARKER_SLOT);
    result=bc250_sdma_paging_set_aperture(adev,(u32*)Buffer,budget,table+(ULONGLONG)StartPage*8,
        entries,count,marker,1u+3u*(Offset/4u),&written);
    if (result==BC250_SDMA_PAGING_OK) {
        *Written=written;*NextPage=StartPage+count;
        status=*NextPage==Operation->PageCount?STATUS_SUCCESS:STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    } else if (result==BC250_SDMA_PAGING_INSUFFICIENT) status=STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
Done:
    ExReleasePushLockShared(&Device->GfxPagingLock);KeLeaveCriticalRegion();
    return status;
}

// Shared lifetime lock excludes the first RUN and teardown. CPU initialization
// is allowed only before that first RUN, never merely because the ring is busy,
// failed or not ready again. Later updates are ordered GPU work with entry-based
// multipass progress (not command bytes). Scratch slot5 is reset at submission.
NTSTATUS GfxPagingBuildUpdate(_Inout_ BC250_DEVICE* Device,
                             _In_ const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE* Update,
                             _Inout_ PVOID DmaBuffer, ULONG DmaBufferOffset, ULONG DmaBufferFree,
                             ULONG StartEntry, _Out_ ULONG* DwordsWritten, _Out_ ULONG* NextEntry,
                             _Out_ BC250_WDDM_PAGING_UNSUPPORTED* Unsupported)
{
    BC250_GFX* gfx;
    ULONGLONG entries[480], physical, mc; // keep fixed kernel frame below4096bytes
    unsigned budget, count, slots, written = 0;
    u64 scratch;
    int result;
    NTSTATUS status = STATUS_SUCCESS;
    *DwordsWritten = 0; *NextEntry = StartEntry; *Unsupported = BC250PagingSupported;
    if (Update == NULL || Update->NumPageTableEntries == 0 || Update->NumPageTableEntries > 512 ||
        StartEntry >= Update->NumPageTableEntries || DmaBuffer == NULL ||
        (DmaBufferOffset & 3u) != 0 || DmaBufferOffset > BC250_GFX_PAGING_BUFFER_BYTES)
        return STATUS_INVALID_PARAMETER;
    KeEnterCriticalRegion();
    ExAcquirePushLockShared(&Device->GfxPagingLock);
    gfx = (BC250_GFX*)Device->Gfx;
    if (gfx == NULL) { *Unsupported = BC250PagingNotReady; status = STATUS_DEVICE_NOT_READY; goto Done; }
    if (gfx->PagingCpuBootstrap) {
        if (StartEntry != 0 || !VidMmEncodePageTable(Device,Update,0,1,&physical,entries)) {
            status = STATUS_INVALID_PARAMETER; goto Done;
        }
        status = VidMmUpdatePageTable(Device,Update);
        if (NT_SUCCESS(status)) *NextEntry = Update->NumPageTableEntries;
        goto Done;
    }
    if (!gfx->PagingReady || gfx->PagingDevicePtr == NULL) {
        *Unsupported = BC250PagingNotReady; status = STATUS_DEVICE_NOT_READY; goto Done;
    }
    budget = PagingStreamCapacity(DmaBufferFree,DmaBufferOffset,BC250_GFX_PAGING_BUFFER_BYTES,
                                  gfx->PagingRing->max_dw,gfx->PagingRing->funcs->align_mask,
                                  bc250_sdma_fence_size(gfx->PagingRing,AMDGPU_FENCE_FLAG_INT));
    budget &= ~gfx->PagingRing->funcs->align_mask;
    // One entry of the update is `slots` hardware entries: 1, or 16 for a 64 KiB page table (vidmm.c). count and
    // the multipass position stay in entries of the update, so a slice never ends inside a 64 KiB entry.
    slots = VidMmPageTableEntrySlots(Device,Update);
    if (budget < 14u + 2u * slots) { status = STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER; goto Done; }
    count = (budget - 14u) / 2u;
    if (count > RTL_NUMBER_OF(entries)) count = RTL_NUMBER_OF(entries);
    count /= slots;
    if (count > Update->NumPageTableEntries - StartEntry) count = Update->NumPageTableEntries - StartEntry;
    if (!VidMmEncodePageTable(Device,Update,StartEntry,count,&physical,entries) ||
        !PagingPhysicalToMc(physical,count*slots*8u,(ULONGLONG)Device->VramPhysical.QuadPart,
                            Device->VramMcBase,Device->VramLength,&mc)) {
        status = STATUS_INVALID_PARAMETER; goto Done;
    }
    scratch = bc250_sdma_fence_addr(gfx->PagingDevicePtr,BC250_PAGING_MARKER_SLOT);
    result = bc250_sdma_paging_update_ptes(gfx->PagingDevicePtr,(u32*)DmaBuffer,budget,mc,
                                          entries,count*slots,scratch,1u+3u*(DmaBufferOffset/4u),&written);
    if (result == BC250_SDMA_PAGING_OK) {
        (void)VidMmBumpPteGen(Device);
        *DwordsWritten = written; *NextEntry = StartEntry + count;
        if (*NextEntry != Update->NumPageTableEntries) status = STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    } else if (result == BC250_SDMA_PAGING_INSUFFICIENT) status = STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    else status = STATUS_INVALID_PARAMETER;
Done:
    ExReleasePushLockShared(&Device->GfxPagingLock);
    KeLeaveCriticalRegion();
    return status;
}

// One complete CopyPageTableEntries range. The DDI owns list/multipass progress
// and logical publication. Both current page-table segments are local VRAM.
NTSTATUS GfxPagingBuildCopyRange(_Inout_ BC250_DEVICE* Device, ULONGLONG Root,
    _In_ const DXGK_BUILDPAGINGBUFFER_COPY_RANGE* Range, _Inout_ PVOID DmaBuffer,
    ULONG DmaBufferOffset, ULONG DmaBufferFree, _Out_ ULONG* DwordsWritten,
    _Out_ ULONGLONG* SourcePhysical, _Out_ ULONGLONG* DestinationPhysical,
    _Out_ BC250_WDDM_PAGING_UNSUPPORTED* Unsupported)
{
    BC250_GFX* gfx;
    ULONGLONG srcTable,dstTable,source,destination,srcMc,dstMc;
    BOOLEAN sourceSystem,destinationSystem;
    ULONG slots=1u,tableEntries,hwEntries;
    unsigned budget,written=0,bytes;
    int result;
    NTSTATUS status=STATUS_SUCCESS;
    *DwordsWritten=0;*SourcePhysical=0;*DestinationPhysical=0;*Unsupported=BC250PagingSupported;
    if (Range==NULL || DmaBuffer==NULL || Root==0 || !Range->NumPageTableEntries ||
        Range->SrcStartPteIndex>=512 || Range->DstStartPteIndex>=512 ||
        Range->NumPageTableEntries>512-Range->SrcStartPteIndex ||
        Range->NumPageTableEntries>512-Range->DstStartPteIndex ||
        ((Range->SrcPageTableAddress|Range->DstPageTableAddress)&65535ull)!=0 ||
        Range->SrcPageTableAddress>0xffffffffffffull-4095 ||
        Range->DstPageTableAddress>0xffffffffffffull-4095 ||
        (DmaBufferOffset&3u)!=0 || DmaBufferOffset>BC250_GFX_PAGING_BUFFER_BYTES)
        return STATUS_INVALID_PARAMETER;
    KeEnterCriticalRegion();
    ExAcquirePushLockShared(&Device->GfxPagingLock);
    gfx=(BC250_GFX*)Device->Gfx;
    if (gfx==NULL || !gfx->PagingReady || gfx->PagingDevicePtr==NULL ||
        gfx->PagingRing==NULL || gfx->PagingCopyStaging.size<PAGE_SIZE) {
        *Unsupported=BC250PagingNotReady;status=STATUS_DEVICE_NOT_READY;goto Done;
    }
    if (!VidMmTranslatePaging(Device,Root,Range->SrcPageTableAddress,&srcTable,&sourceSystem) ||
        !VidMmTranslatePaging(Device,Root,Range->DstPageTableAddress,&dstTable,&destinationSystem)) {
        *Unsupported=BC250PagingNoTranslation;status=STATUS_INVALID_PARAMETER;goto Done;
    }
    if (sourceSystem || destinationSystem) {
        *Unsupported=BC250PagingSystemMemory;status=STATUS_INVALID_PARAMETER;goto Done;
    }
    if (!VidMmCopyPageTableSlots(Device,srcTable,dstTable,&slots)) {
        *Unsupported=BC250PagingNoTranslation;status=STATUS_INVALID_PARAMETER;goto Done;
    }
    tableEntries=512u/slots;
    if (Range->SrcStartPteIndex>=tableEntries || Range->DstStartPteIndex>=tableEntries ||
        Range->NumPageTableEntries>tableEntries-Range->SrcStartPteIndex ||
        Range->NumPageTableEntries>tableEntries-Range->DstStartPteIndex) {
        status=STATUS_INVALID_PARAMETER;goto Done;
    }
    hwEntries=Range->NumPageTableEntries*slots;
    source=srcTable+(ULONGLONG)Range->SrcStartPteIndex*slots*8u;
    destination=dstTable+(ULONGLONG)Range->DstStartPteIndex*slots*8u;
    bytes=hwEntries*8u;
    if (!PagingPhysicalToMc(source,bytes,(ULONGLONG)Device->VramPhysical.QuadPart,Device->VramMcBase,Device->VramLength,&srcMc) ||
        !PagingPhysicalToMc(destination,bytes,(ULONGLONG)Device->VramPhysical.QuadPart,Device->VramMcBase,Device->VramLength,&dstMc)) {
        *Unsupported=BC250PagingNoTranslation;status=STATUS_INVALID_PARAMETER;goto Done;
    }
    budget=PagingStreamCapacity(DmaBufferFree,DmaBufferOffset,BC250_GFX_PAGING_BUFFER_BYTES,
        gfx->PagingRing->max_dw,gfx->PagingRing->funcs->align_mask,
        bc250_sdma_fence_size(gfx->PagingRing,AMDGPU_FENCE_FLAG_INT));
    result=bc250_sdma_paging_copy_ptes(gfx->PagingDevicePtr,(u32*)DmaBuffer,budget,srcMc,dstMc,
        hwEntries,gfx->PagingCopyStaging.mc,
        bc250_sdma_fence_addr(gfx->PagingDevicePtr,BC250_PAGING_MARKER_SLOT),
        1u+3u*(DmaBufferOffset/4u),&written);
    if (result==BC250_SDMA_PAGING_OK) {
        *DwordsWritten=written;*SourcePhysical=source;*DestinationPhysical=destination;
    } else if (result==BC250_SDMA_PAGING_INSUFFICIENT) status=STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    else status=STATUS_INVALID_PARAMETER;
Done:
    ExReleasePushLockShared(&Device->GfxPagingLock);
    KeLeaveCriticalRegion();
    return status;
}

// PASSIVE_LEVEL. DXGK_OPERATION_FLUSH_TLB: invalidate whole VMIDs instead of a range. Over-invalidation avoids
// capturing a mutable process binding while this OS paging buffer waits for submission. The OS paging fence
// follows the ACK poll, so dependent work cannot observe a reported-but-unexecuted flush.
//
// Root is the root page table the OS names, as VidMmRootPhysical resolves it (0 when it does not resolve). With
// EnableVmidPool 0 the buffer invalidates VMID 1, the single WDDM VMID, exactly as 0.7.213.1. With the pool it
// invalidates Bc250VmidFlushMask: every VMID that holds Root, every pool member and every other VMID holding a
// root at all, because the VMID that holds Root when this buffer is built need not be the one that holds it when
// SDMA executes it (vmid_pool.h). Emits a single 15-dword multi-VMID bitmask invalidation packet in one record;
// all or nothing, so an INSUFFICIENT answer leaves no partial packet behind and the next buffer retries cleanly.
NTSTATUS GfxPagingBuildFlush(_Inout_ BC250_DEVICE* Device, ULONGLONG Root,
                            _Inout_ PVOID DmaBuffer, ULONG DmaBufferOffset, ULONG DmaBufferFree,
                            _Out_ ULONG* DwordsWritten,
                            _Out_ BC250_WDDM_PAGING_UNSUPPORTED* Unsupported)
{
    BC250_GFX* gfx;
    unsigned budget, written = 0, total = 0, mask, count = 0, v;
    int result = BC250_SDMA_PAGING_OK;
    BOOLEAN pool;
    KIRQL irql;
    NTSTATUS status = STATUS_SUCCESS;
    *DwordsWritten = 0; *Unsupported = BC250PagingSupported;
    if (DmaBuffer == NULL || (DmaBufferOffset & 3u) != 0 ||
        DmaBufferOffset > BC250_GFX_PAGING_BUFFER_BYTES) return STATUS_INVALID_PARAMETER;
    KeEnterCriticalRegion();
    ExAcquirePushLockShared(&Device->GfxPagingLock);
    gfx = (BC250_GFX*)Device->Gfx;
    if (gfx == NULL || !gfx->PagingReady || gfx->PagingDevicePtr == NULL) {
        *Unsupported = BC250PagingNotReady;
        status = STATUS_DEVICE_NOT_READY;
        goto Done;
    }
    budget = PagingStreamCapacity(DmaBufferFree,DmaBufferOffset,BC250_GFX_PAGING_BUFFER_BYTES,
                                  gfx->PagingRing->max_dw,gfx->PagingRing->funcs->align_mask,
                                  bc250_sdma_fence_size(gfx->PagingRing,AMDGPU_FENCE_FLAG_INT));
    pool = gfx->VmidPoolGate;
    if (pool) {
        // The submit path changes the table under VmidLock; this path holds GfxPagingLock only.
        KeAcquireSpinLock(&gfx->VmidLock, &irql);
        mask = Bc250VmidFlushMask(&gfx->Vmid, gfx->VmidMembers, Root);
        KeReleaseSpinLock(&gfx->VmidLock, irql);
    } else mask = 1u << BC250_VMID_LEGACY;
    if (mask != 0) {
        for (v = 0; v < BC250_VMID_COUNT; v++) {
            if (mask & (1u << v)) count++;
        }
        result = bc250_sdma_paging_invalidate_vmid_mask(gfx->PagingDevicePtr, (u32*)DmaBuffer, budget, mask, &written);
        if (result == BC250_SDMA_PAGING_OK) total = written;
    }
    if (result == BC250_SDMA_PAGING_OK) {
        (void)VidMmBumpPteGen(Device);
        *DwordsWritten = total;
        if (pool) {
            LONG n = InterlockedIncrement(&gfx->VmidFlushes);
            InterlockedExchangeAdd(&gfx->VmidFlushVmids, (LONG)count);
            if (Bc250LogFirst(n, 4))
                GuardLog("gfx: FLUSH_TLB root 0x%llX -> VMIDs 0x%04lX (%lu, %lu dwords)", Root, (ULONG)mask,
                         (ULONG)count, (ULONG)total);
        }
    }
    else if (result == BC250_SDMA_PAGING_INSUFFICIENT) status = STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    else status = STATUS_INVALID_PARAMETER;
Done:
    ExReleasePushLockShared(&Device->GfxPagingLock);
    KeLeaveCriticalRegion();
    return status;
}

// DISPATCH_LEVEL. Validate all private records before reserving/writing the ring.
// Direct records copy words; native records emit root/TLB/IB for retained OS DMA
// storage. One outer fence governs both. CPU private pointers are not retained.
static int PagingCountRing(void* Context, const PAGING_PRIVATE_SPAN* Span)
{
    ULONG* count=(ULONG*)Context;
    // Maximum INDIRECT padding is7DWORDs, followed by its6DWORD body.
    ULONG words=Span->Kind==PAGING_PRIVATE_DIRECT ? Span->Dwords : BC250_SDMA_VM_FLUSH_DWORDS+7u+6u;
    if(words>MAXULONG-*count)return 0;
    *count+=words;
    return 1;
}

static int PagingWriteRing(void* Context, const PAGING_PRIVATE_SPAN* Span)
{
    struct amdgpu_ring* ring=(struct amdgpu_ring*)Context;
    if(Span->Kind==PAGING_PRIVATE_DIRECT) {
        amdgpu_ring_write_multiple(ring,Span->Words,(int)Span->Dwords);
        return 1;
    }
    return bc250_sdma_emit_vm_flush(ring,BC250_SDMA_PAGING_VMID,Span->RootPhysical)==0 &&
           bc250_sdma_emit_ib(ring,Span->IbAddress,Span->Dwords,
                             BC250_SDMA_PAGING_VMID,Span->CsaAddress)==0;
}

// BD-097: one successful paging submit's line, rate limited (log_rate.h). The decision is made under
// PagingLogLock, which this is the only taker of, and the log call happens outside it. A summary line stands for
// the submits that wrote nothing, with the time they took and the totals of this device start, so a quiet log is
// never read as a quiet node - the same rule D5 gave the node-0 submit lines, with a cadence instead of a gate.
// Nothing here touches the ring or the fence: a failure to log is not a failure to submit.
static void GfxLogPagingSubmit(_Inout_ BC250_GFX* Gfx, ULONG Dwords, ULONGLONG Start, ULONG Seq)
{
    BC250_LOG_RATE_NOTE note;
    KIRQL irql;
    ULONG outcome;

    KeAcquireSpinLock(&Gfx->PagingLogLock, &irql);
    outcome = Bc250LogRateDecide(&Gfx->PagingLogRate, GuardLogMilliseconds(), &note);
    KeReleaseSpinLock(&Gfx->PagingLogLock, irql);

    if (outcome == BC250_LOG_RATE_LINE)
        GuardLog("gfx: paging submit, %lu ring dwords reserved for buffer at 0x%llX, seq %lu", Dwords, Start, Seq);
    else if (outcome == BC250_LOG_RATE_SUMMARY)
        GuardLog("gfx: paging submit, seq %lu at 0x%llX: %lu submits in %llu ms, %lu of %lu with no line",
                 Seq, Start, note.Pending, note.ElapsedMs, note.Skipped, note.Calls);
}

// BD-235: the 2^32 boundary of the paging ring's 64-bit byte pointer. Unit A, arm-ringstart2 boot a (DEFECTS BD-235,
// 2026-10-24 09:05Z): seq 22 was one inline WRITE of 960 dwords from ring dword 0x6D0, whose bytes ran from
// 0xFFFFFB40 to 0x1_00000AC0. SDMA0 stopped with RPTR and RPTR_FETCH at 0x1_00000380, inside its payload, and no VM
// fault. The same packet across bit 31 (boot b) and across the ring wrap above 2^32 (boot c) ran clean, and so did
// the same submission behind 304 NOP dwords that ended at 2^32 (arm-ringstart3 boot a1, 10:20Z). Re-seeding the idle
// queue's pointers to 0 instead hung unit A (arm-ringstart3 boot a2) and is not in the driver.
// Upstream has no rule for this boundary: sdma_v5_0_ring_set_wptr (sdma_v5_0.c:371-403) publishes the 64-bit byte
// pointer as it stands, and the only padding is to the 16-dword fetch size (align_mask 0xf, :1943;
// amdgpu_ring_commit, amdgpu_ring.c:183-188). Upstream keeps long payloads in IBs (sdma_v5_0_ring_emit_ib,
// :430-457), so its ring packets are short; our paging path writes its packets into the ring (PagingWriteRing).
// The rule itself is generic (bc250_ring.c bc250_ring_boundary_pad_size, applied in amdgpu_ring_alloc for every
// ring). Here, under Sdma0RingLock, the NOPs up to the boundary are published by themselves first, exactly as in
// boot a1, and the submission then starts at the boundary.
// The SDMA0 ring does not track its read pointer (track_rptr false), so amdgpu_ring_alloc() cannot see unretired work
// on it; the writers keep the room, and the pad needs it as much as the request. The writers of this ring, and why
// none of the others has unretired work beside this path (driver/kmd/test/check_sdma0_writers.py holds the list,
// their callers, the admission decision and the orders below. It is a regex scan that fails closed on ring writes and
// graph names outside the functions it parses, not a C parser, so a writer that it cannot see still needs review):
// - this path: one submission at a time. PagingSubmitInFlight is claimed before Sdma0RingLock and stays set until
//   the fence of the last submission arrives (GfxPagingFenceArrivedAccess), so when this path pads, no paging work is
//   unretired, and its pad and request (pad < aligned request <= max_dw 4096) fit the 8192-dword (32 KiB) ring;
// - SdmaIbStartupControl, SdmaVaStartupControl and the stage 7 ring tests of GfxInitializeHardware: before WDDM
//   publication (SdmaIbStartupControl refuses a published adapter), and each waits for its own fence;
// - the stage 7 ring tests of a retained resume (GfxPowerRetainedLocked): PowerSuspended has kept this path from
//   admitting a submission since the suspend, and access is closed and drained before the stages run;
// - the raw escapes of the lab flavour (RUN_GFX other than STATE, RUN_FENCE, RUN_SDMACOPY, RUN_SDMAIB): Bc250Escape
//   refuses every command outside WddmDiagnosticAllowed while FullWddm is set (display.c), before it reaches them, and
//   that list has none of them (escape_admission_test.c, both flavours). OS paging exists only with the full table,
//   which is also what sets FullWddm (entry.c, WddmGateOpen). So no raw escape writes this ring in a boot where this
//   path can run. If one ever must, it needs a reservation shared with this path through fence retirement first.
typedef struct _GFX_BOUNDARY_NOTE {
    ULONG Action;        // 0 nothing to do, 1 padded, 2 pad refused by amdgpu_ring_alloc
    ULONG PadDwords;
    u64 From;            // the byte pointer before
    u64 To;              // the byte pointer the submission starts at
} GFX_BOUNDARY_NOTE;

// The write pointer to the engine: the poll slot, then the doorbell. This is amdgpu_ring_commit() without its padding
// (bc250_ring.c), through GpuMemDoorbellWrite, which needs no backend.
static void GfxSdmaPublishLocked(_Inout_ BC250_DEVICE* Device, _In_ struct amdgpu_ring* Ring)
{
    u64 bytes = Ring->wptr << 2;

    if (Ring->wptr_cpu_addr != NULL) *(volatile u64*)Ring->wptr_cpu_addr = bytes;
    GpuMemDoorbellWrite(Device, Ring->doorbell_index, bytes);
}

static void GfxSdmaBoundaryLocked(_Inout_ BC250_DEVICE* Device, _Inout_ struct amdgpu_ring* Ring, ULONG Count,
                                  _Out_ GFX_BOUNDARY_NOTE* Note)
{
    RtlZeroMemory(Note, sizeof(*Note));
    Note->From = Note->To = Ring->wptr << 2;
    Note->PadDwords = bc250_ring_boundary_pad_size(Ring, Count);
    if (Note->PadDwords == 0) return;
    // The pad's own reservation ends exactly at the boundary, so amdgpu_ring_alloc() adds nothing to it.
    if (amdgpu_ring_alloc(Ring, Note->PadDwords) != 0) { Note->Action = 2; return; }
    amdgpu_ring_insert_nop(Ring, Note->PadDwords);
    GfxSdmaPublishLocked(Device, Ring);
    Note->Action = 1;
    Note->To = Ring->wptr << 2;
}

// One line per boundary action, after Sdma0RingLock is released. Both flavours.
static void GfxLogBoundary(_In_ const GFX_BOUNDARY_NOTE* Note, ULONG Seq)
{
    if (Note->Action == 1)
        GuardLog("gfx: sdma0 ring boundary: padded %lu dw at 0x%llX up to 0x%llX bytes, seq %lu (mode %lu)",
                 Note->PadDwords, Note->From, Note->To, Seq, GuardPagingBoundaryMode());
    else if (Note->Action == 2)
        GuardLog("gfx: sdma0 ring boundary: pad of %lu dw at 0x%llX refused, seq %lu (mode %lu)", Note->PadDwords,
                 Note->From, Seq, GuardPagingBoundaryMode());
}

static NTSTATUS GfxSubmitPagingAccess(_Inout_ BC250_DEVICE* Device, const void* PrivateData, ULONG PrivateBytes,
                          ULONGLONG Start, ULONG ByteCount, BOOLEAN VirtualAddress, _Out_ ULONG* Seq)
{
    BC250_GFX* gfx = (BC250_GFX*)Device->Gfx;
    struct amdgpu_ring* ring;
    KIRQL irql;
    ULONG dwords, count, seq;
    u64 fenceAddr, wptrBytes;
    GFX_BOUNDARY_NOTE boundary;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    u64 labBefore, labHangAddr = 0;
    BOOLEAN labHang = FALSE;
#endif
    int result;

    *Seq = 0;
    if (gfx == NULL) return STATUS_DEVICE_NOT_READY;
    if (gfx->PagingSubmitFailed) return STATUS_DEVICE_HARDWARE_ERROR;
    if (!GfxPagingSubmitReadyAccess(Device)) return STATUS_DEVICE_BUSY;
    dwords=0;
    if (!PagingPrivateVisitMixed(PrivateData,PrivateBytes,Start,ByteCount,VirtualAddress,PagingCountRing,&dwords))
        return STATUS_INVALID_PARAMETER;

    if (InterlockedCompareExchange(&gfx->PagingSubmitInFlight, 1, 0) != 0) return STATUS_DEVICE_BUSY;

    ring = gfx->PagingRing;
    fenceAddr = bc250_sdma_fence_addr(gfx->PagingDevicePtr, BC250_PAGING_FENCE_SLOT);
    if (fenceAddr == 0)
    {
        InterlockedExchange(&gfx->PagingSubmitInFlight, 0);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    // InterlockedIncrement, not "++": review 23 MUST-FIX. This runs at DISPATCH_LEVEL, outside GartLock, sharing
    // gfx->FenceSeq with GfxSubmitIbs/GfxFenceEscape/SdmaCopyEscape, which only ever ran serialized by GartLock
    // before this path existed - a plain "++" here could race one of those on another CPU and tear the counter.
    seq = (ULONG)InterlockedIncrement(&gfx->FenceSeq);
    if (seq == 0) seq = (ULONG)InterlockedIncrement(&gfx->FenceSeq);

#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    // Lab row Q5: one paging job that SDMA0 cannot finish. The poll goes before the job's own fence, so the OS fence
    // of this job never arrives and the OS timeout of node 1 starts the recovery. Check ring headroom before consuming
    // the trigger so near-full paging DMA buffers are not refused by amdgpu_ring_alloc.
    labHangAddr = bc250_sdma_fence_addr(gfx->PagingDevicePtr, BC250_PAGING_LAB_HANG_SLOT);
    if (labHangAddr != 0)
    {
        ULONG hangAligned = (dwords + bc250_sdma_fence_size(ring, AMDGPU_FENCE_FLAG_INT) +
                             BC250_SDMA_MEM_WAIT_DW + ring->funcs->align_mask) & ~ring->funcs->align_mask;
        if (hangAligned <= ring->max_dw && GuardLabTakeEngineHang(1))
        {
            labHang = TRUE;
            *(volatile u32*)((char*)gfx->PagingDevicePtr->sdma.fence_mem.cpu + BC250_PAGING_LAB_HANG_SLOT*8u) = 0;
            KeMemoryBarrier();
        }
    }
#endif
    KeAcquireSpinLock(&gfx->Sdma0RingLock, &irql);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    labBefore = (u64)ring->wptr << 2;         // where this submission starts, under the lock, before any padding
#endif
    count = dwords + bc250_sdma_fence_size(ring, AMDGPU_FENCE_FLAG_INT);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    if (labHang) count += BC250_SDMA_MEM_WAIT_DW;
#endif
    GfxSdmaBoundaryLocked(Device, ring, count, &boundary);
    result = amdgpu_ring_alloc(ring, count);
    if (result == 0)
    {
        // Previous paging work actually completed before the in-flight claim above.
        // This slot is outside the temporary GART window and remains driver-owned.
        *(volatile u32*)((char*)gfx->PagingDevicePtr->sdma.fence_mem.cpu +
                         BC250_PAGING_MARKER_SLOT*8u)=0;
        KeMemoryBarrier();
        if (!PagingPrivateVisitMixed(PrivateData,PrivateBytes,Start,ByteCount,VirtualAddress,PagingWriteRing,ring))
            result = -1;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
        else if (labHang && bc250_sdma_emit_mem_wait(ring, labHangAddr, BC250_PAGING_LAB_HANG_VALUE, 0xFFFFFFFFu) != 0)
            result = -1;
#endif
        else result = bc250_sdma_emit_fence(ring, fenceAddr, seq, AMDGPU_FENCE_FLAG_INT);
    }
    if (result != 0)
    {
        amdgpu_ring_undo(ring);
        KeReleaseSpinLock(&gfx->Sdma0RingLock, irql);
        InterlockedExchange(&gfx->PagingSubmitInFlight, 0);
        GfxLogBoundary(&boundary, seq);
        GuardLog("gfx: paging submit of %lu dwords at 0x%llX refused, result %d", dwords, Start, result);
        return STATUS_INVALID_PARAMETER;
    }
    // amdgpu_ring_commit(), minus the doorbell it would ring through adev->backend (bc250_ring.c:79-118): the
    // same padding-to-align_mask, the same write-pointer-in-bytes conversion for an SDMA ring, but published
    // through GpuMemDoorbellWrite, which needs no backend at all.
    count = ring->funcs->align_mask + 1u - (ULONG)(ring->wptr & ring->funcs->align_mask);
    count &= ring->funcs->align_mask;
    if (count != 0) amdgpu_ring_insert_nop(ring, count);
    wptrBytes = ring->wptr << 2;
    (void)VidMmBumpPteGen(Device);
    GfxSdmaPublishLocked(Device, ring);
    KeReleaseSpinLock(&gfx->Sdma0RingLock, irql);

    gfx->PagingSubmitSeq = seq;
    *Seq = seq;
    GfxLogBoundary(&boundary, seq);
    GfxLogPagingSubmit(gfx, dwords, Start, seq);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    if (labHang)
        GuardLog("gfx: lab paging hang: seq %lu waits on SDMA fence slot %u for 0x%X, which nothing writes (row Q5)",
                 seq, BC250_PAGING_LAB_HANG_SLOT, BC250_PAGING_LAB_HANG_VALUE);
    // BD-235: one receipt at the first paging submission whose 64-bit byte write pointer crosses bit 31, one at
    // bit 32, with this submission as the pending one. Read after the doorbell: the engine may already be at it.
    // Only paging submissions are measured. Under FullWddm no escape writes SDMA0 (display.c admission, gate
    // sdma0-writers). The stage ring tests of a retained resume, which runs with paging closed, can move the
    // pointer between two paging submissions, and a crossing that they make is not seen here.
    if (labBefore < (1ull << 31) && wptrBytes >= (1ull << 31) &&
        InterlockedCompareExchange(&gfx->LabCrossed[0], 1, 0) == 0) {
        GuardLog("lab: sdma0 wptr crossed bit 31: 0x%llX -> 0x%llX bytes, seq %lu", labBefore, wptrBytes, seq);
        GfxLabSdmaReceiptAdev(Device, gfx->PagingDevicePtr, "bit 31", seq);
    }
    if (labBefore < (1ull << 32) && wptrBytes >= (1ull << 32) &&
        InterlockedCompareExchange(&gfx->LabCrossed[1], 1, 0) == 0) {
        GuardLog("lab: sdma0 wptr crossed bit 32: 0x%llX -> 0x%llX bytes, seq %lu", labBefore, wptrBytes, seq);
        GfxLabSdmaReceiptAdev(Device, gfx->PagingDevicePtr, "bit 32", seq);
    }
#endif
    return STATUS_SUCCESS;
}

NTSTATUS GfxSubmitPaging(_Inout_ BC250_DEVICE* Device, const void* PrivateData, ULONG PrivateBytes,
                          ULONGLONG Start, ULONG ByteCount, BOOLEAN VirtualAddress, _Out_ ULONG* Seq)
{
    NTSTATUS result;
    ProgressEnter(ProgressSitePagingSubmit);
    if (GfxAccessAcquire(Device) == NULL)
    {
        *Seq = 0;
        ProgressExit(ProgressSitePagingSubmit, 0);
        return STATUS_DEVICE_NOT_READY;
    }
    result = GfxSubmitPagingAccess(Device, PrivateData, PrivateBytes, Start, ByteCount, VirtualAddress, Seq);
    GfxAccessRelease(Device);
    ProgressExit(ProgressSitePagingSubmit, (LONG)*Seq);
    return result;
}

// With GartLock held. For gart.c and psp.c: a restore or an unload under a set-up GFX sequence is refused.
BOOLEAN GfxIsActive(_In_ const BC250_DEVICE* Device)
{
    const BC250_GFX* gfx = (const BC250_GFX*)Device->Gfx;

    return gfx != NULL && (gfx->SetUp || gfx->StagesDone != 0);
}

// A PLAN executes no write, so a read that follows one of its own writes would see the old value and the code would
// take a branch the run does not take (the GRBM CAM probe gives up, a read-modify-write starts from the wrong
// value). A PLAN therefore answers a read of a register it has already planned a write to with that value: the
// model of the host replay test (driver/shim/test), and like it a prediction, not a measurement. One alias is
// declared, the one the probe is about: on unit A a write to VGT_ESGS_RING_SIZE_UMD reads back through
// VGT_ESGS_RING_SIZE (E03 trace, 0.549735 s W 0x30900 DEADBEEF, 0.549737 s R 0x088C8 DEADBEEF). Whether that holds
// under Windows is what the run's stage 3 finds out. Registers the hardware changes by itself (status polls) are
// never written by the sequence before they are read, with one exception that ends a PLAN: a ring test.
static BOOLEAN GfxPlanAnswers(_In_ BC250_SEQUENCE* Sequence, ULONG DwordIndex, _Out_ ULONG* Value)
{
    ULONG offset = DwordIndex * 4, alias = offset, i;

    *Value = 0;
    if (Sequence->Writes == NULL) return FALSE;
    if (offset == BC250_REG_GC_VGT_ESGS_RING_SIZE) alias = BC250_REG_GC_VGT_ESGS_RING_SIZE_UMD;
    for (i = min(Sequence->WriteCount, Sequence->MaxWrites); i-- > 0; )
    {
        if (Sequence->Writes[i].Offset != offset && Sequence->Writes[i].Offset != alias) continue;
        *Value = Sequence->Writes[i].Value;
        return TRUE;
    }
    return FALSE;
}

// As in gart.c: the one write that must get through a stopped sequence is giving the invalidation semaphore back
// (gpumem.c flushes the TLB after every change of the GART table). A semaphore left held would wedge every later
// invalidation, the next Linux boot's included (facts M25).
static BOOLEAN GfxPassesFault(_In_ BC250_SEQUENCE* Sequence, ULONG DwordIndex, ULONG Value)
{
    UNREFERENCED_PARAMETER(Sequence);
    return Value == 0 && DwordIndex == BC250_REG_MMHUB_MMVM_INVALIDATE_ENG17_SEM / 4;
}

// Retained adapter power transaction. The coordinator has closed WDDM admission,
// drained OS work and joined IH before suspend. It owns the adapter lifecycle
// throughout both calls. Unlike PnP retirement, no owner mapping is invalidated
// and no allocation, OS handle or completion history is released here.
BOOLEAN GfxPowerIsSuspended(_In_ const BC250_DEVICE* Device)
{
    const BC250_GFX* gfx=(const BC250_GFX*)Device->Gfx;
    // Caller owns GartLock. This is a cached halt verdict, not a fresh MMIO read.
    return gfx && gfx->SetUp && gfx->PowerSuspended && !gfx->Failed;
}

static void GfxResetRetainedRing(struct amdgpu_ring* Ring)
{
    // All old packets completed before suspend; reset transport positions only.
    // AMD gfx_v10_0_kcq_init_queue(in_suspend) clears the ring/write pointer.
    // The shim rebuilds clean MQDs from the retained ring descriptors instead
    // of copying Linux's MQD backup, which our software context does not own.
    Ring->wptr=0;
    Ring->wptr_old=0;
    Ring->count_dw=0;
    amdgpu_ring_clear_ring(Ring);
}

static NTSTATUS GfxPowerRetainedLocked(BC250_DEVICE* Device, BC250_GFX* Gfx,
                                      struct amdgpu_device* Adev, BOOLEAN Resume)
{
    ULONG i,stage;
    int result=0;
    long undo=0;
    BOOLEAN quiet;
    if (!Gfx->SetUp || Gfx->Failed || Gfx->SubmitFailed || Gfx->PagingSubmitFailed ||
        !NT_SUCCESS(Gfx->Sequence.Fault) || Gfx->StagesDone!=BC250_GFX_STAGE_INTERRUPTS)
        return STATUS_INVALID_DEVICE_STATE;
    if (!Resume && Gfx->PowerSuspended) return STATUS_SUCCESS;
    if (Resume && !Gfx->PowerSuspended) return STATUS_INVALID_DEVICE_STATE;
    if (!(Resume && Gfx->PowerLostWork)) {
        if (Gfx->SubmitInFlight || Gfx->PagingSubmitInFlight) return STATUS_DEVICE_BUSY;
        for (i=0;i<RTL_NUMBER_OF(Gfx->RingOwes);i++)
            if (Gfx->RingOwes[i]) return STATUS_DEVICE_BUSY;
    }
    if (!Resume && (!Device->IhQuiet || Device->GfxTlbBootstrap)) return STATUS_DEVICE_NOT_READY;
    if (Resume && (!PspIsLoaded(Device) || !IhIsActive(Device) || !Device->GfxTlbBootstrap ||
                   !Gfx->FencePage || !Gfx->SdmaFencePage || !Gfx->PagingReady))
        return STATUS_DEVICE_NOT_READY;

    GfxAccessClose(Device);
    SequenceBegin(&Gfx->Sequence,Device,FALSE,NULL,0);
    GpuMemBeginSequence(Device,NULL,0);
    if (!Resume) {
        // Keep RLC until SDMA's existing reload reset completed. Crucially, do
        // not call HaltForMappingRetirement: these GTT identities survive D0.
        result=bc250_sdma_hw_fini(Adev);
        undo=bc250_gfx_hw_fini_keep_rlc(Adev);
        (void)bc250_nbio_enable_doorbell_selfring_aperture(Adev,false);
        GrbmSelectDefault(Device);
        quiet=result==0 && undo==0 && NT_SUCCESS(Gfx->Sequence.Fault) && EnginesHalted(Device);
        if (quiet) {
            result=bc250_sdma_reset_for_reload(Adev);
            quiet=result==0 && NT_SUCCESS(Gfx->Sequence.Fault);
        }
        bc250_gfx_rlc_stop(Adev);
        quiet=quiet && NT_SUCCESS(Gfx->Sequence.Fault);
        Gfx->PowerSuspended=quiet;
        if (!quiet) {
            Gfx->Failed=TRUE;
            Gfx->PowerHaltFailed=TRUE;
            Device->GpuStopUnconfirmed=TRUE;
            return STATUS_IO_DEVICE_ERROR;
        }
        return STATUS_SUCCESS;
    }

    // Only transport WB pages are reset. OS/diagnostic fence pages, FenceSeq,
    // SubmitSeq, PagingSubmitSeq and the WDDM completed fence history stay intact.
    RtlZeroMemory(Adev->gfx.wb_mem.cpu,Adev->gfx.wb_mem.size);
    RtlZeroMemory(Adev->sdma.wb_mem.cpu,Adev->sdma.wb_mem.size);
    GfxResetRetainedRing(&Adev->gfx.kiq[0].ring);
    for (i=0;i<Adev->gfx.num_compute_rings;i++) GfxResetRetainedRing(&Adev->gfx.compute_ring[i]);
    for (i=0;i<Adev->gfx.num_gfx_rings;i++) GfxResetRetainedRing(&Adev->gfx.gfx_ring[i]);
    for (i=0;i<(ULONG)Adev->sdma.num_instances;i++) GfxResetRetainedRing(&Adev->sdma.instance[i].ring);
    // Force VMID reprogramming on the next job. The tenancies go to the history; access is closed and
    // GfxPagingLock is exclusive here, so no reader of the table is left (the VmidLock comment in BC250_GFX).
    Bc250VmidResetAll(&Gfx->Vmid,&Gfx->VmidHistory);
    Bc250VmFlushRingReset(&Gfx->GfxFlushState);
    Bc250VmFlushRingReset(&Gfx->ComputeFlushState);
    (void)VidMmBumpPteGen(Device);
    KeMemoryBarrier();
    // From the first hardware write onward the prior halt verdict is invalid.
    Gfx->PowerSuspended=FALSE;
    for (stage=1;stage<=BC250_GFX_STAGE_INTERRUPTS;stage++) {
        // RLC rewrites its private VRAM CSB; CP rebuilds VRAM MQDs at the same
        // addresses. Ring/EOP/fence/diagnostic storage is retained nonpaged GTT.
        // PagingCopyStaging is scratch and is filled before each copy operation.
        result=RunEngineStage(Device,Adev,stage,NULL);
        GuardLog("gfx: retained resume stage %lu result %d fault 0x%08X",stage,result,Gfx->Sequence.Fault);
        if (result || !NT_SUCCESS(Gfx->Sequence.Fault)) break;
    }
    if (result || !NT_SUCCESS(Gfx->Sequence.Fault) || Device->GfxTlbBootstrap) {
        Gfx->Failed=TRUE;
        Device->GpuStopUnconfirmed=TRUE;
        return STATUS_IO_DEVICE_ERROR;
    }
    Gfx->PowerLostWork=FALSE;   // the jobs stay in flight; only the adapter reset retires them
    GfxAccessOpen(Device);
    return STATUS_SUCCESS;
}

NTSTATUS GfxSetPowerRetained(_Inout_ BC250_DEVICE* Device, BOOLEAN Resume)
{
    BC250_GFX* gfx;
    struct amdgpu_device* adev=NULL;
    BOOLEAN enabled=FALSE;
    NTSTATUS status;
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    KeEnterCriticalRegion();
    ExAcquirePushLockExclusive(&Device->GfxPagingLock);
    ExAcquireFastMutex(&Device->GartLock);
    gfx=(BC250_GFX*)Device->Gfx;
    status=GartDevice(Device,&adev,&enabled);
    if (NT_SUCCESS(status) && (!gfx || !enabled || !Device->MmioGfxEnabled || Device->GfxStopPrepared))
        status=STATUS_DEVICE_NOT_READY;
    if (NT_SUCCESS(status)) {
        void* previousBackend=adev->backend;
        adev->backend=&gfx->Sequence;
        status=GfxPowerRetainedLocked(Device,gfx,adev,Resume);
        adev->backend=previousBackend;
    }
    GuardLog("gfx: retained power resume %u status 0x%08X",(ULONG)Resume,status);
    ExReleaseFastMutex(&Device->GartLock);
    ExReleasePushLockExclusive(&Device->GfxPagingLock);
    KeLeaveCriticalRegion();
    return status;
}

// ---- BD-188 D-2: a way down that the power ended ------------------------------------------------------------------

C_ASSERT(BC250_GFX_POWER_WITNESS_SCRATCH_REG1 == BC250_POWER_WITNESS_GC_SCRATCH_REG1);

// The witness register, through a sequence of its own with the GFX table: the shared Gfx->Sequence keeps its fault,
// which the retained halt and restore read as a precondition.
static NTSTATUS GfxPowerWitnessAccess(_In_ BC250_DEVICE* Device, ULONG Id, BOOLEAN Write, _Inout_ ULONG* Value)
{
    BC250_SEQUENCE sequence;
    struct amdgpu_device* adev=NULL;
    BOOLEAN enabled=FALSE;
    NTSTATUS status;
    u32 value=Write ? *Value : 0;
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    RtlZeroMemory(&sequence,sizeof(sequence));
    sequence.Name="power witness";
    sequence.Read=MmioGfxRead;
    sequence.Write=MmioGfxWrite;
    ExAcquireFastMutex(&Device->GartLock);
    status=GartDevice(Device,&adev,&enabled);
    if (NT_SUCCESS(status) && (!Device->Gfx || !Device->MmioGfxEnabled)) status=STATUS_DEVICE_NOT_READY;
    if (NT_SUCCESS(status)) {
        void* previous=adev->backend;
        adev->backend=&sequence;
        SequenceBegin(&sequence,Device,FALSE,NULL,0);
        status=bc250_gfx_power_witness(adev,(unsigned)Id,Write ? true : false,&value)!=0 ? STATUS_NOT_SUPPORTED :
               sequence.Fault;
        adev->backend=previous;
    }
    ExReleaseFastMutex(&Device->GartLock);
    if (NT_SUCCESS(status) && !Write) *Value=value;
    return status;
}

NTSTATUS GfxPowerWitnessWrite(_In_ BC250_DEVICE* Device, ULONG Id, ULONG Value)
{
    return GfxPowerWitnessAccess(Device,Id,TRUE,&Value);
}

NTSTATUS GfxPowerWitnessRead(_In_ BC250_DEVICE* Device, ULONG Id, _Out_ ULONG* Value)
{
    *Value=0;
    return GfxPowerWitnessAccess(Device,Id,FALSE,Value);
}

// The witness proved a power loss: the engines are at their power-on state, whatever the way down left in software.
// The halt verdict becomes "suspended"; a Failed that only the retained halt set goes. GpuStopUnconfirmed, which
// nothing else clears outside a start, goes only when IhPowerLost (which runs first) found interrupt admission
// closed (IhQuiet): the witness proves the chip state, not that the OS stopped calling the ISR. A
// fence that a ring still owes can never come: the restore starts every ring empty. Jobs in flight stay in flight
// for the adapter reset after D0 (PowerLostWork). No fence and no sequence changes here.
void GfxPowerLost(_Inout_ BC250_DEVICE* Device)
{
    BC250_GFX* gfx;
    ULONG i,owes=0;
    BOOLEAN suspended=FALSE,failed=FALSE,haltFailed=FALSE,unconfirmed,inFlight=FALSE;
    KeEnterCriticalRegion();
    ExAcquirePushLockExclusive(&Device->GfxPagingLock);
    ExAcquireFastMutex(&Device->GartLock);
    gfx=(BC250_GFX*)Device->Gfx;
    unconfirmed=Device->GpuStopUnconfirmed;
    if (gfx) {
        GfxAccessClose(Device);
        suspended=gfx->PowerSuspended;
        failed=gfx->Failed;
        haltFailed=gfx->PowerHaltFailed;
        gfx->PowerSuspended=TRUE;
        if (haltFailed) {
            gfx->Failed=FALSE;
            gfx->PowerHaltFailed=FALSE;
        }
        for (i=0;i<RTL_NUMBER_OF(gfx->RingOwes);i++) {
            if (gfx->RingOwes[i]) owes|=1u<<i;
            gfx->RingOwes[i]=0;
            gfx->RingOwesSlot[i]=0;
        }
        inFlight=gfx->SubmitInFlight!=0 || gfx->PagingSubmitInFlight!=0 || gfx->ComputeInFlight!=0;
        gfx->PowerLostWork=inFlight;
    }
    if (Device->IhQuiet) Device->GpuStopUnconfirmed=FALSE;
    ExReleaseFastMutex(&Device->GartLock);
    ExReleasePushLockExclusive(&Device->GfxPagingLock);
    KeLeaveCriticalRegion();
    // Before: suspended, failed (and whether the halt set it), stop unconfirmed, the rings that owed a fence. After:
    // suspended, not failed when the halt set it, unconfirmed only with open IH admission, nothing owed; the jobs in
    // flight stay.
    GuardLog("gfx: power lost: was suspended %u failed %u (halt %u) unconfirmed %u->%u owed 0x%lX, in flight %u",
             (ULONG)suspended,(ULONG)failed,(ULONG)haltFailed,(ULONG)unconfirmed,(ULONG)Device->GpuStopUnconfirmed,owes,
             (ULONG)inFlight);
}

// WddmResumeRetained after a forced pause: GfxSubmitReady and GfxPagingSubmitReady without their "nothing in flight"
// term. The jobs in flight are the lost ones, which the adapter reset after D0 retires.
BOOLEAN GfxSubmitRestoredWithLostWork(_In_ const BC250_DEVICE* Device)
{
    const BC250_GFX* gfx;
    BOOLEAN result;
    if (GfxAccessAcquire(Device)==NULL) return FALSE;
    gfx=(const BC250_GFX*)Device->Gfx;
    result=GfxSubmitArmed(gfx) && gfx->PagingGate && gfx->PagingSubmitFailed==0 && gfx->PagingReady;
    GfxAccessRelease(Device);
    return result;
}
// ---- start and stop -------------------------------------------------------------------------------------------------------

NTSTATUS GfxStart(_Inout_ BC250_DEVICE* Device)
{
    BC250_GFX* gfx;

    GfxWaveSamplingReset(Device);
    Device->Gfx = NULL;
    Device->GfxStopQuiet = TRUE;
    Device->GfxStopPrepared = FALSE;
    if (!Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile) || !Device->MmioGfxEnabled ||
        Device->Psp == NULL || Device->GpuMem == NULL) return STATUS_SUCCESS;
    gfx = (BC250_GFX*)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*gfx), BC250_GFX_TAG);
    if (gfx == NULL) return STATUS_SUCCESS;         // never fails the start
    gfx->Sequence.Name = "gfx";
    gfx->Sequence.Read = MmioGfxRead;
    gfx->Sequence.Write = MmioGfxWrite;
    gfx->Sequence.PlanAnswers = GfxPlanAnswers;
    gfx->Sequence.PassesFault = GfxPassesFault;
    // ADR 0008 stage C. Read once here and never again, like every other gate: a submission path that could be opened
    // while the device runs would be a path nobody had decided to open.
    //   EnableGpuSubmit  REG_DWORD  1 = GfxSubmitIbs may write the gfx ring. Needs EnableGfx and EnableIh (stage 8).
    gfx->SubmitGate = (GuardReadSetting(L"EnableGpuSubmit", 0) == 1);
    // ADR 0008 stage D. Read once, like every other gate: node 1's existence for
    // this device start is decided here and nowhere else.
    //   EnablePagingNode  REG_DWORD  1 = node 1 (SDMA0, the paging node) exists in the table and may submit.
    //                                 Needs EnableGpuSubmit's own preconditions (EnableGfx, EnableIh at stage 8).
    gfx->PagingCpuBootstrap = TRUE;
    gfx->PagingGate = (GuardReadSetting(L"EnablePagingNode", 0) == 1);
    //   HotSubmitLog  REG_DWORD  1 = the three per-submit lines of SubmitIbsLocked reach the log ring. Default 0:
    //                            they wrote 3871 lines a second and 75 % of the ring was overwritten unread (D5).
    gfx->HotSubmitLog = (GuardReadSetting(L"HotSubmitLog", 0) == 1);
    gfx->HotSubmitLinesSkipped = 0;
    //   EnableVmidPool  REG_DWORD  0 = every WDDM job at VMID 1, as 0.7.213.1. Absent or any other value = a VMID per
    //                              page-table root from a pool (vmid_pool.h). Until the bring-up read at the first
    //                              pool submit, the pool is VMID 1 alone.
    gfx->VmidPoolGate = (GuardReadSetting(L"EnableVmidPool", 1) != 0);
    //   EnableRingVmFlush  REG_DWORD  Absent or any value but 0 = the root write and the invalidation of a job are
    //                                 packets in front of its frame. 0 = the MMIO flush of 0.7.216.24 ahead of the
    //                                 frame, byte for byte: the rollback. Independent of
    //                                 EnableVmidPool; both on is the recommended pair and the default.
    //   EnableVmFlushElide REG_DWORD  Absent or any value but 0 = elide the per-submit ring VM flush when the ring
    //                                 already flushed (VMID, RootPhysical) at the current VidMmPteGen with zero
    //                                 paging in flight. 0 = flush every ring submit (rollback). Default 1.
    gfx->RingVmFlushGate = (GuardReadSetting(L"EnableRingVmFlush", 1) != 0);
    gfx->RingVmFlushElideGate = (GuardReadSetting(L"EnableVmFlushElide", 1) != 0);
    Bc250VmFlushRingReset(&gfx->GfxFlushState);
    Bc250VmFlushRingReset(&gfx->ComputeFlushState);
    (void)VidMmBumpPteGen(Device);
    // Node 2, the compute ring (docs/design/compute-node.md). EnableComputeQueue is the person's switch, in both
    // flavours ("Compute queue" in the control app): absent or 1 = open, 0 = closed, read once for this start.
    // Node 2 also needs every gate it rests on: EnableGpuSubmit (the ring), the paging node (node 2 is ordinal 2),
    // the VMID pool (a job needs a VMID of its own) and the ring VM flush (the compute ring has no MMIO root write
    // path).
    {
        BOOLEAN setting = (GuardReadSetting(L"EnableComputeQueue", 1) != 0);
        BOOLEAN rests = gfx->SubmitGate && gfx->PagingGate && gfx->VmidPoolGate && gfx->RingVmFlushGate;

        gfx->ComputeGate = setting && rests;
        gfx->ComputeOffBySetting = !setting && rests;
    }
    gfx->VmidMembers = (USHORT)(1u << BC250_VMID_LEGACY);
    ExInitializeFastMutex(&gfx->GfxRingLock);
    ExInitializeFastMutex(&gfx->ComputeRingLock);
    KeInitializeSpinLock(&gfx->VmidLock);
    KeInitializeSpinLock(&gfx->Sdma0RingLock);
    // BD-097: the paging submit line's rate limit starts over at every device start, so the first submits of a
    // start are always in the log in full.
    KeInitializeSpinLock(&gfx->PagingLogLock);
    Bc250LogRateReset(&gfx->PagingLogRate);
    Device->Gfx = gfx;
    GfxAccessOpen(Device);
    GuardLog("gfx: ready, GPU submission %s, paging node %s, hot submit log %s", gfx->SubmitGate ? "allowed" : "off",
             gfx->PagingGate ? "allowed" : "off", gfx->HotSubmitLog ? "on" : "off");
    GuardLog("gfx: VMID pool %s", gfx->VmidPoolGate ? "on (EnableVmidPool)" : "off (EnableVmidPool 0): every job at VMID 1");
    GuardLog("gfx: VM flush %s (elide %s)", gfx->RingVmFlushGate ? "on the ring (EnableRingVmFlush), engine 1" :
             "by MMIO before the frame (EnableRingVmFlush 0), engine 17",
             gfx->RingVmFlushElideGate ? "on" : "off");
    GuardLog("gfx: compute node %s", gfx->ComputeGate ? "open: node 2 on compute ring 1, fence slot 11, engine 4" :
             gfx->ComputeOffBySetting ? "closed (EnableComputeQueue 0)" : "closed (a gate it rests on is closed)");
    return STATUS_SUCCESS;
}

// PnP/unwind hardware phase. Keep the owner, ring mappings and GpuMem alive
// through PSP and GART retirement. Manual diagnostic Fini remains combined.
void GfxPrepareStop(_Inout_ BC250_DEVICE* Device)
{
    BC250_GFX* gfx;
    struct amdgpu_device* adev = NULL;
    BOOLEAN gartEnabled, quiet;
    long undo = 0;

    KeEnterCriticalRegion();
    ExAcquirePushLockExclusive(&Device->GfxPagingLock);
    ExAcquireFastMutex(&Device->GartLock);
    GfxAccessClose(Device);
    if (!Device->GfxStopPrepared) {
        Device->GfxStopPrepared = TRUE;
        quiet = Device->GfxStopQuiet;
        gfx = (BC250_GFX*)Device->Gfx;
        if (gfx != NULL && (gfx->StagesDone != 0 || gfx->SetUp)) {
            quiet = FALSE;
            if (NT_SUCCESS(GartDevice(Device, &adev, &gartEnabled))) {
                void* previousBackend = adev->backend;
                adev->backend = &gfx->Sequence;
                SequenceBegin(&gfx->Sequence, Device, FALSE, NULL, 0);
                GpuMemBeginSequence(Device, NULL, 0);
                quiet = HaltForMappingRetirement(Device, gfx, adev, &undo) && undo == 0 && NT_SUCCESS(gfx->Sequence.Fault);
                adev->backend = previousBackend;
            }
        }
        quiet = quiet && !Device->GfxTlbBootstrap;
        Device->GfxStopQuiet = quiet;
        if (!quiet || !Device->IhQuiet) Device->GpuStopUnconfirmed = TRUE;
    }
    ExReleaseFastMutex(&Device->GartLock);
    ExReleasePushLockExclusive(&Device->GfxPagingLock);
    KeLeaveCriticalRegion();
}

// Storage phase: all consumers and translation hardware have retired. GART's
// owner and table still exist here; final firmware restore/destruction follows.
void GfxStop(_Inout_ BC250_DEVICE* Device)
{
    BC250_GFX* gfx;
    struct amdgpu_device* adev = NULL;
    BOOLEAN gartEnabled, quiet;

    KeEnterCriticalRegion();
    ExAcquirePushLockExclusive(&Device->GfxPagingLock);
    ExAcquireFastMutex(&Device->GartLock);
    GfxAccessClose(Device);
    quiet = Device->GfxStopPrepared && Device->GfxStopQuiet && Device->IhQuiet &&
            Device->PspStopQuiet && Device->GartStopPrepared && Device->GartStopQuiet;
    gfx = (BC250_GFX*)Device->Gfx;
    if (!quiet) {
        Device->GpuStopUnconfirmed = TRUE;
        GuardLog("gfx: retirement incomplete, retaining storage and owner");
        goto Done;
    }
    if (gfx != NULL && (gfx->StagesDone != 0 || gfx->SetUp)) {
        if (!NT_SUCCESS(GartDevice(Device, &adev, &gartEnabled))) {
            Device->GfxStopQuiet = FALSE;
            Device->GpuStopUnconfirmed = TRUE;
            goto Done;
        }
        {
            void* previousBackend = adev->backend;
            adev->backend = &gfx->Sequence;
            SequenceBegin(&gfx->Sequence, Device, FALSE, NULL, 0);
            GpuMemBeginSequence(Device, NULL, 0);
            ReleaseStoppedStorage(Device, gfx, adev, TRUE, 0);
            adev->backend = previousBackend;
        }
    }
    if (!Device->GfxStopQuiet) Device->GpuStopUnconfirmed = TRUE;
    GpuMemStop(Device, Device->GfxStopQuiet);
    Device->Gfx = NULL;
    if (gfx != NULL) ExFreePoolWithTag(gfx, BC250_GFX_TAG);
Done:
    ExReleaseFastMutex(&Device->GartLock);
    ExReleasePushLockExclusive(&Device->GfxPagingLock);
    KeLeaveCriticalRegion();
}

// Retained OS DMA contains commands, staging and synchronization storage.
// All addresses stay virtual; submission supplies the privileged root.
NTSTATUS GfxPagingBuildVirtualPtes(BC250_DEVICE* Device, ULONGLONG Source,
    ULONGLONG Destination, ULONG Entries, PVOID Buffer, ULONGLONG DmaBase,
    ULONG Offset, ULONG Free, PAGING_NATIVE_RESULT* Built)
{
    BC250_GFX* gfx;
    struct bc250_sdma_virtual_ptes layout;
    unsigned budget;
    int result;
    NTSTATUS status=STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Built,sizeof(*Built));
    if(!Device || !Buffer || !DmaBase || DmaBase>MAXULONGLONG-Offset)return status;
    KeEnterCriticalRegion();ExAcquirePushLockShared(&Device->GfxPagingLock);
    gfx=(BC250_GFX*)Device->Gfx;
    if(!gfx || !gfx->PagingReady || !gfx->PagingRing || !gfx->PagingDevicePtr)goto Done;
    budget=4u*PagingStreamCapacity(Free,Offset,BC250_GFX_PAGING_BUFFER_BYTES,
        gfx->PagingRing->max_dw,gfx->PagingRing->funcs->align_mask,
        bc250_sdma_fence_size(gfx->PagingRing,AMDGPU_FENCE_FLAG_INT));
    result=bc250_sdma_build_virtual_ptes(gfx->PagingDevicePtr,Buffer,budget,DmaBase+Offset,
        Source,Destination,Entries,&layout);
    if(result==BC250_SDMA_PAGING_INSUFFICIENT)status=STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    else if(result==BC250_SDMA_PAGING_OK) {
        Built->Bytes=layout.bytes;Built->IbOffset=layout.ib_offset;
        Built->IbDwords=layout.ib_dwords;Built->CsaOffset=layout.csa_offset;
        Built->Moved=(ULONGLONG)Entries*8u;status=STATUS_SUCCESS;
    }
Done:
    ExReleasePushLockShared(&Device->GfxPagingLock);KeLeaveCriticalRegion();
    return status;
}
