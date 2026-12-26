// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The limits of the translation against the headers of DXVK. A unit of its own: the DXVK headers and the WDK headers
// declare the same KMT functions in two ways.
#include "input-layout-data.h"
#include "dxvk/dxvk_constant_state.h"
static_assert(bc250::umd::vertex_attribute_limit == dxvk::MaxNumVertexAttributes);
static_assert(bc250::umd::vertex_binding_limit == dxvk::MaxNumVertexBindings);
