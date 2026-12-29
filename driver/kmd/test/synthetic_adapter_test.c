/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* End-to-end synthetic multi-monitor adapter host harness compiling the real
 * shipping KMD and contract headers at both default capacity (4) and expanded
 * capacity (12) to verify 0, 1, 2, 4, 10, and 11 active display routes. */
#include <stdio.h>
#include <string.h>

/* Minimal host definitions for Windows types used by source_scanout.h and otg_vsync.h. */
typedef unsigned char BOOLEAN;
typedef unsigned int UINT;
typedef long LONG;
typedef unsigned long ULONG;
typedef long long LONGLONG;
typedef long long LONG64;
typedef unsigned long long ULONGLONG;
typedef ULONG D3DDDI_VIDEO_PRESENT_TARGET_ID;

typedef union _LARGE_INTEGER {
    LONGLONG QuadPart;
} LARGE_INTEGER;
typedef LARGE_INTEGER PHYSICAL_ADDRESS;

#ifndef TRUE
#define TRUE ((BOOLEAN)1)
#endif
#ifndef FALSE
#define FALSE ((BOOLEAN)0)
#endif

static __inline LONG InterlockedCompareExchange(volatile LONG* Dest, LONG Exchange, LONG Comparand)
{
    LONG prev = *Dest;

    if (prev == Comparand) *Dest = Exchange;
    return prev;
}

static __inline LONG InterlockedExchange(volatile LONG* Dest, LONG Value)
{
    LONG prev = *Dest;

    *Dest = Value;
    return prev;
}

#include "display_backend.h"
#include "source_scanout.h"
#include "otg_vsync.h"
#include "connection_change.h"
#include "bc250_scanout_caps.h"
#include "bc250_direct_flip.h"

/* Cross-header compile-time capacity checks. */
typedef char synth_sources_trailer_check[
    BC250_SCANOUT_SOURCES <= BC250_SCANOUT_CAPS_MAX_SOURCES ? 1 : -1];
typedef char synth_targets_mask_check[
    BC250_DISPLAY_MAX_TARGETS <= 31u ? 1 : -1];
typedef char synth_otgs_mask_check[
    BC250_OTG_COUNT <= 31u ? 1 : -1];
typedef char synth_conn_table_check[
    WDDM_CONNECTION_TARGETS >= BC250_DISPLAY_MAX_TARGETS ? 1 : -1];

static unsigned g_checks = 0u;
static unsigned g_failures = 0u;

#define CHECK(expr) do { \
    g_checks++; \
    if (!(expr)) { \
        g_failures++; \
        printf("FAIL line %u: %s\n", (unsigned)__LINE__, #expr); \
    } \
} while (0)

#define SYNTH_DXGI_BGRA8 87u
#define SYNTH_MODE_W     1920u
#define SYNTH_MODE_H     1080u
#define SYNTH_MODE_PITCH (SYNTH_MODE_W * 4u)
#define SYNTH_LINK_DP    10ul

typedef struct _SYNTHETIC_ADAPTER {
    BC250_DISPLAY_INVENTORY Inventory;
    BC250_SOURCE_SCANOUT Source[BC250_SCANOUT_SOURCES];
    BC250_OTG_VSYNC Otg[BC250_OTG_COUNT];
    volatile LONG OtgActiveMask;
    WDDM_CONNECTION_QUEUE ConnQueue;
    struct bc250_scanout_caps ScanoutCaps;
} SYNTHETIC_ADAPTER;

static void synth_publish_scanout_caps(SYNTHETIC_ADAPTER* a)
{
    ULONG singleSource = 0u;
    ULONG activeCount = Bc250OtgActiveSourceTopology(
        a->Otg, (ULONG)a->OtgActiveMask, a->Inventory.Sources, &singleSource);
    unsigned int topoFlags = bc250_scanout_pack_source_topology(
        a->Inventory.Sources, activeCount, singleSource);

    memset(&a->ScanoutCaps, 0, sizeof(a->ScanoutCaps));
    a->ScanoutCaps.magic = BC250_SCANOUT_CAPS_MAGIC;
    a->ScanoutCaps.version = BC250_SCANOUT_CAPS_VERSION;
    a->ScanoutCaps.size = BC250_SCANOUT_CAPS_BYTES;
    a->ScanoutCaps.flags = BC250_SCANOUT_CAPS_DIRECT_FLIP |
                           BC250_SCANOUT_CAPS_PLANE_FORMATS |
                           BC250_SCANOUT_CAPS_DESKTOP_GPU |
                           topoFlags;
    a->ScanoutCaps.post_width = SYNTH_MODE_W;
    a->ScanoutCaps.post_height = SYNTH_MODE_H;
}

