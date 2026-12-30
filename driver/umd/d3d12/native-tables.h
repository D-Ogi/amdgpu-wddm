/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include <windows.h>
#include <d3d12umddi.h>
namespace native12 {
struct Adapter;
class ExtendedFeatureRegistry;
HRESULT fill_native_tables(Adapter&,D3D12DDI_TABLE_TYPE,void*,SIZE_T,UINT,D3D12DDI_HRTTABLE) noexcept;
// The driver's extended-feature registry (Feature 15 Linear Algebra v5 + Table 29), attached in OpenAdapter12.
const ExtendedFeatureRegistry& driver_extended_feature_registry() noexcept;
// The table types fill_native_tables answers itself, as its own switch lists them. The extended-feature registry
// must serve none of them: the shell would hold two answers for one type, and the runtime would get whichever the
// call order gave it. extended_features_valid (extended-features.h) refuses an entry with one of these types, and
// the host test walks this list.
inline constexpr D3D12DDI_TABLE_TYPE kNativeFilledTableTypes[]{
    D3D12DDI_TABLE_TYPE_DEVICE_CORE,
    D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D,
    D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D,
    D3D12DDI_TABLE_TYPE_0043_RENDER_PASS,
    D3D12DDI_TABLE_TYPE_0020_EXTENDED_FEATURES,
    D3D12DDI_TABLE_TYPE_0096_EXTENDED_FEATURES,
};
}
