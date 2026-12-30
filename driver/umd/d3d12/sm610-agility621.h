/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Agility SDK 1.621 (D3D12SDKVersion=621) and Shader Model 6.10 DDI constants and POD capability payloads.
//
// The build defaults to WDK 10.0.28000 (DDI 0119) and Agility SDK 1.619.6 headers, which stop at Shader Model 6.9
// and do not declare the 1.621 / SM 6.10 caps IDs or structs. Every constant and byte size below comes from retail
// Agility SDK 1.621.0 (d3d12.h / d3d12.idl, and a static read of D3D12Core.dll with its PDB). engine-ddi/
// INTEGRATION.md, section "Agility SDK 1.621 and shader model 6.10", records the source of each one, function by
// function and address by address. The DDI DebugBreak bit values are the one assumption left (see below):
//   - kDdiMax stays 122 (EDDIVersion 0x51). Do not raise it to 0123..0128, because 0124 grows 3D_CMDLIST from
//     0x258 to 0x268 bytes.
//   - D3D12DDI_SHADER_MODEL_6_10_RELEASE = 0x000600A5, which the runtime takes from DDI 0120 on. The value
//     0x000600A0 is preview-only.
//   - GetCaps 0x450 (1104): Variable GroupShared limits, 12 B, min DDI 0122.
//   - GetCaps 0x452 (1106): Shader DebugBreak support, 12 B, min DDI 0122.
//   - GetCaps 0x454 (1108): UAV of Depth/Stencil support, 8 B, min DDI 0122.
//   - GetCaps 0x456 (1110): Linear Algebra tier, 4 B, min DDI 0115. The core leaves the tier at zero after a failed
//     query and clamps an answer above 0x10 to 0x10 (the 0x456 row of the section).
//   - Linear Algebra _0115_2+ extended caps (table 29 / 0x1d, two function slots):
//       0x457 (1111, 48 B ver 3..4 / 40 B ver >= 5), 0x45a (1114, header of two UINTs and an entry pointer),
//       0x45b (1115, 24 B).
//
// When compiled against Agility SDK 1.621+ d3d12.h (D3D12_SDK_VERSION >= 621), the static_assert block at the end
// compares the API values and the five public payloads with Microsoft's header. The caps IDs, the DDI floors, the
// release value 0x000600A5 and the 24 B query forms payload have no public declaration to compare with: their
// source is the section of INTEGRATION.md named above.
#pragma once
#include <windows.h>
#include <d3d12.h>
#include <d3d12umddi.h>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace native12::sm610 {

// ---- DDI ladder ceiling and Shader Model 6.10 constants ------------------------------------------------------------
// DDI 0122 carries the SM 6.10 release value and every cap below, and does not grow 3D_CMDLIST the way 0124 does.
inline constexpr uint32_t kRequiredDdiMax = 122u;
// VersionedDeviceData::GetD3D12ShaderModel of D3D12Core 1.621 holds the maximum at 0x00060085 (SM 6.8) when the
// negotiated index is below 0x50, and the version table of that core gives index 0x50 for DDI build 0120.
inline constexpr uint32_t kShaderModelMinDdi = 120u;          // D3D12Core 1.621 gates 0x000600A5 at DDI 0120

inline constexpr UINT kApiShaderModel = 0x6au;                // D3D_SHADER_MODEL_6_10
inline constexpr UINT kDdiShaderModelPreview = 0x000600A0u;   // preview only, never advertised in a release
inline constexpr UINT kDdiShaderModelRelease = 0x000600A5u;   // D3D12DDI_SHADER_MODEL_6_10_RELEASE

// ---- D3D12 API feature IDs (QueryAdapterCaps / CheckFeatureSupport) ------------------------------------------------
inline constexpr UINT kFeatureVariableGroupSharedLimits = 72u;              // D3D12_FEATURE_VARIABLE_GROUPSHARED_LIMITS
inline constexpr UINT kFeatureDebugBreak = 74u;                             // D3D12_FEATURE_DEBUG_BREAK
inline constexpr UINT kFeatureLinearAlgebraSupport = 77u;                   // D3D12_FEATURE_LINEAR_ALGEBRA_SUPPORT
// 78 is D3D12_FEATURE_LINEAR_ALGEBRA_MATRIX_OPERATION_SUPPORT and 80 is
// D3D12_FEATURE_LINEAR_ALGEBRA_OPERATION_ENUMERATION.
inline constexpr UINT kFeatureLinearAlgebraMatrixOperationSupport = 78u;
inline constexpr UINT kFeatureLinearAlgebraOperationEnumeration = 80u;
inline constexpr UINT kFeatureUavOfDepthStencil = 81u;                      // D3D12_FEATURE_UAV_OF_DEPTH_STENCIL

// ---- D3D12 DDI GetCaps IDs and minimum negotiated DDI builds -------------------------------------------------------
// Each minimum below is the gate of D3D12Core 1.621 on the negotiated index: index 0x51 is DDI build 0122 and index
// 0x4B is DDI build 0115, from the version table of that core. 1104 is gated in VersionedDeviceData::GetOptionsVGSM,
// and 1106, 1108 and 1110 in CDevice::LLOCompleteLayerConstruction.
inline constexpr UINT kCapsVariableGroupSharedLimits = 0x450u;              // 1104, 12 B
inline constexpr uint32_t kCapsVariableGroupSharedLimitsMinDdi = 122u;

inline constexpr UINT kCapsDebugBreak = 0x452u;                             // 1106, 12 B
inline constexpr uint32_t kCapsDebugBreakMinDdi = 122u;

inline constexpr UINT kCapsUavOfDepthStencil = 0x454u;                      // 1108, 8 B
inline constexpr uint32_t kCapsUavOfDepthStencilMinDdi = 122u;

inline constexpr UINT kCapsLinearAlgebraSupport = 0x456u;                   // 1110, 4 B
inline constexpr uint32_t kCapsLinearAlgebraSupportMinDdi = 115u;

