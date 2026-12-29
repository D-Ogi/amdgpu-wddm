/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host test for multi-source display stop, POST handover, and zero-MMIO fencing:
 *   - Pure-C driver/kmd/display_lifecycle.h (verified POST target, zero-MMIO fence, multi-OTG VSync/pipe masks,
 *     multi-source StopDevice / StopDeviceAndReleasePostDisplayOwnership / D3 teardown plans, D0 resume,
 *     per-target PathState helpers)
 *   - Real extracted KMD functions: DcnVsyncEnableSynchronized, DcnLinkSurfaceAdopt, DcnRestorePostDisplaySerialized,
 *     DcnCursorOffQuiet, DisplayLifecycleStartReset, and Bc250SystemDisplayEnable (with multi-OTG/pipe hooks). */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "regs.generated.h"
#include "dcn_2_0_1_sh_mask.h"
#include "display_start.h"
#include "display_rotation.h"
#include "vrr_policy.h"
#include "display_lifecycle.h"

typedef int32_t NTSTATUS;
typedef unsigned long ULONG;
typedef long LONG;
typedef unsigned int UINT;
typedef unsigned long long ULONGLONG;
typedef long long LONGLONG;
typedef size_t SIZE_T;
typedef unsigned char UCHAR;
typedef int BOOLEAN;
typedef void* PVOID;
typedef unsigned int D3DDDIFORMAT;
typedef unsigned int D3DDDI_VIDEO_PRESENT_TARGET_ID;
typedef unsigned int D3DKMDT_VIDPN_PRESENT_PATH_ROTATION;
typedef const void* PDXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS;
typedef struct { LONGLONG QuadPart; } PHYSICAL_ADDRESS;
typedef struct { LONGLONG QuadPart; } LARGE_INTEGER;
typedef struct {
    UINT Width, Height, Pitch;
    D3DDDIFORMAT ColorFormat;
    PHYSICAL_ADDRESS PhysicAddress;
    D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId;
} DXGK_DISPLAY_INFORMATION;

#define TRUE 1
#define FALSE 0
#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)
#define UNREFERENCED_PARAMETER(p) ((void)(p))
#define RtlZeroMemory(p, n) memset((p), 0, (n))
#ifndef _In_
#define _In_
#endif
#ifndef _Out_
#define _Out_
#endif
#ifndef _Inout_
#define _Inout_
#endif

#define STATUS_SUCCESS ((NTSTATUS)0)
#define STATUS_UNSUCCESSFUL ((NTSTATUS)0xC0000001L)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)
#define STATUS_DEVICE_NOT_READY ((NTSTATUS)0xC00000A3L)
#define STATUS_IO_TIMEOUT ((NTSTATUS)0xC00000B5L)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BBL)
#define D3DDDI_ID_UNINITIALIZED 0xFFFFFFFFu
#define D3DDDIFMT_UNKNOWN 0u
#define D3DDDIFMT_A8R8G8B8 21u
#define D3DDDIFMT_X8R8G8B8 22u
#define D3DKMDT_VPPR_IDENTITY BC250_VPPR_IDENTITY
#define BC250_CHILD_UID BC250_DISPLAY_FIRST_UID

static LONG InterlockedExchange(volatile LONG* p, LONG v) { LONG old = *p; *p = v; return old; }
static LONG InterlockedCompareExchange(volatile LONG* p, LONG v, LONG e) { LONG old = *p; if (old == e) *p = v; return old; }

#include "otg_vsync.h"

typedef struct _DCN_CURSOR {
    int Present;
} DCN_CURSOR;

typedef struct _BC250_TARGET_COLOR {
    ULONG AdjustedColorimetry[12];
    UINT SdrWhiteLevel;
} BC250_TARGET_COLOR;

typedef struct _BC250_DEVICE {
    void* Mmio;
    void* Framebuffer;
    SIZE_T FramebufferLength;
    void* RuntimeFramebuffer;
    SIZE_T RuntimeFramebufferLength;
    PHYSICAL_ADDRESS RuntimeFramebufferPhysical;
    DXGK_DISPLAY_INFORMATION Post;
    DXGK_DISPLAY_INFORMATION RuntimePost;
    volatile LONG RuntimePostValid;
    volatile LONG RuntimeDisplayChanged;
    volatile LONG StartVisibilityPending;
    volatile LONG CommitBlankPending;
    volatile LONG RetainedPowerPhase;
    volatile LONG DcnVsyncArmed;
    volatile LONG OtgActiveMask;
    BC250_OTG_VSYNC Otg[BC250_OTG_COUNT];
    BC250_DISPLAY_BACKEND DisplayBackend;
    const BC250_DCN_CAPS* DcnCaps;
    BC250_DISPLAY_LIFECYCLE DisplayLifecycle;
    DCN_CURSOR* Cursor;
    BOOLEAN DcnWriteEnabled;
    BOOLEAN VidPnFlipEnabled;
    BOOLEAN SystemDisplayReady;
    ULONG CommittedSourceFormat;
    ULONG CommittedSourceWidth;
    ULONG CommittedSourceHeight;
    volatile LONG CommittedWireBpc;
    volatile LONG CommittedHdr10;
    volatile LONG CommittedVrrActive;
    volatile LONG CommittedVrrMinVTotal;
    volatile LONG CommittedVrrMaxVTotal;
    volatile LONG LastProgrammedVTotalMin;
    volatile LONG LastProgrammedVTotalMax;
    ULONG PendingVrrVTotalMin;
    ULONG PendingVrrVTotalMax;
    BC250_VRR_RANGE CommittedVrrRange;
    BC250_TARGET_TIMING CommittedVrrTiming;
    BC250_TARGET_COLOR TargetColor[BC250_DISPLAY_MAX_TARGETS];
    D3DKMDT_VIDPN_PRESENT_PATH_ROTATION Rotation;
} BC250_DEVICE;

static unsigned checks, failures;
#define CHECK(cond) do { ++checks; if (!(cond)) { ++failures; printf("FAIL line %d: %s\n", __LINE__, #cond); } } while (0)

/* ---- Multi-OTG / multi-pipe MMIO register model for real extracted KMD functions ----------------------------- */
#define TEST_OTG1_GLOBAL_SYNC 0x00011000ul
#define TEST_OTG1_V_TOTAL     0x00011004ul
#define TEST_OTG1_V_TOTAL_MAX 0x00011008ul
#define TEST_OTG1_V_TOTAL_MIN 0x0001100Cul
#define TEST_OTG1_V_TOTAL_CTL 0x00011010ul
#define TEST_CUR1_HUBP_CTL    0x00011020ul
#define TEST_CUR1_CNVC_CTL    0x00011024ul

static ULONG test_otg_global_sync_reg(ULONG k)
{
    if (k == 0u) return BC250_REG_DMU_OTG0_OTG_GLOBAL_SYNC_STATUS;
    if (k == 1u) return TEST_OTG1_GLOBAL_SYNC;
    return 0xFFFFFFFFu;
}
#define BC250_TEST_OTG_GLOBAL_SYNC_REG(k) test_otg_global_sync_reg(k)

static int test_otg_vrr_regs(ULONG k, ULONG* total, ULONG* maxReg, ULONG* minReg, ULONG* ctlReg)
{
    if (k == 0u) {
        *total = BC250_REG_DMU_OTG0_OTG_V_TOTAL;
        *maxReg = BC250_REG_DMU_OTG0_OTG_V_TOTAL_MAX;
        *minReg = BC250_REG_DMU_OTG0_OTG_V_TOTAL_MIN;
        *ctlReg = BC250_REG_DMU_OTG0_OTG_V_TOTAL_CONTROL;
        return 1;
    }
    if (k == 1u) {
        *total = TEST_OTG1_V_TOTAL;
        *maxReg = TEST_OTG1_V_TOTAL_MAX;
        *minReg = TEST_OTG1_V_TOTAL_MIN;
        *ctlReg = TEST_OTG1_V_TOTAL_CTL;
        return 1;
    }
    return 0;
}
#define BC250_TEST_OTG_VRR_REGS(k, t, mx, mn, c) test_otg_vrr_regs((k), (t), (mx), (mn), (c))

static int test_cursor_pipe_regs(ULONG k, ULONG* hubpReg, ULONG* cnvcReg)
{
    if (k == 0u) {
        *hubpReg = BC250_REG_DMU_CURSOR0_0_CURSOR_CONTROL;
        *cnvcReg = BC250_REG_DMU_CNVC_CUR0_CURSOR0_CONTROL;
        return 1;
    }
    if (k == 1u) {
        *hubpReg = TEST_CUR1_HUBP_CTL;
        *cnvcReg = TEST_CUR1_CNVC_CTL;
        return 1;
    }
    return 0;
}
#define BC250_TEST_CURSOR_PIPE_REGS(k, h, c) test_cursor_pipe_regs((k), (h), (c))

