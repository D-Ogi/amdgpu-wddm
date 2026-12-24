/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Spliced production host test for WDDM 2.9 IOMMU exclusive-access wiring in
 * driver/kmd/wddm.c and driver/kmd/pnp.c (ADR 0022). */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "wddm29_iommu_bridge.h"

#undef _In_
#undef _Out_
#undef _Inout_
#define _In_
#define _Out_
#define _Inout_

typedef int32_t NTSTATUS;
typedef int32_t LONG;
typedef uint32_t ULONG;
typedef uint32_t UINT;
typedef uint64_t ULONGLONG;
typedef unsigned char BOOLEAN;
typedef unsigned char KIRQL;
typedef void *HANDLE;
typedef void *PVOID;

#define TRUE 1
#define FALSE 0
#define PASSIVE_LEVEL 0
#define DISPATCH_LEVEL 2
#define DISPLAY_ADAPTER_HW_ID 0xFFFFFFFFu
#define PowerDeviceD0 1
#define PowerDeviceD3 4

#define STATUS_SUCCESS              ((NTSTATUS)0x00000000L)
#define STATUS_INVALID_PARAMETER    ((NTSTATUS)0xC000000DL)
#define STATUS_INVALID_DEVICE_STATE ((NTSTATUS)0xC0000184L)
#define STATUS_DEVICE_BUSY          ((NTSTATUS)0x80000011L)
#define STATUS_DEVICE_NOT_READY     ((NTSTATUS)0xC00000A3L)
#define STATUS_NOT_SUPPORTED        ((NTSTATUS)0xC00000BBL)

typedef int DEVICE_POWER_STATE;
typedef int POWER_ACTION;

typedef struct _DXGKARG_BEGINEXCLUSIVEACCESS {
    UINT Reserved;
} DXGKARG_BEGINEXCLUSIVEACCESS;

typedef struct _DXGKARG_ENDEXCLUSIVEACCESS {
    UINT Reserved;
} DXGKARG_ENDEXCLUSIVEACCESS;

typedef const HANDLE IN_CONST_HANDLE;
typedef DXGKARG_BEGINEXCLUSIVEACCESS *IN_PDXGKARG_BEGINEXCLUSIVEACCESS;
typedef DXGKARG_ENDEXCLUSIVEACCESS *IN_PDXGKARG_ENDEXCLUSIVEACCESS;

typedef NTSTATUS DXGKDDI_BEGINEXCLUSIVEACCESS(IN_CONST_HANDLE hAdapter,
                                              IN_PDXGKARG_BEGINEXCLUSIVEACCESS pBeginExclusiveAccess);
typedef NTSTATUS DXGKDDI_ENDEXCLUSIVEACCESS(IN_CONST_HANDLE hAdapter,
                                            IN_PDXGKARG_ENDEXCLUSIVEACCESS pEndExclusiveAccess);

typedef struct _MOCK_WDDM {
    volatile LONG PagingInnerFailures;
} BC250_WDDM;

typedef struct _MOCK_CONTEXT {
    BOOLEAN UmdContext;
} BC250_WDDM_OBJECT;

typedef struct _MOCK_PROFILE {
    unsigned DmaAddressBits;
} BC250_DEVICE_PROFILE;

static unsigned Bc250DeviceProfileDmaAddressBits(const BC250_DEVICE_PROFILE *p)
{
    return (p != NULL && p->DmaAddressBits >= 16u && p->DmaAddressBits <= 48u) ? p->DmaAddressBits : 48u;
}

typedef struct _MOCK_DEVICE {
    int IommuLock;
    BC250_WDDM29_IOMMU_STATE Iommu;
    volatile LONG IommuExclusiveBlocking;
    void *PhysicalDeviceObject;
    const BC250_DEVICE_PROFILE *Profile;
    BC250_WDDM *Wddm;
    BOOLEAN FullWddm;
    BOOLEAN Started;
} BC250_DEVICE;

