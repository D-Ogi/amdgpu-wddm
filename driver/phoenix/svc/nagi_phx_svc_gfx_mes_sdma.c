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
#define SWSMU_CODE_LAYER_L2
#include "nagi_phx_internal.h"
#include "mes_v11_api_def.h"
#include "nvd.h"
#include "smu_cmn.h"
#include "v11_structs.h"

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
    if (rc != 0 || __atomic_load_n(&a->trapped, __ATOMIC_ACQUIRE)) {
        nagi_phx_set_power_state(a, NAGI_PHX_GFX_POWER_UNKNOWN);
        adev->gfx.is_poweron = false;
        return __atomic_load_n(&a->trapped, __ATOMIC_ACQUIRE) ? nagi_phx_first_or_last_error(a) : rc;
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
    if (__atomic_load_n(&a->trapped, __ATOMIC_ACQUIRE)) {
        return nagi_phx_first_or_last_error(a);
    }
    return rc;
}

static int phx_gfx_off_ctrl_impl(NagiPhxAdapter *a, bool enable)
{
    int rc = NAGI_PHX_OK;
    uint32_t before_traps;
    uint64_t cur_tid;
    bool already_owned;
    if (!a) {
        return NAGI_PHX_ERR_INVALID;
    }
    a->pci_dev.gfxoff_ctrl_err = 0;
    rc = nagi_phx_require_irql(a, "amdgpu_gfx_off_ctrl", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        a->pci_dev.gfxoff_ctrl_err = rc;
        return rc;
    }
    if (!a->smu.ppt_funcs || !a->smu.ppt_funcs->gfx_off_control) {
        rc = nagi_phx_record_trap(a, "amdgpu_gfx_off_ctrl", NAGI_PHX_ERR_NOTSUPP);
        a->pci_dev.gfxoff_ctrl_err = rc;
        return rc;
    }
    /* PASSIVE-level serialization across concurrent GFXOFF consumers (never holds spinlock across SMU).
     * Uses stack-local trap_count snapshot and return value so concurrent callers never race on last_error.
     * Re-entrant only on the thread that already holds gfxoff_busy (e.g., unwind_acquired_once_impl
     * invoking gfx_v11_0_set_powergating_state(UNGATE) which calls amdgpu_gfx_off_ctrl(false)). */
    cur_tid = a->ops.current_thread_id ? a->ops.current_thread_id() : 0ULL;
    already_owned = (cur_tid != 0ULL &&
                     __atomic_load_n(&a->gfxoff_owner_tid, __ATOMIC_ACQUIRE) == cur_tid);
    if (!already_owned) {
        nagi_phx_gfxoff_lock(a);
    }
    /* ADR 0022: enforce zero-MMIO fence when unstarted (unless STEP_SMU
     * already completed an observed DisallowGfxOff during live bring-up), or in D3/HIBERNATE/
     * S0ix/RESETTING/UNKNOWN. */
    if ((!a->started && !a->smu_gfxoff_disallowed) || nagi_phx_hw_access_lost(a) ||
        (nagi_phx_get_power_state(a) != NAGI_PHX_GFX_POWER_ON &&
         nagi_phx_get_power_state(a) != NAGI_PHX_GFX_POWER_GFXOFF)) {
        a->pci_dev.gfxoff_ctrl_err = NAGI_PHX_ERR_NOT_READY;
        if (!already_owned) {
            nagi_phx_gfxoff_unlock(a);
        }
        return NAGI_PHX_ERR_NOT_READY;
    }
    before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
    if (!enable) {
        if (a->gfxoff_refcount == 0u) {
            /* tie gfxoff_refcount strictly to observed successful
             * SMU_MSG_DisallowGfxOff mailbox commands in this start/reset. */
            rc = smu_cmn_send_smc_msg(&a->smu, SMU_MSG_DisallowGfxOff, NULL);
            if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
                rc = __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
            }
            if (rc != 0) {
                a->pci_dev.gfxoff_ctrl_err = rc;
                __atomic_store_n(&a->last_error, rc, __ATOMIC_RELEASE);
                if (!already_owned) {
                    nagi_phx_gfxoff_unlock(a);
                }
                return rc;
            }
            a->smu_gfxoff_disallowed = true;
            if (nagi_phx_get_power_state(a) == NAGI_PHX_GFX_POWER_GFXOFF) {
                nagi_phx_set_power_state(a, NAGI_PHX_GFX_POWER_ON);
                a->adev.gfx.is_poweron = true;
            }
        }
        a->gfxoff_refcount++;
        rc = NAGI_PHX_OK;
    } else {
        if (a->gfxoff_refcount == 0u) {
            a->pci_dev.gfxoff_ctrl_err = NAGI_PHX_ERR_INVALID;
            if (!already_owned) {
                nagi_phx_gfxoff_unlock(a);
            }
            return nagi_phx_record_trap(a, "amdgpu_gfx_off_ctrl", NAGI_PHX_ERR_INVALID);
        }
        if (a->gfxoff_refcount == 1u) {
            bool was_power_on = (nagi_phx_get_power_state(a) == NAGI_PHX_GFX_POWER_ON);
            /* 1. Publish POWER_GFXOFF first to block new GFXHUB0 TLB flushes. */
            if (was_power_on) {
                nagi_phx_set_power_state(a, NAGI_PHX_GFX_POWER_GFXOFF);
                a->adev.gfx.is_poweron = false;
            }
            /* 2. Drain any in-flight nagi_phx_addr_flush_gpu_tlb(GFX0) via the leaf
             *    invalidate_lock (lock order: gfxoff_busy -> invalidate_lock). */
            if (a->ops.lock_acquire && a->ops.lock_release) {
                uint64_t tok = a->ops.lock_acquire(a->ops.ctx, &a->adev.gmc.invalidate_lock.lock_word, false);
                a->ops.lock_release(a->ops.ctx, &a->adev.gmc.invalidate_lock.lock_word, tok, false);
            }
            /* 3. Now safe to allow hardware GFXOFF entry via SMU mailbox. */
            rc = smu_cmn_send_smc_msg(&a->smu, SMU_MSG_AllowGfxOff, NULL);
            if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
                rc = __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
            }
            if (rc != 0) {
                if (was_power_on && !nagi_phx_hw_access_lost(a)) {
                    nagi_phx_set_power_state(a, NAGI_PHX_GFX_POWER_ON);
                    a->adev.gfx.is_poweron = true;
                }
                a->pci_dev.gfxoff_ctrl_err = rc;
                __atomic_store_n(&a->last_error, rc, __ATOMIC_RELEASE);
                if (!already_owned) {
                    nagi_phx_gfxoff_unlock(a);
                }
                return rc; /* Keep gfxoff_refcount == 1 so caller can retry without underflow! */
            }
            a->gfxoff_refcount = 0u;
            a->smu_gfxoff_disallowed = false;
        } else {
            a->gfxoff_refcount--;
        }
        rc = NAGI_PHX_OK;
    }
    a->pci_dev.gfxoff_ctrl_err = 0;
    if (!already_owned) {
        nagi_phx_gfxoff_unlock(a);
    }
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

void nagi_phx_clear_rlc_fw_ptrs(struct amdgpu_device *adev)
{
    if (!adev) {
        return;
    }
    adev->gfx.rlc.save_restore_list_cntl = NULL;
    adev->gfx.rlc.save_restore_list_cntl_size_bytes = 0u;
    adev->gfx.rlc.save_restore_list_gpm = NULL;
    adev->gfx.rlc.save_restore_list_gpm_size_bytes = 0u;
    adev->gfx.rlc.save_restore_list_srm = NULL;
    adev->gfx.rlc.save_restore_list_srm_size_bytes = 0u;
    adev->gfx.rlc.rlc_iram_ucode = NULL;
    adev->gfx.rlc.rlc_iram_ucode_size_bytes = 0u;
    adev->gfx.rlc.rlc_dram_ucode = NULL;
    adev->gfx.rlc.rlc_dram_ucode_size_bytes = 0u;
    adev->gfx.rlc.rlcp_ucode = NULL;
    adev->gfx.rlc.rlcp_ucode_size_bytes = 0u;
    adev->gfx.rlc.rlcv_ucode = NULL;
    adev->gfx.rlc.rlcv_ucode_size_bytes = 0u;
    adev->gfx.rlc.is_rlc_v2_1 = false;
}

