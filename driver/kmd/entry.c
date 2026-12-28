/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// DriverEntry: the gate of ADR 0008 point 1. One binary, two DDI tables.
//
//   EnableFullWddm, a REG_DWORD setting of the driver state catalog (driver/state/catalog.json)
//     0 = the display-only table of M3, DxgkInitializeDisplayOnlyDriver. An absent value reads as 0 too
//         (wddm.c WddmGateOpen), so a store without its defaults falls back to this table.
//     1 = the full WDDM table of M7 stage A, DxgkInitialize (wddm.c), for this load only: GuardConsumeSetting
//         writes 0 back before the table is handed over.
//     2 = the full table at every load. The package writes 2, the catalog's factory value
//         (Parameters\DefaultsV2 in bc250kmd.inf).
//
// The gate is read before anything else is done with the driver object, so that at 0 not a line of M7's code runs.
// Both paths are counted by the same start budget (guard.c), because both can cost a boot.
#include "bc250kmd.h"

DRIVER_INITIALIZE DriverEntry;

// The display-only table, unchanged since M3. `Version` is a run-time value and stays at the display-only model's
// baseline; it is not the DXGKDDI_INTERFACE_VERSION the binary is compiled at (bc250kmd.h says why they differ).
static NTSTATUS InitializeDisplayOnly(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    KMDDOD_INITIALIZATION_DATA data;
    NTSTATUS status;

    RtlZeroMemory(&data, sizeof(data));
    data.Version = DXGKDDI_INTERFACE_VERSION_WIN8;      // the display-only model's baseline; nothing newer is used

    data.DxgkDdiAddDevice = Bc250AddDevice;
    data.DxgkDdiStartDevice = Bc250StartDevice;
    data.DxgkDdiStopDevice = Bc250StopDevice;
    data.DxgkDdiRemoveDevice = Bc250RemoveDevice;
    data.DxgkDdiResetDevice = Bc250ResetDevice;
    data.DxgkDdiDispatchIoRequest = Bc250DispatchIoRequest;
    data.DxgkDdiInterruptRoutine = Bc250InterruptRoutine;
    data.DxgkDdiDpcRoutine = Bc250DpcRoutine;
    data.DxgkDdiQueryChildRelations = Bc250QueryChildRelations;
    data.DxgkDdiQueryChildStatus = Bc250QueryChildStatus;
    data.DxgkDdiQueryDeviceDescriptor = Bc250QueryDeviceDescriptor;
    // WDDM 1.2, so inside the WIN8 baseline this table declares. It keeps the default container ID and takes the
    // port ID of the child for the ELD of the DP audio endpoint (pnp.c).
    data.DxgkDdiGetChildContainerId = Bc250GetChildContainerId;
    data.DxgkDdiSetPowerState = Bc250SetPowerState;
    data.DxgkDdiUnload = Bc250Unload;
    data.DxgkDdiStopDeviceAndReleasePostDisplayOwnership = Bc250StopDeviceAndReleasePostDisplayOwnership;

    data.DxgkDdiQueryAdapterInfo = Bc250QueryAdapterInfo;
    data.DxgkDdiSetPointerPosition = Bc250SetPointerPosition;
    data.DxgkDdiSetPointerShape = Bc250SetPointerShape;
    data.DxgkDdiEscape = Bc250Escape;
    data.DxgkDdiIsSupportedVidPn = Bc250IsSupportedVidPn;
    data.DxgkDdiRecommendFunctionalVidPn = Bc250RecommendFunctionalVidPn;
    data.DxgkDdiEnumVidPnCofuncModality = Bc250EnumVidPnCofuncModality;
    data.DxgkDdiSetVidPnSourceVisibility = Bc250SetVidPnSourceVisibility;
    data.DxgkDdiCommitVidPn = Bc250CommitVidPn;
    data.DxgkDdiUpdateActiveVidPnPresentPath = Bc250UpdateActiveVidPnPresentPath;
    data.DxgkDdiRecommendMonitorModes = Bc250RecommendMonitorModes;
    data.DxgkDdiQueryVidPnHWCapability = Bc250QueryVidPnHWCapability;
    data.DxgkDdiPresentDisplayOnly = Bc250PresentDisplayOnly;
    data.DxgkDdiSystemDisplayEnable = Bc250SystemDisplayEnable;
    data.DxgkDdiSystemDisplayWrite = Bc250SystemDisplayWrite;
    ACCESS_HOOK_ENTRIES(data);

    status = DxgkInitializeDisplayOnlyDriver(DriverObject, RegistryPath, &data);
    if (!NT_SUCCESS(status)) GuardLog("DxgkInitializeDisplayOnlyDriver failed 0x%08X", status);
    return status;
}

