/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* A synthetic engine and a native DP receiver. No hardware operations. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../kmd/dsc_policy.h"
// Check that a zero link budget stops the search before it reaches the solver.
// The later DML input check rejects the same invalid spread independently.
static unsigned solverCalls;
#define Bc250DscSolveTarget(...) (++solverCalls, Bc250DscSolveTarget(__VA_ARGS__))
#include "../../kmd/dsc_dml201.h"
#undef Bc250DscSolveTarget

typedef struct {
    BC250_DCN_CAPS caps;
    BC250_SINK sink;
    BC250_DSC_DML201_REQUEST request;
} Fixture;

static Fixture f, base;
static BC250_DSC_DML201_PLAN out, empty, saved;
static void *workspace;
static size_t bytes;
static unsigned checks, errors;
#define CHECK(x) do { ++checks; if (!(x)) { ++errors; \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); } } while (0)

static void fixture(unsigned khz, unsigned bpc, unsigned slices, unsigned lanes)
{
    static const uint8_t dsc[16] = {1,0x21,1,3,11,4,1,0,0,1,6,7,8,0,0,0};
    const BC250_TARGET_TIMING fallback = {74250,1280,370,110,40,720,30,5,5,0x1e};
    const BC250_TARGET_TIMING target = {khz,3840,160,48,32,2160,62,3,5,0x1e};
    BC250_SINK *s = &f.sink;
    BC250_DML201_INPUT *p = &f.request.Pipe;
    memset(&f, 0, sizeof(f));
    f.caps = Bc250DcnCaps201;
    f.caps.Dsc = BC250_DCN_FEAT_PROVEN;
    f.caps.DscCount = 1;
    f.caps.DscLineBufBitDepth = 13;
    f.caps.DscMaxThroughputMps = 1200;
    f.caps.DscMaxSliceWidth = 5184;
    f.caps.DscSlicesPerEngineMask = BC250_DSC_SLICE_BIT(slices);
    if (bpc == 10) f.caps.Hdr10 = BC250_DCN_FEAT_PROVEN; /* SDR wire gate only */
    s->Kind = BC250_SINK_DP;
    s->Phase = BC250_SINK_PHASE_READY;
    s->Dpcd[0] = 0x14;
    s->Dpcd[1] = 10;
    s->Dpcd[2] = (uint8_t)(lanes | 0x80u);
    memcpy(s->DscDpcd, dsc, sizeof(dsc));
    s->DscDpcdRead = 1;
    Bc250DpDecodeExtCaps(s->Dpcd, NULL, 0, 0, 0, 0, 1, s->DscDpcd[0], 1, 1,
                         NULL, 0, 0, 0, 0, &s->ExtCaps);
    CHECK(Bc250DpDscParseDpcd(s->DscDpcd, NULL, &s->DscCaps));
    CHECK(s->ExtCaps.DscDecompression && s->ExtCaps.FecCapable);
    s->Info.Reason = BC250_EDID_OK;
    s->Info.Targets[0] = fallback;
    s->Info.Targets[1] = target;
    s->Info.TargetCount = 2;
    s->MaxPixelClockKhz = Bc250DpMaxPixelClockBpc(s->Dpcd, 8);
    s->TargetCount = Bc250EdidTargetList(&s->Info, s->MaxPixelClockKhz,
        f.caps.MaxTargetWidth, f.caps.MaxTargetHeight, s->Targets, BC250_EDID_MAX_MODES);
    CHECK(s->TargetCount == 1 && s->Info.TargetCount == 2);
    CHECK(Bc250TargetTimingEqual(&s->Targets[0], &fallback));
    f.request.TargetIndex = 1;
    f.request.ExternalSst = 1;
    f.request.InputBpc = bpc;
    f.request.LinkRateCode = 10;
    p->HActive = p->PitchPixels = 3840;
    p->HTotal = 4000; p->HFrontPorch = 48; p->HSyncWidth = 32;
    p->VActive = 2160; p->VTotal = 2222; p->VFrontPorch = 3; p->VSyncWidth = 5;
    p->PixelClockKhz = khz; p->DpLanes = lanes; p->OutputBpc = bpc;
    p->Output = BC250_DML201_DP; p->CursorWidth = 256; p->AudioSampleRateKhz = 192;
    p->DchubRefClockKhz = 48000; p->DentistVcoKhz = 3000000;
}

static int plan(void)
{
    return Bc250DscPlanDml201(&f.caps, &f.sink, &f.request, workspace, bytes, &out);
}

