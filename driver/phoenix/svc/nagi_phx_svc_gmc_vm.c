/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Bucket C1: Memory, BO, WB, GART, GTT recovery, HDP, GMC, and VM services
 * (owner: Address Space, ADR 0022).
 */
#include "nagi_phx_internal.h"

#define NAGI_AMDGPU_VMHUB_INV_ENG_BITMAP 0x1FFF3u

static NagiPhxAdapter *adapter_from_bo(struct amdgpu_bo *bo)
{
    if (!bo || !bo->tbo.bdev) {
        return NULL;
    }
    NagiPhxAdapter *a = (NagiPhxAdapter *)(void *)bo->tbo.bdev;
    return (a->magic == NAGI_PHX_ADAPTER_MAGIC) ? a : NULL;
}

/* ---- BO / TTM / WB / GART ---- */
int amdgpu_bo_init(struct amdgpu_device *adev)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!a) {
        return -EINVAL;
    }
    int rc = nagi_phx_require_irql(a, "amdgpu_bo_init", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    adev->mman.initialized = true;
    return 0;
}

void nagi_phx_quarantine_tracked_bo(NagiPhxAdapter *a, struct amdgpu_bo *bo)
{
    uint64_t tok;
    if (!a || !bo) {
        return;
    }
    tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
    for (uint32_t i = 0u; i < NAGI_PHX_MAX_TRACKED_BOS; i++) {
        if (__atomic_load_n(&a->bos[i].in_use, __ATOMIC_ACQUIRE) && &a->bos[i].bo == bo) {
            if (!a->bos[i].quarantined) {
                a->bos[i].quarantined = true;
                a->quarantined_bos++;
            }
            break;
        }
    }
    a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
}

/* Quarantine all MES DMA allocations (rings, EOP, hung_db, event_log, rsrc1,
 * mapped queue MQDs, and active WB slots) until confirmed GPU halt! */
void nagi_phx_quarantine_mes_dma(NagiPhxAdapter *a)
{
    uint64_t tok;
    if (!a) {
        return;
    }
    for (int i = 0; i < AMDGPU_MAX_MES_PIPES; i++) {
        if (a->adev.mes.ring[i].ring_obj) {
            nagi_phx_quarantine_tracked_bo(a, a->adev.mes.ring[i].ring_obj);
        }
        if (a->adev.mes.ring[i].mqd_obj) {
            nagi_phx_quarantine_tracked_bo(a, a->adev.mes.ring[i].mqd_obj);
        }
        if (a->adev.mes.eop_gpu_obj[i]) {
            nagi_phx_quarantine_tracked_bo(a, a->adev.mes.eop_gpu_obj[i]);
        }
        if (a->adev.mes.hung_queue_db_array_gpu_obj[i]) {
            nagi_phx_quarantine_tracked_bo(a, a->adev.mes.hung_queue_db_array_gpu_obj[i]);
        }
        if (a->adev.mes.resource_1[i]) {
            nagi_phx_quarantine_tracked_bo(a, a->adev.mes.resource_1[i]);
        }
    }
    if (a->adev.mes.event_log_gpu_obj) {
        nagi_phx_quarantine_tracked_bo(a, a->adev.mes.event_log_gpu_obj);
    }
    if (a->adev.gfx.gfx_ring[0].mqd_obj) {
        nagi_phx_quarantine_tracked_bo(a, a->adev.gfx.gfx_ring[0].mqd_obj);
    }
    if (a->adev.gfx.compute_ring[0].mqd_obj) {
        nagi_phx_quarantine_tracked_bo(a, a->adev.gfx.compute_ring[0].mqd_obj);
    }
    tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
    a->wb_quarantined_mask |= a->wb_used_mask;
    __atomic_store_n(&a->same_boot_rebind_forbidden, true, __ATOMIC_RELEASE);
    a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
    nagi_phx_sync_journal_quarantine(a);
}

/* Quarantine GFX/Compute/KIQ/RLC/cleaner DMA BOs & active WB slots when
 * queue unmap or stop fails under live/lost hardware until confirmed GPU halt! */
void nagi_phx_quarantine_gfx_dma(NagiPhxAdapter *a)
{
    uint64_t tok;
    if (!a) {
        return;
    }
    for (int i = 0; i < AMDGPU_MAX_GFX_RINGS; i++) {
        if (a->adev.gfx.gfx_ring[i].ring_obj) {
            nagi_phx_quarantine_tracked_bo(a, a->adev.gfx.gfx_ring[i].ring_obj);
        }
        if (a->adev.gfx.gfx_ring[i].mqd_obj) {
            nagi_phx_quarantine_tracked_bo(a, a->adev.gfx.gfx_ring[i].mqd_obj);
        }
    }
    for (int i = 0; i < AMDGPU_MAX_COMPUTE_RINGS; i++) {
        if (a->adev.gfx.compute_ring[i].ring_obj) {
            nagi_phx_quarantine_tracked_bo(a, a->adev.gfx.compute_ring[i].ring_obj);
        }
        if (a->adev.gfx.compute_ring[i].mqd_obj) {
            nagi_phx_quarantine_tracked_bo(a, a->adev.gfx.compute_ring[i].mqd_obj);
        }
    }
    if (a->adev.gfx.mec.hpd_eop_obj) {
        nagi_phx_quarantine_tracked_bo(a, a->adev.gfx.mec.hpd_eop_obj);
    }
    if (a->adev.gfx.kiq[0].eop_obj) {
        nagi_phx_quarantine_tracked_bo(a, a->adev.gfx.kiq[0].eop_obj);
    }
    if (a->adev.gfx.kiq[0].ring.ring_obj) {
        nagi_phx_quarantine_tracked_bo(a, a->adev.gfx.kiq[0].ring.ring_obj);
    }
    if (a->adev.gfx.kiq[0].ring.mqd_obj) {
        nagi_phx_quarantine_tracked_bo(a, a->adev.gfx.kiq[0].ring.mqd_obj);
    }
    if (a->adev.gfx.rlc.clear_state_obj) {
        nagi_phx_quarantine_tracked_bo(a, a->adev.gfx.rlc.clear_state_obj);
    }
    if (a->adev.gfx.rlc.save_restore_obj) {
        nagi_phx_quarantine_tracked_bo(a, a->adev.gfx.rlc.save_restore_obj);
    }
    if (a->adev.gfx.rlc.cp_table_obj) {
        nagi_phx_quarantine_tracked_bo(a, a->adev.gfx.rlc.cp_table_obj);
    }
    if (a->adev.gfx.cleaner_shader_obj) {
        nagi_phx_quarantine_tracked_bo(a, a->adev.gfx.cleaner_shader_obj);
    }
    tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
    a->wb_quarantined_mask |= a->wb_used_mask;
    __atomic_store_n(&a->same_boot_rebind_forbidden, true, __ATOMIC_RELEASE);
    a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
    nagi_phx_sync_journal_quarantine(a);
}

void nagi_phx_release_quarantined_tracked_bos(NagiPhxAdapter *a)
{
    if (!a) {
        return;
    }
    for (uint32_t i = 0u; i < NAGI_PHX_MAX_TRACKED_BOS; i++) {
        NagiPhxDmaBo dma_copy;
        bool do_free = false;
        uint64_t tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
        if (__atomic_load_n(&a->bos[i].in_use, __ATOMIC_ACQUIRE) && a->bos[i].quarantined) {
            a->bos[i].quarantined = false;
            if (a->quarantined_bos > 0u) {
                a->quarantined_bos--;
            }
            if (a->bos[i].free_deferred) {
                dma_copy = a->bos[i].dma;
                a->bos[i].free_deferred = false;
                __atomic_store_n(&a->bos[i].in_use, false, __ATOMIC_RELEASE);
                do_free = true;
            }
        }
        a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
        if (do_free && a->ops.free_dma_bo) {
            a->ops.free_dma_bo(a->ops.ctx, &dma_copy);
        }
    }
}

