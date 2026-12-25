/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Unified per-device profile table keyed by PCI (VendorId, DeviceId). Pure C, WDK-free so both
 * KMD and host unit tests compile the exact same table and lookup helpers. */
#ifndef BC250_DEVICE_PROFILE_H
#define BC250_DEVICE_PROFILE_H

#include "asic_ip.h"      /* BC250_IP_VERSION, BC250_QRESET_CAP_* */
#include "dcn_caps.h"     /* enum BC250_DCN_VERSION */

#define BC250_PCI_VENDOR_AMD 0x1002u

/* High-level platform classification. Extensible for future desktop/APU GPUs without #ifdefs. */
typedef enum _BC250_PLATFORM_KIND {
    BC250_PLATFORM_UNKNOWN = 0,
    BC250_PLATFORM_BC250 = 1,          /* ASRock BC-250 (Cyan Skillfish 2, 1002:13FE) */
    BC250_PLATFORM_PS5_OBERON = 2,     /* Sony PS5 Fat/Slim (Oberon / Cyan Skillfish) */
    BC250_PLATFORM_PS5_VIOLA = 3,      /* Sony PS5 Pro (Viola, RDNA3-hybrid 60 CU) */
    BC250_PLATFORM_GENERIC_AMD = 4     /* Reserved for future RDNA2/3/4 desktop/APU rows */
} BC250_PLATFORM_KIND;

/* Display output ownership route. */
typedef enum _BC250_DISPLAY_ROUTE {
    BC250_DISPLAY_NONE = 0,            /* No display programming admitted */
    BC250_DISPLAY_DIRECT_DCN = 1,      /* Direct DCN/ATOM DP & HDMI (connector_link.c / hdmi_link.c) */
    BC250_DISPLAY_EXTERNAL_BRIDGE = 2  /* External HDMI bridge (FLAVA3 / VERDE via DISPLAY_BRIDGE_OPS) */
} BC250_DISPLAY_ROUTE;

/* VidMm aperture NonLocalBudgetGroup default policy. */
typedef enum _BC250_MEMORY_BUDGET_POLICY {
    BC250_BUDGET_DISCRETE_SPLIT = 0,   /* Aperture NonLocalBudgetGroup = 1 (BC-250 default, K48 / trial 211) */
    BC250_BUDGET_UMA_UNIFIED = 1       /* Aperture NonLocalBudgetGroup = 0 (PS5 unified local budget) */
} BC250_MEMORY_BUDGET_POLICY;

/* CU unlock mechanism policy for cumode.c and bc250_cu_mode.c. */
typedef enum _BC250_CU_UNLOCK_POLICY {
    BC250_CU_UNLOCK_NONE = 0,               /* Never run GFX10.1.3 WGP unlocker (e.g., Viola 60 CU, RDNA3/4) */
    BC250_CU_UNLOCK_GFX1013_SPI_ZERO_HI = 1,/* BC-250: unused SPI WGP_MASK bits [15:wgps] must be 0 */
    BC250_CU_UNLOCK_GFX1013_SPI_RESET_HI = 2/* PS5 Oberon: unused SPI WGP_MASK bits [15:wgps] may be all-1 (0xFFE0) */
} BC250_CU_UNLOCK_POLICY;

/* Where the versions of the hardware blocks of a chip come from (inventory.c). A row that says nothing has the table. */
typedef enum _BC250_INVENTORY_SOURCE {
    BC250_INVENTORY_TABLE = 0,         /* The IP discovery table: 10 KiB of video memory, 64 KiB below its end, through the
                                        * index pair mmMM_INDEX, mmMM_INDEX_HI and mmMM_DATA. The start needs a good one,
                                        * and its blocks must be the ones that the driver has code for. */
    BC250_INVENTORY_FIXED = 1          /* The row itself: amdgpu has a list for the chip and reads no table from it */
} BC250_INVENTORY_SOURCE;

/* What the PCI bus says about one function. Subsystem is configuration dword 0x2C: the subsystem vendor in the low
 * half, the subsystem in the high half. A hardware ID of Windows writes the same number after SUBSYS_. */
typedef struct _BC250_PCI_IDENTITY {
    unsigned Vendor;
    unsigned Device;
    unsigned Subsystem;
    unsigned Revision;
} BC250_PCI_IDENTITY;

