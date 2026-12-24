/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Bucket D2: GFX 11.0.1, RLC, MQD, SDMA 6.0.1, MES 11.0, SMU 13.0.4, and GFXOFF Services
 * (owner: Graphics Core & Queue, ADR 0022).
 *
 * MES 11.0 packet builders use the upstream Linux v7.3 mes_v11_api_def.h structs directly
 * (no hand-typed dword offsets). Unimplemented runtime helpers fail-stop naming the symbol
 * and NEVER return false success (ADR 0021 line 72).
 */
#include "nagi_phx_internal.h"
#include "mes_v11_api_def.h"

/* ---- SMU 13.0.4 / GFXOFF / Mode 2 Reset (real compiled AMD smu_v13_0_4_ppt + smu_cmn MP1 mailbox) ---- */
int amdgpu_dpm_set_gfx_power_up_by_imu(struct amdgpu_device *adev)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    int rc;
    if (!a) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_dpm_set_gfx_power_up_by_imu", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (nagi_phx_hw_access_lost(a)) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    if (!a->smu.ppt_funcs || !a->smu.ppt_funcs->set_gfx_power_up_by_imu) {
        return nagi_phx_record_trap(a, "amdgpu_dpm_set_gfx_power_up_by_imu", NAGI_PHX_ERR_NOTSUPP);
    }
    rc = a->smu.ppt_funcs->set_gfx_power_up_by_imu(&a->smu);
    if (rc != 0 || a->trapped) {
        nagi_phx_set_power_state(a, NAGI_PHX_GFX_POWER_UNKNOWN);
        adev->gfx.is_poweron = false;
        return a->trapped ? __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE) : rc;
    }
    nagi_phx_set_power_state(a, NAGI_PHX_GFX_POWER_ON);
    adev->gfx.is_poweron = true;
    return 0;
}

int amdgpu_dpm_mode2_reset(struct amdgpu_device *adev)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    int rc;
    if (!a) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_dpm_mode2_reset", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (nagi_phx_hw_access_lost(a)) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    if (!a->smu.ppt_funcs || !a->smu.ppt_funcs->mode2_reset) {
        return nagi_phx_record_trap(a, "amdgpu_dpm_mode2_reset", NAGI_PHX_ERR_NOTSUPP);
    }
    nagi_phx_set_power_state(a, NAGI_PHX_GFX_POWER_RESETTING);
    adev->gfx.is_poweron = false;
    rc = a->smu.ppt_funcs->mode2_reset(&a->smu);
    nagi_phx_set_power_state(a, NAGI_PHX_GFX_POWER_UNKNOWN);
    adev->gfx.is_poweron = false;
    if (a->trapped) {
        return __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
    }
    return rc;
}

