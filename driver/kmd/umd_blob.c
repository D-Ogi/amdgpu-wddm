/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// See umd_blob.h. Little-endian reads, explicit, so a short or odd buffer cannot be a torn word and
// this file needs no header beyond its own.
#include "umd_blob.h"
#include "cpu_view_policy.h"

static unsigned long Rd32(const unsigned char* p)
{
    return (unsigned long)p[0]
        | ((unsigned long)p[1] << 8)
        | ((unsigned long)p[2] << 16)
        | ((unsigned long)p[3] << 24);
}

static unsigned long long Rd64(const unsigned char* p)
{
    return (unsigned long long)Rd32(p) | ((unsigned long long)Rd32(p + 4) << 32);
}

const char* UmdBlobStatusText(int status)
{
    switch (status)
    {
    case UMD_BLOB_OK: return "ok";
    case UMD_BLOB_TOO_SMALL: return "too small";
    case UMD_BLOB_BAD_MAGIC: return "bad magic";
    case UMD_BLOB_BAD_VERSION: return "bad version";
    case UMD_BLOB_BAD_SIZE: return "bad size";
    case UMD_BLOB_BAD_HEAP: return "bad heap";
    case UMD_BLOB_BAD_FLAGS: return "bad flags";
    case UMD_BLOB_BAD_VA: return "bad va";
    case UMD_BLOB_BAD_IP: return "bad ip";
    case UMD_BLOB_BAD_NODE: return "bad node";
    case UMD_BLOB_BAD_IB: return "bad ib";
    case UMD_BLOB_BAD_SCANOUT: return "bad scanout";
    default: return "unknown";
    }
}

int UmdBlobIsAlloc(const void* bytes, unsigned len)
{
    if (bytes == 0 || len < 4) return 0;
    return Rd32((const unsigned char*)bytes) == UMD_BLOB_ALLOC_MAGIC;
}

unsigned long UmdBlobFirstWord(const void* bytes, unsigned len)
{
    if (bytes == 0 || len < 4) return 0;
    return Rd32((const unsigned char*)bytes);
}

static void ClearAlloc(struct umd_alloc_view* out)
{
    if (out == 0) return;
    out->bytes = 0;
    out->alignment = 0;
    out->requested_va = 0;
    out->heap = 0;
    out->flags = 0;
    out->version = 0;
    out->exact_va = 0;
    out->gem_flags = 0;
    out->cache_policy_valid = 0;
    out->scanout = 0;
    out->history_buffer = 0;
    out->scanout_width = 0;
    out->scanout_height = 0;
    out->scanout_pitch = 0;
    out->scanout_format = 0;
}

static void ClearContext(struct umd_context_view* out)
{
    if (out == 0) return;
    out->ip_type = 0;
    out->node_ordinal = 0;
    out->priority = 0;
    out->flags = 0;
    out->compute = 0;
}

static void ClearSubmit(struct umd_submit_view* out)
{
    unsigned i;
    if (out == 0) return;
    out->num_ibs = 0;
    out->ip_type = 0;
    out->flags = 0;
    out->ib_va = 0;
    out->ib_bytes = 0;
    out->single_ib = 0;
    out->fence_va = out->fence_value = 0;
    for (i = 0; i < UMD_BLOB_SUBMIT_MAX_IBS; i++)
    {
        out->ibs[i].va = 0;
        out->ibs[i].bytes = 0;
    }
}

