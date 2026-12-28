/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Bucket D2: VCN 4.0.2 Unified-Ring, SMU Power-Gating, Direct-Job, and Compat Services
 * (P013 Milestone V1a, ADR 0022).
 *
 * Verified against Linux v7.3 (c03c1a14507d):
 *   - vcn_v2_0.c:1722-1790 (VCN unified/enc ring packet emitters)
 *   - smu_v13_0_4_ppsmc.h:59-60, smu_v13_0_4_ppt.c:81-82, smu_v13_0.c:2182-2201
 *     (PPSMC_MSG_PowerDownVcn = 0x06, PPSMC_MSG_PowerUpVcn = 0x07, param = inst = 0)
 *   - amdgpu_device.c:1138-1170 (amdgpu_device_wait_on_rreg)
 */
#define SWSMU_CODE_LAYER_L2
#include "nagi_phx_internal.h"
#include "smu_cmn.h"
#include "amdgpu_job.h"

/* ---- VCN 2.0+ Unified / Encode Ring Packet Emitters (Linux v7.3 vcn_v2_0.c:1722-1790, DIRQL-safe) ---- */
void vcn_v2_0_enc_ring_emit_fence(struct amdgpu_ring *ring, u64 addr, u64 seq, unsigned flags)
{
    (void)flags;
    if (!ring || !ring->ring) {
        return;
    }
    amdgpu_ring_write(ring, VCN_ENC_CMD_FENCE);
    amdgpu_ring_write(ring, lower_32_bits(addr));
    amdgpu_ring_write(ring, upper_32_bits(addr));
    amdgpu_ring_write(ring, (u32)seq);
    amdgpu_ring_write(ring, VCN_ENC_CMD_TRAP);
}

void vcn_v2_0_enc_ring_insert_end(struct amdgpu_ring *ring)
{
    if (!ring || !ring->ring) {
        return;
    }
    amdgpu_ring_write(ring, VCN_ENC_CMD_END);
}

void vcn_v2_0_enc_ring_emit_ib(struct amdgpu_ring *ring,
                               struct amdgpu_job *job,
                               struct amdgpu_ib *ib,
                               uint32_t flags)
{
    unsigned vmid = job ? job->vmid : 0u;
    (void)flags;
    if (!ring || !ring->ring || !ib) {
        return;
    }
    amdgpu_ring_write(ring, VCN_ENC_CMD_IB);
    amdgpu_ring_write(ring, vmid);
    amdgpu_ring_write(ring, lower_32_bits(ib->gpu_addr));
    amdgpu_ring_write(ring, upper_32_bits(ib->gpu_addr));
    amdgpu_ring_write(ring, ib->length_dw);
}

void vcn_v2_0_enc_ring_emit_reg_wait(struct amdgpu_ring *ring, uint32_t reg,
                                     uint32_t val, uint32_t mask)
{
    if (!ring || !ring->ring) {
        return;
    }
    amdgpu_ring_write(ring, VCN_ENC_CMD_REG_WAIT);
    amdgpu_ring_write(ring, reg << 2);
    amdgpu_ring_write(ring, mask);
    amdgpu_ring_write(ring, val);
}

void vcn_v2_0_enc_ring_emit_vm_flush(struct amdgpu_ring *ring,
                                     unsigned int vmid, uint64_t pd_addr)
{
    struct amdgpu_vmhub *hub;
    if (!ring || !ring->adev || ring->vm_hub >= AMDGPU_MAX_VMHUBS) {
        return;
    }
    hub = &ring->adev->vmhub[ring->vm_hub];
    pd_addr = amdgpu_gmc_emit_flush_gpu_tlb(ring, vmid, pd_addr);
    vcn_v2_0_enc_ring_emit_reg_wait(ring,
                                    hub->ctx0_ptb_addr_lo32 + vmid * hub->ctx_addr_distance,
                                    lower_32_bits(pd_addr),
                                    0xFFFFFFFFu);
}

void vcn_v2_0_enc_ring_emit_wreg(struct amdgpu_ring *ring, uint32_t reg, uint32_t val)
{
    if (!ring || !ring->ring) {
        return;
    }
    amdgpu_ring_write(ring, VCN_ENC_CMD_REG_WRITE);
    amdgpu_ring_write(ring, reg << 2);
    amdgpu_ring_write(ring, val);
}