int amdgpu_gfx_rlc_init_microcode(struct amdgpu_device *adev, uint16_t version_major, uint16_t version_minor)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    NagiPhxFwSection secs[16];
    uint32_t scnt = 0u;
    const struct rlc_firmware_header_v2_0 *rlc_hdr;
    const uint8_t *base;
    uint16_t maj, min;
    bool loaded_here = false;
    int rc;

    if (!a) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_gfx_rlc_init_microcode", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (!adev->gfx.rlc_fw) {
        char ucode_prefix[32];
        amdgpu_ucode_ip_version_decode(adev, GC_HWIP, ucode_prefix, (int)sizeof(ucode_prefix));
        rc = amdgpu_ucode_request(adev, &adev->gfx.rlc_fw, AMDGPU_UCODE_REQUIRED,
                                  "amdgpu/%s_rlc.bin", ucode_prefix);
        if (rc != 0) {
            return rc;
        }
        loaded_here = true;
    }
    if (!adev->gfx.rlc_fw || !adev->gfx.rlc_fw->data ||
        adev->gfx.rlc_fw->size < sizeof(*rlc_hdr) ||
        adev->gfx.rlc_fw->size > (size_t)UINT32_MAX) {
        if (loaded_here) {
            amdgpu_ucode_release(&adev->gfx.rlc_fw);
        }
        return -EINVAL;
    }
    base = adev->gfx.rlc_fw->data;
    rlc_hdr = (const struct rlc_firmware_header_v2_0 *)base;
    maj = le16_to_cpu(rlc_hdr->header.header_version_major);
    min = le16_to_cpu(rlc_hdr->header.header_version_minor);
    if ((version_major != 0u && maj != version_major) ||
        (version_major != 0u && min != version_minor)) {
        if (loaded_here) {
            amdgpu_ucode_release(&adev->gfx.rlc_fw);
        }
        return -EINVAL;
    }
    /* Strict bounds validation of v2.0..v2.3 headers and all section payloads via nagi_phx_fw_enumerate_rlc. */
    rc = nagi_phx_fw_enumerate_rlc(base, (uint32_t)adev->gfx.rlc_fw->size, secs, 16u, &scnt);
    if (rc != NAGI_PHX_OK || scnt == 0u) {
        if (loaded_here) {
            amdgpu_ucode_release(&adev->gfx.rlc_fw);
        }
        return -EINVAL;
    }
    nagi_phx_clear_rlc_fw_ptrs(adev);
    adev->gfx.rlc_fw_version = le32_to_cpu(rlc_hdr->header.ucode_version);
    adev->gfx.rlc_feature_version = le32_to_cpu(rlc_hdr->ucode_feature_version);
    adev->firmware.ucode[AMDGPU_UCODE_ID_RLC_G].ucode_id = AMDGPU_UCODE_ID_RLC_G;
    adev->firmware.ucode[AMDGPU_UCODE_ID_RLC_G].fw = adev->gfx.rlc_fw;

    if (min >= 1u && adev->gfx.rlc_fw->size >= sizeof(struct rlc_firmware_header_v2_1)) {
        const struct rlc_firmware_header_v2_1 *v21 = (const struct rlc_firmware_header_v2_1 *)base;
        uint32_t cntl_sz = le32_to_cpu(v21->save_restore_list_cntl_size_bytes);
        uint32_t cntl_off = le32_to_cpu(v21->save_restore_list_cntl_offset_bytes);
        uint32_t gpm_sz = le32_to_cpu(v21->save_restore_list_gpm_size_bytes);
        uint32_t gpm_off = le32_to_cpu(v21->save_restore_list_gpm_offset_bytes);
        uint32_t srm_sz = le32_to_cpu(v21->save_restore_list_srm_size_bytes);
        uint32_t srm_off = le32_to_cpu(v21->save_restore_list_srm_offset_bytes);
        adev->gfx.rlc.is_rlc_v2_1 = true;
        adev->gfx.rlc_srlc_fw_version = le32_to_cpu(v21->save_restore_list_cntl_ucode_ver);
        adev->gfx.rlc_srlc_feature_version = le32_to_cpu(v21->save_restore_list_cntl_feature_ver);
        adev->gfx.rlc_srlg_fw_version = le32_to_cpu(v21->save_restore_list_gpm_ucode_ver);
        adev->gfx.rlc_srlg_feature_version = le32_to_cpu(v21->save_restore_list_gpm_feature_ver);
        adev->gfx.rlc_srls_fw_version = le32_to_cpu(v21->save_restore_list_srm_ucode_ver);
        adev->gfx.rlc_srls_feature_version = le32_to_cpu(v21->save_restore_list_srm_feature_ver);
        if (cntl_sz > 0u) {
            adev->gfx.rlc.save_restore_list_cntl = (u8 *)(uintptr_t)(base + cntl_off);
            adev->gfx.rlc.save_restore_list_cntl_size_bytes = cntl_sz;
            adev->firmware.ucode[AMDGPU_UCODE_ID_RLC_RESTORE_LIST_CNTL].ucode_id = AMDGPU_UCODE_ID_RLC_RESTORE_LIST_CNTL;
            adev->firmware.ucode[AMDGPU_UCODE_ID_RLC_RESTORE_LIST_CNTL].fw = adev->gfx.rlc_fw;
        }
        if (gpm_sz > 0u) {
            adev->gfx.rlc.save_restore_list_gpm = (u8 *)(uintptr_t)(base + gpm_off);
            adev->gfx.rlc.save_restore_list_gpm_size_bytes = gpm_sz;
            adev->firmware.ucode[AMDGPU_UCODE_ID_RLC_RESTORE_LIST_GPM_MEM].ucode_id = AMDGPU_UCODE_ID_RLC_RESTORE_LIST_GPM_MEM;
            adev->firmware.ucode[AMDGPU_UCODE_ID_RLC_RESTORE_LIST_GPM_MEM].fw = adev->gfx.rlc_fw;
        }
        if (srm_sz > 0u) {
            adev->gfx.rlc.save_restore_list_srm = (u8 *)(uintptr_t)(base + srm_off);
            adev->gfx.rlc.save_restore_list_srm_size_bytes = srm_sz;
            adev->firmware.ucode[AMDGPU_UCODE_ID_RLC_RESTORE_LIST_SRM_MEM].ucode_id = AMDGPU_UCODE_ID_RLC_RESTORE_LIST_SRM_MEM;
            adev->firmware.ucode[AMDGPU_UCODE_ID_RLC_RESTORE_LIST_SRM_MEM].fw = adev->gfx.rlc_fw;
        }
    }
    if (min >= 2u && adev->gfx.rlc_fw->size >= sizeof(struct rlc_firmware_header_v2_2)) {
        const struct rlc_firmware_header_v2_2 *v22 = (const struct rlc_firmware_header_v2_2 *)base;
        uint32_t iram_sz = le32_to_cpu(v22->rlc_iram_ucode_size_bytes);
        uint32_t iram_off = le32_to_cpu(v22->rlc_iram_ucode_offset_bytes);
        uint32_t dram_sz = le32_to_cpu(v22->rlc_dram_ucode_size_bytes);
        uint32_t dram_off = le32_to_cpu(v22->rlc_dram_ucode_offset_bytes);
        if (iram_sz > 0u) {
            adev->gfx.rlc.rlc_iram_ucode = (u8 *)(uintptr_t)(base + iram_off);
            adev->gfx.rlc.rlc_iram_ucode_size_bytes = iram_sz;
            adev->firmware.ucode[AMDGPU_UCODE_ID_RLC_IRAM].ucode_id = AMDGPU_UCODE_ID_RLC_IRAM;
            adev->firmware.ucode[AMDGPU_UCODE_ID_RLC_IRAM].fw = adev->gfx.rlc_fw;
        }
        if (dram_sz > 0u) {
            adev->gfx.rlc.rlc_dram_ucode = (u8 *)(uintptr_t)(base + dram_off);
            adev->gfx.rlc.rlc_dram_ucode_size_bytes = dram_sz;
            adev->firmware.ucode[AMDGPU_UCODE_ID_RLC_DRAM].ucode_id = AMDGPU_UCODE_ID_RLC_DRAM;
            adev->firmware.ucode[AMDGPU_UCODE_ID_RLC_DRAM].fw = adev->gfx.rlc_fw;
        }
    }
    if (min >= 3u && adev->gfx.rlc_fw->size >= sizeof(struct rlc_firmware_header_v2_3)) {
        const struct rlc_firmware_header_v2_3 *v23 = (const struct rlc_firmware_header_v2_3 *)base;
        uint32_t rlcp_sz = le32_to_cpu(v23->rlcp_ucode_size_bytes);
        uint32_t rlcp_off = le32_to_cpu(v23->rlcp_ucode_offset_bytes);
        uint32_t rlcv_sz = le32_to_cpu(v23->rlcv_ucode_size_bytes);
        uint32_t rlcv_off = le32_to_cpu(v23->rlcv_ucode_offset_bytes);
        adev->gfx.rlcp_ucode_version = le32_to_cpu(v23->rlcp_ucode_version);
        adev->gfx.rlcp_ucode_feature_version = le32_to_cpu(v23->rlcp_ucode_feature_version);
        adev->gfx.rlcv_ucode_version = le32_to_cpu(v23->rlcv_ucode_version);
        adev->gfx.rlcv_ucode_feature_version = le32_to_cpu(v23->rlcv_ucode_feature_version);
        if (rlcp_sz > 0u) {
            adev->gfx.rlc.rlcp_ucode = (u8 *)(uintptr_t)(base + rlcp_off);
            adev->gfx.rlc.rlcp_ucode_size_bytes = rlcp_sz;
            adev->firmware.ucode[AMDGPU_UCODE_ID_RLC_P].ucode_id = AMDGPU_UCODE_ID_RLC_P;
            adev->firmware.ucode[AMDGPU_UCODE_ID_RLC_P].fw = adev->gfx.rlc_fw;
        }
        if (rlcv_sz > 0u) {
            adev->gfx.rlc.rlcv_ucode = (u8 *)(uintptr_t)(base + rlcv_off);
            adev->gfx.rlc.rlcv_ucode_size_bytes = rlcv_sz;
            adev->firmware.ucode[AMDGPU_UCODE_ID_RLC_V].ucode_id = AMDGPU_UCODE_ID_RLC_V;
            adev->firmware.ucode[AMDGPU_UCODE_ID_RLC_V].fw = adev->gfx.rlc_fw;
        }
    }
    return 0;
}

void nagi_phx_gfx_rlc_fini(struct amdgpu_device *adev)
{
    if (!adev) {
        return;
    }
    if (adev->gfx.rlc.save_restore_obj) {
        amdgpu_bo_free_kernel(&adev->gfx.rlc.save_restore_obj,
                              &adev->gfx.rlc.save_restore_gpu_addr,
                              (void **)&adev->gfx.rlc.sr_ptr);
    }
    if (adev->gfx.rlc.clear_state_obj) {
        amdgpu_bo_free_kernel(&adev->gfx.rlc.clear_state_obj,
                              &adev->gfx.rlc.clear_state_gpu_addr,
                              (void **)&adev->gfx.rlc.cs_ptr);
    }
    if (adev->gfx.rlc.cp_table_obj) {
        amdgpu_bo_free_kernel(&adev->gfx.rlc.cp_table_obj,
                              &adev->gfx.rlc.cp_table_gpu_addr,
                              (void **)&adev->gfx.rlc.cp_table_ptr);
    }
}

int amdgpu_gfx_rlc_init_csb(struct amdgpu_device *adev)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    u32 dws;
    int r;

    if (!a || !adev) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_gfx_rlc_init_csb", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (!adev->gfx.rlc.funcs || !adev->gfx.rlc.funcs->get_csb_size) {
        return -EINVAL;
    }
    dws = adev->gfx.rlc.funcs->get_csb_size(adev);
    if (dws == 0u) {
        return 0;
    }
    adev->gfx.rlc.clear_state_size = dws;
    if (adev->gfx.rlc.clear_state_obj) {
        return 0;
    }
    r = amdgpu_bo_create_kernel(adev, (unsigned long)dws * 4UL, PAGE_SIZE,
                                AMDGPU_GEM_DOMAIN_VRAM | AMDGPU_GEM_DOMAIN_GTT,
                                &adev->gfx.rlc.clear_state_obj,
                                &adev->gfx.rlc.clear_state_gpu_addr,
                                (void **)&adev->gfx.rlc.cs_ptr);
    if (r != 0) {
        nagi_phx_gfx_rlc_fini(adev);
        return r;
    }
    memset(adev->gfx.rlc.cs_ptr, 0, (size_t)dws * 4u);
    return 0;
}

/* bounded RLC safe-mode confirmation + absent cg_flags fail-closed.
 * NEVER sets in_safe_mode[xcc_id] = true unless RLC is enabled, required cg_flags are set,
 * and gfx_v11_0_set_safe_mode() confirms CMD clear without poll exhaustion (-ETIMEDOUT). */
void amdgpu_gfx_rlc_enter_safe_mode(struct amdgpu_device *adev, int xcc_id)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!adev || xcc_id < 0 || xcc_id >= AMDGPU_MAX_GC_INSTANCES) {
        return;
    }
    if (adev->pdev) {
        adev->pdev->rlc_safe_mode_err = 0;
    }
    if (adev->gfx.rlc.in_safe_mode[xcc_id]) {
        return;
    }
    if (!adev->gfx.rlc.funcs || !adev->gfx.rlc.funcs->is_rlc_enabled ||
        !adev->gfx.rlc.funcs->is_rlc_enabled(adev)) {
        if (adev->pdev) {
            adev->pdev->rlc_safe_mode_err = -EOPNOTSUPP;
        }
        return;
    }
    if ((adev->cg_flags & (AMD_CG_SUPPORT_GFX_CGCG | AMD_CG_SUPPORT_GFX_MGCG | AMD_CG_SUPPORT_GFX_3D_CGCG)) == 0u ||
        !adev->gfx.rlc.funcs->set_safe_mode) {
        if (adev->pdev) {
            adev->pdev->rlc_safe_mode_err = -EOPNOTSUPP;
        }
        return;
    }
    {
        uint32_t before_traps = a ? __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) : 0u;
        adev->gfx.rlc.funcs->set_safe_mode(adev, xcc_id);
        if ((adev->pdev && adev->pdev->rlc_safe_mode_err != 0) ||
            (a && __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps)) {
            adev->gfx.rlc.in_safe_mode[xcc_id] = false;
            if (adev->pdev && adev->pdev->rlc_safe_mode_err == 0) {
                adev->pdev->rlc_safe_mode_err = -ETIMEDOUT;
            }
            return;
        }
    }
    adev->gfx.rlc.in_safe_mode[xcc_id] = true;
}

void amdgpu_gfx_rlc_exit_safe_mode(struct amdgpu_device *adev, int xcc_id)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!adev || xcc_id < 0 || xcc_id >= AMDGPU_MAX_GC_INSTANCES) {
        return;
    }
    if (!adev->gfx.rlc.in_safe_mode[xcc_id]) {
        return;
    }
    /* Keep in_safe_mode[xcc_id] == true whenever hardware access is lost or the
     * forward-write barrier would drop unset_safe_mode, so unwind_acquired_once_impl
     * exits RLC safe mode cleanly before hw_fini. */
    if (a && (nagi_phx_hw_access_lost(a) || nagi_phx_forward_op_blocked(a))) {
        return;
    }
    if (adev->gfx.rlc.funcs && adev->gfx.rlc.funcs->is_rlc_enabled &&
        adev->gfx.rlc.funcs->is_rlc_enabled(adev) &&
        (adev->cg_flags & (AMD_CG_SUPPORT_GFX_CGCG | AMD_CG_SUPPORT_GFX_MGCG | AMD_CG_SUPPORT_GFX_3D_CGCG)) != 0u &&
        adev->gfx.rlc.funcs->unset_safe_mode) {
        adev->gfx.rlc.funcs->unset_safe_mode(adev, xcc_id);
    }
    adev->gfx.rlc.in_safe_mode[xcc_id] = false;
}

/* validate GC topology bounds & divisors before CU/MQD initialization. */
int nagi_phx_gfx_validate_topology(const struct amdgpu_device *adev)
{
    if (!adev) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (adev->gfx.config.max_shader_engines == 0u || adev->gfx.config.max_shader_engines > 8u ||
        adev->gfx.config.max_sh_per_se == 0u || adev->gfx.config.max_sh_per_se > 4u ||
        adev->gfx.config.max_cu_per_sh == 0u || adev->gfx.config.max_cu_per_sh > 16u ||
        adev->gfx.config.max_backends_per_se == 0u || adev->gfx.config.max_backends_per_se > 8u ||
        adev->gfx.config.max_texture_channel_caches == 0u ||
        adev->gfx.config.max_texture_channel_caches > 32u) {
        return NAGI_PHX_ERR_INVALID;
    }
    return NAGI_PHX_OK;
}

