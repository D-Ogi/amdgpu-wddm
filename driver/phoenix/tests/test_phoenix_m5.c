/*
 * M5 Phoenix Wave 1 Host Verification Suite (ADR 0022).
 *
 * Includes ONLY standard C headers and driver/phoenix/include/nagi_phoenix_api.h.
 * Links against the EXACT SAME nagi_phoenix.lib binary that links into nagi_phoenix_gate.sys.
 * Exercises real unmodified Linux v7.3 Phoenix blocks (NBIO 7.7.0, MMHUB 3.0.1, GMC 11.0,
 * IH 6.0, PSP 13.0.4, SMU 13.0.4, GFXHUB 3.0, GC 11.0.1, MES 11.0, SDMA 6.0.1) end-to-end.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nagi_phoenix_api.h"

#define M5_REG_BANK_DWORDS   0x40000u
#define M5_MAX_DMA_TRACK     128u
#define M5_MAX_MES_LOG       128u
#define M5_MAX_SMU_LOG       64u

/* Phoenix GC 11.0.1 / MP0 13.0.4 / MP1 13.0.4 / NBIO 7.7.0 relative register offsets. */
#define REG_GC_GB_ADDR_CONFIG           0x13DEu /* GC base 0 */
#define REG_GC_SCRATCH_REG0             0x2040u /* GC base 1 */
#define REG_GC_RLC_BOOTLOAD_STATUS      0x4E7Eu /* GC base 1 (gc_11_0_1) */
#define REG_GC_CP_MES_GP0_LO            0x2843u /* GC base 1 */
#define REG_GC_CP_MES_GP1_LO            0x2845u /* GC base 1 */
#define REG_GC_CP_MES_GP3_LO            0x2849u /* GC base 1 (MES sched/KIQ version) */
#define REG_GC_CP_HQD_ACTIVE            0x1FABu /* GC base 0 */
#define REG_GC_CP_HQD_DEQUEUE_REQ       0x1FC1u /* GC base 0 */
#define REG_GC_CP_HQD_PQ_BASE           0x1FB1u /* GC base 0 */
#define REG_GC_CP_HQD_PQ_BASE_HI        0x1FB2u /* GC base 0 */
#define REG_GC_SDMA0_STATUS_REG         0x0025u /* GC base 0 (SDMA0 offset = 0x1000) */
#define REG_GC_SDMA0_QUEUE0_PREEMPT     0x00B0u /* GC base 0 */

#define REG_MP0_C2PMSG_64               0x0080u /* MP0 base 0 */
#define REG_MP0_C2PMSG_67               0x0083u /* MP0 base 0 */
#define REG_MP0_C2PMSG_69               0x0085u /* MP0 base 0 */
#define REG_MP0_C2PMSG_70               0x0086u /* MP0 base 0 */
#define REG_MP0_C2PMSG_71               0x0087u /* MP0 base 0 */
#define REG_MP0_C2PMSG_81               0x0091u /* MP0 base 0 */

#define REG_MP1_C2PMSG_66               0x0282u /* MP1 base 1 (0x16400) */
#define REG_MP1_C2PMSG_90               0x029Au /* MP1 base 1 (0x16400) */

#define REG_NBIO_SELFRING_CNTL          0x00F5u /* NBIO base 2 (0xD20) */
#define REG_NBIO_PCIE_MST_CTRL_3        0x4201C6u /* NBIO base 5 (0x28000) -> PCIe indirect */

/* SMU 13.0.4 PPSMC message IDs. */
#define PPSMC_MSG_PREPARE_MP1_UNLOAD    0x0Cu
#define PPSMC_MSG_ENABLE_GFX_IMU        0x16u
#define PPSMC_MSG_ALLOW_GFXOFF          0x19u
#define PPSMC_MSG_DISALLOW_GFXOFF       0x1Au

/* PSP GFX command IDs & firmware types. */
#define PSP_CMD_SETUP_TMR               0x05u
#define PSP_CMD_LOAD_IP_FW              0x06u
#define PSP_CMD_DESTROY_TMR             0x07u
#define PSP_CMD_LOAD_TOC                0x20u
#define PSP_CMD_AUTOLOAD_RLC            0x21u

#define PSP_FW_RLC_G                    8u
#define PSP_FW_SDMA_TH0                 71u
#define PSP_FW_SDMA_TH1                 72u
#define PSP_FW_RS64_MES                 76u
#define PSP_FW_RS64_MES_STACK           77u
#define PSP_FW_RS64_KIQ                 78u
#define PSP_FW_RS64_KIQ_STACK           79u

/* MES 11.0 scheduler opcodes & doorbell indices (<< 1 for 64-bit doorbells). */
#define MES_OP_SET_HW_RSRC              0u
#define MES_OP_ADD_QUEUE                2u
#define MES_OP_REMOVE_QUEUE             3u
#define MES_OP_SUSPEND                  6u
#define MES_OP_RESUME                   7u
#define MES_OP_RESET                    8u
#define MES_OP_QUERY_STATUS             11u
#define MES_OP_MISC                     14u
#define MES_OP_SET_HW_RSRC_1            19u

#define DB_KIQ                          (0x000u << 1)
#define DB_MEC_RING0                    (0x003u << 1)
#define DB_MES_RING0                    (0x00Bu << 1)
#define DB_MES_RING1                    (0x00Cu << 1)
#define DB_GFX_RING0                    (0x08Bu << 1)
#define DB_SDMA_ENGINE0                 (0x100u << 1)

/* PM4 Packet3 opcodes. */
#define PM4_CONTEXT_CONTROL             0x28u
#define PM4_WAIT_REG_MEM                0x3Cu
#define PM4_INDIRECT_BUFFER             0x3Fu
#define PM4_PFP_SYNC_ME                 0x42u
#define PM4_RELEASE_MEM                 0x49u
#define PM4_HDP_FLUSH                   0x95u

typedef struct DmaEntry {
    bool     active;
    uint64_t mc_addr;
    uint64_t size;
    uint8_t *cpu_va;
} DmaEntry;

typedef struct MesPktLog {
    uint32_t opcode;
    uint32_t queue_type;
    uint32_t use_mmio;
    uint32_t raw_dw1;
} MesPktLog;

typedef struct PendingMesWrite {
    bool     pending;
    uint64_t addr;
    uint64_t val;
    uint32_t wait_sleeps;
} PendingMesWrite;

typedef struct M5Host {
    uint32_t  id;
    uint32_t  base_delta;
    uint32_t  regs[M5_REG_BANK_DWORDS];
    uint32_t  irql;
    uint64_t  fake_ns;

    /* Per-block base shortcuts. */
    uint32_t  gc_base0;
    uint32_t  gc_base1;
    uint32_t  mmhub_base1;
    uint32_t  nbio_base2;
    uint32_t  nbio_base5;
    uint32_t  mp0_base0;
    uint32_t  mp1_base1;

    /* Resource counters (must hit 0 leaks on teardown). */
    uint32_t  alloc_count;
    uint32_t  free_count;
    uint32_t  dma_alloc_count;
    uint32_t  dma_free_count;
    uint32_t  fw_load_count;
    uint32_t  fw_release_count;
    uint64_t  dma_next_mc;
    uint64_t  dma_next_pa;
    DmaEntry  dmas[M5_MAX_DMA_TRACK];

    /* MMIO / PCIe / doorbell telemetry. */
    uint32_t  mmio_reads;
    uint32_t  mmio_writes;
    uint32_t  gc_mmio_accesses;
    uint32_t  pcie_reads;
    uint32_t  pcie_writes;
    bool      saw_pcie_mst_ctrl3_write;
    bool      saw_selfring_enable;
    bool      saw_selfring_disable;
    uint32_t  doorbell64_writes;
    uint32_t  sleep_calls;
    uint32_t  stall_calls;
    uint32_t  trap_calls;
    int       last_trap_err;

    /* SMU mailbox log & fault injection. */
    uint32_t  smu_msgs[M5_MAX_SMU_LOG];
    uint32_t  smu_msg_count;
    uint32_t  smu_reject_msg;       /* 0 = accept all, else reject this PPSMC_MSG_* */

    /* PSP KM ring mock state. */
    uint64_t  psp_ring_mc;
    uint32_t  psp_ring_rptr_dw;
    uint32_t  psp_cmds_seen;
    bool      psp_fail_autoload;

    /* MES ring mock state. */
    uint64_t  mes_ring_mc;
    uint32_t  mes_ring_dw_mask;
    uint32_t  mes_ring_rptr_dw;
    MesPktLog mes_log[M5_MAX_MES_LOG];
    uint32_t  mes_log_count;
    bool      mes_unresponsive;
    uint32_t  mes_delay_sleeps;     /* >0: complete MES fence/status only after N sleep_ms ticks */
    PendingMesWrite pending_mes[4];

    /* Targeted fault injection knobs for every step. */
    bool      deny_nbio_write;
    bool      withhold_gmc_tlb_sem;
    uint32_t  fail_dma_alloc_at;    /* 1-based dma_alloc_count failure */
    bool      missing_mes_fw;
    bool      missing_sdma_fw;
    bool      gfx_bootload_timeout;
    bool      sdma_ring_test_timeout;
    bool      deny_gfxhub_write;
} M5Host;

static uint64_t g_m5_tid = 2001ULL;
static int g_m5_fails = 0;

static void m5_expect(int cond, const char *label, const char *expr)
{
    if (!cond) {
        printf("FAIL [%s]: %s\n", label, expr);
        g_m5_fails++;
    } else {
        printf("PASS [%s]\n", label);
    }
}
#define EXPECT(cond, label) m5_expect((cond) != 0, label, #cond)

static void wr16_le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void wr32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t rd32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd64_le(const uint8_t *p)
{
    return (uint64_t)rd32_le(p) | ((uint64_t)rd32_le(p + 4u) << 32);
}

static uint8_t *dma_mc_to_cpu(M5Host *h, uint64_t mc_addr, uint64_t len)
{
    for (uint32_t i = 0u; i < M5_MAX_DMA_TRACK; i++) {
        if (!h->dmas[i].active) {
            continue;
        }
        if (mc_addr >= h->dmas[i].mc_addr &&
            (mc_addr - h->dmas[i].mc_addr) + len <= h->dmas[i].size) {
            return h->dmas[i].cpu_va + (mc_addr - h->dmas[i].mc_addr);
        }
    }
    return NULL;
}

static void m5_flush_pending_mes(M5Host *h)
{
    for (uint32_t i = 0u; i < 4u; i++) {
        if (!h->pending_mes[i].pending) {
            continue;
        }
        if (h->pending_mes[i].wait_sleeps > 0u) {
            h->pending_mes[i].wait_sleeps--;
        }
        if (h->pending_mes[i].wait_sleeps == 0u) {
            uint8_t *p = dma_mc_to_cpu(h, h->pending_mes[i].addr, 8u);
            if (p) {
                uint64_t v = h->pending_mes[i].val;
                wr32_le(p, (uint32_t)(v & 0xFFFFFFFFULL));
                wr32_le(p + 4u, (uint32_t)(v >> 32));
            }
            h->pending_mes[i].pending = false;
        }
    }
}

