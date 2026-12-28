/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/kmd/phoenix_caps_bridge.h - pure-C, WDK-free bridge from Phoenix M5
 * runtime hardware config (NagiPhxGfxConfig + NagiPhxInventory) and KMD host
 * facts into struct bc250_phoenix_caps_input (for Device->PhoenixCaps and
 * Bc250UmdCapsFillPhoenix).
 *
 * Design invariants:
 *   - Pure C, zero WDK headers, zero CRT calls, zero 1472-byte stack structs.
 *   - Single-source validation: delegates all shared contract checks directly
 *     to bc250_umd_caps_validate_phoenix() so translation and blob emission
 *     cannot drift.
 *   - Fail closed on every unmeasured or contradictory field and zero *Out on
 *     any error: never fabricates gb_addr_config, external_rev, CU/RB/TCC
 *     masks, CPU-visible VRAM extent, or CONFORMANT_TRUNC_COORD.
 *   - Never trusts NagiPhxGfxConfig.ids_flags for CONFORMANT_TRUNC_COORD; the
 *     bit is emitted only when Host->ConformantTruncCoordProven == 1.
 *   - Keeps submittable_node_mask (0x1 GFX-only vs 0x5 GFX+COMPUTE, never bit
 *     1 SDMA), sdma_ip_ver_32, and max_submitted_ibs[] strictly coherent with
 *     Bc250UmdCapsFillPhoenix().
 */
#ifndef BC250_PHOENIX_CAPS_BRIDGE_H
#define BC250_PHOENIX_CAPS_BRIDGE_H

/* In C translation units that also include driver/shim/include/amdgpu.h (via bc250_gfx.h),
 * amdgpu.h defines `#define bool bc250_shim_bool` (unsigned char) without setting
 * __bool_true_false_are_defined, whereas nagi_phoenix_api.h emits `typedef _Bool bool;`
 * (MSVC /kernel) or includes <stdbool.h> (clang-cl / user mode). Isolate the macro around
 * nagi_phoenix_api.h so both include orders compile cleanly across MSVC and clang-cl with
 * zero C2371/C4005/-Wmacro-redefined warnings and identical 1-byte bool ABI. */
#if !defined(__cplusplus)
#if defined(bool) && !defined(__bool_true_false_are_defined)
#define BC250_PHX_BRIDGE_RESTORE_BOOL_MACRO 1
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
#if defined(BC250_PHX_BRIDGE_RESTORE_BOOL_MACRO)
#pragma pop_macro("false")
#pragma pop_macro("true")
#pragma pop_macro("bool")
#undef BC250_PHX_BRIDGE_RESTORE_BOOL_MACRO
#elif !defined(bool)
#define bool bool
#endif
#endif

#include "umd_caps_dispatch.h"

