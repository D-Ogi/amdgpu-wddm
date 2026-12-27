/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* start_mark.h - what one start knows about the pending mark of a request.
 *
 * A request that can stop a machine (the clock governor, the stored voltage curve, the 40 compute units) goes to the
 * disk as pending before the start uses it. A healthy start takes the mark away and stores the request as confirmed.
 * A start that finds the mark falls back. The three states exclude each other, so they are one value.
 */
#ifndef BC250_START_MARK_H
#define BC250_START_MARK_H

typedef enum _BC250_START_MARK {
    BC250_START_MARK_NONE = 0,      /* the start uses no such request, or it gave the request up */
    BC250_START_MARK_PENDING,       /* this start wrote the mark, and nobody confirmed the start yet */
    BC250_START_MARK_CONFIRMED      /* a healthy start confirmed the request: this one or an earlier one */
} BC250_START_MARK;

/* What the log line of a start adds for its mark. */
static __inline const char* Bc250StartMarkText(BC250_START_MARK Mark)
{
    return Mark == BC250_START_MARK_PENDING ? ", pending" : Mark == BC250_START_MARK_CONFIRMED ? ", confirmed earlier" : "";
}

#endif
