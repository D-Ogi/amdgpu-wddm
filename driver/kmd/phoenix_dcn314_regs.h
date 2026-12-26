/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/kmd/phoenix_dcn314_regs.h - pure-C, WDK-free DCN 3.1.4 & MP1 13.0.4/5
 * register offsets, bitfields, IP-discovery segment extractors, and decoders
 * for the M6a Phoenix internal eDP bring-up.
 *
 * Every offset, BASE_IDX, shift, and mask is verified directly against
 * Linux v7.3 (c03c1a14507dfaf8b856c2608f9ac216021fc222):
 *   - drivers/gpu/drm/amd/include/asic_reg/dcn/dcn_3_1_4_offset.h
 *   - drivers/gpu/drm/amd/include/asic_reg/dcn/dcn_3_1_4_sh_mask.h
 *   - drivers/gpu/drm/amd/include/asic_reg/mp/mp_13_0_5_offset.h
 *   - drivers/gpu/drm/amd/display/dc/clk_mgr/dcn314/dcn314_smu.c
 *   - drivers/gpu/drm/amd/display/dc/opp/dcn20/dcn20_opp.c
 *   - drivers/gpu/drm/amd/display/dc/inc/hw/hw_shared.h
 *   - drivers/gpu/drm/amd/display/dc/optc/dcn10/dcn10_optc.c
 *   - drivers/gpu/drm/amd/display/dc/hubp/dcn30/dcn30_hubp.c
 *
 * Pure C89/MSVC/clang-cl compatible, zero WDK headers, zero CRT calls so the
 * exact same logic runs in WDK /kernel and host unit tests.
 */
#ifndef BC250_PHOENIX_DCN314_REGS_H
#define BC250_PHOENIX_DCN314_REGS_H

#include "phoenix_dcn314_scanout.h"