typedef struct _TEST_MMIO_MODEL {
    ULONG GlobalSync[2];
    ULONG VTotal[2], VTotalMax[2], VTotalMin[2], VTotalCtl[2];
    ULONG CurHubp[2], CurCnvc[2];
    unsigned Reads;
    unsigned Writes;
    unsigned RestoreCalls;
    unsigned CursorLockCalls;
    ULONG FailWriteReg;
    ULONG FailWriteReg2;
} TEST_MMIO_MODEL;

static TEST_MMIO_MODEL g_mmio;

static ULONG* mmio_slot(ULONG reg)
{
    switch (reg) {
    case BC250_REG_DMU_OTG0_OTG_GLOBAL_SYNC_STATUS: return &g_mmio.GlobalSync[0];
    case TEST_OTG1_GLOBAL_SYNC:                     return &g_mmio.GlobalSync[1];
    case BC250_REG_DMU_OTG0_OTG_V_TOTAL:            return &g_mmio.VTotal[0];
    case TEST_OTG1_V_TOTAL:                         return &g_mmio.VTotal[1];
    case BC250_REG_DMU_OTG0_OTG_V_TOTAL_MAX:        return &g_mmio.VTotalMax[0];
    case TEST_OTG1_V_TOTAL_MAX:                     return &g_mmio.VTotalMax[1];
    case BC250_REG_DMU_OTG0_OTG_V_TOTAL_MIN:        return &g_mmio.VTotalMin[0];
    case TEST_OTG1_V_TOTAL_MIN:                     return &g_mmio.VTotalMin[1];
    case BC250_REG_DMU_OTG0_OTG_V_TOTAL_CONTROL:    return &g_mmio.VTotalCtl[0];
    case TEST_OTG1_V_TOTAL_CTL:                     return &g_mmio.VTotalCtl[1];
    case BC250_REG_DMU_CURSOR0_0_CURSOR_CONTROL:    return &g_mmio.CurHubp[0];
    case TEST_CUR1_HUBP_CTL:                        return &g_mmio.CurHubp[1];
    case BC250_REG_DMU_CNVC_CUR0_CURSOR0_CONTROL:   return &g_mmio.CurCnvc[0];
    case TEST_CUR1_CNVC_CTL:                        return &g_mmio.CurCnvc[1];
    default: return NULL;
    }
}

static NTSTATUS MmioDcnRead(const BC250_DEVICE* d, ULONG reg, ULONG* out)
{
    ULONG* slot = mmio_slot(reg);
    (void)d;
    g_mmio.Reads++;
    if (!slot) return STATUS_INVALID_PARAMETER;
    *out = *slot;
    return STATUS_SUCCESS;
}

static NTSTATUS MmioDcnWriteEx(const BC250_DEVICE* d, ULONG reg, ULONG value, BOOLEAN quiet)
{
    ULONG* slot = mmio_slot(reg);
    (void)d; (void)quiet;
    g_mmio.Writes++;
    if (g_mmio.FailWriteReg == reg || g_mmio.FailWriteReg2 == reg) return STATUS_IO_TIMEOUT;
    if (!slot) return STATUS_INVALID_PARAMETER;
    *slot = value;
    return STATUS_SUCCESS;
}

static DCN_CURSOR* CursorOf(const BC250_DEVICE* d) { return d ? d->Cursor : NULL; }
static BOOLEAN CursorExitWrites(const BC250_DEVICE* d, const DCN_CURSOR* c) { return (d && c && c->Present) ? TRUE : FALSE; }
static NTSTATUS CursorLock(const BC250_DEVICE* d, BOOLEAN lock) { (void)d; (void)lock; g_mmio.CursorLockCalls++; g_mmio.Writes++; return STATUS_SUCCESS; }
static NTSTATUS CursorUpdate(const BC250_DEVICE* d, ULONG reg, ULONG mask, ULONG val)
{
    ULONG cur = 0;
    NTSTATUS st = MmioDcnRead(d, reg, &cur);
    if (!NT_SUCCESS(st)) return st;
    return MmioDcnWriteEx(d, reg, (cur & ~mask) | (val & mask), TRUE);
}

static NTSTATUS DcnRuntimeSurfaceAuthorized(BC250_DEVICE* d, BOOLEAN visible, BOOLEAN serialized,
    const BC250_WRITER_CLAIM* claim)
{
    (void)d; (void)visible; (void)serialized; (void)claim;
    g_mmio.RestoreCalls++;
    g_mmio.Writes++;
    return STATUS_SUCCESS;
}

static NTSTATUS DcnFirmwareSurfaceCore(BC250_DEVICE* d, BOOLEAN visible, BOOLEAN serialized,
    const BC250_WRITER_CLAIM* claim)
{
    (void)d; (void)visible; (void)serialized; (void)claim;
    g_mmio.RestoreCalls++;
    g_mmio.Writes++;
    return STATUS_SUCCESS;
}

static void ModesetRestoreQuiet(BC250_DEVICE* d) { (void)d; }
static BOOLEAN IsPostFormatSupported(D3DDDIFORMAT fmt) { return fmt == D3DDDIFMT_X8R8G8B8 || fmt == D3DDDIFMT_A8R8G8B8; }
static ULONG DisplaySourceWidth(const BC250_DEVICE* d) { return d->Post.Width; }
static ULONG DisplaySourceHeight(const BC250_DEVICE* d) { return d->Post.Height; }
static ULONG DcnRuntimeBridgePitch(const BC250_DEVICE* d) { return d->Post.Pitch; }

/* ACTUAL_KMD_SOURCE */

/* ---- Part 1: Pure display_lifecycle.h tests ----------------------------------------------------------------- */

static BC250_POST_TARGET make_post(unsigned long targetId, unsigned long sourceId, unsigned long otgIndex)
{
    BC250_POST_TARGET t;
    memset(&t, 0, sizeof(t));
    t.Flags = BC250_POST_TARGET_FLAG_CPU_VERIFIED;
    t.TargetId = targetId;
    t.SourceId = sourceId;
    t.OtgIndex = otgIndex;
    t.Width = 1920ul;
    t.Height = 1080ul;
    t.Pitch = 7680ul;
    t.ColorFormat = D3DDDIFMT_X8R8G8B8;
    t.PhysicalAddress = 0x470000000ull;
    t.CpuLength = (unsigned long long)t.Pitch * (unsigned long long)t.Height;
    return t;
}

