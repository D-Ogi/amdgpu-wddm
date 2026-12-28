/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Bucket C2: Ring, IB, Fence, IH, and IRQ Bridge Services
 * (owner: Queue & Interrupts, ADR 0022).
 */
#include "nagi_phx_internal.h"
#include "soc15_ih_clientid.h"
#include "ivsrcid/gfx/irqsrcs_gfx_11_0_0.h"
#include "ivsrcid/vcn/irqsrcs_vcn_4_0.h"

_Static_assert(NAGI_PHX_IH_CLIENTID_GFX == SOC21_IH_CLIENTID_GFX,
               "Public IH GFX client ID must match Linux v7.3 SOC21_IH_CLIENTID_GFX");
_Static_assert(NAGI_PHX_IH_CLIENTID_VCN == SOC15_IH_CLIENTID_VCN,
               "Public IH VCN client ID must match Linux v7.3 SOC15_IH_CLIENTID_VCN");
_Static_assert(NAGI_PHX_IH_CLIENTID_VMC == SOC21_IH_CLIENTID_VMC,
               "Public IH VMC client ID must match Linux v7.3 SOC21_IH_CLIENTID_VMC");
_Static_assert(NAGI_PHX_IH_CLIENTID_GRBM_CP == SOC21_IH_CLIENTID_GRBM_CP,
               "Public IH GRBM_CP client ID must match Linux v7.3 SOC21_IH_CLIENTID_GRBM_CP");
_Static_assert(NAGI_PHX_IH_CLIENTID_DF == SOC21_IH_CLIENTID_DF,
               "Public IH DF client ID must match Linux v7.3 SOC21_IH_CLIENTID_DF");
_Static_assert(NAGI_PHX_IRQSRC_SDMA_TRAP == GFX_11_0_0__SRCID__SDMA_TRAP,
               "Public SDMA_TRAP src ID must match Linux v7.3 GFX_11_0_0__SRCID__SDMA_TRAP");
_Static_assert(NAGI_PHX_IRQSRC_SDMA_FENCE == GFX_11_0_0__SRCID__SDMA_FENCE,
               "Public SDMA_FENCE src ID must match Linux v7.3 GFX_11_0_0__SRCID__SDMA_FENCE");
_Static_assert(NAGI_PHX_IRQSRC_VCN_UNIFIED == VCN_4_0__SRCID__UVD_ENC_GENERAL_PURPOSE,
               "Public VCN_UNIFIED src ID must match Linux v7.3 VCN_4_0__SRCID__UVD_ENC_GENERAL_PURPOSE");
_Static_assert(NAGI_PHX_IRQSRC_CP_EOP == GFX_11_0_0__SRCID__CP_EOP_INTERRUPT,
               "Public CP_EOP src ID must match Linux v7.3 GFX_11_0_0__SRCID__CP_EOP_INTERRUPT");
_Static_assert(NAGI_PHX_IRQSRC_CP_BAD_OP == GFX_11_0_0__SRCID__CP_BAD_OPCODE_ERROR,
               "Public CP_BAD_OP src ID must match Linux v7.3 GFX_11_0_0__SRCID__CP_BAD_OPCODE_ERROR");
_Static_assert(NAGI_PHX_IRQSRC_CP_PRIV_REG == GFX_11_0_0__SRCID__CP_PRIV_REG_FAULT,
               "Public CP_PRIV_REG src ID must match Linux v7.3 GFX_11_0_0__SRCID__CP_PRIV_REG_FAULT");
_Static_assert(NAGI_PHX_IRQSRC_CP_PRIV_INST == GFX_11_0_0__SRCID__CP_PRIV_INSTR_FAULT,
               "Public CP_PRIV_INST src ID must match Linux v7.3 GFX_11_0_0__SRCID__CP_PRIV_INSTR_FAULT");

static int alloc_ring_wb_slot(struct amdgpu_device *adev, unsigned *out_offs,
                              u64 *out_gpu, u32 **out_cpu)
{
    u32 offs = 0u;
    int rc = amdgpu_wb_get(adev, &offs);
    if (rc != 0) {
        return rc;
    }
    *out_offs = offs;
    *out_gpu = adev->wb.gpu_addr + ((u64)offs * 4ULL);
    *out_cpu = (u32 *)&adev->wb.wb[offs];
    return 0;
}

int amdgpu_ring_init(struct amdgpu_device *adev, struct amdgpu_ring *ring,
                     unsigned int max_dw, struct amdgpu_irq_src *irq_src,
                     unsigned int irq_type, unsigned int hw_prio,
                     atomic_t *sched_score)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    int rc;
    (void)irq_src;
    (void)irq_type;
    (void)hw_prio;
    (void)sched_score;
    if (!a || !ring || max_dw == 0u || max_dw > 0x04000000u) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_ring_init", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    /* Reject re-initialization of an active ring to prevent slot duplication and WB/BO leaks. */
    if (ring->adev != NULL || ring->ring_obj != NULL) {
        return -EBUSY;
    }
    unsigned free_idx = AMDGPU_MAX_RINGS;
    for (unsigned i = 0u; i < AMDGPU_MAX_RINGS; i++) {
        if (adev->rings[i] == NULL) {
            free_idx = i;
            break;
        }
    }
    if (free_idx >= AMDGPU_MAX_RINGS) {
        return -ENOMEM;
    }
    ring->adev = adev;
    ring->max_dw = max_dw;
    /* Ring holds 8x max_dw frames (32 KiB / 8192 DWs for max_dw=1024) so WDDM can pipeline
     * back-to-back GFX/COMPUTE/SDMA submits cleanly while remaining within ring_backpressure bounds. */
    ring->ring_size = (unsigned)roundup_pow_of_two((u64)max_dw * 4ULL * 8ULL);
    ring->buf_mask = (ring->ring_size / 4u) - 1u;
    __atomic_store_n(&a->ring_committed_wptr[free_idx], 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&a->ring_drained_wptr[free_idx], 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&a->ring_fenced_wptr[free_idx], 0ULL, __ATOMIC_RELEASE);
    memset(a->ring_fence_wptr_seq[free_idx], 0, sizeof(a->ring_fence_wptr_seq[free_idx]));
    memset(a->ring_fence_wptr_val[free_idx], 0, sizeof(a->ring_fence_wptr_val[free_idx]));
    /* Exact Linux v7.3 amdgpu_ring.c:290: 64-bit monotonic WPTR rings use full 64-bit ptr_mask. */
    ring->ptr_mask = (ring->funcs && ring->funcs->support_64bit_ptrs)
                         ? 0xFFFFFFFFFFFFFFFFULL
                         : (u64)ring->buf_mask;
    ring->wptr = 0ULL;
    ring->count_dw = 0;

    /* Allocate 32-byte-strided WB slots for rptr/wptr/fence/trail_fence/cond_exe (zero NULL deref!). */
    rc = alloc_ring_wb_slot(adev, &ring->rptr_offs, &ring->rptr_gpu_addr, &ring->rptr_cpu_addr);
    if (rc != 0) {
        goto err_rptr;
    }
    rc = alloc_ring_wb_slot(adev, &ring->wptr_offs, &ring->wptr_gpu_addr, &ring->wptr_cpu_addr);
    if (rc != 0) {
        goto err_wptr;
    }
    rc = alloc_ring_wb_slot(adev, &ring->fence_offs, &ring->fence_gpu_addr, &ring->fence_cpu_addr);
    if (rc != 0) {
        goto err_fence;
    }
    rc = alloc_ring_wb_slot(adev, &ring->trail_fence_offs, &ring->trail_fence_gpu_addr, &ring->trail_fence_cpu_addr);
    if (rc != 0) {
        goto err_trail;
    }
    rc = alloc_ring_wb_slot(adev, &ring->cond_exe_offs, &ring->cond_exe_gpu_addr, &ring->cond_exe_cpu_addr);
    if (rc != 0) {
        goto err_cond;
    }
    /* Linux v7.3 amdgpu_ring.c:321-322: set cond_exec_polling to CONTINUE (1), else GFX11/SDMA6 discard frames! */
    *ring->cond_exe_cpu_addr = 1u;

    /* Allocate real DMA ring buffer (ring_size + extra_bytes) and fill with ring NOP (amdgpu_ring.c:360-371). */
    unsigned extra_bytes = ring->funcs ? ring->funcs->extra_bytes : 0u;
    rc = amdgpu_bo_create_kernel(adev, (unsigned long)ring->ring_size + (unsigned long)extra_bytes,
                                 4096, AMDGPU_GEM_DOMAIN_GTT,
                                 &ring->ring_obj, &ring->gpu_addr, (void **)&ring->ring);
    if (rc != 0 || !ring->ring || ring->gpu_addr == 0ULL) {
        if (ring->ring_obj) {
            amdgpu_bo_free_kernel(&ring->ring_obj, &ring->gpu_addr, (void **)&ring->ring);
        }
        ring->ring = NULL;
        ring->gpu_addr = 0ULL;
        rc = (rc != 0) ? rc : -ENOMEM;
        goto err_bo;
    }
    if (ring->funcs) {
        memset32(ring->ring, ring->funcs->nop, ring->ring_size / 4u);
    }
    uint32_t num_hw_sub = 2u;
    if (ring->funcs) {
        if (ring->funcs->type == AMDGPU_RING_TYPE_MES) {
            num_hw_sub = 8u;
        } else if (ring->funcs->type == AMDGPU_RING_TYPE_KIQ ||
                   ring->funcs->type == AMDGPU_RING_TYPE_GFX ||
                   ring->funcs->type == AMDGPU_RING_TYPE_COMPUTE) {
            num_hw_sub = 16u;
        }
    }
    ring->num_hw_submission = (int)num_hw_sub;
    ring->fence_drv.gpu_addr = ring->fence_gpu_addr;
    ring->fence_drv.cpu_addr = ring->fence_cpu_addr;
    /* Power-of-two minus 1 fence mask (NEVER 0!) and IRQ source/type storage. */
    ring->fence_drv.num_fences_mask = (num_hw_sub * 2u) - 1u;
    ring->fence_drv.irq_src = irq_src;
    ring->fence_drv.irq_type = irq_type;
    __atomic_store_n(&ring->fence_drv.sync_seq, 0u, __ATOMIC_RELEASE);
    ring->fence_drv.last_seq.counter = 0;
    ring->fence_drv.initialized = true;
    ring->idx = free_idx;
    __atomic_store_n(&a->ring_committed_wptr[free_idx], 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&a->ring_drained_wptr[free_idx], 0ULL, __ATOMIC_RELEASE);
    adev->rings[free_idx] = ring;
    if (free_idx + 1u > adev->num_rings) {
        adev->num_rings = free_idx + 1u;
    }
    return 0;

err_bo:
    amdgpu_wb_free(adev, ring->cond_exe_offs);
    ring->cond_exe_cpu_addr = NULL;
err_cond:
    amdgpu_wb_free(adev, ring->trail_fence_offs);
    ring->trail_fence_cpu_addr = NULL;
err_trail:
    amdgpu_wb_free(adev, ring->fence_offs);
    ring->fence_cpu_addr = NULL;
err_fence:
    amdgpu_wb_free(adev, ring->wptr_offs);
    ring->wptr_cpu_addr = NULL;
err_wptr:
    amdgpu_wb_free(adev, ring->rptr_offs);
    ring->rptr_cpu_addr = NULL;
err_rptr:
    ring->adev = NULL;
    return rc;
}

