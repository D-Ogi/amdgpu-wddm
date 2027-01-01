/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Bucket F: Out-of-Scope / Other-ASIC / SR-IOV / UserQ / RAS Fail-Closed Traps
 * and Closed Service Catalog (ADR 0021 line 72, ADR 0022).
 *
 * Every unreachable or out-of-scope symbol stops with its name and NEVER returns false success.
 * Pure Linux sysfs-registration hooks return 0 only when RAS/isolation flags are 0 (verified),
 * and trap if non-zero.
 */
#include "nagi_phx_internal.h"

/* ---- Other-ASIC constant tables (unreachable on Phoenix GC 11.0.1 / MMHUB 3.0.1) ---- */
const struct amdgpu_gfx_ras gfx_v11_0_3_ras = { 0 };
const struct amdgpu_gfxhub_funcs gfxhub_v11_5_0_funcs = { 0 };
const struct amdgpu_gfxhub_funcs gfxhub_v3_0_3_funcs = { 0 };
const struct amdgpu_mmhub_funcs mmhub_v3_0_funcs = { 0 };
const struct amdgpu_mmhub_funcs mmhub_v3_0_2_funcs = { 0 };
const struct amdgpu_mmhub_funcs mmhub_v3_3_funcs = { 0 };
const uint32_t umc_v8_10_channel_idx_tbl[4][4] = { { 0 } };
const uint32_t umc_v8_10_channel_idx_tbl_ext0[4][4] = { { 0 } };
const struct amdgpu_umc_ras umc_v8_10_ras = { 0 };
const struct amdgpu_userq_funcs userq_mes_funcs = { 0 };

/* ---- Hard fail-stop traps for out-of-scope / other-ASIC / SR-IOV / UserQ ---- */
void imu_v11_0_3_program_rlc_ram(struct amdgpu_device *adev)
{
    (void)nagi_phx_record_trap(nagi_phx_from_adev(adev), "imu_v11_0_3_program_rlc_ram", NAGI_PHX_ERR_NOTSUPP);
}

int xgpu_nv_mailbox_add_irq_id(struct amdgpu_device *adev)
{
    return nagi_phx_record_trap(nagi_phx_from_adev(adev), "xgpu_nv_mailbox_add_irq_id", NAGI_PHX_ERR_NOTSUPP);
}

int xgpu_nv_mailbox_get_irq(struct amdgpu_device *adev)
{
    return nagi_phx_record_trap(nagi_phx_from_adev(adev), "xgpu_nv_mailbox_get_irq", NAGI_PHX_ERR_NOTSUPP);
}

void xgpu_nv_mailbox_put_irq(struct amdgpu_device *adev)
{
    (void)nagi_phx_record_trap(nagi_phx_from_adev(adev), "xgpu_nv_mailbox_put_irq", NAGI_PHX_ERR_NOTSUPP);
}

void xgpu_nv_mailbox_set_irq_funcs(struct amdgpu_device *adev)
{
    (void)nagi_phx_record_trap(nagi_phx_from_adev(adev), "xgpu_nv_mailbox_set_irq_funcs", NAGI_PHX_ERR_NOTSUPP);
}

void amdgpu_virt_init_setting(struct amdgpu_device *adev)
{
    (void)nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_virt_init_setting", NAGI_PHX_ERR_NOTSUPP);
}

void amdgpu_virt_update_sriov_video_codec(struct amdgpu_device *adev,
                                          struct amdgpu_video_codec_info *encode,
                                          uint32_t encode_array_size,
                                          struct amdgpu_video_codec_info *decode,
                                          uint32_t decode_array_size)
{
    (void)encode;
    (void)encode_array_size;
    (void)decode;
    (void)decode_array_size;
    (void)nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_virt_update_sriov_video_codec", NAGI_PHX_ERR_NOTSUPP);
}

int amdgpu_gfx_kiq_init(struct amdgpu_device *adev, unsigned hpd_size, int xcc_id)
{
    (void)hpd_size;
    (void)xcc_id;
    return nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_gfx_kiq_init", NAGI_PHX_ERR_NOTSUPP);
}

void amdgpu_gfx_kiq_fini(struct amdgpu_device *adev, int xcc_id)
{
    (void)xcc_id;
    (void)nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_gfx_kiq_fini", NAGI_PHX_ERR_NOTSUPP);
}

int amdgpu_gfx_kiq_init_ring(struct amdgpu_device *adev, int xcc_id)
{
    (void)xcc_id;
    return nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_gfx_kiq_init_ring", NAGI_PHX_ERR_NOTSUPP);
}

void amdgpu_gfx_kiq_free_ring(struct amdgpu_ring *ring)
{
    NagiPhxAdapter *a = ring ? nagi_phx_from_adev(ring->adev) : NULL;
    (void)nagi_phx_record_trap(a, "amdgpu_gfx_kiq_free_ring", NAGI_PHX_ERR_NOTSUPP);
}

int amdgpu_dpm_baco_reset(struct amdgpu_device *adev)
{
    return nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_dpm_baco_reset", NAGI_PHX_ERR_NOTSUPP);
}

int amdgpu_dpm_is_baco_supported(struct amdgpu_device *adev)
{
    (void)adev;
    return 0; /* Phoenix APU uses Mode 2 reset, never BACO */
}

int amdgpu_device_mode1_reset(struct amdgpu_device *adev)
{
    return nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_device_mode1_reset", NAGI_PHX_ERR_NOTSUPP);
}

int amdgpu_device_resize_fb_bar(struct amdgpu_device *adev)
{
    return nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_device_resize_fb_bar", NAGI_PHX_ERR_NOTSUPP);
}

void amdgpu_device_halt(struct amdgpu_device *adev)
{
    (void)nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_device_halt", NAGI_PHX_ERR_TRAP);
}

void orderly_poweroff(bool force)
{
    (void)force;
    /* Reachable from smu_v13_0_irq_process() at DISPATCH_LEVEL: zero global-scope lookup. */
    (void)nagi_phx_record_trap(NULL, "orderly_poweroff", NAGI_PHX_ERR_TRAP);
}

void amdgpu_userq_process_fence_irq(struct amdgpu_device *adev, u32 doorbell_offset)
{
    /* M5 C13: non-trapping DPC stub (gfx_v11_0_eop_irq calls this on every CP EOP interrupt
     * when doorbell_offset != 0; never bugcheck in DPC!). */
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    (void)doorbell_offset;
    if (a) {
        (void)__atomic_add_fetch(&a->userq_eop_count, 1u, __ATOMIC_ACQ_REL);
    }
}

void amdgpu_userq_start_hang_detect_work(struct amdgpu_usermode_queue *queue)
{
    (void)queue;
    (void)nagi_phx_record_trap(nagi_phx_scope_current(), "amdgpu_userq_start_hang_detect_work", NAGI_PHX_ERR_NOTSUPP);
}

void *xa_load(struct xarray *xa, unsigned long index)
{
    (void)xa;
    (void)index;
    (void)nagi_phx_record_trap(nagi_phx_scope_current(), "xa_load", NAGI_PHX_ERR_NOTSUPP);
    return NULL;
}

/* ---- RAS, sysfs, cleaner shader, and profile hooks ---- */
int amdgpu_ras_is_supported(struct amdgpu_device *adev, unsigned int block)
{
    (void)adev;
    (void)block;
    return 0; /* Explicit false: RAS unsupported on consumer Phoenix APU */
}

bool amdgpu_ras_get_fed_status(struct amdgpu_device *adev)
{
    (void)adev;
    return false;
}

int amdgpu_umc_process_ecc_irq(struct amdgpu_device *adev, struct amdgpu_irq_src *source, struct amdgpu_iv_entry *entry)
{
    /* DISPATCH-safe non-trapping DF ECC IRQ handler (0 GC MMIO). */
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    (void)source;
    (void)entry;
    if (a) {
        (void)__atomic_add_fetch(&a->df_ecc_fault_count, 1u, __ATOMIC_ACQ_REL);
    }
    return 0;
}

int sysfs_emit_at(char *buf, int at, const char *fmt, ...)
{
    (void)buf;
    (void)at;
    (void)fmt;
    return nagi_phx_record_trap(nagi_phx_scope_current(), "sysfs_emit_at", NAGI_PHX_ERR_NOTSUPP);
}

/* Windows has no Linux sysfs: sysfs registration hooks are no-ops; RAS init hooks below trap if ras_enabled != 0. */
int amdgpu_gfx_sysfs_init(struct amdgpu_device *adev) { (void)adev; return 0; }
void amdgpu_gfx_sysfs_fini(struct amdgpu_device *adev) { (void)adev; }
int amdgpu_sdma_sysfs_reset_mask_init(struct amdgpu_device *adev) { (void)adev; return 0; }
void amdgpu_sdma_sysfs_reset_mask_fini(struct amdgpu_device *adev) { (void)adev; }

static int fail_if_ras_enabled(struct amdgpu_device *adev, const char *sym)
{
    if (adev && adev->ras_enabled != 0u) {
        return nagi_phx_record_trap(nagi_phx_from_adev(adev), sym, NAGI_PHX_ERR_NOTSUPP);
    }
    return 0;
}

int amdgpu_gfx_ras_sw_init(struct amdgpu_device *adev) { return fail_if_ras_enabled(adev, "amdgpu_gfx_ras_sw_init"); }
int amdgpu_gmc_ras_sw_init(struct amdgpu_device *adev) { return fail_if_ras_enabled(adev, "amdgpu_gmc_ras_sw_init"); }
int amdgpu_sdma_ras_sw_init(struct amdgpu_device *adev) { return fail_if_ras_enabled(adev, "amdgpu_sdma_ras_sw_init"); }
int amdgpu_ras_block_late_init(struct amdgpu_device *adev, struct ras_common_if *ras_block)
{
    (void)ras_block;
    return fail_if_ras_enabled(adev, "amdgpu_ras_block_late_init");
}

/* Cleaner shader lifecycle promoted to svc/nagi_phx_svc_gfx_mes_sdma.c. */

void amdgpu_gfx_enforce_isolation_ring_begin_use(struct amdgpu_ring *ring) { (void)ring; }
void amdgpu_gfx_enforce_isolation_ring_end_use(struct amdgpu_ring *ring) { (void)ring; }
void amdgpu_gfx_profile_idle_work_handler(struct work_struct *work) { (void)work; }
void amdgpu_gfx_profile_ring_begin_use(struct amdgpu_ring *ring) { (void)ring; }
void amdgpu_gfx_profile_ring_end_use(struct amdgpu_ring *ring) { (void)ring; }

