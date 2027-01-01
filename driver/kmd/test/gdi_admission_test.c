/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Host test of gdi_admission.h (BD-060): the standard-allocation decision of DxgkDdiGetStandardAllocationDriverData,
// its per-start request/answer counters, the LB7A admission of CreateAllocation/OpenAllocation, and the control flow
// of CreateAllocation with injected failures (review 904). Built with no WDK header by run_gdi_admission.ps1, beside
// dcn_translate.c, which holds the layouts it calls.
#include <stdio.h>
#include <string.h>
#include "../gdi_admission.h"
// M15.14 increment 2: the one builder of a scan-out resource record, so that the producer and the rule
// its only consumer applies are checked against each other on this PC and not on the lab.
#include "../../contract/bc250_scanout_record.h"
// BD-296 part (b): the compositor report escape, its route words and its size.
#include "../bc250kmd_escape.h"

static int g_failures, g_checks;

#define CHECK(cond) \
    do { g_checks++; if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_failures++; } } while (0)

#define FMT_A8R8G8B8 21ul
#define FMT_X8R8G8B8 22ul
#define FMT_A8 28ul

static BC250_STDALLOC_REQUEST Gdi(unsigned long Type, unsigned long W, unsigned long H, unsigned long Format, int Fill)
{
    BC250_STDALLOC_REQUEST r;
    memset(&r, 0, sizeof(r));
    r.Kind = BC250_STDALLOC_GDI; r.Described = 1;
    r.Width = W; r.Height = H; r.Format = Format; r.GdiType = Type;
    r.Fill = Fill; r.Bytes = Fill ? 48 : 0;
    return r;
}

// The decision before BD-060, transcribed from wddm.c at 53bdebbe: 1 success with its pitch/size/bytes, 0 refusal.
static int OldDecision(const BC250_STDALLOC_REQUEST* R, unsigned long* Pitch, unsigned long long* Size, unsigned long* Bytes)
{
    BC250_GDI_ALLOCATION_POLICY p;
    unsigned long format = R->Format, privateBytes = 32;
    if (!R->Described || R->Kind < 1 || R->Kind > 4) return 0;
    if (R->Kind == 3) format = FMT_A8R8G8B8;
    if (R->Kind == 4) {
        if (R->GdiFlags || !R->GdiType || !WddmGdiAllocationPolicy(R->GdiType, 0, 0, &p)) return 0;
        privateBytes = 48;
        if (!WddmGdiLayout(R->Width, R->Height, R->GdiType, WddmSurfaceFormatBpp(format, BC250_SURFACE_GDI), Pitch, Size))
            return 0;
    } else {
        if (!R->Width || R->Width > 0xfffffffful / 4) return 0;
        *Pitch = R->Kind == 1 ? DcnPrimaryPitch(R->Width) : R->Width * 4;
        if (!DcnSurfaceBytes(R->Width, R->Height, *Pitch, Size)) return 0;
    }
    if (R->Fill && R->Bytes < privateBytes) return 0;
    *Bytes = privateBytes;
    return 1;
}

// The answer is the old one for every kind, type, format, phase and a spread of shapes.
static void SameAsBefore(void)
{
    static const unsigned long widths[] = { 0, 1, 3, 33, 64, 65, 1920, 0x40000000ul, 0xfffffffful };
    static const unsigned long heights[] = { 0, 1, 3, 7, 1080, 0xfffffffful };
    static const unsigned long formats[] = { 0, FMT_A8R8G8B8, FMT_X8R8G8B8, FMT_A8, 31, 32, 33, 113 };
    unsigned long kind, type, w, h, f, fill, bytes, flags;
    unsigned long compared = 0, admitted = 0;
    for (kind = 0; kind <= 6; kind++) for (type = 0; type <= 10; type++) for (w = 0; w < 9; w++)
    for (h = 0; h < 6; h++) for (f = 0; f < 8; f++) for (fill = 0; fill < 2; fill++) for (flags = 0; flags < 2; flags++)
    for (bytes = 0; bytes < 3; bytes++) {
        BC250_STDALLOC_REQUEST r;
        BC250_STDALLOC_ANSWER a;
        unsigned long pitch = 0, oldBytes = 0;
        unsigned long long size = 0;
        int old, now;
        if (kind != 4 && (type || flags)) continue;
        if (kind == 4 && WddmGdiCrossAdapterType(type)) continue;
        if (!fill && bytes) continue;
        memset(&r, 0, sizeof(r));
        r.Kind = kind; r.Described = 1; r.Width = widths[w]; r.Height = heights[h]; r.Format = formats[f];
        r.GdiType = type; r.GdiFlags = flags; r.Fill = (int)fill; r.Bytes = bytes == 0 ? 48 : bytes == 1 ? 32 : 31;
        old = OldDecision(&r, &pitch, &size, &oldBytes);
        now = Bc250StdAllocDecide(&r, &a);
        CHECK(old == (now == BC250_STDALLOC_OK));
        if (old && now == BC250_STDALLOC_OK) {
            CHECK(a.Surface.Pitch == pitch && a.Surface.Size == size && a.PrivateBytes == oldBytes);
            CHECK(a.Surface.Magic == BC250_WDDM_ALLOCATION_PRIVATE_MAGIC && a.Surface.Version == 1);
            admitted++;
        }
        compared++;
    }
    CHECK(compared > 10000 && admitted > 1000);
    printf("same as before: %lu requests compared, %lu admitted\n", compared, admitted);
}

// Review 900/901: a refused type is counted at entry and as a refusal, never as a success.
static void RefusalsCounted(void)
{
    static const unsigned long refusedTypes[] = { 5, 6, 9 };
    unsigned long ti;
    for (ti = 0; ti < sizeof(refusedTypes) / sizeof(refusedTypes[0]); ti++) {
        unsigned long type = refusedTypes[ti];
        BC250_STDALLOC_COUNTERS c;
        BC250_STDALLOC_ANSWER a;
        BC250_STDALLOC_REQUEST r = Gdi(type, 64, 4, FMT_A8R8G8B8, 0);
        int status;
        memset(&c, 0, sizeof(c));
        Bc250StdAllocEnter(&c, &r);
        CHECK(c.Requests[4][0] == 1 && c.GdiRequests[type][0] == 1);
        status = Bc250StdAllocDecide(&r, &a);
        CHECK(status == BC250_STDALLOC_TYPE);
        Bc250StdAllocLeave(&c, &r, status);
        CHECK(c.Answers[4][BC250_STDALLOC_TYPE] == 1 && c.Answers[4][BC250_STDALLOC_OK] == 0);
        CHECK(c.GdiAnswers[type][BC250_STDALLOC_TYPE] == 1 && c.GdiAnswers[type][BC250_STDALLOC_OK] == 0);
        CHECK(!a.PublishPitch);
    }
    {
        // Each class lands in its own column; type 2 size and fill are two requests, two successes.
        BC250_STDALLOC_COUNTERS c;
        BC250_STDALLOC_ANSWER a;
        BC250_STDALLOC_REQUEST r;
        int i, status;
        memset(&c, 0, sizeof(c));
        for (i = 0; i < 2; i++) {
            r = Gdi(2, 33, 7, FMT_A8R8G8B8, i);
            Bc250StdAllocEnter(&c, &r); status = Bc250StdAllocDecide(&r, &a); Bc250StdAllocLeave(&c, &r, status);
            CHECK(status == BC250_STDALLOC_OK);
        }
        CHECK(c.GdiRequests[2][0] == 1 && c.GdiRequests[2][1] == 1 && c.GdiAnswers[2][BC250_STDALLOC_OK] == 2);
        r = Gdi(1, 33, 7, FMT_A8R8G8B8, 0); r.GdiFlags = 1;
        Bc250StdAllocEnter(&c, &r); status = Bc250StdAllocDecide(&r, &a); Bc250StdAllocLeave(&c, &r, status);
        CHECK(status == BC250_STDALLOC_FLAGS && c.GdiAnswers[1][BC250_STDALLOC_FLAGS] == 1);
        r = Gdi(1, 33, 7, FMT_A8, 0);   // texture is 4 bytes a pixel only
        Bc250StdAllocEnter(&c, &r); status = Bc250StdAllocDecide(&r, &a); Bc250StdAllocLeave(&c, &r, status);
        CHECK(status == BC250_STDALLOC_GEOMETRY && c.GdiAnswers[1][BC250_STDALLOC_GEOMETRY] == 1);
        r = Gdi(1, 33, 7, FMT_A8R8G8B8, 1); r.Bytes = 47;
        Bc250StdAllocEnter(&c, &r); status = Bc250StdAllocDecide(&r, &a); Bc250StdAllocLeave(&c, &r, status);
        CHECK(status == BC250_STDALLOC_BUFFER && c.GdiAnswers[1][BC250_STDALLOC_BUFFER] == 1 && !a.PublishPitch);
        CHECK(c.GdiRequests[1][0] == 2 && c.GdiRequests[1][1] == 1 && c.GdiAnswers[1][BC250_STDALLOC_OK] == 0);
        r = Gdi(0, 33, 7, FMT_A8R8G8B8, 0);
        Bc250StdAllocEnter(&c, &r); status = Bc250StdAllocDecide(&r, &a); Bc250StdAllocLeave(&c, &r, status);
        CHECK(status == BC250_STDALLOC_TYPE && c.GdiAnswers[0][BC250_STDALLOC_TYPE] == 1);
        r = Gdi(0x80000000ul, 33, 7, FMT_A8R8G8B8, 0);
        Bc250StdAllocEnter(&c, &r); status = Bc250StdAllocDecide(&r, &a); Bc250StdAllocLeave(&c, &r, status);
        CHECK(status == BC250_STDALLOC_TYPE && c.GdiRequests[9][0] == 1 && c.GdiAnswers[9][BC250_STDALLOC_TYPE] == 1);
        // A GDI kind without its union member has no type to file: kind counted, no GDI row.
        r = Gdi(2, 33, 7, FMT_A8R8G8B8, 0); r.Described = 0;
        Bc250StdAllocEnter(&c, &r); status = Bc250StdAllocDecide(&r, &a); Bc250StdAllocLeave(&c, &r, status);
        CHECK(status == BC250_STDALLOC_INPUT && c.GdiRequests[2][0] == 1 && c.Answers[4][BC250_STDALLOC_INPUT] == 1);
        CHECK(c.Requests[4][0] == 6 && c.Requests[4][1] == 2);
        // Kinds this driver does not answer: VGPU 5 has its slot, unknown values share slot 0.
        memset(&r, 0, sizeof(r)); r.Kind = 5; r.Described = 1;
        Bc250StdAllocEnter(&c, &r); status = Bc250StdAllocDecide(&r, &a); Bc250StdAllocLeave(&c, &r, status);
        CHECK(status == BC250_STDALLOC_INPUT && c.Requests[5][0] == 1 && c.Answers[5][BC250_STDALLOC_INPUT] == 1);
        r.Kind = 77;
        Bc250StdAllocEnter(&c, &r); status = Bc250StdAllocDecide(&r, &a); Bc250StdAllocLeave(&c, &r, status);
        CHECK(status == BC250_STDALLOC_INPUT && c.Requests[0][0] == 1 && c.Answers[0][BC250_STDALLOC_INPUT] == 1);
        Bc250StdAllocLeave(&c, &r, 99);     // an out-of-range status is filed as input, never out of bounds
        CHECK(c.Answers[0][BC250_STDALLOC_INPUT] == 2);
    }
    CHECK(Bc250GdiSlot(8) == 8 && Bc250GdiSlot(9) == 9 && Bc250GdiSlot(0xfffffffful) == 9);
    CHECK(Bc250StdAllocKindSlot(0) == 0 && Bc250StdAllocKindSlot(6) == 6 && Bc250StdAllocKindSlot(7) == 0);
}

// CreateAllocation's admission of a received LB7A blob at 53bdebbe, transcribed (OpenAllocation is the same with no
// CPU hints and no aperture check): 1 admitted, 0 refused.
static int OldCreate(const BC250_GDI_PRIVATE* B, unsigned int Bytes, int Shared, int Cached, int Aperture,
    unsigned long* Type, BC250_GDI_ALLOCATION_POLICY* P)
{
    const BC250_WDDM_ALLOCATION_PRIVATE* s = &B->Surface;
    *Type = 0;
    return Bytes >= sizeof(*s) && s->Magic == BC250_WDDM_ALLOCATION_PRIVATE_MAGIC && s->Size != 0 &&
        WddmGdiPrivate(s, Bytes, Type) && WddmSurfaceAdmitted(s, *Type) &&
        WddmGdiAllocationPolicy(*Type, Shared, Cached, P) && !(*Type == 2 && !Aperture);
}

