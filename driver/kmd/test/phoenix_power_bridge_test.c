/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Host unit tests for driver/kmd/phoenix_power_bridge.h.
 * Covers WDDM power transitions (D0..D3, Modern Standby S0ix, Hibernate S4,
 * Shutdown, WarmEject, DisplayOff, D1/D2 refusal), runtime GFXOFF allow/disallow
 * (including nested gfxoff_refcount > 1), per-engine and adapter-wide Mode 2
 * TDR handshakes (including S0ix Mode 2 refusal and OP_ORDER_STOP_THEN_START),
 * zero-MMIO D3/Hibernate fences across failed unwind, failed start, and
 * order_stop(), live NagiPhxStatus reconciliation (started & gfx_power_state),
 * monotonic same-boot rebind poisoning, distinct trap vs poison refusals,
 * uninitialized/corrupt state guards, IOMMU mutual exclusion, overlap checks,
 * zero-padding init, and epoch/token wrap-around.
 */
#include <stdio.h>
#include <string.h>

#include "phoenix_power_bridge.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg)                                                      \
    do {                                                                      \
        if (cond) {                                                           \
            g_pass++;                                                         \
        } else {                                                              \
            g_fail++;                                                         \
            fprintf(stderr, "FAIL line %d: %s\n", __LINE__, (msg));           \
        }                                                                     \
    } while (0)

static NagiPhxStatus make_clean_status(bool started, NagiPhxGfxPowerState pwr)
{
    NagiPhxStatus st;
    memset(&st, 0, sizeof(st));
    st.started = started;
    st.gfx_power_state = pwr;
    return st;
}

static void test_init_and_uninit_guards(void)
{
    BC250_PHX_POWER_STATE st;
    BC250_PHX_POWER_PLAN plan;
    NagiPhxStatus phx = make_clean_status(false, NAGI_PHX_GFX_POWER_UNKNOWN);
    unsigned char raw[sizeof(BC250_PHX_POWER_STATE)];
    size_t i;
    int allZero = 1;

    memset(&st, 0, sizeof(st));
    CHECK(!Bc250PhxPowerStateInitialized(&st), "zeroed state is uninitialized");
    CHECK(!Bc250PhxPowerStateInitialized(NULL), "NULL state is uninitialized");
    CHECK(Bc250PhxPowerIsPoisoned(&st) == 1, "zeroed state treated as poisoned");
    CHECK(Bc250PhxPowerIsHwAccessLost(&st) == 1, "zeroed state treated as hw_access_lost");
    CHECK(Bc250PhxPowerAllowSubmit(&st) == 0, "zeroed state blocks submits");
    CHECK(Bc250PhxPowerAllowGcMmio(&st) == 0, "zeroed state blocks GC MMIO");
    CHECK(Bc250PhxPowerExpectedGfxState(&st) == NAGI_PHX_GFX_POWER_UNKNOWN, "zeroed expected state UNKNOWN");

    CHECK(Bc250PhxPowerInit(NULL, 1) == BC250_PHX_POWER_ERR_NULL, "Init NULL rejected");
    CHECK(Bc250PhxPowerBeginStart(&st, 0, &plan) == BC250_PHX_POWER_ERR_INVALID_STATE, "BeginStart rejects zeroed state");
    CHECK(Bc250PhxPowerBeginStop(&st, 0, &plan) == BC250_PHX_POWER_ERR_INVALID_STATE, "BeginStop rejects zeroed state");
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_NONE, 0, &plan) ==
              BC250_PHX_POWER_ERR_INVALID_STATE,
          "BeginSetPowerState rejects zeroed state");
    CHECK(Bc250PhxPowerBeginGfxOff(&st, 1, 0, &plan) == BC250_PHX_POWER_ERR_INVALID_STATE, "BeginGfxOff rejects zeroed state");
    CHECK(Bc250PhxPowerBeginEngineReset(&st, 0u, 1u, 0, &plan) == BC250_PHX_POWER_ERR_INVALID_STATE,
          "BeginEngineReset rejects zeroed state");
    CHECK(Bc250PhxPowerBeginAdapterReset(&st, 0, &plan) == BC250_PHX_POWER_ERR_INVALID_STATE,
          "BeginAdapterReset rejects zeroed state");
    CHECK(Bc250PhxPowerBeginAdapterRestart(&st, 0, &plan) == BC250_PHX_POWER_ERR_INVALID_STATE,
          "BeginAdapterRestart rejects zeroed state");
    CHECK(Bc250PhxPowerComplete(&st, 1ULL, 1, 1, NULL) == BC250_PHX_POWER_ERR_INVALID_STATE,
          "Complete rejects zeroed state");
    CHECK(Bc250PhxPowerConfirmPowerOn(&st, 1ULL) == BC250_PHX_POWER_ERR_INVALID_STATE,
          "ConfirmPowerOn rejects zeroed state");
    CHECK(Bc250PhxPowerSyncStatus(&st, &phx) == BC250_PHX_POWER_ERR_INVALID_STATE,
          "SyncStatus rejects zeroed state");

    /* Verify Init byte-zeroes entire struct (zero uninitialized padding bytes). */
    memset(&st, 0xA5, sizeof(st));
    CHECK(Bc250PhxPowerInit(&st, 0) == BC250_PHX_POWER_OK, "Init from 0xA5 succeeds");
    memcpy(raw, &st, sizeof(raw));
    for (i = 0u; i < sizeof(raw); ++i) {
        if (i >= offsetof(BC250_PHX_POWER_STATE, PowerEpoch) &&
            i < offsetof(BC250_PHX_POWER_STATE, PowerEpoch) + sizeof(st.PowerEpoch))
        {
            continue;
        }
        if (raw[i] != 0u) {
            allZero = 0;
        }
    }
    CHECK(allZero == 1, "Init zeroes every non-PowerEpoch byte including padding");

    CHECK(Bc250PhxPowerInit(&st, 1) == BC250_PHX_POWER_OK, "Init with S0ix succeeds");
    CHECK(Bc250PhxPowerStateInitialized(&st) == 1, "initialized state valid");
    CHECK(st.Phase == BC250_PHX_POWER_PHASE_STOPPED, "initial phase STOPPED");
    CHECK(st.HwAccessLostFence == BC250_PHX_FENCE_NONE, "initial fence NONE");
    CHECK(st.PowerEpoch == 1ULL, "initial PowerEpoch == 1");
    CHECK(st.AllowModernStandby == 1u, "AllowModernStandby normalized to 1");
    CHECK(Bc250PhxPowerIsPoisoned(&st) == 0, "fresh state not poisoned");
    CHECK(Bc250PhxPowerIsHwAccessLost(&st) == 0, "STOPPED is not hw_access_lost");
    CHECK(Bc250PhxPowerAllowSubmit(&st) == 0, "STOPPED blocks submits");
    CHECK(Bc250PhxPowerAllowGcMmio(&st) == 0, "STOPPED blocks GC MMIO");

    /* Corrupt phase / fence / PendingOp rejected. */
    st.Phase = 99u;
    CHECK(!Bc250PhxPowerStateInitialized(&st), "corrupt Phase rejected");
    Bc250PhxPowerInit(&st, 0);
    st.Phase = BC250_PHX_POWER_PHASE_D3;
    st.HwAccessLostFence = BC250_PHX_FENCE_NONE;
    CHECK(!Bc250PhxPowerStateInitialized(&st), "D3 without FENCE_D3 rejected");
    Bc250PhxPowerInit(&st, 0);
    st.Phase = BC250_PHX_POWER_PHASE_ACTIVE_ON;
    st.HwAccessLostFence = BC250_PHX_FENCE_D3;
    CHECK(!Bc250PhxPowerStateInitialized(&st), "ACTIVE_ON with FENCE_D3 rejected");
    Bc250PhxPowerInit(&st, 0);
    st.PendingOp = BC250_PHX_POWER_OP_ORDER_D3;
    CHECK(!Bc250PhxPowerStateInitialized(&st), "PendingOp != NONE with InTransition == 0 rejected");
    Bc250PhxPowerInit(&st, 0);
    st.InTransition = 1u;
    st.PendingOp = BC250_PHX_POWER_OP_NONE;
    st.TransitionToken = 1ULL;
    CHECK(!Bc250PhxPowerStateInitialized(&st), "InTransition == 1 with PendingOp == NONE rejected");
}

