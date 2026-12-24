/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host TDD tests for driver/kmd/device_profile.h and cross-table consistency with
 * asic_ip.h, queue_reset_caps.h, power_loss.h, gpu_capabilities.h, and dcn_caps.h. */
#include <stdio.h>
#include <string.h>

#include "device_profile.h"
#include "device_rows.h"
#include "asic_ip.h"
#include "queue_reset_caps.h"
#include "power_loss.h"
#include "gpu_capabilities.h"
#include "dcn_caps.h"

static unsigned g_checks;
static unsigned g_failures;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { \
        g_failures++; \
        printf("FAIL line %d: %s\n", __LINE__, #cond); \
    } \
} while (0)

static void test_bc250_invariant(void)
{
    const BC250_DEVICE_PROFILE* p = DeviceRow(0x1002u, 0x13FEu);
    BC250_ASIC_IP ip;
    BC250_GPU_CAPABILITY cap;

    CHECK(p != NULL);
    if (!p) return;

    CHECK(p->PciVendor == 0x1002u);
    CHECK(p->PciDevice == 0x13FEu);
    CHECK(p->ChipName != NULL && strcmp(p->ChipName, "Cyan Skillfish") == 0);
    CHECK(p->FirmwarePrefix != NULL && strcmp(p->FirmwarePrefix, "cyan_skillfish2") == 0);
    CHECK(p->PlatformKind == BC250_PLATFORM_BC250);
    CHECK(p->DisplayRoute == BC250_DISPLAY_DIRECT_DCN);
    CHECK(p->BudgetPolicy == BC250_BUDGET_DISCRETE_SPLIT);
    CHECK(p->CuUnlockPolicy == BC250_CU_UNLOCK_GFX1013_SPI_ZERO_HI);
    CHECK(p->ShaderEngines == 2u);
    CHECK(p->ShPerSe == 2u);
    CHECK(p->WgpsPerSa == 5u);
    CHECK(p->StockCus == 24u);
    CHECK(p->MaxCus == 40u);
    CHECK(p->GcVersion == BC250_IP_VERSION(10, 1, 3));
    CHECK(p->SdmaVersion == BC250_IP_VERSION(5, 0, 1));
    CHECK(p->DcnVersion == BC250_DCN_2_01);
    CHECK(p->QueueResetMeasuredCaps == BC250_QRESET_CAP_SDMA);
    CHECK(p->DefaultDpAudioN == 0x8000ul);

    /* Cross-table consistency on BC-250. */
    CHECK(Bc250AsicIpLookup(0x1002u, 0x13FEu, &ip) == 1);
    CHECK(ip.Gc == p->GcVersion && ip.Sdma == p->SdmaVersion && ip.MeasuredCaps == p->QueueResetMeasuredCaps);
    CHECK(Bc250QueueResetCaps(0x1002u, 0x13FEu, BC250_SDMA_FW_UNKNOWN) ==
          (BC250_QRESET_CAP_COMPUTE | BC250_QRESET_CAP_GFX | BC250_QRESET_CAP_SDMA));
    CHECK(Bc250PowerWitnessOfDevice(0x13FE1002u) == BC250_POWER_WITNESS_GC_SCRATCH_REG1);
    CHECK(Bc250GpuCapabilityFor(0x1002u, 0x13FEu, &cap) == 1);
    CHECK(cap.Fsr4Claim == BC250_FSR4_CLAIM_INT8_NAVI2);
    CHECK(Bc250DcnCapsForPci(0x1002u, 0x13FEu) == &Bc250DcnCaps201);
}