/* ---- Public negative-test trap entry (exercises real Bucket F trap discipline) ---- */
int nagi_phx_check_unimplemented_trap(NagiPhxAdapter *adapter, const char *symbol_name)
{
    int rc;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    nagi_phx_clear_trap_state(adapter);
    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    if (!symbol_name || nagi_phx_strcmp(symbol_name, "amdgpu_device_mode1_reset") == 0) {
        rc = amdgpu_device_mode1_reset(&adapter->adev);
    } else if (nagi_phx_strcmp(symbol_name, "imu_v11_0_3_program_rlc_ram") == 0) {
        imu_v11_0_3_program_rlc_ram(&adapter->adev);
        rc = adapter->last_error;
    } else if (nagi_phx_strcmp(symbol_name, "xgpu_nv_mailbox_get_irq") == 0) {
        rc = xgpu_nv_mailbox_get_irq(&adapter->adev);
    } else if (nagi_phx_strcmp(symbol_name, "amdgpu_gfx_kiq_init") == 0) {
        rc = amdgpu_gfx_kiq_init(&adapter->adev, 0u, 0);
    } else if (nagi_phx_strcmp(symbol_name, "xa_load") == 0) {
        (void)xa_load(NULL, 0UL);
        rc = adapter->last_error;
    } else if (nagi_phx_strcmp(symbol_name, "nbio_sdma_doorbell_range") == 0) {
        /* Real unmodified AMD call into pciep trap when host pciep callbacks are NULL. */
        adapter->adev.nbio.funcs->sdma_doorbell_range(&adapter->adev, 0, true, 0x100, 0x20);
        rc = adapter->trapped ? adapter->last_error : NAGI_PHX_OK;
    } else if (nagi_phx_strcmp(symbol_name, "amdgpu_mm_wdoorbell64_oob") == 0) {
        /* Boundary test: last dword in BAR2 fits 32-bit write, but 64-bit write overflows BAR2. */
        uint32_t last_dword = (uint32_t)(adapter->inv.bar2_doorbell_len / 4u - 1u);
        amdgpu_mm_wdoorbell64(&adapter->adev, last_dword, 0x1122334455667788ULL);
        rc = adapter->trapped ? adapter->last_error : NAGI_PHX_OK;
    } else if (nagi_phx_strcmp(symbol_name, "amdgpu_dpm_mode2_reset") == 0) {
        rc = amdgpu_dpm_mode2_reset(&adapter->adev);
    } else if (nagi_phx_strcmp(symbol_name, "amdgpu_dpm_set_gfx_power_up_by_imu") == 0) {
        rc = amdgpu_dpm_set_gfx_power_up_by_imu(&adapter->adev);
    } else if (nagi_phx_strcmp(symbol_name, "amdgpu_gfx_off_ctrl_disable") == 0) {
        amdgpu_gfx_off_ctrl(&adapter->adev, false);
        rc = adapter->trapped ? adapter->last_error : NAGI_PHX_OK;
    } else if (nagi_phx_strcmp(symbol_name, "amdgpu_irq_get_lost_access") == 0) {
        struct amdgpu_irq_src dummy_src;
        memset(&dummy_src, 0, sizeof(dummy_src));
        rc = amdgpu_irq_get(&adapter->adev, &dummy_src, 0u);
    } else if (nagi_phx_strcmp(symbol_name, "amdgpu_irq_put_lost_access") == 0) {
        struct amdgpu_irq_src dummy_src;
        memset(&dummy_src, 0, sizeof(dummy_src));
        rc = amdgpu_irq_put(&adapter->adev, &dummy_src, 0u);
    } else if (nagi_phx_strcmp(symbol_name, "schedule_deferred_work_for_stop_drain") == 0) {
        /* Uses adapter->adev.gfx.gfx_off_delay_work (adapter-owned lifetime, zero stack UAF) so host
         * tests can verify order_stop/order_d3/order_hibernate drain pending workitems cleanly. */
        adapter->adev.gfx.gfx_off_delay_work.work.func = NULL;
        rc = schedule_work(&adapter->adev.gfx.gfx_off_delay_work.work) ? NAGI_PHX_OK : NAGI_PHX_ERR_NOMEM;
    } else if (nagi_phx_strcmp(symbol_name, "dirql_preempt_spinlock_scope_check") == 0) {
        /* Acquires spin_lock (spinlock_depth=1), elevates simulated IRQL to DIRQL via hook,
         * and proves nagi_phx_scope_current() returns NULL under DIRQL ISR preemption! */
        NagiPhxAdapter *seen_at_dispatch;
        NagiPhxAdapter *seen_at_dirql;
        uint32_t saved_lock_word = adapter->adev.gmc.invalidate_lock.lock_word;
        spin_lock(&adapter->adev.gmc.invalidate_lock);
        seen_at_dispatch = nagi_phx_scope_current();
        /* Temporarily raise IRQL to DIRQL via irq_safe lock on a scratch local lock word. */
        {
            uint32_t scratch_lw = 0u;
            uint64_t irq_tok = adapter->ops.lock_acquire(adapter->ops.ctx, &scratch_lw, true);
            seen_at_dirql = nagi_phx_scope_current();
            adapter->ops.lock_release(adapter->ops.ctx, &scratch_lw, irq_tok, true);
        }
        spin_unlock(&adapter->adev.gmc.invalidate_lock);
        (void)saved_lock_word;
        rc = (seen_at_dispatch == adapter && seen_at_dirql == NULL) ? NAGI_PHX_OK : NAGI_PHX_ERR_TRAP;
    } else if (nagi_phx_strcmp(symbol_name, "tlb_dirql_contended_lock_check") == 0) {
        /* Pre-holds invalidate_lock.lock_word = 1, elevates to DIRQL, and proves
         * nagi_phx_addr_flush_gpu_tlb() returns BUSY immediately with zero MMIO. */
        uint32_t scratch_lw = 0u;
        uint64_t irq_tok;
        __atomic_store_n(&adapter->adev.gmc.invalidate_lock.lock_word, 1u, __ATOMIC_RELEASE);
        irq_tok = adapter->ops.lock_acquire(adapter->ops.ctx, &scratch_lw, true);
        rc = nagi_phx_addr_flush_gpu_tlb(adapter, 3u, NAGI_PHX_HUB_MM0, 4u);
        adapter->ops.lock_release(adapter->ops.ctx, &scratch_lw, irq_tok, true);
        __atomic_store_n(&adapter->adev.gmc.invalidate_lock.lock_word, 0u, __ATOMIC_RELEASE);
    } else if (nagi_phx_strcmp(symbol_name, "spin_unlock_unowned_dispatch_check") == 0) {
        /* Raises IRQL to DISPATCH via scratch lock (spinlock_depth remains 0) and proves
         * spin_unlock() traps NAGI_PHX_ERR_IRQL without clearing invalidate_lock.lock_word
         * or dropping IRQL. */
        uint32_t scratch_lw = 0u;
        uint64_t disp_tok;
        uint32_t lw_after;
        uint32_t irql_after;
        __atomic_store_n(&adapter->adev.gmc.invalidate_lock.lock_word, 1u, __ATOMIC_RELEASE);
        disp_tok = adapter->ops.lock_acquire(adapter->ops.ctx, &scratch_lw, false);
        spin_unlock(&adapter->adev.gmc.invalidate_lock);
        lw_after = __atomic_load_n(&adapter->adev.gmc.invalidate_lock.lock_word, __ATOMIC_ACQUIRE);
        irql_after = nagi_phx_current_irql(adapter);
        adapter->ops.lock_release(adapter->ops.ctx, &scratch_lw, disp_tok, false);
        __atomic_store_n(&adapter->adev.gmc.invalidate_lock.lock_word, 0u, __ATOMIC_RELEASE);
        rc = (adapter->trapped && adapter->last_error == NAGI_PHX_ERR_IRQL &&
              lw_after == 1u && irql_after == NAGI_PHX_IRQL_DISPATCH)
                 ? NAGI_PHX_ERR_IRQL
                 : NAGI_PHX_OK;
    } else if (nagi_phx_strcmp(symbol_name, "m4_multi_ib_quarantine_check") == 0) {
        /* Exercises multi-IB (num_ibs = 2) unhalted timeout -> BOTH IBs, fence, ring BO, and WB quarantined! */
        struct amdgpu_ip_block blk;
        struct amdgpu_ring *ring = &adapter->adev.sdma.instance[0].ring;
        struct amdgpu_ib ibs[2];
        struct dma_fence *f = NULL;
        memset(&blk, 0, sizeof(blk));
        blk.adev = &adapter->adev;
        memset(ibs, 0, sizeof(ibs));
        rc = sdma_v6_0_ip_funcs.early_init(&blk);
        if (rc == 0) rc = sdma_v6_0_ip_funcs.sw_init(&blk);
        if (rc == 0) rc = amdgpu_ib_get(&adapter->adev, NULL, 256u, AMDGPU_IB_POOL_DIRECT, &ibs[0]);
        if (rc == 0) rc = amdgpu_ib_get(&adapter->adev, NULL, 256u, AMDGPU_IB_POOL_DIRECT, &ibs[1]);
        if (rc == 0) {
            ibs[0].length_dw = 4u;
            ibs[1].length_dw = 4u;
            rc = amdgpu_ib_schedule(ring, 2u, ibs, NULL, &f);
        }
        if (rc == 0) {
            long wrc = dma_fence_wait_timeout(f, false, 2L);
            rc = (wrc == 0L) ? NAGI_PHX_ERR_TIMEOUT : NAGI_PHX_OK;
            amdgpu_ib_free(&ibs[0], NULL);
            amdgpu_ib_free(&ibs[1], NULL);
            dma_fence_put(f);
            (void)sdma_v6_0_ip_funcs.sw_fini(&blk);
        }
    } else if (nagi_phx_strcmp(symbol_name, "m4_fence_null_reclaim_check") == 0) {
        /* Submits 40 fire-and-forget (f == NULL) jobs (> 32 fence slots) and proves reclamation! */
        struct amdgpu_ip_block blk;
        struct amdgpu_ring *ring = &adapter->adev.sdma.instance[0].ring;
        struct amdgpu_ib ib;
        memset(&blk, 0, sizeof(blk));
        blk.adev = &adapter->adev;
        memset(&ib, 0, sizeof(ib));
        rc = sdma_v6_0_ip_funcs.early_init(&blk);
        if (rc == 0) rc = sdma_v6_0_ip_funcs.sw_init(&blk);
        for (uint32_t k = 0u; rc == 0 && k < 40u; k++) {
            rc = amdgpu_ib_get(&adapter->adev, NULL, 256u, AMDGPU_IB_POOL_DIRECT, &ib);
            if (rc != 0) break;
            ib.length_dw = 4u;
            rc = amdgpu_ib_schedule(ring, 1u, &ib, NULL, NULL);
            if (rc != 0) { amdgpu_ib_free(&ib, NULL); break; }
            __atomic_store_n(ring->fence_drv.cpu_addr, ring->fence_drv.sync_seq, __ATOMIC_RELEASE);
            (void)amdgpu_fence_process(ring);
            amdgpu_ib_free(&ib, NULL);
        }
        (void)sdma_v6_0_ip_funcs.sw_fini(&blk);
    } else if (nagi_phx_strcmp(symbol_name, "m4_fence_null_timeout_check") == 0) {
        /* Submits a fire-and-forget (f == NULL) IB without completion -> unhalted amdgpu_ib_free MUST
         * quarantine IB BO, fence slot, ring BO, and all active WB slots with zero DMA frees! */
        struct amdgpu_ip_block blk;
        struct amdgpu_ring *ring = &adapter->adev.sdma.instance[0].ring;
        struct amdgpu_ib ib;
        memset(&blk, 0, sizeof(blk));
        blk.adev = &adapter->adev;
        memset(&ib, 0, sizeof(ib));
        rc = sdma_v6_0_ip_funcs.early_init(&blk);
        if (rc == 0) rc = sdma_v6_0_ip_funcs.sw_init(&blk);
        if (rc == 0) rc = amdgpu_ib_get(&adapter->adev, NULL, 256u, AMDGPU_IB_POOL_DIRECT, &ib);
        if (rc == 0) {
            ib.length_dw = 4u;
            rc = amdgpu_ib_schedule(ring, 1u, &ib, NULL, NULL);
            amdgpu_ib_free(&ib, NULL);
            (void)sdma_v6_0_ip_funcs.sw_fini(&blk);
            if (rc == 0) {
                rc = NAGI_PHX_ERR_TIMEOUT;
            }
        }
    } else if (nagi_phx_strcmp(symbol_name, "m4_indirect_rreg64_fault_check") == 0) {
        (void)amdgpu_device_indirect_rreg64(&adapter->adev, 0x100u);
        rc = __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)
                 ? nagi_phx_first_or_last_error(adapter)
                 : NAGI_PHX_OK;
    } else if (nagi_phx_strcmp(symbol_name, "m4_cp_rs64_stack_check") == 0) {
        if (adapter->adev.gfx.pfp_fw) {
            amdgpu_ucode_release(&adapter->adev.gfx.pfp_fw);
        }
        amdgpu_gfx_cp_init_microcode(&adapter->adev, AMDGPU_UCODE_ID_CP_RS64_PFP_P0_STACK);
        rc = __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)
                 ? nagi_phx_first_or_last_error(adapter)
                 : NAGI_PHX_OK;
    } else if (nagi_phx_strcmp(symbol_name, "m4_cp_v1_mec1_jt_check") == 0) {
        if (adapter->adev.gfx.mec_fw) {
            amdgpu_ucode_release(&adapter->adev.gfx.mec_fw);
        }
        amdgpu_gfx_cp_init_microcode(&adapter->adev, AMDGPU_UCODE_ID_CP_MEC1_JT);
        rc = __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)
                 ? nagi_phx_first_or_last_error(adapter)
                 : NAGI_PHX_OK;
    } else {
        rc = nagi_phx_record_trap(adapter, symbol_name, NAGI_PHX_ERR_NOTSUPP);
    }
    nagi_phx_scope_leave(adapter);
    return rc;
}

/* probe wrapper: observes public nagi_phx_queue_read_fence() DURING emit_fence
 * (before commit) and optionally injects a pre-commit trap to prove zero 1->2->1 flicker! */
static void c346_probe_emit_fence(struct amdgpu_ring *ring, u64 addr, u64 seq, unsigned flags)
{
    NagiPhxAdapter *a = (ring && ring->adev) ? nagi_phx_from_adev(ring->adev) : NULL;
    if (a) {
        uint32_t comp = 0u, sub = 0u;
        (void)nagi_phx_queue_read_fence(a, a->c346_queue_type, &comp, &sub);
        a->c346_seen_seq = sub;
        a->c346_called = true;
        if (a->c346_orig_emit_fence) {
            a->c346_orig_emit_fence(ring, addr, seq, flags);
        }
        if (a->c346_inject_trap) {
            (void)nagi_phx_record_trap(a, "c346_emit_fence_precommit_fault", NAGI_PHX_ERR_IO);
        }
    }
}

static u64 c352_mock_get_rptr(struct amdgpu_ring *ring)
{
    return ring ? (u64)ring->rptr_offs : 0ULL;
}