static void test_null_overlap_and_param_validation(void)
{
    BC250_PHX_POWER_STATE st;
    BC250_PHX_POWER_PLAN plan;
    NagiPhxStatus bad = make_clean_status(true, (NagiPhxGfxPowerState)99);

    Bc250PhxPowerInit(&st, 1);

    CHECK(Bc250PhxPowerBeginStart(NULL, 0, &plan) == BC250_PHX_POWER_ERR_NULL, "BeginStart NULL state");
    CHECK(Bc250PhxPowerBeginStart(&st, 0, NULL) == BC250_PHX_POWER_ERR_NULL, "BeginStart NULL plan");
    CHECK(Bc250PhxPowerComplete(NULL, 1ULL, 1, 1, NULL) == BC250_PHX_POWER_ERR_NULL, "Complete NULL state");
    CHECK(Bc250PhxPowerConfirmPowerOn(NULL, 1ULL) == BC250_PHX_POWER_ERR_NULL, "ConfirmPowerOn NULL state");
    CHECK(Bc250PhxPowerSyncStatus(NULL, &bad) == BC250_PHX_POWER_ERR_NULL, "SyncStatus NULL state");
    CHECK(Bc250PhxPowerSyncStatus(&st, NULL) == BC250_PHX_POWER_ERR_NULL, "SyncStatus NULL status");

    CHECK(Bc250PhxPowerBeginStart(&st, 0, (BC250_PHX_POWER_PLAN *)(void *)&st) == BC250_PHX_POWER_ERR_INVALID,
          "BeginStart overlap rejected");
    CHECK(Bc250PhxPowerBeginStop(&st, 0, (BC250_PHX_POWER_PLAN *)(void *)&st) == BC250_PHX_POWER_ERR_INVALID,
          "BeginStop overlap rejected");
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_NONE, 0,
                                          (BC250_PHX_POWER_PLAN *)(void *)&st) == BC250_PHX_POWER_ERR_INVALID,
          "BeginSetPowerState overlap rejected");
    CHECK(Bc250PhxPowerBeginGfxOff(&st, 1, 0, (BC250_PHX_POWER_PLAN *)(void *)&st) == BC250_PHX_POWER_ERR_INVALID,
          "BeginGfxOff overlap rejected");
    CHECK(Bc250PhxPowerBeginEngineReset(&st, 0u, 1u, 0, (BC250_PHX_POWER_PLAN *)(void *)&st) ==
              BC250_PHX_POWER_ERR_INVALID,
          "BeginEngineReset overlap rejected");
    CHECK(Bc250PhxPowerBeginAdapterReset(&st, 0, (BC250_PHX_POWER_PLAN *)(void *)&st) ==
              BC250_PHX_POWER_ERR_INVALID,
          "BeginAdapterReset overlap rejected");
    CHECK(Bc250PhxPowerBeginAdapterRestart(&st, 0, (BC250_PHX_POWER_PLAN *)(void *)&st) ==
              BC250_PHX_POWER_ERR_INVALID,
          "BeginAdapterRestart overlap rejected");
    CHECK(Bc250PhxPowerComplete(&st, 1ULL, 1, 1, (const NagiPhxStatus *)(const void *)&st) ==
              BC250_PHX_POWER_ERR_INVALID,
          "Complete overlap rejected");
    CHECK(Bc250PhxPowerComplete(&st, 1ULL, 1, 1, NULL) == BC250_PHX_POWER_ERR_INVALID_STATE,
          "Complete when InTransition == 0 rejected");

    /* Invalid DevicePowerState and ActionType. */
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_UNSPECIFIED, BC250_PHX_POWER_ACTION_NONE, 0,
                                          &plan) == BC250_PHX_POWER_ERR_INVALID,
          "PowerDeviceUnspecified rejected");
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_MAXIMUM, BC250_PHX_POWER_ACTION_NONE, 0,
                                          &plan) == BC250_PHX_POWER_ERR_INVALID,
          "PowerDeviceMaximum rejected");
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D1, BC250_PHX_POWER_ACTION_NONE, 0, &plan) ==
              BC250_PHX_POWER_ERR_UNSUPPORTED,
          "PowerDeviceD1 unsupported");
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D2, BC250_PHX_POWER_ACTION_SLEEP, 0, &plan) ==
              BC250_PHX_POWER_ERR_UNSUPPORTED,
          "PowerDeviceD2 unsupported");
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_RESERVED, 0, &plan) ==
              BC250_PHX_POWER_ERR_INVALID,
          "PowerActionReserved rejected");
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D3, 9u, 0, &plan) ==
              BC250_PHX_POWER_ERR_INVALID,
          "out-of-range PowerAction rejected");

    /* Bad NagiPhxStatus enum rejected without mutating state. */
    bad = make_clean_status(true, (NagiPhxGfxPowerState)99);
    CHECK(Bc250PhxPowerSyncStatus(&st, &bad) == BC250_PHX_POWER_ERR_INVALID, "invalid gfx_power_state rejected");
    CHECK(Bc250PhxPowerSyncStatus(&st, (const NagiPhxStatus *)(const void *)&st) == BC250_PHX_POWER_ERR_INVALID,
          "SyncStatus overlap rejected");
    CHECK(Bc250PhxPowerBeginStart(&st, 0, &plan) == BC250_PHX_POWER_OK, "arm start to test bad PostStatus");
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 1, &bad) == BC250_PHX_POWER_ERR_INVALID &&
          st.InTransition == 1u,
          "Complete rejects invalid PostStatus without clearing InTransition");
    CHECK(Bc250PhxPowerConfirmPowerOn(&st, st.PowerEpoch) == BC250_PHX_POWER_ERR_BUSY,
          "ConfirmPowerOn rejected while InTransition");
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken, 0, 0, NULL) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_STOPPED && st.LastOpFailed == 1u,
          "failed start from STOPPED stays STOPPED");

    CHECK(Bc250PhxPowerWddmNodeToQueue(0u) == NAGI_PHX_QUEUE_GFX, "WDDM node 0 -> QUEUE_GFX");
    CHECK(Bc250PhxPowerWddmNodeToQueue(1u) == NAGI_PHX_QUEUE_SDMA, "WDDM node 1 -> QUEUE_SDMA");
    CHECK(Bc250PhxPowerWddmNodeToQueue(2u) == NAGI_PHX_QUEUE_COMPUTE, "WDDM node 2 -> QUEUE_COMPUTE");
    CHECK(Bc250PhxPowerWddmNodeToQueue(3u) == BC250_PHX_POWER_QUEUE_NONE, "WDDM node 3 invalid");
}