void amdgpu_bo_fini(struct amdgpu_device *adev)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    bool halt_ok;
    if (!a) {
        return;
    }
    if (nagi_phx_require_irql(a, "amdgpu_bo_fini", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return;
    }
    halt_ok = __atomic_load_n(&a->gpu_halt_confirmed, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < NAGI_PHX_MAX_TRACKED_BOS; i++) {
        NagiPhxDmaBo dma_copy;
        bool had_bo = false;
        uint64_t tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
        if (__atomic_load_n(&a->bos[i].in_use, __ATOMIC_ACQUIRE)) {
            if (!a->bos[i].quarantined || halt_ok) {
                dma_copy = a->bos[i].dma;
                if (a->bos[i].quarantined && a->quarantined_bos > 0u) {
                    a->quarantined_bos--;
                }
                a->bos[i].quarantined = false;
                a->bos[i].free_deferred = false;
                __atomic_store_n(&a->bos[i].in_use, false, __ATOMIC_RELEASE);
                had_bo = true;
            } else {
                a->bos[i].free_deferred = true;
            }
        }
        a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
        if (had_bo && a->ops.free_dma_bo) {
            a->ops.free_dma_bo(a->ops.ctx, &dma_copy);
        }
    }
    adev->mman.initialized = false;
}

/* Strict 44-bit system-memory DMA physical-address/range check (< 1ULL << 44, no wrap). */
static bool sys_dma_pa_valid(uint64_t pa, uint64_t size)
{
    const uint64_t limit_44 = (1ULL << 44);
    if (pa == 0ULL || size == 0ULL || (pa & 0xFFFFF00000000FFFULL) != 0ULL) {
        return false;
    }
    if (size > (UINT64_MAX - pa) || pa >= limit_44) {
        return false;
    }
    return size <= (limit_44 - pa);
}

int amdgpu_bo_create_reserved(struct amdgpu_device *adev,
                              unsigned long size, int align,
                              u32 domain, struct amdgpu_bo **bo_ptr,
                              u64 *gpu_addr, void **cpu_addr)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    NagiPhxDmaBo dma;
    struct amdgpu_bo *claimed = NULL;
    uint64_t tok;
    uint64_t eff_size;
    int rc;

    if (!a || !bo_ptr || size == 0UL) {
        return -EINVAL;
    }
    rc = nagi_phx_require_irql(a, "amdgpu_bo_create_reserved", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    if (!a->ops.alloc_dma_bo) {
        return nagi_phx_record_trap(a, "amdgpu_bo_create_reserved", NAGI_PHX_ERR_NOTSUPP);
    }
    memset(&dma, 0, sizeof(dma));
    rc = a->ops.alloc_dma_bo(a->ops.ctx, (uint64_t)size, (uint32_t)(align > 0 ? align : 4096), domain, &dma);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    eff_size = dma.size ? dma.size : (uint64_t)size;
    {
        bool bad_sys = (dma.in_system || ((domain & AMDGPU_GEM_DOMAIN_VRAM) == 0u && dma.phys_addr != 0ULL)) &&
                       !sys_dma_pa_valid(dma.phys_addr, eff_size);
        if (dma.gpu_mc_addr == 0ULL || (dma.size != 0ULL && dma.size < (uint64_t)size) ||
            (cpu_addr != NULL && dma.cpu_va == NULL) ||
            bad_sys ||
            nagi_phx_range_conflicts_reserved(&a->inv, dma.gpu_mc_addr, eff_size)) {
            if (a->ops.free_dma_bo) {
                a->ops.free_dma_bo(a->ops.ctx, &dma);
            }
            return (dma.gpu_mc_addr == 0ULL || (dma.size != 0ULL && dma.size < (uint64_t)size) ||
                    (cpu_addr != NULL && dma.cpu_va == NULL) || bad_sys) ? -ENOMEM : -EBUSY;
        }
    }
    tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
    for (uint32_t i = 0; i < NAGI_PHX_MAX_TRACKED_BOS; i++) {
        if (!__atomic_load_n(&a->bos[i].in_use, __ATOMIC_ACQUIRE)) {
            memset(&a->bos[i], 0, sizeof(a->bos[i]));
            a->bos[i].domain = domain;
            a->bos[i].dma = dma;
            a->bos[i].bo.tbo.bdev = (struct ttm_device *)(void *)a;
            a->bos[i].bo.tbo.base.size = (size_t)size;
            /* Publish payload BEFORE release-storing in_use so lockless DIRQL readers never see torn fields. */
            __atomic_store_n(&a->bos[i].in_use, true, __ATOMIC_RELEASE);
            claimed = &a->bos[i].bo;
            break;
        }
    }
    a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
    if (claimed) {
        *bo_ptr = claimed;
        if (gpu_addr) {
            *gpu_addr = dma.gpu_mc_addr;
        }
        if (cpu_addr) {
            *cpu_addr = dma.cpu_va;
        }
        return 0;
    }
    if (a->ops.free_dma_bo) {
        a->ops.free_dma_bo(a->ops.ctx, &dma);
    }
    return -ENOMEM;
}

int amdgpu_bo_create_kernel(struct amdgpu_device *adev,
                            unsigned long size, int align,
                            u32 domain, struct amdgpu_bo **bo_ptr,
                            u64 *gpu_addr, void **cpu_addr)
{
    return amdgpu_bo_create_reserved(adev, size, align, domain, bo_ptr, gpu_addr, cpu_addr);
}

