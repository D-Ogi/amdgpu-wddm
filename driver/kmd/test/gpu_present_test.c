/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host test of WddmBuildGpuPresent (driver/kmd/wddm.c) with the real allocation snapshot
 * (wddm_allocation_identity.inc), the real blit planner (blit_plan.c) and the real GFX copy emitter
 * (gfx_blt.c, gfx_copy.c).
 *
 * Checks:
 *   1. Same-format 8-bit RGB pairs (A8R8G8B8, X8R8G8B8, A8B8G8R8, X8B8G8R8) still build a copy IB
 *      whose decoded CP DMA spans match an independent pixel oracle.
 *   2. Same-format 10-bit (A2B10G10R10, 4 bytes per pixel) and half-float (A16B16G16R16F, 8 bytes
 *      per pixel) pairs build a copy IB with exact row byte counts and offsets, including sub-rects
 *      and stretched Present geometry.
 *   3. Two different formats (8-bit, 10-bit or half-float) are still refused by the allocation
 *      snapshot with STATUS_INVALID_HANDLE and count Bc250SnapshotFormat.
 *   4. Same-format pairs whose row is absent or whose pixel size is outside 4 and 8 bytes (A8,
 *      A2R10G10B10, unknown) are refused with STATUS_GRAPHICS_CANNOTCOLORCONVERT.
 *   5. An 8-byte surface with a pitch that is not a multiple of 8 bytes, or narrower than width * 8,
 *      is refused by the emitter with STATUS_INVALID_PARAMETER.
 *   6. The shared surface format table carries X8B8G8R8 with 4 bytes per pixel, no DXGI format and
 *      no policy bit, so source modes and scan-out admission do not change.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "object_index.h"
#include "log_rate.h"
#include "gfx_blt.h"
#include "gfx_copy.h"
#include "gfx_copy_fields.h"
#include "display_modes.h"
#include "scanout_admit.h"

typedef void* HANDLE;
typedef unsigned char UCHAR;
typedef unsigned int ULONG, UINT;
typedef long LONG;
typedef long long LONG64, LONGLONG;
typedef unsigned long long ULONGLONG;
typedef uintptr_t ULONG_PTR;
typedef size_t SIZE_T;
typedef int BOOLEAN, KIRQL;
typedef unsigned int NTSTATUS;

#define TRUE 1
#define FALSE 0
#define PASSIVE_LEVEL 0
#define APC_LEVEL 1
#define PAGE_SIZE 4096u
#define MAXULONG 0xffffffffu
#define MAXULONGLONG 0xffffffffffffffffull
#define POOL_FLAG_NON_PAGED 0u
#define FIELD_OFFSET(t, f) offsetof(t, f)
#define C_ASSERT(e) typedef char bc250_c_assert_[(e) ? 1 : -1]
#define UNREFERENCED_PARAMETER(x) ((void)(x))

#define STATUS_SUCCESS                          0x00000000u
#define STATUS_INVALID_HANDLE                   0xC0000008u
#define STATUS_INVALID_PARAMETER                0xC000000Du
#define STATUS_INSUFFICIENT_RESOURCES           0xC000009Au
#define STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER 0xC01E0001u
#define STATUS_GRAPHICS_CANNOTCOLORCONVERT      0xC01E0306u

#define D3DDDIFMT_A8R8G8B8      21u
#define D3DDDIFMT_X8R8G8B8      22u
#define D3DDDIFMT_A8            28u
#define D3DDDIFMT_A2B10G10R10   31u
#define D3DDDIFMT_A8B8G8R8      32u
#define D3DDDIFMT_X8B8G8R8      33u
#define D3DDDIFMT_A2R10G10B10   35u
#define D3DDDIFMT_A16B16G16R16F 113u

#define BC250_WDDM_MAGIC_ALLOCATION 1u
#define BC250_WDDM_MAGIC_OPENED     2u
#define BC250_WDDM_NODE_3D          0u
#define BC250_WDDM_TAG              0x30353242u
#define BC250_GPU_PRESENT_REFUSAL_LOGS 16
#define DXGK_HANDLE_ALLOCATION      1u
#define DXGK_PRESENT_SOURCE_INDEX      1u
#define DXGK_PRESENT_DESTINATION_INDEX 2u
#define DXGK_PRESENT_MAX_INDEX         2u

