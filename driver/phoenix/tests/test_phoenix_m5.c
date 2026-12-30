/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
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
#include <time.h>
/* The MSVC C11 threads header uses _Noreturn even in the default C mode of M5. */
#if defined(_MSC_VER) && !defined(__clang__) && !defined(__STDC_VERSION__)
#define _Noreturn __declspec(noreturn)
#include <threads.h>
#undef _Noreturn
#else
#include <threads.h>
#endif
#include "nagi_phoenix_api.h"

#define M5_REG_BANK_DWORDS   0x40000u
#define M5_MAX_DMA_TRACK     128u
#define M5_MAX_MES_LOG       128u
#define M5_MAX_SMU_LOG       64u

/* Phoenix GC 11.0.1 / MP0 13.0.4 / MP1 13.0.4 / NBIO 7.7.0 relative register offsets. */
#define REG_GC_GB_ADDR_CONFIG           0x13DEu /* GC base 0 */
#define REG_GC_VM_FAULT_STATUS          0x15C8u /* GC base 0 */
#define REG_GC_VM_CONTEXT0_CNTL         0x1688u /* GC base 0 */
#define REG_GC_VM_CTX0_PT_START_LO      0x1713u /* GC base 0 (written strictly once by gfxhub gart_enable) */
#define REG_GC_SPI_COMPUTE_QUEUE_RESET  0x1F73u /* GC base 0 */
#define REG_GC_RLC_SAFE_MODE            0x0980u /* GC base 1 */
#define REG_GC_RLC_SPM_MC_CNTL          0x0982u /* GC base 1 */
#define REG_GC_SCRATCH_REG0             0x2040u /* GC base 1 */
#define REG_GC_RLC_CNTL                 0x4C00u /* GC base 1 (bit 0 = RLC_ENABLE_F32) */
#define REG_GC_RLC_PG_CNTL              0x4C43u /* GC base 1 (gc_11_0_0_offset.h) */
#define REG_GC_RLC_CGTT_MGCG_OVERRIDE   0x4C48u /* GC base 1 (gc_11_0_0_offset.h) */
#define REG_GC_RLC_CGCG_CGLS_CTRL       0x4C49u /* GC base 1 (gc_11_0_0_offset.h) */
#define REG_GC_RLC_PG_DELAY_3           0x4C78u /* GC base 1 (gc_11_0_0_offset.h) */
#define REG_GC_RLC_BOOTLOAD_STATUS      0x4E7Eu /* GC base 1 (gc_11_0_1) */
#define REG_GC_CP_MES_GP0_LO            0x2843u /* GC base 1 */
#define REG_GC_CP_MES_GP1_LO            0x2845u /* GC base 1 */
#define REG_GC_CP_MES_GP3_LO            0x2849u /* GC base 1 (MES sched/KIQ version) */
#define REG_GC_CP_HQD_ACTIVE            0x1FABu /* GC base 0 */
#define REG_GC_CP_HQD_DEQUEUE_REQ       0x1FC1u /* GC base 0 */
#define REG_GC_CP_HQD_PQ_BASE           0x1FB1u /* GC base 0 */
#define REG_GC_CP_HQD_PQ_BASE_HI        0x1FB2u /* GC base 0 */
#define REG_GC_SDMA0_CNTL               0x001Cu /* GC base 0 (bit 0 = TRAP_ENABLE) */
#define REG_GC_SDMA0_STATUS_REG         0x0025u /* GC base 0 (SDMA0 offset = 0x1000) */
#define REG_GC_SDMA0_QUEUE0_RB_BASE     0x0081u /* GC base 0 */
#define REG_GC_SDMA0_QUEUE0_RB_BASE_HI  0x0082u /* GC base 0 */
#define REG_GC_SDMA0_QUEUE0_RB_RPTR_HI  0x0088u /* GC base 0 */
#define REG_GC_SDMA0_QUEUE0_RB_RPTR_LO  0x0089u /* GC base 0 */
#define REG_GC_SDMA0_QUEUE0_PREEMPT     0x00B0u /* GC base 0 */

#define REG_MMHUB_VM_FAULT_STATUS       0x070Cu /* MMHUB base 1 */
#define REG_MMHUB_VM_CONTEXT0_CNTL      0x0740u /* MMHUB base 1 */
#define REG_MMHUB_ATC_L2_MISC_CG        0x06CDu /* MMHUB base 1 (mmhub_3_0_1_offset.h) */
#define REG_ATHUB_MISC_CNTL_V3_0_1      0x00D7u /* ATHUB base 0 (athub_v3_0.c) */
#define REG_OSS_IH_CLK_CTRL             0x00DBu /* OSSSYS base 0 (osssys_6_0_0_offset.h) */
#define REG_HDP_MEM_POWER_CTRL          0x00D4u /* HDP base 0 (hdp_5_2_1_offset.h) */
#define REG_HDP_CLK_CNTL                0x00D8u /* HDP base 0 (hdp_5_2_1_offset.h) */

#define REG_MP0_C2PMSG_64               0x0080u /* MP0 base 0 */
#define REG_MP0_C2PMSG_67               0x0083u /* MP0 base 0 */
#define REG_MP0_C2PMSG_69               0x0085u /* MP0 base 0 */
#define REG_MP0_C2PMSG_70               0x0086u /* MP0 base 0 */
#define REG_MP0_C2PMSG_71               0x0087u /* MP0 base 0 */
#define REG_MP0_C2PMSG_81               0x0091u /* MP0 base 0 */

#define REG_MP1_C2PMSG_66               0x0282u /* MP1 base 1 (0x16400) */
#define REG_MP1_C2PMSG_82               0x0292u /* MP1 base 1 (0x16400) */
#define REG_MP1_C2PMSG_90               0x029Au /* MP1 base 1 (0x16400) */

#define REG_NBIO_RCC_STRAP0             0x0015u /* NBIO base 2 (0xD20) */
#define REG_NBIO_SELFRING_CNTL          0x00F5u /* NBIO base 2 (0xD20) */
#define REG_NBIO_GPU_HDP_FLUSH_REQ      0x0106u /* NBIO base 2 (0xD20) */
#define REG_NBIO_BIF_BX1_INTERRUPT_CNTL  0x008E11u /* NBIO base 5 (0x4040000 on real Legion Go) */
#define REG_NBIO_BIF_BX1_INTERRUPT_CNTL2 0x008E12u /* NBIO base 5 (0x4040000 on real Legion Go) */
#define REG_NBIO_BIF_BX1_BIF_FB_EN       0x008E20u /* NBIO base 5 (0x4040000 on real Legion Go) */
#define REG_NBIO_PCIE_CNTL2             0x42001Cu /* NBIO base 5 -> PCIe indirect (nbio_7_7_0_offset.h) */
#define REG_NBIO_CPM_CONTROL            0x420118u /* NBIO base 5 -> PCIe indirect (nbio_7_7_0_offset.h) */
#define REG_NBIO_PCIE_TX_POWER_CTRL_1   0x420187u /* NBIO base 5 -> PCIe indirect (nbio_7_7_0_offset.h) */
#define REG_NBIO_PCIE_MST_CTRL_3        0x4201C6u /* NBIO base 5 -> PCIe indirect */

/* VCN 4.0.2 relative register offsets (VCN base 1, vcn_4_0_0_offset.h). */
#define REG_VCN_UVD_PGFSM_CONFIG        0x0000u /* VCN base 1 */
#define REG_VCN_UVD_PGFSM_STATUS        0x0001u /* VCN base 1 */
#define REG_VCN_UVD_POWER_STATUS        0x0002u /* VCN base 1 */
#define REG_VCN_UVD_DPG_PAUSE           0x0014u /* VCN base 1 */
#define REG_VCN_UVD_RB_RPTR             0x00ACu /* VCN base 1 */
#define REG_VCN_UVD_RB_WPTR             0x00ADu /* VCN base 1 */
#define REG_VCN_UVD_RB_BASE_LO          0x00EAu /* VCN base 1 */
#define REG_VCN_UVD_RB_BASE_HI          0x00EBu /* VCN base 1 */
#define REG_VCN_UVD_RB_SIZE             0x00ECu /* VCN base 1 */
#define REG_VCN_UVD_STATUS              0x0143u /* VCN base 1 */
#define REG_VCN_UVD_VCPU_CNTL           0x0196u /* VCN base 1 */
#define REG_VCN_UVD_LMI_STATUS          0x02B1u /* VCN base 1 */

/* SMU 13.0.4 PPSMC message IDs. */
#define PPSMC_MSG_POWER_DOWN_VCN        0x06u
#define PPSMC_MSG_POWER_UP_VCN          0x07u
#define PPSMC_MSG_PREPARE_MP1_UNLOAD    0x0Cu
#define PPSMC_MSG_SET_DRIVER_DRAM_HI    0x0Du
#define PPSMC_MSG_SET_DRIVER_DRAM_LO    0x0Eu
#define PPSMC_MSG_TRANSFER_SMU2DRAM     0x0Fu
#define PPSMC_MSG_GFX_DRIVER_RESET      0x11u
#define PPSMC_MSG_GET_ENABLED_FEATURES  0x12u
#define PPSMC_MSG_SET_HARD_MIN_SOCCLK   0x13u
#define PPSMC_MSG_ENABLE_GFX_IMU        0x16u
#define PPSMC_MSG_GET_GFXCLK_FREQ       0x17u
#define PPSMC_MSG_GET_FCLK_FREQ         0x18u
#define PPSMC_MSG_ALLOW_GFXOFF          0x19u
#define PPSMC_MSG_DISALLOW_GFXOFF       0x1Au
#define PPSMC_MSG_SET_SOFT_MAX_GFXCLK   0x1Bu
#define PPSMC_MSG_SET_HARD_MIN_GFXCLK   0x1Cu
#define PPSMC_MSG_SET_SOFT_MAX_SOCCLK   0x1Du
#define PPSMC_MSG_SET_SOFT_MAX_FCLK     0x1Eu
#define PPSMC_MSG_SET_HARD_MIN_FCLK     0x23u

#define SMU_TABLE_ID_DPMCLOCKS          4u
#define SMU_TABLE_ID_SMU_METRICS        7u

/* PSP GFX command IDs & firmware types (C1: exact psp_gfx_if.h enum IDs!). */
#define PSP_CMD_SETUP_TMR               0x05u
#define PSP_CMD_LOAD_IP_FW              0x06u
#define PSP_CMD_DESTROY_TMR             0x07u
#define PSP_CMD_LOAD_TOC                0x20u
#define PSP_CMD_AUTOLOAD_RLC            0x21u

#define PSP_FW_CP_ME                    1u
#define PSP_FW_CP_PFP                   2u
#define PSP_FW_CP_MEC                   4u
#define PSP_FW_CP_MEC_ME1               5u  /* CP_MEC1_JT (skipped on RLC autoload) */
#define PSP_FW_RLC_G                    8u
#define PSP_FW_VCN                      13u
#define PSP_FW_VCN0_RAM                 49u
#define PSP_FW_DMUB                     51u
#define PSP_FW_CP_MES                   33u
#define PSP_FW_MES_STACK                34u
#define PSP_FW_SDMA_TH0                 71u
#define PSP_FW_SDMA_TH1                 72u
#define PSP_FW_CP_MES_KIQ               81u
#define PSP_FW_MES_KIQ_STACK            82u

/* SDMA 6.0 packet opcodes (sdma_v6_0_0_pkt_open.h). */
#define SDMA6_OP_NOP                    0u
#define SDMA6_OP_INDIRECT               4u
#define SDMA6_OP_FENCE                  5u
#define SDMA6_OP_TRAP                   6u
#define SDMA6_OP_POLL_REGMEM            8u
#define SDMA6_SUBOP_VM_INVALIDATION     4u
#define SDMA6_OP_SRBM_WRITE             14u
#define SDMA6_OP_GCR_REQ                17u
/* Expected GCR control word: GL2_WB(15)|GL2_INV(14)|GL1_INV(9)|GLV_INV(8)|GLK_INV(7)|GLM_INV(5)|GLI_INV(1). */
#define SDMA6_GCR_CNTL_EXPECTED         0xC3A1u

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
#define DB_VCN_RING0                    ((0x188u << 1) + 2u) /* 0x312 */

/* PM4 Packet3 opcodes. */
#define PM4_CONTEXT_CONTROL             0x28u
#define PM4_WAIT_REG_MEM                0x3Cu
#define PM4_INDIRECT_BUFFER             0x3Fu
#define PM4_PFP_SYNC_ME                 0x42u
#define PM4_RELEASE_MEM                 0x49u
#define PM4_ACQUIRE_MEM                 0x58u
#define PM4_FRAME_CONTROL               0x90u
#define PM4_HDP_FLUSH                   0x95u
/* Expected GFX11 emit_mem_sync GCR_CNTL: GL2_WB|GL2_INV|GL1_INV|GLV_INV|GLK_INV|GLM_INV|GLM_WB|GLI_INV. */
#define GFX11_GCR_CNTL_EXPECTED         0xC3B1u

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

typedef struct PendingWork {
    bool   pending;
    void (*fn)(void *);
    void  *arg;
} PendingWork;

/* Host-only reference and one VCN submission. Register addresses come from
 * the independent CPU flush on the same MMHUB engine. */
typedef struct M5VcnProbe {
    uint32_t bit, sem, req, value, ack;
    uint32_t ack_bits, stalls;
    uint32_t packet[35];
} M5VcnProbe;

typedef struct M5Host {
    M5VcnProbe *vcn_probe;
    uint32_t  id;
    uint32_t  base_delta;
    uint32_t  regs[M5_REG_BANK_DWORDS];
    uint32_t  irql;
    uint64_t  fake_ns;

    /* Per-block base shortcuts. */
    uint32_t  gc_base0;
    uint32_t  gc_base1;
    uint32_t  mmhub_base1;
    uint32_t  athub_base0;
    uint32_t  hdp_base0;
    uint32_t  oss_base0;
    uint32_t  nbio_base2;
    uint32_t  nbio_base5;
    uint32_t  mp0_base0;
    uint32_t  mp1_base1;
    uint32_t  dmu_base2;
    uint32_t  vcn_base0;
    uint32_t  vcn_base1;

    /* DMUB 3.1.4 seg2 mock state (enabled only by DMUB lifecycle tests). */
    bool           dmub_mock_enabled;
    bool           dmub_mock_sticky_enable;
    bool           dmub_mock_timeout_autoload;
    bool           dmub_mock_bad_inst_underflow;
    bool           dmub_mock_missing_fw;
    bool           dmub_mock_fail_psp_load;
    bool           dmub_mock_trap_on_scratch0_read_once;
    uint32_t       dmub_halt_count;
    uint32_t       dmub_release_count;
    uint32_t       dmub_halt_before_mode2;
    uint32_t       dmub_halt_before_psp_destroy;
    uint32_t       dmub_psp_load_count;
    uint32_t       dmub_psp_load_while_enabled;
    const uint8_t *vfct_data;
    uint32_t       vfct_len;

    /* Resource counters (must hit 0 leaks on teardown). */
    uint32_t  alloc_count;
    uint32_t  free_count;
    uint32_t  dma_alloc_count;
    uint32_t  dma_free_count;
    uint32_t  fw_load_count;
    uint32_t  fw_release_count;
    uint64_t  dma_next_mc;
    uint64_t  dma_next_pa;
    bool      override_dma_pa;
    uint64_t  forced_dma_pa;
    DmaEntry  dmas[M5_MAX_DMA_TRACK];

    /* Deferred work queue (simulates PASSIVE OS workqueue). */
    bool        defer_works;
    PendingWork works[16];

    /* MMIO / PCIe / doorbell telemetry. */
    uint32_t  mmio_reads;
    uint32_t  mmio_writes;
    uint32_t  gc_mmio_accesses;
    uint32_t  spm_mc_cntl_accesses;
    uint32_t  hqd_spi_reset_writes;
    uint32_t  gfxhub_ctx0_writes;
    uint32_t  pcie_reads;
    uint32_t  pcie_writes;
    bool      saw_pcie_mst_ctrl3_write;
    uint32_t  pcie_fb_en_writes;
    uint32_t  pcie_fb_en_last_val;
    bool      saw_pcie_fb_en_enable;
    bool      saw_pcie_fb_en_disable;
    uint32_t  pcie_ih_cntl_reads;
    uint32_t  pcie_ih_cntl_writes;
    uint32_t  pcie_ih_cntl_val;
    uint32_t  pcie_ih_cntl2_writes;
    uint32_t  pcie_ih_cntl2_val;
    uint32_t  pcie_bif0_cpm_val;
    uint32_t  pcie_bif0_cntl2_val;
    uint32_t  pcie_bif0_tx_pwr1_val;
    uint32_t  pcie_bif0_cg_writes;
    bool      saw_selfring_enable;
    bool      saw_selfring_disable;
    uint32_t  doorbell64_writes;
    uint32_t  sleep_calls;
    uint32_t  stall_calls;
    uint32_t  trap_calls;
    int       last_trap_err;

    /* SMU mailbox log & fault injection. */
    uint32_t  smu_msgs[M5_MAX_SMU_LOG];
    uint32_t  smu_msg_args[M5_MAX_SMU_LOG];
    uint32_t  smu_msg_count;
    uint32_t  smu_reject_msg;       /* 0 = accept all, else reject this PPSMC_MSG_* */
    uint32_t  smu_mock_gfxclk_mhz;
    uint32_t  smu_mock_fclk_mhz;
    uint64_t  smu_mock_dpm_mask;
    uint64_t  smu_driver_dram_addr;
    uint32_t  smu_set_dram_hi_count;
    uint32_t  smu_set_dram_lo_count;
    uint32_t  smu_transfer_s2d_count;
    uint32_t  smu_last_transfer_table;
    uint16_t  smu_mock_throttler_status;
    uint16_t  smu_mock_sock_power_mw;
    uint16_t  smu_mock_stapm_opn_w;
    uint16_t  smu_mock_stapm_cur_w;
    uint32_t  smu_mock_apu_power_mw;
    uint16_t  smu_mock_gfx_temp_centi;
    uint16_t  smu_mock_infra_gfx_max_mhz;

    /* PSP KM ring mock state. */
    uint64_t  psp_ring_mc;
    uint32_t  psp_ring_rptr_dw;
    uint32_t  psp_cmds_seen;
    bool      psp_fail_autoload;
    bool      psp_sos_dead;
    bool      psp_zero_tmr;
    bool      psp_ring_create_fail;
    bool      psp_poison_wptr;
    uint32_t  psp_poison_wptr_val;
    bool      psp_fail_destroy_tmr;
    uint32_t  mes_fw_ver_override;
    uint32_t  psp_fw_size_mec;
    bool      psp_saw_mec1_jt;
    bool      psp_saw_vcn_fw;
    bool      psp_zero_vcn_tmr;
    bool      missing_vcn_fw;
    uint32_t  vcn_mmio_accesses;
    uint32_t  vcn_mmio_before_powerup;
    uint32_t  vcn_powerup_count;
    uint32_t  vcn_powerdown_count;
    bool      vcn_powered_in_mock;
    bool      vcn_saw_powerdown_before_stop;
    bool      vcn_saw_powerdown_after_smu_unload;
    bool      vcn_saw_powerdown_after_psp_destroy;
    bool      vcn_saw_stop_pgfsm_write;
    bool      vcn_saw_static_pgfsm_off_write;
    bool      vcn_saw_dpg_unpause_write;
    uint32_t  vcn_pgfsm_at_first_powerdown;
    bool      vcn_fail_step2b_tlb;
    bool      vcn_saw_hotswap_log;
    bool      vcn_saw_ib_test_pass_log;
    bool      psp_saw_vcn_sram_load;
    uint32_t  psp_vcn_sram_bytes;
    uint32_t  psp_vcn_sram_pairs;
    bool      psp_fail_vcn_sram;
    bool      vcn_pgfsm_stop_timeout;
    bool      vcn_ring_test_timeout;
    bool      vcn_ib_test_timeout;
    uint32_t  vcn_doorbell32_writes;
    uint32_t  vcn_last_doorbell_wptr;
    uint32_t  vcn_rb_base_lo;
    uint32_t  vcn_rb_base_hi;
    uint32_t  vcn_rb_size_dw;
    uint64_t  vcn_ring_mc;
    uint32_t  vcn_ring_rptr_dw;
    bool      vcn_saw_cmd_end_on_ring;
    bool      smu_saw_prepare_unload;
    bool      psp_saw_destroy_tmr;

    /* SDMA0 regSDMA0_CNTL trap IRQ, ring buffer base & RPTR writeback telemetry. */
    uint32_t  sdma_cntl_writes;
    uint32_t  sdma_cntl_enable_writes;
    uint32_t  sdma_cntl_disable_writes;
    uint32_t  sdma_cntl_last_val;
    uint32_t  deny_sdma_cntl_write_at; /* 1-based write count to regSDMA0_CNTL to deny once */
    uint32_t  sdma_rb_base_lo;
    uint32_t  sdma_rb_base_hi;
    uint64_t  sdma_ring_mc;
    uint32_t  sdma_rptr_addr_lo;
    uint32_t  sdma_rptr_addr_hi;
    uint64_t  sdma_rptr_mc;
    bool      sdma_rptr_delay_armed;
    uint32_t  sdma_rptr_delay_stalls;
    uint64_t  sdma_rptr_target_dw;

    /* F32 CP (hdr_v=1.0) firmware test knobs. */
    bool      use_f32_cp_fw;
    bool      f32_mec_zero_jt;

    /* MES ring mock state. */
    uint64_t  mes_ring_mc;
    uint32_t  mes_ring_dw_mask;
    uint32_t  mes_ring_rptr_dw;
    MesPktLog mes_log[M5_MAX_MES_LOG];
    uint32_t  mes_log_count;
    bool      mes_unresponsive;
    uint32_t  mes_delay_sleeps;     /* >0: complete MES fence/status only after N sleep_ms ticks */
    PendingMesWrite pending_mes[4];

    /* Targeted fault injection knobs for every step & contracts. */
    bool      deny_nbio_write;
    bool      withhold_gmc_tlb_sem;
    bool      withhold_gfxhub_tlb_ack;
    uint32_t  fail_dma_alloc_at;    /* 1-based dma_alloc_count failure */
    uint32_t  fail_alloc_at;        /* 1-based alloc_count failure */
    uint32_t  dma_at_psp_toc;       /* dma_alloc_count when psp_13_0_4_toc.bin loads */
    uint32_t  alloc_at_psp_toc;     /* alloc_count when psp_13_0_4_toc.bin loads */
    bool      fail_cleaner_bo_alloc;
    bool      missing_mes_fw;
    bool      missing_sdma_fw;
    bool      corrupt_rlc_missing_srm;
    bool      gfx_bootload_timeout;
    bool      rlc_safe_mode_timeout;
    uint32_t  rlc_safe_mode_timeout_after; /* >0: allow N enter_safe_mode handshakes, then timeout */
    uint32_t  rlc_safe_mode_enter_writes;
    uint32_t  rlc_safe_mode_exit_writes;
    uint32_t  rlc_cgcg_ctrl_writes;
    uint32_t  rlc_pg_cntl_writes;
    bool      deny_rlc_cgcg_ctrl_write;
    bool      deny_rlc_pg_cntl_write;
    bool      strict_legion_allowlist;
    const NagiPhxInventory *strict_inv;
    uint32_t  strict_bar5_denials;
    uint32_t  strict_smn_denials;
    bool      record_cg_pg_order;
    uint32_t  cg_pg_order_log[64];
    uint32_t  cg_pg_order_count;
    uint32_t  log_count;
    bool      saw_cgpg_pre_log;
    bool      saw_cgpg_post_log;
    bool      saw_smu_metrics_detail_log;
    bool      saw_overlong_log;
    bool      saw_dpm_df_log;
    bool      saw_dpm_dcf_log;
    bool      saw_dpm_soc_log;
    bool      saw_dpm_socv_log;
    bool      saw_dpm_disp_log;
    bool      saw_dpm_dpp_log;
    bool      saw_overlong_dpm_log;
    uint32_t  dpm_df_log_count;
    char      last_dpm_df_log[128];
    char      last_dpm_dcf_log[128];
    char      last_dpm_soc_log[128];
    char      last_dpm_socv_log[128];
    char      last_dpm_disp_log[128];
    char      last_dpm_dpp_log[128];
    uint32_t  smu_raw160_hdr_count;
    uint32_t  smu_raw160_line_count;
    bool      saw_overlong_raw160_log;
    char      last_smu_raw160_hdr[128];
    char      last_smu_raw160_lines[5][128];
    bool      smu_mock_dpm_oob_counts;
    bool      smu_mock_dpm_zero_counts;
    uint32_t  athub_zero_base_accesses;
    bool      sdma_ring_test_timeout;
    bool      deny_gfxhub_write;
    bool      corrupt_mmhub_ctx0_readback;
    bool      corrupt_gfxhub_ctx0_readback;
    uint32_t corrupt_mmhub_vmid_readback; /* 1..15 to corrupt that VMID's MMVM_CONTEXTn_CNTL */
    uint32_t corrupt_gfxhub_vmid_readback; /* 1..15 to corrupt that VMID's GCVM_CONTEXTn_CNTL */
    bool      auto_complete_gfx_ib;
    bool      auto_emit_gfx_eop_on_ib;
    bool      auto_emit_stale_intermediate_eop;
    uint32_t  stale_eop_ts;
    uint32_t  eop_delay_sleeps;
    uint32_t  pending_eop_wait;
    uint32_t  pending_eop_packed;
    NagiPhxAdapter *self_adapter;
} M5Host;

#if defined(_MSC_VER) && !defined(__clang__) && !defined(__STDC_VERSION__)
static __declspec(thread) uint64_t g_m5_tid = 2001ULL;
#else
static _Thread_local uint64_t g_m5_tid = 2001ULL;
#endif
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
                /* MESAPI__ADD_QUEUE (#pragma pack(push, 4)): queue_type is at byte offset 108. */
                e->queue_type = rd32_le(pkt + 108u);
            } else if (opcode == MES_OP_REMOVE_QUEUE) {
                /* MESAPI__REMOVE_QUEUE (#pragma pack(push, 4)): queue_type is at byte offset 56. */
                e->queue_type = rd32_le(pkt + 56u);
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
                wr32_le(cmd_cpu + 864u + 16u, h->psp_zero_tmr ? 0u : 0x100000u);
            } else if (cmd_id == PSP_CMD_LOAD_IP_FW) {
                uint32_t fw_sz = rd32_le(cmd_cpu + 36u);
                uint32_t fw_type = rd32_le(cmd_cpu + 40u);
                if (fw_type == PSP_FW_CP_MEC) {
                    h->psp_fw_size_mec = fw_sz;
                } else if (fw_type == PSP_FW_CP_MEC_ME1) {
                    h->psp_saw_mec1_jt = true;
                } else if (fw_type == PSP_FW_VCN) {
                    h->psp_saw_vcn_fw = true;
                    if (!h->psp_zero_vcn_tmr) {
                        wr32_le(cmd_cpu + 864u + 8u, 0x12340000u);  /* resp.fw_addr_lo */
                        wr32_le(cmd_cpu + 864u + 12u, 0x000000F4u); /* resp.fw_addr_hi */
                    }
                } else if (fw_type == PSP_FW_DMUB) {
                    h->dmub_psp_load_count++;
                    if (h->dmub_mock_enabled &&
                        (h->regs[h->dmu_base2 + 0x01F6u] & 0x00010000u) != 0u) {
                        h->dmub_psp_load_while_enabled++;
                    }
                    if (h->dmub_mock_fail_psp_load) {
                        status = 0x300u;
                    }
                } else if (fw_type == PSP_FW_VCN0_RAM) {
                    uint64_t fw_mc = (uint64_t)rd32_le(cmd_cpu + 28u) |
                                     ((uint64_t)rd32_le(cmd_cpu + 32u) << 32);
                    h->psp_saw_vcn_sram_load = true;
                    h->psp_vcn_sram_bytes = fw_sz;
                    h->psp_vcn_sram_pairs = 0u;
                    if (fw_sz >= 8u && (fw_sz & 7u) == 0u && fw_sz <= 512u) {
                        uint8_t *sram_cpu = dma_mc_to_cpu(h, fw_mc, fw_sz);
                        if (sram_cpu) {
                            for (uint32_t off = 0u; off + 8u <= fw_sz; off += 8u) {
                                uint32_t reg_addr = rd32_le(sram_cpu + off);
                                if (reg_addr != 0u) {
                                    h->psp_vcn_sram_pairs++;
                                }
                            }
                        }
                    }
                    if (h->psp_fail_vcn_sram) {
                        status = 0x300u;
                    }
                }
            } else if (cmd_id == PSP_CMD_AUTOLOAD_RLC && h->psp_fail_autoload) {
                status = 0x100u;
            } else if (cmd_id == PSP_CMD_DESTROY_TMR) {
                h->psp_saw_destroy_tmr = true;
                if (h->psp_fail_destroy_tmr) {
                    status = 0x200u;
                }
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
        if (h->sdma_rptr_delay_armed && h->sdma_rptr_delay_stalls > 0u) {
            h->sdma_rptr_delay_stalls--;
            if (h->sdma_rptr_delay_stalls == 0u) {
                uint8_t *rp = dma_mc_to_cpu(h, h->sdma_rptr_mc, 8u);
                if (rp) {
                    uint64_t byte_off = h->sdma_rptr_target_dw << 2;
                    wr32_le(rp, (uint32_t)(byte_off & 0xFFFFFFFFULL));
                    wr32_le(rp + 4u, (uint32_t)(byte_off >> 32));
                }
                h->sdma_rptr_delay_armed = false;
            }
        }
    }
}

static void m5_sleep_ms(void *ctx, uint32_t msec)
{
    M5Host *h = (M5Host *)ctx;
    if (h) {
        h->sleep_calls++;
        h->fake_ns += (uint64_t)msec * 1000000ULL;
        m5_flush_pending_mes(h);
        if (h->pending_eop_wait > 0u) {
            h->pending_eop_wait--;
            if (h->pending_eop_wait == 0u && h->self_adapter && h->pending_eop_packed != 0u) {
                (void)nagi_phx_check_m5_runtime(h->self_adapter, "inject_ih_iv_full",
                                                h->pending_eop_packed, 0u, NULL);
                h->pending_eop_packed = 0u;
            }
        }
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

static void m5_run_pending_works(M5Host *h)
{
    if (!h) {
        return;
    }
    for (uint32_t i = 0u; i < 16u; i++) {
        if (h->works[i].pending) {
            void (*fn)(void *) = h->works[i].fn;
            void *arg = h->works[i].arg;
            h->works[i].pending = false;
            h->works[i].fn = NULL;
            h->works[i].arg = NULL;
            if (fn) {
                fn(arg);
            }
        }
    }
}

static bool m5_schedule_work(void *ctx, void (*fn)(void *), void *arg, uint32_t delay_ms)
{
    M5Host *h = (M5Host *)ctx;
    if (h && (h->defer_works || delay_ms > 0u || h->irql > NAGI_PHX_IRQL_PASSIVE)) {
        for (uint32_t i = 0u; i < 16u; i++) {
            if (!h->works[i].pending) {
                h->works[i].pending = true;
                h->works[i].fn = fn;
                h->works[i].arg = arg;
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

static bool m5_cancel_work_sync(void *ctx, void *arg)
{
    M5Host *h = (M5Host *)ctx;
    bool was_pending = false;
    if (h) {
        for (uint32_t i = 0u; i < 16u; i++) {
            if (h->works[i].pending && h->works[i].arg == arg) {
                h->works[i].pending = false;
                h->works[i].fn = NULL;
                h->works[i].arg = NULL;
                was_pending = true;
            }
        }
    }
    return was_pending;
}

static void *m5_alloc_zero(void *ctx, size_t bytes)
{
    M5Host *h = (M5Host *)ctx;
    void *p;
    if (h && h->fail_alloc_at != 0u && (h->alloc_count + 1u) == h->fail_alloc_at) {
        return NULL;
    }
    p = calloc(1u, bytes ? bytes : 1u);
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
    if (h->fail_cleaner_bo_alloc && size < 4096ULL && domain == 6u) {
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
    out_bo->in_system = ((domain & 4u) == 0u); /* GTT/CPU = system DMA; VRAM (4) = device memory */
    out_bo->gpu_mc_addr = h->dma_next_mc;
    out_bo->phys_addr = h->override_dma_pa ? h->forced_dma_pa : h->dma_next_pa;
    h->dma_next_mc += sz + 0x10000ULL;
    if (!h->override_dma_pa) {
        h->dma_next_pa += sz + 0x10000ULL;
    }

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
            if (h->dmas[i].mc_addr == h->mes_ring_mc) {
                h->mes_ring_mc = 0ULL;
                h->mes_ring_rptr_dw = 0u;
                h->mes_ring_dw_mask = 0u;
            }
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

static bool m5_check_legion_bar5_allowlist(const NagiPhxInventory *inv, uint32_t dword_off, bool is_write)
{
    uint32_t i;
    if (!inv || inv->bar5_mmio_len < 4ULL || ((uint64_t)dword_off << 2) > (inv->bar5_mmio_len - 4ULL)) {
        return false;
    }
    if (is_write) {
        for (i = 0u; i < inv->ip_row_count && i < NAGI_PHX_MAX_IP_ROWS; i++) {
            const NagiPhxIpRow *row = &inv->ip_rows[i];
            if (row->hw_id == NAGI_PHX_HWID_DMU) {
                if (row->base_count > 2u && row->bases[2] != 0u &&
                    dword_off >= row->bases[2] && (dword_off - row->bases[2]) < 0x0B00u) {
                    return false;
                }
                if (row->base_count > 3u && row->bases[3] != 0u &&
                    dword_off >= row->bases[3] && (dword_off - row->bases[3]) < 0x1000u) {
                    return false;
                }
            } else if (row->hw_id == NAGI_PHX_HWID_VCN && !inv->enable_vcn) {
                for (uint8_t s = 0u; s < row->base_count && s < NAGI_PHX_MAX_BASES; s++) {
                    if (row->bases[s] != 0u && dword_off >= row->bases[s] &&
                        (dword_off - row->bases[s]) < 0x600u) {
                        return false;
                    }
                }
            }
        }
    }
    if (inv->rmmio_remap_offset != 0ULL && (inv->rmmio_remap_offset & 3ULL) == 0ULL) {
        uint32_t rdw = (uint32_t)(inv->rmmio_remap_offset >> 2);
        if (dword_off >= rdw && (dword_off - rdw) < 2u) {
            return true;
        }
    }
    for (i = 0u; i < inv->ip_row_count && i < NAGI_PHX_MAX_IP_ROWS; i++) {
        const NagiPhxIpRow *row = &inv->ip_rows[i];
        if (row->harvest != (uint8_t)NAGI_PHX_HARVEST_PRESENT) {
            continue;
        }
        for (uint8_t s = 0u; s < row->base_count && s < NAGI_PHX_MAX_BASES; s++) {
            uint32_t b = row->bases[s];
            uint32_t span = 0u;
            if (((uint64_t)b * 4ULL) >= inv->bar5_mmio_len) {
                continue;
            }
            switch (row->hw_id) {
            case NAGI_PHX_HWID_NBIF:   span = (s == 0u) ? 0x20u : ((s == 1u) ? 0x80u : ((s == 2u) ? 0x200u : 0x1000u)); break;
            case NAGI_PHX_HWID_ATHUB:  span = 0x100u; break;
            case NAGI_PHX_HWID_HDP:    span = 0x180u; break;
            case NAGI_PHX_HWID_OSSSYS: span = 0x1C0u; break;
            case NAGI_PHX_HWID_MMHUB:  span = 0xC00u; break;
            case NAGI_PHX_HWID_LSDMA:  span = 0x200u; break;
            case NAGI_PHX_HWID_MP0:
            case NAGI_PHX_HWID_MP1:
            case NAGI_PHX_HWID_SMUIO:  span = 0x1000u; break;
            case NAGI_PHX_HWID_GC:
            case NAGI_PHX_HWID_SDMA0:  span = (s == 0u) ? 0x2200u : ((s == 1u) ? 0x6000u : 0x1000u); break;
            case NAGI_PHX_HWID_DMU:    span = is_write ? 0u : 0x2000u; break;
            case NAGI_PHX_HWID_VCN:    span = inv->enable_vcn ? 0x800u : (is_write ? 0u : 0x600u); break;
            default:                   span = 0u; break;
            }
            if (span != 0u && dword_off >= b && (dword_off - b) < span) {
                return true;
            }
            if (row->hw_id == NAGI_PHX_HWID_NBIF && s == 5u && dword_off >= b) {
                uint32_t rel = dword_off - b;
                if (rel >= 0x8E00u && rel < 0x8F00u) {
                    return true;
                }
            }
        }
    }
    return false;
}

static bool m5_check_legion_smn_allowlist(const NagiPhxInventory *inv, uint32_t reg_addr, bool is_rsmu_dword)
{
    uint32_t dw;
    if (!inv || reg_addr == 0u || (!is_rsmu_dword && (reg_addr & 3u) != 0u)) {
        return false;
    }
    dw = is_rsmu_dword ? reg_addr : (reg_addr >> 2);
    if (dw == 0u) {
        return false;
    }
    for (uint32_t i = 0u; i < inv->ip_row_count && i < NAGI_PHX_MAX_IP_ROWS; i++) {
        const NagiPhxIpRow *row = &inv->ip_rows[i];
        if (row->harvest != (uint8_t)NAGI_PHX_HARVEST_PRESENT) {
            continue;
        }
        if (row->hw_id == NAGI_PHX_HWID_NBIF) {
            if (row->base_count > 3u && dw >= row->bases[3]) {
                uint32_t rel = dw - row->bases[3];
                if (rel >= 0x4F0A00u && rel < 0x4F0C00u) {
                    return true;
                }
            }
            if (row->base_count > 5u && dw >= row->bases[5]) {
                uint32_t rel = dw - row->bases[5];
                if ((rel >= 0x8E00u && rel < 0x8F00u) ||
                    (rel >= 0xD200u && rel < 0xD300u) ||
                    (rel >= 0x420000u && rel < 0x420300u)) {
                    return true;
                }
            }
        }
    }
    return false;
}

enum {
    M5_EV_SOC21_CG  = 1u,
    M5_EV_GMC_CG    = 2u,
    M5_EV_IH_CG     = 3u,
    M5_EV_GC_CG     = 4u,
    M5_EV_GC_PG     = 5u,
    M5_EV_SDMA_FINI = 6u
};

static void m5_record_cgpg_event(M5Host *h, uint32_t ev)
{
    if (!h || !h->record_cg_pg_order) {
        return;
    }
    if (h->cg_pg_order_count > 0u && h->cg_pg_order_log[h->cg_pg_order_count - 1u] == ev) {
        return;
    }
    if (h->cg_pg_order_count < 64u) {
        h->cg_pg_order_log[h->cg_pg_order_count++] = ev;
    }
}

static bool m5_allow_mmio(void *ctx, uint32_t dword_off, bool is_write)
{
    M5Host *h = (M5Host *)ctx;
    if (!h) {
        return false;
    }
    if (h->strict_legion_allowlist && h->strict_inv) {
        if (!m5_check_legion_bar5_allowlist(h->strict_inv, dword_off, is_write)) {
            h->strict_bar5_denials++;
            return false;
        }
    }
    if (is_write && h->deny_rlc_cgcg_ctrl_write && dword_off == (h->gc_base1 + REG_GC_RLC_CGCG_CGLS_CTRL)) {
        return false;
    }
    if (is_write && h->deny_rlc_pg_cntl_write && dword_off == (h->gc_base1 + REG_GC_RLC_PG_CNTL)) {
        return false;
    }
    if (is_write && h->deny_nbio_write && dword_off == (h->nbio_base2 + REG_NBIO_SELFRING_CNTL)) {
        return false;
    }
    if (is_write && h->deny_gfxhub_write && dword_off >= h->gc_base0 && dword_off < (h->gc_base0 + 0x2000u)) {
        return false;
    }
    if (is_write && h->deny_sdma_cntl_write_at != 0u &&
        dword_off == (h->gc_base0 + REG_GC_SDMA0_CNTL) &&
        (h->sdma_cntl_writes + 1u) == h->deny_sdma_cntl_write_at) {
        h->deny_sdma_cntl_write_at = 0u;
        return false;
    }
    if (!is_write && h->dmub_mock_trap_on_scratch0_read_once && h->dmu_base2 != 0u &&
        dword_off == (h->dmu_base2 + 0x01E3u) &&
        (h->regs[h->dmu_base2 + 0x01F6u] & 0x00010000u) != 0u) {
        h->dmub_mock_trap_on_scratch0_read_once = false;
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

static bool is_vcn_mmio_reg(const M5Host *h, uint32_t off)
{
    if (h->vcn_base0 != 0u && off >= h->vcn_base0 && off < (h->vcn_base0 + 0x800u)) return true;
    if (h->vcn_base1 != 0u && off >= h->vcn_base1 && off < (h->vcn_base1 + 0x800u)) return true;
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
    if (dword_off == REG_ATHUB_MISC_CNTL_V3_0_1) {
        h->athub_zero_base_accesses++;
    }
    if (is_gc_mmio_reg(h, dword_off)) {
        h->gc_mmio_accesses++;
    }
    if (is_vcn_mmio_reg(h, dword_off)) {
        h->vcn_mmio_accesses++;
        if (h->vcn_powerup_count == 0u || !h->vcn_powered_in_mock) {
            h->vcn_mmio_before_powerup++;
        }
    }
    if (dword_off == (h->gc_base1 + REG_GC_RLC_SPM_MC_CNTL)) {
        h->spm_mc_cntl_accesses++;
    }
    if (dword_off < M5_REG_BANK_DWORDS) {
        val = h->regs[dword_off];
    }
    /* readback fault injection on MMHUB/GFXHUB VMID 0..15 CONTEXTn_CNTL (OR-in bad bit). */
    if (h->corrupt_mmhub_ctx0_readback && dword_off == (h->mmhub_base1 + REG_MMHUB_VM_CONTEXT0_CNTL)) {
        val |= 0x2u; /* Corrupt PAGE_TABLE_DEPTH bit on readback */
    }
    if (h->corrupt_gfxhub_ctx0_readback && dword_off == (h->gc_base0 + REG_GC_VM_CONTEXT0_CNTL)) {
        val |= 0x8u; /* Corrupt PAGE_TABLE_BLOCK_SIZE bit on readback */
    }
    if (h->corrupt_mmhub_vmid_readback >= 1u && h->corrupt_mmhub_vmid_readback <= 15u &&
        dword_off == (h->mmhub_base1 + REG_MMHUB_VM_CONTEXT0_CNTL + h->corrupt_mmhub_vmid_readback)) {
        val |= 0x80u; /* Corrupt RETRY_PERMISSION_OR_INVALID_PAGE_FAULT (bit 7 = 0x80) on VMID 7 or 15! */
    }
    if (h->corrupt_gfxhub_vmid_readback >= 1u && h->corrupt_gfxhub_vmid_readback <= 15u &&
        dword_off == (h->gc_base0 + REG_GC_VM_CONTEXT0_CNTL + h->corrupt_gfxhub_vmid_readback)) {
        val |= 0x80u; /* Corrupt RETRY_PERMISSION_OR_INVALID_PAGE_FAULT (bit 7 = 0x80) on VMID 7 or 15! */
    }
    /* MMHUB TLB invalidation semaphore (ENG0..ENG17). */
    if (!h->withhold_gmc_tlb_sem &&
        dword_off >= (h->mmhub_base1 + 0x0751u) && dword_off < (h->mmhub_base1 + 0x0751u + 18u)) {
        val = 1u;
        if (h->vcn_probe) h->vcn_probe->sem = dword_off;
    }
    if (h->vcn_probe && h->vcn_probe->req && !h->vcn_probe->ack) {
        h->vcn_probe->ack = dword_off;
        val = h->vcn_probe->bit;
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
    if (!h->withhold_gfxhub_tlb_ack &&
        dword_off >= (h->gc_base0 + 0x16BDu) && dword_off <= (h->gc_base0 + 0x16CEu)) {
        val = 0xFFFFu;
    }
    /* PSP C2PMSG_64 ready bit (bit 31 = 1, unless psp_ring_create_fail injected for). */
    if (dword_off == (h->mp0_base0 + REG_MP0_C2PMSG_64)) {
        if (h->psp_ring_create_fail) {
            val &= ~0x80000000u;
        } else {
            val |= 0x80000000u;
        }
    }
    /* PSP C2PMSG_67 wptr poison for C2 OOB/unaligned/wrap tests. */
    if (h->psp_poison_wptr && dword_off == (h->mp0_base0 + REG_MP0_C2PMSG_67)) {
        val = h->psp_poison_wptr_val;
    }
    /* PSP SOS alive C2PMSG_81 != 0 (unless psp_sos_dead fault injected). */
    if (dword_off == (h->mp0_base0 + REG_MP0_C2PMSG_81)) {
        val = h->psp_sos_dead ? 0u : 0x1u;
    }
    /* RLC bootload status: bit 31 = BOOTLOAD_COMPLETE unless fault injected. */
    if (dword_off == (h->gc_base1 + REG_GC_RLC_BOOTLOAD_STATUS)) {
        val = h->gfx_bootload_timeout ? 0u : 0x80000000u;
    }
    /* CP MES version register: GP3_LO = sched/kiq version 0x93 (or mes_fw_ver_override for). */
    if (dword_off == (h->gc_base1 + REG_GC_CP_MES_GP0_LO) ||
        dword_off == (h->gc_base1 + REG_GC_CP_MES_GP1_LO) ||
        dword_off == (h->gc_base1 + REG_GC_CP_MES_GP3_LO)) {
        val = h->mes_fw_ver_override ? h->mes_fw_ver_override : 0x00000093u;
    }
    /* VCN 4.0.2 LMI status clean bits (all read/write/UMC clean flags set when idle). */
    if (h->vcn_base1 != 0u && dword_off == (h->vcn_base1 + REG_VCN_UVD_LMI_STATUS)) {
        val = 0xFFFFFFFFu;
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
    if (h->vcn_probe && h->vcn_probe->sem && !h->vcn_probe->req) {
        h->vcn_probe->req = dword_off;
        h->vcn_probe->value = val;
    }
    if (dword_off == REG_ATHUB_MISC_CNTL_V3_0_1) {
        h->athub_zero_base_accesses++;
    }
    if (h->record_cg_pg_order) {
        if (h->hdp_base0 != 0u &&
            (dword_off == (h->hdp_base0 + REG_HDP_CLK_CNTL) ||
             dword_off == (h->hdp_base0 + REG_HDP_MEM_POWER_CTRL))) {
            m5_record_cgpg_event(h, M5_EV_SOC21_CG);
        } else if (dword_off == (h->mmhub_base1 + REG_MMHUB_ATC_L2_MISC_CG) ||
                   (h->athub_base0 != 0u && dword_off == (h->athub_base0 + REG_ATHUB_MISC_CNTL_V3_0_1))) {
            m5_record_cgpg_event(h, M5_EV_GMC_CG);
        } else if (h->oss_base0 != 0u && dword_off == (h->oss_base0 + REG_OSS_IH_CLK_CTRL)) {
            m5_record_cgpg_event(h, M5_EV_IH_CG);
        } else if (dword_off == (h->gc_base1 + REG_GC_RLC_CGCG_CGLS_CTRL) ||
                   dword_off == (h->gc_base1 + REG_GC_RLC_CGTT_MGCG_OVERRIDE)) {
            m5_record_cgpg_event(h, M5_EV_GC_CG);
        } else if (dword_off == (h->gc_base1 + REG_GC_RLC_PG_CNTL) ||
                   dword_off == (h->gc_base1 + REG_GC_RLC_PG_DELAY_3)) {
            m5_record_cgpg_event(h, M5_EV_GC_PG);
        }
    }
    if (is_gc_mmio_reg(h, dword_off)) {
        h->gc_mmio_accesses++;
    }
    if (is_vcn_mmio_reg(h, dword_off)) {
        h->vcn_mmio_accesses++;
        if (h->vcn_powerup_count == 0u || !h->vcn_powered_in_mock) {
            h->vcn_mmio_before_powerup++;
        }
    }
    if (dword_off == (h->gc_base1 + REG_GC_RLC_SPM_MC_CNTL)) {
        h->spm_mc_cntl_accesses++;
    }
    if (dword_off == (h->gc_base0 + REG_GC_VM_CTX0_PT_START_LO)) {
        h->gfxhub_ctx0_writes++;
    }
    if (dword_off == (h->gc_base0 + REG_GC_CP_HQD_DEQUEUE_REQ) ||
        dword_off == (h->gc_base0 + REG_GC_SPI_COMPUTE_QUEUE_RESET)) {
        h->hqd_spi_reset_writes++;
    }
    uint32_t prev_val = (dword_off < M5_REG_BANK_DWORDS) ? h->regs[dword_off] : 0u;
    if (dword_off < M5_REG_BANK_DWORDS) {
        h->regs[dword_off] = val;
    }
    /* RLC safe mode handshake: hardware clears CMD bit 0 once safe mode is entered (unless timeout injected).
     * Track enter (CMD=1, MESSAGE!=0) vs exit (CMD=1, MESSAGE==0) and CG/PG register write counts. */
    if (dword_off == (h->gc_base1 + REG_GC_RLC_CGCG_CGLS_CTRL)) {
        h->rlc_cgcg_ctrl_writes++;
    } else if (dword_off == (h->gc_base1 + REG_GC_RLC_PG_CNTL)) {
        h->rlc_pg_cntl_writes++;
    }
    if (dword_off == (h->gc_base1 + REG_GC_RLC_SAFE_MODE) && (val & 1u) != 0u) {
        if ((val & ~1u) != 0u) {
            h->rlc_safe_mode_enter_writes++;
            if (h->rlc_safe_mode_timeout_after > 0u) {
                h->rlc_safe_mode_timeout_after--;
                if (h->rlc_safe_mode_timeout_after == 0u) {
                    h->rlc_safe_mode_timeout = true;
                }
            }
        } else {
            h->rlc_safe_mode_exit_writes++;
        }
        if (!h->rlc_safe_mode_timeout) {
            h->regs[dword_off] = val & ~1u;
        }
    }
    /* NBIO doorbell selfring aperture enable/disable tracking. */
    if (dword_off == (h->nbio_base2 + REG_NBIO_SELFRING_CNTL)) {
        if ((val & 1u) != 0u) {
            h->saw_selfring_enable = true;
        } else {
            h->saw_selfring_disable = true;
        }
    }
    /* CP HQD dequeue clears ACTIVE immediately (bit 0 or bit 1 = drain+reset). */
    if (dword_off == (h->gc_base0 + REG_GC_CP_HQD_DEQUEUE_REQ) && (val & 0x3u) != 0u) {
        h->regs[h->gc_base0 + REG_GC_CP_HQD_ACTIVE] = 0u;
    }
    /* SDMA0 regSDMA0_CNTL.TRAP_ENABLE (bit 0) transitions, ring base, and RPTR writeback address tracking. */
    if (dword_off == (h->gc_base0 + REG_GC_SDMA0_CNTL)) {
        h->sdma_cntl_writes++;
        h->sdma_cntl_last_val = val;
        if ((prev_val & 1u) == 0u && (val & 1u) != 0u) {
            h->sdma_cntl_enable_writes++;
        } else if ((prev_val & 1u) != 0u && (val & 1u) == 0u) {
            h->sdma_cntl_disable_writes++;
            m5_record_cgpg_event(h, M5_EV_SDMA_FINI);
        }
    } else if (dword_off == (h->gc_base0 + REG_GC_SDMA0_QUEUE0_RB_BASE)) {
        h->sdma_rb_base_lo = val;
        h->sdma_ring_mc = ((uint64_t)h->sdma_rb_base_lo << 8) | ((uint64_t)h->sdma_rb_base_hi << 40);
    } else if (dword_off == (h->gc_base0 + REG_GC_SDMA0_QUEUE0_RB_BASE_HI)) {
        h->sdma_rb_base_hi = val;
        h->sdma_ring_mc = ((uint64_t)h->sdma_rb_base_lo << 8) | ((uint64_t)h->sdma_rb_base_hi << 40);
    } else if (dword_off == (h->gc_base0 + REG_GC_SDMA0_QUEUE0_RB_RPTR_LO)) {
        h->sdma_rptr_addr_lo = val;
        h->sdma_rptr_mc = (uint64_t)h->sdma_rptr_addr_lo | ((uint64_t)h->sdma_rptr_addr_hi << 32);
    } else if (dword_off == (h->gc_base0 + REG_GC_SDMA0_QUEUE0_RB_RPTR_HI)) {
        h->sdma_rptr_addr_hi = val;
        h->sdma_rptr_mc = (uint64_t)h->sdma_rptr_addr_lo | ((uint64_t)h->sdma_rptr_addr_hi << 32);
    }
    /* VCN 4.0.2 DPG / PGFSM power-gating handshake, VCPU start -> IDLE, and unified ring base tracking. */
    if (h->vcn_base1 != 0u) {
        if (dword_off == (h->vcn_base1 + REG_VCN_UVD_DPG_PAUSE)) {
            if ((prev_val & 0x4u) != 0u && (val & 0x4u) == 0u) {
                /* Unpausing DPG clears ACK (bit 3) and transitions UVD_POWER_STATUS to 1 (idle). */
                h->vcn_saw_dpg_unpause_write = true;
                h->regs[h->vcn_base1 + REG_VCN_UVD_DPG_PAUSE] = val & ~0x8u;
                h->regs[h->vcn_base1 + REG_VCN_UVD_POWER_STATUS] =
                    (h->regs[h->vcn_base1 + REG_VCN_UVD_POWER_STATUS] & ~0x3u) | 1u;
            }
        } else if (dword_off == (h->vcn_base1 + REG_VCN_UVD_POWER_STATUS)) {
            if ((prev_val & 0x4u) != 0u && (val & 0x4u) == 0u) {
                /* Falling edge of UVD_PG_MODE only marks clean DPG stop when VCN tiles are not
                 * statically powered ON (PGFSM == 0x0 with live UVD_STATUS != 0 requires static stop). */
                uint32_t pgfsm_now = h->regs[h->vcn_base1 + REG_VCN_UVD_PGFSM_STATUS] & 0x3F3FFFFFu;
                if (pgfsm_now == 0x2A2AAAAAu || h->regs[h->vcn_base1 + REG_VCN_UVD_STATUS] == 0u) {
                    h->vcn_saw_stop_pgfsm_write = true;
                }
            }
        } else if (dword_off == (h->vcn_base1 + REG_VCN_UVD_PGFSM_CONFIG)) {
            uint32_t target_status = (val & 0xAAAAAAAAu) & 0x3F3FFFFFu;
            if ((val & 0x3u) == 2u) {
                h->vcn_saw_stop_pgfsm_write = true;
                h->vcn_saw_static_pgfsm_off_write = true;
                if (!h->vcn_pgfsm_stop_timeout) {
                    h->regs[h->vcn_base1 + REG_VCN_UVD_PGFSM_STATUS] = target_status;
                }
            } else {
                h->regs[h->vcn_base1 + REG_VCN_UVD_PGFSM_STATUS] = target_status;
            }
        } else if (dword_off == (h->vcn_base1 + REG_VCN_UVD_VCPU_CNTL)) {
            if ((val & 0x200u) != 0u) { /* CLK_EN set -> VCPU booted & idle */
                h->regs[h->vcn_base1 + REG_VCN_UVD_STATUS] = 0x2u; /* UVD_STATUS__IDLE */
            }
        } else if (dword_off == (h->vcn_base1 + REG_VCN_UVD_RB_BASE_LO)) {
            h->vcn_rb_base_lo = val;
            h->vcn_ring_mc = (uint64_t)h->vcn_rb_base_lo | ((uint64_t)h->vcn_rb_base_hi << 32);
        } else if (dword_off == (h->vcn_base1 + REG_VCN_UVD_RB_BASE_HI)) {
            h->vcn_rb_base_hi = val;
            h->vcn_ring_mc = (uint64_t)h->vcn_rb_base_lo | ((uint64_t)h->vcn_rb_base_hi << 32);
        } else if (dword_off == (h->vcn_base1 + REG_VCN_UVD_RB_SIZE)) {
            h->vcn_rb_size_dw = val;
        } else if (dword_off == (h->vcn_base1 + REG_VCN_UVD_RB_RPTR)) {
            h->vcn_ring_rptr_dw = val;
        }
    }
    /* DMUB 3.1.4 seg2 mock:
     *   DMCUB_CNTL  (0x01F6): bit 16 (0x00010000) = DMCUB_ENABLE, bit 20 (0x00100000) = PWAIT_MODE_STATUS
     *   DMCUB_CNTL2 (0x0200): bit 0  (0x00000001) = DMCUB_SOFT_RESET
     *   DMCUB_GPINT_DATAIN1 (0x01F8): bits 31:28 (0xF0000000) = status */
    if (h->dmub_mock_enabled && h->dmu_base2 != 0u &&
        dword_off >= h->dmu_base2 && dword_off < (h->dmu_base2 + 0x0400u)) {
        uint32_t rel = dword_off - h->dmu_base2;
        if (rel == 0x01F8u) { /* DMCUB_GPINT_DATAIN1 */
            if ((val & 0xF0000000u) != 0u) {
                h->regs[dword_off] = val & ~0xF0000000u;
                h->regs[h->dmu_base2 + 0x01EAu] = 0x00000004u; /* STOP_FW_RESPONSE */
                h->regs[h->dmu_base2 + 0x01F6u] |= 0x00100000u; /* PWAIT_MODE_STATUS (bit 20) */
            }
        } else if (rel == 0x01F6u) { /* DMCUB_CNTL */
            if (h->dmub_mock_sticky_enable) {
                h->regs[dword_off] |= 0x00010000u; /* DMCUB_ENABLE (bit 16) */
            } else if ((val & 0x00010000u) == 0u) {
                h->dmub_halt_count++;
                if (!h->psp_saw_destroy_tmr) {
                    h->dmub_halt_before_psp_destroy++;
                }
            }
        } else if (rel == 0x0200u) { /* DMCUB_CNTL2 */
            if ((val & 1u) == 0u && (h->regs[h->dmu_base2 + 0x01F6u] & 0x00010000u) != 0u) {
                h->dmub_release_count++;
                if (!h->dmub_mock_timeout_autoload) {
                    h->regs[h->dmu_base2 + 0x01E3u] = 0x00000003u; /* SCRATCH0: dal_fw|mailbox_rdy */
                    h->regs[h->dmu_base2 + 0x01E4u] = 0x08006200u; /* SCRATCH1: DAL fw ver */
                }
            }
        }
    }
    if (dword_off == (h->mp0_base0 + REG_MP0_C2PMSG_69)) {
        h->psp_ring_mc = (h->psp_ring_mc & 0xFFFFFFFF00000000ULL) | (uint64_t)val;
        h->psp_ring_rptr_dw = 0u;
    } else if (dword_off == (h->mp0_base0 + REG_MP0_C2PMSG_70)) {
        h->psp_ring_mc = (h->psp_ring_mc & 0x00000000FFFFFFFFULL) | ((uint64_t)val << 32);
    } else if (dword_off == (h->mp0_base0 + REG_MP0_C2PMSG_67)) {
        m5_process_psp_ring(h, val);
    }
    /* SMU 13.0.4 MP1 mailbox (C2PMSG_66 msg -> C2PMSG_90 resp, C2PMSG_82 arg/out). */
    if (dword_off == (h->mp1_base1 + REG_MP1_C2PMSG_66)) {
        uint32_t arg0 = h->regs[h->mp1_base1 + REG_MP1_C2PMSG_82];
        if (h->smu_msg_count < M5_MAX_SMU_LOG) {
            h->smu_msgs[h->smu_msg_count] = val;
            h->smu_msg_args[h->smu_msg_count] = arg0;
            h->smu_msg_count++;
        }
        if (h->smu_reject_msg != 0u && val == h->smu_reject_msg) {
            h->regs[h->mp1_base1 + REG_MP1_C2PMSG_90] = 0xFEu; /* SMU_RESP_Failed */
        } else {
            if (val == PPSMC_MSG_POWER_UP_VCN) {
                h->vcn_powerup_count++;
                h->vcn_powered_in_mock = true;
                h->vcn_saw_stop_pgfsm_write = false;
                if (h->vcn_fail_step2b_tlb) {
                    h->withhold_gmc_tlb_sem = true;
                }
            } else if (val == PPSMC_MSG_POWER_DOWN_VCN) {
                if (h->vcn_fail_step2b_tlb) {
                    h->withhold_gmc_tlb_sem = false;
                }
                if (h->vcn_powerdown_count == 0u && h->vcn_base1 != 0u) {
                    h->vcn_pgfsm_at_first_powerdown = h->regs[h->vcn_base1 + REG_VCN_UVD_PGFSM_STATUS];
                }
                h->vcn_powerdown_count++;
                h->vcn_powered_in_mock = false;
                if (!h->vcn_saw_stop_pgfsm_write) {
                    h->vcn_saw_powerdown_before_stop = true;
                }
                if (h->smu_saw_prepare_unload) {
                    h->vcn_saw_powerdown_after_smu_unload = true;
                }
                if (h->psp_saw_destroy_tmr) {
                    h->vcn_saw_powerdown_after_psp_destroy = true;
                }
            } else if (val == PPSMC_MSG_PREPARE_MP1_UNLOAD) {
                h->smu_saw_prepare_unload = true;
            } else if (val == PPSMC_MSG_GFX_DRIVER_RESET) {
                if (h->dmub_mock_enabled &&
                    (h->regs[h->dmu_base2 + 0x01F6u] & 0x00010000u) == 0u) {
                    h->dmub_halt_before_mode2++;
                }
            } else if (val == PPSMC_MSG_GET_GFXCLK_FREQ) {
                h->regs[h->mp1_base1 + REG_MP1_C2PMSG_82] = h->smu_mock_gfxclk_mhz;
            } else if (val == PPSMC_MSG_GET_FCLK_FREQ) {
                h->regs[h->mp1_base1 + REG_MP1_C2PMSG_82] = h->smu_mock_fclk_mhz;
            } else if (val == PPSMC_MSG_GET_ENABLED_FEATURES) {
                h->regs[h->mp1_base1 + REG_MP1_C2PMSG_82] =
                    (arg0 == 0u) ? (uint32_t)(h->smu_mock_dpm_mask & 0xFFFFFFFFULL)
                                 : (uint32_t)(h->smu_mock_dpm_mask >> 32);
            } else if (val == PPSMC_MSG_SET_DRIVER_DRAM_HI) {
                h->smu_driver_dram_addr = (h->smu_driver_dram_addr & 0xFFFFFFFFULL) | ((uint64_t)arg0 << 32);
                h->smu_set_dram_hi_count++;
            } else if (val == PPSMC_MSG_SET_DRIVER_DRAM_LO) {
                h->smu_driver_dram_addr = (h->smu_driver_dram_addr & 0xFFFFFFFF00000000ULL) | (uint64_t)arg0;
                h->smu_set_dram_lo_count++;
            } else if (val == PPSMC_MSG_TRANSFER_SMU2DRAM) {
                uint8_t *dst = dma_mc_to_cpu(h, h->smu_driver_dram_addr, 304u);
                h->smu_transfer_s2d_count++;
                h->smu_last_transfer_table = arg0;
                if (dst && arg0 == SMU_TABLE_ID_DPMCLOCKS) {
                    /* Exact DpmClocks_t layout (smu13_driver_if_v13_0_4.h:104-141, 304 bytes):
                     * DcfClocks[0..7] @ 0, DispClocks[0..7] @ 32, DppClocks[0..7] @ 64,
                     * SocClocks[0..7] @ 96, SocVoltage[0..7] @ 192,
                     * DfPstateTable[0..3] @ 224 (16 B each: FClk, MemClk, Voltage, WckRatio),
                     * NumDcfClkLevelsEnabled @ 288, NumDispClkLevelsEnabled @ 289,
                     * NumSocClkLevelsEnabled @ 290, NumDfPstatesEnabled @ 292,
                     * MinGfxClk @ 296, MaxGfxClk @ 300. */
                    memset(dst, 0, 304u);
                    wr32_le(dst + 0u,   400u);
                    wr32_le(dst + 4u,   600u);
                    wr32_le(dst + 8u,   900u);
                    wr32_le(dst + 12u,  1200u);
                    wr32_le(dst + 28u,  1500u); /* tail slot [7] past NumDcfClkLevelsEnabled */
                    wr32_le(dst + 32u,  500u);
                    wr32_le(dst + 36u,  750u);
                    wr32_le(dst + 60u,  1350u); /* tail slot [7] DispClocks */
                    wr32_le(dst + 64u,  500u);
                    wr32_le(dst + 68u,  750u);
                    wr32_le(dst + 92u,  1300u); /* tail slot [7] DppClocks */
                    wr32_le(dst + 96u,  400u);
                    wr32_le(dst + 100u, 800u);
                    wr32_le(dst + 104u, 1200u);
                    wr32_le(dst + 124u, 1400u); /* tail slot [7] SocClocks */
                    wr32_le(dst + 192u, 2800u);
                    wr32_le(dst + 196u, 3200u);
                    wr32_le(dst + 200u, 3600u);
                    wr32_le(dst + 204u, 4000u);
                    wr32_le(dst + 220u, 4200u); /* tail slot [7] SocVoltage */
                    wr32_le(dst + 224u + 0u,  1800u); wr32_le(dst + 224u + 4u,  3200u);
                    wr32_le(dst + 224u + 8u,  4400u); dst[224u + 12u] = 2u;
                    wr32_le(dst + 240u + 0u,  1200u); wr32_le(dst + 240u + 4u,  2400u);
                    wr32_le(dst + 240u + 8u,  3800u); dst[240u + 12u] = 2u;
                    wr32_le(dst + 256u + 0u,  800u);  wr32_le(dst + 256u + 4u,  1600u);
                    wr32_le(dst + 256u + 8u,  3200u); dst[256u + 12u] = 1u;
                    wr32_le(dst + 272u + 0u,  400u);  wr32_le(dst + 272u + 4u,  800u);
                    wr32_le(dst + 272u + 8u,  2800u); dst[272u + 12u] = 1u;
                    dst[288] = h->smu_mock_dpm_zero_counts ? 0u : (h->smu_mock_dpm_oob_counts ? 99u : 4u);
                    dst[289] = h->smu_mock_dpm_zero_counts ? 0u : (h->smu_mock_dpm_oob_counts ? 99u : 2u);
                    dst[290] = h->smu_mock_dpm_zero_counts ? 0u : (h->smu_mock_dpm_oob_counts ? 99u : 3u);
                    dst[292] = h->smu_mock_dpm_zero_counts ? 0u : (h->smu_mock_dpm_oob_counts ? 99u : 4u);
                    wr32_le(dst + 296u, 800u);  /* MinGfxClk */
                    wr32_le(dst + 300u, 2700u); /* MaxGfxClk */
                } else if (dst && arg0 == SMU_TABLE_ID_SMU_METRICS) {
                    /* Exact SmuMetrics_t layout (smu13_driver_if_v13_0_4.h, 160 bytes):
                     * GfxclkFrequency @ 0, SocclkFrequency @ 2, MemclkFrequency @ 8, GfxActivity @ 12,
                     * GfxTemperature @ 80, SocTemperature @ 82, ThrottlerStatus @ 84,
                     * CurrentSocketPower @ 86, StapmOpnLimit @ 88, StapmCurrentLimit @ 90,
                     * ApuPower @ 92, InfrastructureCpuMaxFreq @ 108, InfrastructureGfxMaxFreq @ 110,
                     * SkinTemp @ 112, AverageGfxclkFrequency @ 120, AverageFclkFrequency @ 122,
                     * AverageSocketPower @ 136, MetricsCounter @ 156. */
                    memset(dst, 0, 160u);
                    wr32_le(dst + 0u,   (uint32_t)2449u | ((uint32_t)1200u << 16));
                    wr32_le(dst + 4u,   (uint32_t)600u  | ((uint32_t)400u  << 16)); /* VclkFrequency, DclkFrequency */
                    wr32_le(dst + 8u,   (uint32_t)3200u);
                    wr32_le(dst + 12u,  (uint32_t)9850u | ((uint32_t)250u  << 16)); /* GfxActivity, UvdActivity */
                    wr32_le(dst + 16u,  (uint32_t)910u  | ((uint32_t)850u  << 16)); /* Voltage[0..1] */
                    wr32_le(dst + 20u,  (uint32_t)13500u | ((uint32_t)5100u << 16)); /* Current[0..1] */
                    wr32_le(dst + 24u,  (uint32_t)12345u | ((uint32_t)4321u << 16)); /* Power[0]=VDDGFX, Power[1]=VDDSOC */
                    wr32_le(dst + 28u,  (uint32_t)3400u | ((uint32_t)3500u << 16)); /* CoreFrequency[0..1] */
                    wr32_le(dst + 44u,  (uint32_t)1800u | ((uint32_t)1900u << 16)); /* CorePower[0..1] */
                    wr32_le(dst + 60u,  (uint32_t)6100u | ((uint32_t)6200u << 16)); /* CoreTemperature[0..1] */
                    wr32_le(dst + 76u,  (uint32_t)3300u | ((uint32_t)5900u << 16)); /* L3Frequency, L3Temperature */
                    wr32_le(dst + 80u,  (uint32_t)h->smu_mock_gfx_temp_centi | ((uint32_t)6800u << 16));
                    wr32_le(dst + 84u,  (uint32_t)h->smu_mock_throttler_status | ((uint32_t)h->smu_mock_sock_power_mw << 16));
                    wr32_le(dst + 88u,  (uint32_t)h->smu_mock_stapm_opn_w | ((uint32_t)h->smu_mock_stapm_cur_w << 16));
                    wr32_le(dst + 92u,  h->smu_mock_apu_power_mw);
                    wr32_le(dst + 100u, (uint32_t)25000u | ((uint32_t)12000u << 16)); /* VddTdcValue, SocTdcValue */
                    wr32_le(dst + 104u, (uint32_t)40000u | ((uint32_t)18000u << 16)); /* VddEdcValue, SocEdcValue */
                    wr32_le(dst + 108u, (uint32_t)5100u | ((uint32_t)h->smu_mock_infra_gfx_max_mhz << 16));
                    wr32_le(dst + 112u, (uint32_t)4100u);
                    wr32_le(dst + 116u, (uint32_t)6700u | ((uint32_t)128u << 16)); /* CurTemp, FilterAlphaValue */
                    wr32_le(dst + 120u, (uint32_t)2430u | ((uint32_t)1800u << 16));
                    wr32_le(dst + 124u, (uint32_t)9000u | ((uint32_t)1150u << 16)); /* AvgGfxActivity, AvgSocclk */
                    wr32_le(dst + 128u, (uint32_t)580u  | ((uint32_t)210u  << 16)); /* AvgVclk, AvgVcnActivity */
                    wr32_le(dst + 136u, (uint32_t)29500u | ((uint32_t)14000u << 16)); /* AvgSocketPower, AvgCorePower */
                    wr32_le(dst + 140u, (uint32_t)85u   | ((uint32_t)90u   << 16)); /* AvgCoreC0Residency[0..1] */
                    wr32_le(dst + 156u, 1000u);
                }
            }
            h->regs[h->mp1_base1 + REG_MP1_C2PMSG_90] = 1u;    /* SMU_RESP_OK */
        }
    }
}

static uint32_t m5_pcie_rreg32(void *ctx, uint32_t reg_addr)
{
    M5Host *h = (M5Host *)ctx;
    if (h) {
        h->pcie_reads++;
        if (h->strict_legion_allowlist && h->strict_inv &&
            !m5_check_legion_smn_allowlist(h->strict_inv, reg_addr, false)) {
            h->strict_smn_denials++;
            return 0xFFFFFFFFu;
        }
        if (reg_addr == ((h->nbio_base5 + REG_NBIO_BIF_BX1_INTERRUPT_CNTL) << 2)) {
            h->pcie_ih_cntl_reads++;
            return h->pcie_ih_cntl_val;
        }
        if (reg_addr == ((h->nbio_base5 + REG_NBIO_CPM_CONTROL) << 2)) {
            return h->pcie_bif0_cpm_val;
        }
        if (reg_addr == ((h->nbio_base5 + REG_NBIO_PCIE_CNTL2) << 2)) {
            return h->pcie_bif0_cntl2_val;
        }
        if (reg_addr == ((h->nbio_base5 + REG_NBIO_PCIE_TX_POWER_CTRL_1) << 2)) {
            return h->pcie_bif0_tx_pwr1_val;
        }
    }
    return 0u;
}

static void m5_pcie_wreg32(void *ctx, uint32_t reg_addr, uint32_t val)
{
    M5Host *h = (M5Host *)ctx;
    if (h) {
        h->pcie_writes++;
        if (h->strict_legion_allowlist && h->strict_inv &&
            !m5_check_legion_smn_allowlist(h->strict_inv, reg_addr, false)) {
            h->strict_smn_denials++;
            return;
        }
        if (reg_addr == ((h->nbio_base5 + REG_NBIO_PCIE_MST_CTRL_3) << 2)) {
            h->saw_pcie_mst_ctrl3_write = true;
        } else if (reg_addr == ((h->nbio_base5 + REG_NBIO_CPM_CONTROL) << 2)) {
            h->pcie_bif0_cpm_val = val;
            h->pcie_bif0_cg_writes++;
            m5_record_cgpg_event(h, M5_EV_SOC21_CG);
        } else if (reg_addr == ((h->nbio_base5 + REG_NBIO_PCIE_CNTL2) << 2)) {
            h->pcie_bif0_cntl2_val = val;
            h->pcie_bif0_cg_writes++;
            m5_record_cgpg_event(h, M5_EV_SOC21_CG);
        } else if (reg_addr == ((h->nbio_base5 + REG_NBIO_PCIE_TX_POWER_CTRL_1) << 2)) {
            h->pcie_bif0_tx_pwr1_val = val;
            h->pcie_bif0_cg_writes++;
            m5_record_cgpg_event(h, M5_EV_SOC21_CG);
        } else if (reg_addr == ((h->nbio_base5 + REG_NBIO_BIF_BX1_BIF_FB_EN) << 2)) {
            h->pcie_fb_en_writes++;
            h->pcie_fb_en_last_val = val;
            if (val != 0u) {
                h->saw_pcie_fb_en_enable = true;
            } else {
                h->saw_pcie_fb_en_disable = true;
            }
        } else if (reg_addr == ((h->nbio_base5 + REG_NBIO_BIF_BX1_INTERRUPT_CNTL) << 2)) {
            h->pcie_ih_cntl_writes++;
            h->pcie_ih_cntl_val = val;
        } else if (reg_addr == ((h->nbio_base5 + REG_NBIO_BIF_BX1_INTERRUPT_CNTL2) << 2)) {
            h->pcie_ih_cntl2_writes++;
            h->pcie_ih_cntl2_val = val;
        }
    }
}

static uint32_t m5_pciep_rreg32(void *ctx, uint32_t reg_addr)
{
    M5Host *h = (M5Host *)ctx;
    if (h) {
        h->pcie_reads++;
        if (h->strict_legion_allowlist && h->strict_inv &&
            !m5_check_legion_smn_allowlist(h->strict_inv, reg_addr, true)) {
            h->strict_smn_denials++;
            return 0xFFFFFFFFu;
        }
    }
    return 0u;
}

static void m5_pciep_wreg32(void *ctx, uint32_t reg_addr, uint32_t val)
{
    M5Host *h = (M5Host *)ctx;
    (void)val;
    if (h) {
        h->pcie_writes++;
        if (h->strict_legion_allowlist && h->strict_inv &&
            !m5_check_legion_smn_allowlist(h->strict_inv, reg_addr, true)) {
            h->strict_smn_denials++;
            return;
        }
    }
}

static void m5_wdoorbell32(void *ctx, uint32_t index, uint32_t val)
{
    M5Host *h = (M5Host *)ctx;
    if (!h) {
        return;
    }
    if (index == DB_VCN_RING0) {
        h->vcn_doorbell32_writes++;
        h->vcn_last_doorbell_wptr = val;
        if (!h->vcn_ring_test_timeout && h->vcn_ring_mc != 0ULL) {
            uint8_t *ring_cpu = NULL;
            uint32_t ring_dw = 0u;
            for (uint32_t i = 0u; i < M5_MAX_DMA_TRACK; i++) {
                if (h->dmas[i].active && h->dmas[i].mc_addr == h->vcn_ring_mc && h->dmas[i].size >= 256u) {
                    ring_cpu = h->dmas[i].cpu_va;
                    ring_dw = (h->vcn_rb_size_dw > 0u && ((uint64_t)h->vcn_rb_size_dw * 4ULL) <= h->dmas[i].size)
                                  ? h->vcn_rb_size_dw
                                  : (uint32_t)(h->dmas[i].size / 4u);
                    break;
                }
            }
            if (ring_cpu && ring_dw > 0u && (ring_dw & (ring_dw - 1u)) == 0u) {
                uint32_t mask = ring_dw - 1u;
                uint32_t cur = h->vcn_ring_rptr_dw & mask;
                uint32_t target = val & mask;
                uint32_t guard = 0u;
                if (h->vcn_probe && !h->vcn_probe->stalls && ((target - cur) & mask) >= 35u) {
                    for (uint32_t j = 0u; j < 35u; ++j) {
                        h->vcn_probe->packet[j] = rd32_le(ring_cpu + (size_t)((cur + j) & mask) * 4u);
                    }
                }
                while (cur != target && guard < ring_dw) {
                    uint32_t cmd = rd32_le(ring_cpu + (size_t)cur * 4u);
                    if (cmd == 0x1u) { /* VCN_ENC_CMD_END */
                        h->vcn_saw_cmd_end_on_ring = true;
                        cur = (cur + 1u) & mask;
                    } else if (cmd == 0x2u) { /* VCN_ENC_CMD_IB (5 dw) */
                        cur = (cur + 5u) & mask;
                    } else if (cmd == 0x3u) { /* VCN_ENC_CMD_FENCE (4 dw) */
                        uint32_t f_lo = rd32_le(ring_cpu + (size_t)((cur + 1u) & mask) * 4u);
                        uint32_t f_hi = rd32_le(ring_cpu + (size_t)((cur + 2u) & mask) * 4u);
                        uint32_t f_seq = rd32_le(ring_cpu + (size_t)((cur + 3u) & mask) * 4u);
                        if (!h->vcn_ib_test_timeout) {
                            uint8_t *f_cpu = dma_mc_to_cpu(h, (uint64_t)f_lo | ((uint64_t)f_hi << 32), 4u);
                            if (f_cpu) {
                                wr32_le(f_cpu, f_seq);
                            }
                        }
                        cur = (cur + 4u) & mask;
                    } else if (cmd == 0xBu) { /* VCN_ENC_CMD_REG_WRITE (3 dw) */
                        cur = (cur + 3u) & mask;
                    } else if (cmd == 0xCu) { /* VCN_ENC_CMD_REG_WAIT (4 dw) */
                        M5VcnProbe *p = h->vcn_probe;
                        if (p && rd32_le(ring_cpu + (size_t)((cur + 1u) & mask) * 4u) == (p->ack << 2)) {
                            uint32_t bits = rd32_le(ring_cpu + (size_t)((cur + 2u) & mask) * 4u);
                            uint32_t ref = rd32_le(ring_cpu + (size_t)((cur + 3u) & mask) * 4u);
                            if ((p->ack_bits & bits) != ref) {
                                ++p->stalls;
                                h->vcn_ring_rptr_dw = cur;
                                h->regs[h->vcn_base1 + REG_VCN_UVD_RB_RPTR] = cur;
                                h->regs[h->vcn_base1 + REG_VCN_UVD_RB_WPTR] = val;
                                return;
                            }
                        }
                        cur = (cur + 4u) & mask;
                    } else { /* NO_OP (0x0), TRAP (0x4), or padding */
                        cur = (cur + 1u) & mask;
                    }
                    guard++;
                }
                h->vcn_ring_rptr_dw = val;
            }
        }
        if (h->vcn_base1 != 0u) {
            h->regs[h->vcn_base1 + REG_VCN_UVD_RB_WPTR] = val;
            if (!h->vcn_ring_test_timeout) {
                h->regs[h->vcn_base1 + REG_VCN_UVD_RB_RPTR] = val;
            }
        }
    }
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
        /* Emulate gfx_v11_0_ring_test_ib on BOTH GFX KGQ (ring_id=0) AND Compute KCQ (ring_id=4 => me=1,p=0,q=0). */
        if ((index == DB_GFX_RING0 || index == DB_MEC_RING0) && h->auto_complete_gfx_ib) {
            uint32_t qtype = (index == DB_GFX_RING0) ? NAGI_PHX_QUEUE_GFX : NAGI_PHX_QUEUE_COMPUTE;
            uint32_t ring_id = (index == DB_GFX_RING0) ? 0x00u : 0x04u; /* me=1, pipe=0, queue=0 for KCQ */
            for (uint32_t i = 0u; i < M5_MAX_DMA_TRACK; i++) {
                if (!h->dmas[i].active) continue;
                uint32_t dwords = (uint32_t)(h->dmas[i].size / 4u);
                for (uint32_t d = 0u; d < dwords; d++) {
                    uint8_t *p = h->dmas[i].cpu_va + (size_t)d * 4u;
                    if (rd32_le(p) == 0xCAFEDEADu) {
                        wr32_le(p, 0xDEADBEEFu);
                    }
                }
            }
            if (h->self_adapter) {
                uint32_t comp = 0u, sub = 0u;
                (void)nagi_phx_queue_read_fence(h->self_adapter, qtype, &comp, &sub);
                if (sub > comp) {
                    (void)nagi_phx_check_m5_runtime(h->self_adapter, "signal_queue_fence",
                                                    qtype, sub, NULL);
                }
                {
                    uint32_t packed = (uint32_t)NAGI_PHX_IH_CLIENTID_GRBM_CP |
                                      ((uint32_t)NAGI_PHX_IRQSRC_CP_EOP << 8) |
                                      (ring_id << 16);
                    if (h->auto_emit_stale_intermediate_eop) {
                        /* inject an intermediate-only EOP vector whose GPU timestamp is <= armed_min_ts
                         * AFTER final WB completes -> paired gate MUST reject it! */
                        (void)nagi_phx_check_m5_runtime(h->self_adapter, "inject_ih_iv_with_ts",
                                                        packed, h->stale_eop_ts, NULL);
                    } else if (h->auto_emit_gfx_eop_on_ib) {
                        if (h->eop_delay_sleeps > 0u) {
                            /* M2: delay EOP vector delivery across sleep_ms ticks (WB-before-IH arrival!). */
                            h->pending_eop_wait = h->eop_delay_sleeps;
                            h->pending_eop_packed = packed;
                        } else {
                            (void)nagi_phx_check_m5_runtime(h->self_adapter, "inject_ih_iv_full", packed, 0u, NULL);
                        }
                    }
                }
            }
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
    M5Host *h = (M5Host *)ctx;
    (void)level;
    if (!h || !msg) {
        return;
    }
    h->log_count++;
    if (strlen(msg) > 110u) {
        h->saw_overlong_log = true;
    }
    if (strncmp(msg, "cgpg pre:", 9u) == 0) {
        h->saw_cgpg_pre_log = true;
    } else if (strncmp(msg, "cgpg post:", 10u) == 0) {
        h->saw_cgpg_post_log = true;
    } else if (strncmp(msg, "df0..3:", 7u) == 0) {
        h->saw_dpm_df_log = true;
        h->dpm_df_log_count++;
        if (strlen(msg) > 95u) {
            h->saw_overlong_dpm_log = true;
        }
        snprintf(h->last_dpm_df_log, sizeof(h->last_dpm_df_log), "%s", msg);
    } else if (strncmp(msg, "dpm dcf(", 8u) == 0) {
        h->saw_dpm_dcf_log = true;
        if (strlen(msg) > 95u) {
            h->saw_overlong_dpm_log = true;
        }
        snprintf(h->last_dpm_dcf_log, sizeof(h->last_dpm_dcf_log), "%s", msg);
    } else if (strncmp(msg, "dpm soc(", 8u) == 0) {
        h->saw_dpm_soc_log = true;
        if (strlen(msg) > 95u) {
            h->saw_overlong_dpm_log = true;
        }
        snprintf(h->last_dpm_soc_log, sizeof(h->last_dpm_soc_log), "%s", msg);
    } else if (strncmp(msg, "dpm socv(", 9u) == 0) {
        h->saw_dpm_socv_log = true;
        if (strlen(msg) > 95u) {
            h->saw_overlong_dpm_log = true;
        }
        snprintf(h->last_dpm_socv_log, sizeof(h->last_dpm_socv_log), "%s", msg);
    } else if (strncmp(msg, "dpm disp(", 9u) == 0) {
        h->saw_dpm_disp_log = true;
        if (strlen(msg) > 95u) {
            h->saw_overlong_dpm_log = true;
        }
        snprintf(h->last_dpm_disp_log, sizeof(h->last_dpm_disp_log), "%s", msg);
    } else if (strncmp(msg, "dpm dpp(", 8u) == 0) {
        h->saw_dpm_dpp_log = true;
        if (strlen(msg) > 95u) {
            h->saw_overlong_dpm_log = true;
        }
        snprintf(h->last_dpm_dpp_log, sizeof(h->last_dpm_dpp_log), "%s", msg);
    } else if (strncmp(msg, "vcn: hotswap state", 18u) == 0) {
        h->vcn_saw_hotswap_log = true;
    } else if (strcmp(msg, "vcn: ib test enc_rc=0 dec_rc=0") == 0) {
        h->vcn_saw_ib_test_pass_log = true;
    } else if (strncmp(msg, "smu raw160 #", 12u) == 0) {
        h->smu_raw160_hdr_count++;
        if (strlen(msg) > 95u) {
            h->saw_overlong_raw160_log = true;
        }
        snprintf(h->last_smu_raw160_hdr, sizeof(h->last_smu_raw160_hdr), "%s", msg);
    } else if (strncmp(msg, "smu r+", 6u) == 0) {
        uint32_t idx = h->smu_raw160_line_count % 5u;
        h->smu_raw160_line_count++;
        if (strlen(msg) > 95u) {
            h->saw_overlong_raw160_log = true;
        }
        snprintf(h->last_smu_raw160_lines[idx], sizeof(h->last_smu_raw160_lines[idx]), "%s", msg);
    } else if (strstr(msg, "pwr_vdd=12345") != NULL &&
               strstr(msg, "pwr_soc=4321") != NULL &&
               strstr(msg, "vclk=600") != NULL &&
               strstr(msg, "dclk=400") != NULL &&
               strstr(msg, "uvd=250") != NULL) {
        h->saw_smu_metrics_detail_log = true;
    }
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
        if (h->dma_at_psp_toc == 0u) {
            h->dma_at_psp_toc = h->dma_alloc_count;
            h->alloc_at_psp_toc = h->alloc_count;
        }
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
        if (h->use_f32_cp_fw) {
            /* gfx_firmware_header_v1_0 (F32 CP, 44 B): common(32 B) + feature_ver + jt_offset + jt_size */
            uint32_t ver = (strcmp(name, "gc_11_0_1_pfp.bin") == 0) ? 0x00001101u :
                           (strcmp(name, "gc_11_0_1_me.bin") == 0)  ? 0x00001102u :
                                                                      0x00001103u;
            wr32_le(img + 0u, (uint32_t)sz);
            wr32_le(img + 4u, 44u);
            wr16_le(img + 8u, 1u);
            wr16_le(img + 10u, 0u);
            wr32_le(img + 16u, ver);
            wr32_le(img + 20u, 1024u);       /* ucode_size_bytes (includes 256 B JT for MEC) */
            wr32_le(img + 24u, 256u);        /* ucode_array_offset_bytes */
            wr32_le(img + 32u, 1u);          /* ucode_feature_version */
            if (strcmp(name, "gc_11_0_1_mec.bin") == 0) {
                wr32_le(img + 36u, 192u);                               /* jt_offset = 192 dw (768 B) */
                wr32_le(img + 40u, h->f32_mec_zero_jt ? 0u : 64u);      /* jt_size = 64 dw (256 B) */
            }
        } else {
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
        }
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
        wr32_le(img + 148u, h->corrupt_rlc_missing_srm ? 0u : 256u); wr32_le(img + 152u, 1536u);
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
    } else if (strcmp(name, "dcn_3_1_4_dmcub.bin") == 0) {
        if (h->dmub_mock_missing_fw) return NAGI_PHX_ERR_NODEV;
        uint32_t inst_sz = h->dmub_mock_bad_inst_underflow ? 256u : 4096u;
        uint32_t bss_sz = 1024u;
        sz = 256u + inst_sz + bss_sz;
        img = (uint8_t *)calloc(1u, sz);
        if (!img) return NAGI_PHX_ERR_NOMEM;
        /* dmcub_firmware_header_v1_0 (40 B): common(32 B) + inst_const_bytes + bss_data_bytes */
        wr32_le(img + 0u, (uint32_t)sz);
        wr32_le(img + 4u, 40u);
        wr16_le(img + 8u, 1u);
        wr16_le(img + 10u, 0u);
        wr32_le(img + 16u, 0x08006200u); /* ucode_version */
        wr32_le(img + 20u, inst_sz + bss_sz);
        wr32_le(img + 24u, 256u);        /* ucode_array_offset_bytes */
        wr32_le(img + 32u, inst_sz);     /* inst_const_bytes */
        wr32_le(img + 36u, bss_sz);      /* bss_data_bytes */
    } else if (strcmp(name, "vcn_4_0_2.bin") == 0) {
        if (h->missing_vcn_fw) return NAGI_PHX_ERR_NODEV;
        sz = 4096u;
        img = (uint8_t *)calloc(1u, sz);
        if (!img) return NAGI_PHX_ERR_NOMEM;
        /* common_firmware_header (32 B) + 1024 B VCN 4.0.2 payload at offset 256 */
        wr32_le(img + 0u, (uint32_t)sz);
        wr32_le(img + 4u, 32u);
        wr16_le(img + 8u, 1u);
        wr16_le(img + 10u, 0u);
        wr32_le(img + 16u, 0x0111900Au); /* VCN 4.0.2 fw_version */
        wr32_le(img + 20u, 1024u);       /* ucode_size_bytes */
        wr32_le(img + 24u, 256u);        /* ucode_array_offset_bytes */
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

static int m5_read_vfct(void *ctx, uint8_t *out_buf, size_t buf_len, size_t *out_len)
{
    M5Host *h = (M5Host *)ctx;
    if (!out_len) {
        return NAGI_PHX_ERR_INVALID;
    }
    *out_len = 0u;
    if (!h || !out_buf || !h->vfct_data || h->vfct_len == 0u ||
        h->vfct_len > NAGI_PHX_DMUB_MAX_VBIOS_BYTES) {
        return NAGI_PHX_ERR_NOTSUPP;
    }
    if (buf_len < (size_t)h->vfct_len) {
        return NAGI_PHX_ERR_NOSPC;
    }
    memcpy(out_buf, h->vfct_data, (size_t)h->vfct_len);
    *out_len = (size_t)h->vfct_len;
    return NAGI_PHX_OK;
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
    uint32_t vcn_b[2]    = { 0x00018000u + base_delta, 0x00018800u + base_delta };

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
    add_ip_row(inv, NAGI_PHX_HWID_VCN,    NAGI_PHX_IP_VER(4, 0, 2),  2u, vcn_b);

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
    inv->gart_pd_addr = 0x0000000712340000ULL;
    inv->gart_pd_size = (inv->gart_size / 4096ULL) * 8ULL;
    inv->dummy_page_pa = 0x0000000712500000ULL;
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
    h->hdp_base0   = 0x00000F20u + base_delta;
    h->oss_base0   = 0x000010A0u + base_delta;
    h->nbio_base2  = 0x00000D20u + base_delta;
    h->nbio_base5  = 0x00028000u + base_delta;
    h->mp0_base0   = 0x00015400u + base_delta; /* MP0 base 1 (mp_13_0_4_offset.h BASE_IDX=1) */
    h->mp1_base1   = 0x00016400u + base_delta;
    h->dmu_base2   = 0x00006000u + base_delta;
    h->vcn_base0   = 0x00018000u + base_delta;
    h->vcn_base1   = 0x00018800u + base_delta;

    h->dma_next_mc = 0x000000F401000000ULL + ((uint64_t)id << 32);
    h->dma_next_pa = 0x0000000720000000ULL + ((uint64_t)id << 28);

    /* Default live hardware registers. */
    h->regs[h->gc_base0 + REG_GC_GB_ADDR_CONFIG] = 0x00000242u;
    h->regs[h->gc_base1 + REG_GC_RLC_CNTL] = 0x00000001u; /* RLC_ENABLE_F32 = 1 after autoload */
    h->regs[h->mp1_base1 + REG_MP1_C2PMSG_90] = 1u; /* SMU_RESP_OK */
    /* Live NBIO 7.7 strap chip_rev = 2 (bits 27:24) -> external_rev = 3, distinct from PCI rev 0x04 (M5)! */
    h->regs[h->nbio_base2 + REG_NBIO_RCC_STRAP0] = (2u << 24);
    h->regs[h->gc_base0 + REG_GC_VM_FAULT_STATUS] = 0x0000A5A5u;
    h->regs[h->mmhub_base1 + REG_MMHUB_VM_FAULT_STATUS] = 0x00005A5Au;

    ops->ctx = h;
    ops->rreg32 = m5_rreg32;
    ops->wreg32 = m5_wreg32;
    ops->pcie_rreg32 = m5_pcie_rreg32;
    ops->pcie_wreg32 = m5_pcie_wreg32;
    ops->pciep_rreg32 = m5_pciep_rreg32;
    ops->pciep_wreg32 = m5_pciep_wreg32;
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
    ops->read_vfct = m5_read_vfct;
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

    /* Part A: IP block table & Vega10+ full-page doorbell geometry before start (M1: 0x800 = 2048 dwords). */
#if defined(NAGI_PHX_RELEASE_NO_VCN)
    EXPECT(nagi_phx_check_m5_runtime(a, "check_ip_block_mes", 0u, 0u, &out_val) == NAGI_PHX_OK && out_val == 8u,
           "M5_IP_BLOCK_MES_AND_KIQ_FLAG");
#else
    EXPECT(nagi_phx_check_m5_runtime(a, "check_ip_block_mes", 0u, 0u, &out_val) == NAGI_PHX_OK && out_val == 9u,
           "M5_IP_BLOCK_MES_AND_KIQ_FLAG");
#endif
    EXPECT(nagi_phx_check_m5_runtime(a, "check_doorbell_geom", 0u, 0u, &out_val) == NAGI_PHX_OK && out_val == 0x800u,
           "M5_VEGA10_FULL_PAGE_MES_DOORBELL_2048_DW");
    EXPECT(nagi_phx_check_m5_runtime(a, "mes_bad_bar2_refused", 0u, 0u, NULL) < 0,
           "M5_NEG_MES_DB_COLLISION_REFUSED");
    rc = nagi_phx_check_m5_runtime(a, "snprintf_long", 2u, 0u, &out_val);
    EXPECT(rc == NAGI_PHX_OK && out_val > 24u, "M5_SNPRINTF_RESPECTS_FULL_SIZE");
    EXPECT(nagi_phx_check_m5_runtime(a, "test_vsnprintf_ext", 0u, 0u, &out_val) == NAGI_PHX_OK,
           "M5_VSNPRINTF_P_ZU_HU_PREC_S");
    /* BAR5 OOB rreg/wreg MUST trap ALLOWLIST with ZERO PCIe fallback! */
    {
        uint32_t pr_before = h->pcie_reads, pw_before = h->pcie_writes;
        EXPECT(nagi_phx_check_m5_runtime(a, "test_bar5_oob_trap", 0u, 0u, NULL) == NAGI_PHX_ERR_ALLOWLIST &&
               nagi_phx_check_m5_runtime(a, "test_bar5_oob_trap", 1u, 0u, NULL) == NAGI_PHX_ERR_ALLOWLIST &&
               h->pcie_reads == pr_before && h->pcie_writes == pw_before,
               "M5_BAR5_OOB_TRAPS_ALLOWLIST_ZERO_PCIE_FALLBACK");
        h->trap_calls = 0u;
    }

    /* Part B: Full M5 order_start. */
    h->self_adapter = a;
    rc = nagi_phx_order_start(a);
    EXPECT(rc == NAGI_PHX_OK && h->trap_calls == 0u, "M5_FULL_ORDER_START_OK");

    EXPECT(nagi_phx_get_journal(a, &j) == NAGI_PHX_OK &&
           j.acquire_count == (uint32_t)NAGI_PHX_STEP_VCN &&
           j.acquired_mask == ((1u << NAGI_PHX_STEP_VCN) - 1u) &&
           j.failed_step == -1,
           "M5_B_ALL_11_STEPS_ACQUIRED_IN_ORDER");
    EXPECT(h->saw_pcie_mst_ctrl3_write, "M5_NBIO_INIT_REGISTERS_WROTE_MST_CTRL3");
    EXPECT(h->saw_selfring_enable, "M5_NBIO_SELFRING_APERTURE_ENABLED");
    /* GFXHUB gart_enable ran strictly ONCE (not twice!). */
    EXPECT(h->gfxhub_ctx0_writes == 1u, "M5_NO_DUPLICATE_GFXHUB_GART_ENABLE");
    /* C4: SPM VMID programmed once in hw_init (not in sw_init). */
    EXPECT(h->spm_mc_cntl_accesses >= 1u, "M5_SPM_VMID_PROGRAMMED_IN_HW_INIT");

    /* Part A: GFX 11.0.1 Config Table (DIRQL-safe!), family=148, external_rev=3 (separate from PCI rev 4!), 12288B DB. */
    h->irql = NAGI_PHX_IRQL_DIRQL;
    rc = nagi_phx_gfx_get_config(a, &cfg);
    h->irql = NAGI_PHX_IRQL_PASSIVE;
    EXPECT(rc == NAGI_PHX_OK &&
           cfg.ip_discovery_version == 0x0B0001u &&
           cfg.gb_addr_config == 0x00000242u &&
           cfg.family == 148u &&
           cfg.external_rev == 3u &&
           cfg.mes_doorbell_reserved_bytes == 12288u &&
           cfg.max_submitted_ibs_gfx == 16u &&
           cfg.max_submitted_ibs_compute == 16u &&
           cfg.vmid_mask_driver == 0x00FAu &&
           cfg.num_se == 1u && cfg.num_sa_per_se == 2u && cfg.num_cu_per_sh == 6u &&
           cfg.num_rb == 4u && cfg.num_tcc == 4u && cfg.gl2c_kib == 2048u &&
           cfg.vram_type == 12u && cfg.vram_bit_width == 128u && cfg.ids_flags == 0x09u &&
           cfg.max_ibs_per_submit == 16u &&
           cfg.vm_num_ids_gfxhub == 16u && cfg.vm_num_ids_mmhub == 16u,
           "M5_GFX_CONFIG_TABLE_EXACT_PHOENIX");
    EXPECT(cfg.gfx_num_fences_mask > 0u && ((cfg.gfx_num_fences_mask + 1u) & cfg.gfx_num_fences_mask) == 0u &&
           cfg.compute_num_fences_mask > 0u && cfg.mes_num_fences_mask > 0u,
           "M5_RING_NUM_FENCES_MASK_NONZERO_POT");
    EXPECT(cfg.mes_gfx_hqd_mask != 0u && cfg.mes_compute_hqd_mask != 0u,
           "M5_MES_NONZERO_GFX_AND_COMPUTE_HQD_MASKS");
    EXPECT(cfg.mes_db_start_dw_offset == 0x800u &&
           ((uint64_t)cfg.mes_db_start_dw_offset * 4ULL) + 4096ULL <= inv.bar2_doorbell_len,
           "M5_MES_DB_OFFSET_2048_IN_CFG");
    EXPECT(cfg.pfp_fw_version != 0u && cfg.me_fw_version != 0u && cfg.mec_fw_version != 0u &&
           cfg.rlc_fw_version != 0u && cfg.mes_fw_version != 0u && cfg.mes_kiq_fw_version != 0u &&
           cfg.sdma_fw_version != 0u && cfg.imu_fw_version != 0u,
           "M5_ALL_FW_VERSIONS_POPULATED");

    /* Part A (C4): Cleaner shader BO allocated & populated. */
    EXPECT(nagi_phx_check_m5_runtime(a, "cleaner_shader_bo", 0u, 0u, &out_val) == NAGI_PHX_OK && out_val != 0u,
           "M5_CLEANER_SHADER_BO_ALLOCATED_AND_POPULATED");

    /* Part B (C1 PSP trace): ALL 25 required numeric GFX_FW_TYPE_* values including MES 33,34,81,82
     * strictly before RLC_G (8), and ZERO legacy bogus 76..79 IDs! */
    {
        static const uint32_t k_req_25[25] = {
            71u, 72u,
            68u, 69u,
            87u, 90u, 91u,
            88u, 92u, 93u,
            89u, 94u, 95u, 96u, 97u,
            33u, 34u, 81u, 82u,
            22u, 20u, 21u, 26u, 48u, 8u
        };
        uint32_t trace[32];
        uint32_t cnt = 0u;
        bool autoload = false;
        bool all_25_present = true;
        bool no_bogus_mes = true;
        bool no_toc_in_load_ip_fw = true;
        int idx_mes0 = -1, idx_mes0d = -1, idx_mes1 = -1, idx_mes1d = -1, idx_rlc_g = -1;
        rc = nagi_phx_psp_get_load_trace(a, trace, 32u, &cnt, &autoload);
        for (uint32_t i = 0u; i < cnt; i++) {
            if (trace[i] >= 76u && trace[i] <= 79u) no_bogus_mes = false;
            if (trace[i] == 29u) no_toc_in_load_ip_fw = false; /* GFX_FW_TYPE_TOC never in LOAD_IP_FW log */
            if (trace[i] == PSP_FW_CP_MES) idx_mes0 = (int)i;
            if (trace[i] == PSP_FW_MES_STACK) idx_mes0d = (int)i;
            if (trace[i] == PSP_FW_CP_MES_KIQ) idx_mes1 = (int)i;
            if (trace[i] == PSP_FW_MES_KIQ_STACK) idx_mes1d = (int)i;
            if (trace[i] == PSP_FW_RLC_G) idx_rlc_g = (int)i;
        }
        for (uint32_t k = 0u; k < 25u; k++) {
            bool found = false;
            for (uint32_t i = 0u; i < cnt; i++) {
                if (trace[i] == k_req_25[k]) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                all_25_present = false;
                break;
            }
        }
        EXPECT(rc == NAGI_PHX_OK && autoload && all_25_present && no_bogus_mes && no_toc_in_load_ip_fw &&
               idx_mes0 >= 0 && idx_mes0d > idx_mes0 && idx_mes1 > idx_mes0d &&
               idx_mes1d > idx_mes1 && idx_rlc_g > idx_mes1d && idx_rlc_g == (int)(cnt - 1u),
               "M5_PSP_EXACT_25_LOAD_IP_FW_MES_33_34_81_82_BEFORE_RLC_G");
    }

    /* Part A: Unified GFXOFF mailbox ownership: STEP_SMU holds refcount=1; false/true keeps 1! */
    {
        NagiPhxStatus st;
        uint32_t msgs_before = h->smu_msg_count;
        int idx_imu = -1, idx_disallow = -1;
        for (uint32_t i = 0u; i < h->smu_msg_count; i++) {
            if (h->smu_msgs[i] == PPSMC_MSG_ENABLE_GFX_IMU) idx_imu = (int)i;
            if (h->smu_msgs[i] == PPSMC_MSG_DISALLOW_GFXOFF) idx_disallow = (int)i;
        }
        EXPECT(idx_imu >= 0 && idx_disallow > idx_imu, "M5_R2M1_DIRECT_SMU_DISALLOW_GFXOFF_AFTER_IMU");
        EXPECT(nagi_phx_get_status(a, &st) == NAGI_PHX_OK && st.gfxoff_refcount == 1u,
               "M5_UNIFIED_GFXOFF_REFCOUNT_1_AFTER_START");
        EXPECT(nagi_phx_gfx_off_control(a, false) == NAGI_PHX_OK &&
               nagi_phx_get_status(a, &st) == NAGI_PHX_OK && st.gfxoff_refcount == 2u &&
               h->smu_msg_count == msgs_before,
               "M5_NESTED_DISALLOW_BUMPS_TO_2_ZERO_SMU_MSG");
        EXPECT(nagi_phx_gfx_off_control(a, true) == NAGI_PHX_OK &&
               nagi_phx_get_status(a, &st) == NAGI_PHX_OK && st.gfxoff_refcount == 1u &&
               h->smu_msg_count == msgs_before,
               "M5_NESTED_ALLOW_RETURNS_TO_1_PRESERVES_SMU_HOLD");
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
               "M5_MES_PASSIVE_POLL_OVER_50US_ZERO_IRQL_TRAP");
    }

    /* Part C: KGQ reset uses MESAPI__RESET (use_mmio=0); KCQ reset uses SUSPEND -> RESET(use_mmio=1) -> RESUME! */
    {
        uint32_t log_before = h->mes_log_count;
        rc = nagi_phx_queue_reset_legacy(a, NAGI_PHX_QUEUE_GFX, 1u);
        bool saw_kgq_reset = false;
        for (uint32_t i = log_before; i < h->mes_log_count; i++) {
            if (h->mes_log[i].opcode == MES_OP_RESET && h->mes_log[i].use_mmio == 0u) {
                saw_kgq_reset = true;
            }
        }
        EXPECT(rc == NAGI_PHX_OK && saw_kgq_reset, "M5_KGQ_RESET_VIA_MESAPI_RESET_NON_MMIO");

        /* KCQ reset: MMIO reset bracketed by SUSPEND -> REMOVE_QUEUE -> ADD_QUEUE -> RESUME (0 MESAPI__RESET). */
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
               "M5_KCQ_RESET_VIA_SUSPEND_MMIO_RESET_RESUME");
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
        /* Negative controls: 0 IBs, 17 IBs, VMID 8 (MES-reserved), VMID 15, zero MC addr,
         * and 20-bit IB_SIZE overflow (0, 0x100000, 0x100010 CHAIN-bit leak) + unaligned addr
         * both as single IB and as 16th of 16 descriptors on BOTH KGQ and KCQ with 0 wptr/seq drift! */
        EXPECT(nagi_phx_queue_submit_ibs(a, NAGI_PHX_QUEUE_GFX, 1u, 0x800400000ULL, ibs, 0u, &seq1) == NAGI_PHX_ERR_INVALID,
               "M5_NEG_SUBMIT_ZERO_IBS_REFUSED");
        EXPECT(nagi_phx_queue_submit_ibs(a, NAGI_PHX_QUEUE_GFX, 1u, 0x800400000ULL, ibs, 17u, &seq1) == NAGI_PHX_ERR_INVALID,
               "M5_NEG_SUBMIT_17_IBS_REFUSED");
        EXPECT(nagi_phx_queue_submit_ibs(a, NAGI_PHX_QUEUE_GFX, 8u, 0x800400000ULL, ibs, 1u, &seq1) == NAGI_PHX_ERR_INVALID,
               "M5_NEG_SUBMIT_VMID_8_MES_RESERVED_REFUSED");
        EXPECT(nagi_phx_queue_submit_ibs(a, NAGI_PHX_QUEUE_GFX, 15u, 0x800400000ULL, ibs, 1u, &seq1) == NAGI_PHX_ERR_INVALID,
               "M5_NEG_SUBMIT_VMID_15_MES_RESERVED_REFUSED");
        {
            static const uint32_t k_bad_lens[3] = { 0u, 0x100000u, 0x100010u };
            for (uint32_t qt = 0u; qt < 2u; qt++) {
                uint32_t q = (qt == 0u) ? NAGI_PHX_QUEUE_GFX : NAGI_PHX_QUEUE_COMPUTE;
                const char *wcmd = (qt == 0u) ? "get_gfx_ring_wptr" : "get_compute_ring_wptr";
                uint32_t w0 = 0u, w1 = 0u, c0 = 0u, s0 = 0u, c1 = 0u, s1 = 0u;
                bool all_ok = true;
                (void)nagi_phx_check_m5_runtime(a, wcmd, 0u, 0u, &w0);
                (void)nagi_phx_queue_read_fence(a, q, &c0, &s0);
                for (uint32_t li = 0u; li < 3u; li++) {
                    /* Single IB bad length */
                    NagiPhxIbDesc bad1 = ibs[0];
                    bad1.length_dw = k_bad_lens[li];
                    if (nagi_phx_queue_submit_ibs(a, q, 1u, 0x800400000ULL, &bad1, 1u, &seq1) != NAGI_PHX_ERR_INVALID) {
                        all_ok = false;
                    }
                    /* 16th (last) of 16 descriptors bad length */
                    ibs[15].length_dw = k_bad_lens[li];
                    if (nagi_phx_queue_submit_ibs(a, q, 1u, 0x800400000ULL, ibs, 16u, &seq1) != NAGI_PHX_ERR_INVALID) {
                        all_ok = false;
                    }
                    ibs[15].length_dw = 16u;
                }
                /* Unaligned IB gpu_mc_addr (+2 bytes) as single IB and as 16th descriptor */
                ibs[15].gpu_mc_addr += 2ULL;
                if (nagi_phx_queue_submit_ibs(a, q, 1u, 0x800400000ULL, &ibs[15], 1u, &seq1) != NAGI_PHX_ERR_INVALID ||
                    nagi_phx_queue_submit_ibs(a, q, 1u, 0x800400000ULL, ibs, 16u, &seq1) != NAGI_PHX_ERR_INVALID) {
                    all_ok = false;
                }
                ibs[15].gpu_mc_addr -= 2ULL;
                (void)nagi_phx_check_m5_runtime(a, wcmd, 0u, 0u, &w1);
                (void)nagi_phx_queue_read_fence(a, q, &c1, &s1);
                EXPECT(all_ok && w1 == w0 && s1 == s0,
                       qt == 0u ? "M5_IBSIZE_GFX_IB_SIZE_20BIT_AND_ALIGN_REJECTED_ZERO_DRIFT"
                                : "M5_IBSIZE_COMPUTE_IB_SIZE_20BIT_AND_ALIGN_REJECTED_ZERO_DRIFT");
            }
        }

        /* Positive 1-IB submission + exact C12 ring packet order inspection. */
        EXPECT(nagi_phx_check_m5_runtime(a, "get_gfx_ring_wptr", 0u, 0u, &wptr_before) == NAGI_PHX_OK, "M5_GET_WPTR_BEFORE");
        rc = nagi_phx_queue_submit_ibs(a, NAGI_PHX_QUEUE_GFX, 1u, 0x800400000ULL, ibs, 1u, &seq1);
        EXPECT(rc == NAGI_PHX_OK && seq1 >= 1u, "M5_POS_SUBMIT_1_IB_GFX");
        EXPECT(nagi_phx_check_m5_runtime(a, "get_gfx_ring_wptr", 0u, 0u, &wptr_after) == NAGI_PHX_OK && wptr_after > wptr_before,
               "M5_GET_WPTR_AFTER");

        {
            int idx_hdp = -1, idx_pipe_sync = -1, idx_vm_flush = -1, idx_cntx = -1, idx_ib = -1, idx_rel = -1;
            uint32_t rel_mem_count = 0u;
            uint32_t ib_vmid_ok_count = 0u;
            uint32_t hdp_req_reg = h->nbio_base2 + REG_NBIO_GPU_HDP_FLUSH_REQ;
            for (uint32_t d = wptr_before; d < wptr_after; d++) {
                uint32_t dw = 0u, dw1 = 0u, dw2 = 0u, dw3 = 0u;
                (void)nagi_phx_check_m5_runtime(a, "inspect_gfx_ring_dwords", d, 0u, &dw);
                if ((dw >> 30) == 3u) {
                    uint32_t op = (dw >> 8) & 0xFFu;
                    if (op == PM4_WAIT_REG_MEM) {
                        (void)nagi_phx_check_m5_runtime(a, "inspect_gfx_ring_dwords", d + 1u, 0u, &dw1);
                        (void)nagi_phx_check_m5_runtime(a, "inspect_gfx_ring_dwords", d + 2u, 0u, &dw2);
                        if ((dw1 & 0x10u) == 0u && (dw1 & 0x40u) != 0u && dw2 == hdp_req_reg && idx_hdp < 0) {
                            idx_hdp = (int)d;       /* Register-space OPERATION(1) on NBIO HDP_FLUSH_REQ = HDP flush */
                        } else if ((dw1 & 0x10u) != 0u && idx_pipe_sync < 0) {
                            idx_pipe_sync = (int)d; /* Memory-space WAIT_REG_MEM = PIPELINE_SYNC */
                        }
                    }
                    if (op == PM4_PFP_SYNC_ME && idx_vm_flush < 0) idx_vm_flush = (int)d;
                    if (op == PM4_CONTEXT_CONTROL && idx_cntx < 0) idx_cntx = (int)d;
                    if (op == PM4_INDIRECT_BUFFER) {
                        if (idx_ib < 0) idx_ib = (int)d;
                        (void)nagi_phx_check_m5_runtime(a, "inspect_gfx_ring_dwords", d + 3u, 0u, &dw3);
                        if (((dw3 >> 24) & 0xFu) == 1u) {
                            ib_vmid_ok_count++;
                        }
                    }
                    if (op == PM4_RELEASE_MEM) {
                        rel_mem_count++;
                        if (idx_rel < 0) idx_rel = (int)d;
                    }
                }
            }
            /* Native x86-64 APU emits ZERO ring HDP flush, PFP_SYNC_ME on GFX,
             * strictly ONE final RELEASE_MEM, AND exact non-zero VMID 1 in IB control DW3! */
            EXPECT(idx_hdp == -1 && idx_pipe_sync >= 0 &&
                   idx_vm_flush > idx_pipe_sync && idx_cntx > idx_vm_flush &&
                   idx_ib > idx_cntx && idx_rel > idx_ib && rel_mem_count == 1u && ib_vmid_ok_count == 1u,
                   "M5_VMID_NATIVE_APU_EXACT_ORDER_AND_GFX_IB_VMID_1");
        }

        /* Positive 16-IB submission on GFX (ALL 16 IB DW3 carry VMID 3, NEVER 0!). */
        EXPECT(nagi_phx_check_m5_runtime(a, "get_gfx_ring_wptr", 0u, 0u, &wptr_before) == NAGI_PHX_OK, "M5_GET_WPTR_16_BEFORE");
        rc = nagi_phx_queue_submit_ibs(a, NAGI_PHX_QUEUE_GFX, 3u, 0x800400000ULL, ibs, 16u, &seq2);
        EXPECT(rc == NAGI_PHX_OK && seq2 == (seq1 + 1u), "M5_POS_SUBMIT_16_IBS_GFX");
        EXPECT(nagi_phx_check_m5_runtime(a, "get_gfx_ring_wptr", 0u, 0u, &wptr_after) == NAGI_PHX_OK, "M5_GET_WPTR_16_AFTER");
        {
            uint32_t ib_pkts = 0u;
            uint32_t ib_vmid3_ok = 0u;
            for (uint32_t d = wptr_before; d < wptr_after; d++) {
                uint32_t dw = 0u, dw3 = 0u;
                (void)nagi_phx_check_m5_runtime(a, "inspect_gfx_ring_dwords", d, 0u, &dw);
                if ((dw >> 30) == 3u && ((dw >> 8) & 0xFFu) == PM4_INDIRECT_BUFFER) {
                    ib_pkts++;
                    (void)nagi_phx_check_m5_runtime(a, "inspect_gfx_ring_dwords", d + 3u, 0u, &dw3);
                    if (((dw3 >> 24) & 0xFu) == 3u) {
                        ib_vmid3_ok++;
                    }
                }
            }
            EXPECT(ib_pkts == 16u && ib_vmid3_ok == 16u, "M5_VMID_ALL_16_GFX_IB_PACKETS_HAVE_VMID_3");
        }
        /* Explicit VMID 7 check on GFX KGQ. */
        {
            uint32_t gw_b = 0u, gw_a = 0u, seq7 = 0u, ok7 = 0u;
            (void)nagi_phx_check_m5_runtime(a, "get_gfx_ring_wptr", 0u, 0u, &gw_b);
            EXPECT(nagi_phx_queue_submit_ibs(a, NAGI_PHX_QUEUE_GFX, 7u, 0x800400000ULL, ibs, 2u, &seq7) == NAGI_PHX_OK,
                   "M5_VMID_SUBMIT_GFX_VMID_7");
            (void)nagi_phx_check_m5_runtime(a, "get_gfx_ring_wptr", 0u, 0u, &gw_a);
            for (uint32_t d = gw_b; d < gw_a; d++) {
                uint32_t dw = 0u, dw3 = 0u;
                (void)nagi_phx_check_m5_runtime(a, "inspect_gfx_ring_dwords", d, 0u, &dw);
                if ((dw >> 30) == 3u && ((dw >> 8) & 0xFFu) == PM4_INDIRECT_BUFFER) {
                    (void)nagi_phx_check_m5_runtime(a, "inspect_gfx_ring_dwords", d + 3u, 0u, &dw3);
                    if (((dw3 >> 24) & 0xFu) == 7u) ok7++;
                }
            }
            EXPECT(ok7 == 2u, "M5_VMID_GFX_IB_DW3_EXACT_VMID_7");
            seq2 = seq7;
        }

        /* Compute & SDMA multi-IB submissions: Compute emits ZERO CNTX_CNTL,
         * ZERO PFP_SYNC_ME, AND exact non-zero VMID 4 & VMID 7 in EVERY Compute IB DW3! */
        {
            uint32_t cw_before = 0u, cw_after = 0u;
            bool saw_cntx_on_compute = false;
            bool saw_pfp_sync_on_compute = false;
            uint32_t cib_pkts = 0u, cib_vmid4_ok = 0u;
            (void)nagi_phx_check_m5_runtime(a, "get_compute_ring_wptr", 0u, 0u, &cw_before);
            EXPECT(nagi_phx_queue_submit_ibs(a, NAGI_PHX_QUEUE_COMPUTE, 4u, 0x800400000ULL, ibs, 4u, &seq_c) == NAGI_PHX_OK && seq_c >= 1u,
                   "M5_POS_SUBMIT_4_IBS_COMPUTE");
            (void)nagi_phx_check_m5_runtime(a, "get_compute_ring_wptr", 0u, 0u, &cw_after);
            for (uint32_t d = cw_before; d < cw_after; d++) {
                uint32_t dw = 0u, dw3 = 0u;
                (void)nagi_phx_check_m5_runtime(a, "inspect_compute_ring_dwords", d, 0u, &dw);
                if ((dw >> 30) == 3u) {
                    uint32_t op = (dw >> 8) & 0xFFu;
                    if (op == PM4_CONTEXT_CONTROL) saw_cntx_on_compute = true;
                    if (op == PM4_PFP_SYNC_ME) saw_pfp_sync_on_compute = true;
                    if (op == PM4_INDIRECT_BUFFER) {
                        cib_pkts++;
                        (void)nagi_phx_check_m5_runtime(a, "inspect_compute_ring_dwords", d + 3u, 0u, &dw3);
                        if (((dw3 >> 24) & 0xFu) == 4u) cib_vmid4_ok++;
                    }
                }
            }
            EXPECT(!saw_cntx_on_compute && !saw_pfp_sync_on_compute &&
                   cib_pkts == 4u && cib_vmid4_ok == 4u,
                   "M5_VMID_COMPUTE_ZERO_CNTX_PFP_AND_EXACT_VMID_4");

            /* 16-IB Compute KCQ submission with VMID 7 -> all 16 IB DW3 carry VMID 7! */
            uint32_t cw7_b = 0u, cw7_a = 0u, seq_c7 = 0u, c7_pkts = 0u, c7_ok = 0u;
            (void)nagi_phx_check_m5_runtime(a, "get_compute_ring_wptr", 0u, 0u, &cw7_b);
            EXPECT(nagi_phx_queue_submit_ibs(a, NAGI_PHX_QUEUE_COMPUTE, 7u, 0x800400000ULL, ibs, 16u, &seq_c7) == NAGI_PHX_OK,
                   "M5_VMID_SUBMIT_16_IBS_COMPUTE_VMID_7");
            (void)nagi_phx_check_m5_runtime(a, "get_compute_ring_wptr", 0u, 0u, &cw7_a);
            for (uint32_t d = cw7_b; d < cw7_a; d++) {
                uint32_t dw = 0u, dw3 = 0u;
                (void)nagi_phx_check_m5_runtime(a, "inspect_compute_ring_dwords", d, 0u, &dw);
                if ((dw >> 30) == 3u && ((dw >> 8) & 0xFFu) == PM4_INDIRECT_BUFFER) {
                    c7_pkts++;
                    (void)nagi_phx_check_m5_runtime(a, "inspect_compute_ring_dwords", d + 3u, 0u, &dw3);
                    if (((dw3 >> 24) & 0xFu) == 7u) c7_ok++;
                }
            }
            EXPECT(c7_pkts == 16u && c7_ok == 16u, "M5_VMID_ALL_16_COMPUTE_IB_PACKETS_HAVE_VMID_7");
        }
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

    /* Part C: IH 6.0 DPC drain at DISPATCH_LEVEL (0 GC MMIO!) + deferred PASSIVE fault worker
     * + unmatched userq EOP does NOT increment cp_eop_count + paired IRQ+WB IB gate! */
    {
        NagiPhxIrqDrainStats stats;
        uint32_t gc_mmio_before;
        uint32_t vmf_tot = 0u, vmf_runs = 0u, vmf_stat = 0u, df_ecc = 0u;

        h->defer_works = true;
        EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_GRBM_CP, NAGI_PHX_IRQSRC_CP_EOP, NULL) == NAGI_PHX_OK, "M5_INJ_CP_EOP");
        /* Unmatched userq EOP (me=0, pipe=0, queue=1 => ring_id=0x10, doorbell=0x100): MUST NOT count as cp_eop_count! */
        {
            uint32_t uq_packed = (uint32_t)NAGI_PHX_IH_CLIENTID_GRBM_CP |
                                 ((uint32_t)NAGI_PHX_IRQSRC_CP_EOP << 8) |
                                 (0x10u << 16);
            EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv_full", uq_packed, 0x100u, NULL) == NAGI_PHX_OK, "M5_INJ_USERQ_EOP");
        }
        EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_GRBM_CP, NAGI_PHX_IRQSRC_CP_BAD_OP, NULL) == NAGI_PHX_OK, "M5_INJ_CP_BAD_OP");
        EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_GRBM_CP, NAGI_PHX_IRQSRC_CP_PRIV_REG, NULL) == NAGI_PHX_OK, "M5_INJ_CP_PRIV_REG");
        EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_GRBM_CP, NAGI_PHX_IRQSRC_CP_PRIV_INST, NULL) == NAGI_PHX_OK, "M5_INJ_CP_PRIV_INST");
        EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_GFX, NAGI_PHX_IRQSRC_SDMA_TRAP, NULL) == NAGI_PHX_OK, "M5_INJ_SDMA_TRAP");
        EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_GFX, NAGI_PHX_IRQSRC_SDMA_FENCE, NULL) == NAGI_PHX_OK, "M5_INJ_SDMA_FENCE");
        EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_GFX, NAGI_PHX_IRQSRC_VM_FAULT, NULL) == NAGI_PHX_OK, "M5_INJ_UTCL2_VM_FAULT");
        /* MMHUB VMC fault has vmid_src = 1 (bit 31 -> bit 28 in packed arg0). */
        {
            uint32_t vmc_packed = (uint32_t)NAGI_PHX_IH_CLIENTID_VMC |
                                  ((uint32_t)NAGI_PHX_IRQSRC_VM_FAULT << 8) |
                                  (1u << 28);
            EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv_full", vmc_packed, 0u, NULL) == NAGI_PHX_OK, "M5_INJ_MMHUB_VM_FAULT");
        }
        EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_DF, NAGI_PHX_IRQSRC_VM_FAULT, NULL) == NAGI_PHX_OK, "M5_INJ_DF_FAULT");
        EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv", 0x00u, 0x00u, NULL) == NAGI_PHX_OK, "M5_INJ_BOGUS_CLIENT0");

        gc_mmio_before = h->gc_mmio_accesses;
        h->irql = NAGI_PHX_IRQL_DISPATCH;
        rc = nagi_phx_irq_drain_dpc(a, 32u, &stats);
        h->irql = NAGI_PHX_IRQL_PASSIVE;
        EXPECT(rc == NAGI_PHX_OK &&
               stats.drained == 11u &&
               stats.cp_eop_count == 1u && /* Strictly 1 kernel ring EOP; userq did NOT bump cp_eop_count! */
               stats.cp_fault_count == 3u &&
               stats.sdma_trap_count == 1u &&
               stats.sdma_fence_count == 1u &&
               stats.gfxhub_vm_fault_count == 1u &&
               stats.mmhub_vm_fault_count == 1u &&
               stats.df_fault_count == 1u &&
               stats.unhandled_count == 1u &&
               h->gc_mmio_accesses == gc_mmio_before &&
               h->trap_calls == 0u,
               "M5_IH6_DPC_ZERO_GC_MMIO_AND_EXACT_RING_EOP_MATCH");

        /* Run deferred PASSIVE fault worker (power-checked!) -> reads & clears status safely. */
        m5_run_pending_works(h);
        h->defer_works = false;
        (void)nagi_phx_check_m5_runtime(a, "test_vm_fault_stats", 0u, 0u, &vmf_tot);
        (void)nagi_phx_check_m5_runtime(a, "test_vm_fault_stats", 2u, 0u, &vmf_runs);
        (void)nagi_phx_check_m5_runtime(a, "test_vm_fault_stats", 3u, 0u, &vmf_stat);
        (void)nagi_phx_check_m5_runtime(a, "test_vm_fault_stats", 4u, 0u, &df_ecc);
        EXPECT(vmf_tot >= 2u && vmf_runs >= 1u && vmf_stat != 0u && df_ecc >= 1u,
               "M5_DEFERRED_PASSIVE_VM_FAULT_WORKER_AND_DF_ECC");

        /* Paired IRQ + WB IB completion gate on BOTH GFX (KGQ) AND Compute (KCQ)!
         * 1. WB-only without EOP IRQ -> REJECTED (TIMEOUT) on BOTH GFX & Compute
         * 2. Delayed intermediate-only EOP (ts <= armed_min_ts) after final WB -> REJECTED on BOTH GFX & Compute
         * 3. WB + delayed fresh EOP (WB-before-IH arrival across sleep_ms ticks) -> PASS on BOTH GFX & Compute
         * 4. Poll-wins-first then EOP arrives -> PASS
         * 5. Invalid SDMA_TRAP ring_id (inst=1, q=1) rejected by classifier in DPC! */
        for (uint32_t rmode = 0u; rmode < 2u; rmode++) {
            uint32_t gate_arg = (rmode == 0u) ? 0u : 2u; /* 0 = GFX KGQ, 2 = Compute KCQ */
            uint32_t last_ts_lo = 0u;
            h->auto_complete_gfx_ib = true;
            h->auto_emit_gfx_eop_on_ib = false;
            h->auto_emit_stale_intermediate_eop = false;
            h->eop_delay_sleeps = 0u;
            EXPECT(nagi_phx_check_m5_runtime(a, "test_paired_ib_gate", gate_arg, 0u, NULL) == NAGI_PHX_ERR_TIMEOUT,
                   rmode == 0u ? "M5_NEG_GFX_WB_ONLY_WITHOUT_EOP_IRQ_FAILS"
                               : "M5_NEG_COMPUTE_WB_ONLY_WITHOUT_EOP_IRQ_FAILS");
            (void)nagi_phx_check_m5_runtime(a, "get_last_ih_ts_lo", 0u, 0u, &last_ts_lo);
            h->stale_eop_ts = (last_ts_lo > 0x10u) ? (last_ts_lo - 0x10u) : last_ts_lo;
            h->auto_emit_stale_intermediate_eop = true;
            EXPECT(nagi_phx_check_m5_runtime(a, "test_paired_ib_gate", gate_arg, 0u, NULL) == NAGI_PHX_ERR_TIMEOUT,
                   rmode == 0u ? "M5_GFX_DELAYED_INTERMEDIATE_EOP_REJECTED"
                               : "M5_COMPUTE_DELAYED_INTERMEDIATE_EOP_REJECTED");
            h->auto_emit_stale_intermediate_eop = false;
            h->auto_emit_gfx_eop_on_ib = true;
            h->eop_delay_sleeps = 2u; /* WB completes first, EOP vector arrives 2 ms later! */
            EXPECT(nagi_phx_check_m5_runtime(a, "test_paired_ib_gate", gate_arg, 0u, NULL) == NAGI_PHX_OK,
                   rmode == 0u ? "M5_POS_GFX_WB_BEFORE_DELAYED_EOP_PASSES"
                               : "M5_POS_COMPUTE_WB_BEFORE_DELAYED_EOP_PASSES");
            h->eop_delay_sleeps = 0u;
            EXPECT(nagi_phx_check_m5_runtime(a, "test_paired_ib_gate", gate_arg, 0u, NULL) == NAGI_PHX_OK,
                   rmode == 0u ? "M5_POS_GFX_WB_PLUS_MATCHING_EOP_IRQ_PASSES"
                               : "M5_POS_COMPUTE_WB_PLUS_MATCHING_EOP_IRQ_PASSES");
        }
        h->auto_complete_gfx_ib = false;
        h->auto_emit_gfx_eop_on_ib = false;
        EXPECT(nagi_phx_check_m5_runtime(a, "test_paired_ib_gate", 1u, 0u, NULL) == NAGI_PHX_OK,
               "M5_POLL_WINS_FIRST_DOES_NOT_HIDE_EOP_IRQ");
        {
            /* M2: SDMA_TRAP with non-zero inst/queue (ring_id = 0x11) MUST be filtered out in DPC! */
            NagiPhxIrqDrainStats bad_sdma_st;
            uint32_t bad_sdma_packed = (uint32_t)NAGI_PHX_IH_CLIENTID_GFX |
                                       ((uint32_t)NAGI_PHX_IRQSRC_SDMA_TRAP << 8) |
                                       (0x11u << 16);
            EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv_full", bad_sdma_packed, 0u, NULL) == NAGI_PHX_OK,
                   "M5_INJ_INVALID_SDMA_TRAP");
            h->irql = NAGI_PHX_IRQL_DISPATCH;
            rc = nagi_phx_irq_drain_dpc(a, 8u, &bad_sdma_st);
            h->irql = NAGI_PHX_IRQL_PASSIVE;
            EXPECT(rc == NAGI_PHX_OK && bad_sdma_st.sdma_trap_count == 0u && bad_sdma_st.unhandled_count == 1u,
                   "M5_INVALID_SDMA_TRAP_FILTERED_UNHANDLED");
        }

        /* Non-trapping DPC stubs: 3 prior CP faults + 3 new stub calls => out_val >= 3. */
        h->irql = NAGI_PHX_IRQL_DISPATCH;
        rc = nagi_phx_check_m5_runtime(a, "dpc_non_trapping_stubs", 0x100u, 0u, &out_val);
        h->irql = NAGI_PHX_IRQL_PASSIVE;
        EXPECT(rc == NAGI_PHX_OK && out_val >= 3u && h->trap_calls == 0u,
               "M5_DPC_STUBS_NON_TRAPPING");
    }

    /* runtime negative checks on live started adapter: C3 pre-commit, versions, RLC safe mode,
     * fw<0x63, unpowered SPM, ring alloc undo & 0-drift! (Unresponsive MES quarantine
     * tests live in Test 2 & Test 6F so Test 1 stays clean with 0 quarantined BOs on normal stop.) */
    EXPECT(nagi_phx_check_m5_runtime(a, "test_mes_precommit_timeout", 0u, 0u, &out_val) == NAGI_PHX_OK && out_val == 20u,
           "M5_MES_PRECOMMIT_TIMEOUT_ETIMEDOUT_AND_SYNC_SEQ_ROLLBACK");
    EXPECT(nagi_phx_check_m5_runtime(a, "test_mes_version_gates", 0u, 0u, NULL) == NAGI_PHX_OK,
           "M5_MES_FW_VERSION_GATES_FAIL_CLOSED_EOPNOTSUPP");
    {
        uint32_t hqd_before = h->hqd_spi_reset_writes;
        EXPECT(nagi_phx_check_m5_runtime(a, "test_rlc_safe_mode_fail", 0u, 0u, NULL) == NAGI_PHX_OK &&
               h->hqd_spi_reset_writes == hqd_before,
               "M5_RLC_ABSENT_CG_FLAGS_FAIL_CLOSED_ZERO_HQD_SPI_WRITES");
        h->rlc_safe_mode_timeout = true;
        EXPECT(nagi_phx_check_m5_runtime(a, "test_rlc_safe_mode_fail", 1u, 0u, NULL) == NAGI_PHX_OK &&
               h->hqd_spi_reset_writes == hqd_before,
               "M5_RLC_SAFE_MODE_TIMEOUT_FAIL_CLOSED_ZERO_HQD_SPI_WRITES");
        h->rlc_safe_mode_timeout = false;
    }
    EXPECT(nagi_phx_check_m5_runtime(a, "test_kcq_resume_fail", 0u, 0u, NULL) == NAGI_PHX_OK,
           "M5_KCQ_RESET_FW_LT_63_EOPNOTSUPP");
    {
        uint32_t spm_before = h->spm_mc_cntl_accesses;
        EXPECT(nagi_phx_check_m5_runtime(a, "test_spm_unpowered", 0u, 0u, NULL) == NAGI_PHX_OK &&
               h->spm_mc_cntl_accesses == spm_before,
               "M5_UNPOWERED_SPM_VMID_ZERO_GC_MMIO");
    }
    EXPECT(nagi_phx_check_m5_runtime(a, "test_kiq_undo_and_alloc_fail", 0u, 0u, NULL) == NAGI_PHX_OK,
           "M5_RING_ALLOC_FAIL_AND_UNDO_ZERO_WPTR_DRIFT_AND_ZERO_SEQ_GAP");
    EXPECT(nagi_phx_check_m5_runtime(a, "test_sync_seq_no_flicker", 0u, 0u, NULL) == NAGI_PHX_OK,
           "M5_SEQ_ZERO_UNCOMMITTED_SYNC_SEQ_FLICKER_SUBMIT_AND_IB_SCHEDULE");
    h->trap_calls = 0u; /* Clear intentional trap count from pre-commit fault probe */
    EXPECT(nagi_phx_check_m5_runtime(a, "test_ring_alloc_rptr_32bit_wrap", 0u, 0u, NULL) == NAGI_PHX_OK,
           "M5_RPTR_RING_ALLOC_32BIT_WRAP_RPTR_AND_FULL_BOUNDARY");
    EXPECT(nagi_phx_check_m5_runtime(a, "test_topology_invalid", 0u, 0u, NULL) == NAGI_PHX_ERR_INVALID &&
           nagi_phx_check_m5_runtime(a, "test_topology_invalid", 9u, 0u, NULL) == NAGI_PHX_ERR_INVALID,
           "M5_INVALID_GC_TOPOLOGY_REJECTED");

    /* Part A (L3): Ring backpressure refuses overwrite with -ENOSPC. */
    EXPECT(nagi_phx_check_m5_runtime(a, "ring_backpressure", 0u, 0u, &out_val) == NAGI_PHX_ERR_NOSPC && out_val > 0u,
           "M5_RING_ALLOC_BACKPRESSURE_ENOSPC");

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
        EXPECT(h->saw_selfring_disable, "M5_STOP_DISABLED_SELFRING_APERTURE");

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
               "M5_ZERO_INTERNAL_BO_WB_LEAKS_AFTER_STOP");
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

    /* Make MES unresponsive -> misc_op times out and quarantines status WB + MES DMA BOs,
     * plus verify KCQ resume fail / null hung_db_array / pipe-fallback-disabled! */
    h->mes_unresponsive = true;
    rc = nagi_phx_check_m5_runtime(a, "mes_timeout_wb_quarantine", 0u, 0u, &q_cnt);
    EXPECT(rc == NAGI_PHX_OK && q_cnt >= 1u, "M5_MES_TIMEOUT_WB_SLOT_QUARANTINED_AND_NEVER_REUSED");
    EXPECT(nagi_phx_check_m5_runtime(a, "test_kcq_resume_fail", 1u, 0u, NULL) == NAGI_PHX_OK,
           "M5_KCQ_RESET_NULL_HUNG_ARRAY_AND_RESUME_FAIL_NO_SCHED_RESTART");
    EXPECT(nagi_phx_check_m5_runtime(a, "test_kcq_resume_fail", 2u, 0u, NULL) == NAGI_PHX_OK,
           "M5_MES_PIPE_FALLBACK_DISABLED_IN_M5");

    /* Unresponsive MES also stops cleanly (even if unmap times out) and confirm_gpu_halt frees quarantined WB. */
    h->mes_unresponsive = false;
    (void)nagi_phx_order_stop(a);
    EXPECT(nagi_phx_confirm_gpu_halt(a) == NAGI_PHX_OK, "M5_CONFIRM_HALT_RELEASES_MES_WB");
    EXPECT(nagi_phx_get_status(a, &st) == NAGI_PHX_OK && st.quarantined_resources == 0u,
           "M5_ZERO_QUARANTINED_AFTER_HALT");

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

    /* Arm hw_access_lost (D3 power loss) BEFORE teardown -> strictly 0 MMIO reads & 0 MMIO writes!
     *: active PSP & GFX queues cannot unmap under lost access -> MUST quarantine
     * DMA BOs, record STEP_GFX & STEP_PSP in unwind_failed_mask, forbid same-boot rebind, and
     * release cleanly after nagi_phx_confirm_gpu_halt() with 0 leaks! */
    EXPECT(nagi_phx_gfx_set_power_state(a, NAGI_PHX_GFX_POWER_D3) == NAGI_PHX_OK, "M5_D3_ARM_LOST_ACCESS");
    r_before = h->mmio_reads;
    w_before = h->mmio_writes;
    EXPECT(nagi_phx_order_stop(a) < 0, "M5_D3_QUAR_STOP_ACTIVE_QUEUES_REPORTS_UNWIND_FAIL");
    EXPECT(h->mmio_reads == r_before && h->mmio_writes == w_before, "M5_D3_ZERO_MMIO_AFTER_HW_ACCESS_LOST");
    EXPECT(nagi_phx_order_d3(a) == NAGI_PHX_OK && h->mmio_reads == r_before && h->mmio_writes == w_before,
           "M5_D3_TRANSITION_IDEMPOTENT_ZERO_MMIO");
    EXPECT(nagi_phx_get_journal(a, &j) == NAGI_PHX_OK && check_reverse_disjoint_journal(&j) &&
           (j.unwind_failed_mask & (1u << NAGI_PHX_STEP_SDMA)) != 0u &&
           (j.unwind_failed_mask & (1u << NAGI_PHX_STEP_MES)) != 0u &&
           (j.unwind_failed_mask & (1u << NAGI_PHX_STEP_GFX)) != 0u &&
           (j.unwind_failed_mask & (1u << NAGI_PHX_STEP_PSP)) != 0u &&
           j.same_boot_rebind_forbidden,
           "M5_D3_QUAR_QUARANTINES_SDMA_MES_GFX_PSP_AND_FORBIDS_REBIND");
    {
        uint32_t qbos = 0u;
        EXPECT(nagi_phx_check_m5_runtime(a, "get_quarantined_bos", 0u, 0u, &qbos) == NAGI_PHX_OK && qbos > 0u,
               "M5_D3_QUAR_DMA_BOS_PINNED_UNTIL_CONFIRM_HALT");
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_ERR_BUSY, "M5_D3_QUAR_SAME_BOOT_REBIND_REFUSED");
        EXPECT(nagi_phx_confirm_gpu_halt(a) == NAGI_PHX_OK, "M5_D3_QUAR_CONFIRM_HALT");
        EXPECT(nagi_phx_check_m5_runtime(a, "get_quarantined_bos", 0u, 0u, &qbos) == NAGI_PHX_OK && qbos == 0u,
               "M5_D3_QUAR_ALL_QUARANTINED_BOS_RELEASED_ON_HALT");
    }
    EXPECT(nagi_phx_check_m5_runtime(a, "check_active_bo_wb_leaks", 0u, 0u, &leaks) == NAGI_PHX_OK && leaks == 0u,
           "M5_D3_ZERO_INTERNAL_LEAKS");

    nagi_phx_adapter_destroy(a);
    EXPECT(host_has_zero_leaks(h), "M5_D3_ZERO_HOST_LEAKS");
    free(h);
}

/* A later caps refusal cannot undo the work of starting two queues. */
static void test_m5_live_address_config(void)
{
    for (uint32_t i = 0; i <= 8u; ++i) {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxAcquireJournal j = {0};
        NagiPhxStatus status = {0};
        const uint32_t raw = i == 0u ? 0u : i == 8u ? 0xffffffffu : (0x242u | (i << 3u));
        EXPECT(h != NULL, "M5_GB_HOST");
        if (!h) return;
        init_m5_host(h, &ops, 70u, 0u);
        make_m5_inventory(&inv, 0u);
        h->regs[h->gc_base0 + REG_GC_GB_ADDR_CONFIG] = raw;
        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK, "M5_GB_CREATE");
        if (a) {
            EXPECT(nagi_phx_order_start(a) < 0, "M5_GB_REFUSED");
            EXPECT(nagi_phx_get_journal(a, &j) == NAGI_PHX_OK &&
                   j.failed_step == (int32_t)NAGI_PHX_STEP_GFX &&
                   !(j.acquired_mask & (1u << NAGI_PHX_STEP_GFX)), "M5_GB_FAIL_AT_GFX");
            EXPECT(nagi_phx_get_status(a, &status) == NAGI_PHX_OK && !status.started, "M5_GB_NOT_STARTED");
            EXPECT(count_mes_opcode(h, MES_OP_ADD_QUEUE) == 0u, "M5_GB_NO_ADD_QUEUE");
            nagi_phx_adapter_destroy(a);
        }
        EXPECT(host_has_zero_leaks(h), "M5_GB_NO_LEAK");
        free(h);
    }
}

/* Test 6: Targeted Negative & Boundary Suite ---- */
static void test_m5_safety_hardening_suite(void)
{
    /* 6A (C1): PSP SOS dead, LOAD_TOC tmr_size=0, and missing required RLC SRM slice all fail closed! */
    for (int mode = 0; mode < 3; mode++) {
        M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        init_m5_host(h, &ops, 60u + (uint32_t)mode, 0u);
        make_m5_inventory(&inv, 0u);
        if (mode == 0) h->psp_sos_dead = true;
        if (mode == 1) h->psp_zero_tmr = true;
        if (mode == 2) h->corrupt_rlc_missing_srm = true;
        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK, "M5_PSP_CREATE");
        EXPECT(nagi_phx_order_start(a) < 0, mode == 0 ? "M5_PSP_PSP_SOS_DEAD_FAIL_CLOSED" :
                                            mode == 1 ? "M5_PSP_PSP_ZERO_TMR_FAIL_CLOSED" :
                                                        "M5_PSP_MISSING_REQUIRED_RLC_SLICE_FAIL_CLOSED");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "M5_PSP_ZERO_LEAKS");
        free(h);
    }

    /* 6B: PSP bad wptr (unaligned / OOB / 32-bit wrap) fails closed with -EIO,
     * quarantines PSP BOs, forbids rebind, and frees cleanly on confirm_gpu_halt! */
    {
        static const uint32_t k_bad_wptrs[3] = { 1u, 1024u, 0x40000001u };
        for (int i = 0; i < 3; i++) {
            M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
            NagiPhxHostOps ops;
            NagiPhxInventory inv;
            NagiPhxAdapter *a = NULL;
            uint32_t qbos = 0u;
            init_m5_host(h, &ops, 65u + (uint32_t)i, 0u);
            make_m5_inventory(&inv, 0u);
            EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK, "M5_PSP_WPTR_CREATE");
            EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK, "M5_PSP_WPTR_START");
            h->psp_poison_wptr = true;
            h->psp_poison_wptr_val = k_bad_wptrs[i];
            EXPECT(nagi_phx_order_stop(a) < 0, "M5_PSP_WPTR_BAD_PSP_WPTR_FAIL_CLOSED");
            EXPECT(nagi_phx_check_m5_runtime(a, "get_quarantined_bos", 0u, 0u, &qbos) == NAGI_PHX_OK && qbos > 0u,
                   "M5_QUAR_PSP_STOP_FAIL_QUARANTINES_BOS");
            EXPECT(nagi_phx_confirm_gpu_halt(a) == NAGI_PHX_OK, "M5_PSP_WPTR_CONFIRM_HALT");
            nagi_phx_adapter_destroy(a);
            EXPECT(host_has_zero_leaks(h), "M5_PSP_WPTR_ZERO_LEAKS");
            free(h);
        }
    }

    /* 6C: Live regGB_ADDR_CONFIG == 0 fails closed; cleaner BO alloc failure fails closed;
     * GFXHUB direct VMID0 TLB flush timeout fails closed at STEP_GFXHUB BEFORE CP start (both M5 & M4)! */
    for (int mode = 0; mode < 4; mode++) {
        M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxAcquireJournal j;
        init_m5_host(h, &ops, 70u + (uint32_t)mode, 0u);
        make_m5_inventory(&inv, 0u);
        if (mode == 0) h->regs[h->gc_base0 + REG_GC_GB_ADDR_CONFIG] = 0u;
        if (mode == 1) h->fail_cleaner_bo_alloc = true;
        if (mode == 2) h->withhold_gfxhub_tlb_ack = true;
        if (mode == 3) { h->withhold_gfxhub_tlb_ack = true; inv.enable_m5_runtime = false; }
        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK, "M5_SAFETY_6C_CREATE");
        EXPECT(nagi_phx_order_start(a) < 0, mode == 0 ? "M5_CFG_LIVE_ZERO_GB_ADDR_CONFIG_FAIL_CLOSED" :
                                            mode == 1 ? "M5_CLEANER_CLEANER_ALLOC_FAIL_CLOSED" :
                                            mode == 2 ? "M5_TLB_GFXHUB_TLB_TIMEOUT_FAIL_CLOSED" :
                                                        "M5_TLB_GFXHUB_TLB_TIMEOUT_FAIL_CLOSED");
        if (mode >= 2) {
            EXPECT(nagi_phx_get_journal(a, &j) == NAGI_PHX_OK &&
                   j.failed_step == (int32_t)NAGI_PHX_STEP_GFXHUB &&
                   (j.acquired_mask & (1u << NAGI_PHX_STEP_GFX)) == 0u,
                   mode == 2 ? "M5_TLB_STOPS_AT_GFXHUB_BEFORE_CP"
                             : "M5_TLB_STOPS_AT_GFXHUB_BEFORE_CP");
        }
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "M5_SAFETY_6C_ZERO_LEAKS");
        free(h);
    }

    /* 6D: Corrupted MMHUB / GFXHUB VMID 0, VMID 7 (driver), and VMID 15 (MES)
     * context register readbacks MUST ALL fail closed BEFORE CP starts! */
    for (int hub = 0; hub < 2; hub++) {
        static const uint32_t k_vmids[3] = { 0u, 7u, 15u };
        for (int vi = 0; vi < 3; vi++) {
            M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
            NagiPhxHostOps ops;
            NagiPhxInventory inv;
            NagiPhxAdapter *a = NULL;
            init_m5_host(h, &ops, 75u + (uint32_t)(hub * 3 + vi), 0u);
            make_m5_inventory(&inv, 0u);
            if (hub == 0) {
                if (k_vmids[vi] == 0u) h->corrupt_mmhub_ctx0_readback = true;
                else                   h->corrupt_mmhub_vmid_readback = k_vmids[vi];
            } else {
                if (k_vmids[vi] == 0u) h->corrupt_gfxhub_ctx0_readback = true;
                else                   h->corrupt_gfxhub_vmid_readback = k_vmids[vi];
            }
            EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK, "M5_VMID_CREATE");
            EXPECT(nagi_phx_order_start(a) < 0,
                   (hub == 0 && vi == 0) ? "M5_VMID_MMHUB_VMID0_READBACK_MISMATCH_FAIL" :
                   (hub == 0 && vi == 1) ? "M5_VMID_MMHUB_VMID7_READBACK_MISMATCH_FAIL" :
                   (hub == 0 && vi == 2) ? "M5_VMID_MMHUB_VMID15_READBACK_MISMATCH_FAIL" :
                   (hub == 1 && vi == 0) ? "M5_VMID_GFXHUB_VMID0_READBACK_MISMATCH_FAIL" :
                   (hub == 1 && vi == 1) ? "M5_VMID_GFXHUB_VMID7_READBACK_MISMATCH_FAIL" :
                                           "M5_VMID_GFXHUB_VMID15_READBACK_MISMATCH_FAIL");
            nagi_phx_adapter_destroy(a);
            EXPECT(host_has_zero_leaks(h), "M5_VMID_ZERO_LEAKS");
            free(h);
        }
    }

    /* 6E: Strict 44-bit system DMA bounds (< 1ULL << 44) & 12288 B Vega10+ BAR2 doorbell check! */
    {
        NagiPhxInventory inv;
        make_m5_inventory(&inv, 0u);
        /* M1: BAR2 = 8192 B (< 12288 B) refused when enable_mes; 12288 B accepted! */
        inv.bar2_doorbell_len = 8192ULL;
        EXPECT(nagi_phx_validate_m4_inventory(&inv) == NAGI_PHX_ERR_INVALID, "M5_DB_BAR2_8192_REFUSED");
        inv.bar2_doorbell_len = 12288ULL;
        EXPECT(nagi_phx_validate_m4_inventory(&inv) == NAGI_PHX_OK, "M5_DB_BAR2_12288_ACCEPTED");

        /* dummy_page_pa at (1ULL<<44)-4096 passes; 1ULL<<44 fails; crossing 1ULL<<44 fails! */
        make_m5_inventory(&inv, 0u);
        inv.dummy_page_pa = (1ULL << 44) - 4096ULL;
        inv.dummy_page_size = 4096ULL;
        EXPECT(nagi_phx_validate_m4_inventory(&inv) == NAGI_PHX_OK, "M5_DMA44_DUMMY_MAX_44BIT_PASS");

        inv.dummy_page_pa = (1ULL << 44);
        EXPECT(nagi_phx_validate_m4_inventory(&inv) == NAGI_PHX_ERR_INVALID, "M5_DMA44_DUMMY_AT_1_SHL_44_FAIL");

        inv.dummy_page_pa = (1ULL << 44) - 4096ULL;
        inv.dummy_page_size = 8192ULL;
        EXPECT(nagi_phx_validate_m4_inventory(&inv) == NAGI_PHX_ERR_INVALID, "M5_DMA44_DUMMY_CROSS_44BIT_FAIL");

        make_m5_inventory(&inv, 0u);
        inv.gart_pd_addr = (1ULL << 44) - inv.gart_pd_size;
        EXPECT(nagi_phx_validate_m4_inventory(&inv) == NAGI_PHX_OK, "M5_DMA44_GART_PD_MAX_44BIT_PASS");
        inv.gart_pd_addr = (1ULL << 44);
        EXPECT(nagi_phx_validate_m4_inventory(&inv) == NAGI_PHX_ERR_INVALID, "M5_DMA44_GART_PD_AT_1_SHL_44_FAIL");
        inv.gart_pd_addr = (1ULL << 44) - 4096ULL; /* size = 1 MiB -> crosses 1ULL<<44 */
        EXPECT(nagi_phx_validate_m4_inventory(&inv) == NAGI_PHX_ERR_INVALID, "M5_DMA44_GART_PD_CROSS_44BIT_FAIL");

        /* dynamic BO allocation boundary test. */
        M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
        NagiPhxHostOps ops;
        NagiPhxAdapter *a = NULL;
        init_m5_host(h, &ops, 80u, 0u);
        make_m5_inventory(&inv, 0u);
        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK, "M5_DMA44_BO_CREATE");
        h->override_dma_pa = true;
        h->forced_dma_pa = (1ULL << 44) - 4096ULL;
        EXPECT(nagi_phx_check_m5_runtime(a, "test_sys_dma_44bit_bo", 4096u, 0u, NULL) == NAGI_PHX_OK,
               "M5_DMA44_BO_MAX_44BIT_PASS");
        h->forced_dma_pa = (1ULL << 44);
        EXPECT(nagi_phx_check_m5_runtime(a, "test_sys_dma_44bit_bo", 4096u, 0u, NULL) < 0,
               "M5_DMA44_BO_AT_1_SHL_44_FAIL");
        h->forced_dma_pa = (1ULL << 44) - 4096ULL;
        EXPECT(nagi_phx_check_m5_runtime(a, "test_sys_dma_44bit_bo", 8192u, 0u, NULL) < 0,
               "M5_DMA44_BO_CROSS_44BIT_FAIL");
        h->override_dma_pa = false;
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "M5_DMA44_BO_ZERO_LEAKS");
        free(h);
    }

    /* 6F (passthrough & storm containment):
     * - Passthrough APU emits HDP flush AFTER VM_FLUSH and BEFORE CNTX_CNTL!
     * - Mode 2 reset clears started=false & power=UNKNOWN!
     * - >32 VM faults in DPC trigger storm containment without GC MMIO! */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxStatus st;
        NagiPhxIbDesc ib = { 0x000000F407000000ULL, 8u, 0u };
        uint32_t w_before = 0u, w_after = 0u, seq = 0u, suppressed = 0u;
        int idx_pipe = -1, idx_vm = -1, idx_hdp = -1, idx_cntx = -1;

        init_m5_host(h, &ops, 85u, 0u);
        make_m5_inventory(&inv, 0u);
        inv.is_passthrough = true;
        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK, "M5_SAFETY_6F_CREATE");
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK, "M5_SAFETY_6F_START");

        (void)nagi_phx_check_m5_runtime(a, "get_gfx_ring_wptr", 0u, 0u, &w_before);
        EXPECT(nagi_phx_queue_submit_ibs(a, NAGI_PHX_QUEUE_GFX, 1u, 0x800400000ULL, &ib, 1u, &seq) == NAGI_PHX_OK,
               "M5_PASS_PASSTHROUGH_SUBMIT_OK");
        (void)nagi_phx_check_m5_runtime(a, "get_gfx_ring_wptr", 0u, 0u, &w_after);
        uint32_t hdp_req_reg = h->nbio_base2 + REG_NBIO_GPU_HDP_FLUSH_REQ;
        for (uint32_t d = w_before; d < w_after; d++) {
            uint32_t dw = 0u, dw1 = 0u, dw2 = 0u;
            (void)nagi_phx_check_m5_runtime(a, "inspect_gfx_ring_dwords", d, 0u, &dw);
            if ((dw >> 30) == 3u) {
                uint32_t op = (dw >> 8) & 0xFFu;
                if (op == PM4_WAIT_REG_MEM) {
                    (void)nagi_phx_check_m5_runtime(a, "inspect_gfx_ring_dwords", d + 1u, 0u, &dw1);
                    (void)nagi_phx_check_m5_runtime(a, "inspect_gfx_ring_dwords", d + 2u, 0u, &dw2);
                    if ((dw1 & 0x10u) != 0u && idx_pipe < 0) idx_pipe = (int)d;
                    else if ((dw1 & 0x10u) == 0u && (dw1 & 0x40u) != 0u && dw2 == hdp_req_reg && idx_hdp < 0) idx_hdp = (int)d;
                }
                if (op == PM4_PFP_SYNC_ME && idx_vm < 0) idx_vm = (int)d;
                if (op == PM4_CONTEXT_CONTROL && idx_cntx < 0) idx_cntx = (int)d;
            }
        }
        EXPECT(idx_pipe >= 0 && idx_vm > idx_pipe && idx_hdp > idx_vm && idx_cntx > idx_hdp,
               "M5_PASS_PASSTHROUGH_HDP_AFTER_VM_AND_BEFORE_CNTX");

        /* storm containment: inject 40 GFXHUB VM faults -> 0 GC MMIO in DPC, storm_suppressed >= 8! */
        h->defer_works = true;
        for (uint32_t k = 0u; k < 40u; k++) {
            (void)nagi_phx_check_m5_runtime(a, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_GFX, NAGI_PHX_IRQSRC_VM_FAULT, NULL);
        }
        {
            uint32_t gc_before = h->gc_mmio_accesses;
            NagiPhxIrqDrainStats dst;
            h->irql = NAGI_PHX_IRQL_DISPATCH;
            (void)nagi_phx_irq_drain_dpc(a, 64u, &dst);
            h->irql = NAGI_PHX_IRQL_PASSIVE;
            (void)nagi_phx_check_m5_runtime(a, "test_vm_fault_stats", 1u, 0u, &suppressed);
            EXPECT(dst.gfxhub_vm_fault_count == 40u && h->gc_mmio_accesses == gc_before && suppressed >= 8u,
                   "M5_STORM_VM_FAULT_STORM_CONTAINMENT_ZERO_GC_MMIO");
        }
        m5_run_pending_works(h);
        h->defer_works = false;

        /* Mode 2 reset clears started=false & gfx_power_state=UNKNOWN! */
        EXPECT(nagi_phx_order_mode2_reset(a) == NAGI_PHX_OK &&
               nagi_phx_get_status(a, &st) == NAGI_PHX_OK &&
               !st.started && st.gfx_power_state == NAGI_PHX_GFX_POWER_UNKNOWN && st.gfxoff_refcount == 0u,
               "M5_RESET_MODE2_RESET_CLEARS_STARTED_AND_POWER_UNKNOWN");

        (void)nagi_phx_order_stop(a);
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "M5_SAFETY_6F_ZERO_LEAKS");
        free(h);
    }

    /* 6G:
     * -: Full per-page continuity validation (rejects interior page hole with preserved endpoints,
     *       bad offset, insufficient page_count, and >= 2^44 extent!).
     * - M2: Separate callback-table NULL checks vs synthetic non-identity IOVA check.
     * -: Non-idle regCP_STAT != 0 after AUTOLOAD_RLC + SMU power-up fails closed BEFORE CP start! */
    {
        /* per-page continuity check */
        const uint64_t ok_pfns[4] = { 0x1000ULL, 0x1001ULL, 0x1002ULL, 0x1003ULL };
        const uint64_t hole_pfns[4] = { 0x1000ULL, 0x1001ULL, 0x1099ULL, 0x1003ULL }; /* Same endpoints 0x1000 & 0x1003! */
        const uint64_t hi_pfns[2] = { (1ULL << 32) - 1ULL, (1ULL << 32) };
        uint64_t base_pa = 0ULL;
        EXPECT(nagi_phx_addr_validate_contiguous_dma_pages(ok_pfns, 4u, 0x200u, 0x3A00ULL, &base_pa) == NAGI_PHX_OK &&
               base_pa == 0x0000000001000200ULL,
               "M5_CONTIG_CONTIGUOUS_4_PAGES_PASS");
        EXPECT(nagi_phx_addr_validate_contiguous_dma_pages(hole_pfns, 4u, 0u, 0x4000ULL, &base_pa) == NAGI_PHX_ERR_INVALID,
               "M5_CONTIG_INTERIOR_PAGE_HOLE_SAME_ENDPOINTS_REJECTED");
        EXPECT(nagi_phx_addr_validate_contiguous_dma_pages(ok_pfns, 4u, 4096u, 4096ULL, &base_pa) == NAGI_PHX_ERR_INVALID,
               "M5_CONTIG_OFFSET_GE_4096_REJECTED");
        EXPECT(nagi_phx_addr_validate_contiguous_dma_pages(ok_pfns, 3u, 0x200u, 0x3F00ULL, &base_pa) == NAGI_PHX_ERR_INVALID,
               "M5_CONTIG_INSUFFICIENT_PAGE_COUNT_REJECTED");
        EXPECT(nagi_phx_addr_validate_contiguous_dma_pages(hi_pfns, 2u, 0u, 8192ULL, &base_pa) == NAGI_PHX_ERR_INVALID,
               "M5_CONTIG_CROSS_44BIT_PFN_REJECTED");
    }
    {
        /* M2 (a): Callback-table / NULL-pointer availability checks (distinct from active IOMMU remapping). */
        M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        init_m5_host(h, &ops, 90u, 0u);
        make_m5_inventory(&inv, 0u);
        ops.free_dma_bo = NULL; /* Asymmetric alloc != NULL && free == NULL MUST fail at create */
        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_ERR_INVALID && a == NULL,
               "M5_DMA_CB_ASYMMETRIC_DMA_CALLBACKS_REJECTED");
        ops.alloc_dma_bo = NULL; /* Both NULL: adapter creates, DMA allocation returns NOTSUPP */
        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL,
               "M5_DMA_CB_NO_DMA_CALLBACKS_CREATE_OK");
        EXPECT(nagi_phx_check_m5_runtime(a, "test_non_identity_iova", 0u, 0u, NULL) == NAGI_PHX_ERR_NOTSUPP,
               "M5_DMA_CB_MISSING_ALLOC_DMA_CALLBACK_NOTSUPP");
        nagi_phx_adapter_destroy(a);
        a = NULL;
        /* M2 (b): Synthetic non-identity IOVA check (phys_addr != gpu_mc_addr, < 2^44). */
        init_m5_host(h, &ops, 91u, 0u);
        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL, "M5_DMA_CB_IOVA_CREATE");
        h->override_dma_pa = true;
        h->forced_dma_pa = 0x0000001234560000ULL;
        EXPECT(nagi_phx_check_m5_runtime(a, "test_non_identity_iova", 0u, 0u, NULL) == NAGI_PHX_OK,
               "M5_DMA_CB_SYNTHETIC_NON_IDENTITY_IOVA_PASS");
        h->override_dma_pa = false;
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "M5_DMA_CB_ZERO_LEAKS");
        free(h);
    }
    {
        /* Non-idle CP (regCP_STAT != 0) after PSP AUTOLOAD_RLC + SMU power-up fails closed BEFORE CP start! */
        M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        init_m5_host(h, &ops, 92u, 0u);
        make_m5_inventory(&inv, 0u);
        h->regs[h->gc_base0 + 0x0F40u] = 1u; /* regCP_STAT != 0 */
        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK, "M5_CP_STAT_CREATE");
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_ERR_BUSY, "M5_CP_STAT_NON_IDLE_CP_STAT_FAILS_CLOSED");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "M5_CP_STAT_ZERO_LEAKS");
        free(h);
    }
    {
        /* MES sched_version < 0x47 in mes_v11_0_kiq_hw_init disables MES BEFORE queue_init and returns -EOPNOTSUPP! */
        M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        init_m5_host(h, &ops, 93u, 0u);
        make_m5_inventory(&inv, 0u);
        h->mes_fw_ver_override = 0x46u;
        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK, "M5_MES_VER_LT_47_CREATE");
        EXPECT(nagi_phx_order_start(a) < 0, "M5_MES_VER_MES_KIQ_LT_47_DISABLES_AND_FAILS_CLOSED");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "M5_MES_VER_LT_47_ZERO_LEAKS");
        free(h);
    }
    {
        /* PSP ring_create failure after C2PMSG_69/70/64 programming quarantines rbuf & forbids rebind until halt! */
        M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxAcquireJournal j;
        uint32_t qbos = 0u;
        init_m5_host(h, &ops, 94u, 0u);
        make_m5_inventory(&inv, 0u);
        h->psp_ring_create_fail = true;
        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK, "M5_PSP_RING_CREATE");
        EXPECT(nagi_phx_order_start(a) < 0, "M5_PSP_RING_CREATE_FAIL_CLOSED");
        EXPECT(nagi_phx_get_journal(a, &j) == NAGI_PHX_OK && j.same_boot_rebind_forbidden,
               "M5_PSP_RING_CREATE_FAIL_FORBIDS_REBIND");
        EXPECT(nagi_phx_check_m5_runtime(a, "get_quarantined_bos", 0u, 0u, &qbos) == NAGI_PHX_OK && qbos >= 1u,
               "M5_PSP_RING_CREATE_FAIL_QUARANTINES_RBUF");
        EXPECT(nagi_phx_confirm_gpu_halt(a) == NAGI_PHX_OK, "M5_PSP_RING_CONFIRM_HALT");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "M5_PSP_RING_ZERO_LEAKS");
        free(h);
    }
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

/* ---- Test 7: Real Legion Go 512 KiB BAR5 & Real Silicon IP Discovery Bases (NBIF.bases[5] == 0x4040000) ---- */
static void test_m5_real_legion_go_512k_bar5_nbio_smn(void)
{
    M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
    NagiPhxHostOps ops;
    NagiPhxInventory inv;
    NagiPhxAdapter *a = NULL;
    NagiPhxAcquireJournal j;
    int rc;

    /* Exact Lenovo Legion Go (1002:15BF rev 04) measured IP discovery bases. */
    static const uint32_t gc_b[3]     = { 0x00001260u, 0x0000A000u, 0x02402C00u };
    static const uint32_t mm_b[3]     = { 0x00013200u, 0x0001A000u, 0x02408800u };
    static const uint32_t hdp_b[2]    = { 0x00000F20u, 0x0240A400u };
    static const uint32_t nbio_b[6]   = { 0x00000000u, 0x00000014u, 0x00000D20u,
                                          0x00010400u, 0x0241B000u, 0x04040000u };
    static const uint32_t oss_b[2]    = { 0x000010A0u, 0x0240A000u };
    static const uint32_t sdma_b[3]   = { 0x00001260u, 0x0000A000u, 0x02402C00u };
    static const uint32_t mp0_b[6]    = { 0x00004000u, 0x00016000u, 0x00DC0000u,
                                          0x00E00000u, 0x00E40000u, 0x0243FC00u };
    static const uint32_t mp1_b[6]    = { 0x00004000u, 0x00016000u, 0x00DC0000u,
                                          0x00E00000u, 0x00E40000u, 0x0243FC00u };
    static const uint32_t smuio_b[4]  = { 0x00016800u, 0x00016A00u, 0x00440000u, 0x02401000u };
    static const uint32_t athub_b[3]  = { 0x00000C00u, 0x00013300u, 0x02408C00u };
    static const uint32_t dmu_b[5]    = { 0x00000012u, 0x000000C0u, 0x000034C0u,
                                          0x00009000u, 0x02403C00u };
    static const uint32_t vcn_b[2]    = { 0x00007800u, 0x00007E00u };

    init_m5_host(h, &ops, 95u, 0u);
    /* Override M5Host block base shortcuts to match real Legion Go silicon. */
    h->gc_base0    = gc_b[0];
    h->gc_base1    = gc_b[1];
    h->mmhub_base1 = mm_b[1];
    h->nbio_base2  = nbio_b[2];
    h->nbio_base5  = nbio_b[5];
    h->mp0_base0   = mp0_b[1]; /* MP0 base 1 (0x16000) */
    h->mp1_base1   = mp1_b[1]; /* MP1 base 1 (0x16000) */

    /* Re-seed live hardware register state at the real Legion Go offsets. */
    h->regs[h->gc_base0 + REG_GC_GB_ADDR_CONFIG] = 0x00000242u;
    h->regs[h->gc_base1 + REG_GC_RLC_CNTL] = 0x00000001u;
    h->regs[h->mp1_base1 + REG_MP1_C2PMSG_90] = 1u;
    h->regs[h->nbio_base2 + REG_NBIO_RCC_STRAP0] = (2u << 24);
    h->regs[h->gc_base0 + REG_GC_VM_FAULT_STATUS] = 0x0000A5A5u;
    h->regs[h->mmhub_base1 + REG_MMHUB_VM_FAULT_STATUS] = 0x00005A5Au;
    /* Seed INTERRUPT_CNTL with IH_DUMMY_RD_OVERRIDE(bit0) | IH_REQ_NONSNOOP_EN(bit3) set
     * so we prove nbio_v7_7_ih_control() read-modify-writes it via SMN PCIE indirect. */
    h->pcie_ih_cntl_val = 0x0000A509u;

    make_m5_inventory(&inv, 0u);
    inv.ip_row_count = 0u;
    memset(inv.ip_rows, 0, sizeof(inv.ip_rows));
    add_ip_row(&inv, NAGI_PHX_HWID_GC,     NAGI_PHX_IP_VER(11, 0, 1), 3u, gc_b);
    add_ip_row(&inv, NAGI_PHX_HWID_MMHUB,  NAGI_PHX_IP_VER(3, 0, 1),  3u, mm_b);
    add_ip_row(&inv, NAGI_PHX_HWID_HDP,    NAGI_PHX_IP_VER(5, 2, 1),  2u, hdp_b);
    add_ip_row(&inv, NAGI_PHX_HWID_NBIF,   NAGI_PHX_IP_VER(7, 7, 0),  6u, nbio_b);
    add_ip_row(&inv, NAGI_PHX_HWID_OSSSYS, NAGI_PHX_IP_VER(6, 0, 1),  2u, oss_b);
    add_ip_row(&inv, NAGI_PHX_HWID_SDMA0,  NAGI_PHX_IP_VER(6, 0, 1),  3u, sdma_b);
    add_ip_row(&inv, NAGI_PHX_HWID_MP0,    NAGI_PHX_IP_VER(13, 0, 4), 6u, mp0_b);
    add_ip_row(&inv, NAGI_PHX_HWID_MP1,    NAGI_PHX_IP_VER(13, 0, 4), 6u, mp1_b);
    add_ip_row(&inv, NAGI_PHX_HWID_SMUIO,  NAGI_PHX_IP_VER(13, 0, 7), 4u, smuio_b);
    add_ip_row(&inv, NAGI_PHX_HWID_ATHUB,  NAGI_PHX_IP_VER(3, 0, 1),  3u, athub_b);
    add_ip_row(&inv, NAGI_PHX_HWID_DMU,    NAGI_PHX_IP_VER(3, 1, 4),  5u, dmu_b);
    add_ip_row(&inv, NAGI_PHX_HWID_VCN,    NAGI_PHX_IP_VER(4, 0, 2),  2u, vcn_b);

    /* Real Legion Go 512 KiB BAR5 (0x80000 bytes = 0x20000 dwords). */
    inv.bar5_mmio_len = 0x00080000ULL;

    rc = nagi_phx_adapter_create(&inv, &ops, &a);
    EXPECT(rc == NAGI_PHX_OK && a != NULL, "M5_LEGION512K_CREATE");

    h->self_adapter = a;
    rc = nagi_phx_order_start(a);
    EXPECT(rc == NAGI_PHX_OK && h->trap_calls == 0u, "M5_LEGION512K_ORDER_START_ZERO_TRAPS");
    EXPECT(nagi_phx_get_journal(a, &j) == NAGI_PHX_OK &&
           j.acquire_count == (uint32_t)NAGI_PHX_STEP_VCN &&
           j.failed_step == -1,
           "M5_LEGION512K_ALL_11_STEPS_ACQUIRED");

    /* Prove NBIF.bases[5] == 0x4040000 registers routed cleanly through pcie_rreg32/pcie_wreg32! */
    EXPECT(h->saw_pcie_fb_en_enable && h->pcie_fb_en_writes >= 1u && h->pcie_fb_en_last_val == 0x3u,
           "M5_LEGION512K_BIF_FB_EN_ENABLED_VIA_SMN_PCIE");
    EXPECT(h->pcie_ih_cntl2_writes >= 1u &&
           h->pcie_ih_cntl2_val == (uint32_t)(inv.dummy_page_pa >> 8),
           "M5_LEGION512K_IH_CNTL2_WRITTEN_VIA_SMN_PCIE");
    EXPECT(h->pcie_ih_cntl_reads >= 1u &&
           h->pcie_ih_cntl_writes >= 1u &&
           h->pcie_ih_cntl_val == 0x0000A500u,
           "M5_LEGION512K_IH_CNTL_RMW_VIA_SMN_PCIE");
    EXPECT(h->saw_pcie_mst_ctrl3_write, "M5_LEGION512K_MST_CTRL3_VIA_SMN_PCIE");

    /* Order stop on Phoenix APU must keep BIF_FB_EN enabled (Linux soc21_common_hw_fini) with 0 traps & clean reverse unwind. */
    rc = nagi_phx_order_stop(a);
    EXPECT(rc == NAGI_PHX_OK && h->trap_calls == 0u, "M5_LEGION512K_ORDER_STOP_ZERO_TRAPS");
    EXPECT(!h->saw_pcie_fb_en_disable && h->pcie_fb_en_last_val == 0x3u,
           "M5_LEGION512K_BIF_FB_EN_KEPT_ENABLED_ON_APU_STOP");
    EXPECT(nagi_phx_get_journal(a, &j) == NAGI_PHX_OK &&
           check_reverse_disjoint_journal(&j) &&
           j.unwind_failed_mask == 0u,
           "M5_LEGION512K_CLEAN_REVERSE_UNWIND");

    nagi_phx_adapter_destroy(a);
    EXPECT(host_has_zero_leaks(h), "M5_LEGION512K_ZERO_HOST_LEAKS");
    free(h);
}

/* Helper: locate active DMA entry by exact base MC address (returns CPU VA + size). */
static uint8_t *find_dma_bo_by_mc(M5Host *h, uint64_t mc_addr, uint64_t *out_size)
{
    for (uint32_t i = 0u; i < M5_MAX_DMA_TRACK; i++) {
        if (h->dmas[i].active && h->dmas[i].mc_addr == mc_addr) {
            if (out_size) {
                *out_size = h->dmas[i].size;
            }
            return h->dmas[i].cpu_va;
        }
    }
    return NULL;
}

/* ---- Test 8: M4 Live-Silicon Regressions (Legion Go 1002:15BF rev 04) ----
 * 1. F32 CP path (hdr_v=1.0, rs64_enable=false, CP_MEC1_JT skipped on PSP autoload,
 *    num_gfx_rings=1 & num_compute_rings=1 clamp matching queue_bitmap).
 * 2. Step 10 sdma.trap_irq enable (amdgpu_irq_get) on order_start & disable (amdgpu_irq_put)
 *    on order_stop / unwind / D3 lost-access.
 * 3. nagi_phx_irq_drain_dpc bounded rptr wait (<= 50 us) when SDMA_TRAP arrives with
 *    fence_wb == expected_wb_val while rptr initially lags and advances after stall_us ticks.
 * 4. SDMA emit_mem_sync (SDMA_OP_GCR_REQ) emission bracketing IBs on nagi_phx_queue_submit_ibs.
 */
static void test_m5_m4_live_silicon_regressions(void)
{
    /* ---- 8A: F32 CP path (hdr_v=1.0, rs64_enable=false, CP_MEC1_JT skipped, ring clamp) ---- */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxGfxConfig cfg;
        NagiPhxAcquireJournal j;
        NagiPhxIbDesc ib = { 0x000000F408000000ULL, 16u, 0u };
        uint32_t trace[32];
        uint32_t cnt = 0u, seq_g = 0u, seq_c = 0u;
        bool autoload = false;
        int rc;

        init_m5_host(h, &ops, 100u, 0u);
        h->use_f32_cp_fw = true;
        make_m5_inventory(&inv, 0u);

        rc = nagi_phx_adapter_create(&inv, &ops, &a);
        EXPECT(rc == NAGI_PHX_OK && a != NULL, "M4_REG_F32_CREATE");

        h->self_adapter = a;
        rc = nagi_phx_order_start(a);
        EXPECT(rc == NAGI_PHX_OK && h->trap_calls == 0u, "M4_REG_F32_ORDER_START_OK");
        EXPECT(nagi_phx_get_journal(a, &j) == NAGI_PHX_OK &&
               j.acquire_count == (uint32_t)NAGI_PHX_STEP_VCN &&
               j.failed_step == -1,
               "M4_REG_F32_ALL_11_STEPS_ACQUIRED");

        /* Confirm F32 v1.0 firmware versions were parsed by amdgpu_gfx_cp_init_microcode. */
        EXPECT(nagi_phx_gfx_get_config(a, &cfg) == NAGI_PHX_OK &&
               cfg.pfp_fw_version == 0x00001101u &&
               cfg.me_fw_version == 0x00001102u &&
               cfg.mec_fw_version == 0x00001103u,
               "M4_REG_F32_FW_VERSIONS_V1_0");

        /* PSP load trace: F32 CP_PFP(2), CP_ME(1), CP_MEC(4) loaded in order before MES & RLC_G;
         * CP_MEC1_JT(5) strictly skipped on RLC autoload; ZERO RS64 CP fw types (87..97);
         * CP_MEC1 payload size == total_sz - jt_sz*4 (1024 - 256 = 768 B). */
        {
            int idx_pfp = -1, idx_me = -1, idx_mec = -1, idx_mes0 = -1, idx_rlc_g = -1;
            bool saw_mec1_jt_trace = false;
            bool saw_rs64_cp_trace = false;
            rc = nagi_phx_psp_get_load_trace(a, trace, 32u, &cnt, &autoload);
            for (uint32_t i = 0u; i < cnt; i++) {
                if (trace[i] == PSP_FW_CP_PFP) idx_pfp = (int)i;
                if (trace[i] == PSP_FW_CP_ME) idx_me = (int)i;
                if (trace[i] == PSP_FW_CP_MEC) idx_mec = (int)i;
                if (trace[i] == PSP_FW_CP_MEC_ME1) saw_mec1_jt_trace = true;
                if (trace[i] >= 87u && trace[i] <= 97u) saw_rs64_cp_trace = true;
                if (trace[i] == PSP_FW_CP_MES) idx_mes0 = (int)i;
                if (trace[i] == PSP_FW_RLC_G) idx_rlc_g = (int)i;
            }
            EXPECT(rc == NAGI_PHX_OK && autoload &&
                   idx_pfp >= 0 && idx_me > idx_pfp && idx_mec > idx_me &&
                   idx_mes0 > idx_mec && idx_rlc_g == (int)(cnt - 1u) &&
                   !saw_mec1_jt_trace && !h->psp_saw_mec1_jt && !saw_rs64_cp_trace &&
                   h->psp_fw_size_mec == 768u,
                   "M4_REG_F32_PSP_TRACE_PFP_ME_MEC_SKIP_MEC1_JT_NO_RS64");
        }

        /* F32 early_init sets GFX11_NUM_GFX_RINGS=2; queue_acquire must clamp num_gfx_rings=1
         * and num_compute_rings=1 to match queue_bitmap (strictly 1 KGQ + 1 KCQ mapped via MES). */
        {
            uint32_t add_gfx = 0u, add_compute = 0u;
            for (uint32_t i = 0u; i < h->mes_log_count; i++) {
                if (h->mes_log[i].opcode == MES_OP_ADD_QUEUE) {
                    if (h->mes_log[i].queue_type == 0u) add_gfx++;
                    else if (h->mes_log[i].queue_type == 1u) add_compute++;
                }
            }
            EXPECT(add_gfx == 1u && add_compute == 1u,
                   "M4_REG_F32_RING_COUNT_CLAMPED_1_GFX_1_COMPUTE");
        }

        /* Verify GFX & Compute IB submissions succeed cleanly on F32 CP path. */
        EXPECT(nagi_phx_queue_submit_ibs(a, NAGI_PHX_QUEUE_GFX, 1u, 0x800400000ULL, &ib, 1u, &seq_g) == NAGI_PHX_OK &&
               seq_g == 1u &&
               nagi_phx_queue_submit_ibs(a, NAGI_PHX_QUEUE_COMPUTE, 1u, 0x800400000ULL, &ib, 1u, &seq_c) == NAGI_PHX_OK &&
               seq_c == 1u,
               "M4_REG_F32_GFX_AND_COMPUTE_IB_SUBMIT_OK");

        {
            uint32_t log_before = h->mes_log_count;
            uint32_t rem_gfx = 0u, rem_compute = 0u;
            rc = nagi_phx_order_stop(a);
            for (uint32_t i = log_before; i < h->mes_log_count; i++) {
                if (h->mes_log[i].opcode == MES_OP_REMOVE_QUEUE) {
                    if (h->mes_log[i].queue_type == 0u) rem_gfx++;
                    else if (h->mes_log[i].queue_type == 1u) rem_compute++;
                }
            }
            EXPECT(rc == NAGI_PHX_OK && rem_gfx == 1u && rem_compute == 1u &&
                   nagi_phx_get_journal(a, &j) == NAGI_PHX_OK &&
                   check_reverse_disjoint_journal(&j) && j.unwind_failed_mask == 0u,
                   "M4_REG_F32_STOP_UNMAPS_1_GFX_1_COMPUTE_CLEAN");
        }

        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "M4_REG_F32_ZERO_HOST_LEAKS");
        free(h);
    }

    /* Negative control: F32 MEC header with jt_size == 0 must fail closed during start. */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;

        init_m5_host(h, &ops, 101u, 0u);
        h->use_f32_cp_fw = true;
        h->f32_mec_zero_jt = true;
        make_m5_inventory(&inv, 0u);

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK, "M4_REG_F32_BAD_JT_CREATE");
        EXPECT(nagi_phx_order_start(a) < 0, "M4_REG_F32_BAD_JT_ZERO_FAIL_CLOSED");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "M4_REG_F32_BAD_JT_ZERO_HOST_LEAKS");
        free(h);
    }

    /* ---- 8B: Step 10 sdma.trap_irq enable (amdgpu_irq_get) & disable (amdgpu_irq_put) ---- */
    {
        /* (i) Normal start -> stop RMW of regSDMA0_CNTL.TRAP_ENABLE + idempotent 2nd stop. */
        M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxAcquireJournal j;

        init_m5_host(h, &ops, 102u, 0u);
        h->regs[h->gc_base0 + REG_GC_SDMA0_CNTL] = 0x0000A500u; /* TRAP_ENABLE=0, upper bits non-zero */
        make_m5_inventory(&inv, 0u);

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK, "M4_REG_SDMA_IRQ_CREATE");
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK && h->trap_calls == 0u, "M4_REG_SDMA_IRQ_START_OK");
        EXPECT(h->sdma_cntl_enable_writes == 1u && h->sdma_cntl_disable_writes == 0u &&
               (h->sdma_cntl_last_val & 0x0000FFFFu) == 0x0000A501u &&
               h->regs[h->gc_base0 + REG_GC_SDMA0_CNTL] == 0x1000A501u,
               "M4_REG_SDMA_TRAP_IRQ_ENABLED_ON_START");

        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK && h->trap_calls == 0u, "M4_REG_SDMA_IRQ_STOP_OK");
        EXPECT(h->sdma_cntl_disable_writes == 1u &&
               h->sdma_cntl_last_val == 0x0000A500u &&
               h->regs[h->gc_base0 + REG_GC_SDMA0_CNTL] == 0x0000A500u &&
               nagi_phx_get_journal(a, &j) == NAGI_PHX_OK &&
               check_reverse_disjoint_journal(&j) && j.unwind_failed_mask == 0u,
               "M4_REG_SDMA_TRAP_IRQ_DISABLED_ON_STOP");

        /* Second stop must be idempotent and NOT emit another amdgpu_irq_put write. */
        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK && h->sdma_cntl_disable_writes == 1u,
               "M4_REG_SDMA_TRAP_IRQ_SECOND_STOP_NO_DUP_PUT");

        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "M4_REG_SDMA_IRQ_ZERO_HOST_LEAKS");
        free(h);
    }
    {
        /* (ii) Step 10 failure before amdgpu_irq_get (ring_test timeout): never enables/disables TRAP_ENABLE. */
        M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxAcquireJournal j;

        init_m5_host(h, &ops, 103u, 0u);
        h->regs[h->gc_base0 + REG_GC_SDMA0_CNTL] = 0x0000A500u;
        h->sdma_ring_test_timeout = true;
        make_m5_inventory(&inv, 0u);

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK, "M4_REG_SDMA_IRQ_PREFAIL_CREATE");
        EXPECT(nagi_phx_order_start(a) < 0 &&
               nagi_phx_get_journal(a, &j) == NAGI_PHX_OK &&
               j.failed_step == (int32_t)NAGI_PHX_STEP_SDMA &&
               check_reverse_disjoint_journal(&j) &&
               h->sdma_cntl_enable_writes == 0u && h->sdma_cntl_disable_writes == 0u &&
               h->regs[h->gc_base0 + REG_GC_SDMA0_CNTL] == 0x0000A500u,
               "M4_REG_SDMA_IRQ_UNTOUCHED_ON_HWINIT_FAIL");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "M4_REG_SDMA_IRQ_PREFAIL_ZERO_LEAKS");
        free(h);
    }
    {
        /* (iii) Step 10 allowlist trap on write #2 (amdgpu_irq_get writing TRAP_ENABLE=1) ->
         * unwind_enter allows amdgpu_irq_put + sdma hw_fini to restore regSDMA0_CNTL cleanly! */
        M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxAcquireJournal j;

        init_m5_host(h, &ops, 104u, 0u);
        h->regs[h->gc_base0 + REG_GC_SDMA0_CNTL] = 0x0000A500u;
        h->deny_sdma_cntl_write_at = 2u; /* Let hw_init write #1 pass; deny amdgpu_irq_get write #2 */
        make_m5_inventory(&inv, 0u);

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK, "M4_REG_SDMA_IRQ_TRAP_CREATE");
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_ERR_ALLOWLIST &&
               nagi_phx_get_journal(a, &j) == NAGI_PHX_OK &&
               j.failed_step == (int32_t)NAGI_PHX_STEP_SDMA &&
               j.unwind_failed_mask == 0u &&
               check_reverse_disjoint_journal(&j) &&
               h->sdma_cntl_writes == 3u &&
               h->regs[h->gc_base0 + REG_GC_SDMA0_CNTL] == 0x0000A500u,
               "M4_REG_SDMA_IRQ_TRAP_UNWINDS_STEP_SDMA");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "M4_REG_SDMA_IRQ_TRAP_ZERO_LEAKS");
        free(h);
    }
    {
        /* (iv) D3 hw_access_lost before order_stop: amdgpu_irq_put skipped (0 MMIO after lost access). */
        M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;

        init_m5_host(h, &ops, 105u, 0u);
        h->regs[h->gc_base0 + REG_GC_SDMA0_CNTL] = 0x0000A500u;
        make_m5_inventory(&inv, 0u);

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK, "M4_REG_SDMA_IRQ_D3_CREATE");
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK && h->sdma_cntl_enable_writes == 1u,
               "M4_REG_SDMA_IRQ_D3_START");
        EXPECT(nagi_phx_gfx_set_power_state(a, NAGI_PHX_GFX_POWER_D3) == NAGI_PHX_OK,
               "M4_REG_SDMA_IRQ_D3_LOST_ACCESS");
        EXPECT(nagi_phx_order_stop(a) < 0 && h->sdma_cntl_disable_writes == 0u,
               "M4_REG_SDMA_IRQ_D3_SKIPS_PUT_MMIO");
        EXPECT(nagi_phx_confirm_gpu_halt(a) == NAGI_PHX_OK, "M4_REG_SDMA_IRQ_D3_HALT");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "M4_REG_SDMA_IRQ_D3_ZERO_LEAKS");
        free(h);
    }

    /* ---- 8C & 8D: DPC bounded rptr wait (<= 50 us) + SDMA emit_mem_sync (GCR_REQ) packet verification ---- */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxIbDesc ibs[2];
        NagiPhxSdmaCopyBoundary b;
        NagiPhxIrqDrainStats dst;
        uint64_t ring_size = 0ULL;
        uint8_t *ring_cpu = NULL;
        uint8_t *rptr_cpu = NULL;
        uint64_t rptr0 = 0ULL, wptr0 = 0ULL, rptr1 = 0ULL, wptr1 = 0ULL;
        uint64_t rptr2 = 0ULL, wptr2 = 0ULL, rptr3 = 0ULL, wptr3 = 0ULL;
        uint32_t comp = 0u, sub = 0u, seq1 = 0u, seq2 = 0u, seq3 = 0u;
        uint32_t stalls_before = 0u;
        int rc;

        ibs[0].gpu_mc_addr = 0x000000F409000000ULL;
        ibs[0].length_dw = 16u;
        ibs[0].flags = 0u;
        ibs[1].gpu_mc_addr = 0x000000F409001000ULL;
        ibs[1].length_dw = 16u;
        ibs[1].flags = 0u;

        init_m5_host(h, &ops, 106u, 0u);
        make_m5_inventory(&inv, 0u);

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK, "M4_REG_SDMA_DPC_CREATE");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK && h->trap_calls == 0u, "M4_REG_SDMA_DPC_START");

        ring_cpu = find_dma_bo_by_mc(h, h->sdma_ring_mc, &ring_size);
        rptr_cpu = dma_mc_to_cpu(h, h->sdma_rptr_mc, 8u);
        EXPECT(ring_cpu != NULL && ring_size >= 4096ULL && rptr_cpu != NULL,
               "M4_REG_SDMA_RING_AND_RPTR_WB_LOCATED");

        /* Align initial rptr_cpu with wptr after sdma_v6_0_ring_test_ring so ring is drained. */
        EXPECT(nagi_phx_sdma_read_ring_ptrs(a, &rptr0, &wptr0) == NAGI_PHX_OK && wptr0 > 0ULL,
               "M4_REG_SDMA_READ_INIT_PTRS");
        {
            uint64_t byte_off = wptr0 << 2;
            wr32_le(rptr_cpu, (uint32_t)(byte_off & 0xFFFFFFFFULL));
            wr32_le(rptr_cpu + 4u, (uint32_t)(byte_off >> 32));
        }
        EXPECT(nagi_phx_sdma_read_ring_ptrs(a, &rptr0, &wptr0) == NAGI_PHX_OK && rptr0 == wptr0,
               "M4_REG_SDMA_INIT_RPTR_SYNCED");

        /* (8D-1) Verify SDMA emit_mem_sync (SDMA_OP_GCR_REQ) before AND after IBs (2 IBs + VM flush). */
        EXPECT(nagi_phx_queue_read_fence(a, NAGI_PHX_QUEUE_SDMA, &comp, &sub) == NAGI_PHX_OK,
               "M4_REG_SDMA_READ_INIT_FENCE");
        memset(&b, 0, sizeof(b));
        b.rptr = rptr0;
        b.wptr = wptr0;
        b.wb_val = comp;
        b.expected_wb_val = sub + 1u;
        b.min_iv_timestamp = 0ULL;
        EXPECT(nagi_phx_sdma_arm_copy_boundary(a, &b) == NAGI_PHX_OK, "M4_REG_SDMA_ARM_BOUNDARY_1");

        rc = nagi_phx_queue_submit_ibs(a, NAGI_PHX_QUEUE_SDMA, 5u, 0x800400000ULL, ibs, 2u, &seq1);
        EXPECT(rc == NAGI_PHX_OK && seq1 == b.expected_wb_val, "M4_REG_SDMA_SUBMIT_2_IBS");
        EXPECT(nagi_phx_sdma_read_ring_ptrs(a, &rptr1, &wptr1) == NAGI_PHX_OK &&
               rptr1 == rptr0 && wptr1 > wptr0,
               "M4_REG_SDMA_WPTR_ADVANCED_RPTR_LAGGING");

        /* Walk emitted SDMA6 packet stream [wptr0, wptr1) and verify exact GCR_REQ bracketing! */
        {
            uint32_t dw_mask = (uint32_t)(ring_size / 4ULL) - 1u;
            uint64_t d = wptr0;
            uint32_t gcr_count = 0u, gcr_payload_ok = 0u;
            uint32_t ib_seen = 0u, ib_vmid_ok = 0u;
            int64_t vm_inv_pos = -1, gcr_pos[4] = { -1, -1, -1, -1 };
            int64_t ib_first_pos = -1, ib_last_pos = -1, fence_pos = -1, trap_pos = -1;
            bool unknown_op = false;

            while (d < wptr1) {
                uint32_t dw0 = rd32_le(ring_cpu + (size_t)(d & dw_mask) * 4u);
                uint32_t op = dw0 & 0xFFu;
                uint32_t sub_op = (dw0 >> 8) & 0xFFu;
                if (op == SDMA6_OP_NOP) {
                    d += 1ULL + (uint64_t)((dw0 >> 16) & 0x3FFFu);
                } else if (op == SDMA6_OP_SRBM_WRITE) {
                    d += 3ULL;
                } else if (op == SDMA6_OP_POLL_REGMEM) {
                    if (sub_op == SDMA6_SUBOP_VM_INVALIDATION) {
                        if (vm_inv_pos < 0) vm_inv_pos = (int64_t)d;
                        d += 4ULL;
                    } else {
                        d += 6ULL;
                    }
                } else if (op == SDMA6_OP_GCR_REQ) {
                    uint32_t dw1 = rd32_le(ring_cpu + (size_t)((d + 1ULL) & dw_mask) * 4u);
                    uint32_t dw2 = rd32_le(ring_cpu + (size_t)((d + 2ULL) & dw_mask) * 4u);
                    uint32_t dw3 = rd32_le(ring_cpu + (size_t)((d + 3ULL) & dw_mask) * 4u);
                    uint32_t dw4 = rd32_le(ring_cpu + (size_t)((d + 4ULL) & dw_mask) * 4u);
                    if (gcr_count < 4u) gcr_pos[gcr_count] = (int64_t)d;
                    gcr_count++;
                    if (dw0 == SDMA6_OP_GCR_REQ && dw1 == 0u &&
                        dw2 == (SDMA6_GCR_CNTL_EXPECTED << 16) && dw3 == 0u && dw4 == 0u) {
                        gcr_payload_ok++;
                    }
                    d += 5ULL;
                } else if (op == SDMA6_OP_INDIRECT) {
                    if (ib_first_pos < 0) ib_first_pos = (int64_t)d;
                    ib_last_pos = (int64_t)d;
                    ib_seen++;
                    if (((dw0 >> 16) & 0xFu) == 5u) ib_vmid_ok++;
                    d += 6ULL;
                } else if (op == SDMA6_OP_FENCE) {
                    fence_pos = (int64_t)d;
                    d += 4ULL;
                } else if (op == SDMA6_OP_TRAP) {
                    trap_pos = (int64_t)d;
                    d += 2ULL;
                } else {
                    unknown_op = true;
                    break;
                }
            }
            EXPECT(!unknown_op && d == wptr1 &&
                   gcr_count == 2u && gcr_payload_ok == 2u &&
                   ib_seen == 2u && ib_vmid_ok == 2u &&
                   vm_inv_pos >= 0 && gcr_pos[0] > vm_inv_pos &&
                   ib_first_pos > gcr_pos[0] && gcr_pos[1] > ib_last_pos &&
                   fence_pos > gcr_pos[1] && trap_pos > fence_pos,
                   "M4_REG_SDMA_EMIT_MEM_SYNC_PRE_AND_POST_IB_WITH_VM_FLUSH");
        }

        /* (8C-1) Positive: SDMA_TRAP arrives with fence_wb == expected_wb_val while rptr lags
         * and advances after 7 stall_us(1) ticks (<= 50 us) -> DPC waits exact 7 ticks & records trap! */
        EXPECT(nagi_phx_check_m5_runtime(a, "signal_queue_fence", NAGI_PHX_QUEUE_SDMA, seq1, NULL) == NAGI_PHX_OK,
               "M4_REG_SDMA_DPC_SIGNAL_FENCE_1");
        EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_GFX, NAGI_PHX_IRQSRC_SDMA_TRAP, NULL) == NAGI_PHX_OK,
               "M4_REG_SDMA_DPC_INJECT_TRAP_1");
        h->sdma_rptr_delay_armed = true;
        h->sdma_rptr_delay_stalls = 7u;
        h->sdma_rptr_target_dw = wptr1;
        stalls_before = h->stall_calls;
        h->irql = NAGI_PHX_IRQL_DISPATCH;
        rc = nagi_phx_irq_drain_dpc(a, 16u, &dst);
        h->irql = NAGI_PHX_IRQL_PASSIVE;
        EXPECT(rc == NAGI_PHX_OK && h->trap_calls == 0u &&
               (h->stall_calls - stalls_before) == 7u &&
               dst.sdma_trap_count == 1u && dst.sdma_trap_recorded == 1u && dst.sdma_trap_rejected == 0u &&
               dst.last_sdma_trap_gen == (b.out_armed_gen + 1ULL),
               "M4_REG_SDMA_DPC_RPTR_WAIT_7_TICKS_RECORDED");
        EXPECT(nagi_phx_sdma_read_ring_ptrs(a, &rptr1, &wptr1) == NAGI_PHX_OK && rptr1 == wptr1 &&
               nagi_phx_sdma_verify_copy_proof(a, seq1, rptr1, wptr1, dst.last_sdma_trap_gen) == NAGI_PHX_OK,
               "M4_REG_SDMA_DPC_COPY_PROOF_VERIFIED_AFTER_LAG");

        /* (8C-2 & 8D-2) Bounded <= 50 us wait when rptr NEVER advances + 1-IB emit_mem_sync without VM flush! */
        memset(&b, 0, sizeof(b));
        b.rptr = rptr1;
        b.wptr = wptr1;
        b.wb_val = seq1;
        b.expected_wb_val = seq1 + 1u;
        b.min_iv_timestamp = dst.last_sdma_trap_ts;
        EXPECT(nagi_phx_sdma_arm_copy_boundary(a, &b) == NAGI_PHX_OK, "M4_REG_SDMA_ARM_BOUNDARY_2");

        rc = nagi_phx_queue_submit_ibs(a, NAGI_PHX_QUEUE_SDMA, 3u, 0ULL, ibs, 1u, &seq2);
        EXPECT(rc == NAGI_PHX_OK && seq2 == b.expected_wb_val, "M4_REG_SDMA_SUBMIT_1_IB_NO_VM");
        EXPECT(nagi_phx_sdma_read_ring_ptrs(a, &rptr2, &wptr2) == NAGI_PHX_OK &&
               rptr2 == rptr1 && wptr2 > wptr1,
               "M4_REG_SDMA_WPTR2_ADVANCED");
        {
            uint32_t dw_mask = (uint32_t)(ring_size / 4ULL) - 1u;
            uint64_t d = wptr1;
            uint32_t gcr_count = 0u, ib_seen = 0u;
            int64_t gcr_pos[4] = { -1, -1, -1, -1 }, ib_pos = -1, fence_pos = -1;
            bool unknown_op = false;
            while (d < wptr2) {
                uint32_t dw0 = rd32_le(ring_cpu + (size_t)(d & dw_mask) * 4u);
                uint32_t op = dw0 & 0xFFu;
                if (op == SDMA6_OP_NOP) {
                    d += 1ULL + (uint64_t)((dw0 >> 16) & 0x3FFFu);
                } else if (op == SDMA6_OP_POLL_REGMEM) {
                    d += 6ULL;
                } else if (op == SDMA6_OP_GCR_REQ) {
                    if (gcr_count < 4u) gcr_pos[gcr_count] = (int64_t)d;
                    gcr_count++;
                    d += 5ULL;
                } else if (op == SDMA6_OP_INDIRECT) {
                    ib_pos = (int64_t)d;
                    ib_seen++;
                    d += 6ULL;
                } else if (op == SDMA6_OP_FENCE) {
                    fence_pos = (int64_t)d;
                    d += 4ULL;
                } else if (op == SDMA6_OP_TRAP) {
                    d += 2ULL;
                } else {
                    unknown_op = true;
                    break;
                }
            }
            EXPECT(!unknown_op && d == wptr2 && gcr_count == 2u && ib_seen == 1u &&
                   gcr_pos[0] >= 0 && ib_pos > gcr_pos[0] && gcr_pos[1] > ib_pos && fence_pos > gcr_pos[1],
                   "M4_REG_SDMA_EMIT_MEM_SYNC_1_IB_NO_VM_FLUSH");
        }

        EXPECT(nagi_phx_check_m5_runtime(a, "signal_queue_fence", NAGI_PHX_QUEUE_SDMA, seq2, NULL) == NAGI_PHX_OK,
               "M4_REG_SDMA_DPC_SIGNAL_FENCE_2");
        /* Inject TWO SDMA_TRAP entries in one DPC drain to verify single per-DPC <= 50 us cap! */
        EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_GFX, NAGI_PHX_IRQSRC_SDMA_TRAP, NULL) == NAGI_PHX_OK &&
               nagi_phx_check_m5_runtime(a, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_GFX, NAGI_PHX_IRQSRC_SDMA_TRAP, NULL) == NAGI_PHX_OK,
               "M4_REG_SDMA_DPC_INJECT_TRAP_2");
        h->sdma_rptr_delay_armed = false; /* rptr stays stuck at armed_rptr! */
        stalls_before = h->stall_calls;
        h->irql = NAGI_PHX_IRQL_DISPATCH;
        rc = nagi_phx_irq_drain_dpc(a, 16u, &dst);
        h->irql = NAGI_PHX_IRQL_PASSIVE;
        EXPECT(rc == NAGI_PHX_OK && h->trap_calls == 0u &&
               (h->stall_calls - stalls_before) == 50u &&
               dst.sdma_trap_count == 2u && dst.sdma_trap_recorded == 0u && dst.sdma_trap_rejected == 2u,
               "M4_REG_SDMA_DPC_RPTR_WAIT_BOUNDED_50US_PER_DPC_FAIL_CLOSED");
        EXPECT(nagi_phx_sdma_reset_copy_boundary(a) == NAGI_PHX_OK, "M4_REG_SDMA_RESET_BOUNDARY_2");
        {
            uint64_t byte_off = wptr2 << 2;
            wr32_le(rptr_cpu, (uint32_t)(byte_off & 0xFFFFFFFFULL));
            wr32_le(rptr_cpu + 4u, (uint32_t)(byte_off >> 32));
        }

        /* (8C-3) Negative: fence_wb != expected_wb_val -> DPC does NOT stall (0 ticks) and rejects trap! */
        EXPECT(nagi_phx_sdma_read_ring_ptrs(a, &rptr2, &wptr2) == NAGI_PHX_OK && rptr2 == wptr2,
               "M4_REG_SDMA_SYNC_BEFORE_3");
        memset(&b, 0, sizeof(b));
        b.rptr = rptr2;
        b.wptr = wptr2;
        b.wb_val = seq2;
        b.expected_wb_val = seq2 + 1u;
        b.min_iv_timestamp = 0ULL;
        EXPECT(nagi_phx_sdma_arm_copy_boundary(a, &b) == NAGI_PHX_OK, "M4_REG_SDMA_ARM_BOUNDARY_3");
        EXPECT(nagi_phx_queue_submit_ibs(a, NAGI_PHX_QUEUE_SDMA, 3u, 0ULL, ibs, 1u, &seq3) == NAGI_PHX_OK &&
               seq3 == b.expected_wb_val,
               "M4_REG_SDMA_SUBMIT_3");
        EXPECT(nagi_phx_sdma_read_ring_ptrs(a, &rptr3, &wptr3) == NAGI_PHX_OK && wptr3 > wptr2,
               "M4_REG_SDMA_WPTR3_ADVANCED");
        /* Do NOT signal fence WB (remains seq2 != seq3); inject trap while rptr lags. */
        EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_GFX, NAGI_PHX_IRQSRC_SDMA_TRAP, NULL) == NAGI_PHX_OK,
               "M4_REG_SDMA_DPC_INJECT_TRAP_3");
        stalls_before = h->stall_calls;
        h->irql = NAGI_PHX_IRQL_DISPATCH;
        rc = nagi_phx_irq_drain_dpc(a, 16u, &dst);
        h->irql = NAGI_PHX_IRQL_PASSIVE;
        EXPECT(rc == NAGI_PHX_OK && h->trap_calls == 0u &&
               (h->stall_calls - stalls_before) == 0u &&
               dst.sdma_trap_count == 1u && dst.sdma_trap_recorded == 0u && dst.sdma_trap_rejected == 1u,
               "M4_REG_SDMA_DPC_NO_STALL_WHEN_FENCE_WB_MISMATCH");
        EXPECT(nagi_phx_sdma_reset_copy_boundary(a) == NAGI_PHX_OK, "M4_REG_SDMA_RESET_BOUNDARY_3");

        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK, "M4_REG_SDMA_DPC_STOP");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "M4_REG_SDMA_DPC_ZERO_HOST_LEAKS");
        free(h);
    }
}

/* ---- Test 9: m5r7 Phoenix GFX 11.0.1 Silicon Fixes ----
 * 1. emit_mem_sync (PACKET3_ACQUIRE_MEM) + emit_frame_cntl (PACKET3_FRAME_CONTROL start/end) on GFX KGQ,
 *    and emit_mem_sync (with zero FRAME_CONTROL/CNTX_CNTL) on COMPUTE KCQ.
 * 2. amdgpu_ring_reset_helper_end zeroes 64-bit wptr_cpu_addr + rptr_cpu_addr + ring->wptr.
 * 3. DIRQL-safe nagi_phx_queue_read_diag (0 GC MMIO) across GFX, COMPUTE, SDMA + negative controls.
 * 4. DIRQL-safe nagi_phx_gfx_get_fw_features (0 GC MMIO) for RS64 and F32 firmware + negative controls.
 */
static void test_m5r7_silicon_fixes(void)
{
    M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
    NagiPhxHostOps ops;
    NagiPhxInventory inv;
    NagiPhxAdapter *a = NULL;
    NagiPhxQueueDiag diag;
    NagiPhxIbDesc ibs[16];
    uint32_t seq_g = 0u, seq_c = 0u, seq_s = 0u;
    uint32_t pfp_f = 0u, me_f = 0u, mec_f = 0u;
    uint32_t gc_before = 0u;
    int rc;

    for (uint32_t i = 0u; i < 16u; i++) {
        ibs[i].gpu_mc_addr = 0x000000F40A000000ULL + (uint64_t)i * 0x1000ULL;
        ibs[i].length_dw = 16u;
        ibs[i].flags = 0u;
    }

    init_m5_host(h, &ops, 120u, 0u);
    make_m5_inventory(&inv, 0u);

    /* Negative controls before adapter creation / start. */
    EXPECT(nagi_phx_queue_read_diag(NULL, NAGI_PHX_QUEUE_GFX, &diag) == NAGI_PHX_ERR_INVALID,
           "M5R7_NEG_DIAG_NULL_ADAPTER");
    EXPECT(nagi_phx_gfx_get_fw_features(NULL, &pfp_f, &me_f, &mec_f) == NAGI_PHX_ERR_INVALID,
           "M5R7_NEG_FW_FEAT_NULL_ADAPTER");

    EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL, "M5R7_CREATE");
    EXPECT(nagi_phx_queue_read_diag(a, NAGI_PHX_QUEUE_GFX, NULL) == NAGI_PHX_ERR_INVALID &&
           nagi_phx_queue_read_diag(a, 99u, &diag) == NAGI_PHX_ERR_INVALID &&
           nagi_phx_queue_read_diag(a, NAGI_PHX_QUEUE_GFX, &diag) == NAGI_PHX_ERR_NOT_READY,
           "M5R7_NEG_DIAG_INVALID_AND_UNSTARTED");

    h->self_adapter = a;
    EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK && h->trap_calls == 0u, "M5R7_START_RS64");

    /* 1A. GFX KGQ submission (2 IBs + 16 IBs): verify PACKET3_ACQUIRE_MEM (0x58, GCR_CNTL=0xC3B1)
     *     and PACKET3_FRAME_CONTROL (0x90) start (0) before IBs & end (1<<28) after IBs! */
    for (uint32_t pass = 0u; pass < 2u; pass++) {
        uint32_t n_ibs = (pass == 0u) ? 2u : 16u;
        uint32_t w0 = 0u, w1 = 0u;
        int idx_cntx = -1, idx_acq = -1, idx_fc_start = -1, idx_fc_end = -1;
        int idx_ib_first = -1, idx_ib_last = -1, idx_rel = -1;
        uint32_t acq_cnt = 0u, acq_gcr_ok = 0u, fc_start_cnt = 0u, fc_end_cnt = 0u, ib_cnt = 0u;

        (void)nagi_phx_check_m5_runtime(a, "get_gfx_ring_wptr", 0u, 0u, &w0);
        rc = nagi_phx_queue_submit_ibs(a, NAGI_PHX_QUEUE_GFX, 1u, 0x800400000ULL, ibs, n_ibs, &seq_g);
        EXPECT(rc == NAGI_PHX_OK && seq_g >= 1u,
               pass == 0u ? "M5R7_GFX_SUBMIT_2_IBS_OK" : "M5R7_GFX_SUBMIT_16_IBS_OK");
        (void)nagi_phx_check_m5_runtime(a, "get_gfx_ring_wptr", 0u, 0u, &w1);
        for (uint32_t d = w0; d < w1; d++) {
            uint32_t dw = 0u;
            (void)nagi_phx_check_m5_runtime(a, "inspect_gfx_ring_dwords", d, 0u, &dw);
            if ((dw >> 30) == 3u) {
                uint32_t op = (dw >> 8) & 0xFFu;
                if (op == PM4_CONTEXT_CONTROL && idx_cntx < 0) {
                    idx_cntx = (int)d;
                } else if (op == PM4_ACQUIRE_MEM) {
                    uint32_t gcr = 0u;
                    (void)nagi_phx_check_m5_runtime(a, "inspect_gfx_ring_dwords", d + 7u, 0u, &gcr);
                    if (idx_acq < 0) idx_acq = (int)d;
                    acq_cnt++;
                    if (gcr == GFX11_GCR_CNTL_EXPECTED) acq_gcr_ok++;
                } else if (op == PM4_FRAME_CONTROL) {
                    uint32_t arg = 0u;
                    (void)nagi_phx_check_m5_runtime(a, "inspect_gfx_ring_dwords", d + 1u, 0u, &arg);
                    if (arg == 0u) {
                        if (idx_fc_start < 0) idx_fc_start = (int)d;
                        fc_start_cnt++;
                    } else if (arg == (1u << 28)) {
                        idx_fc_end = (int)d;
                        fc_end_cnt++;
                    }
                } else if (op == PM4_INDIRECT_BUFFER) {
                    if (idx_ib_first < 0) idx_ib_first = (int)d;
                    idx_ib_last = (int)d;
                    ib_cnt++;
                } else if (op == PM4_RELEASE_MEM && idx_rel < 0) {
                    idx_rel = (int)d;
                }
            }
        }
        EXPECT(acq_cnt == 1u && acq_gcr_ok == 1u &&
               fc_start_cnt == 1u && fc_end_cnt == 1u && ib_cnt == n_ibs &&
               idx_acq >= 0 && idx_acq < idx_cntx &&
               idx_fc_start > idx_cntx && idx_ib_first > idx_fc_start &&
               idx_fc_end > idx_ib_last && idx_rel > idx_fc_end,
               pass == 0u ? "M5R7_GFX_2IB_ACQUIRE_MEM_AND_FRAME_CNTL_ORDER"
                          : "M5R7_GFX_16IB_ACQUIRE_MEM_AND_FRAME_CNTL_ORDER");
    }

    /* 1B. COMPUTE KCQ submission (4 IBs): verify PACKET3_ACQUIRE_MEM (0x58, GCR_CNTL=0xC3B1) before IBs
     *     and ZERO PACKET3_FRAME_CONTROL / ZERO PACKET3_CONTEXT_CONTROL! */
    {
        uint32_t cw0 = 0u, cw1 = 0u;
        int idx_acq = -1, idx_ib_first = -1, idx_rel = -1;
        uint32_t acq_cnt = 0u, acq_gcr_ok = 0u, fc_cnt = 0u, cntx_cnt = 0u, ib_cnt = 0u;

        (void)nagi_phx_check_m5_runtime(a, "get_compute_ring_wptr", 0u, 0u, &cw0);
        rc = nagi_phx_queue_submit_ibs(a, NAGI_PHX_QUEUE_COMPUTE, 4u, 0x800400000ULL, ibs, 4u, &seq_c);
        EXPECT(rc == NAGI_PHX_OK && seq_c >= 1u, "M5R7_COMPUTE_SUBMIT_4_IBS_OK");
        (void)nagi_phx_check_m5_runtime(a, "get_compute_ring_wptr", 0u, 0u, &cw1);
        for (uint32_t d = cw0; d < cw1; d++) {
            uint32_t dw = 0u;
            (void)nagi_phx_check_m5_runtime(a, "inspect_compute_ring_dwords", d, 0u, &dw);
            if ((dw >> 30) == 3u) {
                uint32_t op = (dw >> 8) & 0xFFu;
                if (op == PM4_ACQUIRE_MEM) {
                    uint32_t gcr = 0u;
                    (void)nagi_phx_check_m5_runtime(a, "inspect_compute_ring_dwords", d + 7u, 0u, &gcr);
                    if (idx_acq < 0) idx_acq = (int)d;
                    acq_cnt++;
                    if (gcr == GFX11_GCR_CNTL_EXPECTED) acq_gcr_ok++;
                } else if (op == PM4_FRAME_CONTROL) {
                    fc_cnt++;
                } else if (op == PM4_CONTEXT_CONTROL) {
                    cntx_cnt++;
                } else if (op == PM4_INDIRECT_BUFFER) {
                    if (idx_ib_first < 0) idx_ib_first = (int)d;
                    ib_cnt++;
                } else if (op == PM4_RELEASE_MEM && idx_rel < 0) {
                    idx_rel = (int)d;
                }
            }
        }
        EXPECT(acq_cnt == 1u && acq_gcr_ok == 1u && fc_cnt == 0u && cntx_cnt == 0u &&
               ib_cnt == 4u && idx_acq >= 0 && idx_ib_first > idx_acq && idx_rel > idx_ib_first,
               "M5R7_COMPUTE_ACQUIRE_MEM_BEFORE_IBS_ZERO_FRAME_CNTL");
    }

    /* 2. amdgpu_ring_reset_helper_end zeroes 64-bit wptr_cpu_addr + rptr_cpu_addr + ring->wptr on GFX, COMPUTE & SDMA. */
    EXPECT(nagi_phx_check_m5_runtime(a, "test_ring_reset_zeros_wptr_wb", NAGI_PHX_QUEUE_GFX, 0u, NULL) == NAGI_PHX_OK &&
           nagi_phx_check_m5_runtime(a, "test_ring_reset_zeros_wptr_wb", NAGI_PHX_QUEUE_COMPUTE, 0u, NULL) == NAGI_PHX_OK &&
           nagi_phx_check_m5_runtime(a, "test_ring_reset_zeros_wptr_wb", NAGI_PHX_QUEUE_SDMA, 0u, NULL) == NAGI_PHX_OK,
           "M5R7_RING_RESET_HELPER_END_ZEROES_64BIT_WPTR_WB");

    /* 3. DIRQL-safe nagi_phx_queue_read_diag (0 GC MMIO!) across GFX, COMPUTE, and SDMA. */
    {
        NagiPhxIrqDrainStats dst;
        uint32_t expected_gfx_wptr = 0u;
        EXPECT(nagi_phx_queue_submit_ibs(a, NAGI_PHX_QUEUE_SDMA, 5u, 0ULL, ibs, 1u, &seq_s) == NAGI_PHX_OK,
               "M5R7_SDMA_SUBMIT_FOR_DIAG");
        EXPECT(nagi_phx_check_m5_runtime(a, "signal_queue_fence", NAGI_PHX_QUEUE_GFX, seq_g, NULL) == NAGI_PHX_OK &&
               nagi_phx_check_m5_runtime(a, "set_ring_rptr_wb", NAGI_PHX_QUEUE_GFX, 0x120u, NULL) == NAGI_PHX_OK &&
               nagi_phx_check_m5_runtime(a, "set_ring_rptr_wb", NAGI_PHX_QUEUE_SDMA, 0x34u, NULL) == NAGI_PHX_OK &&
               nagi_phx_check_m5_runtime(a, "get_gfx_ring_wptr", 0u, 0u, &expected_gfx_wptr) == NAGI_PHX_OK,
               "M5R7_SEED_DIAG_STATE");

        /* Inject 1 GFX EOP + 1 CP BAD_OP + 1 GFXHUB VM fault, drain DPC, then inject 1 unread IV so ih_wptr != ih_rptr. */
        h->defer_works = true;
        EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_GRBM_CP, NAGI_PHX_IRQSRC_CP_EOP, NULL) == NAGI_PHX_OK &&
               nagi_phx_check_m5_runtime(a, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_GRBM_CP, NAGI_PHX_IRQSRC_CP_BAD_OP, NULL) == NAGI_PHX_OK &&
               nagi_phx_check_m5_runtime(a, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_GFX, NAGI_PHX_IRQSRC_VM_FAULT, NULL) == NAGI_PHX_OK,
               "M5R7_INJECT_DIAG_IVS");
        h->irql = NAGI_PHX_IRQL_DISPATCH;
        EXPECT(nagi_phx_irq_drain_dpc(a, 16u, &dst) == NAGI_PHX_OK, "M5R7_DRAIN_DIAG_IVS");
        h->irql = NAGI_PHX_IRQL_PASSIVE;
        m5_run_pending_works(h);
        h->defer_works = false;
        EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv", NAGI_PHX_IH_CLIENTID_GRBM_CP, NAGI_PHX_IRQSRC_CP_EOP, NULL) == NAGI_PHX_OK,
               "M5R7_INJECT_UNREAD_IV");

        gc_before = h->gc_mmio_accesses;
        h->irql = NAGI_PHX_IRQL_DIRQL;
        rc = nagi_phx_queue_read_diag(a, NAGI_PHX_QUEUE_GFX, &diag);
        h->irql = NAGI_PHX_IRQL_PASSIVE;
        EXPECT(rc == NAGI_PHX_OK && h->gc_mmio_accesses == gc_before && h->trap_calls == 0u &&
               diag.rptr == 0x120ULL &&
               diag.wptr == (uint64_t)expected_gfx_wptr &&
               diag.completed_seq == seq_g &&
               diag.submitted_seq == seq_g &&
               diag.eop_irq_count == 1u &&
               diag.cp_fault_count == 1u &&
               diag.vm_fault_count == 1u &&
               diag.ih_rptr == 96u &&
               diag.ih_wptr == 128u &&
               diag.reserved == 0u,
               "M5R7_DIRQL_QUEUE_READ_DIAG_GFX_EXACT_ZERO_GC_MMIO");

        /* SDMA 64-bit rptr (byte offset >> 2 = dword offset 0x34). */
        gc_before = h->gc_mmio_accesses;
        h->irql = NAGI_PHX_IRQL_DIRQL;
        rc = nagi_phx_queue_read_diag(a, NAGI_PHX_QUEUE_SDMA, &diag);
        h->irql = NAGI_PHX_IRQL_PASSIVE;
        EXPECT(rc == NAGI_PHX_OK && h->gc_mmio_accesses == gc_before &&
               diag.rptr == 0x34ULL && diag.submitted_seq == seq_s && diag.wptr > 0ULL,
               "M5R7_DIRQL_QUEUE_READ_DIAG_SDMA_64BIT_RPTR");
    }

    /* 4. DIRQL-safe nagi_phx_gfx_get_fw_features (RS64 -> 2, 2, 2; partial NULL out pointers; 0 GC MMIO). */
    gc_before = h->gc_mmio_accesses;
    h->irql = NAGI_PHX_IRQL_DIRQL;
    rc = nagi_phx_gfx_get_fw_features(a, &pfp_f, &me_f, &mec_f);
    h->irql = NAGI_PHX_IRQL_PASSIVE;
    EXPECT(rc == NAGI_PHX_OK && h->gc_mmio_accesses == gc_before && h->trap_calls == 0u &&
           pfp_f == 2u && me_f == 2u && mec_f == 2u,
           "M5R7_DIRQL_FW_FEATURES_RS64_EXACT_ZERO_GC_MMIO");
    {
        uint32_t only_me = 0u;
        EXPECT(nagi_phx_gfx_get_fw_features(a, NULL, &only_me, NULL) == NAGI_PHX_OK && only_me == 2u &&
               nagi_phx_gfx_get_fw_features(a, NULL, NULL, NULL) == NAGI_PHX_OK,
               "M5R7_FW_FEATURES_PARTIAL_NULL_PTRS");
    }

    EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK, "M5R7_STOP_RS64");
    nagi_phx_adapter_destroy(a);
    EXPECT(host_has_zero_leaks(h), "M5R7_RS64_ZERO_HOST_LEAKS");
    free(h);

    /* 4B. Verify nagi_phx_gfx_get_fw_features on F32 v1.0 CP firmware (pfp=1, me=1, mec=1). */
    {
        M5Host *hf = (M5Host *)calloc(1u, sizeof(M5Host));
        NagiPhxHostOps opsf;
        NagiPhxInventory invf;
        NagiPhxAdapter *af = NULL;
        uint32_t fp = 0u, fm = 0u, fc = 0u;

        init_m5_host(hf, &opsf, 121u, 0u);
        hf->use_f32_cp_fw = true;
        make_m5_inventory(&invf, 0u);
        EXPECT(nagi_phx_adapter_create(&invf, &opsf, &af) == NAGI_PHX_OK, "M5R7_F32_CREATE");
        EXPECT(nagi_phx_order_start(af) == NAGI_PHX_OK, "M5R7_F32_START");
        hf->irql = NAGI_PHX_IRQL_DIRQL;
        rc = nagi_phx_gfx_get_fw_features(af, &fp, &fm, &fc);
        hf->irql = NAGI_PHX_IRQL_PASSIVE;
        EXPECT(rc == NAGI_PHX_OK && fp == 1u && fm == 1u && fc == 1u,
               "M5R7_DIRQL_FW_FEATURES_F32_EXACT");
        EXPECT(nagi_phx_order_stop(af) == NAGI_PHX_OK, "M5R7_F32_STOP");
        nagi_phx_adapter_destroy(af);
        EXPECT(host_has_zero_leaks(hf), "M5R7_F32_ZERO_HOST_LEAKS");
        free(hf);
    }

    /* 5. Full TDR lifecycle regression on one adapter (C1 + C2):
     *    order_start -> order_mode2_reset -> order_stop (0 GC MMIO, 0 unwind_failed_mask,
     *    same_boot_rebind_forbidden == false, trapped == false) -> confirm_gpu_halt ->
     *    second order_start (MES SET_HW_RSRC + ADD_QUEUE actually run again!) ->
     *    submit GFX IB -> order_stop -> destroy -> 0 host BO/mem/fw leaks! */
    {
        M5Host *ht = (M5Host *)calloc(1u, sizeof(M5Host));
        NagiPhxHostOps opst;
        NagiPhxInventory invt;
        NagiPhxAdapter *at = NULL;
        NagiPhxAcquireJournal jt;
        NagiPhxStatus stt;
        NagiPhxIbDesc ibt = { 0x000000F40B000000ULL, 16u, 0u };
        uint32_t seq1 = 0u, seq2 = 0u;
        uint32_t gc_before_stop = 0u, mes_before_stop = 0u, sdma_cntl_before_stop = 0u;
        uint32_t mes_before_restart = 0u;
        uint32_t set_hw_rsrc_cnt = 0u, add_gfx_cnt = 0u, add_compute_cnt = 0u;

        init_m5_host(ht, &opst, 122u, 0u);
        make_m5_inventory(&invt, 0u);

        EXPECT(nagi_phx_adapter_create(&invt, &opst, &at) == NAGI_PHX_OK && at != NULL,
               "M5R7_TDR_CREATE");
        ht->self_adapter = at;

        EXPECT(nagi_phx_order_start(at) == NAGI_PHX_OK && ht->trap_calls == 0u,
               "M5R7_TDR_FIRST_START_OK");
        EXPECT(nagi_phx_queue_submit_ibs(at, NAGI_PHX_QUEUE_GFX, 1u, 0x800400000ULL, &ibt, 1u, &seq1) == NAGI_PHX_OK &&
               seq1 == 1u,
               "M5R7_TDR_PRE_RESET_GFX_IB_OK");

        /* Mode 2 reset halts GC/MES/SDMA/GFXHUB in silicon. */
        EXPECT(nagi_phx_order_mode2_reset(at) == NAGI_PHX_OK && ht->trap_calls == 0u &&
               nagi_phx_get_status(at, &stt) == NAGI_PHX_OK &&
               !stt.started && !stt.trapped &&
               stt.gfx_power_state == NAGI_PHX_GFX_POWER_UNKNOWN,
               "M5R7_TDR_MODE2_RESET_OK");

        /* Post-Mode2 order_stop MUST touch ZERO GC MMIO, submit ZERO MES packets,
         * leave unwind_failed_mask == 0, same_boot_rebind_forbidden == false, trapped == false. */
        gc_before_stop = ht->gc_mmio_accesses;
        mes_before_stop = ht->mes_log_count;
        sdma_cntl_before_stop = ht->sdma_cntl_writes;
        EXPECT(nagi_phx_order_stop(at) == NAGI_PHX_OK &&
               ht->gc_mmio_accesses == gc_before_stop &&
               ht->mes_log_count == mes_before_stop &&
               ht->sdma_cntl_writes == sdma_cntl_before_stop &&
               ht->trap_calls == 0u &&
               nagi_phx_get_journal(at, &jt) == NAGI_PHX_OK &&
               jt.unwind_failed_mask == 0u &&
               !jt.same_boot_rebind_forbidden &&
               check_reverse_disjoint_journal(&jt) &&
               nagi_phx_get_status(at, &stt) == NAGI_PHX_OK &&
               !stt.trapped && !stt.started,
               "M5R7_TDR_POST_MODE2_STOP_CLEAN_ZERO_GC_MMIO");

        EXPECT(nagi_phx_confirm_gpu_halt(at) == NAGI_PHX_OK, "M5R7_TDR_CONFIRM_GPU_HALT");

        /* Second order_start MUST succeed cleanly and re-execute MES SET_HW_RSRC + ADD_QUEUE! */
        mes_before_restart = ht->mes_log_count;
        EXPECT(nagi_phx_order_start(at) == NAGI_PHX_OK && ht->trap_calls == 0u &&
               nagi_phx_get_journal(at, &jt) == NAGI_PHX_OK &&
               jt.acquire_count == (uint32_t)NAGI_PHX_STEP_VCN &&
               jt.failed_step == -1 && !jt.same_boot_rebind_forbidden,
               "M5R7_TDR_SECOND_START_OK");

        for (uint32_t i = mes_before_restart; i < ht->mes_log_count; i++) {
            if (ht->mes_log[i].opcode == MES_OP_SET_HW_RSRC) {
                set_hw_rsrc_cnt++;
            } else if (ht->mes_log[i].opcode == MES_OP_ADD_QUEUE) {
                if (ht->mes_log[i].queue_type == 0u) add_gfx_cnt++;
                else if (ht->mes_log[i].queue_type == 1u) add_compute_cnt++;
            }
        }
        EXPECT(set_hw_rsrc_cnt >= 1u && add_gfx_cnt >= 1u && add_compute_cnt >= 1u,
               "M5R7_TDR_SECOND_START_MES_SET_HW_RSRC_AND_ADD_QUEUE_RAN");

        /* Submit GFX IB on restarted adapter, then exercise >2x full ring wraps with modular 32-bit
         * GFX11 rptr + live WB fence retirement (m5r8 live-silicon wrap regression!). */
        EXPECT(nagi_phx_queue_submit_ibs(at, NAGI_PHX_QUEUE_GFX, 1u, 0x800400000ULL, &ibt, 1u, &seq2) == NAGI_PHX_OK &&
               seq2 == 1u && ht->trap_calls == 0u,
               "M5R7_TDR_RESTARTED_GFX_IB_SUBMIT_OK");
        {
            bool wrap_ok = true;
            uint32_t last_wptr = 0u;
            for (uint32_t iter = 0u; iter < 64u; iter++) {
                uint32_t seq_w = 0u;
                NagiPhxQueueDiag d;
                if (nagi_phx_queue_read_diag(at, NAGI_PHX_QUEUE_GFX, &d) != NAGI_PHX_OK) {
                    wrap_ok = false;
                    break;
                }
                /* Simulate GFX11 hardware completing previous packet: WB fence = submitted_seq,
                 * 32-bit modular rptr = wptr & 0x1FFF (8192-DW ring). No DPC needed! */
                if (nagi_phx_check_m5_runtime(at, "signal_queue_fence", NAGI_PHX_QUEUE_GFX, d.submitted_seq, NULL) != NAGI_PHX_OK ||
                    nagi_phx_check_m5_runtime(at, "set_ring_rptr_wb", NAGI_PHX_QUEUE_GFX, (uint32_t)(d.wptr & 0x1FFFu), NULL) != NAGI_PHX_OK) {
                    wrap_ok = false;
                    break;
                }
                if (nagi_phx_queue_submit_ibs(at, NAGI_PHX_QUEUE_GFX, 1u, 0x800400000ULL, &ibt, 1u, &seq_w) != NAGI_PHX_OK ||
                    seq_w != (iter + 2u)) {
                    wrap_ok = false;
                    break;
                }
                last_wptr = (uint32_t)d.wptr;
            }
            /* 64 submits x >=256 DWs >= 16384 DWs (> 2 full wraps of 8192-DW ring). */
            EXPECT(wrap_ok && last_wptr >= 16384u && ht->trap_calls == 0u,
                   "M5R8_GFX_MULTI_WRAP_32BIT_MODULAR_RPTR_64_SUBMITS_OK");
        }
        {
            /* H2 regression: continuous pipelining with 2 submits ALWAYS in flight (ring NEVER idle!)
             * across 128 submits (> 4 full 8192-DW ring wraps) MUST NEVER spuriously return -ENOSPC! */
            bool pipe_ok = true;
            uint64_t hist_wptr[132];
            uint32_t hist_seq[132];
            uint32_t count = 0u;
            NagiPhxQueueDiag d0;
            if (nagi_phx_queue_read_diag(at, NAGI_PHX_QUEUE_GFX, &d0) != NAGI_PHX_OK ||
                nagi_phx_check_m5_runtime(at, "signal_queue_fence", NAGI_PHX_QUEUE_GFX, d0.submitted_seq, NULL) != NAGI_PHX_OK ||
                nagi_phx_check_m5_runtime(at, "set_ring_rptr_wb", NAGI_PHX_QUEUE_GFX, (uint32_t)(d0.wptr & 0x1FFFu), NULL) != NAGI_PHX_OK) {
                pipe_ok = false;
            }
            for (uint32_t iter = 0u; pipe_ok && iter < 128u; iter++) {
                uint32_t seq_p = 0u;
                NagiPhxQueueDiag dp;
                if (nagi_phx_queue_submit_ibs(at, NAGI_PHX_QUEUE_GFX, 1u, 0x800400000ULL, &ibt, 1u, &seq_p) != NAGI_PHX_OK ||
                    nagi_phx_queue_read_diag(at, NAGI_PHX_QUEUE_GFX, &dp) != NAGI_PHX_OK) {
                    pipe_ok = false;
                    break;
                }
                hist_seq[count] = seq_p;
                hist_wptr[count] = dp.wptr;
                count++;
                /* Retire only the submit from 2 iterations ago so 2 submits stay continuously in flight! */
                if (count >= 3u) {
                    uint32_t ret_idx = count - 3u;
                    if (nagi_phx_check_m5_runtime(at, "signal_queue_fence", NAGI_PHX_QUEUE_GFX, hist_seq[ret_idx], NULL) != NAGI_PHX_OK ||
                        nagi_phx_check_m5_runtime(at, "set_ring_rptr_wb", NAGI_PHX_QUEUE_GFX, (uint32_t)(hist_wptr[ret_idx] & 0x1FFFu), NULL) != NAGI_PHX_OK) {
                        pipe_ok = false;
                        break;
                    }
                }
            }
            EXPECT(pipe_ok && count == 128u && hist_wptr[count - 1u] >= (d0.wptr + 32768ULL) && ht->trap_calls == 0u,
                   "M5R8_GFX_PIPELINED_INFLIGHT_WRAP_128_SUBMITS_OK");
        }

        EXPECT(nagi_phx_order_stop(at) == NAGI_PHX_OK && ht->trap_calls == 0u &&
               nagi_phx_get_journal(at, &jt) == NAGI_PHX_OK &&
               jt.unwind_failed_mask == 0u && check_reverse_disjoint_journal(&jt),
               "M5R7_TDR_FINAL_STOP_OK");

        nagi_phx_adapter_destroy(at);
        EXPECT(host_has_zero_leaks(ht), "M5R7_TDR_ZERO_HOST_LEAKS");
        free(ht);
    }
}

static void test_m5_wave1_submit_elision_and_smu_clocks(void)
{
    M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
    NagiPhxHostOps ops;
    NagiPhxInventory inv;
    NagiPhxAdapter *a = NULL;
    NagiPhxIbDesc ib = { 0x000000F40C000000ULL, 32u, 0u };
    uint32_t seq = 0u;
    int rc;

    init_m5_host(h, &ops, 130u, 0u);
    h->smu_mock_gfxclk_mhz = 2200u;
    h->smu_mock_fclk_mhz = 1800u;
    h->smu_mock_dpm_mask = 0x00000015A5A500FFULL;
    make_m5_inventory(&inv, 0u);

    EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL,
           "W1_CREATE_OK");
    h->self_adapter = a;
    EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK && h->trap_calls == 0u,
           "W1_START_OK");

    /* 1. GFX submit_ibs_ex with flags = 0 and vm_pd_addr = 0:
     *    0 WAIT_REG_MEM, 0 ACQUIRE_MEM, 0 PFP_SYNC_ME (no VM flush),
     *    CONTEXT_CONTROL dw2 == 0x80000000 (load_enable only, NO AMDGPU_HAVE_CTX_SWITCH),
     *    FRAME_CONTROL start+end, 1 IB, 1 RELEASE_MEM. */
    {
        uint32_t w0 = 0u, w1 = 0u;
        uint32_t wait_cnt = 0u, acq_cnt = 0u, pfp_sync_cnt = 0u, cntx_cnt = 0u, ib_cnt = 0u, rel_cnt = 0u;
        uint32_t cntx_dw2 = 0u;

        (void)nagi_phx_check_m5_runtime(a, "get_gfx_ring_wptr", 0u, 0u, &w0);
        rc = nagi_phx_queue_submit_ibs_ex(a, NAGI_PHX_QUEUE_GFX, 1u, 0ULL, &ib, 1u, 0u, &seq);
        EXPECT(rc == NAGI_PHX_OK && seq == 1u, "W1_GFX_ELIDED_SUBMIT_OK");
        (void)nagi_phx_check_m5_runtime(a, "get_gfx_ring_wptr", 0u, 0u, &w1);
        for (uint32_t d = w0; d < w1; d++) {
            uint32_t dw = 0u;
            (void)nagi_phx_check_m5_runtime(a, "inspect_gfx_ring_dwords", d, 0u, &dw);
            if ((dw >> 30) == 3u) {
                uint32_t op = (dw >> 8) & 0xFFu;
                if (op == PM4_WAIT_REG_MEM) wait_cnt++;
                else if (op == PM4_ACQUIRE_MEM) acq_cnt++;
                else if (op == PM4_PFP_SYNC_ME) pfp_sync_cnt++;
                else if (op == PM4_CONTEXT_CONTROL) {
                    cntx_cnt++;
                    (void)nagi_phx_check_m5_runtime(a, "inspect_gfx_ring_dwords", d + 1u, 0u, &cntx_dw2);
                } else if (op == PM4_INDIRECT_BUFFER) ib_cnt++;
                else if (op == PM4_RELEASE_MEM) rel_cnt++;
            }
        }
        EXPECT(wait_cnt == 0u && acq_cnt == 0u && pfp_sync_cnt == 0u &&
               cntx_cnt == 1u && cntx_dw2 == 0x80000000u &&
               ib_cnt == 1u && rel_cnt == 1u && (w1 - w0) == 256u,
               "W1_GFX_ELIDED_ZERO_STALL_PACKETS_AND_LOAD_ENABLE_ONLY_CNTX");
    }

    /* 1b. GFX same-context MEM_SYNC-only submit (Wave 1 C1 MTYPE_NC IB1 coherence invariant):
     *     0 WAIT_REG_MEM, 0 PFP_SYNC_ME, 1 ACQUIRE_MEM, CONTEXT_CONTROL dw2 == 0x80000000, tight 256-DW frame. */
    {
        uint32_t w0 = 0u, w1 = 0u;
        uint32_t wait_cnt = 0u, acq_cnt = 0u, pfp_sync_cnt = 0u, cntx_cnt = 0u, ib_cnt = 0u, rel_cnt = 0u;
        uint32_t cntx_dw2 = 0u;

        (void)nagi_phx_check_m5_runtime(a, "get_gfx_ring_wptr", 0u, 0u, &w0);
        rc = nagi_phx_queue_submit_ibs_ex(a, NAGI_PHX_QUEUE_GFX, 1u, 0ULL, &ib, 1u,
                                          NAGI_PHX_SUBMIT_MEM_SYNC, &seq);
        EXPECT(rc == NAGI_PHX_OK && seq == 2u, "W1_GFX_MEM_SYNC_ONLY_SUBMIT_OK");
        (void)nagi_phx_check_m5_runtime(a, "get_gfx_ring_wptr", 0u, 0u, &w1);
        for (uint32_t d = w0; d < w1; d++) {
            uint32_t dw = 0u;
            (void)nagi_phx_check_m5_runtime(a, "inspect_gfx_ring_dwords", d, 0u, &dw);
            if ((dw >> 30) == 3u) {
                uint32_t op = (dw >> 8) & 0xFFu;
                if (op == PM4_WAIT_REG_MEM) wait_cnt++;
                else if (op == PM4_ACQUIRE_MEM) acq_cnt++;
                else if (op == PM4_PFP_SYNC_ME) pfp_sync_cnt++;
                else if (op == PM4_CONTEXT_CONTROL) {
                    cntx_cnt++;
                    (void)nagi_phx_check_m5_runtime(a, "inspect_gfx_ring_dwords", d + 1u, 0u, &cntx_dw2);
                } else if (op == PM4_INDIRECT_BUFFER) ib_cnt++;
                else if (op == PM4_RELEASE_MEM) rel_cnt++;
            }
        }
        EXPECT(wait_cnt == 0u && acq_cnt == 1u && pfp_sync_cnt == 0u &&
               cntx_cnt == 1u && cntx_dw2 == 0x80000000u &&
               ib_cnt == 1u && rel_cnt == 1u && (w1 - w0) == 256u,
               "W1_GFX_MEM_SYNC_ONLY_ACQUIRE_AND_TIGHT_256DW_FRAME");
    }

    /* 2. GFX submit_ibs_ex with PIPELINE_SYNC | CTX_SWITCH and vm_pd_addr = 0 (context switch only):
     *    WAIT_REG_MEM >= 1, 0 ACQUIRE_MEM, 0 PFP_SYNC_ME, CONTEXT_CONTROL dw2 == 0x81018003. */
    {
        uint32_t w0 = 0u, w1 = 0u;
        uint32_t wait_cnt = 0u, acq_cnt = 0u, pfp_sync_cnt = 0u, cntx_cnt = 0u;
        uint32_t cntx_dw2 = 0u;

        (void)nagi_phx_check_m5_runtime(a, "get_gfx_ring_wptr", 0u, 0u, &w0);
        rc = nagi_phx_queue_submit_ibs_ex(a, NAGI_PHX_QUEUE_GFX, 1u, 0ULL, &ib, 1u,
                                          NAGI_PHX_SUBMIT_PIPELINE_SYNC | NAGI_PHX_SUBMIT_CTX_SWITCH, &seq);
        EXPECT(rc == NAGI_PHX_OK && seq == 3u, "W1_GFX_CTX_ONLY_SUBMIT_OK");
        (void)nagi_phx_check_m5_runtime(a, "get_gfx_ring_wptr", 0u, 0u, &w1);
        for (uint32_t d = w0; d < w1; d++) {
            uint32_t dw = 0u;
            (void)nagi_phx_check_m5_runtime(a, "inspect_gfx_ring_dwords", d, 0u, &dw);
            if ((dw >> 30) == 3u) {
                uint32_t op = (dw >> 8) & 0xFFu;
                if (op == PM4_WAIT_REG_MEM) wait_cnt++;
                else if (op == PM4_ACQUIRE_MEM) acq_cnt++;
                else if (op == PM4_PFP_SYNC_ME) pfp_sync_cnt++;
                else if (op == PM4_CONTEXT_CONTROL) {
                    cntx_cnt++;
                    (void)nagi_phx_check_m5_runtime(a, "inspect_gfx_ring_dwords", d + 1u, 0u, &cntx_dw2);
                }
            }
        }
        EXPECT(wait_cnt >= 1u && acq_cnt == 0u && pfp_sync_cnt == 0u &&
               cntx_cnt == 1u && cntx_dw2 == 0x81018003u,
               "W1_GFX_CTX_ONLY_WAIT_AND_FULL_CNTX_NO_VM_OR_MEM_SYNC");
    }

    /* 3. GFX submit_ibs_ex with full flags + vm_pd_addr != 0 (16 IBs -> tight ndw fits in 256 DW):
     *    WAIT_REG_MEM >= 1, PFP_SYNC_ME >= 1 (VM flush), ACQUIRE_MEM == 1, CONTEXT_CONTROL dw2 == 0x81018003. */
    {
        NagiPhxIbDesc ibs16[16];
        uint32_t w0 = 0u, w1 = 0u;
        uint32_t wait_cnt = 0u, acq_cnt = 0u, pfp_sync_cnt = 0u, cntx_cnt = 0u, ib_cnt = 0u;
        uint32_t cntx_dw2 = 0u;

        for (uint32_t k = 0u; k < 16u; k++) {
            ibs16[k] = ib;
            ibs16[k].gpu_mc_addr += (uint64_t)k * 0x1000ULL;
        }
        (void)nagi_phx_check_m5_runtime(a, "get_gfx_ring_wptr", 0u, 0u, &w0);
        rc = nagi_phx_queue_submit_ibs_ex(a, NAGI_PHX_QUEUE_GFX, 1u, 0x800400000ULL, ibs16, 16u,
                                          NAGI_PHX_SUBMIT_PIPELINE_SYNC | NAGI_PHX_SUBMIT_MEM_SYNC |
                                              NAGI_PHX_SUBMIT_CTX_SWITCH,
                                          &seq);
        EXPECT(rc == NAGI_PHX_OK && seq == 4u, "W1_GFX_FULL_FLAGS_SUBMIT_OK");
        (void)nagi_phx_check_m5_runtime(a, "get_gfx_ring_wptr", 0u, 0u, &w1);
        for (uint32_t d = w0; d < w1; d++) {
            uint32_t dw = 0u;
            (void)nagi_phx_check_m5_runtime(a, "inspect_gfx_ring_dwords", d, 0u, &dw);
            if ((dw >> 30) == 3u) {
                uint32_t op = (dw >> 8) & 0xFFu;
                if (op == PM4_WAIT_REG_MEM) wait_cnt++;
                else if (op == PM4_ACQUIRE_MEM) acq_cnt++;
                else if (op == PM4_PFP_SYNC_ME) pfp_sync_cnt++;
                else if (op == PM4_INDIRECT_BUFFER) ib_cnt++;
                else if (op == PM4_CONTEXT_CONTROL) {
                    cntx_cnt++;
                    (void)nagi_phx_check_m5_runtime(a, "inspect_gfx_ring_dwords", d + 1u, 0u, &cntx_dw2);
                }
            }
        }
        EXPECT(wait_cnt >= 1u && acq_cnt == 1u && pfp_sync_cnt >= 1u &&
               cntx_cnt == 1u && cntx_dw2 == 0x81018003u &&
               ib_cnt == 16u && (w1 - w0) == 256u,
               "W1_GFX_FULL_FLAGS_EMITS_ALL_BARRIERS");
    }

    /* 4. GFX submit_ibs_ex with flags = 0 but vm_pd_addr != 0:
     *    vm_pd_addr != 0 forces pipeline_sync + vm_flush + mem_sync, while CTX_SWITCH stays off (0x80000000). */
    {
        uint32_t w0 = 0u, w1 = 0u;
        uint32_t wait_cnt = 0u, acq_cnt = 0u, pfp_sync_cnt = 0u, cntx_dw2 = 0u;

        (void)nagi_phx_check_m5_runtime(a, "get_gfx_ring_wptr", 0u, 0u, &w0);
        rc = nagi_phx_queue_submit_ibs_ex(a, NAGI_PHX_QUEUE_GFX, 1u, 0x800400000ULL, &ib, 1u, 0u, &seq);
        EXPECT(rc == NAGI_PHX_OK && seq == 5u, "W1_GFX_VMPD_FORCES_SYNC_OK");
        (void)nagi_phx_check_m5_runtime(a, "get_gfx_ring_wptr", 0u, 0u, &w1);
        for (uint32_t d = w0; d < w1; d++) {
            uint32_t dw = 0u;
            (void)nagi_phx_check_m5_runtime(a, "inspect_gfx_ring_dwords", d, 0u, &dw);
            if ((dw >> 30) == 3u) {
                uint32_t op = (dw >> 8) & 0xFFu;
                if (op == PM4_WAIT_REG_MEM) wait_cnt++;
                else if (op == PM4_ACQUIRE_MEM) acq_cnt++;
                else if (op == PM4_PFP_SYNC_ME) pfp_sync_cnt++;
                else if (op == PM4_CONTEXT_CONTROL) {
                    (void)nagi_phx_check_m5_runtime(a, "inspect_gfx_ring_dwords", d + 1u, 0u, &cntx_dw2);
                }
            }
        }
        EXPECT(wait_cnt >= 1u && acq_cnt == 1u && pfp_sync_cnt >= 1u && cntx_dw2 == 0x80000000u,
               "W1_GFX_VMPD_FORCES_SYNC_WITHOUT_CTX_RELOAD");
    }

    /* 5. COMPUTE submit_ibs_ex with flags = 0 and vm_pd_addr = 0:
     *    0 WAIT_REG_MEM, 0 ACQUIRE_MEM, 0 CONTEXT_CONTROL, 0 FRAME_CONTROL, 1 IB, 1 RELEASE_MEM. */
    {
        uint32_t cw0 = 0u, cw1 = 0u;
        uint32_t wait_cnt = 0u, acq_cnt = 0u, cntx_cnt = 0u, fc_cnt = 0u, ib_cnt = 0u, rel_cnt = 0u;

        (void)nagi_phx_check_m5_runtime(a, "get_compute_ring_wptr", 0u, 0u, &cw0);
        NagiPhxSubmitOutcome outcome = {9u, true};
        rc = nagi_phx_queue_submit_ibs_tracked(a, NAGI_PHX_QUEUE_COMPUTE, 3u, 0ULL, NULL, 1u, 0u, &outcome);
        EXPECT(rc == NAGI_PHX_ERR_INVALID && !outcome.commit_possible && outcome.seq == 0u,
               "W1_COMPUTE_REJECT_BEFORE_COMMIT");
        rc = nagi_phx_queue_submit_ibs_tracked(a, NAGI_PHX_QUEUE_COMPUTE, 3u, 0ULL, &ib, 1u, 0u, &outcome);
        EXPECT(rc == NAGI_PHX_OK && outcome.commit_possible && outcome.seq == 1u,
               "W1_COMPUTE_ELIDED_SUBMIT_OK");
        (void)nagi_phx_check_m5_runtime(a, "get_compute_ring_wptr", 0u, 0u, &cw1);
        for (uint32_t d = cw0; d < cw1; d++) {
            uint32_t dw = 0u;
            (void)nagi_phx_check_m5_runtime(a, "inspect_compute_ring_dwords", d, 0u, &dw);
            if ((dw >> 30) == 3u) {
                uint32_t op = (dw >> 8) & 0xFFu;
                if (op == PM4_WAIT_REG_MEM) wait_cnt++;
                else if (op == PM4_ACQUIRE_MEM) acq_cnt++;
                else if (op == PM4_CONTEXT_CONTROL) cntx_cnt++;
                else if (op == PM4_FRAME_CONTROL) fc_cnt++;
                else if (op == PM4_INDIRECT_BUFFER) ib_cnt++;
                else if (op == PM4_RELEASE_MEM) rel_cnt++;
            }
        }
        EXPECT(wait_cnt == 0u && acq_cnt == 0u && cntx_cnt == 0u && fc_cnt == 0u &&
               ib_cnt == 1u && rel_cnt == 1u && (cw1 - cw0) == 256u,
               "W1_COMPUTE_ELIDED_ZERO_STALL_PACKETS");
    }

    /* 5b. COMPUTE cross-context submit in same VMID (H1 + C1): PIPELINE_SYNC | MEM_SYNC, vm_pd_addr = 0.
     *     WAIT_REG_MEM >= 1, ACQUIRE_MEM == 1, 0 PFP_SYNC_ME, 0 CONTEXT_CONTROL, 0 FRAME_CONTROL. */
    {
        uint32_t cw0 = 0u, cw1 = 0u;
        uint32_t wait_cnt = 0u, acq_cnt = 0u, pfp_cnt = 0u, cntx_cnt = 0u, fc_cnt = 0u, ib_cnt = 0u, rel_cnt = 0u;

        (void)nagi_phx_check_m5_runtime(a, "get_compute_ring_wptr", 0u, 0u, &cw0);
        rc = nagi_phx_queue_submit_ibs_ex(a, NAGI_PHX_QUEUE_COMPUTE, 3u, 0ULL, &ib, 1u,
                                          NAGI_PHX_SUBMIT_PIPELINE_SYNC | NAGI_PHX_SUBMIT_MEM_SYNC, &seq);
        EXPECT(rc == NAGI_PHX_OK && seq == 2u, "W1_COMPUTE_CROSS_CTX_SUBMIT_OK");
        (void)nagi_phx_check_m5_runtime(a, "get_compute_ring_wptr", 0u, 0u, &cw1);
        for (uint32_t d = cw0; d < cw1; d++) {
            uint32_t dw = 0u;
            (void)nagi_phx_check_m5_runtime(a, "inspect_compute_ring_dwords", d, 0u, &dw);
            if ((dw >> 30) == 3u) {
                uint32_t op = (dw >> 8) & 0xFFu;
                if (op == PM4_WAIT_REG_MEM) wait_cnt++;
                else if (op == PM4_ACQUIRE_MEM) acq_cnt++;
                else if (op == PM4_PFP_SYNC_ME) pfp_cnt++;
                else if (op == PM4_CONTEXT_CONTROL) cntx_cnt++;
                else if (op == PM4_FRAME_CONTROL) fc_cnt++;
                else if (op == PM4_INDIRECT_BUFFER) ib_cnt++;
                else if (op == PM4_RELEASE_MEM) rel_cnt++;
            }
        }
        EXPECT(wait_cnt >= 1u && acq_cnt == 1u && pfp_cnt == 0u && cntx_cnt == 0u && fc_cnt == 0u &&
               ib_cnt == 1u && rel_cnt == 1u && (cw1 - cw0) == 256u,
               "W1_COMPUTE_CROSS_CTX_PIPELINE_AND_MEM_SYNC_NO_CNTX");
    }

    /* 5c. COMPUTE same-context submit in same VMID (C1): MEM_SYNC only, vm_pd_addr = 0.
     *     0 WAIT_REG_MEM, 1 ACQUIRE_MEM, 0 CONTEXT_CONTROL, 0 FRAME_CONTROL. */
    {
        uint32_t cw0 = 0u, cw1 = 0u;
        uint32_t wait_cnt = 0u, acq_cnt = 0u, cntx_cnt = 0u, fc_cnt = 0u, ib_cnt = 0u, rel_cnt = 0u;

        (void)nagi_phx_check_m5_runtime(a, "get_compute_ring_wptr", 0u, 0u, &cw0);
        rc = nagi_phx_queue_submit_ibs_ex(a, NAGI_PHX_QUEUE_COMPUTE, 3u, 0ULL, &ib, 1u,
                                          NAGI_PHX_SUBMIT_MEM_SYNC, &seq);
        EXPECT(rc == NAGI_PHX_OK && seq == 3u, "W1_COMPUTE_SAME_CTX_MEM_SYNC_SUBMIT_OK");
        (void)nagi_phx_check_m5_runtime(a, "get_compute_ring_wptr", 0u, 0u, &cw1);
        for (uint32_t d = cw0; d < cw1; d++) {
            uint32_t dw = 0u;
            (void)nagi_phx_check_m5_runtime(a, "inspect_compute_ring_dwords", d, 0u, &dw);
            if ((dw >> 30) == 3u) {
                uint32_t op = (dw >> 8) & 0xFFu;
                if (op == PM4_WAIT_REG_MEM) wait_cnt++;
                else if (op == PM4_ACQUIRE_MEM) acq_cnt++;
                else if (op == PM4_CONTEXT_CONTROL) cntx_cnt++;
                else if (op == PM4_FRAME_CONTROL) fc_cnt++;
                else if (op == PM4_INDIRECT_BUFFER) ib_cnt++;
                else if (op == PM4_RELEASE_MEM) rel_cnt++;
            }
        }
        EXPECT(wait_cnt == 0u && acq_cnt == 1u && cntx_cnt == 0u && fc_cnt == 0u &&
               ib_cnt == 1u && rel_cnt == 1u && (cw1 - cw0) == 256u,
               "W1_COMPUTE_SAME_CTX_MEM_SYNC_ONLY_NO_PIPELINE_SYNC");
    }

    /* 6. Invalid submit_flags rejected fail-closed with zero wptr drift. */
    {
        uint32_t w0 = 0u, w1 = 0u;
        (void)nagi_phx_check_m5_runtime(a, "get_gfx_ring_wptr", 0u, 0u, &w0);
        EXPECT(nagi_phx_queue_submit_ibs_ex(a, NAGI_PHX_QUEUE_GFX, 1u, 0ULL, &ib, 1u, 0x80u, &seq) ==
                   NAGI_PHX_ERR_INVALID,
               "W1_INVALID_SUBMIT_FLAGS_REJECTED");
        (void)nagi_phx_check_m5_runtime(a, "get_gfx_ring_wptr", 0u, 0u, &w1);
        EXPECT(w0 == w1, "W1_INVALID_SUBMIT_FLAGS_ZERO_WPTR_DRIFT");
    }

    /* 7. Read-only SMU 13.0.4 live clock & DPM telemetry (full success, partial fail-soft, IRQL/NULL/stopped). */
    {
        NagiPhxSmuClocks clk;
        const uint32_t expect_all =
            NAGI_PHX_SMU_CLK_GFXCLK_VALID | NAGI_PHX_SMU_CLK_FCLK_VALID | NAGI_PHX_SMU_CLK_DPM_VALID;

        EXPECT(nagi_phx_smu_read_clocks(a, &clk) == NAGI_PHX_OK &&
               clk.gfxclk_mhz == 2200u &&
               clk.fclk_mhz == 1800u &&
               clk.socclk_mhz == 0u &&
               clk.dpm_enabled_mask == 0x00000015A5A500FFULL &&
               clk.valid_mask == expect_all &&
               h->trap_calls == 0u,
               "W1_SMU_READ_CLOCKS_EXACT");

        /* Partial mailbox rejection: FCLK rejected -> gfxclk & dpm still succeed, valid_mask omits FCLK. */
        h->smu_reject_msg = PPSMC_MSG_GET_FCLK_FREQ;
        EXPECT(nagi_phx_smu_read_clocks(a, &clk) == NAGI_PHX_OK &&
               clk.gfxclk_mhz == 2200u &&
               clk.fclk_mhz == 0u &&
               clk.dpm_enabled_mask == 0x00000015A5A500FFULL &&
               clk.valid_mask == (NAGI_PHX_SMU_CLK_GFXCLK_VALID | NAGI_PHX_SMU_CLK_DPM_VALID) &&
               h->trap_calls == 0u,
               "W1_SMU_READ_CLOCKS_PARTIAL_FCLK_FAIL_SOFT");

        /* Partial mailbox rejection: DPM features rejected -> gfxclk & fclk still succeed. */
        h->smu_reject_msg = PPSMC_MSG_GET_ENABLED_FEATURES;
        EXPECT(nagi_phx_smu_read_clocks(a, &clk) == NAGI_PHX_OK &&
               clk.gfxclk_mhz == 2200u &&
               clk.fclk_mhz == 1800u &&
               clk.dpm_enabled_mask == 0ULL &&
               clk.valid_mask == (NAGI_PHX_SMU_CLK_GFXCLK_VALID | NAGI_PHX_SMU_CLK_FCLK_VALID) &&
               h->trap_calls == 0u,
               "W1_SMU_READ_CLOCKS_PARTIAL_DPM_FAIL_SOFT");
        h->smu_reject_msg = 0u;

        /* Wave 2: fast 2-RPC clock query (GFXCLK + FCLK only, skipping GetEnabledSmuFeatures)
         * and SMU 13.0.4 workload_3d fail-soft checked before intentional DISPATCH IRQL traps. */
        {
            NagiPhxSmuClocks fast_clk;
            uint32_t w_full_start = h->mmio_writes;
            EXPECT(nagi_phx_smu_read_clocks(a, &clk) == NAGI_PHX_OK, "W2_SMU_FULL_CLOCKS_BENCH");
            uint32_t full_writes = h->mmio_writes - w_full_start;
            uint32_t w_fast_start = h->mmio_writes;
            EXPECT(nagi_phx_smu_read_clocks_fast(a, &fast_clk) == NAGI_PHX_OK &&
                   fast_clk.gfxclk_mhz == 2200u &&
                   fast_clk.fclk_mhz == 1800u &&
                   fast_clk.dpm_enabled_mask == 0ULL &&
                   fast_clk.valid_mask == (NAGI_PHX_SMU_CLK_GFXCLK_VALID | NAGI_PHX_SMU_CLK_FCLK_VALID) &&
                   (h->mmio_writes - w_fast_start) < full_writes &&
                   h->trap_calls == 0u,
                   "W2_SMU_READ_CLOCKS_FAST_2RPC_EXACT");
            EXPECT(nagi_phx_smu_read_clocks_fast(a, NULL) == NAGI_PHX_ERR_INVALID &&
                   nagi_phx_smu_read_clocks_fast(NULL, &fast_clk) == NAGI_PHX_ERR_INVALID,
                   "W2_SMU_READ_CLOCKS_FAST_NULL_REJECTED");
        }
        {
            uint32_t r0 = h->mmio_reads, w0 = h->mmio_writes;
            EXPECT(nagi_phx_smu_set_workload_3d(a, true) == NAGI_PHX_ERR_NOTSUPP &&
                   nagi_phx_smu_set_workload_3d(a, false) == NAGI_PHX_ERR_NOTSUPP &&
                   h->mmio_reads == r0 && h->mmio_writes == w0 && h->trap_calls == 0u,
                   "W2_SMU_WORKLOAD_3D_SMU1304_NOTSUPP_ZERO_MMIO");
            EXPECT(nagi_phx_smu_set_workload_3d(NULL, true) == NAGI_PHX_ERR_INVALID,
                   "W2_SMU_WORKLOAD_3D_NULL_REJECTED");
        }

        /* Wave 3b: read-only SMU 13.0.4 TABLE_DPMCLOCKS (4) & TABLE_SMU_METRICS (7) telemetry. */
        {
            NagiPhxSmuDpmClocks dpm;
            NagiPhxSmuMetrics met;

            h->smu_mock_throttler_status = 0x0005u; /* SPL + SPPT */
            h->smu_mock_sock_power_mw = 30150u;
            h->smu_mock_stapm_opn_w = 30u;
            h->smu_mock_stapm_cur_w = 25u;
            h->smu_mock_apu_power_mw = 28900u;
            h->smu_mock_gfx_temp_centi = 7425u;
            h->smu_mock_infra_gfx_max_mhz = 2700u;

            /* First reject SetDriverDramAddrHigh -> fails soft, does NOT latch addr programmed. */
            h->smu_reject_msg = PPSMC_MSG_SET_DRIVER_DRAM_HI;
            EXPECT(nagi_phx_smu_read_dpm_clocks(a, &dpm) != NAGI_PHX_OK &&
                   dpm.max_gfxclk_mhz == 0u &&
                   h->trap_calls == 0u,
                   "W3B_SMU_DPMCLOCKS_ADDR_HI_REJECT_FAIL_SOFT");
            h->smu_reject_msg = 0u;

            /* First valid transfer programs SetDriverDramAddrHigh/Low once, flushes HDP before
             * TransferTableSmu2Dram, and decodes DpmClocks_t. */
            {
                NagiPhxStatus st_before, st_after;
                memset(&st_before, 0, sizeof(st_before));
                memset(&st_after, 0, sizeof(st_after));
                (void)nagi_phx_get_status(a, &st_before);
                EXPECT(nagi_phx_smu_read_dpm_clocks(a, &dpm) == NAGI_PHX_OK &&
                       nagi_phx_get_status(a, &st_after) == NAGI_PHX_OK &&
                       st_after.hdp_direct_flushes == st_before.hdp_direct_flushes + 1u &&
                       dpm.min_gfxclk_mhz == 800u &&
                       dpm.max_gfxclk_mhz == 2700u &&
                       dpm.num_df_pstates == 4u &&
                       dpm.fclk_mhz[0] == 1800u && dpm.fclk_mhz[1] == 1200u &&
                       dpm.fclk_mhz[2] == 800u  && dpm.fclk_mhz[3] == 400u &&
                       dpm.memclk_mhz[0] == 3200u &&
                       dpm.num_socclk_levels == 3u &&
                       dpm.socclk_min_mhz == 400u && dpm.socclk_max_mhz == 1200u &&
                       h->smu_set_dram_hi_count == 1u &&
                       h->smu_set_dram_lo_count == 1u &&
                       h->smu_transfer_s2d_count == 1u &&
                       h->smu_last_transfer_table == SMU_TABLE_ID_DPMCLOCKS &&
                       h->trap_calls == 0u,
                       "W3B_SMU_READ_DPMCLOCKS_EXACT");
            }

            /* Subsequent TABLE_SMU_METRICS transfer reuses programmed addr (0 extra addr RPCs). */
            EXPECT(nagi_phx_smu_read_metrics(a, &met) == NAGI_PHX_OK &&
                   met.gfxclk_mhz == 2449u &&
                   met.avg_gfxclk_mhz == 2430u &&
                   met.avg_fclk_mhz == 1800u &&
                   met.socclk_mhz == 1200u &&
                   met.memclk_mhz == 3200u &&
                   met.gfx_activity_centi == 9850u &&
                   met.gfx_temp_centi_c == 7425u &&
                   met.soc_temp_centi_c == 6800u &&
                   met.throttler_status == 0x0005u &&
                   met.current_socket_power_mw == 30150u &&
                   met.average_socket_power_mw == 29500u &&
                   met.stapm_opn_limit_w == 30u &&
                   met.stapm_current_limit_w == 25u &&
                   met.apu_power_mw == 28900u &&
                   met.infra_gfx_max_freq_mhz == 2700u &&
                   met.infra_cpu_max_freq_mhz == 5100u &&
                   met.skin_temp_centi_c == 4100u &&
                   met.metrics_counter == 1000u &&
                   h->smu_set_dram_hi_count == 1u &&
                   h->smu_set_dram_lo_count == 1u &&
                   h->smu_transfer_s2d_count == 2u &&
                   h->smu_last_transfer_table == SMU_TABLE_ID_SMU_METRICS &&
                   h->trap_calls == 0u,
                   "W3B_SMU_READ_METRICS_EXACT_REUSES_ADDR");

            /* TransferTableSmu2Dram failure fails soft and zeroes output. */
            h->smu_reject_msg = PPSMC_MSG_TRANSFER_SMU2DRAM;
            EXPECT(nagi_phx_smu_read_metrics(a, &met) != NAGI_PHX_OK &&
                   met.throttler_status == 0u &&
                   met.current_socket_power_mw == 0u &&
                   h->trap_calls == 0u,
                   "W3B_SMU_READ_METRICS_TRANSFER_REJECT_FAIL_SOFT");
            h->smu_reject_msg = 0u;

            /* NULL argument guards. */
            EXPECT(nagi_phx_smu_read_dpm_clocks(a, NULL) == NAGI_PHX_ERR_INVALID &&
                   nagi_phx_smu_read_dpm_clocks(NULL, &dpm) == NAGI_PHX_ERR_INVALID &&
                   nagi_phx_smu_read_metrics(a, NULL) == NAGI_PHX_ERR_INVALID &&
                   nagi_phx_smu_read_metrics(NULL, &met) == NAGI_PHX_ERR_INVALID &&
                   nagi_phx_smu_read_metrics_full(a, NULL, NULL) == NAGI_PHX_ERR_INVALID &&
                   nagi_phx_smu_read_metrics_full(NULL, &met, NULL) == NAGI_PHX_ERR_INVALID,
                   "W3B_SMU_TABLES_NULL_REJECTED");

            /* Full 160-byte metrics read (both, full-only, basic-only) + 5 s raw 160 B hex dump gate. */
            {
                NagiPhxSmuMetrics met2;
                NagiPhxSmuMetricsFull full;
                uint32_t s2d_before = h->smu_transfer_s2d_count;
                uint32_t hdr_before = h->smu_raw160_hdr_count;
                uint32_t line_before = h->smu_raw160_line_count;

                /* Already dumped #1 on the earlier read_metrics (< 5 s ago): immediate full read MUST NOT re-dump. */
                EXPECT(hdr_before == 1u && line_before == 5u && !h->saw_overlong_raw160_log &&
                       strncmp(h->last_smu_raw160_hdr, "smu raw160 #1:", 14u) == 0 &&
                       strncmp(h->last_smu_raw160_lines[0], "smu r+000: 04B00991 01900258", 28u) == 0 &&
                       strncmp(h->last_smu_raw160_lines[1], "smu r+032:", 10u) == 0 &&
                       strncmp(h->last_smu_raw160_lines[2], "smu r+064:", 10u) == 0 &&
                       strncmp(h->last_smu_raw160_lines[3], "smu r+096:", 10u) == 0 &&
                       strncmp(h->last_smu_raw160_lines[4], "smu r+128:", 10u) == 0 &&
                       strstr(h->last_smu_raw160_lines[4], "000003E8") != NULL,
                       "PHX_3C_RAW160_INITIAL_DUMP_FORMAT_OK");

                /* Both outputs populated in ONE DMA transfer; rate limit suppresses dump < 5 s. */
                EXPECT(nagi_phx_smu_read_metrics_full(a, &met2, &full) == NAGI_PHX_OK &&
                       h->smu_transfer_s2d_count == s2d_before + 1u &&
                       h->smu_raw160_hdr_count == 1u &&
                       h->smu_raw160_line_count == 5u &&
                       met2.gfxclk_mhz == 2449u &&
                       met2.metrics_counter == 1000u &&
                       full.gfxclk_mhz == 2449u &&
                       full.socclk_mhz == 1200u &&
                       full.vclk_mhz == 600u &&
                       full.dclk_mhz == 400u &&
                       full.memclk_mhz == 3200u &&
                       full.gfx_activity_centi == 9850u &&
                       full.uvd_activity_centi == 250u &&
                       full.voltage_mv[0] == 910u && full.voltage_mv[1] == 850u &&
                       full.current_ma[0] == 13500u && full.current_ma[1] == 5100u &&
                       full.power_mw[0] == 12345u && full.power_mw[1] == 4321u &&
                       full.core_frequency_mhz[0] == 3400u && full.core_frequency_mhz[1] == 3500u &&
                       full.core_power_mw[0] == 1800u && full.core_power_mw[1] == 1900u &&
                       full.core_temperature_centi_c[0] == 6100u && full.core_temperature_centi_c[1] == 6200u &&
                       full.l3_frequency_mhz == 3300u && full.l3_temperature_centi_c == 5900u &&
                       full.gfx_temp_centi_c == 7425u && full.soc_temp_centi_c == 6800u &&
                       full.throttler_status == 0x0005u && full.current_socket_power_mw == 30150u &&
                       full.stapm_opn_limit_w == 30u && full.stapm_current_limit_w == 25u &&
                       full.apu_power_mw == 28900u &&
                       full.vdd_tdc_value_ma == 25000u && full.soc_tdc_value_ma == 12000u &&
                       full.vdd_edc_value_ma == 40000u && full.soc_edc_value_ma == 18000u &&
                       full.infra_cpu_max_freq_mhz == 5100u && full.infra_gfx_max_freq_mhz == 2700u &&
                       full.skin_temp_centi_c == 4100u && full.cur_temp_centi_c == 6700u &&
                       full.filter_alpha_value == 128u &&
                       full.avg_gfxclk_mhz == 2430u && full.avg_fclk_mhz == 1800u &&
                       full.avg_gfx_activity_centi == 9000u && full.avg_socclk_mhz == 1150u &&
                       full.avg_vclk_mhz == 580u && full.avg_vcn_activity_centi == 210u &&
                       full.avg_socket_power_mw == 29500u && full.avg_core_power_mw == 14000u &&
                       full.avg_core_c0_residency[0] == 85u && full.avg_core_c0_residency[1] == 90u &&
                       full.metrics_counter == 1000u &&
                       h->trap_calls == 0u,
                       "PHX_3C_SMU_READ_METRICS_FULL_BOTH_AND_RATELIMIT");

                /* Advance monotonic clock by >= 5 s: full-only call emits raw160 #2 (1 header + 5 lines). */
                h->fake_ns += 5000000000ULL;
                EXPECT(nagi_phx_smu_read_metrics_full(a, NULL, &full) == NAGI_PHX_OK &&
                       full.power_mw[0] == 12345u && full.power_mw[1] == 4321u &&
                       h->smu_raw160_hdr_count == 2u &&
                       h->smu_raw160_line_count == 10u &&
                       !h->saw_overlong_raw160_log &&
                       strncmp(h->last_smu_raw160_hdr, "smu raw160 #2:", 14u) == 0,
                       "PHX_3C_SMU_READ_METRICS_FULL_ONLY_AND_5S_DUMP2");

                /* Basic-only call succeeds and stays rate-limited (< 5 s since #2). */
                EXPECT(nagi_phx_smu_read_metrics_full(a, &met2, NULL) == NAGI_PHX_OK &&
                       met2.gfxclk_mhz == 2449u &&
                       h->smu_raw160_hdr_count == 2u &&
                       h->smu_raw160_line_count == 10u,
                       "PHX_3C_SMU_READ_METRICS_BASIC_ONLY_RATELIMITED");
            }
        }

        /* Invalid parameter & IRQL guard. */
        EXPECT(nagi_phx_smu_read_clocks(a, NULL) == NAGI_PHX_ERR_INVALID &&
               nagi_phx_smu_read_clocks(NULL, &clk) == NAGI_PHX_ERR_INVALID,
               "W1_SMU_READ_CLOCKS_NULL_REJECTED");
        h->irql = NAGI_PHX_IRQL_DISPATCH;
        EXPECT(nagi_phx_smu_read_clocks(a, &clk) == NAGI_PHX_ERR_IRQL,
               "W1_SMU_READ_CLOCKS_DISPATCH_REJECTED");
        EXPECT(nagi_phx_smu_read_clocks_fast(a, &clk) == NAGI_PHX_ERR_IRQL,
               "W2_SMU_READ_CLOCKS_FAST_DISPATCH_REJECTED");
        {
            NagiPhxSmuDpmClocks dpm;
            NagiPhxSmuMetrics met;
            EXPECT(nagi_phx_smu_read_dpm_clocks(a, &dpm) == NAGI_PHX_ERR_IRQL &&
                   nagi_phx_smu_read_metrics(a, &met) == NAGI_PHX_ERR_IRQL,
                   "W3B_SMU_TABLES_DISPATCH_REJECTED");
        }
        EXPECT(nagi_phx_smu_set_workload_3d(a, true) == NAGI_PHX_ERR_IRQL,
               "W2_SMU_WORKLOAD_3D_DISPATCH_REJECTED");
        h->irql = NAGI_PHX_IRQL_PASSIVE;
        h->trap_calls = 0u; /* Clear intentional IRQL trap */
    }

    EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK, "W1_STOP_OK");

    /* Stopped adapter rejects SMU clock/table reads and workload_3d with zero MMIO. */
    {
        NagiPhxSmuClocks clk;
        NagiPhxSmuDpmClocks dpm;
        NagiPhxSmuMetrics met;
        uint32_t r0 = h->mmio_reads, w0 = h->mmio_writes;
        EXPECT(nagi_phx_smu_read_clocks(a, &clk) == NAGI_PHX_ERR_NOT_READY &&
               nagi_phx_smu_read_clocks_fast(a, &clk) == NAGI_PHX_ERR_NOT_READY &&
               nagi_phx_smu_read_dpm_clocks(a, &dpm) == NAGI_PHX_ERR_NOT_READY &&
               nagi_phx_smu_read_metrics(a, &met) == NAGI_PHX_ERR_NOT_READY &&
               nagi_phx_smu_set_workload_3d(a, true) == NAGI_PHX_ERR_NOT_READY &&
               h->mmio_reads == r0 && h->mmio_writes == w0 && clk.valid_mask == 0u,
               "W1_SMU_READ_CLOCKS_STOPPED_ZERO_MMIO");
    }

    /* Restart after stop re-programs SetDriverDramAddrHigh/Low cleanly without allocating a second BO. */
    {
        NagiPhxSmuMetrics met;
        uint32_t hi_before = h->smu_set_dram_hi_count;
        uint32_t lo_before = h->smu_set_dram_lo_count;
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK, "W3B_RESTART_OK");
        EXPECT(nagi_phx_smu_read_metrics(a, &met) == NAGI_PHX_OK &&
               h->smu_set_dram_hi_count == hi_before + 1u &&
               h->smu_set_dram_lo_count == lo_before + 1u &&
               met.throttler_status == 0x0005u &&
               h->trap_calls == 0u,
               "W3B_SMU_RESTART_REPROGRAMS_DRAM_ADDR");
        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK, "W3B_RESTART_STOP_OK");
    }

    nagi_phx_adapter_destroy(a);
    EXPECT(host_has_zero_leaks(h), "W1_ZERO_HOST_LEAKS");
    free(h);
}

static void test_m5_wave3c_runtime_gfxoff(void)
{
    M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
    NagiPhxHostOps ops;
    NagiPhxInventory inv;
    NagiPhxAdapter *a = NULL;
    NagiPhxStatus st;
    NagiPhxAcquireJournal j;
    NagiPhxIbDesc ib = { 0x000000F40D000000ULL, 16u, 0u };
    uint32_t seq = 0u;

    init_m5_host(h, &ops, 140u, 0u);
    h->smu_mock_gfxclk_mhz = 1600u;
    h->smu_mock_fclk_mhz = 1200u;
    h->smu_mock_dpm_mask = 0x000000000000FFFFULL;
    h->smu_mock_sock_power_mw = 8500u;
    h->smu_mock_apu_power_mw = 6200u;
    h->smu_mock_stapm_opn_w = 30u;
    h->smu_mock_stapm_cur_w = 28u;
    h->smu_mock_gfx_temp_centi = 5100u;
    h->smu_mock_infra_gfx_max_mhz = 2700u;
    make_m5_inventory(&inv, 0u);

    EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL, "W3C_CREATE_OK");
    h->self_adapter = a;

    /* 1. order_start -> gfx_off_control(true) (1 -> 0, AllowGfxOff) ->
     *    queue_submit (0 GC MMIO) -> smu_read_metrics (0 GC MMIO) ->
     *    queue_reset_legacy (DisallowGfxOff -> reset -> AllowGfxOff) ->
     *    order_stop (automatically sends DisallowGfxOff BEFORE touching GC/MES/GFXHUB!). */
    EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK && h->trap_calls == 0u, "W3C_START1_OK");
    EXPECT(nagi_phx_get_status(a, &st) == NAGI_PHX_OK &&
           st.gfxoff_refcount == 1u &&
           st.gfx_power_state == NAGI_PHX_GFX_POWER_ON,
           "W3C_BOOT_HOLDS_GFXOFF_REFCOUNT_1");

    {
        uint32_t smu_before = h->smu_msg_count;
        /* H1 negative: if SMU rejects AllowGfxOff, power state MUST roll back to POWER_ON
         * and gfxoff_refcount MUST stay 1 so caller can retry without underflow! */
        h->smu_reject_msg = PPSMC_MSG_ALLOW_GFXOFF;
        EXPECT(nagi_phx_gfx_off_control(a, true) != NAGI_PHX_OK &&
               nagi_phx_get_status(a, &st) == NAGI_PHX_OK &&
               st.gfxoff_refcount == 1u &&
               st.gfx_power_state == NAGI_PHX_GFX_POWER_ON &&
               h->trap_calls == 0u,
               "W3C_H1_ALLOW_GFXOFF_FAIL_RESTORES_POWER_ON_AND_REFCOUNT_1");
        h->smu_reject_msg = 0u;

        smu_before = h->smu_msg_count;
        EXPECT(nagi_phx_gfx_off_control(a, true) == NAGI_PHX_OK &&
               h->smu_msg_count == smu_before + 1u &&
               h->smu_msgs[smu_before] == PPSMC_MSG_ALLOW_GFXOFF &&
               nagi_phx_get_status(a, &st) == NAGI_PHX_OK &&
               st.gfxoff_refcount == 0u &&
               st.gfx_power_state == NAGI_PHX_GFX_POWER_GFXOFF &&
               h->trap_calls == 0u,
               "W3C_ENABLE_RUNTIME_GFXOFF_REFCOUNT_1_TO_0_ALLOW_MSG");
    }

    /* queue_submit (GFX + Compute + SDMA) succeeds with GFXOFF allowed & ZERO GC MMIO! */
    {
        uint32_t gc_before = h->gc_mmio_accesses;
        uint32_t smu_before = h->smu_msg_count;
        EXPECT(nagi_phx_queue_submit_ibs_ex(a, NAGI_PHX_QUEUE_GFX, 1u, 0ULL, &ib, 1u, 0u, &seq) == NAGI_PHX_OK &&
               nagi_phx_queue_submit_ibs_ex(a, NAGI_PHX_QUEUE_COMPUTE, 2u, 0ULL, &ib, 1u, 0u, &seq) == NAGI_PHX_OK &&
               nagi_phx_queue_submit_ibs_ex(a, NAGI_PHX_QUEUE_SDMA, 0u, 0ULL, &ib, 1u, 0u, &seq) == NAGI_PHX_OK &&
               h->gc_mmio_accesses == gc_before &&
               h->smu_msg_count == smu_before &&
               h->trap_calls == 0u,
               "W3C_SUBMIT_WITH_GFXOFF_ALLOWED_ZERO_GC_MMIO");
    }

    /* smu_read_clocks + smu_read_metrics succeed with GFXOFF allowed & ZERO GC MMIO! */
    {
        NagiPhxSmuClocks clk;
        NagiPhxSmuMetrics met;
        uint32_t gc_before = h->gc_mmio_accesses;
        EXPECT(nagi_phx_smu_read_clocks_fast(a, &clk) == NAGI_PHX_OK &&
               clk.gfxclk_mhz == 1600u && clk.fclk_mhz == 1200u &&
               nagi_phx_smu_read_metrics(a, &met) == NAGI_PHX_OK &&
               met.current_socket_power_mw == 8500u &&
               met.apu_power_mw == 6200u &&
               h->gc_mmio_accesses == gc_before &&
               h->trap_calls == 0u,
               "W3C_SMU_METRICS_WITH_GFXOFF_ALLOWED_ZERO_GC_MMIO");
    }

    /* queue_reset_legacy (KGQ & KCQ) brackets MES/MMIO reset with DisallowGfxOff -> AllowGfxOff! */
    {
        uint32_t smu_before = h->smu_msg_count;
        EXPECT(nagi_phx_queue_reset_legacy(a, NAGI_PHX_QUEUE_GFX, 1u) == NAGI_PHX_OK &&
               h->smu_msg_count == smu_before + 2u &&
               h->smu_msgs[smu_before] == PPSMC_MSG_DISALLOW_GFXOFF &&
               h->smu_msgs[smu_before + 1u] == PPSMC_MSG_ALLOW_GFXOFF &&
               nagi_phx_get_status(a, &st) == NAGI_PHX_OK &&
               st.gfxoff_refcount == 0u &&
               st.gfx_power_state == NAGI_PHX_GFX_POWER_GFXOFF &&
               h->trap_calls == 0u,
               "W3C_QUEUE_RESET_KGQ_BRACKETS_GFXOFF");

        smu_before = h->smu_msg_count;
        EXPECT(nagi_phx_queue_reset_legacy(a, NAGI_PHX_QUEUE_COMPUTE, 2u) == NAGI_PHX_OK &&
               h->smu_msg_count == smu_before + 2u &&
               h->smu_msgs[smu_before] == PPSMC_MSG_DISALLOW_GFXOFF &&
               h->smu_msgs[smu_before + 1u] == PPSMC_MSG_ALLOW_GFXOFF &&
               nagi_phx_get_status(a, &st) == NAGI_PHX_OK &&
               st.gfxoff_refcount == 0u &&
               st.gfx_power_state == NAGI_PHX_GFX_POWER_GFXOFF &&
               h->trap_calls == 0u,
               "W3C_QUEUE_RESET_KCQ_BRACKETS_GFXOFF");
    }

    /* order_stop from POWER_GFXOFF MUST send DisallowGfxOff BEFORE PrepareMp1ForUnload & unwind GC cleanly! */
    {
        uint32_t smu_before = h->smu_msg_count;
        int idx_dis = -1, idx_unload = -1;
        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK &&
               h->trap_calls == 0u &&
               nagi_phx_get_journal(a, &j) == NAGI_PHX_OK &&
               j.unwind_failed_mask == 0u &&
               !j.same_boot_rebind_forbidden &&
               nagi_phx_get_status(a, &st) == NAGI_PHX_OK &&
               !st.started && st.gfxoff_refcount == 0u &&
               nagi_phx_confirm_gpu_halt(a) == NAGI_PHX_OK,
               "W3C_ORDER_STOP_FROM_GFXOFF_CLEAN");
        for (uint32_t i = smu_before; i < h->smu_msg_count; i++) {
            if (h->smu_msgs[i] == PPSMC_MSG_DISALLOW_GFXOFF && idx_dis < 0) idx_dis = (int)i;
            if (h->smu_msgs[i] == PPSMC_MSG_PREPARE_MP1_UNLOAD && idx_unload < 0) idx_unload = (int)i;
        }
        EXPECT(idx_dis >= 0 && idx_unload > idx_dis,
               "W3C_ORDER_STOP_DISALLOW_GFXOFF_BEFORE_MP1_UNLOAD");
    }

    /* 2. Restart -> gfx_off_control(true) -> mode2_reset:
     *    MUST send DisallowGfxOff BEFORE GfxDeviceDriverReset, reset refcount to 0 cleanly! */
    EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK && h->trap_calls == 0u, "W3C_START2_OK");
    EXPECT(nagi_phx_gfx_off_control(a, true) == NAGI_PHX_OK &&
           nagi_phx_get_status(a, &st) == NAGI_PHX_OK &&
           st.gfxoff_refcount == 0u && st.gfx_power_state == NAGI_PHX_GFX_POWER_GFXOFF,
           "W3C_START2_GFXOFF_ALLOWED");
    {
        uint32_t smu_before = h->smu_msg_count;
        int idx_dis = -1, idx_m2 = -1;
        uint32_t gc_before_stop = 0u;
        EXPECT(nagi_phx_order_mode2_reset(a) == NAGI_PHX_OK &&
               h->trap_calls == 0u &&
               nagi_phx_get_status(a, &st) == NAGI_PHX_OK &&
               !st.started && !st.trapped &&
               st.gfxoff_refcount == 0u &&
               st.gfx_power_state == NAGI_PHX_GFX_POWER_UNKNOWN,
               "W3C_MODE2_RESET_FROM_GFXOFF_OK");
        for (uint32_t i = smu_before; i < h->smu_msg_count; i++) {
            if (h->smu_msgs[i] == PPSMC_MSG_DISALLOW_GFXOFF && idx_dis < 0) idx_dis = (int)i;
            if (h->smu_msgs[i] == PPSMC_MSG_GFX_DRIVER_RESET && idx_m2 < 0) idx_m2 = (int)i;
        }
        EXPECT(idx_dis >= 0 && idx_m2 > idx_dis,
               "W3C_MODE2_RESET_SENDS_DISALLOW_GFXOFF_BEFORE_RESET");

        /* Post-Mode2 order_stop touches ZERO GC MMIO and confirms halt cleanly. */
        gc_before_stop = h->gc_mmio_accesses;
        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK &&
               h->gc_mmio_accesses == gc_before_stop &&
               nagi_phx_confirm_gpu_halt(a) == NAGI_PHX_OK,
               "W3C_POST_MODE2_STOP_ZERO_GC_MMIO");
    }

    /* 3. Restart -> gfx_off_control(true) -> s0ix_enter -> s0ix_exit:
     *    ZERO duplicate AllowGfxOff on s0ix_enter, DisallowGfxOff + refcount=1 on s0ix_exit! */
    EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK && h->trap_calls == 0u, "W3C_START3_OK");
    EXPECT(nagi_phx_gfx_off_control(a, true) == NAGI_PHX_OK &&
           nagi_phx_get_status(a, &st) == NAGI_PHX_OK &&
           st.gfxoff_refcount == 0u && st.gfx_power_state == NAGI_PHX_GFX_POWER_GFXOFF,
           "W3C_START3_GFXOFF_ALLOWED");
    {
        uint32_t smu_before = h->smu_msg_count;
        EXPECT(nagi_phx_order_modern_standby_enter(a) == NAGI_PHX_OK &&
               h->smu_msg_count == smu_before &&
               h->trap_calls == 0u &&
               nagi_phx_get_status(a, &st) == NAGI_PHX_OK &&
               st.gfxoff_refcount == 0u &&
               st.gfx_power_state == NAGI_PHX_GFX_POWER_MODERN_S0IX,
               "W3C_S0IX_ENTER_FROM_GFXOFF_NO_DOUBLE_ALLOW");

        smu_before = h->smu_msg_count;
        EXPECT(nagi_phx_order_modern_standby_exit(a) == NAGI_PHX_OK &&
               h->smu_msg_count == smu_before + 1u &&
               h->smu_msgs[smu_before] == PPSMC_MSG_DISALLOW_GFXOFF &&
               h->trap_calls == 0u &&
               nagi_phx_get_status(a, &st) == NAGI_PHX_OK &&
               st.gfxoff_refcount == 1u &&
               st.gfx_power_state == NAGI_PHX_GFX_POWER_UNKNOWN,
               "W3C_S0IX_EXIT_DISALLOWS_AND_SETS_REFCOUNT_1");

        /* Re-verify POWER_ON and symmetrically re-allow GFXOFF without underflow. */
        EXPECT(nagi_phx_gfx_set_power_state(a, NAGI_PHX_GFX_POWER_ON) == NAGI_PHX_OK &&
               nagi_phx_gfx_off_control(a, true) == NAGI_PHX_OK &&
               nagi_phx_get_status(a, &st) == NAGI_PHX_OK &&
               st.gfxoff_refcount == 0u &&
               st.gfx_power_state == NAGI_PHX_GFX_POWER_GFXOFF &&
               h->trap_calls == 0u,
               "W3C_S0IX_EXIT_CLEAN_REALLOW_GFXOFF");

        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK &&
               nagi_phx_confirm_gpu_halt(a) == NAGI_PHX_OK &&
               h->trap_calls == 0u,
               "W3C_START3_CLEAN_STOP");
    }

    /* 4. Negative underflow guard (separate start epoch so intentional trap never blocks
     *    earlier positive tests): a second AllowGfxOff at refcount == 0 MUST still trap! */
    EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK &&
           nagi_phx_gfx_off_control(a, true) == NAGI_PHX_OK &&
           h->trap_calls == 0u,
           "W3C_START4_UNDERFLOW_SETUP");
    EXPECT(nagi_phx_gfx_off_control(a, true) == NAGI_PHX_ERR_INVALID &&
           h->trap_calls == 1u,
           "W3C_NEG_GFXOFF_DOUBLE_ALLOW_UNDERFLOW_TRAPS");
    h->trap_calls = 0u;
    EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK &&
           nagi_phx_confirm_gpu_halt(a) == NAGI_PHX_OK,
           "W3C_START4_CLEAN_STOP");

    /* 5. Negative fail-closed check: if SMU rejects DisallowGfxOff during order_stop from
     *    POWER_GFXOFF, order_stop MUST touch ZERO GC MMIO and quarantine GC DMA BOs! */
    EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK &&
           nagi_phx_gfx_off_control(a, true) == NAGI_PHX_OK &&
           h->trap_calls == 0u,
           "W3C_START5_GFXOFF_ALLOWED");
    {
        uint32_t gc_before = h->gc_mmio_accesses;
        h->smu_reject_msg = PPSMC_MSG_DISALLOW_GFXOFF;
        int stop_rc = nagi_phx_order_stop(a);
        h->smu_reject_msg = 0u;
        EXPECT(stop_rc != NAGI_PHX_OK &&
               h->gc_mmio_accesses == gc_before &&
               nagi_phx_get_journal(a, &j) == NAGI_PHX_OK &&
               j.same_boot_rebind_forbidden &&
               nagi_phx_confirm_gpu_halt(a) == NAGI_PHX_OK,
               "W3C_NEG_STOP_DISALLOW_FAIL_ZERO_GC_MMIO_AND_QUARANTINE");
    }

    nagi_phx_adapter_destroy(a);
    EXPECT(host_has_zero_leaks(h), "W3C_ZERO_HOST_LEAKS");
    free(h);

    /* 6. M1 regression: mode2_reset with DisallowGfxOff failure MUST NOT clobber
     *    POWER_GFXOFF -> POWER_UNKNOWN and MUST NOT issue Mode 2 reset; subsequent
     *    order_stop MUST fail closed with ZERO GC MMIO and quarantine GC DMA BOs! */
    {
        M5Host *hm = (M5Host *)calloc(1u, sizeof(M5Host));
        NagiPhxHostOps opsm;
        NagiPhxInventory invm;
        NagiPhxAdapter *am = NULL;
        NagiPhxStatus stm;
        NagiPhxAcquireJournal jm;
        uint32_t smu_before = 0u, gc_before = 0u;
        bool sent_mode2 = false;
        int m2_rc, stop_rc;

        init_m5_host(hm, &opsm, 141u, 0u);
        make_m5_inventory(&invm, 0u);
        EXPECT(nagi_phx_adapter_create(&invm, &opsm, &am) == NAGI_PHX_OK && am != NULL,
               "W3C_M1_CREATE_OK");
        hm->self_adapter = am;
        EXPECT(nagi_phx_order_start(am) == NAGI_PHX_OK &&
               nagi_phx_gfx_off_control(am, true) == NAGI_PHX_OK &&
               hm->trap_calls == 0u,
               "W3C_M1_START_AND_GFXOFF_OK");

        smu_before = hm->smu_msg_count;
        hm->smu_reject_msg = PPSMC_MSG_DISALLOW_GFXOFF;
        m2_rc = nagi_phx_order_mode2_reset(am);
        for (uint32_t i = smu_before; i < hm->smu_msg_count; i++) {
            if (hm->smu_msgs[i] == PPSMC_MSG_GFX_DRIVER_RESET) {
                sent_mode2 = true;
            }
        }
        EXPECT(m2_rc != NAGI_PHX_OK &&
               !sent_mode2 &&
               nagi_phx_get_status(am, &stm) == NAGI_PHX_OK &&
               stm.gfx_power_state == NAGI_PHX_GFX_POWER_GFXOFF &&
               !stm.started && stm.gfxoff_refcount == 0u,
               "W3C_M1_MODE2_DISALLOW_FAIL_PRESERVES_GFXOFF_NO_RESET");

        gc_before = hm->gc_mmio_accesses;
        stop_rc = nagi_phx_order_stop(am);
        hm->smu_reject_msg = 0u;
        EXPECT(stop_rc != NAGI_PHX_OK &&
               hm->gc_mmio_accesses == gc_before &&
               nagi_phx_get_journal(am, &jm) == NAGI_PHX_OK &&
               jm.same_boot_rebind_forbidden &&
               nagi_phx_confirm_gpu_halt(am) == NAGI_PHX_OK,
               "W3C_M1_POST_FAILED_MODE2_STOP_ZERO_GC_MMIO_AND_QUARANTINE");

        nagi_phx_adapter_destroy(am);
        EXPECT(host_has_zero_leaks(hm), "W3C_M1_ZERO_HOST_LEAKS");
        free(hm);
    }

    /* 7. M1 regression: order_stop when power state is POWER_UNKNOWN (without
     *    mode2_reset_halted_gc) MUST fail closed with ZERO GC MMIO and quarantine GC BOs! */
    {
        M5Host *hu = (M5Host *)calloc(1u, sizeof(M5Host));
        NagiPhxHostOps opsu;
        NagiPhxInventory invu;
        NagiPhxAdapter *au = NULL;
        NagiPhxAcquireJournal ju;
        uint32_t gc_before = 0u;
        int stop_rc;

        init_m5_host(hu, &opsu, 142u, 0u);
        make_m5_inventory(&invu, 0u);
        EXPECT(nagi_phx_adapter_create(&invu, &opsu, &au) == NAGI_PHX_OK && au != NULL,
               "W3C_M1_UNK_CREATE_OK");
        hu->self_adapter = au;
        EXPECT(nagi_phx_order_start(au) == NAGI_PHX_OK &&
               nagi_phx_gfx_set_power_state(au, NAGI_PHX_GFX_POWER_UNKNOWN) == NAGI_PHX_OK &&
               hu->trap_calls == 0u,
               "W3C_M1_UNK_SETUP_OK");

        gc_before = hu->gc_mmio_accesses;
        stop_rc = nagi_phx_order_stop(au);
        EXPECT(stop_rc != NAGI_PHX_OK &&
               hu->gc_mmio_accesses == gc_before &&
               nagi_phx_get_journal(au, &ju) == NAGI_PHX_OK &&
               ju.same_boot_rebind_forbidden &&
               nagi_phx_confirm_gpu_halt(au) == NAGI_PHX_OK,
               "W3C_M1_UNKNOWN_POWER_STOP_FAILS_CLOSED_ZERO_GC_MMIO");

        nagi_phx_adapter_destroy(au);
        EXPECT(host_has_zero_leaks(hu), "W3C_M1_UNK_ZERO_HOST_LEAKS");
        free(hu);
    }
}

/* Wave 3d: SMU 13.0.4 AUTO DPM frequency range unlock (GFXCLK/FCLK/SOCCLK)
 * using hardware-reported TABLE_DPMCLOCKS bounds via imported MIT smu_v13_0_4_ppt.c. */
static void test_m5_wave3d_smu_unlock_auto_dpm(void)
{
    M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
    NagiPhxHostOps ops;
    NagiPhxInventory inv;
    NagiPhxAdapter *a = NULL;
    NagiPhxSmuDpmUnlockResult res;
    uint32_t smu_before;
    uint32_t i;

    init_m5_host(h, &ops, 145u, 0u);
    make_m5_inventory(&inv, 0u);
    EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL,
           "W3D_CREATE_OK");
    h->self_adapter = a;

    /* Refused before start & on invalid adapter. */
    EXPECT(nagi_phx_smu_unlock_auto_dpm(NULL, &res) == NAGI_PHX_ERR_INVALID,
           "W3D_NULL_ADAPTER_INVALID");
    EXPECT(nagi_phx_smu_unlock_auto_dpm(a, &res) == NAGI_PHX_ERR_NOT_READY,
           "W3D_STOPPED_NOT_READY");

    EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK && h->trap_calls == 0u,
           "W3D_START_OK");

    /* 1. Happy path: TABLE_DPMCLOCKS has GFX 800..2700, FCLK 400..1800, SOC 400..1200.
     *    Must emit exact Linux AUTO sequence: SetHardMinGfxClk(800), SetSoftMaxGfxClk(2700),
     *    SetHardMinFclkByFreq(400), SetSoftMaxFclkByFreq(1800),
     *    SetHardMinSocclkByFreq(400), SetSoftMaxSocclkByFreq(1200). */
    smu_before = h->smu_msg_count;
    memset(&res, 0, sizeof(res));
    EXPECT(nagi_phx_smu_unlock_auto_dpm(a, &res) == NAGI_PHX_OK &&
           res.unlocked_mask == (NAGI_PHX_SMU_DPM_UNLOCK_GFXCLK |
                                 NAGI_PHX_SMU_DPM_UNLOCK_FCLK |
                                 NAGI_PHX_SMU_DPM_UNLOCK_SOCCLK) &&
           res.gfxclk_min_mhz == 800u && res.gfxclk_max_mhz == 2700u &&
           res.fclk_min_mhz == 400u && res.fclk_max_mhz == 1800u &&
           res.socclk_min_mhz == 400u && res.socclk_max_mhz == 1200u &&
           res.first_error == 0 && h->trap_calls == 0u,
           "W3D_AUTO_UNLOCK_ALL_3_DOMAINS_OK");

    {
        static const uint32_t kExpMsg[6] = {
            PPSMC_MSG_SET_HARD_MIN_GFXCLK,
            PPSMC_MSG_SET_SOFT_MAX_GFXCLK,
            PPSMC_MSG_SET_HARD_MIN_FCLK,
            PPSMC_MSG_SET_SOFT_MAX_FCLK,
            PPSMC_MSG_SET_HARD_MIN_SOCCLK,
            PPSMC_MSG_SET_SOFT_MAX_SOCCLK
        };
        static const uint32_t kExpArg[6] = { 800u, 2700u, 400u, 1800u, 400u, 1200u };
        uint32_t matched = 0u;
        for (i = smu_before; i < h->smu_msg_count && matched < 6u; i++) {
            if (h->smu_msgs[i] == kExpMsg[matched] && h->smu_msg_args[i] == kExpArg[matched]) {
                matched++;
            }
        }
        EXPECT(matched == 6u, "W3D_EXACT_LINUX_AUTO_SMU_SEQUENCE_AND_ARGS");
    }

    /* 2. out == NULL is accepted cleanly. */
    EXPECT(nagi_phx_smu_unlock_auto_dpm(a, NULL) == NAGI_PHX_OK,
           "W3D_NULL_OUT_ALLOWED");

    /* 3. Partial domain rejection (SOCCLK max rejected): GFXCLK and FCLK still unlock,
     *    returns NAGI_PHX_OK with first_error != 0 and zero traps. */
    h->smu_reject_msg = PPSMC_MSG_SET_SOFT_MAX_SOCCLK;
    memset(&res, 0, sizeof(res));
    EXPECT(nagi_phx_smu_unlock_auto_dpm(a, &res) == NAGI_PHX_OK &&
           res.unlocked_mask == (NAGI_PHX_SMU_DPM_UNLOCK_GFXCLK | NAGI_PHX_SMU_DPM_UNLOCK_FCLK) &&
           res.first_error != 0 && h->trap_calls == 0u,
           "W3D_PARTIAL_SOCCLK_FAIL_STILL_UNLOCKS_GFX_AND_FCLK");
    h->smu_reject_msg = 0u;

    /* 4. Unavailable TABLE_DPMCLOCKS fails soft with ZERO SetHardMin/SetSoftMax writes. */
    smu_before = h->smu_msg_count;
    h->smu_reject_msg = PPSMC_MSG_TRANSFER_SMU2DRAM;
    memset(&res, 0, sizeof(res));
    {
        int rc = nagi_phx_smu_unlock_auto_dpm(a, &res);
        bool any_set = false;
        h->smu_reject_msg = 0u;
        for (i = smu_before; i < h->smu_msg_count; i++) {
            if (h->smu_msgs[i] == PPSMC_MSG_SET_HARD_MIN_GFXCLK ||
                h->smu_msgs[i] == PPSMC_MSG_SET_SOFT_MAX_GFXCLK ||
                h->smu_msgs[i] == PPSMC_MSG_SET_HARD_MIN_FCLK ||
                h->smu_msgs[i] == PPSMC_MSG_SET_SOFT_MAX_FCLK ||
                h->smu_msgs[i] == PPSMC_MSG_SET_HARD_MIN_SOCCLK ||
                h->smu_msgs[i] == PPSMC_MSG_SET_SOFT_MAX_SOCCLK) {
                any_set = true;
            }
        }
        EXPECT(rc != NAGI_PHX_OK && res.unlocked_mask == 0u && !any_set && h->trap_calls == 0u,
               "W3D_UNAVAILABLE_DPMCLOCKS_ZERO_SET_WRITES");
    }

    /* 5. DISPATCH IRQL refused with zero SMU writes (intentional trap; run last). */
    smu_before = h->smu_msg_count;
    h->irql = NAGI_PHX_IRQL_DISPATCH;
    EXPECT(nagi_phx_smu_unlock_auto_dpm(a, &res) == NAGI_PHX_ERR_IRQL &&
           h->smu_msg_count == smu_before,
           "W3D_DISPATCH_IRQL_REFUSED");
    h->irql = NAGI_PHX_IRQL_PASSIVE;

    EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK && nagi_phx_confirm_gpu_halt(a) == NAGI_PHX_OK,
           "W3D_STOP_OK");
    nagi_phx_adapter_destroy(a);
    EXPECT(host_has_zero_leaks(h), "W3D_ZERO_LEAKS");
    free(h);
}

/* Phoenix GC 11.0.1 Linux-parity Clock Gating (CG) + GFX Power Gating (PG):
 * verifies exact cg_flags/pg_flags, Legion Go 512 KiB BAR5+SMN allowlist coverage,
 * activation ordering, gfxoff_refcount invariance, reverse-order UNGATE before hw_fini,
 * partial failure unwind, ATHUB zero-base safety, and bounded telemetry logs. */
static void test_m5_phoenix_cg_pg_parity(void)
{
    static const uint32_t gc_b[3]    = { 0x00001260u, 0x0000A000u, 0x02402C00u };
    static const uint32_t mm_b[3]    = { 0x00013200u, 0x0001A000u, 0x02408800u };
    static const uint32_t hdp_b[2]   = { 0x00000F20u, 0x0240A400u };
    static const uint32_t nbio_b[6]  = { 0x00000000u, 0x00000014u, 0x00000D20u,
                                         0x00010400u, 0x0241B000u, 0x04040000u };
    static const uint32_t oss_b[2]   = { 0x000010A0u, 0x0240A000u };
    static const uint32_t sdma_b[3]  = { 0x00001260u, 0x0000A000u, 0x02402C00u };
    static const uint32_t mp0_b[6]   = { 0x00004000u, 0x00016000u, 0x00DC0000u,
                                         0x00E00000u, 0x00E40000u, 0x0243FC00u };
    static const uint32_t mp1_b[6]   = { 0x00004000u, 0x00016000u, 0x00DC0000u,
                                         0x00E00000u, 0x00E40000u, 0x0243FC00u };
    static const uint32_t smuio_b[4] = { 0x00016800u, 0x00016A00u, 0x00440000u, 0x02401000u };
    static const uint32_t athub_b[3] = { 0x00000C00u, 0x00013300u, 0x02408C00u };
    static const uint32_t dmu_b[5]   = { 0x00000012u, 0x000000C0u, 0x000034C0u,
                                         0x00009000u, 0x02403C00u };
    static const uint32_t vcn_b[2]   = { 0x00007800u, 0x00007E00u };

    /* 1. Full Legion Go 512 KiB BAR5+SMN allowlist + GATE/UNGATE + gfxoff_refcount balance. */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxStatus st;
        NagiPhxAcquireJournal j;
        NagiPhxSmuMetrics met;
        uint32_t cg_lo = 0u, cg_hi = 0u, pg_fl = 0u;
        uint32_t i;
        bool saw_allow_during_start = false;

        init_m5_host(h, &ops, 150u, 0u);
        h->gc_base0    = gc_b[0];
        h->gc_base1    = gc_b[1];
        h->mmhub_base1 = mm_b[1];
        h->athub_base0 = athub_b[0];
        h->hdp_base0   = hdp_b[0];
        h->oss_base0   = oss_b[0];
        h->nbio_base2  = nbio_b[2];
        h->nbio_base5  = nbio_b[5];
        h->mp0_base0   = mp0_b[1];
        h->mp1_base1   = mp1_b[1];

        /* Seed reset/ungated hardware defaults so GATE and UNGATE both flip real bits. */
        h->regs[h->gc_base0 + REG_GC_GB_ADDR_CONFIG] = 0x00000242u;
        h->regs[h->gc_base1 + REG_GC_RLC_CNTL] = 0x00000001u;
        h->regs[h->gc_base1 + REG_GC_RLC_CGTT_MGCG_OVERRIDE] = 0xFFFFFFFFu;
        h->regs[h->gc_base1 + REG_GC_RLC_CGCG_CGLS_CTRL] = 0u;
        h->regs[h->gc_base1 + REG_GC_RLC_PG_CNTL] = 0u;
        h->regs[h->gc_base1 + REG_GC_RLC_PG_DELAY_3] = 0u;
        h->regs[h->mmhub_base1 + REG_MMHUB_ATC_L2_MISC_CG] = 0u;
        h->regs[h->athub_base0 + REG_ATHUB_MISC_CNTL_V3_0_1] = 0u;
        h->regs[h->oss_base0 + REG_OSS_IH_CLK_CTRL] = 0xFFFFFFFFu;
        h->regs[h->hdp_base0 + REG_HDP_CLK_CNTL] = 0xFFFFFFFFu;
        h->regs[h->hdp_base0 + REG_HDP_MEM_POWER_CTRL] = 0u;
        h->regs[h->mp1_base1 + REG_MP1_C2PMSG_90] = 1u;
        h->regs[h->nbio_base2 + REG_NBIO_RCC_STRAP0] = (2u << 24);
        h->pcie_bif0_cpm_val = 0u;
        h->pcie_bif0_cntl2_val = 0u;
        h->pcie_bif0_tx_pwr1_val = 0u;

        make_m5_inventory(&inv, 0u);
        inv.ip_row_count = 0u;
        memset(inv.ip_rows, 0, sizeof(inv.ip_rows));
        add_ip_row(&inv, NAGI_PHX_HWID_GC,     NAGI_PHX_IP_VER(11, 0, 1), 3u, gc_b);
        add_ip_row(&inv, NAGI_PHX_HWID_MMHUB,  NAGI_PHX_IP_VER(3, 0, 1),  3u, mm_b);
        add_ip_row(&inv, NAGI_PHX_HWID_HDP,    NAGI_PHX_IP_VER(5, 2, 1),  2u, hdp_b);
        add_ip_row(&inv, NAGI_PHX_HWID_NBIF,   NAGI_PHX_IP_VER(7, 7, 0),  6u, nbio_b);
        add_ip_row(&inv, NAGI_PHX_HWID_OSSSYS, NAGI_PHX_IP_VER(6, 0, 1),  2u, oss_b);
        add_ip_row(&inv, NAGI_PHX_HWID_SDMA0,  NAGI_PHX_IP_VER(6, 0, 1),  3u, sdma_b);
        add_ip_row(&inv, NAGI_PHX_HWID_MP0,    NAGI_PHX_IP_VER(13, 0, 4), 6u, mp0_b);
        add_ip_row(&inv, NAGI_PHX_HWID_MP1,    NAGI_PHX_IP_VER(13, 0, 4), 6u, mp1_b);
        add_ip_row(&inv, NAGI_PHX_HWID_SMUIO,  NAGI_PHX_IP_VER(13, 0, 7), 4u, smuio_b);
        add_ip_row(&inv, NAGI_PHX_HWID_ATHUB,  NAGI_PHX_IP_VER(3, 0, 1),  3u, athub_b);
        add_ip_row(&inv, NAGI_PHX_HWID_DMU,    NAGI_PHX_IP_VER(3, 1, 4),  5u, dmu_b);
        add_ip_row(&inv, NAGI_PHX_HWID_VCN,    NAGI_PHX_IP_VER(4, 0, 2),  2u, vcn_b);
        inv.bar5_mmio_len = 0x00080000ULL;

        h->strict_legion_allowlist = true;
        h->strict_inv = &inv;
        h->record_cg_pg_order = true;

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL,
               "CGPG_CREATE_OK");
        h->self_adapter = a;

        /* Verify exact Linux soc21.c:618-637 Phoenix CG/PG flags (excluding VCN/JPEG). */
        EXPECT(nagi_phx_check_m5_runtime(a, "get_cg_pg_flags", 0u, 0u, &cg_lo) == NAGI_PHX_OK &&
               nagi_phx_check_m5_runtime(a, "get_cg_pg_flags", 1u, 0u, &cg_hi) == NAGI_PHX_OK &&
               nagi_phx_check_m5_runtime(a, "get_cg_pg_flags", 2u, 0u, &pg_fl) == NAGI_PHX_OK &&
               cg_lo == 0xB809930Du && cg_hi == 0x00000003u && pg_fl == 0x00000001u,
               "CGPG_EXACT_LINUX_FLAGS_ZERO_VCN_JPEG");

        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK &&
               h->trap_calls == 0u &&
               h->strict_bar5_denials == 0u &&
               h->strict_smn_denials == 0u,
               "CGPG_START_OK_STRICT_BAR5_AND_SMN_ALLOWLIST");

        /* Strict gfxoff_refcount == 1 invariance and ZERO premature AllowGfxOff during start! */
        for (i = 0u; i < h->smu_msg_count; i++) {
            if (h->smu_msgs[i] == PPSMC_MSG_ALLOW_GFXOFF) {
                saw_allow_during_start = true;
            }
        }
        EXPECT(nagi_phx_get_status(a, &st) == NAGI_PHX_OK &&
               st.gfxoff_refcount == 1u &&
               st.gfx_power_state == NAGI_PHX_GFX_POWER_ON &&
               !saw_allow_during_start,
               "CGPG_GFXOFF_REFCOUNT_1_INVARIANT_NO_PREMATURE_ALLOW");

        EXPECT(nagi_phx_get_journal(a, &j) == NAGI_PHX_OK &&
               j.acquire_count == (uint32_t)NAGI_PHX_STEP_VCN &&
               j.acquired_mask == ((1u << NAGI_PHX_STEP_VCN) - 1u) &&
               j.last_substage_step == (int32_t)NAGI_PHX_STEP_SDMA &&
               j.last_substage_mask == 0x1Fu,
               "CGPG_JOURNAL_ALL_5_SUBSTAGES_ACQUIRED");

        /* Verify exact forward activation order: SOC21 -> GMC -> IH -> GC_CG -> GC_PG. */
        EXPECT(h->cg_pg_order_count == 5u &&
               h->cg_pg_order_log[0] == M5_EV_SOC21_CG &&
               h->cg_pg_order_log[1] == M5_EV_GMC_CG &&
               h->cg_pg_order_log[2] == M5_EV_IH_CG &&
               h->cg_pg_order_log[3] == M5_EV_GC_CG &&
               h->cg_pg_order_log[4] == M5_EV_GC_PG,
               "CGPG_EXACT_FORWARD_GATE_ORDER");

        /* Verify every gated block's register bits actually flipped on GATE. */
        EXPECT((h->regs[h->gc_base1 + REG_GC_RLC_CGTT_MGCG_OVERRIDE] & 0xFFFFFFFFu) != 0xFFFFFFFFu &&
               (h->regs[h->gc_base1 + REG_GC_RLC_CGCG_CGLS_CTRL] & 0x3u) == 0x3u &&
               (h->regs[h->gc_base1 + REG_GC_RLC_PG_CNTL] & 0x1u) == 0x1u &&
               h->regs[h->gc_base1 + REG_GC_RLC_PG_DELAY_3] == 0x1388u,
               "CGPG_GC_CG_AND_PG_REGISTERS_GATED");
        EXPECT((h->regs[h->mmhub_base1 + REG_MMHUB_ATC_L2_MISC_CG] & 0x000C0000u) == 0x000C0000u &&
               (h->regs[h->athub_base0 + REG_ATHUB_MISC_CNTL_V3_0_1] & 0x000000C0u) == 0x000000C0u &&
               h->regs[h->oss_base0 + REG_OSS_IH_CLK_CTRL] != 0xFFFFFFFFu &&
               h->regs[h->hdp_base0 + REG_HDP_CLK_CNTL] != 0xFFFFFFFFu &&
               h->regs[h->hdp_base0 + REG_HDP_MEM_POWER_CTRL] != 0u &&
               h->pcie_bif0_cpm_val != 0u &&
               h->pcie_bif0_cntl2_val != 0u &&
               h->pcie_bif0_tx_pwr1_val != 0u,
               "CGPG_MMHUB_ATHUB_IH_HDP_NBIO_SMN_GATED");

        /* Verify bounded pre/post RLC snapshot logs and SMU metrics detail log. */
        EXPECT(nagi_phx_smu_read_metrics(a, &met) == NAGI_PHX_OK &&
               h->saw_cgpg_pre_log &&
               h->saw_cgpg_post_log &&
               h->saw_smu_metrics_detail_log &&
               !h->saw_overlong_log,
               "CGPG_RLC_SNAPSHOT_AND_SMU_METRICS_DETAIL_LOGS_OK");

        /* Mirror phoenix_kmd.c:3012 post-start GFXOFF release (1 -> 0, zero underflow!). */
        EXPECT(nagi_phx_gfx_off_control(a, true) == NAGI_PHX_OK &&
               nagi_phx_get_status(a, &st) == NAGI_PHX_OK &&
               st.gfxoff_refcount == 0u &&
               st.gfx_power_state == NAGI_PHX_GFX_POWER_GFXOFF,
               "CGPG_POST_START_KMD_GFXOFF_RELEASE_NO_UNDERFLOW");

        /* Stop directly from POWER_GFXOFF: wakes GC, then ungates PG->CG strictly BEFORE hw_fini! */
        h->cg_pg_order_count = 0u;
        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK &&
               h->trap_calls == 0u &&
               h->strict_bar5_denials == 0u &&
               h->strict_smn_denials == 0u,
               "CGPG_STOP_FROM_GFXOFF_OK");

        EXPECT(nagi_phx_get_journal(a, &j) == NAGI_PHX_OK &&
               check_reverse_disjoint_journal(&j) &&
               j.unwind_order[0] == (uint32_t)NAGI_PHX_STEP_SDMA &&
               j.unwind_order[1] == (uint32_t)NAGI_PHX_STEP_MES,
               "CGPG_UNWIND_BEFORE_SDMA_HW_FINI");

        EXPECT(h->cg_pg_order_count == 6u &&
               h->cg_pg_order_log[0] == M5_EV_GC_PG &&
               h->cg_pg_order_log[1] == M5_EV_GC_CG &&
               h->cg_pg_order_log[2] == M5_EV_IH_CG &&
               h->cg_pg_order_log[3] == M5_EV_GMC_CG &&
               h->cg_pg_order_log[4] == M5_EV_SOC21_CG &&
               h->cg_pg_order_log[5] == M5_EV_SDMA_FINI,
               "CGPG_EXACT_REVERSE_UNGATE_ORDER_BEFORE_HW_FINI");

        EXPECT((h->regs[h->gc_base1 + REG_GC_RLC_PG_CNTL] & 0x1u) == 0u &&
               (h->regs[h->gc_base1 + REG_GC_RLC_CGCG_CGLS_CTRL] & 0x3u) == 0u &&
               (h->regs[h->gc_base1 + REG_GC_RLC_CGTT_MGCG_OVERRIDE] & 0x00000726u) == 0x00000726u &&
               (h->regs[h->mmhub_base1 + REG_MMHUB_ATC_L2_MISC_CG] & 0x000C0000u) == 0u &&
               (h->regs[h->athub_base0 + REG_ATHUB_MISC_CNTL_V3_0_1] & 0x000000C0u) == 0u &&
               (h->regs[h->oss_base0 + REG_OSS_IH_CLK_CTRL] & 0xF8000000u) == 0xF8000000u &&
               (h->regs[h->hdp_base0 + REG_HDP_CLK_CNTL] & 0xFC000000u) == 0xFC000000u &&
               (h->regs[h->hdp_base0 + REG_HDP_MEM_POWER_CTRL] & 0x000F000Fu) == 0u &&
               h->pcie_bif0_cpm_val == 0u &&
               h->pcie_bif0_cntl2_val == 0u &&
               h->pcie_bif0_tx_pwr1_val == 0u,
               "CGPG_ALL_REGISTERS_UNGATED_ON_STOP");

        EXPECT(nagi_phx_get_status(a, &st) == NAGI_PHX_OK && st.gfxoff_refcount == 0u,
               "CGPG_GFXOFF_REFCOUNT_ZERO_AFTER_STOP");

        /* Restarting via nagi_phx_order_start MUST reset smu_raw_dump_seq and smu_raw_dump_last_ns
         * so the first metrics read in the new start immediately dumps raw160 #1 even < 5 s later. */
        {
            NagiPhxSmuMetricsFull full_re;
            uint32_t hdr_before = h->smu_raw160_hdr_count;
            uint32_t line_before = h->smu_raw160_line_count;
            EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK &&
                   nagi_phx_smu_read_metrics_full(a, NULL, &full_re) == NAGI_PHX_OK &&
                   h->smu_raw160_hdr_count == hdr_before + 1u &&
                   h->smu_raw160_line_count == line_before + 5u &&
                   strncmp(h->last_smu_raw160_hdr, "smu raw160 #1:", 14u) == 0 &&
                   !h->saw_overlong_raw160_log &&
                   nagi_phx_order_stop(a) == NAGI_PHX_OK,
                   "PHX_3C_RAW160_RESET_ON_ORDER_START");
        }
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "CGPG_ZERO_HOST_LEAKS");
        free(h);
    }

    /* 2. Partial failure unwind inside STEP_CG_PG (PG denied after all 4 CG blocks succeeded). */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxAcquireJournal j;
        NagiPhxStatus st;
        int rc;

        init_m5_host(h, &ops, 151u, 0u);
        h->athub_base0 = athub_b[0];
        h->regs[h->gc_base1 + REG_GC_RLC_CGTT_MGCG_OVERRIDE] = 0xFFFFFFFFu;
        h->regs[h->oss_base0 + REG_OSS_IH_CLK_CTRL] = 0xFFFFFFFFu;
        h->regs[h->hdp_base0 + REG_HDP_CLK_CNTL] = 0xFFFFFFFFu;
        h->deny_rlc_pg_cntl_write = true;
        h->record_cg_pg_order = true;

        make_m5_inventory(&inv, 0u);
        add_ip_row(&inv, NAGI_PHX_HWID_ATHUB, NAGI_PHX_IP_VER(3, 0, 1), 3u, athub_b);

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL,
               "CGPG_PARTIAL_CREATE_OK");
        h->self_adapter = a;
        rc = nagi_phx_order_start(a);
        EXPECT(rc == NAGI_PHX_ERR_ALLOWLIST, "CGPG_PARTIAL_PG_DENY_RETURNS_ALLOWLIST");
        EXPECT(nagi_phx_get_journal(a, &j) == NAGI_PHX_OK &&
               j.failed_step == (int32_t)NAGI_PHX_STEP_SDMA &&
               j.last_substage_step == (int32_t)NAGI_PHX_STEP_SDMA &&
               j.last_substage_mask == 0x0Fu &&
               j.unwind_failed_mask == 0u &&
               check_reverse_disjoint_journal(&j),
               "CGPG_PARTIAL_FAIL_UNWINDS_ALL_4_CG_AND_PRIOR_STEPS");

        /* Forward: SOC21, GMC, IH, GC_CG -> partial unwind: GC_CG, IH, GMC, SOC21 -> SDMA_FINI. */
        EXPECT(h->cg_pg_order_count == 8u &&
               h->cg_pg_order_log[0] == M5_EV_SOC21_CG &&
               h->cg_pg_order_log[1] == M5_EV_GMC_CG &&
               h->cg_pg_order_log[2] == M5_EV_IH_CG &&
               h->cg_pg_order_log[3] == M5_EV_GC_CG &&
               h->cg_pg_order_log[4] == M5_EV_IH_CG &&
               h->cg_pg_order_log[5] == M5_EV_GMC_CG &&
               h->cg_pg_order_log[6] == M5_EV_SOC21_CG &&
               h->cg_pg_order_log[7] == M5_EV_SDMA_FINI,
               "CGPG_PARTIAL_EXACT_REVERSE_UNGATE_BEFORE_SDMA_FINI");

        EXPECT((h->regs[h->gc_base1 + REG_GC_RLC_CGCG_CGLS_CTRL] & 0x3u) == 0u &&
               (h->regs[h->mmhub_base1 + REG_MMHUB_ATC_L2_MISC_CG] & 0x000C0000u) == 0u &&
               (h->regs[h->athub_base0 + REG_ATHUB_MISC_CNTL_V3_0_1] & 0x000000C0u) == 0u &&
               h->pcie_bif0_cpm_val == 0u &&
               nagi_phx_get_status(a, &st) == NAGI_PHX_OK &&
               st.gfxoff_refcount == 0u,
               "CGPG_PARTIAL_CLEAN_STATE_AND_REFCOUNT_ZERO");

        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "CGPG_PARTIAL_ZERO_HOST_LEAKS");
        free(h);
    }

    /* 3. ATHUB row with base_count == 0 must NOT fault or touch BAR5 offset 0x00D7. */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        static const uint32_t zero_b[1] = { 0u };

        init_m5_host(h, &ops, 152u, 0u);
        make_m5_inventory(&inv, 0u);
        add_ip_row(&inv, NAGI_PHX_HWID_ATHUB, NAGI_PHX_IP_VER(3, 0, 1), 0u, zero_b);

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL,
               "CGPG_ATHUB_ZERO_BASE_CREATE_OK");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK &&
               h->trap_calls == 0u &&
               h->athub_zero_base_accesses == 0u &&
               nagi_phx_order_stop(a) == NAGI_PHX_OK &&
               h->athub_zero_base_accesses == 0u,
               "CGPG_ATHUB_ZERO_BASE_SAFE_NO_00D7_ACCESS");

        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "CGPG_ATHUB_ZERO_BASE_ZERO_LEAKS");
        free(h);
    }

    /* 4. [H1] Mid-CG_GFX trap after RLC_SAFE_MODE enter: forward-write barrier suppresses
     *    unset_safe_mode leaving in_safe_mode[0]==true, and unwind_acquired_once_impl MUST
     *    explicitly exit RLC safe mode (REG_GC_RLC_SAFE_MODE write, in_safe_mode==false)
     *    BEFORE hw_fini! */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        uint32_t in_safe = 1u;
        int rc;

        init_m5_host(h, &ops, 153u, 0u);
        h->regs[h->gc_base1 + REG_GC_RLC_CGTT_MGCG_OVERRIDE] = 0xFFFFFFFFu;
        h->deny_rlc_cgcg_ctrl_write = true;
        make_m5_inventory(&inv, 0u);

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL,
               "CGPG_H1_CREATE_OK");
        h->self_adapter = a;
        rc = nagi_phx_order_start(a);
        EXPECT(rc == NAGI_PHX_ERR_ALLOWLIST &&
               h->rlc_safe_mode_enter_writes >= 1u &&
               h->rlc_safe_mode_exit_writes >= 1u &&
               nagi_phx_check_m5_runtime(a, "get_rlc_in_safe_mode", 0u, 0u, &in_safe) == NAGI_PHX_OK &&
               in_safe == 0u,
               "CGPG_H1_MID_CG_GFX_TRAP_EXITS_RLC_SAFE_MODE_IN_UNWIND");

        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "CGPG_H1_ZERO_HOST_LEAKS");
        free(h);
    }

    /* 5. [M1] RLC safe-mode timeout during CG_GFX and during PG_GFX: MUST fail with -ETIMEDOUT
     *    and perform ZERO CG/PG register mutations after failed safe-mode entry! */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        int rc;

        /* 5a: Safe-mode timeout at CG_GFX -> -ETIMEDOUT, 0 RLC_CGCG_CGLS_CTRL & 0 RLC_PG_CNTL writes. */
        init_m5_host(h, &ops, 154u, 0u);
        h->regs[h->gc_base1 + REG_GC_RLC_CGTT_MGCG_OVERRIDE] = 0xFFFFFFFFu;
        h->rlc_safe_mode_timeout = true;
        make_m5_inventory(&inv, 0u);

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL,
               "CGPG_M1_CG_CREATE_OK");
        h->self_adapter = a;
        rc = nagi_phx_order_start(a);
        EXPECT(rc == NAGI_PHX_ERR_TIMEOUT &&
               h->rlc_cgcg_ctrl_writes == 0u &&
               h->rlc_pg_cntl_writes == 0u,
               "CGPG_M1_CG_SAFE_MODE_TIMEOUT_ZERO_CG_PG_WRITES");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "CGPG_M1_CG_ZERO_HOST_LEAKS");
        free(h);
    }
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        int rc;

        /* 5b: CG_GFX succeeds (1st enter_safe_mode OK), 2nd enter_safe_mode (PG_GFX) times out ->
         *     -ETIMEDOUT, ZERO RLC_PG_CNTL writes! */
        init_m5_host(h, &ops, 155u, 0u);
        h->regs[h->gc_base1 + REG_GC_RLC_CGTT_MGCG_OVERRIDE] = 0xFFFFFFFFu;
        h->rlc_safe_mode_timeout_after = 2u; /* 1st enter (CG) OK, 2nd enter (PG) arms timeout */
        make_m5_inventory(&inv, 0u);

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL,
               "CGPG_M1_PG_CREATE_OK");
        h->self_adapter = a;
        rc = nagi_phx_order_start(a);
        EXPECT(rc == NAGI_PHX_ERR_TIMEOUT &&
               h->rlc_pg_cntl_writes == 0u,
               "CGPG_M1_PG_SAFE_MODE_TIMEOUT_ZERO_PG_WRITES");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "CGPG_M1_PG_ZERO_HOST_LEAKS");
        free(h);
    }
}

/* Read-only TABLE_DPMCLOCKS once-per-boot logging: verifies exact 8-slot DF/DCF/SOC/SOCV/DISP/DPP
 * lines (<= 95 chars), once-per-boot latch (no duplicate on auto-DPM unlock), reset across start
 * epochs, OOB count clamping, zero-count DF zero-fill with 8-slot tail preservation, and zero
 * VCN/JPEG power-down SMU writes during start. */
static void test_m5_phoenix_dpm_table_boot_logs(void)
{
    M5Host *h = (M5Host *)calloc(1u, sizeof(M5Host));
    NagiPhxHostOps ops;
    NagiPhxInventory inv;
    NagiPhxAdapter *a = NULL;
    NagiPhxSmuDpmClocks dpm;
    NagiPhxSmuDpmUnlockResult unlock;
    uint32_t i;
    bool saw_vcn_or_jpeg_pd = false;

    init_m5_host(h, &ops, 160u, 0u);
    make_m5_inventory(&inv, 0u);
    EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL,
           "DPM_LOG_CREATE_OK");
    h->self_adapter = a;

    EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK && h->trap_calls == 0u,
           "DPM_LOG_START_OK");

    for (i = 0u; i < h->smu_msg_count; i++) {
        if (h->smu_msgs[i] == 0x06u || h->smu_msgs[i] == 0x21u) {
            saw_vcn_or_jpeg_pd = true;
        }
    }
    EXPECT(!saw_vcn_or_jpeg_pd, "DPM_LOG_ZERO_VCN_JPEG_POWERDOWN_WRITES");

    /* 1. First read emits all 6 bounded lines (<= 95 chars) with exact 8-slot + tail values. */
    memset(&dpm, 0, sizeof(dpm));
    EXPECT(nagi_phx_smu_read_dpm_clocks(a, &dpm) == NAGI_PHX_OK &&
           h->saw_dpm_df_log && h->saw_dpm_dcf_log &&
           h->saw_dpm_soc_log && h->saw_dpm_socv_log &&
           h->saw_dpm_disp_log && h->saw_dpm_dpp_log &&
           h->dpm_df_log_count == 1u &&
           !h->saw_overlong_dpm_log && !h->saw_overlong_log,
           "DPM_LOG_BOOT_LINES_EMITTED_BOUNDED");
    EXPECT(strcmp(h->last_dpm_df_log,
                  "df0..3: mem=3200/2400/1600/800 v=4400/3800/3200/2800 wck=2/2/1/1") == 0 &&
           strcmp(h->last_dpm_dcf_log, "dpm dcf(4): 400/600/900/1200/0/0/0/1500") == 0 &&
           strcmp(h->last_dpm_soc_log, "dpm soc(3): 400/800/1200/0/0/0/0/1400") == 0 &&
           strcmp(h->last_dpm_socv_log, "dpm socv(8): 2800/3200/3600/4000/0/0/0/4200") == 0 &&
           strcmp(h->last_dpm_disp_log, "dpm disp(2): 500/750/0/0/0/0/0/1350") == 0 &&
           strcmp(h->last_dpm_dpp_log, "dpm dpp(2): 500/750/0/0/0/0/0/1300") == 0,
           "DPM_LOG_EXACT_8SLOT_VALUES");

    /* 2. Subsequent read (via nagi_phx_smu_unlock_auto_dpm) does NOT duplicate logs in same epoch. */
    memset(&unlock, 0, sizeof(unlock));
    EXPECT(nagi_phx_smu_unlock_auto_dpm(a, &unlock) == NAGI_PHX_OK &&
           h->dpm_df_log_count == 1u,
           "DPM_LOG_ONCE_PER_BOOT_LATCH");

    /* 3. Restart resets latch; OOB PMFW counts clamp cleanly without overflow or truncation. */
    EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK, "DPM_LOG_FIRST_STOP_OK");
    h->smu_mock_dpm_oob_counts = true;
    h->saw_dpm_df_log = false;
    h->saw_dpm_dcf_log = false;
    h->saw_dpm_soc_log = false;
    h->saw_dpm_socv_log = false;
    h->saw_dpm_disp_log = false;
    h->saw_dpm_dpp_log = false;
    h->dpm_df_log_count = 0u;
    EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK &&
           nagi_phx_smu_read_dpm_clocks(a, &dpm) == NAGI_PHX_OK &&
           dpm.num_df_pstates == 4u &&
           dpm.num_socclk_levels == 8u &&
           h->saw_dpm_df_log && h->saw_dpm_dcf_log &&
           h->saw_dpm_soc_log && h->saw_dpm_socv_log &&
           h->saw_dpm_disp_log && h->saw_dpm_dpp_log &&
           h->dpm_df_log_count == 1u &&
           !h->saw_overlong_dpm_log && !h->saw_overlong_log,
           "DPM_LOG_EPOCH_RESET_AND_OOB_CLAMP");

    /* 4. Zero PMFW counts: df0..3 zero-fills while full 8-slot lines still emit tail entries. */
    EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK, "DPM_LOG_SECOND_STOP_OK");
    h->smu_mock_dpm_oob_counts = false;
    h->smu_mock_dpm_zero_counts = true;
    h->saw_dpm_df_log = false;
    h->saw_dpm_dcf_log = false;
    h->saw_dpm_soc_log = false;
    h->saw_dpm_socv_log = false;
    h->saw_dpm_disp_log = false;
    h->saw_dpm_dpp_log = false;
    h->dpm_df_log_count = 0u;
    EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK &&
           nagi_phx_smu_read_dpm_clocks(a, &dpm) == NAGI_PHX_OK &&
           dpm.num_df_pstates == 0u &&
           dpm.num_socclk_levels == 0u &&
           strcmp(h->last_dpm_df_log, "df0..3: mem=0/0/0/0 v=0/0/0/0 wck=0/0/0/0") == 0 &&
           strcmp(h->last_dpm_dcf_log, "dpm dcf(0): 400/600/900/1200/0/0/0/1500") == 0 &&
           strcmp(h->last_dpm_soc_log, "dpm soc(0): 400/800/1200/0/0/0/0/1400") == 0 &&
           strcmp(h->last_dpm_disp_log, "dpm disp(0): 500/750/0/0/0/0/0/1350") == 0 &&
           strcmp(h->last_dpm_dpp_log, "dpm dpp(0): 500/750/0/0/0/0/0/1300") == 0 &&
           !h->saw_overlong_dpm_log && !h->saw_overlong_log,
           "DPM_LOG_ZERO_COUNTS_DF_ZEROFILL_AND_8SLOT_TAIL");

    EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK, "DPM_LOG_THIRD_STOP_OK");
    nagi_phx_adapter_destroy(a);
    EXPECT(host_has_zero_leaks(h), "DPM_LOG_ZERO_HOST_LEAKS");
    free(h);
}

/* A single native VCN IB with a user PD. The host interprets only the ACK
 * wait in this probe. It does not execute video commands or emulate the TLB. */
static void m5_check_vcn_flush(M5Host *h, NagiPhxAdapter *a, uint32_t vmid,
                               uint64_t pd, const NagiPhxIbDesc *ib)
{
    M5VcnProbe probe = { 0 };
    const uint32_t *w = probe.packet;
    uint32_t eng = 0u, hub = 0u, seq = 0u, prev = 0u, done = 0u, sub = 0u;
    int rc;

    probe.bit = 1u << vmid;
    EXPECT(nagi_phx_check_m5_runtime(a, "get_vcn_state", 6u, 0u, &eng) == NAGI_PHX_OK &&
           nagi_phx_check_m5_runtime(a, "get_vcn_state", 7u, 0u, &hub) == NAGI_PHX_OK &&
           hub == NAGI_PHX_HUB_MM0, "VCN_MM_ENGINE");
    h->vcn_probe = &probe;
    rc = nagi_phx_addr_flush_gpu_tlb(a, vmid, NAGI_PHX_HUB_MM0, eng);
    EXPECT(rc == NAGI_PHX_OK && probe.sem && probe.req && probe.ack && probe.req != probe.ack &&
           probe.value != probe.ack && (probe.value & 0xFFFFu) == probe.bit, "VCN_MM_CPU_REFERENCE");
    EXPECT(nagi_phx_queue_read_fence(a, NAGI_PHX_QUEUE_VCN, &prev, &sub) == NAGI_PHX_OK &&
           prev == sub, "VCN_MM_IDLE");
    rc = nagi_phx_queue_submit_ibs_ex(a, NAGI_PHX_QUEUE_VCN, vmid, pd, ib, 1u, 0u, &seq);
    EXPECT(rc == NAGI_PHX_OK && seq == prev + 1u, "VCN_MM_SUBMIT");
    printf("VCN_MM vmid=%u engine=%u req=%08x/%08x ack-byte=%08x/%08x mask=%08x ref=%08x\n",
           vmid, eng, w[12], probe.value, w[14], probe.ack << 2, w[15], w[16]);

    /* Packet order from gmc_v11_0_emit_flush_gpu_tlb and the VCN unified ring. */
    EXPECT(w[0] == 0xCu && w[1] == (probe.sem << 2) && w[2] == 1u && w[3] == 1u &&
           w[4] == 0xBu && w[6] == (uint32_t)pd && w[7] == 0xBu && w[8] != w[5] &&
           w[9] == (uint32_t)(pd >> 32), "VCN_MM_SEM_PD");
    EXPECT(w[10] == 0xBu && w[11] == (probe.req << 2) && w[12] == probe.value, "VCN_MM_REQUEST");
    EXPECT(w[13] == 0xCu && w[14] == (probe.ack << 2) && w[15] == probe.bit &&
           w[16] == probe.bit, "VCN_MM_ACK");
    EXPECT(w[17] == 0xBu && w[18] == (probe.sem << 2) && w[19] == 0u &&
           w[20] == 0xCu && w[21] == w[5] && w[22] == UINT32_MAX && w[23] == (uint32_t)pd,
           "VCN_MM_RELEASE_PD_WAIT");
    EXPECT(w[24] == 2u && w[25] == vmid && w[26] == (uint32_t)ib->gpu_mc_addr &&
           w[27] == (uint32_t)(ib->gpu_mc_addr >> 32) && w[28] == ib->length_dw &&
           w[29] == 3u && w[32] == seq && w[33] == 4u && w[34] == 1u, "VCN_MM_IB_FENCE_TRAP_END");

    EXPECT(probe.stalls == 1u && nagi_phx_queue_read_fence(a, NAGI_PHX_QUEUE_VCN, &done, &sub) ==
           NAGI_PHX_OK && done == prev && sub == seq, "VCN_MM_NO_ACK_NO_FENCE");
    /* Resume the mock at the same RPTR and WPTR. No second submission. */
    probe.ack_bits = 1u << (vmid == 1u ? 3u : 1u);
    m5_wdoorbell32(h, DB_VCN_RING0, h->vcn_last_doorbell_wptr);
    EXPECT(probe.stalls == 2u && nagi_phx_queue_read_fence(a, NAGI_PHX_QUEUE_VCN, &done, &sub) ==
           NAGI_PHX_OK && done == prev && sub == seq, "VCN_MM_OTHER_ACK_NO_FENCE");
    probe.ack_bits |= probe.bit;
    m5_wdoorbell32(h, DB_VCN_RING0, h->vcn_last_doorbell_wptr);
    EXPECT(nagi_phx_queue_read_fence(a, NAGI_PHX_QUEUE_VCN, &done, &sub) == NAGI_PHX_OK &&
           done == seq && sub == seq && h->trap_calls == 0u, "VCN_MM_MATCHED_ACK_FENCE");
    h->vcn_probe = NULL;
    if (probe.stalls > 2u) {
        m5_wdoorbell32(h, DB_VCN_RING0, h->vcn_last_doorbell_wptr);
    }
}

/* The callback must pass the idle predicate before first use increments the
 * reference count. Running it inline in cancel_work_sync is too late.
 * The two threads take turns in the mock, with no scheduler timing assumption. */
static struct {
    thrd_t worker;
    uint64_t caller;
    mtx_t lock;
    cnd_t changed;
    unsigned phase;
    void *slot;
} m5_wake;

#define M5_WAKE_REQUIRE(c) do { if (!(c)) { \
    fprintf(stderr, "M5 wake fixture failed at line %d: %s\n", __LINE__, #c); exit(2); \
} } while (0)

enum { M5_WAKE_PARKED = 1, M5_WAKE_RESUME, M5_WAKE_DONE };

static void m5_wake_phase(unsigned signal, unsigned await_phase)
{
    struct timespec limit;
    M5_WAKE_REQUIRE(timespec_get(&limit, TIME_UTC) == TIME_UTC);
    limit.tv_sec += 5;
    M5_WAKE_REQUIRE(mtx_lock(&m5_wake.lock) == thrd_success);
    if (signal) {
        m5_wake.phase = signal;
        M5_WAKE_REQUIRE(cnd_signal(&m5_wake.changed) == thrd_success);
    }
    while (m5_wake.phase < await_phase) {
        M5_WAKE_REQUIRE(cnd_timedwait(&m5_wake.changed, &m5_wake.lock, &limit) == thrd_success);
    }
    M5_WAKE_REQUIRE(mtx_unlock(&m5_wake.lock) == thrd_success);
}

static uint32_t m5_wake_read(void *ctx, uint32_t off, uint32_t flags)
{
    M5Host *h = (M5Host *)ctx;
    if (off == h->vcn_base1 + REG_VCN_UVD_STATUS && m5_tid() != m5_wake.caller && !m5_wake.phase) {
        M5_WAKE_REQUIRE(h->vcn_powered_in_mock && h->irql == NAGI_PHX_IRQL_PASSIVE);
        m5_wake_phase(M5_WAKE_PARKED, M5_WAKE_RESUME);
    }
    return m5_rreg32(ctx, off, flags);
}

static int m5_wake_idle(void *ctx)
{
    ++g_m5_tid;
    m5_run_pending_works((M5Host *)ctx);
    m5_wake_phase(M5_WAKE_DONE, 0u);
    return 0;
}

static bool m5_wake_cancel(void *ctx, void *arg)
{
    if (arg && arg == m5_wake.slot && m5_tid() == m5_wake.caller) {
        int rc;
        M5_WAKE_REQUIRE(m5_wake.phase == M5_WAKE_PARKED);
        m5_wake_phase(M5_WAKE_RESUME, M5_WAKE_DONE);
        M5_WAKE_REQUIRE(thrd_join(m5_wake.worker, &rc) == thrd_success && rc == 0);
        m5_wake.slot = NULL;
        return true;
    }
    return m5_cancel_work_sync(ctx, arg);
}

static void m5_check_vcn_wake(bool context, bool overlap)
{
    M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
    NagiPhxAdapter *a = NULL;
    NagiPhxHostOps ops;
    NagiPhxInventory inv;
    NagiPhxIbDesc ib[16] = { 0 };
    uint64_t pd;
    uint32_t down, up, prev, seq, done, sub, accepted = 0u;
    int rc = NAGI_PHX_OK;

    M5_WAKE_REQUIRE(h);
    init_m5_host(h, &ops, 273u, 0u);
    make_m5_inventory(&inv, 0u);
    inv.enable_vcn = true;
    m5_wake.caller = m5_tid();
    ops.rreg32 = m5_wake_read;
    ops.cancel_work_sync = m5_wake_cancel;
    M5_WAKE_REQUIRE(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a);
    h->self_adapter = a;
    M5_WAKE_REQUIRE(nagi_phx_order_start(a) == NAGI_PHX_OK);
    m5_run_pending_works(h);
    M5_WAKE_REQUIRE(!h->vcn_powered_in_mock && nagi_phx_vcn_context_acquire(a) == NAGI_PHX_OK);
    pd = (inv.vram_start + 0x00400000ULL) | 1ULL;
    for (uint32_t i = 0u; i < 16u; ++i) {
        ib[i].gpu_mc_addr = inv.vram_start + 0x00800000ULL + 4096u * i;
        ib[i].length_dw = 16u;
    }
    /* Leave nonzero drained progress from the previous power cycle. */
    for (uint32_t i = 0u; i < 8u; ++i) {
        M5_WAKE_REQUIRE(nagi_phx_queue_submit_ibs_ex(a, NAGI_PHX_QUEUE_VCN, 1u, pd,
                                                     ib, 16u, 0u, &seq) == NAGI_PHX_OK);
    }
    M5_WAKE_REQUIRE(nagi_phx_queue_read_fence(a, NAGI_PHX_QUEUE_VCN, &prev, &sub) == NAGI_PHX_OK &&
                    prev == sub && prev == seq && h->vcn_ring_rptr_dw != 0u);
    down = h->vcn_powerdown_count;
    up = h->vcn_powerup_count;
    nagi_phx_vcn_context_release(a);
    if (overlap) {
        for (uint32_t i = 0u; i < 16u; ++i) {
            if (h->works[i].pending) {
                M5_WAKE_REQUIRE(!m5_wake.slot);
                m5_wake.slot = h->works[i].arg;
            }
        }
        m5_wake.phase = 0u;
        M5_WAKE_REQUIRE(m5_wake.slot && mtx_init(&m5_wake.lock, mtx_plain) == thrd_success);
        M5_WAKE_REQUIRE(cnd_init(&m5_wake.changed) == thrd_success);
        M5_WAKE_REQUIRE(thrd_create(&m5_wake.worker, m5_wake_idle, h) == thrd_success);
        m5_wake_phase(0u, M5_WAKE_PARKED);
    } else {
        m5_run_pending_works(h);
        M5_WAKE_REQUIRE(!h->vcn_powered_in_mock);
    }

    /* One 16-IB frame takes 128 DW. Reserve slack on the 4096-DW M5 ring
     * while its simulated consumer stays still. Never try a 33rd job. */
    if (context) M5_WAKE_REQUIRE(nagi_phx_vcn_context_acquire(a) == NAGI_PHX_OK);
    h->vcn_ring_test_timeout = true;
    while (accepted < 32u) {
        rc = nagi_phx_queue_submit_ibs_ex(a, NAGI_PHX_QUEUE_VCN, 1u, pd, ib, 16u, 0u, &seq);
        if (rc != NAGI_PHX_OK) break;
        ++accepted;
        M5_WAKE_REQUIRE(h->vcn_rb_size_dw == 4096u && h->vcn_ring_rptr_dw == 0u &&
                        h->vcn_last_doorbell_wptr == ((128u * accepted) & 4095u));
    }
    if (overlap) {
        M5_WAKE_REQUIRE(!m5_wake.slot && m5_wake.phase == M5_WAKE_DONE);
        cnd_destroy(&m5_wake.changed);
        mtx_destroy(&m5_wake.lock);
    }
    EXPECT(h->vcn_powerdown_count == down + 1u && h->vcn_powerup_count == up + 1u &&
           h->vcn_powered_in_mock, "VCN_WAKE_SINGLE_CYCLE");
    EXPECT(nagi_phx_queue_read_fence(a, NAGI_PHX_QUEUE_VCN, &done, &sub) == NAGI_PHX_OK &&
           done == prev && sub == prev + accepted, "VCN_WAKE_FENCE_ACCOUNTING");
    printf("VCN_WAKE context=%d overlap=%d accepted=%u rc=%d\n", context, overlap, accepted, rc);
    EXPECT(accepted == 31u && rc == NAGI_PHX_ERR_NOSPC, "VCN_WAKE_RESERVE_SLACK");
    h->vcn_ring_test_timeout = false;
    m5_wdoorbell32(h, DB_VCN_RING0, h->vcn_last_doorbell_wptr);
    if (context) nagi_phx_vcn_context_release(a);
    EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK && !h->trap_calls, "VCN_WAKE_STOP");
    nagi_phx_adapter_destroy(a);
    EXPECT(host_has_zero_leaks(h), "VCN_WAKE_NO_LEAKS");
    free(h);
}
#undef M5_WAKE_REQUIRE

/*
 * P013 Milestone V1a: Non-DPG VCN 4.0.2 KMD Bring-Up Verification Suite.
 * Covers:
 *  1. Default-off (enable_vcn=false): ZERO VCN MMIO, ZERO PowerUpVcn/PowerDownVcn, ZERO PSP FW13.
 *  2. Full V1a start + stop: PSP GFX_FW_TYPE_VCN=13 + non-zero tmr_mc_addr, PowerUpVcn(0x07) strictly
 *     before first VCN MMIO, NBIO doorbell 0x312 + VCN_ENC_CMD_END on ring, MMHUB0 VM inv eng,
 *     encode & decode IB self-tests passing (enc_rc=0 dec_rc=0), IH 0x10/0x77 decode,
 *     and safe vcn_v4_0_stop() -> PowerDownVcn(0x06) strictly before PrepareMp1ForUnload & DESTROY_TMR.
 *  3. Stock AMD hot-swap dirty state (UVD_STATUS != 0 and UVD_PG_MODE armed): quiesce runs before hw_init.
 *  4. PGFSM stop failure: PowerDownVcn(0x06) is NOT sent, VCN DMA BOs quarantined, rebind forbidden.
 *  5. PowerUpVcn(0x07) rejection: ZERO VCN BAR5 MMIO touched, clean reverse unwind.
 *  6. S0ix Modern Standby & S4 Hibernate stop VCN cleanly before AllowGfxOff / Mode 2 / PrepareMp1ForUnload.
 */
static void test_m5_phoenix_vcn_v1a(void)
{
    /* 1. Default-off regression guard: enable_vcn=false => ZERO VCN MMIO / SMU / PSP FW13. */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxAcquireJournal j;

        init_m5_host(h, &ops, 250u, 0u);
        make_m5_inventory(&inv, 0u);
        inv.enable_vcn = false;

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL, "VCN_OFF_CREATE");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK && h->trap_calls == 0u, "VCN_OFF_START_OK");
        EXPECT(h->vcn_mmio_accesses == 0u &&
               h->vcn_powerup_count == 0u &&
               h->vcn_powerdown_count == 0u &&
               !h->psp_saw_vcn_fw &&
               nagi_phx_get_journal(a, &j) == NAGI_PHX_OK &&
               j.acquire_count == (uint32_t)NAGI_PHX_STEP_VCN,
               "VCN_OFF_ZERO_MMIO_SMU_PSP");
        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK &&
               h->vcn_mmio_accesses == 0u &&
               h->vcn_powerdown_count == 0u,
               "VCN_OFF_STOP_ZERO_VCN");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "VCN_OFF_ZERO_LEAKS");
        free(h);
    }

#if defined(NAGI_PHX_RELEASE_NO_VCN)
    /* 2. Release negative control: VCN 4.0.2 is compiled out; enable_vcn=true and context acquire are refused. */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;

        init_m5_host(h, &ops, 251u, 0u);
        make_m5_inventory(&inv, 0u);
        inv.enable_vcn = true;

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL, "VCN_REL_CREATE");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_ERR_NOTSUPP &&
               h->vcn_mmio_accesses == 0u &&
               h->vcn_powerup_count == 0u &&
               !h->psp_saw_vcn_fw,
               "VCN_REL_REFUSED_NOTSUPP");
        EXPECT(nagi_phx_vcn_context_acquire(a) == NAGI_PHX_ERR_NOTSUPP, "VCN_REL_CTX_ACQ_NOTSUPP");
        nagi_phx_vcn_context_release(a);
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "VCN_REL_ZERO_LEAKS");
        free(h);
    }
#else
    /* 2. Full Non-DPG VCN 4.0.2 start, IB self-tests, IH 0x10/0x77, and ordered teardown. */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxAcquireJournal j;
        NagiPhxGfxConfig cfg;
        NagiPhxIrqDrainStats dstats;
        uint32_t vstate = 0u, tmr_lo = 0u, tmr_hi = 0u, pg_fl = 0u;
        uint32_t packed_vcn_iv = (uint32_t)NAGI_PHX_IH_CLIENTID_VCN |
                                 ((uint32_t)NAGI_PHX_IRQSRC_VCN_UNIFIED << 8);

        init_m5_host(h, &ops, 251u, 0u);
        make_m5_inventory(&inv, 0u);
        inv.enable_vcn = true;
        h->strict_legion_allowlist = true;
        h->strict_inv = &inv;

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL, "VCN_V1A_CREATE");
        h->self_adapter = a;

        /* Confirm AMD_PG_SUPPORT_VCN (1<<14) and AMD_PG_SUPPORT_VCN_DPG (1<<15) are both set (Linux v7.3 soc21.c parity). */
        EXPECT(nagi_phx_check_m5_runtime(a, "get_cg_pg_flags", 2u, 0u, &pg_fl) == NAGI_PHX_OK &&
               (pg_fl & (1u << 14)) != 0u &&
               (pg_fl & (1u << 15)) != 0u,
               "VCN_V1A_DPG_PG_FLAGS");

        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK &&
               h->trap_calls == 0u &&
               h->strict_bar5_denials == 0u &&
               h->strict_smn_denials == 0u,
               "VCN_V1A_START_OK_STRICT_ALLOWLIST");

        EXPECT(nagi_phx_get_journal(a, &j) == NAGI_PHX_OK &&
               j.acquire_count == (uint32_t)NAGI_PHX_STEP_COUNT &&
               j.acquired_mask == ((1u << NAGI_PHX_STEP_COUNT) - 1u) &&
               j.failed_step == -1,
               "VCN_V1A_ALL_12_STEPS_ACQUIRED");

        EXPECT(h->psp_saw_vcn_fw &&
               h->psp_saw_vcn_sram_load &&
               h->psp_vcn_sram_bytes > 0u &&
               h->psp_vcn_sram_bytes <= 512u &&
               (h->psp_vcn_sram_bytes & 7u) == 0u &&
               h->psp_vcn_sram_pairs >= 4u &&
               nagi_phx_check_m5_runtime(a, "get_vcn_state", 0u, 0u, &tmr_lo) == NAGI_PHX_OK &&
               nagi_phx_check_m5_runtime(a, "get_vcn_state", 1u, 0u, &tmr_hi) == NAGI_PHX_OK &&
               tmr_lo == 0x12340000u && tmr_hi == 0x000000F4u,
               "VCN_V1A_PSP_FW13_VCN0_RAM_AND_TMR_ADDR_CAPTURED");

        EXPECT(nagi_phx_gfx_get_config(a, &cfg) == NAGI_PHX_OK &&
               cfg.vcn_fw_version == 0x0111900Au,
               "VCN_V1A_FW_VERSION_EXPORTED");

        EXPECT(h->vcn_powerup_count >= 1u &&
               h->vcn_mmio_accesses > 0u &&
               h->vcn_mmio_before_powerup == 0u,
               "VCN_V1A_POWERUP_STRICTLY_BEFORE_MMIO");

        {
            uint32_t db_idx = 0u, vm_hub = 0u;
            EXPECT(h->vcn_doorbell32_writes >= 3u &&
                   h->vcn_saw_cmd_end_on_ring &&
                   h->vcn_saw_ib_test_pass_log &&
                   !h->saw_overlong_log &&
                   nagi_phx_check_m5_runtime(a, "get_vcn_state", 2u, 0u, &db_idx) == NAGI_PHX_OK &&
                   db_idx == DB_VCN_RING0 &&
                   nagi_phx_check_m5_runtime(a, "get_vcn_state", 5u, 0u, &vstate) == NAGI_PHX_OK &&
                   vstate == 1u &&
                   nagi_phx_check_m5_runtime(a, "get_vcn_state", 7u, 0u, &vm_hub) == NAGI_PHX_OK &&
                   vm_hub == 8u, /* AMDGPU_MMHUB0(0) == 8 */
                   "VCN_V1A_DB312_CMD_END_AND_ENC_DEC_IB_PASS");
        }

        /* Inject VCN unified IH vector (client 0x10, src 119 = 0x77) and verify DPC dispatch. */
        EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv_full", packed_vcn_iv, 0u, NULL) == NAGI_PHX_OK,
               "VCN_V1A_INJECT_IH_0x10_0x77");
        /* Also inject DCN HPD1 long (ctx 1), HPD1 short RX (ctx 7), and OTG0/1 VSync (0x57/0x58). */
        {
            uint32_t packed_hpd = (uint32_t)NAGI_PHX_IH_CLIENTID_DCN |
                                  ((uint32_t)NAGI_PHX_IRQSRC_DCN_HPD << 8);
            uint32_t packed_vup0 = (uint32_t)NAGI_PHX_IH_CLIENTID_DCN |
                                   ((uint32_t)NAGI_PHX_IRQSRC_DCN_VUPDATE_FIRST << 8);
            uint32_t packed_vup1 = (uint32_t)NAGI_PHX_IH_CLIENTID_DCN |
                                   (((uint32_t)NAGI_PHX_IRQSRC_DCN_VUPDATE_FIRST + 1u) << 8);
            EXPECT(nagi_phx_check_m5_runtime(a, "inject_ih_iv_full", packed_hpd, 1u, NULL) == NAGI_PHX_OK &&
                   nagi_phx_check_m5_runtime(a, "inject_ih_iv_full", packed_hpd, 7u, NULL) == NAGI_PHX_OK &&
                   nagi_phx_check_m5_runtime(a, "inject_ih_iv_full", packed_vup0, 0u, NULL) == NAGI_PHX_OK &&
                   nagi_phx_check_m5_runtime(a, "inject_ih_iv_full", packed_vup1, 0u, NULL) == NAGI_PHX_OK,
                   "DCN_IH6_INJECT_HPD_AND_VUPDATE");
        }
        h->irql = NAGI_PHX_IRQL_DISPATCH;
        memset(&dstats, 0, sizeof(dstats));
        EXPECT(nagi_phx_irq_drain_dpc(a, 16u, &dstats) == NAGI_PHX_OK &&
               dstats.vcn_unified_count == 1u &&
               dstats.dcn_hpd_long_mask == 0x02u &&
               dstats.dcn_hpd_rx_mask == 0x02u &&
               dstats.unhandled_count == 0u &&
               h->trap_calls == 0u,
               "VCN_V1A_AND_DCN_HPD_IH6_DECODED_AT_DISPATCH");
        h->irql = NAGI_PHX_IRQL_PASSIVE;

        /* Clean stop: vcn_v4_0_stop() -> PowerDownVcn(0x06) strictly BEFORE SMU unload & PSP destroy. */
        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK && h->trap_calls == 0u, "VCN_V1A_STOP_OK");
        EXPECT(h->vcn_powerdown_count == 1u &&
               !h->vcn_powered_in_mock &&
               !h->vcn_saw_powerdown_before_stop &&
               !h->vcn_saw_powerdown_after_smu_unload &&
               !h->vcn_saw_powerdown_after_psp_destroy &&
               nagi_phx_get_journal(a, &j) == NAGI_PHX_OK &&
               j.unwind_order[0] == (uint32_t)NAGI_PHX_STEP_VCN &&
               !j.same_boot_rebind_forbidden,
               "VCN_V1A_STOP_BEFORE_0x06_SMU_AND_PSP");

        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "VCN_V1A_ZERO_LEAKS");
        free(h);
    }

    /* 3. Stock AMD hot-swap dirty state (UVD_STATUS != 0, DPG paused & UVD_PG_MODE armed, tiles ON) ->
     *    must unpause UVD_DPG_PAUSE, disarm DPG, run full static stop (PGFSM OFF = 0x2A2AAAAA) before 0x06! */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;

        init_m5_host(h, &ops, 252u, 0u);
        make_m5_inventory(&inv, 0u);
        inv.enable_vcn = true;
        /* Simulate dirty Stock AMD VCN registers left powered/paused/armed on hot-swap! */
        h->regs[h->vcn_base1 + REG_VCN_UVD_STATUS] = 0x2u;       /* UVD_STATUS__IDLE (non-zero) */
        h->regs[h->vcn_base1 + REG_VCN_UVD_POWER_STATUS] = 0x6u; /* UVD_PG_MODE (0x4) | UVD_POWER_STATUS=2 (paused) */
        h->regs[h->vcn_base1 + REG_VCN_UVD_DPG_PAUSE] = 0xCu;    /* NJ_PAUSE_DPG_REQ (0x4) | ACK (0x8) */
        h->regs[h->vcn_base1 + REG_VCN_UVD_PGFSM_STATUS] = 0x0u; /* all tiles ON */

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL, "VCN_HOTSWAP_CREATE");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK &&
               h->trap_calls == 0u &&
               h->vcn_saw_hotswap_log &&
               h->vcn_saw_dpg_unpause_write &&
               h->vcn_saw_static_pgfsm_off_write &&
               (h->vcn_pgfsm_at_first_powerdown & 0x3F3FFFFFu) == 0x2A2AAAAAu &&
               h->vcn_powerup_count >= 2u &&
               h->vcn_powerdown_count == 1u &&
               h->vcn_mmio_before_powerup == 0u &&
               !h->vcn_saw_powerdown_before_stop &&
               (h->regs[h->vcn_base1 + REG_VCN_UVD_POWER_STATUS] & 0x4u) != 0u,
               "VCN_HOTSWAP_DIRTY_QUIESCED_AND_STARTED");
        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK &&
               h->vcn_powerdown_count == 2u &&
               (h->regs[h->vcn_base1 + REG_VCN_UVD_POWER_STATUS] & 0x4u) == 0u,
               "VCN_HOTSWAP_STOP_OK");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "VCN_HOTSWAP_ZERO_LEAKS");
        free(h);
    }

    /* 4. PGFSM stop failure: PowerDownVcn(0x06) MUST NOT be sent; quarantine + rebind forbidden! */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxAcquireJournal j;

        init_m5_host(h, &ops, 253u, 0u);
        make_m5_inventory(&inv, 0u);
        inv.enable_vcn = true;

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL, "VCN_STOPFAIL_CREATE");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK, "VCN_STOPFAIL_START_OK");

        h->vcn_pgfsm_stop_timeout = true;
        /* Keep UVD_POWER_STATUS != 1 so vcn_v4_0_stop_dpg_mode() times out fail-closed. */
        h->regs[h->vcn_base1 + REG_VCN_UVD_POWER_STATUS] = 0x6u;
        {
            uint32_t qbos = 0u;
            EXPECT(nagi_phx_order_stop(a) != NAGI_PHX_OK &&
                   h->vcn_powerdown_count == 0u &&
                   nagi_phx_get_journal(a, &j) == NAGI_PHX_OK &&
                   j.same_boot_rebind_forbidden &&
                   nagi_phx_check_m5_runtime(a, "get_quarantined_bos", 0u, 0u, &qbos) == NAGI_PHX_OK &&
                   qbos >= 3u &&
                   (j.unwind_failed_mask & (1u << NAGI_PHX_STEP_VCN)) != 0u,
                   "VCN_STOPFAIL_NO_0x06_QUARANTINE_AND_FORBID_REBIND");
        }

        nagi_phx_adapter_destroy(a);
        /* Quarantined VCN BOs stay intentionally leaked (not freed to host DMA pool). */
        EXPECT(h->alloc_count == h->free_count &&
               h->fw_load_count == h->fw_release_count &&
               h->dma_alloc_count > h->dma_free_count,
               "VCN_STOPFAIL_QUARANTINED_BOS_RETAINED");
        free(h);
    }

    /* 5. PowerUpVcn(0x07) rejected by PMFW -> ZERO VCN BAR5 MMIO touched, clean unwind! */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxAcquireJournal j;

        init_m5_host(h, &ops, 254u, 0u);
        make_m5_inventory(&inv, 0u);
        inv.enable_vcn = true;
        h->smu_reject_msg = PPSMC_MSG_POWER_UP_VCN;

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL, "VCN_PWRUP_FAIL_CREATE");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) != NAGI_PHX_OK &&
               h->vcn_mmio_accesses == 0u &&
               h->vcn_powerdown_count == 0u &&
               nagi_phx_get_journal(a, &j) == NAGI_PHX_OK &&
               j.failed_step == (int32_t)NAGI_PHX_STEP_VCN &&
               !j.same_boot_rebind_forbidden,
               "VCN_PWRUP_FAIL_ZERO_MMIO_CLEAN_UNWIND");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "VCN_PWRUP_FAIL_ZERO_LEAKS");
        free(h);
    }

    /* 6. S0ix Modern Standby & S4 Hibernate stop VCN cleanly before AllowGfxOff / Mode 2 / MP1 unload. */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        int idx_pd = -1, idx_allow = -1;

        init_m5_host(h, &ops, 255u, 0u);
        make_m5_inventory(&inv, 0u);
        inv.enable_vcn = true;

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL, "VCN_S0IX_S4_CREATE");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK, "VCN_S0IX_S4_START_OK");

        EXPECT(nagi_phx_order_modern_standby_enter(a) == NAGI_PHX_OK &&
               h->vcn_powerdown_count == 1u &&
               !h->vcn_saw_powerdown_before_stop,
               "VCN_S0IX_STOPS_VCN_CLEANLY");
        for (uint32_t i = 0u; i < h->smu_msg_count; i++) {
            if (h->smu_msgs[i] == PPSMC_MSG_POWER_DOWN_VCN && idx_pd < 0) idx_pd = (int)i;
            if (h->smu_msgs[i] == PPSMC_MSG_ALLOW_GFXOFF && idx_allow < 0) idx_allow = (int)i;
        }
        EXPECT(idx_pd >= 0 && idx_allow > idx_pd, "VCN_S0IX_0x06_STRICTLY_BEFORE_ALLOW_GFXOFF");

        EXPECT(nagi_phx_order_modern_standby_exit(a) == NAGI_PHX_OK, "VCN_S0IX_EXIT_OK");
        EXPECT(nagi_phx_order_hibernate(a) == NAGI_PHX_OK &&
               !h->vcn_saw_powerdown_after_smu_unload &&
               !h->vcn_saw_powerdown_after_psp_destroy,
               "VCN_S4_HIBERNATE_OK");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "VCN_S0IX_S4_ZERO_LEAKS");
        free(h);
    }

    /* 7. [C1 + C2] start -> queue_submit_ibs_ex(QUEUE_VCN) -> stop -> second start -> stop.
     * Proves saved_bo is cleared (zero UAF/double-free) and QUEUE_VCN enters thread scope cleanly. */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxIbDesc vib;
        uint32_t seq = 0u, comp = 0u, sub = 0u;

        init_m5_host(h, &ops, 256u, 0u);
        make_m5_inventory(&inv, 0u);
        inv.enable_vcn = true;

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL, "VCN_RESTART_CREATE");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK && h->trap_calls == 0u, "VCN_RESTART_FIRST_START_OK");

        /* [C2] Direct VCN queue submission with scope + valid IB + fence completion. */
        memset(&vib, 0, sizeof(vib));
        vib.gpu_mc_addr = inv.vram_start + 0x00800000ULL;
        vib.length_dw = 16u;
        EXPECT(nagi_phx_queue_submit_ibs_ex(a, NAGI_PHX_QUEUE_VCN, 0u, 0ULL, &vib, 1u, 0u, &seq) == NAGI_PHX_OK &&
               seq >= 1u && h->trap_calls == 0u &&
               nagi_phx_queue_read_fence(a, NAGI_PHX_QUEUE_VCN, &comp, &sub) == NAGI_PHX_OK &&
               comp == sub && sub == seq,
               "VCN_C2_QUEUE_SUBMIT_SCOPED_OK");

        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK && h->trap_calls == 0u, "VCN_RESTART_FIRST_STOP_OK");
        /* [C1] Second start + stop must reuse adapter cleanly with zero saved_bo UAF / double-free! */
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK && h->trap_calls == 0u, "VCN_C1_SECOND_START_OK");
        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK && h->trap_calls == 0u, "VCN_C1_SECOND_STOP_OK");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "VCN_C1_C2_ZERO_LEAKS");
        free(h);
    }

    /* 8. [H1] TDR: order_mode2_reset -> order_stop -> order_start with enable_vcn=true.
     * Proves VCN is stopped & PowerDownVcn(0x06) sent strictly BEFORE GFX_DRIVER_RESET(0x11). */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        int idx_pd = -1, idx_m2 = -1;

        init_m5_host(h, &ops, 257u, 0u);
        make_m5_inventory(&inv, 0u);
        inv.enable_vcn = true;

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL, "VCN_H1_CREATE");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK, "VCN_H1_FIRST_START_OK");

        EXPECT(nagi_phx_order_mode2_reset(a) == NAGI_PHX_OK &&
               h->vcn_powerdown_count == 1u &&
               !h->vcn_saw_powerdown_before_stop &&
               h->trap_calls == 0u,
               "VCN_H1_MODE2_STOPS_VCN_CLEANLY");
        for (uint32_t i = 0u; i < h->smu_msg_count; i++) {
            if (h->smu_msgs[i] == PPSMC_MSG_POWER_DOWN_VCN && idx_pd < 0) idx_pd = (int)i;
            if (h->smu_msgs[i] == PPSMC_MSG_GFX_DRIVER_RESET && idx_m2 < 0) idx_m2 = (int)i;
        }
        EXPECT(idx_pd >= 0 && idx_m2 > idx_pd, "VCN_H1_0x06_STRICTLY_BEFORE_MODE2_RESET");

        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK && h->vcn_powerdown_count == 1u, "VCN_H1_POST_MODE2_STOP_OK");
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK && h->trap_calls == 0u, "VCN_H1_SECOND_START_OK");
        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK && h->vcn_powerdown_count == 2u, "VCN_H1_FINAL_STOP_OK");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "VCN_H1_ZERO_LEAKS");
        free(h);
    }

    /* 9. [H2] Stale Stock UVD_RB_RPTR=64 at boot + runtime begin_use() PowerUpVcn failure after idle gate. */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxIbDesc vib;
        uint32_t seq = 0u, db_before = 0u;

        init_m5_host(h, &ops, 258u, 0u);
        make_m5_inventory(&inv, 0u);
        inv.enable_vcn = true;
        /* Simulate stale non-zero Stock AMD UVD_RB_RPTR left behind before vcn_v4_0_start(). */
        h->regs[h->vcn_base1 + REG_VCN_UVD_RB_RPTR] = 64u;

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL, "VCN_H2_CREATE");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK && h->trap_calls == 0u,
               "VCN_H2_STALE_RPTR_64_NO_ENOSPC_START_OK");

        /* Run deferred VCN idle_work so VCN transitions to AMD_PG_STATE_GATE + PowerDownVcn(0x06). */
        m5_run_pending_works(h);
        EXPECT(h->vcn_powerdown_count == 1u && !h->vcn_powered_in_mock, "VCN_H2_IDLE_WORK_GATED_VCN");

        /* Now reject PowerUpVcn(0x07): queue_submit_ibs_ex MUST fail cleanly with ZERO doorbell writes! */
        h->smu_reject_msg = PPSMC_MSG_POWER_UP_VCN;
        db_before = h->vcn_doorbell32_writes;
        memset(&vib, 0, sizeof(vib));
        vib.gpu_mc_addr = inv.vram_start + 0x00800000ULL;
        vib.length_dw = 16u;
        EXPECT(nagi_phx_queue_submit_ibs_ex(a, NAGI_PHX_QUEUE_VCN, 0u, 0ULL, &vib, 1u, 0u, &seq) != NAGI_PHX_OK &&
               h->vcn_doorbell32_writes == db_before,
               "VCN_H2_BEGIN_USE_FAIL_ABORTS_ZERO_DOORBELLS");

        h->smu_reject_msg = 0u;
        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK, "VCN_H2_STOP_OK");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "VCN_H2_ZERO_LEAKS");
        free(h);
    }

    /* 10. [H3] Stock AMD hot-swap DPG-idle (UVD_PG_MODE=1, UVD_STATUS=0, PGFSM tiles OFF):
     * Must disarm DPG, verify PGFSM OFF without calling non-DPG stop, and start cleanly! */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;

        init_m5_host(h, &ops, 259u, 0u);
        make_m5_inventory(&inv, 0u);
        inv.enable_vcn = true;
        h->regs[h->vcn_base1 + REG_VCN_UVD_STATUS] = 0u;
        h->regs[h->vcn_base1 + REG_VCN_UVD_POWER_STATUS] = 0x5u; /* UVD_PG_MODE (0x4) | UVD_POWER_STATUS (0x1) */
        h->regs[h->vcn_base1 + REG_VCN_UVD_PGFSM_STATUS] = 0x2A2AAAAAu; /* All tiles OFF */

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL, "VCN_H3_DPG_IDLE_CREATE");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK &&
               h->trap_calls == 0u &&
               h->vcn_saw_hotswap_log &&
               h->vcn_powerdown_count == 0u &&
               (h->regs[h->vcn_base1 + REG_VCN_UVD_POWER_STATUS] & 0x4u) != 0u,
               "VCN_H3_DPG_IDLE_CLEAN_BRINGUP_NO_FALSE_POISON");
        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK &&
               h->vcn_powerdown_count == 1u &&
               (h->regs[h->vcn_base1 + REG_VCN_UVD_POWER_STATUS] & 0x4u) == 0u,
               "VCN_H3_DPG_IDLE_STOP_OK");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "VCN_H3_DPG_IDLE_ZERO_LEAKS");
        free(h);
    }

    /* 10b. Live Legion Go Stock AMD hot-swap state (UVD_POWER_STATUS=0x1 TILES_OFF,
     * UVD_STATUS=0xdeadbeef gated-tile sentinel, UVD_PGFSM_STATUS=0x2A2AAAAA):
     * Must verify PGFSM tiles OFF without calling non-DPG stop, then start cleanly! */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        EXPECT(h != NULL, "VCN_TILES_OFF_HOST_ALLOC");
        init_m5_host(h, &ops, 260u, 0u);
        make_m5_inventory(&inv, 0u);
        inv.enable_vcn = true;
        h->regs[h->vcn_base1 + REG_VCN_UVD_STATUS] = 0xdeadbeefu;
        h->regs[h->vcn_base1 + REG_VCN_UVD_POWER_STATUS] = 0x1u; /* UVD_POWER_STATUS_TILES_OFF */
        h->regs[h->vcn_base1 + REG_VCN_UVD_PGFSM_STATUS] = 0x2A2AAAAAu;

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL, "VCN_TILES_OFF_CREATE");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK &&
               h->trap_calls == 0u &&
               h->vcn_saw_hotswap_log &&
               h->vcn_saw_ib_test_pass_log &&
               !h->vcn_saw_stop_pgfsm_write &&
               h->vcn_powerdown_count == 0u,
               "VCN_TILES_OFF_DEADBEEF_CLEAN_BRINGUP");
        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK && h->vcn_powerdown_count == 1u, "VCN_TILES_OFF_STOP_OK");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "VCN_TILES_OFF_ZERO_LEAKS");
        free(h);
    }

    /* 10c. Active/busy VCPU with UVD_POWER_STATUS=0x1 (DPG anti-hang bit set while tiles ON)
     * and UVD_PGFSM_STATUS=0x0 (all tiles ON): MUST NOT skip static stop or slam PGFSM_CONFIG!
     * Must run full vcn_v4_0_stop() + PowerDownVcn(0x06) + re-PowerUpVcn(0x07). */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        EXPECT(h != NULL, "VCN_BUSY_PWR1_HOST_ALLOC");
        init_m5_host(h, &ops, 261u, 0u);
        make_m5_inventory(&inv, 0u);
        inv.enable_vcn = true;
        h->regs[h->vcn_base1 + REG_VCN_UVD_STATUS] = 0x2u;         /* UVD_STATUS__IDLE (non-zero live VCPU) */
        h->regs[h->vcn_base1 + REG_VCN_UVD_POWER_STATUS] = 0x1u;   /* bit 0 set while tiles ON */
        h->regs[h->vcn_base1 + REG_VCN_UVD_PGFSM_STATUS] = 0x0u;   /* all tiles ON */

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL, "VCN_BUSY_PWR1_CREATE");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK &&
               h->trap_calls == 0u &&
               h->vcn_saw_hotswap_log &&
               h->vcn_saw_ib_test_pass_log &&
               h->vcn_saw_static_pgfsm_off_write &&
               (h->vcn_pgfsm_at_first_powerdown & 0x3F3FFFFFu) == 0x2A2AAAAAu &&
               !h->vcn_saw_powerdown_before_stop &&
               h->vcn_powerdown_count == 1u &&
               h->vcn_powerup_count >= 2u,
               "VCN_BUSY_PWR1_FULL_STOP_BEFORE_START");
        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK && h->vcn_powerdown_count == 2u, "VCN_BUSY_PWR1_STOP_OK");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "VCN_BUSY_PWR1_ZERO_LEAKS");
        free(h);
    }

    /* 10d. [H1] Cold-boot Step 2b MMHUB TLB flush failure before vcn_v4_0_hw_init:
     * must cleanly send PowerDownVcn (0x06) directly with ZERO quarantine and ZERO rebind poison. */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxAcquireJournal j;
        uint32_t qbos = 99u;

        EXPECT(h != NULL, "VCN_STEP2B_TLB_HOST_ALLOC");
        init_m5_host(h, &ops, 267u, 0u);
        make_m5_inventory(&inv, 0u);
        inv.enable_vcn = true;
        h->vcn_fail_step2b_tlb = true;
        h->regs[h->vcn_base1 + REG_VCN_UVD_STATUS] = 0x0u;
        h->regs[h->vcn_base1 + REG_VCN_UVD_POWER_STATUS] = 0x0u;
        h->regs[h->vcn_base1 + REG_VCN_UVD_PGFSM_STATUS] = 0x2A2AAAAAu;

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL, "VCN_STEP2B_TLB_CREATE");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) != NAGI_PHX_OK &&
               h->vcn_powerup_count == 1u &&
               h->vcn_powerdown_count == 1u &&
               !h->vcn_powered_in_mock &&
               nagi_phx_get_journal(a, &j) == NAGI_PHX_OK &&
               j.failed_step == (int32_t)NAGI_PHX_STEP_VCN &&
               j.unwind_failed_mask == 0u &&
               !j.same_boot_rebind_forbidden &&
               nagi_phx_check_m5_runtime(a, "get_quarantined_bos", 0u, 0u, &qbos) == NAGI_PHX_OK &&
               qbos == 0u,
               "VCN_STEP2B_TLB_FAIL_CLEAN_POWERDOWN_ZERO_QUARANTINE");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "VCN_STEP2B_TLB_ZERO_LEAKS");
        free(h);
    }

    /* 11. [H4] order_hibernate() with PGFSM stop timeout propagates non-OK, skips 0x06, quarantines! */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxAcquireJournal j;
        uint32_t qbos = 0u;

        init_m5_host(h, &ops, 260u, 0u);
        make_m5_inventory(&inv, 0u);
        inv.enable_vcn = true;

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL, "VCN_H4_CREATE");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK, "VCN_H4_START_OK");

        h->vcn_pgfsm_stop_timeout = true;
        h->regs[h->vcn_base1 + REG_VCN_UVD_POWER_STATUS] = 0x6u;
        EXPECT(nagi_phx_order_hibernate(a) != NAGI_PHX_OK &&
               h->vcn_powerdown_count == 0u &&
               nagi_phx_get_journal(a, &j) == NAGI_PHX_OK &&
               j.same_boot_rebind_forbidden &&
               (j.unwind_failed_mask & (1u << NAGI_PHX_STEP_VCN)) != 0u &&
               nagi_phx_check_m5_runtime(a, "get_quarantined_bos", 0u, 0u, &qbos) == NAGI_PHX_OK &&
               qbos >= 3u,
               "VCN_H4_HIBERNATE_STOPFAIL_PROPAGATED_NO_0x06_QUARANTINED");
        nagi_phx_adapter_destroy(a);
        EXPECT(h->alloc_count == h->free_count &&
               h->fw_load_count == h->fw_release_count &&
               h->dma_alloc_count > h->dma_free_count,
               "VCN_H4_QUARANTINED_BOS_RETAINED");
        free(h);
    }

    /* 12. [M2] Exercise all 5 fault knobs: missing_vcn_fw, psp_zero_vcn_tmr, psp_fail_vcn_sram, vcn_ring_test_timeout, vcn_ib_test_timeout. */
    {
        for (int k = 0; k < 5; k++) {
            M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
            NagiPhxHostOps ops;
            NagiPhxInventory inv;
            NagiPhxAdapter *a = NULL;
            NagiPhxAcquireJournal j;
            const char *lbl = (k == 0) ? "VCN_FAULT_MISSING_FW" :
                              (k == 1) ? "VCN_FAULT_PSP_ZERO_TMR" :
                              (k == 2) ? "VCN_FAULT_PSP_VCN0_RAM_REJECT" :
                              (k == 3) ? "VCN_FAULT_RING_TEST_TIMEOUT" :
                                         "VCN_FAULT_IB_TEST_TIMEOUT";

            init_m5_host(h, &ops, 261u + (uint32_t)k, 0u);
            make_m5_inventory(&inv, 0u);
            inv.enable_vcn = true;
            if (k == 0) h->missing_vcn_fw = true;
            if (k == 1) h->psp_zero_vcn_tmr = true;
            if (k == 2) h->psp_fail_vcn_sram = true;
            if (k == 3) h->vcn_ring_test_timeout = true;
            if (k == 4) h->vcn_ib_test_timeout = true;

            EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL, lbl);
            h->self_adapter = a;
            EXPECT(nagi_phx_order_start(a) != NAGI_PHX_OK &&
                   nagi_phx_get_journal(a, &j) == NAGI_PHX_OK &&
                   j.failed_step >= 0 &&
                   (k != 3 || (j.same_boot_rebind_forbidden && h->vcn_powerdown_count == 0u)),
                   lbl);
            nagi_phx_adapter_destroy(a);
            if (k < 3) {
                EXPECT(host_has_zero_leaks(h), lbl);
            } else {
                /* Ring-test timeout (RB_RPTR != RB_WPTR in DPG stop) and IB timeout
                 * intentionally quarantine live VCN DMA BOs until GPU halt/reboot. */
                EXPECT(h->alloc_count == h->free_count &&
                       h->fw_load_count == h->fw_release_count &&
                       h->dma_alloc_count > h->dma_free_count,
                       lbl);
            }
            free(h);
        }
    }

    m5_check_vcn_wake(true, false);
    m5_check_vcn_wake(true, true);
    m5_check_vcn_wake(false, false);
    m5_check_vcn_wake(false, true);

    /* 13. [P013 V2] Context refcount power lifecycle + sleep->wake WPTR resync + user vm_pd_addr submit. */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxIbDesc vib;
        uint32_t seq1 = 0u, seq2 = 0u, comp = 0u, sub = 0u;
        uint32_t pd_before = 0u;

        init_m5_host(h, &ops, 270u, 0u);
        make_m5_inventory(&inv, 0u);
        inv.enable_vcn = true;

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL, "VCN_V2_CTX_CREATE");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK && h->trap_calls == 0u, "VCN_V2_CTX_START_OK");

        /* Let initial boot idle_work gate VCN first. */
        m5_run_pending_works(h);
        EXPECT(h->vcn_powerdown_count == 1u && !h->vcn_powered_in_mock, "VCN_V2_CTX_IDLE_GATED");

        /* Acquire context -> wakes VCN, pins refcount so idle_work MUST NOT power down VCN. */
        EXPECT(nagi_phx_vcn_context_acquire(a) == NAGI_PHX_OK &&
               h->vcn_powered_in_mock && h->trap_calls == 0u,
               "VCN_V2_CTX_ACQUIRE_WAKES");
        pd_before = h->vcn_powerdown_count;
        m5_run_pending_works(h);
        EXPECT(h->vcn_powerdown_count == pd_before && h->vcn_powered_in_mock, "VCN_V2_CTX_PINNED_NO_GATE");

        /* Submit VCN IB with user VMID=1 and non-zero vm_pd_addr (emits MMHUB0 VM flush + IB + fence + END). */
        memset(&vib, 0, sizeof(vib));
        vib.gpu_mc_addr = inv.vram_start + 0x00800000ULL;
        vib.length_dw = 16u;
        EXPECT(nagi_phx_queue_submit_ibs_ex(a, NAGI_PHX_QUEUE_VCN, 1u,
                                            (inv.vram_start + 0x00400000ULL) | 1ULL,
                                            &vib, 1u, 0u, &seq1) == NAGI_PHX_OK &&
               seq1 >= 1u && h->trap_calls == 0u &&
               nagi_phx_queue_read_fence(a, NAGI_PHX_QUEUE_VCN, &comp, &sub) == NAGI_PHX_OK &&
               comp == seq1 && sub == seq1,
               "VCN_V2_CTX_SUBMIT_USER_PD_OK");

        /* Release context -> idle_work gates VCN cleanly. */
        nagi_phx_vcn_context_release(a);
        m5_run_pending_works(h);
        EXPECT(h->vcn_powerdown_count == pd_before + 1u && !h->vcn_powered_in_mock,
               "VCN_V2_CTX_RELEASE_GATES_VCN");

        /* Second acquire after sleep->wake resyncs WPTR trackers cleanly and next submit retires! */
        EXPECT(nagi_phx_vcn_context_acquire(a) == NAGI_PHX_OK && h->vcn_powered_in_mock,
               "VCN_V2_CTX_REACQUIRE_WPTR_RESYNC");
        EXPECT(nagi_phx_queue_submit_ibs_ex(a, NAGI_PHX_QUEUE_VCN, 1u,
                                            (inv.vram_start + 0x00400000ULL) | 1ULL,
                                            &vib, 1u, 0u, &seq2) == NAGI_PHX_OK &&
               seq2 == seq1 + 1u &&
               nagi_phx_queue_read_fence(a, NAGI_PHX_QUEUE_VCN, &comp, &sub) == NAGI_PHX_OK &&
               comp == seq2 && sub == seq2,
               "VCN_V2_CTX_POST_WAKE_SUBMIT_OK");

        /* VMID 2 is a queue API control. The KMD allocator normally uses 1 and 3..7. */
        for (uint32_t vmid = 1u; vmid <= 3u; ++vmid) {
            uint64_t pd = (inv.vram_start + 0x00400000ULL + ((uint64_t)vmid << 12)) | 1ULL;
            m5_check_vcn_flush(h, a, vmid, pd, &vib);
        }

        /* Release context and stop cleanly with zero leaks. */
        nagi_phx_vcn_context_release(a);
        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK && h->trap_calls == 0u, "VCN_V2_CTX_STOP_OK");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "VCN_V2_CTX_ZERO_LEAKS");
        free(h);
    }

    /* 14. [P013 V2] Context acquire UNGATE failure returns error and MUST NOT leak refcount! */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        uint32_t pd_before = 0u;

        init_m5_host(h, &ops, 271u, 0u);
        make_m5_inventory(&inv, 0u);
        inv.enable_vcn = true;

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL, "VCN_V2_ACQFAIL_CREATE");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK, "VCN_V2_ACQFAIL_START_OK");
        m5_run_pending_works(h);
        EXPECT(h->vcn_powerdown_count == 1u && !h->vcn_powered_in_mock, "VCN_V2_ACQFAIL_GATED");

        /* Reject PowerUpVcn(0x07): acquire MUST fail cleanly and decrement total_submission_cnt back to 0. */
        h->smu_reject_msg = PPSMC_MSG_POWER_UP_VCN;
        EXPECT(nagi_phx_vcn_context_acquire(a) != NAGI_PHX_OK && !h->vcn_powered_in_mock,
               "VCN_V2_ACQFAIL_RETURNS_ERROR");

        /* Clear rejection: balanced acquire + release must still reach refcount 0 -> PowerDownVcn! */
        h->smu_reject_msg = 0u;
        EXPECT(nagi_phx_vcn_context_acquire(a) == NAGI_PHX_OK && h->vcn_powered_in_mock,
               "VCN_V2_ACQFAIL_RECOVERY_ACQUIRE_OK");
        pd_before = h->vcn_powerdown_count;
        nagi_phx_vcn_context_release(a);
        m5_run_pending_works(h);
        EXPECT(h->vcn_powerdown_count == pd_before + 1u && !h->vcn_powered_in_mock,
               "VCN_V2_ACQFAIL_NO_REFCOUNT_LEAK");

        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK, "VCN_V2_ACQFAIL_STOP_OK");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "VCN_V2_ACQFAIL_ZERO_LEAKS");
        free(h);
    }

    /* 15. [P013 V2] nagi_phx_queue_reset_legacy(NAGI_PHX_QUEUE_VCN) resets VCN ring + resyncs WPTR. */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxIbDesc vib;
        uint32_t seq1 = 0u, seq2 = 0u, comp = 0u, sub = 0u;

        init_m5_host(h, &ops, 272u, 0u);
        make_m5_inventory(&inv, 0u);
        inv.enable_vcn = true;

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL, "VCN_V2_RESET_CREATE");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK, "VCN_V2_RESET_START_OK");

        memset(&vib, 0, sizeof(vib));
        vib.gpu_mc_addr = inv.vram_start + 0x00800000ULL;
        vib.length_dw = 16u;
        EXPECT(nagi_phx_queue_submit_ibs_ex(a, NAGI_PHX_QUEUE_VCN, 1u,
                                            (inv.vram_start + 0x00400000ULL) | 1ULL,
                                            &vib, 1u, 0u, &seq1) == NAGI_PHX_OK,
               "VCN_V2_RESET_PRE_SUBMIT_OK");

        EXPECT(nagi_phx_queue_reset_legacy(a, NAGI_PHX_QUEUE_VCN, 1u) == NAGI_PHX_OK &&
               h->trap_calls == 0u,
               "VCN_V2_RESET_LEGACY_OK");

        EXPECT(nagi_phx_queue_submit_ibs_ex(a, NAGI_PHX_QUEUE_VCN, 1u,
                                            (inv.vram_start + 0x00400000ULL) | 1ULL,
                                            &vib, 1u, 0u, &seq2) == NAGI_PHX_OK &&
               seq2 > seq1 &&
               nagi_phx_queue_read_fence(a, NAGI_PHX_QUEUE_VCN, &comp, &sub) == NAGI_PHX_OK &&
               comp == seq2 && sub == seq2,
               "VCN_V2_RESET_POST_SUBMIT_OK");

        /* Discard a consumed job whose fence writeback never arrived. Only idle
         * accounting may forget it. The public completion must stay at seq2. */
        {
            const uint64_t pd = (inv.vram_start + 0x00400000ULL) | 1ULL;
            uint32_t seq = 0u, downs, pending = 0u;

            EXPECT(nagi_phx_vcn_context_acquire(a) == NAGI_PHX_OK, "VCN_RESET_IDLE_PIN");
            h->vcn_ib_test_timeout = true;
            EXPECT(nagi_phx_queue_submit_ibs_ex(a, NAGI_PHX_QUEUE_VCN, 1u, pd, &vib, 1u, 0u, &seq) == NAGI_PHX_OK &&
                   h->vcn_ring_rptr_dw == h->vcn_last_doorbell_wptr && seq == seq2 + 1u &&
                   nagi_phx_queue_read_fence(a, NAGI_PHX_QUEUE_VCN, &comp, &sub) == NAGI_PHX_OK &&
                   comp == seq2 && sub == seq, "VCN_RESET_IDLE_LOST_WB");
            h->vcn_ib_test_timeout = false;
            EXPECT(nagi_phx_queue_reset_legacy(a, NAGI_PHX_QUEUE_VCN, 1u) == NAGI_PHX_OK &&
                   nagi_phx_queue_read_fence(a, NAGI_PHX_QUEUE_VCN, &comp, &sub) == NAGI_PHX_OK &&
                   comp == seq2 && sub == seq && !h->trap_calls, "VCN_RESET_IDLE_PUBLIC_GAP");
            downs = h->vcn_powerdown_count;
            nagi_phx_vcn_context_release(a);
            m5_run_pending_works(h);
            EXPECT(!h->vcn_powered_in_mock && h->vcn_powerdown_count == downs + 1u, "VCN_RESET_IDLE_GATE");
            EXPECT(nagi_phx_queue_read_fence(a, NAGI_PHX_QUEUE_VCN, &comp, &sub) == NAGI_PHX_OK &&
                   comp == seq2 && sub == seq, "VCN_RESET_IDLE_NO_FALSE_COMPLETION");

            /* A new submission is live even when its own writeback is missing. */
            EXPECT(nagi_phx_vcn_context_acquire(a) == NAGI_PHX_OK, "VCN_RESET_IDLE_REPIN");
            h->vcn_ib_test_timeout = true;
            EXPECT(nagi_phx_queue_submit_ibs_ex(a, NAGI_PHX_QUEUE_VCN, 1u, pd, &vib, 1u, 0u, &seq) == NAGI_PHX_OK &&
                   seq == seq2 + 2u, "VCN_RESET_IDLE_RETRY");
            h->vcn_ib_test_timeout = false;
            downs = h->vcn_powerdown_count;
            nagi_phx_vcn_context_release(a);
            for (uint32_t i = 0u; i < 16u; ++i)
                pending += h->works[i].pending;
            m5_run_pending_works(h);
            EXPECT(pending && h->vcn_powered_in_mock && h->vcn_powerdown_count == downs &&
                   nagi_phx_queue_read_fence(a, NAGI_PHX_QUEUE_VCN, &comp, &sub) == NAGI_PHX_OK &&
                   comp == seq2 && sub == seq, "VCN_RESET_IDLE_RETRY_BUSY");

            /* A real completion allows idle again. */
            EXPECT(nagi_phx_vcn_context_acquire(a) == NAGI_PHX_OK, "VCN_RESET_IDLE_CONTROL_PIN");
            EXPECT(nagi_phx_queue_submit_ibs_ex(a, NAGI_PHX_QUEUE_VCN, 1u, pd, &vib, 1u, 0u, &seq) == NAGI_PHX_OK &&
                   seq == seq2 + 3u && nagi_phx_queue_read_fence(a, NAGI_PHX_QUEUE_VCN, &comp, &sub) == NAGI_PHX_OK &&
                   comp == seq && sub == seq, "VCN_RESET_IDLE_CONTROL_WB");
            nagi_phx_vcn_context_release(a);
            m5_run_pending_works(h);
            EXPECT(!h->vcn_powered_in_mock && h->vcn_powerdown_count == downs + 1u &&
                   !h->trap_calls, "VCN_RESET_IDLE_CONTROL_GATE");
        }

        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK, "VCN_V2_RESET_STOP_OK");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "VCN_V2_RESET_ZERO_LEAKS");
        free(h);
    }

    /* Release the last context before writeback. A busy idle callback
     * must leave a retry, and reopen and stop must cancel it. */
    for (unsigned action = 0u; action < 3u; ++action) {
        M5Host *h = (M5Host *)calloc(1, sizeof(*h));
        NagiPhxAdapter *a = NULL;
        NagiPhxInventory inv;
        NagiPhxHostOps ops;
        NagiPhxIbDesc ib = {0};
        uint32_t seq = 0u, comp = 0u, sub = 0u;
        EXPECT(h != NULL, "VCN_LATE_HOST");
        if (!h) return;
        init_m5_host(h, &ops, 272u, 0u);
        make_m5_inventory(&inv, 0u);
        inv.enable_vcn = true;
        EXPECT(!nagi_phx_adapter_create(&inv, &ops, &a) && a, "VCN_LATE_CREATE");
        if (!a) { free(h); return; }
        h->self_adapter = a;
        EXPECT(!nagi_phx_order_start(a), "VCN_LATE_START");
        m5_run_pending_works(h);
        EXPECT(!nagi_phx_vcn_context_acquire(a), "VCN_LATE_PIN");
        ib.gpu_mc_addr = inv.vram_start + 0x00800000ULL;
        ib.length_dw = 16u;
        h->vcn_ring_test_timeout = true;
        EXPECT(!nagi_phx_queue_submit_ibs_ex(a, NAGI_PHX_QUEUE_VCN, 1u,
               (inv.vram_start + 0x00400000ULL) | 1ULL, &ib, 1u, 0u, &seq), "VCN_LATE_SEND");
        nagi_phx_vcn_context_release(a);
        for (unsigned round = 0u; round < 40u; ++round) {
            unsigned pending = 0u;
            m5_run_pending_works(h);
            for (unsigned n = 0u; n < 16u; ++n) pending += h->works[n].pending;
            if (pending != 1u || !h->vcn_powered_in_mock) {
                EXPECT(false, "VCN_LATE_RETRY");
                break;
            }
        }
        EXPECT(!nagi_phx_queue_read_fence(a, NAGI_PHX_QUEUE_VCN, &comp, &sub) &&
               comp + 1u == sub && sub == seq, "VCN_LATE_BUSY");
        h->vcn_ring_test_timeout = false;
        m5_wdoorbell32(h, DB_VCN_RING0, h->vcn_last_doorbell_wptr);
        EXPECT(!nagi_phx_queue_read_fence(a, NAGI_PHX_QUEUE_VCN, &comp, &sub) &&
               comp == sub && sub == seq, "VCN_LATE_DONE");
        if (action == 1u) {
            EXPECT(!nagi_phx_vcn_context_acquire(a), "VCN_LATE_REOPEN");
            m5_run_pending_works(h);
            EXPECT(h->vcn_powered_in_mock, "VCN_LATE_HELD");
            nagi_phx_vcn_context_release(a);
        }
        if (action != 2u) {
            m5_run_pending_works(h);
            EXPECT(!h->vcn_powered_in_mock, "VCN_LATE_IDLE");
        }
        EXPECT(!nagi_phx_order_stop(a), "VCN_LATE_STOP");
        for (unsigned n = 0u; n < 16u; ++n)
            EXPECT(!h->works[n].pending, "VCN_LATE_CANCELLED");
        nagi_phx_adapter_destroy(a);
        EXPECT(!h->trap_calls && host_has_zero_leaks(h), "VCN_LATE_CLEAN");
        free(h);
    }
#endif /* !defined(NAGI_PHX_RELEASE_NO_VCN) */
}

/* Refuse every DMA buffer allocation of a full start once. Cleanup of partial
 * init must release all pool blocks (including MES queue backups) with zero
 * leaks and zero double-frees on a subsequent failed start of the same adapter. */
static void test_m5_start_dma_refusal_zero_leaks(void)
{
    uint32_t buffers = 0u;

    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;

        EXPECT(h != NULL, "M5_DMA_REFUSAL_COUNT_HOST");
        if (!h) {
            return;
        }
        init_m5_host(h, &ops, 273u, 0u);
        make_m5_inventory(&inv, 0u);
#if defined(NAGI_PHX_RELEASE_NO_VCN)
        inv.enable_vcn = false;
#else
        inv.enable_vcn = true;
#endif
        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL, "M5_DMA_REFUSAL_COUNT_CREATE");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK && h->trap_calls == 0u, "M5_DMA_REFUSAL_COUNT_START");
        buffers = h->dma_alloc_count;
        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK, "M5_DMA_REFUSAL_COUNT_STOP");
        /* A second start failing at buffer 1 must not double-free backups cleared on stop. */
        h->fail_dma_alloc_at = h->dma_alloc_count + 1u;
        EXPECT(nagi_phx_order_start(a) != NAGI_PHX_OK, "M5_DMA_REFUSAL_AFTER_STOP_FAIL");
        (void)nagi_phx_confirm_gpu_halt(a);
        nagi_phx_adapter_destroy(a);
        EXPECT(h->trap_calls == 0u && host_has_zero_leaks(h), "M5_DMA_REFUSAL_COUNT_ZERO_LEAKS");
        free(h);
    }

    EXPECT(buffers > 3u, "M5_DMA_REFUSAL_BUFFER_COUNT");

    for (uint32_t at = 1u; at <= buffers; at++) {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;

        EXPECT(h != NULL, "M5_DMA_REFUSAL_HOST");
        if (!h) {
            return;
        }
        init_m5_host(h, &ops, 273u, 0u);
        make_m5_inventory(&inv, 0u);
#if defined(NAGI_PHX_RELEASE_NO_VCN)
        inv.enable_vcn = false;
#else
        inv.enable_vcn = true;
#endif
        h->fail_dma_alloc_at = at;
        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL, "M5_DMA_REFUSAL_CREATE");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) != NAGI_PHX_OK, "M5_DMA_REFUSAL_ENDS_START");
        EXPECT(h->dma_alloc_count == at - 1u, "M5_DMA_REFUSAL_IS_LAST");
        (void)nagi_phx_confirm_gpu_halt(a);
        /* Next start stops one buffer earlier: cleanup must not free again what the first freed. */
        h->fail_dma_alloc_at = h->dma_alloc_count + (at > 1u ? at - 1u : 1u);
        EXPECT(nagi_phx_order_start(a) != NAGI_PHX_OK, "M5_DMA_REFUSAL_SECOND_START");
        (void)nagi_phx_confirm_gpu_halt(a);
        nagi_phx_adapter_destroy(a);
        EXPECT(h->trap_calls == 0u && host_has_zero_leaks(h), "M5_DMA_REFUSAL_ZERO_LEAKS");
        free(h);
    }
    printf("M5 DMA refusal sweep: %u buffers tested\n", buffers);
}

/* Inject failure at every partial-init allocation step inside mes_v11_0_sw_init
 * (all 9 DMA BOs and all 4 pool blocks). Verify between start retries BEFORE
 * adapter destroy that zero BOs, zero WB slots, zero pool blocks, zero active
 * rings, and zero MES state pointers remain, and that the retry succeeds cleanly. */
static void test_m5_mes_partial_init_between_retries(void)
{
    uint32_t end_dma = 0u;
    uint32_t end_alloc = 0u;
    uint32_t cal_stop_dma = 0u;
    uint32_t cal_stop_alloc = 0u;
    uint32_t cal_stop_fw = 0u;
    uint32_t dma_steps = 9u;
    uint32_t pool_steps = 4u;

    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        uint32_t leaks = 99u, dirty = 99u;

        EXPECT(h != NULL, "M5_MES_PARTIAL_CAL_HOST");
        if (!h) {
            return;
        }
        init_m5_host(h, &ops, 274u, 0u);
        make_m5_inventory(&inv, 0u);
        inv.enable_vcn = false;
        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL, "M5_MES_PARTIAL_CAL_CREATE");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK && h->trap_calls == 0u, "M5_MES_PARTIAL_CAL_START");
        end_dma = h->dma_at_psp_toc;
        end_alloc = h->alloc_at_psp_toc;
        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK && h->trap_calls == 0u, "M5_MES_PARTIAL_CAL_STOP");
        /* Adapter-lifetime wb_dma stays live until destroy; capture clean post-stop balance. */
        cal_stop_dma = h->dma_alloc_count - h->dma_free_count;
        cal_stop_alloc = h->alloc_count - h->free_count;
        cal_stop_fw = h->fw_load_count - h->fw_release_count;
        EXPECT(nagi_phx_check_m5_runtime(a, "check_active_bo_wb_leaks", 0u, 0u, &leaks) == NAGI_PHX_OK &&
               leaks == 0u, "M5_MES_PARTIAL_CAL_STOP_LEAKS");
        EXPECT(nagi_phx_check_m5_runtime(a, "check_mes_sw_clean", 0u, 0u, &dirty) == NAGI_PHX_OK &&
               dirty == 0u, "M5_MES_PARTIAL_CAL_STOP_MES_CLEAN");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "M5_MES_PARTIAL_CAL_ZERO_LEAKS");
        free(h);
    }

    EXPECT(end_dma >= dma_steps && end_alloc >= pool_steps, "M5_MES_PARTIAL_BOUNDS");

    for (uint32_t kind = 0u; kind < 2u; kind++) {
        uint32_t count = (kind == 0u) ? dma_steps : pool_steps;
        uint32_t start_at = (kind == 0u) ? (end_dma - dma_steps + 1u) : (end_alloc - pool_steps + 1u);
        for (uint32_t step = 0u; step < count; step++) {
            M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
            NagiPhxHostOps ops;
            NagiPhxInventory inv;
            NagiPhxAdapter *a = NULL;
            uint32_t leaks = 99u, dirty = 99u;
            uint32_t at = start_at + step;

            EXPECT(h != NULL, "M5_MES_PARTIAL_HOST");
            if (!h) {
                return;
            }
            init_m5_host(h, &ops, 274u, 0u);
            make_m5_inventory(&inv, 0u);
            inv.enable_vcn = false;
            EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL, "M5_MES_PARTIAL_CREATE");
            h->self_adapter = a;

            if (kind == 0u) {
                h->fail_dma_alloc_at = at;
            } else {
                h->fail_alloc_at = at;
            }
            EXPECT(nagi_phx_order_start(a) != NAGI_PHX_OK && h->trap_calls == 0u, "M5_MES_PARTIAL_FIRST_FAILS");

            /* Strictly BEFORE adapter destroy: zero BOs, WB slots, pool blocks, rings, and MES pointers. */
            EXPECT(nagi_phx_check_m5_runtime(a, "check_active_bo_wb_leaks", 0u, 0u, &leaks) == NAGI_PHX_OK &&
                   leaks == 0u, "M5_MES_PARTIAL_BETWEEN_RETRIES_ZERO_BO_WB_RING_LEAKS");
            EXPECT(nagi_phx_check_m5_runtime(a, "check_mes_sw_clean", 0u, 0u, &dirty) == NAGI_PHX_OK &&
                   dirty == 0u, "M5_MES_PARTIAL_BETWEEN_RETRIES_MES_STATE_CLEAN");
            EXPECT((h->dma_alloc_count - h->dma_free_count) == cal_stop_dma &&
                   (h->alloc_count - h->free_count) == cal_stop_alloc &&
                   (h->fw_load_count - h->fw_release_count) == cal_stop_fw,
                   "M5_MES_PARTIAL_BETWEEN_RETRIES_HOST_BASELINE");

            /* Retry on the same adapter without destroy must succeed and stop cleanly. */
            h->fail_dma_alloc_at = 0u;
            h->fail_alloc_at = 0u;
            EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK && h->trap_calls == 0u, "M5_MES_PARTIAL_RETRY_START_OK");
            EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK && h->trap_calls == 0u, "M5_MES_PARTIAL_RETRY_STOP_OK");
            EXPECT(nagi_phx_check_m5_runtime(a, "check_active_bo_wb_leaks", 0u, 0u, &leaks) == NAGI_PHX_OK &&
                   leaks == 0u, "M5_MES_PARTIAL_RETRY_STOP_LEAKS");
            EXPECT(nagi_phx_check_m5_runtime(a, "check_mes_sw_clean", 0u, 0u, &dirty) == NAGI_PHX_OK &&
                   dirty == 0u, "M5_MES_PARTIAL_RETRY_STOP_MES_CLEAN");
            nagi_phx_adapter_destroy(a);
            EXPECT(h->trap_calls == 0u && host_has_zero_leaks(h), "M5_MES_PARTIAL_DESTROY_ZERO_LEAKS");
            free(h);
        }
    }
    printf("M5 MES partial-init between-retries sweep: %u DMA + %u pool steps tested (end_dma=%u end_alloc=%u)\n",
           dma_steps, pool_steps, end_dma, end_alloc);
}

static void test_m5_psp_load_dmub_fw(void)
{
    M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
    NagiPhxHostOps ops;
    NagiPhxInventory inv;
    NagiPhxAdapter *a = NULL;
    uint8_t payload[4096];
    uint32_t fw_types[NAGI_PHX_MAX_PSP_CMDS];
    uint32_t count_before = 0u, count_after = 0u;
    bool autoload = false;

    EXPECT(h != NULL, "M5_PSP_DMUB_HOST");
    if (!h) {
        return;
    }
    memset(payload, 0x5Au, sizeof(payload));
    init_m5_host(h, &ops, 280u, 0u);
    make_m5_inventory(&inv, 0u);
    inv.enable_vcn = false;

    EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL,
           "M5_PSP_DMUB_CREATE");
    h->self_adapter = a;

    /* Before order_start: psp_ring_active == false -> NOT_READY. */
    EXPECT(nagi_phx_psp_load_dmub_fw(a, payload, (uint32_t)sizeof(payload)) == NAGI_PHX_ERR_NOT_READY,
           "M5_PSP_DMUB_REJECT_BEFORE_START");

    EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK && h->trap_calls == 0u,
           "M5_PSP_DMUB_START_OK");
    EXPECT(nagi_phx_psp_get_load_trace(a, fw_types, NAGI_PHX_MAX_PSP_CMDS, &count_before, &autoload) == NAGI_PHX_OK,
           "M5_PSP_DMUB_TRACE_BEFORE");

    /* Invalid args & oversize (> 2 MiB) rejected without trapping. */
    EXPECT(nagi_phx_psp_load_dmub_fw(NULL, payload, 1024u) == NAGI_PHX_ERR_INVALID,
           "M5_PSP_DMUB_NULL_ADAPTER");
    EXPECT(nagi_phx_psp_load_dmub_fw(a, NULL, 1024u) == NAGI_PHX_ERR_INVALID,
           "M5_PSP_DMUB_NULL_DATA");
    EXPECT(nagi_phx_psp_load_dmub_fw(a, payload, 0u) == NAGI_PHX_ERR_INVALID,
           "M5_PSP_DMUB_ZERO_SIZE");
    EXPECT(nagi_phx_psp_load_dmub_fw(a, payload, NAGI_PHX_PSP_FIXED_STAGING + 1u) == NAGI_PHX_ERR_INVALID,
           "M5_PSP_DMUB_OVERSIZE_REJECTED");

    /* Happy path: authenticated LOAD_IP_FW(51) succeeds and appends fw_type == 51. */
    EXPECT(nagi_phx_psp_load_dmub_fw(a, payload, (uint32_t)sizeof(payload)) == NAGI_PHX_OK &&
           h->trap_calls == 0u,
           "M5_PSP_DMUB_LOAD_51_OK");
    EXPECT(nagi_phx_psp_get_load_trace(a, fw_types, NAGI_PHX_MAX_PSP_CMDS, &count_after, &autoload) == NAGI_PHX_OK &&
           count_after == count_before + 1u &&
           fw_types[count_after - 1u] == 51u,
           "M5_PSP_DMUB_TRACE_RECORDS_51");

    /* Non-PASSIVE IRQL rejected with ERR_IRQL. */
    h->irql = NAGI_PHX_IRQL_DISPATCH;
    EXPECT(nagi_phx_psp_load_dmub_fw(a, payload, (uint32_t)sizeof(payload)) == NAGI_PHX_ERR_IRQL,
           "M5_PSP_DMUB_DISPATCH_REJECTED");
    h->irql = NAGI_PHX_IRQL_PASSIVE;

    /* Forward-op blocked after trap -> NOT_READY. */
    EXPECT(nagi_phx_psp_load_dmub_fw(a, payload, (uint32_t)sizeof(payload)) == NAGI_PHX_ERR_NOT_READY,
           "M5_PSP_DMUB_TRAPPED_BLOCKED");

    /* Clean stop clears psp_ring_active -> subsequent load returns NOT_READY. */
    EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK, "M5_PSP_DMUB_STOP_OK");
    EXPECT(nagi_phx_psp_load_dmub_fw(a, payload, (uint32_t)sizeof(payload)) == NAGI_PHX_ERR_NOT_READY,
           "M5_PSP_DMUB_REJECT_AFTER_STOP");

    /* Restart -> D3 -> hw_access_lost rejects cleanly. */
    EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK, "M5_PSP_DMUB_RESTART_OK");
    EXPECT(nagi_phx_order_d3(a) == NAGI_PHX_OK, "M5_PSP_DMUB_D3_OK");
    EXPECT(nagi_phx_psp_load_dmub_fw(a, payload, (uint32_t)sizeof(payload)) == NAGI_PHX_ERR_NOT_READY,
           "M5_PSP_DMUB_REJECT_IN_D3");

    nagi_phx_adapter_destroy(a);
    EXPECT(host_has_zero_leaks(h), "M5_PSP_DMUB_ZERO_LEAKS");
    free(h);
}

static void test_m5_dmub_full_lifecycle(void)
{
    static uint8_t vfct[16896];
    uint32_t i;

    for (i = 0u; i < (uint32_t)sizeof(vfct); i++) {
        vfct[i] = (uint8_t)((i * 37u + 0x5Au) & 0xFFu);
    }

    /* Part A: Foreign halt ordering, VFCT/header validation, boot, TDR, D3, S0ix, destroy. */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxDmubHaltInfo halt_info;
        NagiPhxDmubBootInfo boot_info;
        NagiPhxDmubBootInfo tdr_info;
        NagiPhxDmubBootInfo d0_info;
        uint32_t dma_before, fw_before, psp_before;
        uint64_t bo_mc;
        uint8_t *bo_cpu;

        EXPECT(h != NULL, "M5_DMUB_LIFE_HOST");
        if (!h) {
            return;
        }
        init_m5_host(h, &ops, 281u, 0u);
        make_m5_inventory(&inv, 0u);
        inv.enable_vcn = false;
        h->dmub_mock_enabled = true;
        h->vfct_data = vfct;
        h->vfct_len = (uint32_t)sizeof(vfct);
        /* Seed live foreign UEFI GOP DMCUB state. */
        h->regs[h->dmu_base2 + 0x00CAu] = 0x00010000u; /* CC_DC_PIPE_DIS.DC_DMCUB_ENABLE=1 */
        h->regs[h->dmu_base2 + 0x01F6u] = 0x001900C6u; /* DMCUB_CNTL.ENABLE=1 (bit 16) */
        h->regs[h->dmu_base2 + 0x01E3u] = 0x00000002u; /* SCRATCH0 (GOP stub) */
        h->regs[h->dmu_base2 + 0x01E4u] = 0x00009766u; /* SCRATCH1 (GOP ver) */
        h->regs[h->dmu_base2 + 0x01F1u] = 0x00000080u; /* SCRATCH14 (GOP opts) */

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL,
               "M5_DMUB_LIFE_CREATE");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK && h->trap_calls == 0u,
               "M5_DMUB_LIFE_START");

        /* Sticky DMCUB_ENABLE fails halt closed (proving KMD aborts before VRAM/PSP). */
        h->dmub_mock_sticky_enable = true;
        EXPECT(nagi_phx_dmub_halt_foreign(a, &halt_info) == NAGI_PHX_ERR_IO &&
               (halt_info.post_cntl & 0x00010000u) == 0x00010000u,
               "M5_DMUB_HALT_STICKY_FAILS_CLOSED");
        h->dmub_mock_sticky_enable = false;

        /* Unconditional foreign halt succeeds cleanly before PSP LOAD_IP_FW(51). */
        EXPECT(nagi_phx_dmub_halt_foreign(a, &halt_info) == NAGI_PHX_OK &&
               halt_info.hw_supported == 1u &&
               (halt_info.post_cntl & 0x00010000u) == 0u &&
               halt_info.post_scratch0 == 0u &&
               h->trap_calls == 0u,
               "M5_DMUB_FOREIGN_HALT_OK");

        /* Missing, zero, and oversized (> 256 KiB) VFCT rejected with 0 VRAM alloc & 0 disk I/O. */
        dma_before = h->dma_alloc_count;
        fw_before = h->fw_load_count;
        EXPECT(nagi_phx_dmub_load_and_init(a, NULL, (uint32_t)sizeof(vfct), &boot_info) == NAGI_PHX_ERR_INVALID &&
               nagi_phx_dmub_load_and_init(a, vfct, 0u, &boot_info) == NAGI_PHX_ERR_INVALID &&
               nagi_phx_dmub_load_and_init(a, vfct, NAGI_PHX_DMUB_MAX_VBIOS_BYTES + 1u, &boot_info) == NAGI_PHX_ERR_INVALID &&
               !nagi_phx_dmub_has_resident_bo(a) &&
               h->dma_alloc_count == dma_before &&
               h->fw_load_count == fw_before,
               "M5_DMUB_BAD_VFCT_REJECTED_ZERO_ALLOC_IO");

        /* inst_const_bytes < 512 + meta rejected cleanly; FW released, 0 BO allocated. */
        {
            uint32_t fw_live_before = h->fw_load_count - h->fw_release_count;
            uint32_t dma_live_before = h->dma_alloc_count - h->dma_free_count;
            h->dmub_mock_bad_inst_underflow = true;
            EXPECT(nagi_phx_dmub_load_and_init(a, vfct, (uint32_t)sizeof(vfct), &boot_info) == NAGI_PHX_ERR_INVALID &&
                   !nagi_phx_dmub_has_resident_bo(a) &&
                   (h->fw_load_count - h->fw_release_count) == fw_live_before &&
                   (h->dma_alloc_count - h->dma_free_count) == dma_live_before,
                   "M5_DMUB_INST_UNDERFLOW_REJECTED_CLEAN");
            h->dmub_mock_bad_inst_underflow = false;
        }

        /* Auto-load timeout fails soft: halts DMCUB and frees BOTH dmub_bo and dmub_fw -> NULL. */
        {
            uint32_t fw_live_before = h->fw_load_count - h->fw_release_count;
            uint32_t dma_live_before = h->dma_alloc_count - h->dma_free_count;
            h->dmub_mock_timeout_autoload = true;
            EXPECT(nagi_phx_dmub_load_and_init(a, vfct, (uint32_t)sizeof(vfct), &boot_info) == NAGI_PHX_ERR_TIMEOUT &&
                   !nagi_phx_dmub_has_resident_bo(a) &&
                   (h->regs[h->dmu_base2 + 0x01F6u] & 0x00010000u) == 0u &&
                   (h->fw_load_count - h->fw_release_count) == fw_live_before &&
                   (h->dma_alloc_count - h->dma_free_count) == dma_live_before,
                   "M5_DMUB_AUTOLOAD_TIMEOUT_FREES_BO_AND_FW");
            h->dmub_mock_timeout_autoload = false;
        }

        /* Happy-path DAL DMUB boot: PSP LOAD_IP_FW(51) while halted, SCRATCH14 == 0x02E0, CW3=VFCT. */
        EXPECT(nagi_phx_dmub_is_ready(NULL) == 0 && nagi_phx_dmub_is_ready(a) == 0,
               "M5_DMUB_NOT_READY_BEFORE_BOOT");
        EXPECT(nagi_phx_dmub_load_and_init(a, vfct, (uint32_t)sizeof(vfct), &boot_info) == NAGI_PHX_OK &&
               h->trap_calls == 0u &&
               nagi_phx_dmub_has_resident_bo(a) &&
               nagi_phx_dmub_is_ready(a) == 1 &&
               h->dmub_psp_load_count == 2u && /* 1 from timeout attempt + 1 here */
               h->dmub_psp_load_while_enabled == 0u &&
               boot_info.fw_version == 0x08006200u &&
               boot_info.scratch0 == 0x00000003u &&
               boot_info.scratch1 == 0x08006200u &&
               boot_info.scratch14 == 0x000002E0u &&
               boot_info.dmub_bo_size > 0u &&
               boot_info.dmub_bo_mc_addr != 0ULL &&
               boot_info.cw4_mc_addr > boot_info.dmub_bo_mc_addr,
               "M5_DMUB_BOOT_OK_SCRATCH14_02E0");

        bo_mc = boot_info.dmub_bo_mc_addr;
        bo_cpu = dma_mc_to_cpu(h, bo_mc, boot_info.dmub_bo_size);
        EXPECT(bo_cpu != NULL, "M5_DMUB_BO_CPU_FOUND");
        if (bo_cpu) {
            uint64_t cw3_mc = (uint64_t)h->regs[h->dmu_base2 + 0x01BBu] |
                              ((uint64_t)h->regs[h->dmu_base2 + 0x01BCu] << 32);
            uint64_t cw4_mc = (uint64_t)h->regs[h->dmu_base2 + 0x01BDu] |
                              ((uint64_t)h->regs[h->dmu_base2 + 0x01BEu] << 32);
            uint8_t *cw3_cpu = dma_mc_to_cpu(h, cw3_mc, sizeof(vfct));
            uint8_t *cw4_cpu = dma_mc_to_cpu(h, cw4_mc, 4096u);
            EXPECT(cw3_cpu != NULL && memcmp(cw3_cpu, vfct, sizeof(vfct)) == 0 &&
                   cw4_cpu != NULL && cw4_cpu[0] == 0u && cw4_cpu[4095] == 0u,
                   "M5_DMUB_CW3_VFCT_COPIED_AND_CW4_ZEROED");
            /* Dirty CW4, CW5, CW6, and entire post-CW6 region (including SHARED_STATE) to verify resume re-zeroes. */
            if (cw4_cpu) {
                memset(cw4_cpu, 0xA5, 4096u);
            }
            {
                uint64_t cw5_mc = (uint64_t)h->regs[h->dmu_base2 + 0x01BFu] |
                                  ((uint64_t)h->regs[h->dmu_base2 + 0x01C0u] << 32);
                uint64_t cw6_mc = (uint64_t)h->regs[h->dmu_base2 + 0x01C1u] |
                                  ((uint64_t)h->regs[h->dmu_base2 + 0x01C2u] << 32);
                uint8_t *cw5_cpu = dma_mc_to_cpu(h, cw5_mc, 4096u);
                uint8_t *cw6_cpu = dma_mc_to_cpu(h, cw6_mc, 4096u);
                uint32_t cw6_size = (h->regs[h->dmu_base2 + 0x01B3u] & 0x1FFFFFFFu) -
                                    (h->regs[h->dmu_base2 + 0x01ABu] & 0x1FFFFFFFu);
                uint64_t cw6_end_off = (cw6_mc - bo_mc) + (uint64_t)cw6_size;
                if (cw5_cpu) memset(cw5_cpu, 0x5Au, 4096u);
                if (cw6_cpu) memset(cw6_cpu, 0x3Cu, 4096u);
                if (cw6_end_off < (uint64_t)boot_info.dmub_bo_size) {
                    memset(bo_cpu + cw6_end_off, 0xC3u, (size_t)((uint64_t)boot_info.dmub_bo_size - cw6_end_off));
                }
            }
        }

        /* TDR: mode2_reset + order_stop halt DMUB BEFORE Mode 2 without freeing BO/FW! */
        h->dmub_halt_before_mode2 = 0u;
        EXPECT(nagi_phx_order_mode2_reset(a) == NAGI_PHX_OK &&
               h->dmub_halt_before_mode2 == 1u &&
               (h->regs[h->dmu_base2 + 0x01F6u] & 0x00010000u) == 0u &&
               nagi_phx_dmub_has_resident_bo(a) &&
               nagi_phx_dmub_is_ready(a) == 0,
               "M5_DMUB_TDR_MODE2_HALTS_WITHOUT_FREE");
        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK &&
               nagi_phx_dmub_has_resident_bo(a),
               "M5_DMUB_TDR_STOP_KEEPS_BO_AND_FW");

        /* TDR Restart: order_start + dmub_resume -> ZERO VRAM alloc, ZERO disk I/O, re-zeroes CW4/SHARED_STATE! */
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK && h->trap_calls == 0u,
               "M5_DMUB_TDR_RESTART_ORDER_START");
        dma_before = h->dma_alloc_count;
        fw_before = h->fw_load_count;
        psp_before = h->dmub_psp_load_count;
        EXPECT(nagi_phx_dmub_resume(a, vfct, (uint32_t)sizeof(vfct), &tdr_info) == NAGI_PHX_OK &&
               h->dma_alloc_count == dma_before &&
               h->fw_load_count == fw_before &&
               h->dmub_psp_load_count == psp_before + 1u &&
               tdr_info.dmub_bo_mc_addr == bo_mc &&
               tdr_info.scratch0 == 0x00000003u &&
               tdr_info.scratch14 == 0x000002E0u,
               "M5_DMUB_TDR_RESUME_ZERO_ALLOC_ZERO_IO");
        if (bo_cpu) {
            uint64_t cw4_mc = (uint64_t)h->regs[h->dmu_base2 + 0x01BDu] |
                              ((uint64_t)h->regs[h->dmu_base2 + 0x01BEu] << 32);
            uint64_t cw5_mc = (uint64_t)h->regs[h->dmu_base2 + 0x01BFu] |
                              ((uint64_t)h->regs[h->dmu_base2 + 0x01C0u] << 32);
            uint64_t cw6_mc = (uint64_t)h->regs[h->dmu_base2 + 0x01C1u] |
                              ((uint64_t)h->regs[h->dmu_base2 + 0x01C2u] << 32);
            uint8_t *cw4_cpu = dma_mc_to_cpu(h, cw4_mc, 4096u);
            uint8_t *cw5_cpu = dma_mc_to_cpu(h, cw5_mc, 4096u);
            uint8_t *cw6_cpu = dma_mc_to_cpu(h, cw6_mc, 4096u);
            uint32_t cw6_size = (h->regs[h->dmu_base2 + 0x01B3u] & 0x1FFFFFFFu) -
                                (h->regs[h->dmu_base2 + 0x01ABu] & 0x1FFFFFFFu);
            uint64_t cw6_end_off = (cw6_mc - bo_mc) + (uint64_t)cw6_size;
            uint32_t shs_zero_run = 0u;
            uint32_t cur_run = 0u;
            for (uint64_t off = cw6_end_off; off < (uint64_t)boot_info.dmub_bo_size; off++) {
                if (bo_cpu[off] == 0u) {
                    cur_run++;
                    if (cur_run > shs_zero_run) {
                        shs_zero_run = cur_run;
                    }
                } else {
                    cur_run = 0u;
                }
            }
            EXPECT(cw4_cpu != NULL && cw4_cpu[0] == 0u && cw4_cpu[4095] == 0u &&
                   cw5_cpu != NULL && cw5_cpu[0] == 0u && cw5_cpu[4095] == 0u &&
                   cw6_cpu != NULL && cw6_cpu[0] == 0u && cw6_cpu[4095] == 0u &&
                   shs_zero_run >= 256u,
                   "M5_DMUB_TDR_RESUME_REZEROED_CW4_CW5_CW6_SHARED_STATE");
        }

        /* D3 -> D0: order_d3 halts DMUB BEFORE PSP DESTROY_TMR while keeping BO/FW resident. */
        h->psp_saw_destroy_tmr = false;
        h->dmub_halt_before_psp_destroy = 0u;
        EXPECT(nagi_phx_order_d3(a) == NAGI_PHX_OK &&
               h->dmub_halt_before_psp_destroy > 0u &&
               (h->regs[h->dmu_base2 + 0x01F6u] & 0x00010000u) == 0u &&
               nagi_phx_dmub_has_resident_bo(a),
               "M5_DMUB_D3_HALTS_BEFORE_PSP_DESTROY_KEEPS_BO");
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK, "M5_DMUB_D0_START");
        dma_before = h->dma_alloc_count;
        fw_before = h->fw_load_count;
        psp_before = h->dmub_psp_load_count;
        /* NULL vbios_rom exercises ops.read_vfct path. */
        EXPECT(nagi_phx_dmub_resume(a, NULL, 0u, &d0_info) == NAGI_PHX_OK &&
               h->dma_alloc_count == dma_before &&
               h->fw_load_count == fw_before &&
               h->dmub_psp_load_count == psp_before + 1u &&
               d0_info.scratch0 == 0x00000003u &&
               d0_info.scratch14 == 0x000002E0u,
               "M5_DMUB_D0_RESUME_VIA_READ_VFCT_ZERO_ALLOC_IO");

        /* S0ix: modern_standby_enter -> simulate DMUB reset -> modern_standby_exit auto-resumes! */
        EXPECT(nagi_phx_order_modern_standby_enter(a) == NAGI_PHX_OK, "M5_DMUB_S0IX_ENTER");
        h->regs[h->dmu_base2 + 0x01F6u] = 0u;
        h->regs[h->dmu_base2 + 0x01E3u] = 0u;
        h->regs[h->dmu_base2 + 0x0200u] = 1u;
        dma_before = h->dma_alloc_count;
        fw_before = h->fw_load_count;
        psp_before = h->dmub_psp_load_count;
        EXPECT(nagi_phx_order_modern_standby_exit(a) == NAGI_PHX_OK &&
               h->dma_alloc_count == dma_before &&
               h->fw_load_count == fw_before &&
               h->dmub_psp_load_count == psp_before + 1u &&
               nagi_phx_dmub_is_ready(a) == 1 &&
               h->regs[h->dmu_base2 + 0x01E3u] == 0x00000003u &&
               h->regs[h->dmu_base2 + 0x01F1u] == 0x000002E0u,
               "M5_DMUB_S0IX_EXIT_AUTO_RESUME_ZERO_ALLOC_IO");

        /* Active GOP stub (DMCUB_ENABLE=1, SCRATCH0=0x2) on resume: must halt
         * BEFORE touching CW3..CW6/SHARED_STATE or calling PSP LOAD_IP_FW(51). */
        {
            uint32_t halt_before = h->dmub_halt_count;
            uint32_t psp_b = h->dmub_psp_load_count;
            uint64_t cw4_mc = (uint64_t)h->regs[h->dmu_base2 + 0x01BDu] |
                              ((uint64_t)h->regs[h->dmu_base2 + 0x01BEu] << 32);
            uint8_t *cw4_cpu = dma_mc_to_cpu(h, cw4_mc, 4096u);
            if (cw4_cpu) {
                memset(cw4_cpu, 0xA5u, 4096u);
            }
            h->regs[h->dmu_base2 + 0x01F6u] = 0x001900C6u; /* DMCUB_ENABLE=1 */
            h->regs[h->dmu_base2 + 0x01E3u] = 0x00000002u; /* GOP stub (dal_fw=0) */
            h->dmub_psp_load_while_enabled = 0u;
            EXPECT(nagi_phx_dmub_resume(a, vfct, (uint32_t)sizeof(vfct), &d0_info) == NAGI_PHX_OK &&
                   h->dmub_halt_count > halt_before &&
                   h->dmub_psp_load_count == psp_b + 1u &&
                   h->dmub_psp_load_while_enabled == 0u &&
                   nagi_phx_dmub_is_ready(a) == 1 &&
                   cw4_cpu != NULL && cw4_cpu[0] == 0u && cw4_cpu[4095] == 0u,
                   "M5_DMUB_RESUME_ACTIVE_STUB_HALTS_BEFORE_PSP");
        }

        /* Pre-hw_init failure (PSP LOAD_IP_FW fails) MUST clear dmub_hw_started
         * so nagi_phx_dmub_is_ready() == 0, and S0ix exit MUST propagate the error. */
        EXPECT(nagi_phx_gfx_set_power_state(a, NAGI_PHX_GFX_POWER_ON) == NAGI_PHX_OK,
               "M5_DMUB_PRE_S0IX_FAIL_POWER_ON");
        EXPECT(nagi_phx_order_modern_standby_enter(a) == NAGI_PHX_OK,
               "M5_DMUB_S0IX_FAIL_ENTER");
        h->regs[h->dmu_base2 + 0x01F6u] = 0x001900C6u; /* active stub forces reload */
        h->regs[h->dmu_base2 + 0x01E3u] = 0x00000002u;
        h->dmub_mock_fail_psp_load = true;
        EXPECT(nagi_phx_order_modern_standby_exit(a) != NAGI_PHX_OK &&
               (h->regs[h->dmu_base2 + 0x01F6u] & 0x00010000u) == 0u &&
               nagi_phx_dmub_is_ready(a) == 0 &&
               nagi_phx_dmub_has_resident_bo(a),
               "M5_DMUB_S0IX_EXIT_PROPAGATES_FAIL_AND_CLEARS_READY");
        h->dmub_mock_fail_psp_load = false;

        /* Re-verify POWER_ON after S0ix exit per ADR 0022 before final stop. */
        EXPECT(nagi_phx_gfx_set_power_state(a, NAGI_PHX_GFX_POWER_ON) == NAGI_PHX_OK,
               "M5_DMUB_S0IX_RESTORE_POWER_ON");

        /* Adapter destroy frees BOTH dmub_bo and dmub_fw with 0 leaks! */
        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK, "M5_DMUB_LIFE_FINAL_STOP");
        nagi_phx_adapter_destroy(a);
        EXPECT(h->trap_calls == 0u && host_has_zero_leaks(h), "M5_DMUB_LIFE_DESTROY_ZERO_LEAKS");
        free(h);
    }

    /* Part B: Boot soft-fail -> TDR restart skips DMUB cleanly (0 VRAM alloc, 0 disk I/O). */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxDmubBootInfo info;
        uint32_t dma_before, fw_before;

        EXPECT(h != NULL, "M5_DMUB_SOFTFAIL_HOST");
        if (!h) {
            return;
        }
        init_m5_host(h, &ops, 282u, 0u);
        make_m5_inventory(&inv, 0u);
        inv.enable_vcn = false;
        h->dmub_mock_enabled = true;
        h->dmub_mock_missing_fw = true;
        h->regs[h->dmu_base2 + 0x00CAu] = (1u << 16);

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL,
               "M5_DMUB_SOFTFAIL_CREATE");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK, "M5_DMUB_SOFTFAIL_START");
        EXPECT(nagi_phx_dmub_load_and_init(a, vfct, (uint32_t)sizeof(vfct), &info) == NAGI_PHX_ERR_NODEV &&
               !nagi_phx_dmub_has_resident_bo(a),
               "M5_DMUB_SOFTFAIL_NO_RESIDENT_BO");
        EXPECT(nagi_phx_order_mode2_reset(a) == NAGI_PHX_OK &&
               nagi_phx_order_stop(a) == NAGI_PHX_OK &&
               nagi_phx_order_start(a) == NAGI_PHX_OK,
               "M5_DMUB_SOFTFAIL_TDR_CYCLE");
        dma_before = h->dma_alloc_count;
        fw_before = h->fw_load_count;
        EXPECT(nagi_phx_dmub_resume(a, vfct, (uint32_t)sizeof(vfct), &info) == NAGI_PHX_ERR_NOT_READY &&
               h->dma_alloc_count == dma_before &&
               h->fw_load_count == fw_before,
               "M5_DMUB_SOFTFAIL_TDR_SKIP_ZERO_ALLOC_IO");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "M5_DMUB_SOFTFAIL_ZERO_LEAKS");
        free(h);
    }

    /* Part C: Reset failure during stop quarantines dmub_bo & forbids same-boot rebind. */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxDmubBootInfo info;
        NagiPhxStatus st;

        EXPECT(h != NULL, "M5_DMUB_QUAR_HOST");
        if (!h) {
            return;
        }
        init_m5_host(h, &ops, 283u, 0u);
        make_m5_inventory(&inv, 0u);
        inv.enable_vcn = false;
        h->dmub_mock_enabled = true;
        h->regs[h->dmu_base2 + 0x00CAu] = (1u << 16);

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL,
               "M5_DMUB_QUAR_CREATE");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK, "M5_DMUB_QUAR_START");
        EXPECT(nagi_phx_dmub_load_and_init(a, vfct, (uint32_t)sizeof(vfct), &info) == NAGI_PHX_OK &&
               nagi_phx_dmub_has_resident_bo(a),
               "M5_DMUB_QUAR_BOOT_OK");

        h->dmub_mock_sticky_enable = true;
        EXPECT(nagi_phx_order_stop(a) != NAGI_PHX_OK &&
               !nagi_phx_dmub_has_resident_bo(a) &&
               nagi_phx_dmub_is_ready(a) == 0 &&
               nagi_phx_get_status(a, &st) == NAGI_PHX_OK &&
               st.same_boot_rebind_forbidden,
               "M5_DMUB_QUAR_STICKY_STOP_QUARANTINES");

        /* Confirming GPU halt releases quarantined BO cleanly on destroy. */
        EXPECT(nagi_phx_confirm_gpu_halt(a) == NAGI_PHX_OK, "M5_DMUB_QUAR_CONFIRM_HALT");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "M5_DMUB_QUAR_ZERO_LEAKS");
        free(h);
    }

    /* Part D: Resume with active DMCUB whose reset fails (sticky DMCUB_ENABLE=1)
     * MUST fail closed BEFORE any CW3..CW6/SHARED_STATE write or PSP LOAD_IP_FW(51),
     * quarantine dmub_bo, clear dmub_hw_started, and set same_boot_rebind_forbidden. */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxDmubBootInfo info;
        NagiPhxStatus st;
        uint64_t cw4_mc;
        uint8_t *cw4_cpu;
        uint32_t psp_before;

        EXPECT(h != NULL, "M5_DMUB_STICKY_RESUME_HOST");
        if (!h) {
            return;
        }
        init_m5_host(h, &ops, 284u, 0u);
        make_m5_inventory(&inv, 0u);
        inv.enable_vcn = false;
        h->dmub_mock_enabled = true;
        h->regs[h->dmu_base2 + 0x00CAu] = (1u << 16);

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL,
               "M5_DMUB_STICKY_RESUME_CREATE");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK, "M5_DMUB_STICKY_RESUME_START");
        EXPECT(nagi_phx_dmub_load_and_init(a, vfct, (uint32_t)sizeof(vfct), &info) == NAGI_PHX_OK &&
               nagi_phx_dmub_is_ready(a) == 1,
               "M5_DMUB_STICKY_RESUME_BOOT_OK");

        cw4_mc = (uint64_t)h->regs[h->dmu_base2 + 0x01BDu] |
                 ((uint64_t)h->regs[h->dmu_base2 + 0x01BEu] << 32);
        cw4_cpu = dma_mc_to_cpu(h, cw4_mc, 4096u);
        EXPECT(cw4_cpu != NULL, "M5_DMUB_STICKY_RESUME_CW4_CPU");
        if (cw4_cpu) {
            memset(cw4_cpu, 0x77u, 4096u);
        }

        /* Simulate wedged/foreign active DMCUB with sticky ENABLE=1 on resume. */
        h->regs[h->dmu_base2 + 0x01F6u] = 0x001900C6u;
        h->regs[h->dmu_base2 + 0x01E3u] = 0x00000002u;
        h->dmub_mock_sticky_enable = true;
        psp_before = h->dmub_psp_load_count;
        EXPECT(nagi_phx_dmub_resume(a, vfct, (uint32_t)sizeof(vfct), &info) == NAGI_PHX_ERR_IO &&
               h->dmub_psp_load_count == psp_before &&
               cw4_cpu != NULL && cw4_cpu[0] == 0x77u && cw4_cpu[4095] == 0x77u &&
               nagi_phx_dmub_is_ready(a) == 0 &&
               !nagi_phx_dmub_has_resident_bo(a) &&
               nagi_phx_get_status(a, &st) == NAGI_PHX_OK &&
               st.same_boot_rebind_forbidden,
               "M5_DMUB_STICKY_RESUME_ZERO_VRAM_ZERO_PSP_QUARANTINES");

        h->dmub_mock_sticky_enable = false;
        EXPECT(nagi_phx_confirm_gpu_halt(a) == NAGI_PHX_OK, "M5_DMUB_STICKY_RESUME_CONFIRM_HALT");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "M5_DMUB_STICKY_RESUME_ZERO_LEAKS");
        free(h);
    }

    /* Part E: Trap injected during load_and_init() and resume() AFTER
     * DMCUB_ENABLE=1: unwind_enter/leave MUST let reset MMIO writes through so
     * DMCUB_ENABLE returns to 0 instead of being silently dropped. */
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxDmubBootInfo info;
        NagiPhxStatus st;
        uint32_t halt_before;

        EXPECT(h != NULL, "M5_DMUB_TRAP_LOAD_HOST");
        if (!h) {
            return;
        }
        init_m5_host(h, &ops, 285u, 0u);
        make_m5_inventory(&inv, 0u);
        inv.enable_vcn = false;
        h->dmub_mock_enabled = true;
        h->regs[h->dmu_base2 + 0x00CAu] = (1u << 16);

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL,
               "M5_DMUB_TRAP_LOAD_CREATE");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK, "M5_DMUB_TRAP_LOAD_START");

        /* Trap on first SCRATCH0 read during wait_for_auto_load after release. */
        halt_before = h->dmub_halt_count;
        h->dmub_mock_trap_on_scratch0_read_once = true;
        EXPECT(nagi_phx_dmub_load_and_init(a, vfct, (uint32_t)sizeof(vfct), &info) != NAGI_PHX_OK &&
               h->dmub_halt_count > halt_before &&
               (h->regs[h->dmu_base2 + 0x01F6u] & 0x00010000u) == 0u &&
               nagi_phx_dmub_is_ready(a) == 0 &&
               !nagi_phx_dmub_has_resident_bo(a) &&
               nagi_phx_get_status(a, &st) == NAGI_PHX_OK &&
               st.trapped &&
               !st.same_boot_rebind_forbidden,
               "M5_DMUB_TRAP_IN_LOAD_UNWIND_HALTS_DMCUB");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "M5_DMUB_TRAP_LOAD_ZERO_LEAKS");
        free(h);
    }
    {
        M5Host *h = (M5Host *)calloc(1u, sizeof(*h));
        NagiPhxHostOps ops;
        NagiPhxInventory inv;
        NagiPhxAdapter *a = NULL;
        NagiPhxDmubBootInfo info;
        NagiPhxStatus st;
        uint32_t halt_before;

        EXPECT(h != NULL, "M5_DMUB_TRAP_RESUME_HOST");
        if (!h) {
            return;
        }
        init_m5_host(h, &ops, 286u, 0u);
        make_m5_inventory(&inv, 0u);
        inv.enable_vcn = false;
        h->dmub_mock_enabled = true;
        h->regs[h->dmu_base2 + 0x00CAu] = (1u << 16);

        EXPECT(nagi_phx_adapter_create(&inv, &ops, &a) == NAGI_PHX_OK && a != NULL,
               "M5_DMUB_TRAP_RESUME_CREATE");
        h->self_adapter = a;
        EXPECT(nagi_phx_order_start(a) == NAGI_PHX_OK, "M5_DMUB_TRAP_RESUME_START");
        EXPECT(nagi_phx_dmub_load_and_init(a, vfct, (uint32_t)sizeof(vfct), &info) == NAGI_PHX_OK &&
               nagi_phx_dmub_is_ready(a) == 1,
               "M5_DMUB_TRAP_RESUME_BOOT_OK");
        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK &&
               nagi_phx_order_start(a) == NAGI_PHX_OK,
               "M5_DMUB_TRAP_RESUME_CYCLE");

        halt_before = h->dmub_halt_count;
        h->dmub_mock_trap_on_scratch0_read_once = true;
        EXPECT(nagi_phx_dmub_resume(a, vfct, (uint32_t)sizeof(vfct), &info) != NAGI_PHX_OK &&
               h->dmub_halt_count > halt_before &&
               (h->regs[h->dmu_base2 + 0x01F6u] & 0x00010000u) == 0u &&
               nagi_phx_dmub_is_ready(a) == 0 &&
               nagi_phx_get_status(a, &st) == NAGI_PHX_OK &&
               st.trapped &&
               !st.same_boot_rebind_forbidden,
               "M5_DMUB_TRAP_IN_RESUME_UNWIND_HALTS_DMCUB");
        EXPECT(nagi_phx_order_stop(a) == NAGI_PHX_OK, "M5_DMUB_TRAP_RESUME_FINAL_STOP");
        nagi_phx_adapter_destroy(a);
        EXPECT(host_has_zero_leaks(h), "M5_DMUB_TRAP_RESUME_ZERO_LEAKS");
        free(h);
    }
}

int main(void)
{
    test_m5_full_bringup_and_runtime();
    test_m5_mes_timeout_wb_quarantine();
    test_m5_per_step_fault_injection();
    test_m5_d3_zero_mmio_and_idempotent();
    test_m5_two_concurrent_adapters();
    test_m5_live_address_config();
    test_m5_safety_hardening_suite();
    test_m5_real_legion_go_512k_bar5_nbio_smn();
    test_m5_m4_live_silicon_regressions();
    test_m5r7_silicon_fixes();
    test_m5_wave1_submit_elision_and_smu_clocks();
    test_m5_wave3c_runtime_gfxoff();
    test_m5_wave3d_smu_unlock_auto_dpm();
    test_m5_phoenix_cg_pg_parity();
    test_m5_phoenix_dpm_table_boot_logs();
    test_m5_phoenix_vcn_v1a();
    test_m5_start_dma_refusal_zero_leaks();
    test_m5_mes_partial_init_between_retries();
    test_m5_psp_load_dmub_fw();
    test_m5_dmub_full_lifecycle();

    printf("M5_SUMMARY: fails=%d\n", g_m5_fails);
    return (g_m5_fails == 0) ? 0 : 1;
}
