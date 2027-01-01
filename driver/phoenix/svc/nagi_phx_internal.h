/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Library-internal definitions for the isolated Phoenix MIT library (ADR 0022).
 *
 * NEVER included outside driver/phoenix/svc/ and driver/phoenix/nagi_phx_order.c.
 * External callers (M1 KMD, host tests, tools/quality/m2_*) include ONLY
 * driver/phoenix/include/nagi_phoenix_api.h.
 */
#ifndef NAGI_PHX_INTERNAL_H
#define NAGI_PHX_INTERNAL_H

#include "nagi_phoenix_api.h"
#include "amdgpu.h"
#include "gfxhub_v3_0.h"
#include "mmhub_v3_0_1.h"
#include "hdp_v5_2.h"
#include "nbio_v7_7.h"
#include "gmc_v11_0.h"
#include "ih_v6_0.h"
#include "psp_v13_0_4.h"
#include "imu_v11_0.h"
#include "sdma_v6_0.h"
#include "gfx_v11_0.h"
#include "mes_v11_0.h"
#include "soc21.h"
#include "athub_v3_0.h"
#include "lsdma_v6_0.h"
#include "smuio_v13_0_6.h"
#include "vcn_v4_0.h"
#include "vcn_v2_0.h"
#include "amdgpu_smu.h"
#include "dmub_srv.h"

#define NAGI_PHX_ADAPTER_MAGIC 0x4E504858u /* "NPHX" */
#define NAGI_PHX_MAX_TRACKED_BOS 64u
#define NAGI_PHX_MAX_WORKITEMS   32u
#define NAGI_PHX_MAX_IB_SLOTS    16u
#define NAGI_PHX_MAX_FENCE_SLOTS 32u
#define NAGI_PHX_MAX_IH_RINGS     3u
#define NAGI_PHX_MAX_VM_FAULTS   32u
#define NAGI_PHX_RLC_AUTOLOAD_BYTES 4096u

/* Internal CG/PG acquire journal bitmask (stored in NagiPhxAdapter.cg_pg_substage_mask). */
#define NAGI_PHX_SUBSTAGE_CG_SOC21 (1u << 0)
#define NAGI_PHX_SUBSTAGE_CG_GMC   (1u << 1)
#define NAGI_PHX_SUBSTAGE_CG_IH    (1u << 2)
#define NAGI_PHX_SUBSTAGE_CG_GFX   (1u << 3)
#define NAGI_PHX_SUBSTAGE_PG_GFX   (1u << 4)

typedef struct NagiPhxRingIrqState {
    uint32_t irq_epoch;
    uint32_t irq_count;
    uint32_t last_irq_seq;
    uint32_t last_matched_epoch;
    uint64_t last_irq_ts;
    bool     has_last_irq_ts;
    bool     eop_irq_enabled;
    uint8_t  pad[6];
} NagiPhxRingIrqState;

typedef struct NagiPhxVmFaultRecord {
    uint64_t addr;
    uint32_t pasid;
    uint32_t vmhub;
    uint32_t vmid;
    uint32_t ring_id;
    bool     retry_fault;
    bool     write_fault;
    uint8_t  pad[2];
} NagiPhxVmFaultRecord;

typedef struct NagiPhxTrackedBo {
    bool             in_use;
    bool             quarantined;
    bool             free_deferred;
    uint32_t         domain;
    struct amdgpu_bo bo;
    NagiPhxDmaBo     dma;
} NagiPhxTrackedBo;

typedef struct NagiPhxIhRingMeta {
    struct amdgpu_ih_ring *ring;
    bool                   valid;
    bool                   wptr_wb_valid;
    bool                   rptr_wb_valid;
    uint32_t               wptr_offs;
    uint32_t               rptr_offs;
} NagiPhxIhRingMeta;