static int phx_gfx_off_ctrl_impl(NagiPhxAdapter *a, bool enable)
{
    int rc = NAGI_PHX_OK;
    uint32_t before_traps;
    if (!a) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_require_irql(a, "amdgpu_gfx_off_ctrl", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    if (!a->smu.ppt_funcs || !a->smu.ppt_funcs->gfx_off_control) {
        return nagi_phx_record_trap(a, "amdgpu_gfx_off_ctrl", NAGI_PHX_ERR_NOTSUPP);
    }
    /* PASSIVE-level serialization across concurrent GFXOFF consumers (never holds spinlock across SMU).
     * Uses stack-local trap_count snapshot and return value so concurrent callers never race on last_error. */
    while (__atomic_exchange_n(&a->gfxoff_busy, 1u, __ATOMIC_ACQUIRE) != 0u) {
        if (a->ops.sleep_ms) {
            a->ops.sleep_ms(a->ops.ctx, 1u);
        } else {
            __asm__ __volatile__("pause" : : : "memory");
        }
    }
    /* ADR 0022: enforce zero-MMIO fence on BOTH public nagi_phx_gfx_off_control AND internal
     * amdgpu_gfx_off_ctrl callbacks when unstarted, in D3/HIBERNATE, S0ix, or RESETTING. */
    if (!a->started || nagi_phx_hw_access_lost(a) ||
        (nagi_phx_get_power_state(a) != NAGI_PHX_GFX_POWER_ON &&
         nagi_phx_get_power_state(a) != NAGI_PHX_GFX_POWER_GFXOFF)) {
        __atomic_store_n(&a->gfxoff_busy, 0u, __ATOMIC_RELEASE);
        return NAGI_PHX_ERR_NOT_READY;
    }
    before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
    if (!enable) {
        if (a->gfxoff_refcount == 0u) {
            rc = a->smu.ppt_funcs->gfx_off_control(&a->smu, false);
            if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
                rc = __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
            }
            if (rc != 0) {
                __atomic_store_n(&a->last_error, rc, __ATOMIC_RELEASE);
                __atomic_store_n(&a->gfxoff_busy, 0u, __ATOMIC_RELEASE);
                return rc;
            }
            if (nagi_phx_get_power_state(a) == NAGI_PHX_GFX_POWER_GFXOFF) {
                nagi_phx_set_power_state(a, NAGI_PHX_GFX_POWER_ON);
                a->adev.gfx.is_poweron = true;
            }
        }
        a->gfxoff_refcount++;
        rc = NAGI_PHX_OK;
    } else {
        if (a->gfxoff_refcount == 0u) {
            __atomic_store_n(&a->gfxoff_busy, 0u, __ATOMIC_RELEASE);
            return nagi_phx_record_trap(a, "amdgpu_gfx_off_ctrl", NAGI_PHX_ERR_INVALID);
        }
        if (a->gfxoff_refcount == 1u) {
            rc = a->smu.ppt_funcs->gfx_off_control(&a->smu, true);
            if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
                rc = __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
            }
            if (rc != 0) {
                __atomic_store_n(&a->last_error, rc, __ATOMIC_RELEASE);
                __atomic_store_n(&a->gfxoff_busy, 0u, __ATOMIC_RELEASE);
                return rc; /* Keep gfxoff_refcount == 1 so caller can retry without underflow! */
            }
            a->gfxoff_refcount = 0u;
            if (nagi_phx_get_power_state(a) == NAGI_PHX_GFX_POWER_ON) {
                nagi_phx_set_power_state(a, NAGI_PHX_GFX_POWER_GFXOFF);
                a->adev.gfx.is_poweron = false;
            }
        } else {
            a->gfxoff_refcount--;
        }
        rc = NAGI_PHX_OK;
    }
    __atomic_store_n(&a->gfxoff_busy, 0u, __ATOMIC_RELEASE);
    return rc;
}

void amdgpu_gfx_off_ctrl(struct amdgpu_device *adev, bool enable)
{
    (void)phx_gfx_off_ctrl_impl(nagi_phx_from_adev(adev), enable);
}

int amdgpu_in_reset(struct amdgpu_device *adev)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    return (a && nagi_phx_get_power_state(a) == NAGI_PHX_GFX_POWER_RESETTING) ? 1 : 0;
}

ssize_t amdgpu_get_soft_full_reset_mask(struct amdgpu_ring *ring)
{
    (void)ring;
    return 0;
}

int amdgpu_lsdma_wait_for(struct amdgpu_device *adev, u32 reg_index, u32 reg_val, u32 mask)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    u32 timeout, before_traps;
    if (!a) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_lsdma_wait_for", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (!a->ops.stall_us) {
        return nagi_phx_record_trap(a, "amdgpu_lsdma_wait_for", NAGI_PHX_ERR_NOTSUPP);
    }
    before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
    timeout = adev->usec_timeout ? adev->usec_timeout : 100000u;
    for (u32 i = 0; i < timeout; i++) {
        u32 v = amdgpu_device_rreg(adev, reg_index, 0u);
        if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
            return __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
        }
        if ((v & mask) == (reg_val & mask)) {
            return 0;
        }
        a->ops.stall_us(a->ops.ctx, 1u);
    }
    return -ETIME;
}

