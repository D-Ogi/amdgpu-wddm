/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host test for hardware-format limits and family guards (ADR 0022):
 *   1. BAR5 register range power-of-two [512 KiB .. 16 MiB] (actual mmio.c HasRegisterRange + MmioFindRegisterBarEx).
 *   2. BAR2 doorbell range power-of-two [2 MiB .. 64 MiB] (actual gpumem.c FindDoorbellBar, including 8 MiB Phoenix).
 *   3. RLC v2.0..v2.3 multi-part parser (actual driver/shim/bc250_psp.c bc250_rlc_v2_enumerate, companion parts before RLC_G).
 *   4. Checked dynamic PSP staging arithmetic > 2 MiB (actual driver/shim/bc250_psp.c bc250_psp_staging_bytes).
 *   5. PSP >16 internal command list with 16-slot diagnostic escape mirror (actual psp.c LayOut with BC250_FW_COUNT=20).
 *   6. KMD GFX-family submit guards (actual driver/kmd/umd_submit_guard.h and spliced driver/kmd/wddm.c guards). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bc250_mmio_bar.h"
#include "bc250_psp.h"
#include "bc250_pte.h"
#include "bc250kmd_escape.h"
#include "memory_limits.h"
#include "umd_submit_guard.h"
#include "umd_caps_dispatch.h"

/* Verify verbatim Linux v7.3 RLC firmware header sizes. */
C_ASSERT(sizeof(struct common_firmware_header) == 32);
C_ASSERT(sizeof(struct rlc_firmware_header_v2_0) == 104);
C_ASSERT(sizeof(struct rlc_firmware_header_v2_1) == 156);
C_ASSERT(sizeof(struct rlc_firmware_header_v2_2) == 172);
C_ASSERT(sizeof(struct rlc_firmware_header_v2_3) == 204);

typedef LONG NTSTATUS;
typedef LARGE_INTEGER PHYSICAL_ADDRESS;
#define NT_SUCCESS(s) ((s) >= 0)
#define STATUS_SUCCESS 0L
#define STATUS_UNSUCCESSFUL ((NTSTATUS)0xC0000001L)
#undef STATUS_INVALID_PARAMETER
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)
#define STATUS_BUFFER_OVERFLOW ((NTSTATUS)0x80000005L)
#define STATUS_DEVICE_DATA_ERROR ((NTSTATUS)0xC000009CL)
#define STATUS_INVALID_IMAGE_FORMAT ((NTSTATUS)0xC000007BL)
#define STATUS_DEVICE_CONFIGURATION_ERROR ((NTSTATUS)0xC0000182L)
#define DXGK_WHICHSPACE_CONFIG 0u
#define PCI_BAR0_OFFSET 0x10
#define PAGE_SIZE 4096u
#define CmResourceTypeMemory 3
#define CmResourceTypePort 1
#define RtlCompareMemory(a, b, n) (memcmp((a), (b), (n)) == 0 ? (size_t)(n) : (size_t)0)
static void GuardLog(const char* fmt, ...) { (void)fmt; }

#pragma pack(push, 4)
typedef struct {
    UCHAR Type, ShareDisposition;
    USHORT Flags;
    union { struct { PHYSICAL_ADDRESS Start; ULONG Length; } Memory; } u;
} CM_PARTIAL_RESOURCE_DESCRIPTOR, *PCM_PARTIAL_RESOURCE_DESCRIPTOR;
#pragma pack(pop)
typedef struct { USHORT Version, Revision; ULONG Count; CM_PARTIAL_RESOURCE_DESCRIPTOR PartialDescriptors[4]; } CM_PARTIAL_RESOURCE_LIST, *PCM_PARTIAL_RESOURCE_LIST;
typedef struct { int InterfaceType; ULONG BusNumber; CM_PARTIAL_RESOURCE_LIST PartialResourceList; } CM_FULL_RESOURCE_DESCRIPTOR;
typedef struct { ULONG Count; CM_FULL_RESOURCE_DESCRIPTOR List[1]; } CM_RESOURCE_LIST, *PCM_RESOURCE_LIST;

typedef struct _BC250_MOCK_PROFILE {
    unsigned GcVersion;
} BC250_MOCK_PROFILE;

typedef struct _BC250_DEVICE {
    struct {
        HANDLE DeviceHandle;
        NTSTATUS (*DxgkCbReadDeviceSpace)(HANDLE, ULONG, PVOID, ULONG, ULONG, PULONG);
    } Dxgk;
    struct { PCM_RESOURCE_LIST TranslatedResourceList; } DeviceInfo;
    const BC250_MOCK_PROFILE* Profile;
} BC250_DEVICE;

static unsigned checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

/* Minimal shim backend stubs for linking driver/shim/bc250_psp.c on host (ring I/O is tested by replay_psp.c). */
unsigned int bc250_shim_rreg(struct amdgpu_device* adev, unsigned int dword_index) { (void)adev; (void)dword_index; return 0u; }
void bc250_shim_wreg(struct amdgpu_device* adev, unsigned int dword_index, unsigned int val) { (void)adev; (void)dword_index; (void)val; }
void bc250_shim_udelay(unsigned int us) { (void)us; }
void bc250_shim_log(int level, void* d, const char* fmt, ...) { (void)level; (void)d; (void)fmt; }
void psp_v11_0_8_set_psp_funcs(struct psp_context* psp) { (void)psp; }
u64 amdgpu_gmc_vram_mc2pa(struct amdgpu_device* adev, u64 mc_addr) { (void)adev; return mc_addr; }

/* ---- PCI config & resource mock -------------------------------------------------------------------------------- */
static UCHAR pciSpace[256];
static CM_RESOURCE_LIST resList;
static BC250_DEVICE dev;

static NTSTATUS MockReadSpace(HANDLE h, ULONG which, PVOID out, ULONG off, ULONG bytes, PULONG count)
{
    (void)h;
    if (which != DXGK_WHICHSPACE_CONFIG || off + bytes > sizeof(pciSpace)) { *count = 0; return STATUS_UNSUCCESSFUL; }
    memcpy(out, pciSpace + off, bytes);
    *count = bytes;
    return STATUS_SUCCESS;
}

