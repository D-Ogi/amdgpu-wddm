/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include <ntddk.h>
#include "../state/state.h"
#include "../state/transfer.h"
#include "state_adapter.h"
void GuardLog(_In_z_ const char* Format, ...);
NTSTATUS BoardMemoryStoreProbeDirectory(void);
NTSTATUS DriverStateInit(PDRIVER_OBJECT driver);
void DriverStateClose(void);
BOOLEAN DriverStateReady(void);
// Returned handles belong to the caller. No handle for P is ever writable.
NTSTATUS DriverStateOpenData(PHANDLE key);
NTSTATUS DriverStateOpenVolatile(PCWSTR child, BOOLEAN create, PHANDLE key);
NTSTATUS DriverStateNumber(PCWSTR child,PCWSTR name,BOOLEAN effective,ULONG *value);
// Effective value of a generated root DWORD key in the primary adapter.
NTSTATUS DriverStateReadDword(const AMDGPU_STATE_SPEC *key,ULONG *out);
// TRUE only when a setting or a record is certainly not stored; a default does not count. A read that fails is FALSE
// and closes no group, unlike above: the caller has a safe answer for "not known" (marked_store.h, DpmCurveStored).
BOOLEAN DriverStateAbsent(PCWSTR name);
NTSTATUS DriverStateSet(PCWSTR child, PCWSTR name, ULONG type, const void *data, ULONG bytes);
NTSTATUS DriverStateClear(PCWSTR child, PCWSTR name);
// Invalid optional inputs close their whole tuning operation before consumers
// read individual fields. Required inputs fail DriverStateInit instead.
BOOLEAN DriverStateGroupEnabled(ULONG group);
NTSTATUS DriverStateReceipt(AMDGPU_TRANSFER_HEADER *receipt);
NTSTATUS DriverStateValidateDevice(PDEVICE_OBJECT device);
// StartDevice only, before persistent diagnostics, admission and hardware I/O.
NTSTATUS DriverStateActivateDevice(PDEVICE_OBJECT device);
ULONG DriverStateEntryFullWddm(void);
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
// The four fields of PackageProductVersion from the active INF. Valid during the start.
PCSTR DriverStateProductVersion(void);
#endif
// SYSTEM worker only, after the caller resolves the actual PDO identity.
NTSTATUS DriverStateActivate(const unsigned char deviceHash[32]);
NTSTATUS DriverStateConsumeBoardSeed(BOOLEAN *first);
// Positive board identification gate for BC-250 board defaults (ADR 0022).
void DriverStateSetBoardAllowed(BOOLEAN allowed);

// Per-adapter state store operations (ADR 0022). Each adapter owns its own
// DRIVER_STATE_ADAPTER context and StateV2\Adapters\<device_hash> subtree.
void DriverStateAdapterInit(DRIVER_STATE_ADAPTER *adapter);
void DriverStateAdapterClose(DRIVER_STATE_ADAPTER *adapter);
BOOLEAN DriverStateAdapterReady(const DRIVER_STATE_ADAPTER *adapter);
BOOLEAN DriverStateAdapterGroupEnabled(const DRIVER_STATE_ADAPTER *adapter, ULONG group);
void DriverStateAdapterSetBoardAllowed(DRIVER_STATE_ADAPTER *adapter, BOOLEAN allowed);
NTSTATUS DriverStateAdapterActivate(DRIVER_STATE_ADAPTER *adapter, const unsigned char deviceHash[32]);
NTSTATUS DriverStateAdapterOpenData(DRIVER_STATE_ADAPTER *adapter, PHANDLE key);
NTSTATUS DriverStateAdapterOpenVolatile(DRIVER_STATE_ADAPTER *adapter, PCWSTR child, BOOLEAN create, PHANDLE key);
NTSTATUS DriverStateAdapterQuery(DRIVER_STATE_ADAPTER *adapter, PCWSTR child, PCWSTR name, ULONG mode,
    AMDGPU_STATE_VALUE *value, PVOID data, ULONG capacity);
NTSTATUS DriverStateAdapterNumber(DRIVER_STATE_ADAPTER *adapter, PCWSTR child, PCWSTR name,
    BOOLEAN effective, ULONG *value);
NTSTATUS DriverStateAdapterSet(DRIVER_STATE_ADAPTER *adapter, PCWSTR child, PCWSTR name,
    ULONG type, const void *data, ULONG bytes);
NTSTATUS DriverStateAdapterClear(DRIVER_STATE_ADAPTER *adapter, PCWSTR child, PCWSTR name);
NTSTATUS DriverStateAdapterReceipt(DRIVER_STATE_ADAPTER *adapter, AMDGPU_TRANSFER_HEADER *receipt);
NTSTATUS DriverStateAdapterConsumeBoardSeed(DRIVER_STATE_ADAPTER *adapter, BOOLEAN *first);
