/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/kmd/display_phoenix_multipath.h - Phoenix DCN 3.1.4 multi-path VidPN
 * support (eDP target 0x100 + external DP/USB-C target 0x101), included by
 * display_inherited_vidpn.h in lab Phoenix KMD builds.
 *
 * Keeps Pipe 0 (eDP) untouched during every external bring-up, failure,
 * rollback, and deterministic single-screen return. Distinguishes omitted
 * partial targets from explicit off and complete topology commits, carries
 * the exact validated external timing into commit, detaches OTG0 before
 * reusing Source 0 for external-only display, and propagates every error.
 */
#if defined(AMDGPU_WDDM_PHOENIX_KMD)

typedef enum _BC250_PHX_TARGET_ACTION {
    PhxTargetOmitted = 0,
    PhxTargetExplicitOff = 1,
    PhxTargetCommit = 2
} BC250_PHX_TARGET_ACTION;

typedef struct _BC250_PHX_VIDPN_REQ {
    D3DKMDT_HVIDPN Handle;
    const DXGKARG_ENUMVIDPNCOFUNCMODALITY* Enum;
    const BC250_PATH_INPUT* Inputs;
    ULONG InputCount;
    ULONG DefaultFlags;
    BC250_PATH_RESULT* Results;
    BOOLEAN Commit;
} BC250_PHX_VIDPN_REQ;

typedef struct _BC250_PHX_PATH_INFO {
    ULONG SourceId;
    D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId;
    D3DKMDT_VIDPN_PRESENT_PATH PathCopy;
    D3DKMDT_VIDPN_SOURCE_MODE SourceMode;
    D3DKMDT_VIDEO_SIGNAL_INFO TargetSig;
    PHX_EXT_LINK_TIMING ExtTiming;
    BOOLEAN HasExtTiming;
    BOOLEAN SourcePinned;
    BOOLEAN TargetPinned;
    BOOLEAN IsExternal;
} BC250_PHX_PATH_INFO;

static BOOLEAN PhxExtSignalMatches(_In_ const D3DKMDT_VIDEO_SIGNAL_INFO* A,
                                   _In_ const D3DKMDT_VIDEO_SIGNAL_INFO* B)
{
    if (A->ActiveSize.cx != B->ActiveSize.cx || A->ActiveSize.cy != B->ActiveSize.cy) {
        return FALSE;
    }
    if (B->TotalSize.cx != 0u && B->TotalSize.cy != 0u &&
        (A->TotalSize.cx != B->TotalSize.cx || A->TotalSize.cy != B->TotalSize.cy)) {
        return FALSE;
    }
    if (B->PixelRate != 0u && A->PixelRate != B->PixelRate) {
        return FALSE;
    }
    return TRUE;
}

static BOOLEAN PhxExtFindMatchingMode(_In_ const BC250_DEVICE* Device,
                                      ULONG Width,
                                      ULONG Height,
                                      _In_opt_ const D3DKMDT_VIDEO_SIGNAL_INFO* TargetSig,
                                      _Out_opt_ D3DKMDT_VIDEO_SIGNAL_INFO* OutSig)
{
    const ULONG count = PhoenixDcn314QueryExternalModeCount(Device);
    ULONG i;
    for (i = 0u; i < count; i++) {
        D3DKMDT_VIDEO_SIGNAL_INFO sig;
        ULONG w = 0u, h = 0u;
        if (!PhoenixDcn314QueryExternalMode(Device, i, &sig, &w, &h)) continue;
        if (Width != 0u && (w != Width || h != Height)) continue;
        if (TargetSig != NULL && !PhxExtSignalMatches(&sig, TargetSig)) continue;
        if (OutSig != NULL) *OutSig = sig;
        return TRUE;
    }
    return FALSE;
}

static BOOLEAN PhxExtSourceModeValid(_In_ const BC250_DEVICE* Device,
                                     _In_ const D3DKMDT_VIDPN_SOURCE_MODE* Mode,
                                     _In_opt_ const D3DKMDT_VIDEO_SIGNAL_INFO* TargetSig)
{
    ULONG w, h, reqPitch;
    if (Mode->Type != D3DKMDT_RMT_GRAPHICS) return FALSE;
    w = (ULONG)Mode->Format.Graphics.PrimSurfSize.cx;
    h = (ULONG)Mode->Format.Graphics.PrimSurfSize.cy;
    if (w == 0u || h == 0u ||
        Mode->Format.Graphics.VisibleRegionSize.cx != w ||
        Mode->Format.Graphics.VisibleRegionSize.cy != h) {
        return FALSE;
    }
    if (Mode->Format.Graphics.PixelFormat != D3DDDIFMT_A8R8G8B8 &&
        Mode->Format.Graphics.PixelFormat != D3DDDIFMT_X8R8G8B8) {
        return FALSE;
    }
    reqPitch = DcnPrimaryPitch(w);
    if (Mode->Format.Graphics.Stride != reqPitch && Mode->Format.Graphics.Stride != w * 4u) {
        return FALSE;
    }
    return PhxExtFindMatchingMode(Device, w, h, TargetSig, NULL);
}

static BOOLEAN PhxExtModeSizeSeenBefore(_In_ const BC250_DEVICE* Device,
                                        ULONG Index,
                                        ULONG Width,
                                        ULONG Height)
{
    ULONG j;
    for (j = 0u; j < Index; j++) {
        D3DKMDT_VIDEO_SIGNAL_INFO prevSig;
        ULONG pw = 0u, ph = 0u;
        if (PhoenixDcn314QueryExternalMode(Device, j, &prevSig, &pw, &ph) && pw == Width && ph == Height) {
            return TRUE;
        }
    }
    return FALSE;
}

typedef struct _BC250_PHX_EXT_MODE_FILTER {
    ULONG Width;
    ULONG Height;
    BOOLEAN IsTarget;
} BC250_PHX_EXT_MODE_FILTER;

static BOOLEAN PhxExtQueryFilteredMode(_In_ const BC250_DEVICE* Device,
                                       ULONG Index,
                                       _In_ const BC250_PHX_EXT_MODE_FILTER* Filter,
                                       _Out_ D3DKMDT_VIDEO_SIGNAL_INFO* OutSig,
                                       _Out_ ULONG* OutWidth,
                                       _Out_ ULONG* OutHeight)
{
    if (!PhoenixDcn314QueryExternalMode(Device, Index, OutSig, OutWidth, OutHeight)) return FALSE;
    if (!Filter->IsTarget && (*OutWidth == 0u || *OutHeight == 0u)) return FALSE;
    if (Filter->Width != 0u && (*OutWidth != Filter->Width || *OutHeight != Filter->Height)) return FALSE;
    if (!Filter->IsTarget && PhxExtModeSizeSeenBefore(Device, Index, *OutWidth, *OutHeight)) return FALSE;
    return TRUE;
}