static uint32_t mes_api_status_offset(uint32_t opcode)
{
    switch (opcode) {
    case MES_OP_SET_HW_RSRC:    return 200u;
    case MES_OP_ADD_QUEUE:      return 148u;
    case MES_OP_REMOVE_QUEUE:   return 20u;
    case MES_OP_SUSPEND:        return 28u;
    case MES_OP_RESUME:         return 16u;
    case MES_OP_RESET:          return 96u;
    case MES_OP_QUERY_STATUS:   return 8u;
    case MES_OP_MISC:           return 8u;
    case MES_OP_SET_HW_RSRC_1:  return 4u;
    default:                    return 0u;
    }
}

static void m5_process_mes_ring(M5Host *h, uint64_t wptr_dw)
{
    uint8_t *ring_cpu = NULL;
    uint32_t dw_mask = h->mes_ring_dw_mask ? h->mes_ring_dw_mask : 0x7FFu;

    /* Locate MES ring BO dynamically (size >= 4096 B, valid MES_API_TYPE_SCHEDULER 64-dw packet). */
    if (h->mes_ring_mc != 0ULL) {
        ring_cpu = dma_mc_to_cpu(h, h->mes_ring_mc, (uint64_t)(dw_mask + 1u) * 4ULL);
    }
    if (!ring_cpu) {
        for (uint32_t i = 0u; i < M5_MAX_DMA_TRACK; i++) {
            if (!h->dmas[i].active || h->dmas[i].size < 4096u || h->dmas[i].size > 65536u) {
                continue;
            }
            uint32_t cand_mask = (uint32_t)(h->dmas[i].size / 4u) - 1u;
            uint32_t hdr = rd32_le(h->dmas[i].cpu_va + (size_t)(h->mes_ring_rptr_dw & cand_mask) * 4u);
            if ((hdr & 0xFu) == 1u && ((hdr >> 12) & 0xFFu) == 64u) {
                h->mes_ring_mc = h->dmas[i].mc_addr;
                h->mes_ring_dw_mask = cand_mask;
                dw_mask = cand_mask;
                ring_cpu = h->dmas[i].cpu_va;
                break;
            }
        }
    }
    if (!ring_cpu) {
        return;
    }

    uint32_t target_dw = (uint32_t)(wptr_dw & dw_mask);
    uint32_t guard = 0u;
    while (h->mes_ring_rptr_dw != target_dw && guard < 32u) {
        uint8_t *pkt = ring_cpu + (size_t)h->mes_ring_rptr_dw * 4u;
        uint32_t hdr = rd32_le(pkt);
        uint32_t opcode = (hdr >> 4) & 0xFFu;
        uint32_t st_off = mes_api_status_offset(opcode);

        if (h->mes_log_count < M5_MAX_MES_LOG) {
            MesPktLog *e = &h->mes_log[h->mes_log_count++];
            e->opcode = opcode;
            e->raw_dw1 = rd32_le(pkt + 4u);
            e->queue_type = 0u;
            e->use_mmio = 0u;
            if (opcode == MES_OP_RESET) {
                /* MESAPI__RESET: queue_type is after legacy_gfx(bit0)/use_mmio(bit1)/etc. */
                uint32_t flags = rd32_le(pkt + 4u);
                e->use_mmio = (flags >> 1) & 1u;
                e->queue_type = rd32_le(pkt + 20u);
            } else if (opcode == MES_OP_ADD_QUEUE) {
                e->queue_type = rd32_le(pkt + 76u);
            } else if (opcode == MES_OP_REMOVE_QUEUE) {
                e->queue_type = rd32_le(pkt + 12u);
            }
        }

        if (!h->mes_unresponsive && st_off != 0u) {
            uint64_t fence_addr = rd64_le(pkt + st_off);
            uint64_t fence_val  = rd64_le(pkt + st_off + 8u);
            if (h->mes_delay_sleeps > 0u) {
                for (uint32_t s = 0u; s < 4u; s++) {
                    if (!h->pending_mes[s].pending) {
                        h->pending_mes[s].pending = true;
                        h->pending_mes[s].addr = fence_addr;
                        h->pending_mes[s].val = fence_val;
                        h->pending_mes[s].wait_sleeps = h->mes_delay_sleeps;
                        break;
                    }
                }
            } else {
                uint8_t *dst = dma_mc_to_cpu(h, fence_addr, 8u);
                if (dst) {
                    wr32_le(dst, (uint32_t)(fence_val & 0xFFFFFFFFULL));
                    wr32_le(dst + 4u, (uint32_t)(fence_val >> 32));
                }
            }
        }

        h->mes_ring_rptr_dw = (h->mes_ring_rptr_dw + 64u) & dw_mask;
        guard++;
    }
}

static void m5_process_psp_ring(M5Host *h, uint32_t wptr_dw)
{
    uint8_t *ring_cpu = dma_mc_to_cpu(h, h->psp_ring_mc, 4096u);
    if (!ring_cpu) {
        return;
    }
    uint32_t guard = 0u;
    while (h->psp_ring_rptr_dw != (wptr_dw & 0x3FFu) && guard < 64u) {
        uint8_t *frame = ring_cpu + (size_t)h->psp_ring_rptr_dw * 4u;
        uint64_t cmd_mc = (uint64_t)rd32_le(frame + 0u) | ((uint64_t)rd32_le(frame + 4u) << 32);
        uint64_t f_mc   = (uint64_t)rd32_le(frame + 12u) | ((uint64_t)rd32_le(frame + 16u) << 32);
        uint32_t f_val  = rd32_le(frame + 20u);
        uint8_t *cmd_cpu = dma_mc_to_cpu(h, cmd_mc, 1024u);
        uint8_t *f_cpu   = dma_mc_to_cpu(h, f_mc, 4u);

        if (cmd_cpu) {
            uint32_t cmd_id = rd32_le(cmd_cpu + 8u);
            uint32_t status = 0u;
            h->psp_cmds_seen++;
            if (cmd_id == PSP_CMD_LOAD_TOC) {
                wr32_le(cmd_cpu + 864u + 16u, 0x100000u); /* resp.tmr_size = 1 MiB */
            } else if (cmd_id == PSP_CMD_AUTOLOAD_RLC && h->psp_fail_autoload) {
                status = 0x100u;
            }
            wr32_le(cmd_cpu + 864u + 0u, status); /* resp.status */
        }
        if (f_cpu) {
            wr32_le(f_cpu, f_val);
        }
        h->psp_ring_rptr_dw = (h->psp_ring_rptr_dw + 16u) & 0x3FFu; /* 64-byte frame = 16 dwords */
        guard++;
    }
}

/* ---- Host Ops Implementation ---- */

static uint64_t m5_tid(void) { return g_m5_tid; }

static uint32_t m5_current_irql(void *ctx)
{
    M5Host *h = (M5Host *)ctx;
    return h ? h->irql : NAGI_PHX_IRQL_PASSIVE;
}

static uint64_t m5_lock_acquire(void *ctx, uint32_t *lock_word, bool irq_safe)
{
    M5Host *h = (M5Host *)ctx;
    uint32_t prev = h ? h->irql : NAGI_PHX_IRQL_PASSIVE;
    uint32_t target = irq_safe ? NAGI_PHX_IRQL_DIRQL : NAGI_PHX_IRQL_DISPATCH;
    if (h && h->irql < target) {
        h->irql = target;
    }
    if (lock_word) {
        *lock_word = 1u;
    }
    return (uint64_t)prev;
}

static void m5_lock_release(void *ctx, uint32_t *lock_word, uint64_t token, bool irq_safe)
{
    M5Host *h = (M5Host *)ctx;
    (void)irq_safe;
    if (lock_word) {
        *lock_word = 0u;
    }
    if (h) {
        h->irql = (uint32_t)token;
    }
}

static void m5_stall_us(void *ctx, uint32_t usec)
{
    M5Host *h = (M5Host *)ctx;
    if (h) {
        h->stall_calls++;
        h->fake_ns += (uint64_t)usec * 1000ULL;
    }
}

static void m5_sleep_ms(void *ctx, uint32_t msec)
{
    M5Host *h = (M5Host *)ctx;
    if (h) {
        h->sleep_calls++;
        h->fake_ns += (uint64_t)msec * 1000000ULL;
        m5_flush_pending_mes(h);
    }
}

static uint64_t m5_monotonic_ns(void *ctx)
{
    M5Host *h = (M5Host *)ctx;
    if (!h) {
        return 1000ULL;
    }
    h->fake_ns += 1000ULL;
    return h->fake_ns;
}

static bool m5_schedule_work(void *ctx, void (*fn)(void *), void *arg, uint32_t delay_ms)
{
    (void)ctx;
    (void)delay_ms;
    if (fn) {
        fn(arg);
    }
    return true;
}

static bool m5_cancel_work_sync(void *ctx, void *arg)
{
    (void)ctx;
    (void)arg;
    return false;
}

static void *m5_alloc_zero(void *ctx, size_t bytes)
{
    M5Host *h = (M5Host *)ctx;
    void *p = calloc(1u, bytes ? bytes : 1u);
    if (p && h) {
        h->alloc_count++;
    }
    return p;
}

static void m5_free_mem(void *ctx, void *ptr)
{
    M5Host *h = (M5Host *)ctx;
    if (ptr) {
        if (h) {
            h->free_count++;
        }
        free(ptr);
    }
}

static int m5_alloc_dma_bo(void *ctx, uint64_t size, uint32_t align, uint32_t domain, NagiPhxDmaBo *out_bo)
{
    M5Host *h = (M5Host *)ctx;
    uint64_t sz = (size + 4095ULL) & ~4095ULL;
    uint8_t *buf;
    (void)align;
    if (!h || !out_bo || sz == 0ULL) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (h->fail_dma_alloc_at != 0u && (h->dma_alloc_count + 1u) == h->fail_dma_alloc_at) {
        return NAGI_PHX_ERR_NOMEM;
    }
    buf = (uint8_t *)calloc(1u, (size_t)sz);
    if (!buf) {
        return NAGI_PHX_ERR_NOMEM;
    }
    h->dma_alloc_count++;
    memset(out_bo, 0, sizeof(*out_bo));
    out_bo->handle = buf;
    out_bo->cpu_va = buf;
    out_bo->size = sz;
    out_bo->in_system = (domain == 1u);
    out_bo->gpu_mc_addr = h->dma_next_mc;
    out_bo->phys_addr = h->dma_next_pa;
    h->dma_next_mc += sz + 0x10000ULL;
    h->dma_next_pa += sz + 0x10000ULL;

    for (uint32_t i = 0u; i < M5_MAX_DMA_TRACK; i++) {
        if (!h->dmas[i].active) {
            h->dmas[i].active = true;
            h->dmas[i].mc_addr = out_bo->gpu_mc_addr;
            h->dmas[i].size = sz;
            h->dmas[i].cpu_va = buf;
            break;
        }
    }
    return NAGI_PHX_OK;
}

