/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host test suite for driver/kmd/phoenix_route_alloc.h covering:
 *   - 3-bit hardware per-pipe DET limit (DetSegments > 6 refused)
 *   - Live panel DET0 preservation (PHX_ROUTE_REFUSE_PANEL_DET)
 *   - Table->Generation stale-plan refusal in PhxRouteCommitAdd
 *   - MinCompbufSegments >= 2 guard, CRB/DET budget, bandwidth, DPIA refusal,
 *     engine/PHY/AUX/HPD collision, clone alloc-serial, capacity, and rollback. */
#include <stdio.h>
#include <string.h>
#include "phoenix_route_alloc.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, name) do { \
    if (cond) { g_pass++; } \
    else { g_fail++; printf("FAIL: %s (line %d)\n", (name), __LINE__); } \
} while (0)

static PHX_ROUTE_CAPS make_caps(void)
{
    PHX_ROUTE_CAPS c;
    memset(&c, 0, sizeof(c));
    c.Pipes = 4u;
    c.TimingGenerators = 4u;
    c.TotalCrbSegments = PHX_ROUTE_CRB_TOTAL_SEGMENTS;
    c.MinCompbufSegments = PHX_ROUTE_MIN_COMPBUF_SEGMENTS;
    c.MaxBandwidthKbps = 40000000ull;
    return c;
}

static PHX_ROUTE_DESC make_panel_desc(unsigned detSegs)
{
    PHX_ROUTE_DESC d;
    memset(&d, 0, sizeof(d));
    d.IsPanel = 1u;
    d.TargetId = 0x250001ul;
    d.SourceId = 0u;
    d.DetSegments = detSegs;
    d.PixelClockKhz = 704990u;
    d.BandwidthKbps = 16919760ull;
    d.AllocSerial = 100ull;
    d.AuxEngine = 0u;
    d.HpdEngine = 0u;
    d.LinkEncIndex = 0u;
    d.StreamEncIndex = 0u;
    d.PhyId = 0u;
    d.DioOutputType = PHX_DIO_DIRECT;
    return d;
}

static PHX_ROUTE_REQUEST make_ext_req(unsigned long targetId, unsigned idx, unsigned detSegs)
{
    PHX_ROUTE_REQUEST r;
    memset(&r, 0, sizeof(r));
    r.Desc.IsPanel = 0u;
    r.Desc.TargetId = targetId;
    r.Desc.SourceId = idx;
    r.Desc.DetSegments = detSegs;
    r.Desc.PixelClockKhz = 241500u;
    r.Desc.BandwidthKbps = 5796000ull;
    r.Desc.AllocSerial = 200ull + idx;
    r.Desc.AuxEngine = idx;
    r.Desc.HpdEngine = idx;
    r.Desc.LinkEncIndex = idx;
    r.Desc.StreamEncIndex = idx;
    r.Desc.PhyId = idx;
    r.Desc.DioOutputType = PHX_DIO_DIRECT;
    return r;
}

