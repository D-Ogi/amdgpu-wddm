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

#endif /* BC250_MEMORY_LIMITS_H */
