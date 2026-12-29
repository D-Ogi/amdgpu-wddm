/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Discovery is passive and generation-guarded. Windows callbacks run without the
// operation mutex: IndicateChildStatus can cause another VidPN transaction.
#include "bc250kmd.h"
#include "connector.h"
#include "dcn_caps.h"
#include "pcon_policy.h"
#include "../shim/bc250_dp_train.h"
#include "regs.generated.h"     // BD-341: HPD0 control, read by the child diagnostics

#define CONNECTOR_TAG 'cC2B'
#define CONNECTOR_DEBOUNCE_100NS (-500000LL) // one 50 ms settling interval
#define CONNECTOR_DISCOVERY_US 250000ul
#define CONNECTOR_DISABLE_REARMS 3u // worker re-arms of one generation after a failed disable
// BD-195: a DP sink can raise HPD before its AUX receiver answers (a monitor that wakes from standby on the plug).
// Linux retrieve_link_cap waits for it: wake_up_aux_channel, then up to 20 DPCD reads 30 ms apart. The worker does the
// same with whole discoveries, the operation mutex released between them, about 2 s in all.
#define CONNECTOR_DISCOVERY_TRIES 20u
#define CONNECTOR_DISCOVERY_RETRY_100NS (-1000000LL) // 100 ms between two discoveries of one generation

static LONG ReadAtomic(volatile LONG* Value)
{
    return InterlockedCompareExchange(Value, 0, 0);
}

// What the HPD worker does after its link disable answered. Operation held.
typedef enum _CONNECTOR_DISABLE_NEXT {
    CONNECTOR_DISABLE_PROCEED,      // the link is off: publish the detached state
    CONNECTOR_DISABLE_REARM,        // failed: the worker runs again for this generation after the debounce
    CONNECTOR_DISABLE_SPENT,        // failed, the re-arms of this generation are used up: the next HPD edge starts again
    CONNECTOR_DISABLE_STOPPED,      // failed while the connector stops or suspends: nothing to re-arm
} CONNECTOR_DISABLE_NEXT;

// BD-195 gave a BUSY disable (the writer refused, or another writer held the plane) a bounded re-arm. Every other
// failure stopped the worker there: no publish, no Indicate, and the snapshot of the old generation stayed
// unreadable (ConnectorSnapshotAcquire), so each commit answered NOT_READY until a physical re-plug. BUSY is not the
// only cause: the DP-audio stop debt (DpAudioQuiesced), a failed stop of the HDMI journal, an I/O or ATOM failure in
// the disable itself. Each failure now gets the same bounded re-arm, at most CONNECTOR_DISABLE_REARMS times for one
// generation; each try runs the whole disable again (DpAudioStop included). A new generation starts a new count. A
// spent count is a named result with its own counter and log line, not a silent stop.
static CONNECTOR_DISABLE_NEXT ConnectorDisableNext(BC250_CONNECTOR* c, ULONG Generation, NTSTATUS Status)
{
    if (NT_SUCCESS(Status)) return CONNECTOR_DISABLE_PROCEED;
    if (c->DisableGeneration != Generation) {
        c->DisableGeneration = Generation;
        c->DisableRearms = 0;
    }
    if (!ReadAtomic(&c->Running)) return CONNECTOR_DISABLE_STOPPED;
    if (c->DisableRearms >= CONNECTOR_DISABLE_REARMS) {
        InterlockedIncrement(&c->DisableSpent);
        return CONNECTOR_DISABLE_SPENT;
    }
    c->DisableRearms++;
    InterlockedExchange(&c->Pending, 1);
    return CONNECTOR_DISABLE_REARM;
}

// A discovery that found no answer yet is tried again: an AUX or DDC timeout, a NACK, a spent stall budget. Not a
// failed pad cleanup (no second protocol after it), a refused register, a stale generation or a sink that answered
// with something this driver does not drive.
static NTSTATUS ConnectorApplyDiscoveredPcon(const BC250_DEVICE* Device, BC250_SINK* Sink, NTSTATUS Status)
{
    const ULONG maxW = Bc250DcnCapsMaxTargetWidth(Device->DcnCaps);
    const ULONG maxH = Bc250DcnCapsMaxTargetHeight(Device->DcnCaps);
    if (!Bc250DcnCapsPcon(Device->DcnCaps)) return Status;
    if (Status == BC250_DISP_STATUS_NOT_SUPPORTED && Sink->Phase == BC250_SINK_PHASE_PARSE &&
        Bc250SinkApplyPconLimit(Sink, BC250_DP_MAX_PIXEL_KHZ, maxW, maxH)) {
        Sink->Phase = BC250_SINK_PHASE_READY;
        Sink->Status = STATUS_SUCCESS;
        return STATUS_SUCCESS;
    }
    if (NT_SUCCESS(Status)) (void)Bc250SinkApplyPconLimit(Sink, BC250_DP_MAX_PIXEL_KHZ, maxW, maxH);
    return Status;
}

static BOOLEAN ConnectorDiscoveryRetryable(long Status, long CleanupStatus)
{
    return !CleanupStatus && (Status == BC250_DISP_STATUS_TIMEOUT || Status == BC250_DISP_STATUS_DEVICE ||
        Status == BC250_DISP_STATUS_BUDGET);
}

static long ConnectorRead(void* Context, unsigned long Offset, unsigned long* Value)
{
    BC250_DEVICE* device = Context;
    *Value = 0;
    if (device == NULL) return STATUS_DEVICE_NOT_READY;
    if (!Bc250DisplayBackendAllowsDcn201(device->DisplayBackend)) return STATUS_NOT_SUPPORTED;
    if (!device->Mmio) return STATUS_DEVICE_NOT_READY;
    if ((Offset & 3ul) != 0ul || Offset >= device->MmioLength || !Bc250DispReadAllowed(Offset)) return STATUS_ACCESS_DENIED;
    *Value = READ_REGISTER_ULONG(device->Mmio + Offset / sizeof(ULONG));
    return STATUS_SUCCESS;
}

static long ConnectorWrite(void* Context, unsigned long Offset, unsigned long Value)
{
    BC250_DEVICE* device = Context;
    // Cleanup remains possible after a generation change. Stop drains the worker
    // before MMIO is removed; discovery's guarded wrapper rejects stale work.
    if (device == NULL) return STATUS_DEVICE_NOT_READY;
    if (!Bc250DisplayBackendAllowsDcn201(device->DisplayBackend)) return STATUS_NOT_SUPPORTED;
    if (!device->Mmio) return STATUS_DEVICE_NOT_READY;
    if (!device->DcnWriteEnabled || (Offset & 3ul) != 0ul || Offset >= device->MmioLength || !Bc250DispWriteAllowed(Offset))
        return STATUS_ACCESS_DENIED;
    WRITE_REGISTER_ULONG(device->Mmio + Offset / sizeof(ULONG), Value);
    return STATUS_SUCCESS;
}

static void ConnectorStall(void* Context, unsigned long Microseconds)
{
    UNREFERENCED_PARAMETER(Context);
    KeStallExecutionProcessor(Microseconds);
}

BOOLEAN ConnectorGenerationCurrent(BC250_DEVICE* Device, ULONG Generation)
{
    BC250_CONNECTOR* c = &Device->Connector;
    return (ReadAtomic(&c->Running) != 0 || ReadAtomic(&c->Restoring) != 0) &&
        (ULONG)ReadAtomic(&c->Generation) == Generation &&
        (ReadAtomic(&Device->RetainedPowerPhase) == BC250_POWER_ACTIVE ||
         (ReadAtomic(&c->Restoring) && ReadAtomic(&Device->RetainedPowerPhase) == BC250_POWER_RESTORING));
}

static int DiscoveryCurrent(void* Context)
{
    BC250_DEVICE* device = Context;
    return ConnectorGenerationCurrent(device, device->Connector.OperationGeneration);
}

void ConnectorOperationAcquire(BC250_DEVICE* Device)
{
    NT_ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    (void)KeWaitForSingleObject(&Device->Connector.Operation, Executive, KernelMode, FALSE, NULL);
}

void ConnectorOperationRelease(BC250_DEVICE* Device)
{
    KeReleaseMutex(&Device->Connector.Operation, FALSE);
}

BC250_CONNECTOR_SNAPSHOT* ConnectorSnapshotAcquire(BC250_DEVICE* Device)
{
    BC250_CONNECTOR_SNAPSHOT* snapshot;
    KIRQL irql;
    KeAcquireSpinLock(&Device->Connector.Lock, &irql);
    snapshot = Device->Connector.Snapshot;
    if (snapshot && (ReadAtomic(&Device->Connector.Suspended) ||
        snapshot->Generation != (ULONG)ReadAtomic(&Device->Connector.Generation)))
        snapshot = NULL;
    if (snapshot) InterlockedIncrement(&snapshot->References);
    KeReleaseSpinLock(&Device->Connector.Lock, irql);
    return snapshot;
}

void ConnectorSnapshotRelease(BC250_CONNECTOR_SNAPSHOT* Snapshot)
{
    if (Snapshot && InterlockedDecrement(&Snapshot->References) == 0)
        ExFreePoolWithTag(Snapshot, CONNECTOR_TAG);
}

BOOLEAN ConnectorIsEnabled(BC250_DEVICE* Device)
{
    return ReadAtomic(&Device->Connector.Enabled) != 0;
}

ULONG ConnectorChildHpd(BC250_DEVICE* Device)
{
    return Bc250ChildHpd(Device->DisplayStart, ConnectorIsEnabled(Device) ? 1 : 0);
}

