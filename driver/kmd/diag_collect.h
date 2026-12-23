/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// diag_collect.h - DxgkDdiCollectDiagnosticInfo of the full table (WDDM 2.6), included after the WDK headers.
//
// docs/design/collect-diagnostic-info.md is the design. wddm.c sets the member from WDDMVersion 2.6
// (tools/wddm_contract_check rule R54); the display-only table has no such member (KMDDOD_INITIALIZATION_DATA).
#pragma once

// The black box of the device object: the AddDevice record, the start record, and the adapter and display state
// when hAdapter is the block of the device object that owns this image. PASSIVE_LEVEL, synchronization level zero:
// no lock, no register, no pointer of the device block.
DXGKDDI_COLLECTDIAGNOSTICINFO Bc250CollectDiagnosticInfo;
