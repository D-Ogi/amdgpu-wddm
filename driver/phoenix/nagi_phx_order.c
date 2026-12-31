/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Phoenix Order Owner (ADR 0022).
 *
 * One readable top-to-bottom procedure for each Phoenix lifecycle transition:
 *   - nagi_phx_order_start  (with acquire journal + exact 1x reverse unwind on any failure)
 *   - nagi_phx_order_stop
 *   - nagi_phx_order_d3
 *   - nagi_phx_order_modern_standby_enter / exit (keeps PSP/GFX/MES/SDMA alive per ADR 0022)
 *   - nagi_phx_order_hibernate (graphics reset before MP1 unload; state unknown after transition)
 *   - nagi_phx_order_mode2_reset (MP1 13.0.4 Mode 2 reset; state unknown until rechecked)
 */
#define SWSMU_CODE_LAYER_L2
#include "nagi_phx_internal.h"
#include "smu_cmn.h"
#include "smu13_driver_if_v13_0_4.h"
#include "gc/gc_11_0_0_offset.h"
#include "gc/gc_11_0_0_sh_mask.h"
#include "mmhub/mmhub_3_0_1_offset.h"
#include "mmhub/mmhub_3_0_1_sh_mask.h"
#include "vcn/vcn_4_0_0_offset.h"
#include "vcn/vcn_4_0_0_sh_mask.h"

/* Exact GC 11.0.1 RLC bootload status offset (matches Linux v7.3 gfx_v11_0.c:62-63). */
#define regRLC_RLCS_BOOTLOAD_STATUS_gc_11_0_1          0x4e7eu
#define regRLC_RLCS_BOOTLOAD_STATUS_gc_11_0_1_BASE_IDX 1u

/* Read-back verify written VMID0 (GART) AND ALL VMIDs 1..15 (driver 1..7 + MES 8..15)
 * context registers on MMHUB / GFXHUB right after gart_enable so any single-field corruption fails
 * closed BEFORE CP starts! */
static int verify_mmhub_vm_context_readback(NagiPhxAdapter *a)
{
    struct amdgpu_device *adev = &a->adev;
    struct amdgpu_vmhub *hub = &adev->vmhub[AMDGPU_MMHUB0(0)];
    uint32_t before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
    uint64_t expected_ptb;
    uint32_t cntl0, ptb_lo, ptb_hi, start_lo, start_hi, end_lo, end_hi;
    uint32_t expect_retry = adev->gmc.noretry ? 0u : 1u;

    if (!adev->gart.bo) {
        return NAGI_PHX_ERR_INVALID;
    }
    expected_ptb = amdgpu_gmc_pd_addr(adev->gart.bo);
    if (expected_ptb == 0ULL || __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
        return NAGI_PHX_ERR_IO;
    }
    cntl0    = RREG32_SOC15(MMHUB, 0, regMMVM_CONTEXT0_CNTL);
    ptb_lo   = RREG32_SOC15(MMHUB, 0, regMMVM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32);
    ptb_hi   = RREG32_SOC15(MMHUB, 0, regMMVM_CONTEXT0_PAGE_TABLE_BASE_ADDR_HI32);
    start_lo = RREG32_SOC15(MMHUB, 0, regMMVM_CONTEXT0_PAGE_TABLE_START_ADDR_LO32);
    start_hi = RREG32_SOC15(MMHUB, 0, regMMVM_CONTEXT0_PAGE_TABLE_START_ADDR_HI32);
    end_lo   = RREG32_SOC15(MMHUB, 0, regMMVM_CONTEXT0_PAGE_TABLE_END_ADDR_LO32);
    end_hi   = RREG32_SOC15(MMHUB, 0, regMMVM_CONTEXT0_PAGE_TABLE_END_ADDR_HI32);

    if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
        return nagi_phx_first_or_last_error(a);
    }
    if (REG_GET_FIELD(cntl0, MMVM_CONTEXT0_CNTL, ENABLE_CONTEXT) != 1u ||
        REG_GET_FIELD(cntl0, MMVM_CONTEXT0_CNTL, PAGE_TABLE_DEPTH) != 0u ||
        REG_GET_FIELD(cntl0, MMVM_CONTEXT0_CNTL, PAGE_TABLE_BLOCK_SIZE) != 0u ||
        REG_GET_FIELD(cntl0, MMVM_CONTEXT0_CNTL, RETRY_PERMISSION_OR_INVALID_PAGE_FAULT) != 0u ||
        ptb_lo != lower_32_bits(expected_ptb) ||
        ptb_hi != upper_32_bits(expected_ptb) ||
        start_lo != (u32)(adev->gmc.gart_start >> 12) ||
        start_hi != (u32)(adev->gmc.gart_start >> 44) ||
        end_lo != (u32)(adev->gmc.gart_end >> 12) ||
        end_hi != (u32)(adev->gmc.gart_end >> 44)) {
        return NAGI_PHX_ERR_IO;
    }
    for (uint32_t i = 0u; i <= 14u; i++) {
        uint32_t cntl_i       = RREG32_SOC15_OFFSET(MMHUB, 0, regMMVM_CONTEXT1_CNTL, i * hub->ctx_distance);
        uint32_t ci_start_lo  = RREG32_SOC15_OFFSET(MMHUB, 0, regMMVM_CONTEXT1_PAGE_TABLE_START_ADDR_LO32, i * hub->ctx_addr_distance);
        uint32_t ci_start_hi  = RREG32_SOC15_OFFSET(MMHUB, 0, regMMVM_CONTEXT1_PAGE_TABLE_START_ADDR_HI32, i * hub->ctx_addr_distance);
        uint32_t ci_end_lo    = RREG32_SOC15_OFFSET(MMHUB, 0, regMMVM_CONTEXT1_PAGE_TABLE_END_ADDR_LO32, i * hub->ctx_addr_distance);
        uint32_t ci_end_hi    = RREG32_SOC15_OFFSET(MMHUB, 0, regMMVM_CONTEXT1_PAGE_TABLE_END_ADDR_HI32, i * hub->ctx_addr_distance);
        if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
            return nagi_phx_first_or_last_error(a);
        }
        if (REG_GET_FIELD(cntl_i, MMVM_CONTEXT1_CNTL, ENABLE_CONTEXT) != 1u ||
            REG_GET_FIELD(cntl_i, MMVM_CONTEXT1_CNTL, PAGE_TABLE_DEPTH) != adev->vm_manager.num_level ||
            REG_GET_FIELD(cntl_i, MMVM_CONTEXT1_CNTL, PAGE_TABLE_BLOCK_SIZE) != (adev->vm_manager.block_size - 9u) ||
            REG_GET_FIELD(cntl_i, MMVM_CONTEXT1_CNTL, RETRY_PERMISSION_OR_INVALID_PAGE_FAULT) != expect_retry ||
            ci_start_lo != 0u || ci_start_hi != 0u ||
            ci_end_lo != lower_32_bits(adev->vm_manager.max_pfn - 1ULL) ||
            ci_end_hi != upper_32_bits(adev->vm_manager.max_pfn - 1ULL)) {
            return NAGI_PHX_ERR_IO;
        }
    }
    return NAGI_PHX_OK;
}

static int verify_gfxhub_vm_context_readback(NagiPhxAdapter *a)
{
    struct amdgpu_device *adev = &a->adev;
    struct amdgpu_vmhub *hub = &adev->vmhub[AMDGPU_GFXHUB(0)];
    uint32_t before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
    uint64_t expected_ptb;
    uint32_t cntl0, ptb_lo, ptb_hi, start_lo, start_hi, end_lo, end_hi;
    uint32_t expect_retry = adev->gmc.noretry ? 0u : 1u;

    if (!adev->gart.bo) {
        return NAGI_PHX_ERR_INVALID;
    }
    expected_ptb = amdgpu_gmc_pd_addr(adev->gart.bo);
    if (expected_ptb == 0ULL || __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
        return NAGI_PHX_ERR_IO;
    }
    cntl0    = RREG32_SOC15(GC, 0, regGCVM_CONTEXT0_CNTL);
    ptb_lo   = RREG32_SOC15(GC, 0, regGCVM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32);
    ptb_hi   = RREG32_SOC15(GC, 0, regGCVM_CONTEXT0_PAGE_TABLE_BASE_ADDR_HI32);
    start_lo = RREG32_SOC15(GC, 0, regGCVM_CONTEXT0_PAGE_TABLE_START_ADDR_LO32);
    start_hi = RREG32_SOC15(GC, 0, regGCVM_CONTEXT0_PAGE_TABLE_START_ADDR_HI32);
    end_lo   = RREG32_SOC15(GC, 0, regGCVM_CONTEXT0_PAGE_TABLE_END_ADDR_LO32);
    end_hi   = RREG32_SOC15(GC, 0, regGCVM_CONTEXT0_PAGE_TABLE_END_ADDR_HI32);

    if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
        return nagi_phx_first_or_last_error(a);
    }
    if (REG_GET_FIELD(cntl0, GCVM_CONTEXT0_CNTL, ENABLE_CONTEXT) != 1u ||
        REG_GET_FIELD(cntl0, GCVM_CONTEXT0_CNTL, PAGE_TABLE_DEPTH) != 0u ||
        REG_GET_FIELD(cntl0, GCVM_CONTEXT0_CNTL, PAGE_TABLE_BLOCK_SIZE) != 0u ||
        REG_GET_FIELD(cntl0, GCVM_CONTEXT0_CNTL, RETRY_PERMISSION_OR_INVALID_PAGE_FAULT) != 0u ||
        ptb_lo != lower_32_bits(expected_ptb) ||
        ptb_hi != upper_32_bits(expected_ptb) ||
        start_lo != (u32)(adev->gmc.gart_start >> 12) ||
        start_hi != (u32)(adev->gmc.gart_start >> 44) ||
        end_lo != (u32)(adev->gmc.gart_end >> 12) ||
        end_hi != (u32)(adev->gmc.gart_end >> 44)) {
        return NAGI_PHX_ERR_IO;
    }
    for (uint32_t i = 0u; i <= 14u; i++) {
        uint32_t cntl_i       = RREG32_SOC15_OFFSET(GC, 0, regGCVM_CONTEXT1_CNTL, i * hub->ctx_distance);
        uint32_t ci_start_lo  = RREG32_SOC15_OFFSET(GC, 0, regGCVM_CONTEXT1_PAGE_TABLE_START_ADDR_LO32, i * hub->ctx_addr_distance);
        uint32_t ci_start_hi  = RREG32_SOC15_OFFSET(GC, 0, regGCVM_CONTEXT1_PAGE_TABLE_START_ADDR_HI32, i * hub->ctx_addr_distance);
        uint32_t ci_end_lo    = RREG32_SOC15_OFFSET(GC, 0, regGCVM_CONTEXT1_PAGE_TABLE_END_ADDR_LO32, i * hub->ctx_addr_distance);
        uint32_t ci_end_hi    = RREG32_SOC15_OFFSET(GC, 0, regGCVM_CONTEXT1_PAGE_TABLE_END_ADDR_HI32, i * hub->ctx_addr_distance);
        if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
            return nagi_phx_first_or_last_error(a);
        }
        if (REG_GET_FIELD(cntl_i, GCVM_CONTEXT1_CNTL, ENABLE_CONTEXT) != 1u ||
            REG_GET_FIELD(cntl_i, GCVM_CONTEXT1_CNTL, PAGE_TABLE_DEPTH) != adev->vm_manager.num_level ||
            REG_GET_FIELD(cntl_i, GCVM_CONTEXT1_CNTL, PAGE_TABLE_BLOCK_SIZE) != (adev->vm_manager.block_size - 9u) ||
            REG_GET_FIELD(cntl_i, GCVM_CONTEXT1_CNTL, RETRY_PERMISSION_OR_INVALID_PAGE_FAULT) != expect_retry ||
            ci_start_lo != 0u || ci_start_hi != 0u ||
            ci_end_lo != lower_32_bits(adev->vm_manager.max_pfn - 1ULL) ||
            ci_end_hi != upper_32_bits(adev->vm_manager.max_pfn - 1ULL)) {
            return NAGI_PHX_ERR_IO;
        }
    }
    return NAGI_PHX_OK;
}

void nagi_phx_sync_journal_quarantine(NagiPhxAdapter *a)
{
    if (!a) {
        return;
    }
    a->journal.gpu_halt_confirmed = __atomic_load_n(&a->gpu_halt_confirmed, __ATOMIC_ACQUIRE);
    a->journal.same_boot_rebind_forbidden = __atomic_load_n(&a->same_boot_rebind_forbidden, __ATOMIC_ACQUIRE);
    a->journal.live_resources = __atomic_load_n(&a->live_resources, __ATOMIC_ACQUIRE);
    a->journal.quarantined_resources = __atomic_load_n(&a->quarantined_resources, __ATOMIC_ACQUIRE);
    a->journal.completed_releases = __atomic_load_n(&a->completed_releases, __ATOMIC_ACQUIRE);
}

static void journal_reset(NagiPhxAdapter *a)
{
    NagiPhxAcquireJournal *j = &a->journal;
    memset(j, 0, sizeof(*j));
    j->failed_step = -1;
    j->first_cleanup_step = -1;
    j->last_substage_step = -1;
    a->nbio_substage_mask = 0u;
    a->cg_pg_substage_mask = 0u;
    nagi_phx_sync_journal_quarantine(a);
}

static void journal_record_acquire(NagiPhxAcquireJournal *j, NagiPhxStepId step)
{
    uint32_t bit = 1u << (uint32_t)step;
    if ((j->acquired_mask & bit) != 0u) {
        return;
    }
    j->acquired_mask |= bit;
    if (j->acquire_count < NAGI_PHX_MAX_JOURNAL_STEPS) {
        j->acquire_order[j->acquire_count++] = (uint32_t)step;
    }
}

_Static_assert((size_t)AMDGPU_MAX_MES_PIPES <= ARRAY_SIZE(((struct amdgpu_mes *)0)->mqd_backup),
               "AMDGPU_MAX_MES_PIPES exceeds mqd_backup array size");
_Static_assert((size_t)AMDGPU_MAX_MES_PIPES <= ARRAY_SIZE(((struct amdgpu_mes *)0)->eop_gpu_obj),
               "AMDGPU_MAX_MES_PIPES exceeds eop_gpu_obj array size");

static bool m5_mes_has_partial_sw_state(const NagiPhxAdapter *a)
{
    const struct amdgpu_mes *mes = &a->adev.mes;
    for (size_t i = 0u; i < ARRAY_SIZE(mes->eop_gpu_obj); i++) {
        if (mes->eop_gpu_obj[i] != NULL) {
            return true;
        }
    }
    for (size_t i = 0u; i < ARRAY_SIZE(mes->mqd_backup); i++) {
        if (mes->mqd_backup[i] != NULL) {
            return true;
        }
    }
    for (size_t i = 0u; i < ARRAY_SIZE(mes->resource_1); i++) {
        if (mes->resource_1[i] != NULL) {
            return true;
        }
    }
    if (mes->ring[0].mqd_obj != NULL || mes->ring[0].ring_obj != NULL || mes->ring[0].adev != NULL) {
        return true;
    }
    if (a->adev.enable_mes_kiq &&
        (a->adev.gfx.kiq[0].ring.mqd_obj != NULL ||
         a->adev.gfx.kiq[0].ring.ring_obj != NULL ||
         a->adev.gfx.kiq[0].ring.adev != NULL)) {
        return true;
    }
    return false;
}

static void m5_sw_fini_engines(NagiPhxAdapter *a)
{
    struct amdgpu_ip_block blk;
    if (!a || !a->m5_sw_initialized) {
        return;
    }
    memset(&blk, 0, sizeof(blk));
    blk.adev = &a->adev;

#if !defined(NAGI_PHX_RELEASE_NO_VCN)
    if (a->adev.ip_blocks[8].status.sw && vcn_v4_0_ip_block.funcs && vcn_v4_0_ip_block.funcs->sw_fini) {
        cancel_delayed_work_sync(&a->adev.vcn.inst[0].idle_work);
        (void)vcn_v4_0_ip_block.funcs->sw_fini(&blk);
        a->adev.ip_blocks[8].status.sw = false;
    } else if (a->adev.vcn.inst[0].vcpu_bo != NULL ||
               a->adev.vcn.inst[0].dpg_sram_bo != NULL ||
               a->adev.vcn.inst[0].saved_bo != NULL ||
               a->adev.vcn.inst[0].ring_enc[0].ring_obj != NULL) {
        /* Partial vcn_v4_0_sw_init() cleanup: release allocated BOs/rings safely. */
        cancel_delayed_work_sync(&a->adev.vcn.inst[0].idle_work);
        amdgpu_vcn_sw_fini(&a->adev, 0);
    }
    a->adev.vcn.inst[0].saved_bo = NULL;
    a->adev.vcn.inst[0].fw_shared.cpu_addr = NULL;
    a->adev.vcn.inst[0].fw_shared.gpu_addr = 0ULL;
    a->adev.vcn.inst[0].cur_state = AMD_PG_STATE_GATE;
#endif
    if (a->adev.ip_blocks[7].status.sw && sdma_v6_0_ip_funcs.sw_fini) {
        (void)sdma_v6_0_ip_funcs.sw_fini(&blk);
        a->adev.ip_blocks[7].status.sw = false;
    }
    if ((a->adev.ip_blocks[6].status.sw || m5_mes_has_partial_sw_state(a)) &&
        mes_v11_0_ip_block.funcs && mes_v11_0_ip_block.funcs->sw_fini) {
        (void)mes_v11_0_ip_block.funcs->sw_fini(&blk);
        /* sw_fini() frees mqd_backup[0..AMDGPU_MAX_MES_PIPES-1] without clearing the pointers. */
        for (size_t pipe = 0u; pipe < (size_t)AMDGPU_MAX_MES_PIPES; pipe++) {
            a->adev.mes.mqd_backup[pipe] = NULL;
        }
        a->adev.ip_blocks[6].status.sw = false;
    }
    if (a->adev.ip_blocks[5].status.sw && gfx_v11_0_ip_block.funcs && gfx_v11_0_ip_block.funcs->sw_fini) {
        (void)gfx_v11_0_ip_block.funcs->sw_fini(&blk);
        a->adev.ip_blocks[5].status.sw = false;
    }
    nagi_phx_gfx_rlc_fini(&a->adev);
    amdgpu_gfx_cleaner_shader_sw_fini(&a->adev);
    amdgpu_gfx_mqd_sw_fini(&a->adev, 0);
    amdgpu_mes_fini(&a->adev);
    /* Release any remaining MES queue backups across the full mqd_backup array. */
    for (size_t pipe = 0u; pipe < ARRAY_SIZE(a->adev.mes.mqd_backup); pipe++) {
        kfree(a->adev.mes.mqd_backup[pipe]);
        a->adev.mes.mqd_backup[pipe] = NULL;
    }
    /* Release any microcode blobs loaded during early_init or a partially failed sw_init. */
    amdgpu_ucode_release(&a->adev.mes.fw[AMDGPU_MES_SCHED_PIPE]);
    amdgpu_ucode_release(&a->adev.mes.fw[AMDGPU_MES_KIQ_PIPE]);
    amdgpu_ucode_release(&a->adev.gfx.pfp_fw);
    amdgpu_ucode_release(&a->adev.gfx.me_fw);
    amdgpu_ucode_release(&a->adev.gfx.mec_fw);
    amdgpu_ucode_release(&a->adev.gfx.rlc_fw);
    amdgpu_ucode_release(&a->adev.gfx.imu_fw);
    amdgpu_ucode_release(&a->adev.sdma.instance[0].fw);
    amdgpu_ucode_release(&a->adev.vcn.inst[0].fw);
    if (a->adev.ip_blocks[2].status.sw && ih_v6_0_ip_block.funcs && ih_v6_0_ip_block.funcs->sw_fini) {
        (void)ih_v6_0_ip_block.funcs->sw_fini(&blk);
        a->adev.ip_blocks[2].status.sw = false;
    }
    a->adev.ip_blocks[1].status.sw = false;
    a->gfx_eop_irq_enabled = false;
    a->compute_eop_irq_enabled = false;
    for (uint32_t ridx = 0u; ridx < AMDGPU_MAX_RINGS; ridx++) {
        __atomic_store_n(&a->ring_irq[ridx].eop_irq_enabled, false, __ATOMIC_RELEASE);
    }
    a->vm_fault_irq_enabled = false;
    a->sdma_trap_irq_enabled = false;
    a->m5_sw_initialized = false;
}

