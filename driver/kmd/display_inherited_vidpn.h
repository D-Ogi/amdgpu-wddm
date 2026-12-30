/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#if defined(AMDGPU_WDDM_PHOENIX_KMD)
#include "display_phoenix_multipath.h"

static NTSTATUS DisplayInheritedCommitPhoenix(BC250_DEVICE* Device,
    const D3DKMDT_VIDEO_SIGNAL_INFO* Target, ULONG SourceWidth, ULONG SourceHeight,
    _Inout_ BC250_PATH_RESULT* Result, const char** Reason)
{
    NTSTATUS status;

    if (PhoenixDcn314IsActive(Device) && PhoenixDcn314RefreshModeCount(Device) > 1u) {
        *Reason = "commit-refresh";
        status = PhxMultiCommitRefresh(Device, Target, Result);
        if (!NT_SUCCESS(status)) return status;
    }
    status = PhxInheritedOnSingleCommit(Device, SourceWidth, SourceHeight);
    if (!NT_SUCCESS(status))
        PhxMultiMarkResult(Result, BC250_PATH_INCOMPLETE, BC250_PATH_PICTURE_UNKNOWN, 0u, status);
    return status;
}
#endif

typedef struct _BC250_IVPN_LOG {
    const DXGKARG_ENUMVIDPNCOFUNCMODALITY* Enum;
    const D3DKMDT_VIDPN_PRESENT_PATH* Path;
    const D3DKMDT_VIDPN_PRESENT_PATH* Update;
    const D3DKMDT_VIDPN_SOURCE_MODE* Source;
    const D3DKMDT_VIDEO_SIGNAL_INFO* Target;
    const char* Reason;
    LONG Call;
    NTSTATUS Status;
    SIZE_T Paths;
    ULONG Scaling;
    ULONG Rotation;
    char Op;
    BOOLEAN Supported;
    BOOLEAN Changed;
    BOOLEAN SourcePinned;
    BOOLEAN TargetPinned;
} BC250_IVPN_LOG;

static void DisplayInheritedLog(_In_ const BC250_IVPN_LOG* L)
{
    GuardLog("ivpn %c%ld pivot %lu:%lu/%lu paths %lu",
        L->Op, L->Call, L->Enum ? (ULONG)L->Enum->EnumPivotType : MAXULONG,
        L->Enum ? L->Enum->EnumPivot.VidPnSourceId : MAXULONG,
        L->Enum ? L->Enum->EnumPivot.VidPnTargetId : MAXULONG, (ULONG)L->Paths);
    GuardLog("ivpn %c%ld status %08lX supported %u why %s", L->Op, L->Call, (ULONG)L->Status, L->Supported, L->Reason);
    if (!L->Path) return;
    GuardLog("ivpn %c%ld path %lu/%lu scale %lu->%lu rot %lu update %u",
        L->Op, L->Call, L->Path->VidPnSourceId, L->Path->VidPnTargetId, L->Scaling,
        (ULONG)L->Update->ContentTransformation.Scaling, L->Rotation, L->Changed);
    GuardLog("ivpn %c%ld support I%u C%u S%u A%u X%u rot I%u R%u%u%u O%u", L->Op, L->Call,
        L->Update->ContentTransformation.ScalingSupport.Identity, L->Update->ContentTransformation.ScalingSupport.Centered,
        L->Update->ContentTransformation.ScalingSupport.Stretched, L->Update->ContentTransformation.ScalingSupport.AspectRatioCenteredMax,
        L->Update->ContentTransformation.ScalingSupport.Custom,
        L->Update->ContentTransformation.RotationSupport.Identity, L->Update->ContentTransformation.RotationSupport.Rotate90,
        L->Update->ContentTransformation.RotationSupport.Rotate180, L->Update->ContentTransformation.RotationSupport.Rotate270,
        L->Update->ContentTransformation.RotationSupport.Offset0);
    GuardLog("ivpn %c%ld source pinned %u type %u size %lux%lu",
        L->Op, L->Call, L->SourcePinned, L->Source->Type, L->Source->Format.Graphics.PrimSurfSize.cx,
        L->Source->Format.Graphics.PrimSurfSize.cy);
    GuardLog("ivpn %c%ld source visible %lux%lu fmt %u pitch %lu", L->Op, L->Call, L->Source->Format.Graphics.VisibleRegionSize.cx,
        L->Source->Format.Graphics.VisibleRegionSize.cy, L->Source->Format.Graphics.PixelFormat, L->Source->Format.Graphics.Stride);
    GuardLog("ivpn %c%ld target pinned %u active %lux%lu total %lux%lu",
        L->Op, L->Call, L->TargetPinned, L->Target->ActiveSize.cx, L->Target->ActiveSize.cy, L->Target->TotalSize.cx, L->Target->TotalSize.cy);
    GuardLog("ivpn %c%ld target pixel %Iu scan %u v %u/%u h %u/%u", L->Op, L->Call,
        L->Target->PixelRate, L->Target->ScanLineOrdering, L->Target->VSyncFreq.Numerator, L->Target->VSyncFreq.Denominator,
        L->Target->HSyncFreq.Numerator, L->Target->HSyncFreq.Denominator);
}

