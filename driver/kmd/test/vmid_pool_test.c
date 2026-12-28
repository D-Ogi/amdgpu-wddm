/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host test of driver/kmd/vmid_pool.h, the VMID pool of the graphics submit path.
 *
 * The property everything else rests on: while a job is in flight, the VMID it runs at holds the root it was
 * submitted with. A VMID whose root changed under a live job walks another process's page tables, which on this
 * part is a 0x116 and no GPU reset. The model below runs the chooser and the bookkeeping exactly as gfx.c's
 * SubmitIbsLocked does (sweep, admit, claim, submitted) against an in-order fence, and checks that property after
 * every step: exhaustively over every interleaving of submits and retirements up to a depth, and over seeded
 * random runs with the sequence counter crossing its wrap. Then the parts one at a time: the pool, reuse,
 * least recently used among retired VMIDs, BUSY when none is free, the FLUSH_TLB fan-out, the history, and the
 * EnableVmidPool 0 decision against 0.7.213.1's predicate, case by case. Last, the table and every answer against a
 * second model that keeps no state, only the log of all events. Of the order numbers it compares who was used before
 * whom, not their values, and the counter that hands them out is not compared.
 *
 * The model has two rings, as the driver with WDDM node 2 has: the gfx ring and the compute ring each retire in
 * order against a fence slot of their own, and both draw sequences from one counter. The property is checked for
 * the jobs of both rings, and the interleavings include out-of-order retirement ACROSS the rings. */
#include <stdio.h>
#include <string.h>
#include "vmid_pool.h"

static unsigned checks, bad;
#define CHECK(x) do { ++checks; if (!(x)) { ++bad; printf("FAIL line %u: %s\n", __LINE__, #x); } } while (0)

/* ---- the model --------------------------------------------------------------------------------------------- */

#define MODEL_PENDING_MAX 32u               /* BC250_GFX_PENDING_MAX: WddmSubmitHardware's queue bound */
#define MODEL_DEPTH_MAX 64u

typedef struct {
    unsigned long Seq;
    unsigned Vmid;
    unsigned long long Root;
} MODEL_JOB;

typedef struct {
    BC250_VMID_TABLE Table;
    BC250_VMID_HISTORY_RING History;
    unsigned Members;
    unsigned long NextSeq;                  /* the last sequence handed out; the next is +1, skipping 0 */
    unsigned long Completed;                /* the fence slot: the newest retired sequence, 0 before any */
    MODEL_JOB Pending[MODEL_DEPTH_MAX];
    unsigned PendingCount;
    unsigned long CompletedCompute;         /* the compute ring's fence slot */
    MODEL_JOB PendingCompute[MODEL_DEPTH_MAX];
    unsigned PendingComputeCount;
    unsigned LastVmid;
    unsigned long Claims, Reuses, Busy;
} MODEL;

static void ModelInit(MODEL* m, unsigned members, unsigned long firstSeq)
{
    memset(m, 0, sizeof(*m));
    m->Members = members;
    m->NextSeq = firstSeq - 1u;
    m->Completed = 0;
}

/* The safety property: every job in flight on either ring still has its root at its VMID. */
static int ModelSafe(const MODEL* m)
{
    unsigned i;
    for (i = 0; i < m->PendingCount; i++)
        if (m->Table.Root[m->Pending[i].Vmid] != m->Pending[i].Root) return 0;
    for (i = 0; i < m->PendingComputeCount; i++)
        if (m->Table.Root[m->PendingCompute[i].Vmid] != m->PendingCompute[i].Root) return 0;
    return 1;
}

/* Is a job of either ring in flight at Vmid with a root other than Root? */
static int ModelLiveOther(const MODEL* m, unsigned vmid, unsigned long long root)
{
    unsigned i;
    for (i = 0; i < m->PendingCount; i++)
        if (m->Pending[i].Vmid == vmid && m->Pending[i].Root != root) return 1;
    for (i = 0; i < m->PendingComputeCount; i++)
        if (m->PendingCompute[i].Vmid == vmid && m->PendingCompute[i].Root != root) return 1;
    return 0;
}

static int ModelLive(const MODEL* m, unsigned vmid)
{
    unsigned i;
    for (i = 0; i < m->PendingCount; i++) if (m->Pending[i].Vmid == vmid) return 1;
    for (i = 0; i < m->PendingComputeCount; i++) if (m->PendingCompute[i].Vmid == vmid) return 1;
    return 0;
}

/* One submission at AUTO with the pool open, as SubmitIbsLocked (compute 0) or SubmitComputeIbsLocked (compute 1) runs
 * it. Both pass the InFlight and LastVmid of the gfx ring. Returns the verdict. */
static int ModelSubmitRing(MODEL* m, int compute, unsigned long long root, unsigned* vmidOut)
{
    BC250_VMID_DECISION d;
    unsigned count = compute ? m->PendingComputeCount : m->PendingCount;
    MODEL_JOB* queue = compute ? m->PendingCompute : m->Pending;

    if (count >= MODEL_PENDING_MAX) return -1;              /* refused above gfx.c; not a VMID question */
    Bc250VmidSweep(&m->Table, m->Completed, m->CompletedCompute);
    d = Bc250VmidAdmit(&m->Table, m->Members, 1, BC250_VMID_AUTO, root, m->PendingCount != 0, m->LastVmid,
                       m->Completed, m->CompletedCompute);
    CHECK(d.Verdict != BC250_VMID_REFUSE_RULE);            /* the chooser never proposes a live VMID */
    CHECK(d.Verdict != BC250_VMID_REFUSE_PARAM);
    if (d.Verdict == BC250_VMID_REFUSE_BUSY) {
        /* BUSY only when it has to be: no member holds the root, and every member has a job in flight. */
        unsigned v;
        m->Busy++;
        CHECK(m->PendingCount + m->PendingComputeCount != 0);
        for (v = 0; v < BC250_VMID_COUNT; v++) {
            if (!(m->Members & BC250_VMID_CANDIDATES & (1u << v))) continue;
            CHECK(m->Table.Root[v] != root);
            CHECK(ModelLive(m, v));
        }
        return d.Verdict;
    }
    CHECK(d.Vmid < BC250_VMID_COUNT && (m->Members & BC250_VMID_CANDIDATES & (1u << d.Vmid)));
    CHECK(d.Vmid != BC250_VMID_GART && d.Vmid != BC250_VMID_SDMA_PAGING);
    if (d.Claim) {
        /* Independent of the table's own live sequences: the model's queues say no job of another root is live at
         * this VMID on either ring. */
        CHECK(!ModelLiveOther(m, d.Vmid, root));
        Bc250VmidClaim(&m->Table, &m->History, d.Vmid, root);
        m->Claims++;
    } else {
        CHECK(m->Table.Root[d.Vmid] == root);
        m->Reuses++;
    }
    if (++m->NextSeq == 0) m->NextSeq = 1;                  /* SubmitIbsLocked: 0 means nothing in flight */
    if (compute) Bc250VmidSubmittedCompute(&m->Table, d.Vmid, m->NextSeq, (unsigned long)(root & 0xFFFFu));
    else Bc250VmidSubmitted(&m->Table, d.Vmid, m->NextSeq, (unsigned long)(root & 0xFFFFu));
    queue[count].Seq = m->NextSeq;
    queue[count].Vmid = d.Vmid;
    queue[count].Root = root;
    if (compute) m->PendingComputeCount++;
    else { m->PendingCount++; m->LastVmid = d.Vmid; }
    if (vmidOut) *vmidOut = d.Vmid;
    return d.Verdict;
}

static int ModelSubmit(MODEL* m, unsigned long long root, unsigned* vmidOut)
{
    return ModelSubmitRing(m, 0, root, vmidOut);
}

static int ModelSubmitCompute(MODEL* m, unsigned long long root, unsigned* vmidOut)
{
    return ModelSubmitRing(m, 1, root, vmidOut);
}