void amdgpu_ring_fini(struct amdgpu_ring *ring)
{
    if (ring) {
        if (ring->adev) {
            NagiPhxAdapter *a = nagi_phx_from_adev(ring->adev);
            if (a && nagi_phx_require_irql(a, "amdgpu_ring_fini", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
                return;
            }
            if (ring->idx < AMDGPU_MAX_RINGS && ring->adev->rings[ring->idx] == ring) {
                ring->adev->rings[ring->idx] = NULL;
                while (ring->adev->num_rings > 0u &&
                       ring->adev->rings[ring->adev->num_rings - 1u] == NULL) {
                    ring->adev->num_rings--;
                }
            }
            if (ring->cond_exe_cpu_addr) {
                amdgpu_wb_free(ring->adev, ring->cond_exe_offs);
                ring->cond_exe_cpu_addr = NULL;
            }
            if (ring->trail_fence_cpu_addr) {
                amdgpu_wb_free(ring->adev, ring->trail_fence_offs);
                ring->trail_fence_cpu_addr = NULL;
            }
            if (ring->fence_cpu_addr) {
                amdgpu_wb_free(ring->adev, ring->fence_offs);
                ring->fence_cpu_addr = NULL;
            }
            if (ring->wptr_cpu_addr) {
                amdgpu_wb_free(ring->adev, ring->wptr_offs);
                ring->wptr_cpu_addr = NULL;
            }
            if (ring->rptr_cpu_addr) {
                amdgpu_wb_free(ring->adev, ring->rptr_offs);
                ring->rptr_cpu_addr = NULL;
            }
        }
        if (ring->ring_obj) {
            amdgpu_bo_free_kernel(&ring->ring_obj, &ring->gpu_addr, (void **)&ring->ring);
        }
        ring->fence_drv.gpu_addr = 0ULL;
        ring->fence_drv.cpu_addr = NULL;
        ring->fence_drv.initialized = false;
        ring->sched.ready = false;
        ring->ring = NULL;
        ring->gpu_addr = 0ULL;
        ring->wptr = 0ULL;
        ring->count_dw = 0;
        ring->adev = NULL;
    }
}

int amdgpu_ring_init_mqd(struct amdgpu_ring *ring)
{
    struct amdgpu_device *adev;
    NagiPhxAdapter *a;
    struct amdgpu_mqd *mqd_mgr;
    struct amdgpu_mqd_prop *prop;
    bool is_hi_compute, is_hi_gfx;

    if (!ring || !ring->adev || !ring->funcs || !ring->mqd_ptr) {
        return -EINVAL;
    }
    adev = ring->adev;
    a = nagi_phx_from_adev(adev);
    if (!a) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_ring_init_mqd", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    /* serialize adapter-embedded mqd_prop_scratch across PASSIVE callers. */
    mutex_lock(&a->mqd_prop_mutex);
    prop = &a->mqd_prop_scratch;
    memset(prop, 0, sizeof(*prop));
    prop->mqd_gpu_addr = ring->mqd_gpu_addr;
    prop->hqd_base_gpu_addr = ring->gpu_addr;
    prop->rptr_gpu_addr = ring->rptr_gpu_addr;
    prop->wptr_gpu_addr = ring->wptr_gpu_addr;
    prop->queue_size = ring->ring_size;
    prop->eop_gpu_addr = ring->eop_gpu_addr;
    prop->use_doorbell = ring->use_doorbell;
    prop->doorbell_index = ring->doorbell_index;
    prop->kernel_queue = true;
    prop->hqd_active = (ring->funcs->type == AMDGPU_RING_TYPE_KIQ);

    is_hi_compute = (ring->funcs->type == AMDGPU_RING_TYPE_COMPUTE) &&
                    amdgpu_gfx_is_high_priority_compute_queue(adev, ring);
    is_hi_gfx = (ring->funcs->type == AMDGPU_RING_TYPE_GFX) &&
                amdgpu_gfx_is_high_priority_graphics_queue(adev, ring);
    prop->allow_tunneling = is_hi_compute;
    if (is_hi_compute || is_hi_gfx) {
        prop->hqd_pipe_priority = AMDGPU_GFX_PIPE_PRIO_HIGH;
        prop->hqd_queue_priority = AMDGPU_GFX_QUEUE_PRIORITY_MAXIMUM;
    }

    ring->wptr = 0ULL;
    if (ring->funcs->type == AMDGPU_RING_TYPE_KIQ) {
        mqd_mgr = &adev->mqds[AMDGPU_HW_IP_COMPUTE];
    } else if ((unsigned)ring->funcs->type < (unsigned)AMDGPU_HW_IP_NUM) {
        mqd_mgr = &adev->mqds[ring->funcs->type];
    } else {
        mutex_unlock(&a->mqd_prop_mutex);
        return -EINVAL;
    }
    if (!mqd_mgr->init_mqd) {
        mutex_unlock(&a->mqd_prop_mutex);
        return -EOPNOTSUPP;
    }
    {
        int r = mqd_mgr->init_mqd(adev, ring->mqd_ptr, prop);
        mutex_unlock(&a->mqd_prop_mutex);
        return r;
    }
}

/* Monotonically advance ring_drained_wptr from live hardware WB fence (O(1) per-fence WPTR table
 * so continuous pipelining with 1..63 submits in flight drains smoothly across unlimited ring wraps). */
static uint64_t nagi_phx_refresh_drained_wptr(NagiPhxAdapter *a,
                                              struct amdgpu_ring *ring,
                                              uint64_t max_wptr,
                                              bool allow_unfenced_idle)
{
    uint64_t drained;
    uint64_t cand;
    uint32_t hw_seq;
    uint32_t pub_seq;

    if (!a || !ring || ring->idx >= AMDGPU_MAX_RINGS) {
        return 0ULL;
    }
    drained = __atomic_load_n(&a->ring_drained_wptr[ring->idx], __ATOMIC_ACQUIRE);
    if (!ring->fence_drv.initialized || !ring->fence_drv.cpu_addr) {
        return drained;
    }
    cand = drained;
    hw_seq = __atomic_load_n(ring->fence_drv.cpu_addr, __ATOMIC_ACQUIRE);
    pub_seq = __atomic_load_n(&ring->fence_drv.sync_seq, __ATOMIC_ACQUIRE);

    if (hw_seq != 0u) {
        uint32_t slot = hw_seq & 63u;
        uint32_t tag1 = __atomic_load_n(&a->ring_fence_wptr_seq[ring->idx][slot], __ATOMIC_ACQUIRE);
        if (tag1 == hw_seq) {
            uint64_t w = __atomic_load_n(&a->ring_fence_wptr_val[ring->idx][slot], __ATOMIC_ACQUIRE);
            uint32_t tag2 = __atomic_load_n(&a->ring_fence_wptr_seq[ring->idx][slot], __ATOMIC_ACQUIRE);
            if (tag2 == hw_seq && w > cand && w <= max_wptr) {
                cand = w;
            }
        }
    }
    if (pub_seq != 0u && (int32_t)(hw_seq - pub_seq) >= 0) {
        uint64_t idle_wptr = allow_unfenced_idle
                                 ? __atomic_load_n(&a->ring_committed_wptr[ring->idx], __ATOMIC_ACQUIRE)
                                 : __atomic_load_n(&a->ring_fenced_wptr[ring->idx], __ATOMIC_ACQUIRE);
        if (idle_wptr > cand && idle_wptr <= max_wptr) {
            cand = idle_wptr;
        }
    }
    while (cand > drained) {
        if (__atomic_compare_exchange_n(&a->ring_drained_wptr[ring->idx], &drained, cand,
                                        false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            drained = cand;
            break;
        }
    }
    return drained;
}

int amdgpu_ring_alloc(struct amdgpu_ring *ring, unsigned ndw)
{
    unsigned max_allowed;
    uint64_t ring_dw;
    if (!ring || !ring->ring) {
        return -EINVAL;
    }
    /* Match Linux v7.3 amdgpu_ring.c:90: round ndw up to align_mask before capacity check. */
    if (ring->funcs) {
        if (ndw > UINT_MAX - ring->funcs->align_mask) {
            return -ENOMEM;
        }
        ndw = (ndw + ring->funcs->align_mask) & ~ring->funcs->align_mask;
    }
    ring_dw = (uint64_t)(ring->ring_size / 4u);
    max_allowed = ring->max_dw ? ring->max_dw : (unsigned)ring_dw;
    if (ndw > max_allowed || (uint64_t)ndw > ring_dw) {
        return -ENOMEM;
    }
    /* Check consumer rptr ring space so we never overwrite unconsumed ring packets.
     * For VCN unified ring, get_rptr() reads BAR5 regUVD_RB_RPTR: never issue VCN MMIO while
     * VCN is power-gated or unstarted (begin_use() powers VCN up and resets RB_RPTR/WPTR right
     * after allocation, avoiding premature MMIO and stale Stock AMD RPTR causing -ENOSPC). */
    if (ring->funcs && ring->funcs->get_rptr && ring_dw > 0ULL &&
        !(ring->funcs->type == AMDGPU_RING_TYPE_VCN_ENC && ring->adev &&
          nagi_phx_from_adev(ring->adev) &&
          (!nagi_phx_from_adev(ring->adev)->vcn_powered_up ||
           ring->adev->vcn.inst[ring->me].cur_state == AMD_PG_STATE_GATE))) {
        NagiPhxAdapter *a = ring->adev ? nagi_phx_from_adev(ring->adev) : NULL;
        uint64_t hw_rptr = ring->funcs->get_rptr(ring);
        uint64_t drained = (a && ring->idx < AMDGPU_MAX_RINGS)
                               ? nagi_phx_refresh_drained_wptr(a, ring, ring->wptr, false)
                               : 0ULL;
        uint64_t used_dw;
        if (hw_rptr == 0ULL && drained != 0ULL) {
            used_dw = (ring->wptr >= drained) ? (ring->wptr - drained) : 0ULL;
        } else {
            uint64_t delta64 = (ring->wptr - hw_rptr) & ring->ptr_mask;
            bool drained_window_ok = (hw_rptr <= UINT32_MAX && drained != 0ULL &&
                                      ring->wptr >= drained && (ring->wptr - drained) < ring_dw);
            /* On GFX11, CP rptr is a ring-modulo index [0, ring_dw) while wptr is 64-bit monotonic.
             * At the first ring wrap (e.g. wptr = ring_dw + r, hw_rptr = r), delta64 == ring_dw even
             * though the ring is empty! Distinguish empty-wrapped vs full-hung using drained_window_ok. */
            if (delta64 < ring_dw) {
                used_dw = delta64;
            } else if (delta64 == ring_dw && !(drained_window_ok && hw_rptr < ring_dw)) {
                used_dw = ring_dw;
            } else if (drained_window_ok) {
                uint64_t delta32 = (uint64_t)(uint32_t)((uint32_t)ring->wptr - (uint32_t)hw_rptr);
                if (delta32 < ring_dw) {
                    used_dw = delta32;
                } else if (hw_rptr < ring_dw) {
                    used_dw = (ring->wptr - hw_rptr) & (uint64_t)ring->buf_mask;
                    if (used_dw < (ring->wptr - drained)) {
                        used_dw = ring->wptr - drained;
                    }
                } else {
                    used_dw = ring_dw;
                }
            } else {
                used_dw = ring_dw;
            }
        }
        if (used_dw >= ring_dw || (uint64_t)ndw >= (ring_dw - used_dw)) {
            return -ENOSPC;
        }
    }
    /* C1: preserve outer wptr_old undo point if an inner reservation is attempted
     * while count_dw > 0; never mutate wptr_old on failed allocation, and only invoke begin_use once
     * on the outer reservation so nested begin_use cannot mismatch end_use or corrupt wptr_old. */
    {
        bool was_outer = (ring->count_dw == 0);
        bool is_vcn_enc = (ring->funcs && ring->funcs->type == AMDGPU_RING_TYPE_VCN_ENC && ring->adev != NULL);
        bool was_vcn_gated = is_vcn_enc &&
                             (ring->me < AMDGPU_MAX_VCN_INSTANCES) &&
                             (ring->adev->vcn.inst[ring->me].cur_state == AMD_PG_STATE_GATE);
        if (was_outer) {
            ring->wptr_old = ring->wptr;
        }
        ring->count_dw = (int)ndw;
        if (was_outer && ring->funcs && ring->funcs->begin_use) {
            ring->funcs->begin_use(ring);
            if (is_vcn_enc && ring->me < AMDGPU_MAX_VCN_INSTANCES) {
                NagiPhxAdapter *a = nagi_phx_from_adev(ring->adev);
                struct amdgpu_vcn_inst *vinst = &ring->adev->vcn.inst[ring->me];
                bool trapped = a && __atomic_load_n(&a->trapped, __ATOMIC_ACQUIRE);
                if (!a || !a->vcn_powered_up || vinst->cur_state != AMD_PG_STATE_UNGATE ||
                    a->pci_dev.vcn_dpm_err != 0 || trapped) {
                    int err = (a && a->pci_dev.vcn_dpm_err != 0)
                                  ? a->pci_dev.vcn_dpm_err
                                  : (trapped ? nagi_phx_first_or_last_error(a) : NAGI_PHX_ERR_IO);
                    ring->count_dw = 0;
                    atomic_dec(&vinst->total_submission_cnt);
                    return (err < 0) ? err : NAGI_PHX_ERR_IO;
                }
                if (was_vcn_gated) {
                    /* vcn_v4_0_start() resets hardware RB_RPTR/WPTR and ring->wptr = 0; sync undo
                     * and software drained/committed trackers before emitting packets. */
                    ring->wptr_old = ring->wptr;
                    if (ring->idx < AMDGPU_MAX_RINGS) {
                        __atomic_store_n(&a->ring_committed_wptr[ring->idx], ring->wptr, __ATOMIC_RELEASE);
                        __atomic_store_n(&a->ring_drained_wptr[ring->idx], ring->wptr, __ATOMIC_RELEASE);
                        __atomic_store_n(&a->ring_fenced_wptr[ring->idx], ring->wptr, __ATOMIC_RELEASE);
                    }
                }
            }
        }
    }
    return 0;
}

void amdgpu_ring_insert_nop(struct amdgpu_ring *ring, uint32_t count)
{
    if (!ring || !ring->ring || !ring->funcs) {
        return;
    }
    for (uint32_t i = 0; i < count; i++) {
        ring->ring[ring->wptr & ring->buf_mask] = ring->funcs->nop;
        ring->wptr = (ring->wptr + 1ULL) & ring->ptr_mask;
        ring->count_dw--;
    }
}

/* Exact Linux v7.3 amdgpu_ring.c:169-192: fetch-alignment NOP padding, mb(), set_wptr, count_dw=0, end_use. */
void amdgpu_ring_commit(struct amdgpu_ring *ring)
{
    uint32_t count;
    if (!ring || !ring->funcs) {
        return;
    }
    count = ring->funcs->align_mask + 1u - (uint32_t)(ring->wptr & ring->funcs->align_mask);
    count &= ring->funcs->align_mask;
    if (count > 0u && ring->funcs->insert_nop) {
        ring->funcs->insert_nop(ring, count);
    }
    mb();
    /* publish committed wptr atomically at commit so fence_process / fence_poll_hit
     * NEVER record an uncommitted speculative ring->wptr from a concurrent emit! */
    if (ring->adev && ring->idx < AMDGPU_MAX_RINGS) {
        NagiPhxAdapter *a = nagi_phx_from_adev(ring->adev);
        if (a) {
            __atomic_store_n(&a->ring_committed_wptr[ring->idx], ring->wptr, __ATOMIC_RELEASE);
        }
    }
    if (ring->funcs->set_wptr) {
        ring->funcs->set_wptr(ring);
    }
    /* C1: ALWAYS clear residual count_dw on commit so subsequent amdgpu_ring_alloc() refreshes
     * wptr_old and a later amdgpu_ring_undo() can NEVER rewind past already-committed frames! */
    ring->count_dw = 0;
    if (ring->funcs->end_use) {
        ring->funcs->end_use(ring);
    }
}

void amdgpu_ring_undo(struct amdgpu_ring *ring)
{
    if (ring) {
        ring->wptr = ring->wptr_old;
        ring->count_dw = 0;
        if (ring->funcs && ring->funcs->end_use) {
            ring->funcs->end_use(ring);
        }
    }
}

void amdgpu_ring_generic_pad_ib(struct amdgpu_ring *ring, struct amdgpu_ib *ib)
{
    if (!ring || !ib || !ring->funcs || !ib->ptr) {
        return;
    }
    while (ib->length_dw & ring->funcs->align_mask) {
        ib->ptr[ib->length_dw++] = ring->funcs->nop;
    }
}

void amdgpu_ring_emit_reg_write_reg_wait_helper(struct amdgpu_ring *ring,
                                                uint32_t reg0, uint32_t val0,
                                                uint32_t reg1, uint32_t val1)
{
    if (!ring || !ring->funcs) {
        return;
    }
    if (ring->funcs->emit_wreg) {
        ring->funcs->emit_wreg(ring, reg0, val0);
    }
    if (ring->funcs->emit_reg_wait) {
        ring->funcs->emit_reg_wait(ring, reg1, val1, 0xFFFFFFFFu);
    }
}

unsigned amdgpu_fence_count_emitted(struct amdgpu_ring *ring)
{
    uint32_t hw_seq, pub_seq;
    if (!ring || !ring->fence_drv.initialized || !ring->fence_drv.cpu_addr) {
        return 0u;
    }
    hw_seq = __atomic_load_n(ring->fence_drv.cpu_addr, __ATOMIC_ACQUIRE);
    pub_seq = __atomic_load_n(&ring->fence_drv.sync_seq, __ATOMIC_ACQUIRE);
    return (unsigned)(pub_seq - hw_seq);
}

int amdgpu_ring_test_helper(struct amdgpu_ring *ring)
{
    NagiPhxAdapter *a;
    int rc;
    if (!ring || !ring->adev) {
        return -EINVAL;
    }
    a = nagi_phx_from_adev(ring->adev);
    if (nagi_phx_require_irql(a, "amdgpu_ring_test_helper", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (ring->funcs && ring->funcs->test_ring) {
        rc = ring->funcs->test_ring(ring);
        if (rc == 0 && a && ring->idx < AMDGPU_MAX_RINGS) {
            uint64_t comm_wptr = __atomic_load_n(&a->ring_committed_wptr[ring->idx], __ATOMIC_ACQUIRE);
            __atomic_store_n(&a->ring_drained_wptr[ring->idx], comm_wptr, __ATOMIC_RELEASE);
        }
        return rc;
    }
    return nagi_phx_record_trap(a, "amdgpu_ring_test_helper", NAGI_PHX_ERR_NOTSUPP);
}

void amdgpu_ring_reset_helper_begin(struct amdgpu_ring *ring, struct amdgpu_fence *guilty_fence)
{
    NagiPhxAdapter *a = (ring && ring->adev) ? nagi_phx_from_adev(ring->adev) : NULL;
    (void)guilty_fence;
    if (!a || !ring) {
        return;
    }
    if (nagi_phx_require_irql(a, "amdgpu_ring_reset_helper_begin", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return;
    }
    ring->sched.ready = false;
}

int amdgpu_ring_reset_helper_end(struct amdgpu_ring *ring, struct amdgpu_fence *guilty_fence)
{
    NagiPhxAdapter *a = (ring && ring->adev) ? nagi_phx_from_adev(ring->adev) : NULL;
    int rc;
    (void)guilty_fence;
    if (!a || !ring) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_ring_reset_helper_end", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    ring->wptr = 0ULL;
    if (ring->rptr_cpu_addr) {
        *(volatile uint64_t *)(void *)ring->rptr_cpu_addr = 0ULL;
    }
    if (ring->wptr_cpu_addr) {
        *(volatile uint64_t *)(void *)ring->wptr_cpu_addr = 0ULL;
    }
    if (ring->idx < AMDGPU_MAX_RINGS) {
        __atomic_store_n(&a->ring_committed_wptr[ring->idx], 0ULL, __ATOMIC_RELEASE);
        __atomic_store_n(&a->ring_drained_wptr[ring->idx], 0ULL, __ATOMIC_RELEASE);
        __atomic_store_n(&a->ring_fenced_wptr[ring->idx], 0ULL, __ATOMIC_RELEASE);
        memset(a->ring_fence_wptr_seq[ring->idx], 0, sizeof(a->ring_fence_wptr_seq[ring->idx]));
        memset(a->ring_fence_wptr_val[ring->idx], 0, sizeof(a->ring_fence_wptr_val[ring->idx]));
    }
    /* WDDM ResetEngine is the sole resubmission owner. NEVER replay Linux
     * backup commands here; only run test_ring() and re-enable sched.ready on clean pass. */
    if (ring->funcs && ring->funcs->test_ring) {
        rc = ring->funcs->test_ring(ring);
        if (rc != 0) {
            ring->sched.ready = false;
            return rc;
        }
        if (ring->idx < AMDGPU_MAX_RINGS) {
            uint64_t comm_wptr = __atomic_load_n(&a->ring_committed_wptr[ring->idx], __ATOMIC_ACQUIRE);
            __atomic_store_n(&a->ring_drained_wptr[ring->idx], comm_wptr, __ATOMIC_RELEASE);
        }
    }
    ring->sched.ready = true;
    return 0;
}

/* ---- M4 Refcounted Direct-IB Pool, Fence Slots & Quarantine (m4-phoenix-kmd-plan-r2.md §3.3 & §4) ---- */
static uint64_t align_up_4k(uint64_t sz)
{
    if (sz == 0ULL) {
        return 4096ULL;
    }
    if (sz > UINT64_MAX - 4095ULL) {
        return 0ULL;
    }
    return (sz + 4095ULL) & ~4095ULL;
}

static NagiPhxIbSlot *ib_slot_from_ib(NagiPhxAdapter *a, const struct amdgpu_ib *ib)
{
    if (!ib || !ib->sa_bo) {
        return NULL;
    }
    NagiPhxIbSlot *slot = container_of(ib->sa_bo, NagiPhxIbSlot, sa_tag);
    if (a) {
        if (slot < &a->ib_slots[0] || slot >= &a->ib_slots[NAGI_PHX_MAX_IB_SLOTS]) {
            return NULL;
        }
        return (slot->owner == a) ? slot : NULL;
    }
    if (!slot->owner || slot->owner->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NULL;
    }
    if (slot < &slot->owner->ib_slots[0] || slot >= &slot->owner->ib_slots[NAGI_PHX_MAX_IB_SLOTS]) {
        return NULL;
    }
    return slot;
}

static NagiPhxFenceSlot *fence_slot_from_fence(struct dma_fence *fence)
{
    if (!fence) {
        return NULL;
    }
    NagiPhxFenceSlot *slot = container_of(fence, NagiPhxFenceSlot, fence);
    if (!slot->owner || slot->owner->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NULL;
    }
    if (slot < &slot->owner->fence_slots[0] || slot >= &slot->owner->fence_slots[NAGI_PHX_MAX_FENCE_SLOTS]) {
        return NULL;
    }
    return slot;
}

void nagi_phx_release_ib_fence_pools(NagiPhxAdapter *a, bool respect_quarantine)
{
    bool halt_ok;
    if (!a || a->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return;
    }
    halt_ok = !respect_quarantine || __atomic_load_n(&a->gpu_halt_confirmed, __ATOMIC_ACQUIRE);

    for (uint32_t i = 0u; i < NAGI_PHX_MAX_IB_SLOTS; i++) {
        NagiPhxDmaBo dma_copy;
        bool do_free = false;
        uint64_t tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
        NagiPhxIbSlot *s = &a->ib_slots[i];
        if (s->allocated) {
            bool sig = __atomic_load_n(&s->signaled, __ATOMIC_ACQUIRE);
            uint32_t eref = __atomic_load_n(&s->engine_refs, __ATOMIC_ACQUIRE);
            if (halt_ok || (eref == 0u && (sig || s->ring == NULL))) {
                dma_copy = s->dma;
                if (s->quarantined && a->quarantined_resources > 0u) {
                    a->quarantined_resources--;
                }
                if (a->live_resources > 0u) {
                    a->live_resources--;
                }
                a->completed_releases++;
                memset(s, 0, sizeof(*s));
                do_free = true;
            }
        }
        a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
        if (do_free && a->ops.free_dma_bo) {
            a->ops.free_dma_bo(a->ops.ctx, &dma_copy);
        }
    }

    for (uint32_t i = 0u; i < NAGI_PHX_MAX_FENCE_SLOTS; i++) {
        uint64_t tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
        NagiPhxFenceSlot *s = &a->fence_slots[i];
        if (s->allocated) {
            bool sig = __atomic_load_n(&s->signaled, __ATOMIC_ACQUIRE);
            uint32_t eref = __atomic_load_n(&s->engine_refs, __ATOMIC_ACQUIRE);
            if (halt_ok || (eref == 0u && sig)) {
                if (s->quarantined && a->quarantined_resources > 0u) {
                    a->quarantined_resources--;
                }
                if (a->live_resources > 0u) {
                    a->live_resources--;
                }
                a->completed_releases++;
                if (__atomic_load_n(&a->active_fence_slots, __ATOMIC_RELAXED) > 0u) {
                    (void)__atomic_sub_fetch(&a->active_fence_slots, 1u, __ATOMIC_ACQ_REL);
                }
                memset(s, 0, sizeof(*s));
            }
        }
        a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
    }

    if (halt_ok) {
        uint64_t tok;
        nagi_phx_release_quarantined_tracked_bos(a);
        tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
        a->wb_used_mask &= ~a->wb_free_deferred_mask;
        a->wb_free_deferred_mask = 0ULL;
        a->wb_quarantined_mask = 0ULL;
        if (a->mes_timeout_quarantines > 0u) {
            if (a->quarantined_resources >= a->mes_timeout_quarantines) {
                a->quarantined_resources -= a->mes_timeout_quarantines;
            } else {
                a->quarantined_resources = 0u;
            }
            a->mes_timeout_quarantines = 0u;
        }
        a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
    }
    nagi_phx_sync_journal_quarantine(a);
}

int nagi_phx_confirm_gpu_halt(NagiPhxAdapter *adapter)
{
    int rc;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_require_irql(adapter, "nagi_phx_confirm_gpu_halt", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    __atomic_store_n(&adapter->gpu_halt_confirmed, true, __ATOMIC_RELEASE);
    /* Release quarantined IB & fence slots whose caller refs have already dropped to 0. */
    for (uint32_t i = 0u; i < NAGI_PHX_MAX_IB_SLOTS; i++) {
        NagiPhxDmaBo dma_copy;
        bool do_free = false;
        uint64_t tok = adapter->ops.lock_acquire(adapter->ops.ctx, &adapter->pool_lock, true);
        NagiPhxIbSlot *s = &adapter->ib_slots[i];
        if (s->allocated && s->caller_refs == 0u) {
            dma_copy = s->dma;
            if (s->quarantined && adapter->quarantined_resources > 0u) {
                adapter->quarantined_resources--;
            }
            if (adapter->live_resources > 0u) {
                adapter->live_resources--;
            }
            adapter->completed_releases++;
            memset(s, 0, sizeof(*s));
            do_free = true;
        }
        adapter->ops.lock_release(adapter->ops.ctx, &adapter->pool_lock, tok, true);
        if (do_free && adapter->ops.free_dma_bo) {
            adapter->ops.free_dma_bo(adapter->ops.ctx, &dma_copy);
        }
    }
    for (uint32_t i = 0u; i < NAGI_PHX_MAX_FENCE_SLOTS; i++) {
        uint64_t tok = adapter->ops.lock_acquire(adapter->ops.ctx, &adapter->pool_lock, true);
        NagiPhxFenceSlot *s = &adapter->fence_slots[i];
        if (s->allocated && s->caller_refs == 0u) {
            if (s->quarantined && adapter->quarantined_resources > 0u) {
                adapter->quarantined_resources--;
            }
            if (adapter->live_resources > 0u) {
                adapter->live_resources--;
            }
            adapter->completed_releases++;
            if (__atomic_load_n(&adapter->active_fence_slots, __ATOMIC_RELAXED) > 0u) {
                (void)__atomic_sub_fetch(&adapter->active_fence_slots, 1u, __ATOMIC_ACQ_REL);
            }
            memset(s, 0, sizeof(*s));
        }
        adapter->ops.lock_release(adapter->ops.ctx, &adapter->pool_lock, tok, true);
    }
    /* Release deferred quarantined tracked ring BOs, and clear ONLY deferred-free WB slots
     * (never clearing still-owned live ring WB slots!). */
    nagi_phx_release_quarantined_tracked_bos(adapter);
    {
        uint64_t tok = adapter->ops.lock_acquire(adapter->ops.ctx, &adapter->pool_lock, true);
        adapter->wb_used_mask &= ~adapter->wb_free_deferred_mask;
        adapter->wb_free_deferred_mask = 0ULL;
        adapter->wb_quarantined_mask = 0ULL;
        if (adapter->mes_timeout_quarantines > 0u) {
            if (adapter->quarantined_resources >= adapter->mes_timeout_quarantines) {
                adapter->quarantined_resources -= adapter->mes_timeout_quarantines;
            } else {
                adapter->quarantined_resources = 0u;
            }
            adapter->mes_timeout_quarantines = 0u;
        }
        adapter->ops.lock_release(adapter->ops.ctx, &adapter->pool_lock, tok, true);
    }
    nagi_phx_sync_journal_quarantine(adapter);
    return NAGI_PHX_OK;
}

void nagi_phx_reclaim_signaled_ib_slots(NagiPhxAdapter *a)
{
    bool halt_ok;
    if (!a || a->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return;
    }
    halt_ok = __atomic_load_n(&a->gpu_halt_confirmed, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0u; i < NAGI_PHX_MAX_IB_SLOTS; i++) {
        NagiPhxDmaBo dma_copy;
        bool do_free = false;
        uint64_t tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
        NagiPhxIbSlot *s = &a->ib_slots[i];
        if (s->allocated && s->caller_refs == 0u) {
            bool sig = __atomic_load_n(&s->signaled, __ATOMIC_ACQUIRE);
            uint32_t eref = __atomic_load_n(&s->engine_refs, __ATOMIC_ACQUIRE);
            if ((eref == 0u && sig) || halt_ok) {
                dma_copy = s->dma;
                if (s->quarantined && a->quarantined_resources > 0u) {
                    a->quarantined_resources--;
                }
                if (a->live_resources > 0u) {
                    a->live_resources--;
                }
                a->completed_releases++;
                memset(s, 0, sizeof(*s));
                do_free = true;
            }
        }
        a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
        if (do_free && a->ops.free_dma_bo) {
            a->ops.free_dma_bo(a->ops.ctx, &dma_copy);
        }
    }
}

int amdgpu_ib_get(struct amdgpu_device *adev, struct amdgpu_vm *vm,
                  unsigned size, enum amdgpu_ib_pool_type pool_type,
                  struct amdgpu_ib *ib)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    NagiPhxDmaBo dma;
    NagiPhxIbSlot *claimed = NULL;
    uint64_t alloc_size;
    uint64_t tok;
    int rc;

    (void)vm;
    (void)pool_type;
    if (!a || !ib || size == 0u || size > (256u * 1024u)) {
        return -EINVAL;
    }
    memset(ib, 0, sizeof(*ib));
    if (nagi_phx_require_irql(a, "amdgpu_ib_get", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    nagi_phx_reclaim_signaled_ib_slots(a);
    if (!a->ops.alloc_dma_bo) {
        return nagi_phx_record_trap(a, "amdgpu_ib_get", NAGI_PHX_ERR_NOTSUPP);
    }
    alloc_size = align_up_4k((uint64_t)size);
    if (alloc_size == 0ULL) {
        return -EINVAL;
    }
    memset(&dma, 0, sizeof(dma));
    rc = a->ops.alloc_dma_bo(a->ops.ctx, alloc_size, 4096u, AMDGPU_GEM_DOMAIN_GTT, &dma);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    {
        uint64_t eff_sz = dma.size ? dma.size : alloc_size;
        bool bad_sys_pa = dma.in_system &&
                          (dma.phys_addr == 0ULL ||
                           (dma.phys_addr & 0xFFFFF00000000FFFULL) != 0ULL ||
                           dma.phys_addr >= (1ULL << 44) ||
                           eff_sz > ((1ULL << 44) - dma.phys_addr));
        if (!dma.cpu_va || dma.gpu_mc_addr == 0ULL ||
            (dma.size != 0ULL && dma.size < alloc_size) ||
            bad_sys_pa ||
            nagi_phx_range_conflicts_reserved(&a->inv, dma.gpu_mc_addr, eff_sz)) {
            if (a->ops.free_dma_bo) {
                a->ops.free_dma_bo(a->ops.ctx, &dma);
            }
            return -ENOMEM;
        }
    }
    memset(dma.cpu_va, 0, (size_t)alloc_size);

    tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
    for (uint32_t i = 0u; i < NAGI_PHX_MAX_IB_SLOTS; i++) {
        if (!a->ib_slots[i].allocated && !a->ib_slots[i].quarantined) {
            NagiPhxIbSlot *s = &a->ib_slots[i];
            memset(s, 0, sizeof(*s));
            s->owner = a;
            s->allocated = true;
            s->quarantined = false;
            s->signaled = false;
            s->caller_refs = 1u;
            s->engine_refs = 0u;
            s->owner_gen = ++a->resource_owner_gen;
            s->dma = dma;
            a->live_resources++;
            claimed = s;
            break;
        }
    }
    a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);

    if (!claimed) {
        if (a->ops.free_dma_bo) {
            a->ops.free_dma_bo(a->ops.ctx, &dma);
        }
        return -ENOMEM;
    }
    ib->sa_bo = &claimed->sa_tag;
    ib->gpu_addr = dma.gpu_mc_addr;
    ib->ptr = (uint32_t *)dma.cpu_va;
    ib->length_dw = 0u;
    nagi_phx_sync_journal_quarantine(a);
    return 0;
}

void amdgpu_ib_free(struct amdgpu_ib *ib, struct dma_fence *f)
{
    NagiPhxIbSlot *slot;
    NagiPhxFenceSlot *fslot = NULL;
    NagiPhxAdapter *a;
    NagiPhxDmaBo dma_copy;
    struct amdgpu_bo *ring_bo_to_quarantine = NULL;
    bool do_free = false;
    uint64_t tok;

    if (!ib) {
        return;
    }
    slot = ib_slot_from_ib(NULL, ib);
    ib->ptr = NULL;
    ib->gpu_addr = 0ULL;
    ib->sa_bo = NULL;
    if (!slot) {
        return;
    }
    a = slot->owner;
    if (nagi_phx_require_irql(a, "amdgpu_ib_free", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return;
    }
    if (f) {
        fslot = fence_slot_from_fence(f);
        if (fslot && fslot->owner != a) {
            fslot = NULL;
        }
    }
    tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
    if (slot->allocated) {
        if (slot->caller_refs > 0u) {
            slot->caller_refs--;
        }
        if (slot->caller_refs == 0u) {
            bool sig = __atomic_load_n(&slot->signaled, __ATOMIC_ACQUIRE);
            uint32_t eref = __atomic_load_n(&slot->engine_refs, __ATOMIC_ACQUIRE);
            bool halt = __atomic_load_n(&a->gpu_halt_confirmed, __ATOMIC_ACQUIRE);
            bool live_fence = (fslot != NULL && fslot->allocated && !fslot->timed_out);
            bool fence_done = (fslot != NULL && fslot->allocated &&
                               __atomic_load_n(&fslot->signaled, __ATOMIC_ACQUIRE));

            if (halt || (eref == 0u && (sig || (slot->ring == NULL && (!f || fence_done))))) {
                dma_copy = slot->dma;
                if (slot->quarantined && a->quarantined_resources > 0u) {
                    a->quarantined_resources--;
                }
                if (a->live_resources > 0u) {
                    a->live_resources--;
                }
                a->completed_releases++;
                memset(slot, 0, sizeof(*slot));
                do_free = true;
            } else if (live_fence && !fence_done) {
                /* Deferred-on-live-fence cleanup (e.g. amdgpu_vcn_dec_sw_send_msg /
                 * amdgpu_job_submit_direct): keep BO pinned until fence f signals (zero DMA UAF),
                 * attaching payload IBs to fslot so amdgpu_fence_process signals them too. */
                int32_t sidx = (int32_t)(slot - &a->ib_slots[0]);
                bool already_attached = false;
                for (uint32_t k = 0u; k < fslot->ib_slot_count && k < NAGI_PHX_MAX_IBS_PER_SUBMIT; k++) {
                    if (fslot->ib_slot_idx[k] == sidx) {
                        already_attached = true;
                        break;
                    }
                }
                if (!already_attached && fslot->ib_slot_count < NAGI_PHX_MAX_IBS_PER_SUBMIT) {
                    fslot->ib_slot_idx[fslot->ib_slot_count++] = sidx;
                    slot->ring = fslot->ring;
                    slot->fence_seq = fslot->seq;
                    __atomic_store_n(&slot->signaled, false, __ATOMIC_RELEASE);
                    __atomic_add_fetch(&slot->engine_refs, 1u, __ATOMIC_ACQ_REL);
                }
            } else {
                /* Unhalted and unsignaled (or timed-out fence): quarantine IB BO, ALL active WB slots,
                 * ring BO, and any associated caller-less fence slot; forbid same-boot rebind! */
                if (!slot->quarantined) {
                    slot->quarantined = true;
                    a->quarantined_resources++;
                }
                a->wb_quarantined_mask |= a->wb_used_mask;
                if (slot->ring && slot->ring->ring_obj) {
                    ring_bo_to_quarantine = slot->ring->ring_obj;
                }
                for (uint32_t i = 0u; i < NAGI_PHX_MAX_FENCE_SLOTS; i++) {
                    NagiPhxFenceSlot *fs = &a->fence_slots[i];
                    if (fs->allocated && fs->caller_refs == 0u && !fs->quarantined &&
                        fs->ring == slot->ring && fs->seq == slot->fence_seq) {
                        fs->quarantined = true;
                        a->quarantined_resources++;
                    }
                }
                __atomic_store_n(&a->same_boot_rebind_forbidden, true, __ATOMIC_RELEASE);
            }
        }
    }
    a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
    if (ring_bo_to_quarantine) {
        nagi_phx_quarantine_tracked_bo(a, ring_bo_to_quarantine);
    }
    if (do_free && a->ops.free_dma_bo) {
        a->ops.free_dma_bo(a->ops.ctx, &dma_copy);
    }
    nagi_phx_reclaim_signaled_ib_slots(a);
    nagi_phx_sync_journal_quarantine(a);
}

static struct mutex *ring_producer_mutex(NagiPhxAdapter *a, const struct amdgpu_ring *ring)
{
    if (!a || !ring) {
        return NULL;
    }
    if (ring == &a->adev.gfx.gfx_ring[0]) {
        return &a->queue_submit_mutex[NAGI_PHX_QUEUE_GFX];
    }
    if (ring == &a->adev.gfx.compute_ring[0]) {
        return &a->queue_submit_mutex[NAGI_PHX_QUEUE_COMPUTE];
    }
    if (ring == &a->adev.sdma.instance[0].ring) {
        return &a->queue_submit_mutex[NAGI_PHX_QUEUE_SDMA];
    }
    if (ring == &a->adev.vcn.inst[0].ring_enc[0]) {
        return &a->queue_submit_mutex[NAGI_PHX_QUEUE_VCN];
    }
    if (ring == &a->adev.gfx.kiq[0].ring) {
        return &a->kiq_producer_mutex;
    }
    return &a->queue_submit_mutex[3];
}

int amdgpu_ib_schedule(struct amdgpu_ring *ring, unsigned num_ibs,
                       struct amdgpu_ib *ibs, struct amdgpu_job *job,
                       struct dma_fence **f)
{
    NagiPhxAdapter *a = (ring && ring->adev) ? nagi_phx_from_adev(ring->adev) : NULL;
    NagiPhxFenceSlot *fslot = NULL;
    struct mutex *rmtx;
    int32_t matched_ib_idx[NAGI_PHX_MAX_IBS_PER_SUBMIT];
    uint32_t matched_ib_cnt = 0u;
    uint32_t prev_seq = 0u;
    uint32_t seq = 0u;
    uint32_t before_traps;
    unsigned alloc_dw;
    uint64_t tok;
    int rc;

    if (f) {
        *f = NULL;
    }
    if (!a || !ring || !ring->ring || !ring->funcs ||
        !ring->funcs->emit_ib || !ring->funcs->emit_fence ||
        !ring->fence_drv.cpu_addr || ring->fence_drv.gpu_addr == 0ULL ||
        !ibs || num_ibs == 0u || num_ibs > NAGI_PHX_MAX_IBS_PER_SUBMIT ||
        (job && job->vmid > 7u)) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_ib_schedule", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (nagi_phx_hw_access_lost(a)) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    if (nagi_phx_forward_op_blocked(a)) {
        return nagi_phx_first_or_last_error(a);
    }
    for (unsigned k = 0u; k < num_ibs; k++) {
        /* enforce 20-bit IB_SIZE (1..0xFFFFF) so length_dw never leaks into bit 20 CHAIN /
         * VALID / VMID fields, plus 4-byte IB MC/VA alignment (32-byte on SDMA) BEFORE ring_alloc! */
        if (ibs[k].gpu_addr == 0ULL || (ibs[k].gpu_addr & 3ULL) != 0ULL ||
            ibs[k].length_dw == 0u || ibs[k].length_dw > 0xFFFFFu ||
            (ring->funcs->type == AMDGPU_RING_TYPE_SDMA && (ibs[k].gpu_addr & 31ULL) != 0ULL)) {
            return -EINVAL;
        }
        NagiPhxIbSlot *s = ib_slot_from_ib(a, &ibs[k]);
        if (s) {
            matched_ib_idx[matched_ib_cnt++] = (int32_t)(s - &a->ib_slots[0]);
        }
    }

    /* serialize ring mutation across alloc -> emit -> sync_seq -> commit with per-ring mutex! */
    rmtx = ring_producer_mutex(a, ring);
    mutex_lock(rmtx);

    /* reserve ring space FIRST and check pre-commit HDP flush BEFORE
     * incrementing ring->fence_drv.sync_seq or claiming a fence slot, so allocation or
     * pre-commit failure leaves ZERO sequence gap and ZERO wptr drift! */
    alloc_dw = ring->funcs->emit_frame_size + num_ibs * ring->funcs->emit_ib_size + 32u;
    rc = amdgpu_ring_alloc(ring, alloc_dw);
    if (rc != 0) {
        mutex_unlock(rmtx);
        return rc;
    }

    before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
    /* Flush HDP before emitting IB & fence (no-op on native bare-metal APU). */
    amdgpu_device_flush_hdp(ring->adev, NULL);
    if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps ||
        __atomic_load_n(&a->trapped, __ATOMIC_ACQUIRE)) {
        amdgpu_ring_undo(ring);
        mutex_unlock(rmtx);
        return nagi_phx_first_or_last_error(a);
    }

    prev_seq = __atomic_load_n(&ring->fence_drv.sync_seq, __ATOMIC_ACQUIRE);
    /* compute next_seq locally; NEVER mutate ring->fence_drv.sync_seq before commit! */
    seq = (prev_seq == UINT32_MAX) ? 1u : (prev_seq + 1u);
    tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
    for (uint32_t i = 0u; i < NAGI_PHX_MAX_FENCE_SLOTS; i++) {
        if (!a->fence_slots[i].allocated && !a->fence_slots[i].quarantined) {
            fslot = &a->fence_slots[i];
            memset(fslot, 0, sizeof(*fslot));
            /* Initialize ALL fields BEFORE publishing allocated = true with __ATOMIC_RELEASE. */
            fslot->owner = a;
            fslot->ring = ring;
            fslot->quarantined = false;
            fslot->signaled = false;
            fslot->signaled_by_irq = false;
            fslot->caller_refs = f ? 1u : 0u;
            fslot->engine_refs = 1u;
            fslot->seq = seq;
            fslot->owner_gen = ++a->resource_owner_gen;
            fslot->ib_slot_count = matched_ib_cnt;
            for (uint32_t j = 0u; j < NAGI_PHX_MAX_IBS_PER_SUBMIT; j++) {
                fslot->ib_slot_idx[j] = (j < matched_ib_cnt) ? matched_ib_idx[j] : -1;
            }
            fslot->fence.context = (u64)ring->idx + 1ULL;
            fslot->fence.seqno = (u64)seq;
            fslot->fence.refcount.refcount.c = f ? 1 : 0;
            a->live_resources++;
            for (uint32_t j = 0u; j < matched_ib_cnt; j++) {
                NagiPhxIbSlot *ibs_slot = &a->ib_slots[matched_ib_idx[j]];
                if (ibs_slot->allocated) {
                    ibs_slot->ring = ring;
                    ibs_slot->fence_seq = seq;
                    __atomic_store_n(&ibs_slot->signaled, false, __ATOMIC_RELEASE);
                    __atomic_add_fetch(&ibs_slot->engine_refs, 1u, __ATOMIC_ACQ_REL);
                }
            }
            __atomic_store_n(&fslot->allocated, true, __ATOMIC_RELEASE);
            (void)__atomic_add_fetch(&a->active_fence_slots, 1u, __ATOMIC_ACQ_REL);
            break;
        }
    }
    a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);

    if (!fslot) {
        amdgpu_ring_undo(ring);
        mutex_unlock(rmtx);
        return -ENOMEM;
    }

    for (unsigned k = 0u; k < num_ibs; k++) {
        ring->funcs->emit_ib(ring, job, &ibs[k], 0u);
    }
    ring->funcs->emit_fence(ring, ring->fence_drv.gpu_addr, (u64)seq, AMDGPU_FENCE_FLAG_INT);
    /* Linux v7.3 amdgpu_ib.c:309: VCN unified ring requires VCN_ENC_CMD_END before commit. */
    if (ring->funcs->insert_end) {
        ring->funcs->insert_end(ring);
    }

    /* check traps BEFORE amdgpu_ring_commit()! ring->fence_drv.sync_seq has NOT been
     * mutated yet, so pre-commit abort causes ZERO 1->2->1 sequence flicker to public readers! */
    if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps ||
        __atomic_load_n(&a->trapped, __ATOMIC_ACQUIRE)) {
        tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
        for (uint32_t j = 0u; j < matched_ib_cnt; j++) {
            NagiPhxIbSlot *ibs_slot = &a->ib_slots[matched_ib_idx[j]];
            if (ibs_slot->allocated && ibs_slot->engine_refs > 0u) {
                if (__atomic_sub_fetch(&ibs_slot->engine_refs, 1u, __ATOMIC_ACQ_REL) == 0u) {
                    ibs_slot->ring = NULL;
                    ibs_slot->fence_seq = 0u;
                }
            }
        }
        if (a->live_resources > 0u) {
            a->live_resources--;
        }
        if (__atomic_load_n(&a->active_fence_slots, __ATOMIC_RELAXED) > 0u) {
            (void)__atomic_sub_fetch(&a->active_fence_slots, 1u, __ATOMIC_ACQ_REL);
        }
        memset(fslot, 0, sizeof(*fslot));
        a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
        amdgpu_ring_undo(ring);
        mutex_unlock(rmtx);
        return nagi_phx_first_or_last_error(a);
    }

    /* Committing new live GPU work: publish sync_seq atomically ONLY at commit! */
    __atomic_store_n(&a->gpu_halt_confirmed, false, __ATOMIC_RELEASE);
    __atomic_store_n(&ring->fence_drv.sync_seq, seq, __ATOMIC_RELEASE);
    amdgpu_ring_commit(ring);

    if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps ||
        __atomic_load_n(&a->trapped, __ATOMIC_ACQUIRE)) {
        /* Doorbell/commit trapped: hardware state is uncertain, so quarantine active WB slots,
         * ring BO, and (if no fence returned to caller) the fence slot itself! */
        tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
        a->wb_quarantined_mask |= a->wb_used_mask;
        __atomic_store_n(&a->same_boot_rebind_forbidden, true, __ATOMIC_RELEASE);
        if (!f && fslot->allocated && !fslot->quarantined) {
            fslot->quarantined = true;
            a->quarantined_resources++;
        }
        a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
        if (ring->ring_obj) {
            nagi_phx_quarantine_tracked_bo(a, ring->ring_obj);
        }
        if (f) {
            *f = &fslot->fence;
        }
        nagi_phx_sync_journal_quarantine(a);
        mutex_unlock(rmtx);
        return nagi_phx_first_or_last_error(a);
    }

    mutex_unlock(rmtx);
    if (f) {
        *f = &fslot->fence;
    }
    nagi_phx_sync_journal_quarantine(a);
    return 0;
}

/* DIRQL/DPC-safe fence advancement: serialized under irq_safe pool_lock, reads *ring->fence_drv.cpu_addr,
 * updates last_seq (never mutates sync_seq), signals matching in-flight fence & ALL associated IB slots,
 * and reclaims completed caller_refs == 0 (f == NULL) fence slots cleanly. */
bool amdgpu_fence_process(struct amdgpu_ring *ring)
{
    NagiPhxAdapter *a;
    uint32_t hw_seq;
    uint64_t tok;
    bool advanced = false;
    bool from_irq;

    if (!ring || !ring->adev || !ring->fence_drv.cpu_addr) {
        return false;
    }
    a = nagi_phx_from_adev(ring->adev);
    if (!a) {
        return false;
    }
    hw_seq = __atomic_load_n(ring->fence_drv.cpu_addr, __ATOMIC_ACQUIRE);
    __atomic_store_n(&ring->fence_drv.last_seq.counter, (int)hw_seq, __ATOMIC_RELEASE);
    if (ring->idx < AMDGPU_MAX_RINGS) {
        /* acquire-load committed_wptr & sync_seq so we NEVER record a speculative ring->wptr! */
        uint64_t comm_wptr = __atomic_load_n(&a->ring_committed_wptr[ring->idx], __ATOMIC_ACQUIRE);
        (void)nagi_phx_refresh_drained_wptr(a, ring, comm_wptr, true);
    }
    /* Fast path for WDDM direct queue submits (nagi_phx_queue_submit_ibs_ex allocates zero
     * dma_fence slots): avoid DIRQL raise, pool_lock, and 32-slot scan on every EOP/SDMA IRQ. */
    if (__atomic_load_n(&a->active_fence_slots, __ATOMIC_ACQUIRE) == 0u) {
        return false;
    }
    from_irq = (a->in_irq_dispatch_ring == (ring->idx + 1u)) ||
               (nagi_phx_current_irql(a) >= NAGI_PHX_IRQL_DISPATCH);

    tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
    for (uint32_t i = 0u; i < NAGI_PHX_MAX_FENCE_SLOTS; i++) {
        NagiPhxFenceSlot *s = &a->fence_slots[i];
        if (!__atomic_load_n(&s->allocated, __ATOMIC_ACQUIRE)) {
            continue;
        }
        if (s->ring != ring) {
            continue;
        }
        /* poll-wins-first must NEVER hide a subsequent EOP IRQ delivery! */
        if (__atomic_load_n(&s->signaled, __ATOMIC_ACQUIRE)) {
            if (from_irq && (int32_t)(hw_seq - s->seq) >= 0) {
                __atomic_store_n(&s->signaled_by_irq, true, __ATOMIC_RELEASE);
            }
            continue;
        }
        if ((int32_t)(hw_seq - s->seq) >= 0) {
            if (from_irq) {
                __atomic_store_n(&s->signaled_by_irq, true, __ATOMIC_RELEASE);
            }
            __atomic_store_n(&s->signaled, true, __ATOMIC_RELEASE);
            __atomic_store_n(&s->engine_refs, 0u, __ATOMIC_RELEASE);
            for (uint32_t j = 0u; j < s->ib_slot_count && j < NAGI_PHX_MAX_IBS_PER_SUBMIT; j++) {
                int32_t idx = s->ib_slot_idx[j];
                if (idx >= 0 && idx < (int32_t)NAGI_PHX_MAX_IB_SLOTS) {
                    NagiPhxIbSlot *ibs = &a->ib_slots[idx];
                    if (__atomic_load_n(&ibs->allocated, __ATOMIC_ACQUIRE) && ibs->ring == ring) {
                        uint32_t rem = (ibs->engine_refs > 0u)
                                           ? __atomic_sub_fetch(&ibs->engine_refs, 1u, __ATOMIC_ACQ_REL)
                                           : 0u;
                        if (rem == 0u) {
                            __atomic_store_n(&ibs->signaled, true, __ATOMIC_RELEASE);
                        }
                    }
                }
            }
            /* Reclaim fire-and-forget (f == NULL, caller_refs == 0) fence slots immediately on completion. */
            if (s->caller_refs == 0u) {
                if (s->quarantined && a->quarantined_resources > 0u) {
                    a->quarantined_resources--;
                }
                if (a->live_resources > 0u) {
                    a->live_resources--;
                }
                a->completed_releases++;
                if (__atomic_load_n(&a->active_fence_slots, __ATOMIC_RELAXED) > 0u) {
                    (void)__atomic_sub_fetch(&a->active_fence_slots, 1u, __ATOMIC_ACQ_REL);
                }
                memset(s, 0, sizeof(*s));
            }
            advanced = true;
        }
    }
    a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
    return advanced;
}

/* DIRQL-safe bounded fence polling:
 * - At >= DISPATCH_LEVEL: busy-stalls strictly <= 50 us via ops.stall_us (zero PASSIVE calls).
 * - At PASSIVE_LEVEL: fast-polls up to 50 us then yields via ops.sleep_ms(1) up to timeout us
 *   (so MES 11.0 commands up to 2 s succeed cleanly without tripping NAGI_PHX_ERR_IRQL).
 * - NEVER touches thread scope and NEVER fabricates completion! */
static inline bool fence_poll_hit(NagiPhxAdapter *a, struct amdgpu_ring *ring, uint32_t wait_seq)
{
    uint32_t hw_seq = __atomic_load_n(ring->fence_drv.cpu_addr, __ATOMIC_ACQUIRE);
    if ((int32_t)(hw_seq - wait_seq) >= 0) {
        if (ring->idx < AMDGPU_MAX_RINGS) {
            /* acquire-load committed_wptr & sync_seq; never copy speculative ring->wptr! */
            uint64_t comm_wptr = __atomic_load_n(&a->ring_committed_wptr[ring->idx], __ATOMIC_ACQUIRE);
            (void)nagi_phx_refresh_drained_wptr(a, ring, comm_wptr, true);
        }
        return true;
    }
    return false;
}

signed long amdgpu_fence_wait_polling(struct amdgpu_ring *ring, uint32_t wait_seq, signed long timeout)
{
    NagiPhxAdapter *a = (ring && ring->adev) ? nagi_phx_from_adev(ring->adev) : NULL;
    uint32_t irql;
    signed long rem;
    uint32_t spin_limit;

    if (!a || !ring || !ring->fence_drv.cpu_addr) {
        return 0;
    }
    if (fence_poll_hit(a, ring, wait_seq)) {
        return (timeout > 0L) ? timeout : 1L;
    }
    if (timeout <= 0L) {
        return 0;
    }
    if (!a->ops.stall_us && !a->ops.sleep_ms) {
        return 0;
    }

    irql = nagi_phx_current_irql(a);
    rem = timeout;
    spin_limit = (rem > 50L) ? 50u : (uint32_t)rem;
    if (a->ops.stall_us) {
        for (uint32_t i = 0u; i < spin_limit; i++) {
            if (nagi_phx_hw_access_lost(a)) {
                return 0;
            }
            if (fence_poll_hit(a, ring, wait_seq)) {
                return (rem > 0L) ? rem : 1L;
            }
            a->ops.stall_us(a->ops.ctx, 1u);
            rem--;
        }
    }
    if (fence_poll_hit(a, ring, wait_seq)) {
        return (rem > 0L) ? rem : 1L;
    }
    /* Above PASSIVE_LEVEL, never sleep and never exceed 50 us total stall. */
    if (irql != NAGI_PHX_IRQL_PASSIVE || rem <= 0L) {
        return 0;
    }
    /* At PASSIVE_LEVEL, yield in 1 ms steps via ops.sleep_ms (or 50 us chunks if sleep_ms NULL). */
    while (rem > 0L) {
        if (nagi_phx_hw_access_lost(a)) {
            return 0;
        }
        if (fence_poll_hit(a, ring, wait_seq)) {
            return rem;
        }
        if (a->ops.sleep_ms) {
            a->ops.sleep_ms(a->ops.ctx, 1u);
            rem = (rem > 1000L) ? (rem - 1000L) : 0L;
        } else if (a->ops.stall_us) {
            uint32_t chunk = (rem > 50L) ? 50u : (uint32_t)rem;
            a->ops.stall_us(a->ops.ctx, chunk);
            rem -= (signed long)chunk;
        } else {
            break;
        }
    }
    if ((int32_t)(__atomic_load_n(ring->fence_drv.cpu_addr, __ATOMIC_ACQUIRE) - wait_seq) >= 0) {
        return 1L;
    }
    return 0;
}

struct dma_fence *dma_fence_get(struct dma_fence *fence)
{
    NagiPhxFenceSlot *slot = fence_slot_from_fence(fence);
    NagiPhxAdapter *a;
    uint64_t tok;

    if (!slot) {
        return fence;
    }
    a = slot->owner;
    tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
    if (slot->allocated) {
        slot->caller_refs++;
        slot->fence.refcount.refcount.c++;
    }
    a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
    return fence;
}

long dma_fence_wait(struct dma_fence *fence, bool intr)
{
    long rc = dma_fence_wait_timeout(fence, intr, 10000L);
    return (rc > 0L) ? 0L : ((rc == 0L) ? -ETIMEDOUT : rc);
}

void dma_fence_put(struct dma_fence *fence)
{
    NagiPhxFenceSlot *slot = fence_slot_from_fence(fence);
    NagiPhxAdapter *a;
    struct amdgpu_bo *ring_bo_to_quarantine = NULL;
    uint64_t tok;

    if (!slot) {
        return;
    }
    a = slot->owner;
    if (nagi_phx_require_irql(a, "dma_fence_put", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return;
    }
    tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
    if (slot->allocated) {
        if (slot->caller_refs > 0u) {
            slot->caller_refs--;
        }
        if (slot->caller_refs == 0u) {
            bool sig = __atomic_load_n(&slot->signaled, __ATOMIC_ACQUIRE);
            uint32_t eref = __atomic_load_n(&slot->engine_refs, __ATOMIC_ACQUIRE);
            bool halt = __atomic_load_n(&a->gpu_halt_confirmed, __ATOMIC_ACQUIRE);
            if ((eref == 0u && sig) || halt) {
                if (slot->quarantined && a->quarantined_resources > 0u) {
                    a->quarantined_resources--;
                }
                if (a->live_resources > 0u) {
                    a->live_resources--;
                }
                a->completed_releases++;
                if (__atomic_load_n(&a->active_fence_slots, __ATOMIC_RELAXED) > 0u) {
                    (void)__atomic_sub_fetch(&a->active_fence_slots, 1u, __ATOMIC_ACQ_REL);
                }
                memset(slot, 0, sizeof(*slot));
            } else if (!slot->timed_out && slot->ring == &a->adev.vcn.inst[0].ring_enc[0]) {
                /* Fire-and-forget VCN create_msg fence (caller waits on subsequent destroy_msg
                 * fence in ring order): amdgpu_fence_process reclaims caller_refs == 0 on completion. */
            } else {
                /* Unhalted timeout: quarantine fence slot, ALL active WB slots, and ring BO! */
                if (!slot->quarantined) {
                    slot->quarantined = true;
                    a->quarantined_resources++;
                }
                a->wb_quarantined_mask |= a->wb_used_mask;
                if (slot->ring && slot->ring->ring_obj) {
                    ring_bo_to_quarantine = slot->ring->ring_obj;
                }
                __atomic_store_n(&a->same_boot_rebind_forbidden, true, __ATOMIC_RELEASE);
            }
        }
    }
    a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
    if (ring_bo_to_quarantine) {
        nagi_phx_quarantine_tracked_bo(a, ring_bo_to_quarantine);
    }
    nagi_phx_reclaim_signaled_ib_slots(a);
    nagi_phx_sync_journal_quarantine(a);
}

/* Bounded poll/IRQ wait using monotonic_ns + stall_us/sleep_ms. NEVER fabricates completion! */
long dma_fence_wait_timeout(struct dma_fence *fence, bool intr, long timeout)
{
    NagiPhxFenceSlot *slot = fence_slot_from_fence(fence);
    NagiPhxAdapter *a;
    uint64_t wait_ns;
    uint64_t start_ns;
    uint32_t max_iters;

    (void)intr;
    if (!slot || timeout < 0L || !__atomic_load_n(&slot->allocated, __ATOMIC_ACQUIRE)) {
        return -EINVAL;
    }
    a = slot->owner;
    if (nagi_phx_require_irql(a, "dma_fence_wait_timeout", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }

    /* Fast check before any wait. */
    (void)amdgpu_fence_process(slot->ring);
    if (__atomic_load_n(&slot->signaled, __ATOMIC_ACQUIRE)) {
        return (timeout > 0L) ? timeout : 1L;
    }
    if (timeout == 0L) {
        return 0L;
    }
    if (!a->ops.sleep_ms && !a->ops.stall_us) {
        return (long)nagi_phx_record_trap(a, "dma_fence_wait_timeout", NAGI_PHX_ERR_NOTSUPP);
    }

    /* Cap wait to 10 s (HZ = 1000 => 1 jiffy = 1 ms = 1,000,000 ns).
     * When falling back to 50 us stall_us (no sleep_ms), scale max_iters by 20x (20 * 50 us = 1 ms). */
    wait_ns = ((uint64_t)timeout > 10000ULL) ? (10000ULL * 1000000ULL) : ((uint64_t)timeout * 1000000ULL);
    start_ns = a->ops.monotonic_ns ? a->ops.monotonic_ns(a->ops.ctx) : 0ULL;
    max_iters = (timeout > 10000L) ? 10000u : (uint32_t)timeout;
    if (max_iters == 0u) {
        max_iters = 1u;
    }
    if (!a->ops.sleep_ms) {
        max_iters *= 20u;
    }

    for (uint32_t iter = 0u; iter < max_iters; iter++) {
        if (nagi_phx_hw_access_lost(a)) {
            return NAGI_PHX_ERR_NOT_READY;
        }
        (void)amdgpu_fence_process(slot->ring);
        if (__atomic_load_n(&slot->signaled, __ATOMIC_ACQUIRE)) {
            uint64_t now_ns = a->ops.monotonic_ns ? a->ops.monotonic_ns(a->ops.ctx) : start_ns;
            uint64_t elapsed_ms = (now_ns >= start_ns) ? ((now_ns - start_ns) / 1000000ULL) : 0ULL;
            long rem = (elapsed_ms < (uint64_t)timeout) ? (long)((uint64_t)timeout - elapsed_ms) : 1L;
            return (rem > 0L) ? rem : 1L;
        }
        if (a->ops.sleep_ms) {
            a->ops.sleep_ms(a->ops.ctx, 1u);
        } else {
            a->ops.stall_us(a->ops.ctx, 50u);
        }
        if (a->ops.monotonic_ns) {
            uint64_t now_ns = a->ops.monotonic_ns(a->ops.ctx);
            if (now_ns >= start_ns && (now_ns - start_ns) >= wait_ns) {
                break;
            }
        }
    }

    (void)amdgpu_fence_process(slot->ring);
    if (__atomic_load_n(&slot->signaled, __ATOMIC_ACQUIRE)) {
        nagi_phx_reclaim_signaled_ib_slots(a);
        return 1L;
    }
    {
        uint64_t tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
        slot->timed_out = true;
        for (uint32_t j = 0u; j < slot->ib_slot_count && j < NAGI_PHX_MAX_IBS_PER_SUBMIT; j++) {
            int32_t idx = slot->ib_slot_idx[j];
            if (idx >= 0 && idx < (int32_t)NAGI_PHX_MAX_IB_SLOTS) {
                NagiPhxIbSlot *ibs = &a->ib_slots[idx];
                if (ibs->allocated && ibs->caller_refs == 0u && !ibs->quarantined) {
                    ibs->quarantined = true;
                    a->quarantined_resources++;
                }
            }
        }
        a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
    }
    return 0L; /* Timed out; NEVER fabricate completion! */
}

/* ---- IH & IRQ services ---- */
int amdgpu_irq_init(struct amdgpu_device *adev)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    int rc;
    if (!a) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_irq_init", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    rc = nagi_phx_irq_validate_msi(a);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    adev->irq.msi_enabled = true;
    adev->irq.installed = true;
    return 0;
}

static NagiPhxIhRingMeta *find_ih_meta_slot(NagiPhxAdapter *a, struct amdgpu_ih_ring *ih, bool alloc_new)
{
    for (uint32_t i = 0u; i < NAGI_PHX_MAX_IH_RINGS; i++) {
        if (a->ih_meta[i].valid && a->ih_meta[i].ring == ih) {
            return &a->ih_meta[i];
        }
    }
    if (!alloc_new) {
        return NULL;
    }
    for (uint32_t i = 0u; i < NAGI_PHX_MAX_IH_RINGS; i++) {
        if (!a->ih_meta[i].valid) {
            return &a->ih_meta[i];
        }
    }
    return NULL;
}

static void ih_ring_fini_one(NagiPhxAdapter *a, struct amdgpu_ih_ring *ih)
{
    NagiPhxIhRingMeta *meta;
    if (!a || !ih) {
        return;
    }
    meta = find_ih_meta_slot(a, ih, false);
    if (meta) {
        if (meta->rptr_wb_valid) {
            amdgpu_wb_free(&a->adev, meta->rptr_offs);
            meta->rptr_wb_valid = false;
        }
        if (meta->wptr_wb_valid) {
            amdgpu_wb_free(&a->adev, meta->wptr_offs);
            meta->wptr_wb_valid = false;
        }
        meta->ring = NULL;
        meta->valid = false;
    }
    if (ih->ring_obj) {
        amdgpu_bo_free_kernel(&ih->ring_obj, &ih->gpu_addr, (void **)&ih->ring);
    }
    ih->ring = NULL;
    ih->gpu_addr = 0ULL;
    ih->wptr_addr = 0ULL;
    ih->wptr_cpu = NULL;
    ih->rptr_addr = 0ULL;
    ih->rptr_cpu = NULL;
    ih->ring_size = 0u;
    ih->ptr_mask = 0u;
    ih->rptr = 0u;
    ih->enabled = false;
    ih->overflow = false;
}

void amdgpu_irq_fini_sw(struct amdgpu_device *adev)
{
    NagiPhxAdapter *a;
    if (!adev) {
        return;
    }
    a = nagi_phx_from_adev(adev);
    if (a) {
        /* Tear down ALL initialized IH rings (ih, ih1, ih_soft) with 0 BO/WB leaks. */
        ih_ring_fini_one(a, &adev->irq.ih_soft);
        ih_ring_fini_one(a, &adev->irq.ih1);
        ih_ring_fini_one(a, &adev->irq.ih);
    }
    for (unsigned c = 0; c < AMDGPU_IRQ_CLIENTID_MAX; c++) {
        if (adev->irq.client[c].sources) {
            kfree(adev->irq.client[c].sources);
            adev->irq.client[c].sources = NULL;
        }
    }
    adev->irq.installed = false;
    adev->irq.msi_enabled = false;
}

int amdgpu_irq_add_id(struct amdgpu_device *adev, unsigned client_id,
                      unsigned src_id, struct amdgpu_irq_src *source)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    int rc;
    if (!a || !source || client_id >= AMDGPU_IRQ_CLIENTID_MAX || src_id >= AMDGPU_MAX_IRQ_SRC_ID) {
        return -EINVAL;
    }
    rc = nagi_phx_require_irql(a, "amdgpu_irq_add_id", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    if (!adev->irq.client[client_id].sources) {
        adev->irq.client[client_id].sources = (struct amdgpu_irq_src **)nagi_phx_alloc_for(
            a, sizeof(struct amdgpu_irq_src *) * AMDGPU_MAX_IRQ_SRC_ID, "amdgpu_irq_add_id");
        if (!adev->irq.client[client_id].sources) {
            return -ENOMEM;
        }
    }
    adev->irq.client[client_id].sources[src_id] = source;
    return 0;
}

int amdgpu_irq_get(struct amdgpu_device *adev, struct amdgpu_irq_src *src, unsigned type)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!a || !src) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_irq_get", NAGI_PHX_IRQL_DISPATCH) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (nagi_phx_hw_access_lost(a)) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    int rc = nagi_phx_irq_validate_msi(a);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    if (src->funcs && src->funcs->set) {
        return src->funcs->set(adev, src, type, AMDGPU_IRQ_STATE_ENABLE);
    }
    return nagi_phx_record_trap(a, "amdgpu_irq_get", NAGI_PHX_ERR_NOTSUPP);
}

