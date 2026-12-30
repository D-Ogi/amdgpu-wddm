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
#include "device_profile.h"
#include "display_backend.h"
#include "gpu_clock.h"
#include "memory_limits.h"
#include "paging_aperture_state.h"
#include "umd_submit_guard.h"
#include "umd_caps_dispatch.h"
#include "adapter_reset.h"
#include "ih_fault.h"
#include "opm_policy.h"
#include "submit_watchdog.h"
typedef struct { const char* Name; unsigned long Offset; } BC250_DCN_REG_INFO;
#define BC250_REGS_WITH_TABLES
#include "regs.generated.h"

/* Verify verbatim Linux v7.3 RLC firmware header sizes. */
C_ASSERT(sizeof(struct common_firmware_header) == 32);
C_ASSERT(sizeof(struct rlc_firmware_header_v2_0) == 104);
C_ASSERT(sizeof(struct rlc_firmware_header_v2_1) == 156);
C_ASSERT(sizeof(struct rlc_firmware_header_v2_2) == 172);
C_ASSERT(sizeof(struct rlc_firmware_header_v2_3) == 204);

typedef LONG NTSTATUS;
typedef LARGE_INTEGER PHYSICAL_ADDRESS;
#define PAGE_SIZE 4096u
static PHYSICAL_ADDRESS MmGetPhysicalAddress(void* p) { PHYSICAL_ADDRESS a; a.QuadPart = (LONGLONG)(uintptr_t)p; return a; }
#include "bc250_dma.h"
#define NT_SUCCESS(s) ((s) >= 0)
#define STATUS_SUCCESS 0L
#define STATUS_UNSUCCESSFUL ((NTSTATUS)0xC0000001L)
#undef STATUS_INVALID_PARAMETER
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)
#define STATUS_BUFFER_OVERFLOW ((NTSTATUS)0x80000005L)
#define STATUS_DEVICE_DATA_ERROR ((NTSTATUS)0xC000009CL)
#define STATUS_INVALID_IMAGE_FORMAT ((NTSTATUS)0xC000007BL)
#define STATUS_DEVICE_CONFIGURATION_ERROR ((NTSTATUS)0xC0000182L)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BBL)
#define STATUS_BUFFER_TOO_SMALL ((NTSTATUS)0xC0000023L)
#define STATUS_DEVICE_NOT_READY ((NTSTATUS)0xC00000A3L)
#define STATUS_ACCESS_DENIED ((NTSTATUS)0xC0000022L)
#define DXGK_WHICHSPACE_CONFIG 0u
#define PCI_BAR0_OFFSET 0x10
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

typedef struct _BC250_CONNECTOR {
    volatile LONG Running, Enabled, Suspended;
    volatile LONG Refusals, Interrupts, Generation, Pending, RxInterrupts, RxPending;
    struct { unsigned Events; } Hpd;
} BC250_CONNECTOR;

typedef struct _BC250_OPM {
    int Lock;
    ULONG Logged;
    OPM_OUTPUTS Outputs;
} BC250_OPM;

