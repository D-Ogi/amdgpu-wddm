/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Host unit tests for Wave D1b DCN 2.01 OPP/FMT0 10-bit, CM0/1+MPCC_OGAM0/1 bypass,
// and PHYPLLA_PIXCLK_RESYNC_CNTL deep-color divider. Plain C, local MMIO model.
#include <stdio.h>
#include <string.h>
#include "../regs.generated.h"
#include "dcn_2_0_1_sh_mask.h"
#include "../../shim/bc250_dcn201_pipe.h"

static unsigned checks, failures;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; printf("FAIL %u: %s\n", (unsigned)__LINE__, #x); } } while (0)
#define REG(n) BC250_REG_DMU_##n

typedef struct MODEL {
    unsigned long reg[65536];
    unsigned access, failAt, after;
} MODEL;
static MODEL model;

static long Read(void* p, unsigned long r, unsigned long* v)
{
    MODEL* m = (MODEL*)p;
    ++m->access;
    if (m->failAt && m->access > m->failAt) ++m->after;
    if (m->access == m->failAt) return BC250_DISP_STATUS_DEVICE;
    CHECK(r / 4u < 65536u);
    *v = m->reg[r / 4u];
    return 0;
}
static long Write(void* p, unsigned long r, unsigned long v)
{
    MODEL* m = (MODEL*)p;
    ++m->access;
    if (m->failAt && m->access > m->failAt) ++m->after;
    if (m->access == m->failAt) return BC250_DISP_STATUS_DEVICE;
    CHECK(r / 4u < 65536u);
    m->reg[r / 4u] = v;
    return 0;
}
static void Stall(void* p, unsigned long us) { (void)p; (void)us; }

static unsigned long field(unsigned long reg, unsigned long mask)
{
    return Bc250DispGet(model.reg[reg / 4u], mask);
}

static void initBlanked(BC250_DISP_IO* io)
{
    memset(&model, 0, sizeof(model));
    memset(io, 0, sizeof(*io));
    io->Context = &model;
    io->Read = Read;
    io->Write = Write;
    io->Stall = Stall;
    io->BudgetUs = 100000u;
    model.reg[REG(HUBP0_DCHUBP_CNTL) / 4u] =
        HUBP0_DCHUBP_CNTL__HUBP_BLANK_EN_MASK |
        HUBP0_DCHUBP_CNTL__HUBP_TTU_DISABLE_MASK |
        HUBP0_DCHUBP_CNTL__HUBP_NO_OUTSTANDING_REQ_MASK;
}

static BC250_DML201_PLAN makePlan(unsigned width, unsigned height, unsigned htotal)
{
    BC250_DML201_PLAN p;
    memset(&p, 0, sizeof(p));
    p.Valid = 1;
    p.Destination.hactive = width;
    p.Destination.vactive = height;
    p.Destination.htotal = htotal;
    return p;
}

int main(void)
{
    BC250_DISP_IO io;
    BC250_DML201_PLAN plan = makePlan(1920u, 1080u, 2200u);
    unsigned failAt, totalOps;

    // 1. OutputProgramEx at 10 bpc DP: FMT0 TRUN10 (depth=2, round mode=1), DYN_EXP 10->12 (en=1, mode=0),
    //    clamping full range, spatial dither off, DPG0 10-bit solid black.
    initBlanked(&io);
    CHECK(Bc250Dcn201OutputProgramEx(&io, &plan, 10u, 0u) == 0);
    CHECK(field(REG(FMT0_FMT_BIT_DEPTH_CONTROL), FMT0_FMT_BIT_DEPTH_CONTROL__FMT_TRUNCATE_EN_MASK) == 1ul);
    CHECK(field(REG(FMT0_FMT_BIT_DEPTH_CONTROL), FMT0_FMT_BIT_DEPTH_CONTROL__FMT_TRUNCATE_DEPTH_MASK) == 2ul);
    CHECK(field(REG(FMT0_FMT_BIT_DEPTH_CONTROL), FMT0_FMT_BIT_DEPTH_CONTROL__FMT_TRUNCATE_MODE_MASK) == 1ul);
    CHECK(field(REG(FMT0_FMT_BIT_DEPTH_CONTROL), FMT0_FMT_BIT_DEPTH_CONTROL__FMT_SPATIAL_DITHER_EN_MASK) == 0ul);
    CHECK(field(REG(FMT0_FMT_DYNAMIC_EXP_CNTL), FMT0_FMT_DYNAMIC_EXP_CNTL__FMT_DYNAMIC_EXP_EN_MASK) == 1ul);
    CHECK(field(REG(FMT0_FMT_DYNAMIC_EXP_CNTL), FMT0_FMT_DYNAMIC_EXP_CNTL__FMT_DYNAMIC_EXP_MODE_MASK) == 0ul);
    CHECK(field(REG(FMT0_FMT_CLAMP_CNTL), FMT0_FMT_CLAMP_CNTL__FMT_CLAMP_DATA_EN_MASK) == 1ul);
    CHECK(field(REG(FMT0_FMT_CLAMP_CNTL), FMT0_FMT_CLAMP_CNTL__FMT_CLAMP_COLOR_FORMAT_MASK) == 0ul);
    CHECK(field(REG(FMT0_FMT_CONTROL), FMT0_FMT_CONTROL__FMT_PIXEL_ENCODING_MASK) == 0ul);
    CHECK(field(REG(DPG0_DPG_CONTROL), DPG0_DPG_CONTROL__DPG_EN_MASK) == 1ul);
    CHECK(field(REG(DPG0_DPG_COLOUR_B_CB), DPG0_DPG_COLOUR_B_CB__DPG_COLOUR0_B_CB_MASK) == 0ul);
    CHECK(field(REG(DPG0_DPG_CONTROL), DPG0_DPG_CONTROL__DPG_DYNAMIC_RANGE_MASK) == 0ul);

    // 2. OutputProgram (8 bpc DP): restores FMT0 TRUN8 (depth=1, mode=0) and DYN_EXP 8->12 (en=1, mode=1).
    initBlanked(&io);
    CHECK(Bc250Dcn201OutputProgram(&io, &plan) == 0);
    CHECK(field(REG(FMT0_FMT_BIT_DEPTH_CONTROL), FMT0_FMT_BIT_DEPTH_CONTROL__FMT_TRUNCATE_EN_MASK) == 1ul);
    CHECK(field(REG(FMT0_FMT_BIT_DEPTH_CONTROL), FMT0_FMT_BIT_DEPTH_CONTROL__FMT_TRUNCATE_DEPTH_MASK) == 1ul);
    CHECK(field(REG(FMT0_FMT_BIT_DEPTH_CONTROL), FMT0_FMT_BIT_DEPTH_CONTROL__FMT_TRUNCATE_MODE_MASK) == 0ul);
    CHECK(field(REG(FMT0_FMT_DYNAMIC_EXP_CNTL), FMT0_FMT_DYNAMIC_EXP_CNTL__FMT_DYNAMIC_EXP_EN_MASK) == 1ul);
    CHECK(field(REG(FMT0_FMT_DYNAMIC_EXP_CNTL), FMT0_FMT_DYNAMIC_EXP_CNTL__FMT_DYNAMIC_EXP_MODE_MASK) == 1ul);

    // 3. OutputProgramEx at 10 bpc HDMI and 8 bpc DVI (DVI disables dynamic expansion; 10 bpc DVI refused).
    initBlanked(&io);
    CHECK(Bc250Dcn201OutputProgramEx(&io, &plan, 10u, 3u) == 0);
    CHECK(field(REG(FMT0_FMT_BIT_DEPTH_CONTROL), FMT0_FMT_BIT_DEPTH_CONTROL__FMT_TRUNCATE_DEPTH_MASK) == 2ul);
    CHECK(field(REG(FMT0_FMT_DYNAMIC_EXP_CNTL), FMT0_FMT_DYNAMIC_EXP_CNTL__FMT_DYNAMIC_EXP_EN_MASK) == 1ul);
    CHECK(field(REG(FMT0_FMT_DYNAMIC_EXP_CNTL), FMT0_FMT_DYNAMIC_EXP_CNTL__FMT_DYNAMIC_EXP_MODE_MASK) == 0ul);

    initBlanked(&io);
    CHECK(Bc250Dcn201OutputProgramEx(&io, &plan, 8u, 2u) == 0);
    CHECK(field(REG(FMT0_FMT_DYNAMIC_EXP_CNTL), FMT0_FMT_DYNAMIC_EXP_CNTL__FMT_DYNAMIC_EXP_EN_MASK) == 0ul);
    CHECK(field(REG(FMT0_FMT_BIT_DEPTH_CONTROL), FMT0_FMT_BIT_DEPTH_CONTROL__FMT_TRUNCATE_DEPTH_MASK) == 1ul);

    // Negative argument controls before MMIO + unblanked HUBP refusal.
    initBlanked(&io); CHECK(Bc250Dcn201OutputProgramEx(&io, &plan, 10u, 2u) == BC250_DISP_STATUS_INVALID && !model.access);
    initBlanked(&io); CHECK(Bc250Dcn201OutputProgramEx(&io, &plan, 12u, 0u) == BC250_DISP_STATUS_INVALID && !model.access);
    initBlanked(&io); CHECK(Bc250Dcn201OutputProgramEx(&io, &plan, 8u, 1u) == BC250_DISP_STATUS_INVALID && !model.access);
    initBlanked(&io); model.reg[REG(HUBP0_DCHUBP_CNTL) / 4u] = 0ul;
    CHECK(Bc250Dcn201OutputProgramEx(&io, &plan, 10u, 0u) == BC250_DISP_STATUS_BUSY);

    // 4. OutputBlankEx at 10 bpc unblank/blank + invalid bpc refusal.
    initBlanked(&io);
    CHECK(Bc250Dcn201OutputBlankEx(&io, 1920u, 1080u, 1, 10u) == 0);
    CHECK(field(REG(DPG0_DPG_CONTROL), DPG0_DPG_CONTROL__DPG_EN_MASK) == 1ul);
    CHECK(Bc250Dcn201OutputBlankEx(&io, 1920u, 1080u, 0, 10u) == 0);
    CHECK(field(REG(DPG0_DPG_CONTROL), DPG0_DPG_CONTROL__DPG_EN_MASK) == 0ul);
    initBlanked(&io);
    CHECK(Bc250Dcn201OutputBlankEx(&io, 1920u, 1080u, 0, 12u) == BC250_DISP_STATUS_INVALID && !model.access);

    // 5. ColorBypass on Pipe 0 and Pipe 1: forces CM_BYPASS=1 and clears all LUT/matrix modes while preserving CM_3DLUT_SIZE.
    initBlanked(&io);
    model.reg[REG(CM0_CM_CONTROL) / 4u] = 0ul;
    model.reg[REG(CM0_CM_ICSC_CONTROL) / 4u] = 1ul;
    model.reg[REG(CM0_CM_DGAM_CONTROL) / 4u] = 3ul;
    model.reg[REG(CM0_CM_GAMUT_REMAP_CONTROL) / 4u] = 2ul;
    model.reg[REG(CM0_CM_SHAPER_CONTROL) / 4u] = 1ul;
    model.reg[REG(CM0_CM_3DLUT_MODE) / 4u] = CM0_CM_3DLUT_MODE__CM_3DLUT_SIZE_MASK | 2ul;
    model.reg[REG(CM0_CM_BLNDGAM_CONTROL) / 4u] = 2ul;
    model.reg[REG(MPCC_OGAM0_MPCC_OGAM_MODE) / 4u] = 1ul;
    CHECK(Bc250Dcn201ColorBypass(&io, 0u) == 0);
    CHECK(field(REG(CM0_CM_CONTROL), CM0_CM_CONTROL__CM_BYPASS_MASK) == 1ul);
    CHECK(model.reg[REG(CM0_CM_ICSC_CONTROL) / 4u] == 0ul);
    CHECK(field(REG(CM0_CM_DGAM_CONTROL), CM0_CM_DGAM_CONTROL__CM_DGAM_LUT_MODE_MASK) == 0ul);
    CHECK(model.reg[REG(CM0_CM_GAMUT_REMAP_CONTROL) / 4u] == 0ul);
    CHECK(field(REG(CM0_CM_SHAPER_CONTROL), CM0_CM_SHAPER_CONTROL__CM_SHAPER_LUT_MODE_MASK) == 0ul);
    CHECK(model.reg[REG(CM0_CM_3DLUT_MODE) / 4u] == CM0_CM_3DLUT_MODE__CM_3DLUT_SIZE_MASK);
    CHECK(field(REG(CM0_CM_BLNDGAM_CONTROL), CM0_CM_BLNDGAM_CONTROL__CM_BLNDGAM_LUT_MODE_MASK) == 0ul);
    CHECK(model.reg[REG(MPCC_OGAM0_MPCC_OGAM_MODE) / 4u] == 0ul);

    initBlanked(&io);
    model.reg[REG(CM1_CM_DGAM_CONTROL) / 4u] = 4ul;
    model.reg[REG(MPCC_OGAM1_MPCC_OGAM_MODE) / 4u] = 2ul;
    CHECK(Bc250Dcn201ColorBypass(&io, 1u) == 0);
    CHECK(field(REG(CM1_CM_CONTROL), CM1_CM_CONTROL__CM_BYPASS_MASK) == 1ul);
    CHECK(field(REG(CM1_CM_DGAM_CONTROL), CM1_CM_DGAM_CONTROL__CM_DGAM_LUT_MODE_MASK) == 0ul);
    CHECK(model.reg[REG(MPCC_OGAM1_MPCC_OGAM_MODE) / 4u] == 0ul);
    initBlanked(&io);
    CHECK(Bc250Dcn201ColorBypass(&io, 2u) == BC250_DISP_STATUS_INVALID && !model.access);

    // 6. PhyPllDeepColor: 1 for HDMI 10 bpc, 0 for HDMI 8 bpc / DP 8&10 bpc / DVI 8 bpc; preserves sibling enable bits.
    {
        const unsigned long sibling =
            PHYPLLA_PIXCLK_RESYNC_CNTL__PHYPLLA_PIXCLK_RESYNC_ENABLE_MASK |
            PHYPLLA_PIXCLK_RESYNC_CNTL__PHYPLLA_PIXCLK_ENABLE_MASK;
        initBlanked(&io);
        model.reg[REG(PHYPLLA_PIXCLK_RESYNC_CNTL) / 4u] =
            sibling | PHYPLLA_PIXCLK_RESYNC_CNTL__PHYPLLA_PIXCLK_DOUBLE_RATE_ENABLE_MASK;
        CHECK(Bc250Dcn201PhyPllDeepColor(&io, 3u, 10u) == 0);
        CHECK(field(REG(PHYPLLA_PIXCLK_RESYNC_CNTL), PHYPLLA_PIXCLK_RESYNC_CNTL__PHYPLLA_DCCG_DEEP_COLOR_CNTL_MASK) == 1ul);
        CHECK(field(REG(PHYPLLA_PIXCLK_RESYNC_CNTL), PHYPLLA_PIXCLK_RESYNC_CNTL__PHYPLLA_PIXCLK_DOUBLE_RATE_ENABLE_MASK) == 0ul);
        CHECK((model.reg[REG(PHYPLLA_PIXCLK_RESYNC_CNTL) / 4u] & sibling) == sibling);

        CHECK(Bc250Dcn201PhyPllDeepColor(&io, 3u, 8u) == 0);
        CHECK(field(REG(PHYPLLA_PIXCLK_RESYNC_CNTL), PHYPLLA_PIXCLK_RESYNC_CNTL__PHYPLLA_DCCG_DEEP_COLOR_CNTL_MASK) == 0ul);
        CHECK(Bc250Dcn201PhyPllDeepColor(&io, 0u, 10u) == 0);
        CHECK(field(REG(PHYPLLA_PIXCLK_RESYNC_CNTL), PHYPLLA_PIXCLK_RESYNC_CNTL__PHYPLLA_DCCG_DEEP_COLOR_CNTL_MASK) == 0ul);
        CHECK(Bc250Dcn201PhyPllDeepColor(&io, 2u, 8u) == 0);
        CHECK(field(REG(PHYPLLA_PIXCLK_RESYNC_CNTL), PHYPLLA_PIXCLK_RESYNC_CNTL__PHYPLLA_DCCG_DEEP_COLOR_CNTL_MASK) == 0ul);
        initBlanked(&io); CHECK(Bc250Dcn201PhyPllDeepColor(&io, 2u, 10u) == BC250_DISP_STATUS_INVALID && !model.access);
        initBlanked(&io); CHECK(Bc250Dcn201PhyPllDeepColor(&io, 3u, 12u) == BC250_DISP_STATUS_INVALID && !model.access);
        initBlanked(&io); CHECK(Bc250Dcn201PhyPllDeepColor(&io, 1u, 8u) == BC250_DISP_STATUS_INVALID && !model.access);
    }

    // 7. Exhaustive fault injection across OutputProgramEx(10, DP), ColorBypass(0), and PhyPllDeepColor(HDMI, 10).
    initBlanked(&io); CHECK(Bc250Dcn201OutputProgramEx(&io, &plan, 10u, 0u) == 0); totalOps = model.access;
    for (failAt = 1u; failAt <= totalOps; ++failAt) {
        initBlanked(&io); model.failAt = failAt;
        CHECK(Bc250Dcn201OutputProgramEx(&io, &plan, 10u, 0u) == BC250_DISP_STATUS_DEVICE && !model.after);
    }
    initBlanked(&io); CHECK(Bc250Dcn201ColorBypass(&io, 0u) == 0); totalOps = model.access;
    for (failAt = 1u; failAt <= totalOps; ++failAt) {
        initBlanked(&io); model.failAt = failAt;
        CHECK(Bc250Dcn201ColorBypass(&io, 0u) == BC250_DISP_STATUS_DEVICE && !model.after);
    }
    initBlanked(&io); CHECK(Bc250Dcn201PhyPllDeepColor(&io, 3u, 10u) == 0); totalOps = model.access;
    for (failAt = 1u; failAt <= totalOps; ++failAt) {
        initBlanked(&io); model.failAt = failAt;
        CHECK(Bc250Dcn201PhyPllDeepColor(&io, 3u, 10u) == BC250_DISP_STATUS_DEVICE && !model.after);
    }

    printf("dcn201_pipe_hdr_test: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
