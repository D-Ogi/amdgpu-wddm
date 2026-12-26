/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/kmd/phoenix_power_bridge.h - pure-C, WDK-free WDDM power and TDR
 * transition coordinator for Phoenix (GC 11.0.1 / SMU 13.0.4) adapters
 * (ADR 0022).
 *
 * Responsibilities enforced fail-closed:
 *   - Translates Windows WDDM power transitions (DEVICE_POWER_STATE D0..D3,
 *     POWER_ACTION None/Sleep/Hibernate/Shutdown/WarmEject/DisplayOff) and
 *     TDR callbacks (ResetEngine, ResetFromTimeout, RestartFromTimeout) plus
 *     PnP Start/Stop and runtime GFXOFF toggles into explicit two-phase
 *     Phoenix order plans (nagi_phx_order_* / nagi_phx_queue_reset_legacy /
 *     nagi_phx_gfx_off_control).
 *   - Tracks hardware lost-access fence (HwAccessLostFence: NONE / D3 /
 *     HIBERNATE) independently of lifecycle Phase so:
 *       1. D3 and HIBERNATE always arm the zero-MMIO fence even on error.
 *       2. D3/HIBERNATE -> nagi_phx_order_stop() transitions to STOPPED while
 *          preserving the active D3/HIBERNATE zero-MMIO fence (matching
 *          nagi_phx_order.c) and allowing subsequent PnP BeginStart().
 *       3. A failed order_start() from D3/HIBERNATE without PostStatus proof
 *          that D3/HIBERNATE was cleared preserves the zero-MMIO fence.
 *   - Enforces "not readable now" != "idle": AllowGcMmio() is 1 strictly in
 *     ACTIVE_ON with no active transition, trap, or poison. Modern Standby
 *     exit and start without verified POWER_ON land in POWER_UNKNOWN until
 *     the caller verifies GC readability, sets NAGI_PHX_GFX_POWER_ON via
 *     nagi_phx_gfx_set_power_state(), observes nagi_phx_gfx_check_readable()
 *     == NAGI_PHX_OK, and calls Bc250PhxPowerConfirmPowerOn().
 *   - Reconciles live NagiPhxStatus (started, trapped, same_boot_rebind_forbidden,
 *     quarantined_resources, gpu_halt_confirmed, gfx_power_state) in both
 *     Bc250PhxPowerSyncStatus() and Bc250PhxPowerComplete() so stopped,
 *     trapped, poisoned, or non-readable hardware never retains open
 *     AllowSubmit() or AllowGcMmio().
 *   - Enforces real nagi_phx_order_mode2_reset() rules: refuses Mode 2 from
 *     S0IX (in_s0ix must be cleared first), reports NAGI_PHX_GFX_POWER_RESETTING
 *     only while Mode 2 is in flight (and UNKNOWN once Mode 2 returns), and
 *     plans OP_ORDER_STOP_THEN_START on RestartFromTimeout so live M5 SW
 *     objects are torn down via nagi_phx_order_stop() before nagi_phx_order_start().
 *   - Enforces mutual exclusion against WDDM 2.9 IOMMU exclusive access and
 *     in-flight transitions, and emits exact WDDM-node reset/resync masks
 *     (0=GFX, 1=PAGING -> SDMA, 2=COMPUTE) for phoenix_submit_bridge.h.
 */
#ifndef BC250_PHOENIX_POWER_BRIDGE_H
#define BC250_PHOENIX_POWER_BRIDGE_H

#include <stddef.h>

/* Isolate amdgpu.h's `#define bool bc250_shim_bool` around nagi_phoenix_api.h in both
 * MSVC and clang-cl (kernel and user mode) C translation units so both include orders
 * with bc250_gfx.h compile cleanly with identical 1-byte _Bool ABI and zero C2371/
 * C4005/-Wmacro-redefined warnings. */
#if !defined(__cplusplus)
#if defined(bool) && !defined(__bool_true_false_are_defined)
#define BC250_PHX_POWER_RESTORE_BOOL_MACRO 1
#pragma push_macro("bool")
#pragma push_macro("true")
#pragma push_macro("false")
#undef bool
#undef true
#undef false
#endif
#endif

#include "../phoenix/include/nagi_phoenix_api.h"

#if !defined(__cplusplus)
#if defined(BC250_PHX_POWER_RESTORE_BOOL_MACRO)
#pragma pop_macro("false")
#pragma pop_macro("true")
#pragma pop_macro("bool")
#undef BC250_PHX_POWER_RESTORE_BOOL_MACRO
#elif !defined(bool)
#define bool bool
#endif
#endif