int amdgpu_irq_put(struct amdgpu_device *adev, struct amdgpu_irq_src *src, unsigned type)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!a || !src) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_irq_put", NAGI_PHX_IRQL_DISPATCH) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (nagi_phx_hw_access_lost(a)) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    if (src->funcs && src->funcs->set) {
        return src->funcs->set(adev, src, type, AMDGPU_IRQ_STATE_DISABLE);
    }
    if (!adev->irq.installed) {
        return 0; /* IRQ subsystem not installed yet (matches Linux amdgpu_irq.c) */
    }
    return nagi_phx_record_trap(a, "amdgpu_irq_put", NAGI_PHX_ERR_NOTSUPP);
}

/* Promoted M4 amdgpu_ih_ring_init: allocates GTT DMA BO + WB wptr/rptr slots for BOTH ih and ih_soft.
 * If ih_soft fails after ih succeeded, cleanly unwinds ih with 0 BO/WB leaks! */
int amdgpu_ih_ring_init(struct amdgpu_device *adev, struct amdgpu_ih_ring *ih,
                        unsigned ring_size, bool use_bus_addr)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    NagiPhxIhRingMeta *meta;
    u32 wptr_offs = 0u, rptr_offs = 0u;
    int rc;

    if (!a || !ih || ring_size < 4096u || ring_size > (1u << 20) || !is_power_of_2(ring_size)) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_ih_ring_init", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (ih->ring_obj != NULL || ih->ring != NULL) {
        return -EBUSY;
    }
    meta = find_ih_meta_slot(a, ih, true);
    if (!meta) {
        return -ENOMEM;
    }

    ih->ring_size = ring_size;
    ih->ptr_mask = ring_size - 1u;
    ih->use_bus_addr = use_bus_addr;
    ih->rptr = 0u;
    ih->enabled = false;
    ih->overflow = false;

    rc = amdgpu_bo_create_kernel(adev, (unsigned long)ring_size, 4096,
                                 AMDGPU_GEM_DOMAIN_GTT,
                                 &ih->ring_obj, &ih->gpu_addr, (void **)&ih->ring);
    if (rc != 0 || !ih->ring || ih->gpu_addr == 0ULL) {
        if (ih->ring_obj) {
            amdgpu_bo_free_kernel(&ih->ring_obj, &ih->gpu_addr, (void **)&ih->ring);
        }
        rc = (rc != 0) ? rc : -ENOMEM;
        goto err_fail;
    }
    memset(ih->ring, 0, ring_size);

    rc = amdgpu_wb_get(adev, &wptr_offs);
    if (rc != 0) {
        goto err_bo;
    }
    rc = amdgpu_wb_get(adev, &rptr_offs);
    if (rc != 0) {
        amdgpu_wb_free(adev, wptr_offs);
        goto err_bo;
    }

    ih->wptr_addr = adev->wb.gpu_addr + ((u64)wptr_offs * 4ULL);
    ih->wptr_cpu = (uint32_t *)&adev->wb.wb[wptr_offs];
    *ih->wptr_cpu = 0u;
    ih->rptr_addr = adev->wb.gpu_addr + ((u64)rptr_offs * 4ULL);
    ih->rptr_cpu = (uint32_t *)&adev->wb.wb[rptr_offs];
    *ih->rptr_cpu = 0u;

    meta->ring = ih;
    meta->valid = true;
    meta->wptr_offs = wptr_offs;
    meta->wptr_wb_valid = true;
    meta->rptr_offs = rptr_offs;
    meta->rptr_wb_valid = true;
    return 0;