// BD-373: the kernel driver never writes into the BC2A allocation private data of a shared resource in the ENGINE
// LAYOUT form: this parser and its callers only read it. The opener checks the fields of that blob
// (Bc250SharedResourceAllocWhy, driver/contract/bc250_shared_resource_alloc.h); this rule no longer decides an open.
int UmdBlobParseAlloc(const void* bytes, unsigned len, struct umd_alloc_view* out)
{
    const unsigned char* p = (const unsigned char*)bytes;
    unsigned long magic, version, size, flags, heap;
    unsigned long long allocSize, align, requested;
    unsigned long scanoutWidth = 0, scanoutHeight = 0, scanoutPitch = 0, scanoutFormat = 0;
    unsigned long long gemFlags = 0;
    int scanout = 0, historyBuffer = 0;

    ClearAlloc(out);
    if (p == 0 || len < UMD_BLOB_ALLOC_BYTES) return UMD_BLOB_TOO_SMALL;
    magic = Rd32(p + 0);
    version = Rd32(p + 4);
    size = Rd32(p + 8);
    if (magic != UMD_BLOB_ALLOC_MAGIC) return UMD_BLOB_BAD_MAGIC;
    if (version < 1) return UMD_BLOB_BAD_VERSION;
    // A later version may be longer. Everything this reader knows is in the first version's bytes,
    // and only when the blob claims to be at least that long and the buffer actually holds the claim.
    if (size < UMD_BLOB_ALLOC_BYTES || len < size) return UMD_BLOB_BAD_SIZE;
    flags = Rd32(p + 12);
    allocSize = Rd64(p + 16);
    align = Rd64(p + 24);
    heap = Rd32(p + 32);
    gemFlags = Rd64(p + 40);
    requested = Rd64(p + 48);
    if (allocSize == 0 || allocSize > UMD_BLOB_ALLOC_MAX) return UMD_BLOB_BAD_SIZE;
    if (heap != UMD_BLOB_HEAP_GTT && heap != UMD_BLOB_HEAP_VRAM) return UMD_BLOB_BAD_HEAP;
    // Sparse and userptr are a different allocation, not a flag to ignore. Exact-VA with no address
    // cannot be honoured, so it is a refusal rather than "any VA".
    if ((flags & (UMD_BLOB_A_SPARSE | UMD_BLOB_A_USERPTR)) != 0) return UMD_BLOB_BAD_FLAGS;
    if ((flags & UMD_BLOB_A_EXACT_VA) != 0 && requested == 0) return UMD_BLOB_BAD_VA;
    // M15.14: the scan-out request. Version 3 is what put the four words in the reserved tail, so an
    // older producer asking for scan-out is describing nothing and is refused rather than read. The
    // aperture is never scanned out (wddm.c offers DirectFlip on the local segment alone), so VRAM is
    // part of the shape, not a later preference. Everything else - the POST geometry, the format's
    // policy bit, the segment the allocation really landed in - is scanout_admit.h's, at flip time.
    if ((flags & UMD_BLOB_A_SCANOUT) != 0)
    {
        if (version < UMD_BLOB_ALLOC_VERSION_SCANOUT || heap != UMD_BLOB_HEAP_VRAM) return UMD_BLOB_BAD_SCANOUT;
        scanoutWidth = Rd32(p + UMD_BLOB_ALLOC_SCANOUT_AT + 0);
        scanoutHeight = Rd32(p + UMD_BLOB_ALLOC_SCANOUT_AT + 4);
        scanoutPitch = Rd32(p + UMD_BLOB_ALLOC_SCANOUT_AT + 8);
        scanoutFormat = Rd32(p + UMD_BLOB_ALLOC_SCANOUT_AT + 12);
        if (scanoutWidth == 0 || scanoutHeight == 0 || scanoutPitch == 0 || scanoutFormat == 0)
            return UMD_BLOB_BAD_SCANOUT;
        // The rows must fit in the allocation this same blob asked for, so that no later reader has to
        // multiply the geometry out again to find that it never did.
        if ((unsigned long long)scanoutPitch * scanoutHeight > allocSize) return UMD_BLOB_BAD_SCANOUT;
        scanout = 1;
    }
    // BD-506: WDDM HistoryBuffer allocation (DXGK_ALLOCATIONINFOFLAGS_WDDM2_0::HistoryBuffer).
    // WDK contract: must reside in cache-coherent aperture (GTT), be CPU-visible and Cached, with
    // all other WDDM2 flags zero (never scan-out, never shared, never NO_CPU_ACCESS/USWC).
    if ((flags & UMD_BLOB_A_HISTORY_BUFFER) != 0)
    {
        if (version < UMD_BLOB_ALLOC_VERSION_HISTORY_BUFFER || heap != UMD_BLOB_HEAP_GTT ||
            (flags & (UMD_BLOB_A_SCANOUT | UMD_BLOB_A_SHARED)) != 0 ||
            (gemFlags & (UMD_BLOB_GEM_NO_CPU_ACCESS | UMD_BLOB_GEM_GTT_USWC)) != 0)
            return UMD_BLOB_BAD_FLAGS;
        historyBuffer = 1;
    }
    if (out != 0)
    {
        out->bytes = allocSize;
        out->alignment = align;
        out->requested_va = requested;
        out->heap = heap;
        out->flags = flags;
        out->version = version;
        out->gem_flags = gemFlags;
        out->cache_policy_valid = version >= 2;
        out->exact_va = (flags & UMD_BLOB_A_EXACT_VA) != 0;
        out->scanout = scanout;
        out->history_buffer = historyBuffer;
        out->scanout_width = scanoutWidth;
        out->scanout_height = scanoutHeight;
        out->scanout_pitch = scanoutPitch;
        out->scanout_format = scanoutFormat;
    }
    return UMD_BLOB_OK;
}

