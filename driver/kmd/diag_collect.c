// diag_collect.c - DxgkDdiCollectDiagnosticInfo (WDDM 2.6): the black box that dxgkrnl asks for after a failed
// AddDevice or StartDevice and for a black screen. docs/design/collect-diagnostic-info.md is the design.
//
// This file only takes the snapshot (diag_info.h) and writes the answer. diag_info.c builds the box and the two
// strings, with no kernel call, and its host test runs every type and every buffer size (gate diag-info).
//
// The DDI runs at synchronization level zero: beside every other entry of the driver and beside itself, before
// StartDevice, with hAdapter NULL, and with the device in D3. So it takes no lock, reads no register and follows no
// pointer of the device block. It reads three tiers of state (the design, "Locking at level zero"):
//   1. statics of the image (guard.c records, the owner identity, the call counter): always;
//   2. scalars embedded in BC250_DEVICE: only when hAdapter is the block of the device object that owns the image;
//   3. blocks behind pointers of the device block, and values that a lock keeps together: never.
// Each tier-2 value is one aligned read, an independent sample. The block lives until Bc250RemoveDevice frees it,
// and RemoveDevice is a level-three DDI: no other thread is in the driver while it runs.
#include "bc250kmd.h"
#include "adapter_owner.h"
#include "diag_info.h"
#include "diag_collect.h"

// The builder's numbers are the numbers of the WDK.
C_ASSERT(BC250_DIAG_BUCKET_CHARS == DXGK_DUMP_BUCKETING_BUFFER_SIZE);
C_ASSERT(BC250_DIAG_DESCRIPTION_CHARS == DXGK_DUMP_DESCRIPTION_BUFFER_SIZE);
C_ASSERT(RTL_FIELD_SIZE(DXGKARG_COLLECTDIAGNOSTICINFO, BucketingString) == BC250_DIAG_BUCKET_CHARS);
C_ASSERT(RTL_FIELD_SIZE(DXGKARG_COLLECTDIAGNOSTICINFO, DescriptionString) == BC250_DIAG_DESCRIPTION_CHARS);
C_ASSERT(BC250_DIAG_TYPE_ADDDEVICE == DXGK_DI_ADDDEVICE);
C_ASSERT(BC250_DIAG_TYPE_STARTDEVICE == DXGK_DI_STARTDEVICE);
C_ASSERT(BC250_DIAG_TYPE_BLACKSCREEN == DXGK_DI_BLACKSCREEN);
C_ASSERT(BC250_DIAG_STATUS_SUCCESS == STATUS_SUCCESS);
C_ASSERT(BC250_DIAG_STATUS_NOT_SUPPORTED == STATUS_NOT_SUPPORTED);
// The enum fields of the device block are read as one ULONG each.
C_ASSERT(sizeof(DEVICE_POWER_STATE) == sizeof(ULONG) && sizeof(D3DDDIFORMAT) == sizeof(ULONG));
C_ASSERT(sizeof(UINT) == sizeof(ULONG) && sizeof(LONG) == sizeof(ULONG));

#define BC250_DIAG_LOG_CALLS 16     // the first calls of a load that reach the guard log

static volatile LONG g_DiagCalls;   // every call of this load; the first is 1

static ULONG DiagFlag(BOOLEAN const* Value)
{
    return ReadBooleanNoFence(Value) ? 1u : 0u;
}

static ULONG DiagLong(volatile LONG const* Value)
{
    return (ULONG)ReadNoFence(Value);
}

static ULONG DiagULong(ULONG const* Value)
{
    return ReadULongNoFence(Value);
}

// An enum or UINT field of the device block, 4 bytes (asserted above).
static ULONG DiagWord(void const* Value)
{
    return ReadULongNoFence((ULONG const*)Value);
}

