/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host test of the admission rules of the GFX escape (BC250_ESCAPE_RUN_GFX). run_gfx_execute_rules.ps1 takes
 * GFX_EXECUTE_RULES, GfxExecuteAdmitCall and GfxExecuteAdmitWork out of gfx.c as a copy (gfx-execute-rules.inc),
 * together with the operation numbers, the CP step numbers and the stage table they read, so a negative control
 * changes the copy and never the tree.
 *
 * The rules are a decision over values: they read a view of the device state and answer one NTSTATUS. Nothing
 * else of the escape path can be enumerated this way, which is why the view exists.
 *
 * The test has two parts:
 *   1. The whole input space, point by point, against an independent re-derivation of the escape's contract. The
 *      re-derivation is written as an ordered list of "what must hold", not as the rules themselves.
 *   2. The refusals the contract names, pinned one at a time, so the re-derivation itself cannot drift.
 */
#define WIN32_NO_STATUS
#include <windows.h>
#undef WIN32_NO_STATUS
#include <ntstatus.h>
#include <stdio.h>

struct amdgpu_device;           /* the stage table's function type names it and nothing here calls one */

#include "gfx-execute-rules.inc"

static unsigned checks, failures, printed;

#define CHECK(x) do { checks++; if (!(x)) { failures++; \
    if (printed++ < 20u) printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

static const ULONG OP_PLAN = BC250_GFX_OP_PLAN;
static const ULONG OP_RUN = BC250_GFX_OP_RUN;
static const ULONG OP_FINI = BC250_GFX_OP_FINI;
static const ULONG OP_STATE = BC250_GFX_OP_STATE;

/* ---- the contract, re-derived ------------------------------------------------------------------ */

/* Which call the device admits. Written as the list of conditions that must hold, in the order the escape's
 * contract states them: a malformed request is STATUS_INVALID_PARAMETER, a missing object is
 * STATUS_DEVICE_NOT_READY, and a device that is not where the operation needs it is STATUS_INVALID_DEVICE_STATE.
 */
static NTSTATUS ExpectedCall(const GFX_EXECUTE_RULES* R)
{
    const ULONG lastStage = (ULONG)BC250_GFX_STAGE_COUNT;
    const ULONG cp = (ULONG)BC250_GFX_STAGE_CP;
    const ULONG lastStep = (ULONG)BC250_CP_COMPUTE_TEST;
    struct { int Holds; NTSTATUS Refusal; } rule[6];
    unsigned i;

    rule[0].Holds = R->Op <= OP_STATE;
    rule[0].Refusal = STATUS_INVALID_PARAMETER;
    rule[1].Holds = R->GfxPresent && R->GpuMemPresent;
    rule[1].Refusal = STATUS_DEVICE_NOT_READY;
    rule[2].Holds = !R->PowerSuspended || R->Op == OP_STATE;
    rule[2].Refusal = STATUS_INVALID_DEVICE_STATE;
    rule[3].Holds = (R->Op != OP_PLAN && R->Op != OP_RUN) ||
                    (R->LastStage >= 1u && R->LastStage <= lastStage);
    rule[3].Refusal = STATUS_INVALID_PARAMETER;
    /* A startup that stopped between two CP steps owns stage 6 until the last step is done. */
    rule[4].Holds = R->CpStep != 0u || R->Op != OP_RUN || R->CpStepDone == 0u || R->CpStepDone >= lastStep;
    rule[4].Refusal = STATUS_INVALID_DEVICE_STATE;
    /* A CP step is one step of stage 6, in order, for a RUN of the unpublished startup, outside the bootstrap. */
    rule[5].Holds = R->CpStep == 0u ||
                    (!R->TlbBootstrap && R->Op == OP_RUN && R->LastStage == cp && R->CpStep <= lastStep &&
                     R->CpStep == R->CpStepDone + 1u &&
                     R->StagesDone == (R->CpStep == (ULONG)BC250_CP_KIQ_INIT ? cp - 1u : cp));
    rule[5].Refusal = STATUS_INVALID_DEVICE_STATE;
    for (i = 0; i < 6u; i++) if (!rule[i].Holds) return rule[i].Refusal;
    return STATUS_SUCCESS;
}