typedef struct { LONG left, top, right, bottom; } RECT;
typedef struct { HANDLE hObject; ULONG Type; struct { ULONG Value; } Flags; } DXGKARGCB_GETHANDLEDATA;
typedef struct { ULONG Type; HANDLE ReleaseHandle; } DXGKARGCB_RELEASEHANDLEDATA;
typedef struct { HANDLE hAllocation; } DXGK_OPENALLOCATIONINFO;
typedef struct {
    size_t Size;
    void* (*DxgkCbGetHandleData)(const DXGKARGCB_GETHANDLEDATA*);
    void* (*DxgkCbAcquireHandleData)(const DXGKARGCB_GETHANDLEDATA*, HANDLE*);
    void (*DxgkCbReleaseHandleData)(DXGKARGCB_RELEASEHANDLEDATA);
} DXGKRNL_INTERFACE;
typedef struct { void* Wddm; DXGKRNL_INTERFACE Dxgk; } BC250_DEVICE;
typedef struct { ULONG Width, Height, Pitch, Format; ULONGLONG Size; } BC250_WDDM_ALLOCATION_PRIVATE;
typedef struct {
    void* HashNext;
    ULONGLONG Serial;
    ULONG Magic;
    BC250_DEVICE* Device;
    HANDLE OwnerDevice, BackingAllocation;
    ULONGLONG BackingSerial;
    BOOLEAN UmdAlloc;
    BOOLEAN UmdContext;
    UINT NodeOrdinal;
    UINT AllocationListSize;
    ULONGLONG RootPhysical;
    BC250_WDDM_ALLOCATION_PRIVATE Allocation;
} BC250_WDDM_OBJECT;
typedef struct { ULONG Words[8]; } BC250_PRESENT_PACKET;
typedef struct {
    HANDLE hDeviceSpecificAllocation;
    ULONGLONG AllocationVirtualAddress;
    UINT PhysicalAdapterIndex;
} DXGK_PRESENTALLOCATIONINFO;
typedef struct {
    struct { UINT Value; } Flags;
    void* pDmaBuffer;
    UINT DmaSize;
    void* pDmaBufferPrivateData;
    UINT DmaBufferPrivateDataSize;
    ULONGLONG DmaBufferGpuVirtualAddress;
    DXGK_PRESENTALLOCATIONINFO* pAllocationInfo;
    UINT MultipassOffset;
    RECT SrcRect;
    RECT DstRect;
    UINT SubRectCnt;
    const RECT* pDstSubRects;
} DXGKARG_PRESENT;

#include "present_snapshot.h"

typedef struct {
    int Lock;
    BOOLEAN Stopping, GpuPresentGate, HandleIdentityProbe;
    int HandleIdentityProbeCalls[2];
    BC250_OBJECT_INDEX ObjectIndex;
    ULONGLONG ObjectSerial;
    LONG64 GpuPresentSnapshotRefusals[Bc250SnapshotRefusalCount];
    LONG64 GpuPresentParameterRefusals[Bc250GpuPresentStepCount];
    LONG64 GpuPresentScaled;
    LONG64 GpuPresentClipped;
    LONG64 GpuPresentRecords;
} BC250_WDDM;

static unsigned g_checks, g_failures;
#define CHECK(c) do { ++g_checks; if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); ++g_failures; } } while (0)

