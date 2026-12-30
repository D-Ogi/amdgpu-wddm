/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Actual Origin/SharedRoot/AmdgpuClientLogDirectory bodies plus
// driver/state/service_resolve.h with only the Windows API boundary replaced.
// No registry, SCM, SetupAPI, device, GPU or service operation reaches Windows.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winsvc.h>
#include <setupapi.h>
#include <initguid.h>
#include <devguid.h>
#include <stdio.h>
#include <string.h>
#include "transfer.h"
#include "../contract/amdgpu_service_names.h"

// GetSharedServiceRegistryStateKey requires this right on the service handle.
// Keep the expected mask in one place, separate from extracted production code.
#define REQUIRED_SERVICE_ACCESS SERVICE_QUERY_CONFIG

static unsigned checks, failures, cases;
static const char *case_name;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; \
    printf("FAIL %s line %u: %s\n", case_name, (unsigned)__LINE__, #x); } } while (0)

typedef struct fake_present_device {
    const WCHAR *service;
    BOOL present;
} FAKE_PRESENT_DEVICE;

enum { MANAGER, SERVICE, SHARED, ROOT, HANDLE_COUNT };
static unsigned tokens[HANDLE_COUNT], live[HANDLE_COUNT], opened[HANDLE_COUNT], closed[HANDLE_COUNT];
static unsigned manager_calls, service_calls, shared_calls, root_calls, directory_calls;
static DWORD manager_error, shared_error, root_error, last_error, service_access;
static DWORD service_errors[AMDGPU_KMD_SERVICE_COUNT];
static int probed_ranks[AMDGPU_KMD_SERVICE_COUNT + 2];
static unsigned probed_count;
static int opened_rank;
static REGSAM expected_key_access;
static DWORD directory_error, expected_directory_capacity;
static const WCHAR *directory_paths[AMDGPU_KMD_SERVICE_COUNT];
static BOOL directory_unterminated;

static const FAKE_PRESENT_DEVICE *fake_devices;
static DWORD fake_device_count;
static DWORD dev_class_error, dev_enum_error, dev_enum_error_at, dev_list_flags;
static unsigned dev_class_calls, dev_list_open, dev_list_closed;
static unsigned dev_list_token;

#define FAKE_SC(i) ((SC_HANDLE)(void *)&tokens[i])
#define FAKE_KEY(i) ((HKEY)(void *)&tokens[i])
#define FAKE_DEVINFO ((HDEVINFO)(void *)&dev_list_token)

static void ResetFull(const char *name, const FAKE_PRESENT_DEVICE *devs, DWORD dev_count,
    DWORD class_err, DWORD enum_err, DWORD enum_err_at, DWORD manager,
    DWORD primary_err, DWORD legacy_err, DWORD shared, DWORD root, REGSAM access)
{
    ++cases; case_name = name;
    memset(live, 0, sizeof(live)); memset(opened, 0, sizeof(opened)); memset(closed, 0, sizeof(closed));
    manager_calls = service_calls = shared_calls = root_calls = 0;
    directory_calls = 0; directory_error = 0;
    directory_paths[0] = L"X:\\ServiceState";
    directory_paths[1] = L"X:\\LegacyServiceState";
    directory_unterminated = FALSE; expected_directory_capacity = 0;
    manager_error = manager;
    service_errors[0] = primary_err;
    service_errors[1] = legacy_err;
    probed_count = 0; opened_rank = -1;
    shared_error = shared; root_error = root;
    last_error = ERROR_SUCCESS; service_access = 0; expected_key_access = access;
    fake_devices = devs; fake_device_count = dev_count;
    dev_class_error = class_err; dev_enum_error = enum_err; dev_enum_error_at = enum_err_at;
    dev_list_flags = 0;
    dev_class_calls = dev_list_open = dev_list_closed = 0;
}

static void ResetDual(const char *name, DWORD manager, DWORD primary_err, DWORD legacy_err,
    DWORD shared, DWORD root, REGSAM access)
{
    ResetFull(name, NULL, 0, 0, 0, 0xFFFFFFFFu, manager, primary_err, legacy_err, shared, root, access);
}

static void Reset(const char *name, DWORD manager, DWORD service, DWORD shared, DWORD root, REGSAM access)
{
    // Legacy-compat default (no present KMD devices -> SCM fallback): primary
    // service gets `service`; when `service` is ERROR_SERVICE_DOES_NOT_EXIST,
    // both names are absent so neither opens.
    DWORD legacy = (service == ERROR_SERVICE_DOES_NOT_EXIST) ? ERROR_SERVICE_DOES_NOT_EXIST : 0;
    ResetDual(name, manager, service, legacy, shared, root, access);
}

static void Opened(unsigned index)
{
    CHECK(!live[index]); live[index] = 1; ++opened[index];
}

static DWORD WINAPI FakeGetLastError(void) { return last_error; }

static HDEVINFO WINAPI FakeSetupDiGetClassDevsW(const GUID *cls, PCWSTR enumerator, HWND parent, DWORD flags)
{
    ++dev_class_calls;
    CHECK(cls != NULL && IsEqualGUID(cls, &GUID_DEVCLASS_DISPLAY));
    CHECK(enumerator == NULL && parent == NULL);
    CHECK(flags == DIGCF_PRESENT);
    dev_list_flags = flags;
    if (dev_class_error) { last_error = dev_class_error; return INVALID_HANDLE_VALUE; }
    ++dev_list_open;
    return FAKE_DEVINFO;
}

static BOOL WINAPI FakeSetupDiEnumDeviceInfo(HDEVINFO list, DWORD index, PSP_DEVINFO_DATA data)
{
    DWORD k, visible = 0;
    CHECK(list == FAKE_DEVINFO && dev_list_open == 1 && dev_list_closed == 0);
    CHECK(data != NULL && data->cbSize == sizeof(*data));
    if (dev_enum_error && index == dev_enum_error_at) {
        last_error = dev_enum_error;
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
    last_error = ERROR_NO_MORE_ITEMS;
    return FALSE;
}

static BOOL WINAPI FakeSetupDiGetDeviceRegistryPropertyW(HDEVINFO list, PSP_DEVINFO_DATA data,
    DWORD prop, PDWORD reg_type, PBYTE buf, DWORD buf_size, PDWORD req_size)
{
    const WCHAR *svc; size_t bytes;
    CHECK(list == FAKE_DEVINFO && data != NULL && data->DevInst < fake_device_count);
    CHECK(prop == SPDRP_SERVICE);
    svc = fake_devices[data->DevInst].service;
    if (!svc) { last_error = ERROR_INVALID_DATA; return FALSE; }
    bytes = (wcslen(svc) + 1) * sizeof(WCHAR);
    if (req_size) *req_size = (DWORD)bytes;
    if (reg_type) *reg_type = REG_SZ;
    if (bytes > buf_size) { last_error = ERROR_INSUFFICIENT_BUFFER; return FALSE; }
    memcpy(buf, svc, bytes);
    return TRUE;
}

static BOOL WINAPI FakeSetupDiDestroyDeviceInfoList(HDEVINFO list)
{
    CHECK(list == FAKE_DEVINFO && dev_list_open == 1 && dev_list_closed == 0);
    ++dev_list_closed;
    // Errors must be saved before handle cleanup, never recovered after close.
    last_error = ERROR_INVALID_HANDLE;
    return TRUE;
}

static SC_HANDLE WINAPI FakeOpenSCManagerW(LPCWSTR machine, LPCWSTR database, DWORD access)
{
    ++manager_calls; CHECK(machine == NULL && database == NULL); CHECK(access == SC_MANAGER_CONNECT);
    if (manager_error) { last_error = manager_error; return NULL; }
    Opened(MANAGER); return FAKE_SC(MANAGER);
}

static SC_HANDLE WINAPI FakeOpenServiceW(SC_HANDLE manager, LPCWSTR name, DWORD access)
{
    int rank;
    ++service_calls; CHECK(manager == FAKE_SC(MANAGER) && live[MANAGER]);
    rank = amdgpu_kmd_service_rank(name);
    CHECK(name != NULL && rank >= 0 && rank < (int)AMDGPU_KMD_SERVICE_COUNT);
    CHECK(access == REQUIRED_SERVICE_ACCESS);
    if (probed_count < sizeof(probed_ranks) / sizeof(probed_ranks[0])) {
        probed_ranks[probed_count++] = rank;
    }
    if (rank < 0 || rank >= (int)AMDGPU_KMD_SERVICE_COUNT) {
        last_error = ERROR_SERVICE_DOES_NOT_EXIST;
        return NULL;
    }
    if (service_errors[rank]) { last_error = service_errors[rank]; return NULL; }
    service_access = access; opened_rank = rank; Opened(SERVICE); return FAKE_SC(SERVICE);
}

static DWORD WINAPI FakeGetSharedServiceRegistryStateKey(SC_HANDLE service,
    SERVICE_SHARED_REGISTRY_STATE_TYPE type, DWORD access, HKEY *out)
{
    ++shared_calls; CHECK(service == FAKE_SC(SERVICE) && live[SERVICE]);
    CHECK(type == ServiceSharedRegistryPersistentState); CHECK(access == expected_key_access); CHECK(out != NULL);
    // Model the actual boundary: a handle without QUERY_CONFIG fails even if
    // the backing shared root exists. Registry error injection is independent.
    if ((service_access & REQUIRED_SERVICE_ACCESS) != REQUIRED_SERVICE_ACCESS) return ERROR_ACCESS_DENIED;
    if (shared_error) return shared_error;
    Opened(SHARED); *out = FAKE_KEY(SHARED); return ERROR_SUCCESS;
}

static LSTATUS WINAPI FakeRegOpenKeyExW(HKEY parent, LPCWSTR child, DWORD options, REGSAM access, PHKEY out)
{
    ++root_calls; CHECK(parent == FAKE_KEY(SHARED) && live[SHARED]);
    CHECK(child && !wcscmp(child, L"StateV2")); CHECK(options == 0 && access == KEY_READ); CHECK(out != NULL);
    if (root_error) return (LSTATUS)root_error;
    Opened(ROOT); *out = FAKE_KEY(ROOT); return ERROR_SUCCESS;
}

static DWORD WINAPI FakeGetSharedServiceDirectory(SC_HANDLE service, SERVICE_SHARED_DIRECTORY_TYPE type,
    WCHAR *out, DWORD capacity, DWORD *needed)
{
    const WCHAR *path; size_t length; DWORD i;
    ++directory_calls; CHECK(service == FAKE_SC(SERVICE) && live[SERVICE]);
    CHECK(opened_rank >= 0 && opened_rank < (int)AMDGPU_KMD_SERVICE_COUNT);
    CHECK(type == ServiceSharedDirectoryPersistentState);
    CHECK(capacity == expected_directory_capacity && out != NULL && needed != NULL);
    if ((service_access & REQUIRED_SERVICE_ACCESS) != REQUIRED_SERVICE_ACCESS) return ERROR_ACCESS_DENIED;
    if (directory_error) {
        // Failed calls can leave partial output; the caller must not expose it.
        out[0] = L'X'; *needed = capacity + 1; return directory_error;
    }
    if (directory_unterminated) {
        for (i = 0; i < capacity; ++i) out[i] = L'Z';
        *needed = capacity; return ERROR_SUCCESS;
    }
    path = directory_paths[opened_rank >= 0 ? opened_rank : 0];
    length = wcslen(path); CHECK(length < capacity);
    if (length >= capacity) return ERROR_INSUFFICIENT_BUFFER;
    memcpy(out, path, (length + 1) * sizeof(WCHAR));
    *needed = (DWORD)length + 1; return ERROR_SUCCESS;
}

static BOOL WINAPI FakeCloseServiceHandle(SC_HANDLE handle)
{
    unsigned index;
    if (handle == FAKE_SC(MANAGER)) index = MANAGER;
    else if (handle == FAKE_SC(SERVICE)) index = SERVICE;
    else { CHECK(0); return FALSE; }
    CHECK(live[index] == 1); live[index] = 0; ++closed[index];
    // An error must be saved before cleanup, not recovered after handle close.
    last_error = ERROR_INVALID_HANDLE; return TRUE;
}

static LSTATUS WINAPI FakeRegCloseKey(HKEY handle)
{
    unsigned index;
    if (handle == FAKE_KEY(SHARED)) index = SHARED;
    else if (handle == FAKE_KEY(ROOT)) index = ROOT;
    else { CHECK(0); return ERROR_INVALID_HANDLE; }
    CHECK(live[index] == 1); live[index] = 0; ++closed[index];
    last_error = ERROR_INVALID_HANDLE; return ERROR_SUCCESS;
}

#define GetLastError FakeGetLastError
#define SetupDiGetClassDevsW FakeSetupDiGetClassDevsW
#define SetupDiEnumDeviceInfo FakeSetupDiEnumDeviceInfo
#define SetupDiGetDeviceRegistryPropertyW FakeSetupDiGetDeviceRegistryPropertyW
#define SetupDiDestroyDeviceInfoList FakeSetupDiDestroyDeviceInfoList
#define OpenSCManagerW FakeOpenSCManagerW
#define OpenServiceW FakeOpenServiceW
#define GetSharedServiceRegistryStateKey FakeGetSharedServiceRegistryStateKey
#define RegOpenKeyExW FakeRegOpenKeyExW
#define CloseServiceHandle FakeCloseServiceHandle
#define RegCloseKey FakeRegCloseKey
#define GetSharedServiceDirectory FakeGetSharedServiceDirectory
#define API

#include "service_resolve.h"

/* ACTUAL_ORIGIN */
/* ACTUAL_SHARED_ROOT */
/* ACTUAL_LOG_DIRECTORY */

static int ExpectedPresentRank(void)
{
    DWORD k;
    int best = -1;
    if (dev_class_error || dev_enum_error) return -2;
    for (k = 0; k < fake_device_count; ++k) {
        int rank;
        if (!fake_devices[k].present) continue;
        rank = amdgpu_kmd_service_rank(fake_devices[k].service);
        if (rank >= 0 && (best < 0 || rank < best)) best = rank;
    }
    return best;
}

static unsigned ExpectedServiceCalls(void)
{
    int pr;
    if (manager_error) return 0u;
    pr = ExpectedPresentRank();
    if (pr == -2) return 0u;
    if (pr >= 0) return 1u;
    return service_errors[0] == ERROR_SERVICE_DOES_NOT_EXIST ? 2u : 1u;
}

static BOOL ServiceOpened(void)
{
    int pr;
    if (manager_error) return FALSE;
    pr = ExpectedPresentRank();
    if (pr == -2) return FALSE;
    if (pr >= 0) return service_errors[pr] == 0;
    if (!service_errors[0]) return TRUE;
    return service_errors[0] == ERROR_SERVICE_DOES_NOT_EXIST && !service_errors[1];
}

static void CheckProbes(void)
{
    int pr;
    if (manager_error) {
        CHECK(probed_count == 0);
        return;
    }
    pr = ExpectedPresentRank();
    CHECK(probed_count == ExpectedServiceCalls());
    if (pr >= 0) {
        CHECK(probed_count == 1 && probed_ranks[0] == pr);
    } else if (pr == -1) {
        CHECK(probed_ranks[0] == 0);
        if (probed_count == 2) CHECK(probed_ranks[1] == 1);
    }
}

static void CheckClosed(unsigned expected_shared_calls)
{
    unsigned i;
    for (i = 0; i < HANDLE_COUNT; ++i) {
        CHECK(live[i] == 0); CHECK(opened[i] == closed[i]); CHECK(opened[i] <= 1);
    }
    CHECK(dev_list_open == dev_list_closed);
    CHECK(dev_class_calls == (manager_error ? 0u : 1u));
    CHECK(manager_calls == 1);
    CHECK(service_calls == ExpectedServiceCalls());
    CHECK(shared_calls == expected_shared_calls);
}

static void CheckOriginFull(const char *name, const FAKE_PRESENT_DEVICE *devs, DWORD dev_count,
    DWORD class_err, DWORD enum_err, DWORD enum_err_at, DWORD manager,
    DWORD primary_err, DWORD legacy_err, DWORD shared, DWORD root,
    DWORD expected_error, UINT expected_origin, int expected_rank)
{
    UINT origin = 99; DWORD result;
    ResetFull(name, devs, dev_count, class_err, enum_err, enum_err_at,
        manager, primary_err, legacy_err, shared, root, KEY_READ);
    result = Origin(&origin);
    CHECK(result == expected_error); CHECK(origin == expected_origin);
    CHECK(opened_rank == expected_rank);
    CheckProbes();
    CHECK(root_calls == ((!ServiceOpened() || shared) ? 0u : 1u));
    CHECK(directory_calls == 0);
    CheckClosed(ServiceOpened() ? 1u : 0u);
}

static void CheckOriginDual(const char *name, DWORD manager, DWORD primary_err, DWORD legacy_err,
    DWORD shared, DWORD root, DWORD expected_error, UINT expected_origin, int expected_rank)
{
    CheckOriginFull(name, NULL, 0, 0, 0, 0xFFFFFFFFu, manager, primary_err, legacy_err,
        shared, root, expected_error, expected_origin, expected_rank);
}

static void CheckOrigin(const char *name, DWORD manager, DWORD service, DWORD shared, DWORD root,
    DWORD expected_error, UINT expected_origin)
{
    int expected_rank = (!manager && !service) ? 0 : -1;
    DWORD legacy = (service == ERROR_SERVICE_DOES_NOT_EXIST) ? ERROR_SERVICE_DOES_NOT_EXIST : 0;
    CheckOriginDual(name, manager, service, legacy, shared, root, expected_error, expected_origin, expected_rank);
}

static void CheckSharedFull(const char *name, const FAKE_PRESENT_DEVICE *devs, DWORD dev_count,
    DWORD class_err, DWORD enum_err, DWORD enum_err_at, DWORD manager,
    DWORD primary_err, DWORD legacy_err, DWORD shared, REGSAM access,
    DWORD expected_error, int expected_rank)
{
    HKEY key = NULL; DWORD result;
    ResetFull(name, devs, dev_count, class_err, enum_err, enum_err_at,
        manager, primary_err, legacy_err, shared, 0, access);
    result = SharedRoot(access, &key);
    CHECK(result == expected_error); CHECK(root_calls == 0);
    CHECK(opened_rank == expected_rank);
    CheckProbes();
    if (!expected_error) {
        CHECK(key == FAKE_KEY(SHARED) && live[SHARED] == 1);
        CHECK(closed[SHARED] == 0); // Ownership of the returned key belongs to the caller.
        if (key == FAKE_KEY(SHARED) && live[SHARED]) (void)FakeRegCloseKey(key);
    } else CHECK(key == NULL);
    CHECK(directory_calls == 0);
    CheckClosed(ServiceOpened() ? 1u : 0u);
}

static void CheckSharedDual(const char *name, DWORD manager, DWORD primary_err, DWORD legacy_err,
    DWORD shared, REGSAM access, DWORD expected_error, int expected_rank)
{
    CheckSharedFull(name, NULL, 0, 0, 0, 0xFFFFFFFFu, manager, primary_err, legacy_err,
        shared, access, expected_error, expected_rank);
}

static void CheckShared(const char *name, DWORD manager, DWORD service, DWORD shared,
    REGSAM access, DWORD expected_error)
{
    int expected_rank = (!manager && !service) ? 0 : -1;
    DWORD legacy = (service == ERROR_SERVICE_DOES_NOT_EXIST) ? ERROR_SERVICE_DOES_NOT_EXIST : 0;
    CheckSharedDual(name, manager, service, legacy, shared, access, expected_error, expected_rank);
}

static void CheckDirectoryFull(const char *name, const FAKE_PRESENT_DEVICE *devs, DWORD dev_count,
    DWORD class_err, DWORD enum_err, DWORD enum_err_at, DWORD manager,
    DWORD primary_err, DWORD legacy_err, DWORD directory,
    const WCHAR *primary_path, const WCHAR *legacy_path, BOOL unterminated,
    DWORD capacity, DWORD expected_error, const WCHAR *expected_path, int expected_rank)
{
    WCHAR storage[66], *out = storage + 1; DWORD result, i;
    ResetFull(name, devs, dev_count, class_err, enum_err, enum_err_at,
        manager, primary_err, legacy_err, 0, 0, 0);
    directory_error = directory;
    directory_paths[0] = primary_path;
    directory_paths[1] = legacy_path;
    directory_unterminated = unterminated;
    expected_directory_capacity = capacity - 5;
    for (i = 0; i < sizeof(storage) / sizeof(storage[0]); ++i) storage[i] = 0x5a5a;
    result = AmdgpuClientLogDirectory(out, capacity);
    CHECK(result == expected_error); CHECK(root_calls == 0);
    CHECK(opened_rank == expected_rank);
    CheckProbes();
    CHECK(directory_calls == (ServiceOpened() ? 1u : 0u));
    CHECK(storage[0] == 0x5a5a);
    for (i = capacity + 1; i < sizeof(storage) / sizeof(storage[0]); ++i) CHECK(storage[i] == 0x5a5a);
    if (expected_error) CHECK(out[0] == 0);
    else { CHECK(expected_path != NULL); CHECK(!wcscmp(out, expected_path)); CHECK(wcslen(out) < capacity); }
    CheckClosed(0);
}

static void CheckDirectoryDual(const char *name, DWORD manager, DWORD primary_err, DWORD legacy_err,
    DWORD directory, const WCHAR *primary_path, const WCHAR *legacy_path, BOOL unterminated,
    DWORD capacity, DWORD expected_error, const WCHAR *expected_path, int expected_rank)
{
    CheckDirectoryFull(name, NULL, 0, 0, 0, 0xFFFFFFFFu, manager, primary_err, legacy_err,
        directory, primary_path, legacy_path, unterminated, capacity, expected_error, expected_path, expected_rank);
}

static void CheckDirectory(const char *name, DWORD manager, DWORD service, DWORD directory,
    const WCHAR *path, BOOL unterminated, DWORD capacity, DWORD expected_error, const WCHAR *expected_path)
{
    int expected_rank = (!manager && !service) ? 0 : -1;
    DWORD legacy = (service == ERROR_SERVICE_DOES_NOT_EXIST) ? ERROR_SERVICE_DOES_NOT_EXIST : 0;
    CheckDirectoryDual(name, manager, service, legacy, directory, path, path, unterminated,
        capacity, expected_error, expected_path, expected_rank);
}

static void CheckPresentDeviceResolution(void)
{
    static const FAKE_PRESENT_DEVICE present_legacy[] = {
        { L"bc250kmd", TRUE }
    };
    static const FAKE_PRESENT_DEVICE present_primary[] = {
        { L"nagyu", TRUE }
    };
    static const FAKE_PRESENT_DEVICE phantom_primary_first[] = {
        { L"nagyu", FALSE },
        { L"bc250kmd", TRUE }
    };
    static const FAKE_PRESENT_DEVICE present_legacy_first[] = {
        { L"bc250kmd", TRUE },
        { L"nagyu", FALSE }
    };
    static const FAKE_PRESENT_DEVICE phantom_and_foreign[] = {
        { L"BasicDisplay", TRUE },
        { L"amdkmdag", TRUE },
        { L"nagyu", FALSE },
        { L"bc250kmd", FALSE }
    };
    static const FAKE_PRESENT_DEVICE both_present_legacy_first[] = {
        { L"BC250KMD", TRUE },
        { L"NAGYU", TRUE }
    };
    static const FAKE_PRESENT_DEVICE both_present_primary_first[] = {
        { L"nagyu", TRUE },
        { L"bc250kmd", TRUE }
    };

    // (a) Both services exist in SCM, present GPU runs bc250kmd -> all 3 SCM callers
    //     must open bc250kmd directly (service_calls == 1), never split-brain to nagyu.
    CheckOriginFull("case-a origin both in scm present bc250kmd", present_legacy, 1, 0, 0, 0xFFFFFFFFu,
        0, 0, 0, 0, 0, ERROR_SUCCESS, AMDGPU_TRANSFER_CURRENT, 1);
    CheckSharedFull("case-a shared both in scm present bc250kmd", present_legacy, 1, 0, 0, 0xFFFFFFFFu,
        0, 0, 0, 0, KEY_READ, ERROR_SUCCESS, 1);
    CheckDirectoryFull("case-a directory both in scm present bc250kmd", present_legacy, 1, 0, 0, 0xFFFFFFFFu,
        0, 0, 0, 0, L"X:\\NagyuState", L"X:\\LegacyState", FALSE, 64, ERROR_SUCCESS, L"X:\\LegacyState\\Logs", 1);

    // (b) Non-present/phantom nagyu + present bc250kmd in both orders -> DIGCF_PRESENT
    //     ignores phantom nagyu and all 3 SCM callers open bc250kmd.
    CheckOriginFull("case-b origin phantom nagyu first", phantom_primary_first, 2, 0, 0, 0xFFFFFFFFu,
        0, 0, 0, 0, 0, ERROR_SUCCESS, AMDGPU_TRANSFER_CURRENT, 1);
    CheckSharedFull("case-b shared phantom nagyu first", phantom_primary_first, 2, 0, 0, 0xFFFFFFFFu,
        0, 0, 0, 0, KEY_READ, ERROR_SUCCESS, 1);
    CheckDirectoryFull("case-b directory phantom nagyu first", phantom_primary_first, 2, 0, 0, 0xFFFFFFFFu,
        0, 0, 0, 0, L"X:\\NagyuState", L"X:\\LegacyState", FALSE, 64, ERROR_SUCCESS, L"X:\\LegacyState\\Logs", 1);

    CheckOriginFull("case-b origin present bc250kmd first", present_legacy_first, 2, 0, 0, 0xFFFFFFFFu,
        0, 0, 0, 0, 0, ERROR_SUCCESS, AMDGPU_TRANSFER_CURRENT, 1);
    CheckSharedFull("case-b shared present bc250kmd first", present_legacy_first, 2, 0, 0, 0xFFFFFFFFu,
        0, 0, 0, 0, KEY_READ, ERROR_SUCCESS, 1);
    CheckDirectoryFull("case-b directory present bc250kmd first", present_legacy_first, 2, 0, 0, 0xFFFFFFFFu,
        0, 0, 0, 0, L"X:\\NagyuState", L"X:\\LegacyState", FALSE, 64, ERROR_SUCCESS, L"X:\\LegacyState\\Logs", 1);

    // (c) Zero present KMD devices (only phantom KMD + foreign/BasicDisplay) + both
    //     in SCM -> falls back to SCM probing and selects nagyu (rank 0).
    CheckOriginFull("case-c origin no present kmd fallback nagyu", phantom_and_foreign, 4, 0, 0, 0xFFFFFFFFu,
        0, 0, 0, 0, 0, ERROR_SUCCESS, AMDGPU_TRANSFER_CURRENT, 0);
    CheckSharedFull("case-c shared no present kmd fallback nagyu", phantom_and_foreign, 4, 0, 0, 0xFFFFFFFFu,
        0, 0, 0, 0, KEY_READ, ERROR_SUCCESS, 0);
    CheckDirectoryFull("case-c directory no present kmd fallback nagyu", phantom_and_foreign, 4, 0, 0, 0xFFFFFFFFu,
        0, 0, 0, 0, L"X:\\NagyuState", L"X:\\LegacyState", FALSE, 64, ERROR_SUCCESS, L"X:\\NagyuState\\Logs", 0);
    CheckSharedFull("case-c shared no present kmd fallback bc250kmd", phantom_and_foreign, 4, 0, 0, 0xFFFFFFFFu,
        0, ERROR_SERVICE_DOES_NOT_EXIST, 0, 0, KEY_READ, ERROR_SUCCESS, 1);

    // Safety: present bc250kmd whose SCM open fails (absence or access denied) while
    // nagyu exists in SCM MUST propagate directly without falling through to nagyu.
    CheckOriginFull("present bc250kmd absent no fallback", present_legacy, 1, 0, 0, 0xFFFFFFFFu,
        0, 0, ERROR_SERVICE_DOES_NOT_EXIST, 0, 0, ERROR_SUCCESS, AMDGPU_TRANSFER_FRESH, -1);
    CheckSharedFull("present bc250kmd absent no fallback", present_legacy, 1, 0, 0, 0xFFFFFFFFu,
        0, 0, ERROR_SERVICE_DOES_NOT_EXIST, 0, KEY_READ, ERROR_SERVICE_DOES_NOT_EXIST, -1);
    CheckDirectoryFull("present bc250kmd absent no fallback", present_legacy, 1, 0, 0, 0xFFFFFFFFu,
        0, 0, ERROR_SERVICE_DOES_NOT_EXIST, 0, L"X:\\NagyuState", L"X:\\LegacyState", FALSE, 64,
        ERROR_SERVICE_DOES_NOT_EXIST, NULL, -1);

    CheckOriginFull("present bc250kmd access denied no fallback", present_legacy, 1, 0, 0, 0xFFFFFFFFu,
        0, 0, ERROR_ACCESS_DENIED, 0, 0, ERROR_ACCESS_DENIED, 0, -1);
    CheckSharedFull("present bc250kmd access denied no fallback", present_legacy, 1, 0, 0, 0xFFFFFFFFu,
        0, 0, ERROR_ACCESS_DENIED, 0, KEY_READ, ERROR_ACCESS_DENIED, -1);
    CheckDirectoryFull("present bc250kmd access denied no fallback", present_legacy, 1, 0, 0, 0xFFFFFFFFu,
        0, 0, ERROR_ACCESS_DENIED, 0, L"X:\\NagyuState", L"X:\\LegacyState", FALSE, 64,
        ERROR_ACCESS_DENIED, NULL, -1);

    CheckSharedFull("present nagyu absent no fallback to bc250kmd", present_primary, 1, 0, 0, 0xFFFFFFFFu,
        0, ERROR_SERVICE_DOES_NOT_EXIST, 0, 0, KEY_READ, ERROR_SERVICE_DOES_NOT_EXIST, -1);
    CheckSharedFull("present nagyu access denied no fallback", present_primary, 1, 0, 0, 0xFFFFFFFFu,
        0, ERROR_ACCESS_DENIED, 0, 0, KEY_READ, ERROR_ACCESS_DENIED, -1);

    // Safety: SetupAPI failure fails closed with zero OpenServiceW calls.
    CheckOriginFull("setupapi class error fails closed", present_legacy, 1, ERROR_ACCESS_DENIED, 0, 0xFFFFFFFFu,
        0, 0, 0, 0, 0, ERROR_ACCESS_DENIED, 0, -1);
    CheckSharedFull("setupapi class error fails closed", present_legacy, 1, ERROR_NOT_ENOUGH_MEMORY, 0, 0xFFFFFFFFu,
        0, 0, 0, 0, KEY_READ, ERROR_NOT_ENOUGH_MEMORY, -1);
    CheckDirectoryFull("setupapi class error fails closed", present_legacy, 1, ERROR_ACCESS_DENIED, 0, 0xFFFFFFFFu,
        0, 0, 0, 0, L"X:\\NagyuState", L"X:\\LegacyState", FALSE, 64, ERROR_ACCESS_DENIED, NULL, -1);

    CheckOriginFull("setupapi enum error fails closed", present_legacy, 1, 0, ERROR_INVALID_DATA, 1,
        0, 0, 0, 0, 0, ERROR_INVALID_DATA, 0, -1);
    CheckSharedFull("setupapi enum error fails closed", present_legacy, 1, 0, ERROR_INVALID_DATA, 1,
        0, 0, 0, 0, KEY_READ, ERROR_INVALID_DATA, -1);
    CheckDirectoryFull("setupapi enum error fails closed", present_legacy, 1, 0, ERROR_INVALID_DATA, 1,
        0, 0, 0, 0, L"X:\\NagyuState", L"X:\\LegacyState", FALSE, 64, ERROR_INVALID_DATA, NULL, -1);

    // Both present simultaneously in both enumeration orders -> nagyu wins across all 3 callers.
    CheckOriginFull("both present legacy first nagyu wins", both_present_legacy_first, 2, 0, 0, 0xFFFFFFFFu,
        0, 0, 0, 0, 0, ERROR_SUCCESS, AMDGPU_TRANSFER_CURRENT, 0);
    CheckSharedFull("both present legacy first nagyu wins", both_present_legacy_first, 2, 0, 0, 0xFFFFFFFFu,
        0, 0, 0, 0, KEY_READ, ERROR_SUCCESS, 0);
    CheckDirectoryFull("both present legacy first nagyu wins", both_present_legacy_first, 2, 0, 0, 0xFFFFFFFFu,
        0, 0, 0, 0, L"X:\\NagyuState", L"X:\\LegacyState", FALSE, 64, ERROR_SUCCESS, L"X:\\NagyuState\\Logs", 0);

    CheckOriginFull("both present primary first nagyu wins", both_present_primary_first, 2, 0, 0, 0xFFFFFFFFu,
        0, 0, 0, 0, 0, ERROR_SUCCESS, AMDGPU_TRANSFER_CURRENT, 0);
    CheckSharedFull("both present primary first nagyu wins", both_present_primary_first, 2, 0, 0, 0xFFFFFFFFu,
        0, 0, 0, 0, KEY_READ, ERROR_SUCCESS, 0);
    CheckDirectoryFull("both present primary first nagyu wins", both_present_primary_first, 2, 0, 0, 0xFFFFFFFFu,
        0, 0, 0, 0, L"X:\\NagyuState", L"X:\\LegacyState", FALSE, 64, ERROR_SUCCESS, L"X:\\NagyuState\\Logs", 0);
}

int main(void)
{
    static const DWORD errors[] = { ERROR_ACCESS_DENIED, ERROR_PRIVILEGE_NOT_HELD,
        ERROR_NOT_ENOUGH_MEMORY, ERROR_INVALID_DATA };
    static const REGSAM access[] = { KEY_READ, KEY_WRITE, KEY_READ | KEY_WRITE,
        KEY_READ | KEY_WRITE | DELETE, KEY_QUERY_VALUE, KEY_READ | KEY_WOW64_32KEY };
    unsigned i;
    WCHAR longest[59], longest_expected[64], invalid[8];
    CheckOrigin("fresh service missing", 0, ERROR_SERVICE_DOES_NOT_EXIST, 0, 0, 0, AMDGPU_TRANSFER_FRESH);
    CheckOrigin("legacy shared root absent", 0, 0, ERROR_FILE_NOT_FOUND, 0, 0, AMDGPU_TRANSFER_LEGACY);
    CheckOrigin("legacy shared path absent", 0, 0, ERROR_PATH_NOT_FOUND, 0, 0, AMDGPU_TRANSFER_LEGACY);
    CheckOrigin("legacy StateV2 absent", 0, 0, 0, ERROR_FILE_NOT_FOUND, 0, AMDGPU_TRANSFER_LEGACY);
    CheckOrigin("current StateV2 present", 0, 0, 0, 0, 0, AMDGPU_TRANSFER_CURRENT);
    // Only absence recognized at the specific boundary classifies an origin.
    CheckOrigin("manager absence remains error", ERROR_FILE_NOT_FOUND, 0, 0, 0, ERROR_FILE_NOT_FOUND, 0);
    CheckOrigin("service other absence remains error", 0, ERROR_FILE_NOT_FOUND, 0, 0, ERROR_FILE_NOT_FOUND, 0);
    CheckOrigin("StateV2 path error preserved", 0, 0, 0, ERROR_PATH_NOT_FOUND, ERROR_PATH_NOT_FOUND, 0);

    // SCM fallback dual service-name resolution (no present KMD devices):
    CheckOriginDual("origin nagyu only", 0, 0, ERROR_SERVICE_DOES_NOT_EXIST, 0, 0, 0, AMDGPU_TRANSFER_CURRENT, 0);
    CheckOriginDual("origin bc250kmd only", 0, ERROR_SERVICE_DOES_NOT_EXIST, 0, 0, 0, 0, AMDGPU_TRANSFER_CURRENT, 1);
    CheckOriginDual("origin both nagyu wins", 0, 0, 0, 0, 0, 0, AMDGPU_TRANSFER_CURRENT, 0);
    CheckOriginDual("origin neither", 0, ERROR_SERVICE_DOES_NOT_EXIST, ERROR_SERVICE_DOES_NOT_EXIST,
        0, 0, 0, AMDGPU_TRANSFER_FRESH, -1);
    CheckSharedDual("shared nagyu only", 0, 0, ERROR_SERVICE_DOES_NOT_EXIST, 0, KEY_READ, ERROR_SUCCESS, 0);
    CheckSharedDual("shared bc250kmd only", 0, ERROR_SERVICE_DOES_NOT_EXIST, 0, 0, KEY_READ, ERROR_SUCCESS, 1);
    CheckSharedDual("shared both nagyu wins", 0, 0, 0, 0, KEY_READ, ERROR_SUCCESS, 0);
    CheckSharedDual("shared neither", 0, ERROR_SERVICE_DOES_NOT_EXIST, ERROR_SERVICE_DOES_NOT_EXIST,
        0, KEY_READ, ERROR_SERVICE_DOES_NOT_EXIST, -1);
    CheckDirectoryDual("directory nagyu only", 0, 0, ERROR_SERVICE_DOES_NOT_EXIST, 0,
        L"X:\\NagyuState", L"X:\\LegacyState", FALSE, 64, ERROR_SUCCESS, L"X:\\NagyuState\\Logs", 0);
    CheckDirectoryDual("directory bc250kmd only", 0, ERROR_SERVICE_DOES_NOT_EXIST, 0, 0,
        L"X:\\NagyuState", L"X:\\LegacyState", FALSE, 64, ERROR_SUCCESS, L"X:\\LegacyState\\Logs", 1);
    CheckDirectoryDual("directory both nagyu wins", 0, 0, 0, 0,
        L"X:\\NagyuState", L"X:\\LegacyState", FALSE, 64, ERROR_SUCCESS, L"X:\\NagyuState\\Logs", 0);
    CheckDirectoryDual("directory neither", 0, ERROR_SERVICE_DOES_NOT_EXIST, ERROR_SERVICE_DOES_NOT_EXIST, 0,
        L"X:\\NagyuState", L"X:\\LegacyState", FALSE, 64, ERROR_SERVICE_DOES_NOT_EXIST, NULL, -1);

    CheckPresentDeviceResolution();

    for (i = 0; i < sizeof(errors) / sizeof(errors[0]); ++i) {
        CheckOrigin("origin manager error", errors[i], 0, 0, 0, errors[i], 0);
        CheckOrigin("origin service error", 0, errors[i], 0, 0, errors[i], 0);
        CheckOriginDual("origin legacy service error", 0, ERROR_SERVICE_DOES_NOT_EXIST, errors[i], 0, 0, errors[i], 0, -1);
        CheckOrigin("origin shared error", 0, 0, errors[i], 0, errors[i], 0);
        CheckOrigin("origin StateV2 error", 0, 0, 0, errors[i], errors[i], 0);
        CheckShared("shared manager error", errors[i], 0, 0, KEY_READ, errors[i]);
        CheckShared("shared service error", 0, errors[i], 0, KEY_READ | KEY_WRITE, errors[i]);
        CheckSharedDual("shared legacy service error", 0, ERROR_SERVICE_DOES_NOT_EXIST, errors[i], 0, KEY_READ, errors[i], -1);
        CheckShared("shared registry error", 0, 0, errors[i], KEY_READ | KEY_WRITE | DELETE, errors[i]);
    }
    CheckShared("shared service absent", 0, ERROR_SERVICE_DOES_NOT_EXIST, 0, KEY_READ, ERROR_SERVICE_DOES_NOT_EXIST);
    CheckShared("shared root absent", 0, 0, ERROR_FILE_NOT_FOUND, KEY_READ, ERROR_FILE_NOT_FOUND);
    CheckShared("shared path absent", 0, 0, ERROR_PATH_NOT_FOUND, KEY_READ | KEY_WRITE, ERROR_PATH_NOT_FOUND);
    for (i = 0; i < sizeof(access) / sizeof(access[0]); ++i) {
        CheckShared("shared exact access and ownership", 0, 0, 0, access[i], ERROR_SUCCESS);
        CheckSharedDual("shared legacy exact access and ownership", 0, ERROR_SERVICE_DOES_NOT_EXIST, 0,
            0, access[i], ERROR_SUCCESS, 1);
    }
    CheckDirectory("directory suffix", 0, 0, 0, L"X:\\ServiceState", FALSE, 64, 0, L"X:\\ServiceState\\Logs");
    CheckDirectory("directory existing separator", 0, 0, 0, L"X:\\ServiceState\\", FALSE, 64, 0, L"X:\\ServiceState\\Logs");
    CheckDirectory("directory minimum capacity", 0, 0, 0, L"X", FALSE, 7, 0, L"X\\Logs");
    for (i = 0; i < 58; ++i) longest[i] = L'Q';
    longest[58] = 0; memcpy(longest_expected, longest, 58 * sizeof(WCHAR));
    memcpy(longest_expected + 58, L"\\Logs", 6 * sizeof(WCHAR));
    CheckDirectory("directory exact final capacity", 0, 0, 0, longest, FALSE, 64, 0, longest_expected);
    CheckDirectory("directory empty result", 0, 0, 0, L"", FALSE, 64, ERROR_INVALID_DATA, NULL);
    CheckDirectory("directory missing terminator", 0, 0, 0, L"", TRUE, 64, ERROR_INVALID_DATA, NULL);
    for (i = 0; i < sizeof(errors) / sizeof(errors[0]); ++i) {
        CheckDirectory("directory manager error", errors[i], 0, 0, L"", FALSE, 64, errors[i], NULL);
        CheckDirectory("directory service error", 0, errors[i], 0, L"", FALSE, 64, errors[i], NULL);
        CheckDirectoryDual("directory legacy service error", 0, ERROR_SERVICE_DOES_NOT_EXIST, errors[i],
            0, L"", L"", FALSE, 64, errors[i], NULL, -1);
        CheckDirectory("directory API error", 0, 0, errors[i], L"", FALSE, 64, errors[i], NULL);
    }
    CheckDirectory("directory service absent", 0, ERROR_SERVICE_DOES_NOT_EXIST, 0, L"", FALSE, 64, ERROR_SERVICE_DOES_NOT_EXIST, NULL);
    CheckDirectory("directory absent", 0, 0, ERROR_PATH_NOT_FOUND, L"", FALSE, 64, ERROR_PATH_NOT_FOUND, NULL);
    CheckDirectory("directory buffer too small", 0, 0, ERROR_INSUFFICIENT_BUFFER, L"", FALSE, 7, ERROR_INSUFFICIENT_BUFFER, NULL);
    CheckDirectory("directory more data", 0, 0, ERROR_MORE_DATA, L"", FALSE, 64, ERROR_MORE_DATA, NULL);
    Reset("directory invalid arguments", 0, 0, 0, 0, 0);
    for (i = 0; i < 8; ++i) invalid[i] = 0x5a5a;
    CHECK(AmdgpuClientLogDirectory(NULL, 64) == ERROR_INVALID_PARAMETER);
    CHECK(AmdgpuClientLogDirectory(invalid, 0) == ERROR_INVALID_PARAMETER);
    CHECK(AmdgpuClientLogDirectory(invalid, 6) == ERROR_INVALID_PARAMETER);
    for (i = 0; i < 8; ++i) CHECK(invalid[i] == 0x5a5a);
    CHECK(manager_calls == 0 && service_calls == 0 && shared_calls == 0 && directory_calls == 0 && root_calls == 0);
    CHECK(dev_class_calls == 0 && dev_list_open == 0 && dev_list_closed == 0);
    for (i = 0; i < HANDLE_COUNT; ++i) CHECK(opened[i] == 0 && closed[i] == 0);
    printf("service root: %u cases, %u checks, %u failures; fake APIs only\n", cases, checks, failures);
    return failures ? 1 : 0;
}
