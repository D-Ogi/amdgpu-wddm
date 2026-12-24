/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Pure-C, WDK-free hardware-format memory limit checks for VRAM aperture geometry and
 * VidMm host-address limits (ADR 0022).
 *
 * Limits come from the AMD GFX10/GFX11 GMC and page-table address format rather than
 * fixed BC-250 board sizes:
 *   - GCMC_VM_FB_OFFSET / FB_LOCATION_BASE / FB_LOCATION_TOP carry 24-bit 16 MiB units.
 *   - GFX10/GFX11 GMC physical / DMA mask is 44 bits (16 TiB, matching Linux gmc_v10_0
 *     and gmc_v11_0 DMA_BIT_MASK(44)).
 *   - When IOMMU DMA remapping is active, device addresses may exceed CPU physical RAM,
 *     so bc250_pte_context.system_limit switches to 0 (hardware PTE format mask only)
 *     while physical-memory diagnostic probes remain fail-closed. */
#ifndef BC250_MEMORY_LIMITS_H
#define BC250_MEMORY_LIMITS_H

#if defined(_MSC_VER)
#define BC250_MEM_LIMITS_INLINE static __inline
#else
#define BC250_MEM_LIMITS_INLINE static inline
#endif

/* 44-bit GMC physical / DMA address space ceiling (16 TiB). Rejects corrupt all-ones
 * register reads (256 TiB) while admitting >16 GiB discrete GPUs and large-UMA APUs. */
#define BC250_VRAM_HW_ADDR_LIMIT  (1ull << 44)
#define BC250_VRAM_FB_FIELD_MASK  0x00FFFFFFul

/* Validate GCMC_VM_FB_OFFSET, FB_LOCATION_BASE, and FB_LOCATION_TOP against the
 * hardware register and 44-bit physical address format. Returns 1 on success and fills
 * any non-NULL output pointers; returns 0 and zeroes all non-NULL outputs on refusal. */
BC250_MEM_LIMITS_INLINE int Bc250VramRangeValid(
    unsigned long fbOffset,
    unsigned long fbBase,
    unsigned long fbTop,
    unsigned long long* outLength,
    unsigned long long* outPhysical,
    unsigned long long* outMcBase)
{
    unsigned long long length;
    unsigned long long phys;
    unsigned long long mc;

    if (outLength != 0) *outLength = 0ull;
    if (outPhysical != 0) *outPhysical = 0ull;
    if (outMcBase != 0) *outMcBase = 0ull;

    /* All three GCMC_VM_FB_* registers define only bits [23:0]; non-zero reserved bits
     * [31:24] (including bus-error 0xFFFFFFFF) are rejected rather than masked away. */
    if (fbOffset == 0ul || ((fbOffset | fbBase | fbTop) & ~BC250_VRAM_FB_FIELD_MASK) != 0ul || fbTop < fbBase) {
        return 0;
    }

    /* With 24-bit fbBase <= fbTop, 16 MiB <= length <= 256 TiB and mc + length <= (1ULL << 48). */
    length = ((unsigned long long)(fbTop - fbBase) + 1ull) << 24;
    phys = (unsigned long long)fbOffset << 24;
    mc = (unsigned long long)fbBase << 24;

    if (phys >= BC250_VRAM_HW_ADDR_LIMIT || length > BC250_VRAM_HW_ADDR_LIMIT - phys) {
        return 0;
    }

    if (outLength != 0) *outLength = length;
    if (outPhysical != 0) *outPhysical = phys;
    if (outMcBase != 0) *outMcBase = mc;
    return 1;
}

/* Select bc250_pte_context.system_limit: CPU physical RAM ceiling when addresses are
 * physical, or 0 (hardware PTE format limit only) when IOMMU DMA remapping is active. */
BC250_MEM_LIMITS_INLINE unsigned long long Bc250VidMmSystemLimit(
    int dmaRemappingActive,
    unsigned long long osPhysicalLimit)
{
    return dmaRemappingActive != 0 ? 0ull : osPhysicalLimit;
}

/* Inclusive highest device-visible DMA address for DXGK_PHYSICAL_MEMORY_CAPS.HighestVisibleAddress:
 * 0 or >48 defaults to 48-bit; 1..15 fails narrow to 16-bit (matching Bc250DeviceProfileDmaAddressBits);
 * [16..48] returns (1ULL << bits) - 1. */
BC250_MEM_LIMITS_INLINE unsigned long long Bc250DmaAddressMask(unsigned dmaAddressBits)
{
    unsigned bits;
    if (dmaAddressBits == 0u || dmaAddressBits > 48u) bits = 48u;
    else if (dmaAddressBits < 16u) bits = 16u;
    else bits = dmaAddressBits;
    return (1ull << bits) - 1ull;
}

/* Mask of valid 4 KiB page-aligned DMA address bits for GART/aperture PTEs and shadow state:
 * 0x0000FFFFFFFFF000ull for 48-bit BC-250 (matching AMDGPU_PTE_ADDR_MASK),
 * 0x00000FFFFFFFF000ull for 44-bit Phoenix (rejecting >= 16 TiB PFNs). */