/* The oldest job's fence arrives: in order, as the gfx ring retires them. */
static int ModelRetire(MODEL* m)
{
    if (m->PendingCount == 0) return 0;
    m->Completed = m->Pending[0].Seq;
    memmove(&m->Pending[0], &m->Pending[1], (m->PendingCount - 1u) * sizeof(m->Pending[0]));
    m->PendingCount--;
    return 1;
}

/* The same for the compute ring, against its own slot. */
static int ModelRetireCompute(MODEL* m)
{
    if (m->PendingComputeCount == 0) return 0;
    m->CompletedCompute = m->PendingCompute[0].Seq;
    memmove(&m->PendingCompute[0], &m->PendingCompute[1],
            (m->PendingComputeCount - 1u) * sizeof(m->PendingCompute[0]));
    m->PendingComputeCount--;
    return 1;
}

/* ---- exhaustive interleavings -------------------------------------------------------------------------------- */

static unsigned long g_leaves;
static const unsigned long long g_roots[] = { 0x1000ull, 0x2000ull, 0x3000ull, 0x4000ull };

static void Explore(const MODEL* m, unsigned depth, unsigned roots)
{
    unsigned op;
    if (depth == 0) { g_leaves++; return; }
    for (op = 0; op <= roots; op++) {
        MODEL next = *m;
        if (op == roots) { if (!ModelRetire(&next)) continue; }
        else if (ModelSubmit(&next, g_roots[op], NULL) < 0) continue;
        CHECK(ModelSafe(&next));
        if (bad > 20) return;
        Explore(&next, depth - 1u, roots);
    }
}

static void TestExhaustive(void)
{
    static const struct { unsigned Members, Roots, Depth; } cases[] = {
        { (1u << 1), 3, 9 },                        /* a pool of one: the old single-VMID shape */
        { (1u << 1) | (1u << 3), 3, 10 },
        { (1u << 1) | (1u << 3) | (1u << 4), 4, 9 },
        { (1u << 1) | (1u << 15), 2, 12 },
    };
    unsigned i;
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        MODEL m;
        unsigned long before = checks;
        ModelInit(&m, cases[i].Members, 1);
        g_leaves = 0;
        Explore(&m, cases[i].Depth, cases[i].Roots);
        printf("exhaustive: pool 0x%04X, %u roots, depth %u: %lu interleavings, %lu checks\n", cases[i].Members,
               cases[i].Roots, cases[i].Depth, g_leaves, checks - before);
        CHECK(g_leaves > 1000);
    }
}

/* Two rings: every root may be submitted to either ring, and either ring may retire, so the gfx ring can retire a
 * VMID's job while the compute ring still owes one at the same VMID, and the other way round. */
static void ExploreTwo(const MODEL* m, unsigned depth, unsigned roots)
{
    unsigned op;
    if (depth == 0) { g_leaves++; return; }
    for (op = 0; op < 2u * roots + 2u; op++) {
        MODEL next = *m;
        if (op == 2u * roots) { if (!ModelRetire(&next)) continue; }
        else if (op == 2u * roots + 1u) { if (!ModelRetireCompute(&next)) continue; }
        else if (ModelSubmitRing(&next, (int)(op & 1u), g_roots[op >> 1], NULL) < 0) continue;
        CHECK(ModelSafe(&next));
        if (bad > 20) return;
        ExploreTwo(&next, depth - 1u, roots);
    }
}

static void TestExhaustiveTwoRings(void)
{
    static const struct { unsigned Members, Roots, Depth; } cases[] = {
        { (1u << 1), 2, 8 },                        /* one VMID shared by both rings */
        { (1u << 1) | (1u << 3), 2, 8 },
        { (1u << 1) | (1u << 3), 3, 7 },
        { (1u << 1) | (1u << 3) | (1u << 4), 3, 6 },
    };
    unsigned i;
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        MODEL m;
        unsigned long before = checks;
        ModelInit(&m, cases[i].Members, 1);
        g_leaves = 0;
        ExploreTwo(&m, cases[i].Depth, cases[i].Roots);
        printf("exhaustive two rings: pool 0x%04X, %u roots, depth %u: %lu interleavings, %lu checks\n",
               cases[i].Members, cases[i].Roots, cases[i].Depth, g_leaves, checks - before);
        CHECK(g_leaves > 1000);
    }
}

/* The case the second live sequence exists for, step by step: the gfx ring has retired the job of VMID 1, the
 * compute ring has not. A new root must not get VMID 1. */
static void TestComputeOwes(void)
{
    MODEL m;
    unsigned v = 99, w = 99;

    ModelInit(&m, (1u << 1), 1);
    CHECK(ModelSubmit(&m, 0xA000, &v) == BC250_VMID_ADMIT && v == 1);
    CHECK(ModelSubmitCompute(&m, 0xA000, &w) == BC250_VMID_ADMIT && w == 1);    /* the same root keeps its VMID */
    CHECK(ModelRetire(&m));                         /* the gfx job retires; the compute job is still live */
    CHECK(ModelSubmit(&m, 0xB000, NULL) == BC250_VMID_REFUSE_BUSY);
    CHECK(ModelSubmitCompute(&m, 0xB000, NULL) == BC250_VMID_REFUSE_BUSY);
    CHECK(ModelSubmit(&m, 0xA000, &v) == BC250_VMID_ADMIT && v == 1);          /* the owner itself still runs */
    CHECK(ModelRetire(&m) && ModelRetireCompute(&m));
    CHECK(ModelSubmit(&m, 0xB000, &v) == BC250_VMID_ADMIT && v == 1 && ModelSafe(&m));
    /* The rule check, with the gfx slot past the job and the compute slot not. */
    {
        BC250_VMID_TABLE t;
        memset(&t, 0, sizeof(t));
        t.Root[3] = 0xB000; t.LiveSeq[3] = 40; t.LiveSeqCompute[3] = 41;
        CHECK(!Bc250VmidMayProgram(&t, 3, 0xC000, 50, 40));
        CHECK(!Bc250VmidMayProgram(&t, 3, 0xC000, 39, 50));
        CHECK(Bc250VmidMayProgram(&t, 3, 0xC000, 40, 41));
        Bc250VmidSweep(&t, 50, 40);
        CHECK(t.LiveSeq[3] == 0 && t.LiveSeqCompute[3] == 41);
        Bc250VmidSweep(&t, 50, 41);
        CHECK(t.LiveSeqCompute[3] == 0);
    }
}

/* ---- seeded random runs ------------------------------------------------------------------------------------ */

static unsigned long g_rng;
static unsigned Rand(unsigned n)
{
    g_rng = g_rng * 1103515245ul + 12345ul;
    return (unsigned)((g_rng >> 8) % n);
}

static void TestRandom(void)
{
    static const unsigned pools[] = { BC250_VMID_CANDIDATES, (1u << 1) | (1u << 3), (1u << 1) | (1u << 3) | (1u << 9) | (1u << 10),
                                      (1u << 1) };
    unsigned p, seed;
    unsigned long steps = 0, claims = 0, reuses = 0, busy = 0;

    for (p = 0; p < sizeof(pools) / sizeof(pools[0]); p++)
        for (seed = 1; seed <= 8; seed++) {
            MODEL m;
            unsigned long i;
            /* Start 1000 short of the wrap: the sequence crosses 0xFFFFFFFF -> 1 inside every run. */
            ModelInit(&m, pools[p], 0xFFFFFFFFul - 1000ul);
            g_rng = seed * 2654435761ul + p;
            for (i = 0; i < 40000ul; i++) {
                unsigned roots = 2u + Rand(16), op = Rand(6);
                if (op == 0) (void)ModelRetire(&m);
                else if (op == 1) (void)ModelRetireCompute(&m);
                else (void)ModelSubmitRing(&m, op == 2, 0x10000ull * (1u + Rand(roots)), NULL);
                CHECK(ModelSafe(&m));
                if (bad > 20) return;
            }
            steps += i; claims += m.Claims; reuses += m.Reuses; busy += m.Busy;
            /* Drain: with nothing in flight every root must be admitted at once. */
            while (ModelRetire(&m)) {}
            while (ModelRetireCompute(&m)) {}
            CHECK(ModelSubmit(&m, 0x77770000ull, NULL) == BC250_VMID_ADMIT);
        }
    printf("random: %lu steps, %lu claims, %lu reuses, %lu busy\n", steps, claims, reuses, busy);
    CHECK(claims > 0 && reuses > 0 && busy > 0);
}