/* ---- GFX / RLC / MQD helpers ---- */
void amdgpu_init_rlc_reg_funcs(struct amdgpu_device *adev)
{
    (void)adev;
}

int amdgpu_gfx_rlc_init_microcode(struct amdgpu_device *adev, uint16_t version_major, uint16_t version_minor)
{
    (void)version_major;
    (void)version_minor;
    return nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_gfx_rlc_init_microcode", NAGI_PHX_ERR_NOTSUPP);
}

int amdgpu_gfx_rlc_init_csb(struct amdgpu_device *adev)
{
    return nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_gfx_rlc_init_csb", NAGI_PHX_ERR_NOTSUPP);
}

void amdgpu_gfx_rlc_enter_safe_mode(struct amdgpu_device *adev, int xcc_id)
{
    (void)xcc_id;
    (void)nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_gfx_rlc_enter_safe_mode", NAGI_PHX_ERR_NOTSUPP);
}

void amdgpu_gfx_rlc_exit_safe_mode(struct amdgpu_device *adev, int xcc_id)
{
    (void)xcc_id;
    (void)nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_gfx_rlc_exit_safe_mode", NAGI_PHX_ERR_NOTSUPP);
}

void amdgpu_gfx_cp_init_microcode(struct amdgpu_device *adev, uint32_t ucode_id)
{
    (void)ucode_id;
    (void)nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_gfx_cp_init_microcode", NAGI_PHX_ERR_NOTSUPP);
}

int amdgpu_gfx_mqd_sw_init(struct amdgpu_device *adev, unsigned mqd_size, int xcc_id)
{
    (void)mqd_size;
    (void)xcc_id;
    return nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_gfx_mqd_sw_init", NAGI_PHX_ERR_NOTSUPP);
}

void amdgpu_gfx_mqd_sw_fini(struct amdgpu_device *adev, int xcc_id)
{
    (void)adev;
    (void)xcc_id;
}

/* Exact bounded Linux v7.3 amdgpu_gfx.c:532-579 WGP-paired symmetric CU mask mapper. */
void amdgpu_gfx_mqd_symmetrically_map_cu_mask(struct amdgpu_device *adev, const uint32_t *cu_mask,
                                              uint32_t cu_mask_count, uint32_t *se_mask)
{
    uint32_t cu_per_sh[8][4];
    uint32_t max_se, max_sh, cu_inc, en_mask, num_xcc, inc, bit_idx;
    int xcc_inst;
    bool wgp_mode_req;
    if (!adev || !cu_mask || !se_mask || cu_mask_count == 0u) {
        return;
    }
    max_se = adev->gfx.config.max_shader_engines;
    max_sh = adev->gfx.config.max_sh_per_se;
    if (max_se > 8u) {
        max_se = 8u;
    }
    if (max_sh > 4u) {
        max_sh = 4u;
    }
    memset(cu_per_sh, 0, sizeof(cu_per_sh));
    xcc_inst = ffs((int)adev->gfx.xcc_mask) - 1;
    if (xcc_inst < 0 || xcc_inst >= AMDGPU_MAX_GC_INSTANCES) {
        xcc_inst = 0;
    }
    num_xcc = (uint32_t)hweight16(adev->gfx.xcc_mask);
    if (num_xcc == 0u) {
        num_xcc = 1u;
    }
    wgp_mode_req = (amdgpu_ip_version(adev, GC_HWIP, 0) >= IP_VERSION(10, 0, 0));
    cu_inc = wgp_mode_req ? 2u : 1u;
    en_mask = wgp_mode_req ? 0x3u : 0x1u;
    inc = cu_inc * num_xcc;

    for (uint32_t se = 0; se < max_se; se++) {
        se_mask[se] = 0u;
        for (uint32_t sh = 0; sh < max_sh; sh++) {
            uint32_t bm_sh = sh + (se / 4u) * 2u;
            if (bm_sh < 4u) {
                cu_per_sh[se][sh] = (uint32_t)hweight32(adev->gfx.cu_info.bitmap[xcc_inst][se % 4u][bm_sh]);
            }
        }
    }
    bit_idx = 0u;
    for (uint32_t cu = 0u; cu < 16u; cu += cu_inc) {
        for (uint32_t sh = 0u; sh < max_sh; sh++) {
            for (uint32_t se = 0u; se < max_se; se++) {
                if (cu_per_sh[se][sh] > cu) {
                    uint32_t word = bit_idx / 32u;
                    if (word < cu_mask_count && ((cu_mask[word] & (1u << (bit_idx % 32u))) != 0u)) {
                        uint32_t shift = cu + sh * 16u;
                        if (shift < 32u) {
                            se_mask[se] |= (en_mask << shift);
                        }
                    }
                    bit_idx += inc;
                    if ((uint64_t)bit_idx >= (uint64_t)cu_mask_count * 32ULL) {
                        return;
                    }
                }
            }
        }
    }
}

