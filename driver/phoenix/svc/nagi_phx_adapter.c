/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Per-adapter lifecycle, inventory validation, scope binding, 18-block table anchor,
 * and trap discipline for the isolated Phoenix MIT library (ADR 0022).
 */
#define SWSMU_CODE_LAYER_L2
#include "nagi_phx_internal.h"
#include "smu_v13_0.h"
#include "smu_v13_0_4_ppt.h"
#include "smu_cmn.h"

/* Lock-free per-thread scope table used ONLY by PASSIVE_LEVEL threads calling Linux signatures
 * that omit struct amdgpu_device * (kmalloc, msleep, mutex_lock, schedule_work, spin_lock).
 * ZERO DIRQL-cataloged functions, ZERO public DIRQL/DISPATCH APIs, and ZERO Windows DPCs ever
 * enter this table: nagi_phx_scope_enter() refuses >= DISPATCH_LEVEL, and nagi_phx_scope_current()
 * refuses preempted-thread aliasing when host IRQL >= DISPATCH_LEVEL and spinlock_depth == 0.
 * Each PASSIVE thread claims its own slot keyed by OS thread ID (ops.current_thread_id), so
 * concurrent adapters on separate threads run in parallel with zero serialization and zero bleed. */
#define NAGI_PHX_MAX_THREAD_SCOPES 64u
#define NAGI_PHX_MAX_SCOPE_NEST     4u

typedef struct NagiPhxThreadScope {
    uint64_t        tid;
    uint32_t        depth;
    uint32_t        spinlock_depth;
    uint32_t        dispatch_stall_us;
    uint32_t        pad;
    NagiPhxAdapter *stack[NAGI_PHX_MAX_SCOPE_NEST];
} NagiPhxThreadScope;

static NagiPhxThreadScope g_phx_thread_scopes[NAGI_PHX_MAX_THREAD_SCOPES];
static uint64_t (*g_phx_tid_fn)(void) = NULL;

/* Anchors all 18 compiled Phoenix AMD block files in the library so link.exe /WHOLEARCHIVE
 * and the M2 KMD link gate always inspect every single AMD block for stack, PE, and SIMD/FPU. */
const void *const nagi_phx_int_block_registry[18] = {
    (const void *)&gfxhub_v3_0_funcs,
    (const void *)&mmhub_v3_0_1_funcs,
    (const void *)&hdp_v5_2_funcs,
    (const void *)&nbio_v7_7_funcs,
    (const void *)&gmc_v11_0_ip_funcs,
    (const void *)&ih_v6_0_ip_block,
    (const void *)psp_v13_0_4_set_psp_funcs,
    (const void *)&gfx_v11_0_imu_funcs,
    (const void *)&sdma_v6_0_ip_funcs,
    (const void *)&gfx_v11_0_ip_block,
    (const void *)&mes_v11_0_ip_block,
    (const void *)&soc21_common_ip_block,
    (const void *)athub_v3_0_get_clockgating,
    (const void *)&lsdma_v6_0_funcs,
    (const void *)&smuio_v13_0_6_funcs,
    (const void *)smu_v13_0_4_set_ppt_funcs,
    (const void *)smu_v13_0_baco_enter,
    (const void *)smu_cmn_check_fw_version
};

static uint64_t current_tid_for(const NagiPhxAdapter *adapter)
{
    uint64_t (*fn)(void) = __atomic_load_n(&g_phx_tid_fn, __ATOMIC_ACQUIRE);
    (void)adapter;
    return fn ? fn() : 0ULL;
}

