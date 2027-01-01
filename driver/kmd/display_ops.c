/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "bc250kmd.h"
#include "display_ops.h"
#include "display_rotation.h"
#if defined(AMDGPU_WDDM_PHOENIX_KMD)
#include "phoenix_kmd.h"
#include "phoenix_dcn314.h"
#endif

/* ---- Common fail-closed / no-op display ops ------------------------------------------------------------- */

static NTSTATUS DisplayOpsFlipUnsupported(_Inout_ BC250_DEVICE* Device, _In_ const BC250_FLIP_REQ* Req,
                                          _Out_opt_ ULONGLONG* PhysicalOut, _Out_ BOOLEAN* Wrote)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Req);
    if (PhysicalOut != NULL) *PhysicalOut = 0;
    *Wrote = FALSE;
    return STATUS_NOT_SUPPORTED;
}

static ULONG DisplayOpsImmediateUnsupported(_Inout_ BC250_DEVICE* Device, ULONGLONG CardAddress, ULONGLONG Physical,
                                            LONGLONG ProgramStartQpc, LONGLONG ProgramEndQpc,
                                            _In_ volatile LONG* Generation, ULONG ExpectedGeneration, ULONG Flags)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(CardAddress);
    UNREFERENCED_PARAMETER(Physical);
    UNREFERENCED_PARAMETER(ProgramStartQpc);
    UNREFERENCED_PARAMETER(ProgramEndQpc);
    UNREFERENCED_PARAMETER(Generation);
    UNREFERENCED_PARAMETER(ExpectedGeneration);
    UNREFERENCED_PARAMETER(Flags);
    return BC250_DCN_IMMEDIATE_READ_FAILED;
}

static NTSTATUS DisplayOpsVisibilityUnsupported(_Inout_ BC250_DEVICE* Device, BOOLEAN Visible, BOOLEAN OsRequest,
                                                _Out_opt_ BOOLEAN* Touched)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Visible);
    UNREFERENCED_PARAMETER(OsRequest);
    if (Touched != NULL) *Touched = FALSE;
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS DisplayOpsBridgeUnsupported(_Inout_ BC250_DEVICE* Device, _In_ volatile LONG* Generation,
                                            ULONG ExpectedGeneration, _Out_ BOOLEAN* Wrote,
                                            _Out_ BC250_DCN_WRITER_BRIDGE* Bridge)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Generation);
    UNREFERENCED_PARAMETER(ExpectedGeneration);
    *Wrote = FALSE;
    RtlZeroMemory(Bridge, sizeof(*Bridge));
    return STATUS_NOT_SUPPORTED;
}

static BOOLEAN DisplayOpsNoopExternalConnected(_In_ const BC250_DEVICE* Device, ULONG Children)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Children);
    return FALSE;
}

static void DisplayOpsNoopExternalHpd(_Inout_ BC250_DEVICE* Device, BOOLEAN Enable, ULONG Children)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Enable);
    UNREFERENCED_PARAMETER(Children);
}

static BOOLEAN DisplayOpsNoopOfferTargetModes(_In_ const BC250_DEVICE* Device,
                                              D3DKMDT_HVIDPNTARGETMODESET hSet,
                                              _In_ const DXGK_VIDPNTARGETMODESET_INTERFACE* Set,
                                              _Out_ NTSTATUS* OutStatus)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(hSet);
    UNREFERENCED_PARAMETER(Set);
    *OutStatus = STATUS_SUCCESS;
    return FALSE;
}

static BOOLEAN DisplayOpsNoopMatchRefreshSignal(_In_ const BC250_DEVICE* Device,
                                                _In_ const D3DKMDT_VIDEO_SIGNAL_INFO* Target)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Target);
    return FALSE;
}

static BOOLEAN DisplayOpsNoopRecommendModes(_Inout_ BC250_DEVICE* Device,
                                            _In_ const DXGKARG_RECOMMENDMONITORMODES* Recommend,
                                            _Out_ NTSTATUS* OutStatus)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Recommend);
    *OutStatus = STATUS_SUCCESS;
    return FALSE;
}

static BOOLEAN DisplayOpsNoopUpdateExternalPath(_In_ const BC250_DEVICE* Device,
                                                _In_ const D3DKMDT_VIDPN_PRESENT_PATH* Path,
                                                _Out_ NTSTATUS* OutStatus)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Path);
    *OutStatus = STATUS_SUCCESS;
    return FALSE;
}