static void synth_adapter_boot(SYNTHETIC_ADAPTER* a, unsigned pipes, unsigned otgs, unsigned connectors,
                               unsigned long long seed)
{
    BC250_DCN_CAPS dcnCaps;

    memset(a, 0, sizeof(*a));
    memset(&dcnCaps, 0, sizeof(dcnCaps));
    dcnCaps.Version = BC250_DCN_2_01;
    dcnCaps.Pipes = pipes;
    dcnCaps.TimingGenerators = otgs;
    a->Inventory = Bc250DisplayInventoryForCaps(
        BC250_DISPLAY_BACKEND_DCN_2_01, &dcnCaps, BC250_SCANOUT_SOURCES, connectors);
    WddmConnectionInit(&a->ConnQueue, seed);
    synth_publish_scanout_caps(a);
}

static void synth_adapter_stop_and_restart(SYNTHETIC_ADAPTER* a)
{
    ULONG k;

    for (k = 0u; k < BC250_OTG_COUNT; k++) {
        Bc250OtgUnbind(a->Otg, &a->OtgActiveMask, k);
        Bc250OtgInvalidateEpoch(a->Otg, k);
    }
    memset(a->Source, 0, sizeof(a->Source));
    WddmConnectionStartReset(&a->ConnQueue);
    synth_publish_scanout_caps(a);
}

static struct bc250_direct_flip_resource make_df_res(int opened, unsigned int vidpnSource, int implicit)
{
    struct bc250_direct_flip_resource r;

    memset(&r, 0, sizeof(r));
    r.recorded = 1;
    r.opened = opened;
    r.primary = 1;
    r.shared = opened;
    r.vidpn_source = vidpnSource;
    r.vidpn_source_implicit = implicit;
    r.width = SYNTH_MODE_W;
    r.height = SYNTH_MODE_H;
    r.pitch = SYNTH_MODE_PITCH;
    r.format = SYNTH_DXGI_BGRA8;
    r.record.Magic = BC250_SURFACE_RESOURCE_MAGIC;
    r.record.Version = BC250_SURFACE_RESOURCE_TEXTURE_VERSION;
    r.record.Shared = opened ? 1ul : 0ul;
    r.record.Access = opened
        ? (BC250_SURFACE_RESOURCE_PRIMARY | BC250_SURFACE_RESOURCE_SCANOUT)
        : BC250_SURFACE_RESOURCE_PRIMARY;
    r.record.Width = SYNTH_MODE_W;
    r.record.Height = SYNTH_MODE_H;
    r.record.Format = SYNTH_DXGI_BGRA8;
    return r;
}

static BC250_DISPLAY_INVENTORY legacy_start_inventory(
    BC250_DISPLAY_BACKEND Backend, const BC250_DCN_CAPS* Caps)
{
    BC250_DISPLAY_INVENTORY result = {0u, 0u, 0u, 0u};

    if (Backend == BC250_DISPLAY_BACKEND_DCN_2_01 && Caps && Caps->Version == BC250_DCN_2_01) {
        result.Pipes = Caps->Pipes;
        result.TimingGenerators = Caps->TimingGenerators;
        if (result.Pipes && result.TimingGenerators) {
            result.Sources = 1u;
            result.Children = 1u;
        }
    } else if (Backend == BC250_DISPLAY_BACKEND_DCN_3_1_4) {
        result.Pipes = BC250_PHX_DCN314_HUBP_COUNT;
        result.TimingGenerators = BC250_PHX_DCN314_OTG_COUNT;
        result.Sources = 2u;
        result.Children = 2u;
    }
    return result;
}

