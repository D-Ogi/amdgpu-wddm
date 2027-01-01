/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#ifndef BC250_GDI_ADMISSION_H
#define BC250_GDI_ADMISSION_H
#include "asic_ip.h"
#include "gdi_private.h"
#include "cpu_view_policy.h"

// BD-060: the answer of DxgkDdiGetStandardAllocationDriverData, and what dxgkrnl asked for, per adapter start.
// The old evidence counted successes only (Calls[] advances after the last refusal), so four GDI successes did not
// bound refused types (review 900/901). Here a request is counted on entry, before any refusal, by standard
// allocation kind and phase, and for GDI surfaces by type and phase; its final status is counted by class. The
// CreateAllocation and OpenAllocation outcomes of LB7A allocations are counted by type beside them, and every
// CreateAllocation call by its final outcome (review 904: an allocation admitted and then rolled back by a later
// failure of the same call is counted as rolled back, not lost).
//
// Plain C over plain integers, host-tested (test/gdi_admission_test.c, gate "gdi-admission"). wddm.c defines
// BC250_ADMISSION_COUNT as an interlocked increment before it includes this file; the counters are evidence, never
// control flow, and the summary reads them without a lock.
#ifndef BC250_ADMISSION_COUNT
#define BC250_ADMISSION_COUNT(p) ((void)++*(p))
#endif

// D3DKMDT_STANDARDALLOCATION_TYPE, WDK 10.0.26100 d3dkmdt.h; wddm.c checks the four this driver answers with
// C_ASSERT. Slot 0 holds every other value (VGPU 5 and FENCESTORAGE 6 have slots of their own).
#define BC250_STDALLOC_PRIMARY 1ul
#define BC250_STDALLOC_SHADOW 2ul
#define BC250_STDALLOC_STAGING 3ul
#define BC250_STDALLOC_GDI 4ul
#define BC250_STDALLOC_KINDS 7
// D3DKMDT_GDISURFACETYPE 0..8; slot 9 holds any other value and, for CreateAllocation and OpenAllocation, an
// LB7A blob that did not parse (no type to file it under).
#define BC250_GDI_SLOTS 10

enum bc250_stdalloc_status {
    BC250_STDALLOC_OK = 0,
    BC250_STDALLOC_FLAGS,       // a GDI request with any Flags bit set
    BC250_STDALLOC_TYPE,        // GDI type 0, or a type the allocation policy does not admit
    BC250_STDALLOC_GEOMETRY,    // width/height/format have no layout
    BC250_STDALLOC_BUFFER,      // the fill phase's buffer is smaller than the size this driver answered
    BC250_STDALLOC_INPUT,       // a kind this driver does not answer, or its union member is NULL
    BC250_STDALLOC_STATUSES
};

typedef struct _BC250_STDALLOC_REQUEST {
    unsigned long Kind;             // StandardAllocationType
    int Described;                  // the kind's union member (pCreate*Data) is not NULL
    unsigned long Width, Height, Format;
    unsigned long GdiType, GdiFlags;    // GDISURFACE only
    int Fill;                       // pAllocationPrivateDriverData != NULL; NULL is the size query
    unsigned long Bytes;            // AllocationPrivateDriverDataSize, read in the fill phase only
    unsigned long OsBuild;          // start-latched RtlGetVersion build
    int StagingAperture;            // BD-156: the GPU Present route is on and segment 2 is offered (start-latched)
    int ResourceFill;               // pResourcePrivateDriverData != NULL
    unsigned long ResourceBytes;
} BC250_STDALLOC_REQUEST;

typedef struct _BC250_STDALLOC_ANSWER {
    BC250_WDDM_ALLOCATION_PRIVATE Surface;  // LB7A v1; Pitch and Size are valid on success
    unsigned long PrivateBytes;     // 32 (LB7A) or, for a GDI surface, 48 (LB7A + GDI1)
    unsigned long Resource[4];      // existing E26R v2 placement contract, when ResourceBytes != 0
    unsigned long ResourceBytes;
    // Write Surface.Pitch to the union's public Pitch. The size query must not change the union
    // (ref/ddi-display/d3dkmddi.md:32953, DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA remarks), so only a fill that
    // succeeds publishes it. The shared primary's union has no output pitch.
    int PublishPitch;
} BC250_STDALLOC_ANSWER;