/* The conditions of a row beyond its vendor and device. A row without a condition takes every board of the chip. */
#define BC250_MATCH_SUBSYSTEM 0x1u     /* BC250_DEVICE_PROFILE.Subsystem must be equal */
#define BC250_MATCH_REVISION  0x2u     /* BC250_DEVICE_PROFILE.Revision must be equal */

/* The ordered start of one chip family. A row whose block versions have none is a known name, not a known chip. */
typedef enum _BC250_START_PROCEDURE {
    BC250_PROCEDURE_NONE = 0,
    BC250_PROCEDURE_GC_10_1_3 = 1      /* pnp.c Bc250StartDevice: GC 10.1.3, SDMA 5.0.1, DCN 2.01 */
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    , BC250_PROCEDURE_GC_11_0_1 = 2    /* pnp.c Bc250StartDevice: GC 11.0.1, SDMA 6.0.1, DCN 3.1.4 (Phoenix) */
#endif
} BC250_START_PROCEDURE;

typedef struct _BC250_DEVICE_PROFILE {
    unsigned short PciVendor;          /* 0x1002 */
    unsigned short PciDevice;          /* PCI device ID */
    const char*    ChipName;           /* ASCII name for the log, and for hwinfo.c where the chip table has none. In each row */
    const char*    FirmwarePrefix;     /* e.g. "cyan_skillfish2", "viola" (NULL if discovery-driven) */

    /* Silicon / IP versions (BC250_IP_VERSION(maj, min, rev), 0 if unverified/not applicable) */
    unsigned GcVersion;
    unsigned SdmaVersion;
    unsigned DcnVersion;               /* enum BC250_DCN_VERSION */

    /* Shader topology bounds */
    unsigned ShaderEngines;            /* max_shader_engines */
    unsigned ShPerSe;                  /* max_sh_per_se */
    unsigned WgpsPerSa;                /* WGPs per shader array (max_cu_per_sh / 2) */
    unsigned StockCus;                 /* Expected stock active CUs (informational / logging) */
    unsigned MaxCus;                   /* Physical maximum CUs (ShaderEngines * ShPerSe * WgpsPerSa * 2) */

    /* Per-device policy selectors */
    BC250_PLATFORM_KIND        PlatformKind;
    BC250_DISPLAY_ROUTE        DisplayRoute;
    BC250_MEMORY_BUDGET_POLICY BudgetPolicy;
    BC250_CU_UNLOCK_POLICY     CuUnlockPolicy;
    unsigned                   QueueResetMeasuredCaps; /* BC250_QRESET_CAP_* proven on this exact PCI ID */
    unsigned long              DefaultDpAudioN;        /* Default DP_SEC_AUD_N (0x8000ul) */

    /* Conditions of the row (BC250_MATCH_*). A row that leaves them out has none. */
    unsigned MatchFlags;
    unsigned Subsystem;                /* as BC250_PCI_IDENTITY.Subsystem, with BC250_MATCH_SUBSYSTEM */
    unsigned Revision;                 /* with BC250_MATCH_REVISION */
    BC250_INVENTORY_SOURCE Inventory;
    /* DMA / IOMMU edge policy (zero-default keeps legacy 48-bit non-remapped rows unchanged). */
    unsigned DmaAddressBits;           /* 0 -> 48-bit hardware PTE ceiling; 44 for Phoenix GMC DMA mask */
    unsigned DmaRemappingCapable;      /* 0 -> legacy identity DMA; 1 -> WDDM 2.9 IOMMU/ADL caps */
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    unsigned InventoryOnly;            /* 1 saves the table and ends the start before any programming */
#endif
} BC250_DEVICE_PROFILE;