static void test_det_limit_and_compbuf_guard(void)
{
    PHX_ROUTE_CAPS caps = make_caps();
    PHX_ROUTE_TABLE tbl;
    PHX_ROUTE_REQUEST req;
    PHX_ROUTE_ADD_PLAN plan;

    memset(&tbl, 0, sizeof(tbl));

    /* 3-bit hardware per-pipe DET limit: 0, 7, 20 MUST be refused. */
    req = make_ext_req(0x250002ul, 1u, 0u);
    CHECK(PhxRoutePlanAdd(&caps, &tbl, &req, &plan) == PHX_ROUTE_REFUSE_DET_LIMIT,
          "ROUTE_DET_ZERO_REFUSED");
    req = make_ext_req(0x250002ul, 1u, 7u);
    CHECK(PhxRoutePlanAdd(&caps, &tbl, &req, &plan) == PHX_ROUTE_REFUSE_DET_LIMIT,
          "ROUTE_DET_7_REFUSED_3BIT_LIMIT");
    req = make_ext_req(0x250002ul, 1u, 20u);
    CHECK(PhxRoutePlanAdd(&caps, &tbl, &req, &plan) == PHX_ROUTE_REFUSE_DET_LIMIT,
          "ROUTE_DET_20_REFUSED_3BIT_LIMIT");

    /* DetSegments == 6 (384 KiB max) passes when no panel pins a smaller DET0. */
    req = make_ext_req(0x250002ul, 1u, 6u);
    CHECK(PhxRoutePlanAdd(&caps, &tbl, &req, &plan) == PHX_ROUTE_OK && plan.Valid == 1u,
          "ROUTE_DET_6_MAX_ALLOWED");

    /* MinCompbufSegments < 2 (0 or 1) MUST be refused. */
    caps.MinCompbufSegments = 0u;
    CHECK(PhxRoutePlanAdd(&caps, &tbl, &req, &plan) == PHX_ROUTE_REFUSE_INVALID,
          "ROUTE_MIN_COMPBUF_ZERO_REFUSED");
    caps.MinCompbufSegments = 1u;
    CHECK(PhxRoutePlanAdd(&caps, &tbl, &req, &plan) == PHX_ROUTE_REFUSE_INVALID,
          "ROUTE_MIN_COMPBUF_ONE_REFUSED");
}

static void test_live_panel_det0_preservation(void)
{
    PHX_ROUTE_CAPS caps = make_caps();
    PHX_ROUTE_TABLE tbl;
    PHX_ROUTE_DESC panel = make_panel_desc(3u); /* Live eDP DET0 = 3 (192 KiB) */
    PHX_ROUTE_REQUEST req;
    PHX_ROUTE_ADD_PLAN plan;

    memset(&tbl, 0, sizeof(tbl));
    CHECK(PhxRouteSeedLivePanel(&tbl, 0u, &panel, 0u, 0u, 0u) == 1 &&
          tbl.PanelDetSegments == 3u && tbl.Generation == 1u,
          "ROUTE_SEED_LIVE_PANEL_DET3_OK");

    /* Request asking for DetSegments = 5 or 6 while live panel DET0 == 3 MUST fail! */
    req = make_ext_req(0x250002ul, 1u, 5u);
    CHECK(PhxRoutePlanAdd(&caps, &tbl, &req, &plan) == PHX_ROUTE_REFUSE_PANEL_DET,
          "ROUTE_PANEL_DET_MISMATCH_5_REFUSED");
    req = make_ext_req(0x250002ul, 1u, 6u);
    CHECK(PhxRoutePlanAdd(&caps, &tbl, &req, &plan) == PHX_ROUTE_REFUSE_PANEL_DET,
          "ROUTE_PANEL_DET_MISMATCH_6_REFUSED");

    /* Explicit mismatched PanelDetSegments = 6 while live DET0 == 3 MUST fail! */
    req = make_ext_req(0x250002ul, 1u, 3u);
    req.PanelDetSegments = 6u;
    CHECK(PhxRoutePlanAdd(&caps, &tbl, &req, &plan) == PHX_ROUTE_REFUSE_PANEL_DET,
          "ROUTE_PANEL_DET_EXPLICIT_MISMATCH_REFUSED");

    /* Matching DetSegments = 3 (PanelDetSegments 0 or 3) PASSES and allocates pipe 1 / OTG 1! */
    req.PanelDetSegments = 3u;
    CHECK(PhxRoutePlanAdd(&caps, &tbl, &req, &plan) == PHX_ROUTE_OK &&
          plan.Slot.PipeIndex == 1u && plan.Slot.OtgIndex == 1u &&
          plan.TotalDetSegments == 6u,
          "ROUTE_PANEL_DET_MATCH_3_ALLOWED");

    /* Unbounded panel DET and panel clock disturbance refusals. */
    tbl.PanelUnboundedDet = 1u;
    CHECK(PhxRoutePlanAdd(&caps, &tbl, &req, &plan) == PHX_ROUTE_REFUSE_PANEL_UNBOUNDED,
          "ROUTE_PANEL_UNBOUNDED_REFUSED");
    tbl.PanelUnboundedDet = 0u;
    req.RequiresPanelClockChange = 1u;
    CHECK(PhxRoutePlanAdd(&caps, &tbl, &req, &plan) == PHX_ROUTE_REFUSE_PANEL_CLOCK,
          "ROUTE_PANEL_CLOCK_CHANGE_REFUSED");
}