/* ---- Cleaner Shader BO lifecycle (matches Linux v7.3 amdgpu_gfx.c:2467-2500) ---- */
int amdgpu_gfx_cleaner_shader_sw_init(struct amdgpu_device *adev, unsigned int cleaner_shader_size)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!a || !adev) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_gfx_cleaner_shader_sw_init", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (!adev->gfx.enable_cleaner_shader || cleaner_shader_size == 0u) {
        return -EOPNOTSUPP;
    }
    if (adev->gfx.cleaner_shader_obj) {
        return 0;
    }
    return amdgpu_bo_create_kernel(adev, cleaner_shader_size, PAGE_SIZE,
                                   AMDGPU_GEM_DOMAIN_VRAM | AMDGPU_GEM_DOMAIN_GTT,
                                   &adev->gfx.cleaner_shader_obj,
                                   &adev->gfx.cleaner_shader_gpu_addr,
                                   (void **)&adev->gfx.cleaner_shader_cpu_ptr);
}

void amdgpu_gfx_cleaner_shader_sw_fini(struct amdgpu_device *adev)
{
    if (!adev || !adev->gfx.cleaner_shader_obj) {
        return;
    }
    amdgpu_bo_free_kernel(&adev->gfx.cleaner_shader_obj,
                          &adev->gfx.cleaner_shader_gpu_addr,
                          (void **)&adev->gfx.cleaner_shader_cpu_ptr);
}

void amdgpu_gfx_cleaner_shader_init(struct amdgpu_device *adev,
                                    unsigned int cleaner_shader_size,
                                    const void *cleaner_shader_ptr)
{
    if (!adev || !adev->gfx.enable_cleaner_shader || cleaner_shader_size == 0u) {
        return;
    }
    if (adev->gfx.cleaner_shader_cpu_ptr && cleaner_shader_ptr) {
        memcpy_toio(adev->gfx.cleaner_shader_cpu_ptr, cleaner_shader_ptr, cleaner_shader_size);
    }
}

static bool fw_span_valid(size_t fw_size, uint32_t min_off, uint32_t off, uint32_t sz)
{
    if (sz == 0u) {
        return true;
    }
    if (off < min_off || (uint64_t)off > (uint64_t)fw_size) {
        return false;
    }
    return (uint64_t)sz <= ((uint64_t)fw_size - (uint64_t)off);
}

static bool validate_gfx_cp_fw(const struct firmware *fw, uint32_t ucode_id,
                               uint32_t *out_ver, uint32_t *out_feat)
{
    const struct common_firmware_header *hdr;
    uint16_t maj;
    uint32_t hdr_sz;
    bool is_rs64;
    bool is_stack;

    if (!fw || !fw->data || fw->size < sizeof(*hdr)) {
        return false;
    }
    is_rs64 = (ucode_id == (uint32_t)AMDGPU_UCODE_ID_CP_RS64_PFP ||
               ucode_id == (uint32_t)AMDGPU_UCODE_ID_CP_RS64_ME ||
               ucode_id == (uint32_t)AMDGPU_UCODE_ID_CP_RS64_MEC ||
               ucode_id == (uint32_t)AMDGPU_UCODE_ID_CP_RS64_PFP_P0_STACK ||
               ucode_id == (uint32_t)AMDGPU_UCODE_ID_CP_RS64_PFP_P1_STACK ||
               ucode_id == (uint32_t)AMDGPU_UCODE_ID_CP_RS64_ME_P0_STACK ||
               ucode_id == (uint32_t)AMDGPU_UCODE_ID_CP_RS64_ME_P1_STACK ||
               ucode_id == (uint32_t)AMDGPU_UCODE_ID_CP_RS64_MEC_P0_STACK ||
               ucode_id == (uint32_t)AMDGPU_UCODE_ID_CP_RS64_MEC_P1_STACK ||
               ucode_id == (uint32_t)AMDGPU_UCODE_ID_CP_RS64_MEC_P2_STACK ||
               ucode_id == (uint32_t)AMDGPU_UCODE_ID_CP_RS64_MEC_P3_STACK);
    is_stack = (ucode_id == (uint32_t)AMDGPU_UCODE_ID_CP_RS64_PFP_P0_STACK ||
                ucode_id == (uint32_t)AMDGPU_UCODE_ID_CP_RS64_PFP_P1_STACK ||
                ucode_id == (uint32_t)AMDGPU_UCODE_ID_CP_RS64_ME_P0_STACK ||
                ucode_id == (uint32_t)AMDGPU_UCODE_ID_CP_RS64_ME_P1_STACK ||
                ucode_id == (uint32_t)AMDGPU_UCODE_ID_CP_RS64_MEC_P0_STACK ||
                ucode_id == (uint32_t)AMDGPU_UCODE_ID_CP_RS64_MEC_P1_STACK ||
                ucode_id == (uint32_t)AMDGPU_UCODE_ID_CP_RS64_MEC_P2_STACK ||
                ucode_id == (uint32_t)AMDGPU_UCODE_ID_CP_RS64_MEC_P3_STACK);

    hdr = (const struct common_firmware_header *)fw->data;
    maj = le16_to_cpu(hdr->header_version_major);
    hdr_sz = le32_to_cpu(hdr->header_size_bytes);
    if (is_rs64) {
        const struct gfx_firmware_header_v2_0 *g2 = (const struct gfx_firmware_header_v2_0 *)fw->data;
        uint32_t u_off, u_sz, d_off, d_sz;
        if (maj != 2u || fw->size < sizeof(*g2) || hdr_sz < sizeof(*g2) || hdr_sz > fw->size) {
            return false;
        }
        u_off = le32_to_cpu(g2->ucode_offset_bytes);
        u_sz  = le32_to_cpu(g2->ucode_size_bytes);
        d_off = le32_to_cpu(g2->data_offset_bytes);
        d_sz  = le32_to_cpu(g2->data_size_bytes);
        if (u_sz == 0u || (is_stack && d_sz == 0u) ||
            !fw_span_valid(fw->size, hdr_sz, u_off, u_sz) ||
            !fw_span_valid(fw->size, hdr_sz, d_off, d_sz)) {
            return false;
        }
        *out_ver = le32_to_cpu(g2->header.ucode_version);
        *out_feat = le32_to_cpu(g2->ucode_feature_version);
        return true;
    }
    /* Legacy v1 CP ucode IDs require header major == 1. */
    if (maj == 1u) {
        const struct gfx_firmware_header_v1_0 *g1 = (const struct gfx_firmware_header_v1_0 *)fw->data;
        uint32_t arr_off = le32_to_cpu(g1->header.ucode_array_offset_bytes);
        uint32_t u_sz = le32_to_cpu(g1->header.ucode_size_bytes);
        if (fw->size < sizeof(*g1) || hdr_sz < sizeof(*g1) || hdr_sz > fw->size) {
            return false;
        }
        if (u_sz == 0u || !fw_span_valid(fw->size, hdr_sz, arr_off, u_sz)) {
            return false;
        }
        if (ucode_id == (uint32_t)AMDGPU_UCODE_ID_CP_MEC1_JT) {
            uint32_t jt_off = le32_to_cpu(g1->jt_offset);
            uint32_t jt_sz = le32_to_cpu(g1->jt_size);
            if (jt_sz == 0u || jt_sz > (UINT32_MAX / 4u) || jt_off > (UINT32_MAX / 4u)) {
                return false;
            }
            uint32_t jt_off_bytes = jt_off * 4u;
            uint32_t jt_sz_bytes = jt_sz * 4u;
            if (jt_off_bytes > (UINT32_MAX - arr_off) ||
                !fw_span_valid(fw->size, arr_off, arr_off + jt_off_bytes, jt_sz_bytes)) {
                return false;
            }
        }
        *out_ver = le32_to_cpu(g1->header.ucode_version);
        *out_feat = le32_to_cpu(g1->ucode_feature_version);
        return true;
    }
    return false;
}

void amdgpu_gfx_cp_init_microcode(struct amdgpu_device *adev, uint32_t ucode_id)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    const struct firmware **fw_slot = NULL;
    uint32_t *ver_slot = NULL;
    uint32_t *feat_slot = NULL;
    const char *suffix = NULL;
    uint32_t ver = 0u, feat = 0u;
    bool loaded_here = false;

    if (!a || ucode_id >= (uint32_t)AMDGPU_UCODE_ID_MAXIMUM) {
        (void)nagi_phx_record_trap(a, "amdgpu_gfx_cp_init_microcode", NAGI_PHX_ERR_INVALID);
        return;
    }
    if (nagi_phx_require_irql(a, "amdgpu_gfx_cp_init_microcode", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return;
    }
    switch (ucode_id) {
    case AMDGPU_UCODE_ID_CP_PFP:
    case AMDGPU_UCODE_ID_CP_RS64_PFP:
    case AMDGPU_UCODE_ID_CP_RS64_PFP_P0_STACK:
    case AMDGPU_UCODE_ID_CP_RS64_PFP_P1_STACK:
        fw_slot = &adev->gfx.pfp_fw;
        ver_slot = &adev->gfx.pfp_fw_version;
        feat_slot = &adev->gfx.pfp_feature_version;
        suffix = "pfp";
        break;
    case AMDGPU_UCODE_ID_CP_ME:
    case AMDGPU_UCODE_ID_CP_RS64_ME:
    case AMDGPU_UCODE_ID_CP_RS64_ME_P0_STACK:
    case AMDGPU_UCODE_ID_CP_RS64_ME_P1_STACK:
        fw_slot = &adev->gfx.me_fw;
        ver_slot = &adev->gfx.me_fw_version;
        feat_slot = &adev->gfx.me_feature_version;
        suffix = "me";
        break;
    case AMDGPU_UCODE_ID_CP_MEC1:
    case AMDGPU_UCODE_ID_CP_MEC1_JT:
    case AMDGPU_UCODE_ID_CP_RS64_MEC:
    case AMDGPU_UCODE_ID_CP_RS64_MEC_P0_STACK:
    case AMDGPU_UCODE_ID_CP_RS64_MEC_P1_STACK:
    case AMDGPU_UCODE_ID_CP_RS64_MEC_P2_STACK:
    case AMDGPU_UCODE_ID_CP_RS64_MEC_P3_STACK:
        fw_slot = &adev->gfx.mec_fw;
        ver_slot = &adev->gfx.mec_fw_version;
        feat_slot = &adev->gfx.mec_feature_version;
        suffix = "mec";
        break;
    default:
        (void)nagi_phx_record_trap(a, "amdgpu_gfx_cp_init_microcode", NAGI_PHX_ERR_NOTSUPP);
        return;
    }

    if (!*fw_slot) {
        char ucode_prefix[32];
        int rc;
        amdgpu_ucode_ip_version_decode(adev, GC_HWIP, ucode_prefix, (int)sizeof(ucode_prefix));
        rc = amdgpu_ucode_request(adev, fw_slot, AMDGPU_UCODE_REQUIRED,
                                  "amdgpu/%s_%s.bin", ucode_prefix, suffix);
        if (rc != 0) {
            (void)nagi_phx_record_trap(a, "amdgpu_gfx_cp_init_microcode", rc);
            return;
        }
        loaded_here = true;
    }
    if (!validate_gfx_cp_fw(*fw_slot, ucode_id, &ver, &feat)) {
        if (loaded_here) {
            amdgpu_ucode_release(fw_slot);
        }
        (void)nagi_phx_record_trap(a, "amdgpu_gfx_cp_init_microcode", NAGI_PHX_ERR_INVALID);
        return;
    }
    *ver_slot = ver;
    *feat_slot = feat;
    adev->firmware.ucode[ucode_id].ucode_id = (enum AMDGPU_UCODE_ID)ucode_id;
    adev->firmware.ucode[ucode_id].fw = *fw_slot;
}

