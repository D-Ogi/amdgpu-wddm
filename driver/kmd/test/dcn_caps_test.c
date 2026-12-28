/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Host test of per-IP display capabilities and promotion gates in dcn_caps.h.
// Compiled in both release and lab flavours (with/without AMDGPU_WDDM_LAB_FLAVOUR).
#include <stdio.h>
#include <string.h>
#include "../dcn_caps.h"
#include "../device_profile.h"
#include "../display_backend.h"

static unsigned g_checks, g_failures;
#define CHECK(x) do { ++g_checks; if (!(x)) { ++g_failures; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

static void CheckDisplayInventory(void)
{
    BC250_DCN_CAPS row = Bc250DcnCaps201;
    BC250_DISPLAY_INVENTORY inv;
    BC250_DISPLAY_BACKEND phx = Bc250DisplayBackendSelectForProfile(1u, BC250_DCN_3_1_4, 0);

    inv = Bc250DisplayStartInventory(BC250_DISPLAY_BACKEND_NONE, &row);
    CHECK(!inv.Pipes && !inv.TimingGenerators && !inv.Sources && !inv.Children);
    inv = Bc250DisplayStartInventory((BC250_DISPLAY_BACKEND)99, &row);
    CHECK(!inv.Pipes && !inv.TimingGenerators && !inv.Sources && !inv.Children);
    inv = Bc250DisplayStartInventory(BC250_DISPLAY_BACKEND_DCN_2_01, &row);
    CHECK(inv.Pipes == 4u && inv.TimingGenerators == 2u);
    CHECK(inv.Sources == 1u && inv.Children == 1u);
    inv = Bc250DisplayStartInventory(phx, 0);
    CHECK(inv.Pipes == 4u && inv.TimingGenerators == 4u);
    CHECK(inv.Sources == 1u && inv.Children == 1u);
    inv = Bc250DisplayStartInventory(Bc250DisplayBackendSelectForProfile(0u, BC250_DCN_3_1_4, 0), 0);
    CHECK(!inv.Pipes && !inv.TimingGenerators && !inv.Sources && !inv.Children);
    inv = Bc250DisplayStartInventory(Bc250DisplayBackendSelectForProfile(1u, 999u, 0), 0);
    CHECK(!inv.Pipes && !inv.TimingGenerators && !inv.Sources && !inv.Children);
    CHECK(!Bc250DcnCapsForPci(0x1002u, 0x15bfu));
    inv = Bc250DisplayStartInventory(BC250_DISPLAY_BACKEND_DCN_2_01, 0);
    CHECK(!inv.Sources && !inv.Children);
    row.Pipes = 10u;
    row.TimingGenerators = 7u;
    inv = Bc250DisplayStartInventory(BC250_DISPLAY_BACKEND_DCN_2_01, &row);
    CHECK(inv.Pipes == 10u && inv.TimingGenerators == 7u);
    CHECK(inv.Sources == 1u && inv.Children == 1u);
    row.TimingGenerators = 0u;
    inv = Bc250DisplayStartInventory(BC250_DISPLAY_BACKEND_DCN_2_01, &row);
    CHECK(!inv.Sources && !inv.Children);
    row.TimingGenerators = 2u;
    row.Pipes = 0u;
    inv = Bc250DisplayStartInventory(BC250_DISPLAY_BACKEND_DCN_2_01, &row);
    CHECK(!inv.Sources && !inv.Children);
    row = Bc250DcnCaps201;
    row.Version = BC250_DCN_3_1_4;
    inv = Bc250DisplayStartInventory(BC250_DISPLAY_BACKEND_DCN_2_01, &row);
    CHECK(!inv.Sources && !inv.Children);
}