static void Put32(unsigned off, ULONG v) { memcpy(pciSpace + off, &v, 4); }
static void SetRes(unsigned i, UCHAR type, ULONGLONG start, ULONG len)
{
    CM_PARTIAL_RESOURCE_DESCRIPTOR* d = &resList.List[0].PartialResourceList.PartialDescriptors[i];
    d->Type = type; d->u.Memory.Start.QuadPart = (LONGLONG)start; d->u.Memory.Length = len;
}
static void ResetDevice(void)
{
    memset(pciSpace, 0, sizeof(pciSpace));
    memset(&resList, 0, sizeof(resList));
    memset(&dev, 0, sizeof(dev));
    resList.Count = 1;
    resList.List[0].PartialResourceList.Count = 3;
    dev.Dxgk.DeviceHandle = (HANDLE)&dev;
    dev.Dxgk.DxgkCbReadDeviceSpace = MockReadSpace;
    dev.DeviceInfo.TranslatedResourceList = &resList;
}

/* Spliced real functions from driver/kmd/mmio.c and driver/kmd/gpumem.c. */
/* ACTUAL_MMIO_BAR */
/* ACTUAL_DOORBELL_BAR */

/* ---- Spliced real LayOut from driver/kmd/psp.c tested with 20 synthetic firmware images (>16) ------------------ */
#define SYNTH_FW_COUNT 20u
typedef struct _SYNTH_PSP_FILES {
    PUCHAR Data[SYNTH_FW_COUNT];
    ULONG Size[SYNTH_FW_COUNT];
} SYNTH_PSP_FILES;

static UCHAR synthBlobs[SYNTH_FW_COUNT][24];
static ULONG synthSizeOverride;

static enum bc250_fw_file SynthFileOf(enum bc250_fw_id id) { return (enum bc250_fw_file)(unsigned)id; }
static const char* SynthFwName(enum bc250_fw_id id) { (void)id; return "SYNTH"; }
static const char* SynthFileName(enum bc250_fw_file f) { (void)f; return "synth.bin"; }
static int SynthFwLocate(enum bc250_fw_id id, const u8* data, u32 file_size, u32* offset, u32* size, enum psp_gfx_fw_type* type)
{
    if (!data || file_size < 24u) return -EINVAL;
    *offset = 8u;
    *size = synthSizeOverride ? synthSizeOverride : 16u;
    *type = (enum psp_gfx_fw_type)(1u + ((unsigned)id % 30u));
    return 0;
}

/* ACTUAL_PSP_LAYOUT */

/* Spliced real guard blocks from driver/kmd/wddm.c Bc250WddmCreateContext and WddmSubmitUmdImpl. */
/* ACTUAL_WDDM_GUARDS */

/* ---- 1. BAR5 tests --------------------------------------------------------------------------------------------- */
static void TestBar5(void)
{
    static const ULONG validLens[] = { 0x80000ul, 0x100000ul, 0x200000ul, 0x400000ul, 0x1000000ul };
    static const ULONG badLens[] = { 0ul, 0x1000ul, 0x40000ul, 0x90000ul, 0x180000ul, 0x2000000ul, 0x10000000ul };
    PHYSICAL_ADDRESS start;
    ULONG len = 0;
    unsigned i;

    for (i = 0; i < RTL_NUMBER_OF(validLens); i++) {
        ResetDevice();
        Put32(PCI_BAR0_OFFSET + 4 * BC250_BAR5_INDEX, 0xFC000000ul);
        SetRes(0, CmResourceTypeMemory, 0xFC000000ull, validLens[i]);
        CHECK(Bc250Bar5LengthValid(validLens[i]) == 1);
        CHECK(MmioFindRegisterBarEx(&dev, &start, &len) == STATUS_SUCCESS);
        CHECK(start.QuadPart == 0xFC000000ll && len == validLens[i]);
    }
    for (i = 0; i < RTL_NUMBER_OF(badLens); i++) {
        ResetDevice();
        Put32(PCI_BAR0_OFFSET + 4 * BC250_BAR5_INDEX, 0xE0000000ul);
        SetRes(0, CmResourceTypeMemory, 0xE0000000ull, badLens[i]);
        CHECK(Bc250Bar5LengthValid(badLens[i]) == 0);
        CHECK(MmioFindRegisterBarEx(&dev, &start, &len) == STATUS_DEVICE_CONFIGURATION_ERROR && len == 0);
    }
    /* Exact 4 GiB end boundary (0xFFF80000 + 0x80000 == 4 GiB) is valid; exceeding 4 GiB is rejected. */
    ResetDevice();
    Put32(PCI_BAR0_OFFSET + 4 * BC250_BAR5_INDEX, 0xFFF80000ul);
    SetRes(0, CmResourceTypeMemory, 0xFFF80000ull, BC250_BAR5_LENGTH);
    CHECK(MmioFindRegisterBarEx(&dev, &start, &len) == STATUS_SUCCESS && start.LowPart == 0xFFF80000ul && len == BC250_BAR5_LENGTH);

    ResetDevice();
    Put32(PCI_BAR0_OFFSET + 4 * BC250_BAR5_INDEX, 0xFFF80000ul);
    SetRes(0, CmResourceTypeMemory, 0xFFF80000ull, BC250_BAR5_LENGTH * 2);
    CHECK(MmioFindRegisterBarEx(&dev, &start, &len) == STATUS_DEVICE_CONFIGURATION_ERROR && len == 0);

    ResetDevice();
    Put32(PCI_BAR0_OFFSET + 4 * BC250_BAR5_INDEX, 0xFFFF0000ul);
    SetRes(0, CmResourceTypeMemory, 0xFFFF0000ull, BC250_BAR5_LENGTH);
    CHECK(MmioFindRegisterBarEx(&dev, &start, &len) == STATUS_DEVICE_CONFIGURATION_ERROR && len == 0);
}