// The one decision. It keeps the checks and their order of the code before BD-060, and BD-060 added PublishPitch.
// BD-135: a 24H2 CDD shadow keeps CPU backing in the coherent aperture. It is not a primary: CDD locks it,
// then blits to the primary. Protected local-memory locks can reach Rotate without a process heap on 26100.
// E26R v2 already expresses this placement, so the LB7A allocation and all UMD parsers stay unchanged.
// BD-156: a staging surface is the destination of a redirected Blt that DWM sends through GDI. The GPU Present
// writes it, then dxgkrnl locks it and EngCopyBits reads it on the CPU under the USER/GDI locks, every frame. In
// local memory that read goes through an uncached view (about 50 ms for 1546x831, the whole desktop waits on it),
// so it gets the same coherent, cached aperture placement as the 24H2 shadow. Only on the GPU Present route: the
// CPU Blt path copies into contiguous local memory and refuses an aperture destination.
static __inline int Bc250StdAllocDecide(const BC250_STDALLOC_REQUEST* R, BC250_STDALLOC_ANSWER* A)
{
    BC250_GDI_ALLOCATION_POLICY policy;
    BC250_WDDM_ALLOCATION_PRIVATE* s = &A->Surface;

    s->Magic = BC250_WDDM_ALLOCATION_PRIVATE_MAGIC;
    s->Version = 1;
    s->Width = s->Height = s->Pitch = s->Format = 0;
    s->Size = 0;
    A->PrivateBytes = sizeof(BC250_WDDM_ALLOCATION_PRIVATE);
    A->PublishPitch = 0;
    A->ResourceBytes = 0;
    A->Resource[0] = A->Resource[1] = A->Resource[2] = A->Resource[3] = 0;
    if (R->Kind < BC250_STDALLOC_PRIMARY || R->Kind > BC250_STDALLOC_GDI || !R->Described) return BC250_STDALLOC_INPUT;
    if ((R->Kind == BC250_STDALLOC_SHADOW && R->OsBuild >= 26100) ||
        (R->Kind == BC250_STDALLOC_STAGING && R->StagingAperture)) {
        A->Resource[0] = BC250_SURFACE_RESOURCE_MAGIC;
        A->Resource[1] = 2;
        A->Resource[2] = 1;  // aperture placement, not a request to change OS sharing/protection
        A->Resource[3] = BC250_SURFACE_RESOURCE_CPU_READ;
        A->ResourceBytes = sizeof(A->Resource);
    }
    s->Width = R->Width;
    s->Height = R->Height;
    s->Format = R->Kind == BC250_STDALLOC_STAGING ? AMDGPU_WDDM_D3DDDI_A8R8G8B8 : R->Format;
    if (R->Kind == BC250_STDALLOC_GDI) {
        if (R->GdiFlags) return BC250_STDALLOC_FLAGS;
        if (!R->GdiType || !WddmGdiAllocationPolicy(R->GdiType, 0, 0, &policy)) return BC250_STDALLOC_TYPE;
        A->PrivateBytes = sizeof(BC250_GDI_PRIVATE);
        if (WddmGdiCrossAdapterType(R->GdiType)) {
            if (s->Format == 0) {
                // Buffer / ExistingHeap (OpenExistingHeapFromAddress / FromFileMapping / cross-adapter heap).
                // Size is exact Width; ResourceBytes stays 0 because dxgkrnl passes NULL on pass 2 for EXISTINGHEAP.
                if (s->Height != 1ul || !s->Width || s->Width > 0xFFFFFFFFul) return BC250_STDALLOC_GEOMETRY;
                s->Pitch = 0;
                s->Size = (unsigned long long)s->Width;
            } else {
                // 2D Cross-Adapter Texture: WDDM 1.3 layout (128B pitch, 4-row height, 4 KiB page rounded).
                if (!WddmCrossAdapterTextureLayout(s->Width, s->Height,
                                                   WddmSurfaceFormatBpp(s->Format, BC250_SURFACE_CROSS_ADAPTER),
                                                   &s->Pitch, &s->Size))
                    return BC250_STDALLOC_GEOMETRY;
            }
        } else {
            // Standard GDI textures are opened by the DWM UMD. Its LB7A OpenResource contract needs pitch alignment
            // and a four-row-padded allocation, like the UMD-created shared textures; staging uses its format size
            // and the advertised four-byte row alignment. Logical Width/Height stay unchanged.
            if (!WddmGdiLayout(s->Width, s->Height, R->GdiType, WddmSurfaceFormatBpp(s->Format, BC250_SURFACE_GDI),
                               &s->Pitch, &s->Size))
                return BC250_STDALLOC_GEOMETRY;
        }
    } else {
        if (!s->Width || s->Width > 0xfffffffful / 4ul) return BC250_STDALLOC_GEOMETRY;
        s->Pitch = R->Kind == BC250_STDALLOC_PRIMARY ? DcnPrimaryPitch(s->Width) : s->Width * 4ul;
        if (!DcnSurfaceBytes(s->Width, s->Height, s->Pitch, &s->Size)) return BC250_STDALLOC_GEOMETRY;
    }
    if (R->Fill && R->Bytes < A->PrivateBytes) return BC250_STDALLOC_BUFFER;
    if (R->Fill && A->ResourceBytes && (!R->ResourceFill || R->ResourceBytes < A->ResourceBytes))
        return BC250_STDALLOC_BUFFER;
    A->PublishPitch = R->Fill && R->Kind != BC250_STDALLOC_PRIMARY &&
                      !(R->Kind == BC250_STDALLOC_GDI && WddmGdiCrossAdapterType(R->GdiType) && s->Format == 0);
    return BC250_STDALLOC_OK;
}