static void test_post_target_record_and_mutators(void)
{
    BC250_POST_TARGET out, in;

    CHECK(Bc250PostTargetRecord(NULL, NULL) == 0);
    in = make_post(0x250002ul, 1ul, 1ul);
    CHECK(Bc250PostTargetRecord(&out, &in) == 1);
    CHECK((out.Flags & BC250_POST_TARGET_FLAG_VALID) != 0ul);
    CHECK(out.TargetId == 0x250002ul && out.SourceId == 1ul && out.OtgIndex == 1ul);

    /* Drop CPU map preserves verified TargetId & geometry. */
    Bc250PostTargetDropCpuMap(&out);
    CHECK((out.Flags & BC250_POST_TARGET_FLAG_VALID) != 0ul);
    CHECK((out.Flags & BC250_POST_TARGET_FLAG_CPU_VERIFIED) == 0ul);
    CHECK(out.CpuLength == 0ull && out.TargetId == 0x250002ul && out.Width == 1920ul);

    /* InvalidateRuntime clears VALID, RUNTIME, and ColorFormat so stale runtime format never masquerades as firmware POST. */
    out.Flags |= BC250_POST_TARGET_FLAG_RUNTIME;
    out.ColorFormat = D3DDDIFMT_A8R8G8B8;
    Bc250PostTargetInvalidateRuntime(&out, 0);
    CHECK(out.Flags == 0ul && out.ColorFormat == 0ul && out.TargetId == 0ul);
    in = make_post(0x250002ul, 1ul, 1ul);
    CHECK(Bc250PostTargetRecord(&out, &in) == 1);
    out.Flags |= BC250_POST_TARGET_FLAG_RUNTIME;
    Bc250PostTargetInvalidateRuntime(&out, 1);
    CHECK(out.Flags == 0ul && out.ColorFormat == 0ul && out.TargetId == 0ul);

    /* Negative boundary rejections (each must clear out and return 0). */
    in = make_post(0ul, 0ul, 0ul);
    CHECK(Bc250PostTargetRecord(&out, &in) == 0 && out.Flags == 0ul && out.TargetId == 0ul);
    in = make_post(BC250_DISPLAY_TARGET_UNINITIALIZED, 0ul, 0ul);
    CHECK(Bc250PostTargetRecord(&out, &in) == 0 && out.Flags == 0ul);
    in = make_post(0x250001ul, BC250_SCANOUT_SOURCES, 0ul);
    CHECK(Bc250PostTargetRecord(&out, &in) == 0 && out.Flags == 0ul);
    in = make_post(0x250001ul, 0ul, 32ul);
    CHECK(Bc250PostTargetRecord(&out, &in) == 0 && out.Flags == 0ul);
    in = make_post(0x250001ul, 0ul, 0ul); in.Width = 0ul;
    CHECK(Bc250PostTargetRecord(&out, &in) == 0);
    in = make_post(0x250001ul, 0ul, 0ul); in.Height = 0ul;
    CHECK(Bc250PostTargetRecord(&out, &in) == 0);
    in = make_post(0x250001ul, 0ul, 0ul); in.Pitch = 7676ul; /* < Width * 4 */
    CHECK(Bc250PostTargetRecord(&out, &in) == 0);
    in = make_post(0x250001ul, 0ul, 0ul); in.PhysicalAddress = 0ull;
    CHECK(Bc250PostTargetRecord(&out, &in) == 0);
    in = make_post(0x250001ul, 0ul, 0ul); in.CpuLength -= 1ull;
    CHECK(Bc250PostTargetRecord(&out, &in) == 0);

    /* Single-child firmware UID mapping: every previous-owner TargetId maps to our sole child UID. */
    {
        static const unsigned long prevIds[] = {
            0ul, 1ul, 0x250000ul, 0x250001ul, 0x250002ul, 0x250005ul, 0x450000ul, BC250_DISPLAY_TARGET_UNINITIALIZED
        };
        const unsigned long own = Bc250DisplayChildUid(BC250_DISPLAY_BACKEND_DCN_2_01, &Bc250DcnCaps201);
        unsigned k;

        CHECK(own == BC250_DISPLAY_FIRST_UID);
        CHECK(Bc250DisplayChildUid(BC250_DISPLAY_BACKEND_DCN_3_1_4, NULL) == 0ul);
        for (k = 0u; k < sizeof(prevIds) / sizeof(prevIds[0]); k++) {
            BC250_DISPLAY_LIFECYCLE lc;
            BC250_POST_HANDOVER_QUERY q;
            unsigned long target = 0ul;

            CHECK(Bc250PostTargetNormalizeUid(prevIds[k], own) == own);
            CHECK(Bc250PostTargetResolveFirmwareUid(1u, prevIds[k], 0) == own);
            Bc250DisplayLifecycleReset(&lc);
            in = make_post(Bc250PostTargetNormalizeUid(prevIds[k], own), 0ul, 0ul);
            CHECK(Bc250PostTargetRecord(&lc.PostTarget, &in) == 1);
            memset(&q, 0, sizeof(q));
            q.RequestedTargetId = own;
            q.FallbackTargetId = own;
            q.HasFirmwarePost = 1;
            q.Width = 1920ul; q.Height = 1080ul; q.Pitch = 7680ul; q.ColorFormat = D3DDDIFMT_X8R8G8B8;
            q.PhysicalAddress = 0x470000000ull;
            CHECK(Bc250PostTargetAdmitSystemDisplay(&lc, BC250_POWER_ACTIVE, own, own, &target) == BC250_POST_HANDOVER_OK);
            CHECK(target == own);
            CHECK(Bc250PostTargetResolveHandover(&lc.PostTarget, &q, &target) == BC250_POST_HANDOVER_OK);
            CHECK(target == own);
            q.RequestedTargetId = BC250_DISPLAY_TARGET_UNINITIALIZED;
            CHECK(Bc250PostTargetResolveHandover(&lc.PostTarget, &q, &target) == BC250_POST_HANDOVER_OK);
            CHECK(target == own);
        }
        CHECK(Bc250PostTargetNormalizeUid(0x250002ul, 0ul) == 0ul);
    }

    /* Multi-child firmware POST refuses without hardware-verified owned route; runtime preserves verified secondary. */
    {
        BC250_DISPLAY_LIFECYCLE lc;
        BC250_POST_HANDOVER_QUERY q;
        unsigned long target = 0ul;

        CHECK(Bc250PostTargetResolveFirmwareUid(0u, 0x250001ul, 1) == 0ul);
        CHECK(Bc250PostTargetResolveFirmwareUid(2u, 0x250001ul, 0) == 0ul);
        CHECK(Bc250PostTargetResolveFirmwareUid(2u, 0x250002ul, 0) == 0ul);
        CHECK(Bc250PostTargetResolveFirmwareUid(2u, 0x250002ul, 1) == 0x250002ul);
        CHECK(Bc250PostTargetResolveFirmwareUid(2u, 0x250005ul, 1) == 0ul);
        CHECK(Bc250PostTargetResolveFirmwareUid(2u, 0x450000ul, 1) == 0ul);

        /* Multi-child unverified firmware POST records nothing and explicitly refuses handover & bugcheck display. */
        Bc250DisplayLifecycleReset(&lc);
        in = make_post(Bc250PostTargetResolveFirmwareUid(2u, 0x250002ul, 0), 1ul, 1ul);
        CHECK(Bc250PostTargetRecord(&lc.PostTarget, &in) == 0);
        memset(&q, 0, sizeof(q));
        q.RequestedTargetId = BC250_DISPLAY_TARGET_UNINITIALIZED;
        q.FallbackTargetId = 0ul; /* multi-child has no sole-child fallback */
        q.HasFirmwarePost = 1;
        q.Width = 1920ul; q.Height = 1080ul; q.Pitch = 7680ul; q.PhysicalAddress = 0x470000000ull;
        CHECK(Bc250PostTargetResolveHandover(&lc.PostTarget, &q, &target) == BC250_POST_HANDOVER_NO_POST);
        CHECK(Bc250PostTargetAdmitSystemDisplay(&lc, BC250_POWER_ACTIVE, 0x250001ul, 0ul, &target) == BC250_POST_HANDOVER_NO_POST);

        /* Runtime target normalization preserves verified secondary target on multi-child and refuses foreign UIDs. */
        CHECK(Bc250PostTargetNormalizeRuntimeUid(2u, 0x250002ul) == 0x250002ul);
        CHECK(Bc250PostTargetNormalizeRuntimeUid(2u, 0x250001ul) == 0x250001ul);
        CHECK(Bc250PostTargetNormalizeRuntimeUid(2u, 0x250005ul) == 0ul);
        CHECK(Bc250PostTargetNormalizeRuntimeUid(2u, 0x450000ul) == 0ul);
        CHECK(Bc250PostTargetNormalizeRuntimeUid(2u, 0ul) == 0ul);
        CHECK(Bc250PostTargetNormalizeRuntimeUid(1u, 0x250002ul) == BC250_DISPLAY_FIRST_UID);
        CHECK(Bc250PostTargetNormalizeRuntimeUid(0u, 0x250001ul) == 0ul);
    }
}

