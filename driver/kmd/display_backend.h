/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Explicit per-adapter display backend selection and capability gating.
 * Pure C, WDK-free so both KMD and host unit tests compile the exact same rules. */
#ifndef BC250_DISPLAY_BACKEND_H
#define BC250_DISPLAY_BACKEND_H

#include "dcn_caps.h"
#include "phoenix_dcn314_counts.h"

typedef enum _BC250_DISPLAY_BACKEND {
    BC250_DISPLAY_BACKEND_NONE = 0,      /* Render-only (0 sources, 0 children) or unsupported display IP */
    BC250_DISPLAY_BACKEND_DCN_2_01 = 1,  /* Cyan Skillfish / Oberon DCN 2.01 display backend */
    BC250_DISPLAY_BACKEND_DCN_3_1_4 = 2,    /* Phoenix DCN 3.1.4 */
    BC250_DISPLAY_BACKEND_DCN_3_1_4_GOP = 3 /* Inherited framebuffer only, no external route */
} BC250_DISPLAY_BACKEND;

/* Select the per-adapter display backend once at StartDevice from the admitted DisplayRoute
 * (0 == BC250_DISPLAY_NONE) and per-IP display capability row. Fails closed to NONE for any
 * unknown or unimplemented display IP. */
static inline BC250_DISPLAY_BACKEND Bc250DisplayBackendSelect(
    unsigned DisplayRoute,
    const BC250_DCN_CAPS* DcnCaps)
{
    if (DisplayRoute == 0u || DcnCaps == 0)
        return BC250_DISPLAY_BACKEND_NONE;
    if (DcnCaps->Version == BC250_DCN_2_01)
        return BC250_DISPLAY_BACKEND_DCN_2_01;
    if (DcnCaps->Version == BC250_DCN_3_1_4)
        return BC250_DISPLAY_BACKEND_DCN_3_1_4;
    return BC250_DISPLAY_BACKEND_NONE;
}

/* Profile-aware backend selection that also admits inherited-SDR DCN 3.1.4 when DcnCaps is NULL
 * (keeping Bc250DisplayBackendAllowsDcn201() == 0 and Bc250DisplayBackendShouldCapWddm21() == 0). */
static inline BC250_DISPLAY_BACKEND Bc250DisplayBackendSelectForProfile(
    unsigned DisplayRoute,
    unsigned ProfileDcnVersion,
    const BC250_DCN_CAPS* DcnCaps)
{
    BC250_DISPLAY_BACKEND selected = Bc250DisplayBackendSelect(DisplayRoute, DcnCaps);
    if (selected != BC250_DISPLAY_BACKEND_NONE)
        return selected;
    if (DisplayRoute != 0u && ProfileDcnVersion == BC250_DCN_3_1_4)
        return BC250_DISPLAY_BACKEND_DCN_3_1_4;
    return BC250_DISPLAY_BACKEND_NONE;
}

static inline int Bc250DisplayBackendIsPhoenix(BC250_DISPLAY_BACKEND Backend)
{
    return Backend == BC250_DISPLAY_BACKEND_DCN_3_1_4 || Backend == BC250_DISPLAY_BACKEND_DCN_3_1_4_GOP;
}

/* Nonzero when the adapter exposes an active display backend (sources/children > 0). */
static inline int Bc250DisplayBackendHasDisplay(BC250_DISPLAY_BACKEND Backend)
{
    return Backend == BC250_DISPLAY_BACKEND_DCN_2_01 ||
           Bc250DisplayBackendIsPhoenix(Backend);
}

/* Keep the hardware inventory separate from the
 * admitted Windows topology. An inherited panel has no DCN 2.01 row. */
typedef struct BC250_DISPLAY_INVENTORY {
    unsigned Pipes, TimingGenerators;
    unsigned Sources, Children;
} BC250_DISPLAY_INVENTORY;

/* The first Windows route keeps its UID across starts. Zero means no child
 * in this inventory. Do not mask inputs to the 24 bits of a change record. */
#define BC250_DISPLAY_FIRST_UID   0x250001ul
#ifndef BC250_DISPLAY_MAX_TARGETS
#define BC250_DISPLAY_MAX_TARGETS 4u
#endif
typedef char bc250_display_max_targets_limit_check[
    (BC250_DISPLAY_MAX_TARGETS >= 1u && BC250_DISPLAY_MAX_TARGETS <= 31u) ? 1 : -1];

/* Derive the admitted Windows source and child inventory from hardware display
 * backend and DCN caps, bounded by MaxSources (<= 15u, 4-bit scan-out caps
 * ceiling) and MaxChildren (<= BC250_DISPLAY_MAX_TARGETS). Sources equals
 * min(Pipes, TimingGenerators, sourceCap) and is intentionally not capped by
 * MaxChildren so DisplayPort MST dynamic targets can share a physical connector. */