static NTSTATUS DisplayInheritedEmpty(BC250_DEVICE* Device, BOOLEAN Commit, BOOLEAN* Supported,
    BC250_PATH_RESULT* Result)
{
#if defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (Commit && Device->DisplayBackend == BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        NTSTATUS st = PhxMultiTeardownAllPaths(Device);
        if (NT_SUCCESS(st)) {
            PhxMultiMarkResult(Result, BC250_PATH_OFF, BC250_PATH_PICTURE_OFF, 0u, STATUS_SUCCESS);
            *Supported = TRUE;
        } else {
            PhxMultiMarkResult(Result, BC250_PATH_INCOMPLETE, BC250_PATH_PICTURE_UNKNOWN, 0u, st);
        }
        return st;
    }
#endif
    if (Commit) Device->ModeActive = FALSE;
    *Supported = TRUE;
    if (Result) Result->Outcome = BC250_PATH_UNCHANGED;
    return STATUS_SUCCESS;
}

static NTSTATUS DisplayInheritedUpdateSupport(const BC250_DEVICE* Device,
    const DXGK_VIDPNTOPOLOGY_INTERFACE* Topology, D3DKMDT_HVIDPNTOPOLOGY hTopology,
    const DXGKARG_ENUMVIDPNCOFUNCMODALITY* Enum, ULONG Scaling,
    D3DKMDT_VIDPN_PRESENT_PATH* Update, BOOLEAN* Changed)
{
    const ULONG support = Device->Modeset.InheritedSupport;

    // Microsoft: Using Aspect Ratio and Custom Scaling Modes; enumeration
    // preserves pinned constraints and the selected pivot. CUSTOM alone is a
    // concrete inherited transformation, not an invitation to program identity.
    if (!ScalingPinned(Scaling) && Enum->EnumPivotType != D3DKMDT_EPT_SCALING) {
        RtlZeroMemory(&Update->ContentTransformation.ScalingSupport,
            sizeof(Update->ContentTransformation.ScalingSupport));
        Update->ContentTransformation.ScalingSupport.Identity = !!(support & BC250_SCALING_BIT(BC250_SCALING_IDENTITY));
        Update->ContentTransformation.ScalingSupport.Centered = !!(support & BC250_SCALING_BIT(BC250_SCALING_CENTERED));
        Update->ContentTransformation.ScalingSupport.Stretched = !!(support & BC250_SCALING_BIT(BC250_SCALING_STRETCHED));
        Update->ContentTransformation.ScalingSupport.AspectRatioCenteredMax = !!(support & BC250_SCALING_BIT(BC250_SCALING_ASPECT));
        Update->ContentTransformation.ScalingSupport.Custom = !!(support & BC250_SCALING_BIT(BC250_SCALING_CUSTOM));
        if (support == BC250_SCALING_BIT(BC250_SCALING_CUSTOM))
            Update->ContentTransformation.Scaling = D3DKMDT_VPPS_CUSTOM;
        *Changed = TRUE;
    }
    if (Enum->EnumPivotType != D3DKMDT_EPT_ROTATION) {
        RtlZeroMemory(&Update->ContentTransformation.RotationSupport,
            sizeof(Update->ContentTransformation.RotationSupport));
        BC250_ROTATION_SUPPORT_FILL(Update->ContentTransformation.RotationSupport, Device->FullWddm);
        *Changed = TRUE;
    }
    return *Changed ? Topology->pfnUpdatePathSupportInfo(hTopology, Update) : STATUS_SUCCESS;
}