typedef struct _BC250_DEVICE {
    struct {
        HANDLE DeviceHandle;
        NTSTATUS (*DxgkCbReadDeviceSpace)(HANDLE, ULONG, PVOID, ULONG, ULONG, PULONG);
        BOOLEAN (*DxgkCbQueueDpc)(HANDLE);
    } Dxgk;
    struct { PCM_RESOURCE_LIST TranslatedResourceList; } DeviceInfo;
    const BC250_DEVICE_PROFILE* Profile;
    BC250_DISPLAY_BACKEND DisplayBackend;
    const BC250_DCN_CAPS* DcnCaps;
    BC250_CONNECTOR Connector;
    BC250_OPM Opm;
    BOOLEAN FullWddm, Started, SourceVisible, ModeActive, PresentSeen;
    void* Framebuffer;
    struct { ULONG Width, Height, Pitch; } Post;
    volatile LONG DisplayOnlyPresents;
    volatile ULONG* Mmio;
    ULONG MmioLength;
    BOOLEAN MmioWriteEnabled;
    BOOLEAN MmioGartEnabled;
    BOOLEAN MmioPspEnabled;
    BOOLEAN MmioGfxEnabled;
    BOOLEAN MmioIhEnabled;
    BOOLEAN DcnWriteEnabled;
    ULONG GpuCounterFreqKhz;
    BC250_CLOCK_TSC_DESC ClockTsc;
    volatile LONG CalibrateFallbackLogged;
    void* Wddm;
    void* VidMm;
    PAGING_APERTURE WddmAperture;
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
    BC250_DEVICE_PROFILE gc1013 = { 0 };
    BC250_DEVICE_PROFILE gc1101 = { 0 };
    BC250_DEVICE_PROFILE gc1100 = { 0 };
    BC250_DEVICE_PROFILE gcZero = { 0 };
    BC250_DEVICE d10 = { 0 }, d11 = { 0 }, d1100 = { 0 }, d0 = { 0 }, dNull = { 0 };
    gc1013.GcVersion = BC250_IP_VERSION(10, 1, 3);
    gc1101.GcVersion = BC250_IP_VERSION(11, 0, 1);
    gc1100.GcVersion = BC250_IP_VERSION(11, 0, 0);
    d10.Profile = &gc1013;
    d11.Profile = &gc1101;
    d1100.Profile = &gc1100;
    d0.Profile = &gcZero;

    CHECK(Bc250UmdSubmitFamilySupported(BC250_IP_VERSION(10, 1, 3)) == 1);
    CHECK(Bc250UmdSubmitFamilySupported(BC250_IP_VERSION(11, 0, 1)) == 1);
    CHECK(Bc250UmdSubmitFamilySupported(BC250_IP_VERSION(11, 0, 0)) == 0);
    CHECK(Bc250UmdSubmitFamilySupported(BC250_IP_VERSION(12, 0, 0)) == 0);
    CHECK(Bc250UmdSubmitFamilySupported(0u) == 0);

    CHECK(Bc250UmdContextAdmitted(BC250_IP_VERSION(10, 1, 3), 1) == 1);
    CHECK(Bc250UmdContextAdmitted(BC250_IP_VERSION(10, 1, 3), 0) == 1);
    CHECK(Bc250UmdContextAdmitted(BC250_IP_VERSION(11, 0, 1), 1) == 1);
    CHECK(Bc250UmdContextAdmitted(BC250_IP_VERSION(11, 0, 1), 0) == 1);
    CHECK(Bc250UmdContextAdmitted(BC250_IP_VERSION(11, 0, 0), 1) == 0);
    CHECK(Bc250UmdContextAdmitted(BC250_IP_VERSION(11, 0, 0), 0) == 1);
    CHECK(Bc250UmdContextAdmitted(0u, 1) == 0);

    /* Spliced real wddm.c CreateContext and SubmitUmdImpl guards. */
    CHECK(ProductionCreateContextGuard(&d10, 0u) == STATUS_SUCCESS);
    CHECK(ProductionCreateContextGuard(&d11, 0u) == STATUS_SUCCESS);
    CHECK(ProductionCreateContextGuard(&d1100, 0u) == STATUS_INVALID_PARAMETER);
    CHECK(ProductionCreateContextGuard(&d0, 0u) == STATUS_INVALID_PARAMETER);
    CHECK(ProductionCreateContextGuard(&dNull, 0u) == STATUS_INVALID_PARAMETER);

    CHECK(ProductionSubmitUmdGuard(&d10, 1u) == STATUS_SUCCESS);
    CHECK(ProductionSubmitUmdGuard(&d11, 1u) == STATUS_SUCCESS);
    CHECK(ProductionSubmitUmdGuard(&d1100, 2u) == STATUS_INVALID_PARAMETER);
    CHECK(ProductionSubmitUmdGuard(&d0, 3u) == STATUS_INVALID_PARAMETER);
    CHECK(ProductionSubmitUmdGuard(&dNull, 4u) == STATUS_INVALID_PARAMETER);
    CHECK(ProductionSubmitUmdGuard(NULL, 5u) == STATUS_INVALID_PARAMETER);

    CHECK(ProductionStageCFamilyGate(&d10) == 1);
    CHECK(ProductionStageCFamilyGate(&d11) == 0);
    CHECK(ProductionStageCFamilyGate(&d1100) == 0);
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

    /* IOMMU system_limit + dma_remapped + dma_addr_bits switch (direct + spliced vidmm.c lines). */
    CHECK(Bc250VidMmSystemLimit(0, 16ull << 30) == (16ull << 30));
    CHECK(Bc250VidMmSystemLimit(1, 16ull << 30) == 0ull);
    CHECK(Bc250DmaAddressMask(44u) == 0x00000FFFFFFFFFFFull);
    CHECK(Bc250DmaAddressMask(48u) == 0x0000FFFFFFFFFFFFull);
    CHECK(Bc250DmaAddressMask(0u) == 0x0000FFFFFFFFFFFFull);
    CHECK(Bc250DmaAddressMask(64u) == 0x0000FFFFFFFFFFFFull);
    /* Fail narrow for invalid small nonzero widths (1..15) matching Bc250DeviceProfileDmaAddressBits. */
    CHECK(Bc250DmaAddressMask(1u) == 0xFFFFull);
    CHECK(Bc250DmaAddressMask(8u) == 0xFFFFull);
    CHECK(Bc250DmaAddressMask(15u) == 0xFFFFull);
    CHECK(Bc250DmaAddressMask(16u) == 0xFFFFull);
    CHECK(Bc250NativeVirtualAllowed(0) == 1 && Bc250NativeVirtualAllowed(1) == 0);
    CHECK(Bc250PhysicalTransferAllowed(0, 0u, 1u) == 1 && Bc250PhysicalTransferAllowed(0, 1u, 0u) == 1);
    CHECK(Bc250PhysicalTransferAllowed(1, 0u, 1u) == 0 && Bc250PhysicalTransferAllowed(1, 1u, 0u) == 0);
    CHECK(Bc250PhysicalTransferAllowed(1, 0u, 0u) == 0 && Bc250PhysicalTransferAllowed(1, 1u, 1u) == 1);
    {
        unsigned idx0 = 0u, idx1 = 1u;
        CHECK(Bc250AdapterIndexInputValid(NULL, 0u) == 1);
        CHECK(Bc250AdapterIndexInputValid(&idx0, sizeof(idx0)) == 1);
        CHECK(Bc250AdapterIndexInputValid(&idx1, sizeof(idx1)) == 0);
        CHECK(Bc250AdapterIndexInputValid(NULL, sizeof(idx0)) == 0);
        CHECK(Bc250AdapterIndexInputValid(&idx0, 2u) == 0);
    }
    {
        BC250_IOMMU_CAPS_POLICY pol;
        /* Unimplemented ExclusiveAccess or lower WDDM level (< 2.4) keeps all IOMMU bits 0. */
        Bc250ResolveIommuCapsPolicy(1, 0x2900u, 0, 0, &pol);
        CHECK(pol.IommuIsolationSupported == 0u && pol.DmaRemappingSupported == 0u && pol.MapAperture2Supported == 0u);
        Bc250ResolveIommuCapsPolicy(1, 0x2900u, 0, 1, &pol);
        CHECK(pol.IommuIsolationSupported == 0u && pol.DmaRemappingSupported == 0u && pol.MapAperture2Supported == 0u);
        Bc250ResolveIommuCapsPolicy(1, 0x2100u, 1, 1, &pol);
        CHECK(pol.IommuIsolationSupported == 0u && pol.DmaRemappingSupported == 0u && pol.MapAperture2Supported == 0u);
        /* WDDM 2.4 with ExclusiveAccess: isolation only, never MapAperture2 (WDDM 2.9+). */
        Bc250ResolveIommuCapsPolicy(1, 0x2400u, 1, 1, &pol);
        CHECK(pol.IommuIsolationSupported == 1u && pol.DmaRemappingSupported == 0u && pol.MapAperture2Supported == 0u);
        /* WDDM 2.9 with ExclusiveAccess but without MapAperture2: isolation only. */
        Bc250ResolveIommuCapsPolicy(1, 0x2900u, 1, 0, &pol);
        CHECK(pol.IommuIsolationSupported == 1u && pol.DmaRemappingSupported == 0u && pol.MapAperture2Supported == 0u);
        /* WDDM 2.9 with both DDIs ready: full IOMMU DMA remapping + MapAperture2. */
        Bc250ResolveIommuCapsPolicy(1, 0x2900u, 1, 1, &pol);
        CHECK(pol.IommuIsolationSupported == 1u && pol.DmaRemappingSupported == 1u && pol.MapAperture2Supported == 1u);
        /* Non-capable adapter (BC-250): always 0 even when DDIs are ready. */
        Bc250ResolveIommuCapsPolicy(0, 0x2900u, 1, 1, &pol);
        CHECK(pol.IommuIsolationSupported == 0u && pol.DmaRemappingSupported == 0u && pol.MapAperture2Supported == 0u);
    }
    {
        BC250_DEVICE_PROFILE p44, pDefault, pLow, pHigh;
        memset(&p44, 0, sizeof(p44)); p44.DmaAddressBits = 44u; p44.DmaRemappingCapable = 1u;
        memset(&pDefault, 0, sizeof(pDefault));
        memset(&pLow, 0, sizeof(pLow)); pLow.DmaAddressBits = 8u;
        memset(&pHigh, 0, sizeof(pHigh)); pHigh.DmaAddressBits = 52u;
        CHECK(Bc250DeviceProfileDmaAddressBits(NULL) == 48u);
        CHECK(Bc250DeviceProfileDmaAddressBits(&pDefault) == 48u);
        CHECK(Bc250DeviceProfileDmaAddressBits(&p44) == 44u);
        CHECK(Bc250DeviceProfileDmaAddressBits(&pLow) == 16u);
        CHECK(Bc250DeviceProfileDmaAddressBits(&pHigh) == 48u);
        CHECK(Bc250DeviceProfileDmaRemappingCapable(NULL) == 0);
        CHECK(Bc250DeviceProfileDmaRemappingCapable(&pDefault) == 0);
        CHECK(Bc250DeviceProfileDmaRemappingCapable(&p44) == 1);

        CHECK(ProductionVidMmSystemLimit(0, 16ull << 30) == (16ull << 30));
        CHECK(ProductionVidMmSystemLimit(1, 16ull << 30) == 0ull);
        memset(&ctx, 0, sizeof(ctx));
        ProductionVidMmConfigurePte(0, &pDefault, 16ull << 30, &ctx);
        CHECK(ctx.dma_remapped == 0u && ctx.dma_addr_bits == 0u && ctx.system_limit == (16ull << 30));
        ProductionVidMmConfigurePte(1, &p44, 16ull << 30, &ctx);
        CHECK(ctx.dma_remapped == 1u && ctx.dma_addr_bits == 44u && ctx.system_limit == 0ull);
        /* Raw invalid profile width passes straight into dma_addr_bits so bc250_pte_address fails closed. */
        ProductionVidMmConfigurePte(0, &pHigh, 16ull << 30, &ctx);
        CHECK(ctx.dma_addr_bits == 52u);

        /* Real bc250_pte.c round-trip: physical legacy (48-bit, 16 GiB RAM limit),
         * direct dma_remapped=1 with nonzero system_limit (proving !ctx->dma_remapped skips CPU RAM cap),
         * remapped 44-bit IOVA (> 16 GiB RAM accepted up to 16 TiB, >= 16 TiB refused),
         * non-remapped 44-bit GMC width, 64 KiB boundary straddle, and out-of-range bits. */
        memset(&ctx, 0, sizeof(ctx));
        ctx.units = BC250_PTE_ADDR_PAGES;
        ctx.aperture = BC250_PTE_VM;
        ctx.system_segment = 0u;
        ctx.vram_segment = 1u;
        ctx.vram_base = 0x270000000ull;
        ctx.vram_size = 8ull << 30;
        ctx.system_64k = 1u;

        /* BC-250 legacy physical mode: 512 GiB refused, < 16 GiB accepted. */
        ProductionVidMmConfigurePte(0, &pDefault, 16ull << 30, &ctx);
        CHECK(bc250_pte_from_dxgk_level(&ctx, 0u, BC250_DXGK_PTE_VALID, (512ull << 30) >> 12, &pte) != 0);
        CHECK(bc250_pte_from_dxgk_level(&ctx, 0u, BC250_DXGK_PTE_VALID, (4ull << 30) >> 12, &pte) == 0);
        CHECK((pte & AMDGPU_PTE_ADDR_MASK) == (4ull << 30));

        /* Direct bc250_pte.c check: dma_remapped == 1 skips nonzero system_limit while keeping 44-bit ceiling. */
        ctx.dma_remapped = 1u;
        ctx.dma_addr_bits = 44u;
        ctx.system_limit = 16ull << 30;
        CHECK(bc250_pte_from_dxgk_level(&ctx, 0u, BC250_DXGK_PTE_VALID, (512ull << 30) >> 12, &pte) == 0);
        CHECK((pte & AMDGPU_PTE_ADDR_MASK) == (512ull << 30));
        CHECK(bc250_pte_from_dxgk_level(&ctx, 0u, BC250_DXGK_PTE_VALID, (1ull << 44) >> 12, &pte) != 0);

        /* Phoenix 44-bit DMA-remapped mode: 512 GiB and top 44-bit page accepted, 1ULL<<44 refused. */
        ProductionVidMmConfigurePte(1, &p44, 16ull << 30, &ctx);
        CHECK(bc250_pte_from_dxgk_level(&ctx, 0u, BC250_DXGK_PTE_VALID, (512ull << 30) >> 12, &pte) == 0);
        CHECK((pte & AMDGPU_PTE_ADDR_MASK) == (512ull << 30));
        CHECK(bc250_pte_from_dxgk_level(&ctx, 0u, BC250_DXGK_PTE_VALID, ((1ull << 44) - 4096ull) >> 12, &pte) == 0);
        CHECK((pte & AMDGPU_PTE_ADDR_MASK) == ((1ull << 44) - 4096ull));
        CHECK(bc250_pte_from_dxgk_level(&ctx, 0u, BC250_DXGK_PTE_VALID, (1ull << 44) >> 12, &pte) != 0 && pte == 0ull);
        /* System-memory directory PDE obeys 44-bit limit too. */
        CHECK(bc250_pte_from_dxgk_level(&ctx, 1u, BC250_DXGK_PTE_VALID, ((1ull << 44) - 4096ull) >> 12, &pte) == 0);
        CHECK(bc250_pte_from_dxgk_level(&ctx, 1u, BC250_DXGK_PTE_VALID, (1ull << 44) >> 12, &pte) != 0 && pte == 0ull);
        /* 64 KiB host page fits at (1<<44)-65536 and fails cleanly if straddling (1<<44). */
        {
            u64 out64[BC250_PTE_64K_SLOTS];
            u32 frag = 0u;
            CHECK(bc250_pte_from_dxgk_64k(&ctx, BC250_DXGK_PTE_VALID, ((1ull << 44) - 65536ull) >> 12, out64, &frag) == 0);
            CHECK(frag == BC250_PTE_LARGE_PAGE_FRAG);
            CHECK(bc250_pte_from_dxgk_64k(&ctx, BC250_DXGK_PTE_VALID, ((1ull << 44) - 4096ull) >> 12, out64, &frag) != 0);
            CHECK(out64[0] == 0ull && out64[BC250_PTE_64K_SLOTS - 1u] == 0ull);
        }
        /* VRAM segment entries remain unaffected by 44-bit remapped system mode. */
        CHECK(bc250_pte_from_dxgk_level(&ctx, 0u, BC250_DXGK_PTE_VALID | (1ull << BC250_DXGK_PTE_SEGMENT_SHIFT), 0x10ull, &pte) == 0);
        CHECK((pte & AMDGPU_PTE_ADDR_MASK) == 0x270010000ull);

        /* Non-remapped 44-bit GMC width still caps host addresses at < 1ULL<<44 even if system_limit == 0. */
        ProductionVidMmConfigurePte(0, &p44, 0ull, &ctx);
        CHECK(ctx.dma_remapped == 0u && ctx.dma_addr_bits == 44u && ctx.system_limit == 0ull);
        CHECK(bc250_pte_from_dxgk_level(&ctx, 0u, BC250_DXGK_PTE_VALID, ((1ull << 44) - 4096ull) >> 12, &pte) == 0);
        CHECK(bc250_pte_from_dxgk_level(&ctx, 0u, BC250_DXGK_PTE_VALID, (1ull << 44) >> 12, &pte) != 0);

        /* Invalid dma_addr_bits (<16 or >48, including raw misconfigured profile) fail closed. */
        ctx.dma_remapped = 1u;
        ctx.dma_addr_bits = 15u;
        CHECK(bc250_pte_from_dxgk_level(&ctx, 0u, BC250_DXGK_PTE_VALID, 1ull, &pte) != 0);
        ctx.dma_addr_bits = 49u;
        CHECK(bc250_pte_from_dxgk_level(&ctx, 0u, BC250_DXGK_PTE_VALID, 1ull, &pte) != 0);
        ctx.dma_addr_bits = 64u;
        CHECK(bc250_pte_from_dxgk_level(&ctx, 0u, BC250_DXGK_PTE_VALID, 1ull, &pte) != 0);
        ProductionVidMmConfigurePte(1, &pLow, 16ull << 30, &ctx);
        CHECK(bc250_pte_from_dxgk_level(&ctx, 0u, BC250_DXGK_PTE_VALID, 1ull, &pte) != 0);
        /* 48-bit default still rejects >= 1ULL<<48. */
        ctx.dma_addr_bits = 0u;
        CHECK(bc250_pte_from_dxgk_level(&ctx, 0u, BC250_DXGK_PTE_VALID, (1ull << 48) >> 12, &pte) != 0);
    }

    /* Spliced production WDDM IOMMU guards: WddmBuildNativeVirtual, WddmPreparePhysicalTransfer,
     * WddmBuildPagingBufferImpl MAP_APERTURE_SEGMENT2 refusal, WddmDriverCaps IOMMU bits,
     * and pre-StartDevice QueryAdapterInfo (Wddm == NULL). */
    CHECK(ProductionNativeVirtualGuard(0, 0) == STATUS_NOT_SUPPORTED);
    CHECK(ProductionNativeVirtualGuard(1, 0) == STATUS_SUCCESS);
    CHECK(ProductionNativeVirtualGuard(1, 1) == STATUS_NOT_SUPPORTED);

    CHECK(ProductionPhysicalTransferGuard(0, 0u, 1u) == 1);
    CHECK(ProductionPhysicalTransferGuard(0, 1u, 0u) == 1);
    CHECK(ProductionPhysicalTransferGuard(1, 0u, 1u) == 0);
    CHECK(ProductionPhysicalTransferGuard(1, 1u, 0u) == 0);
    CHECK(ProductionPhysicalTransferGuard(1, 0u, 0u) == 0);
    CHECK(ProductionPhysicalTransferGuard(1, 1u, 1u) == 1);

    /* Unimplemented MAP_APERTURE_SEGMENT2 must fail closed with STATUS_NOT_SUPPORTED (even when wddm == NULL). */
    CHECK(ProductionMapAperture2Guard(1, 17) == STATUS_NOT_SUPPORTED);
    CHECK(ProductionMapAperture2Guard(0, 17) == STATUS_NOT_SUPPORTED);
    CHECK(ProductionMapAperture2Guard(1, 5) == STATUS_SUCCESS);

    {
        unsigned sec = 99u, map2 = 99u, iommuBit = 99u, gpummuBit = 99u;
        /* Production compile-time flags (0/0): even a capable WDDM 2.9 device keeps both bits 0 until DDIs exist. */
        ProductionDriverCapsIommuBits(0, 0x2900u, 0, 0, &sec, &map2, &iommuBit, &gpummuBit);
        CHECK(sec == 0u && map2 == 0u && iommuBit == 0u && gpummuBit == 1u);
        ProductionDriverCapsIommuBits(1, 0x2900u, 0, 0, &sec, &map2, &iommuBit, &gpummuBit);
        CHECK(sec == 0u && map2 == 0u && iommuBit == 0u && gpummuBit == 1u);
        /* When backing DDIs are ready (1/1): respects WddmLevel (2.1 -> 0/0, 2.4 -> 1/0, 2.9 -> 1/1) and non-capable -> 0/0. */
        ProductionDriverCapsIommuBits(0, 0x2900u, 1, 1, &sec, &map2, &iommuBit, &gpummuBit);
        CHECK(sec == 0u && map2 == 0u && iommuBit == 0u && gpummuBit == 1u);
        ProductionDriverCapsIommuBits(1, 0x2100u, 1, 1, &sec, &map2, &iommuBit, &gpummuBit);
        CHECK(sec == 0u && map2 == 0u && iommuBit == 0u && gpummuBit == 1u);
        ProductionDriverCapsIommuBits(1, 0x2400u, 1, 1, &sec, &map2, &iommuBit, &gpummuBit);
        CHECK(sec == 1u && map2 == 0u && iommuBit == 0u && gpummuBit == 1u);
        ProductionDriverCapsIommuBits(1, 0x2900u, 1, 1, &sec, &map2, &iommuBit, &gpummuBit);
        CHECK(sec == 1u && map2 == 1u && iommuBit == 0u && gpummuBit == 1u);
    }
    {
        BC250_DEVICE_PROFILE p44, pLegacy;
        MOCK_PHYSICAL_MEMORY_CAPS pmc;
        MOCK_IOMMU_CAPS ic;
        MOCK_FRAMEBUFFERSAVEAREA fb;
        MOCK_HARDWARERESERVEDRANGES hr;
        UINT idx0 = 0u, idx1 = 1u;
        void* const sentinelPtr = (void*)(uintptr_t)0x12345678u;

        memset(&p44, 0, sizeof(p44)); p44.DmaAddressBits = 44u; p44.DmaRemappingCapable = 1u;
        memset(&pLegacy, 0, sizeof(pLegacy));

        /* BC-250 legacy (DmaRemappingCapable == FALSE): all 4 IOMMU query types fail closed even with ready DDIs. */
        memset(&pmc, 0x5A, sizeof(pmc));
        CHECK(ProductionPreStartIommuQuery(0, &pLegacy, 0u, 1, 1, MOCK_QAI_PHYSICAL_MEMORY_CAPS, NULL, 0u, &pmc, sizeof(pmc)) == STATUS_NOT_SUPPORTED);
        CHECK(pmc.HighestVisibleAddress.QuadPart == 0x5A5A5A5A5A5A5A5All);
        CHECK(ProductionPreStartIommuQuery(0, &pLegacy, 0u, 1, 1, MOCK_QAI_IOMMU_CAPS, NULL, 0u, &ic, sizeof(ic)) == STATUS_NOT_SUPPORTED);
        CHECK(ProductionPreStartIommuQuery(0, &pLegacy, 0u, 1, 1, MOCK_QAI_FRAMEBUFFERSAVESIZE, NULL, 0u, &fb, sizeof(fb)) == STATUS_NOT_SUPPORTED);
        CHECK(ProductionPreStartIommuQuery(0, &pLegacy, 0u, 1, 1, MOCK_QAI_HARDWARERESERVEDRANGES, NULL, 0u, &hr, sizeof(hr)) == STATUS_NOT_SUPPORTED);

        /* Production 0/0 DDI readiness on capable adapter: PHYSICAL_MEMORY_CAPS succeeds (hardware address width),
         * while IOMMU_CAPS / FRAMEBUFFERSAVESIZE / HARDWARERESERVEDRANGES stay refused (matching DriverCaps 0/0). */
        memset(&pmc, 0xA5, sizeof(pmc));
        CHECK(ProductionPreStartIommuQuery(1, &p44, 0u, 0, 0, MOCK_QAI_PHYSICAL_MEMORY_CAPS, NULL, 0u, &pmc, sizeof(pmc)) == STATUS_SUCCESS);
        CHECK(pmc.HighestVisibleAddress.QuadPart == 0x00000FFFFFFFFFFFll);
        CHECK(ProductionPreStartIommuQuery(1, NULL, 0u, 0, 0, MOCK_QAI_PHYSICAL_MEMORY_CAPS, NULL, 0u, &pmc, sizeof(pmc)) == STATUS_SUCCESS);
        CHECK(pmc.HighestVisibleAddress.QuadPart == 0x0000FFFFFFFFFFFFll);
        CHECK(ProductionPreStartIommuQuery(1, &p44, 0u, 0, 0, MOCK_QAI_IOMMU_CAPS, NULL, 0u, &ic, sizeof(ic)) == STATUS_NOT_SUPPORTED);
        CHECK(ProductionPreStartIommuQuery(1, &p44, 0u, 0, 0, MOCK_QAI_FRAMEBUFFERSAVESIZE, NULL, 0u, &fb, sizeof(fb)) == STATUS_NOT_SUPPORTED);
        CHECK(ProductionPreStartIommuQuery(1, &p44, 0u, 0, 0, MOCK_QAI_HARDWARERESERVEDRANGES, NULL, 0u, &hr, sizeof(hr)) == STATUS_NOT_SUPPORTED);

        /* Simulated 1/1 DDI readiness (Wddm == NULL pre-StartDevice, WddmLevel 0 -> default 2.9): */
        CHECK(ProductionPreStartIommuQuery(1, &p44, 0u, 1, 1, MOCK_QAI_PHYSICAL_MEMORY_CAPS, NULL, 0u, &pmc, sizeof(pmc) - 1u) == STATUS_BUFFER_TOO_SMALL);
        CHECK(ProductionPreStartIommuQuery(1, &p44, 0u, 1, 1, MOCK_QAI_PHYSICAL_MEMORY_CAPS, NULL, 0u, NULL, sizeof(pmc)) == STATUS_BUFFER_TOO_SMALL);

        memset(&ic, 0xA5, sizeof(ic));
        CHECK(ProductionPreStartIommuQuery(1, &p44, 0u, 1, 1, MOCK_QAI_IOMMU_CAPS, NULL, 0u, &ic, sizeof(ic)) == STATUS_SUCCESS);
        CHECK(ic.IommuIsolationSupported == 1u && ic.DmaRemappingSupported == 1u &&
              ic.IommuIsolationRequired == 0u && ic.GpuVaIommuRequired == 0u && ic.GpuVaIommuGlobalRequired == 0u);
        /* WDDM 2.1 capped device refuses IOMMU_CAPS even when DDIs are ready; WDDM 2.4 advertises isolation only. */
        CHECK(ProductionPreStartIommuQuery(1, &p44, 0x2100u, 1, 1, MOCK_QAI_IOMMU_CAPS, NULL, 0u, &ic, sizeof(ic)) == STATUS_NOT_SUPPORTED);
        CHECK(ProductionPreStartIommuQuery(1, &p44, 0x2400u, 1, 1, MOCK_QAI_IOMMU_CAPS, NULL, 0u, &ic, sizeof(ic)) == STATUS_SUCCESS);
        CHECK(ic.IommuIsolationSupported == 1u && ic.DmaRemappingSupported == 0u);
        CHECK(ProductionPreStartIommuQuery(1, &p44, 0u, 1, 1, MOCK_QAI_IOMMU_CAPS, NULL, 0u, &ic, sizeof(ic) - 1u) == STATUS_BUFFER_TOO_SMALL);
        CHECK(ProductionPreStartIommuQuery(1, &p44, 0u, 1, 1, MOCK_QAI_IOMMU_CAPS, NULL, 0u, NULL, sizeof(ic)) == STATUS_BUFFER_TOO_SMALL);

        memset(&fb, 0xA5, sizeof(fb));
        CHECK(ProductionPreStartIommuQuery(1, &p44, 0u, 1, 1, MOCK_QAI_FRAMEBUFFERSAVESIZE, &idx0, sizeof(idx0), &fb, sizeof(fb)) == STATUS_SUCCESS);
        CHECK(fb.MaximumSize == 0u);
        CHECK(ProductionPreStartIommuQuery(1, &p44, 0u, 1, 1, MOCK_QAI_FRAMEBUFFERSAVESIZE, &idx1, sizeof(idx1), &fb, sizeof(fb)) == STATUS_INVALID_PARAMETER);
        CHECK(ProductionPreStartIommuQuery(1, &p44, 0u, 1, 1, MOCK_QAI_FRAMEBUFFERSAVESIZE, NULL, sizeof(idx0), &fb, sizeof(fb)) == STATUS_INVALID_PARAMETER);
        CHECK(ProductionPreStartIommuQuery(1, &p44, 0u, 1, 1, MOCK_QAI_FRAMEBUFFERSAVESIZE, NULL, 0u, &fb, sizeof(fb) - 1u) == STATUS_BUFFER_TOO_SMALL);
        CHECK(ProductionPreStartIommuQuery(1, &p44, 0u, 1, 1, MOCK_QAI_FRAMEBUFFERSAVESIZE, NULL, 0u, NULL, sizeof(fb)) == STATUS_BUFFER_TOO_SMALL);

        hr.NumRanges = 77u;
        hr.pPhysicalRanges = sentinelPtr;
        CHECK(ProductionPreStartIommuQuery(1, &p44, 0u, 1, 1, MOCK_QAI_HARDWARERESERVEDRANGES, &idx0, sizeof(idx0), &hr, sizeof(hr)) == STATUS_SUCCESS);
        CHECK(hr.NumRanges == 0u && hr.pPhysicalRanges == sentinelPtr);
        CHECK(ProductionPreStartIommuQuery(1, &p44, 0u, 1, 1, MOCK_QAI_HARDWARERESERVEDRANGES, &idx1, sizeof(idx1), &hr, sizeof(hr)) == STATUS_INVALID_PARAMETER);
        CHECK(ProductionPreStartIommuQuery(1, &p44, 0u, 1, 1, MOCK_QAI_HARDWARERESERVEDRANGES, NULL, sizeof(idx0), &hr, sizeof(hr)) == STATUS_INVALID_PARAMETER);
        CHECK(ProductionPreStartIommuQuery(1, &p44, 0u, 1, 1, MOCK_QAI_HARDWARERESERVEDRANGES, NULL, 0u, &hr, sizeof(hr) - 1u) == STATUS_BUFFER_TOO_SMALL);
        CHECK(ProductionPreStartIommuQuery(1, &p44, 0u, 1, 1, MOCK_QAI_HARDWARERESERVEDRANGES, NULL, 0u, NULL, sizeof(hr)) == STATUS_BUFFER_TOO_SMALL);
    }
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
    CHECK(Bc250DeviceGpuCounterHz(BC250_IP_VERSION(11, 0, 1), 0, 27000u) == BC250_CLOCK_TSC_PHOENIX_SPREAD_HZ);
    CHECK(Bc250DeviceGpuCounterHz(BC250_IP_VERSION(11, 0, 1), 1, 0u) == BC250_CLOCK_TSC_PHOENIX_SPREAD_HZ);
    CHECK(Bc250DeviceGpuCounterHz(BC250_IP_VERSION(11, 0, 4), 0, 0u) == BC250_CLOCK_TSC_PHOENIX_SPREAD_HZ);
    CHECK(Bc250DeviceGpuCounterHz(0u, 1, 27000u) == 100000000ull);
}

