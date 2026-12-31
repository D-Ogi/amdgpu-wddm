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

static const struct amdgpu_ip_block_version g_phx_gmc_ip_ver = {
    .type = AMD_IP_BLOCK_TYPE_GMC,
    .major = 11,
    .minor = 0,
    .rev = 0,
    .funcs = &gmc_v11_0_ip_funcs,
};

static const struct amdgpu_ip_block_version g_phx_psp_ip_ver = {
    .type = AMD_IP_BLOCK_TYPE_PSP,
    .major = 13,
    .minor = 0,
    .rev = 4,
    .funcs = NULL,
};

static const struct amdgpu_ip_block_version g_phx_smc_ip_ver = {
    .type = AMD_IP_BLOCK_TYPE_SMC,
    .major = 13,
    .minor = 0,
    .rev = 4,
    .funcs = NULL,
};

static const struct amdgpu_ip_block_version g_phx_sdma_ip_ver = {
    .type = AMD_IP_BLOCK_TYPE_SDMA,
    .major = 6,
    .minor = 0,
    .rev = 1,
    .funcs = &sdma_v6_0_ip_funcs,
};

/* Anchors all compiled Phoenix AMD block files in the library so link.exe /WHOLEARCHIVE
 * and the M2 KMD link gate always inspect every single AMD block for stack, PE, and SIMD/FPU. */
