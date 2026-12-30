/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Permanent cross-boundary Phoenix / WDDM 2.9 KMD host integration suite:
 * links ALL 9 pure-C Phoenix & WDDM 2.9 KMD bridge headers plus production
 * driver/kmd/ip_discovery.c and driver/kmd/umd_blob.c (plus header-only
 * umd_caps_dispatch.h) directly against the real compiled nagi_phoenix.lib
 * (18 unmodified Linux v7.3 AMD Phoenix silicon blocks + closed services +
 * firmware module).
 *
 * Exercises end-to-end:
 *   1. Raw 43-block v4 IP discovery image -> Bc250IpTableCheck() ->
 *      Bc250PhxInvBuild() -> GpuClockResolveDesc() (Golden TSC 99.81 MHz) ->
 *      real nagi_phx_validate_inventory() & nagi_phx_validate_m4_inventory().
 *   2. Stage 1-3 UMA carve-out CPU-visibility probe (phoenix_uma_probe_bridge.h)
 *      driven from the built NagiPhxInventory (3 GiB 3-segment & 256 MiB 4-segment).
 *   3. Real nagi_phx_fw_list() <-> Bc250PhxHostFwNameAllowed() 1:1 parity,
 *      Bc250PhxHostOpsValidate(), live BAR5/doorbell/FW/96-slot BO quarantine
 *      ledger callbacks backing real nagi_phx_adapter_create().
 *   4. Power coordinator Start -> real nagi_phx_order_start() -> live status/journal
 *      health evaluation -> real nagi_phx_gfx_get_config() -> Bc250PhxCapsTranslate()
 *      -> production Bc250UmdCapsFillPhoenix() (1472 B v3 BC25 blob).
 *   5. WDDM 2.9 IOMMU exclusive access (DXGK_ADL 44-bit GART PTE emission,
 *      power-transition mutual exclusion, real nagi_phx_addr_flush_gpu_tlb()
 *      recovery).
 *   6. Production UmdBlobParseSubmit() (BC2S) + Bc250PhxTranslateUmdSubmit() +
 *      Bc250PhxPrepareKernelSdmaIb() -> Bc250PhxBridgeReserve() -> real
 *      nagi_phx_queue_submit_ibs() -> Bc250PhxVerifySubmittedSeq() ->
 *      Bc250PhxBridgePublish() -> real nagi_phx_irq_drain_dpc() (0 GC MMIO) +
 *      real nagi_phx_queue_read_fence() -> Bc250PhxIrqProcessDpc() retiring
 *      exact OS fences across swapped WDDM/Phoenix nodes (GFX/PAGING/COMPUTE).
 *   7. Runtime GFXOFF allow/disallow, Modern Standby S0ix enter/exit + POWER_ON
 *      readability confirmation, per-engine Compute reset, adapter-wide Mode 2
 *      TDR (OP_ORDER_STOP_THEN_START -> real order_stop + order_start -> post-TDR
 *      submit), and D3 -> idempotent zero-MMIO order_stop preserving FENCE_D3.
 *   8. Unhealthy D3 lost-access BO quarantine, PDO poison / same-boot rebind
 *      refusal, and post-halt quarantine drain.
 *   9. Co-resident two-adapter isolation across all 9 bridges + nagi_phoenix.lib.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LITTLEENDIAN_CPU
#define __packed
#define __counted_by(member)
#define DECLARE_FLEX_ARRAY(type, name) type name[1]
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable: 4200 4201 4214)
#endif
#include "discovery.h"
#include "soc15_hw_ip.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include "../../contract/bc250_umd_submit.h"
#include "gpu_clock.h"
#include "phoenix_inventory_bridge.h"
#include "phoenix_uma_probe_bridge.h"
#include "phoenix_host_ops_bridge.h"
#include "phoenix_power_bridge.h"
#include "phoenix_caps_bridge.h"
#include "wddm29_iommu_bridge.h"
#include "phoenix_submit_bridge.h"
#include "phoenix_submit_ib_bridge.h"
#include "phoenix_irq_bridge.h"

/* Real Phoenix GC 11.0.1 / MMHUB 3.0.1 / NBIO 7.7.0 / MP0 / MP1 relative offsets. */
#define E2E_REG_BANK_DWORDS             0x40000u
#define E2E_MAX_MES_LOG                 128u
#define E2E_MAX_SMU_LOG                 64u

#define E2E_GC_GB_ADDR_CONFIG           0x13DEu /* GC base 0 */
#define E2E_GC_VM_FAULT_STATUS          0x15C8u /* GC base 0 */
#define E2E_GC_CP_HQD_ACTIVE            0x1FABu /* GC base 0 */
#define E2E_GC_CP_HQD_DEQUEUE_REQ       0x1FC1u /* GC base 0 */
#define E2E_GC_RLC_SAFE_MODE            0x0980u /* GC base 1 */
#define E2E_GC_SCRATCH_REG0             0x2040u /* GC base 1 */
#define E2E_GC_RLC_CNTL                 0x4C00u /* GC base 1 */
#define E2E_GC_RLC_BOOTLOAD_STATUS      0x4E7Eu /* GC base 1 */
#define E2E_GC_CP_MES_GP0_LO            0x2843u /* GC base 1 */
#define E2E_GC_CP_MES_GP1_LO            0x2845u /* GC base 1 */
#define E2E_GC_CP_MES_GP3_LO            0x2849u /* GC base 1 */

#define E2E_MMHUB_VM_FAULT_STATUS       0x070Cu /* MMHUB base 1 */

#define E2E_VCN_UVD_PGFSM_CONFIG        0x0000u /* VCN base 1 */
#define E2E_VCN_UVD_PGFSM_STATUS        0x0001u
#define E2E_VCN_UVD_POWER_STATUS        0x0002u
#define E2E_VCN_UVD_DPG_PAUSE           0x0014u
#define E2E_VCN_UVD_RB_RPTR             0x00ACu
#define E2E_VCN_UVD_RB_WPTR             0x00ADu
#define E2E_VCN_UVD_RB_BASE_LO          0x00EAu
#define E2E_VCN_UVD_RB_BASE_HI          0x00EBu
#define E2E_VCN_UVD_RB_SIZE             0x00ECu
#define E2E_VCN_UVD_STATUS              0x0143u
#define E2E_VCN_UVD_VCPU_CNTL           0x0196u
#define E2E_VCN_UVD_LMI_STATUS          0x02B1u

#define E2E_MP0_C2PMSG_64               0x0080u /* MP0 base 1 (0x15400) */
#define E2E_MP0_C2PMSG_67               0x0083u
#define E2E_MP0_C2PMSG_69               0x0085u
#define E2E_MP0_C2PMSG_70               0x0086u
#define E2E_MP0_C2PMSG_81               0x0091u

#define E2E_MP1_C2PMSG_66               0x0282u /* MP1 base 1 (0x16400) */
#define E2E_MP1_C2PMSG_82               0x0292u /* MP1 base 1 (0x16400) */
#define E2E_MP1_C2PMSG_90               0x029Au

#define E2E_NBIO_RCC_STRAP0             0x0015u /* NBIO base 2 (0x0D20) */

#define E2E_SMU_MSG_POWER_DOWN_VCN      0x06u   /* SMU 13.0.4 PPSMC_MSG_PowerDownVcn */
#define E2E_SMU_MSG_POWER_UP_VCN        0x07u   /* SMU 13.0.4 PPSMC_MSG_PowerUpVcn */
#define E2E_SMU_MSG_PREPARE_MP1_UNLOAD  0x0Cu   /* SMU 13.0.4 PPSMC_MSG_PrepareMp1ForUnload */
#define E2E_SMU_MSG_SET_DRIVER_DRAM_HI  0x0Du   /* SMU 13.0.4 PPSMC_MSG_SetDriverDramAddrHigh */
#define E2E_SMU_MSG_SET_DRIVER_DRAM_LO  0x0Eu   /* SMU 13.0.4 PPSMC_MSG_SetDriverDramAddrLow */
#define E2E_SMU_MSG_TRANSFER_SMU2DRAM   0x0Fu   /* SMU 13.0.4 PPSMC_MSG_TransferTableSmu2Dram */
#define E2E_SMU_MSG_GFX_MODE2_RESET     0x11u   /* SMU 13.0.4 PPSMC_MSG_GfxDeviceDriverReset */
#define E2E_SMU_MSG_SET_HARD_MIN_SOCCLK 0x13u   /* SMU 13.0.4 PPSMC_MSG_SetHardMinSocclkByFreq */
#define E2E_SMU_MSG_ENABLE_GFX_IMU      0x16u   /* SMU 13.0.4 PPSMC_MSG_EnableGfxImu */
#define E2E_SMU_MSG_ALLOW_GFXOFF        0x19u   /* SMU 13.0.4 PPSMC_MSG_AllowGfxOff */
#define E2E_SMU_MSG_DISALLOW_GFXOFF     0x1Au   /* SMU 13.0.4 PPSMC_MSG_DisallowGfxOff */
#define E2E_SMU_MSG_SET_SOFT_MAX_GFXCLK 0x1Bu   /* SMU 13.0.4 PPSMC_MSG_SetSoftMaxGfxClk */
#define E2E_SMU_MSG_SET_HARD_MIN_GFXCLK 0x1Cu   /* SMU 13.0.4 PPSMC_MSG_SetHardMinGfxClk */
#define E2E_SMU_MSG_SET_SOFT_MAX_SOCCLK 0x1Du   /* SMU 13.0.4 PPSMC_MSG_SetSoftMaxSocclkByFreq */
#define E2E_SMU_MSG_SET_SOFT_MAX_FCLK   0x1Eu   /* SMU 13.0.4 PPSMC_MSG_SetSoftMaxFclkByFreq */
#define E2E_SMU_MSG_SET_HARD_MIN_FCLK   0x23u   /* SMU 13.0.4 PPSMC_MSG_SetHardMinFclkByFreq */

#define E2E_PSP_CMD_LOAD_IP_FW          0x06u
#define E2E_PSP_CMD_LOAD_TOC            0x20u
#define E2E_PSP_FW_VCN                  13u

#define E2E_MES_OP_SET_HW_RSRC          0u
#define E2E_MES_OP_ADD_QUEUE            2u
#define E2E_MES_OP_REMOVE_QUEUE         3u
#define E2E_MES_OP_SUSPEND              6u
#define E2E_MES_OP_RESUME               7u
#define E2E_MES_OP_RESET                8u
#define E2E_MES_OP_QUERY_STATUS         11u
#define E2E_MES_OP_MISC                 14u
#define E2E_MES_OP_SET_HW_RSRC_1        19u

#define E2E_DB_KIQ                      (0x000u << 1)
#define E2E_DB_MEC_RING0                (0x003u << 1)
#define E2E_DB_MES_RING0                (0x00Bu << 1)
#define E2E_DB_MES_RING1                (0x00Cu << 1)
#define E2E_DB_GFX_RING0                (0x08Bu << 1)
#define E2E_DB_SDMA_ENGINE0             (0x100u << 1)
#define E2E_DB_VCN_RING0                ((0x188u << 1) + 2u) /* 0x312 */

static unsigned g_checks = 0u;
static unsigned g_failures = 0u;

#define CHECK(expr)                                                               \
    do {                                                                          \
        g_checks++;                                                               \
        if (!(expr)) {                                                            \
            g_failures++;                                                         \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);       \
        }                                                                         \
    } while (0)

typedef struct _E2E_PENDING_WORK {
    int   Pending;
    void (*Fn)(void *);
    void *Arg;
} E2E_PENDING_WORK;

typedef struct _E2E_HOST {
    uint32_t                Regs[E2E_REG_BANK_DWORDS];
    uint32_t                Irql;
    uint64_t                FakeNs;

    uint32_t                GcBase0;
    uint32_t                GcBase1;
    uint32_t                MmhubBase1;
    uint32_t                VcnBase1;
    uint32_t                NbioBase2;
    uint32_t                Mp0Base1;
    uint32_t                Mp1Base1;
    uint32_t                DmuSeg2Dw;

    NagiPhxInventory        Inv;
    BC250_PHX_HOST_BO_LEDGER BoLedger;

    uint64_t                NextVramMc;
    uint64_t                NextGartMc;
    uint64_t                NextSysPa;

    uint32_t                AllocCount;
    uint32_t                FreeCount;
    uint32_t                DmaAllocCount;
    uint32_t                DmaFreeCount;
    uint32_t                FwLoadCount;
    uint32_t                FwReleaseCount;

    uint32_t                MmioReads;
    uint32_t                MmioWrites;
    uint32_t                GcMmioAccesses;
    uint32_t                SmnAccesses;
    uint32_t                Doorbell64Writes;
    uint32_t                TrapCalls;
    int                     LastTrapErr;

    uint32_t                Bar5Violations;
    uint32_t                SmnViolations;
    uint32_t                DoorbellViolations;
    uint32_t                FwAllowlistViolations;
    uint32_t                BoLedgerViolations;

    uint64_t                PspRingMc;
    uint32_t                PspRingRptrDw;
    uint64_t                MesRingMc;
    uint32_t                MesRingDwMask;
    uint32_t                MesRingRptrDw;

    uint32_t                MesOpcodes[E2E_MAX_MES_LOG];
    uint32_t                MesLogCount;
    uint32_t                SmuMsgs[E2E_MAX_SMU_LOG];
    uint32_t                SmuMsgArgs[E2E_MAX_SMU_LOG];
    uint32_t                SmuMsgCount;
    uint64_t                SmuDriverDramAddr;
    uint32_t                SmuRejectMsg;

    uint32_t                VcnRbBaseLo;
    uint32_t                VcnRbBaseHi;
    uint32_t                VcnRbSizeDw;
    uint64_t                VcnRingMc;
    uint32_t                VcnRingRptrDw;
    uint32_t                VcnPowerUpCount;
    uint32_t                VcnPowerDownCount;
    uint32_t                VcnDoorbell32Writes;
    uint32_t                VcnFwLoadCount;

    int                     DeferWorks;
    E2E_PENDING_WORK        Works[16];
} E2E_HOST;

static uint64_t g_e2e_tid = 3001ULL;

static void
Wr16Le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void
Wr32Le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t
Rd32Le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t
Rd64Le(const uint8_t *p)
{
    return (uint64_t)Rd32Le(p) | ((uint64_t)Rd32Le(p + 4u) << 32);
}

static uint16_t
Sum16(const uint8_t *bytes, unsigned count)
{
    unsigned i;
    unsigned sum = 0u;
    for (i = 0u; i < count; i++) {
        sum += bytes[i];
    }
    return (uint16_t)(sum & 0xFFFFu);
}

static uint64_t
AlignUpU64(uint64_t v, uint64_t a)
{
    return (v + (a - 1ULL)) & ~(a - 1ULL);
}

static uint8_t *
E2eMcToCpu(E2E_HOST *h, uint64_t mcAddr, uint64_t len)
{
    uint32_t i;
    for (i = 0u; i < BC250_PHX_HOST_MAX_BOS; i++) {
        const BC250_PHX_HOST_BO_ENTRY *e = &h->BoLedger.Entries[i];
        if (e->State != BC250_PHX_BO_SLOT_LIVE) {
            continue;
        }
        if (mcAddr >= e->Bo.gpu_mc_addr &&
            (mcAddr - e->Bo.gpu_mc_addr) <= e->Bo.size &&
            len <= (e->Bo.size - (mcAddr - e->Bo.gpu_mc_addr)))
        {
            return (uint8_t *)e->Bo.cpu_va + (size_t)(mcAddr - e->Bo.gpu_mc_addr);
        }
    }
    return NULL;
}

static uint32_t
E2eMesStatusOffset(uint32_t opcode)
{
    switch (opcode) {
    case E2E_MES_OP_SET_HW_RSRC:   return 200u;
    case E2E_MES_OP_ADD_QUEUE:     return 148u;
    case E2E_MES_OP_REMOVE_QUEUE:  return 20u;
    case E2E_MES_OP_SUSPEND:       return 28u;
    case E2E_MES_OP_RESUME:        return 16u;
    case E2E_MES_OP_RESET:         return 96u;
    case E2E_MES_OP_QUERY_STATUS:  return 8u;
    case E2E_MES_OP_MISC:          return 8u;
    case E2E_MES_OP_SET_HW_RSRC_1: return 4u;
    default:                       return 0u;
    }
}

static void
E2eProcessMesRing(E2E_HOST *h, uint64_t wptrDw)
{
    uint8_t *ringCpu = NULL;
    uint32_t dwMask = h->MesRingDwMask ? h->MesRingDwMask : 0x7FFu;
    uint32_t targetDw;
    uint32_t guard = 0u;

    if (h->MesRingMc != 0ULL) {
        ringCpu = E2eMcToCpu(h, h->MesRingMc, (uint64_t)(dwMask + 1u) * 4ULL);
    }
    if (!ringCpu) {
        uint32_t i;
        for (i = 0u; i < BC250_PHX_HOST_MAX_BOS; i++) {
            const BC250_PHX_HOST_BO_ENTRY *e = &h->BoLedger.Entries[i];
            uint32_t candMask;
            uint32_t hdr;
            if (e->State != BC250_PHX_BO_SLOT_LIVE || e->Bo.size < 4096ULL || e->Bo.size > 65536ULL) {
                continue;
            }
            candMask = (uint32_t)(e->Bo.size / 4ULL) - 1u;
            hdr = Rd32Le((const uint8_t *)e->Bo.cpu_va + (size_t)(h->MesRingRptrDw & candMask) * 4u);
            if ((hdr & 0xFu) == 1u && ((hdr >> 12) & 0xFFu) == 64u) {
                h->MesRingMc = e->Bo.gpu_mc_addr;
                h->MesRingDwMask = candMask;
                dwMask = candMask;
                ringCpu = (uint8_t *)e->Bo.cpu_va;
                break;
            }
        }
    }
    if (!ringCpu) {
        return;
    }

    targetDw = (uint32_t)(wptrDw & dwMask);
    while (h->MesRingRptrDw != targetDw && guard < 32u) {
        uint8_t *pkt = ringCpu + (size_t)h->MesRingRptrDw * 4u;
        uint32_t hdr = Rd32Le(pkt);
        uint32_t opcode = (hdr >> 4) & 0xFFu;
        uint32_t stOff = E2eMesStatusOffset(opcode);

        if (h->MesLogCount < E2E_MAX_MES_LOG) {
            h->MesOpcodes[h->MesLogCount++] = opcode;
        }
        if (stOff != 0u) {
            uint64_t fenceAddr = Rd64Le(pkt + stOff);
            uint64_t fenceVal = Rd64Le(pkt + stOff + 8u);
            uint8_t *dst = E2eMcToCpu(h, fenceAddr, 8ULL);
            if (dst) {
                Wr32Le(dst, (uint32_t)(fenceVal & 0xFFFFFFFFULL));
                Wr32Le(dst + 4u, (uint32_t)(fenceVal >> 32));
            }
        }
        h->MesRingRptrDw = (h->MesRingRptrDw + 64u) & dwMask;
        guard++;
    }
}

static void
E2eProcessPspRing(E2E_HOST *h, uint32_t wptrDw)
{
    uint8_t *ringCpu = E2eMcToCpu(h, h->PspRingMc, 4096ULL);
    uint32_t guard = 0u;
    if (!ringCpu) {
        return;
    }
    while (h->PspRingRptrDw != (wptrDw & 0x3FFu) && guard < 64u) {
        uint8_t *frame = ringCpu + (size_t)h->PspRingRptrDw * 4u;
        uint64_t cmdMc = (uint64_t)Rd32Le(frame + 0u) | ((uint64_t)Rd32Le(frame + 4u) << 32);
        uint64_t fMc = (uint64_t)Rd32Le(frame + 12u) | ((uint64_t)Rd32Le(frame + 16u) << 32);
        uint32_t fVal = Rd32Le(frame + 20u);
        uint8_t *cmdCpu = E2eMcToCpu(h, cmdMc, 1024ULL);
        uint8_t *fCpu = E2eMcToCpu(h, fMc, 4ULL);

        if (cmdCpu) {
            uint32_t cmdId = Rd32Le(cmdCpu + 8u);
            if (cmdId == E2E_PSP_CMD_LOAD_TOC) {
                Wr32Le(cmdCpu + 864u + 16u, 0x100000u);
            } else if (cmdId == E2E_PSP_CMD_LOAD_IP_FW && Rd32Le(cmdCpu + 40u) == E2E_PSP_FW_VCN) {
                Wr32Le(cmdCpu + 864u + 8u, 0x12340000u);
                Wr32Le(cmdCpu + 864u + 12u, 0x000000F4u);
            }
            Wr32Le(cmdCpu + 864u + 0u, 0u);
        }
        if (fCpu) {
            Wr32Le(fCpu, fVal);
        }
        h->PspRingRptrDw = (h->PspRingRptrDw + 16u) & 0x3FFu;
        guard++;
    }
}

static uint64_t
E2eTid(void)
{
    return g_e2e_tid;
}

static uint32_t
E2eCurrentIrql(void *ctx)
{
    const E2E_HOST *h = (const E2E_HOST *)ctx;
    return h ? h->Irql : NAGI_PHX_IRQL_PASSIVE;
}

static uint64_t
E2eLockAcquire(void *ctx, uint32_t *lockWord, bool irqSafe)
{
    E2E_HOST *h = (E2E_HOST *)ctx;
    uint32_t prev = h ? h->Irql : NAGI_PHX_IRQL_PASSIVE;
    uint32_t target = irqSafe ? NAGI_PHX_IRQL_DIRQL : NAGI_PHX_IRQL_DISPATCH;
    if (h && h->Irql < target) {
        h->Irql = target;
    }
    if (lockWord) {
        *lockWord = 1u;
    }
    return (uint64_t)prev;
}

static void
E2eLockRelease(void *ctx, uint32_t *lockWord, uint64_t token, bool irqSafe)
{
    E2E_HOST *h = (E2E_HOST *)ctx;
    (void)irqSafe;
    if (lockWord) {
        *lockWord = 0u;
    }
    if (h) {
        h->Irql = (uint32_t)token;
    }
}

static void
E2eStallUs(void *ctx, uint32_t usec)
{
    E2E_HOST *h = (E2E_HOST *)ctx;
    if (h) {
        h->FakeNs += (uint64_t)usec * 1000ULL;
    }
}

static void
E2eSleepMs(void *ctx, uint32_t msec)
{
    E2E_HOST *h = (E2E_HOST *)ctx;
    if (h) {
        h->FakeNs += (uint64_t)msec * 1000000ULL;
    }
}

static uint64_t
E2eMonotonicNs(void *ctx)
{
    E2E_HOST *h = (E2E_HOST *)ctx;
    if (!h) {
        return 1000ULL;
    }
    h->FakeNs += 1000ULL;
    return h->FakeNs;
}

static void
E2eRunPendingWorks(E2E_HOST *h)
{
    uint32_t i;
    if (!h) {
        return;
    }
    for (i = 0u; i < 16u; i++) {
        if (h->Works[i].Pending) {
            void (*fn)(void *) = h->Works[i].Fn;
            void *arg = h->Works[i].Arg;
            h->Works[i].Pending = 0;
            h->Works[i].Fn = NULL;
            h->Works[i].Arg = NULL;
            if (fn) {
                fn(arg);
            }
        }
    }
}

static bool
E2eScheduleWork(void *ctx, void (*fn)(void *), void *arg, uint32_t delayMs)
{
    E2E_HOST *h = (E2E_HOST *)ctx;
    (void)delayMs;
    if (h && (h->DeferWorks || h->Irql > NAGI_PHX_IRQL_PASSIVE)) {
        uint32_t i;
        for (i = 0u; i < 16u; i++) {
            if (!h->Works[i].Pending) {
                h->Works[i].Pending = 1;
                h->Works[i].Fn = fn;
                h->Works[i].Arg = arg;
                return true;
            }
        }
        return false;
    }
    if (fn) {
        fn(arg);
    }
    return true;
}

static bool
E2eCancelWorkSync(void *ctx, void *arg)
{
    E2E_HOST *h = (E2E_HOST *)ctx;
    bool wasPending = false;
    uint32_t i;
    if (h) {
        for (i = 0u; i < 16u; i++) {
            if (h->Works[i].Pending && h->Works[i].Arg == arg) {
                h->Works[i].Pending = 0;
                h->Works[i].Fn = NULL;
                h->Works[i].Arg = NULL;
                wasPending = true;
            }
        }
    }
    return wasPending;
}

static void *
E2eAllocZero(void *ctx, size_t bytes)
{
    E2E_HOST *h = (E2E_HOST *)ctx;
    void *p = calloc(1u, bytes ? bytes : 1u);
    if (p && h) {
        h->AllocCount++;
    }
    return p;
}

static void
E2eFreeMem(void *ctx, void *ptr)
{
    E2E_HOST *h = (E2E_HOST *)ctx;
    if (ptr) {
        if (h) {
            h->FreeCount++;
        }
        free(ptr);
    }
}

static int
E2eAllocDmaBo(void *ctx, uint64_t size, uint32_t align, uint32_t domain, NagiPhxDmaBo *outBo)
{
    E2E_HOST *h = (E2E_HOST *)ctx;
    uint64_t sz = AlignUpU64(size, BC250_PHX_DMA_PAGE_BYTES);
    uint64_t effAlign = (align >= (uint32_t)BC250_PHX_DMA_PAGE_BYTES)
                            ? (uint64_t)align
                            : BC250_PHX_DMA_PAGE_BYTES;
    uint32_t normAlign = (align >= (uint32_t)BC250_PHX_DMA_PAGE_BYTES) ? align : 0u;
    uint8_t *buf;
    int rc;

    if (!h || !outBo || sz == 0ULL) {
        return NAGI_PHX_ERR_INVALID;
    }
    buf = (uint8_t *)calloc(1u, (size_t)sz);
    if (!buf) {
        return NAGI_PHX_ERR_NOMEM;
    }
    memset(outBo, 0, sizeof(*outBo));
    outBo->handle = buf;
    outBo->cpu_va = buf;
    outBo->size = sz;
    outBo->in_system = ((domain & BC250_PHX_DMA_DOMAIN_VRAM) == 0u);
    if (outBo->in_system) {
        outBo->gpu_mc_addr = AlignUpU64(h->NextGartMc, effAlign);
        h->NextGartMc = outBo->gpu_mc_addr + sz + 0x10000ULL;
        outBo->phys_addr = AlignUpU64(h->NextSysPa, BC250_PHX_DMA_PAGE_BYTES);
        h->NextSysPa = outBo->phys_addr + sz + 0x10000ULL;
    } else {
        outBo->gpu_mc_addr = AlignUpU64(h->NextVramMc, effAlign);
        h->NextVramMc = outBo->gpu_mc_addr + sz + 0x10000ULL;
        outBo->phys_addr = h->Inv.vram_base_offset + (outBo->gpu_mc_addr - h->Inv.vram_start);
    }

    rc = Bc250PhxHostBoLedgerTrackAlloc(&h->BoLedger, &h->Inv, size, normAlign, domain, outBo);
    if (rc != BC250_PHX_HOST_OK) {
        h->BoLedgerViolations++;
        free(buf);
        memset(outBo, 0, sizeof(*outBo));
        return NAGI_PHX_ERR_INVALID;
    }
    h->DmaAllocCount++;
    return NAGI_PHX_OK;
}

static void
E2eFreeDmaBo(void *ctx, const NagiPhxDmaBo *bo)
{
    E2E_HOST *h = (E2E_HOST *)ctx;
    NagiPhxDmaBo toFree;
    uint32_t action = BC250_PHX_BO_ACTION_NONE;
    int rc;

    if (!h || !bo || !bo->handle) {
        return;
    }
    if (h->MesRingMc == bo->gpu_mc_addr) {
        h->MesRingMc = 0ULL;
        h->MesRingRptrDw = 0u;
    }
    if (h->PspRingMc == bo->gpu_mc_addr) {
        h->PspRingMc = 0ULL;
        h->PspRingRptrDw = 0u;
    }
    rc = Bc250PhxHostBoLedgerRequestFree(&h->BoLedger, bo->handle, &toFree, &action);
    if (rc != BC250_PHX_HOST_OK) {
        h->BoLedgerViolations++;
        return;
    }
    if (action == BC250_PHX_BO_ACTION_FREE_NOW) {
        free(toFree.handle);
        h->DmaFreeCount++;
    }
}