static BOOLEAN DisplayOpsNoopQueryEdid(_Inout_ BC250_DEVICE* Device, ULONG ChildUid,
                                       _Inout_ PDXGK_DEVICE_DESCRIPTOR DeviceDescriptor,
                                       _Out_ NTSTATUS* OutStatus)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(ChildUid);
    UNREFERENCED_PARAMETER(DeviceDescriptor);
    *OutStatus = STATUS_MONITOR_NO_DESCRIPTOR;
    return FALSE;
}

/* ---- DCN 2.01 display ops ------------------------------------------------------------------------------ */

static NTSTATUS Dcn201OpsFlip(_Inout_ BC250_DEVICE* Device, _In_ const BC250_FLIP_REQ* Req,
                              _Out_opt_ ULONGLONG* PhysicalOut, _Out_ BOOLEAN* Wrote)
{
    return DcnFlipSourceAddressShaped(Device, Req->CardAddress, Req->Pitch, Req->PlaneFormat,
                                      Req->AllocationBytes, Req->Immediate, Req->Shape,
                                      PhysicalOut, Wrote);
}

static const BC250_DISPLAY_OPS g_NoDisplayOps = {
    DisplayOpsFlipUnsupported,
    DisplayOpsImmediateUnsupported,
    DisplayOpsVisibilityUnsupported,
    DisplayOpsBridgeUnsupported,
    DisplayOpsNoopExternalConnected,
    DisplayOpsNoopExternalHpd,
    DisplayOpsNoopOfferTargetModes,
    DisplayOpsNoopMatchRefreshSignal,
    DisplayOpsNoopRecommendModes,
    DisplayOpsNoopUpdateExternalPath,
    DisplayOpsNoopQueryEdid
};

static const BC250_DISPLAY_OPS g_Dcn201Ops = {
    Dcn201OpsFlip,
    DcnImmediateObserve,
    Dcn201SetVisibilityCore,
    DcnWriterBridge,
    DisplayOpsNoopExternalConnected,
    DisplayOpsNoopExternalHpd,
    DisplayOpsNoopOfferTargetModes,
    DisplayOpsNoopMatchRefreshSignal,
    DisplayOpsNoopRecommendModes,
    DisplayOpsNoopUpdateExternalPath,
    DisplayOpsNoopQueryEdid
};

/* ---- DCN 3.1.4 (Phoenix) display ops ------------------------------------------------------------------- */

#if defined(AMDGPU_WDDM_PHOENIX_KMD)
static NTSTATUS Dcn314OpsFlip(_Inout_ BC250_DEVICE* Device, _In_ const BC250_FLIP_REQ* Req,
                              _Out_opt_ ULONGLONG* PhysicalOut, _Out_ BOOLEAN* Wrote)
{
    return PhoenixDcn314FlipSourceAddressShaped(Device, Req->CardAddress, Req->Pitch, Req->PlaneFormat,
                                                Req->AllocationBytes, Req->Immediate, Req->Shape,
                                                PhysicalOut, Wrote);
}

static NTSTATUS Dcn314OpsSetVisibility(_Inout_ BC250_DEVICE* Device, BOOLEAN Visible, BOOLEAN OsRequest,
                                       _Out_opt_ BOOLEAN* Touched)
{
    if (Touched != NULL) *Touched = FALSE;
    return OsRequest ? PhoenixDcn314SetSourceVisibility(Device, Visible)
                     : PhoenixDcn314SetVisibility(Device, Visible);
}

static BOOLEAN Dcn314OpsExternalConnected(_In_ const BC250_DEVICE* Device, ULONG Children)
{
    return (Children > 1u) ? PhoenixDcn314ExternalConnected(Device) : FALSE;
}

static void Dcn314OpsSetExternalHpd(_Inout_ BC250_DEVICE* Device, BOOLEAN Enable, ULONG Children)
{
    if (Children > 1u) PhoenixDcn314SetExternalHpdIrq(Device, Enable);
}