/* ---- 9. Spliced production MmioReadClockTsc & Bc250WddmCalibrateGpuClock + VramTopReserved -------------------- */
typedef struct _MOCK_CAL_WDDM { UINT NodeCount; } MOCK_CAL_WDDM;
typedef struct _DXGKARG_CALIBRATEGPUCLOCK {
    ULONGLONG GpuClockCounter;
    ULONGLONG CpuClockCounter;
    ULONGLONG GpuFrequency;
} DXGKARG_CALIBRATEGPUCLOCK;
#define BC250_WDDM MOCK_CAL_WDDM
#define BC250_WDDM_NODE_COUNT 2u
#define BC250_WDDM_NODE_3D 0u
#define BC250_WDDM_NODE_COPY 1u
#define BC250_WDDM_NODE_COMPUTE 2u
#define WddmDdiCalibrateGpuClock 0
#define READ_REGISTER_ULONG(p) (*(const volatile ULONG*)(p))
#define WRITE_REGISTER_ULONG(p, v) (*(volatile ULONG*)(p) = (v))
static int Bc250DispReadAllowed(unsigned long off) { return (off & 3ul) == 0ul ? 1 : 0; }
static int Bc250DispWriteAllowed(unsigned long off) { return (off & 3ul) == 0ul ? 1 : 0; }
static int Bc250AzReadAllowed(unsigned long off) { return (off & 3ul) == 0ul ? 1 : 0; }
static int Bc250AzWriteAllowed(unsigned long off) { return (off & 3ul) == 0ul ? 1 : 0; }
static unsigned calMmioReads;
static LONGLONG calQpcTick = 10000000ll;
static unsigned long long CalibrateCpu(void* Context)
{
    (void)Context;
    calQpcTick += 10ll;
    return (unsigned long long)calQpcTick;
}
static LARGE_INTEGER KeQueryPerformanceCounter(LARGE_INTEGER* Frequency)
{
    LARGE_INTEGER r;
    if (Frequency != NULL) Frequency->QuadPart = 10000000ll;
    calQpcTick += 10ll;
    r.QuadPart = calQpcTick;
    return r;
}
static MOCK_CAL_WDDM* WddmOf(HANDLE h) { return h ? (MOCK_CAL_WDDM*)((BC250_DEVICE*)h)->Wddm : NULL; }
static int WddmFirstCalls(MOCK_CAL_WDDM* w, int id) { (void)w; (void)id; return 0; }
NTSTATUS MmioReadClockTsc(_In_ const BC250_DEVICE* Device, ULONG Offset, _Out_ ULONG* Value);
static int CalibrateRead(void* Context, unsigned long Offset, unsigned long* Value)
{
    ULONG value = 0;
    NTSTATUS status;
    ++calMmioReads;
    status = MmioReadClockTsc((const BC250_DEVICE*)Context, Offset, &value);
    *Value = value;
    return NT_SUCCESS(status) ? 0 : 1;
}
/* ACTUAL_CLOCK_TSC */
/* ACTUAL_CYAN_MMIO */
#undef BC250_WDDM