static void test_start_inventory_equivalence(void)
{
    static const BC250_DISPLAY_BACKEND backends[] = {
        BC250_DISPLAY_BACKEND_NONE,
        BC250_DISPLAY_BACKEND_DCN_2_01,
        BC250_DISPLAY_BACKEND_DCN_3_1_4,
        (BC250_DISPLAY_BACKEND)99
    };
    static const unsigned versions[] = {
        BC250_DCN_NONE,
        BC250_DCN_2_01,
        BC250_DCN_3_1_4
    };
    unsigned bi, vi, p, t;

    /* Exhaustive equivalence proof: Caps == NULL and all Pipes 0..4 x TimingGenerators 0..4
     * across every backend and DCN version (304 combinations). */
    for (bi = 0u; bi < (unsigned)(sizeof(backends) / sizeof(backends[0])); bi++) {
        BC250_DISPLAY_INVENTORY oldInv = legacy_start_inventory(backends[bi], 0);
        BC250_DISPLAY_INVENTORY newInv = Bc250DisplayStartInventory(backends[bi], 0);

        CHECK(newInv.Pipes == oldInv.Pipes &&
              newInv.TimingGenerators == oldInv.TimingGenerators &&
              newInv.Sources == oldInv.Sources &&
              newInv.Children == oldInv.Children);
        for (vi = 0u; vi < (unsigned)(sizeof(versions) / sizeof(versions[0])); vi++) {
            for (p = 0u; p <= 4u; p++) {
                for (t = 0u; t <= 4u; t++) {
                    BC250_DCN_CAPS c;

                    memset(&c, 0, sizeof(c));
                    c.Version = versions[vi];
                    c.Pipes = p;
                    c.TimingGenerators = t;
                    oldInv = legacy_start_inventory(backends[bi], &c);
                    newInv = Bc250DisplayStartInventory(backends[bi], &c);
                    CHECK(newInv.Pipes == oldInv.Pipes &&
                          newInv.TimingGenerators == oldInv.TimingGenerators &&
                          newInv.Sources == oldInv.Sources &&
                          newInv.Children == oldInv.Children);
                }
            }
        }
    }
}

