/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// DDI adapter for DxgkDdiSetTimingsFromVidPn over DisplayPathCommit
// (docs/archive/design/set-timings-from-vidpn.md, docs/archive/design/fp16-scanout.md revision 4).
//
// PASSIVE_LEVEL, no lock held across DisplayPathCommit. No dynamic pool allocation.
#include "bc250kmd.h"
#include "display_path.h"
#include "set_timings.h"
#include "log_rate.h"
#include "wire_format.h"

C_ASSERT(D3DDDI_OUTPUT_WIRE_COLOR_SPACE_G22_P709 == BC250_WIRE_CS_SDR);
C_ASSERT(D3DDDI_OUTPUT_WIRE_COLOR_SPACE_G2084_P2020 == BC250_WIRE_CS_HDR10);
C_ASSERT(D3DKMDT_BITS_PER_COMPONENT_08 == BC250_WDDM_BPC_08);
C_ASSERT(D3DKMDT_BITS_PER_COMPONENT_10 == BC250_WDDM_BPC_10);

static void SetTimingsCopyState(_In_ const WDDM_CONNECTION_CHANGE* From, _Out_ DXGK_CONNECTION_CHANGE* To)
{
    RtlZeroMemory(To, sizeof(*To));
    To->ConnectionChangeId = From->Id;
    To->TargetId = From->TargetId;
    To->ConnectionStatus = (DXGK_CONNECTION_STATUS)From->Status;
}

// Map BC250_PATH_RESULT from DisplayPathCommit to the WDDM_TIMING_OUTCOME decision record of set_timings.h.
static void SetTimingsMapResult(ULONG Request, BOOLEAN Active, _In_ const BC250_PATH_RESULT* PathRes,
                                _Out_ WDDM_TIMING_OUTCOME* Out)
{
    RtlZeroMemory(Out, sizeof(*Out));
    Out->PlaneCapsChanged = PathRes->PlanesChanged ? 1u : 0u;
    switch (PathRes->Outcome) {
    case BC250_PATH_INHERITED:
        Out->Result = WDDM_TIMING_NO_WRITE;
        break;
    case BC250_PATH_UNCHANGED:
        // An active request that left the wire off (for example power-on when the new sink does not admit the
        // kept mode, or an unpinned source over a dark link) must not claim LinkConfigurationSucceeded.
        if (Active && (Request == WDDM_TIMING_REQUEST_SET || Request == WDDM_TIMING_REQUEST_KEEP ||
                       Request == WDDM_TIMING_REQUEST_POWER_ON) &&
            PathRes->Picture == BC250_PATH_PICTURE_OFF) {
            Out->Result = WDDM_TIMING_REFUSED;
        } else {
            Out->Result = WDDM_TIMING_NO_WRITE;
        }
        break;
    case BC250_PATH_PLANE_PLAN:
        Out->Result = WDDM_TIMING_WRITTEN;
        Out->HasGlitch = 1;
        Out->GlitchCause = WDDM_GLITCH_CAUSE_PIPELINE_CHANGE;
        Out->GlitchEffect = WDDM_GLITCH_EFFECT_BLACK_CONTENT;
        Out->GlitchDuration = WDDM_GLITCH_DURATION_SINGLE_FRAME;
        break;
    case BC250_PATH_TIMING:
        Out->Result = WDDM_TIMING_WRITTEN;
        Out->HasGlitch = 1;
        Out->GlitchCause = WDDM_GLITCH_CAUSE_TIMING_CHANGE;
        Out->GlitchEffect = WDDM_GLITCH_EFFECT_SYNC_LOSS;
        Out->GlitchDuration = WDDM_GLITCH_DURATION_MULTI_FRAME;
        break;
    case BC250_PATH_OFF:
        Out->Result = WDDM_TIMING_WRITTEN;
        Out->HasGlitch = 1;
        Out->GlitchCause = WDDM_GLITCH_CAUSE_TIMING_CHANGE;
        Out->GlitchEffect = WDDM_GLITCH_EFFECT_BLACK_CONTENT;
        Out->GlitchDuration = WDDM_GLITCH_DURATION_INDEFINITE;
        break;
    case BC250_PATH_REFUSED:
        Out->Result = WDDM_TIMING_REFUSED;
        break;
    case BC250_PATH_RECOVERED:
        Out->Result = WDDM_TIMING_FAILED_RECOVERED;
        break;
    case BC250_PATH_DARK:
        Out->Result = WDDM_TIMING_FAILED_OFF;
        break;
    case BC250_PATH_INCOMPLETE:
    default:
        Out->Result = WDDM_TIMING_INCOMPLETE;
        Out->HasGlitch = 1;
        if (PathRes->Picture == BC250_PATH_PICTURE_OFF) {
            Out->GlitchCause = WDDM_GLITCH_CAUSE_TIMING_CHANGE;
            Out->GlitchEffect = WDDM_GLITCH_EFFECT_BLACK_CONTENT;
            Out->GlitchDuration = WDDM_GLITCH_DURATION_INDEFINITE;
        } else if (PathRes->Picture == BC250_PATH_PICTURE_DRIVER) {
            Out->GlitchCause = WDDM_GLITCH_CAUSE_PIPELINE_CHANGE;
            Out->GlitchEffect = WDDM_GLITCH_EFFECT_BLACK_CONTENT;
            Out->GlitchDuration = WDDM_GLITCH_DURATION_SINGLE_FRAME;
        } else {
            Out->GlitchCause = WDDM_GLITCH_CAUSE_TIMING_CHANGE;
            Out->GlitchEffect = WDDM_GLITCH_EFFECT_SYNC_LOSS;
            Out->GlitchDuration = WDDM_GLITCH_DURATION_MULTI_FRAME;
        }
        break;
    }
}

