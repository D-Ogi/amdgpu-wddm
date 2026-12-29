/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Connection change queue owner, detection control and query DDIs of WDDM 2.2
// (docs/archive/design/set-timings-from-vidpn.md).
//
// Locking and IRQL:
// - Device->ConnectionChange.Lock is a leaf KSPIN_LOCK below StartHealth and Connector.Operation.
// - Never hold Lock across DxgkCbIndicateConnectorChange, GuardLog, ConnectorPollHpd or snapshot acquisition.
// - All storage lives inside non-paged BC250_DEVICE (no dynamic pool allocation).
#include "bc250kmd.h"
#include "set_timings.h"
#include "log_rate.h"
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
#include "phoenix_dcn314.h"
#endif

#ifndef STATUS_ALREADY_COMPLETE
#define STATUS_ALREADY_COMPLETE ((NTSTATUS)0x000000FFL)
#endif

// DXGK_DISPLAYDETECTCONTROLTYPE values (d3dkmddi.h:9364-9371; C builds have no enum constants).
#define WDDM_DDCT_UNINITIALIZED 0u
#define WDDM_DDCT_POLLONE       1u
#define WDDM_DDCT_POLLALL       2u
#define WDDM_DDCT_ENABLEHPD     3u
#define WDDM_DDCT_DISABLEHPD    4u

void ConnectionChangeInitialize(_Inout_ BC250_DEVICE* Device)
{
    BC250_CONNECTION_CHANGE_STATE* s = &Device->ConnectionChange;
    RtlZeroMemory(s, sizeof(*s));
    KeInitializeSpinLock(&s->Lock);
    // Seed from the boot's monotonic interrupt time so a reload in the same boot never reuses an identifier.
    WddmConnectionInit(&s->Queue, (unsigned long long)KeQueryInterruptTime());
}

void ConnectionChangeStartReset(_Inout_ BC250_DEVICE* Device)
{
    BC250_CONNECTION_CHANGE_STATE* s = &Device->ConnectionChange;
    KIRQL irql;
    KeAcquireSpinLock(&s->Lock, &irql);
    WddmConnectionStartReset(&s->Queue);
    s->Reporting = FALSE;
    Bc250DisplayPathStateReset(s->PathState, BC250_DISPLAY_MAX_TARGETS);
    KeReleaseSpinLock(&s->Lock, irql);
    InterlockedExchange(&s->ModelActive, 0);
    InterlockedExchange(&s->FirstSetTimingsLogged, 0);
    InterlockedExchange(&s->CallsSetTimings, 0);
    InterlockedExchange(&s->CallsDetectControl, 0);
    InterlockedExchange(&s->CallsQueryChange, 0);
}

BOOLEAN ConnectionChangeModelActive(_In_ const BC250_DEVICE* Device)
{
    return InterlockedCompareExchange((volatile LONG*)&Device->ConnectionChange.ModelActive, 0, 0) != 0;
}

static NTSTATUS ConnectionChangeNotify(_In_ BC250_DEVICE* Device)
{
    if (Device->Dxgk.DxgkCbIndicateConnectorChange == NULL) return STATUS_SUCCESS;
    return Device->Dxgk.DxgkCbIndicateConnectorChange(Device->Dxgk.DeviceHandle);
}