int nagi_phx_scope_enter(NagiPhxAdapter *adapter)
{
    uint64_t tid;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (adapter->ops.current_irql &&
        adapter->ops.current_irql(adapter->ops.ctx) > NAGI_PHX_IRQL_PASSIVE) {
        return nagi_phx_record_trap(adapter, "nagi_phx_scope_enter", NAGI_PHX_ERR_IRQL);
    }
    tid = current_tid_for(adapter);
    if (tid == 0ULL) {
        return nagi_phx_record_trap(adapter, "nagi_phx_scope_enter", NAGI_PHX_ERR_TRAP);
    }
    /* First check if this thread already owns a slot (supports re-entrant / nested calls). */
    for (uint32_t i = 0u; i < NAGI_PHX_MAX_THREAD_SCOPES; i++) {
        if (__atomic_load_n(&g_phx_thread_scopes[i].tid, __ATOMIC_ACQUIRE) == tid) {
            uint32_t d = g_phx_thread_scopes[i].depth;
            if (d >= NAGI_PHX_MAX_SCOPE_NEST) {
                return nagi_phx_record_trap(adapter, "nagi_phx_scope_enter", NAGI_PHX_ERR_OVERFLOW);
            }
            __atomic_store_n(&g_phx_thread_scopes[i].stack[d], adapter, __ATOMIC_RELEASE);
            __atomic_store_n(&g_phx_thread_scopes[i].depth, d + 1u, __ATOMIC_RELEASE);
            return NAGI_PHX_OK;
        }
    }
    /* Claim a free slot atomically (lock-free, zero spin-wait at any IRQL). */
    for (uint32_t i = 0u; i < NAGI_PHX_MAX_THREAD_SCOPES; i++) {
        uint64_t zero = 0ULL;
        if (__atomic_compare_exchange_n(&g_phx_thread_scopes[i].tid, &zero, tid,
                                        false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            __atomic_store_n(&g_phx_thread_scopes[i].stack[0], adapter, __ATOMIC_RELEASE);
            g_phx_thread_scopes[i].spinlock_depth = 0u;
            g_phx_thread_scopes[i].dispatch_stall_us = 0u;
            __atomic_store_n(&g_phx_thread_scopes[i].depth, 1u, __ATOMIC_RELEASE);
            return NAGI_PHX_OK;
        }
    }
    return nagi_phx_record_trap(adapter, "nagi_phx_scope_enter", NAGI_PHX_ERR_NOMEM);
}

void nagi_phx_scope_leave(NagiPhxAdapter *adapter)
{
    uint64_t tid;
    if (!adapter) {
        return;
    }
    tid = current_tid_for(adapter);
    if (tid == 0ULL) {
        return;
    }
    for (uint32_t i = 0u; i < NAGI_PHX_MAX_THREAD_SCOPES; i++) {
        if (__atomic_load_n(&g_phx_thread_scopes[i].tid, __ATOMIC_ACQUIRE) == tid) {
            uint32_t d = g_phx_thread_scopes[i].depth;
            if (d > 0u && g_phx_thread_scopes[i].stack[d - 1u] == adapter) {
                __atomic_store_n(&g_phx_thread_scopes[i].depth, d - 1u, __ATOMIC_RELEASE);
                __atomic_store_n(&g_phx_thread_scopes[i].stack[d - 1u], NULL, __ATOMIC_RELEASE);
                if (d == 1u) {
                    g_phx_thread_scopes[i].spinlock_depth = 0u;
                    g_phx_thread_scopes[i].dispatch_stall_us = 0u;
                    __atomic_store_n(&g_phx_thread_scopes[i].tid, 0ULL, __ATOMIC_RELEASE);
                }
            }
            return;
        }
    }
}

uint32_t nagi_phx_scope_release_if_held(NagiPhxAdapter *adapter)
{
    uint64_t tid;
    uint32_t popped = 0u;
    if (!adapter) {
        return 0u;
    }
    tid = current_tid_for(adapter);
    if (tid == 0ULL) {
        return 0u;
    }
    /* Strictly thread-scoped: only releases entries owned by the CALLING thread! */
    for (uint32_t i = 0u; i < NAGI_PHX_MAX_THREAD_SCOPES; i++) {
        if (__atomic_load_n(&g_phx_thread_scopes[i].tid, __ATOMIC_ACQUIRE) == tid) {
            uint32_t d = g_phx_thread_scopes[i].depth;
            while (d > 0u && g_phx_thread_scopes[i].stack[d - 1u] == adapter) {
                d--;
                __atomic_store_n(&g_phx_thread_scopes[i].depth, d, __ATOMIC_RELEASE);
                __atomic_store_n(&g_phx_thread_scopes[i].stack[d], NULL, __ATOMIC_RELEASE);
                popped++;
            }
            if (d == 0u) {
                __atomic_store_n(&g_phx_thread_scopes[i].tid, 0ULL, __ATOMIC_RELEASE);
            }
            return popped;
        }
    }
    return 0u;
}

void nagi_phx_scope_reenter_count(NagiPhxAdapter *adapter, uint32_t count)
{
    for (uint32_t i = 0u; i < count; i++) {
        if (nagi_phx_scope_enter(adapter) != NAGI_PHX_OK) {
            break;
        }
    }
}

NagiPhxAdapter *nagi_phx_scope_current(void)
{
    uint64_t (*fn)(void) = __atomic_load_n(&g_phx_tid_fn, __ATOMIC_ACQUIRE);
    uint64_t tid;
    if (!fn) {
        return NULL;
    }
    tid = fn();
    if (tid == 0ULL) {
        return NULL;
    }
    for (uint32_t i = 0u; i < NAGI_PHX_MAX_THREAD_SCOPES; i++) {
        if (__atomic_load_n(&g_phx_thread_scopes[i].tid, __ATOMIC_ACQUIRE) == tid) {
            uint32_t d = __atomic_load_n(&g_phx_thread_scopes[i].depth, __ATOMIC_ACQUIRE);
            if (d > 0u && d <= NAGI_PHX_MAX_SCOPE_NEST) {
                NagiPhxAdapter *a = __atomic_load_n(&g_phx_thread_scopes[i].stack[d - 1u], __ATOMIC_ACQUIRE);
                if (!a || a->magic != NAGI_PHX_ADAPTER_MAGIC) {
                    return NULL;
                }
                /* Refuse BOTH Windows DIRQL ISR preemption (even when spinlock_depth > 0) AND
                 * DISPATCH_LEVEL DPC aliasing (when spinlock_depth == 0): only a PASSIVE thread
                 * or a PASSIVE thread currently holding a Phoenix spin_lock() at DISPATCH_LEVEL
                 * may resolve its thread scope. */
                {
                    uint32_t cur_irql = a->ops.current_irql
                                            ? a->ops.current_irql(a->ops.ctx)
                                            : NAGI_PHX_IRQL_PASSIVE;
                    if (cur_irql >= NAGI_PHX_IRQL_DIRQL) {
                        return NULL;
                    }
                    if (g_phx_thread_scopes[i].spinlock_depth == 0u &&
                        cur_irql >= NAGI_PHX_IRQL_DISPATCH) {
                        return NULL;
                    }
                }
                return a;
            }
            return NULL;
        }
    }
    return NULL;
}

static NagiPhxThreadScope *scope_slot_current(void)
{
    uint64_t (*fn)(void) = __atomic_load_n(&g_phx_tid_fn, __ATOMIC_ACQUIRE);
    uint64_t tid;
    if (!fn) {
        return NULL;
    }
    tid = fn();
    if (tid == 0ULL) {
        return NULL;
    }
    for (uint32_t i = 0u; i < NAGI_PHX_MAX_THREAD_SCOPES; i++) {
        if (__atomic_load_n(&g_phx_thread_scopes[i].tid, __ATOMIC_ACQUIRE) == tid) {
            return &g_phx_thread_scopes[i];
        }
    }
    return NULL;
}

void nagi_phx_scope_spinlock_enter(NagiPhxAdapter *adapter, uint32_t prev_irql)
{
    NagiPhxThreadScope *slot = scope_slot_current();
    uint32_t d;
    if (!slot || !adapter) {
        return;
    }
    d = __atomic_load_n(&slot->depth, __ATOMIC_ACQUIRE);
    /* Prevent Windows DPC cross-adapter and same-adapter aliasing: only track spinlock depth
     * when this thread's active scope already belongs to THIS exact adapter AND either we came
     * from PASSIVE_LEVEL or we are nesting inside an active Phoenix spinlock for this adapter. */
    if (d == 0u || d > NAGI_PHX_MAX_SCOPE_NEST ||
        __atomic_load_n(&slot->stack[d - 1u], __ATOMIC_ACQUIRE) != adapter) {
        return;
    }
    if (prev_irql >= NAGI_PHX_IRQL_DIRQL) {
        return;
    }
    if (prev_irql >= NAGI_PHX_IRQL_DISPATCH && slot->spinlock_depth == 0u) {
        return;
    }
    if (slot->spinlock_depth == 0u) {
        slot->dispatch_stall_us = 0u;
    }
    slot->spinlock_depth++;
}

uint32_t nagi_phx_scope_spinlock_depth(const NagiPhxAdapter *adapter)
{
    NagiPhxThreadScope *slot = scope_slot_current();
    uint32_t d;
    if (!slot || !adapter) {
        return 0u;
    }
    d = __atomic_load_n(&slot->depth, __ATOMIC_ACQUIRE);
    if (d == 0u || d > NAGI_PHX_MAX_SCOPE_NEST ||
        __atomic_load_n(&slot->stack[d - 1u], __ATOMIC_ACQUIRE) != adapter) {
        return 0u;
    }
    return slot->spinlock_depth;
}

void nagi_phx_scope_spinlock_leave(NagiPhxAdapter *adapter)
{
    NagiPhxThreadScope *slot = scope_slot_current();
    uint32_t d;
    if (!slot || !adapter) {
        return;
    }
    d = __atomic_load_n(&slot->depth, __ATOMIC_ACQUIRE);
    if (d == 0u || d > NAGI_PHX_MAX_SCOPE_NEST ||
        __atomic_load_n(&slot->stack[d - 1u], __ATOMIC_ACQUIRE) != adapter) {
        return;
    }
    if (slot->spinlock_depth > 0u) {
        slot->spinlock_depth--;
        if (slot->spinlock_depth == 0u) {
            slot->dispatch_stall_us = 0u;
        }
    }
}

bool nagi_phx_scope_account_dispatch_stall(uint32_t usecs)
{
    NagiPhxThreadScope *slot = scope_slot_current();
    if (!slot || usecs > 50u) {
        return false;
    }
    if (slot->dispatch_stall_us > 50u || usecs > (50u - slot->dispatch_stall_us)) {
        return false;
    }
    slot->dispatch_stall_us += usecs;
    return true;
}

void nagi_phx_copy_str(char *dst, size_t dst_cap, const char *src)
{
    size_t i = 0;
    if (!dst || dst_cap == 0u) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    while (i + 1u < dst_cap && src[i] != '\0') {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

uint32_t nagi_phx_current_irql(NagiPhxAdapter *adapter)
{
    if (!adapter || !adapter->ops.current_irql) {
        /* Fail closed when unbound or callback absent: never pretend PASSIVE_LEVEL! */
        return NAGI_PHX_IRQL_DIRQL;
    }
    return adapter->ops.current_irql(adapter->ops.ctx);
}

void nagi_phx_log(NagiPhxAdapter *adapter, uint32_t level, const char *msg)
{
    if (adapter && adapter->magic == NAGI_PHX_ADAPTER_MAGIC &&
        adapter->ops.log_msg && msg) {
        adapter->ops.log_msg(adapter->ops.ctx, level, msg);
    }
}

int nagi_phx_record_trap(NagiPhxAdapter *adapter, const char *symbol_name, int error_code)
{
    uint32_t irql;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        /* Never read g_phx_scope when adapter == NULL (DIRQL-safe, zero UAF/bleed). */
        __fastfail(0x50485831u);
        return error_code;
    }
    const char *sym = symbol_name ? symbol_name : "<unknown>";
    irql = nagi_phx_current_irql(adapter);
    __atomic_store_n(&adapter->trapped, true, __ATOMIC_RELEASE);
    __atomic_store_n(&adapter->last_error, error_code, __ATOMIC_RELEASE);
    (void)__atomic_add_fetch(&adapter->trap_count, 1u, __ATOMIC_ACQ_REL);
    nagi_phx_copy_str(adapter->last_trap_symbol, sizeof(adapter->last_trap_symbol), sym);
    if (adapter->ops.on_trap) {
        adapter->ops.on_trap(adapter->ops.ctx, sym, irql, error_code);
        return error_code;
    }
    __fastfail(0x50485831u);
    return error_code;
}

int nagi_phx_require_irql(NagiPhxAdapter *adapter, const char *symbol_name, uint32_t max_irql)
{
    uint32_t cur = nagi_phx_current_irql(adapter);
    if (cur > max_irql) {
        return nagi_phx_record_trap(adapter, symbol_name, NAGI_PHX_ERR_IRQL);
    }
    return NAGI_PHX_OK;
}

/* Per-adapter RLC autoload table accessor (patches/0001-gfx-v11-0-per-adapter-rlc-autoload-info.patch). */
void *nagi_phx_int_rlc_autoload_buf(struct amdgpu_device *adev)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!a) {
        __fastfail(0x50485832u);
    }
    return a->rlc_autoload_buf;
}