/* ---- the parts ----------------------------------------------------------------------------------------------- */

/* A start has the whole pool: fourteen roots run side by side at VMIDs 1 and 3..15, and only the fifteenth waits. */
static void TestWholePool(void)
{
    BC250_VMID_TABLE t;
    BC250_VMID_DECISION d;
    unsigned v, n = 0;

    memset(&t, 0, sizeof(t));
    for (v = 0; v < BC250_VMID_COUNT; v++) {
        if (v == BC250_VMID_GART || v == BC250_VMID_SDMA_PAGING) continue;
        d = Bc250VmidAdmit(&t, BC250_VMID_CANDIDATES, 1, BC250_VMID_AUTO, 0x1000ull * (v + 1), n != 0, n, 0, 0);
        CHECK(d.Verdict == BC250_VMID_ADMIT && d.Vmid == v && d.Claim == 1);
        t.Root[v] = 0x1000ull * (v + 1); t.Order[v] = ++t.Clock; t.LiveSeq[v] = ++n;
    }
    CHECK(n == 14);
    d = Bc250VmidAdmit(&t, BC250_VMID_CANDIDATES, 1, BC250_VMID_AUTO, 0xF0000ull, 1, 15, 0, 0);
    CHECK(d.Verdict == BC250_VMID_REFUSE_BUSY);
}

static void TestChooser(void)
{
    MODEL m;
    unsigned v1 = 99, v2 = 99, v3 = 99, v4 = 99;

    ModelInit(&m, BC250_VMID_CANDIDATES, 1);
    /* The first root lands on VMID 1: a one-process system runs exactly where the old driver ran. */
    CHECK(ModelSubmit(&m, 0xA000, &v1) == BC250_VMID_ADMIT && v1 == 1);
    /* A second root while the first is in flight: its own VMID, no waiting. This is the whole point. */
    CHECK(ModelSubmit(&m, 0xB000, &v2) == BC250_VMID_ADMIT && v2 == 3);
    /* Same root again with its job live: reuse, no claim. */
    CHECK(ModelSubmit(&m, 0xA000, &v3) == BC250_VMID_ADMIT && v3 == 1 && m.Claims == 2 && m.Reuses == 1);
    CHECK(m.PendingCount == 3 && ModelSafe(&m));
    /* Least recently used among retired: retire everything, use A (VMID 1) once more, then a new root C must take
     * an unused VMID (4) first, then D the oldest used one, which is B's VMID 3 - not A's VMID 1, used later. */
    while (ModelRetire(&m)) {}
    CHECK(ModelSubmit(&m, 0xA000, &v3) == BC250_VMID_ADMIT && v3 == 1);
    CHECK(ModelSubmit(&m, 0xC000, &v4) == BC250_VMID_ADMIT && v4 == 4);
    {
        MODEL n = m;
        unsigned v;
        for (v = 5; v < 16; v++) {
            unsigned got = 0;
            while (ModelRetire(&n)) {}          /* the queue holds seven; unused VMIDs still go first */
            CHECK(ModelSubmit(&n, 0x100000ull * v, &got) == 0 && got == v);
        }
        while (ModelRetire(&n)) {}
        CHECK(ModelSubmit(&n, 0xA000, &v) == 0 && v == 1);          /* still resident: reuse */
        CHECK(ModelSubmit(&n, 0xD000, &v) == 0 && v == 3);          /* B's VMID: the least recently used */
        CHECK(n.History.Next == 1 && n.History.Entry[0].Vmid == 3 && n.History.Entry[0].Root == 0xB000);
    }
    /* BUSY when no member is free: a pool of two, both with live jobs, a third root. */
    ModelInit(&m, (1u << 1) | (1u << 3), 1);
    CHECK(ModelSubmit(&m, 0xA000, NULL) == 0 && ModelSubmit(&m, 0xB000, NULL) == 0);
    CHECK(ModelSubmit(&m, 0xC000, NULL) == BC250_VMID_REFUSE_BUSY && m.Busy == 1);
    CHECK(ModelSubmit(&m, 0xB000, &v1) == 0 && v1 == 3);            /* a resident root is never BUSY */
    CHECK(ModelRetire(&m));                                         /* A's job retires: VMID 1 frees */
    CHECK(ModelSubmit(&m, 0xC000, &v1) == 0 && v1 == 1 && ModelSafe(&m));
    /* A root of 0 never matches an unused VMID's empty slot. */
    {
        BC250_VMID_TABLE t;
        int claim = 7;
        memset(&t, 0, sizeof(t));
        CHECK(Bc250VmidChoose(&t, BC250_VMID_CANDIDATES, 0, 0, 0, &claim) == 1 && claim == 1);
        /* Reserved VMIDs are masked off whatever the caller passes. */
        CHECK(Bc250VmidChoose(&t, (1u << 0) | (1u << 2), 0x1000, 0, 0, &claim) == BC250_VMID_NONE && claim == 0);
    }
}

static void TestRule(void)
{
    BC250_VMID_TABLE t;
    BC250_VMID_DECISION d;

    memset(&t, 0, sizeof(t));
    t.Root[3] = 0xB000; t.LiveSeq[3] = 50;
    /* VMID 3 holds B with job 50 live, fence at 49. Giving it another root is the bug. */
    CHECK(!Bc250VmidMayProgram(&t, 3, 0xC000, 49, 0));
    CHECK(Bc250VmidMayProgram(&t, 3, 0xB000, 49, 0));               /* same root: nothing changes */
    CHECK(Bc250VmidMayProgram(&t, 3, 0xC000, 50, 0));               /* retired */
    CHECK(Bc250VmidMayProgram(&t, 3, 0xC000, 0x80000040ul, 0) == 0);    /* more than half a wrap ahead: behind */
    CHECK(!Bc250VmidMayProgram(&t, 16, 0xB000, 50, 0));
    /* An explicit request (the IB_AT escape) for that VMID with another root, with nothing in flight according to
     * the caller: the predicate admits it, the rule does not. */
    d = Bc250VmidAdmit(&t, BC250_VMID_CANDIDATES, 1, 3, 0xC000, 0, 3, 49, 0);
    CHECK(d.Verdict == BC250_VMID_REFUSE_RULE && d.Vmid == 3 && d.Claim == 1 && !d.Pool);
    /* The sweep clears what the fence passed and nothing else, across the wrap as well. */
    t.LiveSeq[4] = 0xFFFFFFF0ul; t.LiveSeq[5] = 5;
    Bc250VmidSweep(&t, 2, 0);
    CHECK(t.LiveSeq[4] == 0 && t.LiveSeq[5] == 5 && t.LiveSeq[3] == 50);
    Bc250VmidSweep(&t, 0, 0);                                       /* no fence yet: nothing has retired */
    CHECK(t.LiveSeq[5] == 5);
    /* With the pool, a VMID 0 diagnostic in flight still holds every job off. */
    memset(&t, 0, sizeof(t));
    d = Bc250VmidAdmit(&t, BC250_VMID_CANDIDATES, 1, BC250_VMID_AUTO, 0xA000, 1, 0, 0, 0);
    CHECK(d.Verdict == BC250_VMID_REFUSE_BUSY);
    d = Bc250VmidAdmit(&t, BC250_VMID_CANDIDATES, 1, 17, 0xA000, 0, 1, 0, 0);
    CHECK(d.Verdict == BC250_VMID_REFUSE_PARAM);
}

