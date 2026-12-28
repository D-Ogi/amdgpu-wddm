/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* otg_vsync.h - per-timing-generator (OTG) VSync routing and epoch state.
 *
 * Each active timing generator carries its own Windows VidPnTargetId, feeding VidPnSourceId, strictly monotonic
 * non-zero RouteGen token, and one atomic PendingAckGen handoff from ISR to DPC. Binding, unbinding, retargeting,
 * and hardware epoch invalidation advance RouteGen under the interrupt lock L without ever resetting it to zero,
 * preventing token reuse across bind/unbind cycles.
 *
 * The including file supplies the Windows types and interlocked primitives. The driver and host tests share this
 * single definition. */
#ifndef BC250_OTG_VSYNC_H
#define BC250_OTG_VSYNC_H

#ifndef BC250_OTG_COUNT
#define BC250_OTG_COUNT 4u
#endif

typedef struct _BC250_OTG_VSYNC {
    BOOLEAN Bound;
    D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId;
    ULONG SourceId;
    volatile LONG RouteGen;         /* strictly monotonic non-zero token (0 only before first bind; skips 0 on wrap) */
    volatile LONG PendingAckGen;    /* 0 = no pending ACK; single atomic (pending + RouteGen) handoff from ISR to DPC */
    LARGE_INTEGER SoftwareLastQpc;  /* per-OTG software timer phase when VidPnFlipEnabled == 0 */
} BC250_OTG_VSYNC;

static __inline LONG Bc250OtgNextGen(LONG Current)
{
    ULONG next = (ULONG)Current + 1u;
    if (next == 0u) next = 1u;
    return (LONG)next;
}

static __inline void Bc250OtgBind(BC250_OTG_VSYNC* Otgs, volatile LONG* ActiveMask, ULONG OtgIndex,
                                  D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId, ULONG SourceId)
{
    BC250_OTG_VSYNC* otg;
    LONG nextGen;
    ULONG mask;

    if (Otgs == NULL || ActiveMask == NULL || OtgIndex >= BC250_OTG_COUNT) return;
    otg = &Otgs[OtgIndex];
    otg->TargetId = TargetId;
    otg->SourceId = SourceId;
    nextGen = Bc250OtgNextGen(InterlockedCompareExchange(&otg->RouteGen, 0, 0));
    InterlockedExchange(&otg->RouteGen, nextGen);
    InterlockedExchange(&otg->PendingAckGen, 0);
    otg->SoftwareLastQpc.QuadPart = 0;
    otg->Bound = TRUE;
    mask = (ULONG)InterlockedCompareExchange(ActiveMask, 0, 0) | (1u << OtgIndex);
    InterlockedExchange(ActiveMask, (LONG)mask);
}

static __inline void Bc250OtgUnbind(BC250_OTG_VSYNC* Otgs, volatile LONG* ActiveMask, ULONG OtgIndex)
{
    BC250_OTG_VSYNC* otg;
    LONG nextGen;
    ULONG mask;

    if (Otgs == NULL || ActiveMask == NULL || OtgIndex >= BC250_OTG_COUNT) return;
    otg = &Otgs[OtgIndex];
    mask = (ULONG)InterlockedCompareExchange(ActiveMask, 0, 0) & ~(1u << OtgIndex);
    InterlockedExchange(ActiveMask, (LONG)mask);
    otg->Bound = FALSE;
    nextGen = Bc250OtgNextGen(InterlockedCompareExchange(&otg->RouteGen, 0, 0));
    InterlockedExchange(&otg->RouteGen, nextGen);
    InterlockedExchange(&otg->PendingAckGen, 0);
    otg->SoftwareLastQpc.QuadPart = 0;
}

static __inline void Bc250OtgInvalidateEpoch(BC250_OTG_VSYNC* Otgs, ULONG OtgIndex)
{
    BC250_OTG_VSYNC* otg;
    LONG nextGen;

    if (Otgs == NULL || OtgIndex >= BC250_OTG_COUNT) return;
    otg = &Otgs[OtgIndex];
    nextGen = Bc250OtgNextGen(InterlockedCompareExchange(&otg->RouteGen, 0, 0));
    InterlockedExchange(&otg->RouteGen, nextGen);
    InterlockedExchange(&otg->PendingAckGen, 0);
    otg->SoftwareLastQpc.QuadPart = 0;
}

static __inline BOOLEAN Bc250OtgAckIsr(BC250_OTG_VSYNC* Otg)
{
    LONG gen;

    if (Otg == NULL || !Otg->Bound) return FALSE;
    gen = Otg->RouteGen;
    if (gen == 0) return FALSE;
    InterlockedExchange(&Otg->PendingAckGen, gen);
    return TRUE;
}

static __inline LONG Bc250OtgFindByTarget(const BC250_OTG_VSYNC* Otgs, ULONG ActiveMask,
                                          D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId)
{
    ULONG k;

    if (Otgs == NULL) return -1;
    for (k = 0u; k < BC250_OTG_COUNT; k++)
    {
        if ((ActiveMask & (1u << k)) != 0u && Otgs[k].Bound && Otgs[k].TargetId == TargetId)
            return (LONG)k;
    }
    return -1;
}

#endif
