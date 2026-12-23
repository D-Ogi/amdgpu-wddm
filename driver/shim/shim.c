/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: MIT AND PolyForm-Noncommercial-1.0.0 */
/*
 * The few shim entry points that cannot be macros. Everything here is backend-independent: the
 * register traffic itself goes to bc250_shim_rreg / bc250_shim_wreg, which a backend provides
 * (driver/shim/test/backend_trace.c on the host, driver/kmd later).
 */
#include "amdgpu.h"

/* SR-IOV. Bare-metal PCI functions have no virtual function. These stay real functions rather than
 * constants so that `if (amdgpu_sriov_vf(adev))` early-outs inside the imported files keep their
 * shape without triggering MSVC C4127. */
bool amdgpu_sriov_vf(struct amdgpu_device *adev)
{
	(void)adev;
	return false;
}

bool amdgpu_sriov_runtime(struct amdgpu_device *adev)
{
	(void)adev;
	return false;
}

bool amdgpu_sriov_fullaccess(struct amdgpu_device *adev)
{
	(void)adev;
	return false;
}

/* Bare-metal RLC register access table wired into adev->gfx.rlc.reg_funcs for Linux v7.3
 * soc15_common.h register macros (non-paged, safe at all IRQLs). */
static u32 bc250_rlc_rreg32(struct amdgpu_device *adev, u32 reg, u32 acc_flags,
			    u32 hwip, u32 xcc_id)
{
	(void)acc_flags; (void)hwip; (void)xcc_id;
	return RREG32(reg);
}

static void bc250_rlc_wreg32(struct amdgpu_device *adev, u32 reg, u32 val,
			     u32 acc_flags, u32 hwip, u32 xcc_id)
{
	(void)acc_flags; (void)hwip; (void)xcc_id;
	WREG32(reg, val);
}

static const struct amdgpu_rlc_reg_funcs bc250_rlc_reg_funcs = {
	.rreg32 = bc250_rlc_rreg32,
	.wreg32 = bc250_rlc_wreg32,
};

void amdgpu_early_init_rlc_reg_funcs(struct amdgpu_device *adev)
{
	if (adev != NULL)
		adev->gfx.rlc.reg_funcs = &bc250_rlc_reg_funcs;
}

/*
 * amdgpu_gmc_vram_mc2pa - copied from amdgpu_gmc.c (MIT), unchanged:
 *
 *	return mc_addr - adev->gmc.vram_start + adev->vm_manager.vram_base_offset;
 */
u64 amdgpu_gmc_vram_mc2pa(struct amdgpu_device *adev, u64 mc_addr)
{
	return mc_addr - adev->gmc.vram_start + adev->vm_manager.vram_base_offset;
}

/*
 * amdgpu_gmc_pd_addr - MC address of the page directory root, with its flags.
 *
 * Upstream this walks TTM: amdgpu_gmc_pd_addr() -> amdgpu_gmc_get_pde_for_bo() ->
 * amdgpu_bo_gpu_offset() + amdgpu_ttm_tt_pde_flags() + adev->gmc.gmc_funcs->get_vm_pde().
 *
 * Deviation from Linux (ADR 0002): the shim has no TTM and no memory manager, so the three steps
 * are collapsed into what they come out as on GMC v10 with a VRAM-resident, non-system page
 * directory, which is the only case a GART table hits:
 *
 *   amdgpu_ttm_tt_pde_flags()  -> AMDGPU_PTE_VALID (the buffer is in VRAM and resident)
 *   gmc_v10_0_get_vm_pde()     -> *addr = adev->vm_manager.vram_base_offset
 *                                        + *addr - adev->gmc.vram_start
 *   amdgpu_gmc_pd_addr()       -> pd_addr | flags
 *
 * which is exactly amdgpu_gmc_vram_mc2pa() of the buffer's MC address, plus the valid bit.
 * The caller fills bo->gpu_addr with the MC address the allocator gave the GART table.
 */
u64 amdgpu_gmc_pd_addr(struct amdgpu_bo *bo)
{
	u64 pd_addr = amdgpu_gmc_vram_mc2pa(bo->adev, bo->gpu_addr);

	return pd_addr | AMDGPU_PTE_VALID;
}