static void test_inventory_and_real_hw_invariant(void)
{
    static const unsigned routeCounts[] = {0u, 1u, 2u, 4u, 10u, 11u};
    BC250_DCN_CAPS dcn201 = Bc250DcnCaps201;
    BC250_DCN_CAPS synthCaps;
    BC250_DISPLAY_INVENTORY inv;
    unsigned ci;

    /* Real hardware Bc250DisplayStartInventory exposes 1 source/child on DCN 2.01 and 2 on DCN 3.1.4. */
    inv = Bc250DisplayStartInventory(BC250_DISPLAY_BACKEND_NONE, &dcn201);
    CHECK(inv.Sources == 0u && inv.Children == 0u);
    inv = Bc250DisplayStartInventory(BC250_DISPLAY_BACKEND_DCN_2_01, &dcn201);
    CHECK(inv.Sources == 1u && inv.Children == 1u);
    inv = Bc250DisplayStartInventory(BC250_DISPLAY_BACKEND_DCN_3_1_4, 0);
    CHECK(inv.Pipes == 4u && inv.TimingGenerators == 4u && inv.Sources == 2u && inv.Children == 2u);

    /* Multi-output DCN 3.1.4 backend scales cleanly when limits are lifted (e.g. 4 sources, 3 children). */
    inv = Bc250DisplayInventoryForCaps(BC250_DISPLAY_BACKEND_DCN_3_1_4, 0, BC250_SCANOUT_SOURCES, 3u);
    CHECK(inv.Pipes == 4u && inv.TimingGenerators == 4u && inv.Sources == 4u && inv.Children == 3u);

    /* Synthetic parameterized inventory across 0, 1, 2, 4, 10, 11. */
    memset(&synthCaps, 0, sizeof(synthCaps));
    synthCaps.Version = BC250_DCN_2_01;
    for (ci = 0u; ci < (unsigned)(sizeof(routeCounts) / sizeof(routeCounts[0])); ci++) {
        unsigned n = routeCounts[ci];

        if (n > BC250_DISPLAY_MAX_TARGETS || n > BC250_SCANOUT_SOURCES || n > BC250_OTG_COUNT)
            continue;
        synthCaps.Pipes = n;
        synthCaps.TimingGenerators = n;
        inv = Bc250DisplayInventoryForCaps(BC250_DISPLAY_BACKEND_DCN_2_01, &synthCaps,
                                           BC250_SCANOUT_SOURCES, n);
        CHECK(inv.Pipes == n && inv.TimingGenerators == n);
        CHECK(inv.Sources == n && inv.Children == n);
        if (n > 0u) {
            CHECK(Bc250DisplayChildIndexForCount(inv.Children, BC250_DISPLAY_FIRST_UID) == 0);
            CHECK(Bc250DisplayChildIndexForCount(inv.Children, BC250_DISPLAY_FIRST_UID + (unsigned long)(n - 1u)) ==
                  (int)(n - 1u));
            CHECK(Bc250DisplayChildIndexForCount(inv.Children, BC250_DISPLAY_FIRST_UID + (unsigned long)n) == -1);
        }
    }

    /* Connectors < Pipes preserves full source count for MST dynamic targets. */
    synthCaps.Pipes = 4u;
    synthCaps.TimingGenerators = 4u;
    inv = Bc250DisplayInventoryForCaps(BC250_DISPLAY_BACKEND_DCN_2_01, &synthCaps,
                                       BC250_SCANOUT_SOURCES, 2u);
    CHECK(inv.Sources == 4u && inv.Children == 2u);

    /* Over-ceiling caps clamp cleanly to 15u sources (4-bit trailer) and BC250_DISPLAY_MAX_TARGETS. */
    synthCaps.Pipes = 24u;
    synthCaps.TimingGenerators = 24u;
    inv = Bc250DisplayInventoryForCaps(BC250_DISPLAY_BACKEND_DCN_2_01, &synthCaps, 32u, 40u);
    CHECK(inv.Sources == 15u && inv.Children == BC250_DISPLAY_MAX_TARGETS);
    inv = Bc250DisplayInventoryForCaps(BC250_DISPLAY_BACKEND_DCN_2_01, &synthCaps,
                                       BC250_SCANOUT_SOURCES, 40u);
    CHECK(inv.Sources == BC250_SCANOUT_SOURCES && inv.Children == BC250_DISPLAY_MAX_TARGETS);
}

static void exercise_per_source_flips_and_vsync(SYNTHETIC_ADAPTER* a, unsigned n)
{
    unsigned i;

    for (i = 0u; i < n; i++) {
        D3DDDI_VIDEO_PRESENT_TARGET_ID tid = BC250_DISPLAY_FIRST_UID + (unsigned long)i;
        BC250_SOURCE_SCANOUT* src = &a->Source[i];
        BC250_OTG_VSYNC* otg = &a->Otg[i];
        LONG expectedGen = otg->RouteGen;
        unsigned count = 0u;
        unsigned long long pid = 0ull;
        LONGLONG addr = 0x10000000ll + ((LONGLONG)i << 20);
        ULONG seq = 2u * (i + 1u);

        CHECK(Bc250OtgFindByTarget(a->Otg, (ULONG)a->OtgActiveMask, tid) == (LONG)i);
        CHECK(Bc250OtgBoundTargetForSource(a->Otg, i, 0ul) == tid);
        CHECK(Bc250OtgIsRunning(otg) == TRUE && expectedGen != 0);

        src->PrimaryAddress.QuadPart = addr;
        src->PrimarySequence = (LONG)seq;
        Bc250Mpo3Flipped(&src->Mpo3, addr, 1000ull + (unsigned long long)i, 0u);
        CHECK(Bc250OtgAckIsr(otg) == TRUE && otg->PendingAckGen == expectedGen);
        Bc250OtgRecordLatch(otg, seq);
        CHECK(Bc250OtgLatchedMatches(otg, seq) == TRUE);
        CHECK(Bc250OtgAllRunningLatched(a->Otg, i, seq) == TRUE);
        CHECK(Bc250Mpo3Report(&src->Mpo3, addr, &count, &pid) == 1u);
        CHECK(count == 1u && pid == 1000ull + (unsigned long long)i);
    }

    /* Epoch invalidation on last OTG must advance RouteGen, clear latch, and leave OTG 0 intact. */
    if (n >= 2u) {
        ULONG lastOtg = n - 1u;
        LONG prevGen = a->Otg[lastOtg].RouteGen;
        ULONG seq0 = 2u;

        Bc250OtgInvalidateEpoch(a->Otg, lastOtg);
        CHECK(a->Otg[lastOtg].RouteGen != prevGen && a->Otg[lastOtg].RouteGen != 0);
        CHECK(a->Otg[lastOtg].PendingAckGen == 0);
        CHECK(Bc250OtgHasLatched(&a->Otg[lastOtg]) == FALSE);
        CHECK(Bc250OtgLatchedMatches(&a->Otg[0], seq0) == TRUE);
    }
}

