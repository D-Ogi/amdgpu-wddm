/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/kmd/phoenix_dcn314_scanout.h - pure-C, WDK-free DCN 3.1.4 active-plane
 * scanout decoder, Phoenix IP-discovery register base extractors (DMU 3.1.4,
 * MMHUB 3.0.1, NBIO 7.7.0), and pinned Phoenix firmware manifest lookup.
 *
 * Register offsets verified against Linux v7.3 headers:
 *   - drivers/gpu/drm/amd/include/asic_reg/dcn/dcn_3_1_4_offset.h
 *   - drivers/gpu/drm/amd/include/asic_reg/dcn/dcn_3_1_4_sh_mask.h
 *   - drivers/gpu/drm/amd/include/asic_reg/mmhub/mmhub_3_0_1_offset.h
 *   - drivers/gpu/drm/amd/include/asic_reg/nbio/nbio_7_7_0_offset.h
 *
 * Pure C89/legacy MSVC compatible, zero WDK headers, zero CRT calls so the
 * exact same logic runs in WDK /kernel and MSVC/clang-cl host unit tests.
 */
#ifndef BC250_PHOENIX_DCN314_SCANOUT_H
#define BC250_PHOENIX_DCN314_SCANOUT_H

#include <stddef.h>
#include "asic_ip.h"
#include "ip_discovery.h"

/* Isolate amdgpu.h's `#define bool bc250_shim_bool` around nagi_phoenix_api.h in both
 * MSVC and clang-cl (kernel and user mode) C translation units so both include orders
 * with bc250_gfx.h compile cleanly with identical 1-byte _Bool ABI and zero C2371/
 * C4005/-Wmacro-redefined warnings. */
#if !defined(__cplusplus)
#if defined(bool) && !defined(__bool_true_false_are_defined)
#define BC250_PHX_DCN314_RESTORE_BOOL_MACRO 1
#pragma push_macro("bool")
#pragma push_macro("true")
#pragma push_macro("false")
#undef bool
#undef true
#undef false
#endif
#endif

#include "../phoenix/include/nagi_phoenix_api.h"

#if !defined(__cplusplus)
#if defined(BC250_PHX_DCN314_RESTORE_BOOL_MACRO)
#pragma pop_macro("false")
#pragma pop_macro("true")
#pragma pop_macro("bool")
#undef BC250_PHX_DCN314_RESTORE_BOOL_MACRO
#elif !defined(bool)
#define bool bool
#endif
#endif