static KIRQL g_irql;
static int g_locked;
static KIRQL KeGetCurrentIrql(void) { return g_irql; }
static void KeAcquireSpinLock(int* lock, KIRQL* old) { (void)lock; g_locked = 1; *old = g_irql; g_irql = 2; }
static void KeReleaseSpinLock(int* lock, KIRQL old) { (void)lock; g_locked = 0; g_irql = old; }
static void KeMemoryBarrier(void) {}
static int InterlockedIncrement(int* p) { return ++*p; }
static LONG64 InterlockedIncrement64(LONG64* p) { return ++*p; }
static size_t RtlCompareMemory(const void* a, const void* b, size_t n) { return memcmp(a, b, n) ? 0 : n; }
static void RtlCopyMemory(void* d, const void* s, size_t n) { memcpy(d, s, n); }
#define RtlZeroMemory(p, n) memset((p), 0, (n))
static void* ExAllocatePool2(ULONG flags, SIZE_T bytes, ULONG tag) { (void)flags; (void)tag; return calloc(1, bytes); }
static void ExFreePoolWithTag(void* p, ULONG tag) { (void)tag; free(p); }
static void GuardLog(const char* fmt, ...) { (void)fmt; }

#include "wddm_allocation_identity.inc"

/* ACTUAL_GPU_PRESENT */

static BC250_WDDM g_wddm;
static BC250_DEVICE g_dev;
static BC250_WDDM_OBJECT g_ctx, g_srcBack, g_dstBack, g_srcOpen, g_dstOpen;
static void* g_buckets[BC250_OBJECT_INDEX_BUCKETS];

static void InsertObj(BC250_WDDM_OBJECT* o, ULONG magic)
{
    memset(o, 0, sizeof(*o));
    o->Magic = magic;
    o->Device = &g_dev;
    o->OwnerDevice = &g_dev;
    o->Serial = ++g_wddm.ObjectSerial;
    Bc250ObjectIndexInsert(&g_wddm.ObjectIndex, o);
}

static void SetupPair(ULONG srcFmt, ULONG srcW, ULONG srcH, ULONG srcPitch, ULONGLONG srcSize,
                      ULONG dstFmt, ULONG dstW, ULONG dstH, ULONG dstPitch, ULONGLONG dstSize)
{
    memset(&g_wddm, 0, sizeof(g_wddm));
    memset(&g_dev, 0, sizeof(g_dev));
    memset(&g_ctx, 0, sizeof(g_ctx));
    memset(g_buckets, 0, sizeof(g_buckets));
    Bc250ObjectIndexInit(&g_wddm.ObjectIndex, g_buckets, (unsigned long)offsetof(BC250_WDDM_OBJECT, HashNext));
    g_wddm.GpuPresentGate = TRUE;
    g_dev.Wddm = &g_wddm;
    g_ctx.Device = &g_dev;
    g_ctx.OwnerDevice = &g_dev;
    g_ctx.NodeOrdinal = BC250_WDDM_NODE_3D;
    g_ctx.AllocationListSize = 4;
    g_ctx.UmdContext = FALSE;

    InsertObj(&g_srcBack, BC250_WDDM_MAGIC_ALLOCATION);
    InsertObj(&g_dstBack, BC250_WDDM_MAGIC_ALLOCATION);
    InsertObj(&g_srcOpen, BC250_WDDM_MAGIC_OPENED);
    InsertObj(&g_dstOpen, BC250_WDDM_MAGIC_OPENED);

    g_srcBack.Allocation.Width = srcW;
    g_srcBack.Allocation.Height = srcH;
    g_srcBack.Allocation.Pitch = srcPitch;
    g_srcBack.Allocation.Format = srcFmt;
    g_srcBack.Allocation.Size = srcSize;
    g_srcOpen.Allocation = g_srcBack.Allocation;
    g_srcOpen.BackingAllocation = &g_srcBack;
    g_srcOpen.BackingSerial = g_srcBack.Serial;

    g_dstBack.Allocation.Width = dstW;
    g_dstBack.Allocation.Height = dstH;
    g_dstBack.Allocation.Pitch = dstPitch;
    g_dstBack.Allocation.Format = dstFmt;
    g_dstBack.Allocation.Size = dstSize;
    g_dstOpen.Allocation = g_dstBack.Allocation;
    g_dstOpen.BackingAllocation = &g_dstBack;
    g_dstOpen.BackingSerial = g_dstBack.Serial;
}

