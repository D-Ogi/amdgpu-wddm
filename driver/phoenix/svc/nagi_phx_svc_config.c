/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Bucket E: Read-Only Configuration Constants and VFCT/NBIO Read-Only Hooks
 * (15 symbols, owner: Inventory, ADR 0022).
 *
 * All module-parameter globals are immutable after start (zero cross-adapter mutation).
 */
#include "nagi_phx_internal.h"

/* Immutable module parameter constants (Linux amdgpu.h declares non-const externs; never written after init).
 * Keep PP_GFXOFF_MASK (0x8000u) enabled so RLC_PG_CNTL preserves SMU GFXOFF handshake for runtime autonomous GFXOFF;
 * nagi_phx_order_start holds SMU_MSG_DisallowGfxOff throughout boot until KMD explicitly enables runtime GFXOFF. */
int amdgpu_agp = 0;
int amdgpu_async_gfx_ring = 1;
int amdgpu_dpm = 1;
int amdgpu_emu_mode = 0;
uint amdgpu_pp_feature_mask = 0xfff7bfffu;
int amdgpu_reset_method = -1;
int amdgpu_smu_pptable_id = 0;
int amdgpu_user_queue = 0;
int amdgpu_vm_fault_stop = 0;
int amdgpu_mes_log_enable = 0;
#if !defined(NAGI_PHX_RELEASE_NO_VCN)
int amdgpu_vcnfw_log = 0;
#endif

bool amdgpu_device_has_dc_support(struct amdgpu_device *adev)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    return a ? a->inv.has_dc_support : false;
}

int amdgpu_atombios_get_data_table(struct amdgpu_device *adev,
                                   uint32_t table,
                                   uint16_t *size,
                                   uint8_t *frev,
                                   uint8_t *crev,
                                   uint8_t **addr)
{
    (void)adev;
    (void)table;
    if (size) {
        *size = 0u;
    }
    if (frev) {
        *frev = 0u;
    }
    if (crev) {
        *crev = 0u;
    }
    if (addr) {
        *addr = NULL;
    }
    return -ENOENT;
}

bool amdgpu_soc15_read_bios_from_rom(struct amdgpu_device *adev, u8 *bios, u32 length_bytes)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    size_t got = 0u;
    if (!a || !bios || length_bytes == 0u) {
        return false;
    }
    if (nagi_phx_require_irql(a, "amdgpu_soc15_read_bios_from_rom", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return false;
    }
    if (!a->ops.read_vfct) {
        return false;
    }
    return (a->ops.read_vfct(a->ops.ctx, bios, length_bytes, &got) == NAGI_PHX_OK && got > 0u);
}

void amdgpu_nbio_program_aspm(struct amdgpu_device *adev)
{
    (void)nagi_phx_record_trap(nagi_phx_from_adev(adev), "amdgpu_nbio_program_aspm", NAGI_PHX_ERR_NOTSUPP);
}

u64 amdgpu_nbio_get_pcie_replay_count(struct amdgpu_device *adev)
{
    (void)adev;
    return 0ULL;
}
