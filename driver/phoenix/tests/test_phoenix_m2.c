/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * M2 Phoenix Host Verification Suite (ADR 0022).
 *
 * Includes ONLY standard C headers and driver/phoenix/include/nagi_phoenix_api.h.
 * Links against the EXACT SAME nagi_phoenix.lib binary that links into nagi_phoenix_gate.sys.
 * Runs mandatory negative controls first, followed by positive controls and interleaved 2-adapter tests.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nagi_phoenix_api.h"

#define REG_BANK_DWORDS 0x40000u
#define MAX_EVENTS      4096u

typedef struct RegEvent {
    bool     is_write;
    uint32_t reg;
    uint32_t val;
} RegEvent;

typedef struct FakeHost {
    uint32_t  id;
    uint32_t  regs[REG_BANK_DWORDS];
    RegEvent  events[MAX_EVENTS];
    uint32_t  event_count;
    uint32_t  irql;
    uint32_t  alloc_count;
    uint32_t  free_count;
    uint32_t  doorbell_writes;
    uint32_t  trap_calls;
    uint32_t  gart_recover_calls;
    int       gart_recover_rc;
    uint32_t  release_bos_calls;
    uint32_t  deny_write_reg;
    bool      deny_write_armed;
    bool      tlb_ack_enable;
    bool      withhold_tlb_ack;
    bool      withhold_tlb_sem;
    uint32_t  tlb_ack_vmid;
    uint32_t  tlb_expected_req_reg;
    uint32_t  tlb_expected_ack_reg;
    uint32_t  tlb_last_req_val;
    uint32_t  smu_msg_reg;
    uint32_t  smu_resp_reg;
    uint32_t  mmhub_base1;
    uint32_t  gc_base0;
    uint32_t  smu_msg_writes;
    bool      smu_fail;
    uint64_t  fake_ns;
    uint32_t  sleep_calls;
    uint32_t  work_scheduled;
    uint32_t  work_cancelled;
    bool      defer_work;
    void     *pending_work_arg;
    void     *unreaped_work_args[32];
    uint32_t  same_arg_without_cancel;
    uint32_t  lock_acquires;
    uint32_t  lock_releases;
    uint32_t  total_logs;
    uint32_t  error_logs;
    uint32_t  stall_us_total;
    uint32_t  max_stall_us_at_dispatch;
    uint32_t  cur_stall_us_at_dispatch;
    uint32_t  last_trap_irql;
    int       last_trap_err;
    char      last_trap_sym[96];
    NagiPhxAdapter *arm_d3_on_sleep;
    uint32_t  d3_armed_event_count;
    /* M4 mock host extensions: host-fault notify, DMA BO allocator, PCI master, firmware store. */
    NagiPhxAdapter *self_adapter;
    uint32_t  notify_mode; /* 0=normal, 1=allow_mmio denies 1st write, 2=wreg32 reports host fault on 1st write */
    uint32_t  notify_denied;
    uint32_t  notify_write_callbacks;
    uint32_t  notify_later_writes;
    bool      reenter_fault_in_on_trap;
    uint32_t  doorbell64_writes;
    uint32_t  last_doorbell64_index;
    uint32_t  pci_cmd_word;
    bool      pci_set_master_fault;
    uint32_t  dma_alloc_count;
    uint32_t  dma_free_count;
    uint32_t  dma_fail_on_alloc_num; /* 1-based; 0 = never fail */
    uint64_t  dma_next_mc;
    uint64_t  dma_next_pa;
    uint32_t  fw_load_count;
    uint32_t  fw_release_count;
    bool      fw_corrupt_sdma;
    bool      fw_corrupt_rlc;
    bool      fw_corrupt_cp;
    uint32_t  deny_write_after_smu_fail_reg;
    bool      deny_write_after_smu_fail;
    uint32_t  indirect_rreg_calls;
    bool      indirect_rreg_fault_first;
    bool      arm_d3_on_smu_write;
    uint32_t  d3_on_smu_event_count;
    uint32_t  fw_cp_mode; /* 0=v2.0 ok, 1=trunc 48B, 2=mec corrupt only, 3=RS64 d_sz=0, 4=v1.0 OOB jt */
    bool      exact_clock_ns;
    bool      doorbell64_fault;
    bool      fault_on_sleep;
    /* Round 3 H1 probe: capture IH ring & WB BOs to exercise real-IV DPC -> sdma_record_trap_irq. */
    uint32_t *h1_ih_ring;
    uint32_t  h1_ih_ring_mask;
    uint32_t *h1_wb_bo;
    bool      h1_sdma_trap_probe;
    bool      h1_probe_ran;
    bool      h1_ptrs_ok;
    bool      h1_delayed_ok;
    bool      h1_fresh_ok;
    bool      h1_dup_ok;
} FakeHost;

static uint64_t g_test_tid = 1001ULL;
static int g_fails = 0;

static uint64_t host_current_thread_id(void)
{
    return g_test_tid;
}

static uint64_t host_lock_acquire(void *ctx, uint32_t *lock_word, bool irq_safe)
{
    FakeHost *h = (FakeHost *)ctx;
    uint32_t prev_irql = h ? h->irql : NAGI_PHX_IRQL_PASSIVE;
    uint32_t target = irq_safe ? NAGI_PHX_IRQL_DIRQL : NAGI_PHX_IRQL_DISPATCH;
    if (h) {
        h->lock_acquires++;
        if (h->irql < target) {
            h->irql = target;
            if (target >= NAGI_PHX_IRQL_DISPATCH) {
                h->cur_stall_us_at_dispatch = 0u;
            }
        }
    }
    if (lock_word) {
        if (*lock_word != 0u) {
            printf("FAIL [HOST_RECURSIVE_LOCK_DEADLOCK]\n");
            g_fails++;
        }
        *lock_word = 1u;
    }
    return (uint64_t)prev_irql;
}

static void host_lock_release(void *ctx, uint32_t *lock_word, uint64_t token, bool irq_safe)
{
    FakeHost *h = (FakeHost *)ctx;
    (void)irq_safe;
    if (lock_word) {
        *lock_word = 0u;
    }
    if (h) {
        h->lock_releases++;
        h->irql = (uint32_t)token;
        if (h->irql < NAGI_PHX_IRQL_DISPATCH) {
            h->cur_stall_us_at_dispatch = 0u;
        }
    }
}

static void host_sleep_ms(void *ctx, uint32_t msec)
{
    FakeHost *h = (FakeHost *)ctx;
    if (h) {
        h->sleep_calls++;
        h->fake_ns += (uint64_t)msec * 1000000ULL;
        if (h->arm_d3_on_sleep) {
            NagiPhxAdapter *t = h->arm_d3_on_sleep;
            h->arm_d3_on_sleep = NULL;
            (void)nagi_phx_gfx_set_power_state(t, NAGI_PHX_GFX_POWER_D3);
            h->d3_armed_event_count = h->event_count;
        }
        if (h->fault_on_sleep && h->self_adapter) {
            h->fault_on_sleep = false;
            (void)nagi_phx_report_host_fault(h->self_adapter, "host_sleep_fault", NAGI_PHX_ERR_IO);
            h->d3_armed_event_count = h->event_count;
        }
    }
}

static bool host_schedule_work(void *ctx, void (*fn)(void *), void *arg, uint32_t delay_ms)
{
    FakeHost *h = (FakeHost *)ctx;
    (void)delay_ms;
    if (h) {
        h->work_scheduled++;
        /* Track active/DONE host workitem args: re-submitting the SAME arg before cancel_work_sync
         * synchronizes host worker return is a WDK PIO_WORKITEM reuse race! */
        for (uint32_t i = 0u; i < 32u; i++) {
            if (h->unreaped_work_args[i] == arg && arg != NULL) {
                h->same_arg_without_cancel++;
                break;
            }
        }
        for (uint32_t i = 0u; i < 32u; i++) {
            if (h->unreaped_work_args[i] == NULL) {
                h->unreaped_work_args[i] = arg;
                break;
            }
        }
        if (h->defer_work) {
            h->pending_work_arg = arg;
            return true;
        }
    }
    if (fn) {
        fn(arg);
    }
    return true;
}

static bool host_cancel_work_sync(void *ctx, void *arg)
{
    FakeHost *h = (FakeHost *)ctx;
    bool was_pending = false;
    if (h) {
        h->work_cancelled++;
        for (uint32_t i = 0u; i < 32u; i++) {
            if (h->unreaped_work_args[i] == arg) {
                h->unreaped_work_args[i] = NULL;
                break;
            }
        }
        if (h->defer_work && h->pending_work_arg == arg) {
            h->pending_work_arg = NULL;
            was_pending = true;
        }
    }
    return was_pending;
}

static void host_log_msg(void *ctx, uint32_t level, const char *msg)
{
    FakeHost *h = (FakeHost *)ctx;
    (void)msg;
    if (h) {
        h->total_logs++;
        if (level >= 3u) {
            h->error_logs++;
        }
    }
}

static void *host_alloc_zero(void *ctx, size_t bytes)
{
    FakeHost *h = (FakeHost *)ctx;
    void *p = calloc(1u, bytes ? bytes : 1u);
    if (p && h) {
        h->alloc_count++;
    }
    return p;
}

static void host_free_mem(void *ctx, void *ptr)
{
    FakeHost *h = (FakeHost *)ctx;
    if (ptr) {
        if (h) {
            h->free_count++;
        }
        free(ptr);
    }
}

static bool host_allow_mmio(void *ctx, uint32_t dword_off, bool is_write)
{
    FakeHost *h = (FakeHost *)ctx;
    if (h && h->deny_write_armed && is_write && dword_off == h->deny_write_reg) {
        return false;
    }
    return true;
}

static uint32_t host_rreg32(void *ctx, uint32_t dword_off, uint32_t acc_flags)
{
    FakeHost *h = (FakeHost *)ctx;
    uint32_t val = 0u;
    (void)acc_flags;
    if (!h) {
        return 0xFFFFFFFFu;
    }
    if (dword_off < REG_BANK_DWORDS) {
        val = h->regs[dword_off];
    }
    /* Bare-metal MMHUB VM invalidation semaphore (ENG0..ENG17 at base1 + 0x0751..0x0762): bit 0 = acquired. */
    if (!h->withhold_tlb_sem &&
        dword_off >= (h->mmhub_base1 + 0x0751u) && dword_off < (h->mmhub_base1 + 0x0751u + 18u)) {
        val = 1u;
    }
    /* MMHUB ENG17 GART flush ACK (used inside gmc_v11_0_gart_enable for VMID 0): respond to bit 0 once written. */
    if (!h->tlb_ack_enable && !h->withhold_tlb_ack && dword_off == (h->mmhub_base1 + 0x0786u) &&
        (h->regs[h->mmhub_base1 + 0x0774u] & 0x00F80001u) == 0x00F80001u) {
        val |= 1u;
    }
    /* GFXHUB ENG17 GART flush ACK (used in STEP_GFXHUB direct VMID0 TLB flush before CP start): respond once written. */
    if (!h->tlb_ack_enable && !h->withhold_tlb_ack && h->gc_base0 != 0u &&
        dword_off == (h->gc_base0 + 0x16CEu) &&
        (h->regs[h->gc_base0 + 0x16BCu] & 0x00F80001u) == 0x00F80001u) {
        val |= 1u;
    }
    /* Strict TLB ACK: only respond on the exact expected ACK register after a real PTE/PDE invalidation write. */
    if (h->tlb_ack_enable &&
        (h->tlb_expected_ack_reg == 0u || dword_off == h->tlb_expected_ack_reg) &&
        (h->tlb_last_req_val & 0x00F80000u) == 0x00F80000u) {
        val |= (1u << h->tlb_ack_vmid);
    }
    if (h->event_count < MAX_EVENTS) {
        h->events[h->event_count].is_write = false;
        h->events[h->event_count].reg = dword_off;
        h->events[h->event_count].val = val;
        h->event_count++;
    }
    return val;
}

static void host_wreg32(void *ctx, uint32_t dword_off, uint32_t val, uint32_t acc_flags)
{
    FakeHost *h = (FakeHost *)ctx;
    (void)acc_flags;
    if (!h) {
        return;
    }
    if (dword_off < REG_BANK_DWORDS) {
        h->regs[dword_off] = val;
    }
    /* Simulate real SMU 13.0.4 MP1 mailbox handshake (C2PMSG_66 write -> C2PMSG_90 response). */
    if (h->smu_msg_reg != 0u && dword_off == h->smu_msg_reg) {
        h->smu_msg_writes++;
        if (h->smu_resp_reg < REG_BANK_DWORDS) {
            h->regs[h->smu_resp_reg] = h->smu_fail ? 0xFEu : 1u;
        }
        if (h->arm_d3_on_smu_write && h->self_adapter) {
            h->arm_d3_on_smu_write = false;
            (void)nagi_phx_gfx_set_power_state(h->self_adapter, NAGI_PHX_GFX_POWER_D3);
            h->d3_on_smu_event_count = h->event_count + 1u;
        }
    }
    if (h->tlb_ack_enable && (h->tlb_expected_req_reg == 0u || dword_off == h->tlb_expected_req_reg)) {
        h->tlb_last_req_val = val;
    }
    if (h->event_count < MAX_EVENTS) {
        h->events[h->event_count].is_write = true;
        h->events[h->event_count].reg = dword_off;
        h->events[h->event_count].val = val;
        h->event_count++;
    }
}

static void host_wdoorbell32(void *ctx, uint32_t index, uint32_t val)
{
    FakeHost *h = (FakeHost *)ctx;
    (void)index;
    (void)val;
    if (h) {
        h->doorbell_writes++;
    }
}

static int host_recover_gart(void *ctx, uint32_t *out_restored)
{
    FakeHost *h = (FakeHost *)ctx;
    if (out_restored) {
        *out_restored = 2u;
    }
    if (!h) {
        return NAGI_PHX_ERR_INVALID;
    }
    h->gart_recover_calls++;
    return h->gart_recover_rc;
}

static void host_release_all_bos(void *ctx)
{
    FakeHost *h = (FakeHost *)ctx;
    if (h) {
        h->release_bos_calls++;
    }
}

static uint32_t host_current_irql(void *ctx)
{
    FakeHost *h = (FakeHost *)ctx;
    return h ? h->irql : NAGI_PHX_IRQL_PASSIVE;
}

static void host_stall_us(void *ctx, uint32_t usec)
{
    FakeHost *h = (FakeHost *)ctx;
    if (h) {
        h->fake_ns += (uint64_t)usec * 1000ULL;
        h->stall_us_total += usec;
        if (h->irql >= NAGI_PHX_IRQL_DISPATCH) {
            h->cur_stall_us_at_dispatch += usec;
            if (h->cur_stall_us_at_dispatch > h->max_stall_us_at_dispatch) {
                h->max_stall_us_at_dispatch = h->cur_stall_us_at_dispatch;
            }
        }
    }
}

static uint64_t host_monotonic_ns(void *ctx)
{
    FakeHost *h = (FakeHost *)ctx;
    if (!h) {
        return 0ULL;
    }
    if (!h->exact_clock_ns) {
        h->fake_ns += 1000000ULL;
    }
    return h->fake_ns;
}

static void host_on_trap(void *ctx, const char *sym, uint32_t irql, int err)
{
    FakeHost *h = (FakeHost *)ctx;
    if (!h) {
        return;
    }
    h->trap_calls++;
    h->last_trap_irql = irql;
    h->last_trap_err = err;
    snprintf(h->last_trap_sym, sizeof(h->last_trap_sym), "%s", sym ? sym : "<null>");
    if (h->reenter_fault_in_on_trap && h->self_adapter) {
        h->reenter_fault_in_on_trap = false;
        (void)nagi_phx_report_host_fault(h->self_adapter, "reentrant_on_trap_fault", NAGI_PHX_ERR_IO);
    }
}

static bool host_allow_mmio_m4(void *ctx, uint32_t dword_off, bool is_write)
{
    FakeHost *h = (FakeHost *)ctx;
    if (h && h->notify_mode == 1u && is_write && h->notify_denied == 0u) {
        h->notify_denied++;
        return false;
    }
    if (h && h->deny_write_after_smu_fail && h->smu_msg_writes > 0u &&
        is_write && dword_off == h->deny_write_after_smu_fail_reg) {
        return false;
    }
    return host_allow_mmio(ctx, dword_off, is_write);
}

static void host_wreg32_m4(void *ctx, uint32_t dword_off, uint32_t val, uint32_t acc_flags)
{
    FakeHost *h = (FakeHost *)ctx;
    if (h) {
        h->notify_write_callbacks++;
        if (h->notify_denied > 0u) {
            h->notify_later_writes++;
        }
        if (h->notify_mode == 2u && h->notify_denied == 0u && h->self_adapter) {
            h->notify_denied++;
            (void)nagi_phx_report_host_fault(h->self_adapter, "synthetic_host_write", NAGI_PHX_ERR_IO);
            return;
        }
    }
    host_wreg32(ctx, dword_off, val, acc_flags);
}

static void h1_push_sdma_trap_iv(FakeHost *h, uint64_t ts48)
{
    uint32_t w = h->h1_wb_bo[0] & h->h1_ih_ring_mask;
    uint32_t idx = w / 4u;
    h->h1_ih_ring[idx + 0u] = NAGI_PHX_IH_CLIENTID_GFX | (NAGI_PHX_IRQSRC_SDMA_TRAP << 8);
    h->h1_ih_ring[idx + 1u] = (uint32_t)(ts48 & 0xFFFFFFFFULL);
    h->h1_ih_ring[idx + 2u] = (uint32_t)((ts48 >> 32) & 0xFFFFULL);
    h->h1_ih_ring[idx + 3u] = 0u;
    h->h1_ih_ring[idx + 4u] = 0u;
    h->h1_ih_ring[idx + 5u] = 0u;
    h->h1_ih_ring[idx + 6u] = 0u;
    h->h1_ih_ring[idx + 7u] = 0u;
    h->h1_wb_bo[0] = (w + 32u) & h->h1_ih_ring_mask;
}

static void host_wdoorbell64(void *ctx, uint32_t index, uint64_t val)
{
    FakeHost *h = (FakeHost *)ctx;
    if (h) {
        h->doorbell64_writes++;
        h->last_doorbell64_index = index;
        if (h->doorbell64_fault && h->self_adapter) {
            (void)nagi_phx_report_host_fault(h->self_adapter, "host_wdoorbell64_fault", NAGI_PHX_ERR_IO);
        }
        if (h->h1_sdma_trap_probe && !h->h1_probe_ran && index == 0x200u &&
            h->self_adapter && h->h1_ih_ring && h->h1_wb_bo) {
            NagiPhxAdapter *a = h->self_adapter;
            uint64_t r0 = 99ULL, w0 = 0ULL, r1 = 0ULL, w1 = 0ULL;
            uint64_t wb_wptr_bytes = 0ULL;
            NagiPhxSdmaCopyBoundary bnd;
            NagiPhxIrqDrainStats dst;
            int rc;

            h->h1_probe_ran = true;

            /* (a) DIRQL-safe readback before and after simulated SDMA hardware rptr advance. */
            h->irql = NAGI_PHX_IRQL_DIRQL;
            rc = nagi_phx_sdma_read_ring_ptrs(a, &r0, &w0);
            h->irql = NAGI_PHX_IRQL_PASSIVE;
            /* WB slot 4 (dw 32) = sring->rptr_cpu_addr; WB slot 5 (dw 40) = sring->wptr_cpu_addr. */
            memcpy(&wb_wptr_bytes, &h->h1_wb_bo[40], sizeof(wb_wptr_bytes));
            memcpy(&h->h1_wb_bo[32], &val, sizeof(val));
            h->irql = NAGI_PHX_IRQL_DIRQL;
            int rc1 = nagi_phx_sdma_read_ring_ptrs(a, &r1, &w1);
            h->irql = NAGI_PHX_IRQL_PASSIVE;
            h->h1_ptrs_ok = (rc == NAGI_PHX_OK && r0 == 0ULL && w0 == (val >> 2) && w0 > 0ULL &&
                             wb_wptr_bytes == val &&
                             rc1 == NAGI_PHX_OK && r1 == w0 && w1 == w0);

            /* (b1) Delayed 48-bit IV timestamp (== min_iv_ts) -> sdma_trap_rejected++ & verify fails. */
            memset(&bnd, 0, sizeof(bnd));
            bnd.rptr = 0ULL;
            bnd.wptr = 0ULL;
            bnd.wb_val = 41u;
            bnd.expected_wb_val = 42u;
            bnd.min_iv_timestamp = 0x0000123400000100ULL;
            if (nagi_phx_sdma_arm_copy_boundary(a, &bnd) == NAGI_PHX_OK) {
                h1_push_sdma_trap_iv(h, 0x0000123400000100ULL);
                h->irql = NAGI_PHX_IRQL_DISPATCH;
                rc = nagi_phx_irq_drain_dpc(a, 16u, &dst);
                h->irql = NAGI_PHX_IRQL_PASSIVE;
                h->h1_delayed_ok = (rc == NAGI_PHX_OK &&
                                    dst.sdma_trap_count == 1u &&
                                    dst.sdma_trap_recorded == 0u &&
                                    dst.sdma_trap_rejected == 1u &&
                                    nagi_phx_sdma_verify_copy_proof(a, 42u, r1, w1, dst.last_sdma_trap_gen + 1ULL) == NAGI_PHX_ERR_IO);
            }

            /* (b2) Fresh 48-bit IV timestamp (> min_iv_ts) -> sdma_trap_recorded++ & verify passes. */
            (void)nagi_phx_sdma_reset_copy_boundary(a);
            if (nagi_phx_sdma_arm_copy_boundary(a, &bnd) == NAGI_PHX_OK) {
                h1_push_sdma_trap_iv(h, 0x0000123400000200ULL);
                h->irql = NAGI_PHX_IRQL_DISPATCH;
                rc = nagi_phx_irq_drain_dpc(a, 16u, &dst);
                h->irql = NAGI_PHX_IRQL_PASSIVE;
                h->h1_fresh_ok = (rc == NAGI_PHX_OK &&
                                  dst.sdma_trap_count == 1u &&
                                  dst.sdma_trap_recorded == 1u &&
                                  dst.sdma_trap_rejected == 0u &&
                                  dst.last_sdma_trap_ts == 0x0000123400000200ULL &&
                                  dst.last_sdma_trap_gen == (bnd.out_armed_gen + 1ULL) &&
                                  nagi_phx_sdma_verify_copy_proof(a, 42u, r1, w1, dst.last_sdma_trap_gen) == NAGI_PHX_OK);
            }

            /* (b3) Two SDMA_TRAP IVs in one drain batch -> ambiguous_provenance (recorded==1, rejected==1). */
            bnd.wb_val = 42u;
            bnd.expected_wb_val = 43u;
            bnd.min_iv_timestamp = 0x0000123400000200ULL;
            if (nagi_phx_sdma_arm_copy_boundary(a, &bnd) == NAGI_PHX_OK) {
                h1_push_sdma_trap_iv(h, 0x0000123400000300ULL);
                h1_push_sdma_trap_iv(h, 0x0000123400000301ULL);
                h->irql = NAGI_PHX_IRQL_DISPATCH;
                rc = nagi_phx_irq_drain_dpc(a, 16u, &dst);
                h->irql = NAGI_PHX_IRQL_PASSIVE;
                h->h1_dup_ok = (rc == NAGI_PHX_OK &&
                                dst.sdma_trap_count == 2u &&
                                dst.sdma_trap_recorded == 1u &&
                                dst.sdma_trap_rejected == 1u &&
                                dst.last_sdma_trap_ts == 0x0000123400000300ULL &&
                                nagi_phx_sdma_verify_copy_proof(a, 43u, r1, w1, dst.last_sdma_trap_gen) == NAGI_PHX_ERR_IO);
                (void)nagi_phx_sdma_reset_copy_boundary(a);
            }
        }
    }
}