static void m5_free_dma_bo(void *ctx, const NagiPhxDmaBo *bo)
{
    M5Host *h = (M5Host *)ctx;
    if (!h || !bo || !bo->handle) {
        return;
    }
    for (uint32_t i = 0u; i < M5_MAX_DMA_TRACK; i++) {
        if (h->dmas[i].active && h->dmas[i].cpu_va == (uint8_t *)bo->handle) {
            h->dmas[i].active = false;
            break;
        }
    }
    free(bo->handle);
    h->dma_free_count++;
}

static int m5_recover_gart(void *ctx, uint32_t *out_restored)
{
    (void)ctx;
    if (out_restored) {
        *out_restored = 4u;
    }
    return NAGI_PHX_OK;
}

static void m5_release_all_bos(void *ctx) { (void)ctx; }

static int m5_pci_read_config32(void *ctx, int where, uint32_t *out_val)
{
    (void)ctx;
    if (!out_val) {
        return NAGI_PHX_ERR_INVALID;
    }
    *out_val = (where == 4) ? 0x00100007u : 0u; /* Bus Master + Memory + IO enabled */
    return NAGI_PHX_OK;
}

static void m5_pci_set_master(void *ctx) { (void)ctx; }

static bool m5_allow_mmio(void *ctx, uint32_t dword_off, bool is_write)
{
    M5Host *h = (M5Host *)ctx;
    if (!h) {
        return false;
    }
    if (is_write && h->deny_nbio_write && dword_off == (h->nbio_base2 + REG_NBIO_SELFRING_CNTL)) {
        return false;
    }
    if (is_write && h->deny_gfxhub_write && dword_off >= h->gc_base0 && dword_off < (h->gc_base0 + 0x2000u)) {
        return false;
    }
    return true;
}

static bool is_gc_mmio_reg(const M5Host *h, uint32_t off)
{
    if (off >= h->gc_base0 && off < (h->gc_base0 + 0x4000u)) return true;
    if (off >= h->gc_base1 && off < (h->gc_base1 + 0x6000u)) return true;
    return false;
}

static uint32_t m5_rreg32(void *ctx, uint32_t dword_off, uint32_t acc_flags)
{
    M5Host *h = (M5Host *)ctx;
    uint32_t val = 0u;
    (void)acc_flags;
    if (!h) {
        return 0xFFFFFFFFu;
    }
    h->mmio_reads++;
    if (is_gc_mmio_reg(h, dword_off)) {
        h->gc_mmio_accesses++;
    }
    if (dword_off < M5_REG_BANK_DWORDS) {
        val = h->regs[dword_off];
    }
    /* MMHUB TLB invalidation semaphore (ENG0..ENG17). */
    if (!h->withhold_gmc_tlb_sem &&
        dword_off >= (h->mmhub_base1 + 0x0751u) && dword_off < (h->mmhub_base1 + 0x0751u + 18u)) {
        val = 1u;
    }
    /* MMHUB ENG17 GART flush ACK. */
    if (!h->withhold_gmc_tlb_sem && dword_off == (h->mmhub_base1 + 0x0786u) &&
        (h->regs[h->mmhub_base1 + 0x0774u] & 0x00F80001u) == 0x00F80001u) {
        val |= 1u;
    }
    /* GFXHUB VM invalidation semaphores (ENG0..ENG17 at gc_base0 + 0x1699..0x16AA) & ACKs (0x16BD..0x16CE). */
    if (dword_off >= (h->gc_base0 + 0x1699u) && dword_off <= (h->gc_base0 + 0x16AAu)) {
        val = 1u;
    }
    if (dword_off >= (h->gc_base0 + 0x16BDu) && dword_off <= (h->gc_base0 + 0x16CEu)) {
        val = 0xFFFFu;
    }
    /* PSP C2PMSG_64 ready bit (bit 31 = 1). */
    if (dword_off == (h->mp0_base0 + REG_MP0_C2PMSG_64)) {
        val |= 0x80000000u;
    }
    /* PSP SOS alive C2PMSG_81 != 0. */
    if (dword_off == (h->mp0_base0 + REG_MP0_C2PMSG_81)) {
        val = 0x1u;
    }
    /* RLC bootload status: bit 31 = BOOTLOAD_COMPLETE unless fault injected. */
    if (dword_off == (h->gc_base1 + REG_GC_RLC_BOOTLOAD_STATUS)) {
        val = h->gfx_bootload_timeout ? 0u : 0x80000000u;
    }
    /* CP MES version register: GP3_LO = sched/kiq version 0x93 (>= 0x8c & >= 0x63 & >= 0x47). */
    if (dword_off == (h->gc_base1 + REG_GC_CP_MES_GP0_LO) ||
        dword_off == (h->gc_base1 + REG_GC_CP_MES_GP1_LO) ||
        dword_off == (h->gc_base1 + REG_GC_CP_MES_GP3_LO)) {
        val = 0x00000093u;
    }
    return val;
}

static void m5_wreg32(void *ctx, uint32_t dword_off, uint32_t val, uint32_t acc_flags)
{
    M5Host *h = (M5Host *)ctx;
    (void)acc_flags;
    if (!h) {
        return;
    }
    h->mmio_writes++;
    if (is_gc_mmio_reg(h, dword_off)) {
        h->gc_mmio_accesses++;
    }
    if (dword_off < M5_REG_BANK_DWORDS) {
        h->regs[dword_off] = val;
    }
    /* NBIO doorbell selfring aperture enable/disable tracking (M5 C8). */
    if (dword_off == (h->nbio_base2 + REG_NBIO_SELFRING_CNTL)) {
        if ((val & 1u) != 0u) {
            h->saw_selfring_enable = true;
        } else {
            h->saw_selfring_disable = true;
        }
    }
    /* CP HQD dequeue clears ACTIVE immediately. */
    if (dword_off == (h->gc_base0 + REG_GC_CP_HQD_DEQUEUE_REQ) && (val & 1u) != 0u) {
        h->regs[h->gc_base0 + REG_GC_CP_HQD_ACTIVE] = 0u;
    }
    /* PSP KM ring base + wptr handling. */
    if (dword_off == (h->mp0_base0 + REG_MP0_C2PMSG_69)) {
        h->psp_ring_mc = (h->psp_ring_mc & 0xFFFFFFFF00000000ULL) | (uint64_t)val;
        h->psp_ring_rptr_dw = 0u;
    } else if (dword_off == (h->mp0_base0 + REG_MP0_C2PMSG_70)) {
        h->psp_ring_mc = (h->psp_ring_mc & 0x00000000FFFFFFFFULL) | ((uint64_t)val << 32);
    } else if (dword_off == (h->mp0_base0 + REG_MP0_C2PMSG_67)) {
        m5_process_psp_ring(h, val);
    }
    /* SMU 13.0.4 MP1 mailbox (C2PMSG_66 msg -> C2PMSG_90 resp). */
    if (dword_off == (h->mp1_base1 + REG_MP1_C2PMSG_66)) {
        if (h->smu_msg_count < M5_MAX_SMU_LOG) {
            h->smu_msgs[h->smu_msg_count++] = val;
        }
        if (h->smu_reject_msg != 0u && val == h->smu_reject_msg) {
            h->regs[h->mp1_base1 + REG_MP1_C2PMSG_90] = 0xFEu; /* SMU_RESP_Failed */
        } else {
            h->regs[h->mp1_base1 + REG_MP1_C2PMSG_90] = 1u;    /* SMU_RESP_OK */
        }
    }
}

static uint32_t m5_pcie_rreg32(void *ctx, uint32_t reg_addr)
{
    M5Host *h = (M5Host *)ctx;
    if (h) {
        h->pcie_reads++;
    }
    (void)reg_addr;
    return 0u;
}

static void m5_pcie_wreg32(void *ctx, uint32_t reg_addr, uint32_t val)
{
    M5Host *h = (M5Host *)ctx;
    (void)val;
    if (h) {
        h->pcie_writes++;
        if (reg_addr == ((h->nbio_base5 + REG_NBIO_PCIE_MST_CTRL_3) << 2)) {
            h->saw_pcie_mst_ctrl3_write = true;
        }
    }
}

static void m5_wdoorbell32(void *ctx, uint32_t index, uint32_t val)
{
    (void)ctx;
    (void)index;
    (void)val;
}

static void m5_wdoorbell64(void *ctx, uint32_t index, uint64_t val)
{
    M5Host *h = (M5Host *)ctx;
    if (!h) {
        return;
    }
    h->doorbell64_writes++;

    if (index == DB_MES_RING0) {
        m5_process_mes_ring(h, val);
    } else if (index == DB_KIQ || index == DB_MES_RING1 || index == DB_GFX_RING0 || index == DB_MEC_RING0) {
        /* Emulate gfx_v11_0_ring_test_ring: 0xCAFEDEAD -> 0xDEADBEEF in regSCRATCH_REG0. */
        uint32_t scratch = h->gc_base1 + REG_GC_SCRATCH_REG0;
        if (h->regs[scratch] == 0xCAFEDEADu) {
            h->regs[scratch] = 0xDEADBEEFu;
        }
    } else if (index == DB_SDMA_ENGINE0) {
        /* Emulate sdma_v6_0_ring_test_ring: scan WB BO for 0xCAFEDEAD -> 0xDEADBEEF. */
        if (!h->sdma_ring_test_timeout) {
            for (uint32_t i = 0u; i < M5_MAX_DMA_TRACK; i++) {
                if (!h->dmas[i].active) {
                    continue;
                }
                uint32_t dwords = (uint32_t)(h->dmas[i].size / 4u);
                for (uint32_t d = 0u; d < dwords; d++) {
                    uint8_t *p = h->dmas[i].cpu_va + (size_t)d * 4u;
                    if (rd32_le(p) == 0xCAFEDEADu) {
                        wr32_le(p, 0xDEADBEEFu);
                    }
                }
            }
        }
    }
}

static void m5_log_msg(void *ctx, uint32_t level, const char *msg)
{
    (void)ctx;
    (void)level;
    (void)msg;
}

static void m5_on_trap(void *ctx, const char *sym, uint32_t irql, int err)
{
    M5Host *h = (M5Host *)ctx;
    (void)sym;
    (void)irql;
    if (h) {
        h->trap_calls++;
        h->last_trap_err = err;
    }
}

/* ---- Synthetic Valid Phoenix Firmware Store ---- */