/* What each operation needs of the device, once the call itself is admitted. */
static NTSTATUS ExpectedWork(const GFX_EXECUTE_RULES* R)
{
    int holds;

    if (R->Op == OP_PLAN) holds = R->StagesDone == 0u && !R->SetUp;
    else if (R->Op == OP_RUN)
        holds = R->GartEnabled && R->PspLoaded && !R->Failed &&
                (R->CpStep != 0u || R->LastStage > R->StagesDone) &&
                (R->LastStage < (ULONG)BC250_GFX_STAGE_INTERRUPTS || R->IhActive);
    else if (R->Op == OP_FINI) holds = R->StagesDone != 0u || R->SetUp;
    else holds = 1;
    return holds ? STATUS_SUCCESS : STATUS_INVALID_DEVICE_STATE;
}

/* ---- the whole input space ----------------------------------------------------------------------- */

static unsigned long long g_points;

static void Sweep(void)
{
    GFX_EXECUTE_RULES r;
    BOOLEAN* const flag[] = { &r.GfxPresent, &r.GpuMemPresent, &r.PowerSuspended, &r.TlbBootstrap, &r.SetUp, &r.Failed,
                              &r.GartEnabled, &r.PspLoaded, &r.IhActive };
    const unsigned flags = sizeof(flag) / sizeof(flag[0]);
    ULONG op, last, step, done, stepDone;
    unsigned bits, i;

    for (op = 0; op <= OP_STATE + 2u; op++)
    for (last = 0; last <= (ULONG)BC250_GFX_STAGE_COUNT + 2u; last++)
    for (step = 0; step <= (ULONG)BC250_CP_COMPUTE_TEST + 2u; step++)
    for (done = 0; done <= (ULONG)BC250_GFX_STAGE_COUNT + 1u; done++)
    for (stepDone = 0; stepDone <= (ULONG)BC250_CP_COMPUTE_TEST + 1u; stepDone++)
    for (bits = 0; bits < 1u << flags; bits++) {
        r.Op = op;
        r.LastStage = last;
        r.CpStep = step;
        r.StagesDone = done;
        r.CpStepDone = stepDone;
        for (i = 0; i < flags; i++) *flag[i] = (BOOLEAN)((bits >> i) & 1u);
        g_points++;
        if (GfxExecuteAdmitCall(&r) != ExpectedCall(&r)) {
            checks++;
            failures++;
            if (printed++ < 20u)
                printf("FAIL call rules: op %lu last %lu step %lu done %lu stepdone %lu bits 0x%03X -> 0x%08lX, "
                       "0x%08lX expected\n", op, last, step, done, stepDone, bits,
                       (unsigned long)GfxExecuteAdmitCall(&r), (unsigned long)ExpectedCall(&r));
        }
        if (GfxExecuteAdmitWork(&r) != ExpectedWork(&r)) {
            checks++;
            failures++;
            if (printed++ < 20u)
                printf("FAIL work rules: op %lu last %lu step %lu done %lu stepdone %lu bits 0x%03X -> 0x%08lX, "
                       "0x%08lX expected\n", op, last, step, done, stepDone, bits,
                       (unsigned long)GfxExecuteAdmitWork(&r), (unsigned long)ExpectedWork(&r));
        }
    }
    checks += 2u;       /* the two sweeps themselves, so a clean run counts */
    CHECK(g_points == 6ull * 11 * 11 * 10 * 10 * 512);
}

/* ---- the refusals the contract names ---------------------------------------------------------------- */

static GFX_EXECUTE_RULES Admitted(ULONG Op, ULONG LastStage)
{
    GFX_EXECUTE_RULES r;

    memset(&r, 0, sizeof(r));
    r.Op = Op;
    r.LastStage = LastStage;
    r.GfxPresent = TRUE;
    r.GpuMemPresent = TRUE;
    r.GartEnabled = TRUE;
    r.PspLoaded = TRUE;
    r.IhActive = TRUE;
    return r;
}

