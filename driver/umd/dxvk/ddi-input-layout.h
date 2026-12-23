/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// SPDX-License-Identifier: MIT
#pragma once
#include "ddi-entry.h"
namespace bc250::umd {
struct DdiInputLayout { ID3D11InputLayout *object; };
void install_input_layout_ddi(D3D11_1DDI_DEVICEFUNCS &table);
}