BC250_MEM_LIMITS_INLINE unsigned long long Bc250ApertureValidAddrMask(unsigned dmaAddressBits)
{
    return Bc250DmaAddressMask(dmaAddressBits) & ~4095ull;
}

/* Validate a 4 KiB page-aligned DMA address (including UnmapApertureSegment.DummyPage,
 * where 0 is permitted by WDK and non-zero addresses must be aligned and fit DmaAddressBits). */
BC250_MEM_LIMITS_INLINE int Bc250DmaPageAddressValid(
    unsigned long long pageAddr,
    unsigned dmaAddressBits)
{
    return (pageAddr & ~Bc250ApertureValidAddrMask(dmaAddressBits)) == 0ull ? 1 : 0;
}

/* Resolved WDDM 2.4/2.9 IOMMU capability bits, shared by WddmDriverCaps and QueryAdapterInfo
 * so pre-StartDevice DXGK_IOMMU_CAPS and post-StartDevice DXGK_VIDMMCAPS never disagree and
 * never advertise IOMMU isolation or MAP_APERTURE_SEGMENT2 before the backing DDIs exist or
 * below their minimum WDDM versions (2.4 for IoMmuSecureModeSupported, 2.9 for MapAperture2). */
typedef struct _BC250_IOMMU_CAPS_POLICY {
    unsigned IommuIsolationSupported;
    unsigned DmaRemappingSupported;
    unsigned MapAperture2Supported;
} BC250_IOMMU_CAPS_POLICY;

BC250_MEM_LIMITS_INLINE void Bc250ResolveIommuCapsPolicy(
    int dmaRemappingCapable,
    unsigned wddmLevel,
    int exclusiveAccessImplemented,
    int mapAperture2Implemented,
    BC250_IOMMU_CAPS_POLICY* out)
{
    unsigned iso = 0u, remap = 0u;
    if (out == 0) return;
    if (dmaRemappingCapable != 0 && exclusiveAccessImplemented != 0 && wddmLevel >= 0x2400u) {
        iso = 1u;
        if (mapAperture2Implemented != 0 && wddmLevel >= 0x2900u) {
            remap = 1u;
        }
    }
    out->IommuIsolationSupported = iso;
    out->DmaRemappingSupported = remap;
    out->MapAperture2Supported = remap;
}

/* Validate optional UINT PhysicalAdapterIndex input on single-adapter QueryAdapterInfo queries.
 * InputDataSize == 0 is accepted; nonzero size must carry a non-NULL UINT equal to 0. */
BC250_MEM_LIMITS_INLINE int Bc250AdapterIndexInputValid(const void* inputData, unsigned inputDataSize)
{
    if (inputDataSize == 0u) return 1;
    if (inputData == 0 || inputDataSize < (unsigned)sizeof(unsigned)) return 0;
    return (*(const unsigned*)inputData == 0u) ? 1 : 0;
}

/* Native virtual paging (WddmBuildNativeVirtual) proves DMA buffer identity by comparing
 * translated page-table entries against CPU physical addresses and checks system addresses
 * against CPU physical VRAM ranges. Fail closed to the safe per-page fallback while IOMMU
 * DMA remapping is active until canonical backing-object identity is wired. */
BC250_MEM_LIMITS_INLINE int Bc250NativeVirtualAllowed(int dmaRemappingActive)
{
    return dmaRemappingActive == 0 ? 1 : 0;
}

/* Physical paging transfers (WddmPreparePhysicalTransfer) read raw CPU PFNs from an MDL
 * whenever SegmentId == 0. Fail closed while IOMMU DMA remapping is active so CPU PFNs are
 * never fed to SDMA as device logical addresses; local VRAM-to-VRAM transfers stay allowed. */
BC250_MEM_LIMITS_INLINE int Bc250PhysicalTransferAllowed(
    int dmaRemappingActive,
    unsigned srcSegmentId,
    unsigned dstSegmentId)
{
    if (dmaRemappingActive != 0 && (srcSegmentId == 0u || dstSegmentId == 0u)) {
        return 0;
    }
    return 1;
}

/* Resolve per-adapter top-of-VRAM reservation (GART, PSP TMR/ring, and kernel pool tail).
 * A zero device value falls back to defaultTopReserved (BC250_VRAM_TOP_RESERVED = 32 MiB on BC-250);
 * a non-zero adapter value lets another GPU family reserve a different tail size without hardcoding. */
BC250_MEM_LIMITS_INLINE unsigned long long Bc250ResolveVramTopReserved(
    unsigned long long deviceTopReserved,
    unsigned long long defaultTopReserved)
{
    return deviceTopReserved != 0ull ? deviceTopReserved : defaultTopReserved;
}

/* Verify that the resolved top-of-VRAM reservation covers a kernel tail consumer (pool, PSP,
 * GART, or SMU metrics page) so VidMm's offered segment cannot overlap that tail at runtime. */
BC250_MEM_LIMITS_INLINE int Bc250VramTailCovers(
    unsigned long long deviceTopReserved,
    unsigned long long defaultTopReserved,
    unsigned long long requiredTailBytes)
{
    return Bc250ResolveVramTopReserved(deviceTopReserved, defaultTopReserved) >= requiredTailBytes ? 1 : 0;
}

#endif /* BC250_MEMORY_LIMITS_H */