static void test_start_stop_and_deferred_power_on(void)
{
    BC250_PHX_POWER_STATE st;
    BC250_PHX_POWER_PLAN plan;
    BC250_PHX_POWER_PLAN plan2;
    NagiPhxStatus phxOn = make_clean_status(true, NAGI_PHX_GFX_POWER_ON);
    NagiPhxStatus phxUnk = make_clean_status(true, NAGI_PHX_GFX_POWER_UNKNOWN);
    NagiPhxStatus phxNotStarted = make_clean_status(false, NAGI_PHX_GFX_POWER_UNKNOWN);

    Bc250PhxPowerInit(&st, 1);

    /* D3 before StartDevice is a zero-MMIO no-op; D0 before StartDevice fails closed. */
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_NONE, 0, &plan) ==
              BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_NONE && st.InTransition == 0u,
          "D3 on STOPPED is zero-MMIO OP_NONE");
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D0, BC250_PHX_POWER_ACTION_NONE, 0, &plan) ==
              BC250_PHX_POWER_ERR_INVALID_STATE,
          "D0 on STOPPED refused");

    /* Start and Stop blocked during IOMMU exclusive access. */
    CHECK(Bc250PhxPowerBeginStart(&st, 1, &plan) == BC250_PHX_POWER_ERR_IOMMU_BUSY,
          "BeginStart refused while IOMMU exclusive active");
    CHECK(Bc250PhxPowerBeginStop(&st, 1, &plan) == BC250_PHX_POWER_ERR_IOMMU_BUSY,
          "BeginStop refused while IOMMU exclusive active");

    /* Start completing with PostStatus->started == false MUST fail closed. */
    CHECK(Bc250PhxPowerBeginStart(&st, 0, &plan) == BC250_PHX_POWER_OK, "BeginStart for not-started check");
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 1, &phxNotStarted) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_STOPPED && st.LastOpFailed == 1u &&
          Bc250PhxPowerAllowSubmit(&st) == 0,
          "ORDER_START with PostStatus->started == false stays STOPPED");

    /* Start with PowerOnVerified == 1 but PostStatus->gfx_power_state == UNKNOWN lands in POWER_UNKNOWN. */
    CHECK(Bc250PhxPowerBeginStart(&st, 0, &plan) == BC250_PHX_POWER_OK, "BeginStart for UNKNOWN gfx_power_state");
    CHECK(Bc250PhxPowerBeginStart(&st, 0, &plan2) == BC250_PHX_POWER_ERR_BUSY &&
          plan2.Op == BC250_PHX_POWER_OP_NONE && plan2.TransitionToken == 0ULL,
          "concurrent BeginStart rejected and zeroes OutPlan");
    CHECK(Bc250PhxPowerSyncStatus(&st, &phxOn) == BC250_PHX_POWER_ERR_BUSY, "SyncStatus rejected mid-transition");
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken + 1ULL, 1, 0, &phxOn) == BC250_PHX_POWER_ERR_STALE_TOKEN,
          "wrong TransitionToken rejected");
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 1, &phxUnk) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_POWER_UNKNOWN &&
          Bc250PhxPowerAllowSubmit(&st) == 0 && Bc250PhxPowerAllowGcMmio(&st) == 0,
          "ORDER_START with PostStatus UNKNOWN stays POWER_UNKNOWN even when PowerOnVerified == 1");

    /* ConfirmPowerOn edge cases + success. */
    CHECK(Bc250PhxPowerConfirmPowerOn(&st, 0ULL) == BC250_PHX_POWER_ERR_STALE_TOKEN,
          "ConfirmPowerOn rejects epoch 0");
    CHECK(Bc250PhxPowerConfirmPowerOn(&st, st.PowerEpoch + 1ULL) == BC250_PHX_POWER_ERR_STALE_TOKEN,
          "ConfirmPowerOn rejects stale epoch");
    CHECK(Bc250PhxPowerConfirmPowerOn(&st, st.PowerEpoch) == BC250_PHX_POWER_OK,
          "ConfirmPowerOn transitions POWER_UNKNOWN -> ACTIVE_ON");
    CHECK(st.Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON &&
          Bc250PhxPowerAllowSubmit(&st) == 1 &&
          Bc250PhxPowerAllowGcMmio(&st) == 1 &&
          Bc250PhxPowerExpectedGfxState(&st) == NAGI_PHX_GFX_POWER_ON,
          "ACTIVE_ON opens submit and GC MMIO");
    CHECK(Bc250PhxPowerConfirmPowerOn(&st, st.PowerEpoch) == BC250_PHX_POWER_ERR_INVALID_STATE,
          "ConfirmPowerOn refused outside POWER_UNKNOWN");

    /* Idempotent D0 on ACTIVE_ON. */
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D0, BC250_PHX_POWER_ACTION_NONE, 0, &plan) ==
              BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_NONE && st.InTransition == 0u,
          "D0 on ACTIVE_ON is idempotent OP_NONE");

    /* Failed Stop MUST land in FAILED (refusing fresh BeginStart on unconfirmed hardware stop). */
    CHECK(Bc250PhxPowerBeginStop(&st, 0, &plan) == BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_ORDER_STOP,
          "BeginStop plans ORDER_STOP");
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken, 0, 0, NULL) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_FAILED && st.LastOpFailed == 1u,
          "failed Stop lands in FAILED instead of STOPPED");
    CHECK(Bc250PhxPowerBeginStart(&st, 0, &plan) == BC250_PHX_POWER_ERR_INVALID_STATE,
          "fresh Start refused after unconfirmed/failed Stop");

    /* Retry Stop cleanly -> STOPPED, then idempotent Stop. */
    CHECK(Bc250PhxPowerBeginStop(&st, 0, &plan) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 0, &phxNotStarted) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_STOPPED,
          "clean Stop lands in STOPPED");
    CHECK(Bc250PhxPowerBeginStop(&st, 0, &plan) == BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_NONE,
          "second Stop on STOPPED is OP_NONE");
}

