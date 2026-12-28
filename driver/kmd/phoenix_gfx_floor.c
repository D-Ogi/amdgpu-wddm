/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "bc250kmd.h"
#include "bc250kmd_escape.h"
#include "phoenix_kmd.h"

#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)

/* Dpm.SnapLock protects ownership, policy and the timer decision. A command
 * never touches hardware. Only the passive worker and the drained close
 * path send a message. The DPC transfers its rundown reference to the worker. */
static IO_WORKITEM_ROUTINE PhoenixFloorWork;
static KDEFERRED_ROUTINE PhoenixFloorDpc;

static void PhoenixFloorArm(PHOENIX_KMD_STATE *s, uint64_t delay)
{
    LARGE_INTEGER due;
    if (!delay || s->FloorQueued) return;
    due.QuadPart = -(LONGLONG)delay;
    (void)KeSetTimer(&s->FloorTimer, due, &s->FloorDpc);
}

static void PhoenixFloorDpc(KDPC *dpc, PVOID context, PVOID a, PVOID b)
{
    PHOENIX_KMD_STATE *s = (PHOENIX_KMD_STATE *)context;
    BC250_DPM_STATE *d = &s->Device->Dpm;
    BOOLEAN queue = FALSE;
    UNREFERENCED_PARAMETER(dpc);
    UNREFERENCED_PARAMETER(a);
    UNREFERENCED_PARAMETER(b);
    KeAcquireSpinLockAtDpcLevel(&d->SnapLock);
    if (d->PhoenixFloorOwner == s && !s->FloorQueued &&
        ExAcquireRundownProtection(&s->FloorRundown)) {
        s->FloorQueued = TRUE;
        queue = TRUE;
    }
    KeReleaseSpinLockFromDpcLevel(&d->SnapLock);
    if (queue) IoQueueWorkItem(s->FloorItem, PhoenixFloorWork, DelayedWorkQueue, s);
}

static void PhoenixFloorWork(PDEVICE_OBJECT device, PVOID context)
{
    PHOENIX_KMD_STATE *s = (PHOENIX_KMD_STATE *)context;
    BC250_DPM_STATE *d = &s->Device->Dpm;
    PHX_FLOOR *f = &s->Floor;
    KIRQL irql;
    uint32_t target = 0;
    int rc = NAGI_PHX_OK;
    UNREFERENCED_PARAMETER(device);
    KeAcquireSpinLock(&d->SnapLock, &irql);
    if (d->PhoenixFloorOwner == s) {
        target = PhxFloorTarget(f, KeQueryInterruptTime());
        if (target == f->Current && !f->Uncertain) target = 0;
    }
    KeReleaseSpinLock(&d->SnapLock, irql);
    if (target) {
        rc = nagi_phx_smu_set_gfx_floor(s->Adapter, target);
        GuardLog("phx: gfx floor request %u MHz rc=%d", target, rc);
    }
    KeAcquireSpinLock(&d->SnapLock, &irql);
    if (target) PhxFloorComplete(f, target, rc == NAGI_PHX_OK);
    s->FloorQueued = FALSE;
    if (d->PhoenixFloorOwner == s)
        PhoenixFloorArm(s, PhxFloorDelay(f, KeQueryInterruptTime()));
    KeReleaseSpinLock(&d->SnapLock, irql);
    ExReleaseRundownProtection(&s->FloorRundown);
}

void PhoenixFloorOpen(PHOENIX_KMD_STATE *s)
{
    BC250_DPM_STATE *d = &s->Device->Dpm;
    PHX_FLOOR *f = &s->Floor;
    KIRQL irql;
    if (!s->Device->PhysicalDeviceObject || !s->FloorMin || s->FloorMax <= s->FloorMin ||
        !s->LiveWddmActive || s->FloorItem) return;
    s->FloorItem = IoAllocateWorkItem(s->Device->PhysicalDeviceObject);
    if (!s->FloorItem) return;
    KeInitializeTimer(&s->FloorTimer);
    KeInitializeDpc(&s->FloorDpc, PhoenixFloorDpc, s);
    ExInitializeRundownProtection(&s->FloorRundown);
    KeAcquireSpinLock(&d->SnapLock, &irql);
    RtlZeroMemory(f, sizeof(*f));
    f->Current = f->Min = s->FloorMin;
    f->Max = s->FloorMax;
    f->Epoch = ++d->PhoenixFloorEpoch;
    s->FloorQueued = FALSE;
    d->PhoenixFloorOwner = s;
    KeReleaseSpinLock(&d->SnapLock, irql);
}