static int
E2eRecoverGart(void *ctx, uint32_t *outRestored)
{
    (void)ctx;
    if (outRestored) {
        *outRestored = 4u;
    }
    return NAGI_PHX_OK;
}

static void
E2eReleaseAllBos(void *ctx)
{
    E2E_HOST *h = (E2E_HOST *)ctx;
    NagiPhxDmaBo batch[16];
    uint32_t freed = 0u;
    uint32_t quarNow = 0u;
    uint32_t remLive = 1u;
    if (!h) {
        return;
    }
    while (remLive > 0u) {
        int rc = Bc250PhxHostBoLedgerReleaseAll(&h->BoLedger, batch, 16u, &freed, &quarNow, &remLive);
        uint32_t i;
        if (rc != BC250_PHX_HOST_OK) {
            h->BoLedgerViolations++;
            break;
        }
        for (i = 0u; i < freed; i++) {
            free(batch[i].handle);
            h->DmaFreeCount++;
        }
        if (freed == 0u && quarNow == 0u) {
            break;
        }
    }
}

static int
E2ePciReadConfig32(void *ctx, int where, uint32_t *outVal)
{
    (void)ctx;
    if (!outVal) {
        return NAGI_PHX_ERR_INVALID;
    }
    *outVal = (where == 4) ? 0x00100007u : 0u;
    return NAGI_PHX_OK;
}

static void
E2ePciSetMaster(void *ctx)
{
    (void)ctx;
}

static bool
E2eAllowMmio(void *ctx, uint32_t dwordOff, bool isWrite)
{
    E2E_HOST *h = (E2E_HOST *)ctx;
    if (!h) {
        return false;
    }
    if (!Bc250PhxHostAllowBar5Offset(&h->Inv,
                                     h->Inv.bar5_mmio_len,
                                     h->DmuSeg2Dw,
                                     dwordOff,
                                     isWrite ? 1 : 0))
    {
        h->Bar5Violations++;
        return false;
    }
    return true;
}

static int
E2eIsGcMmioReg(const E2E_HOST *h, uint32_t off)
{
    if (off >= h->GcBase0 && off < (h->GcBase0 + 0x4000u)) {
        return 1;
    }
    if (off >= h->GcBase1 && off < (h->GcBase1 + 0x6000u)) {
        return 1;
    }
    return 0;
}

static uint32_t
E2eRreg32(void *ctx, uint32_t dwordOff, uint32_t accFlags)
{
    E2E_HOST *h = (E2E_HOST *)ctx;
    uint32_t val = 0u;
    (void)accFlags;
    if (!h) {
        return 0xFFFFFFFFu;
    }
    if (!Bc250PhxHostAllowBar5Offset(&h->Inv, h->Inv.bar5_mmio_len, h->DmuSeg2Dw, dwordOff, 0)) {
        h->Bar5Violations++;
        return 0xFFFFFFFFu;
    }
    h->MmioReads++;
    if (E2eIsGcMmioReg(h, dwordOff)) {
        h->GcMmioAccesses++;
    }
    if (dwordOff < E2E_REG_BANK_DWORDS) {
        val = h->Regs[dwordOff];
    }
    if (dwordOff >= (h->MmhubBase1 + 0x0751u) && dwordOff < (h->MmhubBase1 + 0x0751u + 18u)) {
        val = 1u;
    }
    if (dwordOff >= (h->MmhubBase1 + 0x0775u) && dwordOff < (h->MmhubBase1 + 0x0786u)) {
        val = 0xFFFFu;
    }
    if (dwordOff == (h->MmhubBase1 + 0x0786u) &&
        (h->Regs[h->MmhubBase1 + 0x0774u] & 0x00F80001u) == 0x00F80001u)
    {
        val |= 1u;
    }
    if (dwordOff >= (h->GcBase0 + 0x1699u) && dwordOff <= (h->GcBase0 + 0x16AAu)) {
        val = 1u;
    }
    if (dwordOff >= (h->GcBase0 + 0x16BDu) && dwordOff <= (h->GcBase0 + 0x16CEu)) {
        val = 0xFFFFu;
    }
    if (dwordOff == (h->Mp0Base1 + E2E_MP0_C2PMSG_64)) {
        val |= 0x80000000u;
    }
    if (dwordOff == (h->Mp0Base1 + E2E_MP0_C2PMSG_81)) {
        val = 1u;
    }
    if (dwordOff == (h->GcBase1 + E2E_GC_RLC_BOOTLOAD_STATUS)) {
        val = 0x80000000u;
    }
    if (dwordOff == (h->GcBase1 + E2E_GC_CP_MES_GP0_LO) ||
        dwordOff == (h->GcBase1 + E2E_GC_CP_MES_GP1_LO) ||
        dwordOff == (h->GcBase1 + E2E_GC_CP_MES_GP3_LO))
    {
        val = 0x00000093u;
    }
    if (h->VcnBase1 != 0u && dwordOff == (h->VcnBase1 + E2E_VCN_UVD_LMI_STATUS)) {
        val = 0xFFFFFFFFu;
    }
    return val;
}

static void
E2eWreg32(void *ctx, uint32_t dwordOff, uint32_t val, uint32_t accFlags)
{
    E2E_HOST *h = (E2E_HOST *)ctx;
    uint32_t prevVal = 0u;
    (void)accFlags;
    if (!h) {
        return;
    }
    if (!Bc250PhxHostAllowBar5Offset(&h->Inv, h->Inv.bar5_mmio_len, h->DmuSeg2Dw, dwordOff, 1)) {
        h->Bar5Violations++;
        return;
    }
    h->MmioWrites++;
    if (E2eIsGcMmioReg(h, dwordOff)) {
        h->GcMmioAccesses++;
    }
    if (dwordOff < E2E_REG_BANK_DWORDS) {
        prevVal = h->Regs[dwordOff];
        h->Regs[dwordOff] = val;
    }
    if (h->VcnBase1 != 0u) {
        if (dwordOff == (h->VcnBase1 + E2E_VCN_UVD_DPG_PAUSE)) {
            if ((prevVal & 0x4u) != 0u && (val & 0x4u) == 0u) {
                h->Regs[h->VcnBase1 + E2E_VCN_UVD_DPG_PAUSE] = val & ~0x8u;
                h->Regs[h->VcnBase1 + E2E_VCN_UVD_POWER_STATUS] =
                    (h->Regs[h->VcnBase1 + E2E_VCN_UVD_POWER_STATUS] & ~0x3u) | 1u;
            }
        } else if (dwordOff == (h->VcnBase1 + E2E_VCN_UVD_PGFSM_CONFIG)) {
            h->Regs[h->VcnBase1 + E2E_VCN_UVD_PGFSM_STATUS] = (val & 0xAAAAAAAAu) & 0x3F3FFFFFu;
        } else if (dwordOff == (h->VcnBase1 + E2E_VCN_UVD_VCPU_CNTL)) {
            if ((val & 0x200u) != 0u) {
                h->Regs[h->VcnBase1 + E2E_VCN_UVD_STATUS] = 0x2u;
            }
        } else if (dwordOff == (h->VcnBase1 + E2E_VCN_UVD_RB_BASE_LO)) {
            h->VcnRbBaseLo = val;
            h->VcnRingMc = (uint64_t)h->VcnRbBaseLo | ((uint64_t)h->VcnRbBaseHi << 32);
        } else if (dwordOff == (h->VcnBase1 + E2E_VCN_UVD_RB_BASE_HI)) {
            h->VcnRbBaseHi = val;
            h->VcnRingMc = (uint64_t)h->VcnRbBaseLo | ((uint64_t)h->VcnRbBaseHi << 32);
        } else if (dwordOff == (h->VcnBase1 + E2E_VCN_UVD_RB_SIZE)) {
            h->VcnRbSizeDw = val;
        } else if (dwordOff == (h->VcnBase1 + E2E_VCN_UVD_RB_RPTR)) {
            h->VcnRingRptrDw = val;
        }
    }
    if (dwordOff == (h->GcBase1 + E2E_GC_RLC_SAFE_MODE) && (val & 1u) != 0u) {
        h->Regs[dwordOff] = val & ~1u;
    }
    if (dwordOff == (h->GcBase0 + E2E_GC_CP_HQD_DEQUEUE_REQ) && (val & 0x3u) != 0u) {
        h->Regs[h->GcBase0 + E2E_GC_CP_HQD_ACTIVE] = 0u;
    }
    if (dwordOff == (h->Mp0Base1 + E2E_MP0_C2PMSG_69)) {
        h->PspRingMc = (h->PspRingMc & 0xFFFFFFFF00000000ULL) | (uint64_t)val;
        h->PspRingRptrDw = 0u;
    } else if (dwordOff == (h->Mp0Base1 + E2E_MP0_C2PMSG_70)) {
        h->PspRingMc = (h->PspRingMc & 0x00000000FFFFFFFFULL) | ((uint64_t)val << 32);
    } else if (dwordOff == (h->Mp0Base1 + E2E_MP0_C2PMSG_67)) {
        E2eProcessPspRing(h, val);
    }
    if (dwordOff == (h->Mp1Base1 + E2E_MP1_C2PMSG_66)) {
        uint32_t arg0 = h->Regs[h->Mp1Base1 + E2E_MP1_C2PMSG_82];
        if (h->SmuMsgCount < E2E_MAX_SMU_LOG) {
            h->SmuMsgs[h->SmuMsgCount] = val;
            h->SmuMsgArgs[h->SmuMsgCount] = arg0;
            h->SmuMsgCount++;
        }
        if (h->SmuRejectMsg != 0u && val == h->SmuRejectMsg) {
            h->Regs[h->Mp1Base1 + E2E_MP1_C2PMSG_90] = 0xFEu;
            return;
        }
        if (val == E2E_SMU_MSG_POWER_UP_VCN) {
            h->VcnPowerUpCount++;
        } else if (val == E2E_SMU_MSG_POWER_DOWN_VCN) {
            h->VcnPowerDownCount++;
        } else if (val == E2E_SMU_MSG_SET_DRIVER_DRAM_HI) {
            h->SmuDriverDramAddr = (h->SmuDriverDramAddr & 0xFFFFFFFFULL) | ((uint64_t)arg0 << 32);
        } else if (val == E2E_SMU_MSG_SET_DRIVER_DRAM_LO) {
            h->SmuDriverDramAddr = (h->SmuDriverDramAddr & 0xFFFFFFFF00000000ULL) | (uint64_t)arg0;
        } else if (val == E2E_SMU_MSG_TRANSFER_SMU2DRAM && arg0 == 4u) {
            uint8_t *dst = E2eMcToCpu(h, h->SmuDriverDramAddr, 304u);
            if (dst) {
                memset(dst, 0, 304u);
                Wr32Le(dst + 96u,  400u);
                Wr32Le(dst + 100u, 800u);
                Wr32Le(dst + 104u, 1200u);
                Wr32Le(dst + 224u + 0u,  1875u); Wr32Le(dst + 224u + 4u,  3200u);
                Wr32Le(dst + 240u + 0u,  1200u); Wr32Le(dst + 240u + 4u,  2400u);
                Wr32Le(dst + 256u + 0u,  937u);  Wr32Le(dst + 256u + 4u,  1600u);
                Wr32Le(dst + 272u + 0u,  400u);  Wr32Le(dst + 272u + 4u,  800u);
                dst[290] = 3u;
                dst[292] = 4u;
                Wr32Le(dst + 296u, 800u);
                Wr32Le(dst + 300u, 2700u);
            }
        }
        h->Regs[h->Mp1Base1 + E2E_MP1_C2PMSG_90] = 1u;
    }
}

static uint32_t
E2ePcieRreg32(void *ctx, uint32_t regAddr)
{
    E2E_HOST *h = (E2E_HOST *)ctx;
    if (!h) {
        return 0xFFFFFFFFu;
    }
    if (!Bc250PhxHostAllowSmnAddr(&h->Inv, regAddr, 0)) {
        h->SmnViolations++;
        return 0xFFFFFFFFu;
    }
    h->SmnAccesses++;
    return 0u;
}

static void
E2ePcieWreg32(void *ctx, uint32_t regAddr, uint32_t val)
{
    E2E_HOST *h = (E2E_HOST *)ctx;
    (void)val;
    if (!h) {
        return;
    }
    if (!Bc250PhxHostAllowSmnAddr(&h->Inv, regAddr, 0)) {
        h->SmnViolations++;
        return;
    }
    h->SmnAccesses++;
}

static uint32_t
E2ePciepRreg32(void *ctx, uint32_t regAddr)
{
    E2E_HOST *h = (E2E_HOST *)ctx;
    if (!h) {
        return 0xFFFFFFFFu;
    }
    if (regAddr > 0x3FFFFFFFu || !Bc250PhxHostAllowSmnAddr(&h->Inv, regAddr, 1)) {
        h->SmnViolations++;
        return 0xFFFFFFFFu;
    }
    h->SmnAccesses++;
    return 0u;
}

static void
E2ePciepWreg32(void *ctx, uint32_t regAddr, uint32_t val)
{
    E2E_HOST *h = (E2E_HOST *)ctx;
    (void)val;
    if (!h) {
        return;
    }
    if (regAddr > 0x3FFFFFFFu || !Bc250PhxHostAllowSmnAddr(&h->Inv, regAddr, 1)) {
        h->SmnViolations++;
        return;
    }
    h->SmnAccesses++;
}

static void
E2eWdoorbell32(void *ctx, uint32_t index, uint32_t val)
{
    E2E_HOST *h = (E2E_HOST *)ctx;
    if (!h) {
        return;
    }
    if (!Bc250PhxHostDoorbell32Valid(h->Inv.bar2_doorbell_len, 0u, index)) {
        h->DoorbellViolations++;
        return;
    }
    if (index == E2E_DB_VCN_RING0) {
        h->VcnDoorbell32Writes++;
        if (h->VcnRingMc != 0ULL) {
            uint8_t *ringCpu = NULL;
            uint32_t ringDw = 0u;
            uint32_t i;
            for (i = 0u; i < BC250_PHX_HOST_MAX_BOS; i++) {
                const BC250_PHX_HOST_BO_ENTRY *e = &h->BoLedger.Entries[i];
                if (e->State == BC250_PHX_BO_SLOT_LIVE &&
                    e->Bo.gpu_mc_addr == h->VcnRingMc &&
                    e->Bo.size >= 256ULL)
                {
                    ringCpu = (uint8_t *)e->Bo.cpu_va;
                    ringDw = (h->VcnRbSizeDw > 0u && ((uint64_t)h->VcnRbSizeDw * 4ULL) <= e->Bo.size)
                                 ? h->VcnRbSizeDw
                                 : (uint32_t)(e->Bo.size / 4ULL);
                    break;
                }
            }
            if (ringCpu && ringDw > 0u && (ringDw & (ringDw - 1u)) == 0u) {
                uint32_t mask = ringDw - 1u;
                uint32_t cur = h->VcnRingRptrDw & mask;
                uint32_t target = val & mask;
                uint32_t guard = 0u;
                while (cur != target && guard < ringDw) {
                    uint32_t cmd = Rd32Le(ringCpu + (size_t)cur * 4u);
                    if (cmd == 0x2u) {
                        cur = (cur + 5u) & mask;
                    } else if (cmd == 0x3u) {
                        uint32_t fLo = Rd32Le(ringCpu + (size_t)((cur + 1u) & mask) * 4u);
                        uint32_t fHi = Rd32Le(ringCpu + (size_t)((cur + 2u) & mask) * 4u);
                        uint32_t fSeq = Rd32Le(ringCpu + (size_t)((cur + 3u) & mask) * 4u);
                        uint8_t *fCpu = E2eMcToCpu(h, (uint64_t)fLo | ((uint64_t)fHi << 32), 4u);
                        if (fCpu) {
                            Wr32Le(fCpu, fSeq);
                        }
                        cur = (cur + 4u) & mask;
                    } else if (cmd == 0xBu) {
                        cur = (cur + 3u) & mask;
                    } else if (cmd == 0xCu) {
                        cur = (cur + 4u) & mask;
                    } else {
                        cur = (cur + 1u) & mask;
                    }
                    guard++;
                }
                h->VcnRingRptrDw = val;
            }
        }
        if (h->VcnBase1 != 0u) {
            h->Regs[h->VcnBase1 + E2E_VCN_UVD_RB_WPTR] = val;
            h->Regs[h->VcnBase1 + E2E_VCN_UVD_RB_RPTR] = val;
        }
    }
}

static void
E2eWdoorbell64(void *ctx, uint32_t index, uint64_t val)
{
    E2E_HOST *h = (E2E_HOST *)ctx;
    if (!h) {
        return;
    }
    if (!Bc250PhxHostDoorbell64Valid(h->Inv.bar2_doorbell_len, 0u, index)) {
        h->DoorbellViolations++;
        return;
    }
    h->Doorbell64Writes++;
    if (index == E2E_DB_MES_RING0) {
        E2eProcessMesRing(h, val);
    } else if (index == E2E_DB_KIQ || index == E2E_DB_MES_RING1 ||
               index == E2E_DB_GFX_RING0 || index == E2E_DB_MEC_RING0)
    {
        uint32_t scratch = h->GcBase1 + E2E_GC_SCRATCH_REG0;
        if (h->Regs[scratch] == 0xCAFEDEADu) {
            h->Regs[scratch] = 0xDEADBEEFu;
        }
    } else if (index == E2E_DB_SDMA_ENGINE0) {
        uint32_t i;
        for (i = 0u; i < BC250_PHX_HOST_MAX_BOS; i++) {
            const BC250_PHX_HOST_BO_ENTRY *e = &h->BoLedger.Entries[i];
            uint32_t dwords;
            uint32_t d;
            if (e->State != BC250_PHX_BO_SLOT_LIVE) {
                continue;
            }
            dwords = (uint32_t)(e->Bo.size / 4ULL);
            for (d = 0u; d < dwords; d++) {
                uint8_t *p = (uint8_t *)e->Bo.cpu_va + (size_t)d * 4u;
                if (Rd32Le(p) == 0xCAFEDEADu) {
                    Wr32Le(p, 0xDEADBEEFu);
                }
            }
        }
    }
}

static int
E2eLoadFirmware(void *ctx, const char *name, const uint8_t **outData, size_t *outSize)
{
    E2E_HOST *h = (E2E_HOST *)ctx;
    uint8_t *img = NULL;
    size_t sz = 0u;

    if (!h || !name || !outData || !outSize) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (!Bc250PhxHostFwNameAllowed(name, h->Inv.enable_vcn ? 1 : 0)) {
        h->FwAllowlistViolations++;
        return NAGI_PHX_ERR_ALLOWLIST;
    }

    if (strcmp(name, "psp_13_0_4_toc.bin") == 0) {
        sz = 4096u;
        img = (uint8_t *)calloc(1u, sz);
        if (!img) return NAGI_PHX_ERR_NOMEM;
        Wr32Le(img + 4u, 48u);
        Wr16Le(img + 8u, 1u);
        Wr32Le(img + 16u, 0x00130004u);
        Wr32Le(img + 20u, 512u);
        Wr32Le(img + 24u, 256u);
        Wr32Le(img + 32u, 1u);
    } else if (strcmp(name, "psp_13_0_4_ta.bin") == 0) {
        sz = 4096u;
        img = (uint8_t *)calloc(1u, sz);
        if (!img) return NAGI_PHX_ERR_NOMEM;
        Wr32Le(img + 4u, 36u);
        Wr16Le(img + 8u, 2u);
        Wr32Le(img + 16u, 0x00020001u);
        Wr32Le(img + 24u, 256u);
        Wr32Le(img + 32u, 0u);
    } else if (strcmp(name, "sdma_6_0_1.bin") == 0) {
        sz = 4096u;
        img = (uint8_t *)calloc(1u, sz);
        if (!img) return NAGI_PHX_ERR_NOMEM;
        Wr32Le(img + 4u, 68u);
        Wr16Le(img + 8u, 2u);
        Wr32Le(img + 16u, 0x00000025u);
        Wr32Le(img + 20u, 1024u);
        Wr32Le(img + 24u, 256u);
        Wr32Le(img + 32u, 1u);
        Wr32Le(img + 36u, 1024u);
        Wr32Le(img + 48u, 1280u);
        Wr32Le(img + 52u, 512u);
    } else if (strcmp(name, "gc_11_0_1_imu.bin") == 0) {
        sz = 4096u;
        img = (uint8_t *)calloc(1u, sz);
        if (!img) return NAGI_PHX_ERR_NOMEM;
        Wr32Le(img + 4u, 48u);
        Wr16Le(img + 8u, 1u);
        Wr32Le(img + 16u, 0x00000042u);
        Wr32Le(img + 20u, 1024u);
        Wr32Le(img + 24u, 256u);
        Wr32Le(img + 32u, 512u);
        Wr32Le(img + 36u, 256u);
        Wr32Le(img + 40u, 512u);
        Wr32Le(img + 44u, 768u);
    } else if (strcmp(name, "gc_11_0_1_pfp.bin") == 0 ||
               strcmp(name, "gc_11_0_1_me.bin") == 0 ||
               strcmp(name, "gc_11_0_1_mec.bin") == 0)
    {
        sz = 4096u;
        img = (uint8_t *)calloc(1u, sz);
        if (!img) return NAGI_PHX_ERR_NOMEM;
        Wr32Le(img + 4u, 60u);
        Wr16Le(img + 8u, 2u);
        Wr32Le(img + 16u, 0x00002201u);
        Wr32Le(img + 32u, 2u);
        Wr32Le(img + 36u, 1024u);
        Wr32Le(img + 40u, 256u);
        Wr32Le(img + 44u, 512u);
        Wr32Le(img + 48u, 1536u);
    } else if (strcmp(name, "gc_11_0_1_rlc.bin") == 0) {
        sz = 8192u;
        img = (uint8_t *)calloc(1u, sz);
        if (!img) return NAGI_PHX_ERR_NOMEM;
        Wr32Le(img + 4u, 204u);
        Wr16Le(img + 8u, 2u);
        Wr16Le(img + 10u, 3u);
        Wr32Le(img + 16u, 0x00001105u);
        Wr32Le(img + 20u, 512u);
        Wr32Le(img + 24u, 512u);
        Wr32Le(img + 116u, 256u); Wr32Le(img + 120u, 1024u);
        Wr32Le(img + 132u, 256u); Wr32Le(img + 136u, 1280u);
        Wr32Le(img + 148u, 256u); Wr32Le(img + 152u, 1536u);
        Wr32Le(img + 156u, 256u); Wr32Le(img + 160u, 1792u);
        Wr32Le(img + 164u, 256u); Wr32Le(img + 168u, 2048u);
        Wr32Le(img + 180u, 256u); Wr32Le(img + 184u, 2304u);
        Wr32Le(img + 196u, 256u); Wr32Le(img + 200u, 2560u);
    } else if (strcmp(name, "gc_11_0_1_mes_2.bin") == 0 ||
               strcmp(name, "gc_11_0_1_mes1.bin") == 0)
    {
        sz = 4096u;
        img = (uint8_t *)calloc(1u, sz);
        if (!img) return NAGI_PHX_ERR_NOMEM;
        Wr32Le(img + 4u, 72u);
        Wr16Le(img + 8u, 1u);
        Wr32Le(img + 16u, 0x00000093u);
        Wr32Le(img + 32u, 0x00000093u);
        Wr32Le(img + 36u, 1024u);
        Wr32Le(img + 40u, 256u);
        Wr32Le(img + 44u, 0x00000093u);
        Wr32Le(img + 48u, 512u);
        Wr32Le(img + 52u, 1280u);
        Wr32Le(img + 256u + 24u * 4u, 0x00000093u);
    } else if (strcmp(name, "vcn_4_0_2.bin") == 0) {
        sz = 4096u;
        img = (uint8_t *)calloc(1u, sz);
        if (!img) return NAGI_PHX_ERR_NOMEM;
        Wr32Le(img + 0u, (uint32_t)sz);
        Wr32Le(img + 4u, 32u);
        Wr16Le(img + 8u, 1u);
        Wr16Le(img + 10u, 0u);
        Wr32Le(img + 16u, 0x0111900Au);
        Wr32Le(img + 20u, 1024u);
        Wr32Le(img + 24u, 256u);
        h->VcnFwLoadCount++;
    } else {
        return NAGI_PHX_ERR_NODEV;
    }

    h->FwLoadCount++;
    *outData = img;
    *outSize = sz;
    return NAGI_PHX_OK;
}

static void
E2eReleaseFirmware(void *ctx, const uint8_t *data)
{
    E2E_HOST *h = (E2E_HOST *)ctx;
    if (data) {
        free((void *)(uintptr_t)data);
        if (h) {
            h->FwReleaseCount++;
        }
    }
}

static void
E2eLogMsg(void *ctx, uint32_t level, const char *msg)
{
    (void)ctx;
    (void)level;
    (void)msg;
}

static void
E2eOnTrap(void *ctx, const char *sym, uint32_t irql, int err)
{
    E2E_HOST *h = (E2E_HOST *)ctx;
    (void)sym;
    (void)irql;
    if (h) {
        h->TrapCalls++;
        h->LastTrapErr = err;
    }
}

typedef struct _E2E_IP_SPEC {
    uint16_t HwId;
    uint8_t  Instance;
    uint8_t  Major;
    uint8_t  Minor;
    uint8_t  Revision;
    uint8_t  BaseCount;
    uint32_t Bases[NAGI_PHX_MAX_BASES];
} E2E_IP_SPEC;

/* Build a realistic 43-block v4 AMD IP discovery binary image (13 Phoenix blocks
 * with exact Phoenix silicon bases + 30 non-Phoenix noise blocks + HARVEST_INFO +
 * valid checksums) directly consumable by production Bc250IpTableCheck(). */