BOOLEAN ConnectorChildConnected(BC250_DEVICE* Device)
{
    if (Device->DisplayBridgeOps != NULL && Device->DisplayBridgeContext != NULL &&
        Device->DisplayBridgeOps->IsConnected != NULL) {
        return Device->DisplayBridgeOps->IsConnected(Device, Device->DisplayBridgeContext);
    }
    if (ConnectorIsEnabled(Device)) return ConnectorIsConnected(Device);
    return (Device->DisplayStart == BC250_DISPLAY_START_NO_POST) ? FALSE : TRUE;
}

// Only routes that can answer without a link commit need this separate check.
// An unpublished snapshot does not prove that the monitor was disconnected.
NTSTATUS ConnectorMonitorStatus(BC250_DEVICE* Device, ULONG* Generation)
{
    BC250_CONNECTOR_SNAPSHOT* snapshot;
    NTSTATUS status;
    if (!ConnectorIsEnabled(Device))
        return ConnectorChildConnected(Device) ? STATUS_SUCCESS : STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY;
    snapshot = ConnectorSnapshotAcquire(Device);
    if (!snapshot) return STATUS_DEVICE_BUSY;
    status = snapshot->Sink.Kind == BC250_SINK_NONE ? STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY : STATUS_SUCCESS;
    if (Generation) *Generation = snapshot->Generation;
    if (!ConnectorGenerationCurrent(Device, snapshot->Generation)) status = STATUS_DEVICE_BUSY;
    ConnectorSnapshotRelease(snapshot);
    return status;
}

D3DKMDT_VIDEO_OUTPUT_TECHNOLOGY ConnectorChildTechnology(BC250_DEVICE* Device)
{
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (PhoenixKmdIsLiveWddm(Device) && Device->DisplayStart == BC250_DISPLAY_START_INHERITED)
        return D3DKMDT_VOT_DISPLAYPORT_EMBEDDED;
#endif
    return ConnectorIsEnabled(Device) ? D3DKMDT_VOT_DISPLAYPORT_EXTERNAL : D3DKMDT_VOT_OTHER;
}

ULONG ConnectorSnapshotLinkType(BC250_DEVICE* Device)
{
    BC250_CONNECTOR_SNAPSHOT* s;
    ULONG tech = (ULONG)ConnectorChildTechnology(Device);
    if (tech != (ULONG)D3DKMDT_VOT_DISPLAYPORT_EXTERNAL) return tech;
    s = ConnectorSnapshotAcquire(Device);
    if (s) {
        if (s->Sink.Kind == BC250_SINK_HDMI) tech = (ULONG)D3DKMDT_VOT_HDMI;
        else if (s->Sink.Kind == BC250_SINK_DVI) tech = (ULONG)D3DKMDT_VOT_DVI;
        ConnectorSnapshotRelease(s);
    }
    return tech;
}

// BD-341: HPD0 as it is, read only. The sense is DC_HPD_SENSE_DELAYED through the shim's own reader, and the control
// register says whether sensing is enabled at all (DC_HPD_EN). Nothing is armed or acknowledged. A copy of the I/O
// block, so that its counters stay the hotplug owner's.
static NTSTATUS ConnectorHpdProbe(BC250_DEVICE* Device, int* Sense, unsigned long* Control)
{
    BC250_DISP_IO io = Device->Connector.HpdIo;
    BC250_HPD probe;
    long status;
    *Sense = 0;
    *Control = 0;
    if (!Device->Mmio || io.Read == NULL) return STATUS_DEVICE_NOT_READY;
    RtlZeroMemory(&probe, sizeof(probe));
    probe.Io = &io;
    status = Bc250HpdSense(&probe, Sense);
    if (status >= 0) status = Bc250DispRead(&io, BC250_REG_DMU_HPD0_DC_HPD_CONTROL, Control);
    return (NTSTATUS)status;
}

static const char* ChildEventText(ULONG Kind)
{
    switch (Kind) {
    case BC250_CHILD_EVENT_RELATIONS: return "relations";
    case BC250_CHILD_EVENT_STATUS: return "status";
    case BC250_CHILD_EVENT_INDICATE: return "indicate";
    case BC250_CHILD_EVENT_WORKER: return "worker";
    default: return "?";
    }
}

static void ChildEventLog(const char* Label, ULONG Index, const BC250_CONNECTOR_CHILD_EVENT* E)
{
    GuardLog("connector: child %s %lu %s enabled %u connected %u suspended %u",
        Label, Index, ChildEventText(E->Kind), (UINT)E->Enabled, (UINT)E->Connected, (UINT)E->Suspended);
    GuardLog("connector: child %s %lu %lu ms gen %lu published %lu sense %ld status %08lX",
        Label, Index, E->Ms, E->Generation, E->Published, E->Sense, (ULONG)E->Status);
}

// BD-341: the child events of one start begin here. StartDevice calls this at its top, before any step that can
// fail, so that dxgkrnl cannot ask for the child relations of this start while the ring still holds the events and
// the epoch of the previous start. PASSIVE_LEVEL, no lock: no child DDI of this start can run yet.
void ConnectorChildBegin(BC250_DEVICE* Device)
{
    BC250_CONNECTOR* c = &Device->Connector;
    c->ChildEpoch = KeQueryInterruptTime();
    RtlZeroMemory(c->ChildEvents, sizeof(c->ChildEvents));
    RtlZeroMemory(&c->ChildLast, sizeof(c->ChildLast));
    InterlockedExchange(&c->ChildEventCount, 0);
    InterlockedExchange(&c->ChildStatusCalls, 0);
    InterlockedExchange(&c->ChildStatusDisconnected, 0);
}

void ConnectorChildRecord(BC250_DEVICE* Device, ULONG Kind, BOOLEAN Connected, LONG Sense, NTSTATUS Status)
{
    BC250_CONNECTOR* c = &Device->Connector;
    BC250_CONNECTOR_SNAPSHOT* s;
    BC250_CONNECTOR_CHILD_EVENT e;
    LONG slot;
    RtlZeroMemory(&e, sizeof(e));
    e.Ms = (ULONG)((KeQueryInterruptTime() - c->ChildEpoch) / 10000ull);
    e.Kind = (UCHAR)Kind;
    e.Enabled = ConnectorIsEnabled(Device) ? 1 : 0;
    e.Connected = Connected ? 1 : 0;
    e.Suspended = ReadAtomic(&c->Suspended) ? 1 : 0;
    e.Generation = (ULONG)ReadAtomic(&c->Generation);
    s = ConnectorSnapshotAcquire(Device);
    e.Published = s ? s->Generation : 0;
    ConnectorSnapshotRelease(s);
    e.Sense = Sense;
    e.Status = Status;
    if (Kind == BC250_CHILD_EVENT_STATUS) {
        InterlockedIncrement(&c->ChildStatusCalls);
        if (!Connected) InterlockedIncrement(&c->ChildStatusDisconnected);
    }
    // Torn reads of ChildLast by a summary on another processor cost one diagnostic line, never a decision.
    c->ChildLast = e;
    slot = InterlockedIncrement(&c->ChildEventCount) - 1;
    if ((ULONG)slot >= BC250_CONNECTOR_CHILD_EVENTS) return;      // no sign: the count wraps, and slot is an index
    c->ChildEvents[slot] = e;
    ChildEventLog("event", (ULONG)slot, &e);
}

void ConnectorLogChildSummaryHeader(BC250_DEVICE* Device)
{
    BC250_CONNECTOR* c = &Device->Connector;
    LONG count = ReadAtomic(&c->ChildEventCount);
    unsigned long control = 0;
    int sense = 0;
    NTSTATUS probe = STATUS_DEVICE_NOT_READY;
    // A live read only while the display block is powered: a retained D3 is not the time to touch DCN.
    if (InterlockedCompareExchange(&Device->RetainedPowerPhase, 0, 0) == BC250_POWER_ACTIVE)
        probe = ConnectorHpdProbe(Device, &sense, &control);
    GuardLog("connector: child summary display-start %s enabled %u events %ld firmware pipes held %ld",
        Bc250DisplayStartText(Device->DisplayStart), (UINT)ConnectorIsEnabled(Device), count,
        ReadAtomic(&Device->FirmwarePipesHeld));
    GuardLog("connector: child summary status %ld disconnected %ld indicate %ld failed %ld",
        ReadAtomic(&c->ChildStatusCalls), ReadAtomic(&c->ChildStatusDisconnected), ReadAtomic(&c->Notifications),
        ReadAtomic(&c->NotifyFailures));
    GuardLog("connector: child summary hpd sense %d control %08lX status %08lX armed %d irq %ld work %ld refused %ld",
        sense, control, (ULONG)probe, c->Hpd.Armed, ReadAtomic(&c->Interrupts), ReadAtomic(&c->Workers),
        ReadAtomic(&c->Refusals));
}

void ConnectorLogChildEvents(BC250_DEVICE* Device)
{
    BC250_CONNECTOR* c = &Device->Connector;
    BC250_CONNECTOR_CHILD_EVENT last = c->ChildLast;
    LONG count = ReadAtomic(&c->ChildEventCount);
    LONG kept = count < (LONG)BC250_CONNECTOR_CHILD_EVENTS ? count : (LONG)BC250_CONNECTOR_CHILD_EVENTS;
    LONG i;
    for (i = 0; i < kept; i++) ChildEventLog("kept", (ULONG)i, &c->ChildEvents[i]);
    if (count > kept) ChildEventLog("last", (ULONG)(count - 1), &last);
}

void ConnectorLogChildSummary(BC250_DEVICE* Device)
{
    ConnectorLogChildSummaryHeader(Device);
    ConnectorLogChildEvents(Device);
}