static void rejected(unsigned line)
{
    memset(&out, 0xa5, sizeof(out));
    if (plan() || memcmp(&out, &empty, sizeof(out))) {
        fprintf(stderr, "line %u: a rejected candidate left a plan\n", line);
        ++errors;
    }
    ++checks;
}

static void depths(unsigned bpc)
{
    const BC250_DSC_PLAN *t = &out.Transport;
    unsigned extra = bpc == 10 ? 24u : 0u;
    fixture(516000, bpc, 2, 2);
    CHECK(plan());
    CHECK(t->Mode == BC250_DSC_PLAN_DP_SST && t->RequireFec);
    CHECK(t->Lanes == 2 && t->LinkRateCode == 10 && t->TargetBppX16 == 128);
    CHECK(t->AvailableLinkKbps == 4216320 && out.BudgetKbps == 4203671);
    CHECK(t->CompressedKbps == 4194048 && t->NumSlicesH == 2 && t->SliceWidth == 1920);
    CHECK(t->Pps.SliceChunkSize == 1920 && t->Pps.BitsPerComponent == bpc);
    CHECK(out.Packet.Header[1] == 0x10 && out.Packet.Header[2] == 127);
    CHECK((out.Packet.Payload[3] >> 4) == bpc && out.Packet.Payload[5] == 128);
    CHECK(out.Display.Pipe.Valid && !out.Display.Pipe.Assertions);
    CHECK(out.Display.DscClockKhz == 172518 && out.Display.DelayPixels == 2838 + extra);
    CHECK(out.Display.Pipe.VoltageLevel == 1 && out.Display.Pipe.VStartup == 36);
    memcpy(&saved, &out, sizeof(out));
    f.request.Pipe.DpLanes = 1;
    CHECK(!plan() && !memcmp(&out, &empty, sizeof(out)));
    f.request.Pipe.DpLanes = 2;
    CHECK(plan() && !memcmp(&out, &saved, sizeof(out)));

    fixture(1018000, bpc, 4, 4);
    /* A receiver that can also take two slices still needs four here. */
    f.caps.DscSlicesPerEngineMask |= BC250_DSC_SLICE_BIT(2);
    CHECK(plan());
    CHECK(t->NumSlicesH == 4 && t->Pps.SliceChunkSize == 960 && t->Pps.BitsPerComponent == bpc);
    CHECK(out.Display.DscClockKhz == 340355 && out.Display.DelayPixels == 3798 + extra);
    CHECK(out.Display.Pipe.VoltageLevel == 1 && out.Display.Pipe.VStartup == 13);
    CHECK(out.Display.Pipe.Dlg.dst_y_after_scaler == (bpc == 10 ? 1u : 0u));
}

static void rejections(void)
{
    fixture(516000, 8, 2, 2);
    base = f;
#define BAD(field, value) do { f = base; f.field = (value); rejected(__LINE__); } while (0)
    BAD(caps, Bc250DcnCaps201);
    BAD(caps.DscCount, 2);
    BAD(caps.Dsc, BC250_DCN_FEAT_WITNESS);
    BAD(caps.DscMaxThroughputMps, 515);
    BAD(caps.MaxWireBpc, 6);
    BAD(request.Pipe.DentistVcoKhz, 1000000);
    BAD(caps.SupportsDpFec, 0);
    BAD(request.ExternalSst, 0);
    BAD(request.InputBpc, 10);
    BAD(request.Pipe.OutputBpc, 0);
    BAD(caps.DscSlicesPerEngineMask, BC250_DSC_SLICE_BIT(4));
    BAD(request.TargetIndex, 0);
    BAD(request.TargetIndex, 2);
    BAD(request.Pipe.DpLanes, 4);
    BAD(request.LinkRateCode, 20);
    BAD(sink.Status, -1);
    BAD(sink.CleanupStatus, -1);
    BAD(sink.DscDpcdRead, 0);
    BAD(sink.DscBranchRead, 1);
    BAD(sink.ExtCaps.FecCapable, 0);
    BAD(sink.DscCaps.LineBufBitDepth, 12);
    BAD(sink.Info.Targets[1].HSyncOffset, 49);
    BAD(sink.Info.Targets[1].Flags, 0x9e);
#undef BAD
    f = base;
    f.sink.Dpcd[1] = 20;
    f.sink.Dpcd[2] = 0x84;
    f.request.LinkRateCode = 20;
    f.request.Pipe.DpLanes = 4;
    rejected(__LINE__); /* Raw RGB fits. */
    f.request.Pipe.DpLanes = 2;
    rejected(__LINE__); /* The model chooses HBR before HBR2. */
    f.request.Pipe.DpLanes = 1;
    CHECK(plan() && out.Transport.LinkRateCode == 20 && out.Transport.Lanes == 1);
    CHECK(out.Transport.TargetBppX16 == 128 && out.BudgetKbps == 4203671);
    f.request.LinkRateCode = 10;
    rejected(__LINE__); /* The same lane count cannot carry this mode at HBR. */
    f.request.Pipe.DpLanes = 2;
    CHECK(plan());
}

