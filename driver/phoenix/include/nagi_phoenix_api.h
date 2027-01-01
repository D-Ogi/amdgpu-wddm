/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Nagi Phoenix isolated library boundary (ADR 0022).
 *
 * Plain C types only. No struct amdgpu_device, no Linux kernel headers,
 * and no WDK headers cross this boundary. All exported symbols carry
 * the nagi_phx_ prefix so Phoenix objects never collide with BC-250
 * kernel objects when linked into one driver binary.
 */
#ifndef NAGI_PHOENIX_API_H
#define NAGI_PHOENIX_API_H

#if defined(_KERNEL_MODE) && defined(_MSC_VER) && !defined(__clang__)
#include <stddef.h>
typedef unsigned char      uint8_t;
typedef unsigned short     uint16_t;
typedef unsigned int       uint32_t;
typedef unsigned long long uint64_t;
typedef signed char        int8_t;
typedef short              int16_t;
typedef int                int32_t;
typedef long long          int64_t;
#if !defined(__cplusplus) && !defined(__bool_true_false_are_defined)
typedef _Bool bool;
#define true  1
#define false 0
#define __bool_true_false_are_defined 1
#endif
#else
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define NAGI_PHX_API_VERSION 2u

/* Target family constants (Phoenix / Lenovo Legion Go 1002:15BF rev 0x04). */
#define NAGI_PHX_PCI_VENDOR_AMD      0x1002u
#define NAGI_PHX_PCI_DEVICE_PHOENIX  0x15BFu
#define NAGI_PHX_PCI_SUBSYS_VENDOR   0x17AAu
#define NAGI_PHX_PCI_SUBSYS_DEVICE   0x3812u
#define NAGI_PHX_PCI_REVISION_LEGION 0x04u

/* Standardized IRQL levels mirroring Windows PASSIVE / APC / DISPATCH / DIRQL. */
#define NAGI_PHX_IRQL_PASSIVE  0u
#define NAGI_PHX_IRQL_APC      1u
#define NAGI_PHX_IRQL_DISPATCH 2u
#define NAGI_PHX_IRQL_DIRQL    3u

/* Return codes (0 = success, negative = failure). */
#define NAGI_PHX_OK              0
#define NAGI_PHX_ERR_INVALID    -22   /* -EINVAL */
#define NAGI_PHX_ERR_NOMEM      -12   /* -ENOMEM */
#define NAGI_PHX_ERR_IO         -5    /* -EIO */
#define NAGI_PHX_ERR_NODEV      -19   /* -ENODEV */
#define NAGI_PHX_ERR_BUSY       -16   /* -EBUSY */
#define NAGI_PHX_ERR_NOSPC      -28   /* -ENOSPC */
#define NAGI_PHX_ERR_TIMEOUT    -110  /* -ETIMEDOUT */
#define NAGI_PHX_ERR_NOTSUPP    -95   /* -EOPNOTSUPP */
#define NAGI_PHX_ERR_OVERFLOW   -75   /* -EOVERFLOW */
#define NAGI_PHX_ERR_IRQL       -1001
#define NAGI_PHX_ERR_ALLOWLIST  -1002
#define NAGI_PHX_ERR_NOT_READY  -1003 /* "Not readable now" (distinct from idle) */
#define NAGI_PHX_ERR_TRAP       -1004
#define NAGI_PHX_ERR_GART_LOSS  -1005
#define NAGI_PHX_ERR_MSI_COUNT  -1006

/* Full AMD IP version word matching Linux drivers/gpu/drm/amd/amdgpu/amdgpu_ip.h:78-86:
 * IP_VERSION(mj, mn, rv) = ((mj << 24) | (mn << 16) | (rv << 8)), e.g. GC 11.0.1 = 0x0B000100u. */
#define NAGI_PHX_IP_VER(maj, min, rev) \
    ((((uint32_t)(maj) & 0xFFu) << 24) | (((uint32_t)(min) & 0xFFu) << 16) | (((uint32_t)(rev) & 0xFFu) << 8))

/* Hardware IP discovery IDs matching Linux drivers/gpu/drm/amd/include/soc15_hw_ip.h. */
#define NAGI_PHX_HWID_MP1    1u
#define NAGI_PHX_HWID_SMUIO  4u
#define NAGI_PHX_HWID_GC     11u
#define NAGI_PHX_HWID_VCN    12u
#define NAGI_PHX_HWID_MMHUB  34u
#define NAGI_PHX_HWID_ATHUB  35u
#define NAGI_PHX_HWID_OSSSYS 40u
#define NAGI_PHX_HWID_HDP    41u
#define NAGI_PHX_HWID_SDMA0  42u
#define NAGI_PHX_HWID_LSDMA  91u
#define NAGI_PHX_HWID_NBIF   108u
#define NAGI_PHX_HWID_MP0    255u
#define NAGI_PHX_HWID_DMU    271u

/* Hub identifiers matching Linux AMDGPU_GFXHUB(0) and AMDGPU_MMHUB0(0). */
#define NAGI_PHX_HUB_GFX0  0u
#define NAGI_PHX_HUB_MM0   8u

/* IH client / IRQ source IDs verified at compile time against Linux v7.3 headers
 * (soc15_ih_clientid.h & ivsrcid/gfx/irqsrcs_gfx_11_0_0.h). */
#define NAGI_PHX_IH_CLIENTID_DCN       0x04u /* SOC21_IH_CLIENTID_DCN (DCN 3.1.4 HPD/VSync) */
#define NAGI_PHX_IH_CLIENTID_GFX       0x0Au /* SOC21_IH_CLIENTID_GFX (UTCL2 + SDMA6) */
#define NAGI_PHX_IH_CLIENTID_VCN       0x10u /* SOC15_IH_CLIENTID_VCN (VCN 4.0.2 unified) */
#define NAGI_PHX_IH_CLIENTID_VMC       0x12u /* SOC21_IH_CLIENTID_VMC (MMHUB VM fault) */
#define NAGI_PHX_IH_CLIENTID_GRBM_CP   0x14u /* SOC21_IH_CLIENTID_GRBM_CP (CP EOP & CP faults) */
#define NAGI_PHX_IH_CLIENTID_DF        0x17u /* SOC21_IH_CLIENTID_DF (DF fault) */
#define NAGI_PHX_IRQSRC_VM_FAULT       0u    /* UTCL2 / VMC / DF fault src_id */
#define NAGI_PHX_IRQSRC_DCN_HPD        0x09u /* DCN_1_0__SRCID__DC_HPD1_INT (ctx 0..4 long, 6..10 RX) */
#define NAGI_PHX_IRQSRC_DCN_VUPDATE_FIRST 0x57u /* OTG0..3 VUPDATE_NO_LOCK (single-owner DIRQL) */
#define NAGI_PHX_IRQSRC_DCN_VUPDATE_LAST  0x5Au
#define NAGI_PHX_IRQSRC_SDMA_TRAP      49u   /* GFX_11_0_0__SRCID__SDMA_TRAP (0x31) */
#define NAGI_PHX_IRQSRC_SDMA_FENCE     67u   /* GFX_11_0_0__SRCID__SDMA_FENCE (0x43) */
#define NAGI_PHX_IRQSRC_VCN_UNIFIED    119u  /* VCN_4_0__SRCID__UVD_ENC_GENERAL_PURPOSE (0x77) */
#define NAGI_PHX_IRQSRC_CP_EOP         181u  /* GFX_11_0_0__SRCID__CP_EOP_INTERRUPT (0xB5) */
#define NAGI_PHX_IRQSRC_CP_BAD_OP      183u  /* GFX_11_0_0__SRCID__CP_BAD_OPCODE_ERROR (0xB7) */
#define NAGI_PHX_IRQSRC_CP_PRIV_REG    184u  /* GFX_11_0_0__SRCID__CP_PRIV_REG_FAULT (0xB8) */
#define NAGI_PHX_IRQSRC_CP_PRIV_INST   185u  /* GFX_11_0_0__SRCID__CP_PRIV_INSTR_FAULT (0xB9) */