static NTSTATUS PhxExtAddSourceMode(_In_ D3DKMDT_HVIDPNSOURCEMODESET hSet,
                                    _In_ const DXGK_VIDPNSOURCEMODESET_INTERFACE* Set,
                                    ULONG Width,
                                    ULONG Height,
                                    _Inout_ ULONG* Offered)
{
    D3DKMDT_VIDPN_SOURCE_MODE* mode = NULL;
    NTSTATUS status = Set->pfnCreateNewModeInfo(hSet, &mode);
    if (!NT_SUCCESS(status)) return status;
    mode->Type = D3DKMDT_RMT_GRAPHICS;
    mode->Format.Graphics.PrimSurfSize.cx = Width;
    mode->Format.Graphics.PrimSurfSize.cy = Height;
    mode->Format.Graphics.VisibleRegionSize = mode->Format.Graphics.PrimSurfSize;
    mode->Format.Graphics.Stride = DcnPrimaryPitch(Width);
    mode->Format.Graphics.PixelFormat = D3DDDIFMT_A8R8G8B8;
    mode->Format.Graphics.ColorBasis = D3DKMDT_CB_SCRGB;
    mode->Format.Graphics.PixelValueAccessMode = D3DKMDT_PVAM_DIRECT;
    status = Set->pfnAddMode(hSet, mode);
    if (status == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET) {
        Set->pfnReleaseModeInfo(hSet, mode);
        return STATUS_SUCCESS;
    }
    if (!NT_SUCCESS(status)) {
        Set->pfnReleaseModeInfo(hSet, mode);
        return status;
    }
    (*Offered)++;
    return STATUS_SUCCESS;
}

static NTSTATUS PhxExtAddTargetMode(_In_ D3DKMDT_HVIDPNTARGETMODESET hSet,
                                    _In_ const DXGK_VIDPNTARGETMODESET_INTERFACE* Set,
                                    _In_ const D3DKMDT_VIDEO_SIGNAL_INFO* Sig,
                                    _Inout_ ULONG* Offered)
{
    D3DKMDT_VIDPN_TARGET_MODE* mode = NULL;
    NTSTATUS status = Set->pfnCreateNewModeInfo(hSet, &mode);
    if (!NT_SUCCESS(status)) return status;
    mode->VideoSignalInfo = *Sig;
    mode->WireFormatAndPreference.Value = 0;
    mode->WireFormatAndPreference.Preference = (*Offered == 0u) ? D3DKMDT_MP_PREFERRED : D3DKMDT_MP_NOTPREFERRED;
    mode->WireFormatAndPreference.Rgb = D3DKMDT_BITS_PER_COMPONENT_08;
    status = Set->pfnAddMode(hSet, mode);
    if (status == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET) {
        Set->pfnReleaseModeInfo(hSet, mode);
        return STATUS_SUCCESS;
    }
    if (!NT_SUCCESS(status)) {
        Set->pfnReleaseModeInfo(hSet, mode);
        return status;
    }
    (*Offered)++;
    return STATUS_SUCCESS;
}

static NTSTATUS PhxExtOfferModes(_In_ const BC250_DEVICE* Device,
                                 _In_ const DXGK_VIDPN_INTERFACE* VidPn,
                                 D3DKMDT_HVIDPN hVidPn,
                                 ULONG Id,
                                 _In_ const BC250_PHX_EXT_MODE_FILTER* Filter)
{
    D3DKMDT_HVIDPNSOURCEMODESET hSrcSet = NULL;
    const DXGK_VIDPNSOURCEMODESET_INTERFACE* srcSet = NULL;
    D3DKMDT_HVIDPNTARGETMODESET hTgtSet = NULL;
    const DXGK_VIDPNTARGETMODESET_INTERFACE* tgtSet = NULL;
    const ULONG count = PhoenixDcn314QueryExternalModeCount(Device);
    const NTSTATUS emptyStatus = Filter->IsTarget
                                     ? STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET_MODE
                                     : STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
    ULONG i, offered = 0u;
    NTSTATUS status;

    if (count == 0u) return emptyStatus;
    status = Filter->IsTarget
                 ? VidPn->pfnCreateNewTargetModeSet(hVidPn, (D3DDDI_VIDEO_PRESENT_TARGET_ID)Id, &hTgtSet, &tgtSet)
                 : VidPn->pfnCreateNewSourceModeSet(hVidPn, (D3DDDI_VIDEO_PRESENT_SOURCE_ID)Id, &hSrcSet, &srcSet);
    if (!NT_SUCCESS(status)) return status;

    for (i = 0u; i < count && NT_SUCCESS(status); i++) {
        D3DKMDT_VIDEO_SIGNAL_INFO sig;
        ULONG w = 0u, h = 0u;
        if (!PhxExtQueryFilteredMode(Device, i, Filter, &sig, &w, &h)) continue;
        status = Filter->IsTarget
                     ? PhxExtAddTargetMode(hTgtSet, tgtSet, &sig, &offered)
                     : PhxExtAddSourceMode(hSrcSet, srcSet, w, h, &offered);
    }
    if (NT_SUCCESS(status) && offered == 0u) status = emptyStatus;
    if (NT_SUCCESS(status)) {
        status = Filter->IsTarget
                     ? VidPn->pfnAssignTargetModeSet(hVidPn, (D3DDDI_VIDEO_PRESENT_TARGET_ID)Id, hTgtSet)
                     : VidPn->pfnAssignSourceModeSet(hVidPn, (D3DDDI_VIDEO_PRESENT_SOURCE_ID)Id, hSrcSet);
    }
    if (!NT_SUCCESS(status)) {
        if (Filter->IsTarget) VidPn->pfnReleaseTargetModeSet(hVidPn, hTgtSet);
        else VidPn->pfnReleaseSourceModeSet(hVidPn, hSrcSet);
    }
    return status;
}

static NTSTATUS PhxExtOfferSourceModes(_In_ const BC250_DEVICE* Device,
                                       _In_ const DXGK_VIDPN_INTERFACE* VidPn,
                                       D3DKMDT_HVIDPN hVidPn,
                                       D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId,
                                       ULONG FilterWidth,
                                       ULONG FilterHeight)
{
    BC250_PHX_EXT_MODE_FILTER filter;
    filter.Width = FilterWidth;
    filter.Height = FilterHeight;
    filter.IsTarget = FALSE;
    return PhxExtOfferModes(Device, VidPn, hVidPn, (ULONG)SourceId, &filter);
}

static NTSTATUS PhxExtOfferTargetModes(_In_ const BC250_DEVICE* Device,
                                       _In_ const DXGK_VIDPN_INTERFACE* VidPn,
                                       D3DKMDT_HVIDPN hVidPn,
                                       D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId,
                                       ULONG FilterWidth,
                                       ULONG FilterHeight)
{
    BC250_PHX_EXT_MODE_FILTER filter;
    filter.Width = FilterWidth;
    filter.Height = FilterHeight;
    filter.IsTarget = TRUE;
    return PhxExtOfferModes(Device, VidPn, hVidPn, (ULONG)TargetId, &filter);
}