// What CreateAllocation and OpenAllocation make of a received blob that is not a BC2A one: UNREAD when it is no
// LB7A blob this driver could have written (no type to file it under), REFUSED when it is but the geometry, format
// or policy does not admit it, ADMITTED with *Type and *Policy set. The checks of 53bdebbe in its order.
// OpenAllocation passes ApertureOffered 1 and no CPU hints, as before: it opens what CreateAllocation admitted.
#define BC250_LB7A_UNREAD 0
#define BC250_LB7A_REFUSED 1
#define BC250_LB7A_ADMITTED 2
static __inline int Bc250Lb7aAdmit(const void* Data, unsigned int Bytes, int SharedCpu, int CachedCpu,
    int ApertureOffered, unsigned long* Type, BC250_GDI_ALLOCATION_POLICY* Policy)
{
    const BC250_WDDM_ALLOCATION_PRIVATE* s = (const BC250_WDDM_ALLOCATION_PRIVATE*)Data;
    *Type = 0;
    if (!s || Bytes < sizeof(*s) || s->Magic != BC250_WDDM_ALLOCATION_PRIVATE_MAGIC || !s->Size ||
        !WddmGdiPrivate(s, Bytes, Type)) return BC250_LB7A_UNREAD;
    if (s->Version==BC250_WDDM_NV12_VERSION)
        return Bc250Nv12PrivateValid(Data,Bytes) && WddmGdiAllocationPolicy(0,SharedCpu,CachedCpu,Policy)
            ? BC250_LB7A_ADMITTED : BC250_LB7A_REFUSED;
    // A standard type the policy puts in the aperture (types 2, 7, 8) needs the segment; legacy type 0 keeps its rule.
    if (!WddmSurfaceAdmitted(s, *Type) || !WddmGdiAllocationPolicy(*Type, SharedCpu, CachedCpu, Policy) ||
        (*Type && Policy->Aperture && !ApertureOffered)) return BC250_LB7A_REFUSED;
    // Buffer / ExistingHeap (Type 7 or 8 with Format == 0) starts Cached = 1; dxgkrnl overwrites from real VAD/Section.
    if (WddmGdiCrossAdapterType(*Type) && s->Format == 0) Policy->Cached = 1;
    return BC250_LB7A_ADMITTED;
}

static const char* const g_Bc250StdAllocStatusNames[BC250_STDALLOC_STATUSES] = {
    "ok", "flags", "type", "geom", "buf", "input" };

// CreateAllocation, per LB7A allocation: created (the whole call succeeded), refused (its own failure: the
// admission above, or its object could not be made) and rolled back (admitted, then freed because a later
// allocation of the same call or the resource object failed). Per call: the final outcome.
#define BC250_CREATE_CREATED 0
#define BC250_CREATE_REFUSED 1
#define BC250_CREATE_ROLLED_BACK 2
enum bc250_create_outcome {
    BC250_CREATE_OK = 0,
    BC250_CREATE_RESOURCE_DATA,     // the resource private data was refused before any allocation
    BC250_CREATE_INVALID,           // an allocation was refused: STATUS_INVALID_PARAMETER
    BC250_CREATE_NO_MEMORY,         // an allocation object or the resource object: STATUS_INSUFFICIENT_RESOURCES
    BC250_CREATE_OUTCOMES
};