/* Partial sub-stage bitmasks recorded in NagiPhxAcquireJournal.last_substage_mask. */
#define NAGI_PHX_SUBSTAGE_NBIO_HDP_REMAPPED     (1u << 0)
#define NAGI_PHX_SUBSTAGE_NBIO_MC_ENABLED       (1u << 1)
#define NAGI_PHX_SUBSTAGE_NBIO_DOORBELL_ENABLED (1u << 2)
#define NAGI_PHX_SUBSTAGE_NBIO_SELFRING_ENABLED (1u << 3)
#define NAGI_PHX_SUBSTAGE_NBIO_INIT_REGS        (1u << 4)
#define NAGI_PHX_SUBSTAGE_IH_RING0_INIT         (1u << 0)
#define NAGI_PHX_SUBSTAGE_IH_SOFT_INIT          (1u << 1)
#define NAGI_PHX_SUBSTAGE_IH_IRQ_ENABLED        (1u << 2)

/* Queue types for M5 multi-IB submission, fence readback, and legacy reset. */
#define NAGI_PHX_QUEUE_GFX     0u
#define NAGI_PHX_QUEUE_COMPUTE 1u
#define NAGI_PHX_QUEUE_SDMA    2u
#define NAGI_PHX_QUEUE_VCN     3u
#define NAGI_PHX_MAX_SUBMIT_IBS 16u

/* Optional per-submit barrier and context-reload flags for nagi_phx_queue_submit_ibs_ex. */
#define NAGI_PHX_SUBMIT_PIPELINE_SYNC (1u << 0)
#define NAGI_PHX_SUBMIT_MEM_SYNC      (1u << 1)
#define NAGI_PHX_SUBMIT_CTX_SWITCH    (1u << 2)

/* Limits. */
#define NAGI_PHX_MAX_BASES         8u
#define NAGI_PHX_MAX_IP_ROWS       32u
#define NAGI_PHX_MAX_RESERVED      16u
#define NAGI_PHX_MAX_FW_SECTIONS   32u
#define NAGI_PHX_MAX_PSP_CMDS      32u
#define NAGI_PHX_ESCAPE_PSP_CMDS   16u
#define NAGI_PHX_TRAP_NAME_MAX     96u
#define NAGI_PHX_MAX_JOURNAL_STEPS 16u
#define NAGI_PHX_PSP_FIXED_STAGING 0x200000u /* 2 MiB */

/* Opaque per-adapter handle (zero global mutable state across instances). */
typedef struct NagiPhxAdapter NagiPhxAdapter;

/* Reserved VRAM / framebuffer range that must never be overwritten (ADR 0022). */
typedef struct NagiPhxRange {
    uint64_t start;
    uint64_t size;
} NagiPhxRange;

/* MSI message-count provenance (DXGK_DEVICE_INFO.TranslatedResourceList lacks Raw.MessageCount;
 * never fabricate msi_message_count = 1 from the INF cap alone). */
typedef enum NagiPhxMsiCountState {
    NAGI_PHX_MSI_COUNT_UNKNOWN         = 0,
    NAGI_PHX_MSI_COUNT_VERIFIED        = 1,
    NAGI_PHX_MSI_COUNT_LINE_OR_INVALID = 2
} NagiPhxMsiCountState;

/* Three-state harvest status (zero-initialized value is UNKNOWN, never PRESENT). */
typedef enum NagiPhxHarvestState {
    NAGI_PHX_HARVEST_UNKNOWN   = 0,
    NAGI_PHX_HARVEST_PRESENT   = 1,
    NAGI_PHX_HARVEST_HARVESTED = 2
} NagiPhxHarvestState;

/* Single source of truth for one IP discovery row (die, hw_id, instance, version, harvest, bases). */
typedef struct NagiPhxIpRow {
    uint16_t die;
    uint16_t hw_id;      /* NAGI_PHX_HWID_* (soc15_hw_ip.h) */
    uint8_t  instance;
    uint8_t  harvest;    /* NagiPhxHarvestState (0=UNKNOWN, 1=PRESENT, 2=HARVESTED) */
    uint8_t  base_count; /* Number of valid entries in bases[] (0..NAGI_PHX_MAX_BASES) */
    uint8_t  reserved;
    uint32_t version;    /* Full NAGI_PHX_IP_VER(maj, min, rev) word */
    uint32_t bases[NAGI_PHX_MAX_BASES];
} NagiPhxIpRow;

/* Per-adapter inventory passed across the boundary (plain C, no PCI ID lookups after admission).
 * Note: the full M3 raw discovery read, checksum check, and report are produced by the common
 * Windows/M1 layer before creating a Phoenix adapter. */