static void TestClockTscAndVramTopReserved(void)
{
    BC250_CLOCK_TSC_DESC desc;
    BC250_DEVICE calDev;
    MOCK_CAL_WDDM calWddm = { 3u };
    DXGKARG_CALIBRATEGPUCLOCK calOut;
    static ULONG mockBar5[0x80000u / 4u];
    ULONG val = 0;

    /* Per-adapter VramTopReserved resolution and tail non-overlap coverage checks. */
    CHECK(Bc250ResolveVramTopReserved(0ull, 32ull << 20) == (32ull << 20));
    CHECK(Bc250ResolveVramTopReserved(64ull << 20, 32ull << 20) == (64ull << 20));
    CHECK(Bc250ResolveVramTopReserved(16ull << 20, 32ull << 20) == (16ull << 20));
    CHECK(Bc250VramTailCovers(0ull, 32ull << 20, 32ull << 20) == 1);
    CHECK(Bc250VramTailCovers(64ull << 20, 32ull << 20, 32ull << 20) == 1);
    CHECK(Bc250VramTailCovers(16ull << 20, 32ull << 20, 32ull << 20) == 0);
    CHECK(Bc250VramTailCovers(16ull << 20, 32ull << 20, 8ull << 20) == 1);
    CHECK(Bc250VramTailCovers(1ull << 20, 32ull << 20, 2ull << 20) == 0);

    /* Phoenix APU spread-spectrum reference clock (Linux soc21.c:258-267: 10000 -> 9981 -> 99.81 MHz). */
    CHECK(GpuClockPhoenixRefclkHz(0u) == BC250_CLOCK_TSC_PHOENIX_SPREAD_HZ);
    CHECK(GpuClockPhoenixRefclkHz(10000u) == 99810000ull);
    CHECK(GpuClockPhoenixRefclkHz(9981u) == 99810000ull);
    CHECK(GpuClockPhoenixRefclkHz(2700u) == 27000000ull);

    /* Start-latched TSC descriptor bounds and family dispatch. */
    GpuClockResolveDesc(BC250_IP_VERSION(10, 1, 3), 0u, 1, 0x80000ul, 0x5AC14ul, 0x5AC18ul, 0, 0ul, &desc);
    CHECK(desc.MmioValid == 1u && desc.FrequencyHz == 100000000ull &&
          desc.UpperByteOffset == 0x5AC14ul && desc.LowerByteOffset == 0x5AC18ul);

    /* BAR5 too small to cover the 32-bit register at 0x5AC18 fails closed. */
    GpuClockResolveDesc(BC250_IP_VERSION(10, 1, 3), 0u, 1, 0x5AC1Bul, 0x5AC14ul, 0x5AC18ul, 0, 0ul, &desc);
    CHECK(desc.MmioValid == 0u && desc.UpperByteOffset == 0ul && desc.LowerByteOffset == 0ul);

    /* Phoenix SMUIO 13.0.6 base 1 resolution + bounds check. */
    GpuClockResolveDesc(BC250_IP_VERSION(11, 0, 1), 0u, 1, 0x80000ul, 0x5AC14ul, 0x5AC18ul, 1, 0x16A00ul, &desc);
    CHECK(desc.MmioValid == 1u && desc.FrequencyHz == 99810000ull &&
          desc.UpperByteOffset == 0x5A8B4ul && desc.LowerByteOffset == 0x5A8B8ul);
    GpuClockResolveDesc(BC250_IP_VERSION(11, 0, 1), 0u, 1, 0x5A8B8ul, 0x5AC14ul, 0x5AC18ul, 1, 0x16A00ul, &desc);
    CHECK(desc.MmioValid == 0u && desc.UpperByteOffset == 0ul && desc.LowerByteOffset == 0ul);
    GpuClockResolveDesc(BC250_IP_VERSION(11, 0, 1), 0u, 1, 0x80000ul, 0x5AC14ul, 0x5AC18ul, 0, 0ul, &desc);
    CHECK(desc.MmioValid == 0u && desc.FrequencyHz == 99810000ull);

    /* Spliced production MmioReadClockTsc: admits only latched TSC offsets inside BAR5. */
    memset(mockBar5, 0, sizeof(mockBar5));
    mockBar5[0x5AC14u / 4u] = 0x00000012ul;
    mockBar5[0x5AC18u / 4u] = 0x3456789Aul;
    mockBar5[0x5A8B4u / 4u] = 0x000000ABul;
    mockBar5[0x5A8B8u / 4u] = 0xCDEF1234ul;
    memset(&calDev, 0, sizeof(calDev));
    calDev.Mmio = mockBar5;
    calDev.MmioLength = sizeof(mockBar5);
    calDev.Wddm = &calWddm;

    /* Invalid/unlatched ClockTsc refuses every read. */
    CHECK(MmioReadClockTsc(&calDev, 0x5AC14ul, &val) == STATUS_ACCESS_DENIED && val == 0ul);
    CHECK(MmioReadClockTsc(NULL, 0x5AC14ul, &val) == STATUS_DEVICE_NOT_READY);

    /* GC 10.1.3 descriptor: reads Cyan Skillfish offsets, rejects Phoenix and unrelated offsets. */
    GpuClockResolveDesc(BC250_IP_VERSION(10, 1, 3), 0u, 1, calDev.MmioLength, 0x5AC14ul, 0x5AC18ul, 0, 0ul, &calDev.ClockTsc);
    CHECK(MmioReadClockTsc(&calDev, 0x5AC14ul, &val) == STATUS_SUCCESS && val == 0x00000012ul);
    CHECK(MmioReadClockTsc(&calDev, 0x5AC18ul, &val) == STATUS_SUCCESS && val == 0x3456789Aul);
    CHECK(MmioReadClockTsc(&calDev, 0x5A8B4ul, &val) == STATUS_ACCESS_DENIED && val == 0ul);
    CHECK(MmioReadClockTsc(&calDev, 0x100ul, &val) == STATUS_ACCESS_DENIED && val == 0ul);

    /* Spliced production Bc250WddmCalibrateGpuClock: GC 10.1.3 hardware read at 100 MHz. */
    calMmioReads = 0;
    CHECK(Bc250WddmCalibrateGpuClock(&calDev, BC250_WDDM_NODE_3D, 0u, &calOut) == STATUS_SUCCESS);
    CHECK(calMmioReads > 0 && calOut.GpuFrequency == 100000000ull && calOut.GpuClockCounter == 0x000000123456789Aull);
    CHECK(Bc250WddmCalibrateGpuClock(&calDev, 99u, 0u, &calOut) == STATUS_INVALID_PARAMETER);

    /* Phoenix SMUIO 13.0.6 descriptor: reads Phoenix offsets at 99.81 MHz, rejects Cyan offsets. */
    GpuClockResolveDesc(BC250_IP_VERSION(11, 0, 1), 0u, 1, calDev.MmioLength, 0x5AC14ul, 0x5AC18ul, 1, 0x16A00ul, &calDev.ClockTsc);
    CHECK(MmioReadClockTsc(&calDev, 0x5A8B4ul, &val) == STATUS_SUCCESS && val == 0x000000ABul);
    CHECK(MmioReadClockTsc(&calDev, 0x5A8B8ul, &val) == STATUS_SUCCESS && val == 0xCDEF1234ul);
    CHECK(MmioReadClockTsc(&calDev, 0x5AC14ul, &val) == STATUS_ACCESS_DENIED && val == 0ul);
    calMmioReads = 0;
    CHECK(Bc250WddmCalibrateGpuClock(&calDev, BC250_WDDM_NODE_COMPUTE, 0u, &calOut) == STATUS_SUCCESS);
    CHECK(calMmioReads > 0 && calOut.GpuFrequency == 99810000ull && calOut.GpuClockCounter == 0x000000ABCDEF1234ull);

    /* Live GpuCounterFreqKhz populated after start overrides latched ClockTsc baseline in CalibrateGpuClock. */
    calDev.GpuCounterFreqKhz = 27000u;
    calMmioReads = 0;
    CHECK(Bc250WddmCalibrateGpuClock(&calDev, BC250_WDDM_NODE_3D, 0u, &calOut) == STATUS_SUCCESS);
    CHECK(calMmioReads > 0 && calOut.GpuFrequency == 27000000ull && calOut.GpuClockCounter == 0x000000ABCDEF1234ull);
    calDev.GpuCounterFreqKhz = 0u;

    /* Shrinking BAR5 below Phoenix offset rejects in MmioReadClockTsc even if MmioValid was set. */
    calDev.MmioLength = 0x5A8B8ul;
    CHECK(MmioReadClockTsc(&calDev, 0x5A8B8ul, &val) == STATUS_ACCESS_DENIED && val == 0ul);
    calDev.MmioLength = sizeof(mockBar5);

    /* Phoenix without SMUIO base 1 (MmioValid == 0): zero MMIO reads, QPC fallback at 99.81 MHz. */
    GpuClockResolveDesc(BC250_IP_VERSION(11, 0, 1), 0u, 1, calDev.MmioLength, 0x5AC14ul, 0x5AC18ul, 0, 0ul, &calDev.ClockTsc);
    calDev.CalibrateFallbackLogged = 0;
    calMmioReads = 0;
    CHECK(Bc250WddmCalibrateGpuClock(&calDev, BC250_WDDM_NODE_3D, 0u, &calOut) == STATUS_SUCCESS);
    CHECK(calMmioReads == 0 && calOut.GpuFrequency == 99810000ull && calDev.CalibrateFallbackLogged == 1 &&
          calOut.GpuClockCounter == GpuClockScale(calOut.CpuClockCounter, 10000000ull, 99810000ull));
}

