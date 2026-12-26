/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Interrupts (milestone M6, ADR 0007): the IH ring of the GPU's interrupt controller and the miniport's interrupt and
// DPC routines.
//
// What amdgpu does on this part (navi10_ih.c, E03 trace 0.252832 to 0.252845 s): a ring buffer in GTT memory that the
// interrupt controller writes 32-byte vectors into, a write-back slot for its write pointer, a doorbell for the read
// pointer. Sources (CP end-of-pipe, faults, SDMA traps) are enabled elsewhere (gfx.c's interrupt stage); with the ring
// disabled their enable bits do nothing. The sequence is driver/shim/bc250_ih.c, replayed on the host against that trace.
//
//   <service key>\Parameters
//     EnableIh    REG_DWORD  1 = allow the IH command. Needs EnableGfx (the ring is GTT memory of gpumem.c). Default 0.
//
// One escape (BC250_ESCAPE_RUN_IH), four operations:
//   PLAN    ring set up in memory, navi10_ih_irq_init() against the real registers without executing a write, torn down
//   INIT    needs the GART enabled. Ring set up, programmed, enabled; from here on the interrupt routine takes interrupts
//   FINI    ring disabled, DPCs drained, memory given back if the ring reads disabled
//   STATE   the out fields only; answers with the gate closed as well (what Windows assigned, the counts)
// The driver does FINI by itself when the device stops, before everything else.
//
// Three contexts touch this file, and they share as little as possible:
//   the escape (PASSIVE/APC_LEVEL, Device->GartLock held)  sets the ring up and tears it down through the shim, as every
//                                                          other sequence; flips Active last on the way up, first on
//                                                          the way down
//   the interrupt routine (DIRQL)                           counts, asks for the DPC; touches no register
//   the DPC (DISPATCH_LEVEL)                                the only consumer of the ring: reads the write-back slot and
//                                                          the ring (memory), advances the read pointer (doorbell).
//                                                          It has a struct amdgpu_device OF ITS OWN (a copy made after
//                                                          the init, with a sequence of its own as the backend): the
//                                                          escapes' adev->backend belongs to whoever holds GartLock.
//                                                          Its registers: IH_RB_CNTL, IH_RB_RPTR, IH_RB_WPTR, nothing
//                                                          else, and the one doorbell.
#include "bc250kmd.h"
#include "lab_gate.h" // BD-167: the user diagnostic entry is lab-only
#include "bc250kmd_escape.h"
#include "regs.generated.h"
#include "osssys_5_0_0_sh_mask.h"    // IH_STATUS field masks for the escape's decoded summary only; every offset
                                     // comes from regcalc, same as dcn.c's own sh_mask include
#include "bc250_gmc.h"
#include "bc250_ih.h"
#include "ih_fault.h"               // KMD193: the UTCL2 fault decode and its per-second bucket, host-tested
#include "lab_gate.h"               // BD-167: IhEscape() is the lab-only user entry to the IH diagnostic

#define BC250_IH_TAG 'hI2B'
#define BC250_IH_RB_ENABLE 0x00000001ul     // IH_RB_CNTL.RB_ENABLE (osssys_5_0_0_sh_mask.h), for the "is it off" read only
#define BC250_IH_RB_OVERFLOW_CLEAR 0x80000000ul     // IH_RB_CNTL.WPTR_OVERFLOW_CLEAR, for the plan's model only
// Identifier reference: Linux include/ivsrcid/dcn/irqsrcs_dcn_1_0.h,
// DCN_1_0__SRCID__OTG0_IHC_V_UPDATE_NO_LOCK_INTERRUPT; DCE client in soc15_ih_clientid.h.
#define BC250_IH_DCE_CLIENT 4u
#define BC250_IH_OTG0_VUPDATE_SOURCE 0x57u
#define BC250_IH_DPC_ROUNDS 4              // amdgpu_ih_process() looks again after publishing the read pointer

typedef struct _BC250_IH_STATS {
    ULONG Rptr;
    ULONG EntryCount, OverflowCount, DecodeErrors;
    ULONG KindCount;
    BC250_ESCAPE_IV_KIND Kinds[BC250_IH_MAX_KINDS];
    ULONG LastNext, LastCount;
    BC250_ESCAPE_IV Last[BC250_IH_MAX_LAST];
} BC250_IH_STATS;

typedef struct _BC250_IH {
    volatile LONG Active;               // the ring is enabled and the DPC may consume it
    volatile LONG OurInterrupts;        // interrupt routine calls taken as ours
    volatile LONG DpcCount;
    volatile LONG VsyncPending; // consumed vector may have arrived after the ISR poll
    volatile LONG InDpc;                // one consumer at a time: nothing documented says the DPC is not re-entered
    volatile LONG DpcAgain;             // a DPC that found the consumer busy asks it for another pass
    BC250_SEQUENCE Sequence;            // the escape's
    BC250_SEQUENCE DpcSequence;         // the DPC's: begun once per INIT, no list of writes, Dpc set
    BC250_SEQUENCE EnableSequence;     // DIRQL-safe backend, no caller-owned storage
    BC250_SEQUENCE_WRITE EnableWrites[BC250_IH_ENABLE_WRITES];  // the enable's writes, copied out after synchronization
    struct amdgpu_device* DpcAdev;      // the DPC's own device, valid while Active
    BOOLEAN SetUp;                      // bc250_ih_setup has allocated
    BOOLEAN PowerSuspended;             // retained ring backing, hardware disabled
    BOOLEAN Enabled;                    // navi10_ih_irq_init() ran on the hardware
    ULONG Rptr;                         // the DPC's alone
    // Written by the DPC, copied by the escape, both under StatsLock, which is held over memory only: never across a
    // register access, and never while the caller's buffer is written (that happens from Snapshot, without the lock).
    KSPIN_LOCK StatsLock;
    BC250_IH_STATS Stats;
    BC250_IH_STATS Snapshot;            // the escape's, under GartLock
    // KMD193: UTCL2 VM faults, under StatsLock like Stats. The registers and the log line are the DPC's, after
    // the lock is released (ih_fault.h; bsod-245 item 1).
    BC250_IH_FAULT_STATE Faults;
} BC250_IH;

// ---- the DPC's registers ---------------------------------------------------------------------------------------------

static BOOLEAN DpcMayTouch(ULONG Offset)
{
    return Offset == BC250_REG_OSSSYS_IH_RB_CNTL || Offset == BC250_REG_OSSSYS_IH_RB_RPTR || Offset == BC250_REG_OSSSYS_IH_RB_WPTR;
}