void amdgpu_bo_free_kernel(struct amdgpu_bo **bo, u64 *gpu_addr, void **cpu_addr)
{
    NagiPhxAdapter *a;
    if (!bo || !*bo) {
        return;
    }
    a = adapter_from_bo(*bo);
    if (a) {
        NagiPhxDmaBo dma_copy;
        bool had_bo = false;
        uint64_t tok;
        if (nagi_phx_require_irql(a, "amdgpu_bo_free_kernel", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
            return;
        }
        tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
        for (uint32_t i = 0; i < NAGI_PHX_MAX_TRACKED_BOS; i++) {
            if (__atomic_load_n(&a->bos[i].in_use, __ATOMIC_ACQUIRE) && &a->bos[i].bo == *bo) {
                if (a->bos[i].quarantined && !__atomic_load_n(&a->gpu_halt_confirmed, __ATOMIC_ACQUIRE)) {
                    /* Quarantined ring/engine BO: defer free_dma_bo until confirmed GPU halt! */
                    a->bos[i].free_deferred = true;
                } else {
                    dma_copy = a->bos[i].dma;
                    if (a->bos[i].quarantined && a->quarantined_bos > 0u) {
                        a->quarantined_bos--;
                    }
                    a->bos[i].quarantined = false;
                    a->bos[i].free_deferred = false;
                    __atomic_store_n(&a->bos[i].in_use, false, __ATOMIC_RELEASE);
                    had_bo = true;
                }
                break;
            }
        }
        a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
        if (had_bo && a->ops.free_dma_bo) {
            a->ops.free_dma_bo(a->ops.ctx, &dma_copy);
        }
    }
    *bo = NULL;
    if (gpu_addr) {
        *gpu_addr = 0ULL;
    }
    if (cpu_addr) {
        *cpu_addr = NULL;
    }
}

u64 amdgpu_bo_gpu_offset(struct amdgpu_bo *bo)
{
    NagiPhxAdapter *a = adapter_from_bo(bo);
    if (!bo || !a) {
        return 0ULL;
    }
    if (bo == &a->gart_bo) {
        return a->inv.gart_pd_addr;
    }
    for (uint32_t i = 0; i < NAGI_PHX_MAX_TRACKED_BOS; i++) {
        if (__atomic_load_n(&a->bos[i].in_use, __ATOMIC_ACQUIRE) && &a->bos[i].bo == bo) {
            return a->bos[i].dma.gpu_mc_addr;
        }
    }
    return 0ULL;
}

void amdgpu_bo_kunmap(struct amdgpu_bo *bo) { (void)bo; }
void ttm_bo_unreserve(struct ttm_buffer_object *bo) { (void)bo; }

u64 amdgpu_csa_vaddr(struct amdgpu_device *adev)
{
    (void)adev;
    return 0ULL;
}

int amdgpu_wb_get(struct amdgpu_device *adev, u32 *wb)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    uint64_t tok;
    int rc;
    if (!a || !wb) {
        return -EINVAL;
    }
    rc = nagi_phx_require_irql(a, "amdgpu_wb_get", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    /* Synchronized lazy WB DMA BO initialization (zero double-alloc/leak under concurrent callers). */
    for (;;) {
        bool need_init = false;
        bool wait_other = false;
        tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
        if (a->wb_dma_valid) {
            a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
            break;
        }
        if (a->wb_dma_init_in_progress) {
            wait_other = true;
        } else {
            a->wb_dma_init_in_progress = true;
            need_init = true;
        }
        a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
        if (wait_other) {
            if (a->ops.sleep_ms) {
                a->ops.sleep_ms(a->ops.ctx, 1u);
            } else {
                __asm__ __volatile__("pause" : : : "memory");
            }
            continue;
        }
        if (need_init) {
            NagiPhxDmaBo dma;
            if (!a->ops.alloc_dma_bo) {
                tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
                a->wb_dma_init_in_progress = false;
                a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
                return nagi_phx_record_trap(a, "amdgpu_wb_get", NAGI_PHX_ERR_NOTSUPP);
            }
            memset(&dma, 0, sizeof(dma));
            rc = a->ops.alloc_dma_bo(a->ops.ctx, 4096ULL, 4096u, AMDGPU_GEM_DOMAIN_GTT, &dma);
            if (rc == NAGI_PHX_OK &&
                (!dma.cpu_va || dma.gpu_mc_addr == 0ULL ||
                 (dma.size != 0ULL && dma.size < 4096ULL) ||
                 (dma.in_system && !sys_dma_pa_valid(dma.phys_addr, dma.size ? dma.size : 4096ULL)) ||
                 nagi_phx_range_conflicts_reserved(&a->inv, dma.gpu_mc_addr,
                                                   dma.size ? dma.size : 4096ULL))) {
                if (a->ops.free_dma_bo) {
                    a->ops.free_dma_bo(a->ops.ctx, &dma);
                }
                rc = -ENOMEM;
            }
            tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
            if (rc == NAGI_PHX_OK) {
                a->wb_dma = dma;
                adev->wb.wb = (uint32_t *)a->wb_dma.cpu_va;
                adev->wb.gpu_addr = a->wb_dma.gpu_mc_addr;
                a->wb_dma_valid = true;
            }
            a->wb_dma_init_in_progress = false;
            a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
            if (rc != NAGI_PHX_OK) {
                return rc;
            }
            break;
        }
    }
    /* Match Linux v7.3 amdgpu_wb.c:66,104,124: 256-bit (8-dword / 32-byte) stride per WB slot! */
    tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
    for (u32 i = 0; i < 64u; i++) {
        if ((a->wb_used_mask & (1ULL << i)) == 0ULL) {
            u32 dword_off = i << 3;
            a->wb_used_mask |= (1ULL << i);
            a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
            for (u32 k = 0; k < 8u; k++) {
                adev->wb.wb[dword_off + k] = 0u;
            }
            *wb = dword_off;
            return 0;
        }
    }
    a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
    return -ENOMEM;
}

void amdgpu_wb_free(struct amdgpu_device *adev, u32 wb)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    bool force_quarantine = (wb & NAGI_PHX_WB_QUARANTINE_FLAG) != 0u;
    u32 raw_wb = wb & ~NAGI_PHX_WB_QUARANTINE_FLAG;
    u32 slot = raw_wb >> 3;
    uint64_t tok;
    if (!a) {
        return;
    }
    if (nagi_phx_require_irql(a, "amdgpu_wb_free", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return;
    }
    if ((raw_wb & 7u) == 0u && slot < 64u) {
        tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
        if (force_quarantine && !__atomic_load_n(&a->gpu_halt_confirmed, __ATOMIC_ACQUIRE)) {
            /* MES poll timed out while firmware may still write to status WB or
             * read MES ring/MQD/WPTR/hung_db/rsrc1 DMA. Quarantine the status WB slot AND all
             * MES DMA allocations permanently until confirmed GPU halt! */
            if ((a->wb_quarantined_mask & (1ULL << slot)) == 0ULL) {
                a->wb_quarantined_mask |= (1ULL << slot);
                a->mes_timeout_quarantines++;
                a->quarantined_resources++;
                __atomic_store_n(&a->same_boot_rebind_forbidden, true, __ATOMIC_RELEASE);
            }
            a->wb_free_deferred_mask |= (1ULL << slot);
            a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
            nagi_phx_quarantine_mes_dma(a);
            return;
        }
        /* Respect quarantine: defer WB slot release until confirmed GPU halt, tracking deferred mask
         * separately so confirm_gpu_halt never frees still-live ring WB slots! */
        if ((a->wb_quarantined_mask & (1ULL << slot)) == 0ULL ||
            __atomic_load_n(&a->gpu_halt_confirmed, __ATOMIC_ACQUIRE)) {
            a->wb_used_mask &= ~(1ULL << slot);
            a->wb_quarantined_mask &= ~(1ULL << slot);
            a->wb_free_deferred_mask &= ~(1ULL << slot);
        } else {
            a->wb_free_deferred_mask |= (1ULL << slot);
        }
        a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);
    }
}

int amdgpu_gart_init(struct amdgpu_device *adev)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!a) {
        return -EINVAL;
    }
    int rc = nagi_phx_require_irql(a, "amdgpu_gart_init", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    adev->gart.num_gpu_pages = (unsigned)(a->inv.gart_size >> 12);
    adev->gart.num_cpu_pages = adev->gart.num_gpu_pages;
    return 0;
}

int amdgpu_gart_table_vram_alloc(struct amdgpu_device *adev)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!a) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_gart_table_vram_alloc", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (a->inv.gart_pd_addr != 0u) {
        a->gart_bo.tbo.bdev = (struct ttm_device *)(void *)a;
        adev->gart.bo = &a->gart_bo;
        return 0;
    }
    return -ENOMEM;
}

void amdgpu_gart_table_vram_free(struct amdgpu_device *adev)
{
    if (adev) {
        adev->gart.bo = NULL;
    }
}

void amdgpu_gtt_mgr_recover(struct amdgpu_gtt_mgr *mgr)
{
    /* Recover adev directly from mgr via container_of (zero dependency on global scope). */
    NagiPhxAdapter *a = NULL;
    uint32_t restored = 0u;
    int rc = NAGI_PHX_OK;
    if (mgr) {
        struct amdgpu_device *adev = container_of(mgr, struct amdgpu_device, mman.gtt_mgr);
        a = nagi_phx_from_adev(adev);
    }
    if (!a) {
        (void)nagi_phx_record_trap(NULL, "amdgpu_gtt_mgr_recover", NAGI_PHX_ERR_TRAP);
        return;
    }
    if (nagi_phx_require_irql(a, "amdgpu_gtt_mgr_recover", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        a->gart_recover_error = NAGI_PHX_ERR_IRQL;
        return;
    }
    a->gart_recover_calls++;
    if (!a->ops.recover_gart) {
        a->gart_recover_error = nagi_phx_record_trap(a, "amdgpu_gtt_mgr_recover", NAGI_PHX_ERR_NOTSUPP);
        return;
    }
    a->gart_recover_error = NAGI_PHX_OK;
    rc = a->ops.recover_gart(a->ops.ctx, &restored);
    if (rc != NAGI_PHX_OK) {
        a->gart_recover_error = rc;
    }
}

void amdgpu_gem_force_release(struct amdgpu_device *adev)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!a) {
        return;
    }
    if (nagi_phx_require_irql(a, "amdgpu_gem_force_release", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return;
    }
    if (a->ops.release_all_bos) {
        a->ops.release_all_bos(a->ops.ctx);
    }
}