static BOOLEAN Dcn314OpsOfferTargetModes(_In_ const BC250_DEVICE* Device,
                                         D3DKMDT_HVIDPNTARGETMODESET hSet,
                                         _In_ const DXGK_VIDPNTARGETMODESET_INTERFACE* Set,
                                         _Out_ NTSTATUS* OutStatus)
{
    const ULONG refreshCount = PhoenixDcn314RefreshModeCount(Device);
    NTSTATUS status = STATUS_SUCCESS;
    ULONG idx;

    if (refreshCount <= 1u) {
        *OutStatus = STATUS_SUCCESS;
        return FALSE;
    }
    for (idx = 0u; idx < refreshCount && NT_SUCCESS(status); ++idx) {
        D3DKMDT_VIDPN_TARGET_MODE* mode = NULL;
        status = Set->pfnCreateNewModeInfo(hSet, &mode);
        if (!NT_SUCCESS(status)) break;
        status = PhoenixDcn314GetRefreshSignal(Device, idx, &mode->VideoSignalInfo);
        mode->WireFormatAndPreference.Value = 0;
        mode->WireFormatAndPreference.Preference = (idx == 0u) ? D3DKMDT_MP_PREFERRED : D3DKMDT_MP_NOTPREFERRED;
        mode->WireFormatAndPreference.Rgb = D3DKMDT_BITS_PER_COMPONENT_08;
        if (NT_SUCCESS(status)) status = Set->pfnAddMode(hSet, mode);
        if (!NT_SUCCESS(status)) Set->pfnReleaseModeInfo(hSet, mode);
    }
    *OutStatus = status;
    return TRUE;
}

static BOOLEAN Dcn314OpsMatchRefreshSignal(_In_ const BC250_DEVICE* Device,
                                           _In_ const D3DKMDT_VIDEO_SIGNAL_INFO* Target)
{
    return (PhoenixDcn314RefreshModeCount(Device) > 1u &&
            PhoenixDcn314MatchRefreshSignal(Device, Target)) ? TRUE : FALSE;
}

static NTSTATUS Dcn314AddMonitorMode(_In_ const DXGKARG_RECOMMENDMONITORMODES* Recommend,
                                     _In_ D3DKMDT_MONITOR_SOURCE_MODE* Mode,
                                     BOOLEAN Preferred)
{
    NTSTATUS status;

    Mode->ColorBasis = D3DKMDT_CB_SRGB;
    Mode->ColorCoeffDynamicRanges.FirstChannel = 8;
    Mode->ColorCoeffDynamicRanges.SecondChannel = 8;
    Mode->ColorCoeffDynamicRanges.ThirdChannel = 8;
    Mode->ColorCoeffDynamicRanges.FourthChannel = 8;
    Mode->Origin = D3DKMDT_MCO_DRIVER;
    Mode->Preference = Preferred ? D3DKMDT_MP_PREFERRED : D3DKMDT_MP_NOTPREFERRED;
    status = Recommend->pMonitorSourceModeSetInterface->pfnAddMode(Recommend->hMonitorSourceModeSet, Mode);
    if (!NT_SUCCESS(status)) {
        Recommend->pMonitorSourceModeSetInterface->pfnReleaseModeInfo(Recommend->hMonitorSourceModeSet, Mode);
        if (status == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET) status = STATUS_SUCCESS;
    }
    return status;
}

static NTSTATUS Dcn314RecommendExternalModes(_Inout_ BC250_DEVICE* Device,
                                             _In_ const DXGKARG_RECOMMENDMONITORMODES* Recommend)
{
    const ULONG extCount = PhoenixDcn314QueryExternalModeCount(Device);
    NTSTATUS status = STATUS_SUCCESS;
    ULONG idx;

    for (idx = 0u; idx < extCount && NT_SUCCESS(status); ++idx) {
        D3DKMDT_MONITOR_SOURCE_MODE* mode = NULL;
        status = Recommend->pMonitorSourceModeSetInterface->pfnCreateNewModeInfo(
            Recommend->hMonitorSourceModeSet, &mode);
        if (!NT_SUCCESS(status)) break;
        if (!PhoenixDcn314QueryExternalMode(Device, idx, &mode->VideoSignalInfo, NULL, NULL)) {
            Recommend->pMonitorSourceModeSetInterface->pfnReleaseModeInfo(
                Recommend->hMonitorSourceModeSet, mode);
            continue;
        }
        status = Dcn314AddMonitorMode(Recommend, mode, (idx == 0u) ? TRUE : FALSE);
    }
    return status;
}

