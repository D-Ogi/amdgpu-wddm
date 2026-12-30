/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "phoenix_host_ops_bridge.h"

static unsigned g_checks = 0u;
static unsigned g_fails = 0u;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { \
        g_fails++; \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); \
    } \
} while (0)

/* Dummy callbacks for NagiPhxHostOps contract tests. */
static void *dummy_alloc_zero(void *ctx, size_t n) { (void)ctx; (void)n; return 0; }
static void dummy_free_mem(void *ctx, void *p) { (void)ctx; (void)p; }
static uint32_t dummy_rreg32(void *ctx, uint32_t off, uint32_t f) { (void)ctx; (void)off; (void)f; return 0u; }
static void dummy_wreg32(void *ctx, uint32_t off, uint32_t v, uint32_t f) { (void)ctx; (void)off; (void)v; (void)f; }
static uint32_t dummy_irreg32(void *ctx, uint32_t addr) { (void)ctx; (void)addr; return 0u; }
static void dummy_iwreg32(void *ctx, uint32_t addr, uint32_t v) { (void)ctx; (void)addr; (void)v; }
static uint64_t dummy_irreg64(void *ctx, uint32_t addr) { (void)ctx; (void)addr; return 0ULL; }
static void dummy_iwreg64(void *ctx, uint32_t addr, uint64_t v) { (void)ctx; (void)addr; (void)v; }
static uint32_t dummy_prreg32(void *ctx, uint32_t addr) { (void)ctx; (void)addr; return 0u; }
static void dummy_pwreg32(void *ctx, uint32_t addr, uint32_t v) { (void)ctx; (void)addr; (void)v; }
static uint32_t dummy_pprreg32(void *ctx, uint32_t addr) { (void)ctx; (void)addr; return 0u; }
static void dummy_ppwreg32(void *ctx, uint32_t addr, uint32_t v) { (void)ctx; (void)addr; (void)v; }
static void dummy_wdb32(void *ctx, uint32_t idx, uint32_t v) { (void)ctx; (void)idx; (void)v; }
static void dummy_wdb64(void *ctx, uint32_t idx, uint64_t v) { (void)ctx; (void)idx; (void)v; }
static int dummy_pci_cfg(void *ctx, int where, uint32_t *out) { (void)ctx; (void)where; if (out) *out = 0u; return 0; }
static void dummy_pci_master(void *ctx) { (void)ctx; }
static int dummy_alloc_bo(void *ctx, uint64_t s, uint32_t a, uint32_t d, NagiPhxDmaBo *o) { (void)ctx; (void)s; (void)a; (void)d; (void)o; return 0; }
static void dummy_free_bo(void *ctx, const NagiPhxDmaBo *b) { (void)ctx; (void)b; }
static int dummy_recover_gart(void *ctx, uint32_t *out) { (void)ctx; if (out) *out = 0u; return 0; }
static uint32_t dummy_irql(void *ctx) { (void)ctx; return 0u; }
static uint64_t dummy_lock_acq(void *ctx, uint32_t *w, bool irq) { (void)ctx; (void)w; (void)irq; return 0ULL; }
static void dummy_lock_rel(void *ctx, uint32_t *w, uint64_t t, bool irq) { (void)ctx; (void)w; (void)t; (void)irq; }
static uint64_t dummy_tid(void) { return 1ULL; }
static void dummy_stall(void *ctx, uint32_t us) { (void)ctx; (void)us; }
static void dummy_sleep(void *ctx, uint32_t ms) { (void)ctx; (void)ms; }
static uint64_t dummy_mono(void *ctx) { (void)ctx; return 1ULL; }
static bool dummy_sched(void *ctx, void (*fn)(void *), void *arg, uint32_t ms) { (void)ctx; (void)fn; (void)arg; (void)ms; return true; }
static bool dummy_cancel(void *ctx, void *arg) { (void)ctx; (void)arg; return true; }
static int dummy_load_fw(void *ctx, const char *n, const uint8_t **d, size_t *s) { (void)ctx; (void)n; (void)d; (void)s; return 0; }
static void dummy_rel_fw(void *ctx, const uint8_t *d) { (void)ctx; (void)d; }
static void dummy_trap(void *ctx, const char *sym, uint32_t irql, int rc) { (void)ctx; (void)sym; (void)irql; (void)rc; }

static NagiPhxHostOps make_base_ops(void)
{
    NagiPhxHostOps ops;
    memset(&ops, 0, sizeof(ops));
    ops.alloc_zero = dummy_alloc_zero;
    ops.free_mem = dummy_free_mem;
    ops.rreg32 = dummy_rreg32;
    ops.wreg32 = dummy_wreg32;
    ops.current_irql = dummy_irql;
    ops.lock_acquire = dummy_lock_acq;
    ops.lock_release = dummy_lock_rel;
    ops.current_thread_id = dummy_tid;
    return ops;
}

/* Matches real M5 runtime table (test_phoenix_m5.c): recover_gart + pciep_*
 * populated, indirect_rreg32/wreg32 intentionally NULL. */
static NagiPhxHostOps make_full_m5_ops(void)
{
    NagiPhxHostOps ops = make_base_ops();
    ops.pcie_rreg32 = dummy_prreg32;
    ops.pcie_wreg32 = dummy_pwreg32;
    ops.pciep_rreg32 = dummy_pprreg32;
    ops.pciep_wreg32 = dummy_ppwreg32;
    ops.wdoorbell32 = dummy_wdb32;
    ops.wdoorbell64 = dummy_wdb64;
    ops.pci_read_config32 = dummy_pci_cfg;
    ops.pci_set_master = dummy_pci_master;
    ops.alloc_dma_bo = dummy_alloc_bo;
    ops.free_dma_bo = dummy_free_bo;
    ops.recover_gart = dummy_recover_gart;
    ops.stall_us = dummy_stall;
    ops.sleep_ms = dummy_sleep;
    ops.monotonic_ns = dummy_mono;
    ops.schedule_work = dummy_sched;
    ops.cancel_work_sync = dummy_cancel;
    ops.load_firmware = dummy_load_fw;
    ops.release_firmware = dummy_rel_fw;
    ops.on_trap = dummy_trap;
    return ops;
}

static NagiPhxInventory make_inv(void)
{
    NagiPhxInventory inv;
    memset(&inv, 0, sizeof(inv));
    inv.vram_start = 0x0000008000000000ULL;
    inv.vram_size  = 0x00000000C0000000ULL; /* 3 GiB */
    inv.gart_start = 0x0000008100000000ULL;
    inv.gart_size  = 0x0000000020000000ULL; /* 512 MiB */
    inv.reserved_range_count = 2u;
    /* GOP at bottom of VRAM (16 MiB) + IP discovery TMR at top 64 KiB. */
    inv.reserved_ranges[0].start = inv.vram_start;
    inv.reserved_ranges[0].size  = 0x01000000ULL;
    inv.reserved_ranges[1].start = inv.vram_start + inv.vram_size - 0x10000ULL;
    inv.reserved_ranges[1].size  = 0x10000ULL;
    return inv;
}

static void test_error_mapping(void)
{
    CHECK(Bc250PhxErrorToNtStatus(NAGI_PHX_OK) == BC250_PHX_NTSTATUS_SUCCESS);
    CHECK(Bc250PhxErrorToNtStatus(NAGI_PHX_ERR_INVALID) == BC250_PHX_NTSTATUS_INVALID_PARAMETER);
    CHECK(Bc250PhxErrorToNtStatus(NAGI_PHX_ERR_NOMEM) == BC250_PHX_NTSTATUS_INSUFFICIENT_RESOURCES);
    CHECK(Bc250PhxErrorToNtStatus(NAGI_PHX_ERR_IO) == BC250_PHX_NTSTATUS_IO_DEVICE_ERROR);
    CHECK(Bc250PhxErrorToNtStatus(NAGI_PHX_ERR_NODEV) == BC250_PHX_NTSTATUS_DEVICE_REMOVED);
    CHECK(Bc250PhxErrorToNtStatus(NAGI_PHX_ERR_BUSY) == BC250_PHX_NTSTATUS_DEVICE_BUSY);
    CHECK(Bc250PhxErrorToNtStatus(NAGI_PHX_ERR_BUSY) < 0);
    CHECK(Bc250PhxErrorToNtStatus(NAGI_PHX_ERR_NOSPC) == BC250_PHX_NTSTATUS_INSUFFICIENT_RESOURCES);
    CHECK(Bc250PhxErrorToNtStatus(BC250_PHX_ERR_ETIME) == BC250_PHX_NTSTATUS_IO_TIMEOUT);
    CHECK(Bc250PhxErrorToNtStatus(NAGI_PHX_ERR_TIMEOUT) == BC250_PHX_NTSTATUS_IO_TIMEOUT);
    CHECK(Bc250PhxErrorToNtStatus(NAGI_PHX_ERR_NOTSUPP) == BC250_PHX_NTSTATUS_NOT_SUPPORTED);
    CHECK(Bc250PhxErrorToNtStatus(NAGI_PHX_ERR_OVERFLOW) == BC250_PHX_NTSTATUS_INTEGER_OVERFLOW);
    CHECK(Bc250PhxErrorToNtStatus(NAGI_PHX_ERR_IRQL) == BC250_PHX_NTSTATUS_INVALID_DEVICE_STATE);
    CHECK(Bc250PhxErrorToNtStatus(NAGI_PHX_ERR_ALLOWLIST) == BC250_PHX_NTSTATUS_ACCESS_DENIED);
    CHECK(Bc250PhxErrorToNtStatus(NAGI_PHX_ERR_NOT_READY) == BC250_PHX_NTSTATUS_DEVICE_NOT_READY);
    CHECK(Bc250PhxErrorToNtStatus(NAGI_PHX_ERR_TRAP) == BC250_PHX_NTSTATUS_INTERNAL_ERROR);
    CHECK(Bc250PhxErrorToNtStatus(NAGI_PHX_ERR_GART_LOSS) == BC250_PHX_NTSTATUS_DEVICE_DATA_ERROR);
    CHECK(Bc250PhxErrorToNtStatus(NAGI_PHX_ERR_MSI_COUNT) == BC250_PHX_NTSTATUS_DEVICE_CONFIGURATION_ERROR);

    /* Fail-closed on positive contract violations and unknown negatives. */
    CHECK(Bc250PhxErrorToNtStatus(1) == BC250_PHX_NTSTATUS_INTERNAL_ERROR);
    CHECK(Bc250PhxErrorToNtStatus(0x7FFFFFFF) == BC250_PHX_NTSTATUS_INTERNAL_ERROR);
    CHECK(Bc250PhxErrorToNtStatus(-9999) == BC250_PHX_NTSTATUS_UNSUCCESSFUL);
    CHECK(Bc250PhxErrorToNtStatus(-1) == BC250_PHX_NTSTATUS_UNSUCCESSFUL);
}