/* Execute WddmBuildGpuPresent to completion and replay its CP DMA spans into a byte buffer,
 * checking every copied byte against an independent pixel oracle of bpp bytes per pixel. */
static NTSTATUS RunPresentAndVerify(ULONG fmt, unsigned int bpp,
                                    ULONG srcW, ULONG srcH, ULONG srcPitch,
                                    ULONG dstW, ULONG dstH, ULONG dstPitch,
                                    RECT sr, RECT dr, const RECT* subRects, UINT subCnt)
{
    static unsigned char srcBytes[16384], actual[16384], expected[16384];
    ULONG dma[128];
    unsigned char priv[64];
    DXGK_PRESENTALLOCATIONINFO allocInfo[3];
    DXGKARG_PRESENT present;
    ULONGLONG srcSize = (ULONGLONG)srcPitch * srcH;
    ULONGLONG dstSize = (ULONGLONG)dstPitch * dstH;
    ULONGLONG srcVa = 0x100000000ull, dstVa = 0x200000000ull, ibVa = 0x300000000ull;
    NTSTATUS status = STATUS_SUCCESS;
    UINT offset = 0, attempts = 0, i, x, y, k;

    SetupPair(fmt, srcW, srcH, srcPitch, srcSize, fmt, dstW, dstH, dstPitch, dstSize);
    for (i = 0; i < sizeof(srcBytes); ++i) srcBytes[i] = (unsigned char)(i * 41u + 17u);
    memset(actual, 0xCC, sizeof(actual));
    memset(expected, 0xCC, sizeof(expected));

    memset(allocInfo, 0, sizeof(allocInfo));
    allocInfo[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation = &g_srcOpen;
    allocInfo[DXGK_PRESENT_SOURCE_INDEX].AllocationVirtualAddress = srcVa;
    allocInfo[DXGK_PRESENT_DESTINATION_INDEX].hDeviceSpecificAllocation = &g_dstOpen;
    allocInfo[DXGK_PRESENT_DESTINATION_INDEX].AllocationVirtualAddress = dstVa;

    do {
        UINT prior = offset, packets, j;
        memset(dma, 0xAA, sizeof(dma));
        memset(priv, 0x55, sizeof(priv));
        memset(&present, 0, sizeof(present));
        present.Flags.Value = 1;
        present.pDmaBuffer = dma;
        present.DmaSize = sizeof(dma);
        present.pDmaBufferPrivateData = priv;
        present.DmaBufferPrivateDataSize = sizeof(priv);
        present.DmaBufferGpuVirtualAddress = ibVa;
        present.pAllocationInfo = allocInfo;
        present.MultipassOffset = offset;
        present.SrcRect = sr;
        present.DstRect = dr;
        present.SubRectCnt = subCnt;
        present.pDstSubRects = subRects;

        status = WddmBuildGpuPresent(&g_ctx, &present);
        if (status != STATUS_SUCCESS && status != STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER)
            return status;
        CHECK(Bc250GfxPresentMatches(priv, sizeof(priv), ibVa, sizeof(dma)));
        packets = present.MultipassOffset - prior;
        CHECK(8u + 7u * packets <= sizeof(dma) / 4u);
        for (j = 8u; j < 8u + 7u * packets; j += 7u) {
            ULONGLONG from = (((ULONGLONG)dma[j + 3u] << 32) | dma[j + 2u]) - srcVa;
            ULONGLONG to = (((ULONGLONG)dma[j + 5u] << 32) | dma[j + 4u]) - dstVa;
            UINT bytes = dma[j + 6u] & S_506_BYTE_COUNT(~0u);
            CHECK(from + bytes <= srcSize && to + bytes <= dstSize);
            if (from + bytes <= sizeof(srcBytes) && to + bytes <= sizeof(actual))
                memcpy(actual + to, srcBytes + from, bytes);
        }
        offset = present.MultipassOffset;
        CHECK(++attempts <= 64u);
    } while (status == STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER);

    for (y = 0; y < dstH; ++y) {
        for (x = 0; x < dstW; ++x) {
            int hit = subCnt == 0;
            for (k = 0; k < subCnt; ++k) {
                if ((LONG)x >= subRects[k].left && (LONG)x < subRects[k].right &&
                    (LONG)y >= subRects[k].top && (LONG)y < subRects[k].bottom)
                    hit = 1;
            }
            if (!hit || (LONG)x < dr.left || (LONG)x >= dr.right || (LONG)y < dr.top || (LONG)y >= dr.bottom)
                continue;
            {
                double fx = ((double)x - dr.left + 0.5) * (sr.right - sr.left) / (double)(dr.right - dr.left);
                double fy = ((double)y - dr.top + 0.5) * (sr.bottom - sr.top) / (double)(dr.bottom - dr.top);
                UINT sx = (UINT)(sr.left + (int)fx);
                UINT sy = (UINT)(sr.top + (int)fy);
                CHECK(sx < srcW && sy < srcH);
                memcpy(expected + (size_t)y * dstPitch + (size_t)x * bpp,
                       srcBytes + (size_t)sy * srcPitch + (size_t)sx * bpp, bpp);
            }
        }
    }
    CHECK(memcmp(actual, expected, (size_t)dstSize) == 0);
    return status;
}

static NTSTATUS RunPairWithFlags(ULONG flags,
                                 ULONG srcFmt, ULONG srcW, ULONG srcH, ULONG srcPitch,
                                 ULONG dstFmt, ULONG dstW, ULONG dstH, ULONG dstPitch)
{
    ULONG dma[64];
    unsigned char priv[64];
    DXGK_PRESENTALLOCATIONINFO allocInfo[3];
    DXGKARG_PRESENT present;
    RECT sr = {0, 0, (LONG)srcW, (LONG)srcH};
    RECT dr = {0, 0, (LONG)dstW, (LONG)dstH};

    SetupPair(srcFmt, srcW, srcH, srcPitch, (ULONGLONG)srcPitch * srcH,
              dstFmt, dstW, dstH, dstPitch, (ULONGLONG)dstPitch * dstH);
    memset(allocInfo, 0, sizeof(allocInfo));
    allocInfo[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation = &g_srcOpen;
    allocInfo[DXGK_PRESENT_SOURCE_INDEX].AllocationVirtualAddress = 0x100000000ull;
    allocInfo[DXGK_PRESENT_DESTINATION_INDEX].hDeviceSpecificAllocation = &g_dstOpen;
    allocInfo[DXGK_PRESENT_DESTINATION_INDEX].AllocationVirtualAddress = 0x200000000ull;

    memset(&present, 0, sizeof(present));
    present.Flags.Value = flags;
    present.pDmaBuffer = dma;
    present.DmaSize = sizeof(dma);
    present.pDmaBufferPrivateData = priv;
    present.DmaBufferPrivateDataSize = sizeof(priv);
    present.DmaBufferGpuVirtualAddress = 0x300000000ull;
    present.pAllocationInfo = allocInfo;
    present.SrcRect = sr;
    present.DstRect = dr;
    return WddmBuildGpuPresent(&g_ctx, &present);
}

static NTSTATUS RunPairOnce(ULONG srcFmt, ULONG srcW, ULONG srcH, ULONG srcPitch,
                            ULONG dstFmt, ULONG dstW, ULONG dstH, ULONG dstPitch)
{
    return RunPairWithFlags(1u, srcFmt, srcW, srcH, srcPitch, dstFmt, dstW, dstH, dstPitch);
}

int main(void)
{
    static const ULONG fourByteFormats[] = {
        D3DDDIFMT_A8R8G8B8, D3DDDIFMT_X8R8G8B8, D3DDDIFMT_A8B8G8R8, D3DDDIFMT_X8B8G8R8,
        D3DDDIFMT_A2B10G10R10
    };
    RECT sr = {1, 1, 7, 5};
    RECT dr = {2, 2, 8, 6};
    RECT sub[2] = {{2, 2, 5, 4}, {4, 3, 8, 6}};
    RECT srStretch = {0, 0, 6, 4};
    RECT drStretch = {0, -1, 10, 7};
    RECT subStretch = {0, 0, 10, 6};
    unsigned int i;

    /* 1 & 2. All 4-byte formats (8-bit unchanged + 10-bit A2B10G10R10). */
    for (i = 0; i < sizeof(fourByteFormats) / sizeof(fourByteFormats[0]); ++i) {
        ULONG fmt = fourByteFormats[i];
        CHECK(RunPresentAndVerify(fmt, 4u, 8, 6, 40, 10, 8, 48, sr, dr, sub, 2) == STATUS_SUCCESS);
        CHECK(RunPresentAndVerify(fmt, 4u, 8, 6, 40, 10, 6, 48, srStretch, drStretch, &subStretch, 1) == STATUS_SUCCESS);
    }

    /* 2b. 8-byte half-float format (A16B16G16R16F): rowBytes = width * 8, offsets = x * 8. */
    CHECK(RunPresentAndVerify(D3DDDIFMT_A16B16G16R16F, 8u, 8, 6, 72, 10, 8, 88, sr, dr, sub, 2) == STATUS_SUCCESS);
    CHECK(RunPresentAndVerify(D3DDDIFMT_A16B16G16R16F, 8u, 8, 6, 72, 10, 6, 88, srStretch, drStretch, &subStretch, 1) == STATUS_SUCCESS);

    /* 3. Different-format pairs are still refused by the snapshot (STATUS_INVALID_HANDLE). */
    CHECK(RunPairOnce(D3DDDIFMT_A8B8G8R8, 8, 6, 32, D3DDDIFMT_A8R8G8B8, 8, 6, 32) == STATUS_INVALID_HANDLE);
    CHECK(g_wddm.GpuPresentSnapshotRefusals[Bc250SnapshotFormat] == 1);
    CHECK(RunPairOnce(D3DDDIFMT_A2B10G10R10, 8, 6, 32, D3DDDIFMT_A8R8G8B8, 8, 6, 32) == STATUS_INVALID_HANDLE);
    CHECK(g_wddm.GpuPresentSnapshotRefusals[Bc250SnapshotFormat] == 1);
    CHECK(RunPairOnce(D3DDDIFMT_A16B16G16R16F, 8, 6, 64, D3DDDIFMT_A8R8G8B8, 8, 6, 32) == STATUS_INVALID_HANDLE);
    CHECK(g_wddm.GpuPresentSnapshotRefusals[Bc250SnapshotFormat] == 1);
    CHECK(RunPairOnce(D3DDDIFMT_A2B10G10R10, 8, 6, 32, D3DDDIFMT_A16B16G16R16F, 8, 6, 64) == STATUS_INVALID_HANDLE);
    CHECK(g_wddm.GpuPresentSnapshotRefusals[Bc250SnapshotFormat] == 1);

    /* 4. Same-format pairs outside 4/8-byte table rows stay refused with CANNOTCOLORCONVERT. */
    CHECK(RunPairOnce(D3DDDIFMT_A8, 8, 6, 16, D3DDDIFMT_A8, 8, 6, 16) == STATUS_GRAPHICS_CANNOTCOLORCONVERT);
    CHECK(RunPairOnce(D3DDDIFMT_A2R10G10B10, 8, 6, 32, D3DDDIFMT_A2R10G10B10, 8, 6, 32) == STATUS_GRAPHICS_CANNOTCOLORCONVERT);
    CHECK(RunPairOnce(0u, 8, 6, 32, 0u, 8, 6, 32) == STATUS_GRAPHICS_CANNOTCOLORCONVERT);
    CHECK(RunPairOnce(999u, 8, 6, 32, 999u, 8, 6, 32) == STATUS_GRAPHICS_CANNOTCOLORCONVERT);

    /* 5. 8-byte pitch alignment and row width checks reach the planner and refuse cleanly. */
    CHECK(RunPairOnce(D3DDDIFMT_A16B16G16R16F, 8, 6, 68, D3DDDIFMT_A16B16G16R16F, 8, 6, 64) == STATUS_INVALID_PARAMETER);
    CHECK(RunPairOnce(D3DDDIFMT_A16B16G16R16F, 8, 6, 32, D3DDDIFMT_A16B16G16R16F, 8, 6, 64) == STATUS_INVALID_PARAMETER);

    /* 5b. BD-440: Blt|LinearToSrgb (0x41) is admitted on sRGB-capable 8-bit shadow formats, refused on float/10-bit
     * and unknown flag combinations. */
    CHECK(RunPairWithFlags(0x41u, D3DDDIFMT_A8R8G8B8, 8, 6, 32, D3DDDIFMT_A8R8G8B8, 8, 6, 32) == STATUS_SUCCESS);
    CHECK(RunPairWithFlags(0x41u, D3DDDIFMT_A8B8G8R8, 8, 6, 32, D3DDDIFMT_A8B8G8R8, 8, 6, 32) == STATUS_SUCCESS);
    CHECK(RunPairWithFlags(0x41u, D3DDDIFMT_A16B16G16R16F, 8, 6, 64, D3DDDIFMT_A16B16G16R16F, 8, 6, 64) == STATUS_GRAPHICS_CANNOTCOLORCONVERT);
    CHECK(RunPairWithFlags(0x41u, D3DDDIFMT_A2B10G10R10, 8, 6, 32, D3DDDIFMT_A2B10G10R10, 8, 6, 32) == STATUS_GRAPHICS_CANNOTCOLORCONVERT);
    CHECK(RunPairWithFlags(0x41u, D3DDDIFMT_X8R8G8B8, 8, 6, 32, D3DDDIFMT_X8R8G8B8, 8, 6, 32) == STATUS_GRAPHICS_CANNOTCOLORCONVERT);
    CHECK(RunPairWithFlags(0x40u, D3DDDIFMT_A8R8G8B8, 8, 6, 32, D3DDDIFMT_A8R8G8B8, 8, 6, 32) == STATUS_INVALID_PARAMETER);
    CHECK(RunPairWithFlags(0x81u, D3DDDIFMT_A8R8G8B8, 8, 6, 32, D3DDDIFMT_A8R8G8B8, 8, 6, 32) == STATUS_INVALID_PARAMETER);

    /* 6. X8B8G8R8 row in the shared surface format table does not change source modes or scan-out admission. */
    {
        const AMDGPU_WDDM_SURFACE_FORMAT* x8b = amdgpu_wddm_surface_format_by_d3dddi(D3DDDIFMT_X8B8G8R8);
        unsigned long modes[BC250_SOURCE_MODE_MAX];
        unsigned long n;
        BC250_SCANOUT_CANDIDATE cand;
        unsigned long pitch = 0;
        unsigned long long bytes = 0;

        CHECK(x8b != NULL);
        if (x8b) {
            CHECK(x8b->dxgi == 0u && x8b->dxgi_srgb == 0u && x8b->bytes_per_pixel == 4u && x8b->policy == 0u);
        }
        n = Bc250SourceModeFormats(1, modes, BC250_SOURCE_MODE_MAX);
        CHECK(n == 3 && modes[0] == D3DDDIFMT_A8R8G8B8 && modes[1] == D3DDDIFMT_A8B8G8R8 && modes[2] == D3DDDIFMT_A2B10G10R10);
        CHECK(!Bc250SourceModeAdmitted(0, D3DDDIFMT_X8B8G8R8) && !Bc250SourceModeAdmitted(1, D3DDDIFMT_X8B8G8R8));
        CHECK(Bc250SourceModeStride(D3DDDIFMT_X8B8G8R8, 7680) == 0);
        memset(&cand, 0, sizeof(cand));
        cand.Width = 1920; cand.Height = 1200; cand.Pitch = 7680; cand.Format = D3DDDIFMT_X8B8G8R8;
        cand.Size = 7680ull * 1200ull; cand.Segment = 1; cand.Address = 0x200000000ull;
        CHECK(Bc250ScanoutAdmit(&cand, 1920, 1200, 1, &pitch, &bytes) == BC250_SCANOUT_FORMAT);
    }

    printf("gpu_present_test: %u checks, %u failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
