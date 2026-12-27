/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The submission of one paging buffer to SDMA0. GfxSubmitPagingAccess and the functions around it come out of gfx.c as
// a copy (run_paging_submit.ps1). The ring (bc250_ring.c), the SDMA packets (bc250_sdma.c) and the reader of the
// private records (paging_private.c) are the driver's own files.
//
// The engine is a model: it reads the ring from the place where it stopped up to the pointer that the doorbell gave
// it, and it compares each dword with the submission that the test made. So a dword that the engine reads two times,
// never, or in a wrong place is a failure. Between two calls the software write pointer must be the pointer that the
// engine has, because the engine cannot go back.
#include <sal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bc250_sdma.h"
#include "bc250_gmc.h"
#include "bc250_gfx.h"
#include "bc250_fence_order.h"
#include "navi10_sdma_pkt_open.h"
#include "paging_private.h"

static unsigned g_Checks, g_Failures;
static void Check(int Ok, unsigned Line, const char* What)
{
    ++g_Checks;
    if (Ok) return;
    if (++g_Failures <= 20) printf("FAIL line %u: %s\n", Line, What);
}
#define CHECK(x) Check((x) != 0, __LINE__, #x)

// ---- the kernel names that the copy uses --------------------------------------------------------------------------
typedef long NTSTATUS, LONG;
typedef long long LONG64;
typedef unsigned long ULONG;
typedef unsigned long long ULONGLONG;
typedef unsigned char BOOLEAN, KIRQL;
#define TRUE 1
#define FALSE 0
#define MAXULONG 0xffffffffUL
#define STATUS_SUCCESS 0L
#define STATUS_DEVICE_BUSY ((NTSTATUS)0x80000011L)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)
#define STATUS_INSUFFICIENT_RESOURCES ((NTSTATUS)0xC000009AL)
#define STATUS_DEVICE_NOT_READY ((NTSTATUS)0xC00000A3L)
#define STATUS_DEVICE_HARDWARE_ERROR ((NTSTATUS)0xC0000483L)
#define KeMemoryBarrier() ((void)0)
#define RtlZeroMemory(p, n) memset((p), 0, (n))
static LONG InterlockedIncrement(volatile LONG* P) { return ++*P; }
static LONG InterlockedExchange(volatile LONG* P, LONG V) { LONG old = *P; *P = V; return old; }
static LONG InterlockedCompareExchange(volatile LONG* P, LONG V, LONG If)
{
    LONG old = *P;
    if (old == If) *P = V;
    return old;
}
static int g_LockDepth;
static void KeAcquireSpinLock(int* Lock, KIRQL* Irql) { CHECK(*Lock == 0); *Lock = 1; *Irql = 0; ++g_LockDepth; }
static void KeReleaseSpinLock(int* Lock, KIRQL Irql) { (void)Irql; CHECK(*Lock == 1); *Lock = 0; --g_LockDepth; }
static void GuardLog(const char* Format, ...) { (void)Format; }
static ULONG GuardPagingBoundaryMode(void) { return 1; }

typedef struct {
    struct amdgpu_ring* PagingRing;
    struct amdgpu_device* PagingDevicePtr;
    volatile LONG PagingSubmitInFlight, PagingSubmitFailed, FenceSeq;
    ULONG PagingSubmitSeq;
    BOOLEAN PagingGate, SetUp, PowerSuspended, Failed, PagingReady;
    int Sdma0RingLock;
} BC250_GFX;
typedef struct { void* Gfx; LONG64 PteGen; } BC250_DEVICE;
static BC250_GFX* GfxAccessAcquire(BC250_DEVICE* Device) { return (BC250_GFX*)Device->Gfx; }
static void GfxAccessRelease(BC250_DEVICE* Device) { (void)Device; }
static LONG64 VidMmBumpPteGen(BC250_DEVICE* Device) { return ++Device->PteGen; }
static void GfxLogPagingSubmit(BC250_GFX* Gfx, ULONG Dwords, ULONGLONG Start, ULONG Seq)
{
    (void)Gfx; (void)Dwords; (void)Start; (void)Seq;
}