const NagiPhxIpRow *nagi_phx_find_ip_row(const NagiPhxInventory *inv,
                                         uint16_t hw_id,
                                         uint8_t instance)
{
    if (!inv || inv->ip_row_count > NAGI_PHX_MAX_IP_ROWS) {
        return NULL;
    }
    for (uint32_t i = 0; i < inv->ip_row_count; i++) {
        if (inv->ip_rows[i].hw_id == hw_id && inv->ip_rows[i].instance == instance) {
            return &inv->ip_rows[i];
        }
    }
    return NULL;
}

bool nagi_phx_range_conflicts_reserved(const NagiPhxInventory *inv, uint64_t start, uint64_t size)
{
    if (!inv || size == 0u) {
        return false;
    }
    uint64_t end = start + size;
    if (end < start) {
        return true;
    }
    uint32_t n = inv->reserved_range_count;
    if (n > NAGI_PHX_MAX_RESERVED) {
        return true;
    }
    for (uint32_t i = 0; i < n; i++) {
        uint64_t r_start = inv->reserved_ranges[i].start;
        uint64_t r_size  = inv->reserved_ranges[i].size;
        uint64_t r_end   = r_start + r_size;
        if (r_size == 0u) {
            continue;
        }
        if (r_end < r_start) {
            return true;
        }
        if (start < r_end && r_start < end) {
            return true;
        }
    }
    return false;
}