static void test_gfxoff_and_modern_standby_s0ix(void)
{
    BC250_PHX_POWER_STATE st;
    BC250_PHX_POWER_PLAN plan;
    NagiPhxStatus phxOn = make_clean_status(true, NAGI_PHX_GFX_POWER_ON);
    NagiPhxStatus phxGfxOff = make_clean_status(true, NAGI_PHX_GFX_POWER_GFXOFF);
    NagiPhxStatus phxS0ix = make_clean_status(true, NAGI_PHX_GFX_POWER_MODERN_S0IX);
    NagiPhxStatus phxUnk = make_clean_status(true, NAGI_PHX_GFX_POWER_UNKNOWN);
    NagiPhxStatus phxStopped = make_clean_status(false, NAGI_PHX_GFX_POWER_UNKNOWN);
    NagiPhxStatus phxTrap;
    NagiPhxStatus phxPoison;

    Bc250PhxPowerInit(&st, 1);
    CHECK(Bc250PhxPowerBeginGfxOff(&st, 1, 0, &plan) == BC250_PHX_POWER_ERR_INVALID_STATE,
          "GfxOff refused in STOPPED");
    CHECK(Bc250PhxPowerBeginStart(&st, 0, &plan) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 1, &phxOn) == BC250_PHX_POWER_OK,
          "start ACTIVE_ON");

    /* Idempotent GfxOff(0) in ACTIVE_ON + IOMMU refusal. */
    CHECK(Bc250PhxPowerBeginGfxOff(&st, 0, 1, &plan) == BC250_PHX_POWER_ERR_IOMMU_BUSY,
          "GfxOff refused during IOMMU exclusive access");
    CHECK(Bc250PhxPowerBeginGfxOff(&st, 0, 0, &plan) == BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_NONE,
          "GfxOff(0) on ACTIVE_ON is idempotent OP_NONE");

    /* Nested gfxoff_refcount > 1: GfxOff(1) succeeds with PostStatus still POWER_ON -> stays ACTIVE_ON. */
    CHECK(Bc250PhxPowerBeginGfxOff(&st, 1, 0, &plan) == BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_GFXOFF_ALLOW,
          "BeginGfxOff(1) plans GFXOFF_ALLOW");
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 0, &phxOn) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON,
          "nested GFXOFF_ALLOW with PostStatus POWER_ON stays ACTIVE_ON");

    /* Actual GFXOFF allow: submit stays open, GC MMIO closes ("not readable now" != "idle"). */
    CHECK(Bc250PhxPowerBeginGfxOff(&st, 1, 0, &plan) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 0, &phxGfxOff) == BC250_PHX_POWER_OK,
          "GFXOFF allow transitions to ACTIVE_GFXOFF");
    CHECK(st.Phase == BC250_PHX_POWER_PHASE_ACTIVE_GFXOFF &&
          Bc250PhxPowerAllowSubmit(&st) == 1 &&
          Bc250PhxPowerAllowGcMmio(&st) == 0 &&
          Bc250PhxPowerExpectedGfxState(&st) == NAGI_PHX_GFX_POWER_GFXOFF,
          "ACTIVE_GFXOFF keeps submit open and closes GC MMIO");
    CHECK(Bc250PhxPowerBeginGfxOff(&st, 1, 0, &plan) == BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_NONE,
          "second GfxOff(1) in ACTIVE_GFXOFF is idempotent OP_NONE");

    /* OP_GFXOFF_DISALLOW via BeginGfxOff(0) without PowerOnVerified -> POWER_UNKNOWN -> ConfirmPowerOn. */
    CHECK(Bc250PhxPowerBeginGfxOff(&st, 0, 0, &plan) == BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_GFXOFF_DISALLOW &&
          (plan.Flags & BC250_PHX_PLAN_FLAG_REQUIRES_POWER_ON_VERIFY) != 0u,
          "BeginGfxOff(0) plans GFXOFF_DISALLOW");
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 0, &phxUnk) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_POWER_UNKNOWN &&
          Bc250PhxPowerAllowGcMmio(&st) == 0,
          "GFXOFF_DISALLOW unverified lands in POWER_UNKNOWN");
    CHECK(Bc250PhxPowerBeginGfxOff(&st, 1, 0, &plan) == BC250_PHX_POWER_ERR_INVALID_STATE,
          "GfxOff refused in POWER_UNKNOWN");
    CHECK(Bc250PhxPowerConfirmPowerOn(&st, st.PowerEpoch) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON,
          "ConfirmPowerOn restores ACTIVE_ON");

    /* OP_GFXOFF_DISALLOW via SetPowerState(D0) from ACTIVE_GFXOFF + failure -> FAILED. */
    CHECK(Bc250PhxPowerBeginGfxOff(&st, 1, 0, &plan) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 0, &phxGfxOff) == BC250_PHX_POWER_OK,
          "re-enter ACTIVE_GFXOFF");
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D0, BC250_PHX_POWER_ACTION_NONE, 0, &plan) ==
              BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_GFXOFF_DISALLOW,
          "D0 from ACTIVE_GFXOFF plans GFXOFF_DISALLOW");
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 1, &phxOn) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON,
          "D0 from ACTIVE_GFXOFF with PowerOnVerified reaches ACTIVE_ON");

    /* Enter Modern Standby S0ix on Sleep/DisplayOff when healthy + AllowModernStandby == 1. */
    CHECK(Bc250PhxPowerBeginGfxOff(&st, 1, 0, &plan) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 0, &phxGfxOff) == BC250_PHX_POWER_OK,
          "enter ACTIVE_GFXOFF before S0ix");
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_DISPLAY_OFF, 1,
                                          &plan) == BC250_PHX_POWER_ERR_IOMMU_BUSY,
          "S0ix enter refused during IOMMU exclusive access");
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_DISPLAY_OFF, 0,
                                          &plan) == BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_ORDER_MODERN_STANDBY_ENTER &&
          plan.ResetNodeMask == 0u &&
          (plan.Flags & BC250_PHX_PLAN_FLAG_REQUIRES_QUEUE_EPOCH_RESET) == 0u &&
          (plan.Flags & BC250_PHX_PLAN_FLAG_ARMS_ZERO_MMIO_FENCE) == 0u,
          "DisplayOff with S0ix enabled plans MODERN_STANDBY_ENTER with zero queue epoch reset");
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken, 0, 0, NULL) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_ACTIVE_GFXOFF && st.LastOpFailed == 1u,
          "failed S0ix enter without trap/status loss rolls back to prior active phase");

    /* Retry S0ix enter -> succeeds; Mode2 TDR and GfxOff refused in S0ix. */
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_SLEEP, 0, &plan) ==
              BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 0, &phxS0ix) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_S0IX,
          "S0ix entered");
    CHECK(Bc250PhxPowerBeginAdapterReset(&st, 0, &plan) == BC250_PHX_POWER_ERR_INVALID_STATE,
          "Mode2 TDR refused directly from S0IX (must clear in_s0ix first)");
    CHECK(Bc250PhxPowerBeginGfxOff(&st, 0, 0, &plan) == BC250_PHX_POWER_ERR_INVALID_STATE,
          "GfxOff refused in S0IX");
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_SLEEP, 0, &plan) ==
              BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_NONE,
          "second Sleep in S0ix is OP_NONE");

    /* Exit S0ix without PowerOnVerified -> POWER_UNKNOWN (GC MMIO closed) -> ConfirmPowerOn -> ACTIVE_ON. */
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D0, BC250_PHX_POWER_ACTION_NONE, 0, &plan) ==
              BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_ORDER_MODERN_STANDBY_EXIT,
          "D0 from S0ix plans MODERN_STANDBY_EXIT");
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 0, &phxUnk) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_POWER_UNKNOWN &&
          Bc250PhxPowerAllowGcMmio(&st) == 0,
          "S0ix exit without PowerOnVerified lands in POWER_UNKNOWN");
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D0, BC250_PHX_POWER_ACTION_NONE, 0, &plan) ==
              BC250_PHX_POWER_ERR_INVALID_STATE,
          "D0 on POWER_UNKNOWN refused until ConfirmPowerOn");
    CHECK(Bc250PhxPowerConfirmPowerOn(&st, st.PowerEpoch) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON &&
          Bc250PhxPowerAllowGcMmio(&st) == 1,
          "ConfirmPowerOn reopens ACTIVE_ON after S0ix exit");

    /* S0ix exit failure -> FAILED; Hibernate from S0ix -> ORDER_HIBERNATE. */
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_SLEEP, 0, &plan) ==
              BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 0, &phxS0ix) == BC250_PHX_POWER_OK,
          "re-enter S0ix");
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D0, BC250_PHX_POWER_ACTION_NONE, 0, &plan) ==
              BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 0, 0, NULL) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_FAILED,
          "failed S0ix exit lands in FAILED");
    /* Sleep from FAILED escalates to full ORDER_D3. */
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_SLEEP, 0, &plan) ==
              BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_ORDER_D3,
          "Sleep from FAILED escalates to full ORDER_D3");
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 0, NULL) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_D3,
          "D3 entered from FAILED");

    /* Trapped or poisoned adapter in ACTIVE_ON: Sleep MUST escalate to ORDER_D3, NOT S0ix,
     * and GfxOff/AllowGcMmio refuse. */
    Bc250PhxPowerInit(&st, 1);
    CHECK(Bc250PhxPowerBeginStart(&st, 0, &plan) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 1, &phxOn) == BC250_PHX_POWER_OK,
          "fresh start for trapped S0ix escalation check");
    phxTrap = make_clean_status(true, NAGI_PHX_GFX_POWER_ON);
    phxTrap.trapped = true;
    CHECK(Bc250PhxPowerSyncStatus(&st, &phxTrap) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerBeginGfxOff(&st, 1, 0, &plan) == BC250_PHX_POWER_ERR_TRAPPED &&
          Bc250PhxPowerBeginEngineReset(&st, 0u, 1u, 0, &plan) == BC250_PHX_POWER_ERR_TRAPPED,
          "trapped adapter refuses GfxOff and EngineReset with ERR_TRAPPED");
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_SLEEP, 0, &plan) ==
              BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_ORDER_D3,
          "trapped adapter escalates Sleep to full ORDER_D3 instead of S0ix");
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 0, NULL) == BC250_PHX_POWER_OK, "D3 done");

    /* Poisoned adapter in ACTIVE_ON closes AllowGcMmio, refuses GfxOff, and escalates Sleep to ORDER_D3. */
    Bc250PhxPowerInit(&st, 1);
    CHECK(Bc250PhxPowerBeginStart(&st, 0, &plan) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 1, &phxOn) == BC250_PHX_POWER_OK,
          "start for poison check");
    phxPoison = make_clean_status(true, NAGI_PHX_GFX_POWER_ON);
    phxPoison.same_boot_rebind_forbidden = true;
    CHECK(Bc250PhxPowerSyncStatus(&st, &phxPoison) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerAllowGcMmio(&st) == 0 &&
          Bc250PhxPowerAllowSubmit(&st) == 0 &&
          Bc250PhxPowerBeginGfxOff(&st, 1, 0, &plan) == BC250_PHX_POWER_ERR_REBIND_FORBIDDEN,
          "poisoned adapter in ACTIVE_ON closes AllowGcMmio, AllowSubmit, and GfxOff");
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_SLEEP, 0, &plan) ==
              BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_ORDER_D3,
          "poisoned adapter escalates Sleep to full ORDER_D3 instead of S0ix");
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 0, NULL) == BC250_PHX_POWER_OK, "D3 done");

    /* Failed GFXOFF_ALLOW with PostStatus->started == false degrades to FAILED instead of rolling back. */
    Bc250PhxPowerInit(&st, 0);
    CHECK(Bc250PhxPowerBeginStart(&st, 0, &plan) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 1, &phxOn) == BC250_PHX_POWER_OK,
          "start non-S0ix");
    CHECK(Bc250PhxPowerBeginGfxOff(&st, 1, 0, &plan) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 0, 0, &phxStopped) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_FAILED && Bc250PhxPowerAllowGcMmio(&st) == 0,
          "failed GFXOFF_ALLOW with started == false degrades to FAILED");
    /* Sleep without S0ix maps directly to ORDER_D3. */
    Bc250PhxPowerInit(&st, 0);
    CHECK(Bc250PhxPowerBeginStart(&st, 0, &plan) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 1, &phxOn) == BC250_PHX_POWER_OK,
          "restart non-S0ix");
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_SLEEP, 0, &plan) ==
              BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_ORDER_D3,
          "Sleep without S0ix maps to ORDER_D3");
}