typedef struct NagiPhxIbSlot {
    struct drm_suballoc    sa_tag; /* MUST be first for container_of(ib->sa_bo, NagiPhxIbSlot, sa_tag) */
    struct NagiPhxAdapter *owner;
    struct amdgpu_ring    *ring;
    bool                   allocated;
    bool                   quarantined;
    bool                   signaled;
    uint32_t               caller_refs;
    uint32_t               engine_refs;
    uint32_t               fence_seq;
    uint32_t               owner_gen;
    NagiPhxDmaBo           dma;
} NagiPhxIbSlot;

#define NAGI_PHX_MAX_IBS_PER_SUBMIT 16u

typedef struct NagiPhxFenceSlot {
    struct dma_fence       fence;  /* MUST be first for container_of(f, NagiPhxFenceSlot, fence) */
    NagiPhxAdapter        *owner;
    struct amdgpu_ring    *ring;
    bool                   allocated;
    bool                   quarantined;
    bool                   signaled;
    bool                   signaled_by_irq;
    bool                   timed_out;
    uint32_t               caller_refs;
    uint32_t               engine_refs;
    uint32_t               seq;
    uint32_t               owner_gen;
    uint32_t               ib_slot_count;
    int32_t                ib_slot_idx[NAGI_PHX_MAX_IBS_PER_SUBMIT];
} NagiPhxFenceSlot;

typedef struct NagiPhxSdmaCopyProof {
    uint32_t lock_word;
    bool     armed;
    bool     matched_new_irq;
    bool     ambiguous_provenance;
    bool     has_armed_min_ts;
    bool     has_last_iv_ts;
    uint8_t  pad[3];
    uint64_t armed_rptr;
    uint64_t armed_wptr;
    uint32_t armed_wb_val;
    uint32_t expected_wb_val;
    uint64_t armed_irq_gen;
    uint64_t armed_min_iv_ts;
    uint64_t current_irq_gen;
    uint64_t last_matched_irq_gen;
    uint64_t last_iv_ts;
    uint32_t last_msi_msg;
    uint32_t pad2;
} NagiPhxSdmaCopyProof;

typedef enum NagiPhxWorkState {
    NAGI_PHX_WORK_FREE    = 0,
    NAGI_PHX_WORK_QUEUED  = 1,
    NAGI_PHX_WORK_ACTIVE  = 2,
    NAGI_PHX_WORK_DONE    = 3 /* Completed work_trampoline; must cancel_work_sync before pointer reuse */
} NagiPhxWorkState;

typedef struct NagiPhxWorkItem {
    uint32_t               state;
    bool                   cancelling;
    bool                   submit_in_flight;
    bool                   ever_scheduled;
    uint32_t               retry_delay_ms;
    struct NagiPhxAdapter *owner;
    void                  *key;
    struct work_struct    *work;
} NagiPhxWorkItem;

struct NagiPhxAdapter {
    /* MUST stay first so container_of(adev, struct NagiPhxAdapter, adev) is exact. */
    struct amdgpu_device adev;

    uint32_t               magic;
    NagiPhxInventory       inv;
    NagiPhxHostOps         ops;
    NagiPhxAcquireJournal  journal;
    NagiPhxGfxPowerState   gfx_power_state;
    bool                   started;
    bool                   trapped;
    bool                   in_unwind;
    bool                   dmu_present;
    bool                   vcn_row_present;
    NagiPhxHarvestState    vcn_state;
    uint32_t               trap_lock;
    uint32_t               on_trap_active;
    uint64_t               unwind_owner_tid;
    int32_t                first_error;
    int32_t                last_error;
    uint32_t               trap_count;
    char                   last_trap_symbol[NAGI_PHX_TRAP_NAME_MAX];
    uint32_t               nbio_substage_mask;
    uint32_t               cg_pg_substage_mask;
    uint32_t               smu_metrics_log_count;
    uint32_t               smu_dpm_clocks_logged;
    uint64_t               smu_raw_dump_last_ns;
    uint32_t               smu_raw_dump_seq;