static unsigned g_checks;
static unsigned g_fails;
#define CHECK(cond)                                                              \
    do {                                                                         \
        g_checks++;                                                              \
        if (!(cond)) {                                                           \
            g_fails++;                                                           \
            printf("FAIL line %u: %s\n", (unsigned)__LINE__, #cond);             \
        }                                                                        \
    } while (0)

static KIRQL g_irql = PASSIVE_LEVEL;
static unsigned g_lockAcquires;
static unsigned g_lockReleases;
static unsigned g_failSubmits;
static unsigned g_softCompletes;
static UINT g_lastFence;
static UINT g_lastNode;
static char g_lastLog[256];

static KIRQL KeGetCurrentIrql(void) { return g_irql; }
static void ExAcquireFastMutex(int *lock)
{
    CHECK(g_irql == PASSIVE_LEVEL);
    CHECK(*lock == 0);
    *lock = 1;
    g_lockAcquires++;
}
static void ExReleaseFastMutex(int *lock)
{
    CHECK(*lock == 1);
    *lock = 0;
    g_lockReleases++;
}
static LONG InterlockedExchange(volatile LONG *target, LONG value)
{
    LONG prev = *target;
    *target = value;
    return prev;
}
static LONG InterlockedCompareExchange(volatile LONG *target, LONG ex, LONG cmp)
{
    LONG prev = *target;
    if (prev == cmp) *target = ex;
    return prev;
}
static LONG InterlockedIncrement(volatile LONG *target) { return ++(*target); }
static void GuardLog(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(g_lastLog, sizeof(g_lastLog), fmt, ap);
    va_end(ap);
}
static void WddmFailSubmission(BC250_DEVICE *device, UINT fence, UINT node)
{
    (void)device;
    g_failSubmits++;
    g_lastFence = fence;
    g_lastNode = node;
}
static void WddmCompleteSoftware(BC250_DEVICE *device, UINT fence, UINT node)
{
    (void)device;
    g_softCompletes++;
    g_lastFence = fence;
    g_lastNode = node;
}

typedef struct _MOCK_SUBMIT_CMD {
    UINT SubmissionFenceId;
    UINT DmaBufferSubmissionStartOffset;
    UINT DmaBufferSubmissionEndOffset;
} MOCK_SUBMIT_CMD;

typedef struct _MOCK_SUBMIT_VIRT {
    UINT SubmissionFenceId;
    UINT DmaBufferSize;
    UINT DmaBufferUmdPrivateDataSize;
    struct {
        UINT Present;
    } Flags;
} MOCK_SUBMIT_VIRT;

static const BC250_DEVICE_PROFILE g_phxProfile = { 44u };
static const BC250_DEVICE_PROFILE g_bcProfile = { 48u };

#include "wddm29_iommu_wiring_actual.inc"

static void reset_counters(void)
{
    g_irql = PASSIVE_LEVEL;
    g_lockAcquires = 0u;
    g_lockReleases = 0u;
    g_failSubmits = 0u;
    g_softCompletes = 0u;
    g_lastFence = 0u;
    g_lastNode = 0u;
    g_lastLog[0] = '\0';
}

static void init_device(BC250_DEVICE *dev, BC250_WDDM *wddm, unsigned dmaBits, int started)
{
    memset(dev, 0, sizeof(*dev));
    memset(wddm, 0, sizeof(*wddm));
    dev->Wddm = wddm;
    dev->Profile = (dmaBits == 44u) ? &g_phxProfile : &g_bcProfile;
    dev->FullWddm = TRUE;
    dev->Started = started ? TRUE : FALSE;
    CHECK(Bc250Wddm29IommuInit(&dev->Iommu, dmaBits) == BC250_WDDM29_OK);
    if (started) {
        CHECK(Bc250Wddm29SetAdapterStarted(&dev->Iommu, 1u) == BC250_WDDM29_OK);
    }
    dev->IommuExclusiveBlocking = 0;
}

static void test_prestart_and_started_exclusive_ddis(void)
{
    BC250_DEVICE dev, devUninit;
    BC250_WDDM wddm;
    DXGKARG_BEGINEXCLUSIVEACCESS beginArg;
    DXGKARG_ENDEXCLUSIVEACCESS endArg;

    reset_counters();
    memset(&beginArg, 0, sizeof(beginArg));
    memset(&endArg, 0, sizeof(endArg));
    init_device(&dev, &wddm, 44u, 0);

    /* 1. NULL argument & raised-IRQL guards (never touch lock). */
    CHECK(Bc250WddmBeginExclusiveAccess(NULL, &beginArg) == STATUS_INVALID_PARAMETER);
    CHECK(Bc250WddmBeginExclusiveAccess(&dev, NULL) == STATUS_INVALID_PARAMETER);
    CHECK(Bc250WddmEndExclusiveAccess(NULL, &endArg) == STATUS_INVALID_PARAMETER);
    CHECK(Bc250WddmEndExclusiveAccess(&dev, NULL) == STATUS_INVALID_PARAMETER);
    g_irql = DISPATCH_LEVEL;
    CHECK(Bc250WddmBeginExclusiveAccess(&dev, &beginArg) == STATUS_INVALID_DEVICE_STATE);
    CHECK(Bc250WddmEndExclusiveAccess(&dev, &endArg) == STATUS_INVALID_DEVICE_STATE);
    CHECK(g_lockAcquires == 0u && g_lockReleases == 0u);
    g_irql = PASSIVE_LEVEL;

    /* 2. Uninitialized (zeroed) device fails closed cleanly. */
    memset(&devUninit, 0, sizeof(devUninit));
    CHECK(Bc250WddmBeginExclusiveAccess(&devUninit, &beginArg) == STATUS_INVALID_DEVICE_STATE);
    CHECK(Bc250WddmEndExclusiveAccess(&devUninit, &endArg) == STATUS_INVALID_DEVICE_STATE);
    CHECK(g_lockAcquires == g_lockReleases && devUninit.IommuLock == 0);

    /* 3. Pre-start adapter: Begin -> ACTIVE (blocking=1), nested Begin refused, End -> NORMAL (blocking=0, epoch++). */
    beginArg.Reserved = 0x1234u; /* OS-internal Reserved field must be tolerated */
    CHECK(Bc250WddmBeginExclusiveAccess(&dev, &beginArg) == STATUS_SUCCESS);
    CHECK(dev.Iommu.State == BC250_WDDM29_EXCL_ACTIVE);
    CHECK(dev.Iommu.BeginCount == 1ULL && dev.IommuExclusiveBlocking == 1);
    CHECK(dev.IommuLock == 0 && g_lockAcquires == g_lockReleases);

    /* Nested Begin refused without mutating BeginCount or dropping blocking. */
    CHECK(Bc250WddmBeginExclusiveAccess(&dev, &beginArg) == STATUS_INVALID_DEVICE_STATE);
    CHECK(dev.Iommu.State == BC250_WDDM29_EXCL_ACTIVE);
    CHECK(dev.Iommu.BeginCount == 1ULL && dev.IommuExclusiveBlocking == 1);

    /* SetPowerState on adapter refused with STATUS_DEVICE_BUSY during ACTIVE; child UID allowed. */
    CHECK(ProductionSetPowerExclusiveGuard(&dev, DISPLAY_ADAPTER_HW_ID, PowerDeviceD3) == STATUS_DEVICE_BUSY);
    CHECK(ProductionSetPowerExclusiveGuard(&dev, 0x250001u, PowerDeviceD3) == STATUS_SUCCESS);

    /* StartDevice entry guard refuses immediately with STATUS_DEVICE_BUSY during pre-start ACTIVE;
       StopDevice cleanup preserves pre-start ACTIVE, DomainEpoch, BeginCount, and IommuExclusiveBlocking. */
    CHECK(ProductionStartEntryExclusiveGuard(&dev) == STATUS_DEVICE_BUSY);
    ProductionStopIommuCleanup(&dev);
    CHECK(dev.Iommu.State == BC250_WDDM29_EXCL_ACTIVE && dev.Iommu.AdapterStarted == 0u &&
          dev.Iommu.DomainEpoch == 1ULL && dev.Iommu.BeginCount == 1ULL &&
          dev.IommuExclusiveBlocking == 1 && dev.IommuLock == 0);

    /* EndExclusiveAccess on pre-start adapter succeeds, bumps epoch, clears blocking. */
    endArg.Reserved = 0x5678u;
    CHECK(Bc250WddmEndExclusiveAccess(&dev, &endArg) == STATUS_SUCCESS);
    CHECK(dev.Iommu.State == BC250_WDDM29_EXCL_NORMAL);
    CHECK(dev.Iommu.DomainEpoch == 2ULL && dev.Iommu.EndCount == 1ULL);
    CHECK(dev.IommuExclusiveBlocking == 0 && dev.IommuLock == 0 && g_lockAcquires == g_lockReleases);

    /* Unmatched EndExclusiveAccess refused. */
    CHECK(Bc250WddmEndExclusiveAccess(&dev, &endArg) == STATUS_INVALID_DEVICE_STATE);
    CHECK(dev.Iommu.DomainEpoch == 2ULL && dev.IommuExclusiveBlocking == 0);

    /* Adapter SetPowerState and StartDevice entry allowed again once NORMAL. */
    CHECK(ProductionSetPowerExclusiveGuard(&dev, DISPLAY_ADAPTER_HW_ID, PowerDeviceD3) == STATUS_SUCCESS);
    CHECK(ProductionStartEntryExclusiveGuard(&dev) == STATUS_SUCCESS);

    /* 4. Started adapter: BeginExclusiveAccess must roll back honestly and return STATUS_NOT_SUPPORTED. */
    init_device(&dev, &wddm, 44u, 1);
    CHECK(Bc250WddmBeginExclusiveAccess(&dev, &beginArg) == STATUS_NOT_SUPPORTED);
    CHECK(dev.Iommu.State == BC250_WDDM29_EXCL_NORMAL);
    CHECK(dev.Iommu.BeginCount == 0ULL && dev.IommuExclusiveBlocking == 0 && dev.IommuLock == 0);
    CHECK(Bc250Wddm29AllowGpuWork(&dev.Iommu) == 1);

    /* 5. Started adapter forced into ACTIVE -> EndExclusiveAccess enters RECOVERING (blocking=1) and returns NOT_SUPPORTED. */
    {
        unsigned q = 0u;
        CHECK(Bc250Wddm29BeginExclusiveStart(&dev.Iommu, &q) == BC250_WDDM29_OK && q == 1u);
        CHECK(Bc250Wddm29BeginExclusiveCommit(&dev.Iommu, 1) == BC250_WDDM29_OK);
        dev.IommuExclusiveBlocking = Bc250Wddm29ExclusiveBlocking(&dev.Iommu);
        CHECK(dev.IommuExclusiveBlocking == 1);
    }
    CHECK(Bc250WddmEndExclusiveAccess(&dev, &endArg) == STATUS_NOT_SUPPORTED);
    CHECK(dev.Iommu.State == BC250_WDDM29_EXCL_RECOVERING);
    CHECK(dev.Iommu.NeedsGartRecovery == 1u && dev.Iommu.NeedsTlbInvalidate == 1u);
    CHECK(dev.Iommu.DomainEpoch == 2ULL && dev.IommuExclusiveBlocking == 1 && dev.IommuLock == 0);
    CHECK(ProductionSetPowerExclusiveGuard(&dev, DISPLAY_ADAPTER_HW_ID, PowerDeviceD0) == STATUS_DEVICE_BUSY);

    /* 6. Started adapter forced stop in ACTIVE advances DomainEpoch monotonically (2 -> 3) and clears blocking. */
    {
        unsigned q = 0u;
        CHECK(Bc250Wddm29BeginExclusiveStart(&dev.Iommu, &q) == BC250_WDDM29_OK && q == 1u);
        CHECK(Bc250Wddm29BeginExclusiveCommit(&dev.Iommu, 1) == BC250_WDDM29_OK);
        dev.IommuExclusiveBlocking = Bc250Wddm29ExclusiveBlocking(&dev.Iommu);
        ProductionStopIommuCleanup(&dev);
        CHECK(dev.Iommu.AdapterStarted == 0u && dev.Iommu.State == BC250_WDDM29_EXCL_NORMAL &&
              dev.Iommu.DomainEpoch == 3ULL && dev.IommuExclusiveBlocking == 0 && dev.IommuLock == 0);
    }
}

static void test_paging_and_submit_exclusive_guards(void)
{
    BC250_DEVICE devA, devB;
    BC250_WDDM wddmA, wddmB;
    BC250_WDDM_OBJECT umdCtx, sysCtx;
    MOCK_SUBMIT_CMD cmd;
    MOCK_SUBMIT_VIRT vcmd;
    DXGKARG_BEGINEXCLUSIVEACCESS beginArg;

    reset_counters();
    memset(&beginArg, 0, sizeof(beginArg));
    memset(&umdCtx, 0, sizeof(umdCtx)); umdCtx.UmdContext = TRUE;
    memset(&sysCtx, 0, sizeof(sysCtx)); sysCtx.UmdContext = FALSE;
    init_device(&devA, &wddmA, 44u, 0);
    init_device(&devB, &wddmB, 48u, 1);

    /* Enter exclusive access on Adapter A only (co-resident Adapter B remains NORMAL). */
    CHECK(Bc250WddmBeginExclusiveAccess(&devA, &beginArg) == STATUS_SUCCESS);
    CHECK(devA.IommuExclusiveBlocking == 1 && devB.IommuExclusiveBlocking == 0);

    /* 1. BuildPagingBuffer guard: Adapter A fails closed (STATUS_DEVICE_NOT_READY + PagingInnerFailures++), Adapter B passes. */
    CHECK(ProductionBuildPagingExclusiveGuard(&devA, &wddmA) == STATUS_DEVICE_NOT_READY);
    CHECK(wddmA.PagingInnerFailures == 1);
    CHECK(ProductionBuildPagingExclusiveGuard(&devA, NULL) == STATUS_DEVICE_NOT_READY);
    CHECK(ProductionBuildPagingExclusiveGuard(&devB, &wddmB) == STATUS_SUCCESS);
    CHECK(wddmB.PagingInnerFailures == 0);

    /* 2. SubmitCommand guard: non-empty fails submission, empty completes in software, Adapter B proceeds. */
    cmd.SubmissionFenceId = 41u;
    cmd.DmaBufferSubmissionStartOffset = 0u;
    cmd.DmaBufferSubmissionEndOffset = 64u;
    CHECK(ProductionSubmitCmdExclusiveGuard(&devA, &cmd, 1u) == STATUS_SUCCESS);
    CHECK(g_failSubmits == 1u && g_softCompletes == 0u && g_lastFence == 41u && g_lastNode == 1u);

    cmd.SubmissionFenceId = 42u;
    cmd.DmaBufferSubmissionStartOffset = 16u;
    cmd.DmaBufferSubmissionEndOffset = 16u;
    CHECK(ProductionSubmitCmdExclusiveGuard(&devA, &cmd, 0u) == STATUS_SUCCESS);
    CHECK(g_failSubmits == 1u && g_softCompletes == 1u && g_lastFence == 42u && g_lastNode == 0u);

    CHECK(ProductionSubmitCmdExclusiveGuard(&devB, &cmd, 1u) == STATUS_NOT_SUPPORTED); /* sentinel = fell through to normal path */
    CHECK(g_failSubmits == 1u && g_softCompletes == 1u);

    /* 3. SubmitCommandVirtual guard: UMD / non-empty / Present fails submission, empty non-UMD non-Present completes in software. */
    memset(&vcmd, 0, sizeof(vcmd));
    vcmd.SubmissionFenceId = 51u;
    CHECK(ProductionSubmitVirtExclusiveGuard(&devA, &umdCtx, &vcmd, 0u) == STATUS_SUCCESS);
    CHECK(g_failSubmits == 2u && g_softCompletes == 1u && g_lastFence == 51u && g_lastNode == 0u);

    vcmd.SubmissionFenceId = 52u;
    vcmd.DmaBufferSize = 128u;
    CHECK(ProductionSubmitVirtExclusiveGuard(&devA, &sysCtx, &vcmd, 2u) == STATUS_SUCCESS);
    CHECK(g_failSubmits == 3u && g_softCompletes == 1u && g_lastFence == 52u && g_lastNode == 2u);

    /* Present with DmaBufferSize == 0 (e.g. E26P CPU Present packet) MUST fail submission, never fabricate completion. */
    memset(&vcmd, 0, sizeof(vcmd));
    vcmd.SubmissionFenceId = 53u;
    vcmd.Flags.Present = 1u;
    CHECK(ProductionSubmitVirtExclusiveGuard(&devA, &sysCtx, &vcmd, 0u) == STATUS_SUCCESS);
    CHECK(g_failSubmits == 4u && g_softCompletes == 1u && g_lastFence == 53u && g_lastNode == 0u);

    memset(&vcmd, 0, sizeof(vcmd));
    vcmd.SubmissionFenceId = 54u;
    CHECK(ProductionSubmitVirtExclusiveGuard(&devA, &sysCtx, &vcmd, 0u) == STATUS_SUCCESS);
    CHECK(g_failSubmits == 4u && g_softCompletes == 2u && g_lastFence == 54u);

    CHECK(ProductionSubmitVirtExclusiveGuard(&devB, &umdCtx, &vcmd, 0u) == STATUS_NOT_SUPPORTED); /* sentinel = fell through */
    CHECK(g_failSubmits == 4u && g_softCompletes == 2u);

    /* Co-resident Adapter B power transitions stay unaffected while Adapter A is ACTIVE. */
    CHECK(ProductionSetPowerExclusiveGuard(&devA, DISPLAY_ADAPTER_HW_ID, PowerDeviceD3) == STATUS_DEVICE_BUSY);
    CHECK(ProductionSetPowerExclusiveGuard(&devB, DISPLAY_ADAPTER_HW_ID, PowerDeviceD3) == STATUS_SUCCESS);
}

int main(void)
{
    test_prestart_and_started_exclusive_ddis();
    test_paging_and_submit_exclusive_guards();

    printf("wddm29_iommu_wiring_test: %u checks, %u failures\n", g_checks, g_fails);
    return g_fails == 0u ? 0 : 1;
}