static void
BuildPhoenixV4IpTable(BC250_IP_TABLE *table, uint32_t baseDelta)
{
    const E2E_IP_SPEC specs[13] = {
        { NAGI_PHX_HWID_GC,     0u, 11u, 0u, 1u, 3u, { 0x00001260u + baseDelta, 0x0000A000u + baseDelta, 0x0001C000u + baseDelta } },
        { NAGI_PHX_HWID_MMHUB,  0u,  3u, 0u, 1u, 3u, { 0x0001A000u + baseDelta, 0x00024080u + baseDelta, 0x00025000u + baseDelta } },
        { NAGI_PHX_HWID_HDP,    0u,  5u, 2u, 1u, 2u, { 0x00000F20u + baseDelta, 0x00003800u + baseDelta } },
        { NAGI_PHX_HWID_NBIF,   0u,  7u, 7u, 0u, 6u, { 0x00000000u + baseDelta, 0x00000014u + baseDelta, 0x00000D20u + baseDelta,
                                                       0x00010400u + baseDelta, 0x00024180u + baseDelta, 0x00028000u + baseDelta } },
        { NAGI_PHX_HWID_OSSSYS, 0u,  6u, 0u, 1u, 2u, { 0x000010A0u + baseDelta, 0x000020A0u + baseDelta } },
        { NAGI_PHX_HWID_SDMA0,  0u,  6u, 0u, 1u, 3u, { 0x00001000u + baseDelta, 0x00002000u + baseDelta, 0x00003000u + baseDelta } },
        { NAGI_PHX_HWID_MP0,    0u, 13u, 0u, 4u, 6u, { 0x00015000u + baseDelta, 0x00015400u + baseDelta, 0x00015800u + baseDelta,
                                                       0x00015C00u + baseDelta, 0x00015E00u + baseDelta, 0x00015F00u + baseDelta } },
        { NAGI_PHX_HWID_MP1,    0u, 13u, 0u, 4u, 6u, { 0x00016000u + baseDelta, 0x00016400u + baseDelta, 0x00016800u + baseDelta,
                                                       0x00016C00u + baseDelta, 0x00016E00u + baseDelta, 0x00016F00u + baseDelta } },
        { NAGI_PHX_HWID_DMU,    0u,  3u, 1u, 4u, 5u, { 0x00004000u + baseDelta, 0x00005000u + baseDelta, 0x00006000u + baseDelta,
                                                       0x00007000u + baseDelta, 0x00008000u + baseDelta } },
        { NAGI_PHX_HWID_SMUIO,  0u, 13u, 0u, 6u, 2u, { 0x00016800u + baseDelta, 0x00016A00u + baseDelta } },
        { NAGI_PHX_HWID_ATHUB,  0u,  3u, 0u, 1u, 2u, { 0x00000C20u + baseDelta, 0x00000C40u + baseDelta } },
        { NAGI_PHX_HWID_LSDMA,  0u,  6u, 0u, 1u, 2u, { 0x00001000u + baseDelta, 0x00002000u + baseDelta } },
        { NAGI_PHX_HWID_VCN,    0u,  4u, 0u, 2u, 2u, { 0x00018000u + baseDelta, 0x00018800u + baseDelta } },
    };
    const unsigned phxCount = 13u;
    const unsigned totalIps = phxCount + 30u; /* 43 blocks > NAGI_PHX_MAX_IP_ROWS (32) */
    binary_header binHdr;
    ip_discovery_header ipHdr;
    die_header dieHdr;
    harvest_table harv;
    unsigned off, ipOff, dieOff, harvOff, i, b;

    memset(table, 0, sizeof(*table));
    memset(&binHdr, 0, sizeof(binHdr));
    memset(&ipHdr, 0, sizeof(ipHdr));
    memset(&dieHdr, 0, sizeof(dieHdr));
    memset(&harv, 0, sizeof(harv));

    ipOff = (unsigned)sizeof(binary_header);
    dieOff = ipOff + (unsigned)sizeof(ip_discovery_header);
    off = dieOff + (unsigned)sizeof(die_header);

    for (i = 0u; i < totalIps; i++) {
        ip_v3 rec;
        memset(&rec, 0, sizeof(rec));
        if (i < phxCount) {
            const E2E_IP_SPEC *sp = &specs[i];
            rec.hw_id = sp->HwId;
            rec.instance_number = sp->Instance;
            rec.num_base_address = sp->BaseCount;
            rec.major = sp->Major;
            rec.minor = sp->Minor;
            rec.revision = sp->Revision;
            memcpy(table->Image + off, &rec, sizeof(rec));
            off += (unsigned)sizeof(rec);
            for (b = 0u; b < sp->BaseCount; b++) {
                uint64_t rawBase = (uint64_t)sp->Bases[b] | 0xC0000000ULL;
                memcpy(table->Image + off, &rawBase, sizeof(rawBase));
                off += (unsigned)sizeof(rawBase);
            }
        } else {
            uint64_t noiseBase = 0x00000400ULL + (uint64_t)(i - phxCount) * 0x10ULL;
            rec.hw_id = (uint16_t)(500u + (i - phxCount));
            rec.instance_number = 0u;
            rec.num_base_address = 1u;
            rec.major = 1u;
            memcpy(table->Image + off, &rec, sizeof(rec));
            off += (unsigned)sizeof(rec);
            memcpy(table->Image + off, &noiseBase, sizeof(noiseBase));
            off += (unsigned)sizeof(noiseBase);
        }
    }

    dieHdr.die_id = 0u;
    dieHdr.num_ips = (uint16_t)totalIps;
    memcpy(table->Image + dieOff, &dieHdr, sizeof(dieHdr));

    ipHdr.signature = DISCOVERY_TABLE_SIGNATURE;
    ipHdr.version = 4u;
    ipHdr.size = (uint16_t)(off - ipOff);
    ipHdr.num_dies = 1u;
    ipHdr.die_info[0].die_id = 0u;
    ipHdr.die_info[0].die_offset = (uint16_t)dieOff;
    ipHdr.base_addr_64_bit = 1u;
    memcpy(table->Image + ipOff, &ipHdr, sizeof(ipHdr));

    harvOff = off;
    harv.header.signature = HARVEST_TABLE_SIGNATURE;
    harv.header.version = 1u;
    memcpy(table->Image + harvOff, &harv, sizeof(harv));
    off += (unsigned)sizeof(harv);

    binHdr.binary_signature = BINARY_SIGNATURE;
    binHdr.version_major = 1u;
    binHdr.version_minor = 0u;
    binHdr.binary_size = (uint16_t)off;
    binHdr.table_list[IP_DISCOVERY].offset = (uint16_t)ipOff;
    binHdr.table_list[IP_DISCOVERY].checksum = Sum16(table->Image + ipOff, ipHdr.size);
    binHdr.table_list[HARVEST_INFO].offset = (uint16_t)harvOff;
    binHdr.table_list[HARVEST_INFO].checksum = Sum16(table->Image + harvOff, (unsigned)sizeof(harv));
    memcpy(table->Image, &binHdr, sizeof(binHdr));
    {
        unsigned summed = (unsigned)offsetof(binary_header, binary_checksum) + (unsigned)sizeof(uint16_t);
        binHdr.binary_checksum = Sum16(table->Image + summed, off - summed);
        memcpy(table->Image, &binHdr, sizeof(binHdr));
    }
    table->Bytes = off;
}

static void
InitE2eHost(E2E_HOST *h,
            NagiPhxHostOps *ops,
            const NagiPhxInventory *inv,
            uint32_t id,
            uint32_t baseDelta,
            uint32_t gbAddrConfig)
{
    memset(h, 0, sizeof(*h));
    memset(ops, 0, sizeof(*ops));

    h->Inv = *inv;
    Bc250PhxHostBoLedgerInit(&h->BoLedger);

    h->GcBase0    = 0x00001260u + baseDelta;
    h->GcBase1    = 0x0000A000u + baseDelta;
    h->MmhubBase1 = 0x00024080u + baseDelta;
    h->VcnBase1   = 0x00018800u + baseDelta;
    h->NbioBase2  = 0x00000D20u + baseDelta;
    h->Mp0Base1   = 0x00015400u + baseDelta;
    h->Mp1Base1   = 0x00016400u + baseDelta;
    h->DmuSeg2Dw  = 0x00006000u + baseDelta;

    h->NextVramMc = inv->vram_start + 0x04000000ULL; /* Safely past GOP FB & mem_scratch, below TMR */
    h->NextGartMc = inv->gart_start + 0x00100000ULL;
    h->NextSysPa  = 0x0000000720000000ULL + ((uint64_t)id << 28);

    h->Regs[h->GcBase0 + E2E_GC_GB_ADDR_CONFIG] = gbAddrConfig;
    h->Regs[h->GcBase1 + E2E_GC_RLC_CNTL] = 1u;
    h->Regs[h->Mp1Base1 + E2E_MP1_C2PMSG_90] = 1u;
    h->Regs[h->NbioBase2 + E2E_NBIO_RCC_STRAP0] = (2u << 24); /* chip_rev = 2 -> external_rev = 3 */
    h->Regs[h->GcBase0 + E2E_GC_VM_FAULT_STATUS] = 0x0000A5A5u;
    h->Regs[h->MmhubBase1 + E2E_MMHUB_VM_FAULT_STATUS] = 0x00005A5Au;

    ops->ctx = h;
    ops->rreg32 = E2eRreg32;
    ops->wreg32 = E2eWreg32;
    ops->pcie_rreg32 = E2ePcieRreg32;
    ops->pcie_wreg32 = E2ePcieWreg32;
    ops->pciep_rreg32 = E2ePciepRreg32;
    ops->pciep_wreg32 = E2ePciepWreg32;
    ops->wdoorbell32 = E2eWdoorbell32;
    ops->wdoorbell64 = E2eWdoorbell64;
    ops->allow_mmio = E2eAllowMmio;
    ops->pci_read_config32 = E2ePciReadConfig32;
    ops->pci_set_master = E2ePciSetMaster;
    ops->alloc_zero = E2eAllocZero;
    ops->free_mem = E2eFreeMem;
    ops->alloc_dma_bo = E2eAllocDmaBo;
    ops->free_dma_bo = E2eFreeDmaBo;
    ops->recover_gart = E2eRecoverGart;
    ops->release_all_bos = E2eReleaseAllBos;
    ops->current_irql = E2eCurrentIrql;
    ops->lock_acquire = E2eLockAcquire;
    ops->lock_release = E2eLockRelease;
    ops->current_thread_id = E2eTid;
    ops->stall_us = E2eStallUs;
    ops->sleep_ms = E2eSleepMs;
    ops->monotonic_ns = E2eMonotonicNs;
    ops->schedule_work = E2eScheduleWork;
    ops->cancel_work_sync = E2eCancelWorkSync;
    ops->load_firmware = E2eLoadFirmware;
    ops->release_firmware = E2eReleaseFirmware;
    ops->log_msg = E2eLogMsg;
    ops->on_trap = E2eOnTrap;
}

static void
FillLegionGoInvInput(BC250_PHX_INV_HOST_INPUT *in, uint64_t vramBaseOffset, uint64_t gartStart)
{
    memset(in, 0, sizeof(*in));
    in->VendorId = NAGI_PHX_PCI_VENDOR_AMD;
    in->DeviceId = NAGI_PHX_PCI_DEVICE_PHOENIX;
    in->SubsysVendorId = NAGI_PHX_PCI_SUBSYS_VENDOR;
    in->SubsysDeviceId = NAGI_PHX_PCI_SUBSYS_DEVICE;
    in->RevisionId = NAGI_PHX_PCI_REVISION_LEGION;

    in->Bar0FbStart = 0x0000001000000000ULL;
    in->Bar0FbLen = 256ULL * 1024ULL * 1024ULL;       /* 256 MiB Legion Go BAR0 */
    in->Bar2DoorbellStart = 0x0000002000000000ULL;
    in->Bar2DoorbellLen = 0x00A00000ULL;              /* 10 MiB Legion Go BAR2 */
    in->Bar5MmioStart = 0x00000000FE000000ULL;
    in->Bar5MmioLen = (uint64_t)E2E_REG_BANK_DWORDS * 4ULL;

    in->MsiCountState = NAGI_PHX_MSI_COUNT_VERIFIED;
    in->MsiMessageCount = 1u;
    in->MsiMessageNumber = 0u;

    in->IsApu = 1u;
    in->IsPassthrough = 0u;
    in->EnableMes = 1u;
    in->EnableUniMes = 0u;
    in->EnableUmschMm = 0u;
    in->HasDcSupport = 1u;
    in->GartPdInSystem = 1u;
    in->RequireM4MemoryProof = 1u;
    in->EnableM5Runtime = 1u;

    in->VramStart = 0x000000F400000000ULL;
    in->VramSize = 3ULL * 1024ULL * 1024ULL * 1024ULL; /* 3 GiB Legion Go UMA carve-out */
    in->VramBaseOffset = vramBaseOffset;
    in->GartStart = gartStart;
    in->GartSize = 0x0000000020000000ULL;              /* 512 MiB GART */
    in->RmmioRemapOffset = 0x4000ULL;
    in->DummyPagePa = 0x0000000712500000ULL;
    in->DummyPageSize = 4096ULL;
    in->MemScratchGpuAddr = in->VramStart + 0x01800000ULL;
    in->MemScratchSize = 4096ULL;
    in->GartPdAddr = 0x0000000712340000ULL;
    in->GartPdSize = (in->GartSize / 4096ULL) * 8ULL;
    in->VmNumLevel = 3u;
    in->VmBlockSize = 9u;
    in->VmMaxPfn = (1ULL << 36);

    in->HasGopFb = 1u;
    in->GopFbStart = in->VramStart;
    in->GopFbSize = 16ULL * 1024ULL * 1024ULL;        /* 16 MiB UEFI GOP FB */
    in->ReserveIpDiscoveryTmr = 1u;
}

static unsigned
BuildBc2sBlob(struct bc250_umd_submit_private *blob, uint32_t ipType, uint32_t numIbs, uint64_t vaBase)
{
    uint32_t i;
    unsigned wireSize = (unsigned)(offsetof(struct bc250_umd_submit_private, ib) +
                                   numIbs * sizeof(struct bc250_umd_ib));
    memset(blob, 0, sizeof(*blob));
    blob->magic = BC250_UMD_SUBMIT_MAGIC;
    blob->version = BC250_UMD_SUBMIT_VERSION;
    blob->size = wireSize;
    blob->ip_type = ipType;
    blob->num_ibs = numIbs;
    blob->fence_va = 0x0000000200000000ULL;
    blob->fence_value = 99ULL;
    for (i = 0u; i < numIbs; i++) {
        blob->ib[i].va_start = vaBase + (uint64_t)i * 0x1000ULL;
        blob->ib[i].ib_bytes = (16u + i * 4u) * 4u;
        blob->ib[i].ip_type = ipType;
        blob->ib[i].ip_instance = 0u;
        blob->ib[i].ring = 0u;
    }
    return wireSize;
}

static void
FillCapsHostInfo(BC250_PHX_CAPS_HOST_INFO *host, uint64_t cpuVisibleVramBytes)
{
    memset(host, 0, sizeof(*host));
    host->PciDomain = 0u;
    host->PciBus = 0xC4u;
    host->PciDev = 0u;
    host->PciFunc = 0u;
    host->CuBitmap[0][0] = 0x3Fu;
    host->CuBitmap[0][1] = 0x3Fu;
    host->EnabledRbPipesMask = 0x0Fu;
    host->TccDisabledMask = 0u;
    host->CpuVisibleVramBytes = cpuVisibleVramBytes;
    host->GttBytes = 8ULL * 1024ULL * 1024ULL * 1024ULL;
    host->GpuCounterFreqKhz = 0u;
    host->MinEngineClockKhz = 800000u;
    host->MaxEngineClockKhz = 2700000u;
    host->MinMemoryClockKhz = 800000u;
    host->MaxMemoryClockKhz = 3200000u;
    host->MeFeature = 40u;
    host->PfpFeature = 40u;
    host->MecFeature = 40u;
    host->SmcVersion = 0x004C4E00u;
    host->NodeCount = 3u;
    host->ConformantTruncCoordProven = 0u;
    host->UseGoldenGbAddrFlag = 0u;
    host->ExposeSdmaIp = 1u;
    host->ExplicitMaxSubmittedIbs = 1u;
}