static NTSTATUS Dcn314RecommendRefreshModes(_Inout_ BC250_DEVICE* Device,
                                            _In_ const DXGKARG_RECOMMENDMONITORMODES* Recommend,
                                            ULONG RefreshCount)
{
    NTSTATUS status = STATUS_SUCCESS;
    ULONG idx;

    for (idx = 0u; idx < RefreshCount && NT_SUCCESS(status); ++idx) {
        D3DKMDT_MONITOR_SOURCE_MODE* mode = NULL;
        status = Recommend->pMonitorSourceModeSetInterface->pfnCreateNewModeInfo(
            Recommend->hMonitorSourceModeSet, &mode);
        if (!NT_SUCCESS(status)) break;
        status = PhoenixDcn314GetRefreshSignal(Device, idx, &mode->VideoSignalInfo);
        if (!NT_SUCCESS(status)) {
            Recommend->pMonitorSourceModeSetInterface->pfnReleaseModeInfo(
                Recommend->hMonitorSourceModeSet, mode);
            break;
        }
        status = Dcn314AddMonitorMode(Recommend, mode, (idx == 0u) ? TRUE : FALSE);
    }
    return status;
}

static BOOLEAN Dcn314OpsRecommendModes(_Inout_ BC250_DEVICE* Device,
                                       _In_ const DXGKARG_RECOMMENDMONITORMODES* Recommend,
                                       _Out_ NTSTATUS* OutStatus)
{
    ULONG refreshCount;

    if (Recommend->VideoPresentTargetId == (BC250_DISPLAY_FIRST_UID + 1u)) {
        *OutStatus = Dcn314RecommendExternalModes(Device, Recommend);
        return TRUE;
    }
    refreshCount = PhoenixDcn314RefreshModeCount(Device);
    if (refreshCount > 1u) {
        *OutStatus = Dcn314RecommendRefreshModes(Device, Recommend, refreshCount);
        return TRUE;
    }
    *OutStatus = STATUS_SUCCESS;
    return FALSE;
}

static BOOLEAN Dcn314OpsUpdateExternalPath(_In_ const BC250_DEVICE* Device,
                                           _In_ const D3DKMDT_VIDPN_PRESENT_PATH* Path,
                                           _Out_ NTSTATUS* OutStatus)
{
    const D3DKMDT_VIDPN_PRESENT_PATH_SCALING scaling = Path->ContentTransformation.Scaling;
    const BOOLEAN scalingPinned = (scaling != D3DKMDT_VPPS_UNPINNED && scaling != D3DKMDT_VPPS_NOTSPECIFIED &&
                                   scaling != D3DKMDT_VPPS_UNINITIALIZED) ? TRUE : FALSE;

    if (Path->VidPnTargetId != (BC250_DISPLAY_FIRST_UID + 1u)) {
        *OutStatus = STATUS_SUCCESS;
        return FALSE;
    }
    if (Path->VidPnSourceId >= 2u ||
        Path->VisibleFromActiveTLOffset.cx || Path->VisibleFromActiveTLOffset.cy ||
        Path->VisibleFromActiveBROffset.cx || Path->VisibleFromActiveBROffset.cy ||
        Bc250RotationAngle((ULONG)Path->ContentTransformation.Rotation, Device->FullWddm) == BC250_ROTATION_REFUSED ||
        (scalingPinned && scaling != D3DKMDT_VPPS_IDENTITY)) {
        *OutStatus = STATUS_GRAPHICS_PATH_CONTENT_GEOMETRY_TRANSFORMATION_NOT_SUPPORTED;
        return TRUE;
    }
    *OutStatus = STATUS_SUCCESS;
    return TRUE;
}

/* Build a valid 128-byte VESA E-EDID 1.4 base block from the live inherited UEFI GOP geometry so
 * Monitor.sys observes a descriptor when AUX EDID is unavailable. */