static void test_handover_and_system_display_admission(void)
{
    BC250_DISPLAY_LIFECYCLE lc;
    BC250_POST_TARGET rec = make_post(0x250002ul, 1ul, 1ul);
    BC250_POST_HANDOVER_QUERY q;
    unsigned long target = 0ul;
    const long blockedPhases[] = {
        BC250_POWER_SUSPENDING, BC250_POWER_SUSPENDED, BC250_POWER_RESTORING,
        BC250_POWER_FAILED, BC250_POWER_SUSPENDED_UNSAVED
    };
    const unsigned long fences[] = {
        BC250_DISPLAY_FENCE_ACCESS_LOST, BC250_DISPLAY_FENCE_D3_POWER, BC250_DISPLAY_FENCE_STOPPED
    };
    unsigned i;

    Bc250DisplayLifecycleReset(&lc);
    CHECK(Bc250PostTargetRecord(&lc.PostTarget, &rec) == 1);

    /* Target-1 verified handover: exact match and UNINITIALIZED both resolve to 0x250002. */
    memset(&q, 0, sizeof(q));
    q.RequestedTargetId = 0x250002ul;
    q.FallbackTargetId = 0x250001ul;
    q.HasFirmwarePost = 1;
    q.Width = 1920ul; q.Height = 1080ul; q.Pitch = 7680ul; q.PhysicalAddress = 0x470000000ull;
    CHECK(Bc250PostTargetResolveHandover(&lc.PostTarget, &q, &target) == BC250_POST_HANDOVER_OK);
    CHECK(target == 0x250002ul);

    q.RequestedTargetId = BC250_DISPLAY_TARGET_UNINITIALIZED;
    CHECK(Bc250PostTargetResolveHandover(&lc.PostTarget, &q, &target) == BC250_POST_HANDOVER_OK);
    CHECK(target == 0x250002ul);

    /* Requesting target 0 when target 1 owns POST must fail with TARGET_MISMATCH. */
    q.RequestedTargetId = 0x250001ul;
    CHECK(Bc250PostTargetResolveHandover(&lc.PostTarget, &q, &target) == BC250_POST_HANDOVER_TARGET_MISMATCH);
    CHECK(target == 0ul);
    CHECK(strcmp(Bc250PostHandoverFailureText(0, 2, 6, BC250_POST_HANDOVER_TARGET_MISMATCH, 0),
                 "the requested target does not own POST") == 0);

    /* No firmware and no runtime POST -> NO_POST (zero fabricated surface). */
    q.RequestedTargetId = 0x250002ul;
    q.HasFirmwarePost = 0; q.RuntimePostValid = 0;
    CHECK(Bc250PostTargetResolveHandover(&lc.PostTarget, &q, &target) == BC250_POST_HANDOVER_NO_POST);

    /* Zero geometry or mismatched color format -> INVALID_SURFACE. */
    q.HasFirmwarePost = 1; q.Width = 0ul;
    CHECK(Bc250PostTargetResolveHandover(&lc.PostTarget, &q, &target) == BC250_POST_HANDOVER_INVALID_SURFACE);
    q.Width = 1920ul; q.ColorFormat = D3DDDIFMT_A8R8G8B8;
    CHECK(Bc250PostTargetResolveHandover(&lc.PostTarget, &q, &target) == BC250_POST_HANDOVER_INVALID_SURFACE);
    q.ColorFormat = D3DDDIFMT_X8R8G8B8;
    CHECK(Bc250PostTargetResolveHandover(&lc.PostTarget, &q, &target) == BC250_POST_HANDOVER_OK);

    /* SystemDisplay admission: target 1 admitted in ACTIVE/unfenced; target 0 rejected; all D3/fences rejected. */
    CHECK(Bc250PostTargetAdmitSystemDisplay(&lc, BC250_POWER_ACTIVE, 0x250002ul, 0x250001ul, &target) == BC250_POST_HANDOVER_OK);
    CHECK(target == 0x250002ul);
    CHECK(Bc250PostTargetAdmitSystemDisplay(&lc, BC250_POWER_ACTIVE, BC250_DISPLAY_TARGET_UNINITIALIZED, 0x250001ul, &target) == BC250_POST_HANDOVER_OK);
    CHECK(target == 0x250002ul);
    CHECK(Bc250PostTargetAdmitSystemDisplay(&lc, BC250_POWER_ACTIVE, 0x250001ul, 0x250001ul, &target) == BC250_POST_HANDOVER_TARGET_MISMATCH);

    for (i = 0; i < sizeof(blockedPhases) / sizeof(blockedPhases[0]); i++) {
        CHECK(Bc250DisplayZeroMmioBlocked(blockedPhases[i], BC250_DISPLAY_FENCE_NONE, 0) == 1);
        CHECK(Bc250PostTargetAdmitSystemDisplay(&lc, blockedPhases[i], 0x250002ul, 0x250001ul, &target) == BC250_POST_HANDOVER_FENCED);
    }
    for (i = 0; i < sizeof(fences) / sizeof(fences[0]); i++) {
        Bc250DisplayLifecycleSetFence(&lc, fences[i]);
        CHECK(Bc250DisplayZeroMmioBlocked(BC250_POWER_ACTIVE, lc.AccessLostFence, 0) == 1);
        CHECK(Bc250PostTargetAdmitSystemDisplay(&lc, BC250_POWER_ACTIVE, 0x250002ul, 0x250001ul, &target) == BC250_POST_HANDOVER_FENCED);
        Bc250DisplayLifecycleClearFence(&lc, fences[i]);
    }
    CHECK(Bc250DisplayZeroMmioBlocked(BC250_POWER_ACTIVE, BC250_DISPLAY_FENCE_NONE, 1) == 1);
    CHECK(Bc250DisplayZeroMmioBlocked(BC250_POWER_ACTIVE, BC250_DISPLAY_FENCE_NONE, 0) == 0);
}