static void test_ranges_overlap_wrap(void)
{
    uint8_t buf[16];
    const void *hi = (const void *)(~(size_t)0u - 7u);
    const void *lo = (const void *)(size_t)0x1000u;

    CHECK(Bc250PhxHostRangesOverlap(buf, 8u, buf + 8u, 8u) == 0);
    CHECK(Bc250PhxHostRangesOverlap(buf, 9u, buf + 8u, 8u) == 1);
    /* Address-space wrap-around fails closed (returns 1). */
    CHECK(Bc250PhxHostRangesOverlap(hi, 16u, lo, 16u) == 1);
    CHECK(Bc250PhxHostRangesOverlap(lo, 16u, hi, 16u) == 1);
}

static void test_adapter_health(void)
{
    NagiPhxStatus st;
    NagiPhxAcquireJournal j;
    BC250_PHX_ADAPTER_HEALTH h;
    union {
        NagiPhxStatus st;
        NagiPhxAcquireJournal j;
        BC250_PHX_ADAPTER_HEALTH h;
    } overlap;

    memset(&st, 0, sizeof(st));
    memset(&j, 0, sizeof(j));
    memset(&h, 0, sizeof(h));

    /* NULL & overlap guards. */
    CHECK(Bc250PhxEvalAdapterHealth(0, 0, &h) == BC250_PHX_HOST_ERR_NULL);
    CHECK(Bc250PhxEvalAdapterHealth(&st, 0, 0) == BC250_PHX_HOST_ERR_NULL);
    memset(&overlap, 0, sizeof(overlap));
    CHECK(Bc250PhxEvalAdapterHealth(&overlap.st, 0, &overlap.h) == BC250_PHX_HOST_ERR_INVALID);
    CHECK(Bc250PhxEvalAdapterHealth(&st, &overlap.j, &overlap.h) == BC250_PHX_HOST_ERR_INVALID);

    /* Healthy started adapter in POWER_ON. */
    st.started = true;
    st.gfx_power_state = NAGI_PHX_GFX_POWER_ON;
    CHECK(Bc250PhxEvalAdapterHealth(&st, &j, &h) == BC250_PHX_HOST_OK);
    CHECK(h.Flags == BC250_PHX_HEALTH_ALLOW_FORWARD_OPS);
    CHECK(h.PrimaryStatus == BC250_PHX_NTSTATUS_SUCCESS);

    /* Recovered adapter after Mode 2 reset: monotonic trap_count > 0 with
     * trapped == false and cleared errors MUST allow forward ops! */
    st.trapped = false;
    st.trap_count = 3u;
    st.first_error = 0;
    st.last_error = 0;
    CHECK(Bc250PhxEvalAdapterHealth(&st, &j, &h) == BC250_PHX_HOST_OK);
    CHECK(h.Flags == BC250_PHX_HEALTH_ALLOW_FORWARD_OPS);
    CHECK((h.Flags & BC250_PHX_HEALTH_TRAPPED) == 0u);
    CHECK(h.PrimaryStatus == BC250_PHX_NTSTATUS_SUCCESS);

    /* GFXOFF / D3 / S0ix: not readable now != idle and != poison. */
    st.trap_count = 0u;
    st.gfx_power_state = NAGI_PHX_GFX_POWER_GFXOFF;
    CHECK(Bc250PhxEvalAdapterHealth(&st, &j, &h) == BC250_PHX_HOST_OK);
    CHECK((h.Flags & BC250_PHX_HEALTH_ALLOW_FORWARD_OPS) == 0u);
    CHECK((h.Flags & BC250_PHX_HEALTH_POWER_NOT_READABLE) != 0u);
    CHECK((h.Flags & BC250_PHX_HEALTH_POISON_ADAPTER) == 0u);
    CHECK(h.PrimaryStatus == BC250_PHX_NTSTATUS_DEVICE_NOT_READY);

    /* Actively trapped adapter blocks forward ops and reports first_error (or INTERNAL_ERROR if 0). */
    st.gfx_power_state = NAGI_PHX_GFX_POWER_ON;
    st.trapped = true;
    st.trap_count = 1u;
    CHECK(Bc250PhxEvalAdapterHealth(&st, &j, &h) == BC250_PHX_HOST_OK);
    CHECK((h.Flags & BC250_PHX_HEALTH_TRAPPED) != 0u);
    CHECK((h.Flags & BC250_PHX_HEALTH_ALLOW_FORWARD_OPS) == 0u);
    CHECK(h.PrimaryStatus == BC250_PHX_NTSTATUS_INTERNAL_ERROR);

    st.first_error = NAGI_PHX_ERR_ALLOWLIST;
    st.last_error = NAGI_PHX_ERR_IO;
    CHECK(Bc250PhxEvalAdapterHealth(&st, &j, &h) == BC250_PHX_HOST_OK);
    CHECK(h.PrimaryStatus == BC250_PHX_NTSTATUS_ACCESS_DENIED);

    /* Quarantined resources without confirmed GPU halt MUST poison adapter. */
    memset(&st, 0, sizeof(st));
    memset(&j, 0, sizeof(j));
    st.started = false;
    st.gfx_power_state = NAGI_PHX_GFX_POWER_ON;
    st.quarantined_resources = 2u;
    st.gpu_halt_confirmed = false;
    CHECK(Bc250PhxEvalAdapterHealth(&st, &j, &h) == BC250_PHX_HOST_OK);
    CHECK((h.Flags & BC250_PHX_HEALTH_QUARANTINE_ACTIVE) != 0u);
    CHECK((h.Flags & BC250_PHX_HEALTH_POISON_ADAPTER) != 0u);
    CHECK((h.Flags & BC250_PHX_HEALTH_ALLOW_FORWARD_OPS) == 0u);
    CHECK(h.PrimaryStatus == BC250_PHX_NTSTATUS_INVALID_DEVICE_STATE);

    /* Confirmed GPU halt clears poison if same_boot_rebind_forbidden is false. */
    st.gpu_halt_confirmed = true;
    j.gpu_halt_confirmed = true;
    CHECK(Bc250PhxEvalAdapterHealth(&st, &j, &h) == BC250_PHX_HOST_OK);
    CHECK((h.Flags & BC250_PHX_HEALTH_POISON_ADAPTER) == 0u);

    /* Journal alone disagreeing on gpu_halt_confirmed still poisons fail-closed. */
    j.gpu_halt_confirmed = false;
    CHECK(Bc250PhxEvalAdapterHealth(&st, &j, &h) == BC250_PHX_HOST_OK);
    CHECK((h.Flags & BC250_PHX_HEALTH_POISON_ADAPTER) != 0u);

    /* Unwind failure without confirmed halt poisons even with 0 quarantined count. */
    memset(&st, 0, sizeof(st));
    memset(&j, 0, sizeof(j));
    st.gfx_power_state = NAGI_PHX_GFX_POWER_ON;
    j.unwind_failed_mask = (1u << NAGI_PHX_STEP_SDMA);
    j.first_cleanup_error = NAGI_PHX_ERR_TIMEOUT;
    CHECK(Bc250PhxEvalAdapterHealth(&st, &j, &h) == BC250_PHX_HOST_OK);
    CHECK((h.Flags & BC250_PHX_HEALTH_UNWIND_INCOMPLETE) != 0u);
    CHECK((h.Flags & BC250_PHX_HEALTH_POISON_ADAPTER) != 0u);
    CHECK(h.PrimaryStatus == BC250_PHX_NTSTATUS_IO_TIMEOUT);

    /* Explicit same_boot_rebind_forbidden always poisons even if gpu_halt_confirmed. */
    st.gpu_halt_confirmed = true;
    j.gpu_halt_confirmed = true;
    j.unwind_failed_mask = 0u;
    j.same_boot_rebind_forbidden = true;
    CHECK(Bc250PhxEvalAdapterHealth(&st, &j, &h) == BC250_PHX_HOST_OK);
    CHECK((h.Flags & BC250_PHX_HEALTH_POISON_ADAPTER) != 0u);
}