int UmdBlobAllocCpuCached(const struct umd_alloc_view* allocation)
{
    return allocation != 0 && allocation->cache_policy_valid && allocation->heap == UMD_BLOB_HEAP_GTT &&
        (allocation->gem_flags & (UMD_BLOB_GEM_NO_CPU_ACCESS | UMD_BLOB_GEM_GTT_USWC)) == 0;
}

// BD-210: VidMm gives every CpuVisible allocation a view of its whole backing store in the creating
// process, write-combined unless Cached, committed, and kept as a pool after the allocation is destroyed
// (unit A, 0.7.216.103-tester.31v3, 2026-10-21: one 248 MiB DEFAULT texture, which no CPU map ever asked
// for, added a 248 MiB PAGE_WRITECOMBINE range that stayed after the texture was released).
// A 32-bit process runs out of address space on views of device memory that nothing maps. The creator
// says whether it maps (AMDGPU_GEM_CREATE_NO_CPU_ACCESS): RADV refuses to map such a BO
// (radv_wddm2_bo_map), the D3D12 shell marks only GpuOnly heaps so, and HIP only memory it never maps.
// pfnLockCb "returns an error" on an allocation without the flag (d3dkmddi.h DXGK_ALLOCATIONINFOFLAGS),
// which is the answer such a creator already gets from its own code. A scan-out request keeps the flag,
// so the flip path sees the allocation it saw before. A version 1 blob's GEM word was never intent.
int UmdBlobAllocCpuVisible(const struct umd_alloc_view* allocation)
{
    return allocation == 0 || !allocation->cache_policy_valid || allocation->scanout ||
        (allocation->gem_flags & UMD_BLOB_GEM_NO_CPU_ACCESS) == 0;
}

// BD-210 G1: the CPU view that UmdBlobAllocCpuVisible keeps is still made at the create, for every allocation that
// may be mapped, also when nothing maps it (a host-visible DXVK or vkd3d-proton chunk that the application never
// writes). CpuVisibleOnDemand moves that view to the first Lock2 (cpu_view_policy.h, the one rule for UMD and LB7A
// allocations). The class of a UMD blob: a version 2 blob (the creator's GEM flags are intent) that may be mapped and
// asks for no scan-out is UMD_MAPPABLE, so the flip path sees the allocation it saw before; a NO_CPU_ACCESS blob has
// no view to defer; everything else is LEGACY and keeps the create-time view.
unsigned long UmdBlobCpuViewClass(const struct umd_alloc_view* allocation)
{
    if (allocation == 0 || !allocation->cache_policy_valid || allocation->scanout || allocation->history_buffer)
        return BC250_CPU_VIEW_LEGACY;
    if (!UmdBlobAllocCpuVisible(allocation)) return BC250_CPU_VIEW_GPU_ONLY;
    if ((allocation->flags & UMD_BLOB_A_SHARED) != 0) return BC250_CPU_VIEW_LEGACY;
    return BC250_CPU_VIEW_UMD_MAPPABLE;
}