// Linear Algebra _0115_2+ extended feature, table, and caps IDs.
inline constexpr UINT kLinearAlgebraFeatureId = 15u;                        // D3D12DDI_FEATURE_0115_LINEAR_ALGEBRA
inline constexpr UINT kLinearAlgebraFeatureVersion = 5u;                    // v5: retail Agility 1.621 layout parity
inline constexpr UINT kLinearAlgebraTableType = 29u;                        // 0x1d, two function slots
inline constexpr UINT kCapsLinearAlgebraMatrixOperationSupport = 0x457u;    // 1111, 48 B (ver 3..4) / 40 B (ver >= 5)
inline constexpr UINT kCapsLinearAlgebraOperationEnumeration = 0x45au;      // 1114, header of 16 B (x64) / 12 B (x86)
inline constexpr UINT kCapsLinearAlgebraQueryForms = 0x45bu;                // 1115, 24 B
inline constexpr size_t kLinearAlgebraMatrixOpSizeV3 = 48u;
inline constexpr size_t kLinearAlgebraMatrixOpSizeV5 = 40u;
inline constexpr UINT kBarrierSyncConvertLinearAlgebraMatrix = 0x20000000u; // D3D12_BARRIER_SYNC_CONVERT_LINEAR_ALGEBRA_MATRIX

// Linear Algebra operation types (D3D12_LINEAR_ALGEBRA_OPERATION_TYPE, 0..5) and 0x45a entry byte strides.
inline constexpr UINT kLinearAlgebraOpMatrixConstruction = 0u;
inline constexpr UINT kLinearAlgebraOpWaveMatrixMultiply = 1u;
inline constexpr UINT kLinearAlgebraOpThreadGroupMatrixMultiply = 2u;
inline constexpr UINT kLinearAlgebraOpThreadVectorMatrixMultiply = 3u;
inline constexpr UINT kLinearAlgebraOpThreadOuterProduct = 4u;
inline constexpr UINT kLinearAlgebraOpAtomicAccumulateStore = 5u;
inline constexpr UINT kLinearAlgebraOperationTypeCount = 6u;
inline constexpr size_t kLinearAlgebraOperationEntryStrides[kLinearAlgebraOperationTypeCount] = {
    36u, 36u, 48u, 20u, 8u, 12u,
};

// Query-form bitmask values for each entry of 0x45b (D3D12DDI_LINEAR_ALGEBRA_QUERY_FORMS_0115_2).
// Any entry >= 4 is rejected by D3D12Core during device creation with DXGI_ERROR_DRIVER_INTERNAL_ERROR.
inline constexpr UINT kLinearAlgebraQueryFormNone = 0u;
inline constexpr UINT kLinearAlgebraQueryFormGranular = 1u;
inline constexpr UINT kLinearAlgebraQueryFormEnumeration = 2u;
inline constexpr UINT kLinearAlgebraQueryFormBoth = 3u;
inline constexpr UINT kLinearAlgebraQueryFormMaxValid = 3u;

// ---- Baseline D3D12 Variable GroupShared memory minimum limits (bytes) ---------------------------------------------
inline constexpr UINT kMinGroupSharedBytesCS = 32768u;        // D3D12_CS_TGSM_BYTES_MINIMUM_SUPPORT
inline constexpr UINT kMinGroupSharedBytesAS = 32768u;        // D3D12_AS_TGSM_BYTES_MINIMUM_SUPPORT
inline constexpr UINT kMinGroupSharedBytesMS = 28672u;        // D3D12_MS_TGSM_BYTES_MINIMUM_SUPPORT

// ---- Linear Algebra tiers (D3D12_LINEAR_ALGEBRA_TIER) --------------------------------------------------------------
inline constexpr UINT kLinearAlgebraTierNotSupported = 0x00u; // D3D12_LINEAR_ALGEBRA_TIER_NOT_SUPPORTED
inline constexpr UINT kLinearAlgebraTier1_0 = 0x10u;          // D3D12_LINEAR_ALGEBRA_TIER_1_0

// ---- Shader DebugBreak pipeline state and state object flags -------------------------------------------------------
// The four bit values below are the API values of retail d3d12.h, and the static_assert block compares them with it.
// That the DDI carries the same four values is an assumption, not a read value. D3D12Core 1.621 asks a driver for its
// DebugBreak support with GetCaps 0x452, but the read of that core did not find the place where the runtime puts the
// API flags of a pipeline state or of a state object into the DDI argument. The argument of
// CDevice::VersionedCreatePipelineState keeps its D3D12DDIARG_CREATE_PIPELINE_STATE_0119 type in 1.621.
// 0x20 is D3D12_PIPELINE_STATE_FLAG_DEBUG_BREAK_ALWAYS_BREAK.
inline constexpr UINT kPipelineFlagDebugBreakAlwaysBreak = 0x20u;
inline constexpr UINT kPipelineFlagDebugBreakForceNop = 0x40u;        // D3D12_PIPELINE_STATE_FLAG_DEBUG_BREAK_FORCE_NOP
inline constexpr UINT kPipelineFlagDebugBreakMask =
    kPipelineFlagDebugBreakAlwaysBreak | kPipelineFlagDebugBreakForceNop;

// 0x80 is D3D12_STATE_OBJECT_FLAG_DEBUG_BREAK_ALWAYS_BREAK.
inline constexpr UINT kStateObjectFlagDebugBreakAlwaysBreak = 0x80u;
inline constexpr UINT kStateObjectFlagDebugBreakForceNop = 0x100u;    // D3D12_STATE_OBJECT_FLAG_DEBUG_BREAK_FORCE_NOP
inline constexpr UINT kStateObjectFlagDebugBreakMask =
    kStateObjectFlagDebugBreakAlwaysBreak | kStateObjectFlagDebugBreakForceNop;

constexpr bool debug_break_flags_conflict(UINT flags, UINT mask) noexcept {
    return (flags & mask) == mask;
}

