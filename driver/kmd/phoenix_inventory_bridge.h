/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/kmd/phoenix_inventory_bridge.h - pure-C, WDK-free bridge from KMD's
 * checked IP discovery table (BC250_IP_TABLE, ip_discovery.h) and translated
 * PCI/BAR/MSI/VRAM host resources into NagiPhxInventory (nagi_phoenix_api.h),
 * plus runtime SMUIO segment-1 base extraction for Phoenix Golden TSC
 * (GpuClockResolveDesc, gpu_clock.h).
 *
 * Design invariants:
 *   - Pure C, zero WDK headers, zero CRT calls, small stack footprint.
 *   - Filters the 38-50+ block hardware IP discovery table down to the 13
 *     Phoenix HWIDs consumed by driver/phoenix/ so NagiPhxInventory.ip_rows[32]
 *     never overflows on real hardware, while failing closed on non-zero die,
 *     duplicate (hw_id, instance), > NAGI_PHX_MAX_BASES register bases, or
 *     corrupt harvest state.
 *   - Preserves MSI message-count provenance (never fabricates VERIFIED/1 from
 *     translated resources alone) and rejects LINE_OR_INVALID / multi-MSI.
 *   - Automatically records explicit non-zero UEFI GOP framebuffer and IP
 *     discovery TMR reserved VRAM ranges with 64-bit overflow checks.
 *   - Leaves M3/M4 silicon-version and extent validation to driver/phoenix/
 *     (nagi_phx_validate_inventory / nagi_phx_validate_m4_inventory) so there
 *     is zero duplicated policy logic.
 */
#ifndef BC250_PHOENIX_INVENTORY_BRIDGE_H
#define BC250_PHOENIX_INVENTORY_BRIDGE_H

#include <stddef.h>

/* Isolate amdgpu.h's `#define bool bc250_shim_bool` around nagi_phoenix_api.h in both
 * MSVC and clang-cl (kernel and user mode) C translation units so both include orders
 * with bc250_gfx.h compile cleanly with identical 1-byte bool ABI and zero C2371/C4005/
 * -Wmacro-redefined warnings. */
#if !defined(__cplusplus)
#if defined(bool) && !defined(__bool_true_false_are_defined)
#define BC250_PHX_INV_BRIDGE_RESTORE_BOOL_MACRO 1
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
#if defined(BC250_PHX_INV_BRIDGE_RESTORE_BOOL_MACRO)
#pragma pop_macro("false")
#pragma pop_macro("true")
#pragma pop_macro("bool")
#undef BC250_PHX_INV_BRIDGE_RESTORE_BOOL_MACRO
#elif !defined(bool)
#define bool bool
#endif
#endif

#include "ip_discovery.h"