int amdgpu_gfx_mqd_sw_init(struct amdgpu_device *adev, unsigned mqd_size, int xcc_id)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    struct amdgpu_ring *ring;
    u32 domain = AMDGPU_GEM_DOMAIN_GTT | AMDGPU_GEM_DOMAIN_VRAM;
    unsigned gfx_mqd_size, compute_mqd_size;
    int i, j, r;

    if (!a || !adev || xcc_id < 0 || xcc_id >= AMDGPU_MAX_GC_INSTANCES) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_gfx_mqd_sw_init", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    gfx_mqd_size = adev->mqds[AMDGPU_HW_IP_GFX].mqd_size ? adev->mqds[AMDGPU_HW_IP_GFX].mqd_size : mqd_size;
    compute_mqd_size = adev->mqds[AMDGPU_HW_IP_COMPUTE].mqd_size ? adev->mqds[AMDGPU_HW_IP_COMPUTE].mqd_size : mqd_size;

    if (amdgpu_async_gfx_ring) {
        for (i = 0; i < adev->gfx.num_gfx_rings && i < AMDGPU_MAX_GFX_RINGS; i++) {
            ring = &adev->gfx.gfx_ring[i];
            if (!ring->mqd_obj) {
                r = amdgpu_bo_create_kernel(adev, AMDGPU_MQD_SIZE_ALIGN(gfx_mqd_size),
                                            PAGE_SIZE, domain, &ring->mqd_obj,
                                            &ring->mqd_gpu_addr, &ring->mqd_ptr);
                if (r != 0) {
                    amdgpu_gfx_mqd_sw_fini(adev, xcc_id);
                    return r;
                }
                ring->mqd_size = gfx_mqd_size;
                adev->gfx.me.mqd_backup[i] = nagi_phx_alloc_for(a, gfx_mqd_size, "amdgpu_gfx_mqd_sw_init");
                if (!adev->gfx.me.mqd_backup[i]) {
                    amdgpu_gfx_mqd_sw_fini(adev, xcc_id);
                    return -ENOMEM;
                }
            }
        }
    }

    for (i = 0; i < adev->gfx.num_compute_rings; i++) {
        j = i + xcc_id * adev->gfx.num_compute_rings;
        if (j >= AMDGPU_MAX_COMPUTE_RINGS * AMDGPU_MAX_GC_INSTANCES) {
            break;
        }
        ring = &adev->gfx.compute_ring[j];
        if (!ring->mqd_obj) {
            r = amdgpu_bo_create_kernel(adev, AMDGPU_MQD_SIZE_ALIGN(compute_mqd_size),
                                        PAGE_SIZE, domain, &ring->mqd_obj,
                                        &ring->mqd_gpu_addr, &ring->mqd_ptr);
            if (r != 0) {
                amdgpu_gfx_mqd_sw_fini(adev, xcc_id);
                return r;
            }
            ring->mqd_size = compute_mqd_size;
            adev->gfx.mec.mqd_backup[j] = nagi_phx_alloc_for(a, compute_mqd_size, "amdgpu_gfx_mqd_sw_init");
            if (!adev->gfx.mec.mqd_backup[j]) {
                amdgpu_gfx_mqd_sw_fini(adev, xcc_id);
                return -ENOMEM;
            }
        }
    }
    return 0;
}

void amdgpu_gfx_mqd_sw_fini(struct amdgpu_device *adev, int xcc_id)
{
    struct amdgpu_ring *ring;
    struct amdgpu_kiq *kiq;
    int i, j;

    if (!adev || xcc_id < 0 || xcc_id >= AMDGPU_MAX_GC_INSTANCES) {
        return;
    }
    for (i = 0; i < AMDGPU_MAX_GFX_RINGS; i++) {
        ring = &adev->gfx.gfx_ring[i];
        if (adev->gfx.me.mqd_backup[i]) {
            kfree(adev->gfx.me.mqd_backup[i]);
            adev->gfx.me.mqd_backup[i] = NULL;
        }
        if (ring->mqd_obj) {
            amdgpu_bo_free_kernel(&ring->mqd_obj, &ring->mqd_gpu_addr, &ring->mqd_ptr);
        }
    }
    for (i = 0; i < AMDGPU_MAX_COMPUTE_RINGS; i++) {
        j = i + xcc_id * AMDGPU_MAX_COMPUTE_RINGS;
        if (j >= AMDGPU_MAX_COMPUTE_RINGS * AMDGPU_MAX_GC_INSTANCES) {
            break;
        }
        ring = &adev->gfx.compute_ring[j];
        if (adev->gfx.mec.mqd_backup[j]) {
            kfree(adev->gfx.mec.mqd_backup[j]);
            adev->gfx.mec.mqd_backup[j] = NULL;
        }
        if (ring->mqd_obj) {
            amdgpu_bo_free_kernel(&ring->mqd_obj, &ring->mqd_gpu_addr, &ring->mqd_ptr);
        }
    }
    kiq = &adev->gfx.kiq[xcc_id];
    if (kiq->mqd_backup) {
        kfree(kiq->mqd_backup);
        kiq->mqd_backup = NULL;
    }
    if (kiq->ring.mqd_obj) {
        amdgpu_bo_free_kernel(&kiq->ring.mqd_obj, &kiq->ring.mqd_gpu_addr, &kiq->ring.mqd_ptr);
    }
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

/* Preserve hardware queue topology (me.num_queue_per_pipe=2, mec.num_pipe_per_mec=4,
 * mec.num_queue_per_pipe=4) and only populate active kernel queue bitmaps so amdgpu_mes_init()
 * computes non-zero gfx_hqd_mask and compute_hqd_mask! */
static int gfx_me_queue_to_bit(const struct amdgpu_device *adev, int me, int pipe, int queue)
{
    int bit = 0;
    bit += me * (int)adev->gfx.me.num_pipe_per_me * (int)adev->gfx.me.num_queue_per_pipe;
    bit += pipe * (int)adev->gfx.me.num_queue_per_pipe;
    bit += queue;
    return bit;
}

static int gfx_mec_queue_to_bit(const struct amdgpu_device *adev, int mec, int pipe, int queue)
{
    int bit = 0;
    bit += mec * (int)adev->gfx.mec.num_pipe_per_mec * (int)adev->gfx.mec.num_queue_per_pipe;
    bit += pipe * (int)adev->gfx.mec.num_queue_per_pipe;
    bit += queue;
    return bit;
}

void amdgpu_gfx_graphics_queue_acquire(struct amdgpu_device *adev)
{
    if (!adev) {
        return;
    }
    bitmap_zero(adev->gfx.me.queue_bitmap, AMDGPU_MAX_GFX_QUEUES);
    /* Enable 1 KGQ (me=0, pipe=0, queue=0) while leaving me.num_queue_per_pipe=2 intact! */
    set_bit(0, adev->gfx.me.queue_bitmap);
    /* Keep num_gfx_rings in exact 1:1 parity with enabled queue_bitmap bits (F32 early_init sets GFX11_NUM_GFX_RINGS=2). */
    if (adev->gfx.num_gfx_rings > 1) {
        adev->gfx.num_gfx_rings = 1;
    }
}

void amdgpu_gfx_compute_queue_acquire(struct amdgpu_device *adev)
{
    if (!adev) {
        return;
    }
    bitmap_zero(adev->gfx.mec_bitmap[0].queue_bitmap, AMDGPU_MAX_COMPUTE_QUEUES);
    /* Enable 1 KCQ (mec=0, pipe=0, queue=0) while leaving mec 4x4 topology intact! */
    set_bit(0, adev->gfx.mec_bitmap[0].queue_bitmap);
    if (adev->gfx.num_compute_rings > 1) {
        adev->gfx.num_compute_rings = 1;
    }
}

bool amdgpu_gfx_is_me_queue_enabled(struct amdgpu_device *adev, int me, int pipe, int queue)
{
    int bit;
    if (!adev || me < 0 || pipe < 0 || queue < 0) {
        return false;
    }
    bit = gfx_me_queue_to_bit(adev, me, pipe, queue);
    if (bit < 0 || bit >= AMDGPU_MAX_GFX_QUEUES) {
        return false;
    }
    return test_bit(bit, adev->gfx.me.queue_bitmap) != 0;
}

bool amdgpu_gfx_is_mec_queue_enabled(struct amdgpu_device *adev, int xcc_id, int mec, int pipe, int queue)
{
    int bit;
    if (!adev || xcc_id < 0 || xcc_id >= AMDGPU_MAX_GC_INSTANCES || mec < 0 || pipe < 0 || queue < 0) {
        return false;
    }
    bit = gfx_mec_queue_to_bit(adev, mec, pipe, queue);
    if (bit < 0 || bit >= AMDGPU_MAX_COMPUTE_QUEUES) {
        return false;
    }
    return test_bit(bit, adev->gfx.mec_bitmap[xcc_id].queue_bitmap) != 0;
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
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    struct amdgpu_kiq *kiq;
    struct amdgpu_ring *kiq_ring;
    int r = 0, i, j;

    if (!a || !adev || xcc_id < 0 || xcc_id >= AMDGPU_MAX_GC_INSTANCES) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_gfx_enable_kgq", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    amdgpu_device_flush_hdp(adev, NULL);

    if (adev->mes.enable_legacy_queue_map || adev->enable_mes) {
        for (i = 0; i < adev->gfx.num_gfx_rings; i++) {
            j = i + xcc_id * adev->gfx.num_gfx_rings;
            r = nagi_phx_mes_map_legacy_queue(adev, &adev->gfx.gfx_ring[j], (uint32_t)xcc_id);
            if (r != 0) {
                return r;
            }
        }
        return 0;
    }

    kiq = &adev->gfx.kiq[xcc_id];
    kiq_ring = &kiq->ring;
    if (!kiq->pmf || !kiq->pmf->kiq_map_queues) {
        return -EINVAL;
    }
    mutex_lock(&a->kiq_producer_mutex);
    spin_lock(&kiq->ring_lock);
    r = amdgpu_ring_alloc(kiq_ring, kiq->pmf->map_queues_size * (unsigned)adev->gfx.num_gfx_rings);
    if (r != 0) {
        spin_unlock(&kiq->ring_lock);
        mutex_unlock(&a->kiq_producer_mutex);
        return r;
    }
    for (i = 0; i < adev->gfx.num_gfx_rings; i++) {
        j = i + xcc_id * adev->gfx.num_gfx_rings;
        kiq->pmf->kiq_map_queues(kiq_ring, &adev->gfx.gfx_ring[j]);
    }
    amdgpu_ring_commit(kiq_ring);
    /* Drop kiq->ring_lock BEFORE PASSIVE-only amdgpu_ring_test_helper,
     * while holding PASSIVE kiq_producer_mutex across commit + scratch test! */
    spin_unlock(&kiq->ring_lock);
    r = amdgpu_ring_test_helper(kiq_ring);
    mutex_unlock(&a->kiq_producer_mutex);
    return r;
}

int amdgpu_gfx_disable_kgq(struct amdgpu_device *adev, int xcc_id)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    int i, j, r = 0;
    if (!a || !adev || xcc_id < 0 || xcc_id >= AMDGPU_MAX_GC_INSTANCES) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_gfx_disable_kgq", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (adev->enable_mes) {
        for (i = 0; i < adev->gfx.num_gfx_rings; i++) {
            j = i + xcc_id * adev->gfx.num_gfx_rings;
            int ur = amdgpu_mes_unmap_legacy_queue(adev, &adev->gfx.gfx_ring[j],
                                                   PREEMPT_QUEUES, 0ULL, 0ULL, (uint32_t)xcc_id);
            if (ur != 0 && r == 0) {
                r = ur;
            }
        }
        return r;
    }
    return 0;
}

int amdgpu_gfx_enable_kcq(struct amdgpu_device *adev, int xcc_id)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    struct amdgpu_kiq *kiq;
    struct amdgpu_ring *kiq_ring;
    int r = 0, i, j;

    if (!a || !adev || xcc_id < 0 || xcc_id >= AMDGPU_MAX_GC_INSTANCES) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_gfx_enable_kcq", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    amdgpu_device_flush_hdp(adev, NULL);

    if (adev->mes.enable_legacy_queue_map || adev->enable_mes) {
        kiq = &adev->gfx.kiq[xcc_id];
        kiq_ring = &kiq->ring;
        if (!adev->enable_uni_mes && kiq->pmf && kiq->pmf->kiq_set_resources && kiq_ring->ring) {
            /* serialize KIQ resource commit through scratch test under
             * PASSIVE_LEVEL kiq_producer_mutex (dropping kiq->ring_lock before test_helper). */
            mutex_lock(&a->kiq_producer_mutex);
            spin_lock(&kiq->ring_lock);
            r = amdgpu_ring_alloc(kiq_ring, kiq->pmf->set_resources_size);
            if (r != 0) {
                spin_unlock(&kiq->ring_lock);
                mutex_unlock(&a->kiq_producer_mutex);
                return r;
            }
            kiq->pmf->kiq_set_resources(kiq_ring, ~0ULL);
            amdgpu_ring_commit(kiq_ring);
            spin_unlock(&kiq->ring_lock);
            r = amdgpu_ring_test_helper(kiq_ring);
            mutex_unlock(&a->kiq_producer_mutex);
            if (r != 0) {
                return r;
            }
        }
        for (i = 0; i < adev->gfx.num_compute_rings; i++) {
            j = i + xcc_id * adev->gfx.num_compute_rings;
            r = nagi_phx_mes_map_legacy_queue(adev, &adev->gfx.compute_ring[j], (uint32_t)xcc_id);
            if (r != 0) {
                return r;
            }
        }
        return 0;
    }
    return -EINVAL;
}