/* ---- 2. BAR2 doorbell tests ------------------------------------------------------------------------------------ */
static void TestBar2(void)
{
    static const ULONG validLens[] = { 0x200000ul, 0x400000ul, 0x800000ul, 0x1000000ul, 0x4000000ul };
    static const ULONG badLens[] = { 0ul, 0x100000ul, 0x300000ul, 0x600000ul, 0x8000000ul, 0x10000000ul };
    PHYSICAL_ADDRESS start;
    ULONG len = 0;
    unsigned i;

    for (i = 0; i < RTL_NUMBER_OF(validLens); i++) {
        /* 64-bit prefetchable BAR2 (e.g. Phoenix 8 MiB at 0x7C10000000). */
        ResetDevice();
        Put32(PCI_BAR0_OFFSET + 4 * BC250_DOORBELL_BAR_INDEX, 0x1000000Cul);
        Put32(PCI_BAR0_OFFSET + 4 * BC250_DOORBELL_BAR_INDEX + 4, 0x0000007Cul);
        SetRes(0, CmResourceTypeMemory, 0x7C00000000ull, 0x10000000ul); /* 256 MiB VRAM BAR0 */
        SetRes(1, CmResourceTypeMemory, 0x7C10000000ull, validLens[i]);
        CHECK(Bc250DoorbellLengthValid(validLens[i]) == 1);
        CHECK(FindDoorbellBar(&dev, &start, &len) == STATUS_SUCCESS);
        CHECK(start.QuadPart == 0x7C10000000ll && len == validLens[i]);
    }
    for (i = 0; i < RTL_NUMBER_OF(badLens); i++) {
        ResetDevice();
        Put32(PCI_BAR0_OFFSET + 4 * BC250_DOORBELL_BAR_INDEX, 0x1000000Cul);
        Put32(PCI_BAR0_OFFSET + 4 * BC250_DOORBELL_BAR_INDEX + 4, 0x0000007Cul);
        SetRes(1, CmResourceTypeMemory, 0x7C10000000ull, badLens[i]);
        CHECK(Bc250DoorbellLengthValid(badLens[i]) == 0);
        CHECK(FindDoorbellBar(&dev, &start, &len) == STATUS_DEVICE_CONFIGURATION_ERROR && len == 0);
    }
    /* I/O BAR flag rejected. */
    ResetDevice();
    Put32(PCI_BAR0_OFFSET + 4 * BC250_DOORBELL_BAR_INDEX, 0x10000001ul);
    SetRes(1, CmResourceTypeMemory, 0x10000000ull, 0x800000ul);
    CHECK(FindDoorbellBar(&dev, &start, &len) == STATUS_DEVICE_CONFIGURATION_ERROR);
}