typedef struct NagiPhxInventory {
    uint16_t vendor_id;
    uint16_t device_id;
    uint16_t subsys_vendor_id;
    uint16_t subsys_device_id;
    uint8_t  revision_id;
    uint8_t  reserved_pad[3];

    /* Single IP table: every discovered block (GC, MMHUB, HDP, NBIF, OSSSYS, SDMA0, MP0, MP1,
     * DMU, VCN, SMUIO, ATHUB, LSDMA, etc.) keyed by (die, hw_id, instance). */
    uint32_t     ip_row_count;
    NagiPhxIpRow ip_rows[NAGI_PHX_MAX_IP_ROWS];

    /* BAR geometry from Windows resources (never BC-250 hardcoded sizes). */
    uint64_t bar0_fb_start;
    uint64_t bar0_fb_len;
    uint64_t bar2_doorbell_start;
    uint64_t bar2_doorbell_len;
    uint64_t bar5_mmio_start;
    uint64_t bar5_mmio_len;

    /* Single-MSI enforcement: M3 inventory permits UNKNOWN (0 IRQ enable);
     * M4+ IRQ enable requires VERIFIED and msi_message_count == 1. */
    NagiPhxMsiCountState msi_count_state;
    uint32_t             msi_message_count;
    uint32_t             msi_message_number;
    uint32_t             msi_reserved;

    /* Bare-metal x86-64 APU vs passthrough (controls amdgpu_device_flush_hdp, ADR 0022). */
    bool     is_apu;
    bool     is_passthrough;
    bool     enable_mes;
    bool     enable_uni_mes;
    bool     enable_umsch_mm;
    bool     has_dc_support;
    bool     gart_pd_in_system;       /* true: gart_pd_addr is host system DMA/PA (sets SYSTEM|SNOOPED|VALID); false: VRAM PA (sets VALID) */
    bool     require_m4_memory_proof; /* true: enforce strict M4 pre-create memory, extent, reserved-range & DMU proof */
    bool     enable_m5_runtime;       /* true: run full M5 IH+PSP+SMU+GFX+MES+SDMA runtime bring-up in order_start */
    bool     enable_vcn;              /* true: bring up non-DPG VCN 4.0.2 (lab opt-in, default false) */
    uint8_t  reserved_m5_pad[6];

    /* Aperture and VM geometry (ADR 0022).
     * gart_pd_addr is a raw 4 KiB-aligned physical address (bits [63:48] and [11:0] must be 0);
     * amdgpu_gmc_pd_addr() applies GFX11 AMDGPU_PTE_VALID (and SYSTEM|SNOOPED if gart_pd_in_system). */
    uint64_t vram_start;
    uint64_t vram_size;
    uint64_t vram_base_offset;
    uint64_t gart_start;
    uint64_t gart_size;
    uint64_t rmmio_remap_offset;
    uint64_t dummy_page_pa;
    uint64_t dummy_page_size;
    uint64_t mem_scratch_gpu_addr;
    uint64_t mem_scratch_size;
    uint64_t gart_pd_addr;
    uint64_t gart_pd_size;
    uint32_t vm_num_level;
    uint32_t vm_block_size;
    uint64_t vm_max_pfn;

    /* Reserved ranges that BO allocation must never intersect (e.g. GOP surface). */
    uint32_t      reserved_range_count;
    NagiPhxRange  reserved_ranges[NAGI_PHX_MAX_RESERVED];
} NagiPhxInventory;

/* DMA buffer descriptor returned by host allocator callback.
 * in_system: true if placed in host system memory (GTT/DMA PA in phys_addr);
 *            false if placed in VRAM (VRAM MC address in gpu_mc_addr). */
typedef struct NagiPhxDmaBo {
    void    *handle;
    void    *cpu_va;
    uint64_t gpu_mc_addr;
    uint64_t phys_addr;
    uint64_t size;
    bool     in_system;
    uint8_t  reserved_pad[7];
} NagiPhxDmaBo;

/* Host callback table: every hardware, OS, memory, and trap operation goes through this
 * per-adapter table so the exact same library binary runs in WDK kernel mode and host tests. */
typedef struct NagiPhxHostOps {
    void *ctx;

    /* MMIO and indirect registers (dword offsets, allow-listed by host). */
    uint32_t (*rreg32)(void *ctx, uint32_t dword_off, uint32_t acc_flags);
    void     (*wreg32)(void *ctx, uint32_t dword_off, uint32_t val, uint32_t acc_flags);
    uint32_t (*indirect_rreg32)(void *ctx, uint32_t reg_addr);
    void     (*indirect_wreg32)(void *ctx, uint32_t reg_addr, uint32_t val);
    uint64_t (*indirect_rreg64)(void *ctx, uint32_t reg_addr);
    void     (*indirect_wreg64)(void *ctx, uint32_t reg_addr, uint64_t val);
    uint32_t (*pcie_rreg32)(void *ctx, uint32_t reg_addr);
    void     (*pcie_wreg32)(void *ctx, uint32_t reg_addr, uint32_t val);
    uint32_t (*pciep_rreg32)(void *ctx, uint32_t reg_addr);
    void     (*pciep_wreg32)(void *ctx, uint32_t reg_addr, uint32_t val);
    void     (*wdoorbell32)(void *ctx, uint32_t index, uint32_t val);
    void     (*wdoorbell64)(void *ctx, uint32_t index, uint64_t val);

    /* Optional allow-list check (returns true if dword_off is allowed for this adapter). */
    bool     (*allow_mmio)(void *ctx, uint32_t dword_off, bool is_write);

    /* PCI config space. */
    int      (*pci_read_config32)(void *ctx, int where, uint32_t *out_val);
    void     (*pci_set_master)(void *ctx);

    /* Pool memory (NonPagedPoolNx in KMD, heap in host tests). */
    void    *(*alloc_zero)(void *ctx, size_t bytes);
    void     (*free_mem)(void *ctx, void *ptr);

    /* DMA BO and GART mapping callbacks (alloc_dma_bo requires free_dma_bo to prevent leaks). */
    int      (*alloc_dma_bo)(void *ctx, uint64_t size, uint32_t align, uint32_t domain, NagiPhxDmaBo *out_bo);
    void     (*free_dma_bo)(void *ctx, const NagiPhxDmaBo *bo);
    int      (*recover_gart)(void *ctx, uint32_t *out_restored_count);
    void     (*release_all_bos)(void *ctx);

    /* IRQL, synchronization, thread identity, time, and workitems.
     * lock_acquire(ctx, lock_word, irq_safe): raises IRQL (DISPATCH if !irq_safe, device DIRQL
     * if irq_safe), acquires *lock_word using a strict atomic 0 = unlocked / 1 = locked
     * test-and-set protocol directly on *lock_word (never EX_SPIN_LOCK or a separate external
     * lock object, so DIRQL non-blocking try-lock on *lock_word excludes DISPATCH holders),
     * and returns an opaque token passed back to lock_release.
     * lock_release(ctx, lock_word, token, irq_safe): stores 0 (release) to *lock_word and
     * restores IRQL from token.
     * current_thread_id(): returns a non-zero OS thread identifier (e.g. PsGetCurrentThreadId).
     * Thread scopes are strictly PASSIVE_LEVEL-only (also valid across Phoenix spin_lock()
     * regions); DISPATCH_LEVEL DPCs and DIRQL ISRs never enter thread scopes. */
    uint32_t (*current_irql)(void *ctx);
    uint64_t (*lock_acquire)(void *ctx, uint32_t *lock_word, bool irq_safe);
    void     (*lock_release)(void *ctx, uint32_t *lock_word, uint64_t token, bool irq_safe);
    uint64_t (*current_thread_id)(void);
    void     (*stall_us)(void *ctx, uint32_t usec);
    void     (*sleep_ms)(void *ctx, uint32_t msec);
    uint64_t (*monotonic_ns)(void *ctx);
    bool     (*schedule_work)(void *ctx, void (*fn)(void *), void *arg, uint32_t delay_ms);
    bool     (*cancel_work_sync)(void *ctx, void *arg);

    /* Firmware and read-only VFCT BIOS access (load_firmware requires release_firmware). */
    int      (*load_firmware)(void *ctx, const char *name, const uint8_t **out_data, size_t *out_size);
    void     (*release_firmware)(void *ctx, const uint8_t *data);
    int      (*read_vfct)(void *ctx, uint8_t *out_buf, size_t buf_len, size_t *out_len);

    /* Bounded logging and trap notification.
     * If on_trap is NULL, a fatal trap executes __fastfail immediately. */
    void     (*log_msg)(void *ctx, uint32_t level, const char *msg);
    void     (*on_trap)(void *ctx, const char *symbol_name, uint32_t irql, int error_code);
} NagiPhxHostOps;