static NTSTATUS PhxMultiAcquireAndInspect(_In_ const BC250_DEVICE* Device,
                                          _In_ const DXGK_VIDPN_INTERFACE* VidPn,
                                          D3DKMDT_HVIDPN Handle,
                                          _Out_writes_(2) BC250_PHX_PATH_INFO* Infos,
                                          _Out_ ULONG* OutCount)
{
    const DXGK_VIDPNTOPOLOGY_INTERFACE* topo = NULL;
    D3DKMDT_HVIDPNTOPOLOGY hTopo = NULL;
    const D3DKMDT_VIDPN_PRESENT_PATH* cur = NULL;
    SIZE_T numPaths = 0;
    ULONG n = 0u;
    NTSTATUS status;

    *OutCount = 0u;
    RtlZeroMemory(Infos, sizeof(*Infos) * 2u);
    status = VidPn->pfnGetTopology(Handle, &hTopo, &topo);
    if (!NT_SUCCESS(status)) return status;
    status = topo->pfnGetNumPaths(hTopo, &numPaths);
    if (!NT_SUCCESS(status)) return status;
    if (numPaths == 0) return STATUS_SUCCESS;
    if (numPaths > 2u) return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;

    status = topo->pfnAcquireFirstPathInfo(hTopo, &cur);
    while (NT_SUCCESS(status) && cur != NULL) {
        const D3DKMDT_VIDPN_PRESENT_PATH* next = NULL;
        if (n >= 2u || cur->VidPnSourceId >= 2u ||
            !Bc250DisplayHasChild(Device->DisplayBackend, Device->DcnCaps, cur->VidPnTargetId)) {
            topo->pfnReleasePathInfo(hTopo, cur);
            return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
        }
        Infos[n].SourceId = (ULONG)cur->VidPnSourceId;
        Infos[n].TargetId = cur->VidPnTargetId;
        Infos[n].PathCopy = *cur;
        Infos[n].IsExternal = (cur->VidPnTargetId == (BC250_DISPLAY_FIRST_UID + 1u)) ? TRUE : FALSE;
        n++;
        status = topo->pfnAcquireNextPathInfo(hTopo, cur, &next);
        topo->pfnReleasePathInfo(hTopo, cur);
        if (status == STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET) {
            status = STATUS_SUCCESS;
            break;
        }
        cur = next;
    }
    if (!NT_SUCCESS(status) || n == 0u) return NT_SUCCESS(status) ? STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED : status;
    if (n == 2u && Infos[0].TargetId == Infos[1].TargetId) return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    *OutCount = n;
    return STATUS_SUCCESS;
}

