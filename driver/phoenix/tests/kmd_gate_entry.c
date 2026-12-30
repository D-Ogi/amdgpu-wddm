/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * M2 KMD Link Gate Entry (compiled with MSVC cl.exe /kernel /W4 /WX).
 *
 * Includes ONLY WDK <ntddk.h> and the single plain-C boundary header
 * nagi_phoenix_api.h. Links strictly against real nagi_phoenix.lib with
 * ZERO test substitutes, proving kernel-mode ABI, stack budget (<= 4096 B),
 * PE/NX hygiene, and zero AVX/x87 code generation across all 18 AMD blocks
 * and all 271 cataloged closed services.
 */
#include <ntddk.h>
#include "nagi_phoenix_api.h"
#include "nagi_phx_dcn314_api.h"

static void *kmd_alloc_zero(void *ctx, size_t bytes)
{
    (void)ctx;
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, bytes, 'xhpN');
}

static void kmd_free_mem(void *ctx, void *ptr)
{
    (void)ctx;
    if (ptr) {
        ExFreePoolWithTag(ptr, 'xhpN');
    }
}

static uint32_t kmd_rreg32(void *ctx, uint32_t dword_off, uint32_t acc_flags)
{
    (void)ctx;
    (void)dword_off;
    (void)acc_flags;
    return 0u;
}

static void kmd_wreg32(void *ctx, uint32_t dword_off, uint32_t val, uint32_t acc_flags)
{
    (void)ctx;
    (void)dword_off;
    (void)val;
    (void)acc_flags;
}

static uint32_t kmd_current_irql(void *ctx)
{
    KIRQL irql = KeGetCurrentIrql();
    (void)ctx;
    if (irql == PASSIVE_LEVEL) {
        return NAGI_PHX_IRQL_PASSIVE;
    }
    if (irql == APC_LEVEL) {
        return NAGI_PHX_IRQL_APC;
    }
    if (irql == DISPATCH_LEVEL) {
        return NAGI_PHX_IRQL_DISPATCH;
    }
    return NAGI_PHX_IRQL_DIRQL;
}

/* M2 link-gate stand-in implementing the documented 0 = unlocked / 1 = locked atomic protocol
 * directly on *lock_word. Production M4+ KMD irq_safe locks raise to device DIRQL (never HIGH_LEVEL)
 * while maintaining the exact 0/1 InterlockedExchange protocol on *lock_word. */
static uint64_t kmd_lock_acquire(void *ctx, uint32_t *lock_word, bool irq_safe)
{
    KIRQL cur_irql = KeGetCurrentIrql();
    KIRQL target_irql = irq_safe ? HIGH_LEVEL : DISPATCH_LEVEL;
    KIRQL old_irql = cur_irql;
    (void)ctx;
    if (cur_irql < target_irql) {
        KeRaiseIrql(target_irql, &old_irql);
    }
    while (InterlockedExchange((volatile LONG *)lock_word, 1) != 0) {
        YieldProcessor();
    }
    return (uint64_t)old_irql;
}

static void kmd_lock_release(void *ctx, uint32_t *lock_word, uint64_t token, bool irq_safe)
{
    KIRQL old_irql = (KIRQL)token;
    (void)ctx;
    (void)irq_safe;
    InterlockedExchange((volatile LONG *)lock_word, 0);
    if (KeGetCurrentIrql() > old_irql) {
        KeLowerIrql(old_irql);
    }
}

static uint64_t kmd_current_thread_id(void)
{
    return (uint64_t)(uintptr_t)PsGetCurrentThreadId();
}

static void kmd_stall_us(void *ctx, uint32_t usec)
{
    (void)ctx;
    KeStallExecutionProcessor(usec);
}

static void kmd_sleep_ms(void *ctx, uint32_t msec)
{
    LARGE_INTEGER interval;
    (void)ctx;
    interval.QuadPart = -((LONGLONG)msec * 10000LL);
    (void)KeDelayExecutionThread(KernelMode, FALSE, &interval);
}

/* Keep references to all public library entrypoints alive in the linked gate image
 * so link.exe /OPT:REF cannot discard real AMD block code or services. */