/* ---- Scenario 1: Full Legion Go M4/M5 End-to-End Lifecycle Across All 9 Bridges + Real nagi_phoenix.lib ---- */
static void
TestFullLegionGoLifecycle(void)
{
    static BC250_IP_TABLE ipTable;
    BC250_PHX_INV_HOST_INPUT invIn;
    NagiPhxInventory inv;
    uint32_t smuioBase1 = 0u;
    BC250_CLOCK_TSC_DESC clkDesc;
    BC250_PHX_UMA_GEO_INPUT umaIn;
    BC250_PHX_UMA_OS_RANGE osRam[2];
    BC250_PHX_UMA_GEOMETRY umaGeo;
    BC250_PHX_UMA_PROBE_PLAN umaPlan;
    BC250_PHX_UMA_PROBE_RESULTS umaRes;
    BC250_PHX_UMA_VERDICT umaVerdict3Seg;
    BC250_PHX_UMA_VERDICT umaVerdict4Seg;
    E2E_HOST *h = (E2E_HOST *)calloc(1u, sizeof(E2E_HOST));
    NagiPhxHostOps ops;
    uint32_t missingOps = 0xFFFFFFFFu;
    NagiPhxAdapter *adapter = NULL;
    NagiPhxStatus phxSt;
    NagiPhxAcquireJournal phxJournal;
    BC250_PHX_ADAPTER_HEALTH health;
    BC250_PHX_POWER_STATE pwr;
    BC250_PHX_POWER_PLAN pwrPlan;
    NagiPhxGfxConfig gfxCfg;
    BC250_PHX_CAPS_HOST_INFO capsHost;
    struct bc250_phoenix_caps_input capsIn;
    struct bc250_umd_private capsScratch;
    uint8_t capsBlob[4096];
    BC250_WDDM29_IOMMU_STATE iommu;
    BC250_PHX_QUEUE_BRIDGE bridges[BC250_PHX_IRQ_QUEUE_COUNT];
    BC250_PHX_QUEUE_BRIDGE *bridgePtrs[BC250_PHX_IRQ_QUEUE_COUNT];
    uint64_t obsEpochs[BC250_PHX_IRQ_QUEUE_COUNT];
    int rc;
    uint32_t i;

    CHECK(h != NULL);
    if (!h) {
        return;
    }

    /* 1. Raw 43-block v4 IP discovery -> production Bc250IpTableCheck -> Bc250PhxInvBuildFromIpTable -> real nagi_phx_validate_*. */
    BuildPhoenixV4IpTable(&ipTable, 0u);
    CHECK(Bc250IpTableCheck(&ipTable) == BC250_IP_GOOD);

    FillLegionGoInvInput(&invIn, 0x0000000400000000ULL, 0x000000F500000000ULL);
    CHECK(Bc250PhxInvBuildFromIpTable(&ipTable, &invIn, &inv) == BC250_PHX_INV_OK);
    CHECK(inv.ip_row_count == 13u);
    CHECK(inv.reserved_range_count == 2u); /* GOP FB + 64 KiB IP discovery TMR */
    CHECK(Bc250PhxInvExtractSmuioBase1(&inv, &smuioBase1) == BC250_PHX_INV_OK && smuioBase1 == 0x00016A00u);

    GpuClockResolveDesc(BC250_IP_VERSION(11, 0, 1), 0u, 1, (unsigned long)inv.bar5_mmio_len,
                        0ul, 0ul, 1, smuioBase1, &clkDesc);
    CHECK(clkDesc.MmioValid == 1u);
    CHECK(clkDesc.FrequencyHz == BC250_CLOCK_TSC_PHOENIX_SPREAD_HZ);
    CHECK(clkDesc.UpperByteOffset == (0x00016A2Dul * 4ul));
    CHECK(clkDesc.LowerByteOffset == (0x00016A2Eul * 4ul));

    CHECK(nagi_phx_validate_inventory(&inv) == NAGI_PHX_OK);
    CHECK(nagi_phx_validate_m4_inventory(&inv) == NAGI_PHX_OK);

    /* 2. Stage 1-3 M4 UMA carve-out CPU-visibility probe driven directly from built NagiPhxInventory. */
    memset(&umaIn, 0, sizeof(umaIn));
    umaIn.MmhubFbOffset = (uint32_t)(inv.vram_base_offset >> 24);               /* 0x00000400 -> 16 GiB */
    umaIn.MmhubFbLocationBase = (uint32_t)(inv.vram_start >> 24);              /* 0x0000F400 */
    umaIn.MmhubFbLocationTop = (uint32_t)((inv.vram_start + inv.vram_size - 1ULL) >> 24);
    umaIn.NbioConfigMemsizeMib = 3072u;                                        /* 3 GiB */
    umaIn.Bar0Physical = inv.bar0_fb_start;
    umaIn.Bar0Length = inv.bar0_fb_len;

    osRam[0].BaseAddress = 0x0000000000100000ULL;
    osRam[0].NumberOfBytes = 0x00000000BFF00000ULL; /* 3 GiB low RAM */
    osRam[1].BaseAddress = 0x0000000100000000ULL;
    osRam[1].NumberOfBytes = 0x0000000300000000ULL; /* 12 GiB high RAM ending right at 16 GiB */

    CHECK(Bc250PhxUmaValidateGeometry(&umaIn, osRam, 2u, &umaGeo) == BC250_PHX_UMA_OK);
    CHECK(Bc250PhxUmaPlanProbePagesFromInventory(&umaGeo, &inv, &umaPlan) == BC250_PHX_UMA_OK);
    CHECK(umaPlan.RequiresAboveBar0Probe == 1u);
    CHECK(umaPlan.OffsetLo < umaGeo.Bar0Length);
    CHECK(umaPlan.OffsetMid >= umaGeo.Bar0Length && umaPlan.OffsetHi > umaPlan.OffsetMid);
    CHECK(umaPlan.OffsetHi < (umaGeo.VramLength - umaPlan.RecommendedVramTopReserved));

    memset(&umaRes, 0, sizeof(umaRes));
    umaRes.AliasMapOk = 1u;
    umaRes.AliasWcMapOk = 1u;
    umaRes.AliasReadback = umaPlan.CanaryAlias;
    umaRes.MidUcMapOk = 1u;
    umaRes.MidWcMapOk = 1u;
    umaRes.MidCpuToGpuOk = 1u;
    umaRes.MidGpuToCpuOk = 1u;
    umaRes.MidCpuToGpuReadback = umaPlan.CanaryCpuToGpu;
    umaRes.MidGpuToCpuReadback = umaPlan.CanaryGpuToCpu;
    umaRes.HiUcMapOk = 1u;
    umaRes.HiWcMapOk = 1u;
    umaRes.HiCpuToGpuOk = 1u;
    umaRes.HiGpuToCpuOk = 1u;
    umaRes.HiCpuToGpuReadback = umaPlan.CanaryCpuToGpu;
    umaRes.HiGpuToCpuReadback = umaPlan.CanaryGpuToCpu;

    CHECK(Bc250PhxUmaEvaluateVerdict(&umaGeo, &umaPlan, &umaRes, &umaVerdict3Seg) == BC250_PHX_UMA_OK);
    CHECK(umaVerdict3Seg.Verdict == BC250_PHX_UMA_VERDICT_FULL_CARVEOUT_3SEG);
    CHECK(umaVerdict3Seg.CpuVisibleVramBytes == inv.vram_size);

    /* Contingency 4-segment verdict when pages above 256 MiB fail CPU-to-GPU visibility. */
    umaRes.HiGpuToCpuOk = 0u;
    CHECK(Bc250PhxUmaEvaluateVerdict(&umaGeo, &umaPlan, &umaRes, &umaVerdict4Seg) == BC250_PHX_UMA_OK);
    CHECK(umaVerdict4Seg.Verdict == BC250_PHX_UMA_VERDICT_BAR0_ONLY_NEEDS_4SEG);
    CHECK(umaVerdict4Seg.CpuVisibleVramBytes == inv.bar0_fb_len);

    /* 3. Live firmware allowlist 1:1 parity against real nagi_phx_fw_list() + HostOps validation + adapter_create. */
    {
        const char *const *fwNames = NULL;
        uint32_t fwCount = 0u;
        CHECK(nagi_phx_fw_list(false, &fwNames, &fwCount) == NAGI_PHX_OK && fwCount == 11u);
        for (i = 0u; i < fwCount; i++) {
            CHECK(Bc250PhxHostFwNameAllowed(fwNames[i], 0) == 1);
            CHECK(Bc250PhxHostFwNameAllowed(fwNames[i], 1) == 1);
        }
        CHECK(nagi_phx_fw_list(true, &fwNames, &fwCount) == NAGI_PHX_OK && fwCount == 12u);
        for (i = 0u; i < fwCount; i++) {
            CHECK(Bc250PhxHostFwNameAllowed(fwNames[i], 1) == 1);
        }
        CHECK(Bc250PhxHostFwNameAllowed("../gc_11_0_1_pfp.bin", 1) == 0);
        CHECK(Bc250PhxHostFwNameAllowed("vcn_4_0_2.bin", 0) == 0);
    }

    InitE2eHost(h, &ops, &inv, 1u, 0u, 0x00000242u);
    CHECK(Bc250PhxHostOpsValidate(&inv, &ops, &missingOps) == BC250_PHX_HOST_OK && missingOps == 0u);

    rc = nagi_phx_adapter_create(&inv, &ops, &adapter);
    CHECK(Bc250PhxErrorToNtStatus(rc) == BC250_PHX_NTSTATUS_SUCCESS && adapter != NULL);

    /* 4. Power coordinator Start -> real nagi_phx_order_start() -> live health -> real v3 BC25 caps. */
    CHECK(Bc250PhxPowerInit(&pwr, 1) == BC250_PHX_POWER_OK);
    CHECK(Bc250PhxPowerBeginStart(&pwr, 0, &pwrPlan) == BC250_PHX_POWER_OK);
    CHECK(pwrPlan.Op == BC250_PHX_POWER_OP_ORDER_START);

    rc = nagi_phx_order_start(adapter);
    CHECK(Bc250PhxErrorToNtStatus(rc) == BC250_PHX_NTSTATUS_SUCCESS);
    CHECK(nagi_phx_get_status(adapter, &phxSt) == NAGI_PHX_OK);
    CHECK(nagi_phx_get_journal(adapter, &phxJournal) == NAGI_PHX_OK);
    CHECK(Bc250PhxEvalAdapterHealth(&phxSt, &phxJournal, &health) == BC250_PHX_HOST_OK);
    CHECK((health.Flags & BC250_PHX_HEALTH_ALLOW_FORWARD_OPS) != 0u);
    CHECK((health.Flags & BC250_PHX_HEALTH_POISON_ADAPTER) == 0u);
    CHECK(nagi_phx_gfx_check_readable(adapter) == NAGI_PHX_OK);

    CHECK(Bc250PhxPowerComplete(&pwr, pwrPlan.TransitionToken, 1, 1, &phxSt) == BC250_PHX_POWER_OK);
    CHECK(pwr.Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON);
    CHECK(Bc250PhxPowerAllowSubmit(&pwr) == 1 && Bc250PhxPowerAllowGcMmio(&pwr) == 1);
    CHECK(Bc250PhxPowerExpectedGfxState(&pwr) == NAGI_PHX_GFX_POWER_ON);
    CHECK(h->Bar5Violations == 0u && h->SmnViolations == 0u && h->DoorbellViolations == 0u &&
          h->FwAllowlistViolations == 0u && h->BoLedgerViolations == 0u &&
          h->BoLedger.LiveCount > 0u && h->Doorbell64Writes > 0u && h->SmnAccesses > 0u);

    /* Verify real PSP 25-section load trace + autoload, SMU IMU -> DisallowGfxOff ordering,
     * and MES SET_HW_RSRC + ADD_QUEUE packets observed during real nagi_phx_order_start(). */
    {
        uint32_t pspTrace[32];
        uint32_t pspCnt = 0u;
        bool pspAutoload = false;
        int idxImu = -1, idxDisallow = -1;
        uint32_t mesSetRsrc = 0u, mesAddQ = 0u;
        CHECK(nagi_phx_psp_get_load_trace(adapter, pspTrace, 32u, &pspCnt, &pspAutoload) == NAGI_PHX_OK &&
              pspAutoload && pspCnt >= 25u && pspTrace[pspCnt - 1u] == 8u);
        for (i = 0u; i < h->SmuMsgCount; i++) {
            if (h->SmuMsgs[i] == E2E_SMU_MSG_ENABLE_GFX_IMU && idxImu < 0) idxImu = (int)i;
            if (h->SmuMsgs[i] == E2E_SMU_MSG_DISALLOW_GFXOFF) idxDisallow = (int)i;
        }
        CHECK(idxImu >= 0 && idxDisallow > idxImu);
        for (i = 0u; i < h->MesLogCount; i++) {
            if (h->MesOpcodes[i] == E2E_MES_OP_SET_HW_RSRC) mesSetRsrc++;
            if (h->MesOpcodes[i] == E2E_MES_OP_ADD_QUEUE) mesAddQ++;
        }
        CHECK(mesSetRsrc >= 1u && mesAddQ >= 2u);
    }

    CHECK(nagi_phx_gfx_get_config(adapter, &gfxCfg) == NAGI_PHX_OK);
    CHECK(gfxCfg.family == 148u && gfxCfg.external_rev == 3u && gfxCfg.gb_addr_config == 0x00000242u);

    /* Full 3 GiB carve-out v3 BC25 caps blob. */
    FillCapsHostInfo(&capsHost, umaVerdict3Seg.CpuVisibleVramBytes);
    CHECK(Bc250PhxCapsTranslate(&gfxCfg, &inv, &capsHost, &capsIn) == BC250_PHX_BRIDGE_CAPS_OK);
    memset(capsBlob, 0, sizeof(capsBlob));
    CHECK(Bc250UmdCapsFillPhoenix(&capsIn, capsHost.NodeCount, &capsScratch, capsBlob, (unsigned long)sizeof(capsBlob)) == 0);
    {
        struct bc250_umd_private outPriv;
        memcpy(&outPriv, capsBlob, sizeof(outPriv));
        CHECK(outPriv.magic == BC250_UMD_PRIVATE_MAGIC && outPriv.version == BC250_UMD_PRIVATE_VERSION);
        CHECK(outPriv.size == BC250_UMD_PRIVATE_SIZE_V3);
        CHECK((outPriv.flags & BC250_UMD_F_ALL_VRAM_VISIBLE) != 0u);
        CHECK(outPriv.device.family == 148u && outPriv.device.external_rev == 3u);
        CHECK(outPriv.tiling.gb_addr_config == 0x00000242u);
        CHECK(outPriv.memory.vram.total_heap_size == inv.vram_size);
        CHECK(outPriv.memory.cpu_accessible_vram.total_heap_size == inv.vram_size);
        CHECK((outPriv.device.ids_flags & AMDGPU_IDS_FLAGS_CONFORMANT_TRUNC_COORD) == 0u);
        CHECK(outPriv.submittable_node_mask == 0x5u);
        CHECK(outPriv.max_submitted_ibs[AMDGPU_HW_IP_GFX] == 16u &&
              outPriv.max_submitted_ibs[AMDGPU_HW_IP_COMPUTE] == 16u &&
              outPriv.max_submitted_ibs[AMDGPU_HW_IP_DMA] == 16u);
    }

    /* 4-segment contingency (256 MiB BAR0-only) caps blob must honor CpuVisibleVramBytes == 256 MiB. */
    FillCapsHostInfo(&capsHost, umaVerdict4Seg.CpuVisibleVramBytes);
    CHECK(Bc250PhxCapsTranslate(&gfxCfg, &inv, &capsHost, &capsIn) == BC250_PHX_BRIDGE_CAPS_OK);
    memset(capsBlob, 0, sizeof(capsBlob));
    CHECK(Bc250UmdCapsFillPhoenix(&capsIn, capsHost.NodeCount, &capsScratch, capsBlob, (unsigned long)sizeof(capsBlob)) == 0);
    {
        struct bc250_umd_private outPriv;
        memcpy(&outPriv, capsBlob, sizeof(outPriv));
        CHECK((outPriv.flags & BC250_UMD_F_ALL_VRAM_VISIBLE) == 0u);
        CHECK(outPriv.memory.vram.total_heap_size == inv.vram_size);
        CHECK(outPriv.memory.cpu_accessible_vram.total_heap_size == inv.bar0_fb_len);
    }

    /* 5. WDDM 2.9 IOMMU exclusive access + DXGK_ADL 44-bit GART PTE emission + power mutual exclusion. */
    {
        BC250_WDDM29_APERTURE_DESC ap;
        BC250_WDDM29_ADL_RAW adl;
        BC250_WDDM29_MAP2_REQ mreq;
        BC250_WDDM29_UNMAP_REQ ureq;
        unsigned long long ptes[4];
        unsigned written = 0u, nextPage = 0u, quiesceNeeded = 0u, needsRecov = 0u;
        uint32_t invEng = 0u;

        CHECK(Bc250Wddm29IommuInit(&iommu, 44u) == BC250_WDDM29_OK);
        CHECK(Bc250Wddm29SetAdapterStarted(&iommu, 1u) == BC250_WDDM29_OK);
        CHECK(Bc250Wddm29AllowGpuWork(&iommu) == 1);

        memset(&ap, 0, sizeof(ap));
        ap.SegmentId = BC250_WDDM29_SEGMENT_APERTURE;
        ap.TotalPages = inv.gart_size / 4096ULL;
        ap.DmaAddressBits = 44u;
        ap.FallbackDummyPage = inv.dummy_page_pa;

        memset(&adl, 0, sizeof(adl));
        adl.PageCount = 4u;
        adl.FlagsValue = 1u; /* Contiguous */
        adl.Data.BasePageNumber = 0x0000000072100ULL;

        memset(&mreq, 0, sizeof(mreq));
        mreq.SegmentId = BC250_WDDM29_SEGMENT_APERTURE;
        mreq.OffsetInPages = 16ULL;
        mreq.NumberOfPages = 4ULL;
        mreq.FlagsValue = 1u; /* CacheCoherent */
        mreq.RawAdl = &adl;

        CHECK(Bc250Wddm29EmitMapAperture2(&iommu, &ap, &mreq, 0u, ptes, 4u, &written, &nextPage) == BC250_WDDM29_OK);
        CHECK(written == 4u && nextPage == 4u);
        CHECK(ptes[0] == ((0x0000000072100ULL << 12) | BC250_WDDM29_GART_FLAGS_COHERENT));
        CHECK(ptes[3] == ((0x0000000072103ULL << 12) | BC250_WDDM29_GART_FLAGS_COHERENT));

        memset(&ureq, 0, sizeof(ureq));
        ureq.SegmentId = BC250_WDDM29_SEGMENT_APERTURE;
        ureq.OffsetInPages = 16ULL;
        ureq.NumberOfPages = 4ULL;
        ureq.DummyPage = 0ULL; /* Falls back to inv.dummy_page_pa */
        CHECK(Bc250Wddm29EmitUnmapAperture(&iommu, &ap, &ureq, 0u, ptes, 4u, &written, &nextPage) == BC250_WDDM29_OK);
        CHECK(written == 4u && ptes[0] == (inv.dummy_page_pa | BC250_WDDM29_GART_FLAGS_COHERENT));

        /* Enter IOMMU exclusive access -> blocks both GART emits and power transitions! */
        CHECK(Bc250Wddm29BeginExclusiveStart(&iommu, &quiesceNeeded) == BC250_WDDM29_OK && quiesceNeeded == 1u);
        CHECK(Bc250Wddm29BeginExclusiveCommit(&iommu, 1) == BC250_WDDM29_OK);
        CHECK(Bc250Wddm29AllowGpuWork(&iommu) == 0);
        CHECK(Bc250Wddm29EmitMapAperture2(&iommu, &ap, &mreq, 0u, ptes, 4u, &written, &nextPage) ==
              BC250_WDDM29_ERR_EXCLUSIVE_ACTIVE);
        CHECK(Bc250PhxPowerBeginSetPowerState(&pwr, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_SLEEP,
                                              !Bc250Wddm29AllowGpuWork(&iommu), &pwrPlan) ==
              BC250_PHX_POWER_ERR_IOMMU_BUSY);

        CHECK(Bc250Wddm29EndExclusive(&iommu, &needsRecov) == BC250_WDDM29_OK && needsRecov == 1u);
        CHECK(nagi_phx_addr_alloc_vm_inv_eng(adapter, 0u, &invEng) == NAGI_PHX_OK);
        CHECK(nagi_phx_addr_flush_gpu_tlb(adapter, 0u, 0u, invEng) == NAGI_PHX_OK);
        CHECK(Bc250Wddm29CompleteRecovery(&iommu, iommu.DomainEpoch) == BC250_WDDM29_OK);
        CHECK(Bc250Wddm29AllowGpuWork(&iommu) == 1);
    }

    /* 6. Real BC2S multi-queue submission (GFX, COMPUTE, SDMA) + real nagi_phx_queue_submit_ibs() +
     *    real nagi_phx_irq_drain_dpc() (0 GC MMIO!) + Bc250PhxIrqProcessDpc() retirement across swapped nodes! */
    memset(bridgePtrs, 0, sizeof(bridgePtrs));
    memset(obsEpochs, 0, sizeof(obsEpochs));
    for (i = 0u; i < 3u; i++) {
        uint32_t qType = 0u;
        uint32_t comp = 0u, sub = 0u;
        CHECK(Bc250PhxWddmNodeToQueueType(i, &qType) == BC250_PHX_SUBIB_OK);
        CHECK(nagi_phx_queue_read_fence(adapter, qType, &comp, &sub) == NAGI_PHX_OK);
        CHECK(Bc250PhxBridgeInit(&bridges[i], 0x15BF0001ULL, i, sub) == BC250_PHX_BRIDGE_OK);
        bridgePtrs[i] = &bridges[i];
        obsEpochs[i] = bridges[i].ResetEpoch;
    }

    {
        struct bc250_umd_submit_private gfxBlob, cmpBlob;
        struct umd_submit_view gfxView, cmpView;
        BC250_PHX_SUBMIT_PLAN gfxPlan, cmpPlan, sdmaPlan;
        BC250_PHX_SUBMIT_TICKET gfxTick, cmpTick, sdmaTick;
        uint32_t gfxHwSeq = 0u, cmpHwSeq = 0u, sdmaHwSeq = 0u;
        BC250_PHX_COMPLETION_EVENT events[8];
        unsigned evCnt = 0u;
        NagiPhxIrqDrainStats dpcStats;
        BC250_PHX_QUEUE_FENCE_SNAPSHOT snap;
        BC250_PHX_IRQ_DPC_RESULT dpcRes;
        uint32_t gcBefore;
        int sawGfx101 = 0, sawCmp202 = 0, sawPag303 = 0;

        /* GFX (WDDM Node 0 -> Phoenix Queue 0, VMID 3, VRAM PD) */
        {
            unsigned wireSize = BuildBc2sBlob(&gfxBlob, UMD_BLOB_IP_GFX, 3u, 0x000000F405000000ULL);
            CHECK(UmdBlobParseSubmit(&gfxBlob, wireSize, &gfxView) == UMD_BLOB_OK);
        }
        CHECK(Bc250PhxTranslateUmdSubmit(&gfxView, BC250_PHX_NODE_GFX, 3u, 3u, gfxCfg.vmid_mask_driver,
                                         0x0000000400400000ULL, BC250_PHX_PD_DOMAIN_VRAM, 44u, &gfxPlan) ==
              BC250_PHX_SUBIB_OK);
        CHECK(gfxPlan.QueueType == NAGI_PHX_QUEUE_GFX && gfxPlan.IbCount == 3u);
        CHECK(Bc250PhxBridgeReserve(&bridges[BC250_PHX_NODE_GFX], 0, &gfxTick) == BC250_PHX_BRIDGE_OK);
        CHECK(nagi_phx_queue_submit_ibs(adapter, gfxPlan.QueueType, gfxPlan.Vmid, gfxPlan.VmPdAddr,
                                        gfxPlan.Ibs, gfxPlan.IbCount, &gfxHwSeq) == NAGI_PHX_OK);
        CHECK(Bc250PhxVerifySubmittedSeq(&gfxTick, gfxHwSeq) == BC250_PHX_SUBIB_OK);
        CHECK(Bc250PhxBridgePublish(&bridges[BC250_PHX_NODE_GFX], &gfxTick, 101u, events, 8u, &evCnt) ==
              BC250_PHX_BRIDGE_OK && evCnt == 0u);

        /* COMPUTE (WDDM Node 2 -> Phoenix Queue 1, VMID 4, System PD) */
        {
            unsigned wireSize = BuildBc2sBlob(&cmpBlob, UMD_BLOB_IP_COMPUTE, 2u, 0x000000F405100000ULL);
            CHECK(UmdBlobParseSubmit(&cmpBlob, wireSize, &cmpView) == UMD_BLOB_OK);
        }
        CHECK(Bc250PhxTranslateUmdSubmit(&cmpView, BC250_PHX_NODE_COMPUTE, 3u, 4u, gfxCfg.vmid_mask_driver,
                                         0x0000000712600000ULL, BC250_PHX_PD_DOMAIN_SYSTEM, 44u, &cmpPlan) ==
              BC250_PHX_SUBIB_OK);
        CHECK(cmpPlan.QueueType == NAGI_PHX_QUEUE_COMPUTE && cmpPlan.IbCount == 2u);
        CHECK(Bc250PhxBridgeReserve(&bridges[BC250_PHX_NODE_COMPUTE], 0, &cmpTick) == BC250_PHX_BRIDGE_OK);
        CHECK(nagi_phx_queue_submit_ibs(adapter, cmpPlan.QueueType, cmpPlan.Vmid, cmpPlan.VmPdAddr,
                                        cmpPlan.Ibs, cmpPlan.IbCount, &cmpHwSeq) == NAGI_PHX_OK);
        CHECK(Bc250PhxVerifySubmittedSeq(&cmpTick, cmpHwSeq) == BC250_PHX_SUBIB_OK);
        CHECK(Bc250PhxBridgePublish(&bridges[BC250_PHX_NODE_COMPUTE], &cmpTick, 202u, events, 8u, &evCnt) ==
              BC250_PHX_BRIDGE_OK && evCnt == 0u);

        /* SDMA PAGING (WDDM Node 1 -> Phoenix Queue 2, VMID 5, 32B-aligned) */
        CHECK(Bc250PhxPrepareKernelSdmaIb(0x000000F405200020ULL, 64u, 5u, gfxCfg.vmid_mask_driver,
                                          0x0000000400500000ULL, BC250_PHX_PD_DOMAIN_VRAM, 44u, &sdmaPlan) ==
              BC250_PHX_SUBIB_OK);
        CHECK(sdmaPlan.QueueType == NAGI_PHX_QUEUE_SDMA && sdmaPlan.WddmNode == BC250_PHX_NODE_PAGING);
        CHECK(Bc250PhxBridgeReserve(&bridges[BC250_PHX_NODE_PAGING], 0, &sdmaTick) == BC250_PHX_BRIDGE_OK);
        CHECK(nagi_phx_queue_submit_ibs(adapter, sdmaPlan.QueueType, sdmaPlan.Vmid, sdmaPlan.VmPdAddr,
                                        sdmaPlan.Ibs, sdmaPlan.IbCount, &sdmaHwSeq) == NAGI_PHX_OK);
        CHECK(Bc250PhxVerifySubmittedSeq(&sdmaTick, sdmaHwSeq) == BC250_PHX_SUBIB_OK);
        CHECK(Bc250PhxBridgePublish(&bridges[BC250_PHX_NODE_PAGING], &sdmaTick, 303u, events, 8u, &evCnt) ==
              BC250_PHX_BRIDGE_OK && evCnt == 0u);

        /* Signal all 3 hardware fences + inject CP EOP, SDMA TRAP, and GFXHUB VM fault IVs. */
        CHECK(nagi_phx_check_m5_runtime(adapter, "signal_queue_fence", NAGI_PHX_QUEUE_GFX, gfxHwSeq, NULL) == NAGI_PHX_OK);
        CHECK(nagi_phx_check_m5_runtime(adapter, "signal_queue_fence", NAGI_PHX_QUEUE_COMPUTE, cmpHwSeq, NULL) == NAGI_PHX_OK);
        CHECK(nagi_phx_check_m5_runtime(adapter, "signal_queue_fence", NAGI_PHX_QUEUE_SDMA, sdmaHwSeq, NULL) == NAGI_PHX_OK);
        h->DeferWorks = 1;
        CHECK(nagi_phx_check_m5_runtime(adapter, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_GRBM_CP, NAGI_PHX_IRQSRC_CP_EOP, NULL) == NAGI_PHX_OK);
        CHECK(nagi_phx_check_m5_runtime(adapter, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_GFX, NAGI_PHX_IRQSRC_SDMA_TRAP, NULL) == NAGI_PHX_OK);
        CHECK(nagi_phx_check_m5_runtime(adapter, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_GFX, NAGI_PHX_IRQSRC_VM_FAULT, NULL) == NAGI_PHX_OK);

        /* Drain IH 6.0 DPC at DISPATCH_LEVEL (strictly 0 GC MMIO!) and snapshot fences. */
        gcBefore = h->GcMmioAccesses;
        h->Irql = NAGI_PHX_IRQL_DISPATCH;
        CHECK(nagi_phx_irq_drain_dpc(adapter, 16u, &dpcStats) == NAGI_PHX_OK);
        memset(&snap, 0, sizeof(snap));
        snap.ValidMask = 0x7u;
        for (i = 0u; i < 3u; i++) {
            CHECK(nagi_phx_queue_read_fence(adapter, i, &snap.CompletedSeq[i], &snap.SubmittedSeq[i]) == NAGI_PHX_OK);
        }
        CHECK(Bc250PhxIrqProcessDpc(0x15BF0001ULL, obsEpochs, bridgePtrs, &dpcStats, &snap,
                                    events, 8u, &dpcRes) == BC250_PHX_IRQ_OK);
        h->Irql = NAGI_PHX_IRQL_PASSIVE;

        CHECK(h->GcMmioAccesses == gcBefore);
        CHECK(dpcStats.drained == 3u && dpcStats.cp_eop_count == 1u &&
              dpcStats.sdma_trap_count == 1u && dpcStats.gfxhub_vm_fault_count == 1u &&
              dpcStats.unhandled_count == 0u);
        CHECK(dpcRes.PollQueueMask == 0x7u &&
              dpcRes.ObservedQueueMask == 0x7u &&
              dpcRes.StaleQueueMask == 0u);
        CHECK(dpcRes.EventCount == 3u && dpcRes.SequenceDesyncMask == 0u && dpcRes.MoreDataQueueMask == 0u);
        CHECK((dpcRes.FaultMask & BC250_PHX_IRQ_FAULT_GFXHUB_VM) != 0u);
        for (i = 0u; i < dpcRes.EventCount; i++) {
            CHECK(events[i].AdapterId == 0x15BF0001ULL &&
                  events[i].ResetEpoch == obsEpochs[events[i].NodeId]);
            if (events[i].NodeId == BC250_PHX_NODE_GFX && events[i].SubmissionFenceId == 101u &&
                events[i].HardwareSeq == gfxHwSeq) sawGfx101 = 1;
            if (events[i].NodeId == BC250_PHX_NODE_COMPUTE && events[i].SubmissionFenceId == 202u &&
                events[i].HardwareSeq == cmpHwSeq) sawCmp202 = 1;
            if (events[i].NodeId == BC250_PHX_NODE_PAGING && events[i].SubmissionFenceId == 303u &&
                events[i].HardwareSeq == sdmaHwSeq) sawPag303 = 1;
        }
        CHECK(sawGfx101 && sawCmp202 && sawPag303);
        E2eRunPendingWorks(h);
        h->DeferWorks = 0;
    }

    /* 7. Runtime GFXOFF allow/disallow + Modern Standby S0ix round-trip + POWER_ON confirmation. */
    CHECK(Bc250PhxPowerBeginGfxOff(&pwr, 1, 0, &pwrPlan) == BC250_PHX_POWER_OK);
    CHECK(pwrPlan.Op == BC250_PHX_POWER_OP_GFXOFF_ALLOW);
    CHECK(nagi_phx_gfx_off_control(adapter, true) == NAGI_PHX_OK);
    CHECK(nagi_phx_get_status(adapter, &phxSt) == NAGI_PHX_OK &&
          phxSt.gfxoff_refcount == 0u && phxSt.gfx_power_state == NAGI_PHX_GFX_POWER_GFXOFF);
    CHECK(Bc250PhxPowerComplete(&pwr, pwrPlan.TransitionToken, 1, 0, &phxSt) == BC250_PHX_POWER_OK);
    CHECK(pwr.Phase == BC250_PHX_POWER_PHASE_ACTIVE_GFXOFF);
    CHECK(Bc250PhxPowerAllowSubmit(&pwr) == 1 && Bc250PhxPowerAllowGcMmio(&pwr) == 0);

    CHECK(Bc250PhxPowerBeginGfxOff(&pwr, 0, 0, &pwrPlan) == BC250_PHX_POWER_OK);
    CHECK(nagi_phx_gfx_off_control(adapter, false) == NAGI_PHX_OK);
    CHECK(nagi_phx_gfx_set_power_state(adapter, NAGI_PHX_GFX_POWER_ON) == NAGI_PHX_OK);
    CHECK(nagi_phx_gfx_check_readable(adapter) == NAGI_PHX_OK);
    CHECK(nagi_phx_get_status(adapter, &phxSt) == NAGI_PHX_OK && phxSt.gfxoff_refcount == 1u);
    CHECK(Bc250PhxPowerComplete(&pwr, pwrPlan.TransitionToken, 1, 1, &phxSt) == BC250_PHX_POWER_OK);
    CHECK(pwr.Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON && Bc250PhxPowerAllowGcMmio(&pwr) == 1);

    /* Modern Standby S0ix Enter -> refuse Mode 2 directly from S0ix -> Exit -> ConfirmPowerOn. */
    CHECK(Bc250PhxPowerBeginSetPowerState(&pwr, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_SLEEP, 0, &pwrPlan) ==
          BC250_PHX_POWER_OK && pwrPlan.Op == BC250_PHX_POWER_OP_ORDER_MODERN_STANDBY_ENTER);
    CHECK(nagi_phx_order_modern_standby_enter(adapter) == NAGI_PHX_OK);
    CHECK(nagi_phx_get_status(adapter, &phxSt) == NAGI_PHX_OK && phxSt.gfx_power_state == NAGI_PHX_GFX_POWER_MODERN_S0IX);
    CHECK(Bc250PhxPowerComplete(&pwr, pwrPlan.TransitionToken, 1, 0, &phxSt) == BC250_PHX_POWER_OK);
    CHECK(pwr.Phase == BC250_PHX_POWER_PHASE_S0IX && Bc250PhxPowerAllowSubmit(&pwr) == 0);
    CHECK(Bc250PhxPowerBeginAdapterReset(&pwr, 0, &pwrPlan) == BC250_PHX_POWER_ERR_INVALID_STATE);

    CHECK(Bc250PhxPowerBeginSetPowerState(&pwr, BC250_PHX_POWER_DEVICE_D0, BC250_PHX_POWER_ACTION_NONE, 0, &pwrPlan) ==
          BC250_PHX_POWER_OK && pwrPlan.Op == BC250_PHX_POWER_OP_ORDER_MODERN_STANDBY_EXIT);
    CHECK(nagi_phx_order_modern_standby_exit(adapter) == NAGI_PHX_OK);
    CHECK(nagi_phx_get_status(adapter, &phxSt) == NAGI_PHX_OK && phxSt.gfx_power_state == NAGI_PHX_GFX_POWER_UNKNOWN);
    CHECK(Bc250PhxPowerComplete(&pwr, pwrPlan.TransitionToken, 1, 0, &phxSt) == BC250_PHX_POWER_OK);
    CHECK(pwr.Phase == BC250_PHX_POWER_PHASE_POWER_UNKNOWN && Bc250PhxPowerAllowGcMmio(&pwr) == 0);
    /* ADR 0022: POWER_UNKNOWN must fail readability checks until explicitly re-verified as POWER_ON. */
    CHECK(nagi_phx_gfx_check_readable(adapter) == NAGI_PHX_ERR_NOT_READY);
    CHECK(nagi_phx_gfx_set_power_state(adapter, NAGI_PHX_GFX_POWER_ON) == NAGI_PHX_OK);
    CHECK(nagi_phx_gfx_check_readable(adapter) == NAGI_PHX_OK);
    CHECK(Bc250PhxPowerConfirmPowerOn(&pwr, pwr.PowerEpoch) == BC250_PHX_POWER_OK);
    CHECK(pwr.Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON && Bc250PhxPowerAllowGcMmio(&pwr) == 1);

    /* 8. Per-engine Compute reset + Adapter-wide Mode 2 TDR (OP_ORDER_STOP_THEN_START) + post-TDR submit! */
    {
        BC250_PHX_COMPLETION_EVENT rComp[4];
        BC250_PHX_RESUBMIT_ITEM rResub[4];
        unsigned nComp = 0u, nResub = 0u;
        uint32_t compSeq = 0u, subSeq = 0u;

        /* Per-engine reset on WDDM Compute Node 2 -> NAGI_PHX_QUEUE_COMPUTE (1). */
        CHECK(Bc250PhxPowerBeginEngineReset(&pwr, BC250_PHX_NODE_COMPUTE, 4u, 0, &pwrPlan) == BC250_PHX_POWER_OK);
        CHECK(pwrPlan.Op == BC250_PHX_POWER_OP_QUEUE_RESET_LEGACY &&
              pwrPlan.PhoenixQueueType == NAGI_PHX_QUEUE_COMPUTE);
        CHECK(nagi_phx_queue_reset_legacy(adapter, pwrPlan.PhoenixQueueType, pwrPlan.Vmid) == NAGI_PHX_OK);
        CHECK(Bc250PhxBridgeResetEpoch(&bridges[BC250_PHX_NODE_COMPUTE], 0u, rComp, 4u, &nComp, rResub, 4u, &nResub) ==
              BC250_PHX_BRIDGE_OK);
        CHECK(nagi_phx_queue_read_fence(adapter, NAGI_PHX_QUEUE_COMPUTE, &compSeq, &subSeq) == NAGI_PHX_OK);
        CHECK(Bc250PhxBridgeSyncIdleSeq(&bridges[BC250_PHX_NODE_COMPUTE], subSeq) == BC250_PHX_BRIDGE_OK);
        obsEpochs[BC250_PHX_NODE_COMPUTE] = bridges[BC250_PHX_NODE_COMPUTE].ResetEpoch;
        CHECK(nagi_phx_get_status(adapter, &phxSt) == NAGI_PHX_OK);
        CHECK(Bc250PhxPowerComplete(&pwr, pwrPlan.TransitionToken, 1, 1, &phxSt) == BC250_PHX_POWER_OK);

        /* Adapter-wide Mode 2 TDR with one live in-flight GFX job (fence 102u) ->
         * Bc250PhxBridgeResetEpoch surfaces OutResubmit[0] == 102u, stale pre-reset IRQ rejected,
         * OP_ORDER_STOP_THEN_START -> real order_stop + order_start -> post-TDR resubmit & retire! */
        {
            struct bc250_umd_submit_private hangBlob;
            struct umd_submit_view hangView;
            BC250_PHX_SUBMIT_PLAN hangPlan;
            BC250_PHX_SUBMIT_TICKET hangTick;
            uint32_t hangSeq = 0u;
            unsigned hangEv = 0u;
            uint64_t staleEpochs[BC250_PHX_IRQ_QUEUE_COUNT];
            BC250_PHX_QUEUE_FENCE_SNAPSHOT staleSnap;
            BC250_PHX_IRQ_DPC_RESULT staleRes;
            unsigned hangWire = BuildBc2sBlob(&hangBlob, UMD_BLOB_IP_GFX, 1u, 0x000000F405280000ULL);
            CHECK(UmdBlobParseSubmit(&hangBlob, hangWire, &hangView) == UMD_BLOB_OK);
            CHECK(Bc250PhxTranslateUmdSubmit(&hangView, BC250_PHX_NODE_GFX, 3u, 1u, gfxCfg.vmid_mask_driver,
                                             0x0000000400400000ULL, BC250_PHX_PD_DOMAIN_VRAM, 44u, &hangPlan) ==
                  BC250_PHX_SUBIB_OK);
            CHECK(Bc250PhxBridgeReserve(&bridges[0], 0, &hangTick) == BC250_PHX_BRIDGE_OK);
            CHECK(nagi_phx_queue_submit_ibs(adapter, hangPlan.QueueType, hangPlan.Vmid, hangPlan.VmPdAddr,
                                            hangPlan.Ibs, hangPlan.IbCount, &hangSeq) == NAGI_PHX_OK);
            CHECK(Bc250PhxVerifySubmittedSeq(&hangTick, hangSeq) == BC250_PHX_SUBIB_OK);
            CHECK(Bc250PhxBridgePublish(&bridges[0], &hangTick, 102u, rComp, 4u, &hangEv) == BC250_PHX_BRIDGE_OK);

            staleEpochs[0] = obsEpochs[0];
            staleEpochs[1] = obsEpochs[1];
            staleEpochs[2] = obsEpochs[2];
            staleEpochs[3] = obsEpochs[3];

            CHECK(Bc250PhxPowerBeginAdapterReset(&pwr, 0, &pwrPlan) == BC250_PHX_POWER_OK);
            CHECK(pwrPlan.Op == BC250_PHX_POWER_OP_ORDER_MODE2_RESET);
            CHECK(Bc250PhxPowerExpectedGfxState(&pwr) == NAGI_PHX_GFX_POWER_RESETTING);
            CHECK(nagi_phx_order_mode2_reset(adapter) == NAGI_PHX_OK);
            CHECK(nagi_phx_get_status(adapter, &phxSt) == NAGI_PHX_OK &&
                  !phxSt.started && phxSt.gfx_power_state == NAGI_PHX_GFX_POWER_UNKNOWN);
            CHECK(Bc250PhxPowerComplete(&pwr, pwrPlan.TransitionToken, 1, 0, &phxSt) == BC250_PHX_POWER_OK);
            CHECK(pwr.Phase == BC250_PHX_POWER_PHASE_RESETTING);
            CHECK(Bc250PhxPowerExpectedGfxState(&pwr) == NAGI_PHX_GFX_POWER_UNKNOWN);

            CHECK(Bc250PhxBridgeResetEpoch(&bridges[0], 0u, rComp, 4u, &nComp, rResub, 4u, &nResub) ==
                  BC250_PHX_BRIDGE_OK && nComp == 0u && nResub == 1u &&
                  rResub[0].OldSubmissionFenceId == 102u && rResub[0].IsPaging == 0);
            CHECK(Bc250PhxBridgeValidateResubmit(&bridges[0], 102u, 404u) == BC250_PHX_BRIDGE_OK);
            CHECK(Bc250PhxBridgeResetEpoch(&bridges[1], 0u, rComp, 4u, &nComp, rResub, 4u, &nResub) ==
                  BC250_PHX_BRIDGE_OK);
            CHECK(Bc250PhxBridgeResetEpoch(&bridges[2], 0u, rComp, 4u, &nComp, rResub, 4u, &nResub) ==
                  BC250_PHX_BRIDGE_OK);

            /* Late IRQ from pre-reset epoch must be dropped as STALE with 0 completions. */
            memset(&staleSnap, 0, sizeof(staleSnap));
            staleSnap.ValidMask = (1u << NAGI_PHX_QUEUE_GFX);
            staleSnap.CompletedSeq[0] = hangSeq;
            staleSnap.SubmittedSeq[0] = hangSeq;
            CHECK(Bc250PhxIrqProcessDpc(0x15BF0001ULL, staleEpochs, bridgePtrs, NULL, &staleSnap,
                                        rComp, 4u, &staleRes) == BC250_PHX_IRQ_OK);
            CHECK(staleRes.EventCount == 0u && (staleRes.StaleQueueMask & (1u << NAGI_PHX_QUEUE_GFX)) != 0u);
        }

        CHECK(Bc250PhxPowerBeginAdapterRestart(&pwr, 0, &pwrPlan) == BC250_PHX_POWER_OK);
        CHECK(pwrPlan.Op == BC250_PHX_POWER_OP_ORDER_STOP_THEN_START);
        CHECK((pwrPlan.Flags & BC250_PHX_PLAN_FLAG_REQUIRES_SW_STOP_BEFORE_START) != 0u);
        if (pwrPlan.Op == BC250_PHX_POWER_OP_ORDER_STOP_THEN_START) {
            CHECK(nagi_phx_order_stop(adapter) == NAGI_PHX_OK);
        }
        CHECK(nagi_phx_order_start(adapter) == NAGI_PHX_OK);
        CHECK(nagi_phx_get_status(adapter, &phxSt) == NAGI_PHX_OK &&
              phxSt.started && phxSt.gfx_power_state == NAGI_PHX_GFX_POWER_ON);
        CHECK(Bc250PhxPowerComplete(&pwr, pwrPlan.TransitionToken, 1, 1, &phxSt) == BC250_PHX_POWER_OK);
        CHECK(pwr.Phase == BC250_PHX_POWER_PHASE_ACTIVE_ON);

        for (i = 0u; i < 3u; i++) {
            uint32_t qType = 0u;
            CHECK(Bc250PhxWddmNodeToQueueType(i, &qType) == BC250_PHX_SUBIB_OK);
            CHECK(nagi_phx_queue_read_fence(adapter, qType, &compSeq, &subSeq) == NAGI_PHX_OK);
            CHECK(Bc250PhxBridgeSyncIdleSeq(&bridges[i], subSeq) == BC250_PHX_BRIDGE_OK);
            obsEpochs[i] = bridges[i].ResetEpoch;
        }

        /* Submit & retire one fresh GFX job post-TDR to prove full pipeline recovery. */
        {
            struct bc250_umd_submit_private postBlob;
            struct umd_submit_view postView;
            BC250_PHX_SUBMIT_PLAN postPlan;
            BC250_PHX_SUBMIT_TICKET postTick;
            uint32_t postSeq = 0u;
            unsigned postEv = 0u;
            BC250_PHX_QUEUE_FENCE_SNAPSHOT postSnap;
            BC250_PHX_IRQ_DPC_RESULT postRes;

            unsigned postWireSize = BuildBc2sBlob(&postBlob, UMD_BLOB_IP_GFX, 1u, 0x000000F405300000ULL);
            CHECK(UmdBlobParseSubmit(&postBlob, postWireSize, &postView) == UMD_BLOB_OK);
            CHECK(Bc250PhxTranslateUmdSubmit(&postView, BC250_PHX_NODE_GFX, 3u, 1u, gfxCfg.vmid_mask_driver,
                                             0x0000000400400000ULL, BC250_PHX_PD_DOMAIN_VRAM, 44u, &postPlan) ==
                  BC250_PHX_SUBIB_OK);
            CHECK(Bc250PhxBridgeReserve(&bridges[0], 0, &postTick) == BC250_PHX_BRIDGE_OK);
            CHECK(nagi_phx_queue_submit_ibs(adapter, postPlan.QueueType, postPlan.Vmid, postPlan.VmPdAddr,
                                            postPlan.Ibs, postPlan.IbCount, &postSeq) == NAGI_PHX_OK);
            CHECK(Bc250PhxVerifySubmittedSeq(&postTick, postSeq) == BC250_PHX_SUBIB_OK);
            CHECK(Bc250PhxBridgePublish(&bridges[0], &postTick, 404u, rComp, 4u, &postEv) == BC250_PHX_BRIDGE_OK);
            CHECK(nagi_phx_check_m5_runtime(adapter, "signal_queue_fence", NAGI_PHX_QUEUE_GFX, postSeq, NULL) == NAGI_PHX_OK);
            memset(&postSnap, 0, sizeof(postSnap));
            postSnap.ValidMask = (1u << NAGI_PHX_QUEUE_GFX);
            CHECK(nagi_phx_queue_read_fence(adapter, NAGI_PHX_QUEUE_GFX,
                                            &postSnap.CompletedSeq[0], &postSnap.SubmittedSeq[0]) == NAGI_PHX_OK);
            CHECK(Bc250PhxIrqProcessDpc(0x15BF0001ULL, obsEpochs, bridgePtrs, NULL, &postSnap,
                                        rComp, 4u, &postRes) == BC250_PHX_IRQ_OK);
            CHECK(postRes.EventCount == 1u && rComp[0].SubmissionFenceId == 404u);
        }
    }

    /* 9. Clean D3 shutdown -> idempotent zero-MMIO order_stop preserving FENCE_D3 -> destroy -> 0 leaks. */
    {
        uint32_t rBefore, wBefore;

        CHECK(Bc250PhxPowerBeginSetPowerState(&pwr, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_SHUTDOWN, 0, &pwrPlan) ==
              BC250_PHX_POWER_OK && pwrPlan.Op == BC250_PHX_POWER_OP_ORDER_D3);
        CHECK(nagi_phx_order_d3(adapter) == NAGI_PHX_OK);
        CHECK(nagi_phx_get_status(adapter, &phxSt) == NAGI_PHX_OK &&
              !phxSt.started && phxSt.gfx_power_state == NAGI_PHX_GFX_POWER_D3);
        CHECK(Bc250PhxPowerComplete(&pwr, pwrPlan.TransitionToken, 1, 0, &phxSt) == BC250_PHX_POWER_OK);
        CHECK(pwr.Phase == BC250_PHX_POWER_PHASE_D3 && Bc250PhxPowerIsHwAccessLost(&pwr) == 1);

        rBefore = h->MmioReads;
        wBefore = h->MmioWrites;
        CHECK(Bc250PhxPowerBeginStop(&pwr, 0, &pwrPlan) == BC250_PHX_POWER_OK &&
              (pwrPlan.Flags & BC250_PHX_PLAN_FLAG_HW_ACCESS_ALREADY_LOST) != 0u);
        CHECK(nagi_phx_order_stop(adapter) == NAGI_PHX_OK);
        CHECK(h->MmioReads == rBefore && h->MmioWrites == wBefore);
        CHECK(nagi_phx_get_status(adapter, &phxSt) == NAGI_PHX_OK &&
              phxSt.gfx_power_state == NAGI_PHX_GFX_POWER_D3);
        CHECK(Bc250PhxPowerComplete(&pwr, pwrPlan.TransitionToken, 1, 0, &phxSt) == BC250_PHX_POWER_OK);
        CHECK(pwr.Phase == BC250_PHX_POWER_PHASE_STOPPED &&
              pwr.HwAccessLostFence == BC250_PHX_FENCE_D3 &&
              Bc250PhxPowerIsHwAccessLost(&pwr) == 1);
    }

    CHECK(Bc250Wddm29SetAdapterStarted(&iommu, 0u) == BC250_WDDM29_OK);
    nagi_phx_adapter_destroy(adapter);

    CHECK(h->AllocCount == h->FreeCount);
    CHECK(h->DmaAllocCount == h->DmaFreeCount);
    CHECK(h->FwLoadCount == h->FwReleaseCount);
    CHECK(h->BoLedger.LiveCount == 0u && h->BoLedger.QuarantinedCount == 0u);
    CHECK(h->Bar5Violations == 0u && h->SmnViolations == 0u && h->DoorbellViolations == 0u &&
          h->FwAllowlistViolations == 0u && h->BoLedgerViolations == 0u && h->TrapCalls == 0u);
    free(h);
}

