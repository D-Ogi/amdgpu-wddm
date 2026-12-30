/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once

struct IUnknown;

namespace nagi {

// Option --validate. Vulkan has no code here: the Khronos layer starts through VK_INSTANCE_LAYERS.
void EnableD3D12Validation();                                  // before D3D12CreateDevice
void PrintValidationMessages(IUnknown* device, const char* api); // D3D11 or D3D12 device; null is permitted

} // namespace nagi