BOOLEAN ConnectorIsConnected(BC250_DEVICE* Device)
{
    BC250_CONNECTOR_SNAPSHOT* s = ConnectorSnapshotAcquire(Device);
    BOOLEAN connected = s && s->Sink.Kind != BC250_SINK_NONE;
    ConnectorSnapshotRelease(s);
    return connected;
}

NTSTATUS ConnectorPollHpd(BC250_DEVICE* Device)
{
    BC250_CONNECTOR* c = &Device->Connector;
    unsigned long control = 0;
    int sense = 0;
    NTSTATUS status;
    BOOLEAN connected;
    KIRQL irql;
    if (!ConnectorIsEnabled(Device) || ReadAtomic(&c->Suspended)) return STATUS_SUCCESS;
    status = ConnectorHpdProbe(Device, &sense, &control);
    if (!NT_SUCCESS(status)) return STATUS_SUCCESS;
    connected = ConnectorIsConnected(Device);
    if ((sense != 0) == connected) return STATUS_SUCCESS;
    KeAcquireSpinLock(&c->Lock, &irql);
    if (c->Running && c->Enabled && !c->Suspended && c->WorkItem &&
        !ReadAtomic(&Device->RetainedPowerPhase) && Device->Dxgk.DxgkCbQueueDpc) {
        InterlockedIncrement(&c->Generation);
        InterlockedExchange(&c->Pending, 1);
        (void)Device->Dxgk.DxgkCbQueueDpc(Device->Dxgk.DeviceHandle);
    }
    KeReleaseSpinLock(&c->Lock, irql);
    return STATUS_SUCCESS;
}

static BC250_CONNECTOR_SNAPSHOT* AllocateSnapshot(ULONG Generation)
{
    BC250_CONNECTOR_SNAPSHOT* s = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*s), CONNECTOR_TAG);
    if (s) {
        s->References = 1;
        s->Generation = Generation;
    }
    return s;
}

static void ConnectorCecAttachLocked(BC250_DEVICE* Device, const BC250_SINK* Sink, ULONG Generation)
{
    BC250_CONNECTOR* c = &Device->Connector;
    KIRQL irql;
    KeAcquireSpinLock(&c->CecLock, &irql);
    Bc250DpCecStateAttach(&c->Cec, Generation,
        (Sink != NULL && Sink->Kind == BC250_SINK_DP) ? 1 : 0,
        (Sink != NULL && Sink->CecCapsRead) ? 1 : 0,
        (Sink != NULL) ? Sink->CecCaps : 0u,
        (Sink != NULL && Sink->Info.HasCecPhysAddr) ? 1 : 0,
        (Sink != NULL && Sink->Info.HasCecPhysAddr) ? Sink->Info.CecPhysAddr : (uint16_t)BC250_DP_CEC_PHYS_INVALID);
    KeReleaseSpinLock(&c->CecLock, irql);
}

static BOOLEAN Publish(BC250_DEVICE* Device, BC250_CONNECTOR_SNAPSHOT* New)
{
    BC250_CONNECTOR* c = &Device->Connector;
    BC250_CONNECTOR_SNAPSHOT* old;
    KIRQL irql;
    KeAcquireSpinLock(&c->Lock, &irql);
    if (!ConnectorGenerationCurrent(Device, New->Generation)) {
        KeReleaseSpinLock(&c->Lock, irql);
        InterlockedIncrement(&c->Stale);
        return FALSE;
    }
    old = c->Snapshot;
    c->Snapshot = New;
    InterlockedIncrement(&c->Publications);
    KeReleaseSpinLock(&c->Lock, irql);
    ConnectorSnapshotRelease(old);
    return TRUE;
}

static void Indicate(BC250_DEVICE* Device, BOOLEAN Connected, ULONG Generation)
{
    DXGK_CHILD_STATUS child = {0};
    NTSTATUS status;
    const ULONG uid = Bc250DisplayChildUid(Device->DisplayBackend, Device->DcnCaps);
    if (!uid || !ConnectorGenerationCurrent(Device, Generation)) return;
    if (ConnectionChangeModelActive(Device)) {
        ULONG tech = Connected ? ConnectorSnapshotLinkType(Device) : (ULONG)D3DKMDT_VOT_DISPLAYPORT_EXTERNAL;
        status = ConnectionChangeReportMonitor(Device, uid, Connected, tech);
        InterlockedIncrement(&Device->Connector.Notifications);
        if (!NT_SUCCESS(status)) InterlockedIncrement(&Device->Connector.NotifyFailures);
        GuardLog("connector: indicate-change generation %lu connected %u tech %lu status %08lX",
            Generation, Connected, tech, (ULONG)status);
        ConnectorChildRecord(Device, BC250_CHILD_EVENT_INDICATE, Connected, -1, status);
        StartHealthOutput(Device, Device->DisplayStart, Connected);
        return;
    }
    child.Type = StatusConnection;
    child.ChildUid = uid;
    child.HotPlug.Connected = Connected;
    status = Device->Dxgk.DxgkCbIndicateChildStatus(Device->Dxgk.DeviceHandle, &child);
    InterlockedIncrement(&Device->Connector.Notifications);
    if (!NT_SUCCESS(status)) InterlockedIncrement(&Device->Connector.NotifyFailures);
    GuardLog("connector: indicate generation %lu connected %u status %08lX",
        Generation, Connected, (ULONG)status);
    ConnectorChildRecord(Device, BC250_CHILD_EVENT_INDICATE, Connected, -1, status);
    // BD-343: the output state of the start-health witness follows what the connector reports, also when Windows
    // refused the indication: a connected sink then keeps the display rule, which is the strict one.
    StartHealthOutput(Device, Device->DisplayStart, Connected);
}

static void ConnectorWorker(PDEVICE_OBJECT Object, PVOID Context);

void ConnectorResetHdrMetaCache(BC250_DEVICE* Device)
{
    BC250_CONNECTOR* c;
    LONG seq;
    KIRQL oldIrql;
    if (!Device) return;
    c = &Device->Connector;
    // Raise to DISPATCH_LEVEL around the brief seqlock hold so preemption cannot extend the odd-sequence window
    // for DIRQL ConnectorQueueHdrMeta writers, and clear HdrMetaPending inside the critical section.
    KeRaiseIrql(DISPATCH_LEVEL, &oldIrql);
    for (;;) {
        seq = InterlockedCompareExchange(&c->HdrMetaSeq, 0, 0);
        if ((seq & 1) != 0) continue;
        if (InterlockedCompareExchange(&c->HdrMetaSeq, (LONG)((ULONG)seq + 1u), seq) == seq) break;
    }
    c->HdrMetaPrimed = FALSE;
    c->HdrMetaHasData = FALSE;
    RtlZeroMemory(&c->HdrMetaQueued, sizeof(c->HdrMetaQueued));
    InterlockedExchange(&c->HdrMetaPending, 0);
    KeMemoryBarrier();
    InterlockedExchange(&c->HdrMetaSeq, (LONG)((ULONG)seq + 2u));
    KeLowerIrql(oldIrql);
}

void ConnectorResetVrrStateCache(BC250_DEVICE* Device)
{
    BC250_CONNECTOR* c;
    LONG seq;
    KIRQL oldIrql;
    if (!Device) return;
    c = &Device->Connector;
    KeRaiseIrql(DISPATCH_LEVEL, &oldIrql);
    for (;;) {
        seq = InterlockedCompareExchange(&c->VrrStateSeq, 0, 0);
        if ((seq & 1) != 0) continue;
        if (InterlockedCompareExchange(&c->VrrStateSeq, (LONG)((ULONG)seq + 1u), seq) == seq) break;
    }
    c->VrrStatePrimed = FALSE;
    c->VrrStateQueued = BC250_VRR_STATE_INACTIVE;
    c->VrrFixedHzQueued = 0u;
    InterlockedExchange(&c->VrrStatePending, 0);
    KeMemoryBarrier();
    InterlockedExchange(&c->VrrStateSeq, (LONG)((ULONG)seq + 2u));
    KeLowerIrql(oldIrql);
}

void ConnectorPrimeVrrStateCache(BC250_DEVICE* Device, ULONG State, ULONG FixedHz)
{
    BC250_CONNECTOR* c;
    LONG seq;
    KIRQL oldIrql;
    if (!Device) return;
    c = &Device->Connector;
    KeRaiseIrql(DISPATCH_LEVEL, &oldIrql);
    for (;;) {
        seq = InterlockedCompareExchange(&c->VrrStateSeq, 0, 0);
        if ((seq & 1) != 0) continue;
        if (InterlockedCompareExchange(&c->VrrStateSeq, (LONG)((ULONG)seq + 1u), seq) == seq) break;
    }
    c->VrrStatePrimed = TRUE;
    c->VrrStateQueued = State;
    c->VrrFixedHzQueued = FixedHz;
    InterlockedExchange(&c->VrrStatePending, 0);
    KeMemoryBarrier();
    InterlockedExchange(&c->VrrStateSeq, (LONG)((ULONG)seq + 2u));
    KeLowerIrql(oldIrql);
}

void ConnectorQueueVrrState(BC250_DEVICE* Device, ULONG State, ULONG FixedHz)
{
    BC250_CONNECTOR* c = &Device->Connector;
    LONG seq;
    BOOLEAN unchanged;
    if (!ReadAtomic(&c->Running) || !ReadAtomic(&c->Enabled) || ReadAtomic(&c->Suspended) ||
        Device->Dxgk.DxgkCbQueueDpc == NULL)
        return;
    // Lock-free seqlock: safe at DIRQL inside WddmFlipTransaction / MPO3 flips.
    // Deduplicates identical consecutive VRR states so steady-state flips do not queue DPC/worker/MMIO writes.
    seq = InterlockedCompareExchange(&c->VrrStateSeq, 0, 0);
    if ((seq & 1) != 0) return;
    if (InterlockedCompareExchange(&c->VrrStateSeq, (LONG)((ULONG)seq + 1u), seq) != seq) return;
    unchanged = c->VrrStatePrimed && c->VrrStateQueued == State && c->VrrFixedHzQueued == FixedHz;
    if (!unchanged) {
        c->VrrStatePrimed = TRUE;
        c->VrrStateQueued = State;
        c->VrrFixedHzQueued = FixedHz;
    }
    KeMemoryBarrier();
    InterlockedExchange(&c->VrrStateSeq, (LONG)((ULONG)seq + 2u));
    if (unchanged) return;
    InterlockedExchange(&c->VrrStatePending, 1);
    (void)Device->Dxgk.DxgkCbQueueDpc(Device->Dxgk.DeviceHandle);
}

