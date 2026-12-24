/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include <ntddk.h>
#include "adapter_owner.h"

static void* volatile AdapterSlots[BC250_ADAPTER_OWNER_SLOTS];
static KSPIN_LOCK AdapterMutateLock;    /* zero-initialized BSS KSPIN_LOCK is free on Windows */
static volatile LONG AdapterPoisoned;
static volatile LONG AdapterMaxLive = 1;

unsigned AdapterOwnerGetLimit(void)
{
    LONG cur = InterlockedCompareExchange(&AdapterMaxLive, 0, 0);
    if (cur < 1) return 1u;
    if ((unsigned)cur > BC250_ADAPTER_OWNER_SLOTS) return BC250_ADAPTER_OWNER_SLOTS;
    return (unsigned)cur;
}

int AdapterOwnerClaim(void* identity)
{
    unsigned i, live = 0, freeSlot = BC250_ADAPTER_OWNER_SLOTS;
    unsigned limit;
    int claimed = 0;
    KIRQL irql;

    if (!identity) return 0;
    KeAcquireSpinLock(&AdapterMutateLock, &irql);
    if (InterlockedCompareExchange(&AdapterPoisoned, 0, 0) == 0) {
        limit = AdapterOwnerGetLimit();
        for (i = 0; i < BC250_ADAPTER_OWNER_SLOTS; i++) {
            void* cur = InterlockedCompareExchangePointer(&AdapterSlots[i], NULL, NULL);
            if (cur == identity) {
                freeSlot = BC250_ADAPTER_OWNER_SLOTS;
                live = limit;
                break;
            }
            if (cur != NULL) {
                live++;
            } else if (freeSlot == BC250_ADAPTER_OWNER_SLOTS) {
                freeSlot = i;
            }
        }
        if (live < limit && freeSlot < BC250_ADAPTER_OWNER_SLOTS) {
            (void)InterlockedExchangePointer(&AdapterSlots[freeSlot], identity);
            claimed = 1;
        }
    }
    KeReleaseSpinLock(&AdapterMutateLock, irql);
    return claimed;
}

int AdapterOwnerIs(void* identity)
{
    unsigned i;

    if (!identity) return 0;
    for (i = 0; i < BC250_ADAPTER_OWNER_SLOTS; i++) {
        if (InterlockedCompareExchangePointer(&AdapterSlots[i], NULL, NULL) == identity)
            return 1;
    }
    return 0;
}

void AdapterOwnerRelease(void* identity, int uncertain)
{
    unsigned i;
    KIRQL irql;

    if (!identity) return;
    KeAcquireSpinLock(&AdapterMutateLock, &irql);
    for (i = 0; i < BC250_ADAPTER_OWNER_SLOTS; i++) {
        if (InterlockedCompareExchangePointer(&AdapterSlots[i], NULL, NULL) == identity) {
            if (uncertain)
                (void)InterlockedExchange(&AdapterPoisoned, 1);
            (void)InterlockedExchangePointer(&AdapterSlots[i], NULL);
            break;
        }
    }
    KeReleaseSpinLock(&AdapterMutateLock, irql);
}

unsigned AdapterOwnerSetLimit(unsigned maxAdapters)
{
    unsigned clamped = maxAdapters;
    LONG prev;
    KIRQL irql;

    if (clamped < 1u) clamped = 1u;
    if (clamped > BC250_ADAPTER_OWNER_SLOTS) clamped = BC250_ADAPTER_OWNER_SLOTS;
    KeAcquireSpinLock(&AdapterMutateLock, &irql);
    prev = InterlockedExchange(&AdapterMaxLive, (LONG)clamped);
    KeReleaseSpinLock(&AdapterMutateLock, irql);
    return prev > 0 ? (unsigned)prev : 1u;
}

unsigned AdapterOwnerCount(void)
{
    unsigned i, count = 0;

    for (i = 0; i < BC250_ADAPTER_OWNER_SLOTS; i++) {
        if (InterlockedCompareExchangePointer(&AdapterSlots[i], NULL, NULL) != NULL)
            count++;
    }
    return count;
}