/* ---- 3. RLC v2.0..v2.3 multi-part parser tests ----------------------------------------------------------------- */
static void TestRlcV2(void)
{
    static UCHAR buf[4096];
    struct rlc_firmware_header_v2_3* h = (struct rlc_firmware_header_v2_3*)buf;
    struct bc250_fw_part parts[BC250_RLC_V2_MAX_PARTS];
    u32 count = 99u;

    /* v2.0 single RLC_G part */
    memset(buf, 0, sizeof(buf));
    h->v2_2.v2_1.v2_0.header.size_bytes = 512u;
    h->v2_2.v2_1.v2_0.header.header_size_bytes = sizeof(struct rlc_firmware_header_v2_0);
    h->v2_2.v2_1.v2_0.header.header_version_major = 2u;
    h->v2_2.v2_1.v2_0.header.header_version_minor = 0u;
    h->v2_2.v2_1.v2_0.header.ucode_array_offset_bytes = 256u;
    h->v2_2.v2_1.v2_0.header.ucode_size_bytes = 256u;
    CHECK(bc250_rlc_v2_enumerate(buf, 512u, parts, BC250_RLC_V2_MAX_PARTS, &count) == 0);
    CHECK(count == 1u && parts[0].type == GFX_FW_TYPE_RLC_G && parts[0].offset == 256u && parts[0].size == 256u);

    /* v2.1 with 3 of 4 parts (srm omitted = 0): companion parts first, RLC_G last. */
    memset(buf, 0, sizeof(buf));
    h->v2_2.v2_1.v2_0.header.size_bytes = 1024u;
    h->v2_2.v2_1.v2_0.header.header_size_bytes = sizeof(struct rlc_firmware_header_v2_1);
    h->v2_2.v2_1.v2_0.header.header_version_major = 2u;
    h->v2_2.v2_1.v2_0.header.header_version_minor = 1u;
    h->v2_2.v2_1.v2_0.header.ucode_array_offset_bytes = 256u;
    h->v2_2.v2_1.v2_0.header.ucode_size_bytes = 128u;
    h->v2_2.v2_1.save_restore_list_cntl_offset_bytes = 384u;
    h->v2_2.v2_1.save_restore_list_cntl_size_bytes = 64u;
    h->v2_2.v2_1.save_restore_list_gpm_offset_bytes = 512u;
    h->v2_2.v2_1.save_restore_list_gpm_size_bytes = 256u;
    CHECK(bc250_rlc_v2_enumerate(buf, 1024u, parts, BC250_RLC_V2_MAX_PARTS, &count) == 0);
    CHECK(count == 3u &&
          parts[0].type == GFX_FW_TYPE_RLC_RESTORE_LIST_SRM_CNTL &&
          parts[1].type == GFX_FW_TYPE_RLC_RESTORE_LIST_GPM_MEM &&
          parts[2].type == GFX_FW_TYPE_RLC_G);

    /* v2.2 with IRAM + DRAM + RLC_G (restore lists omitted = 0). */
    memset(buf, 0, sizeof(buf));
    h->v2_2.v2_1.v2_0.header.size_bytes = 1536u;
    h->v2_2.v2_1.v2_0.header.header_size_bytes = sizeof(struct rlc_firmware_header_v2_2);
    h->v2_2.v2_1.v2_0.header.header_version_major = 2u;
    h->v2_2.v2_1.v2_0.header.header_version_minor = 2u;
    h->v2_2.v2_1.v2_0.header.ucode_array_offset_bytes = 256u;
    h->v2_2.v2_1.v2_0.header.ucode_size_bytes = 256u;
    h->v2_2.rlc_iram_ucode_offset_bytes = 512u;
    h->v2_2.rlc_iram_ucode_size_bytes = 256u;
    h->v2_2.rlc_dram_ucode_offset_bytes = 768u;
    h->v2_2.rlc_dram_ucode_size_bytes = 256u;
    CHECK(bc250_rlc_v2_enumerate(buf, 1536u, parts, BC250_RLC_V2_MAX_PARTS, &count) == 0);
    CHECK(count == 3u &&
          parts[0].type == GFX_FW_TYPE_RLC_IRAM &&
          parts[1].type == GFX_FW_TYPE_RLC_DRAM_BOOT &&
          parts[2].type == GFX_FW_TYPE_RLC_G);
    /* v2.2 truncated header (< 172 B) refused. */
    h->v2_2.v2_1.v2_0.header.header_size_bytes = sizeof(struct rlc_firmware_header_v2_1);
    CHECK(bc250_rlc_v2_enumerate(buf, 1536u, parts, BC250_RLC_V2_MAX_PARTS, &count) == -EINVAL && count == 0u);

    /* v2.3 Phoenix-style 6 parts (CNTL/GPM/SRM + IRAM + DRAM + RLC_G last, rlcp/rlcv = 0). */
    memset(buf, 0, sizeof(buf));
    h->v2_2.v2_1.v2_0.header.size_bytes = 2048u;
    h->v2_2.v2_1.v2_0.header.header_size_bytes = sizeof(struct rlc_firmware_header_v2_3);
    h->v2_2.v2_1.v2_0.header.header_version_major = 2u;
    h->v2_2.v2_1.v2_0.header.header_version_minor = 3u;
    h->v2_2.v2_1.v2_0.header.ucode_array_offset_bytes = 256u;
    h->v2_2.v2_1.v2_0.header.ucode_size_bytes = 256u;
    h->v2_2.v2_1.save_restore_list_cntl_offset_bytes = 512u;
    h->v2_2.v2_1.save_restore_list_cntl_size_bytes = 128u;
    h->v2_2.v2_1.save_restore_list_gpm_offset_bytes = 640u;
    h->v2_2.v2_1.save_restore_list_gpm_size_bytes = 128u;
    h->v2_2.v2_1.save_restore_list_srm_offset_bytes = 768u;
    h->v2_2.v2_1.save_restore_list_srm_size_bytes = 128u;
    h->v2_2.rlc_iram_ucode_offset_bytes = 1024u;
    h->v2_2.rlc_iram_ucode_size_bytes = 256u;
    h->v2_2.rlc_dram_ucode_offset_bytes = 1280u;
    h->v2_2.rlc_dram_ucode_size_bytes = 256u;
    CHECK(bc250_rlc_v2_enumerate(buf, 2048u, parts, BC250_RLC_V2_MAX_PARTS, &count) == 0);
    CHECK(count == 6u &&
          parts[0].type == GFX_FW_TYPE_RLC_RESTORE_LIST_SRM_CNTL &&
          parts[1].type == GFX_FW_TYPE_RLC_RESTORE_LIST_GPM_MEM &&
          parts[2].type == GFX_FW_TYPE_RLC_RESTORE_LIST_SRM_MEM &&
          parts[3].type == GFX_FW_TYPE_RLC_IRAM &&
          parts[4].type == GFX_FW_TYPE_RLC_DRAM_BOOT &&
          parts[5].type == GFX_FW_TYPE_RLC_G);

    /* v2.3 full 8 parts (+ RLC_P and RLC_V before RLC_G last). */
    h->rlcp_ucode_offset_bytes = 1536u; h->rlcp_ucode_size_bytes = 256u;
    h->rlcv_ucode_offset_bytes = 1792u; h->rlcv_ucode_size_bytes = 256u;
    CHECK(bc250_rlc_v2_enumerate(buf, 2048u, parts, BC250_RLC_V2_MAX_PARTS, &count) == 0);
    CHECK(count == 8u &&
          parts[5].type == GFX_FW_TYPE_RLC_P &&
          parts[6].type == GFX_FW_TYPE_RLC_V &&
          parts[7].type == GFX_FW_TYPE_RLC_G);

    /* Capacity too small (7 and 0) -> refused. */
    CHECK(bc250_rlc_v2_enumerate(buf, 2048u, parts, 7u, &count) == -EINVAL && count == 0u);
    CHECK(bc250_rlc_v2_enumerate(buf, 2048u, parts, 0u, &count) == -EINVAL && count == 0u);

    /* size_bytes != file_size refused. */
    CHECK(bc250_rlc_v2_enumerate(buf, 2044u, parts, BC250_RLC_V2_MAX_PARTS, &count) == -EINVAL && count == 0u);

    /* Missing required RLC_G (ucode_size_bytes == 0) refused. */
    h->v2_2.v2_1.v2_0.header.ucode_size_bytes = 0u;
    CHECK(bc250_rlc_v2_enumerate(buf, 2048u, parts, BC250_RLC_V2_MAX_PARTS, &count) == -EINVAL && count == 0u);
    h->v2_2.v2_1.v2_0.header.ucode_size_bytes = 256u;

    /* v2.4 refused */
    h->v2_2.v2_1.v2_0.header.header_version_minor = 4u;
    CHECK(bc250_rlc_v2_enumerate(buf, 2048u, parts, BC250_RLC_V2_MAX_PARTS, &count) == -EINVAL && count == 0u);
    h->v2_2.v2_1.v2_0.header.header_version_minor = 3u;

    /* Truncated header_size_bytes (< 204 for v2.3) refused */
    h->v2_2.v2_1.v2_0.header.header_size_bytes = sizeof(struct rlc_firmware_header_v2_2);
    CHECK(bc250_rlc_v2_enumerate(buf, 2048u, parts, BC250_RLC_V2_MAX_PARTS, &count) == -EINVAL && count == 0u);
    h->v2_2.v2_1.v2_0.header.header_size_bytes = sizeof(struct rlc_firmware_header_v2_3);

    /* Part overlapping header refused */
    h->rlcv_ucode_offset_bytes = 100u;
    CHECK(bc250_rlc_v2_enumerate(buf, 2048u, parts, BC250_RLC_V2_MAX_PARTS, &count) == -EINVAL && count == 0u);

    /* Part past EOF + u32 wraparound refused */
    h->rlcv_ucode_offset_bytes = 1792u; h->rlcv_ucode_size_bytes = 257u;
    CHECK(bc250_rlc_v2_enumerate(buf, 2048u, parts, BC250_RLC_V2_MAX_PARTS, &count) == -EINVAL && count == 0u);
    h->rlcv_ucode_offset_bytes = 0xFFFFFFF0u; h->rlcv_ucode_size_bytes = 0x100u;
    CHECK(bc250_rlc_v2_enumerate(buf, 2048u, parts, BC250_RLC_V2_MAX_PARTS, &count) == -EINVAL && count == 0u);

    /* Null arguments refused */
    CHECK(bc250_rlc_v2_enumerate(NULL, 2048u, parts, 8u, &count) == -EINVAL && count == 0u);
    CHECK(bc250_rlc_v2_enumerate(buf, 2048u, NULL, 8u, &count) == -EINVAL && count == 0u);
    CHECK(bc250_rlc_v2_enumerate(buf, 2048u, parts, 8u, NULL) == -EINVAL);
}