static void test_masks_reset_and_path_state(void)
{
    BC250_DISPLAY_LIFECYCLE lc;
    BC250_POST_TARGET rec = make_post(0x250002ul, 1ul, 1ul);
    unsigned long states[BC250_DISPLAY_MAX_TARGETS];

    /* Bit limit clamping. */
    CHECK(Bc250DisplayLifecycleOtgBitLimit(0ul) == 0ul);
    CHECK(Bc250DisplayLifecycleOtgBitLimit(1ul) == 0x1ul);
    CHECK(Bc250DisplayLifecycleOtgBitLimit(4ul) == 0xFul);
    CHECK(Bc250DisplayLifecycleOtgBitLimit(32ul) == ~0ul);

    /* VSync masks: multi-OTG, disable union Active|Armed, zero fallback to OTG 0, count clamp. */
    CHECK(Bc250DisplayLifecycleVsyncMask(0x3ul, 0x0ul, 4ul, 1) == 0x3ul);
    CHECK(Bc250DisplayLifecycleVsyncMask(0x5ul, 0x0ul, 4ul, 1) == 0x5ul);
    CHECK(Bc250DisplayLifecycleVsyncMask(0xFul, 0x0ul, 2ul, 1) == 0x3ul);
    CHECK(Bc250DisplayLifecycleVsyncMask(0x0ul, 0x0ul, 4ul, 1) == 0x1ul);
    CHECK(Bc250DisplayLifecycleVsyncMask(0x1ul, 0x2ul, 4ul, 0) == 0x3ul); /* unbound OTG 1 still armed -> disarmed */
    CHECK(Bc250DisplayLifecycleVsyncMask(0x0ul, 0x2ul, 4ul, 0) == 0x2ul);
    CHECK(Bc250DisplayLifecycleVsyncMask(0x0ul, 0x0ul, 0ul, 0) == 0x0ul);

    /* Active pipe masks. */
    CHECK(Bc250DisplayLifecycleActivePipeMask(0x3ul, 4ul) == 0x3ul);
    CHECK(Bc250DisplayLifecycleActivePipeMask(0xFul, 2ul) == 0x3ul);
    CHECK(Bc250DisplayLifecycleActivePipeMask(0x0ul, 4ul) == 0x1ul);
    CHECK(Bc250DisplayLifecycleActivePipeMask(0x3ul, 0ul) == 0x0ul);

    /* Per-target DPMS, sibling-running check, multi-source visibility, and writer gate protocol. */
    {
        unsigned long e0, e1;
        Bc250DisplayLifecycleReset(&lc);
        CHECK(Bc250DisplayTargetDpmsOffMask(&lc) == 0ul && lc.TargetVisibleMask == 0ul);
        CHECK(Bc250DisplayTargetIsDpmsOff(&lc, 0ul) == 0 && Bc250DisplayTargetIsDpmsOff(&lc, 1ul) == 0);
        Bc250DisplayTargetSetDpms(&lc, 0ul, 0);
        CHECK(Bc250DisplayTargetDpmsOffMask(&lc) == 0x1ul);
        CHECK(Bc250DisplayTargetIsDpmsOff(&lc, 0ul) == 1 && Bc250DisplayTargetIsDpmsOff(&lc, 1ul) == 0);
        CHECK(Bc250DisplayHasSiblingRunningTarget(0x3ul, Bc250DisplayTargetDpmsOffMask(&lc), 0ul) == 1);
        CHECK(Bc250DisplayHasSiblingRunningTarget(0x1ul, Bc250DisplayTargetDpmsOffMask(&lc), 0ul) == 0);
        Bc250DisplayTargetSetDpms(&lc, 1ul, 0);
        CHECK(Bc250DisplayTargetDpmsOffMask(&lc) == 0x3ul);
        CHECK(Bc250DisplayHasSiblingRunningTarget(0x3ul, Bc250DisplayTargetDpmsOffMask(&lc), 0ul) == 0);
        Bc250DisplayTargetSetDpms(&lc, 0ul, 1);
        CHECK(Bc250DisplayTargetDpmsOffMask(&lc) == 0x2ul);
        CHECK(Bc250DisplayTargetIsDpmsOff(&lc, 0ul) == 0 && Bc250DisplayTargetIsDpmsOff(&lc, 1ul) == 1);
        /* Target 1 (slot 1) running alone on any OTG: ActiveTargetMask == 0x2ul -> DPMS off has no sibling. */
        CHECK(Bc250DisplayHasSiblingRunningTarget(0x2ul, Bc250DisplayTargetDpmsOffMask(&lc), 1ul) == 0);
        CHECK(Bc250DisplayHasSiblingRunningTarget(0x2ul, 0ul, 1ul) == 0);
        CHECK(Bc250DisplayHasSiblingRunningTarget(0x2ul, 0ul, 0ul) == 1);

        CHECK(Bc250DisplayAllSourcesBlanked(&lc, 0, 1) == 1);
        Bc250DisplaySetSourceVisible(&lc, 1ul, 1);
        CHECK(Bc250DisplayAllSourcesBlanked(&lc, 0, 1) == 0);
        Bc250DisplayClearSourceVisibility(&lc);
        CHECK(Bc250DisplayAllSourcesBlanked(&lc, 0, 1) == 1);
        CHECK(Bc250DisplayAllSourcesBlanked(&lc, 1, 1) == 0);
        CHECK(Bc250DisplayAllSourcesBlanked(&lc, 0, 0) == 0);

        CHECK(Bc250WriterGateAdmits(&lc.WriterGate, 1ul) == 1);
        e0 = Bc250WriterGateEnsureEpoch(&lc.WriterGate);
        CHECK(e0 != 0ul && Bc250WriterGateEpochMatches(&lc.WriterGate, e0) == 1);
        Bc250WriterGateClose(&lc.WriterGate, BC250_WRITER_BARRIER_D3, BC250_WRITER_KIND_BIT(7ul));
        CHECK(Bc250WriterGateAdmits(&lc.WriterGate, 1ul) == 0);
        CHECK(Bc250WriterGateAdmits(&lc.WriterGate, 7ul) == 1);
        Bc250WriterGateClose(&lc.WriterGate, BC250_WRITER_BARRIER_TDR, 0ul);
        CHECK(Bc250WriterGateAdmits(&lc.WriterGate, 7ul) == 0);
        e1 = Bc250WriterGateAdvanceEpoch(&lc.WriterGate);
        CHECK(e1 != e0 && e1 != 0ul && Bc250WriterGateEpochMatches(&lc.WriterGate, e0) == 0 &&
              Bc250WriterGateEpochMatches(&lc.WriterGate, e1) == 1);
        CHECK(Bc250WriterGateNextEpoch(0xFFFFFFFFul) == 1ul);
        Bc250WriterGateOpen(&lc.WriterGate, BC250_WRITER_BARRIER_D3);
        CHECK(lc.WriterGate.AdmissionClosed == BC250_WRITER_BARRIER_TDR);
        Bc250WriterGateOpen(&lc.WriterGate, BC250_WRITER_BARRIER_TDR);
        CHECK(lc.WriterGate.AdmissionClosed == BC250_WRITER_BARRIER_NONE &&
              lc.WriterGate.ExemptOwnerKind == 0ul &&
              Bc250WriterGateAdmits(&lc.WriterGate, 1ul) == 1);
        Bc250WriterGateSetSyncUncertain(&lc.WriterGate, BC250_SYNC_UNCERTAIN_BEFORE_CB);
        CHECK(Bc250WriterGateIsSyncUncertain(&lc.WriterGate) == 1);
        CHECK(Bc250DisplayReadyPictureAllowed(&lc) == 0);
        Bc250WriterGateClearSyncUncertain(&lc.WriterGate);
        CHECK(Bc250WriterGateIsSyncUncertain(&lc.WriterGate) == 0);
        CHECK(Bc250DisplayReadyPictureAllowed(&lc) == 1);
        Bc250DisplayLifecycleSetFence(&lc, BC250_DISPLAY_FENCE_ACCESS_LOST);
        CHECK(Bc250DisplayReadyPictureAllowed(&lc) == 0);
        CHECK(Bc250DisplayReadyPictureAllowed(0) == 0);
        Bc250DisplayLifecycleReset(&lc);
        CHECK(Bc250DisplayReadyPictureAllowed(&lc) == 1);
    }

    /* Lifecycle reset clears all state cleanly. */
    Bc250DisplayLifecycleReset(&lc);
    CHECK(Bc250PostTargetRecord(&lc.PostTarget, &rec) == 1);
    Bc250DisplayLifecycleSetFence(&lc, BC250_DISPLAY_FENCE_STOPPED | BC250_DISPLAY_FENCE_ACCESS_LOST);
    lc.VsyncArmedMask = 0x3ul;
    Bc250DisplayLifecycleReset(&lc);
    CHECK(lc.PostTarget.Flags == 0ul && lc.PostTarget.TargetId == 0ul &&
          lc.AccessLostFence == BC250_DISPLAY_FENCE_NONE && lc.VsyncArmedMask == 0ul);

    /* Per-target PathState bounds checks. */
    Bc250DisplayPathStateReset(states, BC250_DISPLAY_MAX_TARGETS);
    Bc250DisplayPathStateSet(states, BC250_DISPLAY_MAX_TARGETS, 0, 2ul);
    Bc250DisplayPathStateSet(states, BC250_DISPLAY_MAX_TARGETS, 1, 1ul);
    Bc250DisplayPathStateSet(states, BC250_DISPLAY_MAX_TARGETS, -1, 2ul);
    Bc250DisplayPathStateSet(states, BC250_DISPLAY_MAX_TARGETS, (int)BC250_DISPLAY_MAX_TARGETS, 2ul);
    CHECK(Bc250DisplayPathStateGet(states, BC250_DISPLAY_MAX_TARGETS, 0) == 2ul);
    CHECK(Bc250DisplayPathStateGet(states, BC250_DISPLAY_MAX_TARGETS, 1) == 1ul);
    CHECK(Bc250DisplayPathStateGet(states, BC250_DISPLAY_MAX_TARGETS, -1) == 0ul);
    CHECK(Bc250DisplayPathStateGet(states, BC250_DISPLAY_MAX_TARGETS, (int)BC250_DISPLAY_MAX_TARGETS) == 0ul);
    Bc250DisplayPathStateReset(states, BC250_DISPLAY_MAX_TARGETS);
    CHECK(states[0] == 0ul && states[1] == 0ul && states[2] == 0ul && states[3] == 0ul);
}