static void test_route_counts_e2e_lifecycle(void)
{
    static const unsigned routeCounts[] = {0u, 1u, 2u, 4u, 10u, 11u};
    unsigned ci;

    for (ci = 0u; ci < (unsigned)(sizeof(routeCounts) / sizeof(routeCounts[0])); ci++) {
        unsigned n = routeCounts[ci];
        SYNTHETIC_ADAPTER adapter;
        WDDM_CONNECTION_CHANGE ch;
        unsigned long long lastId = 0ull;
        ULONG expectedMask = 0u;
        ULONG singleSrc = 0u;
        ULONG activeCount;
        unsigned i;

        if (n > BC250_DISPLAY_MAX_TARGETS || n > BC250_SCANOUT_SOURCES || n > BC250_OTG_COUNT)
            continue;

        synth_adapter_boot(&adapter, BC250_OTG_COUNT, BC250_OTG_COUNT, BC250_DISPLAY_MAX_TARGETS, 500ull);

        /* Hotplug n monitors and verify monotonic connection change IDs. */
        for (i = 0u; i < n; i++) {
            unsigned long tid = BC250_DISPLAY_FIRST_UID + (unsigned long)i;
            int rc = WddmConnectionAppendMonitor(&adapter.ConnQueue, tid, 1, SYNTH_LINK_DP, &ch);
            CHECK(rc == WDDM_CONNECTION_QUEUED && ch.Id > lastId && ch.TargetId == tid);
            lastId = ch.Id;
            expectedMask |= (1u << i);
        }
        for (i = 0u; i < n; i++) {
            CHECK(WddmConnectionPop(&adapter.ConnQueue, &ch) == 1);
            CHECK(ch.TargetId == BC250_DISPLAY_FIRST_UID + (unsigned long)i);
        }
        CHECK(WddmConnectionPop(&adapter.ConnQueue, &ch) == 0);

        /* Bind n routes directly via shipping otg_vsync.h + connection_change.h helpers. */
        for (i = 0u; i < n; i++) {
            unsigned long tid = BC250_DISPLAY_FIRST_UID + (unsigned long)i;
            Bc250OtgBind(adapter.Otg, &adapter.OtgActiveMask, i, tid, i);
            CHECK(WddmConnectionAppendLink(&adapter.ConnQueue, tid, 1, &ch) == WDDM_CONNECTION_QUEUED);
            CHECK(ch.Id > lastId);
            lastId = ch.Id;
        }
        /* Out-of-range OTG bind must be ignored cleanly without altering ActiveMask. */
        Bc250OtgBind(adapter.Otg, &adapter.OtgActiveMask, BC250_OTG_COUNT,
                     BC250_DISPLAY_FIRST_UID + BC250_OTG_COUNT, 0u);

        synth_publish_scanout_caps(&adapter);
        CHECK((ULONG)adapter.OtgActiveMask == expectedMask);

        activeCount = Bc250OtgActiveSourceTopology(
            adapter.Otg, (ULONG)adapter.OtgActiveMask, adapter.Inventory.Sources, &singleSrc);
        CHECK(activeCount == n);
        CHECK(bc250_scanout_source_count(&adapter.ScanoutCaps) == adapter.Inventory.Sources);

        /* DirectFlip trailer check: admitted ONLY at n == 1, stood down at 0, 2, 4, 10, 11. */
        {
            struct bc250_direct_flip_resource cli = make_df_res(1, BC250_VIDPN_SOURCE_UNINITIALIZED, 0);
            struct bc250_direct_flip_resource comp = make_df_res(0, 0u, 0);
            struct bc250_direct_flip_resource oobCli = make_df_res(1, BC250_SCANOUT_SOURCES, 0);

            if (n == 1u) {
                CHECK(bc250_scanout_single_source(&adapter.ScanoutCaps) == 1);
                CHECK(bc250_scanout_single_active_source(&adapter.ScanoutCaps) == 0u);
                CHECK(bc250_direct_flip_supported(&adapter.ScanoutCaps, &cli, &comp, 0u) == 1);
                CHECK(bc250_direct_flip_reason(&adapter.ScanoutCaps, &oobCli, &comp, 0u) ==
                      BC250_DIRECT_FLIP_VIDPN_SOURCE);
            } else {
                CHECK(bc250_scanout_single_source(&adapter.ScanoutCaps) == 0);
                CHECK((adapter.ScanoutCaps.flags & BC250_SCANOUT_CAPS_MULTI_SOURCE) != 0u);
                CHECK(bc250_direct_flip_reason(&adapter.ScanoutCaps, &cli, &comp, 0u) ==
                      BC250_DIRECT_FLIP_VIDPN_SOURCE);
            }
        }

        if (n > 0u) {
            exercise_per_source_flips_and_vsync(&adapter, n);
        }

        /* Stop -> fresh Start: zero stale events, zero active OTGs, strictly monotonic change IDs. */
        {
            unsigned long long idBeforeStop = adapter.ConnQueue.NextId;

            synth_adapter_stop_and_restart(&adapter);
            CHECK(adapter.OtgActiveMask == 0);
            CHECK(adapter.ConnQueue.Count == 0ul);
            CHECK(adapter.ConnQueue.NextId == idBeforeStop);
            CHECK(bc250_scanout_single_source(&adapter.ScanoutCaps) == 0);

            /* Re-reporting monitor 0 after fresh Start must queue again with strictly higher ID. */
            CHECK(WddmConnectionAppendMonitor(&adapter.ConnQueue, BC250_DISPLAY_FIRST_UID, 1, SYNTH_LINK_DP, &ch) ==
                  WDDM_CONNECTION_QUEUED);
            CHECK(ch.Id >= idBeforeStop && ch.Id > lastId);
        }
    }

    /* Out-of-range child UID and SourceId refused cleanly across shipping helpers. */
    {
        SYNTHETIC_ADAPTER adapter;
        ULONG singleSrc = 0u;

        synth_adapter_boot(&adapter, BC250_OTG_COUNT, BC250_OTG_COUNT, BC250_DISPLAY_MAX_TARGETS, 900ull);
        CHECK(Bc250DisplayChildIndexForCount(adapter.Inventory.Children,
                                            BC250_DISPLAY_FIRST_UID + BC250_DISPLAY_MAX_TARGETS) == -1);
        Bc250OtgBind(adapter.Otg, &adapter.OtgActiveMask, 0u, BC250_DISPLAY_FIRST_UID, BC250_SCANOUT_SOURCES);
        CHECK(Bc250OtgActiveSourceTopology(adapter.Otg, (ULONG)adapter.OtgActiveMask,
                                           adapter.Inventory.Sources, &singleSrc) == 0u);
    }
}