static void DisplayInheritedRecordCommit(_Inout_ BC250_DEVICE* Device, _In_ const D3DKMDT_VIDPN_SOURCE_MODE* Source,
    ULONG Rotation, BOOLEAN Active)
{
    Device->CommittedSourceWidth = Source->Format.Graphics.PrimSurfSize.cx;
    Device->CommittedSourceHeight = Source->Format.Graphics.PrimSurfSize.cy;
    Device->CommittedSourceFormat = (ULONG)Source->Format.Graphics.PixelFormat;
    Device->ModeActive = Active;
    // DisplayInheritedModeRefusal admitted the rotation; the retained pipe stays as it is.
    DisplayRecordRotation(Device, Bc250RotationAngle(Rotation, Device->FullWddm), "inherited commit");
}

// Commits the pinned modes of the one inherited path. *Programmed says that the display engine was written.
static NTSTATUS DisplayInheritedCommitPath(_Inout_ BC250_DEVICE* Device, _In_ const D3DKMDT_VIDPN_SOURCE_MODE* Source,
    _In_ const D3DKMDT_VIDEO_SIGNAL_INFO* Target, _In_ const D3DKMDT_VIDPN_PRESENT_PATH* Path, ULONG PathFlags,
    _Inout_opt_ BC250_PATH_RESULT* Result, _Out_ BOOLEAN* Programmed, _Inout_ const char** Reason)
{
    const ULONG width = Source->Format.Graphics.PrimSurfSize.cx;
    const ULONG height = Source->Format.Graphics.PrimSurfSize.cy;
    const ULONG rotation = Path->ContentTransformation.Rotation;
    BC250_PATH_RESULT local = {0};
    BC250_PATH_RESULT* out = Result ? Result : &local;
    NTSTATUS status;

    *Programmed = FALSE;
    if ((PathFlags & BC250_PATH_ACTIVE) == 0) {
        out->Outcome = BC250_PATH_UNCHANGED;
        out->Picture = BC250_PATH_PICTURE_OFF;
        out->PrimaryPipes = 0;
        DisplayInheritedRecordCommit(Device, Source, rotation, FALSE);
        return STATUS_SUCCESS;
    }
    *Reason = "commit-mode";
    status = ModesetCommitResult(Device, width, height, ScalingFromPath(Path->ContentTransformation.Scaling), out);
    *Programmed = out->Outcome != BC250_PATH_UNCHANGED && out->Outcome != BC250_PATH_REFUSED;
    if (!NT_SUCCESS(status)) return status;
#if defined(AMDGPU_WDDM_PHOENIX_KMD)
    status = DisplayInheritedCommitPhoenix(Device, Target, width, height, out, Reason);
    if (!NT_SUCCESS(status)) {
        *Programmed = out->Outcome == BC250_PATH_INCOMPLETE;
        return status;
    }
#else
    UNREFERENCED_PARAMETER(Target);
#endif
    if ((PathFlags & BC250_PATH_PRESERVE_INHERITED) != 0 && out->Outcome == BC250_PATH_UNCHANGED)
        out->Outcome = BC250_PATH_INHERITED;
    DisplayInheritedRecordCommit(Device, Source, rotation, TRUE);
    return STATUS_SUCCESS;
}