static NTSTATUS DpcRead(_In_ const BC250_DEVICE* Device, ULONG Offset, _Out_ ULONG* Value)
{
    *Value = 0;
    return DpcMayTouch(Offset) ? MmioIhRead(Device, Offset, Value) : STATUS_ACCESS_DENIED;
}

static NTSTATUS DpcWrite(_In_ const BC250_DEVICE* Device, ULONG Offset, ULONG Value)
{
    return DpcMayTouch(Offset) ? MmioIhWrite(Device, Offset, Value) : STATUS_ACCESS_DENIED;
}

// ---- the interrupt routine and the DPC -------------------------------------------------------------------------------

// At DIRQL. With a message interrupt every call is ours; on a line anything may share it, and nothing is ours while the
// ring is off.
BOOLEAN IhInterrupt(_Inout_ BC250_DEVICE* Device)
{
    BC250_IH* ih = (BC250_IH*)Device->Ih;

    if (ih == NULL || ih->Active == 0) return FALSE;
    InterlockedIncrement(&ih->OurInterrupts);
    Device->Dxgk.DxgkCbQueueDpc(Device->Dxgk.DeviceHandle);
    return TRUE;
}

static void Note(_Inout_ BC250_IH_STATS* Ih, _In_ const struct bc250_iv_entry* Entry)
{
    BC250_ESCAPE_IV* last = &Ih->Last[Ih->LastNext];
    ULONG i;

    ProgressIhVector(Entry->client_id, Entry->src_id);   // lock-free, for a dump (hang.c); Kinds is the escape's
    Ih->EntryCount++;
    for (i = 0; i < Ih->KindCount; i++)
        if (Ih->Kinds[i].ClientId == Entry->client_id && Ih->Kinds[i].SourceId == Entry->src_id) break;
    if (i < BC250_IH_MAX_KINDS)
    {
        if (i == Ih->KindCount) { Ih->Kinds[i].ClientId = Entry->client_id; Ih->Kinds[i].SourceId = Entry->src_id; Ih->Kinds[i].Count = 0; Ih->KindCount++; }
        Ih->Kinds[i].Count++;
    }
    last->ClientId = Entry->client_id;
    last->SourceId = Entry->src_id;
    last->RingId = Entry->ring_id;
    last->VmId = Entry->vmid;
    last->VmIdSrc = Entry->vmid_src;
    last->Pasid = Entry->pasid;
    last->SrcData[0] = Entry->src_data[0];
    last->SrcData[1] = Entry->src_data[1];
    last->SrcData[2] = Entry->src_data[2];
    last->SrcData[3] = Entry->src_data[3];
    last->Timestamp = Entry->timestamp;
    Ih->LastNext = (Ih->LastNext + 1) % BC250_IH_MAX_LAST;
    if (Ih->LastCount < BC250_IH_MAX_LAST) Ih->LastCount++;
}

// KMD193 (bsod-245 item 1). At DISPATCH_LEVEL, with the stats lock NOT held: the bucket said this vector opened
// a new second of faults, so one line goes into the ring and the gfxhub's fault latch is read once. The latch
// belongs to the first fault of the burst and MORE_FAULTS counts the rest, which is why reading it once per
// burst is the right number of reads and reading it per vector would be 225 of them inside one DPC.
//
// Reads only, through MmioRead's general read table (the three offsets come from tools/regcalc through
// regs.generated.h). A refused read logs as zero rather than silently vanishing. Nothing here clears the latch:
// clearing it is a write, and this driver does not write GCVM registers.
static void IhFaultReport(_In_ const BC250_DEVICE* Device, _In_ const BC250_IH_FAULT_STATE* Fault)
{
    ULONG status = 0, lo = 0, hi = 0, refused = 0;
    ULONGLONG latched;

    if (Device != NULL && Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile)) {
        if (!NT_SUCCESS(MmioRead(Device, BC250_REG_GC_GCVM_L2_PROTECTION_FAULT_STATUS, &status))) refused++;
        if (!NT_SUCCESS(MmioRead(Device, BC250_REG_GC_GCVM_L2_PROTECTION_FAULT_ADDR_LO32, &lo))) refused++;
        if (!NT_SUCCESS(MmioRead(Device, BC250_REG_GC_GCVM_L2_PROTECTION_FAULT_ADDR_HI32, &hi))) refused++;
    } else {
        refused = 3;
    }
    latched = (((ULONGLONG)hi << 32) | lo) << 12;        // the registers hold the page frame, not the byte
    GuardLog("ih: GPU FAULT va 0x%llX vmid %lu %s %s ring 0x%lX src 0x%lX src1 0x%lX, %lu in the second before, "
             "%llu total, burst %lu",
             Fault->FirstVa, Fault->VmId, Fault->Write ? "write" : "read", Fault->Retry ? "retry" : "no-retry",
             Fault->RingId, Fault->SourceId, Fault->SrcData1, Fault->PreviousInSecond, Fault->Total,
             Fault->Bursts);
    GuardLog("ih: GPU FAULT latch status 0x%08X cid %lu %s vmid %lu rw %lu perm 0x%lX walker 0x%lX more %lu "
             "mapping %lu page 0x%llX, %lu register(s) refused", status, BC250_GCVM_FAULT_CID(status),
             Bc250GfxhubClientName(BC250_GCVM_FAULT_CID(status)), BC250_GCVM_FAULT_VMID(status),
             BC250_GCVM_FAULT_RW(status), BC250_GCVM_FAULT_PERMISSIONS(status),
             BC250_GCVM_FAULT_WALKER_ERROR(status), BC250_GCVM_FAULT_MORE(status),
             BC250_GCVM_FAULT_MAPPING(status), latched, refused);
    // KMD214: with the VMID pool a VMID belongs to one root only for a while, so the VMID alone no longer names
    // the process. Who held the vector's VMID, and the latch's when it differs (gfx.c, from the table and the
    // history of retired tenancies).
    if (Device != NULL)
        GfxVmidReport(Device, "ih: GPU FAULT vector", (ULONG)Fault->VmId);
    if (Device != NULL && refused == 0 && BC250_GCVM_FAULT_VMID(status) != (ULONG)Fault->VmId)
        GfxVmidReport(Device, "ih: GPU FAULT latch", BC250_GCVM_FAULT_VMID(status));
}