/* EnableVmidPool 0: every decision is 0.7.213.1's, and AUTO is VMID 1. */
static void TestGateClosedIdentity(void)
{
    static const unsigned requested[] = { 0, 1, 3, 15, BC250_VMID_AUTO };
    static const unsigned last[] = { 0, 1, 3 };
    static const unsigned long long roots[] = { 0xA000, 0xB000 };
    unsigned r, f, l, k, h, cases = 0;

    for (r = 0; r < 5; r++) for (f = 0; f < 2; f++) for (l = 0; l < 3; l++) for (k = 0; k < 2; k++)
    for (h = 0; h < 2; h++) {
        BC250_VMID_TABLE t;
        BC250_VMID_DECISION d;
        unsigned vmid = requested[r] == BC250_VMID_AUTO ? 1u : requested[r];
        int oldBusy;
        memset(&t, 0, sizeof(t));
        if (h) { t.Root[1] = roots[0]; t.Root[3] = roots[0]; t.Root[15] = roots[0]; }
        /* A consistent state: when nothing is in flight, nothing is live. In flight, the newest job is live at
         * LastVmid. */
        if (f && last[l] != 0) t.LiveSeq[last[l]] = 9;
        d = Bc250VmidAdmit(&t, BC250_VMID_CANDIDATES, 0, requested[r], roots[k], f, last[l], f ? 8 : 9, 0);
        oldBusy = f && (vmid != 1 || last[l] != 1 || t.Root[vmid] != roots[k]);
        CHECK(!d.Pool && d.Vmid == vmid);
        CHECK(d.Verdict == (oldBusy ? BC250_VMID_REFUSE_BUSY : BC250_VMID_ADMIT));
        if (!oldBusy) CHECK(d.Claim == (vmid != 0 && t.Root[vmid] != roots[k]));
        cases++;
    }
    CHECK(cases == 120);
    /* And the same requests with the gate open: an explicit VMID still takes the old predicate. */
    for (r = 0; r < 4; r++) for (f = 0; f < 2; f++) for (l = 0; l < 3; l++) {
        BC250_VMID_TABLE t;
        BC250_VMID_DECISION d;
        int oldBusy = f && (requested[r] != 1 || last[l] != 1 || 0 != 0xA000);
        memset(&t, 0, sizeof(t));
        d = Bc250VmidAdmit(&t, BC250_VMID_CANDIDATES, 1, requested[r], 0xA000, f, last[l], 9, 0);
        CHECK(!d.Pool && d.Vmid == requested[r] && d.Verdict == (oldBusy ? BC250_VMID_REFUSE_BUSY : BC250_VMID_ADMIT));
    }
}

static void TestFlushMask(void)
{
    BC250_VMID_TABLE t;
    unsigned mask;

    memset(&t, 0, sizeof(t));
    /* Nothing programmed and no pool yet (no submit has run): VMID 1, the single-VMID record. */
    CHECK(Bc250VmidFlushMask(&t, 0, 0xA000) == (1u << 1));
    /* A root on two VMIDs (an IB_AT diagnostic put it on 7 as well): both holders are flushed. */
    t.Root[3] = 0xA000; t.Root[7] = 0xA000; t.Root[4] = 0xB000;
    CHECK(Bc250VmidHolders(&t, 0xA000) == ((1u << 3) | (1u << 7)));
    CHECK(Bc250VmidHolders(&t, 0) == 0);
    mask = Bc250VmidFlushMask(&t, (1u << 1) | (1u << 3) | (1u << 4), 0xA000);
    CHECK((mask & ((1u << 3) | (1u << 7))) == ((1u << 3) | (1u << 7)));
    /* The superset: every member, and every candidate that holds any root, whatever the requested root. */
    CHECK(mask == ((1u << 1) | (1u << 3) | (1u << 4) | (1u << 7)));
    CHECK(Bc250VmidFlushMask(&t, (1u << 1) | (1u << 3) | (1u << 4), 0) == mask);
    /* Never the reserved two, even if the caller's pool or a stray table entry names them. */
    t.Root[2] = 0xA000; t.Root[0] = 0xA000;
    mask = Bc250VmidFlushMask(&t, 0xFFFFu, 0xA000);
    CHECK(!(mask & BC250_VMID_RESERVED) && mask == BC250_VMID_CANDIDATES);
    /* The race this superset exists for: A on VMID 3 when the buffer is built; before it executes, VMID 3 is
     * recycled to B and A is claimed on VMID 5. The built mask must already contain 5. */
    {
        MODEL m;
        unsigned built, heldAtBuild, va = 0, vb = 0, vlater = 0, v;
        ModelInit(&m, (1u << 1) | (1u << 3) | (1u << 5), 1);
        CHECK(ModelSubmit(&m, 0xC000, &v) == 0 && v == 1);
        CHECK(ModelSubmit(&m, 0xA000, &va) == 0 && va == 3);
        while (ModelRetire(&m)) {}
        CHECK(ModelSubmit(&m, 0xC000, &v) == 0 && v == 1);          /* C stays the most recently used */
        built = Bc250VmidFlushMask(&m.Table, m.Members, 0xA000);   /* FLUSH_TLB for A built here */
        heldAtBuild = Bc250VmidHolders(&m.Table, 0xA000);
        CHECK(ModelSubmit(&m, 0xD000, &vb) == 0 && vb == 5);
        while (ModelRetire(&m)) {}
        CHECK(ModelSubmit(&m, 0xC000, &v) == 0);
        CHECK(ModelSubmit(&m, 0xD000, &v) == 0);
        CHECK(ModelSubmit(&m, 0xB000, &vb) == 0 && vb == 3);        /* A's VMID recycled */
        while (ModelRetire(&m)) {}
        CHECK(ModelSubmit(&m, 0xA000, &vlater) == 0 && vlater != 3);
        CHECK(heldAtBuild == (1u << 3) && !(heldAtBuild & (1u << vlater)));    /* holders alone would miss it */
        CHECK(built & (1u << vlater));
    }
}

static void TestHistory(void)
{
    BC250_VMID_TABLE t;
    BC250_VMID_HISTORY_RING h;
    BC250_VMID_TENANT live, before;
    int haveLive, haveBefore;
    unsigned i;

    memset(&t, 0, sizeof(t));
    memset(&h, 0, sizeof(h));
    Bc250VmidDescribe(&t, &h, 3, &live, &haveLive, &before, &haveBefore);
    CHECK(!haveLive && !haveBefore);
    Bc250VmidClaim(&t, &h, 3, 0xA000);
    CHECK(h.Next == 0);                                             /* an empty VMID has no tenant to record */
    Bc250VmidSubmitted(&t, 3, 100, 4242);
    Bc250VmidSubmitted(&t, 3, 105, 4242);
    Bc250VmidClaim(&t, &h, 3, 0xB000);                              /* the game's VMID goes to DWM */
    Bc250VmidSubmitted(&t, 3, 106, 777);
    Bc250VmidDescribe(&t, &h, 3, &live, &haveLive, &before, &haveBefore);
    CHECK(haveLive && live.Root == 0xB000 && live.Process == 777 && live.FirstSeq == 106 && live.LastSeq == 106);
    CHECK(haveBefore && before.Root == 0xA000 && before.Process == 4242 && before.FirstSeq == 100 &&
          before.LastSeq == 105 && before.Vmid == 3);
    /* A claimed VMID that never ran a job leaves no history behind when it is claimed again. */
    Bc250VmidClaim(&t, &h, 9, 0xC000);
    Bc250VmidClaim(&t, &h, 9, 0xD000);
    CHECK(h.Next == 1);
    /* The ring keeps the newest sixteen; Describe finds the newest entry of the VMID asked for. */
    for (i = 0; i < 40; i++) {
        Bc250VmidSubmitted(&t, 4, 200 + i, i);
        Bc250VmidClaim(&t, &h, 4, 0x10000ull + i);
    }
    Bc250VmidDescribe(&t, &h, 4, &live, &haveLive, &before, &haveBefore);
    CHECK(haveBefore && before.Process == 39 && before.LastSeq == 239 && before.Root == 0x10000ull + 38);
    Bc250VmidDescribe(&t, &h, 3, &live, &haveLive, &before, &haveBefore);
    CHECK(!haveBefore);                                             /* pushed out of the ring by now */
    /* Reset (GfxTearDown, power): every tenant that ran a job goes to the history, the table is empty. */
    i = h.Next;
    Bc250VmidResetAll(&t, &h);
    CHECK(h.Next == i + 1);                     /* VMID 3; 4 and 9 ran no job since their last claim */
    { unsigned v; for (v = 0; v < 16; v++)
        CHECK(t.Root[v] == 0 && t.LiveSeq[v] == 0 && t.LiveSeqCompute[v] == 0 && t.Order[v] == 0); }
    CHECK(t.Clock == 0);
    Bc250VmidDescribe(&t, &h, 3, &live, &haveLive, &before, &haveBefore);
    CHECK(!haveLive && haveBefore && before.Root == 0xB000 && before.Process == 777);
}