err_bo:
    amdgpu_bo_free_kernel(&ih->ring_obj, &ih->gpu_addr, (void **)&ih->ring);
err_fail:
    ih->ring = NULL;
    ih->gpu_addr = 0ULL;
    ih->ring_size = 0u;
    ih->ptr_mask = 0u;
    /* If ih1 or ih_soft failed after prior IH ring(s) already succeeded, unwind prior rings with 0 leaks. */
    if (ih == &adev->irq.ih1) {
        ih_ring_fini_one(a, &adev->irq.ih);
    } else if (ih == &adev->irq.ih_soft) {
        ih_ring_fini_one(a, &adev->irq.ih1);
        ih_ring_fini_one(a, &adev->irq.ih);
    }
    return rc;
}

void amdgpu_ih_decode_iv_helper(struct amdgpu_device *adev, struct amdgpu_ih_ring *ih,
                                struct amdgpu_iv_entry *entry)
{
    uint32_t dw[8];
    uint32_t rptr;
    (void)adev;
    if (!ih || !ih->ring || !entry || ih->ptr_mask < 31u) {
        return;
    }
    /* Mask and enforce 32-byte IV entry alignment to prevent overread on corrupted rptr. */
    rptr = (ih->rptr & ih->ptr_mask) & ~31u;
    for (uint32_t i = 0; i < 8u; i++) {
        dw[i] = ih->ring[(rptr / 4u) + i];
    }
    (void)nagi_phx_irq_decode_iv(dw, &entry->client_id, &entry->src_id,
                                 &entry->ring_id, &entry->vmid, &entry->timestamp);
    /* Exact amdgpu_ih.c:284-288 additional fields */
    entry->vmid_src = (dw[0] >> 31) & 0x1u;
    entry->timestamp_src = dw[2] >> 31;
    entry->pasid = dw[3] & 0xFFFFu;
    entry->node_id = (dw[3] >> 16) & 0xFFu;
    entry->src_data[0] = dw[4];
    entry->src_data[1] = dw[5];
    entry->src_data[2] = dw[6];
    entry->src_data[3] = dw[7];
    ih->rptr += 32u;
}