static int m5_sw_init_engines(NagiPhxAdapter *a)
{
    struct amdgpu_ip_block blk;
    int rc;
    memset(&blk, 0, sizeof(blk));
    blk.adev = &a->adev;

    /* 0. Register GMC VMC (0x12/0), UTCL2 (0x0A/0), DF (0x17/0) IRQ sources via
     * gmc_v11_0_sw_init() BEFORE enabling any interrupts, then restore inventory-proven MC geometry. */
    rc = gmc_v11_0_ip_funcs.sw_init(&blk);
    if (rc != 0) goto err;
    a->adev.gmc.vram_start = a->inv.vram_start;
    a->adev.gmc.vram_end = (a->inv.vram_size > 0u) ? (a->inv.vram_start + a->inv.vram_size - 1u) : a->inv.vram_start;
    a->adev.gmc.real_vram_size = a->inv.vram_size;
    a->adev.gmc.mc_vram_size = a->inv.vram_size;
    a->adev.gmc.fb_start = a->inv.vram_start;
    a->adev.gmc.fb_end = a->adev.gmc.vram_end;
    a->adev.gmc.aper_base = a->inv.bar0_fb_start;
    a->adev.gmc.aper_size = a->inv.bar0_fb_len;
    a->adev.gmc.agp_start = 0xFFFFFFFFFFFFULL;
    a->adev.gmc.agp_end = 0ULL;
    a->adev.gmc.agp_size = 0ULL;
    a->adev.gmc.gart_start = a->inv.gart_start;
    a->adev.gmc.gart_end = (a->inv.gart_size > 0u) ? (a->inv.gart_start + a->inv.gart_size - 1u) : a->inv.gart_start;
    a->adev.gmc.gart_size = a->inv.gart_size;
    a->adev.vm_manager.vram_base_offset = a->inv.vram_base_offset;
    if (a->inv.gart_pd_addr != 0ULL) {
        a->gart_bo.tbo.bdev = (struct ttm_device *)(void *)a;
        a->adev.gart.bo = &a->gart_bo;
    }
    a->adev.ip_blocks[1].status.sw = true;

    /* 1. SDMA 6.0.1 early_init + sw_init (loads sdma_6_0_1.bin TH0/TH1 + ring). */
    rc = sdma_v6_0_ip_funcs.early_init(&blk);
    if (rc != 0) goto err;
    rc = sdma_v6_0_ip_funcs.sw_init(&blk);
    if (rc != 0) goto err;
    a->adev.ip_blocks[7].status.sw = true;

    /* 2. MES 11.0 early_init (loads gc_11_0_1_mes_2.bin + mes1.bin BEFORE gfx_v11_0_sw_init). */
    rc = mes_v11_0_ip_block.funcs->early_init(&blk);
    if (rc != 0) goto err;

    /* 3. GC 11.0.1 early_init + sw_init (0 GC MMIO per Patch 0004! Loads PFP/ME/MEC/RLC/IMU, rings, MQDs, CSB, cleaner). */
    rc = gfx_v11_0_ip_block.funcs->early_init(&blk);
    if (rc != 0) goto err;
    rc = gfx_v11_0_ip_block.funcs->sw_init(&blk);
    if (rc != 0) goto err;
    a->adev.ip_blocks[5].status.sw = true;

    /* 4. MES 11.0 sw_init (runs AFTER gfx_v11_0_sw_init so gfx/compute HQD masks are non-zero!). */
    rc = mes_v11_0_ip_block.funcs->sw_init(&blk);
    if (rc != 0) goto err;
    a->adev.ip_blocks[6].status.sw = true;

    /* 4b. P013 V1a: VCN 4.0.2 early_init + sw_init (non-DPG, lab opt-in). Runs BEFORE STEP_PSP
     * so vcn_4_0_2.bin populates adev->firmware.ucode[AMDGPU_UCODE_ID_VCN] before PSP loads it,
     * and BEFORE amdgpu_gmc_allocate_vm_inv_eng() so the VCN unified ring gets an MMHUB0 slot. */
#if defined(NAGI_PHX_RELEASE_NO_VCN)
    if (a->inv.enable_vcn) {
        rc = NAGI_PHX_ERR_NOTSUPP;
        goto err;
    }
#else
    if (a->inv.enable_vcn && a->vcn_state == NAGI_PHX_HARVEST_PRESENT) {
        rc = vcn_v4_0_ip_block.funcs->early_init(&blk);
        if (rc != 0) goto err;
        rc = vcn_v4_0_ip_block.funcs->sw_init(&blk);
        if (rc != 0) goto err;
        a->adev.vcn.inst[0].idle_work.work.owner = a;
        a->adev.ip_blocks[8].status.sw = true;
    }
#endif

    /* 5. Allocate VM invalidation engines for all scheduled rings. */
    rc = amdgpu_gmc_allocate_vm_inv_eng(&a->adev);
    if (rc != 0) goto err;

    a->m5_sw_initialized = true;
    return NAGI_PHX_OK;
err:
    a->m5_sw_initialized = true;
    m5_sw_fini_engines(a);
    return rc;
}

static void log_rlc_cg_pg_snapshot(NagiPhxAdapter *a, const char *tag)
{
    struct amdgpu_device *adev = &a->adev;
    uint32_t mgcg, cgcg, pg_cntl, pg_dly3;
    char msg[96];

    mgcg = RREG32_SOC15(GC, 0, regRLC_CGTT_MGCG_OVERRIDE);
    if (__atomic_load_n(&a->trapped, __ATOMIC_ACQUIRE)) {
        return;
    }
    cgcg = RREG32_SOC15(GC, 0, regRLC_CGCG_CGLS_CTRL);
    if (__atomic_load_n(&a->trapped, __ATOMIC_ACQUIRE)) {
        return;
    }
    pg_cntl = RREG32_SOC15(GC, 0, regRLC_PG_CNTL);
    if (__atomic_load_n(&a->trapped, __ATOMIC_ACQUIRE)) {
        return;
    }
    pg_dly3 = RREG32_SOC15(GC, 0, regRLC_PG_DELAY_3);
    if (__atomic_load_n(&a->trapped, __ATOMIC_ACQUIRE)) {
        return;
    }
    (void)snprintf(msg, sizeof(msg),
                   "cgpg %s: mgcg=0x%08x cgcg=0x%08x pg=0x%08x dly3=0x%08x",
                   tag ? tag : "", mgcg, cgcg, pg_cntl, pg_dly3);
    nagi_phx_log(a, 1u, msg);
}

/* Reverse-order PG then CG ungate matching Linux v7.3 amdgpu_device.c:3043-3044
 * (PG_GFX -> CG_GFX -> CG_IH -> CG_GMC -> CG_SOC21), gated by cg_pg_substage_mask. */
static int cg_pg_unwind_substages(NagiPhxAdapter *a, bool lost)
{
    struct amdgpu_ip_block blk;
    uint32_t mask = a->cg_pg_substage_mask;
    uint32_t before_traps;
    int first_err = NAGI_PHX_OK;
    int step_rc;

    a->cg_pg_substage_mask = 0u;
    if (lost || mask == 0u) {
        return NAGI_PHX_OK;
    }

    memset(&blk, 0, sizeof(blk));
    blk.adev = &a->adev;

    if ((mask & NAGI_PHX_SUBSTAGE_PG_GFX) != 0u &&
        !a->mode2_reset_halted_gc &&
        !nagi_phx_hw_access_lost(a) &&
        gfx_v11_0_ip_block.funcs && gfx_v11_0_ip_block.funcs->set_powergating_state) {
        uint32_t ref_before = a->gfxoff_refcount;
        before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
        a->pci_dev.rlc_safe_mode_err = 0;
        a->pci_dev.gfxoff_ctrl_err = 0;
        /* Linux v7.3 gfx_v11_0.c:5830 calls amdgpu_gfx_off_ctrl(adev, false) inside
         * set_powergating_state(AMD_PG_STATE_UNGATE). Release that extra nested ref
         * immediately so gfxoff_refcount stays strictly balanced during unwind. */
        step_rc = gfx_v11_0_ip_block.funcs->set_powergating_state(&blk, AMD_PG_STATE_UNGATE);
        if (a->gfxoff_refcount > ref_before && a->gfxoff_refcount > 1u) {
            amdgpu_gfx_off_ctrl(&a->adev, true);
        }
        if (step_rc == NAGI_PHX_OK && __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
            step_rc = __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
        }
        if (step_rc == NAGI_PHX_OK && a->pci_dev.rlc_safe_mode_err != 0) {
            step_rc = a->pci_dev.rlc_safe_mode_err;
        }
        if (step_rc == NAGI_PHX_OK && a->pci_dev.gfxoff_ctrl_err != 0) {
            step_rc = a->pci_dev.gfxoff_ctrl_err;
        }
        if (step_rc != NAGI_PHX_OK && first_err == NAGI_PHX_OK) {
            first_err = step_rc;
        }
    }

    if ((mask & NAGI_PHX_SUBSTAGE_CG_GFX) != 0u &&
        !a->mode2_reset_halted_gc &&
        !nagi_phx_hw_access_lost(a) &&
        gfx_v11_0_ip_block.funcs && gfx_v11_0_ip_block.funcs->set_clockgating_state) {
        before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
        a->pci_dev.rlc_safe_mode_err = 0;
        step_rc = gfx_v11_0_ip_block.funcs->set_clockgating_state(&blk, AMD_CG_STATE_UNGATE);
        if (step_rc == NAGI_PHX_OK && __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
            step_rc = __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
        }
        if (step_rc == NAGI_PHX_OK && a->pci_dev.rlc_safe_mode_err != 0) {
            step_rc = a->pci_dev.rlc_safe_mode_err;
        }
        if (step_rc != NAGI_PHX_OK && first_err == NAGI_PHX_OK) {
            first_err = step_rc;
        }
    }

    if ((mask & NAGI_PHX_SUBSTAGE_CG_IH) != 0u &&
        !nagi_phx_hw_access_lost(a) &&
        ih_v6_0_ip_block.funcs && ih_v6_0_ip_block.funcs->set_clockgating_state) {
        before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
        step_rc = ih_v6_0_ip_block.funcs->set_clockgating_state(&blk, AMD_CG_STATE_UNGATE);
        if (step_rc == NAGI_PHX_OK && __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
            step_rc = __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
        }
        if (step_rc != NAGI_PHX_OK && first_err == NAGI_PHX_OK) {
            first_err = step_rc;
        }
    }

    if ((mask & NAGI_PHX_SUBSTAGE_CG_GMC) != 0u &&
        !nagi_phx_hw_access_lost(a) &&
        gmc_v11_0_ip_funcs.set_clockgating_state) {
        before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
        step_rc = gmc_v11_0_ip_funcs.set_clockgating_state(&blk, AMD_CG_STATE_UNGATE);
        if (step_rc == NAGI_PHX_OK && __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
            step_rc = __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
        }
        if (step_rc != NAGI_PHX_OK && first_err == NAGI_PHX_OK) {
            first_err = step_rc;
        }
    }

    if ((mask & NAGI_PHX_SUBSTAGE_CG_SOC21) != 0u &&
        !nagi_phx_hw_access_lost(a) &&
        soc21_common_ip_block.funcs && soc21_common_ip_block.funcs->set_clockgating_state) {
        before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
        step_rc = soc21_common_ip_block.funcs->set_clockgating_state(&blk, AMD_CG_STATE_UNGATE);
        if (step_rc == NAGI_PHX_OK && __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
            step_rc = __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
        }
        if (step_rc != NAGI_PHX_OK && first_err == NAGI_PHX_OK) {
            first_err = step_rc;
        }
    }

    return first_err;
}

/* Forward CG then PG activation matching Linux v7.3 ip_blocks order
 * (SOC21 -> GMC [MMHUB+ATHUB] -> IH -> GC CG -> GC PG) while DisallowGfxOff is held. */
static int phx_cg_pg_activate(NagiPhxAdapter *adapter)
{
    struct amdgpu_ip_block blk;
    int rc = 0;

    memset(&blk, 0, sizeof(blk));
    blk.adev = &adapter->adev;

    adapter->cg_pg_substage_mask = 0u;
    adapter->journal.last_substage_step = (int32_t)NAGI_PHX_STEP_SDMA;
    adapter->journal.last_substage_mask = 0u;

    /* Read-only BEFORE snapshot of RLC CG/PG control registers. */
    log_rlc_cg_pg_snapshot(adapter, "pre");
    if (__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        return nagi_phx_first_or_last_error(adapter);
    }

    /* 1. SOC21 (NBIO 7.7.0 via SMN PCIE indirect + HDP 5.2.1). */
    if (soc21_common_ip_block.funcs && soc21_common_ip_block.funcs->set_clockgating_state) {
        rc = soc21_common_ip_block.funcs->set_clockgating_state(&blk, AMD_CG_STATE_GATE);
    }
    if (rc != 0 || __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        return __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)
                   ? nagi_phx_first_or_last_error(adapter)
                   : rc;
    }
    adapter->cg_pg_substage_mask |= NAGI_PHX_SUBSTAGE_CG_SOC21;
    adapter->journal.last_substage_mask = adapter->cg_pg_substage_mask;

    /* 2. GMC 11.0 (MMHUB 3.0.1 + optional ATHUB 3.0.1 guarded on non-zero BAR5 base). */
    if (adapter->adev.ip_versions[ATHUB_HWIP][0] != 0u &&
        adapter->reg_bases[ATHUB_HWIP][0] == 0u) {
        adapter->adev.ip_versions[ATHUB_HWIP][0] = 0u;
    }
    if (gmc_v11_0_ip_funcs.set_clockgating_state) {
        rc = gmc_v11_0_ip_funcs.set_clockgating_state(&blk, AMD_CG_STATE_GATE);
    }
    if (rc != 0 || __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        return __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)
                   ? nagi_phx_first_or_last_error(adapter)
                   : rc;
    }
    adapter->cg_pg_substage_mask |= NAGI_PHX_SUBSTAGE_CG_GMC;
    adapter->journal.last_substage_mask = adapter->cg_pg_substage_mask;

    /* 3. IH 6.0 (OSSSYS IH_CLK_CTRL). */
    if (ih_v6_0_ip_block.funcs && ih_v6_0_ip_block.funcs->set_clockgating_state) {
        rc = ih_v6_0_ip_block.funcs->set_clockgating_state(&blk, AMD_CG_STATE_GATE);
    }
    if (rc != 0 || __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        return __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)
                   ? nagi_phx_first_or_last_error(adapter)
                   : rc;
    }
    adapter->cg_pg_substage_mask |= NAGI_PHX_SUBSTAGE_CG_IH;
    adapter->journal.last_substage_mask = adapter->cg_pg_substage_mask;

    /* 4. GC 11.0.1 clock gating (CGCG/CGLS/MGCG/FGCG/REPEATER_FGCG/PERF_CLK/GUI_IDLE). */
    adapter->pci_dev.rlc_safe_mode_err = 0;
    if (gfx_v11_0_ip_block.funcs && gfx_v11_0_ip_block.funcs->set_clockgating_state) {
        rc = gfx_v11_0_ip_block.funcs->set_clockgating_state(&blk, AMD_CG_STATE_GATE);
    }
    if (rc != 0 ||
        adapter->pci_dev.rlc_safe_mode_err != 0 ||
        __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        if (__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            return nagi_phx_first_or_last_error(adapter);
        }
        return (rc != 0) ? rc : adapter->pci_dev.rlc_safe_mode_err;
    }
    adapter->cg_pg_substage_mask |= NAGI_PHX_SUBSTAGE_CG_GFX;
    adapter->journal.last_substage_mask = adapter->cg_pg_substage_mask;

    /* 5. GC 11.0.1 power gating (RLC_PG_CNTL + RLC_PG_DELAY_3 = 0x1388).
     * Linux v7.3 gfx_v11_0.c:5835 calls amdgpu_gfx_off_ctrl(adev, true) inside
     * set_powergating_state(AMD_PG_STATE_GATE). Pre-acquire one nested DisallowGfxOff
     * reference (1 -> 2 -> 1) so STEP_SMU's boot hold is not released prematurely and
     * post-start KMD release cannot underflow gfxoff_refcount. */
    {
        uint32_t ref_before = adapter->gfxoff_refcount;
        adapter->pci_dev.gfxoff_ctrl_err = 0;
        adapter->pci_dev.rlc_safe_mode_err = 0;
        amdgpu_gfx_off_ctrl(&adapter->adev, false);
        if (adapter->pci_dev.gfxoff_ctrl_err != 0 ||
            __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            return __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)
                       ? nagi_phx_first_or_last_error(adapter)
                       : adapter->pci_dev.gfxoff_ctrl_err;
        }
        if (gfx_v11_0_ip_block.funcs && gfx_v11_0_ip_block.funcs->set_powergating_state) {
            rc = gfx_v11_0_ip_block.funcs->set_powergating_state(&blk, AMD_PG_STATE_GATE);
        }
        if (adapter->gfxoff_refcount > ref_before) {
            amdgpu_gfx_off_ctrl(&adapter->adev, true);
        }
        if (rc != 0 ||
            adapter->pci_dev.rlc_safe_mode_err != 0 ||
            adapter->pci_dev.gfxoff_ctrl_err != 0 ||
            adapter->gfxoff_refcount != ref_before ||
            __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            if (__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
                return nagi_phx_first_or_last_error(adapter);
            }
            if (rc != 0) {
                return rc;
            }
            if (adapter->pci_dev.rlc_safe_mode_err != 0) {
                return adapter->pci_dev.rlc_safe_mode_err;
            }
            if (adapter->pci_dev.gfxoff_ctrl_err != 0) {
                return adapter->pci_dev.gfxoff_ctrl_err;
            }
            return NAGI_PHX_ERR_IO;
        }
        adapter->cg_pg_substage_mask |= NAGI_PHX_SUBSTAGE_PG_GFX;
        adapter->journal.last_substage_mask = adapter->cg_pg_substage_mask;
    }

    /* Read-only AFTER snapshot proving exact RLC CG/PG register bits flipped. */
    log_rlc_cg_pg_snapshot(adapter, "post");
    if (__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        return nagi_phx_first_or_last_error(adapter);
    }

    return NAGI_PHX_OK;
}

#if defined(NAGI_PHX_RELEASE_NO_VCN)
static int phx_vcn_stop_safe(NagiPhxAdapter *a, bool lost)
{
    (void)a;
    (void)lost;
    return NAGI_PHX_OK;
}

static int phx_vcn_start_step(NagiPhxAdapter *adapter)
{
    (void)adapter;
    return NAGI_PHX_ERR_NOTSUPP;
}

int nagi_phx_vcn_context_acquire(NagiPhxAdapter *adapter)
{
    (void)adapter;
    return NAGI_PHX_ERR_NOTSUPP;
}

void nagi_phx_vcn_context_release(NagiPhxAdapter *adapter)
{
    (void)adapter;
}
#else
/* P013 V1a: Safe non-DPG VCN 4.0.2 stop helper (Stop / D3 / Hibernate / S0ix / error unwind).
 * Cancels idle_work, runs vcn_v4_0_hw_fini() -> vcn_v4_0_stop() which verifies UVD_STATUS == IDLE,
 * LMI/UMC clean raw masks, and UVD_PGFSM_STATUS tiles OFF BEFORE sending PowerDownVcn (0x06).
 * On stop failure or hw_access_lost: skips 0x06, quarantines VCN BOs, forbids same-boot rebind. */
static int phx_vcn_stop_safe(NagiPhxAdapter *a, bool lost)
{
    struct amdgpu_ip_block blk;
    uint32_t before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
    int rc = NAGI_PHX_OK;

    memset(&blk, 0, sizeof(blk));
    blk.adev = &a->adev;

    cancel_delayed_work_sync(&a->adev.vcn.inst[0].idle_work);

    if (lost) {
        if (a->vcn_hw_started || a->vcn_powered_up || a->adev.ip_blocks[8].status.hw) {
            nagi_phx_quarantine_vcn_dma(a);
            rc = NAGI_PHX_ERR_NOT_READY;
        }
    } else if (a->vcn_hw_started || a->vcn_powered_up ||
               a->adev.vcn.inst[0].cur_state != AMD_PG_STATE_GATE) {
        if (a->vcn_powered_up && a->adev.vcn.inst[0].cur_state == AMD_PG_STATE_GATE) {
            a->adev.vcn.inst[0].cur_state = AMD_PG_STATE_UNGATE;
        }
        if (vcn_v4_0_ip_block.funcs && vcn_v4_0_ip_block.funcs->hw_fini) {
            rc = vcn_v4_0_ip_block.funcs->hw_fini(&blk);
        }
        if (rc == NAGI_PHX_OK && __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
            rc = __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
        }
        if (rc != NAGI_PHX_OK) {
            /* Stop failed: Patch 0008 already skipped PowerDownVcn (0x06). Quarantine VCN DMA! */
            nagi_phx_quarantine_vcn_dma(a);
        }
    }

    a->vcn_hw_started = false;
    a->adev.ip_blocks[8].status.hw = false;
    return rc;
}