void PhoenixFloorClose(PHOENIX_KMD_STATE *s)
{
    BC250_DPM_STATE *d = &s->Device->Dpm;
    PHX_FLOOR *f = &s->Floor;
    KIRQL irql;
    unsigned i;
    s->FloorMin = s->FloorMax = 0;
    if (!s->FloorItem) return;
    KeAcquireSpinLock(&d->SnapLock, &irql);
    d->PhoenixFloorOwner = NULL;
    KeReleaseSpinLock(&d->SnapLock, irql);
    (void)KeCancelTimer(&s->FloorTimer);
    KeFlushQueuedDpcs();
    ExWaitForRundownProtectionRelease(&s->FloorRundown);
    for (i = 0; i < PHX_FLOOR_TRIES && (f->Uncertain || f->Current != f->Min); ++i) {
        int rc = nagi_phx_smu_set_gfx_floor(s->Adapter, f->Min);
        GuardLog("phx: gfx floor restore %u MHz rc=%d", f->Min, rc);
        PhxFloorComplete(f, f->Min, rc == NAGI_PHX_OK);
    }
    IoFreeWorkItem(s->FloorItem);
    s->FloorItem = NULL;
}

void PhoenixFloorSubmit(PHOENIX_KMD_STATE *s)
{
    BC250_DPM_STATE *d = &s->Device->Dpm;
    KIRQL irql;
    KeAcquireSpinLock(&d->SnapLock, &irql);
    if (d->PhoenixFloorOwner == s && PhxFloorSubmit(&s->Floor, KeQueryInterruptTime()))
        PhoenixFloorArm(s, 1);
    KeReleaseSpinLock(&d->SnapLock, irql);
}

NTSTATUS PhoenixFloorTune(BC250_DEVICE *device, const BC250_ESCAPE_DPM_TUNE *in,
                          BC250_ESCAPE_DPM_TUNE *reply)
{
    BC250_DPM_STATE *d = &device->Dpm;
    PHOENIX_KMD_STATE *s;
    PHX_FLOOR *f;
    KIRQL irql;
    NTSTATUS rc = STATUS_DEVICE_NOT_READY;
    KeAcquireSpinLock(&d->SnapLock, &irql);
    s = d->PhoenixFloorOwner;
    if (s) {
        f = &s->Floor;
        if (in->Op == BC250_DPM_TUNE_OP_READ) rc = STATUS_SUCCESS;
        else if (in->Op != BC250_DPM_TUNE_OP_FLOOR) rc = STATUS_NOT_SUPPORTED;
        else if (in->ExpectedGeneration != f->Epoch) rc = STATUS_RETRY;
        else if (!PhxFloorConfigure(f, in->FloorMHz)) rc = STATUS_INVALID_PARAMETER;
        else {
            if (!s->FloorQueued) PhoenixFloorArm(s, PhxFloorDelay(f, KeQueryInterruptTime()));
            rc = STATUS_SUCCESS;
        }
        reply->Generation = f->Epoch;
        reply->MaxMHz = f->Max;
        reply->FloorMHz = f->Requested;
        reply->Serial = f->Serial;
        reply->Applied = f->Applied;
        reply->Flags = BC250_DPM_TUNE_FLAG_PHOENIX |
                       (s->FloorQueued ? BC250_DPM_TUNE_FLAG_FLOOR_BUSY : 0u) |
                       (f->Uncertain ? BC250_DPM_TUNE_FLAG_FLOOR_UNKNOWN :
                        f->Current > f->Min ? BC250_DPM_TUNE_FLAG_FLOOR_HELD : 0u) |
                       (f->Requested ? BC250_DPM_TUNE_FLAG_FLOOR : 0u) |
                       (f->Failed ? BC250_DPM_TUNE_FLAG_FLOOR_ERROR : 0u) |
                       (!f->Failed && f->Applied == f->Serial ? BC250_DPM_TUNE_FLAG_APPLIED : 0u);
    }
    KeReleaseSpinLock(&d->SnapLock, irql);
    return rc;
}
#endif