void amdgpu_gfx_parse_disable_cu(struct amdgpu_device *adev, unsigned int *mask,
                                 unsigned int max_se, unsigned int max_sh)
{
    (void)adev;
    if (mask) {
        memset(mask, 0, sizeof(unsigned int) * max_se * max_sh);
    }
}

int amdgpu_gfx_get_num_kcq(struct amdgpu_device *adev)
{
    (void)adev;
    return 1;
}

void amdgpu_gfx_graphics_queue_acquire(struct amdgpu_device *adev)
{
    if (adev) {
        adev->gfx.me.num_me = 1u;
        adev->gfx.me.num_pipe_per_me = 1u;
        adev->gfx.me.num_queue_per_pipe = 1u;
    }
}

void amdgpu_gfx_compute_queue_acquire(struct amdgpu_device *adev)
{
    if (adev) {
        adev->gfx.mec.num_mec = 1u;
        adev->gfx.mec.num_pipe_per_mec = 1u;
        adev->gfx.mec.num_queue_per_pipe = 1u;
    }
}

bool amdgpu_gfx_is_me_queue_enabled(struct amdgpu_device *adev, int me, int pipe, int queue)
{
    (void)adev;
    return (me == 0 && pipe == 0 && queue == 0);
}

bool amdgpu_gfx_is_mec_queue_enabled(struct amdgpu_device *adev, int xcc_id, int mec, int pipe, int queue)
{
    (void)adev;
    (void)xcc_id;
    return (mec == 0 && pipe == 0 && queue == 0);
}

bool amdgpu_gfx_is_high_priority_graphics_queue(struct amdgpu_device *adev, struct amdgpu_ring *ring)
{
    (void)adev;
    (void)ring;
    return false;
}

bool amdgpu_gfx_is_high_priority_compute_queue(struct amdgpu_device *adev, struct amdgpu_ring *ring)
{
    (void)adev;
    (void)ring;
    return false;
}

int amdgpu_gfx_enable_kgq(struct amdgpu_device *adev, int xcc_id)
{
    (void)xcc_id;
    return nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_gfx_enable_kgq", NAGI_PHX_ERR_NOTSUPP);
}

int amdgpu_gfx_disable_kgq(struct amdgpu_device *adev, int xcc_id)
{
    (void)xcc_id;
    return nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_gfx_disable_kgq", NAGI_PHX_ERR_NOTSUPP);
}

int amdgpu_gfx_enable_kcq(struct amdgpu_device *adev, int xcc_id)
{
    (void)xcc_id;
    return nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_gfx_enable_kcq", NAGI_PHX_ERR_NOTSUPP);
}

int amdgpu_gfx_disable_kcq(struct amdgpu_device *adev, int xcc_id)
{
    (void)xcc_id;
    return nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_gfx_disable_kcq", NAGI_PHX_ERR_NOTSUPP);
}