void ConnectorQueueHdrMeta(BC250_DEVICE* Device, BOOLEAN HasData, const BC250_HDR10_METADATA* Meta)
{
    BC250_CONNECTOR* c = &Device->Connector;
    const BOOLEAN wantHasData = (HasData && Meta != NULL) ? TRUE : FALSE;
    LONG seq;
    BOOLEAN unchanged;
    if (!ReadAtomic(&c->Running) || !ReadAtomic(&c->Enabled) || ReadAtomic(&c->Suspended) ||
        Device->Dxgk.DxgkCbQueueDpc == NULL)
        return;
    // Lock-free seqlock: safe at DIRQL inside SetVidPnSourceAddressWithMultiPlaneOverlay3.
    // Deduplicates identical consecutive metadata so steady-state flips do not queue DPC/worker/MMIO writes.
    seq = InterlockedCompareExchange(&c->HdrMetaSeq, 0, 0);
    if ((seq & 1) != 0) return;
    if (InterlockedCompareExchange(&c->HdrMetaSeq, (LONG)((ULONG)seq + 1u), seq) != seq) return;
    unchanged = c->HdrMetaPrimed && c->HdrMetaHasData == wantHasData &&
        (!wantHasData || RtlEqualMemory(&c->HdrMetaQueued, Meta, sizeof(c->HdrMetaQueued)));
    if (!unchanged) {
        c->HdrMetaPrimed = TRUE;
        c->HdrMetaHasData = wantHasData;
        if (wantHasData) c->HdrMetaQueued = *Meta;
        else RtlZeroMemory(&c->HdrMetaQueued, sizeof(c->HdrMetaQueued));
    }
    KeMemoryBarrier();
    InterlockedExchange(&c->HdrMetaSeq, (LONG)((ULONG)seq + 2u));
    if (unchanged) return;
    InterlockedExchange(&c->HdrMetaPending, 1);
    (void)Device->Dxgk.DxgkCbQueueDpc(Device->Dxgk.DeviceHandle);
}

void ConnectorDpc(BC250_DEVICE* Device)
{
    BC250_CONNECTOR* c = &Device->Connector;
    KIRQL irql;
    KeAcquireSpinLock(&c->Lock, &irql);
    if (c->Running && c->Enabled && !c->Suspended && !c->Queued && c->WorkItem &&
        (ReadAtomic(&c->Pending) || ReadAtomic(&c->RxPending) ||
         ReadAtomic(&c->HdrMetaPending) || ReadAtomic(&c->VrrStatePending))) {
        c->Queued = 1;
        KeClearEvent(&c->Idle);
        IoQueueWorkItem(c->WorkItem, ConnectorWorker, DelayedWorkQueue, Device);
    }
    KeReleaseSpinLock(&c->Lock, irql);
}

static void DebounceDpc(PKDPC Dpc, PVOID Context, PVOID Arg1, PVOID Arg2)
{
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Arg1);
    UNREFERENCED_PARAMETER(Arg2);
    ConnectorDpc(Context);
}

#ifdef AMDGPU_WDDM_LAB_FLAVOUR
NTSTATUS ConnectorReplug(BC250_DEVICE* Device, ULONG* Generation, BOOLEAN* DpcQueued)
{
    BC250_CONNECTOR* c;
    KIRQL irql;
    NTSTATUS status = STATUS_DEVICE_NOT_READY;
    if (Generation == NULL || DpcQueued == NULL) return STATUS_INVALID_PARAMETER;
    *Generation = 0;
    *DpcQueued = FALSE;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    if (Device == NULL || !Bc250DisplayBackendAllowsDcn201(Device->DisplayBackend)) return STATUS_NOT_SUPPORTED;
    c = &Device->Connector;
    // Same admission lock as ConnectorDrain. Queue before releasing it, so stop
    // cannot finish its DPC drain and then receive this request. No MMIO or
    // operation mutex here: the existing PASSIVE worker owns disable/discovery.
    KeAcquireSpinLock(&c->Lock, &irql);
    if (Device->FullWddm && c->Running && c->Enabled && !c->Suspended && c->WorkItem &&
        !ReadAtomic(&Device->RetainedPowerPhase) && Device->Dxgk.DxgkCbQueueDpc) {
        *Generation = (ULONG)InterlockedIncrement(&c->Generation);
        InterlockedExchange(&c->Pending, 1);
        *DpcQueued = Device->Dxgk.DxgkCbQueueDpc(Device->Dxgk.DeviceHandle);
        // FALSE also means that the adapter already has a queued DPC. Pending
        // remains set for that DPC (or the running worker's debounce rearm).
        status = STATUS_SUCCESS;
    }
    KeReleaseSpinLock(&c->Lock, irql);
    return status;
}
#endif

BOOLEAN ConnectorInterrupt(BC250_DEVICE* Device)
{
    BC250_CONNECTOR* c;
    int sense, rx, handled;
    if (Device == NULL || !Bc250DisplayBackendAllowsDcn201(Device->DisplayBackend)) return FALSE;
    c = &Device->Connector;
    if (!ReadAtomic(&c->Running) || !ReadAtomic(&c->Enabled) || ReadAtomic(&c->Suspended)) return FALSE;
    handled = Bc250HpdInterrupt(&c->Hpd, &sense, &rx);
    if (handled <= 0) {
        if (handled < 0) InterlockedIncrement(&c->Refusals);
        return FALSE;
    }
    InterlockedIncrement(&c->Interrupts);
    if (c->Hpd.Events & 1u) {
        InterlockedIncrement(&c->Generation);
        InterlockedExchange(&c->Pending, 1);
    }
    if (rx) {
        InterlockedIncrement(&c->RxInterrupts);
        InterlockedExchange(&c->RxPending, 1);
    }
    (void)Device->Dxgk.DxgkCbQueueDpc(Device->Dxgk.DeviceHandle);
    return TRUE;
}

typedef struct _CONNECTOR_SYNC {
    BC250_DEVICE* Device;
    BOOLEAN Arm, Invoked;
    NTSTATUS Status;
} CONNECTOR_SYNC;

static BOOLEAN HpdSynchronized(PVOID Context)
{
    CONNECTOR_SYNC* sync = Context;
    BC250_CONNECTOR* c = &sync->Device->Connector;
    sync->Invoked = TRUE;
    sync->Status = sync->Arm ? Bc250HpdArm(&c->Hpd, &c->HpdIo) : Bc250HpdDisarm(&c->Hpd);
    if (sync->Arm && NT_SUCCESS(sync->Status)) InterlockedExchange(&c->Enabled, 1);
    return TRUE;
}

static NTSTATUS SynchronizeHpd(BC250_DEVICE* Device, BOOLEAN Arm)
{
    CONNECTOR_SYNC sync = {0};
    BOOLEAN returned = FALSE;
    NTSTATUS status;
    sync.Device = Device;
    sync.Arm = Arm;
    status = Device->Dxgk.DxgkCbSynchronizeExecution(Device->Dxgk.DeviceHandle,
        HpdSynchronized, &sync, 0, &returned);
    if (!NT_SUCCESS(status)) return status;
    if (!returned || !sync.Invoked) return STATUS_DEVICE_NOT_READY;
    return sync.Status;
}

// BD-195: with KeepLog set, the worker's steps reach the disk before they run (GuardKeepActive), so a step that
// stops the whole machine is named by the last line of the keep file after the power cycle.
static void WorkerKeep(const char* Step, ULONG Generation, int Sense)
{
    if (!GuardKeepActive()) return;
    GuardLog("connector: keep %s generation %lu sense %d", Step, Generation, Sense);
    GuardLogKeep();
}