static const BC250_DEVICE_PROFILE g_Bc250DeviceProfiles[] = {
    /* ASRock BC-250 (Cyan Skillfish 2): direct DCN201, discrete split budget, SPI_ZERO_HI CU unlock, M943 SDMA reset. */
    {
        BC250_PCI_VENDOR_AMD, 0x13FEu, "Cyan Skillfish", "cyan_skillfish2",
        BC250_IP_VERSION(10, 1, 3), BC250_IP_VERSION(5, 0, 1), BC250_DCN_2_01,
        2u, 2u, 5u, 24u, 40u,
        BC250_PLATFORM_BC250, BC250_DISPLAY_DIRECT_DCN,
        BC250_BUDGET_DISCRETE_SPLIT, BC250_CU_UNLOCK_GFX1013_SPI_ZERO_HI,
        BC250_QRESET_CAP_SDMA, 0x8000ul
    },
    /* Sony PS5 Fat/Slim (Oberon / Cyan Skillfish): external HDMI bridge, UMA unified budget, SPI_RESET_HI CU unlock. */
    {
        BC250_PCI_VENDOR_AMD, 0x13FCu, "Oberon", "cyan_skillfish2",
        BC250_IP_VERSION(10, 1, 3), BC250_IP_VERSION(5, 0, 1), BC250_DCN_2_01,
        2u, 2u, 5u, 36u, 40u,
        BC250_PLATFORM_PS5_OBERON, BC250_DISPLAY_EXTERNAL_BRIDGE,
        BC250_BUDGET_UMA_UNIFIED, BC250_CU_UNLOCK_GFX1013_SPI_RESET_HI,
        0u, 0x8000ul, 0u, 0u, 0u, BC250_INVENTORY_FIXED
    },
    {
        BC250_PCI_VENDOR_AMD, 0x13DBu, "Oberon", "cyan_skillfish2",
        BC250_IP_VERSION(10, 1, 3), BC250_IP_VERSION(5, 0, 1), BC250_DCN_2_01,
        2u, 2u, 5u, 36u, 40u,
        BC250_PLATFORM_PS5_OBERON, BC250_DISPLAY_EXTERNAL_BRIDGE,
        BC250_BUDGET_UMA_UNIFIED, BC250_CU_UNLOCK_GFX1013_SPI_RESET_HI,
        0u, 0x8000ul, 0u, 0u, 0u, BC250_INVENTORY_FIXED
    },
    {
        BC250_PCI_VENDOR_AMD, 0x13F9u, "Oberon", "cyan_skillfish2",
        BC250_IP_VERSION(10, 1, 3), BC250_IP_VERSION(5, 0, 1), BC250_DCN_2_01,
        2u, 2u, 5u, 36u, 40u,
        BC250_PLATFORM_PS5_OBERON, BC250_DISPLAY_EXTERNAL_BRIDGE,
        BC250_BUDGET_UMA_UNIFIED, BC250_CU_UNLOCK_GFX1013_SPI_RESET_HI,
        0u, 0x8000ul, 0u, 0u, 0u, BC250_INVENTORY_FIXED
    },
    {
        BC250_PCI_VENDOR_AMD, 0x13FAu, "Oberon", "cyan_skillfish2",
        BC250_IP_VERSION(10, 1, 3), BC250_IP_VERSION(5, 0, 1), BC250_DCN_2_01,
        2u, 2u, 5u, 36u, 40u,
        BC250_PLATFORM_PS5_OBERON, BC250_DISPLAY_EXTERNAL_BRIDGE,
        BC250_BUDGET_UMA_UNIFIED, BC250_CU_UNLOCK_GFX1013_SPI_RESET_HI,
        0u, 0x8000ul, 0u, 0u, 0u, BC250_INVENTORY_FIXED
    },
    {
        BC250_PCI_VENDOR_AMD, 0x13FBu, "Oberon", "cyan_skillfish2",
        BC250_IP_VERSION(10, 1, 3), BC250_IP_VERSION(5, 0, 1), BC250_DCN_2_01,
        2u, 2u, 5u, 36u, 40u,
        BC250_PLATFORM_PS5_OBERON, BC250_DISPLAY_EXTERNAL_BRIDGE,
        BC250_BUDGET_UMA_UNIFIED, BC250_CU_UNLOCK_GFX1013_SPI_RESET_HI,
        0u, 0x8000ul, 0u, 0u, 0u, BC250_INVENTORY_FIXED
    },
    /* Sony PS5 Pro (Viola, 60 CU): external HDMI bridge, UMA unified budget, CU unlocker strictly disabled.
     * IP versions and firmware prefix stay unverified (0/NULL) until measured on Viola hardware. */
    {
        BC250_PCI_VENDOR_AMD, 0x13DAu, "Viola", NULL,
        0u, 0u, BC250_DCN_NONE,
        2u, 2u, 8u, 60u, 64u,
        BC250_PLATFORM_PS5_VIOLA, BC250_DISPLAY_EXTERNAL_BRIDGE,
        BC250_BUDGET_UMA_UNIFIED, BC250_CU_UNLOCK_NONE,
        0u, 0x8000ul
    },
    {
        BC250_PCI_VENDOR_AMD, 0x13DCu, "Viola", NULL,
        0u, 0u, BC250_DCN_NONE,
        2u, 2u, 8u, 60u, 64u,
        BC250_PLATFORM_PS5_VIOLA, BC250_DISPLAY_EXTERNAL_BRIDGE,
        BC250_BUDGET_UMA_UNIFIED, BC250_CU_UNLOCK_NONE,
        0u, 0x8000ul
    },
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
#ifdef AMDGPU_WDDM_PHOENIX_KMD
    /* Lenovo Legion Go (Phoenix, 1002:15BF, SUBSYS 17AA:3812, REV 04): lab Phoenix KMD build.
     * Uses GC 11.0.1 / SDMA 6.0.1 / DCN 3.1.4 start procedure (BC250_PROCEDURE_GC_11_0_1).
     * Absent from release builds and unchanged in default lab builds without AMDGPU_WDDM_PHOENIX_KMD. */
    {
        BC250_PCI_VENDOR_AMD, 0x15BFu, "Phoenix", NULL,
        BC250_IP_VERSION(11, 0, 1), BC250_IP_VERSION(6, 0, 1), BC250_DCN_3_1_4,
        1u, 2u, 3u, 12u, 12u,
        BC250_PLATFORM_GENERIC_AMD, BC250_DISPLAY_DIRECT_DCN,
        BC250_BUDGET_DISCRETE_SPLIT, BC250_CU_UNLOCK_NONE,
        0u, 0x8000ul,
        BC250_MATCH_SUBSYSTEM | BC250_MATCH_REVISION,
        0x381217AAu, 0x04u,
        BC250_INVENTORY_TABLE,
        44u, 1u,
        0u
    },
#else
    /* Lenovo Legion Go (Phoenix, 1002:15BF, SUBSYS 17AA:3812, REV 04): lab-only inventory capture.
     * Reads the IP discovery table via the fixed pre-discovery registers, writes the binary report and
     * access recording, and ends StartDevice deliberately with STATUS_REQUEST_ABORTED before any GPU
     * programming. Absent from release builds so release rejects 1002:15BF before any hardware access. */
    {
        BC250_PCI_VENDOR_AMD, 0x15BFu, "Phoenix", NULL,
        0u, 0u, BC250_DCN_NONE,
        0u, 0u, 0u, 0u, 0u,
        BC250_PLATFORM_GENERIC_AMD, BC250_DISPLAY_NONE,
        BC250_BUDGET_UMA_UNIFIED, BC250_CU_UNLOCK_NONE,
        0u, 0x8000ul,
        BC250_MATCH_SUBSYSTEM | BC250_MATCH_REVISION,
        0x381217AAu, 0x04u,
        BC250_INVENTORY_TABLE,
        44u, 1u,
        1u
    },
#endif
#endif
};