int amdgpu_gfx_disable_kcq(struct amdgpu_device *adev, int xcc_id)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    int i, j, r = 0;
    if (!a || !adev || xcc_id < 0 || xcc_id >= AMDGPU_MAX_GC_INSTANCES) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_gfx_disable_kcq", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (adev->enable_mes) {
        for (i = 0; i < adev->gfx.num_compute_rings; i++) {
            j = i + xcc_id * adev->gfx.num_compute_rings;
            int ur = amdgpu_mes_unmap_legacy_queue(adev, &adev->gfx.compute_ring[j],
                                                   RESET_QUEUES, 0ULL, 0ULL, (uint32_t)xcc_id);
            if (ur != 0 && r == 0) {
                r = ur;
            }
        }
        return r;
    }
    return 0;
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
    u32 count = 0u;
    if (!buffer) {
        return 0u;
    }
    buffer[count++] = cpu_to_le32(PACKET3(PACKET3_PREAMBLE_CNTL, 0));
    buffer[count++] = cpu_to_le32(PACKET3_PREAMBLE_BEGIN_CLEAR_STATE);
    buffer[count++] = cpu_to_le32(PACKET3(PACKET3_CONTEXT_CONTROL, 1));
    buffer[count++] = cpu_to_le32(0x80000000u);
    buffer[count++] = cpu_to_le32(0x80000000u);
    return count;
}

u32 amdgpu_gfx_csb_data_parser(struct amdgpu_device *adev, u32 *buffer, u32 count)
{
    const struct cs_section_def *sect;
    const struct cs_extent_def *ext;
    if (!adev || !buffer || !adev->gfx.rlc.cs_data) {
        return count;
    }
    for (sect = adev->gfx.rlc.cs_data; sect->section != NULL; ++sect) {
        for (ext = sect->section; ext->extent != NULL; ++ext) {
            if (sect->id == SECT_CONTEXT) {
                buffer[count++] = cpu_to_le32(PACKET3(PACKET3_SET_CONTEXT_REG, ext->reg_count));
                buffer[count++] = cpu_to_le32(ext->reg_index - PACKET3_SET_CONTEXT_REG_START);
                for (u32 i = 0u; i < ext->reg_count; i++) {
                    buffer[count++] = cpu_to_le32(ext->extent[i]);
                }
            }
        }
    }
    return count;
}

void amdgpu_gfx_csb_preamble_end(u32 *buffer, u32 count)
{
    if (!buffer) {
        return;
    }
    buffer[count++] = cpu_to_le32(PACKET3(PACKET3_PREAMBLE_CNTL, 0));
    buffer[count++] = cpu_to_le32(PACKET3_PREAMBLE_END_CLEAR_STATE);
    buffer[count++] = cpu_to_le32(PACKET3(PACKET3_CLEAR_STATE, 0));
    buffer[count++] = cpu_to_le32(0u);
}

/* DISPATCH-safe non-trapping privileged-fault handler (zero global scope touch). */
void amdgpu_gfx_handle_priv_fault(struct amdgpu_device *adev, struct amdgpu_iv_entry *entry,
                                  u8 me_id, u8 pipe_id, u8 queue_id)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    (void)entry;
    (void)me_id;
    (void)pipe_id;
    (void)queue_id;
    if (a) {
        (void)__atomic_add_fetch(&a->priv_fault_count, 1u, __ATOMIC_ACQ_REL);
        nagi_phx_log(a, 3u, "amdgpu_gfx_handle_priv_fault: CP privileged fault logged");
    }
}

int amdgpu_gfx_ring_preempt_ib(struct amdgpu_ring *ring)
{
    if (!ring || !ring->adev) {
        return -EINVAL;
    }
    if (ring->adev->enable_mes) {
        return -EINVAL; /* MES manages preemption; legacy KIQ path inactive */
    }
    return -EOPNOTSUPP;
}

static void phx_gfx_mqd_reset_restore(struct amdgpu_ring *ring)
{
    struct amdgpu_device *adev;
    if (!ring || !ring->adev || !ring->mqd_ptr || !ring->funcs) {
        return;
    }
    adev = ring->adev;
    if (ring->funcs->type == AMDGPU_RING_TYPE_GFX) {
        int idx = (int)(ring - &adev->gfx.gfx_ring[0]);
        if (idx >= 0 && idx < AMDGPU_MAX_GFX_RINGS && adev->gfx.me.mqd_backup[idx]) {
            memcpy_toio(ring->mqd_ptr, adev->gfx.me.mqd_backup[idx], ring->mqd_size);
        }
    } else if (ring->funcs->type == AMDGPU_RING_TYPE_COMPUTE) {
        int idx = (int)(ring - &adev->gfx.compute_ring[0]);
        if (idx >= 0 && idx < (AMDGPU_MAX_COMPUTE_RINGS * AMDGPU_MAX_GC_INSTANCES) &&
            adev->gfx.mec.mqd_backup[idx]) {
            memcpy_toio(ring->mqd_ptr, adev->gfx.mec.mqd_backup[idx], ring->mqd_size);
        }
    }
    ring->wptr = 0ULL;
    if (ring->wptr_cpu_addr) {
        atomic64_set((atomic64_t *)ring->wptr_cpu_addr, 0);
    }
    if (ring->ring) {
        memset32(ring->ring, ring->funcs->nop, ring->ring_size / 4u);
    }
}

static int phx_gfx_mes_reset_queue_start(struct amdgpu_ring *ring, unsigned int vmid,
                                         struct amdgpu_fence *timedout_fence, bool use_mmio)
{
    struct amdgpu_device *adev = ring ? ring->adev : NULL;
    bool reinit_queue;
    int r;

    if (!adev || !ring || !ring->funcs) {
        return -EINVAL;
    }
    if (ring->funcs->type == AMDGPU_RING_TYPE_COMPUTE && adev->mes.compute_pipe_reset_enabled) {
        reinit_queue = true;
    } else if (ring->funcs->type == AMDGPU_RING_TYPE_GFX && adev->mes.gfx_pipe_reset_enabled) {
        reinit_queue = true;
    } else {
        reinit_queue = use_mmio;
    }

    amdgpu_ring_reset_helper_begin(ring, timedout_fence);
    r = amdgpu_mes_reset_legacy_queue(adev, ring, vmid, use_mmio, 0u);
    if (r != 0) {
        return r;
    }
    if (reinit_queue) {
        r = amdgpu_mes_unmap_legacy_queue(adev, ring, RESET_QUEUES, 0ULL, 0ULL, 0u);
        if (r != 0) {
            return r;
        }
        phx_gfx_mqd_reset_restore(ring);
        r = nagi_phx_mes_map_legacy_queue(adev, ring, 0u);
        if (r != 0) {
            return r;
        }
    }
    return 0;
}

int amdgpu_gfx_mes_reset_queue(struct amdgpu_ring *ring, unsigned int vmid,
                               struct amdgpu_fence *timedout_fence, bool use_mmio)
{
    NagiPhxAdapter *a = (ring && ring->adev) ? nagi_phx_from_adev(ring->adev) : NULL;
    int r;
    if (!a || !ring) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_gfx_mes_reset_queue", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    r = phx_gfx_mes_reset_queue_start(ring, vmid, timedout_fence, use_mmio);
    if (r != 0) {
        return r;
    }
    return amdgpu_ring_reset_helper_end(ring, timedout_fence);
}

int amdgpu_gfx_reset_mes_compute(struct amdgpu_device *adev, struct amdgpu_ring *ring,
                                 struct amdgpu_fence *guilty_fence,
                                 struct amdgpu_usermode_queue *uq,
                                 unsigned int *hung_queue_count,
                                 void *faulty_queue_input)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    unsigned int num_hung = 0u;
    bool use_mmio;
    int r = 0, resume_r = 0, end_r = 0;

    (void)uq;
    (void)faulty_queue_input;
    if (!a || !adev) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_gfx_reset_mes_compute", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    /* KCQ reset on GC 11.0.1 requires MES suspend/resume (fw >= 0x63)
     * and MMIO queue reset (pipe fallback disabled; Mode 2 escalates on failure). */
    use_mmio = adev->gfx.mec.use_mmio_for_reset;
    mutex_lock(&adev->gfx.mec.reset_mutex);

    r = nagi_phx_mes_suspend(adev, 0u);
    if (r == -EOPNOTSUPP) {
        /* Firmware < 0x63 does not support suspend_all_gangs; fail closed immediately. */
        mutex_unlock(&adev->gfx.mec.reset_mutex);
        return r;
    }
    if (r != 0) {
        if (!adev->gfx.mec.mes_hung_db_array) {
            r = -EINVAL;
            goto out_resume;
        }
        r = nagi_phx_mes_detect_and_reset_hung_queues(adev, AMDGPU_RING_TYPE_COMPUTE, true,
                                                      &num_hung, adev->gfx.mec.mes_hung_db_array, 0u);
        if (r != 0) {
            /* Command-channel loss: do NOT attempt queue reset; try resume and fail closed. */
            goto out_resume;
        }
        if (hung_queue_count) {
            *hung_queue_count = num_hung;
        }
    }
    if (ring) {
        r = phx_gfx_mes_reset_queue_start(ring, 0u, guilty_fence, use_mmio);
    }

out_resume:
    /* strictly check amdgpu_mes_resume() return value! If resume fails,
     * NEVER call amdgpu_ring_reset_helper_end() / restart scheduler. */
    resume_r = amdgpu_mes_resume(adev, 0u);
    if (resume_r != 0 && r == 0) {
        r = resume_r;
    }
    if (ring && r == 0 && resume_r == 0) {
        end_r = amdgpu_ring_reset_helper_end(ring, guilty_fence);
        if (end_r != 0) {
            r = end_r;
        }
    }
    mutex_unlock(&adev->gfx.mec.reset_mutex);
    return r;
}

