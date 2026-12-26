/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// GPU DWM interop switches of one adapter (interop.c). The start
// policy is interop_policy.c; this is what the miniport keeps around it: the session marker's life and the
// snapshot the escape and the summary read.
#pragma once
#include "interop_policy.h"

typedef struct _BC250_INTEROP_SNAP {
    ULONG Flags;                            // BC250_INTEROP_FLAG_*
    ULONG Requested, Effective, Reason, ClosedReason;
    ULONG BlitSetting, CddSetting;
    ULONG BootId, SessionBootId;
    ULONG Users, Marks, Unmarks, MarkFailures;
    ULONG PreviousEnd, LastEnd;
    ULONGLONG Generation;
} BC250_INTEROP_SNAP;

typedef struct _BC250_INTEROP_STATE {
    KMUTEX Lock;                            // start, user begin/end, stop, power: PASSIVE_LEVEL registry transitions
    KSPIN_LOCK SnapLock;                    // Snap, read by the escape and the summary
    struct bc250_interop_session Session;   // under Lock: users, marked (InteropSession has a use), down
    LIST_ENTRY Link;                        // in the power callback's list from InteropStart to InteropStop/Remove
    BOOLEAN Listed;                         // under the list's lock
    BC250_INTEROP_SNAP Work;                // under Lock
    BC250_INTEROP_SNAP Snap;                // under SnapLock, a copy of Work
} BC250_INTEROP_STATE;