/* P013 V1a: Non-DPG VCN 4.0.2 bring-up step (called strictly after STEP_SDMA & CG/PG activation):
 *   1. Always send PPSMC_MSG_PowerUpVcn (0x07, param 0) BEFORE any VCN BAR5 MMIO read/write.
 *   2. Detect hot-swap dirty state (UVD_STATUS != 0 or UVD_POWER_STATUS.UVD_PG_MODE armed) and
 *      run clean vcn_v4_0_stop() quiesce before vcn_v4_0_hw_init().
 *   3. Run vcn_v4_0_hw_init() (nbio vcn_doorbell_range + vcn_v4_0_start + unified ring test).
 *   4. Run both encode & decode IB self-tests (amdgpu_vcn_enc_ring_test_ib + dec_sw_ring_test_ib). */
static int phx_vcn_start_step(NagiPhxAdapter *adapter)
{
    struct amdgpu_device *adev = &adapter->adev;
    struct amdgpu_vcn_inst *vinst = &adev->vcn.inst[0];
    struct amdgpu_ring *vring = &vinst->ring_enc[0];
    struct amdgpu_ip_block blk;
    uint32_t uvd_status, uvd_pwr_status;
    int rc, enc_rc, dec_rc;
    char msg[96];

    memset(&blk, 0, sizeof(blk));
    blk.adev = adev;
    adapter->vcn_enc_ib_rc = 0;
    adapter->vcn_dec_ib_rc = 0;

    /* 1. PowerUpVcn (0x07) MUST precede the very first VCN BAR5 MMIO access! */
    rc = nagi_phx_vcn_power_up_smu(adapter, 0);
    if (rc != NAGI_PHX_OK || __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        return __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)
                   ? nagi_phx_first_or_last_error(adapter)
                   : rc;
    }

    /* 2. Stock AMD hot-swap state check.
     * Read always-on regUVD_POWER_STATUS and regUVD_PGFSM_STATUS alongside regUVD_STATUS:
     * when all PGFSM tiles are already OFF (0x2A2AAAAA), reading gated regUVD_STATUS returns
     * 0xdeadbeef (verified live on Legion Go Phoenix silicon 40.7.216.152). Never use
     * UVD_POWER_STATUS & 0x3 == 1 alone as a tiles-off heuristic because DPG mode also sets
     * bit 0 while VCN tiles are powered ON and running (vcn_v4_0_start_dpg_mode). */
    uvd_pwr_status = RREG32_SOC15(VCN, 0, regUVD_POWER_STATUS);
    if (__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        nagi_phx_quarantine_vcn_dma(adapter);
        return nagi_phx_first_or_last_error(adapter);
    }
    uvd_status = RREG32_SOC15(VCN, 0, regUVD_STATUS);
    if (__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        nagi_phx_quarantine_vcn_dma(adapter);
        return nagi_phx_first_or_last_error(adapter);
    }
    if (uvd_status != 0u ||
        (uvd_pwr_status & UVD_POWER_STATUS__UVD_PG_MODE_MASK) != 0u ||
        (uvd_pwr_status & UVD_POWER_STATUS__UVD_POWER_STATUS_MASK) == 1u) {
        const uint32_t pgfsm_off = (2u << UVD_PGFSM_STATUS__UVDM_PWR_STATUS__SHIFT) |
                                   (2u << UVD_PGFSM_STATUS__UVDS_PWR_STATUS__SHIFT) |
                                   (2u << UVD_PGFSM_STATUS__UVDF_PWR_STATUS__SHIFT) |
                                   (2u << UVD_PGFSM_STATUS__UVDTC_PWR_STATUS__SHIFT) |
                                   (2u << UVD_PGFSM_STATUS__UVDB_PWR_STATUS__SHIFT) |
                                   (2u << UVD_PGFSM_STATUS__UVDTA_PWR_STATUS__SHIFT) |
                                   (2u << UVD_PGFSM_STATUS__UVDLM_PWR_STATUS__SHIFT) |
                                   (2u << UVD_PGFSM_STATUS__UVDTD_PWR_STATUS__SHIFT) |
                                   (2u << UVD_PGFSM_STATUS__UVDTE_PWR_STATUS__SHIFT) |
                                   (2u << UVD_PGFSM_STATUS__UVDE_PWR_STATUS__SHIFT) |
                                   (2u << UVD_PGFSM_STATUS__UVDAB_PWR_STATUS__SHIFT) |
                                   (2u << UVD_PGFSM_STATUS__UVDTB_PWR_STATUS__SHIFT) |
                                   (2u << UVD_PGFSM_STATUS__UVDNA_PWR_STATUS__SHIFT) |
                                   (2u << UVD_PGFSM_STATUS__UVDNB_PWR_STATUS__SHIFT);
        uint32_t pgfsm_st;
        int all_pgfsm_off;
        int tiles_off;
        if ((uvd_pwr_status & UVD_POWER_STATUS__UVD_PG_MODE_MASK) != 0u) {
            uint32_t dpg_pause = RREG32_SOC15(VCN, 0, regUVD_DPG_PAUSE);
            if (__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
                nagi_phx_quarantine_vcn_dma(adapter);
                return nagi_phx_first_or_last_error(adapter);
            }
            if ((dpg_pause & UVD_DPG_PAUSE__NJ_PAUSE_DPG_REQ_MASK) != 0u) {
                dpg_pause &= ~(UVD_DPG_PAUSE__NJ_PAUSE_DPG_REQ_MASK |
                               UVD_DPG_PAUSE__NJ_PAUSE_DPG_ACK_MASK);
                WREG32_SOC15(VCN, 0, regUVD_DPG_PAUSE, dpg_pause);
                (void)SOC15_WAIT_ON_RREG(VCN, 0, regUVD_DPG_PAUSE, 0u,
                                         UVD_DPG_PAUSE__NJ_PAUSE_DPG_ACK_MASK);
                if (__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
                    nagi_phx_quarantine_vcn_dma(adapter);
                    return nagi_phx_first_or_last_error(adapter);
                }
            }
            /* Disarm Stock AMD DPG mode cleanly before checking live VCPU/PGFSM state. */
            (void)SOC15_WAIT_ON_RREG(VCN, 0, regUVD_POWER_STATUS, 1u,
                                     UVD_POWER_STATUS__UVD_POWER_STATUS_MASK);
            WREG32_P(SOC15_REG_OFFSET(VCN, 0, regUVD_POWER_STATUS), 0u,
                     ~UVD_POWER_STATUS__UVD_PG_MODE_MASK);
            uvd_pwr_status = RREG32_SOC15(VCN, 0, regUVD_POWER_STATUS);
            if (__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
                nagi_phx_quarantine_vcn_dma(adapter);
                return nagi_phx_first_or_last_error(adapter);
            }
            uvd_status = RREG32_SOC15(VCN, 0, regUVD_STATUS);
            if (__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
                nagi_phx_quarantine_vcn_dma(adapter);
                return nagi_phx_first_or_last_error(adapter);
            }
        }
        pgfsm_st = RREG32_SOC15(VCN, 0, regUVD_PGFSM_STATUS);
        if (__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            nagi_phx_quarantine_vcn_dma(adapter);
            return nagi_phx_first_or_last_error(adapter);
        }
        (void)snprintf(msg, sizeof(msg),
                       "vcn: hotswap state st=0x%x pwr=0x%x pgfsm=0x%x",
                       (unsigned)uvd_status, (unsigned)uvd_pwr_status, (unsigned)pgfsm_st);
        nagi_phx_log(adapter, 1u, msg);
        all_pgfsm_off = ((pgfsm_st & 0x3F3FFFFFu) == pgfsm_off);
        tiles_off = all_pgfsm_off || (uvd_status == 0u);
        if (!tiles_off) {
            uint32_t saved_pg_flags = adev->pg_flags;
            /* Active/powered VCN tiles left by prior driver (UVD_PG_MODE is now 0): temporarily
             * clear AMD_PG_SUPPORT_VCN_DPG so vcn_v4_0_stop() runs full static stop (IDLE +
             * LMI/UMC drain + VCPU reset + PGFSM tiles OFF) before PowerDownVcn (0x06). */
            adev->pg_flags &= ~AMD_PG_SUPPORT_VCN_DPG;
            vinst->cur_state = AMD_PG_STATE_UNGATE;
            rc = vinst->set_pg_state(vinst, AMD_PG_STATE_GATE);
            adev->pg_flags = saved_pg_flags;
            if (rc != 0 || __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
                nagi_phx_quarantine_vcn_dma(adapter);
                return __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)
                           ? nagi_phx_first_or_last_error(adapter)
                           : rc;
            }
            /* Re-power VCN (0x07) after clean quiesce so vcn_v4_0_hw_init starts with power ON. */
            rc = nagi_phx_vcn_power_up_smu(adapter, 0);
            if (rc != NAGI_PHX_OK || __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
                return __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)
                           ? nagi_phx_first_or_last_error(adapter)
                           : rc;
            }
        } else {
            /* All PGFSM tiles already OFF (all_pgfsm_off) or idle VCPU (uvd_status == 0):
             * do not call non-DPG vcn_v4_0_stop() expecting UVD_STATUS == IDLE (2).
             * Only write PGFSM_CONFIG when !all_pgfsm_off (uvd_status == 0 with tiles not yet OFF). */
            if (!all_pgfsm_off) {
                WREG32_SOC15(VCN, 0, regUVD_PGFSM_CONFIG, pgfsm_off);
                rc = (int)SOC15_WAIT_ON_RREG(VCN, 0, regUVD_PGFSM_STATUS, pgfsm_off, 0x3F3FFFFFu);
                if (rc != 0 || __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
                    nagi_phx_quarantine_vcn_dma(adapter);
                    return __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)
                               ? nagi_phx_first_or_last_error(adapter)
                               : rc;
                }
            }
            vinst->cur_state = AMD_PG_STATE_GATE;
        }
    }

    /* 2b. Flush MMHUB 3.0.1 VMID0 TLB before PSP VCN0_RAM & VCN start so MMHUB sees
     * Step 5 GART allocations (vcpu_bo, dpg_sram_bo, ring_enc[0]) mapped after STEP_GMC.
     * VCN tiles are already verified OFF by Step 2 and hw_init has not run yet, so unwind
     * sends PowerDownVcn (0x06) directly without running stop_dpg_mode on an unstarted VCN. */
    adapter->pci_dev.tlb_flush_err = 0;
    rc = nagi_phx_addr_flush_gpu_tlb(adapter, 0u, NAGI_PHX_HUB_MM0, 17u);
    if (rc == NAGI_PHX_OK && adapter->pci_dev.tlb_flush_err != 0) {
        rc = NAGI_PHX_ERR_TIMEOUT;
    }
    if (rc != NAGI_PHX_OK || __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        int err = __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)
                      ? nagi_phx_first_or_last_error(adapter)
                      : rc;
        if (adapter->vcn_powered_up && !nagi_phx_hw_access_lost(adapter)) {
            int pd_rc;
            nagi_phx_unwind_enter(adapter);
            pd_rc = nagi_phx_vcn_power_down_smu(adapter, 0);
            nagi_phx_unwind_leave(adapter);
            if (pd_rc != NAGI_PHX_OK) {
                adapter->journal.unwind_failed_mask |= (1u << (uint32_t)NAGI_PHX_STEP_VCN);
                if (adapter->journal.first_cleanup_step < 0) {
                    adapter->journal.first_cleanup_step = (int32_t)NAGI_PHX_STEP_VCN;
                    adapter->journal.first_cleanup_error = pd_rc;
                }
            }
        }
        return err;
    }

    /* 3. Program NBIO VCN doorbell range, start VCN 4.0.2 (DPG + PSP indirect SRAM), and run unified ring test. */
    rc = vcn_v4_0_ip_block.funcs->hw_init(&blk);
    if (!nagi_phx_hw_access_lost(adapter) && !__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        uint32_t d_pwr = RREG32_SOC15(VCN, 0, regUVD_POWER_STATUS);
        uint32_t d_pgfsm = RREG32_SOC15(VCN, 0, regUVD_PGFSM_STATUS);
        uint32_t d_st = RREG32_SOC15(VCN, 0, regUVD_STATUS);
        uint32_t d_rp = RREG32_SOC15(VCN, 0, regUVD_RB_RPTR);
        uint32_t d_wp = RREG32_SOC15(VCN, 0, regUVD_RB_WPTR);
        (void)snprintf(msg, sizeof(msg),
                       "vcn: init=%d dpg=%u pwr=0x%x pg=0x%x st=0x%x r=%u w=%u",
                       rc, (unsigned)(vinst->indirect_sram ? 1u : 0u),
                       (unsigned)d_pwr, (unsigned)d_pgfsm, (unsigned)d_st,
                       (unsigned)d_rp, (unsigned)d_wp);
        nagi_phx_log(adapter, 1u, msg);
    }
    if (rc != 0 || __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        int err = __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)
                      ? nagi_phx_first_or_last_error(adapter)
                      : rc;
        int stop_rc;
        nagi_phx_unwind_enter(adapter);
        stop_rc = phx_vcn_stop_safe(adapter, nagi_phx_hw_access_lost(adapter));
        nagi_phx_unwind_leave(adapter);
        if (stop_rc != NAGI_PHX_OK) {
            adapter->journal.unwind_failed_mask |= (1u << (uint32_t)NAGI_PHX_STEP_VCN);
            if (adapter->journal.first_cleanup_step < 0) {
                adapter->journal.first_cleanup_step = (int32_t)NAGI_PHX_STEP_VCN;
                adapter->journal.first_cleanup_error = stop_rc;
            }
        }
        return err;
    }

    adapter->vcn_hw_started = true;
    adev->ip_blocks[8].status.hw = true;
    journal_record_acquire(&adapter->journal, NAGI_PHX_STEP_VCN);

    /* 4. Run encode & decode unified-ring IB self-tests and log exact enc_rc / dec_rc. */
    enc_rc = amdgpu_vcn_enc_ring_test_ib(vring, 1000L);
    dec_rc = (enc_rc == 0 && !__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE))
                 ? amdgpu_vcn_dec_sw_ring_test_ib(vring, 1000L)
                 : 0;
    nagi_phx_reclaim_signaled_ib_slots(adapter);
    adapter->vcn_enc_ib_rc = enc_rc;
    adapter->vcn_dec_ib_rc = dec_rc;
    (void)snprintf(msg, sizeof(msg), "vcn: ib test enc_rc=%d dec_rc=%d", enc_rc, dec_rc);
    nagi_phx_log(adapter, 1u, msg);

    if (enc_rc != 0 || dec_rc != 0 || __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        if (__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            return nagi_phx_first_or_last_error(adapter);
        }
        return (enc_rc != 0) ? enc_rc : dec_rc;
    }
    return NAGI_PHX_OK;
}
#endif /* !defined(NAGI_PHX_RELEASE_NO_VCN) */