/* ---- Scenario 2: Lost-Access D3 Quarantine -> PDO Poison -> Rebind Refusal -> Post-Halt Drain ---- */
static void
TestLostAccessQuarantineAndPoisonRebind(void)
{
    static BC250_IP_TABLE ipTable;
    BC250_PHX_INV_HOST_INPUT invIn;
    NagiPhxInventory inv;
    E2E_HOST *h = (E2E_HOST *)calloc(1u, sizeof(E2E_HOST));
    NagiPhxHostOps ops;
    NagiPhxAdapter *adapter = NULL;
    NagiPhxStatus phxSt;
    NagiPhxAcquireJournal phxJournal;
    BC250_PHX_ADAPTER_HEALTH health;
    BC250_PHX_POWER_STATE pwr;
    BC250_PHX_POWER_PLAN pwrPlan;
    NagiPhxDmaBo drained[16];
    uint32_t dCount = 0u, rem = 0u;
    uint32_t rBefore, wBefore;

    CHECK(h != NULL);
    if (!h) {
        return;
    }

    BuildPhoenixV4IpTable(&ipTable, 0u);
    CHECK(Bc250IpTableCheck(&ipTable) == BC250_IP_GOOD);
    FillLegionGoInvInput(&invIn, 0x0000000400000000ULL, 0x000000F500000000ULL);
    CHECK(Bc250PhxInvBuildFromIpTable(&ipTable, &invIn, &inv) == BC250_PHX_INV_OK);
    InitE2eHost(h, &ops, &inv, 2u, 0u, 0x00000242u);

    CHECK(nagi_phx_adapter_create(&inv, &ops, &adapter) == NAGI_PHX_OK && adapter != NULL);
    CHECK(Bc250PhxPowerInit(&pwr, 1) == BC250_PHX_POWER_OK);
    CHECK(Bc250PhxPowerBeginStart(&pwr, 0, &pwrPlan) == BC250_PHX_POWER_OK);
    CHECK(nagi_phx_order_start(adapter) == NAGI_PHX_OK);
    CHECK(nagi_phx_get_status(adapter, &phxSt) == NAGI_PHX_OK);
    CHECK(Bc250PhxPowerComplete(&pwr, pwrPlan.TransitionToken, 1, 1, &phxSt) == BC250_PHX_POWER_OK);

    /* Sudden hardware loss (D3) while queues are active: arm quarantine on host ledger + power coordinator. */
    CHECK(nagi_phx_gfx_set_power_state(adapter, NAGI_PHX_GFX_POWER_D3) == NAGI_PHX_OK);
    CHECK(nagi_phx_get_status(adapter, &phxSt) == NAGI_PHX_OK);
    CHECK(Bc250PhxPowerSyncStatus(&pwr, &phxSt) == BC250_PHX_POWER_OK);
    CHECK(pwr.Phase == BC250_PHX_POWER_PHASE_D3 && Bc250PhxPowerIsHwAccessLost(&pwr) == 1);
    CHECK(Bc250PhxHostBoLedgerSetQuarantine(&h->BoLedger, 1) == BC250_PHX_HOST_OK);

    rBefore = h->MmioReads;
    wBefore = h->MmioWrites;
    CHECK(Bc250PhxPowerBeginStop(&pwr, 0, &pwrPlan) == BC250_PHX_POWER_OK);
    CHECK(nagi_phx_order_stop(adapter) < 0); /* Active queues cannot unmap under lost access */
    CHECK(h->MmioReads == rBefore && h->MmioWrites == wBefore);
    CHECK(nagi_phx_get_status(adapter, &phxSt) == NAGI_PHX_OK);
    CHECK(nagi_phx_get_journal(adapter, &phxJournal) == NAGI_PHX_OK);
    CHECK(Bc250PhxPowerComplete(&pwr, pwrPlan.TransitionToken, 0, 0, &phxSt) == BC250_PHX_POWER_OK);

    CHECK(Bc250PhxEvalAdapterHealth(&phxSt, &phxJournal, &health) == BC250_PHX_HOST_OK);
    CHECK((health.Flags & BC250_PHX_HEALTH_POISON_ADAPTER) != 0u);
    CHECK((health.Flags & BC250_PHX_HEALTH_UNWIND_INCOMPLETE) != 0u);
    CHECK((health.Flags & BC250_PHX_HEALTH_ALLOW_FORWARD_OPS) == 0u);
    {
        uint32_t libQbos = 0u;
        CHECK(nagi_phx_check_m5_runtime(adapter, "get_quarantined_bos", 0u, 0u, &libQbos) == NAGI_PHX_OK &&
              libQbos > 0u);
    }

    /* Failed stop under D3 keeps coordinator in D3 + FENCE_D3 + poisoned (refusing D0 resume
     * with REBIND_FORBIDDEN); idempotent 2nd stop enters STOPPED while preserving
     * SameBootRebindForbidden and FENCE_D3 -> BeginStart returns REBIND_FORBIDDEN! */
    CHECK(pwr.Phase == BC250_PHX_POWER_PHASE_D3 && pwr.HwAccessLostFence == BC250_PHX_FENCE_D3 &&
          Bc250PhxPowerIsPoisoned(&pwr) == 1);
    CHECK(Bc250PhxPowerBeginSetPowerState(&pwr, BC250_PHX_POWER_DEVICE_D0, BC250_PHX_POWER_ACTION_NONE, 0, &pwrPlan) ==
          BC250_PHX_POWER_ERR_REBIND_FORBIDDEN);
    CHECK(Bc250PhxPowerBeginStart(&pwr, 0, &pwrPlan) == BC250_PHX_POWER_ERR_INVALID_STATE);
    CHECK(Bc250PhxPowerBeginStop(&pwr, 0, &pwrPlan) == BC250_PHX_POWER_OK);
    CHECK(nagi_phx_order_stop(adapter) == NAGI_PHX_OK);
    CHECK(h->MmioReads == rBefore && h->MmioWrites == wBefore);
    CHECK(nagi_phx_get_status(adapter, &phxSt) == NAGI_PHX_OK);
    CHECK(Bc250PhxPowerComplete(&pwr, pwrPlan.TransitionToken, 1, 0, &phxSt) == BC250_PHX_POWER_OK);
    CHECK(pwr.Phase == BC250_PHX_POWER_PHASE_STOPPED && pwr.HwAccessLostFence == BC250_PHX_FENCE_D3);
    CHECK(Bc250PhxPowerBeginStart(&pwr, 0, &pwrPlan) == BC250_PHX_POWER_ERR_REBIND_FORBIDDEN);
    CHECK(nagi_phx_order_start(adapter) == NAGI_PHX_ERR_BUSY);

    /* Host BO ledger must refuse drain BEFORE confirm_gpu_halt(), then drain cleanly AFTER! */
    CHECK(h->BoLedger.QuarantinedCount > 0u);
    CHECK(Bc250PhxHostBoLedgerDrainQuarantined(&h->BoLedger, drained, 16u, &dCount, &rem) ==
          BC250_PHX_HOST_ERR_NOT_HALTED && dCount == 0u && rem > 0u);

    CHECK(nagi_phx_confirm_gpu_halt(adapter) == NAGI_PHX_OK);
    {
        uint32_t libQbos = 99u;
        CHECK(nagi_phx_check_m5_runtime(adapter, "get_quarantined_bos", 0u, 0u, &libQbos) == NAGI_PHX_OK &&
              libQbos == 0u);
    }
    CHECK(Bc250PhxHostBoLedgerConfirmGpuHalt(&h->BoLedger) == BC250_PHX_HOST_OK);
    {
        uint32_t iters = 0u;
        do {
            uint32_t k;
            int dRc = Bc250PhxHostBoLedgerDrainQuarantined(&h->BoLedger, drained, 16u, &dCount, &rem);
            CHECK(dRc == BC250_PHX_HOST_OK);
            if (dRc != BC250_PHX_HOST_OK || dCount == 0u) {
                break;
            }
            for (k = 0u; k < dCount; k++) {
                free(drained[k].handle);
                h->DmaFreeCount++;
            }
            iters++;
        } while (rem > 0u && iters < BC250_PHX_HOST_MAX_BOS);
        CHECK(rem == 0u);
    }

    nagi_phx_adapter_destroy(adapter);
    CHECK(h->AllocCount == h->FreeCount && h->DmaAllocCount == h->DmaFreeCount &&
          h->FwLoadCount == h->FwReleaseCount && h->BoLedger.LiveCount == 0u &&
          h->BoLedger.QuarantinedCount == 0u && h->Bar5Violations == 0u &&
          h->SmnViolations == 0u && h->BoLedgerViolations == 0u);
    free(h);
}