static void test_ps5_oberon_rows(void)
{
    static const unsigned short ids[] = { 0x13FCu, 0x13DBu, 0x13F9u, 0x13FAu, 0x13FBu };
    unsigned i;

    for (i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
        unsigned pciId = 0x1002u | ((unsigned)ids[i] << 16);
        const BC250_DEVICE_PROFILE* p = DeviceRow(0x1002u, ids[i]);
        BC250_ASIC_IP ip;
        BC250_GPU_CAPABILITY cap;

        CHECK(p != NULL);
        if (!p) continue;

        CHECK(p->PciVendor == 0x1002u && p->PciDevice == ids[i]);
        CHECK(p->ChipName != NULL && strcmp(p->ChipName, "Oberon") == 0);
        CHECK(p->FirmwarePrefix != NULL && strcmp(p->FirmwarePrefix, "cyan_skillfish2") == 0);
        CHECK(p->PlatformKind == BC250_PLATFORM_PS5_OBERON);
        CHECK(p->DisplayRoute == BC250_DISPLAY_EXTERNAL_BRIDGE);
        CHECK(p->BudgetPolicy == BC250_BUDGET_UMA_UNIFIED);
        CHECK(p->CuUnlockPolicy == BC250_CU_UNLOCK_GFX1013_SPI_RESET_HI);
        CHECK(p->ShaderEngines == 2u);
        CHECK(p->ShPerSe == 2u);
        CHECK(p->WgpsPerSa == 5u);
        CHECK(p->StockCus == 36u);
        CHECK(p->MaxCus == 40u);
        CHECK(p->GcVersion == BC250_IP_VERSION(10, 1, 3));
        CHECK(p->SdmaVersion == BC250_IP_VERSION(5, 0, 1));
        CHECK(p->DcnVersion == BC250_DCN_2_01);
        CHECK(p->QueueResetMeasuredCaps == 0u);
        CHECK(p->DefaultDpAudioN == 0x8000ul);

        /* Cross-table checks: Oberon gets GC10 compute/gfx reset, no unmeasured SDMA reset,
         * GC10.1 power-loss witness, DCN 2.01 caps, and conservative FSR4 CLAIM_NONE. */
        CHECK(Bc250AsicIpLookup(0x1002u, ids[i], &ip) == 1);
        CHECK(ip.Gc == p->GcVersion && ip.Sdma == p->SdmaVersion && ip.MeasuredCaps == 0u);
        CHECK(Bc250QueueResetCaps(0x1002u, ids[i], BC250_SDMA_FW_UNKNOWN) ==
              (BC250_QRESET_CAP_COMPUTE | BC250_QRESET_CAP_GFX));
        CHECK(Bc250PowerWitnessOfDevice(pciId) == BC250_POWER_WITNESS_GC_SCRATCH_REG1);
        CHECK(Bc250GpuCapabilityFor(0x1002u, ids[i], &cap) == 1);
        CHECK(cap.Fsr4Claim == BC250_FSR4_CLAIM_NONE);
        CHECK(Bc250DcnCapsForPci(0x1002u, ids[i]) == &Bc250DcnCaps201);
    }
}

static void test_ps5_viola_rows(void)
{
    static const unsigned short ids[] = { 0x13DAu, 0x13DCu };
    unsigned i;

    for (i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
        unsigned pciId = 0x1002u | ((unsigned)ids[i] << 16);
        const BC250_DEVICE_PROFILE* p = DeviceRow(0x1002u, ids[i]);
        BC250_ASIC_IP ip;
        BC250_GPU_CAPABILITY cap;

        CHECK(p != NULL);
        if (!p) continue;

        CHECK(p->PciVendor == 0x1002u && p->PciDevice == ids[i]);
        CHECK(p->ChipName != NULL && strcmp(p->ChipName, "Viola") == 0);
        CHECK(p->PlatformKind == BC250_PLATFORM_PS5_VIOLA);
        CHECK(p->DisplayRoute == BC250_DISPLAY_EXTERNAL_BRIDGE);
        CHECK(p->BudgetPolicy == BC250_BUDGET_UMA_UNIFIED);
        /* Safety invariant: 5-WGP unlocker can never run on Viola. */
        CHECK(p->CuUnlockPolicy == BC250_CU_UNLOCK_NONE);
        CHECK(p->ShaderEngines == 2u);
        CHECK(p->ShPerSe == 2u);
        CHECK(p->WgpsPerSa == 8u);
        CHECK(p->StockCus == 60u);
        CHECK(p->MaxCus == 64u);
        CHECK(p->QueueResetMeasuredCaps == 0u);
        CHECK(p->DefaultDpAudioN == 0x8000ul);

        /* Conservative gating in Phase 2.1: no GC10.1 queue reset or power-loss witness until measured. */
        CHECK(Bc250AsicIpLookup(0x1002u, ids[i], &ip) == 0);
        CHECK(Bc250QueueResetCaps(0x1002u, ids[i], 999u) == 0u);
        CHECK(Bc250PowerWitnessOfDevice(pciId) == BC250_POWER_WITNESS_NONE);
        CHECK(Bc250GpuCapabilityFor(0x1002u, ids[i], &cap) == 1);
        CHECK(cap.Fsr4Claim == BC250_FSR4_CLAIM_NONE);
        CHECK(Bc250DcnCapsForPci(0x1002u, ids[i]) == NULL);
    }
}

