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
#include "nagi_phx_internal.h"

static void journal_reset(NagiPhxAcquireJournal *j)
{
    memset(j, 0, sizeof(*j));
    j->failed_step = -1;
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

static int unwind_single_step(NagiPhxAdapter *a, NagiPhxStepId step, bool hw_access_lost)
{
    struct amdgpu_ip_block blk;
    int rc = NAGI_PHX_OK;
    memset(&blk, 0, sizeof(blk));
    blk.adev = &a->adev;

    switch (step) {
    case NAGI_PHX_STEP_GFXHUB:
        if (!hw_access_lost && nagi_phx_get_power_state(a) == NAGI_PHX_GFX_POWER_ON &&
            a->adev.gfxhub.funcs && a->adev.gfxhub.funcs->gart_disable) {
            a->adev.gfxhub.funcs->gart_disable(&a->adev);
        }
        break;
    case NAGI_PHX_STEP_SMU:
        /* Real SMU 13.0.4 MP1 unload (smu_v13_0_4_system_features_control -> PrepareMp1ForUnload).
         * Skipped when hw_access_lost (D3) so zero MMIO occurs on powered-off hardware. */
        if (!hw_access_lost && a->smu.ppt_funcs && a->smu.ppt_funcs->system_features_control) {
            a->adev.in_s0ix = false;
            a->adev.in_s4 = false;
            rc = a->smu.ppt_funcs->system_features_control(&a->smu, false);
        }
        if (!hw_access_lost) {
            nagi_phx_set_power_state(a, NAGI_PHX_GFX_POWER_UNKNOWN);
        }
        a->adev.gfx.is_poweron = false;
        break;
    case NAGI_PHX_STEP_IH:
        /* Pure software teardown (safe even when hw_access_lost / D3). */
        amdgpu_irq_fini_sw(&a->adev);
        break;
    case NAGI_PHX_STEP_GMC:
        if (!hw_access_lost) {
            rc = gmc_v11_0_ip_funcs.hw_fini(&blk);
        }
        break;
    case NAGI_PHX_STEP_MMHUB:
        /* STEP_MMHUB acquire runs pure-SW mmhub->init; gart_disable belongs strictly to STEP_GMC. */
        break;
    case NAGI_PHX_STEP_NBIO:
        if (!hw_access_lost && a->adev.nbio.funcs && a->adev.nbio.funcs->enable_doorbell_aperture) {
            a->adev.nbio.funcs->enable_doorbell_aperture(&a->adev, false);
        }
        break;
    case NAGI_PHX_STEP_INVENTORY:
    default:
        break;
    }
    return rc;
}

static void gfxoff_lock(NagiPhxAdapter *a)
{
    while (__atomic_exchange_n(&a->gfxoff_busy, 1u, __ATOMIC_ACQUIRE) != 0u) {
        if (a->ops.sleep_ms) {
            a->ops.sleep_ms(a->ops.ctx, 1u);
        } else {
            __asm__ __volatile__("pause" : : : "memory");
        }
    }
}

static void gfxoff_unlock(NagiPhxAdapter *a)
{
    __atomic_store_n(&a->gfxoff_busy, 0u, __ATOMIC_RELEASE);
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
    int first_err = NAGI_PHX_OK;
    if (!already_locked) {
        /* Drain all pending/running workitems BEFORE acquiring gfxoff_busy or unwinding IRQ/SMU. */
        nagi_phx_drain_all_works(a);
        gfxoff_lock(a);
    }
    if (clear_trap_state) {
        a->trapped = false;
        __atomic_store_n(&a->last_error, NAGI_PHX_OK, __ATOMIC_RELEASE);
        a->adev.in_s0ix = false;
    }
    prev_state = nagi_phx_get_power_state(a);
    was_lost = nagi_phx_hw_access_lost(a);
    for (int i = (int)j->acquire_count - 1; i >= 0; i--) {
        NagiPhxStepId step = (NagiPhxStepId)j->acquire_order[i];
        uint32_t bit = 1u << (uint32_t)step;
        int step_rc;
        if ((j->unwound_mask & bit) != 0u) {
            continue;
        }
        step_rc = unwind_single_step(a, step, was_lost);
        if (step_rc != NAGI_PHX_OK && first_err == NAGI_PHX_OK) {
            first_err = step_rc;
        }
        j->unwound_mask |= bit;
        if (j->unwind_count < NAGI_PHX_MAX_JOURNAL_STEPS) {
            j->unwind_order[j->unwind_count++] = (uint32_t)step;
        }
    }
    a->started = false;
    a->adev.in_s0ix = false;
    a->gfxoff_refcount = 0u;
    a->smu.smc_fw_state = SMU_FW_INIT;
    __atomic_store_n(&a->vmid_used_mask, 0u, __ATOMIC_RELEASE);
    for (uint32_t hub = 0u; hub < AMDGPU_MAX_VMHUBS; hub++) {
        __atomic_store_n(&a->vm_inv_eng_used[hub], 0u, __ATOMIC_RELEASE);
    }
    if (arm_power_state) {
        nagi_phx_set_power_state(a, target_state);
    } else {
        nagi_phx_set_power_state(a, was_lost ? prev_state : NAGI_PHX_GFX_POWER_UNKNOWN);
    }
    a->adev.gfx.is_poweron = false;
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
    a->journal.failed_step = (int32_t)step;
    a->journal.last_error = err;
    __atomic_store_n(&a->last_error, err, __ATOMIC_RELEASE);
    (void)unwind_acquired_once(a);
    return err;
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
    rc = nagi_phx_require_irql(adapter, "nagi_phx_order_start", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }

    journal_reset(&adapter->journal);
    nagi_phx_reopen_works(adapter);
    adapter->trapped = false;
    __atomic_store_n(&adapter->last_error, NAGI_PHX_OK, __ATOMIC_RELEASE);
    adapter->gfxoff_refcount = 0u;
    adapter->smu.smc_fw_state = SMU_FW_INIT;
    memset(&blk, 0, sizeof(blk));
    blk.adev = &adapter->adev;

    /* Step 0: Inventory + proven single-MSI check (ADR 0022). */
    rc = nagi_phx_validate_inventory(&adapter->inv);
    if (rc != NAGI_PHX_OK) {
        rc = fail_start_at(adapter, NAGI_PHX_STEP_INVENTORY, rc);
        goto out;
    }
    rc = nagi_phx_irq_validate_msi(adapter);
    if (rc != NAGI_PHX_OK) {
        rc = fail_start_at(adapter, NAGI_PHX_STEP_INVENTORY, rc);
        goto out;
    }
    journal_record_acquire(&adapter->journal, NAGI_PHX_STEP_INVENTORY);
    /* Transition out of D3 into D0 (power state UNKNOWN until IMU powers GC) before first MMIO. */
    nagi_phx_set_power_state(adapter, NAGI_PHX_GFX_POWER_UNKNOWN);

    /* Step 1: NBIO 7.7.0 remap HDP, MC access, doorbell aperture (halt immediately on any allowlist trap). */
    adapter->adev.nbio.funcs->remap_hdp_registers(&adapter->adev);
    if (adapter->trapped) {
        rc = fail_start_at(adapter, NAGI_PHX_STEP_NBIO, adapter->last_error);
        goto out;
    }
    adapter->adev.nbio.funcs->mc_access_enable(&adapter->adev, true);
    if (adapter->trapped) {
        rc = fail_start_at(adapter, NAGI_PHX_STEP_NBIO, adapter->last_error);
        goto out;
    }
    adapter->adev.nbio.funcs->enable_doorbell_aperture(&adapter->adev, true);
    if (adapter->trapped) {
        rc = fail_start_at(adapter, NAGI_PHX_STEP_NBIO, adapter->last_error);
        goto out;
    }
    journal_record_acquire(&adapter->journal, NAGI_PHX_STEP_NBIO);

    /* Step 2: MMHUB 3.0.1 init (unmodified AMD, outside GC power domain). */
    adapter->adev.mmhub.funcs->init(&adapter->adev);
    if (adapter->trapped) {
        rc = fail_start_at(adapter, NAGI_PHX_STEP_MMHUB, adapter->last_error);
        goto out;
    }
    journal_record_acquire(&adapter->journal, NAGI_PHX_STEP_MMHUB);

    /* Step 3: GMC 11.0 hw_init (unmodified AMD: runs amdgpu_gtt_mgr_recover -> checked MMHUB gart_enable). */
    adapter->pci_dev.tlb_flush_err = 0;
    adapter->gart_recover_error = NAGI_PHX_OK;
    rc = gmc_v11_0_ip_funcs.hw_init(&blk);
    if (rc == 0 && (adapter->pci_dev.tlb_flush_err != 0 || adapter->trapped)) {
        /* hw_init already ran mmhub->gart_enable before a TLB timeout or late MMIO allowlist trap:
         * tear down that partial MMHUB hardware state cleanly while preserving the original error. */
        bool was_trapped = adapter->trapped;
        int first_err = was_trapped ? adapter->last_error : NAGI_PHX_ERR_TIMEOUT;
        if (adapter->gart_recover_error == NAGI_PHX_OK) {
            (void)gmc_v11_0_ip_funcs.hw_fini(&blk);
        }
        adapter->trapped = was_trapped;
        __atomic_store_n(&adapter->last_error, first_err, __ATOMIC_RELEASE);
        rc = first_err;
    }
    if (rc != 0 || adapter->trapped) {
        rc = fail_start_at(adapter, NAGI_PHX_STEP_GMC, adapter->trapped ? adapter->last_error : rc);
        goto out;
    }
    journal_record_acquire(&adapter->journal, NAGI_PHX_STEP_GMC);

    /* Step 4: IH 6.0 / IRQ single-MSI setup. */
    rc = amdgpu_irq_init(&adapter->adev);
    if (rc != 0 || adapter->trapped) {
        rc = fail_start_at(adapter, NAGI_PHX_STEP_IH, adapter->trapped ? adapter->last_error : rc);
        goto out;
    }
    journal_record_acquire(&adapter->journal, NAGI_PHX_STEP_IH);

    /* Step 5: SMU 13.0.4 IMU GFX power-up (powers GC domain BEFORE GFXHUB!). */
    rc = amdgpu_dpm_set_gfx_power_up_by_imu(&adapter->adev);
    if (rc != 0 || adapter->trapped) {
        rc = fail_start_at(adapter, NAGI_PHX_STEP_SMU, adapter->trapped ? adapter->last_error : rc);
        goto out;
    }
    journal_record_acquire(&adapter->journal, NAGI_PHX_STEP_SMU);

    /* Step 6: GFXHUB 3.0 init & gart_enable (unmodified AMD, now that GC power domain is ON). */
    adapter->adev.gfxhub.funcs->init(&adapter->adev);
    rc = adapter->adev.gfxhub.funcs->gart_enable(&adapter->adev);
    if (rc != 0 || adapter->trapped) {
        bool was_trapped = adapter->trapped;
        int first_err = was_trapped ? adapter->last_error : rc;
        if (!nagi_phx_hw_access_lost(adapter) && nagi_phx_get_power_state(adapter) == NAGI_PHX_GFX_POWER_ON &&
            adapter->adev.gfxhub.funcs && adapter->adev.gfxhub.funcs->gart_disable) {
            adapter->adev.gfxhub.funcs->gart_disable(&adapter->adev);
        }
        adapter->trapped = was_trapped;
        __atomic_store_n(&adapter->last_error, first_err, __ATOMIC_RELEASE);
        rc = fail_start_at(adapter, NAGI_PHX_STEP_GFXHUB, first_err);
        goto out;
    }
    journal_record_acquire(&adapter->journal, NAGI_PHX_STEP_GFXHUB);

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
    if (adapter->trapped) {
        return __atomic_load_n(&adapter->last_error, __ATOMIC_ACQUIRE);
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
    if (adapter->trapped) {
        return __atomic_load_n(&adapter->last_error, __ATOMIC_ACQUIRE);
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
    adapter->trapped = false;
    __atomic_store_n(&adapter->last_error, NAGI_PHX_OK, __ATOMIC_RELEASE);
    adapter->adev.in_s0ix = true;
    rc = adapter->smu.ppt_funcs->gfx_off_control(&adapter->smu, true);
    nagi_phx_scope_leave(adapter);
    if (rc != 0 || adapter->trapped) {
        int err = adapter->trapped ? __atomic_load_n(&adapter->last_error, __ATOMIC_ACQUIRE) : rc;
        adapter->adev.in_s0ix = false;
        __atomic_store_n(&adapter->last_error, err, __ATOMIC_RELEASE);
        gfxoff_unlock(adapter);
        return err;
    }
    adapter->gfxoff_refcount = 0u;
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
    adapter->trapped = false;
    __atomic_store_n(&adapter->last_error, NAGI_PHX_OK, __ATOMIC_RELEASE);
    rc = adapter->smu.ppt_funcs->gfx_off_control(&adapter->smu, false);
    adapter->adev.in_s0ix = false;
    nagi_phx_scope_leave(adapter);
    if (!nagi_phx_hw_access_lost(adapter)) {
        nagi_phx_set_power_state(adapter, NAGI_PHX_GFX_POWER_UNKNOWN);
    }
    adapter->adev.gfx.is_poweron = false;
    if (rc != 0 || adapter->trapped) {
        int err = adapter->trapped ? __atomic_load_n(&adapter->last_error, __ATOMIC_ACQUIRE) : rc;
        __atomic_store_n(&adapter->last_error, err, __ATOMIC_RELEASE);
        gfxoff_unlock(adapter);
        return err;
    }
    /* SMU now holds GFXOFF disallowed: track refcount = 1 so callers can symmetrically re-allow
     * GFXOFF via nagi_phx_gfx_off_control(adapter, true) after re-verifying POWER_ON. */
    adapter->gfxoff_refcount = 1u;
    gfxoff_unlock(adapter);
    return NAGI_PHX_OK;
}

int nagi_phx_order_hibernate(NagiPhxAdapter *adapter)
{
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
    adapter->trapped = false;
    __atomic_store_n(&adapter->last_error, NAGI_PHX_OK, __ATOMIC_RELEASE);
    /* Leaving S0ix into S4: clear in_s0ix and reset SMU hang state so Mode 2 + PrepareMp1ForUnload run. */
    adapter->adev.in_s0ix = false;
    adapter->smu.smc_fw_state = SMU_FW_INIT;
    /* ADR 0022: graphics Mode 2 reset comes BEFORE MP1 unload, and its failure is recorded on its own. */
    reset_rc = amdgpu_dpm_mode2_reset(&adapter->adev);
    if (reset_rc != 0) {
        __atomic_store_n(&adapter->last_error, reset_rc, __ATOMIC_RELEASE);
    }
    /* Check if STEP_SMU is still pending unwind (acquired AND not yet unwound); if not (e.g. post-stop
     * hibernate), execute PrepareMp1ForUnload explicitly so MP1 always unloads on S4. */
    smu_pending_unwind = (((adapter->journal.acquired_mask & ~adapter->journal.unwound_mask) &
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
    if (adapter->trapped) {
        return __atomic_load_n(&adapter->last_error, __ATOMIC_ACQUIRE);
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
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_require_irql(adapter, "nagi_phx_order_mode2_reset", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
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
    adapter->trapped = false;
    __atomic_store_n(&adapter->last_error, NAGI_PHX_OK, __ATOMIC_RELEASE);
    adapter->smu.smc_fw_state = SMU_FW_INIT;
    rc = amdgpu_dpm_mode2_reset(&adapter->adev);
    adapter->gfxoff_refcount = 0u;
    nagi_phx_scope_leave(adapter);
    gfxoff_unlock(adapter);
    if (adapter->trapped) {
        return __atomic_load_n(&adapter->last_error, __ATOMIC_ACQUIRE);
    }
    if (rc != NAGI_PHX_OK) {
        __atomic_store_n(&adapter->last_error, rc, __ATOMIC_RELEASE);
    }
    return rc;
}