// Create and open admit exactly what 53bdebbe admitted; types 5-8 stay refused.
static void ReceivedBlobs(void)
{
    static const unsigned long widths[] = { 1, 33, 64, 257 }, heights[] = { 1, 5, 8 };
    static const unsigned long formats[] = { FMT_A8R8G8B8, FMT_X8R8G8B8, FMT_A8, 32, 31, 113, 0 };
    unsigned long type, w, h, f, gotType, oldType, compared = 0, admitted = 0;
    int shared, cached, aperture, layout, bytes;
    BC250_GDI_ALLOCATION_POLICY p, oldP;
    BC250_GDI_PRIVATE b;
    for (type = 0; type <= 9; type++) for (w = 0; w < 4; w++) for (h = 0; h < 3; h++) for (f = 0; f < 7; f++)
    for (layout = 0; layout < 3; layout++) for (bytes = 0; bytes < 2; bytes++)
    for (shared = 0; shared < 2; shared++) for (cached = 0; cached < 2; cached++) for (aperture = 0; aperture < 2; aperture++) {
        int old, now;
        if (bytes && WddmGdiCrossAdapterType(type)) continue;
        memset(&b, 0, sizeof(b));
        b.Surface.Magic = BC250_WDDM_ALLOCATION_PRIVATE_MAGIC; b.Surface.Version = 1;
        b.Surface.Width = widths[w]; b.Surface.Height = heights[h]; b.Surface.Format = formats[f];
        if (layout == 0) DcnSharedTextureLayout(b.Surface.Width, b.Surface.Height, &b.Surface.Pitch, &b.Surface.Size);
        else if (layout == 1) DcnStagingLayout(b.Surface.Width, b.Surface.Height, 4, &b.Surface.Pitch, &b.Surface.Size);
        else DcnStagingLayout(b.Surface.Width, b.Surface.Height, 1, &b.Surface.Pitch, &b.Surface.Size);
        b.Magic = BC250_GDI_PRIVATE_MAGIC; b.Type = type;
        old = OldCreate(&b, bytes ? 48u : 32u, shared, cached, aperture, &oldType, &oldP);
        now = Bc250Lb7aAdmit(&b, bytes ? 48u : 32u, shared, cached, aperture, &gotType, &p);
        compared++;
        CHECK(old == (now == BC250_LB7A_ADMITTED));
        if (old) { CHECK(gotType == oldType && !memcmp(&p, &oldP, sizeof(p))); admitted++; }
        if (gotType == 5 || gotType == 6) CHECK(now == BC250_LB7A_REFUSED);
    }
    CHECK(admitted > 0);
    printf("received blobs: %lu combinations compared, %lu admitted\n", compared, admitted);
    memset(&b, 0, sizeof(b));
    CHECK(Bc250Lb7aAdmit(0, 48, 0, 0, 1, &gotType, &p) == BC250_LB7A_UNREAD);
    CHECK(Bc250Lb7aAdmit(&b, 48, 0, 0, 1, &gotType, &p) == BC250_LB7A_UNREAD);     // no magic
    b.Surface.Magic = BC250_WDDM_ALLOCATION_PRIVATE_MAGIC; b.Surface.Version = 1; b.Surface.Width = 64; b.Surface.Height = 4;
    DcnStagingLayout(64, 4, 4, &b.Surface.Pitch, &b.Surface.Size); b.Surface.Format = FMT_A8R8G8B8;
    b.Magic = BC250_GDI_PRIVATE_MAGIC; b.Type = 2;
    CHECK(Bc250Lb7aAdmit(&b, 31, 0, 0, 1, &gotType, &p) == BC250_LB7A_UNREAD);
    CHECK(Bc250Lb7aAdmit(&b, 47, 0, 0, 1, &gotType, &p) == BC250_LB7A_UNREAD);
    CHECK(Bc250Lb7aAdmit(&b, 48, 0, 0, 0, &gotType, &p) == BC250_LB7A_REFUSED);     // aperture not offered
    CHECK(Bc250Lb7aAdmit(&b, 48, 0, 0, 1, &gotType, &p) == BC250_LB7A_ADMITTED && gotType == 2);
}

// ---- CreateAllocation with injected failures (review 904) ----------------------------------------------------------

#define MAX_ALLOCS 8
// One allocation of the model: its slot (GDI type or BC250_CREATE_NOT_LB7A) and what Admit does with it.
typedef struct { unsigned long Slot; int Step; } MODEL_ALLOC;
typedef struct {
    MODEL_ALLOC Allocs[MAX_ALLOCS];
    int Live[MAX_ALLOCS];       // an object exists for this index
    int ResourceFails;          // resource-object OOM
    int ResourceCalls, Frees, Leaked, DoubleFree;
    unsigned long FreeOrder[MAX_ALLOCS], FreeCount;
} MODEL;

static int ModelAdmit(void* Context, unsigned long Index, unsigned long* Slot)
{
    MODEL* m = (MODEL*)Context;
    *Slot = m->Allocs[Index].Slot;
    if (m->Allocs[Index].Step == BC250_CREATE_STEP_ADMITTED) m->Live[Index] = 1;
    return m->Allocs[Index].Step;
}
static unsigned long ModelSlot(void* Context, unsigned long Index)
{
    MODEL* m = (MODEL*)Context;
    CHECK(m->Live[Index]);
    return m->Allocs[Index].Slot;
}
static void ModelFree(void* Context, unsigned long Index)
{
    MODEL* m = (MODEL*)Context;
    if (!m->Live[Index]) m->DoubleFree++;
    m->Live[Index] = 0;
    m->Frees++;
    m->FreeOrder[m->FreeCount++] = Index;
}
static int ModelResource(void* Context)
{
    MODEL* m = (MODEL*)Context;
    m->ResourceCalls++;
    return !m->ResourceFails;
}
static const BC250_CREATE_OPS g_ModelOps = { ModelAdmit, ModelSlot, ModelFree, ModelResource };

static int RunModel(MODEL* M, BC250_STDALLOC_COUNTERS* C, unsigned long Count)
{
    unsigned long i;
    int outcome = Bc250CreateRun(C, &g_ModelOps, M, Count);
    for (i = 0; i < Count; i++) if (M->Live[i] && outcome != BC250_CREATE_OK) M->Leaked++;
    return outcome;
}

static void CreateRollback(void)
{
    BC250_STDALLOC_COUNTERS c;
    BC250_GDI_MASKS masks;
    MODEL m;
    unsigned long i;

    // Success: every LB7A allocation created, the BC2A one not counted by type, one ok call.
    memset(&c, 0, sizeof(c)); memset(&m, 0, sizeof(m));
    m.Allocs[0].Slot = 1; m.Allocs[1].Slot = BC250_CREATE_NOT_LB7A; m.Allocs[2].Slot = 2;
    CHECK(RunModel(&m, &c, 3) == BC250_CREATE_OK && m.ResourceCalls == 1 && !m.Frees);
    CHECK(c.GdiCreated[1][BC250_CREATE_CREATED] == 1 && c.GdiCreated[2][BC250_CREATE_CREATED] == 1);
    CHECK(c.CreateCalls[BC250_CREATE_OK] == 1);

    // Resource-object OOM after two LB7A types were admitted (904's lost case): both rolled back, call no-memory.
    memset(&c, 0, sizeof(c)); memset(&m, 0, sizeof(m));
    m.Allocs[0].Slot = 1; m.Allocs[1].Slot = 6; m.ResourceFails = 1;
    CHECK(RunModel(&m, &c, 2) == BC250_CREATE_NO_MEMORY);
    CHECK(m.Frees == 2 && !m.Leaked && !m.DoubleFree && m.FreeOrder[0] == 1 && m.FreeOrder[1] == 0);
    CHECK(c.GdiCreated[1][BC250_CREATE_ROLLED_BACK] == 1 && c.GdiCreated[6][BC250_CREATE_ROLLED_BACK] == 1);
    CHECK(!c.GdiCreated[1][BC250_CREATE_CREATED] && !c.GdiCreated[1][BC250_CREATE_REFUSED]);
    CHECK(c.CreateCalls[BC250_CREATE_NO_MEMORY] == 1 && !c.CreateCalls[BC250_CREATE_OK]);
    Bc250GdiMasks(&c, &masks);
    CHECK(masks.CreateRolledBack == 0x042 && !masks.CreateRefused);

    // A single valid allocation, then resource OOM: never 0/0 again.
    memset(&c, 0, sizeof(c)); memset(&m, 0, sizeof(m));
    m.Allocs[0].Slot = 6; m.ResourceFails = 1;
    CHECK(RunModel(&m, &c, 1) == BC250_CREATE_NO_MEMORY && c.GdiCreated[6][BC250_CREATE_ROLLED_BACK] == 1);

    // Multi-allocation rollback: LB7A type 1, BC2A, LB7A type 3 admitted, then a BC2A refusal at index 3.
    memset(&c, 0, sizeof(c)); memset(&m, 0, sizeof(m));
    m.Allocs[0].Slot = 1; m.Allocs[1].Slot = BC250_CREATE_NOT_LB7A; m.Allocs[2].Slot = 3;
    m.Allocs[3].Slot = BC250_CREATE_NOT_LB7A; m.Allocs[3].Step = BC250_CREATE_STEP_REFUSED;
    m.Allocs[4].Slot = 2;
    CHECK(RunModel(&m, &c, 5) == BC250_CREATE_INVALID);
    CHECK(m.Frees == 3 && !m.Leaked && !m.DoubleFree && !m.ResourceCalls);
    CHECK(m.FreeOrder[0] == 2 && m.FreeOrder[1] == 1 && m.FreeOrder[2] == 0);
    CHECK(c.GdiCreated[1][BC250_CREATE_ROLLED_BACK] == 1 && c.GdiCreated[3][BC250_CREATE_ROLLED_BACK] == 1);
    CHECK(!c.GdiCreated[2][0] && !c.GdiCreated[2][1] && !c.GdiCreated[2][2]);  // never reached
    CHECK(c.CreateCalls[BC250_CREATE_INVALID] == 1);
    for (i = 0; i < BC250_GDI_SLOTS; i++) CHECK(!c.GdiCreated[i][BC250_CREATE_REFUSED]);   // a BC2A refusal has no type

    // A BC2A object OOM after an LB7A admission: rolled back, call no-memory.
    memset(&c, 0, sizeof(c)); memset(&m, 0, sizeof(m));
    m.Allocs[0].Slot = 2; m.Allocs[1].Slot = BC250_CREATE_NOT_LB7A; m.Allocs[1].Step = BC250_CREATE_STEP_NO_MEMORY;
    CHECK(RunModel(&m, &c, 2) == BC250_CREATE_NO_MEMORY && m.Frees == 1 && !m.Leaked);
    CHECK(c.GdiCreated[2][BC250_CREATE_ROLLED_BACK] == 1 && c.CreateCalls[BC250_CREATE_NO_MEMORY] == 1);

    // An LB7A refusal after an LB7A admission: the refused one is refused (its own type), the earlier rolled back.
    memset(&c, 0, sizeof(c)); memset(&m, 0, sizeof(m));
    m.Allocs[0].Slot = 1; m.Allocs[1].Slot = 7; m.Allocs[1].Step = BC250_CREATE_STEP_REFUSED;
    CHECK(RunModel(&m, &c, 2) == BC250_CREATE_INVALID && m.Frees == 1);
    CHECK(c.GdiCreated[7][BC250_CREATE_REFUSED] == 1 && c.GdiCreated[1][BC250_CREATE_ROLLED_BACK] == 1);
    CHECK(!c.GdiCreated[7][BC250_CREATE_ROLLED_BACK] && !c.GdiCreated[1][BC250_CREATE_REFUSED]);
    Bc250GdiMasks(&c, &masks);
    CHECK(masks.CreateRefused == 0x080 && masks.CreateRolledBack == 0x002);

    // The first allocation's own object OOM: nothing to roll back.
    memset(&c, 0, sizeof(c)); memset(&m, 0, sizeof(m));
    m.Allocs[0].Slot = 9; m.Allocs[0].Step = BC250_CREATE_STEP_NO_MEMORY;
    CHECK(RunModel(&m, &c, 1) == BC250_CREATE_NO_MEMORY && !m.Frees && c.GdiCreated[9][BC250_CREATE_REFUSED] == 1);

    // Zero allocations: the resource object alone; its OOM is a call outcome with no type.
    memset(&c, 0, sizeof(c)); memset(&m, 0, sizeof(m));
    m.ResourceFails = 1;
    CHECK(RunModel(&m, &c, 0) == BC250_CREATE_NO_MEMORY && m.ResourceCalls == 1 && c.CreateCalls[BC250_CREATE_NO_MEMORY] == 1);

    // No counters (an adapter without the table): the same control flow.
    memset(&m, 0, sizeof(m));
    m.Allocs[0].Slot = 1; m.ResourceFails = 1;
    CHECK(Bc250CreateRun(0, &g_ModelOps, &m, 1) == BC250_CREATE_NO_MEMORY && m.Frees == 1 && !m.Live[0]);

    // Exhaustive: every placement of a failure (refusal, object OOM, resource OOM) over 1..6 allocations of mixed
    // kinds. Invariants: no leak, no double free, reverse order, and per LB7A allocation exactly one outcome.
    {
        unsigned long count, fail, kind, done = 0;
        for (count = 0; count <= 6; count++) for (fail = 0; fail <= count; fail++) for (kind = 0; kind < 3; kind++) {
            unsigned long admittedLb7a = 0, lb7a = 0, total = 0, s;
            int outcome;
            if (fail == count && kind != 2) continue;      // past the end only the resource object can fail
            memset(&c, 0, sizeof(c)); memset(&m, 0, sizeof(m));
            for (i = 0; i < count; i++) m.Allocs[i].Slot = (i % 3 == 1) ? BC250_CREATE_NOT_LB7A : i % 9;
            if (fail < count) m.Allocs[fail].Step = kind == 0 ? BC250_CREATE_STEP_REFUSED : BC250_CREATE_STEP_NO_MEMORY;
            else m.ResourceFails = 1;
            for (i = 0; i < count && i < fail; i++) if (m.Allocs[i].Slot != BC250_CREATE_NOT_LB7A) admittedLb7a++;
            for (i = 0; i <= fail && i < count; i++) if (m.Allocs[i].Slot != BC250_CREATE_NOT_LB7A) lb7a++;
            outcome = RunModel(&m, &c, count);
            CHECK(outcome != BC250_CREATE_OK && !m.Leaked && !m.DoubleFree && m.Frees == (int)(fail < count ? fail : count));
            for (i = 1; i < m.FreeCount; i++) CHECK(m.FreeOrder[i] < m.FreeOrder[i - 1]);
            for (s = 0; s < BC250_GDI_SLOTS; s++) total += c.GdiCreated[s][0] + c.GdiCreated[s][1] + c.GdiCreated[s][2];
            CHECK(total == lb7a);
            for (s = 0, i = 0; s < BC250_GDI_SLOTS; s++) i += c.GdiCreated[s][BC250_CREATE_ROLLED_BACK];
            CHECK(i == admittedLb7a);
            CHECK(c.CreateCalls[outcome] == 1);
            done++;
        }
        printf("create rollback: %lu injected failures\n", done);
    }
}

