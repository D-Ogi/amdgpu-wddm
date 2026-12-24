/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Bucket C2: Ring, IB, Fence, IH, and IRQ Bridge Services
 * (owner: Queue & Interrupts, ADR 0022).
 */
#include "nagi_phx_internal.h"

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
    if (!a || !ring || max_dw == 0u || max_dw > 0x10000000u) {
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
    ring->ring_size = (unsigned)roundup_pow_of_two((u64)max_dw * 4ULL);
    ring->buf_mask = (ring->ring_size / 4u) - 1u;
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
    ring->fence_drv.gpu_addr = ring->fence_gpu_addr;
    ring->fence_drv.cpu_addr = ring->fence_cpu_addr;
    ring->idx = free_idx;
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
        ring->ring = NULL;
        ring->gpu_addr = 0ULL;
        ring->wptr = 0ULL;
        ring->count_dw = 0;
        ring->adev = NULL;
    }
}

int amdgpu_ring_init_mqd(struct amdgpu_ring *ring)
{
    NagiPhxAdapter *a = (ring && ring->adev) ? nagi_phx_from_adev(ring->adev) : NULL;
    return nagi_phx_record_trap(a, "amdgpu_ring_init_mqd", NAGI_PHX_ERR_NOTSUPP);
}

int amdgpu_ring_alloc(struct amdgpu_ring *ring, unsigned ndw)
{
    unsigned max_allowed;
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
    max_allowed = ring->max_dw ? ring->max_dw : (ring->ring_size / 4u);
    if (ndw > max_allowed || ndw > (ring->ring_size / 4u)) {
        return -ENOMEM;
    }
    ring->count_dw = (int)ndw;
    ring->wptr_old = ring->wptr;
    if (ring->funcs && ring->funcs->begin_use) {
        ring->funcs->begin_use(ring);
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

/* Exact Linux v7.3 amdgpu_ring.c:169-192: fetch-alignment NOP padding, mb(), set_wptr, end_use. */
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
    if (ring->funcs->set_wptr) {
        ring->funcs->set_wptr(ring);
    }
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

int amdgpu_ring_test_helper(struct amdgpu_ring *ring)
{
    if (!ring || !ring->adev) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(nagi_phx_from_adev(ring->adev), "amdgpu_ring_test_helper", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (ring->funcs && ring->funcs->test_ring) {
        return ring->funcs->test_ring(ring);
    }
    return nagi_phx_record_trap(nagi_phx_from_adev(ring->adev), "amdgpu_ring_test_helper", NAGI_PHX_ERR_NOTSUPP);
}

void amdgpu_ring_reset_helper_begin(struct amdgpu_ring *ring, struct amdgpu_fence *guilty_fence)
{
    NagiPhxAdapter *a = (ring && ring->adev) ? nagi_phx_from_adev(ring->adev) : NULL;
    (void)guilty_fence;
    (void)nagi_phx_record_trap(a, "amdgpu_ring_reset_helper_begin", NAGI_PHX_ERR_NOTSUPP);
}

int amdgpu_ring_reset_helper_end(struct amdgpu_ring *ring, struct amdgpu_fence *guilty_fence)
{
    NagiPhxAdapter *a = (ring && ring->adev) ? nagi_phx_from_adev(ring->adev) : NULL;
    (void)guilty_fence;
    return nagi_phx_record_trap(a, "amdgpu_ring_reset_helper_end", NAGI_PHX_ERR_NOTSUPP);
}

int amdgpu_ib_get(struct amdgpu_device *adev, struct amdgpu_vm *vm,
                  unsigned size, enum amdgpu_ib_pool_type pool_type,
                  struct amdgpu_ib *ib)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    (void)vm;
    (void)pool_type;
    if (!a || !ib || size == 0u) {
        return -EINVAL;
    }
    memset(ib, 0, sizeof(*ib));
    /* Fail-closed until M5 IB pool allocator provides real GPU-visible DMA addresses. */
    return nagi_phx_record_trap(a, "amdgpu_ib_get", NAGI_PHX_ERR_NOTSUPP);
}

void amdgpu_ib_free(struct amdgpu_ib *ib, struct dma_fence *f)
{
    (void)f;
    if (ib) {
        ib->ptr = NULL;
        ib->gpu_addr = 0ULL;
    }
}

int amdgpu_ib_schedule(struct amdgpu_ring *ring, unsigned num_ibs,
                       struct amdgpu_ib *ibs, struct amdgpu_job *job,
                       struct dma_fence **f)
{
    NagiPhxAdapter *a = (ring && ring->adev) ? nagi_phx_from_adev(ring->adev) : NULL;
    (void)num_ibs;
    (void)ibs;
    (void)job;
    if (f) {
        *f = NULL;
    }
    return nagi_phx_record_trap(a, "amdgpu_ib_schedule", NAGI_PHX_ERR_NOTSUPP);
}

bool amdgpu_fence_process(struct amdgpu_ring *ring)
{
    NagiPhxAdapter *a = (ring && ring->adev) ? nagi_phx_from_adev(ring->adev) : NULL;
    (void)nagi_phx_record_trap(a, "amdgpu_fence_process", NAGI_PHX_ERR_NOTSUPP);
    return false;
}

signed long amdgpu_fence_wait_polling(struct amdgpu_ring *ring, uint32_t wait_seq, signed long timeout)
{
    NagiPhxAdapter *a = (ring && ring->adev) ? nagi_phx_from_adev(ring->adev) : NULL;
    (void)wait_seq;
    (void)timeout;
    (void)nagi_phx_record_trap(a, "amdgpu_fence_wait_polling", NAGI_PHX_ERR_NOTSUPP);
    return 0; /* 0 = timed out; NEVER fabricate completion! */
}

void dma_fence_put(struct dma_fence *fence) { (void)fence; }

long dma_fence_wait_timeout(struct dma_fence *fence, bool intr, long timeout)
{
    (void)fence;
    (void)intr;
    (void)timeout;
    (void)nagi_phx_record_trap(nagi_phx_scope_current(), "dma_fence_wait_timeout", NAGI_PHX_ERR_NOTSUPP);
    return 0; /* 0 = timed out; NEVER fabricate completion! */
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

void amdgpu_irq_fini_sw(struct amdgpu_device *adev)
{
    if (!adev) {
        return;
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

int amdgpu_ih_ring_init(struct amdgpu_device *adev, struct amdgpu_ih_ring *ih,
                        unsigned ring_size, bool use_bus_addr)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    (void)ih;
    (void)ring_size;
    (void)use_bus_addr;
    /* Fail-closed until M5 IH 6.0 DMA ring + rptr/wptr allocation is wired (never leave ih->ring NULL). */
    return nagi_phx_record_trap(a, "amdgpu_ih_ring_init", NAGI_PHX_ERR_NOTSUPP);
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