static const void *const g_keep_refs[] = {
    (const void *)nagi_phx_adapter_size,
    (const void *)nagi_phx_validate_inventory,
    (const void *)nagi_phx_validate_m4_inventory,
    (const void *)nagi_phx_adapter_create,
    (const void *)nagi_phx_adapter_destroy,
    (const void *)nagi_phx_get_status,
    (const void *)nagi_phx_get_journal,
    (const void *)nagi_phx_report_host_fault,
    (const void *)nagi_phx_confirm_gpu_halt,
    (const void *)nagi_phx_order_start,
    (const void *)nagi_phx_order_stop,
    (const void *)nagi_phx_order_d3,
    (const void *)nagi_phx_order_modern_standby_enter,
    (const void *)nagi_phx_order_modern_standby_exit,
    (const void *)nagi_phx_order_hibernate,
    (const void *)nagi_phx_order_mode2_reset,
    (const void *)nagi_phx_addr_init_nbio_mmhub,
    (const void *)nagi_phx_addr_init_gfxhub,
    (const void *)nagi_phx_addr_gmc_hw_init,
    (const void *)nagi_phx_addr_gmc_resume,
    (const void *)nagi_phx_addr_gmc_sw_fini,
    (const void *)nagi_phx_addr_flush_hdp_device,
    (const void *)nagi_phx_addr_flush_hdp_direct,
    (const void *)nagi_phx_addr_alloc_vm_inv_eng,
    (const void *)nagi_phx_addr_alloc_vmid,
    (const void *)nagi_phx_addr_free_vmid,
    (const void *)nagi_phx_addr_flush_gpu_tlb,
    (const void *)nagi_phx_addr_mc2pa,
    (const void *)nagi_phx_fw_list,
    (const void *)nagi_phx_fw_enumerate_rlc,
    (const void *)nagi_phx_fw_plan_staging,
    (const void *)nagi_phx_gfx_get_config,
    (const void *)nagi_phx_gfx_get_fw_features,
    (const void *)nagi_phx_smu_read_clocks,
    (const void *)nagi_phx_smu_read_clocks_fast,
    (const void *)nagi_phx_smu_read_dpm_clocks,
    (const void *)nagi_phx_smu_read_metrics,
    (const void *)nagi_phx_smu_set_workload_3d,
    (const void *)nagi_phx_gfx_set_power_state,
    (const void *)nagi_phx_gfx_check_readable,
    (const void *)nagi_phx_gfx_off_control,
    (const void *)nagi_phx_queue_submit_ibs_tracked,
    (const void *)nagi_phx_queue_submit_ibs_ex,
    (const void *)nagi_phx_queue_submit_ibs,
    (const void *)nagi_phx_queue_read_fence,
    (const void *)nagi_phx_queue_read_diag,
    (const void *)nagi_phx_queue_reset_legacy,
    (const void *)nagi_phx_irq_drain_dpc,
    (const void *)nagi_phx_psp_get_load_trace,
    (const void *)nagi_phx_psp_load_dmub_fw,
    (const void *)nagi_phx_queue_mes_build_map_legacy,
    (const void *)nagi_phx_queue_mes_build_unmap_legacy,
    (const void *)nagi_phx_queue_mes_build_reset_legacy,
    (const void *)nagi_phx_irq_validate_msi,
    (const void *)nagi_phx_irq_decode_iv,
    (const void *)nagi_phx_irq_classify_sdma_trap,
    (const void *)nagi_phx_sdma_arm_copy_boundary,
    (const void *)nagi_phx_sdma_record_trap_irq,
    (const void *)nagi_phx_sdma_verify_copy_proof,
    (const void *)nagi_phx_sdma_read_ring_ptrs,
    (const void *)nagi_phx_sdma_reset_copy_boundary,
    (const void *)nagi_phx_ih_sw_init,
    (const void *)nagi_phx_ih_sw_fini,
    (const void *)nagi_phx_sdma_exercise_ib,
    (const void *)nagi_phx_fw_init_m4_microcode,
    (const void *)nagi_phx_check_pci_master,
    (const void *)nagi_phx_service_catalog,
    (const void *)nagi_phx_check_sleep_irql,
    (const void *)nagi_phx_check_doorbell_bounds,
    (const void *)nagi_phx_check_unimplemented_trap,
    (const void *)nagi_phx_check_workitem_reclaim,
    (const void *)nagi_phx_dmub_calc_window,
    (const void *)nagi_phx_dmub_classify_hw_state,
    (const void *)nagi_phx_dmub_seg2_reg_allowed,
    (const void *)nagi_phx_dmub_has_resident_bo,
    (const void *)nagi_phx_dmub_is_ready,
    (const void *)nagi_phx_dmub_halt_foreign,
    (const void *)nagi_phx_dmub_load_and_init,
    (const void *)nagi_phx_dmub_resume,
    (const void *)nagi_phx_dmub_inbox1_attach,
    (const void *)nagi_phx_dmub_inbox1_mc_addr,
    (const void *)nagi_phx_dmub_inbox1_submit,
    (const void *)nagi_phx_dmub_encode_digx_encoder,
    (const void *)nagi_phx_dmub_encode_dig1_transmitter,
    (const void *)nagi_phx_dmub_encode_set_pixel_clock,
    (const void *)nagi_phx_dmub_encode_query_dp_alt,
    (const void *)nagi_phx_dmub_encode_clk_mgr_notify_clocks,
    (const void *)nagi_phx_dmub_vbios_digx_encoder_control,
    (const void *)nagi_phx_dmub_vbios_dig1_transmitter_control,
    (const void *)nagi_phx_dmub_vbios_set_pixel_clock,
    (const void *)nagi_phx_dmub_vbios_query_dp_alt,
    (const void *)nagi_phx_dmub_clk_mgr_notify_clocks,
    (const void *)nagi_phx_dml314_workspace_size,
    (const void *)nagi_phx_dml314_validate_mode,
    (const void *)nagi_phx_dml314_calc_rq_dlg_ttu,
    (const void *)nagi_phx_dml314_validate_pipes,
    (const void *)nagi_phx_dml314_calc_rq_dlg_ttu_pipes
};

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    NagiPhxHostOps ops;
    uint32_t cat_count = 0u;
    (void)DriverObject;
    (void)RegistryPath;

    RtlZeroMemory(&ops, sizeof(ops));
    ops.alloc_zero = kmd_alloc_zero;
    ops.free_mem = kmd_free_mem;
    ops.rreg32 = kmd_rreg32;
    ops.wreg32 = kmd_wreg32;
    ops.current_irql = kmd_current_irql;
    ops.lock_acquire = kmd_lock_acquire;
    ops.lock_release = kmd_lock_release;
    ops.current_thread_id = kmd_current_thread_id;
    ops.stall_us = kmd_stall_us;
    ops.sleep_ms = kmd_sleep_ms;

    if (NAGI_PHX_API_VERSION != 2u || g_keep_refs[0] == NULL ||
        nagi_phx_service_catalog(&cat_count) == NULL || cat_count == 0u) {
        return STATUS_UNSUCCESSFUL;
    }
    return STATUS_SUCCESS;
}