static void test_host_ops_validate(void)
{
    NagiPhxInventory inv = make_inv();
    NagiPhxHostOps base = make_base_ops();
    NagiPhxHostOps full = make_full_m5_ops();
    NagiPhxHostOps bad;
    uint32_t miss = 0xDEADBEEFu;

    CHECK(Bc250PhxHostOpsValidate(0, &base, &miss) == BC250_PHX_HOST_ERR_NULL);
    CHECK(Bc250PhxHostOpsValidate(&inv, 0, &miss) == BC250_PHX_HOST_ERR_NULL);
    CHECK(Bc250PhxHostOpsValidate(&inv, &base, (uint32_t *)&inv) == BC250_PHX_HOST_ERR_INVALID);
    CHECK(Bc250PhxHostOpsValidate(&inv, &base, (uint32_t *)&base) == BC250_PHX_HOST_ERR_INVALID);

    /* Minimal M3 inventory accepts baseline 8 callbacks. */
    CHECK(Bc250PhxHostOpsValidate(&inv, &base, &miss) == BC250_PHX_HOST_OK);
    CHECK(miss == 0u);

    /* Each missing mandatory base callback fails closed. */
    bad = base; bad.alloc_zero = 0;
    CHECK(Bc250PhxHostOpsValidate(&inv, &bad, &miss) == BC250_PHX_HOST_ERR_MISSING_OPS);
    CHECK(miss == BC250_PHX_OP_MISS_MEM);

    bad = base; bad.wreg32 = 0;
    CHECK(Bc250PhxHostOpsValidate(&inv, &bad, &miss) == BC250_PHX_HOST_ERR_MISSING_OPS);
    CHECK(miss == BC250_PHX_OP_MISS_MMIO);

    bad = base; bad.current_irql = 0;
    CHECK(Bc250PhxHostOpsValidate(&inv, &bad, &miss) == BC250_PHX_HOST_ERR_MISSING_OPS);
    CHECK(miss == BC250_PHX_OP_MISS_IRQL);

    bad = base; bad.lock_release = 0;
    CHECK(Bc250PhxHostOpsValidate(&inv, &bad, &miss) == BC250_PHX_HOST_ERR_MISSING_OPS);
    CHECK(miss == BC250_PHX_OP_MISS_LOCK);

    bad = base; bad.current_thread_id = 0;
    CHECK(Bc250PhxHostOpsValidate(&inv, &bad, &miss) == BC250_PHX_HOST_ERR_MISSING_OPS);
    CHECK(miss == BC250_PHX_OP_MISS_TID);

    /* Asymmetric creator/teardown and register pairs fail in BOTH directions. */
    bad = base; bad.alloc_dma_bo = dummy_alloc_bo;
    CHECK(Bc250PhxHostOpsValidate(&inv, &bad, &miss) == BC250_PHX_HOST_ERR_MISSING_OPS);
    CHECK(miss == BC250_PHX_OP_MISS_DMA_BO_PAIR);

    bad = base; bad.free_dma_bo = dummy_free_bo;
    CHECK(Bc250PhxHostOpsValidate(&inv, &bad, &miss) == BC250_PHX_HOST_ERR_MISSING_OPS);
    CHECK(miss == BC250_PHX_OP_MISS_DMA_BO_PAIR);

    bad = base; bad.load_firmware = dummy_load_fw;
    CHECK(Bc250PhxHostOpsValidate(&inv, &bad, &miss) == BC250_PHX_HOST_ERR_MISSING_OPS);
    CHECK(miss == BC250_PHX_OP_MISS_FW_PAIR);

    bad = base; bad.cancel_work_sync = dummy_cancel;
    CHECK(Bc250PhxHostOpsValidate(&inv, &bad, &miss) == BC250_PHX_HOST_ERR_MISSING_OPS);
    CHECK(miss == BC250_PHX_OP_MISS_WORK_PAIR);

    bad = base; bad.indirect_rreg32 = dummy_irreg32;
    CHECK(Bc250PhxHostOpsValidate(&inv, &bad, &miss) == BC250_PHX_HOST_ERR_MISSING_OPS);
    CHECK(miss == BC250_PHX_OP_MISS_INDIRECT_PAIR);
    bad.indirect_wreg32 = dummy_iwreg32;
    CHECK(Bc250PhxHostOpsValidate(&inv, &bad, &miss) == BC250_PHX_HOST_OK);

    bad = base; bad.indirect_rreg64 = dummy_irreg64;
    CHECK(Bc250PhxHostOpsValidate(&inv, &bad, &miss) == BC250_PHX_HOST_ERR_MISSING_OPS);
    CHECK(miss == BC250_PHX_OP_MISS_INDIRECT64_PAIR);
    bad.indirect_wreg64 = dummy_iwreg64;
    CHECK(Bc250PhxHostOpsValidate(&inv, &bad, &miss) == BC250_PHX_HOST_OK);

    bad = base; bad.pcie_wreg32 = dummy_pwreg32;
    CHECK(Bc250PhxHostOpsValidate(&inv, &bad, &miss) == BC250_PHX_HOST_ERR_MISSING_OPS);
    CHECK(miss == BC250_PHX_OP_MISS_PCIE_PAIR);

    bad = base; bad.pciep_rreg32 = dummy_pprreg32;
    CHECK(Bc250PhxHostOpsValidate(&inv, &bad, &miss) == BC250_PHX_HOST_ERR_MISSING_OPS);
    CHECK(miss == BC250_PHX_OP_MISS_PCIEP_PAIR);

    /* M4 memory-proof inventory requires recover_gart (Step 3 GMC hw_init)
     * without falsely mandating indirect_rreg32 or M5-only pciep_*. */
    inv.require_m4_memory_proof = true;
    bad = full;
    bad.pciep_rreg32 = 0;
    bad.pciep_wreg32 = 0;
    CHECK(Bc250PhxHostOpsValidate(&inv, &bad, &miss) == BC250_PHX_HOST_OK);
    bad.recover_gart = 0;
    CHECK(Bc250PhxHostOpsValidate(&inv, &bad, &miss) == BC250_PHX_HOST_ERR_MISSING_OPS);
    CHECK(miss == BC250_PHX_OP_MISS_RECOVER_GART);

    /* M5 runtime inventory requires recover_gart AND pciep_rreg32/wreg32, and
     * accepts NULL indirect_rreg32/wreg32 (matching test_phoenix_m5.c). */
    inv.enable_m5_runtime = true;
    CHECK(Bc250PhxHostOpsValidate(&inv, &base, &miss) == BC250_PHX_HOST_ERR_MISSING_OPS);
    CHECK((miss & BC250_PHX_OP_MISS_DOORBELL) != 0u);
    CHECK((miss & BC250_PHX_OP_MISS_DMA_BO) != 0u);
    CHECK((miss & BC250_PHX_OP_MISS_RECOVER_GART) != 0u);
    CHECK((miss & BC250_PHX_OP_MISS_FW) != 0u);
    CHECK((miss & BC250_PHX_OP_MISS_PCI) != 0u);
    CHECK((miss & BC250_PHX_OP_MISS_TIME) != 0u);
    CHECK((miss & BC250_PHX_OP_MISS_PCIE) != 0u);
    CHECK((miss & BC250_PHX_OP_MISS_PCIEP) != 0u);
    CHECK((miss & BC250_PHX_OP_MISS_WORK) != 0u);
    CHECK((miss & BC250_PHX_OP_MISS_TRAP) != 0u);

    CHECK(Bc250PhxHostOpsValidate(&inv, &full, &miss) == BC250_PHX_HOST_OK);
    CHECK(miss == 0u);

    bad = full; bad.pciep_rreg32 = 0; bad.pciep_wreg32 = 0;
    CHECK(Bc250PhxHostOpsValidate(&inv, &bad, &miss) == BC250_PHX_HOST_ERR_MISSING_OPS);
    CHECK(miss == BC250_PHX_OP_MISS_PCIEP);

    bad = full; bad.recover_gart = 0;
    CHECK(Bc250PhxHostOpsValidate(&inv, &bad, &miss) == BC250_PHX_HOST_ERR_MISSING_OPS);
    CHECK(miss == BC250_PHX_OP_MISS_RECOVER_GART);

    bad = full; bad.on_trap = 0;
    CHECK(Bc250PhxHostOpsValidate(&inv, &bad, &miss) == BC250_PHX_HOST_ERR_MISSING_OPS);
    CHECK(miss == BC250_PHX_OP_MISS_TRAP);
}

static void test_mmio_and_doorbell_bounds(void)
{
    /* BAR5 512 KiB = 131072 dwords (indices 0..131071). */
    CHECK(Bc250PhxHostMmioBoundsValid(0ULL, 0u) == 0);
    CHECK(Bc250PhxHostMmioBoundsValid(3ULL, 0u) == 0);
    CHECK(Bc250PhxHostMmioBoundsValid(4ULL, 0u) == 1);
    CHECK(Bc250PhxHostMmioBoundsValid(4ULL, 1u) == 0);
    CHECK(Bc250PhxHostMmioBoundsValid(512ULL * 1024ULL, 131071u) == 1);
    CHECK(Bc250PhxHostMmioBoundsValid(512ULL * 1024ULL, 131072u) == 0);
    CHECK(Bc250PhxHostMmioBoundsValid(512ULL * 1024ULL, 0xFFFFFFFFu) == 0);

    /* BAR2 static doorbells (max_assignment = 0x320 dwords, bar2 = 12288 B). */
    CHECK(Bc250PhxHostDoorbell32Valid(12288ULL, 0x320u, 0u) == 1);
    CHECK(Bc250PhxHostDoorbell32Valid(12288ULL, 0x320u, 0x320u) == 1);
    CHECK(Bc250PhxHostDoorbell32Valid(12288ULL, 0x320u, 0x321u) == 0);
    CHECK(Bc250PhxHostDoorbell32Valid(3200ULL, 0x320u, 0x320u) == 0);
    CHECK(Bc250PhxHostDoorbell32Valid(3204ULL, 0x320u, 0x320u) == 1);

    /* 64-bit doorbells require even dword index + 8-byte BAR2 headroom. */
    CHECK(Bc250PhxHostDoorbell64Valid(12288ULL, 0x320u, 0x320u) == 1);
    CHECK(Bc250PhxHostDoorbell64Valid(12288ULL, 0x320u, 0x31Fu) == 0);
    CHECK(Bc250PhxHostDoorbell64Valid(3204ULL, 0x320u, 0x320u) == 0);
    CHECK(Bc250PhxHostDoorbell64Valid(3208ULL, 0x320u, 0x320u) == 1);
    CHECK(Bc250PhxHostDoorbell64Valid(7ULL, 0u, 0u) == 0);

    /* Vega10+ full-page 4 KiB MES 64-bit doorbells: start >= 0x800 (8192 B),
     * full 4 KiB page [0x800..0xBFE] must fit inside Bar2Len (>= 12288 B). */
    CHECK(Bc250PhxHostMesDoorbell64Valid(12288ULL, 0x800u, 0x800u) == 1);
    CHECK(Bc250PhxHostMesDoorbell64Valid(12288ULL, 0x800u, 0x808u) == 1);
    CHECK(Bc250PhxHostMesDoorbell64Valid(12288ULL, 0x800u, 0xBFEu) == 1);
    CHECK(Bc250PhxHostMesDoorbell64Valid(12288ULL, 0x800u, 0xBFFu) == 0); /* odd */
    CHECK(Bc250PhxHostMesDoorbell64Valid(12288ULL, 0x800u, 0xC00u) == 0); /* past 4 KiB page */
    CHECK(Bc250PhxHostMesDoorbell64Valid(12288ULL, 0x800u, 0x7FEu) == 0); /* below MES page */
    CHECK(Bc250PhxHostMesDoorbell64Valid(12288ULL, 0x400u, 0x400u) == 0); /* paging page rejected! */
    CHECK(Bc250PhxHostMesDoorbell64Valid(12288ULL, 0x802u, 0x802u) == 0); /* unaligned start */
    CHECK(Bc250PhxHostMesDoorbell64Valid(12288ULL, 0u, 0u) == 0);         /* zero start */
    CHECK(Bc250PhxHostMesDoorbell64Valid(8200ULL, 0x800u, 0x800u) == 0);  /* truncated MES page! */
    CHECK(Bc250PhxHostMesDoorbell64Valid(12284ULL, 0x800u, 0x800u) == 0); /* 4 B short of full page */
}