/* ---- HDP flush/invalidate (DIRQL-safe, zero global scope touch) ---- */
void amdgpu_device_flush_hdp(struct amdgpu_device *adev, struct amdgpu_ring *ring)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!a) {
        return;
    }
    if (a->inv.is_apu && !a->inv.is_passthrough) {
        return;
    }
    (void)__atomic_add_fetch(&a->hdp_device_flushes, 1u, __ATOMIC_ACQ_REL);
    if (adev->hdp.funcs && adev->hdp.funcs->flush_hdp) {
        adev->hdp.funcs->flush_hdp(adev, ring);
    }
}

void amdgpu_hdp_flush(struct amdgpu_device *adev, struct amdgpu_ring *ring)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!a) {
        return;
    }
    (void)__atomic_add_fetch(&a->hdp_direct_flushes, 1u, __ATOMIC_ACQ_REL);
    if (adev->hdp.funcs && adev->hdp.funcs->flush_hdp) {
        adev->hdp.funcs->flush_hdp(adev, ring);
    }
}

void amdgpu_hdp_invalidate(struct amdgpu_device *adev, struct amdgpu_ring *ring)
{
    if (adev && adev->hdp.funcs && adev->hdp.funcs->invalidate_hdp) {
        adev->hdp.funcs->invalidate_hdp(adev, ring);
    }
}

/* ---- GMC & VM services ---- */
u64 amdgpu_gmc_pd_addr(struct amdgpu_bo *bo)
{
    NagiPhxAdapter *a = adapter_from_bo(bo);
    if (!bo || !a) {
        if (!a) {
            a = nagi_phx_scope_current();
        }
        (void)nagi_phx_record_trap(a, "amdgpu_gmc_pd_addr", NAGI_PHX_ERR_INVALID);
        return 0ULL;
    }
    /* Match Linux v7.3 amdgpu_gmc.c (GFX11): encode AMDGPU_PTE_VALID (+ SYSTEM|SNOOPED for system PDs)
     * and translate VRAM MC -> PA so CONTEXT0_PAGE_TABLE_BASE_ADDR_* programs a valid hardware PDE. */
    if (bo == &a->gart_bo) {
        u64 pa = a->inv.gart_pd_addr;
        u64 flags = AMDGPU_PTE_VALID;
        u64 eff_len = a->inv.gart_pd_size ? a->inv.gart_pd_size : 4096ULL;
        if (a->inv.gart_pd_in_system) {
            if (!sys_dma_pa_valid(pa, eff_len)) {
                (void)nagi_phx_record_trap(a, "amdgpu_gmc_pd_addr", NAGI_PHX_ERR_INVALID);
                return 0ULL;
            }
            flags |= AMDGPU_PTE_SYSTEM | AMDGPU_PTE_SNOOPED;
        } else {
            if (pa == 0ULL || (pa & 0xFFFF000000000FFFULL) != 0ULL) {
                (void)nagi_phx_record_trap(a, "amdgpu_gmc_pd_addr", NAGI_PHX_ERR_INVALID);
                return 0ULL;
            }
        }
        return pa | flags;
    }
    for (uint32_t i = 0; i < NAGI_PHX_MAX_TRACKED_BOS; i++) {
        if (__atomic_load_n(&a->bos[i].in_use, __ATOMIC_ACQUIRE) && &a->bos[i].bo == bo) {
            u64 pa;
            u64 flags = AMDGPU_PTE_VALID;
            bool in_sys = a->bos[i].dma.in_system || ((a->bos[i].domain & AMDGPU_GEM_DOMAIN_VRAM) == 0u);
            if (!in_sys) {
                pa = amdgpu_gmc_vram_mc2pa(&a->adev, a->bos[i].dma.gpu_mc_addr);
                if (pa == 0ULL || (pa & 0xFFFF000000000FFFULL) != 0ULL) {
                    (void)nagi_phx_record_trap(a, "amdgpu_gmc_pd_addr", NAGI_PHX_ERR_INVALID);
                    return 0ULL;
                }
            } else {
                u64 eff_len = a->bos[i].dma.size ? a->bos[i].dma.size : (u64)a->bos[i].bo.tbo.base.size;
                pa = a->bos[i].dma.phys_addr;
                if (!sys_dma_pa_valid(pa, eff_len ? eff_len : 4096ULL)) {
                    (void)nagi_phx_record_trap(a, "amdgpu_gmc_pd_addr", NAGI_PHX_ERR_INVALID);
                    return 0ULL;
                }
                flags |= AMDGPU_PTE_SYSTEM | AMDGPU_PTE_SNOOPED;
            }
            return pa | flags;
        }
    }
    (void)nagi_phx_record_trap(a, "amdgpu_gmc_pd_addr", NAGI_PHX_ERR_INVALID);
    return 0ULL;
}

u64 amdgpu_gmc_vram_mc2pa(struct amdgpu_device *adev, u64 mc_addr)
{
    if (!adev) {
        return 0ULL;
    }
    return mc_addr - adev->gmc.vram_start + adev->vm_manager.vram_base_offset;
}

static u32 compute_hub_inv_eng_mask(const struct amdgpu_device *adev)
{
    u32 mask = NAGI_AMDGPU_VMHUB_INV_ENG_BITMAP;
    if (adev->enable_mes) {
        mask &= ~(1u << 5);
    }
    if (adev->enable_uni_mes) {
        mask &= ~(1u << 6);
    }
    if (adev->enable_umsch_mm) {
        mask &= ~(1u << 3);
    }
    return mask;
}

int amdgpu_gmc_allocate_vm_inv_eng(struct amdgpu_device *adev)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!adev || !a) {
        return -EINVAL;
    }
    for (unsigned i = 0; i < adev->num_rings; i++) {
        struct amdgpu_ring *ring = adev->rings[i];
        uint32_t eng = 0u;
        if (!ring || ring->no_scheduler) {
            continue;
        }
        if (nagi_phx_addr_alloc_vm_inv_eng(a, ring->vm_hub, &eng) != NAGI_PHX_OK) {
            return -EINVAL;
        }
        ring->vm_inv_eng = eng;
    }
    return 0;
}

void amdgpu_gmc_vram_location(struct amdgpu_device *adev, struct amdgpu_gmc *mc, u64 base)
{
    if (!adev || !mc) {
        return;
    }
    mc->vram_start = base;
    mc->vram_end = (mc->mc_vram_size > 0u) ? (base + mc->mc_vram_size - 1u) : base;
    /* Match Linux v7.3 amdgpu_gmc.c:231-234 so SYSTEM_APERTURE stays synced with vram_location. */
    mc->fb_start = mc->vram_start;
    mc->fb_end = mc->vram_end;
}

void amdgpu_gmc_gart_location(struct amdgpu_device *adev, struct amdgpu_gmc *mc,
                              enum amdgpu_gart_placement placement)
{
    (void)adev;
    (void)placement;
    if (!mc) {
        return;
    }
    if (mc->gart_start == 0u) {
        mc->gart_start = (mc->vram_end + 1u + 0xFFFFFULL) & ~0xFFFFFULL;
        mc->gart_end = (mc->gart_size > 0u) ? (mc->gart_start + mc->gart_size - 1u) : mc->gart_start;
    }
}

void amdgpu_gmc_agp_location(struct amdgpu_device *adev, struct amdgpu_gmc *mc)
{
    (void)adev;
    if (mc) {
        mc->agp_start = 0xFFFFFFFFFFFFULL;
        mc->agp_end = 0ULL;
        mc->agp_size = 0ULL;
    }
}

void amdgpu_gmc_set_agp_default(struct amdgpu_device *adev, struct amdgpu_gmc *mc)
{
    amdgpu_gmc_agp_location(adev, mc);
}

void amdgpu_gmc_set_gart_size(struct amdgpu_device *adev, u64 default_size)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (adev && a) {
        adev->gmc.gart_size = a->inv.gart_size ? a->inv.gart_size : (default_size ? default_size : (512ULL * 1024ULL * 1024ULL));
    }
}