// BD-292: the capability needs the gate, the kernels and the GPU desktop route; the record says why it is off.
// BD-296: and the router's kill switch off.
static void GdiHwAccelRoute(void)
{
    int gate, kernels, gpu, kill, capability;
    unsigned long feature;
    for (gate = 0; gate < 2; gate++)
        for (kernels = 0; kernels < 2; kernels++)
            for (gpu = 0; gpu < 2; gpu++)
                for (kill = 0; kill < 2; kill++) {
                    const int route = gpu && !kill;
                    capability = -1;
                    feature = Bc250GdiHwAccelFeature(gate, kernels, gpu, kill, &capability);
                    CHECK(capability == (gate && kernels && route));
                    CHECK(feature == (capability ? BC250_GDI_FEATURE_ON :
                                      kernels && route ? BC250_GDI_FEATURE_OFF_BY_SWITCH :
                                      BC250_GDI_FEATURE_IMPOSSIBLE));
                }
    // The case of BD-292: switch on, kernels in the image, CPU desktop route.
    feature = Bc250GdiHwAccelFeature(1, 1, 0, 0, &capability);
    CHECK(!capability && feature == BC250_GDI_FEATURE_IMPOSSIBLE);
    // The case of BD-296: both KMD desktop switches on, but DwmForceCpu on.
    feature = Bc250GdiHwAccelFeature(1, 1, 1, 1, &capability);
    CHECK(!capability && feature == BC250_GDI_FEATURE_IMPOSSIBLE);
    // The release before BD-296 for the same start: kill switch not read, capability 1.
    feature = Bc250GdiHwAccelFeature(1, 1, 1, 0, &capability);
    CHECK(capability && feature == BC250_GDI_FEATURE_ON);
    // Multi-GPU guard: precompiled GDI compute kernels target GC 10.1.3 only (non-GC-10.1.3 uses SW GDI).
    CHECK(Bc250GdiKernelsSupportedForGc(BC250_IP_VERSION(10, 1, 3)) == 1);
    CHECK(Bc250GdiKernelsSupportedForGc(BC250_IP_VERSION(11, 0, 1)) == 0);
    CHECK(Bc250GdiKernelsSupportedForGc(BC250_IP_VERSION(10, 1, 0)) == 0);
    CHECK(Bc250GdiKernelsSupportedForGc(0x000A0103u) == 0);
    CHECK(Bc250GdiKernelsSupportedForGc(BC250_IP_VERSION_FULL(10, 1, 3, 0, 1)) == 0);
    CHECK(Bc250GdiKernelsSupportedForGc(0u) == 0);
    feature = Bc250GdiHwAccelFeature(1, Bc250GdiKernelsSupportedForGc(BC250_IP_VERSION(11, 0, 1)), 1, 0, &capability);
    CHECK(!capability && feature == BC250_GDI_FEATURE_IMPOSSIBLE);
}

// BD-296: the kill switch from one read, with the router's rules.
static void KillSwitchRead(void)
{
    CHECK(Bc250DesktopKillSwitch(BC250_KILL_SWITCH_READ_VALUE, 1) == 1);
    CHECK(Bc250DesktopKillSwitch(BC250_KILL_SWITCH_READ_VALUE, 0xffffffffu) == 1);
    CHECK(Bc250DesktopKillSwitch(BC250_KILL_SWITCH_READ_VALUE, 0) == 0);
    CHECK(Bc250DesktopKillSwitch(BC250_KILL_SWITCH_READ_ABSENT, 1) == 0);
    CHECK(Bc250DesktopKillSwitch(BC250_KILL_SWITCH_READ_OTHER_TYPE, 0) == 1);
    CHECK(Bc250DesktopKillSwitch(BC250_KILL_SWITCH_READ_FAILED, 1) == 0);
    CHECK(Bc250DesktopKillSwitch(99, 1) == 0);
}

// BD-223: the DXVK compositor switch read and the desktop MPO admission gate.
static void DesktopMpoPolicy(void)
{
    int gpu, kill, dxvk;
    CHECK(Bc250DesktopDxvkAdmitted(BC250_KILL_SWITCH_READ_ABSENT, 0) == 1);
    CHECK(Bc250DesktopDxvkAdmitted(BC250_KILL_SWITCH_READ_ABSENT, 1) == 1);
    CHECK(Bc250DesktopDxvkAdmitted(BC250_KILL_SWITCH_READ_VALUE, 1) == 1);
    CHECK(Bc250DesktopDxvkAdmitted(BC250_KILL_SWITCH_READ_VALUE, 2) == 1);
    CHECK(Bc250DesktopDxvkAdmitted(BC250_KILL_SWITCH_READ_VALUE, 0xffffffffu) == 1);
    CHECK(Bc250DesktopDxvkAdmitted(BC250_KILL_SWITCH_READ_VALUE, 0) == 0);
    CHECK(Bc250DesktopDxvkAdmitted(BC250_KILL_SWITCH_READ_OTHER_TYPE, 1) == 0);
    CHECK(Bc250DesktopDxvkAdmitted(BC250_KILL_SWITCH_READ_OTHER_TYPE, 0) == 0);
    CHECK(Bc250DesktopDxvkAdmitted(BC250_KILL_SWITCH_READ_FAILED, 1) == 0);
    CHECK(Bc250DesktopDxvkAdmitted(99, 1) == 0);
    for (gpu = 0; gpu < 2; gpu++)
        for (kill = 0; kill < 2; kill++)
            for (dxvk = 0; dxvk < 2; dxvk++)
                CHECK(Bc250DesktopMpoAdmitted(gpu, kill, dxvk) == (gpu && !kill && dxvk));
}
// BD-296 part (b): the compositor report of the router (escape 39) and the placement it gives standard textures.
static void CompositorReport(int Mutation)
{
    // S-1-5-90-0-1, the Window Manager account of session 1, in its binary form: revision 1, three
    // sub-authorities, authority 5, then 90, 0 and the session number (little-endian dwords), 20 bytes.
    unsigned char dwm[20] = {1, 3, 0, 0, 0, 0, 0, 5, 90, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0};
    unsigned char sid[24];
    BC250_GDI_ALLOCATION_POLICY p, before, staging;
    unsigned long type, route;
    int cpu, aperture, i;
    CHECK(Bc250CompositorAccount(dwm, 20));
    CHECK(!Bc250CompositorAccount(dwm, 19));
    CHECK(!Bc250CompositorAccount(NULL, 20));
    for (i = 0; i < 16; i++) {
        memcpy(sid, dwm, sizeof(dwm));
        sid[i] ^= 0x01u;
        CHECK(!Bc250CompositorAccount(sid, 20)); // every changed byte before the session is another account
    }
    for (i = 0; i < 4; i++) {
        memcpy(sid, dwm, sizeof(dwm));
        sid[16 + i] = 0x7fu;
        CHECK(Bc250CompositorAccount(sid, 20)); // every session number is the account of that session
    }
    // S-1-5-18 (SYSTEM) and S-1-5-32-544 (Administrators) are refused.
    { unsigned char sys[12] = {1, 1, 0, 0, 0, 0, 0, 5, 18, 0, 0, 0}; CHECK(!Bc250CompositorAccount(sys, 12)); }
    { unsigned char adm[16] = {1, 2, 0, 0, 0, 0, 0, 5, 32, 0, 0, 0, 0x20, 2, 0, 0};
      CHECK(!Bc250CompositorAccount(adm, 16)); }
    // A Window Manager SID with four sub-authorities is not the account dwm.exe runs as.
    memcpy(sid, dwm, sizeof(dwm)); sid[1] = 4; sid[20] = sid[21] = sid[22] = sid[23] = 0;
    CHECK(!Bc250CompositorAccount(sid, 24));

    for (route = 0; route < 8; route++) {
        CHECK(Bc250CompositorRouteValid(route) == (route >= 1 && route <= 4));
        CHECK(Bc250CompositorRouteCpu(route) == (route >= 2 && route <= 4));
    }
    CHECK(!Bc250CompositorRouteValid(0xffffffffu) && !Bc250CompositorRouteCpu(0xffffffffu));

    // Placement: only a standard texture moves, only with the CPU compositor and the aperture.
    CHECK(WddmGdiAllocationPolicy(2, 0, 0, &staging));
    for (type = 0; type <= 4; type++)
        for (cpu = 0; cpu <= 1; cpu++)
            for (aperture = 0; aperture <= 1; aperture++) {
                int admitted = WddmGdiAllocationPolicy(type, 0, 0, &before);
                int moved;
                if (!admitted) continue;
                p = before;
                moved = Bc250GdiCompositorPlacement(type, Mutation ? 1 : cpu, aperture, &p);
                CHECK(moved == (type == 1 && cpu && aperture));
                if (moved) {
                    CHECK(!memcmp(&p, &staging, sizeof(p)));
                    CHECK(p.CpuVisible && p.Aperture && p.Cached); // the CPU UMD can map it in place
                } else {
                    CHECK(!memcmp(&p, &before, sizeof(p))); // every other case keeps its admitted placement
                }
            }
    CHECK(!Bc250GdiCompositorPlacement(1, 1, 1, NULL));
}
// The route words of the escape are the words of the session record (bc250_desktop_route.h; the router checks the
// same equality at compile time against that header), and the range of Bc250CompositorRouteValid is these words.
// The ABI: 80 bytes, command 39 in the one namespace (escape_commands.h).
typedef char compositor_words_check[(BC250_COMPOSITOR_ROUTE_GPU == BC250_COMPOSITOR_ROUTE_WORD_FIRST &&
    BC250_COMPOSITOR_ROUTE_KILL_SWITCH == 2u && BC250_COMPOSITOR_ROUTE_SWITCHES_OFF == 3u &&
    BC250_COMPOSITOR_ROUTE_FALLBACK == BC250_COMPOSITOR_ROUTE_WORD_LAST &&
    sizeof(BC250_ESCAPE_DESKTOP_COMPOSITOR) == 80 && BC250_ESCAPE_SET_DESKTOP_COMPOSITOR == 39u &&
    BC250_DESKTOP_COMPOSITOR_ABI == 1u) ? 1 : -1];

// The record values are the ones the control app reads (DriverFeatures.cs: 1 on, 2 off by the switch).
typedef char gdi_feature_values_check[(BC250_GDI_FEATURE_ON == 1ul && BC250_GDI_FEATURE_OFF_BY_SWITCH == 2ul &&
                                       BC250_GDI_FEATURE_IMPOSSIBLE == 0ul) ? 1 : -1];

static void Masks(void)
{
    BC250_STDALLOC_COUNTERS c;
    BC250_GDI_MASKS m;
    int i;
    memset(&c, 0, sizeof(c));
    Bc250GdiMasks(&c, &m);
    CHECK(!m.Requested && !m.Refused && !m.CreateRefused && !m.CreateRolledBack && !m.OpenRefused);
    c.GdiRequests[1][0] = 2; c.GdiAnswers[1][BC250_STDALLOC_OK] = 2;
    c.GdiRequests[6][1] = 1; c.GdiAnswers[6][BC250_STDALLOC_TYPE] = 1;
    c.GdiRequests[9][0] = 1; c.GdiAnswers[9][BC250_STDALLOC_INPUT] = 1;
    c.GdiCreated[2][0] = 1; c.GdiCreated[7][1] = 1; c.GdiCreated[3][2] = 1; c.GdiOpened[0][1] = 3;
    Bc250GdiMasks(&c, &m);
    CHECK(m.Requested == 0x242 && m.Refused == 0x240 && m.CreateRefused == 0x080 && m.CreateRolledBack == 0x008 &&
          m.OpenRefused == 0x001);
    for (i = 0; i < BC250_STDALLOC_STATUSES; i++) CHECK(g_Bc250StdAllocStatusNames[i] != 0);
}

// The size query must not change the union (d3dkmddi.md:32953): no pitch is published without a buffer.
static void SizeQueryLeavesUnion(void)
{
    unsigned long kind;
    for (kind = 1; kind <= 4; kind++) {
        BC250_STDALLOC_REQUEST r;
        BC250_STDALLOC_ANSWER a;
        memset(&r, 0, sizeof(r));
        r.Kind = kind; r.Described = 1; r.Width = 33; r.Height = 7; r.Format = FMT_A8R8G8B8; r.GdiType = kind == 4 ? 1 : 0;
        CHECK(Bc250StdAllocDecide(&r, &a) == BC250_STDALLOC_OK && !a.PublishPitch);
        CHECK(a.PrivateBytes == (kind == 4 ? 48ul : 32ul));
        r.Fill = 1; r.Bytes = a.PrivateBytes;
        CHECK(Bc250StdAllocDecide(&r, &a) == BC250_STDALLOC_OK);
        CHECK(a.PublishPitch == (kind != 1));       // the shared primary's union has no output pitch
        r.Bytes = a.PrivateBytes - 1;
        CHECK(Bc250StdAllocDecide(&r, &a) == BC250_STDALLOC_BUFFER && !a.PublishPitch);
    }
}