static bool range_overflows_u64(uint64_t start, uint64_t len)
{
    return (len > 0u) && (start > (UINT64_MAX - (len - 1u)));
}

static int map_hwid_to_hwip(uint16_t hw_id)
{
    switch (hw_id) {
    case NAGI_PHX_HWID_GC:     return GC_HWIP;
    case NAGI_PHX_HWID_MMHUB:  return MMHUB_HWIP;
    case NAGI_PHX_HWID_HDP:    return HDP_HWIP;
    case NAGI_PHX_HWID_NBIF:   return NBIO_HWIP;
    case NAGI_PHX_HWID_OSSSYS: return OSSSYS_HWIP;
    case NAGI_PHX_HWID_SDMA0:  return SDMA0_HWIP;
    case NAGI_PHX_HWID_MP0:    return MP0_HWIP;
    case NAGI_PHX_HWID_MP1:    return MP1_HWIP;
    case NAGI_PHX_HWID_DMU:    return DCE_HWIP;
    case NAGI_PHX_HWID_VCN:    return UVD_HWIP;
    case NAGI_PHX_HWID_SMUIO:  return SMUIO_HWIP;
    case NAGI_PHX_HWID_ATHUB:  return ATHUB_HWIP;
    case NAGI_PHX_HWID_LSDMA:  return LSDMA_HWIP;
    default:                   return -1;
    }
}

/* Wrapped MMHUB gart_enable: enforces pre-hub refusal if amdgpu_gtt_mgr_recover failed. */
static int nagi_phx_mmhub_gart_enable_checked(struct amdgpu_device *adev)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!a || !a->mmhub_funcs_orig || !a->mmhub_funcs_orig->gart_enable) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (a->gart_recover_error != NAGI_PHX_OK) {
        return a->gart_recover_error;
    }
    return a->mmhub_funcs_orig->gart_enable(adev);
}

static u32 nagi_phx_rlc_rreg32(struct amdgpu_device *adev, u32 reg, u32 flag, u32 hwip, u32 inst)
{
    (void)hwip;
    (void)inst;
    return amdgpu_device_rreg(adev, reg, flag);
}

static void nagi_phx_rlc_wreg32(struct amdgpu_device *adev, u32 reg, u32 value, u32 flag, u32 hwip, u32 inst)
{
    (void)hwip;
    (void)inst;
    amdgpu_device_wreg(adev, reg, value, flag);
}

static const struct amdgpu_rlc_reg_funcs g_nagi_phx_rlc_reg_funcs = {
    .rreg32 = nagi_phx_rlc_rreg32,
    .wreg32 = nagi_phx_rlc_wreg32,
};

size_t nagi_phx_adapter_size(void)
{
    return sizeof(struct NagiPhxAdapter);
}