static int host_pci_read_config32(void *ctx, int where, uint32_t *out_val)
{
    FakeHost *h = (FakeHost *)ctx;
    if (!h || !out_val) {
        return NAGI_PHX_ERR_INVALID;
    }
    *out_val = (where == 4) ? h->pci_cmd_word : 0u;
    return NAGI_PHX_OK;
}

static void host_pci_set_master(void *ctx)
{
    FakeHost *h = (FakeHost *)ctx;
    if (h && h->pci_set_master_fault && h->self_adapter) {
        (void)nagi_phx_report_host_fault(h->self_adapter, "host_pci_set_master_fault", NAGI_PHX_ERR_IO);
    }
}

static uint32_t host_indirect_rreg32(void *ctx, uint32_t reg_index)
{
    FakeHost *h = (FakeHost *)ctx;
    (void)reg_index;
    if (h) {
        h->indirect_rreg_calls++;
        if (h->indirect_rreg_fault_first && h->indirect_rreg_calls == 1u && h->self_adapter) {
            (void)nagi_phx_report_host_fault(h->self_adapter, "host_indirect_rreg32_fault", NAGI_PHX_ERR_IO);
            return 0xFFFFFFFFu;
        }
    }
    return 0x12345678u;
}

static int host_m4_alloc_dma_bo(void *ctx, uint64_t size, uint32_t align, uint32_t domain, NagiPhxDmaBo *out_bo)
{
    FakeHost *h = (FakeHost *)ctx;
    uint64_t sz;
    void *buf;
    (void)align;
    (void)domain;
    if (!h || !out_bo || size == 0ULL) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (h->dma_fail_on_alloc_num != 0u && (h->dma_alloc_count + 1u) == h->dma_fail_on_alloc_num) {
        return NAGI_PHX_ERR_NOMEM;
    }
    sz = (size + 4095ULL) & ~4095ULL;
    buf = calloc(1u, (size_t)sz);
    if (!buf) {
        return NAGI_PHX_ERR_NOMEM;
    }
    if (h->dma_next_mc == 0ULL) {
        h->dma_next_mc = 0x000000F500100000ULL;
    }
    if (h->dma_next_pa == 0ULL) {
        h->dma_next_pa = 0x0000000720000000ULL;
    }
    out_bo->handle = buf;
    out_bo->cpu_va = buf;
    out_bo->gpu_mc_addr = h->dma_next_mc;
    out_bo->phys_addr = h->dma_next_pa;
    out_bo->size = sz;
    out_bo->in_system = true;
    h->dma_next_mc += sz + 4096ULL;
    h->dma_next_pa += sz + 4096ULL;
    if (h->dma_alloc_count == 0u) {
        h->h1_ih_ring = (uint32_t *)buf;
        h->h1_ih_ring_mask = (uint32_t)(sz - 1ULL);
    } else if (h->dma_alloc_count == 1u) {
        h->h1_wb_bo = (uint32_t *)buf;
    }
    h->dma_alloc_count++;
    return NAGI_PHX_OK;
}

static void host_m4_free_dma_bo(void *ctx, const NagiPhxDmaBo *bo)
{
    FakeHost *h = (FakeHost *)ctx;
    if (bo && bo->handle) {
        free(bo->handle);
        if (h) {
            h->dma_free_count++;
        }
    }
}