static int unwind_single_step(NagiPhxAdapter *a, NagiPhxStepId step, bool hw_access_lost)
{
    struct amdgpu_ip_block blk;
    uint32_t before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
    int rc = NAGI_PHX_OK;
    bool lost = hw_access_lost || nagi_phx_hw_access_lost(a);
    memset(&blk, 0, sizeof(blk));
    blk.adev = &a->adev;

    switch (step) {
    case NAGI_PHX_STEP_VCN:
        rc = phx_vcn_stop_safe(a, lost);
        break;
    case NAGI_PHX_STEP_SDMA:
        if (a->mode2_reset_halted_gc) {
            a->sdma_trap_irq_enabled = false;
            a->adev.ip_blocks[7].status.hw = false;
            a->adev.gfx.is_poweron = false;
            break;
        }
        if (!lost && a->sdma_trap_irq_enabled &&
            a->adev.sdma.trap_irq.funcs && a->adev.sdma.trap_irq.funcs->set) {
            (void)amdgpu_irq_put(&a->adev, &a->adev.sdma.trap_irq, (unsigned)AMDGPU_SDMA_IRQ_INSTANCE0);
        }
        a->sdma_trap_irq_enabled = false;
        if (lost) {
            /* hw_access_lost while SDMA was active -> quarantine SDMA ring BO & WB slots,
             * forbid same-boot rebind, and record STEP_SDMA unwind failure! */
            if (a->adev.ip_blocks[7].status.hw) {
                if (a->adev.sdma.instance[0].ring.ring_obj) {
                    nagi_phx_quarantine_tracked_bo(a, a->adev.sdma.instance[0].ring.ring_obj);
                }
                {
                    uint64_t tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
                    a->wb_quarantined_mask |= a->wb_used_mask;
                    __atomic_store_n(&a->same_boot_rebind_forbidden, true, __ATOMIC_RELEASE);
                    a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
                }
                nagi_phx_sync_journal_quarantine(a);
                rc = NAGI_PHX_ERR_NOT_READY;
            }
        } else if (sdma_v6_0_ip_funcs.hw_fini) {
            rc = sdma_v6_0_ip_funcs.hw_fini(&blk);
            if (rc == NAGI_PHX_OK && __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
                rc = __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
            }
            if (rc != NAGI_PHX_OK) {
                if (a->adev.sdma.instance[0].ring.ring_obj) {
                    nagi_phx_quarantine_tracked_bo(a, a->adev.sdma.instance[0].ring.ring_obj);
                }
                {
                    uint64_t tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
                    a->wb_quarantined_mask |= a->wb_used_mask;
                    __atomic_store_n(&a->same_boot_rebind_forbidden, true, __ATOMIC_RELEASE);
                    a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
                }
                nagi_phx_sync_journal_quarantine(a);
            }
        }
        a->adev.ip_blocks[7].status.hw = false;
        break;
    case NAGI_PHX_STEP_MES:
        if (a->mode2_reset_halted_gc) {
            a->adev.ip_blocks[6].status.hw = false;
            a->adev.gfx.is_poweron = false;
            break;
        }
        if (lost) {
            /* hw_access_lost while MES was active -> quarantine MES DMA BOs & WB slots,
             * forbid same-boot rebind, and record STEP_MES unwind failure! */
            if (a->adev.ip_blocks[6].status.hw) {
                nagi_phx_quarantine_mes_dma(a);
                rc = NAGI_PHX_ERR_NOT_READY;
            }
        } else if (mes_v11_0_ip_block.funcs && mes_v11_0_ip_block.funcs->hw_fini) {
            rc = mes_v11_0_ip_block.funcs->hw_fini(&blk);
            if (rc == NAGI_PHX_OK && __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
                rc = __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
            }
            if (rc != NAGI_PHX_OK) {
                nagi_phx_quarantine_mes_dma(a);
            }
        }
        a->adev.ip_blocks[6].status.hw = false;
        break;
    case NAGI_PHX_STEP_GFX:
        if (a->mode2_reset_halted_gc) {
            a->gfx_eop_irq_enabled = false;
            a->compute_eop_irq_enabled = false;
            a->vm_fault_irq_enabled = false;
            for (uint32_t ridx = 0u; ridx < AMDGPU_MAX_RINGS; ridx++) {
                __atomic_store_n(&a->ring_irq[ridx].eop_irq_enabled, false, __ATOMIC_RELEASE);
            }
            a->adev.ip_blocks[5].status.hw = false;
            a->adev.gfx.is_poweron = false;
            break;
        }
        a->adev.no_hw_access = lost;
        if (!lost) {
            /* cleanly disable GFX EOP (type 0), Compute KCQ EOP (type 2), and VM fault IRQs
             * via amdgpu_irq_put BEFORE tearing down GC hardware! */
            if (a->compute_eop_irq_enabled && a->adev.gfx.eop_irq.funcs && a->adev.gfx.eop_irq.funcs->set) {
                (void)amdgpu_irq_put(&a->adev, &a->adev.gfx.eop_irq, (unsigned)AMDGPU_CP_IRQ_COMPUTE_MEC1_PIPE0_EOP);
            }
            if (a->gfx_eop_irq_enabled && a->adev.gfx.eop_irq.funcs && a->adev.gfx.eop_irq.funcs->set) {
                (void)amdgpu_irq_put(&a->adev, &a->adev.gfx.eop_irq, (unsigned)AMDGPU_CP_IRQ_GFX_ME0_PIPE0_EOP);
            }
            if (a->vm_fault_irq_enabled && a->adev.gmc.vm_fault.funcs && a->adev.gmc.vm_fault.funcs->set) {
                (void)amdgpu_irq_put(&a->adev, &a->adev.gmc.vm_fault, 0u);
            }
        }
        a->gfx_eop_irq_enabled = false;
        a->compute_eop_irq_enabled = false;
        a->vm_fault_irq_enabled = false;
        for (uint32_t ridx = 0u; ridx < AMDGPU_MAX_RINGS; ridx++) {
            __atomic_store_n(&a->ring_irq[ridx].eop_irq_enabled, false, __ATOMIC_RELEASE);
        }
        if (lost) {
            /* hw_access_lost while GFX queues were active -> quarantine ring/MQD/WB
             * DMA BOs, forbid same-boot rebind, and record STEP_GFX unwind failure! */
            if (a->adev.ip_blocks[5].status.hw) {
                nagi_phx_quarantine_gfx_dma(a);
                rc = NAGI_PHX_ERR_NOT_READY;
            }
        } else if (gfx_v11_0_ip_block.funcs && gfx_v11_0_ip_block.funcs->hw_fini) {
            rc = gfx_v11_0_ip_block.funcs->hw_fini(&blk);
            if (rc == NAGI_PHX_OK && __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
                rc = __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
            }
            if (rc != NAGI_PHX_OK) {
                /* failed KGQ/KCQ unmap -> quarantine GFX DMA BOs & forbid rebind! */
                nagi_phx_quarantine_gfx_dma(a);
            }
        }
        a->adev.ip_blocks[5].status.hw = false;
        break;
    case NAGI_PHX_STEP_GFXHUB:
        if (a->mode2_reset_halted_gc) {
            a->pci_dev.gfxhub_gart_enabled = false;
            a->adev.gfx.is_poweron = false;
            break;
        }
        if (!lost && a->pci_dev.gfxhub_gart_enabled &&
            nagi_phx_get_power_state(a) == NAGI_PHX_GFX_POWER_ON &&
            a->adev.gfxhub.funcs && a->adev.gfxhub.funcs->gart_disable) {
            a->adev.gfxhub.funcs->gart_disable(&a->adev);
            a->pci_dev.gfxhub_gart_enabled = false;
            if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
                rc = __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
            }
        }
        a->pci_dev.gfxhub_gart_enabled = false;
        break;
    case NAGI_PHX_STEP_SMU:
        /* Real SMU 13.0.4 MP1 unload (smu_v13_0_4_system_features_control -> PrepareMp1ForUnload).
         * Skipped when hw_access_lost (D3) so zero MMIO occurs on powered-off hardware. */
        if (!lost && a->smu.ppt_funcs && a->smu.ppt_funcs->system_features_control) {
            a->adev.in_s0ix = false;
            a->adev.in_s4 = false;
            rc = a->smu.ppt_funcs->system_features_control(&a->smu, false);
            if (rc == NAGI_PHX_OK && __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
                rc = __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
            }
        }
        if ((lost || rc != NAGI_PHX_OK) && a->smu_table_bo) {
            nagi_phx_quarantine_tracked_bo(a, a->smu_table_bo);
        }
        a->smu_table_addr_programmed = false;
        if (!lost && !nagi_phx_hw_access_lost(a)) {
            nagi_phx_set_power_state(a, NAGI_PHX_GFX_POWER_UNKNOWN);
        }
        a->smu_gfxoff_disallowed = false;
        a->adev.pm.dpm_enabled = false;
        a->vcn_powered_up = false;
        a->adev.gfx.is_poweron = false;
        a->adev.ip_blocks[4].status.hw = false;
        break;
    case NAGI_PHX_STEP_PSP:
        rc = nagi_phx_psp_hw_fini(a, lost);
        if (rc == NAGI_PHX_OK && __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
            rc = __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
        }
        a->adev.ip_blocks[3].status.hw = false;
        break;
    case NAGI_PHX_STEP_IH:
        if (!lost && a->adev.ip_blocks[2].status.hw &&
            ih_v6_0_ip_block.funcs && ih_v6_0_ip_block.funcs->hw_fini) {
            rc = ih_v6_0_ip_block.funcs->hw_fini(&blk);
            if (rc == NAGI_PHX_OK && __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
                rc = __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
            }
        }
        a->adev.ip_blocks[2].status.hw = false;
        /* Pure software teardown (safe even when hw_access_lost / D3). */
        amdgpu_irq_fini_sw(&a->adev);
        a->adev.ip_blocks[2].status.sw = false;
        break;
    case NAGI_PHX_STEP_GMC:
        if (!lost) {
            if (a->vm_fault_irq_enabled && a->adev.gmc.vm_fault.funcs && a->adev.gmc.vm_fault.funcs->set) {
                (void)amdgpu_irq_put(&a->adev, &a->adev.gmc.vm_fault, 0u);
            }
            a->vm_fault_irq_enabled = false;
            rc = gmc_v11_0_ip_funcs.hw_fini(&blk);
            if (rc == NAGI_PHX_OK && __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
                rc = __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
            }
        } else {
            a->vm_fault_irq_enabled = false;
        }
        a->adev.ip_blocks[1].status.hw = false;
        break;
    case NAGI_PHX_STEP_MMHUB:
        /* STEP_MMHUB acquire runs pure-SW mmhub->init; gart_disable belongs strictly to STEP_GMC. */
        break;
    case NAGI_PHX_STEP_NBIO:
        if (!lost && a->adev.nbio.funcs) {
            if (!nagi_phx_hw_access_lost(a) &&
                (a->nbio_substage_mask & NAGI_PHX_SUBSTAGE_NBIO_SELFRING_ENABLED) != 0u &&
                a->adev.nbio.funcs->enable_doorbell_selfring_aperture) {
                a->adev.nbio.funcs->enable_doorbell_selfring_aperture(&a->adev, false);
                if (rc == NAGI_PHX_OK && __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
                    rc = __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
                    before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
                }
            }
            if (!nagi_phx_hw_access_lost(a) && a->adev.nbio.funcs->enable_doorbell_aperture) {
                a->adev.nbio.funcs->enable_doorbell_aperture(&a->adev, false);
                if (rc == NAGI_PHX_OK && __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
                    rc = __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
                    before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
                }
            }
            if (!nagi_phx_hw_access_lost(a) && !a->inv.is_apu && a->adev.nbio.funcs->mc_access_enable) {
                a->adev.nbio.funcs->mc_access_enable(&a->adev, false);
                if (rc == NAGI_PHX_OK && __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
                    rc = __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
                }
            }
        }
        a->nbio_substage_mask = 0u;
        break;
    case NAGI_PHX_STEP_INVENTORY:
    default:
        break;
    }
    return rc;
}

static void gfxoff_lock(NagiPhxAdapter *a)
{
    nagi_phx_gfxoff_lock(a);
}

static void gfxoff_unlock(NagiPhxAdapter *a)
{
    nagi_phx_gfxoff_unlock(a);
}

/* Undoes every acquired step in exact reverse order, strictly once; returns first unwind error.
 * Preserves lost-access states (D3 / HIBERNATE) across unwind, or atomically arms target_state
 * inside gfxoff_lock when arm_power_state is true so no unlocked window exists.
 * Caller must NOT hold gfxoff_busy when already_locked == false. */
static int unwind_acquired_once_impl(NagiPhxAdapter *a, bool already_locked,
                                     bool arm_power_state, NagiPhxGfxPowerState target_state,
                                     bool clear_trap_state)
{
    NagiPhxAcquireJournal *j = &a->journal;
    NagiPhxGfxPowerState prev_state;
    bool was_lost;
    bool gc_wake_failed = false;
    const uint32_t gc_steps = (1u << (uint32_t)NAGI_PHX_STEP_SDMA) |
                              (1u << (uint32_t)NAGI_PHX_STEP_MES) |
                              (1u << (uint32_t)NAGI_PHX_STEP_GFX) |
                              (1u << (uint32_t)NAGI_PHX_STEP_GFXHUB);
    int first_err = NAGI_PHX_OK;
    if (!already_locked) {
        /* Drain all pending/running workitems BEFORE acquiring gfxoff_busy or unwinding IRQ/SMU. */
        nagi_phx_drain_all_works(a);
        gfxoff_lock(a);
    }
    if (clear_trap_state) {
        nagi_phx_clear_trap_state(a);
        a->adev.in_s0ix = false;
    }
    prev_state = nagi_phx_get_power_state(a);
    was_lost = nagi_phx_hw_access_lost(a);
    /* Runtime autonomous GFXOFF / S0ix / unknown-power safety: if any GC-domain step
     * (SDMA/MES/GFX/GFXHUB) is still pending unwind and power state is not POWER_ON:
     * - In POWER_GFXOFF or MODERN_S0IX, issue SMU_MSG_DisallowGfxOff BEFORE unwinding GC.
     * - If DisallowGfxOff fails, or if power state is already UNKNOWN/RESETTING/etc.,
     *   fail closed immediately (gc_wake_failed = true) without touching GC MMIO! */
    if (!was_lost && !a->mode2_reset_halted_gc) {
        uint32_t pending = j->acquired_mask & ~(j->unwound_mask | j->unwind_failed_mask);
        if ((pending & gc_steps) != 0u && prev_state != NAGI_PHX_GFX_POWER_ON) {
            if (prev_state == NAGI_PHX_GFX_POWER_GFXOFF || prev_state == NAGI_PHX_GFX_POWER_MODERN_S0IX) {
                uint32_t before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
                int wake_rc = smu_cmn_send_smc_msg(&a->smu, SMU_MSG_DisallowGfxOff, NULL);
                if (wake_rc == 0 && __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
                    wake_rc = __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
                }
                if (wake_rc == 0) {
                    a->smu_gfxoff_disallowed = true;
                    a->gfxoff_refcount = 1u;
                    a->adev.gfx.is_poweron = true;
                    nagi_phx_set_power_state(a, NAGI_PHX_GFX_POWER_ON);
                    prev_state = NAGI_PHX_GFX_POWER_ON;
                } else {
                    /* Fail closed: never touch unpowered GC MMIO; quarantine GC DMA BOs in unwind. */
                    gc_wake_failed = true;
                    first_err = (wake_rc < 0) ? wake_rc : NAGI_PHX_ERR_IO;
                }
            } else {
                gc_wake_failed = true;
                first_err = NAGI_PHX_ERR_NOT_READY;
            }
        }
    }
    nagi_phx_unwind_enter(a);
    /* Halt DAL DMCUB strictly BEFORE reverse IP unwind / PSP DESTROY_TMR while keeping
     * a->dmub_bo and a->dmub_fw resident until nagi_phx_adapter_destroy(). */
    if (a->dmub_hw_started || a->dmub_srv.hw_init) {
        int dmub_rc = nagi_phx_dmub_hw_fini(a, was_lost || nagi_phx_hw_access_lost(a));
        if (dmub_rc != NAGI_PHX_OK && first_err == NAGI_PHX_OK) {
            first_err = dmub_rc;
        }
    }
    /* If a forward trap left GC inside RLC safe mode (forward-write barrier suppressed
     * unset_safe_mode), exit RLC safe mode now under reviewed unwind BEFORE CG/PG ungate
     * or any IP block hw_fini. */
    if (!was_lost && !nagi_phx_hw_access_lost(a) && !gc_wake_failed &&
        !a->mode2_reset_halted_gc && a->adev.gfx.rlc.in_safe_mode[0]) {
        amdgpu_gfx_rlc_exit_safe_mode(&a->adev, 0);
    }
    /* Reverse-order PG then CG ungate BEFORE any IP block hw_fini (matching Linux
     * v7.3 amdgpu_device.c:3043-3044), gated strictly by cg_pg_substage_mask. */
    if (a->cg_pg_substage_mask != 0u) {
        bool cgpg_lost = was_lost || nagi_phx_hw_access_lost(a) || gc_wake_failed;
        int cgpg_rc = cg_pg_unwind_substages(a, cgpg_lost);
        if (cgpg_rc != NAGI_PHX_OK) {
            if (j->first_cleanup_step < 0) {
                j->first_cleanup_step = (int32_t)NAGI_PHX_STEP_SDMA;
                j->first_cleanup_error = cgpg_rc;
            }
            if (first_err == NAGI_PHX_OK) {
                first_err = cgpg_rc;
            }
        }
    }
    for (int i = (int)j->acquire_count - 1; i >= 0; i--) {
        NagiPhxStepId step = (NagiPhxStepId)j->acquire_order[i];
        uint32_t bit = 1u << (uint32_t)step;
        bool lost_now;
        int step_rc;
        if ((j->unwound_mask & bit) != 0u || (j->unwind_failed_mask & bit) != 0u) {
            continue;
        }
        /* Re-evaluate hw_access_lost on EVERY step so mid-unwind D3/HIBERNATE stops MMIO immediately. */
        lost_now = was_lost || nagi_phx_hw_access_lost(a) ||
                   (gc_wake_failed && ((bit & gc_steps) != 0u));
        step_rc = unwind_single_step(a, step, lost_now);
        if (step_rc != NAGI_PHX_OK) {
            j->unwind_failed_mask |= bit;
            if (j->first_cleanup_step < 0) {
                j->first_cleanup_step = (int32_t)step;
                j->first_cleanup_error = step_rc;
            }
            if (first_err == NAGI_PHX_OK) {
                first_err = step_rc;
            }
        } else {
            j->unwound_mask |= bit;
        }
        if (j->unwind_count < NAGI_PHX_MAX_JOURNAL_STEPS) {
            j->unwind_order[j->unwind_count++] = (uint32_t)step;
        }
    }
    nagi_phx_unwind_leave(a);
    /* Tear down M5 engine SW objects (rings, MQDs, CSB, cleaner shader, MES, SDMA) with 0 BO/WB leaks. */
    m5_sw_fini_engines(a);
    a->started = false;
    a->adev.in_s0ix = false;
    a->adev.pm.dpm_enabled = false;
    a->vcn_powered_up = false;
    a->vcn_hw_started = false;
    a->smu_gfxoff_disallowed = false;
    a->gfxoff_refcount = 0u;
    a->smu.smc_fw_state = SMU_FW_INIT;
    a->smu_table_addr_programmed = false;
    __atomic_store_n(&a->vmid_used_mask, 0u, __ATOMIC_RELEASE);
    for (uint32_t hub = 0u; hub < AMDGPU_MAX_VMHUBS; hub++) {
        __atomic_store_n(&a->vm_inv_eng_used[hub], 0u, __ATOMIC_RELEASE);
    }
    if (arm_power_state) {
        nagi_phx_set_power_state(a, target_state);
    } else {
        /* Never overwrite an active D3/HIBERNATE state (including one armed mid-unwind) back to UNKNOWN. */
        if (!nagi_phx_hw_access_lost(a)) {
            nagi_phx_set_power_state(a, was_lost ? prev_state : NAGI_PHX_GFX_POWER_UNKNOWN);
        }
    }
    a->adev.gfx.is_poweron = false;
    a->adev.gfx.rlc.in_safe_mode[0] = false;
    a->mode2_reset_halted_gc = false;
    (void)nagi_phx_sdma_reset_copy_boundary(a);
    nagi_phx_sync_journal_quarantine(a);
    if (!already_locked) {
        gfxoff_unlock(a);
    }
    return first_err;
}

static int unwind_acquired_once(NagiPhxAdapter *a)
{
    return unwind_acquired_once_impl(a, false, false, NAGI_PHX_GFX_POWER_UNKNOWN, false);
}

static int fail_start_at(NagiPhxAdapter *a, NagiPhxStepId step, int err)
{
    int orig_err = (err < 0) ? err : NAGI_PHX_ERR_IO;
    int cleanup_rc;
    a->journal.failed_step = (int32_t)step;
    a->journal.last_error = orig_err;
    __atomic_store_n(&a->last_error, orig_err, __ATOMIC_RELEASE);

    /* Unwind any partial NBIO sub-stage effects acquired before STEP_NBIO completed. */
    if (step == NAGI_PHX_STEP_NBIO && a->nbio_substage_mask != 0u && !nagi_phx_hw_access_lost(a)) {
        uint32_t before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
        int sub_rc = NAGI_PHX_OK;
        nagi_phx_unwind_enter(a);
        if (!nagi_phx_hw_access_lost(a) &&
            (a->nbio_substage_mask & NAGI_PHX_SUBSTAGE_NBIO_SELFRING_ENABLED) != 0u &&
            a->adev.nbio.funcs && a->adev.nbio.funcs->enable_doorbell_selfring_aperture) {
            a->adev.nbio.funcs->enable_doorbell_selfring_aperture(&a->adev, false);
            if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps && sub_rc == NAGI_PHX_OK) {
                sub_rc = __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
                before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
            }
        }
        if (!nagi_phx_hw_access_lost(a) &&
            (a->nbio_substage_mask & NAGI_PHX_SUBSTAGE_NBIO_DOORBELL_ENABLED) != 0u &&
            a->adev.nbio.funcs && a->adev.nbio.funcs->enable_doorbell_aperture) {
            a->adev.nbio.funcs->enable_doorbell_aperture(&a->adev, false);
            if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps && sub_rc == NAGI_PHX_OK) {
                sub_rc = __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
                before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
            }
        }
        if (!nagi_phx_hw_access_lost(a) &&
            !a->inv.is_apu &&
            (a->nbio_substage_mask & NAGI_PHX_SUBSTAGE_NBIO_MC_ENABLED) != 0u &&
            a->adev.nbio.funcs && a->adev.nbio.funcs->mc_access_enable) {
            a->adev.nbio.funcs->mc_access_enable(&a->adev, false);
            if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps && sub_rc == NAGI_PHX_OK) {
                sub_rc = __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
            }
        }
        nagi_phx_unwind_leave(a);
        a->nbio_substage_mask = 0u;
        if (sub_rc != NAGI_PHX_OK) {
            a->journal.unwind_failed_mask |= (1u << (uint32_t)NAGI_PHX_STEP_NBIO);
            if (a->journal.first_cleanup_step < 0) {
                a->journal.first_cleanup_step = (int32_t)NAGI_PHX_STEP_NBIO;
                a->journal.first_cleanup_error = sub_rc;
            }
        }
    }

    cleanup_rc = unwind_acquired_once(a);
    if (cleanup_rc != NAGI_PHX_OK && a->journal.first_cleanup_error == NAGI_PHX_OK) {
        a->journal.first_cleanup_error = cleanup_rc;
    }
    /* Never let cleanup overwrite the original start failure error. */
    a->journal.last_error = orig_err;
    __atomic_store_n(&a->last_error, orig_err, __ATOMIC_RELEASE);
    nagi_phx_sync_journal_quarantine(a);
    return orig_err;
}