// ---- the engine: what the doorbell and the poll slot gave it ------------------------------------------------------
static struct { u64 Given, Read, PollSlot; unsigned Doorbells; } g_Engine;    // Given and Read count dwords
static void GpuMemDoorbellWrite(BC250_DEVICE* Device, ULONG Index, u64 Bytes)
{
    (void)Device;
    CHECK(Index == 0x1e0 && g_LockDepth == 1);
    CHECK(Bytes == g_Engine.PollSlot && (Bytes & 63u) == 0);
    CHECK(Bytes / 4 >= g_Engine.Given);                     // the engine cannot go back
    g_Engine.Given = Bytes / 4;
    ++g_Engine.Doorbells;
}

#include "paging-submit.inc"

// ---- the shim backend that bc250_sdma.c links: nothing here reaches a register -------------------------------------
int bc250_shim_mem_alloc(struct amdgpu_device* a, enum bc250_mem_domain d, unsigned int s, unsigned int l, struct bc250_mem* m)
{ (void)a; (void)d; (void)s; (void)l; (void)m; abort(); }
void bc250_shim_mem_free(struct amdgpu_device* a, struct bc250_mem* m) { (void)a; (void)m; abort(); }
unsigned int bc250_shim_rreg(struct amdgpu_device* a, unsigned int i) { (void)a; (void)i; abort(); }
void bc250_shim_wreg(struct amdgpu_device* a, unsigned int i, unsigned int v) { (void)a; (void)i; (void)v; abort(); }
void bc250_shim_udelay(unsigned int u) { (void)u; abort(); }
void bc250_shim_wdoorbell64(struct amdgpu_device* a, unsigned int i, unsigned long long v) { (void)a; (void)i; (void)v; abort(); }
void bc250_shim_wdoorbell32(struct amdgpu_device* a, unsigned int i, unsigned int v) { (void)a; (void)i; (void)v; abort(); }
void bc250_shim_log(int level, void* dev, const char* fmt, ...) { (void)level; (void)dev; (void)fmt; }
int bc250_gfx_rlc_safe_enter(struct amdgpu_device* a, bool* r) { (void)a; (void)r; abort(); }
void bc250_gfx_rlc_safe_exit(struct amdgpu_device* a, bool r) { (void)a; (void)r; abort(); }

// ---- one ring, one device -----------------------------------------------------------------------------------------
#define RING_DW 8192u
#define MAX_DW 4096u                    // BC250_SDMA_RING_MAX_DW, which run_paging_submit.ps1 compares
#define FENCE_DW 6u
#define NATIVE_DW 34u                   // root and TLB flush 21, padding at most 7, INDIRECT 6
#define DMA_BASE 0x100000000ull
static u32 g_Memory[RING_DW];
static u64 g_FencePage[512];
static struct amdgpu_device g_Adev;
static struct amdgpu_ring g_Ring;
static BC250_GFX g_Gfx;
static BC250_DEVICE g_Device;
static uint32_t InvalidateRequest(unsigned int Vmid, uint32_t Type) { (void)Type; return 1u << Vmid; }
static const struct amdgpu_vmhub_funcs g_HubFuncs = { NULL, InvalidateRequest };