static inline BC250_DISPLAY_INVENTORY Bc250DisplayInventoryForCaps(
    BC250_DISPLAY_BACKEND Backend, const BC250_DCN_CAPS* Caps,
    unsigned MaxSources, unsigned MaxChildren)
{
    BC250_DISPLAY_INVENTORY result = {0u, 0u, 0u, 0u};
    unsigned sourceCap = MaxSources <= 15u ? MaxSources : 15u;
    unsigned childCap = MaxChildren < BC250_DISPLAY_MAX_TARGETS
        ? MaxChildren : BC250_DISPLAY_MAX_TARGETS;
    unsigned sources;

    if (Backend == BC250_DISPLAY_BACKEND_DCN_2_01 && Caps && Caps->Version == BC250_DCN_2_01) {
        result.Pipes = Caps->Pipes;
        result.TimingGenerators = Caps->TimingGenerators;
    } else if (Bc250DisplayBackendIsPhoenix(Backend)) {
        result.Pipes = BC250_PHX_DCN314_HUBP_COUNT;
        result.TimingGenerators = BC250_PHX_DCN314_OTG_COUNT;
    }
    if (result.Pipes && result.TimingGenerators && sourceCap && childCap) {
        sources = result.Pipes < result.TimingGenerators ? result.Pipes : result.TimingGenerators;
        if (sources > sourceCap) sources = sourceCap;
        result.Sources = sources;
        result.Children = childCap;
    }
    return result;
}

static inline BC250_DISPLAY_INVENTORY Bc250DisplayStartInventory(
    BC250_DISPLAY_BACKEND Backend, const BC250_DCN_CAPS* Caps)
{
    if (Backend == BC250_DISPLAY_BACKEND_DCN_3_1_4)
        return Bc250DisplayInventoryForCaps(Backend, Caps, 2u, 2u);
    /* DCN 2.01 and GOP-only fallback expose just the inherited route. */
    return Bc250DisplayInventoryForCaps(Backend, Caps, 1u, 1u);
}

static inline unsigned long Bc250DisplayChildUid(BC250_DISPLAY_BACKEND Backend, const BC250_DCN_CAPS* Caps)
{
    return Bc250DisplayStartInventory(Backend, Caps).Children == 1u ? BC250_DISPLAY_FIRST_UID : 0ul;
}

static inline int Bc250DisplayChildIndexForCount(unsigned Children, unsigned long Uid)
{
    unsigned count = Children < BC250_DISPLAY_MAX_TARGETS ? Children : BC250_DISPLAY_MAX_TARGETS;
    if (Uid < BC250_DISPLAY_FIRST_UID) return -1;
    if ((Uid - BC250_DISPLAY_FIRST_UID) >= count) return -1;
    return (int)(Uid - BC250_DISPLAY_FIRST_UID);
}

static inline int Bc250DisplayChildIndex(BC250_DISPLAY_BACKEND Backend, const BC250_DCN_CAPS* Caps,
                                         unsigned long Uid)
{
    return Bc250DisplayChildIndexForCount(Bc250DisplayStartInventory(Backend, Caps).Children, Uid);
}

static inline int Bc250DisplayHasChild(BC250_DISPLAY_BACKEND Backend, const BC250_DCN_CAPS* Caps,
                                       unsigned long Uid)
{
    return Bc250DisplayChildIndex(Backend, Caps, Uid) >= 0;
}

/* Nonzero ONLY for the DCN 2.01 backend. Every DCN 2.01 register/DDI path checks this
 * before touching hardware or DCN 2.01 state so non-DCN-2.01 adapters cannot reach it. */
static inline int Bc250DisplayBackendAllowsDcn201(BC250_DISPLAY_BACKEND Backend)
{
    return Backend == BC250_DISPLAY_BACKEND_DCN_2_01;
}

/* Nonzero when an active display backend's IP row marks SetTimingsFromVidPn NONE and therefore
 * caps WDDMVersion at 2.1. Render-only adapters (Backend == NONE) never take the display-IP clamp
 * so they remain at WDDM 2.9 cleanly. */
static inline int Bc250DisplayBackendShouldCapWddm21(
    BC250_DISPLAY_BACKEND Backend,
    const BC250_DCN_CAPS* DcnCaps)
{
    return Bc250DisplayBackendHasDisplay(Backend) && Bc250DcnCapsSetTimingsCap21(DcnCaps);
}

static inline const char* Bc250DisplayBackendName(BC250_DISPLAY_BACKEND Backend)
{
    switch (Backend) {
    case BC250_DISPLAY_BACKEND_NONE:      return "none";
    case BC250_DISPLAY_BACKEND_DCN_2_01:  return "dcn-2.01";
    case BC250_DISPLAY_BACKEND_DCN_3_1_4: return "dcn-3.1.4";
    case BC250_DISPLAY_BACKEND_DCN_3_1_4_GOP: return "dcn-3.1.4-gop";
    default:                              return "unknown";
    }
}

#endif /* BC250_DISPLAY_BACKEND_H */