/* ---- 4. Checked PSP staging arithmetic tests ------------------------------------------------------------------- */
static void TestStagingBytes(void)
{
    /* Measured Phoenix firmware sets: core 1,662,976 B, +DMCUB 2,015,232 B, +VCN 2,412,544 B (> 2 MiB). */
    static const u32 coreParts[] = { 1662976u };
    static const u32 dmcubParts[] = { 1662976u, 352256u };
    static const u32 vcnParts[] = { 1662976u, 352256u, 397312u };
    static const u32 unaligned[] = { 1u, 4096u, 4097u };
    static const u32 maxSection[] = { 0xFFFFF000u };
    static const u32 big64[] = { 0x40000000u, 0x40000000u, 0x40000000u, 0x40000000u, 0x40000000u };
    static const u32 zeroPart[] = { 4096u, 0u };
    static const u32 roundOverflow[] = { 0xFFFFF001u };
    u64 total = 999ull;

    CHECK(bc250_psp_staging_bytes(coreParts, RTL_NUMBER_OF(coreParts), &total) == 0 && total == 1662976ull);
    CHECK(bc250_psp_staging_bytes(dmcubParts, RTL_NUMBER_OF(dmcubParts), &total) == 0 && total == 2015232ull);
    CHECK(bc250_psp_staging_bytes(vcnParts, RTL_NUMBER_OF(vcnParts), &total) == 0 && total == 2412544ull && total > 0x200000ull);
    CHECK(bc250_psp_staging_bytes(unaligned, RTL_NUMBER_OF(unaligned), &total) == 0 && total == 16384ull);
    CHECK(bc250_psp_staging_bytes(maxSection, RTL_NUMBER_OF(maxSection), &total) == 0 && total == 0xFFFFF000ull);
    CHECK(bc250_psp_staging_bytes(big64, RTL_NUMBER_OF(big64), &total) == 0 && total == 0x140000000ull);
    CHECK(bc250_psp_staging_bytes(NULL, 0u, &total) == 0 && total == 0ull);

    /* Invalid / overflow inputs fail closed with total == 0. */
    CHECK(bc250_psp_staging_bytes(zeroPart, RTL_NUMBER_OF(zeroPart), &total) == -EINVAL && total == 0ull);
    CHECK(bc250_psp_staging_bytes(roundOverflow, RTL_NUMBER_OF(roundOverflow), &total) == -EINVAL && total == 0ull);
    CHECK(bc250_psp_staging_bytes(NULL, 1u, &total) == -EINVAL && total == 0ull);
    CHECK(bc250_psp_staging_bytes(coreParts, 1u, NULL) == -EINVAL);
}

/* ---- 5. PSP >16 internal command list & 16-slot escape mirror -------------------------------------------------- */
static void TestPspOver16Commands(void)
{
    struct {
        BC250_ESCAPE_PSP Escape;
        ULONGLONG Canary;
    } box;
    BC250_ESCAPE_PSP_COMMAND internal[32];
    SYNTH_PSP_FILES files;
    static UCHAR staging[SYNTH_FW_COUNT * PAGE_SIZE];
    ULONG count = 0, i;

    memset(&box, 0, sizeof(box));
    box.Canary = 0xCAFEBABEDEADBEEFull;
    box.Escape.TmrMc = 0xF5FF800000ull;
    box.Escape.StagingMc = 0xF5FFC00000ull;
    memset(internal, 0, sizeof(internal));
    memset(&files, 0, sizeof(files));
    for (i = 0; i < SYNTH_FW_COUNT; i++) {
        memset(synthBlobs[i], (int)(0x30u + i), sizeof(synthBlobs[i]));
        files.Data[i] = synthBlobs[i];
        files.Size[i] = sizeof(synthBlobs[i]);
    }

    synthSizeOverride = 0;
    CHECK(LayOut(&files, &box.Escape, internal, RTL_NUMBER_OF(internal), &count, staging, sizeof(staging)) == STATUS_SUCCESS);
    CHECK(count == SYNTH_FW_COUNT + 1u && box.Escape.CommandCount == SYNTH_FW_COUNT + 1u);
    CHECK(box.Escape.StagingUsed == SYNTH_FW_COUNT * PAGE_SIZE);
    CHECK(box.Canary == 0xCAFEBABEDEADBEEFull);
    CHECK(internal[0].CommandId == GFX_CMD_ID_SETUP_TMR && box.Escape.Commands[0].CommandId == GFX_CMD_ID_SETUP_TMR);
    for (i = 1u; i <= SYNTH_FW_COUNT; i++) {
        CHECK(internal[i].CommandId == GFX_CMD_ID_LOAD_IP_FW);
        CHECK(internal[i].McAddress == box.Escape.StagingMc + (ULONGLONG)(i - 1u) * PAGE_SIZE);
        if (i < BC250_PSP_MAX_COMMANDS) {
            CHECK(memcmp(&box.Escape.Commands[i], &internal[i], sizeof(internal[i])) == 0);
        }
    }

    /* Staging buffer too small -> STATUS_BUFFER_OVERFLOW. */
    CHECK(LayOut(&files, &box.Escape, internal, RTL_NUMBER_OF(internal), &count, NULL, (SYNTH_FW_COUNT - 1u) * PAGE_SIZE) == STATUS_BUFFER_OVERFLOW);
    /* Internal array too small -> STATUS_BUFFER_OVERFLOW. */
    CHECK(LayOut(&files, &box.Escape, internal, 16u, &count, NULL, sizeof(staging)) == STATUS_BUFFER_OVERFLOW);
    /* 32-bit page-align overflow size -> STATUS_BUFFER_OVERFLOW. */
    synthSizeOverride = 0xFFFFF001u;
    CHECK(LayOut(&files, &box.Escape, internal, RTL_NUMBER_OF(internal), &count, NULL, 0x200000ul) == STATUS_BUFFER_OVERFLOW);
    synthSizeOverride = 0;
}