int nagi_phx_order_start(NagiPhxAdapter *adapter)
{
    struct amdgpu_ip_block blk;
    int rc;

    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (adapter->started) {
        return NAGI_PHX_ERR_BUSY;
    }
    /* M4 quarantine rule: forbid same-boot restart/rebind once unhalted resources are quarantined. */
    if (__atomic_load_n(&adapter->same_boot_rebind_forbidden, __ATOMIC_ACQUIRE)) {
        return NAGI_PHX_ERR_BUSY;
    }
    rc = nagi_phx_require_irql(adapter, "nagi_phx_order_start", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }

    /* Fresh start begins new live hardware epoch: clear prior halt confirmation. */
    __atomic_store_n(&adapter->gpu_halt_confirmed, false, __ATOMIC_RELEASE);
    journal_reset(adapter);
    nagi_phx_reopen_works(adapter);
    nagi_phx_clear_trap_state(adapter);
    adapter->gfxoff_refcount = 0u;
    adapter->mode2_reset_halted_gc = false;
    adapter->smu_metrics_log_count = 0u;
    adapter->smu_dpm_clocks_logged = 0u;
    adapter->smu_raw_dump_last_ns = 0ULL;
    adapter->smu_raw_dump_seq = 0u;
    adapter->smu.smc_fw_state = SMU_FW_INIT;
    memset(&blk, 0, sizeof(blk));
    blk.adev = &adapter->adev;

    /* Step 0: Inventory + proven single-MSI + PCI Bus Master read-verify (zero MMIO before pass). */
    rc = adapter->inv.require_m4_memory_proof
             ? nagi_phx_validate_m4_inventory(&adapter->inv)
             : nagi_phx_validate_inventory(&adapter->inv);
    if (rc != NAGI_PHX_OK) {
        rc = fail_start_at(adapter, NAGI_PHX_STEP_INVENTORY, rc);
        goto out;
    }
    rc = nagi_phx_irq_validate_msi(adapter);
    if (rc != NAGI_PHX_OK) {
        rc = fail_start_at(adapter, NAGI_PHX_STEP_INVENTORY, rc);
        goto out;
    }
    /* M4 strict mode requires PCI config read-verify callback before any MMIO activation. */
    if (adapter->inv.require_m4_memory_proof && !adapter->ops.pci_read_config32) {
        rc = fail_start_at(adapter, NAGI_PHX_STEP_INVENTORY, NAGI_PHX_ERR_NOTSUPP);
        goto out;
    }
    /* Transition out of D3 into D0 (power state UNKNOWN until IMU powers GC) before PCI verify / first MMIO. */
    nagi_phx_set_power_state(adapter, NAGI_PHX_GFX_POWER_UNKNOWN);
    if (adapter->ops.pci_set_master || adapter->ops.pci_read_config32) {
        pci_set_master(&adapter->pci_dev);
        if (__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            rc = fail_start_at(adapter, NAGI_PHX_STEP_INVENTORY, nagi_phx_first_or_last_error(adapter));
            goto out;
        }
    }
    journal_record_acquire(&adapter->journal, NAGI_PHX_STEP_INVENTORY);

    /* Step 1: NBIO 7.7.0 remap HDP, MC access, doorbell aperture (halt immediately on any fault/trap,
     * tracking each sub-stage so partial failure unwinds prior NBIO sub-effects cleanly). */
    adapter->adev.nbio.funcs->remap_hdp_registers(&adapter->adev);
    if (__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        rc = fail_start_at(adapter, NAGI_PHX_STEP_NBIO, nagi_phx_first_or_last_error(adapter));
        goto out;
    }
    adapter->nbio_substage_mask |= NAGI_PHX_SUBSTAGE_NBIO_HDP_REMAPPED;
    adapter->journal.last_substage_step = (int32_t)NAGI_PHX_STEP_NBIO;
    adapter->journal.last_substage_mask = adapter->nbio_substage_mask;

    adapter->adev.nbio.funcs->mc_access_enable(&adapter->adev, true);
    if (__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        rc = fail_start_at(adapter, NAGI_PHX_STEP_NBIO, nagi_phx_first_or_last_error(adapter));
        goto out;
    }
    adapter->nbio_substage_mask |= NAGI_PHX_SUBSTAGE_NBIO_MC_ENABLED;
    adapter->journal.last_substage_mask = adapter->nbio_substage_mask;

    adapter->adev.nbio.funcs->enable_doorbell_aperture(&adapter->adev, true);
    if (__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        rc = fail_start_at(adapter, NAGI_PHX_STEP_NBIO, nagi_phx_first_or_last_error(adapter));
        goto out;
    }
    adapter->nbio_substage_mask |= NAGI_PHX_SUBSTAGE_NBIO_DOORBELL_ENABLED;
    adapter->journal.last_substage_mask = adapter->nbio_substage_mask;

    if (adapter->inv.enable_m5_runtime) {
        if (adapter->adev.nbio.funcs->enable_doorbell_selfring_aperture) {
            adapter->adev.nbio.funcs->enable_doorbell_selfring_aperture(&adapter->adev, true);
            if (__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
                rc = fail_start_at(adapter, NAGI_PHX_STEP_NBIO, nagi_phx_first_or_last_error(adapter));
                goto out;
            }
            adapter->nbio_substage_mask |= NAGI_PHX_SUBSTAGE_NBIO_SELFRING_ENABLED;
            adapter->journal.last_substage_mask = adapter->nbio_substage_mask;
        }
        if (adapter->adev.nbio.funcs->init_registers) {
            adapter->adev.nbio.funcs->init_registers(&adapter->adev);
            if (__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
                rc = fail_start_at(adapter, NAGI_PHX_STEP_NBIO, nagi_phx_first_or_last_error(adapter));
                goto out;
            }
            adapter->nbio_substage_mask |= NAGI_PHX_SUBSTAGE_NBIO_INIT_REGS;
            adapter->journal.last_substage_mask = adapter->nbio_substage_mask;
        }
        /* read live NBIO 7.7 strap chip_rev -> external_rev = chip_rev + 1 (1..0x7F),
         * strictly separate from PCI revision_id (0x04)! */
        {
            u32 chip_rev = amdgpu_device_get_rev_id(&adapter->adev);
            if (__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
                rc = fail_start_at(adapter, NAGI_PHX_STEP_NBIO, nagi_phx_first_or_last_error(adapter));
                goto out;
            }
            if (chip_rev >= 0x7Fu) {
                rc = fail_start_at(adapter, NAGI_PHX_STEP_NBIO, NAGI_PHX_ERR_NOTSUPP);
                goto out;
            }
            adapter->adev.rev_id = chip_rev;
            adapter->external_rev_id = chip_rev + 1u;
            adapter->adev.external_rev_id = adapter->external_rev_id;
        }
    }
    journal_record_acquire(&adapter->journal, NAGI_PHX_STEP_NBIO);

    /* Step 2: MMHUB 3.0.1 init (unmodified AMD, outside GC power domain). */
    adapter->adev.mmhub.funcs->init(&adapter->adev);
    if (__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        rc = fail_start_at(adapter, NAGI_PHX_STEP_MMHUB, nagi_phx_first_or_last_error(adapter));
        goto out;
    }
    journal_record_acquire(&adapter->journal, NAGI_PHX_STEP_MMHUB);

    /* Step 3: GMC 11.0 hw_init (unmodified AMD: runs amdgpu_gtt_mgr_recover -> checked MMHUB gart_enable). */
    adapter->pci_dev.tlb_flush_err = 0;
    adapter->gart_recover_error = NAGI_PHX_OK;
    rc = gmc_v11_0_ip_funcs.hw_init(&blk);
    if (rc == 0 && (adapter->pci_dev.tlb_flush_err != 0 || __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE))) {
        /* hw_init already ran mmhub->gart_enable before a TLB timeout or late MMIO allowlist trap:
         * tear down that partial MMHUB hardware state under in_unwind while preserving original error. */
        bool was_trapped = __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE);
        int first_err = was_trapped ? nagi_phx_first_or_last_error(adapter) : NAGI_PHX_ERR_TIMEOUT;
        if (adapter->gart_recover_error == NAGI_PHX_OK && !nagi_phx_hw_access_lost(adapter)) {
            uint32_t before_traps = __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE);
            nagi_phx_unwind_enter(adapter);
            int fini_rc = gmc_v11_0_ip_funcs.hw_fini(&blk);
            nagi_phx_unwind_leave(adapter);
            if (fini_rc == NAGI_PHX_OK && __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
                fini_rc = __atomic_load_n(&adapter->last_error, __ATOMIC_ACQUIRE);
            }
            if (fini_rc != NAGI_PHX_OK) {
                adapter->journal.unwind_failed_mask |= (1u << (uint32_t)NAGI_PHX_STEP_GMC);
                if (adapter->journal.first_cleanup_step < 0) {
                    adapter->journal.first_cleanup_step = (int32_t)NAGI_PHX_STEP_GMC;
                    adapter->journal.first_cleanup_error = fini_rc;
                }
            }
        }
        /* Preserve trapped/last_error atomically (never wipe a concurrent DIRQL or cleanup fault). */
        rc = fail_start_at(adapter, NAGI_PHX_STEP_GMC, first_err);
        goto out;
    }
    if (rc != 0 || __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        int err = __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)
                      ? nagi_phx_first_or_last_error(adapter)
                      : rc;
        rc = fail_start_at(adapter, NAGI_PHX_STEP_GMC, err);
        goto out;
    }
    /* M4: Read-back verify written MMHUB VMID0/VMID1 context registers before proceeding;
     * check cleanup hw_fini status and traps into unwind_failed_mask on failure! */
    rc = verify_mmhub_vm_context_readback(adapter);
    if (rc != NAGI_PHX_OK) {
        if (!nagi_phx_hw_access_lost(adapter)) {
            uint32_t before_traps = __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE);
            nagi_phx_unwind_enter(adapter);
            int fini_rc = gmc_v11_0_ip_funcs.hw_fini(&blk);
            nagi_phx_unwind_leave(adapter);
            if (fini_rc == NAGI_PHX_OK && __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
                fini_rc = __atomic_load_n(&adapter->last_error, __ATOMIC_ACQUIRE);
            }
            if (fini_rc != NAGI_PHX_OK) {
                adapter->journal.unwind_failed_mask |= (1u << (uint32_t)NAGI_PHX_STEP_GMC);
                if (adapter->journal.first_cleanup_step < 0) {
                    adapter->journal.first_cleanup_step = (int32_t)NAGI_PHX_STEP_GMC;
                    adapter->journal.first_cleanup_error = fini_rc;
                }
            }
        }
        rc = fail_start_at(adapter, NAGI_PHX_STEP_GMC, rc);
        goto out;
    }
    journal_record_acquire(&adapter->journal, NAGI_PHX_STEP_GMC);
    adapter->adev.ip_blocks[1].status.hw = true;

    /* Step 4: IH 6.0 / IRQ single-MSI setup (full ih_v6_0 sw/hw_init when enable_m5_runtime). */
    if (adapter->inv.enable_m5_runtime) {
        rc = ih_v6_0_ip_block.funcs->early_init(&blk);
        if (rc == 0) {
            rc = ih_v6_0_ip_block.funcs->sw_init(&blk);
        }
        if (rc == 0) {
            adapter->adev.ip_blocks[2].status.sw = true;
            rc = ih_v6_0_ip_block.funcs->hw_init(&blk);
        }
        if (rc != 0 || __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            int err = __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)
                          ? nagi_phx_first_or_last_error(adapter)
                          : rc;
            amdgpu_irq_fini_sw(&adapter->adev);
            adapter->adev.ip_blocks[2].status.sw = false;
            rc = fail_start_at(adapter, NAGI_PHX_STEP_IH, err);
            goto out;
        }
        adapter->adev.ip_blocks[2].status.hw = true;
    } else {
        rc = amdgpu_irq_init(&adapter->adev);
        if (rc != 0 || __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            int err = __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)
                          ? nagi_phx_first_or_last_error(adapter)
                          : rc;
            rc = fail_start_at(adapter, NAGI_PHX_STEP_IH, err);
            goto out;
        }
    }
    journal_record_acquire(&adapter->journal, NAGI_PHX_STEP_IH);

    /* Step 5 (M5): Engine SW init (SDMA, MES, GFX microcode + rings/MQDs) + PSP 13.0.4 FW load & AUTOLOAD_RLC. */
    if (adapter->inv.enable_m5_runtime) {
        rc = m5_sw_init_engines(adapter);
        if (rc == NAGI_PHX_OK && !__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            rc = nagi_phx_psp_hw_init(adapter);
        }
        if (rc != NAGI_PHX_OK || __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            int err = __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)
                          ? nagi_phx_first_or_last_error(adapter)
                          : rc;
            rc = fail_start_at(adapter, NAGI_PHX_STEP_PSP, err);
            goto out;
        }
        adapter->adev.ip_blocks[3].status.hw = true;
        journal_record_acquire(&adapter->journal, NAGI_PHX_STEP_PSP);
    }

    /* Step 6: SMU 13.0.4 IMU GFX power-up + direct DisallowGfxOff (BEFORE GFXHUB!). */
    rc = amdgpu_dpm_set_gfx_power_up_by_imu(&adapter->adev);
    if (rc == 0 && !__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE) && adapter->inv.enable_m5_runtime) {
        rc = smu_cmn_send_smc_msg(&adapter->smu, SMU_MSG_DisallowGfxOff, NULL);
        if (rc == 0) {
            uint32_t smc_ver = 0u;
            int ver_rc;
            /* Unified GFXOFF mailbox ownership: tie gfxoff_refcount strictly to observed successful
             * DisallowGfxOff mailbox commands so nested false/true pairs cannot undo STEP_SMU's hold! */
            adapter->smu_gfxoff_disallowed = true;
            adapter->gfxoff_refcount = 1u;
            /* Read live SMU firmware version; fail closed to 0 if unavailable. */
            adapter->smu.smc_fw_version = 0u;
            adapter->adev.pm.fw_version = 0u;
            ver_rc = smu_cmn_get_smc_version(&adapter->smu, NULL, &smc_ver);
            if (ver_rc == 0 && !__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
                adapter->adev.pm.fw_version = smc_ver;
            } else {
                adapter->smu.smc_fw_version = 0u;
                adapter->adev.pm.fw_version = 0u;
            }
        }
    }
    if (rc != 0 || __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        int err = __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)
                      ? nagi_phx_first_or_last_error(adapter)
                      : rc;
        rc = fail_start_at(adapter, NAGI_PHX_STEP_SMU, err);
        goto out;
    }
    adapter->adev.ip_blocks[4].status.hw = true;
    if (adapter->inv.enable_m5_runtime) {
        adapter->adev.pm.dpm_enabled = true;
    }
    journal_record_acquire(&adapter->journal, NAGI_PHX_STEP_SMU);

    /* Step 7: GFXHUB 3.0 init & gart_enable (once, with readback + direct VMID0 ENG17 TLB flush
     * check BEFORE CP start for BOTH M4 and M5 modes). */
    adapter->pci_dev.tlb_flush_err = 0;
    adapter->pci_dev.gfxhub_gart_enabled = false;
    adapter->adev.gfxhub.funcs->init(&adapter->adev);
    rc = adapter->adev.gfxhub.funcs->gart_enable(&adapter->adev);
    if (rc == 0 && !__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        adapter->pci_dev.gfxhub_gart_enabled = true;
        /* Read-back verify written GFXHUB VMID0/VMID1 context registers before CP starts! */
        rc = verify_gfxhub_vm_context_readback(adapter);
    }
    if (rc == 0 && !__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        /* direct GFXHUB VMID0 ENG17 TLB flush verified BEFORE CP start! */
        rc = nagi_phx_addr_flush_gpu_tlb(adapter, 0u, NAGI_PHX_HUB_GFX0, 17u);
        if (rc == NAGI_PHX_OK && adapter->pci_dev.tlb_flush_err != 0) {
            rc = NAGI_PHX_ERR_TIMEOUT;
        }
    }
    if (rc != 0 || __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        bool was_trapped = __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE);
        int first_err = was_trapped ? nagi_phx_first_or_last_error(adapter) : rc;
        if (!nagi_phx_hw_access_lost(adapter) && nagi_phx_get_power_state(adapter) == NAGI_PHX_GFX_POWER_ON &&
            adapter->adev.gfxhub.funcs && adapter->adev.gfxhub.funcs->gart_disable) {
            uint32_t before_traps = __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE);
            nagi_phx_unwind_enter(adapter);
            adapter->adev.gfxhub.funcs->gart_disable(&adapter->adev);
            nagi_phx_unwind_leave(adapter);
            if (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
                adapter->journal.unwind_failed_mask |= (1u << (uint32_t)NAGI_PHX_STEP_GFXHUB);
                if (adapter->journal.first_cleanup_step < 0) {
                    adapter->journal.first_cleanup_step = (int32_t)NAGI_PHX_STEP_GFXHUB;
                    adapter->journal.first_cleanup_error = __atomic_load_n(&adapter->last_error, __ATOMIC_ACQUIRE);
                }
            }
        }
        adapter->pci_dev.gfxhub_gart_enabled = false;
        /* Preserve trapped/last_error atomically (never wipe a concurrent DIRQL or cleanup fault). */
        rc = fail_start_at(adapter, NAGI_PHX_STEP_GFXHUB, first_err);
        goto out;
    }
    journal_record_acquire(&adapter->journal, NAGI_PHX_STEP_GFXHUB);

    /* Steps 8..10 (M5): GC 11.0.1 hw_init -> MES 11.0 hw_init -> SDMA 6.0.1 hw_init. */
    if (adapter->inv.enable_m5_runtime) {
        /* M1: Verify RLC BOOTLOAD_COMPLETE == 1 AND idle CP (regCP_STAT == 0)
         * separately after PSP AUTOLOAD_RLC + SMU IMU power-up using bounded PASSIVE ms-scale
         * polling (~100 ms with sleep_ms(1) after initial 16 us spin), BEFORE starting CP! */
        {
            struct amdgpu_device *adev = &adapter->adev;
            uint32_t before_traps = __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE);
            uint32_t boot_st = 0u;
            bool boot_ok = false;
            bool cp_idle = false;
            for (uint32_t poll = 0u; poll < 116u; poll++) {
                boot_st = RREG32_SOC15(GC, 0, regRLC_RLCS_BOOTLOAD_STATUS_gc_11_0_1);
                if (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
                    rc = fail_start_at(adapter, NAGI_PHX_STEP_GFX, nagi_phx_first_or_last_error(adapter));
                    goto out;
                }
                if (REG_GET_FIELD(boot_st, RLC_RLCS_BOOTLOAD_STATUS, BOOTLOAD_COMPLETE) == 1u) {
                    boot_ok = true;
                    break;
                }
                if (poll < 16u) {
                    udelay(1);
                } else if (adapter->ops.sleep_ms) {
                    adapter->ops.sleep_ms(adapter->ops.ctx, 1u);
                } else {
                    udelay(1);
                }
            }
            if (!boot_ok) {
                rc = fail_start_at(adapter, NAGI_PHX_STEP_GFX, NAGI_PHX_ERR_TIMEOUT);
                goto out;
            }
            for (uint32_t poll = 0u; poll < 66u; poll++) {
                uint32_t cp_st = RREG32_SOC15(GC, 0, regCP_STAT);
                if (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
                    rc = fail_start_at(adapter, NAGI_PHX_STEP_GFX, nagi_phx_first_or_last_error(adapter));
                    goto out;
                }
                if (cp_st == 0u) {
                    cp_idle = true;
                    break;
                }
                if (poll < 16u) {
                    udelay(1);
                } else if (adapter->ops.sleep_ms) {
                    adapter->ops.sleep_ms(adapter->ops.ctx, 1u);
                } else {
                    udelay(1);
                }
            }
            if (!cp_idle) {
                rc = fail_start_at(adapter, NAGI_PHX_STEP_GFX, NAGI_PHX_ERR_BUSY);
                goto out;
            }
        }
        /* validate GC topology bounds & divisors BEFORE GC hw_init! */
        rc = nagi_phx_gfx_validate_topology(&adapter->adev);
        if (rc != NAGI_PHX_OK) {
            rc = fail_start_at(adapter, NAGI_PHX_STEP_GFX, rc);
            goto out;
        }
        rc = gfx_v11_0_ip_block.funcs->hw_init(&blk);
        if (rc == 0 && !__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            /* Read live regTA_CNTL2.TRUNCATE_COORD_MODE while GC is powered and GFXOFF disallowed. */
            struct amdgpu_device *adev = &adapter->adev;
            uint32_t ta_cntl2 = RREG32_SOC15(GC, 0, regTA_CNTL2);
            if (!__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
                adev->gfx.config.ta_cntl2_truncate_coord_mode =
                    REG_GET_FIELD(ta_cntl2, TA_CNTL2, TRUNCATE_COORD_MODE) ? 1u : 0u;
            }
        }
        if (rc == 0 && !__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            /* enable & verify BOTH GFX (type 0) AND Compute KCQ (type 2)
             * EOP IRQs plus VM fault IRQs right after GC hw_init, tracking per-ring state! */
            if (adapter->adev.gfx.eop_irq.funcs && adapter->adev.gfx.eop_irq.funcs->set) {
                rc = amdgpu_irq_get(&adapter->adev, &adapter->adev.gfx.eop_irq,
                                    (unsigned)AMDGPU_CP_IRQ_GFX_ME0_PIPE0_EOP);
                if (rc == 0) {
                    adapter->gfx_eop_irq_enabled = true;
                    if (adapter->adev.gfx.gfx_ring[0].idx < AMDGPU_MAX_RINGS) {
                        __atomic_store_n(&adapter->ring_irq[adapter->adev.gfx.gfx_ring[0].idx].eop_irq_enabled,
                                         true, __ATOMIC_RELEASE);
                    }
                }
                if (rc == 0 && adapter->adev.gfx.num_compute_rings > 0) {
                    rc = amdgpu_irq_get(&adapter->adev, &adapter->adev.gfx.eop_irq,
                                        (unsigned)AMDGPU_CP_IRQ_COMPUTE_MEC1_PIPE0_EOP);
                    if (rc == 0) {
                        adapter->compute_eop_irq_enabled = true;
                        if (adapter->adev.gfx.compute_ring[0].idx < AMDGPU_MAX_RINGS) {
                            __atomic_store_n(&adapter->ring_irq[adapter->adev.gfx.compute_ring[0].idx].eop_irq_enabled,
                                             true, __ATOMIC_RELEASE);
                        }
                    }
                }
            }
            if (rc == 0 && adapter->adev.gmc.vm_fault.funcs && adapter->adev.gmc.vm_fault.funcs->set) {
                rc = amdgpu_irq_get(&adapter->adev, &adapter->adev.gmc.vm_fault, 0u);
                if (rc == 0) {
                    adapter->vm_fault_irq_enabled = true;
                }
            }
        }
        if (rc != 0 || __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            int err = __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)
                          ? nagi_phx_first_or_last_error(adapter)
                          : rc;
            int sub_rc = NAGI_PHX_OK;
            bool need_gfx_quarantine = nagi_phx_hw_access_lost(adapter);
            if (!need_gfx_quarantine) {
                uint32_t traps_before = __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE);
                nagi_phx_unwind_enter(adapter);
                if (adapter->compute_eop_irq_enabled && adapter->adev.gfx.eop_irq.funcs && adapter->adev.gfx.eop_irq.funcs->set) {
                    (void)amdgpu_irq_put(&adapter->adev, &adapter->adev.gfx.eop_irq,
                                         (unsigned)AMDGPU_CP_IRQ_COMPUTE_MEC1_PIPE0_EOP);
                }
                if (adapter->gfx_eop_irq_enabled && adapter->adev.gfx.eop_irq.funcs && adapter->adev.gfx.eop_irq.funcs->set) {
                    (void)amdgpu_irq_put(&adapter->adev, &adapter->adev.gfx.eop_irq,
                                         (unsigned)AMDGPU_CP_IRQ_GFX_ME0_PIPE0_EOP);
                }
                if (adapter->vm_fault_irq_enabled && adapter->adev.gmc.vm_fault.funcs && adapter->adev.gmc.vm_fault.funcs->set) {
                    (void)amdgpu_irq_put(&adapter->adev, &adapter->adev.gmc.vm_fault, 0u);
                }
                if (gfx_v11_0_ip_block.funcs && gfx_v11_0_ip_block.funcs->hw_fini) {
                    int fini_rc = gfx_v11_0_ip_block.funcs->hw_fini(&blk);
                    if (fini_rc != 0) {
                        need_gfx_quarantine = true;
                        sub_rc = fini_rc;
                    }
                }
                if (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != traps_before) {
                    need_gfx_quarantine = true;
                    if (sub_rc == NAGI_PHX_OK) {
                        sub_rc = __atomic_load_n(&adapter->last_error, __ATOMIC_ACQUIRE);
                    }
                }
                nagi_phx_unwind_leave(adapter);
            } else {
                sub_rc = NAGI_PHX_ERR_NOT_READY;
            }
            adapter->gfx_eop_irq_enabled = false;
            adapter->compute_eop_irq_enabled = false;
            adapter->vm_fault_irq_enabled = false;
            for (uint32_t ridx = 0u; ridx < AMDGPU_MAX_RINGS; ridx++) {
                __atomic_store_n(&adapter->ring_irq[ridx].eop_irq_enabled, false, __ATOMIC_RELEASE);
            }
            if (need_gfx_quarantine) {
                nagi_phx_quarantine_gfx_dma(adapter);
                nagi_phx_quarantine_mes_dma(adapter);
                adapter->journal.unwind_failed_mask |= (1u << (uint32_t)NAGI_PHX_STEP_GFX);
                if (adapter->journal.first_cleanup_step < 0) {
                    adapter->journal.first_cleanup_step = (int32_t)NAGI_PHX_STEP_GFX;
                    adapter->journal.first_cleanup_error = (sub_rc != NAGI_PHX_OK) ? sub_rc : NAGI_PHX_ERR_IO;
                }
            }
            rc = fail_start_at(adapter, NAGI_PHX_STEP_GFX, err);
            goto out;
        }
        adapter->adev.ip_blocks[5].status.hw = true;
        journal_record_acquire(&adapter->journal, NAGI_PHX_STEP_GFX);

        rc = mes_v11_0_ip_block.funcs->hw_init(&blk);
        if (rc != 0 || __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            int err = __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)
                          ? nagi_phx_first_or_last_error(adapter)
                          : rc;
            rc = fail_start_at(adapter, NAGI_PHX_STEP_MES, err);
            goto out;
        }
        adapter->adev.ip_blocks[6].status.hw = true;
        journal_record_acquire(&adapter->journal, NAGI_PHX_STEP_MES);

        rc = sdma_v6_0_ip_funcs.hw_init(&blk);
        if (rc == 0 && !__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE) &&
            adapter->adev.sdma.trap_irq.funcs && adapter->adev.sdma.trap_irq.funcs->set) {
            /* Enable SDMA0_CNTL.TRAP_ENABLE via sdma_v6_0_set_trap_irq_state (default is 0). */
            rc = amdgpu_irq_get(&adapter->adev, &adapter->adev.sdma.trap_irq,
                                (unsigned)AMDGPU_SDMA_IRQ_INSTANCE0);
            if (rc == 0) {
                adapter->sdma_trap_irq_enabled = true;
            }
        }
        if (rc != 0 || __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            int err = __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)
                          ? nagi_phx_first_or_last_error(adapter)
                          : rc;
            int sub_rc = NAGI_PHX_OK;
            bool need_sdma_quarantine = nagi_phx_hw_access_lost(adapter);
            if (!need_sdma_quarantine) {
                uint32_t traps_before = __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE);
                nagi_phx_unwind_enter(adapter);
                if (adapter->sdma_trap_irq_enabled &&
                    adapter->adev.sdma.trap_irq.funcs && adapter->adev.sdma.trap_irq.funcs->set) {
                    (void)amdgpu_irq_put(&adapter->adev, &adapter->adev.sdma.trap_irq,
                                         (unsigned)AMDGPU_SDMA_IRQ_INSTANCE0);
                }
                if (sdma_v6_0_ip_funcs.hw_fini) {
                    int fini_rc = sdma_v6_0_ip_funcs.hw_fini(&blk);
                    if (fini_rc != 0) {
                        need_sdma_quarantine = true;
                        sub_rc = fini_rc;
                    }
                }
                if (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != traps_before) {
                    need_sdma_quarantine = true;
                    if (sub_rc == NAGI_PHX_OK) {
                        sub_rc = __atomic_load_n(&adapter->last_error, __ATOMIC_ACQUIRE);
                    }
                }
                nagi_phx_unwind_leave(adapter);
            } else {
                sub_rc = NAGI_PHX_ERR_NOT_READY;
            }
            adapter->sdma_trap_irq_enabled = false;
            if (need_sdma_quarantine) {
                if (adapter->adev.sdma.instance[0].ring.ring_obj) {
                    nagi_phx_quarantine_tracked_bo(adapter, adapter->adev.sdma.instance[0].ring.ring_obj);
                }
                {
                    uint64_t tok = adapter->ops.lock_acquire(adapter->ops.ctx, &adapter->pool_lock, true);
                    adapter->wb_quarantined_mask |= adapter->wb_used_mask;
                    __atomic_store_n(&adapter->same_boot_rebind_forbidden, true, __ATOMIC_RELEASE);
                    adapter->ops.lock_release(adapter->ops.ctx, &adapter->pool_lock, tok, true);
                }
                nagi_phx_sync_journal_quarantine(adapter);
                adapter->journal.unwind_failed_mask |= (1u << (uint32_t)NAGI_PHX_STEP_SDMA);
                if (adapter->journal.first_cleanup_step < 0) {
                    adapter->journal.first_cleanup_step = (int32_t)NAGI_PHX_STEP_SDMA;
                    adapter->journal.first_cleanup_error = (sub_rc != NAGI_PHX_OK) ? sub_rc : NAGI_PHX_ERR_IO;
                }
            }
            rc = fail_start_at(adapter, NAGI_PHX_STEP_SDMA, err);
            goto out;
        }
        adapter->adev.ip_blocks[7].status.hw = true;
        journal_record_acquire(&adapter->journal, NAGI_PHX_STEP_SDMA);

        /* Post-SDMA CG+PG activation (SOC21, GMC/MMHUB+ATHUB, IH, GC CG + GC PG) while
         * STEP_SMU's DisallowGfxOff hold (gfxoff_refcount == 1) remains active, gated by
         * internal cg_pg_substage_mask and unwound before hw_fini in unwind_acquired_once_impl. */
        rc = phx_cg_pg_activate(adapter);
        if (rc != NAGI_PHX_OK) {
            rc = fail_start_at(adapter, NAGI_PHX_STEP_SDMA, rc);
            goto out;
        }

        /* Step 11 (P013 V1a): Non-DPG VCN 4.0.2 bring-up (lab opt-in, default off). */
        if (adapter->inv.enable_vcn && adapter->vcn_state == NAGI_PHX_HARVEST_PRESENT) {
            rc = phx_vcn_start_step(adapter);
            if (rc != NAGI_PHX_OK) {
                rc = fail_start_at(adapter, NAGI_PHX_STEP_VCN, rc);
                goto out;
            }
        }
    }

    adapter->started = true;
    rc = NAGI_PHX_OK;