    /* Per-adapter counters and pools (zero cross-adapter globals). */
    uint32_t               active_allocs;
    uint32_t               gfxoff_refcount;
    uint32_t               hdp_device_flushes;
    uint32_t               hdp_direct_flushes;
    uint32_t               gart_recover_calls;
    int32_t                gart_recover_error;
    uint32_t               vmid_used_mask; /* Bits 1..7 for Nagi, 8..15 reserved for MES */
    uint32_t               vm_inv_eng_used[AMDGPU_MAX_VMHUBS];
    uint32_t               pool_lock;
    uint32_t               gfxoff_busy;
    uint64_t               gfxoff_owner_tid;
    uint32_t               works_lock;
    bool                   works_draining;
    uint32_t               works_submitting;
    uint32_t               works_cancelling;
    uint64_t               wb_used_mask;
    uint64_t               wb_quarantined_mask;
    uint64_t               wb_free_deferred_mask;
    NagiPhxDmaBo           wb_dma;
    bool                   wb_dma_valid;
    bool                   wb_dma_init_in_progress;

    /* M4 Refcounted Direct-IB, Fence, IH Ring, Quarantine & Copy-IRQ Proof state. */
    NagiPhxIhRingMeta      ih_meta[NAGI_PHX_MAX_IH_RINGS];
    NagiPhxIbSlot          ib_slots[NAGI_PHX_MAX_IB_SLOTS];
    NagiPhxFenceSlot       fence_slots[NAGI_PHX_MAX_FENCE_SLOTS];
    uint32_t               active_fence_slots;
    NagiPhxSdmaCopyProof   sdma_copy_proof;
    uint32_t               resource_owner_gen;
    uint32_t               live_resources;
    uint32_t               quarantined_resources;
    uint32_t               completed_releases;
    bool                   gpu_halt_confirmed;
    bool                   same_boot_rebind_forbidden;

    /* Per-adapter IP base tables pointed to by adev.reg_offset[hwip][0]. */
    uint32_t               reg_bases[MAX_HWIP][NAGI_PHX_MAX_BASES];

    /* Per-adapter SMU 13.0.4 context (bound to adev->powerplay.pp_handle) and 4 KiB
     * VRAM driver-table DMA bounce buffer for read-only TransferTableSmu2Dram telemetry. */
    struct smu_context     smu;
    struct amdgpu_bo      *smu_table_bo;
    uint64_t               smu_table_mc_addr;
    void                  *smu_table_cpu_va;
    bool                   smu_table_addr_programmed;
    uint8_t                smu_table_pad[7];

    /* Per-adapter PCI stand-ins. */
    struct pci_bus         pci_bus;
    struct pci_dev         pci_dev;

    /* Per-adapter BO & GART state. */
    struct amdgpu_bo       gart_bo;
    NagiPhxTrackedBo       bos[NAGI_PHX_MAX_TRACKED_BOS];

    /* Per-adapter RLC autoload table (ADR 0022 patch for gfx_v11_0.c). */
    uint8_t                rlc_autoload_buf[NAGI_PHX_RLC_AUTOLOAD_BYTES];

    /* Per-adapter workitem tracking. */
    NagiPhxWorkItem        works[NAGI_PHX_MAX_WORKITEMS];

