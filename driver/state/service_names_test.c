/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// CPU-only tests for the shared KMD service-name header, unified state
// service_resolve.h, and the real PackagePath implementation from
// driver/state/windows.c against fake SetupAPI and registry boundaries.
// No real device, registry, or SCM access.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winsvc.h>
#include <setupapi.h>
#include <initguid.h>
#include <devguid.h>
#include <strsafe.h>
#include <stdio.h>
#include <string.h>
#include "state.h"
#include "../contract/amdgpu_service_names.h"

static unsigned checks, failures, cases;
static const char *case_name;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; \
    printf("FAIL %s line %u: %s\n", case_name, (unsigned)__LINE__, #x); } } while (0)

typedef struct fake_device {
    const WCHAR *service;
    BOOL present;
    const WCHAR *catalog;
    DWORD open_error;
    DWORD query_error;
} FAKE_DEVICE;

static const FAKE_DEVICE *fake_devices;
static DWORD fake_device_count;
static DWORD fake_get_class_error;
static DWORD fake_enum_error;
static DWORD fake_enum_error_at;
static DWORD fake_last_error;
static const WCHAR *installed_service;
static unsigned scm_live;
static int scm_token, service_token;
static DWORD dev_list_flags;
static unsigned dev_list_open, dev_list_closed;
static unsigned dev_key_opens[8], dev_key_live[8], dev_key_closed[8];
static unsigned dev_list_token;

#define FAKE_DEVINFO ((HDEVINFO)(void *)&dev_list_token)
#define FAKE_DEVKEY(idx) ((HKEY)(ULONG_PTR)(0x1000u + (idx)))

static void ResetDevices(const char *name, const FAKE_DEVICE *devs, DWORD count)
{
    ++cases; case_name = name;
    fake_devices = devs; fake_device_count = count;
    fake_get_class_error = 0; fake_enum_error = 0; fake_enum_error_at = 0xFFFFFFFFu;
    fake_last_error = ERROR_SUCCESS;
    installed_service = NULL;
    dev_list_flags = 0;
    dev_list_open = dev_list_closed = 0;
    memset(dev_key_opens, 0, sizeof(dev_key_opens));
    memset(dev_key_live, 0, sizeof(dev_key_live));
    memset(dev_key_closed, 0, sizeof(dev_key_closed));
}

static DWORD WINAPI FakeGetLastError(void) { return fake_last_error; }

static HDEVINFO WINAPI FakeSetupDiGetClassDevsW(const GUID *cls, PCWSTR enumerator, HWND parent, DWORD flags)
{
    CHECK(cls != NULL && IsEqualGUID(cls, &GUID_DEVCLASS_DISPLAY));
    CHECK(enumerator == NULL && parent == NULL);
    CHECK(flags == DIGCF_PRESENT || (flags == 0 && dev_list_closed == 1 && installed_service));
    dev_list_flags = flags;
    if (fake_get_class_error) { fake_last_error = fake_get_class_error; return INVALID_HANDLE_VALUE; }
    ++dev_list_open;
    return FAKE_DEVINFO;
}

static BOOL WINAPI FakeSetupDiEnumDeviceInfo(HDEVINFO list, DWORD index, PSP_DEVINFO_DATA data)
{
    DWORD k, visible = 0;
    CHECK(list == FAKE_DEVINFO && dev_list_open == dev_list_closed + 1);
    CHECK(data != NULL && data->cbSize == sizeof(*data));
    if (fake_enum_error && index == fake_enum_error_at) {
        fake_last_error = fake_enum_error;
        return FALSE;
    }
    for (k = 0; k < fake_device_count; ++k) {
        if ((dev_list_flags & DIGCF_PRESENT) && !fake_devices[k].present) {
            continue;
        }
        if (visible == index) {
            data->DevInst = k;
            return TRUE;
        }
        ++visible;
    }
    fake_last_error = ERROR_NO_MORE_ITEMS;
    return FALSE;
}

static BOOL WINAPI FakeSetupDiGetDeviceRegistryPropertyW(HDEVINFO list, PSP_DEVINFO_DATA data,
    DWORD prop, PDWORD reg_type, PBYTE buf, DWORD buf_size, PDWORD req_size)
{
    const WCHAR *svc; size_t bytes;
    CHECK(list == FAKE_DEVINFO && data != NULL && data->DevInst < fake_device_count);
    CHECK(prop == SPDRP_SERVICE);
    svc = fake_devices[data->DevInst].service;
    if (!svc) { fake_last_error = ERROR_INVALID_DATA; return FALSE; }
    bytes = (wcslen(svc) + 1) * sizeof(WCHAR);
    if (req_size) *req_size = (DWORD)bytes;
    if (reg_type) *reg_type = REG_SZ;
    if (bytes > buf_size) { fake_last_error = ERROR_INSUFFICIENT_BUFFER; return FALSE; }
    memcpy(buf, svc, bytes);
    return TRUE;
}

static HKEY WINAPI FakeSetupDiOpenDevRegKey(HDEVINFO list, PSP_DEVINFO_DATA data, DWORD scope,
    DWORD hw_profile, DWORD key_type, REGSAM sam)
{
    DWORD idx;
    CHECK(list == FAKE_DEVINFO && data != NULL && data->DevInst < fake_device_count);
    CHECK(scope == DICS_FLAG_GLOBAL && hw_profile == 0 && key_type == DIREG_DRV && sam == KEY_QUERY_VALUE);
    idx = data->DevInst;
    if (idx < 8) ++dev_key_opens[idx];
    if (fake_devices[idx].open_error) {
        fake_last_error = fake_devices[idx].open_error;
        return INVALID_HANDLE_VALUE;
    }
    if (idx < 8) { CHECK(dev_key_live[idx] == 0); dev_key_live[idx] = 1; }
    return FAKE_DEVKEY(idx);
}

static LSTATUS WINAPI FakeRegQueryValueExW(HKEY key, LPCWSTR name, LPDWORD reserved, LPDWORD type,
    LPBYTE data, LPDWORD bytes)
{
    ULONG_PTR raw = (ULONG_PTR)key; DWORD idx; const WCHAR *val; size_t need;
    CHECK(reserved == NULL && name != NULL && !wcscmp(name, L"AmdgpuStateCatalog"));
    CHECK(raw >= 0x1000u && raw < 0x1000u + fake_device_count);
    idx = (DWORD)(raw - 0x1000u);
    CHECK(idx < 8 && dev_key_live[idx] == 1);
    if (fake_devices[idx].query_error) return (LSTATUS)fake_devices[idx].query_error;
    val = fake_devices[idx].catalog;
    if (!val) return ERROR_FILE_NOT_FOUND;
    need = (wcslen(val) + 1) * sizeof(WCHAR);
    if (type) *type = REG_SZ;
    if (*bytes < need) { *bytes = (DWORD)need; return ERROR_MORE_DATA; }
    memcpy(data, val, need);
    *bytes = (DWORD)need;
    return ERROR_SUCCESS;
}

static LSTATUS WINAPI FakeRegCloseKey(HKEY key)
{
    ULONG_PTR raw = (ULONG_PTR)key; DWORD idx;
    CHECK(raw >= 0x1000u && raw < 0x1000u + fake_device_count);
    idx = (DWORD)(raw - 0x1000u);
    if (idx < 8) { CHECK(dev_key_live[idx] == 1); dev_key_live[idx] = 0; ++dev_key_closed[idx]; }
    fake_last_error = ERROR_INVALID_HANDLE;
    return ERROR_SUCCESS;
}

static BOOL WINAPI FakeSetupDiDestroyDeviceInfoList(HDEVINFO list)
{
    CHECK(list == FAKE_DEVINFO && dev_list_open == dev_list_closed + 1);
    ++dev_list_closed;
    fake_last_error = ERROR_INVALID_HANDLE;
    return TRUE;
}

static SC_HANDLE WINAPI FakeOpenSCManagerW(LPCWSTR machine, LPCWSTR database, DWORD access)
{
    CHECK(!machine && !database && access == SC_MANAGER_CONNECT && !scm_live);
    ++scm_live;
    return (SC_HANDLE)&scm_token;
}

static SC_HANDLE WINAPI FakeOpenServiceW(SC_HANDLE manager, LPCWSTR name, DWORD access)
{
    CHECK(manager == (SC_HANDLE)&scm_token && access == SERVICE_QUERY_CONFIG);
    if (installed_service && !wcscmp(installed_service, name)) {
        ++scm_live;
        return (SC_HANDLE)&service_token;
    }
    fake_last_error = ERROR_SERVICE_DOES_NOT_EXIST;
    return NULL;
}

static BOOL WINAPI FakeCloseServiceHandle(SC_HANDLE handle)
{
    CHECK(scm_live && (handle == (SC_HANDLE)&scm_token || handle == (SC_HANDLE)&service_token));
    --scm_live;
    return TRUE;
}

#define OpenSCManagerW FakeOpenSCManagerW
#define CloseServiceHandle FakeCloseServiceHandle
#define GetLastError FakeGetLastError
#define SetupDiGetClassDevsW FakeSetupDiGetClassDevsW
#define SetupDiEnumDeviceInfo FakeSetupDiEnumDeviceInfo
#define SetupDiGetDeviceRegistryPropertyW FakeSetupDiGetDeviceRegistryPropertyW
#define SetupDiOpenDevRegKey FakeSetupDiOpenDevRegKey
#define RegQueryValueExW FakeRegQueryValueExW
#define RegCloseKey FakeRegCloseKey
#define SetupDiDestroyDeviceInfoList FakeSetupDiDestroyDeviceInfoList
#define OpenServiceW FakeOpenServiceW

#include "service_resolve.h"

/* ACTUAL_STATUS */
/* ACTUAL_STRING */
/* ACTUAL_PACKAGE_PATH */

static void CheckCleanHandles(void)
{
    unsigned i;
    CHECK(dev_list_open == dev_list_closed && !scm_live);
    for (i = 0; i < 8; ++i) {
        CHECK(dev_key_live[i] == 0);
        CHECK(dev_key_closed[i] <= dev_key_opens[i]);
    }
}

static void CheckContractHelpers(void)
{
    ++cases; case_name = "contract canonical order and ranks";
    {
        size_t expected_count = AMDGPU_KMD_SERVICE_COUNT;
        CHECK(expected_count == 2u);
    }
    CHECK(amdgpu_kmd_service_name(0) && !wcscmp(amdgpu_kmd_service_name(0), L"nagyu"));
    CHECK(amdgpu_kmd_service_name(1) && !wcscmp(amdgpu_kmd_service_name(1), L"bc250kmd"));
    CHECK(amdgpu_kmd_service_name(2) == NULL);

    CHECK(amdgpu_kmd_ascii_ieq_w(L"nagyu", L"NAGYU") == 1);
    CHECK(amdgpu_kmd_ascii_ieq_w(L"bc250kmd", L"Bc250Kmd") == 1);
    CHECK(amdgpu_kmd_ascii_ieq_w(L"nagyu", L"nagyu2") == 0);
    CHECK(amdgpu_kmd_ascii_ieq_w(NULL, L"nagyu") == 0);
    CHECK(amdgpu_kmd_ascii_ieq_w(L"nagyu", NULL) == 0);

    CHECK(amdgpu_kmd_service_rank(L"nagyu") == 0);
    CHECK(amdgpu_kmd_service_rank(L"NAGYU") == 0);
    CHECK(amdgpu_kmd_service_rank(L"Nagyu") == 0);
    CHECK(amdgpu_kmd_service_rank(L"bc250kmd") == 1);
    CHECK(amdgpu_kmd_service_rank(L"BC250KMD") == 1);
    CHECK(amdgpu_kmd_service_rank(L"Bc250Kmd") == 1);

    // Reject NULL, empty, foreign drivers, and prefix/suffix traps.
    CHECK(amdgpu_kmd_service_rank(NULL) == -1);
    CHECK(amdgpu_kmd_service_rank(L"") == -1);
    CHECK(amdgpu_kmd_service_rank(L"amdkmdag") == -1);
    CHECK(amdgpu_kmd_service_rank(L"BasicDisplay") == -1);
    CHECK(amdgpu_kmd_service_rank(L"nagyu2") == -1);
    CHECK(amdgpu_kmd_service_rank(L"bc250kmd_old") == -1);
    CHECK(amdgpu_kmd_service_rank(L"nagy") == -1);
    CHECK(amdgpu_kmd_service_rank(L"bc250km") == -1);
    CHECK(amdgpu_kmd_service_rank(L" nagyu") == -1);
    CHECK(amdgpu_kmd_service_rank(L"nagyu ") == -1);
}

static void CheckPresentServiceRank(void)
{
    int rank;
    DWORD err;

    {
        static const FAKE_DEVICE devs[] = { { L"nagyu", TRUE, NULL, 0, 0 } };
        ResetDevices("present rank nagyu only", devs, 1);
        rank = 99;
        err = AmdgpuStatePresentServiceRank(&rank);
        CHECK(err == ERROR_SUCCESS && rank == 0);
        CheckCleanHandles();
    }
    {
        static const FAKE_DEVICE devs[] = { { L"bc250kmd", TRUE, NULL, 0, 0 } };
        ResetDevices("present rank bc250kmd only", devs, 1);
        rank = 99;
        err = AmdgpuStatePresentServiceRank(&rank);
        CHECK(err == ERROR_SUCCESS && rank == 1);
        CheckCleanHandles();
    }
    {
        static const FAKE_DEVICE devs[] = {
            { L"bc250kmd", TRUE, NULL, 0, 0 },
            { L"nagyu", TRUE, NULL, 0, 0 }
        };
        ResetDevices("present rank both legacy first", devs, 2);
        rank = 99;
        err = AmdgpuStatePresentServiceRank(&rank);
        CHECK(err == ERROR_SUCCESS && rank == 0);
        CheckCleanHandles();
    }
    {
        static const FAKE_DEVICE devs[] = {
            { L"nagyu", FALSE, NULL, 0, 0 },
            { L"bc250kmd", TRUE, NULL, 0, 0 }
        };
        ResetDevices("present rank phantom nagyu ignored", devs, 2);
        rank = 99;
        err = AmdgpuStatePresentServiceRank(&rank);
        CHECK(err == ERROR_SUCCESS && rank == 1);
        CheckCleanHandles();
    }
    {
        static const FAKE_DEVICE devs[] = {
            { L"nagyu", FALSE, NULL, 0, 0 },
            { L"BasicDisplay", TRUE, NULL, 0, 0 }
        };
        ResetDevices("present rank no present kmd", devs, 2);
        rank = 99;
        err = AmdgpuStatePresentServiceRank(&rank);
        CHECK(err == ERROR_SUCCESS && rank == -1);
        CheckCleanHandles();
    }
    {
        static const FAKE_DEVICE devs[] = { { L"bc250kmd", TRUE, NULL, 0, 0 } };
        ResetDevices("present rank get class error", devs, 1);
        fake_get_class_error = ERROR_ACCESS_DENIED;
        rank = 99;
        err = AmdgpuStatePresentServiceRank(&rank);
        CHECK(err == ERROR_ACCESS_DENIED && rank == -1);
        CHECK(dev_list_open == 0 && dev_list_closed == 0);
    }
    {
        static const FAKE_DEVICE devs[] = { { L"bc250kmd", TRUE, NULL, 0, 0 } };
        ResetDevices("present rank enum error mid-scan", devs, 1);
        fake_enum_error = ERROR_INVALID_DATA;
        fake_enum_error_at = 1;
        rank = 99;
        err = AmdgpuStatePresentServiceRank(&rank);
        CHECK(err == ERROR_INVALID_DATA && rank == -1);
        CheckCleanHandles();
    }
    {
        ResetDevices("present rank null out", NULL, 0);
        err = AmdgpuStatePresentServiceRank(NULL);
        CHECK(err == ERROR_INVALID_PARAMETER);
        CHECK(dev_list_open == 0 && dev_list_closed == 0);
    }
}

static void CheckPackagePaths(void)
{
    WCHAR out[256]; DWORD err; unsigned int rc;

    // 1. present nagyu only
    {
        static const FAKE_DEVICE devs[] = { { L"nagyu", TRUE, L"X:\\Store\\nagyu\\amdgpu-state.bin", 0, 0 } };
        ResetDevices("package nagyu only", devs, 1);
        out[0] = 0; err = 99;
        rc = PackagePath(out, 256, &err);
        CHECK(rc == AMDGPU_STATE_OK && err == ERROR_SUCCESS);
        CHECK(!wcscmp(out, L"X:\\Store\\nagyu\\amdgpu-state.bin"));
        CHECK(dev_key_opens[0] == 1);
        CheckCleanHandles();
    }
    // 2. present bc250kmd only
    {
        static const FAKE_DEVICE devs[] = { { L"bc250kmd", TRUE, L"X:\\Store\\bc250kmd\\amdgpu-state.bin", 0, 0 } };
        ResetDevices("package bc250kmd only", devs, 1);
        out[0] = 0; err = 99;
        rc = PackagePath(out, 256, &err);
        CHECK(rc == AMDGPU_STATE_OK && err == ERROR_SUCCESS);
        CHECK(!wcscmp(out, L"X:\\Store\\bc250kmd\\amdgpu-state.bin"));
        CHECK(dev_key_opens[0] == 1);
        CheckCleanHandles();
    }
    // 3a. both present [bc250kmd, nagyu] -> nagyu wins, legacy dev key never opened
    {
        static const FAKE_DEVICE devs[] = {
            { L"bc250kmd", TRUE, L"X:\\Store\\bc250kmd\\amdgpu-state.bin", ERROR_ACCESS_DENIED, 0 },
            { L"nagyu", TRUE, L"X:\\Store\\nagyu\\amdgpu-state.bin", 0, 0 }
        };
        ResetDevices("package both legacy first nagyu wins", devs, 2);
        out[0] = 0; err = 99;
        rc = PackagePath(out, 256, &err);
        CHECK(rc == AMDGPU_STATE_OK && err == ERROR_SUCCESS);
        CHECK(!wcscmp(out, L"X:\\Store\\nagyu\\amdgpu-state.bin"));
        CHECK(dev_key_opens[0] == 0 && dev_key_opens[1] == 1);
        CheckCleanHandles();
    }
    // 3b. both present [nagyu, bc250kmd] -> nagyu wins, legacy dev key never opened
    {
        static const FAKE_DEVICE devs[] = {
            { L"nagyu", TRUE, L"X:\\Store\\nagyu\\amdgpu-state.bin", 0, 0 },
            { L"bc250kmd", TRUE, L"X:\\Store\\bc250kmd\\amdgpu-state.bin", 0, ERROR_FILE_NOT_FOUND }
        };
        ResetDevices("package both nagyu first nagyu wins", devs, 2);
        out[0] = 0; err = 99;
        rc = PackagePath(out, 256, &err);
        CHECK(rc == AMDGPU_STATE_OK && err == ERROR_SUCCESS);
        CHECK(!wcscmp(out, L"X:\\Store\\nagyu\\amdgpu-state.bin"));
        CHECK(dev_key_opens[0] == 1 && dev_key_opens[1] == 0);
        CheckCleanHandles();
    }
    // 4a. phantom/non-present nagyu + present bc250kmd (phantom first) -> bc250kmd wins
    {
        static const FAKE_DEVICE devs[] = {
            { L"nagyu", FALSE, L"X:\\Store\\phantom-nagyu\\amdgpu-state.bin", 0, 0 },
            { L"bc250kmd", TRUE, L"X:\\Store\\bc250kmd\\amdgpu-state.bin", 0, 0 }
        };
        ResetDevices("package phantom nagyu first ignored for present bc250kmd", devs, 2);
        out[0] = 0; err = 99;
        rc = PackagePath(out, 256, &err);
        CHECK(rc == AMDGPU_STATE_OK && err == ERROR_SUCCESS);
        CHECK(!wcscmp(out, L"X:\\Store\\bc250kmd\\amdgpu-state.bin"));
        CHECK(dev_key_opens[0] == 0 && dev_key_opens[1] == 1);
        CheckCleanHandles();
    }
    // 4b. phantom/non-present nagyu + present bc250kmd (present first) -> bc250kmd wins
    {
        static const FAKE_DEVICE devs[] = {
            { L"bc250kmd", TRUE, L"X:\\Store\\bc250kmd\\amdgpu-state.bin", 0, 0 },
            { L"nagyu", FALSE, L"X:\\Store\\phantom-nagyu\\amdgpu-state.bin", 0, 0 }
        };
        ResetDevices("package present bc250kmd first ignores phantom nagyu", devs, 2);
        out[0] = 0; err = 99;
        rc = PackagePath(out, 256, &err);
        CHECK(rc == AMDGPU_STATE_OK && err == ERROR_SUCCESS);
        CHECK(!wcscmp(out, L"X:\\Store\\bc250kmd\\amdgpu-state.bin"));
        CHECK(dev_key_opens[0] == 1 && dev_key_opens[1] == 0);
        CheckCleanHandles();
    }
    // 4c. phantom-only nagyu (no present KMD device) -> AMDGPU_STATE_ABSENT
    {
        static const FAKE_DEVICE devs[] = {
            { L"nagyu", FALSE, L"X:\\Store\\phantom-nagyu\\amdgpu-state.bin", 0, 0 },
            { L"BasicDisplay", TRUE, L"X:\\Other\\basic.bin", 0, 0 }
        };
        ResetDevices("package phantom nagyu only absent", devs, 2);
        out[0] = 0; err = 0;
        rc = PackagePath(out, 256, &err);
        CHECK(rc == AMDGPU_STATE_ABSENT);
        CHECK(dev_key_opens[0] == 0 && dev_key_opens[1] == 0);
        CheckCleanHandles();
    }
    // Offline catalogs follow SCM, even when a higher-priority service has a stale devnode.
    {
        static const FAKE_DEVICE devs[] = {
            { L"nagyu", FALSE, L"X:\\old.bin", 0, 0 },
            { L"bc250kmd", FALSE, L"X:\\installed.bin", 0, 0 }
        };
        ResetDevices("package disconnected service", devs, 2);
        installed_service = L"bc250kmd";
        rc = PackagePath(out, 256, &err);
        CHECK(rc == AMDGPU_STATE_OK && err == ERROR_SUCCESS && !wcscmp(out, devs[1].catalog));
        CHECK(dev_list_open == 2 && !dev_key_opens[0] && dev_key_opens[1] == 1);
        CheckCleanHandles();

        ResetDevices("package never borrows a different offline service", devs, 1);
        installed_service = L"bc250kmd";
        rc = PackagePath(out, 256, &err);
        CHECK(rc == AMDGPU_STATE_ABSENT && !dev_key_opens[0]);
        CheckCleanHandles();
    }
    // 5. neither (foreign drivers, empty, NULL, prefix traps)
    {
        static const FAKE_DEVICE devs[] = {
            { L"amdkmdag", TRUE, L"X:\\Other\\a.bin", 0, 0 },
            { L"BasicDisplay", TRUE, L"X:\\Other\\b.bin", 0, 0 },
            { L"", TRUE, L"X:\\Other\\c.bin", 0, 0 },
            { NULL, TRUE, L"X:\\Other\\d.bin", 0, 0 },
            { L"nagyu2", TRUE, L"X:\\Other\\e.bin", 0, 0 },
            { L"bc250kmd_old", TRUE, L"X:\\Other\\f.bin", 0, 0 }
        };
        ResetDevices("package neither", devs, 6);
        out[0] = 0; err = 0;
        rc = PackagePath(out, 256, &err);
        CHECK(rc == AMDGPU_STATE_ABSENT);
        CHECK(dev_key_opens[0] == 0 && dev_key_opens[1] == 0 && dev_key_opens[2] == 0 &&
              dev_key_opens[3] == 0 && dev_key_opens[4] == 0 && dev_key_opens[5] == 0);
        CheckCleanHandles();
    }
    // 6. ASCII case-insensitivity
    {
        static const FAKE_DEVICE devs[] = {
            { L"BC250KMD", TRUE, L"X:\\Store\\legacy\\amdgpu-state.bin", 0, 0 },
            { L"NAGYU", TRUE, L"X:\\Store\\upper\\amdgpu-state.bin", 0, 0 }
        };
        ResetDevices("package case insensitive nagyu wins", devs, 2);
        out[0] = 0; err = 99;
        rc = PackagePath(out, 256, &err);
        CHECK(rc == AMDGPU_STATE_OK && err == ERROR_SUCCESS);
        CHECK(!wcscmp(out, L"X:\\Store\\upper\\amdgpu-state.bin"));
        CHECK(dev_key_opens[0] == 0 && dev_key_opens[1] == 1);
        CheckCleanHandles();
    }
    // 7. multi-GPU same winning service: matching catalog succeeds, mismatch fails schema
    {
        static const FAKE_DEVICE same[] = {
            { L"nagyu", TRUE, L"X:\\Store\\shared\\amdgpu-state.bin", 0, 0 },
            { L"NAGYU", TRUE, L"X:\\Store\\shared\\amdgpu-state.bin", 0, 0 }
        };
        static const FAKE_DEVICE diff[] = {
            { L"nagyu", TRUE, L"X:\\Store\\one\\amdgpu-state.bin", 0, 0 },
            { L"nagyu", TRUE, L"X:\\Store\\two\\amdgpu-state.bin", 0, 0 }
        };
        ResetDevices("package multi-gpu same catalog", same, 2);
        rc = PackagePath(out, 256, &err);
        CHECK(rc == AMDGPU_STATE_OK && err == ERROR_SUCCESS);
        CHECK(!wcscmp(out, L"X:\\Store\\shared\\amdgpu-state.bin"));
        CHECK(dev_key_opens[0] == 1 && dev_key_opens[1] == 1);
        CheckCleanHandles();

        ResetDevices("package multi-gpu conflicting catalog", diff, 2);
        rc = PackagePath(out, 256, &err);
        CHECK(rc == AMDGPU_STATE_SCHEMA);
        CheckCleanHandles();
    }
    // 8. Pass 1 SetupDiEnumDeviceInfo error (including ERROR_FILE_NOT_FOUND which
    //    maps to AMDGPU_STATE_ABSENT) must skip Pass 2 and never open dev keys.
    {
        static const FAKE_DEVICE devs[] = {
            { L"bc250kmd", TRUE, L"X:\\Store\\bc250kmd\\amdgpu-state.bin", 0, 0 }
        };
        ResetDevices("package pass1 file-not-found skips pass2", devs, 1);
        fake_enum_error = ERROR_FILE_NOT_FOUND;
        fake_enum_error_at = 1;
        out[0] = 0; err = 0;
        rc = PackagePath(out, 256, &err);
        CHECK(rc == AMDGPU_STATE_ABSENT && err == ERROR_FILE_NOT_FOUND);
        CHECK(dev_key_opens[0] == 0);
        CheckCleanHandles();

        ResetDevices("package pass1 access-denied skips pass2", devs, 1);
        fake_enum_error = ERROR_ACCESS_DENIED;
        fake_enum_error_at = 1;
        out[0] = 0; err = 0;
        rc = PackagePath(out, 256, &err);
        CHECK(rc == AMDGPU_STATE_ACCESS && err == ERROR_ACCESS_DENIED);
        CHECK(dev_key_opens[0] == 0);
        CheckCleanHandles();

        ResetDevices("package get-class access-denied", devs, 1);
        fake_get_class_error = ERROR_ACCESS_DENIED;
        out[0] = 0; err = 0;
        rc = PackagePath(out, 256, &err);
        CHECK(rc == AMDGPU_STATE_ACCESS && err == ERROR_ACCESS_DENIED);
        CHECK(dev_list_open == 0 && dev_list_closed == 0 && dev_key_opens[0] == 0);
    }
}

int main(void)
{
    CheckContractHelpers();
    CheckPresentServiceRank();
    CheckPackagePaths();
    printf("service names: %u cases, %u checks, %u failures; fake APIs only\n", cases, checks, failures);
    return failures ? 1 : 0;
}