static void test_fw_allowlist(void)
{
    static const char *const kBase11[11] = {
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
        "dcn_3_1_4_dmcub.bin"
    };
    uint32_t i;

    for (i = 0u; i < 11u; i++) {
        CHECK(Bc250PhxHostFwNameAllowed(kBase11[i], 0) == 1);
        CHECK(Bc250PhxHostFwNameAllowed(kBase11[i], 1) == 1);
    }
    /* VCN 4.0.2 strictly gated by IncludeVcn. */
    CHECK(Bc250PhxHostFwNameAllowed("vcn_4_0_2.bin", 0) == 0);
    CHECK(Bc250PhxHostFwNameAllowed("vcn_4_0_2.bin", 1) == 1);

    /* Traversal, prefixes, case mismatches, empty, NULL, and foreign files fail closed. */
    CHECK(Bc250PhxHostFwNameAllowed(0, 1) == 0);
    CHECK(Bc250PhxHostFwNameAllowed("", 1) == 0);
    CHECK(Bc250PhxHostFwNameAllowed("amdgpu/psp_13_0_4_toc.bin", 1) == 0);
    CHECK(Bc250PhxHostFwNameAllowed("..\\psp_13_0_4_toc.bin", 1) == 0);
    CHECK(Bc250PhxHostFwNameAllowed("../psp_13_0_4_toc.bin", 1) == 0);
    CHECK(Bc250PhxHostFwNameAllowed("C:psp_13_0_4_toc.bin", 1) == 0);
    CHECK(Bc250PhxHostFwNameAllowed("PSP_13_0_4_TOC.BIN", 1) == 0);
    CHECK(Bc250PhxHostFwNameAllowed("psp_13_0_4_toc.bin ", 1) == 0);
    CHECK(Bc250PhxHostFwNameAllowed("cyan_skillfish2_me.bin", 1) == 0);
}