/* ---- SDMA 6.0.1 single-instance helpers ---- */
int amdgpu_sdma_init_microcode(struct amdgpu_device *adev, u32 instance, bool duplicate)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    const struct common_firmware_header *hdr;
    char ucode_prefix[32];
    uint16_t maj;
    uint32_t hdr_sz;
    int rc;

    (void)duplicate;
    if (!a || instance >= (u32)AMDGPU_MAX_SDMA_INSTANCES ||
        (adev->sdma.num_instances > 0 && instance >= (u32)adev->sdma.num_instances)) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_sdma_init_microcode", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (adev->sdma.instance[instance].fw) {
        amdgpu_ucode_release(&adev->sdma.instance[instance].fw);
    }
    amdgpu_ucode_ip_version_decode(adev, SDMA0_HWIP, ucode_prefix, (int)sizeof(ucode_prefix));
    rc = amdgpu_ucode_request(adev, &adev->sdma.instance[instance].fw, AMDGPU_UCODE_REQUIRED,
                              "amdgpu/%s.bin", ucode_prefix);
    if (rc != 0) {
        amdgpu_ucode_release(&adev->sdma.instance[instance].fw);
        return rc;
    }
    if (!adev->sdma.instance[instance].fw || !adev->sdma.instance[instance].fw->data ||
        adev->sdma.instance[instance].fw->size < sizeof(*hdr)) {
        amdgpu_ucode_release(&adev->sdma.instance[instance].fw);
        return -EINVAL;
    }
    hdr = (const struct common_firmware_header *)adev->sdma.instance[instance].fw->data;
    maj = le16_to_cpu(hdr->header_version_major);
    hdr_sz = le32_to_cpu(hdr->header_size_bytes);

    if (maj == 2u) {
        const struct sdma_firmware_header_v2_0 *s2 =
            (const struct sdma_firmware_header_v2_0 *)adev->sdma.instance[instance].fw->data;
        uint32_t arr_off, ctx_sz, ctl_off, ctl_sz;
        size_t fw_sz = adev->sdma.instance[instance].fw->size;
        if (fw_sz < sizeof(*s2) || hdr_sz < sizeof(*s2) || hdr_sz > fw_sz) {
            amdgpu_ucode_release(&adev->sdma.instance[instance].fw);
            return -EINVAL;
        }
        arr_off = le32_to_cpu(s2->header.ucode_array_offset_bytes);
        ctx_sz  = le32_to_cpu(s2->ctx_ucode_size_bytes);
        ctl_off = le32_to_cpu(s2->ctl_ucode_offset);
        ctl_sz  = le32_to_cpu(s2->ctl_ucode_size_bytes);
        if (ctx_sz == 0u ||
            !fw_span_valid(fw_sz, hdr_sz, arr_off, ctx_sz) ||
            !fw_span_valid(fw_sz, hdr_sz, ctl_off, ctl_sz)) {
            amdgpu_ucode_release(&adev->sdma.instance[instance].fw);
            return -EINVAL;
        }
        adev->sdma.instance[instance].fw_version = le32_to_cpu(s2->header.ucode_version);
        adev->sdma.instance[instance].feature_version = le32_to_cpu(s2->ucode_feature_version);
        adev->firmware.ucode[AMDGPU_UCODE_ID_SDMA_UCODE_TH0].ucode_id = AMDGPU_UCODE_ID_SDMA_UCODE_TH0;
        adev->firmware.ucode[AMDGPU_UCODE_ID_SDMA_UCODE_TH0].fw = adev->sdma.instance[instance].fw;
        if (ctl_sz > 0u) {
            adev->firmware.ucode[AMDGPU_UCODE_ID_SDMA_UCODE_TH1].ucode_id = AMDGPU_UCODE_ID_SDMA_UCODE_TH1;
            adev->firmware.ucode[AMDGPU_UCODE_ID_SDMA_UCODE_TH1].fw = adev->sdma.instance[instance].fw;
        }
        return 0;
    }
    if (maj == 1u) {
        const struct sdma_firmware_header_v1_0 *s1 =
            (const struct sdma_firmware_header_v1_0 *)adev->sdma.instance[instance].fw->data;
        uint32_t arr_off, u_sz;
        size_t fw_sz = adev->sdma.instance[instance].fw->size;
        if (fw_sz < sizeof(*s1) || hdr_sz < sizeof(*s1) || hdr_sz > fw_sz) {
            amdgpu_ucode_release(&adev->sdma.instance[instance].fw);
            return -EINVAL;
        }
        arr_off = le32_to_cpu(s1->header.ucode_array_offset_bytes);
        u_sz = le32_to_cpu(s1->header.ucode_size_bytes);
        if (u_sz == 0u || !fw_span_valid(fw_sz, hdr_sz, arr_off, u_sz)) {
            amdgpu_ucode_release(&adev->sdma.instance[instance].fw);
            return -EINVAL;
        }
        adev->sdma.instance[instance].fw_version = le32_to_cpu(s1->header.ucode_version);
        adev->sdma.instance[instance].feature_version = le32_to_cpu(s1->ucode_feature_version);
        adev->firmware.ucode[AMDGPU_UCODE_ID_SDMA0 + instance].ucode_id =
            (enum AMDGPU_UCODE_ID)(AMDGPU_UCODE_ID_SDMA0 + instance);
        adev->firmware.ucode[AMDGPU_UCODE_ID_SDMA0 + instance].fw = adev->sdma.instance[instance].fw;
        return 0;
    }
    amdgpu_ucode_release(&adev->sdma.instance[instance].fw);
    return -EINVAL;
}

void amdgpu_sdma_destroy_inst_ctx(struct amdgpu_device *adev, bool duplicate)
{
    int i, count;
    if (!adev) {
        return;
    }
    count = duplicate ? 1 : adev->sdma.num_instances;
    if (count < 0 || count > AMDGPU_MAX_SDMA_INSTANCES) {
        count = AMDGPU_MAX_SDMA_INSTANCES;
    }
    for (i = 0; i < count; i++) {
        if (adev->sdma.instance[i].fw) {
            amdgpu_ucode_release(&adev->sdma.instance[i].fw);
        }
    }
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

/* ---- M5 MES 11.0 Promoted Runtime Services (matches Linux v7.3 amdgpu_mes.c) ---- */
static u32 phx_mes_get_hqd_mask(u32 num_pipe, u32 num_hqd_per_pipe, u32 num_reserved_hqd)
{
    u32 total_mask, reserved_mask;
    if (num_pipe == 0u || num_hqd_per_pipe == 0u || num_hqd_per_pipe > 32u) {
        return 0u;
    }
    total_mask = (num_hqd_per_pipe == 32u) ? 0xFFFFFFFFu : ((1u << num_hqd_per_pipe) - 1u);
    u32 per_pipe_res = (num_reserved_hqd + num_pipe - 1u) / num_pipe;
    if (per_pipe_res >= 32u) {
        return 0u;
    }
    reserved_mask = (1u << per_pipe_res) - 1u;
    return total_mask & ~reserved_mask;
}

static bool phx_mes_suspend_resume_all_supported(const struct amdgpu_device *adev)
{
    uint32_t mes_rev = adev->mes.sched_version & AMDGPU_MES_VERSION_MASK;
    return (mes_rev >= 0x63u);
}

int amdgpu_mes_init(struct amdgpu_device *adev)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    u32 total_vmid_mask, reserved_vmid_mask;
    u32 gfx_hqd_mask, compute_hqd_mask;
    int i, r, num_pipes, num_queues = 0;

    if (!a || !adev) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_mes_init", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    /* enforce Vega10+ full-page MES doorbell reservation:
     * 4 KiB-aligned db_start_dw_offset (>= 2048 dwords = 0x2000 B after paging page),
     * strictly past max_assignment, with a full 4 KiB MES page (5 aggregated pairs at
     * db_start + 0..8 step 2) completely inside BAR2 length! */
    if (adev->mes.db_start_dw_offset <= adev->doorbell_index.max_assignment ||
        adev->mes.db_start_dw_offset < 2048u ||
        (adev->mes.db_start_dw_offset & 0x3FFu) != 0u ||
        (((uint64_t)adev->mes.db_start_dw_offset * 4ULL) + 4096ULL) > a->inv.bar2_doorbell_len) {
        return -EINVAL;
    }

    adev->mes.adev = adev;
    spin_lock_init(&adev->mes.queue_id_lock);
    adev->mes.queue_id_lock.owner = a;
    mutex_init(&adev->mes.mutex_hidden);
    for (i = 0; i < AMDGPU_MAX_MES_PIPES; i++) {
        spin_lock_init(&adev->mes.ring_lock[i]);
        adev->mes.ring_lock[i].owner = a;
    }

    gfx_hqd_mask = phx_mes_get_hqd_mask(adev->gfx.me.num_pipe_per_me,
                                        adev->gfx.me.num_queue_per_pipe,
                                        adev->gfx.disable_kq ? 0u : (u32)adev->gfx.num_gfx_rings);
    compute_hqd_mask = phx_mes_get_hqd_mask(adev->gfx.mec.num_pipe_per_mec,
                                            adev->gfx.mec.num_queue_per_pipe,
                                            adev->gfx.disable_kq ? 0u : (u32)adev->gfx.num_compute_rings);

    adev->mes.total_max_queue = 0x3FFu;
    total_vmid_mask = 0xFFFFu;
    reserved_vmid_mask = (1u << adev->vm_manager.first_kfd_vmid) - 1u;
    adev->mes.vmid_mask_mmhub = 0xFF00u;
    adev->mes.vmid_mask_gfxhub = total_vmid_mask & ~reserved_vmid_mask;

    num_pipes = (int)(adev->gfx.me.num_pipe_per_me * adev->gfx.me.num_me);
    for (i = 0; i < AMDGPU_MES_MAX_GFX_PIPES && i < num_pipes; i++) {
        adev->mes.gfx_hqd_mask[i] = gfx_hqd_mask;
    }
    num_pipes = (int)adev->gfx.mec.num_pipe_per_mec;
    for (i = 0; i < AMDGPU_MES_MAX_COMPUTE_PIPES && i < num_pipes; i++) {
        adev->mes.compute_hqd_mask[i] = compute_hqd_mask;
    }
    num_pipes = adev->sdma.num_instances > 0 ? adev->sdma.num_instances : 1;
    for (i = 0; i < AMDGPU_MES_MAX_SDMA_PIPES && i < num_pipes; i++) {
        adev->mes.sdma_hqd_mask[i] = 0xFCu;
    }

    for (i = 0; i < AMDGPU_MAX_MES_PIPES; i++) {
        r = amdgpu_wb_get(adev, &adev->mes.sch_ctx_offs[i]);
        if (r != 0) {
            goto err_out;
        }
        adev->mes.sch_ctx_gpu_addr[i] = adev->wb.gpu_addr + ((u64)adev->mes.sch_ctx_offs[i] * 4ULL);
        adev->mes.sch_ctx_ptr[i] = (uint64_t *)&adev->wb.wb[adev->mes.sch_ctx_offs[i]];

        r = amdgpu_wb_get(adev, &adev->mes.query_status_fence_offs[i]);
        if (r != 0) {
            goto err_out;
        }
        adev->mes.query_status_fence_gpu_addr[i] = adev->wb.gpu_addr + ((u64)adev->mes.query_status_fence_offs[i] * 4ULL);
        adev->mes.query_status_fence_ptr[i] = (uint64_t *)&adev->wb.wb[adev->mes.query_status_fence_offs[i]];
    }

    /* Doorbell bitmap & aggregated doorbells strictly after max_assignment. */
    adev->mes.doorbell_bitmap = (unsigned long *)nagi_phx_alloc_for(
        a, BITS_TO_LONGS(PAGE_SIZE / sizeof(u32)) * sizeof(unsigned long), "amdgpu_mes_init");
    if (!adev->mes.doorbell_bitmap) {
        r = -ENOMEM;
        goto err_out;
    }
    adev->mes.num_mes_dbs = PAGE_SIZE / 8u;
    for (i = 0; i < AMDGPU_MES_PRIORITY_NUM_LEVELS; i++) {
        adev->mes.aggregated_doorbells[i] = adev->mes.db_start_dw_offset + (uint32_t)(i * 2);
        set_bit(i, adev->mes.doorbell_bitmap);
    }

    for (i = 0; i < AMDGPU_MES_MAX_GFX_PIPES; i++) {
        num_queues += (int)hweight32(adev->mes.gfx_hqd_mask[i]);
    }
    for (i = 0; i < AMDGPU_MES_MAX_COMPUTE_PIPES; i++) {
        num_queues += (int)hweight32(adev->mes.compute_hqd_mask[i]);
    }
    for (i = 0; i < AMDGPU_MES_MAX_SDMA_PIPES; i++) {
        num_queues += (int)hweight32(adev->mes.sdma_hqd_mask[i]);
    }
    adev->mes.hung_queue_hqd_info_offset = num_queues;
    adev->mes.hung_queue_db_array_size = num_queues * 2;

    if (adev->mes.hung_queue_db_array_size > 0) {
        for (i = 0; i < AMDGPU_MAX_MES_PIPES; i++) {
            r = amdgpu_bo_create_kernel(adev,
                                        (unsigned long)adev->mes.hung_queue_db_array_size * sizeof(u32),
                                        PAGE_SIZE, AMDGPU_GEM_DOMAIN_GTT,
                                        &adev->mes.hung_queue_db_array_gpu_obj[i],
                                        &adev->mes.hung_queue_db_array_gpu_addr[i],
                                        &adev->mes.hung_queue_db_array_cpu_addr[i]);
            if (r != 0) {
                goto err_out;
            }
        }
        adev->gfx.mec.mes_hung_db_array = (u32 *)nagi_phx_alloc_for(
            a, (size_t)adev->mes.hung_queue_db_array_size * sizeof(u32), "amdgpu_mes_init");
        if (!adev->gfx.mec.mes_hung_db_array) {
            r = -ENOMEM;
            goto err_out;
        }
    }
    return 0;

err_out:
    amdgpu_mes_fini(adev);
    return r;
}

void amdgpu_mes_fini(struct amdgpu_device *adev)
{
    int i;
    if (!adev) {
        return;
    }
    if (adev->gfx.mec.mes_hung_db_array) {
        kfree(adev->gfx.mec.mes_hung_db_array);
        adev->gfx.mec.mes_hung_db_array = NULL;
    }
    if (adev->mes.event_log_gpu_obj) {
        amdgpu_bo_free_kernel(&adev->mes.event_log_gpu_obj,
                              &adev->mes.event_log_gpu_addr,
                              &adev->mes.event_log_cpu_addr);
    }
    for (i = 0; i < AMDGPU_MAX_MES_PIPES; i++) {
        if (adev->mes.hung_queue_db_array_gpu_obj[i]) {
            amdgpu_bo_free_kernel(&adev->mes.hung_queue_db_array_gpu_obj[i],
                                  &adev->mes.hung_queue_db_array_gpu_addr[i],
                                  &adev->mes.hung_queue_db_array_cpu_addr[i]);
        }
        if (adev->mes.sch_ctx_ptr[i]) {
            amdgpu_wb_free(adev, adev->mes.sch_ctx_offs[i]);
            adev->mes.sch_ctx_ptr[i] = NULL;
            adev->mes.sch_ctx_gpu_addr[i] = 0ULL;
        }
        if (adev->mes.query_status_fence_ptr[i]) {
            amdgpu_wb_free(adev, adev->mes.query_status_fence_offs[i]);
            adev->mes.query_status_fence_ptr[i] = NULL;
            adev->mes.query_status_fence_gpu_addr[i] = 0ULL;
        }
    }
    if (adev->mes.doorbell_bitmap) {
        kfree(adev->mes.doorbell_bitmap);
        adev->mes.doorbell_bitmap = NULL;
    }
}