// At DISPATCH_LEVEL. amdgpu_ih_process(): consume up to the write pointer, publish the read pointer, look again. Every
// vector advances the read pointer whether its source is known or not: an unknown source must not wedge the ring.
static BOOLEAN Consume(_In_ const BC250_DEVICE* Device, _Inout_ BC250_IH* ih)
{
    struct amdgpu_device* adev;
    struct bc250_iv_entry entry;
    BC250_IH_FAULT_STATE faultReport = { 0 };       // KMD193: a copy taken under the lock, logged after it
    ULONG round, budget;
    u32 wptr, rptr;
    bool overflowed;

    adev = ih->DpcAdev;
    budget = adev->irq.ih.ring_size / 32;           // one pass over the whole ring per DPC at most
    for (round = 0; round < BC250_IH_DPC_ROUNDS; round++)
    {
        ULONG errors = 0;
        BOOLEAN reportFault = FALSE;
        // BD-167 (G3): a CP privilege or decode fault seen this round. Captured under the stats lock, acted on
        // after the release (like the UTCL2 report), so the node close and its log line run outside the lock.
        BOOLEAN cpFault = FALSE;
        ULONG cpFaultSrc = 0, cpFaultRing = 0, cpFaultVmid = 0, cpFaultCount = 0;
        // KMD193: one whole second is the fault bucket. Taken once per round, outside the lock, and callable
        // at any IRQL (ntddk.h); the bucket key must not depend on how many vectors the round decodes.
        ULONGLONG second = KeQueryInterruptTime() / 10000000ull;

        wptr = bc250_ih_get_wptr(adev, &overflowed);
        // A refused access stops the DPC's sequence (sequence.c: reads answer all ones from then on, which would look
        // like an overflow with a write pointer of garbage). Nothing is consumed any more; STATE reports the offset.
        // The same for a write pointer that is not a multiple of a vector: the decode reads eight dwords from it.
        if (!NT_SUCCESS(ih->DpcSequence.Fault) || (wptr & 31) != 0 || (overflowed && (adev->irq.ih.rptr & 31) != 0))
        {
            InterlockedExchange(&ih->Active, 0);
            errors = 1;
        }
        else if (overflowed) ih->Rptr = adev->irq.ih.rptr;
        rptr = ih->Rptr;

        KeAcquireSpinLockAtDpcLevel(&ih->StatsLock);        // memory only from here to the release
        if (overflowed) ih->Stats.OverflowCount++;
        while (errors == 0 && rptr != wptr && budget != 0)
        {
            if (bc250_ih_decode(adev, &rptr, &entry) != 0) { errors++; rptr = wptr; break; }
            if (entry.client_id == BC250_IH_DCE_CLIENT && entry.src_id == BC250_IH_OTG0_VUPDATE_SOURCE)
                InterlockedExchange(&ih->VsyncPending, 1);
            // KMD193: a UTCL2 VM fault. The bucket is memory, like everything else under this lock; the
            // register read and the log line wait for the release below.
            if (entry.client_id == BC250_IH_UTCL2_CLIENT &&
                Bc250IhFaultNote(&ih->Faults, second, entry.vmid, entry.ring_id, entry.src_id,
                                 entry.src_data[0], entry.src_data[1]))
            {
                faultReport = ih->Faults;
                reportFault = TRUE;
            }
            // BD-167 (G3): a CP privileged-register / privileged-instruction / bad-op fault. The CP has stopped on
            // the guilty job; remember it and close the owning engine after the lock so dxgkrnl tears the context
            // down, instead of only counting the vector in Note() below.
            if (Bc250IhIsCpPrivFault(entry.client_id, entry.src_id))
            {
                cpFault = TRUE;
                cpFaultSrc = entry.src_id;
                cpFaultRing = entry.ring_id;
                cpFaultVmid = entry.vmid;
                cpFaultCount++;
            }
            Note(&ih->Stats, &entry);
            budget--;
        }
        ih->Stats.DecodeErrors += errors;
        ih->Stats.Rptr = rptr;
        KeReleaseSpinLockFromDpcLevel(&ih->StatsLock);

        // KMD193: before the Active check below - a fault matters most on the way down.
        if (reportFault) IhFaultReport(Device, &faultReport);
        // BD-167 (G3): a CP privilege/decode fault closes the gfx node (node 0: every gfx and compute submission
        // runs there) through the recovery path, so QueryEngineStatus reports it unresponsive and dxgkrnl removes
        // the faulting context. GfxVmidReport names who held the vector's VMID.
        if (cpFault)
        {
            GuardLog("ih: CP %s fault, vmid %lu ring 0x%lX src %lu, %lu this round; closing gfx node for recovery",
                     Bc250IhCpPrivFaultName(cpFaultSrc), cpFaultVmid, cpFaultRing, cpFaultSrc, cpFaultCount);
            GfxVmidReport(Device, "ih: CP fault vector", cpFaultVmid);
            WddmReportEngineFault(Device, Bc250IhCpPrivFaultName(cpFaultSrc),
                                  (BOOLEAN)Bc250IhCpFaultIsCompute(cpFaultRing));
        }
        if (ih->Active == 0) return FALSE;
        ih->Rptr = rptr;
        // Publish even an unchanged RPTR: a serviced MSI must be rearmed.
        bc250_ih_set_rptr(adev, rptr);

        // A vector can arrive between the earlier empty read and publication.
        // Observe it explicitly instead of assuming rearm is level-triggered.
        wptr = bc250_ih_get_wptr(adev, &overflowed);
        if (!NT_SUCCESS(ih->DpcSequence.Fault) || (wptr & 31) != 0 ||
            (overflowed && (adev->irq.ih.rptr & 31) != 0))
        {
            InterlockedExchange(&ih->Active, 0);
            KeAcquireSpinLockAtDpcLevel(&ih->StatsLock);
            ih->Stats.DecodeErrors++;
            KeReleaseSpinLockFromDpcLevel(&ih->StatsLock);
            return FALSE;
        }
        if (overflowed)
        {
            // get_wptr already acknowledged overflow. Preserve its recovery
            // position before a later read no longer exposes the overflow bit.
            ih->Rptr = adev->irq.ih.rptr;
            KeAcquireSpinLockAtDpcLevel(&ih->StatsLock);
            ih->Stats.OverflowCount++;
            ih->Stats.Rptr = ih->Rptr;
            KeReleaseSpinLockFromDpcLevel(&ih->StatsLock);
        }
        if (ih->Active == 0 || wptr == ih->Rptr) return FALSE;
        if (budget == 0 || round + 1 == BC250_IH_DPC_ROUNDS) return TRUE;
    }
    return FALSE;
}