static void test_dma_bo_validate_and_quarantine_ledger(void)
{
    NagiPhxInventory inv = make_inv();
    BC250_PHX_HOST_BO_LEDGER ledger;
    NagiPhxDmaBo boGtt, boVram, boBad, freedBo;
    NagiPhxDmaBo batch[4];
    uint32_t action = 0u;
    uint32_t drained = 0u, remaining = 0u, freedCnt = 0u, quarNow = 0u, remLive = 0u;
    int h1 = 1, h2 = 2, h3 = 3, h4 = 4;
    static uint8_t s_vaPool[4][0x40000];
    uint32_t idx;

    memset(&boGtt, 0, sizeof(boGtt));
    boGtt.handle = &h1;
    boGtt.cpu_va = s_vaPool[0];
    boGtt.gpu_mc_addr = inv.gart_start + 0x10000ULL;
    boGtt.phys_addr = 0x0000000120001000ULL; /* 4 KiB aligned (not 64 KiB aligned!) */
    boGtt.size = 0x10000ULL;
    boGtt.in_system = true;

    memset(&boVram, 0, sizeof(boVram));
    boVram.handle = &h2;
    boVram.cpu_va = s_vaPool[1];
    boVram.gpu_mc_addr = inv.vram_start + 0x02000000ULL;
    boVram.phys_addr = 0x0000200000001000ULL; /* 48-bit VRAM PA (>= 1ULL<<44, < 1ULL<<48) */
    boVram.size = 0x40000ULL;
    boVram.in_system = false;

    /* Valid GTT (64 KiB GPU align with 4 KiB GART PA) & VRAM (48-bit PA) pass. */
    CHECK(Bc250PhxHostDmaBoValidate(&inv, 0x10000ULL, 65536u, BC250_PHX_DMA_DOMAIN_GTT, &boGtt) == BC250_PHX_HOST_OK);
    CHECK(Bc250PhxHostDmaBoValidate(&inv, 0x3F000ULL, 65536u, BC250_PHX_DMA_DOMAIN_VRAM, &boVram) == BC250_PHX_HOST_OK);

    /* Combined GTT | VRAM domain (gfx_v11_0 / mes_v11_0) passes for both placements. */
    CHECK(Bc250PhxHostDmaBoValidate(&inv, 0x10000ULL, 65536u,
          BC250_PHX_DMA_DOMAIN_GTT | BC250_PHX_DMA_DOMAIN_VRAM, &boGtt) == BC250_PHX_HOST_OK);
    CHECK(Bc250PhxHostDmaBoValidate(&inv, 0x40000ULL, 65536u,
          BC250_PHX_DMA_DOMAIN_GTT | BC250_PHX_DMA_DOMAIN_VRAM, &boVram) == BC250_PHX_HOST_OK);

    /* Validation failures: domain mismatch, alignment, PA ceilings, aperture OOB, reserved overlap. */
    CHECK(Bc250PhxHostDmaBoValidate(&inv, 0x10000ULL, 4096u, BC250_PHX_DMA_DOMAIN_VRAM, &boGtt) == BC250_PHX_HOST_ERR_INVALID);
    CHECK(Bc250PhxHostDmaBoValidate(&inv, 0x10000ULL, 4096u, BC250_PHX_DMA_DOMAIN_GTT, &boVram) == BC250_PHX_HOST_ERR_INVALID);
    CHECK(Bc250PhxHostDmaBoValidate(&inv, 0x10000ULL, 3000u, BC250_PHX_DMA_DOMAIN_GTT, &boGtt) == BC250_PHX_HOST_ERR_INVALID);
    CHECK(Bc250PhxHostDmaBoValidate(&inv, 0x10000ULL, 2048u, BC250_PHX_DMA_DOMAIN_GTT, &boGtt) == BC250_PHX_HOST_ERR_INVALID);
    CHECK(Bc250PhxHostDmaBoValidate(&inv, 0x10000ULL, 4096u, 0x8u, &boGtt) == BC250_PHX_HOST_ERR_INVALID);

    boBad = boGtt; boBad.phys_addr = BC250_PHX_DMA_PA_LIMIT - 0x1000ULL; /* crosses 44-bit limit */
    CHECK(Bc250PhxHostDmaBoValidate(&inv, 0x10000ULL, 4096u, BC250_PHX_DMA_DOMAIN_GTT, &boBad) == BC250_PHX_HOST_ERR_INVALID);

    boBad = boVram; boBad.phys_addr = BC250_PHX_VRAM_PA_LIMIT - 0x1000ULL; /* crosses 48-bit VRAM limit */
    CHECK(Bc250PhxHostDmaBoValidate(&inv, 0x40000ULL, 4096u, BC250_PHX_DMA_DOMAIN_VRAM, &boBad) == BC250_PHX_HOST_ERR_INVALID);

    boBad = boGtt; boBad.gpu_mc_addr = inv.gart_start + inv.gart_size - 0x1000ULL;
    CHECK(Bc250PhxHostDmaBoValidate(&inv, 0x10000ULL, 4096u, BC250_PHX_DMA_DOMAIN_GTT, &boBad) == BC250_PHX_HOST_ERR_INVALID);

    /* GOP reserved range overlap (bottom 16 MiB) -> CONFLICT. */
    boBad = boVram; boBad.gpu_mc_addr = inv.vram_start + 0x00FF0000ULL;
    CHECK(Bc250PhxHostDmaBoValidate(&inv, 0x10000ULL, 4096u, BC250_PHX_DMA_DOMAIN_VRAM, &boBad) == BC250_PHX_HOST_ERR_CONFLICT);

    /* Top 64 KiB IP discovery TMR overlap -> CONFLICT. */
    boBad = boVram; boBad.gpu_mc_addr = inv.vram_start + inv.vram_size - 0x10000ULL; boBad.size = 0x10000ULL;
    CHECK(Bc250PhxHostDmaBoValidate(&inv, 0x10000ULL, 4096u, BC250_PHX_DMA_DOMAIN_VRAM, &boBad) == BC250_PHX_HOST_ERR_CONFLICT);

    /* Corrupt zero-size reserved range fails closed. */
    {
        NagiPhxInventory badInv = inv;
        badInv.reserved_ranges[0].size = 0ULL;
        CHECK(Bc250PhxHostDmaBoValidate(&badInv, 0x10000ULL, 4096u, BC250_PHX_DMA_DOMAIN_VRAM, &boVram) == BC250_PHX_HOST_ERR_INVALID);
    }

    /* Ledger tracking, duplicate/overlap rejection (handle, GPU MC, PA, CPU VA). */
    Bc250PhxHostBoLedgerInit(&ledger);
    CHECK(Bc250PhxHostBoLedgerTrackAlloc(&ledger, &inv, 0x10000ULL, 4096u, BC250_PHX_DMA_DOMAIN_GTT, &boGtt) == BC250_PHX_HOST_OK);
    CHECK(Bc250PhxHostBoLedgerTrackAlloc(&ledger, &inv, 0x40000ULL, 4096u, BC250_PHX_DMA_DOMAIN_VRAM, &boVram) == BC250_PHX_HOST_OK);
    CHECK(ledger.LiveCount == 2u && ledger.QuarantinedCount == 0u);

    /* Duplicate handle rejected. */
    boBad = boGtt; boBad.cpu_va = s_vaPool[2]; boBad.gpu_mc_addr += 0x20000ULL; boBad.phys_addr += 0x20000ULL;
    CHECK(Bc250PhxHostBoLedgerTrackAlloc(&ledger, &inv, 0x10000ULL, 4096u, BC250_PHX_DMA_DOMAIN_GTT, &boBad) == BC250_PHX_HOST_ERR_CONFLICT);

    /* Overlapping GPU MC range rejected. */
    boBad = boGtt; boBad.handle = &h3; boBad.cpu_va = s_vaPool[2]; boBad.gpu_mc_addr += 0x8000ULL; boBad.phys_addr += 0x20000ULL;
    CHECK(Bc250PhxHostBoLedgerTrackAlloc(&ledger, &inv, 0x10000ULL, 4096u, BC250_PHX_DMA_DOMAIN_GTT, &boBad) == BC250_PHX_HOST_ERR_CONFLICT);

    /* Overlapping system PA rejected. */
    boBad = boGtt; boBad.handle = &h3; boBad.cpu_va = s_vaPool[2]; boBad.gpu_mc_addr += 0x20000ULL; boBad.phys_addr += 0x8000ULL;
    CHECK(Bc250PhxHostBoLedgerTrackAlloc(&ledger, &inv, 0x10000ULL, 4096u, BC250_PHX_DMA_DOMAIN_GTT, &boBad) == BC250_PHX_HOST_ERR_CONFLICT);

    /* Overlapping CPU VA rejected. */
    boBad = boGtt; boBad.handle = &h3; boBad.cpu_va = s_vaPool[0] + 0x1000; boBad.gpu_mc_addr += 0x20000ULL; boBad.phys_addr += 0x20000ULL;
    CHECK(Bc250PhxHostBoLedgerTrackAlloc(&ledger, &inv, 0x10000ULL, 4096u, BC250_PHX_DMA_DOMAIN_GTT, &boBad) == BC250_PHX_HOST_ERR_CONFLICT);

    /* Normal free (quarantine disarmed) frees immediately. */
    memset(&freedBo, 0, sizeof(freedBo));
    CHECK(Bc250PhxHostBoLedgerRequestFree(&ledger, &h1, &freedBo, &action) == BC250_PHX_HOST_OK);
    CHECK(action == BC250_PHX_BO_ACTION_FREE_NOW);
    CHECK(freedBo.handle == &h1);
    CHECK(ledger.LiveCount == 1u && ledger.TotalFreed == 1u);

    /* Double-free rejected fail-closed AND zeroes OutBoToFree! */
    CHECK(Bc250PhxHostBoLedgerRequestFree(&ledger, &h1, &freedBo, &action) == BC250_PHX_HOST_ERR_NOT_FOUND);
    CHECK(action == BC250_PHX_BO_ACTION_NONE);
    CHECK(freedBo.handle == 0 && freedBo.cpu_va == 0);

    /* Re-allocate two GTT BOs, arm quarantine, and verify free quarantines and zeroes OutBoToFree. */
    CHECK(Bc250PhxHostBoLedgerTrackAlloc(&ledger, &inv, 0x10000ULL, 4096u, BC250_PHX_DMA_DOMAIN_GTT, &boGtt) == BC250_PHX_HOST_OK);
    boBad = boGtt; boBad.handle = &h3; boBad.cpu_va = s_vaPool[2]; boBad.gpu_mc_addr += 0x40000ULL; boBad.phys_addr += 0x40000ULL;
    CHECK(Bc250PhxHostBoLedgerTrackAlloc(&ledger, &inv, 0x10000ULL, 4096u, BC250_PHX_DMA_DOMAIN_GTT, &boBad) == BC250_PHX_HOST_OK);
    CHECK(ledger.LiveCount == 3u);

    CHECK(Bc250PhxHostBoLedgerSetQuarantine(&ledger, 1) == BC250_PHX_HOST_OK);
    freedBo.handle = &h4; /* sentinel to prove upfront zeroing */
    CHECK(Bc250PhxHostBoLedgerRequestFree(&ledger, &h1, &freedBo, &action) == BC250_PHX_HOST_OK);
    CHECK(action == BC250_PHX_BO_ACTION_QUARANTINED);
    CHECK(freedBo.handle == 0);
    CHECK(ledger.LiveCount == 2u && ledger.QuarantinedCount == 1u);

    /* Premature disarm while unhalted quarantined BOs exist MUST fail closed! */
    CHECK(Bc250PhxHostBoLedgerSetQuarantine(&ledger, 0) == BC250_PHX_HOST_ERR_NOT_HALTED);
    CHECK(ledger.QuarantineMode == 1u);

    /* Requesting free again on quarantined handle fails closed with ALREADY_QUARANTED. */
    CHECK(Bc250PhxHostBoLedgerRequestFree(&ledger, &h1, &freedBo, &action) == BC250_PHX_HOST_ERR_ALREADY_QUARANTED);

    /* Reusing quarantined BO's GPU MC OR CPU VA MUST fail closed! */
    {
        NagiPhxDmaBo reuse = boGtt;
        reuse.handle = &h4;
        reuse.cpu_va = s_vaPool[3];
        reuse.phys_addr += 0x80000ULL;
        CHECK(Bc250PhxHostBoLedgerTrackAlloc(&ledger, &inv, 0x10000ULL, 4096u, BC250_PHX_DMA_DOMAIN_GTT, &reuse) == BC250_PHX_HOST_ERR_CONFLICT);

        reuse = boGtt;
        reuse.handle = &h4;
        reuse.gpu_mc_addr += 0x80000ULL;
        reuse.phys_addr += 0x80000ULL;
        /* cpu_va still s_vaPool[0] (quarantined!) */
        CHECK(Bc250PhxHostBoLedgerTrackAlloc(&ledger, &inv, 0x10000ULL, 4096u, BC250_PHX_DMA_DOMAIN_GTT, &reuse) == BC250_PHX_HOST_ERR_CONFLICT);
    }

    /* ReleaseAll while quarantined moves all remaining LIVE BOs to QUARANTINED (zero freed!). */
    CHECK(Bc250PhxHostBoLedgerReleaseAll(&ledger, batch, 4u, &freedCnt, &quarNow, &remLive) == BC250_PHX_HOST_OK);
    CHECK(freedCnt == 0u && quarNow == 2u && remLive == 0u);
    CHECK(ledger.LiveCount == 0u && ledger.QuarantinedCount == 3u);

    /* DrainQuarantined MUST refuse while GpuHaltConfirmed == 0! */
    CHECK(Bc250PhxHostBoLedgerDrainQuarantined(&ledger, batch, 4u, &drained, &remaining) == BC250_PHX_HOST_ERR_NOT_HALTED);
    CHECK(drained == 0u && remaining == 3u);

    /* Confirm GPU halt -> bounded batch drain works cleanly (2 + 1). */
    CHECK(Bc250PhxHostBoLedgerConfirmGpuHalt(&ledger) == BC250_PHX_HOST_OK);
    CHECK(Bc250PhxHostBoLedgerDrainQuarantined(&ledger, batch, 2u, &drained, &remaining) == BC250_PHX_HOST_OK);
    CHECK(drained == 2u && remaining == 1u);
    CHECK(Bc250PhxHostBoLedgerDrainQuarantined(&ledger, batch, 2u, &drained, &remaining) == BC250_PHX_HOST_OK);
    CHECK(drained == 1u && remaining == 0u);
    CHECK(ledger.QuarantinedCount == 0u && ledger.TotalFreed == 4u);

    /* Tracking a new LIVE BO clears stale GpuHaltConfirmed from prior epoch! */
    CHECK(ledger.GpuHaltConfirmed == 1u);
    CHECK(Bc250PhxHostBoLedgerTrackAlloc(&ledger, &inv, 0x10000ULL, 4096u, BC250_PHX_DMA_DOMAIN_GTT, &boGtt) == BC250_PHX_HOST_OK);
    CHECK(ledger.GpuHaltConfirmed == 0u);

    /* Arm quarantine, free -> quarantined, confirm halt -> drain. */
    CHECK(Bc250PhxHostBoLedgerSetQuarantine(&ledger, 1) == BC250_PHX_HOST_OK);
    CHECK(Bc250PhxHostBoLedgerRequestFree(&ledger, &h1, &freedBo, &action) == BC250_PHX_HOST_OK);
    CHECK(action == BC250_PHX_BO_ACTION_QUARANTINED);
    CHECK(Bc250PhxHostBoLedgerDrainQuarantined(&ledger, batch, 4u, &drained, &remaining) == BC250_PHX_HOST_ERR_NOT_HALTED);
    CHECK(Bc250PhxHostBoLedgerConfirmGpuHalt(&ledger) == BC250_PHX_HOST_OK);
    CHECK(Bc250PhxHostBoLedgerDrainQuarantined(&ledger, batch, 4u, &drained, &remaining) == BC250_PHX_HOST_OK);
    CHECK(drained == 1u && remaining == 0u);

    /* Normal ReleaseAll batch loop (2 + 1). */
    CHECK(Bc250PhxHostBoLedgerTrackAlloc(&ledger, &inv, 0x10000ULL, 4096u, BC250_PHX_DMA_DOMAIN_GTT, &boGtt) == BC250_PHX_HOST_OK);
    CHECK(Bc250PhxHostBoLedgerTrackAlloc(&ledger, &inv, 0x40000ULL, 4096u, BC250_PHX_DMA_DOMAIN_VRAM, &boVram) == BC250_PHX_HOST_OK);
    CHECK(Bc250PhxHostBoLedgerTrackAlloc(&ledger, &inv, 0x10000ULL, 4096u, BC250_PHX_DMA_DOMAIN_GTT, &boBad) == BC250_PHX_HOST_OK);
    CHECK(Bc250PhxHostBoLedgerReleaseAll(&ledger, batch, 2u, &freedCnt, &quarNow, &remLive) == BC250_PHX_HOST_OK);
    CHECK(freedCnt == 2u && quarNow == 0u && remLive == 1u);
    CHECK(Bc250PhxHostBoLedgerReleaseAll(&ledger, batch, 2u, &freedCnt, &quarNow, &remLive) == BC250_PHX_HOST_OK);
    CHECK(freedCnt == 1u && quarNow == 0u && remLive == 0u);

    /* Capacity test: fill all 96 slots (> 81 concurrent nagi_phoenix.lib BOs), 97th -> ERR_FULL. */
    {
        static uint8_t s_capVa[BC250_PHX_HOST_MAX_BOS + 1u][4096];
        static int s_capHandles[BC250_PHX_HOST_MAX_BOS + 1u];
        CHECK(BC250_PHX_HOST_MAX_BOS >= 81u);
        for (idx = 0u; idx < BC250_PHX_HOST_MAX_BOS; idx++) {
            NagiPhxDmaBo b;
            memset(&b, 0, sizeof(b));
            s_capHandles[idx] = (int)(idx + 1u);
            b.handle = &s_capHandles[idx];
            b.cpu_va = s_capVa[idx];
            b.gpu_mc_addr = inv.gart_start + ((uint64_t)idx * 4096ULL);
            b.phys_addr = 0x0000000200000000ULL + ((uint64_t)idx * 4096ULL);
            b.size = 4096ULL;
            b.in_system = true;
            CHECK(Bc250PhxHostBoLedgerTrackAlloc(&ledger, &inv, 4096ULL, 4096u, BC250_PHX_DMA_DOMAIN_GTT, &b) == BC250_PHX_HOST_OK);
        }
        {
            NagiPhxDmaBo extra;
            memset(&extra, 0, sizeof(extra));
            s_capHandles[BC250_PHX_HOST_MAX_BOS] = 999;
            extra.handle = &s_capHandles[BC250_PHX_HOST_MAX_BOS];
            extra.cpu_va = s_capVa[BC250_PHX_HOST_MAX_BOS];
            extra.gpu_mc_addr = inv.gart_start + ((uint64_t)BC250_PHX_HOST_MAX_BOS * 4096ULL);
            extra.phys_addr = 0x0000000200000000ULL + ((uint64_t)BC250_PHX_HOST_MAX_BOS * 4096ULL);
            extra.size = 4096ULL;
            extra.in_system = true;
            CHECK(Bc250PhxHostBoLedgerTrackAlloc(&ledger, &inv, 4096ULL, 4096u, BC250_PHX_DMA_DOMAIN_GTT, &extra) == BC250_PHX_HOST_ERR_FULL);
        }
    }

    /* Overlap guards on ledger APIs. */
    CHECK(Bc250PhxHostBoLedgerDrainQuarantined(&ledger, (NagiPhxDmaBo *)&ledger, 1u, &drained, &remaining) == BC250_PHX_HOST_ERR_INVALID);
    CHECK(Bc250PhxHostBoLedgerDrainQuarantined(&ledger, batch, 1u, &drained, &drained) == BC250_PHX_HOST_ERR_INVALID);
    CHECK(Bc250PhxHostBoLedgerReleaseAll(&ledger, (NagiPhxDmaBo *)&ledger, 1u, &freedCnt, &quarNow, &remLive) == BC250_PHX_HOST_ERR_INVALID);
    CHECK(Bc250PhxHostBoLedgerReleaseAll(&ledger, batch, 1u, &freedCnt, &freedCnt, &remLive) == BC250_PHX_HOST_ERR_INVALID);
}

