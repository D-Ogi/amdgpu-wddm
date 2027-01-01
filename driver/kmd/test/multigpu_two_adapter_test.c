/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Host proof of concurrent two-adapter (Cyan Skillfish BC-250 + Phoenix) KMD
 * lifecycle and per-adapter state isolation.
 *
 * Exercises production KMD code spliced by run_multigpu_two_adapter.ps1:
 *   - adapter_owner.c (8-slot per-PDO ownership unlocked to limit 2)
 *   - hang_lifecycle.h (refcounted multi-adapter hang detector)
 *   - fan.c (locked LIST_ENTRY unload list: BC-250 registered, Phoenix untouched)
 *   - device_profile.h, display_backend.h, gpu_clock.h, memory_limits.h
 *   - mmio.c (MmioStart cyan gates, MmioRead/Write, MmioDcnRead, MmioReadClockTsc)
 *   - bc250_pte.c (48-bit physical BC-250 vs 44-bit remapped Phoenix)
 *   - umd_caps_dispatch.h + bc250_umd_caps_phoenix.h (GC 10.1.3 vs Phoenix v3 1472 B)
 *   - smu_metrics.c (per-adapter Device->SmuMetrics.Refused latch)
 *   - amd_identity.c (per-adapter Device->AmdIdentityLogLines lab log budget)
 *
 * Scenarios:
 *   1. Order A -> B (BC-250 first, Phoenix second), simultaneous operation,
 *      stop BC-250 while Phoenix stays live, then stop Phoenix.
 *   2. Order B -> A (Phoenix first, BC-250 second), simultaneous operation,
 *      stop Phoenix while BC-250 stays live, then stop BC-250.
 *   3. Two BC-250 adapters: SMU metrics firmware refusal on adapter 1 persists
 *      across adapter 1 Stop -> Start without poisoning adapter 2.
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Minimal WDK-compatible types and primitives for host splicing. */
typedef uint8_t UCHAR;
typedef uint16_t USHORT;
typedef uint16_t WCHAR;
typedef unsigned long ULONG;
typedef ULONG* PULONG;
typedef unsigned int UINT;
typedef long LONG;
typedef int64_t LONGLONG;
typedef uint64_t ULONGLONG;
typedef int32_t NTSTATUS;
typedef UCHAR BOOLEAN;
typedef void* PVOID;
typedef void* HANDLE;
typedef const WCHAR* PCWSTR;
typedef ULONG KSPIN_LOCK;
typedef UCHAR KIRQL;
typedef union _PHYSICAL_ADDRESS {
    LONGLONG QuadPart;
} PHYSICAL_ADDRESS;

typedef struct _LIST_ENTRY {
    struct _LIST_ENTRY* Flink;
    struct _LIST_ENTRY* Blink;
} LIST_ENTRY, *PLIST_ENTRY;

#define TRUE ((BOOLEAN)1)
#define FALSE ((BOOLEAN)0)
#define MAXULONG 0xFFFFFFFFul
#define STATUS_SUCCESS ((NTSTATUS)0x00000000L)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)
#define STATUS_ACCESS_DENIED ((NTSTATUS)0xC0000022L)
#define STATUS_DEVICE_NOT_READY ((NTSTATUS)0xC00000A3L)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BBL)
#define STATUS_NOT_FOUND ((NTSTATUS)0xC0000225L)
#define NT_SUCCESS(Status) (((NTSTATUS)(Status)) >= 0)
#define PAGE_READWRITE 0x04u
#define PAGE_NOCACHE 0x200u

#ifndef _In_
#define _In_
#define _In_opt_
#define _In_z_
#define _In_reads_opt_(n)
#define _Out_
#define _Out_opt_
#define _Out_writes_(n)
#define _Out_writes_bytes_(n)
#define _Inout_
#define _Inout_opt_
#define _Printf_format_string_
#endif

#if defined(__clang__)
#define C_ASSERT(e) _Static_assert((e), #e)
#else
#define C_ASSERT(e) typedef char __C_ASSERT__[(e) ? 1 : -1]
#endif
#define ARRAYSIZE(a) (sizeof(a) / sizeof((a)[0]))
#define RTL_NUMBER_OF(a) ARRAYSIZE(a)
#define CONTAINING_RECORD(addr, type, field) \
    ((type*)((char*)(addr) - (size_t)(&((type*)0)->field)))
#define RtlZeroMemory(d, n) memset((d), 0, (n))
#define RtlCopyMemory(d, s, n) memcpy((d), (s), (n))

static void InitializeListHead(PLIST_ENTRY Head) { Head->Flink = Head; Head->Blink = Head; }
static int IsListEmpty(const LIST_ENTRY* Head) { return Head->Flink == Head; }
static void InsertTailList(PLIST_ENTRY Head, PLIST_ENTRY Entry)
{
    PLIST_ENTRY prev = Head->Blink;
    Entry->Flink = Head;
    Entry->Blink = prev;
    prev->Flink = Entry;
    Head->Blink = Entry;
}
static void RemoveEntryList(PLIST_ENTRY Entry)
{
    PLIST_ENTRY next = Entry->Flink;
    PLIST_ENTRY prev = Entry->Blink;
    prev->Flink = next;
    next->Blink = prev;
}
static PLIST_ENTRY RemoveHeadList(PLIST_ENTRY Head)
{
    PLIST_ENTRY first = Head->Flink;
    RemoveEntryList(first);
    return first;
}