static void TestPendingSubmitAndClaimGen(void)
{
    BC250_VMID_TABLE t;
    BC250_VMID_HISTORY_RING h;
    int claim = 0;
    unsigned v;

    memset(&t, 0, sizeof(t));
    memset(&h, 0, sizeof(h));

    /* A freshly claimed VMID pinned by BeginSubmit cannot be evicted by a concurrent submit on another ring
     * even before Bc250VmidSubmitted sets LiveSeq / LiveSeqCompute. */
    v = Bc250VmidChoose(&t, (1u << 1), 0xA000, 0, 0, &claim);
    CHECK(v == 1 && claim == 1);
    Bc250VmidBeginSubmit(&t, 1);
    Bc250VmidClaim(&t, &h, 1, 0xA000);
    CHECK(t.ClaimGen[1] == 1 && t.PendingSubmit[1] == 1);
    CHECK(!Bc250VmidRetired(&t, 1, 100, 100));
    CHECK(!Bc250VmidMayProgram(&t, 1, 0xB000, 100, 100));
    CHECK(Bc250VmidChoose(&t, (1u << 1), 0xB000, 100, 100, &claim) == BC250_VMID_NONE);
    /* Same root on the other ring can still reuse VMID 1 concurrently (PendingSubmit == 2). */
    v = Bc250VmidChoose(&t, (1u << 1), 0xA000, 100, 100, &claim);
    CHECK(v == 1 && claim == 0);
    Bc250VmidBeginSubmit(&t, 1);
    CHECK(t.PendingSubmit[1] == 2);
    /* First submitter fails before doorbell and unwinds; second submitter still pins VMID 1. */
    Bc250VmidEndSubmit(&t, 1);
    CHECK(t.PendingSubmit[1] == 1 && !Bc250VmidRetired(&t, 1, 100, 100));
    /* Second submitter commits seq 50 and releases its pin. */
    Bc250VmidSubmittedCompute(&t, 1, 50, 1234);
    Bc250VmidEndSubmit(&t, 1);
    CHECK(t.PendingSubmit[1] == 0 && !Bc250VmidRetired(&t, 1, 100, 49));
    CHECK(Bc250VmidRetired(&t, 1, 100, 50));

    /* Subsequent eviction A -> B -> A bumps ClaimGen monotonically (1 -> 2 -> 3) and Forget bumps it to 4. */
    Bc250VmidClaim(&t, &h, 1, 0xB000);
    CHECK(t.ClaimGen[1] == 2);
    Bc250VmidClaim(&t, &h, 1, 0xA000);
    CHECK(t.ClaimGen[1] == 3);
    Bc250VmidForget(&t, &h, 1);
    CHECK(t.ClaimGen[1] == 4 && t.Root[1] == 0);

    /* VMID 0 diagnostic submit pinned by BeginSubmit + Submitted blocks compute until retired. */
    Bc250VmidBeginSubmit(&t, 0);
    CHECK(!Bc250VmidRetired(&t, 0, 100, 100));
    Bc250VmidSubmitted(&t, 0, 101, 0);
    Bc250VmidEndSubmit(&t, 0);
    CHECK(!Bc250VmidRetired(&t, 0, 100, 100));
    CHECK(Bc250VmidRetired(&t, 0, 101, 100));

    /* Per-ring forget during single-node queue reset: preserves Root and other ring's LiveSeq when the other
     * ring still has a live job or pending submit, while bumping ClaimGen; forgets completely once idle. */
    memset(&t, 0, sizeof(t));
    memset(&h, 0, sizeof(h));
    Bc250VmidClaim(&t, &h, 3, 0xC000);
    Bc250VmidSubmitted(&t, 3, 200, 111);
    Bc250VmidSubmittedCompute(&t, 3, 201, 111);
    CHECK(Bc250VmidForgetRing(&t, &h, 3, 0, 200, 200) == 0);
    CHECK(t.Root[3] == 0xC000 && t.LiveSeq[3] == 0 && t.LiveSeqCompute[3] == 201 && t.ClaimGen[3] == 2);
    /* Active PendingSubmit also prevents forgetting Root. */
    Bc250VmidBeginSubmit(&t, 3);
    CHECK(Bc250VmidForgetRing(&t, &h, 3, 0, 200, 201) == 0);
    CHECK(t.Root[3] == 0xC000 && t.LiveSeqCompute[3] == 0 && t.ClaimGen[3] == 3);
    Bc250VmidEndSubmit(&t, 3);
    /* Once both rings retired and PendingSubmit == 0, ForgetRing clears Root and bumps ClaimGen. */
    CHECK(Bc250VmidForgetRing(&t, &h, 3, 0, 200, 201) == 1);
    CHECK(t.Root[3] == 0 && t.LiveSeq[3] == 0 && t.LiveSeqCompute[3] == 0 && t.ClaimGen[3] == 4);
}

/* ---- the log model ------------------------------------------------------------------------------------------- */

/* The rules keep one number for each fact. This model keeps none: it writes down every event, and each answer is
 * looked up in the log, from the newest event back. The two can agree only when each number means what its comment
 * says. Jobs have 64-bit serials here; the rules get the low 32 bits, across the wrap. */
#define LOG_EVENTS 400u
#define LOG_ENDED 512u
#define NO_SUCH_VMID 16u                    /* one past the last VMID; the functions that LogStep calls with it refuse it */
enum { LogClaim, LogJob, LogBegin, LogEnd, LogSeen, LogForget, LogForgetRing, LogReset, LogKinds };

typedef struct {
    unsigned Kind, Vmid;
    int Compute;                            /* LogJob, LogForgetRing: the ring */
    int Whole;                              /* LogForgetRing: nothing else held the VMID, so its root went too */
    unsigned long long Root, Serial;
    unsigned long long Seen[2];             /* LogSeen, LogForgetRing: the last retired serial of each ring */
    unsigned long Process;
} LOG_EVENT;

typedef struct {
    struct { BC250_VMID_TABLE Table; unsigned long Guard[4]; } T;
    BC250_VMID_HISTORY_RING History;
    LOG_EVENT Event[LOG_EVENTS];
    unsigned Count;
    BC250_VMID_TENANT Ended[LOG_ENDED];     /* every tenancy that ended after a job, the oldest first */
    unsigned EndedCount;
    unsigned long long Serial;              /* the newest job of either ring */
    unsigned long long Reached[2];
} LOG;

/* The start of the current engine instance: after the last reset before End. */
static unsigned LogInstance(const LOG* l, unsigned End)
{
    while (End > 0 && l->Event[End - 1u].Kind != LogReset) End--;
    return End;
}

/* The start of the current tenancy of Vmid, and the root it began with. */
static unsigned LogTenancy(const LOG* l, unsigned Vmid, unsigned long long* Root)
{
    unsigned first = LogInstance(l, l->Count), i;
    for (i = l->Count; i > first; i--) {
        const LOG_EVENT* e = &l->Event[i - 1u];
        if (e->Vmid != Vmid) continue;
        if (e->Kind == LogClaim) { *Root = e->Root; return i; }
        if (e->Kind == LogForget || (e->Kind == LogForgetRing && e->Whole)) break;
    }
    *Root = 0;
    return i;
}

/* The first (Newest 0) or the newest job of the current tenancy, or NULL. */
static const LOG_EVENT* LogTenantJob(const LOG* l, unsigned Vmid, int Newest)
{
    unsigned long long root;
    const LOG_EVENT* found = NULL;
    unsigned i;
    for (i = LogTenancy(l, Vmid, &root); i < l->Count; i++)
        if (l->Event[i].Kind == LogJob && l->Event[i].Vmid == Vmid && (Newest || !found)) found = &l->Event[i];
    return found;
}

