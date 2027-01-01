/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Unified KMD service-name resolution for driver/state callers.
   Callers must include <windows.h>, <winsvc.h>, <setupapi.h>, and <devguid.h>
   before this header. */
#pragma once

#include "../contract/amdgpu_service_names.h"

/* Reads SPDRP_SERVICE (REG_SZ, NUL-terminated) from a SetupAPI display devnode
   and returns its canonical priority rank (0 = nagyu, 1 = bc250kmd, -1 = other). */
AMDGPU_KMD_SERVICE_INLINE int AmdgpuStateDeviceServiceRank(HDEVINFO devices, SP_DEVINFO_DATA *device)
{
    WCHAR service[256];
    DWORD type = 0, needed = 0;
    ZeroMemory(service, sizeof(service));
    if (!SetupDiGetDeviceRegistryPropertyW(devices, device, SPDRP_SERVICE, &type, (BYTE *)service,
                                           sizeof(service), &needed)) {
        return -1;
    }
    if (type != REG_SZ || needed < sizeof(WCHAR) || needed > sizeof(service) ||
        (needed % sizeof(WCHAR)) != 0 || service[needed / sizeof(WCHAR) - 1] != L'\0') {
        return -1;
    }
    return amdgpu_kmd_service_rank(service);
}

/* Scans all present display-class devnodes (DIGCF_PRESENT) and writes the
   lowest matching KMD service rank (0, 1, or -1 if none). Propagates SetupAPI
   errors directly without falling through. */
AMDGPU_KMD_SERVICE_INLINE DWORD AmdgpuStatePresentServiceRank(int *out_rank)
{
    HDEVINFO devices;
    SP_DEVINFO_DATA device;
    DWORD index, error = ERROR_SUCCESS;
    int best_rank = -1;
    if (!out_rank) {
        return ERROR_INVALID_PARAMETER;
    }
    *out_rank = -1;
    devices = SetupDiGetClassDevsW(&GUID_DEVCLASS_DISPLAY, NULL, NULL, DIGCF_PRESENT);
    if (devices == INVALID_HANDLE_VALUE) {
        return GetLastError();
    }
    ZeroMemory(&device, sizeof(device));
    device.cbSize = sizeof(device);
    for (index = 0;; ++index) {
        int rank;
        if (!SetupDiEnumDeviceInfo(devices, index, &device)) {
            error = GetLastError();
            if (error == ERROR_NO_MORE_ITEMS) {
                error = ERROR_SUCCESS;
            }
            break;
        }
        rank = AmdgpuStateDeviceServiceRank(devices, &device);
        if (rank >= 0 && (best_rank < 0 || rank < best_rank)) {
            best_rank = rank;
        }
    }
    SetupDiDestroyDeviceInfoList(devices);
    if (error == ERROR_SUCCESS) {
        *out_rank = best_rank;
    }
    return error;
}

/* With no present device, the state and its catalog must follow the same SCM priority. */
AMDGPU_KMD_SERVICE_INLINE DWORD AmdgpuStateOpenInstalledKmdService(SC_HANDLE manager, DWORD access,
                                                                   SC_HANDLE *out_service, int *out_rank)
{
    size_t i;
    DWORD error;
    *out_service = NULL;
    *out_rank = -1;
    error = ERROR_SERVICE_DOES_NOT_EXIST;
    for (i = 0; i < AMDGPU_KMD_SERVICE_COUNT; ++i) {
        SC_HANDLE service = OpenServiceW(manager, amdgpu_kmd_service_name(i), access);
        if (service) {
            *out_service = service;
            *out_rank = (int)i;
            return ERROR_SUCCESS;
        }
        error = GetLastError();
        if (error != ERROR_SERVICE_DOES_NOT_EXIST) {
            return error;
        }
    }
    return error;
}

/* Opens the KMD service matching the active present display device first so
   SCM callers and PackagePath never split-brain when both services exist in
   SCM. Falls back to priority-ordered SCM probing ("nagyu", then "bc250kmd")
   only when no present KMD display device exists. */
AMDGPU_KMD_SERVICE_INLINE DWORD AmdgpuStateOpenKmdService(SC_HANDLE manager, DWORD access,
                                                          SC_HANDLE *out_service)
{
    int present_rank = -1;
    DWORD error;
    if (!out_service) {
        return ERROR_INVALID_PARAMETER;
    }
    *out_service = NULL;
    error = AmdgpuStatePresentServiceRank(&present_rank);
    if (error != ERROR_SUCCESS) {
        return error;
    }
    if (present_rank >= 0) {
        SC_HANDLE service = OpenServiceW(manager, amdgpu_kmd_service_name((size_t)present_rank), access);
        if (!service) {
            return GetLastError();
        }
        *out_service = service;
        return ERROR_SUCCESS;
    }
    return AmdgpuStateOpenInstalledKmdService(manager, access, out_service, &present_rank);
}