static void KeInitializeSpinLock(KSPIN_LOCK* Lock) { *Lock = 0; }
static void KeAcquireSpinLock(KSPIN_LOCK* Lock, KIRQL* OldIrql) { *OldIrql = 0; *Lock = 1; }
static void KeReleaseSpinLock(KSPIN_LOCK* Lock, KIRQL OldIrql) { (void)OldIrql; *Lock = 0; }
static LONG InterlockedExchange(volatile LONG* Target, LONG Value)
{
    LONG old = *Target;
    *Target = Value;
    return old;
}
static LONG InterlockedIncrement(volatile LONG* Target) { return ++(*Target); }
static LONG InterlockedCompareExchange(volatile LONG* Target, LONG Exch, LONG Comp)
{
    LONG old = *Target;
    if (old == Comp) *Target = Exch;
    return old;
}
static PVOID InterlockedExchangePointer(PVOID volatile* Target, PVOID Value)
{
    PVOID old = *Target;
    *Target = Value;
    return old;
}
static PVOID InterlockedCompareExchangePointer(PVOID volatile* Target, PVOID Exch, PVOID Comp)
{
    PVOID old = *Target;
    if (old == Comp) *Target = Exch;
    return old;
}

static ULONG READ_REGISTER_ULONG(volatile ULONG* Reg) { return *Reg; }
static void WRITE_REGISTER_ULONG(volatile ULONG* Reg, ULONG Value) { *Reg = Value; }

/* Production pure-C headers. */
#include "device_profile.h"
#include "display_backend.h"
#include "gpu_clock.h"
#include "memory_limits.h"
#include "hang_lifecycle.h"
#include "log_rate.h"
#include "umd_caps_dispatch.h"
#include "bc250_umd_caps_phoenix.h"
#include "gpu_capabilities.h"
#include "amd_identity_policy.h"
#include "bc250kmd_escape.h"
#include "bc250_cpu.h"
#include "smu_metrics.h"
#include "adapter_owner.h"
#include "amd_identity.h"
#include "../shim/include/bc250_pte.h"

/* VRAM tail reservation constants matching driver/kmd/bc250kmd.h. */
#define BC250_VRAM_GART_BELOW      0x200000ull
#define BC250_VRAM_PSP_BELOW       0x800000ull
#define BC250_VRAM_POOL_BELOW      0x2000000ull
#define BC250_VRAM_TOP_RESERVED    BC250_VRAM_POOL_BELOW
#define BC250_VRAM_SMU_TABLE_BELOW 0x14000ull
#define BC250_FAN_REASON_UNLOAD    3u

/* Minimal mock device matching all fields touched by spliced production code. */
typedef struct _BC250_SMU_OWNER {
    BOOLEAN BoardAllowed;
    BOOLEAN Online;
    int MockMetricsStatus;
} BC250_SMU_OWNER;

typedef struct _BC250_FAN_OWNER {
    LIST_ENTRY UnloadLink;
    BOOLEAN OnUnloadList;
    ULONG HandBackCalls;
    ULONG LastReason;
} BC250_FAN_OWNER;

typedef struct _BC250_DEVICE {
    const BC250_DEVICE_PROFILE* Profile;
    BC250_DISPLAY_BACKEND DisplayBackend;
    BC250_CLOCK_TSC_DESC ClockTsc;
    BC250_HANG_ADAPTER_CLAIM HangClaim;
    BC250_SMU_OWNER Smu;
    BC250_SMU_METRICS SmuMetrics;
    BC250_FAN_OWNER Fan;
    volatile ULONG* Mmio;
    ULONG MmioLength;
    BOOLEAN MmioWriteEnabled;
    BOOLEAN MmioGartEnabled;
    BOOLEAN MmioPspEnabled;
    BOOLEAN MmioGfxEnabled;
    BOOLEAN MmioIhEnabled;
    BOOLEAN DcnWriteEnabled;
    BOOLEAN FullWddm;
    BOOLEAN VramEnabled;
    PHYSICAL_ADDRESS VramPhysical;
    ULONGLONG VramLength;
    ULONGLONG VramMcBase;
    ULONGLONG VramTopReserved;
    volatile LONG AmdIdentityLogLines;
} BC250_DEVICE;

/* Test counters & harnesses for spliced production functions. */
static unsigned g_Checks, g_Failures;
#define CHECK(expr) do { \
    ++g_Checks; \
    if (!(expr)) { \
        ++g_Failures; \
        printf("FAIL line %d: %s\n", __LINE__, #expr); \
    } \
} while (0)

static unsigned g_GuardLogCount;
static void GuardLog(const char* Format, ...)
{
    va_list args;
    char buf[256];
    va_start(args, Format);
    (void)vsnprintf(buf, sizeof(buf), Format, args);
    va_end(args);
    g_GuardLogCount++;
}

static ULONGLONG g_MockNow100Ns = 10000000ull; /* 1 s */
static ULONGLONG KeQueryInterruptTime(void) { return g_MockNow100Ns; }

#define ALL_PROCESSOR_GROUPS 0xFFFFu
static ULONG KeQueryActiveProcessorCountEx(USHORT GroupNumber)
{
    (void)GroupNumber;
    return 12u;
}

static ULONG g_MockSmuMetricsEnable = 1;
static ULONG g_MockSmuMetricsLayout = 0;
static ULONG GuardReadSetting(PCWSTR Name, ULONG DefaultVal)
{
    if (Name != NULL && Name[0] == L'E') return g_MockSmuMetricsEnable;
    if (Name != NULL && Name[0] == L'S') return g_MockSmuMetricsLayout;
    return DefaultVal;
}