// Convert D3DKMDT_WIRE_FORMAT_AND_PREFERENCE to BC250_PATH_INPUT.WireFormat.
// 0 means RGB 8 bpc (route default), 1 means RGB 10 bpc, BC250_WIRE_FMT_UNSUPPORTED for all other selections.
static ULONG SetTimingsWireFormat(D3DKMDT_WIRE_FORMAT_AND_PREFERENCE Wire)
{
    return (ULONG)Bc250WireFormatNormalize((unsigned)Wire.Rgb, (unsigned)Wire.YCbCr444,
        (unsigned)Wire.YCbCr422, (unsigned)Wire.YCbCr420, (unsigned)Wire.Intensity);
}

static void SetTimingsBuildInput(_In_ const DXGK_SET_TIMING_PATH_INFO* Path,
                                 ULONG Request,
                                 _Out_ BC250_PATH_INPUT* Input)
{
    RtlZeroMemory(Input, sizeof(*Input));
    Input->SourceId = 0;
    Input->TargetId = Path->VidPnTargetId;
    if (Request == WDDM_TIMING_REQUEST_DETACH) {
        return;
    }
    Input->WireFormat = SetTimingsWireFormat(Path->SelectedWireFormat);
    Input->OutputColorSpace = (ULONG)Path->OutputWireColorSpace;
    Input->Flags = Path->Input.Active ? BC250_PATH_ACTIVE : 0u;
    if (Request == WDDM_TIMING_REQUEST_POWER_OFF || Request == WDDM_TIMING_REQUEST_POWER_ON)
        Input->Flags |= BC250_PATH_POWER_ONLY;
    if (Path->Input.PreserveInherited)
        Input->Flags |= BC250_PATH_PRESERVE_INHERITED;
    if (Path->Input.Active && (Request == WDDM_TIMING_REQUEST_SET || Request == WDDM_TIMING_REQUEST_KEEP))
        Input->Flags |= BC250_PATH_BLANK_UNTIL_PLANE;
}

