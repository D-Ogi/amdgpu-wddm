/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/contract/bc250_hosted_va.h - the GPU virtual address window for allocations
 * that a user-mode shell maps through VidMm and imports into the hosted RADV ICD
 * (bc250_host_import).
 *
 * Why this contract exists (BD-436):
 *   1. The kernel driver reports DXGK_GPUMMUCAPS::VirtualAddressBitCount = 48
 *      (driver/kmd/wddm.c, BC250_WDDM_VA_BITS), matching GFX10's four-level 9-bit page
 *      table over 4 KiB pages. Positive canonical GFX10 GPU VAs are [0, 1 << 47)
 *      (128 TiB); bit 47 begins the non-canonical hole.
 *   2. GFX10 has the SMEM-on-NULL-PRT erratum (Mesa ac_gpu_info.c:
 *      has_smem_with_null_prt_bug). The WDDM2 winsys splits the 47-bit positive space
 *      at bit 46 (radv_wddm2_bo.h: RADV_WDDM2_PRT_CONTROL_BIT = 46,
 *      RADV_WDDM2_PRT_CONTROL_MASK = 1ULL << 46):
 *        - [4 GiB, 8 GiB):   RADV 32-bit BOs (RADV_WDDM2_32BIT_HEAP_START, address32_hi = 1)
 *        - [8 GiB, 32 TiB):  ordinary and opened 64-bit BOs
 *                            (RADV_WDDM2_HEAP_START .. RADV_WDDM2_REPLAY_HEAP_START)
 *        - [32 TiB, 32 TiB + 4 GiB): capture/replay BOs (RADV_WDDM2_REPLAY_HEAP_START)
 *        - [64 TiB, 128 TiB): sparse HIGH views (low | RADV_WDDM2_PRT_CONTROL_MASK)
 *      radv_write_buffer_descriptor clears bit 46 on UBO descriptors unconditionally,
 *      and ac_nir_fixup_smem_loads_null_prt clears bit 46 on SMEM loads when sparse is
 *      enabled. radv_wddm2_bo_from_hosted therefore refuses any import with
 *      va >= (1ULL << 46) or va + size > (1ULL << 46) with
 *      VK_ERROR_INVALID_EXTERNAL_HANDLE.
 *   3. In D3DDDI_MAPGPUVIRTUALADDRESS and D3DDDI_RESERVEGPUVIRTUALADDRESS (WDK 10.0.26100,
 *      d3dukmdt.h), MaximumAddress == 0 instructs VidMm to apply no upper limit across
 *      the 48-bit GPU VA space. Passing zero bounds let VidMm assign 0x40020b600000
 *      (bit 46 set) to a D3D12 heap in HLK 4c9b092d (result 3134), which RADV refused.
 *
 * Every shell (D3D12 and DXVK/D3D11) reads the hosted-import GPU VA window from this
 * header so ordinary imported allocations share RADV's [8 GiB, 32 TiB) aperture:
 * above the 32-bit shader/descriptor range, below capture/replay, and strictly below
 * bit 46 and bit 47.
 */
#ifndef BC250_HOSTED_VA_H
#define BC250_HOSTED_VA_H

#include <stdint.h>

#if defined(__cplusplus)
extern "C" {
#endif

#define BC250_HOSTED_VA_PAGE            UINT64_C(4096)
#define BC250_HOSTED_VA_GRANULARITY     UINT64_C(65536)
#define BC250_HOSTED_VA_PRT_CONTROL_BIT 46u
#define BC250_HOSTED_VA_IMPORT_LIMIT    (UINT64_C(1) << BC250_HOSTED_VA_PRT_CONTROL_BIT)
#define BC250_HOSTED_VA_MIN             UINT64_C(0x0000000200000000)
#define BC250_HOSTED_VA_MAX             (UINT64_C(1) << 45)

#if defined(__cplusplus)
static_assert((BC250_HOSTED_VA_MIN & (BC250_HOSTED_VA_GRANULARITY - 1)) == 0,
              "BC250_HOSTED_VA_MIN must be 64 KiB aligned");
static_assert((BC250_HOSTED_VA_MAX & (BC250_HOSTED_VA_GRANULARITY - 1)) == 0,
              "BC250_HOSTED_VA_MAX must be 64 KiB aligned");
static_assert(BC250_HOSTED_VA_MIN > 0 && BC250_HOSTED_VA_MIN < BC250_HOSTED_VA_MAX,
              "BC250_HOSTED_VA_MIN must precede BC250_HOSTED_VA_MAX");
static_assert(BC250_HOSTED_VA_MAX <= BC250_HOSTED_VA_IMPORT_LIMIT,
              "BC250_HOSTED_VA_MAX must stay below RADV_WDDM2_PRT_CONTROL_MASK");
#else
_Static_assert((BC250_HOSTED_VA_MIN & (BC250_HOSTED_VA_GRANULARITY - 1)) == 0,
               "BC250_HOSTED_VA_MIN must be 64 KiB aligned");
_Static_assert((BC250_HOSTED_VA_MAX & (BC250_HOSTED_VA_GRANULARITY - 1)) == 0,
               "BC250_HOSTED_VA_MAX must be 64 KiB aligned");
_Static_assert(BC250_HOSTED_VA_MIN > 0 && BC250_HOSTED_VA_MIN < BC250_HOSTED_VA_MAX,
               "BC250_HOSTED_VA_MIN must precede BC250_HOSTED_VA_MAX");
_Static_assert(BC250_HOSTED_VA_MAX <= BC250_HOSTED_VA_IMPORT_LIMIT,
               "BC250_HOSTED_VA_MAX must stay below RADV_WDDM2_PRT_CONTROL_MASK");
#endif

/* Returns nonzero when [address, address + bytes) is non-empty, 4 KiB page aligned,
 * and lies strictly below BC250_HOSTED_VA_IMPORT_LIMIT (bit 46 clear) without overflow.
 * Matches radv_wddm2_bo_from_hosted's address/size check. */
static __inline int bc250_hosted_va_importable(uint64_t address, uint64_t bytes)
{
    if (!address || !bytes) return 0;
    if ((address & (BC250_HOSTED_VA_PAGE - 1)) || (bytes & (BC250_HOSTED_VA_PAGE - 1))) return 0;
    if (address >= BC250_HOSTED_VA_IMPORT_LIMIT) return 0;
    return bytes <= BC250_HOSTED_VA_IMPORT_LIMIT - address ? 1 : 0;
}

/* Returns nonzero when [address, address + bytes) is importable and lies inside the
 * half-open window [min_va, max_va). */
static __inline int bc250_hosted_va_in_window(uint64_t address, uint64_t bytes,
                                              uint64_t min_va, uint64_t max_va)
{
    if (min_va >= max_va || max_va > BC250_HOSTED_VA_IMPORT_LIMIT) return 0;
    if (!bc250_hosted_va_importable(address, bytes)) return 0;
    if (address < min_va || address >= max_va) return 0;
    return bytes <= max_va - address ? 1 : 0;
}

#if defined(__cplusplus)
}
#endif

#endif /* BC250_HOSTED_VA_H */