constexpr UINT state_object_debug_break_to_pipeline(UINT so_flags) noexcept {
    UINT pso = 0u;
    if (so_flags & kStateObjectFlagDebugBreakAlwaysBreak) pso |= kPipelineFlagDebugBreakAlwaysBreak;
    if (so_flags & kStateObjectFlagDebugBreakForceNop) pso |= kPipelineFlagDebugBreakForceNop;
    return pso;
}

// ---- Exact POD capability payloads (API and DDI layouts match 1:1 on x64 and x86) ----------------------------------
// Cap 0x450 (1104) / Feature 72: D3D12_FEATURE_DATA_VARIABLE_GROUPSHARED_LIMITS (12 B).
struct VariableGroupSharedLimitsData {
    UINT MaxGroupSharedMemoryPerGroupCS;
    UINT MaxGroupSharedMemoryPerGroupAS;
    UINT MaxGroupSharedMemoryPerGroupMS;
};

// Cap 0x452 (1106) / Feature 74: D3D12_FEATURE_DATA_DEBUG_BREAK (12 B).
struct DebugBreakData {
    BOOL HaltSupported;
    BOOL LiveDebuggingSupported;
    BOOL CpuSupported;
};

// Cap 0x454 (1108) / Feature 81: D3D12_FEATURE_DATA_UAV_OF_DEPTH_STENCIL (8 B).
struct UavOfDepthStencilData {
    BOOL UAVOfDepthStencilSupported;
    BOOL D32S8Interleaved;
};

// Cap 0x456 (1110) / Feature 77: D3D12_FEATURE_DATA_LINEAR_ALGEBRA_SUPPORT (4 B).
struct LinearAlgebraSupportData {
    UINT LinearAlgebraTier;
};

// Cap 0x45b (1115): Linear Algebra _0115_2+ query forms (24 B, six UINT bitmasks).
// For Tier 1.0, indices 0 (MatrixConstruction), 1 (WaveMatrixMultiply), and 3 (ThreadVectorMatrixMultiply)
// must be in 1..3, and no entry may exceed 3.
struct LinearAlgebraQueryFormsData {
    UINT MatrixConstruction;         // +0x00
    UINT WaveMatrixMultiply;         // +0x04
    UINT ThreadGroupMatrixMultiply;  // +0x08
    UINT ThreadVectorMatrixMultiply; // +0x0C
    UINT ThreadOuterProduct;         // +0x10
    UINT AtomicAccumulateStore;      // +0x14
};

constexpr UINT linear_algebra_query_form_of(const LinearAlgebraQueryFormsData& q, UINT op) noexcept {
    switch (op) {
    case kLinearAlgebraOpMatrixConstruction: return q.MatrixConstruction;
    case kLinearAlgebraOpWaveMatrixMultiply: return q.WaveMatrixMultiply;
    case kLinearAlgebraOpThreadGroupMatrixMultiply: return q.ThreadGroupMatrixMultiply;
    case kLinearAlgebraOpThreadVectorMatrixMultiply: return q.ThreadVectorMatrixMultiply;
    case kLinearAlgebraOpThreadOuterProduct: return q.ThreadOuterProduct;
    case kLinearAlgebraOpAtomicAccumulateStore: return q.AtomicAccumulateStore;
    default: return 0u;
    }
}

constexpr void set_linear_algebra_query_form(LinearAlgebraQueryFormsData& q, UINT op, UINT form) noexcept {
    switch (op) {
    case kLinearAlgebraOpMatrixConstruction: q.MatrixConstruction = form; break;
    case kLinearAlgebraOpWaveMatrixMultiply: q.WaveMatrixMultiply = form; break;
    case kLinearAlgebraOpThreadGroupMatrixMultiply: q.ThreadGroupMatrixMultiply = form; break;
    case kLinearAlgebraOpThreadVectorMatrixMultiply: q.ThreadVectorMatrixMultiply = form; break;
    case kLinearAlgebraOpThreadOuterProduct: q.ThreadOuterProduct = form; break;
    case kLinearAlgebraOpAtomicAccumulateStore: q.AtomicAccumulateStore = form; break;
    default: break;
    }
}

constexpr bool linear_algebra_query_forms_valid_for_tier1(const LinearAlgebraQueryFormsData& q) noexcept {
    if (q.MatrixConstruction < 1u || q.MatrixConstruction > kLinearAlgebraQueryFormMaxValid) return false;
    if (q.WaveMatrixMultiply < 1u || q.WaveMatrixMultiply > kLinearAlgebraQueryFormMaxValid) return false;
    if (q.ThreadGroupMatrixMultiply > kLinearAlgebraQueryFormMaxValid) return false;
    if (q.ThreadVectorMatrixMultiply < 1u || q.ThreadVectorMatrixMultiply > kLinearAlgebraQueryFormMaxValid)
        return false;
    if (q.ThreadOuterProduct > kLinearAlgebraQueryFormMaxValid) return false;
    if (q.AtomicAccumulateStore > kLinearAlgebraQueryFormMaxValid) return false;
    return true;
}

// Cap 0x45a (1114): the header of the Linear Algebra _0115_2+ operation enumeration. It is the one payload of this
// file that holds a pointer, so its size follows the architecture: 16 bytes on x64 and 12 bytes on x86. A constant
// of 16 would be wrong for the 32-bit build, so the size comes from the structure itself.
struct LinearAlgebraOperationEnumerationHeader {
    UINT OperationType;
    UINT NumEntries;
    void* pEntries;
};

inline constexpr size_t kLinearAlgebraOperationEnumHeaderSize = sizeof(LinearAlgebraOperationEnumerationHeader);

// Cap 0x45a (1114) enumeration entry structs (exact 1:1 layout of retail Agility 1.621 d3d12.h).
struct LinearAlgebraMatrixShape {
    UINT M;
    UINT K;
    UINT N;
};

struct LinearAlgebraMatrixConstructionShape {
    UINT M;
    UINT N;
};

struct LinearAlgebraMatrixConstructionEnumEntry {
    UINT ComponentType;
    UINT Use;
    UINT Scope;
    UINT MinWaveSize;
    UINT MaxWaveSize;
    UINT MinThreadGroupSize;
    UINT MaxThreadGroupSize;
    LinearAlgebraMatrixConstructionShape Shape;
};

