/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Compile as a freestanding C translation unit with only the public API.
 * No driver, AMD or operating system includes may supply missing types.
 *
 * The expected words follow amdgpu_ip.h, IP_VERSION_FULL and IP_VERSION
 * (Linux c03c1a145). The low byte holds the variant and subrevision.
 * Test each byte independently. A producer and consumer that use the same
 * wrong macro can otherwise agree on every inventory comparison.
 */
#include <nagi_phoenix_api.h>

_Static_assert(NAGI_PHX_IP_VER(1, 0, 0) == 0x01000000u, "IP major byte");
_Static_assert(NAGI_PHX_IP_VER(0, 1, 0) == 0x00010000u, "IP minor byte");
_Static_assert(NAGI_PHX_IP_VER(0, 0, 1) == 0x00000100u, "IP revision byte");
_Static_assert(NAGI_PHX_IP_VER(255, 255, 255) == 0xffffff00u, "IP variant byte");
_Static_assert(NAGI_PHX_IP_VER(11, 0, 1) == 0x0b000100u, "GC version");
_Static_assert(NAGI_PHX_IP_VER(3, 0, 1) == 0x03000100u, "MMHUB version");
_Static_assert(NAGI_PHX_IP_VER(5, 2, 1) == 0x05020100u, "HDP version");

/* Numeric hardware IDs from Linux c03c1a145, amd/include/soc15_hw_ip.h.
 * The DMU ID exceeds a byte. A packed version and an ID are different keys. */
_Static_assert(NAGI_PHX_HWID_MP1 == 1 && NAGI_PHX_HWID_SMUIO == 4, "MP1 and SMUIO");
_Static_assert(NAGI_PHX_HWID_GC == 11 && NAGI_PHX_HWID_VCN == 12, "GC and VCN");
_Static_assert(NAGI_PHX_HWID_MMHUB == 34 && NAGI_PHX_HWID_ATHUB == 35, "hubs");
_Static_assert(NAGI_PHX_HWID_OSSSYS == 40 && NAGI_PHX_HWID_HDP == 41, "OSSSYS and HDP");
_Static_assert(NAGI_PHX_HWID_SDMA0 == 42 && NAGI_PHX_HWID_LSDMA == 91, "DMA blocks");
_Static_assert(NAGI_PHX_HWID_NBIF == 108 && NAGI_PHX_HWID_MP0 == 255, "NBIF and MP0");
_Static_assert(NAGI_PHX_HWID_DMU == 271, "DMU");
/* Use Windows x64 base types. The header under test can also define its own integer aliases. */
#define FIELD_IS(record, field, type) _Generic(&((record *)0)->field, type *: 1, default: 0)
_Static_assert(FIELD_IS(NagiPhxIpRow, hw_id, unsigned short) &&
               sizeof(((NagiPhxIpRow *)0)->hw_id) == 2, "hardware ID type");
_Static_assert(FIELD_IS(NagiPhxIpRow, version, unsigned int) &&
               sizeof(((NagiPhxIpRow *)0)->version) == 4, "IP word type");
_Static_assert(FIELD_IS(NagiPhxInventory, msi_count_state, enum NagiPhxMsiCountState), "MSI state type");
_Static_assert(FIELD_IS(NagiPhxInventory, msi_message_count, unsigned int), "MSI count type");
_Static_assert(FIELD_IS(NagiPhxInventory, msi_message_number, unsigned int), "MSI number type");
_Static_assert(NAGI_PHX_MSI_COUNT_UNKNOWN == 0, "zero initialization cannot prove an MSI count");
_Static_assert(NAGI_PHX_MSI_COUNT_VERIFIED == 1 && NAGI_PHX_MSI_COUNT_LINE_OR_INVALID == 2, "MSI evidence");
/* Linux sysfs can also return zero without harvest data. A zeroed Phoenix row has no observation. */
_Static_assert(FIELD_IS(NagiPhxIpRow, harvest, unsigned char), "harvest field type");
_Static_assert(NAGI_PHX_HARVEST_UNKNOWN == 0, "missing harvest evidence");
_Static_assert(NAGI_PHX_HARVEST_PRESENT == 1 && NAGI_PHX_HARVEST_HARVESTED == 2,
               "harvest state encoding");