    /* M5 off-stack PSP command buffer, MQD prop scratch, PSP load trace, ring drained WPTR, & fault counters. */
    struct psp_gfx_cmd_resp psp_cmd_buf;
    struct amdgpu_mqd_prop  mqd_prop_scratch;
    struct amdgpu_job       submit_job[4];
    struct mutex            mqd_prop_mutex;
    struct mutex            kiq_producer_mutex;
    struct mutex            psp_cmd_mutex;
    struct mutex            queue_submit_mutex[4];
    uint32_t                psp_load_log[NAGI_PHX_MAX_PSP_CMDS];
    uint32_t                psp_load_count;
    bool                    psp_autoload_issued;
    bool                    psp_ring_active;
    bool                    m5_sw_initialized;
    bool                    smu_gfxoff_disallowed;
    bool                    gfx_eop_irq_enabled;
    bool                    compute_eop_irq_enabled;
    bool                    vm_fault_irq_enabled;
    bool                    sdma_trap_irq_enabled;
    bool                    vcn_powered_up;
    bool                    vcn_hw_started;
    bool                    vcn_rebase_pending;
    bool                    vcn_reset_idle;   /* No new VCN fence since a successful queue reset. */
    bool                    mode2_reset_halted_gc;
    bool                    mes_cap_legacy_map;
    bool                    mes_cap_hw_rsrc_1;
    bool                    mes_cap_remove_after_reset;
    bool                    mes_cap_suspend_resume;
    uint32_t                chip_family;
    uint32_t                external_rev_id;
    int32_t                 vcn_enc_ib_rc;
    int32_t                 vcn_dec_ib_rc;
    uint32_t                mes_doorbell_reserved_bytes;
    uint32_t                quarantined_bos;
    uint64_t                ring_committed_wptr[AMDGPU_MAX_RINGS];
    uint64_t                ring_drained_wptr[AMDGPU_MAX_RINGS];
    uint64_t                ring_fenced_wptr[AMDGPU_MAX_RINGS];
    uint32_t                ring_fence_wptr_seq[AMDGPU_MAX_RINGS][64];
    uint64_t                ring_fence_wptr_val[AMDGPU_MAX_RINGS][64];
    NagiPhxRingIrqState     ring_irq[AMDGPU_MAX_RINGS];
    NagiPhxVmFaultRecord    vm_faults[NAGI_PHX_MAX_VM_FAULTS];
    uint32_t                vm_fault_head;
    uint32_t                vm_fault_tail;
    uint32_t                vm_fault_total;
    uint32_t                vm_fault_storm_suppressed;
    uint32_t                vm_fault_deferred_runs;
    uint32_t                vm_fault_last_status;
    uint32_t                df_ecc_fault_count;
    struct work_struct      vm_fault_work;
    uint32_t                priv_fault_count;
    uint32_t                retry_fault_count;
    uint32_t                userq_eop_count;
    uint32_t                mes_timeout_quarantines;
    uint32_t                in_irq_dispatch_ring; /* 1-based ring idx during active EOP IRQ dispatch, 0 otherwise */
    uint64_t                last_ih_ts;
    uint64_t                ih_test_ts_next;
    bool                    has_last_ih_ts;
    uint8_t                 ih_ts_pad[7];

    /* Wrapped MMHUB ops enforcing pre-hub GART recovery refusal without modifying gmc_v11_0.c. */
    struct amdgpu_mmhub_funcs        mmhub_funcs_wrapped;
    const struct amdgpu_mmhub_funcs *mmhub_funcs_orig;

    /* Per-adapter DCN 3.1.4 DMUB service state (off-stack, zero globals). */
    struct dmub_srv                  dmub_srv;
    struct dmub_srv_region_info      dmub_region_info;
    struct dmub_srv_fb_info          dmub_fb_info;
    const struct firmware           *dmub_fw;
    struct amdgpu_bo                *dmub_bo;
    uint64_t                         dmub_bo_mc_addr;
    void                            *dmub_bo_cpu_va;
    uint32_t                         dmub_bo_size;
    uint32_t                         dmub_vbios_bytes;
    uint32_t                         dmub_fw_version;
    bool                             dmub_srv_sw_init;
    bool                             dmub_hw_started;
    bool                             dmub_bo_quarantined;
    uint8_t                          dmub_pad[1];

    /* Per-adapter scratch for emit_fence sequence-flicker verification (zero globals, zero stack). */
    struct amdgpu_ring_funcs         c346_ring_funcs;
    void (*c346_orig_emit_fence)(struct amdgpu_ring *ring, u64 addr, u64 seq, unsigned flags);
    uint32_t                         c346_queue_type;
    uint32_t                         c346_seen_seq;
    bool                             c346_called;
    bool                             c346_inject_trap;
    uint8_t                          c346_pad[6];
};

/* Recover adapter from struct amdgpu_device * (always valid when adev belongs to an adapter). */
static inline NagiPhxAdapter *nagi_phx_from_adev(struct amdgpu_device *adev)
{
    if (!adev) {
        return NULL;
    }
    NagiPhxAdapter *a = container_of(adev, struct NagiPhxAdapter, adev);
    return (a->magic == NAGI_PHX_ADAPTER_MAGIC) ? a : NULL;
}