/* ---- 6. KMD GFX-family submit guard tests (helper + spliced wddm.c call sites) -------------------------------- */
static void TestSubmitGuard(void)
{
    BC250_MOCK_PROFILE gc1013 = { BC250_IP_VERSION(10, 1, 3) };
    BC250_MOCK_PROFILE gc1101 = { BC250_IP_VERSION(11, 0, 1) };
    BC250_MOCK_PROFILE gcZero = { 0u };
    BC250_DEVICE d10 = { 0 }, d11 = { 0 }, d0 = { 0 }, dNull = { 0 };
    d10.Profile = &gc1013;
    d11.Profile = &gc1101;
    d0.Profile = &gcZero;

    CHECK(Bc250UmdSubmitFamilySupported(BC250_IP_VERSION(10, 1, 3)) == 1);
    CHECK(Bc250UmdSubmitFamilySupported(BC250_IP_VERSION(11, 0, 1)) == 0); /* Phoenix / Legion Go */
    CHECK(Bc250UmdSubmitFamilySupported(BC250_IP_VERSION(11, 0, 0)) == 0);
    CHECK(Bc250UmdSubmitFamilySupported(BC250_IP_VERSION(12, 0, 0)) == 0);
    CHECK(Bc250UmdSubmitFamilySupported(0u) == 0);

    CHECK(Bc250UmdContextAdmitted(BC250_IP_VERSION(10, 1, 3), 1) == 1);
    CHECK(Bc250UmdContextAdmitted(BC250_IP_VERSION(10, 1, 3), 0) == 1);
    CHECK(Bc250UmdContextAdmitted(BC250_IP_VERSION(11, 0, 1), 1) == 0);
    CHECK(Bc250UmdContextAdmitted(BC250_IP_VERSION(11, 0, 1), 0) == 1);
    CHECK(Bc250UmdContextAdmitted(0u, 1) == 0);

    /* Spliced real wddm.c CreateContext and SubmitUmdImpl guards. */
    CHECK(ProductionCreateContextGuard(&d10, 0u) == STATUS_SUCCESS);
    CHECK(ProductionCreateContextGuard(&d11, 0u) == STATUS_INVALID_PARAMETER);
    CHECK(ProductionCreateContextGuard(&d0, 0u) == STATUS_INVALID_PARAMETER);
    CHECK(ProductionCreateContextGuard(&dNull, 0u) == STATUS_INVALID_PARAMETER);

    CHECK(ProductionSubmitUmdGuard(&d10, 1u) == STATUS_SUCCESS);
    CHECK(ProductionSubmitUmdGuard(&d11, 2u) == STATUS_INVALID_PARAMETER);
    CHECK(ProductionSubmitUmdGuard(&d0, 3u) == STATUS_INVALID_PARAMETER);
    CHECK(ProductionSubmitUmdGuard(&dNull, 4u) == STATUS_INVALID_PARAMETER);
    CHECK(ProductionSubmitUmdGuard(NULL, 5u) == STATUS_INVALID_PARAMETER);

    CHECK(ProductionStageCFamilyGate(&d10) == 1);
    CHECK(ProductionStageCFamilyGate(&d11) == 0);
    CHECK(ProductionStageCFamilyGate(&d0) == 0);
    CHECK(ProductionStageCFamilyGate(&dNull) == 0);
}