/* Exact Linux v7.3 amdgpu_gfx.c:1364-1396 per-ring HDP flush mask & engine selector. */
void amdgpu_gfx_get_hdp_flush_mask(struct amdgpu_ring *ring,
                                   uint32_t *ref_and_mask, uint32_t *reg_mem_engine)
{
    const struct nbio_hdp_flush_reg *nbio_hf_reg;
    if (!ring || !ring->adev || !ring->funcs || !ring->adev->nbio.hdp_flush_reg ||
        !ref_and_mask || !reg_mem_engine) {
        return;
    }
    nbio_hf_reg = ring->adev->nbio.hdp_flush_reg;
    switch (ring->funcs->type) {
    case AMDGPU_RING_TYPE_GFX:
        *ref_and_mask = nbio_hf_reg->ref_and_mask_cp0 << ring->pipe;
        *reg_mem_engine = 1u; /* PFP */
        break;
    case AMDGPU_RING_TYPE_COMPUTE:
        *ref_and_mask = nbio_hf_reg->ref_and_mask_cp2 << ring->pipe;
        *reg_mem_engine = 0u;
        break;
    case AMDGPU_RING_TYPE_MES:
        *ref_and_mask = nbio_hf_reg->ref_and_mask_cp8;
        *reg_mem_engine = 0u;
        break;
    case AMDGPU_RING_TYPE_KIQ:
        *ref_and_mask = nbio_hf_reg->ref_and_mask_cp9;
        *reg_mem_engine = 0u;
        break;
    default:
        (void)nagi_phx_record_trap(nagi_phx_from_adev(ring->adev),
                                   "amdgpu_gfx_get_hdp_flush_mask", NAGI_PHX_ERR_NOTSUPP);
        break;
    }
}

u32 amdgpu_gfx_csb_preamble_start(u32 *buffer)
{
    (void)buffer;
    (void)nagi_phx_record_trap(nagi_phx_scope_current(), "amdgpu_gfx_csb_preamble_start", NAGI_PHX_ERR_NOTSUPP);
    return 0u;
}
u32 amdgpu_gfx_csb_data_parser(struct amdgpu_device *adev, u32 *buffer, u32 count)
{
    (void)buffer;
    (void)count;
    (void)nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_gfx_csb_data_parser", NAGI_PHX_ERR_NOTSUPP);
    return 0u;
}
void amdgpu_gfx_csb_preamble_end(u32 *buffer, u32 count)
{
    (void)buffer;
    (void)count;
    (void)nagi_phx_record_trap(nagi_phx_scope_current(), "amdgpu_gfx_csb_preamble_end", NAGI_PHX_ERR_NOTSUPP);
}
void amdgpu_gfx_handle_priv_fault(struct amdgpu_device *adev, struct amdgpu_iv_entry *entry,
                                  u8 me_id, u8 pipe_id, u8 queue_id)
{
    (void)entry;
    (void)me_id;
    (void)pipe_id;
    (void)queue_id;
    (void)nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_gfx_handle_priv_fault", NAGI_PHX_ERR_IO);
}

int amdgpu_gfx_ring_preempt_ib(struct amdgpu_ring *ring)
{
    NagiPhxAdapter *a = (ring && ring->adev) ? nagi_phx_from_adev(ring->adev) : NULL;
    return nagi_phx_record_trap(a, "amdgpu_gfx_ring_preempt_ib", NAGI_PHX_ERR_NOTSUPP);
}

int amdgpu_gfx_mes_reset_queue(struct amdgpu_ring *ring, unsigned int vmid,
                               struct amdgpu_fence *timedout_fence, bool use_mmio)
{
    NagiPhxAdapter *a = (ring && ring->adev) ? nagi_phx_from_adev(ring->adev) : NULL;
    (void)vmid;
    (void)timedout_fence;
    (void)use_mmio;
    return nagi_phx_record_trap(a, "amdgpu_gfx_mes_reset_queue", NAGI_PHX_ERR_NOTSUPP);
}