int main(void)
{
    const BC250_DCN_CAPS* c = Bc250DcnCapsForPci(0x1002u, 0x13FEu);
    BC250_DCN_CAPS synth;

    CheckDisplayInventory();
    CHECK(c == &Bc250DcnCaps201);
    CHECK(Bc250DcnCapsForPci(0x1002u, 0x9999u) == 0);
    CHECK(Bc250DcnCapsForPci(0x10DEu, 0x13FEu) == 0);
    CHECK(Bc250DcnCapsForPciId(0x13FE1002ul) == &Bc250DcnCaps201);
    CHECK(Bc250DcnCapsForPciId(0ul) == 0);

    // Verified DCN 2.01 hardware facts from Linux dcn201_resource.c:
    // 4 pipes, 2 timing generators, 0 DSC engines, no HPO FRL/DP2.0, DCN2 color, OPTC2 DRR, 10bpc wire.
    CHECK(c->Version == BC250_DCN_2_01);
    CHECK(c->Pipes == 4u && c->TimingGenerators == 2u);
    CHECK(c->MaxTargetWidth == 7680u && c->MaxTargetHeight == 4320u);
    CHECK(Bc250DcnCapsMaxTargetWidth(c) == 7680ul && Bc250DcnCapsMaxTargetHeight(c) == 4320ul);
    CHECK(Bc250DcnCapsMaxTargetWidth(0) == 4096ul && Bc250DcnCapsMaxTargetHeight(0) == 2160ul);
    synth = *c;
    synth.MaxTargetWidth = 0u;
    synth.MaxTargetHeight = 0u;
    CHECK(Bc250DcnCapsMaxTargetWidth(&synth) == 4096ul && Bc250DcnCapsMaxTargetHeight(&synth) == 2160ul);
    CHECK(c->DscCount == 0u && c->HpoFrlCount == 0u && c->HpoDpLinkCount == 0u);
    CHECK(c->DscMaxSliceWidth == 0u && c->DscLineBufBitDepth == 0u &&
          c->DscMaxThroughputMps == 0u && c->DscSlicesPerEngineMask == 0u);
#if BC250_DCN_DSC_ANY_PROVEN != 0 || BC250_DCN_DSC_ANY_WITNESS != 0
#error "Wave D4a expects zero PROVEN/WITNESS DSC rows until a DscCount > 0 ASIC is added"
#endif
    CHECK(c->ColorArch == BC250_DCN_COLOR_DCN2 && c->DrrArch == BC250_DCN_DRR_OPTC2);
    CHECK(c->MaxWireBpc == 10u && c->SupportsYCbCr420 == 1u && c->SupportsDpFec == 1u && c->SupportsPconFrl == 1u);

    // Wave D1c promotes Hdr10, Wave D2c promotes Vrr, and Wave D3 promotes Pcon to WITNESS on DCN 2.01 (lab only); other gates remain NONE.
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    CHECK(Bc250DcnCapsHdr10(c));
    CHECK(Bc250DcnCapsVrr(c));
    CHECK(Bc250DcnCapsPcon(c));
#else
    CHECK(!Bc250DcnCapsHdr10(c));
    CHECK(!Bc250DcnCapsVrr(c));
    CHECK(!Bc250DcnCapsPcon(c));
#endif
    CHECK(!Bc250DcnCapsHdrFp16(c, 0) && !Bc250DcnCapsHdrFp16(c, 1));
    CHECK(!Bc250DcnCapsDsc(c));
    CHECK(!Bc250DcnCapsPconDsc(c));

    // NULL row fails closed on every helper.
    CHECK(!Bc250DcnCapsHdr10(0) && !Bc250DcnCapsHdrFp16(0, 1));
    CHECK(!Bc250DcnCapsVrr(0) && !Bc250DcnCapsPcon(0));
    CHECK(!Bc250DcnCapsDsc(0) && !Bc250DcnCapsPconDsc(0));

    // Hard hardware-fact invariant: DscCount == 0 ALWAYS refuses DSC and PCON-DSC, even if Dsc == PROVEN.
    synth = *c;
    synth.DscCount = 0u;
    synth.Dsc = BC250_DCN_FEAT_PROVEN;
    synth.Pcon = BC250_DCN_FEAT_PROVEN;
    CHECK(Bc250DcnCapsPcon(&synth));
    CHECK(!Bc250DcnCapsDsc(&synth));
    CHECK(!Bc250DcnCapsPconDsc(&synth));

    // Synthetic DCN 3.x-like row with hardware DSC engines admits DSC and PCON-DSC only when gated.
    synth.DscCount = 4u;
    synth.Dsc = BC250_DCN_FEAT_NONE;
    CHECK(!Bc250DcnCapsDsc(&synth) && !Bc250DcnCapsPconDsc(&synth));
    synth.Dsc = BC250_DCN_FEAT_WITNESS;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    CHECK(Bc250DcnCapsDsc(&synth) && Bc250DcnCapsPconDsc(&synth));
#else
    CHECK(!Bc250DcnCapsDsc(&synth) && !Bc250DcnCapsPconDsc(&synth));
#endif
    synth.Dsc = BC250_DCN_FEAT_PROVEN;
    CHECK(Bc250DcnCapsDsc(&synth) && Bc250DcnCapsPconDsc(&synth));

    // HDR10 requires MaxWireBpc >= 10 and a valid ColorArch.
    synth = *c;
    synth.Hdr10 = BC250_DCN_FEAT_PROVEN;
    CHECK(Bc250DcnCapsHdr10(&synth));
    synth.MaxWireBpc = 8u;
    CHECK(!Bc250DcnCapsHdr10(&synth));
    synth.MaxWireBpc = 10u;
    synth.ColorArch = BC250_DCN_COLOR_NONE;
    CHECK(!Bc250DcnCapsHdr10(&synth));

    // HdrFp16 requires both HdrFp16 gate AND Primary64 plane planning.
    synth = *c;
    synth.HdrFp16 = BC250_DCN_FEAT_PROVEN;
    synth.Primary64 = BC250_DCN_PRIMARY_NONE;
    CHECK(!Bc250DcnCapsHdrFp16(&synth, 0) && !Bc250DcnCapsHdrFp16(&synth, 1));
    synth.Primary64 = BC250_DCN_PRIMARY_WITNESS;
    CHECK(!Bc250DcnCapsHdrFp16(&synth, 0) && Bc250DcnCapsHdrFp16(&synth, 1));
    synth.Primary64 = BC250_DCN_PRIMARY_PROVEN;
    CHECK(Bc250DcnCapsHdrFp16(&synth, 0));

    // VRR requires valid DrrArch and flavour-admitted Vrr state.
    synth = *c;
    synth.Vrr = BC250_DCN_FEAT_WITNESS;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR)
    CHECK(Bc250DcnCapsVrr(&synth));