struct LinearAlgebraWaveMatrixMultiplyEnumEntry {
    UINT MinWaveSize;
    UINT MaxWaveSize;
    UINT MatrixAComponentType;
    UINT MatrixBComponentType;
    UINT AccumulatorComponentType;
    UINT SupportFlags;
    LinearAlgebraMatrixShape Shape;
};

struct LinearAlgebraThreadGroupMatrixMultiplyEnumEntry {
    UINT MinWaveSize;
    UINT MaxWaveSize;
    UINT MatrixAComponentType;
    UINT MatrixBComponentType;
    UINT AccumulatorComponentType;
    UINT SupportFlags;
    LinearAlgebraMatrixShape Shape;
    UINT MinThreadGroupSize;
    UINT MaxThreadGroupSize;
    UINT PreferredThreadGroupSize;
};

struct LinearAlgebraThreadVectorMatrixMultiplyEnumEntry {
    UINT VectorInputType;
    UINT MatrixInputType;
    UINT BiasInputType;
    UINT VectorResultType;
    UINT SupportFlags;
};

struct LinearAlgebraThreadOuterProductEnumEntry {
    UINT InputComponentType;
    UINT ResultComponentType;
};

struct LinearAlgebraAtomicAccumulateStoreEnumEntry {
    UINT ComponentType;
    BOOL RWByteAddressBufferSupported;
    BOOL GroupSharedSupported;
};

// Cap 0x457 (1111) at Feature 15 v5 (40 B): verbatim pass-through of
// D3D12_FEATURE_DATA_LINEAR_ALGEBRA_MATRIX_OPERATION_SUPPORT.
struct LinearAlgebraMatrixConstructionSupport {
    UINT ComponentType;
    UINT Use;
    UINT Scope;
    UINT WaveSize;
    UINT ThreadGroupSize;
    LinearAlgebraMatrixConstructionShape Shape;
    BOOL Supported;
};

struct LinearAlgebraWaveMatrixMultiplyInputs {
    UINT WaveSize;
    UINT MatrixAComponentType;
    UINT MatrixBComponentType;
    UINT AccumulatorComponentType;
};

struct LinearAlgebraWaveMatrixMultiplySupport {
    LinearAlgebraWaveMatrixMultiplyInputs Inputs;
    LinearAlgebraMatrixShape Shape;
    UINT SupportFlags;
};

struct LinearAlgebraThreadGroupMatrixMultiplySupport {
    LinearAlgebraWaveMatrixMultiplyInputs WaveInputs;
    LinearAlgebraMatrixShape Shape;
    UINT ThreadGroupSize;
    UINT SupportFlags;
};

struct LinearAlgebraThreadVectorMatrixMultiplySupport {
    UINT VectorInputType;
    UINT MatrixInputType;
    UINT BiasInputType;
    UINT VectorResultType;
    UINT SupportFlags;
};

struct LinearAlgebraThreadOuterProductSupport {
    UINT InputComponentType;
    UINT ResultComponentType;
    BOOL Supported;
};

struct LinearAlgebraAtomicAccumulateStoreSupport {
    UINT ComponentType;
    BOOL RWByteAddressBufferSupported;
    BOOL GroupSharedSupported;
};

struct LinearAlgebraMatrixOperationSupportData {
    UINT OperationType;
    union {
        LinearAlgebraMatrixConstructionSupport MatrixConstruction;
        LinearAlgebraWaveMatrixMultiplySupport WaveMatrixMultiply;
        LinearAlgebraThreadGroupMatrixMultiplySupport ThreadGroupMatrixMultiply;
        LinearAlgebraThreadVectorMatrixMultiplySupport ThreadVectorMatrixMultiply;
        LinearAlgebraThreadOuterProductSupport ThreadOuterProductSupport;
        LinearAlgebraAtomicAccumulateStoreSupport AccumulateStore;
    };
};

// Table 29 (0x1d) conversion payloads (exact 1:1 layout of retail Agility 1.621 d3d12.h).
// Note SrcInfo field order: SrcDataType is at +0x04 and SrcLayout is at +0x08.
struct LinearAlgebraMatrixConversionDestInfo {
    UINT DestSize;      // +0x00
    UINT DestLayout;    // +0x04
    UINT DestStride;    // +0x08
    UINT NumRows;       // +0x0C
    UINT NumColumns;    // +0x10
    UINT DestDataType;  // +0x14
};

struct LinearAlgebraMatrixConversionSrcInfo {
    UINT SrcSize;       // +0x00
    UINT SrcDataType;   // +0x04
    UINT SrcLayout;     // +0x08
    UINT SrcStride;     // +0x0C
};

struct LinearAlgebraMatrixConversionDataDesc {
    D3DGPU_VIRTUAL_ADDRESS DestVA;  // +0x00
    D3DGPU_VIRTUAL_ADDRESS SrcVA;   // +0x08
};

struct LinearAlgebraMatrixConversionInfo {
    LinearAlgebraMatrixConversionDestInfo DestInfo;  // +0x00 (24 B)
    LinearAlgebraMatrixConversionSrcInfo SrcInfo;    // +0x18 (16 B)
    LinearAlgebraMatrixConversionDataDesc DataDesc;  // +0x28 (16 B)
};

// Table 29 (0x1d): two void APIENTRY slots (16 B on x64, 8 B on x86).
using PfnGetLinearAlgebraMatrixConversionDestinationInfo =
    void (APIENTRY*)(D3D12DDI_HDEVICE hDrvDevice, LinearAlgebraMatrixConversionDestInfo* pDesc);
using PfnConvertLinearAlgebraMatrix =
    void (APIENTRY*)(D3D12DDI_HCOMMANDLIST hDrvCommandList,
                     const LinearAlgebraMatrixConversionInfo* pDesc, UINT DescCount);

