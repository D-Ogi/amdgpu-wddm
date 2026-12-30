// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The checks of sm610-agility621.h against retail Agility SDK 1.621.0 d3d12.h, and the ceiling of ddi-ladder.h
// (build-engine-ddi.ps1, step 1). Both guards must stay active, so that an include-path drift fails the build.
// d3d12umddi.h gives one thing here, the DDI build version 0119 of the guard: that header defines none of the
// 1.621 values, so no value of this header is checked against it. INTEGRATION.md, "Agility SDK 1.621 and shader
// model 6.10", records where the DDI-only values come from.
#include <windows.h>
#include <d3d12.h>
#include <d3d12umddi.h>
#include "../../ddi-ladder.h"
#include "../../sm610-agility621.h"
#include <cstdio>

#if !defined(D3D12_SDK_VERSION) || (D3D12_SDK_VERSION < 621)
#error "d3d12.h of this build is older than Agility SDK 1.621: the SM 6.10 API checks are inactive"
#endif
#if !defined(D3D12DDI_BUILD_VERSION_0119)
#error "d3d12umddi.h of this build has no DDI 0119: the ladder ceiling check is inactive"
#endif

// kDdiMax stays 122: do not raise it to 0123..0128, because 0124 expands 3D_CMDLIST from 0x258 to 0x268 B.
static_assert(native12::kDdiMax == 122u && native12::kDdiMax == native12::sm610::kRequiredDdiMax,
              "kDdiMax must stay 122 for Agility SDK 1.621 / SM 6.10");

// Explicit POD struct size checks (12, 12, 8, 4, 24, 40, 24, 16, 16, 56 bytes and Table 29).
static_assert(sizeof(native12::sm610::VariableGroupSharedLimitsData) == 12u, "0x450 payload size");
static_assert(sizeof(native12::sm610::DebugBreakData) == 12u, "0x452 payload size");
static_assert(sizeof(native12::sm610::UavOfDepthStencilData) == 8u, "0x454 payload size");
static_assert(sizeof(native12::sm610::LinearAlgebraSupportData) == 4u, "0x456 payload size");
static_assert(sizeof(native12::sm610::LinearAlgebraQueryFormsData) == 24u, "0x45b payload size");
static_assert(sizeof(native12::sm610::LinearAlgebraMatrixOperationSupportData) == 40u, "0x457 v5 payload size");
static_assert(sizeof(native12::sm610::LinearAlgebraMatrixConversionDestInfo) == 24u, "Table 29 DestInfo size");
static_assert(sizeof(native12::sm610::LinearAlgebraMatrixConversionSrcInfo) == 16u, "Table 29 SrcInfo size");
static_assert(sizeof(native12::sm610::LinearAlgebraMatrixConversionDataDesc) == 16u, "Table 29 DataDesc size");
static_assert(sizeof(native12::sm610::LinearAlgebraMatrixConversionInfo) == 56u, "Table 29 ConversionInfo size");
static_assert(sizeof(native12::sm610::LinearAlgebraDdiTable) == (sizeof(void*) == 8u ? 16u : 8u),
              "Table 29 is 16 bytes on x64 and 8 bytes on x86");
static_assert(native12::sm610::linear_algebra_query_forms_valid_for_tier1({2u, 2u, 0u, 2u, 2u, 2u}) &&
                  !native12::sm610::linear_algebra_query_forms_valid_for_tier1({0u, 2u, 0u, 2u, 0u, 0u}) &&
                  !native12::sm610::linear_algebra_query_forms_valid_for_tier1({2u, 2u, 4u, 2u, 0u, 0u}),
              "0x45b query forms validator enforces mandatory bits 0/1/3 and <= 3 cap");

// The 0x45a (1114) enumeration header holds the pointer to the entry array, so its size follows the architecture:
// 16 bytes on x64 and 12 bytes on x86. This test compiles for the architecture of the build, so a constant of 16
// fails the 32-bit build here.
static_assert(sizeof(native12::sm610::LinearAlgebraOperationEnumerationHeader) ==
                  native12::sm610::kLinearAlgebraOperationEnumHeaderSize,
              "0x45a header size constant must be sizeof of the header structure");
static_assert(native12::sm610::kLinearAlgebraOperationEnumHeaderSize == (sizeof(void*) == 8u ? 16u : 12u),
              "0x45a header is 16 bytes on x64 and 12 bytes on x86");

// DebugBreak flag mapping helpers.
static_assert(!native12::sm610::debug_break_flags_conflict(
                  native12::sm610::kPipelineFlagDebugBreakAlwaysBreak, native12::sm610::kPipelineFlagDebugBreakMask) &&
              !native12::sm610::debug_break_flags_conflict(
                  native12::sm610::kPipelineFlagDebugBreakForceNop, native12::sm610::kPipelineFlagDebugBreakMask) &&
              native12::sm610::debug_break_flags_conflict(
                  native12::sm610::kPipelineFlagDebugBreakMask, native12::sm610::kPipelineFlagDebugBreakMask));
static_assert(native12::sm610::state_object_debug_break_to_pipeline(
                  native12::sm610::kStateObjectFlagDebugBreakAlwaysBreak) ==
                  native12::sm610::kPipelineFlagDebugBreakAlwaysBreak &&
              native12::sm610::state_object_debug_break_to_pipeline(
                  native12::sm610::kStateObjectFlagDebugBreakForceNop) ==
                  native12::sm610::kPipelineFlagDebugBreakForceNop &&
              native12::sm610::state_object_debug_break_to_pipeline(0u) == 0u);

int main() {
    std::printf("PASSED: sm610-agility621.h values and layouts checked against Agility 1.621 d3d12.h, kDdiMax==122, "
                "and DDI build 0119 present in d3d12umddi.h (%u-bit, 0x45a header %u B)\n",
                static_cast<unsigned>(sizeof(void*) * 8),
                static_cast<unsigned>(native12::sm610::kLinearAlgebraOperationEnumHeaderSize));
    return 0;
}