/* Acquire journal bitmask for order procedures (ADR 0022). */
typedef enum NagiPhxStepId {
    NAGI_PHX_STEP_INVENTORY   = 0,
    NAGI_PHX_STEP_NBIO        = 1,
    NAGI_PHX_STEP_MMHUB       = 2,
    NAGI_PHX_STEP_GMC         = 3,
    NAGI_PHX_STEP_IH          = 4,
    NAGI_PHX_STEP_PSP         = 5,
    NAGI_PHX_STEP_SMU         = 6,
    NAGI_PHX_STEP_GFXHUB      = 7,
    NAGI_PHX_STEP_GFX         = 8,
    NAGI_PHX_STEP_MES         = 9,
    NAGI_PHX_STEP_SDMA        = 10,
    NAGI_PHX_STEP_VCN         = 11,
    NAGI_PHX_STEP_COUNT       = 12
} NagiPhxStepId;

typedef struct NagiPhxAcquireJournal {
    uint32_t acquired_mask;
    uint32_t unwound_mask;
    uint32_t unwind_failed_mask;
    uint32_t acquire_order[NAGI_PHX_MAX_JOURNAL_STEPS];
    uint32_t acquire_count;
    uint32_t unwind_order[NAGI_PHX_MAX_JOURNAL_STEPS];
    uint32_t unwind_count;
    int32_t  failed_step;              /* -1 if none */
    int32_t  last_error;               /* Original failure error (preserved across unwind) */
    int32_t  first_cleanup_step;       /* -1 if none */
    int32_t  first_cleanup_error;      /* 0 if none */
    int32_t  last_substage_step;       /* -1 if none */
    uint32_t last_substage_mask;       /* Partial sub-stage effects achieved before failure */
    bool     gpu_halt_confirmed;
    bool     same_boot_rebind_forbidden;
    uint8_t  reserved_pad[2];
    uint32_t live_resources;
    uint32_t quarantined_resources;
    uint32_t completed_releases;
} NagiPhxAcquireJournal;

/* Graphics core power / readability state (ADR 0022: "not readable now" != "idle"). */
typedef enum NagiPhxGfxPowerState {
    NAGI_PHX_GFX_POWER_UNKNOWN     = 0,
    NAGI_PHX_GFX_POWER_ON          = 1,
    NAGI_PHX_GFX_POWER_GFXOFF      = 2,
    NAGI_PHX_GFX_POWER_D3          = 3,
    NAGI_PHX_GFX_POWER_MODERN_S0IX = 4,
    NAGI_PHX_GFX_POWER_HIBERNATE   = 5,
    NAGI_PHX_GFX_POWER_RESETTING   = 6
} NagiPhxGfxPowerState;

/* Firmware section descriptor (RLC v2.0..v2.3 & PSP staging). */
typedef struct NagiPhxFwSection {
    uint32_t offset;
    uint32_t size;
    uint32_t psp_fw_type;
} NagiPhxFwSection;

typedef enum NagiPhxStagingMode {
    NAGI_PHX_STAGING_NONE         = 0,
    NAGI_PHX_STAGING_FIXED_2M     = 1,
    NAGI_PHX_STAGING_DYNAMIC_POOL = 2
} NagiPhxStagingMode;

typedef struct NagiPhxStagingPlan {
    uint32_t           section_count;
    uint32_t           total_aligned_bytes;
    uint32_t           escape_snapshot_count;
    NagiPhxStagingMode mode;
} NagiPhxStagingPlan;

/* Service catalog metadata entry (ADR 0021 line 72 contract audit). */
typedef struct NagiPhxServiceDesc {
    const char *name;
    char        bucket;   /* 'A'..'F' */
    const char *owner;
    uint32_t    max_irql;
    bool        may_wait;
    bool        is_trap;
} NagiPhxServiceDesc;

/* Adapter runtime status snapshot. */
typedef struct NagiPhxStatus {
    bool                 started;
    bool                 trapped;
    bool                 dmu_present;
    bool                 vcn_row_present;
    bool                 gpu_halt_confirmed;
    bool                 same_boot_rebind_forbidden;
    uint8_t              reserved_pad[2];
    int32_t              first_error;
    int32_t              last_error;
    uint32_t             trap_count;
    uint32_t             active_allocs;
    uint32_t             gfxoff_refcount;
    uint32_t             hdp_device_flushes;
    uint32_t             hdp_direct_flushes;
    uint32_t             gart_recover_calls;
    int32_t              gart_recover_error;
    uint32_t             sdma_instances;
    uint32_t             doorbell_sdma0;
    uint32_t             doorbell_ih;
    uint32_t             doorbell_max_assignment;
    uint32_t             doorbell_sdma_range;
    uint32_t             live_resources;
    uint32_t             quarantined_resources;
    uint32_t             completed_releases;
    NagiPhxHarvestState  vcn_state;
    NagiPhxGfxPowerState gfx_power_state;
    char                 last_trap_symbol[NAGI_PHX_TRAP_NAME_MAX];
} NagiPhxStatus;

/* Single-outstanding-job SDMA copy boundary & trap correlation structures (M4). */
typedef struct NagiPhxSdmaCopyBoundary {
    uint64_t rptr;
    uint64_t wptr;
    uint32_t wb_val;
    uint32_t expected_wb_val;
    uint64_t min_iv_timestamp; /* 48-bit IH timestamp baseline from prior drained job (0 if first) */
    uint64_t out_armed_gen;    /* populated on arm */
} NagiPhxSdmaCopyBoundary;

typedef struct NagiPhxSdmaTrapEvent {
    uint32_t msi_msg_num;
    uint32_t client_id;
    uint32_t src_id;
    uint32_t ring_id;
    uint64_t iv_timestamp;
    uint64_t observed_rptr;
} NagiPhxSdmaTrapEvent;

