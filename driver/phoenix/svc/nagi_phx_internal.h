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
#include "amdgpu_smu.h"

#define NAGI_PHX_ADAPTER_MAGIC 0x4E504858u /* "NPHX" */
#define NAGI_PHX_MAX_TRACKED_BOS 64u
#define NAGI_PHX_MAX_WORKITEMS   32u
#define NAGI_PHX_RLC_AUTOLOAD_BYTES 4096u

typedef struct NagiPhxTrackedBo {
    bool             in_use;
    uint32_t         domain;
    struct amdgpu_bo bo;
    NagiPhxDmaBo     dma;
} NagiPhxTrackedBo;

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
    int32_t                last_error;
    uint32_t               trap_count;
    char                   last_trap_symbol[NAGI_PHX_TRAP_NAME_MAX];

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
    uint32_t               works_lock;
    bool                   works_draining;
    uint32_t               works_submitting;
    uint32_t               works_cancelling;
    uint64_t               wb_used_mask;
    NagiPhxDmaBo           wb_dma;
    bool                   wb_dma_valid;
    bool                   wb_dma_init_in_progress;

    /* Per-adapter IP base tables pointed to by adev.reg_offset[hwip][0]. */
    uint32_t               reg_bases[MAX_HWIP][NAGI_PHX_MAX_BASES];

    /* Per-adapter SMU 13.0.4 context (bound to adev->powerplay.pp_handle). */
    struct smu_context     smu;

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

    /* Wrapped MMHUB ops enforcing pre-hub GART recovery refusal without modifying gmc_v11_0.c. */
    struct amdgpu_mmhub_funcs        mmhub_funcs_wrapped;
    const struct amdgpu_mmhub_funcs *mmhub_funcs_orig;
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

/* Direct per-adapter pool allocation & workitem lifecycle (zero global scope dependency). */
void           *nagi_phx_alloc_for(NagiPhxAdapter *adapter, size_t size, const char *sym);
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

/* Internal string/format helpers (freestanding, zero CRT dependency). */
size_t nagi_phx_strlen(const char *s);
int    nagi_phx_strcmp(const char *a, const char *b);
int    nagi_phx_strncmp(const char *a, const char *b, size_t n);

#endif /* NAGI_PHX_INTERNAL_H */