#if defined(__cplusplus)
extern "C" {
#endif

#if defined(_MSC_VER)
#define BC250_PHX_CAPS_BRIDGE_INLINE static __inline
#else
#define BC250_PHX_CAPS_BRIDGE_INLINE static inline
#endif

/* Bridge-specific fail-closed error codes (distinct from BC250_PHX_CAPS_ERR_* -1..-16). */
#define BC250_PHX_BRIDGE_CAPS_OK             BC250_PHX_CAPS_OK
#define BC250_PHX_CAPS_ERR_VENDOR            -101
#define BC250_PHX_CAPS_ERR_FAMILY            -102
#define BC250_PHX_CAPS_ERR_IP_TABLE          -103
#define BC250_PHX_CAPS_ERR_SDMA_TABLE        -104
#define BC250_PHX_CAPS_ERR_NODE_COUNT        -105
#define BC250_PHX_CAPS_ERR_HOST_FLAGS        -106

/* KMD-owned runtime facts that live outside NagiPhxGfxConfig (Windows PCI BDF,
 * WDDM memory apertures and node count, measured harvest masks, clocks, and
 * explicit hardware proof flags). */
typedef struct _BC250_PHX_CAPS_HOST_INFO {
    /* Windows PCI location (from DXGK_DEVICE_INFO / bus properties). */
    uint32_t PciDomain;
    uint32_t PciBus;
    uint32_t PciDev;
    uint32_t PciFunc;

    /* Measured shader/backend harvest masks (never fabricated by the bridge). */
    uint32_t CuBitmap[4][4];
    uint32_t EnabledRbPipesMask;
    uint32_t TccDisabledMask;

    /* Optional cache overrides (0 uses GFX11 defaults: TCP 32 KiB, GL1C 256 KiB). */
    uint32_t TcpCacheSizeKb;
    uint32_t Gl1cCacheSizeKb;
    uint32_t MallSizeBytes;

    /* Memory apertures: CpuVisibleVramBytes must be explicit (> 0, <= vram_size):
     * full UMA carve-out if FB_OFFSET aperture maps all VRAM, or BAR0 (256 MiB)
     * when platform/IOMMU restricts CPU access to BAR0. */
    uint64_t CpuVisibleVramBytes;
    uint64_t GttBytes;

    /* Clocks in kHz. GpuCounterFreqKhz == 0 selects the Phoenix APU spread-spectrum
     * default (99810 kHz, matching GpuClockPhoenixRefclkHz(0) and Bc250DeviceGpuCounterHz). */
    uint32_t GpuCounterFreqKhz;
    uint32_t MinEngineClockKhz;
    uint32_t MaxEngineClockKhz;
    uint32_t MinMemoryClockKhz;
    uint32_t MaxMemoryClockKhz;

    /* Optional firmware metadata not stored inside NagiPhxGfxConfig. */
    uint32_t MeFeature;
    uint32_t PfpFeature;
    uint32_t MecFeature;
    uint32_t SmcVersion;

    /* WDDM scheduler node count (>= 1; <= 2 opens GFX only, >= 3 opens GFX + COMPUTE). */
    uint32_t NodeCount;

    /* Explicit boolean switches (must be 0 or 1; values > 1 fail closed). */
    uint32_t ConformantTruncCoordProven; /* 1 only when TA_CNTL2.TRUNCATE_COORD_MODE == 1 was verified */
    uint32_t UseGoldenGbAddrFlag;        /* 1 only when gb_addr_config is amdgpu's golden constant, not a raw register read */
    uint32_t ExposeSdmaIp;               /* 1 to emit AMDGPU_HW_IP_DMA from PRESENT SDMA0 IP row */
    uint32_t ExplicitMaxSubmittedIbs;    /* 1 to copy positive per-IP limits; 0 leaves Mesa defaults */
    uint32_t ExposeVcnIp;                /* 1 to emit AMDGPU_HW_IP_VCN_ENC + BC25 v4 when VCN live & NodeCount >= 4 */
} BC250_PHX_CAPS_HOST_INFO;

BC250_PHX_CAPS_BRIDGE_INLINE void
Bc250PhxCapsZeroBytes(void *Dst, unsigned long Bytes)
{
    unsigned char *p = (unsigned char *)Dst;
    unsigned long i;
    if (p == 0) {
        return;
    }
    for (i = 0u; i < Bytes; i++) {
        p[i] = 0u;
    }
}

/* Derive AMD chip_rev from external_rev across the four FAMILY_PHX ranges
 * (amdgpu_asic_addr.h: Phoenix1 0x01..0x7F, Phoenix2 0x80..0xBF,
 * Hawk Point1 0xC0..0xEF, Hawk Point2 0xF0..0xFE). Fails closed on 0 or >= 0xFF. */
BC250_PHX_CAPS_BRIDGE_INLINE int
Bc250PhxCapsChipRevFromExternal(uint32_t ExternalRev, uint32_t *OutChipRev)
{
    if (OutChipRev == 0) {
        return BC250_PHX_CAPS_ERR_NULL;
    }
    *OutChipRev = 0u;
    if (ExternalRev < BC250_PHX_EXT_REV_MIN || ExternalRev > BC250_PHX_EXT_REV_MAX) {
        return BC250_PHX_CAPS_ERR_EXT_REV;
    }
    if (ExternalRev <= 0x7Fu) {
        *OutChipRev = ExternalRev - 0x01u;
    } else if (ExternalRev <= 0xBFu) {
        *OutChipRev = ExternalRev - 0x80u;
    } else if (ExternalRev <= 0xEFu) {
        *OutChipRev = ExternalRev - 0xC0u;
    } else {
        *OutChipRev = ExternalRev - 0xF0u;
    }
    return BC250_PHX_BRIDGE_CAPS_OK;
}

/* Resolve the full 32-bit IP discovery version word for (die=0, hw_id=HwId, instance=0)
 * from NagiPhxInventory. Fails closed if the table count is invalid, the block is absent
 * or harvested, its version is zero, or duplicate rows disagree on presence or version. */
BC250_PHX_CAPS_BRIDGE_INLINE int
Bc250PhxCapsResolveIpVersion(const NagiPhxInventory *Inv, uint16_t HwId, uint32_t *OutVer32)
{
    uint32_t i;
    uint32_t foundVer = 0u;
    int sawPresent = 0;
    int sawNonPresent = 0;

    if (OutVer32 != 0) {
        *OutVer32 = 0u;
    }
    if (Inv == 0 || OutVer32 == 0) {
        return BC250_PHX_CAPS_ERR_NULL;
    }
    if (Inv->ip_row_count == 0u || Inv->ip_row_count > NAGI_PHX_MAX_IP_ROWS) {
        return BC250_PHX_CAPS_ERR_IP_TABLE;
    }

    for (i = 0u; i < Inv->ip_row_count; i++) {
        const NagiPhxIpRow *row = &Inv->ip_rows[i];
        if (row->die != 0u || row->instance != 0u || row->hw_id != HwId) {
            continue;
        }
        if (row->harvest == (uint8_t)NAGI_PHX_HARVEST_PRESENT) {
            if (row->version == 0u) {
                return BC250_PHX_CAPS_ERR_IP_TABLE;
            }
            if (sawNonPresent || (sawPresent && foundVer != row->version)) {
                return BC250_PHX_CAPS_ERR_IP_TABLE;
            }
            sawPresent = 1;
            foundVer = row->version;
        } else {
            if (sawPresent) {
                return BC250_PHX_CAPS_ERR_IP_TABLE;
            }
            sawNonPresent = 1;
        }
    }

    if (!sawPresent || sawNonPresent || foundVer == 0u) {
        return BC250_PHX_CAPS_ERR_IP_TABLE;
    }
    *OutVer32 = foundVer;
    return BC250_PHX_BRIDGE_CAPS_OK;
}

/* Compute submittable_node_mask from WDDM node count:
 *   NodeCount == 0 -> error
 *   NodeCount 1..2 -> 0x1 (GFX node 0 only; bit 1 SDMA stays strictly clear)
 *   NodeCount == 3 -> 0x5 (GFX node 0 + COMPUTE node 2; bit 1 SDMA stays clear)
 *   NodeCount >= 4 -> 0xD (GFX node 0 + COMPUTE node 2 + VCN node 3; bit 1 SDMA stays clear) */
BC250_PHX_CAPS_BRIDGE_INLINE int
Bc250PhxCapsResolveNodeMask(uint32_t NodeCount, uint32_t *OutMask)
{
    if (OutMask == 0) {
        return BC250_PHX_CAPS_ERR_NULL;
    }
    *OutMask = 0u;
    if (NodeCount == 0u) {
        return BC250_PHX_CAPS_ERR_NODE_COUNT;
    }
    if (NodeCount >= 4u) {
        *OutMask = 0xDu;
    } else if (NodeCount == 3u) {
        *OutMask = 0x5u;
    } else {
        *OutMask = 0x1u;
    }
    return BC250_PHX_BRIDGE_CAPS_OK;
}

/* Translate live Phoenix runtime config + inventory + KMD host info into a validated
 * struct bc250_phoenix_caps_input ready for Device->PhoenixCaps and Bc250UmdCapsFillPhoenix().
 *
 * Guarantees:
 *   - Always zeroes *Out on entry and on any failure path.
 *   - Delegates shared field validation to bc250_umd_caps_validate_phoenix() so every
 *     translated struct passes Bc250UmdCapsFillPhoenix(..., Host->NodeCount, ...). */
BC250_PHX_CAPS_BRIDGE_INLINE int
Bc250PhxCapsTranslate(const NagiPhxGfxConfig *GfxCfg,
                      const NagiPhxInventory *Inv,
                      const BC250_PHX_CAPS_HOST_INFO *Host,
                      struct bc250_phoenix_caps_input *Out)
{
    uint32_t extRev;
    uint32_t chipRev = 0u;
    uint32_t gcVer32 = 0u;
    uint32_t sdmaVer32 = 0u;
    uint32_t nodeMask = 0u;
    uint32_t gcMaj, gcMin, gcRev;
    uint32_t se, sa;
    uint32_t totalRbs;
    uint32_t flags;
    uint32_t vcnActive;
    int rc;

    Bc250PhxCapsZeroBytes(Out, (unsigned long)sizeof(*Out));
    if (GfxCfg == 0 || Inv == 0 || Host == 0 || Out == 0) {
        return BC250_PHX_CAPS_ERR_NULL;
    }

    if (Host->ConformantTruncCoordProven > 1u ||
        Host->UseGoldenGbAddrFlag > 1u ||
        Host->ExposeSdmaIp > 1u ||
        Host->ExplicitMaxSubmittedIbs > 1u ||
        Host->ExposeVcnIp > 1u) {
        return BC250_PHX_CAPS_ERR_HOST_FLAGS;
    }

    if (Inv->vendor_id != NAGI_PHX_PCI_VENDOR_AMD || !Inv->is_apu) {
        return BC250_PHX_CAPS_ERR_VENDOR;
    }
    if (GfxCfg->family != BC250_PHX_FAMILY_ID) {
        return BC250_PHX_CAPS_ERR_FAMILY;
    }

    extRev = GfxCfg->external_rev;
    rc = Bc250PhxCapsChipRevFromExternal(extRev, &chipRev);
    if (rc != BC250_PHX_BRIDGE_CAPS_OK) {
        return rc;
    }

    /* Require a live PRESENT GC row in NagiPhxInventory that agrees with GfxCfg and
     * maps to an admitted Phoenix/Hawk Point GC family (GC 11.0.1 or GC 11.0.4). */
    rc = Bc250PhxCapsResolveIpVersion(Inv, NAGI_PHX_HWID_GC, &gcVer32);
    if (rc != BC250_PHX_BRIDGE_CAPS_OK) {
        return BC250_PHX_CAPS_ERR_IP_TABLE;
    }
    if (bc250_phx_ip_ver32_to_uapi(gcVer32) != GfxCfg->ip_discovery_version) {
        return BC250_PHX_CAPS_ERR_IP_TABLE;
    }
    gcMaj = (gcVer32 >> 24u) & 0xFFu;
    gcMin = (gcVer32 >> 16u) & 0xFFu;
    gcRev = (gcVer32 >> 8u) & 0xFFu;
    if (Bc250UmdCapsFamilyOf(BC250_IP_VERSION(gcMaj, gcMin, gcRev)) != BC250_UMD_CAPS_FAMILY_PHOENIX) {
        return BC250_PHX_CAPS_ERR_GFX_IP;
    }

    if (Host->ExposeSdmaIp != 0u) {
        rc = Bc250PhxCapsResolveIpVersion(Inv, NAGI_PHX_HWID_SDMA0, &sdmaVer32);
        if (rc != BC250_PHX_BRIDGE_CAPS_OK) {
            return BC250_PHX_CAPS_ERR_SDMA_TABLE;
        }
    }

    rc = Bc250PhxCapsResolveNodeMask(Host->NodeCount, &nodeMask);
    if (rc != BC250_PHX_BRIDGE_CAPS_OK) {
        return rc;
    }
    vcnActive = (Host->ExposeVcnIp != 0u && GfxCfg->vcn_fw_version != 0u && Host->NodeCount >= 4u) ? 1u : 0u;
    if (vcnActive == 0u) {
        nodeMask &= ~(1u << 3u);
    }

    /* Check VRAM presence before explicit CPU-visible extent so callers never pass
     * CpuVisibleVramBytes == 0 expecting silent full-VRAM visibility. */
    if (Inv->vram_size == 0u) {
        return BC250_PHX_CAPS_ERR_MEM_CLOCK;
    }
    if (Host->CpuVisibleVramBytes == 0u || Host->CpuVisibleVramBytes > Inv->vram_size) {
        return BC250_PHX_CAPS_ERR_VIS_VRAM;
    }

    /* Require positive GFX limit when caller opts into explicit max_submitted_ibs[],
     * preventing an all-zero array from silently reverting to Mesa defaults. */
    if (Host->ExplicitMaxSubmittedIbs != 0u && GfxCfg->max_submitted_ibs_gfx == 0u) {
        return BC250_PHX_CAPS_ERR_MAX_IBS;
    }

    /* GfxCfg->num_rb stores max_backends_per_se (nagi_phx_adapter.c); convert to total RBs
     * across active SEs without overflow (equal to GfxCfg->num_rb on 1-SE Phoenix). */
    totalRbs = (GfxCfg->num_se > 0u && GfxCfg->num_rb <= 32u / GfxCfg->num_se)
                   ? (GfxCfg->num_rb * GfxCfg->num_se)
                   : 0u;

    flags = BC250_UMD_F_APU | BC250_UMD_F_MULTI_IB_SUBMIT;
    if (Host->CpuVisibleVramBytes == Inv->vram_size) {
        flags |= BC250_UMD_F_ALL_VRAM_VISIBLE;
    }
    if (Host->UseGoldenGbAddrFlag != 0u) {
        flags |= BC250_UMD_F_GOLDEN_GB_ADDR;
    }

    Out->pci_device_id = Inv->device_id;
    Out->pci_rev = Inv->revision_id;
    Out->chip_rev = chipRev;
    Out->external_rev = extRev;

    Out->gfx_ip_ver_32 = gcVer32;
    Out->sdma_ip_ver_32 = sdmaVer32;

    Out->num_se = GfxCfg->num_se;
    Out->num_sa_per_se = GfxCfg->num_sa_per_se;
    Out->num_cu_per_sa = GfxCfg->num_cu_per_sh;
    for (se = 0u; se < 4u; se++) {
        for (sa = 0u; sa < 4u; sa++) {
            Out->cu_bitmap[se][sa] = Host->CuBitmap[se][sa];
        }
    }
    Out->enabled_rb_pipes_mask = Host->EnabledRbPipesMask;
    Out->num_rb_pipes = totalRbs;
    Out->num_tcc_blocks = GfxCfg->num_tcc;
    Out->tcc_disabled_mask = Host->TccDisabledMask;

    Out->gb_addr_config = GfxCfg->gb_addr_config;
    Out->tcp_cache_size_kb = Host->TcpCacheSizeKb;
    Out->gl1c_cache_size_kb = Host->Gl1cCacheSizeKb;
    Out->gl2c_cache_size_kb = GfxCfg->gl2c_kib;
    Out->mall_size_bytes = Host->MallSizeBytes;

    Out->vram_bytes = Inv->vram_size;
    Out->cpu_visible_vram_bytes = Host->CpuVisibleVramBytes;
    Out->gtt_bytes = Host->GttBytes;
    Out->vram_type = GfxCfg->vram_type;
    Out->vram_bit_width = GfxCfg->vram_bit_width;
    Out->gpu_counter_freq_khz = (Host->GpuCounterFreqKhz != 0u)
                                    ? Host->GpuCounterFreqKhz
                                    : (uint32_t)(BC250_CLOCK_TSC_PHOENIX_SPREAD_HZ / 1000ull);
    Out->min_engine_clock_khz = Host->MinEngineClockKhz;
    Out->max_engine_clock_khz = Host->MaxEngineClockKhz;
    Out->min_memory_clock_khz = Host->MinMemoryClockKhz;
    Out->max_memory_clock_khz = Host->MaxMemoryClockKhz;

    /* Never copy GfxCfg->ids_flags blindly: CONFORMANT_TRUNC_COORD requires live register proof. */
    Out->conformant_trunc_coord = Host->ConformantTruncCoordProven;

    Out->fw.me_version = GfxCfg->me_fw_version;
    Out->fw.me_feature = Host->MeFeature;
    Out->fw.pfp_version = GfxCfg->pfp_fw_version;
    Out->fw.pfp_feature = Host->PfpFeature;
    Out->fw.mec_version = GfxCfg->mec_fw_version;
    Out->fw.mec_feature = Host->MecFeature;
    Out->fw.rlc_version = GfxCfg->rlc_fw_version;
    Out->fw.sdma_version = GfxCfg->sdma_fw_version;
    Out->fw.smc_version = Host->SmcVersion;
    Out->fw.reserved = 0u;

    Out->submittable_node_mask = nodeMask;
    Out->flags = flags;
    Out->vcn_fw_version = vcnActive ? GfxCfg->vcn_fw_version : 0u;
    Out->expose_vcn_ip = vcnActive;
    if (Host->ExplicitMaxSubmittedIbs != 0u) {
        Out->max_submitted_ibs[AMDGPU_HW_IP_GFX] = GfxCfg->max_submitted_ibs_gfx;
        if ((nodeMask & (1u << 2u)) != 0u) {
            Out->max_submitted_ibs[AMDGPU_HW_IP_COMPUTE] = GfxCfg->max_submitted_ibs_compute;
        }
        if (sdmaVer32 != 0u) {
            Out->max_submitted_ibs[AMDGPU_HW_IP_DMA] = GfxCfg->max_ibs_per_submit;
        }
        if (vcnActive != 0u) {
            Out->max_submitted_ibs[AMDGPU_HW_IP_VCN_ENC] = 16u;
        }
    }

    Out->pci_domain = Host->PciDomain;
    Out->pci_bus = Host->PciBus;
    Out->pci_dev = Host->PciDev;
    Out->pci_func = Host->PciFunc;

    /* Single-source contract check shared with bc250_umd_caps_build_phoenix(). */
    rc = bc250_umd_caps_validate_phoenix(Out, 0);
    if (rc != BC250_PHX_CAPS_OK) {
        Bc250PhxCapsZeroBytes(Out, (unsigned long)sizeof(*Out));
        return rc;
    }
    return BC250_PHX_BRIDGE_CAPS_OK;
}

#if defined(__cplusplus)
}
#endif

#endif /* BC250_PHOENIX_CAPS_BRIDGE_H */