static void test_d3_hibernate_fences_and_poison_refusal(void)
{
    BC250_PHX_POWER_STATE st;
    BC250_PHX_POWER_PLAN plan;
    NagiPhxStatus phxOn = make_clean_status(true, NAGI_PHX_GFX_POWER_ON);
    NagiPhxStatus phxD3 = make_clean_status(false, NAGI_PHX_GFX_POWER_D3);
    NagiPhxStatus phxPoison;
    NagiPhxStatus phxClean;

    Bc250PhxPowerInit(&st, 1);
    CHECK(Bc250PhxPowerBeginStart(&st, 0, &plan) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 1, &phxOn) == BC250_PHX_POWER_OK,
          "start adapter");

    /* Hibernate MUST plan ORDER_HIBERNATE (Mode2 before MP1 unload + zero-MMIO fence). */
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_HIBERNATE, 0, &plan) ==
              BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_ORDER_HIBERNATE &&
          plan.TargetPhase == BC250_PHX_POWER_PHASE_HIBERNATE &&
          plan.ResetNodeMask == BC250_PHX_POWER_NODE_MASK_ALL &&
          (plan.Flags & BC250_PHX_PLAN_FLAG_ARMS_ZERO_MMIO_FENCE) != 0u &&
          (plan.Flags & BC250_PHX_PLAN_FLAG_REQUIRES_QUEUE_EPOCH_RESET) != 0u,
          "Hibernate plans ORDER_HIBERNATE with zero-MMIO fence + all-node reset");
    /* Even if Hibernate fails mid-unwind, zero-MMIO HIBERNATE fence MUST still be armed (ADR 0022). */
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken, 0, 0, NULL) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_HIBERNATE &&
          st.HwAccessLostFence == BC250_PHX_FENCE_HIBERNATE &&
          st.LastOpFailed == 1u &&
          Bc250PhxPowerIsHwAccessLost(&st) == 1 &&
          Bc250PhxPowerAllowSubmit(&st) == 0 &&
          Bc250PhxPowerAllowGcMmio(&st) == 0,
          "failed Hibernate still arms HIBERNATE zero-MMIO fence");

    /* Failed D0 ORDER_START from HIBERNATE with PostStatus == NULL MUST preserve HIBERNATE fence. */
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D0, BC250_PHX_POWER_ACTION_NONE, 0, &plan) ==
              BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_ORDER_START,
          "D0 from HIBERNATE plans ORDER_START");
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken, 0, 0, NULL) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_HIBERNATE &&
          Bc250PhxPowerIsHwAccessLost(&st) == 1,
          "failed D0 ORDER_START with NULL PostStatus preserves HIBERNATE zero-MMIO fence");
    CHECK(Bc250PhxPowerBeginAdapterReset(&st, 0, &plan) == BC250_PHX_POWER_ERR_HW_ACCESS_LOST,
          "Mode2 TDR stays refused in HIBERNATE after failed D0 start");
    CHECK(Bc250PhxPowerBeginEngineReset(&st, 0u, 1u, 0, &plan) == BC250_PHX_POWER_ERR_HW_ACCESS_LOST,
          "EngineReset refused in HIBERNATE");
    CHECK(Bc250PhxPowerBeginGfxOff(&st, 0, 0, &plan) == BC250_PHX_POWER_ERR_HW_ACCESS_LOST,
          "GfxOff refused in HIBERNATE");
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_HIBERNATE, 0, &plan) ==
              BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_NONE,
          "second Hibernate is OP_NONE");
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_SLEEP, 0, &plan) ==
              BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_NONE &&
          plan.TargetPhase == BC250_PHX_POWER_PHASE_HIBERNATE,
          "Sleep in HIBERNATE stays HIBERNATE with zero MMIO");

    /* Clean D0 resume from HIBERNATE succeeds and clears HwAccessLostFence. */
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D0, BC250_PHX_POWER_ACTION_NONE, 0, &plan) ==
              BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 1, &phxOn) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON &&
          st.HwAccessLostFence == BC250_PHX_FENCE_NONE,
          "clean D0 from HIBERNATE reaches ACTIVE_ON and clears fence");

    /* D3 -> order_stop() MUST preserve D3 zero-MMIO fence while permitting PnP BeginStart(). */
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_NONE, 0, &plan) ==
              BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 0, &phxD3) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_D3,
          "clean D3");
    CHECK(Bc250PhxPowerBeginStop(&st, 0, &plan) == BC250_PHX_POWER_OK &&
          (plan.Flags & BC250_PHX_PLAN_FLAG_HW_ACCESS_ALREADY_LOST) != 0u,
          "Stop from D3 marks HW_ACCESS_ALREADY_LOST");
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 0, &phxD3) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_STOPPED &&
          st.HwAccessLostFence == BC250_PHX_FENCE_D3 &&
          Bc250PhxPowerIsHwAccessLost(&st) == 1 &&
          Bc250PhxPowerExpectedGfxState(&st) == NAGI_PHX_GFX_POWER_D3,
          "D3 -> order_stop preserves D3 zero-MMIO fence and expected state D3");
    /* Post-stop SyncStatus with live D3 status keeps Phase == STOPPED so PnP BeginStart works. */
    CHECK(Bc250PhxPowerSyncStatus(&st, &phxD3) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_STOPPED &&
          st.HwAccessLostFence == BC250_PHX_FENCE_D3,
          "SyncStatus(D3) after D3->stop keeps Phase STOPPED");
    /* Step-0 start failure from (STOPPED, FENCE_D3) with live D3 PostStatus keeps STOPPED + FENCE_D3 retryable. */
    CHECK(Bc250PhxPowerBeginStart(&st, 0, &plan) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 0, 0, &phxD3) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_STOPPED &&
          st.HwAccessLostFence == BC250_PHX_FENCE_D3 &&
          Bc250PhxPowerIsHwAccessLost(&st) == 1,
          "failed BeginStart with live D3 PostStatus keeps STOPPED + FENCE_D3 retryable");
    CHECK(Bc250PhxPowerBeginStart(&st, 0, &plan) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 1, &phxOn) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON &&
          st.HwAccessLostFence == BC250_PHX_FENCE_NONE,
          "PnP BeginStart after D3->stop succeeds and clears fence");

    /* Failed D3 STILL arms D3 zero-MMIO fence; latching same_boot_rebind_forbidden blocks D0 resume permanently. */
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_NONE, 0, &plan) ==
              BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_ORDER_D3,
          "runtime D3 plans ORDER_D3");
    phxPoison = make_clean_status(false, NAGI_PHX_GFX_POWER_D3);
    phxPoison.same_boot_rebind_forbidden = true;
    phxPoison.quarantined_resources = 2u;
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken, 0, 0, &phxPoison) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_D3 &&
          Bc250PhxPowerIsHwAccessLost(&st) == 1 &&
          Bc250PhxPowerIsPoisoned(&st) == 1,
          "failed D3 arms D3 fence and latches rebind poison");

    /* Hibernate from D3 refuses with ERR_HW_ACCESS_LOST (matches nagi_phx_order_hibernate). */
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_HIBERNATE, 0, &plan) ==
              BC250_PHX_POWER_ERR_HW_ACCESS_LOST,
          "Hibernate from D3 refuses ERR_HW_ACCESS_LOST");

    /* D0 resume from poisoned D3 MUST fail closed. */
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D0, BC250_PHX_POWER_ACTION_NONE, 0, &plan) ==
              BC250_PHX_POWER_ERR_REBIND_FORBIDDEN,
          "D0 resume refused when poisoned");

    /* Even if a later status falsely claims same_boot_rebind_forbidden = false, latch stays monotonic. */
    phxClean = make_clean_status(false, NAGI_PHX_GFX_POWER_D3);
    CHECK(Bc250PhxPowerSyncStatus(&st, &phxClean) == BC250_PHX_POWER_OK &&
          st.SameBootRebindForbidden == 1u &&
          Bc250PhxPowerIsPoisoned(&st) == 1,
          "SameBootRebindForbidden never clears once latched");

    /* Stop from poisoned D3 keeps rebind poison and blocks fresh Start. */
    CHECK(Bc250PhxPowerBeginStop(&st, 0, &plan) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 0, &phxClean) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_STOPPED,
          "Stop from poisoned D3 completes to STOPPED");
    CHECK(Bc250PhxPowerBeginStart(&st, 0, &plan) == BC250_PHX_POWER_ERR_REBIND_FORBIDDEN,
          "fresh Start after Stop stays forbidden when poisoned");
}

