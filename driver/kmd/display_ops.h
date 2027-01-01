/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once

/* Single-point display backend dispatch table selected from Device->DisplayBackend.
 * Every slot is non-NULL so callers dispatch directly without backend conditionals or
 * extra BC250_DEVICE fields. */
typedef struct _BC250_DISPLAY_OPS {
    NTSTATUS (*FlipSourceAddressShaped)(_Inout_ BC250_DEVICE* Device, _In_ const BC250_FLIP_REQ* Req,
                                        _Out_opt_ ULONGLONG* PhysicalOut, _Out_ BOOLEAN* Wrote);
    ULONG (*ImmediateObserve)(_Inout_ BC250_DEVICE* Device, ULONGLONG CardAddress, ULONGLONG Physical,
                              LONGLONG ProgramStartQpc, LONGLONG ProgramEndQpc,
                              _In_ volatile LONG* Generation, ULONG ExpectedGeneration, ULONG Flags);
    NTSTATUS (*SetVisibilityCore)(_Inout_ BC250_DEVICE* Device, BOOLEAN Visible, BOOLEAN OsRequest,
                                  _Out_opt_ BOOLEAN* Touched);
    NTSTATUS (*WriterBridge)(_Inout_ BC250_DEVICE* Device, _In_ volatile LONG* Generation,
                             ULONG ExpectedGeneration, _Out_ BOOLEAN* Wrote,
                             _Out_ BC250_DCN_WRITER_BRIDGE* Bridge);
    BOOLEAN (*ExternalConnected)(_In_ const BC250_DEVICE* Device, ULONG Children);
    void (*SetExternalHpd)(_Inout_ BC250_DEVICE* Device, BOOLEAN Enable, ULONG Children);
    BOOLEAN (*OfferTargetModes)(_In_ const BC250_DEVICE* Device,
                                D3DKMDT_HVIDPNTARGETMODESET hSet,
                                _In_ const DXGK_VIDPNTARGETMODESET_INTERFACE* Set,
                                _Out_ NTSTATUS* OutStatus);
    BOOLEAN (*MatchRefreshSignal)(_In_ const BC250_DEVICE* Device,
                                  _In_ const D3DKMDT_VIDEO_SIGNAL_INFO* Target);
    BOOLEAN (*RecommendMonitorModes)(_Inout_ BC250_DEVICE* Device,
                                     _In_ const DXGKARG_RECOMMENDMONITORMODES* Recommend,
                                     _Out_ NTSTATUS* OutStatus);
    BOOLEAN (*UpdateExternalPath)(_In_ const BC250_DEVICE* Device,
                                  _In_ const D3DKMDT_VIDPN_PRESENT_PATH* Path,
                                  _Out_ NTSTATUS* OutStatus);
    BOOLEAN (*QueryBackendEdid)(_Inout_ BC250_DEVICE* Device, ULONG ChildUid,
                                _Inout_ PDXGK_DEVICE_DESCRIPTOR DeviceDescriptor,
                                _Out_ NTSTATUS* OutStatus);
} BC250_DISPLAY_OPS;

const BC250_DISPLAY_OPS* Bc250DisplayOpsOf(_In_opt_ const BC250_DEVICE* Device);