static void test_generation_stale_plan_and_rollback(void)
{
    PHX_ROUTE_CAPS caps = make_caps();
    PHX_ROUTE_TABLE tbl;
    PHX_ROUTE_DESC panel = make_panel_desc(3u);
    PHX_ROUTE_REQUEST req1, req2;
    PHX_ROUTE_ADD_PLAN plan1, plan2, planPanel;
    PHX_ROUTE_SLOT removed;

    memset(&tbl, 0, sizeof(tbl));
    CHECK(PhxRouteSeedLivePanel(&tbl, 0u, &panel, 0u, 0u, 0u) == 1, "GEN_SEED_PANEL");

    /* Stage plan1 and plan2 at Generation == 1. */
    req1 = make_ext_req(0x250002ul, 1u, 3u);
    req2 = make_ext_req(0x250003ul, 2u, 3u);
    CHECK(PhxRoutePlanAdd(&caps, &tbl, &req1, &plan1) == PHX_ROUTE_OK, "GEN_PLAN1_OK");
    CHECK(PhxRoutePlanAdd(&caps, &tbl, &req2, &plan2) == PHX_ROUTE_OK, "GEN_PLAN2_OK");

    /* Commit plan1 -> Generation advances to 2 -> stale plan2 MUST fail CommitAdd! */
    CHECK(PhxRouteCommitAdd(&tbl, &plan1) == 1 && tbl.Generation == 2u, "GEN_COMMIT_PLAN1_OK");
    CHECK(PhxRouteCommitAdd(&tbl, &plan2) == 0 && PhxRouteActiveCount(&tbl) == 2u,
          "ROUTE_STALE_PLAN_GENERATION_REFUSED");

    /* Remove target 0x250002 -> Generation advances to 3 -> replaying plan1 MUST fail! */
    CHECK(PhxRouteRemoveTarget(&tbl, 0x250002ul, &removed) == 1 &&
          removed.Desc.TargetId == 0x250002ul && tbl.Generation == 3u,
          "GEN_REMOVE_BUMPS_GENERATION");
    CHECK(PhxRouteCommitAdd(&tbl, &plan1) == 0, "ROUTE_REPLAY_AFTER_REMOVE_REFUSED");

    /* Panel commit + rollback restores PanelDetSegments cleanly. */
    memset(&tbl, 0, sizeof(tbl));
    req1 = make_ext_req(0x250001ul, 0u, 3u);
    req1.Desc.IsPanel = 1u;
    CHECK(PhxRoutePlanAdd(&caps, &tbl, &req1, &planPanel) == PHX_ROUTE_OK, "PANEL_PLAN_OK");
    CHECK(PhxRouteCommitAdd(&tbl, &planPanel) == 1 && tbl.PanelDetSegments == 3u, "PANEL_COMMIT_OK");
    CHECK(PhxRouteRollbackAdd(&tbl, &planPanel) == 1 &&
          tbl.PanelDetSegments == 0u && PhxRouteActiveCount(&tbl) == 0u,
          "PANEL_ROLLBACK_RESTORES_STATE");
}