out:
    nagi_phx_scope_leave(adapter);
    return rc;
}

int nagi_phx_order_stop(NagiPhxAdapter *adapter)
{
    int rc, unwind_rc;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_require_irql(adapter, "nagi_phx_order_stop", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    unwind_rc = unwind_acquired_once_impl(adapter, false, false, NAGI_PHX_GFX_POWER_UNKNOWN, true);
    nagi_phx_scope_leave(adapter);
    if (__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        return nagi_phx_first_or_last_error(adapter);
    }
    if (unwind_rc != NAGI_PHX_OK) {
        __atomic_store_n(&adapter->last_error, unwind_rc, __ATOMIC_RELEASE);
    }
    return unwind_rc;
}

int nagi_phx_order_d3(NagiPhxAdapter *adapter)
{
    int rc, unwind_rc;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_require_irql(adapter, "nagi_phx_order_d3", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        /* ADR 0022: ALWAYS arm D3 zero-MMIO fence atomically under gfxoff_lock even on scope failure. */
        gfxoff_lock(adapter);
        nagi_phx_set_power_state(adapter, NAGI_PHX_GFX_POWER_D3);
        adapter->adev.gfx.is_poweron = false;
        gfxoff_unlock(adapter);
        return rc;
    }
    /* ADR 0022: arm D3 zero-MMIO fence inside gfxoff_lock as part of unwind (zero unlocked gap). */
    unwind_rc = unwind_acquired_once_impl(adapter, false, true, NAGI_PHX_GFX_POWER_D3, true);
    nagi_phx_scope_leave(adapter);
    if (__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        return nagi_phx_first_or_last_error(adapter);
    }
    if (unwind_rc != NAGI_PHX_OK) {
        __atomic_store_n(&adapter->last_error, unwind_rc, __ATOMIC_RELEASE);
    }
    return unwind_rc;
}

int nagi_phx_order_modern_standby_enter(NagiPhxAdapter *adapter)
{
    int rc;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (nagi_phx_require_irql(adapter, "nagi_phx_order_modern_standby_enter", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (!adapter->smu.ppt_funcs || !adapter->smu.ppt_funcs->gfx_off_control) {
        return nagi_phx_record_trap(adapter, "nagi_phx_order_modern_standby_enter", NAGI_PHX_ERR_NOTSUPP);
    }
    gfxoff_lock(adapter);
    if (!adapter->started || nagi_phx_hw_access_lost(adapter)) {
        gfxoff_unlock(adapter);
        return NAGI_PHX_ERR_NOT_READY;
    }
    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        gfxoff_unlock(adapter);
        return rc;
    }
    nagi_phx_clear_trap_state(adapter);
    /* P013 V1a: Cleanly stop & power-gate VCN 4.0.2 BEFORE entering Modern Standby (S0ix). */
    if (adapter->vcn_hw_started || adapter->vcn_powered_up) {
        int vcn_rc = phx_vcn_stop_safe(adapter, nagi_phx_hw_access_lost(adapter));
        if (vcn_rc != NAGI_PHX_OK || __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            int err = __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)
                          ? nagi_phx_first_or_last_error(adapter)
                          : vcn_rc;
            nagi_phx_scope_leave(adapter);
            __atomic_store_n(&adapter->last_error, err, __ATOMIC_RELEASE);
            gfxoff_unlock(adapter);
            return err;
        }
    }
    adapter->adev.in_s0ix = true;
    /* Avoid sending a duplicate SMU_MSG_AllowGfxOff if runtime autonomous GFXOFF is already active. */
    if (nagi_phx_get_power_state(adapter) == NAGI_PHX_GFX_POWER_GFXOFF &&
        adapter->gfxoff_refcount == 0u && !adapter->smu_gfxoff_disallowed) {
        rc = 0;
    } else {
        rc = smu_cmn_send_smc_msg(&adapter->smu, SMU_MSG_AllowGfxOff, NULL);
    }
    nagi_phx_scope_leave(adapter);
    if (rc != 0 || __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        int err = __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE) ? nagi_phx_first_or_last_error(adapter) : rc;
        adapter->adev.in_s0ix = false;
        __atomic_store_n(&adapter->last_error, err, __ATOMIC_RELEASE);
        gfxoff_unlock(adapter);
        return err;
    }
    adapter->gfxoff_refcount = 0u;
    adapter->smu_gfxoff_disallowed = false;
    nagi_phx_set_power_state(adapter, NAGI_PHX_GFX_POWER_MODERN_S0IX);
    adapter->adev.gfx.is_poweron = false;
    gfxoff_unlock(adapter);
    return NAGI_PHX_OK;
}

int nagi_phx_order_modern_standby_exit(NagiPhxAdapter *adapter)
{
    int rc;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (nagi_phx_require_irql(adapter, "nagi_phx_order_modern_standby_exit", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (!adapter->smu.ppt_funcs || !adapter->smu.ppt_funcs->gfx_off_control) {
        return nagi_phx_record_trap(adapter, "nagi_phx_order_modern_standby_exit", NAGI_PHX_ERR_NOTSUPP);
    }
    gfxoff_lock(adapter);
    if (!adapter->started || nagi_phx_hw_access_lost(adapter)) {
        gfxoff_unlock(adapter);
        return NAGI_PHX_ERR_NOT_READY;
    }
    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        gfxoff_unlock(adapter);
        return rc;
    }
    nagi_phx_clear_trap_state(adapter);
    rc = smu_cmn_send_smc_msg(&adapter->smu, SMU_MSG_DisallowGfxOff, NULL);
    adapter->adev.in_s0ix = false;
    nagi_phx_scope_leave(adapter);
    if (!nagi_phx_hw_access_lost(adapter)) {
        nagi_phx_set_power_state(adapter, NAGI_PHX_GFX_POWER_UNKNOWN);
    }
    adapter->adev.gfx.is_poweron = false;
    if (rc != 0 || __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        int err = __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE) ? nagi_phx_first_or_last_error(adapter) : rc;
        __atomic_store_n(&adapter->last_error, err, __ATOMIC_RELEASE);
        gfxoff_unlock(adapter);
        return err;
    }
    /* SMU now holds GFXOFF disallowed: track refcount = 1 so callers can symmetrically re-allow
     * GFXOFF via nagi_phx_gfx_off_control(adapter, true) after re-verifying POWER_ON. */
    adapter->gfxoff_refcount = 1u;
    adapter->smu_gfxoff_disallowed = true;
    adapter->smu_table_addr_programmed = false;
    gfxoff_unlock(adapter);
    /* Resume DMUB across S0ix using resident VRAM BO and cached firmware. */
    if (nagi_phx_dmub_has_resident_bo(adapter) && adapter->ops.read_vfct) {
        int dmub_rc = nagi_phx_dmub_resume(adapter, NULL, 0u, NULL);
        if (dmub_rc != NAGI_PHX_OK) {
            __atomic_store_n(&adapter->last_error, dmub_rc, __ATOMIC_RELEASE);
            return dmub_rc;
        }
    }
    return NAGI_PHX_OK;
}

