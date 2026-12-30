/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* source_scanout.h - what one video present source shows, and what it still owes to Windows.
 *
 * The flip transaction, the writer sections and the VSync reports of wddm.c own these fields. They write them under
 * the interrupt lock L of message 0 (docs/design/vidpn-flip.md section 7.2). One exception: the retained power pause
 * sets PrimaryNeedsRestore after the flips stopped. A reader without L uses PrimarySequence as described below.
 * Two sources can show the same address, so an address alone does not say whose flip a report completes.
 *
 * The including file supplies the Windows types. The driver and the flip test share this one definition. */
#ifndef BC250_SOURCE_SCANOUT_H
#define BC250_SOURCE_SCANOUT_H

/* Largest known display block (DCN 3.1.4 has 4 pipes/OTGs; DCN 2.01 has 2). Active count is Wddm->SourceCount.
 * Bounded by 15u to match the 4-bit source_count / single_active_source fields in bc250_scanout_caps.h. */
#ifndef BC250_SCANOUT_SOURCES
#define BC250_SCANOUT_SOURCES 4u
#endif
typedef char bc250_scanout_sources_limit_check[
    (BC250_SCANOUT_SOURCES >= 1u && BC250_SCANOUT_SOURCES <= 15u) ? 1 : -1];

#ifndef BC250_SCANOUT_SOURCES_ONLY

#include "mpo3_track.h"

/* Named source id for a writer that does not carry its source id yet; later multi-monitor wiring replaces each use. */
#define BC250_SCANOUT_SOURCE_UNBOUND 0u

typedef struct _BC250_SOURCE_SCANOUT {
    /* The published primary: the newest request that the driver answered with success, programmed or deposited. */
    PHYSICAL_ADDRESS PrimaryAddress;    /* 0 = none */
    PHYSICAL_ADDRESS PreviousPrimaryAddress; /* last shown address before PrimaryAddress; 0 = none */
    ULONGLONG PrimaryBytes;
    ULONG PrimaryPitch;
    ULONG PrimaryPlaneFormat;           /* plane_format.h; 0 = none yet */
    UINT PrimarySegment;
    volatile LONG PrimarySequence;      /* even = published, odd = in change; a reader never waits for an even value */
    volatile LONG PrimaryProgrammedSequence; /* the PrimarySequence of the last hardware write that succeeded */
    BOOLEAN PrimaryNeedsRestore;        /* the hardware can show another address than the published one */

    /* The writer that owns the pipe between Begin and End. */
    BOOLEAN WriterActive;               /* PrimarySequence is odd for it */
    BOOLEAN WriterReady;                /* the retirement of the old surface was proved outside L, then stored under L */
    BOOLEAN WriterResumed;              /* the writer called Resume: a drained readback does not count any more */
    BOOLEAN WriterDeposit;              /* a flip was deposited during this writer, with the hardware flips off */
    ULONG WriterKind;                   /* BC250_WRITER_* */
    ULONG WriterEpoch;                  /* adapter/route lifecycle epoch stamped when this writer claimed the source */
    ULONG DepositSequence;              /* counts the deposits, so that End can see which one is the newest */

    /* What the next VSync reports still have to complete. */
    BOOLEAN DesiredOwed;                /* the published primary is a next-VSync success that no report carried yet */
    BOOLEAN RetireOwed;                 /* End could not program an owed flip: a software report completes it */
    PHYSICAL_ADDRESS RetireAddress;     /* the address of that report */
    volatile ULONG StoppedRouteEpoch;   /* 0 = none; (even PrimarySequence | 1u) = deferred DPC check for stopped route */
    D3DDDI_VIDEO_PRESENT_TARGET_ID LastTargetId; /* last known bound target UID for this source; 0 = unset */
    BC250_MPO3_TRACK Mpo3;              /* plane 0 of the MPO3 DDIs, completed by its PresentId */

    /* The BC250_WDDM_OBJECT::Serial of the application allocation that the plane reads; 0 = none. It is not the
     * pointer: a refused programming restores the earlier value, and that object can be freed by then. A serial is
     * never used again, so DestroyAllocation can only match the object that the plane reads. */
    volatile LONG64 ScanoutObject;

    /* The same serial for a flip that was accepted while no route of this source runs, with the address its
     * restore has to program. The plane has not received that surface yet, and the restore can be minutes away,
     * so both records are live at once: the plane still names the one it last received, and the restore still
     * needs the one it will program. Only WddmPendingScanoutTake, WddmPendingScanoutPromote and
     * WddmPendingScanoutDrop (wddm.c) write this pair; read the rule above them before you add a fourth. */
    volatile LONG64 PendingScanoutObject;
    ULONGLONG PendingScanoutAddress;

    /* Per-source committed mode dimensions (0 = unset; falls back to adapter display dimensions). */
    ULONG ModeWidth;
    ULONG ModeHeight;
} BC250_SOURCE_SCANOUT;

/* Pick the post_width/post_height published in bc250_scanout_caps. When exactly one source is active and has
 * recorded per-source mode dimensions, publish that source's dimensions instead of source 0's global fallback. */
static __inline void Bc250ScanoutSourceDimensions(
    const BC250_SOURCE_SCANOUT* Sources, ULONG SourceCount, ULONG ActiveSources, ULONG SingleActiveSource,
    ULONG FallbackWidth, ULONG FallbackHeight, unsigned int* OutWidth, unsigned int* OutHeight)
{
    ULONG width = FallbackWidth;
    ULONG height = FallbackHeight;
    if (Sources != 0 && ActiveSources == 1u &&
        SingleActiveSource < SourceCount && SingleActiveSource < BC250_SCANOUT_SOURCES &&
        Sources[SingleActiveSource].ModeWidth != 0u && Sources[SingleActiveSource].ModeHeight != 0u)
    {
        width = Sources[SingleActiveSource].ModeWidth;
        height = Sources[SingleActiveSource].ModeHeight;
    }
    if (OutWidth != 0) *OutWidth = (unsigned int)width;
    if (OutHeight != 0) *OutHeight = (unsigned int)height;
}

#endif /* BC250_SCANOUT_SOURCES_ONLY */

#endif