static void Start(u64 Wptr)
{
    struct amdgpu_vmhub* hub = &g_Adev.vmhub[AMDGPU_GFXHUB(0)];

    memset(&g_Adev, 0, sizeof(g_Adev)); memset(&g_Ring, 0, sizeof(g_Ring)); memset(&g_Gfx, 0, sizeof(g_Gfx));
    memset(g_Memory, 0x5a, sizeof(g_Memory)); memset(g_FencePage, 0, sizeof(g_FencePage));
    hub->vmhub_funcs = &g_HubFuncs; hub->ctx_addr_distance = 2;
    hub->ctx0_ptb_addr_lo32 = 0x100; hub->ctx0_ptb_addr_hi32 = 0x101;
    hub->vm_inv_eng0_req = 0x200; hub->vm_inv_eng0_ack = 0x201;
    g_Adev.sdma.fence_mem.cpu = g_FencePage; g_Adev.sdma.fence_mem.mc = 0x7000000000ull;
    g_Ring.adev = &g_Adev; g_Ring.funcs = bc250_sdma_ring_funcs(); g_Ring.ring = g_Memory;
    g_Ring.ring_size = sizeof(g_Memory); g_Ring.max_dw = MAX_DW; g_Ring.buf_mask = RING_DW - 1; g_Ring.ptr_mask = ~0ull;
    g_Ring.use_doorbell = true; g_Ring.doorbell_index = 0x1e0; g_Ring.wptr_cpu_addr = &g_Engine.PollSlot;
    g_Ring.wptr = g_Ring.wptr_old = Wptr;
    memset(&g_Engine, 0, sizeof(g_Engine)); g_Engine.Given = g_Engine.Read = Wptr;
    g_Gfx.PagingRing = &g_Ring; g_Gfx.PagingDevicePtr = &g_Adev;
    g_Gfx.PagingGate = g_Gfx.SetUp = g_Gfx.PagingReady = TRUE;
    g_Device.Gfx = &g_Gfx; g_Device.PteGen = 0;
}

// ---- one paging buffer and the dwords that the engine must read for it --------------------------------------------
static struct {
    unsigned Private[2 * 65536 / 4];
    unsigned PrivateBytes, DmaBytes, RingDwords;
    struct { int Native; unsigned First, Dwords; ULONGLONG Root, Ib, Csa; } Part[600];
    unsigned Parts;
} g_Buffer;
static unsigned long long g_Random = 0x9e3779b97f4a7c15ull;
static unsigned Random(unsigned Below)
{
    g_Random ^= g_Random << 13; g_Random ^= g_Random >> 7; g_Random ^= g_Random << 17;
    return (unsigned)((g_Random >> 20) % Below);
}

static void BufferReset(void) { g_Buffer.PrivateBytes = g_Buffer.DmaBytes = g_Buffer.RingDwords = g_Buffer.Parts = 0; }

static void AddDirect(unsigned Dwords)
{
    unsigned* record = g_Buffer.Private + g_Buffer.PrivateBytes / 4;
    unsigned i, n = g_Buffer.Parts++;

    CHECK(PagingPrivateHeader(record, sizeof(g_Buffer.Private) - g_Buffer.PrivateBytes, g_Buffer.DmaBytes, DMA_BASE, Dwords * 4));
    for (i = 0; i < Dwords; ++i) record[PAGING_PRIVATE_HEADER_BYTES / 4 + i] = 0x80000000u | Random(0x7fffffff);
    g_Buffer.Part[n].Native = 0; g_Buffer.Part[n].Dwords = Dwords;
    g_Buffer.Part[n].First = (g_Buffer.PrivateBytes + PAGING_PRIVATE_HEADER_BYTES) / 4;
    g_Buffer.PrivateBytes += PAGING_PRIVATE_HEADER_BYTES + Dwords * 4; g_Buffer.DmaBytes += Dwords * 4;
    g_Buffer.RingDwords += Dwords;
}

static void AddNative(void)
{
    unsigned* record = g_Buffer.Private + g_Buffer.PrivateBytes / 4;
    unsigned n = g_Buffer.Parts++, csa = (0u - g_Buffer.DmaBytes) & 63u, ib = csa + 64, dwords = 8 * (1 + Random(4));
    unsigned bytes = ib + dwords * 4;
    ULONGLONG root = 0x40000000ull + 0x100001000ull * Random(4096);

    if (bytes < 192) bytes = 192;       // the smallest native record of the driver (GfxPagingBuildNative)
    CHECK(PagingPrivateNativeHeader(record, sizeof(g_Buffer.Private) - g_Buffer.PrivateBytes, g_Buffer.DmaBytes, DMA_BASE,
                                    bytes, root, ib, dwords, csa));
    g_Buffer.Part[n].Native = 1; g_Buffer.Part[n].Dwords = dwords; g_Buffer.Part[n].First = 0;
    g_Buffer.Part[n].Root = root;
    g_Buffer.Part[n].Ib = DMA_BASE + g_Buffer.DmaBytes + ib; g_Buffer.Part[n].Csa = DMA_BASE + g_Buffer.DmaBytes + csa;
    g_Buffer.PrivateBytes += PAGING_PRIVATE_NATIVE_BYTES; g_Buffer.DmaBytes += bytes;
    g_Buffer.RingDwords += NATIVE_DW;
}