static int m5_load_firmware(void *ctx, const char *name, const uint8_t **out_data, size_t *out_size)
{
    M5Host *h = (M5Host *)ctx;
    uint8_t *img = NULL;
    size_t sz = 0u;
    if (!h || !name || !out_data || !out_size) {
        return NAGI_PHX_ERR_INVALID;
    }

    if (strcmp(name, "psp_13_0_4_toc.bin") == 0) {
        sz = 4096u;
        img = (uint8_t *)calloc(1u, sz);
        if (!img) return NAGI_PHX_ERR_NOMEM;
        wr32_le(img + 4u, 48u);       /* header_size_bytes */
        wr16_le(img + 8u, 1u);        /* header_version_major = 1 */
        wr16_le(img + 10u, 0u);
        wr32_le(img + 16u, 0x00130004u); /* ucode_version */
        wr32_le(img + 20u, 512u);     /* ucode_size_bytes */
        wr32_le(img + 24u, 256u);     /* ucode_array_offset_bytes */
        wr32_le(img + 32u, 1u);       /* sos.fw_version */
    } else if (strcmp(name, "psp_13_0_4_ta.bin") == 0) {
        sz = 4096u;
        img = (uint8_t *)calloc(1u, sz);
        if (!img) return NAGI_PHX_ERR_NOMEM;
        wr32_le(img + 4u, 36u);
        wr16_le(img + 8u, 2u);        /* ta_firmware_header_v2_0 */
        wr16_le(img + 10u, 0u);
        wr32_le(img + 16u, 0x00020001u);
        wr32_le(img + 24u, 256u);     /* ucode_array_offset_bytes */
        wr32_le(img + 32u, 0u);       /* ta_fw_bin_count = 0 (valid) */
    } else if (strcmp(name, "sdma_6_0_1.bin") == 0) {
        if (h->missing_sdma_fw) return NAGI_PHX_ERR_NODEV;
        sz = 4096u;
        img = (uint8_t *)calloc(1u, sz);
        if (!img) return NAGI_PHX_ERR_NOMEM;
        /* sdma_firmware_header_v2_0 (68 B): common(32 B) + 9 u32 fields */
        wr32_le(img + 4u, 68u);
        wr16_le(img + 8u, 2u);
        wr16_le(img + 10u, 0u);
        wr32_le(img + 16u, 0x00000025u); /* fw_version = 37 */
        wr32_le(img + 20u, 1024u);       /* ucode_size_bytes */
        wr32_le(img + 24u, 256u);        /* ucode_array_offset_bytes */
        wr32_le(img + 32u, 1u);          /* ucode_feature_version */
        wr32_le(img + 36u, 1024u);       /* ctx_ucode_size_bytes (TH0) */
        wr32_le(img + 48u, 1280u);       /* ctl_ucode_offset (TH1) */
        wr32_le(img + 52u, 512u);        /* ctl_ucode_size_bytes (TH1) */
    } else if (strcmp(name, "gc_11_0_1_imu.bin") == 0) {
        sz = 4096u;
        img = (uint8_t *)calloc(1u, sz);
        if (!img) return NAGI_PHX_ERR_NOMEM;
        /* imu_firmware_header_v1_0 */
        wr32_le(img + 4u, 48u);
        wr16_le(img + 8u, 1u);
        wr16_le(img + 10u, 0u);
        wr32_le(img + 16u, 0x00000042u);
        wr32_le(img + 20u, 1024u);
        wr32_le(img + 24u, 256u);
        wr32_le(img + 32u, 512u);        /* imu_iram_ucode_size_bytes */
        wr32_le(img + 36u, 256u);        /* imu_iram_ucode_offset_bytes */
        wr32_le(img + 40u, 512u);        /* imu_dram_ucode_size_bytes */
        wr32_le(img + 44u, 768u);        /* imu_dram_ucode_offset_bytes */
    } else if (strcmp(name, "gc_11_0_1_pfp.bin") == 0 ||
               strcmp(name, "gc_11_0_1_me.bin") == 0 ||
               strcmp(name, "gc_11_0_1_mec.bin") == 0) {
        sz = 4096u;
        img = (uint8_t *)calloc(1u, sz);
        if (!img) return NAGI_PHX_ERR_NOMEM;
        /* gfx_firmware_header_v2_0 (RS64) */
        wr32_le(img + 4u, 60u);
        wr16_le(img + 8u, 2u);
        wr16_le(img + 10u, 0u);
        wr32_le(img + 16u, 0x00002201u);
        wr32_le(img + 32u, 2u);          /* ucode_feature_version */
        wr32_le(img + 36u, 1024u);       /* ucode_size_bytes */
        wr32_le(img + 40u, 256u);        /* ucode_offset_bytes */
        wr32_le(img + 44u, 512u);        /* data_size_bytes */
        wr32_le(img + 48u, 1536u);       /* data_offset_bytes */
    } else if (strcmp(name, "gc_11_0_1_rlc.bin") == 0) {
        sz = 8192u;
        img = (uint8_t *)calloc(1u, sz);
        if (!img) return NAGI_PHX_ERR_NOMEM;
        /* rlc_firmware_header_v2_3 (204 B): common(32) + v2_0(72) + v2_1(52) + v2_2(16) + v2_3(32) */
        wr32_le(img + 4u, 204u);
        wr16_le(img + 8u, 2u);
        wr16_le(img + 10u, 3u);
        wr32_le(img + 16u, 0x00001105u);
        wr32_le(img + 20u, 512u);        /* RLC_G size */
        wr32_le(img + 24u, 512u);        /* RLC_G offset */
        /* v2_1 save/restore lists: cntl(116/120), gpm(132/136), srm(148/152) */
        wr32_le(img + 116u, 256u); wr32_le(img + 120u, 1024u);
        wr32_le(img + 132u, 256u); wr32_le(img + 136u, 1280u);
        wr32_le(img + 148u, 256u); wr32_le(img + 152u, 1536u);
        /* v2_2 iram/dram: (156/160), (164/168) */
        wr32_le(img + 156u, 256u); wr32_le(img + 160u, 1792u);
        wr32_le(img + 164u, 256u); wr32_le(img + 168u, 2048u);
        /* v2_3 rlcp/rlcv: (180/184), (196/200) */
        wr32_le(img + 180u, 256u); wr32_le(img + 184u, 2304u);
        wr32_le(img + 196u, 256u); wr32_le(img + 200u, 2560u);
    } else if (strcmp(name, "gc_11_0_1_mes_2.bin") == 0 ||
               strcmp(name, "gc_11_0_1_mes1.bin") == 0) {
        if (h->missing_mes_fw) return NAGI_PHX_ERR_NODEV;
        sz = 4096u;
        img = (uint8_t *)calloc(1u, sz);
        if (!img) return NAGI_PHX_ERR_NOMEM;
        /* mes_firmware_header_v1_0 */
        wr32_le(img + 4u, 72u);
        wr16_le(img + 8u, 1u);
        wr16_le(img + 10u, 0u);
        wr32_le(img + 16u, 0x00000093u); /* ucode_version */
        wr32_le(img + 32u, 0x00000093u); /* mes_ucode_version */
        wr32_le(img + 36u, 1024u);       /* mes_ucode_size_bytes */
        wr32_le(img + 40u, 256u);        /* mes_ucode_offset_bytes */
        wr32_le(img + 44u, 0x00000093u); /* mes_ucode_data_version */
        wr32_le(img + 48u, 512u);        /* mes_ucode_data_size_bytes */
        wr32_le(img + 52u, 1280u);       /* mes_ucode_data_offset_bytes */
        /* Version dword at sizeof(union amdgpu_firmware_header) (256) + 24*4 = 352. */
        wr32_le(img + 256u + 24u * 4u, 0x00000093u);
    } else {
        return NAGI_PHX_ERR_NODEV;
    }

    h->fw_load_count++;
    *out_data = img;
    *out_size = sz;
    return NAGI_PHX_OK;
}

static void m5_release_firmware(void *ctx, const uint8_t *data)
{
    M5Host *h = (M5Host *)ctx;
    if (data) {
        free((void *)(uintptr_t)data);
        if (h) {
            h->fw_release_count++;
        }
    }
}

/* ---- Inventory & Host Init Helpers ---- */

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

static void make_m5_inventory(NagiPhxInventory *inv, uint32_t base_delta)
{
    uint32_t gc_b[3]     = { 0x00001260u + base_delta, 0x0000A000u + base_delta, 0x0001C000u + base_delta };
    uint32_t mm_b[3]     = { 0x0001A000u + base_delta, 0x00024080u + base_delta, 0x00025000u + base_delta };
    uint32_t nbio_b[6]   = { 0x00000000u + base_delta, 0x00000014u + base_delta, 0x00000D20u + base_delta,
                             0x00010400u + base_delta, 0x00024180u + base_delta, 0x00028000u + base_delta };
    uint32_t hdp_b[2]    = { 0x00000F20u + base_delta, 0x00003800u + base_delta };
    uint32_t sdma_b[3]   = { 0x00001000u + base_delta, 0x00002000u + base_delta, 0x00003000u + base_delta };
    uint32_t mp0_b[6]    = { 0x00015000u + base_delta, 0x00015400u + base_delta, 0x00015800u + base_delta,
                             0x00015C00u + base_delta, 0x00015E00u + base_delta, 0x00015F00u + base_delta };
    uint32_t mp1_b[6]    = { 0x00016000u + base_delta, 0x00016400u + base_delta, 0x00016800u + base_delta,
                             0x00016C00u + base_delta, 0x00016E00u + base_delta, 0x00016F00u + base_delta };
    uint32_t dmu_b[5]    = { 0x00004000u + base_delta, 0x00005000u + base_delta, 0x00006000u + base_delta,
                             0x00007000u + base_delta, 0x00008000u + base_delta };
    uint32_t oss_b[2]    = { 0x000010A0u + base_delta, 0x000020A0u + base_delta };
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
    add_ip_row(inv, NAGI_PHX_HWID_OSSSYS, NAGI_PHX_IP_VER(6, 0, 1),  2u, oss_b);
    add_ip_row(inv, NAGI_PHX_HWID_SDMA0,  NAGI_PHX_IP_VER(6, 0, 1),  3u, sdma_b);
    add_ip_row(inv, NAGI_PHX_HWID_MP0,    NAGI_PHX_IP_VER(13, 0, 4), 6u, mp0_b);
    add_ip_row(inv, NAGI_PHX_HWID_MP1,    NAGI_PHX_IP_VER(13, 0, 4), 6u, mp1_b);
    add_ip_row(inv, NAGI_PHX_HWID_DMU,    NAGI_PHX_IP_VER(3, 1, 4),  5u, dmu_b);
    add_ip_row(inv, NAGI_PHX_HWID_VCN,    NAGI_PHX_IP_VER(4, 0, 2),  2u, dummy_b);

    inv->bar0_fb_start = 0x0000000100000000ULL;
    inv->bar0_fb_len = 0x100000000ULL;
    inv->bar2_doorbell_start = 0x0000000200000000ULL;
    inv->bar2_doorbell_len = 0x00A00000ULL; /* 10 MiB Legion Go BAR2 */
    inv->bar5_mmio_start = 0x00000000FE000000ULL;
    inv->bar5_mmio_len = (uint64_t)M5_REG_BANK_DWORDS * 4ULL;

    inv->msi_count_state = NAGI_PHX_MSI_COUNT_VERIFIED;
    inv->msi_message_count = 1u;
    inv->msi_message_number = 0u;

    inv->is_apu = true;
    inv->is_passthrough = false;
    inv->enable_mes = true;
    inv->enable_uni_mes = false;
    inv->enable_umsch_mm = false;
    inv->has_dc_support = true;
    inv->gart_pd_in_system = true;
    inv->require_m4_memory_proof = true;
    inv->enable_m5_runtime = true;

    inv->vram_start = 0x000000F400000000ULL;
    inv->vram_size = 0x0000000100000000ULL;
    inv->vram_base_offset = 0x0000000800000000ULL;
    inv->gart_start = 0x000000F500000000ULL;
    inv->gart_size = 0x0000000020000000ULL;
    inv->rmmio_remap_offset = 0x4000u;
    inv->gart_pd_addr = 0x00007F0012340000ULL;
    inv->gart_pd_size = (inv->gart_size / 4096ULL) * 8ULL;
    inv->dummy_page_pa = 0x00007F0012500000ULL;
    inv->dummy_page_size = 4096ULL;
    inv->mem_scratch_gpu_addr = inv->vram_start + 0x00400000ULL;
    inv->mem_scratch_size = 4096ULL;
    inv->vm_num_level = 3u;
    inv->vm_block_size = 9u;
    inv->vm_max_pfn = (1ULL << 36);
}