int nagi_phx_order_hibernate(NagiPhxAdapter *adapter)
{
    int dmub_rc = NAGI_PHX_OK;
    int vcn_rc = NAGI_PHX_OK;
    int reset_rc;
    int unload_rc = NAGI_PHX_OK;
    int unwind_rc;
    bool smu_pending_unwind;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (nagi_phx_require_irql(adapter, "nagi_phx_order_hibernate", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    /* Fast reject before work-drain when hardware access is already lost (D3 / HIBERNATE). */
    if (nagi_phx_hw_access_lost(adapter)) {
        __atomic_store_n(&adapter->last_error, NAGI_PHX_ERR_NOT_READY, __ATOMIC_RELEASE);
        return NAGI_PHX_ERR_NOT_READY;
    }
    /* Drain all pending/running workitems BEFORE acquiring gfxoff_busy or touching Mode 2 reset / MP1 unload. */
    nagi_phx_drain_all_works(adapter);
    gfxoff_lock(adapter);
    /* Re-validate under gfxoff_lock so concurrent order_d3 / order_hibernate never causes post-fence MMIO. */
    if (nagi_phx_hw_access_lost(adapter)) {
        __atomic_store_n(&adapter->last_error, NAGI_PHX_ERR_NOT_READY, __ATOMIC_RELEASE);
        gfxoff_unlock(adapter);
        return NAGI_PHX_ERR_NOT_READY;
    }
    reset_rc = nagi_phx_scope_enter(adapter);
    if (reset_rc != NAGI_PHX_OK) {
        gfxoff_unlock(adapter);
        return reset_rc;
    }
    nagi_phx_clear_trap_state(adapter);
    /* Leaving S0ix into S4: clear in_s0ix and reset SMU hang state so Mode 2 + PrepareMp1ForUnload run. */
    adapter->adev.in_s0ix = false;
    adapter->smu.smc_fw_state = SMU_FW_INIT;
    /* Halt DAL DMCUB strictly BEFORE Mode 2 reset & PrepareMp1ForUnload (BO/FW stay resident). */
    if (adapter->dmub_hw_started || adapter->dmub_srv.hw_init) {
        nagi_phx_unwind_enter(adapter);
        dmub_rc = nagi_phx_dmub_hw_fini(adapter, nagi_phx_hw_access_lost(adapter));
        nagi_phx_unwind_leave(adapter);
    }
    /* P013 V1a: Cleanly stop & power-gate VCN 4.0.2 strictly BEFORE Mode 2 reset & PrepareMp1ForUnload. */
    {
        uint32_t vcn_bit = (1u << (uint32_t)NAGI_PHX_STEP_VCN);
        uint32_t vcn_pending = (adapter->journal.acquired_mask &
                                ~(adapter->journal.unwound_mask | adapter->journal.unwind_failed_mask)) & vcn_bit;
        if (vcn_pending != 0u || adapter->vcn_hw_started || adapter->vcn_powered_up) {
            nagi_phx_unwind_enter(adapter);
            vcn_rc = phx_vcn_stop_safe(adapter, nagi_phx_hw_access_lost(adapter));
            nagi_phx_unwind_leave(adapter);
            if (vcn_pending != 0u) {
                if (vcn_rc != NAGI_PHX_OK) {
                    adapter->journal.unwind_failed_mask |= vcn_bit;
                    if (adapter->journal.first_cleanup_step < 0) {
                        adapter->journal.first_cleanup_step = (int32_t)NAGI_PHX_STEP_VCN;
                        adapter->journal.first_cleanup_error = vcn_rc;
                    }
                } else {
                    adapter->journal.unwound_mask |= vcn_bit;
                }
                if (adapter->journal.unwind_count < NAGI_PHX_MAX_JOURNAL_STEPS) {
                    adapter->journal.unwind_order[adapter->journal.unwind_count++] = (uint32_t)NAGI_PHX_STEP_VCN;
                }
            }
        }
    }
    /* ADR 0022: graphics Mode 2 reset comes BEFORE MP1 unload, and its failure is recorded on its own. */
    reset_rc = amdgpu_dpm_mode2_reset(&adapter->adev);
    if (reset_rc == 0 && !__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        adapter->mode2_reset_halted_gc = true;
    } else if (reset_rc != 0) {
        __atomic_store_n(&adapter->last_error, reset_rc, __ATOMIC_RELEASE);
    }
    /* Check if STEP_SMU is still pending unwind (acquired AND neither unwound nor failed-unwind);
     * if not (post-stop or prior failed SMU unwind), execute PrepareMp1ForUnload explicitly on S4. */
    smu_pending_unwind = (((adapter->journal.acquired_mask &
                            ~(adapter->journal.unwound_mask | adapter->journal.unwind_failed_mask)) &
                           (1u << NAGI_PHX_STEP_SMU)) != 0u);
    if (!smu_pending_unwind && !nagi_phx_hw_access_lost(adapter) &&
        adapter->smu.ppt_funcs && adapter->smu.ppt_funcs->system_features_control) {
        adapter->adev.in_s4 = false;
        unload_rc = adapter->smu.ppt_funcs->system_features_control(&adapter->smu, false);
    }
    /* ADR 0022: ALWAYS arm HIBERNATE lost-access zero-MMIO fence atomically inside gfxoff_lock. */
    unwind_rc = unwind_acquired_once_impl(adapter, true, true, NAGI_PHX_GFX_POWER_HIBERNATE, false);
    nagi_phx_scope_leave(adapter);
    gfxoff_unlock(adapter);
    if (__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        return nagi_phx_first_or_last_error(adapter);
    }
    if (dmub_rc != NAGI_PHX_OK) {
        __atomic_store_n(&adapter->last_error, dmub_rc, __ATOMIC_RELEASE);
        return dmub_rc;
    }
    if (vcn_rc != NAGI_PHX_OK) {
        __atomic_store_n(&adapter->last_error, vcn_rc, __ATOMIC_RELEASE);
        return vcn_rc;
    }
    if (reset_rc != 0) {
        __atomic_store_n(&adapter->last_error, reset_rc, __ATOMIC_RELEASE);
        return reset_rc;
    }
    if (unload_rc != 0) {
        __atomic_store_n(&adapter->last_error, unload_rc, __ATOMIC_RELEASE);
        return unload_rc;
    }
    if (unwind_rc != 0) {
        __atomic_store_n(&adapter->last_error, unwind_rc, __ATOMIC_RELEASE);
    }
    return unwind_rc;
}

int nagi_phx_order_mode2_reset(NagiPhxAdapter *adapter)
{
    int rc;
    int dmub_rc = NAGI_PHX_OK;
    int vcn_rc = NAGI_PHX_OK;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_require_irql(adapter, "nagi_phx_order_mode2_reset", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    /* M3: drain any deferred vm_fault_work BEFORE taking gfxoff_lock for Mode 2 reset! */
    nagi_phx_drain_all_works(adapter);
    gfxoff_lock(adapter);
    /* ADR 0022: zero MMIO reads or writes while adapter has lost hardware access (D3 / HIBERNATE). */
    if (nagi_phx_hw_access_lost(adapter)) {
        __atomic_store_n(&adapter->last_error, NAGI_PHX_ERR_NOT_READY, __ATOMIC_RELEASE);
        gfxoff_unlock(adapter);
        return NAGI_PHX_ERR_NOT_READY;
    }
    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        gfxoff_unlock(adapter);
        return rc;
    }
    nagi_phx_clear_trap_state(adapter);
    adapter->smu.smc_fw_state = SMU_FW_INIT;
    /* Halt DAL DMCUB strictly BEFORE Mode 2 reset (BO/FW stay resident for TDR restart). */
    if (adapter->dmub_hw_started || adapter->dmub_srv.hw_init) {
        nagi_phx_unwind_enter(adapter);
        dmub_rc = nagi_phx_dmub_hw_fini(adapter, nagi_phx_hw_access_lost(adapter));
        nagi_phx_unwind_leave(adapter);
    }
    /* P013 V1a: Cleanly stop & power-gate VCN 4.0.2 strictly BEFORE Mode 2 reset! */
    {
        uint32_t vcn_bit = (1u << (uint32_t)NAGI_PHX_STEP_VCN);
        uint32_t vcn_pending = (adapter->journal.acquired_mask &
                                ~(adapter->journal.unwound_mask | adapter->journal.unwind_failed_mask)) & vcn_bit;
        if (vcn_pending != 0u || adapter->vcn_hw_started || adapter->vcn_powered_up) {
            nagi_phx_unwind_enter(adapter);
            vcn_rc = phx_vcn_stop_safe(adapter, nagi_phx_hw_access_lost(adapter));
            nagi_phx_unwind_leave(adapter);
            if (vcn_pending != 0u) {
                if (vcn_rc != NAGI_PHX_OK) {
                    adapter->journal.unwind_failed_mask |= vcn_bit;
                    if (adapter->journal.first_cleanup_step < 0) {
                        adapter->journal.first_cleanup_step = (int32_t)NAGI_PHX_STEP_VCN;
                        adapter->journal.first_cleanup_error = vcn_rc;
                    }
                } else {
                    adapter->journal.unwound_mask |= vcn_bit;
                }
                if (adapter->journal.unwind_count < NAGI_PHX_MAX_JOURNAL_STEPS) {
                    adapter->journal.unwind_order[adapter->journal.unwind_count++] = (uint32_t)NAGI_PHX_STEP_VCN;
                }
            }
        }
    }
    {
        bool disallow_failed = false;
        /* Runtime autonomous GFXOFF safety: disallow GFXOFF before Mode 2 reset if GFXOFF is active. */
        if (adapter->started && !nagi_phx_hw_access_lost(adapter) &&
            nagi_phx_get_power_state(adapter) == NAGI_PHX_GFX_POWER_GFXOFF) {
            rc = smu_cmn_send_smc_msg(&adapter->smu, SMU_MSG_DisallowGfxOff, NULL);
            if (rc == 0 && !__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
                adapter->smu_gfxoff_disallowed = true;
                adapter->gfxoff_refcount = 1u;
                adapter->adev.gfx.is_poweron = true;
                nagi_phx_set_power_state(adapter, NAGI_PHX_GFX_POWER_ON);
                rc = amdgpu_dpm_mode2_reset(&adapter->adev);
            } else {
                disallow_failed = true;
                if (rc == 0) {
                    rc = nagi_phx_first_or_last_error(adapter);
                }
            }
        } else {
            rc = amdgpu_dpm_mode2_reset(&adapter->adev);
        }
        /* clear started & power/GFXOFF ownership so reopening queues requires
         * fresh block & power checks! */
        adapter->started = false;
        adapter->smu_gfxoff_disallowed = false;
        adapter->smu_table_addr_programmed = false;
        adapter->gfxoff_refcount = 0u;
        adapter->sdma_trap_irq_enabled = false;
        adapter->gfx_eop_irq_enabled = false;
        adapter->compute_eop_irq_enabled = false;
        adapter->vm_fault_irq_enabled = false;
        for (uint32_t ridx = 0u; ridx < AMDGPU_MAX_RINGS; ridx++) {
            __atomic_store_n(&adapter->ring_irq[ridx].eop_irq_enabled, false, __ATOMIC_RELEASE);
        }
        adapter->pci_dev.gfxhub_gart_enabled = false;
        if (rc == NAGI_PHX_OK && !__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            adapter->mode2_reset_halted_gc = true;
        }
        if (!nagi_phx_hw_access_lost(adapter) && !disallow_failed) {
            nagi_phx_set_power_state(adapter, NAGI_PHX_GFX_POWER_UNKNOWN);
        }
    }
    adapter->adev.gfx.is_poweron = false;
    nagi_phx_scope_leave(adapter);
    gfxoff_unlock(adapter);
    if (__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        return nagi_phx_first_or_last_error(adapter);
    }
    if (dmub_rc != NAGI_PHX_OK && rc == NAGI_PHX_OK) {
        rc = dmub_rc;
    }
    if (vcn_rc != NAGI_PHX_OK && rc == NAGI_PHX_OK) {
        rc = vcn_rc;
    }
    if (rc != NAGI_PHX_OK) {
        __atomic_store_n(&adapter->last_error, rc, __ATOMIC_RELEASE);
    }
    return rc;
}

/* Read-only SMU 13.0.4 live clock (& optional DPM feature) telemetry (PASSIVE_LEVEL, fail-soft). */
static int smu_read_clocks_impl(NagiPhxAdapter *adapter,
                                bool include_features,
                                NagiPhxSmuClocks *out,
                                const char *sym)
{
    uint32_t before_traps;
    int rc;

    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC || !out) {
        return NAGI_PHX_ERR_INVALID;
    }
    memset(out, 0, sizeof(*out));
    rc = nagi_phx_require_irql(adapter, sym, NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }

    gfxoff_lock(adapter);
    if (!adapter->started || nagi_phx_hw_access_lost(adapter) || nagi_phx_forward_op_blocked(adapter)) {
        gfxoff_unlock(adapter);
        return NAGI_PHX_ERR_NOT_READY;
    }
    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        gfxoff_unlock(adapter);
        return rc;
    }

    before_traps = __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE);

    {
        uint32_t val = 0u;
        if (smu_cmn_send_smc_msg(&adapter->smu, SMU_MSG_GetGfxclkFrequency, &val) == 0 &&
            __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) == before_traps &&
            !__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            out->gfxclk_mhz = val;
            out->valid_mask |= NAGI_PHX_SMU_CLK_GFXCLK_VALID;
        }
    }

    if (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) == before_traps &&
        !__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        uint32_t val = 0u;
        if (smu_cmn_send_smc_msg(&adapter->smu, SMU_MSG_GetFclkFrequency, &val) == 0 &&
            __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) == before_traps &&
            !__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            out->fclk_mhz = val;
            out->valid_mask |= NAGI_PHX_SMU_CLK_FCLK_VALID;
        }
    }

    if (include_features &&
        __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) == before_traps &&
        !__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        uint32_t feat_lo = 0u;
        uint32_t feat_hi = 0u;
        if (smu_cmn_send_smc_msg_with_param(&adapter->smu, SMU_MSG_GetEnabledSmuFeatures, 0u, &feat_lo) == 0 &&
            __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) == before_traps &&
            !__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE) &&
            smu_cmn_send_smc_msg_with_param(&adapter->smu, SMU_MSG_GetEnabledSmuFeatures, 1u, &feat_hi) == 0 &&
            __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) == before_traps &&
            !__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            out->dpm_enabled_mask = ((uint64_t)feat_hi << 32) | (uint64_t)feat_lo;
            out->valid_mask |= NAGI_PHX_SMU_CLK_DPM_VALID;
        }
    }

    nagi_phx_scope_leave(adapter);
    gfxoff_unlock(adapter);

    if (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps ||
        __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        return nagi_phx_first_or_last_error(adapter);
    }
    return NAGI_PHX_OK;
}

int nagi_phx_smu_read_clocks(NagiPhxAdapter *adapter, NagiPhxSmuClocks *out)
{
    return smu_read_clocks_impl(adapter, true, out, "nagi_phx_smu_read_clocks");
}

int nagi_phx_smu_read_clocks_fast(NagiPhxAdapter *adapter, NagiPhxSmuClocks *out)
{
    return smu_read_clocks_impl(adapter, false, out, "nagi_phx_smu_read_clocks_fast");
}

_Static_assert(sizeof(DpmClocks_t) <= 4096u && (sizeof(DpmClocks_t) & 3u) == 0u,
               "SMU 13.0.4 DpmClocks_t must fit 4 KiB and be 4-byte aligned");
_Static_assert(sizeof(SmuMetrics_t) == 160u,
               "SMU 13.0.4 SmuMetrics_t must be exactly 160 bytes (40 dwords)");
_Static_assert(sizeof(NagiPhxSmuMetricsFull) == 160u,
               "NagiPhxSmuMetricsFull must be exactly 160 bytes (40 dwords)");

/* Read-only SMU 13.0.4 driver-table DMA transfer helper (PASSIVE_LEVEL, fail-soft):
 * allocates a single 4 KiB VRAM bounce BO lazily via NagiPhxHostOps (matching Linux
 * smu_v13_0_4_ppt.c:157-162), programs SetDriverDramAddrHigh/Low (0x0D/0x0E) once per
 * active start/reset epoch, issues TransferTableSmu2Dram (0x0F), invalidates HDP, and
 * copies dword-by-dword from UC VRAM into caller storage. Zero SMU write commands. */
static int smu_transfer_table_to_dram(NagiPhxAdapter *adapter,
                                      uint32_t table_id,
                                      void *dst,
                                      size_t dst_size,
                                      const char *sym)
{
    uint32_t before_traps;
    volatile uint32_t *dma_dw;
    uint32_t *out_dw;
    size_t dwords;
    size_t i;
    int rc;

    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC ||
        !dst || dst_size == 0u || dst_size > 4096u || (dst_size & 3u) != 0u) {
        return NAGI_PHX_ERR_INVALID;
    }
    memset(dst, 0, dst_size);
    rc = nagi_phx_require_irql(adapter, sym, NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }

    gfxoff_lock(adapter);
    if (!adapter->started || nagi_phx_hw_access_lost(adapter) || nagi_phx_forward_op_blocked(adapter)) {
        gfxoff_unlock(adapter);
        return NAGI_PHX_ERR_NOT_READY;
    }
    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        gfxoff_unlock(adapter);
        return rc;
    }

    before_traps = __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE);

    if (!adapter->smu_table_bo) {
        if (!adapter->ops.alloc_dma_bo) {
            rc = NAGI_PHX_ERR_NOTSUPP;
            goto out;
        }
        rc = amdgpu_bo_create_kernel(&adapter->adev,
                                     4096u,
                                     4096,
                                     AMDGPU_GEM_DOMAIN_VRAM,
                                     &adapter->smu_table_bo,
                                     &adapter->smu_table_mc_addr,
                                     &adapter->smu_table_cpu_va);
        if (rc != 0 || !adapter->smu_table_bo || !adapter->smu_table_cpu_va ||
            adapter->smu_table_mc_addr == 0ULL) {
            if (adapter->smu_table_bo) {
                amdgpu_bo_free_kernel(&adapter->smu_table_bo,
                                      &adapter->smu_table_mc_addr,
                                      &adapter->smu_table_cpu_va);
            }
            adapter->smu_table_addr_programmed = false;
            rc = (rc < 0) ? rc : NAGI_PHX_ERR_NOMEM;
            goto out;
        }
        adapter->smu_table_addr_programmed = false;
    }

    if (!adapter->smu_table_addr_programmed) {
        rc = smu_cmn_send_smc_msg_with_param(&adapter->smu,
                                             SMU_MSG_SetDriverDramAddrHigh,
                                             upper_32_bits(adapter->smu_table_mc_addr),
                                             NULL);
        if (rc != 0 ||
            __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps ||
            __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            goto out;
        }
        rc = smu_cmn_send_smc_msg_with_param(&adapter->smu,
                                             SMU_MSG_SetDriverDramAddrLow,
                                             lower_32_bits(adapter->smu_table_mc_addr),
                                             NULL);
        if (rc != 0 ||
            __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps ||
            __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            goto out;
        }
        adapter->smu_table_addr_programmed = true;
    }

    dma_dw = (volatile uint32_t *)adapter->smu_table_cpu_va;
    dwords = dst_size >> 2;
    for (i = 0u; i < dwords; i++) {
        dma_dw[i] = 0u;
    }
    amdgpu_hdp_flush(&adapter->adev, NULL);
    if (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps ||
        __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        goto out;
    }

    rc = smu_cmn_send_smc_msg_with_param(&adapter->smu,
                                         SMU_MSG_TransferTableSmu2Dram,
                                         table_id,
                                         NULL);
    if (rc != 0 ||
        __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps ||
        __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        goto out;
    }

    amdgpu_hdp_invalidate(&adapter->adev, NULL);
    out_dw = (uint32_t *)dst;
    for (i = 0u; i < dwords; i++) {
        out_dw[i] = dma_dw[i];
    }
    rc = NAGI_PHX_OK;

out:
    nagi_phx_scope_leave(adapter);
    gfxoff_unlock(adapter);

    if (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps ||
        __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        memset(dst, 0, dst_size);
        return nagi_phx_first_or_last_error(adapter);
    }
    if (rc != NAGI_PHX_OK) {
        memset(dst, 0, dst_size);
    }
    return rc;
}

_Static_assert(NUM_DF_PSTATE_LEVELS == 4u,
               "SMU 13.0.4 DfPstateTable expected 4 levels");
_Static_assert(NUM_DCFCLK_DPM_LEVELS == 8u &&
               NUM_DISPCLK_DPM_LEVELS == 8u &&
               NUM_DPPCLK_DPM_LEVELS == 8u &&
               NUM_SOCCLK_DPM_LEVELS == 8u &&
               NUM_SOC_VOLTAGE_LEVELS == 8u,
               "SMU 13.0.4 DPM clock/voltage tables expected 8 levels");

/* Format a slash-separated list of uint32_t DPM table entries into <= 95 chars (KMD %.110s width). */
static void log_dpm_u32_list(NagiPhxAdapter *adapter,
                             const char *label,
                             uint32_t reported_count,
                             const uint32_t *vals,
                             uint32_t count)
{
    char msg[96];
    size_t pos = 0u;
    int n;
    uint32_t i;

    n = snprintf(msg, sizeof(msg), "%s(%u):", label, (unsigned)reported_count);
    if (n > 0) {
        pos = ((size_t)n < sizeof(msg)) ? (size_t)n : (sizeof(msg) - 1u);
    }
    for (i = 0u; i < count && pos + 1u < sizeof(msg); i++) {
        n = snprintf(msg + pos, sizeof(msg) - pos,
                     (i == 0u) ? " %u" : "/%u",
                     (unsigned)vals[i]);
        if (n <= 0) {
            break;
        }
        if ((size_t)n >= sizeof(msg) - pos) {
            pos = sizeof(msg) - 1u;
            break;
        }
        pos += (size_t)n;
    }
    nagi_phx_log(adapter, 1u, msg);
}