static void SetTimingsFinishPath(_Inout_ BC250_DEVICE* Device,
                                 LONG Call,
                                 ULONG Request,
                                 _In_ const BC250_PATH_RESULT* PathRes,
                                 _Inout_ DXGK_SET_TIMING_PATH_INFO* Path)
{
    WDDM_TIMING_OUTCOME outcome;
    WDDM_CONNECTION_CHANGE state;
    WDDM_TIMING_GLITCH glitch;
    BOOLEAN firstCall;

    RtlZeroMemory(&outcome, sizeof(outcome));
    RtlZeroMemory(&state, sizeof(state));
    if (Request == WDDM_TIMING_REQUEST_NONE) {
        outcome.Result = WDDM_TIMING_NO_WRITE;
    } else if (Request == WDDM_TIMING_REQUEST_INVALID) {
        outcome.Result = WDDM_TIMING_REFUSED;
    } else {
        SetTimingsMapResult(Request, Path->Input.Active ? TRUE : FALSE, PathRes, &outcome);
        if (outcome.Result == WDDM_TIMING_INCOMPLETE) {
            ConnectionChangePathForgetForTarget(Device, Path->VidPnTargetId);
        } else if (Request == WDDM_TIMING_REQUEST_DETACH || outcome.Result == WDDM_TIMING_FAILED_OFF) {
            ConnectionChangePathSetActiveForTarget(Device, Path->VidPnTargetId, FALSE);
        } else if (outcome.Result == WDDM_TIMING_NO_WRITE || outcome.Result == WDDM_TIMING_WRITTEN) {
            ConnectionChangePathSetActiveForTarget(Device, Path->VidPnTargetId, Path->Input.Active ? TRUE : FALSE);
        }
    }

    (void)ConnectionChangeApplyTargetState(Device, Path->VidPnTargetId, Request, &outcome, &state);
    glitch = WddmTimingGlitch(Request, &outcome);
    if (!WddmTimingStateValid((ULONG)Path->Input.VidPnPathUpdates, Path->VidPnTargetId, &state)) {
        GuardLog("set-timings: INVALID target state call %ld upd %lu id %llu st %lu",
                 Call, (ULONG)Path->Input.VidPnPathUpdates, state.Id, state.Status);
    }

    SetTimingsCopyState(&state, &Path->TargetState);
    Path->GlitchCause = glitch.Cause;
    Path->GlitchEffect = glitch.Effect;
    Path->GlitchDuration = glitch.Duration;
    Path->Reserved = 0;
    Path->Output.RecheckMPO = WddmTimingRecheckMpo(&outcome);

    firstCall = InterlockedExchange(&Device->ConnectionChange.FirstSetTimingsLogged, 1) == 0;
    if (firstCall || Bc250LogFirst(Call, 16) || state.Status != WDDM_CONNECTION_LINK_SUCCEEDED) {
        GuardLog("set-timings: call %ld tgt %lX upd %u act %u req %u out %u",
                 Call, (ULONG)Path->VidPnTargetId, (UINT)Path->Input.VidPnPathUpdates,
                 (UINT)Path->Input.Active, (UINT)Request, (UINT)PathRes->Outcome);
        GuardLog("set-timings: call %ld st %u id %llu g %u/%u/%u",
                 Call, (UINT)state.Status, state.Id, (UINT)glitch.Cause,
                 (UINT)glitch.Effect, (UINT)glitch.Duration);
    }
}