/* ---- 10. GC 10.1.3 Cyan Skillfish BAR5 MMIO & VRAM bring-up guards -------------------------------------------- */
static void TestCyanSkillfishMmioGuards(void)
{
    static ULONG mockBar5[0x80000u / 4u];
    BC250_DEVICE_PROFILE gc1013 = { 0 };
    BC250_DEVICE_PROFILE phx = { 0 };
    BC250_DEVICE_PROFILE dgpu = { 0 };
    BC250_DEVICE d;
    ULONG val = 0;

    gc1013.GcVersion = BC250_IP_VERSION(10, 1, 3);
    phx.GcVersion = BC250_IP_VERSION(11, 0, 1);
    dgpu.GcVersion = BC250_IP_VERSION(11, 0, 0);

    CHECK(Bc250DeviceProfileHasCyanSkillfishMmio(&gc1013) == 1);
    CHECK(Bc250DeviceProfileHasCyanSkillfishMmio(&phx) == 0);
    CHECK(Bc250DeviceProfileHasCyanSkillfishMmio(&dgpu) == 0);
    CHECK(Bc250DeviceProfileHasCyanSkillfishMmio(NULL) == 0);

    /* MmioStart Cyan gates: enabled on GC 10.1.3 when registry gates are 1, forced FALSE on Phoenix/NULL. */
    memset(&d, 0, sizeof(d));
    d.Profile = &gc1013;
    ProductionMmioStartCyanGates(&d, 1ul);
    CHECK(d.MmioWriteEnabled && d.MmioGartEnabled && d.MmioPspEnabled && d.MmioGfxEnabled && d.MmioIhEnabled);
    CHECK(ProductionVramStartAllowsCyanProbe(&d) == 1);

    memset(&d, 0, sizeof(d));
    d.Profile = &phx;
    ProductionMmioStartCyanGates(&d, 1ul);
    CHECK(!d.MmioWriteEnabled && !d.MmioGartEnabled && !d.MmioPspEnabled && !d.MmioGfxEnabled && !d.MmioIhEnabled);
    CHECK(ProductionVramStartAllowsCyanProbe(&d) == 0);

    memset(&d, 0, sizeof(d));
    d.Profile = NULL;
    ProductionMmioStartCyanGates(&d, 1ul);
    CHECK(!d.MmioWriteEnabled && !d.MmioGartEnabled && !d.MmioPspEnabled && !d.MmioGfxEnabled && !d.MmioIhEnabled);
    CHECK(ProductionVramStartAllowsCyanProbe(&d) == 0);

    /* All 10 Cyan Skillfish MMIO accessors admit GC 10.1.3 and fail closed with STATUS_NOT_SUPPORTED on Phoenix/NULL
     * even if every Mmio*Enabled flag was forced TRUE, while MmioReadClockTsc remains family-generic. */
    memset(mockBar5, 0, sizeof(mockBar5));
    mockBar5[g_MmioReadAllow[0] / 4u] = 0x11223344ul;
    mockBar5[g_MmioGartAllow[0] / 4u] = 0x22334455ul;
    mockBar5[g_MmioPspAllow[0] / 4u] = 0x33445566ul;
    mockBar5[g_MmioGfxAllow[0] / 4u] = 0x44556677ul;
    mockBar5[g_MmioIhAllow[0] / 4u] = 0x55667788ul;
    mockBar5[0x5A8B4u / 4u] = 0xCAFEBABEul;

    memset(&d, 0, sizeof(d));
    d.Mmio = mockBar5;
    d.MmioLength = sizeof(mockBar5);
    d.MmioWriteEnabled = d.MmioGartEnabled = d.MmioPspEnabled = d.MmioGfxEnabled = d.MmioIhEnabled = TRUE;

    d.Profile = &gc1013;
    CHECK(MmioRead(&d, g_MmioReadAllow[0], &val) == STATUS_SUCCESS && val == 0x11223344ul);
    CHECK(MmioWrite(&d, g_MmioWriteAllow[0], 0xAABBCCDDul) == STATUS_SUCCESS && mockBar5[g_MmioWriteAllow[0] / 4u] == 0xAABBCCDDul);
    CHECK(MmioGartRead(&d, g_MmioGartAllow[0], &val) == STATUS_SUCCESS && val == 0x22334455ul);
    CHECK(MmioGartWrite(&d, g_MmioGartAllow[0], 0x12340001ul) == STATUS_SUCCESS && mockBar5[g_MmioGartAllow[0] / 4u] == 0x12340001ul);
    CHECK(MmioPspRead(&d, g_MmioPspAllow[0], &val) == STATUS_SUCCESS && val == 0x33445566ul);
    CHECK(MmioPspWrite(&d, g_MmioPspAllow[0], 0x23450002ul) == STATUS_SUCCESS && mockBar5[g_MmioPspAllow[0] / 4u] == 0x23450002ul);
    CHECK(MmioGfxRead(&d, g_MmioGfxAllow[0], &val) == STATUS_SUCCESS && val == 0x44556677ul);
    CHECK(MmioGfxWrite(&d, BC250_REG_GC_SQ_IND_INDEX, 0x34560003ul) == STATUS_SUCCESS && mockBar5[BC250_REG_GC_SQ_IND_INDEX / 4u] == 0x34560003ul);
    CHECK(MmioIhRead(&d, g_MmioIhAllow[0], &val) == STATUS_SUCCESS && val == 0x55667788ul);
    CHECK(MmioIhWrite(&d, g_MmioIhAllow[0], 0x45670004ul) == STATUS_SUCCESS && mockBar5[g_MmioIhAllow[0] / 4u] == 0x45670004ul);

    /* Non-GC-10.1.3 (Phoenix) and NULL profile: all 10 accessors zero *Value and leave BAR5 untouched. */
    {
        const BC250_DEVICE_PROFILE* rejected[2] = { &phx, NULL };
        unsigned k;
        for (k = 0; k < 2; k++) {
            d.Profile = rejected[k];
            val = 0xBADF00Dul; CHECK(MmioRead(&d, g_MmioReadAllow[0], &val) == STATUS_NOT_SUPPORTED && val == 0ul);
            CHECK(MmioWrite(&d, g_MmioWriteAllow[0], 0xDEADBEEFul) == STATUS_NOT_SUPPORTED && mockBar5[g_MmioWriteAllow[0] / 4u] == 0xAABBCCDDul);
            val = 0xBADF00Dul; CHECK(MmioGartRead(&d, g_MmioGartAllow[0], &val) == STATUS_NOT_SUPPORTED && val == 0ul);
            CHECK(MmioGartWrite(&d, g_MmioGartAllow[0], 0xDEADBEEFul) == STATUS_NOT_SUPPORTED && mockBar5[g_MmioGartAllow[0] / 4u] == 0x12340001ul);
            val = 0xBADF00Dul; CHECK(MmioPspRead(&d, g_MmioPspAllow[0], &val) == STATUS_NOT_SUPPORTED && val == 0ul);
            CHECK(MmioPspWrite(&d, g_MmioPspAllow[0], 0xDEADBEEFul) == STATUS_NOT_SUPPORTED && mockBar5[g_MmioPspAllow[0] / 4u] == 0x23450002ul);
            val = 0xBADF00Dul; CHECK(MmioGfxRead(&d, g_MmioGfxAllow[0], &val) == STATUS_NOT_SUPPORTED && val == 0ul);
            CHECK(MmioGfxWrite(&d, BC250_REG_GC_SQ_IND_INDEX, 0xDEADBEEFul) == STATUS_NOT_SUPPORTED && mockBar5[BC250_REG_GC_SQ_IND_INDEX / 4u] == 0x34560003ul);
            CHECK(MmioGfxWrite(&d, BC250_REG_GC_SQ_IND_DATA, 0xDEADBEEFul) == STATUS_ACCESS_DENIED);
            val = 0xBADF00Dul; CHECK(MmioIhRead(&d, g_MmioIhAllow[0], &val) == STATUS_NOT_SUPPORTED && val == 0ul);
            CHECK(MmioIhWrite(&d, g_MmioIhAllow[0], 0xDEADBEEFul) == STATUS_NOT_SUPPORTED && mockBar5[g_MmioIhAllow[0] / 4u] == 0x45670004ul);
        }
    }

    /* Descriptor-scoped MmioReadClockTsc stays usable on Phoenix with mapped BAR5. */
    d.Profile = &phx;
    GpuClockResolveDesc(phx.GcVersion, 0u, 1, d.MmioLength, 0x5AC14ul, 0x5AC18ul, 1, 0x16A00ul, &d.ClockTsc);
    CHECK(MmioReadClockTsc(&d, 0x5A8B4ul, &val) == STATUS_SUCCESS && val == 0xCAFEBABEul);

    /* Device == NULL fails safely across all 10 Cyan accessors + MmioDcnRead/MmioDcnWriteEx. */
    val = 0xBADF00Dul; CHECK(MmioRead(NULL, g_MmioReadAllow[0], &val) == STATUS_DEVICE_NOT_READY && val == 0ul);
    CHECK(MmioWrite(NULL, g_MmioWriteAllow[0], 1ul) == STATUS_DEVICE_NOT_READY);
    val = 0xBADF00Dul; CHECK(MmioGartRead(NULL, g_MmioGartAllow[0], &val) == STATUS_DEVICE_NOT_READY && val == 0ul);
    CHECK(MmioGartWrite(NULL, g_MmioGartAllow[0], 1ul) == STATUS_DEVICE_NOT_READY);
    val = 0xBADF00Dul; CHECK(MmioPspRead(NULL, g_MmioPspAllow[0], &val) == STATUS_DEVICE_NOT_READY && val == 0ul);
    CHECK(MmioPspWrite(NULL, g_MmioPspAllow[0], 1ul) == STATUS_DEVICE_NOT_READY);
    val = 0xBADF00Dul; CHECK(MmioGfxRead(NULL, g_MmioGfxAllow[0], &val) == STATUS_DEVICE_NOT_READY && val == 0ul);
    CHECK(MmioGfxWrite(NULL, BC250_REG_GC_SQ_IND_INDEX, 1ul) == STATUS_DEVICE_NOT_READY);
    val = 0xBADF00Dul; CHECK(MmioIhRead(NULL, g_MmioIhAllow[0], &val) == STATUS_DEVICE_NOT_READY && val == 0ul);
    CHECK(MmioIhWrite(NULL, g_MmioIhAllow[0], 1ul) == STATUS_DEVICE_NOT_READY);
    val = 0xBADF00Dul; CHECK(MmioDcnRead(NULL, g_MmioDcnAllow[0], &val) == STATUS_DEVICE_NOT_READY && val == 0ul);
    CHECK(MmioDcnWriteEx(NULL, g_MmioDcnWriteAllow[0], 1ul, TRUE) == STATUS_DEVICE_NOT_READY);

    /* Direct DCN 2.01 / Azalia BAR5 accessors (ModesetRead/Write, ConnectorRead/Write, MmioAzRead/Write,
     * RuntimeRead/Write): fail closed with STATUS_NOT_SUPPORTED on DisplayBackend != DCN_2_01, reject
     * out-of-BAR offsets, and succeed on DCN_2_01 inside BAR5. */
    {
        const unsigned long testOff = 0x0E118ul;
        mockBar5[testOff / 4u] = 0x13579BDFul;
        d.DcnWriteEnabled = TRUE;

        d.DisplayBackend = BC250_DISPLAY_BACKEND_NONE;
        val = 0xBADF00Dul; CHECK(ModesetRead(&d, testOff, &val) == STATUS_NOT_SUPPORTED && val == 0ul);
        CHECK(ModesetWrite(&d, testOff, 0xDEADBEEFul) == STATUS_NOT_SUPPORTED && mockBar5[testOff / 4u] == 0x13579BDFul);
        val = 0xBADF00Dul; CHECK(ConnectorRead(&d, testOff, &val) == STATUS_NOT_SUPPORTED && val == 0ul);
        CHECK(ConnectorWrite(&d, testOff, 0xDEADBEEFul) == STATUS_NOT_SUPPORTED && mockBar5[testOff / 4u] == 0x13579BDFul);
        val = 0xBADF00Dul; CHECK(MmioAzRead(&d, testOff, &val) == STATUS_NOT_SUPPORTED && val == 0ul);
        CHECK(MmioAzWrite(&d, testOff, 0xDEADBEEFul) == STATUS_NOT_SUPPORTED && mockBar5[testOff / 4u] == 0x13579BDFul);
        val = 0xBADF00Dul; CHECK(RuntimeRead(&d, testOff, &val) == STATUS_NOT_SUPPORTED && val == 0ul);
        CHECK(RuntimeWrite(&d, testOff, 0xDEADBEEFul) == STATUS_NOT_SUPPORTED && mockBar5[testOff / 4u] == 0x13579BDFul);

        d.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_2_01;
        CHECK(ModesetRead(&d, testOff, &val) == STATUS_SUCCESS && val == 0x13579BDFul);
        CHECK(ModesetWrite(&d, testOff, 0x2468ACE0ul) == STATUS_SUCCESS && mockBar5[testOff / 4u] == 0x2468ACE0ul);
        CHECK(ConnectorRead(&d, testOff, &val) == STATUS_SUCCESS && val == 0x2468ACE0ul);
        CHECK(ConnectorWrite(&d, testOff, 0x3579BDF1ul) == STATUS_SUCCESS && mockBar5[testOff / 4u] == 0x3579BDF1ul);
        CHECK(MmioAzRead(&d, testOff, &val) == STATUS_SUCCESS && val == 0x3579BDF1ul);
        CHECK(MmioAzWrite(&d, testOff, 0x468ACE02ul) == STATUS_SUCCESS && mockBar5[testOff / 4u] == 0x468ACE02ul);
        CHECK(RuntimeRead(&d, testOff, &val) == STATUS_SUCCESS && val == 0x468ACE02ul);
        CHECK(RuntimeWrite(&d, testOff, 0x579BDF13ul) == STATUS_SUCCESS && mockBar5[testOff / 4u] == 0x579BDF13ul);

        /* Out-of-BAR5 and NULL-device checks on all 8 direct DCN/Azalia accessors. */
        val = 0xBADF00Dul; CHECK(ModesetRead(&d, d.MmioLength, &val) == STATUS_ACCESS_DENIED && val == 0ul);
        CHECK(ModesetWrite(&d, d.MmioLength, 1ul) == STATUS_ACCESS_DENIED);
        val = 0xBADF00Dul; CHECK(ConnectorRead(&d, d.MmioLength, &val) == STATUS_ACCESS_DENIED && val == 0ul);
        CHECK(ConnectorWrite(&d, d.MmioLength, 1ul) == STATUS_ACCESS_DENIED);
        val = 0xBADF00Dul; CHECK(MmioAzRead(&d, d.MmioLength, &val) == STATUS_ACCESS_DENIED && val == 0ul);
        CHECK(MmioAzWrite(&d, d.MmioLength, 1ul) == STATUS_ACCESS_DENIED);
        val = 0xBADF00Dul; CHECK(RuntimeRead(&d, d.MmioLength, &val) == STATUS_ACCESS_DENIED && val == 0ul);
        CHECK(RuntimeWrite(&d, d.MmioLength, 1ul) == STATUS_ACCESS_DENIED);
        CHECK(ModesetRead(NULL, testOff, &val) == STATUS_DEVICE_NOT_READY && ModesetWrite(NULL, testOff, 1ul) == STATUS_DEVICE_NOT_READY);
        CHECK(ConnectorRead(NULL, testOff, &val) == STATUS_DEVICE_NOT_READY && ConnectorWrite(NULL, testOff, 1ul) == STATUS_DEVICE_NOT_READY);
        CHECK(MmioAzRead(NULL, testOff, &val) == STATUS_DEVICE_NOT_READY && MmioAzWrite(NULL, testOff, 1ul) == STATUS_DEVICE_NOT_READY);
        CHECK(RuntimeRead(NULL, testOff, &val) == STATUS_DEVICE_NOT_READY && RuntimeWrite(NULL, testOff, 1ul) == STATUS_DEVICE_NOT_READY);
    }
}

/* ---- 10. WDDM 2.9 aperture 44-bit DMA mask, MAP_APERTURE_SEGMENT2 & GfxPagingBuildAperture tests -------------- */
/* ACTUAL_APERTURE_IOMMU */