#if defined(__cplusplus)
extern "C" {
#endif

#if defined(_MSC_VER)
#define BC250_PHX_POWER_INLINE static __inline
#else
#define BC250_PHX_POWER_INLINE static inline
#endif

/* Exact WDK <wdm.h> DEVICE_POWER_STATE values (compile-time asserted in WDK /kernel probes). */
#define BC250_PHX_POWER_DEVICE_UNSPECIFIED 0u
#define BC250_PHX_POWER_DEVICE_D0          1u
#define BC250_PHX_POWER_DEVICE_D1          2u
#define BC250_PHX_POWER_DEVICE_D2          3u
#define BC250_PHX_POWER_DEVICE_D3          4u
#define BC250_PHX_POWER_DEVICE_MAXIMUM     5u

/* Exact WDK <wdm.h> POWER_ACTION values (compile-time asserted in WDK /kernel probes). */
#define BC250_PHX_POWER_ACTION_NONE           0u
#define BC250_PHX_POWER_ACTION_RESERVED       1u
#define BC250_PHX_POWER_ACTION_SLEEP          2u
#define BC250_PHX_POWER_ACTION_HIBERNATE      3u
#define BC250_PHX_POWER_ACTION_SHUTDOWN       4u
#define BC250_PHX_POWER_ACTION_SHUTDOWN_RESET 5u
#define BC250_PHX_POWER_ACTION_SHUTDOWN_OFF   6u
#define BC250_PHX_POWER_ACTION_WARM_EJECT     7u
#define BC250_PHX_POWER_ACTION_DISPLAY_OFF    8u

/* WDDM node ordinals matching phoenix_submit_bridge.h and phoenix_submit_ib_bridge.h. */
#define BC250_PHX_POWER_NODE_GFX      0u
#define BC250_PHX_POWER_NODE_PAGING   1u
#define BC250_PHX_POWER_NODE_COMPUTE  2u
#define BC250_PHX_POWER_NODE_MASK_ALL 0x7u
#define BC250_PHX_POWER_QUEUE_NONE    0xFFFFFFFFu

/* Hardware lost-access zero-MMIO fence state (preserved across D3/HIBERNATE -> order_stop). */
#define BC250_PHX_FENCE_NONE      0u
#define BC250_PHX_FENCE_D3        1u
#define BC250_PHX_FENCE_HIBERNATE 2u

/* Phoenix power/TDR lifecycle phases. */
#define BC250_PHX_POWER_PHASE_STOPPED       0u
#define BC250_PHX_POWER_PHASE_ACTIVE_ON     1u
#define BC250_PHX_POWER_PHASE_ACTIVE_GFXOFF 2u
#define BC250_PHX_POWER_PHASE_POWER_UNKNOWN 3u
#define BC250_PHX_POWER_PHASE_S0IX          4u
#define BC250_PHX_POWER_PHASE_D3            5u
#define BC250_PHX_POWER_PHASE_HIBERNATE     6u
#define BC250_PHX_POWER_PHASE_RESETTING     7u
#define BC250_PHX_POWER_PHASE_FAILED        8u

/* Planned Phoenix order / reset / GFXOFF actions. */
#define BC250_PHX_POWER_OP_NONE                       0u
#define BC250_PHX_POWER_OP_ORDER_START                1u
#define BC250_PHX_POWER_OP_ORDER_STOP                 2u
#define BC250_PHX_POWER_OP_ORDER_D3                   3u
#define BC250_PHX_POWER_OP_ORDER_MODERN_STANDBY_ENTER 4u
#define BC250_PHX_POWER_OP_ORDER_MODERN_STANDBY_EXIT  5u
#define BC250_PHX_POWER_OP_ORDER_HIBERNATE            6u
#define BC250_PHX_POWER_OP_ORDER_MODE2_RESET          7u
#define BC250_PHX_POWER_OP_QUEUE_RESET_LEGACY         8u
#define BC250_PHX_POWER_OP_GFXOFF_ALLOW               9u
#define BC250_PHX_POWER_OP_GFXOFF_DISALLOW            10u
#define BC250_PHX_POWER_OP_ORDER_STOP_THEN_START      11u

/* Plan coordination flags. */
#define BC250_PHX_PLAN_FLAG_ARMS_ZERO_MMIO_FENCE         (1u << 0)
#define BC250_PHX_PLAN_FLAG_REQUIRES_QUEUE_EPOCH_RESET   (1u << 1)
#define BC250_PHX_PLAN_FLAG_REQUIRES_SYNC_IDLE_SEQ       (1u << 2)
#define BC250_PHX_PLAN_FLAG_REQUIRES_POWER_ON_VERIFY     (1u << 3)
#define BC250_PHX_PLAN_FLAG_REQUIRES_DISALLOW_GFXOFF     (1u << 4)
#define BC250_PHX_PLAN_FLAG_HW_ACCESS_ALREADY_LOST       (1u << 5)
#define BC250_PHX_PLAN_FLAG_REQUIRES_SW_STOP_BEFORE_START (1u << 6)

/* Return codes (0 = success, negative = fail-closed refusal). */
#define BC250_PHX_POWER_OK                    0
#define BC250_PHX_POWER_ERR_NULL             -1
#define BC250_PHX_POWER_ERR_INVALID          -2
#define BC250_PHX_POWER_ERR_UNSUPPORTED      -3
#define BC250_PHX_POWER_ERR_INVALID_STATE    -4
#define BC250_PHX_POWER_ERR_BUSY             -5
#define BC250_PHX_POWER_ERR_IOMMU_BUSY       -6
#define BC250_PHX_POWER_ERR_HW_ACCESS_LOST   -7
#define BC250_PHX_POWER_ERR_REBIND_FORBIDDEN -8
#define BC250_PHX_POWER_ERR_STALE_TOKEN      -9
#define BC250_PHX_POWER_ERR_TRAPPED          -10

/* 12 uint32_t fields (48 bytes, zero implicit padding) followed by 3 uint64_t fields. */
typedef struct _BC250_PHX_POWER_STATE {
    uint32_t Phase;
    uint32_t HwAccessLostFence;
    uint32_t AllowModernStandby;
    uint32_t InTransition;
    uint32_t PendingOp;
    uint32_t PriorPhase;
    uint32_t SameBootRebindForbidden;
    uint32_t Trapped;
    uint32_t QuarantinedResources;
    uint32_t GpuHaltConfirmed;
    uint32_t LastOpFailed;
    uint32_t Reserved;
    uint64_t PowerEpoch;
    uint64_t TransitionToken;
    uint64_t TransitionCount;
} BC250_PHX_POWER_STATE;

typedef struct _BC250_PHX_POWER_PLAN {
    uint32_t Op;
    uint32_t TargetPhase;
    uint32_t ResetNodeMask;
    uint32_t PhoenixQueueType;
    uint32_t Vmid;
    uint32_t Flags;
    uint64_t TransitionToken;
    uint64_t PowerEpoch;
} BC250_PHX_POWER_PLAN;

typedef char Bc250PhxPowerStateLayoutOk[(sizeof(BC250_PHX_POWER_STATE) == 72u) ? 1 : -1];
typedef char Bc250PhxPowerPlanLayoutOk[(sizeof(BC250_PHX_POWER_PLAN) == 40u) ? 1 : -1];

BC250_PHX_POWER_INLINE int
Bc250PhxPowerRangesOverlap(const void *A, size_t LenA, const void *B, size_t LenB)
{
    size_t aStart;
    size_t bStart;

    if (A == 0 || B == 0 || LenA == 0u || LenB == 0u) {
        return 0;
    }
    aStart = (size_t)A;
    bStart = (size_t)B;
    if (LenA > ((~(size_t)0u) - aStart) || LenB > ((~(size_t)0u) - bStart)) {
        return 1;
    }
    if (aStart <= bStart) {
        return ((bStart - aStart) < LenA) ? 1 : 0;
    }
    return ((aStart - bStart) < LenB) ? 1 : 0;
}

BC250_PHX_POWER_INLINE uint64_t
Bc250PhxPowerBumpNonZero(uint64_t Value)
{
    uint64_t next = Value + 1ULL;
    return (next == 0ULL) ? 1ULL : next;
}

BC250_PHX_POWER_INLINE void
Bc250PhxPowerZeroBytes(void *Ptr, size_t Len)
{
    unsigned char *p = (unsigned char *)Ptr;
    size_t i;

    if (p == 0) {
        return;
    }
    for (i = 0u; i < Len; ++i) {
        p[i] = 0u;
    }
}

BC250_PHX_POWER_INLINE void
Bc250PhxPowerZeroPlan(BC250_PHX_POWER_PLAN *Plan)
{
    if (Plan == 0) {
        return;
    }
    Bc250PhxPowerZeroBytes(Plan, sizeof(*Plan));
    Plan->PhoenixQueueType = BC250_PHX_POWER_QUEUE_NONE;
}

/* Verify that State was initialized via Bc250PhxPowerInit() and holds a valid
 * phase, coherent HwAccessLostFence, non-zero PowerEpoch, valid boolean flags,
 * and coherent InTransition state. */
BC250_PHX_POWER_INLINE int
Bc250PhxPowerStateInitialized(const BC250_PHX_POWER_STATE *State)
{
    if (State == 0) {
        return 0;
    }
    if (State->PowerEpoch == 0ULL ||
        State->Phase > BC250_PHX_POWER_PHASE_FAILED ||
        State->HwAccessLostFence > BC250_PHX_FENCE_HIBERNATE ||
        State->PriorPhase > BC250_PHX_POWER_PHASE_FAILED ||
        State->AllowModernStandby > 1u ||
        State->InTransition > 1u ||
        State->SameBootRebindForbidden > 1u ||
        State->Trapped > 1u ||
        State->GpuHaltConfirmed > 1u ||
        State->LastOpFailed > 1u)
    {
        return 0;
    }
    if (State->Phase == BC250_PHX_POWER_PHASE_D3 &&
        State->HwAccessLostFence != BC250_PHX_FENCE_D3)
    {
        return 0;
    }
    if (State->Phase == BC250_PHX_POWER_PHASE_HIBERNATE &&
        State->HwAccessLostFence != BC250_PHX_FENCE_HIBERNATE)
    {
        return 0;
    }
    if ((State->Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON ||
         State->Phase == BC250_PHX_POWER_PHASE_ACTIVE_GFXOFF ||
         State->Phase == BC250_PHX_POWER_PHASE_POWER_UNKNOWN ||
         State->Phase == BC250_PHX_POWER_PHASE_S0IX ||
         State->Phase == BC250_PHX_POWER_PHASE_RESETTING) &&
        State->HwAccessLostFence != BC250_PHX_FENCE_NONE)
    {
        return 0;
    }
    if (State->InTransition != 0u) {
        if (State->PendingOp < BC250_PHX_POWER_OP_ORDER_START ||
            State->PendingOp > BC250_PHX_POWER_OP_ORDER_STOP_THEN_START ||
            State->TransitionToken == 0ULL)
        {
            return 0;
        }
    } else if (State->PendingOp != BC250_PHX_POWER_OP_NONE) {
        return 0;
    }
    return 1;
}

/* Initialize Phoenix power coordinator state in STOPPED phase with PowerEpoch = 1. */
BC250_PHX_POWER_INLINE int
Bc250PhxPowerInit(BC250_PHX_POWER_STATE *State, int AllowModernStandby)
{
    if (State == 0) {
        return BC250_PHX_POWER_ERR_NULL;
    }
    Bc250PhxPowerZeroBytes(State, sizeof(*State));
    State->Phase = BC250_PHX_POWER_PHASE_STOPPED;
    State->HwAccessLostFence = BC250_PHX_FENCE_NONE;
    State->AllowModernStandby = (AllowModernStandby != 0) ? 1u : 0u;
    State->PowerEpoch = 1ULL;
    return BC250_PHX_POWER_OK;
}

/* Non-zero if same-boot restart/resume is forbidden by rebind poison or active
 * unhalted BO quarantine (or if State is uninitialized/corrupt). */
BC250_PHX_POWER_INLINE int
Bc250PhxPowerIsPoisoned(const BC250_PHX_POWER_STATE *State)
{
    if (!Bc250PhxPowerStateInitialized(State)) {
        return 1;
    }
    if (State->SameBootRebindForbidden != 0u) {
        return 1;
    }
    if (State->QuarantinedResources != 0u && State->GpuHaltConfirmed == 0u) {
        return 1;
    }
    return 0;
}

/* Non-zero when hardware access is lost (D3 / HIBERNATE zero-MMIO fence armed,
 * including across D3/HIBERNATE -> order_stop) or State is uninitialized/corrupt. */
BC250_PHX_POWER_INLINE int
Bc250PhxPowerIsHwAccessLost(const BC250_PHX_POWER_STATE *State)
{
    if (!Bc250PhxPowerStateInitialized(State)) {
        return 1;
    }
    return (State->Phase == BC250_PHX_POWER_PHASE_D3 ||
            State->Phase == BC250_PHX_POWER_PHASE_HIBERNATE ||
            State->HwAccessLostFence != BC250_PHX_FENCE_NONE) ? 1 : 0;
}

/* DIRQL-safe gate for WDDM command/paging submissions.
 * Submissions are permitted only when started in ACTIVE_ON or ACTIVE_GFXOFF,
 * not transitioning, not trapped, and not poisoned. */
BC250_PHX_POWER_INLINE int
Bc250PhxPowerAllowSubmit(const BC250_PHX_POWER_STATE *State)
{
    if (!Bc250PhxPowerStateInitialized(State)) {
        return 0;
    }
    if (State->InTransition != 0u || State->Trapped != 0u || Bc250PhxPowerIsPoisoned(State)) {
        return 0;
    }
    return (State->Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON ||
            State->Phase == BC250_PHX_POWER_PHASE_ACTIVE_GFXOFF) ? 1 : 0;
}

/* DIRQL-safe gate for GC MMIO register reads/writes (ADR 0022: "not readable
 * now" != "idle"). Strictly 1 only in ACTIVE_ON with no active transition,
 * trap, or poison. */
BC250_PHX_POWER_INLINE int
Bc250PhxPowerAllowGcMmio(const BC250_PHX_POWER_STATE *State)
{
    if (!Bc250PhxPowerStateInitialized(State)) {
        return 0;
    }
    if (State->InTransition != 0u || State->Trapped != 0u || Bc250PhxPowerIsPoisoned(State)) {
        return 0;
    }
    return (State->Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON) ? 1 : 0;
}

/* Map coordinator state to the expected nagi_phoenix.lib NagiPhxGfxPowerState.
 * Matches nagi_phx_order.c:
 *   - NAGI_PHX_GFX_POWER_RESETTING is active only while Mode 2 reset is in flight;
 *     once nagi_phx_order_mode2_reset() returns, hardware state is UNKNOWN.
 *   - STOPPED with an armed HwAccessLostFence preserves D3 / HIBERNATE. */
BC250_PHX_POWER_INLINE NagiPhxGfxPowerState
Bc250PhxPowerExpectedGfxState(const BC250_PHX_POWER_STATE *State)
{
    if (!Bc250PhxPowerStateInitialized(State)) {
        return NAGI_PHX_GFX_POWER_UNKNOWN;
    }
    if (State->InTransition != 0u &&
        State->PendingOp == BC250_PHX_POWER_OP_ORDER_MODE2_RESET)
    {
        return NAGI_PHX_GFX_POWER_RESETTING;
    }
    switch (State->Phase) {
    case BC250_PHX_POWER_PHASE_ACTIVE_ON:
        return NAGI_PHX_GFX_POWER_ON;
    case BC250_PHX_POWER_PHASE_ACTIVE_GFXOFF:
        return NAGI_PHX_GFX_POWER_GFXOFF;
    case BC250_PHX_POWER_PHASE_S0IX:
        return NAGI_PHX_GFX_POWER_MODERN_S0IX;
    case BC250_PHX_POWER_PHASE_D3:
        return NAGI_PHX_GFX_POWER_D3;
    case BC250_PHX_POWER_PHASE_HIBERNATE:
        return NAGI_PHX_GFX_POWER_HIBERNATE;
    case BC250_PHX_POWER_PHASE_STOPPED:
    case BC250_PHX_POWER_PHASE_FAILED:
        if (State->HwAccessLostFence == BC250_PHX_FENCE_HIBERNATE) {
            return NAGI_PHX_GFX_POWER_HIBERNATE;
        }
        if (State->HwAccessLostFence == BC250_PHX_FENCE_D3) {
            return NAGI_PHX_GFX_POWER_D3;
        }
        return NAGI_PHX_GFX_POWER_UNKNOWN;
    case BC250_PHX_POWER_PHASE_RESETTING:
    default:
        return NAGI_PHX_GFX_POWER_UNKNOWN;
    }
}

/* Map WDDM node ordinal (0=GFX, 1=PAGING, 2=COMPUTE) to Phoenix queue type
 * (0=GFX, 1=COMPUTE, 2=SDMA). Returns BC250_PHX_POWER_QUEUE_NONE on invalid node. */
BC250_PHX_POWER_INLINE uint32_t
Bc250PhxPowerWddmNodeToQueue(uint32_t WddmNodeId)
{
    if (WddmNodeId == BC250_PHX_POWER_NODE_GFX) {
        return NAGI_PHX_QUEUE_GFX;
    }
    if (WddmNodeId == BC250_PHX_POWER_NODE_PAGING) {
        return NAGI_PHX_QUEUE_SDMA;
    }
    if (WddmNodeId == BC250_PHX_POWER_NODE_COMPUTE) {
        return NAGI_PHX_QUEUE_COMPUTE;
    }
    return BC250_PHX_POWER_QUEUE_NONE;
}

/* Validate a NagiPhxStatus snapshot before absorbing it. */
BC250_PHX_POWER_INLINE int
Bc250PhxPowerStatusValid(const NagiPhxStatus *Status)
{
    if (Status == 0) {
        return 0;
    }
    if ((uint32_t)Status->gfx_power_state > (uint32_t)NAGI_PHX_GFX_POWER_RESETTING) {
        return 0;
    }
    return 1;
}

/* Absorb live health/quarantine telemetry from nagi_phx_get_status().
 * SameBootRebindForbidden is latched monotonically and never cleared.
 * Trapped reflects Status->trapped strictly (never monotonic trap_count). */
BC250_PHX_POWER_INLINE void
Bc250PhxPowerAbsorbStatusLocked(BC250_PHX_POWER_STATE *State, const NagiPhxStatus *Status)
{
    if (Status->same_boot_rebind_forbidden) {
        State->SameBootRebindForbidden = 1u;
    }
    State->Trapped = Status->trapped ? 1u : 0u;
    State->QuarantinedResources = Status->quarantined_resources;
    State->GpuHaltConfirmed = Status->gpu_halt_confirmed ? 1u : 0u;
}

/* Synchronize coordinator with a live NagiPhxStatus snapshot outside transitions.
 * Strictly fail-closed (only tightens/degrades safety; never silently promotes
 * a non-active phase up to ACTIVE_ON):
 *   - D3 / HIBERNATE arms HwAccessLostFence (preserving STOPPED for PnP start).
 *   - started == false while coordinator is in a started phase degrades to FAILED.
 *   - started == true with GFXOFF / MODERN_S0IX / UNKNOWN / RESETTING degrades
 *     Phase immediately so AllowGcMmio() and AllowSubmit() never stay open on
 *     unreadable or suspended GC hardware. */
BC250_PHX_POWER_INLINE int
Bc250PhxPowerSyncStatus(BC250_PHX_POWER_STATE *State, const NagiPhxStatus *Status)
{
    uint32_t oldPhase;
    uint32_t oldFence;

    if (State == 0 || Status == 0) {
        return BC250_PHX_POWER_ERR_NULL;
    }
    if (Bc250PhxPowerRangesOverlap(State, sizeof(*State), Status, sizeof(*Status))) {
        return BC250_PHX_POWER_ERR_INVALID;
    }
    if (!Bc250PhxPowerStateInitialized(State)) {
        return BC250_PHX_POWER_ERR_INVALID_STATE;
    }
    if (!Bc250PhxPowerStatusValid(Status)) {
        return BC250_PHX_POWER_ERR_INVALID;
    }
    if (State->InTransition != 0u) {
        return BC250_PHX_POWER_ERR_BUSY;
    }

    oldPhase = State->Phase;
    oldFence = State->HwAccessLostFence;
    Bc250PhxPowerAbsorbStatusLocked(State, Status);

    if (Status->gfx_power_state == NAGI_PHX_GFX_POWER_D3) {
        State->HwAccessLostFence = BC250_PHX_FENCE_D3;
        if (State->Phase != BC250_PHX_POWER_PHASE_STOPPED) {
            State->Phase = BC250_PHX_POWER_PHASE_D3;
        }
    } else if (Status->gfx_power_state == NAGI_PHX_GFX_POWER_HIBERNATE) {
        State->HwAccessLostFence = BC250_PHX_FENCE_HIBERNATE;
        if (State->Phase != BC250_PHX_POWER_PHASE_STOPPED) {
            State->Phase = BC250_PHX_POWER_PHASE_HIBERNATE;
        }
    } else if (!Status->started) {
        /* Adapter is not started: never leave ACTIVE_ON / ACTIVE_GFXOFF / POWER_UNKNOWN / S0IX open. */
        if (State->Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON ||
            State->Phase == BC250_PHX_POWER_PHASE_ACTIVE_GFXOFF ||
            State->Phase == BC250_PHX_POWER_PHASE_POWER_UNKNOWN ||
            State->Phase == BC250_PHX_POWER_PHASE_S0IX)
        {
            State->Phase = BC250_PHX_POWER_PHASE_FAILED;
            State->LastOpFailed = 1u;
        }
    } else {
        /* Adapter is started and not in D3/HIBERNATE: degrade phase if GC readability dropped. */
        if (Status->gfx_power_state == NAGI_PHX_GFX_POWER_GFXOFF) {
            if (State->Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON) {
                State->Phase = BC250_PHX_POWER_PHASE_ACTIVE_GFXOFF;
            }
        } else if (Status->gfx_power_state == NAGI_PHX_GFX_POWER_MODERN_S0IX) {
            if (State->Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON ||
                State->Phase == BC250_PHX_POWER_PHASE_ACTIVE_GFXOFF ||
                State->Phase == BC250_PHX_POWER_PHASE_POWER_UNKNOWN)
            {
                State->Phase = BC250_PHX_POWER_PHASE_S0IX;
            }
        } else if (Status->gfx_power_state == NAGI_PHX_GFX_POWER_UNKNOWN ||
                   Status->gfx_power_state == NAGI_PHX_GFX_POWER_RESETTING)
        {
            if (State->Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON ||
                State->Phase == BC250_PHX_POWER_PHASE_ACTIVE_GFXOFF)
            {
                State->Phase = BC250_PHX_POWER_PHASE_POWER_UNKNOWN;
            }
        }
    }

    if (State->Phase != oldPhase || State->HwAccessLostFence != oldFence) {
        State->PowerEpoch = Bc250PhxPowerBumpNonZero(State->PowerEpoch);
    }
    return BC250_PHX_POWER_OK;
}

/* Internal helper: arm InTransition and populate OutPlan. */
BC250_PHX_POWER_INLINE int
Bc250PhxPowerArmPlan(BC250_PHX_POWER_STATE *State,
                     uint32_t Op,
                     uint32_t TargetPhase,
                     uint32_t ResetNodeMask,
                     uint32_t PhoenixQueueType,
                     uint32_t Vmid,
                     uint32_t Flags,
                     BC250_PHX_POWER_PLAN *OutPlan)
{
    uint64_t tok = Bc250PhxPowerBumpNonZero(State->TransitionToken);

    State->PriorPhase = State->Phase;
    State->PendingOp = Op;
    State->InTransition = 1u;
    State->TransitionToken = tok;

    OutPlan->Op = Op;
    OutPlan->TargetPhase = TargetPhase;
    OutPlan->ResetNodeMask = ResetNodeMask;
    OutPlan->PhoenixQueueType = PhoenixQueueType;
    OutPlan->Vmid = Vmid;
    OutPlan->Flags = Flags;
    OutPlan->TransitionToken = tok;
    OutPlan->PowerEpoch = State->PowerEpoch;
    return BC250_PHX_POWER_OK;
}

/* Begin initial PnP adapter start (STOPPED -> nagi_phx_order_start -> ACTIVE_ON).
 * Permitted even when STOPPED carries a preserved D3/HIBERNATE HwAccessLostFence
 * (order_start clears D3/HIBERNATE on fresh bring-up), unless poisoned. */
BC250_PHX_POWER_INLINE int
Bc250PhxPowerBeginStart(BC250_PHX_POWER_STATE *State,
                        int IommuExclusiveActive,
                        BC250_PHX_POWER_PLAN *OutPlan)
{
    if (State == 0 || OutPlan == 0) {
        return BC250_PHX_POWER_ERR_NULL;
    }
    if (Bc250PhxPowerRangesOverlap(State, sizeof(*State), OutPlan, sizeof(*OutPlan))) {
        return BC250_PHX_POWER_ERR_INVALID;
    }
    Bc250PhxPowerZeroPlan(OutPlan);
    if (!Bc250PhxPowerStateInitialized(State)) {
        return BC250_PHX_POWER_ERR_INVALID_STATE;
    }
    if (State->InTransition != 0u) {
        return BC250_PHX_POWER_ERR_BUSY;
    }
    if (IommuExclusiveActive != 0) {
        return BC250_PHX_POWER_ERR_IOMMU_BUSY;
    }
    if (State->Phase != BC250_PHX_POWER_PHASE_STOPPED) {
        return BC250_PHX_POWER_ERR_INVALID_STATE;
    }
    if (Bc250PhxPowerIsPoisoned(State)) {
        return BC250_PHX_POWER_ERR_REBIND_FORBIDDEN;
    }

    return Bc250PhxPowerArmPlan(
        State,
        BC250_PHX_POWER_OP_ORDER_START,
        BC250_PHX_POWER_PHASE_ACTIVE_ON,
        BC250_PHX_POWER_NODE_MASK_ALL,
        BC250_PHX_POWER_QUEUE_NONE,
        0u,
        BC250_PHX_PLAN_FLAG_REQUIRES_SYNC_IDLE_SEQ |
            BC250_PHX_PLAN_FLAG_REQUIRES_POWER_ON_VERIFY,
        OutPlan);
}

/* Begin PnP StopDevice (any non-STOPPED phase -> nagi_phx_order_stop -> STOPPED).
 * Already STOPPED returns OP_NONE idempotently. Preserves any active D3/HIBERNATE
 * HwAccessLostFence across stop (matching nagi_phx_order_stop()). */
BC250_PHX_POWER_INLINE int
Bc250PhxPowerBeginStop(BC250_PHX_POWER_STATE *State,
                       int IommuExclusiveActive,
                       BC250_PHX_POWER_PLAN *OutPlan)
{
    uint32_t flags = BC250_PHX_PLAN_FLAG_REQUIRES_QUEUE_EPOCH_RESET;

    if (State == 0 || OutPlan == 0) {
        return BC250_PHX_POWER_ERR_NULL;
    }
    if (Bc250PhxPowerRangesOverlap(State, sizeof(*State), OutPlan, sizeof(*OutPlan))) {
        return BC250_PHX_POWER_ERR_INVALID;
    }
    Bc250PhxPowerZeroPlan(OutPlan);
    if (!Bc250PhxPowerStateInitialized(State)) {
        return BC250_PHX_POWER_ERR_INVALID_STATE;
    }
    if (State->InTransition != 0u) {
        return BC250_PHX_POWER_ERR_BUSY;
    }
    if (IommuExclusiveActive != 0) {
        return BC250_PHX_POWER_ERR_IOMMU_BUSY;
    }
    if (State->Phase == BC250_PHX_POWER_PHASE_STOPPED) {
        OutPlan->TargetPhase = BC250_PHX_POWER_PHASE_STOPPED;
        if (State->HwAccessLostFence != BC250_PHX_FENCE_NONE) {
            OutPlan->Flags = BC250_PHX_PLAN_FLAG_HW_ACCESS_ALREADY_LOST;
        }
        OutPlan->PowerEpoch = State->PowerEpoch;
        return BC250_PHX_POWER_OK;
    }
    if (Bc250PhxPowerIsHwAccessLost(State)) {
        flags |= BC250_PHX_PLAN_FLAG_HW_ACCESS_ALREADY_LOST;
    }

    return Bc250PhxPowerArmPlan(
        State,
        BC250_PHX_POWER_OP_ORDER_STOP,
        BC250_PHX_POWER_PHASE_STOPPED,
        BC250_PHX_POWER_NODE_MASK_ALL,
        BC250_PHX_POWER_QUEUE_NONE,
        0u,
        flags,
        OutPlan);
}

/* Begin WDDM DxgkDdiSetPowerState(DISPLAY_ADAPTER_HW_ID, DevicePowerState, ActionType). */
BC250_PHX_POWER_INLINE int
Bc250PhxPowerBeginSetPowerState(BC250_PHX_POWER_STATE *State,
                                uint32_t DevicePowerState,
                                uint32_t ActionType,
                                int IommuExclusiveActive,
                                BC250_PHX_POWER_PLAN *OutPlan)
{
    if (State == 0 || OutPlan == 0) {
        return BC250_PHX_POWER_ERR_NULL;
    }
    if (Bc250PhxPowerRangesOverlap(State, sizeof(*State), OutPlan, sizeof(*OutPlan))) {
        return BC250_PHX_POWER_ERR_INVALID;
    }
    Bc250PhxPowerZeroPlan(OutPlan);
    if (!Bc250PhxPowerStateInitialized(State)) {
        return BC250_PHX_POWER_ERR_INVALID_STATE;
    }
    if (DevicePowerState < BC250_PHX_POWER_DEVICE_D0 ||
        DevicePowerState > BC250_PHX_POWER_DEVICE_D3)
    {
        return BC250_PHX_POWER_ERR_INVALID;
    }
    if (ActionType == BC250_PHX_POWER_ACTION_RESERVED ||
        ActionType > BC250_PHX_POWER_ACTION_DISPLAY_OFF)
    {
        return BC250_PHX_POWER_ERR_INVALID;
    }
    if (DevicePowerState == BC250_PHX_POWER_DEVICE_D1 ||
        DevicePowerState == BC250_PHX_POWER_DEVICE_D2)
    {
        return BC250_PHX_POWER_ERR_UNSUPPORTED;
    }
    if (State->InTransition != 0u) {
        return BC250_PHX_POWER_ERR_BUSY;
    }
    if (IommuExclusiveActive != 0) {
        return BC250_PHX_POWER_ERR_IOMMU_BUSY;
    }

    if (DevicePowerState == BC250_PHX_POWER_DEVICE_D0) {
        if (State->Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON) {
            OutPlan->TargetPhase = BC250_PHX_POWER_PHASE_ACTIVE_ON;
            OutPlan->PowerEpoch = State->PowerEpoch;
            return BC250_PHX_POWER_OK;
        }
        if (State->Phase == BC250_PHX_POWER_PHASE_ACTIVE_GFXOFF) {
            if (Bc250PhxPowerIsPoisoned(State)) {
                return BC250_PHX_POWER_ERR_REBIND_FORBIDDEN;
            }
            if (State->Trapped != 0u) {
                return BC250_PHX_POWER_ERR_TRAPPED;
            }
            return Bc250PhxPowerArmPlan(
                State,
                BC250_PHX_POWER_OP_GFXOFF_DISALLOW,
                BC250_PHX_POWER_PHASE_ACTIVE_ON,
                0u,
                BC250_PHX_POWER_QUEUE_NONE,
                0u,
                BC250_PHX_PLAN_FLAG_REQUIRES_POWER_ON_VERIFY,
                OutPlan);
        }
        if (State->Phase == BC250_PHX_POWER_PHASE_S0IX) {
            if (Bc250PhxPowerIsPoisoned(State)) {
                return BC250_PHX_POWER_ERR_REBIND_FORBIDDEN;
            }
            if (State->Trapped != 0u) {
                return BC250_PHX_POWER_ERR_TRAPPED;
            }
            return Bc250PhxPowerArmPlan(
                State,
                BC250_PHX_POWER_OP_ORDER_MODERN_STANDBY_EXIT,
                BC250_PHX_POWER_PHASE_ACTIVE_ON,
                0u,
                BC250_PHX_POWER_QUEUE_NONE,
                0u,
                BC250_PHX_PLAN_FLAG_REQUIRES_POWER_ON_VERIFY,
                OutPlan);
        }
        if (State->Phase == BC250_PHX_POWER_PHASE_D3 ||
            State->Phase == BC250_PHX_POWER_PHASE_HIBERNATE)
        {
            if (Bc250PhxPowerIsPoisoned(State)) {
                return BC250_PHX_POWER_ERR_REBIND_FORBIDDEN;
            }
            return Bc250PhxPowerArmPlan(
                State,
                BC250_PHX_POWER_OP_ORDER_START,
                BC250_PHX_POWER_PHASE_ACTIVE_ON,
                BC250_PHX_POWER_NODE_MASK_ALL,
                BC250_PHX_POWER_QUEUE_NONE,
                0u,
                BC250_PHX_PLAN_FLAG_REQUIRES_SYNC_IDLE_SEQ |
                    BC250_PHX_PLAN_FLAG_REQUIRES_POWER_ON_VERIFY,
                OutPlan);
        }
        /* STOPPED, POWER_UNKNOWN, RESETTING, FAILED cannot enter D0 via SetPowerState. */
        return BC250_PHX_POWER_ERR_INVALID_STATE;
    }

    /* Target is PowerDeviceD3. */
    if (State->Phase == BC250_PHX_POWER_PHASE_STOPPED) {
        /* Pre-start / already-stopped adapter performs zero hardware MMIO on D3. */
        OutPlan->TargetPhase = BC250_PHX_POWER_PHASE_STOPPED;
        if (State->HwAccessLostFence != BC250_PHX_FENCE_NONE) {
            OutPlan->Flags = BC250_PHX_PLAN_FLAG_HW_ACCESS_ALREADY_LOST;
        }
        OutPlan->PowerEpoch = State->PowerEpoch;
        return BC250_PHX_POWER_OK;
    }

    /* S4 Hibernate: Mode 2 reset BEFORE MP1 unload, then zero-MMIO fence. */
    if (ActionType == BC250_PHX_POWER_ACTION_HIBERNATE) {
        if (State->Phase == BC250_PHX_POWER_PHASE_HIBERNATE) {
            OutPlan->TargetPhase = BC250_PHX_POWER_PHASE_HIBERNATE;
            OutPlan->Flags = BC250_PHX_PLAN_FLAG_HW_ACCESS_ALREADY_LOST;
            OutPlan->PowerEpoch = State->PowerEpoch;
            return BC250_PHX_POWER_OK;
        }
        if (Bc250PhxPowerIsHwAccessLost(State)) {
            /* Hardware access is already lost: matches nagi_phx_order_hibernate() ERR_NOT_READY. */
            return BC250_PHX_POWER_ERR_HW_ACCESS_LOST;
        }
        return Bc250PhxPowerArmPlan(
            State,
            BC250_PHX_POWER_OP_ORDER_HIBERNATE,
            BC250_PHX_POWER_PHASE_HIBERNATE,
            BC250_PHX_POWER_NODE_MASK_ALL,
            BC250_PHX_POWER_QUEUE_NONE,
            0u,
            BC250_PHX_PLAN_FLAG_ARMS_ZERO_MMIO_FENCE |
                BC250_PHX_PLAN_FLAG_REQUIRES_QUEUE_EPOCH_RESET,
            OutPlan);
    }

    /* Modern Standby (S0ix) when explicitly enabled, healthy (not poisoned/trapped),
     * and action is Sleep or DisplayOff. Keeps PSP/GFX/MES/SDMA alive. */
    if (State->AllowModernStandby != 0u &&
        (ActionType == BC250_PHX_POWER_ACTION_SLEEP ||
         ActionType == BC250_PHX_POWER_ACTION_DISPLAY_OFF))
    {
        if (State->Phase == BC250_PHX_POWER_PHASE_S0IX &&
            !Bc250PhxPowerIsPoisoned(State) && State->Trapped == 0u)
        {
            OutPlan->TargetPhase = BC250_PHX_POWER_PHASE_S0IX;
            OutPlan->PowerEpoch = State->PowerEpoch;
            return BC250_PHX_POWER_OK;
        }
        if (State->Phase == BC250_PHX_POWER_PHASE_D3 ||
            State->Phase == BC250_PHX_POWER_PHASE_HIBERNATE)
        {
            /* Already in a deeper lost-access state: zero MMIO, stay in deeper state. */
            OutPlan->TargetPhase = State->Phase;
            OutPlan->Flags = BC250_PHX_PLAN_FLAG_HW_ACCESS_ALREADY_LOST;
            OutPlan->PowerEpoch = State->PowerEpoch;
            return BC250_PHX_POWER_OK;
        }
        if (!Bc250PhxPowerIsPoisoned(State) &&
            State->Trapped == 0u &&
            (State->Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON ||
             State->Phase == BC250_PHX_POWER_PHASE_ACTIVE_GFXOFF ||
             State->Phase == BC250_PHX_POWER_PHASE_POWER_UNKNOWN))
        {
            return Bc250PhxPowerArmPlan(
                State,
                BC250_PHX_POWER_OP_ORDER_MODERN_STANDBY_ENTER,
                BC250_PHX_POWER_PHASE_S0IX,
                0u,
                BC250_PHX_POWER_QUEUE_NONE,
                0u,
                0u,
                OutPlan);
        }
        /* Poisoned, trapped, RESETTING, or FAILED cannot stay in S0ix: escalate to full D3 unwind. */
    }

    /* Full D3 (None, Shutdown*, WarmEject, poisoned/trapped S0ix fallback, or Sleep/DisplayOff without S0ix). */
    if (State->Phase == BC250_PHX_POWER_PHASE_D3 ||
        State->Phase == BC250_PHX_POWER_PHASE_HIBERNATE)
    {
        OutPlan->TargetPhase = State->Phase;
        OutPlan->Flags = BC250_PHX_PLAN_FLAG_HW_ACCESS_ALREADY_LOST;
        OutPlan->PowerEpoch = State->PowerEpoch;
        return BC250_PHX_POWER_OK;
    }

    return Bc250PhxPowerArmPlan(
        State,
        BC250_PHX_POWER_OP_ORDER_D3,
        BC250_PHX_POWER_PHASE_D3,
        BC250_PHX_POWER_NODE_MASK_ALL,
        BC250_PHX_POWER_QUEUE_NONE,
        0u,
        BC250_PHX_PLAN_FLAG_ARMS_ZERO_MMIO_FENCE |
            BC250_PHX_PLAN_FLAG_REQUIRES_QUEUE_EPOCH_RESET,
        OutPlan);
}

/* Begin runtime GFXOFF toggle (nagi_phx_gfx_off_control). Only valid in
 * ACTIVE_ON or ACTIVE_GFXOFF when not poisoned and not trapped. */
BC250_PHX_POWER_INLINE int
Bc250PhxPowerBeginGfxOff(BC250_PHX_POWER_STATE *State,
                         int EnableGfxOff,
                         int IommuExclusiveActive,
                         BC250_PHX_POWER_PLAN *OutPlan)
{
    if (State == 0 || OutPlan == 0) {
        return BC250_PHX_POWER_ERR_NULL;
    }
    if (Bc250PhxPowerRangesOverlap(State, sizeof(*State), OutPlan, sizeof(*OutPlan))) {
        return BC250_PHX_POWER_ERR_INVALID;
    }
    Bc250PhxPowerZeroPlan(OutPlan);
    if (!Bc250PhxPowerStateInitialized(State)) {
        return BC250_PHX_POWER_ERR_INVALID_STATE;
    }
    if (State->InTransition != 0u) {
        return BC250_PHX_POWER_ERR_BUSY;
    }
    if (IommuExclusiveActive != 0) {
        return BC250_PHX_POWER_ERR_IOMMU_BUSY;
    }
    if (Bc250PhxPowerIsHwAccessLost(State)) {
        return BC250_PHX_POWER_ERR_HW_ACCESS_LOST;
    }
    if (Bc250PhxPowerIsPoisoned(State)) {
        return BC250_PHX_POWER_ERR_REBIND_FORBIDDEN;
    }
    if (State->Trapped != 0u) {
        return BC250_PHX_POWER_ERR_TRAPPED;
    }
    if (State->Phase != BC250_PHX_POWER_PHASE_ACTIVE_ON &&
        State->Phase != BC250_PHX_POWER_PHASE_ACTIVE_GFXOFF)
    {
        return BC250_PHX_POWER_ERR_INVALID_STATE;
    }

    if (EnableGfxOff != 0) {
        if (State->Phase == BC250_PHX_POWER_PHASE_ACTIVE_GFXOFF) {
            OutPlan->TargetPhase = BC250_PHX_POWER_PHASE_ACTIVE_GFXOFF;
            OutPlan->PowerEpoch = State->PowerEpoch;
            return BC250_PHX_POWER_OK;
        }
        return Bc250PhxPowerArmPlan(
            State,
            BC250_PHX_POWER_OP_GFXOFF_ALLOW,
            BC250_PHX_POWER_PHASE_ACTIVE_GFXOFF,
            0u,
            BC250_PHX_POWER_QUEUE_NONE,
            0u,
            0u,
            OutPlan);
    }

    if (State->Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON) {
        OutPlan->TargetPhase = BC250_PHX_POWER_PHASE_ACTIVE_ON;
        OutPlan->PowerEpoch = State->PowerEpoch;
        return BC250_PHX_POWER_OK;
    }
    return Bc250PhxPowerArmPlan(
        State,
        BC250_PHX_POWER_OP_GFXOFF_DISALLOW,
        BC250_PHX_POWER_PHASE_ACTIVE_ON,
        0u,
        BC250_PHX_POWER_QUEUE_NONE,
        0u,
        BC250_PHX_PLAN_FLAG_REQUIRES_POWER_ON_VERIFY,
        OutPlan);
}

/* Begin per-engine TDR (DxgkDdiResetEngine -> nagi_phx_queue_reset_legacy).
 * Trapped adapters cannot run nagi_phx_queue_reset_legacy() (forward_op_blocked)
 * and must escalate directly to adapter-wide Mode 2 reset. */
BC250_PHX_POWER_INLINE int
Bc250PhxPowerBeginEngineReset(BC250_PHX_POWER_STATE *State,
                              uint32_t WddmNodeId,
                              uint32_t Vmid,
                              int IommuExclusiveActive,
                              BC250_PHX_POWER_PLAN *OutPlan)
{
    uint32_t queueType;
    uint32_t flags;

    if (State == 0 || OutPlan == 0) {
        return BC250_PHX_POWER_ERR_NULL;
    }
    if (Bc250PhxPowerRangesOverlap(State, sizeof(*State), OutPlan, sizeof(*OutPlan))) {
        return BC250_PHX_POWER_ERR_INVALID;
    }
    Bc250PhxPowerZeroPlan(OutPlan);
    if (!Bc250PhxPowerStateInitialized(State)) {
        return BC250_PHX_POWER_ERR_INVALID_STATE;
    }
    queueType = Bc250PhxPowerWddmNodeToQueue(WddmNodeId);
    if (queueType == BC250_PHX_POWER_QUEUE_NONE || Vmid > 7u) {
        return BC250_PHX_POWER_ERR_INVALID;
    }
    if (State->InTransition != 0u) {
        return BC250_PHX_POWER_ERR_BUSY;
    }
    if (IommuExclusiveActive != 0) {
        return BC250_PHX_POWER_ERR_IOMMU_BUSY;
    }
    if (Bc250PhxPowerIsHwAccessLost(State)) {
        return BC250_PHX_POWER_ERR_HW_ACCESS_LOST;
    }
    if (Bc250PhxPowerIsPoisoned(State)) {
        return BC250_PHX_POWER_ERR_REBIND_FORBIDDEN;
    }
    if (State->Trapped != 0u) {
        return BC250_PHX_POWER_ERR_TRAPPED;
    }
    if (State->Phase != BC250_PHX_POWER_PHASE_ACTIVE_ON &&
        State->Phase != BC250_PHX_POWER_PHASE_ACTIVE_GFXOFF)
    {
        return BC250_PHX_POWER_ERR_INVALID_STATE;
    }

    flags = BC250_PHX_PLAN_FLAG_REQUIRES_QUEUE_EPOCH_RESET |
            BC250_PHX_PLAN_FLAG_REQUIRES_SYNC_IDLE_SEQ;
    if (State->Phase == BC250_PHX_POWER_PHASE_ACTIVE_GFXOFF) {
        flags |= BC250_PHX_PLAN_FLAG_REQUIRES_DISALLOW_GFXOFF |
                 BC250_PHX_PLAN_FLAG_REQUIRES_POWER_ON_VERIFY;
    }

    return Bc250PhxPowerArmPlan(
        State,
        BC250_PHX_POWER_OP_QUEUE_RESET_LEGACY,
        BC250_PHX_POWER_PHASE_ACTIVE_ON,
        (1u << WddmNodeId),
        queueType,
        Vmid,
        flags,
        OutPlan);
}

/* Begin adapter-wide TDR (DxgkDdiResetFromTimeout -> nagi_phx_order_mode2_reset).
 * Refused from S0IX because nagi_phx_order_mode2_reset() does not clear adev.in_s0ix
 * (caller must exit S0ix or escalate to D3/Hibernate first). */
BC250_PHX_POWER_INLINE int
Bc250PhxPowerBeginAdapterReset(BC250_PHX_POWER_STATE *State,
                               int IommuExclusiveActive,
                               BC250_PHX_POWER_PLAN *OutPlan)
{
    if (State == 0 || OutPlan == 0) {
        return BC250_PHX_POWER_ERR_NULL;
    }
    if (Bc250PhxPowerRangesOverlap(State, sizeof(*State), OutPlan, sizeof(*OutPlan))) {
        return BC250_PHX_POWER_ERR_INVALID;
    }
    Bc250PhxPowerZeroPlan(OutPlan);
    if (!Bc250PhxPowerStateInitialized(State)) {
        return BC250_PHX_POWER_ERR_INVALID_STATE;
    }
    if (State->InTransition != 0u) {
        return BC250_PHX_POWER_ERR_BUSY;
    }
    if (IommuExclusiveActive != 0) {
        return BC250_PHX_POWER_ERR_IOMMU_BUSY;
    }
    if (Bc250PhxPowerIsHwAccessLost(State)) {
        return BC250_PHX_POWER_ERR_HW_ACCESS_LOST;
    }
    if (State->Phase == BC250_PHX_POWER_PHASE_STOPPED ||
        State->Phase == BC250_PHX_POWER_PHASE_S0IX ||
        State->Phase == BC250_PHX_POWER_PHASE_RESETTING)
    {
        return BC250_PHX_POWER_ERR_INVALID_STATE;
    }

    return Bc250PhxPowerArmPlan(
        State,
        BC250_PHX_POWER_OP_ORDER_MODE2_RESET,
        BC250_PHX_POWER_PHASE_RESETTING,
        BC250_PHX_POWER_NODE_MASK_ALL,
        BC250_PHX_POWER_QUEUE_NONE,
        0u,
        BC250_PHX_PLAN_FLAG_REQUIRES_QUEUE_EPOCH_RESET,
        OutPlan);
}

/* Begin post-TDR adapter restart (DxgkDdiRestartFromTimeout).
 * Valid strictly from RESETTING when not poisoned and IOMMU exclusive access is inactive.
 * Plans OP_ORDER_STOP_THEN_START because nagi_phx_order_mode2_reset() clears started
 * without unwinding M5 SW objects (rings/MQDs/BOs/WB); the caller must execute
 * nagi_phx_order_stop() before nagi_phx_order_start(). */
BC250_PHX_POWER_INLINE int
Bc250PhxPowerBeginAdapterRestart(BC250_PHX_POWER_STATE *State,
                                 int IommuExclusiveActive,
                                 BC250_PHX_POWER_PLAN *OutPlan)
{
    if (State == 0 || OutPlan == 0) {
        return BC250_PHX_POWER_ERR_NULL;
    }
    if (Bc250PhxPowerRangesOverlap(State, sizeof(*State), OutPlan, sizeof(*OutPlan))) {
        return BC250_PHX_POWER_ERR_INVALID;
    }
    Bc250PhxPowerZeroPlan(OutPlan);
    if (!Bc250PhxPowerStateInitialized(State)) {
        return BC250_PHX_POWER_ERR_INVALID_STATE;
    }
    if (State->InTransition != 0u) {
        return BC250_PHX_POWER_ERR_BUSY;
    }
    if (IommuExclusiveActive != 0) {
        return BC250_PHX_POWER_ERR_IOMMU_BUSY;
    }
    if (State->Phase != BC250_PHX_POWER_PHASE_RESETTING) {
        return BC250_PHX_POWER_ERR_INVALID_STATE;
    }
    if (Bc250PhxPowerIsPoisoned(State)) {
        return BC250_PHX_POWER_ERR_REBIND_FORBIDDEN;
    }

    return Bc250PhxPowerArmPlan(
        State,
        BC250_PHX_POWER_OP_ORDER_STOP_THEN_START,
        BC250_PHX_POWER_PHASE_ACTIVE_ON,
        BC250_PHX_POWER_NODE_MASK_ALL,
        BC250_PHX_POWER_QUEUE_NONE,
        0u,
        BC250_PHX_PLAN_FLAG_REQUIRES_SYNC_IDLE_SEQ |
            BC250_PHX_PLAN_FLAG_REQUIRES_POWER_ON_VERIFY |
            BC250_PHX_PLAN_FLAG_REQUIRES_SW_STOP_BEFORE_START,
        OutPlan);
}

/* Complete an in-flight planned transition identified by TransitionToken.
 * PowerOnVerified must be non-zero only after GC readability is proven and
 * nagi_phx_gfx_check_readable() == NAGI_PHX_OK (following
 * nagi_phx_gfx_set_power_state(..., NAGI_PHX_GFX_POWER_ON) when exiting S0ix).
 * PostStatus is optional; when provided, started and gfx_power_state are
 * enforced fail-closed alongside trap/poison telemetry. */
BC250_PHX_POWER_INLINE int
Bc250PhxPowerComplete(BC250_PHX_POWER_STATE *State,
                      uint64_t TransitionToken,
                      int Succeeded,
                      int PowerOnVerified,
                      const NagiPhxStatus *PostStatus)
{
    uint32_t op;
    uint32_t prior;
    int hasStatus = 0;
    int statusStarted = 1;
    int statusLostD3 = 0;
    int statusLostHib = 0;
    NagiPhxGfxPowerState statusGfx = NAGI_PHX_GFX_POWER_UNKNOWN;

    if (State == 0) {
        return BC250_PHX_POWER_ERR_NULL;
    }
    if (PostStatus != 0) {
        if (Bc250PhxPowerRangesOverlap(State, sizeof(*State), PostStatus, sizeof(*PostStatus))) {
            return BC250_PHX_POWER_ERR_INVALID;
        }
        if (!Bc250PhxPowerStatusValid(PostStatus)) {
            return BC250_PHX_POWER_ERR_INVALID;
        }
        hasStatus = 1;
        statusStarted = PostStatus->started ? 1 : 0;
        statusGfx = PostStatus->gfx_power_state;
        statusLostD3 = (statusGfx == NAGI_PHX_GFX_POWER_D3) ? 1 : 0;
        statusLostHib = (statusGfx == NAGI_PHX_GFX_POWER_HIBERNATE) ? 1 : 0;
    }
    if (!Bc250PhxPowerStateInitialized(State)) {
        return BC250_PHX_POWER_ERR_INVALID_STATE;
    }
    if (State->InTransition == 0u) {
        return BC250_PHX_POWER_ERR_INVALID_STATE;
    }
    if (TransitionToken == 0ULL || TransitionToken != State->TransitionToken) {
        return BC250_PHX_POWER_ERR_STALE_TOKEN;
    }

    op = State->PendingOp;
    prior = State->PriorPhase;

    if (hasStatus) {
        Bc250PhxPowerAbsorbStatusLocked(State, PostStatus);
    }

    State->InTransition = 0u;
    State->PendingOp = BC250_PHX_POWER_OP_NONE;
    State->LastOpFailed = (Succeeded != 0) ? 0u : 1u;

    switch (op) {
    case BC250_PHX_POWER_OP_ORDER_START:
    case BC250_PHX_POWER_OP_ORDER_STOP_THEN_START:
        if (Succeeded != 0 && State->Trapped == 0u && !Bc250PhxPowerIsPoisoned(State) &&
            !statusLostD3 && !statusLostHib && statusStarted &&
            (!hasStatus || statusGfx == NAGI_PHX_GFX_POWER_ON || statusGfx == NAGI_PHX_GFX_POWER_UNKNOWN))
        {
            State->HwAccessLostFence = BC250_PHX_FENCE_NONE;
            if (PowerOnVerified != 0 && (!hasStatus || statusGfx == NAGI_PHX_GFX_POWER_ON)) {
                State->Phase = BC250_PHX_POWER_PHASE_ACTIVE_ON;
            } else {
                State->Phase = BC250_PHX_POWER_PHASE_POWER_UNKNOWN;
            }
        } else if (statusLostHib) {
            State->Phase = (prior == BC250_PHX_POWER_PHASE_STOPPED)
                               ? BC250_PHX_POWER_PHASE_STOPPED
                               : BC250_PHX_POWER_PHASE_HIBERNATE;
            State->HwAccessLostFence = BC250_PHX_FENCE_HIBERNATE;
            State->LastOpFailed = 1u;
        } else if (statusLostD3) {
            State->Phase = (prior == BC250_PHX_POWER_PHASE_STOPPED)
                               ? BC250_PHX_POWER_PHASE_STOPPED
                               : BC250_PHX_POWER_PHASE_D3;
            State->HwAccessLostFence = BC250_PHX_FENCE_D3;
            State->LastOpFailed = 1u;
        } else if (!hasStatus &&
                   (prior == BC250_PHX_POWER_PHASE_D3 || prior == BC250_PHX_POWER_PHASE_HIBERNATE))
        {
            /* order_start() may have failed at Step 0 before clearing D3/HIBERNATE:
             * without PostStatus proving otherwise, preserve the zero-MMIO fence. */
            State->Phase = prior;
            State->HwAccessLostFence = (prior == BC250_PHX_POWER_PHASE_HIBERNATE)
                                           ? BC250_PHX_FENCE_HIBERNATE
                                           : BC250_PHX_FENCE_D3;
            State->LastOpFailed = 1u;
        } else if (prior == BC250_PHX_POWER_PHASE_STOPPED) {
            State->Phase = BC250_PHX_POWER_PHASE_STOPPED;
            if (hasStatus) {
                State->HwAccessLostFence = BC250_PHX_FENCE_NONE;
            }
            State->LastOpFailed = 1u;
        } else {
            State->Phase = BC250_PHX_POWER_PHASE_FAILED;
            if (hasStatus) {
                State->HwAccessLostFence = BC250_PHX_FENCE_NONE;
            }
            State->LastOpFailed = 1u;
        }
        break;

    case BC250_PHX_POWER_OP_ORDER_STOP:
        if (Succeeded != 0 && State->Trapped == 0u && (!hasStatus || !statusStarted)) {
            State->Phase = BC250_PHX_POWER_PHASE_STOPPED;
            if (statusLostHib) {
                State->HwAccessLostFence = BC250_PHX_FENCE_HIBERNATE;
            } else if (statusLostD3) {
                State->HwAccessLostFence = BC250_PHX_FENCE_D3;
            }
            /* Otherwise preserve State->HwAccessLostFence (D3/HIBERNATE -> order_stop
             * keeps the zero-MMIO fence armed per nagi_phx_order.c). */
        } else if (statusLostHib) {
            State->Phase = BC250_PHX_POWER_PHASE_HIBERNATE;
            State->HwAccessLostFence = BC250_PHX_FENCE_HIBERNATE;
            State->LastOpFailed = 1u;
        } else if (statusLostD3) {
            State->Phase = BC250_PHX_POWER_PHASE_D3;
            State->HwAccessLostFence = BC250_PHX_FENCE_D3;
            State->LastOpFailed = 1u;
        } else if (State->HwAccessLostFence == BC250_PHX_FENCE_HIBERNATE) {
            State->Phase = BC250_PHX_POWER_PHASE_HIBERNATE;
            State->LastOpFailed = 1u;
        } else if (State->HwAccessLostFence == BC250_PHX_FENCE_D3) {
            State->Phase = BC250_PHX_POWER_PHASE_D3;
            State->LastOpFailed = 1u;
        } else {
            /* Unconfirmed/failed hardware stop refuses fresh BeginStart(). */
            State->Phase = BC250_PHX_POWER_PHASE_FAILED;
            State->LastOpFailed = 1u;
        }
        break;

    case BC250_PHX_POWER_OP_ORDER_D3:
        /* ADR 0022: nagi_phx_order_d3() ALWAYS arms the D3 zero-MMIO fence even on error. */
        if (statusLostHib) {
            State->Phase = BC250_PHX_POWER_PHASE_HIBERNATE;
            State->HwAccessLostFence = BC250_PHX_FENCE_HIBERNATE;
        } else {
            State->Phase = BC250_PHX_POWER_PHASE_D3;
            State->HwAccessLostFence = BC250_PHX_FENCE_D3;
        }
        break;

    case BC250_PHX_POWER_OP_ORDER_HIBERNATE:
        /* ADR 0022: nagi_phx_order_hibernate() ALWAYS arms the HIBERNATE zero-MMIO fence even on error. */
        State->Phase = BC250_PHX_POWER_PHASE_HIBERNATE;
        State->HwAccessLostFence = BC250_PHX_FENCE_HIBERNATE;
        break;

    case BC250_PHX_POWER_OP_ORDER_MODERN_STANDBY_ENTER:
        if (Succeeded != 0 && State->Trapped == 0u && !Bc250PhxPowerIsPoisoned(State) &&
            !statusLostD3 && !statusLostHib && statusStarted &&
            (!hasStatus || statusGfx == NAGI_PHX_GFX_POWER_MODERN_S0IX))
        {
            State->Phase = BC250_PHX_POWER_PHASE_S0IX;
        } else if (statusLostHib) {
            State->Phase = BC250_PHX_POWER_PHASE_HIBERNATE;
            State->HwAccessLostFence = BC250_PHX_FENCE_HIBERNATE;
            State->LastOpFailed = 1u;
        } else if (statusLostD3) {
            State->Phase = BC250_PHX_POWER_PHASE_D3;
            State->HwAccessLostFence = BC250_PHX_FENCE_D3;
            State->LastOpFailed = 1u;
        } else if (!statusStarted || State->Trapped != 0u || Bc250PhxPowerIsPoisoned(State)) {
            State->Phase = BC250_PHX_POWER_PHASE_FAILED;
            State->LastOpFailed = 1u;
        } else if (hasStatus) {
            State->LastOpFailed = 1u;
            if (statusGfx == NAGI_PHX_GFX_POWER_ON && prior == BC250_PHX_POWER_PHASE_ACTIVE_ON) {
                State->Phase = BC250_PHX_POWER_PHASE_ACTIVE_ON;
            } else if (statusGfx == NAGI_PHX_GFX_POWER_GFXOFF &&
                       (prior == BC250_PHX_POWER_PHASE_ACTIVE_ON ||
                        prior == BC250_PHX_POWER_PHASE_ACTIVE_GFXOFF))
            {
                State->Phase = BC250_PHX_POWER_PHASE_ACTIVE_GFXOFF;
            } else if (statusGfx == NAGI_PHX_GFX_POWER_UNKNOWN ||
                       (statusGfx == NAGI_PHX_GFX_POWER_GFXOFF &&
                        prior == BC250_PHX_POWER_PHASE_POWER_UNKNOWN))
            {
                State->Phase = BC250_PHX_POWER_PHASE_POWER_UNKNOWN;
            } else {
                State->Phase = BC250_PHX_POWER_PHASE_FAILED;
            }
        } else {
            /* Failed AllowGfxOff without PostStatus clears in_s0ix and leaves hardware in prior phase. */
            State->Phase = prior;
            State->LastOpFailed = 1u;
        }
        break;

    case BC250_PHX_POWER_OP_ORDER_MODERN_STANDBY_EXIT:
        if (Succeeded != 0 && State->Trapped == 0u && !Bc250PhxPowerIsPoisoned(State) &&
            !statusLostD3 && !statusLostHib && statusStarted &&
            (!hasStatus || statusGfx == NAGI_PHX_GFX_POWER_ON || statusGfx == NAGI_PHX_GFX_POWER_UNKNOWN))
        {
            /* nagi_phx_order_modern_standby_exit() sets GFX_POWER_UNKNOWN until POWER_ON is re-verified. */
            if (PowerOnVerified != 0 && (!hasStatus || statusGfx == NAGI_PHX_GFX_POWER_ON)) {
                State->Phase = BC250_PHX_POWER_PHASE_ACTIVE_ON;
            } else {
                State->Phase = BC250_PHX_POWER_PHASE_POWER_UNKNOWN;
            }
        } else if (statusLostHib) {
            State->Phase = BC250_PHX_POWER_PHASE_HIBERNATE;
            State->HwAccessLostFence = BC250_PHX_FENCE_HIBERNATE;
            State->LastOpFailed = 1u;
        } else if (statusLostD3) {
            State->Phase = BC250_PHX_POWER_PHASE_D3;
            State->HwAccessLostFence = BC250_PHX_FENCE_D3;
            State->LastOpFailed = 1u;
        } else {
            State->Phase = BC250_PHX_POWER_PHASE_FAILED;
            State->LastOpFailed = 1u;
        }
        break;

    case BC250_PHX_POWER_OP_ORDER_MODE2_RESET:
        if (Succeeded != 0 && State->Trapped == 0u && !statusLostD3 && !statusLostHib &&
            (!hasStatus || !statusStarted))
        {
            State->Phase = BC250_PHX_POWER_PHASE_RESETTING;
        } else if (statusLostHib) {
            State->Phase = BC250_PHX_POWER_PHASE_HIBERNATE;
            State->HwAccessLostFence = BC250_PHX_FENCE_HIBERNATE;
            State->LastOpFailed = 1u;
        } else if (statusLostD3) {
            State->Phase = BC250_PHX_POWER_PHASE_D3;
            State->HwAccessLostFence = BC250_PHX_FENCE_D3;
            State->LastOpFailed = 1u;
        } else {
            State->Phase = BC250_PHX_POWER_PHASE_FAILED;
            State->LastOpFailed = 1u;
        }
        break;

    case BC250_PHX_POWER_OP_QUEUE_RESET_LEGACY:
        if (Succeeded != 0 && State->Trapped == 0u && !Bc250PhxPowerIsPoisoned(State) &&
            !statusLostD3 && !statusLostHib && statusStarted &&
            (!hasStatus || statusGfx == NAGI_PHX_GFX_POWER_ON || statusGfx == NAGI_PHX_GFX_POWER_UNKNOWN))
        {
            if ((prior == BC250_PHX_POWER_PHASE_ACTIVE_GFXOFF && PowerOnVerified == 0) ||
                (hasStatus && statusGfx != NAGI_PHX_GFX_POWER_ON))
            {
                State->Phase = BC250_PHX_POWER_PHASE_POWER_UNKNOWN;
            } else {
                State->Phase = BC250_PHX_POWER_PHASE_ACTIVE_ON;
            }
        } else if (statusLostHib) {
            State->Phase = BC250_PHX_POWER_PHASE_HIBERNATE;
            State->HwAccessLostFence = BC250_PHX_FENCE_HIBERNATE;
            State->LastOpFailed = 1u;
        } else if (statusLostD3) {
            State->Phase = BC250_PHX_POWER_PHASE_D3;
            State->HwAccessLostFence = BC250_PHX_FENCE_D3;
            State->LastOpFailed = 1u;
        } else {
            State->Phase = BC250_PHX_POWER_PHASE_FAILED;
            State->LastOpFailed = 1u;
        }
        break;

    case BC250_PHX_POWER_OP_GFXOFF_ALLOW:
        if (Succeeded != 0 && State->Trapped == 0u && !Bc250PhxPowerIsPoisoned(State) &&
            !statusLostD3 && !statusLostHib && statusStarted &&
            (!hasStatus || statusGfx == NAGI_PHX_GFX_POWER_GFXOFF || statusGfx == NAGI_PHX_GFX_POWER_ON))
        {
            /* Respect nested gfxoff_refcount > 1 returning NAGI_PHX_OK while staying POWER_ON. */
            if (hasStatus && statusGfx == NAGI_PHX_GFX_POWER_ON) {
                State->Phase = BC250_PHX_POWER_PHASE_ACTIVE_ON;
            } else {
                State->Phase = BC250_PHX_POWER_PHASE_ACTIVE_GFXOFF;
            }
        } else if (statusLostHib) {
            State->Phase = BC250_PHX_POWER_PHASE_HIBERNATE;
            State->HwAccessLostFence = BC250_PHX_FENCE_HIBERNATE;
            State->LastOpFailed = 1u;
        } else if (statusLostD3) {
            State->Phase = BC250_PHX_POWER_PHASE_D3;
            State->HwAccessLostFence = BC250_PHX_FENCE_D3;
            State->LastOpFailed = 1u;
        } else if (!statusStarted || State->Trapped != 0u || Bc250PhxPowerIsPoisoned(State)) {
            State->Phase = BC250_PHX_POWER_PHASE_FAILED;
            State->LastOpFailed = 1u;
        } else if (hasStatus) {
            State->LastOpFailed = 1u;
            if (statusGfx == NAGI_PHX_GFX_POWER_ON) {
                State->Phase = BC250_PHX_POWER_PHASE_ACTIVE_ON;
            } else if (statusGfx == NAGI_PHX_GFX_POWER_UNKNOWN) {
                State->Phase = BC250_PHX_POWER_PHASE_POWER_UNKNOWN;
            } else {
                State->Phase = BC250_PHX_POWER_PHASE_FAILED;
            }
        } else {
            State->Phase = prior;
            State->LastOpFailed = 1u;
        }
        break;

    case BC250_PHX_POWER_OP_GFXOFF_DISALLOW:
        if (Succeeded != 0 && State->Trapped == 0u && !Bc250PhxPowerIsPoisoned(State) &&
            !statusLostD3 && !statusLostHib && statusStarted &&
            (!hasStatus || statusGfx == NAGI_PHX_GFX_POWER_ON || statusGfx == NAGI_PHX_GFX_POWER_UNKNOWN))
        {
            if (PowerOnVerified != 0 && (!hasStatus || statusGfx == NAGI_PHX_GFX_POWER_ON)) {
                State->Phase = BC250_PHX_POWER_PHASE_ACTIVE_ON;
            } else {
                State->Phase = BC250_PHX_POWER_PHASE_POWER_UNKNOWN;
            }
        } else if (statusLostHib) {
            State->Phase = BC250_PHX_POWER_PHASE_HIBERNATE;
            State->HwAccessLostFence = BC250_PHX_FENCE_HIBERNATE;
            State->LastOpFailed = 1u;
        } else if (statusLostD3) {
            State->Phase = BC250_PHX_POWER_PHASE_D3;
            State->HwAccessLostFence = BC250_PHX_FENCE_D3;
            State->LastOpFailed = 1u;
        } else {
            State->Phase = BC250_PHX_POWER_PHASE_FAILED;
            State->LastOpFailed = 1u;
        }
        break;

    default:
        State->Phase = BC250_PHX_POWER_PHASE_FAILED;
        State->LastOpFailed = 1u;
        break;
    }

    State->PowerEpoch = Bc250PhxPowerBumpNonZero(State->PowerEpoch);
    State->TransitionCount++;
    return BC250_PHX_POWER_OK;
}

/* Complete deferred POWER_UNKNOWN -> ACTIVE_ON verification after the caller
 * verifies GC readability, sets NAGI_PHX_GFX_POWER_ON via
 * nagi_phx_gfx_set_power_state(), and observes nagi_phx_gfx_check_readable() ==
 * NAGI_PHX_OK for ExpectedEpoch. */
BC250_PHX_POWER_INLINE int
Bc250PhxPowerConfirmPowerOn(BC250_PHX_POWER_STATE *State, uint64_t ExpectedEpoch)
{
    if (State == 0) {
        return BC250_PHX_POWER_ERR_NULL;
    }
    if (!Bc250PhxPowerStateInitialized(State)) {
        return BC250_PHX_POWER_ERR_INVALID_STATE;
    }
    if (State->InTransition != 0u) {
        return BC250_PHX_POWER_ERR_BUSY;
    }
    if (ExpectedEpoch == 0ULL || ExpectedEpoch != State->PowerEpoch) {
        return BC250_PHX_POWER_ERR_STALE_TOKEN;
    }
    if (State->Phase != BC250_PHX_POWER_PHASE_POWER_UNKNOWN) {
        return BC250_PHX_POWER_ERR_INVALID_STATE;
    }
    if (Bc250PhxPowerIsPoisoned(State)) {
        return BC250_PHX_POWER_ERR_REBIND_FORBIDDEN;
    }
    if (State->Trapped != 0u) {
        return BC250_PHX_POWER_ERR_TRAPPED;
    }
    State->Phase = BC250_PHX_POWER_PHASE_ACTIVE_ON;
    State->PowerEpoch = Bc250PhxPowerBumpNonZero(State->PowerEpoch);
    return BC250_PHX_POWER_OK;
}

/* ---- Runtime GFXOFF Hysteresis State Machine (AMD_GFX_OFF_DELAY_MS = 100 ms) ----
 *
 * Pure-C, WDK-free state machine backing PhoenixHostFlushGartTlb()'s deferred
 * GFXOFF release (matching Linux amdgpu_gfx_off_ctrl AMD_GFX_OFF_DELAY_MS).
 * Callers serialize all transitions under a PASSIVE_LEVEL KMUTEX.
 */
#define BC250_PHX_GFXOFF_DELAY_MS     100u
#define BC250_PHX_GFXOFF_DELAY_100NS  1000000ULL

#define BC250_PHX_HYST_ACTION_NONE    0u
#define BC250_PHX_HYST_ACTION_REARM   1u
#define BC250_PHX_HYST_ACTION_RELEASE 2u

typedef struct _BC250_PHX_GFXOFF_HYST {
    uint64_t LastActivity100ns;
    uint32_t Held;
    uint32_t TimerArmed;
    uint32_t Closing;
    uint32_t Acquires;
    uint32_t FastHits;
    uint32_t Releases;
    uint32_t Rearms;
} BC250_PHX_GFXOFF_HYST;

BC250_PHX_POWER_INLINE void
Bc250PhxGfxOffHystInit(BC250_PHX_GFXOFF_HYST *Hyst)
{
    if (Hyst == 0) {
        return;
    }
    Hyst->LastActivity100ns = 0ULL;
    Hyst->Held = 0u;
    Hyst->TimerArmed = 0u;
    Hyst->Closing = 0u;
    Hyst->Acquires = 0u;
    Hyst->FastHits = 0u;
    Hyst->Releases = 0u;
    Hyst->Rearms = 0u;
}

BC250_PHX_POWER_INLINE int
Bc250PhxGfxOffHystBegin(BC250_PHX_GFXOFF_HYST *Hyst,
                        uint64_t Now100ns,
                        uint32_t *OutNeedAcquire,
                        uint32_t *OutNeedArmTimer)
{
    if (OutNeedAcquire != 0) {
        *OutNeedAcquire = 0u;
    }
    if (OutNeedArmTimer != 0) {
        *OutNeedArmTimer = 0u;
    }
    if (Hyst == 0 || OutNeedAcquire == 0 || OutNeedArmTimer == 0) {
        return BC250_PHX_POWER_ERR_NULL;
    }
    if (Hyst->Closing != 0u) {
        return BC250_PHX_POWER_ERR_INVALID_STATE;
    }
    Hyst->LastActivity100ns = Now100ns;
    if (Hyst->Held == 0u) {
        *OutNeedAcquire = 1u;
        *OutNeedArmTimer = 1u;
        return BC250_PHX_POWER_OK;
    }
    Hyst->FastHits++;
    *OutNeedAcquire = 0u;
    if (Hyst->TimerArmed == 0u) {
        Hyst->TimerArmed = 1u;
        *OutNeedArmTimer = 1u;
    } else {
        *OutNeedArmTimer = 0u;
    }
    return BC250_PHX_POWER_OK;
}

BC250_PHX_POWER_INLINE void
Bc250PhxGfxOffHystCommitAcquire(BC250_PHX_GFXOFF_HYST *Hyst)
{
    if (Hyst == 0) {
        return;
    }
    Hyst->Held = 1u;
    Hyst->TimerArmed = 1u;
    Hyst->Acquires++;
}

BC250_PHX_POWER_INLINE uint32_t
Bc250PhxGfxOffHystEvalTimer(BC250_PHX_GFXOFF_HYST *Hyst,
                            uint64_t Now100ns,
                            uint64_t *OutRemaining100ns)
{
    uint64_t elapsed;

    if (OutRemaining100ns != 0) {
        *OutRemaining100ns = 0ULL;
    }
    if (Hyst == 0) {
        return BC250_PHX_HYST_ACTION_NONE;
    }
    if (Hyst->Closing != 0u || Hyst->Held == 0u) {
        Hyst->TimerArmed = 0u;
        return BC250_PHX_HYST_ACTION_NONE;
    }
    elapsed = (Now100ns >= Hyst->LastActivity100ns)
                  ? (Now100ns - Hyst->LastActivity100ns)
                  : 0ULL;
    if (elapsed >= BC250_PHX_GFXOFF_DELAY_100NS) {
        Hyst->TimerArmed = 0u;
        return BC250_PHX_HYST_ACTION_RELEASE;
    }
    if (OutRemaining100ns != 0) {
        *OutRemaining100ns = BC250_PHX_GFXOFF_DELAY_100NS - elapsed;
    }
    Hyst->TimerArmed = 1u;
    Hyst->Rearms++;
    return BC250_PHX_HYST_ACTION_REARM;
}

BC250_PHX_POWER_INLINE void
Bc250PhxGfxOffHystCommitRelease(BC250_PHX_GFXOFF_HYST *Hyst)
{
    if (Hyst == 0) {
        return;
    }
    Hyst->Held = 0u;
    Hyst->TimerArmed = 0u;
    Hyst->Releases++;
}

BC250_PHX_POWER_INLINE void
Bc250PhxGfxOffHystBeginClose(BC250_PHX_GFXOFF_HYST *Hyst)
{
    if (Hyst == 0) {
        return;
    }
    Hyst->Closing = 1u;
    Hyst->TimerArmed = 0u;
}

BC250_PHX_POWER_INLINE void
Bc250PhxGfxOffHystFinishClose(BC250_PHX_GFXOFF_HYST *Hyst, uint32_t *OutWasHeld)
{
    if (OutWasHeld != 0) {
        *OutWasHeld = 0u;
    }
    if (Hyst == 0) {
        return;
    }
    if (OutWasHeld != 0) {
        *OutWasHeld = Hyst->Held;
    }
    Hyst->Held = 0u;
    Hyst->TimerArmed = 0u;
    Hyst->Closing = 1u;
}

/* ---- SMU Metrics Extended Clock Telemetry & Async Sample Gate -------------- */

#define BC250_PHX_SMU_SAMPLE_INTERVAL_100NS 20000000ULL /* 2.0 s */

/* Save successful metrics reads in the existing adapter allocation. A busy
 * start can evict the first load samples from the normal log. Only the stop
 * path formats them, after the sample worker has drained. The adapter's
 * metrics count is the sole write cursor. Resetting it starts a new trace. */
#define BC250_PHX_SMU_TRACE_CAPACITY 128u /* at most 129 log lines including the header */

typedef struct _BC250_PHX_SMU_TRACE_ENTRY {
    NagiPhxSmuMetrics Metrics;
    uint32_t Milliseconds;
    uint32_t GfxclkMhz;
    uint32_t FclkMhz;
    uint8_t ValidClocks;
    char Phase;
} BC250_PHX_SMU_TRACE_ENTRY;

typedef struct _BC250_PHX_SMU_TRACE {
    BC250_PHX_SMU_TRACE_ENTRY Entries[BC250_PHX_SMU_TRACE_CAPACITY];
} BC250_PHX_SMU_TRACE;

BC250_PHX_POWER_INLINE void
Bc250PhxSmuTraceRecord(BC250_PHX_SMU_TRACE *Trace, uint32_t Index,
                       uint32_t Milliseconds, char Phase,
                       const NagiPhxSmuMetrics *Metrics, const NagiPhxSmuClocks *Clocks)
{
    BC250_PHX_SMU_TRACE_ENTRY *entry;
    uint32_t valid;

    if (Trace == NULL || Metrics == NULL) {
        return;
    }
    entry = &Trace->Entries[Index % BC250_PHX_SMU_TRACE_CAPACITY];
    valid = Clocks ? Clocks->valid_mask : 0u;
    entry->Metrics = *Metrics;
    entry->Milliseconds = Milliseconds;
    entry->Phase = Phase;
    entry->ValidClocks = (uint8_t)(valid & (NAGI_PHX_SMU_CLK_GFXCLK_VALID | NAGI_PHX_SMU_CLK_FCLK_VALID));
    entry->GfxclkMhz = (valid & NAGI_PHX_SMU_CLK_GFXCLK_VALID) ? Clocks->gfxclk_mhz : 0u;
    entry->FclkMhz = (valid & NAGI_PHX_SMU_CLK_FCLK_VALID) ? Clocks->fclk_mhz : 0u;
}

BC250_PHX_POWER_INLINE void
Bc250PhxSmuTraceLog(const BC250_PHX_SMU_TRACE *Trace, uint32_t Count,
                    void (*WriteLine)(const char *, ...))
{
    uint32_t kept = Count < BC250_PHX_SMU_TRACE_CAPACITY ? Count : BC250_PHX_SMU_TRACE_CAPACITY;
    uint32_t i;

    if (Trace == NULL || WriteLine == NULL) {
        return;
    }
    WriteLine("phx: smu trace v1 n=%u kept=%u ms from log start B=boot P=periodic S=stop",
              Count, kept);
    for (i = Count - kept; i < Count; ++i) {
        const BC250_PHX_SMU_TRACE_ENTRY *entry = &Trace->Entries[i % BC250_PHX_SMU_TRACE_CAPACITY];
        const NagiPhxSmuMetrics *m = &entry->Metrics;

        /* Up to 157 bytes plus NUL. The outside log timestamp is the dump time.
         * Number, capture ms, phase, table counter (hex), STAPM current/OPN W,
         * socket/average socket/APU mW, throttle bits (hex), GFX activity and
         * temperature (hundredths)/ceiling MHz, table clocks in MHz, then
         * valid bits and the separate direct GFX/FCLK reads from this pass. */
        WriteLine("phx: smu t1 %u %u %c %X %u/%u %u/%u/%u %X %u/%u/%u %u/%u/%u/%u/%u %u/%u/%u.",
                  i + 1u, entry->Milliseconds, entry->Phase, m->metrics_counter,
                  (unsigned)m->stapm_current_limit_w, (unsigned)m->stapm_opn_limit_w,
                  (unsigned)m->current_socket_power_mw, (unsigned)m->average_socket_power_mw,
                  m->apu_power_mw, (unsigned)m->throttler_status,
                  (unsigned)m->gfx_activity_centi, (unsigned)m->gfx_temp_centi_c,
                  (unsigned)m->infra_gfx_max_freq_mhz, (unsigned)m->gfxclk_mhz,
                  (unsigned)m->avg_gfxclk_mhz, (unsigned)m->avg_fclk_mhz,
                  (unsigned)m->memclk_mhz, (unsigned)m->socclk_mhz,
                  (unsigned)entry->ValidClocks, entry->GfxclkMhz, entry->FclkMhz);
    }
}

typedef struct _BC250_PHX_SMU_CLOCK_STATS {
    uint32_t LastAvgGfxclkMhz;
    uint32_t PeakAvgGfxclkMhz;
    uint32_t MinAvgGfxclkMhz;
    uint32_t LastAvgFclkMhz;
    uint32_t PeakAvgFclkMhz;
    uint32_t MinAvgFclkMhz;
    uint32_t LastMemclkMhz;
    uint32_t PeakMemclkMhz;
    uint32_t MinMemclkMhz;
    uint32_t LastSocclkMhz;
    uint32_t PeakSocclkMhz;
    uint32_t MinSocclkMhz;
} BC250_PHX_SMU_CLOCK_STATS;

BC250_PHX_POWER_INLINE void
Bc250PhxSmuClockStatsInit(BC250_PHX_SMU_CLOCK_STATS *Stats)
{
    if (Stats == 0) {
        return;
    }
    Stats->LastAvgGfxclkMhz = 0u;
    Stats->PeakAvgGfxclkMhz = 0u;
    Stats->MinAvgGfxclkMhz = 0u;
    Stats->LastAvgFclkMhz = 0u;
    Stats->PeakAvgFclkMhz = 0u;
    Stats->MinAvgFclkMhz = 0u;
    Stats->LastMemclkMhz = 0u;
    Stats->PeakMemclkMhz = 0u;
    Stats->MinMemclkMhz = 0u;
    Stats->LastSocclkMhz = 0u;
    Stats->PeakSocclkMhz = 0u;
    Stats->MinSocclkMhz = 0u;
}

BC250_PHX_POWER_INLINE void
Bc250PhxSmuClockStatsUpdateOne(uint32_t Sample,
                               uint32_t *Last,
                               uint32_t *Peak,
                               uint32_t *Min)
{
    if (Sample == 0u) {
        return;
    }
    *Last = Sample;
    if (Sample > *Peak) {
        *Peak = Sample;
    }
    if (*Min == 0u || Sample < *Min) {
        *Min = Sample;
    }
}

BC250_PHX_POWER_INLINE void
Bc250PhxSmuClockStatsRecord(BC250_PHX_SMU_CLOCK_STATS *Stats,
                            const NagiPhxSmuMetrics *Metrics)
{
    if (Stats == 0 || Metrics == 0) {
        return;
    }
    Bc250PhxSmuClockStatsUpdateOne((uint32_t)Metrics->avg_gfxclk_mhz,
                                   &Stats->LastAvgGfxclkMhz,
                                   &Stats->PeakAvgGfxclkMhz,
                                   &Stats->MinAvgGfxclkMhz);
    Bc250PhxSmuClockStatsUpdateOne((uint32_t)Metrics->avg_fclk_mhz,
                                   &Stats->LastAvgFclkMhz,
                                   &Stats->PeakAvgFclkMhz,
                                   &Stats->MinAvgFclkMhz);
    Bc250PhxSmuClockStatsUpdateOne((uint32_t)Metrics->memclk_mhz,
                                   &Stats->LastMemclkMhz,
                                   &Stats->PeakMemclkMhz,
                                   &Stats->MinMemclkMhz);
    Bc250PhxSmuClockStatsUpdateOne((uint32_t)Metrics->socclk_mhz,
                                   &Stats->LastSocclkMhz,
                                   &Stats->PeakSocclkMhz,
                                   &Stats->MinSocclkMhz);
}

BC250_PHX_POWER_INLINE int
Bc250PhxSmuSampleDue(uint64_t Now100ns, uint64_t LastSample100ns)
{
    if (LastSample100ns == 0ULL) {
        return 1;
    }
    if (Now100ns <= LastSample100ns) {
        return 0;
    }
    return ((Now100ns - LastSample100ns) >= BC250_PHX_SMU_SAMPLE_INTERVAL_100NS) ? 1 : 0;
}

#if defined(__cplusplus)
}
#endif

#endif /* BC250_PHOENIX_POWER_BRIDGE_H */