static void init_m5_host(M5Host *h, NagiPhxHostOps *ops, uint32_t id, uint32_t base_delta)
{
    memset(h, 0, sizeof(*h));
    memset(ops, 0, sizeof(*ops));
    h->id = id;
    h->base_delta = base_delta;
    h->gc_base0    = 0x00001260u + base_delta;
    h->gc_base1    = 0x0000A000u + base_delta;
    h->mmhub_base1 = 0x00024080u + base_delta;
    h->nbio_base2  = 0x00000D20u + base_delta;
    h->nbio_base5  = 0x00028000u + base_delta;
    h->mp0_base0   = 0x00015400u + base_delta; /* MP0 base 1 (mp_13_0_4_offset.h BASE_IDX=1) */
    h->mp1_base1   = 0x00016400u + base_delta;

    h->dma_next_mc = 0x000000F401000000ULL + ((uint64_t)id << 32);
    h->dma_next_pa = 0x00007F0020000000ULL + ((uint64_t)id << 32);

    /* Default live hardware registers. */
    h->regs[h->gc_base0 + REG_GC_GB_ADDR_CONFIG] = 0x00000242u;
    h->regs[h->mp1_base1 + REG_MP1_C2PMSG_90] = 1u; /* SMU_RESP_OK */

    ops->ctx = h;
    ops->rreg32 = m5_rreg32;
    ops->wreg32 = m5_wreg32;
    ops->pcie_rreg32 = m5_pcie_rreg32;
    ops->pcie_wreg32 = m5_pcie_wreg32;
    ops->pciep_rreg32 = m5_pcie_rreg32;
    ops->pciep_wreg32 = m5_pcie_wreg32;
    ops->wdoorbell32 = m5_wdoorbell32;
    ops->wdoorbell64 = m5_wdoorbell64;
    ops->allow_mmio = m5_allow_mmio;
    ops->pci_read_config32 = m5_pci_read_config32;
    ops->pci_set_master = m5_pci_set_master;
    ops->alloc_zero = m5_alloc_zero;
    ops->free_mem = m5_free_mem;
    ops->alloc_dma_bo = m5_alloc_dma_bo;
    ops->free_dma_bo = m5_free_dma_bo;
    ops->recover_gart = m5_recover_gart;
    ops->release_all_bos = m5_release_all_bos;
    ops->current_irql = m5_current_irql;
    ops->lock_acquire = m5_lock_acquire;
    ops->lock_release = m5_lock_release;
    ops->current_thread_id = m5_tid;
    ops->stall_us = m5_stall_us;
    ops->sleep_ms = m5_sleep_ms;
    ops->monotonic_ns = m5_monotonic_ns;
    ops->schedule_work = m5_schedule_work;
    ops->cancel_work_sync = m5_cancel_work_sync;
    ops->load_firmware = m5_load_firmware;
    ops->release_firmware = m5_release_firmware;
    ops->log_msg = m5_log_msg;
    ops->on_trap = m5_on_trap;
}

static bool host_has_zero_leaks(const M5Host *h)
{
    return (h->alloc_count == h->free_count) &&
           (h->dma_alloc_count == h->dma_free_count) &&
           (h->fw_load_count == h->fw_release_count);
}

static uint32_t count_mes_opcode(const M5Host *h, uint32_t opcode)
{
    uint32_t n = 0u;
    for (uint32_t i = 0u; i < h->mes_log_count; i++) {
        if (h->mes_log[i].opcode == opcode) {
            n++;
        }
    }
    return n;
}

static bool check_reverse_disjoint_journal(const NagiPhxAcquireJournal *j)
{
    if ((j->unwound_mask & j->unwind_failed_mask) != 0u) {
        return false;
    }
    if (((j->unwound_mask | j->unwind_failed_mask) & j->acquired_mask) != j->acquired_mask) {
        return false;
    }
    /* Any extra bit in unwind_failed_mask may only be partial-step cleanup of failed_step. */
    if ((j->unwind_failed_mask & ~j->acquired_mask) != 0u) {
        uint32_t extra = j->unwind_failed_mask & ~j->acquired_mask;
        if (j->failed_step < 0 || extra != (1u << (uint32_t)j->failed_step)) {
            return false;
        }
    }
    if (j->unwind_count != j->acquire_count) {
        return false;
    }
    for (uint32_t i = 0u; i < j->acquire_count; i++) {
        if (j->unwind_order[i] != j->acquire_order[j->acquire_count - 1u - i]) {
            return false;
        }
    }
    return true;
}

