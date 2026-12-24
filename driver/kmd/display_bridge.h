/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* External display bridge vtable interface (Phase 2.1 skeleton).
 * Per-device mutable bridge state lives in the heap-allocated DisplayBridgeContext
 * owned by BC250_DEVICE (zero file-scope mutable globals). Direct DCN platforms
 * (BC-250) leave DisplayBridgeOps == NULL and DisplayBridgeContext == NULL. */
#pragma once
#if !defined(_NTIFS_) && !defined(_NTDDK_)
#include <ntddk.h>
#include <dispmprt.h>
#endif

struct _BC250_DEVICE;
struct _BC250_EDID_INFO;

typedef enum _BC250_BRIDGE_KIND {
    BC250_BRIDGE_NONE = 0,
    BC250_BRIDGE_PS5_FLAVA3 = 2,    /* HDMI 2.1 bridge, DP_SEC_AUD_N = 0x80000 */
    BC250_BRIDGE_PS5_VERDE = 3      /* Slim/late bridge, DP_SEC_AUD_N = 0x8000 */
} BC250_BRIDGE_KIND;

typedef struct _BC250_BRIDGE_AUDIO_CONFIG {
    ULONG Channels;         /* 2..8 LPCM channels */
    ULONG SampleRateHz;     /* 32000, 44100, 48000, 88200, 96000, 176400, 192000 */
    ULONG BitsPerSample;    /* 16, 20, or 24 */
    ULONG PixelClockKhz;    /* Active video pixel clock in kHz for ACR N/CTS */
    BOOLEAN Muted;          /* TRUE = mute bridge audio output; FALSE = configure & unmute */
} BC250_BRIDGE_AUDIO_CONFIG;

typedef struct _BC250_DISPLAY_BRIDGE_OPS {
    /* PASSIVE_LEVEL, StartDevice: allocate per-device bridge context, query platform/UEFI vars,
     * detect active DIG instance (0 or 1), configure Device->DpAudio.AudN. */
    NTSTATUS (*Start)(struct _BC250_DEVICE* Device, _Outptr_ PVOID* Context);

    /* PASSIVE_LEVEL, StopDevice / RemoveDevice: quiesce workers/waiters, free Context. */
    void (*Stop)(struct _BC250_DEVICE* Device, _In_opt_ PVOID Context);

    /* PASSIVE_LEVEL, D3 -> D0 / D0 -> D3 transitions. */
    NTSTATUS (*Suspend)(struct _BC250_DEVICE* Device, _In_ PVOID Context);
    NTSTATUS (*Resume)(struct _BC250_DEVICE* Device, _In_ PVOID Context);

    /* QueryChildStatus: reports live presence (FALSE while unplugged/replugging). */
    BOOLEAN (*IsConnected)(struct _BC250_DEVICE* Device, _In_ PVOID Context);

    /* Query EDID snapshot owned by Context (read-only copy). */
    NTSTATUS (*GetEdid)(struct _BC250_DEVICE* Device, _In_ PVOID Context,
                        _Out_writes_bytes_(Capacity) UCHAR* Buffer, ULONG Capacity,
                        _Out_ ULONG* BytesWritten);

    /* CommitVidPn timing transition via external bridge + DCN pipe update. */
    NTSTATUS (*CommitMode)(struct _BC250_DEVICE* Device, _In_ PVOID Context,
                           _In_ const D3DKMDT_VIDEO_SIGNAL_INFO* Signal);

    /* Returns bridge-specific DP_SEC_AUD_N (0x80000 for FLAVA3, 0x8000 otherwise). */
    ULONG (*DpAudioN)(struct _BC250_DEVICE* Device, _In_ PVOID Context);

    /* PASSIVE_LEVEL: mute/unmute external HDMI bridge video output (safe teardown / blanking). */
    NTSTATUS (*BlankOutput)(struct _BC250_DEVICE* Device, _In_ PVOID Context, BOOLEAN Blank);

    /* PASSIVE_LEVEL (never under audio spinlock): configure or mute bridge HDMI audio + InfoFrame. */
    NTSTATUS (*ConfigureAudio)(struct _BC250_DEVICE* Device, _In_ PVOID Context,
                               _In_ const BC250_BRIDGE_AUDIO_CONFIG* Config);
} BC250_DISPLAY_BRIDGE_OPS;