static bool ip_row_valid_present(const NagiPhxIpRow *row, uint32_t expected_ver, uint8_t min_bases)
{
    /* Match Linux v7.3 amdgpu.h:972 (amdgpu_ip_version): compare major/minor/rev bits 31..8 while
     * preserving the full variant/subrevision low byte in adev->ip_versions[hwip][0]. */
    return row &&
           (row->version & 0xFFFFFF00u) == expected_ver &&
           row->harvest == (uint8_t)NAGI_PHX_HARVEST_PRESENT &&
           row->base_count >= min_bases;
}

int nagi_phx_validate_inventory(const NagiPhxInventory *inv)
{
    const NagiPhxIpRow *gc, *mmhub, *hdp, *nbif, *osssys, *sdma0, *mp0, *mp1;
    if (!inv) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (inv->vendor_id != NAGI_PHX_PCI_VENDOR_AMD ||
        inv->device_id != NAGI_PHX_PCI_DEVICE_PHOENIX ||
        inv->subsys_vendor_id != NAGI_PHX_PCI_SUBSYS_VENDOR ||
        inv->subsys_device_id != NAGI_PHX_PCI_SUBSYS_DEVICE ||
        inv->revision_id != NAGI_PHX_PCI_REVISION_LEGION) {
        return NAGI_PHX_ERR_NODEV;
    }
    if (inv->ip_row_count == 0u || inv->ip_row_count > NAGI_PHX_MAX_IP_ROWS) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (inv->reserved_range_count > NAGI_PHX_MAX_RESERVED) {
        return NAGI_PHX_ERR_INVALID;
    }
    for (uint32_t i = 0; i < inv->ip_row_count; i++) {
        /* Single-die Phoenix APU (die == 0 only) and unique (hw_id, instance). */
        if (inv->ip_rows[i].die != 0u ||
            inv->ip_rows[i].base_count > NAGI_PHX_MAX_BASES ||
            inv->ip_rows[i].harvest > (uint8_t)NAGI_PHX_HARVEST_HARVESTED) {
            return NAGI_PHX_ERR_INVALID;
        }
        for (uint32_t j = i + 1u; j < inv->ip_row_count; j++) {
            if (inv->ip_rows[i].hw_id == inv->ip_rows[j].hw_id &&
                inv->ip_rows[i].instance == inv->ip_rows[j].instance) {
                return NAGI_PHX_ERR_INVALID;
            }
        }
    }

    /* Validate exact Phoenix required IPs: exact version + PRESENT harvest + non-zero bases. */
    gc     = nagi_phx_find_ip_row(inv, NAGI_PHX_HWID_GC, 0u);
    mmhub  = nagi_phx_find_ip_row(inv, NAGI_PHX_HWID_MMHUB, 0u);
    hdp    = nagi_phx_find_ip_row(inv, NAGI_PHX_HWID_HDP, 0u);
    nbif   = nagi_phx_find_ip_row(inv, NAGI_PHX_HWID_NBIF, 0u);
    osssys = nagi_phx_find_ip_row(inv, NAGI_PHX_HWID_OSSSYS, 0u);
    sdma0  = nagi_phx_find_ip_row(inv, NAGI_PHX_HWID_SDMA0, 0u);
    mp0    = nagi_phx_find_ip_row(inv, NAGI_PHX_HWID_MP0, 0u);
    mp1    = nagi_phx_find_ip_row(inv, NAGI_PHX_HWID_MP1, 0u);

    /* Required Phoenix IPs with exact minimum base counts matching measured Legion Go silicon
     * (GC=3, MMHUB=3, HDP=2, NBIF=6, OSSSYS=2, SDMA0=3, MP0>=2, MP1>=2; unused tail bases stay 0). */
    if (!ip_row_valid_present(gc,     NAGI_PHX_IP_VER(11, 0, 1), 3u) ||
        !ip_row_valid_present(mmhub,  NAGI_PHX_IP_VER(3, 0, 1),  3u) ||
        !ip_row_valid_present(hdp,    NAGI_PHX_IP_VER(5, 2, 1),  2u) ||
        !ip_row_valid_present(nbif,   NAGI_PHX_IP_VER(7, 7, 0),  6u) ||
        !ip_row_valid_present(osssys, NAGI_PHX_IP_VER(6, 0, 1),  2u) ||
        !ip_row_valid_present(sdma0,  NAGI_PHX_IP_VER(6, 0, 1),  3u) ||
        !ip_row_valid_present(mp0,    NAGI_PHX_IP_VER(13, 0, 4), 2u) ||
        !ip_row_valid_present(mp1,    NAGI_PHX_IP_VER(13, 0, 4), 2u)) {
        return NAGI_PHX_ERR_NOTSUPP;
    }

    /* Validate BAR lengths and 64-bit range bounds (no overflow). */
    if (inv->bar0_fb_len == 0u || inv->bar2_doorbell_len == 0u || inv->bar5_mmio_len == 0u) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (range_overflows_u64(inv->bar0_fb_start, inv->bar0_fb_len) ||
        range_overflows_u64(inv->bar2_doorbell_start, inv->bar2_doorbell_len) ||
        range_overflows_u64(inv->bar5_mmio_start, inv->bar5_mmio_len) ||
        range_overflows_u64(inv->vram_start, inv->vram_size) ||
        range_overflows_u64(inv->gart_start, inv->gart_size)) {
        return NAGI_PHX_ERR_OVERFLOW;
    }
    for (uint32_t i = 0; i < inv->reserved_range_count; i++) {
        if (range_overflows_u64(inv->reserved_ranges[i].start, inv->reserved_ranges[i].size)) {
            return NAGI_PHX_ERR_OVERFLOW;
        }
    }
    /* When HDP remap offset is supplied, validate 4-byte alignment, no u32+8 wrap, and BAR5 bounds. */
    if (inv->rmmio_remap_offset != 0ULL) {
        if ((inv->rmmio_remap_offset & 3ULL) != 0ULL ||
            inv->rmmio_remap_offset > (uint64_t)UINT32_MAX - 8ULL ||
            inv->rmmio_remap_offset + 8ULL > inv->bar5_mmio_len) {
            return NAGI_PHX_ERR_INVALID;
        }
    }
    /* Validate VM page-table geometry (0 = default; num_level <= 3 fits 2-bit field; block_size >= 9 avoids underflow;
     * vm_max_pfn <= 1ULL << 36 fits GFX11 48-bit VA PAGE_TABLE_END_ADDR_HI32). */
    if (inv->vm_num_level > 3u ||
        (inv->vm_block_size != 0u && (inv->vm_block_size < 9u || inv->vm_block_size > 24u)) ||
        inv->vm_max_pfn > (1ULL << 36)) {
        return NAGI_PHX_ERR_INVALID;
    }
    /* When GART PD PA is supplied, enforce GFX11 48-bit physical range & 4 KiB page-table alignment. */
    if (inv->gart_pd_addr != 0ULL && (inv->gart_pd_addr & 0xFFFF000000000FFFULL) != 0ULL) {
        return NAGI_PHX_ERR_INVALID;
    }
    /* Fail-closed MSI state check: reject LINE_OR_INVALID AND any undefined enum value (e.g. 3). */
    if (inv->msi_count_state != NAGI_PHX_MSI_COUNT_UNKNOWN &&
        inv->msi_count_state != NAGI_PHX_MSI_COUNT_VERIFIED) {
        return NAGI_PHX_ERR_MSI_COUNT;
    }
    if (inv->msi_count_state == NAGI_PHX_MSI_COUNT_VERIFIED &&
        (inv->msi_message_count != 1u || inv->msi_message_number != 0u)) {
        return NAGI_PHX_ERR_MSI_COUNT;
    }
    return NAGI_PHX_OK;
}