static inline const NagiPhxAdapter *nagi_phx_from_adev_const(const struct amdgpu_device *adev)
{
    if (!adev) {
        return NULL;
    }
    const NagiPhxAdapter *a = container_of(adev, struct NagiPhxAdapter, adev);
    return (a->magic == NAGI_PHX_ADAPTER_MAGIC) ? a : NULL;
}

/* Atomic power-state accessors (read from PASSIVE/DISPATCH/DIRQL, written under PASSIVE/DIRQL contracts). */
static inline NagiPhxGfxPowerState nagi_phx_get_power_state(const NagiPhxAdapter *a)
{
    return (NagiPhxGfxPowerState)__atomic_load_n(&a->gfx_power_state, __ATOMIC_ACQUIRE);
}

static inline void nagi_phx_set_power_state(NagiPhxAdapter *a, NagiPhxGfxPowerState state)
{
    __atomic_store_n(&a->gfx_power_state, state, __ATOMIC_RELEASE);
}

/* ADR 0022: true when hardware access is lost (D3 or Hibernate); zero MMIO/doorbells permitted. */
static inline bool nagi_phx_hw_access_lost(const NagiPhxAdapter *a)
{
    if (!a) {
        return true;
    }
    NagiPhxGfxPowerState st = nagi_phx_get_power_state(a);
    return st == NAGI_PHX_GFX_POWER_D3 ||
           st == NAGI_PHX_GFX_POWER_HIBERNATE;
}