static NTSTATUS PhxMultiValidateOne(_In_ const BC250_DEVICE* Device,
                                    _In_ const DXGK_VIDPN_INTERFACE* VidPn,
                                    D3DKMDT_HVIDPN Handle,
                                    _Inout_ BC250_PHX_PATH_INFO* Info)
{
    NTSTATUS status;
    status = SourceModeIsPinned(VidPn, Handle, Info->SourceId, &Info->SourcePinned, &Info->SourceMode);
    if (!NT_SUCCESS(status)) return status;
    status = TargetModeIsPinned(VidPn, Handle, Info->TargetId, &Info->TargetPinned, &Info->TargetSig);
    if (!NT_SUCCESS(status)) return status;

    if (!Info->IsExternal) {
        D3DKMDT_VIDPN_PRESENT_PATH norm = Info->PathCopy;
        D3DKMDT_VIDPN_SOURCE_MODE src = Info->SourceMode;
        D3DKMDT_VIDEO_SIGNAL_INFO tgt = Info->TargetSig;
        norm.VidPnSourceId = 0u;
        if (!Info->SourcePinned) {
            src.Type = D3DKMDT_RMT_GRAPHICS;
            src.Format.Graphics.PrimSurfSize.cx = Device->Post.Width;
            src.Format.Graphics.PrimSurfSize.cy = Device->Post.Height;
            src.Format.Graphics.VisibleRegionSize = src.Format.Graphics.PrimSurfSize;
            src.Format.Graphics.PixelFormat = D3DDDIFMT_A8R8G8B8;
            src.Format.Graphics.Stride = Device->Post.Pitch;
        }
        if (!Info->TargetPinned) tgt = Device->InheritedSignal;
        if (DisplayInheritedModeRefusal(Device, &src, &norm, &tgt) != NULL) {
            return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
        }
        return STATUS_SUCCESS;
    }

    if (!PhoenixDcn314ExternalConnected(Device) || PhoenixDcn314QueryExternalModeCount(Device) == 0u) {
        return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    }
    if (Bc250RotationAngle((ULONG)Info->PathCopy.ContentTransformation.Rotation, Device->FullWddm) == BC250_ROTATION_REFUSED) {
        return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    }
    if (ScalingPinned(Info->PathCopy.ContentTransformation.Scaling) &&
        Info->PathCopy.ContentTransformation.Scaling != D3DKMDT_VPPS_IDENTITY) {
        return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    }
    if (Info->PathCopy.VisibleFromActiveTLOffset.cx || Info->PathCopy.VisibleFromActiveTLOffset.cy ||
        Info->PathCopy.VisibleFromActiveBROffset.cx || Info->PathCopy.VisibleFromActiveBROffset.cy) {
        return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    }
    if (Info->TargetPinned && !PhxExtFindMatchingMode(Device, 0u, 0u, &Info->TargetSig, NULL)) {
        return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    }
    if (Info->SourcePinned &&
        !PhxExtSourceModeValid(Device, &Info->SourceMode, Info->TargetPinned ? &Info->TargetSig : NULL)) {
        return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    }
    if (Info->TargetPinned && Info->SourcePinned) {
        const ULONG w = (ULONG)Info->SourceMode.Format.Graphics.PrimSurfSize.cx;
        const ULONG h = (ULONG)Info->SourceMode.Format.Graphics.PrimSurfSize.cy;
        if (!PhoenixDcn314MatchExternalMode(Device, &Info->TargetSig, w, h, &Info->ExtTiming)) {
            return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
        }
        Info->HasExtTiming = TRUE;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS PhxMultiEnumExternalTargetModes(_In_ const BC250_DEVICE* Device,
                                                _In_ const DXGK_VIDPN_INTERFACE* VidPn,
                                                D3DKMDT_HVIDPN Handle,
                                                _In_ const BC250_PHX_PATH_INFO* Info,
                                                BOOLEAN IsClone)
{
    ULONG reqW = 0u, reqH = 0u;
    if (Info->SourcePinned) {
        reqW = (ULONG)Info->SourceMode.Format.Graphics.PrimSurfSize.cx;
        reqH = (ULONG)Info->SourceMode.Format.Graphics.PrimSurfSize.cy;
    } else if (IsClone) {
        reqW = Device->Post.Width;
        reqH = Device->Post.Height;
    }
    return PhxExtOfferTargetModes(Device, VidPn, Handle, Info->TargetId, reqW, reqH);
}

static BOOLEAN PhxMultiFillPathSupport(_In_ const BC250_DEVICE* Device,
                                       _In_ const DXGKARG_ENUMVIDPNCOFUNCMODALITY* Enum,
                                       _In_ const BC250_PHX_PATH_INFO* Info,
                                       _Inout_ D3DKMDT_VIDPN_PRESENT_PATH* Update)
{
    const D3DKMDT_VIDPN_PRESENT_PATH_SCALING scaling = Info->PathCopy.ContentTransformation.Scaling;
    BOOLEAN changed = FALSE;

    if (!ScalingPinned(scaling) && Enum->EnumPivotType != D3DKMDT_EPT_SCALING) {
        RtlZeroMemory(&Update->ContentTransformation.ScalingSupport,
                      sizeof(Update->ContentTransformation.ScalingSupport));
        if (Info->IsExternal) {
            Update->ContentTransformation.ScalingSupport.Identity = 1;
        } else {
            const ULONG sup = Device->Modeset.InheritedSupport;
            Update->ContentTransformation.ScalingSupport.Identity = !!(sup & BC250_SCALING_BIT(BC250_SCALING_IDENTITY));
            Update->ContentTransformation.ScalingSupport.Centered = !!(sup & BC250_SCALING_BIT(BC250_SCALING_CENTERED));
            Update->ContentTransformation.ScalingSupport.Stretched = !!(sup & BC250_SCALING_BIT(BC250_SCALING_STRETCHED));
            Update->ContentTransformation.ScalingSupport.AspectRatioCenteredMax = !!(sup & BC250_SCALING_BIT(BC250_SCALING_ASPECT));
            Update->ContentTransformation.ScalingSupport.Custom = !!(sup & BC250_SCALING_BIT(BC250_SCALING_CUSTOM));
            if (sup == BC250_SCALING_BIT(BC250_SCALING_CUSTOM)) Update->ContentTransformation.Scaling = D3DKMDT_VPPS_CUSTOM;
        }
        changed = TRUE;
    }
    if (Enum->EnumPivotType != D3DKMDT_EPT_ROTATION) {
        RtlZeroMemory(&Update->ContentTransformation.RotationSupport,
                      sizeof(Update->ContentTransformation.RotationSupport));
        BC250_ROTATION_SUPPORT_FILL(Update->ContentTransformation.RotationSupport, Device->FullWddm);
        changed = TRUE;
    }
    return changed;
}

static NTSTATUS PhxMultiEnumPath(_In_ const BC250_DEVICE* Device,
                                 _In_ const DXGK_VIDPN_INTERFACE* VidPn,
                                 _In_ const BC250_PHX_VIDPN_REQ* Req,
                                 _In_ const BC250_PHX_PATH_INFO* Info,
                                 BOOLEAN IsClone,
                                 _Inout_ ULONG* OfferedSrcMask)
{
    const DXGK_VIDPNTOPOLOGY_INTERFACE* topo = NULL;
    D3DKMDT_HVIDPNTOPOLOGY hTopo = NULL;
    D3DKMDT_VIDPN_PRESENT_PATH update = Info->PathCopy;
    const D3DKMDT_VIDPN_PRESENT_PATH_SCALING scaling = Info->PathCopy.ContentTransformation.Scaling;
    NTSTATUS status;

    if (!Info->SourcePinned && ((*OfferedSrcMask & (1ul << Info->SourceId)) == 0ul) &&
        !(Req->Enum->EnumPivotType == D3DKMDT_EPT_VIDPNSOURCE &&
          Req->Enum->EnumPivot.VidPnSourceId == Info->SourceId)) {
        if (Info->IsExternal && !IsClone) {
            status = PhxExtOfferSourceModes(Device, VidPn, Req->Handle, Info->SourceId,
                                            Info->TargetPinned ? (ULONG)Info->TargetSig.ActiveSize.cx : 0u,
                                            Info->TargetPinned ? (ULONG)Info->TargetSig.ActiveSize.cy : 0u);
        } else {
            status = OfferSourceMode(Device, VidPn, Req->Handle, Info->SourceId,
                                     Info->IsExternal ? D3DKMDT_VPPS_UNPINNED : scaling);
        }
        if (!NT_SUCCESS(status)) return status;
        *OfferedSrcMask |= (1ul << Info->SourceId);
    }
    if (!Info->TargetPinned &&
        !(Req->Enum->EnumPivotType == D3DKMDT_EPT_VIDPNTARGET &&
          Req->Enum->EnumPivot.VidPnTargetId == Info->TargetId)) {
        status = Info->IsExternal
                     ? PhxMultiEnumExternalTargetModes(Device, VidPn, Req->Handle, Info, IsClone)
                     : OfferTargetMode(Device, VidPn, Req->Handle, Info->TargetId);
        if (!NT_SUCCESS(status)) return status;
    }
    if (!PhxMultiFillPathSupport(Device, Req->Enum, Info, &update)) return STATUS_SUCCESS;
    status = VidPn->pfnGetTopology(Req->Handle, &hTopo, &topo);
    if (!NT_SUCCESS(status)) return status;
    return topo->pfnUpdatePathSupportInfo(hTopo, &update);
}

/* Distinguish an omitted target in a partial SetTimings request from an explicit
 * power-off and from a complete-topology commit (Inputs == NULL). Never borrow
 * Paths[0].Flags or Results[0] for an unrequested target. */
static BC250_PHX_TARGET_ACTION PhxMultiResolveTargetAction(_In_ const BC250_PHX_VIDPN_REQ* Req,
                                                           D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId,
                                                           ULONG PathCount,
                                                           _Out_ ULONG* OutFlags,
                                                           _Out_opt_ BC250_PATH_RESULT** OutResult)
{
    ULONG i;
    *OutFlags = 0u;
    if (OutResult != NULL) *OutResult = NULL;

    if (Req->Inputs != NULL) {
        for (i = 0u; i < Req->InputCount; i++) {
            if (Req->Inputs[i].TargetId != TargetId) {
                continue;
            }
            *OutFlags = Req->Inputs[i].Flags;
            if (OutResult != NULL && Req->Results != NULL) {
                *OutResult = &Req->Results[i];
            }
            return ((Req->Inputs[i].Flags & BC250_PATH_ACTIVE) != 0u)
                       ? PhxTargetCommit
                       : PhxTargetExplicitOff;
        }
        return PhxTargetOmitted;
    }

    *OutFlags = Req->DefaultFlags;
    if (OutResult != NULL && Req->Results != NULL && Req->InputCount > 0u &&
        (PathCount == 1u || TargetId == BC250_CHILD_UID)) {
        *OutResult = &Req->Results[0];
    }
    return ((Req->DefaultFlags & BC250_PATH_ACTIVE) != 0u)
               ? PhxTargetCommit
               : PhxTargetExplicitOff;
}

static NTSTATUS PhxMultiDetachPanelOtg(_Inout_ BC250_DEVICE* Device)
{
    const ULONG panelSource = Device->Otg[0].SourceId;
    NTSTATUS status;
    if (!Bc250OtgIsBound(&Device->Otg[0])) {
        return STATUS_SUCCESS;
    }
    status = WddmOtgSetRunningChecked(Device, 0u, FALSE, NULL);
    if (!NT_SUCCESS(status)) return status;
    status = PhoenixDcn314SetVisibility(Device, FALSE);
    if (!NT_SUCCESS(status)) return status;
    status = WddmDetachOtgChecked(Device, 0u, NULL, NULL);
    // Unbound OTG0 uses Source 0's visibility. A detach can take effect even if
    // synchronization reports failure after the callback. Keep the initial
    // Source 0 grant when there has been no change of owner.
    if (panelSource != 0u && !Bc250OtgIsBound(&Device->Otg[0])) {
        Device->SourceVisible = (Device->DisplayLifecycle.TargetVisibleMask & 1ul) != 0u;
    }
    if (!NT_SUCCESS(status)) return status;
    return PhoenixDcn314VsyncReconcile(Device);
}

static void PhxMultiMarkResult(_Inout_opt_ BC250_PATH_RESULT* Res,
                               ULONG Outcome,
                               ULONG Picture,
                               ULONG Pipes,
                               NTSTATUS Status)
{
    if (Res == NULL) return;
    Res->Outcome = Outcome;
    Res->Picture = Picture;
    Res->PrimaryPipes = Pipes;
    Res->Status = Status;
}

/* Tolerate a latched PHX_EXT_STATE_FAULT external teardown only after OTG 1
 * is already unbound, logging once per adapter start so single-screen eDP
 * commits, refresh switches, and empty-topology detaches can proceed. */
static NTSTATUS PhxMultiFinishExternalTeardown(_Inout_ BC250_DEVICE* Device,
                                               NTSTATUS Status,
                                               _In_z_ const char* Context)
{
    if (NT_SUCCESS(Status)) {
        (void)InterlockedCompareExchange(&Device->PhxExtFaultTeardownLogged, 0L, 1L);
        return Status;
    }
    if (Status == STATUS_DEVICE_HARDWARE_ERROR && !Bc250OtgIsBound(&Device->Otg[1])) {
        if (InterlockedCompareExchange(&Device->PhxExtFaultTeardownLogged, 1L, 0L) == 0L) {
            GuardLog("phx-ext: ignoring faulted unbound external teardown in %s (st=0x%08lX)",
                     Context, (ULONG)Status);
        }
        return STATUS_SUCCESS;
    }
    return Status;
}

static NTSTATUS PhxMultiTeardownAllPaths(_Inout_ BC250_DEVICE* Device)
{
    NTSTATUS stExt = PhxMultiFinishExternalTeardown(
        Device, PhoenixDcn314TeardownExternalPath(Device), "teardown-all");
    NTSTATUS stEdp = PhxMultiDetachPanelOtg(Device);
    WddmSourceSetMode(Device, 0u, 0u, 0u);
    WddmSourceSetMode(Device, 1u, 0u, 0u);
    Device->ModeActive = FALSE;
    return NT_SUCCESS(stExt) ? stEdp : stExt;
}

static NTSTATUS PhxMultiHandleEmptyTopology(_Inout_ BC250_DEVICE* Device,
                                            _In_ const BC250_PHX_VIDPN_REQ* Req,
                                            _Out_ BOOLEAN* Supported)
{
    NTSTATUS status = STATUS_SUCCESS;
    ULONG i;

    if (!Req->Commit) {
        *Supported = TRUE;
        return STATUS_SUCCESS;
    }
    status = PhxMultiTeardownAllPaths(Device);
    if (Req->Results != NULL) {
        ULONG outcome = NT_SUCCESS(status) ? BC250_PATH_OFF : BC250_PATH_INCOMPLETE;
        ULONG picture = NT_SUCCESS(status) ? BC250_PATH_PICTURE_OFF : BC250_PATH_PICTURE_UNKNOWN;
        for (i = 0u; i < Req->InputCount; i++) {
            PhxMultiMarkResult(&Req->Results[i], outcome, picture, 0u, status);
        }
    }
    if (NT_SUCCESS(status)) *Supported = TRUE;
    return status;
}

static void PhxMultiRefreshActiveState(_Inout_ BC250_DEVICE* Device)
{
    // A failed synchronization may have prevented the stop callback. A stale
    // running bit cannot restore the panel after a partially written timing.
    const BOOLEAN run0 = Bc250OtgIsRunning(&Device->Otg[0]) && !PhoenixDcn314PanelTimingUnknown(Device);
    const BOOLEAN run1 = Bc250OtgIsRunning(&Device->Otg[1]);
    ULONG activeSrcMask = 0ul;
    ULONG s;

    if (run0 && Device->Otg[0].SourceId < 2u) activeSrcMask |= (1ul << Device->Otg[0].SourceId);
    if (run1 && Device->Otg[1].SourceId < 2u) activeSrcMask |= (1ul << Device->Otg[1].SourceId);
    for (s = 0u; s < 2u; s++) {
        if ((activeSrcMask & (1ul << s)) == 0ul) {
            WddmSourceSetMode(Device, s, 0u, 0u);
        }
    }
    Device->ModeActive = (BOOLEAN)(run0 || run1);
}

static NTSTATUS PhxMultiPanelApplyVisibilityAndVsync(_Inout_ BC250_DEVICE* Device,
                                                     ULONG EdpFlags,
                                                     BOOLEAN WasDetached,
                                                     _Inout_opt_ BC250_PATH_RESULT* EdpRes)
{
    const BOOLEAN commitBlank =
        (BOOLEAN)((EdpFlags & BC250_PATH_BLANK_UNTIL_PLANE) != 0u &&
                  (EdpRes == NULL || EdpRes->Outcome != BC250_PATH_INHERITED) &&
                  Device->DcnWriteEnabled && Device->VidPnFlipEnabled);
    NTSTATUS status;

    if (commitBlank) {
        status = PhoenixDcn314SetVisibility(Device, FALSE);
        if (!NT_SUCCESS(status)) {
            PhxMultiMarkResult(EdpRes, BC250_PATH_INCOMPLETE, BC250_PATH_PICTURE_UNKNOWN, 0u, status);
            return status;
        }
        InterlockedExchange(&Device->CommitBlankPending, 1L);
        if (EdpRes != NULL && EdpRes->Outcome == BC250_PATH_UNCHANGED) {
            EdpRes->Outcome = BC250_PATH_PLANE_PLAN;
            EdpRes->Picture = BC250_PATH_PICTURE_DRIVER;
        }
    } else if (WasDetached && Device->SourceVisible) {
        status = PhoenixDcn314SetVisibility(Device, TRUE);
        if (!NT_SUCCESS(status)) {
            PhxMultiMarkResult(EdpRes, BC250_PATH_INCOMPLETE, BC250_PATH_PICTURE_UNKNOWN, 0u, status);
            return status;
        }
    }
    status = PhoenixDcn314VsyncReconcile(Device);
    if (!NT_SUCCESS(status)) {
        PhxMultiMarkResult(EdpRes, BC250_PATH_INCOMPLETE, BC250_PATH_PICTURE_UNKNOWN, 0u, status);
        return status;
    }
    return STATUS_SUCCESS;
}

// Only an accepted timing write or a changed scaler can invalidate a previously good picture.
// Stop that route before the active-state scan. A running external pipe remains independent.
static NTSTATUS PhxMultiCommitRefresh(_Inout_ BC250_DEVICE* Device,
                                      _In_ const D3DKMDT_VIDEO_SIGNAL_INFO* Target,
                                      _Inout_ BC250_PATH_RESULT* Result)
{
    BOOLEAN written = FALSE;
    NTSTATUS status = PhoenixDcn314CommitRefreshMode(Device, Target, &written);
    if (!NT_SUCCESS(status)) {
        if (written || Result->Outcome != BC250_PATH_UNCHANGED) {
            (void)PhxMultiDetachPanelOtg(Device);
            PhxMultiMarkResult(Result, BC250_PATH_INCOMPLETE, BC250_PATH_PICTURE_UNKNOWN, 0u, status);
        } else {
            PhxMultiMarkResult(Result, BC250_PATH_REFUSED, BC250_PATH_PICTURE_KEPT, 0u, status);
        }
    }
    return status;
}

static NTSTATUS PhxMultiStartPanelOtg(_Inout_ BC250_DEVICE* Device, ULONG SourceId, BOOLEAN Rebind)
{
    if (Rebind) {
        BOOLEAN bound = FALSE;
        NTSTATUS status = Bc250OtgIsBound(&Device->Otg[0]) ? PhxMultiDetachPanelOtg(Device) : STATUS_SUCCESS;
        if (!NT_SUCCESS(status)) return status;
        /* Nothing below may publish a binding this call did not make: the route still carries the old target. The
         * binding and not the status decides, because the synchronization can fail after the binding took effect. */
        status = WddmOtgBindStoppedChecked(Device, 0u, BC250_CHILD_UID, SourceId, &bound);
        if (bound) Device->SourceVisible = (Device->DisplayLifecycle.TargetVisibleMask & (1ul << SourceId)) != 0u;
        if (!NT_SUCCESS(status)) return status;
    }
    return WddmOtgSetRunningChecked(Device, 0u, TRUE, NULL);
}

static NTSTATUS PhxMultiCommitPanelPath(_Inout_ BC250_DEVICE* Device,
                                        _In_ const BC250_PHX_PATH_INFO* Edp,
                                        ULONG EdpFlags,
                                        _Inout_opt_ BC250_PATH_RESULT* EdpRes,
                                        BOOLEAN RevalidateOmittedExt)
{
    const ULONG w = (ULONG)Edp->SourceMode.Format.Graphics.PrimSurfSize.cx;
    const ULONG h = (ULONG)Edp->SourceMode.Format.Graphics.PrimSurfSize.cy;
    const UINT oldVTotal = Device->InheritedSignal.TotalSize.cy;
    const SIZE_T oldPixelRate = Device->InheritedSignal.PixelRate;
    const BOOLEAN needRebind = (BOOLEAN)(!Bc250OtgIsBound(&Device->Otg[0]) ||
                                         Device->Otg[0].SourceId != Edp->SourceId ||
                                         Device->Otg[0].TargetId != BC250_CHILD_UID);
    const BOOLEAN wasDetached = needRebind || !Bc250OtgIsRunning(&Device->Otg[0]);
    NTSTATUS status;
    BC250_PATH_RESULT local = {0};
    BC250_PATH_RESULT* result = EdpRes ? EdpRes : &local;

    status = ModesetCommitResult(Device, w, h, ScalingFromPath(Edp->PathCopy.ContentTransformation.Scaling), result);
    if (!NT_SUCCESS(status)) return status;
    if (PhoenixDcn314IsActive(Device) && PhoenixDcn314RefreshModeCount(Device) > 1u) {
        status = PhxMultiCommitRefresh(Device, &Edp->TargetSig, result);
        if (!NT_SUCCESS(status)) return status;
    }
    if (EdpRes != NULL && (EdpFlags & BC250_PATH_PRESERVE_INHERITED) != 0u &&
        EdpRes->Outcome == BC250_PATH_UNCHANGED) {
        EdpRes->Outcome = BC250_PATH_INHERITED;
    }
    status = PhxMultiStartPanelOtg(Device, Edp->SourceId, needRebind);
    if (!NT_SUCCESS(status)) {
        PhxMultiMarkResult(EdpRes, BC250_PATH_INCOMPLETE, BC250_PATH_PICTURE_UNKNOWN, 0u, status);
        return status;
    }
    Device->CommittedSourceWidth = w;
    Device->CommittedSourceHeight = h;
    Device->CommittedSourceFormat = (ULONG)Edp->SourceMode.Format.Graphics.PixelFormat;
    status = PhxMultiPanelApplyVisibilityAndVsync(Device, EdpFlags, wasDetached, EdpRes);
    if (!NT_SUCCESS(status)) return status;
    WddmSourceSetMode(Device, Edp->SourceId, w, h);
    DisplayRecordRotation(Device, Bc250RotationAngle(Edp->PathCopy.ContentTransformation.Rotation, Device->FullWddm),
                          "phoenix multi commit");
    if (RevalidateOmittedExt &&
        (Device->InheritedSignal.TotalSize.cy != oldVTotal || Device->InheritedSignal.PixelRate != oldPixelRate)) {
        status = PhoenixDcn314RevalidateExternalForPanelRefresh(Device);
        if (!NT_SUCCESS(status)) {
            PhxMultiMarkResult(EdpRes, BC250_PATH_INCOMPLETE, BC250_PATH_PICTURE_UNKNOWN, 0u, status);
            return status;
        }
    }
    if (EdpRes != NULL) EdpRes->Status = STATUS_SUCCESS;
    return STATUS_SUCCESS;
}

static NTSTATUS PhxMultiCommitExtPath(_Inout_ BC250_DEVICE* Device,
                                      _In_ const BC250_PHX_PATH_INFO* Ext,
                                      _Inout_opt_ BC250_PATH_RESULT* ExtRes)
{
    const ULONG w = (ULONG)Ext->SourceMode.Format.Graphics.PrimSurfSize.cx;
    const ULONG h = (ULONG)Ext->SourceMode.Format.Graphics.PrimSurfSize.cy;
    NTSTATUS status;
    BOOLEAN changed;

    if (!Ext->HasExtTiming) return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    status = PhoenixDcn314CommitExternalPath(Device, Ext->SourceId, Ext->TargetId,
                                             &Ext->TargetSig, &Ext->ExtTiming, w, h, &changed);
    if (!NT_SUCCESS(status)) {
        PhxMultiMarkResult(ExtRes, changed ? BC250_PATH_INCOMPLETE : BC250_PATH_REFUSED,
                           changed ? BC250_PATH_PICTURE_UNKNOWN : BC250_PATH_PICTURE_KEPT, 0u, status);
        return status;
    }
    WddmSourceSetMode(Device, Ext->SourceId, w, h);
    PhxMultiMarkResult(ExtRes, BC250_PATH_TIMING, BC250_PATH_PICTURE_DRIVER, 1u, STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

static NTSTATUS PhxMultiValidateCommitPreconditions(_In_ const BC250_DEVICE* Device,
                                                    _In_opt_ const BC250_PHX_PATH_INFO* Edp,
                                                    _In_opt_ const BC250_PHX_PATH_INFO* Ext,
                                                    BC250_PHX_TARGET_ACTION EdpAction,
                                                    BC250_PHX_TARGET_ACTION ExtAction)
{
    if ((Edp == NULL && EdpAction == PhxTargetCommit) ||
        (Ext == NULL && ExtAction == PhxTargetCommit)) {
        return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    }
    if (Edp != NULL && Ext != NULL && Edp->SourceId == Ext->SourceId &&
        EdpAction != PhxTargetExplicitOff && ExtAction != PhxTargetExplicitOff &&
        (Edp->SourceMode.Format.Graphics.PrimSurfSize.cx != Ext->SourceMode.Format.Graphics.PrimSurfSize.cx ||
         Edp->SourceMode.Format.Graphics.PrimSurfSize.cy != Ext->SourceMode.Format.Graphics.PrimSurfSize.cy)) {
        return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    }
    if (Edp == NULL && Ext != NULL && ExtAction == PhxTargetCommit &&
        (!Ext->HasExtTiming || !PhoenixDcn314ExternalConnected(Device))) {
        return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS PhxMultiTeardownOffTargets(_Inout_ BC250_DEVICE* Device,
                                           _In_opt_ const BC250_PHX_PATH_INFO* Edp,
                                           _In_opt_ const BC250_PHX_PATH_INFO* Ext,
                                           BC250_PHX_TARGET_ACTION EdpAction,
                                           BC250_PHX_TARGET_ACTION ExtAction,
                                           _Inout_opt_ BC250_PATH_RESULT* EdpRes,
                                           _Inout_opt_ BC250_PATH_RESULT* ExtRes)
{
    NTSTATUS status;

    if (Ext == NULL || ExtAction == PhxTargetExplicitOff) {
        status = PhxMultiFinishExternalTeardown(
            Device, PhoenixDcn314TeardownExternalPath(Device), "off-target");
        if (!NT_SUCCESS(status)) {
            PhxMultiMarkResult(ExtRes, BC250_PATH_INCOMPLETE, BC250_PATH_PICTURE_UNKNOWN, 0u, status);
            return status;
        }
        PhxMultiMarkResult(ExtRes, BC250_PATH_OFF, BC250_PATH_PICTURE_OFF, 0u, STATUS_SUCCESS);
    }
    if (Edp == NULL || EdpAction == PhxTargetExplicitOff) {
        status = PhxMultiDetachPanelOtg(Device);
        if (!NT_SUCCESS(status)) {
            PhxMultiMarkResult(EdpRes, BC250_PATH_INCOMPLETE, BC250_PATH_PICTURE_UNKNOWN, 0u, status);
            return status;
        }
        PhxMultiMarkResult(EdpRes, BC250_PATH_OFF, BC250_PATH_PICTURE_OFF, 0u, STATUS_SUCCESS);
    }
    return STATUS_SUCCESS;
}

typedef struct _BC250_PHX_COMMIT_PLAN {
    const BC250_PHX_PATH_INFO* Edp;
    const BC250_PHX_PATH_INFO* Ext;
    BC250_PHX_TARGET_ACTION EdpAction;
    BC250_PHX_TARGET_ACTION ExtAction;
    ULONG EdpFlags;
    BC250_PATH_RESULT* EdpRes;
    BC250_PATH_RESULT* ExtRes;
} BC250_PHX_COMMIT_PLAN;

static NTSTATUS PhxMultiExecuteCommit(_Inout_ BC250_DEVICE* Device,
                                      _In_ const BC250_PHX_COMMIT_PLAN* Plan)
{
    const BOOLEAN extCommit = (BOOLEAN)(Plan->Ext != NULL && Plan->ExtAction == PhxTargetCommit);
    const BOOLEAN deferEdpOff =
        (BOOLEAN)(extCommit && (Plan->Edp == NULL || Plan->EdpAction == PhxTargetExplicitOff));
    NTSTATUS status;

    if (!deferEdpOff) {
        status = PhxMultiTeardownOffTargets(Device, Plan->Edp, Plan->Ext,
                                            Plan->EdpAction, Plan->ExtAction,
                                            Plan->EdpRes, Plan->ExtRes);
        if (!NT_SUCCESS(status)) return status;
    }
    if (Plan->Edp != NULL && Plan->EdpAction == PhxTargetCommit) {
        status = PhxMultiCommitPanelPath(Device, Plan->Edp, Plan->EdpFlags, Plan->EdpRes,
                                         (BOOLEAN)(Plan->Ext != NULL && Plan->ExtAction == PhxTargetOmitted));
        if (!NT_SUCCESS(status)) return status;
    }
    if (extCommit) {
        status = PhxMultiCommitExtPath(Device, Plan->Ext, Plan->ExtRes);
        if (!NT_SUCCESS(status)) return status;
    }
    /* For external-only ("Show only on 2"), keep Pipe 0 (eDP) live until Pipe 1
     * bring-up succeeds so a Pipe 1 refusal never leaves zero active displays.
     * Pipe 0 remains scanning out during this transitional 2-pipe handoff, so
     * phx_dual_verify_pipe0_compat still applies physically until detach runs. */
    if (deferEdpOff) {
        status = PhxMultiTeardownOffTargets(Device, Plan->Edp, Plan->Ext,
                                            Plan->EdpAction, Plan->ExtAction,
                                            Plan->EdpRes, Plan->ExtRes);
        if (!NT_SUCCESS(status)) return status;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS PhxMultiCommitAll(_Inout_ BC250_DEVICE* Device,
                                  _In_ const BC250_PHX_VIDPN_REQ* Req,
                                  _In_reads_(PathCount) const BC250_PHX_PATH_INFO* Infos,
                                  ULONG PathCount)
{
    BC250_PHX_COMMIT_PLAN plan;
    ULONG extFlags = 0u;
    ULONG i;
    NTSTATUS status = STATUS_SUCCESS;

    RtlZeroMemory(&plan, sizeof(plan));
    plan.EdpAction = PhxTargetOmitted;
    plan.ExtAction = PhxTargetOmitted;

    for (i = 0u; i < PathCount; i++) {
        if (!Infos[i].SourcePinned || !Infos[i].TargetPinned) {
            status = STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
            goto done;
        }
        if (Infos[i].IsExternal) plan.Ext = &Infos[i];
        else plan.Edp = &Infos[i];
    }
    if (plan.Edp != NULL || Req->Inputs != NULL) {
        plan.EdpAction = PhxMultiResolveTargetAction(Req, BC250_CHILD_UID, PathCount,
                                                     &plan.EdpFlags, &plan.EdpRes);
    }
    if (plan.Ext != NULL || Req->Inputs != NULL) {
        plan.ExtAction = PhxMultiResolveTargetAction(Req, BC250_DISPLAY_FIRST_UID + 1u, PathCount,
                                                     &extFlags, &plan.ExtRes);
    }

    status = PhxMultiValidateCommitPreconditions(Device, plan.Edp, plan.Ext,
                                                 plan.EdpAction, plan.ExtAction);
    if (!NT_SUCCESS(status)) goto done;

    status = PhxMultiExecuteCommit(Device, &plan);

done:
    PhxMultiRefreshActiveState(Device);
    return status;
}

static BOOLEAN PhxMultiCloneSupported(_In_ const BC250_DEVICE* Device,
                                      _In_reads_(2) const BC250_PHX_PATH_INFO* Infos)
{
    const BC250_PHX_PATH_INFO* ext = Infos[0].IsExternal ? &Infos[0] : &Infos[1];
    return PhxExtFindMatchingMode(Device, Device->Post.Width, Device->Post.Height,
                                  ext->TargetPinned ? &ext->TargetSig : NULL, NULL);
}

static void PhxMultiFinalizeResultStatuses(_In_ const BC250_PHX_VIDPN_REQ* Req, NTSTATUS Status)
{
    ULONG i;
    if (Req->Results == NULL) return;
    for (i = 0u; i < Req->InputCount; i++) {
        if (Req->Results[i].Outcome == BC250_PATH_REFUSED || !NT_SUCCESS(Status)) {
            if (Req->Results[i].Status == STATUS_SUCCESS || !NT_SUCCESS(Status)) {
                Req->Results[i].Status = Status;
            }
        }
    }
}

static NTSTATUS DisplayInheritedPhoenixMultiPath(_Inout_ BC250_DEVICE* Device,
                                                 _In_ const BC250_PHX_VIDPN_REQ* Req,
                                                 _Out_ BOOLEAN* Supported)
{
    const DXGK_VIDPN_INTERFACE* vidpn = NULL;
    BC250_PHX_PATH_INFO infos[2];
    ULONG count = 0u, i, offeredSrcMask = 0u;
    BOOLEAN isClone = FALSE;
    NTSTATUS status;

    *Supported = FALSE;
    if (Req->Results != NULL) {
        for (i = 0u; i < Req->InputCount; i++) {
            RtlZeroMemory(&Req->Results[i], sizeof(Req->Results[i]));
            Req->Results[i].Owner = BC250_PATH_OWNER_STATIC;
            Req->Results[i].Outcome = BC250_PATH_REFUSED;
            Req->Results[i].Picture = BC250_PATH_PICTURE_KEPT;
        }
    }
    if (Req->Handle == NULL) {
        status = PhxMultiHandleEmptyTopology(Device, Req, Supported);
        goto done;
    }
    status = Device->Dxgk.DxgkCbQueryVidPnInterface(Req->Handle, DXGK_VIDPN_INTERFACE_VERSION_V1, &vidpn);
    if (!NT_SUCCESS(status)) goto done;
    status = PhxMultiAcquireAndInspect(Device, vidpn, Req->Handle, infos, &count);
    if (!NT_SUCCESS(status)) goto done;
    if (count == 0u) {
        status = PhxMultiHandleEmptyTopology(Device, Req, Supported);
        goto done;
    }
    for (i = 0u; i < count; i++) {
        status = PhxMultiValidateOne(Device, vidpn, Req->Handle, &infos[i]);
        if (!NT_SUCCESS(status)) goto done;
    }
    isClone = (BOOLEAN)(count == 2u && infos[0].SourceId == infos[1].SourceId);
    if (isClone && !PhxMultiCloneSupported(Device, infos)) {
        status = STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
        goto done;
    }
    if (Req->Commit) {
        status = PhxMultiCommitAll(Device, Req, infos, count);
    } else if (Req->Enum != NULL) {
        for (i = 0u; i < count; i++) {
            status = PhxMultiEnumPath(Device, vidpn, Req, &infos[i], isClone, &offeredSrcMask);
            if (!NT_SUCCESS(status)) goto done;
        }
    }
    if (NT_SUCCESS(status)) *Supported = TRUE;
done:
    PhxMultiFinalizeResultStatuses(Req, status);
    return status;
}

static NTSTATUS PhxInheritedOnSingleCommit(_Inout_ BC250_DEVICE* Device, ULONG Width, ULONG Height)
{
    NTSTATUS status;
    const BOOLEAN mismatch = Bc250OtgIsBound(&Device->Otg[0]) &&
                             (Device->Otg[0].SourceId != 0u || Device->Otg[0].TargetId != BC250_CHILD_UID);
    const BOOLEAN wasDetached = mismatch || !Bc250OtgIsBound(&Device->Otg[0]) || !Bc250OtgIsRunning(&Device->Otg[0]);
    const BOOLEAN hadExt = Bc250OtgIsBound(&Device->Otg[1]) ? TRUE : FALSE;

    if (Device->DisplayBackend != BC250_DISPLAY_BACKEND_DCN_3_1_4) return STATUS_SUCCESS;
    /* Deterministic zero-reboot return to single-screen eDP: tear down Pipe 1 first. */
    status = PhxMultiFinishExternalTeardown(
        Device, PhoenixDcn314TeardownExternalPath(Device), "single-commit");
    if (!NT_SUCCESS(status)) return status;
    if (mismatch) {
        status = PhxMultiDetachPanelOtg(Device);
        if (!NT_SUCCESS(status)) return status;
    }
    if (wasDetached) {
        /* A refused bind leaves OTG 0 as the teardown left it, so starting it would scan the wrong source. */
        status = WddmOtgBindStoppedChecked(Device, 0u, BC250_CHILD_UID, 0u, NULL);
        if (!NT_SUCCESS(status)) return status;
        status = WddmOtgSetRunningChecked(Device, 0u, TRUE, NULL);
        if (!NT_SUCCESS(status)) return status;
        if (Device->SourceVisible) {
            status = PhoenixDcn314SetVisibility(Device, TRUE);
            if (!NT_SUCCESS(status)) return status;
        }
    }
    if (wasDetached || hadExt) {
        status = PhoenixDcn314VsyncReconcile(Device);
        if (!NT_SUCCESS(status)) return status;
    }
    WddmSourceSetMode(Device, 0u, Width, Height);
    WddmSourceSetMode(Device, 1u, 0u, 0u);
    return STATUS_SUCCESS;
}

#endif /* defined(AMDGPU_WDDM_PHOENIX_KMD) */