int amdgpu_gmc_get_vram_info(struct amdgpu_device *adev,
                             int *vram_width, int *vram_type, int *vram_vendor)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!a) {
        return -EINVAL;
    }
    adev->gmc.real_vram_size = a->inv.vram_size;
    adev->gmc.mc_vram_size = a->inv.vram_size;
    if (vram_width) {
        *vram_width = 128;
    }
    if (vram_type) {
        *vram_type = AMDGPU_VRAM_TYPE_LPDDR5;
    }
    if (vram_vendor) {
        *vram_vendor = 0;
    }
    return 0;
}

/* Exact Linux v7.3 amdgpu_gmc.c:1022-1042 VM fault mask programming (DIRQL-safe, power-gated). */
void amdgpu_gmc_set_vm_fault_masks(struct amdgpu_device *adev, int hub_type, bool enable)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    struct amdgpu_vmhub *hub;
    uint32_t before_traps;
    if (!a || !adev || hub_type < 0 || hub_type >= AMDGPU_MAX_VMHUBS) {
        return;
    }
    if (nagi_phx_hw_access_lost(a)) {
        return;
    }
    if (hub_type == AMDGPU_GFXHUB(0) && nagi_phx_get_power_state(a) != NAGI_PHX_GFX_POWER_ON) {
        return;
    }
    hub = &adev->vmhub[hub_type];
    if (hub->vm_context0_cntl == 0u) {
        return;
    }
    before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
    for (u32 i = 0; i < 16u; i++) {
        u32 reg = hub->vm_context0_cntl + hub->ctx_distance * i;
        u32 tmp = amdgpu_device_rreg(adev, reg, 0u);
        if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
            break;
        }
        if (enable) {
            tmp |= hub->vm_cntx_cntl_vm_fault;
        } else {
            tmp &= ~hub->vm_cntx_cntl_vm_fault;
        }
        amdgpu_device_wreg(adev, reg, tmp, 0u);
        if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
            break;
        }
    }
}

void amdgpu_gmc_fw_reg_write_reg_wait(struct amdgpu_device *adev, u32 reg0, u32 reg1,
                                      u32 ref, u32 mask, u32 xcc_inst)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!a || !adev) {
        (void)nagi_phx_record_trap(a, "amdgpu_gmc_fw_reg_write_reg_wait", NAGI_PHX_ERR_INVALID);
        return;
    }
    if (nagi_phx_require_irql(a, "amdgpu_gmc_fw_reg_write_reg_wait", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return;
    }
    if (!adev->mes.ring[0].sched.ready) {
        (void)nagi_phx_record_trap(a, "amdgpu_gmc_fw_reg_write_reg_wait", NAGI_PHX_ERR_NOT_READY);
        return;
    }
    (void)nagi_phx_mes_reg_write_reg_wait(adev, reg0, reg1, ref, mask, xcc_inst);
}

int amdgpu_gmc_handle_retry_fault(struct amdgpu_device *adev,
                                  struct amdgpu_iv_entry *entry,
                                  u64 addr, u32 cam_index,
                                  u32 node_id, bool write_fault)
{
    /* non-trapping DPC handler (noretry=1 disables retry faults, but if hardware ever
     * delivers one, log and return 0 cleanly without bugchecking the system). */
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    (void)entry;
    (void)addr;
    (void)cam_index;
    (void)node_id;
    (void)write_fault;
    if (a) {
        (void)__atomic_add_fetch(&a->retry_fault_count, 1u, __ATOMIC_ACQ_REL);
        nagi_phx_log(a, 2u, "amdgpu_gmc_handle_retry_fault: unexpected retry fault ignored (noretry=1)");
    }
    return 0;
}

void amdgpu_vm_adjust_size(struct amdgpu_device *adev, u32 min_vm_size,
                           u32 fragment_size_default, unsigned max_level,
                           unsigned max_bits)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    (void)min_vm_size;
    (void)fragment_size_default;
    (void)max_bits;
    if (adev && a) {
        adev->vm_manager.num_level = a->inv.vm_num_level ? a->inv.vm_num_level : max_level;
        adev->vm_manager.block_size = a->inv.vm_block_size ? a->inv.vm_block_size : 9u;
        adev->vm_manager.max_pfn = a->inv.vm_max_pfn ? a->inv.vm_max_pfn : (1ULL << 36);
    }
}

static void reset_vm_allocations(NagiPhxAdapter *a)
{
    if (!a) {
        return;
    }
    __atomic_store_n(&a->vmid_used_mask, 0u, __ATOMIC_RELEASE);
    for (uint32_t hub = 0u; hub < AMDGPU_MAX_VMHUBS; hub++) {
        __atomic_store_n(&a->vm_inv_eng_used[hub], 0u, __ATOMIC_RELEASE);
    }
}

void amdgpu_vm_manager_init(struct amdgpu_device *adev)
{
    reset_vm_allocations(nagi_phx_from_adev(adev));
}

void amdgpu_vm_manager_fini(struct amdgpu_device *adev)
{
    reset_vm_allocations(nagi_phx_from_adev(adev));
}

void amdgpu_vmid_reset_all(struct amdgpu_device *adev)
{
    reset_vm_allocations(nagi_phx_from_adev(adev));
}

struct amdgpu_task_info *amdgpu_vm_get_task_info_pasid(struct amdgpu_device *adev, u32 pasid)
{
    (void)adev;
    (void)pasid;
    return NULL;
}

void amdgpu_vm_put_task_info(struct amdgpu_task_info *task_info) { (void)task_info; }
void amdgpu_vm_print_task_info(struct amdgpu_device *adev, struct amdgpu_task_info *task_info)
{
    (void)adev;
    (void)task_info;
}

/* DISPATCH-safe VM fault capture with ZERO GC/GFXHUB MMIO and ZERO scope_syms.
 * Records bounded lock-free fault record with storm containment, marks active in-flight fence jobs
 * with -EFAULT, and schedules the power-checked PASSIVE_LEVEL deferred fault worker. */
void amdgpu_vm_update_fault_cache(struct amdgpu_device *adev, unsigned int pasid,
                                  uint64_t addr, uint32_t status, unsigned int vmhub)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    uint64_t tok;
    uint32_t used;
    if (!a) {
        return;
    }
    tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
    (void)__atomic_add_fetch(&a->vm_fault_total, 1u, __ATOMIC_ACQ_REL);
    used = a->vm_fault_head - a->vm_fault_tail;
    if (used < NAGI_PHX_MAX_VM_FAULTS) {
        NagiPhxVmFaultRecord *rec = &a->vm_faults[a->vm_fault_head % NAGI_PHX_MAX_VM_FAULTS];
        rec->addr = addr;
        rec->pasid = (uint32_t)pasid;
        rec->vmhub = (uint32_t)vmhub;
        rec->vmid = status & 0xFu;
        rec->ring_id = (status >> 8) & 0xFFu;
        rec->retry_fault = (status & 0x10000u) != 0u;
        rec->write_fault = (status & 0x20000u) != 0u;
        a->vm_fault_head++;
    } else {
        a->vm_fault_storm_suppressed++;
    }
    /* Mark any active unsignaled fence jobs on this hub as faulted (-EFAULT). */
    for (uint32_t i = 0u; i < NAGI_PHX_MAX_FENCE_SLOTS; i++) {
        NagiPhxFenceSlot *s = &a->fence_slots[i];
        if (__atomic_load_n(&s->allocated, __ATOMIC_ACQUIRE) &&
            !__atomic_load_n(&s->signaled, __ATOMIC_ACQUIRE) &&
            s->ring && s->ring->vm_hub == vmhub) {
            s->fence.error = -EFAULT;
        }
    }
    a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);

    if (a->ops.schedule_work && a->ops.cancel_work_sync && a->vm_fault_work.func) {
        (void)schedule_work(&a->vm_fault_work);
    }
}