u64 amdgpu_ih_decode_iv_ts_helper(struct amdgpu_ih_ring *ih, u32 rptr, s32 offset)
{
    uint32_t byte_off;
    uint32_t idx;
    uint32_t lo, hi;
    if (!ih || !ih->ring || ih->ptr_mask < 31u) {
        return 0ULL;
    }
    /* Unsigned multiply avoids signed overflow UB; mask and align to 32-byte IV boundary. */
    byte_off = (rptr + ((u32)offset * 32u)) & ih->ptr_mask & ~31u;
    idx = byte_off / 4u;
    lo = ih->ring[idx + 1u];
    hi = ih->ring[idx + 2u] & 0xFFFFu;
    return ((u64)hi << 32) | (u64)lo;
}

int nagi_phx_irq_validate_msi(const NagiPhxAdapter *adapter)
{
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (adapter->inv.msi_count_state != NAGI_PHX_MSI_COUNT_VERIFIED ||
        adapter->inv.msi_message_count != 1u ||
        adapter->inv.msi_message_number != 0u) {
        return NAGI_PHX_ERR_MSI_COUNT;
    }
    return NAGI_PHX_OK;
}

/* UB-free unsigned 48-bit IH timestamp wrap comparison (strictly after). */
static inline bool ih_ts_after_u48(uint64_t base_ts, uint64_t ev_ts)
{
    uint64_t diff = (ev_ts - base_ts) & 0xFFFFFFFFFFFFULL;
    return (diff > 0ULL) && (diff < (1ULL << 47));
}

/* ---- M4 Correlated SDMA Trap Classifier & Single-Outstanding-Job Copy-IRQ Proof (m4-r2-review.md §2) ---- */
/* Separate from nagi_phx_irq_decode_iv; DIRQL-safe; uses exact Linux v7.3 SOC21_IH_CLIENTID_GFX +
 * GFX_11_0_0__SRCID__SDMA_TRAP and Phoenix single-engine admission (inst == 0 && queue == 0). */
int nagi_phx_irq_classify_sdma_trap(const NagiPhxAdapter *adapter,
                                    uint32_t client_id,
                                    uint32_t src_id,
                                    uint32_t ring_id,
                                    uint32_t *out_instance,
                                    uint32_t *out_queue)
{
    uint32_t inst, queue;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (ring_id > 0xFFu) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (client_id != (uint32_t)SOC21_IH_CLIENTID_GFX ||
        src_id != (uint32_t)GFX_11_0_0__SRCID__SDMA_TRAP) {
        return NAGI_PHX_ERR_NOTSUPP;
    }
    inst = (ring_id >> 4) & 0xFu;
    queue = ring_id & 0xFu;
    if (adapter->adev.sdma.num_instances <= 0 ||
        inst >= (uint32_t)adapter->adev.sdma.num_instances) {
        return NAGI_PHX_ERR_INVALID;
    }
    /* Phoenix single-engine profile admits strictly instance 0, queue 0. */
    if (inst != 0u || queue != 0u) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (out_instance) {
        *out_instance = inst;
    }
    if (out_queue) {
        *out_queue = queue;
    }
    return NAGI_PHX_OK;
}

