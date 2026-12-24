/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Per-adapter state store context (ADR 0022).
// Kept free of WDK-only headers so kernel code and Win32 host tests share the exact layout.
#pragma once
#include "../state/transfer.h"
#include "board_settings_policy.h"

typedef struct _DRIVER_STATE_ADAPTER {
    HANDLE Root, Generation, Data, Volatile;
    BOOLEAN HasActive, ForeignActive, FactoryPrepared, UsingAdapterSubtree;
    volatile LONG Ready, InvalidGroups, BoardAllowed;
    AMDGPU_TRANSFER_HEADER AcceptedTransfer, FactoryReceipt;
    PVOID Candidate;
    ULONG CandidateBytes;
    unsigned char DeviceHash[32];
    WCHAR RootPath[BC250_STATE_ADAPTER_SUBPATH_CHARS];
} DRIVER_STATE_ADAPTER;