int nagi_phx_smu_read_dpm_clocks(NagiPhxAdapter *adapter, NagiPhxSmuDpmClocks *out)
{
    DpmClocks_t raw;
    uint32_t n_df;
    uint32_t n_soc;
    uint32_t i;
    int rc;

    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC || !out) {
        return NAGI_PHX_ERR_INVALID;
    }
    memset(out, 0, sizeof(*out));
    rc = smu_transfer_table_to_dram(adapter,
                                    (uint32_t)TABLE_DPMCLOCKS,
                                    &raw,
                                    sizeof(raw),
                                    "nagi_phx_smu_read_dpm_clocks");
    if (rc != NAGI_PHX_OK) {
        return rc;
    }

    out->min_gfxclk_mhz = raw.MinGfxClk;
    out->max_gfxclk_mhz = raw.MaxGfxClk;
    n_df = (raw.NumDfPstatesEnabled <= NAGI_PHX_SMU_MAX_DF_PSTATES)
               ? (uint32_t)raw.NumDfPstatesEnabled
               : NAGI_PHX_SMU_MAX_DF_PSTATES;
    out->num_df_pstates = n_df;
    for (i = 0u; i < n_df; i++) {
        out->fclk_mhz[i] = raw.DfPstateTable[i].FClk;
        out->memclk_mhz[i] = raw.DfPstateTable[i].MemClk;
    }

    n_soc = (raw.NumSocClkLevelsEnabled <= NUM_SOCCLK_DPM_LEVELS)
                ? (uint32_t)raw.NumSocClkLevelsEnabled
                : (uint32_t)NUM_SOCCLK_DPM_LEVELS;
    out->num_socclk_levels = n_soc;
    for (i = 0u; i < n_soc; i++) {
        uint32_t f = raw.SocClocks[i];
        if (i == 0u || f < out->socclk_min_mhz) {
            out->socclk_min_mhz = f;
        }
        if (f > out->socclk_max_mhz) {
            out->socclk_max_mhz = f;
        }
    }

    /* Log DfPstateTable[0..3] (MemClk, Voltage, WckRatio) plus full 8-slot DcfClocks,
     * SocClocks, SocVoltage, DispClocks, and DppClocks once per boot epoch from the
     * already-transferred TABLE_DPMCLOCKS (smu13_driver_if_v13_0_4.h:104-141,
     * dcn314_clk_mgr.c:695-719,888-911), zero ABI change, every line <= 95 chars. */
    if (__atomic_exchange_n(&adapter->smu_dpm_clocks_logged, 1u, __ATOMIC_ACQ_REL) == 0u) {
        uint32_t df_mem[NUM_DF_PSTATE_LEVELS];
        uint32_t df_v[NUM_DF_PSTATE_LEVELS];
        uint32_t df_wck[NUM_DF_PSTATE_LEVELS];
        char msg[96];

        for (i = 0u; i < (uint32_t)NUM_DF_PSTATE_LEVELS; i++) {
            if (i < n_df) {
                df_mem[i] = raw.DfPstateTable[i].MemClk;
                df_v[i] = raw.DfPstateTable[i].Voltage;
                df_wck[i] = (uint32_t)raw.DfPstateTable[i].WckRatio;
            } else {
                df_mem[i] = 0u;
                df_v[i] = 0u;
                df_wck[i] = 0u;
            }
        }
        (void)snprintf(msg, sizeof(msg),
                       "df0..3: mem=%u/%u/%u/%u v=%u/%u/%u/%u wck=%u/%u/%u/%u",
                       (unsigned)df_mem[0], (unsigned)df_mem[1],
                       (unsigned)df_mem[2], (unsigned)df_mem[3],
                       (unsigned)df_v[0], (unsigned)df_v[1],
                       (unsigned)df_v[2], (unsigned)df_v[3],
                       (unsigned)df_wck[0], (unsigned)df_wck[1],
                       (unsigned)df_wck[2], (unsigned)df_wck[3]);
        nagi_phx_log(adapter, 1u, msg);
        log_dpm_u32_list(adapter, "dpm dcf", (uint32_t)raw.NumDcfClkLevelsEnabled,
                         raw.DcfClocks, (uint32_t)NUM_DCFCLK_DPM_LEVELS);
        log_dpm_u32_list(adapter, "dpm soc", (uint32_t)raw.NumSocClkLevelsEnabled,
                         raw.SocClocks, (uint32_t)NUM_SOCCLK_DPM_LEVELS);
        log_dpm_u32_list(adapter, "dpm socv", (uint32_t)NUM_SOC_VOLTAGE_LEVELS,
                         raw.SocVoltage, (uint32_t)NUM_SOC_VOLTAGE_LEVELS);
        log_dpm_u32_list(adapter, "dpm disp", (uint32_t)raw.NumDispClkLevelsEnabled,
                         raw.DispClocks, (uint32_t)NUM_DISPCLK_DPM_LEVELS);
        log_dpm_u32_list(adapter, "dpm dpp", (uint32_t)raw.NumDispClkLevelsEnabled,
                         raw.DppClocks, (uint32_t)NUM_DPPCLK_DPM_LEVELS);
    }
    return NAGI_PHX_OK;
}

#define NAGI_PHX_SMU_RAW_DUMP_PERIOD_NS 5000000000ULL

static void smu_fmt_hex8(char *dst, uint32_t v)
{
    static const char hex[] = "0123456789ABCDEF";
    uint32_t i;

    for (i = 0u; i < 8u; i++) {
        dst[7u - i] = hex[v & 0xFu];
        v >>= 4;
    }
}

/* Lab-only rate-limited 5-second raw 160-byte (40-dword) SmuMetrics_t hex dump via
 * nagi_phx_log (1 header + 5 lines x 8 LE32 dwords, <= 95 chars/line) so live hardware
 * runs record every unverified offset and unit directly from firmware DMA output. */
static void smu_log_raw_metrics_160(NagiPhxAdapter *adapter, const SmuMetrics_t *raw)
{
    uint32_t words[40];
    uint64_t now_ns;
    uint32_t seq;
    uint32_t line;
    char msg[96];

    if (!adapter->ops.monotonic_ns || !adapter->ops.log_msg) {
        return;
    }
    now_ns = adapter->ops.monotonic_ns(adapter->ops.ctx);
    if (adapter->smu_raw_dump_seq != 0u &&
        now_ns >= adapter->smu_raw_dump_last_ns &&
        (now_ns - adapter->smu_raw_dump_last_ns) < NAGI_PHX_SMU_RAW_DUMP_PERIOD_NS)
    {
        return;
    }
    adapter->smu_raw_dump_last_ns = now_ns;
    seq = ++adapter->smu_raw_dump_seq;

    memcpy(words, raw, sizeof(words));
    (void)snprintf(msg, sizeof(msg),
                   "smu raw160 #%u: cnt=0x%X gfx=%u sock=%u apu=%u throt=0x%X",
                   (unsigned)seq,
                   (unsigned)raw->MetricsCounter,
                   (unsigned)raw->GfxclkFrequency,
                   (unsigned)raw->CurrentSocketPower,
                   (unsigned)raw->ApuPower,
                   (unsigned)raw->ThrottlerStatus);
    nagi_phx_log(adapter, 1u, msg);
    for (line = 0u; line < 5u; line++) {
        uint32_t off = line * 32u;
        uint32_t idx = line * 8u;
        uint32_t j;
        size_t pos = 0u;

        msg[pos++] = 's';
        msg[pos++] = 'm';
        msg[pos++] = 'u';
        msg[pos++] = ' ';
        msg[pos++] = 'r';
        msg[pos++] = '+';
        msg[pos++] = (char)('0' + (off / 100u));
        msg[pos++] = (char)('0' + ((off / 10u) % 10u));
        msg[pos++] = (char)('0' + (off % 10u));
        msg[pos++] = ':';
        for (j = 0u; j < 8u; j++) {
            msg[pos++] = ' ';
            smu_fmt_hex8(msg + pos, words[idx + j]);
            pos += 8u;
        }
        msg[pos] = '\0';
        nagi_phx_log(adapter, 1u, msg);
    }
}

static void smu_copy_metrics_full(const SmuMetrics_t *raw, NagiPhxSmuMetricsFull *out)
{
    uint32_t i;

    out->gfxclk_mhz = raw->GfxclkFrequency;
    out->socclk_mhz = raw->SocclkFrequency;
    out->vclk_mhz = raw->VclkFrequency;
    out->dclk_mhz = raw->DclkFrequency;
    out->memclk_mhz = raw->MemclkFrequency;
    out->spare = raw->spare;
    out->gfx_activity_centi = raw->GfxActivity;
    out->uvd_activity_centi = raw->UvdActivity;
    for (i = 0u; i < 2u; i++) {
        out->voltage_mv[i] = raw->Voltage[i];
        out->current_ma[i] = raw->Current[i];
        out->power_mw[i] = raw->Power[i];
    }
    for (i = 0u; i < 8u; i++) {
        out->core_frequency_mhz[i] = raw->CoreFrequency[i];
        out->core_power_mw[i] = raw->CorePower[i];
        out->core_temperature_centi_c[i] = raw->CoreTemperature[i];
        out->avg_core_c0_residency[i] = raw->AverageCoreC0Residency[i];
    }
    out->l3_frequency_mhz = raw->L3Frequency;
    out->l3_temperature_centi_c = raw->L3Temperature;
    out->gfx_temp_centi_c = raw->GfxTemperature;
    out->soc_temp_centi_c = raw->SocTemperature;
    out->throttler_status = raw->ThrottlerStatus;
    out->current_socket_power_mw = raw->CurrentSocketPower;
    out->stapm_opn_limit_w = raw->StapmOpnLimit;
    out->stapm_current_limit_w = raw->StapmCurrentLimit;
    out->apu_power_mw = raw->ApuPower;
    out->dgpu_power_mw = raw->dGpuPower;
    out->vdd_tdc_value_ma = raw->VddTdcValue;
    out->soc_tdc_value_ma = raw->SocTdcValue;
    out->vdd_edc_value_ma = raw->VddEdcValue;
    out->soc_edc_value_ma = raw->SocEdcValue;
    out->infra_cpu_max_freq_mhz = raw->InfrastructureCpuMaxFreq;
    out->infra_gfx_max_freq_mhz = raw->InfrastructureGfxMaxFreq;
    out->skin_temp_centi_c = raw->SkinTemp;
    out->device_state = raw->DeviceState;
    out->cur_temp_centi_c = raw->CurTemp;
    out->filter_alpha_value = raw->FilterAlphaValue;
    out->avg_gfxclk_mhz = raw->AverageGfxclkFrequency;
    out->avg_fclk_mhz = raw->AverageFclkFrequency;
    out->avg_gfx_activity_centi = raw->AverageGfxActivity;
    out->avg_socclk_mhz = raw->AverageSocclkFrequency;
    out->avg_vclk_mhz = raw->AverageVclkFrequency;
    out->avg_vcn_activity_centi = raw->AverageVcnActivity;
    out->avg_dram_reads = raw->AverageDRAMReads;
    out->avg_dram_writes = raw->AverageDRAMWrites;
    out->avg_socket_power_mw = raw->AverageSocketPower;
    out->avg_core_power_mw = raw->AverageCorePower;
    out->metrics_counter = raw->MetricsCounter;
}

static int smu_read_metrics_impl(NagiPhxAdapter *adapter,
                                 NagiPhxSmuMetrics *out_basic,
                                 NagiPhxSmuMetricsFull *out_full,
                                 const char *sym)
{
    SmuMetrics_t raw;
    int rc;

    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC || (!out_basic && !out_full)) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (out_basic) {
        memset(out_basic, 0, sizeof(*out_basic));
    }
    if (out_full) {
        memset(out_full, 0, sizeof(*out_full));
    }
    rc = smu_transfer_table_to_dram(adapter,
                                    (uint32_t)TABLE_SMU_METRICS,
                                    &raw,
                                    sizeof(raw),
                                    sym);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }

    if (out_basic) {
        out_basic->gfxclk_mhz = raw.GfxclkFrequency;
        out_basic->avg_gfxclk_mhz = raw.AverageGfxclkFrequency;
        out_basic->avg_fclk_mhz = raw.AverageFclkFrequency;
        out_basic->socclk_mhz = raw.SocclkFrequency;
        out_basic->memclk_mhz = raw.MemclkFrequency;
        out_basic->gfx_activity_centi = raw.GfxActivity;
        out_basic->gfx_temp_centi_c = raw.GfxTemperature;
        out_basic->soc_temp_centi_c = raw.SocTemperature;
        out_basic->throttler_status = raw.ThrottlerStatus;
        out_basic->current_socket_power_mw = raw.CurrentSocketPower;
        out_basic->average_socket_power_mw = raw.AverageSocketPower;
        out_basic->stapm_opn_limit_w = raw.StapmOpnLimit;
        out_basic->stapm_current_limit_w = raw.StapmCurrentLimit;
        out_basic->infra_gfx_max_freq_mhz = raw.InfrastructureGfxMaxFreq;
        out_basic->infra_cpu_max_freq_mhz = raw.InfrastructureCpuMaxFreq;
        out_basic->skin_temp_centi_c = raw.SkinTemp;
        out_basic->apu_power_mw = raw.ApuPower;
        out_basic->metrics_counter = raw.MetricsCounter;
    }
    if (out_full) {
        smu_copy_metrics_full(&raw, out_full);
    }

    smu_log_raw_metrics_160(adapter, &raw);

    /* Log read-only Power[0..1] (VDDCR_VDD/VDDCR_SOC mW) and VCN clocks/activity on boot and
     * every 16th metrics transfer without altering NagiPhxSmuMetrics layout. */
    {
        uint32_t cnt = __atomic_fetch_add(&adapter->smu_metrics_log_count, 1u, __ATOMIC_RELAXED);
        if ((cnt & 0xFu) == 0u) {
            char msg[96];
            (void)snprintf(msg, sizeof(msg),
                           "smu metrics: pwr_vdd=%u pwr_soc=%u vclk=%u dclk=%u uvd=%u",
                           (unsigned)raw.Power[0],
                           (unsigned)raw.Power[1],
                           (unsigned)raw.VclkFrequency,
                           (unsigned)raw.DclkFrequency,
                           (unsigned)raw.UvdActivity);
            nagi_phx_log(adapter, 1u, msg);
        }
    }
    return NAGI_PHX_OK;
}

int nagi_phx_smu_read_metrics(NagiPhxAdapter *adapter, NagiPhxSmuMetrics *out)
{
    return smu_read_metrics_impl(adapter, out, NULL, "nagi_phx_smu_read_metrics");
}

int nagi_phx_smu_read_metrics_full(NagiPhxAdapter *adapter,
                                   NagiPhxSmuMetrics *out_basic,
                                   NagiPhxSmuMetricsFull *out_full)
{
    return smu_read_metrics_impl(adapter, out_basic, out_full, "nagi_phx_smu_read_metrics_full");
}

/* Unlock SMU 13.0.4 AUTO DPM frequency ranges (GFXCLK, FCLK, SOCCLK) using strictly
 * the hardware-reported min/max bounds read from TABLE_DPMCLOCKS, matching Linux v7.3
 * smu_v13_0_4_set_performance_level(AMD_DPM_FORCED_LEVEL_AUTO) via the imported MIT
 * smu_v13_0_4_message_map (PASSIVE_LEVEL, fail-soft per domain). */
static int smu_unlock_domain_range(NagiPhxAdapter *adapter,
                                   enum smu_message_type msg_min,
                                   enum smu_message_type msg_max,
                                   uint32_t min_mhz,
                                   uint32_t max_mhz,
                                   uint32_t before_traps,
                                   uint32_t *unlocked_mask,
                                   uint32_t domain_bit,
                                   int *first_error)
{
    int rc;

    if (min_mhz == 0u || max_mhz == 0u || max_mhz < min_mhz) {
        return NAGI_PHX_OK;
    }
    rc = smu_cmn_send_smc_msg_with_param(&adapter->smu, msg_min, min_mhz, NULL);
    if (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps ||
        __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        return nagi_phx_first_or_last_error(adapter);
    }
    if (rc != 0) {
        if (*first_error == 0) {
            *first_error = rc;
        }
        return NAGI_PHX_OK;
    }
    rc = smu_cmn_send_smc_msg_with_param(&adapter->smu, msg_max, max_mhz, NULL);
    if (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps ||
        __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        return nagi_phx_first_or_last_error(adapter);
    }
    if (rc != 0) {
        if (*first_error == 0) {
            *first_error = rc;
        }
        return NAGI_PHX_OK;
    }
    *unlocked_mask |= domain_bit;
    return NAGI_PHX_OK;
}

int nagi_phx_smu_unlock_auto_dpm(NagiPhxAdapter *adapter, NagiPhxSmuDpmUnlockResult *out)
{
    NagiPhxSmuDpmClocks dpm;
    NagiPhxSmuDpmUnlockResult res;
    uint32_t before_traps;
    uint32_t i;
    int rc;

    if (out) {
        memset(out, 0, sizeof(*out));
    }
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_require_irql(adapter, "nagi_phx_smu_unlock_auto_dpm", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }

    memset(&dpm, 0, sizeof(dpm));
    memset(&res, 0, sizeof(res));
    rc = nagi_phx_smu_read_dpm_clocks(adapter, &dpm);
    if (rc != NAGI_PHX_OK) {
        res.first_error = rc;
        if (out) {
            *out = res;
        }
        return rc;
    }

    if (dpm.min_gfxclk_mhz > 0u && dpm.max_gfxclk_mhz >= dpm.min_gfxclk_mhz) {
        res.gfxclk_min_mhz = dpm.min_gfxclk_mhz;
        res.gfxclk_max_mhz = dpm.max_gfxclk_mhz;
    }
    for (i = 0u; i < dpm.num_df_pstates && i < NAGI_PHX_SMU_MAX_DF_PSTATES; i++) {
        uint32_t f = dpm.fclk_mhz[i];
        if (f == 0u) {
            continue;
        }
        if (res.fclk_min_mhz == 0u || f < res.fclk_min_mhz) {
            res.fclk_min_mhz = f;
        }
        if (f > res.fclk_max_mhz) {
            res.fclk_max_mhz = f;
        }
    }
    if (dpm.socclk_min_mhz > 0u && dpm.socclk_max_mhz >= dpm.socclk_min_mhz) {
        res.socclk_min_mhz = dpm.socclk_min_mhz;
        res.socclk_max_mhz = dpm.socclk_max_mhz;
    }

    gfxoff_lock(adapter);
    if (!adapter->started || nagi_phx_hw_access_lost(adapter) || nagi_phx_forward_op_blocked(adapter)) {
        gfxoff_unlock(adapter);
        res.first_error = NAGI_PHX_ERR_NOT_READY;
        if (out) {
            *out = res;
        }
        return NAGI_PHX_ERR_NOT_READY;
    }
    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        gfxoff_unlock(adapter);
        res.first_error = rc;
        if (out) {
            *out = res;
        }
        return rc;
    }

    before_traps = __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE);

    /* Linux smu_v13_0_4_set_performance_level(AUTO) order: SCLK -> FCLK -> SOCCLK. */
    rc = smu_unlock_domain_range(adapter,
                                 SMU_MSG_SetHardMinGfxClk,
                                 SMU_MSG_SetSoftMaxGfxClk,
                                 res.gfxclk_min_mhz,
                                 res.gfxclk_max_mhz,
                                 before_traps,
                                 &res.unlocked_mask,
                                 NAGI_PHX_SMU_DPM_UNLOCK_GFXCLK,
                                 &res.first_error);
    if (rc == NAGI_PHX_OK) {
        rc = smu_unlock_domain_range(adapter,
                                     SMU_MSG_SetHardMinFclkByFreq,
                                     SMU_MSG_SetSoftMaxFclkByFreq,
                                     res.fclk_min_mhz,
                                     res.fclk_max_mhz,
                                     before_traps,
                                     &res.unlocked_mask,
                                     NAGI_PHX_SMU_DPM_UNLOCK_FCLK,
                                     &res.first_error);
    }
    if (rc == NAGI_PHX_OK) {
        rc = smu_unlock_domain_range(adapter,
                                     SMU_MSG_SetHardMinSocclkByFreq,
                                     SMU_MSG_SetSoftMaxSocclkByFreq,
                                     res.socclk_min_mhz,
                                     res.socclk_max_mhz,
                                     before_traps,
                                     &res.unlocked_mask,
                                     NAGI_PHX_SMU_DPM_UNLOCK_SOCCLK,
                                     &res.first_error);
    }

    nagi_phx_scope_leave(adapter);
    gfxoff_unlock(adapter);

    if (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps ||
        __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        rc = nagi_phx_first_or_last_error(adapter);
        res.first_error = rc;
        if (out) {
            *out = res;
        }
        return rc;
    }
    if (out) {
        *out = res;
    }
    if (res.unlocked_mask != 0u) {
        return NAGI_PHX_OK;
    }
    return (res.first_error != 0) ? res.first_error : NAGI_PHX_ERR_NOTSUPP;
}

/* Request or clear the FULLSCREEN3D SMU workload profile via the imported Linux v7.3
 * ppt_funcs->set_power_profile_mode hook (PASSIVE_LEVEL, strictly fail-soft).
 * SMU 13.0.4 (Phoenix APU) does not define set_power_profile_mode or SMU_MSG_SetWorkloadMask
 * in smu_v13_0_4_ppt.c and returns NAGI_PHX_ERR_NOTSUPP cleanly with zero MMIO. */
int nagi_phx_smu_set_workload_3d(NagiPhxAdapter *adapter, bool enable)
{
    uint32_t before_traps;
    uint32_t workload_mask;
    int rc;

    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_require_irql(adapter, "nagi_phx_smu_set_workload_3d", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }

    gfxoff_lock(adapter);
    if (!adapter->started || nagi_phx_hw_access_lost(adapter) || nagi_phx_forward_op_blocked(adapter)) {
        gfxoff_unlock(adapter);
        return NAGI_PHX_ERR_NOT_READY;
    }
    if (!adapter->smu.ppt_funcs || !adapter->smu.ppt_funcs->set_power_profile_mode) {
        gfxoff_unlock(adapter);
        return NAGI_PHX_ERR_NOTSUPP;
    }
    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        gfxoff_unlock(adapter);
        return rc;
    }

    before_traps = __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE);
    workload_mask = enable
                        ? (1u << PP_SMC_POWER_PROFILE_FULLSCREEN3D)
                        : (1u << PP_SMC_POWER_PROFILE_BOOTUP_DEFAULT);
    rc = adapter->smu.ppt_funcs->set_power_profile_mode(&adapter->smu, workload_mask, NULL, 0u);
    nagi_phx_scope_leave(adapter);
    gfxoff_unlock(adapter);

    if (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps ||
        __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        return nagi_phx_first_or_last_error(adapter);
    }
    return rc;
}