// M7 stage A: the same 28 pointers plus what a full miniport may not leave out (wddm.c builds the table).
static NTSTATUS InitializeFullWddm(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    DRIVER_INITIALIZATION_DATA data;
    NTSTATUS status;

    WddmBuildTable(&data);
    status = DxgkInitialize(DriverObject, RegistryPath, &data);
    if (!NT_SUCCESS(status)) GuardLog("DxgkInitialize failed 0x%08X", status);
    return status;
}

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    NTSTATUS status;

#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    AccessRecordInit();     // access_record.c: before anything that can map a device
#endif
    status = GuardInit(DriverObject);
    if (!NT_SUCCESS(status)) return status;
    status = PspDriverInit(DriverObject);
    if (!NT_SUCCESS(status)) {
        GuardLog("psp: image directory unavailable 0x%08X", status);
        GuardCleanup();
        return status;
    }
    PagingJournalInit();
    HangDetectorDriverInit();
    FanDriverInit();
    InteropDriverInit();    // \Callback\PowerState: a clean restart ends the GPU DWM session (BD-059)
    GuardStage(StageDriverEntry);
    GuardReadHardwarePointer(DriverObject);        // read only, taken by DcnCursorPrepare at StartDevice
    GuardReadDesktopKillSwitch(DriverObject);      // BD-296: read only, taken by WddmStart (GDI capability, MPO gate)
    GuardReadDesktopDxvk(DriverObject);            // BD-223: read only, taken by WddmStart (MPO desktop gate)
    GuardReadLargePagesSmallCarveout(DriverObject); // read only, taken by WddmStart (the VRAM segment layout)
    GuardReadSystemPages64K(DriverObject);         // read only, taken by WddmStart (64 KiB host page switches)
    GuardReadDpmGovernorMode(DriverObject);        // read only, taken by DpmStart (coupled Q10 state-space governor)
    // BD-167: the flavour line is also the marker tools/quality/flavour_gate.py finds in the SYS.
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    GuardLog("kmd: BD-167 flavour lab (raw diagnostic escapes, test signing + LabDiagnostics)");
    GuardLabReadPagingRingStart(DriverObject);     // BD-235 experiment: read only, consumed at StartDevice
    GuardLabReadGdiHwAccel(DriverObject);          // GDI swap arm: read only, latched at WddmStart
    GuardLabReadScaledPlane(DriverObject);         // BD-223 scaled plane arm: read only, latched at WddmStart
    GuardLabReadPowerDownFault(DriverObject);      // BD-293 arm: read only, taken by the next retained way down
    GuardLabReadQueueReset(DriverObject);          // stage 2 of the hang recovery: read only (queue-reset.md)
    GuardLabReadCpuRevertFault(DriverObject);      // BD-295 arm: read only, taken by CpuStop and the next start
    GuardLabReadEngineHang(DriverObject);          // queue-reset.md rows Q3/Q5/Q6: read only, one submit per node
    GuardLabReadComposeWindows(DriverObject);
    GuardLabReadSharedV1Local(DriverObject);        // local first for shared v1 and plain v2/v3 surfaces, off by default
    GuardLabReadCpuVisibleOnDemand(DriverObject);  // BD-210 G1 A/B: read only, latched at WddmStart
    GuardLabReadAllocLog(DriverObject);            // BD-352 attribution: read only, one line per large create
    GuardLabReadAccessRecord(DriverObject);        // access_record.c: read only, before the first AddDevice
    GuardLabReadPhoenixVcn(DriverObject);          // Phoenix VCN 4.0.2 bring-up gate: read only, Parameters\EnableVcn
#else
    GuardLog("kmd: BD-167 flavour release (no raw diagnostic escapes)");
#endif

    status = WddmGateOpen() ? InitializeFullWddm(DriverObject, RegistryPath)
                            : InitializeDisplayOnly(DriverObject, RegistryPath);
    if (!NT_SUCCESS(status)) {
        HangDetectorDriverUnload();
        InteropDriverUnload();
        FanDriverUnload();
        PspDriverCleanup();
        GuardCleanup();
    }
    return status;
}