struct LinearAlgebraDdiTable {
    PfnGetLinearAlgebraMatrixConversionDestinationInfo pfnGetLinearAlgebraMatrixConversionDestinationInfo;
    PfnConvertLinearAlgebraMatrix pfnConvertLinearAlgebraMatrix;
};

static_assert(sizeof(VariableGroupSharedLimitsData) == 12u, "0x450 (1104) VariableGroupSharedLimitsData is 12 bytes");
static_assert(sizeof(DebugBreakData) == 12u, "0x452 (1106) DebugBreakData is 12 bytes");
static_assert(sizeof(UavOfDepthStencilData) == 8u, "0x454 (1108) UavOfDepthStencilData is 8 bytes");
static_assert(sizeof(LinearAlgebraSupportData) == 4u, "0x456 (1110) LinearAlgebraSupportData is 4 bytes");
static_assert(sizeof(LinearAlgebraQueryFormsData) == 24u &&
                  offsetof(LinearAlgebraQueryFormsData, MatrixConstruction) == 0u &&
                  offsetof(LinearAlgebraQueryFormsData, WaveMatrixMultiply) == 4u &&
                  offsetof(LinearAlgebraQueryFormsData, ThreadGroupMatrixMultiply) == 8u &&
                  offsetof(LinearAlgebraQueryFormsData, ThreadVectorMatrixMultiply) == 12u &&
                  offsetof(LinearAlgebraQueryFormsData, ThreadOuterProduct) == 16u &&
                  offsetof(LinearAlgebraQueryFormsData, AtomicAccumulateStore) == 20u,
              "0x45b (1115) LinearAlgebraQueryFormsData is 24 bytes (6 UINT masks)");
static_assert(offsetof(LinearAlgebraOperationEnumerationHeader, NumEntries) == 4u &&
                  offsetof(LinearAlgebraOperationEnumerationHeader, pEntries) == 8u,
              "0x45a (1114) enumeration header: two UINTs, then the entry pointer");
static_assert(kLinearAlgebraOperationEnumHeaderSize == (sizeof(void*) == 8u ? 16u : 12u),
              "0x45a (1114) enumeration header is 16 bytes on x64 and 12 bytes on x86");
static_assert(sizeof(LinearAlgebraMatrixConstructionEnumEntry) == kLinearAlgebraOperationEntryStrides[0] &&
                  sizeof(LinearAlgebraWaveMatrixMultiplyEnumEntry) == kLinearAlgebraOperationEntryStrides[1] &&
                  sizeof(LinearAlgebraThreadGroupMatrixMultiplyEnumEntry) == kLinearAlgebraOperationEntryStrides[2] &&
                  sizeof(LinearAlgebraThreadVectorMatrixMultiplyEnumEntry) == kLinearAlgebraOperationEntryStrides[3] &&
                  sizeof(LinearAlgebraThreadOuterProductEnumEntry) == kLinearAlgebraOperationEntryStrides[4] &&
                  sizeof(LinearAlgebraAtomicAccumulateStoreEnumEntry) == kLinearAlgebraOperationEntryStrides[5],
              "0x45a enumeration entry sizes must match 36/36/48/20/8/12 bytes");
static_assert(sizeof(LinearAlgebraMatrixOperationSupportData) == kLinearAlgebraMatrixOpSizeV5 &&
                  offsetof(LinearAlgebraMatrixOperationSupportData, OperationType) == 0u &&
                  offsetof(LinearAlgebraMatrixOperationSupportData, MatrixConstruction) == 4u,
              "0x457 (1111) LinearAlgebraMatrixOperationSupportData is 40 bytes at Feature 15 v5");
static_assert(sizeof(LinearAlgebraMatrixConversionDestInfo) == 24u &&
                  offsetof(LinearAlgebraMatrixConversionDestInfo, DestSize) == 0u &&
                  offsetof(LinearAlgebraMatrixConversionDestInfo, DestLayout) == 4u &&
                  offsetof(LinearAlgebraMatrixConversionDestInfo, DestStride) == 8u &&
                  offsetof(LinearAlgebraMatrixConversionDestInfo, NumRows) == 12u &&
                  offsetof(LinearAlgebraMatrixConversionDestInfo, NumColumns) == 16u &&
                  offsetof(LinearAlgebraMatrixConversionDestInfo, DestDataType) == 20u,
              "LinearAlgebraMatrixConversionDestInfo is 24 bytes with exact field offsets");
static_assert(sizeof(LinearAlgebraMatrixConversionSrcInfo) == 16u &&
                  offsetof(LinearAlgebraMatrixConversionSrcInfo, SrcSize) == 0u &&
                  offsetof(LinearAlgebraMatrixConversionSrcInfo, SrcDataType) == 4u &&
                  offsetof(LinearAlgebraMatrixConversionSrcInfo, SrcLayout) == 8u &&
                  offsetof(LinearAlgebraMatrixConversionSrcInfo, SrcStride) == 12u,
              "LinearAlgebraMatrixConversionSrcInfo is 16 bytes (SrcDataType +0x04, SrcLayout +0x08)");
static_assert(sizeof(LinearAlgebraMatrixConversionDataDesc) == 16u &&
                  offsetof(LinearAlgebraMatrixConversionDataDesc, DestVA) == 0u &&
                  offsetof(LinearAlgebraMatrixConversionDataDesc, SrcVA) == 8u,
              "LinearAlgebraMatrixConversionDataDesc is 16 bytes");
static_assert(sizeof(LinearAlgebraMatrixConversionInfo) == 56u &&
                  offsetof(LinearAlgebraMatrixConversionInfo, DestInfo) == 0u &&
                  offsetof(LinearAlgebraMatrixConversionInfo, SrcInfo) == 24u &&
                  offsetof(LinearAlgebraMatrixConversionInfo, DataDesc) == 40u,
              "LinearAlgebraMatrixConversionInfo is 56 bytes");
