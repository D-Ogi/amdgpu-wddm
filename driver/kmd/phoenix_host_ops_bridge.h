/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/kmd/phoenix_host_ops_bridge.h - pure-C, WDK-free KMD host contract
 * around NagiPhxHostOps, NagiPhxStatus, NagiPhxAcquireJournal, and NagiPhxDmaBo
 * (ADR 0022).
 *
 * Responsibilities enforced fail-closed:
 *   - Complete NAGI_PHX_* (and -ETIME) -> Windows NTSTATUS translation
 *     (positive values and unknown negatives never succeed).
 *   - Adapter lifecycle health and same-boot rebind / PDO poison policy from
 *     NagiPhxStatus and optional NagiPhxAcquireJournal (respecting monotonic
 *     trap_count telemetry vs active trapped state).
 *   - Pre-create NagiPhxHostOps callback completeness and teardown-pair
 *     symmetry validation (baseline + M4/M5 runtime requirements matching
 *     nagi_phx_order_start()).
 *   - Defense-in-depth BAR5 MMIO and BAR2 doorbell bounds/alignment guards
 *     (static doorbell table + Vega10+ full-page 4 KiB MES doorbell page).
 *   - Flat DriverStore firmware filename allowlist matching nagi_phx_fw_list(),
 *     rejecting path traversal, separators, and unapproved filenames.
 *   - DMA BO placement, 44-bit system-DMA / 48-bit VRAM PA limits, reserved-
 *     range non-overlap, CPU VA non-overlap, and 96-slot quarantine ledger
 *     covering all 81 concurrent nagi_phoenix.lib BOs (64 tracked + 16 IB +
 *     1 WB) to prevent UAF / GPU DMA reuse before gpu_halt_confirmed.
 */
#ifndef BC250_PHOENIX_HOST_OPS_BRIDGE_H
#define BC250_PHOENIX_HOST_OPS_BRIDGE_H

#include <stddef.h>

/* Isolate amdgpu.h's `#define bool bc250_shim_bool` around nagi_phoenix_api.h in both
 * MSVC and clang-cl (kernel and user mode) C translation units so both include orders
 * with bc250_gfx.h compile cleanly with identical 1-byte _Bool ABI and zero C2371/
 * C4005/-Wmacro-redefined warnings. */
#if !defined(__cplusplus)
#if defined(bool) && !defined(__bool_true_false_are_defined)
#define BC250_PHX_HOST_RESTORE_BOOL_MACRO 1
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
#if defined(BC250_PHX_HOST_RESTORE_BOOL_MACRO)
#pragma pop_macro("false")
#pragma pop_macro("true")
#pragma pop_macro("bool")
#undef BC250_PHX_HOST_RESTORE_BOOL_MACRO
#elif !defined(bool)
#define bool bool
#endif
#endif