// Odd widths and heights: each type's own rounding, never the other's.
static void OddShapes(void)
{
    BC250_STDALLOC_REQUEST r;
    BC250_STDALLOC_ANSWER a;
    r = Gdi(1, 33, 7, FMT_A8R8G8B8, 1);     // shared texture: 256-byte pitch, four-row padding
    CHECK(Bc250StdAllocDecide(&r, &a) == BC250_STDALLOC_OK && a.Surface.Pitch == 256 && a.Surface.Size == 256 * 8);
    CHECK(a.Surface.Width == 33 && a.Surface.Height == 7);
    r = Gdi(2, 33, 7, FMT_A8, 1);           // CPU-visible staging at 1 byte a pixel: 4-byte rows, no row padding
    CHECK(Bc250StdAllocDecide(&r, &a) == BC250_STDALLOC_OK && a.Surface.Pitch == 36 && a.Surface.Size == 36 * 7);
    r = Gdi(3, 1, 1, FMT_A8R8G8B8, 1);
    CHECK(Bc250StdAllocDecide(&r, &a) == BC250_STDALLOC_OK && a.Surface.Pitch == 4 && a.Surface.Size == 4);
    r = Gdi(4, 257, 1, FMT_A8, 1);          // lookup table, A8 only
    CHECK(Bc250StdAllocDecide(&r, &a) == BC250_STDALLOC_OK && a.Surface.Pitch == 260 && a.Surface.Size == 260);
    r = Gdi(1, 0, 7, FMT_A8R8G8B8, 1);
    CHECK(Bc250StdAllocDecide(&r, &a) == BC250_STDALLOC_GEOMETRY);
    r = Gdi(1, 33, 0, FMT_A8R8G8B8, 1);
    CHECK(Bc250StdAllocDecide(&r, &a) == BC250_STDALLOC_GEOMETRY);
    memset(&r, 0, sizeof(r));
    r.Kind = BC250_STDALLOC_PRIMARY; r.Described = 1; r.Width = 33; r.Height = 7; r.Format = FMT_X8R8G8B8;
    CHECK(Bc250StdAllocDecide(&r, &a) == BC250_STDALLOC_OK && a.Surface.Pitch == 256 && a.Surface.Size == 256 * 7);
    r.Kind = BC250_STDALLOC_STAGING; r.Format = 0;  // staging is always A8R8G8B8, whatever arrives
    CHECK(Bc250StdAllocDecide(&r, &a) == BC250_STDALLOC_OK && a.Surface.Pitch == 132 && a.Surface.Format == FMT_A8R8G8B8);
}

// M15.14: the placement of a surface asked to be scanned out. The three bits the driver used to set by
// hand are here with the fourth one that must move with them, because AccessedPhysically is derived
// from Aperture and the display core reads this surface by physical address with no page walk. Every
// type-0 shape the shells can produce ends in the same four values.
static void ScanoutPlacement(void)
{
    static const int shared[] = { 0, 1 }, cached[] = { 0, 1 };
    BC250_GDI_ALLOCATION_POLICY p;
    unsigned i, j;
    for (i = 0; i < 2; i++) for (j = 0; j < 2; j++) {
        CHECK(WddmGdiAllocationPolicy(0, shared[i], cached[j], &p));
        // What the record's shared bit asks for on its own: the aperture, and with it no physical
        // contract at all. This is the state the scan-out override has to leave behind.
        CHECK(p.Aperture == (shared[i] != 0) && p.AccessedPhysically == (shared[i] == 0));
        WddmGdiScanoutPolicy(&p);
        CHECK(!p.Aperture && !p.CpuVisible && !p.Cached && p.AccessedPhysically);
    }
    // Idempotent, and a NULL policy is no crash and no write.
    CHECK(WddmGdiAllocationPolicy(0, 1, 1, &p));
    WddmGdiScanoutPolicy(&p); WddmGdiScanoutPolicy(&p);
    CHECK(!p.Aperture && !p.CpuVisible && !p.Cached && p.AccessedPhysically);
    WddmGdiScanoutPolicy(NULL);
    CHECK(!p.Aperture && p.AccessedPhysically);
}

// The type-0 placement of CreateAllocation at 0.7.208.1, transcribed from wddm.c: Bc250Lb7aAdmit computed
// the policy from the three bits WddmSurfaceResourcePolicy had parsed out of the resource record at DDI
// entry, and the per-allocation loop then applied WddmGdiScanoutPolicy when the record asked for scan-out.
// 0.7.209.1 replaces those lines with WddmGdiRecordPolicy, which the compositor's user-mode driver calls
// as well, so this is the oracle for the claim that nothing moved.
static int OldRecordPolicy(const void* Record, unsigned int Bytes, BC250_GDI_ALLOCATION_POLICY* P)
{
    int shared = 0, cached = 0;
    if (!Bc250SurfaceResourcePolicy(Record, Bytes, &shared, &cached)) return 0;
    if (!WddmGdiAllocationPolicy(0, shared, cached, P)) return 0;
    if (Bc250SurfaceResourceScanout(Record, Bytes)) WddmGdiScanoutPolicy(P);
    return 1;
}

// A record of this test's own making. Words, so that a shape the parser must refuse can be built at all.
static unsigned int Record(unsigned long* W, unsigned long Version, unsigned long Shared, unsigned long Access,
    unsigned int Bytes)
{
    memset(W, 0, sizeof(BC250_SURFACE_RESOURCE_PRIVATE));
    W[0] = BC250_SURFACE_RESOURCE_MAGIC; W[1] = Version; W[2] = Shared; W[3] = Access;
    return Bytes;
}

