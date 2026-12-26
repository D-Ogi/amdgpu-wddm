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

/* What the next start finds after a store. */
typedef enum _BC250_STORE_LEFT {
    StoreLeftOld,           /* the values of before: the store stopped before it touched them */
    StoreLeftNothing,       /* the mark is there, or can be there: the start drops whatever the values are */
    StoreLeftNew            /* all the new values, and no mark */
} BC250_STORE_LEFT;

/* PASSIVE_LEVEL. Success means that every value is on the disk and the mark is gone. After an error *Left has the
 * answer, from the step that failed. The values are not read back: a read can fail as well, and a set that has some of
 * its values is the mix that the mark is there to prevent. */
static NTSTATUS MarkedStore(PCWSTR Pending, ULONG Mark, const BC250_STORED_VALUE* Values, ULONG Count,
                            BC250_STORE_LEFT* Left)
{
    NTSTATUS status = GuardStoreSetting(Pending, Mark);
    ULONG i;
    if (!NT_SUCCESS(status)) {
        *Left = DriverStateAbsent(Pending) ? StoreLeftOld : StoreLeftNothing;
        return status;
    }
    *Left = StoreLeftNothing;
    for (i = 0; i < Count && NT_SUCCESS(status); i++)
        status = Values[i].Present ? GuardStoreSetting(Values[i].Name, Values[i].Value)
                                   : GuardDeleteSetting(Values[i].Name);
    if (!NT_SUCCESS(status)) return status;
    status = GuardDeleteSetting(Pending);
    /* A delete that only did not reach the disk: the values are in force, unless a power cut brings the mark back. */
    if (NT_SUCCESS(status) || DriverStateAbsent(Pending)) *Left = StoreLeftNew;
    return status;
}

static PCSTR StoreLeftName(BC250_STORE_LEFT Left)
{
    return Left == StoreLeftOld ? "finds the values of before" : Left == StoreLeftNew ? "finds the new values" :
                                                                                        "drops them";
}

#endif