static BOOLEAN Dcn314BuildInheritedGopEdid(_In_ ULONG Width, _In_ ULONG Height, _In_ USHORT ProductId,
                                           _Out_writes_bytes_(BC250_EDID_BLOCK) UCHAR* OutEdid)
{
    static const UCHAR kHeader[8] = { 0x00u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x00u };
    static const UCHAR kChroma[10] = { 0xEEu, 0x91u, 0xA3u, 0x54u, 0x4Cu, 0x99u, 0x26u, 0x0Fu, 0x50u, 0x54u };
    static const UCHAR kNameDesc[18] = {
        0x00u, 0x00u, 0x00u, 0xFCu, 0x00u,
        'N', 'a', 'g', 'i', ' ', 'G', 'O', 'P', 0x0Au, 0x20u, 0x20u, 0x20u, 0x20u
    };
    static const UCHAR kRangeDesc[18] = {
        0x00u, 0x00u, 0x00u, 0xFDu, 0x00u,
        0x30u, 0x90u, 0x1Eu, 0xA0u, 0x3Cu, 0x00u, 0x0Au, 0x20u, 0x20u, 0x20u, 0x20u, 0x20u, 0x20u
    };
    const ULONG hBlank = 160u;
    const ULONG vBlank = 38u;
    const ULONG hSyncOff = 48u;
    const ULONG hSyncW = 32u;
    const ULONG vSyncOff = 3u;
    const ULONG vSyncW = 6u;
    ULONGLONG pixClk64;
    ULONG pixClk10k;
    ULONG hCm, vCm, hMm, vMm;
    ULONG sum = 0u;
    ULONG i;

    if (!OutEdid || Width < 640u || Height < 480u || Width > 4095u || Height > 4095u) return FALSE;
    RtlZeroMemory(OutEdid, BC250_EDID_BLOCK);

    RtlCopyMemory(OutEdid + 0, kHeader, sizeof(kHeader));
    OutEdid[8] = 0x38u;
    OutEdid[9] = 0xE9u;
    OutEdid[10] = (UCHAR)(ProductId & 0xFFu);
    OutEdid[11] = (UCHAR)((ProductId >> 8) & 0xFFu);
    OutEdid[12] = 0x01u;
    OutEdid[16] = 0x01u;
    OutEdid[17] = 0x24u;
    OutEdid[18] = 0x01u;
    OutEdid[19] = 0x04u;
    OutEdid[20] = 0xA5u;
    hCm = (Width + 50u) / 100u;
    vCm = (Height + 50u) / 100u;
    if (hCm < 1u) hCm = 1u;
    if (hCm > 255u) hCm = 255u;
    if (vCm < 1u) vCm = 1u;
    if (vCm > 255u) vCm = 255u;
    hMm = hCm * 10u;
    vMm = vCm * 10u;
    OutEdid[21] = (UCHAR)hCm;
    OutEdid[22] = (UCHAR)vCm;
    OutEdid[23] = 0x78u;
    OutEdid[24] = 0x06u;
    RtlCopyMemory(OutEdid + 25, kChroma, sizeof(kChroma));
    for (i = 38u; i < 54u; ++i) OutEdid[i] = 0x01u;

    pixClk64 = ((ULONGLONG)(Width + hBlank) * (ULONGLONG)(Height + vBlank) * 60ull + 5000ull) / 10000ull;
    if (pixClk64 < 1ull) pixClk64 = 1ull;
    if (pixClk64 > 65535ull) pixClk64 = 65535ull;
    pixClk10k = (ULONG)pixClk64;

    OutEdid[54] = (UCHAR)(pixClk10k & 0xFFu);
    OutEdid[55] = (UCHAR)((pixClk10k >> 8) & 0xFFu);
    OutEdid[56] = (UCHAR)(Width & 0xFFu);
    OutEdid[57] = (UCHAR)(hBlank & 0xFFu);
    OutEdid[58] = (UCHAR)(((Width >> 4) & 0xF0u) | ((hBlank >> 8) & 0x0Fu));
    OutEdid[59] = (UCHAR)(Height & 0xFFu);
    OutEdid[60] = (UCHAR)(vBlank & 0xFFu);
    OutEdid[61] = (UCHAR)(((Height >> 4) & 0xF0u) | ((vBlank >> 8) & 0x0Fu));
    OutEdid[62] = (UCHAR)(hSyncOff & 0xFFu);
    OutEdid[63] = (UCHAR)(hSyncW & 0xFFu);
    OutEdid[64] = (UCHAR)(((vSyncOff & 0x0Fu) << 4) | (vSyncW & 0x0Fu));
    OutEdid[65] = (UCHAR)((((hSyncOff >> 8) & 0x03u) << 6) | (((hSyncW >> 8) & 0x03u) << 4) |
                          (((vSyncOff >> 4) & 0x03u) << 2) | ((vSyncW >> 4) & 0x03u));
    OutEdid[66] = (UCHAR)(hMm & 0xFFu);
    OutEdid[67] = (UCHAR)(vMm & 0xFFu);
    OutEdid[68] = (UCHAR)(((hMm >> 4) & 0xF0u) | ((vMm >> 8) & 0x0Fu));
    OutEdid[71] = 0x1Eu;

    RtlCopyMemory(OutEdid + 72, kNameDesc, sizeof(kNameDesc));
    RtlCopyMemory(OutEdid + 90, kRangeDesc, sizeof(kRangeDesc));
    OutEdid[111] = 0x10u;

    for (i = 0u; i < BC250_EDID_BLOCK - 1u; ++i) sum += (ULONG)OutEdid[i];
    OutEdid[BC250_EDID_BLOCK - 1u] = (UCHAR)((0x100u - (sum & 0xFFu)) & 0xFFu);
    return TRUE;
}