/* ---- Test 1: Full M5 Bring-Up, GFX 11.0.1 Config Table, Doorbells, PSP Trace, SMU, MES, Submission, IRQ ---- */
static void test_m5_full_bringup_and_runtime(void)
{
    M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
    NagiPhxHostOps ops;
    NagiPhxInventory inv;
    NagiPhxAdapter *a = NULL;
    NagiPhxGfxConfig cfg;
    NagiPhxAcquireJournal j;
    uint32_t out_val = 0u;
    int rc;

    init_m5_host(h, &ops, 1u, 0u);
    make_m5_inventory(&inv, 0u);

    rc = nagi_phx_adapter_create(&inv, &ops, &a);
    EXPECT(rc == NAGI_PHX_OK && a != NULL, "M5_FULL_CREATE");

    /* Part A: IP block table & doorbell geometry before start. */
    EXPECT(nagi_phx_check_m5_runtime(a, "check_ip_block_mes", 0u, 0u, &out_val) == NAGI_PHX_OK && out_val == 8u,
           "M5_C6_IP_BLOCK_MES_AND_KIQ_FLAG");
    EXPECT(nagi_phx_check_m5_runtime(a, "check_doorbell_geom", 0u, 0u, &out_val) == NAGI_PHX_OK && out_val == 0x400u,
           "M5_C8_DOORBELL_GEOM_NON_COLLIDING");
    EXPECT(nagi_phx_check_m5_runtime(a, "mes_bad_bar2_refused", 0u, 0u, NULL) < 0,
           "M5_NEG_C8_MES_DB_COLLISION_REFUSED");
    rc = nagi_phx_check_m5_runtime(a, "snprintf_long", 2u, 0u, &out_val);
    if (rc != NAGI_PHX_OK || out_val <= 24u) {
        printf("DIAG SNPRINTF: rc=%d out_val=%u\n", rc, out_val);
    }
    EXPECT(rc == NAGI_PHX_OK && out_val > 24u,
           "M5_M3_SNPRINTF_RESPECTS_FULL_SIZE");

    /* Part B: Full M5 order_start. */
    rc = nagi_phx_order_start(a);
    EXPECT(rc == NAGI_PHX_OK && h->trap_calls == 0u, "M5_FULL_ORDER_START_OK");

    EXPECT(nagi_phx_get_journal(a, &j) == NAGI_PHX_OK &&
           j.acquire_count == (uint32_t)NAGI_PHX_STEP_COUNT &&
           j.acquired_mask == ((1u << NAGI_PHX_STEP_COUNT) - 1u) &&
           j.failed_step == -1,
           "M5_B_ALL_11_STEPS_ACQUIRED_IN_ORDER");
    EXPECT(h->saw_pcie_mst_ctrl3_write, "M5_H7_NBIO_INIT_REGISTERS_WROTE_MST_CTRL3");
    EXPECT(h->saw_selfring_enable, "M5_C8_NBIO_SELFRING_APERTURE_ENABLED");

    /* Part A: GFX 11.0.1 Config Table (DIRQL-safe!). */
    h->irql = NAGI_PHX_IRQL_DIRQL;
    rc = nagi_phx_gfx_get_config(a, &cfg);
    h->irql = NAGI_PHX_IRQL_PASSIVE;
    EXPECT(rc == NAGI_PHX_OK &&
           cfg.ip_discovery_version == 0x0B0001u &&
           cfg.gb_addr_config == 0x00000242u &&
           cfg.vmid_mask_driver == 0x00FAu &&
           cfg.num_se == 1u && cfg.num_sa_per_se == 2u && cfg.num_cu_per_sh == 6u &&
           cfg.num_rb == 4u && cfg.num_tcc == 4u && cfg.gl2c_kib == 2048u &&
           cfg.vram_type == 12u && cfg.vram_bit_width == 128u && cfg.ids_flags == 0x09u &&
           cfg.max_ibs_per_submit == 16u &&
           cfg.vm_num_ids_gfxhub == 16u && cfg.vm_num_ids_mmhub == 16u,
           "M5_C1_GFX_CONFIG_TABLE_EXACT_PHOENIX");
    EXPECT(cfg.gfx_num_fences_mask > 0u && ((cfg.gfx_num_fences_mask + 1u) & cfg.gfx_num_fences_mask) == 0u &&
           cfg.compute_num_fences_mask > 0u && cfg.mes_num_fences_mask > 0u,
           "M5_C2_RING_NUM_FENCES_MASK_NONZERO_POT");
    EXPECT(cfg.mes_gfx_hqd_mask != 0u && cfg.mes_compute_hqd_mask != 0u,
           "M5_C7_MES_NONZERO_GFX_AND_COMPUTE_HQD_MASKS");
    EXPECT(cfg.mes_db_start_dw_offset > 0x320u &&
           ((uint64_t)cfg.mes_db_start_dw_offset * 4ULL) < inv.bar2_doorbell_len,
           "M5_C8_MES_DB_OFFSET_IN_CFG");
    EXPECT(cfg.pfp_fw_version != 0u && cfg.me_fw_version != 0u && cfg.mec_fw_version != 0u &&
           cfg.rlc_fw_version != 0u && cfg.mes_fw_version != 0u && cfg.mes_kiq_fw_version != 0u &&
           cfg.sdma_fw_version != 0u && cfg.imu_fw_version != 0u,
           "M5_C1_ALL_FW_VERSIONS_POPULATED");

    /* Part A (C4): Cleaner shader BO allocated & populated. */
    EXPECT(nagi_phx_check_m5_runtime(a, "cleaner_shader_bo", 0u, 0u, &out_val) == NAGI_PHX_OK && out_val != 0u,
           "M5_C4_CLEANER_SHADER_BO_ALLOCATED_AND_POPULATED");

    /* Part B (PSP trace): SDMA TH0/TH1 (71/72) & MES0/1 (76..79) strictly before RLC_G (8) -> AUTOLOAD_RLC. */
    {
        uint32_t trace[32];
        uint32_t cnt = 0u;
        bool autoload = false;
        int idx_th0 = -1, idx_th1 = -1, idx_mes0 = -1, idx_mes1 = -1, idx_rlc_g = -1;
        rc = nagi_phx_psp_get_load_trace(a, trace, 32u, &cnt, &autoload);
        for (uint32_t i = 0u; i < cnt; i++) {
            if (trace[i] == PSP_FW_SDMA_TH0) idx_th0 = (int)i;
            if (trace[i] == PSP_FW_SDMA_TH1) idx_th1 = (int)i;
            if (trace[i] == PSP_FW_RS64_MES) idx_mes0 = (int)i;
            if (trace[i] == PSP_FW_RS64_KIQ) idx_mes1 = (int)i;
            if (trace[i] == PSP_FW_RLC_G)    idx_rlc_g = (int)i;
        }
        EXPECT(rc == NAGI_PHX_OK && autoload && cnt >= 25u &&
               idx_th0 >= 0 && idx_th1 > idx_th0 &&
               idx_mes0 > idx_th1 && idx_mes1 > idx_mes0 &&
               idx_rlc_g > idx_mes1 && idx_rlc_g == (int)(cnt - 1u),
               "M5_B_PSP_25_SECTION_ORDER_MES_BEFORE_RLC_G_AND_AUTOLOAD");
    }

    /* Part A (C11 / R2-M1): Direct SMU_MSG_EnableGfxImu followed by SMU_MSG_DisallowGfxOff. */
    {
        int idx_imu = -1, idx_disallow = -1;
        for (uint32_t i = 0u; i < h->smu_msg_count; i++) {
            if (h->smu_msgs[i] == PPSMC_MSG_ENABLE_GFX_IMU) idx_imu = (int)i;
            if (h->smu_msgs[i] == PPSMC_MSG_DISALLOW_GFXOFF) idx_disallow = (int)i;
        }
        EXPECT(idx_imu >= 0 && idx_disallow > idx_imu, "M5_R2M1_DIRECT_SMU_DISALLOW_GFXOFF_AFTER_IMU");
    }

    /* Part C: Observed MES SET_HW_RSRC + MAP_LEGACY_QUEUE (KGQ + KCQ). */
    EXPECT(count_mes_opcode(h, MES_OP_SET_HW_RSRC) >= 1u &&
           count_mes_opcode(h, MES_OP_ADD_QUEUE) >= 2u,
           "M5_C_MES_SET_HW_RSRC_AND_MAP_KGQ_KCQ");

    /* Part C (C3): PASSIVE MES poll > 50 us via sleep_ms(1) WITHOUT NAGI_PHX_ERR_IRQL! */
    {
        uint32_t sleeps_before = h->sleep_calls;
        uint32_t traps_before = h->trap_calls;
        h->mes_delay_sleeps = 3u; /* 3 ms >> 50 us */
        rc = nagi_phx_queue_reset_legacy(a, NAGI_PHX_QUEUE_GFX, 1u);
        h->mes_delay_sleeps = 0u;
        EXPECT(rc == NAGI_PHX_OK && h->sleep_calls >= (sleeps_before + 3u) && h->trap_calls == traps_before,
               "M5_C3_MES_PASSIVE_POLL_OVER_50US_ZERO_IRQL_TRAP");
    }

    /* Part C (H2): KGQ reset uses MESAPI__RESET (use_mmio=0); KCQ reset uses SUSPEND -> RESET(use_mmio=1) -> RESUME! */
    {
        uint32_t log_before = h->mes_log_count;
        rc = nagi_phx_queue_reset_legacy(a, NAGI_PHX_QUEUE_GFX, 1u);
        bool saw_kgq_reset = false;
        for (uint32_t i = log_before; i < h->mes_log_count; i++) {
            if (h->mes_log[i].opcode == MES_OP_RESET && h->mes_log[i].use_mmio == 0u) {
                saw_kgq_reset = true;
            }
        }
        EXPECT(rc == NAGI_PHX_OK && saw_kgq_reset, "M5_H2_KGQ_RESET_VIA_MESAPI_RESET_NON_MMIO");

        /* KCQ reset (M5 H2): MMIO reset bracketed by SUSPEND -> REMOVE_QUEUE -> ADD_QUEUE -> RESUME (0 MESAPI__RESET). */
        log_before = h->mes_log_count;
        rc = nagi_phx_queue_reset_legacy(a, NAGI_PHX_QUEUE_COMPUTE, 1u);
        int idx_sus = -1, idx_rem = -1, idx_add = -1, idx_res = -1;
        bool saw_mes_reset_pkt = false;
        for (uint32_t i = log_before; i < h->mes_log_count; i++) {
            if (h->mes_log[i].opcode == MES_OP_SUSPEND && idx_sus < 0) idx_sus = (int)i;
            if (h->mes_log[i].opcode == MES_OP_REMOVE_QUEUE && idx_rem < 0) idx_rem = (int)i;
            if (h->mes_log[i].opcode == MES_OP_ADD_QUEUE && idx_add < 0) idx_add = (int)i;
            if (h->mes_log[i].opcode == MES_OP_RESUME && idx_res < 0) idx_res = (int)i;
            if (h->mes_log[i].opcode == MES_OP_RESET) saw_mes_reset_pkt = true;
        }
        EXPECT(rc == NAGI_PHX_OK && !saw_mes_reset_pkt &&
               idx_sus >= 0 && idx_rem > idx_sus && idx_add > idx_rem && idx_res > idx_add,
               "M5_H2_KCQ_RESET_VIA_SUSPEND_MMIO_RESET_RESUME");
    }

    /* Part C / D: Multi-IB submission (1..16 IBs), negative controls, PIPELINE_SYNC before VM flush (C12). */
    {
        NagiPhxIbDesc ibs[17];
        uint32_t seq1 = 0u, seq2 = 0u, seq_c = 0u, seq_s = 0u;
        uint32_t wptr_before = 0u, wptr_after = 0u;
        for (uint32_t i = 0u; i < 17u; i++) {
            ibs[i].gpu_mc_addr = 0x000000F405000000ULL + (uint64_t)i * 0x1000ULL;
            ibs[i].length_dw = 16u;
            ibs[i].flags = 0u;
        }
        /* Negative controls: 0 IBs, 17 IBs, VMID 8 (MES-reserved), VMID 15, zero MC addr. */
        EXPECT(nagi_phx_queue_submit_ibs(a, NAGI_PHX_QUEUE_GFX, 1u, 0x800400000ULL, ibs, 0u, &seq1) == NAGI_PHX_ERR_INVALID,
               "M5_NEG_SUBMIT_ZERO_IBS_REFUSED");
        EXPECT(nagi_phx_queue_submit_ibs(a, NAGI_PHX_QUEUE_GFX, 1u, 0x800400000ULL, ibs, 17u, &seq1) == NAGI_PHX_ERR_INVALID,
               "M5_NEG_SUBMIT_17_IBS_REFUSED");
        EXPECT(nagi_phx_queue_submit_ibs(a, NAGI_PHX_QUEUE_GFX, 8u, 0x800400000ULL, ibs, 1u, &seq1) == NAGI_PHX_ERR_INVALID,
               "M5_NEG_SUBMIT_VMID_8_MES_RESERVED_REFUSED");
        EXPECT(nagi_phx_queue_submit_ibs(a, NAGI_PHX_QUEUE_GFX, 15u, 0x800400000ULL, ibs, 1u, &seq1) == NAGI_PHX_ERR_INVALID,
               "M5_NEG_SUBMIT_VMID_15_MES_RESERVED_REFUSED");

        /* Positive 1-IB submission + exact C12 ring packet order inspection. */
        EXPECT(nagi_phx_check_m5_runtime(a, "get_gfx_ring_wptr", 0u, 0u, &wptr_before) == NAGI_PHX_OK, "M5_GET_WPTR_BEFORE");
        rc = nagi_phx_queue_submit_ibs(a, NAGI_PHX_QUEUE_GFX, 1u, 0x800400000ULL, ibs, 1u, &seq1);
        EXPECT(rc == NAGI_PHX_OK && seq1 >= 1u, "M5_POS_SUBMIT_1_IB_GFX");
        EXPECT(nagi_phx_check_m5_runtime(a, "get_gfx_ring_wptr", 0u, 0u, &wptr_after) == NAGI_PHX_OK && wptr_after > wptr_before,
               "M5_GET_WPTR_AFTER");

        {
            int idx_hdp = -1, idx_pipe_sync = -1, idx_vm_flush = -1, idx_cntx = -1, idx_ib = -1, idx_rel = -1;
            for (uint32_t d = wptr_before; d < wptr_after; d++) {
                uint32_t dw = 0u, dw1 = 0u;
                (void)nagi_phx_check_m5_runtime(a, "inspect_gfx_ring_dwords", d, 0u, &dw);
                if ((dw >> 30) == 3u) {
                    uint32_t op = (dw >> 8) & 0xFFu;
                    if (op == PM4_WAIT_REG_MEM) {
                        (void)nagi_phx_check_m5_runtime(a, "inspect_gfx_ring_dwords", d + 1u, 0u, &dw1);
                        if ((dw1 & (1u << 4)) == 0u && idx_hdp < 0) {
                            idx_hdp = (int)d;       /* Register-space WAIT_REG_MEM = HDP flush */
                        } else if ((dw1 & (1u << 4)) != 0u && idx_pipe_sync < 0) {
                            idx_pipe_sync = (int)d; /* Memory-space WAIT_REG_MEM = PIPELINE_SYNC */
                        }
                    }
                    if (op == PM4_PFP_SYNC_ME && idx_vm_flush < 0) idx_vm_flush = (int)d;
                    if (op == PM4_CONTEXT_CONTROL && idx_cntx < 0) idx_cntx = (int)d;
                    if (op == PM4_INDIRECT_BUFFER && idx_ib < 0) idx_ib = (int)d;
                    if (op == PM4_RELEASE_MEM && idx_rel < 0) idx_rel = (int)d;
                }
            }
            EXPECT(idx_hdp >= 0 && idx_pipe_sync > idx_hdp &&
                   idx_vm_flush > idx_pipe_sync && idx_cntx > idx_vm_flush &&
                   idx_ib > idx_cntx && idx_rel > idx_ib,
                   "M5_C12_PIPELINE_SYNC_EMITTED_STRICTLY_BEFORE_VM_FLUSH_AND_IB");
        }

        /* Positive 16-IB submission on GFX (M5 H3). */
        EXPECT(nagi_phx_check_m5_runtime(a, "get_gfx_ring_wptr", 0u, 0u, &wptr_before) == NAGI_PHX_OK, "M5_GET_WPTR_16_BEFORE");
        rc = nagi_phx_queue_submit_ibs(a, NAGI_PHX_QUEUE_GFX, 3u, 0x800400000ULL, ibs, 16u, &seq2);
        EXPECT(rc == NAGI_PHX_OK && seq2 == (seq1 + 1u), "M5_H3_POS_SUBMIT_16_IBS_GFX");
        EXPECT(nagi_phx_check_m5_runtime(a, "get_gfx_ring_wptr", 0u, 0u, &wptr_after) == NAGI_PHX_OK, "M5_GET_WPTR_16_AFTER");
        {
            uint32_t ib_pkts = 0u;
            for (uint32_t d = wptr_before; d < wptr_after; d++) {
                uint32_t dw = 0u;
                (void)nagi_phx_check_m5_runtime(a, "inspect_gfx_ring_dwords", d, 0u, &dw);
                if ((dw >> 30) == 3u && ((dw >> 8) & 0xFFu) == PM4_INDIRECT_BUFFER) {
                    ib_pkts++;
                }
            }
            EXPECT(ib_pkts == 16u, "M5_H3_ALL_16_IB_PACKETS_EMITTED");
        }

        /* Compute & SDMA multi-IB submissions. */
        EXPECT(nagi_phx_queue_submit_ibs(a, NAGI_PHX_QUEUE_COMPUTE, 4u, 0x800400000ULL, ibs, 4u, &seq_c) == NAGI_PHX_OK && seq_c >= 1u,
               "M5_POS_SUBMIT_4_IBS_COMPUTE");
        EXPECT(nagi_phx_queue_submit_ibs(a, NAGI_PHX_QUEUE_SDMA, 5u, 0x800400000ULL, ibs, 2u, &seq_s) == NAGI_PHX_OK && seq_s >= 1u,
               "M5_POS_SUBMIT_2_IBS_SDMA");

        /* DIRQL-safe fence readback. */
        {
            uint32_t comp = 0u, sub = 0u;
            EXPECT(nagi_phx_check_m5_runtime(a, "signal_queue_fence", NAGI_PHX_QUEUE_GFX, seq2, NULL) == NAGI_PHX_OK,
                   "M5_SIGNAL_GFX_FENCE");
            h->irql = NAGI_PHX_IRQL_DIRQL;
            rc = nagi_phx_queue_read_fence(a, NAGI_PHX_QUEUE_GFX, &comp, &sub);
            h->irql = NAGI_PHX_IRQL_PASSIVE;
            EXPECT(rc == NAGI_PHX_OK && comp == seq2 && sub == seq2 && h->trap_calls == 0u,
                   "M5_DIRQL_QUEUE_READ_FENCE_EXACT");
        }
    }

    /* Part C (H1, C13, H6): IH 6.0 DPC drain at DISPATCH_LEVEL (0 GC MMIO!) + non-trapping stubs. */
    {
        NagiPhxIrqDrainStats stats;
        uint32_t gc_mmio_before;

        EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_GRBM_CP, NAGI_PHX_IRQSRC_CP_EOP, NULL) == NAGI_PHX_OK, "M5_INJ_CP_EOP");
        EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_GRBM_CP, NAGI_PHX_IRQSRC_CP_BAD_OP, NULL) == NAGI_PHX_OK, "M5_INJ_CP_BAD_OP");
        EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_GRBM_CP, NAGI_PHX_IRQSRC_CP_PRIV_REG, NULL) == NAGI_PHX_OK, "M5_INJ_CP_PRIV_REG");
        EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_GRBM_CP, NAGI_PHX_IRQSRC_CP_PRIV_INST, NULL) == NAGI_PHX_OK, "M5_INJ_CP_PRIV_INST");
        EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_GFX, NAGI_PHX_IRQSRC_SDMA_TRAP, NULL) == NAGI_PHX_OK, "M5_INJ_SDMA_TRAP");
        EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_GFX, NAGI_PHX_IRQSRC_SDMA_FENCE, NULL) == NAGI_PHX_OK, "M5_INJ_SDMA_FENCE");
        EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_GFX, NAGI_PHX_IRQSRC_VM_FAULT, NULL) == NAGI_PHX_OK, "M5_INJ_UTCL2_VM_FAULT");
        EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_VMC, NAGI_PHX_IRQSRC_VM_FAULT, NULL) == NAGI_PHX_OK, "M5_INJ_MMHUB_VM_FAULT");
        EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_DF, NAGI_PHX_IRQSRC_VM_FAULT, NULL) == NAGI_PHX_OK, "M5_INJ_DF_FAULT");
        EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv", 0x00u, 0x00u, NULL) == NAGI_PHX_OK, "M5_INJ_BOGUS_CLIENT0");

        gc_mmio_before = h->gc_mmio_accesses;
        h->irql = NAGI_PHX_IRQL_DISPATCH;
        rc = nagi_phx_irq_drain_dpc(a, 32u, &stats);
        h->irql = NAGI_PHX_IRQL_PASSIVE;
        EXPECT(rc == NAGI_PHX_OK &&
               stats.drained == 10u &&
               stats.cp_eop_count == 1u &&
               stats.cp_fault_count == 3u &&
               stats.sdma_trap_count == 1u &&
               stats.sdma_fence_count == 1u &&
               stats.gfxhub_vm_fault_count == 1u &&
               stats.mmhub_vm_fault_count == 1u &&
               stats.df_fault_count == 1u &&
               stats.unhandled_count == 1u &&
               h->gc_mmio_accesses == gc_mmio_before &&
               h->trap_calls == 0u,
               "M5_H1_IH_6_0_ROUTING_EXACT_ZERO_GC_MMIO_AND_CLIENT0_UNHANDLED");

        /* Non-trapping DPC stubs (C13 & H6): 3 prior CP faults + 3 new stub calls => out_val >= 3. */
        h->irql = NAGI_PHX_IRQL_DISPATCH;
        rc = nagi_phx_check_m5_runtime(a, "dpc_non_trapping_stubs", 0x100u, 0u, &out_val);
        h->irql = NAGI_PHX_IRQL_PASSIVE;
        EXPECT(rc == NAGI_PHX_OK && out_val >= 3u && h->trap_calls == 0u,
               "M5_C13_H6_DPC_STUBS_NON_TRAPPING");
    }

    /* Part A (L3): Ring backpressure refuses overwrite with -ENOSPC. */
    EXPECT(nagi_phx_check_m5_runtime(a, "ring_backpressure", 0u, 0u, &out_val) == NAGI_PHX_ERR_NOSPC && out_val > 0u,
           "M5_L3_RING_ALLOC_BACKPRESSURE_ENOSPC");

    /* Part B (Stop): Clean reverse unwind + UNMAP_LEGACY_QUEUE + selfring disabled + idempotent 2nd stop + 0 leaks. */
    {
        uint32_t unmaps_before = count_mes_opcode(h, MES_OP_REMOVE_QUEUE);
        rc = nagi_phx_order_stop(a);
        EXPECT(rc == NAGI_PHX_OK, "M5_FULL_ORDER_STOP_OK");
        EXPECT(nagi_phx_get_journal(a, &j) == NAGI_PHX_OK && check_reverse_disjoint_journal(&j) &&
               j.unwind_failed_mask == 0u,
               "M5_B_STOP_EXACT_REVERSE_DISJOINT_UNWIND");
        EXPECT(count_mes_opcode(h, MES_OP_REMOVE_QUEUE) >= (unmaps_before + 2u),
               "M5_C_STOP_UNMAPPED_KGQ_AND_KCQ");
        EXPECT(h->saw_selfring_disable, "M5_C8_STOP_DISABLED_SELFRING_APERTURE");

        /* Idempotent 2nd stop: zero additional MMIO writes, identical unwind_count. */
        {
            uint32_t w_before = h->mmio_writes;
            uint32_t ucnt_before = j.unwind_count;
            rc = nagi_phx_order_stop(a);
            EXPECT(rc == NAGI_PHX_OK && h->mmio_writes == w_before &&
                   nagi_phx_get_journal(a, &j) == NAGI_PHX_OK && j.unwind_count == ucnt_before,
                   "M5_B_SECOND_STOP_IDEMPOTENT_ZERO_MMIO");
        }
        EXPECT(nagi_phx_check_m5_runtime(a, "check_active_bo_wb_leaks", 0u, 0u, &out_val) == NAGI_PHX_OK && out_val == 0u,
               "M5_M2_ZERO_INTERNAL_BO_WB_LEAKS_AFTER_STOP");
    }

    nagi_phx_adapter_destroy(a);
    EXPECT(host_has_zero_leaks(h), "M5_FULL_ZERO_HOST_LEAKS_AFTER_DESTROY");
    free(h);
}

