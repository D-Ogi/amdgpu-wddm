/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Per-device PlayStation 5 (AMD Oberon) display bridge platform adapter.
 * Binds BC250_DISPLAY_BRIDGE_OPS onto BC250_DEVICE strictly for BC250_PLATFORM_PS5_OBERON
 * with BC250_DISPLAY_EXTERNAL_BRIDGE. Zero file-scope mutable globals, GuardReadSetting only. */
#pragma once

#include "display_bridge.h"
#include "ps5_bridge.h"

struct _BC250_DEVICE;

/* Pool tag for per-device PS5 bridge context (non-paged, NX). */
#define BC250_PS5_BRIDGE_TAG '5B2B'

/* Binds Device->DisplayBridgeOps when Device->Profile->PlatformKind == BC250_PLATFORM_PS5_OBERON
 * and DisplayRoute == BC250_DISPLAY_EXTERNAL_BRIDGE.
 * Returns TRUE if bound, FALSE if not applicable (BC-250, Viola, unknown, or NULL profile).
 * Zero hardware access, zero allocation, zero globals. */
BOOLEAN Ps5PlatformBind(struct _BC250_DEVICE* Device);

/* Pure helper (host-testable): detect active DIG/DP instance (0 or 1) from BAR5 register snapshots.
 * Returns 0 for DIG0, 1 for DIG1, or -1 if neither or both streams are ambiguously active. */
int Bc250Ps5DetectDigInstance(unsigned long Dp0VidStreamCntl, unsigned long Dp1VidStreamCntl,
                              unsigned long Dig0BeCntl, unsigned long Dig1BeCntl);