static BOOLEAN Dcn314OpsQueryEdid(_Inout_ BC250_DEVICE* Device, ULONG ChildUid,
                                  _Inout_ PDXGK_DEVICE_DESCRIPTOR DeviceDescriptor,
                                  _Out_ NTSTATUS* OutStatus)
{
    UCHAR gopEdid[BC250_EDID_BLOCK];
    ULONG offset = DeviceDescriptor->DescriptorOffset;
    ULONG length = DeviceDescriptor->DescriptorLength;
    NTSTATUS edidStatus;

    if (!PhoenixKmdIsLiveWddm(Device) || Device->DisplayStart != BC250_DISPLAY_START_INHERITED) {
        *OutStatus = STATUS_MONITOR_NO_DESCRIPTOR;
        return FALSE;
    }
    if (!DeviceDescriptor->DescriptorBuffer || !length) {
        *OutStatus = STATUS_INVALID_PARAMETER;
        return TRUE;
    }
    edidStatus = PhoenixDcn314QueryEdid(Device, ChildUid, offset,
                                        (PUCHAR)DeviceDescriptor->DescriptorBuffer, length);
    if (edidStatus != STATUS_MONITOR_NO_DESCRIPTOR) {
        *OutStatus = edidStatus;
        return TRUE;
    }
    if (ChildUid != BC250_DISPLAY_FIRST_UID) {
        *OutStatus = STATUS_MONITOR_NO_DESCRIPTOR;
        return TRUE;
    }
    if (offset >= BC250_EDID_BLOCK) {
        *OutStatus = STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA;
        return TRUE;
    }
    if (Dcn314BuildInheritedGopEdid(Device->Post.Width, Device->Post.Height,
                                    (USHORT)(Device->PciId & 0xFFFFu), gopEdid)) {
        ULONG copy = min(length, BC250_EDID_BLOCK - offset);
        RtlCopyMemory(DeviceDescriptor->DescriptorBuffer, gopEdid + offset, copy);
        if (copy < length) RtlZeroMemory((PUCHAR)DeviceDescriptor->DescriptorBuffer + copy, length - copy);
        GuardLog("edid: phoenix gop edid served %ux%u off=%lu len=%lu",
                 Device->Post.Width, Device->Post.Height, offset, length);
        *OutStatus = STATUS_SUCCESS;
        return TRUE;
    }
    *OutStatus = STATUS_MONITOR_NO_DESCRIPTOR;
    return FALSE;
}

static const BC250_DISPLAY_OPS g_Dcn314Ops = {
    Dcn314OpsFlip,
    PhoenixDcn314ImmediateObserve,
    Dcn314OpsSetVisibility,
    PhoenixDcn314WriterBridge,
    Dcn314OpsExternalConnected,
    Dcn314OpsSetExternalHpd,
    Dcn314OpsOfferTargetModes,
    Dcn314OpsMatchRefreshSignal,
    Dcn314OpsRecommendModes,
    Dcn314OpsUpdateExternalPath,
    Dcn314OpsQueryEdid
};
#endif

const BC250_DISPLAY_OPS* Bc250DisplayOpsOf(_In_opt_ const BC250_DEVICE* Device)
{
    if (Device == NULL) return &g_NoDisplayOps;
    if (Device->DisplayBackend == BC250_DISPLAY_BACKEND_DCN_2_01) return &g_Dcn201Ops;
#if defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (Bc250DisplayBackendIsPhoenix(Device->DisplayBackend)) return &g_Dcn314Ops;
#endif
    return &g_NoDisplayOps;
}