static ULONG g_FakeSmuPages[4][BC250_SMU_METRICS_PAGE / sizeof(ULONG)];
static unsigned g_NextSmuPage;
static unsigned g_MapCount, g_UnmapCount;
static PVOID MmMapIoSpaceEx(PHYSICAL_ADDRESS Physical, size_t Bytes, ULONG Protect)
{
    (void)Physical;
    (void)Bytes;
    (void)Protect;
    g_MapCount++;
    return g_FakeSmuPages[(g_NextSmuPage++) & 3u];
}
static void MmUnmapIoSpace(PVOID Base, size_t Bytes)
{
    (void)Base;
    (void)Bytes;
    g_UnmapCount++;
}

static int SmuReadMetrics(BC250_SMU_OWNER* Smu, ULONGLONG TableMc, volatile ULONG* Page,
                          void* Copy, ULONG CopyBytes)
{
    (void)TableMc;
    (void)Page;
    (void)Copy;
    (void)CopyBytes;
    return Smu->MockMetricsStatus;
}

static void FanStop(BC250_DEVICE* Device, ULONG Reason)
{
    Device->Fan.HandBackCalls++;
    Device->Fan.LastReason = Reason;
}

/* Minimal allowlist tables for spliced mmio.c accessors. */
static const ULONG g_MmioReadAllow[] = { 0x00000010ul, 0x00000020ul };
static const ULONG g_MmioWriteAllow[] = { 0x00000010ul };
static const ULONG g_MmioDcnAllow[] = { 0x00000040ul };
#define BC250_MMIO_READ_ALLOW_COUNT  ((ULONG)ARRAYSIZE(g_MmioReadAllow))
#define BC250_MMIO_WRITE_ALLOW_COUNT ((ULONG)ARRAYSIZE(g_MmioWriteAllow))
#define BC250_MMIO_DCN_ALLOW_COUNT   ((ULONG)ARRAYSIZE(g_MmioDcnAllow))

/* Spliced production KMD implementation block generated by run_multigpu_two_adapter.ps1. */
void SmuMetricsStop(BC250_DEVICE* Device);
#include "two_adapter_prod.inc"

/* Phoenix profile fixture (1002:15BF, GC 11.0.1, SDMA 6.0.1, 44-bit DMA remapping). */
static const BC250_DEVICE_PROFILE g_PhoenixTestProfile = {
    BC250_PCI_VENDOR_AMD, 0x15BFu, "Phoenix", NULL,
    BC250_IP_VERSION(11, 0, 1), BC250_IP_VERSION(6, 0, 1), BC250_DCN_NONE,
    1u, 2u, 3u, 12u, 12u,
    BC250_PLATFORM_GENERIC_AMD, BC250_DISPLAY_DIRECT_DCN,
    BC250_BUDGET_UMA_UNIFIED, BC250_CU_UNLOCK_NONE,
    0u, 0x8000ul, 0u, 0u, 0u, BC250_INVENTORY_TABLE,
    44u, 1u
};

/* Two independent simulated BAR5 register windows (64 KiB each). */
static ULONG g_Bar5A[0x4000];
static ULONG g_Bar5B[0x4000];

/* Helper: configure simulated BC-250 (Cyan Skillfish GC 10.1.3) adapter. */
static void SetupBc250Adapter(BC250_DEVICE* Dev, const BC250_DEVICE_PROFILE* Profile,
                              ULONG* Bar5, ULONG Bar5Bytes)
{
    RtlZeroMemory(Dev, sizeof(*Dev));
    InitializeListHead(&Dev->Fan.UnloadLink);
    Dev->Profile = Profile;
    Dev->DisplayBackend = BC250_DISPLAY_BACKEND_DCN_2_01;
    Dev->Mmio = Bar5;
    Dev->MmioLength = Bar5Bytes;
    Dev->DcnWriteEnabled = TRUE;
    Dev->FullWddm = TRUE;
    Dev->VramEnabled = TRUE;
    Dev->VramPhysical.QuadPart = 0x200000000ll;
    Dev->VramLength = 0x200000000ull; /* 8 GiB */
    Dev->VramMcBase = 0xF400000000ull;
    Dev->VramTopReserved = BC250_VRAM_TOP_RESERVED;
    Dev->Smu.BoardAllowed = TRUE;
    Dev->Smu.Online = TRUE;
    Dev->Smu.MockMetricsStatus = 0;

    /* Cyan Skillfish 100 MHz golden TSC via production GpuClockResolveDesc. */
    GpuClockResolveDesc(Profile->GcVersion, 0u, 1, Bar5Bytes, 0x00000100ul, 0x00000104ul, 0, 0ul, &Dev->ClockTsc);
    CHECK(Dev->ClockTsc.FrequencyHz == 100000000ull);
    CHECK(Dev->ClockTsc.MmioValid == 1u);

    ProductionMmioStartCyanGates(Dev, 1u);
}