/* ---- Test 2: MES Timeout WB Quarantine (C3) + Confirm Halt Release ---- */
static void test_m5_mes_timeout_wb_quarantine(void)
{
    M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
    NagiPhxHostOps ops;
    NagiPhxInventory inv;
    NagiPhxAdapter *a = NULL;
    NagiPhxStatus st;
    uint32_t q_cnt = 0u;
    int rc;

    init_m5_host(h, &ops, 2u, 0u);
    make_m5_inventory(&inv, 0u);
    EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK, "M5_MESQ_CREATE");
    EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK, "M5_MESQ_START");

    /* Make MES unresponsive -> misc_op times out and quarantines status WB slot (never reused!). */
    h->mes_unresponsive = true;
    rc = nagi_phx_check_m5_runtime(a, "mes_timeout_wb_quarantine", 0u, 0u, &q_cnt);
    EXPECT(rc == NAGI_PHX_OK && q_cnt >= 1u, "M5_C3_MES_TIMEOUT_WB_SLOT_QUARANTINED_AND_NEVER_REUSED");

    /* Unresponsive MES also stops cleanly (even if unmap times out) and confirm_gpu_halt frees quarantined WB. */
    h->mes_unresponsive = false;
    (void)nagi_phx_order_stop(a);
    EXPECT(nagi_phx_confirm_gpu_halt(a) == NAGI_PHX_OK, "M5_C3_CONFIRM_HALT_RELEASES_MES_WB");
    EXPECT(nagi_phx_get_status(a, &st) == NAGI_PHX_OK && st.quarantined_resources == 0u,
           "M5_C3_ZERO_QUARANTINED_AFTER_HALT");

    nagi_phx_adapter_destroy(a);
    EXPECT(host_has_zero_leaks(h), "M5_MESQ_ZERO_HOST_LEAKS");
    free(h);
}

/* ---- Test 3: Exhaustive Per-Step Fault Injection & Exact Reverse Unwind ---- */
typedef enum FaultKind {
    FAULT_NBIO = 0,
    FAULT_GMC_SEM,
    FAULT_IH_DMA,
    FAULT_PSP_MISSING_MES_FW,
    FAULT_PSP_AUTOLOAD_ERR,
    FAULT_SMU_ENABLE_IMU_REJECT,
    FAULT_SMU_DISALLOW_GFXOFF_REJECT,
    FAULT_GFXHUB_WRITE_DENY,
    FAULT_GFX_BOOTLOAD_TIMEOUT,
    FAULT_MES_UNRESPONSIVE,
    FAULT_SDMA_RING_TEST_TIMEOUT,
    FAULT_KIND_COUNT
} FaultKind;

