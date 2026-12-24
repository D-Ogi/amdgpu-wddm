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
    h->fake_ns += 1000000ULL;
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
    /* Negative test: denied MMHUB semaphore-release write MUST propagate ALLOWLIST error, never OK. */
    hostA->deny_write_reg = 0x24080u + 0x0751u + 4u;
    hostA->deny_write_armed = true;
    EXPECT(nagi_phx_addr_flush_gpu_tlb(a, 3u, NAGI_PHX_HUB_MM0, 4u) == NAGI_PHX_ERR_ALLOWLIST,
           "NEG_TLB_SEM_RELEASE_TRAP_PROPAGATED");
    hostA->deny_write_armed = false;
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

    EXPECT(nagi_phx_check_doorbell_bounds(a, (uint32_t)(inv.bar2_doorbell_len / 4u), 0x1234u) == NAGI_PHX_ERR_ALLOWLIST &&
           hostA->doorbell_writes == 0u && strcmp(hostA->last_trap_sym, "amdgpu_mm_wdoorbell") == 0,
           "NEG_DOORBELL_OOB_REJECTED_ZERO_WRITES");
    EXPECT(nagi_phx_check_doorbell_bounds(a, 0x320u, 0x5678u) == NAGI_PHX_OK && hostA->doorbell_writes == 1u,
           "POS_DOORBELL_0x320_RDNA3_ALLOWED");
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

    free(hostA);
    free(hostB);
    printf("M2_SUMMARY: fails=%d\n", g_fails);
    return g_fails ? 1 : 0;
}