static void TestWddm29ApertureAndGfxGuards(void)
{
    BC250_DEVICE_PROFILE p48, p44, pCyan44;
    BC250_DEVICE dev48, dev44, devNullProf, devCyan44;
    MOCK_VIDMM vm48, vm44, vmNullProf;
    static unsigned long long storage48[65536], storage44[65536], storageNullProf[65536];
    PAGING_APERTURE ap;
    MOCK_BUILDPAGING build;
    MOCK_MDL mdl;
    unsigned long long pfns[4];
    unsigned long long resolved = 0ull;

    /* 1. Pure-C aperture address mask and page address validator. */
    CHECK(Bc250ApertureValidAddrMask(48u) == 0x0000FFFFFFFFF000ull);
    CHECK(Bc250ApertureValidAddrMask(0u) == 0x0000FFFFFFFFF000ull);
    CHECK(Bc250ApertureValidAddrMask(44u) == 0x00000FFFFFFFF000ull);
    CHECK(Bc250ApertureValidAddrMask(16u) == 0x000000000000F000ull);
    CHECK(Bc250ApertureValidAddrMask(15u) == 0x000000000000F000ull);
    CHECK(Bc250ApertureValidAddrMask(49u) == 0x0000FFFFFFFFF000ull);

    CHECK(Bc250DmaPageAddressValid(0ull, 44u) == 1);
    CHECK(Bc250DmaPageAddressValid(0x00000FFFFFFFF000ull, 44u) == 1);
    CHECK(Bc250DmaPageAddressValid(0x0000100000000000ull, 44u) == 0);
    CHECK(Bc250DmaPageAddressValid(0x0000000000001001ull, 44u) == 0);
    CHECK(Bc250DmaPageAddressValid(0x0000100000000000ull, 48u) == 1);
    CHECK(Bc250DmaPageAddressValid(0x0000FFFFFFFFF000ull, 48u) == 1);
    CHECK(Bc250DmaPageAddressValid(0x0001000000000000ull, 48u) == 0);

    /* 2. Real spliced VidMmCommitPagingAperture + PagingApertureStateMap with 44-bit vs 48-bit & NULL profiles. */
    memset(&p48, 0, sizeof(p48)); p48.GcVersion = BC250_IP_VERSION(10, 1, 3); p48.DmaAddressBits = 48u;
    memset(&p44, 0, sizeof(p44)); p44.GcVersion = BC250_IP_VERSION(11, 0, 1); p44.DmaAddressBits = 44u; p44.DmaRemappingCapable = 1u;
    memset(&pCyan44, 0, sizeof(pCyan44)); pCyan44.GcVersion = BC250_IP_VERSION(10, 1, 3); pCyan44.DmaAddressBits = 44u;

    memset(&dev48, 0, sizeof(dev48)); dev48.Profile = &p48; dev48.VidMm = &vm48;
    memset(&dev44, 0, sizeof(dev44)); dev44.Profile = &p44; dev44.VidMm = &vm44;
    memset(&devNullProf, 0, sizeof(devNullProf)); devNullProf.Profile = NULL; devNullProf.VidMm = &vmNullProf;
    memset(&devCyan44, 0, sizeof(devCyan44)); devCyan44.Profile = &pCyan44;
    memset(&vm48, 0, sizeof(vm48)); vm48.Ready = TRUE; vm48.Write = TRUE;
    memset(&vm44, 0, sizeof(vm44)); vm44.Ready = TRUE; vm44.Write = TRUE;
    memset(&vmNullProf, 0, sizeof(vmNullProf)); vmNullProf.Ready = TRUE; vmNullProf.Write = TRUE;

    CHECK(PagingApertureInit(0x100000000ull, 512ull << 20, 0x200000000ull, 1ull << 20, 256ull << 20, &ap) == 1);
    CHECK(PagingApertureStateInit(&vm48.Aperture, &ap, storage48, 65536u) == 1);
    CHECK(PagingApertureStateInit(&vm44.Aperture, &ap, storage44, 65536u) == 1);
    CHECK(PagingApertureStateInit(&vmNullProf.Aperture, &ap, storageNullProf, 65536u) == 1);
    dev48.WddmAperture = ap;
    devCyan44.WddmAperture = ap;

    /* NULL device fails closed before dereference. */
    memset(&build, 0, sizeof(build));
    build.Operation = MOCK_OP_UNMAP_APERTURE_SEGMENT;
    build.UnmapApertureSegment.SegmentId = BC250_WDDM_SEGMENT_APERTURE;
    build.UnmapApertureSegment.NumberOfPages = 1u;
    CHECK(VidMmCommitPagingAperture(NULL, &build, 0u, 1u) == STATUS_DEVICE_NOT_READY);
    CHECK(ProductionWddmUnmapDummyCheck(NULL, &build) == STATUS_INVALID_PARAMETER);

    /* MAP_APERTURE_SEGMENT2 contiguous ADL at 44-bit boundary: accepted on Phoenix, >= 2^44 rejected. */
    memset(&build, 0, sizeof(build));
    build.Operation = MOCK_OP_MAP_APERTURE_SEGMENT2;
    build.MapApertureSegment2.SegmentId = BC250_WDDM_SEGMENT_APERTURE;
    build.MapApertureSegment2.OffsetInPages = 0u;
    build.MapApertureSegment2.NumberOfPages = 2u;
    build.MapApertureSegment2.Adl.PageCount = 2u;
    build.MapApertureSegment2.Adl.Flags.Contiguous = 1u;
    build.MapApertureSegment2.Adl.BasePageNumber = 0xFFFFFFFEull; /* last two pages under 2^44 */
    CHECK(VidMmCommitPagingAperture(&dev44, &build, 0u, 2u) == STATUS_SUCCESS);
    CHECK(PagingApertureStateResolve(&vm44.Aperture, ap.mc + 4096ull, 4096u, &resolved) == 1 &&
          resolved == 0x00000FFFFFFFF000ull);

    /* Wrong SegmentId (0 or 1) rejected on MAP_APERTURE_SEGMENT2. */
    build.MapApertureSegment2.SegmentId = 0u;
    CHECK(VidMmCommitPagingAperture(&dev44, &build, 0u, 2u) == STATUS_INVALID_PARAMETER);
    build.MapApertureSegment2.SegmentId = 1u;
    CHECK(VidMmCommitPagingAperture(&dev44, &build, 0u, 2u) == STATUS_INVALID_PARAMETER);
    build.MapApertureSegment2.SegmentId = BC250_WDDM_SEGMENT_APERTURE;

    /* Upfront multipass ADL span check: undersized ADL (total=3, PageCount=2) rejected on pass 0 without partial commit. */
    build.MapApertureSegment2.OffsetInPages = 10u;
    build.MapApertureSegment2.NumberOfPages = 3u;
    build.MapApertureSegment2.Adl.PageCount = 2u;
    CHECK(VidMmCommitPagingAperture(&dev44, &build, 0u, 1u) == STATUS_INVALID_PARAMETER);
    CHECK(PagingApertureStateResolve(&vm44.Aperture, ap.mc + 10ull * 4096ull, 4096u, &resolved) == 0);

    /* Cross 2^44 on page 1 -> fails on 44-bit Phoenix without altering slot 0; succeeds on 48-bit BC-250 & NULL profile. */
    build.MapApertureSegment2.OffsetInPages = 0u;
    build.MapApertureSegment2.NumberOfPages = 2u;
    build.MapApertureSegment2.Adl.BasePageNumber = 0xFFFFFFFFull; /* page 1 = 0x100000000 (>= 2^44) */
    CHECK(VidMmCommitPagingAperture(&dev44, &build, 0u, 2u) == STATUS_INVALID_PARAMETER);
    CHECK(PagingApertureStateResolve(&vm44.Aperture, ap.mc, 4096u, &resolved) == 1 &&
          resolved == 0x00000FFFFFFFE000ull);
    CHECK(VidMmCommitPagingAperture(&dev48, &build, 0u, 2u) == STATUS_SUCCESS);
    CHECK(PagingApertureStateResolve(&vm48.Aperture, ap.mc + 4096ull, 4096u, &resolved) == 1 &&
          resolved == 0x0000100000000000ull);
    CHECK(VidMmCommitPagingAperture(&devNullProf, &build, 0u, 2u) == STATUS_SUCCESS);

    /* Non-contiguous ADL: reserved Flags or >= 2^44 PFN rejected on Phoenix; valid 44-bit IOVAs accepted. */
    pfns[0] = 0x07F01234ull;
    pfns[1] = 0x00000042ull;
    pfns[2] = 0x100000000ull; /* >= 2^44 */
    pfns[3] = 0x1000000000ull; /* >= 2^48 */
    memset(&build, 0, sizeof(build));
    build.Operation = MOCK_OP_MAP_APERTURE_SEGMENT2;
    build.MapApertureSegment2.SegmentId = BC250_WDDM_SEGMENT_APERTURE;
    build.MapApertureSegment2.OffsetInPages = 4u;
    build.MapApertureSegment2.NumberOfPages = 2u;
    build.MapApertureSegment2.Adl.PageCount = 4u;
    build.MapApertureSegment2.Adl.Pages = pfns;
    CHECK(VidMmCommitPagingAperture(&dev44, &build, 0u, 2u) == STATUS_SUCCESS);
    CHECK(PagingApertureStateResolve(&vm44.Aperture, ap.mc + 4ull * 4096ull, 4096u, &resolved) == 1 &&
          resolved == (pfns[0] << 12));
    build.MapApertureSegment2.AdlOffset = 1u; /* reads pfns[1], pfns[2] (>= 2^44) */
    CHECK(VidMmCommitPagingAperture(&dev44, &build, 0u, 2u) == STATUS_INVALID_PARAMETER);
    build.MapApertureSegment2.AdlOffset = 2u; /* reads pfns[2], pfns[3] (>= 2^48) */
    CHECK(VidMmCommitPagingAperture(&dev48, &build, 0u, 2u) == STATUS_INVALID_PARAMETER);
    build.MapApertureSegment2.AdlOffset = 0u;
    build.MapApertureSegment2.Flags.Reserved = 1u;
    CHECK(VidMmCommitPagingAperture(&dev44, &build, 0u, 2u) == STATUS_INVALID_PARAMETER);
    build.MapApertureSegment2.Flags.Reserved = 0u;
    build.MapApertureSegment2.Adl.Flags.Reserved = 1u;
    CHECK(VidMmCommitPagingAperture(&dev44, &build, 0u, 2u) == STATUS_INVALID_PARAMETER);

    /* Legacy MDL MAP_APERTURE_SEGMENT: SegmentId, Flags.Reserved, 44-bit vs 48-bit PFN validation. */
    mdl.ByteCount = 4u * PAGE_SIZE;
    mdl.ByteOffset = 0u;
    mdl.Pfns = pfns;
    memset(&build, 0, sizeof(build));
    build.Operation = MOCK_OP_MAP_APERTURE_SEGMENT;
    build.MapApertureSegment.SegmentId = BC250_WDDM_SEGMENT_APERTURE;
    build.MapApertureSegment.OffsetInPages = 8u;
    build.MapApertureSegment.NumberOfPages = 2u;
    build.MapApertureSegment.pMdl = &mdl;
    CHECK(VidMmCommitPagingAperture(&dev44, &build, 0u, 2u) == STATUS_SUCCESS);
    CHECK(PagingApertureStateResolve(&vm44.Aperture, ap.mc + 8ull * 4096ull, 4096u, &resolved) == 1 &&
          resolved == (pfns[0] << 12));
    build.MapApertureSegment.SegmentId = 1u;
    CHECK(VidMmCommitPagingAperture(&dev44, &build, 0u, 2u) == STATUS_INVALID_PARAMETER);
    build.MapApertureSegment.SegmentId = BC250_WDDM_SEGMENT_APERTURE;
    build.MapApertureSegment.Flags.Reserved = 1u;
    CHECK(VidMmCommitPagingAperture(&dev44, &build, 0u, 2u) == STATUS_INVALID_PARAMETER);
    build.MapApertureSegment.Flags.Reserved = 0u;
    build.MapApertureSegment.MdlOffset = 1u; /* pfns[1], pfns[2] (>= 2^44) */
    CHECK(VidMmCommitPagingAperture(&dev44, &build, 0u, 2u) == STATUS_INVALID_PARAMETER);
    CHECK(VidMmCommitPagingAperture(&dev48, &build, 0u, 2u) == STATUS_SUCCESS);
    build.MapApertureSegment.MdlOffset = 2u; /* pfns[2], pfns[3] (>= 2^48) */
    CHECK(VidMmCommitPagingAperture(&dev48, &build, 0u, 2u) == STATUS_INVALID_PARAMETER);

    /* UNMAP_APERTURE_SEGMENT: SegmentId + DummyPage (0, aligned 44-bit, >= 2^44, unaligned) in VidMm & WddmBuildAperture. */
    memset(&build, 0, sizeof(build));
    build.Operation = MOCK_OP_UNMAP_APERTURE_SEGMENT;
    build.UnmapApertureSegment.SegmentId = 0u;
    build.UnmapApertureSegment.OffsetInPages = 4u;
    build.UnmapApertureSegment.NumberOfPages = 2u;
    CHECK(VidMmCommitPagingAperture(&dev44, &build, 0u, 2u) == STATUS_INVALID_PARAMETER);
    build.UnmapApertureSegment.SegmentId = BC250_WDDM_SEGMENT_APERTURE;
    build.UnmapApertureSegment.DummyPage.QuadPart = 0ll;
    CHECK(ProductionWddmUnmapDummyCheck(&dev44, &build) == STATUS_SUCCESS);
    CHECK(VidMmCommitPagingAperture(&dev44, &build, 0u, 2u) == STATUS_SUCCESS);
    build.UnmapApertureSegment.DummyPage.QuadPart = 0x0000100000000000ll; /* >= 2^44 */
    CHECK(VidMmCommitPagingAperture(&dev44, &build, 0u, 2u) == STATUS_INVALID_PARAMETER);
    CHECK(ProductionWddmUnmapDummyCheck(&dev44, &build) == STATUS_INVALID_PARAMETER);
    CHECK(ProductionWddmUnmapDummyCheck(&dev48, &build) == STATUS_SUCCESS);
    CHECK(ProductionWddmUnmapDummyCheck(&devNullProf, &build) == STATUS_SUCCESS);
    build.UnmapApertureSegment.DummyPage.QuadPart = 0x0000000000001001ll; /* unaligned */
    CHECK(VidMmCommitPagingAperture(&dev44, &build, 0u, 2u) == STATUS_INVALID_PARAMETER);
    CHECK(ProductionWddmUnmapDummyCheck(&dev44, &build) == STATUS_INVALID_PARAMETER);
    build.UnmapApertureSegment.DummyPage.QuadPart = 0x00000FFFFFFFF000ll; /* 44-bit aligned */
    CHECK(ProductionWddmUnmapDummyCheck(&dev44, &build) == STATUS_SUCCESS);
    CHECK(VidMmCommitPagingAperture(&dev44, &build, 0u, 2u) == STATUS_SUCCESS);
    CHECK(PagingApertureStateResolve(&vm44.Aperture, ap.mc + 4ull * 4096ull, 4096u, &resolved) == 0);

    /* 3. Real spliced WddmPublishPagingRecordCore: MAP_APERTURE_SEGMENT2 mutually excluded with Graph & commits VidMm. */
    CHECK(ProductionPublishApertureGraphGuard(MOCK_OP_MAP_APERTURE_SEGMENT2, 1) == STATUS_INVALID_PARAMETER);
    CHECK(ProductionPublishApertureGraphGuard(MOCK_OP_MAP_APERTURE_SEGMENT2, 0) == STATUS_SUCCESS);
    CHECK(ProductionPublishApertureCommitOp(MOCK_OP_MAP_APERTURE_SEGMENT2) == 1);
    CHECK(ProductionPublishApertureCommitOp(MOCK_OP_MAP_APERTURE_SEGMENT) == 1);
    CHECK(ProductionPublishApertureCommitOp(MOCK_OP_UNMAP_APERTURE_SEGMENT) == 1);
    CHECK(ProductionPublishApertureCommitOp(0) == 0);

    /* 4. Real spliced GfxPagingBuildAperture: non-GC10.1.3 refusal before WddmAperture check + per-profile addrMask. */
    CHECK(ProductionGfxAperturePreamble(&dev44, TRUE, 0ull, NULL) == STATUS_NOT_SUPPORTED);
    CHECK(ProductionGfxAperturePreamble(&devNullProf, TRUE, 0ull, NULL) == STATUS_NOT_SUPPORTED);
    CHECK(ProductionGfxAperturePreamble(&dev48, TRUE, 0ull, NULL) == STATUS_SUCCESS);
    CHECK(ProductionGfxAperturePreamble(&dev48, TRUE, 0x0000100000000000ull, NULL) == STATUS_SUCCESS);
    CHECK(ProductionGfxAperturePreamble(&dev48, TRUE, 0x0001000000000000ull, NULL) == STATUS_INVALID_PARAMETER);
    CHECK(ProductionGfxAperturePreamble(&devCyan44, TRUE, 0x00000FFFFFFFF000ull, NULL) == STATUS_SUCCESS);
    CHECK(ProductionGfxAperturePreamble(&devCyan44, TRUE, 0x0000100000000000ull, NULL) == STATUS_INVALID_PARAMETER);
    CHECK(ProductionGfxApertureMdlAddrCheck(&devCyan44, 0x00000FFFFFFFF000ull) == 1);
    CHECK(ProductionGfxApertureMdlAddrCheck(&devCyan44, 0x0000100000000000ull) == 0);
    CHECK(ProductionGfxApertureMdlAddrCheck(&dev48, 0x0000100000000000ull) == 1);
    CHECK(ProductionGfxApertureMdlAddrCheck(&dev48, 0x0001000000000000ull) == 0);
}