/* ---- 7. Hardware-format VRAM & IOMMU system_limit tests (with real bc250_pte.c round-trip) -------------------- */
/* ACTUAL_VIDMM_SYSTEM_LIMIT */
static void TestVramAndIommuLimits(void)
{
    unsigned long long len = 99ull, phys = 99ull, mc = 99ull;
    struct bc250_pte_context ctx;
    u64 pte = 0ull;

    /* Valid BC-250 8 GiB and >16 GiB (24 GiB, 64 GiB) hardware ranges. */
    CHECK(Bc250VramRangeValid(0x270ul, 0x8000ul, 0x81FFul, &len, &phys, &mc) == 1);
    CHECK(len == (8ull << 30) && phys == (0x270ull << 24) && mc == (0x8000ull << 24));
    CHECK(Bc250VramRangeValid(0x270ul, 0x8000ul, 0x85FFul, &len, &phys, &mc) == 1 && len == (24ull << 30));
    CHECK(Bc250VramRangeValid(0x270ul, 0x8000ul, 0x8FFFul, &len, &phys, &mc) == 1 && len == (64ull << 30));
    /* Exact 44-bit ceiling fits; one 16 MiB unit past 44-bit ceiling fails and zeroes outputs. */
    CHECK(Bc250VramRangeValid(0x000FFFFFul, 0x0ul, 0x0ul, &len, &phys, &mc) == 1 &&
          phys + len == BC250_VRAM_HW_ADDR_LIMIT);
    CHECK(Bc250VramRangeValid(0x000FFFFFul, 0x0ul, 0x1ul, &len, &phys, &mc) == 0 && len == 0 && phys == 0 && mc == 0);
    /* Zero offset, >24-bit offset/base/top (including bus-error 0xFFFFFFFF), inverted base/top, and 256 TiB fail closed. */
    CHECK(Bc250VramRangeValid(0ul, 0x8000ul, 0x81FFul, &len, &phys, &mc) == 0);
    CHECK(Bc250VramRangeValid(0x01000000ul, 0x8000ul, 0x81FFul, &len, &phys, &mc) == 0);
    CHECK(Bc250VramRangeValid(0x270ul, 0xFFFFFFFFul, 0xFFFFFFFFul, &len, &phys, &mc) == 0);
    CHECK(Bc250VramRangeValid(0x270ul, 0x01008000ul, 0x010081FFul, &len, &phys, &mc) == 0);
    CHECK(Bc250VramRangeValid(0x270ul, 0x81FFul, 0x8000ul, &len, &phys, &mc) == 0);
    CHECK(Bc250VramRangeValid(0x270ul, 0x0ul, 0x00FFFFFFul, &len, &phys, &mc) == 0);

    /* IOMMU system_limit switch (direct + spliced vidmm.c expression). */
    CHECK(Bc250VidMmSystemLimit(0, 16ull << 30) == (16ull << 30));
    CHECK(Bc250VidMmSystemLimit(1, 16ull << 30) == 0ull);
    CHECK(ProductionVidMmSystemLimit(0, 16ull << 30) == (16ull << 30));
    CHECK(ProductionVidMmSystemLimit(1, 16ull << 30) == 0ull);

    /* Real bc250_pte.c round-trip: a remapped IOMMU address at 512 GiB (>16 GiB CPU RAM) is refused
     * under physical mode and accepted under DMA-remapping mode, while >48-bit addresses stay refused. */
    memset(&ctx, 0, sizeof(ctx));
    ctx.units = BC250_PTE_ADDR_PAGES;
    ctx.aperture = BC250_PTE_VM;
    ctx.system_segment = 0u;
    ctx.vram_segment = 1u;
    ctx.vram_base = 0x270000000ull;
    ctx.vram_size = 8ull << 30;
    ctx.system_limit = ProductionVidMmSystemLimit(0, 16ull << 30);
    CHECK(bc250_pte_from_dxgk_level(&ctx, 0u, BC250_DXGK_PTE_VALID, (512ull << 30) >> 12, &pte) != 0);
    ctx.system_limit = ProductionVidMmSystemLimit(1, 16ull << 30);
    CHECK(bc250_pte_from_dxgk_level(&ctx, 0u, BC250_DXGK_PTE_VALID, (512ull << 30) >> 12, &pte) == 0);
    CHECK((pte & AMDGPU_PTE_ADDR_MASK) == (512ull << 30));
    /* Above 48-bit PTE physical address format: still refused even with system_limit == 0. */
    CHECK(bc250_pte_from_dxgk_level(&ctx, 0u, BC250_DXGK_PTE_VALID, (1ull << 48) >> 12, &pte) != 0);
}