static_assert(sizeof(LinearAlgebraDdiTable) == (sizeof(void*) == 8u ? 16u : 8u) &&
                  offsetof(LinearAlgebraDdiTable, pfnGetLinearAlgebraMatrixConversionDestinationInfo) == 0u &&
                  offsetof(LinearAlgebraDdiTable, pfnConvertLinearAlgebraMatrix) == sizeof(void*),
              "Table 29 (0x1d) is two pointer slots (16 B x64, 8 B x86)");

static_assert(std::is_trivially_copyable_v<VariableGroupSharedLimitsData> &&
                  std::is_trivially_copyable_v<DebugBreakData> &&
                  std::is_trivially_copyable_v<UavOfDepthStencilData> &&
                  std::is_trivially_copyable_v<LinearAlgebraSupportData> &&
                  std::is_trivially_copyable_v<LinearAlgebraQueryFormsData> &&
                  std::is_trivially_copyable_v<LinearAlgebraMatrixOperationSupportData> &&
                  std::is_trivially_copyable_v<LinearAlgebraMatrixConversionDestInfo> &&
                  std::is_trivially_copyable_v<LinearAlgebraMatrixConversionSrcInfo> &&
                  std::is_trivially_copyable_v<LinearAlgebraMatrixConversionDataDesc> &&
                  std::is_trivially_copyable_v<LinearAlgebraMatrixConversionInfo> &&
                  std::is_trivially_copyable_v<LinearAlgebraDdiTable>,
              "Agility 1.621 cap and conversion structs must be trivially copyable PODs");

static_assert(kCapsVariableGroupSharedLimits == 1104u && kCapsDebugBreak == 1106u &&
                  kCapsUavOfDepthStencil == 1108u && kCapsLinearAlgebraSupport == 1110u &&
                  kCapsLinearAlgebraMatrixOperationSupport == 1111u &&
                  kCapsLinearAlgebraOperationEnumeration == 1114u && kCapsLinearAlgebraQueryForms == 1115u,
              "the DDI GetCaps IDs");

// ---- Cross-checks against retail Agility SDK 1.621+ d3d12.h --------------------------------------------------------
#if defined(D3D12_SDK_VERSION) && (D3D12_SDK_VERSION >= 621)
static_assert(kApiShaderModel == static_cast<UINT>(D3D_SHADER_MODEL_6_10), "SM 6.10 enum value");
static_assert(kFeatureVariableGroupSharedLimits == static_cast<UINT>(D3D12_FEATURE_VARIABLE_GROUPSHARED_LIMITS) &&
                  kFeatureDebugBreak == static_cast<UINT>(D3D12_FEATURE_DEBUG_BREAK) &&
                  kFeatureLinearAlgebraSupport == static_cast<UINT>(D3D12_FEATURE_LINEAR_ALGEBRA_SUPPORT) &&
                  kFeatureLinearAlgebraMatrixOperationSupport ==
                      static_cast<UINT>(D3D12_FEATURE_LINEAR_ALGEBRA_MATRIX_OPERATION_SUPPORT) &&
                  kFeatureLinearAlgebraOperationEnumeration ==
                      static_cast<UINT>(D3D12_FEATURE_LINEAR_ALGEBRA_OPERATION_ENUMERATION) &&
                  kFeatureUavOfDepthStencil == static_cast<UINT>(D3D12_FEATURE_UAV_OF_DEPTH_STENCIL),
              "Agility 1.621 D3D12_FEATURE values");
static_assert(kMinGroupSharedBytesCS == D3D12_CS_TGSM_BYTES_MINIMUM_SUPPORT &&
                  kMinGroupSharedBytesAS == D3D12_AS_TGSM_BYTES_MINIMUM_SUPPORT &&
                  kMinGroupSharedBytesMS == D3D12_MS_TGSM_BYTES_MINIMUM_SUPPORT,
              "Agility 1.621 TGSM minimum byte limits");
static_assert(kLinearAlgebraTierNotSupported == static_cast<UINT>(D3D12_LINEAR_ALGEBRA_TIER_NOT_SUPPORTED) &&
                  kLinearAlgebraTier1_0 == static_cast<UINT>(D3D12_LINEAR_ALGEBRA_TIER_1_0),
              "Agility 1.621 Linear Algebra tier values");
static_assert(kPipelineFlagDebugBreakAlwaysBreak ==
                      static_cast<UINT>(D3D12_PIPELINE_STATE_FLAG_DEBUG_BREAK_ALWAYS_BREAK) &&
                  kPipelineFlagDebugBreakForceNop ==
                      static_cast<UINT>(D3D12_PIPELINE_STATE_FLAG_DEBUG_BREAK_FORCE_NOP) &&
                  kStateObjectFlagDebugBreakAlwaysBreak ==
                      static_cast<UINT>(D3D12_STATE_OBJECT_FLAG_DEBUG_BREAK_ALWAYS_BREAK) &&
                  kStateObjectFlagDebugBreakForceNop ==
                      static_cast<UINT>(D3D12_STATE_OBJECT_FLAG_DEBUG_BREAK_FORCE_NOP),
              "Agility 1.621 DebugBreak PSO and state object flag bits");
static_assert(sizeof(VariableGroupSharedLimitsData) == sizeof(D3D12_FEATURE_DATA_VARIABLE_GROUPSHARED_LIMITS) &&
                  offsetof(VariableGroupSharedLimitsData, MaxGroupSharedMemoryPerGroupCS) ==
                      offsetof(D3D12_FEATURE_DATA_VARIABLE_GROUPSHARED_LIMITS, MaxGroupSharedMemoryPerGroupCS) &&
                  offsetof(VariableGroupSharedLimitsData, MaxGroupSharedMemoryPerGroupAS) ==
                      offsetof(D3D12_FEATURE_DATA_VARIABLE_GROUPSHARED_LIMITS, MaxGroupSharedMemoryPerGroupAS) &&
                  offsetof(VariableGroupSharedLimitsData, MaxGroupSharedMemoryPerGroupMS) ==
                      offsetof(D3D12_FEATURE_DATA_VARIABLE_GROUPSHARED_LIMITS, MaxGroupSharedMemoryPerGroupMS),
              "VariableGroupSharedLimitsData layout matches Agility 1.621 d3d12.h");