/* The serial of the ring's newest job at Vmid, or 0 when nobody owes it: none was sent, the ring was forgotten, or
 * its fence was seen at the job or past it. */
static unsigned long long LogLive(const LOG* l, unsigned Vmid, int Compute)
{
    unsigned long long seen = 0;
    unsigned first = LogInstance(l, l->Count), i;
    for (i = l->Count; i > first; i--) {
        const LOG_EVENT* e = &l->Event[i - 1u];
        if (e->Kind == LogSeen || (e->Kind == LogForgetRing && e->Vmid == Vmid))
            if (e->Seen[Compute] > seen) seen = e->Seen[Compute];
        if (e->Vmid != Vmid) continue;
        if (e->Kind == LogForget) return 0;
        if (e->Kind == LogForgetRing && (e->Whole || e->Compute == Compute)) return 0;
        if (e->Kind == LogJob && e->Compute == Compute) return e->Serial <= seen ? 0 : e->Serial;
    }
    return 0;
}

static unsigned LogPending(const LOG* l, unsigned Vmid)
{
    unsigned n = 0, i;
    for (i = LogInstance(l, l->Count); i < l->Count; i++) {
        if (l->Event[i].Vmid != Vmid) continue;
        if (l->Event[i].Kind == LogBegin) n++;
        if (l->Event[i].Kind == LogEnd && n) n--;           /* an end without a begin changes nothing */
    }
    return n;
}

/* How often a translation of Vmid became worthless: each claim and each forget. */
static unsigned LogGenerations(const LOG* l, unsigned Vmid)
{
    unsigned n = 0, i;
    for (i = LogInstance(l, l->Count); i < l->Count; i++)
        if (l->Event[i].Vmid == Vmid && (l->Event[i].Kind == LogClaim || l->Event[i].Kind == LogForget ||
                                         l->Event[i].Kind == LogForgetRing)) n++;
    return n;
}

/* When Vmid was last claimed or given a job; 0 = never. */
static unsigned LogLastUse(const LOG* l, unsigned Vmid)
{
    unsigned first = LogInstance(l, l->Count), i;
    for (i = l->Count; i > first; i--)
        if (l->Event[i - 1u].Vmid == Vmid && (l->Event[i - 1u].Kind == LogClaim || l->Event[i - 1u].Kind == LogJob))
            return i;
    return 0;
}

static int LogRetired(const LOG* l, unsigned Vmid)
{
    return LogPending(l, Vmid) == 0 && LogLive(l, Vmid, 0) <= l->Reached[0] && LogLive(l, Vmid, 1) <= l->Reached[1];
}

static unsigned long long LogRoot(const LOG* l, unsigned Vmid)
{
    unsigned long long root;
    (void)LogTenancy(l, Vmid, &root);
    return root;
}

static unsigned LogChoose(const LOG* l, unsigned Members, unsigned long long Root, int* Claim)
{
    unsigned v, best = BC250_VMID_NONE;
    *Claim = 0;
    for (v = 1; v < 16u; v++)
        if (v != 2u && (Members >> v & 1u) && Root != 0 && LogRoot(l, v) == Root) return v;
    for (v = 1; v < 16u; v++)
        if (v != 2u && (Members >> v & 1u) && LogRetired(l, v) &&
            (best == BC250_VMID_NONE || LogLastUse(l, v) < LogLastUse(l, best))) best = v;
    *Claim = best != BC250_VMID_NONE;
    return best;
}

/* The admission of one job. Vmid and Claim say something only with ADMIT and RULE. */
static BC250_VMID_DECISION LogAdmit(const LOG* l, unsigned Members, int Gate, unsigned Requested, unsigned long long Root,
                                    int InFlight, unsigned LastVmid)
{
    BC250_VMID_DECISION d;
    memset(&d, 0, sizeof(d));
    d.Pool = Gate && Requested == BC250_VMID_AUTO;
    d.Vmid = Requested == BC250_VMID_AUTO ? 1u : Requested;
    d.Verdict = BC250_VMID_REFUSE_BUSY;
    if (d.Pool) {
        if (InFlight && LastVmid == 0) return d;
        d.Vmid = LogChoose(l, Members, Root, &d.Claim);
        if (d.Vmid == BC250_VMID_NONE) return d;
    } else if (d.Vmid > 15u) {
        d.Verdict = BC250_VMID_REFUSE_PARAM;
        return d;
    } else {                                /* one VMID: a second job only at VMID 1, behind VMID 1, with its root */
        if (InFlight && !(d.Vmid == 1u && LastVmid == 1u && LogRoot(l, 1u) == Root)) return d;
        d.Claim = d.Vmid != 0 && LogRoot(l, d.Vmid) != Root;
    }
    d.Verdict = d.Claim && !LogRetired(l, d.Vmid) ? BC250_VMID_REFUSE_RULE : BC250_VMID_ADMIT;
    return d;
}

static BC250_VMID_TENANT LogTenant(const LOG* l, unsigned Vmid)
{
    const LOG_EVENT* first = LogTenantJob(l, Vmid, 0);
    const LOG_EVENT* newest = LogTenantJob(l, Vmid, 1);
    BC250_VMID_TENANT t;
    t.Root = LogRoot(l, Vmid);
    t.Vmid = Vmid;
    t.Process = newest ? newest->Process : 0;
    t.FirstSeq = first ? (unsigned long)first->Serial : 0;
    t.LastSeq = newest ? (unsigned long)newest->Serial : 0;
    return t;
}

static int SameTenant(const BC250_VMID_TENANT* a, const BC250_VMID_TENANT* b)
{
    return a->Root == b->Root && a->Vmid == b->Vmid && a->Process == b->Process && a->FirstSeq == b->FirstSeq &&
           a->LastSeq == b->LastSeq;
}

/* The tenancy of Vmid ends with the event that is about to be written. */
static void LogTenancyEnds(LOG* l, unsigned Vmid)
{
    if (LogRoot(l, Vmid) != 0 && LogTenantJob(l, Vmid, 0) && l->EndedCount < LOG_ENDED)
        l->Ended[l->EndedCount++] = LogTenant(l, Vmid);
}

static LOG_EVENT* LogWrite(LOG* l, unsigned Kind, unsigned Vmid)
{
    LOG_EVENT* e = &l->Event[l->Count++];
    e->Kind = Kind;
    e->Vmid = Vmid;
    e->Seen[0] = l->Reached[0];
    e->Seen[1] = l->Reached[1];
    return e;
}