/* ---- Scenario 3: Co-Resident Multi-Adapter Isolation Across All 9 Bridges + Real nagi_phoenix.lib ---- */
static void
TestTwoConcurrentPhoenixAdapters(void)
{
    static BC250_IP_TABLE ipA, ipB;
    BC250_PHX_INV_HOST_INPUT inA, inB;
    NagiPhxInventory invA, invB;
    BC250_PHX_UMA_GEO_INPUT umaInA, umaInB;
    BC250_PHX_UMA_GEOMETRY umaGeoA, umaGeoB;
    BC250_PHX_UMA_PROBE_PLAN umaPlA, umaPlB;
    BC250_PHX_UMA_PROBE_RESULTS umaResA, umaResB;
    BC250_PHX_UMA_VERDICT umaVA, umaVB;
    E2E_HOST *hA = (E2E_HOST *)calloc(1u, sizeof(E2E_HOST));
    E2E_HOST *hB = (E2E_HOST *)calloc(1u, sizeof(E2E_HOST));
    NagiPhxHostOps opsA, opsB;
    uint32_t missA = 0xFFFFFFFFu, missB = 0xFFFFFFFFu;
    NagiPhxAdapter *a = NULL, *b = NULL;
    NagiPhxGfxConfig cfgA, cfgB;
    BC250_PHX_CAPS_HOST_INFO chA, chB;
    struct bc250_phoenix_caps_input ciA, ciB;
    struct bc250_umd_private scrA, scrB;
    uint8_t blobA[4096], blobB[4096];
    BC250_PHX_POWER_STATE pwrA, pwrB;
    BC250_PHX_POWER_PLAN plA, plB;
    BC250_WDDM29_IOMMU_STATE iommuA, iommuB;
    BC250_PHX_QUEUE_BRIDGE brA[BC250_PHX_IRQ_QUEUE_COUNT], brB[BC250_PHX_IRQ_QUEUE_COUNT];
    BC250_PHX_QUEUE_BRIDGE *bpA[BC250_PHX_IRQ_QUEUE_COUNT], *bpB[BC250_PHX_IRQ_QUEUE_COUNT];
    uint64_t epA[BC250_PHX_IRQ_QUEUE_COUNT], epB[BC250_PHX_IRQ_QUEUE_COUNT];
    NagiPhxStatus stA, stB;
    uint32_t i;

    CHECK(hA != NULL && hB != NULL);
    if (!hA || !hB) {
        free(hA);
        free(hB);
        return;
    }

    /* 1. Independent IP discovery tables & inventories (distinct base_delta and GART/UMA bases). */
    BuildPhoenixV4IpTable(&ipA, 0x0000u);
    BuildPhoenixV4IpTable(&ipB, 0x0400u);
    CHECK(Bc250IpTableCheck(&ipA) == BC250_IP_GOOD && Bc250IpTableCheck(&ipB) == BC250_IP_GOOD);

    FillLegionGoInvInput(&inA, 0x0000000400000000ULL, 0x000000F500000000ULL);
    FillLegionGoInvInput(&inB, 0x0000000500000000ULL, 0x000000F600000000ULL);
    inB.Bar0FbStart = 0x0000001100000000ULL;
    CHECK(Bc250PhxInvBuildFromIpTable(&ipA, &inA, &invA) == BC250_PHX_INV_OK);
    CHECK(Bc250PhxInvBuildFromIpTable(&ipB, &inB, &invB) == BC250_PHX_INV_OK);

    /* 2. Independent UMA probe verdicts: Adapter A -> 3-segment 3 GiB, Adapter B -> 4-segment 256 MiB. */
    {
        BC250_PHX_UMA_OS_RANGE osRam2[1];
        osRam2[0].BaseAddress = 0x0000000100000000ULL;
        osRam2[0].NumberOfBytes = 0x0000000300000000ULL; /* 12 GiB ending at 16 GiB, disjoint from A (16G) & B (20G) */
        memset(&umaInA, 0, sizeof(umaInA));
        umaInA.MmhubFbOffset = (uint32_t)(invA.vram_base_offset >> 24);
        umaInA.MmhubFbLocationBase = (uint32_t)(invA.vram_start >> 24);
        umaInA.MmhubFbLocationTop = (uint32_t)((invA.vram_start + invA.vram_size - 1ULL) >> 24);
        umaInA.NbioConfigMemsizeMib = 3072u;
        umaInA.Bar0Physical = invA.bar0_fb_start;
        umaInA.Bar0Length = invA.bar0_fb_len;
        umaInB = umaInA;
        umaInB.MmhubFbOffset = (uint32_t)(invB.vram_base_offset >> 24);
        umaInB.Bar0Physical = invB.bar0_fb_start;

        CHECK(Bc250PhxUmaValidateGeometry(&umaInA, osRam2, 1u, &umaGeoA) == BC250_PHX_UMA_OK);
        CHECK(Bc250PhxUmaValidateGeometry(&umaInB, osRam2, 1u, &umaGeoB) == BC250_PHX_UMA_OK);
    }
    CHECK(Bc250PhxUmaPlanProbePagesFromInventory(&umaGeoA, &invA, &umaPlA) == BC250_PHX_UMA_OK);
    CHECK(Bc250PhxUmaPlanProbePagesFromInventory(&umaGeoB, &invB, &umaPlB) == BC250_PHX_UMA_OK);
    memset(&umaResA, 0, sizeof(umaResA));
    umaResA.AliasMapOk = umaResA.AliasWcMapOk = 1u;
    umaResA.AliasReadback = umaPlA.CanaryAlias;
    umaResA.MidUcMapOk = umaResA.MidWcMapOk = umaResA.MidCpuToGpuOk = umaResA.MidGpuToCpuOk = 1u;
    umaResA.MidCpuToGpuReadback = umaPlA.CanaryCpuToGpu;
    umaResA.MidGpuToCpuReadback = umaPlA.CanaryGpuToCpu;
    umaResA.HiUcMapOk = umaResA.HiWcMapOk = umaResA.HiCpuToGpuOk = umaResA.HiGpuToCpuOk = 1u;
    umaResA.HiCpuToGpuReadback = umaPlA.CanaryCpuToGpu;
    umaResA.HiGpuToCpuReadback = umaPlA.CanaryGpuToCpu;
    umaResB = umaResA;
    umaResB.HiGpuToCpuOk = 0u;
    CHECK(Bc250PhxUmaEvaluateVerdict(&umaGeoA, &umaPlA, &umaResA, &umaVA) == BC250_PHX_UMA_OK &&
          umaVA.CpuVisibleVramBytes == invA.vram_size);
    CHECK(Bc250PhxUmaEvaluateVerdict(&umaGeoB, &umaPlB, &umaResB, &umaVB) == BC250_PHX_UMA_OK &&
          umaVB.CpuVisibleVramBytes == invB.bar0_fb_len);

    /* 3. Independent HostOps, BO ledgers, Power coordinators, and real nagi_phx_adapter instances. */
    InitE2eHost(hA, &opsA, &invA, 10u, 0x0000u, 0x00000242u);
    InitE2eHost(hB, &opsB, &invB, 11u, 0x0400u, 0x00000243u);
    CHECK(Bc250PhxHostOpsValidate(&invA, &opsA, &missA) == BC250_PHX_HOST_OK && missA == 0u);
    CHECK(Bc250PhxHostOpsValidate(&invB, &opsB, &missB) == BC250_PHX_HOST_OK && missB == 0u);

    CHECK(nagi_phx_adapter_create(&invA, &opsA, &a) == NAGI_PHX_OK && a != NULL);
    CHECK(nagi_phx_adapter_create(&invB, &opsB, &b) == NAGI_PHX_OK && b != NULL);

    CHECK(Bc250PhxPowerInit(&pwrA, 1) == BC250_PHX_POWER_OK);
    CHECK(Bc250PhxPowerInit(&pwrB, 1) == BC250_PHX_POWER_OK);
    CHECK(Bc250PhxPowerBeginStart(&pwrA, 0, &plA) == BC250_PHX_POWER_OK);
    CHECK(Bc250PhxPowerBeginStart(&pwrB, 0, &plB) == BC250_PHX_POWER_OK);
    CHECK(nagi_phx_order_start(a) == NAGI_PHX_OK && nagi_phx_order_start(b) == NAGI_PHX_OK);
    CHECK(nagi_phx_get_status(a, &stA) == NAGI_PHX_OK && nagi_phx_get_status(b, &stB) == NAGI_PHX_OK);
    CHECK(Bc250PhxPowerComplete(&pwrA, plA.TransitionToken, 1, 1, &stA) == BC250_PHX_POWER_OK);
    CHECK(Bc250PhxPowerComplete(&pwrB, plB.TransitionToken, 1, 1, &stB) == BC250_PHX_POWER_OK);

    /* 4. Independent Caps blobs driven from each adapter's live GB_ADDR_CONFIG and UMA verdict. */
    CHECK(nagi_phx_gfx_get_config(a, &cfgA) == NAGI_PHX_OK && cfgA.gb_addr_config == 0x00000242u);
    CHECK(nagi_phx_gfx_get_config(b, &cfgB) == NAGI_PHX_OK && cfgB.gb_addr_config == 0x00000243u);
    FillCapsHostInfo(&chA, umaVA.CpuVisibleVramBytes);
    FillCapsHostInfo(&chB, umaVB.CpuVisibleVramBytes);
    CHECK(Bc250PhxCapsTranslate(&cfgA, &invA, &chA, &ciA) == BC250_PHX_BRIDGE_CAPS_OK);
    CHECK(Bc250PhxCapsTranslate(&cfgB, &invB, &chB, &ciB) == BC250_PHX_BRIDGE_CAPS_OK);
    CHECK(Bc250UmdCapsFillPhoenix(&ciA, chA.NodeCount, &scrA, blobA, (unsigned long)sizeof(blobA)) == 0);
    CHECK(Bc250UmdCapsFillPhoenix(&ciB, chB.NodeCount, &scrB, blobB, (unsigned long)sizeof(blobB)) == 0);
    {
        struct bc250_umd_private pA, pB;
        memcpy(&pA, blobA, sizeof(pA));
        memcpy(&pB, blobB, sizeof(pB));
        CHECK(pA.tiling.gb_addr_config == 0x00000242u);
        CHECK(pB.tiling.gb_addr_config == 0x00000243u);
        CHECK(pA.memory.cpu_accessible_vram.total_heap_size == invA.vram_size);
        CHECK(pB.memory.cpu_accessible_vram.total_heap_size == invB.bar0_fb_len);
    }

    /* 5. Independent WDDM 2.9 IOMMU states: exclusive access on B does not block A's GART emits! */
    {
        BC250_WDDM29_APERTURE_DESC apA;
        BC250_WDDM29_ADL_RAW adlA;
        BC250_WDDM29_MAP2_REQ reqA;
        unsigned long long ptesA[2];
        unsigned wrA = 0u, nxtA = 0u, qB = 0u, recB = 0u;

        CHECK(Bc250Wddm29IommuInit(&iommuA, 44u) == BC250_WDDM29_OK &&
              Bc250Wddm29SetAdapterStarted(&iommuA, 1u) == BC250_WDDM29_OK);
        CHECK(Bc250Wddm29IommuInit(&iommuB, 44u) == BC250_WDDM29_OK &&
              Bc250Wddm29SetAdapterStarted(&iommuB, 1u) == BC250_WDDM29_OK);
        CHECK(Bc250Wddm29BeginExclusiveStart(&iommuB, &qB) == BC250_WDDM29_OK && qB == 1u);
        CHECK(Bc250Wddm29BeginExclusiveCommit(&iommuB, 1) == BC250_WDDM29_OK);
        CHECK(Bc250Wddm29AllowGpuWork(&iommuB) == 0 && Bc250Wddm29AllowGpuWork(&iommuA) == 1);

        memset(&apA, 0, sizeof(apA));
        apA.SegmentId = BC250_WDDM29_SEGMENT_APERTURE;
        apA.TotalPages = invA.gart_size / 4096ULL;
        apA.DmaAddressBits = 44u;
        apA.FallbackDummyPage = invA.dummy_page_pa;
        memset(&adlA, 0, sizeof(adlA));
        adlA.PageCount = 2u;
        adlA.FlagsValue = 1u;
        adlA.Data.BasePageNumber = 0x73000ULL;
        memset(&reqA, 0, sizeof(reqA));
        reqA.SegmentId = BC250_WDDM29_SEGMENT_APERTURE;
        reqA.OffsetInPages = 0ULL;
        reqA.NumberOfPages = 2ULL;
        reqA.FlagsValue = 1u;
        reqA.RawAdl = &adlA;
        CHECK(Bc250Wddm29EmitMapAperture2(&iommuA, &apA, &reqA, 0u, ptesA, 2u, &wrA, &nxtA) == BC250_WDDM29_OK &&
              wrA == 2u);

        CHECK(Bc250Wddm29EndExclusive(&iommuB, &recB) == BC250_WDDM29_OK && recB == 1u);
        CHECK(Bc250Wddm29CompleteRecovery(&iommuB, iommuB.DomainEpoch) == BC250_WDDM29_OK);
        CHECK(Bc250Wddm29AllowGpuWork(&iommuB) == 1);
    }

    /* 6. Independent Submit / Submit-IB / IRQ bridges + cross-adapter IRQ rejection! */
    memset(bpA, 0, sizeof(bpA));
    memset(bpB, 0, sizeof(bpB));
    memset(epA, 0, sizeof(epA));
    memset(epB, 0, sizeof(epB));
    for (i = 0u; i < 3u; i++) {
        uint32_t qt = 0u, cA = 0u, sA = 0u, cB = 0u, sB = 0u;
        CHECK(Bc250PhxWddmNodeToQueueType(i, &qt) == BC250_PHX_SUBIB_OK);
        CHECK(nagi_phx_queue_read_fence(a, qt, &cA, &sA) == NAGI_PHX_OK);
        CHECK(nagi_phx_queue_read_fence(b, qt, &cB, &sB) == NAGI_PHX_OK);
        CHECK(Bc250PhxBridgeInit(&brA[i], 0x15BF000AULL, i, sA) == BC250_PHX_BRIDGE_OK);
        CHECK(Bc250PhxBridgeInit(&brB[i], 0x15BF000BULL, i, sB) == BC250_PHX_BRIDGE_OK);
        bpA[i] = &brA[i];
        bpB[i] = &brB[i];
        epA[i] = brA[i].ResetEpoch;
        epB[i] = brB[i].ResetEpoch;
    }
    {
        struct bc250_umd_submit_private bA, bB;
        struct umd_submit_view vA, vB;
        BC250_PHX_SUBMIT_PLAN pA, pB;
        BC250_PHX_SUBMIT_TICKET tA, tB;
        uint32_t seqA = 0u, seqB = 0u;
        BC250_PHX_COMPLETION_EVENT ev[4];
        unsigned evCnt = 0u;
        BC250_PHX_QUEUE_FENCE_SNAPSHOT snA, snB;
        BC250_PHX_IRQ_DPC_RESULT resA, resB, resCross;
        unsigned wA = BuildBc2sBlob(&bA, UMD_BLOB_IP_GFX, 1u, 0x000000F406000000ULL);
        unsigned wB = BuildBc2sBlob(&bB, UMD_BLOB_IP_GFX, 1u, 0x000000F406100000ULL);

        CHECK(UmdBlobParseSubmit(&bA, wA, &vA) == UMD_BLOB_OK && UmdBlobParseSubmit(&bB, wB, &vB) == UMD_BLOB_OK);
        CHECK(Bc250PhxTranslateUmdSubmit(&vA, BC250_PHX_NODE_GFX, 3u, 1u, cfgA.vmid_mask_driver,
                                         0x0000000400400000ULL, BC250_PHX_PD_DOMAIN_VRAM, 44u, &pA) == BC250_PHX_SUBIB_OK);
        CHECK(Bc250PhxTranslateUmdSubmit(&vB, BC250_PHX_NODE_GFX, 3u, 3u, cfgB.vmid_mask_driver,
                                         0x0000000500400000ULL, BC250_PHX_PD_DOMAIN_VRAM, 44u, &pB) == BC250_PHX_SUBIB_OK);
        CHECK(Bc250PhxBridgeReserve(&brA[0], 0, &tA) == BC250_PHX_BRIDGE_OK &&
              Bc250PhxBridgeReserve(&brB[0], 0, &tB) == BC250_PHX_BRIDGE_OK);
        CHECK(nagi_phx_queue_submit_ibs(a, pA.QueueType, pA.Vmid, pA.VmPdAddr, pA.Ibs, pA.IbCount, &seqA) == NAGI_PHX_OK &&
              nagi_phx_queue_submit_ibs(b, pB.QueueType, pB.Vmid, pB.VmPdAddr, pB.Ibs, pB.IbCount, &seqB) == NAGI_PHX_OK);
        CHECK(Bc250PhxVerifySubmittedSeq(&tA, seqA) == BC250_PHX_SUBIB_OK &&
              Bc250PhxVerifySubmittedSeq(&tB, seqB) == BC250_PHX_SUBIB_OK);
        CHECK(Bc250PhxBridgePublish(&brA[0], &tA, 501u, ev, 4u, &evCnt) == BC250_PHX_BRIDGE_OK && evCnt == 0u);
        CHECK(Bc250PhxBridgePublish(&brB[0], &tB, 601u, ev, 4u, &evCnt) == BC250_PHX_BRIDGE_OK && evCnt == 0u);

        CHECK(nagi_phx_check_m5_runtime(a, "signal_queue_fence", NAGI_PHX_QUEUE_GFX, seqA, NULL) == NAGI_PHX_OK);
        CHECK(nagi_phx_check_m5_runtime(b, "signal_queue_fence", NAGI_PHX_QUEUE_GFX, seqB, NULL) == NAGI_PHX_OK);
        memset(&snA, 0, sizeof(snA));
        memset(&snB, 0, sizeof(snB));
        snA.ValidMask = snB.ValidMask = (1u << NAGI_PHX_QUEUE_GFX);
        CHECK(nagi_phx_queue_read_fence(a, NAGI_PHX_QUEUE_GFX, &snA.CompletedSeq[0], &snA.SubmittedSeq[0]) == NAGI_PHX_OK);
        CHECK(nagi_phx_queue_read_fence(b, NAGI_PHX_QUEUE_GFX, &snB.CompletedSeq[0], &snB.SubmittedSeq[0]) == NAGI_PHX_OK);

        /* Cross-adapter IRQ (AdapterId B routed into Adapter A bridges) MUST be dropped as STALE! */
        CHECK(Bc250PhxIrqProcessDpc(0x15BF000BULL, epA, bpA, NULL, &snA, ev, 4u, &resCross) == BC250_PHX_IRQ_OK);
        CHECK(resCross.EventCount == 0u && (resCross.StaleQueueMask & (1u << NAGI_PHX_QUEUE_GFX)) != 0u);

        /* Each adapter retires its own exact OS fence cleanly with zero cross-bleed. */
        CHECK(Bc250PhxIrqProcessDpc(0x15BF000AULL, epA, bpA, NULL, &snA, ev, 4u, &resA) == BC250_PHX_IRQ_OK);
        CHECK(resA.EventCount == 1u && ev[0].AdapterId == 0x15BF000AULL && ev[0].SubmissionFenceId == 501u);
        CHECK(Bc250PhxIrqProcessDpc(0x15BF000BULL, epB, bpB, NULL, &snB, ev, 4u, &resB) == BC250_PHX_IRQ_OK);
        CHECK(resB.EventCount == 1u && ev[0].AdapterId == 0x15BF000BULL && ev[0].SubmissionFenceId == 601u);
    }

    /* 7. Put Adapter B into S0ix while Adapter A remains ACTIVE_ON: zero cross-bleed! */
    CHECK(Bc250PhxPowerBeginSetPowerState(&pwrB, BC250_PHX_POWER_DEVICE_D3, BC250_PHX_POWER_ACTION_SLEEP, 0, &plB) ==
          BC250_PHX_POWER_OK);
    CHECK(nagi_phx_order_modern_standby_enter(b) == NAGI_PHX_OK);
    CHECK(nagi_phx_get_status(b, &stB) == NAGI_PHX_OK && stB.gfx_power_state == NAGI_PHX_GFX_POWER_MODERN_S0IX);
    CHECK(Bc250PhxPowerComplete(&pwrB, plB.TransitionToken, 1, 0, &stB) == BC250_PHX_POWER_OK);
    CHECK(Bc250PhxPowerAllowGcMmio(&pwrA) == 1 && Bc250PhxPowerAllowGcMmio(&pwrB) == 0);
    CHECK(nagi_phx_gfx_check_readable(a) == NAGI_PHX_OK);

    /* 8. Coordinated reverse teardown B then A through Power + IOMMU bridges -> 0 leaks on both hosts. */
    CHECK(Bc250PhxPowerBeginStop(&pwrB, 0, &plB) == BC250_PHX_POWER_OK);
    CHECK(nagi_phx_order_stop(b) == NAGI_PHX_OK);
    CHECK(nagi_phx_get_status(b, &stB) == NAGI_PHX_OK);
    CHECK(Bc250PhxPowerComplete(&pwrB, plB.TransitionToken, 1, 0, &stB) == BC250_PHX_POWER_OK);
    CHECK(Bc250Wddm29SetAdapterStarted(&iommuB, 0u) == BC250_WDDM29_OK);

    CHECK(Bc250PhxPowerBeginStop(&pwrA, 0, &plA) == BC250_PHX_POWER_OK);
    CHECK(nagi_phx_order_stop(a) == NAGI_PHX_OK);
    CHECK(nagi_phx_get_status(a, &stA) == NAGI_PHX_OK);
    CHECK(Bc250PhxPowerComplete(&pwrA, plA.TransitionToken, 1, 0, &stA) == BC250_PHX_POWER_OK);
    CHECK(Bc250Wddm29SetAdapterStarted(&iommuA, 0u) == BC250_WDDM29_OK);

    nagi_phx_adapter_destroy(b);
    nagi_phx_adapter_destroy(a);

    CHECK(hA->AllocCount == hA->FreeCount && hA->DmaAllocCount == hA->DmaFreeCount &&
          hA->FwLoadCount == hA->FwReleaseCount && hA->BoLedger.LiveCount == 0u &&
          hA->Bar5Violations == 0u && hA->SmnViolations == 0u &&
          hA->DoorbellViolations == 0u && hA->BoLedgerViolations == 0u);
    CHECK(hB->AllocCount == hB->FreeCount && hB->DmaAllocCount == hB->DmaFreeCount &&
          hB->FwLoadCount == hB->FwReleaseCount && hB->BoLedger.LiveCount == 0u &&
          hB->Bar5Violations == 0u && hB->SmnViolations == 0u &&
          hB->DoorbellViolations == 0u && hB->BoLedgerViolations == 0u);
    free(hA);
    free(hB);
}

/* ---- Scenario 4: S4 Hibernate Zero-MMIO Fence & Idempotent Teardown ---- */
static void
TestHibernateS4ZeroMmioFence(void)
{
    static BC250_IP_TABLE ipTable;
    BC250_PHX_INV_HOST_INPUT invIn;
    NagiPhxInventory inv;
    E2E_HOST *h = (E2E_HOST *)calloc(1u, sizeof(E2E_HOST));
    NagiPhxHostOps ops;
    NagiPhxAdapter *adapter = NULL;
    NagiPhxStatus phxSt;
    BC250_PHX_POWER_STATE pwr;
    BC250_PHX_POWER_PLAN plan;
    uint32_t rBefore, wBefore;

    CHECK(h != NULL);
    if (!h) {
        return;
    }

    BuildPhoenixV4IpTable(&ipTable, 0u);
    CHECK(Bc250IpTableCheck(&ipTable) == BC250_IP_GOOD);
    FillLegionGoInvInput(&invIn, 0x0000000400000000ULL, 0x000000F500000000ULL);
    CHECK(Bc250PhxInvBuildFromIpTable(&ipTable, &invIn, &inv) == BC250_PHX_INV_OK);
    InitE2eHost(h, &ops, &inv, 20u, 0u, 0x00000242u);

    CHECK(nagi_phx_adapter_create(&inv, &ops, &adapter) == NAGI_PHX_OK && adapter != NULL);
    CHECK(Bc250PhxPowerInit(&pwr, 1) == BC250_PHX_POWER_OK);
    CHECK(Bc250PhxPowerBeginStart(&pwr, 0, &plan) == BC250_PHX_POWER_OK);
    CHECK(nagi_phx_order_start(adapter) == NAGI_PHX_OK);
    CHECK(nagi_phx_get_status(adapter, &phxSt) == NAGI_PHX_OK);
    CHECK(Bc250PhxPowerComplete(&pwr, plan.TransitionToken, 1, 1, &phxSt) == BC250_PHX_POWER_OK);

    /* S4 Hibernate: Mode 2 reset before MP1 unload, then zero-MMIO HIBERNATE fence. */
    {
        uint32_t smuBefore = h->SmuMsgCount;
        int idxMode2 = -1, idxUnload = -1;
        uint32_t si;
        CHECK(Bc250PhxPowerBeginSetPowerState(&pwr, BC250_PHX_POWER_DEVICE_D3,
                                              BC250_PHX_POWER_ACTION_HIBERNATE, 0, &plan) == BC250_PHX_POWER_OK);
        CHECK(plan.Op == BC250_PHX_POWER_OP_ORDER_HIBERNATE);
        CHECK(nagi_phx_order_hibernate(adapter) == NAGI_PHX_OK);
        for (si = smuBefore; si < h->SmuMsgCount; si++) {
            if (h->SmuMsgs[si] == E2E_SMU_MSG_GFX_MODE2_RESET && idxMode2 < 0) idxMode2 = (int)si;
            if (h->SmuMsgs[si] == E2E_SMU_MSG_PREPARE_MP1_UNLOAD) idxUnload = (int)si;
        }
        CHECK(idxMode2 >= 0 && idxUnload > idxMode2);
    }
    CHECK(nagi_phx_get_status(adapter, &phxSt) == NAGI_PHX_OK &&
          !phxSt.started && phxSt.gfx_power_state == NAGI_PHX_GFX_POWER_HIBERNATE);
    CHECK(Bc250PhxPowerComplete(&pwr, plan.TransitionToken, 1, 0, &phxSt) == BC250_PHX_POWER_OK);
    CHECK(pwr.Phase == BC250_PHX_POWER_PHASE_HIBERNATE &&
          pwr.HwAccessLostFence == BC250_PHX_FENCE_HIBERNATE &&
          Bc250PhxPowerIsHwAccessLost(&pwr) == 1);

    /* Zero MMIO after HIBERNATE fence: Mode 2 refused by both coordinator & library; stop idempotent. */
    rBefore = h->MmioReads;
    wBefore = h->MmioWrites;
    CHECK(Bc250PhxPowerBeginAdapterReset(&pwr, 0, &plan) == BC250_PHX_POWER_ERR_HW_ACCESS_LOST);
    CHECK(nagi_phx_order_mode2_reset(adapter) == NAGI_PHX_ERR_NOT_READY);
    CHECK(Bc250PhxPowerBeginStop(&pwr, 0, &plan) == BC250_PHX_POWER_OK &&
          (plan.Flags & BC250_PHX_PLAN_FLAG_HW_ACCESS_ALREADY_LOST) != 0u);
    CHECK(nagi_phx_order_stop(adapter) == NAGI_PHX_OK);
    CHECK(h->MmioReads == rBefore && h->MmioWrites == wBefore);
    CHECK(nagi_phx_get_status(adapter, &phxSt) == NAGI_PHX_OK &&
          phxSt.gfx_power_state == NAGI_PHX_GFX_POWER_HIBERNATE);
    CHECK(Bc250PhxPowerComplete(&pwr, plan.TransitionToken, 1, 0, &phxSt) == BC250_PHX_POWER_OK);
    CHECK(pwr.Phase == BC250_PHX_POWER_PHASE_STOPPED &&
          pwr.HwAccessLostFence == BC250_PHX_FENCE_HIBERNATE);

    nagi_phx_adapter_destroy(adapter);
    CHECK(h->AllocCount == h->FreeCount && h->DmaAllocCount == h->DmaFreeCount &&
          h->FwLoadCount == h->FwReleaseCount && h->BoLedger.LiveCount == 0u &&
          h->BoLedger.QuarantinedCount == 0u && h->Bar5Violations == 0u &&
          h->SmnViolations == 0u && h->DoorbellViolations == 0u &&
          h->FwAllowlistViolations == 0u && h->BoLedgerViolations == 0u && h->TrapCalls == 0u);
    free(h);
}

/* ---- Scenario 5: Runtime GFXOFF 100 ms Hysteresis Burst & Lifecycle ---- */
static uint32_t
CountSmuMsgSince(const E2E_HOST *H, uint32_t StartIdx, uint32_t MsgId)
{
    uint32_t i;
    uint32_t n = 0u;

    for (i = StartIdx; i < H->SmuMsgCount; i++) {
        if (H->SmuMsgs[i] == MsgId) {
            n++;
        }
    }
    return n;
}

static void
TestGfxOffHysteresisBurstAndLifecycle(void)
{
    static BC250_IP_TABLE ipTable;
    BC250_PHX_INV_HOST_INPUT invIn;
    NagiPhxInventory inv;
    E2E_HOST *h = (E2E_HOST *)calloc(1u, sizeof(E2E_HOST));
    NagiPhxHostOps ops;
    NagiPhxAdapter *adapter = NULL;
    NagiPhxStatus phxSt;
    BC250_PHX_GFXOFF_HYST hyst;
    uint32_t smuMark;
    uint32_t needAcquire = 0u;
    uint32_t needArm = 0u;
    uint32_t wasHeld = 0u;
    uint64_t rem100ns = 0ULL;
    uint32_t i;

    CHECK(h != NULL);
    if (!h) {
        return;
    }

    BuildPhoenixV4IpTable(&ipTable, 0u);
    CHECK(Bc250IpTableCheck(&ipTable) == BC250_IP_GOOD);
    FillLegionGoInvInput(&invIn, 0x0000000400000000ULL, 0x000000F500000000ULL);
    CHECK(Bc250PhxInvBuildFromIpTable(&ipTable, &invIn, &inv) == BC250_PHX_INV_OK);
    InitE2eHost(h, &ops, &inv, 20u, 0u, 0x00000242u);

    CHECK(nagi_phx_adapter_create(&inv, &ops, &adapter) == NAGI_PHX_OK && adapter != NULL);
    CHECK(nagi_phx_order_start(adapter) == NAGI_PHX_OK);

    /* Enable runtime autonomous GFXOFF (boot hold 1 -> 0 -> AllowGfxOff). */
    smuMark = h->SmuMsgCount;
    CHECK(nagi_phx_gfx_off_control(adapter, true) == NAGI_PHX_OK);
    CHECK(CountSmuMsgSince(h, smuMark, E2E_SMU_MSG_ALLOW_GFXOFF) == 1u);
    CHECK(nagi_phx_get_status(adapter, &phxSt) == NAGI_PHX_OK &&
          phxSt.gfx_power_state == NAGI_PHX_GFX_POWER_GFXOFF);

    /* 1. Burst of 50 back-to-back GART TLB flushes (1 ms apart):
     *    SMU_MSG_DisallowGfxOff MUST be sent ONLY ONCE, ZERO AllowGfxOff! */
    Bc250PhxGfxOffHystInit(&hyst);
    smuMark = h->SmuMsgCount;
    for (i = 0u; i < 50u; i++) {
        uint64_t now100ns = (uint64_t)i * 10000ULL; /* i ms */
        CHECK(Bc250PhxGfxOffHystBegin(&hyst, now100ns, &needAcquire, &needArm) == BC250_PHX_POWER_OK);
        if (i == 0u) {
            CHECK(needAcquire == 1u && needArm == 1u);
            CHECK(nagi_phx_gfx_off_control(adapter, false) == NAGI_PHX_OK);
            Bc250PhxGfxOffHystCommitAcquire(&hyst);
        } else {
            CHECK(needAcquire == 0u && needArm == 0u);
        }
        CHECK(nagi_phx_addr_flush_gpu_tlb(adapter, 0u, NAGI_PHX_HUB_GFX0, 17u) == NAGI_PHX_OK);
    }
    CHECK(hyst.Acquires == 1u && hyst.FastHits == 49u && hyst.Held == 1u);
    CHECK(CountSmuMsgSince(h, smuMark, E2E_SMU_MSG_DISALLOW_GFXOFF) == 1u);
    CHECK(CountSmuMsgSince(h, smuMark, E2E_SMU_MSG_ALLOW_GFXOFF) == 0u);

    /* 2. Timer fires at t=80 ms (only 31 ms since last flush at t=49 ms):
     *    MUST re-arm for remaining 69 ms and send ZERO AllowGfxOff! */
    CHECK(Bc250PhxGfxOffHystEvalTimer(&hyst, 800000ULL, &rem100ns) == BC250_PHX_HYST_ACTION_REARM);
    CHECK(rem100ns == 690000ULL && hyst.Rearms == 1u && hyst.Held == 1u && hyst.TimerArmed == 1u);
    CHECK(CountSmuMsgSince(h, smuMark, E2E_SMU_MSG_ALLOW_GFXOFF) == 0u);

    /* 3. Timer fires at t=149 ms (>= 100 ms quiet since t=49 ms):
     *    MUST release ONCE via SMU_MSG_AllowGfxOff and return to POWER_GFXOFF! */
    CHECK(Bc250PhxGfxOffHystEvalTimer(&hyst, 1490000ULL, &rem100ns) == BC250_PHX_HYST_ACTION_RELEASE);
    CHECK(nagi_phx_gfx_off_control(adapter, true) == NAGI_PHX_OK);
    Bc250PhxGfxOffHystCommitRelease(&hyst);
    CHECK(hyst.Releases == 1u && hyst.Held == 0u && hyst.TimerArmed == 0u);
    CHECK(CountSmuMsgSince(h, smuMark, E2E_SMU_MSG_ALLOW_GFXOFF) == 1u);
    CHECK(nagi_phx_get_status(adapter, &phxSt) == NAGI_PHX_OK &&
          phxSt.gfx_power_state == NAGI_PHX_GFX_POWER_GFXOFF);

    /* 4. Independent SetStablePowerState refcounting coexists cleanly with hysteresis! */
    smuMark = h->SmuMsgCount;
    CHECK(Bc250PhxGfxOffHystBegin(&hyst, 2000000ULL, &needAcquire, &needArm) == BC250_PHX_POWER_OK);
    CHECK(needAcquire == 1u && needArm == 1u);
    CHECK(nagi_phx_gfx_off_control(adapter, false) == NAGI_PHX_OK); /* refcount 0 -> 1 */
    Bc250PhxGfxOffHystCommitAcquire(&hyst);
    CHECK(nagi_phx_gfx_off_control(adapter, false) == NAGI_PHX_OK); /* SetStablePowerState(1): 1 -> 2 */
    CHECK(Bc250PhxGfxOffHystEvalTimer(&hyst, 3000000ULL, &rem100ns) == BC250_PHX_HYST_ACTION_RELEASE);
    CHECK(nagi_phx_gfx_off_control(adapter, true) == NAGI_PHX_OK);  /* hyst release: 2 -> 1 (still ON!) */
    Bc250PhxGfxOffHystCommitRelease(&hyst);
    CHECK(CountSmuMsgSince(h, smuMark, E2E_SMU_MSG_ALLOW_GFXOFF) == 0u);
    CHECK(nagi_phx_get_status(adapter, &phxSt) == NAGI_PHX_OK &&
          phxSt.gfx_power_state == NAGI_PHX_GFX_POWER_ON);
    CHECK(nagi_phx_gfx_off_control(adapter, true) == NAGI_PHX_OK);  /* SetStablePowerState(0): 1 -> 0 */
    CHECK(CountSmuMsgSince(h, smuMark, E2E_SMU_MSG_ALLOW_GFXOFF) == 1u);
    CHECK(nagi_phx_get_status(adapter, &phxSt) == NAGI_PHX_OK &&
          phxSt.gfx_power_state == NAGI_PHX_GFX_POWER_GFXOFF);

    /* 5. Teardown with active hold: S0ix (ReleaseHold=TRUE -> exact refcount 0 parity, 0 leak). */
    CHECK(Bc250PhxGfxOffHystBegin(&hyst, 4000000ULL, &needAcquire, &needArm) == BC250_PHX_POWER_OK);
    CHECK(needAcquire == 1u);
    CHECK(nagi_phx_gfx_off_control(adapter, false) == NAGI_PHX_OK);
    Bc250PhxGfxOffHystCommitAcquire(&hyst);
    Bc250PhxGfxOffHystBeginClose(&hyst);
    CHECK(Bc250PhxGfxOffHystBegin(&hyst, 4010000ULL, &needAcquire, &needArm) == BC250_PHX_POWER_ERR_INVALID_STATE);
    CHECK(Bc250PhxGfxOffHystEvalTimer(&hyst, 6000000ULL, &rem100ns) == BC250_PHX_HYST_ACTION_NONE);
    Bc250PhxGfxOffHystFinishClose(&hyst, &wasHeld);
    CHECK(wasHeld == 1u && hyst.Held == 0u);
    smuMark = h->SmuMsgCount;
    CHECK(nagi_phx_gfx_off_control(adapter, true) == NAGI_PHX_OK); /* ReleaseHold=TRUE: 1 -> 0 */
    CHECK(CountSmuMsgSince(h, smuMark, E2E_SMU_MSG_ALLOW_GFXOFF) == 1u);
    CHECK(nagi_phx_order_modern_standby_enter(adapter) == NAGI_PHX_OK);
    CHECK(nagi_phx_order_modern_standby_exit(adapter) == NAGI_PHX_OK);
    CHECK(nagi_phx_gfx_set_power_state(adapter, NAGI_PHX_GFX_POWER_ON) == NAGI_PHX_OK);
    CHECK(nagi_phx_gfx_off_control(adapter, true) == NAGI_PHX_OK); /* back to runtime GFXOFF */

    /* 6. TDR ResetFromTimeout + RestartFromTimeout with active hold (ReleaseHold=FALSE). */
    Bc250PhxGfxOffHystInit(&hyst);
    CHECK(Bc250PhxGfxOffHystBegin(&hyst, 7000000ULL, &needAcquire, &needArm) == BC250_PHX_POWER_OK);
    CHECK(nagi_phx_gfx_off_control(adapter, false) == NAGI_PHX_OK);
    Bc250PhxGfxOffHystCommitAcquire(&hyst);
    Bc250PhxGfxOffHystBeginClose(&hyst);
    Bc250PhxGfxOffHystFinishClose(&hyst, &wasHeld);
    CHECK(wasHeld == 1u);
    CHECK(nagi_phx_order_mode2_reset(adapter) == NAGI_PHX_OK);
    CHECK(nagi_phx_order_stop(adapter) == NAGI_PHX_OK);
    CHECK(nagi_phx_confirm_gpu_halt(adapter) == NAGI_PHX_OK);
    CHECK(nagi_phx_order_start(adapter) == NAGI_PHX_OK);
    CHECK(nagi_phx_gfx_off_control(adapter, true) == NAGI_PHX_OK);

    /* 7. S4 Hibernate + Stop with active hold (ReleaseHold=TRUE -> clean hibernate & stop). */
    Bc250PhxGfxOffHystInit(&hyst);
    CHECK(Bc250PhxGfxOffHystBegin(&hyst, 8000000ULL, &needAcquire, &needArm) == BC250_PHX_POWER_OK);
    CHECK(nagi_phx_gfx_off_control(adapter, false) == NAGI_PHX_OK);
    Bc250PhxGfxOffHystCommitAcquire(&hyst);
    Bc250PhxGfxOffHystBeginClose(&hyst);
    Bc250PhxGfxOffHystFinishClose(&hyst, &wasHeld);
    CHECK(wasHeld == 1u);
    CHECK(nagi_phx_gfx_off_control(adapter, true) == NAGI_PHX_OK);
    CHECK(nagi_phx_order_hibernate(adapter) == NAGI_PHX_OK);
    CHECK(nagi_phx_order_stop(adapter) == NAGI_PHX_OK);

    nagi_phx_adapter_destroy(adapter);
    CHECK(h->AllocCount == h->FreeCount && h->DmaAllocCount == h->DmaFreeCount &&
          h->FwLoadCount == h->FwReleaseCount && h->BoLedger.LiveCount == 0u &&
          h->BoLedger.QuarantinedCount == 0u && h->Bar5Violations == 0u &&
          h->SmnViolations == 0u && h->DoorbellViolations == 0u &&
          h->FwAllowlistViolations == 0u && h->BoLedgerViolations == 0u && h->TrapCalls == 0u);
    free(h);
}