int amdgpu_gfx_reset_mes_compute(struct amdgpu_device *adev, struct amdgpu_ring *ring,
                                 struct amdgpu_fence *guilty_fence,
                                 struct amdgpu_usermode_queue *uq,
                                 unsigned int *hung_queue_count,
                                 void *faulty_queue_input)
{
    (void)ring;
    (void)guilty_fence;
    (void)uq;
    (void)hung_queue_count;
    (void)faulty_queue_input;
    return nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_gfx_reset_mes_compute", NAGI_PHX_ERR_NOTSUPP);
}

/* ---- SDMA 6.0.1 single-instance helpers ---- */
int amdgpu_sdma_init_microcode(struct amdgpu_device *adev, u32 instance, bool duplicate)
{
    (void)duplicate;
    if (!adev || instance > 0u) {
        return -EINVAL;
    }
    return nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_sdma_init_microcode", NAGI_PHX_ERR_NOTSUPP);
}

void amdgpu_sdma_destroy_inst_ctx(struct amdgpu_device *adev, bool duplicate)
{
    (void)adev;
    (void)duplicate;
}

uint64_t amdgpu_sdma_get_csa_mc_addr(struct amdgpu_ring *ring, unsigned vmid)
{
    (void)ring;
    (void)vmid;
    return 0ULL;
}

int amdgpu_sdma_get_index_from_ring(struct amdgpu_ring *ring, uint32_t *index)
{
    if (!ring || !index) {
        return -EINVAL;
    }
    *index = 0u;
    return 0;
}

struct amdgpu_sdma_instance *amdgpu_sdma_get_instance_from_ring(struct amdgpu_ring *ring)
{
    if (!ring || !ring->adev) {
        return NULL;
    }
    return &ring->adev->sdma.instance[0];
}

void amdgpu_sdma_set_buffer_funcs_scheds(struct amdgpu_device *adev,
                                         const struct amdgpu_buffer_funcs *buffer_funcs)
{
    if (adev) {
        adev->mman.buffer_funcs = buffer_funcs;
    }
}

void amdgpu_sdma_set_vm_pte_scheds(struct amdgpu_device *adev,
                                   const struct amdgpu_vm_pte_funcs *vm_pte_funcs)
{
    if (adev) {
        adev->vm_manager.vm_pte_funcs = vm_pte_funcs;
    }
}

/* ---- MES 11.0 helpers (fail-closed traps until M5 runtime bring-up) ---- */
int amdgpu_mes_init(struct amdgpu_device *adev)
{
    return nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_mes_init", NAGI_PHX_ERR_NOTSUPP);
}

void amdgpu_mes_fini(struct amdgpu_device *adev) { (void)adev; }

int amdgpu_mes_init_microcode(struct amdgpu_device *adev, int pipe)
{
    (void)pipe;
    return nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_mes_init_microcode", NAGI_PHX_ERR_NOTSUPP);
}

int amdgpu_mes_resume(struct amdgpu_device *adev, u32 xcc_id)
{
    (void)xcc_id;
    return nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_mes_resume", NAGI_PHX_ERR_NOTSUPP);
}

int amdgpu_mes_rs64mem_init(struct amdgpu_mes *mes)
{
    NagiPhxAdapter *a = (mes && mes->adev) ? nagi_phx_from_adev(mes->adev) : NULL;
    return nagi_phx_record_trap(a, "amdgpu_mes_rs64mem_init", NAGI_PHX_ERR_NOTSUPP);
}

int amdgpu_mes_rs64mem_setup_bitmaps(struct amdgpu_mes *mes)
{
    NagiPhxAdapter *a = (mes && mes->adev) ? nagi_phx_from_adev(mes->adev) : NULL;
    return nagi_phx_record_trap(a, "amdgpu_mes_rs64mem_setup_bitmaps", NAGI_PHX_ERR_NOTSUPP);
}