static NTSTATUS Submit(ULONG* Seq)
{
    NTSTATUS status = GfxSubmitPagingAccess(&g_Device, g_Buffer.Private, g_Buffer.PrivateBytes, DMA_BASE,
                                            g_Buffer.DmaBytes, TRUE, Seq);
    CHECK(g_LockDepth == 0 && g_Gfx.Sdma0RingLock == 0);
    CHECK(g_Ring.wptr == g_Engine.Given);                   // the driver and the engine agree on the pointer
    return status;
}

static u32 Next(void) { return g_Memory[g_Engine.Read++ & (RING_DW - 1)]; }

// The root of the page tables and the TLB flush in front of a native part, with the registers that Start() names.
static unsigned Flush(u64 Root)
{
    const u32 write = SDMA_PKT_HEADER_OP(SDMA_OP_SRBM_WRITE) | SDMA_PKT_SRBM_WRITE_HEADER_BYTE_EN(0xf);
    const u32 equal = SDMA_PKT_HEADER_OP(SDMA_OP_POLL_REGMEM) | SDMA_PKT_POLL_REGMEM_HEADER_FUNC(3);
    const u32 retry = SDMA_PKT_POLL_REGMEM_DW5_RETRY_COUNT(0xfff) | SDMA_PKT_POLL_REGMEM_DW5_INTERVAL(10);
    const u32 context = 2 * BC250_SDMA_PAGING_VMID, bit = 1u << BC250_SDMA_PAGING_VMID;
    const u32 want[BC250_SDMA_VM_FLUSH_DWORDS] = {
        write, 0x100 + context, (u32)Root | 1u, write, 0x101 + context, (u32)(Root >> 32), write, 0x200, bit,
        equal, 0x200 << 2, 0, 0, 0, retry, equal, 0x201 << 2, 0, bit, bit, retry };
    unsigned i, bad = 0;

    for (i = 0; i < BC250_SDMA_VM_FLUSH_DWORDS; ++i) bad += Next() != want[i];
    return bad;
}

static unsigned Pad(u64 From, unsigned Dwords)              // the rule of the 2^32 byte boundary, written again
{
    u64 end = From + ((Dwords + FENCE_DW + 15u) & ~15u), boundary = (From / (1ull << 30) + 1) << 30;
    return end > boundary ? (unsigned)(boundary - From) : 0;
}