// The read pointer and the doorbell are outside the spin lock, so two consumers at once would take vectors twice and
// could move the read pointer backwards. Whoever finds the consumer busy leaves a request and looks once more: either
// the consumer sees the request after it lets go, or the latecomer sees the consumer gone (both are interlocked).
void IhDpc(_Inout_ BC250_DEVICE* Device)
{
    BC250_IH* ih = (BC250_IH*)Device->Ih;
    BOOLEAN pending, requeued = FALSE;
    ULONG passes = 0;

    if (ih == NULL || ih->Active == 0) return;
    InterlockedIncrement(&ih->DpcCount);
    // KMD172: the returns of this loop became breaks, so that one progress exit records every way out. The passes
    // count shows the DpcAgain handoff: each restart is a fresh Consume budget within this one invocation.
    ProgressEnter(ProgressSiteIhDpc);
    for (;;)
    {
        if (InterlockedCompareExchange(&ih->InDpc, 1, 0) != 0)
        {
            InterlockedExchange(&ih->DpcAgain, 1);
            if (ih->InDpc != 0) break;
            continue;
        }
        InterlockedExchange(&ih->DpcAgain, 0);
        pending = Consume(Device, ih);
        passes++;
        InterlockedExchange(&ih->InDpc, 0);
        if (pending && ih->Active != 0)
        {
            // Yield after the work budget. Reusing DpcAgain here would spin in
            // this invocation instead of returning execution to the scheduler.
            Device->Dxgk.DxgkCbQueueDpc(Device->Dxgk.DeviceHandle);
            requeued = TRUE;
            break;
        }
        if (InterlockedExchange(&ih->DpcAgain, 0) == 0 || ih->Active == 0) break;
    }
    ProgressIhDone(passes, requeued);
    ProgressExit(ProgressSiteIhDpc, (LONG)passes);
}

// Consume only the notification latch, never hold the IH stats lock across DCN.
BOOLEAN IhTakeVsync(_Inout_ BC250_DEVICE* Device)
{
    BC250_IH* ih = (BC250_IH*)Device->Ih;
    if (ih == NULL) return FALSE;
    return InterlockedExchange(&ih->VsyncPending, 0) != 0 && ih->Active != 0;
}

// Caller holds GartLock, hardware preparation completed with delivery disabled.
// The DPC copy and this context reside in nonpaged memory.
typedef struct _BC250_IH_ENABLE_CONTEXT {
    BC250_IH* Ih;
    struct amdgpu_device* Adev;
    long Result;
    BOOLEAN Invoked;
} BC250_IH_ENABLE_CONTEXT;

static BOOLEAN IhEnableRoutine(PVOID Context)
{
    BC250_IH_ENABLE_CONTEXT* enable=(BC250_IH_ENABLE_CONTEXT*)Context;
    enable->Invoked=TRUE;
    // ISR cannot run concurrently with this transition. A DPC on another CPU
    // may run once Active is set: its complete, prepared ring is already valid.
    InterlockedExchange(&enable->Ih->Active,1);
    enable->Result=bc250_ih_hw_enable(enable->Adev);
    if (enable->Result!=0 || !NT_SUCCESS(enable->Ih->EnableSequence.Fault)) {
        InterlockedExchange(&enable->Ih->Active,0);
        return FALSE;
    }
    return TRUE;
}

// Append what the enable wrote to the escape's report. The enable runs at DIRQL and records into EnableWrites, because
// the caller's buffer may not be touched there; this runs after the synchronization and copies the entries across.
// WriteCount counts every write the enable made, recorded or not, which is what the escape reports; the loop copies
// only the ones there was room for, in both buffers.
static void IhMergeEnableWrites(_Inout_ BC250_IH* Ih)
{
    ULONG made=Ih->EnableSequence.WriteCount, i;
    ULONG copied=made<BC250_IH_ENABLE_WRITES?made:BC250_IH_ENABLE_WRITES;

    for (i=0; i<copied; i++) {
        if (Ih->Sequence.WriteCount+i>=Ih->Sequence.MaxWrites) break;
        Ih->Sequence.Writes[Ih->Sequence.WriteCount+i]=Ih->EnableWrites[i];
    }
    Ih->Sequence.WriteCount+=made;
}

static NTSTATUS IhPublishAndEnable(BC250_DEVICE* Device, BC250_IH* Ih,
                                   struct amdgpu_device* Adev, long* Result)
{
    BC250_IH_ENABLE_CONTEXT enable;
    BOOLEAN returned=FALSE;
    NTSTATUS status;
    KIRQL irql;
    void* previousBackend=Adev->backend;
    *Result=0;
    if (!Device->Dxgk.DxgkCbSynchronizeExecution ||
        !Device->Dxgk.DxgkCbQueueDpc || !Ih->DpcAdev)
        return STATUS_DEVICE_NOT_READY;

    *Ih->DpcAdev=*Adev;
    Ih->DpcAdev->backend=&Ih->DpcSequence;
    SequenceBegin(&Ih->DpcSequence,Device,FALSE,NULL,0);
    Ih->Rptr=0;
    KeAcquireSpinLock(&Ih->StatsLock,&irql);
    RtlZeroMemory(&Ih->Stats,sizeof(Ih->Stats));
    InterlockedExchange(&Ih->VsyncPending,0);
    KeReleaseSpinLock(&Ih->StatsLock,irql);

    // The escape's output may not be safe at DIRQL. Record into owned storage
    // and copy after synchronization. Dpc suppresses RecordFault's GuardLog.
    Ih->EnableSequence.Name="ih enable";
    Ih->EnableSequence.Read=DpcRead;
    Ih->EnableSequence.Write=DpcWrite;
    Ih->EnableSequence.Dpc=TRUE;
    SequenceBegin(&Ih->EnableSequence,Device,FALSE,Ih->EnableWrites,BC250_IH_ENABLE_WRITES);
    RtlZeroMemory(&enable,sizeof(enable));
    enable.Ih=Ih;
    enable.Adev=Adev;
    Adev->backend=&Ih->EnableSequence;
    status=Device->Dxgk.DxgkCbSynchronizeExecution(Device->Dxgk.DeviceHandle,
        IhEnableRoutine,&enable,0,&returned);
    Adev->backend=previousBackend;
    *Result=enable.Result;