int nagi_phx_adapter_create(const NagiPhxInventory *inv,
                            const NagiPhxHostOps *ops,
                            NagiPhxAdapter **out_adapter)
{
    int rc;
    NagiPhxAdapter *a;
    struct amdgpu_device *adev;

    if (!inv || !ops || !out_adapter) {
        return NAGI_PHX_ERR_INVALID;
    }
    *out_adapter = NULL;
    if (!ops->alloc_zero || !ops->free_mem || !ops->rreg32 || !ops->wreg32 ||
        !ops->current_irql || !ops->lock_acquire || !ops->lock_release || !ops->current_thread_id) {
        return NAGI_PHX_ERR_INVALID;
    }
    /* Symmetric host resource contract: allocators/schedulers require matching teardown callbacks. */
    if ((ops->schedule_work && !ops->cancel_work_sync) ||
        (ops->alloc_dma_bo && !ops->free_dma_bo) ||
        (ops->load_firmware && !ops->release_firmware)) {
        return NAGI_PHX_ERR_INVALID;
    }
    /* Hardware adapter requires a valid non-zero BAR5 HDP remap offset (never dword 0 MM_INDEX). */
    if (inv->rmmio_remap_offset == 0ULL) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (ops->current_irql(ops->ctx) > NAGI_PHX_IRQL_PASSIVE) {
        return NAGI_PHX_ERR_IRQL;
    }
    rc = nagi_phx_validate_inventory(inv);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    /* Write-once CAS ensures every adapter uses one consistent OS thread-ID callback (ADR 0022). */
    {
        uint64_t (*expected_fn)(void) = NULL;
        if (!__atomic_compare_exchange_n(&g_phx_tid_fn, &expected_fn, ops->current_thread_id,
                                         false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) &&
            expected_fn != ops->current_thread_id) {
            return NAGI_PHX_ERR_INVALID;
        }
    }

    a = (NagiPhxAdapter *)ops->alloc_zero(ops->ctx, sizeof(struct NagiPhxAdapter));
    if (!a) {
        return NAGI_PHX_ERR_NOMEM;
    }

    a->magic = NAGI_PHX_ADAPTER_MAGIC;
    a->inv = *inv;
    a->ops = *ops;
    a->journal.failed_step = -1;
    a->gfx_power_state = NAGI_PHX_GFX_POWER_UNKNOWN;

    adev = &a->adev;
    a->pci_bus.number = 0;
    a->pci_dev.bus = &a->pci_bus;
    a->pci_dev.vendor = inv->vendor_id;
    a->pci_dev.device = inv->device_id;
    a->pci_dev.subsystem_vendor = inv->subsys_vendor_id;
    a->pci_dev.subsystem_device = inv->subsys_device_id;
    a->pci_dev.revision = inv->revision_id;
    a->pci_dev.msi_enabled = (inv->msi_count_state == NAGI_PHX_MSI_COUNT_VERIFIED);
    a->pci_dev.resource[0].start = inv->bar0_fb_start;
    a->pci_dev.resource[0].end = inv->bar0_fb_start + inv->bar0_fb_len - 1u;
    a->pci_dev.resource[2].start = inv->bar2_doorbell_start;
    a->pci_dev.resource[2].end = inv->bar2_doorbell_start + inv->bar2_doorbell_len - 1u;
    a->pci_dev.resource[5].start = inv->bar5_mmio_start;
    a->pci_dev.resource[5].end = inv->bar5_mmio_start + inv->bar5_mmio_len - 1u;

    adev->pdev = &a->pci_dev;
    /* Point adev->dev and adev->ddev.dev to adapter so dev_printk_/drm_* recover NagiPhxAdapter directly. */
    adev->dev = (struct device *)(void *)a;
    adev->ddev.dev = adev->dev;
    adev->asic_type = CHIP_IP_DISCOVERY;
    adev->flags = inv->is_apu ? AMD_IS_APU : 0u;
    if (inv->is_passthrough) {
        adev->virt.caps |= AMDGPU_PASSTHROUGH_MODE;
    }
    adev->usec_timeout = 100000u; /* 100 ms bounded poll timeout for upstream AMD loops */
    adev->enable_mes = inv->enable_mes;
    adev->enable_uni_mes = inv->enable_uni_mes;
    adev->enable_umsch_mm = inv->enable_umsch_mm;
    adev->psp.adev = adev;
    adev->mes.adev = adev;
    a->smu.adev = adev;
    adev->powerplay.pp_handle = &a->smu;
    adev->pm.pp_feature = amdgpu_pp_feature_mask;
    adev->firmware.load_type = AMDGPU_FW_LOAD_PSP;
    set_bit(AMDGPU_GFXHUB(0), adev->vmhubs_mask);
    set_bit(AMDGPU_MMHUB0(0), adev->vmhubs_mask);
    adev->gfx.is_poweron = false;

    for (int i = 0; i < MAX_HWIP; i++) {
        adev->reg_offset[i][0] = a->reg_bases[i];
    }
    for (uint32_t i = 0; i < inv->ip_row_count; i++) {
        const NagiPhxIpRow *row = &inv->ip_rows[i];
        int hwip;
        if (row->harvest != (uint8_t)NAGI_PHX_HARVEST_PRESENT || row->instance != 0u) {
            continue;
        }
        hwip = map_hwid_to_hwip(row->hw_id);
        if (hwip < 0 || hwip >= MAX_HWIP) {
            continue;
        }
        adev->ip_versions[hwip][0] = row->version;
        for (uint32_t b = 0; b < row->base_count && b < NAGI_PHX_MAX_BASES; b++) {
            a->reg_bases[hwip][b] = row->bases[b];
        }
    }

    adev->rmmio_remap.reg_offset = (u32)inv->rmmio_remap_offset;
    /* Linux v7.3 amdgpu_gmc_noretry_set(): GC >= 10.1.0 disables XNACK retry fault storms (noretry = 1). */
    adev->gmc.noretry = 1;
    adev->gmc.invalidate_lock.owner = a;
    for (uint32_t i = 0u; i < AMDGPU_MAX_MES_INST_PIPES; i++) {
        adev->mes.ring_lock[i].owner = a;
    }
    /* Pre-bind adapter-embedded workitems so schedule_work/schedule_delayed_work from IRQ
     * .process DPCs resolve their owning adapter directly with zero thread-scope dependency. */
    adev->irq.ih1_work.owner = a;
    adev->irq.ih2_work.owner = a;
    adev->irq.ih_soft_work.owner = a;
    a->smu.interrupt_work.owner = a;
    a->smu.swctf_delayed_work.work.owner = a;
    a->smu.throttling_logging_work.owner = a;
    adev->gfx.gfx_off_delay_work.work.owner = a;
    adev->reg.didt.lock.owner = a;
    adev->gmc.vram_start = inv->vram_start;
    adev->gmc.vram_end = (inv->vram_size > 0u) ? (inv->vram_start + inv->vram_size - 1u) : inv->vram_start;
    adev->gmc.real_vram_size = inv->vram_size;
    adev->gmc.mc_vram_size = inv->vram_size;
    adev->gmc.aper_base = inv->bar0_fb_start;
    adev->gmc.aper_size = inv->bar0_fb_len;
    adev->gmc.fb_start = inv->vram_start;
    adev->gmc.fb_end = adev->gmc.vram_end;
    /* Disable AGP aperture (BOT > TOP) so MMHUB/GFXHUB system_aperture_low == fb_start >> 18 (not 0!). */
    adev->gmc.agp_start = 0xFFFFFFFFFFFFULL;
    adev->gmc.agp_end = 0ULL;
    adev->gmc.agp_size = 0ULL;
    adev->gmc.gart_start = inv->gart_start;
    adev->gmc.gart_end = (inv->gart_size > 0u) ? (inv->gart_start + inv->gart_size - 1u) : inv->gart_start;
    adev->gmc.gart_size = inv->gart_size;
    adev->vm_manager.vram_base_offset = inv->vram_base_offset;
    adev->vm_manager.num_level = inv->vm_num_level ? inv->vm_num_level : 3u;
    adev->vm_manager.block_size = inv->vm_block_size ? inv->vm_block_size : 9u;
    adev->vm_manager.max_pfn = inv->vm_max_pfn ? inv->vm_max_pfn : (1ULL << 36);
    adev->vm_manager.first_kfd_vmid = 8u;
    adev->dummy_page_addr = inv->dummy_page_pa;
    adev->mem_scratch.gpu_addr = inv->mem_scratch_gpu_addr;
    if (inv->gart_pd_addr != 0u) {
        a->gart_bo.tbo.bdev = (struct ttm_device *)(void *)a;
        adev->gart.bo = &a->gart_bo;
    }

    adev->nbio.funcs = &nbio_v7_7_funcs;
    adev->nbio.hdp_flush_reg = &nbio_v7_7_hdp_flush_reg;
    adev->hdp.funcs = &hdp_v5_2_funcs;
    adev->gfxhub.funcs = &gfxhub_v3_0_funcs;
    adev->smuio.funcs = &smuio_v13_0_6_funcs;
    adev->lsdma.funcs = &lsdma_v6_0_funcs;
    adev->gfx.rlc.reg_funcs = &g_nagi_phx_rlc_reg_funcs;

    /* Wire real compiled GMC 11.0 early_init FIRST (sets gmc_funcs + vm_fault.funcs, zero MMIO). */
    {
        struct amdgpu_ip_block gmc_blk;
        memset(&gmc_blk, 0, sizeof(gmc_blk));
        gmc_blk.adev = adev;
        (void)gmc_v11_0_ip_funcs.early_init(&gmc_blk);
    }

    /* Wire real compiled SMU 13.0.4 ppt_funcs + MP1 mailbox offsets (zero MMIO on create). */
    smu_v13_0_4_set_ppt_funcs(&a->smu);

    /* Wrap MMHUB gart_enable AFTER early_init so pre-hub GART recovery refusal stays active. */
    a->mmhub_funcs_orig = &mmhub_v3_0_1_funcs;
    a->mmhub_funcs_wrapped = mmhub_v3_0_1_funcs;
    a->mmhub_funcs_wrapped.gart_enable = nagi_phx_mmhub_gart_enable_checked;
    adev->mmhub.funcs = &a->mmhub_funcs_wrapped;

    *out_adapter = a;
    return NAGI_PHX_OK;
}