// The engine reads all that it was given: the pad, the parts in their order, one fence, NOPs up to the fetch size.
static void EngineRuns(ULONG Seq)
{
    unsigned pad = Pad(g_Engine.Read, g_Buffer.RingDwords), i, n, bad = 0;
    u64 fence = g_Adev.sdma.fence_mem.mc + 8 * BC250_PAGING_FENCE_SLOT;

    CHECK(g_Engine.Given - g_Engine.Read <= RING_DW);
    for (i = 0; i < pad; ++i) bad += Next() != g_Ring.funcs->nop;
    for (n = 0; n < g_Buffer.Parts; ++n) {
        if (!g_Buffer.Part[n].Native) {
            for (i = 0; i < g_Buffer.Part[n].Dwords; ++i) bad += Next() != g_Buffer.Private[g_Buffer.Part[n].First + i];
            continue;
        }
        bad += Flush(g_Buffer.Part[n].Root);
        while ((g_Engine.Read & 7u) != 2) bad += Next() != g_Ring.funcs->nop;
        bad += Next() != (SDMA_PKT_HEADER_OP(SDMA_OP_INDIRECT) | SDMA_PKT_INDIRECT_HEADER_VMID(BC250_SDMA_PAGING_VMID));
        bad += Next() != (u32)g_Buffer.Part[n].Ib; bad += Next() != (u32)(g_Buffer.Part[n].Ib >> 32);
        bad += Next() != g_Buffer.Part[n].Dwords;
        bad += Next() != (u32)g_Buffer.Part[n].Csa; bad += Next() != (u32)(g_Buffer.Part[n].Csa >> 32);
    }
    bad += Next() != (SDMA_PKT_HEADER_OP(SDMA_OP_FENCE) | SDMA_PKT_FENCE_HEADER_MTYPE(0x3));
    bad += Next() != (u32)fence; bad += Next() != (u32)(fence >> 32); bad += Next() != Seq;
    bad += Next() != SDMA_PKT_HEADER_OP(SDMA_OP_TRAP); bad += Next() != 0;
    while (g_Engine.Read & 15u) bad += Next() != g_Ring.funcs->nop;
    CHECK(bad == 0);
    CHECK(g_Engine.Read == g_Engine.Given);
    CHECK(g_Engine.Doorbells == (pad ? 2u : 1u));           // the pad goes out by itself, before the submission
    g_Engine.Read = g_Engine.Given;
    g_FencePage[BC250_PAGING_FENCE_SLOT] = Seq;
}

// A submission that the driver must accept. The engine runs it and the driver retires it.
static void Accept(void)
{
    LONG64 generation = g_Device.PteGen;
    ULONG seq = 0;

    g_Engine.Doorbells = 0;
    CHECK(Submit(&seq) == STATUS_SUCCESS && seq != 0 && g_Gfx.PagingSubmitInFlight == 1);
    CHECK(g_Device.PteGen == generation + 1);
    CHECK(!GfxPagingFenceArrivedAccess(&g_Device, seq));
    EngineRuns(seq);
    CHECK(GfxPagingFenceArrivedAccess(&g_Device, seq) && g_Gfx.PagingSubmitInFlight == 0);
}

// A submission that the driver must refuse. The engine gets nothing, or the NOPs up to the boundary. The node then
// closes, and an adapter reset with an idle ring opens it again without a new start of the ring (wddm.c).
static void Refuse(NTSTATUS Want)
{
    unsigned bad = 0;
    ULONG seq = 77;

    CHECK(Submit(&seq) == Want && seq == 0 && g_Gfx.PagingSubmitInFlight == 0);
    while (g_Engine.Read < g_Engine.Given) bad += Next() != g_Ring.funcs->nop;
    CHECK(bad == 0);
    GfxPagingSubmitFailAccess(&g_Device);
    CHECK(g_Gfx.PagingSubmitFailed == 1);
    CHECK(Submit(&seq) == STATUS_DEVICE_HARDWARE_ERROR);
    CHECK(GfxPagingReopenAfterReset(&g_Device) && g_Gfx.PagingSubmitFailed == 0);
}

static int Fits(void) { return ((g_Buffer.RingDwords + FENCE_DW + 15u) & ~15u) <= MAX_DW; }