static void boundaries(void)
{
    BC250_DSC_PLAN coarse;
    BC250_DML201_DSC_PLAN model;
    BC250_DML201_DSC_INPUT d = {1, 10, 8, 128, 2};
    fixture(514000, 8, 2, 2);
    CHECK(Bc250DscPlanMode(&f.caps, &f.sink, &f.sink.Info.Targets[1], 8, 0, 10, 0, 0, &coarse));
    CHECK(coarse.TargetBppX16 == 129 && coarse.CompressedKbps == 4209917);
    CHECK(plan() && out.Transport.TargetBppX16 == 128 && out.Transport.CompressedKbps == 4177792);
    f.request.Pipe.ZeroDownspread = 1;
    CHECK(plan() && out.Transport.TargetBppX16 == 128 && out.BudgetKbps == 4216320);
    d.TargetBppX16 = 129;
    CHECK(Bc250Dml201PlanDsc(&f.request.Pipe, &d, workspace, bytes, &model) == BC250_DML201_INVALID);
    d.TargetBppX16 = 128;
    d.InputBpc = 10;
    CHECK(Bc250Dml201PlanDsc(&f.request.Pipe, &d, workspace, bytes, &model) == BC250_DML201_INVALID);
    CHECK(!model.Pipe.Valid && !model.DscClockKhz && !model.DelayPixels);
    d.InputBpc = 8;
    fixture(460000, 8, 2, 2);
    CHECK(plan() && out.Transport.TargetBppX16 == 144 && out.Transport.CompressedKbps == 4198880);
    CHECK(out.Display.DelayPixels == 2781 && out.Packet.Payload[5] == 144);

    fixture(519000, 8, 2, 2);
    CHECK(Bc250Dml201PlanDsc(&f.request.Pipe, &d, workspace, bytes, &model) == BC250_DML201_OK);
    rejected(__LINE__); /* The model alone misses slice overhead. */
    d.LinkRateCode = 20;
    CHECK(Bc250Dml201PlanDsc(&f.request.Pipe, &d, workspace, bytes, &model) != BC250_DML201_OK);
    CHECK(!model.Pipe.Valid && !model.DscClockKhz && !model.DelayPixels);
}

static void engineLimits(void)
{
    BC250_DML201_DSC_PLAN model;
    BC250_DML201_DSC_INPUT d = {1, 10, 8, 128, 2};
    BC250_DML201_INPUT *p = &f.request.Pipe;
    CHECK(Bc250Dml201DscSlices(340000) == 1);
    CHECK(Bc250Dml201DscSlices(340001) == 2);
    CHECK(Bc250Dml201DscSlices(680000) == 2);
    CHECK(Bc250Dml201DscSlices(680001) == 4);

    /* Keep a whole number of pixels per slice and an aligned pitch on
     * both sides of the limit. No receiver filter runs before this test. */
    fixture(514000, 8, 2, 2);
    p->HActive = 5184;
    p->HTotal = p->HActive + 160;
    p->PitchPixels = 5248;
    CHECK(Bc250Dml201PlanDsc(p, &d, workspace, bytes, &model) == BC250_DML201_OK);
    CHECK(model.Pipe.Valid && model.DelayPixels == 3510 && model.DscClockKhz == 171849);
    p->HActive += 2;
    p->HTotal += 2;
    CHECK(Bc250Dml201PlanDsc(p, &d, workspace, bytes, &model) == BC250_DML201_INVALID);
    CHECK(!model.Pipe.Valid && !model.DscClockKhz && !model.DelayPixels);
    p->HActive = p->PitchPixels = 5760;
    p->HTotal = p->HActive + 160;
    CHECK(Bc250Dml201PlanDsc(p, &d, workspace, bytes, &model) == BC250_DML201_INVALID);

    p->HActive = p->PitchPixels = 3840;
    p->HFrontPorch = 8;
    p->HSyncWidth = 8;
    p->HTotal = p->HActive + 31;
    CHECK(Bc250Dml201PlanDsc(p, &d, workspace, bytes, &model) == BC250_DML201_INVALID);
    p->HTotal = p->HActive + 160;
    p->HSyncWidth = 7;
    CHECK(Bc250Dml201PlanDsc(p, &d, workspace, bytes, &model) == BC250_DML201_INVALID);
    p->HSyncWidth = 8;
    p->VFrontPorch = p->VSyncWidth = 1;
    p->VTotal = p->VActive + 2;
    CHECK(Bc250Dml201PlanDsc(p, &d, workspace, bytes, &model) == BC250_DML201_INVALID);
}