/* The table, the whole history and every question, against the log. */
static void LogCompare(const LOG* l)
{
    const BC250_VMID_TABLE* t = &l->T.Table;
    const unsigned long long root = 0x1000ull * Rand(6);
    const unsigned members = Rand(4) ? 0xFFFFu : 0xFu << Rand(13), asked = Rand(17);
    const unsigned long seen = (unsigned long)l->Reached[0], seenCompute = (unsigned long)l->Reached[1];
    const unsigned requested = Rand(2) ? BC250_VMID_AUTO : asked, last = Rand(3);
    const int gate = (int)Rand(2), inFlight = (int)Rand(2);
    BC250_VMID_DECISION decision, expected;
    BC250_VMID_TENANT live, before, tenant;
    int claim = 7, expectedClaim, haveLive = 7, haveBefore = 7, expectedBefore = 0;
    unsigned v, w, holders = 0, used = 0, i;

    for (v = 0; v < 16u; v++) {
        tenant = LogTenant(l, v);
        CHECK(t->Root[v] == tenant.Root && t->Process[v] == tenant.Process);
        CHECK(t->FirstSeq[v] == tenant.FirstSeq && t->LastSeq[v] == tenant.LastSeq);
        CHECK(t->LiveSeq[v] == (unsigned long)LogLive(l, v, 0) && t->LiveSeqCompute[v] == (unsigned long)LogLive(l, v, 1));
        CHECK(t->PendingSubmit[v] == LogPending(l, v) && t->ClaimGen[v] == LogGenerations(l, v));
        w = Rand(16);                       /* the order is a relation: who was used before whom */
        CHECK((t->Order[v] < t->Order[w]) == (LogLastUse(l, v) < LogLastUse(l, w)));
        CHECK(!Bc250VmidRetired(t, v, seen, seenCompute) == !LogRetired(l, v));
        if (v == 0 || v == 2u) continue;
        if (tenant.Root != 0) used |= 1u << v;
        if (tenant.Root != 0 && tenant.Root == root) holders |= 1u << v;
    }
    CHECK(Bc250VmidChoose(t, members, root, seen, seenCompute, &claim) == LogChoose(l, members, root, &expectedClaim));
    CHECK(claim == expectedClaim);
    CHECK(!Bc250VmidMayProgram(t, asked, root, seen, seenCompute) ==
          !(asked < 16u && (LogRoot(l, asked) == root || LogRetired(l, asked))));
    decision = Bc250VmidAdmit(t, members, gate, requested, root, inFlight, last, seen, seenCompute);
    expected = LogAdmit(l, members, gate, requested, root, inFlight, last);
    CHECK(decision.Verdict == expected.Verdict && decision.Pool == expected.Pool);
    if (expected.Verdict == BC250_VMID_ADMIT || expected.Verdict == BC250_VMID_REFUSE_RULE)
        CHECK(decision.Vmid == expected.Vmid && decision.Claim == expected.Claim);
    CHECK(Bc250VmidHolders(t, root) == holders);
    w = used | (members & 0xFFFAu);
    CHECK(Bc250VmidFlushMask(t, members, root) == (w ? w : 2u));

    CHECK(l->History.Next == l->EndedCount);
    for (i = 0; i < 16u && i < l->EndedCount; i++) {
        w = l->EndedCount - 1u - i;
        CHECK(SameTenant(&l->History.Entry[w % 16u], &l->Ended[w]));
        if (!expectedBefore && l->Ended[w].Vmid == asked) { expectedBefore = 1; tenant = l->Ended[w]; }
    }
    Bc250VmidDescribe(t, &l->History, asked, &live, &haveLive, &before, &haveBefore);
    CHECK(!haveBefore == !expectedBefore && (!expectedBefore || SameTenant(&before, &tenant)));
    CHECK(!haveLive == !(asked < 16u && LogRoot(l, asked) != 0));
    if (haveLive) { tenant = LogTenant(l, asked); CHECK(SameTenant(&live, &tenant)); }
    for (i = 0; i < 4u; i++) CHECK(l->T.Guard[i] == 0xA5A5A5A5ul);
}

static void LogClaimAs(LOG* l, unsigned Vmid, unsigned long long Root)
{
    LogTenancyEnds(l, Vmid);
    LogWrite(l, LogClaim, Vmid)->Root = Root;
    Bc250VmidClaim(&l->T.Table, &l->History, Vmid, Root);
}

static void LogSubmit(LOG* l, unsigned Vmid, int Compute)
{
    LOG_EVENT* e = LogWrite(l, LogJob, Vmid);
    if ((++l->Serial & 0xFFFFFFFFull) == 0) l->Serial++;    /* the driver never hands out the sequence 0 */
    e->Serial = l->Serial;
    e->Compute = Compute;
    e->Process = Rand(4) ? 1u + Rand(1000) : 0u;            /* the diagnostic escape has no process */
    if (Compute) Bc250VmidSubmittedCompute(&l->T.Table, Vmid, (unsigned long)l->Serial, e->Process);
    else Bc250VmidSubmitted(&l->T.Table, Vmid, (unsigned long)l->Serial, e->Process);
}

/* The next job of one ring retires. */
static void LogRetire(LOG* l, int Compute)
{
    unsigned i;
    for (i = 0; i < l->Count; i++)
        if (l->Event[i].Kind == LogJob && l->Event[i].Compute == Compute && l->Event[i].Serial > l->Reached[Compute]) {
            l->Reached[Compute] = l->Event[i].Serial;
            return;
        }
}

static void LogForgetRingOf(LOG* l, unsigned Vmid, int Compute)
{
    const int whole = LogPending(l, Vmid) == 0 && LogLive(l, Vmid, !Compute) <= l->Reached[!Compute];
    LOG_EVENT* e;
    if (whole) LogTenancyEnds(l, Vmid);
    e = LogWrite(l, LogForgetRing, Vmid);
    e->Compute = Compute;
    e->Whole = whole;
    CHECK(Bc250VmidForgetRing(&l->T.Table, &l->History, Vmid, Compute ? 1 + (int)Rand(2) : 0, (unsigned long)l->Reached[0],
                              (unsigned long)l->Reached[1]) == whole);
}

static void LogStep(LOG* l)
{
    BC250_VMID_TABLE* t = &l->T.Table;
    const unsigned op = Rand(100);
    unsigned v = Rand(16);
    const unsigned long long root = Rand(8) ? 0x1000ull * (1u + Rand(5)) : 0ull;    /* the escape can name root 0 */
    int claim;

    if (op < 25) {                          /* a job where the chooser says, as both submit paths do it */
        v = LogChoose(l, Rand(3) ? 0xFFFFu : 0xBu, root, &claim);
        if (v == BC250_VMID_NONE) return;
        if (claim) LogClaimAs(l, v, root);
        if (l->Count < LOG_EVENTS && Rand(5)) LogSubmit(l, v, (int)Rand(2));
    } else if (op < 32) {                   /* an explicit VMID: any that may be programmed */
        if (v != 0 && v != 2u && LogRetired(l, v)) LogClaimAs(l, v, root);
    } else if (op < 50) {
        if (v == 0 || LogRoot(l, v) != 0) LogSubmit(l, v, (int)Rand(2));
    } else if (op < 62) LogRetire(l, (int)Rand(2));
    else if (op < 70) {
        LogWrite(l, LogSeen, 0);
        Bc250VmidSweep(t, (unsigned long)l->Reached[0], (unsigned long)l->Reached[1]);
    } else if (op < 78) { LogWrite(l, LogBegin, v); Bc250VmidBeginSubmit(t, v); }
    else if (op < 88) { LogWrite(l, LogEnd, v); Bc250VmidEndSubmit(t, v); }
    else if (op < 91) { LogTenancyEnds(l, v); LogWrite(l, LogForget, v); Bc250VmidForget(t, &l->History, v); }
    else if (op < 98) LogForgetRingOf(l, v, (int)Rand(2));
    else if (op < 99) {
        for (v = 0; v < 16u; v++) LogTenancyEnds(l, v);
        LogWrite(l, LogReset, 0);
        Bc250VmidResetAll(t, &l->History);
    } else {                                /* no VMID at all: nothing may change */
        LOG was = *l;
        Bc250VmidBeginSubmit(t, NO_SUCH_VMID);
        Bc250VmidEndSubmit(t, NO_SUCH_VMID);
        Bc250VmidForget(t, &l->History, NO_SUCH_VMID);
        CHECK(Bc250VmidForgetRing(t, &l->History, NO_SUCH_VMID, (int)Rand(2), 5, 5) == 0);
        CHECK(memcmp(&was, l, sizeof(was)) == 0);
    }
}

static void TestAgainstLog(void)
{
    static LOG l;
    unsigned kinds[LogKinds] = { 0 }, run, i, kept = 0, whole = 0, ended = 0;

    g_rng = 20261227ul;
    for (run = 0; run < 120u && bad < 20; run++) {
        memset(&l, 0, sizeof(l));
        for (i = 0; i < 4u; i++) l.T.Guard[i] = 0xA5A5A5A5ul;
        /* Every second run crosses the wrap of the 32-bit sequence. */
        l.Serial = l.Reached[0] = l.Reached[1] = run & 1u ? 0xFFFFFFFFull - Rand(100) : 0;
        for (i = 0; i < 700u && l.Count < LOG_EVENTS - 1u && bad < 20; i++) {
            LogStep(&l);
            LogCompare(&l);
        }
        for (i = 0; i < l.Count; i++) {
            kinds[l.Event[i].Kind]++;
            if (l.Event[i].Kind == LogForgetRing) { if (l.Event[i].Whole) whole++; else kept++; }
        }
        ended += l.EndedCount;
    }
    for (i = 0; i < LogKinds; i++) CHECK(kinds[i] > 50u);
    CHECK(kept > 50u && whole > 50u && ended > 16u * run);
    printf("log model: %u runs, %u claims, %u jobs, %u ended tenancies, %u rings forgotten alone, %u with the root\n", run,
           kinds[LogClaim], kinds[LogJob], ended, kept, whole);
}