static void test_clone_and_nonzero_surviving_source_direct_flip(void)
{
    SYNTHETIC_ADAPTER adapter;
    unsigned fullN = BC250_DISPLAY_MAX_TARGETS >= 10u ? 10u : BC250_DISPLAY_MAX_TARGETS;
    unsigned surviving = fullN - 1u; /* source 9 at cap=12, source 3 at cap=4 */
    unsigned i;

    synth_adapter_boot(&adapter, BC250_OTG_COUNT, BC250_OTG_COUNT, BC250_DISPLAY_MAX_TARGETS, 1200ull);

    for (i = 0u; i < fullN; i++) {
        Bc250OtgBind(adapter.Otg, &adapter.OtgActiveMask, i,
                     BC250_DISPLAY_FIRST_UID + (unsigned long)i, i);
    }
    synth_publish_scanout_caps(&adapter);
    CHECK(bc250_scanout_single_source(&adapter.ScanoutCaps) == 0);

    /* Collapse to 1 surviving non-zero source (e.g. source 9) cloned across 2 OTGs. */
    for (i = 0u; i + 2u < fullN; i++) {
        Bc250OtgUnbind(adapter.Otg, &adapter.OtgActiveMask, i);
    }
    Bc250OtgBind(adapter.Otg, &adapter.OtgActiveMask, surviving - 1u,
                 BC250_DISPLAY_FIRST_UID + (unsigned long)(surviving - 1u), surviving);
    Bc250OtgBind(adapter.Otg, &adapter.OtgActiveMask, surviving,
                 BC250_DISPLAY_FIRST_UID + (unsigned long)surviving, surviving);
    synth_publish_scanout_caps(&adapter);
    CHECK(Bc250OtgRunningCloneCount(adapter.Otg, surviving) == 2u);
    CHECK(bc250_scanout_single_source(&adapter.ScanoutCaps) == 1);
    CHECK(bc250_scanout_single_active_source(&adapter.ScanoutCaps) == surviving);

    /* DirectFlip admits surviving non-zero source and implicit compositor, refuses source 0 & OOB. */
    {
        struct bc250_direct_flip_resource cliUninit = make_df_res(1, BC250_VIDPN_SOURCE_UNINITIALIZED, 0);
        struct bc250_direct_flip_resource cliSurv = make_df_res(1, surviving, 0);
        struct bc250_direct_flip_resource compSurv = make_df_res(0, surviving, 0);
        struct bc250_direct_flip_resource compImp = make_df_res(0, BC250_VIDPN_SOURCE_UNINITIALIZED, 1);
        struct bc250_direct_flip_resource compZero = make_df_res(0, 0u, 0);

        CHECK(bc250_direct_flip_supported(&adapter.ScanoutCaps, &cliUninit, &compSurv, 0u) == 1);
        CHECK(bc250_direct_flip_supported(&adapter.ScanoutCaps, &cliSurv, &compSurv, 0u) == 1);
        CHECK(bc250_direct_flip_supported(&adapter.ScanoutCaps, &cliUninit, &compImp, 0u) == 1);
        CHECK(bc250_direct_flip_reason(&adapter.ScanoutCaps, &cliUninit, &compZero, 0u) ==
              BC250_DIRECT_FLIP_VIDPN_SOURCE);
    }

    /* Clone latch requires both running OTGs to latch before retiring. */
    {
        ULONG otgA = surviving - 1u;
        ULONG otgB = surviving;

        Bc250OtgRecordLatch(&adapter.Otg[otgA], 10u);
        CHECK(Bc250OtgAllRunningLatched(adapter.Otg, surviving, 10u) == FALSE);
        Bc250OtgRecordLatch(&adapter.Otg[otgB], 10u);
        CHECK(Bc250OtgAllRunningLatched(adapter.Otg, surviving, 10u) == TRUE);

        /* Unplugging one clone target leaves surviving clone target & DirectFlip intact. */
        Bc250OtgUnbind(adapter.Otg, &adapter.OtgActiveMask, otgA);
        synth_publish_scanout_caps(&adapter);
        CHECK(Bc250OtgRunningCloneCount(adapter.Otg, surviving) == 1u);
        CHECK(bc250_scanout_single_source(&adapter.ScanoutCaps) == 1);
        CHECK(bc250_scanout_single_active_source(&adapter.ScanoutCaps) == surviving);
    }
}