/* ---- Register Poll Helper (Linux v7.3 amdgpu_device.c:1138-1170) ---- */
uint32_t amdgpu_device_wait_on_rreg(struct amdgpu_device *adev, uint32_t inst,
                                    uint32_t reg_addr, char reg_name[],
                                    uint32_t expected_value, uint32_t mask)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    uint32_t timeout, elapsed_us, before_traps, val;
    bool passive;
    (void)inst;
    (void)reg_name;

    if (!a) {
        return (uint32_t)(-EINVAL);
    }
    if (nagi_phx_hw_access_lost(a)) {
        return (uint32_t)(-EIO);
    }
    before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
    timeout = adev->usec_timeout ? adev->usec_timeout : 100000u;
    passive = (nagi_phx_current_irql(a) == NAGI_PHX_IRQL_PASSIVE);
    elapsed_us = 0u;

    for (;;) {
        val = amdgpu_device_rreg(adev, reg_addr, 0u);
        if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps ||
            nagi_phx_hw_access_lost(a)) {
            return (uint32_t)(-EIO);
        }
        if ((val & mask) == expected_value) {
            return 0u;
        }
        if (elapsed_us >= timeout) {
            break;
        }
        if (elapsed_us < 50u || !passive || !a->ops.sleep_ms) {
            if (!passive && elapsed_us >= 50u) {
                break;
            }
            if (a->ops.stall_us) {
                a->ops.stall_us(a->ops.ctx, 1u);
                elapsed_us += 1u;
            } else if (passive && a->ops.sleep_ms) {
                a->ops.sleep_ms(a->ops.ctx, 1u);
                elapsed_us += 1000u;
            } else {
                break;
            }
        } else {
            a->ops.sleep_ms(a->ops.ctx, 1u);
            elapsed_us += 1000u;
        }
    }
    return (uint32_t)(-ETIMEDOUT);
}

/* ---- VCN 4.0.2 SMU Power-Up / Power-Down (SMU 13.0.4: 0x07 / 0x06, param = 0) ---- */
int nagi_phx_vcn_power_up_smu(NagiPhxAdapter *a, int inst)
{
    uint32_t before_traps;
    int rc;

    if (!a || a->magic != NAGI_PHX_ADAPTER_MAGIC || inst != 0) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "nagi_phx_vcn_power_up_smu", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (nagi_phx_hw_access_lost(a) || nagi_phx_forward_op_blocked(a)) {
        a->pci_dev.vcn_dpm_err = NAGI_PHX_ERR_NOT_READY;
        return NAGI_PHX_ERR_NOT_READY;
    }
    if (a->vcn_powered_up) {
        a->pci_dev.vcn_dpm_err = 0;
        return NAGI_PHX_OK;
    }
    before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
    rc = smu_cmn_send_smc_msg_with_param(&a->smu, SMU_MSG_PowerUpVcn, (uint32_t)inst, NULL);
    if (rc == 0 && __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
        rc = nagi_phx_first_or_last_error(a);
    }
    if (rc != 0) {
        a->pci_dev.vcn_dpm_err = rc;
        return rc;
    }
    a->vcn_powered_up = true;
    a->pci_dev.vcn_dpm_err = 0;
    return NAGI_PHX_OK;
}

int nagi_phx_vcn_power_down_smu(NagiPhxAdapter *a, int inst)
{
    uint32_t before_traps;
    int rc;

    if (!a || a->magic != NAGI_PHX_ADAPTER_MAGIC || inst != 0) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "nagi_phx_vcn_power_down_smu", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (nagi_phx_hw_access_lost(a)) {
        a->pci_dev.vcn_dpm_err = NAGI_PHX_ERR_NOT_READY;
        return NAGI_PHX_ERR_NOT_READY;
    }
    if (!a->vcn_powered_up) {
        a->pci_dev.vcn_dpm_err = 0;
        return NAGI_PHX_OK;
    }
    before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
    rc = smu_cmn_send_smc_msg_with_param(&a->smu, SMU_MSG_PowerDownVcn, (uint32_t)inst, NULL);
    if (rc == 0 && __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
        rc = nagi_phx_first_or_last_error(a);
    }
    if (rc != 0) {
        a->pci_dev.vcn_dpm_err = rc;
        return rc;
    }
    a->vcn_powered_up = false;
    a->pci_dev.vcn_dpm_err = 0;
    return NAGI_PHX_OK;
}