static void test_tdr_engine_and_mode2_handshakes(void)
{
    BC250_PHX_POWER_STATE st;
    BC250_PHX_POWER_PLAN plan;
    NagiPhxStatus phxOn = make_clean_status(true, NAGI_PHX_GFX_POWER_ON);
    NagiPhxStatus phxGfxOff = make_clean_status(true, NAGI_PHX_GFX_POWER_GFXOFF);
    NagiPhxStatus phxUnkStarted = make_clean_status(true, NAGI_PHX_GFX_POWER_UNKNOWN);
    NagiPhxStatus phxMode2Done = make_clean_status(false, NAGI_PHX_GFX_POWER_UNKNOWN);
    NagiPhxStatus phxTrap;
    NagiPhxStatus phxRec;

    Bc250PhxPowerInit(&st, 1);
    CHECK(Bc250PhxPowerBeginAdapterReset(&st, 0, &plan) == BC250_PHX_POWER_ERR_INVALID_STATE,
          "AdapterReset refused in STOPPED");
    CHECK(Bc250PhxPowerBeginStart(&st, 0, &plan) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 1, &phxOn) == BC250_PHX_POWER_OK,
          "start adapter");

    /* Per-engine TDR on GFX (node 0) and COMPUTE (node 2), plus invalid params and IOMMU busy. */
    CHECK(Bc250PhxPowerBeginEngineReset(&st, 3u, 1u, 0, &plan) == BC250_PHX_POWER_ERR_INVALID,
          "EngineReset rejects invalid WDDM node");
    CHECK(Bc250PhxPowerBeginEngineReset(&st, 0u, 8u, 0, &plan) == BC250_PHX_POWER_ERR_INVALID,
          "EngineReset rejects VMID > 7 (MES range)");
    CHECK(Bc250PhxPowerBeginEngineReset(&st, BC250_PHX_POWER_NODE_COMPUTE, 3u, 1, &plan) ==
              BC250_PHX_POWER_ERR_IOMMU_BUSY,
          "EngineReset refused while IOMMU exclusive active");

    CHECK(Bc250PhxPowerBeginEngineReset(&st, BC250_PHX_POWER_NODE_GFX, 1u, 0, &plan) == BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_QUEUE_RESET_LEGACY &&
          plan.PhoenixQueueType == NAGI_PHX_QUEUE_GFX &&
          plan.ResetNodeMask == (1u << BC250_PHX_POWER_NODE_GFX) &&
          plan.Vmid == 1u,
          "GFX EngineReset plans QUEUE_GFX + node 0 mask");
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 1, &phxOn) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON,
          "GFX EngineReset completes to ACTIVE_ON");

    CHECK(Bc250PhxPowerBeginEngineReset(&st, BC250_PHX_POWER_NODE_COMPUTE, 3u, 0, &plan) == BC250_PHX_POWER_OK &&
          plan.PhoenixQueueType == NAGI_PHX_QUEUE_COMPUTE &&
          plan.ResetNodeMask == (1u << BC250_PHX_POWER_NODE_COMPUTE),
          "Compute EngineReset plans QUEUE_COMPUTE + node 2 mask");
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 1, &phxOn) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON,
          "Compute EngineReset completes to ACTIVE_ON");

    /* EngineReset from ACTIVE_GFXOFF with PowerOnVerified == 0 lands in POWER_UNKNOWN. */
    CHECK(Bc250PhxPowerBeginGfxOff(&st, 1, 0, &plan) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 0, &phxGfxOff) == BC250_PHX_POWER_OK,
          "enter ACTIVE_GFXOFF");
    CHECK(Bc250PhxPowerBeginEngineReset(&st, BC250_PHX_POWER_NODE_PAGING, 0u, 0, &plan) == BC250_PHX_POWER_OK &&
          plan.PhoenixQueueType == NAGI_PHX_QUEUE_SDMA &&
          (plan.Flags & BC250_PHX_PLAN_FLAG_REQUIRES_DISALLOW_GFXOFF) != 0u &&
          (plan.Flags & BC250_PHX_PLAN_FLAG_REQUIRES_POWER_ON_VERIFY) != 0u,
          "Paging EngineReset from GFXOFF requires DisallowGfxOff + SDMA queue");
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 0, &phxUnkStarted) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_POWER_UNKNOWN && Bc250PhxPowerAllowGcMmio(&st) == 0,
          "EngineReset from GFXOFF without PowerOnVerified lands in POWER_UNKNOWN");
    CHECK(Bc250PhxPowerConfirmPowerOn(&st, st.PowerEpoch) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON,
          "ConfirmPowerOn restores ACTIVE_ON");

    /* Failed EngineReset -> FAILED -> failed Mode2 -> FAILED -> clean Mode2 -> RESETTING -> OP_ORDER_STOP_THEN_START. */
    CHECK(Bc250PhxPowerBeginEngineReset(&st, BC250_PHX_POWER_NODE_PAGING, 0u, 0, &plan) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 0, 0, NULL) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_FAILED,
          "failed EngineReset transitions to FAILED");
    CHECK(Bc250PhxPowerBeginAdapterRestart(&st, 0, &plan) == BC250_PHX_POWER_ERR_INVALID_STATE,
          "RestartFromTimeout refused outside RESETTING");

    CHECK(Bc250PhxPowerBeginAdapterReset(&st, 1, &plan) == BC250_PHX_POWER_ERR_IOMMU_BUSY,
          "AdapterReset refused while IOMMU exclusive active");
    CHECK(Bc250PhxPowerBeginAdapterReset(&st, 0, &plan) == BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_ORDER_MODE2_RESET &&
          Bc250PhxPowerExpectedGfxState(&st) == NAGI_PHX_GFX_POWER_RESETTING,
          "Mode2 in-flight reports ExpectedGfxState == RESETTING");
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken, 0, 0, NULL) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_FAILED,
          "failed Mode2 stays FAILED");

    CHECK(Bc250PhxPowerBeginAdapterReset(&st, 0, &plan) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 0, &phxMode2Done) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_RESETTING &&
          Bc250PhxPowerAllowSubmit(&st) == 0 &&
          Bc250PhxPowerAllowGcMmio(&st) == 0 &&
          Bc250PhxPowerExpectedGfxState(&st) == NAGI_PHX_GFX_POWER_UNKNOWN,
          "completed Mode2 enters RESETTING with ExpectedGfxState == UNKNOWN");
    CHECK(Bc250PhxPowerBeginAdapterReset(&st, 0, &plan) == BC250_PHX_POWER_ERR_INVALID_STATE,
          "second AdapterReset refused while already RESETTING");
    CHECK(Bc250PhxPowerBeginAdapterRestart(&st, 1, &plan) == BC250_PHX_POWER_ERR_IOMMU_BUSY,
          "AdapterRestart refused while IOMMU exclusive active");

    /* RestartFromTimeout MUST plan OP_ORDER_STOP_THEN_START with REQUIRES_SW_STOP_BEFORE_START. */
    CHECK(Bc250PhxPowerBeginAdapterRestart(&st, 0, &plan) == BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_ORDER_STOP_THEN_START &&
          (plan.Flags & BC250_PHX_PLAN_FLAG_REQUIRES_SW_STOP_BEFORE_START) != 0u &&
          (plan.Flags & BC250_PHX_PLAN_FLAG_REQUIRES_SYNC_IDLE_SEQ) != 0u,
          "AdapterRestart plans OP_ORDER_STOP_THEN_START");
    phxRec = make_clean_status(true, NAGI_PHX_GFX_POWER_ON);
    phxRec.trap_count = 7u;
    phxRec.trapped = false;
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 1, &phxRec) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON &&
          st.Trapped == 0u &&
          Bc250PhxPowerAllowSubmit(&st) == 1,
          "recovered adapter with historical trap_count > 0 and trapped == false resumes cleanly");

    /* Unhalted quarantine poisons AdapterRestart. */
    CHECK(Bc250PhxPowerBeginAdapterReset(&st, 0, &plan) == BC250_PHX_POWER_OK, "Mode2 for quarantine check");
    phxTrap = make_clean_status(false, NAGI_PHX_GFX_POWER_UNKNOWN);
    phxTrap.quarantined_resources = 1u;
    phxTrap.gpu_halt_confirmed = false;
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 0, &phxTrap) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_RESETTING,
          "Mode2 done with unhalted quarantine");
    CHECK(Bc250PhxPowerBeginAdapterRestart(&st, 0, &plan) == BC250_PHX_POWER_ERR_REBIND_FORBIDDEN,
          "AdapterRestart refused while unhalted quarantined BOs exist");
}

