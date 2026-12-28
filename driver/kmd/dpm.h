/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// DPM state of one adapter (dpm.c, docs/design/dpm.md). The policy is driver/shim/bc250_dpm.c; this is
// what the miniport keeps around it: the governor thread, the busy accounting the submit path feeds, the
// guard's persistence and the telemetry snapshot.
#pragma once
#include "bc250_dpm.h"
#include "bc250_dpm_ss.h"
// The periodic telemetry block's cadence and its decision (BD-097): BC250_DPM_LOG_MS, BC250_DPM_IDLE_LOG_MS,
// BC250_DPM_IDLE_LOG_MAX_MS and Bc250DpmTelemetryDue live there, so the host test can drive the whole rule.
#include "dpm_log_cadence.h"
#include "dpm_sustain_log.h"        // BD-336: the sustained raise's word and lines
#include "start_mark.h"

#define BC250_DPM_TICK_MS 25u               // the governor's period; the timer resolution may stretch it
#define BC250_DPM_VERIFY_MS 1000u           // SMU readback of clock and VID
#define BC250_DPM_ERROR_LIMIT 3u            // failed transitions in a row before the governor gives up

typedef struct _BC250_DPM_SNAP {
    ULONG Flags;                            // BC250_DPM_FLAG_*
    ULONG Mode, Requested, Reason, Throttle;
    ULONG MaxMHz, CapMHz, TargetMHz, WantMHz, CurrentMHz, CurrentMv, ObservedMHz, ObservedVid;
    LONG TemperatureMc;
    ULONG BusyPermille, BusyAvgPermille;    // the governor's input (GRBM when BusySource says so), its average
    ULONG SubmitBusyPermille, SdmaBusyPermille, BusySource, HwSamples;
    ULONG Raises, Lowers, ThermalEvents, Errors, Resyncs;
    ULONGLONG Ticks, BusyTime100ns, UptimeMs;
    ULONG TuneApplied, FloorTicks;          // 0.7.185: the tune serial the governor runs with; Gov.floor_ticks
    ULONG SoftReleases;                     // 0.7.197: Gov.soft_releases
    ULONG WarmHolds;                        // 0.7.200: Gov.warm_holds, driver log only (not in the escape)
    ULONG RampHolds;                        // 0.7.203: Gov.ramp_holds, driver log only (not in the escape)
    ULONG RecallRaises, RecallRevokes, RecallLevel; // BD-228: Gov.recall_raises, recall_revokes, recall_level, log only
    // 0.7.213, the soft thermal zone (BD-087): what the zone did, and the lead of the last tick, driver log only.
    // ZoneLeadOk says whether the slope ring could measure a lead at all in that tick and ZoneLeadGaps counts the ticks
    // where it could not, so a lead of 0 on a flat die reads differently from a sensor that keeps failing (0.7.213
    // safety review, finding 6). ZoneIdleHolds counts the ticks in which the zone's threshold was met and the zone did
    // not act because the GPU was idle (finding 2).
    ULONG ZoneSteps, ZoneTicks, ZoneLeadGaps, ZoneIdleHolds;
    LONG ZoneLeadMc;
    BOOLEAN ZoneLeadOk;
    // BD-281, driver log only: this start's rate rule and high-clock zone thresholds (0: the rule is off by setting)
    // and Gov's counters. The log summary names the rules from these after the ring overwrote the start lines.
    ULONG RateMcPerS, RateFromMc, HighMc, HighMHz, RateSteps, RateLevels, HighSteps, HighHolds;
    // BD-329, driver log only: the sustained raise's hold of this start (0: off) and Gov's counters.
    // SustainTargetPermille (BD-336) is the mean busy share that the window must reach (Gov.tune.target_permille).
    ULONG SustainMs, SustainRaises, SustainRefusals, SustainTargetPermille;
    // 0.7.207, the idle state. IdleMHz is the point in force, 0 when the state is off for this start
    // (bc250_dpm_idle_mhz: DpmIdleMHz 0, a refused setting, or a point the firmware refused).
    ULONG IdleMHz, IdleHoldMs, IdleBusyPermille;
    ULONG IdleEntries, IdleExits, IdleRefusals;
    ULONGLONG IdleMs;                       // time held at the idle point
    // 0.7.216.6, the idle point's hysteresis: the slow exit's share in force and how the exits split between the one
    // busy tick (fast) and the trailing window (slow). Driver log only, not in the escape.
    ULONG IdleLeavePermille, IdleFastExits, IdleSlowExits;
    // BD-127, the compute threshold set: the three thresholds of this start's set, the live context count the
    // last tick read, and what the set did. ComputeOn is the setting (DpmComputeProfile), ComputeSet says
    // whether the last tick governed with it. BC250_DPM_FLAG_COMPUTE carries ComputeSet to the escape; the
    // rest is driver log only, like the zone's and the arm's counters.
    ULONG ComputeUpPermille, ComputeTargetPermille, ComputeDownPermille;
    ULONG ComputeContexts, ComputeEntries, ComputeTicks;
    BOOLEAN ComputeOn, ComputeSet;
    // 0.7.210, the operator's V/F curve. CurrentMv above already comes from the active curve; these three are
    // what the telemetry line and the escape's flags need. Serial counts changes of the active curve, Applied is
    // the serial the governor has put into the hardware.
    ULONG CurveSerial, CurveApplied, CurveTrialRemainingMs;
    // 0.7.216.7, the joint power arm (C62): what it wants, what the CPU surface has in the chip and the limit it is
    // measured from, why, and its counters. The flags BC250_DPM_FLAG_JOINT and _JOINT_CAP reach the escape; the rest
    // is driver log only.
    ULONG JointWantMHz, JointAppliedMHz, JointBaseMHz, JointReason;
    ULONG JointEngages, JointStepsDown, JointStepsUp, JointReleases, JointSends, JointRefusals;
    BOOLEAN JointReady;
    // Issue #48: opt-in software socket-power ceiling snapshot (ABI 4).
    ULONG PowerCapW, PowerCapMHz, PowerSteps, PowerReleases;
    // Opt-in coupled Q10 state-space governor diagnostics (driver log only, not in RUN_DPM escape ABI).
    BOOLEAN SsOn;
    LONG SsAlphaQ10;
    LONG SsTeffGpuMc;
} BC250_DPM_SNAP;