#if defined(__cplusplus)
extern "C" {
#endif

/* ---- Reference Segment Bases (IP Discovery provides runtime bases) -------- */
#define BC250_PHX_DCN314_DMU_SEG1_DEFAULT                  0x000000C0u
#define BC250_PHX_DCN314_DMU_SEG2_DEFAULT                  0x000034C0u
#define BC250_PHX_DCN314_MP1_SEG0_DEFAULT                  0x00016000u

#define BC250_PHX_DCN314_HUBP_COUNT                        4u
#define BC250_PHX_DCN314_HUBP_STRIDE                       0x00DCu
#define BC250_PHX_DCN314_OTG_COUNT                         4u
#define BC250_PHX_DCN314_OTG_STRIDE                        0x0080u

/* ---- DCHUBBUB / VM (DMU BASE_IDX = 2) ------------------------------------- */
#define BC250_PHX_DCN314_VM_FB_LOCATION_BASE               0x0475u
#define BC250_PHX_DCN314_VM_FB_LOCATION_BASE_MASK          0x00FFFFFFu

#define BC250_PHX_DCN314_VM_FB_LOCATION_TOP                0x0476u
#define BC250_PHX_DCN314_VM_FB_LOCATION_TOP_MASK           0x00FFFFFFu

#define BC250_PHX_DCN314_VM_FB_OFFSET                      0x0477u
#define BC250_PHX_DCN314_VM_FB_OFFSET_MASK                 0x00FFFFFFu

#define BC250_PHX_DCN314_DCHUBBUB_ARB_HOSTVM_CNTL          0x0521u
#define BC250_PHX_DCN314_DCHUBBUB_GLOBAL_TIMER_CNTL        0x0524u
#define BC250_PHX_DCN314_GLOBAL_TIMER_REFDIV_MASK          0x0000000Fu
#define BC250_PHX_DCN314_GLOBAL_TIMER_ENABLE_MASK          0x00001000u
#define BC250_PHX_DCN314_DCHUBBUB_CTRL_STATUS              0x0537u
#define BC250_PHX_DCN314_DCHUBBUB_ARB_CTRL_STATUS          0x0537u

/* Scanout diagnostics. The fields below use DMU segment 2. */
#define BC250_PHX_DCN314_DCHUBBUB_ARB_DRAM_STATE_CNTL      0x04FCu
#define BC250_PHX_DCN314_DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_A 0x0503u
#define BC250_PHX_DCN314_DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_B 0x050Cu
#define BC250_PHX_DCN314_DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_C 0x0515u
#define BC250_PHX_DCN314_DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_D 0x051Eu
#define BC250_PHX_DCN314_DCHUBBUB_DET0_CTRL                0x04BBu
#define BC250_PHX_DCN314_DCHUBBUB_DET1_CTRL                0x04BCu
#define BC250_PHX_DCN314_DCHUBBUB_DET2_CTRL                0x04BDu
#define BC250_PHX_DCN314_DCHUBBUB_DET3_CTRL                0x04BEu
#define BC250_PHX_DCN314_DCHUBBUB_COMPBUF_CTRL             0x04BAu
#define BC250_PHX_DCN314_DCFCLK_CNTL                       0x0533u

/* ---- HUBP0..3 / HUBPREQ0..3 / CURSOR0_0..3 (DMU BASE_IDX = 2, stride 0xDC) */
/* Offsets already in phoenix_dcn314_scanout.h are complemented here. */
#define BC250_PHX_DCN314_HUBP0_DCSURF_SURFACE_CONFIG       0x05E5u
#define BC250_PHX_DCN314_SURFACE_CONFIG_ROTATION_SHIFT     8u
#define BC250_PHX_DCN314_SURFACE_CONFIG_ROTATION_MASK      0x00000300u
#define BC250_PHX_DCN314_SURFACE_CONFIG_H_MIRROR_EN_MASK   0x00000400u
#define BC250_PHX_DCN314_SURFACE_CONFIG_ALPHA_PLANE_MASK   0x00000800u
#define BC250_PHX_DCN314_PIXEL_FMT_ARGB8888                8u
#define BC250_PHX_DCN314_PIXEL_FMT_ARGB2101010             10u

#define BC250_PHX_DCN314_HUBP0_DCSURF_ADDR_CONFIG          0x05E6u
#define BC250_PHX_DCN314_ADDR_CONFIG_NUM_PIPES_MASK        0x00000007u
#define BC250_PHX_DCN314_ADDR_CONFIG_PIPE_INTERLEAVE_MASK  0x000000C0u
#define BC250_PHX_DCN314_ADDR_CONFIG_MAX_COMP_FRAGS_MASK   0x00003000u
#define BC250_PHX_DCN314_ADDR_CONFIG_NUM_PKRS_SHIFT        16u
#define BC250_PHX_DCN314_ADDR_CONFIG_NUM_PKRS_MASK         0x00070000u

#define BC250_PHX_DCN314_HUBP0_DCSURF_TILING_CONFIG        0x05E7u
#define BC250_PHX_DCN314_TILING_CONFIG_SW_MODE_MASK        0x0000001Fu
#define BC250_PHX_DCN314_TILING_CONFIG_DIM_TYPE_MASK       0x00000180u
#define BC250_PHX_DCN314_TILING_CONFIG_META_LINEAR_MASK    0x00000200u
#define BC250_PHX_DCN314_TILING_CONFIG_PIPE_ALIGNED_MASK   0x00000800u

#define BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_START          0x05E9u
#define BC250_PHX_DCN314_VIEWPORT_X_START_SHIFT            0u
#define BC250_PHX_DCN314_VIEWPORT_X_START_MASK             0x00003FFFu
#define BC250_PHX_DCN314_VIEWPORT_Y_START_SHIFT            16u
#define BC250_PHX_DCN314_VIEWPORT_Y_START_MASK             0x3FFF0000u

#define BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_DIMENSION      0x05EAu
#define BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_START_C        0x05EBu
#define BC250_PHX_DCN314_HUBP0_PRI_VIEWPORT_DIMENSION_C    0x05ECu
#define BC250_PHX_DCN314_HUBP0_SEC_VIEWPORT_START          0x05EDu
#define BC250_PHX_DCN314_HUBP0_SEC_VIEWPORT_DIMENSION      0x05EEu
#define BC250_PHX_DCN314_HUBP0_SEC_VIEWPORT_START_C        0x05EFu
#define BC250_PHX_DCN314_HUBP0_SEC_VIEWPORT_DIMENSION_C    0x05F0u

#define BC250_PHX_DCN314_HUBP0_DCHUBP_REQ_SIZE_CONFIG      0x05F1u
#define BC250_PHX_DCN314_HUBP0_DCHUBP_REQ_SIZE_CONFIG_C    0x05F2u
#define BC250_PHX_DCN314_REQ_SWATH_HEIGHT_SHIFT            0u
#define BC250_PHX_DCN314_REQ_SWATH_HEIGHT_MASK             0x00000007u
#define BC250_PHX_DCN314_REQ_PTE_ROW_HEIGHT_LIN_SHIFT      4u
#define BC250_PHX_DCN314_REQ_PTE_ROW_HEIGHT_LIN_MASK       0x00000070u
#define BC250_PHX_DCN314_REQ_CHUNK_SIZE_SHIFT              8u
#define BC250_PHX_DCN314_REQ_CHUNK_SIZE_MASK               0x00000700u
#define BC250_PHX_DCN314_REQ_MIN_CHUNK_SIZE_SHIFT          11u
#define BC250_PHX_DCN314_REQ_MIN_CHUNK_SIZE_MASK           0x00001800u
#define BC250_PHX_DCN314_REQ_META_CHUNK_SIZE_SHIFT         16u
#define BC250_PHX_DCN314_REQ_META_CHUNK_SIZE_MASK          0x00030000u
#define BC250_PHX_DCN314_REQ_MIN_META_CHUNK_SIZE_SHIFT     18u
#define BC250_PHX_DCN314_REQ_MIN_META_CHUNK_SIZE_MASK      0x000C0000u
#define BC250_PHX_DCN314_REQ_DPTE_GROUP_SIZE_SHIFT         20u
#define BC250_PHX_DCN314_REQ_DPTE_GROUP_SIZE_MASK          0x00700000u
#define BC250_PHX_DCN314_REQ_VM_GROUP_SIZE_SHIFT           24u
#define BC250_PHX_DCN314_REQ_VM_GROUP_SIZE_MASK            0x07000000u

#define BC250_PHX_DCN314_DCHUBP_CNTL_SOFT_RESET            0x00000004u
#define BC250_PHX_DCN314_DCHUBP_CNTL_VTG_SEL_SHIFT         4u
#define BC250_PHX_DCN314_DCHUBP_CNTL_VTG_SEL_MASK          0x000000F0u
#define BC250_PHX_DCN314_DCHUBP_CNTL_VREADY_AFTER_VSYNC    0x00000100u
#define BC250_PHX_DCN314_DCHUBP_CNTL_UNBOUNDED_REQ_MODE    0x00000400u
#define BC250_PHX_DCN314_DCHUBP_CNTL_SEG_ALLOC_ERR_STATUS  0x00000800u
#define BC250_PHX_DCN314_DCHUBP_CNTL_TTU_DISABLE           0x00001000u
#define BC250_PHX_DCN314_DCHUBP_CNTL_UNDERFLOW_STATUS_MASK 0x70000000u
#define BC250_PHX_DCN314_DCHUBP_CNTL_UNDERFLOW_CLEAR_MASK  0x80000000u

#define BC250_PHX_DCN314_HUBP0_HUBPREQ_DEBUG_DB            0x05F6u
#define BC250_PHX_DCN314_HUBPREQ_DEBUG_DB_DISABLE_DV       0x00000100u

#define BC250_PHX_DCN314_SURFACE_PITCH_META_SHIFT          16u
#define BC250_PHX_DCN314_SURFACE_PITCH_META_MASK           0x3FFF0000u

#define BC250_PHX_DCN314_HUBPREQ0_VMID_SETTINGS_0          0x0609u
#define BC250_PHX_DCN314_VMID_SETTINGS_0_VMID_SHIFT        0u
#define BC250_PHX_DCN314_VMID_SETTINGS_0_VMID_MASK         0x0000000Fu

#define BC250_PHX_DCN314_PRI_ADDR_HIGH_MASK                0x0000FFFFu

#define BC250_PHX_DCN314_SURFACE_CONTROL_PRIMARY_TMZ       0x00000001u
#define BC250_PHX_DCN314_SURFACE_CONTROL_PRIMARY_DCC_EN    0x00000002u
#define BC250_PHX_DCN314_SURFACE_CONTROL_PRI_DCC_IND_BLK   0x0000000Cu
#define BC250_PHX_DCN314_SURFACE_CONTROL_PRIMARY_TMZ_C     0x00000010u
#define BC250_PHX_DCN314_SURFACE_CONTROL_PRI_DCC_IND_BLK_C 0x00000060u
#define BC250_PHX_DCN314_SURFACE_CONTROL_SECONDARY_TMZ     0x00000100u
#define BC250_PHX_DCN314_SURFACE_CONTROL_SECONDARY_DCC_EN  0x00000200u
#define BC250_PHX_DCN314_SURFACE_CONTROL_SEC_DCC_IND_BLK   0x00000C00u
#define BC250_PHX_DCN314_SURFACE_CONTROL_SEC_DCC_IND_BLK_C 0x00006000u
#define BC250_PHX_DCN314_SURFACE_CONTROL_PRIMARY_META_TMZ  0x00010000u
#define BC250_PHX_DCN314_SURFACE_CONTROL_PRI_META_TMZ_C    0x00020000u

#define BC250_PHX_DCN314_FLIP_CONTROL_UPDATE_LOCK          0x00000001u
#define BC250_PHX_DCN314_FLIP_CONTROL_FLIP_TYPE            0x00000002u
#define BC250_PHX_DCN314_FLIP_CONTROL_MASTER_LOCK_STATUS   0x00000200u
#define BC250_PHX_DCN314_FLIP_CONTROL_STEREO_MODE_MASK     0x00003000u
#define BC250_PHX_DCN314_FLIP_CONTROL_IN_STEREOSYNC        0x00010000u

#define BC250_PHX_DCN314_HUBPREQ0_SURFACE_FLIP_INTERRUPT   0x0620u
#define BC250_PHX_DCN314_FLIP_INT_MASK                     0x00000001u
#define BC250_PHX_DCN314_FLIP_INT_TYPE                     0x00000002u
#define BC250_PHX_DCN314_FLIP_INT_AWAY_MASK                0x00000004u
#define BC250_PHX_DCN314_FLIP_INT_AWAY_TYPE                0x00000008u
#define BC250_PHX_DCN314_FLIP_INT_CLEAR                    0x00000100u
#define BC250_PHX_DCN314_FLIP_INT_AWAY_CLEAR               0x00000200u
#define BC250_PHX_DCN314_FLIP_INT_OCCURRED                 0x00010000u
#define BC250_PHX_DCN314_FLIP_INT_STATUS                   0x00020000u
#define BC250_PHX_DCN314_FLIP_INT_AWAY_OCCURRED            0x00040000u
#define BC250_PHX_DCN314_FLIP_INT_AWAY_STATUS              0x00080000u

#define BC250_PHX_DCN314_EARLIEST_INUSE_ADDR_HIGH_MASK     0x0000FFFFu
#define BC250_PHX_DCN314_EARLIEST_INUSE_VMID_BITS_MASK     0xF0000000u

/* HUBPREQ0 / HUBPRET0 RQ + DLG + TTU registers (DMU BASE_IDX = 2). */
#define BC250_PHX_DCN314_HUBPREQ0_DCN_EXPANSION_MODE       0x0629u
#define BC250_PHX_DCN314_EXP_MODE_DRQ_SHIFT                0u
#define BC250_PHX_DCN314_EXP_MODE_DRQ_MASK                 0x00000003u
#define BC250_PHX_DCN314_EXP_MODE_CRQ_SHIFT                2u
#define BC250_PHX_DCN314_EXP_MODE_CRQ_MASK                 0x0000000Cu
#define BC250_PHX_DCN314_EXP_MODE_MRQ_SHIFT                4u
#define BC250_PHX_DCN314_EXP_MODE_MRQ_MASK                 0x00000030u
#define BC250_PHX_DCN314_EXP_MODE_PRQ_SHIFT                6u
#define BC250_PHX_DCN314_EXP_MODE_PRQ_MASK                 0x000000C0u

#define BC250_PHX_DCN314_HUBPREQ0_DCN_TTU_QOS_WM           0x062Au
#define BC250_PHX_DCN314_TTU_QOS_LOW_WM_SHIFT              0u
#define BC250_PHX_DCN314_TTU_QOS_LOW_WM_MASK               0x00003FFFu
#define BC250_PHX_DCN314_TTU_QOS_HIGH_WM_SHIFT             16u
#define BC250_PHX_DCN314_TTU_QOS_HIGH_WM_MASK              0x3FFF0000u

#define BC250_PHX_DCN314_HUBPREQ0_DCN_GLOBAL_TTU_CNTL      0x062Bu
#define BC250_PHX_DCN314_GLOBAL_TTU_MIN_VBLANK_SHIFT       0u
#define BC250_PHX_DCN314_GLOBAL_TTU_MIN_VBLANK_MASK        0x00FFFFFFu
#define BC250_PHX_DCN314_GLOBAL_TTU_QOS_FLIP_SHIFT         28u
#define BC250_PHX_DCN314_GLOBAL_TTU_QOS_FLIP_MASK          0xF0000000u

#define BC250_PHX_DCN314_HUBPREQ0_DCN_SURF0_TTU_CNTL0      0x062Cu
#define BC250_PHX_DCN314_HUBPREQ0_DCN_SURF0_TTU_CNTL1      0x062Du
#define BC250_PHX_DCN314_HUBPREQ0_DCN_SURF1_TTU_CNTL0      0x062Eu
#define BC250_PHX_DCN314_HUBPREQ0_DCN_SURF1_TTU_CNTL1      0x062Fu
#define BC250_PHX_DCN314_HUBPREQ0_DCN_CUR0_TTU_CNTL0       0x0630u
#define BC250_PHX_DCN314_HUBPREQ0_DCN_CUR0_TTU_CNTL1       0x0631u
#define BC250_PHX_DCN314_HUBPREQ0_DCN_CUR1_TTU_CNTL1       0x0633u
#define BC250_PHX_DCN314_TTU_REFCYC_DELIVERY_SHIFT         0u
#define BC250_PHX_DCN314_TTU_REFCYC_DELIVERY_MASK          0x007FFFFFu
#define BC250_PHX_DCN314_TTU_QOS_LEVEL_FIXED_SHIFT         24u
#define BC250_PHX_DCN314_TTU_QOS_LEVEL_FIXED_MASK          0x0F000000u
#define BC250_PHX_DCN314_TTU_QOS_RAMP_DISABLE_SHIFT        28u
#define BC250_PHX_DCN314_TTU_QOS_RAMP_DISABLE_MASK         0x10000000u

#define BC250_PHX_DCN314_HUBPREQ0_DCN_DMDATA_VM_CNTL       0x0634u
#define BC250_PHX_DCN314_DMDATA_REFCYC_PER_VM_MASK         0x0000FFFFu

#define BC250_PHX_DCN314_HUBPREQ0_BLANK_OFFSET_0           0x0644u
#define BC250_PHX_DCN314_BLANK_OFF0_H_BLANK_END_SHIFT      0u
#define BC250_PHX_DCN314_BLANK_OFF0_H_BLANK_END_MASK       0x00001FFFu
#define BC250_PHX_DCN314_BLANK_OFF0_V_BLANK_END_SHIFT      16u
#define BC250_PHX_DCN314_BLANK_OFF0_V_BLANK_END_MASK       0x7FFF0000u

#define BC250_PHX_DCN314_HUBPREQ0_BLANK_OFFSET_1           0x0645u
#define BC250_PHX_DCN314_BLANK_OFF1_MIN_DST_Y_MASK         0x0003FFFFu

#define BC250_PHX_DCN314_HUBPREQ0_DST_DIMENSIONS           0x0646u
#define BC250_PHX_DCN314_DST_DIM_REFCYC_HTOTAL_MASK        0x001FFFFFu

#define BC250_PHX_DCN314_HUBPREQ0_DST_AFTER_SCALER         0x0647u
#define BC250_PHX_DCN314_DST_AFTER_SCL_X_SHIFT             0u
#define BC250_PHX_DCN314_DST_AFTER_SCL_X_MASK              0x00001FFFu
#define BC250_PHX_DCN314_DST_AFTER_SCL_Y_SHIFT             16u
#define BC250_PHX_DCN314_DST_AFTER_SCL_Y_MASK              0x00070000u

#define BC250_PHX_DCN314_HUBPREQ0_PREFETCH_SETTINGS        0x0648u
#define BC250_PHX_DCN314_PREFETCH_VRATIO_SHIFT             0u
#define BC250_PHX_DCN314_PREFETCH_VRATIO_MASK              0x003FFFFFu
#define BC250_PHX_DCN314_PREFETCH_DST_Y_SHIFT              24u
#define BC250_PHX_DCN314_PREFETCH_DST_Y_MASK               0xFF000000u

#define BC250_PHX_DCN314_HUBPREQ0_PREFETCH_SETTINGS_C      0x0649u

#define BC250_PHX_DCN314_HUBPREQ0_VBLANK_PARAMETERS_0      0x064Au
#define BC250_PHX_DCN314_VBLANK0_DST_Y_VM_SHIFT            0u
#define BC250_PHX_DCN314_VBLANK0_DST_Y_VM_MASK             0x0000007Fu
#define BC250_PHX_DCN314_VBLANK0_DST_Y_ROW_SHIFT           8u
#define BC250_PHX_DCN314_VBLANK0_DST_Y_ROW_MASK            0x00003F00u

#define BC250_PHX_DCN314_HUBPREQ0_VBLANK_PARAMETERS_1      0x064Bu
#define BC250_PHX_DCN314_HUBPREQ0_VBLANK_PARAMETERS_2      0x064Cu
#define BC250_PHX_DCN314_HUBPREQ0_VBLANK_PARAMETERS_3      0x064Du
#define BC250_PHX_DCN314_HUBPREQ0_VBLANK_PARAMETERS_4      0x064Eu
#define BC250_PHX_DCN314_DLG_REFCYC_23BIT_MASK             0x007FFFFFu

#define BC250_PHX_DCN314_HUBPREQ0_FLIP_PARAMETERS_0        0x064Fu
#define BC250_PHX_DCN314_FLIP0_DST_Y_VM_SHIFT              0u
#define BC250_PHX_DCN314_FLIP0_DST_Y_VM_MASK               0x0000007Fu
#define BC250_PHX_DCN314_FLIP0_DST_Y_ROW_SHIFT             8u
#define BC250_PHX_DCN314_FLIP0_DST_Y_ROW_MASK              0x00003F00u

#define BC250_PHX_DCN314_HUBPREQ0_FLIP_PARAMETERS_1        0x0650u
#define BC250_PHX_DCN314_HUBPREQ0_FLIP_PARAMETERS_2        0x0651u

#define BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_0         0x0652u
#define BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_1         0x0653u
#define BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_2         0x0654u
#define BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_3         0x0655u
#define BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_4         0x0656u
#define BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_5         0x0657u
#define BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_6         0x0658u
#define BC250_PHX_DCN314_HUBPREQ0_NOM_PARAMETERS_7         0x0659u
#define BC250_PHX_DCN314_DLG_DST_Y_17BIT_MASK              0x0001FFFFu

#define BC250_PHX_DCN314_HUBPREQ0_PER_LINE_DELIVERY_PRE    0x065Au
#define BC250_PHX_DCN314_HUBPREQ0_PER_LINE_DELIVERY        0x065Bu
#define BC250_PHX_DCN314_PER_LINE_DELIVERY_L_SHIFT         0u
#define BC250_PHX_DCN314_PER_LINE_DELIVERY_L_MASK          0x00001FFFu
#define BC250_PHX_DCN314_PER_LINE_DELIVERY_C_SHIFT         16u
#define BC250_PHX_DCN314_PER_LINE_DELIVERY_C_MASK          0x1FFF0000u

#define BC250_PHX_DCN314_HUBPREQ0_REF_FREQ_TO_PIX_FREQ     0x065Du
#define BC250_PHX_DCN314_REF_FREQ_TO_PIX_FREQ_MASK         0x001FFFFFu

#define BC250_PHX_DCN314_HUBPRET0_HUBPRET_CONTROL          0x066Cu
#define BC250_PHX_DCN314_HUBPRET_PLANE1_BASE_SHIFT         4u
#define BC250_PHX_DCN314_HUBPRET_PLANE1_BASE_MASK          0x00001FF0u

#define BC250_PHX_DCN314_CURSOR0_0_CURSOR_CONTROL          0x0678u
#define BC250_PHX_DCN314_CURSOR0_0_CURSOR_SURFACE_ADDRESS  0x0679u
#define BC250_PHX_DCN314_CURSOR0_0_CURSOR_SURFACE_ADDR_HI  0x067Au
#define BC250_PHX_DCN314_CURSOR_CONTROL_ENABLE_MASK        0x00000001u

/* ---- DPP0 / DSCL0 (DMU BASE_IDX = 2; dcn_3_1_4_offset.h / dcn10_dpp_dscl.c) */
#define BC250_PHX_DCN314_DSCL0_SCL_MODE                    0x0CFBu
#define BC250_PHX_DCN314_DSCL_MODE_MASK                    0x00000007u
#define BC250_PHX_DCN314_DSCL_MODE_444_BYPASS              0u
#define BC250_PHX_DCN314_DSCL_MODE_444_RGB_ENABLE          1u
#define BC250_PHX_DCN314_DSCL_MODE_DSCL_BYPASS             6u

#define BC250_PHX_DCN314_DSCL0_DSCL_CONTROL                0x0CFDu
#define BC250_PHX_DCN314_DSCL_BOUNDARY_MODE_MASK           0x00000001u

#define BC250_PHX_DCN314_DSCL0_DSCL_UPDATE                 0x0D0Bu
#define BC250_PHX_DCN314_DSCL_UPDATE_PENDING_MASK          0x00000001u

#define BC250_PHX_DCN314_DSCL0_DSCL_AUTOCAL                0x0D0Cu
#define BC250_PHX_DCN314_DSCL_AUTOCAL_MODE_MASK            0x00000003u
#define BC250_PHX_DCN314_DSCL_AUTOCAL_NUM_PIPE_MASK        0x00000300u
#define BC250_PHX_DCN314_DSCL_AUTOCAL_PIPE_ID_MASK         0x00003000u

#define BC250_PHX_DCN314_DSCL0_RECOUT_START                0x0D11u
#define BC250_PHX_DCN314_RECOUT_START_X_SHIFT              0u
#define BC250_PHX_DCN314_RECOUT_START_X_MASK               0x00001FFFu
#define BC250_PHX_DCN314_RECOUT_START_Y_SHIFT              16u
#define BC250_PHX_DCN314_RECOUT_START_Y_MASK               0x1FFF0000u

#define BC250_PHX_DCN314_DSCL0_RECOUT_SIZE                 0x0D12u
#define BC250_PHX_DCN314_RECOUT_WIDTH_SHIFT                0u
#define BC250_PHX_DCN314_RECOUT_WIDTH_MASK                 0x00003FFFu
#define BC250_PHX_DCN314_RECOUT_HEIGHT_SHIFT               16u
#define BC250_PHX_DCN314_RECOUT_HEIGHT_MASK                0x3FFF0000u

#define BC250_PHX_DCN314_DSCL0_MPC_SIZE                    0x0D13u
#define BC250_PHX_DCN314_MPC_WIDTH_SHIFT                   0u
#define BC250_PHX_DCN314_MPC_WIDTH_MASK                    0x00003FFFu
#define BC250_PHX_DCN314_MPC_HEIGHT_SHIFT                  16u
#define BC250_PHX_DCN314_MPC_HEIGHT_MASK                   0x3FFF0000u

#define BC250_PHX_DCN314_DSCL0_LB_DATA_FORMAT              0x0D14u
#define BC250_PHX_DCN314_LB_DATA_FORMAT_INTERLEAVE_MASK    0x00000001u
#define BC250_PHX_DCN314_LB_DATA_FORMAT_ALPHA_MASK         0x00000010u

#define BC250_PHX_DCN314_DSCL0_LB_MEMORY_CTRL              0x0D15u
#define BC250_PHX_DCN314_LB_MEMORY_CONFIG_MASK             0x00000003u
#define BC250_PHX_DCN314_LB_MAX_PARTITIONS_SHIFT           8u
#define BC250_PHX_DCN314_LB_MAX_PARTITIONS_MASK            0x00003F00u
#define BC250_PHX_DCN314_LB_MAX_PARTITIONS_DEFAULT         63u

#define BC250_PHX_DCN314_DSCL0_DSCL_MEM_PWR_CTRL           0x0D17u
#define BC250_PHX_DCN314_DSCL_LUT_MEM_PWR_FORCE_MASK       0x00000003u

#define BC250_PHX_DCN314_DSCL0_DSCL_MEM_PWR_STATUS         0x0D18u
#define BC250_PHX_DCN314_DSCL_LUT_MEM_PWR_STATE_MASK       0x00000003u

/* ---- DPG0 (DMU BASE_IDX = 2) ---------------------------------------------- */
#define BC250_PHX_DCN314_DPG0_CONTROL                      0x1854u
#define BC250_PHX_DCN314_DPG_CONTROL_EN_MASK               0x00000001u
#define BC250_PHX_DCN314_DPG_CONTROL_MODE_SHIFT            4u
#define BC250_PHX_DCN314_DPG_CONTROL_MODE_MASK             0x00000070u
#define BC250_PHX_DCN314_DPG_CONTROL_DYN_RANGE_MASK        0x00000100u
#define BC250_PHX_DCN314_DPG_CONTROL_BIT_DEPTH_SHIFT       12u
#define BC250_PHX_DCN314_DPG_CONTROL_BIT_DEPTH_MASK        0x00003000u
/* hw_shared.h: enum test_pattern_mode TEST_PATTERN_MODE_HORIZONTALBARS == 4 */
#define BC250_PHX_DCN314_DPG_MODE_SOLID_HORIZONTALBARS     4u

#define BC250_PHX_DCN314_DPG0_RAMP_CONTROL                 0x1855u
#define BC250_PHX_DCN314_DPG0_DIMENSIONS                   0x1856u
#define BC250_PHX_DCN314_DPG_DIM_HEIGHT_SHIFT              0u
#define BC250_PHX_DCN314_DPG_DIM_HEIGHT_MASK               0x00003FFFu
#define BC250_PHX_DCN314_DPG_DIM_WIDTH_SHIFT               16u
#define BC250_PHX_DCN314_DPG_DIM_WIDTH_MASK                0x3FFF0000u

#define BC250_PHX_DCN314_DPG0_COLOUR_R_CR                  0x1857u
#define BC250_PHX_DCN314_DPG0_COLOUR_G_Y                   0x1858u
#define BC250_PHX_DCN314_DPG0_COLOUR_B_CB                  0x1859u
#define BC250_PHX_DCN314_DPG0_OFFSET_SEGMENT               0x185Au
#define BC250_PHX_DCN314_DPG0_STATUS                       0x185Bu
#define BC250_PHX_DCN314_DPG_STATUS_DBUF_PENDING_MASK      0x00000001u

/* ---- ODM0 / OPTC0 Underflow & OTG0..3 (DMU BASE_IDX = 2, stride 0x80) ----- */
#define BC250_PHX_DCN314_ODM0_OPTC_INPUT_GLOBAL_CONTROL    0x1ACAu
#define BC250_PHX_DCN314_OPTC_UNDERFLOW_OCCURRED_STATUS    0x00000400u
#define BC250_PHX_DCN314_OPTC_UNDERFLOW_CLEAR              0x00001000u
#define BC250_PHX_DCN314_OPTC_UNDERFLOW_OCCURRED_CURRENT   0x00002000u

#define BC250_PHX_DCN314_OTG0_H_TOTAL                      0x1B2Au
#define BC250_PHX_DCN314_OTG_H_TOTAL_MASK                  0x00007FFFu

#define BC250_PHX_DCN314_OTG0_H_BLANK_START_END            0x1B2Bu
#define BC250_PHX_DCN314_OTG_H_BLANK_START_SHIFT           0u
#define BC250_PHX_DCN314_OTG_H_BLANK_START_MASK            0x00007FFFu
#define BC250_PHX_DCN314_OTG_H_BLANK_END_SHIFT             16u
#define BC250_PHX_DCN314_OTG_H_BLANK_END_MASK              0x7FFF0000u

#define BC250_PHX_DCN314_OTG0_H_SYNC_A                     0x1B2Cu
#define BC250_PHX_DCN314_OTG_H_SYNC_A_START_SHIFT          0u
#define BC250_PHX_DCN314_OTG_H_SYNC_A_START_MASK           0x00007FFFu
#define BC250_PHX_DCN314_OTG_H_SYNC_A_END_SHIFT            16u
#define BC250_PHX_DCN314_OTG_H_SYNC_A_END_MASK             0x7FFF0000u

#define BC250_PHX_DCN314_OTG0_H_SYNC_A_CNTL                0x1B2Du
#define BC250_PHX_DCN314_OTG_H_SYNC_A_POL_MASK             0x00000001u

#define BC250_PHX_DCN314_OTG0_V_TOTAL                      0x1B2Fu
#define BC250_PHX_DCN314_OTG_V_TOTAL_MASK                  0x00007FFFu

#define BC250_PHX_DCN314_OTG0_V_TOTAL_MIN                  0x1B30u
#define BC250_PHX_DCN314_OTG_V_TOTAL_MIN_MASK              0x00007FFFu

#define BC250_PHX_DCN314_OTG0_V_TOTAL_MAX                  0x1B31u
#define BC250_PHX_DCN314_OTG_V_TOTAL_MAX_MASK              0x00007FFFu

#define BC250_PHX_DCN314_OTG0_V_TOTAL_CONTROL              0x1B33u

#define BC250_PHX_DCN314_OTG0_V_BLANK_START_END            0x1B36u
#define BC250_PHX_DCN314_OTG_V_BLANK_START_SHIFT           0u
#define BC250_PHX_DCN314_OTG_V_BLANK_START_MASK            0x00007FFFu
#define BC250_PHX_DCN314_OTG_V_BLANK_END_SHIFT             16u
#define BC250_PHX_DCN314_OTG_V_BLANK_END_MASK              0x7FFF0000u

#define BC250_PHX_DCN314_OTG0_V_SYNC_A                     0x1B37u
#define BC250_PHX_DCN314_OTG_V_SYNC_A_START_SHIFT          0u
#define BC250_PHX_DCN314_OTG_V_SYNC_A_START_MASK           0x00007FFFu
#define BC250_PHX_DCN314_OTG_V_SYNC_A_END_SHIFT            16u
#define BC250_PHX_DCN314_OTG_V_SYNC_A_END_MASK             0x7FFF0000u

#define BC250_PHX_DCN314_OTG0_V_SYNC_A_CNTL                0x1B38u
#define BC250_PHX_DCN314_OTG_V_SYNC_A_POL_MASK             0x00000001u

#define BC250_PHX_DCN314_OTG0_TRIGA_MANUAL_TRIG            0x1B3Au

#define BC250_PHX_DCN314_OTG0_CONTROL                      0x1B41u
#define BC250_PHX_DCN314_OTG_CONTROL_MASTER_EN_MASK        0x00000001u
#define BC250_PHX_DCN314_OTG_CONTROL_CUR_MASTER_EN_MASK    0x00010000u

#define BC250_PHX_DCN314_OTG0_STATUS_POSITION              0x1B4Au
#define BC250_PHX_DCN314_OTG_POS_VERT_SHIFT                0u
#define BC250_PHX_DCN314_OTG_POS_VERT_MASK                 0x00007FFFu
#define BC250_PHX_DCN314_OTG_POS_HORZ_SHIFT                16u
#define BC250_PHX_DCN314_OTG_POS_HORZ_MASK                 0x7FFF0000u

#define BC250_PHX_DCN314_OTG0_STATUS_FRAME_COUNT           0x1B4Cu
#define BC250_PHX_DCN314_OTG_FRAME_COUNT_MASK              0x00FFFFFFu

#define BC250_PHX_DCN314_OTG0_DOUBLE_BUFFER_CONTROL        0x1B5Bu
#define BC250_PHX_DCN314_OTG_DBUF_UPDATE_PENDING_MASK      0x00000001u

#define BC250_PHX_DCN314_OTG0_GLOBAL_SYNC_STATUS           0x1B89u
#define BC250_PHX_DCN314_GSS_VSTARTUP_INT_EN               0x00000001u
#define BC250_PHX_DCN314_GSS_VSTARTUP_EVENT_CLEAR          0x00000010u
#define BC250_PHX_DCN314_GSS_VUPDATE_EVENT_CLEAR           0x00000400u
#define BC250_PHX_DCN314_GSS_VUPDATE_NO_LOCK_INT_EN        0x00001000u
#define BC250_PHX_DCN314_GSS_VUPDATE_NO_LOCK_OCCURRED      0x00004000u
#define BC250_PHX_DCN314_GSS_VUPDATE_NO_LOCK_INT_STATUS    0x00008000u
#define BC250_PHX_DCN314_GSS_VUPDATE_NO_LOCK_EVENT_CLEAR   0x00010000u
#define BC250_PHX_DCN314_GSS_VREADY_EVENT_CLEAR            0x00400000u
#define BC250_PHX_DCN314_GSS_ALL_W1C_CLEAR_MASK            \
    (BC250_PHX_DCN314_GSS_VSTARTUP_EVENT_CLEAR |           \
     BC250_PHX_DCN314_GSS_VUPDATE_EVENT_CLEAR |            \
     BC250_PHX_DCN314_GSS_VUPDATE_NO_LOCK_EVENT_CLEAR |    \
     BC250_PHX_DCN314_GSS_VREADY_EVENT_CLEAR)

#define BC250_PHX_DCN314_OTG0_MASTER_UPDATE_LOCK           0x1B8Au
#define BC250_PHX_DCN314_OTG_MASTER_LOCK_MASK              0x00000001u
#define BC250_PHX_DCN314_OTG_MASTER_LOCK_STATUS_MASK       0x00000100u

#define BC250_PHX_DCN314_OTG0_VUPDATE_KEEPOUT              0x1B8Eu
#define BC250_PHX_DCN314_OTG_VUPDATE_KEEPOUT_EN_MASK       0x80000000u

#define BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL0              0x1B8Fu
#define BC250_PHX_DCN314_OTG_LOCK_DB_START_X_MASK          0x00007FFFu
#define BC250_PHX_DCN314_OTG_LOCK_DB_END_X_MASK            0x7FFF0000u
#define BC250_PHX_DCN314_OTG_LOCK_DB_EN_MASK               0x80000000u

#define BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL1              0x1B90u
#define BC250_PHX_DCN314_OTG_LOCK_DB_START_Y_MASK          0x00007FFFu
#define BC250_PHX_DCN314_OTG_LOCK_DB_END_Y_MASK            0x7FFF0000u

#define BC250_PHX_DCN314_OTG0_GLOBAL_CONTROL2              0x1B91u
#define BC250_PHX_DCN314_OTG_GLOBAL_UPDATE_LOCK_EN_MASK    0x00000400u
#define BC250_PHX_DCN314_OTG_MASTER_LOCK_SEL_SHIFT         25u
#define BC250_PHX_DCN314_OTG_MASTER_LOCK_SEL_MASK          0x0E000000u

/* ---- DMU seg1 Clocks (DMU BASE_IDX = 1) ----------------------------------- */
#define BC250_PHX_DCN314_DCCG_GATE_DISABLE_CNTL            0x0074u
#define BC250_PHX_DCN314_DCCG_GATE_DISABLE_CNTL2           0x007Cu
#define BC250_PHX_DCN314_DENTIST_DISPCLK_CNTL              0x0064u
#define BC250_PHX_DCN314_DENTIST_DISPCLK_WDIV_MASK         0x0000007Fu
#define BC250_PHX_DCN314_DENTIST_DISPCLK_RDIV_SHIFT        8u
#define BC250_PHX_DCN314_DENTIST_DISPCLK_RDIV_MASK         0x00007F00u

#define BC250_PHX_DCN314_OTG0_PIXEL_RATE_CNTL              0x0080u
#define BC250_PHX_DCN314_PIXRATE_SOURCE_MASK               0x00000003u
#define BC250_PHX_DCN314_PIXRATE_DTBCLK_DTO0_EN            0x00000008u
#define BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN                0x00000010u
#define BC250_PHX_DCN314_PIXRATE_DPDTO0_EN_STATUS          0x00000080u
#define BC250_PHX_DCN314_PIXRATE_ADD_PIXEL                 0x00000100u
#define BC250_PHX_DCN314_PIXRATE_DROP_PIXEL                0x00000200u
#define BC250_PHX_DCN314_PIXRATE_PIPE0_DTO_SRC_SHIFT       12u
#define BC250_PHX_DCN314_PIXRATE_PIPE0_DTO_SRC_MASK        0x00003000u

#define BC250_PHX_DCN314_DP_DTO0_PHASE                     0x0081u
#define BC250_PHX_DCN314_DP_DTO0_MODULO                    0x0082u

/* Phoenix DCN 3.1.4 nominal dprefclk (dcn314_clk_mgr.c:862). */
#define BC250_PHX_DCN314_DEFAULT_DPREFCLK_KHZ              600000u

/* ---- DMUB & PWRSEQ0 Backlight PWM (DMU BASE_IDX = 2) ---------------------- */
#define BC250_PHX_DCN314_DMCUB_SCRATCH0                    0x01E3u
#define BC250_PHX_DCN314_DMCUB_CNTL                        0x01F6u

#define BC250_PHX_DCN314_PWRSEQ0_PANEL_PWRSEQ_CNTL         0x2F14u
#define BC250_PHX_DCN314_PWRSEQ0_PANEL_PWRSEQ_STATE        0x2F15u
#define BC250_PHX_DCN314_PANEL_BLON_MASK                   0x01000000u
#define BC250_PHX_DCN314_PANEL_BLON_OVERRIDE_MASK          0x02000000u
#define BC250_PHX_DCN314_PANEL_PWRSEQ_BLON_MASK            0x00000008u
#define BC250_PHX_DCN314_PANEL_PWRSEQ_DONE_MASK            0x00000010u
#define BC250_PHX_DCN314_PWRSEQ0_BL_PWM_CNTL               0x2F19u
#define BC250_PHX_DCN314_BL_ACTIVE_INT_FRAC_CNT_MASK       0x0000FFFFu
#define BC250_PHX_DCN314_BL_PWM_FRACTIONAL_EN_MASK         0x40000000u
#define BC250_PHX_DCN314_BL_PWM_EN_MASK                    0x80000000u

#define BC250_PHX_DCN314_PWRSEQ0_BL_PWM_CNTL2              0x2F1Au
#define BC250_PHX_DCN314_BL_PWM_CNTL2_FIELDS_MASK          0xC000FFFFu

#define BC250_PHX_DCN314_PWRSEQ0_BL_PWM_PERIOD_CNTL        0x2F1Bu
#define BC250_PHX_DCN314_BL_PWM_PERIOD_MASK                0x0000FFFFu
#define BC250_PHX_DCN314_BL_PWM_PERIOD_BITCNT_SHIFT        16u
#define BC250_PHX_DCN314_BL_PWM_PERIOD_BITCNT_MASK         0x000F0000u

#define BC250_PHX_DCN314_PWRSEQ0_BL_PWM_GRP1_REG_LOCK      0x2F1Cu
#define BC250_PHX_DCN314_BL_PWM_GRP1_REG_LOCK_MASK         0x00000001u
#define BC250_PHX_DCN314_BL_PWM_GRP1_REG_UPDATE_PENDING    0x00000100u
#define BC250_PHX_DCN314_BL_PWM_GRP1_IGNORE_MASTER_LOCK    0x80000000u

/* ---- MP1 13.0.4/5 VBIOSSMC (MP1 BASE_IDX = 0) ----------------------------- */
#define BC250_PHX_MP1_SMN_C2PMSG_67                        0x0283u
#define BC250_PHX_MP1_SMN_C2PMSG_83                        0x0293u
#define BC250_PHX_MP1_SMN_C2PMSG_91                        0x029Bu

#define BC250_PHX_VBIOSSMC_MSG_GetDprefclkFreq             0x13u
#define BC250_PHX_VBIOSSMC_MSG_AllowZstatesEntry           0x15u
#define BC250_PHX_VBIOSSMC_STATUS_BUSY                     0x0u
#define BC250_PHX_VBIOSSMC_RESULT_OK                       0x1u
#define BC250_PHX_VBIOSSMC_RESULT_FAILED                   0xFFu
#define BC250_PHX_VBIOSSMC_RESULT_UNKNOWN_CMD              0xFEu
#define BC250_PHX_VBIOSSMC_RESULT_REJECTED_PREREQ          0xFDu
#define BC250_PHX_VBIOSSMC_RESULT_REJECTED_BUSY            0xFCu

/* ---- Preflight Flags & Reason Codes --------------------------------------- */
#define BC250_PHX_DCN314_PREFLIGHT_STRICT_LINEAR           0x00000001u
#define BC250_PHX_DCN314_PREFLIGHT_CHECK_FB_LOC            0x00000002u

#define BC250_PHX_DCN314_PF_OK                             0u
#define BC250_PHX_DCN314_PF_ERR_ARGS                       1u
#define BC250_PHX_DCN314_PF_ERR_PIPE0_INACTIVE             2u
#define BC250_PHX_DCN314_PF_ERR_OTHER_PIPE_ACTIVE          3u
#define BC250_PHX_DCN314_PF_ERR_CURSOR_ACTIVE              4u
#define BC250_PHX_DCN314_PF_ERR_FORMAT                     5u
#define BC250_PHX_DCN314_PF_ERR_ROTATION_OR_MIRROR         6u
#define BC250_PHX_DCN314_PF_ERR_TILING                     7u
#define BC250_PHX_DCN314_PF_ERR_DCC_ENABLED                8u
#define BC250_PHX_DCN314_PF_ERR_VMID                       9u
#define BC250_PHX_DCN314_PF_ERR_FLIP_PENDING               10u
#define BC250_PHX_DCN314_PF_ERR_VIEWPORT                   11u
#define BC250_PHX_DCN314_PF_ERR_PITCH                      12u
#define BC250_PHX_DCN314_PF_ERR_OVERFLOW                   13u
#define BC250_PHX_DCN314_PF_ERR_FB_LOCATION                14u
#define BC250_PHX_DCN314_PF_ERR_PRIMARY_BOUNDS             15u
#define BC250_PHX_DCN314_PF_ERR_INUSE_UNSTABLE_OR_VMID     16u
#define BC250_PHX_DCN314_PF_ERR_INUSE_BOUNDS               17u
#define BC250_PHX_DCN314_PF_ERR_VTG_SEL                    18u
#define BC250_PHX_DCN314_PF_ERR_PRIMARY_TMZ                19u

/* ---- Data Structures ------------------------------------------------------ */

typedef struct _BC250_PHX_DCN314_OTG_REGS {
    uint32_t HTotal;
    uint32_t HBlankStartEnd;
    uint32_t HSyncA;
    uint32_t HSyncACntl;
    uint32_t VTotal;
    uint32_t VBlankStartEnd;
    uint32_t VSyncA;
    uint32_t VSyncACntl;
    uint32_t OtgControl;
} BC250_PHX_DCN314_OTG_REGS;

typedef struct _BC250_PHX_DCN314_OTG_TIMING {
    uint32_t MasterEnabled;
    uint32_t HActive;
    uint32_t VActive;
    uint32_t HTotal;
    uint32_t VTotal;
    uint32_t HBlank;
    uint32_t VBlank;
    uint32_t HSyncOffset;
    uint32_t HSyncWidth;
    uint32_t VSyncOffset;
    uint32_t VSyncWidth;
    uint32_t HSyncPos;
    uint32_t VSyncPos;
} BC250_PHX_DCN314_OTG_TIMING;

typedef struct _BC250_PHX_DCN314_PREFLIGHT_PIPE {
    uint32_t SurfaceConfig;
    uint32_t AddrConfig;
    uint32_t TilingConfig;
    uint32_t ViewportStart;
    uint32_t ViewportDim;
    uint32_t DchubpCntl;
    uint32_t SurfacePitch;
    uint32_t VmidSettings0;
    uint32_t PrimaryAddrLo;
    uint32_t PrimaryAddrHi;
    uint32_t MetaAddrLo;
    uint32_t MetaAddrHi;
    uint32_t SurfaceControl;
    uint32_t FlipControl;
    uint32_t EarliestInuseLo;
    uint32_t EarliestInuseHi1;
    uint32_t EarliestInuseHi2;
    uint32_t CursorControl;
    uint32_t OtgControl;
} BC250_PHX_DCN314_PREFLIGHT_PIPE;

typedef struct _BC250_PHX_DCN314_PREFLIGHT_IN {
    BC250_PHX_DCN314_PREFLIGHT_PIPE Pipes[BC250_PHX_DCN314_HUBP_COUNT];
    uint32_t VmFbLocationBase;
    uint32_t VmFbLocationTop;
    uint32_t VmFbOffset;
    uint32_t ExpectedWidth;
    uint32_t ExpectedHeight;
} BC250_PHX_DCN314_PREFLIGHT_IN;

typedef struct _BC250_PHX_DCN314_PREFLIGHT_OUT {
    uint32_t Valid;
    uint32_t Reason;
    uint32_t FailingPipe;
    uint32_t PixelFormat;
    uint32_t BytesPerPixel;
    uint32_t Rotation;
    uint32_t HMirror;
    uint32_t SwMode;
    uint32_t DccEnabled;
    uint32_t Vmid;
    uint32_t ViewportXStart;
    uint32_t ViewportYStart;
    uint32_t Width;
    uint32_t Height;
    uint32_t PitchPixels;
    uint32_t PitchBytes;
    uint64_t PrimaryAddr;
    uint64_t EarliestInuseAddr;
    uint64_t FetchSpanBytes;
    uint64_t FbLocBaseAddr;
    uint64_t FbLocTopEndAddr;
    uint64_t FbOffsetAddr;
} BC250_PHX_DCN314_PREFLIGHT_OUT;

typedef struct _BC250_PHX_DCN314_DSCL_REGS {
    uint32_t SclMode;
    uint32_t DsclControl;
    uint32_t DsclAutocal;
    uint32_t RecoutStart;
    uint32_t RecoutSize;
    uint32_t MpcSize;
    uint32_t LbDataFormat;
    uint32_t LbMemoryCtrl;
    uint32_t MemPwrCtrl;
} BC250_PHX_DCN314_DSCL_REGS;

typedef struct _BC250_PHX_DCN314_MC_SPAN {
    uint64_t Start;
    uint64_t Size;
} BC250_PHX_DCN314_MC_SPAN;

typedef struct _BC250_PHX_DCN314_BYPASS_PLAN {
    uint32_t Needed;
    uint32_t NeedsDsclMemPowerOn;
    uint32_t Width;
    uint32_t Height;
    uint32_t PitchPixels;
    uint32_t PitchBytes;
    uint64_t FetchSpanBytes;
    uint32_t ViewportStartReg;
    uint32_t ViewportDimReg;
    uint32_t SurfacePitchVal;
    uint32_t DsclAutocalReg;
    uint32_t DsclControlReg;
    uint32_t RecoutStartReg;
    uint32_t RecoutSizeReg;
    uint32_t MpcSizeReg;
    uint32_t SclModeVal;
    uint32_t LbDataFormatReg;
    uint32_t LbMemoryCtrlReg;
} BC250_PHX_DCN314_BYPASS_PLAN;

typedef struct _BC250_PHX_DCN314_RQ_DLG_TTU_IN {
    uint32_t Plane1BaseAddress;
    uint32_t DrqExpansionMode;
    uint32_t PrqExpansionMode;
    uint32_t MrqExpansionMode;
    uint32_t CrqExpansionMode;
    uint32_t RqLChunkSize;
    uint32_t RqLMinChunkSize;
    uint32_t RqLMetaChunkSize;
    uint32_t RqLMinMetaChunkSize;
    uint32_t RqLDpteGroupSize;
    uint32_t RqLMpteGroupSize;
    uint32_t RqLSwathHeight;
    uint32_t RqLPteRowHeightLinear;
    uint32_t RqCChunkSize;
    uint32_t RqCMinChunkSize;
    uint32_t RqCMetaChunkSize;
    uint32_t RqCMinMetaChunkSize;
    uint32_t RqCDpteGroupSize;
    uint32_t RqCSwathHeight;
    uint32_t RqCPteRowHeightLinear;

    uint32_t RefcycHBlankEnd;
    uint32_t DlgVblankEnd;
    uint32_t MinDstYNextStart;
    uint32_t RefcycPerHtotal;
    uint32_t RefcycXAfterScaler;
    uint32_t DstYAfterScaler;
    uint32_t RefFreqToPixFreq;
    uint32_t DstYPrefetch;
    uint32_t VratioPrefetch;
    uint32_t VratioPrefetchC;
    uint32_t DstYPerVmVblank;
    uint32_t DstYPerRowVblank;
    uint32_t RefcycPerPteGroupVblankL;
    uint32_t RefcycPerPteGroupVblankC;
    uint32_t RefcycPerMetaChunkVblankL;
    uint32_t RefcycPerMetaChunkVblankC;
    uint32_t DstYPerVmFlip;
    uint32_t DstYPerRowFlip;
    uint32_t RefcycPerPteGroupFlipL;
    uint32_t RefcycPerMetaChunkFlipL;
    uint32_t DstYPerPteRowNomL;
    uint32_t RefcycPerPteGroupNomL;
    uint32_t DstYPerPteRowNomC;
    uint32_t RefcycPerPteGroupNomC;
    uint32_t DstYPerMetaRowNomL;
    uint32_t RefcycPerMetaChunkNomL;
    uint32_t DstYPerMetaRowNomC;
    uint32_t RefcycPerMetaChunkNomC;
    uint32_t RefcycPerLineDeliveryPreL;
    uint32_t RefcycPerLineDeliveryPreC;
    uint32_t RefcycPerLineDeliveryL;
    uint32_t RefcycPerLineDeliveryC;
    uint32_t RefcycPerVmDmdata;
    uint32_t VreadyAtOrAfterVsync;

    uint32_t QosLevelLowWm;
    uint32_t QosLevelHighWm;
    uint32_t MinTtuVblank;
    uint32_t QosLevelFlip;
    uint32_t RefcycPerReqDeliveryL;
    uint32_t RefcycPerReqDeliveryPreL;
    uint32_t QosLevelFixedL;
    uint32_t QosRampDisableL;
    uint32_t RefcycPerReqDeliveryC;
    uint32_t RefcycPerReqDeliveryPreC;
    uint32_t QosLevelFixedC;
    uint32_t QosRampDisableC;
    uint32_t RefcycPerReqDeliveryCur0;
    uint32_t RefcycPerReqDeliveryPreCur0;
    uint32_t QosLevelFixedCur0;
    uint32_t QosRampDisableCur0;
    uint32_t RefcycPerReqDeliveryPreCur1;
} BC250_PHX_DCN314_RQ_DLG_TTU_IN;

typedef struct _BC250_PHX_DCN314_RQ_DLG_TTU_REGS {
    uint32_t ReqSizeConfig;
    uint32_t ReqSizeConfigC;
    uint32_t ExpansionMode;
    uint32_t HubpretPlane1BaseField;
    uint32_t VreadyAtOrAfterVsync;
    uint32_t BlankOffset0;
    uint32_t BlankOffset1;
    uint32_t DstDimensions;
    uint32_t DstAfterScaler;
    uint32_t PrefetchSettings;
    uint32_t PrefetchSettingsC;
    uint32_t VblankParams0;
    uint32_t VblankParams1;
    uint32_t VblankParams2;
    uint32_t VblankParams3;
    uint32_t VblankParams4;
    uint32_t FlipParams0;
    uint32_t FlipParams1;
    uint32_t FlipParams2;
    uint32_t NomParams0;
    uint32_t NomParams1;
    uint32_t NomParams2;
    uint32_t NomParams3;
    uint32_t NomParams4;
    uint32_t NomParams5;
    uint32_t NomParams6;
    uint32_t NomParams7;
    uint32_t PerLineDeliveryPre;
    uint32_t PerLineDelivery;
    uint32_t RefFreqToPixFreq;
    uint32_t TtuQosWm;
    uint32_t GlobalTtuCntl;
    uint32_t Surf0TtuCntl0;
    uint32_t Surf0TtuCntl1;
    uint32_t Surf1TtuCntl0;
    uint32_t Surf1TtuCntl1;
    uint32_t Cur0TtuCntl0;
    uint32_t Cur0TtuCntl1;
    uint32_t Cur1TtuCntl1;
    uint32_t DmdataVmRefcyc;
} BC250_PHX_DCN314_RQ_DLG_TTU_REGS;

/* ---- IP Discovery Segment Extractors -------------------------------------- */

/* Extract DMU seg1 base dword (0x00C0 on Phoenix) and enforce DCN 3.1.4. */
BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314ExtractDmuSeg1(const BC250_IP_TABLE *Table, uint32_t *OutSeg1Dw)
{
    const BC250_IP_BLOCK *block = 0;
    uint32_t seg1 = 0u;

    if (OutSeg1Dw != 0) {
        *OutSeg1Dw = 0u;
    }
    if (Table == 0 || OutSeg1Dw == 0) {
        return 0;
    }
    if (!Bc250PhxIpFindUniquePresentDie0(Table, (uint16_t)NAGI_PHX_HWID_DMU, 0u, &block)) {
        return 0;
    }
    if ((block->Version & 0xFFFFFF00u) != BC250_IP_VERSION(3, 1, 4)) {
        return 0;
    }
    if (!Bc250PhxIpExtractBase(Table, (uint16_t)NAGI_PHX_HWID_DMU, 0u, 5u, 1u, &seg1)) {
        return 0;
    }
    if (seg1 == 0u) {
        return 0;
    }
    *OutSeg1Dw = seg1;
    return 1;
}

/* Extract MP1 VBIOSSMC mailbox base dword (0x16000 on Phoenix) and enforce
 * MP1 13.0.4 / 13.0.5:
 *   - MP1 13.0.4 (Phoenix, mp_13_0_4_offset.h): C2PMSG_67/83/91_BASE_IDX == 1
 *     (segment[0] is 0x00004000; segment[1] is 0x00016000).
 *   - MP1 13.0.5 (mp_13_0_5_offset.h): C2PMSG_67/83/91_BASE_IDX == 0
 *     (segment[0] is 0x00016000). */
BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314ExtractMp1Seg0(const BC250_IP_TABLE *Table, uint32_t *OutSeg0Dw)
{
    const BC250_IP_BLOCK *block = 0;
    uint32_t seg = 0u;
    uint32_t ver;

    if (OutSeg0Dw != 0) {
        *OutSeg0Dw = 0u;
    }
    if (Table == 0 || OutSeg0Dw == 0) {
        return 0;
    }
    if (!Bc250PhxIpFindUniquePresentDie0(Table, (uint16_t)NAGI_PHX_HWID_MP1, 0u, &block)) {
        return 0;
    }
    ver = block->Version & 0xFFFFFF00u;
    if (ver == BC250_IP_VERSION(13, 0, 4)) {
        if (!Bc250PhxIpExtractBase(Table, (uint16_t)NAGI_PHX_HWID_MP1, 0u, 2u, 1u, &seg)) {
            return 0;
        }
    } else if (ver == BC250_IP_VERSION(13, 0, 5)) {
        if (!Bc250PhxIpExtractBase(Table, (uint16_t)NAGI_PHX_HWID_MP1, 0u, 1u, 0u, &seg)) {
            return 0;
        }
    } else {
        return 0;
    }
    if (seg == 0u) {
        return 0;
    }
    *OutSeg0Dw = seg;
    return 1;
}

/* ---- Bounds-Checked Register Offset Helpers ------------------------------- */

BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314SegRegOffset(uint32_t SegBaseDw,
                           uint32_t RegOffset,
                           uint32_t Bar5Dwords,
                           uint32_t *OutDwordOffset)
{
    uint64_t off;

    if (OutDwordOffset != 0) {
        *OutDwordOffset = 0u;
    }
    if (OutDwordOffset == 0 || Bar5Dwords == 0u) {
        return 0;
    }
    off = (uint64_t)SegBaseDw + (uint64_t)RegOffset;
    if (off >= (uint64_t)Bar5Dwords) {
        return 0;
    }
    *OutDwordOffset = (uint32_t)off;
    return 1;
}

BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314OtgRegOffset(uint32_t DmuSeg2Dw,
                           uint32_t OtgIndex,
                           uint32_t Reg0Offset,
                           uint32_t Bar5Dwords,
                           uint32_t *OutDwordOffset)
{
    uint64_t off;

    if (OutDwordOffset != 0) {
        *OutDwordOffset = 0u;
    }
    if (OutDwordOffset == 0 || OtgIndex >= BC250_PHX_DCN314_OTG_COUNT || Bar5Dwords == 0u) {
        return 0;
    }
    off = (uint64_t)DmuSeg2Dw +
          (uint64_t)Reg0Offset +
          ((uint64_t)OtgIndex * (uint64_t)BC250_PHX_DCN314_OTG_STRIDE);
    if (off >= (uint64_t)Bar5Dwords) {
        return 0;
    }
    *OutDwordOffset = (uint32_t)off;
    return 1;
}

/* ---- Pure-C Hardware Decoders & Validators -------------------------------- */

/* Decode paired EARLIEST_INUSE_HIGH / LOW / HIGH reads with stable VMID verification.
 * Requires Hi1 == Hi2 AND ((Hi1 >> 28) & 0xF) == ExpectedVmid.
 * Returns 1 and writes 48-bit GPU MC address on success; 0 otherwise. */
BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314DecodeEarliestInuse(uint32_t Hi1,
                                  uint32_t Lo,
                                  uint32_t Hi2,
                                  uint32_t ExpectedVmid,
                                  uint64_t *OutMcAddr)
{
    uint32_t vmid;

    if (OutMcAddr != 0) {
        *OutMcAddr = 0ULL;
    }
    if (OutMcAddr == 0 || ExpectedVmid > 0xFu) {
        return 0;
    }
    if (Hi1 != Hi2) {
        return 0;
    }
    vmid = (Hi1 >> BC250_PHX_DCN314_EARLIEST_INUSE_VMID_SHIFT) &
           BC250_PHX_DCN314_EARLIEST_INUSE_VMID_MASK;
    if (vmid != ExpectedVmid) {
        return 0;
    }
    *OutMcAddr = (((uint64_t)(Hi1 & BC250_PHX_DCN314_EARLIEST_INUSE_ADDR_HIGH_MASK)) << 32) |
                 (((uint64_t)Lo) & ~0xFFULL);
    return 1;
}

/* Construct OTG0_OTG_GLOBAL_SYNC_STATUS write value:
 * explicitly zeroes all 4 W1C clear bits (0x10, 0x400, 0x10000, 0x400000),
 * sets ONLY 0x10000 (VUPDATE_NO_LOCK_EVENT_CLEAR), and sets or clears 0x1000
 * (VUPDATE_NO_LOCK_INT_EN) according to EnableVupdateNoLock. */
BC250_PHX_DCN314_INLINE uint32_t
Bc250PhxDcn314VsyncAckValue(uint32_t RawVal, int EnableVupdateNoLock)
{
    uint32_t val;

    val = RawVal & ~BC250_PHX_DCN314_GSS_ALL_W1C_CLEAR_MASK;
    if (EnableVupdateNoLock != 0) {
        val |= BC250_PHX_DCN314_GSS_VUPDATE_NO_LOCK_INT_EN;
    } else {
        val &= ~BC250_PHX_DCN314_GSS_VUPDATE_NO_LOCK_INT_EN;
    }
    val |= BC250_PHX_DCN314_GSS_VUPDATE_NO_LOCK_EVENT_CLEAR;
    return val;
}

/* Verify OPP DPG0 black-blank or video-mode state:
 * implements opp2_dpg_is_blanked (DPG_EN==1 && DPG_DOUBLE_BUFFER_PENDING==0)
 * plus explicit Nagi checks on DPG_MODE, DPG_DIMENSIONS, and DPG_COLOUR_* == 0.
 * Returns 1 when hardware readback matches WantBlank, 0 otherwise. */
BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314VerifyDpgBlank(uint32_t DpgControl,
                             uint32_t DpgStatus,
                             uint32_t DpgDimensions,
                             uint32_t DpgR,
                             uint32_t DpgG,
                             uint32_t DpgB,
                             uint32_t Width,
                             uint32_t Height,
                             int WantBlank)
{
    uint32_t dpgEn;
    uint32_t dbufPending;
    uint32_t mode;
    uint32_t dimW;
    uint32_t dimH;

    dpgEn = DpgControl & BC250_PHX_DCN314_DPG_CONTROL_EN_MASK;
    dbufPending = DpgStatus & BC250_PHX_DCN314_DPG_STATUS_DBUF_PENDING_MASK;

    if (dbufPending != 0u) {
        return 0;
    }

    if (WantBlank == 0) {
        return (dpgEn == 0u) ? 1 : 0;
    }

    if (dpgEn != 1u || Width == 0u || Height == 0u) {
        return 0;
    }
    mode = (DpgControl & BC250_PHX_DCN314_DPG_CONTROL_MODE_MASK) >>
           BC250_PHX_DCN314_DPG_CONTROL_MODE_SHIFT;
    if (mode != BC250_PHX_DCN314_DPG_MODE_SOLID_HORIZONTALBARS) {
        return 0;
    }
    dimH = (DpgDimensions & BC250_PHX_DCN314_DPG_DIM_HEIGHT_MASK) >>
           BC250_PHX_DCN314_DPG_DIM_HEIGHT_SHIFT;
    dimW = (DpgDimensions & BC250_PHX_DCN314_DPG_DIM_WIDTH_MASK) >>
           BC250_PHX_DCN314_DPG_DIM_WIDTH_SHIFT;
    if (dimW != Width || dimH != Height) {
        return 0;
    }
    if (DpgR != 0u || DpgG != 0u || DpgB != 0u) {
        return 0;
    }
    return 1;
}

/* Evaluate MP1 VBIOSSMC response strictly from C2PMSG_91 (ignoring C2PMSG_83).
 * Returns 1 ONLY when C2pmsg91 == VBIOSSMC_Result_OK (0x1u). */
BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314EvalSmuResponse(uint32_t C2pmsg91, uint32_t C2pmsg83)
{
    (void)C2pmsg83;
    return (C2pmsg91 == BC250_PHX_VBIOSSMC_RESULT_OK) ? 1 : 0;
}

/* Decode OTG0 timing registers into complete active/total/blank/sync/polarity values.
 * Polarity matches Linux optc1_program_timing (dcn10_optc.c:216,254):
 * OTG_*_SYNC_A_POL == 0 -> positive polarity (HSyncPos/VSyncPos == 1).
 * Returns 1 on valid active timing, 0 otherwise. */
BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314DecodeOtgTiming(const BC250_PHX_DCN314_OTG_REGS *Regs,
                              BC250_PHX_DCN314_OTG_TIMING *Out)
{
    uint32_t masterEn;
    uint32_t hTotal;
    uint32_t vTotal;
    uint32_t hBlankStart;
    uint32_t hBlankEnd;
    uint32_t vBlankStart;
    uint32_t vBlankEnd;
    uint32_t hActive;
    uint32_t vActive;
    uint32_t hBlank;
    uint32_t vBlank;
    uint32_t hSyncStart;
    uint32_t hSyncEnd;
    uint32_t vSyncStart;
    uint32_t vSyncEnd;
    uint32_t hSyncWidth;
    uint32_t vSyncWidth;
    uint32_t hSyncOffset;
    uint32_t vSyncOffset;
    uint32_t hSyncPos;
    uint32_t vSyncPos;

    if (Out != 0) {
        Bc250PhxDcn314ZeroBytes(Out, sizeof(*Out));
    }
    if (Regs == 0 || Out == 0) {
        return 0;
    }

    masterEn = ((Regs->OtgControl & BC250_PHX_DCN314_OTG_CONTROL_MASTER_EN_MASK) != 0u) ? 1u : 0u;
    hTotal = (Regs->HTotal & BC250_PHX_DCN314_OTG_H_TOTAL_MASK) + 1u;
    vTotal = (Regs->VTotal & BC250_PHX_DCN314_OTG_V_TOTAL_MASK) + 1u;

    hBlankStart = (Regs->HBlankStartEnd & BC250_PHX_DCN314_OTG_H_BLANK_START_MASK) >>
                  BC250_PHX_DCN314_OTG_H_BLANK_START_SHIFT;
    hBlankEnd = (Regs->HBlankStartEnd & BC250_PHX_DCN314_OTG_H_BLANK_END_MASK) >>
                BC250_PHX_DCN314_OTG_H_BLANK_END_SHIFT;
    vBlankStart = (Regs->VBlankStartEnd & BC250_PHX_DCN314_OTG_V_BLANK_START_MASK) >>
                  BC250_PHX_DCN314_OTG_V_BLANK_START_SHIFT;
    vBlankEnd = (Regs->VBlankStartEnd & BC250_PHX_DCN314_OTG_V_BLANK_END_MASK) >>
                BC250_PHX_DCN314_OTG_V_BLANK_END_SHIFT;

    if (masterEn == 0u || hTotal <= 1u || vTotal <= 1u) {
        return 0;
    }
    if (hBlankStart >= hTotal || hBlankEnd >= hBlankStart) {
        return 0;
    }
    if (vBlankStart >= vTotal || vBlankEnd >= vBlankStart) {
        return 0;
    }

    hActive = hBlankStart - hBlankEnd;
    vActive = vBlankStart - vBlankEnd;
    if (hActive == 0u || vActive == 0u) {
        return 0;
    }
    hBlank = hTotal - hActive;
    vBlank = vTotal - vActive;

    hSyncStart = (Regs->HSyncA & BC250_PHX_DCN314_OTG_H_SYNC_A_START_MASK) >>
                 BC250_PHX_DCN314_OTG_H_SYNC_A_START_SHIFT;
    hSyncEnd = (Regs->HSyncA & BC250_PHX_DCN314_OTG_H_SYNC_A_END_MASK) >>
               BC250_PHX_DCN314_OTG_H_SYNC_A_END_SHIFT;
    vSyncStart = (Regs->VSyncA & BC250_PHX_DCN314_OTG_V_SYNC_A_START_MASK) >>
                 BC250_PHX_DCN314_OTG_V_SYNC_A_START_SHIFT;
    vSyncEnd = (Regs->VSyncA & BC250_PHX_DCN314_OTG_V_SYNC_A_END_MASK) >>
               BC250_PHX_DCN314_OTG_V_SYNC_A_END_SHIFT;

    if (hSyncEnd <= hSyncStart || hSyncEnd > hTotal) {
        return 0;
    }
    if (vSyncEnd <= vSyncStart || vSyncEnd > vTotal) {
        return 0;
    }

    hSyncWidth = hSyncEnd - hSyncStart;
    vSyncWidth = vSyncEnd - vSyncStart;
    hSyncOffset = (hSyncStart >= hBlankStart)
                      ? (hSyncStart - hBlankStart)
                      : ((hTotal - hBlankStart) + hSyncStart);
    vSyncOffset = (vSyncStart >= vBlankStart)
                      ? (vSyncStart - vBlankStart)
                      : ((vTotal - vBlankStart) + vSyncStart);

    if (hSyncOffset > hBlank || hSyncWidth > (hBlank - hSyncOffset)) {
        return 0;
    }
    if (vSyncOffset > vBlank || vSyncWidth > (vBlank - vSyncOffset)) {
        return 0;
    }

    hSyncPos = ((Regs->HSyncACntl & BC250_PHX_DCN314_OTG_H_SYNC_A_POL_MASK) == 0u) ? 1u : 0u;
    vSyncPos = ((Regs->VSyncACntl & BC250_PHX_DCN314_OTG_V_SYNC_A_POL_MASK) == 0u) ? 1u : 0u;

    Out->MasterEnabled = masterEn;
    Out->HActive = hActive;
    Out->VActive = vActive;
    Out->HTotal = hTotal;
    Out->VTotal = vTotal;
    Out->HBlank = hBlank;
    Out->VBlank = vBlank;
    Out->HSyncOffset = hSyncOffset;
    Out->HSyncWidth = hSyncWidth;
    Out->VSyncOffset = vSyncOffset;
    Out->VSyncWidth = vSyncWidth;
    Out->HSyncPos = hSyncPos;
    Out->VSyncPos = vSyncPos;
    return 1;
}

/* Linux v7.3 dcn30_hubp.c, hubp3_clear_tiling, SURFACE_CONTROL only.
 * A linear plane does not use either independent block selector, including
 * chroma. Keep all other bits. Never use this to admit a compressed plane. */
BC250_PHX_DCN314_INLINE uint32_t
Bc250PhxDcn314LinearSurfaceControl(uint32_t Control)
{
    return Control & ~(BC250_PHX_DCN314_SURFACE_CONTROL_PRIMARY_DCC_EN |
                       BC250_PHX_DCN314_SURFACE_CONTROL_PRI_DCC_IND_BLK |
                       BC250_PHX_DCN314_SURFACE_CONTROL_PRI_DCC_IND_BLK_C |
                       BC250_PHX_DCN314_SURFACE_CONTROL_SECONDARY_DCC_EN |
                       BC250_PHX_DCN314_SURFACE_CONTROL_SEC_DCC_IND_BLK |
                       BC250_PHX_DCN314_SURFACE_CONTROL_SEC_DCC_IND_BLK_C);
}

/* Only the previous primary address will be reused. A stale, nonzero
 * metadata address is inert with both DCC enables clear. Changing surface
 * flags cannot convert a protected primary into a plain framebuffer. */
BC250_PHX_DCN314_INLINE uint32_t
Bc250PhxDcn314CheckInheritedSurface(uint32_t Control)
{
    if ((Control & (BC250_PHX_DCN314_SURFACE_CONTROL_PRIMARY_DCC_EN |
                    BC250_PHX_DCN314_SURFACE_CONTROL_SECONDARY_DCC_EN)) != 0u) {
        return BC250_PHX_DCN314_PF_ERR_DCC_ENABLED;
    }
    if ((Control & (BC250_PHX_DCN314_SURFACE_CONTROL_PRIMARY_TMZ |
                    BC250_PHX_DCN314_SURFACE_CONTROL_PRIMARY_META_TMZ)) != 0u) {
        return BC250_PHX_DCN314_PF_ERR_PRIMARY_TMZ;
    }
    return BC250_PHX_DCN314_PF_OK;
}

/* Full 4-pipe H1 GOP fetch-range validator.
 * Checks all 4 pipes (pipe 0 active, pipes 1..3 blanked/disabled & OTG off, all
 * cursors disabled), pipe 0 PRI_VIEWPORT_START / DIMENSION, SURFACE_CONFIG
 * (32-bit pixel format, rotation == 0, mirror == 0), SURFACE_CONTROL (DCC == 0),
 * TILING_CONFIG (linear swizzle in strict mode), VMID == 0, DCN_VM_FB_LOCATION
 * consistency, and overflow-checked fetch span covering BOTH PRIMARY and
 * EARLIEST_INUSE inside [VramMcBase, VramMcBase + VramLength).
 * Always populates decoded fields in *Out; returns 1 iff Valid == 1, else 0. */
BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314DecodePreflight(const BC250_PHX_DCN314_PREFLIGHT_IN *In,
                              uint64_t VramMcBase,
                              uint64_t VramLength,
                              uint32_t Flags,
                              BC250_PHX_DCN314_PREFLIGHT_OUT *Out)
{
    uint32_t i;
    const BC250_PHX_DCN314_PREFLIGHT_PIPE *p0;
    uint32_t blankEn;
    uint32_t inBlank;
    uint32_t noOutstanding;
    uint32_t otgEn;
    uint32_t pixelFmt;
    uint32_t rotation;
    uint32_t hMirror;
    uint32_t swMode;
    uint32_t dccEn;
    uint32_t vmid;
    uint32_t flipPending;
    uint32_t xStart;
    uint32_t yStart;
    uint32_t width;
    uint32_t height;
    uint32_t rawPitch;
    uint32_t pitchPixels;
    uint32_t bpp;
    uint64_t vramEnd;
    uint64_t fbLocBase;
    uint64_t fbLocTopEnd;
    uint64_t fbOffset;
    uint64_t totalRows;
    uint64_t pitchBytes64;
    uint64_t rawSpanBytes;
    uint64_t alignedSpanBytes;
    uint64_t priAddr;
    uint64_t inuseAddr;

    if (Out != 0) {
        Bc250PhxDcn314ZeroBytes(Out, sizeof(*Out));
    }
    if (In == 0 || Out == 0 || VramLength == 0ULL ||
        VramMcBase > ((~(uint64_t)0ULL) - VramLength)) {
        if (Out != 0) {
            Out->Reason = BC250_PHX_DCN314_PF_ERR_ARGS;
        }
        return 0;
    }
    vramEnd = VramMcBase + VramLength;

    /* Decode DCN_VM_FB_LOCATION_* (24-bit [47:24] units). */
    fbLocBase = ((uint64_t)(In->VmFbLocationBase & BC250_PHX_DCN314_VM_FB_LOCATION_BASE_MASK)) << 24;
    fbLocTopEnd = (((uint64_t)(In->VmFbLocationTop & BC250_PHX_DCN314_VM_FB_LOCATION_TOP_MASK)) + 1ULL) << 24;
    fbOffset = ((uint64_t)(In->VmFbOffset & BC250_PHX_DCN314_VM_FB_OFFSET_MASK)) << 24;

    Out->FbLocBaseAddr = fbLocBase;
    Out->FbLocTopEndAddr = fbLocTopEnd;
    Out->FbOffsetAddr = fbOffset;

    /* Decode pipe 0 fields first so diagnostics always see decoded geometry. */
    p0 = &In->Pipes[0];
    pixelFmt = p0->SurfaceConfig & BC250_PHX_DCN314_SURFACE_CONFIG_PIXEL_FMT_MASK;
    rotation = (p0->SurfaceConfig & BC250_PHX_DCN314_SURFACE_CONFIG_ROTATION_MASK) >>
               BC250_PHX_DCN314_SURFACE_CONFIG_ROTATION_SHIFT;
    hMirror = ((p0->SurfaceConfig & BC250_PHX_DCN314_SURFACE_CONFIG_H_MIRROR_EN_MASK) != 0u) ? 1u : 0u;
    swMode = p0->TilingConfig & BC250_PHX_DCN314_TILING_CONFIG_SW_MODE_MASK;
    dccEn = ((p0->SurfaceControl & BC250_PHX_DCN314_SURFACE_CONTROL_PRIMARY_DCC_EN) != 0u) ? 1u : 0u;
    vmid = (p0->VmidSettings0 & BC250_PHX_DCN314_VMID_SETTINGS_0_VMID_MASK) >>
           BC250_PHX_DCN314_VMID_SETTINGS_0_VMID_SHIFT;
    flipPending = ((p0->FlipControl & BC250_PHX_DCN314_FLIP_CONTROL_FLIP_PENDING) != 0u) ? 1u : 0u;
    xStart = (p0->ViewportStart & BC250_PHX_DCN314_VIEWPORT_X_START_MASK) >>
             BC250_PHX_DCN314_VIEWPORT_X_START_SHIFT;
    yStart = (p0->ViewportStart & BC250_PHX_DCN314_VIEWPORT_Y_START_MASK) >>
             BC250_PHX_DCN314_VIEWPORT_Y_START_SHIFT;
    width = p0->ViewportDim & BC250_PHX_DCN314_VIEWPORT_WIDTH_MASK;
    height = (p0->ViewportDim >> BC250_PHX_DCN314_VIEWPORT_HEIGHT_SHIFT) &
             BC250_PHX_DCN314_VIEWPORT_HEIGHT_MASK;
    rawPitch = p0->SurfacePitch & BC250_PHX_DCN314_SURFACE_PITCH_MASK;
    pitchPixels = rawPitch + 1u;
    bpp = (pixelFmt == BC250_PHX_DCN314_PIXEL_FMT_ARGB8888 ||
           pixelFmt == BC250_PHX_DCN314_PIXEL_FMT_ARGB2101010) ? 4u : 0u;
    priAddr = (((uint64_t)(p0->PrimaryAddrHi & BC250_PHX_DCN314_PRI_ADDR_HIGH_MASK)) << 32) |
              (((uint64_t)p0->PrimaryAddrLo) & ~0xFFULL);

    Out->PixelFormat = pixelFmt;
    Out->BytesPerPixel = bpp;
    Out->Rotation = rotation;
    Out->HMirror = hMirror;
    Out->SwMode = swMode;
    Out->DccEnabled = dccEn;
    Out->Vmid = vmid;
    Out->ViewportXStart = xStart;
    Out->ViewportYStart = yStart;
    Out->Width = width;
    Out->Height = height;
    Out->PitchPixels = pitchPixels;
    Out->PitchBytes = (bpp != 0u && pitchPixels <= (0xFFFFFFFFu / bpp)) ? (pitchPixels * bpp) : 0u;
    Out->PrimaryAddr = priAddr;

    /* 1. Pipe 0 must be actively scanning out (not blanked, OTG0 master enabled)
     *    and routed directly to VTG/OTG 0 (HUBP_VTG_SEL == 0). */
    blankEn = ((p0->DchubpCntl & BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) != 0u) ? 1u : 0u;
    otgEn = ((p0->OtgControl & BC250_PHX_DCN314_OTG_CONTROL_MASTER_EN_MASK) != 0u) ? 1u : 0u;
    if (blankEn != 0u || otgEn == 0u) {
        Out->Reason = BC250_PHX_DCN314_PF_ERR_PIPE0_INACTIVE;
        Out->FailingPipe = 0u;
        return 0;
    }
    if (((p0->DchubpCntl & BC250_PHX_DCN314_DCHUBP_CNTL_VTG_SEL_MASK) >>
         BC250_PHX_DCN314_DCHUBP_CNTL_VTG_SEL_SHIFT) != 0u) {
        Out->Reason = BC250_PHX_DCN314_PF_ERR_VTG_SEL;
        Out->FailingPipe = 0u;
        return 0;
    }

    /* 2. Pipes 1..3 must be completely idle/blanked with OTG disabled. */
    for (i = 1u; i < BC250_PHX_DCN314_HUBP_COUNT; i++) {
        const BC250_PHX_DCN314_PREFLIGHT_PIPE *pi = &In->Pipes[i];
        blankEn = ((pi->DchubpCntl & BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) != 0u) ? 1u : 0u;
        inBlank = ((pi->DchubpCntl & BC250_PHX_DCN314_DCHUBP_CNTL_IN_BLANK) != 0u) ? 1u : 0u;
        noOutstanding = ((pi->DchubpCntl & BC250_PHX_DCN314_DCHUBP_CNTL_NO_OUTSTANDING_REQ) != 0u) ? 1u : 0u;
        otgEn = ((pi->OtgControl & BC250_PHX_DCN314_OTG_CONTROL_MASTER_EN_MASK) != 0u) ? 1u : 0u;
        if (blankEn == 0u || inBlank == 0u || noOutstanding == 0u || otgEn != 0u) {
            Out->Reason = BC250_PHX_DCN314_PF_ERR_OTHER_PIPE_ACTIVE;
            Out->FailingPipe = i;
            return 0;
        }
    }

    /* 3. No hardware cursor fetches may be active on any pipe 0..3. */
    for (i = 0u; i < BC250_PHX_DCN314_HUBP_COUNT; i++) {
        if ((In->Pipes[i].CursorControl & BC250_PHX_DCN314_CURSOR_CONTROL_ENABLE_MASK) != 0u) {
            Out->Reason = BC250_PHX_DCN314_PF_ERR_CURSOR_ACTIVE;
            Out->FailingPipe = i;
            return 0;
        }
    }

    /* 4. Pipe 0 surface config: 32-bit RGB format, rotation == 0, mirror == 0. */
    if (bpp != 4u) {
        Out->Reason = BC250_PHX_DCN314_PF_ERR_FORMAT;
        Out->FailingPipe = 0u;
        return 0;
    }
    if (rotation != 0u || hMirror != 0u) {
        Out->Reason = BC250_PHX_DCN314_PF_ERR_ROTATION_OR_MIRROR;
        Out->FailingPipe = 0u;
        return 0;
    }

    /* 5. Linear tiling check when STRICT_LINEAR is requested. */
    if ((Flags & BC250_PHX_DCN314_PREFLIGHT_STRICT_LINEAR) != 0u && swMode != 0u) {
        Out->Reason = BC250_PHX_DCN314_PF_ERR_TILING;
        Out->FailingPipe = 0u;
        return 0;
    }

    /* 6. Reuse an uncompressed, unprotected primary only. */
    Out->Reason = Bc250PhxDcn314CheckInheritedSurface(p0->SurfaceControl);
    if (Out->Reason != BC250_PHX_DCN314_PF_OK) {
        Out->FailingPipe = 0u;
        return 0;
    }

    /* 7. VMID must be 0 and no flip pending at preflight snapshot. */
    if (vmid != 0u) {
        Out->Reason = BC250_PHX_DCN314_PF_ERR_VMID;
        Out->FailingPipe = 0u;
        return 0;
    }
    if (flipPending != 0u) {
        Out->Reason = BC250_PHX_DCN314_PF_ERR_FLIP_PENDING;
        Out->FailingPipe = 0u;
        return 0;
    }

    /* 8. Viewport & pitch checks. */
    if (width == 0u || height == 0u) {
        Out->Reason = BC250_PHX_DCN314_PF_ERR_VIEWPORT;
        Out->FailingPipe = 0u;
        return 0;
    }
    if (In->ExpectedWidth != 0u && width != In->ExpectedWidth) {
        Out->Reason = BC250_PHX_DCN314_PF_ERR_VIEWPORT;
        Out->FailingPipe = 0u;
        return 0;
    }
    if (In->ExpectedHeight != 0u && height != In->ExpectedHeight) {
        Out->Reason = BC250_PHX_DCN314_PF_ERR_VIEWPORT;
        Out->FailingPipe = 0u;
        return 0;
    }
    if (pitchPixels < width || xStart > (pitchPixels - width)) {
        Out->Reason = BC250_PHX_DCN314_PF_ERR_PITCH;
        Out->FailingPipe = 0u;
        return 0;
    }

    /* 9. Overflow-checked byte span: pitch_pixels * (y_start + height) * bpp, 4 KiB rounded. */
    totalRows = (uint64_t)yStart + (uint64_t)height;
    pitchBytes64 = (uint64_t)pitchPixels * (uint64_t)bpp;
    if (totalRows == 0ULL || pitchBytes64 == 0ULL ||
        totalRows > (((~(uint64_t)0ULL) - 4095ULL) / pitchBytes64)) {
        Out->Reason = BC250_PHX_DCN314_PF_ERR_OVERFLOW;
        Out->FailingPipe = 0u;
        return 0;
    }
    rawSpanBytes = pitchBytes64 * totalRows;
    alignedSpanBytes = (rawSpanBytes + 4095ULL) & ~4095ULL;
    Out->FetchSpanBytes = alignedSpanBytes;

    /* 10. DCN_VM_FB_LOCATION_BASE/TOP consistency check with [VramMcBase, VramMcBase + VramLength). */
    if ((Flags & BC250_PHX_DCN314_PREFLIGHT_CHECK_FB_LOC) != 0u) {
        if (fbLocTopEnd <= fbLocBase ||
            fbLocBase > VramMcBase ||
            fbLocTopEnd < vramEnd) {
            Out->Reason = BC250_PHX_DCN314_PF_ERR_FB_LOCATION;
            Out->FailingPipe = 0u;
            return 0;
        }
    }

    /* 11. PRIMARY address bounds check inside [VramMcBase, VramMcBase + VramLength). */
    if (priAddr < VramMcBase || priAddr >= vramEnd ||
        alignedSpanBytes > (vramEnd - priAddr)) {
        Out->Reason = BC250_PHX_DCN314_PF_ERR_PRIMARY_BOUNDS;
        Out->FailingPipe = 0u;
        return 0;
    }

    /* 12. Paired EARLIEST_INUSE decode with stable VMID == 0 and bounds check. */
    inuseAddr = 0ULL;
    if (!Bc250PhxDcn314DecodeEarliestInuse(p0->EarliestInuseHi1,
                                           p0->EarliestInuseLo,
                                           p0->EarliestInuseHi2,
                                           0u,
                                           &inuseAddr)) {
        Out->Reason = BC250_PHX_DCN314_PF_ERR_INUSE_UNSTABLE_OR_VMID;
        Out->FailingPipe = 0u;
        return 0;
    }
    Out->EarliestInuseAddr = inuseAddr;

    if (inuseAddr < VramMcBase || inuseAddr >= vramEnd ||
        alignedSpanBytes > (vramEnd - inuseAddr)) {
        Out->Reason = BC250_PHX_DCN314_PF_ERR_INUSE_BOUNDS;
        Out->FailingPipe = 0u;
        return 0;
    }

    Out->Valid = 1u;
    Out->Reason = BC250_PHX_DCN314_PF_OK;
    return 1;
}

/* ---- eDP Backlight PWM Duty Helpers (dce_panel_cntl.c / dcn301_panel_cntl.c) */

/* Convert Windows brightness level [0..100] to 16-bit BL_ACTIVE_INT_FRAC_CNT
 * respecting BL_PWM_PERIOD_BITCNT (0 => 16) and BL_PWM_FRACTIONAL_EN.
 * Level 0 returns 0 duty; active levels 1..100 clamp to [min_step..full_scale]. */
BC250_PHX_DCN314_INLINE uint32_t
Bc250PhxDcn314PwmLevelToDuty(uint32_t Level0to100,
                             uint32_t PeriodCntl,
                             uint32_t PwmCntl)
{
    uint32_t bitCnt;
    uint32_t periodMask;
    uint32_t period;
    uint32_t shift;
    uint32_t fracEn;
    uint32_t fullScale;
    uint32_t duty;

    bitCnt = (PeriodCntl & BC250_PHX_DCN314_BL_PWM_PERIOD_BITCNT_MASK) >>
             BC250_PHX_DCN314_BL_PWM_PERIOD_BITCNT_SHIFT;
    if (bitCnt == 0u) {
        bitCnt = 16u;
    }
    periodMask = (1u << bitCnt) - 1u;
    period = (PeriodCntl & BC250_PHX_DCN314_BL_PWM_PERIOD_MASK) & periodMask;
    if (period == 0u || Level0to100 == 0u) {
        return 0u;
    }
    if (Level0to100 > 100u) {
        Level0to100 = 100u;
    }

    shift = 16u - bitCnt;
    fracEn = ((PwmCntl & BC250_PHX_DCN314_BL_PWM_FRACTIONAL_EN_MASK) != 0u) ? 1u : 0u;
    fullScale = period << shift;
    if (fullScale > 0xFFFFu) {
        fullScale = 0xFFFFu;
    }

    if (fracEn != 0u) {
        duty = (uint32_t)((((uint64_t)Level0to100 * (uint64_t)fullScale) + 50ULL) / 100ULL);
        if (duty == 0u) {
            duty = 1u;
        }
        if (duty > fullScale) {
            duty = fullScale;
        }
    } else {
        uint32_t intDuty = (uint32_t)((((uint64_t)Level0to100 * (uint64_t)period) + 50ULL) / 100ULL);
        if (intDuty == 0u) {
            intDuty = 1u;
        }
        if (intDuty > period) {
            intDuty = period;
        }
        duty = (intDuty << shift) & 0xFFFFu;
    }
    return duty & BC250_PHX_DCN314_BL_ACTIVE_INT_FRAC_CNT_MASK;
}

/* Convert hardware PWRSEQ0_BL_PWM_CNTL + PWRSEQ0_BL_PWM_PERIOD_CNTL back to
 * Windows brightness level [0..100]. */
BC250_PHX_DCN314_INLINE uint32_t
Bc250PhxDcn314PwmDutyToLevel(uint32_t PwmCntl,
                             uint32_t PeriodCntl)
{
    uint32_t bitCnt;
    uint32_t periodMask;
    uint32_t period;
    uint32_t shift;
    uint32_t fullScale;
    uint32_t pwm;
    uint32_t level;

    bitCnt = (PeriodCntl & BC250_PHX_DCN314_BL_PWM_PERIOD_BITCNT_MASK) >>
             BC250_PHX_DCN314_BL_PWM_PERIOD_BITCNT_SHIFT;
    if (bitCnt == 0u) {
        bitCnt = 16u;
    }
    periodMask = (1u << bitCnt) - 1u;
    period = (PeriodCntl & BC250_PHX_DCN314_BL_PWM_PERIOD_MASK) & periodMask;
    if (period == 0u) {
        return 0u;
    }

    shift = 16u - bitCnt;
    fullScale = period << shift;
    if (fullScale == 0u) {
        return 0u;
    }
    if (fullScale > 0xFFFFu) {
        fullScale = 0xFFFFu;
    }

    pwm = PwmCntl & BC250_PHX_DCN314_BL_ACTIVE_INT_FRAC_CNT_MASK;
    if ((PwmCntl & BC250_PHX_DCN314_BL_PWM_FRACTIONAL_EN_MASK) == 0u) {
        pwm &= (periodMask << shift);
    }
    if (pwm >= fullScale) {
        return 100u;
    }

    level = (uint32_t)((((uint64_t)pwm * 100ULL) + ((uint64_t)fullScale / 2ULL)) /
                       (uint64_t)fullScale);
    return (level > 100u) ? 100u : level;
}

/* ---- Seamless VTotal-Only Refresh Switch Validation & OTG V-Encoding ------ */

/* Decode DCN 3.1.4 DP_DTO0 pixel clock in Hz.
 *
 * AMD DC programs DP_DTO0_PHASE = actual_pix_clk_hz and DP_DTO0_MODULO =
 * dp_dto_source_clock_hz (which is dprefclk_hz downspread by ~0.375%-0.5% SSC,
 * e.g. 598,875,000 Hz on Phoenix DCN 3.1.4, vs GOP's nominal 600,000,000 Hz).
 * Multiplying by nominal 600 MHz when MODULO already carries the SSC-adjusted
 * reference inflates the computed clock by ~1.3-3.5 MHz and falsely rejects
 * EDID VTotal refresh partners. When MODULO sits within [-2%, +1%] of nominal
 * DPREFCLK (Hz or kHz), PHASE directly encodes the actual pixel clock.
 *
 * Returns 1 and writes *OutPixelHz iff DP_DTO0 is active and within [10 MHz, 2 GHz]. */
BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314DecodeDpDtoPixelHz(uint32_t PixelRateCntl,
                                 uint32_t DpDtoPhase,
                                 uint32_t DpDtoModulo,
                                 uint32_t NominalDprefclkKhz,
                                 uint64_t *OutPixelHz)
{
    uint32_t dtoSrc;
    uint32_t refKhz;
    uint64_t refHz;
    uint64_t candidate;

    if (OutPixelHz != 0) {
        *OutPixelHz = 0ULL;
    }
    if (OutPixelHz == 0 ||
        (PixelRateCntl & BC250_PHX_DCN314_PIXRATE_DP_DTO0_EN) == 0u ||
        DpDtoPhase == 0u || DpDtoModulo == 0u) {
        return 0;
    }
    /* If PIPE0_DTO_SRC_SEL == 2 (DTBCLK) with DTBCLK_DTO0 enabled, DP_DTO0 is not driving OTG0. */
    dtoSrc = (PixelRateCntl & BC250_PHX_DCN314_PIXRATE_PIPE0_DTO_SRC_MASK) >>
             BC250_PHX_DCN314_PIXRATE_PIPE0_DTO_SRC_SHIFT;
    if (dtoSrc == 2u && (PixelRateCntl & BC250_PHX_DCN314_PIXRATE_DTBCLK_DTO0_EN) != 0u) {
        return 0;
    }

    refKhz = (NominalDprefclkKhz != 0u)
                 ? NominalDprefclkKhz
                 : BC250_PHX_DCN314_DEFAULT_DPREFCLK_KHZ;
    if (refKhz < 10000u || refKhz > 2000000u) {
        return 0;
    }
    refHz = (uint64_t)refKhz * 1000ULL;

    if ((uint64_t)DpDtoModulo >= (refHz - ((refHz * 2ULL) / 100ULL)) &&
        (uint64_t)DpDtoModulo <= (refHz + (refHz / 100ULL))) {
        candidate = (uint64_t)DpDtoPhase;
    } else if (DpDtoModulo >= (refKhz - ((refKhz * 2u) / 100u)) &&
               DpDtoModulo <= (refKhz + (refKhz / 100u))) {
        candidate = (uint64_t)DpDtoPhase * 1000ULL;
    } else {
        candidate = (((uint64_t)DpDtoPhase * refHz) + ((uint64_t)DpDtoModulo / 2ULL)) /
                    (uint64_t)DpDtoModulo;
    }

    if (candidate < 10000000ULL || candidate > 2000000000ULL) {
        return 0;
    }
    *OutPixelHz = candidate;
    return 1;
}

/* Corroborate an inherited OTG0 timing against an EDID target timing with identical
 * (HActive, VActive, HTotal, VTotal). Accepts the canonical EDID pixel clock when:
 *   - DP_DTO0 was not active (!UsedDto, e.g. DTBCLK/SYMCLK drove OTG0), OR
 *   - RawPixelHz matches edidHz, edidHz/2, or edidHz/4 within +-2% (covering SSC
 *     downspread, rounding, and DCN314 OTG_PIXEL_RATE_DIV / DTBCLK 1/2 or 1/4 dividers).
 * Returns 1 and writes *OutPixelHz = EdidPixelKhz * 1000 on match, 0 otherwise. */
BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314ResolveEdidBasePixelHz(const BC250_PHX_DCN314_OTG_TIMING *Otg,
                                     uint64_t RawPixelHz,
                                     int UsedDto,
                                     uint32_t EdidHActive,
                                     uint32_t EdidVActive,
                                     uint32_t EdidHTotal,
                                     uint32_t EdidVTotal,
                                     uint32_t EdidPixelKhz,
                                     uint64_t *OutPixelHz)
{
    uint64_t edidHz;
    uint32_t div;

    if (OutPixelHz != 0) {
        *OutPixelHz = 0ULL;
    }
    if (Otg == 0 || OutPixelHz == 0 || Otg->MasterEnabled == 0u ||
        EdidPixelKhz < 10000u || EdidPixelKhz > 2000000u) {
        return 0;
    }
    if (Otg->HActive != EdidHActive || Otg->VActive != EdidVActive ||
        Otg->HTotal != EdidHTotal || Otg->VTotal != EdidVTotal) {
        return 0;
    }

    edidHz = (uint64_t)EdidPixelKhz * 1000ULL;
    if (!UsedDto) {
        *OutPixelHz = edidHz;
        return 1;
    }

    for (div = 1u; div <= 4u; div <<= 1) {
        uint64_t expected = edidHz / (uint64_t)div;
        uint64_t diff = (RawPixelHz >= expected) ? (RawPixelHz - expected) : (expected - RawPixelHz);
        if (diff <= (expected / 50ULL)) {
            *OutPixelHz = edidHz;
            return 1;
        }
    }
    return 0;
}

/* Return 1 iff the target timing can be reached from Base by updating only
 * OTG0 vertical timing registers (fixed HActive, VActive, HTotal, and pixel
 * clock within 100 kHz tolerance, e.g., Legion Go 144 Hz <-> 60 Hz at 704.99 MHz). */
BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314CanVTotalSwitch(const BC250_PHX_DCN314_OTG_TIMING *Base,
                              uint32_t BasePixelKhz,
                              uint32_t TargetHActive,
                              uint32_t TargetVActive,
                              uint32_t TargetHTotal,
                              uint32_t TargetVTotal,
                              uint32_t TargetVBlank,
                              uint32_t TargetVSyncOffset,
                              uint32_t TargetVSyncWidth,
                              uint32_t TargetPixelKhz)
{
    uint32_t pclkDiff;

    if (Base == 0 || Base->MasterEnabled == 0u ||
        BasePixelKhz == 0u || TargetPixelKhz == 0u) {
        return 0;
    }
    if (TargetHActive == 0u || TargetVActive == 0u || TargetHTotal == 0u) {
        return 0;
    }
    if (TargetHActive != Base->HActive ||
        TargetVActive != Base->VActive ||
        TargetHTotal != Base->HTotal) {
        return 0;
    }

    pclkDiff = (TargetPixelKhz >= BasePixelKhz)
                   ? (TargetPixelKhz - BasePixelKhz)
                   : (BasePixelKhz - TargetPixelKhz);
    if (pclkDiff > 100u) {
        return 0;
    }

    if (TargetVTotal > 0x7FFFu || TargetVActive > (0x7FFFu - 8u) ||
        TargetVTotal < (TargetVActive + 8u)) {
        return 0;
    }
    if (TargetVBlank != (TargetVTotal - TargetVActive)) {
        return 0;
    }
    if (TargetVSyncWidth == 0u ||
        TargetVSyncOffset > TargetVBlank ||
        TargetVSyncWidth > (TargetVBlank - TargetVSyncOffset)) {
        return 0;
    }
    return 1;
}

/* Encode OTG0 vertical timing registers (OTG_V_TOTAL, OTG_V_BLANK_START_END,
 * OTG_V_SYNC_A) matching Bc250PhxDcn314DecodeOtgTiming() and Linux dcn10_optc.c.
 * Returns 1 on success, 0 on invalid parameters (zeroing outputs). */
BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314EncodeOtgVTiming(uint32_t VActive,
                               uint32_t VTotal,
                               uint32_t VSyncOffset,
                               uint32_t VSyncWidth,
                               uint32_t *OutVTotalReg,
                               uint32_t *OutVBlankStartEndReg,
                               uint32_t *OutVSyncAReg)
{
    uint32_t vBlank;
    uint32_t vBlankEnd;
    uint32_t vBlankStart;
    uint32_t vSyncStart;
    uint32_t vSyncEnd;

    if (OutVTotalReg != 0) {
        *OutVTotalReg = 0u;
    }
    if (OutVBlankStartEndReg != 0) {
        *OutVBlankStartEndReg = 0u;
    }
    if (OutVSyncAReg != 0) {
        *OutVSyncAReg = 0u;
    }
    if (OutVTotalReg == 0 || OutVBlankStartEndReg == 0 || OutVSyncAReg == 0) {
        return 0;
    }
    if (VActive == 0u || VTotal > 0x7FFFu || VActive > (0x7FFFu - 8u) ||
        VTotal < (VActive + 8u)) {
        return 0;
    }

    vBlank = VTotal - VActive;
    if (VSyncWidth == 0u || VSyncOffset > vBlank || VSyncWidth > (vBlank - VSyncOffset)) {
        return 0;
    }

    if (VSyncOffset > 0u) {
        vBlankEnd = vBlank - VSyncOffset;
        vBlankStart = vBlankEnd + VActive;
        vSyncStart = 0u;
        vSyncEnd = VSyncWidth;
    } else {
        vBlankEnd = 0u;
        vBlankStart = VActive;
        vSyncStart = VActive;
        vSyncEnd = VActive + VSyncWidth;
    }

    if (vBlankStart >= VTotal || vBlankEnd >= vBlankStart || vSyncEnd > VTotal) {
        return 0;
    }

    *OutVTotalReg = (VTotal - 1u) & BC250_PHX_DCN314_OTG_V_TOTAL_MASK;
    *OutVBlankStartEndReg =
        ((vBlankStart << BC250_PHX_DCN314_OTG_V_BLANK_START_SHIFT) & BC250_PHX_DCN314_OTG_V_BLANK_START_MASK) |
        ((vBlankEnd << BC250_PHX_DCN314_OTG_V_BLANK_END_SHIFT) & BC250_PHX_DCN314_OTG_V_BLANK_END_MASK);
    *OutVSyncAReg =
        ((vSyncStart << BC250_PHX_DCN314_OTG_V_SYNC_A_START_SHIFT) & BC250_PHX_DCN314_OTG_V_SYNC_A_START_MASK) |
        ((vSyncEnd << BC250_PHX_DCN314_OTG_V_SYNC_A_END_SHIFT) & BC250_PHX_DCN314_OTG_V_SYNC_A_END_MASK);
    return 1;
}

/* Compute the safe vertical beam window [OutMinLine, OutMaxLine) in which OTG0
 * vertical timing registers can be updated live without V_COUNT >= NewVTotal
 * 15-bit counter wrap (e.g. 60 Hz 6456 -> 144 Hz 2690) or mid-VACTIVE tearing.
 *
 * Preferred window: strictly post-VSync and inside the common VBlank back porch
 * of both old and new timings:
 *   minLine = max(OldVSyncEnd, NewVSyncEnd) + 2
 *   maxLine = min(OldVBlankEnd, NewVBlankEnd) - 8
 * Fallback window (narrow back porch): [0, NewVTotal - 8) with *OutStrictWindow = 0.
 * *OutHardMaxLine is always NewVTotal - 8 (hard DIRQL wrap guard).
 * Returns 1 on valid timings, 0 on invalid inputs (zeroing outputs). */
BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314CalcOtgVTimingSafeWindow(uint32_t OldVTotalReg,
                                       uint32_t OldVBlankStartEndReg,
                                       uint32_t OldVSyncAReg,
                                       uint32_t NewVTotalReg,
                                       uint32_t NewVBlankStartEndReg,
                                       uint32_t NewVSyncAReg,
                                       uint32_t *OutMinLine,
                                       uint32_t *OutMaxLine,
                                       uint32_t *OutHardMaxLine,
                                       uint32_t *OutStrictWindow)
{
    uint32_t oldVTotal;
    uint32_t newVTotal;
    uint32_t oldVBlankEnd;
    uint32_t newVBlankEnd;
    uint32_t oldVSyncEnd;
    uint32_t newVSyncEnd;
    uint32_t commonBlankEnd;
    uint32_t syncEnd;
    uint32_t hardMax;

    if (OutMinLine != 0) *OutMinLine = 0u;
    if (OutMaxLine != 0) *OutMaxLine = 0u;
    if (OutHardMaxLine != 0) *OutHardMaxLine = 0u;
    if (OutStrictWindow != 0) *OutStrictWindow = 0u;
    if (OutMinLine == 0 || OutMaxLine == 0 || OutHardMaxLine == 0 || OutStrictWindow == 0) {
        return 0;
    }

    oldVTotal = (OldVTotalReg & BC250_PHX_DCN314_OTG_V_TOTAL_MASK) + 1u;
    newVTotal = (NewVTotalReg & BC250_PHX_DCN314_OTG_V_TOTAL_MASK) + 1u;
    if (oldVTotal < 16u || newVTotal < 16u) {
        return 0;
    }

    oldVBlankEnd = (OldVBlankStartEndReg & BC250_PHX_DCN314_OTG_V_BLANK_END_MASK) >>
                   BC250_PHX_DCN314_OTG_V_BLANK_END_SHIFT;
    newVBlankEnd = (NewVBlankStartEndReg & BC250_PHX_DCN314_OTG_V_BLANK_END_MASK) >>
                   BC250_PHX_DCN314_OTG_V_BLANK_END_SHIFT;
    oldVSyncEnd = (OldVSyncAReg & BC250_PHX_DCN314_OTG_V_SYNC_A_END_MASK) >>
                  BC250_PHX_DCN314_OTG_V_SYNC_A_END_SHIFT;
    newVSyncEnd = (NewVSyncAReg & BC250_PHX_DCN314_OTG_V_SYNC_A_END_MASK) >>
                  BC250_PHX_DCN314_OTG_V_SYNC_A_END_SHIFT;

    hardMax = newVTotal - 8u;
    *OutHardMaxLine = hardMax;

    commonBlankEnd = (oldVBlankEnd < newVBlankEnd) ? oldVBlankEnd : newVBlankEnd;
    syncEnd = (oldVSyncEnd > newVSyncEnd) ? oldVSyncEnd : newVSyncEnd;
    if (commonBlankEnd > (syncEnd + 18u) && (commonBlankEnd - 8u) <= hardMax) {
        *OutMinLine = syncEnd + 2u;
        *OutMaxLine = commonBlankEnd - 8u;
        *OutStrictWindow = 1u;
        return 1;
    }

    *OutMinLine = 0u;
    *OutMaxLine = hardMax;
    *OutStrictWindow = 0u;
    return 1;
}

/* Return 1 iff VPos lies strictly inside [MinLine, MaxLine). */
BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314VCountInSafeWindow(uint32_t VPos, uint32_t MinLine, uint32_t MaxLine)
{
    uint32_t v = VPos & BC250_PHX_DCN314_OTG_POS_VERT_MASK;
    return (MinLine < MaxLine && v >= MinLine && v < MaxLine) ? 1 : 0;
}

/* Update HUBPREQ0_BLANK_OFFSET_0.DLG_V_BLANK_END to match NewVBlankStartEndReg's
 * OTG_V_BLANK_END while preserving REFCYC_H_BLANK_END (dcn20_hubp.c:1492). */
BC250_PHX_DCN314_INLINE uint32_t
Bc250PhxDcn314PatchBlankOffset0VBlankEnd(uint32_t OrigBlankOffset0,
                                         uint32_t NewVBlankStartEndReg)
{
    uint32_t vBlankEnd = (NewVBlankStartEndReg & BC250_PHX_DCN314_OTG_V_BLANK_END_MASK) >>
                         BC250_PHX_DCN314_OTG_V_BLANK_END_SHIFT;
    return (OrigBlankOffset0 & ~BC250_PHX_DCN314_BLANK_OFF0_V_BLANK_END_MASK) |
           ((vBlankEnd << BC250_PHX_DCN314_BLANK_OFF0_V_BLANK_END_SHIFT) &
            BC250_PHX_DCN314_BLANK_OFF0_V_BLANK_END_MASK);
}

/* ---- Hot-Swap DSCL0 1:1 Bypass & Native HUBP0 Reset Planner --------------- */

/* Decode DCHUBBUB DLG reference clock in kHz from DCHUBBUB_GLOBAL_TIMER_CNTL
 * matching Linux v7.3 hubbub31_get_dchub_ref_freq (dcn31_hubbub.c:568). */
BC250_PHX_DCN314_INLINE uint32_t
Bc250PhxDcn314DecodeDchubRefclkKhz(uint32_t GlobalTimerCntl)
{
    uint32_t refEn = ((GlobalTimerCntl & BC250_PHX_DCN314_GLOBAL_TIMER_ENABLE_MASK) != 0u) ? 1u : 0u;
    uint32_t refDiv = GlobalTimerCntl & BC250_PHX_DCN314_GLOBAL_TIMER_REFDIV_MASK;
    if (refEn != 0u && refDiv == 2u) {
        return 12000u;
    }
    return 24000u;
}

/* Clear OTG0 master-update-lock double-buffer fields and select OTG0 as lock
 * source, matching Linux v7.3 optc3_lock_doublebuffer_disable + optc3_lock. */
BC250_PHX_DCN314_INLINE void
Bc250PhxDcn314ClearOtgLockDb(uint32_t GlobalCtrl0,
                             uint32_t GlobalCtrl1,
                             uint32_t GlobalCtrl2,
                             uint32_t *OutCtrl0,
                             uint32_t *OutCtrl1,
                             uint32_t *OutCtrl2)
{
    if (OutCtrl0 != 0) {
        *OutCtrl0 = GlobalCtrl0 & ~(BC250_PHX_DCN314_OTG_LOCK_DB_START_X_MASK |
                                    BC250_PHX_DCN314_OTG_LOCK_DB_END_X_MASK |
                                    BC250_PHX_DCN314_OTG_LOCK_DB_EN_MASK);
    }
    if (OutCtrl1 != 0) {
        *OutCtrl1 = GlobalCtrl1 & ~(BC250_PHX_DCN314_OTG_LOCK_DB_START_Y_MASK |
                                    BC250_PHX_DCN314_OTG_LOCK_DB_END_Y_MASK);
    }
    if (OutCtrl2 != 0) {
        *OutCtrl2 = GlobalCtrl2 & ~(BC250_PHX_DCN314_OTG_GLOBAL_UPDATE_LOCK_EN_MASK |
                                    BC250_PHX_DCN314_OTG_MASTER_LOCK_SEL_MASK);
    }
}

/* Compute the 4 KiB-aligned native 32-bpp 64-pixel-aligned scanout span for an
 * active OTG0 timing. Used both during early PhoenixScanDcnPlanes reservation
 * (before kernel VRAM BO allocation) and hot-swap validation. */
BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314CalcNativeSpanBytes(const BC250_PHX_DCN314_OTG_TIMING *Otg,
                                  uint64_t *OutSpanBytes)
{
    uint32_t pitchPixels;
    uint64_t pitchBytes64;
    uint64_t rawSpanBytes;

    if (OutSpanBytes != 0) {
        *OutSpanBytes = 0ULL;
    }
    if (Otg == 0 || OutSpanBytes == 0 ||
        Otg->MasterEnabled == 0u ||
        Otg->HActive == 0u || Otg->VActive == 0u ||
        Otg->HActive > BC250_PHX_DCN314_VIEWPORT_WIDTH_MASK ||
        Otg->VActive > BC250_PHX_DCN314_VIEWPORT_HEIGHT_MASK) {
        return 0;
    }
    pitchPixels = (Otg->HActive + 63u) & ~63u;
    if (pitchPixels < Otg->HActive ||
        pitchPixels > (BC250_PHX_DCN314_SURFACE_PITCH_MASK + 1u)) {
        return 0;
    }
    pitchBytes64 = (uint64_t)pitchPixels * 4ULL;
    if (pitchBytes64 > 0xFFFFFFFFULL ||
        (uint64_t)Otg->VActive > (((~(uint64_t)0ULL) - 4095ULL) / pitchBytes64)) {
        return 0;
    }
    rawSpanBytes = pitchBytes64 * (uint64_t)Otg->VActive;
    *OutSpanBytes = (rawSpanBytes + 4095ULL) & ~4095ULL;
    return 1;
}

/* Overflow-safe half-open range overlap test on [AStart, AStart + ASize) and
 * [BStart, BStart + BSize). Returns 1 if overlapping or overflowing, 0 if disjoint. */
BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314SpansOverlap(uint64_t AStart, uint64_t ASize,
                           uint64_t BStart, uint64_t BSize)
{
    uint64_t aEnd;
    uint64_t bEnd;

    if (ASize == 0ULL || BSize == 0ULL) {
        return 0;
    }
    if (AStart > ((~(uint64_t)0ULL) - ASize) ||
        BStart > ((~(uint64_t)0ULL) - BSize)) {
        return 1;
    }
    aEnd = AStart + ASize;
    bEnd = BStart + BSize;
    return (AStart < bEnd && BStart < aEnd) ? 1 : 0;
}

/* Verify that expanding a scanout surface at SurfaceAddr to NativeSpanBytes stays
 * strictly within usable VRAM [VramMcBase, VramMcBase + VramLength - VramTopReserved)
 * and has zero overlap with any active/quarantined VRAM BO or any non-self
 * inventory reserved range. Returns 1 iff completely clear, 0 otherwise. */
BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314CheckNativeSpanClear(uint64_t SurfaceAddr,
                                   uint64_t CurrentSpanBytes,
                                   uint64_t NativeSpanBytes,
                                   uint64_t VramMcBase,
                                   uint64_t VramLength,
                                   uint64_t VramTopReserved,
                                   const BC250_PHX_DCN314_MC_SPAN *ReservedRanges,
                                   uint32_t ReservedCount,
                                   const BC250_PHX_DCN314_MC_SPAN *ActiveBos,
                                   uint32_t ActiveBoCount)
{
    uint64_t usableLen;
    uint64_t usableEnd;
    uint32_t i;

    if (NativeSpanBytes == 0ULL || VramLength == 0ULL || VramTopReserved >= VramLength) {
        return 0;
    }
    usableLen = VramLength - VramTopReserved;
    if (VramMcBase > ((~(uint64_t)0ULL) - usableLen)) {
        return 0;
    }
    usableEnd = VramMcBase + usableLen;

    if (SurfaceAddr < VramMcBase || SurfaceAddr >= usableEnd ||
        NativeSpanBytes > (usableEnd - SurfaceAddr)) {
        return 0;
    }

    if (ActiveBoCount != 0u && ActiveBos == 0) {
        return 0;
    }
    for (i = 0u; i < ActiveBoCount; i++) {
        if (ActiveBos[i].Size == 0ULL) {
            continue;
        }
        if (Bc250PhxDcn314SpansOverlap(SurfaceAddr, NativeSpanBytes,
                                       ActiveBos[i].Start, ActiveBos[i].Size)) {
            return 0;
        }
    }

    if (ReservedCount != 0u && ReservedRanges == 0) {
        return 0;
    }
    for (i = 0u; i < ReservedCount; i++) {
        uint64_t rStart = ReservedRanges[i].Start;
        uint64_t rSize = ReservedRanges[i].Size;
        if (rSize == 0ULL) {
            continue;
        }
        /* Skip ONLY the exact pre-existing scanout reservation for SurfaceAddr itself. */
        if (rStart == SurfaceAddr &&
            (rSize == CurrentSpanBytes || rSize == NativeSpanBytes)) {
            continue;
        }
        if (Bc250PhxDcn314SpansOverlap(SurfaceAddr, NativeSpanBytes, rStart, rSize)) {
            return 0;
        }
    }
    return 1;
}

/* Preserve live HUBP0_DCHUBP_CNTL control bits (specifically HUBP_VREADY_AT_OR_AFTER_VSYNC)
 * during scaler-only hot-swap reset where live OTG0 VSTARTUP/VUPDATE/VREADY timing is
 * not reprogrammed, while masking off the W1C HUBP_UNDERFLOW_CLEAR bit. */
BC250_PHX_DCN314_INLINE uint32_t
Bc250PhxDcn314PreserveHubpCntlForBypass(uint32_t DchubpCntlOrig)
{
    return DchubpCntlOrig & ~BC250_PHX_DCN314_DCHUBP_CNTL_UNDERFLOW_CLEAR_MASK;
}

/* Translate Device->Post.PhysicAddress (either PCI BAR0 alias [Bar0Phys, +Bar0Length)
 * or UMA carve-out [VramPhys, +usableVram)) into GPU MC space and verify its expanded
 * native span fits within its physical window + usable VRAM and has zero overlap with
 * active VRAM BOs and non-self reserved ranges before MmMapIoSpaceEx maps it. */
BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314CheckPostPhysNativeClear(uint64_t PostPhys,
                                       uint64_t Bar0Phys,
                                       uint64_t Bar0Length,
                                       uint64_t VramPhys,
                                       uint64_t VramMcBase,
                                       uint64_t VramLength,
                                       uint64_t VramTopReserved,
                                       uint64_t CurrentSpanBytes,
                                       uint64_t NativeSpanBytes,
                                       const BC250_PHX_DCN314_MC_SPAN *ReservedRanges,
                                       uint32_t ReservedCount,
                                       const BC250_PHX_DCN314_MC_SPAN *ActiveBos,
                                       uint32_t ActiveBoCount,
                                       uint64_t *OutPostMc)
{
    uint64_t usableLen;
    uint64_t relOff = 0ULL;
    uint64_t postMc;
    int matched = 0;

    if (OutPostMc != 0) {
        *OutPostMc = 0ULL;
    }
    if (NativeSpanBytes == 0ULL || VramLength == 0ULL || VramTopReserved >= VramLength) {
        return 0;
    }
    usableLen = VramLength - VramTopReserved;
    if (VramMcBase > ((~(uint64_t)0ULL) - usableLen)) {
        return 0;
    }

    if (Bar0Length != 0ULL &&
        Bar0Phys <= ((~(uint64_t)0ULL) - Bar0Length) &&
        PostPhys >= Bar0Phys &&
        PostPhys < (Bar0Phys + Bar0Length)) {
        relOff = PostPhys - Bar0Phys;
        if (NativeSpanBytes > (Bar0Length - relOff) ||
            relOff >= usableLen ||
            NativeSpanBytes > (usableLen - relOff)) {
            return 0;
        }
        matched = 1;
    }

    if (!matched &&
        VramPhys <= ((~(uint64_t)0ULL) - usableLen) &&
        PostPhys >= VramPhys &&
        PostPhys < (VramPhys + usableLen)) {
        relOff = PostPhys - VramPhys;
        if (NativeSpanBytes > (usableLen - relOff)) {
            return 0;
        }
        matched = 1;
    }

    if (!matched) {
        return 0;
    }

    postMc = VramMcBase + relOff;
    if (!Bc250PhxDcn314CheckNativeSpanClear(postMc,
                                            CurrentSpanBytes,
                                            NativeSpanBytes,
                                            VramMcBase,
                                            VramLength,
                                            VramTopReserved,
                                            ReservedRanges,
                                            ReservedCount,
                                            ActiveBos,
                                            ActiveBoCount)) {
        return 0;
    }
    if (OutPostMc != 0) {
        *OutPostMc = postMc;
    }
    return 1;
}

/* Encode Linux v7.3 DCN 3.1.4 HUBP0/HUBPREQ0/HUBPRET0 RQ + DLG + TTU register words
 * (hubp21_program_requestor + hubp3_program_deadline + hubp2_setup_interdependent).
 * Returns 1 on valid non-zero critical deadlines, 0 on invalid/zeroed input. */
BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314EncodeRqDlgTtu(const BC250_PHX_DCN314_RQ_DLG_TTU_IN *In,
                             BC250_PHX_DCN314_RQ_DLG_TTU_REGS *Out)
{
    if (Out != 0) {
        Bc250PhxDcn314ZeroBytes(Out, sizeof(*Out));
    }
    if (In == 0 || Out == 0) {
        return 0;
    }
    if (In->RefFreqToPixFreq == 0u ||
        In->RefcycPerHtotal == 0u ||
        In->DstYPrefetch == 0u ||
        In->VratioPrefetch == 0u ||
        In->RefcycPerLineDeliveryL == 0u ||
        In->RefcycPerReqDeliveryL == 0u) {
        return 0;
    }

    Out->ReqSizeConfig =
        ((In->RqLSwathHeight << BC250_PHX_DCN314_REQ_SWATH_HEIGHT_SHIFT) & BC250_PHX_DCN314_REQ_SWATH_HEIGHT_MASK) |
        ((In->RqLPteRowHeightLinear << BC250_PHX_DCN314_REQ_PTE_ROW_HEIGHT_LIN_SHIFT) & BC250_PHX_DCN314_REQ_PTE_ROW_HEIGHT_LIN_MASK) |
        ((In->RqLChunkSize << BC250_PHX_DCN314_REQ_CHUNK_SIZE_SHIFT) & BC250_PHX_DCN314_REQ_CHUNK_SIZE_MASK) |
        ((In->RqLMinChunkSize << BC250_PHX_DCN314_REQ_MIN_CHUNK_SIZE_SHIFT) & BC250_PHX_DCN314_REQ_MIN_CHUNK_SIZE_MASK) |
        ((In->RqLMetaChunkSize << BC250_PHX_DCN314_REQ_META_CHUNK_SIZE_SHIFT) & BC250_PHX_DCN314_REQ_META_CHUNK_SIZE_MASK) |
        ((In->RqLMinMetaChunkSize << BC250_PHX_DCN314_REQ_MIN_META_CHUNK_SIZE_SHIFT) & BC250_PHX_DCN314_REQ_MIN_META_CHUNK_SIZE_MASK) |
        ((In->RqLDpteGroupSize << BC250_PHX_DCN314_REQ_DPTE_GROUP_SIZE_SHIFT) & BC250_PHX_DCN314_REQ_DPTE_GROUP_SIZE_MASK) |
        ((In->RqLMpteGroupSize << BC250_PHX_DCN314_REQ_VM_GROUP_SIZE_SHIFT) & BC250_PHX_DCN314_REQ_VM_GROUP_SIZE_MASK);

    Out->ReqSizeConfigC =
        ((In->RqCSwathHeight << BC250_PHX_DCN314_REQ_SWATH_HEIGHT_SHIFT) & BC250_PHX_DCN314_REQ_SWATH_HEIGHT_MASK) |
        ((In->RqCPteRowHeightLinear << BC250_PHX_DCN314_REQ_PTE_ROW_HEIGHT_LIN_SHIFT) & BC250_PHX_DCN314_REQ_PTE_ROW_HEIGHT_LIN_MASK) |
        ((In->RqCChunkSize << BC250_PHX_DCN314_REQ_CHUNK_SIZE_SHIFT) & BC250_PHX_DCN314_REQ_CHUNK_SIZE_MASK) |
        ((In->RqCMinChunkSize << BC250_PHX_DCN314_REQ_MIN_CHUNK_SIZE_SHIFT) & BC250_PHX_DCN314_REQ_MIN_CHUNK_SIZE_MASK) |
        ((In->RqCMetaChunkSize << BC250_PHX_DCN314_REQ_META_CHUNK_SIZE_SHIFT) & BC250_PHX_DCN314_REQ_META_CHUNK_SIZE_MASK) |
        ((In->RqCMinMetaChunkSize << BC250_PHX_DCN314_REQ_MIN_META_CHUNK_SIZE_SHIFT) & BC250_PHX_DCN314_REQ_MIN_META_CHUNK_SIZE_MASK) |
        ((In->RqCDpteGroupSize << BC250_PHX_DCN314_REQ_DPTE_GROUP_SIZE_SHIFT) & BC250_PHX_DCN314_REQ_DPTE_GROUP_SIZE_MASK);

    Out->ExpansionMode =
        ((In->DrqExpansionMode << BC250_PHX_DCN314_EXP_MODE_DRQ_SHIFT) & BC250_PHX_DCN314_EXP_MODE_DRQ_MASK) |
        ((In->CrqExpansionMode << BC250_PHX_DCN314_EXP_MODE_CRQ_SHIFT) & BC250_PHX_DCN314_EXP_MODE_CRQ_MASK) |
        ((In->MrqExpansionMode << BC250_PHX_DCN314_EXP_MODE_MRQ_SHIFT) & BC250_PHX_DCN314_EXP_MODE_MRQ_MASK) |
        ((In->PrqExpansionMode << BC250_PHX_DCN314_EXP_MODE_PRQ_SHIFT) & BC250_PHX_DCN314_EXP_MODE_PRQ_MASK);

    Out->HubpretPlane1BaseField =
        (In->Plane1BaseAddress << BC250_PHX_DCN314_HUBPRET_PLANE1_BASE_SHIFT) &
        BC250_PHX_DCN314_HUBPRET_PLANE1_BASE_MASK;
    Out->VreadyAtOrAfterVsync = (In->VreadyAtOrAfterVsync != 0u) ? 1u : 0u;

    Out->BlankOffset0 =
        ((In->RefcycHBlankEnd << BC250_PHX_DCN314_BLANK_OFF0_H_BLANK_END_SHIFT) & BC250_PHX_DCN314_BLANK_OFF0_H_BLANK_END_MASK) |
        ((In->DlgVblankEnd << BC250_PHX_DCN314_BLANK_OFF0_V_BLANK_END_SHIFT) & BC250_PHX_DCN314_BLANK_OFF0_V_BLANK_END_MASK);
    Out->BlankOffset1 = In->MinDstYNextStart & BC250_PHX_DCN314_BLANK_OFF1_MIN_DST_Y_MASK;
    Out->DstDimensions = In->RefcycPerHtotal & BC250_PHX_DCN314_DST_DIM_REFCYC_HTOTAL_MASK;
    Out->DstAfterScaler =
        ((In->RefcycXAfterScaler << BC250_PHX_DCN314_DST_AFTER_SCL_X_SHIFT) & BC250_PHX_DCN314_DST_AFTER_SCL_X_MASK) |
        ((In->DstYAfterScaler << BC250_PHX_DCN314_DST_AFTER_SCL_Y_SHIFT) & BC250_PHX_DCN314_DST_AFTER_SCL_Y_MASK);
    Out->PrefetchSettings =
        ((In->VratioPrefetch << BC250_PHX_DCN314_PREFETCH_VRATIO_SHIFT) & BC250_PHX_DCN314_PREFETCH_VRATIO_MASK) |
        ((In->DstYPrefetch << BC250_PHX_DCN314_PREFETCH_DST_Y_SHIFT) & BC250_PHX_DCN314_PREFETCH_DST_Y_MASK);
    Out->PrefetchSettingsC =
        (In->VratioPrefetchC << BC250_PHX_DCN314_PREFETCH_VRATIO_SHIFT) & BC250_PHX_DCN314_PREFETCH_VRATIO_MASK;

    Out->VblankParams0 =
        ((In->DstYPerVmVblank << BC250_PHX_DCN314_VBLANK0_DST_Y_VM_SHIFT) & BC250_PHX_DCN314_VBLANK0_DST_Y_VM_MASK) |
        ((In->DstYPerRowVblank << BC250_PHX_DCN314_VBLANK0_DST_Y_ROW_SHIFT) & BC250_PHX_DCN314_VBLANK0_DST_Y_ROW_MASK);
    Out->VblankParams1 = In->RefcycPerPteGroupVblankL & BC250_PHX_DCN314_DLG_REFCYC_23BIT_MASK;
    Out->VblankParams2 = In->RefcycPerPteGroupVblankC & BC250_PHX_DCN314_DLG_REFCYC_23BIT_MASK;
    Out->VblankParams3 = In->RefcycPerMetaChunkVblankL & BC250_PHX_DCN314_DLG_REFCYC_23BIT_MASK;
    Out->VblankParams4 = In->RefcycPerMetaChunkVblankC & BC250_PHX_DCN314_DLG_REFCYC_23BIT_MASK;

    Out->FlipParams0 =
        ((In->DstYPerVmFlip << BC250_PHX_DCN314_FLIP0_DST_Y_VM_SHIFT) & BC250_PHX_DCN314_FLIP0_DST_Y_VM_MASK) |
        ((In->DstYPerRowFlip << BC250_PHX_DCN314_FLIP0_DST_Y_ROW_SHIFT) & BC250_PHX_DCN314_FLIP0_DST_Y_ROW_MASK);
    Out->FlipParams1 = In->RefcycPerPteGroupFlipL & BC250_PHX_DCN314_DLG_REFCYC_23BIT_MASK;
    Out->FlipParams2 = In->RefcycPerMetaChunkFlipL & BC250_PHX_DCN314_DLG_REFCYC_23BIT_MASK;

    Out->NomParams0 = In->DstYPerPteRowNomL & BC250_PHX_DCN314_DLG_DST_Y_17BIT_MASK;
    Out->NomParams1 = In->RefcycPerPteGroupNomL & BC250_PHX_DCN314_DLG_REFCYC_23BIT_MASK;
    Out->NomParams2 = In->DstYPerPteRowNomC & BC250_PHX_DCN314_DLG_DST_Y_17BIT_MASK;
    Out->NomParams3 = In->RefcycPerPteGroupNomC & BC250_PHX_DCN314_DLG_REFCYC_23BIT_MASK;
    Out->NomParams4 = In->DstYPerMetaRowNomL & BC250_PHX_DCN314_DLG_DST_Y_17BIT_MASK;
    Out->NomParams5 = In->RefcycPerMetaChunkNomL & BC250_PHX_DCN314_DLG_REFCYC_23BIT_MASK;
    Out->NomParams6 = In->DstYPerMetaRowNomC & BC250_PHX_DCN314_DLG_DST_Y_17BIT_MASK;
    Out->NomParams7 = In->RefcycPerMetaChunkNomC & BC250_PHX_DCN314_DLG_REFCYC_23BIT_MASK;

    Out->PerLineDeliveryPre =
        ((In->RefcycPerLineDeliveryPreL << BC250_PHX_DCN314_PER_LINE_DELIVERY_L_SHIFT) & BC250_PHX_DCN314_PER_LINE_DELIVERY_L_MASK) |
        ((In->RefcycPerLineDeliveryPreC << BC250_PHX_DCN314_PER_LINE_DELIVERY_C_SHIFT) & BC250_PHX_DCN314_PER_LINE_DELIVERY_C_MASK);
    Out->PerLineDelivery =
        ((In->RefcycPerLineDeliveryL << BC250_PHX_DCN314_PER_LINE_DELIVERY_L_SHIFT) & BC250_PHX_DCN314_PER_LINE_DELIVERY_L_MASK) |
        ((In->RefcycPerLineDeliveryC << BC250_PHX_DCN314_PER_LINE_DELIVERY_C_SHIFT) & BC250_PHX_DCN314_PER_LINE_DELIVERY_C_MASK);
    Out->RefFreqToPixFreq = In->RefFreqToPixFreq & BC250_PHX_DCN314_REF_FREQ_TO_PIX_FREQ_MASK;

    Out->TtuQosWm =
        ((In->QosLevelLowWm << BC250_PHX_DCN314_TTU_QOS_LOW_WM_SHIFT) & BC250_PHX_DCN314_TTU_QOS_LOW_WM_MASK) |
        ((In->QosLevelHighWm << BC250_PHX_DCN314_TTU_QOS_HIGH_WM_SHIFT) & BC250_PHX_DCN314_TTU_QOS_HIGH_WM_MASK);
    Out->GlobalTtuCntl =
        ((In->MinTtuVblank << BC250_PHX_DCN314_GLOBAL_TTU_MIN_VBLANK_SHIFT) & BC250_PHX_DCN314_GLOBAL_TTU_MIN_VBLANK_MASK) |
        ((In->QosLevelFlip << BC250_PHX_DCN314_GLOBAL_TTU_QOS_FLIP_SHIFT) & BC250_PHX_DCN314_GLOBAL_TTU_QOS_FLIP_MASK);
    Out->Surf0TtuCntl0 =
        ((In->RefcycPerReqDeliveryL << BC250_PHX_DCN314_TTU_REFCYC_DELIVERY_SHIFT) & BC250_PHX_DCN314_TTU_REFCYC_DELIVERY_MASK) |
        ((In->QosLevelFixedL << BC250_PHX_DCN314_TTU_QOS_LEVEL_FIXED_SHIFT) & BC250_PHX_DCN314_TTU_QOS_LEVEL_FIXED_MASK) |
        ((In->QosRampDisableL << BC250_PHX_DCN314_TTU_QOS_RAMP_DISABLE_SHIFT) & BC250_PHX_DCN314_TTU_QOS_RAMP_DISABLE_MASK);
    Out->Surf0TtuCntl1 = In->RefcycPerReqDeliveryPreL & BC250_PHX_DCN314_TTU_REFCYC_DELIVERY_MASK;
    Out->Surf1TtuCntl0 =
        ((In->RefcycPerReqDeliveryC << BC250_PHX_DCN314_TTU_REFCYC_DELIVERY_SHIFT) & BC250_PHX_DCN314_TTU_REFCYC_DELIVERY_MASK) |
        ((In->QosLevelFixedC << BC250_PHX_DCN314_TTU_QOS_LEVEL_FIXED_SHIFT) & BC250_PHX_DCN314_TTU_QOS_LEVEL_FIXED_MASK) |
        ((In->QosRampDisableC << BC250_PHX_DCN314_TTU_QOS_RAMP_DISABLE_SHIFT) & BC250_PHX_DCN314_TTU_QOS_RAMP_DISABLE_MASK);
    Out->Surf1TtuCntl1 = In->RefcycPerReqDeliveryPreC & BC250_PHX_DCN314_TTU_REFCYC_DELIVERY_MASK;
    Out->Cur0TtuCntl0 =
        ((In->RefcycPerReqDeliveryCur0 << BC250_PHX_DCN314_TTU_REFCYC_DELIVERY_SHIFT) & BC250_PHX_DCN314_TTU_REFCYC_DELIVERY_MASK) |
        ((In->QosLevelFixedCur0 << BC250_PHX_DCN314_TTU_QOS_LEVEL_FIXED_SHIFT) & BC250_PHX_DCN314_TTU_QOS_LEVEL_FIXED_MASK) |
        ((In->QosRampDisableCur0 << BC250_PHX_DCN314_TTU_QOS_RAMP_DISABLE_SHIFT) & BC250_PHX_DCN314_TTU_QOS_RAMP_DISABLE_MASK);
    Out->Cur0TtuCntl1 = In->RefcycPerReqDeliveryPreCur0 & BC250_PHX_DCN314_TTU_REFCYC_DELIVERY_MASK;
    Out->Cur1TtuCntl1 = In->RefcycPerReqDeliveryPreCur1 & BC250_PHX_DCN314_TTU_REFCYC_DELIVERY_MASK;
    Out->DmdataVmRefcyc = In->RefcycPerVmDmdata & BC250_PHX_DCN314_DMDATA_REFCYC_PER_VM_MASK;
    return 1;
}

/* Plan a 1:1 DSCL0 bypass + native OTG0 HUBP0 viewport/pitch reset when a prior
 * driver (e.g., Stock AMD hot-swap from a scaled 1200x1920 -> 1600x2560 mode)
 * leaves HUBP0/DSCL0 scaled or offset relative to native OTG0 active timing.
 *
 * Bounds BOTH PRIMARY and EARLIEST_INUSE against usable VRAM
 * [VramMcBase, VramMcBase + VramLength - VramTopReserved), and preserves
 * DSCL_MODE_DSCL_BYPASS (6) when already in full bypass (or flags LUT RAM
 * power-on via NeedsDsclMemPowerOn when entering DSCL_MODE_444_BYPASS). */
BC250_PHX_DCN314_INLINE int
Bc250PhxDcn314PlanNativeBypass(const BC250_PHX_DCN314_PREFLIGHT_PIPE *Pipe0,
                               const BC250_PHX_DCN314_DSCL_REGS *Dscl0,
                               const BC250_PHX_DCN314_OTG_TIMING *Otg,
                               uint64_t VramMcBase,
                               uint64_t VramLength,
                               uint64_t VramTopReserved,
                               BC250_PHX_DCN314_BYPASS_PLAN *Out)
{
    uint32_t vpX;
    uint32_t vpY;
    uint32_t vpW;
    uint32_t vpH;
    uint32_t curPitchPixels;
    uint32_t targetPitchPixels;
    uint32_t sclMode;
    uint32_t autocalActive;
    uint32_t recoutX;
    uint32_t recoutY;
    uint32_t recoutW;
    uint32_t recoutH;
    uint32_t mpcW;
    uint32_t mpcH;
    uint32_t needed;
    uint64_t usableLen;
    uint64_t usableEnd;
    uint64_t pitchBytes64;
    uint64_t rawSpanBytes;
    uint64_t alignedSpanBytes;
    uint64_t priAddr;
    uint64_t inuseAddr;

    if (Out != 0) {
        Bc250PhxDcn314ZeroBytes(Out, sizeof(*Out));
    }
    if (Pipe0 == 0 || Dscl0 == 0 || Otg == 0 || Out == 0 ||
        Otg->MasterEnabled == 0u ||
        Otg->HActive == 0u || Otg->VActive == 0u ||
        Otg->HActive > BC250_PHX_DCN314_VIEWPORT_WIDTH_MASK ||
        Otg->VActive > BC250_PHX_DCN314_VIEWPORT_HEIGHT_MASK ||
        VramLength == 0ULL || VramTopReserved >= VramLength) {
        return 0;
    }
    usableLen = VramLength - VramTopReserved;
    if (VramMcBase > ((~(uint64_t)0ULL) - usableLen)) {
        return 0;
    }
    usableEnd = VramMcBase + usableLen;

    vpX = (Pipe0->ViewportStart & BC250_PHX_DCN314_VIEWPORT_X_START_MASK) >>
          BC250_PHX_DCN314_VIEWPORT_X_START_SHIFT;
    vpY = (Pipe0->ViewportStart & BC250_PHX_DCN314_VIEWPORT_Y_START_MASK) >>
          BC250_PHX_DCN314_VIEWPORT_Y_START_SHIFT;
    vpW = Pipe0->ViewportDim & BC250_PHX_DCN314_VIEWPORT_WIDTH_MASK;
    vpH = (Pipe0->ViewportDim >> BC250_PHX_DCN314_VIEWPORT_HEIGHT_SHIFT) &
          BC250_PHX_DCN314_VIEWPORT_HEIGHT_MASK;
    curPitchPixels = (Pipe0->SurfacePitch & BC250_PHX_DCN314_SURFACE_PITCH_MASK) + 1u;

    sclMode = Dscl0->SclMode & BC250_PHX_DCN314_DSCL_MODE_MASK;
    autocalActive = Dscl0->DsclAutocal & (BC250_PHX_DCN314_DSCL_AUTOCAL_MODE_MASK |
                                          BC250_PHX_DCN314_DSCL_AUTOCAL_NUM_PIPE_MASK |
                                          BC250_PHX_DCN314_DSCL_AUTOCAL_PIPE_ID_MASK);
    recoutX = (Dscl0->RecoutStart & BC250_PHX_DCN314_RECOUT_START_X_MASK) >>
              BC250_PHX_DCN314_RECOUT_START_X_SHIFT;
    recoutY = (Dscl0->RecoutStart & BC250_PHX_DCN314_RECOUT_START_Y_MASK) >>
              BC250_PHX_DCN314_RECOUT_START_Y_SHIFT;
    recoutW = (Dscl0->RecoutSize & BC250_PHX_DCN314_RECOUT_WIDTH_MASK) >>
              BC250_PHX_DCN314_RECOUT_WIDTH_SHIFT;
    recoutH = (Dscl0->RecoutSize & BC250_PHX_DCN314_RECOUT_HEIGHT_MASK) >>
              BC250_PHX_DCN314_RECOUT_HEIGHT_SHIFT;
    mpcW = (Dscl0->MpcSize & BC250_PHX_DCN314_MPC_WIDTH_MASK) >>
           BC250_PHX_DCN314_MPC_WIDTH_SHIFT;
    mpcH = (Dscl0->MpcSize & BC250_PHX_DCN314_MPC_HEIGHT_MASK) >>
           BC250_PHX_DCN314_MPC_HEIGHT_SHIFT;

    needed = 0u;
    if (vpX != 0u || vpY != 0u || vpW != Otg->HActive || vpH != Otg->VActive ||
        curPitchPixels < Otg->HActive || autocalActive != 0u) {
        needed = 1u;
    } else if (sclMode == BC250_PHX_DCN314_DSCL_MODE_DSCL_BYPASS) {
        /* Full DSCL hardware bypass on native 1:1 viewport needs no reprogramming. */
        needed = 0u;
    } else if (sclMode != BC250_PHX_DCN314_DSCL_MODE_444_BYPASS ||
               recoutX != 0u || recoutY != 0u ||
               recoutW != Otg->HActive || recoutH != Otg->VActive ||
               mpcW != Otg->HActive || mpcH != Otg->VActive) {
        needed = 1u;
    }

    if (needed == 0u) {
        Out->Needed = 0u;
        Out->Width = Otg->HActive;
        Out->Height = Otg->VActive;
        Out->PitchPixels = curPitchPixels;
        Out->PitchBytes = curPitchPixels * 4u;
        return 1;
    }

    /* Preserve an existing valid 64-pixel (256 B) aligned native pitch when only
     * DSCL0 bypass needed cleaning; otherwise compute standard 64-pixel aligned pitch. */
    if (vpW == Otg->HActive && vpH == Otg->VActive &&
        curPitchPixels >= Otg->HActive &&
        curPitchPixels <= (BC250_PHX_DCN314_SURFACE_PITCH_MASK + 1u) &&
        (curPitchPixels & 63u) == 0u) {
        targetPitchPixels = curPitchPixels;
    } else {
        targetPitchPixels = (Otg->HActive + 63u) & ~63u;
    }
    if (targetPitchPixels < Otg->HActive ||
        targetPitchPixels > (BC250_PHX_DCN314_SURFACE_PITCH_MASK + 1u)) {
        return 0;
    }

    pitchBytes64 = (uint64_t)targetPitchPixels * 4ULL;
    if (pitchBytes64 > 0xFFFFFFFFULL ||
        (uint64_t)Otg->VActive > (((~(uint64_t)0ULL) - 4095ULL) / pitchBytes64)) {
        return 0;
    }
    rawSpanBytes = pitchBytes64 * (uint64_t)Otg->VActive;
    alignedSpanBytes = (rawSpanBytes + 4095ULL) & ~4095ULL;

    priAddr = (((uint64_t)(Pipe0->PrimaryAddrHi & BC250_PHX_DCN314_PRI_ADDR_HIGH_MASK)) << 32) |
              (((uint64_t)Pipe0->PrimaryAddrLo) & ~0xFFULL);
    if (priAddr < VramMcBase || priAddr >= usableEnd || alignedSpanBytes > (usableEnd - priAddr)) {
        return 0;
    }

    inuseAddr = 0ULL;
    if (!Bc250PhxDcn314DecodeEarliestInuse(Pipe0->EarliestInuseHi1,
                                           Pipe0->EarliestInuseLo,
                                           Pipe0->EarliestInuseHi2,
                                           0u,
                                           &inuseAddr)) {
        return 0;
    }
    if (inuseAddr < VramMcBase || inuseAddr >= usableEnd || alignedSpanBytes > (usableEnd - inuseAddr)) {
        return 0;
    }

    Out->Needed = 1u;
    Out->Width = Otg->HActive;
    Out->Height = Otg->VActive;
    Out->PitchPixels = targetPitchPixels;
    Out->PitchBytes = (uint32_t)pitchBytes64;
    Out->FetchSpanBytes = alignedSpanBytes;
    Out->ViewportStartReg = 0u;
    Out->ViewportDimReg =
        (Otg->HActive & BC250_PHX_DCN314_VIEWPORT_WIDTH_MASK) |
        ((Otg->VActive & BC250_PHX_DCN314_VIEWPORT_HEIGHT_MASK) << BC250_PHX_DCN314_VIEWPORT_HEIGHT_SHIFT);
    Out->SurfacePitchVal = (targetPitchPixels - 1u) & BC250_PHX_DCN314_SURFACE_PITCH_MASK;
    Out->DsclAutocalReg = 0u;
    Out->DsclControlReg = 0u;
    Out->RecoutStartReg = 0u;
    Out->RecoutSizeReg =
        ((Otg->HActive << BC250_PHX_DCN314_RECOUT_WIDTH_SHIFT) & BC250_PHX_DCN314_RECOUT_WIDTH_MASK) |
        ((Otg->VActive << BC250_PHX_DCN314_RECOUT_HEIGHT_SHIFT) & BC250_PHX_DCN314_RECOUT_HEIGHT_MASK);
    Out->MpcSizeReg =
        ((Otg->HActive << BC250_PHX_DCN314_MPC_WIDTH_SHIFT) & BC250_PHX_DCN314_MPC_WIDTH_MASK) |
        ((Otg->VActive << BC250_PHX_DCN314_MPC_HEIGHT_SHIFT) & BC250_PHX_DCN314_MPC_HEIGHT_MASK);
    if (sclMode == BC250_PHX_DCN314_DSCL_MODE_DSCL_BYPASS) {
        /* Keep DSCL_MODE_DSCL_BYPASS (6): bypasses scaler without powering on LUT RAM. */
        Out->SclModeVal = (Dscl0->SclMode & ~BC250_PHX_DCN314_DSCL_MODE_MASK) |
                          BC250_PHX_DCN314_DSCL_MODE_DSCL_BYPASS;
        Out->NeedsDsclMemPowerOn = 0u;
    } else {
        Out->SclModeVal = Dscl0->SclMode & ~BC250_PHX_DCN314_DSCL_MODE_MASK;
        Out->NeedsDsclMemPowerOn =
            ((Dscl0->MemPwrCtrl & BC250_PHX_DCN314_DSCL_LUT_MEM_PWR_FORCE_MASK) != 0u) ? 1u : 0u;
    }
    Out->LbDataFormatReg = 0u;
    Out->LbMemoryCtrlReg =
        (BC250_PHX_DCN314_LB_MAX_PARTITIONS_DEFAULT << BC250_PHX_DCN314_LB_MAX_PARTITIONS_SHIFT) &
        BC250_PHX_DCN314_LB_MAX_PARTITIONS_MASK;
    return 1;
}

#if defined(__cplusplus)
}
#endif

#endif /* BC250_PHOENIX_DCN314_REGS_H */