/* PASSIVE_LEVEL deferred VM fault handler (drained on teardown).
 * Performs power-checked fault status read + clear ONLY when hardware is live and
 * GFXHUB is confirmed POWER_ON (ZERO GC MMIO if unpowered / GFXOFF / D3). */
void nagi_phx_vm_fault_work_handler(struct work_struct *w)
{
    NagiPhxAdapter *a;
    uint64_t tok;
    bool saw_gfxhub = false;
    bool saw_mmhub = false;
    uint32_t drained = 0u;

    if (!w || !w->owner) {
        return;
    }
    a = (NagiPhxAdapter *)w->owner;
    if (a->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return;
    }
    if (nagi_phx_require_irql(a, "nagi_phx_vm_fault_work_handler", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return;
    }

    tok = a->ops.lock_acquire(a->ops.ctx, &a->pool_lock, true);
    while (a->vm_fault_tail != a->vm_fault_head && drained < NAGI_PHX_MAX_VM_FAULTS) {
        const NagiPhxVmFaultRecord *rec = &a->vm_faults[a->vm_fault_tail % NAGI_PHX_MAX_VM_FAULTS];
        if (rec->vmhub == AMDGPU_GFXHUB(0)) {
            saw_gfxhub = true;
        } else if (rec->vmhub == AMDGPU_MMHUB0(0)) {
            saw_mmhub = true;
        }
        a->vm_fault_tail++;
        drained++;
    }
    a->vm_fault_deferred_runs++;
    a->ops.lock_release(a->ops.ctx, &a->pool_lock, tok, true);

    if (drained == 0u || nagi_phx_hw_access_lost(a) || nagi_phx_forward_op_blocked(a)) {
        return;
    }
    /* M3: Serialize GFXOFF / Mode 2 / stop power-state transitions against deferred GC/GFXHUB MMIO
     * by holding nagi_phx_gfxoff_lock across the power check and fault register read/clear! */
    nagi_phx_gfxoff_lock(a);
    if (!nagi_phx_hw_access_lost(a) && !nagi_phx_forward_op_blocked(a)) {
        if (saw_gfxhub && nagi_phx_get_power_state(a) == NAGI_PHX_GFX_POWER_ON) {
            struct amdgpu_vmhub *hub = &a->adev.vmhub[AMDGPU_GFXHUB(0)];
            if (hub->vm_l2_pro_fault_status != 0u && hub->vm_l2_pro_fault_cntl != 0u) {
                (void)amdgpu_device_rreg(&a->adev, hub->vm_l2_pro_fault_status, 0u);
                a->vm_fault_last_status = amdgpu_device_rreg(&a->adev, hub->vm_l2_pro_fault_status, 0u);
                if (!nagi_phx_forward_op_blocked(a)) {
                    u32 cntl = amdgpu_device_rreg(&a->adev, hub->vm_l2_pro_fault_cntl, 0u);
                    amdgpu_device_wreg(&a->adev, hub->vm_l2_pro_fault_cntl, cntl | 1u, 0u);
                }
            }
        }
        if (saw_mmhub && !nagi_phx_hw_access_lost(a) && !nagi_phx_forward_op_blocked(a)) {
            struct amdgpu_vmhub *hub = &a->adev.vmhub[AMDGPU_MMHUB0(0)];
            if (hub->vm_l2_pro_fault_status != 0u && hub->vm_l2_pro_fault_cntl != 0u) {
                a->vm_fault_last_status = amdgpu_device_rreg(&a->adev, hub->vm_l2_pro_fault_status, 0u);
                if (!nagi_phx_forward_op_blocked(a)) {
                    u32 cntl = amdgpu_device_rreg(&a->adev, hub->vm_l2_pro_fault_cntl, 0u);
                    amdgpu_device_wreg(&a->adev, hub->vm_l2_pro_fault_cntl, cntl | 1u, 0u);
                }
            }
        }
    }
    nagi_phx_gfxoff_unlock(a);
}

/* ---- Public Address Space Owner boundary API (nagi_phoenix_api.h) ---- */
int nagi_phx_addr_init_nbio_mmhub(NagiPhxAdapter *adapter)
{
    int rc;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_require_irql(adapter, "nagi_phx_addr_init_nbio_mmhub", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    if (nagi_phx_hw_access_lost(adapter)) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    if (!adapter->adev.gart.bo) {
        return NAGI_PHX_ERR_INVALID;
    }
    nagi_phx_clear_trap_state(adapter);
    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    adapter->adev.nbio.funcs->remap_hdp_registers(&adapter->adev);
    if (!__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        adapter->adev.nbio.funcs->mc_access_enable(&adapter->adev, true);
    }
    if (!__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        adapter->adev.nbio.funcs->enable_doorbell_aperture(&adapter->adev, true);
    }
    if (!__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE) &&
        adapter->adev.nbio.funcs->enable_doorbell_selfring_aperture) {
        adapter->adev.nbio.funcs->enable_doorbell_selfring_aperture(&adapter->adev, true);
    }
    if (!__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        adapter->adev.mmhub.funcs->init(&adapter->adev);
    }
    if (!__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        rc = adapter->adev.mmhub.funcs->gart_enable(&adapter->adev);
    }
    nagi_phx_scope_leave(adapter);
    return __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE) ? nagi_phx_first_or_last_error(adapter) : rc;
}

int nagi_phx_addr_init_gfxhub(NagiPhxAdapter *adapter)
{
    int rc;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_require_irql(adapter, "nagi_phx_addr_init_gfxhub", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    if (nagi_phx_get_power_state(adapter) != NAGI_PHX_GFX_POWER_ON) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    if (!adapter->adev.gart.bo) {
        return NAGI_PHX_ERR_INVALID;
    }
    nagi_phx_clear_trap_state(adapter);
    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    adapter->adev.gfxhub.funcs->init(&adapter->adev);
    if (!__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
        rc = adapter->adev.gfxhub.funcs->gart_enable(&adapter->adev);
    }
    nagi_phx_scope_leave(adapter);
    return __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE) ? nagi_phx_first_or_last_error(adapter) : rc;
}

int nagi_phx_addr_gmc_hw_init(NagiPhxAdapter *adapter)
{
    struct amdgpu_ip_block blk;
    int rc;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_require_irql(adapter, "nagi_phx_addr_gmc_hw_init", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    if (nagi_phx_hw_access_lost(adapter)) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    memset(&blk, 0, sizeof(blk));
    blk.adev = &adapter->adev;
    nagi_phx_clear_trap_state(adapter);
    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    adapter->pci_dev.tlb_flush_err = 0;
    adapter->gart_recover_error = NAGI_PHX_OK;
    adapter->adev.mmhub.funcs->init(&adapter->adev);
    rc = gmc_v11_0_ip_funcs.hw_init(&blk);
    if (rc == 0 && (adapter->pci_dev.tlb_flush_err != 0 || __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE))) {
        int first_err = __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)
                            ? nagi_phx_first_or_last_error(adapter)
                            : NAGI_PHX_ERR_TIMEOUT;
        if (adapter->gart_recover_error == NAGI_PHX_OK && !nagi_phx_hw_access_lost(adapter)) {
            nagi_phx_unwind_enter(adapter);
            (void)gmc_v11_0_ip_funcs.hw_fini(&blk);
            nagi_phx_unwind_leave(adapter);
        }
        nagi_phx_scope_leave(adapter);
        return first_err;
    }
    nagi_phx_scope_leave(adapter);
    return __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE) ? nagi_phx_first_or_last_error(adapter) : rc;
}