void amdgpu_dpm_enable_vcn(struct amdgpu_device *adev, bool enable, int inst)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!a) {
        return;
    }
    if (enable) {
        if (nagi_phx_vcn_power_up_smu(a, inst) == NAGI_PHX_OK) {
            /* The VCN start resets both ring pointers. A start can run inside
             * begin_use after it waits for an idle callback already in flight. */
            __atomic_store_n(&a->vcn_rebase_pending, true, __ATOMIC_RELEASE);
        }
    } else {
        (void)nagi_phx_vcn_power_down_smu(a, inst);
    }
}

int amdgpu_dpm_switch_power_profile(struct amdgpu_device *adev,
                                    enum PP_SMC_POWER_PROFILE type,
                                    bool en)
{
    (void)adev;
    (void)type;
    (void)en;
    /* Phoenix APU SMU 13.0.4 uses autonomous VCN DPM without discrete workload profile masks. */
    return 0;
}

/* ---- Direct Kernel Job Submission for VCN IB Self-Tests ---- */
int amdgpu_job_alloc_with_ib(struct amdgpu_device *adev,
                             struct drm_sched_entity *entity, void *owner,
                             size_t size, enum amdgpu_ib_pool_type pool_type,
                             u64 k_job_id,
                             struct amdgpu_job **job)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    struct amdgpu_job *j;
    int rc;

    (void)entity;
    (void)owner;
    (void)k_job_id;
    if (!a || !job || size == 0u || size > (256u * 1024u)) {
        return -EINVAL;
    }
    *job = NULL;
    if (nagi_phx_require_irql(a, "amdgpu_job_alloc_with_ib", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    j = (struct amdgpu_job *)nagi_phx_alloc_for(a, sizeof(*j) + sizeof(struct amdgpu_ib),
                                                "amdgpu_job_alloc_with_ib");
    if (!j) {
        return -ENOMEM;
    }
    j->num_ibs = 1u;
    rc = amdgpu_ib_get(adev, NULL, (unsigned)size, pool_type, &j->ibs[0]);
    if (rc != 0) {
        kfree(j);
        return rc;
    }
    *job = j;
    return 0;
}

void amdgpu_job_free(struct amdgpu_job *job)
{
    if (!job) {
        return;
    }
    for (uint32_t i = 0u; i < job->num_ibs; i++) {
        if (job->ibs[i].sa_bo) {
            amdgpu_ib_free(&job->ibs[i], NULL);
        }
    }
    kfree(job);
}

int amdgpu_job_submit_direct(struct amdgpu_job *job, struct amdgpu_ring *ring,
                             struct dma_fence **fence)
{
    struct dma_fence *f = NULL;
    int rc;

    if (!job || !ring || job->num_ibs == 0u) {
        return -EINVAL;
    }
    rc = amdgpu_ib_schedule(ring, job->num_ibs, job->ibs, NULL, &f);
    if (rc != 0) {
        if (f) {
            dma_fence_put(f);
        }
        return rc;
    }
    /* Match Linux v7.3 amdgpu_job.c:262-270: attach job IB lifetime to fence f so the DMA BO
     * stays alive until f signals (zero DMA UAF), then free the host job struct immediately. */
    for (uint32_t i = 0u; i < job->num_ibs; i++) {
        amdgpu_ib_free(&job->ibs[i], f);
    }
    kfree(job);
    if (fence) {
        *fence = f;
    } else if (f) {
        dma_fence_put(f);
    }
    return 0;
}

/* ---- VCN DMA Quarantine (stop failure or hw_access_lost while VCN active) ---- */
void nagi_phx_quarantine_vcn_dma(NagiPhxAdapter *a)
{
    uint64_t tok;
    if (!a) {
        return;
    }
    for (int i = 0; i < a->adev.vcn.num_vcn_inst && i < AMDGPU_MAX_VCN_INSTANCES; i++) {
        if (a->adev.vcn.inst[i].vcpu_bo) {
            nagi_phx_quarantine_tracked_bo(a, a->adev.vcn.inst[i].vcpu_bo);
        }
        if (a->adev.vcn.inst[i].dpg_sram_bo) {
            nagi_phx_quarantine_tracked_bo(a, a->adev.vcn.inst[i].dpg_sram_bo);
        }
        if (a->adev.vcn.inst[i].ring_enc[0].ring_obj) {
            nagi_phx_quarantine_tracked_bo(a, a->adev.vcn.inst[i].ring_enc[0].ring_obj);
        }
    }
    tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
    a->wb_quarantined_mask |= a->wb_used_mask;
    __atomic_store_n(&a->same_boot_rebind_forbidden, true, __ATOMIC_RELEASE);
    a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
    nagi_phx_sync_journal_quarantine(a);
}

void amdgpu_vcn_handle_gate_failure(struct amdgpu_device *adev, int inst, int err)
{
    NagiPhxAdapter *a = adev ? nagi_phx_from_adev(adev) : NULL;
    char msg[96];
    if (!a) {
        return;
    }
    nagi_phx_quarantine_vcn_dma(a);
    __atomic_store_n(&a->last_error, (err < 0) ? err : NAGI_PHX_ERR_IO, __ATOMIC_RELEASE);
    (void)snprintf(msg, sizeof(msg), "vcn[%d]: idle gate failed rc=%d, quarantined", inst, err);
    nagi_phx_log(a, 2u, msg);
}

/* ---- DRM/DMI/Sysfs/RAS/Out-of-Scope Compat Helpers for vcn_v4_0.c & amdgpu_vcn.c ---- */
int drm_dev_enter(struct drm_device *dev, int *idx)
{
    if (idx) {
        *idx = 0;
    }
    if (!dev || !dev->dev) {
        return 0;
    }
    {
        NagiPhxAdapter *a = (NagiPhxAdapter *)(void *)dev->dev;
        if (a->magic != NAGI_PHX_ADAPTER_MAGIC) {
            return 0;
        }
        return nagi_phx_hw_access_lost(a) ? 0 : 1;
    }
}

void drm_dev_exit(int idx)
{
    (void)idx;
}

const char *dmi_get_system_info(int field)
{
    (void)field;
    return NULL; /* Steam Deck Vangogh 3.0.2 BIOS quirk is not applicable to Phoenix VCN 4.0.2 */
}

void *dev_get_drvdata(const struct device *dev)
{
    const NagiPhxAdapter *a = (const NagiPhxAdapter *)(const void *)dev;
    if (!a || a->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NULL;
    }
    return (void *)(uintptr_t)&a->adev.ddev;
}

int device_create_file(struct device *dev, const struct device_attribute *attr)
{
    (void)dev;
    (void)attr;
    return 0; /* No Linux sysfs on Windows */
}

void device_remove_file(struct device *dev, const struct device_attribute *attr)
{
    (void)dev;
    (void)attr;
}

int amdgpu_ras_register_ras_block(struct amdgpu_device *adev, struct amdgpu_ras_block_object *ras_block_obj)
{
    (void)ras_block_obj;
    if (adev && adev->ras_enabled != 0u) {
        return nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_ras_register_ras_block", NAGI_PHX_ERR_NOTSUPP);
    }
    return 0;
}

void amdgpu_ras_block_late_fini(struct amdgpu_device *adev, struct ras_common_if *ras_block)
{
    (void)ras_block;
    if (adev && adev->ras_enabled != 0u) {
        (void)nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_ras_block_late_fini", NAGI_PHX_ERR_NOTSUPP);
    }
}

atomic_t amdgpu_ras_in_intr = { 0 };

int amdgpu_ras_interrupt_dispatch(struct amdgpu_device *adev, struct ras_dispatch_if *info)
{
    (void)info;
    if (adev && adev->ras_enabled != 0u) {
        return nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_ras_interrupt_dispatch", NAGI_PHX_ERR_NOTSUPP);
    }
    return 0;
}

/* ---- Fail-closed traps for unreachable SR-IOV / DRM CS / Linux scheduler paths ---- */
int amdgpu_virt_alloc_mm_table(struct amdgpu_device *adev)
{
    return nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_virt_alloc_mm_table", NAGI_PHX_ERR_NOTSUPP);
}

void amdgpu_virt_free_mm_table(struct amdgpu_device *adev)
{
    (void)nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_virt_free_mm_table", NAGI_PHX_ERR_NOTSUPP);
}

int amdgpu_bo_kmap(struct amdgpu_bo *bo, void **ptr)
{
    (void)bo;
    if (ptr) {
        *ptr = NULL;
    }
    return nagi_phx_record_trap(nagi_phx_scope_current(), "amdgpu_bo_kmap", NAGI_PHX_ERR_NOTSUPP);
}

void amdgpu_bo_placement_from_domain(struct amdgpu_bo *abo, u32 domain)
{
    (void)abo;
    (void)domain;
    (void)nagi_phx_record_trap(nagi_phx_scope_current(), "amdgpu_bo_placement_from_domain", NAGI_PHX_ERR_NOTSUPP);
}

int ttm_bo_validate(struct ttm_buffer_object *bo, struct ttm_placement *placement,
                    struct ttm_operation_ctx *ctx)
{
    (void)bo;
    (void)placement;
    (void)ctx;
    return nagi_phx_record_trap(nagi_phx_scope_current(), "ttm_bo_validate", NAGI_PHX_ERR_NOTSUPP);
}

int amdgpu_cs_find_mapping(struct amdgpu_cs_parser *parser, uint64_t addr,
                           struct amdgpu_bo **bo, struct amdgpu_bo_va_mapping **map)
{
    (void)parser;
    (void)addr;
    if (bo) {
        *bo = NULL;
    }
    if (map) {
        *map = NULL;
    }
    return nagi_phx_record_trap(nagi_phx_scope_current(), "amdgpu_cs_find_mapping", NAGI_PHX_ERR_NOTSUPP);
}

struct dma_fence *amdgpu_ctx_get_fence(struct amdgpu_ctx *ctx, struct drm_sched_entity *entity, uint64_t seq)
{
    (void)ctx;
    (void)entity;
    (void)seq;
    (void)nagi_phx_record_trap(nagi_phx_scope_current(), "amdgpu_ctx_get_fence", NAGI_PHX_ERR_NOTSUPP);
    return NULL;
}

ssize_t amdgpu_show_reset_mask(char *buf, uint32_t supported_reset)
{
    (void)buf;
    (void)supported_reset;
    return nagi_phx_record_trap(nagi_phx_scope_current(), "amdgpu_show_reset_mask", NAGI_PHX_ERR_NOTSUPP);
}

void drm_sched_entity_modify_sched(struct drm_sched_entity *entity,
                                   struct drm_gpu_scheduler **sched_list,
                                   unsigned int num_sched_list)
{
    (void)entity;
    (void)sched_list;
    (void)num_sched_list;
    (void)nagi_phx_record_trap(nagi_phx_scope_current(), "drm_sched_entity_modify_sched", NAGI_PHX_ERR_NOTSUPP);
}

void drm_sched_wqueue_start(struct drm_gpu_scheduler *sched)
{
    (void)sched;
    (void)nagi_phx_record_trap(nagi_phx_scope_current(), "drm_sched_wqueue_start", NAGI_PHX_ERR_NOTSUPP);
}

void drm_sched_wqueue_stop(struct drm_gpu_scheduler *sched)
{
    (void)sched;
    (void)nagi_phx_record_trap(nagi_phx_scope_current(), "drm_sched_wqueue_stop", NAGI_PHX_ERR_NOTSUPP);
}

struct amdgpu_fence *amdgpu_ring_find_guilty_fence(struct amdgpu_ring *ring)
{
    NagiPhxAdapter *a = (ring && ring->adev) ? nagi_phx_from_adev(ring->adev) : NULL;
    (void)nagi_phx_record_trap(a, "amdgpu_ring_find_guilty_fence", NAGI_PHX_ERR_NOTSUPP);
    return NULL;
}

/* The producer owns the queue mutex during use, or the ring is still private
 * to startup. A new VCN start resets the hardware pointers and the old fence
 * positions no longer identify words in this ring. */
void nagi_phx_vcn_rebase(NagiPhxAdapter *a, struct amdgpu_ring *ring)
{
    unsigned idx = ring->idx;
    __atomic_store_n(&a->vcn_rebase_pending, false, __ATOMIC_RELEASE);
    ring->wptr_old = ring->wptr;
    if (idx >= AMDGPU_MAX_RINGS) {
        return;
    }
    __atomic_store_n(&a->ring_committed_wptr[idx], ring->wptr, __ATOMIC_RELEASE);
    __atomic_store_n(&a->ring_drained_wptr[idx], ring->wptr, __ATOMIC_RELEASE);
    __atomic_store_n(&a->ring_fenced_wptr[idx], ring->wptr, __ATOMIC_RELEASE);
    for (unsigned slot = 0u; slot < ARRAY_SIZE(a->ring_fence_wptr_seq[idx]); ++slot) {
        __atomic_store_n(&a->ring_fence_wptr_seq[idx][slot], 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&a->ring_fence_wptr_val[idx][slot], 0ULL, __ATOMIC_RELEASE);
    }
}

int nagi_phx_vcn_pin_locked(NagiPhxAdapter *a, struct amdgpu_ring *ring, bool *restarted)
{
    struct amdgpu_vcn_inst *inst;
    uint32_t before;
    bool rebase, trapped;

    if (!a || !ring || !ring->funcs || !ring->funcs->begin_use || !ring->funcs->end_use ||
        ring->me >= AMDGPU_MAX_VCN_INSTANCES) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    inst = &a->adev.vcn.inst[ring->me];
    if (nagi_phx_current_irql(a) != NAGI_PHX_IRQL_PASSIVE) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (nagi_phx_hw_access_lost(a) || nagi_phx_forward_op_blocked(a) ||
        __atomic_load_n(&a->same_boot_rebind_forbidden, __ATOMIC_ACQUIRE)) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    before = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
    ring->funcs->begin_use(ring);
    trapped = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before ||
              __atomic_load_n(&a->trapped, __ATOMIC_ACQUIRE);
    if (!a->vcn_powered_up || inst->cur_state != AMD_PG_STATE_UNGATE ||
        a->pci_dev.vcn_dpm_err != 0 || trapped || nagi_phx_hw_access_lost(a) ||
        __atomic_load_n(&a->same_boot_rebind_forbidden, __ATOMIC_ACQUIRE)) {
        int err = a->pci_dev.vcn_dpm_err;
        if (!err && trapped) {
            err = nagi_phx_first_or_last_error(a);
        }
        atomic_dec(&inst->total_submission_cnt);
        return err < 0 ? err : NAGI_PHX_ERR_IO;
    }
    /* Read the start indication after begin_use has synchronized the worker.
     * A reference acquired on a running queue must preserve active entries. */
    rebase = __atomic_load_n(&a->vcn_rebase_pending, __ATOMIC_ACQUIRE);
    if (rebase) {
        nagi_phx_vcn_rebase(a, ring);
    }
    if (restarted) {
        *restarted = rebase;
    }
    return NAGI_PHX_OK;
}

/* Public VCN context references require PASSIVE_LEVEL. */
int nagi_phx_vcn_context_acquire(NagiPhxAdapter *adapter)
{
    struct amdgpu_vcn_inst *vinst;
    struct amdgpu_ring *vring;
    int rc;

    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_require_irql(adapter, "nagi_phx_vcn_context_acquire", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    if (nagi_phx_hw_access_lost(adapter) || !adapter->started || !adapter->vcn_hw_started) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    vinst = &adapter->adev.vcn.inst[0];
    vring = &vinst->ring_enc[0];
    if (!vring->ring || !vring->funcs || !vring->funcs->begin_use) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    nagi_phx_mutex_lock_for(adapter, &adapter->queue_submit_mutex[NAGI_PHX_QUEUE_VCN]);
    if (nagi_phx_hw_access_lost(adapter) || !adapter->started || !adapter->vcn_hw_started) {
        nagi_phx_mutex_unlock_for(adapter, &adapter->queue_submit_mutex[NAGI_PHX_QUEUE_VCN]);
        nagi_phx_scope_leave(adapter);
        return NAGI_PHX_ERR_NOT_READY;
    }

    rc = nagi_phx_vcn_pin_locked(adapter, vring, NULL);
    nagi_phx_mutex_unlock_for(adapter, &adapter->queue_submit_mutex[NAGI_PHX_QUEUE_VCN]);
    nagi_phx_scope_leave(adapter);
    return rc;
}

void nagi_phx_vcn_context_release(NagiPhxAdapter *adapter)
{
    struct amdgpu_vcn_inst *vinst;
    struct amdgpu_ring *vring;

    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return;
    }
    if (nagi_phx_require_irql(adapter, "nagi_phx_vcn_context_release", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return;
    }
    if (nagi_phx_hw_access_lost(adapter) || !adapter->started || !adapter->vcn_hw_started) {
        return;
    }
    vinst = &adapter->adev.vcn.inst[0];
    vring = &vinst->ring_enc[0];
    if (!vring->ring || !vring->funcs || !vring->funcs->end_use) {
        return;
    }
    if (nagi_phx_scope_enter(adapter) != NAGI_PHX_OK) {
        return;
    }
    nagi_phx_mutex_lock_for(adapter, &adapter->queue_submit_mutex[NAGI_PHX_QUEUE_VCN]);
    if (!nagi_phx_hw_access_lost(adapter) && adapter->started && adapter->vcn_hw_started &&
        atomic_read(&vinst->total_submission_cnt) > 0) {
        amdgpu_vcn_ring_end_use(vring);
    }
    nagi_phx_mutex_unlock_for(adapter, &adapter->queue_submit_mutex[NAGI_PHX_QUEUE_VCN]);
    nagi_phx_scope_leave(adapter);
}