static void test_bar5_and_smn_allowlists(void)
{
    NagiPhxInventory mockInv;
    NagiPhxInventory legionInv;
    NagiPhxInventory zeroB5Inv;
    const uint64_t bar5Mock = 0x100000ULL;    /* 1 MiB (0x40000 dwords) */
    const uint64_t bar5Legion = 0x80000ULL;   /* 512 KiB (0x20000 dwords) */

    /* 1. Mock inventory with NBIF.bases[5] = 0x28000 inside 1 MiB BAR5. */
    memset(&mockInv, 0, sizeof(mockInv));
    mockInv.rmmio_remap_offset = 0x4000ULL; /* dword 0x1000 */
    mockInv.ip_row_count = 5u;

    mockInv.ip_rows[0].hw_id = NAGI_PHX_HWID_NBIF;
    mockInv.ip_rows[0].harvest = (uint8_t)NAGI_PHX_HARVEST_PRESENT;
    mockInv.ip_rows[0].base_count = 6u;
    mockInv.ip_rows[0].bases[0] = 0x00000000u;
    mockInv.ip_rows[0].bases[1] = 0x00000014u;
    mockInv.ip_rows[0].bases[2] = 0x00000D20u;
    mockInv.ip_rows[0].bases[3] = 0x00010400u;
    mockInv.ip_rows[0].bases[4] = 0x00024180u;
    mockInv.ip_rows[0].bases[5] = 0x00028000u;

    mockInv.ip_rows[1].hw_id = NAGI_PHX_HWID_DMU;
    mockInv.ip_rows[1].harvest = (uint8_t)NAGI_PHX_HARVEST_PRESENT;
    mockInv.ip_rows[1].base_count = 5u;
    mockInv.ip_rows[1].bases[0] = 0x00000012u;
    mockInv.ip_rows[1].bases[1] = 0x000000C0u;
    mockInv.ip_rows[1].bases[2] = 0x000034C0u;
    mockInv.ip_rows[1].bases[3] = 0x00009000u;
    mockInv.ip_rows[1].bases[4] = 0x0002403Cu;

    mockInv.ip_rows[2].hw_id = NAGI_PHX_HWID_VCN;
    mockInv.ip_rows[2].harvest = (uint8_t)NAGI_PHX_HARVEST_PRESENT;
    mockInv.ip_rows[2].base_count = 2u;
    mockInv.ip_rows[2].bases[0] = 0x00007800u;
    mockInv.ip_rows[2].bases[1] = 0x00007E00u;

    mockInv.ip_rows[3].hw_id = NAGI_PHX_HWID_GC;
    mockInv.ip_rows[3].harvest = (uint8_t)NAGI_PHX_HARVEST_PRESENT;
    mockInv.ip_rows[3].base_count = 2u;
    mockInv.ip_rows[3].bases[0] = 0x00001260u;
    mockInv.ip_rows[3].bases[1] = 0x0000A000u;

    mockInv.ip_rows[4].hw_id = NAGI_PHX_HWID_MP0;
    mockInv.ip_rows[4].harvest = (uint8_t)NAGI_PHX_HARVEST_PRESENT;
    mockInv.ip_rows[4].base_count = 2u;
    mockInv.ip_rows[4].bases[0] = 0x00015000u;
    mockInv.ip_rows[4].bases[1] = 0x00E00000u; /* High-SMN segment */

    /* NULL / OOB fail closed. */
    CHECK(Bc250PhxHostAllowBar5Offset(0, bar5Mock, 0x34C0u, 0x14u, 0) == 0);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, 0ULL, 0x34C0u, 0x14u, 0) == 0);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x40000u, 0) == 0);

    /* H1: NBIF seg1 span is 0x80u: +0x7F accepted (read & write), +0x80 rejected. */
    CHECK(Bc250PhxHostBar5SegmentSpan(NAGI_PHX_HWID_NBIF, 1u, 0) == 0x80u);
    CHECK(Bc250PhxHostBar5SegmentSpan(NAGI_PHX_HWID_NBIF, 1u, 1) == 0x80u);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x14u + 0x7Fu, 0) == 1);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x14u + 0x7Fu, 1) == 1);
    /* Offset 0x14 + 0x80 = 0x94 is outside NBIF seg1 (0x14..0x93) and outside DMU seg1 (0xC0..).
     * Verify write is rejected (and read is rejected because DMU seg0 is 0x12..0x2011; check on
     * an inventory without DMU seg0 to prove NBIF seg1 strictly ends at +0x7F for reads too). */
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x14u + 0x80u, 1) == 0);
    {
        NagiPhxInventory nbifOnly;
        memset(&nbifOnly, 0, sizeof(nbifOnly));
        nbifOnly.ip_row_count = 1u;
        nbifOnly.ip_rows[0] = mockInv.ip_rows[0];
        CHECK(Bc250PhxHostAllowBar5Offset(&nbifOnly, bar5Mock, 0u, 0x14u + 0x7Fu, 0) == 1);
        CHECK(Bc250PhxHostAllowBar5Offset(&nbifOnly, bar5Mock, 0u, 0x14u + 0x80u, 0) == 0);
        CHECK(Bc250PhxHostAllowBar5Offset(&nbifOnly, bar5Mock, 0u, 0x14u + 0x80u, 1) == 0);
    }

    /* C1: NBIF seg5 BIF_BX1 sub-window [base5 + 0x8E00, base5 + 0x8F00) accepted while
     * gap [base5 + 0x1000, base5 + 0x8DFF] and [base5 + 0x8F00..] are rejected! */
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x28000u + 0x0FFFu, 1) == 1);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x28000u + 0x1000u, 0) == 0);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x28000u + 0x1000u, 1) == 0);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x28000u + 0x8DFFu, 0) == 0);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x28000u + 0x8DFFu, 1) == 0);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x28000u + 0x8E00u, 1) == 1);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x28000u + 0x8E11u, 0) == 1);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x28000u + 0x8E11u, 1) == 1);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x28000u + 0x8E12u, 1) == 1);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x28000u + 0x8E20u, 0) == 1);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x28000u + 0x8E20u, 1) == 1);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x28000u + 0x8EFFu, 1) == 1);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x28000u + 0x8F00u, 0) == 0);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x28000u + 0x8F00u, 1) == 0);

    /* Remapped HDP flush window [0x1000, 0x1002) allowed for read & write; +2 denied. */
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x1000u, 1) == 1);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x1001u, 1) == 1);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x1002u, 1) == 0);

    /* DMU seg2/seg3 and VCN writes rejected while reads allowed. */
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x34C0u, 0) == 1);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x34C0u, 1) == 0);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x34C0u + 0x0AFFu, 1) == 0);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x9000u, 0) == 1);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x9000u, 1) == 0);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x7800u, 0) == 1);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x7800u, 1) == 0);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x7E00u + 0x5FFu, 0) == 1);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x7E00u + 0x5FFu, 1) == 0);

    /* When enable_vcn == true, VCN BAR5 RW span expands to 0x800u per PRESENT segment;
     * +0x7FFu allowed (read & write), +0x800u rejected. DMU writes remain unconditionally denied. */
    {
        NagiPhxInventory vcnOn = mockInv;
        vcnOn.enable_vcn = true;
        CHECK(Bc250PhxHostAllowBar5Offset(&vcnOn, bar5Mock, 0x34C0u, 0x7800u, 0) == 1);
        CHECK(Bc250PhxHostAllowBar5Offset(&vcnOn, bar5Mock, 0x34C0u, 0x7800u, 1) == 1);
        CHECK(Bc250PhxHostAllowBar5Offset(&vcnOn, bar5Mock, 0x34C0u, 0x7800u + 0x5FFu, 1) == 1);
        CHECK(Bc250PhxHostAllowBar5Offset(&vcnOn, bar5Mock, 0x34C0u, 0x7E00u + 0x7FFu, 0) == 1);
        CHECK(Bc250PhxHostAllowBar5Offset(&vcnOn, bar5Mock, 0x34C0u, 0x7E00u + 0x7FFu, 1) == 1);
        CHECK(Bc250PhxHostAllowBar5Offset(&vcnOn, bar5Mock, 0x34C0u, 0x7E00u + 0x800u, 0) == 0);
        CHECK(Bc250PhxHostAllowBar5Offset(&vcnOn, bar5Mock, 0x34C0u, 0x7E00u + 0x800u, 1) == 0);
        CHECK(Bc250PhxHostAllowBar5Offset(&vcnOn, bar5Mock, 0x34C0u, 0x34C0u, 1) == 0);
    }

    /* Unowned BAR5 space rejected for both read and write. */
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x38000u, 0) == 0);
    CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x38000u, 1) == 0);

    /* SMN allowlist on mockInv: NBIF seg3 doorbell ranges (byte-addressed <<2 and RSMU dword). */
    CHECK(Bc250PhxHostAllowSmnAddr(0, (0x10400u + 0x4F0AF2u) << 2, 0) == 0);
    CHECK(Bc250PhxHostAllowSmnAddr(&mockInv, 0u, 0) == 0);
    CHECK(Bc250PhxHostAllowSmnAddr(&mockInv, 0u, 1) == 0);
    CHECK(Bc250PhxHostAllowSmnAddr(&mockInv, ((0x10400u + 0x4F0AF2u) << 2) + 1u, 0) == 0); /* unaligned */
    CHECK(Bc250PhxHostAllowSmnAddr(&mockInv, (0x10400u + 0x4F0AF2u) << 2, 0) == 1);
    CHECK(Bc250PhxHostAllowSmnAddr(&mockInv, (0x10400u + 0x4F0AF3u) << 2, 0) == 1);
    CHECK(Bc250PhxHostAllowSmnAddr(&mockInv, (0x10400u + 0x4F0AFBu) << 2, 0) == 1);
    CHECK(Bc250PhxHostAllowSmnAddr(&mockInv, 0x10400u + 0x4F0AF2u, 1) == 1);
    CHECK(Bc250PhxHostAllowSmnAddr(&mockInv, 0x10400u + 0x4F0AF3u, 1) == 1);
    CHECK(Bc250PhxHostAllowSmnAddr(&mockInv, 0x10400u + 0x4F0AFBu, 1) == 1);
    CHECK(Bc250PhxHostAllowSmnAddr(&mockInv, 0x10400u + 0x4F09FFu, 1) == 0);
    CHECK(Bc250PhxHostAllowSmnAddr(&mockInv, 0x10400u + 0x4F0C00u, 1) == 0);

    /* High-SMN segment (>= 0x100000) admitted within +0x40000, rejected past +0x40000. */
    CHECK(Bc250PhxHostAllowSmnAddr(&mockInv, 0x00E00010u << 2, 0) == 1);
    CHECK(Bc250PhxHostAllowSmnAddr(&mockInv, (0x00E00000u + 0x3FFFFu) << 2, 0) == 1);
    CHECK(Bc250PhxHostAllowSmnAddr(&mockInv, (0x00E00000u + 0x40000u) << 2, 0) == 0);

    /* 2. Real Legion Go 512 KiB BAR5 layout with NBIF.bases[5] = 0x4040000 (SMN-only). */
    legionInv = mockInv;
    legionInv.ip_rows[0].bases[5] = 0x04040000u;

    /* BAR5 skips bases[5] = 0x4040000 (>= 512 KiB), while SMN admits BIF_BX1, STRAP4, BIF0_PCIE. */
    CHECK(Bc250PhxHostAllowBar5Offset(&legionInv, bar5Legion, 0x34C0u, 0x14u + 0x7Fu, 1) == 1);
    CHECK(Bc250PhxHostAllowBar5Offset(&legionInv, bar5Legion, 0x34C0u, 0x04040000u + 0x8E20u, 0) == 0);
    CHECK(Bc250PhxHostAllowSmnAddr(&legionInv, (0x04040000u + 0x8E11u) << 2, 0) == 1);
    CHECK(Bc250PhxHostAllowSmnAddr(&legionInv, (0x04040000u + 0x8E12u) << 2, 0) == 1);
    CHECK(Bc250PhxHostAllowSmnAddr(&legionInv, (0x04040000u + 0x8E20u) << 2, 0) == 1);
    CHECK(Bc250PhxHostAllowSmnAddr(&legionInv, (0x04040000u + 0xD284u) << 2, 0) == 1);
    CHECK(Bc250PhxHostAllowSmnAddr(&legionInv, (0x04040000u + 0x4201C6u) << 2, 0) == 1);
    CHECK(Bc250PhxHostAllowSmnAddr(&legionInv, (0x04040000u + 0x1000u) << 2, 0) == 0);
    CHECK(Bc250PhxHostAllowSmnAddr(&legionInv, (0x04040000u + 0x8DFFu) << 2, 0) == 0);
    CHECK(Bc250PhxHostAllowSmnAddr(&legionInv, (0x04040000u + 0x8F00u) << 2, 0) == 0);
    CHECK(Bc250PhxHostAllowSmnAddr(&legionInv, (0x04040000u + 0xD1FFu) << 2, 0) == 0);
    CHECK(Bc250PhxHostAllowSmnAddr(&legionInv, (0x04040000u + 0xD300u) << 2, 0) == 0);
    CHECK(Bc250PhxHostAllowSmnAddr(&legionInv, (0x04040000u + 0x420300u) << 2, 0) == 0);
    CHECK(Bc250PhxHostAllowSmnAddr(&legionInv, 0x09000000u << 2, 0) == 0);

    /* 3. NBIF.bases[5] == 0: SMN 0x8E20, 0xD284, 0x4201C6 accepted while 0x1000 rejected;
     * BAR5 BIF_BX1 [0x8E00, 0x8F00) accepted while 0x8DFF rejected. */
    zeroB5Inv = mockInv;
    zeroB5Inv.ip_rows[0].bases[5] = 0u;
    CHECK(Bc250PhxHostAllowSmnAddr(&zeroB5Inv, 0x8E11u << 2, 0) == 1);
    CHECK(Bc250PhxHostAllowSmnAddr(&zeroB5Inv, 0x8E20u << 2, 0) == 1);
    CHECK(Bc250PhxHostAllowSmnAddr(&zeroB5Inv, 0xD284u << 2, 0) == 1);
    CHECK(Bc250PhxHostAllowSmnAddr(&zeroB5Inv, 0x4201C6u << 2, 0) == 1);
    CHECK(Bc250PhxHostAllowSmnAddr(&zeroB5Inv, 0x1000u << 2, 0) == 0);
    CHECK(Bc250PhxHostAllowSmnAddr(&zeroB5Inv, 0x8E20u, 1) == 1);
    CHECK(Bc250PhxHostAllowSmnAddr(&zeroB5Inv, 0x1000u, 1) == 0);
    CHECK(Bc250PhxHostAllowBar5Offset(&zeroB5Inv, bar5Legion, 0x34C0u, 0x8E20u, 1) == 1);
    CHECK(Bc250PhxHostAllowBar5Offset(&zeroB5Inv, bar5Legion, 0x34C0u, 0x8DFFu, 1) == 0);

    /* Harvested NBIF row must NOT admit BAR5 or SMN. */
    zeroB5Inv.ip_rows[0].harvest = (uint8_t)NAGI_PHX_HARVEST_HARVESTED;
    CHECK(Bc250PhxHostAllowBar5Offset(&zeroB5Inv, bar5Legion, 0x34C0u, 0x8E20u, 1) == 0);
    CHECK(Bc250PhxHostAllowSmnAddr(&zeroB5Inv, 0x8E20u << 2, 0) == 0);
    CHECK(Bc250PhxHostAllowSmnAddr(&zeroB5Inv, 0x10400u + 0x4F0AFBu, 1) == 0);

    /* 4. Exact DMUB seg2 RW/RO allow-list and MMHUBBUB_SOFT_RESET bit-8 guard. */
    {
        static const uint32_t kDmubRw[] = {
            0x0198u, 0x0199u, 0x01A2u,
            0x01A8u, 0x01A9u, 0x01AAu, 0x01ABu,
            0x01B0u, 0x01B1u, 0x01B2u, 0x01B3u,
            0x01BBu, 0x01BCu, 0x01BDu, 0x01BEu, 0x01BFu, 0x01C0u, 0x01C1u, 0x01C2u,
            0x01D4u, 0x01D5u, 0x01D6u, 0x01D7u, 0x01D8u, 0x01D9u,
            0x01DAu, 0x01DBu, 0x01DCu, 0x01DDu, 0x01DEu, 0x01DFu,
            0x01E3u, 0x01EAu, 0x01F1u, 0x01F2u,
            0x01F6u, 0x01F8u, 0x0200u, 0x0342u
        };
        static const uint32_t kDmubRo[] = {
            0x00CAu, 0x01E4u, 0x01F9u, 0x01CEu,
            0x01A5u, 0x01A6u, 0x01A7u,
            0x01ADu, 0x01AEu, 0x01AFu,
            0x01B5u, 0x01B6u, 0x01B7u, 0x01B8u, 0x01B9u, 0x01BAu
        };
        static const uint32_t kDmubDeniedWr[] = {
            0x0000u, 0x00CAu, 0x017Au,
            0x017Fu, 0x0180u, 0x0181u, 0x0182u, 0x0183u, 0x0184u, 0x0185u,
            0x01A5u, 0x01A6u, 0x01A7u, 0x01ACu,
            0x01ADu, 0x01AEu, 0x01AFu, 0x01B4u,
            0x01B5u, 0x01B6u, 0x01B7u, 0x01B8u, 0x01B9u, 0x01BAu,
            0x01CEu, 0x01E4u, 0x01F7u, 0x01F9u,
            0x0475u, 0x0476u, 0x0477u,
            0x0600u, 0x0AFFu, 0x2F15u, 0x2F19u, 0x2F1Bu
        };
        uint32_t k;
        NagiPhxInventory harvDmu = mockInv;

        for (k = 0u; k < (uint32_t)(sizeof(kDmubRw) / sizeof(kDmubRw[0])); k++) {
            CHECK(Bc250PhxHostAllowDmubSeg2Rel(kDmubRw[k], 0) == 1);
            CHECK(Bc250PhxHostAllowDmubSeg2Rel(kDmubRw[k], 1) == 1);
            CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x34C0u + kDmubRw[k], 0) == 1);
            CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x34C0u + kDmubRw[k], 1) == 1);
        }
        for (k = 0u; k < (uint32_t)(sizeof(kDmubRo) / sizeof(kDmubRo[0])); k++) {
            CHECK(Bc250PhxHostAllowDmubSeg2Rel(kDmubRo[k], 0) == 1);
            CHECK(Bc250PhxHostAllowDmubSeg2Rel(kDmubRo[k], 1) == 0);
            CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x34C0u + kDmubRo[k], 0) == 1);
            CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x34C0u + kDmubRo[k], 1) == 0);
        }
        for (k = 0u; k < (uint32_t)(sizeof(kDmubDeniedWr) / sizeof(kDmubDeniedWr[0])); k++) {
            CHECK(Bc250PhxHostAllowDmubSeg2Rel(kDmubDeniedWr[k], 1) == 0);
            CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x34C0u, 0x34C0u + kDmubDeniedWr[k], 1) == 0);
        }
        /* Mismatched DmuSeg2Dw or harvested DMU must deny DMUB writes. */
        CHECK(Bc250PhxHostAllowBar5Offset(&mockInv, bar5Mock, 0x3500u, 0x34C0u + 0x01F6u, 1) == 0);
        harvDmu.ip_rows[1].harvest = (uint8_t)NAGI_PHX_HARVEST_HARVESTED;
        CHECK(Bc250PhxHostAllowBar5Offset(&harvDmu, bar5Mock, 0x34C0u, 0x34C0u + 0x01F6u, 1) == 0);

        /* MMHUBBUB_SOFT_RESET (0x0342) allows toggling bit 8 only. */
        CHECK(Bc250PhxHostDmubSoftResetWriteAllowed(0x00000005u, 0x00000105u) == 1);
        CHECK(Bc250PhxHostDmubSoftResetWriteAllowed(0x00000105u, 0x00000005u) == 1);
        CHECK(Bc250PhxHostDmubSoftResetWriteAllowed(0x00000005u, 0x00000104u) == 0);
        CHECK(Bc250PhxHostDmubSoftResetWriteAllowed(0x00000005u, 0x00000107u) == 0);
        CHECK(Bc250PhxHostDmubSoftResetWriteAllowed(0x00000000u, 0x00000001u) == 0);
        CHECK(Bc250PhxHostDmubSoftResetWriteAllowed(0xFFFFFFFFu, 0xFFFFFF00u) == 0);

        /* DMUB boot/resume failure classification (fail-closed vs eDP-only fail-soft). */
        {
            NagiPhxStatus dmubSt;
            memset(&dmubSt, 0, sizeof(dmubSt));
            dmubSt.started = true;
            dmubSt.gfx_power_state = NAGI_PHX_GFX_POWER_ON;

            /* Clean soft-fail (missing VFCT/FW, cleanly halted timeout) -> STATUS_SUCCESS. */
            CHECK(Bc250PhxDmubFailureIsFatal(&dmubSt) == 0);
            CHECK(Bc250PhxDmubBootFailureToNtStatus(NAGI_PHX_OK, &dmubSt) == BC250_PHX_NTSTATUS_SUCCESS);

            /* Poisoned same-boot rebind -> STATUS_DEVICE_HARDWARE_ERROR. */
            dmubSt.same_boot_rebind_forbidden = true;
            CHECK(Bc250PhxDmubFailureIsFatal(&dmubSt) == 1);
            CHECK(Bc250PhxDmubBootFailureToNtStatus(NAGI_PHX_OK, &dmubSt) == BC250_PHX_NTSTATUS_DEVICE_HARDWARE_ERROR);
            dmubSt.same_boot_rebind_forbidden = false;

            /* Trapped adapter -> STATUS_DEVICE_HARDWARE_ERROR. */
            dmubSt.trapped = true;
            CHECK(Bc250PhxDmubFailureIsFatal(&dmubSt) == 1);
            CHECK(Bc250PhxDmubBootFailureToNtStatus(NAGI_PHX_OK, &dmubSt) == BC250_PHX_NTSTATUS_DEVICE_HARDWARE_ERROR);
            dmubSt.trapped = false;

            /* Lost hardware access (D3 / HIBERNATE) -> STATUS_DEVICE_HARDWARE_ERROR. */
            dmubSt.gfx_power_state = NAGI_PHX_GFX_POWER_D3;
            CHECK(Bc250PhxDmubFailureIsFatal(&dmubSt) == 1);
            CHECK(Bc250PhxDmubBootFailureToNtStatus(NAGI_PHX_OK, &dmubSt) == BC250_PHX_NTSTATUS_DEVICE_HARDWARE_ERROR);
            dmubSt.gfx_power_state = NAGI_PHX_GFX_POWER_HIBERNATE;
            CHECK(Bc250PhxDmubFailureIsFatal(&dmubSt) == 1);
            CHECK(Bc250PhxDmubBootFailureToNtStatus(NAGI_PHX_OK, &dmubSt) == BC250_PHX_NTSTATUS_DEVICE_HARDWARE_ERROR);
            dmubSt.gfx_power_state = NAGI_PHX_GFX_POWER_ON;

            /* Status query error or NULL -> fail closed to STATUS_DEVICE_HARDWARE_ERROR. */
            CHECK(Bc250PhxDmubFailureIsFatal(0) == 1);
            CHECK(Bc250PhxDmubBootFailureToNtStatus(NAGI_PHX_ERR_INVALID, &dmubSt) == BC250_PHX_NTSTATUS_DEVICE_HARDWARE_ERROR);
            CHECK(Bc250PhxDmubBootFailureToNtStatus(NAGI_PHX_OK, 0) == BC250_PHX_NTSTATUS_DEVICE_HARDWARE_ERROR);
        }
    }
}

int main(void)
{
    test_error_mapping();
    test_ranges_overlap_wrap();
    test_adapter_health();
    test_host_ops_validate();
    test_mmio_and_doorbell_bounds();
    test_bar5_and_smn_allowlists();
    test_fw_allowlist();
    test_dma_bo_validate_and_quarantine_ledger();

    printf("phoenix_host_ops_bridge_test: %u checks, %u failures\n", g_checks, g_fails);
    return g_fails == 0u ? 0 : 1;
}