static void test_multisource_stop_handover_and_d3(void)
{
    BC250_DISPLAY_LIFECYCLE lc;
    BC250_STOP_SOURCE_STATE srcs[BC250_SCANOUT_SOURCES];
    BC250_STOP_REQUEST req;
    BC250_STOP_PLAN plan;
    BC250_POST_TARGET rec;

    /* 1. Single-source POST on source 0. */
    Bc250DisplayLifecycleReset(&lc);
    rec = make_post(0x250001ul, 0ul, 0ul);
    CHECK(Bc250PostTargetRecord(&lc.PostTarget, &rec) == 1);
    memset(srcs, 0, sizeof(srcs));
    srcs[0].Active = 1ul; srcs[0].TargetId = 0x250001ul; srcs[0].OtgIndex = 0ul;
    req.Mode = BC250_STOP_MODE_POST_RELEASE; req.RequestedTargetId = 0x250001ul;
    req.SourceCount = 1ul; req.Sources = srcs;
    CHECK(Bc250DisplayPlanStop(&lc, &req, &plan) == 1);
    CHECK(plan.HandoverVerdict == BC250_POST_HANDOVER_OK && !plan.AlreadyStopped);
    CHECK(plan.PreservedSourceId == 0ul && plan.PreservedTargetId == 0x250001ul && plan.PreservedOtgIndex == 0ul);
    CHECK(plan.PreservedSourceMask == 0x1ul && plan.PreservedOtgMask == 0x1ul);
    CHECK(plan.TeardownSourceMask == 0ul && plan.TeardownOtgMask == 0ul && plan.TeardownCount == 0ul);
    CHECK(plan.SourceAction[0] == BC250_SOURCE_STOP_PRESERVE_POST);

    /* 2. Single-source POST on non-zero source 1 (source 0 inactive). */
    Bc250DisplayLifecycleReset(&lc);
    rec = make_post(0x250002ul, 1ul, 1ul);
    CHECK(Bc250PostTargetRecord(&lc.PostTarget, &rec) == 1);
    memset(srcs, 0, sizeof(srcs));
    srcs[1].Active = 1ul; srcs[1].TargetId = 0x250002ul; srcs[1].OtgIndex = 1ul;
    req.Mode = BC250_STOP_MODE_POST_RELEASE; req.RequestedTargetId = BC250_DISPLAY_TARGET_UNINITIALIZED;
    req.SourceCount = 2ul; req.Sources = srcs;
    CHECK(Bc250DisplayPlanStop(&lc, &req, &plan) == 1);
    CHECK(plan.HandoverVerdict == BC250_POST_HANDOVER_OK);
    CHECK(plan.PreservedSourceId == 1ul && plan.PreservedTargetId == 0x250002ul && plan.PreservedOtgIndex == 1ul);
    CHECK(plan.PreservedSourceMask == 0x2ul && plan.PreservedOtgMask == 0x2ul);
    CHECK(plan.TeardownSourceMask == 0ul && plan.TeardownCount == 0ul);
    CHECK(plan.SourceAction[0] == BC250_SOURCE_STOP_NONE && plan.SourceAction[1] == BC250_SOURCE_STOP_PRESERVE_POST);

    /* 3. 2-source handover keeping source 0 (tearing down source 1). */
    Bc250DisplayLifecycleReset(&lc);
    rec = make_post(0x250001ul, 0ul, 0ul);
    CHECK(Bc250PostTargetRecord(&lc.PostTarget, &rec) == 1);
    memset(srcs, 0, sizeof(srcs));
    srcs[0].Active = 1ul; srcs[0].TargetId = 0x250001ul; srcs[0].OtgIndex = 0ul;
    srcs[1].Active = 1ul; srcs[1].TargetId = 0x250002ul; srcs[1].OtgIndex = 1ul;
    req.Mode = BC250_STOP_MODE_POST_RELEASE; req.RequestedTargetId = 0x250001ul;
    req.SourceCount = 2ul; req.Sources = srcs;
    CHECK(Bc250DisplayPlanStop(&lc, &req, &plan) == 1);
    CHECK(plan.HandoverVerdict == BC250_POST_HANDOVER_OK);
    CHECK(plan.PreservedSourceId == 0ul && plan.PreservedSourceMask == 0x1ul && plan.PreservedOtgMask == 0x1ul);
    CHECK(plan.TeardownSourceMask == 0x2ul && plan.TeardownOtgMask == 0x2ul && plan.TeardownCount == 1ul);
    CHECK(plan.TeardownOrder[0] == 1ul);
    CHECK(plan.SourceAction[0] == BC250_SOURCE_STOP_PRESERVE_POST && plan.SourceAction[1] == BC250_SOURCE_STOP_TEARDOWN);

    /* 4. 2-source handover keeping source 1 (tearing down source 0). */
    Bc250DisplayLifecycleReset(&lc);
    rec = make_post(0x250002ul, 1ul, 1ul);
    CHECK(Bc250PostTargetRecord(&lc.PostTarget, &rec) == 1);
    req.RequestedTargetId = 0x250002ul;
    CHECK(Bc250DisplayPlanStop(&lc, &req, &plan) == 1);
    CHECK(plan.HandoverVerdict == BC250_POST_HANDOVER_OK);
    CHECK(plan.PreservedSourceId == 1ul && plan.PreservedTargetId == 0x250002ul && plan.PreservedOtgIndex == 1ul);
    CHECK(plan.PreservedSourceMask == 0x2ul && plan.PreservedOtgMask == 0x2ul);
    CHECK(plan.TeardownSourceMask == 0x1ul && plan.TeardownOtgMask == 0x1ul && plan.TeardownCount == 1ul);
    CHECK(plan.TeardownOrder[0] == 0ul);
    CHECK(plan.SourceAction[0] == BC250_SOURCE_STOP_TEARDOWN && plan.SourceAction[1] == BC250_SOURCE_STOP_PRESERVE_POST);

    /* 5. 4-source (BC250_SCANOUT_SOURCES) handover keeping source 2; SourceCount > max is clamped cleanly. */
    Bc250DisplayLifecycleReset(&lc);
    rec = make_post(0x250003ul, 2ul, 2ul);
    CHECK(Bc250PostTargetRecord(&lc.PostTarget, &rec) == 1);
    for (unsigned long s = 0ul; s < BC250_SCANOUT_SOURCES; s++) {
        srcs[s].Active = 1ul;
        srcs[s].TargetId = BC250_DISPLAY_FIRST_UID + s;
        srcs[s].OtgIndex = s;
    }
    req.RequestedTargetId = BC250_DISPLAY_TARGET_UNINITIALIZED;
    req.SourceCount = BC250_SCANOUT_SOURCES + 5ul;
    CHECK(Bc250DisplayPlanStop(&lc, &req, &plan) == 1);
    CHECK(plan.HandoverVerdict == BC250_POST_HANDOVER_OK);
    CHECK(plan.PreservedSourceId == 2ul && plan.PreservedSourceMask == 0x4ul && plan.PreservedOtgMask == 0x4ul);
    CHECK(plan.TeardownSourceMask == 0xBul && plan.TeardownOtgMask == 0xBul && plan.TeardownCount == 3ul);
    CHECK(plan.TeardownOrder[0] == 0ul && plan.TeardownOrder[1] == 1ul && plan.TeardownOrder[2] == 3ul);

    /* 6. POST target NOT in active set -> NO_POST, ALL active sources torn down. */
    Bc250DisplayLifecycleReset(&lc);
    rec = make_post(0x250003ul, 2ul, 2ul);
    CHECK(Bc250PostTargetRecord(&lc.PostTarget, &rec) == 1);
    memset(srcs, 0, sizeof(srcs));
    srcs[0].Active = 1ul; srcs[0].TargetId = 0x250001ul; srcs[0].OtgIndex = 0ul;
    srcs[1].Active = 1ul; srcs[1].TargetId = 0x250002ul; srcs[1].OtgIndex = 1ul;
    req.Mode = BC250_STOP_MODE_POST_RELEASE; req.RequestedTargetId = 0x250003ul; req.SourceCount = 2ul;
    CHECK(Bc250DisplayPlanStop(&lc, &req, &plan) == 1);
    CHECK(plan.HandoverVerdict == BC250_POST_HANDOVER_NO_POST);
    CHECK(plan.PreservedSourceId == BC250_DISPLAY_SOURCE_UNINITIALIZED && plan.PreservedSourceMask == 0ul);
    CHECK(plan.TeardownSourceMask == 0x3ul && plan.TeardownOtgMask == 0x3ul && plan.TeardownCount == 2ul);

    /* 7. Ordinary StopDevice without POST -> ALL active sources torn down. */
    req.Mode = BC250_STOP_MODE_ORDINARY; req.RequestedTargetId = BC250_DISPLAY_TARGET_UNINITIALIZED;
    lc.VsyncArmedMask = 0x3ul;
    CHECK(Bc250DisplayPlanStop(&lc, &req, &plan) == 1);
    CHECK(plan.HandoverVerdict == BC250_POST_HANDOVER_OK && plan.PreservedSourceMask == 0ul);
    CHECK(plan.TeardownSourceMask == 0x3ul && plan.TeardownOtgMask == 0x3ul && plan.TeardownCount == 2ul);
    CHECK(Bc250DisplayApplyStopPlan(&lc, &plan) == 1);
    CHECK(lc.VsyncArmedMask == 0ul && (lc.AccessLostFence & BC250_DISPLAY_FENCE_STOPPED) != 0ul);
    CHECK((lc.PostTarget.Flags & BC250_POST_TARGET_FLAG_CPU_VERIFIED) == 0ul);

    /* 8. Idempotent double-stop: second plan has AlreadyStopped == 1, 0 teardowns, apply is no-op. */
    CHECK(Bc250DisplayPlanStop(&lc, &req, &plan) == 1);
    CHECK(plan.AlreadyStopped == 1 && plan.TeardownCount == 0ul && plan.TeardownSourceMask == 0ul);
    CHECK(Bc250DisplayApplyStopPlan(&lc, &plan) == 0);
    req.Mode = BC250_STOP_MODE_POST_RELEASE;
    CHECK(Bc250DisplayPlanStop(&lc, &req, &plan) == 1);
    CHECK(plan.AlreadyStopped == 1 && plan.HandoverVerdict == BC250_POST_HANDOVER_FENCED);

    /* 9. D3 suspend / idempotent D3 / D0 resume transitions. */
    Bc250DisplayLifecycleReset(&lc);
    lc.VsyncArmedMask = 0x3ul;
    req.Mode = BC250_STOP_MODE_D3_SUSPEND; req.SourceCount = 2ul; req.Sources = srcs;
    CHECK(Bc250DisplayPlanStop(&lc, &req, &plan) == 1);
    CHECK(!plan.AlreadyStopped && plan.TeardownSourceMask == 0x3ul && plan.PreservedSourceMask == 0ul);
    CHECK(Bc250DisplayApplyStopPlan(&lc, &plan) == 1);
    CHECK(lc.VsyncArmedMask == 0ul && (lc.AccessLostFence & BC250_DISPLAY_FENCE_D3_POWER) != 0ul);
    CHECK(Bc250DisplayZeroMmioBlocked(BC250_POWER_ACTIVE, lc.AccessLostFence, 0) == 1);
    /* Second D3 while already D3-fenced is idempotent. */
    CHECK(Bc250DisplayPlanStop(&lc, &req, &plan) == 1 && plan.AlreadyStopped == 1);
    CHECK(Bc250DisplayApplyStopPlan(&lc, &plan) == 0);
    /* D0 resume blocked while phase != ACTIVE, succeeds on ACTIVE, blocked if ACCESS_LOST is also set. */
    CHECK(Bc250DisplayLifecycleResumeD0(&lc, BC250_POWER_RESTORING) == 0);
    CHECK((lc.AccessLostFence & BC250_DISPLAY_FENCE_D3_POWER) != 0ul);
    CHECK(Bc250DisplayLifecycleResumeD0(&lc, BC250_POWER_ACTIVE) == 1);
    CHECK(lc.AccessLostFence == BC250_DISPLAY_FENCE_NONE);
    CHECK(Bc250DisplayZeroMmioBlocked(BC250_POWER_ACTIVE, lc.AccessLostFence, 0) == 0);

    Bc250DisplayLifecycleSetFence(&lc, BC250_DISPLAY_FENCE_D3_POWER | BC250_DISPLAY_FENCE_ACCESS_LOST);
    CHECK(Bc250DisplayLifecycleResumeD0(&lc, BC250_POWER_ACTIVE) == 0);
    CHECK(Bc250DisplayZeroMmioBlocked(BC250_POWER_ACTIVE, lc.AccessLostFence, 0) == 1);

    /* 10. Negative boundary checks: 0 sources, NULL pointers, out-of-range OTG index (>= 32). */
    Bc250DisplayLifecycleReset(&lc);
    CHECK(Bc250DisplayPlanStop(NULL, &req, &plan) == 0);
    CHECK(Bc250DisplayPlanStop(&lc, NULL, &plan) == 0);
    CHECK(Bc250DisplayPlanStop(&lc, &req, NULL) == 0);
    memset(srcs, 0, sizeof(srcs));
    srcs[0].Active = 1ul; srcs[0].TargetId = 0x250001ul; srcs[0].OtgIndex = 40ul;
    req.Mode = BC250_STOP_MODE_ORDINARY; req.SourceCount = 1ul; req.Sources = srcs;
    CHECK(Bc250DisplayPlanStop(&lc, &req, &plan) == 1);
    CHECK(plan.TeardownSourceMask == 0x1ul && plan.TeardownOtgMask == 0ul);
}