/* Helper: configure simulated Phoenix (GC 11.0.1 render-only) adapter. */
static void SetupPhoenixAdapter(BC250_DEVICE* Dev, const BC250_DEVICE_PROFILE* Profile,
                                ULONG* Bar5, ULONG Bar5Bytes)
{
    RtlZeroMemory(Dev, sizeof(*Dev));
    InitializeListHead(&Dev->Fan.UnloadLink);
    Dev->Profile = Profile;
    Dev->DisplayBackend = BC250_DISPLAY_BACKEND_NONE;
    Dev->Mmio = Bar5;
    Dev->MmioLength = Bar5Bytes;
    Dev->DcnWriteEnabled = FALSE;
    Dev->FullWddm = TRUE;
    Dev->VramEnabled = TRUE;
    Dev->VramPhysical.QuadPart = 0x7C00000000ll;
    Dev->VramLength = 0x0C0000000ull; /* 3 GiB */
    Dev->VramMcBase = 0x8000000000ull;
    Dev->VramTopReserved = 0x600000ull; /* 6 MiB Phoenix tail */
    Dev->Smu.BoardAllowed = FALSE;
    Dev->Smu.Online = FALSE;

    /* Phoenix 99.81 MHz golden TSC via production GpuClockResolveDesc + SMUIO 13.0.6 base1 + 0x2d / 0x2e. */
    GpuClockResolveDesc(Profile->GcVersion, 0u, 1, Bar5Bytes, 0ul, 0ul, 1, 0x0080ul, &Dev->ClockTsc);
    CHECK(Dev->ClockTsc.FrequencyHz == 99810000ull);
    CHECK(Dev->ClockTsc.UpperByteOffset == (0x0080ul + 0x2dul) * 4ul);
    CHECK(Dev->ClockTsc.LowerByteOffset == (0x0080ul + 0x2eul) * 4ul);
    CHECK(Dev->ClockTsc.MmioValid == 1u);

    ProductionMmioStartCyanGates(Dev, 1u);
}

static void StopSimulatedAdapter(BC250_DEVICE* Dev, void* Pdo, BC250_HANG_LIFECYCLE* Hang,
                                 int IsBc250, int* OutThreadStop)
{
    int watchActive = 0, reprime = 0;

    /* Production pnp.c calls SmuMetricsStop unconditionally on every adapter (no-op when Page == NULL). */
    SmuMetricsStop(Dev);
    if (IsBc250) {
        FanUnloadListUnregister(&Dev->Fan);
    }
    *OutThreadStop = Bc250HangRelease(Hang, &Dev->HangClaim, &watchActive, &reprime);
    Dev->Mmio = NULL;
    Dev->MmioLength = 0;
    Dev->MmioWriteEnabled = FALSE;
    Dev->MmioGartEnabled = FALSE;
    Dev->MmioPspEnabled = FALSE;
    Dev->MmioGfxEnabled = FALSE;
    Dev->MmioIhEnabled = FALSE;
    Dev->DcnWriteEnabled = FALSE;
    Dev->DisplayBackend = BC250_DISPLAY_BACKEND_NONE;
    Dev->VramTopReserved = 0;
    RtlZeroMemory(&Dev->ClockTsc, sizeof(Dev->ClockTsc));
    AdapterOwnerRelease(Pdo, 0);
}

static void AssertBc250Live(BC250_DEVICE* Dev, ULONG* Bar5, ULONG* OtherBar5, ULONG ExpectHi, ULONG ExpectLo)
{
    ULONG lo = 0, hi = 0, val = 0, otherBefore = 0;
    struct bc250_pte_context pte;
    uint64_t encoded = 0;
    const uint64_t validFlag = 1ull; /* DXGK_PTE Valid=1, Segment=0 (system) */

    CHECK(Dev->MmioWriteEnabled && Dev->MmioGartEnabled && Dev->MmioPspEnabled &&
          Dev->MmioGfxEnabled && Dev->MmioIhEnabled);
    CHECK(Bc250DisplayBackendAllowsDcn201(Dev->DisplayBackend) == 1);
    CHECK(Bc250UmdCapsFamilyOf(Dev->Profile->GcVersion) == BC250_UMD_CAPS_FAMILY_GC_10_1_3);
    CHECK(Bc250ResolveVramTopReserved(Dev->VramTopReserved, BC250_VRAM_TOP_RESERVED) == BC250_VRAM_TOP_RESERVED);

    /* Golden TSC read on BC-250 offsets. */
    Bar5[Dev->ClockTsc.UpperByteOffset / 4u] = ExpectHi;
    Bar5[Dev->ClockTsc.LowerByteOffset / 4u] = ExpectLo;
    CHECK(MmioReadClockTsc(Dev, Dev->ClockTsc.UpperByteOffset, &hi) == STATUS_SUCCESS);
    CHECK(MmioReadClockTsc(Dev, Dev->ClockTsc.LowerByteOffset, &lo) == STATUS_SUCCESS);
    CHECK(hi == ExpectHi && lo == ExpectLo);

    /* Cyan Skillfish MMIO & DCN 2.01 accessors succeed on BC-250 without mutating the other adapter BAR5. */
    Bar5[0x0010u / 4u] = 0x13FE0001ul;
    Bar5[0x0040u / 4u] = 0x20102010ul;
    if (OtherBar5 != NULL) {
        OtherBar5[0x0010u / 4u] = 0xA5A515BFul;
        otherBefore = OtherBar5[0x0010u / 4u];
    }
    CHECK(MmioRead(Dev, 0x0010ul, &val) == STATUS_SUCCESS && val == 0x13FE0001ul);
    CHECK(MmioWrite(Dev, 0x0010ul, 0x13FE0002ul) == STATUS_SUCCESS && Bar5[0x0010u / 4u] == 0x13FE0002ul);
    if (OtherBar5 != NULL) {
        CHECK(OtherBar5[0x0010u / 4u] == otherBefore);
    }
    CHECK(MmioDcnRead(Dev, 0x0040ul, &val) == STATUS_SUCCESS && val == 0x20102010ul);

    /* 48-bit physical PTE context enforces system_limit. */
    RtlZeroMemory(&pte, sizeof(pte));
    pte.units = BC250_PTE_ADDR_BYTES;
    pte.system_segment = 0u;
    pte.vram_segment = 1u;
    pte.vram_base = Dev->VramMcBase;
    pte.vram_size = Dev->VramLength;
    pte.system_limit = 0x0000000100000000ull; /* 4 GiB physical RAM */
    pte.dma_addr_bits = Bc250DeviceProfileDmaAddressBits(Dev->Profile);
    pte.dma_remapped = 0u;
    CHECK(bc250_pte_from_dxgk_level(&pte, 0u, validFlag, 0x0000000080000000ull, &encoded) == 0);
    CHECK(bc250_pte_from_dxgk_level(&pte, 0u, validFlag, 0x0000000100000000ull, &encoded) != 0);
}