static __inline const BC250_DEVICE_PROFILE* Bc250DeviceProfileLookup(
    const BC250_DEVICE_PROFILE* rows, unsigned count,
    unsigned vendor, unsigned device)
{
    unsigned i;
    if (!rows || vendor > 0xFFFFu || device > 0xFFFFu) return 0;
    for (i = 0; i < count; i++) {
        if ((unsigned)rows[i].PciVendor == vendor && (unsigned)rows[i].PciDevice == device)
            return &rows[i];
    }
    return 0;
}

/* 1 when the vendor, the device and the conditions of the row all hold for this function. */
static __inline int Bc250DeviceProfileTakes(const BC250_DEVICE_PROFILE* row, const BC250_PCI_IDENTITY* id)
{
    if ((unsigned)row->PciVendor != id->Vendor || (unsigned)row->PciDevice != id->Device) return 0;
    if ((row->MatchFlags & BC250_MATCH_SUBSYSTEM) != 0u && row->Subsystem != id->Subsystem) return 0;
    if ((row->MatchFlags & BC250_MATCH_REVISION) != 0u && row->Revision != id->Revision) return 0;
    return 1;
}

/* The first row that takes this function, or NULL. Of two rows that can take the same function the narrower one stands
 * first, else it is never the answer (device_admission_test.c checks the table). */