int nagi_phx_addr_gmc_resume(NagiPhxAdapter *adapter)
{
    struct amdgpu_ip_block blk;
    int rc;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_require_irql(adapter, "nagi_phx_addr_gmc_resume", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    if (nagi_phx_hw_access_lost(adapter)) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    memset(&blk, 0, sizeof(blk));
    blk.adev = &adapter->adev;
    nagi_phx_clear_trap_state(adapter);
    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    /* Ensure MMHUB vmhub_funcs is populated even if gmc_resume is called before gmc_hw_init. */
    if (!adapter->adev.vmhub[AMDGPU_MMHUB0(0)].vmhub_funcs) {
        adapter->adev.mmhub.funcs->init(&adapter->adev);
    }
    adapter->pci_dev.tlb_flush_err = 0;
    adapter->gart_recover_error = NAGI_PHX_OK;
    rc = gmc_v11_0_ip_funcs.resume(&blk);
    if (rc == 0 && (adapter->pci_dev.tlb_flush_err != 0 || __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE))) {
        int first_err = __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)
                            ? nagi_phx_first_or_last_error(adapter)
                            : NAGI_PHX_ERR_TIMEOUT;
        if (adapter->gart_recover_error == NAGI_PHX_OK && !nagi_phx_hw_access_lost(adapter)) {
            nagi_phx_unwind_enter(adapter);
            (void)gmc_v11_0_ip_funcs.hw_fini(&blk);
            nagi_phx_unwind_leave(adapter);
        }
        nagi_phx_scope_leave(adapter);
        return first_err;
    }
    nagi_phx_scope_leave(adapter);
    return __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE) ? nagi_phx_first_or_last_error(adapter) : rc;
}

int nagi_phx_addr_gmc_sw_fini(NagiPhxAdapter *adapter)
{
    struct amdgpu_ip_block blk;
    int rc;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_require_irql(adapter, "nagi_phx_addr_gmc_sw_fini", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    memset(&blk, 0, sizeof(blk));
    blk.adev = &adapter->adev;
    nagi_phx_clear_trap_state(adapter);
    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    rc = gmc_v11_0_ip_funcs.sw_fini(&blk);
    nagi_phx_scope_leave(adapter);
    return __atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE) ? nagi_phx_first_or_last_error(adapter) : rc;
}

/* DIRQL-safe: atomic trap detection, never touches g_phx_scope! */
int nagi_phx_addr_flush_hdp_device(NagiPhxAdapter *adapter)
{
    uint32_t before_traps;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (nagi_phx_hw_access_lost(adapter)) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    if (nagi_phx_forward_op_blocked(adapter)) {
        return nagi_phx_first_or_last_error(adapter);
    }
    before_traps = __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE);
    amdgpu_device_flush_hdp(&adapter->adev, NULL);
    return (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps)
               ? nagi_phx_first_or_last_error(adapter)
               : NAGI_PHX_OK;
}

/* DIRQL-safe: atomic trap detection, never touches g_phx_scope! */
int nagi_phx_addr_flush_hdp_direct(NagiPhxAdapter *adapter)
{
    uint32_t before_traps;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (nagi_phx_hw_access_lost(adapter)) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    if (nagi_phx_forward_op_blocked(adapter)) {
        return nagi_phx_first_or_last_error(adapter);
    }
    before_traps = __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE);
    amdgpu_hdp_flush(&adapter->adev, NULL);
    return (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps)
               ? nagi_phx_first_or_last_error(adapter)
               : NAGI_PHX_OK;
}

int nagi_phx_addr_alloc_vm_inv_eng(NagiPhxAdapter *adapter, uint32_t vmhub, uint32_t *out_eng)
{
    u32 allowed;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC || !out_eng) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (vmhub >= AMDGPU_MAX_VMHUBS ||
        (!bitmap_empty(adapter->adev.vmhubs_mask, AMDGPU_MAX_VMHUBS) && !test_bit((long)vmhub, adapter->adev.vmhubs_mask))) {
        return NAGI_PHX_ERR_INVALID;
    }
    allowed = compute_hub_inv_eng_mask(&adapter->adev);
    for (;;) {
        uint32_t cur = __atomic_load_n(&adapter->vm_inv_eng_used[vmhub], __ATOMIC_ACQUIRE);
        u32 avail = allowed & ~cur;
        int bit = ffs((int)avail);
        if (bit <= 0) {
            return NAGI_PHX_ERR_NOMEM;
        }
        uint32_t eng_idx = (uint32_t)(bit - 1);
        uint32_t next = cur | (1u << eng_idx);
        if (__atomic_compare_exchange_n(&adapter->vm_inv_eng_used[vmhub], &cur, next,
                                        false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            *out_eng = eng_idx;
            return NAGI_PHX_OK;
        }
    }
}

int nagi_phx_addr_alloc_vmid(NagiPhxAdapter *adapter, uint32_t *out_vmid)
{
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC || !out_vmid) {
        return NAGI_PHX_ERR_INVALID;
    }
    for (;;) {
        uint32_t cur = __atomic_load_n(&adapter->vmid_used_mask, __ATOMIC_ACQUIRE);
        uint32_t found = 0u;
        for (uint32_t v = 1u; v <= 7u; v++) {
            if ((cur & (1u << v)) == 0u) {
                found = v;
                break;
            }
        }
        if (found == 0u) {
            return NAGI_PHX_ERR_NOMEM;
        }
        uint32_t next = cur | (1u << found);
        if (__atomic_compare_exchange_n(&adapter->vmid_used_mask, &cur, next,
                                        false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            *out_vmid = found;
            return NAGI_PHX_OK;
        }
    }
}

int nagi_phx_addr_free_vmid(NagiPhxAdapter *adapter, uint32_t vmid)
{
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC || vmid < 1u || vmid > 7u) {
        return NAGI_PHX_ERR_INVALID;
    }
    for (;;) {
        uint32_t cur = __atomic_load_n(&adapter->vmid_used_mask, __ATOMIC_ACQUIRE);
        if ((cur & (1u << vmid)) == 0u) {
            return NAGI_PHX_ERR_INVALID;
        }
        uint32_t next = cur & ~(1u << vmid);
        if (__atomic_compare_exchange_n(&adapter->vmid_used_mask, &cur, next,
                                        false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            return NAGI_PHX_OK;
        }
    }
}

/* DIRQL-safe: serializes on adev->gmc.invalidate_lock BEFORE touching MMIO (IRQL-elevated
 * host spinlock below DIRQL; non-blocking try-lock at DIRQL -> BUSY with zero MMIO), flushes
 * HDP inside lock (gmc_v11_0.c:241), strictly bounds EVERY spinlock-held busy-stall <= 50 us
 * total across semaphore + ACK (WDK KeStallExecutionProcessor ceiling), rejects MES-reserved
 * VMIDs/engines, and uses real AMD get_invalidate_req. */