/* ---- Part 2: Real extracted KMD function tests -------------------------------------------------------------- */

static void test_real_kmd_multi_otg_and_zero_mmio(void)
{
    BC250_DEVICE dev;
    DCN_CURSOR cur;
    BC250_DCN_VSYNC_CHANGE change;
    unsigned char fb[64];
    UINT w, h;
    D3DDDIFORMAT fmt;
    const ULONG intEn = OTG0_OTG_GLOBAL_SYNC_STATUS__VUPDATE_NO_LOCK_INT_EN_MASK;
    const ULONG curHubpEn = CURSOR0_0_CURSOR_CONTROL__CURSOR_ENABLE_MASK;
    const ULONG curCnvcEn = CNVC_CUR0_CURSOR0_CONTROL__CUR0_ENABLE_MASK;
    LONG oldGen0, oldGen1;

    memset(&dev, 0, sizeof(dev));
    memset(&g_mmio, 0, sizeof(g_mmio));
    cur.Present = 1;
    dev.Mmio = fb;
    dev.Framebuffer = fb;
    dev.FramebufferLength = 1920u * 1080u * 4u;
    dev.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_2_01;
    dev.DcnCaps = &Bc250DcnCaps201;
    dev.DcnWriteEnabled = TRUE;
    dev.Cursor = &cur;
    dev.Post.Width = 1920u; dev.Post.Height = 1080u; dev.Post.Pitch = 7680u;
    dev.Post.ColorFormat = D3DDDIFMT_X8R8G8B8; dev.Post.PhysicAddress.QuadPart = 0x470000000ll;

    /* 1. Multi-OTG VSync arm/disarm touches BOTH OTG 0 and OTG 1, and disarms OTG 1 even after unbound. */
    dev.OtgActiveMask = 0x3;
    change.Device = &dev; change.On = TRUE; change.Status = STATUS_UNSUCCESSFUL;
    CHECK(DcnVsyncEnableSynchronized(&change) == TRUE && NT_SUCCESS(change.Status));
    CHECK((g_mmio.GlobalSync[0] & intEn) != 0ul && (g_mmio.GlobalSync[1] & intEn) != 0ul);
    CHECK(dev.DisplayLifecycle.VsyncArmedMask == 0x3ul && dev.DcnVsyncArmed == 1);

    /* Unbind OTG 1 before disarm: VsyncArmedMask bit 1 still ensures OTG 1 VSync gets disarmed. */
    dev.OtgActiveMask = 0x1;
    change.On = FALSE; change.Status = STATUS_UNSUCCESSFUL;
    CHECK(DcnVsyncEnableSynchronized(&change) == TRUE && NT_SUCCESS(change.Status));
    CHECK((g_mmio.GlobalSync[0] & intEn) == 0ul && (g_mmio.GlobalSync[1] & intEn) == 0ul);
    CHECK(dev.DisplayLifecycle.VsyncArmedMask == 0ul && dev.DcnVsyncArmed == 0);

    /* 1b. Zero-OTG / unreachable OTG mask fails closed with STATUS_NOT_SUPPORTED and DcnVsyncArmed == 0. */
    dev.OtgActiveMask = 0x4; /* OTG 2 has no register in test hook */
    change.On = TRUE; change.Status = STATUS_SUCCESS;
    CHECK(DcnVsyncEnableSynchronized(&change) == FALSE && change.Status == STATUS_NOT_SUPPORTED);
    CHECK(dev.DisplayLifecycle.VsyncArmedMask == 0ul && dev.DcnVsyncArmed == 0);

    /* 1c. Partial multi-OTG enable failure rolls back OTG 0 cleanly so zero orphaned armed OTGs remain. */
    dev.OtgActiveMask = 0x3;
    g_mmio.FailWriteReg = TEST_OTG1_GLOBAL_SYNC;
    change.On = TRUE; change.Status = STATUS_SUCCESS;
    CHECK(DcnVsyncEnableSynchronized(&change) == FALSE && change.Status == STATUS_IO_TIMEOUT);
    CHECK((g_mmio.GlobalSync[0] & intEn) == 0ul && (g_mmio.GlobalSync[1] & intEn) == 0ul);
    CHECK(dev.DisplayLifecycle.VsyncArmedMask == 0ul && dev.DcnVsyncArmed == 0);

    /* 1d. If OTG 0 rollback also fails, DcnVsyncArmed stays 1 matching VsyncArmedMask so stop/suspend disarms it. */
    g_mmio.FailWriteReg = TEST_OTG1_GLOBAL_SYNC;
    g_mmio.FailWriteReg2 = 0ul;
    dev.OtgActiveMask = 0x3;
    /* Pre-arm OTG 0, then fail OTG 1 with OTG 0 already armed: OTG 0 was not newly armed, stays armed with DcnVsyncArmed == 1. */
    dev.DisplayLifecycle.VsyncArmedMask = 0x1ul;
    dev.DcnVsyncArmed = 1;
    g_mmio.GlobalSync[0] = intEn;
    change.On = TRUE; change.Status = STATUS_SUCCESS;
    CHECK(DcnVsyncEnableSynchronized(&change) == FALSE && change.Status == STATUS_IO_TIMEOUT);
    CHECK(dev.DisplayLifecycle.VsyncArmedMask == 0x1ul && dev.DcnVsyncArmed == 1);
    g_mmio.FailWriteReg = 0ul;
    change.On = FALSE; change.Status = STATUS_UNSUCCESSFUL;
    CHECK(DcnVsyncEnableSynchronized(&change) == TRUE && dev.DisplayLifecycle.VsyncArmedMask == 0ul && dev.DcnVsyncArmed == 0);

    /* 1e. DcnLinkSurfaceAdopt: X8R8G8B8 boot POST -> adopted A8R8G8B8 runtime surface -> handover succeeds with A8R8G8B8. */
    {
        BC250_POST_TARGET fw = make_post(0x250001ul, 0ul, 0ul);
        BC250_POST_HANDOVER_QUERY q;
        unsigned long outTarget = 0ul;
        Bc250DisplayLifecycleReset(&dev.DisplayLifecycle);
        CHECK(Bc250PostTargetRecord(&dev.DisplayLifecycle.PostTarget, &fw) == 1);
        dev.RuntimeDisplayChanged = 0;
        dev.RuntimeFramebuffer = fb;
        dev.RuntimeFramebufferLength = (SIZE_T)dev.Post.Pitch * (SIZE_T)dev.Post.Height;
        dev.RuntimeFramebufferPhysical.QuadPart = 0x480000000ll;
        DcnLinkSurfaceAdopt(&dev);
        CHECK((dev.DisplayLifecycle.PostTarget.Flags & (BC250_POST_TARGET_FLAG_VALID | BC250_POST_TARGET_FLAG_RUNTIME)) ==
              (BC250_POST_TARGET_FLAG_VALID | BC250_POST_TARGET_FLAG_RUNTIME));
        CHECK(dev.DisplayLifecycle.PostTarget.ColorFormat == D3DDDIFMT_A8R8G8B8);
        memset(&q, 0, sizeof(q));
        q.RequestedTargetId = 0x250001ul; q.FallbackTargetId = 0x250001ul;
        q.RuntimePostValid = 1;
        q.Width = dev.RuntimePost.Width; q.Height = dev.RuntimePost.Height;
        q.Pitch = dev.RuntimePost.Pitch; q.ColorFormat = (unsigned long)dev.RuntimePost.ColorFormat;
        q.PhysicalAddress = (unsigned long long)dev.RuntimePost.PhysicAddress.QuadPart;
        CHECK(Bc250PostTargetResolveHandover(&dev.DisplayLifecycle.PostTarget, &q, &outTarget) == BC250_POST_HANDOVER_OK);
        CHECK(outTarget == 0x250001ul);
    }

    /* 2. Multi-pipe VRR disarm & quiet cursor disable clear BOTH pipe 0 and pipe 1 when OtgActiveMask == 0x3. */
    dev.OtgActiveMask = 0x3;
    dev.CommittedVrrActive = 1;
    g_mmio.VTotal[0] = 1125ul; g_mmio.VTotalMax[0] = 2250ul; g_mmio.VTotalMin[0] = 1125ul; g_mmio.VTotalCtl[0] = 1ul;
    g_mmio.VTotal[1] = 1500ul; g_mmio.VTotalMax[1] = 3000ul; g_mmio.VTotalMin[1] = 1500ul; g_mmio.VTotalCtl[1] = 1ul;
    g_mmio.CurHubp[0] = curHubpEn; g_mmio.CurCnvc[0] = curCnvcEn;
    g_mmio.CurHubp[1] = curHubpEn; g_mmio.CurCnvc[1] = curCnvcEn;
    DcnCursorOffQuiet(&dev);
    CHECK((g_mmio.CurHubp[0] & curHubpEn) == 0ul && (g_mmio.CurCnvc[0] & curCnvcEn) == 0ul);
    CHECK((g_mmio.CurHubp[1] & curHubpEn) == 0ul && (g_mmio.CurCnvc[1] & curCnvcEn) == 0ul);
    CHECK(DcnRestorePostDisplaySerialized(&dev) == STATUS_SUCCESS);
    CHECK(g_mmio.VTotalMax[0] == 1125ul && g_mmio.VTotalMin[0] == 1125ul && g_mmio.VTotalCtl[0] == 0ul);
    CHECK(g_mmio.VTotalMax[1] == 1500ul && g_mmio.VTotalMin[1] == 1500ul && g_mmio.VTotalCtl[1] == 0ul);

    /* 3. Zero-MMIO fence: SUSPENDED, SUSPENDED_UNSAVED, FAILED, and AccessLostFence perform 0 MMIO reads/writes. */
    {
        const long phases[] = { BC250_POWER_SUSPENDED, BC250_POWER_SUSPENDED_UNSAVED, BC250_POWER_FAILED };
        unsigned i;
        for (i = 0; i < 3u; i++) {
            memset(&g_mmio, 0, sizeof(g_mmio));
            dev.RetainedPowerPhase = phases[i];
            dev.CommittedVrrActive = 1;
            DcnCursorOffQuiet(&dev);
            CHECK(DcnRestorePostDisplaySerialized(&dev) == STATUS_DEVICE_NOT_READY);
            CHECK(Bc250SystemDisplayEnable(&dev, 0x250001u, NULL, &w, &h, &fmt) == STATUS_DEVICE_NOT_READY);
            CHECK(g_mmio.Reads == 0u && g_mmio.Writes == 0u && g_mmio.RestoreCalls == 0u && g_mmio.CursorLockCalls == 0u);
        }
        dev.RetainedPowerPhase = BC250_POWER_ACTIVE;
        Bc250DisplayLifecycleSetFence(&dev.DisplayLifecycle, BC250_DISPLAY_FENCE_ACCESS_LOST);
        memset(&g_mmio, 0, sizeof(g_mmio));
        DcnCursorOffQuiet(&dev);
        CHECK(DcnRestorePostDisplaySerialized(&dev) == STATUS_DEVICE_NOT_READY);
        CHECK(Bc250SystemDisplayEnable(&dev, 0x250001u, NULL, &w, &h, &fmt) == STATUS_DEVICE_NOT_READY);
        CHECK(g_mmio.Reads == 0u && g_mmio.Writes == 0u && g_mmio.RestoreCalls == 0u && g_mmio.CursorLockCalls == 0u);
    }

    /* 4. SystemDisplayEnable admits verified target 1 (0x250002) and rejects target 0 (0x250001). */
    {
        BC250_POST_TARGET rec = make_post(0x250002ul, 1ul, 1ul);
        Bc250DisplayLifecycleReset(&dev.DisplayLifecycle);
        CHECK(Bc250PostTargetRecord(&dev.DisplayLifecycle.PostTarget, &rec) == 1);
        dev.RetainedPowerPhase = BC250_POWER_ACTIVE;
        dev.Rotation = D3DKMDT_VPPR_IDENTITY;
        CHECK(Bc250SystemDisplayEnable(&dev, 0x250001u, NULL, &w, &h, &fmt) == STATUS_NOT_SUPPORTED);
        CHECK(Bc250SystemDisplayEnable(&dev, 0x250002u, NULL, &w, &h, &fmt) == STATUS_SUCCESS &&
              w == 1920u && h == 1080u && fmt == D3DDDIFMT_X8R8G8B8 && dev.SystemDisplayReady == TRUE);
        CHECK(Bc250SystemDisplayEnable(&dev, D3DDDI_ID_UNINITIALIZED, NULL, &w, &h, &fmt) == STATUS_SUCCESS &&
              w == 1920u && h == 1080u);
    }

    /* 5. DisplayLifecycleStartReset clears stale target-1 state while preserving monotonic OTG RouteGen. */
    Bc250OtgBind(dev.Otg, &dev.OtgActiveMask, 0u, 0x250001u, 0u);
    Bc250OtgBind(dev.Otg, &dev.OtgActiveMask, 1u, 0x250002u, 1u);
    oldGen0 = dev.Otg[0].RouteGen;
    oldGen1 = dev.Otg[1].RouteGen;
    dev.TargetColor[1].SdrWhiteLevel = 250u;
    dev.CommittedWireBpc = 10;
    dev.CommittedHdr10 = 1;
    dev.CommittedVrrActive = 1;
    dev.CommittedSourceWidth = 2560u;
    dev.PendingVrrVTotalMin = 1125u;
    dev.SystemDisplayReady = TRUE;
    dev.Rotation = BC250_VPPR_ROTATE90;
    Bc250DisplayLifecycleSetFence(&dev.DisplayLifecycle, BC250_DISPLAY_FENCE_STOPPED);
    dev.DisplayLifecycle.VsyncArmedMask = 0x3ul;
    dev.DcnVsyncArmed = 1;

    DisplayLifecycleStartReset(&dev);
    CHECK(dev.OtgActiveMask == 0 && !Bc250OtgIsBound(&dev.Otg[0]) && !Bc250OtgIsBound(&dev.Otg[1]));
    CHECK(dev.Otg[0].RouteGen != oldGen0 && dev.Otg[0].RouteGen != 0);
    CHECK(dev.Otg[1].RouteGen != oldGen1 && dev.Otg[1].RouteGen != 0);
    CHECK(dev.TargetColor[1].SdrWhiteLevel == 0u && dev.CommittedWireBpc == 0 && dev.CommittedHdr10 == 0);
    CHECK(dev.CommittedVrrActive == 0 && dev.CommittedSourceWidth == 0u && dev.PendingVrrVTotalMin == 0u);
    CHECK(dev.SystemDisplayReady == FALSE && dev.Rotation == D3DKMDT_VPPR_IDENTITY && dev.DcnVsyncArmed == 0);
    CHECK(dev.DisplayLifecycle.PostTarget.Flags == 0ul && dev.DisplayLifecycle.AccessLostFence == 0ul &&
          dev.DisplayLifecycle.VsyncArmedMask == 0ul);
}

int main(void)
{
    test_post_target_record_and_mutators();
    test_handover_and_system_display_admission();
    test_masks_reset_and_path_state();
    test_multisource_stop_handover_and_d3();
    test_real_kmd_multi_otg_and_zero_mmio();
    printf("display_lifecycle: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