// M15.14 increment 2: the one derivation that the kernel driver places an allocation with and the
// compositor's user-mode driver asks about, and the two questions that are not the same question.
// Nothing covered any of this before: the gate's own "same as before" numbers cannot move, because the
// old lines and the new function read the same record through the same parser.
static void RecordDerivation(void)
{
    unsigned long w[sizeof(BC250_SURFACE_RESOURCE_PRIVATE) / sizeof(unsigned long)];
    BC250_SURFACE_RESOURCE_PRIVATE built;
    BC250_GDI_ALLOCATION_POLICY p, old;
    unsigned long version, access;
    unsigned int bytes;
    const unsigned int v1 = 3 * (unsigned int)sizeof(unsigned long);
    const unsigned int v2 = 4 * (unsigned int)sizeof(unsigned long);
    const unsigned int v3 = (unsigned int)sizeof(BC250_SURFACE_RESOURCE_PRIVATE);

    // (a) No record at all. The kernel driver must still place a plain type-0 VRAM surface, because that
    // is what every standard allocation is, so the derivation succeeds and WddmGdiScannable says yes.
    // This is the shape that makes the derivation fail-safe for the placement and fail-open for the
    // compositor's question, which is why the two questions have two functions.
    CHECK(WddmGdiRecordPolicy(NULL, 0, &p) && !p.Aperture && p.AccessedPhysically && p.CpuVisible);
    CHECK(WddmGdiScannable(&p));
    CHECK(!WddmGdiRecordScannable(NULL, 0));
    CHECK(WddmGdiPolicyBits(&p) == (1ul | 8ul | 16ul));     // CpuVisible, AccessedPhysically, scannable
    // A blob with no E26R magic is the same case: a legacy type-0 surface, placed, not scannable to a
    // user-mode caller that could not read a record.
    memset(w, 0, sizeof(w));
    CHECK(WddmGdiRecordPolicy(w, v3, &p) && WddmGdiScannable(&p));
    CHECK(!WddmGdiRecordScannable(w, v3));
    CHECK(Bc250SurfaceResourceIntent(w, v3, &version, &access) && !version && !access);

    // (b) v1, the shape the D3D12 shell writes for a plain primary: shared, no access word, so it can
    // never ask for scan-out. Shared puts it in the aperture, which the display core cannot read.
    bytes = Record(w, 1, 1, 0, v1);
    CHECK(WddmGdiRecordPolicy(w, bytes, &p) && p.Aperture && !p.AccessedPhysically);
    CHECK(!WddmGdiScannable(&p) && !WddmGdiRecordScannable(w, bytes));
    CHECK(Bc250SurfaceResourceIntent(w, bytes, &version, &access) && version == 1 && !access);
    CHECK(OldRecordPolicy(w, bytes, &old) && !memcmp(&p, &old, sizeof(p)));
    bytes = Record(w, 1, 0, 0, v1);     // not shared: VRAM, physical, and the display core can read it
    CHECK(WddmGdiRecordPolicy(w, bytes, &p) && WddmGdiScannable(&p));
    CHECK(!WddmGdiRecordScannable(w, bytes));   // but it never asked, so no shell may flip it
    CHECK(OldRecordPolicy(w, bytes, &old) && !memcmp(&p, &old, sizeof(p)));

    // (c) v2: PRIMARY, and PRIMARY|CPU_READ, which is the composed primary of M14.1. Cached CPU backing
    // is what PRIMARY excludes, so a primary never becomes Cached whatever the access word says.
    bytes = Record(w, 2, 1, BC250_SURFACE_RESOURCE_PRIMARY, v2);
    CHECK(WddmGdiRecordPolicy(w, bytes, &p) && p.Aperture && !p.Cached && !WddmGdiScannable(&p));
    CHECK(!WddmGdiRecordScannable(w, bytes));
    CHECK(Bc250SurfaceResourceIntent(w, bytes, &version, &access) &&
          version == 2 && access == BC250_SURFACE_RESOURCE_PRIMARY);
    CHECK(OldRecordPolicy(w, bytes, &old) && !memcmp(&p, &old, sizeof(p)));
    bytes = Record(w, 2, 1, BC250_SURFACE_RESOURCE_CPU_READ, v2);
    CHECK(WddmGdiRecordPolicy(w, bytes, &p) && p.Aperture && p.Cached && !WddmGdiScannable(&p));
    CHECK(OldRecordPolicy(w, bytes, &old) && !memcmp(&p, &old, sizeof(p)));
    // v2 cannot carry SCANOUT: only a v3 record of the full size is a scan-out record, and the parser
    // refuses the bit at any other version by refusing the record.
    bytes = Record(w, 2, 1, BC250_SURFACE_RESOURCE_PRIMARY | BC250_SURFACE_RESOURCE_SCANOUT, v2);
    CHECK(WddmGdiRecordPolicy(w, bytes, &p) && !p.Aperture && p.AccessedPhysically);
    CHECK(WddmGdiRecordScannable(w, bytes) == 0);    // v2 is not the opener's shape
    CHECK(OldRecordPolicy(w, bytes, &old) && !memcmp(&p, &old, sizeof(p)));

    // (d) v3 with the scan-out bits: the one shape a flip can ever come from. All four placement bits
    // move together, and this is the only input for which WddmGdiRecordScannable says yes.
    bytes = Record(w, BC250_SURFACE_RESOURCE_TEXTURE_VERSION, 1,
                   BC250_SURFACE_RESOURCE_PRIMARY | BC250_SURFACE_RESOURCE_SCANOUT, v3);
    CHECK(WddmGdiRecordPolicy(w, bytes, &p));
    CHECK(!p.Aperture && !p.CpuVisible && !p.Cached && p.AccessedPhysically);
    CHECK(WddmGdiScannable(&p) && WddmGdiRecordScannable(w, bytes));
    CHECK(WddmGdiPolicyBits(&p) == (8ul | 16ul));
    CHECK(Bc250SurfaceResourceIntent(w, bytes, &version, &access) &&
          version == BC250_SURFACE_RESOURCE_TEXTURE_VERSION &&
          access == (BC250_SURFACE_RESOURCE_PRIMARY | BC250_SURFACE_RESOURCE_SCANOUT));
    CHECK(OldRecordPolicy(w, bytes, &old) && !memcmp(&p, &old, sizeof(p)));
    // A v3 record of the right size that did not ask is placed by its shared bit like any other, and no
    // shell may flip it.
    bytes = Record(w, BC250_SURFACE_RESOURCE_TEXTURE_VERSION, 1, BC250_SURFACE_RESOURCE_PRIMARY, v3);
    CHECK(WddmGdiRecordPolicy(w, bytes, &p) && p.Aperture && !WddmGdiScannable(&p));
    CHECK(!WddmGdiRecordScannable(w, bytes));
    CHECK(OldRecordPolicy(w, bytes, &old) && !memcmp(&p, &old, sizeof(p)));
    // A v3 record at the wrong size is refused outright, and the user-mode question says no without
    // needing the parser's answer at all.
    (void)Record(w, BC250_SURFACE_RESOURCE_TEXTURE_VERSION, 1,
                 BC250_SURFACE_RESOURCE_PRIMARY | BC250_SURFACE_RESOURCE_SCANOUT, v2);
    CHECK(!WddmGdiRecordPolicy(w, v2, &p) && !OldRecordPolicy(w, v2, &old));
    CHECK(!WddmGdiRecordScannable(w, v2));
    CHECK(!Bc250SurfaceResourceIntent(w, v2, &version, &access) && !version && !access);

    // (d2) BD-223 step R3: a displayable surface with no primary descriptor (a windowed flip-model chain)
    // asks with SCANOUT | DISPLAYABLE in place of PRIMARY. It gets the same placement as a scan-out primary,
    // the compositor's side reads it as scannable. A kernel driver before R3 refuses the bit as outside its
    // access mask, which is why a shell writes it only when the trailer advertises BC250_SCANOUT_CAPS_DISPLAYABLE.
    bytes = Record(w, BC250_SURFACE_RESOURCE_TEXTURE_VERSION, 1,
                   BC250_SURFACE_RESOURCE_SCANOUT | BC250_SURFACE_RESOURCE_DISPLAYABLE, v3);
    CHECK(WddmGdiRecordPolicy(w, bytes, &p));
    CHECK(!p.Aperture && !p.CpuVisible && !p.Cached && p.AccessedPhysically);
    CHECK(WddmGdiScannable(&p) && WddmGdiRecordScannable(w, bytes));
    CHECK(WddmGdiPolicyBits(&p) == (8ul | 16ul));
    CHECK(Bc250SurfaceResourceScanout(w, bytes));
    CHECK(Bc250SurfaceResourceIntent(w, bytes, &version, &access) &&
          version == BC250_SURFACE_RESOURCE_TEXTURE_VERSION &&
          access == (BC250_SURFACE_RESOURCE_SCANOUT | BC250_SURFACE_RESOURCE_DISPLAYABLE));
    CHECK(OldRecordPolicy(w, bytes, &old) && !memcmp(&p, &old, sizeof(p)));
    {
        typedef char access_mask[BC250_SURFACE_RESOURCE_ACCESS_MASK == 0x37ul ? 1 : -1];
        (void)sizeof(access_mask);
    }
    // DISPLAYABLE says why a surface without PRIMARY may ask, so it is valid only next to SCANOUT, never next
    // to PRIMARY or CPU_READ, and only in v3.
    CHECK(!WddmGdiRecordPolicy(w, Record(w, BC250_SURFACE_RESOURCE_TEXTURE_VERSION, 1,
        BC250_SURFACE_RESOURCE_DISPLAYABLE, v3), &p));                       // no SCANOUT
    CHECK(!WddmGdiRecordPolicy(w, Record(w, BC250_SURFACE_RESOURCE_TEXTURE_VERSION, 1,
        BC250_SURFACE_RESOURCE_PRIMARY | BC250_SURFACE_RESOURCE_SCANOUT | BC250_SURFACE_RESOURCE_DISPLAYABLE,
        v3), &p));                                                          // a primary is not displayable
    CHECK(!WddmGdiRecordPolicy(w, Record(w, BC250_SURFACE_RESOURCE_TEXTURE_VERSION, 1,
        BC250_SURFACE_RESOURCE_SCANOUT | BC250_SURFACE_RESOURCE_DISPLAYABLE | BC250_SURFACE_RESOURCE_CPU_READ,
        v3), &p));                                                          // a cached reader of a plane
    CHECK(!WddmGdiRecordPolicy(w, Record(w, 2, 1,
        BC250_SURFACE_RESOURCE_SCANOUT | BC250_SURFACE_RESOURCE_DISPLAYABLE, v2), &p));   // v2
    CHECK(!WddmGdiRecordPolicy(w, Record(w, 2, 1, BC250_SURFACE_RESOURCE_DISPLAYABLE, v2), &p));
    CHECK(!WddmGdiRecordPolicy(w, Record(w, BC250_SURFACE_RESOURCE_TEXTURE_VERSION, 1,
        BC250_SURFACE_RESOURCE_SCANOUT | 0x20ul, v3), &p));                  // outside the access mask
    CHECK(!WddmGdiRecordScannable(w, Record(w, BC250_SURFACE_RESOURCE_TEXTURE_VERSION, 1,
        BC250_SURFACE_RESOURCE_DISPLAYABLE, v3)));

    // (e) The shapes the parser must refuse, each for its own reason. A refused record means the DDI
    // fails before any allocation object exists; a placement is never derived from one.
    CHECK(!WddmGdiRecordPolicy(w, Record(w, 1, 1, 0, v2), &p));              // v1 at 16 bytes
    CHECK(!WddmGdiRecordPolicy(w, Record(w, 2, 1, 0, v1), &p));              // v2 at 12 bytes
    CHECK(!WddmGdiRecordPolicy(w, Record(w, 4, 1, 0, v2), &p));              // no such version
    CHECK(!WddmGdiRecordPolicy(w, Record(w, 2, 2, 0, v2), &p));              // shared is a bit
    CHECK(!WddmGdiRecordPolicy(w, Record(w, 2, 1, 0x8ul, v2), &p));          // outside the access mask
    CHECK(!WddmGdiRecordPolicy(w, Record(w, 2, 1, BC250_SURFACE_RESOURCE_SCANOUT, v2), &p));  // no PRIMARY
    CHECK(!WddmGdiRecordPolicy(w, Record(w, BC250_SURFACE_RESOURCE_TEXTURE_VERSION, 1,
        BC250_SURFACE_RESOURCE_PRIMARY | BC250_SURFACE_RESOURCE_SCANOUT | BC250_SURFACE_RESOURCE_CPU_READ,
        v3), &p));                                                          // a cached reader of a plane

    // (f) The one shared builder of a scan-out record (driver/contract/bc250_scanout_record.h) against the
    // rule its only consumer applies. This case is what closes the producer against the opener with no lab
    // trial: the compositor's D3D11 opener takes 64 bytes of E26R v3 and validates every field, so a
    // builder that drifts from it makes the surface unopenable and no flip possible.
    Bc250ScanoutRecordInit(&built, 1920, 1200, 87ul /* DXGI_FORMAT_B8G8R8A8_UNORM */);
    CHECK(sizeof(built) == 64 && built.Magic == BC250_SURFACE_RESOURCE_MAGIC);
    CHECK(built.Version == BC250_SURFACE_RESOURCE_TEXTURE_VERSION && built.Shared == 1);
    CHECK(built.Access == (BC250_SURFACE_RESOURCE_PRIMARY | BC250_SURFACE_RESOURCE_SCANOUT));
    CHECK(built.Width == 1920 && built.Height == 1200 && built.Format == 87ul);
    CHECK(built.MipLevels == 1 && built.ArraySize == 1 && built.SampleCount == 1 && !built.SampleQuality);
    CHECK(built.Usage == BC250_SCANOUT_RECORD_USAGE && built.BindFlags == BC250_SCANOUT_RECORD_BIND);
    CHECK(!built.CpuAccessFlags && !built.MiscFlags && built.TextureLayout == BC250_SCANOUT_RECORD_LAYOUT);
    CHECK(WddmGdiRecordScannable(&built, (unsigned int)sizeof(built)));
    CHECK(WddmGdiRecordPolicy(&built, (unsigned int)sizeof(built), &p) && WddmGdiScannable(&p));
    CHECK(Bc250SurfaceResourceScanout(&built, (unsigned int)sizeof(built)));
    CHECK(Bc250SurfaceResourceIntent(&built, (unsigned int)sizeof(built), &version, &access) &&
          version == BC250_SURFACE_RESOURCE_TEXTURE_VERSION &&
          access == (BC250_SURFACE_RESOURCE_PRIMARY | BC250_SURFACE_RESOURCE_SCANOUT));
    // The builder writes nothing through a null pointer, and the one field the opener does not derive
    // from the image is the one it insists on: BindFlags inside RENDER_TARGET|SHADER_RESOURCE.
    Bc250ScanoutRecordInit(NULL, 1, 1, 0);
    CHECK((built.BindFlags & ~(0x20ul | 0x8ul | 0x80ul)) == 0);

    // (g) The two sides of a DirectFlip pair, which are not symmetric (0.7.209.1). The compositor's own
    // front buffer is a record it wrote itself: not shared, never asking for scan-out, and already placed
    // where the display core reads it - that is what WddmGdiCreatedScannable answers. The application's
    // buffer in the compositor's device is an opened shared record, and there the SCANOUT bit is the whole
    // question - WddmGdiRecordScannable. A rule that asked WddmGdiRecordScannable of both sides would
    // refuse every pair the OS can pass, because no compositor primary ever sets the bit.
    bytes = Record(w, BC250_SURFACE_RESOURCE_TEXTURE_VERSION, 0, BC250_SURFACE_RESOURCE_PRIMARY, v3);
    CHECK(WddmGdiCreatedScannable(w, bytes));           // the compositor's own primary: readable as created
    CHECK(!WddmGdiRecordScannable(w, bytes));           // and it never asked, which is not a refusal here
    bytes = Record(w, BC250_SURFACE_RESOURCE_TEXTURE_VERSION, 1, BC250_SURFACE_RESOURCE_PRIMARY, v3);
    CHECK(!WddmGdiCreatedScannable(w, bytes));          // shared and not asking: the aperture, unreadable
    bytes = Record(w, BC250_SURFACE_RESOURCE_TEXTURE_VERSION, 1,
                   BC250_SURFACE_RESOURCE_PRIMARY | BC250_SURFACE_RESOURCE_SCANOUT, v3);
    CHECK(WddmGdiCreatedScannable(w, bytes) && WddmGdiRecordScannable(w, bytes));
    // Both refuse every record they could not read, which is what keeps the user-mode answer fail-safe.
    CHECK(!WddmGdiCreatedScannable(NULL, 0) && !WddmGdiCreatedScannable(w, v2));
    memset(w, 0, sizeof(w));
    CHECK(!WddmGdiCreatedScannable(w, v3) && !WddmGdiRecordScannable(w, v3));
    CHECK(WddmGdiCreatedScannable(&built, (unsigned int)sizeof(built)));

    // (h) NULL outputs are refused rather than written through.
    CHECK(!WddmGdiRecordPolicy(w, v3, NULL));
    CHECK(!WddmGdiScannable(NULL) && WddmGdiPolicyBits(NULL) == 0);
    CHECK(!Bc250SurfaceResourceIntent(w, v3, NULL, &access));
    CHECK(!Bc250SurfaceResourceIntent(w, v3, &version, NULL));
}

// Follow the standard-allocation answer through the real resource parser and allocation admission.
// A shadow can be CPU-read and blitted, but must never become a scan-out primary. The old OS answer,
// the primary, and all other standard kinds retain their exact private-data sizes and placement.
// BD-156: on the GPU Present route a staging surface (GPU-written, CPU-read by EngCopyBits) takes the same
// coherent cached aperture on every build; with the route closed it keeps local memory, as before.
// LegacyControl 1 answers every shadow as before BD-135, 2 every staging surface as before BD-156.
static void ShadowBacking(int LegacyControl)
{
    static const unsigned long builds[] = { 22621, 22631, 26099, 26100, 26200, 26300 };
    unsigned long b, kind, type;
    int gate;
    for (b = 0; b < sizeof(builds) / sizeof(builds[0]); b++) for (kind = 1; kind <= 4; kind++)
    for (gate = 0; gate < 2; gate++) {
        BC250_STDALLOC_REQUEST r = Gdi(1, 1920, 1080, FMT_A8R8G8B8, 0);
        BC250_STDALLOC_ANSWER a, fill;
        BC250_GDI_ALLOCATION_POLICY p, admitted;
        int changed = (kind == BC250_STDALLOC_SHADOW && builds[b] >= 26100) ||
                      (kind == BC250_STDALLOC_STAGING && gate);
        r.Kind = kind;
        r.OsBuild = LegacyControl == 1 ? 22621 : builds[b];
        r.StagingAperture = LegacyControl == 2 ? 0 : gate;
        CHECK(Bc250StdAllocDecide(&r, &a) == BC250_STDALLOC_OK && !a.PublishPitch);
        CHECK(a.PrivateBytes == (kind == BC250_STDALLOC_GDI ? 48u : 32u));
        CHECK(a.ResourceBytes == (changed ? 16u : 0u));
        CHECK(WddmGdiRecordPolicy(a.ResourceBytes ? a.Resource : NULL, a.ResourceBytes, &p));
        CHECK(p.CpuVisible == 1 && p.Aperture == changed && p.Cached == changed);
        CHECK(p.AccessedPhysically == !changed);
        CHECK(!Bc250SurfaceResourceScanout(a.ResourceBytes ? a.Resource : NULL, a.ResourceBytes));
        if (changed) CHECK(!WddmGdiScannable(&p));
        if (kind != BC250_STDALLOC_GDI) {
            CHECK(Bc250Lb7aAdmit(&a.Surface, a.PrivateBytes, p.Aperture, p.Cached, 1,
                                &type, &admitted) == BC250_LB7A_ADMITTED);
            CHECK(type == 0 && memcmp(&p, &admitted, sizeof(p)) == 0);
        }
        r.Fill = 1; r.Bytes = a.PrivateBytes;
        r.ResourceFill = a.ResourceBytes != 0; r.ResourceBytes = a.ResourceBytes;
        CHECK(Bc250StdAllocDecide(&r, &fill) == BC250_STDALLOC_OK);
        CHECK(memcmp(&fill.Surface, &a.Surface, sizeof(a.Surface)) == 0);
        CHECK(fill.ResourceBytes == a.ResourceBytes && memcmp(fill.Resource, a.Resource, sizeof(a.Resource)) == 0);
        if (a.ResourceBytes) {
            r.ResourceFill = 0;
            CHECK(Bc250StdAllocDecide(&r, &fill) == BC250_STDALLOC_BUFFER && !fill.PublishPitch);
            r.ResourceFill = 1; r.ResourceBytes--;
            CHECK(Bc250StdAllocDecide(&r, &fill) == BC250_STDALLOC_BUFFER && !fill.PublishPitch);
            r.ResourceBytes++; r.Bytes--;
            CHECK(Bc250StdAllocDecide(&r, &fill) == BC250_STDALLOC_BUFFER && !fill.PublishPitch);
        }
    }
}