static void Pinned(void)
{
    GFX_EXECUTE_RULES r;

    /* A request the device admits. */
    r = Admitted(OP_RUN, BC250_GFX_STAGE_INTERRUPTS);
    CHECK(GfxExecuteAdmitCall(&r) == STATUS_SUCCESS);
    CHECK(GfxExecuteAdmitWork(&r) == STATUS_SUCCESS);

    /* An operation number the escape does not have. */
    r = Admitted(OP_STATE + 1u, 0);
    CHECK(GfxExecuteAdmitCall(&r) == STATUS_INVALID_PARAMETER);

    /* No engine object and no GPU memory: the device is not ready, whatever the operation. */
    r = Admitted(OP_STATE, 0);
    r.GfxPresent = FALSE;
    CHECK(GfxExecuteAdmitCall(&r) == STATUS_DEVICE_NOT_READY);
    r = Admitted(OP_STATE, 0);
    r.GpuMemPresent = FALSE;
    CHECK(GfxExecuteAdmitCall(&r) == STATUS_DEVICE_NOT_READY);

    /* A suspended device answers the state and refuses everything else. */
    r = Admitted(OP_STATE, 0);
    r.PowerSuspended = TRUE;
    CHECK(GfxExecuteAdmitCall(&r) == STATUS_SUCCESS);
    r = Admitted(OP_RUN, BC250_GFX_STAGE_INTERRUPTS);
    r.PowerSuspended = TRUE;
    CHECK(GfxExecuteAdmitCall(&r) == STATUS_INVALID_DEVICE_STATE);
    r = Admitted(OP_FINI, 0);
    r.PowerSuspended = TRUE;
    CHECK(GfxExecuteAdmitCall(&r) == STATUS_INVALID_DEVICE_STATE);

    /* A plan and a run name a stage; a fini and the state do not. */
    r = Admitted(OP_PLAN, 0);
    CHECK(GfxExecuteAdmitCall(&r) == STATUS_INVALID_PARAMETER);
    r = Admitted(OP_RUN, (ULONG)BC250_GFX_STAGE_COUNT + 1u);
    CHECK(GfxExecuteAdmitCall(&r) == STATUS_INVALID_PARAMETER);
    r = Admitted(OP_RUN, (ULONG)BC250_GFX_STAGE_COUNT);
    CHECK(GfxExecuteAdmitCall(&r) == STATUS_SUCCESS);
    r = Admitted(OP_FINI, 0);
    CHECK(GfxExecuteAdmitCall(&r) == STATUS_SUCCESS);

    /* A whole run while a CP step is still pending, and once the last step is done. */
    r = Admitted(OP_RUN, BC250_GFX_STAGE_INTERRUPTS);
    r.CpStepDone = BC250_CP_KIQ_INIT;
    CHECK(GfxExecuteAdmitCall(&r) == STATUS_INVALID_DEVICE_STATE);
    r.CpStepDone = BC250_CP_COMPUTE_TEST;
    CHECK(GfxExecuteAdmitCall(&r) == STATUS_SUCCESS);

    /* The CP step rule: the first step needs stage 5, every later one needs stage 6. */
    r = Admitted(OP_RUN, BC250_GFX_STAGE_CP);
    r.CpStep = BC250_CP_KIQ_INIT;
    r.StagesDone = (ULONG)BC250_GFX_STAGE_CP - 1u;
    CHECK(GfxExecuteAdmitCall(&r) == STATUS_SUCCESS);
    r.StagesDone = BC250_GFX_STAGE_CP;
    CHECK(GfxExecuteAdmitCall(&r) == STATUS_INVALID_DEVICE_STATE);
    r.CpStep = BC250_CP_KIQ_INIT + 1u;
    r.CpStepDone = BC250_CP_KIQ_INIT;
    CHECK(GfxExecuteAdmitCall(&r) == STATUS_SUCCESS);
    r.CpStep = BC250_CP_KIQ_INIT + 2u;              /* one step skipped */
    CHECK(GfxExecuteAdmitCall(&r) == STATUS_INVALID_DEVICE_STATE);
    r.CpStep = BC250_CP_KIQ_INIT + 1u;
    r.TlbBootstrap = TRUE;                          /* never inside the TLB bootstrap */
    CHECK(GfxExecuteAdmitCall(&r) == STATUS_INVALID_DEVICE_STATE);
    r.TlbBootstrap = FALSE;
    r.LastStage = BC250_GFX_STAGE_INTERRUPTS;       /* a CP step is always a run to stage 6 */
    CHECK(GfxExecuteAdmitCall(&r) == STATUS_INVALID_DEVICE_STATE);
    r = Admitted(OP_RUN, BC250_GFX_STAGE_CP);
    r.CpStep = (ULONG)BC250_CP_COMPUTE_TEST + 1u;   /* past the last step */
    r.CpStepDone = BC250_CP_COMPUTE_TEST;
    r.StagesDone = BC250_GFX_STAGE_CP;
    CHECK(GfxExecuteAdmitCall(&r) == STATUS_INVALID_DEVICE_STATE);

    /* A plan is about hardware this driver instance has not touched. */
    r = Admitted(OP_PLAN, BC250_GFX_STAGE_INTERRUPTS);
    CHECK(GfxExecuteAdmitWork(&r) == STATUS_SUCCESS);
    r.StagesDone = 1;
    CHECK(GfxExecuteAdmitWork(&r) == STATUS_INVALID_DEVICE_STATE);
    r = Admitted(OP_PLAN, BC250_GFX_STAGE_INTERRUPTS);
    r.SetUp = TRUE;
    CHECK(GfxExecuteAdmitWork(&r) == STATUS_INVALID_DEVICE_STATE);

    /* A run needs the GART, the PSP firmware, no earlier failure, a stage it has not done, and, for the
     * interrupt sources, an enabled IH ring. */
    r = Admitted(OP_RUN, BC250_GFX_STAGE_INTERRUPTS);
    r.GartEnabled = FALSE;
    CHECK(GfxExecuteAdmitWork(&r) == STATUS_INVALID_DEVICE_STATE);
    r = Admitted(OP_RUN, BC250_GFX_STAGE_INTERRUPTS);
    r.PspLoaded = FALSE;
    CHECK(GfxExecuteAdmitWork(&r) == STATUS_INVALID_DEVICE_STATE);
    r = Admitted(OP_RUN, BC250_GFX_STAGE_INTERRUPTS);
    r.Failed = TRUE;
    CHECK(GfxExecuteAdmitWork(&r) == STATUS_INVALID_DEVICE_STATE);
    r = Admitted(OP_RUN, BC250_GFX_STAGE_INTERRUPTS);
    r.StagesDone = BC250_GFX_STAGE_INTERRUPTS;
    CHECK(GfxExecuteAdmitWork(&r) == STATUS_INVALID_DEVICE_STATE);
    r.StagesDone = (ULONG)BC250_GFX_STAGE_INTERRUPTS - 1u;
    CHECK(GfxExecuteAdmitWork(&r) == STATUS_SUCCESS);
    r = Admitted(OP_RUN, BC250_GFX_STAGE_INTERRUPTS);
    r.IhActive = FALSE;
    CHECK(GfxExecuteAdmitWork(&r) == STATUS_INVALID_DEVICE_STATE);
    r.LastStage = (ULONG)BC250_GFX_STAGE_INTERRUPTS - 1u;
    CHECK(GfxExecuteAdmitWork(&r) == STATUS_SUCCESS);
    /* A CP step repeats stage 6, so the "already done" rule does not apply to it. */
    r = Admitted(OP_RUN, BC250_GFX_STAGE_CP);
    r.CpStep = BC250_CP_KIQ_INIT + 1u;
    r.StagesDone = BC250_GFX_STAGE_CP;
    CHECK(GfxExecuteAdmitWork(&r) == STATUS_SUCCESS);

    /* A fini needs a stage on the hardware or memory of ours, and the state needs nothing. */
    r = Admitted(OP_FINI, 0);
    CHECK(GfxExecuteAdmitWork(&r) == STATUS_INVALID_DEVICE_STATE);
    r.StagesDone = 1;
    CHECK(GfxExecuteAdmitWork(&r) == STATUS_SUCCESS);
    r = Admitted(OP_FINI, 0);
    r.SetUp = TRUE;
    CHECK(GfxExecuteAdmitWork(&r) == STATUS_SUCCESS);
    r = Admitted(OP_STATE, 0);
    CHECK(GfxExecuteAdmitWork(&r) == STATUS_SUCCESS);
}

int main(void)
{
    Pinned();
    Sweep();
    printf("gfx_execute_rules_test: %llu points, %u checks, %u failures\n", g_points, checks, failures);
    return failures != 0;
}