static void wr16_le_m4(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32_le_m4(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static int host_m4_load_firmware(void *ctx, const char *name, const uint8_t **out_data, size_t *out_size)
{
    FakeHost *h = (FakeHost *)ctx;
    uint8_t *img;
    size_t sz;
    if (!h || !name || !out_data || !out_size) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (strcmp(name, "sdma_6_0_1.bin") == 0) {
        sz = h->fw_corrupt_sdma ? 40u : 4096u;
        img = (uint8_t *)calloc(1u, sz);
        if (!img) {
            return NAGI_PHX_ERR_NOMEM;
        }
        if (!h->fw_corrupt_sdma) {
            /* sdma_firmware_header_v2_0 (68 B): common(32 B) + 9 u32 fields */
            wr32_le_m4(img + 4u, 68u);    /* header_size_bytes */
            wr16_le_m4(img + 8u, 2u);     /* header_version_major = 2 */
            wr16_le_m4(img + 10u, 0u);    /* header_version_minor = 0 */
            wr32_le_m4(img + 16u, 0x601u);/* ucode_version */
            wr32_le_m4(img + 20u, 1024u); /* ucode_size_bytes */
            wr32_le_m4(img + 24u, 256u);  /* ucode_array_offset_bytes */
            wr32_le_m4(img + 32u, 1u);    /* ucode_feature_version */
            wr32_le_m4(img + 36u, 1024u); /* ctx_ucode_size_bytes */
            wr32_le_m4(img + 48u, 1280u); /* ctl_ucode_offset */
            wr32_le_m4(img + 52u, 512u);  /* ctl_ucode_size_bytes */
        }
    } else if (strcmp(name, "gc_11_0_1_rlc.bin") == 0) {
        sz = 4096u;
        img = (uint8_t *)calloc(1u, sz);
        if (!img) {
            return NAGI_PHX_ERR_NOMEM;
        }
        wr32_le_m4(img + 4u, 204u);
        wr16_le_m4(img + 8u, 2u);
        wr16_le_m4(img + 10u, 3u);
        wr32_le_m4(img + 16u, 0x1101u);
        wr32_le_m4(img + 20u, h->fw_corrupt_rlc ? 90000u : 1024u);
        wr32_le_m4(img + 24u, 256u);
    } else if (strcmp(name, "gc_11_0_1_pfp.bin") == 0 ||
               strcmp(name, "gc_11_0_1_me.bin") == 0 ||
               strcmp(name, "gc_11_0_1_mec.bin") == 0) {
        bool corrupt_this = h->fw_corrupt_cp || (h->fw_cp_mode == 1u) ||
                            (h->fw_cp_mode == 2u && strcmp(name, "gc_11_0_1_mec.bin") == 0);
        sz = corrupt_this ? 48u : 4096u;
        img = (uint8_t *)calloc(1u, sz);
        if (!img) {
            return NAGI_PHX_ERR_NOMEM;
        }
        if (!corrupt_this) {
            if (h->fw_cp_mode == 4u) {
                /* Legacy gfx_firmware_header_v1_0 (52 B) with out-of-bounds jt_offset/jt_size */
                wr32_le_m4(img + 4u, 52u);    /* header_size_bytes */
                wr16_le_m4(img + 8u, 1u);     /* header_version_major = 1 */
                wr16_le_m4(img + 10u, 0u);    /* header_version_minor = 0 */
                wr32_le_m4(img + 16u, 0x1101u);
                wr32_le_m4(img + 20u, 512u);  /* ucode_size_bytes */
                wr32_le_m4(img + 24u, 256u);  /* ucode_array_offset_bytes */
                wr32_le_m4(img + 32u, 1u);    /* ucode_feature_version */
                wr32_le_m4(img + 36u, 1000u); /* jt_offset (dwords -> 4000 bytes + 256 > 4096!) */
                wr32_le_m4(img + 40u, 500u);  /* jt_size (dwords) */
            } else {
                /* gfx_firmware_header_v2_0 (60 B): common(32 B) + 7 u32 fields */
                wr32_le_m4(img + 4u, 60u);    /* header_size_bytes */
                wr16_le_m4(img + 8u, 2u);     /* header_version_major = 2 */
                wr16_le_m4(img + 10u, 0u);    /* header_version_minor = 0 */
                wr32_le_m4(img + 16u, 0x2201u);
                wr32_le_m4(img + 32u, 2u);    /* ucode_feature_version */
                wr32_le_m4(img + 36u, 1024u); /* ucode_size_bytes */
                wr32_le_m4(img + 40u, 256u);  /* ucode_offset_bytes */
                wr32_le_m4(img + 44u, (h->fw_cp_mode == 3u) ? 0u : 512u); /* data_size_bytes */
                wr32_le_m4(img + 48u, 1536u); /* data_offset_bytes */
            }
        }
    } else {
        return NAGI_PHX_ERR_NODEV;
    }
    h->fw_load_count++;
    *out_data = img;
    *out_size = sz;
    return NAGI_PHX_OK;
}

static void host_m4_release_firmware(void *ctx, const uint8_t *data)
{
    FakeHost *h = (FakeHost *)ctx;
    if (data) {
        free((void *)(uintptr_t)data);
        if (h) {
            h->fw_release_count++;
        }
    }
}

static void populate_m4_memory_extents(NagiPhxInventory *inv)
{
    /* Non-identity IOMMU DMA addresses for GART PD and dummy page, plus proven VRAM scratch. */
    inv->gart_pd_in_system = true;
    inv->require_m4_memory_proof = true;
    inv->gart_size = 0x0000000020000000ULL; /* 512 MiB -> 131072 PTEs -> 1 MiB PD */
    inv->gart_pd_addr = 0x0000000712340000ULL;
    inv->gart_pd_size = (inv->gart_size / 4096ULL) * 8ULL;
    inv->dummy_page_pa = 0x0000000712500000ULL;
    inv->dummy_page_size = 4096ULL;
    inv->mem_scratch_gpu_addr = inv->vram_start + 0x00400000ULL;
    inv->mem_scratch_size = 4096ULL;
}

static int host_dummy_alloc_dma(void *ctx, uint64_t size, uint32_t align, uint32_t domain, NagiPhxDmaBo *out_bo)
{
    (void)ctx; (void)size; (void)align; (void)domain; (void)out_bo;
    return NAGI_PHX_ERR_NOMEM;
}

static int host_dummy_req_fw(void *ctx, const char *name, const uint8_t **out_data, size_t *out_size)
{
    (void)ctx; (void)name; (void)out_data; (void)out_size;
    return NAGI_PHX_ERR_NODEV;
}

static void init_host_ops(FakeHost *h, NagiPhxHostOps *ops)
{
    memset(h, 0, sizeof(*h));
    memset(ops, 0, sizeof(*ops));
    /* Default MP1 13.0.4 mailbox registers for base_delta=0 (C2PMSG_66=0x282, C2PMSG_90=0x29A). */
    h->smu_msg_reg  = 0x00016400u + 0x0282u;
    h->smu_resp_reg = 0x00016400u + 0x029Au;
    h->mmhub_base1  = 0x00024080u;
    h->gc_base0     = 0x00001260u;
    h->regs[h->smu_resp_reg] = 1u; /* SMU idle/ready (SMU_RESP_OK) */
    ops->ctx = h;
    ops->alloc_zero = host_alloc_zero;
    ops->free_mem = host_free_mem;
    ops->allow_mmio = host_allow_mmio;
    ops->rreg32 = host_rreg32;
    ops->wreg32 = host_wreg32;
    ops->wdoorbell32 = host_wdoorbell32;
    ops->recover_gart = host_recover_gart;
    ops->release_all_bos = host_release_all_bos;
    ops->current_irql = host_current_irql;
    ops->lock_acquire = host_lock_acquire;
    ops->lock_release = host_lock_release;
    ops->current_thread_id = host_current_thread_id;
    ops->stall_us = host_stall_us;
    ops->sleep_ms = host_sleep_ms;
    ops->schedule_work = host_schedule_work;
    ops->cancel_work_sync = host_cancel_work_sync;
    ops->monotonic_ns = host_monotonic_ns;
    ops->log_msg = host_log_msg;
    ops->on_trap = host_on_trap;
}

static void host_set_mp1_delta(FakeHost *h, uint32_t base_delta)
{
    h->smu_msg_reg  = 0x00016400u + base_delta + 0x0282u;
    h->smu_resp_reg = 0x00016400u + base_delta + 0x029Au;
    h->mmhub_base1  = 0x00024080u + base_delta;
    h->gc_base0     = 0x00001260u + base_delta;
    h->regs[h->smu_resp_reg] = 1u;
}

static void add_ip_row(NagiPhxInventory *inv, uint16_t hw_id, uint32_t ver,
                       uint8_t base_count, const uint32_t *bases)
{
    NagiPhxIpRow *r = &inv->ip_rows[inv->ip_row_count++];
    r->die = 0u;
    r->hw_id = hw_id;
    r->instance = 0u;
    r->harvest = (uint8_t)NAGI_PHX_HARVEST_PRESENT;
    r->base_count = base_count;
    r->version = ver;
    for (uint8_t i = 0u; i < base_count && i < NAGI_PHX_MAX_BASES; i++) {
        r->bases[i] = bases[i];
    }
}

static void make_phoenix_inventory(NagiPhxInventory *inv, uint32_t base_delta, uint64_t vram_base_off)
{
    /* Exact measured Legion Go Phoenix base_count per IP (GC=3, MMHUB=3, HDP=2, NBIF=6,
     * OSSSYS=2, SDMA0=3, MP0=6, MP1=6, DMU=5, VCN=2); unused tail bases stay 0. */
    uint32_t gc_b[3]     = { 0x00001260u + base_delta, 0x0000A000u + base_delta, 0x0001C000u + base_delta };
    uint32_t mm_b[3]     = { 0x0001A000u + base_delta, 0x00024080u + base_delta, 0x00025000u + base_delta };
    uint32_t nbio_b[6]   = { 0x00000000u + base_delta, 0x00000014u + base_delta, 0x00000D20u + base_delta, 0x00010400u + base_delta, 0x00024180u + base_delta, 0x00028000u + base_delta };
    uint32_t hdp_b[2]    = { 0x00000F20u + base_delta, 0x00003800u + base_delta };
    uint32_t sdma_b[3]   = { 0x00001000u + base_delta, 0x00002000u + base_delta, 0x00003000u + base_delta };
    uint32_t mp0_b[6]    = { 0x00015000u + base_delta, 0x00015400u + base_delta, 0x00015800u + base_delta, 0x00015C00u + base_delta, 0x00015E00u + base_delta, 0x00015F00u + base_delta };
    uint32_t mp1_b[6]    = { 0x00016000u + base_delta, 0x00016400u + base_delta, 0x00016800u + base_delta, 0x00016C00u + base_delta, 0x00016E00u + base_delta, 0x00016F00u + base_delta };
    uint32_t dmu_b[5]    = { 0x00004000u + base_delta, 0x00005000u + base_delta, 0x00006000u + base_delta, 0x00007000u + base_delta, 0x00008000u + base_delta };
    uint32_t dummy_b[2]  = { 0x00001000u + base_delta, 0x00002000u + base_delta };

    memset(inv, 0, sizeof(*inv));
    inv->vendor_id = NAGI_PHX_PCI_VENDOR_AMD;
    inv->device_id = NAGI_PHX_PCI_DEVICE_PHOENIX;
    inv->subsys_vendor_id = NAGI_PHX_PCI_SUBSYS_VENDOR;
    inv->subsys_device_id = NAGI_PHX_PCI_SUBSYS_DEVICE;
    inv->revision_id = NAGI_PHX_PCI_REVISION_LEGION;

    add_ip_row(inv, NAGI_PHX_HWID_GC,     NAGI_PHX_IP_VER(11, 0, 1), 3u, gc_b);
    add_ip_row(inv, NAGI_PHX_HWID_MMHUB,  NAGI_PHX_IP_VER(3, 0, 1),  3u, mm_b);
    add_ip_row(inv, NAGI_PHX_HWID_HDP,    NAGI_PHX_IP_VER(5, 2, 1),  2u, hdp_b);
    add_ip_row(inv, NAGI_PHX_HWID_NBIF,   NAGI_PHX_IP_VER(7, 7, 0),  6u, nbio_b);
    add_ip_row(inv, NAGI_PHX_HWID_OSSSYS, NAGI_PHX_IP_VER(6, 0, 1),  2u, dummy_b);
    add_ip_row(inv, NAGI_PHX_HWID_SDMA0,  NAGI_PHX_IP_VER(6, 0, 1),  3u, sdma_b);
    add_ip_row(inv, NAGI_PHX_HWID_MP0,    NAGI_PHX_IP_VER(13, 0, 4), 6u, mp0_b);
    add_ip_row(inv, NAGI_PHX_HWID_MP1,    NAGI_PHX_IP_VER(13, 0, 4), 6u, mp1_b);
    add_ip_row(inv, NAGI_PHX_HWID_DMU,    NAGI_PHX_IP_VER(3, 1, 4),  5u, dmu_b);
    add_ip_row(inv, NAGI_PHX_HWID_VCN,    NAGI_PHX_IP_VER(4, 0, 2),  2u, dummy_b);

    inv->bar0_fb_start = 0x0000000100000000ULL;
    inv->bar0_fb_len = 0x100000000ULL;
    inv->bar2_doorbell_start = 0x0000000200000000ULL;
    inv->bar2_doorbell_len = 0x00200000ULL;
    inv->bar5_mmio_start = 0x00000000FE000000ULL;
    inv->bar5_mmio_len = (uint64_t)REG_BANK_DWORDS * 4ULL;

    inv->msi_count_state = NAGI_PHX_MSI_COUNT_VERIFIED;
    inv->msi_message_count = 1u;
    inv->msi_message_number = 0u;

    inv->is_apu = true;
    inv->is_passthrough = false;
    inv->enable_mes = true;
    inv->enable_uni_mes = false;
    inv->enable_umsch_mm = false;
    inv->has_dc_support = true;

    inv->vram_start = 0x000000F400000000ULL;
    inv->vram_size = 0x0000000100000000ULL;
    inv->vram_base_offset = vram_base_off;
    inv->gart_start = 0x000000F500000000ULL;
    inv->gart_size = 0x0000000020000000ULL;
    inv->rmmio_remap_offset = 0x4000u;
    inv->dummy_page_pa = 0x0000000234567000ULL;
    inv->mem_scratch_gpu_addr = inv->vram_start + 0x00200000ULL;
    inv->gart_pd_addr = 0x0000000800400000ULL;
    inv->vm_num_level = 3u;
    inv->vm_block_size = 9u;
    inv->vm_max_pfn = (1ULL << 36);
}

static void wr16_le(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void expect_check(int cond, const char *label, const char *expr)
{
    if (!cond) {
        printf("FAIL [%s]: %s\n", label, expr);
        g_fails++;
    } else {
        printf("PASS [%s]\n", label);
    }
}
#define EXPECT(cond, label) expect_check((cond) != 0, label, #cond)

int main(void)
{
    NagiPhxInventory inv;
    FakeHost *hostA = (FakeHost *)calloc(1u, sizeof(FakeHost));
    FakeHost *hostB = (FakeHost *)calloc(1u, sizeof(FakeHost));
    NagiPhxHostOps opsA, opsB;
    NagiPhxAdapter *a = NULL, *b = NULL;

    /* ---- 1. Inventory, harvest, overflow & IP_VERSION packing ---- */
    EXPECT(NAGI_PHX_IP_VER(11, 0, 1) == 0x0B000100u, "IP_VER_AMD_24_16_8");
    make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
    EXPECT(nagi_phx_validate_inventory(&inv) == NAGI_PHX_OK, "INV_VALID_PHOENIX");
    inv.ip_rows[0].version = NAGI_PHX_IP_VER(11, 0, 1) | 0x12u; /* non-zero variant/subrev low byte */
    EXPECT(nagi_phx_validate_inventory(&inv) == NAGI_PHX_OK, "INV_VALID_PHOENIX_NONZERO_SUBREV_LOW_BYTE");

    inv.device_id = 0x13FEu;
    EXPECT(nagi_phx_validate_inventory(&inv) == NAGI_PHX_ERR_NODEV, "NEG_INV_BC250_REJECT");
    make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
    inv.ip_row_count = NAGI_PHX_MAX_IP_ROWS + 1u;
    EXPECT(nagi_phx_validate_inventory(&inv) == NAGI_PHX_ERR_INVALID, "NEG_INV_ROW_OVERFLOW");
    make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
    inv.ip_rows[0].harvest = (uint8_t)NAGI_PHX_HARVEST_UNKNOWN;
    EXPECT(nagi_phx_validate_inventory(&inv) == NAGI_PHX_ERR_NOTSUPP, "NEG_INV_REQUIRED_HARVEST_UNKNOWN");
    make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
    inv.ip_rows[0].harvest = (uint8_t)NAGI_PHX_HARVEST_HARVESTED;
    EXPECT(nagi_phx_validate_inventory(&inv) == NAGI_PHX_ERR_NOTSUPP, "NEG_INV_REQUIRED_HARVESTED");
    make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
    inv.bar0_fb_start = UINT64_MAX - 16ULL;
    inv.bar0_fb_len = 4096ULL;
    EXPECT(nagi_phx_validate_inventory(&inv) == NAGI_PHX_ERR_OVERFLOW, "NEG_INV_BAR0_U64_OVERFLOW");
    make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
    inv.ip_rows[0].die = 1u;
    EXPECT(nagi_phx_validate_inventory(&inv) == NAGI_PHX_ERR_INVALID, "NEG_INV_NONZERO_DIE_REJECTED");
    make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
    inv.reserved_range_count = 1u;
    inv.reserved_ranges[0].start = UINT64_MAX - 8ULL;
    inv.reserved_ranges[0].size = 64ULL;
    EXPECT(nagi_phx_validate_inventory(&inv) == NAGI_PHX_ERR_OVERFLOW, "NEG_INV_RESERVED_RANGE_OVERFLOW");
    make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
    inv.ip_rows[1].version = NAGI_PHX_IP_VER(3, 3, 0);
    EXPECT(nagi_phx_validate_inventory(&inv) == NAGI_PHX_ERR_NOTSUPP, "NEG_INV_WRONG_MMHUB");
    make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
    inv.msi_count_state = NAGI_PHX_MSI_COUNT_LINE_OR_INVALID;
    EXPECT(nagi_phx_validate_inventory(&inv) == NAGI_PHX_ERR_MSI_COUNT, "NEG_INV_LINE_MSI");
    make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
    inv.msi_count_state = NAGI_PHX_MSI_COUNT_VERIFIED;
    inv.msi_message_count = 4u;
    EXPECT(nagi_phx_validate_inventory(&inv) == NAGI_PHX_ERR_MSI_COUNT, "NEG_INV_MULTI_MSI");
    make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
    inv.msi_count_state = (NagiPhxMsiCountState)3;
    EXPECT(nagi_phx_validate_inventory(&inv) == NAGI_PHX_ERR_MSI_COUNT, "NEG_INV_UNDEFINED_MSI_STATE_3");
    make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
    inv.rmmio_remap_offset = 3ULL; /* misaligned */
    EXPECT(nagi_phx_validate_inventory(&inv) == NAGI_PHX_ERR_INVALID, "NEG_INV_MISALIGNED_HDP_REMAP");
    make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
    inv.rmmio_remap_offset = 0xFFFFFFFCULL; /* u32+4 wrap to 0 */
    inv.bar5_mmio_len = 0x100000010ULL;
    EXPECT(nagi_phx_validate_inventory(&inv) == NAGI_PHX_ERR_INVALID, "NEG_INV_HDP_REMAP_U32_WRAP");
    make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
    inv.vm_block_size = 4u; /* < 9 would underflow block_size - 9 */
    EXPECT(nagi_phx_validate_inventory(&inv) == NAGI_PHX_ERR_INVALID, "NEG_INV_VM_BLOCK_SIZE_UNDERFLOW");
    make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
    inv.vm_num_level = 4u; /* > 3 truncates 2-bit PAGE_TABLE_DEPTH */
    EXPECT(nagi_phx_validate_inventory(&inv) == NAGI_PHX_ERR_INVALID, "NEG_INV_VM_NUM_LEVEL_OVERFLOW");
    make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
    inv.gart_pd_addr = 0x0000000800400001ULL; /* unaligned / pre-encoded bit 0 MUST be rejected */
    EXPECT(nagi_phx_validate_inventory(&inv) == NAGI_PHX_ERR_INVALID, "NEG_INV_GART_PD_UNALIGNED");
    make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
    inv.vm_max_pfn = (1ULL << 36) + 1ULL; /* exceeds GFX11 48-bit VA limit */
    EXPECT(nagi_phx_validate_inventory(&inv) == NAGI_PHX_ERR_INVALID, "NEG_INV_VM_MAX_PFN_OVERFLOW");
    make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
    inv.rmmio_remap_offset = 0ULL; /* allowed in M3 validate, refused in adapter_create */
    init_host_ops(hostA, &opsA);
    EXPECT(nagi_phx_validate_inventory(&inv) == NAGI_PHX_OK &&
           nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_ERR_INVALID,
           "NEG_CREATE_ZERO_HDP_REMAP_REFUSED");

    /* UNKNOWN MSI count permitted for M3 inventory only, NEVER for IRQ/start */
    make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
    inv.msi_count_state = NAGI_PHX_MSI_COUNT_UNKNOWN;
    inv.msi_message_count = 0u;
    init_host_ops(hostA, &opsA);
    EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK, "INV_UNKNOWN_MSI_ALLOWED");
    EXPECT(hostA->event_count == 0u, "ADAPTER_CREATE_ZERO_MMIO");
    EXPECT(nagi_phx_irq_validate_msi(a) == NAGI_PHX_ERR_MSI_COUNT, "NEG_UNKNOWN_MSI_REFUSED_FOR_IRQ");
    EXPECT(nagi_phx_order_start(a) == NAGI_PHX_ERR_MSI_COUNT, "NEG_UNKNOWN_MSI_REFUSED_FOR_START");
    nagi_phx_adapter_destroy(a);
    a = NULL;

    /* ---- 2. Bare-metal APU HDP skip vs direct MMIO HDP + NBIO posting read ---- */
    make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
    init_host_ops(hostA, &opsA);
    EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK, "CREATE_APU");
    EXPECT(nagi_phx_addr_flush_hdp_device(a) == NAGI_PHX_OK && hostA->event_count == 0u, "APU_DEVICE_HDP_NOOP");
    EXPECT(nagi_phx_addr_flush_hdp_direct(a) == NAGI_PHX_OK && hostA->event_count >= 2u &&
           hostA->events[0].is_write && !hostA->events[1].is_write, "DIRECT_HDP_PLUS_NBIO_POSTING_READ");
    nagi_phx_adapter_destroy(a);
    a = NULL;

    inv.is_passthrough = true;
    init_host_ops(hostA, &opsA);
    EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK, "CREATE_PASSTHROUGH");
    EXPECT(nagi_phx_addr_flush_hdp_device(a) == NAGI_PHX_OK && hostA->event_count >= 2u, "PASSTHROUGH_DEVICE_HDP_FLUSHES");
    nagi_phx_adapter_destroy(a);
    a = NULL;

    /* ---- 3. GART recovery & pre-hub refusal ---- */
    make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
    init_host_ops(hostA, &opsA);
    hostA->gart_recover_rc = NAGI_PHX_ERR_GART_LOSS;
    EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK, "CREATE_GART_LOSS");
    uint32_t ev_before = hostA->event_count;
    int gmc_rc = nagi_phx_addr_gmc_hw_init(a);
    NagiPhxStatus st;
    nagi_phx_get_status(a, &st);
    EXPECT(gmc_rc == NAGI_PHX_ERR_GART_LOSS && st.gart_recover_calls == 1u &&
           st.gart_recover_error == NAGI_PHX_ERR_GART_LOSS && hostA->event_count == ev_before,
           "NEG_GART_LOSS_ABORTS_BEFORE_MMHUB_WRITES");
    hostA->gart_recover_rc = NAGI_PHX_OK;
    /* Verify noretry=1 (MMVM_CONTEXT1_CNTL bit 0 ENABLE=1, bit 7 RETRY_PERMISSION_OR_INVALID_PAGE_FAULT=0),
     * GFX11 AMDGPU_PTE_VALID (bit 0) programmed into MMVM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32,
     * drm_* logs reach ops.log_msg (adev->ddev.dev initialized), and zero timeout error logs. */
    EXPECT(nagi_phx_addr_gmc_hw_init(a) == NAGI_PHX_OK && hostA->event_count > 10u &&
           hostA->error_logs == 0u && hostA->total_logs > 0u &&
           hostA->regs[0x24080u + 0x07ABu] == ((uint32_t)inv.gart_pd_addr | 1u) &&
           hostA->regs[0x24080u + 0x07ACu] == (uint32_t)(inv.gart_pd_addr >> 32) &&
           hostA->regs[0x24080u + 0x08EFu] > hostA->regs[0x24080u + 0x08EEu] &&
           hostA->regs[0x24080u + 0x08F1u] == (uint32_t)(inv.vram_start >> 18) &&
           (hostA->regs[0x24080u + 0x0741u] & 0x01u) == 0x01u &&
           (hostA->regs[0x24080u + 0x0741u] & 0x80u) == 0u,
           "POS_GMC_HW_INIT_RECOVER_OK_NORETRY1_PTE_VALID_AND_DRM_LOGS");
    EXPECT(nagi_phx_addr_gmc_resume(a) == NAGI_PHX_OK && hostA->error_logs == 0u, "POS_GMC_RESUME_OK");
    EXPECT(nagi_phx_addr_gmc_sw_fini(a) == NAGI_PHX_OK && hostA->release_bos_calls >= 1u, "POS_GMC_SW_FINI_RELEASES_BOS");
    nagi_phx_adapter_destroy(a);
    a = NULL;
    /* Verify nagi_phx_addr_gmc_resume on a freshly created adapter (before gmc_hw_init) never derefs NULL vmhub_funcs. */
    init_host_ops(hostA, &opsA);
    EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK &&
           nagi_phx_addr_gmc_resume(a) == NAGI_PHX_OK && hostA->error_logs == 0u,
           "POS_GMC_RESUME_COLD_ADAPTER_NO_NULL_DEREF");
    nagi_phx_adapter_destroy(a);
    a = NULL;
    /* Verify inv.gart_pd_in_system = true encodes AMDGPU_PTE_VALID | AMDGPU_PTE_SYSTEM | AMDGPU_PTE_SNOOPED (0x7). */
    {
        NagiPhxInventory inv_sys = inv;
        inv_sys.gart_pd_in_system = true;
        inv_sys.gart_pd_addr = 0x0000000123450000ULL;
        init_host_ops(hostA, &opsA);
        EXPECT(nagi_phx_adapter_create(&inv_sys, &opsA, &a) == NAGI_PHX_OK &&
               nagi_phx_addr_gmc_hw_init(a) == NAGI_PHX_OK &&
               hostA->regs[0x24080u + 0x07ABu] == ((uint32_t)inv_sys.gart_pd_addr | 0x7u) &&
               hostA->regs[0x24080u + 0x07ACu] == (uint32_t)(inv_sys.gart_pd_addr >> 32),
               "POS_GMC_GART_PD_IN_SYSTEM_SETS_VALID_SYSTEM_SNOOPED");
        nagi_phx_adapter_destroy(a);
        a = NULL;
    }
    /* Negative controls for Patch 0002:
     * (a) Withhold ENG17 ACK during gmc_v11_0_hw_init(): MUST propagate NAGI_PHX_ERR_TIMEOUT (-110)
     *     and stay strictly <= 50 us under spinlock.
     * (b) Withhold ENG17 SEM during gmc_v11_0_hw_init() and gmc_v11_0_resume(): MUST propagate
     *     NAGI_PHX_ERR_TIMEOUT (-110), issue ZERO REQ write, issue ZERO SEM release write,
     *     and stay strictly <= 50 us under spinlock. */
    {
        init_host_ops(hostA, &opsA);
        hostA->withhold_tlb_ack = true;
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK &&
               nagi_phx_addr_gmc_hw_init(a) == NAGI_PHX_ERR_TIMEOUT &&
               hostA->stall_us_total > 0u &&
               hostA->max_stall_us_at_dispatch <= 50u &&
               hostA->trap_calls == 0u,
               "NEG_PATCH0002_GMC_ACK_TIMEOUT_PROPAGATED_AND_BOUNDED_50US");
        hostA->withhold_tlb_ack = false;
        nagi_phx_adapter_destroy(a);
        a = NULL;

        init_host_ops(hostA, &opsA);
        hostA->withhold_tlb_sem = true;
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK, "CREATE_PATCH0002_SEM_DENY");
        int sem_hw_rc = nagi_phx_addr_gmc_hw_init(a);
        int sem_res_rc = nagi_phx_addr_gmc_resume(a);
        bool saw_req_or_sem_release = false;
        uint32_t eng17_sem = hostA->mmhub_base1 + 0x0751u + 17u;
        uint32_t eng17_req = hostA->mmhub_base1 + 0x0774u;
        for (uint32_t i = 0u; i < hostA->event_count; i++) {
            if (hostA->events[i].is_write &&
                (hostA->events[i].reg == eng17_req || hostA->events[i].reg == eng17_sem)) {
                saw_req_or_sem_release = true;
            }
        }
        EXPECT(sem_hw_rc == NAGI_PHX_ERR_TIMEOUT &&
               sem_res_rc == NAGI_PHX_ERR_TIMEOUT &&
               !saw_req_or_sem_release &&
               hostA->stall_us_total > 0u &&
               hostA->max_stall_us_at_dispatch <= 50u &&
               hostA->trap_calls == 0u,
               "NEG_PATCH0002_GMC_SEM_TIMEOUT_NO_REQ_NO_RELEASE_PROPAGATES_ETIMEDOUT");
        hostA->withhold_tlb_sem = false;
        nagi_phx_adapter_destroy(a);
        a = NULL;

        /* (c) Full nagi_phx_order_start() under ENG17 SEM denial and ACK denial: MUST fail at STEP_GMC
         * with NAGI_PHX_ERR_TIMEOUT (-110), unwind 3/3 acquired steps, and emit ZERO SMU writes. */
        init_host_ops(hostA, &opsA);
        hostA->withhold_tlb_sem = true;
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK, "CREATE_ORDER_START_SEM_DENY");
        int ord_sem_rc = nagi_phx_order_start(a);
        NagiPhxStatus ord_st;
        NagiPhxAcquireJournal ord_j;
        nagi_phx_get_status(a, &ord_st);
        nagi_phx_get_journal(a, &ord_j);
        bool ord_saw_req_or_sem = false;
        for (uint32_t i = 0u; i < hostA->event_count; i++) {
            if (hostA->events[i].is_write &&
                (hostA->events[i].reg == eng17_req || hostA->events[i].reg == eng17_sem)) {
                ord_saw_req_or_sem = true;
            }
        }
        EXPECT(ord_sem_rc == NAGI_PHX_ERR_TIMEOUT &&
               !ord_st.started &&
               ord_st.last_error == NAGI_PHX_ERR_TIMEOUT &&
               ord_j.failed_step == (int32_t)NAGI_PHX_STEP_GMC &&
               ord_j.acquire_count == 3u &&
               ord_j.unwind_count == 3u &&
               hostA->smu_msg_writes == 0u &&
               !ord_saw_req_or_sem &&
               hostA->regs[0x24080u + 0x0740u] == 0u &&
               hostA->regs[0x24080u + 0x0741u] == 0u &&
               hostA->max_stall_us_at_dispatch <= 50u &&
               hostA->trap_calls == 0u,
               "NEG_ORDER_START_GMC_SEM_TIMEOUT_UNWINDS_ZERO_SMU");
        hostA->withhold_tlb_sem = false;
        nagi_phx_adapter_destroy(a);
        a = NULL;

        init_host_ops(hostA, &opsA);
        hostA->withhold_tlb_ack = true;
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK, "CREATE_ORDER_START_ACK_DENY");
        int ord_ack_rc = nagi_phx_order_start(a);
        nagi_phx_get_status(a, &ord_st);
        nagi_phx_get_journal(a, &ord_j);
        EXPECT(ord_ack_rc == NAGI_PHX_ERR_TIMEOUT &&
               !ord_st.started &&
               ord_st.last_error == NAGI_PHX_ERR_TIMEOUT &&
               ord_j.failed_step == (int32_t)NAGI_PHX_STEP_GMC &&
               ord_j.acquire_count == 3u &&
               ord_j.unwind_count == 3u &&
               hostA->smu_msg_writes == 0u &&
               hostA->regs[0x24080u + 0x0740u] == 0u &&
               hostA->regs[0x24080u + 0x0741u] == 0u &&
               hostA->max_stall_us_at_dispatch <= 50u &&
               hostA->trap_calls == 0u,
               "NEG_ORDER_START_GMC_ACK_TIMEOUT_UNWINDS_ZERO_SMU");
        hostA->withhold_tlb_ack = false;
        nagi_phx_adapter_destroy(a);
        a = NULL;

        /* (d) Late MMIO allowlist trap inside STEP_GMC (regMMVM_L2_PROTECTION_FAULT_CNTL) and
         * STEP_GFXHUB (regGCVM_INVALIDATE_ENG0_ADDR_RANGE_LO32) MUST tear down already-enabled
         * MMHUB/GFXHUB VM contexts cleanly while preserving NAGI_PHX_ERR_ALLOWLIST. */
        init_host_ops(hostA, &opsA);
        hostA->deny_write_reg = 0x24080u + 0x0708u; /* regMMVM_L2_PROTECTION_FAULT_CNTL */
        hostA->deny_write_armed = true;
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK, "CREATE_ORDER_GMC_TRAP_UNWIND");
        int gmc_trap_rc = nagi_phx_order_start(a);
        EXPECT(gmc_trap_rc == NAGI_PHX_ERR_ALLOWLIST &&
               hostA->regs[0x24080u + 0x0740u] == 0u &&
               hostA->regs[0x24080u + 0x0741u] == 0u &&
               hostA->smu_msg_writes == 0u,
               "NEG_ORDER_START_GMC_LATE_ALLOWLIST_TRAP_DISABLES_MMHUB");
        hostA->deny_write_armed = false;
        nagi_phx_adapter_destroy(a);
        a = NULL;

        init_host_ops(hostA, &opsA);
        hostA->deny_write_reg = 0x1260u + 0x16CFu; /* regGCVM_INVALIDATE_ENG0_ADDR_RANGE_LO32 */
        hostA->deny_write_armed = true;
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK, "CREATE_ORDER_GFXHUB_TRAP_UNWIND");
        int gfx_trap_rc = nagi_phx_order_start(a);
        EXPECT(gfx_trap_rc == NAGI_PHX_ERR_ALLOWLIST &&
               hostA->regs[0x1260u + 0x1688u] == 0u &&
               hostA->regs[0x1260u + 0x1689u] == 0u,
               "NEG_ORDER_START_GFXHUB_LATE_ALLOWLIST_TRAP_DISABLES_GFXHUB");
        hostA->deny_write_armed = false;
        nagi_phx_adapter_destroy(a);
        a = NULL;
    }

    /* ---- 4. vm_inv_eng vs context VMIDs 1..7 & TLB PTE/PDE bits ---- */
    make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
    init_host_ops(hostA, &opsA);
    EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK, "CREATE_VM_ENG");
    uint32_t e0 = 99u, e1 = 99u, e2 = 99u, e3 = 99u;
    EXPECT(nagi_phx_addr_alloc_vm_inv_eng(a, NAGI_PHX_HUB_GFX0, &e0) == NAGI_PHX_OK &&
           nagi_phx_addr_alloc_vm_inv_eng(a, NAGI_PHX_HUB_GFX0, &e1) == NAGI_PHX_OK &&
           nagi_phx_addr_alloc_vm_inv_eng(a, NAGI_PHX_HUB_GFX0, &e2) == NAGI_PHX_OK &&
           nagi_phx_addr_alloc_vm_inv_eng(a, NAGI_PHX_HUB_GFX0, &e3) == NAGI_PHX_OK &&
           e0 == 0u && e1 == 1u && e2 == 4u && e3 == 6u,
           "VM_INV_ENG_MES_SKIPS_5_GIVES_0_1_4_6");
    uint32_t vmid = 0u;
    for (uint32_t i = 1u; i <= 7u; i++) {
        EXPECT(nagi_phx_addr_alloc_vmid(a, &vmid) == NAGI_PHX_OK && vmid == i, "VMID_ALLOC_1_TO_7");
    }
    EXPECT(nagi_phx_addr_alloc_vmid(a, &vmid) == NAGI_PHX_ERR_NOMEM, "NEG_VMID_8_RESERVED_FOR_MES");
    EXPECT(nagi_phx_addr_free_vmid(a, 8u) == NAGI_PHX_ERR_INVALID, "NEG_VMID_FREE_OUT_OF_RANGE");
    EXPECT(nagi_phx_addr_free_vmid(a, 3u) == NAGI_PHX_OK, "POS_VMID_FREE_3");
    EXPECT(nagi_phx_addr_mc2pa(a, inv.vram_start + 0x200000ULL) == 0x0000000800200000ULL, "MC2PA_USES_VRAM_BASE_OFFSET");

    EXPECT(nagi_phx_addr_init_nbio_mmhub(a) == NAGI_PHX_OK, "INIT_NBIO_MMHUB_FOR_TLB");
    hostA->tlb_ack_enable = true;
    hostA->tlb_ack_vmid = 3u;
    hostA->tlb_expected_req_reg = 0x24080u + 0x0763u + 4u; /* regMMVM_INVALIDATE_ENG0_REQ + 4 */
    hostA->tlb_expected_ack_reg = 0x24080u + 0x0775u + 4u; /* regMMVM_INVALIDATE_ENG0_ACK + 4 */
    hostA->regs[0x24080u + 0x0751u + 4u] = 0xDEADu;        /* sentinel cleared to 0 by semaphore release */
    hostA->tlb_last_req_val = 0u;
    EXPECT(nagi_phx_addr_flush_gpu_tlb(a, 3u, NAGI_PHX_HUB_MM0, 4u) == NAGI_PHX_OK &&
           (hostA->tlb_last_req_val & 0x00F80000u) == 0x00F80000u &&
           (hostA->tlb_last_req_val & (1u << 3)) != 0u &&
           hostA->regs[0x24080u + 0x0751u + 4u] == 0u,
           "POS_TLB_FLUSH_REAL_AMD_PTE_PDE_BITS_AND_MMHUB_SEM");
    hostA->tlb_ack_vmid = 4u; /* wrong ACK bit (engine instead of vmid) -> MUST FAIL */
    hostA->irql = NAGI_PHX_IRQL_DIRQL; /* Also verifies DIRQL poll is strictly bounded <= 50 us! */
    uint32_t ev_tlb_dirql = hostA->event_count;
    EXPECT(nagi_phx_addr_flush_gpu_tlb(a, 3u, NAGI_PHX_HUB_MM0, 4u) == NAGI_PHX_ERR_TIMEOUT &&
           (hostA->event_count - ev_tlb_dirql) <= 60u,
           "NEG_TLB_WRONG_ACK_BIT_AND_DIRQL_BOUNDED_50US");
    hostA->irql = NAGI_PHX_IRQL_PASSIVE;
    /* Also verify PASSIVE & DISPATCH spinlock-held TLB timeout NEVER stalls > 50 us per lock hold! */
    hostA->max_stall_us_at_dispatch = 0u;
    EXPECT(nagi_phx_addr_flush_gpu_tlb(a, 3u, NAGI_PHX_HUB_MM0, 4u) == NAGI_PHX_ERR_TIMEOUT &&
           hostA->max_stall_us_at_dispatch <= 50u,
           "NEG_TLB_PASSIVE_SPINLOCK_STALL_BOUNDED_50US");
    hostA->irql = NAGI_PHX_IRQL_DISPATCH;
    hostA->max_stall_us_at_dispatch = 0u;
    EXPECT(nagi_phx_addr_flush_gpu_tlb(a, 3u, NAGI_PHX_HUB_MM0, 4u) == NAGI_PHX_ERR_TIMEOUT &&
           hostA->max_stall_us_at_dispatch <= 50u,
           "NEG_TLB_DISPATCH_SPINLOCK_STALL_BOUNDED_50US");
    hostA->irql = NAGI_PHX_IRQL_PASSIVE;
    /* DIRQL lock contention negative control: pre-held invalidate_lock MUST return BUSY with zero MMIO. */
    {
        uint32_t ev_before_contend = hostA->event_count;
        EXPECT(nagi_phx_check_unimplemented_trap(a, "tlb_dirql_contended_lock_check") == NAGI_PHX_ERR_BUSY &&
               hostA->event_count == ev_before_contend,
               "NEG_TLB_DIRQL_CONTENDED_LOCK_RETURNS_BUSY_ZERO_MMIO");
    }
    /* DIRQL ISR preemption over PASSIVE spin_lock (spinlock_depth > 0) MUST reject scope (NULL). */
    EXPECT(nagi_phx_check_unimplemented_trap(a, "dirql_preempt_spinlock_scope_check") == NAGI_PHX_OK,
           "NEG_DIRQL_PREEMPTION_OVER_SPINLOCK_REJECTS_SCOPE");
    /* Unowned DISPATCH_LEVEL spin_unlock (spinlock_depth == 0) MUST trap IRQL without releasing lock or IRQL. */
    EXPECT(nagi_phx_check_unimplemented_trap(a, "spin_unlock_unowned_dispatch_check") == NAGI_PHX_ERR_IRQL &&
           strcmp(hostA->last_trap_sym, "spin_unlock") == 0,
           "NEG_SPIN_UNLOCK_UNOWNED_AT_DISPATCH_TRAPS_IRQL");
    EXPECT(nagi_phx_addr_flush_gpu_tlb(a, 8u, NAGI_PHX_HUB_MM0, 4u) == NAGI_PHX_ERR_INVALID, "NEG_TLB_MES_VMID8_REFUSED");
    EXPECT(nagi_phx_addr_flush_gpu_tlb(a, 3u, NAGI_PHX_HUB_MM0, 5u) == NAGI_PHX_ERR_INVALID, "NEG_TLB_RESERVED_ENG5_REFUSED");
    EXPECT(nagi_phx_gfx_set_power_state(a, (NagiPhxGfxPowerState)99) == NAGI_PHX_ERR_INVALID, "NEG_GFX_INVALID_POWER_ENUM");
    EXPECT(nagi_phx_gfx_check_readable(a) == NAGI_PHX_ERR_NOT_READY, "NEG_GFX_POWER_UNKNOWN_NOT_READABLE");
    EXPECT(nagi_phx_addr_init_gfxhub(a) == NAGI_PHX_ERR_NOT_READY, "NEG_GFXHUB_REFUSED_BEFORE_IMU_POWERUP");
    /* Verify GFXHUB CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32 (GC base0 0x1260 + 0x16F3) sets AMDGPU_PTE_VALID (bit 0). */
    EXPECT(nagi_phx_gfx_set_power_state(a, NAGI_PHX_GFX_POWER_ON) == NAGI_PHX_OK &&
           nagi_phx_addr_init_gfxhub(a) == NAGI_PHX_OK &&
           hostA->regs[0x1260u + 0x16F3u] == ((uint32_t)inv.gart_pd_addr | 1u) &&
           hostA->regs[0x1260u + 0x16F4u] == (uint32_t)(inv.gart_pd_addr >> 32),
           "POS_GFXHUB_CONTEXT0_PT_BASE_HAS_PTE_VALID");
    /* Negative test: denied MMHUB semaphore-release write MUST propagate ALLOWLIST error AND
     * immediately block further forward TLB / HDP flushes with zero MMIO (forward-op barrier). */
    hostA->tlb_ack_vmid = 3u;
    hostA->deny_write_reg = 0x24080u + 0x0751u + 4u;
    hostA->deny_write_armed = true;
    EXPECT(nagi_phx_addr_flush_gpu_tlb(a, 3u, NAGI_PHX_HUB_MM0, 4u) == NAGI_PHX_ERR_ALLOWLIST,
           "NEG_TLB_SEM_RELEASE_TRAP_PROPAGATED");
    hostA->deny_write_armed = false;
    {
        uint32_t ev_after_trap = hostA->event_count;
        EXPECT(nagi_phx_addr_flush_gpu_tlb(a, 3u, NAGI_PHX_HUB_MM0, 4u) == NAGI_PHX_ERR_ALLOWLIST &&
               nagi_phx_addr_flush_hdp_direct(a) == NAGI_PHX_ERR_ALLOWLIST &&
               nagi_phx_addr_flush_hdp_device(a) == NAGI_PHX_ERR_ALLOWLIST &&
               hostA->event_count == ev_after_trap,
               "NEG_FORWARD_BARRIER_BLOCKS_TLB_AND_HDP_FLUSH_ZERO_MMIO");
    }
    nagi_phx_adapter_destroy(a);
    a = NULL;
    /* Negative test: gart_pd_addr == 0 refuses addr_init_nbio_mmhub cleanly with 0 MMIO (never __fastfail). */
    make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
    inv.gart_pd_addr = 0ULL;
    init_host_ops(hostA, &opsA);
    EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK &&
           nagi_phx_addr_init_nbio_mmhub(a) == NAGI_PHX_ERR_INVALID &&
           hostA->event_count == 0u,
           "NEG_INIT_NBIO_MMHUB_ZERO_GART_PD_REFUSED_ZERO_MMIO");
    nagi_phx_adapter_destroy(a);
    a = NULL;

    /* ---- 5. Firmware manifest, RLC v2.3 (all 8 sections incl. +180/+184 rlcp & +196/+200 rlcv), MES 11.0 ---- */
    const char *const *fw_names = NULL;
    uint32_t fw_cnt = 0u;
    EXPECT(nagi_phx_fw_list(false, &fw_names, &fw_cnt) == NAGI_PHX_OK && fw_cnt == 11u &&
           strcmp(fw_names[0], "psp_13_0_4_toc.bin") == 0, "FW_LIST_11_NO_VCN");
    EXPECT(nagi_phx_fw_list(true, &fw_names, &fw_cnt) == NAGI_PHX_OK && fw_cnt == 12u, "FW_LIST_12_WITH_VCN");

    uint8_t *rlc_img = (uint8_t *)calloc(1u, 250000u);
    NagiPhxFwSection secs[16];
    uint32_t scnt = 0u;
    NagiPhxStagingPlan plan;
    wr32_le(rlc_img + 4u, 204u); wr16_le(rlc_img + 8u, 2u); wr16_le(rlc_img + 10u, 3u);
    wr32_le(rlc_img + 24u, 256u);     wr32_le(rlc_img + 20u, 90000u);
    wr32_le(rlc_img + 120u, 94208u);  wr32_le(rlc_img + 116u, 3000u);
    wr32_le(rlc_img + 136u, 98304u);  wr32_le(rlc_img + 132u, 12000u);
    wr32_le(rlc_img + 152u, 114688u); wr32_le(rlc_img + 148u, 8000u);
    wr32_le(rlc_img + 160u, 122880u); wr32_le(rlc_img + 156u, 32000u);
    wr32_le(rlc_img + 168u, 155648u); wr32_le(rlc_img + 164u, 28672u);
    /* Non-zero RLCP (+180 size, +184 off) and RLCV (+196 size, +200 off) per amdgpu_ucode.h:276-286 */
    wr32_le(rlc_img + 176u, 0xCAFEu); /* rlcp_feature_version (must NOT be mistaken for size!) */
    wr32_le(rlc_img + 180u, 4096u);   wr32_le(rlc_img + 184u, 188416u);
    wr32_le(rlc_img + 192u, 0xBEEFu); /* rlcv_feature_version */
    wr32_le(rlc_img + 196u, 4096u);   wr32_le(rlc_img + 200u, 192512u);
    EXPECT(nagi_phx_fw_enumerate_rlc(rlc_img, 250000u, secs, 16u, &scnt) == NAGI_PHX_OK &&
           scnt == 8u &&
           secs[6].offset == 188416u && secs[6].size == 4096u && secs[6].psp_fw_type == 25u &&
           secs[7].offset == 192512u && secs[7].size == 4096u && secs[7].psp_fw_type == 7u &&
           nagi_phx_fw_plan_staging(secs, scnt, &plan) == NAGI_PHX_OK &&
           plan.total_aligned_bytes == 184320u && plan.mode == NAGI_PHX_STAGING_FIXED_2M,
           "RLC_V23_ALL_8_SECTIONS_EXACT_OFFSETS");

    NagiPhxFwSection phx_vcn[3] = { {0u, 1662976u, 1u}, {0u, 352256u, 50u}, {0u, 397312u, 40u} };
    EXPECT(nagi_phx_fw_plan_staging(phx_vcn, 3u, &plan) == NAGI_PHX_OK &&
           plan.total_aligned_bytes == 2412544u && plan.mode == NAGI_PHX_STAGING_DYNAMIC_POOL,
           "STAGING_2412544B_DYNAMIC_POOL");
    wr32_le(rlc_img + 24u, 64u);
    EXPECT(nagi_phx_fw_enumerate_rlc(rlc_img, 250000u, secs, 16u, &scnt) == NAGI_PHX_ERR_INVALID, "NEG_RLC_OFFSET_IN_HDR");
    free(rlc_img);

    /* Real mes_v11_api_def.h header: type=1 (bits 0..3), opcode=2/3/8 (bits 4..11), dwsize=64 (bits 12..19) */
    uint32_t mes_pkt[64];
    NagiPhxMesLegacyQueue mq;
    memset(&mq, 0, sizeof(mq));
    mq.queue_type = 0u;
    mq.doorbell_off = 0x320u;
    mq.pipe_id = 1u;
    mq.queue_id = 2u;
    mq.vmid = 3u;
    mq.sched_version = 0x60u;
    mq.mqd_mc_addr = 0x80000000ULL;
    mq.wptr_mc_addr = 0x80010000ULL;
    EXPECT(nagi_phx_queue_mes_build_map_legacy(&mq, mes_pkt) == NAGI_PHX_OK &&
           (mes_pkt[0] & 0xFu) == 1u && ((mes_pkt[0] >> 4) & 0xFFu) == 2u && ((mes_pkt[0] >> 12) & 0xFFu) == 64u,
           "MES11_ADD_QUEUE_REAL_API_HEADER");
    /* Unmap with sched_version=0x60 but is_reset_action=false MUST set unmap_legacy_queue (bit 3), NOT remove_queue_after_reset (bit 4) */
    mq.is_reset_action = false;
    EXPECT(nagi_phx_queue_mes_build_unmap_legacy(&mq, mes_pkt) == NAGI_PHX_OK &&
           (mes_pkt[0] & 0xFu) == 1u && ((mes_pkt[0] >> 4) & 0xFFu) == 3u &&
           ((mes_pkt[4] & (1u << 3)) != 0u) && ((mes_pkt[4] & (1u << 4)) == 0u),
           "MES11_UNMAP_NONRESET_CLEARS_AFTER_RESET_BIT");
    mq.is_reset_action = true;
    mq.sched_version = 0x105u; /* (0x105 & 0xFFF) >= 0x60 -> BOTH unmap_legacy_queue AND remove_queue_after_reset set */
    EXPECT(nagi_phx_queue_mes_build_unmap_legacy(&mq, mes_pkt) == NAGI_PHX_OK &&
           ((mes_pkt[4] & (1u << 3)) != 0u) && ((mes_pkt[4] & (1u << 4)) != 0u),
           "MES11_UNMAP_RESET_V105_SETS_BOTH_UNMAP_AND_AFTER_RESET");
    mq.sched_version = 0x1005u; /* (0x1005 & 0xFFF) == 0x05 < 0x60 -> unmap_legacy_queue=1, remove_queue_after_reset=0 */
    EXPECT(nagi_phx_queue_mes_build_unmap_legacy(&mq, mes_pkt) == NAGI_PHX_OK &&
           ((mes_pkt[4] & (1u << 3)) != 0u) && ((mes_pkt[4] & (1u << 4)) == 0u),
           "MES11_UNMAP_RESET_V1005_MASK_0XFFF_CLEARS_AFTER_RESET");
    /* Reset GFX requires mqd/wptr -> sets reset_legacy_gfx (bit 3) */
    EXPECT(nagi_phx_queue_mes_build_reset_legacy(&mq, mes_pkt) == NAGI_PHX_OK &&
           (mes_pkt[0] & 0xFu) == 1u && ((mes_pkt[0] >> 4) & 0xFFu) == 8u &&
           ((mes_pkt[1] & (1u << 3)) != 0u),
           "MES11_RESET_GFX_LEGACY_LP_FIELDS");
    mq.mqd_mc_addr = 0ULL;
    EXPECT(nagi_phx_queue_mes_build_reset_legacy(&mq, mes_pkt) == NAGI_PHX_ERR_INVALID,
           "NEG_MES11_RESET_GFX_MISSING_MQD_REFUSED");
    mq.mqd_mc_addr = 0x80000000ULL;
    mq.vmid = 8u; /* MES-reserved VMID 8..15 rejected */
    EXPECT(nagi_phx_queue_mes_build_reset_legacy(&mq, mes_pkt) == NAGI_PHX_ERR_INVALID,
           "NEG_MES11_RESET_GFX_VMID8_REFUSED");
    mq.vmid = 3u;
    mq.queue_type = 9u;
    EXPECT(nagi_phx_queue_mes_build_map_legacy(&mq, mes_pkt) == NAGI_PHX_ERR_INVALID,
           "NEG_MES11_BAD_QUEUE_TYPE");

    uint32_t raw_iv[8] = { (3u << 24) | (2u << 16) | (0xB5u << 8) | 0x0Au, 0x11223344u, 0x00005566u, 0u, 0u, 0u, 0u, 0u };
    uint32_t cid = 0u, sid = 0u, rid = 0u, iv_vmid = 0u;
    uint64_t ts = 0ULL;
    EXPECT(nagi_phx_irq_decode_iv(raw_iv, &cid, &sid, &rid, &iv_vmid, &ts) == NAGI_PHX_OK &&
           cid == 0x0Au && sid == 0xB5u && rid == 2u && iv_vmid == 3u && ts == 0x0000556611223344ULL,
           "IH6_DECODE_IV");

    /* ---- 6. IRQL traps, Doorbell BAR2 bounds, Bucket F traps, GFXOFF underflow ---- */
    make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
    init_host_ops(hostA, &opsA);
    EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK, "CREATE_TRAPS");
    hostA->irql = NAGI_PHX_IRQL_DISPATCH;
    EXPECT(nagi_phx_check_sleep_irql(a, 1u) == NAGI_PHX_ERR_IRQL &&
           strcmp(hostA->last_trap_sym, "msleep") == 0, "NEG_MSLEEP_AT_DISPATCH_TRAPS");
    /* Thread scopes are strictly PASSIVE-only (refuses Windows DPC entry at DISPATCH_LEVEL). */
    EXPECT(nagi_phx_check_unimplemented_trap(a, "amdgpu_device_mode1_reset") == NAGI_PHX_ERR_IRQL &&
           strcmp(hostA->last_trap_sym, "nagi_phx_scope_enter") == 0,
           "NEG_SCOPE_ENTER_AT_DISPATCH_TRAPS_IRQL");
    hostA->irql = NAGI_PHX_IRQL_PASSIVE;
    EXPECT(nagi_phx_check_sleep_irql(a, 1u) == NAGI_PHX_OK && hostA->sleep_calls >= 1u, "POS_MSLEEP_AT_PASSIVE_OK");
    /* Negative test: missing sleep_ms callback MUST trap NAGI_PHX_ERR_NOTSUPP (never silent success!). */
    nagi_phx_adapter_destroy(a);
    a = NULL;
    init_host_ops(hostA, &opsA);
    opsA.sleep_ms = NULL;
    EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK &&
           nagi_phx_check_sleep_irql(a, 1u) == NAGI_PHX_ERR_NOTSUPP &&
           strcmp(hostA->last_trap_sym, "msleep") == 0,
           "NEG_MSLEEP_NULL_CB_TRAPS_NOTSUPP");
    nagi_phx_adapter_destroy(a);
    a = NULL;
    init_host_ops(hostA, &opsA);
    EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK, "RECREATE_TRAPS_WITH_SLEEP");

    EXPECT(nagi_phx_check_doorbell_bounds(a, 0x320u, 0x5678u) == NAGI_PHX_OK && hostA->doorbell_writes == 1u,
           "POS_DOORBELL_0x320_RDNA3_ALLOWED");
    EXPECT(nagi_phx_check_doorbell_bounds(a, (uint32_t)(inv.bar2_doorbell_len / 4u), 0x1234u) == NAGI_PHX_ERR_ALLOWLIST &&
           hostA->doorbell_writes == 1u && strcmp(hostA->last_trap_sym, "amdgpu_mm_wdoorbell") == 0,
           "NEG_DOORBELL_OOB_REJECTED_ZERO_WRITES");
    /* 64-bit doorbell at last dword (byte_off + 8 > bar2_doorbell_len) MUST trap with zero write. */
    uint32_t db64_before = hostA->doorbell_writes;
    EXPECT(nagi_phx_check_unimplemented_trap(a, "amdgpu_mm_wdoorbell64_oob") == NAGI_PHX_ERR_ALLOWLIST &&
           hostA->doorbell_writes == db64_before &&
           strcmp(hostA->last_trap_sym, "amdgpu_mm_wdoorbell64") == 0,
           "NEG_DOORBELL64_OOB_REJECTED_ZERO_WRITES");

    const char *trap_syms[] = {
        "amdgpu_device_mode1_reset",
        "imu_v11_0_3_program_rlc_ram",
        "xgpu_nv_mailbox_get_irq",
        "amdgpu_gfx_kiq_init",
        "xa_load",
        "nbio_sdma_doorbell_range"
    };
    for (size_t i = 0; i < sizeof(trap_syms) / sizeof(trap_syms[0]); i++) {
        uint32_t before_t = hostA->trap_calls;
        hostA->last_trap_sym[0] = '\0';
        int trc = nagi_phx_check_unimplemented_trap(a, trap_syms[i]);
        EXPECT(trc != NAGI_PHX_OK && hostA->trap_calls > before_t && hostA->last_trap_sym[0] != '\0',
               trap_syms[i]);
    }
    /* Negative test: GFXOFF control on unstarted adapter MUST refuse NOT_READY with zero MMIO. */
    uint32_t ev_unstarted_gfxoff = hostA->event_count;
    EXPECT(nagi_phx_gfx_off_control(a, false) == NAGI_PHX_ERR_NOT_READY &&
           hostA->event_count == ev_unstarted_gfxoff,
           "NEG_GFXOFF_UNSTARTED_REFUSED_ZERO_MMIO");
    /* Positive test: >32 workitems reclaimed via cancel_work_sync AND >32 recurring re-queues without
     * intermediate cancel, with ZERO same-arg re-submission before cancel_work_sync (2-slot ping-pong). */
    uint32_t traps_before_wi = hostA->trap_calls;
    EXPECT(nagi_phx_check_workitem_reclaim(a, 40u) == NAGI_PHX_OK &&
           hostA->work_scheduled == 80u && hostA->work_cancelled >= 80u &&
           hostA->same_arg_without_cancel == 0u &&
           hostA->trap_calls == traps_before_wi,
           "POS_WORKITEM_RECLAIM_AND_RECURRING_REQUEUE_40X_ZERO_ARG_REUSE_RACE");
    /* Async deferred workitem test: queued work deduplicates on re-queue and cancels cleanly. */
    hostA->defer_work = true;
    hostA->pending_work_arg = NULL;
    uint32_t sched_before_async = hostA->work_scheduled;
    uint32_t cancel_before_async = hostA->work_cancelled;
    EXPECT(nagi_phx_check_workitem_reclaim(a, 4u) == NAGI_PHX_OK &&
           hostA->work_scheduled == sched_before_async + 5u &&
           hostA->work_cancelled >= cancel_before_async + 5u &&
           hostA->pending_work_arg == NULL &&
           hostA->trap_calls == traps_before_wi,
           "POS_WORKITEM_ASYNC_DEFER_DEDUP_AND_CANCEL_SYNC");
    hostA->defer_work = false;
    /* Negative test: asymmetric allocator/firmware callbacks without matching teardown MUST be refused. */
    {
        NagiPhxHostOps bad_ops = opsA;
        NagiPhxAdapter *bad_a = NULL;
        bad_ops.alloc_dma_bo = host_dummy_alloc_dma;
        bad_ops.free_dma_bo = NULL;
        EXPECT(nagi_phx_adapter_create(&inv, &bad_ops, &bad_a) == NAGI_PHX_ERR_INVALID && bad_a == NULL,
               "NEG_CREATE_ASYMMETRIC_DMA_BO_CALLBACKS_REFUSED");
        bad_ops = opsA;
        bad_ops.load_firmware = host_dummy_req_fw;
        bad_ops.release_firmware = NULL;
        EXPECT(nagi_phx_adapter_create(&inv, &bad_ops, &bad_a) == NAGI_PHX_ERR_INVALID && bad_a == NULL,
               "NEG_CREATE_ASYMMETRIC_FW_CALLBACKS_REFUSED");
    }
    uint32_t cat_cnt = 0u;
    const NagiPhxServiceDesc *cat = nagi_phx_service_catalog(&cat_cnt);
    bool cat_invariants_ok = (cat != NULL && cat_cnt == 271u);
    for (uint32_t i = 0u; cat_invariants_ok && i < cat_cnt; i++) {
        if (!cat[i].name || cat[i].name[0] == '\0' ||
            !cat[i].owner || cat[i].owner[0] == '\0' ||
            cat[i].bucket < 'A' || cat[i].bucket > 'F' ||
            cat[i].max_irql > NAGI_PHX_IRQL_DIRQL ||
            (cat[i].may_wait && cat[i].max_irql >= NAGI_PHX_IRQL_DISPATCH)) {
            cat_invariants_ok = false;
        }
    }
    EXPECT(cat_invariants_ok, "SERVICE_CATALOG_EXACT_271_AND_ALL_INVARIANTS");
    nagi_phx_adapter_destroy(a);
    a = NULL;

    /* ---- 7. Order start (real SMU 13.0.4 MP1 mailbox MMIO) + exact 1x reverse unwind + 0 traps! ---- */
    make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
    init_host_ops(hostA, &opsA);
    hostA->gart_recover_rc = NAGI_PHX_ERR_GART_LOSS;
    EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK, "CREATE_ORDER_UNWIND");
    EXPECT(nagi_phx_order_start(a) == NAGI_PHX_ERR_GART_LOSS && hostA->trap_calls == 0u, "ORDER_START_FAILS_AT_GMC_ZERO_TRAPS");
    NagiPhxAcquireJournal j;
    nagi_phx_get_journal(a, &j);
    EXPECT(j.failed_step == NAGI_PHX_STEP_GMC && j.acquire_count == 3u && j.unwind_count == 3u &&
           j.unwound_mask == j.acquired_mask &&
           j.unwind_order[0] == NAGI_PHX_STEP_MMHUB &&
           j.unwind_order[1] == NAGI_PHX_STEP_NBIO &&
           j.unwind_order[2] == NAGI_PHX_STEP_INVENTORY,
           "ORDER_UNWIND_EXACT_REVERSE_1X");
    /* Negative test: SMU 13.0.4 rejects EnableGfxImu -> fails at STEP_SMU, unwinds IH->GMC->MMHUB->NBIO->INV with 0 traps! */
    hostA->gart_recover_rc = NAGI_PHX_OK;
    hostA->smu_fail = true;
    EXPECT(nagi_phx_order_start(a) != NAGI_PHX_OK && hostA->smu_msg_writes >= 1u && hostA->trap_calls == 0u,
           "NEG_ORDER_START_SMU_REJECT_UNWINDS_ZERO_TRAPS");
    nagi_phx_get_journal(a, &j);
    EXPECT(j.failed_step == NAGI_PHX_STEP_SMU && j.acquire_count == 5u && j.unwind_count == 5u &&
           j.unwound_mask == j.acquired_mask &&
           j.unwind_order[0] == NAGI_PHX_STEP_IH && j.unwind_order[1] == NAGI_PHX_STEP_GMC &&
           j.unwind_order[2] == NAGI_PHX_STEP_MMHUB && j.unwind_order[3] == NAGI_PHX_STEP_NBIO &&
           j.unwind_order[4] == NAGI_PHX_STEP_INVENTORY,
           "NEG_SMU_REJECT_UNWIND_EXACT_REVERSE_1X");
    hostA->smu_fail = false;
    hostA->error_logs = 0u; /* clear expected SMU error log from negative reject test above */
    hostA->regs[hostA->smu_resp_reg] = 1u;
    uint32_t smu_before = hostA->smu_msg_writes;
    EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK && hostA->smu_msg_writes > smu_before && hostA->trap_calls == 0u,
           "ORDER_START_FULL_OK_REAL_SMU_ZERO_TRAPS");
    EXPECT(nagi_phx_order_start(a) == NAGI_PHX_ERR_BUSY, "NEG_ORDER_DOUBLE_START_REFUSED");
    EXPECT(nagi_phx_gfx_check_readable(a) == NAGI_PHX_OK, "GFX_READABLE_AFTER_START");
    EXPECT(nagi_phx_gfx_off_control(a, true) == NAGI_PHX_ERR_INVALID, "NEG_GFXOFF_UNDERFLOW_TRAPS");
    hostA->trap_calls = 0u; /* clear expected underflow trap */
    smu_before = hostA->smu_msg_writes;
    EXPECT(nagi_phx_order_modern_standby_enter(a) == NAGI_PHX_OK && hostA->smu_msg_writes > smu_before &&
           hostA->trap_calls == 0u && nagi_phx_gfx_check_readable(a) == NAGI_PHX_ERR_NOT_READY, "S0IX_NOT_READABLE");
    uint32_t s0ix_ev = hostA->event_count;
    EXPECT(nagi_phx_gfx_off_control(a, false) == NAGI_PHX_ERR_NOT_READY && hostA->event_count == s0ix_ev,
           "NEG_GFXOFF_S0IX_REFUSED_ZERO_MMIO");
    smu_before = hostA->smu_msg_writes;
    EXPECT(nagi_phx_order_modern_standby_exit(a) == NAGI_PHX_OK && hostA->smu_msg_writes > smu_before &&
           hostA->trap_calls == 0u && nagi_phx_gfx_check_readable(a) == NAGI_PHX_ERR_NOT_READY, "S0IX_EXIT_UNKNOWN_UNTIL_RECHECKED");
    smu_before = hostA->smu_msg_writes;
    EXPECT(nagi_phx_order_mode2_reset(a) == NAGI_PHX_OK && hostA->smu_msg_writes > smu_before &&
           hostA->trap_calls == 0u && nagi_phx_gfx_check_readable(a) == NAGI_PHX_ERR_NOT_READY, "MODE2_RESET_UNKNOWN_UNTIL_RECHECKED");
    EXPECT(nagi_phx_order_d3(a) == NAGI_PHX_OK && hostA->trap_calls == 0u &&
           nagi_phx_gfx_check_readable(a) == NAGI_PHX_ERR_NOT_READY, "ORDER_D3_OK_ZERO_TRAPS");
    /* ADR 0022: zero MMIO reads or writes while in D3 across ALL MMIO/doorbell/SMU APIs,
     * and D3 -> order_stop MUST preserve D3 without disarming the D3 zero-MMIO fence! */
    uint32_t d3_ev = hostA->event_count;
    uint32_t d3_db = hostA->doorbell_writes;
    EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK &&
           nagi_phx_order_mode2_reset(a) == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_order_hibernate(a) == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_order_modern_standby_enter(a) == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_order_modern_standby_exit(a) == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_gfx_off_control(a, false) == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_addr_flush_gpu_tlb(a, 3u, NAGI_PHX_HUB_MM0, 4u) == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_addr_flush_hdp_direct(a) == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_addr_flush_hdp_device(a) == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_addr_init_nbio_mmhub(a) == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_addr_gmc_hw_init(a) == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_addr_gmc_resume(a) == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_check_doorbell_bounds(a, 0x320u, 0x5678u) == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_check_unimplemented_trap(a, "amdgpu_dpm_mode2_reset") == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_check_unimplemented_trap(a, "amdgpu_dpm_set_gfx_power_up_by_imu") == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_check_unimplemented_trap(a, "amdgpu_gfx_off_ctrl_disable") == NAGI_PHX_OK &&
           nagi_phx_check_unimplemented_trap(a, "amdgpu_irq_get_lost_access") == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_check_unimplemented_trap(a, "amdgpu_irq_put_lost_access") == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_order_mode2_reset(a) == NAGI_PHX_ERR_NOT_READY &&
           hostA->event_count == d3_ev && hostA->doorbell_writes == d3_db,
           "NEG_D3_AND_D3_STOP_REFUSE_ALL_MMIO_AND_DOORBELL_ZERO_ACCESS");
    /* Verify HIBERNATE power state also enforces zero MMIO and zero doorbell writes (ADR 0022). */
    EXPECT(nagi_phx_gfx_set_power_state(a, NAGI_PHX_GFX_POWER_HIBERNATE) == NAGI_PHX_OK, "SET_HIBERNATE_STATE");
    uint32_t hib_ev = hostA->event_count;
    uint32_t hib_db = hostA->doorbell_writes;
    EXPECT(nagi_phx_order_mode2_reset(a) == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_order_hibernate(a) == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_check_unimplemented_trap(a, "amdgpu_dpm_mode2_reset") == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_check_unimplemented_trap(a, "amdgpu_dpm_set_gfx_power_up_by_imu") == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_check_unimplemented_trap(a, "amdgpu_gfx_off_ctrl_disable") == NAGI_PHX_OK &&
           nagi_phx_check_unimplemented_trap(a, "amdgpu_irq_get_lost_access") == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_check_unimplemented_trap(a, "amdgpu_irq_put_lost_access") == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_addr_flush_gpu_tlb(a, 3u, NAGI_PHX_HUB_MM0, 4u) == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_addr_flush_hdp_direct(a) == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_check_doorbell_bounds(a, 0x320u, 0x5678u) == NAGI_PHX_ERR_NOT_READY &&
           hostA->event_count == hib_ev && hostA->doorbell_writes == hib_db,
           "NEG_HIBERNATE_STATE_REFUSES_ALL_MMIO_AND_DOORBELL_ZERO_ACCESS");
    hostA->trap_calls = 0u;
    EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK && hostA->trap_calls == 0u && hostA->error_logs == 0u,
           "ORDER_RESTART_AFTER_D3_OK");
    /* Verify failed SMU stop during order_d3 STILL returns error AND arms D3 zero-MMIO fence! */
    hostA->smu_fail = true;
    int fail_d3_rc = nagi_phx_order_d3(a);
    hostA->smu_fail = false;
    hostA->error_logs = 0u;
    uint32_t fd3_ev = hostA->event_count;
    uint32_t fd3_db = hostA->doorbell_writes;
    EXPECT(fail_d3_rc != NAGI_PHX_OK &&
           nagi_phx_order_mode2_reset(a) == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_addr_flush_hdp_direct(a) == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_check_doorbell_bounds(a, 0x320u, 0x5678u) == NAGI_PHX_ERR_NOT_READY &&
           hostA->event_count == fd3_ev && hostA->doorbell_writes == fd3_db,
           "NEG_ORDER_D3_SMU_FAIL_STILL_ARMS_ZERO_MMIO_FENCE");
    hostA->trap_calls = 0u;
    hostA->regs[hostA->smu_resp_reg] = 1u;
    EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK && hostA->trap_calls == 0u && hostA->error_logs == 0u,
           "ORDER_RESTART_AFTER_FAILED_D3_OK");
    /* Verify VMIDs & vm_inv_eng allocations reset cleanly across order_stop -> order_start! */
    {
        uint32_t eng_t = 0u, vmid_t = 0u;
        bool alloc1_ok = true, alloc2_ok = true;
        for (uint32_t k = 0u; k < 4u; k++) {
            alloc1_ok = alloc1_ok && (nagi_phx_addr_alloc_vm_inv_eng(a, NAGI_PHX_HUB_GFX0, &eng_t) == NAGI_PHX_OK);
        }
        for (uint32_t k = 0u; k < 7u; k++) {
            alloc1_ok = alloc1_ok && (nagi_phx_addr_alloc_vmid(a, &vmid_t) == NAGI_PHX_OK);
        }
        EXPECT(alloc1_ok &&
               nagi_phx_order_stop(a) == NAGI_PHX_OK &&
               nagi_phx_order_start(a) == NAGI_PHX_OK,
               "VM_ALLOC_BEFORE_STOP_AND_RESTART");
        for (uint32_t k = 0u; k < 4u; k++) {
            alloc2_ok = alloc2_ok && (nagi_phx_addr_alloc_vm_inv_eng(a, NAGI_PHX_HUB_GFX0, &eng_t) == NAGI_PHX_OK);
        }
        for (uint32_t k = 0u; k < 7u; k++) {
            alloc2_ok = alloc2_ok && (nagi_phx_addr_alloc_vmid(a, &vmid_t) == NAGI_PHX_OK);
        }
        EXPECT(alloc2_ok, "POS_VMID_AND_INV_ENG_RESET_ACROSS_STOP_START");
    }
    /* Verify pending workitems are drained across order_stop and re-enabled on order_start! */
    hostA->defer_work = true;
    hostA->pending_work_arg = NULL;
    EXPECT(nagi_phx_check_unimplemented_trap(a, "schedule_deferred_work_for_stop_drain") == NAGI_PHX_OK &&
           hostA->pending_work_arg != NULL &&
           nagi_phx_order_stop(a) == NAGI_PHX_OK &&
           hostA->pending_work_arg == NULL &&
           nagi_phx_order_start(a) == NAGI_PHX_OK &&
           nagi_phx_check_unimplemented_trap(a, "schedule_deferred_work_for_stop_drain") == NAGI_PHX_OK &&
           hostA->pending_work_arg != NULL &&
           nagi_phx_order_stop(a) == NAGI_PHX_OK &&
           hostA->pending_work_arg == NULL &&
           nagi_phx_order_start(a) == NAGI_PHX_OK,
           "POS_ORDER_STOP_DRAINS_PENDING_WORK_AND_RESTART_REOPENS_WORKS");
    hostA->defer_work = false;
    /* Verify GFXOFF disallow refcount resets cleanly across order_stop -> order_start (zero stale skip). */
    smu_before = hostA->smu_msg_writes;
    EXPECT(nagi_phx_gfx_off_control(a, false) == NAGI_PHX_OK && hostA->smu_msg_writes > smu_before,
           "GFXOFF_DISALLOW_BEFORE_STOP");
    EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK && nagi_phx_order_start(a) == NAGI_PHX_OK,
           "STOP_AND_RESTART_RESETS_GFXOFF_REFCOUNT");
    smu_before = hostA->smu_msg_writes;
    EXPECT(nagi_phx_gfx_off_control(a, false) == NAGI_PHX_OK && hostA->smu_msg_writes > smu_before,
           "GFXOFF_DISALLOW_AFTER_RESTART_SENDS_SMU_MSG");
    /* Verify S0ix enter -> S0ix exit sets gfxoff_refcount=1 (matching SMU_MSG_DisallowGfxOff) so
     * caller can symmetrically re-allow GFXOFF after confirming POWER_ON without underflow trap! */
    EXPECT(nagi_phx_order_modern_standby_enter(a) == NAGI_PHX_OK && hostA->trap_calls == 0u, "S0IX_ENTER_FOR_REFCOUNT_CHECK");
    EXPECT(nagi_phx_order_modern_standby_exit(a) == NAGI_PHX_OK && hostA->trap_calls == 0u, "S0IX_EXIT_FOR_REFCOUNT_CHECK");
    {
        NagiPhxStatus s0ix_st;
        nagi_phx_get_status(a, &s0ix_st);
        EXPECT(s0ix_st.gfxoff_refcount == 1u &&
               nagi_phx_gfx_set_power_state(a, NAGI_PHX_GFX_POWER_ON) == NAGI_PHX_OK &&
               nagi_phx_gfx_off_control(a, true) == NAGI_PHX_OK &&
               hostA->trap_calls == 0u,
               "POS_S0IX_EXIT_SETS_GFXOFF_REFCOUNT_AND_ALLOWS_CLEAN_REENABLE");
    }
    /* Verify S0ix -> Hibernate drains deferred workitems BEFORE Mode 2 reset AND sends BOTH
     * Mode 2 reset AND PrepareMp1ForUnload AND arms HIBERNATE zero-MMIO fence! */
    EXPECT(nagi_phx_order_modern_standby_enter(a) == NAGI_PHX_OK && hostA->trap_calls == 0u, "S0IX_BEFORE_HIBERNATE");
    hostA->defer_work = true;
    hostA->pending_work_arg = NULL;
    EXPECT(nagi_phx_check_unimplemented_trap(a, "schedule_deferred_work_for_stop_drain") == NAGI_PHX_OK &&
           hostA->pending_work_arg != NULL,
           "QUEUE_DEFERRED_WORK_BEFORE_HIBERNATE");
    smu_before = hostA->smu_msg_writes;
    EXPECT(nagi_phx_order_hibernate(a) == NAGI_PHX_OK &&
           hostA->pending_work_arg == NULL &&
           hostA->smu_msg_writes >= smu_before + 2u &&
           hostA->trap_calls == 0u && nagi_phx_gfx_check_readable(a) == NAGI_PHX_ERR_NOT_READY,
           "HIBERNATE_FROM_S0IX_DRAINS_WORK_MODE2_RESET_AND_MP1_UNLOAD");
    hostA->defer_work = false;
    uint32_t post_hib_ev = hostA->event_count;
    uint32_t post_hib_db = hostA->doorbell_writes;
    EXPECT(nagi_phx_order_hibernate(a) == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_order_mode2_reset(a) == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_addr_flush_hdp_direct(a) == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_check_doorbell_bounds(a, 0x320u, 0x5678u) == NAGI_PHX_ERR_NOT_READY &&
           hostA->event_count == post_hib_ev && hostA->doorbell_writes == post_hib_db,
           "NEG_POST_ORDER_HIBERNATE_ARMS_ZERO_MMIO_FENCE");
    hostA->trap_calls = 0u;
    /* Restart, stop cleanly, then verify post-stop Hibernate ALSO sends Mode 2 reset + PrepareMp1ForUnload + arms fence. */
    EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK && nagi_phx_order_stop(a) == NAGI_PHX_OK,
           "RESTART_AND_STOP_BEFORE_POST_STOP_HIBERNATE");
    smu_before = hostA->smu_msg_writes;
    EXPECT(nagi_phx_order_hibernate(a) == NAGI_PHX_OK && hostA->smu_msg_writes >= smu_before + 2u &&
           hostA->trap_calls == 0u && nagi_phx_order_mode2_reset(a) == NAGI_PHX_ERR_NOT_READY,
           "HIBERNATE_POST_STOP_MODE2_RESET_AND_MP1_UNLOAD");
    /* Verify failed SMU during order_hibernate STILL returns error AND arms HIBERNATE zero-MMIO fence. */
    EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK, "RESTART_BEFORE_FAILED_HIBERNATE");
    hostA->smu_fail = true;
    int fail_hib_rc = nagi_phx_order_hibernate(a);
    hostA->smu_fail = false;
    hostA->error_logs = 0u;
    uint32_t fhib_ev = hostA->event_count;
    uint32_t fhib_db = hostA->doorbell_writes;
    EXPECT(fail_hib_rc != NAGI_PHX_OK &&
           nagi_phx_order_mode2_reset(a) == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_addr_flush_hdp_direct(a) == NAGI_PHX_ERR_NOT_READY &&
           nagi_phx_check_doorbell_bounds(a, 0x320u, 0x5678u) == NAGI_PHX_ERR_NOT_READY &&
           hostA->event_count == fhib_ev && hostA->doorbell_writes == fhib_db,
           "NEG_ORDER_HIBERNATE_SMU_FAIL_STILL_ARMS_ZERO_MMIO_FENCE");
    /* Verify APC_LEVEL (1) is refused consistently by nagi_phx_scope_enter (direct caller without require_irql). */
    hostA->irql = NAGI_PHX_IRQL_APC;
    hostA->trap_calls = 0u;
    int apc_rc = nagi_phx_check_unimplemented_trap(a, "amdgpu_device_mode1_reset");
    hostA->irql = NAGI_PHX_IRQL_PASSIVE;
    EXPECT(apc_rc == NAGI_PHX_ERR_IRQL && hostA->trap_calls >= 1u, "NEG_SCOPE_ENTER_AT_APC_REFUSED");
    hostA->trap_calls = 0u;

    /* Verify flush_gpu_tlb PASSIVE retry loop re-checks forward-op barrier after sleep_ms with zero post-fault MMIO. */
    EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK, "RESTART_FOR_TLB_RETRY_FAULT_RACE");
    hostA->self_adapter = a;
    hostA->event_count = 0u;
    hostA->withhold_tlb_sem = true;
    hostA->fault_on_sleep = true;
    hostA->d3_armed_event_count = 0u;
    hostA->trap_calls = 0u;
    {
        int tlb_flt_rc = nagi_phx_addr_flush_gpu_tlb(a, 3u, NAGI_PHX_HUB_MM0, 4u);
        hostA->withhold_tlb_sem = false;
        hostA->fault_on_sleep = false;
        EXPECT(tlb_flt_rc == NAGI_PHX_ERR_IO &&
               hostA->d3_armed_event_count > 0u &&
               hostA->event_count == hostA->d3_armed_event_count,
               "NEG_M1_TLB_PASSIVE_RETRY_EXITS_ON_HOST_FAULT_ZERO_MMIO");
    }
    EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK, "STOP_AFTER_TLB_RETRY_FAULT_RACE");

    /* Verify flush_gpu_tlb PASSIVE retry loop re-checks D3 power fence after sleep_ms with zero post-D3 MMIO/traps. */
    EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK, "RESTART_FOR_TLB_RETRY_D3_RACE");
    hostA->event_count = 0u;
    hostA->withhold_tlb_sem = true;
    hostA->arm_d3_on_sleep = a;
    hostA->d3_armed_event_count = 0u;
    hostA->trap_calls = 0u;
    int tlb_d3_rc = nagi_phx_addr_flush_gpu_tlb(a, 3u, NAGI_PHX_HUB_MM0, 4u);
    hostA->withhold_tlb_sem = false;
    hostA->arm_d3_on_sleep = NULL;
    EXPECT(tlb_d3_rc == NAGI_PHX_ERR_NOT_READY &&
           hostA->trap_calls == 0u &&
           hostA->d3_armed_event_count > 0u &&
           hostA->event_count == hostA->d3_armed_event_count,
           "NEG_TLB_PASSIVE_RETRY_EXITS_CLEANLY_ON_D3_WITH_ZERO_MMIO");

    /* Verify S0ix exit / enter / hibernate / mode2_reset cannot disarm D3 power fence or emit MMIO. */
    {
        uint32_t d3_ev2 = hostA->event_count;
        uint32_t d3_db2 = hostA->doorbell_writes;
        NagiPhxStatus d3_st;
        int ex_rc = nagi_phx_order_modern_standby_exit(a);
        int en_rc = nagi_phx_order_modern_standby_enter(a);
        int hb_rc = nagi_phx_order_hibernate(a);
        int m2_rc = nagi_phx_order_mode2_reset(a);
        nagi_phx_get_status(a, &d3_st);
        EXPECT(ex_rc == NAGI_PHX_ERR_NOT_READY &&
               en_rc == NAGI_PHX_ERR_NOT_READY &&
               hb_rc == NAGI_PHX_ERR_NOT_READY &&
               m2_rc == NAGI_PHX_ERR_NOT_READY &&
               d3_st.gfx_power_state == NAGI_PHX_GFX_POWER_D3 &&
               hostA->trap_calls == 0u &&
               hostA->event_count == d3_ev2 &&
               hostA->doorbell_writes == d3_db2,
               "NEG_D3_FENCE_PRESERVED_ACROSS_ALL_ORDER_TRANSITIONS");
    }

    hostA->trap_calls = 0u;
    nagi_phx_adapter_destroy(a);
    EXPECT(hostA->trap_calls == 0u, "DESTROY_ZERO_TRAPS");
    a = NULL;

    /* ---- 8. Interleaved Two Simulated Phoenix Adapters in BOTH orders (A,B and B,A) ---- */
    NagiPhxInventory invA, invB;
    make_phoenix_inventory(&invA, 0x0000u, 0x0000000800000000ULL);
    make_phoenix_inventory(&invB, 0x0100u, 0x0000000900000000ULL);
    invB.bar2_doorbell_len = 0x00400000ULL;

    init_host_ops(hostA, &opsA);
    init_host_ops(hostB, &opsB);
    host_set_mp1_delta(hostB, 0x0100u);
    EXPECT(nagi_phx_adapter_create(&invA, &opsA, &a) == NAGI_PHX_OK &&
           nagi_phx_adapter_create(&invB, &opsB, &b) == NAGI_PHX_OK, "TWO_ADAPTER_CREATE_AB");
    EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK && nagi_phx_order_start(b) == NAGI_PHX_OK &&
           hostA->trap_calls == 0u && hostB->trap_calls == 0u, "TWO_ADAPTER_START_AB");
    /* Interleaved DIRQL-safe HDP flushes & MC2PA checks on both adapters across distinct OS thread IDs */
    g_test_tid = 1001ULL;
    int hdp_a = nagi_phx_addr_flush_hdp_direct(a);
    g_test_tid = 2002ULL;
    int hdp_b = nagi_phx_addr_flush_hdp_direct(b);
    g_test_tid = 1001ULL;
    EXPECT(hdp_a == NAGI_PHX_OK && hdp_b == NAGI_PHX_OK &&
           nagi_phx_addr_mc2pa(a, invA.vram_start) != nagi_phx_addr_mc2pa(b, invB.vram_start) &&
           hostA->event_count > 0u && hostB->event_count > 0u &&
           hostA->events[0].reg != hostB->events[0].reg,
           "TWO_ADAPTER_INTERLEAVED_CROSS_TID_ZERO_BLEED_AB");
    EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK && nagi_phx_order_stop(b) == NAGI_PHX_OK &&
           hostA->trap_calls == 0u && hostB->trap_calls == 0u, "TWO_ADAPTER_STOP_AB");
    nagi_phx_adapter_destroy(a);
    nagi_phx_adapter_destroy(b);
    EXPECT(hostA->alloc_count == hostA->free_count && hostB->alloc_count == hostB->free_count, "TWO_ADAPTER_ZERO_LEAKS_AB");

    init_host_ops(hostA, &opsA);
    init_host_ops(hostB, &opsB);
    host_set_mp1_delta(hostB, 0x0100u);
    EXPECT(nagi_phx_adapter_create(&invB, &opsB, &b) == NAGI_PHX_OK &&
           nagi_phx_adapter_create(&invA, &opsA, &a) == NAGI_PHX_OK, "TWO_ADAPTER_CREATE_BA");
    EXPECT(nagi_phx_order_start(b) == NAGI_PHX_OK && nagi_phx_order_start(a) == NAGI_PHX_OK &&
           hostA->trap_calls == 0u && hostB->trap_calls == 0u, "TWO_ADAPTER_START_BA");
    /* Partial teardown: stop & destroy adapter A while surviving adapter B keeps running cleanly! */
    EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK, "TWO_ADAPTER_PARTIAL_STOP_A");
    nagi_phx_adapter_destroy(a);
    a = NULL;
    EXPECT(hostA->alloc_count == hostA->free_count &&
           nagi_phx_gfx_check_readable(b) == NAGI_PHX_OK &&
           nagi_phx_addr_flush_hdp_direct(b) == NAGI_PHX_OK &&
           nagi_phx_gfx_off_control(b, false) == NAGI_PHX_OK &&
           nagi_phx_gfx_off_control(b, true) == NAGI_PHX_OK &&
           hostB->trap_calls == 0u,
           "TWO_ADAPTER_SURVIVING_B_CONTINUES_AFTER_A_DESTROYED");
    EXPECT(nagi_phx_order_stop(b) == NAGI_PHX_OK &&
           hostA->trap_calls == 0u && hostB->trap_calls == 0u, "TWO_ADAPTER_STOP_BA");
    nagi_phx_adapter_destroy(b);
    EXPECT(hostA->alloc_count == hostA->free_count && hostB->alloc_count == hostB->free_count, "TWO_ADAPTER_ZERO_LEAKS_BA");

    /* ============================================================================
     * ---- 9. M4 Phoenix Hardening Verification Suite (r2 Review + Plan r2) ----
     * ============================================================================ */
    EXPECT(NAGI_PHX_API_VERSION == 2u, "M4_API_VERSION_2");

    /* 9.1 M4 fault notify matrix (3 cases) + on_trap re-entrancy guard + pci_set_master + indirect_rreg64 barrier */
    for (uint32_t nmode = 0u; nmode < 3u; nmode++) {
        NagiPhxStatus nst;
        NagiPhxAcquireJournal nj;
        make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
        init_host_ops(hostA, &opsA);
        opsA.allow_mmio = host_allow_mmio_m4;
        opsA.wreg32 = host_wreg32_m4;
        hostA->notify_mode = nmode;
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK &&
               hostA->notify_write_callbacks == 0u, "M4_NOTIFY_CREATE");
        hostA->self_adapter = a;
        if (nmode == 2u) {
            hostA->reenter_fault_in_on_trap = true;
        }
        int nrc = nagi_phx_order_start(a);
        nagi_phx_get_status(a, &nst);
        nagi_phx_get_journal(a, &nj);
        if (nmode == 0u) {
            EXPECT(nrc == NAGI_PHX_OK && nst.started && nst.trap_count == 0u &&
                   hostA->trap_calls == 0u && hostA->smu_msg_writes >= 1u,
                   "M4_NOTIFY_CASE0_NORMAL_OK");
            EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK, "M4_NOTIFY_CASE0_STOP");
        } else if (nmode == 1u) {
            EXPECT(nrc == NAGI_PHX_ERR_ALLOWLIST && !nst.started &&
                   nst.trap_count == 1u && hostA->trap_calls == 1u &&
                   hostA->notify_later_writes == 0u && hostA->notify_write_callbacks == 0u &&
                   hostA->smu_msg_writes == 0u && nj.failed_step == (int32_t)NAGI_PHX_STEP_NBIO,
                   "M4_NOTIFY_CASE1_ALLOW_MMIO_ZERO_LATER_WRITES_ZERO_SMU");
        } else {
            EXPECT(nrc == NAGI_PHX_ERR_IO && !nst.started &&
                   nst.first_error == NAGI_PHX_ERR_IO && nst.trapped &&
                   hostA->trap_calls == 1u && /* re-entrant fault inside on_trap did NOT re-enter on_trap! */
                   hostA->notify_later_writes == 0u && hostA->notify_write_callbacks == 1u &&
                   hostA->smu_msg_writes == 0u && nj.failed_step == (int32_t)NAGI_PHX_STEP_NBIO,
                   "M4_NOTIFY_CASE2_HOST_FAULT_ZERO_LATER_WRITES_ZERO_SMU_NO_REENTER");
        }
        nagi_phx_adapter_destroy(a);
        a = NULL;
        EXPECT(hostA->alloc_count == hostA->free_count, "M4_NOTIFY_ZERO_LEAKS");
    }

    /* pci_set_master read-verify, M4 mandatory pci_read_config32, and indirect_rreg64 forward barrier */
    {
        make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
        init_host_ops(hostA, &opsA);
        opsA.pci_read_config32 = host_pci_read_config32;
        hostA->pci_cmd_word = 0x0002u; /* Memory Space only; Bus Master (bit 2) ABSENT */
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK, "M4_PCI_BM_CREATE_1");
        EXPECT(nagi_phx_check_pci_master(a) == NAGI_PHX_ERR_IO &&
               hostA->event_count == 0u,
               "M4_NEG_CHECK_PCI_MASTER_ABSENT_DIRECT");
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_ERR_IO &&
               hostA->event_count == 0u && hostA->smu_msg_writes == 0u,
               "M4_NEG_PCI_BUS_MASTER_ABSENT_ZERO_MMIO");
        hostA->pci_cmd_word = 0x0006u; /* Bus Master PRESENT */
        EXPECT(nagi_phx_check_pci_master(a) == NAGI_PHX_OK &&
               nagi_phx_order_start(a) == NAGI_PHX_OK && nagi_phx_order_stop(a) == NAGI_PHX_OK,
               "M4_POS_PCI_BUS_MASTER_PRESENT_STARTS_OK");
        nagi_phx_adapter_destroy(a);
        a = NULL;

        init_host_ops(hostA, &opsA);
        opsA.pci_set_master = host_pci_set_master;
        opsA.pci_read_config32 = host_pci_read_config32;
        hostA->pci_cmd_word = 0x0006u;
        hostA->pci_set_master_fault = true;
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK, "M4_PCI_BM_CREATE_2");
        hostA->self_adapter = a;
        EXPECT(nagi_phx_check_pci_master(a) == NAGI_PHX_ERR_IO &&
               hostA->event_count == 0u &&
               nagi_phx_order_start(a) == NAGI_PHX_ERR_IO &&
               hostA->event_count == 0u && hostA->smu_msg_writes == 0u,
               "M4_NEG_PCI_SET_MASTER_HOST_FAULT_ZERO_MMIO");
        nagi_phx_adapter_destroy(a);
        a = NULL;

        /* require_m4_memory_proof == true MUST fail closed when ops.pci_read_config32 == NULL */
        make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
        populate_m4_memory_extents(&inv);
        init_host_ops(hostA, &opsA);
        opsA.pci_read_config32 = NULL;
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK &&
               nagi_phx_order_start(a) == NAGI_PHX_ERR_NOTSUPP &&
               hostA->event_count == 0u && hostA->smu_msg_writes == 0u,
               "M4_NEG_PROOF_REQUIRES_PCI_READ_CONFIG32_ZERO_MMIO");
        nagi_phx_adapter_destroy(a);
        a = NULL;

        /* indirect_rreg64 fault on 1st read MUST abort before issuing 2nd indirect_rreg32 call! */
        make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
        init_host_ops(hostA, &opsA);
        opsA.indirect_rreg32 = host_indirect_rreg32;
        hostA->indirect_rreg_fault_first = true;
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK, "M4_INDIRECT_RREG64_CREATE");
        hostA->self_adapter = a;
        EXPECT(nagi_phx_check_unimplemented_trap(a, "m4_indirect_rreg64_fault_check") == NAGI_PHX_ERR_IO &&
               hostA->indirect_rreg_calls == 1u,
               "M4_NEG_INDIRECT_RREG64_FIRST_FAULT_ZERO_SECOND_READ");
        nagi_phx_adapter_destroy(a);
        a = NULL;
    }

    /* 9.2 M4 IRQ matrix: 1024 IV decode + SDMA trap classifier + copy-IRQ boundary proof */
    {
        const uint32_t clients[2] = { NAGI_PHX_IH_CLIENTID_GFX, 0x08u /* wrong legacy SDMA0 client */ };
        const uint32_t sources[2] = { NAGI_PHX_IRQSRC_SDMA_TRAP, NAGI_PHX_IRQSRC_SDMA_FENCE };
        uint32_t decoded_ok = 0u, admitted = 0u, rejected = 0u;
        make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
        init_host_ops(hostA, &opsA);
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK, "M4_IRQ_CREATE");
        for (uint32_t c = 0u; c < 2u; c++) {
            for (uint32_t s = 0u; s < 2u; s++) {
                for (uint32_t r = 0u; r < 256u; r++) {
                    uint32_t raw[8] = { clients[c] | (sources[s] << 8) | (r << 16), 101u, 0u, 0u, 0u, 0u, 0u, 0u };
                    uint32_t dc = 0u, ds = 0u, dr = 0u, dv = 0u, inst = 99u, q = 99u;
                    uint64_t dts = 0ULL;
                    if (nagi_phx_irq_decode_iv(raw, &dc, &ds, &dr, &dv, &dts) == NAGI_PHX_OK &&
                        dc == clients[c] && ds == sources[s] && dr == r && dv == 0u && dts == 101ULL) {
                        decoded_ok++;
                    }
                    int cl_rc = nagi_phx_irq_classify_sdma_trap(a, dc, ds, dr, &inst, &q);
                    if (cl_rc == NAGI_PHX_OK) {
                        if (c == 0u && s == 0u && r == 0u && inst == 0u && q == 0u) {
                            admitted++;
                        }
                    } else {
                        rejected++;
                    }
                }
            }
        }
        EXPECT(decoded_ok == 1024u && admitted == 1u && rejected == 1023u,
               "M4_IRQ_1024_DECODE_AND_EXACT_1_OF_1024_SDMA_TRAP_ADMISSION");
        /* ring_id > 0xFF MUST be rejected (no silent 8-bit truncation to 0!) */
        {
            uint32_t inst = 99u, q = 99u;
            EXPECT(nagi_phx_irq_classify_sdma_trap(a, NAGI_PHX_IH_CLIENTID_GFX,
                                                   NAGI_PHX_IRQSRC_SDMA_TRAP, 0x100u, &inst, &q) == NAGI_PHX_ERR_INVALID,
                   "M4_NEG_IRQ_RING_ID_GT_0XFF_REJECTED");
        }

        /* Copy-IRQ boundary correlation proof */
        NagiPhxSdmaCopyBoundary bnd;
        NagiPhxSdmaTrapEvent ev;
        uint64_t irq_gen = 0ULL;
        memset(&bnd, 0, sizeof(bnd));
        bnd.rptr = 16ULL;
        bnd.wptr = 16ULL;
        bnd.wb_val = 41u;
        bnd.expected_wb_val = 42u;
        bnd.min_iv_timestamp = 100ULL;
        EXPECT(nagi_phx_sdma_arm_copy_boundary(a, &bnd) == NAGI_PHX_OK, "M4_COPY_BOUNDARY_ARM");
        /* Single outstanding job enforced */
        EXPECT(nagi_phx_sdma_arm_copy_boundary(a, &bnd) == NAGI_PHX_ERR_BUSY, "M4_NEG_COPY_DOUBLE_ARM_REFUSED");
        /* Writeback matches 42 with NO new interrupt -> MUST FAIL! */
        EXPECT(nagi_phx_sdma_verify_copy_proof(a, 42u, 32ULL, 32ULL, bnd.out_armed_gen + 1ULL) == NAGI_PHX_ERR_TIMEOUT,
               "M4_NEG_COPY_WB_MATCH_NO_IRQ_FAILS");
        /* Delayed trap across boundary (iv_timestamp = 99 < baseline 100) -> MUST FAIL even if WB matches! */
        memset(&ev, 0, sizeof(ev));
        ev.msi_msg_num = 0u;
        ev.client_id = NAGI_PHX_IH_CLIENTID_GFX;
        ev.src_id = NAGI_PHX_IRQSRC_SDMA_TRAP;
        ev.ring_id = 0u;
        ev.iv_timestamp = 99ULL;
        ev.observed_rptr = 32ULL;
        EXPECT(nagi_phx_sdma_record_trap_irq(a, &ev, &irq_gen) == NAGI_PHX_ERR_NOT_READY &&
               nagi_phx_sdma_verify_copy_proof(a, 42u, 32ULL, 32ULL, irq_gen + 1ULL) == NAGI_PHX_ERR_IO,
               "M4_NEG_COPY_DELAYED_TRAP_ACROSS_BOUNDARY_REJECTED");

        /* Reset & arm fresh boundary, deliver genuine post-boundary trap, test negative WB/gen then positive verify */
        EXPECT(nagi_phx_sdma_reset_copy_boundary(a) == NAGI_PHX_OK &&
               nagi_phx_sdma_arm_copy_boundary(a, &bnd) == NAGI_PHX_OK, "M4_COPY_BOUNDARY_REARM");
        ev.msi_msg_num = 1u; /* wrong MSI message */
        ev.iv_timestamp = 105ULL;
        EXPECT(nagi_phx_sdma_record_trap_irq(a, &ev, &irq_gen) == NAGI_PHX_ERR_MSI_COUNT,
               "M4_NEG_COPY_WRONG_MSI_MSG_REJECTED");
        ev.msi_msg_num = 0u;
        EXPECT(nagi_phx_sdma_record_trap_irq(a, &ev, &irq_gen) == NAGI_PHX_OK &&
               irq_gen == bnd.out_armed_gen + 1ULL, "M4_POS_COPY_NEW_TRAP_RECORDED");
        /* Old WB (41) rejected, old gen (armed_gen) rejected, unadvanced rptr rejected */
        EXPECT(nagi_phx_sdma_verify_copy_proof(a, 41u, 32ULL, 32ULL, irq_gen) == NAGI_PHX_ERR_IO &&
               nagi_phx_sdma_verify_copy_proof(a, 42u, 32ULL, 32ULL, bnd.out_armed_gen) == NAGI_PHX_ERR_NOT_READY &&
               nagi_phx_sdma_verify_copy_proof(a, 42u, 16ULL, 32ULL, irq_gen) == NAGI_PHX_ERR_IO,
               "M4_NEG_COPY_OLD_WB_OLD_GEN_UNADVANCED_RPTR_REJECTED");
        /* Full positive correlated copy proof succeeds and unlocks boundary for next job */
        EXPECT(nagi_phx_sdma_verify_copy_proof(a, 42u, 32ULL, 32ULL, irq_gen) == NAGI_PHX_OK,
               "M4_POS_COPY_CORRELATED_PROOF_OK");
        /* an older unarmed trap timestamp (50 < 105) MUST NOT regress monotonic last_iv_ts! */
        ev.iv_timestamp = 50ULL;
        EXPECT(nagi_phx_sdma_record_trap_irq(a, &ev, &irq_gen) == NAGI_PHX_OK,
               "M4_POS_OLDER_UNARMED_TRAP_DOES_NOT_REGRESS_TS");
        bnd.rptr = 32ULL; bnd.wptr = 32ULL; bnd.wb_val = 42u; bnd.expected_wb_val = 43u; bnd.min_iv_timestamp = 0ULL;
        EXPECT(nagi_phx_sdma_arm_copy_boundary(a, &bnd) == NAGI_PHX_OK, "M4_POS_COPY_NEXT_JOB_ARMABLE");
        /* min_iv_timestamp == 0 MUST NOT allow delayed trap <= last_iv_ts (105, even after unarmed ts=50)! */
        ev.iv_timestamp = 100ULL;
        EXPECT(nagi_phx_sdma_record_trap_irq(a, &ev, &irq_gen) == NAGI_PHX_ERR_NOT_READY,
               "M4_NEG_COPY_ZERO_MIN_TS_STILL_REJECTS_DELAYED_TRAP");
        /* duplicate trap on an already-matched armed boundary MUST set ambiguous_provenance! */
        EXPECT(nagi_phx_sdma_reset_copy_boundary(a) == NAGI_PHX_OK, "M4_COPY_RESET_FOR_DUP_TRAP");
        bnd.min_iv_timestamp = 105ULL;
        EXPECT(nagi_phx_sdma_arm_copy_boundary(a, &bnd) == NAGI_PHX_OK, "M4_COPY_ARM_FOR_DUP_TRAP");
        ev.observed_rptr = 48ULL;
        ev.iv_timestamp = 110ULL;
        EXPECT(nagi_phx_sdma_record_trap_irq(a, &ev, &irq_gen) == NAGI_PHX_OK, "M4_COPY_FIRST_TRAP_OK");
        ev.iv_timestamp = 111ULL;
        EXPECT(nagi_phx_sdma_record_trap_irq(a, &ev, &irq_gen) == NAGI_PHX_ERR_IO &&
               nagi_phx_sdma_verify_copy_proof(a, 43u, 48ULL, 48ULL, irq_gen) == NAGI_PHX_ERR_IO,
               "M4_NEG_COPY_DUPLICATE_TRAP_AMBIGUOUS_PROVENANCE");
        /* > 48-bit timestamp rejected */
        EXPECT(nagi_phx_sdma_reset_copy_boundary(a) == NAGI_PHX_OK, "M4_COPY_RESET_FOR_TS48");
        bnd.min_iv_timestamp = (1ULL << 48);
        EXPECT(nagi_phx_sdma_arm_copy_boundary(a, &bnd) == NAGI_PHX_ERR_INVALID,
               "M4_NEG_COPY_TS_OVER_48BIT_REJECTED");
        nagi_phx_adapter_destroy(a);
        a = NULL;

        /* MSI_COUNT_UNKNOWN MUST be refused by nagi_phx_sdma_arm_copy_boundary */
        make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
        inv.msi_count_state = NAGI_PHX_MSI_COUNT_UNKNOWN;
        inv.msi_message_count = 0u;
        init_host_ops(hostA, &opsA);
        bnd.min_iv_timestamp = 100ULL;
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK &&
               nagi_phx_sdma_arm_copy_boundary(a, &bnd) == NAGI_PHX_ERR_MSI_COUNT,
               "M4_NEG_COPY_ARM_REFUSED_ON_UNKNOWN_MSI");
        nagi_phx_adapter_destroy(a);
        a = NULL;

        /* Round 3 H1: nagi_phx_sdma_read_ring_ptrs + real decoded 48-bit IH IV DPC -> sdma_record_trap_irq */
        {
            uint64_t rptr_uninit = 0ULL, wptr_uninit = 0ULL;
            uint32_t out_wb_h1 = 0u;
            make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
            init_host_ops(hostA, &opsA);
            opsA.alloc_dma_bo = host_m4_alloc_dma_bo;
            opsA.free_dma_bo = host_m4_free_dma_bo;
            opsA.wdoorbell64 = host_wdoorbell64;
            opsA.load_firmware = host_m4_load_firmware;
            opsA.release_firmware = host_m4_release_firmware;
            EXPECT(nagi_phx_sdma_read_ring_ptrs(NULL, &rptr_uninit, &wptr_uninit) == NAGI_PHX_ERR_INVALID,
                   "M4_H1_NEG_READ_RING_PTRS_NULL_ADAPTER");
            EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK &&
                   nagi_phx_sdma_read_ring_ptrs(a, &rptr_uninit, &wptr_uninit) == NAGI_PHX_ERR_NOT_READY,
                   "M4_H1_NEG_READ_RING_PTRS_UNINITIALIZED");
            EXPECT(nagi_phx_ih_sw_init(a) == NAGI_PHX_OK, "M4_H1_IH_SW_INIT");
            hostA->self_adapter = a;
            hostA->h1_sdma_trap_probe = true;
            EXPECT(nagi_phx_sdma_exercise_ib(a, 50u, true, false, &out_wb_h1) == NAGI_PHX_OK &&
                   out_wb_h1 == 0xDEADBEEFu &&
                   hostA->h1_probe_ran,
                   "M4_H1_SDMA_EXERCISE_RAN_DPC_PROBE");
            EXPECT(hostA->h1_ptrs_ok, "M4_H1_POS_READ_RING_PTRS_DIRQL_RPTR_WPTR");
            EXPECT(hostA->h1_delayed_ok, "M4_H1_NEG_DPC_DELAYED_48BIT_IV_TS_REJECTED");
            EXPECT(hostA->h1_fresh_ok, "M4_H1_POS_DPC_FRESH_48BIT_IV_TS_RECORDED_AND_VERIFIED");
            EXPECT(hostA->h1_dup_ok, "M4_H1_NEG_DPC_TWO_SDMA_TRAPS_AMBIGUOUS_PROVENANCE");
            EXPECT(nagi_phx_ih_sw_fini(a) == NAGI_PHX_OK, "M4_H1_IH_SW_FINI");
            nagi_phx_adapter_destroy(a);
            a = NULL;
            EXPECT(hostA->dma_alloc_count == hostA->dma_free_count &&
                   hostA->fw_load_count == hostA->fw_release_count &&
                   hostA->alloc_count == hostA->free_count,
                   "M4_H1_ZERO_LEAKS");
        }
    }

    /* 9.3 Pre-create M4 memory proof (non-identity IOMMU DMA, distinct VRAM/MC base, overlaps, SDMA hole, DMU/VCN) */
    {
        NagiPhxInventory minv;
        NagiPhxStatus mst;
        make_phoenix_inventory(&minv, 0u, 0x000000F400000000ULL);
        minv.vram_start = 0x0000008000000000ULL;
        minv.vram_size  = 0x0000000100000000ULL;
        minv.vram_base_offset = 0x000000F400000000ULL; /* distinct VRAM MC vs PA base! */
        populate_m4_memory_extents(&minv);
        init_host_ops(hostA, &opsA);
        EXPECT(nagi_phx_validate_m4_inventory(&minv) == NAGI_PHX_OK &&
               nagi_phx_adapter_create(&minv, &opsA, &a) == NAGI_PHX_OK &&
               nagi_phx_addr_mc2pa(a, minv.mem_scratch_gpu_addr) == (0x000000F400000000ULL + 0x00400000ULL) &&
               nagi_phx_addr_gmc_hw_init(a) == NAGI_PHX_OK &&
               hostA->regs[0x24080u + 0x07ABu] == ((uint32_t)minv.gart_pd_addr | 0x7u) &&
               hostA->regs[0x24080u + 0x07ACu] == (uint32_t)(minv.gart_pd_addr >> 32),
               "M4_POS_PRE_CREATE_NONIDENTITY_IOMMU_AND_DISTINCT_VRAM_MC_BASE");
        nagi_phx_get_status(a, &mst);
        /* 9.4 soc21 doorbell table & SDMA instance count + DMU/VCN state */
        EXPECT(mst.dmu_present && mst.vcn_row_present && mst.vcn_state == NAGI_PHX_HARVEST_PRESENT &&
               mst.sdma_instances == 1u &&
               mst.doorbell_sdma0 == 0x100u &&
               mst.doorbell_ih == 0x178u &&
               mst.doorbell_max_assignment == 0x320u &&
               mst.doorbell_sdma_range == 20u,
               "M4_POS_SOC21_DOORBELL_TABLE_0X320_AND_SDMA_INSTANCES_1");
        /* Doorbell bounds against max_assignment (0x320 OK, 0x321 refused with 0 writes!) */
        uint32_t db_c = hostA->doorbell_writes;
        EXPECT(nagi_phx_check_doorbell_bounds(a, 0x320u, 0x1111u) == NAGI_PHX_OK &&
               hostA->doorbell_writes == db_c + 1u &&
               nagi_phx_check_doorbell_bounds(a, 0x321u, 0x2222u) == NAGI_PHX_ERR_ALLOWLIST &&
               hostA->doorbell_writes == db_c + 1u,
               "M4_DOORBELL_MAX_ASSIGNMENT_0X320_BOUND_ENFORCED");
        nagi_phx_adapter_destroy(a);
        a = NULL;

        /* Negative: mem_scratch overlaps reserved_ranges[0] -> refused with 0 MMIO writes */
        NagiPhxInventory bad = minv;
        bad.reserved_range_count = 1u;
        bad.reserved_ranges[0].start = bad.mem_scratch_gpu_addr - 4096ULL;
        bad.reserved_ranges[0].size = 8192ULL;
        init_host_ops(hostA, &opsA);
        EXPECT(nagi_phx_adapter_create(&bad, &opsA, &a) == NAGI_PHX_ERR_BUSY &&
               a == NULL && hostA->event_count == 0u,
               "M4_NEG_MEM_SCRATCH_OVERLAPS_RESERVED_ZERO_MMIO");

        /* Negative: under-sized gart_pd_size -> refused */
        bad = minv;
        bad.gart_pd_size -= 8ULL;
        EXPECT(nagi_phx_adapter_create(&bad, &opsA, &a) == NAGI_PHX_ERR_INVALID && a == NULL,
               "M4_NEG_UNDERSIZED_GART_PD_REFUSED");

        /* Negative: dummy_page overlaps gart_pd -> refused */
        bad = minv;
        bad.dummy_page_pa = bad.gart_pd_addr + 4096ULL;
        EXPECT(nagi_phx_adapter_create(&bad, &opsA, &a) == NAGI_PHX_ERR_INVALID && a == NULL,
               "M4_NEG_DUMMY_PAGE_OVERLAPS_GART_PD_REFUSED");

        /* Negative: mem_scratch outside VRAM -> refused */
        bad = minv;
        bad.mem_scratch_gpu_addr = bad.vram_start + bad.vram_size;
        EXPECT(nagi_phx_adapter_create(&bad, &opsA, &a) == NAGI_PHX_ERR_INVALID && a == NULL,
               "M4_NEG_MEM_SCRATCH_OUTSIDE_VRAM_REFUSED");

        /* Negative: mc2pa overflows 48-bit PA -> refused */
        bad = minv;
        bad.vram_base_offset = (1ULL << 48) - 4096ULL;
        EXPECT(nagi_phx_adapter_create(&bad, &opsA, &a) == NAGI_PHX_ERR_OVERFLOW && a == NULL,
               "M4_NEG_MEM_SCRATCH_MC2PA_48BIT_OVERFLOW_REFUSED");

        /* C3: vram_base_offset + vram_off == 2^64 (wraps to PA 0x0!) -> MUST refuse OVERFLOW! */
        bad = minv;
        bad.vram_base_offset = 0xFFFFFFFFFFFFF000ULL;
        bad.mem_scratch_gpu_addr = bad.vram_start + 0x1000ULL;
        EXPECT(nagi_phx_validate_m4_inventory(&bad) == NAGI_PHX_ERR_OVERFLOW &&
               nagi_phx_adapter_create(&bad, &opsA, &a) == NAGI_PHX_ERR_OVERFLOW && a == NULL,
               "M4_NEG_MC2PA_U64_WRAP_TO_ZERO_REFUSED");

        /* C3: ranges_overlap_u64 at exact 2^64 boundary -> MUST detect overlap (never wrap end to 0)! */
        bad = minv;
        bad.vram_start = 0xFFFFFFFFFFFF0000ULL;
        bad.vram_size = 0x10000ULL;
        bad.vram_base_offset = 0x000000F400000000ULL;
        bad.mem_scratch_gpu_addr = 0xFFFFFFFFFFFFF000ULL;
        bad.mem_scratch_size = 0x1000ULL;
        bad.reserved_range_count = 1u;
        bad.reserved_ranges[0].start = 0xFFFFFFFFFFFFF000ULL;
        bad.reserved_ranges[0].size = 0x1000ULL;
        EXPECT(nagi_phx_validate_m4_inventory(&bad) == NAGI_PHX_ERR_BUSY,
               "M4_NEG_RESERVED_RANGE_AT_U64_MAX_DETECTS_OVERLAP");

        /* M2: bar2_doorbell_len < 0xC88 -> refused by nagi_phx_validate_m4_inventory */
        bad = minv;
        bad.bar2_doorbell_len = 0xC80ULL;
        EXPECT(nagi_phx_validate_m4_inventory(&bad) == NAGI_PHX_ERR_INVALID,
               "M4_NEG_BAR2_DOORBELL_TOO_SMALL_REFUSED");

        /* M2: reserved_ranges[i].size == 0 -> fail closed */
        bad = minv;
        bad.reserved_range_count = 1u;
        bad.reserved_ranges[0].start = 0x0000008000000000ULL;
        bad.reserved_ranges[0].size = 0ULL;
        EXPECT(nagi_phx_validate_m4_inventory(&bad) == NAGI_PHX_ERR_INVALID,
               "M4_NEG_ZERO_SIZE_RESERVED_RANGE_REFUSED");

        /* M2: VRAM-backed GART PD (gart_pd_in_system == false) is a VRAM PA (vram_base_offset + off)
         * whereas vram_start, mem_scratch_gpu_addr, and reserved_ranges[] are VRAM MC addresses! */
        bad = minv;
        bad.gart_pd_in_system = false;
        bad.gart_pd_addr = bad.vram_start + 0x01000000ULL; /* raw MC (< vram_base_offset) -> MUST reject */
        EXPECT(nagi_phx_validate_m4_inventory(&bad) == NAGI_PHX_ERR_INVALID,
               "M4_NEG_VRAM_GART_PD_RAW_MC_REFUSED");
        bad = minv;
        bad.gart_pd_in_system = false;
        bad.gart_pd_addr = bad.vram_base_offset + bad.vram_size; /* PA outside VRAM -> MUST reject */
        EXPECT(nagi_phx_validate_m4_inventory(&bad) == NAGI_PHX_ERR_INVALID,
               "M4_NEG_VRAM_GART_PD_OUTSIDE_VRAM_REFUSED");
        bad = minv;
        bad.gart_pd_in_system = false;
        bad.gart_pd_addr = bad.vram_base_offset + 0x01000000ULL; /* translated pd_mc = vram_start + 0x01000000 */
        bad.reserved_range_count = 1u;
        bad.reserved_ranges[0].start = bad.vram_start + 0x01000000ULL;
        bad.reserved_ranges[0].size = 4096ULL;
        EXPECT(nagi_phx_validate_m4_inventory(&bad) == NAGI_PHX_ERR_BUSY,
               "M4_NEG_VRAM_GART_PD_TRANSLATED_MC_OVERLAPS_RESERVED_REFUSED");
        bad = minv;
        bad.gart_pd_in_system = false;
        /* mem_scratch_gpu_addr is vram_start + 0x00400000; VRAM PA at vram_base_offset + 0x00400000 overlaps it! */
        bad.gart_pd_addr = bad.vram_base_offset + 0x00400000ULL;
        EXPECT(nagi_phx_validate_m4_inventory(&bad) == NAGI_PHX_ERR_INVALID,
               "M4_NEG_VRAM_GART_PD_TRANSLATED_MC_OVERLAPS_SCRATCH_REFUSED");
        bad = minv;
        bad.gart_pd_in_system = false;
        bad.gart_pd_addr = bad.vram_base_offset + 0x01000000ULL; /* valid VRAM PA disjoint from reserved & scratch */
        EXPECT(nagi_phx_validate_m4_inventory(&bad) == NAGI_PHX_OK,
               "M4_POS_VRAM_GART_PD_PA_DISJOINT_OK");

        /* Negative: SDMA0 hole (instance 0 + instance 2 without instance 1) -> refused */
        bad = minv;
        {
            uint32_t sdma_b[3] = { 0x1000u, 0x2000u, 0x3000u };
            NagiPhxIpRow *r = &bad.ip_rows[bad.ip_row_count++];
            r->die = 0u; r->hw_id = NAGI_PHX_HWID_SDMA0; r->instance = 2u;
            r->harvest = (uint8_t)NAGI_PHX_HARVEST_PRESENT; r->base_count = 3u;
            r->version = NAGI_PHX_IP_VER(6, 0, 1);
            r->bases[0] = sdma_b[0]; r->bases[1] = sdma_b[1]; r->bases[2] = sdma_b[2];
        }
        EXPECT(nagi_phx_validate_inventory(&bad) == NAGI_PHX_ERR_INVALID,
               "M4_NEG_SDMA0_INSTANCE_HOLE_REFUSED");

        /* Negative: missing DMU 3.1.4 -> refused by nagi_phx_validate_m4_inventory */
        bad = minv;
        for (uint32_t i = 0u; i < bad.ip_row_count; i++) {
            if (bad.ip_rows[i].hw_id == NAGI_PHX_HWID_DMU) {
                bad.ip_rows[i].harvest = (uint8_t)NAGI_PHX_HARVEST_HARVESTED;
            }
        }
        EXPECT(nagi_phx_validate_m4_inventory(&bad) == NAGI_PHX_ERR_NOTSUPP,
               "M4_NEG_MISSING_DMU_314_REFUSED");

        /* Positive: VCN harvested vs absent recorded accurately */
        bad = minv;
        for (uint32_t i = 0u; i < bad.ip_row_count; i++) {
            if (bad.ip_rows[i].hw_id == NAGI_PHX_HWID_VCN) {
                bad.ip_rows[i].harvest = (uint8_t)NAGI_PHX_HARVEST_HARVESTED;
            }
        }
        EXPECT(nagi_phx_adapter_create(&bad, &opsA, &a) == NAGI_PHX_OK &&
               nagi_phx_get_status(a, &mst) == NAGI_PHX_OK &&
               mst.vcn_row_present && mst.vcn_state == NAGI_PHX_HARVEST_HARVESTED,
               "M4_POS_VCN_HARVESTED_RECORDED");
        nagi_phx_adapter_destroy(a);
        a = NULL;
    }

    /* 9.5 Dual IH rings (ih + ih_soft) positive + partial-failure unwind with 0 BO/WB leaks */
    {
        make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
        init_host_ops(hostA, &opsA);
        opsA.alloc_dma_bo = host_m4_alloc_dma_bo;
        opsA.free_dma_bo = host_m4_free_dma_bo;
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK, "M4_IH_CREATE");
        /* Positive: allocates ih BO (1), WB BO (2), ih_soft BO (3); fini frees ih + ih_soft; destroy frees WB */
        EXPECT(nagi_phx_ih_sw_init(a) == NAGI_PHX_OK && hostA->dma_alloc_count == 3u &&
               nagi_phx_ih_sw_fini(a) == NAGI_PHX_OK && hostA->dma_free_count == 2u,
               "M4_POS_DUAL_IH_RINGS_INIT_AND_FINI");
        nagi_phx_adapter_destroy(a);
        a = NULL;
        EXPECT(hostA->dma_alloc_count == hostA->dma_free_count &&
               hostA->alloc_count == hostA->free_count,
               "M4_POS_DUAL_IH_ZERO_LEAKS");

        /* Partial failure: ih succeeds (alloc #1) + WB succeeds (alloc #2), ih_soft BO fails (alloc #3)
         * -> MUST cleanly unwind ih BO & WB slots with 0 leaks! */
        init_host_ops(hostA, &opsA);
        opsA.alloc_dma_bo = host_m4_alloc_dma_bo;
        opsA.free_dma_bo = host_m4_free_dma_bo;
        hostA->dma_fail_on_alloc_num = 3u;
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK, "M4_IH_PARTIAL_CREATE");
        EXPECT(nagi_phx_ih_sw_init(a) == NAGI_PHX_ERR_NOMEM &&
               hostA->dma_alloc_count == 2u && hostA->dma_free_count == 1u,
               "M4_NEG_IH_SOFT_FAIL_UNWINDS_IH_ZERO_BO_LEAKS");
        nagi_phx_adapter_destroy(a);
        a = NULL;
        EXPECT(hostA->dma_alloc_count == hostA->dma_free_count &&
               hostA->alloc_count == hostA->free_count,
               "M4_NEG_IH_PARTIAL_FAIL_TOTAL_ZERO_LEAKS");

        /* nagi_phx_ih_sw_init failing at amdgpu_irq_init (MSI_COUNT_UNKNOWN) -> unwinds ih + ih_soft,
         * 0 BO/heap leaks, and clean retry on valid MSI succeeds! */
        make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
        inv.msi_count_state = NAGI_PHX_MSI_COUNT_UNKNOWN;
        inv.msi_message_count = 0u;
        init_host_ops(hostA, &opsA);
        opsA.alloc_dma_bo = host_m4_alloc_dma_bo;
        opsA.free_dma_bo = host_m4_free_dma_bo;
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK &&
               nagi_phx_ih_sw_init(a) == NAGI_PHX_ERR_MSI_COUNT &&
               hostA->dma_alloc_count == 3u && hostA->dma_free_count == 2u,
               "M4_NEG_IH_IRQ_INIT_FAIL_UNWINDS_BOTH_IH_RINGS");
        nagi_phx_adapter_destroy(a);
        a = NULL;
        EXPECT(hostA->dma_alloc_count == hostA->dma_free_count &&
               hostA->alloc_count == hostA->free_count,
               "M4_NEG_IH_IRQ_INIT_FAIL_ZERO_LEAKS");
    }

    /* 9.6 Timeout Quarantine vs Clean Completion (real sdma_v6_0 + amdgpu_ib_* + dma_fence_*) */
    {
        NagiPhxStatus qst;
        NagiPhxAcquireJournal qj;
        uint32_t out_wb = 0u;

        /* (a) Unhalted timeout -> IB BO + fence slot + ring BO + WB slots quarantined,
         * ZERO dma_free_count while GPU is unhalted (C1!), and same_boot_rebind_forbidden blocks order_start (M1!) */
        make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
        init_host_ops(hostA, &opsA);
        opsA.alloc_dma_bo = host_m4_alloc_dma_bo;
        opsA.free_dma_bo = host_m4_free_dma_bo;
        opsA.wdoorbell64 = host_wdoorbell64;
        opsA.load_firmware = host_m4_load_firmware;
        opsA.release_firmware = host_m4_release_firmware;
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK, "M4_QUARANTINE_CREATE");
        int qrc = nagi_phx_sdma_exercise_ib(a, 5u, false, false, &out_wb);
        nagi_phx_get_status(a, &qst);
        nagi_phx_get_journal(a, &qj);
        EXPECT(qrc == NAGI_PHX_ERR_TIMEOUT &&
               hostA->doorbell64_writes >= 1u &&
               hostA->last_doorbell64_index == 0x200u && /* SDMA0 doorbell 0x100 << 1 == 0x200! */
               qst.quarantined_resources == 2u &&        /* IB slot + fence slot */
               qst.live_resources == 2u &&
               qst.completed_releases == 0u &&
               qst.same_boot_rebind_forbidden &&
               !qst.gpu_halt_confirmed &&
               qj.quarantined_resources == 2u && qj.same_boot_rebind_forbidden &&
               hostA->dma_alloc_count >= 3u &&
               hostA->dma_free_count == 0u,
               "M4_NEG_TIMEOUT_QUARANTINES_ALL_DMA_ZERO_FREE_WHILE_UNHALTED");
        /* M1: same_boot_rebind_forbidden MUST block nagi_phx_order_start with zero MMIO */
        {
            uint32_t ev_before_rebind = hostA->event_count;
            EXPECT(nagi_phx_order_start(a) == NAGI_PHX_ERR_BUSY &&
                   hostA->event_count == ev_before_rebind,
                   "M4_NEG_SAME_BOOT_REBIND_FORBIDDEN_BLOCKS_START");
        }
        /* Confirming GPU halt releases quarantined IB BO, ring BO, WB slots, and fence slot cleanly! */
        EXPECT(nagi_phx_confirm_gpu_halt(a) == NAGI_PHX_OK &&
               nagi_phx_get_status(a, &qst) == NAGI_PHX_OK &&
               qst.gpu_halt_confirmed && qst.quarantined_resources == 0u &&
               qst.live_resources == 0u && qst.completed_releases == 2u &&
               hostA->dma_free_count == 2u, /* IB BO + ring BO freed; adapter WB BO stays alive until destroy */
               "M4_POS_CONFIRM_HALT_RELEASES_QUARANTINED_RESOURCES");
        /* C1: post-confirm_gpu_halt re-arm MUST clear gpu_halt_confirmed so a 2nd timeout quarantines again! */
        {
            uint32_t free_before_2nd = hostA->dma_free_count;
            int qrc2 = nagi_phx_sdma_exercise_ib(a, 5u, false, false, &out_wb);
            nagi_phx_get_status(a, &qst);
            EXPECT(qrc2 == NAGI_PHX_ERR_TIMEOUT &&
                   !qst.gpu_halt_confirmed &&
                   qst.quarantined_resources == 2u &&
                   hostA->dma_free_count == free_before_2nd &&
                   nagi_phx_confirm_gpu_halt(a) == NAGI_PHX_OK &&
                   hostA->dma_free_count == free_before_2nd + 2u,
                   "M4_NEG_POST_HALT_REARM_QUARANTINES_AGAIN");
        }
        nagi_phx_adapter_destroy(a);
        a = NULL;
        EXPECT(hostA->dma_alloc_count == hostA->dma_free_count &&
               hostA->fw_load_count == hostA->fw_release_count &&
               hostA->alloc_count == hostA->free_count,
               "M4_POS_QUARANTINE_AFTER_HALT_ZERO_LEAKS");

        /* (a2) C1 Multi-IB (num_ibs = 2) unhalted timeout -> BOTH IBs + fence + ring BO quarantined (0 frees!) */
        init_host_ops(hostA, &opsA);
        opsA.alloc_dma_bo = host_m4_alloc_dma_bo;
        opsA.free_dma_bo = host_m4_free_dma_bo;
        opsA.wdoorbell64 = host_wdoorbell64;
        opsA.load_firmware = host_m4_load_firmware;
        opsA.release_firmware = host_m4_release_firmware;
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK &&
               nagi_phx_check_unimplemented_trap(a, "m4_multi_ib_quarantine_check") == NAGI_PHX_ERR_TIMEOUT,
               "M4_NEG_MULTI_IB_TIMEOUT");
        nagi_phx_get_status(a, &qst);
        EXPECT(qst.quarantined_resources == 3u && qst.live_resources == 3u &&
               hostA->dma_free_count == 0u &&
               nagi_phx_confirm_gpu_halt(a) == NAGI_PHX_OK &&
               nagi_phx_get_status(a, &qst) == NAGI_PHX_OK &&
               qst.quarantined_resources == 0u && qst.live_resources == 0u && qst.completed_releases == 3u,
               "M4_POS_MULTI_IB_QUARANTINE_AND_HALT_RELEASE");
        nagi_phx_adapter_destroy(a);
        a = NULL;
        EXPECT(hostA->dma_alloc_count == hostA->dma_free_count &&
               hostA->fw_load_count == hostA->fw_release_count &&
               hostA->alloc_count == hostA->free_count,
               "M4_POS_MULTI_IB_ZERO_LEAKS");

        /* (a3) C2 f == NULL submit fence-slot reclamation (>32 submits without exhausting 32-slot pool) */
        init_host_ops(hostA, &opsA);
        opsA.alloc_dma_bo = host_m4_alloc_dma_bo;
        opsA.free_dma_bo = host_m4_free_dma_bo;
        opsA.wdoorbell64 = host_wdoorbell64;
        opsA.load_firmware = host_m4_load_firmware;
        opsA.release_firmware = host_m4_release_firmware;
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK &&
               nagi_phx_check_unimplemented_trap(a, "m4_fence_null_reclaim_check") == NAGI_PHX_OK &&
               nagi_phx_get_status(a, &qst) == NAGI_PHX_OK &&
               qst.live_resources == 0u && qst.quarantined_resources == 0u,
               "M4_POS_FENCE_NULL_SUBMIT_40X_RECLAIMS_SLOTS");
        nagi_phx_adapter_destroy(a);
        a = NULL;
        EXPECT(hostA->dma_alloc_count == hostA->dma_free_count &&
               hostA->fw_load_count == hostA->fw_release_count &&
               hostA->alloc_count == hostA->free_count,
               "M4_POS_FENCE_NULL_ZERO_LEAKS");

        /* (a3b) commit-trap in nagi_phx_sdma_exercise_ib MUST quarantine ring BO + IB BO + fence + WB (0 DMA frees!) */
        init_host_ops(hostA, &opsA);
        opsA.alloc_dma_bo = host_m4_alloc_dma_bo;
        opsA.free_dma_bo = host_m4_free_dma_bo;
        opsA.wdoorbell64 = host_wdoorbell64;
        opsA.load_firmware = host_m4_load_firmware;
        opsA.release_firmware = host_m4_release_firmware;
        hostA->doorbell64_fault = true;
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK, "M4_COMMIT_TRAP_CREATE");
        hostA->self_adapter = a;
        EXPECT(nagi_phx_sdma_exercise_ib(a, 5u, false, false, &out_wb) == NAGI_PHX_ERR_IO &&
               nagi_phx_get_status(a, &qst) == NAGI_PHX_OK &&
               qst.quarantined_resources == 2u &&
               qst.same_boot_rebind_forbidden &&
               hostA->dma_alloc_count >= 3u &&
               hostA->dma_free_count == 0u &&
               nagi_phx_confirm_gpu_halt(a) == NAGI_PHX_OK &&
               nagi_phx_get_status(a, &qst) == NAGI_PHX_OK &&
               qst.quarantined_resources == 0u && qst.live_resources == 0u,
               "M4_NEG_COMMIT_TRAP_QUARANTINES_RING_IB_WB_ZERO_FREE");
        nagi_phx_adapter_destroy(a);
        a = NULL;
        EXPECT(hostA->dma_alloc_count == hostA->dma_free_count &&
               hostA->fw_load_count == hostA->fw_release_count &&
               hostA->alloc_count == hostA->free_count,
               "M4_POS_COMMIT_TRAP_HALT_ZERO_LEAKS");

        /* (a3c) unhalted f == NULL timeout MUST quarantine ring BO + IB BO + fence + WB (0 DMA frees!) */
        init_host_ops(hostA, &opsA);
        opsA.alloc_dma_bo = host_m4_alloc_dma_bo;
        opsA.free_dma_bo = host_m4_free_dma_bo;
        opsA.wdoorbell64 = host_wdoorbell64;
        opsA.load_firmware = host_m4_load_firmware;
        opsA.release_firmware = host_m4_release_firmware;
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK &&
               nagi_phx_check_unimplemented_trap(a, "m4_fence_null_timeout_check") == NAGI_PHX_ERR_TIMEOUT &&
               nagi_phx_get_status(a, &qst) == NAGI_PHX_OK &&
               qst.quarantined_resources == 2u &&
               qst.same_boot_rebind_forbidden &&
               hostA->dma_alloc_count >= 3u &&
               hostA->dma_free_count == 0u &&
               nagi_phx_confirm_gpu_halt(a) == NAGI_PHX_OK &&
               nagi_phx_get_status(a, &qst) == NAGI_PHX_OK &&
               qst.quarantined_resources == 0u && qst.live_resources == 0u,
               "M4_NEG_FENCE_NULL_TIMEOUT_QUARANTINES_RING_IB_WB_ZERO_FREE");
        nagi_phx_adapter_destroy(a);
        a = NULL;
        EXPECT(hostA->dma_alloc_count == hostA->dma_free_count &&
               hostA->fw_load_count == hostA->fw_release_count &&
               hostA->alloc_count == hostA->free_count,
               "M4_POS_FENCE_NULL_TIMEOUT_HALT_ZERO_LEAKS");

        /* (a4) M3 dma_fence_wait_timeout with sleep_ms == NULL falls back to 50 us stall_us with 20x iter cap */
        init_host_ops(hostA, &opsA);
        hostA->exact_clock_ns = true;
        opsA.sleep_ms = NULL;
        opsA.alloc_dma_bo = host_m4_alloc_dma_bo;
        opsA.free_dma_bo = host_m4_free_dma_bo;
        opsA.wdoorbell64 = host_wdoorbell64;
        opsA.load_firmware = host_m4_load_firmware;
        opsA.release_firmware = host_m4_release_firmware;
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK &&
               nagi_phx_sdma_exercise_ib(a, 2u, false, true, &out_wb) == NAGI_PHX_ERR_TIMEOUT &&
               hostA->stall_us_total == 2000u && hostA->trap_calls == 0u,
               "M4_POS_FENCE_WAIT_STALL_FALLBACK_SCALED");
        nagi_phx_adapter_destroy(a);
        a = NULL;

        /* (b) Clean completion -> live=0, quarantined=0, completed_releases=2, same_boot_rebind_forbidden=false */
        init_host_ops(hostA, &opsA);
        opsA.alloc_dma_bo = host_m4_alloc_dma_bo;
        opsA.free_dma_bo = host_m4_free_dma_bo;
        opsA.wdoorbell64 = host_wdoorbell64;
        opsA.load_firmware = host_m4_load_firmware;
        opsA.release_firmware = host_m4_release_firmware;
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK, "M4_CLEAN_IB_CREATE");
        int crc = nagi_phx_sdma_exercise_ib(a, 50u, true, false, &out_wb);
        nagi_phx_get_status(a, &qst);
        EXPECT(crc == NAGI_PHX_OK && out_wb == 0xDEADBEEFu &&
               qst.live_resources == 0u && qst.quarantined_resources == 0u &&
               qst.completed_releases == 2u && !qst.same_boot_rebind_forbidden,
               "M4_POS_CLEAN_IB_COMPLETION_ZERO_QUARANTINE");
        nagi_phx_adapter_destroy(a);
        a = NULL;
        EXPECT(hostA->dma_alloc_count == hostA->dma_free_count &&
               hostA->fw_load_count == hostA->fw_release_count &&
               hostA->alloc_count == hostA->free_count,
               "M4_POS_CLEAN_IB_ZERO_LEAKS");
    }

    /* 9.7 Partial-failure journal: NBIO sub-stage unwind + unwind failure recorded in unwind_failed_mask */
    {
        NagiPhxAcquireJournal pj;
        /* (a) NBIO 3rd sub-step (enable_doorbell_aperture: NBIO base0 0x0 + regRCC_DEV0_EPF0_0_RCC_DOORBELL_APER_EN)
         * fails after HDP_REMAPPED + MC_ENABLED -> on discrete (!is_apu), MC access disabled during unwind! */
        make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
        inv.is_apu = false;
        init_host_ops(hostA, &opsA);
        /* regBIF_BX1_BIF_FB_EN is written in mc_access_enable (NBIO base2 0xD20 + ...),
         * regRCC_DEV0_EPF0_0_RCC_DOORBELL_APER_EN is written in enable_doorbell_aperture (3rd write after 2 HDP + 1 FB_EN). */
        /* First capture exact reg offset of 4th write in a clean run, then deny it. */
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK &&
               nagi_phx_order_start(a) == NAGI_PHX_OK, "M4_CAPTURE_NBIO_REGS");
        uint32_t fb_en_reg = 0u, db_aper_reg = 0u, w_seen = 0u;
        for (uint32_t i = 0u; i < hostA->event_count; i++) {
            if (hostA->events[i].is_write) {
                w_seen++;
                if (w_seen == 3u) fb_en_reg = hostA->events[i].reg;
                if (w_seen == 4u) { db_aper_reg = hostA->events[i].reg; break; }
            }
        }
        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK, "M4_CAPTURE_NBIO_STOP");
        nagi_phx_adapter_destroy(a);
        a = NULL;

        init_host_ops(hostA, &opsA);
        hostA->deny_write_reg = db_aper_reg;
        hostA->deny_write_armed = true;
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK, "M4_NBIO_SUB_CREATE");
        int nbio_rc = nagi_phx_order_start(a);
        nagi_phx_get_journal(a, &pj);
        EXPECT(nbio_rc == NAGI_PHX_ERR_ALLOWLIST &&
               pj.failed_step == (int32_t)NAGI_PHX_STEP_NBIO &&
               pj.last_substage_step == (int32_t)NAGI_PHX_STEP_NBIO &&
               pj.last_substage_mask == (NAGI_PHX_SUBSTAGE_NBIO_HDP_REMAPPED | NAGI_PHX_SUBSTAGE_NBIO_MC_ENABLED) &&
               fb_en_reg != 0u && hostA->regs[fb_en_reg] == 0u,
               "M4_NEG_NBIO_PARTIAL_SUBSTAGE_UNWINDS_MC_ACCESS");
        nagi_phx_adapter_destroy(a);
        a = NULL;

        /* (b) Unwind failure: STEP_SMU fails, then during unwind STEP_GMC hw_fini write to
         * regMMVM_CONTEXT0_CNTL (0x24080 + 0x0740) is denied -> MUST record STEP_GMC in
         * unwind_failed_mask (NOT unwound_mask!), capture first_cleanup_step/error, and
         * preserve original STEP_SMU failure! */
        init_host_ops(hostA, &opsA);
        opsA.allow_mmio = host_allow_mmio_m4;
        hostA->smu_fail = true;
        hostA->deny_write_after_smu_fail = true;
        hostA->deny_write_after_smu_fail_reg = 0x24080u + 0x0740u;
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK, "M4_UNWIND_FAIL_CREATE");
        int uw_rc = nagi_phx_order_start(a);
        nagi_phx_get_journal(a, &pj);
        EXPECT(uw_rc != NAGI_PHX_OK && uw_rc != NAGI_PHX_ERR_ALLOWLIST &&
               pj.failed_step == (int32_t)NAGI_PHX_STEP_SMU &&
               pj.last_error == uw_rc &&
               (pj.unwind_failed_mask & (1u << NAGI_PHX_STEP_GMC)) != 0u &&
               (pj.unwound_mask & (1u << NAGI_PHX_STEP_GMC)) == 0u &&
               pj.first_cleanup_step == (int32_t)NAGI_PHX_STEP_GMC &&
               pj.first_cleanup_error == NAGI_PHX_ERR_ALLOWLIST,
               "M4_NEG_UNWIND_FAILURE_IN_FAILED_MASK_PRESERVES_ORIGINAL_ERROR");
        nagi_phx_adapter_destroy(a);
        a = NULL;

        /* (c) Mid-unwind hw_access_lost (D3 armed during STEP_SMU unwind) -> MUST stop all
         * remaining MMIO writes in STEP_GMC/STEP_NBIO AND preserve POWER_D3 (never overwrite to UNKNOWN)! */
        init_host_ops(hostA, &opsA);
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK &&
               nagi_phx_order_start(a) == NAGI_PHX_OK, "M4_MID_UNWIND_START");
        hostA->self_adapter = a;
        hostA->arm_d3_on_smu_write = true;
        hostA->d3_on_smu_event_count = 0u;
        {
            NagiPhxStatus h1st;
            (void)nagi_phx_order_stop(a);
            nagi_phx_get_status(a, &h1st);
            EXPECT(hostA->d3_on_smu_event_count > 0u &&
                   hostA->event_count == hostA->d3_on_smu_event_count &&
                   h1st.gfx_power_state == NAGI_PHX_GFX_POWER_D3,
                   "M4_NEG_MID_UNWIND_D3_ZERO_POST_D3_MMIO_PRESERVES_D3");
        }
        nagi_phx_adapter_destroy(a);
        a = NULL;

        /* (d) order_hibernate after STEP_SMU failed to unwind -> MUST still send PrepareMp1ForUnload! */
        init_host_ops(hostA, &opsA);
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK &&
               nagi_phx_order_start(a) == NAGI_PHX_OK, "M4_HIB_START");
        hostA->smu_fail = true;
        EXPECT(nagi_phx_order_stop(a) != NAGI_PHX_OK, "M4_STOP_SMU_UNWIND_FAIL");
        nagi_phx_get_journal(a, &pj);
        EXPECT((pj.unwind_failed_mask & (1u << NAGI_PHX_STEP_SMU)) != 0u,
               "M4_STOP_RECORDED_SMU_UNWIND_FAIL");
        hostA->smu_fail = false;
        hostA->regs[hostA->smu_resp_reg] = 1u;
        {
            uint32_t smu_pre_hib = hostA->smu_msg_writes;
            EXPECT(nagi_phx_order_hibernate(a) == NAGI_PHX_OK &&
                   hostA->smu_msg_writes >= smu_pre_hib + 2u,
                   "M4_POS_HIBERNATE_SENDS_MP1_UNLOAD_AFTER_SMU_UNWIND_FAIL");
        }
        nagi_phx_adapter_destroy(a);
        a = NULL;
    }

    /* 9.8 Microcode parsers (SDMA, RLC, CP) positive + truncated/malformed negative tests */
    {
        make_phoenix_inventory(&inv, 0u, 0x0000000800000000ULL);
        init_host_ops(hostA, &opsA);
        opsA.load_firmware = host_m4_load_firmware;
        opsA.release_firmware = host_m4_release_firmware;
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK &&
               nagi_phx_fw_init_m4_microcode(a, true, true, true) == NAGI_PHX_OK &&
               hostA->fw_load_count == 5u && hostA->trap_calls == 0u,
               "M4_POS_UCODE_SDMA_RLC_PFP_ME_MEC_PARSED_OK");
        nagi_phx_adapter_destroy(a);
        a = NULL;
        EXPECT(hostA->fw_load_count == hostA->fw_release_count &&
               hostA->alloc_count == hostA->free_count,
               "M4_POS_UCODE_ZERO_LEAKS");

        /* Negative: truncated SDMA, out-of-bounds RLC, truncated CP */
        init_host_ops(hostA, &opsA);
        opsA.load_firmware = host_m4_load_firmware;
        opsA.release_firmware = host_m4_release_firmware;
        EXPECT(nagi_phx_adapter_create(&inv, &opsA, &a) == NAGI_PHX_OK, "M4_NEG_UCODE_CREATE");
        hostA->fw_corrupt_sdma = true;
        EXPECT(nagi_phx_fw_init_m4_microcode(a, true, false, false) != NAGI_PHX_OK,
               "M4_NEG_UCODE_TRUNCATED_SDMA_REJECTED");
        hostA->fw_corrupt_sdma = false;
        hostA->fw_corrupt_rlc = true;
        EXPECT(nagi_phx_fw_init_m4_microcode(a, false, true, false) != NAGI_PHX_OK,
               "M4_NEG_UCODE_OOB_RLC_REJECTED");
        hostA->fw_corrupt_rlc = false;
        hostA->fw_corrupt_cp = true;
        EXPECT(nagi_phx_fw_init_m4_microcode(a, false, false, true) != NAGI_PHX_OK,
               "M4_NEG_UCODE_TRUNCATED_CP_REJECTED");
        hostA->fw_corrupt_cp = false;
        /* partial failure (sdma + rlc + pfp + me ok, mec fails) -> MUST release all immediately before destroy! */
        hostA->fw_cp_mode = 2u;
        EXPECT(nagi_phx_fw_init_m4_microcode(a, true, true, true) != NAGI_PHX_OK &&
               hostA->fw_load_count == hostA->fw_release_count,
               "M4_NEG_PARTIAL_UCODE_FAIL_RELEASES_ALL_IMMEDIATELY");
        /* M3: RS64 *_STACK with d_sz == 0 rejected; legacy v1 MEC1_JT OOB rejected */
        hostA->fw_cp_mode = 3u;
        EXPECT(nagi_phx_check_unimplemented_trap(a, "m4_cp_rs64_stack_check") == NAGI_PHX_ERR_INVALID,
               "M4_NEG_CP_RS64_STACK_ZERO_DATA_REJECTED");
        hostA->fw_cp_mode = 4u;
        EXPECT(nagi_phx_check_unimplemented_trap(a, "m4_cp_v1_mec1_jt_check") == NAGI_PHX_ERR_INVALID,
               "M4_NEG_CP_V1_MEC1_JT_OOB_REJECTED");
        hostA->fw_cp_mode = 0u;
        nagi_phx_adapter_destroy(a);
        a = NULL;
        EXPECT(hostA->fw_load_count == hostA->fw_release_count &&
               hostA->alloc_count == hostA->free_count,
               "M4_NEG_UCODE_ZERO_LEAKS");
    }

    /* 9.9 Verify all 8 promoted M4 symbols are is_trap == false in service catalog */
    {
        const char *promoted[8] = {
            "amdgpu_ih_ring_init", "amdgpu_fence_process", "amdgpu_ib_get",
            "amdgpu_ib_schedule", "dma_fence_wait_timeout", "amdgpu_sdma_init_microcode",
            "amdgpu_gfx_rlc_init_microcode", "amdgpu_gfx_cp_init_microcode"
        };
        uint32_t found_promoted = 0u;
        uint32_t m4_cat_cnt = 0u;
        const NagiPhxServiceDesc *m4_cat = nagi_phx_service_catalog(&m4_cat_cnt);
        for (uint32_t p = 0u; p < 8u; p++) {
            for (uint32_t i = 0u; i < m4_cat_cnt; i++) {
                if (strcmp(m4_cat[i].name, promoted[p]) == 0 && !m4_cat[i].is_trap) {
                    found_promoted++;
                    break;
                }
            }
        }
        EXPECT(found_promoted == 8u, "M4_CATALOG_ALL_8_PROMOTED_IS_TRAP_FALSE");
    }

    free(hostA);
    free(hostB);
    printf("M2_SUMMARY: fails=%d\n", g_fails);
    return g_fails ? 1 : 0;
}