// BD-210: only the new explicit private-group promise removes a type-0 CPU view.
static void PrivateGpuOnlyPolicy(void)
{
    BC250_SURFACE_GPU_ONLY_RECORD r;
    BC250_GDI_ALLOCATION_POLICY p, old;
    unsigned long shared, access, version;
    const unsigned int bytes=(unsigned int)sizeof(r);
    CHECK(bytes==16);
    CHECK(!Bc250SurfaceGpuOnlyRecordInit(NULL,0));
    CHECK(!Bc250SurfaceGpuOnlyRecordInit(&r,2));
    for(shared=0;shared<=1;shared++) {
        CHECK(Bc250SurfaceGpuOnlyRecordInit(&r,shared));
        CHECK(Bc250SurfaceResourceNoCpuAccess(&r,bytes));
        CHECK(WddmGdiRecordPolicy(&r,bytes,&p));
        CHECK(WddmGdiAllocationPolicy(0,(int)shared,0,&old));
        CHECK(!p.CpuVisible && !p.Cached && p.Aperture==old.Aperture &&
              p.AccessedPhysically==old.AccessedPhysically && WddmGdiScannable(&p)==WddmGdiScannable(&old));
        CHECK(!Bc250SurfaceResourceScanout(&r,bytes));
        CHECK(!WddmGdiCreatedScannable(&r,bytes) && !WddmGdiRecordScannable(&r,bytes));
        CHECK(Bc250SurfaceResourceIntent(&r,bytes,&version,&access) && version==4 && access==8);
        // Short, long, missing promise, conflicting intents and unknown bits all fail before policy use.
        CHECK(!WddmGdiRecordPolicy(&r,bytes-1,&p) && !Bc250SurfaceResourceNoCpuAccess(&r,bytes-1));
        CHECK(!WddmGdiRecordPolicy(&r,bytes+1,&p) && !Bc250SurfaceResourceNoCpuAccess(&r,bytes+1));
        for(access=0;access<32;access++) {
            r.Access=access;
            CHECK(WddmGdiRecordPolicy(&r,bytes,&p)==(access==BC250_SURFACE_RESOURCE_NO_CPU_ACCESS));
        }
        r.Access=BC250_SURFACE_RESOURCE_NO_CPU_ACCESS;r.Shared=2;
        CHECK(!WddmGdiRecordPolicy(&r,bytes,&p));
        r.Shared=shared;r.Version=2;
        CHECK(!WddmGdiRecordPolicy(&r,bytes,&p)); // The new bit is never accepted as a legacy hint.
        r.Access=0;
        CHECK(WddmGdiRecordPolicy(&r,bytes,&p) && p.CpuVisible);
        r.Version=1;
        CHECK(WddmGdiRecordPolicy(&r,12,&p) && p.CpuVisible);
        r.Version=5;
        CHECK(!WddmGdiRecordPolicy(&r,bytes,&p) && !Bc250SurfaceResourceNoCpuAccess(&r,bytes));
        r.Magic=0;
        CHECK(WddmGdiRecordPolicy(&r,bytes,&p) && p.CpuVisible); // Opaque legacy record.
    }
    CHECK(WddmGdiRecordPolicy(NULL,0,&p) && p.CpuVisible);
    CHECK(WddmGdiAllocationPolicy(2,0,0,&p) && p.CpuVisible && p.Cached && p.Aperture);
}

// The placement rule: a type-0 allocation of the private GPU-only group leaves the aperture for the local segment.
// The aperture is system memory through the GART, and it exists so that a CPU opener can reach the bytes in
// place. This group promises that no allocation of it gets a CPU view at all, so the aperture buys it nothing
// and costs the engine the GART bandwidth on every read and every write.
//   The negative cases matter more than the positive one here, so each of them says what must not move and why.
static void LocalWindowPlacement(void)
{
    BC250_SURFACE_GPU_ONLY_RECORD gpuOnly;
    unsigned long w[sizeof(BC250_SURFACE_RESOURCE_PRIVATE) / sizeof(unsigned long)];
    BC250_GDI_ALLOCATION_POLICY p, before, old;
    unsigned long type, klass;
    unsigned int bytes;
    const unsigned int v2 = 4 * (unsigned int)sizeof(unsigned long);
    const unsigned int v3 = (unsigned int)sizeof(BC250_SURFACE_RESOURCE_PRIVATE);
    const unsigned int v4 = (unsigned int)sizeof(BC250_SURFACE_GPU_ONLY_RECORD);

    // (a) THE ONE CASE THAT MOVES: the group's record with the shared bit. The aperture goes, and nothing else
    // in the policy does. The scan-out answers stay FALSE, on both sides of the asymmetric pair, because
    // AccessedPhysically stays 0: that bit is what asks VidMm for the contiguous physical pages the display
    // core is programmed with, and the display core never reads this surface.
    CHECK(Bc250SurfaceGpuOnlyRecordInit(&gpuOnly, 1));
    CHECK(WddmGdiRecordPolicy(&gpuOnly, v4, &p));
    before = p;
    CHECK(p.Aperture && !p.CpuVisible && !p.Cached && !p.AccessedPhysically);
    CHECK(Bc250GdiLocalWindowPlacement(0ul, Bc250CpuViewClassOfRecord(&gpuOnly, v4), &p) == 1);
    CHECK(!p.Aperture && !p.CpuVisible && !p.Cached && !p.AccessedPhysically);
    CHECK(!WddmGdiScannable(&p) && !WddmGdiScannable(&before));
    CHECK(!WddmGdiRecordScannable(&gpuOnly, v4) && !WddmGdiCreatedScannable(&gpuOnly, v4));
    // Twice over the same policy is once: there is no aperture left to leave.
    CHECK(Bc250GdiLocalWindowPlacement(0ul, Bc250CpuViewClassOfRecord(&gpuOnly, v4), &p) == 0 && !p.Aperture);
    // The record derivation itself must not move: a new call gives what the first call gave. The compositor's
    // user-mode driver calls WddmGdiRecordPolicy for its own answer and must keep reading the placement it
    // reads today, and every memcmp against OldRecordPolicy in this file depends on the same thing.
    //   Against OldRecordPolicy this group compares field by field and not whole, as PrivateGpuOnlyPolicy does
    // above: the oracle is the derivation of the three assignments that WddmGdiRecordPolicy replaced, and it
    // predates the no-CPU-access clause, so it still reports CpuVisible 1 here. The aperture and the physical
    // bit are the two the oracle still covers, and they are the two this rule must leave to the record.
    CHECK(WddmGdiRecordPolicy(&gpuOnly, v4, &p) && !memcmp(&p, &before, sizeof(p)));
    CHECK(OldRecordPolicy(&gpuOnly, v4, &old) && p.Aperture == old.Aperture &&
          p.AccessedPhysically == old.AccessedPhysically);

    // (b) THE SAME GROUP WITHOUT THE SHARED BIT. It is in the local segment already, with AccessedPhysically 1,
    // which is the placement a plain type-0 allocation gets. Nothing to do, and the bit that makes the display
    // core able to read it must not be touched on the way past.
    CHECK(Bc250SurfaceGpuOnlyRecordInit(&gpuOnly, 0));
    CHECK(WddmGdiRecordPolicy(&gpuOnly, v4, &p) && !p.Aperture && p.AccessedPhysically);
    before = p;
    CHECK(Bc250GdiLocalWindowPlacement(0ul, Bc250CpuViewClassOfRecord(&gpuOnly, v4), &p) == 0);
    CHECK(!memcmp(&p, &before, sizeof(p)));

    // (c) THE D3D11 WINDOW BUFFER OF TODAY: a v3 texture record, shared, access word 0. It makes no promise
    // about a CPU view, so this rule does not touch it, and it stays in the aperture. The shell cannot write
    // the promise for a shared surface (driver/umd/dxvk/runtime-surface-allocation.cpp refuses the two
    // together), so this negative is what the rule reads today for a D3D11 window buffer. It changes only
    // when a later step gives the v3 record a no-CPU-access bit of its own, behind a capability the kernel
    // driver publishes, as the DISPLAYABLE bit was given one.
    bytes = Record(w, BC250_SURFACE_RESOURCE_TEXTURE_VERSION, 1ul, 0ul, v3);
    CHECK(WddmGdiRecordPolicy(w, bytes, &p) && p.Aperture && p.CpuVisible);
    before = p;
    CHECK(Bc250GdiLocalWindowPlacement(0ul, Bc250CpuViewClassOfRecord(w, bytes), &p) == 0);
    CHECK(!memcmp(&p, &before, sizeof(p)));

    // (d) A CACHED CPU READER. The CDD shadow and the staging surface carry CPU_READ, and they are mapped in
    // place. Two clauses refuse them: no promise, and a policy that has a cached CPU view is not this case.
    bytes = Record(w, 2ul, 1ul, BC250_SURFACE_RESOURCE_CPU_READ, v2);
    CHECK(WddmGdiRecordPolicy(w, bytes, &p) && p.Aperture && p.Cached && p.CpuVisible);
    before = p;
    CHECK(Bc250GdiLocalWindowPlacement(0ul, Bc250CpuViewClassOfRecord(w, bytes), &p) == 0);
    CHECK(!memcmp(&p, &before, sizeof(p)));

    // (e) A COMPOSED PRIMARY. v2 with PRIMARY: shared, in the aperture, and no promise.
    bytes = Record(w, 2ul, 1ul, BC250_SURFACE_RESOURCE_PRIMARY, v2);
    CHECK(WddmGdiRecordPolicy(w, bytes, &p) && p.Aperture);
    before = p;
    CHECK(Bc250GdiLocalWindowPlacement(0ul, Bc250CpuViewClassOfRecord(w, bytes), &p) == 0);
    CHECK(!memcmp(&p, &before, sizeof(p)));

    // (f) A SCAN-OUT RECORD. WddmGdiScanoutPolicy has already placed it in the local segment with
    // AccessedPhysically 1, because the display core reads it by physical address. This rule must leave that
    // placement exactly as it is: it has no aperture to clear, and clearing anything else would take the
    // contiguous pages away from a plane that is programmed with them.
    bytes = Record(w, BC250_SURFACE_RESOURCE_TEXTURE_VERSION, 1ul,
                   BC250_SURFACE_RESOURCE_PRIMARY | BC250_SURFACE_RESOURCE_SCANOUT, v3);
    CHECK(WddmGdiRecordPolicy(w, bytes, &p) && !p.Aperture && p.AccessedPhysically && WddmGdiScannable(&p));
    before = p;
    CHECK(Bc250GdiLocalWindowPlacement(0ul, Bc250CpuViewClassOfRecord(w, bytes), &p) == 0);
    CHECK(!memcmp(&p, &before, sizeof(p)) && WddmGdiScannable(&p));

    // (g) A CROSS-ADAPTER RESOURCE (BD-453). The aperture is its contract, not an accident: another adapter
    // reads it there. It keeps CpuVisible, which is the clause that refuses it here.
    bytes = Record(w, BC250_SURFACE_RESOURCE_TEXTURE_VERSION, 1ul, BC250_SURFACE_RESOURCE_CROSS_ADAPTER, v3);
    CHECK(WddmGdiRecordPolicy(w, bytes, &p) && p.Aperture && p.CpuVisible);
    before = p;
    CHECK(Bc250GdiLocalWindowPlacement(0ul, Bc250CpuViewClassOfRecord(w, bytes), &p) == 0);
    CHECK(!memcmp(&p, &before, sizeof(p)));

    // (h) EVERY STANDARD GDI TYPE. This rule reads a type-0 resource record; a standard allocation carries no
    // such record, and types 1 to 8 are placed by WddmGdiAllocationPolicy and by the CPU compositor clause.
    // The two clauses cannot both fire: that one acts on type 1 alone, this one on type 0 alone.
    CHECK(Bc250SurfaceGpuOnlyRecordInit(&gpuOnly, 1));
    for (type = 1ul; type <= 8ul; type++) {
        if (!WddmGdiAllocationPolicy(type, 0, 0, &p)) continue;
        before = p;
        CHECK(Bc250GdiLocalWindowPlacement(type, Bc250CpuViewClassOfRecord(&gpuOnly, v4), &p) == 0);
        CHECK(!memcmp(&p, &before, sizeof(p)));
    }
    CHECK(WddmGdiAllocationPolicy(1ul, 0, 0, &p) && Bc250GdiCompositorPlacement(1ul, 1, 1, &p));
    before = p;
    CHECK(p.CpuVisible && p.Aperture && p.Cached);
    CHECK(Bc250GdiLocalWindowPlacement(1ul, Bc250CpuViewClassOfRecord(&gpuOnly, v4), &p) == 0);
    CHECK(!memcmp(&p, &before, sizeof(p)));

    // (i) NOTHING TO READ. A missing policy, a missing record, the wrong byte count and a record of another
    // version all leave the placement alone. The promise is the whole admission, so a shape the parser
    // refuses is a shape this rule refuses.
    CHECK(Bc250GdiLocalWindowPlacement(0ul, Bc250CpuViewClassOfRecord(&gpuOnly, v4), NULL) == 0);
    CHECK(WddmGdiRecordPolicy(&gpuOnly, v4, &p));
    before = p;
    CHECK(Bc250GdiLocalWindowPlacement(0ul, Bc250CpuViewClassOfRecord(NULL, 0u), &p) == 0);
    CHECK(Bc250GdiLocalWindowPlacement(0ul, Bc250CpuViewClassOfRecord(&gpuOnly, v4 - 1u), &p) == 0);
    CHECK(Bc250GdiLocalWindowPlacement(0ul, Bc250CpuViewClassOfRecord(&gpuOnly, v4 + 1u), &p) == 0);
    CHECK(!memcmp(&p, &before, sizeof(p)));
    gpuOnly.Access = 0ul;
    CHECK(Bc250GdiLocalWindowPlacement(0ul, Bc250CpuViewClassOfRecord(&gpuOnly, v4), &p) == 0);
    gpuOnly.Access = BC250_SURFACE_RESOURCE_NO_CPU_ACCESS;
    gpuOnly.Version = BC250_SURFACE_RESOURCE_TEXTURE_VERSION;
    CHECK(Bc250GdiLocalWindowPlacement(0ul, Bc250CpuViewClassOfRecord(&gpuOnly, v4), &p) == 0);
    gpuOnly.Version = BC250_SURFACE_RESOURCE_GPU_ONLY_VERSION;
    gpuOnly.Magic = 0ul;
    CHECK(Bc250GdiLocalWindowPlacement(0ul, Bc250CpuViewClassOfRecord(&gpuOnly, v4), &p) == 0);
    CHECK(!memcmp(&p, &before, sizeof(p)));

    // (j) THE COUPLING THIS RULE ACCEPTS, pinned. The CPU view class is the whole admission, so the rule's
    // correctness now rests on cpu_view_policy.h. GPU_ONLY must be the only class that moves an aperture
    // policy, and the v4 group must be the only record shape that gives that class. A change to
    // Bc250CpuViewClassOfRecord that brings another class here, or that stops giving this one, fails below.
    for (klass = BC250_CPU_VIEW_LEGACY; klass <= BC250_CPU_VIEW_LB7A_CROSS_ADAPTER; klass++) {
        CHECK(WddmGdiAllocationPolicy(0ul, 1, 0, &p));
        p.CpuVisible = 0;                       // what the no-CPU-access clause of the record policy does
        before = p;
        CHECK(p.Aperture && !p.Cached && !p.AccessedPhysically);
        CHECK(Bc250GdiLocalWindowPlacement(0ul, klass, &p) == (klass == BC250_CPU_VIEW_GPU_ONLY));
        if (klass == BC250_CPU_VIEW_GPU_ONLY) CHECK(!p.Aperture && !WddmGdiScannable(&p));
        else CHECK(!memcmp(&p, &before, sizeof(p)));
    }
    CHECK(Bc250SurfaceGpuOnlyRecordInit(&gpuOnly, 1) &&
          Bc250CpuViewClassOfRecord(&gpuOnly, v4) == BC250_CPU_VIEW_GPU_ONLY);
    CHECK(Bc250SurfaceGpuOnlyRecordInit(&gpuOnly, 0) &&
          Bc250CpuViewClassOfRecord(&gpuOnly, v4) == BC250_CPU_VIEW_GPU_ONLY);
    // The D3D11 window buffer of today is LB7A_PLAIN, which is the class this rule refuses. That is the one
    // line of this gate that says why the rule does not yet reach a D3D11 window buffer.
    bytes = Record(w, BC250_SURFACE_RESOURCE_TEXTURE_VERSION, 1ul, 0ul, v3);
    CHECK(Bc250CpuViewClassOfRecord(w, bytes) == BC250_CPU_VIEW_LB7A_PLAIN);
}