typedef struct _BC250_STDALLOC_COUNTERS {
    volatile long Requests[BC250_STDALLOC_KINDS][2];        // kind x phase (0 size, 1 fill), on entry
    volatile long Answers[BC250_STDALLOC_KINDS][BC250_STDALLOC_STATUSES];
    volatile long GdiRequests[BC250_GDI_SLOTS][2];          // GDI type x phase, on entry (union member present)
    volatile long GdiAnswers[BC250_GDI_SLOTS][BC250_STDALLOC_STATUSES];
    volatile long GdiCreated[BC250_GDI_SLOTS][3];           // CreateAllocation per LB7A allocation, BC250_CREATE_*
    volatile long GdiOpened[BC250_GDI_SLOTS][2];            // OpenAllocation per LB7A allocation: opened, refused (BD-205: the call failed)
    volatile long CreateCalls[BC250_CREATE_OUTCOMES];       // CreateAllocation calls by final outcome
} BC250_STDALLOC_COUNTERS;

static __inline unsigned long Bc250StdAllocKindSlot(unsigned long Kind)
{
    return Kind >= 1 && Kind < BC250_STDALLOC_KINDS ? Kind : 0;
}
static __inline unsigned long Bc250GdiSlot(unsigned long Type)
{
    return Type < BC250_GDI_SLOTS - 1 ? Type : BC250_GDI_SLOTS - 1;
}

// On entry, before anything can refuse.
static __inline void Bc250StdAllocEnter(BC250_STDALLOC_COUNTERS* C, const BC250_STDALLOC_REQUEST* R)
{
    unsigned long phase = R->Fill ? 1 : 0;
    BC250_ADMISSION_COUNT(&C->Requests[Bc250StdAllocKindSlot(R->Kind)][phase]);
    if (R->Kind == BC250_STDALLOC_GDI && R->Described)
        BC250_ADMISSION_COUNT(&C->GdiRequests[Bc250GdiSlot(R->GdiType)][phase]);
}

// The final status of the same request.
static __inline void Bc250StdAllocLeave(BC250_STDALLOC_COUNTERS* C, const BC250_STDALLOC_REQUEST* R, int Status)
{
    if (Status < 0 || Status >= BC250_STDALLOC_STATUSES) Status = BC250_STDALLOC_INPUT;
    BC250_ADMISSION_COUNT(&C->Answers[Bc250StdAllocKindSlot(R->Kind)][Status]);
    if (R->Kind == BC250_STDALLOC_GDI && R->Described)
        BC250_ADMISSION_COUNT(&C->GdiAnswers[Bc250GdiSlot(R->GdiType)][Status]);
}

// The control flow of DxgkDdiCreateAllocation around the per-allocation work, so that its rollback paths run under
// the host test with injected failures (resource-object OOM, a refusal or OOM after earlier admissions). wddm.c
// supplies the operations; Admit is the old loop body. On a failure everything admitted is freed in reverse order,
// as before, and each LB7A allocation among it is counted as rolled back.
#define BC250_CREATE_NOT_LB7A 0xfffffffful      // a slot for a BC2A (UMD) allocation: not counted by GDI type
#define BC250_CREATE_STEP_ADMITTED 0
#define BC250_CREATE_STEP_REFUSED 1
#define BC250_CREATE_STEP_NO_MEMORY 2
typedef struct _BC250_CREATE_OPS {
    // Allocation Index: an object made and stored on ADMITTED; on a failure nothing is left behind. *Slot is the
    // GDI slot of an LB7A blob (refused ones too; BC250_GDI_SLOTS - 1 when it did not parse) or NOT_LB7A.
    int (*Admit)(void* Context, unsigned long Index, unsigned long* Slot);
    unsigned long (*Slot)(void* Context, unsigned long Index);  // of an admitted allocation
    void (*Free)(void* Context, unsigned long Index);
    int (*Resource)(void* Context);     // the resource object when the call asks for one; 0 when it cannot be made
} BC250_CREATE_OPS;