static void Fixed(void)
{
    const u64 boundary = 1ull << 30;
    ULONG seq = 0;
    unsigned i;

    // A buffer that does not fit is refused, and the submissions around it run one time each.
    Start(0x500);
    BufferReset(); AddDirect(100); Accept();
    BufferReset(); AddDirect(MAX_DW - FENCE_DW); CHECK(Fits()); Accept();
    BufferReset(); AddDirect(MAX_DW - FENCE_DW + 1); CHECK(!Fits()); Refuse(STATUS_INVALID_PARAMETER);
    BufferReset(); AddDirect(40); Accept();
    // The same at the 2^32 byte boundary: the pad is out before the refusal, and it stays out.
    Start(boundary - 512);
    BufferReset(); AddDirect(100); Accept();
    BufferReset(); AddDirect(MAX_DW); Refuse(STATUS_INVALID_PARAMETER);
    CHECK(g_Engine.Read == boundary);
    BufferReset(); AddDirect(40); Accept();
    // The first submission of a ring is the one that does not fit.
    Start(0x40);
    BufferReset(); AddDirect(MAX_DW); Refuse(STATUS_INVALID_PARAMETER); BufferReset(); AddDirect(3); Accept();
    // A packet that is refused after the reservation: the dwords in front of it are taken back.
    Start(0x100);
    BufferReset(); AddDirect(16); Accept();
    g_Adev.vmhub[AMDGPU_GFXHUB(0)].vmhub_funcs = NULL;
    BufferReset(); AddDirect(20); AddNative(); Refuse(STATUS_INVALID_PARAMETER);
    g_Adev.vmhub[AMDGPU_GFXHUB(0)].vmhub_funcs = &g_HubFuncs;
    Accept();
    // The most native records of the smallest size that the builder can put into one buffer.
    Start(0);
    BufferReset();
    for (i = 0; i < (MAX_DW - 10) * 4 / 192; ++i) AddNative();
    CHECK(Fits()); Accept();
    // One submission at a time: the second one changes nothing.
    Start(0x200);
    BufferReset(); AddDirect(8);
    g_Engine.Doorbells = 0;
    CHECK(Submit(&seq) == STATUS_SUCCESS && seq == 1);
    { ULONG second = 5; CHECK(Submit(&second) == STATUS_DEVICE_BUSY && second == 0); }
    EngineRuns(seq);
    CHECK(GfxPagingFenceArrivedAccess(&g_Device, seq));
    // The sequence goes from its last value to 1: 0 is never used.
    g_Gfx.FenceSeq = -2; Accept(); CHECK(g_Gfx.PagingSubmitSeq == MAXULONG);
    Accept(); CHECK(g_Gfx.PagingSubmitSeq == 1);
    // A damaged record and a missing fence page: refused before the ring is touched.
    g_Buffer.Private[0] ^= 1; Refuse(STATUS_INVALID_PARAMETER); g_Buffer.Private[0] ^= 1;
    g_Adev.sdma.fence_mem.cpu = NULL;
    CHECK(Submit(&seq) == STATUS_INSUFFICIENT_RESOURCES && g_Gfx.PagingSubmitInFlight == 0);
    g_Adev.sdma.fence_mem.cpu = g_FencePage;
    Accept();
}

static void Sweep(void)
{
    unsigned run, step, i, refused = 0, padded = 0, native = 0;

    for (run = 0; run < 400; ++run) {
        // Each run begins less than one ring length in front of a 2^30 dword boundary, or at a small pointer.
        u64 from = Random(4) ? ((u64)(1 + Random(8)) << 30) - 16u * Random(RING_DW / 16) : 16u * Random(RING_DW);
        Start(from);
        for (step = 0; step < 24; ++step) {
            unsigned parts = 1 + Random(6), kind = Random(8);
            BufferReset();
            if (kind == 0) for (i = 0; i < 80; ++i) AddNative();
            for (i = 0; i < parts; ++i)
                if (Random(3)) AddDirect(1 + Random(kind == 1 ? 2000 : 300)); else AddNative();
            for (i = 0; i < g_Buffer.Parts; ++i) native += (unsigned)g_Buffer.Part[i].Native;
            padded += Pad(g_Engine.Read, g_Buffer.RingDwords) != 0;
            if (Fits()) Accept(); else { ++refused; Refuse(STATUS_INVALID_PARAMETER); }
        }
    }
    CHECK(refused > 100 && padded > 100 && native > 10000);
    printf("sweep: 9600 submissions, %u refused, %u with a pad, %u native records\n", refused, padded, native);
}

int main(void)
{
    Fixed();
    Sweep();
    printf("paging submit: %u checks, %u failures\n", g_Checks, g_Failures);
    return g_Failures ? 1 : 0;
}