static_assert(sizeof(DebugBreakData) == sizeof(D3D12_FEATURE_DATA_DEBUG_BREAK) &&
                  offsetof(DebugBreakData, HaltSupported) ==
                      offsetof(D3D12_FEATURE_DATA_DEBUG_BREAK, HaltSupported) &&
                  offsetof(DebugBreakData, LiveDebuggingSupported) ==
                      offsetof(D3D12_FEATURE_DATA_DEBUG_BREAK, LiveDebuggingSupported) &&
                  offsetof(DebugBreakData, CpuSupported) ==
                      offsetof(D3D12_FEATURE_DATA_DEBUG_BREAK, CpuSupported),
              "DebugBreakData layout matches Agility 1.621 d3d12.h");
static_assert(sizeof(UavOfDepthStencilData) == sizeof(D3D12_FEATURE_DATA_UAV_OF_DEPTH_STENCIL) &&
                  offsetof(UavOfDepthStencilData, UAVOfDepthStencilSupported) ==
                      offsetof(D3D12_FEATURE_DATA_UAV_OF_DEPTH_STENCIL, UAVOfDepthStencilSupported) &&
                  offsetof(UavOfDepthStencilData, D32S8Interleaved) ==
                      offsetof(D3D12_FEATURE_DATA_UAV_OF_DEPTH_STENCIL, D32S8Interleaved),
              "UavOfDepthStencilData layout matches Agility 1.621 d3d12.h");
static_assert(sizeof(LinearAlgebraSupportData) == sizeof(D3D12_FEATURE_DATA_LINEAR_ALGEBRA_SUPPORT) &&
                  offsetof(LinearAlgebraSupportData, LinearAlgebraTier) ==
                      offsetof(D3D12_FEATURE_DATA_LINEAR_ALGEBRA_SUPPORT, LinearAlgebraTier),
              "LinearAlgebraSupportData layout matches Agility 1.621 d3d12.h");
// The public payload of feature 80 gives the size of the enumeration header for the architecture of the build: its
// third member is a union of entry pointers, where ours is one void pointer.
static_assert(sizeof(LinearAlgebraOperationEnumerationHeader) ==
                      sizeof(D3D12_FEATURE_DATA_LINEAR_ALGEBRA_OPERATION_ENUMERATION) &&
                  offsetof(LinearAlgebraOperationEnumerationHeader, OperationType) ==
                      offsetof(D3D12_FEATURE_DATA_LINEAR_ALGEBRA_OPERATION_ENUMERATION, OperationType) &&
                  offsetof(LinearAlgebraOperationEnumerationHeader, NumEntries) ==
                      offsetof(D3D12_FEATURE_DATA_LINEAR_ALGEBRA_OPERATION_ENUMERATION, NumEntries) &&
                  offsetof(LinearAlgebraOperationEnumerationHeader, pEntries) ==
                      offsetof(D3D12_FEATURE_DATA_LINEAR_ALGEBRA_OPERATION_ENUMERATION, MatrixConstruction),
              "LinearAlgebraOperationEnumerationHeader layout matches Agility 1.621 d3d12.h");
static_assert(kBarrierSyncConvertLinearAlgebraMatrix ==
                  static_cast<UINT>(D3D12_BARRIER_SYNC_CONVERT_LINEAR_ALGEBRA_MATRIX),
              "Agility 1.621 ConvertLinearAlgebraMatrix barrier sync bit");
static_assert(kLinearAlgebraOpMatrixConstruction ==
                      static_cast<UINT>(D3D12_LINEAR_ALGEBRA_OPERATION_TYPE_MATRIX_CONSTRUCTION) &&
                  kLinearAlgebraOpWaveMatrixMultiply ==
                      static_cast<UINT>(D3D12_LINEAR_ALGEBRA_OPERATION_TYPE_WAVE_MATRIX_MULTIPLY) &&
                  kLinearAlgebraOpThreadGroupMatrixMultiply ==
                      static_cast<UINT>(D3D12_LINEAR_ALGEBRA_OPERATION_TYPE_THREADGROUP_MATRIX_MULTIPLY) &&
                  kLinearAlgebraOpThreadVectorMatrixMultiply ==
                      static_cast<UINT>(D3D12_LINEAR_ALGEBRA_OPERATION_TYPE_THREAD_VECTOR_MATRIX_MULTIPLY) &&
                  kLinearAlgebraOpThreadOuterProduct ==
                      static_cast<UINT>(D3D12_LINEAR_ALGEBRA_OPERATION_TYPE_THREAD_OUTER_PRODUCT) &&
                  kLinearAlgebraOpAtomicAccumulateStore ==
                      static_cast<UINT>(D3D12_LINEAR_ALGEBRA_OPERATION_TYPE_ATOMIC_ACCUMULATE_STORE),
              "Agility 1.621 Linear Algebra operation type enum values");
static_assert(sizeof(LinearAlgebraMatrixConstructionEnumEntry) ==
                      sizeof(D3D12_LINEAR_ALGEBRA_MATRIX_CONSTRUCTION_ENUMERATION_ENTRY) &&
                  sizeof(LinearAlgebraWaveMatrixMultiplyEnumEntry) ==
                      sizeof(D3D12_LINEAR_ALGEBRA_WAVE_MATRIX_MULTIPLY_ENUMERATION_ENTRY) &&
                  sizeof(LinearAlgebraThreadGroupMatrixMultiplyEnumEntry) ==
                      sizeof(D3D12_LINEAR_ALGEBRA_THREADGROUP_MATRIX_MULTIPLY_ENUMERATION_ENTRY) &&
                  sizeof(LinearAlgebraThreadVectorMatrixMultiplyEnumEntry) ==
                      sizeof(D3D12_LINEAR_ALGEBRA_THREAD_VECTOR_MATRIX_MULTIPLY_ENUMERATION_ENTRY) &&
                  sizeof(LinearAlgebraThreadOuterProductEnumEntry) ==
                      sizeof(D3D12_LINEAR_ALGEBRA_THREAD_OUTER_PRODUCT_ENUMERATION_ENTRY) &&
                  sizeof(LinearAlgebraAtomicAccumulateStoreEnumEntry) ==
                      sizeof(D3D12_LINEAR_ALGEBRA_ATOMIC_ACCUMULATE_STORE_ENUMERATION_ENTRY),
              "Agility 1.621 0x45a enumeration entry sizes match d3d12.h");
