/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * driver/kmd/phoenix_paging.h - Phoenix (GC 11.0.1 / SDMA 6.0.1 / MES 11.0)
 * live WDDM 2.9 paging, UMD submission, VMID pool, and legacy engine reset
 * interface (M5 Live WDDM 2.9 Runtime Plan Rev 3, Sections 2.4 & 2.5).
 *
 * Active only in lab builds with AMDGPU_WDDM_PHOENIX_KMD enabled.
 */
#ifndef BC250_PHOENIX_PAGING_H
#define BC250_PHOENIX_PAGING_H

#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)

#include "bc250kmd.h"
#include "hip_journal.h"

#if defined(__cplusplus)
extern "C" {
#endif

NTSTATUS PhoenixPagingStart(_Inout_ BC250_DEVICE *Device);
void PhoenixPagingStop(_Inout_ BC250_DEVICE *Device);
NTSTATUS PhoenixWddmBuildPagingBuffer(_Inout_ BC250_DEVICE *Device,
                                      _Inout_ DXGKARG_BUILDPAGINGBUFFER *Args);
NTSTATUS PhoenixWddmSubmitPaging(_Inout_ BC250_DEVICE *Device,
                                 _In_opt_ const VOID *PrivateData,
                                 UINT PrivateDataSize,
                                 UINT SubmissionFenceId);
NTSTATUS PhoenixWddmSubmitUmd(_Inout_ BC250_DEVICE *Device,
                              UINT NodeOrdinal,
                              ULONGLONG RootPhysical,
                              ULONGLONG ContextId,
                              _In_ const BC250_HIP_JOURNAL_OWNER *Owner,
                              _In_ const VOID *PrivateData,
                              UINT PrivateDataSize,
                              UINT SubmissionFenceId);
NTSTATUS PhoenixWddmResetEngine(_In_ BC250_DEVICE *Device,
                                _Inout_ DXGKARG_RESETENGINE *ResetEngine);
BOOLEAN PhoenixKmdNodeBusy(_In_ BC250_DEVICE *Device, _In_ ULONG NodeOrdinal);
void PhoenixPagingLogHangDiag(_In_ BC250_DEVICE *Device,
                              UINT NodeOrdinal,
                              _In_z_ const char *Tag);

#if defined(__cplusplus)
}
#endif

#endif /* defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD) */

#endif /* BC250_PHOENIX_PAGING_H */