void amdgpu_mes_validate_fw_version(struct amdgpu_device *adev) { (void)adev; }

int amdgpu_mes_unmap_legacy_queue(struct amdgpu_device *adev, struct amdgpu_ring *ring,
                                  enum amdgpu_unmap_queues_action action,
                                  u64 gpu_addr, u64 seq, uint32_t xcc_id)
{
    (void)ring;
    (void)action;
    (void)gpu_addr;
    (void)seq;
    (void)xcc_id;
    return nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_mes_unmap_legacy_queue", NAGI_PHX_ERR_NOTSUPP);
}

int amdgpu_mes_reset_legacy_queue(struct amdgpu_device *adev, struct amdgpu_ring *ring,
                                  unsigned int vmid, bool use_mmio, uint32_t xcc_id)
{
    (void)ring;
    (void)vmid;
    (void)use_mmio;
    (void)xcc_id;
    return nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_mes_reset_legacy_queue", NAGI_PHX_ERR_NOTSUPP);
}

int amdgpu_mes_update_enforce_isolation(struct amdgpu_device *adev)
{
    return nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_mes_update_enforce_isolation", NAGI_PHX_ERR_NOTSUPP);
}

/* ---- Public MES 11.0 256-byte packet builders using real Linux v7.3 mes_v11_api_def.h ---- */
_Static_assert(sizeof(union MESAPI__ADD_QUEUE) == 256u, "MESAPI__ADD_QUEUE must be 256 bytes");
_Static_assert(sizeof(union MESAPI__REMOVE_QUEUE) == 256u, "MESAPI__REMOVE_QUEUE must be 256 bytes");
_Static_assert(sizeof(union MESAPI__RESET) == 256u, "MESAPI__RESET must be 256 bytes");

int nagi_phx_queue_mes_build_map_legacy(const NagiPhxMesLegacyQueue *q,
                                        uint32_t out_dwords[64])
{
    union MESAPI__ADD_QUEUE pkt;
    if (!q || !out_dwords || q->queue_type > 2u || q->mqd_mc_addr == 0ULL || q->wptr_mc_addr == 0ULL) {
        return NAGI_PHX_ERR_INVALID;
    }
    memset(&pkt, 0, sizeof(pkt));
    pkt.header.type = MES_API_TYPE_SCHEDULER;
    pkt.header.opcode = MES_SCH_API_ADD_QUEUE;
    pkt.header.dwsize = API_FRAME_SIZE_IN_DWORDS;
    pkt.doorbell_offset = q->doorbell_off;
    pkt.mqd_addr = q->mqd_mc_addr;
    pkt.wptr_addr = q->wptr_mc_addr;
    pkt.queue_type = (enum MES_QUEUE_TYPE)q->queue_type;
    pkt.pipe_id = q->pipe_id;
    pkt.queue_id = q->queue_id;
    pkt.map_legacy_kq = 1u;
    memcpy(out_dwords, pkt.max_dwords_in_api, sizeof(pkt));
    return NAGI_PHX_OK;
}

int nagi_phx_queue_mes_build_unmap_legacy(const NagiPhxMesLegacyQueue *q,
                                          uint32_t out_dwords[64])
{
    union MESAPI__REMOVE_QUEUE pkt;
    if (!q || !out_dwords || q->queue_type > 2u) {
        return NAGI_PHX_ERR_INVALID;
    }
    memset(&pkt, 0, sizeof(pkt));
    pkt.header.type = MES_API_TYPE_SCHEDULER;
    pkt.header.opcode = MES_SCH_API_REMOVE_QUEUE;
    pkt.header.dwsize = API_FRAME_SIZE_IN_DWORDS;
    pkt.doorbell_offset = q->doorbell_off;
    pkt.gang_context_addr = 0ULL;
    pkt.pipe_id = q->pipe_id;
    pkt.queue_id = q->queue_id;
    pkt.unmap_legacy_queue = 1u;
    pkt.queue_type = (enum MES_QUEUE_TYPE)q->queue_type;
    /* Exact mes_v11_0.c:773-780 condition: unmap_legacy_queue stays 1, and
     * remove_queue_after_reset is ALSO set when action is RESET_QUEUES and
     * (sched_version & AMDGPU_MES_VERSION_MASK) >= 0x60 (mask = 0xFFF, amdgpu_mes.h:40). */
    if (q->is_reset_action && (q->sched_version & 0xFFFu) >= 0x60u) {
        pkt.remove_queue_after_reset = 1u;
    }
    memcpy(out_dwords, pkt.max_dwords_in_api, sizeof(pkt));
    return NAGI_PHX_OK;
}