// BD-453, BD-454: GDI cross-adapter types 7 and 8 (buffer/ExistingHeap and 2D texture) and type-0 CROSS_ADAPTER record.
static void CrossAdapterGdi(void)
{
    static const unsigned long bufSizes[] = { 1ul, 4096ul, 12345ul, 65536ul, 0xFFFFFFFFul };
    static const struct { unsigned long fmt, bpp; } xaFormats[] = {
        { AMDGPU_WDDM_D3DDDI_A8, 1 },
        { BC250_FORMAT_R5G6B5, 2 },
        { AMDGPU_WDDM_D3DDDI_A8R8G8B8, 4 },
        { AMDGPU_WDDM_D3DDDI_X8R8G8B8, 4 },
        { AMDGPU_WDDM_D3DDDI_A8B8G8R8, 4 },
        { BC250_FORMAT_X8B8G8R8, 4 },
        { AMDGPU_WDDM_D3DDDI_A2B10G10R10, 4 },
        { BC250_FORMAT_A2R10G10B10, 4 },
        { BC250_FORMAT_A2B10G10R10_XR_BIAS, 4 },
        { AMDGPU_WDDM_D3DDDI_A16B16G16R16F, 8 },
    };
    unsigned long type, i, fill;
    for (type = 7; type <= 8; type++) {
        /* Buffer / ExistingHeap: Format == 0, Height == 1, Width >= 1. */
        for (i = 0; i < sizeof(bufSizes) / sizeof(bufSizes[0]); i++) {
            for (fill = 0; fill < 2; fill++) {
                BC250_STDALLOC_REQUEST r = Gdi(type, bufSizes[i], 1, 0, (int)fill);
                BC250_STDALLOC_ANSWER a;
                BC250_GDI_PRIVATE blob;
                BC250_GDI_ALLOCATION_POLICY p;
                unsigned long gotType = 0;
                CHECK(Bc250StdAllocDecide(&r, &a) == BC250_STDALLOC_OK);
                CHECK(a.PrivateBytes == sizeof(BC250_GDI_PRIVATE) && a.ResourceBytes == 0 && !a.PublishPitch);
                CHECK(a.Surface.Width == bufSizes[i] && a.Surface.Height == 1 && a.Surface.Format == 0);
                CHECK(a.Surface.Pitch == 0 && a.Surface.Size == (unsigned long long)bufSizes[i]);
                memset(&blob, 0, sizeof(blob));
                blob.Surface = a.Surface; blob.Magic = BC250_GDI_PRIVATE_MAGIC; blob.Type = type;
                CHECK(Bc250Lb7aAdmit(&blob, sizeof(blob), 0, 0, 1, &gotType, &p) == BC250_LB7A_ADMITTED);
                CHECK(gotType == type && p.CpuVisible == 1 && p.Aperture == 1 && p.Cached == 1 && !p.AccessedPhysically);
                CHECK(Bc250Lb7aAdmit(&blob, sizeof(blob), 0, 0, 0, &gotType, &p) == BC250_LB7A_REFUSED);
            }
        }
        /* Buffer negative geometry: Width == 0, Height != 1, non-zero Pitch, mismatched Size, GdiFlags != 0. */
        {
            BC250_STDALLOC_ANSWER a;
            BC250_STDALLOC_REQUEST r = Gdi(type, 0, 1, 0, 0);
            CHECK(Bc250StdAllocDecide(&r, &a) == BC250_STDALLOC_GEOMETRY);
            r = Gdi(type, 4096, 2, 0, 0);
            CHECK(Bc250StdAllocDecide(&r, &a) == BC250_STDALLOC_GEOMETRY);
            r = Gdi(type, 4096, 1, 0, 0); r.GdiFlags = 1;
            CHECK(Bc250StdAllocDecide(&r, &a) == BC250_STDALLOC_FLAGS);
            BC250_GDI_PRIVATE blob;
            BC250_GDI_ALLOCATION_POLICY p;
            unsigned long gotType = 0;
            memset(&blob, 0, sizeof(blob));
            blob.Surface.Magic = BC250_WDDM_ALLOCATION_PRIVATE_MAGIC; blob.Surface.Version = 1;
            blob.Surface.Width = 4096; blob.Surface.Height = 1; blob.Surface.Pitch = 128; blob.Surface.Size = 4096;
            blob.Magic = BC250_GDI_PRIVATE_MAGIC; blob.Type = type;
            CHECK(Bc250Lb7aAdmit(&blob, sizeof(blob), 0, 0, 1, &gotType, &p) == BC250_LB7A_REFUSED);
            blob.Surface.Pitch = 0; blob.Surface.Size = 8192;
            CHECK(Bc250Lb7aAdmit(&blob, sizeof(blob), 0, 0, 1, &gotType, &p) == BC250_LB7A_REFUSED);
        }
        /* 2D Cross-Adapter Texture: all 10 formats, WDDM 1.3 128B pitch / 4-row height / 4 KiB size. */
        for (i = 0; i < sizeof(xaFormats) / sizeof(xaFormats[0]); i++) {
            static const unsigned long dims[][2] = { { 1, 1 }, { 32, 32 }, { 33, 5 }, { 1920, 1080 }, { 16384, 4 } };
            unsigned long d;
            for (d = 0; d < sizeof(dims) / sizeof(dims[0]); d++) {
                const unsigned long w = dims[d][0], h = dims[d][1];
                const unsigned long expPitch = (w * xaFormats[i].bpp + 127ul) & ~127ul;
                const unsigned long expH = (h + 3ul) & ~3ul;
                const unsigned long long expSize = ((unsigned long long)expPitch * expH + 4095ull) & ~4095ull;
                for (fill = 0; fill < 2; fill++) {
                    BC250_STDALLOC_REQUEST r = Gdi(type, w, h, xaFormats[i].fmt, (int)fill);
                    BC250_STDALLOC_ANSWER a;
                    BC250_GDI_PRIVATE blob;
                    BC250_GDI_ALLOCATION_POLICY p;
                    unsigned long gotType = 0;
                    CHECK(Bc250StdAllocDecide(&r, &a) == BC250_STDALLOC_OK);
                    CHECK(a.PrivateBytes == sizeof(BC250_GDI_PRIVATE) && a.ResourceBytes == 0);
                    CHECK(a.PublishPitch == (int)fill);
                    CHECK(a.Surface.Pitch == expPitch && a.Surface.Size == expSize);
                    memset(&blob, 0, sizeof(blob));
                    blob.Surface = a.Surface; blob.Magic = BC250_GDI_PRIVATE_MAGIC; blob.Type = type;
                    CHECK(Bc250Lb7aAdmit(&blob, sizeof(blob), 0, 0, 1, &gotType, &p) == BC250_LB7A_ADMITTED);
                    CHECK(gotType == type && p.CpuVisible == 1 && p.Aperture == 1 &&
                          p.Cached == (type == 8) && !p.AccessedPhysically);
                    CHECK(Bc250Lb7aAdmit(&blob, sizeof(blob), 0, 0, 0, &gotType, &p) == BC250_LB7A_REFUSED);
                }
            }
        }
        /* 2D negative: extent > 16384, unsupported format. */
        {
            BC250_STDALLOC_ANSWER a;
            BC250_STDALLOC_REQUEST r = Gdi(type, 16385, 4, FMT_A8R8G8B8, 0);
            CHECK(Bc250StdAllocDecide(&r, &a) == BC250_STDALLOC_GEOMETRY);
            r = Gdi(type, 4, 16385, FMT_A8R8G8B8, 0);
            CHECK(Bc250StdAllocDecide(&r, &a) == BC250_STDALLOC_GEOMETRY);
            r = Gdi(type, 64, 64, 999, 0);
            CHECK(Bc250StdAllocDecide(&r, &a) == BC250_STDALLOC_GEOMETRY);
        }
    }
    /* Type-0 LB7A CROSS_ADAPTER resource record in v2 and v3. */
    {
        unsigned long w[16];
        BC250_GDI_ALLOCATION_POLICY p;
        unsigned long ver = 0, acc = 0;
        memset(w, 0, sizeof(w));
        w[0] = BC250_SURFACE_RESOURCE_MAGIC; w[1] = 2; w[2] = 1; w[3] = BC250_SURFACE_RESOURCE_CROSS_ADAPTER;
        CHECK(WddmGdiRecordPolicy(w, 16, &p));
        CHECK(p.CpuVisible == 1 && p.Aperture == 1 && p.Cached == 0 && p.AccessedPhysically == 0);
        CHECK(Bc250SurfaceResourceCrossAdapter(w, 16) && !Bc250SurfaceResourceScanout(w, 16) && !WddmGdiScannable(&p));
        CHECK(Bc250SurfaceResourceIntent(w, 16, &ver, &acc) && ver == 2 && acc == BC250_SURFACE_RESOURCE_CROSS_ADAPTER);
        w[1] = BC250_SURFACE_RESOURCE_TEXTURE_VERSION;
        CHECK(WddmGdiRecordPolicy(w, 64, &p) && Bc250SurfaceResourceCrossAdapter(w, 64));
        CHECK(!WddmGdiCreatedScannable(w, 64) && !WddmGdiRecordScannable(w, 64));
        /* Refused when Shared == 0 or combined with any other bit or outside mask. */
        w[2] = 0;
        CHECK(!WddmGdiRecordPolicy(w, 64, &p) && !Bc250SurfaceResourceCrossAdapter(w, 64));
        w[2] = 1; w[3] = BC250_SURFACE_RESOURCE_CROSS_ADAPTER | BC250_SURFACE_RESOURCE_CPU_READ;
        CHECK(!WddmGdiRecordPolicy(w, 64, &p));
        w[3] = BC250_SURFACE_RESOURCE_CROSS_ADAPTER | BC250_SURFACE_RESOURCE_PRIMARY;
        CHECK(!WddmGdiRecordPolicy(w, 64, &p));
        w[3] = BC250_SURFACE_RESOURCE_CROSS_ADAPTER | BC250_SURFACE_RESOURCE_SCANOUT;
        CHECK(!WddmGdiRecordPolicy(w, 64, &p));
        w[3] = BC250_SURFACE_RESOURCE_CROSS_ADAPTER | BC250_SURFACE_RESOURCE_DISPLAYABLE;
        CHECK(!WddmGdiRecordPolicy(w, 64, &p));
        w[3] = 0x40ul;
        CHECK(!WddmGdiRecordPolicy(w, 64, &p));
    }
    /* Type-0 LB7A with BC250_FORMAT_R5G6B5 (2 bpp) for UMD-created cross-adapter texture (CreateAllocation +
     * OpenAllocation without E26R), while staying refused for primary scanout and for GDI types 1..6 and >8. */
    {
        BC250_WDDM_ALLOCATION_PRIVATE r565;
        BC250_GDI_PRIVATE badGdi;
        BC250_GDI_ALLOCATION_POLICY p;
        unsigned long gotType = 99;
        memset(&r565, 0, sizeof(r565));
        r565.Magic = BC250_WDDM_ALLOCATION_PRIVATE_MAGIC; r565.Version = 1;
        r565.Width = 32; r565.Height = 32; r565.Format = BC250_FORMAT_R5G6B5;
        CHECK(WddmCrossAdapterTextureLayout(32, 32, 2, &r565.Pitch, &r565.Size));
        CHECK(r565.Pitch == 128 && r565.Size == 4096);
        /* CreateAllocation (SharedCpu=1) and OpenAllocation (SharedCpu=0, no E26R). */
        CHECK(Bc250Lb7aAdmit(&r565, sizeof(r565), 1, 0, 1, &gotType, &p) == BC250_LB7A_ADMITTED && gotType == 0 &&
              p.Aperture == 1 && p.CpuVisible == 1 && p.Cached == 0 && !p.AccessedPhysically);
        CHECK(Bc250Lb7aAdmit(&r565, sizeof(r565), 0, 0, 1, &gotType, &p) == BC250_LB7A_ADMITTED && gotType == 0);
        /* Odd pitch or undersized pitch/allocation is refused. */
        r565.Pitch = 65;
        CHECK(Bc250Lb7aAdmit(&r565, sizeof(r565), 1, 0, 1, &gotType, &p) == BC250_LB7A_REFUSED);
        r565.Pitch = 62;
        CHECK(Bc250Lb7aAdmit(&r565, sizeof(r565), 1, 0, 1, &gotType, &p) == BC250_LB7A_REFUSED);
        r565.Pitch = 128; r565.Size = 128ull * 32ull - 1ull;
        CHECK(Bc250Lb7aAdmit(&r565, sizeof(r565), 1, 0, 1, &gotType, &p) == BC250_LB7A_REFUSED);
        r565.Size = 4096;
        /* Refused for primary scanout and for GDI types 1..6 and 9. */
        CHECK(WddmSurfaceFormatBpp(BC250_FORMAT_R5G6B5, BC250_SURFACE_SCANOUT) == 0);
        CHECK(WddmSurfaceFormatBpp(BC250_FORMAT_R5G6B5, BC250_SURFACE_GDI) == 0);
        memset(&badGdi, 0, sizeof(badGdi));
        badGdi.Surface = r565; badGdi.Magic = BC250_GDI_PRIVATE_MAGIC;
        for (type = 1; type <= 6; type++) {
            badGdi.Type = type;
            CHECK(Bc250Lb7aAdmit(&badGdi, sizeof(badGdi), 0, 0, 1, &gotType, &p) == BC250_LB7A_REFUSED);
        }
        badGdi.Type = 9;
        CHECK(Bc250Lb7aAdmit(&badGdi, sizeof(badGdi), 0, 0, 1, &gotType, &p) == BC250_LB7A_UNREAD);
    }
    /* Type-0 LB7A with BC250_FORMAT_A2B10G10R10_XR_BIAS (4 bpp) for UMD-created cross-adapter texture. */
    {
        BC250_WDDM_ALLOCATION_PRIVATE xr;
        BC250_GDI_PRIVATE badGdi;
        BC250_GDI_ALLOCATION_POLICY p;
        unsigned long gotType = 99;
        memset(&xr, 0, sizeof(xr));
        xr.Magic = BC250_WDDM_ALLOCATION_PRIVATE_MAGIC; xr.Version = 1;
        xr.Width = 64; xr.Height = 64; xr.Format = BC250_FORMAT_A2B10G10R10_XR_BIAS;
        CHECK(WddmCrossAdapterTextureLayout(64, 64, 4, &xr.Pitch, &xr.Size));
        CHECK(xr.Pitch == 256 && xr.Size == 16384);
        CHECK(Bc250Lb7aAdmit(&xr, sizeof(xr), 1, 0, 1, &gotType, &p) == BC250_LB7A_ADMITTED && gotType == 0 &&
              p.Aperture == 1 && p.CpuVisible == 1 && p.Cached == 0 && !p.AccessedPhysically);
        CHECK(Bc250Lb7aAdmit(&xr, sizeof(xr), 0, 0, 1, &gotType, &p) == BC250_LB7A_ADMITTED && gotType == 0);
        CHECK(WddmSurfaceFormatBpp(BC250_FORMAT_A2B10G10R10_XR_BIAS, BC250_SURFACE_SCANOUT) == 0);
        CHECK(WddmSurfaceFormatBpp(BC250_FORMAT_A2B10G10R10_XR_BIAS, BC250_SURFACE_GDI) == 0);
        memset(&badGdi, 0, sizeof(badGdi));
        badGdi.Surface = xr; badGdi.Magic = BC250_GDI_PRIVATE_MAGIC;
        for (type = 1; type <= 6; type++) {
            badGdi.Type = type;
            CHECK(Bc250Lb7aAdmit(&badGdi, sizeof(badGdi), 0, 0, 1, &gotType, &p) == BC250_LB7A_REFUSED);
        }
    }
}