static void test_m5_per_step_fault_injection(void)
{
    static const char *k_names[FAULT_KIND_COUNT] = {
        "M5_FAULT_STEP_NBIO",
        "M5_FAULT_STEP_GMC_SEM",
        "M5_FAULT_STEP_IH_DMA",
        "M5_FAULT_STEP_PSP_MISSING_MES_FW",
        "M5_FAULT_STEP_PSP_AUTOLOAD_ERR",
        "M5_FAULT_STEP_SMU_ENABLE_IMU_REJECT",
        "M5_FAULT_STEP_SMU_DISALLOW_GFXOFF_REJECT",
        "M5_FAULT_STEP_GFXHUB_WRITE_DENY",
        "M5_FAULT_STEP_GFX_BOOTLOAD_TIMEOUT",
        "M5_FAULT_STEP_MES_UNRESPONSIVE",
        "M5_FAULT_STEP_SDMA_RING_TEST_TIMEOUT",
    };

    for (uint32_t k = 0u; k < (uint32_t)FAULT_KIND_COUNT; k++) {
        M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxAcquireJournal j;
        uint32_t leaks = 0u;
        int rc;

        init_m5_host(h, &ops, 10u + k, 0u);
        make_m5_inventory(&inv, 0u);

        switch ((FaultKind)k) {
        case FAULT_NBIO:
            h->deny_nbio_write = true;
            break;
        case FAULT_GMC_SEM:
            h->withhold_gmc_tlb_sem = true;
            break;
        case FAULT_IH_DMA:
            h->fail_dma_alloc_at = 2u; /* fail inside IH ring allocation */
            break;
        case FAULT_PSP_MISSING_MES_FW:
            h->missing_mes_fw = true;
            break;
        case FAULT_PSP_AUTOLOAD_ERR:
            h->psp_fail_autoload = true;
            break;
        case FAULT_SMU_ENABLE_IMU_REJECT:
            h->smu_reject_msg = PPSMC_MSG_ENABLE_GFX_IMU;
            break;
        case FAULT_SMU_DISALLOW_GFXOFF_REJECT:
            h->smu_reject_msg = PPSMC_MSG_DISALLOW_GFXOFF;
            break;
        case FAULT_GFXHUB_WRITE_DENY:
            h->deny_gfxhub_write = true;
            break;
        case FAULT_GFX_BOOTLOAD_TIMEOUT:
            h->gfx_bootload_timeout = true;
            break;
        case FAULT_MES_UNRESPONSIVE:
            h->mes_unresponsive = true;
            break;
        case FAULT_SDMA_RING_TEST_TIMEOUT:
            h->sdma_ring_test_timeout = true;
            break;
        default:
            break;
        }

        rc = nagi_phx_adapter_create(&inv, &ops, &a);
        EXPECT(rc == NAGI_PHX_OK && a != NULL, k_names[k]);

        rc = nagi_phx_order_start(a);
        EXPECT(rc < 0, k_names[k]);

        /* Verify exact reverse-order disjoint unwind journal. */
        EXPECT(nagi_phx_get_journal(a, &j) == NAGI_PHX_OK &&
               j.failed_step >= 0 &&
               j.last_error < 0 &&
               check_reverse_disjoint_journal(&j),
               k_names[k]);

        /* Missing MES firmware MUST fail before AUTOLOAD_RLC is ever issued! */
        if ((FaultKind)k == FAULT_PSP_MISSING_MES_FW) {
            bool autoload = true;
            uint32_t cnt = 99u;
            (void)nagi_phx_psp_get_load_trace(a, NULL, 0u, &cnt, &autoload);
            EXPECT(!autoload && cnt == 0u, "M5_NEG_PSP_MISSING_MES_ZERO_AUTOLOAD");
        }

        /* SMU DisallowGfxOff rejection MUST fail at STEP_SMU without entering GFXHUB/GFX/MES/SDMA. */
        if ((FaultKind)k == FAULT_SMU_DISALLOW_GFXOFF_REJECT) {
            EXPECT(j.failed_step == (int32_t)NAGI_PHX_STEP_SMU &&
                   (j.acquired_mask & ((1u << NAGI_PHX_STEP_GFXHUB) | (1u << NAGI_PHX_STEP_GFX))) == 0u,
                   "M5_NEG_R2M1_SMU_DISALLOW_GFXOFF_REJECT_STOPS_BEFORE_GFX");
        }

        /* If MES timed out, confirm halt so any quarantined MES WB slot releases cleanly before destroy. */
        if ((FaultKind)k == FAULT_MES_UNRESPONSIVE) {
            h->mes_unresponsive = false;
            (void)nagi_phx_confirm_gpu_halt(a);
        }

        EXPECT(nagi_phx_check_m5_runtime(a, "check_active_bo_wb_leaks", 0u, 0u, &leaks) == NAGI_PHX_OK && leaks == 0u,
               k_names[k]);

        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), k_names[k]);
        free(h);
    }
}

/* ---- Test 4: D3 Lost-Access (0 MMIO After hw_access_lost) ---- */
static void test_m5_d3_zero_mmio_and_idempotent(void)
{
    M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
    NagiPhxHostOps ops;
    NagiPhxInventory inv;
    NagiPhxAdapter *a = NULL;
    NagiPhxAcquireJournal j;
    uint32_t r_before, w_before;
    uint32_t leaks = 0u;

    init_m5_host(h, &ops, 30u, 0u);
    make_m5_inventory(&inv, 0u);
    EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK, "M5_D3_CREATE");
    EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK, "M5_D3_START");

    /* Arm hw_access_lost (D3 power loss) BEFORE teardown -> strictly 0 MMIO reads & 0 MMIO writes! */
    EXPECT(nagi_phx_gfx_set_power_state(a, NAGI_PHX_GFX_POWER_D3) == NAGI_PHX_OK, "M5_D3_ARM_LOST_ACCESS");
    r_before = h->mmio_reads;
    w_before = h->mmio_writes;
    EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK, "M5_D3_STOP_AFTER_LOST_ACCESS_OK");
    EXPECT(h->mmio_reads == r_before && h->mmio_writes == w_before, "M5_D3_ZERO_MMIO_AFTER_HW_ACCESS_LOST");
    EXPECT(nagi_phx_order_d3(a) == NAGI_PHX_OK && h->mmio_reads == r_before && h->mmio_writes == w_before,
           "M5_D3_TRANSITION_IDEMPOTENT_ZERO_MMIO");
    EXPECT(nagi_phx_get_journal(a, &j) == NAGI_PHX_OK && check_reverse_disjoint_journal(&j) &&
           j.unwind_failed_mask == 0u,
           "M5_D3_EXACT_REVERSE_UNWIND");
    EXPECT(nagi_phx_check_m5_runtime(a, "check_active_bo_wb_leaks", 0u, 0u, &leaks) == NAGI_PHX_OK && leaks == 0u,
           "M5_D3_ZERO_INTERNAL_LEAKS");

    nagi_phx_adapter_destroy(a);
    EXPECT(host_has_zero_leaks(h), "M5_D3_ZERO_HOST_LEAKS");
    free(h);
}

/* ---- Test 5: Two Concurrent Phoenix Adapters Started & Stopped in Both Orders ---- */
static void test_m5_two_concurrent_adapters(void)
{
    for (int reverse_stop = 0; reverse_stop < 2; reverse_stop++) {
        M5Host *hA = (M5Host *)calloc(1u, sizeof(M5Host));
        M5Host *hB = (M5Host *)calloc(1u, sizeof(M5Host));
        NagiPhxHostOps opsA, opsB;
        NagiPhxInventory invA, invB;
        NagiPhxAdapter *a = NULL, *b = NULL;
        NagiPhxGfxConfig cfgA, cfgB;
        NagiPhxIbDesc ib = { 0x000000F406000000ULL, 8u, 0u };
        uint32_t seqA = 0u, seqB = 0u;

        init_m5_host(hA, &opsA, 40u + (uint32_t)reverse_stop, 0x0000u);
        init_m5_host(hB, &opsB, 50u + (uint32_t)reverse_stop, 0x0400u);
        make_m5_inventory(&invA, 0x0000u);
        make_m5_inventory(&invB, 0x0400u);

        /* Distinct live GB_ADDR_CONFIG on adapter B to prove zero global cross-bleed. */
        hB->regs[hB->gc_base0 + REG_GC_GB_ADDR_CONFIG] = 0x00000243u;

        EXPECT(nagi_phx_adapter_create(&invA, &opsA, &a) == NAGI_PHX_OK, "M5_2ADAPT_CREATE_A");
        EXPECT(nagi_phx_adapter_create(&invB, &opsB, &b) == NAGI_PHX_OK, "M5_2ADAPT_CREATE_B");
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK, "M5_2ADAPT_START_A");
        EXPECT(nagi_phx_order_start(b) == NAGI_PHX_OK, "M5_2ADAPT_START_B");

        EXPECT(nagi_phx_gfx_get_config(a, &cfgA) == NAGI_PHX_OK && cfgA.gb_addr_config == 0x00000242u &&
               nagi_phx_gfx_get_config(b, &cfgB) == NAGI_PHX_OK && cfgB.gb_addr_config == 0x00000243u,
               "M5_2ADAPT_ZERO_CROSS_BLEED_GB_ADDR_CONFIG");

        EXPECT(nagi_phx_queue_submit_ibs(a, NAGI_PHX_QUEUE_GFX, 1u, 0x800400000ULL, &ib, 1u, &seqA) == NAGI_PHX_OK &&
               nagi_phx_queue_submit_ibs(b, NAGI_PHX_QUEUE_GFX, 1u, 0x800400000ULL, &ib, 1u, &seqB) == NAGI_PHX_OK &&
               seqA == 1u && seqB == 1u,
               "M5_2ADAPT_INDEPENDENT_SUBMISSIONS");

        if (reverse_stop == 0) {
            EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK, "M5_2ADAPT_STOP_A_FIRST");
            EXPECT(nagi_phx_order_stop(b) == NAGI_PHX_OK, "M5_2ADAPT_STOP_B_SECOND");
        } else {
            EXPECT(nagi_phx_order_stop(b) == NAGI_PHX_OK, "M5_2ADAPT_STOP_B_FIRST");
            EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK, "M5_2ADAPT_STOP_A_SECOND");
        }

        nagi_phx_adapter_destroy(a);
        nagi_phx_adapter_destroy(b);
        EXPECT(host_has_zero_leaks(hA) && host_has_zero_leaks(hB), "M5_2ADAPT_ZERO_HOST_LEAKS");
        free(hA);
        free(hB);
    }
}

int main(void)
{
    test_m5_full_bringup_and_runtime();
    test_m5_mes_timeout_wb_quarantine();
    test_m5_per_step_fault_injection();
    test_m5_d3_zero_mmio_and_idempotent();
    test_m5_two_concurrent_adapters();

    printf("M5_SUMMARY: fails=%d\n", g_m5_fails);
    return (g_m5_fails == 0) ? 0 : 1;
}