// Tier 2. The caller proved that Device is the block of the device object that owns this image.
static void DiagReadDevice(BC250_DEVICE* Device, BC250_DIAG_SNAPSHOT* Snapshot)
{
    BC250_DIAG_ADAPTER* a = &Snapshot->Adapter;
    BC250_DIAG_DISPLAY* d = &Snapshot->Display;

    a->PciId = DiagULong(&Device->PciId);
    a->WddmLevel = DiagULong(&Device->WddmLevel);
    a->WddmLevelSource = DiagULong(&Device->WddmLevelSource);
    a->Started = DiagFlag(&Device->Started);
    a->StopDone = DiagFlag(&Device->StopDone);
    a->FullWddm = DiagFlag(&Device->FullWddm);
    a->StopUnconfirmed = DiagFlag(&Device->GpuStopUnconfirmed);
    a->PowerPhase = DiagLong(&Device->RetainedPowerPhase);
    a->DownState = DiagWord(&Device->RetainedDownState);
    a->DownFailed = DiagULong(&Device->RetainedDownFailed);
    a->InterruptCount = DiagLong(&Device->InterruptCount);

    d->DisplayStart = DiagULong(&Device->DisplayStart);
    d->SourceVisible = DiagFlag(&Device->SourceVisible);
    d->StartHold = DiagLong(&Device->StartVisibilityPending) != 0 ? 1u : 0u;
    d->ModeActive = DiagFlag(&Device->ModeActive);
    d->PresentSeen = DiagFlag(&Device->PresentSeen);
    d->CommitSeen = DiagFlag(&Device->CommitSeen);
    d->Blanked = DiagFlag(&Device->DcnBlanked);
    d->Diverged = DiagFlag(&Device->DcnDiverged);
    d->FlipEnabled = DiagFlag(&Device->VidPnFlipEnabled);
    d->InheritedValid = DiagFlag(&Device->InheritedSignalValid);
    d->RuntimeValid = DiagLong(&Device->RuntimePostValid) != 0 ? 1u : 0u;
    d->RuntimeChanged = DiagLong(&Device->RuntimeDisplayChanged) != 0 ? 1u : 0u;
    d->ConnectorEnabled = ConnectorIsEnabled(Device) ? 1u : 0u;
    // The firmware mode without PhysicAddress, TargetId and AcpiId: an address is out of the box (the design,
    // "What the box leaves out").
    d->PostWidth = DiagWord(&Device->Post.Width);
    d->PostHeight = DiagWord(&Device->Post.Height);
    d->PostPitch = DiagWord(&Device->Post.Pitch);
    d->PostFormat = DiagWord(&Device->Post.ColorFormat);
    d->CommittedFormat = DiagULong(&Device->CommittedSourceFormat);
    d->CommittedWidth = DiagULong(&Device->CommittedSourceWidth);
    d->CommittedHeight = DiagULong(&Device->CommittedSourceHeight);
    d->VisibilityCalls = DiagLong(&Device->VisibilityCalls);
    d->FlipsHardware = DiagLong(&Device->DcnFlipsHardware);
    d->FlipRefused = DiagLong(&Device->DcnFlipRefused);
    d->LockTimeouts = DiagLong(&Device->DcnLockTimeouts);
    d->VsyncTicks = DiagLong(&Device->DcnVsyncTicks);
}

// Tiers 1 and 2 for one call. Tier 2 needs three things: a handle, a device object that owns this image, and a
// block that names that device object. The owner identity is compared and never dereferenced; a device object
// that the driver refused (another adapter, a second device) gets its AddDevice record and nothing of the owner's.
static void DiagSnapshot(PDEVICE_OBJECT PhysicalDeviceObject, HANDLE Adapter, ULONG Call,
                         BC250_DIAG_SNAPSHOT* Snapshot)
{
    BC250_DEVICE* device = (BC250_DEVICE*)Adapter;

    RtlZeroMemory(Snapshot, sizeof(*Snapshot));
    Snapshot->KmdVersion = BC250_KMD_VERSION;
    Snapshot->InterfaceVersion = DXGKDDI_INTERFACE_VERSION;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    Snapshot->Flavour = 1;
#endif
    Snapshot->Call = Call;
    if (PhysicalDeviceObject == NULL) Snapshot->Flags |= BC250_DIAG_FLAG_PDO_NULL;
    if (device == NULL) Snapshot->Flags |= BC250_DIAG_FLAG_HADAPTER_NULL;
    Snapshot->Owner = AdapterOwnerIs(PhysicalDeviceObject) ? BC250_DIAG_OWNER_CURRENT : BC250_DIAG_OWNER_NONE;
    GuardAddRecordView(PhysicalDeviceObject, &Snapshot->Add);
    if (Snapshot->Owner == BC250_DIAG_OWNER_CURRENT) {
        Snapshot->LastStage = (ULONG)GuardLastStage();
        GuardStartRecordView(&Snapshot->Start);
    }
    if (device == NULL) return;
    if (Snapshot->Owner == BC250_DIAG_OWNER_CURRENT && device->PhysicalDeviceObject == PhysicalDeviceObject) {
        Snapshot->HaveAdapter = 1;
        DiagReadDevice(device, Snapshot);
    } else {
        Snapshot->Flags |= BC250_DIAG_FLAG_HADAPTER_UNUSED;
    }
}

NTSTATUS Bc250CollectDiagnosticInfo(_In_ const PDEVICE_OBJECT PhysicalDeviceObject,
                                     _Inout_ DXGKARG_COLLECTDIAGNOSTICINFO* Args)
{
    BC250_DIAG_SNAPSHOT snapshot;
    ULONG call, out = 0;
    NTSTATUS status;

    if (Args == NULL) return STATUS_INVALID_PARAMETER;
    call = (ULONG)InterlockedIncrement(&g_DiagCalls);
    DiagSnapshot(PhysicalDeviceObject, Args->hAdapter, call, &snapshot);
    // pReserved is never read and never written (ns page: NULL for every type without extended information).
    status = (NTSTATUS)Bc250DiagBuild(&snapshot, (ULONG)Args->Type, Args->pBuffer, Args->BufferSizeIn, &out,
                                      Args->BucketingString, Args->DescriptionString);
    Args->BufferSizeOut = out;
    // What dxgkrnl and the HLK job send is not in a page on this PC: the first calls of a load say it.
    if (call <= BC250_DIAG_LOG_CALLS)
        GuardLog("diag: #%lu type %lu in %lu hadapter %s out %lu -> 0x%08lX %s", call, (ULONG)Args->Type,
                 (ULONG)Args->BufferSizeIn, Args->hAdapter ? "set" : "null", out, (ULONG)status,
                 Args->BucketingString);
    return status;
}