static void test_negative_and_generic_lookup(void)
{
    static const BC250_DEVICE_PROFILE customRows[] = {
        {
            0x1002u, 0x744Cu, "Navi 31", "gc_11_0_0",
            BC250_IP_VERSION(11, 0, 0), BC250_IP_VERSION(6, 0, 0), BC250_DCN_NONE,
            0u, 0u, 0u, 96u, 96u,
            BC250_PLATFORM_GENERIC_AMD, BC250_DISPLAY_DIRECT_DCN,
            BC250_BUDGET_DISCRETE_SPLIT, BC250_CU_UNLOCK_NONE, 0u, 0x8000ul
        },
        {
            0x1002u, 0x15BFu, "Phoenix", "gc_11_0_1",
            BC250_IP_VERSION(11, 0, 1), BC250_IP_VERSION(6, 0, 1), BC250_DCN_NONE,
            0u, 0u, 0u, 12u, 12u,
            BC250_PLATFORM_GENERIC_AMD, BC250_DISPLAY_DIRECT_DCN,
            BC250_BUDGET_UMA_UNIFIED, BC250_CU_UNLOCK_NONE, 0u, 0x8000ul
        },
    };
    const BC250_DEVICE_PROFILE* found;

    /* Foreign vendors and unknown devices. */
    CHECK(DeviceRow(0x1022u, 0x13FEu) == NULL);
    CHECK(DeviceRow(0x1414u, 0x13FCu) == NULL);
    CHECK(DeviceRow(0x1002u, 0x0000u) == NULL);
    CHECK(DeviceRow(0x1002u, 0x73BFu) == NULL);
    CHECK(DeviceRow(0x1002u, 0xFFFFu) == NULL);
    CHECK(DeviceRow(0x11002u, 0x13FEu) == NULL);
    CHECK(Bc250DeviceProfileLookup(NULL, 1u, 0x1002u, 0x13FEu) == NULL);
    CHECK(Bc250DeviceProfileLookup(customRows, 0u, 0x1002u, 0x744Cu) == NULL);

    /* Generic table lookup has zero hardcoded PCI IDs. */
    found = Bc250DeviceProfileLookup(customRows, 2u, 0x1002u, 0x744Cu);
    CHECK(found == &customRows[0] && found->PlatformKind == BC250_PLATFORM_GENERIC_AMD &&
          found->BudgetPolicy == BC250_BUDGET_DISCRETE_SPLIT);
    found = Bc250DeviceProfileLookup(customRows, 2u, 0x1002u, 0x15BFu);
    CHECK(found == &customRows[1] && found->PlatformKind == BC250_PLATFORM_GENERIC_AMD &&
          found->BudgetPolicy == BC250_BUDGET_UMA_UNIFIED);
    CHECK(Bc250DeviceProfileLookup(customRows, 2u, 0x1002u, 0x13FEu) == NULL);
}

/* hwinfo.c takes the name of the row for the adapter string, and its place has 32 characters. */
static void test_each_row_has_a_name(void)
{
    unsigned i;
    for (i = 0; i < sizeof(g_Bc250DeviceProfiles) / sizeof(g_Bc250DeviceProfiles[0]); i++) {
        const char* name = g_Bc250DeviceProfiles[i].ChipName;
        CHECK(name != NULL && name[0] != '\0' && strlen(name) < 32u);
    }
}

static void test_aperture_budget_policy(void)
{
    const BC250_DEVICE_PROFILE* bc250 = DeviceRow(0x1002u, 0x13FEu);
    const BC250_DEVICE_PROFILE* oberon = DeviceRow(0x1002u, 0x13FCu);
    const BC250_DEVICE_PROFILE* viola = DeviceRow(0x1002u, 0x13DAu);

    /* BC-250 default is split (1) invariant; explicit registry override works both ways. */
    CHECK(Bc250ApertureNonLocalBudgetGroup(bc250, 0, 0u) == 1u);
    CHECK(Bc250ApertureNonLocalBudgetGroup(bc250, 1, 1u) == 0u);
    CHECK(Bc250ApertureNonLocalBudgetGroup(bc250, 1, 0u) == 1u);

    /* Oberon and Viola default to unified UMA (0); override = 0 forces split (1). */
    CHECK(Bc250ApertureNonLocalBudgetGroup(oberon, 0, 0u) == 0u);
    CHECK(Bc250ApertureNonLocalBudgetGroup(oberon, 1, 0u) == 1u);
    CHECK(Bc250ApertureNonLocalBudgetGroup(oberon, 1, 1u) == 0u);

    CHECK(Bc250ApertureNonLocalBudgetGroup(viola, 0, 0u) == 0u);
    CHECK(Bc250ApertureNonLocalBudgetGroup(viola, 1, 0u) == 1u);
    CHECK(Bc250ApertureNonLocalBudgetGroup(viola, 1, 1u) == 0u);

    /* Legacy profiles keep 48-bit DMA width default and opt out of WDDM 2.9 IOMMU remapping,
     * and every row in the profile table must specify either 0 (default 48) or [16..48]. */
    CHECK(Bc250DeviceProfileDmaAddressBits(bc250) == 48u && Bc250DeviceProfileDmaRemappingCapable(bc250) == 0);
    CHECK(Bc250DeviceProfileDmaAddressBits(oberon) == 48u && Bc250DeviceProfileDmaRemappingCapable(oberon) == 0);
    CHECK(Bc250DeviceProfileDmaAddressBits(viola) == 48u && Bc250DeviceProfileDmaRemappingCapable(viola) == 0);
    {
        unsigned i;
        for (i = 0u; i < (unsigned)(sizeof(g_Bc250DeviceProfiles) / sizeof(g_Bc250DeviceProfiles[0])); i++) {
            unsigned bits = g_Bc250DeviceProfiles[i].DmaAddressBits;
            CHECK(bits == 0u || (bits >= 16u && bits <= 48u));
        }
    }
}

int main(void)
{
    test_bc250_invariant();
    test_ps5_oberon_rows();
    test_ps5_viola_rows();
    test_negative_and_generic_lookup();
    test_each_row_has_a_name();
    test_aperture_budget_policy();
    printf("device_profile_test: %u checks, %u failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