// Included by display.c after the mode-set helpers. The inherited route offers
// one immutable tuple. Enumerating it never programs the display engine.
static NTSTATUS DisplayInheritedVidPn(BC250_DEVICE* Device, D3DKMDT_HVIDPN Handle,
    const DXGKARG_ENUMVIDPNCOFUNCMODALITY* Enum, BOOLEAN Commit, BOOLEAN* Supported,
    ULONG PathFlags, BC250_PATH_RESULT* Result)
{
    const DXGK_VIDPN_INTERFACE* vidpn = NULL;
    const DXGK_VIDPNTOPOLOGY_INTERFACE* topology = NULL;
    D3DKMDT_HVIDPNTOPOLOGY hTopology = NULL;
    const D3DKMDT_VIDPN_PRESENT_PATH* path = NULL;
    D3DKMDT_VIDPN_PRESENT_PATH update = {0};
    D3DKMDT_VIDPN_SOURCE_MODE source = {0};
    D3DKMDT_VIDEO_SIGNAL_INFO target = {0};
    BOOLEAN sourcePinned = FALSE, targetPinned = FALSE, changed = FALSE, programmed = FALSE;
    SIZE_T paths = 0;
    NTSTATUS status = STATUS_SUCCESS;
    const char* reason = "empty";
    LONG call = InterlockedIncrement(Commit ? &Device->Modeset.InheritedCommitCalls : Enum ? &Device->Modeset.InheritedCofuncCalls :
        &Device->Modeset.InheritedSupportCalls);
    const BOOLEAN log = Bc250LogFirst(call, 16);
    const char op = Commit ? 'C' : Enum ? 'E' : 'S'; // commit / enum / supported
    ULONG scaling = D3DKMDT_VPPS_UNINITIALIZED;
    ULONG rotation = D3DKMDT_VPPR_UNINITIALIZED;

    *Supported = FALSE;
    if (Result) {
        RtlZeroMemory(Result, sizeof(*Result));
        Result->Owner = BC250_PATH_OWNER_STATIC;
        Result->Outcome = BC250_PATH_REFUSED;
        Result->Picture = BC250_PATH_PICTURE_KEPT;
    }
    // A failed commit closes presentation (display.c, the commit of the display path). The BC-250 route closes the
    // mode here, before it reads the VidPN: there the commit programs the one inherited mode or nothing, so a
    // commit that cannot be read never programmed anything and the mode of the route is over either way.
    // DCN 3.1.4 keeps its mode until a write of its own fails: a commit refused before the first write kept the
    // picture (display.c, the start-health exception of the commit). The closing is at done: for the single
    // inherited path, and in the multi-path route below, which reads its display state from its timing generators.
    if (Commit && !Bc250DisplayBackendIsPhoenix(Device->DisplayBackend)) Device->ModeActive = FALSE;
    if (!Handle) {
        status = DisplayInheritedEmpty(Device, Commit, Supported, Result);
        goto done;
    }
    reason = "query-interface";
    status = Device->Dxgk.DxgkCbQueryVidPnInterface(Handle, DXGK_VIDPN_INTERFACE_VERSION_V1, &vidpn);
    if (!NT_SUCCESS(status)) goto done;
    reason = "topology";
    status = vidpn->pfnGetTopology(Handle, &hTopology, &topology);
    if (!NT_SUCCESS(status)) goto done;
    reason = "path-count";
    status = topology->pfnGetNumPaths(hTopology, &paths);
    if (!NT_SUCCESS(status)) goto done;
    if (!paths) {
        reason = "empty";
        status = DisplayInheritedEmpty(Device, Commit, Supported, Result);
        goto done;
    }
#if defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (Device->DisplayBackend == BC250_DISPLAY_BACKEND_DCN_3_1_4 && paths == 2u) {
        BC250_PHX_VIDPN_REQ mreq = { Handle, Enum, NULL, Result ? 1u : 0u, PathFlags, Result, Commit };
        return DisplayInheritedPhoenixMultiPath(Device, &mreq, Supported);
    }
#endif
    if (paths != 1) { status = STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED; goto done; }
    reason = "acquire-path";
    status = topology->pfnAcquireFirstPathInfo(hTopology, &path);
    if (!NT_SUCCESS(status)) goto done;
    if (!path) { status = STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED; goto done; }