int nagi_phx_sdma_arm_copy_boundary(NagiPhxAdapter *adapter,
                                    NagiPhxSdmaCopyBoundary *boundary)
{
    uint64_t tok;
    int rc;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC || !boundary) {
        return NAGI_PHX_ERR_INVALID;
    }
    /* Require proven single-MSI configuration before arming any IRQ proof boundary. */
    rc = nagi_phx_irq_validate_msi(adapter);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    /* Reject non-48-bit timestamps, undrained ring, or unchanged WB sequence. */
    if ((boundary->min_iv_timestamp >> 48) != 0ULL ||
        boundary->rptr != boundary->wptr ||
        boundary->expected_wb_val == boundary->wb_val) {
        return NAGI_PHX_ERR_INVALID;
    }
    tok = adapter->ops.lock_acquire(adapter->ops.ctx, &adapter->sdma_copy_proof.lock_word, true);
    if (adapter->sdma_copy_proof.armed) {
        /* Single outstanding job enforced: refuse arming while prior job not drained/confirmed! */
        rc = NAGI_PHX_ERR_BUSY;
    } else {
        uint64_t eff_min_ts = boundary->min_iv_timestamp;
        bool has_min = (boundary->min_iv_timestamp != 0ULL);
        /* Never allow min_iv_timestamp == 0 (or an older timestamp) to regress below last_iv_ts! */
        if (adapter->sdma_copy_proof.has_last_iv_ts) {
            if (!has_min || ih_ts_after_u48(eff_min_ts, adapter->sdma_copy_proof.last_iv_ts)) {
                eff_min_ts = adapter->sdma_copy_proof.last_iv_ts;
            }
            has_min = true;
        }
        adapter->sdma_copy_proof.armed = true;
        adapter->sdma_copy_proof.matched_new_irq = false;
        adapter->sdma_copy_proof.ambiguous_provenance = false;
        adapter->sdma_copy_proof.has_armed_min_ts = has_min;
        adapter->sdma_copy_proof.armed_rptr = boundary->rptr;
        adapter->sdma_copy_proof.armed_wptr = boundary->wptr;
        adapter->sdma_copy_proof.armed_wb_val = boundary->wb_val;
        adapter->sdma_copy_proof.expected_wb_val = boundary->expected_wb_val;
        adapter->sdma_copy_proof.armed_irq_gen = adapter->sdma_copy_proof.current_irq_gen;
        adapter->sdma_copy_proof.armed_min_iv_ts = eff_min_ts;
        boundary->out_armed_gen = adapter->sdma_copy_proof.armed_irq_gen;
        rc = NAGI_PHX_OK;
    }
    adapter->ops.lock_release(adapter->ops.ctx, &adapter->sdma_copy_proof.lock_word, tok, true);
    return rc;
}

int nagi_phx_sdma_record_trap_irq(NagiPhxAdapter *adapter,
                                  const NagiPhxSdmaTrapEvent *ev,
                                  uint64_t *out_irq_gen)
{
    uint64_t tok;
    uint32_t inst = 0u, queue = 0u;
    int rc;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC || !ev) {
        return NAGI_PHX_ERR_INVALID;
    }
    if ((ev->iv_timestamp >> 48) != 0ULL) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (ev->msi_msg_num != 0u) {
        return NAGI_PHX_ERR_MSI_COUNT;
    }
    rc = nagi_phx_irq_classify_sdma_trap(adapter, ev->client_id, ev->src_id, ev->ring_id, &inst, &queue);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }

    tok = adapter->ops.lock_acquire(adapter->ops.ctx, &adapter->sdma_copy_proof.lock_word, true);
    if (!adapter->sdma_copy_proof.armed) {
        /* Unarmed trap (e.g. from prior IB drain): advance generation & monotonically update timestamp. */
        adapter->sdma_copy_proof.current_irq_gen++;
        if (!adapter->sdma_copy_proof.has_last_iv_ts ||
            ih_ts_after_u48(adapter->sdma_copy_proof.last_iv_ts, ev->iv_timestamp)) {
            adapter->sdma_copy_proof.last_iv_ts = ev->iv_timestamp;
            adapter->sdma_copy_proof.has_last_iv_ts = true;
        }
        adapter->sdma_copy_proof.last_msi_msg = ev->msi_msg_num;
        if (out_irq_gen) {
            *out_irq_gen = adapter->sdma_copy_proof.current_irq_gen;
        }
        adapter->ops.lock_release(adapter->ops.ctx, &adapter->sdma_copy_proof.lock_word, tok, true);
        return NAGI_PHX_OK;
    }

    /* Duplicate trap while a single-outstanding-job boundary already matched -> ambiguous provenance! */
    if (adapter->sdma_copy_proof.matched_new_irq) {
        adapter->sdma_copy_proof.ambiguous_provenance = true;
        if (out_irq_gen) {
            *out_irq_gen = adapter->sdma_copy_proof.current_irq_gen;
        }
        adapter->ops.lock_release(adapter->ops.ctx, &adapter->sdma_copy_proof.lock_word, tok, true);
        return NAGI_PHX_ERR_IO;
    }

    /* Armed copy boundary: reject delayed/stale traps delivered across the boundary!
     * 1. GPU IH 48-bit timestamp must be strictly after armed_min_iv_ts (UB-free unsigned 48-bit wrap).
     * 2. Ring consumer rptr must have advanced past armed_rptr. */
    if ((adapter->sdma_copy_proof.has_armed_min_ts &&
         !ih_ts_after_u48(adapter->sdma_copy_proof.armed_min_iv_ts, ev->iv_timestamp)) ||
        ev->observed_rptr <= adapter->sdma_copy_proof.armed_rptr) {
        adapter->sdma_copy_proof.ambiguous_provenance = true;
        if (out_irq_gen) {
            *out_irq_gen = adapter->sdma_copy_proof.current_irq_gen;
        }
        adapter->ops.lock_release(adapter->ops.ctx, &adapter->sdma_copy_proof.lock_word, tok, true);
        return NAGI_PHX_ERR_NOT_READY;
    }

    adapter->sdma_copy_proof.current_irq_gen++;
    adapter->sdma_copy_proof.matched_new_irq = true;
    adapter->sdma_copy_proof.last_matched_irq_gen = adapter->sdma_copy_proof.current_irq_gen;
    adapter->sdma_copy_proof.last_iv_ts = ev->iv_timestamp;
    adapter->sdma_copy_proof.has_last_iv_ts = true;
    adapter->sdma_copy_proof.last_msi_msg = ev->msi_msg_num;
    if (out_irq_gen) {
        *out_irq_gen = adapter->sdma_copy_proof.current_irq_gen;
    }
    adapter->ops.lock_release(adapter->ops.ctx, &adapter->sdma_copy_proof.lock_word, tok, true);
    return NAGI_PHX_OK;
}

int nagi_phx_sdma_verify_copy_proof(NagiPhxAdapter *adapter,
                                    uint32_t observed_wb_val,
                                    uint64_t observed_rptr,
                                    uint64_t expected_wptr,
                                    uint64_t observed_irq_gen)
{
    uint64_t tok;
    int rc = NAGI_PHX_OK;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    tok = adapter->ops.lock_acquire(adapter->ops.ctx, &adapter->sdma_copy_proof.lock_word, true);
    if (!adapter->sdma_copy_proof.armed) {
        rc = NAGI_PHX_ERR_NOT_READY;
    } else if (adapter->sdma_copy_proof.ambiguous_provenance) {
        rc = NAGI_PHX_ERR_IO;
    } else if (!adapter->sdma_copy_proof.matched_new_irq) {
        /* Writeback match with NO new matching interrupt after arming MUST FAIL! */
        rc = NAGI_PHX_ERR_TIMEOUT;
    } else if (observed_irq_gen <= adapter->sdma_copy_proof.armed_irq_gen ||
               observed_irq_gen != adapter->sdma_copy_proof.last_matched_irq_gen) {
        rc = NAGI_PHX_ERR_NOT_READY;
    } else if (observed_wb_val != adapter->sdma_copy_proof.expected_wb_val ||
               observed_wb_val == adapter->sdma_copy_proof.armed_wb_val) {
        rc = NAGI_PHX_ERR_IO;
    } else if (expected_wptr <= adapter->sdma_copy_proof.armed_wptr ||
               observed_rptr != expected_wptr) {
        rc = NAGI_PHX_ERR_IO;
    } else {
        /* Proof satisfied: release single-outstanding-job gate for next job. */
        adapter->sdma_copy_proof.armed = false;
        rc = NAGI_PHX_OK;
    }
    adapter->ops.lock_release(adapter->ops.ctx, &adapter->sdma_copy_proof.lock_word, tok, true);
    return rc;
}

int nagi_phx_sdma_read_ring_ptrs(const NagiPhxAdapter *adapter,
                                 uint64_t *out_rptr,
                                 uint64_t *out_wptr)
{
    const struct amdgpu_ring *sring;
    uint64_t rptr, wptr;

    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    sring = &adapter->adev.sdma.instance[0].ring;
    if (!sring->ring || !sring->rptr_cpu_addr || sring->idx >= AMDGPU_MAX_RINGS) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    rptr = (sring->funcs && sring->funcs->get_rptr)
               ? sring->funcs->get_rptr((struct amdgpu_ring *)(uintptr_t)sring)
               : 0ULL;
    wptr = __atomic_load_n(&adapter->ring_committed_wptr[sring->idx], __ATOMIC_ACQUIRE);
    if (out_rptr) {
        *out_rptr = rptr;
    }
    if (out_wptr) {
        *out_wptr = wptr;
    }
    return NAGI_PHX_OK;
}

int nagi_phx_sdma_reset_copy_boundary(NagiPhxAdapter *adapter)
{
    uint64_t tok;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    tok = adapter->ops.lock_acquire(adapter->ops.ctx, &adapter->sdma_copy_proof.lock_word, true);
    adapter->sdma_copy_proof.armed = false;
    adapter->sdma_copy_proof.matched_new_irq = false;
    adapter->sdma_copy_proof.ambiguous_provenance = false;
    adapter->ops.lock_release(adapter->ops.ctx, &adapter->sdma_copy_proof.lock_word, tok, true);
    return NAGI_PHX_OK;
}