/* ---- 8. UMD capability dispatch & GPU counter frequency tests ------------------------------------------------- */
static void TestUmdCapsDispatch(void)
{
    struct bc250_phoenix_caps_input phx;
    struct bc250_umd_private scratch, out;
    unsigned char raw[UMD_CAPS_BYTES], sentinel[UMD_CAPS_BYTES];

    CHECK(Bc250UmdCapsFamilyOf(BC250_IP_VERSION(10, 1, 3)) == BC250_UMD_CAPS_FAMILY_GC_10_1_3);
    CHECK(Bc250UmdCapsFamilyOf(BC250_IP_VERSION(11, 0, 1)) == BC250_UMD_CAPS_FAMILY_PHOENIX);
    CHECK(Bc250UmdCapsFamilyOf(BC250_IP_VERSION(11, 0, 4)) == BC250_UMD_CAPS_FAMILY_PHOENIX);
    /* Discrete RDNA3 GPUs (Navi 31/33/32) must not route to the Phoenix APU serializer. */
    CHECK(Bc250UmdCapsFamilyOf(BC250_IP_VERSION(11, 0, 0)) == BC250_UMD_CAPS_FAMILY_NONE);
    CHECK(Bc250UmdCapsFamilyOf(BC250_IP_VERSION(11, 0, 2)) == BC250_UMD_CAPS_FAMILY_NONE);
    CHECK(Bc250UmdCapsFamilyOf(BC250_IP_VERSION(11, 0, 3)) == BC250_UMD_CAPS_FAMILY_NONE);
    CHECK(Bc250UmdCapsFamilyOf(BC250_IP_VERSION(10, 1, 0)) == BC250_UMD_CAPS_FAMILY_NONE);
    CHECK(Bc250UmdCapsFamilyOf(BC250_IP_VERSION(11, 5, 0)) == BC250_UMD_CAPS_FAMILY_NONE);
    CHECK(Bc250UmdCapsFamilyOf(BC250_IP_VERSION(12, 0, 0)) == BC250_UMD_CAPS_FAMILY_NONE);
    CHECK(Bc250UmdCapsFamilyOf(0u) == BC250_UMD_CAPS_FAMILY_NONE);

    memset(&phx, 0, sizeof(phx));
    phx.pci_device_id = 0x15BFu;
    phx.pci_rev = 0xC1u;
    phx.external_rev = 0x01u;
    phx.gfx_ip_ver_32 = BC250_IP_VERSION(11, 0, 1);
    phx.sdma_ip_ver_32 = BC250_IP_VERSION(6, 0, 1);
    phx.num_se = 1u;
    phx.num_sa_per_se = 2u;
    phx.num_cu_per_sa = 6u;
    phx.cu_bitmap[0][0] = 0x3Fu;
    phx.cu_bitmap[0][1] = 0x3Fu;
    phx.num_rb_pipes = 4u;
    phx.enabled_rb_pipes_mask = 0xFu;
    phx.num_tcc_blocks = 4u;
    phx.gb_addr_config = 0x00000044u;
    phx.gl2c_cache_size_kb = 2048u;
    phx.vram_bytes = 4ull << 30;
    phx.gtt_bytes = 8ull << 30;
    phx.gpu_counter_freq_khz = 27000u;
    phx.min_engine_clock_khz = 800000u;
    phx.max_engine_clock_khz = 2700000u;
    phx.fw.me_version = 1u;
    phx.fw.pfp_version = 2u;
    phx.fw.mec_version = 3u;
    phx.submittable_node_mask = 0x1u;

    memset(&out, 0xA5, sizeof(out));
    CHECK(Bc250UmdCapsFillPhoenix(&phx, 2u, &scratch, &out, sizeof(out)) == BC250_PHX_CAPS_OK);
    CHECK(out.magic == BC250_UMD_PRIVATE_MAGIC && out.version == BC250_UMD_PRIVATE_VERSION);
    CHECK(out.submittable_node_mask == 0x1u && (out.flags & BC250_UMD_F_MULTI_IB_SUBMIT) != 0u);
    CHECK(out.device.gpu_counter_freq == 27000u);

    CHECK(Bc250UmdCapsFillPhoenix(&phx, 3u, &scratch, &out, sizeof(out)) == BC250_PHX_CAPS_OK);
    CHECK(out.submittable_node_mask == 0x5u && out.hw_ip[AMDGPU_HW_IP_COMPUTE].available_rings == 1u);

    /* Explicit max_submitted_ibs handling across nodeCount=2 vs nodeCount=3. */
    phx.max_submitted_ibs[AMDGPU_HW_IP_GFX] = 4u;
    phx.max_submitted_ibs[AMDGPU_HW_IP_DMA] = 4u;
    phx.max_submitted_ibs[AMDGPU_HW_IP_COMPUTE] = 0u;
    CHECK(Bc250UmdCapsFillPhoenix(&phx, 3u, &scratch, &out, sizeof(out)) == BC250_PHX_CAPS_OK);
    CHECK(out.submittable_node_mask == 0x1u && out.hw_ip[AMDGPU_HW_IP_COMPUTE].available_rings == 0u);
    phx.max_submitted_ibs[AMDGPU_HW_IP_COMPUTE] = 4u;
    CHECK(Bc250UmdCapsFillPhoenix(&phx, 3u, &scratch, &out, sizeof(out)) == BC250_PHX_CAPS_OK);
    CHECK(out.submittable_node_mask == 0x5u && out.hw_ip[AMDGPU_HW_IP_COMPUTE].available_rings == 1u);
    memset(sentinel, 0x5Au, sizeof(sentinel));
    memcpy(raw, sentinel, sizeof(raw));
    CHECK(Bc250UmdCapsFillPhoenix(&phx, 2u, &scratch, raw, sizeof(raw)) == BC250_PHX_CAPS_ERR_MAX_IBS);
    CHECK(memcmp(raw, sentinel, sizeof(raw)) == 0);
    phx.max_submitted_ibs[AMDGPU_HW_IP_GFX] = 0u;
    phx.max_submitted_ibs[AMDGPU_HW_IP_DMA] = 0u;
    phx.max_submitted_ibs[AMDGPU_HW_IP_COMPUTE] = 0u;

    /* Short buffer, NULL pointers, bad flags, and nodeCount<=2 with compute bit set leave output untouched. */
    memcpy(raw, sentinel, sizeof(raw));
    CHECK(Bc250UmdCapsFillPhoenix(&phx, 2u, &scratch, raw, UMD_CAPS_BYTES - 1u) == BC250_PHX_CAPS_ERR_NULL);
    CHECK(memcmp(raw, sentinel, sizeof(raw)) == 0);
    CHECK(Bc250UmdCapsFillPhoenix(NULL, 2u, &scratch, raw, sizeof(raw)) == BC250_PHX_CAPS_ERR_NULL);
    CHECK(memcmp(raw, sentinel, sizeof(raw)) == 0);
    CHECK(Bc250UmdCapsFillPhoenix(&phx, 2u, &scratch, NULL, sizeof(raw)) == BC250_PHX_CAPS_ERR_NULL);
    CHECK(Bc250UmdCapsFillPhoenix(&phx, 2u, NULL, raw, sizeof(raw)) == BC250_PHX_CAPS_ERR_NULL);
    CHECK(memcmp(raw, sentinel, sizeof(raw)) == 0);
    phx.flags = 0x80000000u;
    CHECK(Bc250UmdCapsFillPhoenix(&phx, 2u, &scratch, raw, sizeof(raw)) == BC250_PHX_CAPS_ERR_FLAGS);
    CHECK(memcmp(raw, sentinel, sizeof(raw)) == 0);
    phx.flags = 0u;
    phx.submittable_node_mask = 0x5u;
    CHECK(Bc250UmdCapsFillPhoenix(&phx, 2u, &scratch, raw, sizeof(raw)) == BC250_PHX_CAPS_ERR_NODE_MASK);
    CHECK(memcmp(raw, sentinel, sizeof(raw)) == 0);

    /* Per-device GPU counter frequency dispatch. */
    CHECK(UmdCapsDeviceGpuCounterHz(0u) == 100000000ull);
    CHECK(UmdCapsDeviceGpuCounterHz(27000u) == 27000000ull);
    CHECK(Bc250DeviceGpuCounterHz(BC250_IP_VERSION(10, 1, 3), 0, 0u) == 100000000ull);
    CHECK(Bc250DeviceGpuCounterHz(BC250_IP_VERSION(11, 0, 1), 1, 27000u) == 27000000ull);
    CHECK(Bc250DeviceGpuCounterHz(BC250_IP_VERSION(11, 0, 1), 0, 27000u) == 100000000ull);
    CHECK(Bc250DeviceGpuCounterHz(0u, 1, 27000u) == 100000000ull);
}

int main(void)
{
    TestBar5();
    TestBar2();
    TestRlcV2();
    TestStagingBytes();
    TestPspOver16Commands();
    TestSubmitGuard();
    TestVramAndIommuLimits();
    TestUmdCapsDispatch();
    printf("%s hw_limits_test: %u checks, %u failures\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