static_assert(sizeof(LinearAlgebraMatrixOperationSupportData) ==
                      sizeof(D3D12_FEATURE_DATA_LINEAR_ALGEBRA_MATRIX_OPERATION_SUPPORT) &&
                  offsetof(LinearAlgebraMatrixOperationSupportData, OperationType) ==
                      offsetof(D3D12_FEATURE_DATA_LINEAR_ALGEBRA_MATRIX_OPERATION_SUPPORT, OperationType) &&
                  offsetof(LinearAlgebraMatrixOperationSupportData, MatrixConstruction) ==
                      offsetof(D3D12_FEATURE_DATA_LINEAR_ALGEBRA_MATRIX_OPERATION_SUPPORT, MatrixConstruction) &&
                  offsetof(LinearAlgebraMatrixOperationSupportData, WaveMatrixMultiply) ==
                      offsetof(D3D12_FEATURE_DATA_LINEAR_ALGEBRA_MATRIX_OPERATION_SUPPORT, WaveMatrixMultiply) &&
                  offsetof(LinearAlgebraMatrixOperationSupportData, ThreadGroupMatrixMultiply) ==
                      offsetof(D3D12_FEATURE_DATA_LINEAR_ALGEBRA_MATRIX_OPERATION_SUPPORT, ThreadGroupMatrixMultiply) &&
                  offsetof(LinearAlgebraMatrixOperationSupportData, ThreadVectorMatrixMultiply) ==
                      offsetof(D3D12_FEATURE_DATA_LINEAR_ALGEBRA_MATRIX_OPERATION_SUPPORT,
                               ThreadVectorMatrixMultiply) &&
                  offsetof(LinearAlgebraMatrixOperationSupportData, ThreadOuterProductSupport) ==
                      offsetof(D3D12_FEATURE_DATA_LINEAR_ALGEBRA_MATRIX_OPERATION_SUPPORT,
                               ThreadOuterProductSupport) &&
                  offsetof(LinearAlgebraMatrixOperationSupportData, AccumulateStore) ==
                      offsetof(D3D12_FEATURE_DATA_LINEAR_ALGEBRA_MATRIX_OPERATION_SUPPORT, AccumulateStore),
              "0x457 LinearAlgebraMatrixOperationSupportData layout matches Agility 1.621 d3d12.h");
static_assert(sizeof(LinearAlgebraMatrixConversionDestInfo) ==
                      sizeof(D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_DEST_INFO) &&
                  offsetof(LinearAlgebraMatrixConversionDestInfo, DestSize) ==
                      offsetof(D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_DEST_INFO, DestSize) &&
                  offsetof(LinearAlgebraMatrixConversionDestInfo, DestLayout) ==
                      offsetof(D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_DEST_INFO, DestLayout) &&
                  offsetof(LinearAlgebraMatrixConversionDestInfo, DestStride) ==
                      offsetof(D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_DEST_INFO, DestStride) &&
                  offsetof(LinearAlgebraMatrixConversionDestInfo, NumRows) ==
                      offsetof(D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_DEST_INFO, NumRows) &&
                  offsetof(LinearAlgebraMatrixConversionDestInfo, NumColumns) ==
                      offsetof(D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_DEST_INFO, NumColumns) &&
                  offsetof(LinearAlgebraMatrixConversionDestInfo, DestDataType) ==
                      offsetof(D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_DEST_INFO, DestDataType),
              "LinearAlgebraMatrixConversionDestInfo layout matches Agility 1.621 d3d12.h");
static_assert(sizeof(LinearAlgebraMatrixConversionSrcInfo) ==
                      sizeof(D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_SRC_INFO) &&
                  offsetof(LinearAlgebraMatrixConversionSrcInfo, SrcSize) ==
                      offsetof(D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_SRC_INFO, SrcSize) &&
                  offsetof(LinearAlgebraMatrixConversionSrcInfo, SrcDataType) ==
                      offsetof(D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_SRC_INFO, SrcDataType) &&
                  offsetof(LinearAlgebraMatrixConversionSrcInfo, SrcLayout) ==
                      offsetof(D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_SRC_INFO, SrcLayout) &&
                  offsetof(LinearAlgebraMatrixConversionSrcInfo, SrcStride) ==
                      offsetof(D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_SRC_INFO, SrcStride),
              "LinearAlgebraMatrixConversionSrcInfo layout matches Agility 1.621 d3d12.h");
static_assert(sizeof(LinearAlgebraMatrixConversionDataDesc) ==
                      sizeof(D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_DATA) &&
                  offsetof(LinearAlgebraMatrixConversionDataDesc, DestVA) ==
                      offsetof(D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_DATA, DestVA) &&
                  offsetof(LinearAlgebraMatrixConversionDataDesc, SrcVA) ==
                      offsetof(D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_DATA, SrcVA),
              "LinearAlgebraMatrixConversionDataDesc layout matches Agility 1.621 d3d12.h");
static_assert(sizeof(LinearAlgebraMatrixConversionInfo) ==
                      sizeof(D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_INFO) &&
                  offsetof(LinearAlgebraMatrixConversionInfo, DestInfo) ==
                      offsetof(D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_INFO, DestInfo) &&
                  offsetof(LinearAlgebraMatrixConversionInfo, SrcInfo) ==
                      offsetof(D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_INFO, SrcInfo) &&
                  offsetof(LinearAlgebraMatrixConversionInfo, DataDesc) ==
                      offsetof(D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_INFO, DataDesc),
              "LinearAlgebraMatrixConversionInfo layout matches Agility 1.621 d3d12.h");
#endif

} // namespace native12::sm610