// The existing record parser owns the size, version and Shared checks.
// The GPU desktop can move shared v1 and plain v2/v3 surfaces only.
static void SharedLocalPlacement(void)
{
    unsigned long w[sizeof(BC250_SURFACE_RESOURCE_PRIVATE) / sizeof(unsigned long)];
    BC250_GDI_ALLOCATION_POLICY policy, before;
    unsigned long version, access, kind;
    unsigned int bytes, i, flags;
    const unsigned int v1 = 3u * (unsigned int)sizeof(unsigned long);
    CHECK(v1 == 12u);
    for (i = 0; i < 16u; ++i) {
        bytes = Record(w, 1, 1, 0, v1);
        switch (i) {
        case 1: w[2] = 0; break;
        case 2: w[0] = 0; break;
        case 3: bytes = Record(w, 2, 1, 0, 16u); break;
        case 4: bytes = Record(w, 2, 1, BC250_SURFACE_RESOURCE_CPU_READ, 16u); break;
        case 5: bytes = Record(w, 2, 1, BC250_SURFACE_RESOURCE_PRIMARY, 16u); break;
        case 6: bytes = Record(w, 2, 1, BC250_SURFACE_RESOURCE_CROSS_ADAPTER, 16u); break;
        case 7: bytes = Record(w, BC250_SURFACE_RESOURCE_TEXTURE_VERSION, 1, 0, (unsigned int)sizeof(w)); break;
        case 8: bytes = Record(w, BC250_SURFACE_RESOURCE_GPU_ONLY_VERSION, 1, BC250_SURFACE_RESOURCE_NO_CPU_ACCESS, 16u); break;
        case 9: bytes = 0; break;
        case 10: bytes = Record(w, 2, 0, 0, 16u); break;
        case 11: bytes = Record(w, 3, 0, 0, (unsigned int)sizeof(w)); break;
        case 12: bytes = Record(w, 3, 1, BC250_SURFACE_RESOURCE_CPU_READ, (unsigned int)sizeof(w)); break;
        case 13: bytes = Record(w, 3, 1, BC250_SURFACE_RESOURCE_DISPLAYABLE | BC250_SURFACE_RESOURCE_SCANOUT,
                                (unsigned int)sizeof(w)); break;
        case 14: bytes = Record(w, 3, 1, BC250_SURFACE_RESOURCE_PRIMARY | BC250_SURFACE_RESOURCE_SCANOUT,
                                (unsigned int)sizeof(w)); break;
        case 15: bytes = Record(w, 3, 1, BC250_SURFACE_RESOURCE_CROSS_ADAPTER, (unsigned int)sizeof(w)); break;
        default: break;
        }
        CHECK(WddmGdiRecordPolicy(w, bytes, &policy));
        CHECK(Bc250SurfaceResourceIntent(w, bytes, &version, &access));
        kind = Bc250CpuViewClassOfRecord(w, bytes);
        before = policy;
        for (flags = 0; flags < 128u; ++flags) {
            const unsigned long type = flags >> 3;
            const int offered = !!(flags & 1u), gpu = !!(flags & 2u), shared = !!(flags & 4u);
            const int moved = Bc250GdiSharedLocalFirst(type, version, kind, offered, gpu, shared, &policy);
            CHECK(moved == ((i == 0 || i == 3 || i == 7) && flags == 7u));
            CHECK(!memcmp(&policy, &before, sizeof(policy)));
            if (moved) {
                CHECK(policy.CpuVisible && !policy.Cached && !policy.AccessedPhysically);
                CHECK(!WddmGdiScannable(&policy) && !WddmGdiRecordScannable(w, bytes));
                CHECK(!Bc250CpuViewOnDemandAllowed(kind, 1, 3ul, 2ul));
            }
        }
    }
    bytes = Record(w, 1, 1, 0, v1);
    CHECK(!Bc250SurfaceResourceIntent(w, bytes - 1u, &version, &access));
    CHECK(!Bc250SurfaceResourceIntent(w, bytes + 1u, &version, &access));
    w[2] = 2;
    CHECK(!Bc250SurfaceResourceIntent(w, bytes, &version, &access));
    w[2] = 1;
    CHECK(WddmGdiRecordPolicy(w, bytes, &before));
    CHECK(Bc250SurfaceResourceIntent(w, bytes, &version, &access));
    kind = Bc250CpuViewClassOfRecord(w, bytes);
    CHECK(!Bc250GdiSharedLocalFirst(0, version, kind, 1, 1, 1, NULL));
    CHECK(!Bc250GdiSharedLocalFirst(0, version, kind, 1, 1, 0, &before));
    for (i = 0; i < 16u; ++i) {
        policy = before;
        policy.Aperture = !!(i & 1u);
        policy.CpuVisible = !!(i & 2u);
        policy.Cached = !!(i & 4u);
        policy.AccessedPhysically = !!(i & 8u);
        CHECK(Bc250GdiSharedLocalFirst(0, version, kind, 1, 1, 1, &policy) == (i == 3u));
        CHECK(!Bc250GdiSharedLocalFirst(0, version, kind, 1, 1, 0, &policy));
        CHECK(Bc250GdiSharedLocalFirst(0, version, i, 1, 1, 1, &before) == (i == BC250_CPU_VIEW_LEGACY));
        CHECK(Bc250GdiSharedLocalFirst(0, i, kind, 1, 1, 1, &before) == (i == 1u));
        CHECK(Bc250GdiSharedLocalFirst(0, i, BC250_CPU_VIEW_LB7A_PLAIN, 1, 1, 1, &before) == (i == 2u || i == 3u));
        CHECK(!Bc250GdiSharedLocalFirst(0, i, BC250_CPU_VIEW_LB7A_PLAIN, 1, 1, 0, &before));
    }
}

int main(int argc, char** argv)
{
    {
        BC250_WDDM_NV12_PRIVATE n={{BC250_WDDM_ALLOCATION_PRIVATE_MAGIC,2,64,16,256,BC250_NV12_D3DDDI_FORMAT,8192},
            256,BC250_WDDM_NV12_LINEAR,0,6144,256,0};
        BC250_GDI_ALLOCATION_POLICY policy;
        unsigned long type=99;
        CHECK(sizeof(n)==64 && Bc250Nv12PrivateValid(&n,sizeof(n)));
        CHECK(Bc250Lb7aAdmit(&n,sizeof(n),1,0,1,&type,&policy)==BC250_LB7A_ADMITTED && type==0);
        CHECK(!Bc250Nv12PrivateValid(&n,32));
        n.Surface.Version=1; CHECK(!Bc250Nv12PrivateValid(&n,sizeof(n))); n.Surface.Version=2;
        n.ChromaOffset=2048; CHECK(!Bc250Nv12PrivateValid(&n,sizeof(n))); n.ChromaOffset=6144;
        n.Surface.Size=8191; CHECK(!Bc250Nv12PrivateValid(&n,sizeof(n))); n.Surface.Size=8192;
        n.Alignment=3; CHECK(!Bc250Nv12PrivateValid(&n,sizeof(n))); n.Alignment=256;
        n.Layout=2; CHECK(!Bc250Nv12PrivateValid(&n,sizeof(n))); n.Layout=1;
        n.Reserved=1; CHECK(!Bc250Nv12PrivateValid(&n,sizeof(n)));
    }
    if (argc == 2 && strcmp(argv[1], "--legacy-shadow-control") == 0) {
        ShadowBacking(1);  // must fail: the pre-BD-135 placement cannot meet the new shadow contract
        return g_failures ? 1 : 0;
    }
    if (argc == 2 && strcmp(argv[1], "--legacy-staging-control") == 0) {
        ShadowBacking(2);  // must fail: the pre-BD-156 staging placement cannot meet the new contract
        return g_failures ? 1 : 0;
    }
    if (argc == 2 && strcmp(argv[1], "--compositor-control") == 0) {
        CompositorReport(1); // must fail: a texture moved with the GPU compositor is a placement the rule refuses
        return g_failures ? 1 : 0;
    }
    ShadowBacking(0);
    CrossAdapterGdi();
    SameAsBefore();
    ScanoutPlacement();
    RecordDerivation();
    PrivateGpuOnlyPolicy();
    LocalWindowPlacement();
    SharedLocalPlacement();
    RefusalsCounted();
    ReceivedBlobs();
    CreateRollback();
    Masks();
    GdiHwAccelRoute();
    KillSwitchRead();
    DesktopMpoPolicy();
    CompositorReport(0);
    SizeQueryLeavesUnion();
    OddShapes();
    printf("gdi_admission_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