/* ---- 1. Lifecycle & Inventory ---- */
/* Max IRQL: PASSIVE (create/destroy/confirm_gpu_halt), DIRQL (validate/validate_m4/adapter_size/get_status/get_journal/report_host_fault).
 * May wait: yes (destroy), no (create/validate/adapter_size/get_status/get_journal/report_host_fault). */
size_t nagi_phx_adapter_size(void);
int    nagi_phx_validate_inventory(const NagiPhxInventory *inv);
int    nagi_phx_validate_m4_inventory(const NagiPhxInventory *inv);
int    nagi_phx_adapter_create(const NagiPhxInventory *inv,
                               const NagiPhxHostOps *ops,
                               NagiPhxAdapter **out_adapter);
void   nagi_phx_adapter_destroy(NagiPhxAdapter *adapter);
int    nagi_phx_get_status(const NagiPhxAdapter *adapter, NagiPhxStatus *out_status);
int    nagi_phx_get_journal(const NagiPhxAdapter *adapter, NagiPhxAcquireJournal *out_journal);
int    nagi_phx_report_host_fault(NagiPhxAdapter *adapter, const char *op_name, int error_code);
int    nagi_phx_confirm_gpu_halt(NagiPhxAdapter *adapter);

/* ---- 2. Order Owner (ADR 0022) ---- */
/* Max IRQL: PASSIVE_LEVEL. May wait: yes (bounded). */
int    nagi_phx_order_start(NagiPhxAdapter *adapter);
int    nagi_phx_order_stop(NagiPhxAdapter *adapter);
int    nagi_phx_order_d3(NagiPhxAdapter *adapter);
int    nagi_phx_order_modern_standby_enter(NagiPhxAdapter *adapter);
int    nagi_phx_order_modern_standby_exit(NagiPhxAdapter *adapter);
int    nagi_phx_order_hibernate(NagiPhxAdapter *adapter);
int    nagi_phx_order_mode2_reset(NagiPhxAdapter *adapter);

/* ---- 3. Address Space Owner (GMC 11.0, MMHUB 3.0.1, GFXHUB 3.0, HDP 5.2.1, VM) ---- */
/* Max IRQL: PASSIVE_LEVEL (init/resume/fini/alloc), DIRQL (flush_hdp/mc2pa/flush_tlb). */
int      nagi_phx_addr_init_nbio_mmhub(NagiPhxAdapter *adapter);
int      nagi_phx_addr_init_gfxhub(NagiPhxAdapter *adapter);
int      nagi_phx_addr_gmc_hw_init(NagiPhxAdapter *adapter);
int      nagi_phx_addr_gmc_resume(NagiPhxAdapter *adapter);
int      nagi_phx_addr_gmc_sw_fini(NagiPhxAdapter *adapter);
int      nagi_phx_addr_flush_hdp_device(NagiPhxAdapter *adapter);
int      nagi_phx_addr_flush_hdp_direct(NagiPhxAdapter *adapter);
int      nagi_phx_addr_alloc_vm_inv_eng(NagiPhxAdapter *adapter, uint32_t vmhub, uint32_t *out_eng);
int      nagi_phx_addr_free_vm_inv_eng(NagiPhxAdapter *adapter, uint32_t vmhub, uint32_t eng);
int      nagi_phx_addr_alloc_vmid(NagiPhxAdapter *adapter, uint32_t *out_vmid);
int      nagi_phx_addr_free_vmid(NagiPhxAdapter *adapter, uint32_t vmid);
int      nagi_phx_addr_flush_gpu_tlb(NagiPhxAdapter *adapter, uint32_t vmid, uint32_t vmhub, uint32_t eng);
uint64_t nagi_phx_addr_mc2pa(const NagiPhxAdapter *adapter, uint64_t mc_addr);
int      nagi_phx_addr_validate_contiguous_dma_pages(const uint64_t *page_pfns,
                                                     uint32_t page_count,
                                                     uint32_t page_offset,
                                                     uint64_t byte_length,
                                                     uint64_t *out_base_pa);

/* ---- 4. Firmware & PSP Owner (ADR 0022) ---- */
/* Max IRQL: PASSIVE_LEVEL (list/parse/plan can run at DISPATCH_LEVEL, no wait). */
int    nagi_phx_fw_list(bool include_vcn, const char *const **out_names, uint32_t *out_count);
int    nagi_phx_fw_enumerate_rlc(const uint8_t *file_data,
                                 uint32_t file_size,
                                 NagiPhxFwSection *out_secs,
                                 uint32_t max_secs,
                                 uint32_t *out_count);
int    nagi_phx_fw_plan_staging(const NagiPhxFwSection *secs,
                                uint32_t sec_count,
                                NagiPhxStagingPlan *out_plan);

/* MES 11.0 legacy queue parameters matching Linux v7.3 mes_v11_0.c:750-785,1075-1100. */
typedef struct NagiPhxMesLegacyQueue {
    uint32_t queue_type;      /* 0 = GFX, 1 = COMPUTE, 2 = SDMA */
    uint32_t doorbell_off;
    uint32_t pipe_id;
    uint32_t queue_id;
    uint32_t vmid;
    uint32_t sched_version;   /* MES scheduler version (for remove_queue_after_reset >= 0x60) */
    uint64_t mqd_mc_addr;
    uint64_t wptr_mc_addr;
    bool     is_reset_action; /* True only for AMDGPU_UNMAP_QUEUES_ACTION_RESET_QUEUES */
    bool     reserved[7];
} NagiPhxMesLegacyQueue;

