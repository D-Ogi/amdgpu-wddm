// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once

// The output buffer of DxgkDdiQueryAdapterInfo. dxgkrnl owns the buffer and selects its size, which can differ from the
// structure that this driver was compiled with. An answer asks for the number of bytes that it writes and gets NULL when
// the buffer is absent or smaller. With 0 bytes the function only tells if there is a buffer.
//
// This is the only place in the driver that names pOutputData: rule R58 of tools/wddm_contract_check refuses all others.
// Include the DDI header first.
static __inline PVOID QueryOutput(_In_ const DXGKARG_QUERYADAPTERINFO* Query, _In_ SIZE_T Bytes)
{
    return (Query->OutputDataSize >= Bytes) ? Query->pOutputData : NULL;
}