typedef struct _BC250_DPM_STATE {
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    struct _PHOENIX_KMD_STATE *PhoenixFloorOwner; // SnapLock, valid only during a live start
    ULONGLONG PhoenixFloorEpoch;
#endif
    KMUTEX Lock;                            // Start/Stop/Confirm: PASSIVE_LEVEL registry transitions
    KMUTEX TickLock;                        // held by the thread for one tick; Pause waits on it
    KSPIN_LOCK SnapLock;                    // Snap, read by the escape
    KEVENT StopEvent;
    PKTHREAD Thread;
    BOOLEAN Created;                        // the thread exists
    BC250_START_MARK Mark;                  // of this start's request
    volatile LONG Paused;                   // a power transition: no SMU traffic
    // BD-275: a system power transition has started and the system is not back in S0. The governor holds the floor,
    // so nothing marks the session. DpmSystemPower sets it at \Callback\PowerState and DpmPause for a system action;
    // the release of that notification and DpmResume clear it.
    volatile LONG SystemDown;
    BC250_POWER_NOTIFY Power;               // \Callback\PowerState of this start (power_notify.h)
    volatile LONG Resync;                   // read the hardware's clock back before the next decision
    volatile LONG Stable;                   // SetStablePowerState(TRUE)
    // BD-127: live contexts of this adapter whose BC2C blob carried BC250_UMD_C_COMPUTE. wddm.c raises it in
    // DxgkDdiCreateContext after the blob is accepted and lowers it in DxgkDdiDestroyContext, interlocked and
    // at any IRQL; dxgkrnl destroys the contexts of a dying process, so no process tracking is needed. The
    // governor thread reads it once per tick. Above zero, and with recent work, it selects the compute threshold set.
    volatile LONG ComputeContexts;
    // The interrupt time of the last submission of such a context, 0 before the first one (DpmComputeWork). An open
    // context is not work: a process that only keeps one open must not change the clock policy of a game beside it.
    volatile LONG64 ComputeWorkAt;
    // Fed by gfx.c at submit and at fence arrival, interlocked only (DpmBusyBegin/DpmBusyEnd). Both in
    // KeQueryInterruptTime units. BusySince is 0 while the ring is idle.
    volatile LONG64 BusySince;
    volatile LONG64 BusyAccum;
    // The hardware sampler (dpm.c DpmHwSample): a high-resolution timer every BC250_DPM_HW_SAMPLE_US reads
    // GRBM_STATUS and SDMA0_STATUS_REG and counts; each tick takes the counts (InterlockedExchange).
    PEX_TIMER HwTimer;
    volatile LONG HwSamples, HwGfxActive, HwSdmaActive;
    ULONGLONG Generation;                   // start-health generation of this start
    struct bc250_dpm_decision Decision;
    // The thread's alone while it runs.
    struct bc250_dpm_governor Gov;
    BOOLEAN SsOn;                           // TRUE when DpmGovernorMode == 1 on positively identified BC-250
    struct bc250_dpm_ss Ss;                 // coupled pure-integer Q10 state-space governor (thread's alone)
    struct bc250_dpm_session Session;
    ULONG ErrorsInRow;
    BOOLEAN GaveUp;
    ULONG TuneTaken, TuneRefused;           // the Tune serial last copied into Gov, or refused by it (the thread's, like Gov)
    BC250_DPM_SNAP Snap;                    // under SnapLock
    // Runtime tuning (0.7.185, BC250_ESCAPE_RUN_DPM_TUNE). Written by the escape under Lock and SnapLock, read by the
    // thread under SnapLock at the start of a governing tick, reset to the defaults by DpmStart. Never persisted.
    struct bc250_dpm_tune Tune;             // under SnapLock
    ULONG TuneSerial;                       // under SnapLock: one more for every change
    // The operator's V/F curve and its trial (0.7.210, docs/design/tuner.md, ADR 0020). Under SnapLock, always:
    // the escape writes a candidate there, the governor thread runs the window and takes the forced re-apply at
    // the start of every tick, and every reader of the voltage column (DpmApply, DpmResyncLevel, the 1000 ms
    // readback, DpmPublish) goes through DpmLevelMv/DpmLevelVid, which take the lock. Nothing here is persisted
    // until a KEEP: a killed tool, a hung tool and a bugcheck all end at the stored curve.
    struct bc250_dpm_curve_state Curve;     // under SnapLock
    ULONG CurveTrialMs;                     // DpmCurveTrialMs of this start, the window a SET gets by default
    BC250_START_MARK CurveMark;             // of this start's stored curve
    BOOLEAN WideUv;                         // DpmWideUv 1: opt-in wide GPU undervolt (700..1000 mV) active this start
    volatile LONG PowerCapActiveW;          // configured software power ceiling in W (interlocked for BoardProviderCaps)
    // The joint power arm (0.7.216.7, C62): enabled in governing starts unless DpmJointGovernor is 0, and the policy's
    // state, the thread's alone like Gov. The cap it decides goes to the CPU surface through Device->Cpu.JointWantMHz.
    BOOLEAN JointOn;
    struct bc250_joint Joint;
    // BD-281: the word of this start's start line for both rules, "on" or why they are off. A string literal, written
    // under Lock by DpmStart before the governor thread exists, read by DpmLogSummary.
    const char* BurstState;
    // BD-336: the same for the sustained raise (BD-329), "on" or why it is off; DpmLogSummary prints it in every
    // summary, because the start line goes out of the ring within seconds of the boot.
    const char* SustainState;
} BC250_DPM_STATE;

// The submit path (gfx.c SubmitIbsLocked, after the IB is committed): the ring went, or stays, busy.
// Any IRQL; a CAS so that the earliest outstanding submission's time is kept.
FORCEINLINE void DpmBusyBegin(_Inout_ BC250_DPM_STATE* S)
{
    (void)InterlockedCompareExchange64(&S->BusySince, (LONG64)KeQueryInterruptTime(), 0);
}
// A submission of a compute context (wddm.c, before the job goes to a ring). Any IRQL.
FORCEINLINE void DpmComputeWork(_Inout_ BC250_DPM_STATE* S)
{
    InterlockedExchange64(&S->ComputeWorkAt, (LONG64)KeQueryInterruptTime());
}
// Fence arrival (gfx.c GfxFenceArrivedAccess, after its CAS cleared the last outstanding sequence).
// A race with a new submit costs at most one tick of accuracy: the governor's sampler heals both ways.
FORCEINLINE void DpmBusyEnd(_Inout_ BC250_DPM_STATE* S)
{
    LONG64 since = InterlockedExchange64(&S->BusySince, 0);
    LONG64 now = (LONG64)KeQueryInterruptTime();
    if (since != 0 && now > since) InterlockedAdd64(&S->BusyAccum, now - since);
}