static __inline const BC250_DEVICE_PROFILE* Bc250DeviceProfileMatch(
    const BC250_DEVICE_PROFILE* rows, unsigned count, const BC250_PCI_IDENTITY* id)
{
    unsigned i;
    if (!rows || !id) return 0;
    for (i = 0; i < count; i++)
        if (Bc250DeviceProfileTakes(&rows[i], id)) return &rows[i];
    return 0;
}

/* The start procedure for the block versions of a row. The versions select it and not a field of the row, so a new
 * row cannot start hardware for which nobody wrote a procedure. A procedure programs the shader topology of the row
 * (gfx.c, cumode.c), so a row that leaves one of these three numbers at zero has no procedure either. */
static __inline BC250_START_PROCEDURE Bc250StartProcedureOf(const BC250_DEVICE_PROFILE* row)
{
    if (!row || row->ShaderEngines == 0u || row->ShPerSe == 0u || row->WgpsPerSa == 0u) return BC250_PROCEDURE_NONE;
    if (row->GcVersion == BC250_IP_VERSION(10, 1, 3) && row->SdmaVersion == BC250_IP_VERSION(5, 0, 1) &&
        row->DcnVersion == BC250_DCN_2_01) return BC250_PROCEDURE_GC_10_1_3;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (row->GcVersion == BC250_IP_VERSION(11, 0, 1) && row->SdmaVersion == BC250_IP_VERSION(6, 0, 1) &&
        row->DcnVersion == BC250_DCN_3_1_4) return BC250_PROCEDURE_GC_11_0_1;
#endif
    return BC250_PROCEDURE_NONE;
}

/* Pure VidMm aperture budget decision (wddm.c QUERYSEGMENT4).
 * Returns 1 (NonLocalBudgetGroup = 1, split) or 0 (NonLocalBudgetGroup = 0, unified UMA).
 *   umaOverridePresent == 0: follow profile->BudgetPolicy.
 *   umaOverridePresent != 0: umaOverrideValue == 0 forces split (1); nonzero forces unified (0).
 *   On BC-250 with no override: always returns 1 (bit-for-bit invariant). */
static __inline unsigned Bc250ApertureNonLocalBudgetGroup(
    const BC250_DEVICE_PROFILE* profile,
    int umaOverridePresent,
    unsigned umaOverrideValue)
{
    if (umaOverridePresent != 0)
        return umaOverrideValue == 0u ? 1u : 0u;
    if (profile == 0)
        return 1u;
    return profile->BudgetPolicy == BC250_BUDGET_UMA_UNIFIED ? 0u : 1u;
}

/* Effective GPU/IOMMU system-memory DMA address width in bits (zero defaults to 48-bit). */
static __inline unsigned Bc250DeviceProfileDmaAddressBits(const BC250_DEVICE_PROFILE* row)
{
    if (!row || row->DmaAddressBits == 0u) return 48u;
    if (row->DmaAddressBits < 16u) return 16u;
    if (row->DmaAddressBits > 48u) return 48u;
    return row->DmaAddressBits;
}

/* Nonzero when the admitted profile row opts into WDDM 2.9 IOMMU / DMA-remapping caps. */
static __inline int Bc250DeviceProfileDmaRemappingCapable(const BC250_DEVICE_PROFILE* row)
{
    return (row != 0 && row->DmaRemappingCapable != 0u) ? 1 : 0;
}

/* Nonzero iff the admitted profile uses the Cyan Skillfish (GC 10.1.3) BAR5 register tables
 * (mmio.c g_Mmio*Allow) and GC/NBIO 2.3 VRAM and bring-up paths. Non-GC-10.1.3 families still
 * map BAR5 for family-agnostic paths (such as MmioReadClockTsc and IP discovery) while every
 * Cyan Skillfish register-table accessor and bring-up owner fails closed. */
static __inline int Bc250DeviceProfileHasCyanSkillfishMmio(const BC250_DEVICE_PROFILE* row)
{
    return (row != 0 && row->GcVersion == BC250_IP_VERSION(10, 1, 3)) ? 1 : 0;
}

#endif