static void ConnectorWorker(PDEVICE_OBJECT Object, PVOID Context)
{
    BC250_DEVICE* device = Context;
    BC250_CONNECTOR* c = &device->Connector;
    BC250_CONNECTOR_SNAPSHOT* next = NULL;
    BC250_CONNECTOR_SNAPSHOT* old = NULL;
    BC250_SINK_GUARD guard = {device, DiscoveryCurrent};
    LONG changed = InterlockedExchange(&c->Pending, 0);
    LONG rx = InterlockedExchange(&c->RxPending, 0);
    ULONG generation = (ULONG)ReadAtomic(&c->Generation);
    LARGE_INTEGER delay;
    KIRQL irql;
    NTSTATUS status = STATUS_SUCCESS;
    BOOLEAN notify = FALSE, connected = FALSE;
    int sense = 0;
    UNREFERENCED_PARAMETER(Object);
    // Only consume HdrMetaPending / VrrStatePending when no HPD or short-pulse event preempts them;
    // otherwise leave them armed so done: re-schedules the worker after ConnectorLinkCheck.
    if (!changed && !rx && (ReadAtomic(&c->HdrMetaPending) || ReadAtomic(&c->VrrStatePending))) {
        if (InterlockedExchange(&c->HdrMetaPending, 0)) {
            BC250_HDR10_METADATA meta;
            BOOLEAN hasData = FALSE, copied = FALSE;
            ULONG tries;
            RtlZeroMemory(&meta, sizeof(meta));
            for (tries = 0u; tries < 4u; ++tries) {
                LONG s1 = InterlockedCompareExchange(&c->HdrMetaSeq, 0, 0);
                LONG s2;
                if ((s1 & 1) != 0) continue;
                KeMemoryBarrier();
                hasData = c->HdrMetaHasData;
                meta = c->HdrMetaQueued;
                KeMemoryBarrier();
                s2 = InterlockedCompareExchange(&c->HdrMetaSeq, 0, 0);
                if (s1 == s2) { copied = TRUE; break; }
            }
            if (copied) {
                ConnectorOperationAcquire(device);
                if (ConnectorGenerationCurrent(device, generation))
                    (void)ConnectorLinkUpdateHdrMeta(device, generation, hasData, hasData ? &meta : NULL);
                ConnectorOperationRelease(device);
            } else if (ReadAtomic(&c->Running)) {
                InterlockedExchange(&c->HdrMetaPending, 1);
            }
        }
        if (InterlockedExchange(&c->VrrStatePending, 0)) {
            ULONG vrrState = BC250_VRR_STATE_INACTIVE, fixedHz = 0u, tries;
            BOOLEAN copied = FALSE;
            for (tries = 0u; tries < 4u; ++tries) {
                LONG s1 = InterlockedCompareExchange(&c->VrrStateSeq, 0, 0);
                LONG s2;
                if ((s1 & 1) != 0) continue;
                KeMemoryBarrier();
                vrrState = c->VrrStateQueued;
                fixedHz = c->VrrFixedHzQueued;
                KeMemoryBarrier();
                s2 = InterlockedCompareExchange(&c->VrrStateSeq, 0, 0);
                if (s1 == s2) { copied = TRUE; break; }
            }
            if (copied) {
                ConnectorOperationAcquire(device);
                if (ConnectorGenerationCurrent(device, generation))
                    (void)ConnectorLinkUpdateVrrState(device, generation, vrrState, fixedHz);
                ConnectorOperationRelease(device);
            } else if (ReadAtomic(&c->Running)) {
                InterlockedExchange(&c->VrrStatePending, 1);
            }
        }
        KeAcquireSpinLock(&c->Lock, &irql);
        c->Queued = 0;
        if (c->Running && (ReadAtomic(&c->Pending) || ReadAtomic(&c->RxPending) ||
                           ReadAtomic(&c->HdrMetaPending) || ReadAtomic(&c->VrrStatePending))) {
            delay.QuadPart = CONNECTOR_DEBOUNCE_100NS;
            KeSetTimer(&c->Debounce, delay, &c->DebounceDpc);
            InterlockedIncrement(&c->Rearms);
        }
        KeSetEvent(&c->Idle, IO_NO_INCREMENT, FALSE);
        KeReleaseSpinLock(&c->Lock, irql);
        return;
    }
    InterlockedIncrement(&c->Workers);
    if (changed) {
        delay.QuadPart = CONNECTOR_DEBOUNCE_100NS;
        (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }
    ConnectorOperationAcquire(device);
    if (!ConnectorGenerationCurrent(device, generation)) goto stale;
    c->OperationGeneration = generation;
    old = ConnectorSnapshotAcquire(device);
    if (!changed && rx) {
        if (!old || old->Sink.Kind != BC250_SINK_DP) {
            GuardLog("connector: RX generation %lu without DP snapshot; no unplug", generation);
            goto done;
        }
        status = ConnectorLinkCheck(device, &old->Sink, generation);
        GuardLog("connector: RX generation %lu status %08lX", generation, (ULONG)status);
        if (status != STATUS_RETRY) goto done;
        generation = (ULONG)InterlockedIncrement(&c->Generation);
        c->OperationGeneration = generation;
    }
    status = Bc250HpdSense(&c->Hpd, &sense);
    if (!NT_SUCCESS(status)) goto done;
    next = AllocateSnapshot(generation);
    if (!next) { status = STATUS_INSUFFICIENT_RESOURCES; goto done; }
    WorkerKeep("disable", generation, sense);
    status = ConnectorLinkDisable(device, generation);
    GuardLog("connector: disable generation %lu status %08lX", generation, (ULONG)status);
    switch (ConnectorDisableNext(c, generation, status)) {
    case CONNECTOR_DISABLE_PROCEED:
        break;
    case CONNECTOR_DISABLE_REARM:
        GuardLog("connector: disable failed generation %lu status %08lX re-arm %lu of %lu",
            generation, (ULONG)status, c->DisableRearms, (ULONG)CONNECTOR_DISABLE_REARMS);
        goto done;
    case CONNECTOR_DISABLE_SPENT:
        GuardLog("connector: disable failed generation %lu status %08lX after %lu re-arms; no snapshot until the next "
            "HPD edge (spent %ld)", generation, (ULONG)status, (ULONG)CONNECTOR_DISABLE_REARMS,
            ReadAtomic(&c->DisableSpent));
        goto done;
    case CONNECTOR_DISABLE_STOPPED:
    default:
        goto done;
    }
    if (!ConnectorGenerationCurrent(device, generation)) goto stale;
    // Publish the detached state before probing another sink. A failed discovery
    // must not leave the old EDID advertised after its stream was disabled.
    if (!Publish(device, next)) goto stale;
    next = NULL;
    ConnectorOperationRelease(device);
    Indicate(device, FALSE, generation);
    ConnectorOperationAcquire(device);
    if (!ConnectorGenerationCurrent(device, generation)) goto stale;
    if (!sense) goto done;
    next = AllocateSnapshot(generation);
    if (!next) { status = STATUS_INSUFFICIENT_RESOURCES; goto done; }
    if (sense) {
        ULONG tries = 0;
        for (;;) {
            c->DiscoveryIo.StalledUs = 0;
            InterlockedIncrement(&c->Discoveries);
            WorkerKeep("discovery", generation, sense);
            status = Bc250SinkDiscover(&c->DiscoveryIo, &guard, BC250_DP_MAX_PIXEL_KHZ, 300000ul,
                Bc250DcnCapsMaxTargetWidth(device->DcnCaps), Bc250DcnCapsMaxTargetHeight(device->DcnCaps),
                &next->Sink);
            tries++;
            GuardLog("connector: discovery generation %lu kind %u phase %u edid %lu targets %lu status %08lX cleanup %08lX",
                generation, next->Sink.Kind, next->Sink.Phase, next->Sink.EdidLength,
                next->Sink.TargetCount, (ULONG)status, (ULONG)next->Sink.CleanupStatus);
            GuardLog("connector: discovery generation %lu try %lu aux %08lX ddc %08lX", generation, tries,
                (ULONG)next->Sink.AuxStatus, (ULONG)next->Sink.DdcStatus);
            if (NT_SUCCESS(status) || tries >= CONNECTOR_DISCOVERY_TRIES ||
                !ConnectorDiscoveryRetryable(status, next->Sink.CleanupStatus)) break;
            // Wait without the mutex, so a VidPN commit or a power transition is not held up, then start again
            // only for the same generation with HPD still high.
            InterlockedIncrement(&c->DiscoveryRetries);
            ConnectorOperationRelease(device);
            delay.QuadPart = CONNECTOR_DISCOVERY_RETRY_100NS;
            (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
            ConnectorOperationAcquire(device);
            if (!ConnectorGenerationCurrent(device, generation)) goto stale;
            status = Bc250HpdSense(&c->Hpd, &sense);
            if (!NT_SUCCESS(status)) goto done;
            if (!sense) {
                GuardLog("connector: discovery generation %lu HPD low after try %lu", generation, tries);
                goto done;
            }
        }
        status = ConnectorApplyDiscoveredPcon(device, &next->Sink, status);
        if (!NT_SUCCESS(status)) goto done;
        WorkerKeep("prepare", generation, sense);
        status = ConnectorLinkPrepare(device, &next->Sink, generation);
        if (!NT_SUCCESS(status)) goto done;
        WorkerKeep("indicate", generation, sense);
    }
    connected = next->Sink.Kind != BC250_SINK_NONE;
    if (!Publish(device, next)) goto stale;
    ConnectorCecAttachLocked(device, &next->Sink, generation);
    next = NULL;
    notify = TRUE;
    goto done;
stale:
    status = STATUS_RETRY;
    InterlockedIncrement(&c->Stale);
    if (ReadAtomic(&c->Running)) InterlockedExchange(&c->Pending, 1);
done:
    c->LastStatus = status;
    if (!NT_SUCCESS(status)) {
        InterlockedIncrement(&c->Refusals);
        GuardLog("connector: refused generation %lu status %08lX", generation, (ULONG)status);
    }
    ConnectorSnapshotRelease(next);
    ConnectorSnapshotRelease(old);
    ConnectorOperationRelease(device);
    // BD-341: every worker end, also the ones that tell Windows nothing. A run that disabled the link and published
    // no sink after a failed discovery leaves Windows with "disconnected", and this event is where that shows.
    ConnectorChildRecord(device, BC250_CHILD_EVENT_WORKER, connected, (LONG)sense, status);
    if (notify) Indicate(device, connected, generation);
    // Finish under the queue lock. Stop takes this lock after waiting on Idle,
    // ensuring no worker touches the embedded state after its final release.
    KeAcquireSpinLock(&c->Lock, &irql);
    c->Queued = 0;
    if (c->Running && (ReadAtomic(&c->Pending) || ReadAtomic(&c->RxPending) ||
                       ReadAtomic(&c->HdrMetaPending) || ReadAtomic(&c->VrrStatePending))) {
        delay.QuadPart = CONNECTOR_DEBOUNCE_100NS;
        KeSetTimer(&c->Debounce, delay, &c->DebounceDpc);
        InterlockedIncrement(&c->Rearms);
    }
    KeSetEvent(&c->Idle, IO_NO_INCREMENT, FALSE);
    KeReleaseSpinLock(&c->Lock, irql);
}

void ConnectorInitialize(BC250_DEVICE* Device)
{
    BC250_CONNECTOR* c = &Device->Connector;
    RtlZeroMemory(c, sizeof(*c));
    KeInitializeMutex(&c->Operation, 0);
    KeInitializeSpinLock(&c->Lock);
    KeInitializeSpinLock(&c->CecLock);
    Bc250DpCecStateInit(&c->Cec);
    KeInitializeEvent(&c->Idle, NotificationEvent, TRUE);
    KeInitializeTimer(&c->Debounce);
    KeInitializeDpc(&c->DebounceDpc, DebounceDpc, Device);
    c->HpdIo.Context = Device;
    c->HpdIo.Read = ConnectorRead;
    c->HpdIo.Write = ConnectorWrite;
    c->HpdIo.Stall = ConnectorStall;
    c->DiscoveryIo = c->HpdIo;
    c->DiscoveryIo.AuxPath = &Device->Modeset.Aux0;
    c->DiscoveryIo.BudgetUs = CONNECTOR_DISCOVERY_US;
}

// Static VidPN has its own source/target contract and preserves the GOP scaler.
// Do not feed that tuple to Plan(), which describes a newly programmed 1:1 pipe.
// This route also covers unavailable discovery/programming prerequisites. It is
// selected before any connector transaction; a failed transaction is not hidden.
static BOOLEAN ConnectorNeedsInherited(const BC250_DEVICE* Device)
{
    return Device->Modeset.InheritedFixed || Device->Modeset.Requested==BC250_DISPLAY_MODES_OFF ||
        !Device->Mmio || !Device->DcnWriteEnabled || !Device->Modeset.EdidValid ||
        (!Device->Modeset.DpcdValid && Device->Modeset.Adapter.type==BC250_ADAPTER_UNKNOWN) ||
        !Device->Dxgk.DxgkCbSynchronizeExecution || !Device->Dxgk.DxgkCbQueueDpc ||
        !Device->Dxgk.DxgkCbIndicateChildStatus;
}

static NTSTATUS ConnectorStartInherited(BC250_DEVICE* Device)
{
    BC250_MODESET* m=&Device->Modeset;
    ULONG scaling;
    if (!Device->InheritedSignalValid || !NT_SUCCESS(m->InheritedPipeStatus) || !m->InheritedSupport)
        return STATUS_NOT_SUPPORTED;
    for(scaling=0;scaling<BC250_SCALING_COUNT;scaling++)
        if(m->InheritedSupport & BC250_SCALING_BIT(scaling)) break;
    if(scaling==BC250_SCALING_COUNT) return STATUS_NOT_SUPPORTED;
    // A native pipe may have advertised extra modes before discovery failed or
    // a programming callback proved unavailable. Publish only the saved tuple.
    Bc250ModeListBuild(Device->Post.Width,Device->Post.Height,NULL,BC250_DISPLAY_MODES_OFF,&m->Modes);
    if (m->Modes.Count!=1 || m->Modes.Modes[0].Width!=Device->Post.Width ||
        m->Modes.Modes[0].Height!=Device->Post.Height) return STATUS_NOT_SUPPORTED;
    m->InheritedFixed=TRUE;
    m->InheritedSupportCalls=m->InheritedCofuncCalls=m->InheritedCommitCalls=0;
    m->Level=BC250_DISPLAY_MODES_OFF;
    m->Scaling=scaling;
    Device->Connector.StartAccepted=1;
    GuardLog("connector: inherited-only child %lu source %ux%u pitch %u target %ux%u pixel %Iu support %lX",
        (ULONG)BC250_CHILD_UID,Device->Post.Width,Device->Post.Height,Device->Post.Pitch,
        Device->InheritedSignal.ActiveSize.cx,Device->InheritedSignal.ActiveSize.cy,
        Device->InheritedSignal.PixelRate,m->InheritedSupport);
    GuardLog("connector: inherited-only keeps scaler and output timing; no mode change or hotplug programming");
    return STATUS_SUCCESS;
}

// ConnectorStart plans and arms; it programs no output. Plan() runs DML and
// refuses a tuple it cannot carry, ConnectorLinkPrepare writes no pipe, PLL or
// PHY register, and the HPD arming and the published snapshot touch neither. A
// refusal therefore leaves the firmware's own stream on the wire, and the static
// inherited path presents it, as every release up to 0.7.216.63 did ("keeping
// static inherited path"). The adapter start may fail only where nothing can be
// presented: no inherited signal, or no source mode of the POST size.
// InheritedFixed is that static path itself (a scaled firmware tuple, #38 and
// BD-155, or a non-identity inherited transform). Its refusal does mean the
// tuple cannot be described at all, and the start still fails there.
// The one place that decides whether a refused start left the hardware as the
// firmware had it. Three results have to agree, and each is a hardware
// obligation this start took on: the HPD disarm, the caller's own release, and
// the terminal release that ConnectorLinkPrepare performed inside itself. That
// last one is why this is a function: the inner release frees the context and
// clears Device->ConnectorLink, so the caller's release answers SUCCESS for a
// NULL context, and a failed AUX restore (which dpaux.c keeps open on purpose)
// would otherwise be preserved as "nothing happened" (BD-169 review).
BOOLEAN ConnectorRefusalPreserved(const BC250_DEVICE* Device, NTSTATUS Hpd, NTSTATUS Release)
{
    return (NT_SUCCESS(Hpd) && NT_SUCCESS(Release) &&
            NT_SUCCESS(Device->ConnectorLinkCleanup)) ? TRUE : FALSE;
}

BOOLEAN ConnectorRefusalKeepsDisplay(const BC250_DEVICE* Device)
{
    const BC250_MODESET* m=&Device->Modeset;
    // What the start may keep is one pipe: a stable, validated identity pipe
    // whose only missing piece is programmable connector admission.
    // StartPreserved excludes a refusal that wrote and could not restore.
    // The pipe status excludes an unreadable and a moving pipe, and the IDENTITY
    // bit is the whole fetch and ownership contract of Bc250InheritedPipeSupportEx:
    // the POST-sized viewport at the POST pitch, a linear untiled surface with
    // no DCC and no rotation, pixel format 8, the top MPCC layer with nothing
    // blended under it, OTG1 not master and the MPC output on our pipe. Equal
    // source and target sizes do not establish any of that, so a mode-list
    // entry is not a contract: without the IDENTITY bit this driver cannot
    // promise that its own buffers will scan out, and the start fails (BD-169).
    if (!Device->Connector.StartPreserved) return FALSE;
    if (m->InheritedFixed || !Device->InheritedSignalValid) return FALSE;
    if (!NT_SUCCESS(m->InheritedPipeStatus)) return FALSE;
    if (!(m->InheritedSupport & BC250_SCALING_BIT(BC250_SCALING_IDENTITY))) return FALSE;
    return Bc250ModeListHas(&m->Modes,Device->Post.Width,Device->Post.Height) ? TRUE : FALSE;
}

NTSTATUS ConnectorStart(BC250_DEVICE* Device)
{
    BC250_CONNECTOR* c = &Device->Connector;
    BC250_CONNECTOR_SNAPSHOT* snapshot;
    NTSTATUS status;
    ULONG generation;
    NT_ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    if (c->Running) return STATUS_DEVICE_BUSY;
    RtlZeroMemory(&c->FirstOpen,sizeof(c->FirstOpen));
    RtlZeroMemory(&c->FirstAttempt,sizeof(c->FirstAttempt));
    RtlZeroMemory(&c->FirstFailure,sizeof(c->FirstFailure));
    RtlZeroMemory(&c->FirstRecovery,sizeof(c->FirstRecovery));
    c->StartKind=c->StartAdapter=c->StartLimit=c->StartTargets=c->StartAccepted=0;
    c->StartPreserved=0;        // earned per return path below (BD-169)
    Device->ConnectorLinkCleanup=STATUS_SUCCESS;     // no earlier attempt's cleanup is this start's
    c->StartStatus=STATUS_NOT_SUPPORTED;
    // BD-341: the child events of this start began at the top of the start (ConnectorChildBegin).
    if (!Device->FullWddm) {
        // Display-only does not own a hardware connector.
        c->StartPreserved=1;
        return c->LastStatus=c->StartStatus=STATUS_SUCCESS;
    }
    if (Device->Profile->DisplayRoute == BC250_DISPLAY_EXTERNAL_BRIDGE) {
        // External bridge owns HPD and link programming; never arm direct DCN HPD0 or open CONNECTOR_LINK.
        c->StartPreserved = 1;
        GuardLog("connector: external bridge route; direct HPD0 and CONNECTOR_LINK skipped");
        return c->LastStatus = c->StartStatus = STATUS_SUCCESS;
    }
    if (!Bc250DisplayBackendAllowsDcn201(Device->DisplayBackend)) {
        // Non-DCN-2.01 backend (e.g. render-only Phoenix): never probe Cyan Skillfish HPD0 registers.
        c->StartPreserved = 1;
        GuardLog("connector: non-DCN201 backend (%u); direct HPD0 and CONNECTOR_LINK skipped",
                 (ULONG)Device->DisplayBackend);
        return c->LastStatus = c->StartStatus = STATUS_SUCCESS;
    }
    if (Device->DisplayStart == BC250_DISPLAY_START_NO_POST) {
        // BD-341: no firmware display, so no inherited pipe to keep, no timing to plan from and nothing on the wire.
        // The connector writes nothing and arms nothing: a sink found now could only be lit by a cold mode set, which
        // this driver does not have yet. The child
        // reports a polled child with no monitor (ConnectorChildHpd, ConnectorChildConnected). The
        // HPD line is logged as it is, read only, as the evidence for that later stage.
        int sense=0;
        unsigned long control=0;
        NTSTATUS probe=ConnectorHpdProbe(Device,&sense,&control);
        c->StartPreserved=1;
        GuardLog("connector: start without a firmware display; nothing armed or written; hpd sense %d control %08lX status %08lX",
            sense,control,(ULONG)probe);
        return c->LastStatus=c->StartStatus=STATUS_SUCCESS;
    }
    if (ConnectorNeedsInherited(Device)) {
        // Route selection and admission only: no discovery transaction and
        // no register write on either outcome.
        c->StartPreserved=1;
        status=ConnectorStartInherited(Device);
        c->LastStatus=c->StartStatus=status;
        if (!NT_SUCCESS(status)) InterlockedIncrement(&c->Refusals);
        return status;
    }
    if (!c->WorkItem) c->WorkItem = IoAllocateWorkItem(Device->PhysicalDeviceObject);
    if (!c->WorkItem) {
        c->LastStatus=c->StartStatus=STATUS_INSUFFICIENT_RESOURCES;c->StartPreserved=1;
        GuardLog("connector: start work-item allocation failed");return c->StartStatus;
    }
    generation = (ULONG)InterlockedIncrement(&c->Generation);
    snapshot = AllocateSnapshot(generation);
    if (!snapshot) {
        c->LastStatus=c->StartStatus=STATUS_INSUFFICIENT_RESOURCES;c->StartPreserved=1;
        GuardLog("connector: start snapshot allocation failed");return c->StartStatus;
    }
    snapshot->Sink.Kind = Device->Modeset.DpcdValid ? BC250_SINK_DP :
        (Device->Modeset.Info.Hdmi ? BC250_SINK_HDMI : BC250_SINK_DVI);
    snapshot->Sink.Info = Device->Modeset.Info;
    // BD-139: the route's ceiling, DP up to HBR3 x4 and TMDS 300 MHz, then the sink's own limit below.
    snapshot->Sink.MaxPixelClockKhz = Device->Modeset.DpcdValid ? BC250_DP_MAX_PIXEL_KHZ : 300000ul;
    snapshot->Sink.Adapter = Device->Modeset.Adapter;
    snapshot->Sink.EdidLength = Device->Modeset.EdidLength;
    RtlCopyMemory(snapshot->Sink.Edid, Device->Modeset.Edid, sizeof(snapshot->Sink.Edid));
    RtlCopyMemory(snapshot->Sink.Dpcd, Device->Modeset.Dpcd, sizeof(snapshot->Sink.Dpcd));
    RtlCopyMemory(snapshot->Sink.DownstreamPort, Device->Modeset.DownstreamPort, sizeof(snapshot->Sink.DownstreamPort));
    snapshot->Sink.DownstreamRead = Device->Modeset.DownstreamRead;
    RtlCopyMemory(snapshot->Sink.ExtDpcd, Device->Modeset.ExtDpcd, sizeof(snapshot->Sink.ExtDpcd));
    snapshot->Sink.ExtCaps = Device->Modeset.ExtCaps;
    RtlCopyMemory(snapshot->Sink.DscDpcd, Device->Modeset.DscDpcd, sizeof(snapshot->Sink.DscDpcd));
    RtlCopyMemory(snapshot->Sink.DscBranchDpcd, Device->Modeset.DscBranchDpcd, sizeof(snapshot->Sink.DscBranchDpcd));
    snapshot->Sink.DscDpcdRead = Device->Modeset.DscDpcdRead ? 1u : 0u;
    snapshot->Sink.DscBranchRead = Device->Modeset.DscBranchRead ? 1u : 0u;
    snapshot->Sink.DscCaps = Device->Modeset.DscCaps;
    snapshot->Sink.CecCaps = Device->Modeset.CecCaps;
    snapshot->Sink.CecCapsRead = Device->Modeset.CecCapsRead ? 1u : 0u;
    {
        // GitHub #45 review: a DP sink is its link's limit under the limit of an active converter behind it, the
        // same as in sink discovery (bc250_sink.c).
        uint32_t converter = 0;
        ULONG limit = Device->Modeset.DpcdValid ? Bc250DpSinkMaxPixelClock(snapshot->Sink.Dpcd,
            Device->Modeset.DownstreamRead ? snapshot->Sink.DownstreamPort : NULL, &snapshot->Sink.DownstreamType,
            &converter) : Device->Modeset.Adapter.max_tmds_khz;
        snapshot->Sink.DownstreamKhz = converter;
        if (limit < snapshot->Sink.MaxPixelClockKhz) snapshot->Sink.MaxPixelClockKhz = limit;
    }
    snapshot->Sink.TargetCount = Bc250EdidTargetList(&snapshot->Sink.Info, snapshot->Sink.MaxPixelClockKhz,
        Bc250DcnCapsMaxTargetWidth(Device->DcnCaps), Bc250DcnCapsMaxTargetHeight(Device->DcnCaps),
        snapshot->Sink.Targets, BC250_EDID_MAX_MODES);
    if (Bc250DcnCapsPcon(Device->DcnCaps))
        (void)Bc250SinkApplyPconLimit(&snapshot->Sink, BC250_DP_MAX_PIXEL_KHZ,
            Bc250DcnCapsMaxTargetWidth(Device->DcnCaps), Bc250DcnCapsMaxTargetHeight(Device->DcnCaps));
    c->StartKind=(ULONG)snapshot->Sink.Kind;c->StartAdapter=(ULONG)snapshot->Sink.Adapter.type;
    c->StartLimit=snapshot->Sink.MaxPixelClockKhz;c->StartTargets=snapshot->Sink.TargetCount;
    InterlockedExchange(&c->Running, 1);
    ConnectorOperationAcquire(Device);
    status = ConnectorLinkPrepare(Device, &snapshot->Sink, generation);
    if (NT_SUCCESS(status)) c->StartAccepted=snapshot->Sink.TargetCount;
    if (NT_SUCCESS(status) && !snapshot->Sink.TargetCount) status = STATUS_NOT_SUPPORTED;
    if (NT_SUCCESS(status)) status = SynchronizeHpd(Device, TRUE);
    if (NT_SUCCESS(status)) {
        // BD-341: the line as the arm found it, read only. A start whose sink then reads "disconnected" in Windows
        // shows here whether HPD was low already, or went low after the arm (the child events say when).
        int sense=0;
        unsigned long control=0;
        NTSTATUS probe=ConnectorHpdProbe(Device,&sense,&control);
        GuardLog("connector: start armed generation %lu hpd sense %d control %08lX status %08lX",
            generation,sense,control,(ULONG)probe);
    }
    if (NT_SUCCESS(status) && !Publish(Device, snapshot)) status = STATUS_RETRY;
    if (NT_SUCCESS(status)) {
        ConnectorCecAttachLocked(Device, &snapshot->Sink, generation);
        snapshot = NULL;
        InterlockedExchange(&c->Enabled, 1);
    } else {
        // The planning refusal itself writes nothing (connector_link.c: Plan
        // reads clocks and runs DML), but this path disarms HPD and releases
        // the link context, and the DP branch of the prepare may have opened
        // AUX. The static inherited path may only be told that it still owns
        // a firmware display when those restores succeeded; otherwise the
        // hardware state is unknown and the start must fail (BD-169).
        NTSTATUS hpd = SynchronizeHpd(Device, FALSE);
        NTSTATUS release;
        InterlockedExchange(&c->Enabled, 0);
        InterlockedExchange(&c->Running, 0);
        release = ConnectorLinkRelease(Device);
        if (ConnectorRefusalPreserved(Device, hpd, release)) c->StartPreserved=1;
        else GuardLog("connector: start refusal left HPD %08lX release %08lX prepare %08lX; no static fallback",
                      (ULONG)hpd,(ULONG)release,(ULONG)Device->ConnectorLinkCleanup);
        InterlockedIncrement(&c->Refusals);
    }
    c->LastStatus = c->StartStatus = status;
    ConnectorOperationRelease(Device);
    ConnectorSnapshotRelease(snapshot);
    GuardLog("connector: start generation %lu status %08lX inherited stream preserved %lu",
        generation, (ULONG)status, c->StartPreserved);
    return status;
}

// A receiver must see its last AUX transaction on the generation that
// enabled it. Serialize against commits until the generation is revoked.
// Leave HPD live during the transaction. An unplug must still cancel it.
static NTSTATUS ConnectorBeginDrain(BC250_DEVICE* Device, BOOLEAN Suspend, BOOLEAN* Attempted)
{
    BC250_CONNECTOR* c = &Device->Connector;
    KIRQL irql;
    NTSTATUS status = STATUS_SUCCESS;
    BOOLEAN checkDsc = Suspend && Bc250DcnCapsDsc(Device->DcnCaps);
    *Attempted = FALSE;
    if (checkDsc) {
        ConnectorOperationAcquire(Device);
        if (ConnectorLinkUsesDsc(Device)) {
            *Attempted = TRUE;
            status = ConnectorLinkSuspend(Device);
        }
    }
    KeAcquireSpinLock(&c->Lock, &irql);
    InterlockedExchange(&c->Running, 0);
    if (!Suspend) InterlockedExchange(&c->Enabled, 0);
    InterlockedExchange(&c->Suspended, Suspend);
    InterlockedIncrement(&c->Generation);
    KeCancelTimer(&c->Debounce);
    KeReleaseSpinLock(&c->Lock, irql);
    // A worker can be waiting for Operation. Release it before the Idle wait.
    if (checkDsc) ConnectorOperationRelease(Device);
    return status;
}

static NTSTATUS ConnectorDrain(BC250_DEVICE* Device, BOOLEAN Suspend)
{
    BC250_CONNECTOR* c = &Device->Connector;
    KIRQL irql;
    NTSTATUS status = STATUS_SUCCESS;
    BOOLEAN attempted;
    NTSTATUS early;
    NT_ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    early = ConnectorBeginDrain(Device, Suspend, &attempted);
    if (c->Hpd.Saved)
        status = Device->Dxgk.DxgkCbSynchronizeExecution ? SynchronizeHpd(Device, FALSE) :
            STATUS_DEVICE_NOT_READY;
    // Timer DPC and the adapter's already queued DPC cannot queue new work now.
    KeFlushQueuedDpcs();
    (void)KeWaitForSingleObject(&c->Idle, Executive, KernelMode, FALSE, NULL);
    KeAcquireSpinLock(&c->Lock, &irql);
    InterlockedExchange(&c->Pending, 0);
    InterlockedExchange(&c->RxPending, 0);
    InterlockedExchange(&c->HdrMetaPending, 0);
    InterlockedExchange(&c->VrrStatePending, 0);
    KeReleaseSpinLock(&c->Lock, irql);
    ConnectorResetHdrMetaCache(Device);
    ConnectorResetVrrStateCache(Device);
    ConnectorOperationAcquire(Device);
    // Keep the cold-start reason readable after the early ring has wrapped,
    // even when OpenContext failed and no link context survived.
    GuardLog("connector: retained start status %08lX kind %lu adapter %lu limit %lu targets %lu accepted %lu",
        (ULONG)c->StartStatus,c->StartKind,c->StartAdapter,c->StartLimit,c->StartTargets,c->StartAccepted);
    ConnectorLinkLogOpen(Device);
    ConnectorLogChildSummary(Device);   // BD-341: what Windows was told, before the link goes
    if (attempted) {
        if (!NT_SUCCESS(early)) {
            // The receiver is no longer ours. Retry local display cleanup once at idle.
            NTSTATUS local=ConnectorLinkSuspendLocal(Device);
            if (!NT_SUCCESS(local))
                GuardLog("connector: local suspend after %08lX failed %08lX",(ULONG)early,(ULONG)local);
            status=early;
        }
    } else if (Suspend) {
        NTSTATUS linkStatus=ConnectorLinkSuspend(Device);
        if (NT_SUCCESS(status)) status=linkStatus;
    } else {
        NTSTATUS linkStatus=ConnectorLinkRelease(Device);
        if (NT_SUCCESS(status)) status=linkStatus;
    }
    ConnectorOperationRelease(Device);
    GuardLog("connector: irq %ld rx %ld work %ld detect %ld stale %ld refused %ld notify %ld failed %ld",
        ReadAtomic(&c->Interrupts),ReadAtomic(&c->RxInterrupts),ReadAtomic(&c->Workers),
        ReadAtomic(&c->Discoveries),ReadAtomic(&c->Stale),ReadAtomic(&c->Refusals),
        ReadAtomic(&c->Notifications),ReadAtomic(&c->NotifyFailures));
    GuardLog("connector: stop status %08lX drained, discovery retries %ld", (ULONG)status,
        ReadAtomic(&c->DiscoveryRetries));
    return status;
}

NTSTATUS ConnectorStop(BC250_DEVICE* Device)
{
    return ConnectorDrain(Device,FALSE);
}

NTSTATUS ConnectorSuspend(BC250_DEVICE* Device)
{
    if (!ConnectorIsEnabled(Device)) return STATUS_SUCCESS;
    if (ReadAtomic(&Device->Connector.Suspended)) return STATUS_SUCCESS;
    return ConnectorDrain(Device,TRUE);
}

NTSTATUS ConnectorResumeDisplay(BC250_DEVICE* Device)
{
    BC250_CONNECTOR* c=&Device->Connector;
    BC250_CONNECTOR_SNAPSHOT *old=NULL,*next=NULL;
    BC250_SINK_GUARD guard={Device,DiscoveryCurrent};
    KIRQL irql;
    ULONG generation;
    NTSTATUS status=STATUS_SUCCESS;
    BOOLEAN same=FALSE;
    if (!ConnectorIsEnabled(Device) || !ReadAtomic(&c->Suspended) ||
        ReadAtomic(&Device->RetainedPowerPhase)!=BC250_POWER_RESTORING) return STATUS_INVALID_DEVICE_STATE;
    ConnectorOperationAcquire(Device);
    KeAcquireSpinLock(&c->Lock,&irql);
    old=c->Snapshot;
    if (old) InterlockedIncrement(&old->References);
    KeReleaseSpinLock(&c->Lock,irql);
    generation=(ULONG)InterlockedIncrement(&c->Generation);
    c->OperationGeneration=generation;
    InterlockedExchange(&c->Restoring,1);
    next=AllocateSnapshot(generation);
    if (!next) {status=STATUS_INSUFFICIENT_RESOURCES;goto fallback;}
    c->DiscoveryIo.StalledUs=0;
    status=Bc250SinkDiscover(&c->DiscoveryIo,&guard,BC250_DP_MAX_PIXEL_KHZ,300000ul,
        Bc250DcnCapsMaxTargetWidth(Device->DcnCaps),Bc250DcnCapsMaxTargetHeight(Device->DcnCaps),&next->Sink);
    same=NT_SUCCESS(status) && old && old->Sink.Kind!=BC250_SINK_NONE &&
        old->Sink.Kind==next->Sink.Kind && old->Sink.EdidLength==next->Sink.EdidLength &&
        old->Sink.Adapter.type==next->Sink.Adapter.type &&
        old->Sink.Adapter.max_tmds_khz==next->Sink.Adapter.max_tmds_khz &&
        RtlCompareMemory(old->Sink.Dpcd,next->Sink.Dpcd,sizeof(old->Sink.Dpcd))==sizeof(old->Sink.Dpcd) &&
        old->Sink.DownstreamRead==next->Sink.DownstreamRead &&
        RtlCompareMemory(old->Sink.DownstreamPort,next->Sink.DownstreamPort,sizeof(old->Sink.DownstreamPort))==
            sizeof(old->Sink.DownstreamPort) &&
        old->Sink.CecCapsRead==next->Sink.CecCapsRead &&
        old->Sink.CecCaps==next->Sink.CecCaps &&
        old->Sink.EdidLength && old->Sink.EdidLength<=sizeof(old->Sink.Edid) &&
        RtlCompareMemory(old->Sink.Edid,next->Sink.Edid,old->Sink.EdidLength)==old->Sink.EdidLength;
    if (same) {
        status=ConnectorLinkResume(Device,generation);
        if (NT_SUCCESS(status)) {
            // Retain the already admitted target plans, not an unfiltered reparse.
            next->Sink=old->Sink;
            if (Publish(Device,next)) next=NULL;
            else status=STATUS_RETRY;
        }
        if (NT_SUCCESS(status)) goto done;
    }
fallback:
    // Changed/absent/unreadable sink: never replay a cached timing. Worker
    // rediscovers and publishes the Windows notifications after phase 0.
    // BD-188: a same sink that this resume could not restore (link resume
    // refused, no snapshot memory, a stale publish) takes this way as well.
    // A failed display restore must not keep the engines suspended: the next
    // paging job would then wait for a TDR that this part cannot recover.
    if (!NT_SUCCESS(status))
        GuardLog("connector: resume generation %lu same %u failed %08lX; the sink is found again",
            generation,same,(ULONG)status);
    ConnectorLinkResumeChanged(Device);
    InterlockedExchange(&c->Pending,1);
    Device->ModeActive=FALSE;
    status=STATUS_SUCCESS;
done:
    InterlockedExchange(&c->Restoring,0);
    InterlockedExchange(&c->Running,0);
    ConnectorSnapshotRelease(next);
    ConnectorSnapshotRelease(old);
    ConnectorOperationRelease(Device);
    GuardLog("connector: resume discovery generation %lu same %u status %08lX",generation,same,(ULONG)status);
    return status;
}

NTSTATUS ConnectorResumeNotifications(BC250_DEVICE* Device)
{
    BC250_CONNECTOR* c=&Device->Connector;
    NTSTATUS status;
    if (!ConnectorIsEnabled(Device) || !ReadAtomic(&c->Suspended) ||
        ReadAtomic(&Device->RetainedPowerPhase)!=BC250_POWER_ACTIVE) return STATUS_INVALID_DEVICE_STATE;
    ConnectorOperationAcquire(Device);
    InterlockedExchange(&c->Running,1);
    InterlockedExchange(&c->Suspended,0);
    status=SynchronizeHpd(Device,TRUE);
    if (!NT_SUCCESS(status)) {
        InterlockedExchange(&c->Running,0);
        InterlockedExchange(&c->Suspended,1);
    }
    ConnectorOperationRelease(Device);
    if (NT_SUCCESS(status)) ConnectorDpc(Device);
    return status;
}

void ConnectorDestroy(BC250_DEVICE* Device)
{
    BC250_CONNECTOR_SNAPSHOT* old;
    KIRQL irql;
    (void)ConnectorStop(Device);
    KeAcquireSpinLock(&Device->Connector.Lock, &irql);
    old = Device->Connector.Snapshot;
    Device->Connector.Snapshot = NULL;
    KeReleaseSpinLock(&Device->Connector.Lock, irql);
    ConnectorSnapshotRelease(old);
    if (Device->Connector.WorkItem) {
        IoFreeWorkItem(Device->Connector.WorkItem);
        Device->Connector.WorkItem = NULL;
    }
}
