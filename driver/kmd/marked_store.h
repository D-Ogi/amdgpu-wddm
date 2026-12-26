/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* marked_store.h - stored values that are safe only together.
 *
 * Each write of the state store reaches the disk by itself, so a store of several values can stop after any of them:
 * a power cut, a bugcheck, a write that is refused. The CPU settings and the GPU curve must not be mixed. The clock
 * limit of one set with the undervolt of another is a pair that nobody tried.
 *
 * Both have a pending mark, and a start that finds the mark drops the set. So the mark goes to the disk first and goes
 * away last. A store that stops in the middle costs the settings, never the machine. After an error the caller must
 * leave the mark alone: it is what makes the next start drop the rest.
 */
#ifndef BC250_MARKED_STORE_H
#define BC250_MARKED_STORE_H

typedef struct _BC250_STORED_VALUE {
    PCWSTR Name;
    ULONG Value;
    BOOLEAN Present;        /* FALSE deletes the value */
} BC250_STORED_VALUE;

/* PASSIVE_LEVEL. Success means that every value is on the disk and the mark is gone. */
static NTSTATUS MarkedStore(PCWSTR Pending, ULONG Mark, const BC250_STORED_VALUE* Values, ULONG Count)
{
    NTSTATUS status = GuardStoreSetting(Pending, Mark);
    ULONG i;
    for (i = 0; i < Count && NT_SUCCESS(status); i++)
        status = Values[i].Present ? GuardStoreSetting(Values[i].Name, Values[i].Value)
                                   : GuardDeleteSetting(Values[i].Name);
    return NT_SUCCESS(status) ? GuardDeleteSetting(Pending) : status;
}

/* After an error: TRUE when the next start will drop the values, FALSE when it will read them. The store stops at the
 * first error, so without the mark they are still the values of before. A mark that cannot be read counts as there. */
static BOOLEAN MarkedStoreDropped(PCWSTR Pending)
{
    ULONG mark = 0;
    return GuardQuerySetting(Pending, &mark) != STATUS_OBJECT_NAME_NOT_FOUND;
}

#endif