static void test_sync_status_reconciliation_and_wrap(void)
{
    BC250_PHX_POWER_STATE st;
    BC250_PHX_POWER_PLAN plan;
    NagiPhxStatus phx;
    uint64_t ep;

    Bc250PhxPowerInit(&st, 1);
    st.PowerEpoch = (~(uint64_t)0ULL);
    st.TransitionToken = (~(uint64_t)0ULL);

    CHECK(Bc250PhxPowerBeginStart(&st, 0, &plan) == BC250_PHX_POWER_OK &&
          plan.TransitionToken == 1ULL && st.TransitionToken == 1ULL,
          "TransitionToken wraps UINT64_MAX -> 1 (never 0)");
    phx = make_clean_status(true, NAGI_PHX_GFX_POWER_ON);
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 1, &phx) == BC250_PHX_POWER_OK &&
          st.PowerEpoch == 1ULL,
          "PowerEpoch wraps UINT64_MAX -> 1 (never 0)");

    /* SyncStatus degrades ACTIVE_ON -> ACTIVE_GFXOFF when live status reports GFXOFF. */
    ep = st.PowerEpoch;
    phx = make_clean_status(true, NAGI_PHX_GFX_POWER_GFXOFF);
    CHECK(Bc250PhxPowerSyncStatus(&st, &phx) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_ACTIVE_GFXOFF &&
          st.PowerEpoch != ep &&
          Bc250PhxPowerAllowGcMmio(&st) == 0 &&
          Bc250PhxPowerAllowSubmit(&st) == 1,
          "SyncStatus(GFXOFF) degrades ACTIVE_ON -> ACTIVE_GFXOFF and closes GC MMIO");

    /* SyncStatus degrades ACTIVE_GFXOFF -> POWER_UNKNOWN on UNKNOWN. */
    phx = make_clean_status(true, NAGI_PHX_GFX_POWER_UNKNOWN);
    CHECK(Bc250PhxPowerSyncStatus(&st, &phx) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_POWER_UNKNOWN &&
          Bc250PhxPowerAllowSubmit(&st) == 0 &&
          Bc250PhxPowerAllowGcMmio(&st) == 0,
          "SyncStatus(UNKNOWN) degrades ACTIVE_GFXOFF -> POWER_UNKNOWN and closes submit");

    /* ConfirmPowerOn distinguishes ERR_TRAPPED from ERR_REBIND_FORBIDDEN. */
    phx = make_clean_status(true, NAGI_PHX_GFX_POWER_UNKNOWN);
    phx.trapped = true;
    CHECK(Bc250PhxPowerSyncStatus(&st, &phx) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerConfirmPowerOn(&st, st.PowerEpoch) == BC250_PHX_POWER_ERR_TRAPPED,
          "ConfirmPowerOn returns ERR_TRAPPED when trapped (not ERR_REBIND_FORBIDDEN)");
    phx.trapped = false;
    CHECK(Bc250PhxPowerSyncStatus(&st, &phx) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerConfirmPowerOn(&st, st.PowerEpoch) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON,
          "ConfirmPowerOn succeeds once trap clears");

    /* SyncStatus degrades ACTIVE_ON -> FAILED when Status->started == false. */
    phx = make_clean_status(false, NAGI_PHX_GFX_POWER_UNKNOWN);
    CHECK(Bc250PhxPowerSyncStatus(&st, &phx) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_FAILED &&
          Bc250PhxPowerAllowSubmit(&st) == 0 &&
          Bc250PhxPowerAllowGcMmio(&st) == 0,
          "SyncStatus(started == false) degrades ACTIVE_ON -> FAILED");

    /* SyncStatus async HIBERNATE arms HIBERNATE fence immediately. */
    phx = make_clean_status(false, NAGI_PHX_GFX_POWER_HIBERNATE);
    CHECK(Bc250PhxPowerSyncStatus(&st, &phx) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_HIBERNATE &&
          st.HwAccessLostFence == BC250_PHX_FENCE_HIBERNATE &&
          Bc250PhxPowerIsHwAccessLost(&st) == 1,
          "async HIBERNATE observed via SyncStatus arms zero-MMIO fence");

    /* Additional edge paths: GFXOFF_DISALLOW failure, poisoned/trapped D0 from ACTIVE_GFXOFF/S0IX,
     * poisoned EngineReset, Hibernate from S0IX/RESETTING, and mid-transition async D3 on non-D3 op. */
    Bc250PhxPowerInit(&st, 1);
    phx = make_clean_status(true, NAGI_PHX_GFX_POWER_ON);
    CHECK(Bc250PhxPowerBeginStart(&st, 0, &plan) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 1, &phx) == BC250_PHX_POWER_OK,
          "start for extra edge checks");
    phx = make_clean_status(true, NAGI_PHX_GFX_POWER_GFXOFF);
    CHECK(Bc250PhxPowerBeginGfxOff(&st, 1, 0, &plan) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 0, &phx) == BC250_PHX_POWER_OK,
          "enter GFXOFF for extra edges");
    phx.trapped = true;
    CHECK(Bc250PhxPowerSyncStatus(&st, &phx) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D0, BC250_PHX_POWER_ACTION_NONE, 0, &plan) ==
              BC250_PHX_POWER_ERR_TRAPPED,
          "D0 from trapped ACTIVE_GFXOFF returns ERR_TRAPPED");
    phx.trapped = false;
    CHECK(Bc250PhxPowerSyncStatus(&st, &phx) == BC250_PHX_POWER_OK, "clear trap");
    CHECK(Bc250PhxPowerBeginGfxOff(&st, 0, 0, &plan) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 0, 0, NULL) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_FAILED,
          "failed GFXOFF_DISALLOW lands in FAILED");
    /* Hibernate from FAILED plans ORDER_HIBERNATE. */
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_HIBERNATE, 0, &plan) ==
              BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_ORDER_HIBERNATE &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 0, NULL) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_HIBERNATE,
          "Hibernate from FAILED succeeds");

    /* Hibernate from S0IX + poisoned D0 from S0IX + mid-transition D3 loss on EngineReset. */
    Bc250PhxPowerInit(&st, 1);
    phx = make_clean_status(true, NAGI_PHX_GFX_POWER_ON);
    CHECK(Bc250PhxPowerBeginStart(&st, 0, &plan) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 1, &phx) == BC250_PHX_POWER_OK,
          "start for S0IX Hibernate check");
    phx = make_clean_status(true, NAGI_PHX_GFX_POWER_MODERN_S0IX);
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_SLEEP, 0, &plan) ==
              BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 0, &phx) == BC250_PHX_POWER_OK,
          "enter S0IX");
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_HIBERNATE, 0, &plan) ==
              BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_ORDER_HIBERNATE &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 0, NULL) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_HIBERNATE,
          "Hibernate from S0IX succeeds");
    phx = make_clean_status(true, NAGI_PHX_GFX_POWER_ON);
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D0, BC250_PHX_POWER_ACTION_NONE, 0, &plan) ==
              BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 1, &phx) == BC250_PHX_POWER_OK,
          "resume from S0IX->Hibernate");
    /* Mid-transition D3 observed in PostStatus during EngineReset arms D3 fence immediately. */
    CHECK(Bc250PhxPowerBeginEngineReset(&st, 0u, 1u, 0, &plan) == BC250_PHX_POWER_OK, "arm EngineReset");
    phx = make_clean_status(false, NAGI_PHX_GFX_POWER_D3);
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken, 0, 0, &phx) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_D3 &&
          st.HwAccessLostFence == BC250_PHX_FENCE_D3,
          "mid-transition D3 in PostStatus arms D3 fence");

    /* Poisoned S0IX refuses D0 resume and poisoned ACTIVE_ON refuses EngineReset. */
    Bc250PhxPowerInit(&st, 1);
    phx = make_clean_status(true, NAGI_PHX_GFX_POWER_ON);
    CHECK(Bc250PhxPowerBeginStart(&st, 0, &plan) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 1, &phx) == BC250_PHX_POWER_OK,
          "start for poisoned S0IX check");
    phx = make_clean_status(true, NAGI_PHX_GFX_POWER_MODERN_S0IX);
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_SLEEP, 0, &plan) ==
              BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 0, &phx) == BC250_PHX_POWER_OK,
          "enter S0IX");
    phx.same_boot_rebind_forbidden = true;
    CHECK(Bc250PhxPowerSyncStatus(&st, &phx) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D0, BC250_PHX_POWER_ACTION_NONE, 0, &plan) ==
              BC250_PHX_POWER_ERR_REBIND_FORBIDDEN,
          "poisoned S0IX refuses D0 resume with ERR_REBIND_FORBIDDEN");
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_SLEEP, 0, &plan) ==
              BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_ORDER_D3,
          "poisoned S0IX escalates Sleep to full ORDER_D3");
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 0, NULL) == BC250_PHX_POWER_OK, "D3 done");

    /* Failed S0ix enter from POWER_UNKNOWN with PostStatus GFXOFF MUST NOT promote to ACTIVE_GFXOFF. */
    Bc250PhxPowerInit(&st, 1);
    phx = make_clean_status(true, NAGI_PHX_GFX_POWER_UNKNOWN);
    CHECK(Bc250PhxPowerBeginStart(&st, 0, &plan) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 0, &phx) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_POWER_UNKNOWN,
          "start unverified into POWER_UNKNOWN");
    CHECK(Bc250PhxPowerBeginSetPowerState(&st, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_SLEEP, 0, &plan) ==
              BC250_PHX_POWER_OK &&
          plan.Op == BC250_PHX_POWER_OP_ORDER_MODERN_STANDBY_ENTER,
          "S0ix enter from POWER_UNKNOWN planned");
    phx = make_clean_status(true, NAGI_PHX_GFX_POWER_GFXOFF);
    CHECK(Bc250PhxPowerComplete(&st, plan.TransitionToken, 0, 0, &phx) == BC250_PHX_POWER_OK &&
          st.Phase == BC250_PHX_POWER_PHASE_POWER_UNKNOWN &&
          Bc250PhxPowerAllowSubmit(&st) == 0 &&
          Bc250PhxPowerAllowGcMmio(&st) == 0,
          "failed S0ix enter from POWER_UNKNOWN with GFXOFF PostStatus stays POWER_UNKNOWN (AllowSubmit == 0)");

    /* Poisoned ACTIVE_ON refuses EngineReset with ERR_REBIND_FORBIDDEN. */
    Bc250PhxPowerInit(&st, 1);
    phx = make_clean_status(true, NAGI_PHX_GFX_POWER_ON);
    CHECK(Bc250PhxPowerBeginStart(&st, 0, &plan) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerComplete(&st, plan.TransitionToken, 1, 1, &phx) == BC250_PHX_POWER_OK,
          "start for poisoned EngineReset");
    phx.same_boot_rebind_forbidden = true;
    CHECK(Bc250PhxPowerSyncStatus(&st, &phx) == BC250_PHX_POWER_OK &&
          Bc250PhxPowerBeginEngineReset(&st, 0u, 1u, 0, &plan) == BC250_PHX_POWER_ERR_REBIND_FORBIDDEN,
          "poisoned ACTIVE_ON refuses EngineReset with ERR_REBIND_FORBIDDEN");
}

int main(void)
{
    test_init_and_uninit_guards();
    test_null_overlap_and_param_validation();
    test_start_stop_and_deferred_power_on();
    test_gfxoff_and_modern_standby_s0ix();
    test_d3_hibernate_fences_and_poison_refusal();
    test_tdr_engine_and_mode2_handshakes();
    test_sync_status_reconciliation_and_wrap();

    printf("phoenix_power_bridge_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
