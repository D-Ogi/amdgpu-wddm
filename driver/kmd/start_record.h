/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* start_record.h - the per-adapter start record and the AddDevice record of guard.c (BD-122 section), as a
 * level-zero caller reads them in memory.
 *
 * guard.c writes the start record into the registry (StartRecord, read by the installation's tools) and keeps
 * each adapter's own result, status, step names, display start, failure mark, and detail in BC250_DEVICE.StartRecord,
 * plus a bounded lock-free PDO-keyed mirror for level-zero DxgkDdiCollectDiagnosticInfo calls with hAdapter == NULL
 * (diag_collect.c, docs/design/collect-diagnostic-info.md). So does the AddDevice record, which exists only in
 * memory: dxgkrnl asks for the reason of a failed AddDevice through the same DDI.
 *
 * Plain C with no WDK types, so that the builder (diag_info.c) and the host tests include it as it is. A step name
 * is a pointer to a UTF-16 literal of the driver image: in C, the wchar_t of MSVC and the WCHAR of the WDK are
 * unsigned short, so the PCWSTR of guard.c converts to it without a cast.
 */
#ifndef BC250_START_RECORD_H
#define BC250_START_RECORD_H

/* The Result of the start record (guard.c, the rule above GuardRecordStartAttempt), in memory. NONE: no start of this
 * image has written a record yet. */
#define BC250_START_RESULT_NONE     0u
#define BC250_START_RESULT_ATTEMPT  1u      /* "attempt": the newest start neither failed nor finished */
#define BC250_START_RESULT_STARTED  2u      /* "started" */
#define BC250_START_RESULT_FAILED   3u      /* "failed": a step of Bc250StartDevice failed (stage 91) */
#define BC250_START_RESULT_GUARD    4u      /* "guard": the boot-loop guard refused the start (stage 90) */

#define BC250_START_DETAIL_CHARS    320u
#define BC250_START_RECORD_SLOTS    8u      /* matches BC250_ADAPTER_OWNER_SLOTS */

typedef enum BC250_START_RESULT_STATE {
    Bc250StartResultNone    = BC250_START_RESULT_NONE,
    Bc250StartResultAttempt = BC250_START_RESULT_ATTEMPT,
    Bc250StartResultStarted = BC250_START_RESULT_STARTED,
    Bc250StartResultFailed  = BC250_START_RESULT_FAILED,
    Bc250StartResultGuard   = BC250_START_RESULT_GUARD
} BC250_START_RESULT_STATE;

/* The AddDevice record. NONE: the record does not name the device object that the caller asked about. */
#define BC250_ADD_RESULT_NONE       0u
#define BC250_ADD_RESULT_ADDED      1u
#define BC250_ADD_RESULT_REFUSED    2u

typedef struct BC250_START_RECORD_VIEW {
    unsigned long Result;           /* BC250_START_RESULT_* */
    long Status;                    /* the NTSTATUS of a failure or a refusal, 0 otherwise */
    unsigned long DisplayStart;     /* BC250_DISPLAY_START_* (display_start.h) of the newest start */
    const unsigned short* Step;     /* the step of Bc250StartDevice, NULL when none was named */
    const unsigned short* SubStep;  /* the step inside WddmStart / GpuStartupInitialize, NULL when none */
} BC250_START_RECORD_VIEW;

typedef struct BC250_ADD_RECORD_VIEW {
    unsigned long Result;           /* BC250_ADD_RESULT_* */
    long Status;                    /* what Bc250AddDevice returned */
    const unsigned short* Step;     /* the call that refused the device object, NULL for an added one */
} BC250_ADD_RECORD_VIEW;

/* The word of the registry record for each result, and "none". */
static __inline const char* Bc250StartResultName(unsigned long Result)
{
    switch (Result) {
    case BC250_START_RESULT_ATTEMPT: return "attempt";
    case BC250_START_RESULT_STARTED: return "started";
    case BC250_START_RESULT_FAILED: return "failed";
    case BC250_START_RESULT_GUARD: return "guard";
    default: return "none";
    }
}

static __inline const char* Bc250AddResultName(unsigned long Result)
{
    return Result == BC250_ADD_RESULT_ADDED ? "added" : Result == BC250_ADD_RESULT_REFUSED ? "refused" : "none";
}

#endif