    IhMergeEnableWrites(Ih);
    if (!NT_SUCCESS(Ih->EnableSequence.Fault)) {
        Ih->Sequence.Fault=Ih->EnableSequence.Fault;
        Ih->Sequence.FaultOffset=Ih->EnableSequence.FaultOffset;
    }
    if (!NT_SUCCESS(status)) return status;
    if (!NT_SUCCESS(Ih->EnableSequence.Fault)) return Ih->EnableSequence.Fault;
    if (!enable.Invoked || !returned || enable.Result!=0) return STATUS_IO_DEVICE_ERROR;
    return STATUS_SUCCESS;
}

// ---- the escape ------------------------------------------------------------------------------------------------------

// As gfx.c's: a PLAN answers a read of a register it has planned a write to with the planned value. The sequence reads
// IH_RB_CNTL three times and writes it five times, so every read but the first answers from a planned write.
static BOOLEAN IhPlanAnswers(_In_ BC250_SEQUENCE* Sequence, ULONG DwordIndex, _Out_ ULONG* Value)
{
    ULONG offset = DwordIndex * 4, i;

    *Value = 0;
    if (Sequence->Writes == NULL) return FALSE;
    for (i = min(Sequence->WriteCount, Sequence->MaxWrites); i-- > 0; )
    {
        if (Sequence->Writes[i].Offset != offset) continue;
        *Value = Sequence->Writes[i].Value;
        // IH_RB_CNTL.WPTR_OVERFLOW_CLEAR does not stay written: unit A's trace has C03101A0 going in at 0.252838 s and
        // 403101A0 read back at 0.252845 s. The same declaration as the host replay's (driver/shim/test/replay_ih.c).
        if (offset == BC250_REG_OSSSYS_IH_RB_CNTL) *Value &= ~BC250_IH_RB_OVERFLOW_CLEAR;
        return TRUE;
    }
    return FALSE;
}

// As gfx.c's: the ring is GTT memory, gpumem.c flushes the TLB after the bind, and the semaphore of that flush goes back
// even when the sequence has stopped.
static BOOLEAN IhPassesFault(_In_ BC250_SEQUENCE* Sequence, ULONG DwordIndex, ULONG Value)
{
    UNREFERENCED_PARAMETER(Sequence);
    return Value == 0 && DwordIndex == BC250_REG_MMHUB_MMVM_INVALIDATE_ENG17_SEM / 4;
}

static BOOLEAN RingReadsDisabled(_In_ const BC250_DEVICE* Device)
{
    ULONG cntl = 0xFFFFFFFFul;

    if (!NT_SUCCESS(MmioIhRead(Device, BC250_REG_OSSSYS_IH_RB_CNTL, &cntl))) return FALSE;
    GuardLog("ih: IH_RB_CNTL 0x%08X", cntl);
    return (cntl & BC250_IH_RB_ENABLE) == 0;
}

typedef struct _BC250_IH_CLOSE_CONTEXT {
    BC250_IH* Ih;
    BOOLEAN Invoked;
} BC250_IH_CLOSE_CONTEXT;

static BOOLEAN IhCloseRoutine(PVOID Context)
{
    BC250_IH_CLOSE_CONTEXT* close=(BC250_IH_CLOSE_CONTEXT*)Context;
    InterlockedExchange(&close->Ih->Active,0);
    close->Invoked=TRUE;
    return TRUE;
}

// GartLock held, <= APC_LEVEL. Synchronization joins any ISR which could have
// observed Active and queued a DPC. Only then may flushing join its consumers.
static BOOLEAN IhCloseInterruptAdmission(BC250_DEVICE* Device, BC250_IH* Ih)
{
    BC250_IH_CLOSE_CONTEXT close;
    BOOLEAN returned=FALSE;
    NTSTATUS status=STATUS_SUCCESS;
    RtlZeroMemory(&close,sizeof(close));
    close.Ih=Ih;
    if (Ih->Active || Ih->SetUp || Ih->Enabled) {
        if (!Device->Dxgk.DxgkCbSynchronizeExecution) status=STATUS_DEVICE_NOT_READY;
        else status=Device->Dxgk.DxgkCbSynchronizeExecution(Device->Dxgk.DeviceHandle,
            IhCloseRoutine,&close,0,&returned);
        if (!NT_SUCCESS(status) || !returned || !close.Invoked) {
            // Close new software work even when ISR exclusion is unavailable.
            // This fallback does not authorize hardware teardown or freeing.
            InterlockedExchange(&Ih->Active,0);
            KeFlushQueuedDpcs();
            Device->IhQuiet=FALSE;
            Device->GpuStopUnconfirmed=TRUE;
            return FALSE;
        }
    }
    KeFlushQueuedDpcs();
    return TRUE;
}

// With GartLock held and Adev->backend pointing at Ih->Sequence. Preserve the
// complete ring description and backing unless CPU retirement and halt succeed.
static BOOLEAN IhHaltRetained(BC250_DEVICE* Device, BC250_IH* Ih,
                              struct amdgpu_device* Adev)
{
    BOOLEAN quiet=TRUE;
    if (!IhCloseInterruptAdmission(Device,Ih)) return FALSE;
    if (Ih->Enabled) {
        bc250_ih_hw_fini(Adev);
        quiet=NT_SUCCESS(Ih->Sequence.Fault) && RingReadsDisabled(Device);
    }
    Device->IhQuiet=quiet;
    if (!quiet) {
        Device->GpuStopUnconfirmed=TRUE;
        return FALSE;
    }
    Ih->Enabled=FALSE;
    return TRUE;
}

static BOOLEAN Fini(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_IH* Ih, _In_ struct amdgpu_device* Adev)
{
    if (!IhHaltRetained(Device,Ih,Adev)) return FALSE;
    if (Ih->SetUp) bc250_ih_teardown(Adev);
    GpuMemRelease(Device, &Ih->Sequence, TRUE);
    Ih->SetUp=FALSE;
    Ih->PowerSuspended=FALSE;
    return TRUE;
}