int nagi_phx_addr_flush_gpu_tlb(NagiPhxAdapter *adapter, uint32_t vmid, uint32_t vmhub, uint32_t eng)
{
    struct amdgpu_vmhub *hub;
    uint32_t before_traps, irql, allowed_engs, max_attempts;
    bool use_sem;
    u32 sem_reg = 0u, req_reg, ack_reg, req_val;
    int rc = NAGI_PHX_ERR_TIMEOUT;

    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    /* VMID 0 = GART/system, 1..7 = Nagi; 8..15 are reserved for MES. */
    if (vmid > 7u || vmhub >= AMDGPU_MAX_VMHUBS || eng >= 18u) {
        return NAGI_PHX_ERR_INVALID;
    }
    /* Reject hardware-reserved engines (2, 3), MES engines (5, 6 when active), and eng 17 for non-GART. */
    allowed_engs = compute_hub_inv_eng_mask(&adapter->adev) | ((vmid == 0u) ? (1u << 17) : 0u);
    if ((allowed_engs & (1u << eng)) == 0u) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (nagi_phx_hw_access_lost(adapter)) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    if (nagi_phx_forward_op_blocked(adapter)) {
        return nagi_phx_first_or_last_error(adapter);
    }
    if (vmhub == NAGI_PHX_HUB_GFX0 && nagi_phx_get_power_state(adapter) != NAGI_PHX_GFX_POWER_ON) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    hub = &adapter->adev.vmhub[vmhub];
    if (hub->vm_inv_eng0_req == 0u || hub->vm_inv_eng0_ack == 0u ||
        !hub->vmhub_funcs || !hub->vmhub_funcs->get_invalidate_req) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    if (!adapter->ops.stall_us) {
        return nagi_phx_record_trap(adapter, "nagi_phx_addr_flush_gpu_tlb", NAGI_PHX_ERR_NOTSUPP);
    }

    irql = nagi_phx_current_irql(adapter);
    use_sem = (vmhub == NAGI_PHX_HUB_MM0 && hub->vm_inv_eng0_sem != 0u && !amdgpu_sriov_vf(&adapter->adev));
    /* At PASSIVE_LEVEL with sleep_ms, retry semaphore contention across bounded <= 50 us lock holds. */
    max_attempts = (irql == NAGI_PHX_IRQL_PASSIVE && use_sem && adapter->ops.sleep_ms) ? 20u : 1u;

    for (uint32_t attempt = 0u; attempt < max_attempts; attempt++) {
        bool held_host_lock = false;
        uint64_t lock_tok = 0ULL;
        /* Hard <= 50 us spinlock/DIRQL stall cap split 25 us SEM + 25 us ACK (matches Patch 0002),
         * so slow semaphore acquisition can never starve ACK polling to 0 us. */
        uint32_t sem_budget = 25u;
        uint32_t ack_budget = 25u;
        bool retry_sem = false;

        if (irql >= NAGI_PHX_IRQL_DIRQL) {
            if (__atomic_exchange_n(&adapter->adev.gmc.invalidate_lock.lock_word, 1u, __ATOMIC_ACQUIRE) != 0u) {
                return NAGI_PHX_ERR_BUSY;
            }
        } else {
            lock_tok = adapter->ops.lock_acquire(adapter->ops.ctx, &adapter->adev.gmc.invalidate_lock.lock_word, false);
            held_host_lock = true;
        }

        /* Re-validate power fence & forward-op barrier on every attempt (especially after PASSIVE sleep_ms
         * between retries) so D3/HIBERNATE or a concurrent host fault exits cleanly with zero MMIO. */
        if (nagi_phx_hw_access_lost(adapter) ||
            (vmhub == NAGI_PHX_HUB_GFX0 && nagi_phx_get_power_state(adapter) != NAGI_PHX_GFX_POWER_ON)) {
            rc = NAGI_PHX_ERR_NOT_READY;
            goto unlock_attempt;
        }
        if (nagi_phx_forward_op_blocked(adapter)) {
            rc = nagi_phx_first_or_last_error(adapter);
            goto unlock_attempt;
        }

        before_traps = __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE);
        /* gmc_v11_0.c:241: flush HDP before issuing TLB invalidation. */
        amdgpu_device_flush_hdp(&adapter->adev, NULL);
        if (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
            rc = __atomic_load_n(&adapter->last_error, __ATOMIC_ACQUIRE);
            goto unlock_attempt;
        }

        if (use_sem) {
            bool sem_acquired = false;
            sem_reg = hub->vm_inv_eng0_sem + hub->eng_distance * eng;
            while (sem_budget > 0u) {
                u32 s = amdgpu_device_rreg(&adapter->adev, sem_reg, 0u);
                if (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
                    rc = __atomic_load_n(&adapter->last_error, __ATOMIC_ACQUIRE);
                    goto unlock_attempt;
                }
                if ((s & 0x1u) != 0u) {
                    sem_acquired = true;
                    break;
                }
                sem_budget--;
                if (sem_budget > 0u) {
                    adapter->ops.stall_us(adapter->ops.ctx, 1u);
                }
            }
            if (!sem_acquired) {
                rc = NAGI_PHX_ERR_TIMEOUT;
                retry_sem = (attempt + 1u < max_attempts);
                goto unlock_attempt;
            }
        }

        req_reg = hub->vm_inv_eng0_req + hub->eng_distance * eng;
        ack_reg = hub->vm_inv_eng0_ack + hub->eng_distance * eng;
        /* Real unmodified AMD get_invalidate_req sets INVALIDATE_L2_PTES|L2_PDE0..2|L1_PTES|PER_VMID! */
        req_val = hub->vmhub_funcs->get_invalidate_req(vmid, 0u);
        amdgpu_device_wreg(&adapter->adev, req_reg, req_val, 0u);
        if (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
            rc = __atomic_load_n(&adapter->last_error, __ATOMIC_ACQUIRE);
            if (use_sem) {
                amdgpu_device_wreg(&adapter->adev, sem_reg, 0u, 0u);
            }
            goto unlock_attempt;
        }
        rc = NAGI_PHX_ERR_TIMEOUT;
        while (ack_budget > 0u) {
            u32 ack = amdgpu_device_rreg(&adapter->adev, ack_reg, 0u);
            if (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
                rc = __atomic_load_n(&adapter->last_error, __ATOMIC_ACQUIRE);
                break;
            }
            if ((ack & (1u << vmid)) != 0u) {
                rc = NAGI_PHX_OK;
                break;
            }
            ack_budget--;
            if (ack_budget > 0u) {
                adapter->ops.stall_us(adapter->ops.ctx, 1u);
            }
        }
        if (use_sem) {
            amdgpu_device_wreg(&adapter->adev, sem_reg, 0u, 0u);
            if (rc == NAGI_PHX_OK &&
                __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
                rc = __atomic_load_n(&adapter->last_error, __ATOMIC_ACQUIRE);
            }
        }

unlock_attempt:
        if (held_host_lock) {
            adapter->ops.lock_release(adapter->ops.ctx, &adapter->adev.gmc.invalidate_lock.lock_word, lock_tok, false);
        } else {
            __atomic_store_n(&adapter->adev.gmc.invalidate_lock.lock_word, 0u, __ATOMIC_RELEASE);
        }
        if (!retry_sem) {
            break;
        }
        adapter->ops.sleep_ms(adapter->ops.ctx, 1u);
    }
    return rc;
}

uint64_t nagi_phx_addr_mc2pa(const NagiPhxAdapter *adapter, uint64_t mc_addr)
{
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return 0ULL;
    }
    return mc_addr - adapter->adev.gmc.vram_start + adapter->adev.vm_manager.vram_base_offset;
}

/* Full per-page continuity & < 2^44 extent check for single-base scalar system DMA
 * ranges built from a page list/ADL. Never trusts endpoints alone: verifies EVERY interior page! */
int nagi_phx_addr_validate_contiguous_dma_pages(const uint64_t *page_pfns,
                                                uint32_t page_count,
                                                uint32_t page_offset,
                                                uint64_t byte_length,
                                                uint64_t *out_base_pa)
{
    const uint64_t max_pfn_44 = (1ULL << 32); /* 44-bit PA >> 12 */
    const uint64_t limit_44 = (1ULL << 44);
    uint64_t span_bytes;
    uint64_t req_pages;
    uint64_t base_pa;

    if (!page_pfns || page_count == 0u || page_offset >= 4096u || byte_length == 0ULL) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (byte_length > (UINT64_MAX - (uint64_t)page_offset - 4095ULL)) {
        return NAGI_PHX_ERR_INVALID;
    }
    span_bytes = (uint64_t)page_offset + byte_length;
    req_pages = (span_bytes + 4095ULL) >> 12;
    if ((uint64_t)page_count < req_pages) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (page_pfns[0] == 0ULL || page_pfns[0] >= max_pfn_44) {
        return NAGI_PHX_ERR_INVALID;
    }
    for (uint32_t i = 1u; i < page_count; i++) {
        if (page_pfns[i] >= max_pfn_44 || page_pfns[i] != (page_pfns[i - 1u] + 1ULL)) {
            return NAGI_PHX_ERR_INVALID;
        }
    }
    if (((uint64_t)page_count) > (max_pfn_44 - page_pfns[0])) {
        return NAGI_PHX_ERR_INVALID;
    }
    base_pa = (page_pfns[0] << 12) + (uint64_t)page_offset;
    if (base_pa >= limit_44 || byte_length > (limit_44 - base_pa)) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (out_base_pa) {
        *out_base_pa = base_pa;
    }
    return NAGI_PHX_OK;
}