#if defined(__cplusplus)
extern "C" {
#endif

#if defined(_MSC_VER)
#define BC250_PHX_HOST_INLINE static __inline
#else
#define BC250_PHX_HOST_INLINE static inline
#endif

/* Exact WDK <ntstatus.h> constants (compile-time asserted in WDK /kernel probes). */
#define BC250_PHX_NTSTATUS_SUCCESS                    ((int32_t)0x00000000u)
#define BC250_PHX_NTSTATUS_DEVICE_BUSY                ((int32_t)0x80000011u)
#define BC250_PHX_NTSTATUS_UNSUCCESSFUL               ((int32_t)0xC0000001u)
#define BC250_PHX_NTSTATUS_INVALID_PARAMETER          ((int32_t)0xC000000Du)
#define BC250_PHX_NTSTATUS_ACCESS_DENIED              ((int32_t)0xC0000022u)
#define BC250_PHX_NTSTATUS_INTEGER_OVERFLOW           ((int32_t)0xC0000095u)
#define BC250_PHX_NTSTATUS_INSUFFICIENT_RESOURCES     ((int32_t)0xC000009Au)
#define BC250_PHX_NTSTATUS_DEVICE_DATA_ERROR          ((int32_t)0xC000009Cu)
#define BC250_PHX_NTSTATUS_DEVICE_NOT_READY           ((int32_t)0xC00000A3u)
#define BC250_PHX_NTSTATUS_IO_TIMEOUT                 ((int32_t)0xC00000B5u)
#define BC250_PHX_NTSTATUS_NOT_SUPPORTED              ((int32_t)0xC00000BBu)
#define BC250_PHX_NTSTATUS_INTERNAL_ERROR             ((int32_t)0xC00000E5u)
#define BC250_PHX_NTSTATUS_DEVICE_CONFIGURATION_ERROR ((int32_t)0xC0000182u)
#define BC250_PHX_NTSTATUS_INVALID_DEVICE_STATE       ((int32_t)0xC0000184u)
#define BC250_PHX_NTSTATUS_IO_DEVICE_ERROR            ((int32_t)0xC0000185u)
#define BC250_PHX_NTSTATUS_DEVICE_REMOVED             ((int32_t)0xC00002B6u)
#define BC250_PHX_NTSTATUS_DEVICE_HARDWARE_ERROR      ((int32_t)0xC0000483u)

/* Linux -ETIME returned directly by PSP/SMU wait helpers in nagi_phoenix.lib. */
#define BC250_PHX_ERR_ETIME (-62)

/* Bridge return codes (0 = success, negative = fail-closed refusal). */
#define BC250_PHX_HOST_OK                     0
#define BC250_PHX_HOST_ERR_NULL              -1
#define BC250_PHX_HOST_ERR_INVALID           -2
#define BC250_PHX_HOST_ERR_MISSING_OPS       -3
#define BC250_PHX_HOST_ERR_CONFLICT          -4
#define BC250_PHX_HOST_ERR_FULL              -5
#define BC250_PHX_HOST_ERR_NOT_FOUND         -6
#define BC250_PHX_HOST_ERR_ALREADY_QUARANTED -7
#define BC250_PHX_HOST_ERR_NOT_HALTED        -8

/* Adapter health flags produced by Bc250PhxEvalAdapterHealth(). */
#define BC250_PHX_HEALTH_ALLOW_FORWARD_OPS  (1u << 0)
#define BC250_PHX_HEALTH_POISON_ADAPTER     (1u << 1)
#define BC250_PHX_HEALTH_TRAPPED            (1u << 2)
#define BC250_PHX_HEALTH_POWER_NOT_READABLE (1u << 3)
#define BC250_PHX_HEALTH_QUARANTINE_ACTIVE  (1u << 4)
#define BC250_PHX_HEALTH_UNWIND_INCOMPLETE  (1u << 5)

/* Missing-op bitmask flags produced by Bc250PhxHostOpsValidate(). */
#define BC250_PHX_OP_MISS_MEM             (1u << 0)
#define BC250_PHX_OP_MISS_MMIO            (1u << 1)
#define BC250_PHX_OP_MISS_IRQL            (1u << 2)
#define BC250_PHX_OP_MISS_LOCK            (1u << 3)
#define BC250_PHX_OP_MISS_TID             (1u << 4)
#define BC250_PHX_OP_MISS_WORK_PAIR       (1u << 5)
#define BC250_PHX_OP_MISS_DMA_BO_PAIR     (1u << 6)
#define BC250_PHX_OP_MISS_FW_PAIR         (1u << 7)
#define BC250_PHX_OP_MISS_INDIRECT_PAIR   (1u << 8)
#define BC250_PHX_OP_MISS_INDIRECT64_PAIR (1u << 9)
#define BC250_PHX_OP_MISS_PCIE_PAIR       (1u << 10)
#define BC250_PHX_OP_MISS_PCIEP_PAIR      (1u << 11)
#define BC250_PHX_OP_MISS_DOORBELL        (1u << 12)
#define BC250_PHX_OP_MISS_DMA_BO          (1u << 13)
#define BC250_PHX_OP_MISS_FW              (1u << 14)
#define BC250_PHX_OP_MISS_PCI             (1u << 15)
#define BC250_PHX_OP_MISS_TIME            (1u << 16)
#define BC250_PHX_OP_MISS_PCIE            (1u << 17)
#define BC250_PHX_OP_MISS_PCIEP           (1u << 18)
#define BC250_PHX_OP_MISS_RECOVER_GART    (1u << 19)
#define BC250_PHX_OP_MISS_WORK            (1u << 20)
#define BC250_PHX_OP_MISS_TRAP            (1u << 21)

/* GEM domain flags matching Linux AMDGPU_GEM_DOMAIN_GTT / AMDGPU_GEM_DOMAIN_VRAM. */
#define BC250_PHX_DMA_DOMAIN_GTT      0x2u
#define BC250_PHX_DMA_DOMAIN_VRAM     0x4u
#define BC250_PHX_DMA_PA_LIMIT        (1ULL << 44) /* 16 TiB GMC 11.0 system DMA mask */
#define BC250_PHX_VRAM_PA_LIMIT       (1ULL << 48) /* 256 TiB GMC 11.0 VRAM PA mask */
#define BC250_PHX_DMA_PAGE_BYTES      4096ULL
#define BC250_PHX_MES_DB_MIN_START_DW 2048u        /* 0x800: past static table + 4 KiB paging page */
/* Capacity >= 81 simultaneous nagi_phoenix.lib alloc_dma_bo pools:
 * NAGI_PHX_MAX_TRACKED_BOS (64) + NAGI_PHX_MAX_IB_SLOTS (16) + wb_dma (1) = 81. */
#define BC250_PHX_HOST_MAX_BOS        96u
#define BC250_PHX_FW_NAME_MAX         64u

/* BO ledger slot states and free-request actions. */
#define BC250_PHX_BO_SLOT_FREE         0u
#define BC250_PHX_BO_SLOT_LIVE         1u
#define BC250_PHX_BO_SLOT_QUARANTINED  2u

#define BC250_PHX_BO_ACTION_NONE        0u
#define BC250_PHX_BO_ACTION_FREE_NOW    1u
#define BC250_PHX_BO_ACTION_QUARANTINED 2u

typedef struct _BC250_PHX_ADAPTER_HEALTH {
    uint32_t Flags;
    int32_t  PrimaryStatus;
} BC250_PHX_ADAPTER_HEALTH;

typedef struct _BC250_PHX_HOST_BO_ENTRY {
    NagiPhxDmaBo Bo;
    uint32_t     Domain;
    uint8_t      State;
    uint8_t      Reserved[3];
} BC250_PHX_HOST_BO_ENTRY;

typedef struct _BC250_PHX_HOST_BO_LEDGER {
    BC250_PHX_HOST_BO_ENTRY Entries[BC250_PHX_HOST_MAX_BOS];
    uint32_t                LiveCount;
    uint32_t                QuarantinedCount;
    uint32_t                TotalFreed;
    uint8_t                 QuarantineMode;
    uint8_t                 GpuHaltConfirmed;
    uint8_t                 Reserved[2];
} BC250_PHX_HOST_BO_LEDGER;

BC250_PHX_HOST_INLINE int
Bc250PhxHostRangesOverlap(const void *A, size_t LenA, const void *B, size_t LenB)
{
    size_t aStart;
    size_t bStart;

    if (A == 0 || B == 0 || LenA == 0u || LenB == 0u) {
        return 0;
    }
    aStart = (size_t)A;
    bStart = (size_t)B;
    if (LenA > ((~(size_t)0u) - aStart) || LenB > ((~(size_t)0u) - bStart)) {
        return 1;
    }
    if (aStart <= bStart) {
        return ((bStart - aStart) < LenA) ? 1 : 0;
    }
    return ((aStart - bStart) < LenB) ? 1 : 0;
}

BC250_PHX_HOST_INLINE int
Bc250PhxHostU64RangesOverlap(uint64_t StartA, uint64_t SizeA, uint64_t StartB, uint64_t SizeB)
{
    if (SizeA == 0ULL || SizeB == 0ULL) {
        return 0;
    }
    if (StartA <= StartB) {
        return ((StartB - StartA) < SizeA) ? 1 : 0;
    }
    return ((StartA - StartB) < SizeB) ? 1 : 0;
}

/* Translate every NAGI_PHX_* return code (and -ETIME from PSP/SMU wait loops)
 * to its Windows NTSTATUS. Positive values violate the Phoenix negative-error
 * contract and fail closed to STATUS_INTERNAL_ERROR rather than succeeding. */
BC250_PHX_HOST_INLINE int32_t
Bc250PhxErrorToNtStatus(int PhxError)
{
    if (PhxError > 0) {
        return BC250_PHX_NTSTATUS_INTERNAL_ERROR;
    }
    switch (PhxError) {
    case NAGI_PHX_OK:
        return BC250_PHX_NTSTATUS_SUCCESS;
    case NAGI_PHX_ERR_INVALID:
        return BC250_PHX_NTSTATUS_INVALID_PARAMETER;
    case NAGI_PHX_ERR_NOMEM:
        return BC250_PHX_NTSTATUS_INSUFFICIENT_RESOURCES;
    case NAGI_PHX_ERR_IO:
        return BC250_PHX_NTSTATUS_IO_DEVICE_ERROR;
    case NAGI_PHX_ERR_NODEV:
        return BC250_PHX_NTSTATUS_DEVICE_REMOVED;
    case NAGI_PHX_ERR_BUSY:
        return BC250_PHX_NTSTATUS_DEVICE_BUSY;
    case NAGI_PHX_ERR_NOSPC:
        return BC250_PHX_NTSTATUS_INSUFFICIENT_RESOURCES;
    case BC250_PHX_ERR_ETIME:
    case NAGI_PHX_ERR_TIMEOUT:
        return BC250_PHX_NTSTATUS_IO_TIMEOUT;
    case NAGI_PHX_ERR_NOTSUPP:
        return BC250_PHX_NTSTATUS_NOT_SUPPORTED;
    case NAGI_PHX_ERR_OVERFLOW:
        return BC250_PHX_NTSTATUS_INTEGER_OVERFLOW;
    case NAGI_PHX_ERR_IRQL:
        return BC250_PHX_NTSTATUS_INVALID_DEVICE_STATE;
    case NAGI_PHX_ERR_ALLOWLIST:
        return BC250_PHX_NTSTATUS_ACCESS_DENIED;
    case NAGI_PHX_ERR_NOT_READY:
        return BC250_PHX_NTSTATUS_DEVICE_NOT_READY;
    case NAGI_PHX_ERR_TRAP:
        return BC250_PHX_NTSTATUS_INTERNAL_ERROR;
    case NAGI_PHX_ERR_GART_LOSS:
        return BC250_PHX_NTSTATUS_DEVICE_DATA_ERROR;
    case NAGI_PHX_ERR_MSI_COUNT:
        return BC250_PHX_NTSTATUS_DEVICE_CONFIGURATION_ERROR;
    default:
        return BC250_PHX_NTSTATUS_UNSUCCESSFUL;
    }
}

/* Classify a DMUB boot/resume failure for KMD start/restart fail-closed policy.
 * Returns 1 (fatal -> STATUS_DEVICE_HARDWARE_ERROR) when the adapter is poisoned
 * for same-boot rebind, trapped, or lost hardware access (D3 / HIBERNATE), or
 * when status is unavailable. Clean soft failures (missing/invalid VFCT or FW,
 * cleanly halted timeout) return 0 so KMD falls back to eDP-only mode. */
BC250_PHX_HOST_INLINE int
Bc250PhxDmubFailureIsFatal(const NagiPhxStatus *Status)
{
    if (Status == 0) {
        return 1;
    }
    if (Status->same_boot_rebind_forbidden ||
        Status->trapped ||
        Status->gfx_power_state == NAGI_PHX_GFX_POWER_D3 ||
        Status->gfx_power_state == NAGI_PHX_GFX_POWER_HIBERNATE)
    {
        return 1;
    }
    return 0;
}

/* Map a failed DMUB boot outcome (status query rc + NagiPhxStatus) to WDDM
 * start NTSTATUS: fatal failure aborts start closed with
 * STATUS_DEVICE_HARDWARE_ERROR; clean soft-fail returns STATUS_SUCCESS. */
BC250_PHX_HOST_INLINE int32_t
Bc250PhxDmubBootFailureToNtStatus(int StatusRc, const NagiPhxStatus *Status)
{
    if (StatusRc != NAGI_PHX_OK || Bc250PhxDmubFailureIsFatal(Status)) {
        return BC250_PHX_NTSTATUS_DEVICE_HARDWARE_ERROR;
    }
    return BC250_PHX_NTSTATUS_SUCCESS;
}

/* Evaluate per-adapter operational health, forward-operation admission, and
 * same-boot PDO poison requirements from NagiPhxStatus and optional journal.
 * Note: Status->trap_count is monotonic lifetime telemetry and is intentionally
 * NOT reset by nagi_phx_clear_trap_state(); active trap blocking reads
 * Status->trapped strictly (matching nagi_phx_forward_op_blocked()). */
BC250_PHX_HOST_INLINE int
Bc250PhxEvalAdapterHealth(const NagiPhxStatus *Status,
                          const NagiPhxAcquireJournal *Journal,
                          BC250_PHX_ADAPTER_HEALTH *OutHealth)
{
    uint32_t flags = 0u;
    int trapped;
    int rebindForbidden;
    int quarantined;
    int unwindFailed;
    int gpuHalted;
    int powerReadable;
    int poison;
    int err = NAGI_PHX_OK;

    if (Status == 0 || OutHealth == 0) {
        return BC250_PHX_HOST_ERR_NULL;
    }
    if (Bc250PhxHostRangesOverlap(OutHealth, sizeof(*OutHealth), Status, sizeof(*Status)) ||
        (Journal != 0 &&
         Bc250PhxHostRangesOverlap(OutHealth, sizeof(*OutHealth), Journal, sizeof(*Journal))))
    {
        return BC250_PHX_HOST_ERR_INVALID;
    }

    trapped = Status->trapped ? 1 : 0;
    rebindForbidden = (Status->same_boot_rebind_forbidden ||
                       (Journal != 0 && Journal->same_boot_rebind_forbidden)) ? 1 : 0;
    quarantined = (Status->quarantined_resources > 0u ||
                   (Journal != 0 && Journal->quarantined_resources > 0u)) ? 1 : 0;
    unwindFailed = (Journal != 0 && Journal->unwind_failed_mask != 0u) ? 1 : 0;
    gpuHalted = (Status->gpu_halt_confirmed &&
                 (Journal == 0 || Journal->gpu_halt_confirmed)) ? 1 : 0;
    powerReadable = (Status->gfx_power_state == NAGI_PHX_GFX_POWER_ON) ? 1 : 0;

    poison = (rebindForbidden || ((quarantined || unwindFailed) && !gpuHalted)) ? 1 : 0;

    if (trapped) {
        flags |= BC250_PHX_HEALTH_TRAPPED;
    }
    if (!powerReadable) {
        flags |= BC250_PHX_HEALTH_POWER_NOT_READABLE;
    }
    if (quarantined) {
        flags |= BC250_PHX_HEALTH_QUARANTINE_ACTIVE;
    }
    if (unwindFailed) {
        flags |= BC250_PHX_HEALTH_UNWIND_INCOMPLETE;
    }
    if (poison) {
        flags |= BC250_PHX_HEALTH_POISON_ADAPTER;
    }
    if (Status->started && !trapped && !poison && !rebindForbidden && powerReadable) {
        flags |= BC250_PHX_HEALTH_ALLOW_FORWARD_OPS;
    }

    if (Status->first_error != 0) {
        err = (int)Status->first_error;
    } else if (Status->last_error != 0) {
        err = (int)Status->last_error;
    } else if (Journal != 0 && Journal->last_error != 0) {
        err = (int)Journal->last_error;
    } else if (Journal != 0 && Journal->first_cleanup_error != 0) {
        err = (int)Journal->first_cleanup_error;
    }

    OutHealth->Flags = flags;
    if (err != NAGI_PHX_OK) {
        OutHealth->PrimaryStatus = Bc250PhxErrorToNtStatus(err);
    } else if (trapped) {
        OutHealth->PrimaryStatus = BC250_PHX_NTSTATUS_INTERNAL_ERROR;
    } else if (poison) {
        OutHealth->PrimaryStatus = BC250_PHX_NTSTATUS_INVALID_DEVICE_STATE;
    } else if (Status->started && !powerReadable) {
        OutHealth->PrimaryStatus = BC250_PHX_NTSTATUS_DEVICE_NOT_READY;
    } else {
        OutHealth->PrimaryStatus = BC250_PHX_NTSTATUS_SUCCESS;
    }
    return BC250_PHX_HOST_OK;
}

/* Validate NagiPhxHostOps completeness and symmetric creator/teardown pairs
 * before calling nagi_phx_adapter_create().
 * For M4/M5 runtime inventories, enforces every callback actually required by
 * nagi_phx_order_start() (including recover_gart in Step 3 GMC hw_init and
 * pciep_rreg32/pciep_wreg32 in Step 10 SDMA doorbell range) while keeping
 * optional indirect_* callbacks pair-checked only. */
BC250_PHX_HOST_INLINE int
Bc250PhxHostOpsValidate(const NagiPhxInventory *Inv,
                        const NagiPhxHostOps *Ops,
                        uint32_t *OutMissingMask)
{
    uint32_t miss = 0u;

    if (Inv == 0 || Ops == 0) {
        return BC250_PHX_HOST_ERR_NULL;
    }
    if (OutMissingMask != 0 &&
        (Bc250PhxHostRangesOverlap(OutMissingMask, sizeof(*OutMissingMask), Inv, sizeof(*Inv)) ||
         Bc250PhxHostRangesOverlap(OutMissingMask, sizeof(*OutMissingMask), Ops, sizeof(*Ops))))
    {
        return BC250_PHX_HOST_ERR_INVALID;
    }

    if (Ops->alloc_zero == 0 || Ops->free_mem == 0) {
        miss |= BC250_PHX_OP_MISS_MEM;
    }
    if (Ops->rreg32 == 0 || Ops->wreg32 == 0) {
        miss |= BC250_PHX_OP_MISS_MMIO;
    }
    if (Ops->current_irql == 0) {
        miss |= BC250_PHX_OP_MISS_IRQL;
    }
    if (Ops->lock_acquire == 0 || Ops->lock_release == 0) {
        miss |= BC250_PHX_OP_MISS_LOCK;
    }
    if (Ops->current_thread_id == 0) {
        miss |= BC250_PHX_OP_MISS_TID;
    }

    if ((Ops->schedule_work != 0) != (Ops->cancel_work_sync != 0)) {
        miss |= BC250_PHX_OP_MISS_WORK_PAIR;
    }
    if ((Ops->alloc_dma_bo != 0) != (Ops->free_dma_bo != 0)) {
        miss |= BC250_PHX_OP_MISS_DMA_BO_PAIR;
    }
    if ((Ops->load_firmware != 0) != (Ops->release_firmware != 0)) {
        miss |= BC250_PHX_OP_MISS_FW_PAIR;
    }
    if ((Ops->indirect_rreg32 != 0) != (Ops->indirect_wreg32 != 0)) {
        miss |= BC250_PHX_OP_MISS_INDIRECT_PAIR;
    }
    if ((Ops->indirect_rreg64 != 0) != (Ops->indirect_wreg64 != 0)) {
        miss |= BC250_PHX_OP_MISS_INDIRECT64_PAIR;
    }
    if ((Ops->pcie_rreg32 != 0) != (Ops->pcie_wreg32 != 0)) {
        miss |= BC250_PHX_OP_MISS_PCIE_PAIR;
    }
    if ((Ops->pciep_rreg32 != 0) != (Ops->pciep_wreg32 != 0)) {
        miss |= BC250_PHX_OP_MISS_PCIEP_PAIR;
    }

    if (Inv->require_m4_memory_proof || Inv->enable_m5_runtime) {
        if (Ops->wdoorbell32 == 0 || Ops->wdoorbell64 == 0) {
            miss |= BC250_PHX_OP_MISS_DOORBELL;
        }
        if (Ops->alloc_dma_bo == 0 || Ops->free_dma_bo == 0) {
            miss |= BC250_PHX_OP_MISS_DMA_BO;
        }
        if (Ops->recover_gart == 0) {
            miss |= BC250_PHX_OP_MISS_RECOVER_GART;
        }
        if (Ops->load_firmware == 0 || Ops->release_firmware == 0) {
            miss |= BC250_PHX_OP_MISS_FW;
        }
        if (Ops->pci_read_config32 == 0 || Ops->pci_set_master == 0) {
            miss |= BC250_PHX_OP_MISS_PCI;
        }
        if (Ops->stall_us == 0 || Ops->sleep_ms == 0 || Ops->monotonic_ns == 0) {
            miss |= BC250_PHX_OP_MISS_TIME;
        }
        if (Ops->pcie_rreg32 == 0 || Ops->pcie_wreg32 == 0) {
            miss |= BC250_PHX_OP_MISS_PCIE;
        }
        if (Inv->enable_m5_runtime && (Ops->pciep_rreg32 == 0 || Ops->pciep_wreg32 == 0)) {
            miss |= BC250_PHX_OP_MISS_PCIEP;
        }
        if (Ops->schedule_work == 0 || Ops->cancel_work_sync == 0) {
            miss |= BC250_PHX_OP_MISS_WORK;
        }
        if (Ops->on_trap == 0) {
            miss |= BC250_PHX_OP_MISS_TRAP;
        }
    }

    if (OutMissingMask != 0) {
        *OutMissingMask = miss;
    }
    return (miss == 0u) ? BC250_PHX_HOST_OK : BC250_PHX_HOST_ERR_MISSING_OPS;
}

/* Defense-in-depth BAR5 MMIO dword bounds guard (matches nagi_phx_svc_mmio_pci.c). */
BC250_PHX_HOST_INLINE int
Bc250PhxHostMmioBoundsValid(uint64_t Bar5Len, uint32_t DwordOffset)
{
    uint64_t byteOff;

    if (Bar5Len < 4ULL) {
        return 0;
    }
    byteOff = (uint64_t)DwordOffset << 2;
    return (byteOff <= (Bar5Len - 4ULL)) ? 1 : 0;
}

/* Return the verified Phoenix BAR5 dword span for a PRESENT IP discovery segment.
 * NBIF seg1 span 0x80u covers full nbio_7_7_0_offset.h BASE_IDX=1 up to 0x7F
 * without overlapping NBIF seg2 at 0xD20. DMU and VCN are read-only in BAR5. */
BC250_PHX_HOST_INLINE uint32_t
Bc250PhxHostBar5SegmentSpan(uint16_t HwId, uint8_t Seg, int IsWrite)
{
    switch (HwId) {
    case NAGI_PHX_HWID_NBIF:
        if (Seg == 0u) {
            return 0x20u;
        }
        if (Seg == 1u) {
            return 0x80u;
        }
        if (Seg == 2u) {
            return 0x200u;
        }
        return 0x1000u;
    case NAGI_PHX_HWID_ATHUB:
        return 0x100u;
    case NAGI_PHX_HWID_HDP:
        return 0x180u;
    case NAGI_PHX_HWID_OSSSYS:
        return 0x1C0u;
    case NAGI_PHX_HWID_MMHUB:
        return 0xC00u;
    case NAGI_PHX_HWID_LSDMA:
        return 0x200u;
    case NAGI_PHX_HWID_MP0:
    case NAGI_PHX_HWID_MP1:
    case NAGI_PHX_HWID_SMUIO:
        return 0x1000u;
    case NAGI_PHX_HWID_GC:
    case NAGI_PHX_HWID_SDMA0:
        if (Seg == 0u) {
            return 0x2200u;
        }
        if (Seg == 1u) {
            return 0x6000u;
        }
        return 0x1000u;
    case NAGI_PHX_HWID_DMU:
        return (IsWrite != 0) ? 0u : 0x2000u;
    case NAGI_PHX_HWID_VCN:
        return (IsWrite != 0) ? 0u : 0x600u;
    default:
        return 0u;
    }
}

/* Exact DCN 3.1.4 DMU seg2 MMIO allow-list (dword offsets relative to seg2).
 * RW: REGION5, CW3..CW6, INBOX1/OUTBOX0/OUTBOX1, SCRATCH0/7/14/15,
 *     DMCUB_CNTL, GPINT_DATAIN1, DMCUB_CNTL2, MMHUBBUB_SOFT_RESET (bit 8 only).
 * RO: CC_DC_PIPE_DIS, SCRATCH1, GPINT_DATAOUT, DMCUB_SEC_CNTL, CW0..CW2. */
#define BC250_PHX_DMUB_MMHUBBUB_SOFT_RESET_REL 0x0342u
#define BC250_PHX_DMUB_DMUIF_SOFT_RESET_MASK   0x00000100u

BC250_PHX_HOST_INLINE int
Bc250PhxHostAllowDmubSeg2Rel(uint32_t RelDw, int IsWrite)
{
    if (RelDw == 0x0198u || RelDw == 0x0199u || RelDw == 0x01A2u ||
        (RelDw >= 0x01A8u && RelDw <= 0x01ABu) ||
        (RelDw >= 0x01B0u && RelDw <= 0x01B3u) ||
        (RelDw >= 0x01BBu && RelDw <= 0x01C2u) ||
        (RelDw >= 0x01D4u && RelDw <= 0x01DFu) ||
        RelDw == 0x01E3u || RelDw == 0x01EAu ||
        RelDw == 0x01F1u || RelDw == 0x01F2u ||
        RelDw == 0x01F6u || RelDw == 0x01F8u ||
        RelDw == 0x0200u || RelDw == BC250_PHX_DMUB_MMHUBBUB_SOFT_RESET_REL)
    {
        return 1;
    }
    if (IsWrite != 0) {
        return 0;
    }
    if (RelDw == 0x00CAu || RelDw == 0x01E4u ||
        RelDw == 0x01F9u || RelDw == 0x01CEu ||
        (RelDw >= 0x01A5u && RelDw <= 0x01A7u) ||
        (RelDw >= 0x01ADu && RelDw <= 0x01AFu) ||
        (RelDw >= 0x01B5u && RelDw <= 0x01BAu))
    {
        return 1;
    }
    return 0;
}

/* MMHUBBUB_SOFT_RESET (0x0342) write guard: only bit 8 (DMUIF_SOFT_RESET) may
 * change; all other bits must remain identical to the live register value. */
BC250_PHX_HOST_INLINE int
Bc250PhxHostDmubSoftResetWriteAllowed(uint32_t CurVal, uint32_t NewVal)
{
    if (CurVal == 0xFFFFFFFFu) {
        return 0;
    }
    return (((NewVal ^ CurVal) & ~BC250_PHX_DMUB_DMUIF_SOFT_RESET_MASK) == 0u) ? 1 : 0;
}

/* Phoenix host BAR5 MMIO allowlist shared by KMD (phoenix_host.c) and host tests:
 * - Enforces Bc250PhxHostMmioBoundsValid(Bar5Len, DwordOff).
 * - Unconditionally denies writes to active DCN 3.1.4 HUBP/OTG/DIO/PWRSEQ pipes,
 *   non-allowlisted DMU seg2 offsets, DMU seg3 (+0x1000), and VCN (+0x600 when off).
 * - Admits exact allow-listed DMUB seg2 RW offsets on PRESENT DMU seg2.
 * - Admits the remapped HDP flush window [remapDw, remapDw + 2).
 * - Admits verified PRESENT Phoenix IP discovery BAR5 windows, plus the narrow
 *   NBIF seg5 BIF_BX1 sub-window [baseDw + 0x8E00, baseDw + 0x8F00) covering
 *   regBIF_BX1_INTERRUPT_CNTL (0x8E11), regBIF_BX1_INTERRUPT_CNTL2 (0x8E12),
 *   and regBIF_BX1_BIF_FB_EN (0x8E20) without opening 0x1000..0x8DFF. */
BC250_PHX_HOST_INLINE int
Bc250PhxHostAllowBar5Offset(const NagiPhxInventory *Inv,
                            uint64_t Bar5Len,
                            uint32_t DmuSeg2Dw,
                            uint32_t DwordOff,
                            int IsWrite)
{
    uint32_t i;

    if (Inv == 0 || !Bc250PhxHostMmioBoundsValid(Bar5Len, DwordOff)) {
        return 0;
    }

    if (IsWrite != 0) {
        if (DmuSeg2Dw != 0u &&
            DwordOff >= DmuSeg2Dw &&
            (DwordOff - DmuSeg2Dw) < 0x0B00u &&
            !Bc250PhxHostAllowDmubSeg2Rel(DwordOff - DmuSeg2Dw, 1))
        {
            return 0;
        }
        for (i = 0u; i < Inv->ip_row_count && i < NAGI_PHX_MAX_IP_ROWS; i++) {
            const NagiPhxIpRow *row = &Inv->ip_rows[i];

            if (row->hw_id == NAGI_PHX_HWID_DMU) {
                if (row->base_count > 2u) {
                    uint32_t b2 = row->bases[2];
                    if (b2 != 0u &&
                        ((uint64_t)b2 * 4ULL) < Bar5Len &&
                        DwordOff >= b2 &&
                        (DwordOff - b2) < 0x0B00u)
                    {
                        if (row->harvest != (uint8_t)NAGI_PHX_HARVEST_PRESENT ||
                            (DmuSeg2Dw != 0u && DmuSeg2Dw != b2) ||
                            !Bc250PhxHostAllowDmubSeg2Rel(DwordOff - b2, 1))
                        {
                            return 0;
                        }
                    }
                }
                if (row->base_count > 3u) {
                    uint32_t b3 = row->bases[3];
                    if (b3 != 0u &&
                        ((uint64_t)b3 * 4ULL) < Bar5Len &&
                        DwordOff >= b3 &&
                        (DwordOff - b3) < 0x1000u)
                    {
                        return 0;
                    }
                }
            } else if (row->hw_id == NAGI_PHX_HWID_VCN && !Inv->enable_vcn) {
                uint8_t s;

                for (s = 0u; s < row->base_count && s < NAGI_PHX_MAX_BASES; s++) {
                    uint32_t bv = row->bases[s];
                    if (bv != 0u &&
                        ((uint64_t)bv * 4ULL) < Bar5Len &&
                        DwordOff >= bv &&
                        (DwordOff - bv) < 0x600u)
                    {
                        return 0;
                    }
                }
            }
        }
    }

    if (Inv->rmmio_remap_offset != 0ULL &&
        (Inv->rmmio_remap_offset & 3ULL) == 0ULL &&
        Inv->rmmio_remap_offset < Bar5Len &&
        (Inv->rmmio_remap_offset >> 2) <= 0xFFFFFFFFULL)
    {
        uint32_t remapDw = (uint32_t)(Inv->rmmio_remap_offset >> 2);
        if (DwordOff >= remapDw && (DwordOff - remapDw) < 2u) {
            return 1;
        }
    }

    for (i = 0u; i < Inv->ip_row_count && i < NAGI_PHX_MAX_IP_ROWS; i++) {
        const NagiPhxIpRow *row = &Inv->ip_rows[i];
        uint8_t s;

        if (row->harvest != (uint8_t)NAGI_PHX_HARVEST_PRESENT) {
            continue;
        }
        for (s = 0u; s < row->base_count && s < NAGI_PHX_MAX_BASES; s++) {
            uint32_t baseDw = row->bases[s];
            uint32_t spanDw;

            if (((uint64_t)baseDw * 4ULL) >= Bar5Len) {
                continue;
            }
            spanDw = (row->hw_id == NAGI_PHX_HWID_VCN && Inv->enable_vcn)
                         ? 0x800u
                         : Bc250PhxHostBar5SegmentSpan(row->hw_id, s, IsWrite);
            if (spanDw != 0u && DwordOff >= baseDw && (DwordOff - baseDw) < spanDw) {
                return 1;
            }
            if (row->hw_id == NAGI_PHX_HWID_DMU && s == 2u && IsWrite != 0) {
                if (baseDw != 0u &&
                    (DmuSeg2Dw == 0u || DmuSeg2Dw == baseDw) &&
                    DwordOff >= baseDw &&
                    Bc250PhxHostAllowDmubSeg2Rel(DwordOff - baseDw, 1))
                {
                    return 1;
                }
            }
            if (row->hw_id == NAGI_PHX_HWID_NBIF && s == 5u && DwordOff >= baseDw) {
                uint32_t rel = DwordOff - baseDw;
                if (rel >= 0x8E00u && rel < 0x8F00u) {
                    return 1;
                }
            }
        }
    }

    return 0;
}

/* Phoenix host SMN indirect register allowlist shared by KMD (phoenix_host.c)
 * and host tests:
 * - IsRsmuDword == 0: byte-addressed PCIE indirect (RegAddr must be 4B-aligned).
 * - IsRsmuDword != 0: dword-addressed RSMU / PCIE port indirect.
 * - Admits narrow NBIF seg3 and seg5 SMN windows (including when base == 0):
 *     - seg3 + [0x4F0A00, 0x4F0C00): GDC0_BIF_IH/VCN0/CSDMA_DOORBELL_RANGE
 *     - seg5 + [0x8E00, 0x8F00):     BIF_BX1_INTERRUPT_CNTL/2 & BIF_BX1_BIF_FB_EN
 *     - seg5 + [0xD200, 0xD300):     RCC_DEV0_EPF5_STRAP4
 *     - seg5 + [0x420000, 0x420300): BIF0_PCIE_CNTL2/CPM/TX_POWER_CTRL_1/MST_CTRL_3
 * - Admits high-SMN (>= 0x100000 dwords) segments of MP0/MP1/SMUIO/GC/MMHUB/
 *   HDP/OSSSYS/ATHUB within [baseDw, baseDw + 0x40000). */
BC250_PHX_HOST_INLINE int
Bc250PhxHostAllowSmnAddr(const NagiPhxInventory *Inv,
                         uint32_t RegAddr,
                         int IsRsmuDword)
{
    uint32_t dwordAddr;
    uint32_t i;

    if (Inv == 0 || RegAddr == 0u) {
        return 0;
    }
    if (IsRsmuDword == 0 && (RegAddr & 3u) != 0u) {
        return 0;
    }
    dwordAddr = (IsRsmuDword != 0) ? RegAddr : (RegAddr >> 2);
    if (dwordAddr == 0u) {
        return 0;
    }

    for (i = 0u; i < Inv->ip_row_count && i < NAGI_PHX_MAX_IP_ROWS; i++) {
        const NagiPhxIpRow *row = &Inv->ip_rows[i];
        uint8_t s;

        if (row->harvest != (uint8_t)NAGI_PHX_HARVEST_PRESENT) {
            continue;
        }
        switch (row->hw_id) {
        case NAGI_PHX_HWID_NBIF:
            if (row->base_count > 3u) {
                uint32_t b3 = row->bases[3];
                if (dwordAddr >= b3) {
                    uint32_t rel = dwordAddr - b3;
                    if (rel >= 0x4F0A00u && rel < 0x4F0C00u) {
                        return 1;
                    }
                }
            }
            if (row->base_count > 5u) {
                uint32_t b5 = row->bases[5];
                if (dwordAddr >= b5) {
                    uint32_t rel = dwordAddr - b5;
                    if ((rel >= 0x8E00u && rel < 0x8F00u) ||
                        (rel >= 0xD200u && rel < 0xD300u) ||
                        (rel >= 0x420000u && rel < 0x420300u))
                    {
                        return 1;
                    }
                }
            }
            break;
        case NAGI_PHX_HWID_MP0:
        case NAGI_PHX_HWID_MP1:
        case NAGI_PHX_HWID_SMUIO:
        case NAGI_PHX_HWID_GC:
        case NAGI_PHX_HWID_MMHUB:
        case NAGI_PHX_HWID_HDP:
        case NAGI_PHX_HWID_OSSSYS:
        case NAGI_PHX_HWID_ATHUB:
            for (s = 0u; s < row->base_count && s < NAGI_PHX_MAX_BASES; s++) {
                uint32_t baseDw = row->bases[s];
                if (baseDw >= 0x100000u &&
                    dwordAddr >= baseDw &&
                    (dwordAddr - baseDw) < 0x40000u)
                {
                    return 1;
                }
            }
            break;
        default:
            break;
        }
    }

    return 0;
}

/* Defense-in-depth BAR2 32-bit doorbell bounds guard. */
BC250_PHX_HOST_INLINE int
Bc250PhxHostDoorbell32Valid(uint64_t Bar2Len, uint32_t MaxAssignment, uint32_t Index)
{
    uint64_t byteOff;

    if (Bar2Len < 4ULL) {
        return 0;
    }
    if (MaxAssignment != 0u && Index > MaxAssignment) {
        return 0;
    }
    byteOff = (uint64_t)Index << 2;
    return (byteOff <= (Bar2Len - 4ULL)) ? 1 : 0;
}

/* Defense-in-depth BAR2 64-bit doorbell alignment (even dword index) & bounds guard. */
BC250_PHX_HOST_INLINE int
Bc250PhxHostDoorbell64Valid(uint64_t Bar2Len, uint32_t MaxAssignment, uint32_t Index)
{
    uint64_t byteOff;

    if (Bar2Len < 8ULL || (Index & 1u) != 0u) {
        return 0;
    }
    if (MaxAssignment != 0u && Index > MaxAssignment) {
        return 0;
    }
    byteOff = (uint64_t)Index << 2;
    return (byteOff <= (Bar2Len - 8ULL)) ? 1 : 0;
}

/* Defense-in-depth Vega10+ full-page 4 KiB MES 64-bit doorbell guard
 * (MesDbStartDw must be >= 2048 dwords [0x800, strictly past static table +
 * 4 KiB paging page], 4 KiB / 1024-dword aligned, and the full 4 KiB MES page
 * must fit inside Bar2Len). */
BC250_PHX_HOST_INLINE int
Bc250PhxHostMesDoorbell64Valid(uint64_t Bar2Len, uint32_t MesDbStartDw, uint32_t Index)
{
    uint64_t pageByteOff;

    if (Bar2Len < 4096ULL || MesDbStartDw < BC250_PHX_MES_DB_MIN_START_DW ||
        (MesDbStartDw & 1023u) != 0u)
    {
        return 0;
    }
    if (MesDbStartDw > (0xFFFFFFFFu - 1022u)) {
        return 0;
    }
    pageByteOff = (uint64_t)MesDbStartDw << 2;
    if (pageByteOff > (Bar2Len - 4096ULL)) {
        return 0;
    }
    if ((Index & 1u) != 0u || Index < MesDbStartDw || Index > (MesDbStartDw + 1022u)) {
        return 0;
    }
    return 1;
}

BC250_PHX_HOST_INLINE int
Bc250PhxHostStrEq(const char *A, const char *B)
{
    uint32_t i;

    for (i = 0u; i < BC250_PHX_FW_NAME_MAX; i++) {
        if (A[i] != B[i]) {
            return 0;
        }
        if (A[i] == '\0') {
            return 1;
        }
    }
    return 0;
}

/* Validate a flat DriverStore firmware filename strictly against the Phoenix
 * 11-file baseline (or 12-file with VCN 4.0.2) allowlist matching
 * driver/phoenix/nagi_phx_firmware.c. Rejects separators, traversal, and
 * unapproved names before KMD opens any file under %13%\. */
BC250_PHX_HOST_INLINE int
Bc250PhxHostFwNameAllowed(const char *Name, int IncludeVcn)
{
    static const char *const kAllowed[12] = {
        "psp_13_0_4_toc.bin",
        "psp_13_0_4_ta.bin",
        "gc_11_0_1_imu.bin",
        "gc_11_0_1_rlc.bin",
        "gc_11_0_1_pfp.bin",
        "gc_11_0_1_me.bin",
        "gc_11_0_1_mec.bin",
        "gc_11_0_1_mes_2.bin",
        "gc_11_0_1_mes1.bin",
        "sdma_6_0_1.bin",
        "dcn_3_1_4_dmcub.bin",
        "vcn_4_0_2.bin"
    };
    uint32_t limit = (IncludeVcn != 0) ? 12u : 11u;
    uint32_t i;

    if (Name == 0 || Name[0] == '\0') {
        return 0;
    }
    for (i = 0u; i < BC250_PHX_FW_NAME_MAX && Name[i] != '\0'; i++) {
        unsigned char c = (unsigned char)Name[i];
        if (c < 0x21u || c > 0x7Eu || c == '/' || c == '\\' || c == ':') {
            return 0;
        }
    }
    if (i == 0u || i >= BC250_PHX_FW_NAME_MAX) {
        return 0;
    }
    for (i = 0u; i < limit; i++) {
        if (Bc250PhxHostStrEq(Name, kAllowed[i])) {
            return 1;
        }
    }
    return 0;
}

/* Validate a host-allocated NagiPhxDmaBo against alignment, domain, 44-bit
 * system-DMA / 48-bit VRAM PA limits, aperture bounds, and
 * NagiPhxInventory.reserved_ranges[].
 * Note: gpu_mc_addr honors full requested Align (e.g. 64 KiB for GFX11/MES),
 * while phys_addr honors 4 KiB GART/page alignment matching sys_dma_pa_valid(). */
BC250_PHX_HOST_INLINE int
Bc250PhxHostDmaBoValidate(const NagiPhxInventory *Inv,
                          uint64_t ReqSize,
                          uint32_t Align,
                          uint32_t Domain,
                          const NagiPhxDmaBo *Bo)
{
    uint64_t effAlign;
    uint32_t i;

    if (Inv == 0 || Bo == 0) {
        return BC250_PHX_HOST_ERR_NULL;
    }
    if (ReqSize == 0ULL || Bo->handle == 0 || Bo->cpu_va == 0) {
        return BC250_PHX_HOST_ERR_INVALID;
    }
    if (Align == 0u) {
        effAlign = BC250_PHX_DMA_PAGE_BYTES;
    } else {
        if (Align < (uint32_t)BC250_PHX_DMA_PAGE_BYTES || (Align & (Align - 1u)) != 0u) {
            return BC250_PHX_HOST_ERR_INVALID;
        }
        effAlign = (uint64_t)Align;
    }
    if (Domain == 0u || (Domain & ~(BC250_PHX_DMA_DOMAIN_GTT | BC250_PHX_DMA_DOMAIN_VRAM)) != 0u) {
        return BC250_PHX_HOST_ERR_INVALID;
    }
    if (Bo->size < ReqSize || (Bo->size & (BC250_PHX_DMA_PAGE_BYTES - 1ULL)) != 0ULL) {
        return BC250_PHX_HOST_ERR_INVALID;
    }
    if (Bo->gpu_mc_addr == 0ULL || (Bo->gpu_mc_addr & (effAlign - 1ULL)) != 0ULL ||
        Bo->size > ((~(uint64_t)0ULL) - Bo->gpu_mc_addr))
    {
        return BC250_PHX_HOST_ERR_INVALID;
    }

    if (Bo->in_system) {
        if ((Domain & BC250_PHX_DMA_DOMAIN_GTT) == 0u) {
            return BC250_PHX_HOST_ERR_INVALID;
        }
        if (Bo->phys_addr == 0ULL ||
            (Bo->phys_addr & (BC250_PHX_DMA_PAGE_BYTES - 1ULL)) != 0ULL ||
            Bo->phys_addr >= BC250_PHX_DMA_PA_LIMIT ||
            Bo->size > (BC250_PHX_DMA_PA_LIMIT - Bo->phys_addr))
        {
            return BC250_PHX_HOST_ERR_INVALID;
        }
        if (Inv->gart_size == 0ULL || Inv->gart_start > ((~(uint64_t)0ULL) - Inv->gart_size) ||
            Bo->gpu_mc_addr < Inv->gart_start ||
            (Bo->gpu_mc_addr - Inv->gart_start) > Inv->gart_size ||
            Bo->size > (Inv->gart_size - (Bo->gpu_mc_addr - Inv->gart_start)))
        {
            return BC250_PHX_HOST_ERR_INVALID;
        }
    } else {
        if ((Domain & BC250_PHX_DMA_DOMAIN_VRAM) == 0u) {
            return BC250_PHX_HOST_ERR_INVALID;
        }
        if (Inv->vram_size == 0ULL || Inv->vram_start > ((~(uint64_t)0ULL) - Inv->vram_size) ||
            Bo->gpu_mc_addr < Inv->vram_start ||
            (Bo->gpu_mc_addr - Inv->vram_start) > Inv->vram_size ||
            Bo->size > (Inv->vram_size - (Bo->gpu_mc_addr - Inv->vram_start)))
        {
            return BC250_PHX_HOST_ERR_INVALID;
        }
        if (Bo->phys_addr != 0ULL &&
            ((Bo->phys_addr & (BC250_PHX_DMA_PAGE_BYTES - 1ULL)) != 0ULL ||
             Bo->phys_addr >= BC250_PHX_VRAM_PA_LIMIT ||
             Bo->size > (BC250_PHX_VRAM_PA_LIMIT - Bo->phys_addr)))
        {
            return BC250_PHX_HOST_ERR_INVALID;
        }
    }

    if (Inv->reserved_range_count > NAGI_PHX_MAX_RESERVED) {
        return BC250_PHX_HOST_ERR_INVALID;
    }
    for (i = 0u; i < Inv->reserved_range_count; i++) {
        uint64_t rStart = Inv->reserved_ranges[i].start;
        uint64_t rSize = Inv->reserved_ranges[i].size;
        if (rSize == 0ULL || rStart > ((~(uint64_t)0ULL) - rSize)) {
            return BC250_PHX_HOST_ERR_INVALID;
        }
        if (Bc250PhxHostU64RangesOverlap(Bo->gpu_mc_addr, Bo->size, rStart, rSize)) {
            return BC250_PHX_HOST_ERR_CONFLICT;
        }
    }
    return BC250_PHX_HOST_OK;
}

BC250_PHX_HOST_INLINE void
Bc250PhxHostBoLedgerInit(BC250_PHX_HOST_BO_LEDGER *Ledger)
{
    uint8_t *p;
    size_t i;

    if (Ledger == 0) {
        return;
    }
    p = (uint8_t *)Ledger;
    for (i = 0u; i < sizeof(*Ledger); i++) {
        p[i] = 0u;
    }
}

/* Arm or disarm quarantine mode.
 * Arming quarantine (Active != 0) clears any stale GpuHaltConfirmed flag.
 * Disarming quarantine (Active == 0) refuses with BC250_PHX_HOST_ERR_NOT_HALTED
 * while unhalted quarantined BOs still exist. */
BC250_PHX_HOST_INLINE int
Bc250PhxHostBoLedgerSetQuarantine(BC250_PHX_HOST_BO_LEDGER *Ledger, int Active)
{
    if (Ledger == 0) {
        return BC250_PHX_HOST_ERR_NULL;
    }
    if (Active != 0) {
        Ledger->QuarantineMode = 1u;
        Ledger->GpuHaltConfirmed = 0u;
    } else {
        if (Ledger->QuarantinedCount > 0u && Ledger->GpuHaltConfirmed == 0u) {
            return BC250_PHX_HOST_ERR_NOT_HALTED;
        }
        Ledger->QuarantineMode = 0u;
    }
    return BC250_PHX_HOST_OK;
}

/* Record a newly allocated DMA BO after validating placement, reserved ranges,
 * handle uniqueness, and non-overlap of GPU MC, system PA, and CPU VA against
 * all LIVE and QUARANTINED BOs. Clears any stale GpuHaltConfirmed flag once
 * a fresh LIVE allocation is admitted. */
BC250_PHX_HOST_INLINE int
Bc250PhxHostBoLedgerTrackAlloc(BC250_PHX_HOST_BO_LEDGER *Ledger,
                               const NagiPhxInventory *Inv,
                               uint64_t ReqSize,
                               uint32_t Align,
                               uint32_t Domain,
                               const NagiPhxDmaBo *Bo)
{
    int rc;
    uint32_t i;
    uint32_t freeIdx = BC250_PHX_HOST_MAX_BOS;

    if (Ledger == 0 || Inv == 0 || Bo == 0) {
        return BC250_PHX_HOST_ERR_NULL;
    }
    if (Bc250PhxHostRangesOverlap(Ledger, sizeof(*Ledger), Inv, sizeof(*Inv)) ||
        Bc250PhxHostRangesOverlap(Ledger, sizeof(*Ledger), Bo, sizeof(*Bo)))
    {
        return BC250_PHX_HOST_ERR_INVALID;
    }
    rc = Bc250PhxHostDmaBoValidate(Inv, ReqSize, Align, Domain, Bo);
    if (rc != BC250_PHX_HOST_OK) {
        return rc;
    }
    if (Bo->size > (uint64_t)(~(size_t)0u)) {
        return BC250_PHX_HOST_ERR_INVALID;
    }
    for (i = 0u; i < BC250_PHX_HOST_MAX_BOS; i++) {
        const BC250_PHX_HOST_BO_ENTRY *e = &Ledger->Entries[i];
        if (e->State == BC250_PHX_BO_SLOT_FREE) {
            if (freeIdx == BC250_PHX_HOST_MAX_BOS) {
                freeIdx = i;
            }
            continue;
        }
        if (e->Bo.handle == Bo->handle) {
            return BC250_PHX_HOST_ERR_CONFLICT;
        }
        if (Bc250PhxHostU64RangesOverlap(Bo->gpu_mc_addr, Bo->size, e->Bo.gpu_mc_addr, e->Bo.size)) {
            return BC250_PHX_HOST_ERR_CONFLICT;
        }
        if (Bo->in_system && e->Bo.in_system &&
            Bc250PhxHostU64RangesOverlap(Bo->phys_addr, Bo->size, e->Bo.phys_addr, e->Bo.size))
        {
            return BC250_PHX_HOST_ERR_CONFLICT;
        }
        if (Bc250PhxHostRangesOverlap(Bo->cpu_va, (size_t)Bo->size, e->Bo.cpu_va, (size_t)e->Bo.size)) {
            return BC250_PHX_HOST_ERR_CONFLICT;
        }
    }
    if (freeIdx == BC250_PHX_HOST_MAX_BOS) {
        return BC250_PHX_HOST_ERR_FULL;
    }
    Ledger->Entries[freeIdx].Bo = *Bo;
    Ledger->Entries[freeIdx].Domain = Domain;
    Ledger->Entries[freeIdx].State = BC250_PHX_BO_SLOT_LIVE;
    Ledger->LiveCount++;
    Ledger->GpuHaltConfirmed = 0u;
    return BC250_PHX_HOST_OK;
}

/* Request teardown of a tracked DMA BO by handle.
 * Always zeroes *OutBoToFree (when non-NULL) before searching so callers never
 * see stale handles on non-freeing paths.
 * If quarantine is active (QuarantineMode != 0 or QuarantinedCount > 0) and
 * GpuHaltConfirmed == 0, the BO moves from LIVE to QUARANTINED and OutAction
 * reports BC250_PHX_BO_ACTION_QUARANTINED. */
BC250_PHX_HOST_INLINE int
Bc250PhxHostBoLedgerRequestFree(BC250_PHX_HOST_BO_LEDGER *Ledger,
                                const void *Handle,
                                NagiPhxDmaBo *OutBoToFree,
                                uint32_t *OutAction)
{
    uint32_t i;

    if (Ledger == 0 || Handle == 0 || OutAction == 0) {
        return BC250_PHX_HOST_ERR_NULL;
    }
    if (Bc250PhxHostRangesOverlap(Ledger, sizeof(*Ledger), OutAction, sizeof(*OutAction)) ||
        (OutBoToFree != 0 &&
         (Bc250PhxHostRangesOverlap(Ledger, sizeof(*Ledger), OutBoToFree, sizeof(*OutBoToFree)) ||
          Bc250PhxHostRangesOverlap(OutBoToFree, sizeof(*OutBoToFree), OutAction, sizeof(*OutAction)))))
    {
        return BC250_PHX_HOST_ERR_INVALID;
    }

    *OutAction = BC250_PHX_BO_ACTION_NONE;
    if (OutBoToFree != 0) {
        uint8_t *op = (uint8_t *)OutBoToFree;
        size_t k;
        for (k = 0u; k < sizeof(*OutBoToFree); k++) {
            op[k] = 0u;
        }
    }

    for (i = 0u; i < BC250_PHX_HOST_MAX_BOS; i++) {
        BC250_PHX_HOST_BO_ENTRY *e = &Ledger->Entries[i];
        if (e->State == BC250_PHX_BO_SLOT_FREE) {
            continue;
        }
        if (e->Bo.handle == Handle) {
            if (e->State == BC250_PHX_BO_SLOT_QUARANTINED) {
                return BC250_PHX_HOST_ERR_ALREADY_QUARANTED;
            }
            if ((Ledger->QuarantineMode != 0u || Ledger->QuarantinedCount > 0u) &&
                Ledger->GpuHaltConfirmed == 0u)
            {
                e->State = BC250_PHX_BO_SLOT_QUARANTINED;
                if (Ledger->LiveCount > 0u) {
                    Ledger->LiveCount--;
                }
                Ledger->QuarantinedCount++;
                *OutAction = BC250_PHX_BO_ACTION_QUARANTINED;
                return BC250_PHX_HOST_OK;
            }
            if (OutBoToFree != 0) {
                *OutBoToFree = e->Bo;
            }
            {
                uint8_t *ep = (uint8_t *)e;
                size_t k;
                for (k = 0u; k < sizeof(*e); k++) {
                    ep[k] = 0u;
                }
            }
            if (Ledger->LiveCount > 0u) {
                Ledger->LiveCount--;
            }
            Ledger->TotalFreed++;
            *OutAction = BC250_PHX_BO_ACTION_FREE_NOW;
            return BC250_PHX_HOST_OK;
        }
    }
    return BC250_PHX_HOST_ERR_NOT_FOUND;
}

/* Mark GPU hardware halt confirmed (after nagi_phx_confirm_gpu_halt succeeds),
 * unlocking Bc250PhxHostBoLedgerDrainQuarantined(). */
BC250_PHX_HOST_INLINE int
Bc250PhxHostBoLedgerConfirmGpuHalt(BC250_PHX_HOST_BO_LEDGER *Ledger)
{
    if (Ledger == 0) {
        return BC250_PHX_HOST_ERR_NULL;
    }
    Ledger->GpuHaltConfirmed = 1u;
    Ledger->QuarantineMode = 0u;
    return BC250_PHX_HOST_OK;
}

/* Drain up to MaxBos quarantined BOs into OutBos[] once GpuHaltConfirmed != 0.
 * Refuses with BC250_PHX_HOST_ERR_NOT_HALTED while GPU halt is unconfirmed. */
BC250_PHX_HOST_INLINE int
Bc250PhxHostBoLedgerDrainQuarantined(BC250_PHX_HOST_BO_LEDGER *Ledger,
                                     NagiPhxDmaBo *OutBos,
                                     uint32_t MaxBos,
                                     uint32_t *OutDrainedCount,
                                     uint32_t *OutRemaining)
{
    uint32_t i;
    uint32_t drained = 0u;
    size_t outBytes;

    if (Ledger == 0 || OutDrainedCount == 0 || OutRemaining == 0) {
        return BC250_PHX_HOST_ERR_NULL;
    }
    if (MaxBos > 0u && OutBos == 0) {
        return BC250_PHX_HOST_ERR_NULL;
    }
    if ((size_t)MaxBos > ((~(size_t)0u) / sizeof(*OutBos))) {
        return BC250_PHX_HOST_ERR_INVALID;
    }
    outBytes = (size_t)MaxBos * sizeof(*OutBos);
    if (Bc250PhxHostRangesOverlap(Ledger, sizeof(*Ledger), OutDrainedCount, sizeof(*OutDrainedCount)) ||
        Bc250PhxHostRangesOverlap(Ledger, sizeof(*Ledger), OutRemaining, sizeof(*OutRemaining)) ||
        Bc250PhxHostRangesOverlap(OutDrainedCount, sizeof(*OutDrainedCount), OutRemaining, sizeof(*OutRemaining)) ||
        (MaxBos > 0u &&
         (Bc250PhxHostRangesOverlap(Ledger, sizeof(*Ledger), OutBos, outBytes) ||
          Bc250PhxHostRangesOverlap(OutBos, outBytes, OutDrainedCount, sizeof(*OutDrainedCount)) ||
          Bc250PhxHostRangesOverlap(OutBos, outBytes, OutRemaining, sizeof(*OutRemaining)))))
    {
        return BC250_PHX_HOST_ERR_INVALID;
    }

    *OutDrainedCount = 0u;
    *OutRemaining = Ledger->QuarantinedCount;
    if (Ledger->GpuHaltConfirmed == 0u) {
        return BC250_PHX_HOST_ERR_NOT_HALTED;
    }

    for (i = 0u; i < BC250_PHX_HOST_MAX_BOS && drained < MaxBos; i++) {
        BC250_PHX_HOST_BO_ENTRY *e = &Ledger->Entries[i];
        if (e->State == BC250_PHX_BO_SLOT_QUARANTINED) {
            uint8_t *ep = (uint8_t *)e;
            size_t k;
            OutBos[drained++] = e->Bo;
            for (k = 0u; k < sizeof(*e); k++) {
                ep[k] = 0u;
            }
            if (Ledger->QuarantinedCount > 0u) {
                Ledger->QuarantinedCount--;
            }
            Ledger->TotalFreed++;
        }
    }
    *OutDrainedCount = drained;
    *OutRemaining = Ledger->QuarantinedCount;
    return BC250_PHX_HOST_OK;
}

/* Batch teardown for NagiPhxHostOps.release_all_bos():
 * - If quarantine is active (QuarantineMode != 0 or QuarantinedCount > 0) and
 *   GpuHaltConfirmed == 0: transitions all LIVE BOs to QUARANTINED (zero BOs
 *   freed, OutRemainingLive == 0).
 * - Otherwise: drains up to MaxBos LIVE BOs into OutBosToFree[] for immediate
 *   host deallocation and reports OutRemainingLive for looping. */
BC250_PHX_HOST_INLINE int
Bc250PhxHostBoLedgerReleaseAll(BC250_PHX_HOST_BO_LEDGER *Ledger,
                               NagiPhxDmaBo *OutBosToFree,
                               uint32_t MaxBos,
                               uint32_t *OutFreedCount,
                               uint32_t *OutQuarantinedNow,
                               uint32_t *OutRemainingLive)
{
    uint32_t i;
    uint32_t freed = 0u;
    uint32_t quarNow = 0u;
    size_t outBytes;

    if (Ledger == 0 || OutFreedCount == 0 || OutQuarantinedNow == 0 || OutRemainingLive == 0) {
        return BC250_PHX_HOST_ERR_NULL;
    }
    if (MaxBos > 0u && OutBosToFree == 0) {
        return BC250_PHX_HOST_ERR_NULL;
    }
    if ((size_t)MaxBos > ((~(size_t)0u) / sizeof(*OutBosToFree))) {
        return BC250_PHX_HOST_ERR_INVALID;
    }
    outBytes = (size_t)MaxBos * sizeof(*OutBosToFree);
    if (Bc250PhxHostRangesOverlap(Ledger, sizeof(*Ledger), OutFreedCount, sizeof(*OutFreedCount)) ||
        Bc250PhxHostRangesOverlap(Ledger, sizeof(*Ledger), OutQuarantinedNow, sizeof(*OutQuarantinedNow)) ||
        Bc250PhxHostRangesOverlap(Ledger, sizeof(*Ledger), OutRemainingLive, sizeof(*OutRemainingLive)) ||
        Bc250PhxHostRangesOverlap(OutFreedCount, sizeof(*OutFreedCount), OutQuarantinedNow, sizeof(*OutQuarantinedNow)) ||
        Bc250PhxHostRangesOverlap(OutFreedCount, sizeof(*OutFreedCount), OutRemainingLive, sizeof(*OutRemainingLive)) ||
        Bc250PhxHostRangesOverlap(OutQuarantinedNow, sizeof(*OutQuarantinedNow), OutRemainingLive, sizeof(*OutRemainingLive)) ||
        (MaxBos > 0u &&
         (Bc250PhxHostRangesOverlap(Ledger, sizeof(*Ledger), OutBosToFree, outBytes) ||
          Bc250PhxHostRangesOverlap(OutBosToFree, outBytes, OutFreedCount, sizeof(*OutFreedCount)) ||
          Bc250PhxHostRangesOverlap(OutBosToFree, outBytes, OutQuarantinedNow, sizeof(*OutQuarantinedNow)) ||
          Bc250PhxHostRangesOverlap(OutBosToFree, outBytes, OutRemainingLive, sizeof(*OutRemainingLive)))))
    {
        return BC250_PHX_HOST_ERR_INVALID;
    }

    if ((Ledger->QuarantineMode != 0u || Ledger->QuarantinedCount > 0u) &&
        Ledger->GpuHaltConfirmed == 0u)
    {
        for (i = 0u; i < BC250_PHX_HOST_MAX_BOS; i++) {
            if (Ledger->Entries[i].State == BC250_PHX_BO_SLOT_LIVE) {
                Ledger->Entries[i].State = BC250_PHX_BO_SLOT_QUARANTINED;
                if (Ledger->LiveCount > 0u) {
                    Ledger->LiveCount--;
                }
                Ledger->QuarantinedCount++;
                quarNow++;
            }
        }
        *OutFreedCount = 0u;
        *OutQuarantinedNow = quarNow;
        *OutRemainingLive = Ledger->LiveCount;
        return BC250_PHX_HOST_OK;
    }

    for (i = 0u; i < BC250_PHX_HOST_MAX_BOS && freed < MaxBos; i++) {
        BC250_PHX_HOST_BO_ENTRY *e = &Ledger->Entries[i];
        if (e->State == BC250_PHX_BO_SLOT_LIVE) {
            uint8_t *ep = (uint8_t *)e;
            size_t k;
            OutBosToFree[freed++] = e->Bo;
            for (k = 0u; k < sizeof(*e); k++) {
                ep[k] = 0u;
            }
            if (Ledger->LiveCount > 0u) {
                Ledger->LiveCount--;
            }
            Ledger->TotalFreed++;
        }
    }
    *OutFreedCount = freed;
    *OutQuarantinedNow = 0u;
    *OutRemainingLive = Ledger->LiveCount;
    return BC250_PHX_HOST_OK;
}

#if defined(__cplusplus)
}
#endif

#endif /* BC250_PHOENIX_HOST_OPS_BRIDGE_H */