#else
    CHECK(!Bc250DcnCapsVrr(&synth));
#endif
    synth.Vrr = BC250_DCN_FEAT_PROVEN;
    CHECK(Bc250DcnCapsVrr(&synth));
    synth.DrrArch = BC250_DCN_DRR_NONE;
    CHECK(!Bc250DcnCapsVrr(&synth));

    // Explicit 3-state DisplayBackend selection and WDDM 2.1 clamp decoupling.
    {
        const BC250_PCI_IDENTITY bc250Id = { 0x1002u, 0x13FEu, 0u, 0u };
        const BC250_DEVICE_PROFILE* bc250 = Bc250DeviceProfileMatch(
            g_Bc250DeviceProfiles,
            (unsigned)(sizeof(g_Bc250DeviceProfiles) / sizeof(g_Bc250DeviceProfiles[0])),
            &bc250Id);
        BC250_DEVICE_PROFILE renderOnly;
        BC250_DCN_CAPS noSetTimings = *c;
        noSetTimings.SetTimings = BC250_DCN_SET_TIMINGS_NONE;

        CHECK(bc250 != 0);
        CHECK(Bc250DisplayBackendSelect((unsigned)bc250->DisplayRoute, c) == BC250_DISPLAY_BACKEND_DCN_2_01);
        CHECK(Bc250DisplayBackendSelect(0u, c) == BC250_DISPLAY_BACKEND_NONE);
        CHECK(Bc250DisplayBackendSelect((unsigned)bc250->DisplayRoute, 0) == BC250_DISPLAY_BACKEND_NONE);
        renderOnly = *bc250;
        renderOnly.DisplayRoute = BC250_DISPLAY_NONE;
        CHECK(Bc250DisplayBackendSelect((unsigned)renderOnly.DisplayRoute, c) == BC250_DISPLAY_BACKEND_NONE);
        synth = *c;
        synth.Version = BC250_DCN_NONE;
        CHECK(Bc250DisplayBackendSelect((unsigned)bc250->DisplayRoute, &synth) == BC250_DISPLAY_BACKEND_NONE);

        CHECK(!Bc250DisplayBackendHasDisplay(BC250_DISPLAY_BACKEND_NONE));
        CHECK(Bc250DisplayBackendHasDisplay(BC250_DISPLAY_BACKEND_DCN_2_01));
        CHECK(Bc250DisplayBackendHasDisplay(BC250_DISPLAY_BACKEND_DCN_3_1_4));

        CHECK(!Bc250DisplayBackendAllowsDcn201(BC250_DISPLAY_BACKEND_NONE));
        CHECK(Bc250DisplayBackendAllowsDcn201(BC250_DISPLAY_BACKEND_DCN_2_01));
        CHECK(!Bc250DisplayBackendAllowsDcn201(BC250_DISPLAY_BACKEND_DCN_3_1_4));

        // Render-only (NONE) NEVER clamps WDDM 2.9 to 2.1, even if a display row marks SetTimings NONE.
        CHECK(!Bc250DisplayBackendShouldCapWddm21(BC250_DISPLAY_BACKEND_NONE, &noSetTimings));
        CHECK(!Bc250DisplayBackendShouldCapWddm21(BC250_DISPLAY_BACKEND_NONE, 0));
        // Active display backend with SetTimings == PROVEN stays uncapped (WDDM 2.9).
        CHECK(!Bc250DisplayBackendShouldCapWddm21(BC250_DISPLAY_BACKEND_DCN_2_01, c));
        // Active display backend with SetTimings == NONE still clamps to WDDM 2.1.
        CHECK(Bc250DisplayBackendShouldCapWddm21(BC250_DISPLAY_BACKEND_DCN_2_01, &noSetTimings));
        CHECK(Bc250DisplayBackendShouldCapWddm21(BC250_DISPLAY_BACKEND_DCN_3_1_4, &noSetTimings));

        CHECK(strcmp(Bc250DisplayBackendName(BC250_DISPLAY_BACKEND_NONE), "none") == 0);
        CHECK(strcmp(Bc250DisplayBackendName(BC250_DISPLAY_BACKEND_DCN_2_01), "dcn-2.01") == 0);
        CHECK(strcmp(Bc250DisplayBackendName(BC250_DISPLAY_BACKEND_DCN_3_1_4), "dcn-3.1.4") == 0);
        CHECK(strcmp(Bc250DisplayBackendName((BC250_DISPLAY_BACKEND)99), "unknown") == 0);
    }

    printf("dcn_caps_test: %u checks, %u failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