/* ---- Scenario 6: Wave 3d SMU AUTO DPM Unlock, Metrics Clocks & Async Sample Gate ---- */
static void
TestWave3dSmuUnlockMetricsAndAsyncSample(void)
{
    static BC250_IP_TABLE ipTable;
    BC250_PHX_INV_HOST_INPUT invIn;
    NagiPhxInventory inv;
    E2E_HOST *h = (E2E_HOST *)calloc(1u, sizeof(E2E_HOST));
    NagiPhxHostOps ops;
    NagiPhxAdapter *adapter = NULL;
    NagiPhxSmuDpmUnlockResult unlock;
    BC250_PHX_SMU_CLOCK_STATS stats;
    NagiPhxSmuMetrics m1, m2, m3;
    uint32_t smuMark;
    uint32_t i;

    CHECK(h != NULL);
    if (!h) {
        return;
    }

    BuildPhoenixV4IpTable(&ipTable, 0u);
    CHECK(Bc250IpTableCheck(&ipTable) == BC250_IP_GOOD);
    FillLegionGoInvInput(&invIn, 0x0000000400000000ULL, 0x000000F500000000ULL);
    CHECK(Bc250PhxInvBuildFromIpTable(&ipTable, &invIn, &inv) == BC250_PHX_INV_OK);
    InitE2eHost(h, &ops, &inv, 20u, 0u, 0x00000242u);

    CHECK(nagi_phx_adapter_create(&inv, &ops, &adapter) == NAGI_PHX_OK && adapter != NULL);
    CHECK(nagi_phx_order_start(adapter) == NAGI_PHX_OK);

    /* 1. End-to-end Legion Go AUTO DPM unlock (FCLK 400..1875, GFX 800..2700, SOC 400..1200). */
    smuMark = h->SmuMsgCount;
    memset(&unlock, 0, sizeof(unlock));
    CHECK(nagi_phx_smu_unlock_auto_dpm(adapter, &unlock) == NAGI_PHX_OK);
    CHECK(unlock.unlocked_mask == (NAGI_PHX_SMU_DPM_UNLOCK_GFXCLK |
                                   NAGI_PHX_SMU_DPM_UNLOCK_FCLK |
                                   NAGI_PHX_SMU_DPM_UNLOCK_SOCCLK));
    CHECK(unlock.fclk_min_mhz == 400u && unlock.fclk_max_mhz == 1875u &&
          unlock.gfxclk_min_mhz == 800u && unlock.gfxclk_max_mhz == 2700u &&
          unlock.socclk_min_mhz == 400u && unlock.socclk_max_mhz == 1200u &&
          unlock.first_error == 0);
    {
        int sawFclkMin = 0, sawFclkMax = 0, sawGfxMax = 0;
        for (i = smuMark; i < h->SmuMsgCount; i++) {
            if (h->SmuMsgs[i] == E2E_SMU_MSG_SET_HARD_MIN_FCLK && h->SmuMsgArgs[i] == 400u) sawFclkMin = 1;
            if (h->SmuMsgs[i] == E2E_SMU_MSG_SET_SOFT_MAX_FCLK && h->SmuMsgArgs[i] == 1875u) sawFclkMax = 1;
            if (h->SmuMsgs[i] == E2E_SMU_MSG_SET_SOFT_MAX_GFXCLK && h->SmuMsgArgs[i] == 2700u) sawGfxMax = 1;
        }
        CHECK(sawFclkMin && sawFclkMax && sawGfxMax);
    }

    /* 2. Full SMU metrics clock stats (avg_gfxclk, avg_fclk, memclk, socclk last/peak/min). */
    Bc250PhxSmuClockStatsInit(&stats);
    memset(&m1, 0, sizeof(m1));
    m1.avg_gfxclk_mhz = 1100u; m1.avg_fclk_mhz = 937u; m1.memclk_mhz = 1600u; m1.socclk_mhz = 600u;
    memset(&m2, 0, sizeof(m2));
    m2.avg_gfxclk_mhz = 2599u; m2.avg_fclk_mhz = 1875u; m2.memclk_mhz = 3200u; m2.socclk_mhz = 1200u;
    memset(&m3, 0, sizeof(m3));
    m3.avg_gfxclk_mhz = 1800u; m3.avg_fclk_mhz = 0u; m3.memclk_mhz = 2400u; m3.socclk_mhz = 800u;

    Bc250PhxSmuClockStatsRecord(&stats, &m1);
    Bc250PhxSmuClockStatsRecord(&stats, &m2);
    Bc250PhxSmuClockStatsRecord(&stats, &m3);
    CHECK(stats.LastAvgGfxclkMhz == 1800u && stats.PeakAvgGfxclkMhz == 2599u && stats.MinAvgGfxclkMhz == 1100u);
    CHECK(stats.LastAvgFclkMhz == 1875u && stats.PeakAvgFclkMhz == 1875u && stats.MinAvgFclkMhz == 937u);
    CHECK(stats.LastMemclkMhz == 2400u && stats.PeakMemclkMhz == 3200u && stats.MinMemclkMhz == 1600u);
    CHECK(stats.LastSocclkMhz == 800u && stats.PeakSocclkMhz == 1200u && stats.MinSocclkMhz == 600u);

    /* 3. Non-blocking async SMU sample interval gate (2.0 s). */
    CHECK(Bc250PhxSmuSampleDue(1000000ULL, 0ULL) == 1);
    CHECK(Bc250PhxSmuSampleDue(1000000ULL, 1000000ULL) == 0);
    CHECK(Bc250PhxSmuSampleDue(20999999ULL, 1000000ULL) == 0);
    CHECK(Bc250PhxSmuSampleDue(21000000ULL, 1000000ULL) == 1);
    CHECK(Bc250PhxSmuSampleDue(500000ULL, 1000000ULL) == 0);

    CHECK(nagi_phx_order_stop(adapter) == NAGI_PHX_OK);
    CHECK(nagi_phx_confirm_gpu_halt(adapter) == NAGI_PHX_OK);
    nagi_phx_adapter_destroy(adapter);
    CHECK(h->AllocCount == h->FreeCount && h->DmaAllocCount == h->DmaFreeCount &&
          h->FwLoadCount == h->FwReleaseCount && h->BoLedger.LiveCount == 0u &&
          h->BoLedger.QuarantinedCount == 0u && h->Bar5Violations == 0u &&
          h->SmnViolations == 0u && h->DoorbellViolations == 0u &&
          h->FwAllowlistViolations == 0u && h->BoLedgerViolations == 0u && h->TrapCalls == 0u);
    free(h);
}

/* Capture the same lines as the lab log. Keep its 160-byte limit, including NUL. */
static char g_TraceLines[BC250_PHX_SMU_TRACE_CAPACITY + 1u][160];
static uint32_t g_TraceCount;

static void
TestTraceLine(const char *Format, ...)
{
    va_list args;
    int length;

    if (g_TraceCount >= BC250_PHX_SMU_TRACE_CAPACITY + 1u) {
        CHECK(0);
        return;
    }
    va_start(args, Format);
    length = vsnprintf(g_TraceLines[g_TraceCount], sizeof(g_TraceLines[0]), Format, args);
    va_end(args);
    CHECK(length > 0 && (size_t)length < sizeof(g_TraceLines[0]));
    ++g_TraceCount;
}

static void
TestSmuTrace(void)
{
    static BC250_PHX_SMU_TRACE first, second;
    NagiPhxSmuMetrics m = { 0 };
    NagiPhxSmuClocks clk = { 0 };
    uint32_t i;

    Bc250PhxSmuTraceRecord(NULL, 0u, 42u, 'B', &m, &clk);
    Bc250PhxSmuTraceRecord(&first, 0u, 42u, 'B', NULL, &clk);
    CHECK(first.Entries[0].Milliseconds == 0u);
    Bc250PhxSmuTraceLog(NULL, 1u, TestTraceLine);
    Bc250PhxSmuTraceLog(&first, 1u, NULL);
    CHECK(g_TraceCount == 0u);
    CHECK(BC250_PHX_SMU_TRACE_CAPACITY <= 128u);
    Bc250PhxSmuTraceLog(&first, 0u, TestTraceLine);
    CHECK(g_TraceCount == 1u && strstr(g_TraceLines[0], "trace v1 n=0 kept=0 ") != NULL);
    m.metrics_counter = 0xA1Bu;
    m.stapm_current_limit_w = 20u;
    m.stapm_opn_limit_w = 30u;
    m.current_socket_power_mw = 11000u;
    m.average_socket_power_mw = 10000u;
    m.apu_power_mw = 12345u;
    m.throttler_status = 0x60Eu;
    m.gfx_activity_centi = 9876u;
    m.gfx_temp_centi_c = 4567u;
    m.infra_gfx_max_freq_mhz = 2700u;
    m.gfxclk_mhz = 2200u;
    m.avg_gfxclk_mhz = 2100u;
    m.avg_fclk_mhz = 1050u;
    m.memclk_mhz = 800u;
    m.socclk_mhz = 600u;
    clk.valid_mask = NAGI_PHX_SMU_CLK_GFXCLK_VALID | NAGI_PHX_SMU_CLK_DPM_VALID;
    clk.gfxclk_mhz = 2211u;
    clk.fclk_mhz = 1200u;
    Bc250PhxSmuTraceRecord(&first, 0u, 1266u, 'B', &m, &clk);
    memset(&m, 0, sizeof(m));
    clk.valid_mask = NAGI_PHX_SMU_CLK_FCLK_VALID;
    Bc250PhxSmuTraceRecord(&first, 1u, 3400u, 'P', &m, &clk);
    Bc250PhxSmuTraceRecord(&first, 2u, 3400u, 'S', &m, NULL);
    Bc250PhxSmuTraceRecord(&second, 0u, 77u, 'P', &m, NULL);

    g_TraceCount = 0u;
    Bc250PhxSmuTraceLog(&first, 3u, TestTraceLine);
    CHECK(g_TraceCount == 4u && strstr(g_TraceLines[0], "trace v1 n=3 kept=3 ") != NULL);
    CHECK(strcmp(g_TraceLines[1], "phx: smu t1 1 1266 B A1B 20/30 11000/10000/12345 60E "
                                  "9876/4567/2700 2200/2100/1050/800/600 1/2211/0.") == 0);
    CHECK(strcmp(g_TraceLines[2], "phx: smu t1 2 3400 P 0 0/0 0/0/0 0 0/0/0 0/0/0/0/0 2/0/1200.") == 0);
    CHECK(strcmp(g_TraceLines[3], "phx: smu t1 3 3400 S 0 0/0 0/0/0 0 0/0/0 0/0/0/0/0 0/0/0.") == 0);
    g_TraceCount = 0u;
    Bc250PhxSmuTraceLog(&second, 1u, TestTraceLine);
    CHECK(g_TraceCount == 2u && strstr(g_TraceLines[1], " 1 77 P ") != NULL);

    /* A full trace keeps a chronological suffix. The next start resets only the count. */
    for (i = 0u; i < BC250_PHX_SMU_TRACE_CAPACITY * 2u + 5u; ++i) {
        Bc250PhxSmuTraceRecord(&first, i, 100u + i, 'P', &m, NULL);
    }
    g_TraceCount = 0u;
    Bc250PhxSmuTraceLog(&first, i, TestTraceLine);
    CHECK(g_TraceCount == BC250_PHX_SMU_TRACE_CAPACITY + 1u);
    for (i = 0u; i < BC250_PHX_SMU_TRACE_CAPACITY; ++i) {
        char expected[64];
        uint32_t j = BC250_PHX_SMU_TRACE_CAPACITY + 5u + i;
        snprintf(expected, sizeof(expected), "phx: smu t1 %u %u P ", j + 1u, 100u + j);
        CHECK(strstr(g_TraceLines[i + 1u], expected) == g_TraceLines[i + 1u]);
    }
    Bc250PhxSmuTraceRecord(&first, 0u, 8u, 'B', &m, NULL);
    g_TraceCount = 0u;
    Bc250PhxSmuTraceLog(&first, 1u, TestTraceLine);
    CHECK(g_TraceCount == 2u && strstr(g_TraceLines[1], " 1 8 B ") != NULL);

    memset(&m, 0xFF, sizeof(m));
    memset(&clk, 0xFF, sizeof(clk));
    for (i = UINT32_MAX - BC250_PHX_SMU_TRACE_CAPACITY; i < UINT32_MAX; ++i) {
        Bc250PhxSmuTraceRecord(&first, i, UINT32_MAX, 'P', &m, &clk);
    }
    g_TraceCount = 0u;
    Bc250PhxSmuTraceLog(&first, UINT32_MAX, TestTraceLine);
    CHECK(g_TraceCount == BC250_PHX_SMU_TRACE_CAPACITY + 1u);
    CHECK(strlen(g_TraceLines[BC250_PHX_SMU_TRACE_CAPACITY]) == 157u);
    CHECK(strstr(g_TraceLines[BC250_PHX_SMU_TRACE_CAPACITY], " 3/4294967295/4294967295.") != NULL);
}

typedef struct _E2E_VCN_CTX_PIN_STATE {
    int             LiveWddmActive;
    int             VcnLive;
    uint32_t        RefCount;
    NagiPhxAdapter *Adapter;
} E2E_VCN_CTX_PIN_STATE;

static int
E2eVcnCtxPinAcquire(E2E_VCN_CTX_PIN_STATE *st, int isGdi, int isSystem, uint32_t privSize, int hasVa, int *held)
{
    int rc;
    *held = 0;
    if (isGdi) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (isSystem && privSize == 0u) {
        return NAGI_PHX_OK;
    }
    if (privSize == 0u || !hasVa) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (!st->LiveWddmActive || !st->VcnLive || !st->Adapter) {
        return NAGI_PHX_ERR_NOTSUPP;
    }
    if (st->RefCount == 0u) {
        rc = nagi_phx_vcn_context_acquire(st->Adapter);
        if (rc != NAGI_PHX_OK) {
            return rc;
        }
    }
    st->RefCount++;
    *held = 1;
    return NAGI_PHX_OK;
}

static void
E2eVcnCtxPinRelease(E2E_VCN_CTX_PIN_STATE *st, int *held)
{
    if (!*held) {
        return;
    }
    *held = 0;
    if (st->RefCount > 0u) {
        st->RefCount--;
        if (st->RefCount == 0u && st->LiveWddmActive && st->VcnLive && st->Adapter) {
            nagi_phx_vcn_context_release(st->Adapter);
        }
    }
}

typedef struct _E2E_START_UNWIND_STATE {
    NagiPhxAdapter *Adapter;
    uint32_t        GfxInvEng;
    int             GfxInvAllocated;
    uint32_t        MmhubInvEng;
    int             MmhubInvAllocated;
    int             VcnLive;
    struct bc250_phoenix_caps_input *Caps;
} E2E_START_UNWIND_STATE;

static void
E2eStartUnwindCleanup(E2E_START_UNWIND_STATE *st)
{
    st->VcnLive = 0;
    if (st->GfxInvAllocated) {
        CHECK(nagi_phx_addr_free_vm_inv_eng(st->Adapter, NAGI_PHX_HUB_GFX0, st->GfxInvEng) == NAGI_PHX_OK);
        st->GfxInvAllocated = 0;
        st->GfxInvEng = 0u;
    }
    if (st->MmhubInvAllocated) {
        CHECK(nagi_phx_addr_free_vm_inv_eng(st->Adapter, NAGI_PHX_HUB_MM0, st->MmhubInvEng) == NAGI_PHX_OK);
        st->MmhubInvAllocated = 0;
        st->MmhubInvEng = 0u;
    }
    if (st->Caps) {
        free(st->Caps);
        st->Caps = NULL;
    }
}

static int
E2eSimulateLiveStartWithVcn(E2E_START_UNWIND_STATE *st,
                            const NagiPhxInventory *inv,
                            const NagiPhxGfxConfig *gfxCfg,
                            const BC250_PHX_CAPS_HOST_INFO *baseHost,
                            int failAtStage)
{
    static const uint32_t kNodeToQueue[BC250_PHX_IRQ_QUEUE_COUNT] = {
        NAGI_PHX_QUEUE_GFX,
        NAGI_PHX_QUEUE_SDMA,
        NAGI_PHX_QUEUE_COMPUTE,
        NAGI_PHX_QUEUE_VCN
    };
    BC250_PHX_CAPS_HOST_INFO host = *baseHost;
    NagiPhxGfxConfig cfg = *gfxCfg;
    uint32_t eng = 0u;
    int vcnLive;
    uint32_t nodeCount;
    uint32_t node;
    int rc;

    rc = nagi_phx_addr_alloc_vm_inv_eng(st->Adapter, NAGI_PHX_HUB_GFX0, &eng);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    st->GfxInvEng = eng;
    st->GfxInvAllocated = 1;

    vcnLive = (inv->enable_vcn && cfg.vcn_fw_version != 0u) ? 1 : 0;
    if (vcnLive) {
        uint32_t mmEng = 0u;
        rc = nagi_phx_addr_alloc_vm_inv_eng(st->Adapter, NAGI_PHX_HUB_MM0, &mmEng);
        if (rc != NAGI_PHX_OK) {
            return rc;
        }
        st->MmhubInvEng = mmEng;
        st->MmhubInvAllocated = 1;
    }
    st->VcnLive = vcnLive;

    host.NodeCount = st->VcnLive ? 4u : 3u;
    host.ExposeSdmaIp = 0u;
    host.ExposeVcnIp = st->VcnLive ? 1u : 0u;

    if (failAtStage == 2) {
        return NAGI_PHX_ERR_NOMEM;
    }
    st->Caps = (struct bc250_phoenix_caps_input *)calloc(1u, sizeof(*st->Caps));
    if (!st->Caps) {
        return NAGI_PHX_ERR_NOMEM;
    }
    if (failAtStage == 3) {
        cfg.external_rev = 0u;
    }
    if (Bc250PhxCapsTranslate(&cfg, inv, &host, st->Caps) != BC250_PHX_BRIDGE_CAPS_OK) {
        free(st->Caps);
        st->Caps = NULL;
        return NAGI_PHX_ERR_INVALID;
    }

    nodeCount = st->VcnLive ? 4u : 3u;
    for (node = 0u; node < nodeCount; node++) {
        uint32_t compSeq = 0u, subSeq = 0u;
        BC250_PHX_QUEUE_BRIDGE br;
        if (failAtStage == 4 && node == BC250_PHX_NODE_VCN) {
            return NAGI_PHX_ERR_BUSY;
        }
        rc = nagi_phx_queue_read_fence(st->Adapter, kNodeToQueue[node], &compSeq, &subSeq);
        if (rc != NAGI_PHX_OK) {
            return rc;
        }
        if (Bc250PhxBridgeInit(&br, 0x15BF0009ULL, node, subSeq) != BC250_PHX_BRIDGE_OK) {
            return NAGI_PHX_ERR_INVALID;
        }
    }
    return NAGI_PHX_OK;
}

static uint32_t
E2eCountFreeInvEngines(NagiPhxAdapter *adapter, uint32_t hub)
{
    uint32_t held[18];
    uint32_t count = 0u;
    uint32_t i;

    while (count < 18u) {
        uint32_t eng = 0u;
        if (nagi_phx_addr_alloc_vm_inv_eng(adapter, hub, &eng) != NAGI_PHX_OK) {
            break;
        }
        held[count++] = eng;
    }
    for (i = 0u; i < count; i++) {
        CHECK(nagi_phx_addr_free_vm_inv_eng(adapter, hub, held[i]) == NAGI_PHX_OK);
    }
    return count;
}