static void capacityLimits(void)
{
    BC250_DML201_DSC_INPUT d = {1, 10, 8, 128, 2};
    BC250_DML201_DSC_PLAN model, zero = {0};
    fixture(516000, 8, 2, 2);
    f.caps.MaxWireBpc = 8;
    f.sink.DscDpcd[2] = 0; /* 1 KiB blocks */
    f.sink.DscDpcd[3] = 1;
    CHECK(Bc250DpDscParseDpcd(f.sink.DscDpcd, NULL, &f.sink.DscCaps));
    CHECK(f.sink.DscCaps.RcBufferBytes == 2048 && plan());
    CHECK(out.Transport.Pps.RcBits == 15744 && out.Transport.Pps.RcModelSize == 8192);
    f.sink.DscDpcd[3] = 0;
    CHECK(Bc250DpDscParseDpcd(f.sink.DscDpcd, NULL, &f.sink.DscCaps));
    CHECK(f.sink.DscCaps.RcBufferBytes == 1024);
    rejected(__LINE__);

    fixture(516000, 8, 2, 2);
    f.request.Pipe.DentistVcoKhz = 1045448;
    CHECK(plan() && out.Display.Pipe.DispClockKhz == 522724 && out.Display.Pipe.DppClockKhz == 517548);
    CHECK(out.Display.Pipe.DispClkDid == 8 && out.Display.Pipe.DppClkDid == 8);
    --f.request.Pipe.DentistVcoKhz;
    memset(&model, 0xa5, sizeof(model));
    CHECK(Bc250Dml201PlanDsc(&f.request.Pipe, &d, workspace, bytes, &model) == BC250_DML201_UNSUPPORTED);
    CHECK(!memcmp(&model, &zero, sizeof(model)));
    rejected(__LINE__);
}

static void clockLimits(void)
{
    BC250_DML201_INPUT *p = &f.request.Pipe;
    BC250_DML201_DSC_INPUT d = {1, 20, 8, 224, 1};
    BC250_DML201_DSC_PLAN model, zero = {0};
    const BC250_TARGET_TIMING target = {293000,1920,280,88,44,1080,45,4,5,0x1e};
    fixture(293000, 8, 1, 1);
    f.sink.Info.Targets[1] = target;
    f.sink.Dpcd[1] = f.request.LinkRateCode = 20;
    p->HActive = p->PitchPixels = 1920;
    p->HTotal = 2200; p->HFrontPorch = 88; p->HSyncWidth = 44;
    p->VActive = 1080; p->VTotal = 1125; p->VFrontPorch = 4; p->VSyncWidth = 5;

    /* DID 66 gives exactly 300 MHz in row 0. At 5 GHz the model can use
     * 67 quarter steps but DID 65 selects 66 and exceeds the row limit. */
    p->DentistVcoKhz = 5100000;
    CHECK(plan() && out.Display.Pipe.VoltageLevel == 0 && out.Transport.TargetBppX16 == 224);
    CHECK(out.Display.Pipe.DispClkDid == 66 && out.Display.Pipe.DppClkDid == 66);
    saved = out;
    p->DentistVcoKhz = 5000000;
    rejected(__LINE__);
    memset(&model, 0xa5, sizeof(model));
    CHECK(Bc250Dml201PlanDsc(p, &d, workspace, bytes, &model) == BC250_DML201_UNSUPPORTED);
    CHECK(!memcmp(&model, &zero, sizeof(model)));
    p->DentistVcoKhz = 5100000;
    CHECK(plan() && !memcmp(&out, &saved, sizeof(out)));

    /* A fractional kHz over the ceiling must not truncate to success. */
    f.sink.Info.Targets[1].PixelClockKhz = p->PixelClockKhz = 291000;
    p->DentistVcoKhz = 4950000;
    CHECK(plan() && out.Display.Pipe.VoltageLevel == 0 && out.Display.Pipe.DispClkDid == 65);
    ++p->DentistVcoKhz;
    rejected(__LINE__);

    /* The rounded 1091034 kHz request needs DID 9 in row 1. */
    fixture(1077000, 8, 4, 4);
    f.sink.Dpcd[1] = f.request.LinkRateCode = 20;
    p->DentistVcoKhz = 2454827;
    CHECK(plan() && out.Display.Pipe.VoltageLevel == 1 && out.Display.Pipe.DispClkDid == 9);
    --p->DentistVcoKhz;
    rejected(__LINE__);
}

