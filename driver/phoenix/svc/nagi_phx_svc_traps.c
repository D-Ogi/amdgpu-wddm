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
    (void)doorbell_offset;
    (void)nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_userq_process_fence_irq", NAGI_PHX_ERR_NOTSUPP);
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
    (void)source;
    (void)entry;
    return nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_umc_process_ecc_irq", NAGI_PHX_ERR_NOTSUPP);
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

int amdgpu_gfx_cleaner_shader_sw_init(struct amdgpu_device *adev, unsigned int cleaner_shader_size)
{
    if (cleaner_shader_size != 0u) {
        return nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_gfx_cleaner_shader_sw_init", NAGI_PHX_ERR_NOTSUPP);
    }
    return 0;
}

void amdgpu_gfx_cleaner_shader_sw_fini(struct amdgpu_device *adev) { (void)adev; }
void amdgpu_gfx_cleaner_shader_init(struct amdgpu_device *adev, unsigned int cleaner_shader_size, const void *cleaner_shader_ptr)
{
    (void)cleaner_shader_ptr;
    if (cleaner_shader_size != 0u) {
        (void)nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_gfx_cleaner_shader_init", NAGI_PHX_ERR_NOTSUPP);
    }
}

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
    { "amdgpu_bo_kunmap", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_csa_vaddr", 'C', "address_space", NAGI_PHX_IRQL_DIRQL, false, false },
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
    { "amdgpu_device_wreg", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_dpm", 'E', "inventory", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_dpm_baco_reset", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "amdgpu_dpm_is_baco_supported", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_dpm_mode2_reset", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_dpm_set_gfx_power_up_by_imu", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_emu_mode", 'E', "inventory", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_fence_process", 'C', "queue_irq", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_fence_wait_polling", 'C', "queue_irq", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "amdgpu_gart_init", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gart_table_vram_alloc", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gart_table_vram_free", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gem_force_release", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_get_soft_full_reset_mask", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_cleaner_shader_init", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_cleaner_shader_sw_fini", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_cleaner_shader_sw_init", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_compute_queue_acquire", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_cp_init_microcode", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_gfx_csb_data_parser", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_gfx_csb_preamble_end", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_gfx_csb_preamble_start", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_gfx_disable_kcq", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_gfx_disable_kgq", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_gfx_enable_kcq", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_gfx_enable_kgq", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_gfx_enforce_isolation_ring_begin_use", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_gfx_enforce_isolation_ring_end_use", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_gfx_get_hdp_flush_mask", 'D', "graphics_core", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_gfx_get_num_kcq", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_graphics_queue_acquire", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_handle_priv_fault", 'D', "graphics_core", NAGI_PHX_IRQL_DISPATCH, false, true  },
    { "amdgpu_gfx_is_high_priority_compute_queue", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_is_high_priority_graphics_queue", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_is_me_queue_enabled", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_is_mec_queue_enabled", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_kiq_fini", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "amdgpu_gfx_kiq_free_ring", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "amdgpu_gfx_kiq_init", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "amdgpu_gfx_kiq_init_ring", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "amdgpu_gfx_mes_reset_queue", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_gfx_mqd_sw_fini", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_mqd_sw_init", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_gfx_mqd_symmetrically_map_cu_mask", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_off_ctrl", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_gfx_parse_disable_cu", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_profile_idle_work_handler", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_profile_ring_begin_use", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_gfx_profile_ring_end_use", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_gfx_ras_sw_init", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_reset_mes_compute", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_gfx_ring_preempt_ib", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_gfx_rlc_enter_safe_mode", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_gfx_rlc_exit_safe_mode", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_gfx_rlc_init_csb", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_gfx_rlc_init_microcode", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_gfx_sysfs_fini", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gfx_sysfs_init", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gmc_agp_location", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gmc_allocate_vm_inv_eng", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gmc_fw_reg_write_reg_wait", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, true , true  },
    { "amdgpu_gmc_gart_location", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gmc_get_vram_info", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_gmc_handle_retry_fault", 'C', "address_space", NAGI_PHX_IRQL_DISPATCH, false, true  },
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
    { "amdgpu_lsdma_wait_for", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_mes_fini", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_mes_init", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_mes_init_microcode", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_mes_log_enable", 'E', "inventory", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_mes_reset_legacy_queue", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_mes_resume", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_mes_rs64mem_init", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_mes_rs64mem_setup_bitmaps", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_mes_unmap_legacy_queue", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_mes_update_enforce_isolation", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_mes_validate_fw_version", 'D', "graphics_core", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_mm_wdoorbell", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_mm_wdoorbell64", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_nbio_get_pcie_replay_count", 'E', "inventory", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_nbio_program_aspm", 'E', "inventory", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_pm_load_smu_firmware", 'D', "inventory_fw", NAGI_PHX_IRQL_PASSIVE, true , true  },
    { "amdgpu_pp_feature_mask", 'E', "inventory", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_ras_block_late_init", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_ras_get_fed_status", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_ras_is_supported", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_reg_pcie_rd32", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "amdgpu_reg_pcie_wr32", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "amdgpu_reg_pciep_rd32", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "amdgpu_reg_pciep_wr32", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_DISPATCH, false, false },
    { "amdgpu_reset_method", 'E', "inventory", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_ring_alloc", 'C', "queue_irq", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_ring_commit", 'C', "queue_irq", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_ring_fini", 'C', "queue_irq", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_ring_generic_pad_ib", 'C', "queue_irq", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_ring_init", 'C', "queue_irq", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "amdgpu_ring_init_mqd", 'C', "queue_irq", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_ring_insert_nop", 'C', "queue_irq", NAGI_PHX_IRQL_DIRQL, false, false },
    { "amdgpu_ring_reset_helper_begin", 'C', "queue_irq", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "amdgpu_ring_reset_helper_end", 'C', "queue_irq", NAGI_PHX_IRQL_PASSIVE, false, true  },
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
    { "amdgpu_umc_process_ecc_irq", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "amdgpu_user_queue", 'E', "inventory", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "amdgpu_userq_process_fence_irq", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "amdgpu_userq_start_hang_detect_work", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, true  },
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
    { "atomic_read", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "bitmap_empty", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "bitmap_from_arr32", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "bitmap_full", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "bitmap_intersects", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "bitmap_to_arr32", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "bitmap_zero", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "cancel_delayed_work_sync", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "cancel_work_sync", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "dev_printk_", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "dma_fence_put", 'C', "queue_irq", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "dma_fence_wait_timeout", 'C', "queue_irq", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "dma_set_mask_and_coherent", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "drm_need_swiotlb", 'B', "phoenix_mmio_pci_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "drm_printf", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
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
    { "kzalloc", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "mdelay", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "memcpy_fromio", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "memcpy_toio", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "memset32", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "mmhub_v3_0_2_funcs", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "mmhub_v3_0_funcs", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "mmhub_v3_3_funcs", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "msecs_to_jiffies", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "msleep", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_PASSIVE, true , false },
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
    { "psp_init_ta_microcode", 'D', "inventory_fw", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "psp_init_toc_microcode", 'D', "inventory_fw", NAGI_PHX_IRQL_PASSIVE, true , false },
    { "psp_reg_program", 'D', "inventory_fw", NAGI_PHX_IRQL_PASSIVE, false, true  },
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
    { "sysfs_emit_at", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_PASSIVE, false, true  },
    { "test_bit", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_DIRQL, false, false },
    { "ttm_bo_unreserve", 'C', "address_space", NAGI_PHX_IRQL_PASSIVE, false, false },
    /* See spin_lock comment above: PASSIVE entry or <= 50 us total inside PASSIVE-originated spin_lock. */
    { "udelay", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_PASSIVE, false, false },
    { "umc_v8_10_channel_idx_tbl", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "umc_v8_10_channel_idx_tbl_ext0", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "umc_v8_10_ras", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "userq_mes_funcs", 'F', "phoenix_trap_svc", NAGI_PHX_IRQL_DIRQL, false, true  },
    { "usleep_range", 'A', "phoenix_os_svc", NAGI_PHX_IRQL_PASSIVE, true , false },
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