static void AssertPhoenixLive(BC250_DEVICE* Dev, ULONG* Bar5, ULONG ExpectHi, ULONG ExpectLo)
{
    ULONG lo = 0, hi = 0, val = 0xBADF00Dul;
    struct bc250_pte_context pte;
    uint64_t encoded = 0;
    const uint64_t validFlag = 1ull; /* DXGK_PTE Valid=1, Segment=0 (system) */
    struct bc250_phoenix_caps_input phxIn;
    struct bc250_umd_private capsOut;

    CHECK(!Dev->MmioWriteEnabled && !Dev->MmioGartEnabled && !Dev->MmioPspEnabled &&
          !Dev->MmioGfxEnabled && !Dev->MmioIhEnabled);
    CHECK(Bc250DisplayBackendAllowsDcn201(Dev->DisplayBackend) == 0);
    CHECK(Bc250UmdCapsFamilyOf(Dev->Profile->GcVersion) == BC250_UMD_CAPS_FAMILY_PHOENIX);
    CHECK(Bc250ResolveVramTopReserved(Dev->VramTopReserved, BC250_VRAM_TOP_RESERVED) == 0x600000ull);

    /* Golden TSC read on Phoenix SMUIO 13.0.6 offsets. */
    Bar5[Dev->ClockTsc.UpperByteOffset / 4u] = ExpectHi;
    Bar5[Dev->ClockTsc.LowerByteOffset / 4u] = ExpectLo;
    CHECK(MmioReadClockTsc(Dev, Dev->ClockTsc.UpperByteOffset, &hi) == STATUS_SUCCESS);
    CHECK(MmioReadClockTsc(Dev, Dev->ClockTsc.LowerByteOffset, &lo) == STATUS_SUCCESS);
    CHECK(hi == ExpectHi && lo == ExpectLo);

    /* Cyan Skillfish and DCN 2.01 accessors fail closed without touching BAR5. */
    Bar5[0x0010u / 4u] = 0xCAFE15BFul;
    Bar5[0x0040u / 4u] = 0xDEAD15BFul;
    val = 0xBADF00Dul;
    CHECK(MmioRead(Dev, 0x0010ul, &val) == STATUS_NOT_SUPPORTED && val == 0ul);
    CHECK(MmioWrite(Dev, 0x0010ul, 0x11111111ul) == STATUS_NOT_SUPPORTED && Bar5[0x0010u / 4u] == 0xCAFE15BFul);
    val = 0xBADF00Dul;
    CHECK(MmioDcnRead(Dev, 0x0040ul, &val) == STATUS_NOT_SUPPORTED && val == 0ul);

    /* 44-bit remapped PTE context accepts IOVAs above system_limit and rejects >= 1<<44. */
    RtlZeroMemory(&pte, sizeof(pte));
    pte.units = BC250_PTE_ADDR_BYTES;
    pte.system_segment = 0u;
    pte.vram_segment = 1u;
    pte.vram_base = Dev->VramMcBase;
    pte.vram_size = Dev->VramLength;
    pte.system_limit = 0x0000000100000000ull; /* ignored when dma_remapped == 1 */
    pte.dma_addr_bits = Bc250DeviceProfileDmaAddressBits(Dev->Profile);
    pte.dma_remapped = 1u;
    CHECK(bc250_pte_from_dxgk_level(&pte, 0u, validFlag, 0x000007F000001000ull, &encoded) == 0);
    CHECK(bc250_pte_from_dxgk_level(&pte, 0u, validFlag, (1ull << 44), &encoded) != 0);

    /* Phoenix v3 UMD caps synth succeeds cleanly with 99810 kHz counter. */
    RtlZeroMemory(&phxIn, sizeof(phxIn));
    phxIn.pci_device_id = 0x15BFu;
    phxIn.pci_rev = 0x04u;
    phxIn.chip_rev = 0u;
    phxIn.external_rev = 1u;
    phxIn.gfx_ip_ver_32 = 0x0B000100u;
    phxIn.sdma_ip_ver_32 = 0x06000100u;
    phxIn.num_se = 1u;
    phxIn.num_sa_per_se = 2u;
    phxIn.num_cu_per_sa = 6u;
    phxIn.cu_bitmap[0][0] = 0x3Fu;
    phxIn.cu_bitmap[0][1] = 0x3Fu;
    phxIn.num_rb_pipes = 4u;
    phxIn.enabled_rb_pipes_mask = 0x0Fu;
    phxIn.num_tcc_blocks = 4u;
    phxIn.gb_addr_config = 0x00000240u;
    phxIn.gl2c_cache_size_kb = 2048u;
    phxIn.vram_bytes = Dev->VramLength;
    phxIn.cpu_visible_vram_bytes = Dev->VramLength;
    phxIn.gtt_bytes = 0x200000000ull;
    phxIn.gpu_counter_freq_khz = (uint32_t)(Dev->ClockTsc.FrequencyHz / 1000ull);
    phxIn.max_engine_clock_khz = 2700000u;
    phxIn.max_memory_clock_khz = 3200000u;
    phxIn.fw.me_version = 1u;
    phxIn.fw.pfp_version = 1u;
    phxIn.fw.mec_version = 1u;
    phxIn.fw.rlc_version = 1u;
    phxIn.fw.sdma_version = 1u;
    phxIn.submittable_node_mask = 1u;
    phxIn.flags = BC250_UMD_F_APU | BC250_UMD_F_ALL_VRAM_VISIBLE;
    CHECK(bc250_umd_caps_build_phoenix(&phxIn, &capsOut) == BC250_PHX_CAPS_OK);
    CHECK(capsOut.magic == BC250_UMD_PRIVATE_MAGIC);
    CHECK(capsOut.version == BC250_UMD_PRIVATE_VERSION);
    CHECK(capsOut.size == sizeof(capsOut));
    CHECK(capsOut.device.gpu_counter_freq == 99810u);
}