#if defined(__cplusplus)
extern "C" {
#endif

#if defined(_MSC_VER)
#define BC250_PHX_DCN314_INLINE static __inline
#else
#define BC250_PHX_DCN314_INLINE static inline
#endif

/* DCN 3.1.4 HUBP / HUBPREQ dword offsets relative to DMU seg2 base (0x34C0 on Phoenix).
 * Four pipes (0..3) at fixed pipe stride 0xDC dwords (dcn_3_1_4_offset.h, dcn_3_1_4_sh_mask.h). */
#define BC250_PHX_DCN314_PIPE_COUNT                    4u
#define BC250_PHX_DCN314_PIPE_STRIDE                   0xDCu

#define BC250_PHX_DCN314_HUBP0_SURFACE_CONFIG          0x05E5u
#define BC250_PHX_DCN314_SURFACE_CONFIG_PIXEL_FMT_MASK 0x7Fu

#define BC250_PHX_DCN314_HUBP0_DCSURF_TILING_CONFIG        0x05E7u
#define BC250_PHX_DCN314_TILING_CONFIG_SW_MODE_MASK        0x0000001Fu
#define BC250_PHX_DCN314_TILING_CONFIG_DIM_TYPE_MASK       0x00000180u
#define BC250_PHX_DCN314_TILING_CONFIG_META_LINEAR_MASK    0x00000200u
#define BC250_PHX_DCN314_TILING_CONFIG_PIPE_ALIGNED_MASK   0x00000800u

#define BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_START          0x05E9u
#define BC250_PHX_DCN314_VIEWPORT_X_START_SHIFT            0u
#define BC250_PHX_DCN314_VIEWPORT_X_START_MASK             0x00003FFFu
#define BC250_PHX_DCN314_VIEWPORT_Y_START_SHIFT            16u
#define BC250_PHX_DCN314_VIEWPORT_Y_START_MASK             0x3FFF0000u

#define BC250_PHX_DCN314_HUBPREQ0_VMID_SETTINGS_0          0x0609u
#define BC250_PHX_DCN314_VMID_SETTINGS_0_VMID_SHIFT        0u
#define BC250_PHX_DCN314_VMID_SETTINGS_0_VMID_MASK         0x0000000Fu

#define BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_DIM        0x05EAu
#define BC250_PHX_DCN314_VIEWPORT_WIDTH_MASK           0x3FFFu
#define BC250_PHX_DCN314_VIEWPORT_HEIGHT_SHIFT         16u
#define BC250_PHX_DCN314_VIEWPORT_HEIGHT_MASK          0x3FFFu

#define BC250_PHX_DCN314_HUBP0_DCHUBP_CNTL             0x05F3u
#define BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN          0x1u
#define BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ 0x2u
#define BC250_PHX_DCN314_DCHUBP_CNTL_IN_BLANK          0x8u

#define BC250_PHX_DCN314_HUBPREQ0_SURFACE_PITCH        0x0607u
#define BC250_PHX_DCN314_SURFACE_PITCH_MASK            0x3FFFu

#define BC250_PHX_DCN314_HUBPREQ0_PRI_ADDR             0x060Au
#define BC250_PHX_DCN314_HUBPREQ0_PRI_ADDR_HI          0x060Bu

#define BC250_PHX_DCN314_HUBPREQ0_META_ADDR            0x0612u
#define BC250_PHX_DCN314_HUBPREQ0_META_ADDR_HI         0x0613u

#define BC250_PHX_DCN314_HUBPREQ0_SURFACE_CONTROL      0x061Au
#define BC250_PHX_DCN314_SURFACE_CONTROL_DCC_EN        0x2u

#define BC250_PHX_DCN314_HUBPREQ0_FLIP_CONTROL         0x061Bu
#define BC250_PHX_DCN314_FLIP_CONTROL_FLIP_PENDING     0x100u

#define BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE       0x0625u
#define BC250_PHX_DCN314_HUBPREQ0_EARLIEST_INUSE_HI    0x0626u
#define BC250_PHX_DCN314_EARLIEST_INUSE_VMID_SHIFT     28u
#define BC250_PHX_DCN314_EARLIEST_INUSE_VMID_MASK      0xFu

/* MMHUB 3.0.1 dword offsets relative to MMHUB seg1 base (mmhub_3_0_1_offset.h). */
#define BC250_PHX_MMHUB301_FB_OFFSET                   0x08D7u
#define BC250_PHX_MMHUB301_FB_LOC_BASE                 0x08ECu
#define BC250_PHX_MMHUB301_FB_LOC_TOP                  0x08EDu

/* NBIO 7.7.0 dword offsets (nbio_7_7_0_offset.h). */
#define BC250_PHX_NBIO770_PCIE_INDEX2                  0x000Eu /* relative to NBIF seg0 */
#define BC250_PHX_NBIO770_PCIE_DATA2                   0x000Fu /* relative to NBIF seg0 */
#define BC250_PHX_NBIO770_RSMU_INDEX                   0x0000u /* relative to NBIF seg1 */
#define BC250_PHX_NBIO770_RSMU_DATA                    0x0001u /* relative to NBIF seg1 */
#define BC250_PHX_NBIO770_RCC_CONFIG_MEMSIZE           0x0DE3u /* NBIF seg2, absolute 0xDE3 */
#define BC250_PHX_NBIO770_RCC_CONFIG_MEMSIZE_SEG2_OFF  0x00C3u /* relative to NBIF seg2 */

/* Firmware manifest dimensions. */
#define BC250_PHX_FW_MANIFEST_COUNT                    12u
#define BC250_PHX_FW_SHA256_BYTES                      32u

typedef struct _BC250_PHX_DCN314_PIPE_REGS {
    uint32_t PipeIndex;
    uint32_t SurfaceConfig;
    uint32_t ViewportDim;
    uint32_t ViewportStart;
    uint32_t TilingConfig;
    uint32_t VmidSettings0;
    uint32_t DchubpCntl;
    uint32_t SurfacePitch;
    uint32_t PrimaryAddrLo;
    uint32_t PrimaryAddrHi;
    uint32_t MetaAddrLo;
    uint32_t MetaAddrHi;
    uint32_t SurfaceControl;
    uint32_t FlipControl;
    uint32_t EarliestInuseLo;
    uint32_t EarliestInuseHi;
} BC250_PHX_DCN314_PIPE_REGS;

typedef struct _BC250_PHX_DCN314_PLANE {
    uint32_t PipeIndex;
    uint32_t Active;
    uint32_t BlankEn;
    uint32_t InBlank;
    uint32_t NoOutstandingReq;
    uint32_t DccEnabled;
    uint32_t FlipPending;
    uint32_t Vmid;
    uint32_t Width;
    uint32_t Height;
    uint32_t PitchPixels;
    uint32_t BytesPerPixel;
    uint32_t UnknownTranslation;
    uint32_t Reserved;
    uint64_t PrimaryAddr;
    uint64_t EarliestInuseAddr;
    uint64_t SurfaceBytes;
    uint64_t MetaAddr;
    uint64_t MetaBytes;
} BC250_PHX_DCN314_PLANE;

typedef struct _BC250_PHX_FW_MANIFEST_ENTRY {
    const char *Name;
    uint32_t    Bytes;
    uint8_t     Sha256[BC250_PHX_FW_SHA256_BYTES];
} BC250_PHX_FW_MANIFEST_ENTRY;

BC250_PHX_DCN314_INLINE void
Bc250PhxDcn314ZeroBytes(void *Dst, size_t Bytes)
{
    unsigned char *p = (unsigned char *)Dst;
    size_t i;

    if (p == 0) {
        return;
    }
    for (i = 0u; i < Bytes; i++) {
        p[i] = 0u;
    }
}

/* Locate the unique die-0 PRESENT IP block for (HwId, Instance) in a checked table.
 * Returns 1 and writes *OutBlock on success; 0 on invalid table, missing, or duplicate. */
BC250_PHX_DCN314_INLINE int
Bc250PhxIpFindUniquePresentDie0(const BC250_IP_TABLE *Table,
                                uint16_t HwId,
                                uint8_t Instance,
                                const BC250_IP_BLOCK **OutBlock)
{
    unsigned i;
    const BC250_IP_BLOCK *found = 0;
    int sawNonPresent = 0;

    if (OutBlock != 0) {
        *OutBlock = 0;
    }
    if (Table == 0 || OutBlock == 0) {
        return 0;
    }
    if (Table->Fault != 0 || Table->Count == 0u || Table->Count > BC250_IP_BLOCKS ||
        Table->Bytes == 0u || Table->Bytes > BC250_IP_IMAGE_BYTES ||
        (Table->BaseBytes != 4u && Table->BaseBytes != 8u)) {
        return 0;
    }

    for (i = 0u; i < Table->Count; i++) {
        const BC250_IP_BLOCK *block = &Table->Blocks[i];
        if (block->Die != 0u || block->HwId != HwId || block->Instance != Instance) {
            continue;
        }
        if (block->Harvest == BC250_IP_PRESENT) {
            if (found != 0 || sawNonPresent) {
                return 0;
            }
            found = block;
        } else {
            if (found != 0 || sawNonPresent) {
                return 0;
            }
            sawNonPresent = 1;
        }
    }

    if (found == 0 || sawNonPresent) {
        return 0;
    }
    *OutBlock = found;
    return 1;
}

/* Find the unique PRESENT row on die 0 for (HwId, Instance), validate block->Bases >= MinBases,
 * and return its SegIdx base dword. Returns 1 on success, 0 on error/duplicate/missing. */
BC250_PHX_DCN314_INLINE int
Bc250PhxIpExtractBase(const BC250_IP_TABLE *Table,
                      uint16_t HwId,
                      uint8_t Instance,
                      uint32_t MinBases,
                      uint32_t SegIdx,
                      uint32_t *OutBaseDw)
{
    const BC250_IP_BLOCK *block = 0;
    unsigned baseDw = 0u;

    if (OutBaseDw != 0) {
        *OutBaseDw = 0u;
    }
    if (Table == 0 || OutBaseDw == 0 || MinBases == 0u || SegIdx >= MinBases) {
        return 0;
    }
    if (!Bc250PhxIpFindUniquePresentDie0(Table, HwId, Instance, &block)) {
        return 0;
    }
    if ((uint32_t)block->Bases < MinBases) {
        return 0;
    }
    if (!Bc250IpTableBase(Table, block, (unsigned)SegIdx, &baseDw)) {
        return 0;
    }
    *OutBaseDw = (uint32_t)baseDw;
    return 1;
}

/* Extract a non-zero base dword for die-0 (HwId, instance 0) after verifying
 * its major/minor/rev IP version and minimum segment count. */
BC250_PHX_DCN314_INLINE int
Bc250PhxIpExtractVersionedBaseNonZero(const BC250_IP_TABLE *Table,
                                     uint16_t HwId,
                                     uint32_t ExpectedVersion,
                                     uint32_t MinBases,
                                     uint32_t SegIdx,
                                     uint32_t *OutBaseDw)
{
    const BC250_IP_BLOCK *block = 0;
    uint32_t seg = 0u;

    if (OutBaseDw != 0) {
        *OutBaseDw = 0u;
    }
    if (Table == 0 || OutBaseDw == 0) {
        return 0;
    }
    if (!Bc250PhxIpFindUniquePresentDie0(Table, HwId, 0u, &block)) {
        return 0;
    }
    if ((block->Version & 0xFFFFFF00u) != ExpectedVersion) {
        return 0;
    }
    if (!Bc250PhxIpExtractBase(Table, HwId, 0u, MinBases, SegIdx, &seg) || seg == 0u) {
        return 0;
    }
    *OutBaseDw = seg;
    return 1;
}

/* Extract DMU seg2 base dword and enforce DCN 3.1.4 (major=3, minor=1, rev=4). */
BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314ExtractDmuSeg2(const BC250_IP_TABLE *Table, uint32_t *OutSeg2Dw)
{
    return Bc250PhxIpExtractVersionedBaseNonZero(Table, (uint16_t)NAGI_PHX_HWID_DMU,
                                                 BC250_IP_VERSION(3, 1, 4), 5u, 2u, OutSeg2Dw);
}

/* Extract MMHUB seg1 base dword and enforce MMHUB 3.0.1 (major=3, minor=0, rev=1). */
BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314ExtractMmhubSeg1(const BC250_IP_TABLE *Table, uint32_t *OutSeg1Dw)
{
    return Bc250PhxIpExtractVersionedBaseNonZero(Table, (uint16_t)NAGI_PHX_HWID_MMHUB,
                                                 BC250_IP_VERSION(3, 0, 1), 2u, 1u, OutSeg1Dw);
}

/* Extract NBIF (NBIO 7.7.0) seg0 and seg1 base dwords (MinBases=2; seg0 may be 0). */
BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314ExtractNbioSegs(const BC250_IP_TABLE *Table,
                              uint32_t *OutSeg0Dw,
                              uint32_t *OutSeg1Dw)
{
    uint32_t seg0 = 0u;
    uint32_t seg1 = 0u;

    if (OutSeg0Dw != 0) {
        *OutSeg0Dw = 0u;
    }
    if (OutSeg1Dw != 0) {
        *OutSeg1Dw = 0u;
    }
    if (Table == 0 || OutSeg0Dw == 0 || OutSeg1Dw == 0) {
        return 0;
    }
    if (!Bc250PhxIpExtractBase(Table, (uint16_t)NAGI_PHX_HWID_NBIF, 0u, 2u, 0u, &seg0)) {
        return 0;
    }
    if (!Bc250PhxIpExtractBase(Table, (uint16_t)NAGI_PHX_HWID_NBIF, 0u, 2u, 1u, &seg1)) {
        return 0;
    }
    *OutSeg0Dw = seg0;
    *OutSeg1Dw = seg1;
    return 1;
}

/* Extract NBIF (NBIO 7.7.0) seg2 base dword (MinBases=3; 0x0D20 on Phoenix). */
BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314ExtractNbioSeg2(const BC250_IP_TABLE *Table, uint32_t *OutSeg2Dw)
{
    return Bc250PhxIpExtractBase(Table, (uint16_t)NAGI_PHX_HWID_NBIF, 0u, 3u, 2u, OutSeg2Dw);
}

/* Compute BAR5 dword offset for a DCN 3.1.4 pipe register, bounds-checked against Bar5Dwords.
 * Returns 1 when valid and in-bounds, 0 on overflow or out-of-bounds. */
BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314PipeRegOffset(uint32_t DmuSeg2Dw,
                            uint32_t PipeIndex,
                            uint32_t Reg0Offset,
                            uint32_t Bar5Dwords,
                            uint32_t *OutDwordOffset)
{
    uint64_t off;

    if (OutDwordOffset != 0) {
        *OutDwordOffset = 0u;
    }
    if (OutDwordOffset == 0 || PipeIndex >= BC250_PHX_DCN314_PIPE_COUNT || Bar5Dwords == 0u) {
        return 0;
    }
    off = (uint64_t)DmuSeg2Dw +
          (uint64_t)Reg0Offset +
          ((uint64_t)PipeIndex * (uint64_t)BC250_PHX_DCN314_PIPE_STRIDE);
    if (off >= (uint64_t)Bar5Dwords) {
        return 0;
    }
    *OutDwordOffset = (uint32_t)off;
    return 1;
}

/* The initial scan only knows the byte extent of linear surfaces.
 * A quiet pipe needs no layout registers. */
BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314PipeQuiet(uint32_t Cntl)
{
    const uint32_t mask = BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN |
                          BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ |
                          BC250_PHX_DCN314_DCHUBP_CNTL_IN_BLANK;
    return (Cntl & mask) == mask;
}

/* Decode one DCN 3.1.4 pipe register snapshot into BC250_PHX_DCN314_PLANE.
 * Fail-closed: sets UnknownTranslation=1 on any active pipe with a nonzero primary or in-use VMID, whose flip is
 * pending, whose layout or viewport is invalid, or whose data or metadata
 * range does not lie cleanly inside [VramMcBase, VramMcBase + VramSize). Returns 1 on valid
 * arguments, 0 on NULL, bad pipe or invalid control readback. */
BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314DecodePipe(const BC250_PHX_DCN314_PIPE_REGS *Regs,
                         uint64_t VramMcBase,
                         uint64_t VramSize,
                         BC250_PHX_DCN314_PLANE *OutPlane)
{
    uint32_t blankEn;
    uint32_t noOutstanding;
    uint32_t inBlank;
    uint32_t active;
    uint32_t dccEnabled;
    uint32_t flipPending;
    uint32_t vmid;
    uint32_t width;
    uint32_t height;
    uint32_t rawPitch;
    uint32_t pitchPixels;
    uint32_t stridePixels;
    uint32_t xStart;
    uint32_t yStart;
    uint32_t pixelFormat;
    uint32_t bpp;
    uint32_t unknownTrans = 0u;
    uint64_t priAddr;
    uint64_t inuseAddr;
    uint64_t primaryAddr;
    uint64_t metaAddr = 0ULL;
    uint64_t surfaceBytes = 0ULL;
    uint64_t metaBytes = 0ULL;

    if (OutPlane != 0) {
        Bc250PhxDcn314ZeroBytes(OutPlane, sizeof(*OutPlane));
    }
    if (Regs == 0 || OutPlane == 0 || Regs->PipeIndex >= BC250_PHX_DCN314_PIPE_COUNT) {
        return 0;
    }

    blankEn = ((Regs->DchubpCntl & BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) != 0u) ? 1u : 0u;
    noOutstanding = ((Regs->DchubpCntl & BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ) != 0u) ? 1u : 0u;
    inBlank = ((Regs->DchubpCntl & BC250_PHX_DCN314_DCHUBP_CNTL_IN_BLANK) != 0u) ? 1u : 0u;
    if (Regs->DchubpCntl == 0xFFFFFFFFu) {
        return 0;
    }
    active = Bc250PhxDcn314PipeQuiet(Regs->DchubpCntl) ? 0u : 1u;

    dccEnabled = ((Regs->SurfaceControl & BC250_PHX_DCN314_SURFACE_CONTROL_DCC_EN) != 0u) ? 1u : 0u;
    flipPending = ((Regs->FlipControl & BC250_PHX_DCN314_FLIP_CONTROL_FLIP_PENDING) != 0u) ? 1u : 0u;
    vmid = (Regs->EarliestInuseHi >> BC250_PHX_DCN314_EARLIEST_INUSE_VMID_SHIFT) &
           BC250_PHX_DCN314_EARLIEST_INUSE_VMID_MASK;

    priAddr = (((uint64_t)(Regs->PrimaryAddrHi & 0xFFFFu)) << 32) |
              (((uint64_t)Regs->PrimaryAddrLo) & ~0xFFULL);
    inuseAddr = (((uint64_t)(Regs->EarliestInuseHi & 0xFFFFu)) << 32) |
                (((uint64_t)Regs->EarliestInuseLo) & ~0xFFULL);
    primaryAddr = (priAddr != 0ULL) ? priAddr : inuseAddr;

    if (dccEnabled != 0u) {
        metaAddr = (((uint64_t)(Regs->MetaAddrHi & 0xFFFFu)) << 32) |
                   (((uint64_t)Regs->MetaAddrLo) & ~0xFFULL);
    }

    width = Regs->ViewportDim & BC250_PHX_DCN314_VIEWPORT_WIDTH_MASK;
    height = (Regs->ViewportDim >> BC250_PHX_DCN314_VIEWPORT_HEIGHT_SHIFT) &
             BC250_PHX_DCN314_VIEWPORT_HEIGHT_MASK;
    rawPitch = Regs->SurfacePitch & BC250_PHX_DCN314_SURFACE_PITCH_MASK;
    /* Keep a diagnostic extent for zero PITCH. Check the encoded pitch below. */
    pitchPixels = (rawPitch != 0u) ? (rawPitch + 1u) : width;

    pixelFormat = Regs->SurfaceConfig & BC250_PHX_DCN314_SURFACE_CONFIG_PIXEL_FMT_MASK;
    bpp = (pixelFormat >= 24u && pixelFormat <= 29u) ? 8u : 4u;

    xStart = (Regs->ViewportStart & BC250_PHX_DCN314_VIEWPORT_X_START_MASK) >>
             BC250_PHX_DCN314_VIEWPORT_X_START_SHIFT;
    yStart = (Regs->ViewportStart & BC250_PHX_DCN314_VIEWPORT_Y_START_MASK) >>
             BC250_PHX_DCN314_VIEWPORT_Y_START_SHIFT;
    stridePixels = (pitchPixels > width) ? pitchPixels : width;
    if (active && ((Regs->TilingConfig & BC250_PHX_DCN314_TILING_CONFIG_SW_MODE_MASK) != 0u ||
                   (Regs->VmidSettings0 & BC250_PHX_DCN314_VMID_SETTINGS_0_VMID_MASK) != 0u ||
                   Regs->ViewportStart == 0xFFFFFFFFu || rawPitch + 1u < width ||
                   xStart > stridePixels - width)) {
        unknownTrans = 1u;
    }
    if (width > 0u && height > 0u) {
        uint64_t rawBytes = (uint64_t)stridePixels * ((uint64_t)yStart + height) * bpp;
        surfaceBytes = (rawBytes + 4095ULL) & ~4095ULL;
        if (dccEnabled != 0u) {
            uint64_t rawMeta = surfaceBytes / 256ULL;
            if (rawMeta < 65536ULL) {
                rawMeta = 65536ULL;
            }
            metaBytes = (rawMeta + 4095ULL) & ~4095ULL;
        }
    }

    if (active != 0u) {
        uint64_t vramEnd;
        if (VramSize == 0ULL || VramMcBase > ((~(uint64_t)0ULL) - VramSize)) {
            unknownTrans = 1u;
        } else {
            vramEnd = VramMcBase + VramSize;
            if (vmid != 0u || width == 0u || height == 0u || surfaceBytes == 0ULL) {
                unknownTrans = 1u;
            } else if (flipPending != 0u) {
                unknownTrans = 1u;
            } else if (primaryAddr == 0ULL && inuseAddr == 0ULL) {
                unknownTrans = 1u;
            } else if (primaryAddr < VramMcBase || primaryAddr >= vramEnd ||
                       surfaceBytes > (vramEnd - primaryAddr)) {
                unknownTrans = 1u;
            } else if (inuseAddr != 0ULL &&
                       (inuseAddr < VramMcBase || inuseAddr >= vramEnd ||
                        surfaceBytes > (vramEnd - inuseAddr))) {
                unknownTrans = 1u;
            } else if (dccEnabled != 0u &&
                       (metaBytes == 0ULL || metaAddr < VramMcBase || metaAddr >= vramEnd ||
                        metaBytes > (vramEnd - metaAddr))) {
                unknownTrans = 1u;
            }
        }
    }

    OutPlane->PipeIndex = Regs->PipeIndex;
    OutPlane->Active = active;
    OutPlane->BlankEn = blankEn;
    OutPlane->InBlank = inBlank;
    OutPlane->NoOutstandingReq = noOutstanding;
    OutPlane->DccEnabled = dccEnabled;
    OutPlane->FlipPending = flipPending;
    OutPlane->Vmid = vmid;
    OutPlane->Width = width;
    OutPlane->Height = height;
    OutPlane->PitchPixels = pitchPixels;
    OutPlane->BytesPerPixel = bpp;
    OutPlane->UnknownTranslation = unknownTrans;
    OutPlane->Reserved = 0u;
    OutPlane->PrimaryAddr = primaryAddr;
    OutPlane->EarliestInuseAddr = inuseAddr;
    OutPlane->SurfaceBytes = surfaceBytes;
    OutPlane->MetaAddr = metaAddr;
    OutPlane->MetaBytes = metaBytes;
    return 1;
}

BC250_PHX_DCN314_INLINE int
Bc250PhxFwNameEquals(const char *A, const char *B)
{
    size_t i = 0u;
    if (A == 0 || B == 0) {
        return 0;
    }
    while (A[i] != '\0' && B[i] != '\0') {
        if (A[i] != B[i]) {
            return 0;
        }
        i++;
    }
    return (A[i] == '\0' && B[i] == '\0') ? 1 : 0;
}

/* Lookup one of the 12 pinned Phoenix firmware blobs by flat filename (PROVENANCE.txt).
 * Returns 1 and writes *OutBytes / *OutSha256 (32-byte digest) on match; 0 otherwise. */
BC250_PHX_DCN314_INLINE int
Bc250PhxFwManifestLookup(const char *Name, uint32_t *OutBytes, const uint8_t **OutSha256)
{
    static const BC250_PHX_FW_MANIFEST_ENTRY kManifest[BC250_PHX_FW_MANIFEST_COUNT] = {
        {
            "psp_13_0_4_toc.bin", 2560u,
            {
                0x11u, 0xe3u, 0x52u, 0x9du, 0x74u, 0x8eu, 0x2bu, 0x6bu,
                0x20u, 0x46u, 0x81u, 0x18u, 0x33u, 0x60u, 0xa6u, 0xeau,
                0xd8u, 0x06u, 0x65u, 0xb8u, 0xdeu, 0xdau, 0x99u, 0x6du,
                0xfcu, 0xf3u, 0x59u, 0x73u, 0xf7u, 0x89u, 0xfcu, 0x3du
            }
        },
        {
            "psp_13_0_4_ta.bin", 254976u,
            {
                0xd5u, 0x48u, 0x46u, 0xf0u, 0x99u, 0xaau, 0xa5u, 0xf4u,
                0xf9u, 0x3cu, 0x02u, 0x4cu, 0xc6u, 0x4cu, 0xe4u, 0x76u,
                0xffu, 0x56u, 0x9au, 0x2eu, 0xacu, 0xc0u, 0x33u, 0xbeu,
                0xe0u, 0x22u, 0xf2u, 0x53u, 0x91u, 0xf9u, 0xb1u, 0x9cu
            }
        },
        {
            "gc_11_0_1_imu.bin", 132352u,
            {
                0xacu, 0x71u, 0xf4u, 0xeeu, 0xc7u, 0x13u, 0xfcu, 0x35u,
                0xb4u, 0xa1u, 0xfeu, 0x27u, 0x53u, 0x1eu, 0x3eu, 0xb0u,
                0x4eu, 0xddu, 0x81u, 0xeeu, 0xacu, 0x2cu, 0xefu, 0x64u,
                0xdfu, 0x01u, 0xacu, 0x50u, 0xd8u, 0x51u, 0x08u, 0x05u
            }
        },
        {
            "gc_11_0_1_rlc.bin", 157040u,
            {
                0x5fu, 0x07u, 0xdcu, 0x1fu, 0x0au, 0x75u, 0xecu, 0xd9u,
                0xcbu, 0x56u, 0xd8u, 0x05u, 0xeau, 0x86u, 0x91u, 0x84u,
                0xa5u, 0x0eu, 0xd9u, 0xe4u, 0x3du, 0x81u, 0x1eu, 0xbfu,
                0x83u, 0x3bu, 0x89u, 0x06u, 0x53u, 0x46u, 0x50u, 0xefu
            }
        },
        {
            "gc_11_0_1_pfp.bin", 263424u,
            {
                0xfbu, 0x1eu, 0xe5u, 0x27u, 0xc0u, 0x5cu, 0x55u, 0x67u,
                0x9cu, 0x80u, 0xa8u, 0xbcu, 0xf6u, 0x0fu, 0xbbu, 0x53u,
                0x37u, 0x24u, 0x89u, 0x1bu, 0xaeu, 0xb0u, 0xeau, 0xbcu,
                0x29u, 0x17u, 0xfcu, 0x44u, 0xe6u, 0x3au, 0x45u, 0xdcu
            }
        },
        {
            "gc_11_0_1_me.bin", 263424u,
            {
                0x47u, 0x6du, 0xb2u, 0xecu, 0x7eu, 0x33u, 0xd1u, 0xe1u,
                0x26u, 0xb1u, 0x73u, 0x66u, 0x49u, 0x20u, 0x84u, 0x43u,
                0xe3u, 0xccu, 0xc6u, 0x8au, 0xa6u, 0x0eu, 0x49u, 0x78u,
                0x57u, 0x4cu, 0xdbu, 0xceu, 0xd2u, 0xb2u, 0x65u, 0x43u
            }
        },
        {
            "gc_11_0_1_mec.bin", 268160u,
            {
                0x50u, 0x5au, 0xe6u, 0x4eu, 0xccu, 0xb2u, 0xe4u, 0xb4u,
                0x75u, 0x1fu, 0xe1u, 0x8eu, 0xc1u, 0xb5u, 0x84u, 0xe1u,
                0xf6u, 0xb4u, 0xc8u, 0x1du, 0x0fu, 0x5eu, 0xc0u, 0x89u,
                0xafu, 0xbcu, 0xf3u, 0x78u, 0xcau, 0xd5u, 0x97u, 0x11u
            }
        },
        {
            "gc_11_0_1_mes_2.bin", 263696u,
            {
                0x06u, 0x1fu, 0x88u, 0x20u, 0xd6u, 0xa0u, 0x6eu, 0x80u,
                0xfeu, 0x0du, 0xefu, 0x43u, 0xcau, 0xfbu, 0x5du, 0x0au,
                0x20u, 0x18u, 0x10u, 0x46u, 0x3eu, 0xc8u, 0x6fu, 0x38u,
                0xb9u, 0x9bu, 0x6fu, 0x63u, 0xadu, 0x7bu, 0x5cu, 0xbbu
            }
        },
        {
            "gc_11_0_1_mes1.bin", 235600u,
            {
                0x3au, 0x8bu, 0x60u, 0xeau, 0x88u, 0xb7u, 0xadu, 0xbbu,
                0xc7u, 0x1du, 0xa0u, 0xddu, 0xeeu, 0x03u, 0x70u, 0xd5u,
                0xd6u, 0x5cu, 0x1du, 0x66u, 0x18u, 0x6fu, 0xd4u, 0xf4u,
                0xbau, 0x9du, 0x16u, 0xa8u, 0x54u, 0xb2u, 0x4du, 0xb8u
            }
        },
        {
            "sdma_6_0_1.bin", 34560u,
            {
                0x70u, 0x8cu, 0x2cu, 0x2cu, 0x45u, 0x26u, 0x2cu, 0x98u,
                0xebu, 0xe8u, 0xe3u, 0x4eu, 0x32u, 0xc3u, 0xf1u, 0xceu,
                0x8eu, 0xb5u, 0xb0u, 0x07u, 0xbau, 0xb5u, 0x60u, 0xc9u,
                0xeau, 0x9bu, 0x57u, 0x6au, 0x8eu, 0x4du, 0x67u, 0x68u
            }
        },
        {
            "dcn_3_1_4_dmcub.bin", 350496u,
            {
                0x41u, 0xb8u, 0x89u, 0x1cu, 0xf5u, 0x9eu, 0xe8u, 0xf8u,
                0xd2u, 0xfbu, 0xb8u, 0x1du, 0x40u, 0x63u, 0x08u, 0xb3u,
                0x43u, 0x2cu, 0x19u, 0xd6u, 0xe0u, 0x5cu, 0x82u, 0x7eu,
                0x34u, 0x39u, 0xd6u, 0x15u, 0xa7u, 0x9du, 0xbfu, 0x32u
            }
        },
        {
            "vcn_4_0_2.bin", 395664u,
            {
                0x03u, 0x12u, 0x64u, 0x2fu, 0x73u, 0x71u, 0x72u, 0x56u,
                0x29u, 0x95u, 0x24u, 0xf9u, 0xacu, 0xe7u, 0x53u, 0x20u,
                0xceu, 0xb0u, 0x98u, 0xb4u, 0x36u, 0x09u, 0xc0u, 0x7cu,
                0xe9u, 0x0bu, 0xa2u, 0x4bu, 0x47u, 0xe7u, 0xc6u, 0xa5u
            }
        }
    };
    uint32_t i;

    if (OutBytes != 0) {
        *OutBytes = 0u;
    }
    if (OutSha256 != 0) {
        *OutSha256 = 0;
    }
    if (Name == 0 || Name[0] == '\0') {
        return 0;
    }

    for (i = 0u; i < BC250_PHX_FW_MANIFEST_COUNT; i++) {
        if (Bc250PhxFwNameEquals(Name, kManifest[i].Name)) {
            if (OutBytes != 0) {
                *OutBytes = kManifest[i].Bytes;
            }
            if (OutSha256 != 0) {
                *OutSha256 = kManifest[i].Sha256;
            }
            return 1;
        }
    }
    return 0;
}

#if defined(__cplusplus)
}
#endif

#endif /* BC250_PHOENIX_DCN314_SCANOUT_H */