// GartLock held, OS/private engine producers already quiesced. This is not
// teardown: retained GTT backing and mapping identities must survive sleep.
static NTSTATUS IhPowerRetainedLocked(BC250_DEVICE* Device, BC250_IH* Ih,
                                     struct amdgpu_device* Adev, BOOLEAN Resume)
{
    NTSTATUS status;
    long result;
    if (!Ih->SetUp || Device->GpuStopUnconfirmed) return STATUS_DEVICE_NOT_READY;
    if (!Resume) {
        if (Ih->PowerSuspended) return STATUS_SUCCESS;
        if (!IhHaltRetained(Device,Ih,Adev)) return STATUS_IO_DEVICE_ERROR;
        Ih->PowerSuspended=TRUE;
        return STATUS_SUCCESS;
    }
    if (!Ih->PowerSuspended || Ih->Enabled || Ih->Active || !Device->IhQuiet)
        return STATUS_INVALID_DEVICE_STATE;
    if (!Adev->irq.ih.ring || !Adev->irq.ih.wptr_cpu || !Adev->irq.ih.rptr_cpu)
        return STATUS_DEVICE_NOT_READY;
    // Reestablish disabled delivery first: pre-sleep quiet state alone cannot
    // prove what firmware left in the controller after a power transition.
    Ih->Enabled=TRUE; // from the first attempted hardware write, halt is required
    Device->IhQuiet=FALSE;
    result=bc250_ih_hw_prepare(Adev);
    status=Ih->Sequence.Fault;
    if (NT_SUCCESS(status) && result) status=STATUS_IO_DEVICE_ERROR;
    if (NT_SUCCESS(status)) {
        // Hardware RPTR/WPTR now start at zero with delivery disabled. Reset
        // matching CPU slots before publishing the consumer; old ring bytes
        // remain unreachable with empty pointers and no backing is freed.
        *Adev->irq.ih.wptr_cpu=0;
        *Adev->irq.ih.rptr_cpu=0;
        Adev->irq.ih.rptr=0;
        KeMemoryBarrier();
        status=IhPublishAndEnable(Device,Ih,Adev,&result);
    }
    if (!NT_SUCCESS(status)) {
        // Keep backing even on a failed restore; normal stop can retire it only
        // after a separately successful halt. Never route through Fini here.
        (void)IhHaltRetained(Device,Ih,Adev);
        return status;
    }
    Ih->PowerSuspended=FALSE;
    return STATUS_SUCCESS;
}