/* Public M5 runtime verification hook for internal promoted services (host tests only). */
int nagi_phx_check_m5_runtime(NagiPhxAdapter *adapter,
                              const char *case_name,
                              uint32_t arg0,
                              uint32_t arg1,
                              uint32_t *out_val)
{
    int rc = NAGI_PHX_OK;
    if (out_val) {
        *out_val = 0u;
    }
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC || !case_name) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (nagi_phx_strcmp(case_name, "dpc_non_trapping_stubs") == 0) {
        /* C13 &: callable at DISPATCH_LEVEL, 0 traps, counters incremented. */
        uint32_t before = __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE);
        int r_retry;
        amdgpu_userq_process_fence_irq(&adapter->adev, arg0 ? arg0 : 0x100u);
        r_retry = amdgpu_gmc_handle_retry_fault(&adapter->adev, NULL, 0x1000ULL, 0u, 0u, false);
        amdgpu_gfx_handle_priv_fault(&adapter->adev, NULL, 0u, 0u, 0u);
        if (out_val) {
            *out_val = adapter->userq_eop_count + adapter->retry_fault_count + adapter->priv_fault_count;
        }
        return (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) == before && r_retry == 0)
                   ? NAGI_PHX_OK
                   : NAGI_PHX_ERR_TRAP;
    }
    rc = nagi_phx_require_irql(adapter, "nagi_phx_check_m5_runtime", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    if (nagi_phx_strcmp(case_name, "snprintf_long") == 0) {
        char buf[64];
        int n = snprintf(buf, sizeof(buf), "amdgpu/gc_11_0_1_mes_%u_%s.bin", arg0, "extended");
        if (out_val) {
            *out_val = (uint32_t)n;
        }
        rc = (n > 16 && nagi_phx_strlen(buf) == (size_t)n) ? NAGI_PHX_OK : NAGI_PHX_ERR_IO;
    } else if (nagi_phx_strcmp(case_name, "ring_backpressure") == 0) {
        /* Fill SDMA ring without advancing rptr -> must return -ENOSPC. */
        struct amdgpu_ring *ring = &adapter->adev.sdma.instance[0].ring;
        uint32_t commits = 0u;
        if (!ring->ring) {
            rc = NAGI_PHX_ERR_NOT_READY;
        } else {
            for (uint32_t i = 0u; i < 64u; i++) {
                rc = amdgpu_ring_alloc(ring, 128u);
                if (rc != 0) {
                    break;
                }
                amdgpu_ring_insert_nop(ring, 128u);
                amdgpu_ring_commit(ring);
                commits++;
            }
            if (out_val) {
                *out_val = commits;
            }
            rc = (rc == -ENOSPC) ? NAGI_PHX_ERR_NOSPC : (rc == 0 ? NAGI_PHX_ERR_IO : rc);
        }
    } else if (nagi_phx_strcmp(case_name, "mes_poll_over_50us") == 0) {
        /* Verify amdgpu_fence_wait_polling > 50 us at PASSIVE_LEVEL does NOT trap IRQL! */
        struct amdgpu_ring *ring = &adapter->adev.mes.ring[0];
        uint32_t before = __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE);
        if (!ring->fence_drv.cpu_addr) {
            rc = NAGI_PHX_ERR_NOT_READY;
        } else {
            uint32_t target = arg0 ? arg0 : 99u;
            signed long w = amdgpu_fence_wait_polling(ring, target, (signed long)(arg1 ? arg1 : 3000u));
            if (out_val) {
                *out_val = (uint32_t)(w > 0L ? w : 0L);
            }
            if (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before) {
                rc = nagi_phx_first_or_last_error(adapter);
            } else {
                rc = (w > 0L) ? NAGI_PHX_OK : NAGI_PHX_ERR_TIMEOUT;
            }
        }
    } else if (nagi_phx_strcmp(case_name, "mes_timeout_wb_quarantine") == 0) {
        /* Invoke MES submit with unresponsive firmware -> WB status slot quarantined & never reused! */
        uint64_t before_q = adapter->wb_quarantined_mask;
        uint32_t slot_after = 0u;
        int mrc;
        if (!adapter->adev.mes.funcs || !adapter->adev.mes.funcs->misc_op) {
            rc = NAGI_PHX_ERR_NOT_READY;
        } else {
            mrc = nagi_phx_mes_reg_write_reg_wait(&adapter->adev, 0x10u, 0x10u, 1u, 1u, 0u);
            if (amdgpu_wb_get(&adapter->adev, &slot_after) == 0) {
                bool collided = ((adapter->wb_quarantined_mask & (1ULL << (slot_after >> 3))) != 0ULL);
                amdgpu_wb_free(&adapter->adev, slot_after);
                if (out_val) {
                    *out_val = adapter->mes_timeout_quarantines;
                }
                rc = (mrc != 0 && adapter->wb_quarantined_mask != before_q && !collided)
                         ? NAGI_PHX_OK
                         : NAGI_PHX_ERR_IO;
            } else {
                rc = NAGI_PHX_ERR_NOMEM;
            }
        }
    } else if (nagi_phx_strcmp(case_name, "cleaner_shader_bo") == 0) {
        /* Verify cleaner shader BO allocated and bytes copied. */
        if (adapter->adev.gfx.cleaner_shader_obj && adapter->adev.gfx.cleaner_shader_cpu_ptr &&
            adapter->adev.gfx.cleaner_shader_gpu_addr != 0ULL) {
            if (out_val) {
                *out_val = ((const uint32_t *)adapter->adev.gfx.cleaner_shader_cpu_ptr)[0];
            }
            rc = NAGI_PHX_OK;
        } else {
            rc = NAGI_PHX_ERR_NOT_READY;
        }
    } else if (nagi_phx_strcmp(case_name, "inspect_gfx_ring_dwords") == 0) {
        /* Inspect GFX ring buffer dwords at offset arg0 (masked to buf_mask) for M5 C12 verification. */
        struct amdgpu_ring *ring = &adapter->adev.gfx.gfx_ring[0];
        if (!ring->ring || ring->ring_size < 4u) {
            rc = NAGI_PHX_ERR_INVALID;
        } else {
            if (out_val) {
                *out_val = ring->ring[arg0 & ring->buf_mask];
            }
            rc = NAGI_PHX_OK;
        }
    } else if (nagi_phx_strcmp(case_name, "get_gfx_ring_wptr") == 0) {
        struct amdgpu_ring *ring = &adapter->adev.gfx.gfx_ring[0];
        if (out_val) {
            *out_val = (uint32_t)ring->wptr;
        }
        rc = ring->ring ? NAGI_PHX_OK : NAGI_PHX_ERR_NOT_READY;
    } else if (nagi_phx_strcmp(case_name, "mes_bad_bar2_refused") == 0) {
        /* Negative control: db_start_dw_offset <= max_assignment MUST fail amdgpu_mes_init. */
        uint32_t saved = adapter->adev.mes.db_start_dw_offset;
        adapter->adev.mes.db_start_dw_offset = adapter->adev.doorbell_index.max_assignment;
        rc = amdgpu_mes_init(&adapter->adev);
        adapter->adev.mes.db_start_dw_offset = saved;
    } else if (nagi_phx_strcmp(case_name, "inject_ih_iv") == 0) {
        /* Inject a 32-byte IV entry (client_id=arg0, src_id=arg1) into ih ring and advance wptr. */
        struct amdgpu_ih_ring *ih = &adapter->adev.irq.ih;
        if (!ih->ring || !ih->wptr_cpu || ih->ptr_mask < 31u) {
            rc = NAGI_PHX_ERR_NOT_READY;
        } else {
            uint32_t w = *ih->wptr_cpu & ih->ptr_mask;
            uint32_t idx = w / 4u;
            uint64_t ts = (adapter->ih_test_ts_next >= 0x1000ULL) ? (adapter->ih_test_ts_next + 0x100ULL) : 0x1000ULL;
            if (adapter->has_last_ih_ts && ts <= adapter->last_ih_ts) {
                ts = adapter->last_ih_ts + 0x100ULL;
            }
            adapter->ih_test_ts_next = ts;
            ih->ring[idx + 0u] = (arg0 & 0xFFu) | ((arg1 & 0xFFu) << 8);
            ih->ring[idx + 1u] = (uint32_t)(ts & 0xFFFFFFFFULL);
            ih->ring[idx + 2u] = (uint32_t)((ts >> 32) & 0xFFFFULL);
            ih->ring[idx + 3u] = 0u;
            ih->ring[idx + 4u] = 0u;
            ih->ring[idx + 5u] = 0u;
            ih->ring[idx + 6u] = 0u;
            ih->ring[idx + 7u] = 0u;
            __atomic_store_n(ih->wptr_cpu, (w + 32u) & ih->ptr_mask, __ATOMIC_RELEASE);
            if (out_val) {
                *out_val = (w + 32u) & ih->ptr_mask;
            }
            rc = NAGI_PHX_OK;
        }
    } else if (nagi_phx_strcmp(case_name, "signal_queue_fence") == 0) {
        struct amdgpu_ring *ring = (arg0 == NAGI_PHX_QUEUE_GFX) ? &adapter->adev.gfx.gfx_ring[0] :
                                   (arg0 == NAGI_PHX_QUEUE_COMPUTE) ? &adapter->adev.gfx.compute_ring[0] :
                                   &adapter->adev.sdma.instance[0].ring;
        if (!ring->fence_drv.cpu_addr) {
            rc = NAGI_PHX_ERR_NOT_READY;
        } else {
            __atomic_store_n(ring->fence_drv.cpu_addr, arg1, __ATOMIC_RELEASE);
            rc = NAGI_PHX_OK;
        }
    } else if (nagi_phx_strcmp(case_name, "check_ip_block_mes") == 0) {
        struct amdgpu_ip_block *blk = amdgpu_device_ip_get_ip_block(&adapter->adev, AMD_IP_BLOCK_TYPE_MES);
        if (out_val) {
            *out_val = (uint32_t)adapter->adev.num_ip_blocks;
        }
        rc = (blk && blk->version && blk->version->type == AMD_IP_BLOCK_TYPE_MES &&
              adapter->adev.enable_mes_kiq == adapter->inv.enable_mes &&
              !adapter->adev.enable_uni_mes)
                 ? NAGI_PHX_OK
                 : NAGI_PHX_ERR_IO;
    } else if (nagi_phx_strcmp(case_name, "check_doorbell_geom") == 0) {
        if (out_val) {
            *out_val = adapter->adev.mes.db_start_dw_offset;
        }
        rc = (adapter->adev.doorbell.base == adapter->inv.bar2_doorbell_start &&
              adapter->adev.doorbell.size == (size_t)adapter->inv.bar2_doorbell_len &&
              adapter->adev.mes.db_start_dw_offset > adapter->adev.doorbell_index.max_assignment &&
              ((uint64_t)adapter->adev.mes.db_start_dw_offset * 4ULL) < adapter->inv.bar2_doorbell_len)
                 ? NAGI_PHX_OK
                 : NAGI_PHX_ERR_IO;
    } else if (nagi_phx_strcmp(case_name, "check_active_bo_wb_leaks") == 0) {
        uint32_t bos = 0u;
        uint32_t rings = 0u;
        for (uint32_t i = 0u; i < NAGI_PHX_MAX_TRACKED_BOS; i++) {
            if (adapter->bos[i].in_use) {
                bos++;
            }
        }
        for (uint32_t i = 0u; i < AMDGPU_MAX_RINGS; i++) {
            if (adapter->adev.rings[i] != NULL) {
                rings++;
            }
        }
        if (out_val) {
            *out_val = bos + (uint32_t)hweight64(adapter->wb_used_mask) + adapter->active_allocs +
                       rings + adapter->adev.num_rings;
        }
        rc = (bos == 0u && adapter->wb_used_mask == 0ULL && adapter->active_allocs == 0u &&
              rings == 0u && adapter->adev.num_rings == 0u)
                 ? NAGI_PHX_OK
                 : NAGI_PHX_ERR_BUSY;
    } else if (nagi_phx_strcmp(case_name, "check_mes_sw_clean") == 0) {
        uint32_t dirty = 0u;
        for (size_t i = 0u; i < ARRAY_SIZE(adapter->adev.mes.eop_gpu_obj); i++) {
            if (adapter->adev.mes.eop_gpu_obj[i] != NULL) {
                dirty++;
            }
        }
        for (size_t i = 0u; i < ARRAY_SIZE(adapter->adev.mes.mqd_backup); i++) {
            if (adapter->adev.mes.mqd_backup[i] != NULL) {
                dirty++;
            }
        }
        for (size_t i = 0u; i < ARRAY_SIZE(adapter->adev.mes.resource_1); i++) {
            if (adapter->adev.mes.resource_1[i] != NULL) {
                dirty++;
            }
        }
        if (adapter->adev.mes.ring[0].mqd_obj != NULL ||
            adapter->adev.mes.ring[0].ring_obj != NULL ||
            adapter->adev.mes.ring[0].adev != NULL) {
            dirty++;
        }
        if (adapter->adev.gfx.kiq[0].ring.mqd_obj != NULL ||
            adapter->adev.gfx.kiq[0].ring.ring_obj != NULL ||
            adapter->adev.gfx.kiq[0].ring.adev != NULL) {
            dirty++;
        }
        if (out_val) {
            *out_val = dirty;
        }
        rc = (dirty == 0u) ? NAGI_PHX_OK : NAGI_PHX_ERR_BUSY;
    } else if (nagi_phx_strcmp(case_name, "get_quarantined_bos") == 0) {
        if (out_val) {
            *out_val = adapter->quarantined_bos;
        }
        rc = NAGI_PHX_OK;
    } else if (nagi_phx_strcmp(case_name, "inspect_compute_ring_dwords") == 0) {
        struct amdgpu_ring *ring = &adapter->adev.gfx.compute_ring[0];
        if (!ring->ring || ring->ring_size < 4u) {
            rc = NAGI_PHX_ERR_INVALID;
        } else {
            if (out_val) {
                *out_val = ring->ring[arg0 & ring->buf_mask];
            }
            rc = NAGI_PHX_OK;
        }
    } else if (nagi_phx_strcmp(case_name, "get_compute_ring_wptr") == 0) {
        struct amdgpu_ring *ring = &adapter->adev.gfx.compute_ring[0];
        if (out_val) {
            *out_val = (uint32_t)ring->wptr;
        }
        rc = ring->ring ? NAGI_PHX_OK : NAGI_PHX_ERR_NOT_READY;
    } else if (nagi_phx_strcmp(case_name, "inject_ih_iv_full") == 0) {
        /* arg0: (client_id & 0xFF) | ((src_id & 0xFF) << 8) | ((ring_id & 0xFF) << 16) | ((vmid & 0xF) << 24)
         * arg1: src_data[0] (doorbell_offset for userq EOP or fault addr low). */
        struct amdgpu_ih_ring *ih = &adapter->adev.irq.ih;
        if (!ih->ring || !ih->wptr_cpu || ih->ptr_mask < 31u) {
            rc = NAGI_PHX_ERR_NOT_READY;
        } else {
            uint32_t w = *ih->wptr_cpu & ih->ptr_mask;
            uint32_t idx = w / 4u;
            uint32_t cid = arg0 & 0xFFu;
            uint32_t sid = (arg0 >> 8) & 0xFFu;
            uint32_t rid = (arg0 >> 16) & 0xFFu;
            uint32_t vmid = (arg0 >> 24) & 0xFu;
            uint32_t vmid_src = (arg0 >> 28) & 0x1u;
            uint64_t ts = (adapter->ih_test_ts_next >= 0x2000ULL) ? (adapter->ih_test_ts_next + 0x100ULL) : 0x2000ULL;
            if (adapter->has_last_ih_ts && ts <= adapter->last_ih_ts) {
                ts = adapter->last_ih_ts + 0x100ULL;
            }
            adapter->ih_test_ts_next = ts;
            ih->ring[idx + 0u] = cid | (sid << 8) | (rid << 16) | (vmid << 24) | (vmid_src << 31);
            ih->ring[idx + 1u] = (uint32_t)(ts & 0xFFFFFFFFULL);
            ih->ring[idx + 2u] = (uint32_t)((ts >> 32) & 0xFFFFULL);
            ih->ring[idx + 3u] = 0u;
            ih->ring[idx + 4u] = arg1;
            ih->ring[idx + 5u] = 0u;
            ih->ring[idx + 6u] = 0u;
            ih->ring[idx + 7u] = 0u;
            __atomic_store_n(ih->wptr_cpu, (w + 32u) & ih->ptr_mask, __ATOMIC_RELEASE);
            if (out_val) {
                *out_val = (w + 32u) & ih->ptr_mask;
            }
            rc = NAGI_PHX_OK;
        }
    } else if (nagi_phx_strcmp(case_name, "inject_ih_iv_with_ts") == 0) {
        /* inject a 32-byte IV with explicit 32-bit GPU timestamp in arg1 (for delayed intermediate control). */
        struct amdgpu_ih_ring *ih = &adapter->adev.irq.ih;
        if (!ih->ring || !ih->wptr_cpu || ih->ptr_mask < 31u) {
            rc = NAGI_PHX_ERR_NOT_READY;
        } else {
            uint32_t w = *ih->wptr_cpu & ih->ptr_mask;
            uint32_t idx = w / 4u;
            uint32_t cid = arg0 & 0xFFu;
            uint32_t sid = (arg0 >> 8) & 0xFFu;
            uint32_t rid = (arg0 >> 16) & 0xFFu;
            uint32_t vmid = (arg0 >> 24) & 0xFu;
            ih->ring[idx + 0u] = cid | (sid << 8) | (rid << 16) | (vmid << 24);
            ih->ring[idx + 1u] = arg1;
            ih->ring[idx + 2u] = 0u;
            ih->ring[idx + 3u] = 0u;
            ih->ring[idx + 4u] = 0u;
            ih->ring[idx + 5u] = 0u;
            ih->ring[idx + 6u] = 0u;
            ih->ring[idx + 7u] = 0u;
            __atomic_store_n(ih->wptr_cpu, (w + 32u) & ih->ptr_mask, __ATOMIC_RELEASE);
            if (out_val) {
                *out_val = (uint32_t)(adapter->last_ih_ts & 0xFFFFFFFFULL);
            }
            rc = NAGI_PHX_OK;
        }
    } else if (nagi_phx_strcmp(case_name, "get_last_ih_ts_lo") == 0) {
        if (out_val) {
            *out_val = (uint32_t)(adapter->last_ih_ts & 0xFFFFFFFFULL);
        }
        rc = NAGI_PHX_OK;
    } else if (nagi_phx_strcmp(case_name, "test_non_identity_iova") == 0) {
        /* synthetic non-identity IOVA check (phys_addr != gpu_mc_addr, < 2^44). */
        struct amdgpu_bo *bo = NULL;
        u64 gpu_mc = 0ULL;
        void *cpu_va = NULL;
        int brc = amdgpu_bo_create_kernel(&adapter->adev, 4096UL, 4096, AMDGPU_GEM_DOMAIN_GTT,
                                          &bo, &gpu_mc, &cpu_va);
        if (brc != 0) {
            rc = brc;
        } else {
            uint64_t pa = 0ULL;
            for (uint32_t i = 0u; i < NAGI_PHX_MAX_TRACKED_BOS; i++) {
                if (__atomic_load_n(&adapter->bos[i].in_use, __ATOMIC_ACQUIRE) && &adapter->bos[i].bo == bo) {
                    pa = adapter->bos[i].dma.phys_addr;
                    break;
                }
            }
            amdgpu_bo_free_kernel(&bo, &gpu_mc, &cpu_va);
            rc = (pa != 0ULL && pa != gpu_mc && pa < (1ULL << 44)) ? NAGI_PHX_OK : NAGI_PHX_ERR_IO;
        }
    } else if (nagi_phx_strcmp(case_name, "test_bar5_oob_trap") == 0) {
        /* BAR5 OOB offset in amdgpu_device_rreg/wreg MUST trap NAGI_PHX_ERR_ALLOWLIST (zero PCIE fallback). */
        uint32_t oob_dw = (uint32_t)(adapter->inv.bar5_mmio_len / 4ULL) + 0x100u;
        nagi_phx_clear_trap_state(adapter);
        if (arg0 == 0u) {
            (void)amdgpu_device_rreg(&adapter->adev, oob_dw, 0u);
        } else {
            amdgpu_device_wreg(&adapter->adev, oob_dw, 0x1234u, 0u);
        }
        rc = __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)
                 ? nagi_phx_first_or_last_error(adapter)
                 : NAGI_PHX_OK;
        nagi_phx_clear_trap_state(adapter);
    } else if (nagi_phx_strcmp(case_name, "test_mes_precommit_timeout") == 0) {
        /* C3: pre-commit amdgpu_fence_wait_polling timeout MUST return -ETIMEDOUT (NEVER 0)
         * AND roll back ring->fence_drv.sync_seq with 0 sequence gap! */
        struct amdgpu_ring *mring = &adapter->adev.mes.ring[0];
        if (!mring->fence_drv.cpu_addr || !adapter->adev.mes.funcs || !adapter->adev.mes.funcs->misc_op) {
            rc = NAGI_PHX_ERR_NOT_READY;
        } else {
            uint32_t saved_seq = mring->fence_drv.sync_seq;
            uint32_t saved_hw = __atomic_load_n(mring->fence_drv.cpu_addr, __ATOMIC_ACQUIRE);
            uint32_t saved_to = adapter->adev.usec_timeout;
            uint32_t base_seq = mring->fence_drv.num_fences_mask + 5u;
            /* Set sync_seq = num_fences_mask + 5, hw_seq = 0 so (seq - num_fences_mask) = 6 > 0
             * has NOT completed -> pre-commit amdgpu_fence_wait_polling MUST time out with -ETIMEDOUT
             * and roll back sync_seq to base_seq! */
            mring->fence_drv.sync_seq = base_seq;
            __atomic_store_n(mring->fence_drv.cpu_addr, 0u, __ATOMIC_RELEASE);
            adapter->adev.usec_timeout = 2u;
            int mrc = nagi_phx_mes_reg_write_reg_wait(&adapter->adev, 0x10u, 0x10u, 1u, 1u, 0u);
            uint32_t after_seq = mring->fence_drv.sync_seq;
            mring->fence_drv.sync_seq = saved_seq;
            __atomic_store_n(mring->fence_drv.cpu_addr, saved_hw, __ATOMIC_RELEASE);
            adapter->adev.usec_timeout = saved_to;
            if (out_val) {
                *out_val = after_seq;
            }
            rc = (mrc == -ETIMEDOUT && after_seq == base_seq) ? NAGI_PHX_OK : NAGI_PHX_ERR_IO;
        }
    } else if (nagi_phx_strcmp(case_name, "test_mes_version_gates") == 0) {
        /* verify version thresholds 0x46 (<0x47), 0x62 (<0x63), 0x63. */
        uint32_t saved_ver = adapter->adev.mes.sched_version;
        int saved_err = adapter->pci_dev.mes_fw_ver_err;
        int r_map_46, r_susp_62, r_res_62;
        bool err_46, cap_63;
        adapter->adev.mes.sched_version = 0x46u;
        amdgpu_mes_validate_fw_version(&adapter->adev);
        err_46 = (adapter->pci_dev.mes_fw_ver_err == -EOPNOTSUPP && !adapter->mes_cap_legacy_map);
        r_map_46 = nagi_phx_mes_map_legacy_queue(&adapter->adev, &adapter->adev.gfx.gfx_ring[0], 0u);

        adapter->adev.mes.sched_version = 0x62u;
        amdgpu_mes_validate_fw_version(&adapter->adev);
        r_susp_62 = nagi_phx_mes_suspend(&adapter->adev, 0u);
        r_res_62 = amdgpu_mes_resume(&adapter->adev, 0u);

        adapter->adev.mes.sched_version = 0x63u;
        amdgpu_mes_validate_fw_version(&adapter->adev);
        cap_63 = (adapter->pci_dev.mes_fw_ver_err == 0 && adapter->mes_cap_legacy_map &&
                  adapter->mes_cap_hw_rsrc_1 && adapter->mes_cap_remove_after_reset &&
                  adapter->mes_cap_suspend_resume);

        adapter->adev.mes.sched_version = saved_ver;
        adapter->pci_dev.mes_fw_ver_err = saved_err;
        amdgpu_mes_validate_fw_version(&adapter->adev);
        rc = (err_46 && r_map_46 == -EOPNOTSUPP && r_susp_62 == -EOPNOTSUPP &&
              r_res_62 == -EOPNOTSUPP && cap_63)
                 ? NAGI_PHX_OK
                 : NAGI_PHX_ERR_IO;
    } else if (nagi_phx_strcmp(case_name, "test_rlc_safe_mode_fail") == 0) {
        /* arg0==0 -> cg_flags==0 (-EOPNOTSUPP); arg0==1 -> poll timeout (-ETIMEDOUT).
         * Both MUST keep in_safe_mode==false and abort mes_v11_0_reset_queue_mmio BEFORE any HQD/SPI write! */
        if (!adapter->adev.mes.funcs || !adapter->adev.mes.funcs->reset_hw_queue) {
            rc = NAGI_PHX_ERR_NOT_READY;
        } else {
            u64 saved_cg = adapter->adev.cg_flags;
            u32 saved_to = adapter->adev.usec_timeout;
            struct mes_reset_queue_input inp;
            memset(&inp, 0, sizeof(inp));
            inp.queue_type = AMDGPU_RING_TYPE_COMPUTE;
            inp.use_mmio = true;
            inp.me_id = 1u;
            inp.pipe_id = 0u;
            inp.queue_id = 0u;
            inp.is_kq = true;
            adapter->adev.gfx.rlc.in_safe_mode[0] = false;
            if (arg0 == 0u) {
                adapter->adev.cg_flags = 0u;
            } else {
                adapter->adev.usec_timeout = 3u;
            }
            int r_reset = adapter->adev.mes.funcs->reset_hw_queue(&adapter->adev.mes, &inp);
            bool in_safe = adapter->adev.gfx.rlc.in_safe_mode[0];
            adapter->adev.cg_flags = saved_cg;
            adapter->adev.usec_timeout = saved_to;
            if (out_val) {
                *out_val = (uint32_t)(-r_reset);
            }
            if (arg0 == 0u) {
                rc = (r_reset == -EOPNOTSUPP && !in_safe) ? NAGI_PHX_OK : NAGI_PHX_ERR_IO;
            } else {
                rc = (r_reset == -ETIMEDOUT && !in_safe) ? NAGI_PHX_OK : NAGI_PHX_ERR_IO;
            }
        }
    } else if (nagi_phx_strcmp(case_name, "test_kcq_resume_fail") == 0) {
        /* arg0==0 -> fw<0x63 fails closed; arg0==1 -> mes_hung_db_array==NULL fails closed;
         * arg0==2 -> pipe fallback disabled (MES reset error returns error without pipe MMIO). */
        if (arg0 == 0u) {
            uint32_t saved_ver = adapter->adev.mes.sched_version;
            adapter->adev.mes.sched_version = 0x62u;
            adapter->adev.gfx.compute_ring[0].sched.ready = true;
            int rr = amdgpu_gfx_reset_mes_compute(&adapter->adev, &adapter->adev.gfx.compute_ring[0],
                                                  NULL, NULL, NULL, NULL);
            adapter->adev.mes.sched_version = saved_ver;
            rc = (rr == -EOPNOTSUPP) ? NAGI_PHX_OK : NAGI_PHX_ERR_IO;
        } else if (arg0 == 1u) {
            /* Suspend fails + mes_hung_db_array == NULL -> must fail closed and NOT restart scheduler! */
            u32 *saved_arr = adapter->adev.gfx.mec.mes_hung_db_array;
            adapter->adev.gfx.mec.mes_hung_db_array = NULL;
            adapter->adev.gfx.compute_ring[0].sched.ready = false;
            int rr = amdgpu_gfx_reset_mes_compute(&adapter->adev, &adapter->adev.gfx.compute_ring[0],
                                                  NULL, NULL, NULL, NULL);
            adapter->adev.gfx.mec.mes_hung_db_array = saved_arr;
            rc = (rr != 0 && !adapter->adev.gfx.compute_ring[0].sched.ready) ? NAGI_PHX_OK : NAGI_PHX_ERR_IO;
        } else {
            if (!adapter->adev.mes.funcs || !adapter->adev.mes.funcs->reset_hw_queue) {
                rc = NAGI_PHX_ERR_NOT_READY;
            } else {
                /* Pipe fallback disabled: use_mmio=false reset fails and returns error without pipe reset! */
                struct mes_reset_queue_input inp;
                memset(&inp, 0, sizeof(inp));
                inp.queue_type = AMDGPU_RING_TYPE_COMPUTE;
                inp.use_mmio = false;
                inp.me_id = 1u;
                inp.pipe_id = 0u;
                inp.queue_id = 0u;
                inp.is_kq = true;
                int rr = adapter->adev.mes.funcs->reset_hw_queue(&adapter->adev.mes, &inp);
                rc = (rr != 0) ? NAGI_PHX_OK : NAGI_PHX_ERR_IO;
            }
        }
    } else if (nagi_phx_strcmp(case_name, "test_spm_unpowered") == 0) {
        /* Calling update_spm_vmid when power state != POWER_ON must fail closed with 0 GC MMIO! */
        NagiPhxGfxPowerState saved_st = nagi_phx_get_power_state(adapter);
        bool saved_on = adapter->adev.gfx.is_poweron;
        nagi_phx_set_power_state(adapter, NAGI_PHX_GFX_POWER_UNKNOWN);
        adapter->adev.gfx.is_poweron = false;
        adapter->pci_dev.gfxoff_ctrl_err = 0;
        if (adapter->adev.gfx.rlc.funcs && adapter->adev.gfx.rlc.funcs->update_spm_vmid) {
            adapter->adev.gfx.rlc.funcs->update_spm_vmid(&adapter->adev, 0, NULL, 0xf);
        }
        rc = (adapter->pci_dev.gfxoff_ctrl_err != 0) ? NAGI_PHX_OK : NAGI_PHX_ERR_IO;
        nagi_phx_set_power_state(adapter, saved_st);
        adapter->adev.gfx.is_poweron = saved_on;
        adapter->pci_dev.gfxoff_ctrl_err = 0;
    } else if (nagi_phx_strcmp(case_name, "test_paired_ib_gate") == 0) {
        /* M2: arg0==0 -> GFX KGQ paired IB gate; arg0==2 -> Compute KCQ paired IB gate;
         * arg0==1 -> poll-wins-first + EOP IRQ sets signaled_by_irq. */
        if (arg0 == 0u) {
            rc = nagi_phx_ring_test_ib_paired(adapter, &adapter->adev.gfx.gfx_ring[0], 50L);
        } else if (arg0 == 2u) {
            rc = nagi_phx_ring_test_ib_paired(adapter, &adapter->adev.gfx.compute_ring[0], 50L);
        } else {
            struct amdgpu_ring *ring = &adapter->adev.gfx.gfx_ring[0];
            struct amdgpu_ib ib;
            struct dma_fence *f = NULL;
            rc = amdgpu_ib_get(&adapter->adev, NULL, 256u, AMDGPU_IB_POOL_DIRECT, &ib);
            if (rc == 0) {
                ib.length_dw = 4u;
                rc = amdgpu_ib_schedule(ring, 1u, &ib, NULL, &f);
                if (rc == 0 && f) {
                    NagiPhxFenceSlot *fs = container_of(f, NagiPhxFenceSlot, fence);
                    __atomic_store_n(ring->fence_drv.cpu_addr, (uint32_t)f->seqno, __ATOMIC_RELEASE);
                    /* 1. Poll at PASSIVE wins first -> signaled=true, signaled_by_irq=false. */
                    (void)amdgpu_fence_process(ring);
                    bool after_poll_sig = fs->signaled;
                    bool after_poll_irq = fs->signaled_by_irq;
                    /* 2. Subsequent EOP IRQ dispatch MUST still record signaled_by_irq=true! */
                    adapter->in_irq_dispatch_ring = ring->idx + 1u;
                    (void)amdgpu_fence_process(ring);
                    adapter->in_irq_dispatch_ring = 0u;
                    bool after_irq_flag = fs->signaled_by_irq;
                    amdgpu_ib_free(&ib, NULL);
                    dma_fence_put(f);
                    rc = (after_poll_sig && !after_poll_irq && after_irq_flag) ? NAGI_PHX_OK : NAGI_PHX_ERR_IO;
                } else {
                    amdgpu_ib_free(&ib, NULL);
                    if (f) dma_fence_put(f);
                }
            }
        }
    } else if (nagi_phx_strcmp(case_name, "test_vm_fault_stats") == 0) {
        /* inspect VM fault capture, storm suppression, deferred PASSIVE runs, and DF ECC count. */
        if (out_val) {
            if (arg0 == 0u) *out_val = adapter->vm_fault_total;
            else if (arg0 == 1u) *out_val = adapter->vm_fault_storm_suppressed;
            else if (arg0 == 2u) *out_val = adapter->vm_fault_deferred_runs;
            else if (arg0 == 3u) *out_val = adapter->vm_fault_last_status;
            else *out_val = adapter->df_ecc_fault_count;
        }
        rc = NAGI_PHX_OK;
    } else if (nagi_phx_strcmp(case_name, "test_kiq_undo_and_alloc_fail") == 0) {
        /* Verify failed amdgpu_ring_alloc leaves wptr & sync_seq unchanged (0-dword drift),
         * and nested reservation preserves outer wptr_old undo point! */
        struct amdgpu_ring *ring = &adapter->adev.gfx.compute_ring[0];
        if (!ring->ring) {
            rc = NAGI_PHX_ERR_NOT_READY;
        } else {
            uint64_t saved_wptr = ring->wptr;
            uint32_t saved_seq = ring->fence_drv.sync_seq;
            /* Ensure ring drained pointer matches wptr before testing reservation semantics. */
            if (ring->idx < AMDGPU_MAX_RINGS) {
                adapter->ring_drained_wptr[ring->idx] = ring->wptr;
            }
            /* 1. Oversized alloc fails -> 0 drift in wptr & sync_seq. */
            int r_big = amdgpu_ring_alloc(ring, ring->max_dw + 64u);
            bool ok1 = (r_big == -ENOMEM && ring->wptr == saved_wptr && ring->fence_drv.sync_seq == saved_seq);
            /* 2. Outer alloc + emit 4 dw + inner alloc fail + undo restores outer saved_wptr (0 drift)! */
            int r_out = amdgpu_ring_alloc(ring, 16u);
            amdgpu_ring_insert_nop(ring, 4u);
            int r_in_fail = amdgpu_ring_alloc(ring, ring->max_dw + 64u);
            amdgpu_ring_undo(ring);
            bool ok2 = (r_out == 0 && r_in_fail == -ENOMEM && ring->wptr == saved_wptr && ring->count_dw == 0);
            /* 3. amdgpu_ib_schedule with tiny max_dw -> 0 sequence gap & 0 wptr drift! */
            struct amdgpu_ib ib;
            memset(&ib, 0, sizeof(ib));
            ib.gpu_addr = 0x10000ULL;
            ib.length_dw = 4u;
            unsigned saved_max_dw = ring->max_dw;
            ring->max_dw = 4u; /* Force amdgpu_ring_alloc failure inside amdgpu_ib_schedule */
            int r_sched = amdgpu_ib_schedule(ring, 1u, &ib, NULL, NULL);
            ring->max_dw = saved_max_dw;
            bool ok3 = (r_sched == -ENOMEM && ring->wptr == saved_wptr && ring->fence_drv.sync_seq == saved_seq);
            /* 4. Verify post-16-IB-commit count_dw == 0 so subsequent alloc+undo NEVER rewinds
             *    past committed GFX frames, AND verify 0-dword drift across circular ring wrap! */
            struct amdgpu_ring *gring = &adapter->adev.gfx.gfx_ring[0];
            bool ok4 = false;
            if (gring->ring && gring->buf_mask >= 63u) {
                uint64_t g_saved_wptr = gring->wptr;
                uint64_t g_saved_drained = (gring->idx < AMDGPU_MAX_RINGS) ? adapter->ring_drained_wptr[gring->idx] : 0ULL;
                uint32_t g_saved_seq = gring->fence_drv.sync_seq;
                bool post_commit_zero = (gring->count_dw == 0);
                /* Alloc + write + undo right after prior 16-IB commit: must keep wptr == g_saved_wptr! */
                if (gring->idx < AMDGPU_MAX_RINGS) {
                    adapter->ring_drained_wptr[gring->idx] = gring->wptr;
                }
                int r_post = amdgpu_ring_alloc(gring, 16u);
                amdgpu_ring_insert_nop(gring, 6u);
                amdgpu_ring_undo(gring);
                bool ok_post_undo = (r_post == 0 && gring->wptr == g_saved_wptr && gring->count_dw == 0);

                /* Circular ring wrap test: position wptr 4 dwords before buf_mask boundary! */
                uint64_t wrap_wptr = (uint64_t)gring->buf_mask - 3ULL;
                gring->wptr = wrap_wptr;
                if (gring->idx < AMDGPU_MAX_RINGS) {
                    adapter->ring_drained_wptr[gring->idx] = wrap_wptr;
                }
                int r_wrap_fail = amdgpu_ring_alloc(gring, gring->max_dw + 64u);
                bool ok_wrap_refuse = (r_wrap_fail == -ENOMEM && gring->wptr == wrap_wptr &&
                                       gring->fence_drv.sync_seq == g_saved_seq);
                int r_wrap_ok = amdgpu_ring_alloc(gring, 16u);
                amdgpu_ring_insert_nop(gring, 10u); /* Crosses buf_mask boundary! */
                amdgpu_ring_undo(gring);
                bool ok_wrap_undo = (r_wrap_ok == 0 && gring->wptr == wrap_wptr &&
                                     gring->count_dw == 0 && gring->fence_drv.sync_seq == g_saved_seq);

                gring->wptr = g_saved_wptr;
                if (gring->idx < AMDGPU_MAX_RINGS) {
                    adapter->ring_drained_wptr[gring->idx] = g_saved_drained;
                }
                ok4 = (post_commit_zero && ok_post_undo && ok_wrap_refuse && ok_wrap_undo);
            }
            rc = (ok1 && ok2 && ok3 && ok4) ? NAGI_PHX_OK : NAGI_PHX_ERR_IO;
        }
    } else if (nagi_phx_strcmp(case_name, "test_sync_seq_no_flicker") == 0) {
        /* prove public sequence reader NEVER sees uncommitted 1->2->1 during emit_fence
         * or on pre-commit abort on BOTH job submit (nagi_phx_queue_submit_ibs) AND self-test
         * (amdgpu_ib_schedule) paths, and sees prev+1 ONLY after clean commit! */
        struct amdgpu_ring *gring = &adapter->adev.gfx.gfx_ring[0];
        struct amdgpu_ring *cring = &adapter->adev.gfx.compute_ring[0];
        if (!gring->ring || !gring->funcs || !cring->ring || !cring->funcs) {
            rc = NAGI_PHX_ERR_NOT_READY;
        } else {
            bool ok_submit_abort = false, ok_submit_commit = false, ok_ib_abort = false;
            const struct amdgpu_ring_funcs *orig_gf = gring->funcs;
            const struct amdgpu_ring_funcs *orig_cf = cring->funcs;
            NagiPhxIbDesc ibd = { 0x000000F405000000ULL, 8u, 0u };
            uint32_t comp = 0u, sub_before = 0u, sub_after = 0u, out_seq = 0u;
            uint64_t w_before;

            /* Path A1: nagi_phx_queue_submit_ibs pre-commit trap during emit_fence */
            if (gring->idx < AMDGPU_MAX_RINGS) {
                adapter->ring_drained_wptr[gring->idx] = gring->wptr;
            }
            w_before = gring->wptr;
            (void)nagi_phx_queue_read_fence(adapter, NAGI_PHX_QUEUE_GFX, &comp, &sub_before);
            adapter->c346_ring_funcs = *orig_gf;
            adapter->c346_orig_emit_fence = orig_gf->emit_fence;
            adapter->c346_ring_funcs.emit_fence = c346_probe_emit_fence;
            adapter->c346_queue_type = NAGI_PHX_QUEUE_GFX;
            adapter->c346_seen_seq = 0xFFFFFFFFu;
            adapter->c346_called = false;
            adapter->c346_inject_trap = true;
            gring->funcs = &adapter->c346_ring_funcs;
            int r_sa = nagi_phx_queue_submit_ibs(adapter, NAGI_PHX_QUEUE_GFX, 1u, 0x800400000ULL, &ibd, 1u, &out_seq);
            gring->funcs = orig_gf;
            nagi_phx_clear_trap_state(adapter);
            (void)nagi_phx_queue_read_fence(adapter, NAGI_PHX_QUEUE_GFX, &comp, &sub_after);
            ok_submit_abort = (r_sa < 0 && adapter->c346_called &&
                               adapter->c346_seen_seq == sub_before &&
                               sub_after == sub_before &&
                               gring->wptr == w_before);

            /* Path A2: nagi_phx_queue_submit_ibs normal commit (uncommitted during emit_fence, +1 after commit!) */
            adapter->c346_seen_seq = 0xFFFFFFFFu;
            adapter->c346_called = false;
            adapter->c346_inject_trap = false;
            gring->funcs = &adapter->c346_ring_funcs;
            int r_sc = nagi_phx_queue_submit_ibs(adapter, NAGI_PHX_QUEUE_GFX, 1u, 0x800400000ULL, &ibd, 1u, &out_seq);
            gring->funcs = orig_gf;
            (void)nagi_phx_queue_read_fence(adapter, NAGI_PHX_QUEUE_GFX, &comp, &sub_after);
            ok_submit_commit = (r_sc == NAGI_PHX_OK && adapter->c346_called &&
                                adapter->c346_seen_seq == sub_before &&
                                sub_after == (sub_before + 1u) && out_seq == sub_after);

            /* Path B: amdgpu_ib_schedule (self-test / direct IB path) pre-commit trap during emit_fence */
            if (cring->idx < AMDGPU_MAX_RINGS) {
                adapter->ring_drained_wptr[cring->idx] = cring->wptr;
            }
            w_before = cring->wptr;
            uint32_t live_before = adapter->live_resources;
            (void)nagi_phx_queue_read_fence(adapter, NAGI_PHX_QUEUE_COMPUTE, &comp, &sub_before);
            adapter->c346_ring_funcs = *orig_cf;
            adapter->c346_orig_emit_fence = orig_cf->emit_fence;
            adapter->c346_ring_funcs.emit_fence = c346_probe_emit_fence;
            adapter->c346_queue_type = NAGI_PHX_QUEUE_COMPUTE;
            adapter->c346_seen_seq = 0xFFFFFFFFu;
            adapter->c346_called = false;
            adapter->c346_inject_trap = true;
            cring->funcs = &adapter->c346_ring_funcs;
            {
                struct amdgpu_ib ib;
                struct dma_fence *f = NULL;
                memset(&ib, 0, sizeof(ib));
                int r_get = amdgpu_ib_get(&adapter->adev, NULL, 256u, AMDGPU_IB_POOL_DIRECT, &ib);
                int r_ib = -ENOMEM;
                if (r_get == 0) {
                    ib.length_dw = 8u;
                    r_ib = amdgpu_ib_schedule(cring, 1u, &ib, NULL, &f);
                }
                cring->funcs = orig_cf;
                nagi_phx_clear_trap_state(adapter);
                if (r_get == 0) {
                    amdgpu_ib_free(&ib, NULL);
                }
                (void)nagi_phx_queue_read_fence(adapter, NAGI_PHX_QUEUE_COMPUTE, &comp, &sub_after);
                ok_ib_abort = (r_get == 0 && r_ib < 0 && f == NULL && adapter->c346_called &&
                               adapter->c346_seen_seq == sub_before &&
                               sub_after == sub_before &&
                               cring->wptr == w_before &&
                               adapter->quarantined_resources == 0u &&
                               !__atomic_load_n(&adapter->same_boot_rebind_forbidden, __ATOMIC_ACQUIRE) &&
                               adapter->live_resources == live_before);
            }
            rc = (ok_submit_abort && ok_submit_commit && ok_ib_abort) ? NAGI_PHX_OK : NAGI_PHX_ERR_IO;
        }
    } else if (nagi_phx_strcmp(case_name, "test_ring_alloc_rptr_32bit_wrap") == 0) {
        /* 32-bit wrapped hw_rptr >= ring_dw (e.g. wptr=drained=(1ULL<<32)+2048, hw_rptr=2048,
         * ring_dw=2048, ndw=256) MUST succeed with used_dw==0, while full-ring boundary delta32==ring_dw
         * MUST fail closed with -ENOSPC! */
        struct amdgpu_ring *gring = &adapter->adev.gfx.gfx_ring[0];
        if (!gring->ring || !gring->funcs || gring->idx >= AMDGPU_MAX_RINGS) {
            rc = NAGI_PHX_ERR_NOT_READY;
        } else {
            const struct amdgpu_ring_funcs *orig_gf = gring->funcs;
            uint64_t s_wptr = gring->wptr, s_wptr_old = gring->wptr_old, s_ptr_mask = gring->ptr_mask;
            uint64_t s_drained = adapter->ring_drained_wptr[gring->idx];
            int s_count_dw = gring->count_dw;
            unsigned s_ring_size = gring->ring_size, s_buf_mask = gring->buf_mask;
            unsigned s_max_dw = gring->max_dw;
            uint32_t s_rptr_offs = gring->rptr_offs;

            adapter->c346_ring_funcs = *orig_gf;
            adapter->c346_ring_funcs.get_rptr = c352_mock_get_rptr;
            adapter->c346_ring_funcs.align_mask = 0u;
            adapter->c346_ring_funcs.begin_use = NULL;
            adapter->c346_ring_funcs.end_use = NULL;
            gring->funcs = &adapter->c346_ring_funcs;
            gring->ring_size = 2048u * 4u;
            gring->buf_mask = 2047u;
            gring->ptr_mask = ~0ULL;
            gring->max_dw = 1024u;
            gring->count_dw = 0;

            /* 1. Exact empty ring after 32-bit wrap: hw_rptr == ring_dw == 2048 -> MUST succeed! */
            gring->wptr = (1ULL << 32) + 2048ULL;
            __atomic_store_n(&adapter->ring_drained_wptr[gring->idx], (1ULL << 32) + 2048ULL, __ATOMIC_RELEASE);
            gring->rptr_offs = 2048u;
            int r1 = amdgpu_ring_alloc(gring, 256u);
            if (r1 == 0) amdgpu_ring_undo(gring);

            /* 2. Full-ring boundary: delta32 == ring_dw (2048) -> MUST reject with -ENOSPC! */
            gring->wptr = (1ULL << 32) + 6144ULL;
            __atomic_store_n(&adapter->ring_drained_wptr[gring->idx], (1ULL << 32) + 5120ULL, __ATOMIC_RELEASE);
            gring->rptr_offs = 4096u;
            int r2 = amdgpu_ring_alloc(gring, 1u);

            /* 3. Near-full boundary: delta32 == 1792 -> ndw=256 fails (-ENOSPC), ndw=255 succeeds! */
            gring->wptr = (1ULL << 32) + 5888ULL;
            __atomic_store_n(&adapter->ring_drained_wptr[gring->idx], (1ULL << 32) + 5120ULL, __ATOMIC_RELEASE);
            gring->rptr_offs = 4096u;
            int r3_full = amdgpu_ring_alloc(gring, 256u);
            int r3_ok = amdgpu_ring_alloc(gring, 255u);
            if (r3_ok == 0) amdgpu_ring_undo(gring);

            /* 4. Modular [0, ring_dw) hw_rptr after 32-bit wrap -> used_dw clamped >= wptr-drained. */
            gring->wptr = (1ULL << 32) + 2060ULL;
            __atomic_store_n(&adapter->ring_drained_wptr[gring->idx], (1ULL << 32) + 2050ULL, __ATOMIC_RELEASE);
            gring->rptr_offs = 10u;
            int r4 = amdgpu_ring_alloc(gring, 256u);
            if (r4 == 0) amdgpu_ring_undo(gring);

            /* 5. Stale/invalid hw_rptr >= ring_dw with delta32 > ring_dw -> fail closed (-ENOSPC). */
            gring->wptr = (1ULL << 32) + 2048ULL;
            __atomic_store_n(&adapter->ring_drained_wptr[gring->idx], (1ULL << 32) + 2048ULL, __ATOMIC_RELEASE);
            gring->rptr_offs = 4096u;
            int r5 = amdgpu_ring_alloc(gring, 1u);

            /* 6. m5r8 first-wrap GFX11 live-silicon case: wptr = 2304, drained = 2304,
             *    modular hw_rptr = 256 (delta64 == ring_dw == 2048, empty ring) -> MUST succeed! */
            gring->wptr = 2304ULL;
            __atomic_store_n(&adapter->ring_drained_wptr[gring->idx], 2304ULL, __ATOMIC_RELEASE);
            gring->rptr_offs = 256u;
            int r6 = amdgpu_ring_alloc(gring, 512u);
            if (r6 == 0) amdgpu_ring_undo(gring);

            /* 7. m5r8 first-wrap in-flight case: wptr = 2304, drained = 2048, hw_rptr = 256 -> used=256 -> ok! */
            gring->wptr = 2304ULL;
            __atomic_store_n(&adapter->ring_drained_wptr[gring->idx], 2048ULL, __ATOMIC_RELEASE);
            gring->rptr_offs = 256u;
            int r7 = amdgpu_ring_alloc(gring, 512u);
            if (r7 == 0) amdgpu_ring_undo(gring);

            /* 8. m5r8 first-wrap real-hung full ring: wptr = 2304, drained = 256, hw_rptr = 256 -> -ENOSPC! */
            gring->wptr = 2304ULL;
            __atomic_store_n(&adapter->ring_drained_wptr[gring->idx], 256ULL, __ATOMIC_RELEASE);
            gring->rptr_offs = 256u;
            int r8 = amdgpu_ring_alloc(gring, 1u);

            gring->funcs = orig_gf;
            gring->wptr = s_wptr;
            gring->wptr_old = s_wptr_old;
            gring->count_dw = s_count_dw;
            gring->ring_size = s_ring_size;
            gring->buf_mask = s_buf_mask;
            gring->ptr_mask = s_ptr_mask;
            gring->max_dw = s_max_dw;
            gring->rptr_offs = s_rptr_offs;
            __atomic_store_n(&adapter->ring_drained_wptr[gring->idx], s_drained, __ATOMIC_RELEASE);
            rc = (r1 == 0 && r2 == -ENOSPC && r3_full == -ENOSPC && r3_ok == 0 &&
                  r4 == 0 && r5 == -ENOSPC && r6 == 0 && r7 == 0 && r8 == -ENOSPC)
                     ? NAGI_PHX_OK : NAGI_PHX_ERR_IO;
        }
    } else if (nagi_phx_strcmp(case_name, "test_vsnprintf_ext") == 0) {
        /* M7 + L2: verify %p, %zu, %hu, %.3s, AND distinct 8-bit %hhd/%hhu/%hhx in freestanding vsnprintf! */
        char buf[128];
        void *ptr = (void *)(uintptr_t)0x1234ABCDu;
        int n = snprintf(buf, sizeof(buf), "p=%p zu=%zu hu=%hu s=%.3s hhd=%hhd hhu=%hhu hhx=%hhx",
                         ptr, (size_t)4096u, (unsigned short)65000u, "phoenix",
                         0x1FF, 0x1ABu, 0x1ABu);
        bool ok = (n > 0 &&
                   nagi_phx_strcmp(buf, "p=0x1234abcd zu=4096 hu=65000 s=pho hhd=-1 hhu=171 hhx=ab") == 0);
        if (out_val) {
            *out_val = (uint32_t)n;
        }
        rc = ok ? NAGI_PHX_OK : NAGI_PHX_ERR_IO;
    } else if (nagi_phx_strcmp(case_name, "test_sys_dma_44bit_bo") == 0) {
        /* test amdgpu_bo_create_kernel with host-supplied system PA (tested via FakeHost hook). */
        struct amdgpu_bo *bo = NULL;
        u64 gpu = 0ULL;
        void *cpu = NULL;
        rc = amdgpu_bo_create_kernel(&adapter->adev, arg0 ? arg0 : 4096u, 4096,
                                     AMDGPU_GEM_DOMAIN_GTT, &bo, &gpu, &cpu);
        if (rc == 0 && bo) {
            amdgpu_bo_free_kernel(&bo, &gpu, &cpu);
        }
    } else if (nagi_phx_strcmp(case_name, "test_topology_invalid") == 0) {
        /* M2: invalid topology (0 SE or > 8 SE) MUST fail nagi_phx_gfx_validate_topology! */
        u32 saved_se = adapter->adev.gfx.config.max_shader_engines;
        adapter->adev.gfx.config.max_shader_engines = arg0;
        rc = nagi_phx_gfx_validate_topology(&adapter->adev);
        adapter->adev.gfx.config.max_shader_engines = saved_se;
    } else if (nagi_phx_strcmp(case_name, "get_cg_pg_flags") == 0) {
        if (out_val) {
            if (arg0 == 0u) {
                *out_val = (uint32_t)(adapter->adev.cg_flags & 0xFFFFFFFFULL);
            } else if (arg0 == 1u) {
                *out_val = (uint32_t)(adapter->adev.cg_flags >> 32);
            } else {
                *out_val = (uint32_t)adapter->adev.pg_flags;
            }
        }
        rc = NAGI_PHX_OK;
    } else if (nagi_phx_strcmp(case_name, "get_rlc_in_safe_mode") == 0) {
        if (out_val) {
            *out_val = adapter->adev.gfx.rlc.in_safe_mode[0] ? 1u : 0u;
        }
        rc = NAGI_PHX_OK;
    } else if (nagi_phx_strcmp(case_name, "test_ring_reset_zeros_wptr_wb") == 0) {
        /* m5r7: verify amdgpu_ring_reset_helper_end zeroes 64-bit wptr_cpu_addr + rptr_cpu_addr + ring->wptr. */
        struct amdgpu_ring *ring = (arg0 == NAGI_PHX_QUEUE_COMPUTE) ? &adapter->adev.gfx.compute_ring[0] :
                                   (arg0 == NAGI_PHX_QUEUE_SDMA)    ? &adapter->adev.sdma.instance[0].ring :
                                                                      &adapter->adev.gfx.gfx_ring[0];
        if (!ring->ring || !ring->funcs || !ring->rptr_cpu_addr || !ring->wptr_cpu_addr ||
            ring->idx >= AMDGPU_MAX_RINGS) {
            rc = NAGI_PHX_ERR_NOT_READY;
        } else {
            const struct amdgpu_ring_funcs *orig_f = ring->funcs;
            uint64_t s_wptr = ring->wptr;
            uint64_t s_rptr = *(const volatile uint64_t *)(const void *)ring->rptr_cpu_addr;
            uint64_t s_wptr_wb = *(const volatile uint64_t *)(const void *)ring->wptr_cpu_addr;
            uint64_t s_comm = __atomic_load_n(&adapter->ring_committed_wptr[ring->idx], __ATOMIC_ACQUIRE);
            uint64_t s_drain = __atomic_load_n(&adapter->ring_drained_wptr[ring->idx], __ATOMIC_ACQUIRE);
            uint64_t s_fenced = __atomic_load_n(&adapter->ring_fenced_wptr[ring->idx], __ATOMIC_ACQUIRE);
            uint32_t s_fseq0 = __atomic_load_n(&adapter->ring_fence_wptr_seq[ring->idx][1], __ATOMIC_ACQUIRE);
            uint64_t s_fval0 = __atomic_load_n(&adapter->ring_fence_wptr_val[ring->idx][1], __ATOMIC_ACQUIRE);
            bool s_ready = ring->sched.ready;

            ring->wptr = 0x123456789ABCDEF0ULL;
            __atomic_store_n(&adapter->ring_fenced_wptr[ring->idx], 0x200ULL, __ATOMIC_RELEASE);
            __atomic_store_n(&adapter->ring_fence_wptr_seq[ring->idx][1], 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&adapter->ring_fence_wptr_val[ring->idx][1], 0x200ULL, __ATOMIC_RELEASE);
            *(volatile uint64_t *)(void *)ring->rptr_cpu_addr = 0xCAFEBABE55AA1234ULL;
            *(volatile uint64_t *)(void *)ring->wptr_cpu_addr = 0xDEADBEEF12345678ULL;
            adapter->c346_ring_funcs = *orig_f;
            adapter->c346_ring_funcs.test_ring = NULL;
            ring->funcs = &adapter->c346_ring_funcs;

            int r_end = amdgpu_ring_reset_helper_end(ring, NULL);
            uint64_t after_wb = *(const volatile uint64_t *)(const void *)ring->wptr_cpu_addr;
            uint64_t after_rptr = *(const volatile uint64_t *)(const void *)ring->rptr_cpu_addr;
            uint64_t after_wptr = ring->wptr;
            uint64_t after_comm = __atomic_load_n(&adapter->ring_committed_wptr[ring->idx], __ATOMIC_ACQUIRE);
            uint64_t after_drain = __atomic_load_n(&adapter->ring_drained_wptr[ring->idx], __ATOMIC_ACQUIRE);
            uint64_t after_fenced = __atomic_load_n(&adapter->ring_fenced_wptr[ring->idx], __ATOMIC_ACQUIRE);
            uint32_t after_fseq0 = __atomic_load_n(&adapter->ring_fence_wptr_seq[ring->idx][1], __ATOMIC_ACQUIRE);
            bool after_ready = ring->sched.ready;

            ring->funcs = orig_f;
            ring->wptr = s_wptr;
            *(volatile uint64_t *)(void *)ring->rptr_cpu_addr = s_rptr;
            *(volatile uint64_t *)(void *)ring->wptr_cpu_addr = s_wptr_wb;
            __atomic_store_n(&adapter->ring_committed_wptr[ring->idx], s_comm, __ATOMIC_RELEASE);
            __atomic_store_n(&adapter->ring_drained_wptr[ring->idx], s_drain, __ATOMIC_RELEASE);
            __atomic_store_n(&adapter->ring_fenced_wptr[ring->idx], s_fenced, __ATOMIC_RELEASE);
            __atomic_store_n(&adapter->ring_fence_wptr_val[ring->idx][1], s_fval0, __ATOMIC_RELEASE);
            __atomic_store_n(&adapter->ring_fence_wptr_seq[ring->idx][1], s_fseq0, __ATOMIC_RELEASE);
            ring->sched.ready = s_ready;

            rc = (r_end == 0 && after_wb == 0ULL && after_rptr == 0ULL && after_wptr == 0ULL &&
                  after_comm == 0ULL && after_drain == 0ULL && after_fenced == 0ULL &&
                  after_fseq0 == 0u && after_ready)
                     ? NAGI_PHX_OK
                     : NAGI_PHX_ERR_IO;
        }
    } else if (nagi_phx_strcmp(case_name, "set_ring_rptr_wb") == 0) {
        /* m5r7: set ring rptr writeback for nagi_phx_queue_read_diag testing (arg0=queue_type, arg1=dword_val). */
        struct amdgpu_ring *ring = (arg0 == NAGI_PHX_QUEUE_COMPUTE) ? &adapter->adev.gfx.compute_ring[0] :
                                   (arg0 == NAGI_PHX_QUEUE_SDMA)    ? &adapter->adev.sdma.instance[0].ring :
                                                                      &adapter->adev.gfx.gfx_ring[0];
        if (!ring->rptr_cpu_addr) {
            rc = NAGI_PHX_ERR_NOT_READY;
        } else {
            if (arg0 == NAGI_PHX_QUEUE_SDMA) {
                uint64_t byte_off = ((uint64_t)arg1) << 2;
                __atomic_store_n((uint64_t *)(void *)ring->rptr_cpu_addr, byte_off, __ATOMIC_RELEASE);
            } else {
                __atomic_store_n(ring->rptr_cpu_addr, arg1, __ATOMIC_RELEASE);
            }
            rc = NAGI_PHX_OK;
        }
    } else if (nagi_phx_strcmp(case_name, "test_psp_bad_wptr") == 0) {
        /* C2: test psp_submit_cmd rejects unaligned (arg0=1), OOB (arg0=1024), and 32-bit wrap (arg0=0x40000001)! */
        if (!adapter->adev.psp.funcs || !adapter->adev.psp.funcs->ring_get_wptr ||
            !adapter->adev.psp.cmd_buf_mem || !adapter->adev.psp.km_ring.ring_mem) {
            rc = NAGI_PHX_ERR_NOT_READY;
        } else {
            /* Trigger a PSP command through nagi_phx_psp_hw_fini (DESTROY_TMR) or direct test when wptr is poisoned. */
            rc = nagi_phx_psp_hw_fini(adapter, false);
        }
    } else if (nagi_phx_strcmp(case_name, "get_vcn_state") == 0) {
        /* P013 V1a test inspection: arg0=0 tmr_lo, 1 tmr_hi, 2 doorbell_idx, 3 enc_rc, 4 dec_rc, 5 powered_up, 6 vm_inv_eng, 7 vm_hub */
        if (out_val) {
            switch (arg0) {
            case 0u: *out_val = adapter->adev.firmware.ucode[AMDGPU_UCODE_ID_VCN].tmr_mc_addr_lo; break;
            case 1u: *out_val = adapter->adev.firmware.ucode[AMDGPU_UCODE_ID_VCN].tmr_mc_addr_hi; break;
            case 2u: *out_val = adapter->adev.vcn.inst[0].ring_enc[0].doorbell_index; break;
            case 3u: *out_val = (uint32_t)adapter->vcn_enc_ib_rc; break;
            case 4u: *out_val = (uint32_t)adapter->vcn_dec_ib_rc; break;
            case 5u: *out_val = adapter->vcn_powered_up ? 1u : 0u; break;
            case 6u: *out_val = adapter->adev.vcn.inst[0].ring_enc[0].vm_inv_eng; break;
            case 7u: *out_val = adapter->adev.vcn.inst[0].ring_enc[0].vm_hub; break;
            default: *out_val = 0u; break;
            }
        }
        rc = NAGI_PHX_OK;
    } else {
        rc = NAGI_PHX_ERR_NOTSUPP;
    }
    nagi_phx_scope_leave(adapter);
    return rc;
}