void nagi_phx_adapter_destroy(NagiPhxAdapter *adapter)
{
    NagiPhxHostOps ops;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return;
    }
    if (nagi_phx_require_irql(adapter, "nagi_phx_adapter_destroy", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return;
    }
    if (adapter->started) {
        (void)nagi_phx_order_stop(adapter);
    }
    /* Drain all pending/active workitems BEFORE freeing adapter (UAF-free). */
    nagi_phx_drain_all_works(adapter);
    /* Release any remaining tracked DMA BOs and writeback BO. */
    amdgpu_bo_fini(&adapter->adev);
    if (adapter->wb_dma_valid && adapter->ops.free_dma_bo) {
        adapter->ops.free_dma_bo(adapter->ops.ctx, &adapter->wb_dma);
        adapter->wb_dma_valid = false;
    }
    amdgpu_irq_fini_sw(&adapter->adev);
    /* Ensure adapter is no longer referenced in any thread scope slot before freeing (UAF-free). */
    for (;;) {
        bool still_ref = false;
        for (uint32_t i = 0u; i < NAGI_PHX_MAX_THREAD_SCOPES; i++) {
            uint32_t d = __atomic_load_n(&g_phx_thread_scopes[i].depth, __ATOMIC_ACQUIRE);
            if (d > NAGI_PHX_MAX_SCOPE_NEST) {
                d = NAGI_PHX_MAX_SCOPE_NEST;
            }
            for (uint32_t k = 0u; k < d; k++) {
                if (__atomic_load_n(&g_phx_thread_scopes[i].stack[k], __ATOMIC_ACQUIRE) == adapter) {
                    still_ref = true;
                    break;
                }
            }
            if (still_ref) {
                break;
            }
        }
        if (!still_ref) {
            break;
        }
        if (adapter->ops.sleep_ms) {
            adapter->ops.sleep_ms(adapter->ops.ctx, 1u);
        } else {
            __asm__ __volatile__("pause" : : : "memory");
        }
    }
    ops = adapter->ops;
    adapter->magic = 0u;
    ops.free_mem(ops.ctx, adapter);
}