/* ---- 12. Spliced production WDDM GC 10.1.3 timeout/watchdog/witness diagnostic guards ------------------------ */
static unsigned diagMmioReads, diagWaveBegins, diagWaveEnds, diagVmidReports, diagPagingSlotCalls;
static ULONG diagObservedFence = 0x100u;
static BOOLEAN diagObservedValid = TRUE;
static NTSTATUS DiagMockMmioRead(const BC250_DEVICE* Device, ULONG Offset, ULONG* Value)
{
    (void)Device;
    diagMmioReads++;
    *Value = Offset ^ 0xA5A50000u;
    return STATUS_SUCCESS;
}
static BOOLEAN GfxWaveSampleBegin(BC250_DEVICE* Device) { (void)Device; diagWaveBegins++; return TRUE; }
static void GfxWaveSampleEnd(BC250_DEVICE* Device) { (void)Device; diagWaveEnds++; }
static BOOLEAN GfxFenceObserved(const BC250_DEVICE* Device, ULONG* Value)
{
    (void)Device;
    if (!diagObservedValid) return FALSE;
    *Value = diagObservedFence;
    return TRUE;
}
static void GfxVmidReport(const BC250_DEVICE* Device, const char* Tag, ULONG Vmid)
{ CHECK(Device != NULL); (void)Tag; (void)Vmid; diagVmidReports++; }
static BOOLEAN GfxPagingSlots(const BC250_DEVICE* Device, ULONG* Fence, ULONG* Marker)
{ (void)Device; diagPagingSlotCalls++; *Fence = 1u; *Marker = 2u; return TRUE; }
static unsigned diagHpdCalls, diagDpcQueues;
static LONG ReadAtomic(volatile LONG* p) { return *p; }
static int Bc250HpdInterrupt(void* hpd, int* sense, int* rx)
{
    (void)hpd;
    diagHpdCalls++;
    *sense = 1;
    *rx = 0;
    return 1;
}
static BOOLEAN DiagMockQueueDpc(HANDLE h) { (void)h; diagDpcQueues++; return TRUE; }
#define MmioRead DiagMockMmioRead
/* ACTUAL_WDDM_DIAG_GUARDS */
/* ACTUAL_ESCAPE_ISR_GUARDS */
#undef MmioRead

/* ---- 13. Spliced production OPM + display render-only DDI guards -------------------------------------------- */
#define BC250_CHILD_UID 0x250001u
#define STATUS_GRAPHICS_OPM_NOT_SUPPORTED ((NTSTATUS)OPM_STATUS_OPM_NOT_SUPPORTED)
#define STATUS_GRAPHICS_INVALID_PIXELFORMAT ((NTSTATUS)0xC01E0300L)
#define DXGK_OPM_INTERFACE_VERSION_1 1u
#define StageFirstPresent 1u
#define StageFirstPresentDone 2u
static const GUID GUID_DEVINTERFACE_OPM = { 0xBF4672DEu, 0x6B4Eu, 0x4BE4u, { 0xA3u, 0x25u, 0x68u, 0xA9u, 0x1Eu, 0xA4u, 0x9Cu, 0x09u } };
typedef ULONG D3DDDI_VIDEO_PRESENT_TARGET_ID;
typedef ULONG DXGKMDT_CERTIFICATE_TYPE;
typedef ULONG DXGKMDT_OPM_VIDEO_OUTPUT_SEMANTICS;
typedef void* PDXGKMDT_OPM_RANDOM_NUMBER;
typedef void DXGKMDT_OPM_ENCRYPTED_PARAMETERS;
typedef void DXGKMDT_OPM_GET_INFO_PARAMETERS;
typedef void DXGKMDT_OPM_COPP_COMPATIBLE_GET_INFO_PARAMETERS;
typedef void* PDXGKMDT_OPM_REQUESTED_INFORMATION;
typedef void DXGKMDT_OPM_CONFIGURE_PARAMETERS;
typedef struct _MOCK_QUERY_INTERFACE {
    const GUID* InterfaceType;
    USHORT Size;
    USHORT Version;
    void* Interface;
    void* InterfaceSpecificData;
} QUERY_INTERFACE, *PQUERY_INTERFACE;
typedef struct _MOCK_DXGK_OPM_INTERFACE {
    USHORT Size;
    USHORT Version;
    PVOID Context;
    void (*InterfaceReference)(PVOID);
    void (*InterfaceDereference)(PVOID);
    NTSTATUS (*DxgkDdiOPMGetCertificateSize)(PVOID, DXGKMDT_CERTIFICATE_TYPE, PULONG);
    NTSTATUS (*DxgkDdiOPMGetCertificate)(PVOID, DXGKMDT_CERTIFICATE_TYPE, ULONG, PVOID);
    NTSTATUS (*DxgkDdiOPMCreateProtectedOutput)(PVOID, D3DDDI_VIDEO_PRESENT_TARGET_ID, DXGKMDT_OPM_VIDEO_OUTPUT_SEMANTICS, PHANDLE);
    NTSTATUS (*DxgkDdiOPMGetRandomNumber)(PVOID, HANDLE, PDXGKMDT_OPM_RANDOM_NUMBER);
    NTSTATUS (*DxgkDdiOPMSetSigningKeyAndSequenceNumbers)(PVOID, HANDLE, const DXGKMDT_OPM_ENCRYPTED_PARAMETERS*);
    NTSTATUS (*DxgkDdiOPMGetInformation)(PVOID, HANDLE, const DXGKMDT_OPM_GET_INFO_PARAMETERS*, PDXGKMDT_OPM_REQUESTED_INFORMATION);
    NTSTATUS (*DxgkDdiOPMGetCOPPCompatibleInformation)(PVOID, HANDLE, const DXGKMDT_OPM_COPP_COMPATIBLE_GET_INFO_PARAMETERS*, PDXGKMDT_OPM_REQUESTED_INFORMATION);
    NTSTATUS (*DxgkDdiOPMConfigureProtectedOutput)(PVOID, HANDLE, const DXGKMDT_OPM_CONFIGURE_PARAMETERS*, ULONG, const void*);
    NTSTATUS (*DxgkDdiOPMDestroyProtectedOutput)(PVOID, HANDLE);
} DXGK_OPM_INTERFACE;
typedef struct _MOCK_QUERYVIDPNHWCAPABILITY {
    ULONG SourceId, TargetId;
    struct {
        UINT DriverRotation : 1;
        UINT DriverScaling : 1;
        UINT DriverCloning : 1;
        UINT DriverColorConvert : 1;
        UINT DriverLinkedAdapaterOutput : 1;
        UINT DriverRemoteDisplay : 1;
        UINT Reserved : 26;
    } VidPnHWCaps;
} DXGKARG_QUERYVIDPNHWCAPABILITY;
typedef struct _MOCK_PRESENT_MOVE { POINT SourcePoint; RECT DestRect; } MOCK_PRESENT_MOVE;
typedef struct _MOCK_PRESENT_DISPLAYONLY {
    ULONG VidPnSourceId;
    const void* pSource;
    ULONG BytesPerPixel;
    LONG Pitch;
    ULONG Flags;
    ULONG NumMoves;
    const MOCK_PRESENT_MOVE* pMoves;
    ULONG NumDirtyRects;
    const RECT* pDirtyRect;
} DXGKARG_PRESENT_DISPLAYONLY;
static void ExInitializeFastMutex(int* m) { *m = 0; }
static void ExAcquireFastMutex(int* m) { *m = 1; }
static void ExReleaseFastMutex(int* m) { *m = 0; }
static void GuardStage(ULONG s) { (void)s; }
static unsigned copyRectCalls;
static void MockPresentCopyRect(const BC250_DEVICE* Device, const DXGKARG_PRESENT_DISPLAYONLY* Present, RECT Rect)
{ (void)Device; (void)Present; (void)Rect; copyRectCalls++; }
#define CopyRect MockPresentCopyRect
/* ACTUAL_RENDER_ONLY_DISPLAY_GUARDS */
#undef CopyRect

static void TestWddmGc1013DiagGuards(void)
{
    static const BC250_DEVICE_PROFILE phx = {
        BC250_PCI_VENDOR_AMD, 0x15BFu, "Phoenix", "gc_11_0_1",
        BC250_IP_VERSION(11, 0, 1), BC250_IP_VERSION(6, 0, 1), BC250_DCN_NONE,
        1u, 1u, 6u, 12u, 12u, BC250_PLATFORM_GENERIC_AMD, BC250_DISPLAY_NONE,
        BC250_BUDGET_UMA_UNIFIED, BC250_CU_UNLOCK_NONE, 0u, 0x8000ul, 0u, 0u, 0u, BC250_INVENTORY_TABLE, 44u, 1u
    };
    BC250_DEVICE cyanDev, phxDev, nullProfDev;
    BC250_ADAPTER_SAMPLE sample;
    ULONGLONG tok1 = 0, tok2 = 0, tokCyan = 0;

    memset(&cyanDev, 0, sizeof(cyanDev));
    memset(&phxDev, 0, sizeof(phxDev));
    memset(&nullProfDev, 0, sizeof(nullProfDev));
    cyanDev.Profile = &g_Bc250DeviceProfiles[0];
    phxDev.Profile = &phx;

    /* Cyan Skillfish (GC 10.1.3): all 4 diagnostic paths read their full Cyan Skillfish register sets. */
    diagMmioReads = diagWaveBegins = diagWaveEnds = diagVmidReports = diagPagingSlotCalls = 0;
    WddmTimeoutSnapshot(&cyanDev, 10u, 20u, 0u);
    CHECK(diagMmioReads == 21u && diagWaveBegins == 1u && diagWaveEnds == 1u && diagVmidReports == 1u);

    diagMmioReads = diagWaveBegins = diagWaveEnds = 0;
    diagObservedValid = TRUE; diagObservedFence = 0x11u;
    CHECK(WddmSubmitProgress(&cyanDev, &tokCyan) == TRUE && diagMmioReads == 5u && diagWaveBegins == 1u && diagWaveEnds == 1u);

    diagMmioReads = diagPagingSlotCalls = 0;
    WddmPagingTimeoutSnapshot(&cyanDev, 30u, 40u);
    CHECK(diagMmioReads == 19u && diagPagingSlotCalls == 1u);

    diagMmioReads = 0;
    WddmAdapterSample(&cyanDev, &sample);
    CHECK(diagMmioReads == BC250_ADAPTER_SAMPLE_REGISTERS && sample.Read == ((1u << BC250_ADAPTER_SAMPLE_REGISTERS) - 1u));

    /* Phoenix (GC 11.0.1): zero Cyan Skillfish MmioRead / wave-sample calls across all 4 paths. */
    diagMmioReads = diagWaveBegins = diagWaveEnds = diagVmidReports = diagPagingSlotCalls = 0;
    WddmTimeoutSnapshot(&phxDev, 11u, 21u, 0u);
    CHECK(diagMmioReads == 0u && diagWaveBegins == 0u && diagWaveEnds == 0u && diagVmidReports == 0u);

    WddmPagingTimeoutSnapshot(&phxDev, 31u, 41u);
    CHECK(diagMmioReads == 0u && diagPagingSlotCalls == 0u);

    /* WddmSubmitProgress on Phoenix still tracks GfxFenceObserved changes without reading Cyan Skillfish CP regs. */
    diagObservedValid = TRUE; diagObservedFence = 0x22u;
    CHECK(WddmSubmitProgress(&phxDev, &tok1) == TRUE && diagMmioReads == 0u && diagWaveBegins == 0u && diagWaveEnds == 0u);
    diagObservedFence = 0x23u;
    CHECK(WddmSubmitProgress(&phxDev, &tok2) == TRUE && tok2 != tok1 && diagMmioReads == 0u);

    /* WddmAdapterSample on Phoenix leaves sample.Read == 0 (fail-closed unproven) with 0 MmioRead calls. */
    memset(&sample, 0xCC, sizeof(sample));
    WddmAdapterSample(&phxDev, &sample);
    CHECK(diagMmioReads == 0u && sample.Read == 0u && sample.Value[0] == 0u);

    /* NULL profile and NULL device / Token fail closed cleanly. */
    diagMmioReads = diagWaveBegins = diagWaveEnds = 0;
    WddmTimeoutSnapshot(&nullProfDev, 12u, 22u, 0u);
    WddmTimeoutSnapshot(NULL, 13u, 23u, 0u);
    WddmPagingTimeoutSnapshot(&nullProfDev, 32u, 42u);
    WddmPagingTimeoutSnapshot(NULL, 33u, 43u);
    CHECK(diagMmioReads == 0u && diagWaveBegins == 0u && diagWaveEnds == 0u);
    CHECK(WddmSubmitProgress(&nullProfDev, &tok1) == TRUE && diagMmioReads == 0u);
    tok1 = 0xDEADBEEFull;
    CHECK(WddmSubmitProgress(NULL, &tok1) == FALSE && tok1 == 0ull);
    CHECK(WddmSubmitProgress(&cyanDev, NULL) == FALSE);
    memset(&sample, 0xCC, sizeof(sample));
    WddmAdapterSample(&nullProfDev, &sample);
    CHECK(diagMmioReads == 0u && sample.Read == 0u);
    memset(&sample, 0xCC, sizeof(sample));
    WddmAdapterSample(NULL, &sample);
    CHECK(diagMmioReads == 0u && sample.Read == 0u);
    WddmAdapterSample(&cyanDev, NULL);
    CHECK(diagMmioReads == 0u);
}