// The shared rule with this blob's class and its placement. Only a GTT-heap blob is placed in the aperture alone
// (UmdBlobPlacement), so a VRAM-heap blob keeps its create-time view, also when shared residency lets it into the
// aperture: VidMm refuses the flag on a set with the local segment (cpu_view_policy.h).
int UmdBlobAllocCpuVisibleOnDemand(const struct umd_alloc_view* allocation, unsigned long supported,
                                   unsigned long aperture_set)
{
    return Bc250CpuViewOnDemandAllowed(UmdBlobCpuViewClass(allocation), UmdBlobAllocCpuVisible(allocation), supported,
                                       aperture_set);
}

int UmdBlobPlacement(const struct umd_alloc_view* allocation, unsigned long vram, unsigned long aperture,
                     int shared, struct umd_placement* out)
{
    unsigned long first = vram, second = 0;
    if (out == 0) return 0;
    if (allocation != 0 && allocation->heap == UMD_BLOB_HEAP_GTT) first = aperture;
    else if (allocation != 0 && shared && !allocation->scanout &&
             (allocation->gem_flags & UMD_BLOB_GEM_DISCARDABLE) == 0)
        second = aperture;
    if (first == 0 || first > 31 || second > 31 || second == first) {
        // Not a segment pair this driver has; nothing is offered rather than a shifted guess.
        out->preferred[0] = out->preferred[1] = out->supported = 0;
        return 0;
    }
    out->preferred[0] = first;
    out->preferred[1] = second;
    // A preference outside the supported set makes VidMm assert (d3dkmddi.h DXGK_ALLOCATIONINFO
    // SupportedReadSegmentSet), so the set is built from the preferences and nothing else.
    out->supported = (1ul << (first - 1)) | (second ? (1ul << (second - 1)) : 0ul);
    return second != 0;
}

int UmdBlobIpRunsOnNode(unsigned long Ip, unsigned Node)
{
    return (Ip == UMD_BLOB_IP_GFX && Node == UMD_BLOB_NODE_3D) ||
           (Ip == UMD_BLOB_IP_COMPUTE && Node == UMD_BLOB_NODE_COMPUTE)
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
           || (Ip == UMD_BLOB_IP_VCN_ENC && Node == UMD_BLOB_NODE_VCN)
#endif
           ;
}

int UmdBlobParseContext(const void* bytes, unsigned len, unsigned ddi_node, struct umd_context_view* out)
{
    const unsigned char* p = (const unsigned char*)bytes;
    unsigned long magic, version, size, ip, instance, ring, priority, node, flags;

    ClearContext(out);
    // Twelve bytes is the envelope. Version 1 is only 64 and has no node_ordinal, so requiring the
    // version-2 length before reading the version would hide that refusal behind "too small".
    if (p == 0 || len < 12) return UMD_BLOB_TOO_SMALL;
    magic = Rd32(p + 0);
    version = Rd32(p + 4);
    size = Rd32(p + 8);
    if (magic != UMD_BLOB_CONTEXT_MAGIC) return UMD_BLOB_BAD_MAGIC;
    // Version 1 has no node_ordinal. There is no writer of it, and a context without the cross-check
    // is the bug the field was added to catch, so version 1 is refused rather than accepted blindly.
    if (version < 2) return UMD_BLOB_BAD_VERSION;
    if (size < UMD_BLOB_CONTEXT_BYTES || len < size || len < UMD_BLOB_CONTEXT_BYTES) return UMD_BLOB_BAD_SIZE;
    flags = Rd32(p + 12);
    ip = Rd32(p + 16);
    instance = Rd32(p + 20);
    ring = Rd32(p + 24);
    priority = Rd32(p + 28);
    node = Rd32(p + UMD_BLOB_CONTEXT_V1);
    if ((ip != UMD_BLOB_IP_GFX && ip != UMD_BLOB_IP_COMPUTE
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
         && ip != UMD_BLOB_IP_VCN_ENC
#endif
        ) || instance != 0 || ring != 0) return UMD_BLOB_BAD_IP;
    if (node != ddi_node || !UmdBlobIpRunsOnNode(ip, node)) return UMD_BLOB_BAD_NODE;
    if (out != 0)
    {
        out->ip_type = ip;
        out->node_ordinal = node;
        out->priority = priority;
        out->flags = flags;
        // BD-127: the compute statement, read from version 3 up. An unknown flag bit is recorded and ignored,
        // never a refusal: the blob describes a context the KMD runs the same way whatever this bit says, and a
        // newer runtime must keep working with this driver (the header's VERSIONING rule).
        out->compute = version >= UMD_BLOB_CONTEXT_VERSION_COMPUTE && (flags & UMD_BLOB_C_COMPUTE) != 0;
    }
    return UMD_BLOB_OK;
}