/* The refusals: what they leave in the decision, and the two explicit cases that only the rule check stops. */
static void TestRefusals(void)
{
    BC250_VMID_TABLE t;
    BC250_VMID_DECISION d;
    unsigned gate;

    memset(&t, 0, sizeof(t));
    t.Root[1] = 0xA000;
    for (gate = 0; gate < 2u; gate++) {
        d = Bc250VmidAdmit(&t, BC250_VMID_CANDIDATES, (int)gate, BC250_VMID_COUNT, 0xA000, 0, 1, 0, 0);
        CHECK(d.Verdict == BC250_VMID_REFUSE_PARAM && d.Claim == 0 && !d.Pool);
        d = Bc250VmidAdmit(&t, BC250_VMID_CANDIDATES, (int)gate, 1, 0xB000, 1, 1, 0, 0);
        CHECK(d.Verdict == BC250_VMID_REFUSE_BUSY && d.Claim == 0);
    }
    d = Bc250VmidAdmit(&t, 0, 1, BC250_VMID_AUTO, 0xB000, 0, 1, 0, 0);
    CHECK(d.Verdict == BC250_VMID_REFUSE_BUSY && d.Claim == 0 && d.Pool);
    /* VMID 1 with a compute job in flight, and nothing on the gfx ring. The old predicate knows only the gfx ring and
     * admits another root, by number or as the one VMID of the closed pool. The rule refuses both. */
    t.LiveSeqCompute[1] = 7;
    d = Bc250VmidAdmit(&t, BC250_VMID_CANDIDATES, 1, 1, 0xB000, 0, 1, 0, 6);
    CHECK(d.Verdict == BC250_VMID_REFUSE_RULE && d.Vmid == 1 && d.Claim == 1);
    d = Bc250VmidAdmit(&t, BC250_VMID_CANDIDATES, 0, BC250_VMID_AUTO, 0xB000, 0, 1, 0, 6);
    CHECK(d.Verdict == BC250_VMID_REFUSE_RULE && d.Vmid == 1 && d.Claim == 1);
    d = Bc250VmidAdmit(&t, BC250_VMID_CANDIDATES, 1, 1, 0xB000, 0, 1, 0, 7);
    CHECK(d.Verdict == BC250_VMID_ADMIT && d.Claim == 1);
    /* VMID 0 has no root of ours: a job there is never a claim, whatever it names as its root. */
    d = Bc250VmidAdmit(&t, BC250_VMID_CANDIDATES, 1, 0, 0xB000, 0, 1, 0, 6);
    CHECK(d.Verdict == BC250_VMID_ADMIT && d.Vmid == 0 && d.Claim == 0);
}

static void TestVcnLiveSeq(void)
{
    BC250_VMID_TABLE t;
    BC250_VMID_HISTORY_RING h;
    unsigned members = (1u << 1) | (1u << 3);
    int claim = 0;

    memset(&t, 0, sizeof(t));
    memset(&h, 0, sizeof(h));

    /* Each ring can retire first. The last outstanding ring owns the root. */
    for (unsigned mask = 0; mask < 8; ++mask) {
        unsigned long gfx = (mask & 1u) ? 10u : 9u;
        unsigned long compute = (mask & 2u) ? 30u : 29u;
        unsigned long vcn = (mask & 4u) ? 5u : 4u;
        memset(&t, 0, sizeof(t));
        Bc250VmidClaim(&t, &h, 1, 0xA000);
        Bc250VmidSubmitted(&t, 1, 10, 100);
        Bc250VmidSubmittedCompute(&t, 1, 30, 100);
        Bc250VmidSubmittedVcn(&t, 1, 5, 100);
        Bc250VmidSweepEx(&t, gfx, compute, vcn);
        CHECK(Bc250VmidRetiredEx(&t, 1, gfx, compute, vcn) == (mask == 7u));
        CHECK(Bc250VmidMayProgramEx(&t, 1, 0xC000, gfx, compute, vcn) == (mask == 7u));
        CHECK(Bc250VmidChooseEx(&t, 1u << 1, 0xC000, gfx, compute, vcn, &claim) ==
              (mask == 7u ? 1u : BC250_VMID_NONE));
        CHECK(Bc250VmidForgetRingEx(&t, &h, 1, BC250_VMID_RING_VCN, gfx, compute, vcn) ==
              ((mask & 3u) == 3u));
        CHECK(t.Root[1] == (((mask & 3u) == 3u) ? 0u : 0xA000u));
    }
    memset(&t, 0, sizeof(t));
    memset(&h, 0, sizeof(h));

    /* Claim VMID 1 for root A and submit GFX (seq 10) + VCN (seq 5). */
    Bc250VmidClaim(&t, &h, 1, 0xA000);
    Bc250VmidSubmitted(&t, 1, 10, 100);
    Bc250VmidSubmittedVcn(&t, 1, 5, 100);

    /* Claim VMID 3 for root B and submit VCN (seq 6) only. */
    Bc250VmidClaim(&t, &h, 3, 0xB000);
    Bc250VmidSubmittedVcn(&t, 3, 6, 200);

    /* GFX seq 10 retired, Compute idle, but VCN observed at 4 -> BOTH VMID 1 and 3 are still busy! */
    CHECK(!Bc250VmidRetiredEx(&t, 1, 10, 0, 4));
    CHECK(!Bc250VmidRetiredEx(&t, 3, 10, 0, 4));
    CHECK(!Bc250VmidMayProgramEx(&t, 1, 0xC000, 10, 0, 4));
    CHECK(Bc250VmidChooseEx(&t, members, 0xC000, 10, 0, 4, &claim) == BC250_VMID_NONE);
    /* Legacy 2-ring Retired(..., 0) also refuses to steal an active VCN VMID (fail-closed). */
    CHECK(!Bc250VmidRetired(&t, 1, 10, 0));

    /* VCN seq 5 retires -> VMID 1 frees and can be claimed by root C, while VMID 3 stays pinned by VCN seq 6. */
    Bc250VmidSweepEx(&t, 10, 0, 5);
    CHECK(t.LiveSeq[1] == 0 && t.LiveSeqVcn[1] == 0 && t.LiveSeqVcn[3] == 6);
    CHECK(Bc250VmidChooseEx(&t, members, 0xC000, 10, 0, 5, &claim) == 1 && claim == 1);

    /* Per-ring forget on GFX while VCN seq 6 is live preserves Root[3] and LiveSeqVcn[3]. */
    Bc250VmidSubmitted(&t, 3, 20, 200);
    CHECK(Bc250VmidForgetRingEx(&t, &h, 3, BC250_VMID_RING_GFX, 20, 0, 5) == 0);
    CHECK(t.Root[3] == 0xB000 && t.LiveSeq[3] == 0 && t.LiveSeqVcn[3] == 6);

    /* Per-ring forget on VCN clears LiveSeqVcn[3] and frees VMID 3 once GFX is also idle. */
    CHECK(Bc250VmidForgetRingEx(&t, &h, 3, BC250_VMID_RING_VCN, 20, 0, 5) == 1);
    CHECK(t.Root[3] == 0 && t.LiveSeqVcn[3] == 0);
}

int main(void)
{
    TestWholePool();
    TestChooser();
    TestRule();
    TestGateClosedIdentity();
    TestFlushMask();
    TestHistory();
    TestComputeOwes();
    TestPendingSubmitAndClaimGen();
    TestVcnLiveSeq();
    TestExhaustive();
    TestExhaustiveTwoRings();
    TestRandom();
    TestAgainstLog();
    TestRefusals();
    printf("vmid pool: %u checks, %u failed\n", checks, bad);
    return bad ? 1 : 0;
}