/* ---- Read-only Closed Service Catalog (ADR 0021 line 72 audit table) ---- */
static const NagiPhxServiceDesc g_service_catalog[] = {
    { "__ratelimit", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_agp", 'E', "inventory", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_async_gfx_ring", 'E', "inventory", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_atombios_get_data_table", 'E', "inventory", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_bo_create_kernel", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_bo_create_reserved", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_bo_fini", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_bo_free_kernel", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_bo_gpu_offset", 'C', "address_space", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_bo_init", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_bo_kmap", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_bo_kunmap", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_bo_placement_from_domain", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_cs_find_mapping", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_csa_vaddr", 'C', "address_space", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_ctx_get_fence", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_device_flush_hdp", 'C', "address_space", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_device_get_rev_id", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_device_halt", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "amdgpu_device_has_dc_support", 'E', "inventory", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_device_indirect_rreg", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "amdgpu_device_indirect_rreg64", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "amdgpu_device_indirect_wreg", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "amdgpu_device_indirect_wreg64", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "amdgpu_device_ip_get_ip_block", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_device_mode1_reset", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "amdgpu_device_pcie_port_rreg", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "amdgpu_device_pcie_port_wreg", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "amdgpu_device_resize_fb_bar", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "amdgpu_device_rreg", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_device_wait_on_rreg", 'D', "vcn_svc", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_device_wreg", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_dpm", 'E', "inventory", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_dpm_baco_reset", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "amdgpu_dpm_enable_vcn", 'D', "vcn_svc", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_dpm_is_baco_supported", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_dpm_mode2_reset", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_dpm_set_gfx_power_up_by_imu", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_dpm_switch_power_profile", 'D', "vcn_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_emu_mode", 'E', "inventory", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_fence_count_emitted", 'C', "queue_irq", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_fence_process", 'C', "queue_irq", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_fence_wait_polling", 'C', "queue_irq", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_gart_init", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gart_table_vram_alloc", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gart_table_vram_free", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gem_force_release", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_get_soft_full_reset_mask", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_cleaner_shader_init", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_cleaner_shader_sw_fini", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_cleaner_shader_sw_init", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_gfx_compute_queue_acquire", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_cp_init_microcode", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_gfx_csb_data_parser", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_csb_preamble_end", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_csb_preamble_start", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_disable_kcq", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_gfx_disable_kgq", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_gfx_enable_kcq", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_gfx_enable_kgq", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_gfx_enforce_isolation_ring_begin_use", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_gfx_enforce_isolation_ring_end_use", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_gfx_get_hdp_flush_mask", 'D', "graphics_core", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_gfx_get_num_kcq", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_graphics_queue_acquire", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_handle_priv_fault", 'D', "graphics_core", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "amdgpu_gfx_is_high_priority_compute_queue", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_is_high_priority_graphics_queue", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_is_me_queue_enabled", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_is_mec_queue_enabled", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_kiq_fini", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "amdgpu_gfx_kiq_free_ring", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "amdgpu_gfx_kiq_init", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "amdgpu_gfx_kiq_init_ring", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "amdgpu_gfx_mes_reset_queue", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_gfx_mqd_sw_fini", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_mqd_sw_init", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_gfx_mqd_symmetrically_map_cu_mask", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_off_ctrl", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_gfx_parse_disable_cu", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_profile_idle_work_handler", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_profile_ring_begin_use", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_gfx_profile_ring_end_use", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_gfx_ras_sw_init", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_reset_mes_compute", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_gfx_ring_preempt_ib", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_rlc_enter_safe_mode", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_rlc_exit_safe_mode", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_rlc_init_csb", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_gfx_rlc_init_microcode", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_gfx_sysfs_fini", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_sysfs_init", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gmc_agp_location", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gmc_allocate_vm_inv_eng", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gmc_fw_reg_write_reg_wait", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_gmc_gart_location", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gmc_get_vram_info", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gmc_handle_retry_fault", 'C', "address_space", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "amdgpu_gmc_pd_addr", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gmc_ras_sw_init", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gmc_set_agp_default", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gmc_set_gart_size", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gmc_set_vm_fault_masks", 'C', "address_space", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_gmc_vram_location", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gmc_vram_mc2pa", 'C', "address_space", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_gtt_mgr_recover", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_hdp_flush", 'C', "address_space", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_hdp_invalidate", 'C', "address_space", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_ib_free", 'C', "queue_irq", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_ib_get", 'C', "queue_irq", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_ib_schedule", 'C', "queue_irq", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_ih_decode_iv_helper", 'C', "queue_irq", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_ih_decode_iv_ts_helper", 'C', "queue_irq", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_ih_ring_init", 'C', "queue_irq", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_in_reset", 'D', "graphics_core", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_init_rlc_reg_funcs", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_irq_add_id", 'C', "queue_irq", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_irq_fini_sw", 'C', "queue_irq", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_irq_get", 'C', "queue_irq", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "amdgpu_irq_init", 'C', "queue_irq", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_irq_put", 'C', "queue_irq", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "amdgpu_is_kicker_fw", 'D', "inventory_fw", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_job_alloc_with_ib", 'D', "vcn_svc", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_job_free", 'D', "vcn_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_job_submit_direct", 'D', "vcn_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_lsdma_wait_for", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_mes_fini", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_mes_init", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_mes_init_microcode", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_mes_log_enable", 'E', "inventory", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_mes_reset_legacy_queue", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_mes_resume", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_mes_rs64mem_init", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_mes_rs64mem_setup_bitmaps", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_mes_unmap_legacy_queue", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_mes_update_enforce_isolation", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_mes_validate_fw_version", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_mm_wdoorbell", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_mm_wdoorbell64", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_nbio_get_pcie_replay_count", 'E', "inventory", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_nbio_program_aspm", 'E', "inventory", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_pm_load_smu_firmware", 'D', "inventory_fw", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_pp_feature_mask", 'E', "inventory", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_ras_block_late_fini", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_ras_block_late_init", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_ras_get_fed_status", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_ras_in_intr", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "amdgpu_ras_interrupt_dispatch", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "amdgpu_ras_is_supported", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_ras_register_ras_block", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_reg_pcie_rd32", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "amdgpu_reg_pcie_wr32", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "amdgpu_reg_pciep_rd32", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "amdgpu_reg_pciep_wr32", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "amdgpu_reset_method", 'E', "inventory", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_ring_alloc", 'C', "queue_irq", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_ring_commit", 'C', "queue_irq", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_ring_emit_reg_write_reg_wait_helper", 'C', "queue_irq", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_ring_find_guilty_fence", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_ring_fini", 'C', "queue_irq", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_ring_generic_pad_ib", 'C', "queue_irq", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_ring_init", 'C', "queue_irq", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_ring_init_mqd", 'C', "queue_irq", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_ring_insert_nop", 'C', "queue_irq", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_ring_reset_helper_begin", 'C', "queue_irq", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_ring_reset_helper_end", 'C', "queue_irq", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_ring_test_helper", 'C', "queue_irq", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_ring_undo", 'C', "queue_irq", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_sdma_destroy_inst_ctx", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_sdma_get_csa_mc_addr", 'D', "graphics_core", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_sdma_get_index_from_ring", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_sdma_get_instance_from_ring", 'D', "graphics_core", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_sdma_init_microcode", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_sdma_ras_sw_init", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_sdma_set_buffer_funcs_scheds", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_sdma_set_vm_pte_scheds", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_sdma_sysfs_reset_mask_fini", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_sdma_sysfs_reset_mask_init", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_show_reset_mask", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_smu_pptable_id", 'E', "inventory", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_soc15_read_bios_from_rom", 'E', "inventory", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_ucode_hdr_version", 'D', "inventory_fw", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_ucode_ip_version_decode", 'D', "inventory_fw", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_ucode_print_gfx_hdr", 'D', "inventory_fw", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_ucode_print_rlc_hdr", 'D', "inventory_fw", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_ucode_print_sdma_hdr", 'D', "inventory_fw", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_ucode_print_smc_hdr", 'D', "inventory_fw", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_ucode_release", 'D', "inventory_fw", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_ucode_request", 'D', "inventory_fw", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_umc_process_ecc_irq", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "amdgpu_user_queue", 'E', "inventory", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_userq_process_fence_irq", 'D', "graphics_core", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "amdgpu_userq_start_hang_detect_work", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_vcn_handle_gate_failure", 'D', "vcn_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_vcnfw_log", 'E', "inventory", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_virt_alloc_mm_table", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_virt_free_mm_table", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_virt_init_setting", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "amdgpu_virt_update_sriov_video_codec", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "amdgpu_vm_adjust_size", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_vm_fault_stop", 'E', "inventory", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_vm_get_task_info_pasid", 'C', "address_space", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "amdgpu_vm_manager_fini", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_vm_manager_init", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_vm_print_task_info", 'C', "address_space", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "amdgpu_vm_put_task_info", 'C', "address_space", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "amdgpu_vm_update_fault_cache", 'C', "address_space", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "amdgpu_vmid_reset_all", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_wb_free", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_wb_get", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "atomic64_inc", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "atomic64_read", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "atomic64_set", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "atomic_dec", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "atomic_dec_and_test", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "atomic_fetch_inc", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "atomic_inc", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "atomic_read", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "atomic_set", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "bitmap_empty", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "bitmap_from_arr32", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "bitmap_full", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "bitmap_intersects", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "bitmap_to_arr32", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "bitmap_zero", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "cancel_delayed_work_sync", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "cancel_work_sync", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "dev_get_drvdata", 'D', "vcn_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "dev_printk_", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "device_create_file", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "device_remove_file", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "dma_fence_get", 'C', "queue_irq", NAGI_PHX_IRQL_DIRQL, false, false },
    { "dma_fence_put", 'C', "queue_irq", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "dma_fence_wait", 'C', "queue_irq", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "dma_fence_wait_timeout", 'C', "queue_irq", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "dma_set_mask_and_coherent", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "dmi_get_system_info", 'D', "vcn_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "drm_dev_enter", 'D', "vcn_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "drm_dev_exit", 'D', "vcn_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "drm_need_swiotlb", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "drm_printf", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "drm_sched_entity_modify_sched", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "drm_sched_wqueue_start", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "drm_sched_wqueue_stop", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "find_first_bit", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "find_next_bit", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "gfx_v11_0_3_ras", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "gfxhub_v11_5_0_funcs", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "gfxhub_v3_0_3_funcs", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "imu_v11_0_3_program_rlc_ram", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "kcalloc", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "kfree", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "kmalloc", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "ktime_get_boottime_ns", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "kvfree", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "kvmalloc", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "kzalloc", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "mdelay", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "memcpy_fromio", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "memcpy_toio", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "memset32", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "memset_io", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "mmhub_v3_0_2_funcs", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "mmhub_v3_0_funcs", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "mmhub_v3_3_funcs", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "msecs_to_jiffies", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "msleep", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "mutex_destroy", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "mutex_init", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "mutex_lock", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "mutex_unlock", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "nagi_phx_int_jiffies", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "nagi_phx_int_rlc_autoload_buf", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "nagi_phx_spin_lock_irqsave", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "nagi_phx_spin_unlock_irqrestore", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "orderly_poweroff", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DISPATCH, false, true  },
    { "pci_dev_put", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "pci_domain_nr", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "pci_get_domain_bus_and_slot", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "pci_is_enabled", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "pci_read_config_dword", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "pci_resource_len_", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "pci_resource_start_", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "pci_set_master", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "printk_", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "printk_ratelimit", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "psp_copy_fw", 'D', "inventory_fw", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "psp_execute_ip_fw_load", 'D', "inventory_fw", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "psp_init_ta_microcode", 'D', "inventory_fw", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "psp_init_toc_microcode", 'D', "inventory_fw", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "psp_reg_program", 'D', "inventory_fw", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "psp_wait_for", 'D', "inventory_fw", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "schedule_delayed_work", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "schedule_work", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "set_bit", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "soc15_program_register_sequence", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_DISPATCH, false, false },
    /* PASSIVE entry contract: nested spin_lock, paired spin_unlock, and bounded udelay (<= 50 us
     * total per lock hold) run at DISPATCH_LEVEL strictly inside a PASSIVE-originated Phoenix
     * spin_lock hold; arbitrary DISPATCH_LEVEL DPCs and DIRQL ISRs are refused. */
    { "spin_lock", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "spin_lock_init", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "spin_unlock", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "sprintf", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "strncmp", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "sysfs_emit_at", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "test_bit", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "ttm_bo_unreserve", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "ttm_bo_validate", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, true  },
    /* See spin_lock comment above: PASSIVE entry or <= 50 us total inside PASSIVE-originated spin_lock. */
    { "udelay", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "umc_v8_10_channel_idx_tbl", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "umc_v8_10_channel_idx_tbl_ext0", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "umc_v8_10_ras", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "userq_mes_funcs", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "usleep_range", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "vcn_v2_0_enc_ring_emit_fence", 'D', "vcn_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "vcn_v2_0_enc_ring_emit_ib", 'D', "vcn_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "vcn_v2_0_enc_ring_emit_reg_wait", 'D', "vcn_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "vcn_v2_0_enc_ring_emit_vm_flush", 'D', "vcn_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "vcn_v2_0_enc_ring_emit_wreg", 'D', "vcn_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "vcn_v2_0_enc_ring_insert_end", 'D', "vcn_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "xa_load", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "xgpu_nv_mailbox_add_irq_id", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "xgpu_nv_mailbox_get_irq", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "xgpu_nv_mailbox_put_irq", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "xgpu_nv_mailbox_set_irq_funcs", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
};

const NagiPhxServiceDesc *nagi_phx_service_catalog(uint32_t *out_count)
{
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_service_catalog) / sizeof(g_service_catalog[0]));
    }
    return g_service_catalog;
}