#if defined(NAGI_PHX_RELEASE_NO_VCN)
const void *const nagi_phx_int_block_registry[18] = {
#else
const void *const nagi_phx_int_block_registry[20] = {
#endif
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
#if !defined(NAGI_PHX_RELEASE_NO_VCN)
    (const void *)&vcn_v4_0_ip_block,
    (const void *)amdgpu_vcn_unified_ring_test_ib,
#endif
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

static inline uint32_t scope_hash_start(uint64_t tid)
{
    return (uint32_t)(((tid >> 4) ^ (tid >> 10)) & (NAGI_PHX_MAX_THREAD_SCOPES - 1u));
}

int nagi_phx_scope_enter(NagiPhxAdapter *adapter)
{
    uint64_t tid;
    uint32_t start;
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
    start = scope_hash_start(tid);
    /* First check if this thread already owns a slot (supports re-entrant / nested calls). */
    for (uint32_t step = 0u; step < NAGI_PHX_MAX_THREAD_SCOPES; step++) {
        uint32_t i = (start + step) & (NAGI_PHX_MAX_THREAD_SCOPES - 1u);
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
    /* Claim a free slot atomically starting at hash slot (O(1) hit, full 64-slot probe). */
    for (uint32_t step = 0u; step < NAGI_PHX_MAX_THREAD_SCOPES; step++) {
        uint32_t i = (start + step) & (NAGI_PHX_MAX_THREAD_SCOPES - 1u);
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
    uint32_t start;
    if (!adapter) {
        return;
    }
    tid = current_tid_for(adapter);
    if (tid == 0ULL) {
        return;
    }
    start = scope_hash_start(tid);
    for (uint32_t step = 0u; step < NAGI_PHX_MAX_THREAD_SCOPES; step++) {
        uint32_t i = (start + step) & (NAGI_PHX_MAX_THREAD_SCOPES - 1u);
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
    uint32_t start;
    uint32_t popped = 0u;
    if (!adapter) {
        return 0u;
    }
    tid = current_tid_for(adapter);
    if (tid == 0ULL) {
        return 0u;
    }
    start = scope_hash_start(tid);
    /* Strictly thread-scoped: only releases entries owned by the CALLING thread! */
    for (uint32_t step = 0u; step < NAGI_PHX_MAX_THREAD_SCOPES; step++) {
        uint32_t i = (start + step) & (NAGI_PHX_MAX_THREAD_SCOPES - 1u);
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
    uint32_t start;
    if (!fn) {
        return NULL;
    }
    tid = fn();
    if (tid == 0ULL) {
        return NULL;
    }
    start = scope_hash_start(tid);
    for (uint32_t step = 0u; step < NAGI_PHX_MAX_THREAD_SCOPES; step++) {
        uint32_t i = (start + step) & (NAGI_PHX_MAX_THREAD_SCOPES - 1u);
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
    uint32_t start;
    if (!fn) {
        return NULL;
    }
    tid = fn();
    if (tid == 0ULL) {
        return NULL;
    }
    start = scope_hash_start(tid);
    for (uint32_t step = 0u; step < NAGI_PHX_MAX_THREAD_SCOPES; step++) {
        uint32_t i = (start + step) & (NAGI_PHX_MAX_THREAD_SCOPES - 1u);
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

static void notify_on_trap_no_reenter(NagiPhxAdapter *adapter, const char *sym, uint32_t irql, int error_code)
{
    if (!adapter || !adapter->ops.on_trap) {
        return;
    }
    if (__atomic_exchange_n(&adapter->on_trap_active, 1u, __ATOMIC_ACQ_REL) == 0u) {
        adapter->ops.on_trap(adapter->ops.ctx, sym, irql, error_code);
        __atomic_store_n(&adapter->on_trap_active, 0u, __ATOMIC_RELEASE);
    }
}

int nagi_phx_record_trap(NagiPhxAdapter *adapter, const char *symbol_name, int error_code)
{
    uint32_t irql;
    uint64_t tok;
    const char *sym;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        /* Never read g_phx_scope when adapter == NULL (DIRQL-safe, zero UAF/bleed). */
        __fastfail(0x50485831u);
        return error_code;
    }
    sym = symbol_name ? symbol_name : "<unknown>";
    irql = nagi_phx_current_irql(adapter);
    tok = adapter->ops.lock_acquire(adapter->ops.ctx, &adapter->trap_lock, true);
    if (__atomic_load_n(&adapter->first_error, __ATOMIC_RELAXED) == 0) {
        __atomic_store_n(&adapter->first_error, error_code, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&adapter->last_error, error_code, __ATOMIC_RELAXED);
    (void)__atomic_add_fetch(&adapter->trap_count, 1u, __ATOMIC_RELAXED);
    nagi_phx_copy_str(adapter->last_trap_symbol, sizeof(adapter->last_trap_symbol), sym);
    /* Publish trapped AFTER symbol & errors so readers always observe a consistent snapshot. */
    __atomic_store_n(&adapter->trapped, true, __ATOMIC_RELEASE);
    adapter->ops.lock_release(adapter->ops.ctx, &adapter->trap_lock, tok, true);
    if (adapter->ops.on_trap) {
        notify_on_trap_no_reenter(adapter, sym, irql, error_code);
        return error_code;
    }
    __fastfail(0x50485831u);
    return error_code;
}

/* Public DIRQL-safe host-to-library fault intake:
 * Host callbacks (wreg32, pci_set_master, indirect_wreg32, wdoorbell*) report I/O or verify
 * failures back into adapter state so the forward-write barrier halts every subsequent forward
 * write immediately with zero further host callbacks. Keeps on_trap strictly as observer. */
int nagi_phx_report_host_fault(NagiPhxAdapter *adapter, const char *op_name, int error_code)
{
    uint32_t irql;
    uint64_t tok;
    int err;
    const char *sym;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    err = (error_code < 0) ? error_code : NAGI_PHX_ERR_IO;
    sym = (op_name && op_name[0] != '\0') ? op_name : "<host_fault>";
    irql = nagi_phx_current_irql(adapter);
    tok = adapter->ops.lock_acquire(adapter->ops.ctx, &adapter->trap_lock, true);
    if (__atomic_load_n(&adapter->first_error, __ATOMIC_RELAXED) == 0) {
        __atomic_store_n(&adapter->first_error, err, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&adapter->last_error, err, __ATOMIC_RELAXED);
    (void)__atomic_add_fetch(&adapter->trap_count, 1u, __ATOMIC_RELAXED);
    nagi_phx_copy_str(adapter->last_trap_symbol, sizeof(adapter->last_trap_symbol), sym);
    __atomic_store_n(&adapter->trapped, true, __ATOMIC_RELEASE);
    adapter->ops.lock_release(adapter->ops.ctx, &adapter->trap_lock, tok, true);
    notify_on_trap_no_reenter(adapter, sym, irql, err);
    return err;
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

static bool range_overflows_u64(uint64_t start, uint64_t len)
{
    return (len > 0u) && (start > (UINT64_MAX - (len - 1u)));
}

/* Wrap-free inclusive-end overlap check: handles start + size == 2^64 cleanly without wrapping end to 0. */
static bool ranges_overlap_u64(uint64_t a_start, uint64_t a_size, uint64_t b_start, uint64_t b_size)
{
    uint64_t a_last, b_last;
    if (a_size == 0ULL || b_size == 0ULL) {
        return false;
    }
    if ((a_size - 1ULL) > (UINT64_MAX - a_start) ||
        (b_size - 1ULL) > (UINT64_MAX - b_start)) {
        return true;
    }
    a_last = a_start + (a_size - 1ULL);
    b_last = b_start + (b_size - 1ULL);
    return (a_start <= b_last) && (b_start <= a_last);
}

bool nagi_phx_range_conflicts_reserved(const NagiPhxInventory *inv, uint64_t start, uint64_t size)
{
    uint32_t n;
    if (!inv || size == 0u) {
        return false;
    }
    if ((size - 1ULL) > (UINT64_MAX - start)) {
        return true;
    }
    n = inv->reserved_range_count;
    if (n > NAGI_PHX_MAX_RESERVED) {
        return true;
    }
    for (uint32_t i = 0; i < n; i++) {
        uint64_t r_start = inv->reserved_ranges[i].start;
        uint64_t r_size  = inv->reserved_ranges[i].size;
        if (r_size == 0u) {
            continue;
        }
        if (ranges_overlap_u64(start, size, r_start, r_size)) {
            return true;
        }
    }
    return false;
}

static bool pa_extent_fits_44bit(uint64_t addr, uint64_t size)
{
    const uint64_t limit_44 = (1ULL << 44);
    if (size == 0ULL || range_overflows_u64(addr, size)) {
        return false;
    }
    if (addr >= limit_44) {
        return false;
    }
    return size <= (limit_44 - addr);
}

static bool pa_extent_fits_48bit(uint64_t addr, uint64_t size)
{
    const uint64_t limit_48 = (1ULL << 48);
    if (size == 0ULL || range_overflows_u64(addr, size)) {
        return false;
    }
    if (addr >= limit_48) {
        return false;
    }
    return size <= (limit_48 - addr);
}

/* Count contiguous PRESENT SDMA0 instances (0..N-1) and reject any holes or > AMDGPU_MAX_SDMA_INSTANCES. */
static int count_contiguous_sdma_instances(const NagiPhxInventory *inv, uint32_t *out_count)
{
    uint32_t mask = 0u;
    uint32_t count = 0u;
    if (!inv || !out_count) {
        return NAGI_PHX_ERR_INVALID;
    }
    for (uint32_t i = 0u; i < inv->ip_row_count; i++) {
        const NagiPhxIpRow *row = &inv->ip_rows[i];
        if (row->hw_id != NAGI_PHX_HWID_SDMA0) {
            continue;
        }
        if (row->harvest != (uint8_t)NAGI_PHX_HARVEST_PRESENT) {
            continue;
        }
        if (row->instance >= (uint8_t)AMDGPU_MAX_SDMA_INSTANCES) {
            return NAGI_PHX_ERR_INVALID;
        }
        mask |= (1u << row->instance);
        count++;
    }
    if (count == 0u || count > (uint32_t)AMDGPU_MAX_SDMA_INSTANCES) {
        return NAGI_PHX_ERR_NOTSUPP;
    }
    {
        uint32_t expected_mask = (count == 32u) ? 0xFFFFFFFFu : ((1u << count) - 1u);
        if (mask != expected_mask) {
            return NAGI_PHX_ERR_INVALID;
        }
    }
    *out_count = count;
    return NAGI_PHX_OK;
}

/* Validate pre-create M4 memory proof extents (GART PD, dummy page, VRAM scratch + mc2pa).
 * When strict == true, ALL three backings and non-zero extents are mandatory.
 * When strict == false, validates any supplied extent/address fields without breaking legacy M2 fixtures. */
static int validate_m4_memory_extents(const NagiPhxInventory *inv, bool strict)
{
    bool check_gart_pd = strict || inv->gart_pd_size != 0ULL;
    bool check_dummy   = strict || inv->dummy_page_size != 0ULL;
    bool check_scratch = strict || inv->mem_scratch_size != 0ULL;
    uint64_t gart_pd_len = inv->gart_pd_size;
    uint64_t dummy_len = inv->dummy_page_size;

    if (check_gart_pd) {
        uint64_t pte_count;
        uint64_t req_pd_bytes;
        if (inv->gart_size == 0ULL || (inv->gart_size & 0xFFFULL) != 0ULL ||
            inv->gart_size > (1ULL << 48)) {
            return NAGI_PHX_ERR_INVALID;
        }
        pte_count = inv->gart_size >> 12;
        if (pte_count == 0ULL || pte_count > (UINT64_MAX / 8ULL)) {
            return NAGI_PHX_ERR_OVERFLOW;
        }
        req_pd_bytes = pte_count * 8ULL;
        if (inv->gart_pd_in_system) {
            /* system-memory GART PD strictly bounded to 44-bit DMA (< 1ULL << 44). */
            if (inv->gart_pd_addr == 0ULL ||
                (inv->gart_pd_addr & 0xFFFFF00000000FFFULL) != 0ULL ||
                inv->gart_pd_size < req_pd_bytes ||
                !pa_extent_fits_44bit(inv->gart_pd_addr, inv->gart_pd_size)) {
                return NAGI_PHX_ERR_INVALID;
            }
        } else {
            if (inv->gart_pd_addr == 0ULL ||
                (inv->gart_pd_addr & 0xFFFF000000000FFFULL) != 0ULL ||
                inv->gart_pd_size < req_pd_bytes ||
                !pa_extent_fits_48bit(inv->gart_pd_addr, inv->gart_pd_size)) {
                return NAGI_PHX_ERR_INVALID;
            }
        }
        /* When GART PD resides in VRAM (not system DMA), inv->gart_pd_addr is a VRAM PA
         * (programmed verbatim into CONTEXT0_PAGE_TABLE_BASE_ADDR), whereas vram_start,
         * mem_scratch_gpu_addr, and reserved_ranges[] are VRAM MC addresses. Translate
         * PA -> VRAM offset -> MC before checking VRAM bounds, reserved ranges, and mem_scratch. */
        if (strict && !inv->gart_pd_in_system) {
            uint64_t pd_vram_off;
            uint64_t pd_mc;
            if (inv->vram_size == 0ULL ||
                (inv->vram_base_offset & 0xFFFULL) != 0ULL ||
                inv->gart_pd_addr < inv->vram_base_offset) {
                return NAGI_PHX_ERR_INVALID;
            }
            pd_vram_off = inv->gart_pd_addr - inv->vram_base_offset;
            if (pd_vram_off >= inv->vram_size || inv->gart_pd_size > (inv->vram_size - pd_vram_off)) {
                return NAGI_PHX_ERR_INVALID;
            }
            if (pd_vram_off > UINT64_MAX - inv->vram_start) {
                return NAGI_PHX_ERR_OVERFLOW;
            }
            pd_mc = inv->vram_start + pd_vram_off;
            if (nagi_phx_range_conflicts_reserved(inv, pd_mc, inv->gart_pd_size)) {
                return NAGI_PHX_ERR_BUSY;
            }
            if (inv->mem_scratch_gpu_addr != 0ULL) {
                uint64_t eff_scratch_len = inv->mem_scratch_size ? inv->mem_scratch_size : 4096ULL;
                if (ranges_overlap_u64(pd_mc, inv->gart_pd_size, inv->mem_scratch_gpu_addr, eff_scratch_len)) {
                    return NAGI_PHX_ERR_INVALID;
                }
            }
        }
    }

    /* dummy page is system-memory DMA, strictly bounded to 44-bit PA (< 1ULL << 44). */
    if (inv->dummy_page_pa != 0ULL && (inv->dummy_page_pa & 0xFFFFF00000000FFFULL) != 0ULL) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (check_dummy) {
        if (inv->dummy_page_pa == 0ULL ||
            (inv->dummy_page_pa & 0xFFFFF00000000FFFULL) != 0ULL ||
            inv->dummy_page_size < 4096ULL ||
            !pa_extent_fits_44bit(inv->dummy_page_pa, inv->dummy_page_size)) {
            return NAGI_PHX_ERR_INVALID;
        }
    }
    if (inv->gart_pd_addr != 0ULL && inv->dummy_page_pa != 0ULL) {
        uint64_t eff_pd_len = gart_pd_len ? gart_pd_len : 4096ULL;
        uint64_t eff_dummy_len = dummy_len ? dummy_len : 4096ULL;
        if (ranges_overlap_u64(inv->gart_pd_addr, eff_pd_len, inv->dummy_page_pa, eff_dummy_len)) {
            return NAGI_PHX_ERR_INVALID;
        }
    }

    if (check_scratch || inv->mem_scratch_gpu_addr != 0ULL) {
        uint64_t eff_scratch_len = inv->mem_scratch_size ? inv->mem_scratch_size : 4096ULL;
        uint64_t vram_off;
        uint64_t scratch_pa;
        if (check_scratch) {
            if (inv->mem_scratch_gpu_addr == 0ULL || inv->mem_scratch_size < 4096ULL) {
                return NAGI_PHX_ERR_INVALID;
            }
        }
        if ((inv->mem_scratch_gpu_addr & 0xFFFULL) != 0ULL ||
            inv->vram_size == 0ULL ||
            range_overflows_u64(inv->mem_scratch_gpu_addr, eff_scratch_len)) {
            return NAGI_PHX_ERR_INVALID;
        }
        if (inv->mem_scratch_gpu_addr < inv->vram_start) {
            return NAGI_PHX_ERR_INVALID;
        }
        vram_off = inv->mem_scratch_gpu_addr - inv->vram_start;
        if (vram_off >= inv->vram_size || eff_scratch_len > (inv->vram_size - vram_off)) {
            return NAGI_PHX_ERR_INVALID;
        }
        if (nagi_phx_range_conflicts_reserved(inv, inv->mem_scratch_gpu_addr, eff_scratch_len)) {
            return NAGI_PHX_ERR_BUSY;
        }
        if ((inv->vram_base_offset & 0xFFFULL) != 0ULL) {
            return NAGI_PHX_ERR_INVALID;
        }
        /* Direct point-addition overflow check (cannot use range_overflows_u64 which checks len-1). */
        if (vram_off > (UINT64_MAX - inv->vram_base_offset)) {
            return NAGI_PHX_ERR_OVERFLOW;
        }
        scratch_pa = inv->vram_base_offset + vram_off;
        if (scratch_pa == 0ULL || (scratch_pa & 0xFFFULL) != 0ULL ||
            !pa_extent_fits_48bit(scratch_pa, eff_scratch_len)) {
            return NAGI_PHX_ERR_OVERFLOW;
        }
    }
    return NAGI_PHX_OK;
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
    /* When GART PD PA is supplied, enforce 44-bit system-DMA or 48-bit VRAM PA & 4 KiB alignment. */
    if (inv->gart_pd_addr != 0ULL) {
        uint64_t bad_mask = inv->gart_pd_in_system ? 0xFFFFF00000000FFFULL : 0xFFFF000000000FFFULL;
        if ((inv->gart_pd_addr & bad_mask) != 0ULL) {
            return NAGI_PHX_ERR_INVALID;
        }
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
    {
        uint32_t sdma_cnt = 0u;
        int sdma_rc = count_contiguous_sdma_instances(inv, &sdma_cnt);
        if (sdma_rc != NAGI_PHX_OK) {
            return sdma_rc;
        }
    }
    {
        int mem_rc = validate_m4_memory_extents(inv, inv->require_m4_memory_proof);
        if (mem_rc != NAGI_PHX_OK) {
            return mem_rc;
        }
    }
    return NAGI_PHX_OK;
}

/* Strict M4 pre-create inventory & memory-proof gate (m4-r2-review.md §3, m4-phoenix-kmd-plan-r2.md §1.3 & §5.2). */
int nagi_phx_validate_m4_inventory(const NagiPhxInventory *inv)
{
    const NagiPhxIpRow *dmu;
    const NagiPhxIpRow *vcn;
    uint32_t sdma_cnt = 0u;
    uint64_t min_bar2_bytes;
    int rc;

    rc = nagi_phx_validate_inventory(inv);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    /* fail-closed on unknown reserved-range bounds (ADR 0022: zero size never proves empty range). */
    for (uint32_t i = 0u; i < inv->reserved_range_count; i++) {
        if (inv->reserved_ranges[i].size == 0ULL) {
            return NAGI_PHX_ERR_INVALID;
        }
    }
    /* Vega10+ full-page doorbell reservation:
     * Static table through max_assignment (0x320 dwords = 3200 B) + 1 paging page (4096 B),
     * rounded up to 4 KiB -> 8192 B (0x2000 B = 2048 dwords), + 1 full 4 KiB MES page = 12288 B (0x3000 B)! */
    if (inv->enable_mes) {
        uint64_t static_bytes = ((uint64_t)(AMDGPU_NAVI10_DOORBELL_MAX_ASSIGNMENT << 1) + 1ULL) * 4ULL;
        uint64_t mes_page_start = ((static_bytes + 4096ULL) + 4095ULL) & ~4095ULL;
        min_bar2_bytes = mes_page_start + 4096ULL; /* 12288 B (0x3000) */
    } else {
        min_bar2_bytes = ((uint64_t)(AMDGPU_NAVI10_DOORBELL_MAX_ASSIGNMENT << 1) * 4ULL) + 8ULL;
    }
    if (inv->bar2_doorbell_len < min_bar2_bytes) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = validate_m4_memory_extents(inv, true);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    rc = count_contiguous_sdma_instances(inv, &sdma_cnt);
    if (rc != NAGI_PHX_OK || sdma_cnt != 1u) {
        return (rc != NAGI_PHX_OK) ? rc : NAGI_PHX_ERR_NOTSUPP;
    }
    /* M4 requires the 9th row DMU 3.1.4 (base_count >= 5) for HUBP/OTG scanout protection bases. */
    dmu = nagi_phx_find_ip_row(inv, NAGI_PHX_HWID_DMU, 0u);
    if (!ip_row_valid_present(dmu, NAGI_PHX_IP_VER(3, 1, 4), 5u)) {
        return NAGI_PHX_ERR_NOTSUPP;
    }
    /* VCN 4.0.2 is optional/harvestable, but if PRESENT must match 4.0.2. */
    vcn = nagi_phx_find_ip_row(inv, NAGI_PHX_HWID_VCN, 0u);
    if (vcn && vcn->harvest == (uint8_t)NAGI_PHX_HARVEST_PRESENT &&
        (vcn->version & 0xFFFFFF00u) != NAGI_PHX_IP_VER(4, 0, 2)) {
        return NAGI_PHX_ERR_NOTSUPP;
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
    rc = inv->require_m4_memory_proof
             ? nagi_phx_validate_m4_inventory(inv)
             : nagi_phx_validate_inventory(inv);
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
    a->journal.first_cleanup_step = -1;
    a->journal.last_substage_step = -1;
    a->gfx_power_state = NAGI_PHX_GFX_POWER_UNKNOWN;
    {
        const NagiPhxIpRow *dmu_row = nagi_phx_find_ip_row(inv, NAGI_PHX_HWID_DMU, 0u);
        const NagiPhxIpRow *vcn_row = nagi_phx_find_ip_row(inv, NAGI_PHX_HWID_VCN, 0u);
        a->dmu_present = ip_row_valid_present(dmu_row, NAGI_PHX_IP_VER(3, 1, 4), 5u);
        if (vcn_row) {
            a->vcn_row_present = true;
            a->vcn_state = (NagiPhxHarvestState)vcn_row->harvest;
        } else {
            a->vcn_row_present = false;
            a->vcn_state = NAGI_PHX_HARVEST_UNKNOWN;
        }
    }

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
    adev->enable_mes_kiq = inv->enable_mes;
    adev->enable_uni_mes = inv->enable_uni_mes;
    adev->enable_umsch_mm = inv->enable_umsch_mm;
    adev->psp.adev = adev;
    adev->psp.autoload_supported = true;
    adev->psp.boot_time_tmr = false;
    adev->psp.cmd = &a->psp_cmd_buf;
    adev->mes.adev = adev;
    a->smu.adev = adev;
    adev->powerplay.pp_handle = &a->smu;
    adev->pm.pp_feature = amdgpu_pp_feature_mask;
    adev->firmware.load_type = AMDGPU_FW_LOAD_PSP;
    set_bit(AMDGPU_GFXHUB(0), adev->vmhubs_mask);
    set_bit(AMDGPU_MMHUB0(0), adev->vmhubs_mask);
    adev->gfx.is_poweron = false;

    /* Phoenix GC 11.0.1 hardware configuration tables (prevent div-by-zero in
     * gfx_v11_0_setup_rb and program all 16 VMIDs in gfx_v11_0_constants_init). */
    adev->gfx.xcc_mask = 1u;
    adev->gfx.disable_kq = false;
    adev->gfx.disable_uq = true;
    adev->gfx.cp_gfx_shadow = false;
    adev->gfx.rs64_enable = true;
    adev->gfx.me.num_me = 1u;
    adev->gfx.me.num_pipe_per_me = 1u;
    adev->gfx.me.num_queue_per_pipe = 2u;
    adev->gfx.mec.num_mec = 1u;
    adev->gfx.mec.num_pipe_per_mec = 4u;
    adev->gfx.mec.num_queue_per_pipe = 4u;
    adev->gfx.me.use_mmio_for_reset = false;
    adev->gfx.mec.use_mmio_for_reset = true;
    adev->gfx.config.max_shader_engines = 1u;
    adev->gfx.config.max_sh_per_se = 2u;
    adev->gfx.config.max_cu_per_sh = 6u;
    adev->gfx.config.max_backends_per_se = 4u;
    adev->gfx.config.max_texture_channel_caches = 4u;
    adev->gfx.config.max_tile_pipes = 4u;
    adev->gfx.config.num_tile_pipes = 4u;
    adev->gfx.config.max_hw_contexts = 8u;
    adev->gfx.config.max_gprs = 256u;
    adev->gfx.config.max_gs_threads = 32u;
    adev->gfx.config.sc_prim_fifo_size_frontend = 0x20u;
    adev->gfx.config.sc_prim_fifo_size_backend = 0x100u;
    adev->gfx.config.sc_hiz_tile_fifo_size = 0x80u;
    adev->gfx.config.sc_earlyz_tile_fifo_size = 0x300u;
    /* do NOT mask live regGB_ADDR_CONFIG == 0 with a hardcoded fallback in M5 mode! */
    adev->gfx.config.gb_addr_config = inv->enable_m5_runtime ? 0u : 0x00000242u;
    /* Linux v7.3 soc21.c:618-637 (GC 11.0.1 / Phoenix) for initialized IP blocks;
     * VCN/JPEG CG/PG flags are omitted because VCN/JPEG blocks are not initialized. */
    adev->cg_flags = AMD_CG_SUPPORT_GFX_CGCG |
                     AMD_CG_SUPPORT_GFX_CGLS |
                     AMD_CG_SUPPORT_GFX_MGCG |
                     AMD_CG_SUPPORT_GFX_FGCG |
                     AMD_CG_SUPPORT_REPEATER_FGCG |
                     AMD_CG_SUPPORT_GFX_PERF_CLK |
                     AMD_CG_SUPPORT_MC_MGCG |
                     AMD_CG_SUPPORT_MC_LS |
                     AMD_CG_SUPPORT_HDP_MGCG |
                     AMD_CG_SUPPORT_HDP_LS |
                     AMD_CG_SUPPORT_ATHUB_MGCG |
                     AMD_CG_SUPPORT_ATHUB_LS |
                     AMD_CG_SUPPORT_IH_CG |
                     AMD_CG_SUPPORT_BIF_MGCG |
                     AMD_CG_SUPPORT_BIF_LS;
    adev->pg_flags = AMD_PG_SUPPORT_GFX_PG;
    /* P013 V1a: Phoenix VCN 4.0.2 opt-in matching Linux v7.3 soc21.c:636-640 (MGCG + static PG + DPG
     * with PSP indirect SRAM GFX_FW_TYPE_VCN0_RAM, required by Phoenix PSP security policy). */
    adev->vcn.num_vcn_inst = 1;
    adev->vcn.harvest_config = (a->vcn_state == NAGI_PHX_HARVEST_PRESENT) ? 0u : 1u;
    adev->vcn.inst[0].cur_state = AMD_PG_STATE_GATE;
    mutex_init(&adev->vcn.workload_profile_mutex);
#if !defined(NAGI_PHX_RELEASE_NO_VCN)
    if (inv->enable_vcn && a->vcn_state == NAGI_PHX_HARVEST_PRESENT) {
        adev->cg_flags |= AMD_CG_SUPPORT_VCN_MGCG;
        adev->pg_flags |= AMD_PG_SUPPORT_VCN | AMD_PG_SUPPORT_VCN_DPG;
    }
#endif
    a->chip_family = 148u; /* AMDGPU_FAMILY_PHX (GC 11.0.1) */
    a->external_rev_id = 0u; /* Populated from live NBIO 7.7 strap in STEP_NBIO */
    adev->gfx.config.gb_addr_config_fields.num_pipes = 4u;
    adev->gfx.config.gb_addr_config_fields.num_rb_per_se = 4u;
    adev->gfx.config.gb_addr_config_fields.num_se = 1u;
    adev->gfx.config.gb_addr_config_fields.num_pkrs = 2u;
    adev->gfx.config.gb_addr_config_fields.max_compress_frags = 4u;
    adev->gfx.config.gb_addr_config_fields.pipe_interleave_size = 256u;
    adev->gfx.config.backend_enable_mask = 0xFu;
    adev->gfx.config.num_rbs = 4u;
    adev->gfx.cu_info.number = 12u;
    adev->gfx.cu_info.ao_cu_mask = 0x0FFFu;
    adev->gfx.cu_info.bitmap[0][0][0] = 0x3Fu;
    adev->gfx.cu_info.bitmap[0][0][1] = 0x3Fu;
    adev->gmc.vram_type = AMDGPU_VRAM_TYPE_LPDDR5;
    adev->gmc.vram_width = 128;
    adev->vm_manager.id_mgr[AMDGPU_GFXHUB(0)].num_ids = 16u;
    adev->vm_manager.id_mgr[AMDGPU_MMHUB0(0)].num_ids = 16u;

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
        /* Guard optional ATHUB_HWIP: require a non-zero base[0] so athub_v3_0_set_clockgating
         * never accesses BAR5 base 0 when an ATHUB discovery row lacks bases. */
        if (hwip == ATHUB_HWIP && (row->base_count == 0u || row->bases[0] == 0u)) {
            continue;
        }
        adev->ip_versions[hwip][0] = row->version;
        for (uint32_t b = 0; b < row->base_count && b < NAGI_PHX_MAX_BASES; b++) {
            a->reg_bases[hwip][b] = row->bases[b];
        }
    }

    adev->rmmio_size = (resource_size_t)inv->bar5_mmio_len;
    adev->rmmio_remap.reg_offset = (u32)inv->rmmio_remap_offset;
    /* Linux v7.3 amdgpu_gmc_noretry_set(): GC >= 10.1.0 disables XNACK retry fault storms (noretry = 1). */
    adev->gmc.noretry = 1;
    adev->gmc.invalidate_lock.owner = a;
    adev->gfx.kiq[0].ring_lock.owner = a;
    adev->mes.queue_id_lock.owner = a;
    for (uint32_t i = 0u; i < AMDGPU_MAX_MES_INST_PIPES; i++) {
        adev->mes.ring_lock[i].owner = a;
    }
    mutex_init(&a->pci_dev.mes_ring_mutex);
    mutex_init(&a->mqd_prop_mutex);
    mutex_init(&a->kiq_producer_mutex);
    mutex_init(&a->psp_cmd_mutex);
    mutex_init(&a->queue_submit_mutex[0]);
    mutex_init(&a->queue_submit_mutex[1]);
    mutex_init(&a->queue_submit_mutex[2]);
    mutex_init(&a->queue_submit_mutex[3]);
    mutex_init(&adev->srbm_mutex);
    mutex_init(&adev->mes.mutex_hidden);
    mutex_init(&adev->gfx.mec.reset_mutex);
    mutex_init(&adev->enforce_isolation_mutex);
    /* Pre-bind adapter-embedded workitems so schedule_work/schedule_delayed_work from IRQ
     * .process DPCs resolve their owning adapter directly with zero thread-scope dependency. */
    a->vm_fault_work.owner = a;
    a->vm_fault_work.func = nagi_phx_vm_fault_work_handler;
    adev->irq.ih1_work.owner = a;
    adev->irq.ih2_work.owner = a;
    adev->irq.ih_soft_work.owner = a;
    a->smu.interrupt_work.owner = a;
    a->smu.swctf_delayed_work.work.owner = a;
    a->smu.throttling_logging_work.owner = a;
    adev->gfx.gfx_off_delay_work.work.owner = a;
    adev->gfx.idle_work.work.owner = a;
    adev->gfx.userq_priv_fault_work.owner = a;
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

    /* Populate SDMA instance count from admitted contiguous PRESENT SDMA0 rows (Phoenix = 1). */
    {
        uint32_t sdma_cnt = 0u;
        (void)count_contiguous_sdma_instances(inv, &sdma_cnt);
        adev->sdma.num_instances = (int)sdma_cnt;
        adev->sdma.sdma_mask = (sdma_cnt >= 32u) ? 0xFFFFFFFFu : ((1u << sdma_cnt) - 1u);
    }

    /* Populate doorbell_index using exact Linux v7.3 soc21.c:484-517 table.
     * Note: max_assignment is ALREADY shifted to DWORD units (0x190 << 1 = 0x320); never shift twice! */
    adev->doorbell_index.kiq                 = AMDGPU_NAVI10_DOORBELL_KIQ;
    adev->doorbell_index.mec_ring0           = AMDGPU_NAVI10_DOORBELL_MEC_RING0;
    adev->doorbell_index.mec_ring1           = AMDGPU_NAVI10_DOORBELL_MEC_RING1;
    adev->doorbell_index.mec_ring2           = AMDGPU_NAVI10_DOORBELL_MEC_RING2;
    adev->doorbell_index.mec_ring3           = AMDGPU_NAVI10_DOORBELL_MEC_RING3;
    adev->doorbell_index.mec_ring4           = AMDGPU_NAVI10_DOORBELL_MEC_RING4;
    adev->doorbell_index.mec_ring5           = AMDGPU_NAVI10_DOORBELL_MEC_RING5;
    adev->doorbell_index.mec_ring6           = AMDGPU_NAVI10_DOORBELL_MEC_RING6;
    adev->doorbell_index.mec_ring7           = AMDGPU_NAVI10_DOORBELL_MEC_RING7;
    adev->doorbell_index.userqueue_start     = AMDGPU_NAVI10_DOORBELL_USERQUEUE_START;
    adev->doorbell_index.userqueue_end       = AMDGPU_NAVI10_DOORBELL_USERQUEUE_END;
    adev->doorbell_index.gfx_ring0           = AMDGPU_NAVI10_DOORBELL_GFX_RING0;
    adev->doorbell_index.gfx_ring1           = AMDGPU_NAVI10_DOORBELL_GFX_RING1;
    adev->doorbell_index.gfx_userqueue_start = AMDGPU_NAVI10_DOORBELL_GFX_USERQUEUE_START;
    adev->doorbell_index.gfx_userqueue_end   = AMDGPU_NAVI10_DOORBELL_GFX_USERQUEUE_END;
    adev->doorbell_index.mes_ring0           = AMDGPU_NAVI10_DOORBELL_MES_RING0;
    adev->doorbell_index.mes_ring1           = AMDGPU_NAVI10_DOORBELL_MES_RING1;
    adev->doorbell_index.sdma_engine[0]      = AMDGPU_NAVI10_DOORBELL_sDMA_ENGINE0;
    adev->doorbell_index.sdma_engine[1]      = AMDGPU_NAVI10_DOORBELL_sDMA_ENGINE1;
    adev->doorbell_index.ih                  = AMDGPU_NAVI10_DOORBELL_IH;
    adev->doorbell_index.vcn.vcn_ring0_1     = AMDGPU_NAVI10_DOORBELL64_VCN0_1;
    adev->doorbell_index.vcn.vcn_ring2_3     = AMDGPU_NAVI10_DOORBELL64_VCN2_3;
    adev->doorbell_index.vcn.vcn_ring4_5     = AMDGPU_NAVI10_DOORBELL64_VCN4_5;
    adev->doorbell_index.vcn.vcn_ring6_7     = AMDGPU_NAVI10_DOORBELL64_VCN6_7;
    adev->doorbell_index.vpe_ring            = AMDGPU_NAVI10_DOORBELL64_VPE;
    adev->doorbell_index.first_non_cp        = AMDGPU_NAVI10_DOORBELL64_FIRST_NON_CP;
    adev->doorbell_index.last_non_cp         = AMDGPU_NAVI10_DOORBELL64_LAST_NON_CP;
    adev->doorbell_index.max_assignment      = AMDGPU_NAVI10_DOORBELL_MAX_ASSIGNMENT << 1;
    adev->doorbell_index.sdma_doorbell_range = 20u;

    /* Populate BAR2 doorbell geometry with Vega10+ full-page MES reservation:
     * static table (0..0x320) + 1 paging page -> align 4 KiB = 8192 B (0x800 = 2048 dwords)
     * + 1 full 4 KiB MES page = 12288 B (0x3000 B); 5 MES aggregated doorbells at 2048..2056 step 2. */
    adev->doorbell.base = inv->bar2_doorbell_start;
    adev->doorbell.size = (size_t)inv->bar2_doorbell_len;
    adev->doorbell.num_kernel_doorbells =
        (inv->bar2_doorbell_len >= 0x40000000ULL) ? 0x10000000u : (u32)(inv->bar2_doorbell_len / 4ULL);
    {
        uint64_t static_bytes = ((uint64_t)adev->doorbell_index.max_assignment + 1ULL) * 4ULL;
        uint64_t mes_page_start = ((static_bytes + 4096ULL) + 4095ULL) & ~4095ULL;
        a->mes_doorbell_reserved_bytes = (uint32_t)(mes_page_start + 4096ULL); /* 12288 B */
        adev->mes.db_start_dw_offset = (u32)(mes_page_start / 4ULL);           /* 2048 dwords (0x800) */
    }

    /* Populate adapter IP block registry so amdgpu_device_ip_get_ip_block(MES/VCN) succeeds. */
    {
        static const struct amdgpu_ip_block_version *const ip_vers[] = {
            &soc21_common_ip_block,
            &g_phx_gmc_ip_ver,
            &ih_v6_0_ip_block,
            &g_phx_psp_ip_ver,
            &g_phx_smc_ip_ver,
            &gfx_v11_0_ip_block,
            &mes_v11_0_ip_block,
            &g_phx_sdma_ip_ver,
#if !defined(NAGI_PHX_RELEASE_NO_VCN)
            &vcn_v4_0_ip_block,
#endif
        };
        const int ip_count = (int)(sizeof(ip_vers) / sizeof(ip_vers[0]));
        for (int i = 0; i < ip_count; i++) {
            adev->ip_blocks[i].adev = adev;
            adev->ip_blocks[i].version = ip_vers[i];
            adev->ip_blocks[i].status.valid = true;
            adev->ip_blocks[i].status.sw = false;
            adev->ip_blocks[i].status.hw = false;
        }
        adev->num_ip_blocks = ip_count;
    }

    /* Wire PSP 13.0.4 function table (zero MMIO on create). */
    psp_v13_0_4_set_psp_funcs(&adev->psp);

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
    /* Release non-quarantined IB/fence slots (quarantined slots stay leaked safely when !gpu_halt_confirmed). */
    nagi_phx_release_ib_fence_pools(adapter, true);
    /* Release any loaded microcode handles cleanly. */
    for (int i = 0; i < AMDGPU_MAX_SDMA_INSTANCES; i++) {
        if (adapter->adev.sdma.instance[i].fw) {
            amdgpu_ucode_release(&adapter->adev.sdma.instance[i].fw);
        }
    }
    if (adapter->adev.gfx.rlc_fw) {
        nagi_phx_clear_rlc_fw_ptrs(&adapter->adev);
        amdgpu_ucode_release(&adapter->adev.gfx.rlc_fw);
    }
    if (adapter->adev.gfx.pfp_fw) {
        amdgpu_ucode_release(&adapter->adev.gfx.pfp_fw);
    }
    if (adapter->adev.gfx.me_fw) {
        amdgpu_ucode_release(&adapter->adev.gfx.me_fw);
    }
    if (adapter->adev.gfx.mec_fw) {
        amdgpu_ucode_release(&adapter->adev.gfx.mec_fw);
    }
    if (adapter->adev.psp.toc_fw) {
        amdgpu_ucode_release(&adapter->adev.psp.toc_fw);
    }
    if (adapter->adev.psp.ta_fw) {
        amdgpu_ucode_release(&adapter->adev.psp.ta_fw);
    }
    if (adapter->adev.gfx.imu_fw) {
        amdgpu_ucode_release(&adapter->adev.gfx.imu_fw);
    }
    for (int pipe = 0; pipe < AMDGPU_MAX_MES_PIPES; pipe++) {
        if (adapter->adev.mes.fw[pipe]) {
            amdgpu_ucode_release(&adapter->adev.mes.fw[pipe]);
        }
    }
    if (adapter->adev.vcn.inst[0].fw) {
        amdgpu_ucode_release(&adapter->adev.vcn.inst[0].fw);
    }
    /* Release any remaining GFX/RLC/MES/cleaner/MQD BOs and heap buffers cleanly. */
    nagi_phx_dmub_destroy(adapter);
    nagi_phx_gfx_rlc_fini(&adapter->adev);
    amdgpu_gfx_cleaner_shader_sw_fini(&adapter->adev);
    amdgpu_gfx_mqd_sw_fini(&adapter->adev, 0);
    amdgpu_mes_fini(&adapter->adev);
    if (adapter->smu_table_bo) {
        amdgpu_bo_free_kernel(&adapter->smu_table_bo,
                              &adapter->smu_table_mc_addr,
                              &adapter->smu_table_cpu_va);
    }
    adapter->smu_table_addr_programmed = false;
    /* Release any remaining tracked DMA BOs and writeback BO (respecting WB quarantine!). */
    amdgpu_irq_fini_sw(&adapter->adev);
    amdgpu_bo_fini(&adapter->adev);
    if (adapter->wb_dma_valid && adapter->ops.free_dma_bo) {
        if (adapter->wb_quarantined_mask == 0ULL || adapter->gpu_halt_confirmed) {
            adapter->ops.free_dma_bo(adapter->ops.ctx, &adapter->wb_dma);
            adapter->wb_dma_valid = false;
        }
    }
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
    uint64_t tok;
    NagiPhxAdapter *mut_a;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC || !out_status) {
        return NAGI_PHX_ERR_INVALID;
    }
    mut_a = (NagiPhxAdapter *)(uintptr_t)adapter;
    memset(out_status, 0, sizeof(*out_status));
    out_status->started = adapter->started;
    out_status->dmu_present = adapter->dmu_present;
    out_status->vcn_row_present = adapter->vcn_row_present;
    out_status->gpu_halt_confirmed = __atomic_load_n(&adapter->gpu_halt_confirmed, __ATOMIC_ACQUIRE);
    out_status->same_boot_rebind_forbidden = __atomic_load_n(&adapter->same_boot_rebind_forbidden, __ATOMIC_ACQUIRE);
    tok = mut_a->ops.lock_acquire(mut_a->ops.ctx, &mut_a->trap_lock, true);
    out_status->trapped = __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE);
    out_status->first_error = __atomic_load_n(&adapter->first_error, __ATOMIC_ACQUIRE);
    out_status->last_error = __atomic_load_n(&adapter->last_error, __ATOMIC_ACQUIRE);
    out_status->trap_count = __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE);
    nagi_phx_copy_str(out_status->last_trap_symbol, sizeof(out_status->last_trap_symbol),
                      adapter->last_trap_symbol);
    mut_a->ops.lock_release(mut_a->ops.ctx, &mut_a->trap_lock, tok, true);
    out_status->active_allocs = adapter->active_allocs;
    out_status->gfxoff_refcount = adapter->gfxoff_refcount;
    out_status->hdp_device_flushes = adapter->hdp_device_flushes;
    out_status->hdp_direct_flushes = adapter->hdp_direct_flushes;
    out_status->gart_recover_calls = adapter->gart_recover_calls;
    out_status->gart_recover_error = adapter->gart_recover_error;
    out_status->sdma_instances = (uint32_t)adapter->adev.sdma.num_instances;
    out_status->doorbell_sdma0 = adapter->adev.doorbell_index.sdma_engine[0];
    out_status->doorbell_ih = adapter->adev.doorbell_index.ih;
    out_status->doorbell_max_assignment = adapter->adev.doorbell_index.max_assignment;
    out_status->doorbell_sdma_range = adapter->adev.doorbell_index.sdma_doorbell_range;
    out_status->live_resources = __atomic_load_n(&adapter->live_resources, __ATOMIC_ACQUIRE);
    out_status->quarantined_resources = __atomic_load_n(&adapter->quarantined_resources, __ATOMIC_ACQUIRE);
    out_status->completed_releases = __atomic_load_n(&adapter->completed_releases, __ATOMIC_ACQUIRE);
    out_status->vcn_state = adapter->vcn_state;
    out_status->gfx_power_state = nagi_phx_get_power_state(adapter);
    return NAGI_PHX_OK;
}

int nagi_phx_gfx_get_config(const NagiPhxAdapter *adapter, NagiPhxGfxConfig *out_cfg)
{
    const struct amdgpu_device *adev;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC || !out_cfg) {
        return NAGI_PHX_ERR_INVALID;
    }
    adev = &adapter->adev;
    memset(out_cfg, 0, sizeof(*out_cfg));
    out_cfg->ip_discovery_version = (adev->ip_versions[GC_HWIP][0] >> 8) & 0xFFFFFFu;
    if (out_cfg->ip_discovery_version == 0u) {
        out_cfg->ip_discovery_version = 0x0B0001u;
    }
    if (adapter->inv.enable_m5_runtime && adapter->started && adev->gfx.config.gb_addr_config == 0u) {
        /* never mask live regGB_ADDR_CONFIG == 0 with a hardcoded fallback! */
        return NAGI_PHX_ERR_NOT_READY;
    }
    out_cfg->gb_addr_config = adev->gfx.config.gb_addr_config;
    out_cfg->family = adapter->chip_family;
    out_cfg->external_rev = adapter->external_rev_id;
    out_cfg->max_submitted_ibs_gfx = 16u;
    out_cfg->max_submitted_ibs_compute = 16u;
    out_cfg->mes_doorbell_reserved_bytes = adapter->mes_doorbell_reserved_bytes;
    out_cfg->vmid_mask_driver = 0x00FAu; /* VMIDs 1, 3..7 (0=GART, 2 reserved, 8..15 MES) */
    out_cfg->num_se = adev->gfx.config.max_shader_engines;
    out_cfg->num_sa_per_se = adev->gfx.config.max_sh_per_se;
    out_cfg->num_cu_per_sh = adev->gfx.config.max_cu_per_sh;
    out_cfg->num_rb = adev->gfx.config.max_backends_per_se;
    out_cfg->num_tcc = adev->gfx.config.max_texture_channel_caches;
    out_cfg->gl2c_kib = 2048u;
    out_cfg->vram_type = (uint32_t)adev->gmc.vram_type;
    out_cfg->vram_bit_width = (uint32_t)adev->gmc.vram_width;
    out_cfg->ids_flags = 0x09u;
    out_cfg->pfp_fw_version = adev->gfx.pfp_fw_version;
    out_cfg->me_fw_version = adev->gfx.me_fw_version;
    out_cfg->mec_fw_version = adev->gfx.mec_fw_version;
    out_cfg->rlc_fw_version = adev->gfx.rlc_fw_version;
    out_cfg->mes_fw_version = adev->mes.sched_version ? adev->mes.sched_version : adev->mes.fw_version[0];
    out_cfg->mes_kiq_fw_version = adev->mes.kiq_version ? adev->mes.kiq_version : adev->mes.fw_version[1];
    out_cfg->sdma_fw_version = adev->sdma.instance[0].fw_version;
    out_cfg->imu_fw_version = adev->gfx.imu_fw_version;
    if (out_cfg->imu_fw_version == 0u && adev->gfx.imu_fw && adev->gfx.imu_fw->data &&
        adev->gfx.imu_fw->size >= sizeof(struct common_firmware_header)) {
        const struct common_firmware_header *ih =
            (const struct common_firmware_header *)adev->gfx.imu_fw->data;
        out_cfg->imu_fw_version = le32_to_cpu(ih->ucode_version);
    }
    out_cfg->max_ibs_per_submit = NAGI_PHX_MAX_IBS_PER_SUBMIT;
    out_cfg->vm_num_ids_gfxhub = adev->vm_manager.id_mgr[AMDGPU_GFXHUB(0)].num_ids;
    out_cfg->vm_num_ids_mmhub = adev->vm_manager.id_mgr[AMDGPU_MMHUB0(0)].num_ids;
    out_cfg->mes_db_start_dw_offset = adev->mes.db_start_dw_offset;
    out_cfg->mes_gfx_hqd_mask = adev->mes.gfx_hqd_mask[0];
    out_cfg->mes_compute_hqd_mask = adev->mes.compute_hqd_mask[0];
    out_cfg->gfx_num_fences_mask = adev->gfx.gfx_ring[0].fence_drv.num_fences_mask;
    out_cfg->compute_num_fences_mask = adev->gfx.compute_ring[0].fence_drv.num_fences_mask;
    out_cfg->mes_num_fences_mask = adev->mes.ring[0].fence_drv.num_fences_mask;
    for (uint32_t se = 0u; se < 4u; se++) {
        for (uint32_t sa = 0u; sa < 4u; sa++) {
            out_cfg->cu_bitmap[se][sa] = adev->gfx.cu_info.bitmap[0][se][sa];
        }
    }
    out_cfg->enabled_rb_pipes_mask = adev->gfx.config.backend_enable_mask;
    out_cfg->tcc_disabled_mask = adev->gfx.config.tcc_disabled_mask;
    out_cfg->conformant_trunc_coord = adev->gfx.config.ta_cntl2_truncate_coord_mode ? 1u : 0u;
    out_cfg->smc_fw_version = adev->pm.fw_version ? adev->pm.fw_version : adapter->smu.smc_fw_version;
    out_cfg->vcn_fw_version = adev->vcn.fw_version;
    return NAGI_PHX_OK;
}

int nagi_phx_addr_free_vm_inv_eng(NagiPhxAdapter *adapter, uint32_t vmhub, uint32_t eng)
{
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC ||
        vmhub >= AMDGPU_MAX_VMHUBS || eng >= 18u) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (!bitmap_empty(adapter->adev.vmhubs_mask, AMDGPU_MAX_VMHUBS) &&
        !test_bit((long)vmhub, adapter->adev.vmhubs_mask)) {
        return NAGI_PHX_ERR_INVALID;
    }
    for (;;) {
        uint32_t cur = __atomic_load_n(&adapter->vm_inv_eng_used[vmhub], __ATOMIC_ACQUIRE);
        if ((cur & (1u << eng)) == 0u) {
            return NAGI_PHX_ERR_INVALID;
        }
        uint32_t next = cur & ~(1u << eng);
        if (__atomic_compare_exchange_n(&adapter->vm_inv_eng_used[vmhub], &cur, next,
                                        false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            return NAGI_PHX_OK;
        }
    }
}

int nagi_phx_get_journal(const NagiPhxAdapter *adapter, NagiPhxAcquireJournal *out_journal)
{
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC || !out_journal) {
        return NAGI_PHX_ERR_INVALID;
    }
    *out_journal = adapter->journal;
    out_journal->gpu_halt_confirmed = __atomic_load_n(&adapter->gpu_halt_confirmed, __ATOMIC_ACQUIRE);
    out_journal->same_boot_rebind_forbidden = __atomic_load_n(&adapter->same_boot_rebind_forbidden, __ATOMIC_ACQUIRE);
    out_journal->live_resources = __atomic_load_n(&adapter->live_resources, __ATOMIC_ACQUIRE);
    out_journal->quarantined_resources = __atomic_load_n(&adapter->quarantined_resources, __ATOMIC_ACQUIRE);
    out_journal->completed_releases = __atomic_load_n(&adapter->completed_releases, __ATOMIC_ACQUIRE);
    return NAGI_PHX_OK;
}