int nagi_phx_get_status(const NagiPhxAdapter *adapter, NagiPhxStatus *out_status)
{
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC || !out_status) {
        return NAGI_PHX_ERR_INVALID;
    }
    memset(out_status, 0, sizeof(*out_status));
    out_status->started = adapter->started;
    out_status->trapped = adapter->trapped;
    out_status->last_error = adapter->last_error;
    out_status->trap_count = adapter->trap_count;
    out_status->active_allocs = adapter->active_allocs;
    out_status->gfxoff_refcount = adapter->gfxoff_refcount;
    out_status->hdp_device_flushes = adapter->hdp_device_flushes;
    out_status->hdp_direct_flushes = adapter->hdp_direct_flushes;
    out_status->gart_recover_calls = adapter->gart_recover_calls;
    out_status->gart_recover_error = adapter->gart_recover_error;
    out_status->gfx_power_state = nagi_phx_get_power_state(adapter);
    nagi_phx_copy_str(out_status->last_trap_symbol, sizeof(out_status->last_trap_symbol),
                      adapter->last_trap_symbol);
    return NAGI_PHX_OK;
}

int nagi_phx_get_journal(const NagiPhxAdapter *adapter, NagiPhxAcquireJournal *out_journal)
{
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC || !out_journal) {
        return NAGI_PHX_ERR_INVALID;
    }
    *out_journal = adapter->journal;
    return NAGI_PHX_OK;
}