int UmdBlobParseSubmit(const void* bytes, unsigned len, struct umd_submit_view* out)
{
    const unsigned char* p = (const unsigned char*)bytes;
    unsigned long magic, version, size, flags, ip, num, i, expect;
    unsigned long long firstVa = 0;
    unsigned long firstBytes = 0;

    struct umd_submit_ib parsed[UMD_BLOB_SUBMIT_MAX_IBS];

    ClearSubmit(out);
    if (p == 0 || len < UMD_BLOB_SUBMIT_PREFIX) return UMD_BLOB_TOO_SMALL;
    magic = Rd32(p + 0);
    version = Rd32(p + 4);
    size = Rd32(p + 8);
    flags = Rd32(p + 12);
    ip = Rd32(p + 16);
    num = Rd32(p + 20);
    if (magic != UMD_BLOB_SUBMIT_MAGIC) return UMD_BLOB_BAD_MAGIC;
    if (version < 1) return UMD_BLOB_BAD_VERSION;
    if (num < 1 || num > UMD_BLOB_SUBMIT_MAX_IBS) return UMD_BLOB_BAD_SIZE;
    expect = UMD_BLOB_SUBMIT_PREFIX + num * UMD_BLOB_IB_BYTES;
    // Equality, not ">=". The contract's size word is the used prefix, not the reserved tail of the
    // struct, so a winsys that writes sizeof(the whole struct) is a malformed blob and not a submit.
    if (size != expect || len < size) return UMD_BLOB_BAD_SIZE;
    if ((flags & ~UMD_BLOB_S_KNOWN_MASK) != 0) return UMD_BLOB_BAD_FLAGS;
    if (ip != UMD_BLOB_IP_GFX && ip != UMD_BLOB_IP_COMPUTE
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
        && ip != UMD_BLOB_IP_VCN_ENC
#endif
       ) return UMD_BLOB_BAD_IP;
    for (i = 0; i < num; i++)
    {
        const unsigned char* ib = p + UMD_BLOB_SUBMIT_PREFIX + i * UMD_BLOB_IB_BYTES;
        unsigned long long va = Rd64(ib + 0);
        unsigned long bytesIb = Rd32(ib + 8);
        unsigned long ipIb = Rd32(ib + 12);
        unsigned long instance = Rd32(ib + 16);
        unsigned long ring = Rd32(ib + 20);

        if (va == 0 || (va & 3ull) != 0) return UMD_BLOB_BAD_IB;
        if (bytesIb == 0 || (bytesIb & 3ul) != 0 || bytesIb / 4ul > UMD_BLOB_IB_MAX_DWORDS) return UMD_BLOB_BAD_IB;
        if (ipIb != ip || instance != 0 || ring != 0) return UMD_BLOB_BAD_IB;
        parsed[i].va = va;
        parsed[i].bytes = bytesIb;
        if (i == 0) { firstVa = va; firstBytes = bytesIb; }
    }
    if (out != 0)
    {
        out->num_ibs = num;
        out->ip_type = ip;
        out->flags = flags;
        out->ib_va = firstVa;
        out->ib_bytes = firstBytes;
        out->single_ib = (num == 1);
        out->fence_va = Rd64(p + 24);
        out->fence_value = Rd64(p + 32);
        for (i = 0; i < num; i++) out->ibs[i] = parsed[i];
    }
    return UMD_BLOB_OK;
}