static void RunOrderScenario(int PhoenixFirst, int StopLifo)
{
    const BC250_DEVICE_PROFILE* profBc = Bc250DeviceProfileLookup(
        g_Bc250DeviceProfiles, (unsigned)ARRAYSIZE(g_Bc250DeviceProfiles), 0x1002u, 0x13FEu);
    const BC250_DEVICE_PROFILE* profPhx = &g_PhoenixTestProfile;
    BC250_DEVICE devA, devB;
    BC250_HANG_LIFECYCLE hang;
    int pdoTokenA = 1, pdoTokenB = 2;
    void* pdoA = &pdoTokenA;
    void* pdoB = &pdoTokenB;
    int watchActive = 0, startFirst = 0, startSecond = 0, stopFirst = 0, stopSecond = 0;
    int stopBcFirst;
    UCHAR idOut[BC250_AMD_IDENTITY_BYTES];
    BC250_GPU_CAPABILITY capA, capB;
    BC250_AMD_IDENTITY_PROCESS procA, procB;
    BC250_ESCAPE_PROCESS_POLICY esc;
    static const WCHAR kGameName[] = L"C:\\Games\\demo.exe";
    unsigned i, beforeLog;

    CHECK(profBc != NULL && profPhx != NULL);
    CHECK(Bc250DeviceProfileDmaAddressBits(profBc) == 48u && Bc250DeviceProfileDmaRemappingCapable(profBc) == 0);
    CHECK(Bc250DeviceProfileDmaAddressBits(profPhx) == 44u && Bc250DeviceProfileDmaRemappingCapable(profPhx) == 1);

    RtlZeroMemory(g_Bar5A, sizeof(g_Bar5A));
    RtlZeroMemory(g_Bar5B, sizeof(g_Bar5B));
    RtlZeroMemory(&hang, sizeof(hang));
    FanDriverInit();
    CHECK(AdapterOwnerCount() == 0u);
    (void)AdapterOwnerSetLimit(2u);
    CHECK(AdapterOwnerGetLimit() == 2u);

    /* Start both adapters in the requested order. */
    if (!PhoenixFirst) {
        CHECK(AdapterOwnerClaim(pdoA) == 1);
        SetupBc250Adapter(&devA, profBc, g_Bar5A, (ULONG)sizeof(g_Bar5A));
        SmuMetricsInitialize(&devA);
        SmuMetricsStart(&devA);
        startFirst = Bc250HangClaimBegin(&hang, &devA.HangClaim, &watchActive);
        CHECK(startFirst == 1);
        Bc250HangClaimCreated(&hang, &devA.HangClaim);
        FanUnloadListRegister(&devA.Fan);
        CHECK(hang.ActiveAdapters == 1u && devA.Fan.OnUnloadList);

        CHECK(AdapterOwnerClaim(pdoB) == 1);
        SetupPhoenixAdapter(&devB, profPhx, g_Bar5B, (ULONG)sizeof(g_Bar5B));
        SmuMetricsInitialize(&devB);
        SmuMetricsStart(&devB);
        startSecond = Bc250HangClaimBegin(&hang, &devB.HangClaim, &watchActive);
        CHECK(startSecond == 0 && watchActive == 1 && hang.ActiveAdapters == 2u && !devB.Fan.OnUnloadList);
    } else {
        CHECK(AdapterOwnerClaim(pdoB) == 1);
        SetupPhoenixAdapter(&devB, profPhx, g_Bar5B, (ULONG)sizeof(g_Bar5B));
        SmuMetricsInitialize(&devB);
        SmuMetricsStart(&devB);
        startFirst = Bc250HangClaimBegin(&hang, &devB.HangClaim, &watchActive);
        CHECK(startFirst == 1);
        Bc250HangClaimCreated(&hang, &devB.HangClaim);
        CHECK(hang.ActiveAdapters == 1u && !devB.Fan.OnUnloadList);

        CHECK(AdapterOwnerClaim(pdoA) == 1);
        SetupBc250Adapter(&devA, profBc, g_Bar5A, (ULONG)sizeof(g_Bar5A));
        SmuMetricsInitialize(&devA);
        SmuMetricsStart(&devA);
        startSecond = Bc250HangClaimBegin(&hang, &devA.HangClaim, &watchActive);
        FanUnloadListRegister(&devA.Fan);
        CHECK(startSecond == 0 && watchActive == 1 && hang.ActiveAdapters == 2u && devA.Fan.OnUnloadList);
    }

    CHECK(AdapterOwnerCount() == 2u);
    CHECK(AdapterOwnerIs(pdoA) == 1 && AdapterOwnerIs(pdoB) == 1);
    CHECK(devA.SmuMetrics.Page != NULL);
    CHECK(devB.SmuMetrics.Page == NULL);

    /* Both adapters operate concurrently with zero cross-talk. */
    AssertBc250Live(&devA, g_Bar5A, g_Bar5B, 0x00000001ul, 0x11223344ul);
    AssertPhoenixLive(&devB, g_Bar5B, 0x00000002ul, 0x55667788ul);

    /* Per-adapter AMD identity lab log line budget isolation (Query + Process + Escape + NULL LogLines). */
    RtlZeroMemory(&capA, sizeof(capA));
    capA.RevisionOwn = 0x84u;
    capA.RevisionClaim = 0x32u;
    capA.Fsr4Claim = BC250_FSR4_CLAIM_INT8_NAVI2;
    RtlZeroMemory(&capB, sizeof(capB));
    capB.RevisionOwn = 0x01u;
    capB.Fsr4Claim = BC250_FSR4_CLAIM_NONE;

    /* Non-NULL process logs 3 lines on adapter A via AmdIdentityQuery (query + name + head). */
    AmdIdentityProcessCreate(&procA, kGameName, (UINT)(ARRAYSIZE(kGameName) - 1u));
    AmdIdentityProcessCreate(&procB, kGameName, (UINT)(ARRAYSIZE(kGameName) - 1u));
    beforeLog = g_GuardLogCount;
    CHECK(AmdIdentityQuery(&procA, &capA, &devA.AmdIdentityLogLines, idOut, sizeof(idOut)) == STATUS_SUCCESS);
    CHECK(g_GuardLogCount == beforeLog + 3u && devA.AmdIdentityLogLines == 3 && devB.AmdIdentityLogLines == 0);

    /* AmdIdentityEscape consumes 1 slot on adapter A without touching adapter B. */
    RtlZeroMemory(&esc, sizeof(esc));
    esc.AbiVersion = BC250_PROCESS_POLICY_ABI;
    esc.FsrIdentity = BC250_PROCESS_POLICY_FSR_ON;
    esc.Image[0] = L'g'; esc.Image[1] = L'.'; esc.Image[2] = L'e'; esc.Image[3] = 0;
    beforeLog = g_GuardLogCount;
    AmdIdentityEscape(&procA, &capA, &devA.AmdIdentityLogLines, &esc);
    CHECK(esc.Status == BC250_ESCAPE_STATUS_DONE && g_GuardLogCount == beforeLog + 1u);
    CHECK(devA.AmdIdentityLogLines == 4 && devB.AmdIdentityLogLines == 0);

    /* NULL LogLines fails safe (answers cleanly with 0 log lines on both Query and Escape). */
    beforeLog = g_GuardLogCount;
    CHECK(AmdIdentityQuery(NULL, &capA, NULL, idOut, sizeof(idOut)) == STATUS_SUCCESS);
    esc.FsrIdentity = BC250_PROCESS_POLICY_FSR_OFF;
    AmdIdentityEscape(&procA, &capA, NULL, &esc);
    CHECK(esc.Status == BC250_ESCAPE_STATUS_DONE && g_GuardLogCount == beforeLog);

    /* Exhaust the remaining 28 slots on adapter A. */
    for (i = 4u; i < AMD_IDENTITY_LOG_LINES; i++) {
        beforeLog = g_GuardLogCount;
        CHECK(AmdIdentityQuery(NULL, &capA, &devA.AmdIdentityLogLines, idOut, sizeof(idOut)) == STATUS_SUCCESS);
        CHECK(g_GuardLogCount == beforeLog + 1u);
    }
    /* Adapter A's cap is saturated (no further Query/Escape log lines and counter does not keep climbing),
     * while Adapter B still has its full 32-line budget! */
    beforeLog = g_GuardLogCount;
    CHECK(AmdIdentityQuery(NULL, &capA, &devA.AmdIdentityLogLines, idOut, sizeof(idOut)) == STATUS_SUCCESS);
    esc.FsrIdentity = BC250_PROCESS_POLICY_FSR_ON;
    AmdIdentityEscape(&procA, &capA, &devA.AmdIdentityLogLines, &esc);
    CHECK(g_GuardLogCount == beforeLog && devA.AmdIdentityLogLines == AMD_IDENTITY_LOG_LINES);

    beforeLog = g_GuardLogCount;
    CHECK(AmdIdentityQuery(&procB, &capB, &devB.AmdIdentityLogLines, idOut, sizeof(idOut)) == STATUS_SUCCESS);
    CHECK(g_GuardLogCount == beforeLog + 3u && devB.AmdIdentityLogLines == 3);
    beforeLog = g_GuardLogCount;
    esc.FsrIdentity = BC250_PROCESS_POLICY_FSR_ON;
    AmdIdentityEscape(&procB, &capB, &devB.AmdIdentityLogLines, &esc);
    CHECK(esc.Status == BC250_ESCAPE_STATUS_DONE && g_GuardLogCount == beforeLog + 1u && devB.AmdIdentityLogLines == 4);

    /* Stop one adapter while the other stays live (covers all 4 start x stop orders: FIFO and LIFO). */
    stopBcFirst = (!PhoenixFirst && !StopLifo) || (PhoenixFirst && StopLifo);
    if (stopBcFirst) {
        StopSimulatedAdapter(&devA, pdoA, &hang, 1, &stopFirst);
        CHECK(stopFirst == 0 && hang.ActiveAdapters == 1u);
        CHECK(AdapterOwnerCount() == 1u && AdapterOwnerIs(pdoA) == 0 && AdapterOwnerIs(pdoB) == 1);
        CHECK(IsListEmpty(&g_FanList));
        /* Stopped A fails clock read; live B keeps working uninterrupted. */
        {
            ULONG lo = 0;
            CHECK(MmioReadClockTsc(&devA, 0x00000104ul, &lo) == STATUS_DEVICE_NOT_READY);
        }
        AssertPhoenixLive(&devB, g_Bar5B, 0x00000002ul, 0x55667799ul);
        beforeLog = g_GuardLogCount;
        CHECK(AmdIdentityQuery(NULL, &capB, &devB.AmdIdentityLogLines, idOut, sizeof(idOut)) == STATUS_SUCCESS);
        CHECK(g_GuardLogCount == beforeLog + 1u);

        StopSimulatedAdapter(&devB, pdoB, &hang, 0, &stopSecond);
        CHECK(stopSecond == 1 && hang.ActiveAdapters == 0u);
    } else {
        StopSimulatedAdapter(&devB, pdoB, &hang, 0, &stopFirst);
        CHECK(stopFirst == 0 && hang.ActiveAdapters == 1u);
        CHECK(AdapterOwnerCount() == 1u && AdapterOwnerIs(pdoB) == 0 && AdapterOwnerIs(pdoA) == 1);
        CHECK(devA.Fan.OnUnloadList && !IsListEmpty(&g_FanList));
        /* Stopped B fails clock read; live A keeps working uninterrupted. */
        {
            ULONG lo = 0;
            CHECK(MmioReadClockTsc(&devB, (0x0080ul + 0x2eul) * 4ul, &lo) == STATUS_DEVICE_NOT_READY);
        }
        AssertBc250Live(&devA, g_Bar5A, g_Bar5B, 0x00000001ul, 0x11223355ul);

        /* Exercise FanDriverUnload draining the remaining BC-250 adapter on LIFO path. */
        if (StopLifo) {
            FanDriverUnload();
            CHECK(devA.Fan.HandBackCalls == 1u && devA.Fan.LastReason == BC250_FAN_REASON_UNLOAD);
            CHECK(!devA.Fan.OnUnloadList && IsListEmpty(&g_FanList));
        }
        StopSimulatedAdapter(&devA, pdoA, &hang, 1, &stopSecond);
        CHECK(stopSecond == 1 && hang.ActiveAdapters == 0u);
        CHECK(IsListEmpty(&g_FanList));
    }

    CHECK(AdapterOwnerCount() == 0u);
    (void)AdapterOwnerSetLimit(1u);
}