static __inline void Bc250CreateCountSlot(BC250_STDALLOC_COUNTERS* C, unsigned long Slot, int Column)
{
    if (C && Slot != BC250_CREATE_NOT_LB7A) BC250_ADMISSION_COUNT(&C->GdiCreated[Bc250GdiSlot(Slot)][Column]);
}

static __inline int Bc250CreateRun(BC250_STDALLOC_COUNTERS* C, const BC250_CREATE_OPS* Ops, void* Context,
    unsigned long Count)
{
    unsigned long i, admitted = 0;
    int outcome = BC250_CREATE_OK;
    for (i = 0; i < Count; i++) {
        unsigned long slot = BC250_CREATE_NOT_LB7A;
        int step = Ops->Admit(Context, i, &slot);
        if (step != BC250_CREATE_STEP_ADMITTED) {
            Bc250CreateCountSlot(C, slot, BC250_CREATE_REFUSED);
            outcome = step == BC250_CREATE_STEP_NO_MEMORY ? BC250_CREATE_NO_MEMORY : BC250_CREATE_INVALID;
            admitted = i;
            goto rollback;
        }
    }
    if (!Ops->Resource(Context)) {
        outcome = BC250_CREATE_NO_MEMORY;
        admitted = Count;
        goto rollback;
    }
    for (i = 0; i < Count; i++) Bc250CreateCountSlot(C, Ops->Slot(Context, i), BC250_CREATE_CREATED);
    if (C) BC250_ADMISSION_COUNT(&C->CreateCalls[BC250_CREATE_OK]);
    return BC250_CREATE_OK;
rollback:
    while (admitted-- > 0) {
        Bc250CreateCountSlot(C, Ops->Slot(Context, admitted), BC250_CREATE_ROLLED_BACK);
        Ops->Free(Context, admitted);
    }
    if (C) BC250_ADMISSION_COUNT(&C->CreateCalls[outcome]);
    return outcome;
}

// One bit per GDI slot (bit 9 = any other type), for a gate that asserts "no refused standard GDI type" after DWM
// started: requested (either phase), refused by the standard answer, refused at CreateAllocation (its own failure),
// rolled back at CreateAllocation, refused at open (BD-205: STATUS_INVALID_PARAMETER, before it a NULL handle).
typedef struct _BC250_GDI_MASKS {
    unsigned long Requested, Refused, CreateRefused, CreateRolledBack, OpenRefused;
} BC250_GDI_MASKS;
static __inline void Bc250GdiMasks(const BC250_STDALLOC_COUNTERS* C, BC250_GDI_MASKS* M)
{
    unsigned long i;
    int status;
    M->Requested = M->Refused = M->CreateRefused = M->CreateRolledBack = M->OpenRefused = 0;
    for (i = 0; i < BC250_GDI_SLOTS; i++) {
        if (C->GdiRequests[i][0] || C->GdiRequests[i][1]) M->Requested |= 1ul << i;
        for (status = BC250_STDALLOC_OK + 1; status < BC250_STDALLOC_STATUSES; status++)
            if (C->GdiAnswers[i][status]) M->Refused |= 1ul << i;
        if (C->GdiCreated[i][BC250_CREATE_REFUSED]) M->CreateRefused |= 1ul << i;
        if (C->GdiCreated[i][BC250_CREATE_ROLLED_BACK]) M->CreateRolledBack |= 1ul << i;
        if (C->GdiOpened[i][1]) M->OpenRefused |= 1ul << i;
    }
}

// BD-292: GDI hardware acceleration needs the GPU desktop route. With the capability bit, GDI draws a window into a
// standard texture (D3DKMDT_GDISURFACE_TEXTURE), which WddmGdiAllocationPolicy puts in local memory with no CPU view,
// and the compositor opens that texture. The GPU compositor reads it with the GPU. The CPU compositor (the CPU UMD on
// llvmpipe) must map it, Lock2 refuses an allocation with no CPU view, OpenResource then sets E_INVALIDARG, and the
// runtime removes the compositor's device: a loop of device rebuilds, windows with no content. The router sends the
// compositor to the CPU UMD when the two desktop switches are not both on (BC250_DESKTOP_ROUTE_SWITCHES_OFF), so the
// capability follows the same two effective switches of this start. GpuDesktop is GpuPresentGate && CddDwmInterop
// after InteropStart. The answer is also the Features\GdiHwAccel record of the control app: 1 on, 2 off by the switch
// alone, 0 not possible on this start (no kernels in the image, or the desktop is on the CPU route).
//   BD-296: the router's kill switch DwmForceCpu also sends the compositor to the CPU UMD, whatever the two KMD
// switches say. KillSwitch is that switch as Bc250DesktopKillSwitch reads it at WddmStart; on, the start is on the
// CPU route, and the answer is the one of the CPU route above (capability 0, record 0).
/* The precompiled GDI compute kernels in gdi_kernels.generated.h target GFX10.1.3 ISA and
 * GC 10.1.3 SH registers. Non-GC-10.1.3 GPUs use the Windows software GDI path. */