// BD-188 D-2: the witness proved a power loss, so the controller is at its
// power-on state with delivery disabled. Interrupt admission closes if the way down left it open (a refused halt),
// and the software takes the state of a successful retained halt, from which IhSetPowerRetained(TRUE) restores.
// The witness proves the chip state only, not that the OS stopped calling the ISR. IhQuiet therefore becomes TRUE
// only when admission is closed. Otherwise IhCloseInterruptAdmission keeps IhQuiet FALSE and GpuStopUnconfirmed
// TRUE, GfxPowerLost keeps GpuStopUnconfirmed, and the restore refuses: FAILED, as before D-2.
void IhPowerLost(BC250_DEVICE* Device)
{
    BC250_IH* ih;
    BOOLEAN suspended=FALSE,enabled=FALSE,quiet,closed=TRUE;
    LONG active=0;
    if (!Device || KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    ExAcquireFastMutex(&Device->GartLock);
    ih=(BC250_IH*)Device->Ih;
    quiet=Device->IhQuiet;
    if (ih) {
        suspended=ih->PowerSuspended;
        enabled=ih->Enabled;
        active=InterlockedCompareExchange(&ih->Active,0,0);
        if (active || !suspended) closed=IhCloseInterruptAdmission(Device,ih);
        InterlockedExchange(&ih->Active,0);
        ih->Enabled=FALSE;
        ih->PowerSuspended=TRUE;
        Device->IhQuiet=closed;
    }
    ExReleaseFastMutex(&Device->GartLock);
    GuardLog("ih: power lost: suspended %u->1, enabled %u->0, active %ld->0 (admission closed %u), quiet %u->%u",
             (ULONG)suspended,(ULONG)enabled,active,(ULONG)closed,(ULONG)quiet,(ULONG)Device->IhQuiet);
}

// PASSIVE/Level Three coordinator entry. Before resume the same GART owner and
// mappings must already be reconstructed; GartInitializeHardware is destructive.
NTSTATUS IhSetPowerRetained(BC250_DEVICE* Device, BOOLEAN Resume)
{
    BC250_IH* ih;
    struct amdgpu_device* adev=NULL;
    BOOLEAN gartEnabled=FALSE;
    NTSTATUS status;
    void* previousBackend;
    if (!Device || KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    ExAcquireFastMutex(&Device->GartLock);
    ih=(BC250_IH*)Device->Ih;
    if (!ih || !Device->MmioIhEnabled) {status=STATUS_DEVICE_NOT_READY;goto Done;}
    status=GartDevice(Device,&adev,&gartEnabled);
    if (!NT_SUCCESS(status)) goto Done;
    if (!gartEnabled) {status=STATUS_DEVICE_NOT_READY;goto Done;}
    previousBackend=adev->backend;
    adev->backend=&ih->Sequence;
    SequenceBegin(&ih->Sequence,Device,FALSE,NULL,0);
    status=IhPowerRetainedLocked(Device,ih,adev,Resume);
    adev->backend=previousBackend;
Done:
    ExReleaseFastMutex(&Device->GartLock);
    return status;
}

static void IhExecute(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_ESCAPE_IH* Data)
{
    BC250_IH* ih;
    struct amdgpu_device* adev = NULL;
    void* previousBackend = NULL;
    BOOLEAN gartEnabled = FALSE, plan = (Data->Op == BC250_IH_OP_PLAN);
    NTSTATUS status = STATUS_SUCCESS;
    ULONG vram, gtt;
    KIRQL irql;
    long result = 0;

    Data->Version = BC250_KMD_VERSION;
    Data->Result = 0;
    Data->FaultOffset = 0;
    Data->WriteCount = 0;
    Data->EntryCount = 0;
    Data->OverflowCount = 0;
    Data->Rptr = 0;
    Data->Wptr = 0;
    Data->Idle = 0;
    Data->InputIdle = 0;
    Data->BifInterruptLine = 0;
    Data->KindCount = 0;
    Data->LastCount = 0;
    RtlZeroMemory(Data->Kinds, sizeof(Data->Kinds));
    RtlZeroMemory(Data->Last, sizeof(Data->Last));
    RtlZeroMemory(Data->Writes, sizeof(Data->Writes));

    ExAcquireFastMutex(&Device->GartLock);
    ih = (BC250_IH*)Device->Ih;
    if (Data->Op > BC250_IH_OP_STATE) status = STATUS_INVALID_PARAMETER;
    else if (Data->Op != BC250_IH_OP_STATE && (ih == NULL || !Device->MmioIhEnabled || Device->GpuMem == NULL)) status = STATUS_DEVICE_NOT_READY;
    if (NT_SUCCESS(status) && Device->GpuStopUnconfirmed &&
        (Data->Op==BC250_IH_OP_INIT || Data->Op==BC250_IH_OP_PLAN)) status=STATUS_DEVICE_HARDWARE_ERROR;
    if (NT_SUCCESS(status) && Data->Op != BC250_IH_OP_STATE) status = GartDevice(Device, &adev, &gartEnabled);
    if (NT_SUCCESS(status) && Data->Op != BC250_IH_OP_STATE)
    {
        previousBackend = adev->backend;
        adev->backend = &ih->Sequence;
        SequenceBegin(&ih->Sequence, Device, plan, Data->Writes, BC250_IH_MAX_WRITES);
        GpuMemBeginSequence(Device, NULL, 0);

        switch (Data->Op)
        {
        case BC250_IH_OP_PLAN:
        case BC250_IH_OP_INIT:
            // A plan is about hardware this driver instance has not touched; an init needs the GART the ring lives behind.
            // And an init needs the message interrupt: IH_RB_CNTL.RPTR_REARM is what re-raises an interrupt for vectors
            // that arrive while the DPC runs, and amdgpu sets it for MSI only. On a line this driver would lose them.
            if (ih->SetUp || ih->Enabled || (!plan && (!gartEnabled || !Device->InterruptIsMessage))) { status = STATUS_INVALID_DEVICE_STATE; break; }
            result = bc250_ih_setup(adev, Device->InterruptIsMessage != FALSE);
            if (result != 0) { status = STATUS_INSUFFICIENT_RESOURCES; GpuMemRelease(Device, &ih->Sequence, TRUE); break; }
            ih->SetUp = TRUE;
            if (!plan) ih->Enabled = TRUE;          // from its first write on, the init has touched the hardware
            result = plan ? bc250_ih_hw_init(adev) : bc250_ih_hw_prepare(adev);
            GuardLog("ih: init%s: rc %d, %u writes", plan ? " planned" : "", result, ih->Sequence.WriteCount);
            if (plan)
            {
                // No register write was executed and a PLAN's pages are not entered into the GART table (gpumem.c).
                bc250_ih_teardown(adev);
                ih->SetUp = FALSE;
                GpuMemRelease(Device, &ih->Sequence, TRUE);
                break;
            }
            if (result != 0 || !NT_SUCCESS(ih->Sequence.Fault)) { (void)Fini(Device, ih, adev); break; }
            status=IhPublishAndEnable(Device,ih,adev,&result);
            if (!NT_SUCCESS(status)) (void)Fini(Device,ih,adev);
            break;

        case BC250_IH_OP_FINI:
            if (!ih->SetUp && !ih->Enabled) { status = STATUS_INVALID_DEVICE_STATE; break; }
            if (!Fini(Device, ih, adev)) status = STATUS_IO_DEVICE_ERROR;
            break;
        }
        if (NT_SUCCESS(status)) status = ih->Sequence.Fault;
        Data->FaultOffset = ih->Sequence.FaultOffset;
        Data->WriteCount = ih->Sequence.WriteCount;
        (void)GpuMemEndSequence(Device, &vram, &gtt);
        ih->Sequence.Writes = NULL;             // the caller's buffer goes away with this call
        ih->Sequence.MaxWrites = 0;
        adev->backend = previousBackend;
    }

    // IH_STATUS, best effort: reads 0 for all three (its own honest answer, not a fabricated one) while EnableIh is
    // closed, the same convention MmioIhRead already uses for everything else in this escape.
    {
        ULONG ihStatus = 0;
        (void)MmioIhRead(Device, BC250_REG_OSSSYS_IH_STATUS, &ihStatus);
        Data->Idle = (ihStatus & IH_STATUS__IDLE_MASK) ? 1 : 0;
        Data->InputIdle = (ihStatus & IH_STATUS__INPUT_IDLE_MASK) ? 1 : 0;
        Data->BifInterruptLine = (ihStatus & IH_STATUS__BIF_INTERRUPT_LINE_MASK) ? 1 : 0;
    }

    // What Windows assigned and how often the routine ran are known without the gate: they are about Windows, not the GPU.
    Data->InterruptIsMessage = Device->InterruptIsMessage;
    Data->InterruptVector = Device->InterruptVector;
    Data->InterruptCount = (unsigned long)Device->InterruptCount;
    Data->LastMessageNumber = (unsigned long)Device->LastMessageNumber;
    Data->OurInterrupts = ih != NULL ? (unsigned long)ih->OurInterrupts : 0;
    Data->DpcCount = ih != NULL ? (unsigned long)ih->DpcCount : 0;
    Data->Active = ih != NULL && ih->Active != 0;
    if (ih != NULL)
    {
        const BC250_IH_STATS* snap = &ih->Snapshot;
        ULONG i, first;

        // The caller's buffer is not touched at DISPATCH_LEVEL: whether dxgkrnl hands an escape non-paged memory is not
        // documented.
        KeAcquireSpinLock(&ih->StatsLock, &irql);
        ih->Snapshot = ih->Stats;
        KeReleaseSpinLock(&ih->StatsLock, irql);
        Data->EntryCount = snap->EntryCount;
        Data->OverflowCount = snap->OverflowCount;
        Data->Rptr = snap->Rptr;
        if (ih->Active != 0 && ih->DpcAdev->irq.ih.wptr_cpu != NULL) Data->Wptr = *ih->DpcAdev->irq.ih.wptr_cpu;
        Data->KindCount = snap->KindCount;
        RtlCopyMemory(Data->Kinds, snap->Kinds, sizeof(Data->Kinds));
        Data->LastCount = snap->LastCount;
        first = (snap->LastNext + BC250_IH_MAX_LAST - snap->LastCount) % BC250_IH_MAX_LAST;
        for (i = 0; i < snap->LastCount; i++) Data->Last[i] = snap->Last[(first + i) % BC250_IH_MAX_LAST];      // oldest first
        if (Data->FaultOffset == 0 && !NT_SUCCESS(ih->DpcSequence.Fault)) Data->FaultOffset = ih->DpcSequence.FaultOffset;
    }
    GuardLog("ih: op %u -> 0x%08X, result %d, %u writes; %u interrupt routine calls, %u ours, %u DPCs, %u vectors; "
             "status idle %u input_idle %u bif_interrupt_line %u", Data->Op, status, result, Data->WriteCount,
             Data->InterruptCount, Data->OurInterrupts, Data->DpcCount, Data->EntryCount, Data->Idle, Data->InputIdle,
             Data->BifInterruptLine);
    ExReleaseFastMutex(&Device->GartLock);

    Data->Result = result;
    Data->NtStatus = (unsigned long)status;
    Data->Status = (NT_SUCCESS(status) && result == 0) ? BC250_ESCAPE_STATUS_DONE : BC250_ESCAPE_STATUS_REFUSED;
}

// Diagnostic commands and device startup share the same implementation.
// BD-167: the user-reachable IH escape entry exists only in the lab flavour. IhExecute() stays in every build
// because IhInitializeHardware drives it during bring-up; the release removes this user-data entry point (also
// unreachable: display.c compiles out its arm).
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
void IhEscape(_Inout_ BC250_DEVICE* Device, _Inout_ BC250_ESCAPE_IH* Data)
{
    IhExecute(Device,Data);
}
#endif

// PASSIVE_LEVEL. Caller owns nonpaged report storage through this synchronous
// call. Keep detailed partial-progress output for the eventual startup unwind.
NTSTATUS IhInitializeHardware(BC250_DEVICE* Device, BC250_ESCAPE_IH* Report)
{
    NTSTATUS status;
    if (!Report) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Report,sizeof(*Report));
    Report->Magic=BC250_ESCAPE_MAGIC;Report->Command=BC250_ESCAPE_RUN_IH;
    Report->Op=BC250_IH_OP_INIT;
    if (!Device) status=STATUS_INVALID_PARAMETER;
    else if (KeGetCurrentIrql()!=PASSIVE_LEVEL) status=STATUS_INVALID_DEVICE_STATE;
    else if (Device->GpuStopUnconfirmed) status=STATUS_DEVICE_HARDWARE_ERROR;
    else {
        IhExecute(Device,Report);
        status=(NTSTATUS)Report->NtStatus;
        if (NT_SUCCESS(status) && (Report->Status!=BC250_ESCAPE_STATUS_DONE || Report->Result!=0 ||
            !Report->Active)) status=STATUS_IO_DEVICE_ERROR;
    }
    Report->NtStatus=(unsigned long)status;
    Report->Status=NT_SUCCESS(status)?BC250_ESCAPE_STATUS_DONE:BC250_ESCAPE_STATUS_REFUSED;
    return status;
}


// With GartLock held. For gart.c: the ring lives behind the GART, a restore under it is refused.
BOOLEAN IhIsActive(_In_ const BC250_DEVICE* Device)
{
    const BC250_IH* ih = (const BC250_IH*)Device->Ih;

    return ih != NULL && (ih->SetUp || ih->Enabled);
}

// ---- start, stop, remove ---------------------------------------------------------------------------------------------

NTSTATUS IhStart(_Inout_ BC250_DEVICE* Device)
{
    BC250_IH* ih = (BC250_IH*)Device->Ih;

    Device->IhQuiet = TRUE;
    // A previous start's object is kept and reused, never freed here: whether dxgkrnl has the interrupt connected
    // during DxgkDdiStartDevice is not documented, and the interrupt routine reads Device->Ih without a lock. The only
    // free is IhRemove's. With the gate closed the object stays, inactive.
    if (!Bc250DeviceProfileHasCyanSkillfishMmio(Device->Profile) || !Device->MmioIhEnabled ||
        Device->GpuMem == NULL) return STATUS_SUCCESS;
    if (ih == NULL)
    {
        ih = (BC250_IH*)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*ih), BC250_IH_TAG);
        if (ih == NULL) return STATUS_SUCCESS;      // never fails the start
        ih->DpcAdev = (struct amdgpu_device*)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*ih->DpcAdev), BC250_IH_TAG);
        if (ih->DpcAdev == NULL) { ExFreePoolWithTag(ih, BC250_IH_TAG); return STATUS_SUCCESS; }
        KeInitializeSpinLock(&ih->StatsLock);
    }
    InterlockedExchange(&ih->Active, 0);
    InterlockedExchange(&ih->OurInterrupts, 0);
    InterlockedExchange(&ih->DpcCount, 0);
    ih->SetUp = FALSE;
    ih->PowerSuspended = FALSE;
    ih->Enabled = FALSE;
    ih->Sequence.Name = "ih";
    ih->Sequence.Read = MmioIhRead;
    ih->Sequence.Write = MmioIhWrite;
    ih->Sequence.PlanAnswers = IhPlanAnswers;
    ih->Sequence.PassesFault = IhPassesFault;
    ih->DpcSequence.Name = "ih dpc";
    ih->DpcSequence.Read = DpcRead;
    ih->DpcSequence.Write = DpcWrite;
    ih->DpcSequence.Dpc = TRUE;
    Device->Ih = ih;
    GuardLog("ih: ready");
    return STATUS_SUCCESS;
}