static NTSTATUS ConnectionChangeReportMonitorInternal(_Inout_ BC250_DEVICE* Device, ULONG TargetId, BOOLEAN Connected,
                                                      ULONG LinkTargetType, _Out_opt_ BOOLEAN* Notified)
{
    BC250_CONNECTION_CHANGE_STATE* s = &Device->ConnectionChange;
    WDDM_CONNECTION_CHANGE change;
    KIRQL irql;
    int result;
    BOOLEAN notify;
    ULONG refused = 0;
    NTSTATUS status = STATUS_SUCCESS;

    if (Notified != NULL) *Notified = FALSE;
    if (!Bc250DisplayHasChild(Device->DisplayBackend, Device->DcnCaps, TargetId)) return STATUS_INVALID_PARAMETER;
    KeAcquireSpinLock(&s->Lock, &irql);
    result = WddmConnectionAppendMonitor(&s->Queue, TargetId, Connected ? 1 : 0, LinkTargetType, &change);
    notify = (result == WDDM_CONNECTION_QUEUED) && s->Reporting;
    refused = s->Queue.Refused;
    KeReleaseSpinLock(&s->Lock, irql);

    if (result == WDDM_CONNECTION_REFUSED) {
        GuardLog("connchange: queue full target %lu conn %u refused %lu", TargetId, (UINT)Connected, refused);
    }
    if (notify) {
        status = ConnectionChangeNotify(Device);
        if (Notified != NULL) *Notified = TRUE;
        if (!NT_SUCCESS(status) || change.Id <= s->Queue.Seed + 16ull) {
            GuardLog("connchange: indicate id %llu target %lu conn %u tech %lu st %08lX",
                     change.Id, TargetId, (UINT)Connected, LinkTargetType, (ULONG)status);
        }
    }
    return status;
}

NTSTATUS ConnectionChangeReportMonitor(_Inout_ BC250_DEVICE* Device, ULONG TargetId, BOOLEAN Connected,
                                       ULONG LinkTargetType)
{
    return ConnectionChangeReportMonitorInternal(Device, TargetId, Connected, LinkTargetType, NULL);
}

ULONG ConnectionChangeMonitorCount(_In_ BC250_DEVICE* Device)
{
    BC250_CONNECTION_CHANGE_STATE* s = &Device->ConnectionChange;
    KIRQL irql;
    ULONG count;
    KeAcquireSpinLock(&s->Lock, &irql);
    count = s->Queue.MonitorQueued;
    KeReleaseSpinLock(&s->Lock, irql);
    return count;
}

int ConnectionChangeApplyTargetState(_Inout_ BC250_DEVICE* Device, ULONG TargetId, ULONG Request,
                                     _In_ const struct _WDDM_TIMING_OUTCOME* Outcome,
                                     _Out_ WDDM_CONNECTION_CHANGE* State)
{
    BC250_CONNECTION_CHANGE_STATE* s = &Device->ConnectionChange;
    KIRQL irql;
    int result;
    KeAcquireSpinLock(&s->Lock, &irql);
    result = WddmTimingTargetState(&s->Queue, TargetId, Request, Outcome, State);
    KeReleaseSpinLock(&s->Lock, irql);
    return result;
}

BOOLEAN ConnectionChangePathActiveForTarget(_In_ BC250_DEVICE* Device, ULONG TargetId)
{
    BC250_CONNECTION_CHANGE_STATE* s = &Device->ConnectionChange;
    const int slot = Bc250DisplayChildIndex(Device->DisplayBackend, Device->DcnCaps, TargetId);
    KIRQL irql;
    BOOLEAN active;
    KeAcquireSpinLock(&s->Lock, &irql);
    active = (Bc250DisplayPathStateGet(s->PathState, BC250_DISPLAY_MAX_TARGETS, slot) == 2ul) ? TRUE : FALSE;
    KeReleaseSpinLock(&s->Lock, irql);
    return active;
}

void ConnectionChangePathSetActiveForTarget(_Inout_ BC250_DEVICE* Device, ULONG TargetId, BOOLEAN Active)
{
    BC250_CONNECTION_CHANGE_STATE* s = &Device->ConnectionChange;
    const int slot = Bc250DisplayChildIndex(Device->DisplayBackend, Device->DcnCaps, TargetId);
    KIRQL irql;
    KeAcquireSpinLock(&s->Lock, &irql);
    Bc250DisplayPathStateSet(s->PathState, BC250_DISPLAY_MAX_TARGETS, slot, Active ? 2ul : 1ul);
    KeReleaseSpinLock(&s->Lock, irql);
}