#if defined(__cplusplus)
extern "C" {
#endif

#if defined(_MSC_VER)
#define BC250_PHX_INV_BRIDGE_INLINE static __inline
#else
#define BC250_PHX_INV_BRIDGE_INLINE static inline
#endif

/* Return codes (0 on success, negative on fail-closed refusal). */
#define BC250_PHX_INV_OK             0
#define BC250_PHX_INV_ERR_NULL      -1
#define BC250_PHX_INV_ERR_TABLE     -2
#define BC250_PHX_INV_ERR_DIE       -3
#define BC250_PHX_INV_ERR_BASES     -4
#define BC250_PHX_INV_ERR_HARVEST   -5
#define BC250_PHX_INV_ERR_DUPLICATE -6
#define BC250_PHX_INV_ERR_OVERFLOW  -7
#define BC250_PHX_INV_ERR_PCI       -8
#define BC250_PHX_INV_ERR_BARS      -9
#define BC250_PHX_INV_ERR_MSI       -10
#define BC250_PHX_INV_ERR_RESERVED  -11
#define BC250_PHX_INV_ERR_FLAGS     -12

/* KMD-collected Windows resource and policy inputs for constructing NagiPhxInventory. */
typedef struct _BC250_PHX_INV_HOST_INPUT {
    /* PCI identity (from PCI config space / device properties). */
    uint16_t VendorId;
    uint16_t DeviceId;
    uint16_t SubsysVendorId;
    uint16_t SubsysDeviceId;
    uint8_t  RevisionId;
    uint8_t  ReservedPad[3];

    /* Translated Windows BAR physical geometry (never hardcoded BC-250 sizes). */
    uint64_t Bar0FbStart;
    uint64_t Bar0FbLen;
    uint64_t Bar2DoorbellStart;
    uint64_t Bar2DoorbellLen;
    uint64_t Bar5MmioStart;
    uint64_t Bar5MmioLen;

    /* Explicit MSI provenance (UNKNOWN unless raw start resources verified 1-message MSI). */
    NagiPhxMsiCountState MsiCountState;
    uint32_t             MsiMessageCount;
    uint32_t             MsiMessageNumber;

    /* Explicit boolean switches (must be 0 or 1; values > 1 fail closed). */
    uint32_t IsApu;
    uint32_t IsPassthrough;
    uint32_t EnableMes;
    uint32_t EnableUniMes;
    uint32_t EnableUmschMm;
    uint32_t HasDcSupport;
    uint32_t GartPdInSystem;
    uint32_t RequireM4MemoryProof;
    uint32_t EnableM5Runtime;
    uint32_t EnableVcn;

    /* Aperture and VM page-table geometry. */
    uint64_t VramStart;
    uint64_t VramSize;
    uint64_t VramBaseOffset;
    uint64_t GartStart;
    uint64_t GartSize;
    uint64_t RmmioRemapOffset;
    uint64_t DummyPagePa;
    uint64_t DummyPageSize;
    uint64_t MemScratchGpuAddr;
    uint64_t MemScratchSize;
    uint64_t GartPdAddr;
    uint64_t GartPdSize;
    uint32_t VmNumLevel;
    uint32_t VmBlockSize;
    uint64_t VmMaxPfn;

    /* Reserved VRAM protection inputs: optional UEFI GOP framebuffer, automatic
     * IP-discovery TMR reservation at [VramStart + VramSize - 64 KiB, 64 KiB), and
     * caller-supplied extra reserved ranges. */
    uint32_t     HasGopFb;
    uint32_t     ReserveIpDiscoveryTmr;
    uint64_t     GopFbStart;
    uint64_t     GopFbSize;
    uint32_t     ExtraReservedCount;
    NagiPhxRange ExtraReserved[NAGI_PHX_MAX_RESERVED];
} BC250_PHX_INV_HOST_INPUT;

BC250_PHX_INV_BRIDGE_INLINE void
Bc250PhxInvZeroBytes(void *Dst, unsigned long Bytes)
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

BC250_PHX_INV_BRIDGE_INLINE int
Bc250PhxInvRangesOverlap(const void *A, size_t ABytes, const void *B, size_t BBytes)
{
    size_t aStart = (size_t)A;
    size_t bStart = (size_t)B;
    size_t aEnd = aStart + ABytes;
    size_t bEnd = bStart + BBytes;
    if (ABytes == 0u || BBytes == 0u) {
        return 0;
    }
    if (aEnd < aStart || bEnd < bStart) {
        return 1;
    }
    return (aStart < bEnd && bStart < aEnd) ? 1 : 0;
}

BC250_PHX_INV_BRIDGE_INLINE int
Bc250PhxInvRangeOverflowsU64(uint64_t Start, uint64_t Size)
{
    if (Size == 0ull) {
        return 0;
    }
    return (Start > (0xFFFFFFFFFFFFFFFFull - (Size - 1ull))) ? 1 : 0;
}

/* Return 1 iff HwId is one of the 13 hardware IP blocks consumed by driver/phoenix/. */
BC250_PHX_INV_BRIDGE_INLINE int
Bc250PhxInvIsPhoenixHwid(uint16_t HwId)
{
    switch (HwId) {
    case NAGI_PHX_HWID_MP1:
    case NAGI_PHX_HWID_SMUIO:
    case NAGI_PHX_HWID_GC:
    case NAGI_PHX_HWID_VCN:
    case NAGI_PHX_HWID_MMHUB:
    case NAGI_PHX_HWID_ATHUB:
    case NAGI_PHX_HWID_OSSSYS:
    case NAGI_PHX_HWID_HDP:
    case NAGI_PHX_HWID_SDMA0:
    case NAGI_PHX_HWID_LSDMA:
    case NAGI_PHX_HWID_NBIF:
    case NAGI_PHX_HWID_MP0:
    case NAGI_PHX_HWID_DMU:
        return 1;
    default:
        return 0;
    }
}

/* Map ip_discovery.h harvest enum (0/1/2) to NagiPhxHarvestState (0/1/2); fail closed otherwise. */
BC250_PHX_INV_BRIDGE_INLINE int
Bc250PhxInvMapHarvest(unsigned char IpHarvest, uint8_t *OutHarvest)
{
    if (OutHarvest == 0) {
        return BC250_PHX_INV_ERR_NULL;
    }
    *OutHarvest = (uint8_t)NAGI_PHX_HARVEST_UNKNOWN;
    switch (IpHarvest) {
    case BC250_IP_UNKNOWN:
        *OutHarvest = (uint8_t)NAGI_PHX_HARVEST_UNKNOWN;
        return BC250_PHX_INV_OK;
    case BC250_IP_PRESENT:
        *OutHarvest = (uint8_t)NAGI_PHX_HARVEST_PRESENT;
        return BC250_PHX_INV_OK;
    case BC250_IP_DISABLED:
        *OutHarvest = (uint8_t)NAGI_PHX_HARVEST_HARVESTED;
        return BC250_PHX_INV_OK;
    default:
        return BC250_PHX_INV_ERR_HARVEST;
    }
}

/* Append one non-zero reserved VRAM range to Inv->reserved_ranges[] with overflow and
 * capacity checks (M4 forbids zero-size reserved ranges). */
BC250_PHX_INV_BRIDGE_INLINE int
Bc250PhxInvAppendReservedRange(NagiPhxInventory *Inv, uint64_t Start, uint64_t Size)
{
    if (Inv == 0) {
        return BC250_PHX_INV_ERR_NULL;
    }
    if (Size == 0ull) {
        return BC250_PHX_INV_ERR_RESERVED;
    }
    if (Bc250PhxInvRangeOverflowsU64(Start, Size)) {
        return BC250_PHX_INV_ERR_OVERFLOW;
    }
    if (Inv->reserved_range_count >= NAGI_PHX_MAX_RESERVED) {
        return BC250_PHX_INV_ERR_OVERFLOW;
    }
    Inv->reserved_ranges[Inv->reserved_range_count].start = Start;
    Inv->reserved_ranges[Inv->reserved_range_count].size = Size;
    Inv->reserved_range_count++;
    return BC250_PHX_INV_OK;
}

/* Populate Out->ip_rows[] from a checked BC250_IP_TABLE, filtering to the 13 Phoenix HWIDs.
 * Fails closed and leaves Out->ip_rows[] zeroed on any invalid table, non-zero die, excess
 * base count, corrupt harvest state, duplicate (hw_id, instance), or row overflow. */
BC250_PHX_INV_BRIDGE_INLINE int
Bc250PhxInvPopulateIpRows(const BC250_IP_TABLE *Table, NagiPhxInventory *Out)
{
    unsigned i, b;
    uint32_t j;
    int rc = BC250_PHX_INV_OK;

    if (Table == 0 || Out == 0) {
        return BC250_PHX_INV_ERR_NULL;
    }
    if (Bc250PhxInvRangesOverlap(Table, sizeof(*Table), Out, sizeof(*Out))) {
        return BC250_PHX_INV_ERR_NULL;
    }

    Out->ip_row_count = 0u;
    Bc250PhxInvZeroBytes(Out->ip_rows, (unsigned long)sizeof(Out->ip_rows));

    if (Table->Fault != 0 || Table->Count == 0u || Table->Count > BC250_IP_BLOCKS ||
        Table->Bytes == 0u || Table->Bytes > BC250_IP_IMAGE_BYTES ||
        (Table->BaseBytes != 4u && Table->BaseBytes != 8u)) {
        return BC250_PHX_INV_ERR_TABLE;
    }

    for (i = 0u; i < Table->Count; i++) {
        const BC250_IP_BLOCK *block = &Table->Blocks[i];
        NagiPhxIpRow *dst;
        uint8_t harvest = 0u;

        if (block->Die != 0u) {
            rc = BC250_PHX_INV_ERR_DIE;
            goto fail;
        }
        if (!Bc250PhxInvIsPhoenixHwid(block->HwId)) {
            continue;
        }
        if (block->Bases > NAGI_PHX_MAX_BASES) {
            rc = BC250_PHX_INV_ERR_BASES;
            goto fail;
        }
        rc = Bc250PhxInvMapHarvest(block->Harvest, &harvest);
        if (rc != BC250_PHX_INV_OK) {
            goto fail;
        }
        for (j = 0u; j < Out->ip_row_count; j++) {
            if (Out->ip_rows[j].hw_id == block->HwId &&
                Out->ip_rows[j].instance == block->Instance) {
                rc = BC250_PHX_INV_ERR_DUPLICATE;
                goto fail;
            }
        }
        if (Out->ip_row_count >= NAGI_PHX_MAX_IP_ROWS) {
            rc = BC250_PHX_INV_ERR_OVERFLOW;
            goto fail;
        }

        dst = &Out->ip_rows[Out->ip_row_count];
        Bc250PhxInvZeroBytes(dst, (unsigned long)sizeof(*dst));
        dst->die = 0u;
        dst->hw_id = block->HwId;
        dst->instance = block->Instance;
        dst->harvest = harvest;
        dst->base_count = block->Bases;
        dst->version = block->Version;

        for (b = 0u; b < block->Bases; b++) {
            unsigned baseDw = 0u;
            if (!Bc250IpTableBase(Table, block, b, &baseDw)) {
                rc = BC250_PHX_INV_ERR_TABLE;
                goto fail;
            }
            dst->bases[b] = (uint32_t)baseDw;
        }
        Out->ip_row_count++;
    }

    if (Out->ip_row_count == 0u) {
        return BC250_PHX_INV_ERR_TABLE;
    }
    return BC250_PHX_INV_OK;

fail:
    Out->ip_row_count = 0u;
    Bc250PhxInvZeroBytes(Out->ip_rows, (unsigned long)sizeof(Out->ip_rows));
    return rc;
}

/* Extract the runtime-discovered SMUIO segment-1 base (in dwords from BAR5) for
 * Phoenix Golden TSC calibration (GpuClockResolveDesc, gpu_clock.h).
 * Fails closed unless a unique PRESENT (die=0, hw_id=SMUIO, instance=0) row with
 * base_count >= 2 and non-zero bases[1] is present. */
BC250_PHX_INV_BRIDGE_INLINE int
Bc250PhxInvExtractSmuioBase1(const NagiPhxInventory *Inv, uint32_t *OutBase1Dword)
{
    uint32_t i;
    uint32_t base1 = 0u;
    int sawPresent = 0;
    int sawNonPresent = 0;

    if (OutBase1Dword != 0) {
        *OutBase1Dword = 0u;
    }
    if (Inv == 0 || OutBase1Dword == 0) {
        return BC250_PHX_INV_ERR_NULL;
    }
    if (Inv->ip_row_count == 0u || Inv->ip_row_count > NAGI_PHX_MAX_IP_ROWS) {
        return BC250_PHX_INV_ERR_TABLE;
    }

    for (i = 0u; i < Inv->ip_row_count; i++) {
        const NagiPhxIpRow *row = &Inv->ip_rows[i];
        if (row->hw_id != NAGI_PHX_HWID_SMUIO) {
            continue;
        }
        if (row->die != 0u) {
            return BC250_PHX_INV_ERR_DIE;
        }
        if (row->instance != 0u) {
            continue;
        }
        if (row->harvest == (uint8_t)NAGI_PHX_HARVEST_PRESENT) {
            if (row->base_count < 2u || row->base_count > NAGI_PHX_MAX_BASES || row->bases[1] == 0u) {
                return BC250_PHX_INV_ERR_TABLE;
            }
            if (sawNonPresent || sawPresent) {
                return BC250_PHX_INV_ERR_DUPLICATE;
            }
            sawPresent = 1;
            base1 = row->bases[1];
        } else {
            if (sawPresent || sawNonPresent) {
                return BC250_PHX_INV_ERR_DUPLICATE;
            }
            sawNonPresent = 1;
        }
    }

    if (!sawPresent || sawNonPresent) {
        return BC250_PHX_INV_ERR_TABLE;
    }
    *OutBase1Dword = base1;
    return BC250_PHX_INV_OK;
}

/* Build a NagiPhxInventory from a checked BC250_IP_TABLE and KMD host resources.
 * Always zeroes *Out on entry and on any error path. */
BC250_PHX_INV_BRIDGE_INLINE int
Bc250PhxInvBuildFromIpTable(const BC250_IP_TABLE *Table,
                            const BC250_PHX_INV_HOST_INPUT *Host,
                            NagiPhxInventory *Out)
{
    uint32_t i;
    int rc;

    if (Table == 0 || Host == 0 || Out == 0) {
        return BC250_PHX_INV_ERR_NULL;
    }
    if (Bc250PhxInvRangesOverlap(Table, sizeof(*Table), Out, sizeof(*Out)) ||
        Bc250PhxInvRangesOverlap(Host, sizeof(*Host), Out, sizeof(*Out))) {
        return BC250_PHX_INV_ERR_NULL;
    }

    Bc250PhxInvZeroBytes(Out, (unsigned long)sizeof(*Out));

    if (Host->IsApu > 1u || Host->IsPassthrough > 1u || Host->EnableMes > 1u ||
        Host->EnableUniMes > 1u || Host->EnableUmschMm > 1u || Host->HasDcSupport > 1u ||
        Host->GartPdInSystem > 1u || Host->RequireM4MemoryProof > 1u ||
        Host->EnableM5Runtime > 1u || Host->EnableVcn > 1u || Host->HasGopFb > 1u ||
        Host->ReserveIpDiscoveryTmr > 1u) {
        return BC250_PHX_INV_ERR_FLAGS;
    }

    if (Host->VendorId != NAGI_PHX_PCI_VENDOR_AMD || Host->DeviceId == 0u) {
        return BC250_PHX_INV_ERR_PCI;
    }

    if (Host->Bar0FbStart == 0ull || Host->Bar0FbLen == 0ull ||
        Host->Bar2DoorbellStart == 0ull || Host->Bar2DoorbellLen == 0ull ||
        Host->Bar5MmioStart == 0ull || Host->Bar5MmioLen == 0ull) {
        return BC250_PHX_INV_ERR_BARS;
    }
    if (Bc250PhxInvRangeOverflowsU64(Host->Bar0FbStart, Host->Bar0FbLen) ||
        Bc250PhxInvRangeOverflowsU64(Host->Bar2DoorbellStart, Host->Bar2DoorbellLen) ||
        Bc250PhxInvRangeOverflowsU64(Host->Bar5MmioStart, Host->Bar5MmioLen) ||
        Bc250PhxInvRangeOverflowsU64(Host->VramStart, Host->VramSize) ||
        Bc250PhxInvRangeOverflowsU64(Host->GartStart, Host->GartSize)) {
        return BC250_PHX_INV_ERR_OVERFLOW;
    }
    if (Host->RmmioRemapOffset != 0ull) {
        if ((Host->RmmioRemapOffset & 3ull) != 0ull ||
            Host->RmmioRemapOffset > (uint64_t)0xFFFFFFFFu - 8ull ||
            Host->RmmioRemapOffset + 8ull > Host->Bar5MmioLen) {
            return BC250_PHX_INV_ERR_BARS;
        }
    }

    /* Fail-closed MSI provenance: accept UNKNOWN (0 count/number, 0 IRQ enable) or VERIFIED single-MSI only. */
    if (Host->MsiCountState != NAGI_PHX_MSI_COUNT_UNKNOWN &&
        Host->MsiCountState != NAGI_PHX_MSI_COUNT_VERIFIED) {
        return BC250_PHX_INV_ERR_MSI;
    }
    if (Host->MsiCountState == NAGI_PHX_MSI_COUNT_UNKNOWN &&
        (Host->MsiMessageCount != 0u || Host->MsiMessageNumber != 0u)) {
        return BC250_PHX_INV_ERR_MSI;
    }
    if (Host->MsiCountState == NAGI_PHX_MSI_COUNT_VERIFIED &&
        (Host->MsiMessageCount != 1u || Host->MsiMessageNumber != 0u)) {
        return BC250_PHX_INV_ERR_MSI;
    }

    if (Host->HasGopFb == 0u && (Host->GopFbStart != 0ull || Host->GopFbSize != 0ull)) {
        return BC250_PHX_INV_ERR_RESERVED;
    }

    if (Host->ExtraReservedCount > NAGI_PHX_MAX_RESERVED) {
        return BC250_PHX_INV_ERR_RESERVED;
    }

    rc = Bc250PhxInvPopulateIpRows(Table, Out);
    if (rc != BC250_PHX_INV_OK) {
        goto fail;
    }

    Out->vendor_id = Host->VendorId;
    Out->device_id = Host->DeviceId;
    Out->subsys_vendor_id = Host->SubsysVendorId;
    Out->subsys_device_id = Host->SubsysDeviceId;
    Out->revision_id = Host->RevisionId;

    Out->bar0_fb_start = Host->Bar0FbStart;
    Out->bar0_fb_len = Host->Bar0FbLen;
    Out->bar2_doorbell_start = Host->Bar2DoorbellStart;
    Out->bar2_doorbell_len = Host->Bar2DoorbellLen;
    Out->bar5_mmio_start = Host->Bar5MmioStart;
    Out->bar5_mmio_len = Host->Bar5MmioLen;

    Out->msi_count_state = Host->MsiCountState;
    Out->msi_message_count = Host->MsiMessageCount;
    Out->msi_message_number = Host->MsiMessageNumber;

    Out->is_apu = (Host->IsApu != 0u);
    Out->is_passthrough = (Host->IsPassthrough != 0u);
    Out->enable_mes = (Host->EnableMes != 0u);
    Out->enable_uni_mes = (Host->EnableUniMes != 0u);
    Out->enable_umsch_mm = (Host->EnableUmschMm != 0u);
    Out->has_dc_support = (Host->HasDcSupport != 0u);
    Out->gart_pd_in_system = (Host->GartPdInSystem != 0u);
    Out->require_m4_memory_proof = (Host->RequireM4MemoryProof != 0u);
    Out->enable_m5_runtime = (Host->EnableM5Runtime != 0u);
    Out->enable_vcn = (Host->EnableVcn != 0u);

    Out->vram_start = Host->VramStart;
    Out->vram_size = Host->VramSize;
    Out->vram_base_offset = Host->VramBaseOffset;
    Out->gart_start = Host->GartStart;
    Out->gart_size = Host->GartSize;
    Out->rmmio_remap_offset = Host->RmmioRemapOffset;
    Out->dummy_page_pa = Host->DummyPagePa;
    Out->dummy_page_size = Host->DummyPageSize;
    Out->mem_scratch_gpu_addr = Host->MemScratchGpuAddr;
    Out->mem_scratch_size = Host->MemScratchSize;
    Out->gart_pd_addr = Host->GartPdAddr;
    Out->gart_pd_size = Host->GartPdSize;
    Out->vm_num_level = Host->VmNumLevel;
    Out->vm_block_size = Host->VmBlockSize;
    Out->vm_max_pfn = Host->VmMaxPfn;

    if (Host->HasGopFb != 0u) {
        rc = Bc250PhxInvAppendReservedRange(Out, Host->GopFbStart, Host->GopFbSize);
        if (rc != BC250_PHX_INV_OK) {
            goto fail;
        }
    }
    if (Host->ReserveIpDiscoveryTmr != 0u) {
        uint64_t tmrStart;
        if (Host->VramSize < (uint64_t)BC250_IP_IMAGE_BELOW_END) {
            rc = BC250_PHX_INV_ERR_RESERVED;
            goto fail;
        }
        tmrStart = Host->VramStart + (Host->VramSize - (uint64_t)BC250_IP_IMAGE_BELOW_END);
        rc = Bc250PhxInvAppendReservedRange(Out, tmrStart, (uint64_t)BC250_IP_IMAGE_BELOW_END);
        if (rc != BC250_PHX_INV_OK) {
            goto fail;
        }
    }
    for (i = 0u; i < Host->ExtraReservedCount; i++) {
        rc = Bc250PhxInvAppendReservedRange(Out, Host->ExtraReserved[i].start, Host->ExtraReserved[i].size);
        if (rc != BC250_PHX_INV_OK) {
            goto fail;
        }
    }

    return BC250_PHX_INV_OK;

fail:
    Bc250PhxInvZeroBytes(Out, (unsigned long)sizeof(*Out));
    return rc;
}

#if defined(__cplusplus)
}
#endif

#endif /* BC250_PHOENIX_INVENTORY_BRIDGE_H */