NTSTATUS Bc250SetTimingsFromVidPn(_In_ const HANDLE hAdapter,
                                   _Inout_ DXGKARG_SETTIMINGSFROMVIDPN* SetTimings)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    ULONG monitorBefore, maxChildren, i, j, commitCount = 0u;
    LONG call;
    ULONG requests[BC250_DISPLAY_MAX_TARGETS];
    ULONG commitIdx[BC250_DISPLAY_MAX_TARGETS];
    BC250_PATH_INPUT inputs[BC250_DISPLAY_MAX_TARGETS];
    BC250_PATH_RESULT results[BC250_DISPLAY_MAX_TARGETS];
    BC250_PATH_RESULT noopRes;

    if (device == NULL || SetTimings == NULL || SetTimings->pResultsFlags == NULL)
        return STATUS_INVALID_PARAMETER;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!Bc250DisplayBackendHasDisplay(device->DisplayBackend))
        return STATUS_NOT_SUPPORTED;
    maxChildren = Bc250DisplayStartInventory(device->DisplayBackend, device->DcnCaps).Children;
    if (maxChildren > BC250_DISPLAY_MAX_TARGETS) maxChildren = BC250_DISPLAY_MAX_TARGETS;
    if (SetTimings->PathCount > 0 && SetTimings->pSetTimingPathInfo == NULL)
        return STATUS_INVALID_PARAMETER;
    if (SetTimings->PathCount > maxChildren)
        return STATUS_INVALID_PARAMETER;

    for (i = 0u; i < SetTimings->PathCount; i++) {
        const ULONG tid = SetTimings->pSetTimingPathInfo[i].VidPnTargetId;
        if (!Bc250DisplayHasChild(device->DisplayBackend, device->DcnCaps, tid))
            return STATUS_INVALID_PARAMETER;
        for (j = 0u; j < i; j++) {
            if (SetTimings->pSetTimingPathInfo[j].VidPnTargetId == tid)
                return STATUS_INVALID_PARAMETER;
        }
    }

    SetTimings->pResultsFlags->Value = 0;
    call = InterlockedIncrement(&device->ConnectionChange.CallsSetTimings);
    monitorBefore = ConnectionChangeMonitorCount(device);

    if (SetTimings->PathCount == 0) {
        RtlZeroMemory(&inputs[0], sizeof(inputs[0]));
        RtlZeroMemory(&results[0], sizeof(results[0]));
        inputs[0].SourceId = 0;
        inputs[0].TargetId = BC250_CHILD_UID;
        (void)DisplayPathCommit(device, SetTimings->hFunctionalVidPn, &inputs[0], 1, &results[0]);
        for (i = 0u; i < maxChildren; i++) {
            const ULONG tid = BC250_DISPLAY_FIRST_UID + i;
            if (results[0].Outcome == BC250_PATH_INCOMPLETE) ConnectionChangePathForgetForTarget(device, tid);
            else ConnectionChangePathSetActiveForTarget(device, tid, FALSE);
        }
        SetTimings->pResultsFlags->ConnectionStatusChanges =
            ConnectionChangeMonitorCount(device) != monitorBefore ? 1u : 0u;
        if (Bc250LogFirst(call, 16))
            GuardLog("set-timings: call %ld empty paths out %lu st %08lX",
                     call, (ULONG)results[0].Outcome, (ULONG)results[0].Status);
        return STATUS_SUCCESS;
    }

    RtlZeroMemory(results, sizeof(results));
    for (i = 0u; i < SetTimings->PathCount; i++) {
        DXGK_SET_TIMING_PATH_INFO* p = &SetTimings->pSetTimingPathInfo[i];
        p->OutputFlags = 0;
        p->DiagnosticInfo = 0;
        RtlZeroMemory(&p->TargetState, sizeof(p->TargetState));
        requests[i] = WddmTimingRequest((ULONG)p->Input.VidPnPathUpdates, p->Input.Active ? 1 : 0,
                                        ConnectionChangePathActiveForTarget(device, p->VidPnTargetId) ? 1 : 0,
                                        p->Input.PreserveInherited ? 1 : 0);
        if (requests[i] != WDDM_TIMING_REQUEST_NONE && requests[i] != WDDM_TIMING_REQUEST_INVALID) {
            commitIdx[i] = commitCount;
            SetTimingsBuildInput(p, requests[i], &inputs[commitCount]);
            commitCount++;
        } else {
            commitIdx[i] = BC250_DISPLAY_MAX_TARGETS;
        }
    }

    if (commitCount > 0u) {
        (void)DisplayPathCommit(device, SetTimings->hFunctionalVidPn, inputs, commitCount, results);
    }

    RtlZeroMemory(&noopRes, sizeof(noopRes));
    noopRes.Outcome = BC250_PATH_UNCHANGED;
    for (i = 0u; i < SetTimings->PathCount; i++) {
        const BC250_PATH_RESULT* res = (commitIdx[i] < commitCount) ? &results[commitIdx[i]] : &noopRes;
        SetTimingsFinishPath(device, call, requests[i], res, &SetTimings->pSetTimingPathInfo[i]);
    }
    SetTimings->pResultsFlags->ConnectionStatusChanges =
        ConnectionChangeMonitorCount(device) != monitorBefore ? 1u : 0u;
    return STATUS_SUCCESS;
}