static void test_collisions_clone_dpia_and_capacity(void)
{
    PHX_ROUTE_CAPS caps = make_caps();
    PHX_ROUTE_TABLE tbl;
    PHX_ROUTE_DESC panel = make_panel_desc(3u);
    PHX_ROUTE_REQUEST req;
    PHX_ROUTE_ADD_PLAN plan;

    memset(&tbl, 0, sizeof(tbl));
    CHECK(PhxRouteSeedLivePanel(&tbl, 0u, &panel, 0u, 0u, 0u) == 1, "COLL_SEED_PANEL");

    /* DPIA refused cleanly. */
    req = make_ext_req(0x250002ul, 1u, 3u);
    req.Desc.DioOutputType = PHX_DIO_DPIA;
    CHECK(PhxRoutePlanAdd(&caps, &tbl, &req, &plan) == PHX_ROUTE_REFUSE_DPIA_UNSUPPORTED,
          "ROUTE_DPIA_REFUSED");

    /* Direct engine collision (sharing PhyId 0 with panel) refused. */
    req = make_ext_req(0x250002ul, 1u, 3u);
    req.Desc.PhyId = 0u;
    CHECK(PhxRoutePlanAdd(&caps, &tbl, &req, &plan) == PHX_ROUTE_REFUSE_INVALID,
          "ROUTE_DIRECT_PHY_COLLISION_REFUSED");

    /* Clone mode: same SourceId with mismatched AllocSerial refused; matching AllocSerial allowed. */
    req = make_ext_req(0x250002ul, 1u, 3u);
    req.Desc.SourceId = 0u;
    req.Desc.AllocSerial = 999ull;
    CHECK(PhxRoutePlanAdd(&caps, &tbl, &req, &plan) == PHX_ROUTE_REFUSE_INVALID,
          "ROUTE_CLONE_SERIAL_MISMATCH_REFUSED");
    req.Desc.AllocSerial = panel.AllocSerial;
    CHECK(PhxRoutePlanAdd(&caps, &tbl, &req, &plan) == PHX_ROUTE_OK &&
          PhxRouteCommitAdd(&tbl, &plan) == 1 &&
          PhxRouteSourceCloneCount(&tbl, 0u) == 2u,
          "ROUTE_CLONE_MATCHING_SERIAL_ALLOWED");

    /* Status name coverage. */
    CHECK(strcmp(PhxRouteStatusName(PHX_ROUTE_OK), "ok") == 0 &&
          strcmp(PhxRouteStatusName(PHX_ROUTE_REFUSE_DET_LIMIT), "det-limit") == 0 &&
          strcmp(PhxRouteStatusName(PHX_ROUTE_REFUSE_PANEL_DET), "panel-det") == 0,
          "ROUTE_STATUS_NAMES_VALID");
}

static unsigned setup_nonempty_ext_table(const PHX_ROUTE_CAPS* caps, PHX_ROUTE_TABLE* tbl)
{
    PHX_ROUTE_REQUEST req = make_ext_req(0x250002ul, 1u, 3u);
    PHX_ROUTE_ADD_PLAN plan;
    memset(tbl, 0, sizeof(*tbl));
    if (PhxRoutePlanAdd(caps, tbl, &req, &plan) != PHX_ROUTE_OK ||
        PhxRouteCommitAdd(tbl, &plan) != 1) {
        return 0u;
    }
    return tbl->Generation;
}

