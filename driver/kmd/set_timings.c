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

NTSTATUS Bc250SetTimingsFromVidPn(_In_ const HANDLE hAdapter,
                                   _Inout_ DXGKARG_SETTIMINGSFROMVIDPN* SetTimings)
{
    BC250_DEVICE* device = (BC250_DEVICE*)hAdapter;
    ULONG monitorBefore;
    LONG call;
    DXGK_SET_TIMING_PATH_INFO* p;
    ULONG request;
    BC250_PATH_INPUT input;
    BC250_PATH_RESULT pathRes;
    WDDM_TIMING_OUTCOME outcome;
    WDDM_CONNECTION_CHANGE state;
    WDDM_TIMING_GLITCH glitch;
    BOOLEAN firstCall;

    if (device == NULL || SetTimings == NULL || SetTimings->pResultsFlags == NULL)
        return STATUS_INVALID_PARAMETER;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!Bc250DisplayBackendHasDisplay(device->DisplayBackend))
        return STATUS_NOT_SUPPORTED;
    if (SetTimings->PathCount > 0 && SetTimings->pSetTimingPathInfo == NULL)
        return STATUS_INVALID_PARAMETER;
    if (SetTimings->PathCount > 1)
        return STATUS_INVALID_PARAMETER;

    SetTimings->pResultsFlags->Value = 0;
    call = InterlockedIncrement(&device->ConnectionChange.CallsSetTimings);
    monitorBefore = ConnectionChangeMonitorCount(device);

    if (SetTimings->PathCount == 0) {
        RtlZeroMemory(&input, sizeof(input));
        RtlZeroMemory(&pathRes, sizeof(pathRes));
        input.SourceId = 0;
        input.TargetId = BC250_CHILD_UID;
        (void)DisplayPathCommit(device, SetTimings->hFunctionalVidPn, &input, 1, &pathRes);
        if (pathRes.Outcome == BC250_PATH_INCOMPLETE) ConnectionChangePathForgetForTarget(device, input.TargetId);
        else ConnectionChangePathSetActiveForTarget(device, input.TargetId, FALSE);
        SetTimings->pResultsFlags->ConnectionStatusChanges =
            ConnectionChangeMonitorCount(device) != monitorBefore ? 1u : 0u;
        if (Bc250LogFirst(call, 16))
            GuardLog("set-timings: call %ld empty paths out %lu st %08lX", call, (ULONG)pathRes.Outcome, (ULONG)pathRes.Status);
        return STATUS_SUCCESS;
    }

    p = &SetTimings->pSetTimingPathInfo[0];
    if (p->VidPnTargetId != BC250_CHILD_UID) return STATUS_INVALID_PARAMETER;

    p->OutputFlags = 0;
    p->DiagnosticInfo = 0;
    RtlZeroMemory(&p->TargetState, sizeof(p->TargetState));
    RtlZeroMemory(&input, sizeof(input));
    RtlZeroMemory(&pathRes, sizeof(pathRes));
    RtlZeroMemory(&outcome, sizeof(outcome));
    RtlZeroMemory(&state, sizeof(state));

    request = WddmTimingRequest((ULONG)p->Input.VidPnPathUpdates, p->Input.Active ? 1 : 0,
                                ConnectionChangePathActiveForTarget(device, p->VidPnTargetId) ? 1 : 0,
                                p->Input.PreserveInherited ? 1 : 0);

    if (request == WDDM_TIMING_REQUEST_NONE) {
        outcome.Result = WDDM_TIMING_NO_WRITE;
        pathRes.Outcome = BC250_PATH_UNCHANGED;
    } else if (request == WDDM_TIMING_REQUEST_INVALID) {
        outcome.Result = WDDM_TIMING_REFUSED;
        pathRes.Outcome = BC250_PATH_REFUSED;
    } else {
        input.SourceId = 0;
        input.TargetId = p->VidPnTargetId;
        if (request == WDDM_TIMING_REQUEST_DETACH) {
            input.Flags = 0;
            input.WireFormat = 0;
            input.OutputColorSpace = 0;
        } else {
            input.WireFormat = SetTimingsWireFormat(p->SelectedWireFormat);
            input.OutputColorSpace = (ULONG)p->OutputWireColorSpace;
            input.Flags = p->Input.Active ? BC250_PATH_ACTIVE : 0u;
            if (request == WDDM_TIMING_REQUEST_POWER_OFF || request == WDDM_TIMING_REQUEST_POWER_ON)
                input.Flags |= BC250_PATH_POWER_ONLY;
            if (p->Input.PreserveInherited)
                input.Flags |= BC250_PATH_PRESERVE_INHERITED;
            if (p->Input.Active && (request == WDDM_TIMING_REQUEST_SET || request == WDDM_TIMING_REQUEST_KEEP))
                input.Flags |= BC250_PATH_BLANK_UNTIL_PLANE;
        }
        (void)DisplayPathCommit(device, SetTimings->hFunctionalVidPn, &input, 1, &pathRes);
        SetTimingsMapResult(request, p->Input.Active ? TRUE : FALSE, &pathRes, &outcome);
        if (outcome.Result == WDDM_TIMING_INCOMPLETE) {
            ConnectionChangePathForgetForTarget(device, p->VidPnTargetId);
        } else if (request == WDDM_TIMING_REQUEST_DETACH || outcome.Result == WDDM_TIMING_FAILED_OFF) {
            ConnectionChangePathSetActiveForTarget(device, p->VidPnTargetId, FALSE);
        } else if (outcome.Result == WDDM_TIMING_NO_WRITE || outcome.Result == WDDM_TIMING_WRITTEN) {
            ConnectionChangePathSetActiveForTarget(device, p->VidPnTargetId, p->Input.Active ? TRUE : FALSE);
        }
    }

    (void)ConnectionChangeApplyTargetState(device, p->VidPnTargetId, request, &outcome, &state);
    glitch = WddmTimingGlitch(request, &outcome);
    if (!WddmTimingStateValid((ULONG)p->Input.VidPnPathUpdates, p->VidPnTargetId, &state)) {
        GuardLog("set-timings: INVALID target state call %ld upd %lu id %llu st %lu",
                 call, (ULONG)p->Input.VidPnPathUpdates, state.Id, state.Status);
    }

    SetTimingsCopyState(&state, &p->TargetState);
    p->GlitchCause = glitch.Cause;
    p->GlitchEffect = glitch.Effect;
    p->GlitchDuration = glitch.Duration;
    p->Reserved = 0;
    p->Output.RecheckMPO = WddmTimingRecheckMpo(&outcome);
    SetTimings->pResultsFlags->ConnectionStatusChanges =
        ConnectionChangeMonitorCount(device) != monitorBefore ? 1u : 0u;

    firstCall = InterlockedExchange(&device->ConnectionChange.FirstSetTimingsLogged, 1) == 0;
    if (firstCall || Bc250LogFirst(call, 16) || state.Status != WDDM_CONNECTION_LINK_SUCCEEDED) {
        GuardLog("set-timings: call %ld upd %u act %u pres %u req %u out %u",
                 call, (UINT)p->Input.VidPnPathUpdates, (UINT)p->Input.Active,
                 (UINT)p->Input.PreserveInherited, (UINT)request, (UINT)pathRes.Outcome);
        GuardLog("set-timings: call %ld st %u id %llu g %u/%u/%u",
                 call, (UINT)state.Status, state.Id, (UINT)glitch.Cause,
                 (UINT)glitch.Effect, (UINT)glitch.Duration);
    }
    return STATUS_SUCCESS;
}