/* ---- M4 Public Dual-IH & SDMA Direct-IB Bring-Up Helpers (PASSIVE_LEVEL) ---- */
int nagi_phx_ih_sw_init(NagiPhxAdapter *adapter)
{
    struct amdgpu_ip_block blk;
    int rc;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_require_irql(adapter, "nagi_phx_ih_sw_init", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    memset(&blk, 0, sizeof(blk));
    blk.adev = &adapter->adev;
    if (ih_v6_0_ip_block.funcs && ih_v6_0_ip_block.funcs->early_init) {
        rc = ih_v6_0_ip_block.funcs->early_init(&blk);
    }
    if (rc == 0 && ih_v6_0_ip_block.funcs && ih_v6_0_ip_block.funcs->sw_init) {
        rc = ih_v6_0_ip_block.funcs->sw_init(&blk);
    }
    /* On any partial sw_init failure (e.g. ih_soft alloc or amdgpu_irq_init MSI rejection),
     * cleanly tear down all IH rings, WB slots, and IRQ client tables with 0 leaks. */
    if (rc != 0) {
        amdgpu_irq_fini_sw(&adapter->adev);
    }
    nagi_phx_scope_leave(adapter);
    return rc;
}

int nagi_phx_ih_sw_fini(NagiPhxAdapter *adapter)
{
    struct amdgpu_ip_block blk;
    int rc;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_require_irql(adapter, "nagi_phx_ih_sw_fini", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    memset(&blk, 0, sizeof(blk));
    blk.adev = &adapter->adev;
    if (ih_v6_0_ip_block.funcs && ih_v6_0_ip_block.funcs->sw_fini) {
        rc = ih_v6_0_ip_block.funcs->sw_fini(&blk);
    } else {
        amdgpu_irq_fini_sw(&adapter->adev);
    }
    nagi_phx_scope_leave(adapter);
    return rc;
}

/* Exercises real compiled sdma_v6_0 early_init/sw_init + amdgpu_ib_get/schedule/wait/free/put
 * end-to-end through the isolated library boundary (both clean completion and unhalted timeout quarantine). */
int nagi_phx_sdma_exercise_ib(NagiPhxAdapter *adapter,
                              uint32_t timeout_ms,
                              bool complete_fence,
                              bool halt_before_cleanup,
                              uint32_t *out_wb_val)
{
    struct amdgpu_ip_block blk;
    struct amdgpu_ring *ring;
    struct amdgpu_ib ib;
    struct dma_fence *f = NULL;
    u32 wb_idx = 0u;
    int rc;
    long wrc;

    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_require_irql(adapter, "nagi_phx_sdma_exercise_ib", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    if (nagi_phx_hw_access_lost(adapter)) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    nagi_phx_clear_trap_state(adapter);
    memset(&blk, 0, sizeof(blk));
    blk.adev = &adapter->adev;
    memset(&ib, 0, sizeof(ib));

    /* Wire real compiled sdma_v6_0 ring_funcs + single-instance ring via sdma_v6_0_ip_funcs. */
    ring = &adapter->adev.sdma.instance[0].ring;
    if (!ring->ring) {
        rc = sdma_v6_0_ip_funcs.early_init(&blk);
        if (rc != 0) {
            goto out_scope;
        }
        rc = sdma_v6_0_ip_funcs.sw_init(&blk);
        if (rc != 0) {
            goto out_scope;
        }
    }

    rc = amdgpu_wb_get(&adapter->adev, &wb_idx);
    if (rc != 0) {
        goto out_fini;
    }
    adapter->adev.wb.wb[wb_idx] = 0xCAFEDEADu;

    rc = amdgpu_ib_get(&adapter->adev, NULL, 256u, AMDGPU_IB_POOL_DIRECT, &ib);
    if (rc != 0) {
        amdgpu_wb_free(&adapter->adev, wb_idx);
        goto out_fini;
    }
    ib.ptr[0] = 0x00000000u; /* SDMA NOP payload for host IB schedule exercise */
    ib.length_dw = 4u;

    rc = amdgpu_ib_schedule(ring, 1u, &ib, NULL, &f);
    if (rc != 0) {
        amdgpu_ib_free(&ib, NULL);
        if (f) {
            dma_fence_put(f);
            f = NULL;
        }
        amdgpu_wb_free(&adapter->adev, wb_idx);
        goto out_fini;
    }

    if (complete_fence && ring->fence_drv.cpu_addr) {
        /* Simulate GPU writing completion fence seq + payload WB before wait completes. */
        adapter->adev.wb.wb[wb_idx] = 0xDEADBEEFu;
        __atomic_store_n(ring->fence_drv.cpu_addr, (uint32_t)f->seqno, __ATOMIC_RELEASE);
    }

    wrc = dma_fence_wait_timeout(f, false, (long)timeout_ms);
    if (wrc == 0L) {
        rc = NAGI_PHX_ERR_TIMEOUT;
    } else if (wrc < 0L) {
        rc = (int)wrc;
    } else {
        rc = NAGI_PHX_OK;
    }
    if (out_wb_val) {
        *out_wb_val = adapter->adev.wb.wb[wb_idx];
    }

    if (halt_before_cleanup) {
        (void)nagi_phx_confirm_gpu_halt(adapter);
    }
    amdgpu_ib_free(&ib, NULL);
    dma_fence_put(f);
    amdgpu_wb_free(&adapter->adev, wb_idx);

out_fini:
    (void)sdma_v6_0_ip_funcs.sw_fini(&blk);
out_scope:
    nagi_phx_scope_leave(adapter);
    nagi_phx_sync_journal_quarantine(adapter);
    return rc;
}

/* ---- M5 Multi-IB Queue Submission, Fence Readback & IH 6.0 DPC Drain ---- */
static struct amdgpu_ring *select_queue_ring(struct amdgpu_device *adev, uint32_t queue_type)
{
    if (!adev) {
        return NULL;
    }
    switch (queue_type) {
    case NAGI_PHX_QUEUE_GFX:     return &adev->gfx.gfx_ring[0];
    case NAGI_PHX_QUEUE_COMPUTE: return &adev->gfx.compute_ring[0];
    case NAGI_PHX_QUEUE_SDMA:    return &adev->sdma.instance[0].ring;
    case NAGI_PHX_QUEUE_VCN:     return &adev->vcn.inst[0].ring_enc[0];
    default:                     return NULL;
    }
}

int nagi_phx_queue_submit_ibs_tracked(NagiPhxAdapter *adapter,
                                      uint32_t queue_type,
                                      uint32_t vmid,
                                      uint64_t vm_pd_addr,
                                      const NagiPhxIbDesc *ibs,
                                      uint32_t ib_count,
                                      uint32_t submit_flags,
                                      NagiPhxSubmitOutcome *outcome)
{
    static const uint32_t k_valid_submit_flags =
        NAGI_PHX_SUBMIT_PIPELINE_SYNC |
        NAGI_PHX_SUBMIT_MEM_SYNC |
        NAGI_PHX_SUBMIT_CTX_SWITCH;
    struct amdgpu_ring *ring;
    uint32_t seq;
    uint32_t before_traps;
    unsigned ndw;
    int rc;

    if (!outcome) {
        return NAGI_PHX_ERR_INVALID;
    }
    outcome->seq = 0u;
    outcome->commit_possible = false;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC ||
        !ibs || ib_count == 0u || ib_count > NAGI_PHX_MAX_SUBMIT_IBS ||
        (submit_flags & ~k_valid_submit_flags) != 0u) {
        return NAGI_PHX_ERR_INVALID;
    }
    /* VMIDs 8..15 are reserved exclusively for MES! Refuse any driver submission on VMID >= 8. */
    if (vmid > 7u) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_require_irql(adapter, "nagi_phx_queue_submit_ibs_ex", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    if (nagi_phx_hw_access_lost(adapter)) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    if (nagi_phx_forward_op_blocked(adapter)) {
        return nagi_phx_first_or_last_error(adapter);
    }
    ring = select_queue_ring(&adapter->adev, queue_type);
    if (!ring || !ring->ring || !ring->funcs ||
        !ring->funcs->emit_ib || !ring->funcs->emit_fence ||
        !ring->fence_drv.cpu_addr || ring->fence_drv.gpu_addr == 0ULL) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    for (uint32_t i = 0u; i < ib_count; i++) {
        /* enforce 20-bit IB_SIZE (1..0xFFFFF) and 4-byte alignment (32-byte on SDMA) for
         * EVERY descriptor (including the 16th) BEFORE amdgpu_ring_alloc (0 wptr/sync_seq drift)! */
        if (ibs[i].gpu_mc_addr == 0ULL || (ibs[i].gpu_mc_addr & 3ULL) != 0ULL ||
            ibs[i].length_dw == 0u || ibs[i].length_dw > 0xFFFFFu ||
            (queue_type == NAGI_PHX_QUEUE_SDMA && (ibs[i].gpu_mc_addr & 31ULL) != 0ULL)) {
            return NAGI_PHX_ERR_INVALID;
        }
    }

    /* Hot path (GFX/Compute/SDMA): zero thread-scope dependency, serialized directly via
     * nagi_phx_mutex_lock_for. VCN unified queue may wake/start VCN via begin_use() -> SMU/MMIO,
     * so enter thread scope strictly for NAGI_PHX_QUEUE_VCN. */
    bool vcn_scoped = (queue_type == NAGI_PHX_QUEUE_VCN);
    if (vcn_scoped) {
        if (!adapter->started || !adapter->vcn_hw_started) {
            return NAGI_PHX_ERR_NOT_READY;
        }
        rc = nagi_phx_scope_enter(adapter);
        if (rc != NAGI_PHX_OK) {
            return rc;
        }
    }
    nagi_phx_mutex_lock_for(adapter, &adapter->queue_submit_mutex[queue_type]);
    {
        uint32_t prev_seq = __atomic_load_n(&ring->fence_drv.sync_seq, __ATOMIC_ACQUIRE);
        bool native_apu = (adapter->inv.is_apu && !adapter->inv.is_passthrough);
        bool need_pipeline_sync = ((submit_flags & NAGI_PHX_SUBMIT_PIPELINE_SYNC) != 0u) || (vm_pd_addr != 0ULL);
        bool need_mem_sync = ((submit_flags & NAGI_PHX_SUBMIT_MEM_SYNC) != 0u) || (vm_pd_addr != 0ULL);
        uint32_t ctx_cntl_flags = ((submit_flags & NAGI_PHX_SUBMIT_CTX_SWITCH) != 0u)
                                      ? AMDGPU_HAVE_CTX_SWITCH
                                      : 0u;

        /* Tight per-submit ring dword budget matching emitted packets (Linux v7.3 gfx_v11_0/sdma_v6_0):
         * emit_ib_size*ib_count + emit_fence (<=12) + 16 DW margin, plus only the optional
         * barriers actually emitted for this submit. */
        ndw = (unsigned)ib_count * ring->funcs->emit_ib_size + 12u + 16u;
        if (need_pipeline_sync && ring->funcs->emit_pipeline_sync) {
            ndw += 8u;
        }
        if (vm_pd_addr != 0ULL && ring->funcs->emit_vm_flush) {
            ndw += 64u;
        }
        if (need_mem_sync && ring->funcs->emit_mem_sync) {
            ndw += 8u;
        }
        if (!native_apu && ring->funcs->emit_hdp_flush) {
            ndw += 8u;
        }
        if (queue_type == NAGI_PHX_QUEUE_GFX && ring->funcs->emit_cntxcntl) {
            ndw += 4u;
        }
        if (queue_type == NAGI_PHX_QUEUE_GFX && ring->funcs->emit_frame_cntl) {
            ndw += 4u;
        }
        if (queue_type == NAGI_PHX_QUEUE_SDMA && ring->funcs->emit_mem_sync) {
            ndw += 8u;
        }
        rc = amdgpu_ring_alloc(ring, ndw);
        if (rc != 0) {
            nagi_phx_mutex_unlock_for(adapter, &adapter->queue_submit_mutex[queue_type]);
            if (vcn_scoped) {
                nagi_phx_scope_leave(adapter);
            }
            return (rc == -ENOSPC) ? NAGI_PHX_ERR_NOSPC : rc;
        }

        before_traps = __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE);

        if (need_pipeline_sync && ring->funcs->emit_pipeline_sync) {
            ring->funcs->emit_pipeline_sync(ring);
        }
        if (vm_pd_addr != 0ULL && ring->funcs->emit_vm_flush) {
            ring->funcs->emit_vm_flush(ring, vmid, vm_pd_addr);
        }
        /* Flush L0/L1/L2 caches right after VM flush & before HDP flush / CNTX_CNTL (exact Linux amdgpu_ib.c:219-276). */
        if (need_mem_sync && ring->funcs->emit_mem_sync) {
            ring->funcs->emit_mem_sync(ring);
        }
        /* Native bare-metal x86-64 APU must NOT emit ring HDP flush; non-native emits AFTER mem_sync & BEFORE CNTX_CNTL. */
        if (!native_apu && ring->funcs->emit_hdp_flush) {
            ring->funcs->emit_hdp_flush(ring);
        }
        /* CNTX_CNTL is emitted ONLY on GFX (KGQ), NEVER on Compute (KCQ); flags=0 emits load_enable only (Linux amdgpu_ib.c:267). */
        if (queue_type == NAGI_PHX_QUEUE_GFX && ring->funcs->emit_cntxcntl) {
            ring->funcs->emit_cntxcntl(ring, ctx_cntl_flags);
        }
        /* Populate off-stack per-queue amdgpu_job (protected by queue_submit_mutex[queue_type])
         * so emit_ib encodes exact job->vmid into every IB control word (NEVER NULL / VMID 0!). */
        struct amdgpu_job *sjob = &adapter->submit_job[queue_type];
        memset(sjob, 0, sizeof(*sjob));
        sjob->vmid = vmid;
        sjob->vm_pd_addr = vm_pd_addr;
        sjob->vm_needs_flush = (vm_pd_addr != 0ULL);

        /* Bracket GFX IB execution with FRAME_CONTROL start/end (matches Linux amdgpu_ib.c:254-275). */
        if (queue_type == NAGI_PHX_QUEUE_GFX && ring->funcs->emit_frame_cntl) {
            ring->funcs->emit_frame_cntl(ring, true, false);
        }

        for (uint32_t i = 0u; i < ib_count; i++) {
            struct amdgpu_ib ib;
            memset(&ib, 0, sizeof(ib));
            ib.gpu_addr = ibs[i].gpu_mc_addr;
            ib.length_dw = ibs[i].length_dw;
            ib.flags = ibs[i].flags;
            ring->funcs->emit_ib(ring, sjob, &ib, 0u);
        }
        if (queue_type == NAGI_PHX_QUEUE_GFX && ring->funcs->emit_frame_cntl) {
            ring->funcs->emit_frame_cntl(ring, false, false);
        }
        /* Flush GL2 writeback/invalidate after SDMA IB before fence/trap so CPU sees copied bytes. */
        if (queue_type == NAGI_PHX_QUEUE_SDMA && ring->funcs->emit_mem_sync) {
            ring->funcs->emit_mem_sync(ring);
        }
        if (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps ||
            __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            amdgpu_ring_undo(ring);
            nagi_phx_mutex_unlock_for(adapter, &adapter->queue_submit_mutex[queue_type]);
            if (vcn_scoped) {
                nagi_phx_scope_leave(adapter);
            }
            return nagi_phx_first_or_last_error(adapter);
        }

        /* compute next_seq locally; emit RELEASE_MEM WITHOUT mutating ring->fence_drv.sync_seq;
         * publish sync_seq atomically ONLY at commit so public readers NEVER see uncommitted 1->2->1! */
        seq = (prev_seq == UINT32_MAX) ? 1u : (prev_seq + 1u);
        ring->funcs->emit_fence(ring, ring->fence_drv.gpu_addr, (u64)seq, AMDGPU_FENCE_FLAG_INT);
        if (ring->funcs->insert_end) {
            ring->funcs->insert_end(ring);
        }
        if (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps ||
            __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            amdgpu_ring_undo(ring);
            nagi_phx_mutex_unlock_for(adapter, &adapter->queue_submit_mutex[queue_type]);
            if (vcn_scoped) {
                nagi_phx_scope_leave(adapter);
            }
            return nagi_phx_first_or_last_error(adapter);
        }

        __atomic_store_n(&adapter->gpu_halt_confirmed, false, __ATOMIC_RELEASE);
        __atomic_store_n(&ring->fence_drv.sync_seq, seq, __ATOMIC_RELEASE);
        outcome->seq = seq;
        outcome->commit_possible = true;
        amdgpu_ring_commit(ring);
        if (ring->idx < AMDGPU_MAX_RINGS && seq != 0u) {
            uint32_t slot = seq & 63u;
            __atomic_store_n(&adapter->ring_fence_wptr_seq[ring->idx][slot], 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&adapter->ring_fence_wptr_val[ring->idx][slot], ring->wptr, __ATOMIC_RELEASE);
            __atomic_store_n(&adapter->ring_fence_wptr_seq[ring->idx][slot], seq, __ATOMIC_RELEASE);
            __atomic_store_n(&adapter->ring_fenced_wptr[ring->idx], ring->wptr, __ATOMIC_RELEASE);
        }

        if (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps ||
            __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            uint64_t tok = adapter->ops.lock_acquire(adapter->ops.ctx, &adapter->pool_lock, true);
            adapter->wb_quarantined_mask |= adapter->wb_used_mask;
            __atomic_store_n(&adapter->same_boot_rebind_forbidden, true, __ATOMIC_RELEASE);
            adapter->ops.lock_release(adapter->ops.ctx, &adapter->pool_lock, tok, true);
            if (ring->ring_obj) {
                nagi_phx_quarantine_tracked_bo(adapter, ring->ring_obj);
            }
            nagi_phx_sync_journal_quarantine(adapter);
            nagi_phx_mutex_unlock_for(adapter, &adapter->queue_submit_mutex[queue_type]);
            if (vcn_scoped) {
                nagi_phx_scope_leave(adapter);
            }
            return nagi_phx_first_or_last_error(adapter);
        }
    }
    nagi_phx_mutex_unlock_for(adapter, &adapter->queue_submit_mutex[queue_type]);
    if (vcn_scoped) {
        nagi_phx_scope_leave(adapter);
    }
    return NAGI_PHX_OK;
}

int nagi_phx_queue_submit_ibs_ex(NagiPhxAdapter *adapter,
                                 uint32_t queue_type,
                                 uint32_t vmid,
                                 uint64_t vm_pd_addr,
                                 const NagiPhxIbDesc *ibs,
                                 uint32_t ib_count,
                                 uint32_t submit_flags,
                                 uint32_t *out_fence_seq)
{
    NagiPhxSubmitOutcome outcome;
    int rc = nagi_phx_queue_submit_ibs_tracked(adapter, queue_type, vmid, vm_pd_addr,
                                               ibs, ib_count, submit_flags, &outcome);
    if (rc == NAGI_PHX_OK && out_fence_seq) {
        *out_fence_seq = outcome.seq;
    }
    return rc;
}

int nagi_phx_queue_submit_ibs(NagiPhxAdapter *adapter,
                              uint32_t queue_type,
                              uint32_t vmid,
                              uint64_t vm_pd_addr,
                              const NagiPhxIbDesc *ibs,
                              uint32_t ib_count,
                              uint32_t *out_fence_seq)
{
    return nagi_phx_queue_submit_ibs_ex(adapter,
                                        queue_type,
                                        vmid,
                                        vm_pd_addr,
                                        ibs,
                                        ib_count,
                                        NAGI_PHX_SUBMIT_PIPELINE_SYNC |
                                            NAGI_PHX_SUBMIT_MEM_SYNC |
                                            NAGI_PHX_SUBMIT_CTX_SWITCH,
                                        out_fence_seq);
}

/* DIRQL-safe fence readback (zero MMIO, zero thread-scope refs). */
int nagi_phx_queue_read_fence(const NagiPhxAdapter *adapter,
                              uint32_t queue_type,
                              uint32_t *out_completed_seq,
                              uint32_t *out_submitted_seq)
{
    const struct amdgpu_ring *ring;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    ring = select_queue_ring((struct amdgpu_device *)(uintptr_t)&adapter->adev, queue_type);
    if (!ring || !ring->fence_drv.cpu_addr) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    if (out_completed_seq) {
        *out_completed_seq = __atomic_load_n(ring->fence_drv.cpu_addr, __ATOMIC_ACQUIRE);
    }
    if (out_submitted_seq) {
        *out_submitted_seq = __atomic_load_n(&ring->fence_drv.sync_seq, __ATOMIC_ACQUIRE);
    }
    return NAGI_PHX_OK;
}

/* DIRQL-safe pure-memory/atomic queue & IH diagnostic snapshot (zero GC MMIO, zero thread-scope). */
int nagi_phx_queue_read_diag(const NagiPhxAdapter *adapter,
                             uint32_t queue_type,
                             NagiPhxQueueDiag *out_diag)
{
    const struct amdgpu_ring *ring;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC || !out_diag) {
        return NAGI_PHX_ERR_INVALID;
    }
    memset(out_diag, 0, sizeof(*out_diag));
    ring = select_queue_ring((struct amdgpu_device *)(uintptr_t)&adapter->adev, queue_type);
    if (!ring) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (!ring->ring) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    if (ring->rptr_cpu_addr) {
        if (queue_type == NAGI_PHX_QUEUE_SDMA) {
            out_diag->rptr =
                __atomic_load_n((const uint64_t *)(const void *)ring->rptr_cpu_addr, __ATOMIC_ACQUIRE) >> 2;
        } else {
            out_diag->rptr = (uint64_t)__atomic_load_n(ring->rptr_cpu_addr, __ATOMIC_ACQUIRE);
        }
    }
    out_diag->wptr = __atomic_load_n(&ring->wptr, __ATOMIC_ACQUIRE);
    out_diag->completed_seq = ring->fence_drv.cpu_addr
                                  ? __atomic_load_n(ring->fence_drv.cpu_addr, __ATOMIC_ACQUIRE)
                                  : 0u;
    out_diag->submitted_seq = __atomic_load_n(&ring->fence_drv.sync_seq, __ATOMIC_ACQUIRE);
    out_diag->eop_irq_count = (ring->idx < AMDGPU_MAX_RINGS)
                                  ? __atomic_load_n(&adapter->ring_irq[ring->idx].irq_count, __ATOMIC_ACQUIRE)
                                  : 0u;
    out_diag->cp_fault_count = __atomic_load_n(&adapter->priv_fault_count, __ATOMIC_ACQUIRE);
    out_diag->vm_fault_count = __atomic_load_n(&adapter->vm_fault_total, __ATOMIC_ACQUIRE);
    out_diag->ih_rptr = __atomic_load_n(&adapter->adev.irq.ih.rptr, __ATOMIC_ACQUIRE);
    out_diag->ih_wptr = adapter->adev.irq.ih.wptr_cpu
                            ? __atomic_load_n(adapter->adev.irq.ih.wptr_cpu, __ATOMIC_ACQUIRE)
                            : 0u;
    out_diag->reserved = 0u;
    return NAGI_PHX_OK;
}

/* Helper: match CP EOP IV (me, pipe, queue) strictly against active kernel rings (never userq). */
static struct amdgpu_ring *match_cp_eop_kernel_ring(struct amdgpu_device *adev,
                                                    const struct amdgpu_iv_entry *entry)
{
    u8 me_id, pipe_id, queue_id;
    if (!adev || !entry || adev->gfx.disable_kq) {
        return NULL;
    }
    me_id = (u8)((entry->ring_id & 0x0Cu) >> 2);
    pipe_id = (u8)(entry->ring_id & 0x03u);
    queue_id = (u8)((entry->ring_id & 0x70u) >> 4);
    if (me_id == 0u) {
        for (int i = 0; i < adev->gfx.num_gfx_rings && i < AMDGPU_MAX_GFX_RINGS; i++) {
            struct amdgpu_ring *r = &adev->gfx.gfx_ring[i];
            if (r->ring && r->fence_drv.cpu_addr &&
                r->me == me_id && r->pipe == pipe_id && r->queue == queue_id) {
                return r;
            }
        }
    } else if (me_id == 1u || me_id == 2u) {
        for (int i = 0; i < adev->gfx.num_compute_rings && i < AMDGPU_MAX_COMPUTE_RINGS; i++) {
            struct amdgpu_ring *r = &adev->gfx.compute_ring[i];
            if (r->ring && r->fence_drv.cpu_addr &&
                r->me == me_id && r->pipe == pipe_id && r->queue == queue_id) {
                return r;
            }
        }
    }
    return NULL;
}

static struct amdgpu_irq_src *lookup_irq_source(struct amdgpu_device *adev,
                                                uint32_t client_id, uint32_t src_id)
{
    if (!adev || client_id >= AMDGPU_IRQ_CLIENTID_MAX || src_id >= AMDGPU_MAX_IRQ_SRC_ID) {
        return NULL;
    }
    if (!adev->irq.client[client_id].sources) {
        return NULL;
    }
    return adev->irq.client[client_id].sources[src_id];
}

/* DISPATCH-safe IH 6.0 DPC ring drain (0 GC MMIO, exact (me,pipe,queue) kernel
 * ring matching with independent per-ring atomic EOP epoch recording, strict registered dispatch). */
int nagi_phx_irq_drain_dpc(NagiPhxAdapter *adapter,
                           uint32_t max_entries,
                           NagiPhxIrqDrainStats *out_stats)
{
    struct amdgpu_ih_ring *ih;
    NagiPhxIrqDrainStats st;
    uint32_t wptr;
    uint32_t limit;
    uint32_t total_rptr_stall_us = 0u;

    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (nagi_phx_require_irql(adapter, "nagi_phx_irq_drain_dpc", NAGI_PHX_IRQL_DISPATCH) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    memset(&st, 0, sizeof(st));
    ih = &adapter->adev.irq.ih;
    if (!ih->ring || !ih->wptr_cpu || ih->ptr_mask < 31u) {
        if (out_stats) {
            *out_stats = st;
        }
        return NAGI_PHX_ERR_NOT_READY;
    }

    wptr = __atomic_load_n(ih->wptr_cpu, __ATOMIC_ACQUIRE) & ih->ptr_mask;
    limit = max_entries ? max_entries : 64u;
    while (st.drained < limit && (ih->rptr & ih->ptr_mask) != wptr) {
        struct amdgpu_iv_entry entry;
        struct amdgpu_irq_src *src;
        memset(&entry, 0, sizeof(entry));
        amdgpu_ih_decode_iv_helper(&adapter->adev, ih, &entry);
        st.drained++;
        /* monotonically track latest observed 48-bit GPU IH timestamp. */
        if (!adapter->has_last_ih_ts || ih_ts_after_u48(adapter->last_ih_ts, entry.timestamp)) {
            __atomic_store_n(&adapter->last_ih_ts, entry.timestamp, __ATOMIC_RELEASE);
            __atomic_store_n(&adapter->has_last_ih_ts, true, __ATOMIC_RELEASE);
        }

        src = lookup_irq_source(&adapter->adev, entry.client_id, entry.src_id);

        if (entry.client_id == SOC21_IH_CLIENTID_GRBM_CP) {
            if (entry.src_id == GFX_11_0_0__SRCID__CP_EOP_INTERRUPT) {
                if (!src || !src->funcs || !src->funcs->process) {
                    /* never blindly process rings on unregistered fallback! */
                    st.unhandled_count++;
                } else {
                    struct amdgpu_ring *matched = match_cp_eop_kernel_ring(&adapter->adev, &entry);
                    if (matched && matched->idx < AMDGPU_MAX_RINGS) {
                        NagiPhxRingIrqState *ri = &adapter->ring_irq[matched->idx];
                        uint32_t hw_seq = __atomic_load_n(matched->fence_drv.cpu_addr, __ATOMIC_ACQUIRE);
                        uint32_t cur_epoch = __atomic_load_n(&ri->irq_epoch, __ATOMIC_ACQUIRE);
                        st.cp_eop_count++;
                        __atomic_store_n(&ri->last_irq_seq, hw_seq, __ATOMIC_RELEASE);
                        __atomic_store_n(&ri->last_irq_ts, entry.timestamp, __ATOMIC_RELEASE);
                        __atomic_store_n(&ri->has_last_irq_ts, true, __ATOMIC_RELEASE);
                        __atomic_store_n(&ri->last_matched_epoch, cur_epoch, __ATOMIC_RELEASE);
                        (void)__atomic_add_fetch(&ri->irq_count, 1u, __ATOMIC_ACQ_REL);
                        __atomic_store_n(&adapter->in_irq_dispatch_ring, matched->idx + 1u, __ATOMIC_RELEASE);
                    }
                    (void)src->funcs->process(&adapter->adev, src, &entry);
                    __atomic_store_n(&adapter->in_irq_dispatch_ring, 0u, __ATOMIC_RELEASE);
                }
            } else if (entry.src_id == GFX_11_0_0__SRCID__CP_BAD_OPCODE_ERROR ||
                       entry.src_id == GFX_11_0_0__SRCID__CP_PRIV_REG_FAULT ||
                       entry.src_id == GFX_11_0_0__SRCID__CP_PRIV_INSTR_FAULT) {
                st.cp_fault_count++;
                if (src && src->funcs && src->funcs->process) {
                    (void)src->funcs->process(&adapter->adev, src, &entry);
                } else {
                    (void)__atomic_add_fetch(&adapter->priv_fault_count, 1u, __ATOMIC_ACQ_REL);
                }
            } else {
                st.unhandled_count++;
            }
        } else if (entry.client_id == SOC21_IH_CLIENTID_GFX) {
            if (entry.src_id == GFX_11_0_0__SRCID__SDMA_TRAP) {
                uint32_t sdma_inst = 0u, sdma_q = 0u;
                /* M2: filter SDMA_TRAP through strict single-engine classifier and record last_irq_ts. */
                if (nagi_phx_irq_classify_sdma_trap(adapter, entry.client_id, entry.src_id,
                                                    entry.ring_id, &sdma_inst, &sdma_q) != NAGI_PHX_OK) {
                    st.unhandled_count++;
                } else {
                    struct amdgpu_ring *sring = &adapter->adev.sdma.instance[0].ring;
                    uint64_t obs_rptr;
                    NagiPhxSdmaTrapEvent trap_ev;
                    uint64_t trap_gen = 0ULL;
                    int trc;
                    st.sdma_trap_count++;
                    if (sring->fence_drv.cpu_addr) {
                        if (sring->idx < AMDGPU_MAX_RINGS) {
                            NagiPhxRingIrqState *ri = &adapter->ring_irq[sring->idx];
                            uint32_t hw_seq = __atomic_load_n(sring->fence_drv.cpu_addr, __ATOMIC_ACQUIRE);
                            uint32_t cur_epoch = __atomic_load_n(&ri->irq_epoch, __ATOMIC_ACQUIRE);
                            __atomic_store_n(&ri->last_irq_seq, hw_seq, __ATOMIC_RELEASE);
                            __atomic_store_n(&ri->last_irq_ts, entry.timestamp, __ATOMIC_RELEASE);
                            __atomic_store_n(&ri->has_last_irq_ts, true, __ATOMIC_RELEASE);
                            __atomic_store_n(&ri->last_matched_epoch, cur_epoch, __ATOMIC_RELEASE);
                            (void)__atomic_add_fetch(&ri->irq_count, 1u, __ATOMIC_ACQ_REL);
                            __atomic_store_n(&adapter->in_irq_dispatch_ring, sring->idx + 1u, __ATOMIC_RELEASE);
                        }
                        (void)amdgpu_fence_process(sring);
                        __atomic_store_n(&adapter->in_irq_dispatch_ring, 0u, __ATOMIC_RELEASE);
                    }
                    obs_rptr = (sring->funcs && sring->funcs->get_rptr && sring->rptr_cpu_addr)
                                   ? sring->funcs->get_rptr(sring) : 0ULL;
                    /* SDMA6 RPTR writeback is timer-driven (separate DMA from FENCE+TRAP).
                     * Snapshot armed boundary under lock_word, then wait within a single
                     * per-DPC <= 50 us budget if FENCE WB landed before rptr_cpu_addr flushed. */
                    if (sring->funcs && sring->funcs->get_rptr && sring->rptr_cpu_addr &&
                        sring->fence_drv.cpu_addr && adapter->ops.stall_us &&
                        total_rptr_stall_us < 50u) {
                        bool is_armed = false;
                        uint64_t snap_armed_rptr = 0ULL;
                        uint32_t snap_expected_wb = 0u;
                        uint64_t tok = adapter->ops.lock_acquire(
                            adapter->ops.ctx, &adapter->sdma_copy_proof.lock_word, true);
                        is_armed = adapter->sdma_copy_proof.armed;
                        snap_armed_rptr = adapter->sdma_copy_proof.armed_rptr;
                        snap_expected_wb = adapter->sdma_copy_proof.expected_wb_val;
                        adapter->ops.lock_release(
                            adapter->ops.ctx, &adapter->sdma_copy_proof.lock_word, tok, true);
                        if (is_armed && obs_rptr <= snap_armed_rptr &&
                            __atomic_load_n(sring->fence_drv.cpu_addr, __ATOMIC_ACQUIRE) == snap_expected_wb) {
                            while (total_rptr_stall_us < 50u && obs_rptr <= snap_armed_rptr) {
                                adapter->ops.stall_us(adapter->ops.ctx, 1u);
                                total_rptr_stall_us++;
                                obs_rptr = sring->funcs->get_rptr(sring);
                            }
                        }
                    }
                    memset(&trap_ev, 0, sizeof(trap_ev));
                    trap_ev.msi_msg_num = 0u;
                    trap_ev.client_id = entry.client_id;
                    trap_ev.src_id = entry.src_id;
                    trap_ev.ring_id = entry.ring_id;
                    trap_ev.iv_timestamp = entry.timestamp & 0xFFFFFFFFFFFFULL;
                    trap_ev.observed_rptr = obs_rptr;
                    trc = nagi_phx_sdma_record_trap_irq(adapter, &trap_ev, &trap_gen);
                    if (trc == NAGI_PHX_OK) {
                        st.sdma_trap_recorded++;
                        st.last_sdma_trap_gen = trap_gen;
                        st.last_sdma_trap_ts = trap_ev.iv_timestamp;
                    } else {
                        st.sdma_trap_rejected++;
                        st.last_sdma_trap_gen = trap_gen;
                    }
                }
            } else if (entry.src_id == GFX_11_0_0__SRCID__SDMA_FENCE) {
                struct amdgpu_ring *sring = &adapter->adev.sdma.instance[0].ring;
                st.sdma_fence_count++;
                if (sring->fence_drv.cpu_addr) {
                    (void)amdgpu_fence_process(sring);
                }
            } else if (entry.src_id == NAGI_PHX_IRQSRC_VM_FAULT) {
                /* GFXHUB UTCL2 VM fault -> patched gmc_v11_0_process_interrupt
                 * with ZERO GC/GFXHUB MMIO in DPC + deferred PASSIVE handler! */
                st.gfxhub_vm_fault_count++;
                if (src && src->funcs && src->funcs->process) {
                    (void)src->funcs->process(&adapter->adev, src, &entry);
                } else {
                    (void)__atomic_add_fetch(&adapter->vm_fault_total, 1u, __ATOMIC_ACQ_REL);
                    nagi_phx_log(adapter, 3u, "IH6 DPC: GFXHUB UTCL2 VM fault (unregistered)");
                }
            } else {
                st.unhandled_count++;
            }
        } else if (entry.client_id == SOC21_IH_CLIENTID_VMC &&
                   entry.src_id == NAGI_PHX_IRQSRC_VM_FAULT) {
            st.mmhub_vm_fault_count++;
            if (src && src->funcs && src->funcs->process) {
                (void)src->funcs->process(&adapter->adev, src, &entry);
            } else {
                (void)__atomic_add_fetch(&adapter->vm_fault_total, 1u, __ATOMIC_ACQ_REL);
                nagi_phx_log(adapter, 3u, "IH6 DPC: MMHUB VMC VM fault (unregistered)");
            }
        } else if (entry.client_id == SOC15_IH_CLIENTID_VCN &&
                   entry.src_id == VCN_4_0__SRCID__UVD_ENC_GENERAL_PURPOSE) {
            struct amdgpu_ring *vring = &adapter->adev.vcn.inst[0].ring_enc[0];
            st.vcn_unified_count++;
            if (vring->fence_drv.cpu_addr && vring->idx < AMDGPU_MAX_RINGS) {
                NagiPhxRingIrqState *ri = &adapter->ring_irq[vring->idx];
                uint32_t hw_seq = __atomic_load_n(vring->fence_drv.cpu_addr, __ATOMIC_ACQUIRE);
                uint32_t cur_epoch = __atomic_load_n(&ri->irq_epoch, __ATOMIC_ACQUIRE);
                __atomic_store_n(&ri->last_irq_seq, hw_seq, __ATOMIC_RELEASE);
                __atomic_store_n(&ri->last_irq_ts, entry.timestamp, __ATOMIC_RELEASE);
                __atomic_store_n(&ri->has_last_irq_ts, true, __ATOMIC_RELEASE);
                __atomic_store_n(&ri->last_matched_epoch, cur_epoch, __ATOMIC_RELEASE);
                (void)__atomic_add_fetch(&ri->irq_count, 1u, __ATOMIC_ACQ_REL);
                __atomic_store_n(&adapter->in_irq_dispatch_ring, vring->idx + 1u, __ATOMIC_RELEASE);
            }
            if (src && src->funcs && src->funcs->process) {
                (void)src->funcs->process(&adapter->adev, src, &entry);
            } else if (vring->fence_drv.cpu_addr) {
                (void)amdgpu_fence_process(vring);
            }
            __atomic_store_n(&adapter->in_irq_dispatch_ring, 0u, __ATOMIC_RELEASE);
        } else if (entry.client_id == SOC21_IH_CLIENTID_DF &&
                   entry.src_id == NAGI_PHX_IRQSRC_VM_FAULT) {
            st.df_fault_count++;
            if (src && src->funcs && src->funcs->process) {
                (void)src->funcs->process(&adapter->adev, src, &entry);
            } else {
                nagi_phx_log(adapter, 3u, "IH6 DPC: DF fault (unregistered)");
            }
        } else {
            st.unhandled_count++;
        }
    }

    ih->rptr &= ih->ptr_mask;
    if (ih->rptr_cpu) {
        __atomic_store_n(ih->rptr_cpu, ih->rptr, __ATOMIC_RELEASE);
    }
    if (ih->use_doorbell && !nagi_phx_hw_access_lost(adapter) &&
        !nagi_phx_forward_op_blocked(adapter) && adapter->ops.wdoorbell32) {
        amdgpu_mm_wdoorbell(&adapter->adev, ih->doorbell_index, ih->rptr);
    }
    if (out_stats) {
        *out_stats = st;
    }
    return NAGI_PHX_OK;
}

/* Paired single-final-interrupt IRQ + WB IB completion gate.
 * Requires EOP IRQ enabled, drains stale IH vectors, snapshots armed_min_ts & arms ring_irq epoch
 * BEFORE test_ib(), and requires:
 *   1. Exact single fresh EOP vector for (ring, armed_epoch) (after_irq == before_irq + 1),
 *   2. Observed WB fence sequence at EOP dispatch >= final_seq, AND
 *   3. GPU IH 48-bit timestamp strictly after armed_min_ts (rejects an older/intermediate vector
 *      delayed in the IH ring until after final WB!). */
int nagi_phx_ring_test_ib_paired(NagiPhxAdapter *a, struct amdgpu_ring *ring, long timeout_ms)
{
    NagiPhxRingIrqState *ri;
    NagiPhxIrqDrainStats drain_st;
    uint32_t armed_epoch, before_irq, after_irq, matched_epoch;
    uint32_t final_seq, irq_seq;
    uint64_t armed_min_ts, irq_ts;
    uint32_t wait_ms;
    bool had_min_ts, has_irq_ts;
    int rc;

    if (!a || !ring || !ring->funcs || !ring->funcs->test_ib || ring->idx >= AMDGPU_MAX_RINGS) {
        return NAGI_PHX_ERR_INVALID;
    }
    ri = &a->ring_irq[ring->idx];
    /* enforce per-ring EOP IRQ enable state (KGQ and KCQ tracked independently!). */
    if (!__atomic_load_n(&ri->eop_irq_enabled, __ATOMIC_ACQUIRE)) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    /* Drain any stale IH vectors before arming epoch & timestamp baseline. */
    (void)nagi_phx_irq_drain_dpc(a, 64u, &drain_st);

    had_min_ts = __atomic_load_n(&a->has_last_ih_ts, __ATOMIC_ACQUIRE);
    armed_min_ts = had_min_ts ? __atomic_load_n(&a->last_ih_ts, __ATOMIC_ACQUIRE) : 0ULL;
    armed_epoch = __atomic_add_fetch(&ri->irq_epoch, 1u, __ATOMIC_ACQ_REL);
    before_irq = __atomic_load_n(&ri->irq_count, __ATOMIC_ACQUIRE);

    rc = ring->funcs->test_ib(ring, timeout_ms);
    if (rc != 0) {
        return rc;
    }

    /* M2: bounded wait/drain loop for matching IH EOP vector so real-HW WB-before-IH arrival
     * order never causes spurious timeouts (still fails closed on WB-alone with no IRQ!). */
    wait_ms = (timeout_ms > 0L && timeout_ms <= 2000L) ? (uint32_t)timeout_ms : 50u;
    (void)nagi_phx_irq_drain_dpc(a, 64u, &drain_st);
    after_irq = __atomic_load_n(&ri->irq_count, __ATOMIC_ACQUIRE);
    if (after_irq == before_irq) {
        for (uint32_t s = 0u; s < 50u; s++) {
            if (a->ops.stall_us) {
                a->ops.stall_us(a->ops.ctx, 1u);
            }
            (void)nagi_phx_irq_drain_dpc(a, 64u, &drain_st);
            after_irq = __atomic_load_n(&ri->irq_count, __ATOMIC_ACQUIRE);
            if (after_irq != before_irq) {
                break;
            }
        }
    }
    if (after_irq == before_irq && nagi_phx_current_irql(a) == NAGI_PHX_IRQL_PASSIVE && a->ops.sleep_ms) {
        for (uint32_t m = 0u; m < wait_ms; m++) {
            a->ops.sleep_ms(a->ops.ctx, 1u);
            (void)nagi_phx_irq_drain_dpc(a, 64u, &drain_st);
            after_irq = __atomic_load_n(&ri->irq_count, __ATOMIC_ACQUIRE);
            if (after_irq != before_irq) {
                break;
            }
        }
    }

    final_seq = __atomic_load_n(&ring->fence_drv.sync_seq, __ATOMIC_ACQUIRE);
    after_irq = __atomic_load_n(&ri->irq_count, __ATOMIC_ACQUIRE);
    matched_epoch = __atomic_load_n(&ri->last_matched_epoch, __ATOMIC_ACQUIRE);
    irq_seq = __atomic_load_n(&ri->last_irq_seq, __ATOMIC_ACQUIRE);
    irq_ts = __atomic_load_n(&ri->last_irq_ts, __ATOMIC_ACQUIRE);
    has_irq_ts = __atomic_load_n(&ri->has_last_irq_ts, __ATOMIC_ACQUIRE);

    if (after_irq != (before_irq + 1u) ||
        matched_epoch != armed_epoch ||
        ((int32_t)(irq_seq - final_seq) < 0) ||
        (had_min_ts && (!has_irq_ts || !ih_ts_after_u48(armed_min_ts, irq_ts)))) {
        return NAGI_PHX_ERR_TIMEOUT; /* Missing, duplicate, stale, or intermediate-only EOP vector! */
    }
    return NAGI_PHX_OK;
}