void ConnectionChangePathForgetForTarget(_Inout_ BC250_DEVICE* Device, ULONG TargetId)
{
    BC250_CONNECTION_CHANGE_STATE* s = &Device->ConnectionChange;
    const int slot = Bc250DisplayChildIndex(Device->DisplayBackend, Device->DcnCaps, TargetId);
    KIRQL irql;
    KeAcquireSpinLock(&s->Lock, &irql);
    Bc250DisplayPathStateSet(s->PathState, BC250_DISPLAY_MAX_TARGETS, slot, 0ul);
    KeReleaseSpinLock(&s->Lock, irql);
}

BOOLEAN ConnectionChangePathActive(_In_ BC250_DEVICE* Device)
{
    return ConnectionChangePathActiveForTarget(Device, BC250_CHILD_UID);
}

void ConnectionChangePathSetActive(_Inout_ BC250_DEVICE* Device, BOOLEAN Active)
{
    ConnectionChangePathSetActiveForTarget(Device, BC250_CHILD_UID, Active);
}

void ConnectionChangePathForget(_Inout_ BC250_DEVICE* Device)
{
    ConnectionChangePathForgetForTarget(Device, BC250_CHILD_UID);
}

NTSTATUS Bc250DisplayDetectControl(_In_ const HANDLE hAdapter,
                                   _In_ CONST DXGKARG_DISPLAYDETECTCONTROL* Control)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    BC250_CONNECTION_CHANGE_STATE* s;
    KIRQL irql;
    LONG call;
    BOOLEAN reporting;
    ULONG children, child;

    if (device == NULL || Control == NULL) return STATUS_INVALID_PARAMETER;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    children = Bc250DisplayStartInventory(device->DisplayBackend, device->DcnCaps).Children;
    if (!children) return STATUS_NOT_SUPPORTED;
    child = BC250_DISPLAY_FIRST_UID;
    s = &device->ConnectionChange;
    call = InterlockedIncrement(&s->CallsDetectControl);

    switch (Control->Type) {
    case WDDM_DDCT_ENABLEHPD:
    {
        BOOLEAN connected, notified = FALSE, pending = FALSE;
        ULONG tech = (ULONG)D3DKMDT_VOT_OTHER;
        NTSTATUS indStatus = STATUS_SUCCESS;
        KeAcquireSpinLock(&s->Lock, &irql);
        s->Reporting = TRUE;
        KeReleaseSpinLock(&s->Lock, irql);
        InterlockedExchange(&s->ModelActive, 1);
        connected = ConnectorChildConnected(device);
        if (connected) {
            tech = ConnectorSnapshotLinkType(device);
            indStatus = ConnectionChangeReportMonitorInternal(device, child, TRUE, tech, &notified);
        }
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
        if (children > 1u && device->DisplayBackend == BC250_DISPLAY_BACKEND_DCN_3_1_4) {
            PhoenixDcn314SetExternalHpdIrq(device, TRUE);
            if (PhoenixDcn314ExternalConnected(device)) {
                BOOLEAN extNotified = FALSE;
                (void)ConnectionChangeReportMonitorInternal(device, BC250_DISPLAY_FIRST_UID + 1u,
                                                            TRUE, (ULONG)D3DKMDT_VOT_DISPLAYPORT_EXTERNAL, &extNotified);
                if (extNotified) notified = TRUE;
            }
        }
#endif
        if (!notified) {
            KeAcquireSpinLock(&s->Lock, &irql);
            pending = s->Reporting && s->Queue.Count > 0;
            KeReleaseSpinLock(&s->Lock, irql);
            if (pending) indStatus = ConnectionChangeNotify(device);
        }
        GuardLog("connchange: detect %ld ENABLEHPD target %lX conn %u tech %lu st %08lX",
                 call, (ULONG)Control->TargetId, (UINT)connected, tech, (ULONG)indStatus);
        return STATUS_SUCCESS;
    }
    case WDDM_DDCT_DISABLEHPD:
        KeAcquireSpinLock(&s->Lock, &irql);
        s->Reporting = FALSE;
        KeReleaseSpinLock(&s->Lock, irql);
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
        if (children > 1u && device->DisplayBackend == BC250_DISPLAY_BACKEND_DCN_3_1_4) {
            PhoenixDcn314SetExternalHpdIrq(device, FALSE);
        }
#endif
        GuardLog("connchange: detect %ld DISABLEHPD target %lX", call, (ULONG)Control->TargetId);
        return STATUS_SUCCESS;
    case WDDM_DDCT_POLLONE:
        if (!Bc250DisplayHasChild(device->DisplayBackend, device->DcnCaps, Control->TargetId))
            return STATUS_INVALID_PARAMETER;
        KeAcquireSpinLock(&s->Lock, &irql);
        reporting = s->Reporting;
        KeReleaseSpinLock(&s->Lock, irql);
        if (!reporting) return STATUS_INVALID_PARAMETER;
        if (Bc250DisplayBackendAllowsDcn201(device->DisplayBackend))
            (void)ConnectorPollHpd(device);
        if (Bc250LogFirst(call, 16))
            GuardLog("connchange: detect %ld POLLONE target %lX", call, (ULONG)Control->TargetId);
        return STATUS_SUCCESS;
    case WDDM_DDCT_POLLALL:
        KeAcquireSpinLock(&s->Lock, &irql);
        reporting = s->Reporting;
        KeReleaseSpinLock(&s->Lock, irql);
        if (!reporting) return STATUS_INVALID_PARAMETER;
        if (Bc250DisplayBackendAllowsDcn201(device->DisplayBackend))
            (void)ConnectorPollHpd(device);
        if (Bc250LogFirst(call, 16))
            GuardLog("connchange: detect %ld POLLALL target %lX", call, (ULONG)Control->TargetId);
        return STATUS_SUCCESS;
    default:
        return STATUS_INVALID_PARAMETER;
    }
}