int amdgpu_mes_init_microcode(struct amdgpu_device *adev, int pipe)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    const struct mes_firmware_header_v1_0 *mes_hdr;
    struct amdgpu_firmware_info *info;
    char ucode_prefix[32];
    char fw_name[64];
    uint32_t u_off, u_sz, d_off, d_sz;
    int r;

    if (!a || !adev || pipe < 0 || pipe >= AMDGPU_MAX_MES_PIPES) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_mes_init_microcode", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (adev->mes.fw[pipe]) {
        amdgpu_ucode_release(&adev->mes.fw[pipe]);
    }
    amdgpu_ucode_ip_version_decode(adev, GC_HWIP, ucode_prefix, (int)sizeof(ucode_prefix));
    snprintf(fw_name, sizeof(fw_name), "amdgpu/%s_mes%s.bin", ucode_prefix,
             (pipe == AMDGPU_MES_SCHED_PIPE) ? "_2" : "1");
    r = amdgpu_ucode_request(adev, &adev->mes.fw[pipe], AMDGPU_UCODE_REQUIRED, "%s", fw_name);
    if (r != 0 && pipe == AMDGPU_MES_SCHED_PIPE) {
        r = amdgpu_ucode_request(adev, &adev->mes.fw[pipe], AMDGPU_UCODE_REQUIRED,
                                 "amdgpu/%s_mes.bin", ucode_prefix);
    }
    if (r != 0) {
        amdgpu_ucode_release(&adev->mes.fw[pipe]);
        return r;
    }
    if (!adev->mes.fw[pipe] || !adev->mes.fw[pipe]->data ||
        adev->mes.fw[pipe]->size < sizeof(*mes_hdr)) {
        amdgpu_ucode_release(&adev->mes.fw[pipe]);
        return -EINVAL;
    }
    mes_hdr = (const struct mes_firmware_header_v1_0 *)adev->mes.fw[pipe]->data;
    u_off = le32_to_cpu(mes_hdr->mes_ucode_offset_bytes);
    u_sz  = le32_to_cpu(mes_hdr->mes_ucode_size_bytes);
    d_off = le32_to_cpu(mes_hdr->mes_ucode_data_offset_bytes);
    d_sz  = le32_to_cpu(mes_hdr->mes_ucode_data_size_bytes);
    if (u_sz == 0u || d_sz == 0u ||
        !fw_span_valid(adev->mes.fw[pipe]->size, (uint32_t)sizeof(*mes_hdr), u_off, u_sz) ||
        !fw_span_valid(adev->mes.fw[pipe]->size, (uint32_t)sizeof(*mes_hdr), d_off, d_sz)) {
        amdgpu_ucode_release(&adev->mes.fw[pipe]);
        return -EINVAL;
    }
    adev->mes.uc_start_addr[pipe] =
        (uint64_t)le32_to_cpu(mes_hdr->mes_uc_start_addr_lo) |
        ((uint64_t)le32_to_cpu(mes_hdr->mes_uc_start_addr_hi) << 32);
    adev->mes.data_start_addr[pipe] =
        (uint64_t)le32_to_cpu(mes_hdr->mes_data_start_addr_lo) |
        ((uint64_t)le32_to_cpu(mes_hdr->mes_data_start_addr_hi) << 32);
    if (adev->mes.fw[pipe]->size >= sizeof(union amdgpu_firmware_header) + 25u * 4u) {
        const u32 *ucode_ptr = (const u32 *)(adev->mes.fw[pipe]->data + sizeof(union amdgpu_firmware_header));
        adev->mes.fw_version[pipe] = le32_to_cpu(ucode_ptr[24]) & AMDGPU_MES_VERSION_MASK;
    } else {
        adev->mes.fw_version[pipe] = le32_to_cpu(mes_hdr->header.ucode_version) & AMDGPU_MES_VERSION_MASK;
    }
    if (adev->firmware.load_type == AMDGPU_FW_LOAD_PSP) {
        enum AMDGPU_UCODE_ID u_id = (pipe == AMDGPU_MES_SCHED_PIPE) ? AMDGPU_UCODE_ID_CP_MES : AMDGPU_UCODE_ID_CP_MES1;
        enum AMDGPU_UCODE_ID d_id = (pipe == AMDGPU_MES_SCHED_PIPE) ? AMDGPU_UCODE_ID_CP_MES_DATA : AMDGPU_UCODE_ID_CP_MES1_DATA;
        info = &adev->firmware.ucode[u_id];
        info->ucode_id = u_id;
        info->fw = adev->mes.fw[pipe];
        info = &adev->firmware.ucode[d_id];
        info->ucode_id = d_id;
        info->fw = adev->mes.fw[pipe];
    }
    return 0;
}

int nagi_phx_mes_suspend(struct amdgpu_device *adev, u32 xcc_id)
{
    struct mes_suspend_gang_input input;
    int r;
    if (!adev || !adev->mes.funcs || !adev->mes.funcs->suspend_gang) {
        return -EINVAL;
    }
    /* fail closed with -EOPNOTSUPP when MES fw rev < 0x63 (NEVER 0!). */
    if (!phx_mes_suspend_resume_all_supported(adev)) {
        return -EOPNOTSUPP;
    }
    memset(&input, 0, sizeof(input));
    input.suspend_all_gangs = true;
    input.xcc_id = xcc_id;
    mutex_lock(&adev->mes.mutex_hidden);
    r = adev->mes.funcs->suspend_gang(&adev->mes, &input);
    mutex_unlock(&adev->mes.mutex_hidden);
    return r;
}

int amdgpu_mes_resume(struct amdgpu_device *adev, u32 xcc_id)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    struct mes_resume_gang_input input;
    int r;
    if (!a || !adev || !adev->mes.funcs || !adev->mes.funcs->resume_gang) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_mes_resume", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    /* fail closed with -EOPNOTSUPP when MES fw rev < 0x63 (NEVER 0!). */
    if (!phx_mes_suspend_resume_all_supported(adev)) {
        return -EOPNOTSUPP;
    }
    memset(&input, 0, sizeof(input));
    input.resume_all_gangs = true;
    input.xcc_id = xcc_id;
    mutex_lock(&adev->mes.mutex_hidden);
    r = adev->mes.funcs->resume_gang(&adev->mes, &input);
    mutex_unlock(&adev->mes.mutex_hidden);
    return r;
}

int amdgpu_mes_rs64mem_init(struct amdgpu_mes *mes)
{
    if (mes) {
        mes->use_rs64mem = false;
    }
    /* section 4.1: RS64 local-memory context arrays are not used on Phoenix;
     * returning -EOPNOTSUPP causes mes_v11_0_hw_init to fall back cleanly. */
    return -EOPNOTSUPP;
}

int amdgpu_mes_rs64mem_setup_bitmaps(struct amdgpu_mes *mes)
{
    if (!mes || !mes->use_rs64mem) {
        return 0;
    }
    mes->use_rs64mem = false;
    return 0;
}

/* validate MES scheduler firmware version thresholds (0x47, 0x52, 0x60, 0x63)
 * and fail closed via adev->pdev->mes_fw_ver_err when required legacy-map support (< 0x47) is absent. */
void amdgpu_mes_validate_fw_version(struct amdgpu_device *adev)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    uint32_t rev;
    if (!a || !adev) {
        return;
    }
    rev = adev->mes.sched_version & AMDGPU_MES_VERSION_MASK;
    a->mes_cap_legacy_map = (rev >= 0x47u);
    a->mes_cap_hw_rsrc_1 = (rev >= 0x52u);
    a->mes_cap_remove_after_reset = (rev >= 0x60u);
    a->mes_cap_suspend_resume = (rev >= 0x63u);
    if (adev->enable_mes && rev < 0x47u) {
        if (adev->pdev) {
            adev->pdev->mes_fw_ver_err = -EOPNOTSUPP;
        }
        nagi_phx_log(a, 3u, "amdgpu_mes_validate_fw_version: MES sched fw < 0x47 unsupported");
    } else if (adev->pdev) {
        adev->pdev->mes_fw_ver_err = 0;
    }
}

int nagi_phx_mes_map_legacy_queue(struct amdgpu_device *adev, struct amdgpu_ring *ring, uint32_t xcc_id)
{
    struct mes_map_legacy_queue_input input;
    int r;
    if (!adev || !ring || !ring->funcs || !adev->mes.funcs || !adev->mes.funcs->map_legacy_queue) {
        return -EINVAL;
    }
    if ((adev->mes.sched_version & AMDGPU_MES_VERSION_MASK) < 0x47u) {
        return -EOPNOTSUPP;
    }
    memset(&input, 0, sizeof(input));
    input.xcc_id = xcc_id;
    input.queue_type = (uint32_t)ring->funcs->type;
    input.doorbell_offset = ring->doorbell_index;
    input.pipe_id = ring->pipe;
    input.queue_id = ring->queue;
    input.mqd_addr = ring->mqd_obj ? amdgpu_bo_gpu_offset(ring->mqd_obj) : ring->mqd_gpu_addr;
    input.wptr_addr = ring->wptr_gpu_addr;
    mutex_lock(&adev->mes.mutex_hidden);
    r = adev->mes.funcs->map_legacy_queue(&adev->mes, &input);
    mutex_unlock(&adev->mes.mutex_hidden);
    return r;
}

int amdgpu_mes_unmap_legacy_queue(struct amdgpu_device *adev, struct amdgpu_ring *ring,
                                  enum amdgpu_unmap_queues_action action,
                                  u64 gpu_addr, u64 seq, uint32_t xcc_id)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    struct mes_unmap_legacy_queue_input input;
    int r;
    if (!a || !adev || !ring || !ring->funcs || !adev->mes.funcs || !adev->mes.funcs->unmap_legacy_queue) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_mes_unmap_legacy_queue", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    memset(&input, 0, sizeof(input));
    input.xcc_id = xcc_id;
    input.action = action;
    input.queue_type = (uint32_t)ring->funcs->type;
    input.doorbell_offset = ring->doorbell_index;
    input.pipe_id = ring->pipe;
    input.queue_id = ring->queue;
    input.trail_fence_addr = gpu_addr;
    input.trail_fence_data = seq;
    mutex_lock(&adev->mes.mutex_hidden);
    r = adev->mes.funcs->unmap_legacy_queue(&adev->mes, &input);
    mutex_unlock(&adev->mes.mutex_hidden);
    return r;
}

int amdgpu_mes_reset_legacy_queue(struct amdgpu_device *adev, struct amdgpu_ring *ring,
                                  unsigned int vmid, bool use_mmio, uint32_t xcc_id)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    struct mes_reset_queue_input input;
    int r;
    if (!a || !adev || !ring || !ring->funcs || !adev->mes.funcs || !adev->mes.funcs->reset_hw_queue) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_mes_reset_legacy_queue", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    memset(&input, 0, sizeof(input));
    input.xcc_id = xcc_id;
    input.queue_type = (uint32_t)ring->funcs->type;
    input.doorbell_offset = ring->doorbell_index;
    input.me_id = ring->me;
    input.pipe_id = ring->pipe;
    input.queue_id = ring->queue;
    input.mqd_addr = ring->mqd_obj ? amdgpu_bo_gpu_offset(ring->mqd_obj) : ring->mqd_gpu_addr;
    input.wptr_addr = ring->wptr_gpu_addr;
    input.vmid = vmid;
    input.use_mmio = use_mmio;
    input.is_kq = true;
    if (ring->funcs->type == AMDGPU_RING_TYPE_GFX) {
        input.legacy_gfx = true;
    }
    mutex_lock(&adev->mes.mutex_hidden);
    r = adev->mes.funcs->reset_hw_queue(&adev->mes, &input);
    mutex_unlock(&adev->mes.mutex_hidden);
    return r;
}