static __inline int Bc250GdiKernelsSupportedForGc(unsigned GcVersion)
{
    return GcVersion == BC250_IP_VERSION(10, 1, 3) ? 1 : 0;
}

#define BC250_GDI_FEATURE_IMPOSSIBLE 0ul
#define BC250_GDI_FEATURE_ON 1ul
#define BC250_GDI_FEATURE_OFF_BY_SWITCH 2ul
static __inline unsigned long Bc250GdiHwAccelFeature(int Gate, int Kernels, int GpuDesktop, int KillSwitch,
                                                     int* Capability)
{
    const int gpuRoute = GpuDesktop && !KillSwitch;
    *Capability = Gate && Kernels && gpuRoute;
    if (*Capability) return BC250_GDI_FEATURE_ON;
    return Kernels && gpuRoute ? BC250_GDI_FEATURE_OFF_BY_SWITCH : BC250_GDI_FEATURE_IMPOSSIBLE;
}

// BD-296: the kill switch from one read of its REG_DWORD, with the router's rules (driver/umd/router/router.cpp
// ReadConfig): a value other than 0 is on; an absent key or value is off; a value of another type or size is on,
// because the router reads it as on (fail safe). A read that failed for another reason (the hive not readable at
// WddmStart, no memory) keeps the answer of the release before BD-296, off, and the caller logs the status.
#define BC250_KILL_SWITCH_READ_VALUE 0
#define BC250_KILL_SWITCH_READ_ABSENT 1
#define BC250_KILL_SWITCH_READ_OTHER_TYPE 2
#define BC250_KILL_SWITCH_READ_FAILED 3
static __inline int Bc250DesktopKillSwitch(int Read, unsigned long Value)
{
    switch (Read) {
    case BC250_KILL_SWITCH_READ_VALUE: return Value != 0;
    case BC250_KILL_SWITCH_READ_OTHER_TYPE: return 1;
    default: return 0;
    }
}

// BD-223: the DXVK desktop compositor switch DwmUseDxvk from one read of its REG_DWORD copy in Parameters
// (guard.c GuardReadDesktopDxvk), matching the router's rules (driver/umd/router/router.cpp ReadConfig):
// absent admits DXVK (kDwmUseDxvkDefault = true); a REG_DWORD admits DXVK iff non-zero; another type or size
// fails safe to hosted Zink (0); any other open/query failure also fails safe to 0 so KMD suppresses MPO rather
// than risking a black-screen loop if DWM runs an MPO-inert compositor.
static __inline int Bc250DesktopDxvkAdmitted(int Read, unsigned long Value)
{
    switch (Read) {
    case BC250_KILL_SWITCH_READ_ABSENT: return 1;
    case BC250_KILL_SWITCH_READ_VALUE: return Value != 0;
    case BC250_KILL_SWITCH_READ_OTHER_TYPE:
    default: return 0;
    }
}

// BD-223: whether the desktop compositor route admits KMD SupportMultiPlaneOverlay. Only DXVK WDDM 2.9 implements
// MPO3; hosted WDDM 1.3 Zink (DwmUseDxvk = 0 or invalid) and the CPU UMD (DwmForceCpu != 0 or KMD interop switches
// off) are MPO-inert, and advertising KMD SupportMultiPlaneOverlay against an MPO-inert desktop UMD makes Windows 11
// dwmcore.dll loop CreateDevice/DestroyDevice on a black screen.
static __inline int Bc250DesktopMpoAdmitted(int GpuDesktop, int KillSwitch, int DwmDxvk)
{
    return (GpuDesktop && !KillSwitch && DwmDxvk) ? 1 : 0;
}