NTSTATUS Bc250QueryConnectionChange(_In_ const HANDLE hAdapter,
                                    _Inout_ DXGKARG_QUERYCONNECTIONCHANGE* Query)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    BC250_CONNECTION_CHANGE_STATE* s;
    WDDM_CONNECTION_CHANGE change;
    KIRQL irql;
    LONG call;
    int popped;

    if (device == NULL || Query == NULL) return STATUS_INVALID_PARAMETER;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    if (!Bc250DisplayStartInventory(device->DisplayBackend, device->DcnCaps).Children)
        return STATUS_NOT_SUPPORTED;
    s = &device->ConnectionChange;
    call = InterlockedIncrement(&s->CallsQueryChange);

    RtlZeroMemory(&Query->ConnectionChange, sizeof(Query->ConnectionChange));
    KeAcquireSpinLock(&s->Lock, &irql);
    popped = WddmConnectionPop(&s->Queue, &change);
    KeReleaseSpinLock(&s->Lock, irql);

    if (!popped) return STATUS_ALREADY_COMPLETE;
    Query->ConnectionChange.ConnectionChangeId = change.Id;
    Query->ConnectionChange.TargetId = change.TargetId;
    Query->ConnectionChange.ConnectionStatus = (DXGK_CONNECTION_STATUS)change.Status;
    if (change.Status == WDDM_CONNECTION_MONITOR_CONNECTED) {
        Query->ConnectionChange.MonitorConnect.LinkTargetType =
            (D3DKMDT_VIDEO_OUTPUT_TECHNOLOGY)change.LinkTargetType;
    }
    if (Bc250LogFirst(call, 32)) {
        GuardLog("connchange: query %ld id %llu target %lu st %lu tech %lu",
                 call, change.Id, change.TargetId, change.Status, change.LinkTargetType);
    }
    return STATUS_SUCCESS;
}