static void TestEscapeAndIsrMultiGpuGuards(void)
{
    static const BC250_DEVICE_PROFILE phx = {
        BC250_PCI_VENDOR_AMD, 0x15BFu, "Phoenix", "gc_11_0_1",
        BC250_IP_VERSION(11, 0, 1), BC250_IP_VERSION(6, 0, 1), BC250_DCN_NONE,
        1u, 1u, 6u, 12u, 12u, BC250_PLATFORM_GENERIC_AMD, BC250_DISPLAY_NONE,
        BC250_BUDGET_UMA_UNIFIED, BC250_CU_UNLOCK_NONE, 0u, 0x8000ul, 0u, 0u, 0u, BC250_INVENTORY_TABLE, 44u, 1u
    };
    BC250_DEVICE cyanDev, phxDev, nullProfDev, dcn314Dev;
    BC250_IH_FAULT_STATE fault;

    memset(&cyanDev, 0, sizeof(cyanDev));
    memset(&phxDev, 0, sizeof(phxDev));
    memset(&nullProfDev, 0, sizeof(nullProfDev));
    memset(&dcn314Dev, 0, sizeof(dcn314Dev));
    memset(&fault, 0, sizeof(fault));
    cyanDev.Profile = &g_Bc250DeviceProfiles[0];
    cyanDev.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_2_01;
    cyanDev.Connector.Running = 1;
    cyanDev.Connector.Enabled = 1;
    cyanDev.Connector.Hpd.Events = 1u;
    cyanDev.Dxgk.DxgkCbQueueDpc = DiagMockQueueDpc;
    phxDev.Profile = &phx;
    phxDev.DisplayBackend = BC250_DISPLAY_BACKEND_NONE;
    phxDev.Connector.Running = 1;
    phxDev.Connector.Enabled = 1;
    phxDev.Connector.Hpd.Events = 1u;
    phxDev.Dxgk.DxgkCbQueueDpc = DiagMockQueueDpc;
    dcn314Dev.Profile = &phx;
    dcn314Dev.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_3_1_4;
    dcn314Dev.Connector.Running = 1;
    dcn314Dev.Connector.Enabled = 1;
    dcn314Dev.Connector.Hpd.Events = 1u;
    dcn314Dev.Dxgk.DxgkCbQueueDpc = DiagMockQueueDpc;

    /* 1. GfxTraceRlcState: 3 reads on GC 10.1.3; 0 reads on Phoenix / NULL profile / NULL device. */
    diagMmioReads = 0;
    GfxTraceRlcState(&cyanDev, "test");
    CHECK(diagMmioReads == 3u);
    diagMmioReads = 0;
    GfxTraceRlcState(&phxDev, "test");
    GfxTraceRlcState(&nullProfDev, "test");
    GfxTraceRlcState(NULL, "test");
    CHECK(diagMmioReads == 0u);

    /* 2. IhFaultReport: 3 GCVM reads + latch VMID report on GC 10.1.3; 0 reads + vector-only VMID on Phoenix. */
    fault.FirstVa = 0x12340000ull;
    fault.VmId = 7u; /* differs from DiagMockMmioRead latch VMID */
    diagMmioReads = diagVmidReports = 0;
    IhFaultReport(&cyanDev, &fault);
    CHECK(diagMmioReads == 3u && diagVmidReports == 2u);
    diagMmioReads = diagVmidReports = 0;
    IhFaultReport(&phxDev, &fault);
    CHECK(diagMmioReads == 0u && diagVmidReports == 1u);
    diagMmioReads = diagVmidReports = 0;
    IhFaultReport(&nullProfDev, &fault);
    CHECK(diagMmioReads == 0u && diagVmidReports == 1u);
    diagMmioReads = diagVmidReports = 0;
    IhFaultReport(NULL, &fault);
    CHECK(diagMmioReads == 0u && diagVmidReports == 0u);

    /* 3. ConnectorInterrupt: runs HPD ISR on DCN 2.01; returns FALSE with 0 HPD/DPC calls on NONE/DCN 3.1.4/NULL. */
    diagHpdCalls = diagDpcQueues = 0;
    CHECK(ConnectorInterrupt(&cyanDev) == TRUE && diagHpdCalls == 1u && diagDpcQueues == 1u);
    diagHpdCalls = diagDpcQueues = 0;
    CHECK(ConnectorInterrupt(&phxDev) == FALSE && diagHpdCalls == 0u && diagDpcQueues == 0u);
    CHECK(ConnectorInterrupt(&dcn314Dev) == FALSE && diagHpdCalls == 0u && diagDpcQueues == 0u);
    CHECK(ConnectorInterrupt(NULL) == FALSE && diagHpdCalls == 0u && diagDpcQueues == 0u);
}

static void TestRenderOnlyDisplayDdiGuards(void)
{
    BC250_DEVICE dcnDev, roDev;
    DXGK_OPM_INTERFACE opmIface;
    QUERY_INTERFACE qi;
    HANDLE opmHandle = NULL;
    DXGKARG_QUERYVIDPNHWCAPABILITY hwCap;
    DXGKARG_PRESENT_DISPLAYONLY present;
    RECT dirty = { 0, 0, 4, 4 };
    UCHAR fb[64];

    memset(&dcnDev, 0, sizeof(dcnDev));
    memset(&roDev, 0, sizeof(roDev));
    memset(&opmIface, 0, sizeof(opmIface));
    memset(&qi, 0, sizeof(qi));
    memset(&hwCap, 0, sizeof(hwCap));
    memset(&present, 0, sizeof(present));
    memset(fb, 0, sizeof(fb));

    dcnDev.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_2_01;
    dcnDev.DcnCaps = &Bc250DcnCaps201;
    dcnDev.FullWddm = TRUE;
    dcnDev.Started = TRUE;
    dcnDev.SourceVisible = TRUE;
    dcnDev.ModeActive = TRUE;
    dcnDev.Framebuffer = fb;
    dcnDev.Post.Width = 4; dcnDev.Post.Height = 4; dcnDev.Post.Pitch = 16;

    roDev.DisplayBackend = BC250_DISPLAY_BACKEND_NONE;
    roDev.FullWddm = TRUE;
    roDev.Started = TRUE;
    roDev.SourceVisible = TRUE;
    roDev.ModeActive = TRUE;
    roDev.Framebuffer = fb;
    roDev.Post.Width = 4; roDev.Post.Height = 4; roDev.Post.Pitch = 16;

    /* 1. OpmQueryInterface & OpmCreateProtectedOutput: active on DCN 2.01, refused on render-only & NULL. */
    qi.InterfaceType = &GUID_DEVINTERFACE_OPM;
    qi.Size = (USHORT)sizeof(opmIface);
    qi.Version = DXGK_OPM_INTERFACE_VERSION_1;
    qi.Interface = &opmIface;
    CHECK(OpmQueryInterface(&dcnDev, &qi) == STATUS_SUCCESS && opmIface.DxgkDdiOPMCreateProtectedOutput != NULL);
    CHECK(OpmCreateProtectedOutput(&dcnDev, BC250_CHILD_UID, OPM_SEMANTICS_OPM, &opmHandle) == STATUS_SUCCESS && opmHandle != NULL);
    CHECK(OpmDestroyProtectedOutput(&dcnDev, opmHandle) == STATUS_SUCCESS);
    CHECK(OpmCreateProtectedOutput(&dcnDev, BC250_CHILD_UID + 1u, OPM_SEMANTICS_OPM, &opmHandle) == OPM_STATUS_INVALID_TARGET);

    memset(&opmIface, 0, sizeof(opmIface));
    CHECK(OpmQueryInterface(&roDev, &qi) == STATUS_NOT_SUPPORTED && opmIface.DxgkDdiOPMCreateProtectedOutput == NULL);
    CHECK(OpmQueryInterface(NULL, &qi) == STATUS_NOT_SUPPORTED);
    CHECK(OpmQueryInterface(&dcnDev, NULL) == STATUS_NOT_SUPPORTED);
    opmHandle = (HANDLE)(uintptr_t)0x5A5A5A5Aull;
    CHECK(OpmCreateProtectedOutput(&roDev, BC250_CHILD_UID, OPM_SEMANTICS_OPM, &opmHandle) == STATUS_GRAPHICS_OPM_NOT_SUPPORTED &&
          opmHandle == (HANDLE)(uintptr_t)0x5A5A5A5Aull && roDev.Opm.Outputs.Created == 0u);
    CHECK(OpmCreateProtectedOutput(NULL, BC250_CHILD_UID, OPM_SEMANTICS_OPM, &opmHandle) == STATUS_INVALID_PARAMETER);
    CHECK(OpmCreateProtectedOutput(&dcnDev, BC250_CHILD_UID, OPM_SEMANTICS_OPM, NULL) == STATUS_INVALID_PARAMETER);

    /* 2. Bc250QueryVidPnHWCapability: DriverRotation=1 on DCN 2.01 full WDDM, STATUS_NOT_SUPPORTED + zeroed on render-only. */
    CHECK(Bc250QueryVidPnHWCapability(&dcnDev, &hwCap) == STATUS_SUCCESS && hwCap.VidPnHWCaps.DriverRotation == 1u);
    hwCap.VidPnHWCaps.DriverRotation = 1u;
    CHECK(Bc250QueryVidPnHWCapability(&roDev, &hwCap) == STATUS_NOT_SUPPORTED && hwCap.VidPnHWCaps.DriverRotation == 0u);
    CHECK(Bc250QueryVidPnHWCapability(NULL, &hwCap) == STATUS_INVALID_PARAMETER);
    CHECK(Bc250QueryVidPnHWCapability(&dcnDev, NULL) == STATUS_INVALID_PARAMETER);

    /* 3. Bc250PresentDisplayOnly: copies on DCN 2.01, STATUS_NOT_SUPPORTED + 0 copies on render-only. */
    present.VidPnSourceId = 0u;
    present.pSource = fb;
    present.BytesPerPixel = 4u;
    present.Pitch = 16;
    present.NumDirtyRects = 1u;
    present.pDirtyRect = &dirty;
    copyRectCalls = 0u;
    CHECK(Bc250PresentDisplayOnly(&dcnDev, &present) == STATUS_SUCCESS && copyRectCalls == 1u && dcnDev.DisplayOnlyPresents == 1);
    copyRectCalls = 0u;
    CHECK(Bc250PresentDisplayOnly(&roDev, &present) == STATUS_NOT_SUPPORTED && copyRectCalls == 0u && roDev.DisplayOnlyPresents == 0);
    CHECK(Bc250PresentDisplayOnly(NULL, &present) == STATUS_INVALID_PARAMETER);
    CHECK(Bc250PresentDisplayOnly(&dcnDev, NULL) == STATUS_INVALID_PARAMETER);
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
    TestClockTscAndVramTopReserved();
    TestCyanSkillfishMmioGuards();
    TestWddm29ApertureAndGfxGuards();
    TestWddmGc1013DiagGuards();
    TestEscapeAndIsrMultiGpuGuards();
    TestRenderOnlyDisplayDdiGuards();
    printf("%s hw_limits_test: %u checks, %u failures\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