// BD-296 part (b): the compositor of this start, as the router in dwm.exe reports it (BC250_ESCAPE_SET_DESKTOP_COMPOSITOR,
// bc250kmd_escape.h). The capability above is decided once, at WddmStart, from what the KMD can see then. A hosted
// open that fails inside dwm.exe (the router's fallback) happens later, and so does a router that reads its kill
// switch while the driver's copy is absent. In both, the CPU UMD composes while GDI draws each window into a standard
// texture (type 1) with no CPU view, which the CPU UMD cannot map: the window has no content (part (a), the UMD's
// safety net, keeps the device). With the router's report, the KMD gives each standard texture created after it the
// placement of a CPU-visible staging surface (type 2): the aperture, cached, with a CPU view. The GDI kernels address
// both placements through the same GPU virtual address, so only the segment and the CPU view change. The texture's
// LB7A record, its type and its layout do not change, so the GDI path and the UMD's OpenResource read it as before.
// The aperture is the condition: without the segment (QuerySegment did not offer it) the texture keeps its place.
// Textures created before the report keep the placement they were created with; the GPU route takes the CPU view
// away again for the textures created after it.
#define BC250_COMPOSITOR_ROUTE_WORD_FIRST 1ul   /* BC250_COMPOSITOR_ROUTE_GPU */
#define BC250_COMPOSITOR_ROUTE_WORD_LAST 4ul    /* BC250_COMPOSITOR_ROUTE_FALLBACK */
static __inline int Bc250CompositorRouteValid(unsigned long Route)
{
    return Route >= BC250_COMPOSITOR_ROUTE_WORD_FIRST && Route <= BC250_COMPOSITOR_ROUTE_WORD_LAST;
}
// The three CPU words (kill switch, switches off, fallback); the GPU word and every invalid word are not.
static __inline int Bc250CompositorRouteCpu(unsigned long Route)
{
    return Bc250CompositorRouteValid(Route) && Route != BC250_COMPOSITOR_ROUTE_WORD_FIRST;
}

// The caller of the escape: a Window Manager account, S-1-5-90-0-<session> (SECURITY_WINDOW_MANAGER_BASE_RID 90, the
// account dwm.exe of a session runs as, as in driver/contract/bc250_desktop_route.h). Sid is the token user's SID in
// its binary form: revision 1, three sub-authorities, authority 5 (NT), sub-authorities 90 and 0, then the session.
// Any other SID, a shorter buffer or another sub-authority count is refused.
static __inline int Bc250CompositorAccount(const unsigned char* Sid, unsigned long Bytes)
{
    unsigned long sub0, sub1;
    if (!Sid || Bytes < 8ul + 3ul * 4ul || Sid[0] != 1u || Sid[1] != 3u) return 0;
    if (Sid[2] || Sid[3] || Sid[4] || Sid[5] || Sid[6] || Sid[7] != 5u) return 0;
    sub0 = (unsigned long)Sid[8] | ((unsigned long)Sid[9] << 8) | ((unsigned long)Sid[10] << 16) |
           ((unsigned long)Sid[11] << 24);
    sub1 = (unsigned long)Sid[12] | ((unsigned long)Sid[13] << 8) | ((unsigned long)Sid[14] << 16) |
           ((unsigned long)Sid[15] << 24);
    return sub0 == 90ul && sub1 == 0ul;
}

// The placement of one admitted LB7A allocation of CreateAllocation, after Bc250Lb7aAdmit. 1 when it moved Policy to
// the type 2 placement: a standard texture, the CPU compositor reported, the aperture offered. 0 leaves Policy as
// Bc250Lb7aAdmit computed it, for every other type and for the GPU compositor.
static __inline int Bc250GdiCompositorPlacement(unsigned long Type, int CpuCompositor, int ApertureOffered,
                                                BC250_GDI_ALLOCATION_POLICY* Policy)
{
    if (Type != 1ul || !CpuCompositor || !ApertureOffered || !Policy) return 0;
    return WddmGdiAllocationPolicy(2ul, 0, 0, Policy);
}