/* M5 GFX 11.0.1 hardware configuration & capability snapshot (plain C, DIRQL-safe). */
typedef struct NagiPhxGfxConfig {
    uint32_t ip_discovery_version;   /* 0x0B0001u (GC 11.0.1 >> 8) */
    uint32_t family;                 /* 148 (AMDGPU_FAMILY_PHX) */
    uint32_t external_rev;           /* Live NBIO 7.7 chip_rev + 1 (1..0x7F, distinct from PCI rev 0x04) */
    uint32_t gb_addr_config;         /* Live regGB_ADDR_CONFIG (0 rejected fail-closed) */
    uint32_t vmid_mask_driver;       /* 0x00FAu (VMIDs 1,3..7; 8..15 MES) */
    uint32_t num_se;                 /* 1 */
    uint32_t num_sa_per_se;          /* 2 */
    uint32_t num_cu_per_sh;          /* 6 */
    uint32_t num_rb;                 /* 4 */
    uint32_t num_tcc;                /* 4 */
    uint32_t gl2c_kib;               /* 2048 */
    uint32_t vram_type;              /* 12 (AMDGPU_VRAM_TYPE_LPDDR5) */
    uint32_t vram_bit_width;         /* 128 */
    uint32_t ids_flags;              /* 0x09u (AMDGPU_IDS_FLAGS_FUSION | ...) */
    uint32_t pfp_fw_version;
    uint32_t me_fw_version;
    uint32_t mec_fw_version;
    uint32_t rlc_fw_version;
    uint32_t mes_fw_version;
    uint32_t mes_kiq_fw_version;
    uint32_t sdma_fw_version;
    uint32_t imu_fw_version;
    uint32_t max_ibs_per_submit;     /* 16 */
    uint32_t max_submitted_ibs_gfx;  /* 16 (explicit positive limit on open GFX node) */
    uint32_t max_submitted_ibs_compute; /* 16 (explicit positive limit on open Compute node) */
    uint32_t vm_num_ids_gfxhub;      /* 16 */
    uint32_t vm_num_ids_mmhub;       /* 16 */
    uint32_t mes_db_start_dw_offset; /* Vega10+ full-page MES offset (2048 dw = 0x800, 12288 B reserved) */
    uint32_t mes_doorbell_reserved_bytes; /* 12288 B (paging + align 4 KiB + full 4 KiB MES page) */
    uint32_t mes_gfx_hqd_mask;
    uint32_t mes_compute_hqd_mask;
    uint32_t gfx_num_fences_mask;
    uint32_t compute_num_fences_mask;
    uint32_t mes_num_fences_mask;
    /* Live GC 11.0.1 / SMU 13.0.4 hardware telemetry (populated after order_start). */
    uint32_t cu_bitmap[4][4];
    uint32_t enabled_rb_pipes_mask;
    uint32_t tcc_disabled_mask;
    uint32_t conformant_trunc_coord;
    uint32_t smc_fw_version;
    uint32_t vcn_fw_version;
} NagiPhxGfxConfig;

/* M5 Indirect Buffer descriptor (plain C). */
typedef struct NagiPhxIbDesc {
    uint64_t gpu_mc_addr;
    uint32_t length_dw;
    uint32_t flags;
} NagiPhxIbDesc;

/* M5 IH 6.0 DPC drain counters (plain C, DISPATCH-safe, 0 GC MMIO). */
typedef struct NagiPhxIrqDrainStats {
    uint32_t drained;
    uint32_t cp_eop_count;
    uint32_t cp_fault_count;
    uint32_t sdma_trap_count;
    uint32_t sdma_fence_count;
    uint32_t gfxhub_vm_fault_count;
    uint32_t mmhub_vm_fault_count;
    uint32_t df_fault_count;
    uint32_t vcn_unified_count;
    uint32_t dcn_hpd_long_mask;
    uint32_t dcn_hpd_rx_mask;
    uint32_t unhandled_count;
    uint32_t sdma_trap_recorded;
    uint32_t sdma_trap_rejected;
    uint64_t last_sdma_trap_gen;
    uint64_t last_sdma_trap_ts;
} NagiPhxIrqDrainStats;

/* M5 queue & IH pure-memory diagnostic snapshot (plain C, DIRQL-safe, 0 GC MMIO). */
typedef struct NagiPhxQueueDiag {
    uint64_t rptr;
    uint64_t wptr;
    uint32_t completed_seq;
    uint32_t submitted_seq;
    uint32_t eop_irq_count;
    uint32_t cp_fault_count;
    uint32_t vm_fault_count;
    uint32_t ih_rptr;
    uint32_t ih_wptr;
    uint32_t reserved;
} NagiPhxQueueDiag;

/* Read-only SMU 13.0.4 live clock & DPM telemetry snapshot (PASSIVE_LEVEL). */
#define NAGI_PHX_SMU_CLK_GFXCLK_VALID (1u << 0)
#define NAGI_PHX_SMU_CLK_FCLK_VALID   (1u << 1)
#define NAGI_PHX_SMU_CLK_SOCCLK_VALID (1u << 2)
#define NAGI_PHX_SMU_CLK_DPM_VALID    (1u << 3)

typedef struct NagiPhxSmuClocks {
    uint32_t gfxclk_mhz;
    uint32_t fclk_mhz;
    uint32_t socclk_mhz;
    uint32_t valid_mask;
    uint64_t dpm_enabled_mask;
} NagiPhxSmuClocks;

/* Read-only SMU 13.0.4 DPM clocks table snapshot (TABLE_DPMCLOCKS = 4, PASSIVE_LEVEL). */
#define NAGI_PHX_SMU_MAX_DF_PSTATES 4u

typedef struct NagiPhxSmuDpmClocks {
    uint32_t min_gfxclk_mhz;
    uint32_t max_gfxclk_mhz;
    uint32_t fclk_mhz[NAGI_PHX_SMU_MAX_DF_PSTATES];
    uint32_t memclk_mhz[NAGI_PHX_SMU_MAX_DF_PSTATES];
    uint32_t num_df_pstates;
    uint32_t num_socclk_levels;
    uint32_t socclk_min_mhz;
    uint32_t socclk_max_mhz;
} NagiPhxSmuDpmClocks;

/* Read-only SMU 13.0.4 live metrics table snapshot (TABLE_SMU_METRICS = 7, PASSIVE_LEVEL). */
typedef struct NagiPhxSmuMetrics {
    uint16_t gfxclk_mhz;
    uint16_t avg_gfxclk_mhz;
    uint16_t avg_fclk_mhz;
    uint16_t socclk_mhz;
    uint16_t memclk_mhz;
    uint16_t gfx_activity_centi;
    uint16_t gfx_temp_centi_c;
    uint16_t soc_temp_centi_c;
    uint16_t throttler_status;
    uint16_t current_socket_power_mw;
    uint16_t average_socket_power_mw;
    uint16_t stapm_opn_limit_w;
    uint16_t stapm_current_limit_w;
    uint16_t infra_gfx_max_freq_mhz;
    uint16_t infra_cpu_max_freq_mhz;
    uint16_t skin_temp_centi_c;
    uint32_t apu_power_mw;
    uint32_t metrics_counter;
} NagiPhxSmuMetrics;

/* Full 160-byte SMU 13.0.4 metrics table mirror (SmuMetrics_t, TABLE_SMU_METRICS = 7, PASSIVE_LEVEL).
 * Zero implicit padding; matches Linux v7.3 smu13_driver_if_v13_0_4.h:163-216 field for field.
 * Indices [0] = VDDCR_VDD (GFX rail), [1] = VDDCR_SOC (SOC rail). */
