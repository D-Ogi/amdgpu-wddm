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