// The placement of one admitted type-0 LB7A allocation whose resource record carries the private group's promise
// that no allocation of it gets a CPU view (surface_resource_private.h, the v4 NO_CPU_ACCESS group). 1 when it
// moved Policy out of the aperture. 0 leaves Policy as Bc250Lb7aAdmit and the record derivation computed it.
//
// WHY. The aperture is system memory reached through the GART. It is there so that a CPU opener can read and
// write the bytes in place, and the shared bit of a type-0 record is what puts a surface in it
// (gdi_private.h, WddmGdiAllocationPolicy). A surface of this group has no CPU view at all to serve, so the
// aperture buys it nothing, and it costs the engine the GART on every read and every write it makes of the
// surface. The local segment needs no such translation, and on GFX11 it also keeps the GL2 cache, which the leaves
// of system memory bypass (vidmm.c, system_mtype_uc). The bandwidth is the same: with unified memory both segments
// are the same memory. The gain of this rule is not measured.
//
// THE APERTURE IS THE ONLY BIT THIS MOVES, and the other three are the argument that it is safe:
//   CpuVisible         is already 0. The no-CPU-access clause of WddmGdiRecordPolicy cleared it when it read
//                      the promise, so this rule takes no mapping away from anybody. It is a precondition
//                      below, not an assignment, so a policy that still has a CPU view is left alone instead.
//   Cached             is already 0. The parser of this group reports no cached CPU hint, and Cached needs
//                      both that hint and the aperture. Also a precondition.
//   AccessedPhysically STAYS AS IT IS, which for a shared type-0 record is 0. That bit is what asks VidMm for
//                      the contiguous physical pages the display core is programmed with, and the display core
//                      never reads this surface: it has no scan-out record, and a record that has one was
//                      placed by WddmGdiScanoutPolicy before this rule sees it and keeps every bit of that
//                      placement. Leaving the bit at 0 also keeps WddmGdiScannable 0, so no answer of the
//                      DirectFlip rule moves in either direction (driver/contract/bc250_direct_flip.h).
//
// WHAT IT DOES NOT REACH. The class is the whole admission, and GPU_ONLY is the class of the v4 group alone, whose
// parser admits the access word NO_CPU_ACCESS and no other. PRIMARY, CPU_READ, SCANOUT, DISPLAYABLE and
// CROSS_ADAPTER records each have a class of their own, so none of them needs a clause here. Standard GDI
// allocations carry no type-0 resource record and are refused by the type. The CPU compositor clause above acts
// on type 1 alone and this one on type 0 alone, so the two can never both fire.
//
// WHY THE CLASS AND NOT THE RECORD BYTES. The alternative was to read the record here, as WddmGdiRecordPolicy
// does. Both questions are "what did the creator say about CPU access", and cpu_view_policy.h is the one place
// that answers it from a record, so a second parse here would be a second derivation of one fact and the two
// could drift apart. The caller already carries the class for the CpuVisibleOnDemand rule (BD-352), so it costs
// nothing to pass. The price of this choice is that a change to Bc250CpuViewClassOfRecord moves the placement
// too; the gate pins the pair, case by case.
static __inline int Bc250GdiLocalWindowPlacement(unsigned long Type, unsigned long CpuViewClass,
                                                 BC250_GDI_ALLOCATION_POLICY* Policy)
{
    if (Type || !Policy || !Policy->Aperture || Policy->CpuVisible || Policy->Cached) return 0;
    if (CpuViewClass != BC250_CPU_VIEW_GPU_ONLY) return 0;
    Policy->Aperture = 0;
    return 1;
}

// For type 0 the record policy requests the aperture for shared surfaces.
// Only v1 and ordinary v2/v3 may give up the CPU view on a GPU desktop,
// and only when shared residency allows demotion to the aperture.
// Legacy alone does not prove a v1 record. Keep the CPU, display and
// cross-adapter classes on their existing paths.
static __inline int Bc250GdiSharedLocalFirst(unsigned long Type, unsigned long Version, unsigned long CpuViewClass,
                                             int ApertureOffered, int DesktopOnGpu, int SharedResidency,
                                             const BC250_GDI_ALLOCATION_POLICY* Policy)
{
    if (Type || !ApertureOffered || !DesktopOnGpu || !SharedResidency || !Policy) return 0;
    if (!Policy->Aperture || !Policy->CpuVisible || Policy->Cached || Policy->AccessedPhysically) return 0;
    if (Version == 1ul) return CpuViewClass == BC250_CPU_VIEW_LEGACY;
    return (Version == 2ul || Version == BC250_SURFACE_RESOURCE_TEXTURE_VERSION) &&
           CpuViewClass == BC250_CPU_VIEW_LB7A_PLAIN;
}
#endif