static void test_otg_stop_resume_and_invalidation_isolation(void)
{
    SYNTHETIC_ADAPTER adapter;
    ULONG baseMask = 0u;
    LONG panelRouteGenBefore;
    LONG highRouteGenBefore;
    ULONG singleSrc = 0u;
    unsigned baseN = BC250_DISPLAY_MAX_TARGETS >= 11u ? 10u : (BC250_DISPLAY_MAX_TARGETS - 1u);
    unsigned i;

    synth_adapter_boot(&adapter, BC250_OTG_COUNT, BC250_OTG_COUNT, BC250_DISPLAY_MAX_TARGETS, 2000ull);
    for (i = 0u; i < baseN; i++) {
        Bc250OtgBind(adapter.Otg, &adapter.OtgActiveMask, i,
                     BC250_DISPLAY_FIRST_UID + (unsigned long)i, i);
        baseMask |= (1u << i);
    }
    panelRouteGenBefore = adapter.Otg[0].RouteGen;

    /* Expand 10 -> 11 (or 3 -> 4 at default cap), stop & resume OTG baseN, and flush pending invalidation. */
    Bc250OtgBind(adapter.Otg, &adapter.OtgActiveMask, baseN,
                 BC250_DISPLAY_FIRST_UID + (unsigned long)baseN, baseN);
    CHECK((ULONG)adapter.OtgActiveMask == (baseMask | (1u << baseN)));
    CHECK(Bc250OtgActiveSourceTopology(adapter.Otg, (ULONG)adapter.OtgActiveMask,
                                       adapter.Inventory.Sources, &singleSrc) == baseN + 1u);

    Bc250OtgSetRunning(adapter.Otg, baseN, FALSE);
    CHECK(Bc250OtgIsBound(&adapter.Otg[baseN]) == TRUE && Bc250OtgIsRunning(&adapter.Otg[baseN]) == FALSE);
    CHECK(Bc250OtgBoundTargetForSource(adapter.Otg, baseN, 0ul) ==
          BC250_DISPLAY_FIRST_UID + (unsigned long)baseN);
    CHECK(Bc250OtgActiveSourceTopology(adapter.Otg, (ULONG)adapter.OtgActiveMask,
                                       adapter.Inventory.Sources, &singleSrc) == baseN);
    CHECK(adapter.Otg[0].RouteGen == panelRouteGenBefore);

    Bc250OtgSetRunning(adapter.Otg, baseN, TRUE);
    highRouteGenBefore = adapter.Otg[baseN].RouteGen;
    Bc250OtgMarkInvalidationPending(adapter.Otg, baseN);
    CHECK(Bc250OtgAnyInvalidationPending(adapter.Otg) == TRUE);
    CHECK(Bc250OtgAckIsr(&adapter.Otg[baseN]) == FALSE);
    Bc250OtgFlushPendingLocked(adapter.Otg);
    CHECK(Bc250OtgAnyInvalidationPending(adapter.Otg) == FALSE);
    CHECK(adapter.Otg[baseN].RouteGen != highRouteGenBefore && adapter.Otg[baseN].RouteGen != 0);
    CHECK(adapter.Otg[0].RouteGen == panelRouteGenBefore);

    /* Unbind OTG baseN returns OtgActiveMask cleanly to baseMask without touching panel OTG 0. */
    Bc250OtgUnbind(adapter.Otg, &adapter.OtgActiveMask, baseN);
    CHECK((ULONG)adapter.OtgActiveMask == baseMask);
    CHECK(Bc250OtgIsBound(&adapter.Otg[baseN]) == FALSE);
    CHECK(adapter.Otg[0].RouteGen == panelRouteGenBefore);
}

int main(void)
{
    test_start_inventory_equivalence();
    test_inventory_and_real_hw_invariant();
    test_route_counts_e2e_lifecycle();
    test_clone_and_nonzero_surviving_source_direct_flip();
    test_otg_stop_resume_and_invalidation_isolation();
    printf("synthetic adapter (cap=%u/%u/%u): %u checks, %u failures\n",
           (unsigned)BC250_SCANOUT_SOURCES,
           (unsigned)BC250_DISPLAY_MAX_TARGETS,
           (unsigned)BC250_OTG_COUNT,
           g_checks, g_failures);
    return g_failures ? 1 : 0;
}