static void hbr3(void)
{
    fixture(750000, 8, 4, 1);
    f.sink.Dpcd[1] = 30;
    f.request.LinkRateCode = 20;
    rejected(__LINE__); /* HBR2 cannot carry this timing on one lane. */
    f.request.LinkRateCode = 30;
    CHECK(plan() && out.Transport.LinkRateCode == 30 && out.Transport.Lanes == 1);
    CHECK(out.Transport.TargetBppX16 == 128 && out.Transport.CompressedKbps == 6192000);
    CHECK(out.Transport.NumSlicesH == 4 && out.Transport.Pps.SliceChunkSize == 960);
    CHECK(out.Display.DscClockKhz == 250753 && out.Display.DelayPixels == 3798);
}

static void test_verify(void)
{
    BC250_DP_DSC_TRAIN link,zero;
    const BC250_DSC_DML201_PLAN *selected=&saved;
    memset(&zero,0,sizeof(zero));
    fixture(516000,8,2,2);
    CHECK(plan());
    memcpy(&saved,&out,sizeof(saved));
#define VERIFY() Bc250DscDml201Training(&f.caps,&f.sink,&f.request,selected,workspace,bytes,&out,&link)
    CHECK(VERIFY());
    CHECK(link.Rate==10 && link.Lanes==2 && !link.ZeroDownspread);
    CHECK(link.PayloadKbps==4194048 && link.BudgetKbps==4203671);
    base=f;
    f.request.Pipe.ZeroDownspread=2u;
    solverCalls=0;
    CHECK(!plan());
    CHECK(solverCalls==0);
    CHECK(memcmp(&out,&empty,sizeof(out))==0);
    f=base;
    solverCalls=0;
    CHECK(plan());
    CHECK(solverCalls==1);
#define REFUSE(change) do { f=base; memset(&link,0xa5,sizeof(link)); change; \
    CHECK(!VERIFY() && !memcmp(&link,&zero,sizeof(link))); } while(0)
    REFUSE(f.caps=Bc250DcnCaps201);
    REFUSE(f.request.LinkRateCode=20);
    REFUSE(f.request.Pipe.DpLanes=1);
    REFUSE(f.request.Pipe.ZeroDownspread=1);
    REFUSE(f.sink.ExtCaps.FecCapable=0);
    REFUSE(f.sink.DscDpcdRead=0);
    REFUSE(f.sink.Dpcd[5]=1);
    REFUSE(saved.Packet.Payload[5]^=1);saved.Packet.Payload[5]^=1;
    REFUSE(saved.Display.DelayPixels++);
    --saved.Display.DelayPixels;
    REFUSE(saved.Transport.RequireFec=0);saved.Transport.RequireFec=1;
    REFUSE(saved.BudgetKbps++);--saved.BudgetKbps;
    REFUSE(selected=&out);selected=&saved;
    f=base;
    CHECK(VERIFY());
    fixture(750000,8,4,1);
    f.sink.Dpcd[1]=30;
    f.request.LinkRateCode=30;
    CHECK(plan());
    memcpy(&saved,&out,sizeof(saved));
    CHECK(VERIFY());
    CHECK(link.Rate==30 && link.Lanes==1 && link.PayloadKbps==6192000 && link.BudgetKbps==6305506);
    f.request.LinkRateCode=20;
    CHECK(!VERIFY() && !memcmp(&link,&zero,sizeof(link)));
#undef REFUSE
#undef VERIFY
}

int main(void)
{
    bytes = Bc250Dml201WorkspaceSize();
    workspace = malloc(bytes);
    if (!bytes || !workspace) return 2;
    memset(workspace, 0xa5, bytes);
    depths(8);
    depths(10);
    rejections();
    boundaries();
    engineLimits();
    capacityLimits();
    clockLimits();
    hbr3();
    test_verify();
    free(workspace);
    printf("DML201 DSC: %u checks, %u errors\n", checks, errors);
    return errors ? 1 : 0;
}