typedef struct NagiPhxSmuMetricsFull {
    uint16_t gfxclk_mhz;
    uint16_t socclk_mhz;
    uint16_t vclk_mhz;
    uint16_t dclk_mhz;
    uint16_t memclk_mhz;
    uint16_t spare;
    uint16_t gfx_activity_centi;
    uint16_t uvd_activity_centi;
    uint16_t voltage_mv[2];
    uint16_t current_ma[2];
    uint16_t power_mw[2];
    uint16_t core_frequency_mhz[8];
    uint16_t core_power_mw[8];
    uint16_t core_temperature_centi_c[8];
    uint16_t l3_frequency_mhz;
    uint16_t l3_temperature_centi_c;
    uint16_t gfx_temp_centi_c;
    uint16_t soc_temp_centi_c;
    uint16_t throttler_status;
    uint16_t current_socket_power_mw;
    uint16_t stapm_opn_limit_w;
    uint16_t stapm_current_limit_w;
    uint32_t apu_power_mw;
    uint32_t dgpu_power_mw;
    uint16_t vdd_tdc_value_ma;
    uint16_t soc_tdc_value_ma;
    uint16_t vdd_edc_value_ma;
    uint16_t soc_edc_value_ma;
    uint16_t infra_cpu_max_freq_mhz;
    uint16_t infra_gfx_max_freq_mhz;
    uint16_t skin_temp_centi_c;
    uint16_t device_state;
    uint16_t cur_temp_centi_c;
    uint16_t filter_alpha_value;
    uint16_t avg_gfxclk_mhz;
    uint16_t avg_fclk_mhz;
    uint16_t avg_gfx_activity_centi;
    uint16_t avg_socclk_mhz;
    uint16_t avg_vclk_mhz;
    uint16_t avg_vcn_activity_centi;
    uint16_t avg_dram_reads;
    uint16_t avg_dram_writes;
    uint16_t avg_socket_power_mw;
    uint16_t avg_core_power_mw;
    uint16_t avg_core_c0_residency[8];
    uint32_t metrics_counter;
} NagiPhxSmuMetricsFull;

/* SMU 13.0.4 AUTO DPM frequency range unlock result (PASSIVE_LEVEL). */
#define NAGI_PHX_SMU_DPM_UNLOCK_GFXCLK (1u << 0)
#define NAGI_PHX_SMU_DPM_UNLOCK_FCLK   (1u << 1)
#define NAGI_PHX_SMU_DPM_UNLOCK_SOCCLK (1u << 2)

typedef struct NagiPhxSmuDpmUnlockResult {
    uint32_t unlocked_mask;
    uint32_t gfxclk_min_mhz;
    uint32_t gfxclk_max_mhz;
    uint32_t fclk_min_mhz;
    uint32_t fclk_max_mhz;
    uint32_t socclk_min_mhz;
    uint32_t socclk_max_mhz;
    int      first_error;
} NagiPhxSmuDpmUnlockResult;

/* ---- 5. Graphics Core & Queue Owner (GC 11.0.1, SDMA 6.0.1, MES 11.0, IH 6.0) ---- */
int    nagi_phx_gfx_get_config(const NagiPhxAdapter *adapter, NagiPhxGfxConfig *out_cfg);
int    nagi_phx_gfx_get_fw_features(const NagiPhxAdapter *adapter,
                                    uint32_t *out_pfp_feat,
                                    uint32_t *out_me_feat,
                                    uint32_t *out_mec_feat);
int    nagi_phx_smu_read_clocks(NagiPhxAdapter *adapter, NagiPhxSmuClocks *out);
int    nagi_phx_smu_read_clocks_fast(NagiPhxAdapter *adapter, NagiPhxSmuClocks *out);
int    nagi_phx_smu_read_dpm_clocks(NagiPhxAdapter *adapter, NagiPhxSmuDpmClocks *out);
int    nagi_phx_smu_read_metrics(NagiPhxAdapter *adapter, NagiPhxSmuMetrics *out);
int    nagi_phx_smu_read_metrics_full(NagiPhxAdapter *adapter,
                                      NagiPhxSmuMetrics *out_basic,
                                      NagiPhxSmuMetricsFull *out_full);
int    nagi_phx_smu_unlock_auto_dpm(NagiPhxAdapter *adapter, NagiPhxSmuDpmUnlockResult *out);
int    nagi_phx_smu_set_workload_3d(NagiPhxAdapter *adapter, bool enable);
int    nagi_phx_gfx_set_power_state(NagiPhxAdapter *adapter, NagiPhxGfxPowerState state);
int    nagi_phx_gfx_check_readable(const NagiPhxAdapter *adapter);
int    nagi_phx_gfx_off_control(NagiPhxAdapter *adapter, bool enable_gfxoff);
int    nagi_phx_vcn_context_acquire(NagiPhxAdapter *adapter);
void   nagi_phx_vcn_context_release(NagiPhxAdapter *adapter);
/* A commit can reach the queue even when the call returns an error.
 * Keep the VMID and job until a confirmed halt in that case. */
typedef struct NagiPhxSubmitOutcome {
    uint32_t seq;
    bool commit_possible;
} NagiPhxSubmitOutcome;
int    nagi_phx_queue_submit_ibs_tracked(NagiPhxAdapter *adapter,
                                         uint32_t queue_type,
                                         uint32_t vmid,
                                         uint64_t vm_pd_addr,
                                         const NagiPhxIbDesc *ibs,
                                         uint32_t ib_count,
                                         uint32_t submit_flags,
                                         NagiPhxSubmitOutcome *outcome);
int    nagi_phx_queue_submit_ibs_ex(NagiPhxAdapter *adapter,
                                    uint32_t queue_type,
                                    uint32_t vmid,
                                    uint64_t vm_pd_addr,
                                    const NagiPhxIbDesc *ibs,
                                    uint32_t ib_count,
                                    uint32_t submit_flags,
                                    uint32_t *out_fence_seq);
int    nagi_phx_queue_submit_ibs(NagiPhxAdapter *adapter,
                                 uint32_t queue_type,
                                 uint32_t vmid,
                                 uint64_t vm_pd_addr,
                                 const NagiPhxIbDesc *ibs,
                                 uint32_t ib_count,
                                 uint32_t *out_fence_seq);
int    nagi_phx_queue_read_fence(const NagiPhxAdapter *adapter,
                                 uint32_t queue_type,
                                 uint32_t *out_completed_seq,
                                 uint32_t *out_submitted_seq);
int    nagi_phx_queue_read_diag(const NagiPhxAdapter *adapter,
                                uint32_t queue_type,
                                NagiPhxQueueDiag *out_diag);
int    nagi_phx_queue_reset_legacy(NagiPhxAdapter *adapter,
                                   uint32_t queue_type,
                                   uint32_t vmid);
int    nagi_phx_irq_drain_dpc(NagiPhxAdapter *adapter,
                              uint32_t max_entries,
                              NagiPhxIrqDrainStats *out_stats);
int    nagi_phx_psp_get_load_trace(const NagiPhxAdapter *adapter,
                                   uint32_t *out_fw_types,
                                   uint32_t max_entries,
                                   uint32_t *out_count,
                                   bool *out_autoload_issued);
