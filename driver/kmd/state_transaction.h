/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include <ntddk.h>
#include "../state/transfer.h"
// Internal SYSTEM initializer only. The caller verifies the protected input
// file, device/package/boot/transaction binding before this registry commit.
// An already applied transaction is never replayed over current user choices.
NTSTATUS DriverStateOpenRootPath(HANDLE shared,PCWSTR rootSubpath,BOOLEAN create,PHANDLE key);
NTSTATUS DriverStateCommitTransfer(HANDLE shared,const void *buffer,ULONG bytes);
NTSTATUS DriverStateFinishAccepted(HANDLE shared,const AMDGPU_TRANSFER_HEADER *receipt);
NTSTATUS DriverStateCommitTransferAt(HANDLE shared,PCWSTR rootSubpath,const void *buffer,ULONG bytes);
NTSTATUS DriverStateFinishAcceptedAt(HANDLE shared,PCWSTR rootSubpath,const AMDGPU_TRANSFER_HEADER *receipt);