/* Reviewed unwind scope brackets (PASSIVE_LEVEL thread-scoped, zero scope_syms dependency). */
static inline void nagi_phx_gfxoff_lock(NagiPhxAdapter *a)
{
    uint64_t tid = a->ops.current_thread_id ? a->ops.current_thread_id() : 0ULL;
    uint32_t expected = 0u;
    while (!__atomic_compare_exchange_n(&a->gfxoff_busy, &expected, 1u,
                                        false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        expected = 0u;
        if (a->ops.sleep_ms) {
            a->ops.sleep_ms(a->ops.ctx, 1u);
        } else {
            __asm__ __volatile__("pause" : : : "memory");
        }
    }
    __atomic_store_n(&a->gfxoff_owner_tid, tid, __ATOMIC_RELEASE);
}

static inline void nagi_phx_gfxoff_unlock(NagiPhxAdapter *a)
{
    __atomic_store_n(&a->gfxoff_owner_tid, 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&a->gfxoff_busy, 0u, __ATOMIC_RELEASE);
}

static inline void nagi_phx_unwind_enter(NagiPhxAdapter *a)
{
    uint64_t tid;
    if (!a) {
        return;
    }
    tid = a->ops.current_thread_id ? a->ops.current_thread_id() : 0ULL;
    __atomic_store_n(&a->unwind_owner_tid, tid, __ATOMIC_RELEASE);
    __atomic_store_n(&a->in_unwind, true, __ATOMIC_RELEASE);
}

static inline void nagi_phx_unwind_leave(NagiPhxAdapter *a)
{
    if (!a) {
        return;
    }
    __atomic_store_n(&a->in_unwind, false, __ATOMIC_RELEASE);
    __atomic_store_n(&a->unwind_owner_tid, 0ULL, __ATOMIC_RELEASE);
}

/* Forward-write barrier: once trapped, refuse every further forward write / indirect /
 * doorbell / PCI op with zero host callbacks. The reviewed-unwind bypass applies STRICTLY on
 * the exact PASSIVE_LEVEL thread currently inside nagi_phx_unwind_enter/leave (NEVER DIRQL/DISPATCH
 * or another thread!). Zero scope_syms reference so DIRQL callgraph gate stays 100% clean. */
static inline bool nagi_phx_forward_op_blocked(const NagiPhxAdapter *a)
{
    uint64_t owner;
    uint64_t cur;
    if (!a) {
        return true;
    }
    if (!__atomic_load_n(&a->trapped, __ATOMIC_ACQUIRE)) {
        return false;
    }
    if (!__atomic_load_n(&a->in_unwind, __ATOMIC_ACQUIRE)) {
        return true;
    }
    if (!a->ops.current_irql || a->ops.current_irql(a->ops.ctx) != NAGI_PHX_IRQL_PASSIVE) {
        return true;
    }
    owner = __atomic_load_n(&a->unwind_owner_tid, __ATOMIC_ACQUIRE);
    cur = a->ops.current_thread_id ? a->ops.current_thread_id() : 0ULL;
    if (owner == 0ULL || cur != owner) {
        return true;
    }
    return false;
}

/* Atomic first_error (preferred) or last_error reader (never returns 0 on fault). */
static inline int nagi_phx_first_or_last_error(const NagiPhxAdapter *a)
{
    int32_t fe, le;
    if (!a) {
        return NAGI_PHX_ERR_INVALID;
    }
    fe = __atomic_load_n(&a->first_error, __ATOMIC_ACQUIRE);
    if (fe < 0) {
        return (int)fe;
    }
    le = __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
    return (le < 0) ? (int)le : NAGI_PHX_ERR_IO;
}

/* Clear trap/error latch cleanly at the start of a new top-level lifecycle operation. */
static inline void nagi_phx_clear_trap_state(NagiPhxAdapter *a)
{
    uint64_t tok;
    if (!a) {
        return;
    }
    if (a->ops.lock_acquire && a->ops.lock_release) {
        tok = a->ops.lock_acquire(a->ops.ctx, &a->trap_lock, true);
        __atomic_store_n(&a->trapped, false, __ATOMIC_RELEASE);
        __atomic_store_n(&a->first_error, NAGI_PHX_OK, __ATOMIC_RELEASE);
        __atomic_store_n(&a->last_error, NAGI_PHX_OK, __ATOMIC_RELEASE);
        a->ops.lock_release(a->ops.ctx, &a->trap_lock, tok, true);
    } else {
        __atomic_store_n(&a->trapped, false, __ATOMIC_RELEASE);
        __atomic_store_n(&a->first_error, NAGI_PHX_OK, __ATOMIC_RELEASE);
        __atomic_store_n(&a->last_error, NAGI_PHX_OK, __ATOMIC_RELEASE);
    }
}

/* Per-thread lock-free adapter binding ONLY for PASSIVE_LEVEL threads calling Linux signatures
 * that omit struct amdgpu_device *. ZERO DIRQL- or DISPATCH-cataloged functions, ZERO public
 * DIRQL/DISPATCH APIs, and ZERO Windows DPCs ever touch this scope table. */
int             nagi_phx_scope_enter(NagiPhxAdapter *adapter);
void            nagi_phx_scope_leave(NagiPhxAdapter *adapter);
uint32_t        nagi_phx_scope_release_if_held(NagiPhxAdapter *adapter);
void            nagi_phx_scope_reenter_count(NagiPhxAdapter *adapter, uint32_t count);
NagiPhxAdapter *nagi_phx_scope_current(void);
void            nagi_phx_scope_spinlock_enter(NagiPhxAdapter *adapter, uint32_t prev_irql);
void            nagi_phx_scope_spinlock_leave(NagiPhxAdapter *adapter);
uint32_t        nagi_phx_scope_spinlock_depth(const NagiPhxAdapter *adapter);
bool            nagi_phx_scope_account_dispatch_stall(uint32_t usecs);

/* Direct per-adapter pool allocation, mutex & workitem lifecycle (zero global scope dependency). */
void           *nagi_phx_alloc_for(NagiPhxAdapter *adapter, size_t size, const char *sym);
void            nagi_phx_mutex_lock_for(NagiPhxAdapter *adapter, struct mutex *lock);
void            nagi_phx_mutex_unlock_for(NagiPhxAdapter *adapter, struct mutex *lock);
void            nagi_phx_drain_all_works(NagiPhxAdapter *adapter);
void            nagi_phx_reopen_works(NagiPhxAdapter *adapter);

/* Trap & IRQL helpers (never silently succeed). */
uint32_t nagi_phx_current_irql(NagiPhxAdapter *adapter);
int      nagi_phx_record_trap(NagiPhxAdapter *adapter, const char *symbol_name, int error_code);
int      nagi_phx_require_irql(NagiPhxAdapter *adapter, const char *symbol_name, uint32_t max_irql);
void     nagi_phx_log(NagiPhxAdapter *adapter, uint32_t level, const char *msg);
void     nagi_phx_copy_str(char *dst, size_t dst_cap, const char *src);

/* Inventory lookup helper. */
const NagiPhxIpRow *nagi_phx_find_ip_row(const NagiPhxInventory *inv,
                                         uint16_t hw_id,
                                         uint8_t instance);

/* Internal GART/range check helper. */
bool nagi_phx_range_conflicts_reserved(const NagiPhxInventory *inv, uint64_t start, uint64_t size);

/* Internal M4/M5 resource, PSP, and MES helpers. */
void nagi_phx_release_ib_fence_pools(NagiPhxAdapter *a, bool respect_quarantine);
void nagi_phx_reclaim_signaled_ib_slots(NagiPhxAdapter *a);
void nagi_phx_quarantine_tracked_bo(NagiPhxAdapter *a, struct amdgpu_bo *bo);
void nagi_phx_quarantine_mes_dma(NagiPhxAdapter *a);
void nagi_phx_quarantine_gfx_dma(NagiPhxAdapter *a);
void nagi_phx_quarantine_vcn_dma(NagiPhxAdapter *a);
int  nagi_phx_vcn_power_up_smu(NagiPhxAdapter *a, int inst);
int  nagi_phx_vcn_power_down_smu(NagiPhxAdapter *a, int inst);
int  nagi_phx_vcn_pin_locked(NagiPhxAdapter *a, struct amdgpu_ring *ring, bool *restarted);
void nagi_phx_vcn_rebase(NagiPhxAdapter *a, struct amdgpu_ring *ring);
void nagi_phx_release_quarantined_tracked_bos(NagiPhxAdapter *a);
void nagi_phx_sync_journal_quarantine(NagiPhxAdapter *a);
void nagi_phx_vm_fault_work_handler(struct work_struct *w);
int  nagi_phx_ring_test_ib_paired(NagiPhxAdapter *a, struct amdgpu_ring *ring, long timeout_ms);
int  nagi_phx_gfx_validate_topology(const struct amdgpu_device *adev);
void nagi_phx_clear_rlc_fw_ptrs(struct amdgpu_device *adev);
int  nagi_phx_psp_hw_init(NagiPhxAdapter *a);
int  nagi_phx_psp_hw_fini(NagiPhxAdapter *a, bool hw_access_lost);
int  nagi_phx_mes_map_legacy_queue(struct amdgpu_device *adev, struct amdgpu_ring *ring, uint32_t xcc_id);
int  nagi_phx_mes_suspend(struct amdgpu_device *adev, u32 xcc_id);
int  nagi_phx_mes_detect_and_reset_hung_queues(struct amdgpu_device *adev,
                                               int queue_type,
                                               bool detect_only,
                                               unsigned int *hung_db_num,
                                               u32 *hung_db_array,
                                               uint32_t xcc_id);
int  nagi_phx_mes_reg_write_reg_wait(struct amdgpu_device *adev,
                                     uint32_t reg0, uint32_t reg1,
                                     uint32_t ref, uint32_t mask,
                                     uint32_t xcc_id);
void nagi_phx_gfx_rlc_fini(struct amdgpu_device *adev);
int  nagi_phx_dmub_hw_fini(NagiPhxAdapter *a, bool hw_access_lost);
void nagi_phx_dmub_destroy(NagiPhxAdapter *a);

/* Internal string/format helpers (freestanding, zero CRT dependency). */
size_t nagi_phx_strlen(const char *s);
int    nagi_phx_strcmp(const char *a, const char *b);
int    nagi_phx_strncmp(const char *a, const char *b, size_t n);

#endif /* NAGI_PHX_INTERNAL_H */