/* Linux amdgpu_vm.h indexes invalidation engines by hub. */
_Static_assert(NAGI_PHX_HUB_GFX0 == 0 && NAGI_PHX_HUB_MM0 == 8, "VM hub indices");
/* API v2. The step IDs index both masks. The two order arrays use the public limit. */
_Static_assert(NAGI_PHX_API_VERSION == 2 && NAGI_PHX_STEP_COUNT == 12, "review journal step IDs");
_Static_assert(NAGI_PHX_STEP_INVENTORY == 0 && NAGI_PHX_STEP_NBIO == 1 && NAGI_PHX_STEP_MMHUB == 2 &&
               NAGI_PHX_STEP_GMC == 3 && NAGI_PHX_STEP_IH == 4 && NAGI_PHX_STEP_PSP == 5 &&
               NAGI_PHX_STEP_SMU == 6 && NAGI_PHX_STEP_GFXHUB == 7 && NAGI_PHX_STEP_GFX == 8 &&
               NAGI_PHX_STEP_MES == 9 && NAGI_PHX_STEP_SDMA == 10 && NAGI_PHX_STEP_VCN == 11, "journal step ID");
typedef unsigned int JournalOrder[NAGI_PHX_MAX_JOURNAL_STEPS];
_Static_assert(FIELD_IS(NagiPhxAcquireJournal, acquire_order, JournalOrder), "acquire order capacity");
_Static_assert(FIELD_IS(NagiPhxAcquireJournal, unwind_order, JournalOrder), "unwind order capacity");
_Static_assert(FIELD_IS(NagiPhxAcquireJournal, acquire_count, unsigned int) &&
               FIELD_IS(NagiPhxAcquireJournal, unwind_count, unsigned int), "journal count types");
_Static_assert(FIELD_IS(NagiPhxAcquireJournal, acquired_mask, unsigned int) &&
               FIELD_IS(NagiPhxAcquireJournal, unwound_mask, unsigned int), "journal mask types");
_Static_assert(FIELD_IS(NagiPhxAcquireJournal, gpu_halt_confirmed, bool) &&
               FIELD_IS(NagiPhxAcquireJournal, same_boot_rebind_forbidden, bool),
               "quarantine gate fields");
_Static_assert(NAGI_PHX_STEP_COUNT <= NAGI_PHX_MAX_JOURNAL_STEPS, "journal capacity");
_Static_assert(NAGI_PHX_STEP_COUNT <= 8 * sizeof(((NagiPhxAcquireJournal *)0)->acquired_mask),
               "acquisition mask capacity");
_Static_assert(NAGI_PHX_STEP_COUNT <= 8 * sizeof(((NagiPhxAcquireJournal *)0)->unwound_mask),
               "unwind mask capacity");
_Static_assert(NAGI_PHX_ESCAPE_PSP_CMDS == 16, "diagnostic interface capacity");
_Static_assert(NAGI_PHX_MAX_PSP_CMDS > NAGI_PHX_ESCAPE_PSP_CMDS, "internal command capacity");
_Static_assert(NAGI_PHX_ERR_NOT_READY != NAGI_PHX_OK, "unreadable power state");

/* API v2 IH client/source IDs and runtime submission/config contracts (Linux c03c1a145). */
_Static_assert(NAGI_PHX_IH_CLIENTID_GFX == 0x0Au && NAGI_PHX_IH_CLIENTID_VCN == 0x10u &&
               NAGI_PHX_IH_CLIENTID_VMC == 0x12u && NAGI_PHX_IH_CLIENTID_GRBM_CP == 0x14u &&
               NAGI_PHX_IH_CLIENTID_DF == 0x17u,
               "IH client IDs");
_Static_assert(NAGI_PHX_IRQSRC_SDMA_TRAP == 49u && NAGI_PHX_IRQSRC_SDMA_FENCE == 67u &&
               NAGI_PHX_IRQSRC_VCN_UNIFIED == 119u && NAGI_PHX_IRQSRC_CP_EOP == 181u,
               "IH IRQ source IDs");
_Static_assert(NAGI_PHX_QUEUE_GFX == 0u && NAGI_PHX_QUEUE_COMPUTE == 1u &&
               NAGI_PHX_QUEUE_SDMA == 2u && NAGI_PHX_QUEUE_VCN == 3u &&
               NAGI_PHX_MAX_SUBMIT_IBS == 16u,
               "queue and submit limits");
_Static_assert(FIELD_IS(NagiPhxInventory, require_m4_memory_proof, bool) &&
               FIELD_IS(NagiPhxInventory, enable_m5_runtime, bool) &&
               FIELD_IS(NagiPhxInventory, enable_vcn, bool), "runtime enable flags");
_Static_assert(FIELD_IS(NagiPhxGfxConfig, gb_addr_config, unsigned int) &&
               FIELD_IS(NagiPhxGfxConfig, external_rev, unsigned int), "GFX config fields");
_Static_assert(FIELD_IS(NagiPhxIbDesc, gpu_mc_addr, unsigned long long) &&
               FIELD_IS(NagiPhxIbDesc, length_dw, unsigned int), "IB descriptor fields");
_Static_assert(FIELD_IS(NagiPhxIrqDrainStats, drained, unsigned int) &&
               FIELD_IS(NagiPhxIrqDrainStats, cp_eop_count, unsigned int), "IRQ drain stats fields");
