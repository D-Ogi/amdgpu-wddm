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
#define BC250_PHX_DCN314_DCHUBBUB_CTRL_STATUS              0x0537u
#define BC250_PHX_DCN314_DCHUBBUB_ARB_CTRL_STATUS          0x0537u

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

#define BC250_PHX_DCN314_DCHUBP_CNTL_SOFT_RESET            0x00000004u
#define BC250_PHX_DCN314_DCHUBP_CNTL_VTG_SEL_SHIFT         4u
#define BC250_PHX_DCN314_DCHUBP_CNTL_VTG_SEL_MASK          0x000000F0u
#define BC250_PHX_DCN314_DCHUBP_CNTL_UNBOUNDED_REQ_MODE    0x00000400u
#define BC250_PHX_DCN314_DCHUBP_CNTL_SEG_ALLOC_ERR_STATUS  0x00000800u
#define BC250_PHX_DCN314_DCHUBP_CNTL_TTU_DISABLE           0x00001000u
#define BC250_PHX_DCN314_DCHUBP_CNTL_UNDERFLOW_STATUS_MASK 0x70000000u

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

#define BC250_PHX_DCN314_CURSOR0_0_CURSOR_CONTROL          0x0678u
#define BC250_PHX_DCN314_CURSOR0_0_CURSOR_SURFACE_ADDRESS  0x0679u
#define BC250_PHX_DCN314_CURSOR0_0_CURSOR_SURFACE_ADDR_HI  0x067Au
#define BC250_PHX_DCN314_CURSOR_CONTROL_ENABLE_MASK        0x00000001u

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

/* ---- OTG0..3 (DMU BASE_IDX = 2, stride 0x80) ------------------------------ */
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

/* ---- DMU seg1 Clocks (DMU BASE_IDX = 1) ----------------------------------- */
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

#define BC250_PHX_DCN314_PWRSEQ0_BL_PWM_CNTL               0x2F19u
#define BC250_PHX_DCN314_BL_ACTIVE_INT_FRAC_CNT_MASK       0x0000FFFFu
#define BC250_PHX_DCN314_BL_PWM_FRACTIONAL_EN_MASK         0x40000000u
#define BC250_PHX_DCN314_BL_PWM_EN_MASK                    0x80000000u

#define BC250_PHX_DCN314_PWRSEQ0_BL_PWM_CNTL2              0x2F1Au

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

    /* 1. Pipe 0 must be actively scanning out (not blanked, OTG0 master enabled). */
    blankEn = ((p0->DchubpCntl & BC250_PHX_DCN314_DCHUBP_CNTL_BLANK_EN) != 0u) ? 1u : 0u;
    otgEn = ((p0->OtgControl & BC250_PHX_DCN314_OTG_CONTROL_MASTER_EN_MASK) != 0u) ? 1u : 0u;
    if (blankEn != 0u || otgEn == 0u) {
        Out->Reason = BC250_PHX_DCN314_PF_ERR_PIPE0_INACTIVE;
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

    /* 6. DCC must be disabled and no secondary DCC enabled. */
    if (dccEn != 0u ||
        (p0->SurfaceControl & BC250_PHX_DCN314_SURFACE_CONTROL_SECONDARY_DCC_EN) != 0u ||
        p0->MetaAddrLo != 0u || (p0->MetaAddrHi & BC250_PHX_DCN314_PRI_ADDR_HIGH_MASK) != 0u) {
        Out->Reason = BC250_PHX_DCN314_PF_ERR_DCC_ENABLED;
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

#if defined(__cplusplus)
}
#endif

#endif /* BC250_PHOENIX_DCN314_REGS_H */