// First of the stops (pnp.c): no interrupt of ours after this returns, the ring disabled while the GART is still there.
// The object itself stays until dxgkrnl has disconnected the interrupt, i.e. it is freed at remove only, never under a
// running DPC. Device->IhQuiet tells gpumem.c's stop whether the ring's pages may go back to Windows.
void IhStop(_Inout_ BC250_DEVICE* Device)
{
    BC250_IH* ih;
    struct amdgpu_device* adev = NULL;
    BOOLEAN gartEnabled;

    ExAcquireFastMutex(&Device->GartLock);
    ih = (BC250_IH*)Device->Ih;
    if (ih != NULL)
    {
        if (ih->SetUp || ih->Enabled)
        {
            Device->IhQuiet = FALSE;
            if (NT_SUCCESS(GartDevice(Device, &adev, &gartEnabled)))
            {
                void* previousBackend = adev->backend;

                adev->backend = &ih->Sequence;
                SequenceBegin(&ih->Sequence, Device, FALSE, NULL, 0);
                GpuMemBeginSequence(Device, NULL, 0);
                Device->IhQuiet = Fini(Device, ih, adev);
                adev->backend = previousBackend;
            }
            else {
                (void)IhCloseInterruptAdmission(Device,ih);
                Device->GpuStopUnconfirmed=TRUE;
            }
        }
        else (void)IhCloseInterruptAdmission(Device,ih);
    }
    ExReleaseFastMutex(&Device->GartLock);
}

void IhRemove(_Inout_ BC250_DEVICE* Device)
{
    BC250_IH* ih = (BC250_IH*)InterlockedExchangePointer(&Device->Ih, NULL);

    if (ih == NULL) return;
    if (ih->DpcAdev != NULL) ExFreePoolWithTag(ih->DpcAdev, BC250_IH_TAG);
    ExFreePoolWithTag(ih, BC250_IH_TAG);
}
