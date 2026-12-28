/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#ifndef PHOENIX_GFX_FLOOR_H
#define PHOENIX_GFX_FLOOR_H

#include "../phoenix/include/nagi_phoenix_api.h"

/* Time is in 100 ns units. Count separate bursts, not all the IBs in one submit.
 * The GART flush timer cannot observe draws with an unchanged mapping. */
#define PHX_FLOOR_QUIET 1000000ULL
#define PHX_FLOOR_STEP    10000ULL
#define PHX_FLOOR_TRIES       3u

typedef struct {
    uint64_t First, Last, Epoch;
    uint32_t Min, Max, Requested, Current;
    uint32_t Count, Serial, Applied, Failed, Uncertain, Retries;
} PHX_FLOOR;

static __inline int PhxFloorConfigure(PHX_FLOOR *f, uint32_t mhz)
{
    if (!f->Min || f->Max <= f->Min ||
        (mhz && (mhz < f->Min || mhz > f->Max || f->Failed))) return 0;
    if (f->Requested != mhz || f->Failed) {
        ++f->Serial;
        f->Requested = mhz;
        f->Count = 0;
        f->Retries = 0;
        if (!mhz && !f->Uncertain) f->Failed = 0;
    }
    return 1;
}

static __inline int PhxFloorSubmit(PHX_FLOOR *f, uint64_t now)
{
    if (!f->Requested || f->Failed) return 0;
    if (!f->Count || now - f->Last >= PHX_FLOOR_QUIET ||
        (f->Count < 3 && now - f->First >= PHX_FLOOR_QUIET)) {
        f->First = f->Last = now;
        f->Count = 1;
        return 0;
    }
    if (now - f->Last < PHX_FLOOR_STEP) return 0;
    f->Last = now;
    if (f->Count >= 3) return 0;
    return ++f->Count == 3;
}

static __inline uint32_t PhxFloorTarget(const PHX_FLOOR *f, uint64_t now)
{
    return !f->Failed && f->Requested && f->Count >= 3 && now - f->Last < PHX_FLOOR_QUIET
               ? f->Requested : f->Min;
}

/* A failed write may have reached the SMU. Disable raises and restore even
 * when the last confirmed minimum was already the firmware default. */
static __inline void PhxFloorComplete(PHX_FLOOR *f, uint32_t mhz, int ok)
{
    if (ok) {
        f->Current = mhz;
        f->Uncertain = f->Retries = 0;
    } else {
        f->Failed = f->Uncertain = 1;
        f->Requested = f->Count = 0;
        if (mhz == f->Min) ++f->Retries;
    }
}

/* Return zero when no timer is needed. A request can change during an RPC. */
static __inline uint64_t PhxFloorDelay(PHX_FLOOR *f, uint64_t now)
{
    uint32_t target = PhxFloorTarget(f, now);
    if (f->Uncertain) return f->Retries < PHX_FLOOR_TRIES ? (f->Retries ? PHX_FLOOR_QUIET : 1) : 0;
    if (target != f->Current) return 1;
    if (!f->Failed) f->Applied = f->Serial;
    return target == f->Min ? 0 : PHX_FLOOR_QUIET - (now - f->Last);
}

#endif