#if defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (Bc250DisplayBackendIsPhoenix(Device->DisplayBackend) && (path->VidPnSourceId != 0 || path->VidPnTargetId != BC250_CHILD_UID)) {
        BC250_PHX_VIDPN_REQ mreq = { Handle, Enum, NULL, Result ? 1u : 0u, PathFlags, Result, Commit };
        topology->pfnReleasePathInfo(hTopology, path);
        return DisplayInheritedPhoenixMultiPath(Device, &mreq, Supported);
    }
#endif
    update = *path;
    scaling = path->ContentTransformation.Scaling;
    rotation = path->ContentTransformation.Rotation;
    reason = "path-ids";
    if (path->VidPnSourceId != 0 || path->VidPnTargetId != BC250_CHILD_UID) {
        status = STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED; goto done;
    }
    reason = "source-query";
    status = SourceModeIsPinned(vidpn, Handle, path->VidPnSourceId, &sourcePinned, &source);
    if (!NT_SUCCESS(status)) goto done;
    reason = "target-query";
    status = TargetModeIsPinned(vidpn, Handle, path->VidPnTargetId, &targetPinned, &target);
    if (!NT_SUCCESS(status)) goto done;

    // Substitute the one admissible mode only for validation of an unpinned
    // set. The log preserves both pin flags. A pinned constraint is never replaced.
    if (!sourcePinned) {
        source.Type = D3DKMDT_RMT_GRAPHICS;
        source.Format.Graphics.PrimSurfSize.cx = Device->Post.Width;
        source.Format.Graphics.PrimSurfSize.cy = Device->Post.Height;
        source.Format.Graphics.VisibleRegionSize = source.Format.Graphics.PrimSurfSize;
        source.Format.Graphics.PixelFormat = D3DDDIFMT_A8R8G8B8;
        source.Format.Graphics.Stride = Device->Post.Pitch;
    }
    if (!targetPinned) target = Device->InheritedSignal;
    reason = DisplayInheritedModeRefusal(Device, &source, path, &target);
    if (reason) { status = STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED; goto done; }
    if (Commit) {
        reason = "commit-pins";
        if (!sourcePinned || !targetPinned) { status = STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED; goto done; }
        status = DisplayInheritedCommitPath(Device, &source, &target, path, PathFlags, Result, &programmed, &reason);
        if (!NT_SUCCESS(status)) goto done;
        *Supported = TRUE; reason = "ok"; goto done;
    }
    if (!Enum) { *Supported = TRUE; reason = "ok"; goto done; }

    reason = "offer-source";
    if (!sourcePinned && !(Enum->EnumPivotType == D3DKMDT_EPT_VIDPNSOURCE &&
        Enum->EnumPivot.VidPnSourceId == path->VidPnSourceId))
        status = OfferSourceMode(Device, vidpn, Handle, path->VidPnSourceId, scaling);
    if (!NT_SUCCESS(status)) goto done;
    reason = "offer-target";
    if (!targetPinned && !(Enum->EnumPivotType == D3DKMDT_EPT_VIDPNTARGET &&
        Enum->EnumPivot.VidPnTargetId == path->VidPnTargetId))
        status = OfferTargetMode(Device, vidpn, Handle, path->VidPnTargetId);
    if (!NT_SUCCESS(status)) goto done;

    reason = "update-support";
    status = DisplayInheritedUpdateSupport(Device, topology, hTopology, Enum, scaling, &update, &changed);
    if (!NT_SUCCESS(status)) goto done;
    *Supported = TRUE;
    reason = "ok";
done:
    if (log) {
        const BC250_IVPN_LOG l = { Enum, path, &update, &source, &target, reason, call, status, paths,
            scaling, rotation, op, *Supported, changed, sourcePinned, targetPinned };
        DisplayInheritedLog(&l);
    }
    if (path) topology->pfnReleasePathInfo(hTopology, path);
    // A commit that wrote the display and then failed presents nothing, whatever the backend is.
    if (programmed && !NT_SUCCESS(status)) Device->ModeActive = FALSE;
    if (Result) Result->Status = status;
    return status;
}