int nagi_phx_mes_detect_and_reset_hung_queues(struct amdgpu_device *adev,
                                              int queue_type,
                                              bool detect_only,
                                              unsigned int *hung_db_num,
                                              u32 *hung_db_array,
                                              uint32_t xcc_id)
{
    struct mes_detect_and_reset_queue_input input;
    u32 *db_array;
    int hqd_info_offset, r, i;

    if (!adev || !hung_db_num || !hung_db_array || !adev->mes.funcs ||
        !adev->mes.funcs->detect_and_reset_hung_queues || xcc_id >= AMDGPU_MAX_MES_INST_PIPES) {
        return -EINVAL;
    }
    db_array = (u32 *)adev->mes.hung_queue_db_array_cpu_addr[xcc_id];
    if (!db_array || adev->mes.hung_queue_db_array_size <= 0) {
        return -EINVAL;
    }
    hqd_info_offset = adev->mes.hung_queue_hqd_info_offset;
    memset(db_array, 0xFF, (size_t)adev->mes.hung_queue_db_array_size * sizeof(u32));
    memset(&input, 0, sizeof(input));
    input.queue_type = (u32)queue_type;
    input.detect_only = detect_only;
    input.xcc_id = xcc_id;
    r = adev->mes.funcs->detect_and_reset_hung_queues(&adev->mes, &input);
    *hung_db_num = 0u;
    for (i = 0; i < hqd_info_offset; i++) {
        if (db_array[i] != AMDGPU_MES_INVALID_DB_OFFSET) {
            hung_db_array[*hung_db_num] = db_array[i];
            (*hung_db_num)++;
        }
    }
    for (i = hqd_info_offset; i < hqd_info_offset + (int)(*hung_db_num) && i < adev->mes.hung_queue_db_array_size; i++) {
        hung_db_array[i] = db_array[i];
    }
    return r;
}

int nagi_phx_mes_reg_write_reg_wait(struct amdgpu_device *adev,
                                    uint32_t reg0, uint32_t reg1,
                                    uint32_t ref, uint32_t mask,
                                    uint32_t xcc_id)
{
    struct mes_misc_op_input op_input;
    int r;
    if (!adev || !adev->mes.funcs || !adev->mes.funcs->misc_op) {
        return -EINVAL;
    }
    memset(&op_input, 0, sizeof(op_input));
    op_input.xcc_id = xcc_id;
    op_input.op = MES_MISC_OP_WRM_REG_WR_WAIT;
    op_input.wrm_reg.reg0 = reg0;
    op_input.wrm_reg.reg1 = reg1;
    op_input.wrm_reg.ref = ref;
    op_input.wrm_reg.mask = mask;
    mutex_lock(&adev->mes.mutex_hidden);
    r = adev->mes.funcs->misc_op(&adev->mes, &op_input);
    mutex_unlock(&adev->mes.mutex_hidden);
    return r;
}

int amdgpu_mes_update_enforce_isolation(struct amdgpu_device *adev)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    struct mes_misc_op_input op_input;
    int r = 0;
    if (!a || !adev) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_mes_update_enforce_isolation", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (!adev->enable_mes || !adev->gfx.enable_cleaner_shader) {
        return 0;
    }
    if (!adev->mes.funcs || !adev->mes.funcs->misc_op) {
        return 0;
    }
    memset(&op_input, 0, sizeof(op_input));
    op_input.op = MES_MISC_OP_CHANGE_CONFIG;
    op_input.change_config.option.limit_single_process =
        (adev->enforce_isolation[0] == AMDGPU_ENFORCE_ISOLATION_ENABLE) ? 1u : 0u;
    mutex_lock(&adev->mes.mutex_hidden);
    r = adev->mes.funcs->misc_op(&adev->mes, &op_input);
    mutex_unlock(&adev->mes.mutex_hidden);
    return r;
}

int nagi_phx_queue_reset_legacy(NagiPhxAdapter *adapter,
                                uint32_t queue_type,
                                uint32_t vmid)
{
    int rc;
    int gfxoff_rc;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC || vmid > 7u ||
        (queue_type != NAGI_PHX_QUEUE_GFX &&
         queue_type != NAGI_PHX_QUEUE_COMPUTE &&
         queue_type != NAGI_PHX_QUEUE_SDMA &&
         queue_type != NAGI_PHX_QUEUE_VCN)) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_require_irql(adapter, "nagi_phx_queue_reset_legacy", NAGI_PHX_IRQL_PASSIVE);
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
    if (queue_type == NAGI_PHX_QUEUE_VCN) {
#if defined(NAGI_PHX_RELEASE_NO_VCN)
        nagi_phx_scope_leave(adapter);
        return NAGI_PHX_ERR_NOTSUPP;
#else
        struct amdgpu_vcn_inst *vinst = &adapter->adev.vcn.inst[0];
        struct amdgpu_ring *vring = &vinst->ring_enc[0];

        if (!adapter->started || !adapter->vcn_hw_started ||
            !vring->ring || !vring->funcs || !vring->funcs->reset) {
            nagi_phx_scope_leave(adapter);
            return NAGI_PHX_ERR_NOT_READY;
        }
        nagi_phx_mutex_lock_for(adapter, &adapter->queue_submit_mutex[NAGI_PHX_QUEUE_VCN]);
        if (!adapter->started || !adapter->vcn_hw_started || nagi_phx_hw_access_lost(adapter)) {
            nagi_phx_mutex_unlock_for(adapter, &adapter->queue_submit_mutex[NAGI_PHX_QUEUE_VCN]);
            nagi_phx_scope_leave(adapter);
            return NAGI_PHX_ERR_NOT_READY;
        }
        rc = nagi_phx_vcn_pin_locked(adapter, vring, NULL);
        if (rc != NAGI_PHX_OK) {
            nagi_phx_mutex_unlock_for(adapter, &adapter->queue_submit_mutex[NAGI_PHX_QUEUE_VCN]);
            nagi_phx_scope_leave(adapter);
            return rc;
        }

        rc = vring->funcs->reset(vring, vmid, NULL);
        if (rc == 0) {
            nagi_phx_vcn_rebase(adapter, vring);
            /* Reset discarded the old submissions. Only the power policy may
             * ignore their missing writeback. WDDM must still see the gap. */
            __atomic_store_n(&adapter->vcn_reset_idle, true, __ATOMIC_RELEASE);
        } else if (!adapter->vcn_powered_up) {
            vinst->cur_state = AMD_PG_STATE_GATE;
        }
        if (rc == 0 || adapter->vcn_powered_up) {
            amdgpu_vcn_ring_end_use(vring);
        } else if (atomic_read(&vinst->total_submission_cnt) > 0) {
            atomic_dec(&vinst->total_submission_cnt);
        }
        nagi_phx_mutex_unlock_for(adapter, &adapter->queue_submit_mutex[NAGI_PHX_QUEUE_VCN]);
        nagi_phx_scope_leave(adapter);
        return rc;
#endif
    }
    /* Runtime autonomous GFXOFF safety: wake/pin GC (refcount 0->1 -> DisallowGfxOff)
     * before MES/KCQ/SDMA queue reset touches MES rings, HQD MMIO, or test_ring scratch. */
    gfxoff_rc = phx_gfx_off_ctrl_impl(adapter, false);
    if (gfxoff_rc != NAGI_PHX_OK) {
        nagi_phx_scope_leave(adapter);
        return gfxoff_rc;
    }
    if (queue_type == NAGI_PHX_QUEUE_GFX) {
        /* KGQ reset: MES MESAPI__RESET (use_mmio = false). */
        rc = amdgpu_gfx_mes_reset_queue(&adapter->adev.gfx.gfx_ring[0], vmid, NULL, false);
    } else if (queue_type == NAGI_PHX_QUEUE_COMPUTE) {
        /* KCQ reset: MMIO + MES suspend/resume (use_mmio_for_reset = true). */
        rc = amdgpu_gfx_reset_mes_compute(&adapter->adev, &adapter->adev.gfx.compute_ring[0],
                                          NULL, NULL, NULL, NULL);
    } else {
        rc = amdgpu_mes_reset_legacy_queue(&adapter->adev, &adapter->adev.sdma.instance[0].ring,
                                           vmid, false, 0u);
    }
    if (!nagi_phx_hw_access_lost(adapter)) {
        (void)phx_gfx_off_ctrl_impl(adapter, true);
    }
    nagi_phx_scope_leave(adapter);
    return rc;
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

/* ---- Public Graphics Core Power, FW Features & GFXOFF Boundary API ---- */
/* DIRQL-safe CP firmware feature version readback (zero GC MMIO, zero thread-scope). */
int nagi_phx_gfx_get_fw_features(const NagiPhxAdapter *adapter,
                                 uint32_t *out_pfp_feat,
                                 uint32_t *out_me_feat,
                                 uint32_t *out_mec_feat)
{
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    if (out_pfp_feat) {
        *out_pfp_feat = __atomic_load_n(&adapter->adev.gfx.pfp_feature_version, __ATOMIC_ACQUIRE);
    }
    if (out_me_feat) {
        *out_me_feat = __atomic_load_n(&adapter->adev.gfx.me_feature_version, __ATOMIC_ACQUIRE);
    }
    if (out_mec_feat) {
        *out_mec_feat = __atomic_load_n(&adapter->adev.gfx.mec_feature_version, __ATOMIC_ACQUIRE);
    }
    return NAGI_PHX_OK;
}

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

/* Public PASSIVE-level M4 microcode loader/validator exercising promoted SDMA/RLC/CP parsers.
 * Releases every firmware loaded during this call if any subsequent file fails validation (0 leaks). */
int nagi_phx_fw_init_m4_microcode(NagiPhxAdapter *adapter,
                                  bool load_sdma,
                                  bool load_rlc,
                                  bool load_cp)
{
    bool loaded_sdma = false, loaded_rlc = false;
    bool loaded_pfp = false, loaded_me = false, loaded_mec = false;
    int rc = NAGI_PHX_OK;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_require_irql(adapter, "nagi_phx_fw_init_m4_microcode", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    nagi_phx_clear_trap_state(adapter);

    if (load_sdma) {
        rc = amdgpu_sdma_init_microcode(&adapter->adev, 0u, true);
        if (rc != 0) {
            goto err_cleanup;
        }
        loaded_sdma = true;
    }
    if (load_rlc) {
        if (adapter->adev.gfx.rlc_fw) {
            amdgpu_ucode_release(&adapter->adev.gfx.rlc_fw);
        }
        rc = amdgpu_gfx_rlc_init_microcode(&adapter->adev, 0u, 0u);
        if (rc != 0) {
            goto err_cleanup;
        }
        loaded_rlc = true;
    }
    if (load_cp) {
        if (adapter->adev.gfx.pfp_fw) {
            amdgpu_ucode_release(&adapter->adev.gfx.pfp_fw);
        }
        if (adapter->adev.gfx.me_fw) {
            amdgpu_ucode_release(&adapter->adev.gfx.me_fw);
        }
        if (adapter->adev.gfx.mec_fw) {
            amdgpu_ucode_release(&adapter->adev.gfx.mec_fw);
        }
        amdgpu_gfx_cp_init_microcode(&adapter->adev, AMDGPU_UCODE_ID_CP_RS64_PFP);
        if (__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            rc = nagi_phx_first_or_last_error(adapter);
            goto err_cleanup;
        }
        loaded_pfp = true;
        amdgpu_gfx_cp_init_microcode(&adapter->adev, AMDGPU_UCODE_ID_CP_RS64_ME);
        if (__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            rc = nagi_phx_first_or_last_error(adapter);
            goto err_cleanup;
        }
        loaded_me = true;
        amdgpu_gfx_cp_init_microcode(&adapter->adev, AMDGPU_UCODE_ID_CP_RS64_MEC);
        if (__atomic_load_n(&adapter->trapped, __ATOMIC_ACQUIRE)) {
            rc = nagi_phx_first_or_last_error(adapter);
            goto err_cleanup;
        }
        loaded_mec = true;
    }
    goto out;

err_cleanup:
    if (loaded_mec && adapter->adev.gfx.mec_fw) {
        amdgpu_ucode_release(&adapter->adev.gfx.mec_fw);
    }
    if (loaded_me && adapter->adev.gfx.me_fw) {
        amdgpu_ucode_release(&adapter->adev.gfx.me_fw);
    }
    if (loaded_pfp && adapter->adev.gfx.pfp_fw) {
        amdgpu_ucode_release(&adapter->adev.gfx.pfp_fw);
    }
    if (loaded_rlc && adapter->adev.gfx.rlc_fw) {
        amdgpu_ucode_release(&adapter->adev.gfx.rlc_fw);
    }
    if (loaded_sdma && adapter->adev.sdma.instance[0].fw) {
        amdgpu_ucode_release(&adapter->adev.sdma.instance[0].fw);
    }
out:
    nagi_phx_scope_leave(adapter);
    return rc;
}