static void RunSmuMetricsRefusalIsolationScenario(void)
{
    const BC250_DEVICE_PROFILE* profBc = Bc250DeviceProfileLookup(
        g_Bc250DeviceProfiles, (unsigned)ARRAYSIZE(g_Bc250DeviceProfiles), 0x1002u, 0x13FEu);
    BC250_DEVICE a1, a2;

    SetupBc250Adapter(&a1, profBc, g_Bar5A, (ULONG)sizeof(g_Bar5A));
    SetupBc250Adapter(&a2, profBc, g_Bar5B, (ULONG)sizeof(g_Bar5B));

    g_MockNow100Ns = 10000000ull; /* 1000 ms */
    SmuMetricsInitialize(&a1);
    SmuMetricsInitialize(&a2);
    SmuMetricsStart(&a1);
    SmuMetricsStart(&a2);
    CHECK(a1.SmuMetrics.Page != NULL && a1.SmuMetrics.Snap.State == BC250_SMU_METRICS_STATE_WAITING);
    CHECK(a2.SmuMetrics.Page != NULL && a2.SmuMetrics.Snap.State == BC250_SMU_METRICS_STATE_WAITING);

    /* Advance past period and inject a hard firmware refusal (-EIO) on adapter 1 ONLY. */
    g_MockNow100Ns += (ULONGLONG)(BC250_SMU_METRICS_PERIOD_MS + 100u) * 10000ull;
    a1.Smu.MockMetricsStatus = -5;
    SmuMetricsSample(&a1);
    CHECK(a1.SmuMetrics.Refused == 1);
    CHECK(a1.SmuMetrics.Snap.State == BC250_SMU_METRICS_STATE_REFUSED);
    CHECK(a2.SmuMetrics.Refused == 0);

    /* Stop and restart BOTH adapters: adapter 1 stays refused, adapter 2 starts cleanly! */
    SmuMetricsStop(&a1);
    SmuMetricsStop(&a2);
    SmuMetricsStart(&a1);
    SmuMetricsStart(&a2);
    CHECK(a1.SmuMetrics.Page == NULL && a1.SmuMetrics.Snap.State == BC250_SMU_METRICS_STATE_REFUSED);
    CHECK(a2.SmuMetrics.Page != NULL && a2.SmuMetrics.Snap.State == BC250_SMU_METRICS_STATE_WAITING);

    SmuMetricsStop(&a1);
    SmuMetricsStop(&a2);
}

int main(void)
{
    RunOrderScenario(0, 0); /* Start BC-250 -> Phoenix; Stop BC-250 -> Phoenix (FIFO) */
    RunOrderScenario(0, 1); /* Start BC-250 -> Phoenix; Stop Phoenix -> BC-250 (LIFO + FanDriverUnload) */
    RunOrderScenario(1, 0); /* Start Phoenix -> BC-250; Stop Phoenix -> BC-250 (FIFO) */
    RunOrderScenario(1, 1); /* Start Phoenix -> BC-250; Stop BC-250 -> Phoenix (LIFO) */
    RunSmuMetricsRefusalIsolationScenario();
    CHECK(g_MapCount > 0u && g_MapCount == g_UnmapCount);
    printf("multigpu-two-adapter: %u checks, %u failures\n", g_Checks, g_Failures);
    return g_Failures ? 1 : 0;
}
