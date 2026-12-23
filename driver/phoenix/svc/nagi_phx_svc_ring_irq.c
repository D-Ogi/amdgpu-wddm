/*
 * Bucket C2: Ring, IB, Fence, IH, and IRQ Bridge Services
 * (owner: Queue & Interrupts, ADR 0022).
 */
#include "nagi_phx_internal.h"
#include "soc15_ih_clientid.h"
#include "ivsrcid/gfx/irqsrcs_gfx_11_0_0.h"

_Static_assert(NAGI_PHX_IH_CLIENTID_GFX == SOC21_IH_CLIENTID_GFX,
               "Public IH GFX client ID must match Linux v7.3 SOC21_IH_CLIENTID_GFX");
_Static_assert(NAGI_PHX_IRQSRC_SDMA_TRAP == GFX_11_0_0__SRCID__SDMA_TRAP,
               "Public SDMA_TRAP src ID must match Linux v7.3 GFX_11_0_0__SRCID__SDMA_TRAP");
_Static_assert(NAGI_PHX_IRQSRC_SDMA_FENCE == GFX_11_0_0__SRCID__SDMA_FENCE,
               "Public SDMA_FENCE src ID must match Linux v7.3 GFX_11_0_0__SRCID__SDMA_FENCE");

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
        adapter->ops.lock_release(adapter->ops.ctx, &adapter->pool_lock, tok, true);
    }
    nagi_phx_sync_journal_quarantine(adapter);
    return NAGI_PHX_OK;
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
    if (!dma.cpu_va || dma.gpu_mc_addr == 0ULL ||
        (dma.size != 0ULL && dma.size < alloc_size) ||
        nagi_phx_range_conflicts_reserved(&a->inv, dma.gpu_mc_addr, dma.size ? dma.size : alloc_size)) {
        if (a->ops.free_dma_bo) {
            a->ops.free_dma_bo(a->ops.ctx, &dma);
        }
        return -ENOMEM;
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
    NagiPhxAdapter *a;
    NagiPhxDmaBo dma_copy;
    struct amdgpu_bo *ring_bo_to_quarantine = NULL;
    bool do_free = false;
    uint64_t tok;

    (void)f;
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
    tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
    if (slot->allocated) {
        if (slot->caller_refs > 0u) {
            slot->caller_refs--;
        }
        if (slot->caller_refs == 0u) {
            bool sig = __atomic_load_n(&slot->signaled, __ATOMIC_ACQUIRE);
            uint32_t eref = __atomic_load_n(&slot->engine_refs, __ATOMIC_ACQUIRE);
            bool halt = __atomic_load_n(&a->gpu_halt_confirmed, __ATOMIC_ACQUIRE);
            if ((eref == 0u && (sig || slot->ring == NULL)) || halt) {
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
            } else {
                /* Unhalted and unsignaled: quarantine IB BO, ALL active WB slots, ring BO, and any
                 * associated caller-less (f == NULL) fence slot; zero free_dma_bo, forbid same-boot rebind! */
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
    nagi_phx_sync_journal_quarantine(a);
}

int amdgpu_ib_schedule(struct amdgpu_ring *ring, unsigned num_ibs,
                       struct amdgpu_ib *ibs, struct amdgpu_job *job,
                       struct dma_fence **f)
{
    NagiPhxAdapter *a = (ring && ring->adev) ? nagi_phx_from_adev(ring->adev) : NULL;
    NagiPhxFenceSlot *fslot = NULL;
    int32_t matched_ib_idx[NAGI_PHX_MAX_IBS_PER_SUBMIT];
    uint32_t matched_ib_cnt = 0u;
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
        !ibs || num_ibs == 0u || num_ibs > NAGI_PHX_MAX_IBS_PER_SUBMIT) {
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
        if (ibs[k].gpu_addr == 0ULL || ibs[k].length_dw == 0u) {
            return -EINVAL;
        }
        NagiPhxIbSlot *s = ib_slot_from_ib(a, &ibs[k]);
        if (s) {
            matched_ib_idx[matched_ib_cnt++] = (int32_t)(s - &a->ib_slots[0]);
        }
    }

    tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
    for (uint32_t i = 0u; i < NAGI_PHX_MAX_FENCE_SLOTS; i++) {
        if (!a->fence_slots[i].allocated && !a->fence_slots[i].quarantined) {
            fslot = &a->fence_slots[i];
            memset(fslot, 0, sizeof(*fslot));
            seq = ++ring->fence_drv.sync_seq;
            if (seq == 0u) {
                seq = ++ring->fence_drv.sync_seq;
            }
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
            break;
        }
    }
    a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);

    if (!fslot) {
        return -ENOMEM;
    }

    alloc_dw = ring->funcs->emit_frame_size + num_ibs * ring->funcs->emit_ib_size + 32u;
    rc = amdgpu_ring_alloc(ring, alloc_dw);
    if (rc != 0) {
        tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
        for (uint32_t j = 0u; j < matched_ib_cnt; j++) {
            NagiPhxIbSlot *ibs_slot = &a->ib_slots[matched_ib_idx[j]];
            if (ibs_slot->allocated && ibs_slot->engine_refs > 0u) {
                uint32_t rem = __atomic_sub_fetch(&ibs_slot->engine_refs, 1u, __ATOMIC_ACQ_REL);
                if (rem == 0u) {
                    ibs_slot->ring = NULL;
                }
            }
        }
        if (a->live_resources > 0u) {
            a->live_resources--;
        }
        memset(fslot, 0, sizeof(*fslot));
        a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
        return rc;
    }

    before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
    /* Flush HDP before emitting IB & fence (matches Linux amdgpu_ib.c). */
    amdgpu_device_flush_hdp(ring->adev, NULL);
    if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps ||
        __atomic_load_n(&a->trapped, __ATOMIC_ACQUIRE)) {
        amdgpu_ring_undo(ring);
        tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
        for (uint32_t j = 0u; j < matched_ib_cnt; j++) {
            NagiPhxIbSlot *ibs_slot = &a->ib_slots[matched_ib_idx[j]];
            if (ibs_slot->allocated && ibs_slot->engine_refs > 0u) {
                uint32_t rem = __atomic_sub_fetch(&ibs_slot->engine_refs, 1u, __ATOMIC_ACQ_REL);
                if (rem == 0u) {
                    ibs_slot->ring = NULL;
                }
            }
        }
        if (a->live_resources > 0u) {
            a->live_resources--;
        }
        memset(fslot, 0, sizeof(*fslot));
        a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
        return nagi_phx_first_or_last_error(a);
    }

    /* Committing new live GPU work invalidates any prior halt confirmation! */
    __atomic_store_n(&a->gpu_halt_confirmed, false, __ATOMIC_RELEASE);

    for (unsigned k = 0u; k < num_ibs; k++) {
        ring->funcs->emit_ib(ring, job, &ibs[k], 0u);
    }
    ring->funcs->emit_fence(ring, ring->fence_drv.gpu_addr, (u64)fslot->seq, AMDGPU_FENCE_FLAG_INT);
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
        return nagi_phx_first_or_last_error(a);
    }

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
    from_irq = (nagi_phx_current_irql(a) >= NAGI_PHX_IRQL_DISPATCH);

    tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
    for (uint32_t i = 0u; i < NAGI_PHX_MAX_FENCE_SLOTS; i++) {
        NagiPhxFenceSlot *s = &a->fence_slots[i];
        if (!__atomic_load_n(&s->allocated, __ATOMIC_ACQUIRE)) {
            continue;
        }
        if (s->ring != ring || __atomic_load_n(&s->signaled, __ATOMIC_ACQUIRE)) {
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
                memset(s, 0, sizeof(*s));
            }
            advanced = true;
        }
    }
    a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
    return advanced;
}

signed long amdgpu_fence_wait_polling(struct amdgpu_ring *ring, uint32_t wait_seq, signed long timeout)
{
    NagiPhxAdapter *a = (ring && ring->adev) ? nagi_phx_from_adev(ring->adev) : NULL;
    (void)wait_seq;
    (void)timeout;
    (void)nagi_phx_record_trap(a, "amdgpu_fence_wait_polling", NAGI_PHX_ERR_NOTSUPP);
    return 0; /* 0 = timed out; NEVER fabricate completion! */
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
                memset(slot, 0, sizeof(*slot));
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
        return 1L;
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