int    nagi_phx_psp_load_dmub_fw(NagiPhxAdapter *adapter,
                                 const uint8_t *ucode_data,
                                 uint32_t ucode_size);
int    nagi_phx_queue_mes_build_map_legacy(const NagiPhxMesLegacyQueue *q,
                                           uint32_t out_dwords[64]);
int    nagi_phx_queue_mes_build_unmap_legacy(const NagiPhxMesLegacyQueue *q,
                                             uint32_t out_dwords[64]);
int    nagi_phx_queue_mes_build_reset_legacy(const NagiPhxMesLegacyQueue *q,
                                             uint32_t out_dwords[64]);
int    nagi_phx_irq_validate_msi(const NagiPhxAdapter *adapter);
int    nagi_phx_irq_decode_iv(const uint32_t raw_iv[8],
                              uint32_t *out_client_id,
                              uint32_t *out_src_id,
                              uint32_t *out_ring_id,
                              uint32_t *out_vmid,
                              uint64_t *out_timestamp);
int    nagi_phx_irq_classify_sdma_trap(const NagiPhxAdapter *adapter,
                                       uint32_t client_id,
                                       uint32_t src_id,
                                       uint32_t ring_id,
                                       uint32_t *out_instance,
                                       uint32_t *out_queue);
int    nagi_phx_sdma_arm_copy_boundary(NagiPhxAdapter *adapter,
                                       NagiPhxSdmaCopyBoundary *boundary);
int    nagi_phx_sdma_record_trap_irq(NagiPhxAdapter *adapter,
                                     const NagiPhxSdmaTrapEvent *ev,
                                     uint64_t *out_irq_gen);
int    nagi_phx_sdma_verify_copy_proof(NagiPhxAdapter *adapter,
                                       uint32_t observed_wb_val,
                                       uint64_t observed_rptr,
                                       uint64_t expected_wptr,
                                       uint64_t observed_irq_gen);
int    nagi_phx_sdma_read_ring_ptrs(const NagiPhxAdapter *adapter,
                                    uint64_t *out_rptr,
                                    uint64_t *out_wptr);
int    nagi_phx_sdma_reset_copy_boundary(NagiPhxAdapter *adapter);

/* ---- 5b. M4 Dual-IH, SDMA IB Quarantine & Microcode Bring-Up Helpers (PASSIVE_LEVEL) ---- */
int    nagi_phx_ih_sw_init(NagiPhxAdapter *adapter);
int    nagi_phx_ih_sw_fini(NagiPhxAdapter *adapter);
int    nagi_phx_sdma_exercise_ib(NagiPhxAdapter *adapter,
                                 uint32_t timeout_ms,
                                 bool complete_fence,
                                 bool halt_before_cleanup,
                                 uint32_t *out_wb_val);
int    nagi_phx_fw_init_m4_microcode(NagiPhxAdapter *adapter,
                                     bool load_sdma,
                                     bool load_rlc,
                                     bool load_cp);
int    nagi_phx_check_pci_master(NagiPhxAdapter *adapter);

/* ---- 6. Closed Service Contract & Negative-Path Verification ---- */
/* Read-only service catalog (all 18-block external imports, ADR 0021 line 72). */
const NagiPhxServiceDesc *nagi_phx_service_catalog(uint32_t *out_count);
/* Exercises real unmodified AMD out-of-scope / IRQL paths through the library boundary. */
int    nagi_phx_check_sleep_irql(NagiPhxAdapter *adapter, uint32_t msec);
int    nagi_phx_check_doorbell_bounds(NagiPhxAdapter *adapter, uint32_t index, uint32_t val);
int    nagi_phx_check_unimplemented_trap(NagiPhxAdapter *adapter, const char *symbol_name);
int    nagi_phx_check_workitem_reclaim(NagiPhxAdapter *adapter, uint32_t iterations);
int    nagi_phx_check_m5_runtime(NagiPhxAdapter *adapter,
                                 const char *case_name,
                                 uint32_t arg0,
                                 uint32_t arg1,
                                 uint32_t *out_val);

/* ---- 7. DCN 3.1.4 DMUB Control & Seg2 MMIO Allow-List ---- */
#define NAGI_PHX_DMUB_MAX_VBIOS_BYTES (256u * 1024u)

typedef struct NagiPhxDmubHaltInfo {
    uint32_t hw_supported;
    uint32_t pre_cntl;
    uint32_t pre_scratch0;
    uint32_t pre_scratch14;
    uint32_t post_cntl;
    uint32_t post_scratch0;
    uint64_t duration_us;
} NagiPhxDmubHaltInfo;

typedef struct NagiPhxDmubBootInfo {
    uint32_t fw_version;
    uint32_t cntl;
    uint32_t scratch0;
    uint32_t scratch1;
    uint32_t scratch14;
    uint32_t dmub_bo_size;
    uint64_t dmub_bo_mc_addr;
    uint64_t cw4_mc_addr;
} NagiPhxDmubBootInfo;

/* Max IRQL: DIRQL (pure stateless check). */
bool   nagi_phx_dmub_seg2_reg_allowed(uint32_t dmu_seg2_rel_dw, bool is_write);
/* Max IRQL: DIRQL (reads resident BO/FW state only). */
bool   nagi_phx_dmub_has_resident_bo(const NagiPhxAdapter *adapter);
/* Max IRQL: DIRQL (reads DMUB ready/quarantine state only). */
int    nagi_phx_dmub_is_ready(const NagiPhxAdapter *adapter);
/* Max IRQL: PASSIVE_LEVEL. Unconditionally halts a foreign DMCUB instance and
 * verifies DMCUB_CNTL.DMCUB_ENABLE == 0 (fail-closed on any error). */
int    nagi_phx_dmub_halt_foreign(NagiPhxAdapter *adapter,
                                  NagiPhxDmubHaltInfo *out_info);
/* Max IRQL: PASSIVE_LEVEL. Loads DAL DMUB firmware into a driver-owned VRAM BO,
 * authenticates via PSP LOAD_IP_FW(51), configures windows & boot options, and
 * waits for auto-load. Frees BO & FW on initial-boot failure unless quarantined. */
int    nagi_phx_dmub_load_and_init(NagiPhxAdapter *adapter,
                                   const uint8_t *vbios_rom,
                                   uint32_t vbios_bytes,
                                   NagiPhxDmubBootInfo *out_info);
/* Max IRQL: PASSIVE_LEVEL. Resumes DMUB across TDR/D3/S0ix using the resident
 * VRAM BO and cached firmware image (zero VRAM allocation, zero disk I/O). */
int    nagi_phx_dmub_resume(NagiPhxAdapter *adapter,
                            const uint8_t *vbios_rom,
                            uint32_t vbios_bytes,
                            NagiPhxDmubBootInfo *out_info);

#ifdef __cplusplus
}
#endif

#endif /* NAGI_PHOENIX_API_H */