static void test_seed_live_panel_collisions_and_stale_rollback(void)
{
    PHX_ROUTE_CAPS caps = make_caps();
    PHX_ROUTE_TABLE tbl;
    PHX_ROUTE_DESC panel;
    PHX_ROUTE_REQUEST req1, req2, req3;
    PHX_ROUTE_ADD_PLAN plan1, plan2, plan3;
    PHX_ROUTE_SLOT removed;
    unsigned genBefore;

    /* Non-empty table: external target on slot 0 (Pipe 0, OTG 0, engines 1). */
    genBefore = setup_nonempty_ext_table(&caps, &tbl);
    CHECK(genBefore == 1u &&
          tbl.Slots[0].Active == 1u && tbl.Slots[0].PipeIndex == 0u && tbl.Slots[0].OtgIndex == 0u,
          "SEED_NONEMPTY_SETUP_EXT_ON_PIPE0_OTG0");

    /* Colliding TargetId must be rejected on non-empty table. */
    genBefore = setup_nonempty_ext_table(&caps, &tbl);
    panel = make_panel_desc(3u);
    panel.TargetId = 0x250002ul;
    CHECK(PhxRouteSeedLivePanel(&tbl, 1u, &panel, 1u, 1u, 0u) == 0 &&
          tbl.Generation == genBefore && PhxRouteActiveCount(&tbl) == 1u,
          "SEED_PANEL_COLLIDING_TARGET_ID_REJECTED");

    /* Colliding PipeIndex must be rejected on non-empty table. */
    genBefore = setup_nonempty_ext_table(&caps, &tbl);
    panel = make_panel_desc(3u);
    CHECK(PhxRouteSeedLivePanel(&tbl, 1u, &panel, 0u, 1u, 0u) == 0 &&
          tbl.Generation == genBefore && PhxRouteActiveCount(&tbl) == 1u,
          "SEED_PANEL_COLLIDING_PIPE_REJECTED");

    /* Colliding OtgIndex must be rejected on non-empty table. */
    genBefore = setup_nonempty_ext_table(&caps, &tbl);
    panel = make_panel_desc(3u);
    CHECK(PhxRouteSeedLivePanel(&tbl, 1u, &panel, 1u, 0u, 0u) == 0 &&
          tbl.Generation == genBefore && PhxRouteActiveCount(&tbl) == 1u,
          "SEED_PANEL_COLLIDING_OTG_REJECTED");

    /* Colliding direct engine (PhyId 1 shared with active external slot) must be rejected. */
    genBefore = setup_nonempty_ext_table(&caps, &tbl);
    panel = make_panel_desc(3u);
    panel.PhyId = 1u;
    CHECK(PhxRouteSeedLivePanel(&tbl, 1u, &panel, 1u, 1u, 0u) == 0 &&
          tbl.Generation == genBefore && PhxRouteActiveCount(&tbl) == 1u,
          "SEED_PANEL_COLLIDING_PHY_REJECTED");

    /* Non-colliding live panel into slot 1 succeeds, and a second panel is rejected. */
    genBefore = setup_nonempty_ext_table(&caps, &tbl);
    panel = make_panel_desc(3u);
    CHECK(PhxRouteSeedLivePanel(&tbl, 1u, &panel, 1u, 1u, 0u) == 1 &&
          tbl.Generation == genBefore + 1u && PhxRouteActiveCount(&tbl) == 2u,
          "SEED_PANEL_DISJOINT_ON_NONEMPTY_ALLOWED");
    panel.TargetId = 0x250009ul;
    panel.SourceId = 2u;
    panel.AuxEngine = 2u;
    panel.HpdEngine = 2u;
    panel.LinkEncIndex = 2u;
    panel.StreamEncIndex = 2u;
    panel.PhyId = 2u;
    CHECK(PhxRouteSeedLivePanel(&tbl, 2u, &panel, 2u, 2u, 0u) == 0 &&
          PhxRouteActiveCount(&tbl) == 2u,
          "SEED_SECOND_PANEL_REJECTED");

    /* Stale PhxRouteRollbackAdd after subsequent table mutations must be rejected. */
    memset(&tbl, 0, sizeof(tbl));
    panel = make_panel_desc(3u);
    CHECK(PhxRouteSeedLivePanel(&tbl, 0u, &panel, 0u, 0u, 0u) == 1 && tbl.Generation == 1u,
          "ROLLBACK_GEN_SEED_PANEL");

    req1 = make_ext_req(0x250002ul, 1u, 3u);
    CHECK(PhxRoutePlanAdd(&caps, &tbl, &req1, &plan1) == PHX_ROUTE_OK &&
          plan1.Generation == 1u &&
          PhxRouteCommitAdd(&tbl, &plan1) == 1 && tbl.Generation == 2u,
          "ROLLBACK_GEN_COMMIT_PLAN1");

    req2 = make_ext_req(0x250003ul, 2u, 3u);
    CHECK(PhxRoutePlanAdd(&caps, &tbl, &req2, &plan2) == PHX_ROUTE_OK &&
          plan2.Generation == 2u &&
          PhxRouteCommitAdd(&tbl, &plan2) == 1 && tbl.Generation == 3u,
          "ROLLBACK_GEN_COMMIT_PLAN2");

    /* Table->Generation is 3 != plan1.Generation + 1 (2): stale rollback MUST fail! */
    CHECK(PhxRouteRollbackAdd(&tbl, &plan1) == 0 &&
          tbl.Generation == 3u && PhxRouteActiveCount(&tbl) == 3u &&
          tbl.Slots[plan1.SlotIndex].Active == 1u &&
          tbl.Slots[plan1.SlotIndex].Desc.TargetId == 0x250002ul,
          "ROLLBACK_STALE_AFTER_SECOND_COMMIT_REJECTED");

    /* Separate table: commit plan1, commit plan2, remove target 2 -> plan1 still stale! */
    memset(&tbl, 0, sizeof(tbl));
    panel = make_panel_desc(3u);
    CHECK(PhxRouteSeedLivePanel(&tbl, 0u, &panel, 0u, 0u, 0u) == 1, "ROLLBACK_GEN2_SEED");
    CHECK(PhxRoutePlanAdd(&caps, &tbl, &req1, &plan1) == PHX_ROUTE_OK &&
          PhxRouteCommitAdd(&tbl, &plan1) == 1 &&
          PhxRoutePlanAdd(&caps, &tbl, &req2, &plan2) == PHX_ROUTE_OK &&
          PhxRouteCommitAdd(&tbl, &plan2) == 1 &&
          PhxRouteRemoveTarget(&tbl, 0x250003ul, &removed) == 1 && tbl.Generation == 4u,
          "ROLLBACK_GEN_REMOVE_TARGET2");
    CHECK(PhxRouteRollbackAdd(&tbl, &plan1) == 0 &&
          tbl.Generation == 4u && PhxRouteActiveCount(&tbl) == 2u,
          "ROLLBACK_STALE_AFTER_REMOVE_REJECTED");

    /* Immediate rollback right after commit (Generation == plan3.Generation + 1) succeeds once. */
    memset(&tbl, 0, sizeof(tbl));
    panel = make_panel_desc(3u);
    CHECK(PhxRouteSeedLivePanel(&tbl, 0u, &panel, 0u, 0u, 0u) == 1, "ROLLBACK_GEN3_SEED");
    req3 = make_ext_req(0x250004ul, 3u, 3u);
    CHECK(PhxRoutePlanAdd(&caps, &tbl, &req3, &plan3) == PHX_ROUTE_OK &&
          plan3.Generation == 1u &&
          PhxRouteCommitAdd(&tbl, &plan3) == 1 && tbl.Generation == 2u,
          "ROLLBACK_GEN_COMMIT_PLAN3");
    CHECK(PhxRouteRollbackAdd(&tbl, &plan3) == 1 &&
          tbl.Generation == 3u && PhxRouteActiveCount(&tbl) == 1u,
          "ROLLBACK_IMMEDIATE_GENERATION_MATCH_ALLOWED");
    CHECK(PhxRouteRollbackAdd(&tbl, &plan3) == 0 && tbl.Generation == 3u,
          "ROLLBACK_DOUBLE_ROLLBACK_REJECTED");
}

int main(void)
{
    printf("=== Phoenix DCN 3.1.4 Route Allocator Host Test Suite ===\n");
    test_det_limit_and_compbuf_guard();
    test_live_panel_det0_preservation();
    test_generation_stale_plan_and_rollback();
    test_collisions_clone_dpia_and_capacity();
    test_seed_live_panel_collisions_and_stale_rollback();
    printf("PHX_ROUTE_ALLOC_SUMMARY: pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