int nagi_phx_queue_mes_build_reset_legacy(const NagiPhxMesLegacyQueue *q,
                                          uint32_t out_dwords[64])
{
    union MESAPI__RESET pkt;
    if (!q || !out_dwords || q->queue_type > 2u) {
        return NAGI_PHX_ERR_INVALID;
    }
    memset(&pkt, 0, sizeof(pkt));
    pkt.header.type = MES_API_TYPE_SCHEDULER;
    pkt.header.opcode = MES_SCH_API_RESET;
    pkt.header.dwsize = API_FRAME_SIZE_IN_DWORDS;
    pkt.queue_type = (enum MES_QUEUE_TYPE)q->queue_type;
    if (q->queue_type == 0u) {
        /* Exact mes_v11_0.c:1084-1094 GFX legacy reset requires pipe/queue/vmid(0..7)/mqd/doorbell/wptr _lp fields. */
        if (q->vmid > 7u || q->mqd_mc_addr == 0ULL || q->wptr_mc_addr == 0ULL) {
            return NAGI_PHX_ERR_INVALID;
        }
        pkt.reset_legacy_gfx = 1u;
        pkt.pipe_id_lp = q->pipe_id;
        pkt.queue_id_lp = q->queue_id;
        pkt.vmid_id_lp = q->vmid;
        pkt.mqd_mc_addr_lp = q->mqd_mc_addr;
        pkt.doorbell_offset_lp = q->doorbell_off;
        pkt.wptr_addr_lp = q->wptr_mc_addr;
    } else {
        pkt.reset_queue_only = 1u;
        pkt.doorbell_offset = q->doorbell_off;
    }
    memcpy(out_dwords, pkt.max_dwords_in_api, sizeof(pkt));
    return NAGI_PHX_OK;
}

/* ---- Public Graphics Core Power & GFXOFF Boundary API ---- */
int nagi_phx_gfx_set_power_state(NagiPhxAdapter *adapter, NagiPhxGfxPowerState state)
{
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC ||
        (uint32_t)state > (uint32_t)NAGI_PHX_GFX_POWER_RESETTING) {
        return NAGI_PHX_ERR_INVALID;
    }
    nagi_phx_set_power_state(adapter, state);
    adapter->adev.gfx.is_poweron = (state == NAGI_PHX_GFX_POWER_ON);
    return NAGI_PHX_OK;
}

int nagi_phx_gfx_check_readable(const NagiPhxAdapter *adapter)
{
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (nagi_phx_get_power_state(adapter) != NAGI_PHX_GFX_POWER_ON) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    return NAGI_PHX_OK;
}

int nagi_phx_gfx_off_control(NagiPhxAdapter *adapter, bool enable_gfxoff)
{
    int rc;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_require_irql(adapter, "nagi_phx_gfx_off_control", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    if (!adapter->started ||
        (nagi_phx_get_power_state(adapter) != NAGI_PHX_GFX_POWER_ON &&
         nagi_phx_get_power_state(adapter) != NAGI_PHX_GFX_POWER_GFXOFF)) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    rc = phx_gfx_off_ctrl_impl(adapter, enable_gfxoff);
    nagi_phx_scope_leave(adapter);
    return rc;
}