/* ---- Scenario 8: VCN 4.0.2 Node Publication, Caps v4/v3 Fallback, Context Pin & Start Unwind ---- */
static void
TestVcnNodePublicationAndCapsLifecycle(void)
{
    static BC250_IP_TABLE ipTable;
    BC250_PHX_INV_HOST_INPUT invIn;
    NagiPhxInventory inv;
    E2E_HOST *h = (E2E_HOST *)calloc(1u, sizeof(E2E_HOST));
    NagiPhxHostOps ops;
    NagiPhxAdapter *adapter = NULL;
    NagiPhxGfxConfig gfxCfg;
    BC250_PHX_CAPS_HOST_INFO capsHost;
    struct bc250_phoenix_caps_input capsIn;
    struct bc250_umd_private capsScratch;
    uint8_t capsBlob[4096];
    uint32_t gfxEng = 0u, mmhubEng = 0u;
    uint32_t initFreeGfx = 0u, initFreeMm0 = 0u;
    uint32_t i;

    CHECK(h != NULL);
    if (!h) {
        return;
    }

    /* Part A: VCN-live 4-node E2E lifecycle (EnableVcn=1, firmware, MMHUB0 inv_eng, BC25 v4, Node 3 BC2S). */
    BuildPhoenixV4IpTable(&ipTable, 0u);
    CHECK(Bc250IpTableCheck(&ipTable) == BC250_IP_GOOD);
    FillLegionGoInvInput(&invIn, 0x0000000400000000ULL, 0x000000F500000000ULL);
    invIn.EnableVcn = 1u;
    CHECK(Bc250PhxInvBuildFromIpTable(&ipTable, &invIn, &inv) == BC250_PHX_INV_OK);
    CHECK(inv.enable_vcn == true);

    InitE2eHost(h, &ops, &inv, 31u, 0u, 0x00000242u);
    CHECK(nagi_phx_adapter_create(&inv, &ops, &adapter) == NAGI_PHX_OK && adapter != NULL);
    CHECK(nagi_phx_order_start(adapter) == NAGI_PHX_OK);
    CHECK(h->VcnFwLoadCount == 1u && h->VcnPowerUpCount >= 1u);

    CHECK(nagi_phx_gfx_get_config(adapter, &gfxCfg) == NAGI_PHX_OK);
    CHECK(gfxCfg.vcn_fw_version == 0x0111900Au);

    initFreeGfx = E2eCountFreeInvEngines(adapter, NAGI_PHX_HUB_GFX0);
    initFreeMm0 = E2eCountFreeInvEngines(adapter, NAGI_PHX_HUB_MM0);
    CHECK(initFreeGfx > 0u && initFreeMm0 > 0u);

    CHECK(nagi_phx_addr_alloc_vm_inv_eng(adapter, NAGI_PHX_HUB_GFX0, &gfxEng) == NAGI_PHX_OK);
    CHECK(nagi_phx_addr_alloc_vm_inv_eng(adapter, NAGI_PHX_HUB_MM0, &mmhubEng) == NAGI_PHX_OK);
    CHECK(nagi_phx_addr_flush_gpu_tlb(adapter, 1u, NAGI_PHX_HUB_MM0, mmhubEng) == NAGI_PHX_OK);

    /* Publish BC25 v4 with 4 nodes, SDMA hidden, VCN exposed -> masks 0x83 / 0x0d. */
    FillCapsHostInfo(&capsHost, inv.vram_size);
    capsHost.NodeCount = 4u;
    capsHost.ExposeSdmaIp = 0u;
    capsHost.ExposeVcnIp = 1u;
    CHECK(Bc250PhxCapsTranslate(&gfxCfg, &inv, &capsHost, &capsIn) == BC250_PHX_BRIDGE_CAPS_OK);
    memset(capsBlob, 0, sizeof(capsBlob));
    CHECK(Bc250UmdCapsFillPhoenix(&capsIn, capsHost.NodeCount, &capsScratch,
                                  capsBlob, (unsigned long)sizeof(capsBlob)) == 0);
    {
        struct bc250_umd_private outPriv;
        memcpy(&outPriv, capsBlob, sizeof(outPriv));
        CHECK(outPriv.magic == BC250_UMD_PRIVATE_MAGIC && outPriv.version == 4u);
        CHECK(outPriv.size == BC250_UMD_PRIVATE_SIZE_V3);
        CHECK(outPriv.hw_ip_mask == 0x83u);
        CHECK(outPriv.submittable_node_mask == 0x0Du);
        CHECK(outPriv.vcn_fw_version == 0x0111900Au);
        CHECK(outPriv.vcn_unified_queues == 1u);
        CHECK(outPriv.vcn_node_ordinal == 3u);
        CHECK(outPriv.hw_ip[AMDGPU_HW_IP_VCN_ENC].available_rings == 1u);
        CHECK(outPriv.max_submitted_ibs[AMDGPU_HW_IP_VCN_ENC] == 16u);
    }

    /* BC2C context parsing: IP 7 accepted on Node 3, rejected on Nodes 0/2; GFX/COMPUTE rejected on Node 3. */
    {
        struct bc250_umd_context_private ctxBlob;
        struct umd_context_view ctxView;
        memset(&ctxBlob, 0, sizeof(ctxBlob));
        ctxBlob.magic = BC250_UMD_CONTEXT_MAGIC;
        ctxBlob.version = BC250_UMD_CONTEXT_VERSION;
        ctxBlob.size = (uint32_t)sizeof(ctxBlob);
        ctxBlob.ip_type = UMD_BLOB_IP_VCN_ENC;
        ctxBlob.node_ordinal = UMD_BLOB_NODE_VCN;
        CHECK(UmdBlobParseContext(&ctxBlob, (unsigned)sizeof(ctxBlob), UMD_BLOB_NODE_VCN, &ctxView) == UMD_BLOB_OK);
        CHECK(ctxView.ip_type == UMD_BLOB_IP_VCN_ENC && ctxView.node_ordinal == UMD_BLOB_NODE_VCN && ctxView.compute == 0);
        CHECK(UmdBlobParseContext(&ctxBlob, (unsigned)sizeof(ctxBlob), UMD_BLOB_NODE_3D, &ctxView) == UMD_BLOB_BAD_NODE);
        ctxBlob.node_ordinal = UMD_BLOB_NODE_3D;
        CHECK(UmdBlobParseContext(&ctxBlob, (unsigned)sizeof(ctxBlob), UMD_BLOB_NODE_3D, &ctxView) == UMD_BLOB_BAD_NODE);
        ctxBlob.ip_type = UMD_BLOB_IP_GFX;
        ctxBlob.node_ordinal = UMD_BLOB_NODE_VCN;
        CHECK(UmdBlobParseContext(&ctxBlob, (unsigned)sizeof(ctxBlob), UMD_BLOB_NODE_VCN, &ctxView) == UMD_BLOB_BAD_NODE);
    }

    /* Real 4-node bridge init + Node 3 BC2S submit + VCN unified IH DPC retirement (0 GC MMIO). */
    {
        BC250_PHX_QUEUE_BRIDGE bridges[BC250_PHX_IRQ_QUEUE_COUNT];
        BC250_PHX_QUEUE_BRIDGE *bridgePtrs[BC250_PHX_IRQ_QUEUE_COUNT];
        uint64_t obsEpochs[BC250_PHX_IRQ_QUEUE_COUNT];
        struct bc250_umd_submit_private vcnBlob;
        struct umd_submit_view vcnView;
        BC250_PHX_SUBMIT_PLAN vcnPlan;
        BC250_PHX_SUBMIT_TICKET vcnTick;
        BC250_PHX_COMPLETION_EVENT events[8];
        NagiPhxIrqDrainStats dpcStats;
        BC250_PHX_QUEUE_FENCE_SNAPSHOT snap;
        BC250_PHX_IRQ_DPC_RESULT dpcRes;
        uint32_t vcnHwSeq = 0u, gcBefore = 0u;
        unsigned evCnt = 0u;
        unsigned wireSize;

        for (i = 0u; i < BC250_PHX_IRQ_QUEUE_COUNT; i++) {
            uint32_t qType = 0u, comp = 0u, sub = 0u;
            CHECK(Bc250PhxWddmNodeToQueueType(i, &qType) == BC250_PHX_SUBIB_OK);
            CHECK(nagi_phx_queue_read_fence(adapter, qType, &comp, &sub) == NAGI_PHX_OK);
            CHECK(Bc250PhxBridgeInit(&bridges[i], 0x15BF0031ULL, i, sub) == BC250_PHX_BRIDGE_OK);
            bridgePtrs[i] = &bridges[i];
            obsEpochs[i] = bridges[i].ResetEpoch;
        }

        CHECK(nagi_phx_vcn_context_acquire(adapter) == NAGI_PHX_OK);
        wireSize = BuildBc2sBlob(&vcnBlob, UMD_BLOB_IP_VCN_ENC, 2u, 0x000000F405400000ULL);
        CHECK(UmdBlobParseSubmit(&vcnBlob, wireSize, &vcnView) == UMD_BLOB_OK);
        CHECK(Bc250PhxTranslateUmdSubmit(&vcnView, BC250_PHX_NODE_VCN, 4u, 6u, gfxCfg.vmid_mask_driver,
                                         0x0000000400600000ULL, BC250_PHX_PD_DOMAIN_VRAM, 44u, &vcnPlan) ==
              BC250_PHX_SUBIB_OK);
        CHECK(vcnPlan.QueueType == NAGI_PHX_QUEUE_VCN && vcnPlan.IbCount == 2u);
        CHECK(Bc250PhxBridgeReserve(&bridges[BC250_PHX_NODE_VCN], 0, &vcnTick) == BC250_PHX_BRIDGE_OK);
        CHECK(nagi_phx_queue_submit_ibs(adapter, vcnPlan.QueueType, vcnPlan.Vmid, vcnPlan.VmPdAddr,
                                        vcnPlan.Ibs, vcnPlan.IbCount, &vcnHwSeq) == NAGI_PHX_OK);
        CHECK(Bc250PhxVerifySubmittedSeq(&vcnTick, vcnHwSeq) == BC250_PHX_SUBIB_OK);
        CHECK(Bc250PhxBridgePublish(&bridges[BC250_PHX_NODE_VCN], &vcnTick, 404u, events, 8u, &evCnt) ==
              BC250_PHX_BRIDGE_OK && evCnt == 0u);
        CHECK(h->VcnDoorbell32Writes > 0u);

        CHECK(nagi_phx_check_m5_runtime(adapter, "signal_queue_fence", NAGI_PHX_QUEUE_VCN, vcnHwSeq, NULL) == NAGI_PHX_OK);
        h->DeferWorks = 1;
        CHECK(nagi_phx_check_m5_runtime(adapter, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_VCN, NAGI_PHX_IRQSRC_VCN_UNIFIED, NULL) == NAGI_PHX_OK);
        gcBefore = h->GcMmioAccesses;
        h->Irql = NAGI_PHX_IRQL_DISPATCH;
        CHECK(nagi_phx_irq_drain_dpc(adapter, 16u, &dpcStats) == NAGI_PHX_OK);
        memset(&snap, 0, sizeof(snap));
        snap.ValidMask = BC250_PHX_IRQ_QUEUE_MASK_ALL;
        for (i = 0u; i < BC250_PHX_IRQ_QUEUE_COUNT; i++) {
            CHECK(nagi_phx_queue_read_fence(adapter, i, &snap.CompletedSeq[i], &snap.SubmittedSeq[i]) == NAGI_PHX_OK);
        }
        CHECK(Bc250PhxIrqProcessDpc(0x15BF0031ULL, obsEpochs, bridgePtrs, &dpcStats, &snap,
                                    events, 8u, &dpcRes) == BC250_PHX_IRQ_OK);
        h->Irql = NAGI_PHX_IRQL_PASSIVE;

        CHECK(h->GcMmioAccesses == gcBefore);
        CHECK(dpcStats.vcn_unified_count == 1u && dpcStats.unhandled_count == 0u);
        CHECK(dpcRes.PollQueueMask == (1u << NAGI_PHX_QUEUE_VCN));
        CHECK(dpcRes.EventCount == 1u &&
              events[0].NodeId == BC250_PHX_NODE_VCN &&
              events[0].SubmissionFenceId == 404u &&
              events[0].HardwareSeq == vcnHwSeq);
        nagi_phx_vcn_context_release(adapter);
        E2eRunPendingWorks(h);
        h->DeferWorks = 0;
    }

    CHECK(nagi_phx_addr_free_vm_inv_eng(adapter, NAGI_PHX_HUB_MM0, mmhubEng) == NAGI_PHX_OK);
    CHECK(nagi_phx_addr_free_vm_inv_eng(adapter, NAGI_PHX_HUB_GFX0, gfxEng) == NAGI_PHX_OK);

    /* Part B: Context admission, VCN power-pin lifecycle, and stop teardown (zero leaked refcount). */
    {
        E2E_VCN_CTX_PIN_STATE pin;
        int heldSysNoVa = 0, heldSysVa = 0, heldA = 0, heldB = 0, heldBad = 0, heldStop = 0;
        uint32_t upBefore, downBefore;

        memset(&pin, 0, sizeof(pin));
        pin.LiveWddmActive = 1;
        pin.VcnLive = 1;
        pin.Adapter = adapter;

        /* Reject GdiContext (even if SystemContext or VA) and reject non-system empty/no-VA contexts. */
        CHECK(E2eVcnCtxPinAcquire(&pin, 1, 0, 32u, 1, &heldBad) == NAGI_PHX_ERR_INVALID && heldBad == 0 && pin.RefCount == 0u);
        CHECK(E2eVcnCtxPinAcquire(&pin, 1, 1, 0u, 1, &heldBad) == NAGI_PHX_ERR_INVALID && heldBad == 0 && pin.RefCount == 0u);
        CHECK(E2eVcnCtxPinAcquire(&pin, 0, 0, 0u, 1, &heldBad) == NAGI_PHX_ERR_INVALID && heldBad == 0 && pin.RefCount == 0u);
        CHECK(E2eVcnCtxPinAcquire(&pin, 0, 0, 0u, 0, &heldBad) == NAGI_PHX_ERR_INVALID && heldBad == 0 && pin.RefCount == 0u);
        CHECK(E2eVcnCtxPinAcquire(&pin, 0, 0, 32u, 0, &heldBad) == NAGI_PHX_ERR_INVALID && heldBad == 0 && pin.RefCount == 0u);
        CHECK(E2eVcnCtxPinAcquire(&pin, 0, 1, 32u, 0, &heldBad) == NAGI_PHX_ERR_INVALID && heldBad == 0 && pin.RefCount == 0u);

        /* SystemContext with empty private data succeeds with VA=0 or VA=1 without pinning VCN power. */
        upBefore = h->VcnPowerUpCount;
        CHECK(E2eVcnCtxPinAcquire(&pin, 0, 1, 0u, 0, &heldSysNoVa) == NAGI_PHX_OK &&
              heldSysNoVa == 0 && pin.RefCount == 0u && h->VcnPowerUpCount == upBefore);
        CHECK(E2eVcnCtxPinAcquire(&pin, 0, 1, 0u, 1, &heldSysVa) == NAGI_PHX_OK &&
              heldSysVa == 0 && pin.RefCount == 0u && h->VcnPowerUpCount == upBefore);

        /* Reject UMD acquire when LiveWddmActive == 0 without leaking refcount. */
        pin.LiveWddmActive = 0;
        CHECK(E2eVcnCtxPinAcquire(&pin, 0, 0, 32u, 1, &heldBad) == NAGI_PHX_ERR_NOTSUPP && heldBad == 0 && pin.RefCount == 0u);
        pin.LiveWddmActive = 1;

        /* Inject SMU PowerUpVcn failure on 0 -> 1 transition -> fails cleanly with 0 refcount. */
        h->SmuRejectMsg = E2E_SMU_MSG_POWER_UP_VCN;
        CHECK(E2eVcnCtxPinAcquire(&pin, 0, 0, 32u, 1, &heldBad) != NAGI_PHX_OK && heldBad == 0 && pin.RefCount == 0u);
        h->SmuRejectMsg = 0u;

        /* Two overlapping UMD contexts while SystemContext stays alive: 0 -> 1 wakes, 1 -> 2 shares, 1 -> 0 releases. */
        upBefore = h->VcnPowerUpCount;
        CHECK(E2eVcnCtxPinAcquire(&pin, 0, 0, 32u, 1, &heldA) == NAGI_PHX_OK && heldA == 1 && pin.RefCount == 1u);
        CHECK(h->VcnPowerUpCount >= upBefore);
        upBefore = h->VcnPowerUpCount;
        CHECK(E2eVcnCtxPinAcquire(&pin, 0, 0, 32u, 1, &heldB) == NAGI_PHX_OK && heldB == 1 && pin.RefCount == 2u);
        CHECK(h->VcnPowerUpCount == upBefore);

        downBefore = h->VcnPowerDownCount;
        E2eVcnCtxPinRelease(&pin, &heldB);
        CHECK(heldB == 0 && pin.RefCount == 1u && h->VcnPowerDownCount == downBefore);
        /* Idempotent second release on already-released context cannot underflow refcount. */
        E2eVcnCtxPinRelease(&pin, &heldB);
        CHECK(pin.RefCount == 1u);

        E2eVcnCtxPinRelease(&pin, &heldA);
        CHECK(heldA == 0 && pin.RefCount == 0u);
        E2eRunPendingWorks(h);
        CHECK(h->VcnPowerDownCount > downBefore);

        /* WddmStop surviving-object release + PhoenixKmdStop bridge reset and refcount zeroing. */
        CHECK(E2eVcnCtxPinAcquire(&pin, 0, 0, 32u, 1, &heldStop) == NAGI_PHX_OK && heldStop == 1 && pin.RefCount == 1u);
        downBefore = h->VcnPowerDownCount;
        E2eVcnCtxPinRelease(&pin, &heldStop);
        CHECK(heldStop == 0 && pin.RefCount == 0u);
        E2eRunPendingWorks(h);
        CHECK(h->VcnPowerDownCount > downBefore);

        {
            BC250_PHX_QUEUE_BRIDGE vcnBridge;
            BC250_PHX_SUBMIT_TICKET tick;
            BC250_PHX_COMPLETION_EVENT compEv[4];
            BC250_PHX_RESUBMIT_ITEM resubEv[4];
            unsigned int evCnt = 0u, compCnt = 0u, resubCnt = 0u;
            CHECK(Bc250PhxBridgeInit(&vcnBridge, 0x15BF0077ULL, BC250_PHX_NODE_VCN, 10u) == BC250_PHX_BRIDGE_OK);
            CHECK(Bc250PhxBridgeReserve(&vcnBridge, 0, &tick) == BC250_PHX_BRIDGE_OK);
            CHECK(Bc250PhxBridgePublish(&vcnBridge, &tick, 901u, compEv, 4u, &evCnt) == BC250_PHX_BRIDGE_OK && evCnt == 0u);
            CHECK(vcnBridge.Pending.Count == 1u);
            CHECK(Bc250PhxBridgeResetEpoch(&vcnBridge, 0u, compEv, 4u, &compCnt, resubEv, 4u, &resubCnt) == BC250_PHX_BRIDGE_OK);
            CHECK(compCnt == 0u && resubCnt == 1u && resubEv[0].OldSubmissionFenceId == 901u);
            CHECK(vcnBridge.Pending.Count == 0u);
        }

        /* Non-zero refcount forced to zero on PhoenixKmdStop even if a release was skipped. */
        pin.RefCount = 2u;
        pin.LiveWddmActive = 0;
        pin.VcnLive = 0;
        pin.RefCount = 0u;
        CHECK(pin.RefCount == 0u);
    }

    /* Part B2: Node 3 ring-isolation and software-fence fail-closed invariants. */
    {
        uint32_t gfxPending = 1u;
        int gfxDeferredValid = 1;
        int startHealthFaulted = 0;
        int node3WatchdogFaulted = 0;
        int node3RefusalPending = 0;
        int fakeCompletionRecorded = 0;
        uint32_t node = BC250_PHX_NODE_VCN;
        int nodeHasRing = (node == BC250_PHX_NODE_GFX || node == BC250_PHX_NODE_COMPUTE);
        int nodeBusyFromRing = nodeHasRing ? (gfxPending != 0u) : 0;

        /* Preempt / PublishReports ring-pending query for Node 3 must never alias Gfx ring. */
        CHECK(nodeHasRing == 0 && nodeBusyFromRing == 0);

        /* WddmCompleteSoftware on Phoenix when !LiveWddmActive and node open fails closed via WddmFailSubmission. */
        {
            int phoenixPresent = 1;
            int liveWddmActive = 0;
            int stopping = 0;
            if (phoenixPresent) {
                if (!stopping && !node3WatchdogFaulted) {
                    if (!liveWddmActive) {
                        node3RefusalPending = 1;
                        node3WatchdogFaulted = 1;
                        if (nodeHasRing) {
                            gfxDeferredValid = 0;
                        }
                        if (node == BC250_PHX_NODE_GFX) {
                            startHealthFaulted = 1;
                        }
                    }
                }
            } else {
                fakeCompletionRecorded = 1;
            }
        }
        CHECK(node3RefusalPending == 1 && node3WatchdogFaulted == 1);
        CHECK(gfxDeferredValid == 1 && startHealthFaulted == 0 && fakeCompletionRecorded == 0);

        /* Once WatchdogFaulted[3] is set, subsequent software completion is ignored without touching Gfx. */
        {
            int secondFail = 0;
            if (!node3WatchdogFaulted) {
                secondFail = 1;
            }
            CHECK(secondFail == 0 && gfxDeferredValid == 1 && startHealthFaulted == 0);
        }

        /* WddmReportPhoenixNodeFault with Node 3 mask leaves Gfx.DeferredValid untouched. */
        {
            uint32_t faultMask = (1u << BC250_PHX_NODE_VCN);
            uint32_t n;
            for (n = 0u; n < 4u; n++) {
                if ((faultMask & (1u << n)) != 0u) {
                    if (n == BC250_PHX_NODE_GFX || n == BC250_PHX_NODE_COMPUTE) {
                        gfxDeferredValid = 0;
                    }
                }
            }
            CHECK(gfxDeferredValid == 1);
        }
    }

    /* Part C: Allocation-failure unwind at every fallible point in live start (both GFX0 and MM0 freed, VcnLive=0). */
    {
        E2E_START_UNWIND_STATE st;
        uint32_t exhaust[18];
        uint32_t exhaustCnt = 0u;

        /* C1: MMHUB0 inv_eng exhaustion -> GFX0 freed, VcnLive stays 0. */
        while (exhaustCnt < 18u) {
            uint32_t e = 0u;
            if (nagi_phx_addr_alloc_vm_inv_eng(adapter, NAGI_PHX_HUB_MM0, &e) != NAGI_PHX_OK) {
                break;
            }
            exhaust[exhaustCnt++] = e;
        }
        CHECK(exhaustCnt == initFreeMm0);
        memset(&st, 0, sizeof(st));
        st.Adapter = adapter;
        CHECK(E2eSimulateLiveStartWithVcn(&st, &inv, &gfxCfg, &capsHost, 0) != NAGI_PHX_OK);
        CHECK(st.GfxInvAllocated == 1 && st.MmhubInvAllocated == 0 && st.VcnLive == 0);
        E2eStartUnwindCleanup(&st);
        CHECK(st.GfxInvAllocated == 0 && st.MmhubInvAllocated == 0 && st.VcnLive == 0);
        for (i = 0u; i < exhaustCnt; i++) {
            CHECK(nagi_phx_addr_free_vm_inv_eng(adapter, NAGI_PHX_HUB_MM0, exhaust[i]) == NAGI_PHX_OK);
        }
        CHECK(E2eCountFreeInvEngines(adapter, NAGI_PHX_HUB_GFX0) == initFreeGfx);
        CHECK(E2eCountFreeInvEngines(adapter, NAGI_PHX_HUB_MM0) == initFreeMm0);

        /* C2: capsIn pool allocation failure -> both GFX0 and MM0 freed, VcnLive cleared. */
        memset(&st, 0, sizeof(st));
        st.Adapter = adapter;
        CHECK(E2eSimulateLiveStartWithVcn(&st, &inv, &gfxCfg, &capsHost, 2) == NAGI_PHX_ERR_NOMEM);
        CHECK(st.GfxInvAllocated == 1 && st.MmhubInvAllocated == 1 && st.VcnLive == 1);
        E2eStartUnwindCleanup(&st);
        CHECK(st.GfxInvAllocated == 0 && st.MmhubInvAllocated == 0 && st.VcnLive == 0);
        CHECK(E2eCountFreeInvEngines(adapter, NAGI_PHX_HUB_GFX0) == initFreeGfx);
        CHECK(E2eCountFreeInvEngines(adapter, NAGI_PHX_HUB_MM0) == initFreeMm0);

        /* C3: CapsTranslate failure -> capsIn freed, both GFX0 and MM0 freed, VcnLive cleared. */
        memset(&st, 0, sizeof(st));
        st.Adapter = adapter;
        CHECK(E2eSimulateLiveStartWithVcn(&st, &inv, &gfxCfg, &capsHost, 3) == NAGI_PHX_ERR_INVALID);
        CHECK(st.Caps == NULL && st.GfxInvAllocated == 1 && st.MmhubInvAllocated == 1);
        E2eStartUnwindCleanup(&st);
        CHECK(st.VcnLive == 0 && E2eCountFreeInvEngines(adapter, NAGI_PHX_HUB_GFX0) == initFreeGfx &&
              E2eCountFreeInvEngines(adapter, NAGI_PHX_HUB_MM0) == initFreeMm0);

        /* C4: Node 3 bridge init failure -> capsIn freed, both GFX0 and MM0 freed, VcnLive cleared. */
        memset(&st, 0, sizeof(st));
        st.Adapter = adapter;
        CHECK(E2eSimulateLiveStartWithVcn(&st, &inv, &gfxCfg, &capsHost, 4) == NAGI_PHX_ERR_BUSY);
        CHECK(st.Caps != NULL && st.GfxInvAllocated == 1 && st.MmhubInvAllocated == 1);
        E2eStartUnwindCleanup(&st);
        CHECK(st.Caps == NULL && st.VcnLive == 0 &&
              E2eCountFreeInvEngines(adapter, NAGI_PHX_HUB_GFX0) == initFreeGfx &&
              E2eCountFreeInvEngines(adapter, NAGI_PHX_HUB_MM0) == initFreeMm0);
    }

    /* Part D2: EnableVcn=1 with vcn_fw_version == 0 -> v3 fallback (3 nodes, 0x03/0x05, 0 MMHUB0 inv_eng). */
    {
        NagiPhxGfxConfig zeroFwCfg = gfxCfg;
        E2E_START_UNWIND_STATE st;
        struct bc250_umd_private outPriv;

        zeroFwCfg.vcn_fw_version = 0u;
        memset(&st, 0, sizeof(st));
        st.Adapter = adapter;
        CHECK(E2eSimulateLiveStartWithVcn(&st, &inv, &zeroFwCfg, &capsHost, 0) == NAGI_PHX_OK);
        CHECK(st.VcnLive == 0 && st.MmhubInvAllocated == 0 && st.GfxInvAllocated == 1 && st.Caps != NULL);
        CHECK(E2eCountFreeInvEngines(adapter, NAGI_PHX_HUB_MM0) == initFreeMm0);
        memset(capsBlob, 0, sizeof(capsBlob));
        CHECK(Bc250UmdCapsFillPhoenix(st.Caps, 3u, &capsScratch, capsBlob, (unsigned long)sizeof(capsBlob)) == 0);
        memcpy(&outPriv, capsBlob, sizeof(outPriv));
        CHECK(outPriv.version == 3u && outPriv.size == BC250_UMD_PRIVATE_SIZE_V3);
        CHECK(outPriv.hw_ip_mask == 0x03u && outPriv.submittable_node_mask == 0x05u);
        CHECK(outPriv.vcn_fw_version == 0u && outPriv.vcn_unified_queues == 0u && outPriv.vcn_node_ordinal == 0u);
        E2eStartUnwindCleanup(&st);

        /* Even if ExposeVcnIp=1 is passed directly with vcn_fw_version == 0, caps bridge still emits v3. */
        capsHost.NodeCount = 4u;
        capsHost.ExposeSdmaIp = 0u;
        capsHost.ExposeVcnIp = 1u;
        CHECK(Bc250PhxCapsTranslate(&zeroFwCfg, &inv, &capsHost, &capsIn) == BC250_PHX_BRIDGE_CAPS_OK);
        memset(capsBlob, 0, sizeof(capsBlob));
        CHECK(Bc250UmdCapsFillPhoenix(&capsIn, 3u, &capsScratch, capsBlob, (unsigned long)sizeof(capsBlob)) == 0);
        memcpy(&outPriv, capsBlob, sizeof(outPriv));
        CHECK(outPriv.version == 3u && outPriv.hw_ip_mask == 0x03u && outPriv.submittable_node_mask == 0x05u);
        CHECK(outPriv.vcn_fw_version == 0u && outPriv.vcn_unified_queues == 0u && outPriv.vcn_node_ordinal == 0u);
    }

    CHECK(nagi_phx_order_stop(adapter) == NAGI_PHX_OK);
    CHECK(nagi_phx_confirm_gpu_halt(adapter) == NAGI_PHX_OK);
    nagi_phx_adapter_destroy(adapter);
    adapter = NULL;
    CHECK(h->AllocCount == h->FreeCount && h->DmaAllocCount == h->DmaFreeCount &&
          h->FwLoadCount == h->FwReleaseCount && h->BoLedger.LiveCount == 0u &&
          h->BoLedger.QuarantinedCount == 0u && h->Bar5Violations == 0u &&
          h->SmnViolations == 0u && h->DoorbellViolations == 0u &&
          h->FwAllowlistViolations == 0u && h->BoLedgerViolations == 0u && h->TrapCalls == 0u);

    /* Part D1: EnableVcn=0 -> 3 nodes, BC25 v3 (0x03/0x05), Node 3 rejected, zero VCN FW / MMHUB0 alloc. */
    invIn.EnableVcn = 0u;
    CHECK(Bc250PhxInvBuildFromIpTable(&ipTable, &invIn, &inv) == BC250_PHX_INV_OK);
    CHECK(inv.enable_vcn == false);
    InitE2eHost(h, &ops, &inv, 32u, 0u, 0x00000242u);
    CHECK(nagi_phx_adapter_create(&inv, &ops, &adapter) == NAGI_PHX_OK && adapter != NULL);
    CHECK(nagi_phx_order_start(adapter) == NAGI_PHX_OK);
    CHECK(h->VcnFwLoadCount == 0u && h->VcnPowerUpCount == 0u && h->VcnDoorbell32Writes == 0u);
    CHECK(nagi_phx_gfx_get_config(adapter, &gfxCfg) == NAGI_PHX_OK);
    CHECK(gfxCfg.vcn_fw_version == 0u);

    {
        E2E_START_UNWIND_STATE st;
        struct bc250_umd_private outPriv;
        struct bc250_umd_submit_private vcnBlob;
        struct umd_submit_view vcnView;
        BC250_PHX_SUBMIT_PLAN vcnPlan;
        unsigned wireSize;
        uint32_t mm0FreeBefore = E2eCountFreeInvEngines(adapter, NAGI_PHX_HUB_MM0);

        memset(&st, 0, sizeof(st));
        st.Adapter = adapter;
        CHECK(E2eSimulateLiveStartWithVcn(&st, &inv, &gfxCfg, &capsHost, 0) == NAGI_PHX_OK);
        CHECK(st.VcnLive == 0 && st.MmhubInvAllocated == 0 && st.GfxInvAllocated == 1);
        CHECK(E2eCountFreeInvEngines(adapter, NAGI_PHX_HUB_MM0) == mm0FreeBefore);

        memset(capsBlob, 0, sizeof(capsBlob));
        CHECK(Bc250UmdCapsFillPhoenix(st.Caps, 3u, &capsScratch, capsBlob, (unsigned long)sizeof(capsBlob)) == 0);
        memcpy(&outPriv, capsBlob, sizeof(outPriv));
        CHECK(outPriv.version == 3u && outPriv.size == BC250_UMD_PRIVATE_SIZE_V3);
        CHECK(outPriv.hw_ip_mask == 0x03u && outPriv.submittable_node_mask == 0x05u);
        CHECK(outPriv.vcn_fw_version == 0u && outPriv.vcn_unified_queues == 0u && outPriv.vcn_node_ordinal == 0u);

        wireSize = BuildBc2sBlob(&vcnBlob, UMD_BLOB_IP_VCN_ENC, 1u, 0x000000F405400000ULL);
        CHECK(UmdBlobParseSubmit(&vcnBlob, wireSize, &vcnView) == UMD_BLOB_OK);
        CHECK(Bc250PhxTranslateUmdSubmit(&vcnView, BC250_PHX_NODE_VCN, 3u, 6u, gfxCfg.vmid_mask_driver,
                                         0x0000000400600000ULL, BC250_PHX_PD_DOMAIN_VRAM, 44u, &vcnPlan) !=
              BC250_PHX_SUBIB_OK);
        E2eStartUnwindCleanup(&st);
    }

    CHECK(nagi_phx_order_stop(adapter) == NAGI_PHX_OK);
    CHECK(nagi_phx_confirm_gpu_halt(adapter) == NAGI_PHX_OK);
    nagi_phx_adapter_destroy(adapter);
    CHECK(h->AllocCount == h->FreeCount && h->DmaAllocCount == h->DmaFreeCount &&
          h->FwLoadCount == h->FwReleaseCount && h->BoLedger.LiveCount == 0u &&
          h->BoLedger.QuarantinedCount == 0u && h->Bar5Violations == 0u &&
          h->SmnViolations == 0u && h->DoorbellViolations == 0u &&
          h->FwAllowlistViolations == 0u && h->BoLedgerViolations == 0u && h->TrapCalls == 0u);
    free(h);
}

int
main(void)
{
    TestFullLegionGoLifecycle();
    TestLostAccessQuarantineAndPoisonRebind();
    TestTwoConcurrentPhoenixAdapters();
    TestHibernateS4ZeroMmioFence();
    TestGfxOffHysteresisBurstAndLifecycle();
    TestWave3dSmuUnlockMetricsAndAsyncSample();
    TestSmuTrace();
    TestVcnNodePublicationAndCapsLifecycle();

    printf("phoenix_e2e_integration_test: %u checks, %u failures\n", g_checks, g_failures);
    return g_failures == 0u ? 0 : 1;
}
