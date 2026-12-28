/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Host test of the dispatch of the raw diagnostic verbs (BD-167, review r1 R4). Every verb from `read` to `fbdump`
// runs with each argument shape that its handler accepts. In a lab build (AMDGPU_WDDM_LAB_FLAVOUR) each command line
// reaches its handler: the tool opens the one adapter and sends the escape command of that handler. In a release
// build the same command line, in any letter case, is an unknown command: exit 2, and no adapter list, no adapter
// open and no escape.
//
// bc250kmd_cli.c is compiled into this file as log_test.c does it: SetupAPI and the D3DKMT calls renamed to the fakes
// below, printf and fprintf to buffers. The fake adapter is the BC-250 of log_test.c. The fake escape records the head
// of the request (Magic, Command) and fails with STATUS_NOT_SUPPORTED, so every handler stops at its first escape and
// nothing that a reply starts (more reads, a BMP file) runs. No real adapter is opened and no escape reaches a driver:
// these command lines never run against the PC that builds. `info` is the control in both flavours: a release verb
// that sends its escape through the same fakes, so that "no escape" in a release build is not a fake that sees
// nothing. test-verbs.ps1 builds and runs this file in the flavour of the build that calls it, and
// test_lab_verbs.py holds the verbs below to the CLI's own dispatch and to test-flavour.ps1.
//
//   pwsh tools\win\bc250kmd_cli\test-verbs.ps1 -Kits P:\BC-250\toolchain\nuget -Out <dir> [-Arch x86] [-Lab]

#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <wchar.h>

static char g_out[1 << 16], g_err[1 << 16];     // what the tool printed to stdout and to stderr in the current case
static size_t g_outLen, g_errLen;

static int Append(char *buffer, size_t size, size_t *length, const char *format, va_list args)
{
    int n = vsnprintf(buffer + *length, size - *length, format, args);

    if (n > 0 && *length + (size_t)n < size) *length += (size_t)n;
    return n;
}

static int TestPrintf(const char *format, ...)
{
    va_list args;
    int n;

    va_start(args, format);
    n = Append(g_out, sizeof(g_out), &g_outLen, format, args);
    va_end(args);
    return n;
}

static int TestFprintf(FILE *stream, const char *format, ...)
{
    va_list args;
    int n;

    va_start(args, format);
    if (stream == stderr) n = Append(g_err, sizeof(g_err), &g_errLen, format, args);
    else n = Append(g_out, sizeof(g_out), &g_outLen, format, args);
    va_end(args);
    return n;
}

#define _SETUPAPI_                  // the fakes are defined here, not imported
#define SetupDiGetClassDevsW FakeSetupDiGetClassDevsW
#define SetupDiEnumDeviceInterfaces FakeSetupDiEnumDeviceInterfaces
#define SetupDiGetDeviceInterfaceDetailW FakeSetupDiGetDeviceInterfaceDetailW
#define SetupDiGetDeviceRegistryPropertyW FakeSetupDiGetDeviceRegistryPropertyW
#define SetupDiDestroyDeviceInfoList FakeSetupDiDestroyDeviceInfoList
#include "test/adapter_fake.h"
#define D3DKMTOpenAdapterFromDeviceName FakeD3DKMTOpenAdapterFromDeviceName
#define D3DKMTEscape FakeD3DKMTEscape
#define D3DKMTCloseAdapter FakeD3DKMTCloseAdapter
#define wmain CliMain
#define printf TestPrintf
#define fprintf TestFprintf
#include "bc250kmd_cli.c"
#undef printf
#undef fprintf

#ifndef STATUS_SUCCESS
#define STATUS_SUCCESS ((NTSTATUS)0x00000000L)    // ntstatus.h, which a user-mode build does not include
#endif
#ifndef STATUS_NOT_SUPPORTED
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BBL)
#endif

// ---- the fake adapter: what the tool asked for ------------------------------------------------------------------

enum HealthReply {
    HealthIdle, HealthOk, HealthTransport, HealthUnknown, HealthRefused,
    HealthNotReady, HealthBadAbi, HealthStale, HealthLegacy, HealthCached, HealthLostOnRetry
};
static unsigned fakeTarget, fakeNoService, publicCount = 1, fakeServiceType = REG_SZ;
static const WCHAR *fakePciId = L"PCI\\VEN_1002&DEV_13FE";
static struct {
    unsigned long Lists, Opens, Closes, Escapes;
    unsigned long Magic, Command;   // the head of the first escape
    enum HealthReply Health;
    D3DKMT_HANDLE Live;
} g_seen;

HDEVINFO WINAPI FakeSetupDiGetClassDevsW(const GUID *ClassGuid, PCWSTR Enumerator, HWND hwndParent, DWORD Flags)
{
    (void)ClassGuid; (void)Enumerator; (void)hwndParent; (void)Flags;
    g_seen.Lists++;
    return (HDEVINFO)(ULONG_PTR)0x1234;
}

BOOL WINAPI FakeSetupDiEnumDeviceInterfaces(HDEVINFO DeviceInfoSet, PSP_DEVINFO_DATA DeviceInfoData,
                                            const GUID *InterfaceClassGuid, DWORD MemberIndex,
                                            PSP_DEVICE_INTERFACE_DATA DeviceInterfaceData)
{
    (void)DeviceInfoSet; (void)DeviceInfoData; (void)InterfaceClassGuid; (void)DeviceInterfaceData;
    if (MemberIndex < publicCount) return TRUE;
    SetLastError(ERROR_NO_MORE_ITEMS);
    return FALSE;
}

BOOL WINAPI FakeSetupDiGetDeviceInterfaceDetailW(HDEVINFO DeviceInfoSet, PSP_DEVICE_INTERFACE_DATA DeviceInterfaceData,
                                                 PSP_DEVICE_INTERFACE_DETAIL_DATA_W DeviceInterfaceDetailData,
                                                 DWORD DeviceInterfaceDetailDataSize, PDWORD RequiredSize,
                                                 PSP_DEVINFO_DATA DeviceInfoData)
{
    (void)DeviceInfoSet; (void)DeviceInterfaceData; (void)DeviceInfoData;
    if (RequiredSize) *RequiredSize = 0;
    wcscpy_s(DeviceInterfaceDetailData->DevicePath,
             (DeviceInterfaceDetailDataSize - FIELD_OFFSET(SP_DEVICE_INTERFACE_DETAIL_DATA_W, DevicePath)) / sizeof(WCHAR),
             L"fake-interface");
    return TRUE;
}

BOOL WINAPI FakeSetupDiGetDeviceRegistryPropertyW(HDEVINFO DeviceInfoSet, PSP_DEVINFO_DATA DeviceInfoData,
                                                  DWORD Property, PDWORD PropertyRegDataType, PBYTE PropertyBuffer,
                                                  DWORD PropertyBufferSize, PDWORD RequiredSize)
{
    const WCHAR *value = (Property == SPDRP_HARDWAREID) ? fakePciId : L"fake BC-250";
    if (Property == SPDRP_SERVICE) {
        if (fakeNoService) {
            SetLastError(ERROR_INVALID_DATA);
            return FALSE;
        }
        value = (fakeOther & (1u << fakeIndex)) ? L"other" : L"bc250kmd";
        if (PropertyRegDataType) *PropertyRegDataType = fakeServiceType;
        if (RequiredSize) *RequiredSize = (DWORD)((wcslen(value) + 1u) * sizeof(WCHAR));
    }

    (void)DeviceInfoSet; (void)DeviceInfoData; (void)PropertyRegDataType; (void)RequiredSize;
    wcscpy_s((WCHAR *)PropertyBuffer, PropertyBufferSize / sizeof(WCHAR), value);
    return TRUE;
}

BOOL WINAPI FakeSetupDiDestroyDeviceInfoList(HDEVINFO DeviceInfoSet)
{
    (void)DeviceInfoSet;
    return TRUE;
}

NTSTATUS APIENTRY FakeD3DKMTOpenAdapterFromDeviceName(D3DKMT_OPENADAPTERFROMDEVICENAME *open)
{
    open->AdapterLuid.LowPart = fakeOpened + 1u + fakeIdOffset;
    open->AdapterLuid.HighPart = 5;
    open->hAdapter = 0x40000040 + fakeOpened;
    if (g_seen.Health != HealthIdle) {
        // Distinguish two opens of the same card during one CONFIRM.
        static D3DKMT_HANDLE next;
        open->hAdapter = g_seen.Live = ++next;
    }
    g_seen.Opens++;
    return STATUS_SUCCESS;
}

static void Check(int ok, const char *what, const WCHAR *const *args);

static NTSTATUS HealthEscape(const D3DKMT_ESCAPE *escape)
{
    BC250_ESCAPE_START_HEALTH *d = (BC250_ESCAPE_START_HEALTH *)escape->pPrivateDriverData;
    BC250_ESCAPE_START_HEALTH request = { 0 };
    D3DDDI_ESCAPEFLAGS flags = { 0 };
    const enum HealthReply reply = g_seen.Health;
    const int legacy = reply == HealthLegacy || reply == HealthLostOnRetry;

    Check(g_seen.Live && escape->hAdapter == g_seen.Live && g_seen.Live == g_ActionHandle &&
          g_ActionDepth == 1 && g_seen.Opens == 1 && !g_seen.Closes, "CONFIRM borrows one live handle", NULL);
    if (!d || escape->PrivateDriverDataSize != sizeof(*d)) return STATUS_NOT_SUPPORTED;
    request.Magic = BC250_ESCAPE_MAGIC;
    request.Command = BC250_ESCAPE_RUN_START_HEALTH;
    request.Status = BC250_ESCAPE_STATUS_UNKNOWN_COMMAND;
    request.AbiVersion = BC250_START_HEALTH_ABI;
    request.Op = BC250_START_HEALTH_CONFIRM;
    request.ExpectedGeneration = 0x100000007ULL;
    request.ExpectedEpoch = 0x200000009ULL;
    Check(!memcmp(d, &request, sizeof(*d)), "CONFIRM original request on every send", NULL);
    if ((legacy && g_seen.Escapes == 2) || reply == HealthCached) flags.HardwareAccess = 1;
    else flags.NoAdapterSynchronization = 1;
    Check(escape->Type == D3DKMT_ESCAPE_DRIVERPRIVATE && escape->Flags.Value == flags.Value,
          "CONFIRM exact flag word", NULL);
    if (legacy && g_seen.Escapes == 1) {
        memset(d, 0, sizeof(*d));
        d->Version = 0x000700D4;
        d->Status = BC250_ESCAPE_STATUS_REFUSED;
        d->NtStatus = 0xC000000D;
        return STATUS_SUCCESS;
    }
    if (reply == HealthTransport || reply == HealthLostOnRetry) return (NTSTATUS)0xC000009D;
    if (reply == HealthUnknown) return STATUS_SUCCESS;
    d->Status = BC250_ESCAPE_STATUS_DONE;
    d->Generation = d->ExpectedGeneration;
    d->Epoch = d->ExpectedEpoch;
    d->Flags = BC250_START_HEALTH_REQUIRED | BC250_START_HEALTH_CONFIRMED;
    if (reply == HealthBadAbi) ++d->AbiVersion;
    if (reply == HealthStale) ++d->Epoch;
    if (reply == HealthRefused || reply == HealthNotReady) {
        d->Status = BC250_ESCAPE_STATUS_REFUSED;
        if (reply == HealthRefused) d->NtStatus = 0xC0000185;
    }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY FakeD3DKMTCloseAdapter(const D3DKMT_CLOSEADAPTER *close)
{
    if (g_seen.Health != HealthIdle) {
        Check(g_seen.Live && close->hAdapter == g_seen.Live, "CONFIRM closes its own handle once", NULL);
        g_seen.Live = 0;
    }
    g_seen.Closes++;
    return STATUS_SUCCESS;
}

// Every BC250_ESCAPE_* request starts with Magic and Command (driver/kmd/bc250kmd_escape.h).
NTSTATUS APIENTRY FakeD3DKMTEscape(const D3DKMT_ESCAPE *escape)
{
    const unsigned long *head = (const unsigned long *)escape->pPrivateDriverData;

    if (g_seen.Health != HealthIdle) {
        g_seen.Escapes++;
        return HealthEscape(escape);
    }
    fakeTarget = escape->hAdapter - 0x40000040;
    if (g_seen.Escapes++ == 0 && head != NULL && escape->PrivateDriverDataSize >= 2 * sizeof(unsigned long)) {
        g_seen.Magic = head[0];
        g_seen.Command = head[1];
    }
    return STATUS_NOT_SUPPORTED;
}

// ---- the cases ------------------------------------------------------------------------------------------------

static WCHAR g_regName[128];        // `read <name>`: a name of the driver's named read list in a lab build
static WCHAR g_bmp[MAX_PATH];       // `fbdump <file>`: beside this test, and never written

typedef struct {
    const WCHAR *Args[5];           // argv[1] on, up to the first NULL
    unsigned long Command;          // the escape that the lab handler sends first
} DISPATCH_CASE;

static const DISPATCH_CASE g_cases[] = {
    { { L"read", L"0x1000" }, BC250_ESCAPE_READ_REG },
    { { L"read", L"1000" }, BC250_ESCAPE_READ_REG },
    { { L"read", g_regName }, BC250_ESCAPE_READ_REG },
    { { L"write", L"0x1000", L"0x1" }, BC250_ESCAPE_WRITE_REG },
    { { L"memory" }, BC250_ESCAPE_GET_MEMORY },
    { { L"vread", L"phys", L"0x0" }, BC250_ESCAPE_VRAM_READ },
    { { L"vread", L"bar0", L"0x0" }, BC250_ESCAPE_VRAM_READ },
    { { L"vwrite", L"phys", L"0x0", L"0x1" }, BC250_ESCAPE_VRAM_WRITE },
    { { L"vwrite", L"bar0", L"0x0", L"0x1" }, BC250_ESCAPE_VRAM_WRITE },
    { { L"vcompare", L"0x0", L"1" }, BC250_ESCAPE_VRAM_READ },
    { { L"vtable", L"0x1000" }, BC250_ESCAPE_VRAM_READ },
    { { L"gart", L"plan" }, BC250_ESCAPE_RUN_GART },
    { { L"gart", L"enable" }, BC250_ESCAPE_RUN_GART },
    { { L"gart", L"restore" }, BC250_ESCAPE_RUN_GART },
    { { L"psp", L"plan" }, BC250_ESCAPE_RUN_PSP },
    { { L"psp", L"load" }, BC250_ESCAPE_RUN_PSP },
    { { L"psp", L"unload" }, BC250_ESCAPE_RUN_PSP },
    { { L"gfx", L"plan", L"1" }, BC250_ESCAPE_RUN_GFX },
    { { L"gfx", L"run", L"8" }, BC250_ESCAPE_RUN_GFX },
    { { L"gfx", L"fini" }, BC250_ESCAPE_RUN_GFX },
    { { L"gfx", L"state" }, BC250_ESCAPE_RUN_GFX },
    { { L"ih", L"plan" }, BC250_ESCAPE_RUN_IH },
    { { L"ih", L"init" }, BC250_ESCAPE_RUN_IH },
    { { L"ih", L"fini" }, BC250_ESCAPE_RUN_IH },
    { { L"ih", L"state" }, BC250_ESCAPE_RUN_IH },
    { { L"fence", L"gfx" }, BC250_ESCAPE_RUN_FENCE },
    { { L"fence", L"gfx", L"1" }, BC250_ESCAPE_RUN_FENCE },
    { { L"fence", L"c0", L"4", L"test" }, BC250_ESCAPE_RUN_FENCE },
    { { L"fence", L"kiq", L"noint" }, BC250_ESCAPE_RUN_FENCE },
    { { L"fence", L"s0", L"1", L"dispatch" }, BC250_ESCAPE_RUN_FENCE },
    { { L"fence", L"s1", L"1", L"ib" }, BC250_ESCAPE_RUN_FENCE },
    { { L"ib", L"0", L"0x0", L"0x1000", L"1" }, BC250_ESCAPE_RUN_FENCE },
    { { L"dcn" }, BC250_ESCAPE_RUN_DCN },
    { { L"dcnflip", L"restore" }, BC250_ESCAPE_RUN_DCNFLIP },
    { { L"dcnflip", L"0x1000" }, BC250_ESCAPE_RUN_DCNFLIP },
    { { L"dcnflip", L"0x1000", L"fill", L"0xFF000000" }, BC250_ESCAPE_RUN_DCNFLIP },
    { { L"sdmacopy" }, BC250_ESCAPE_RUN_SDMACOPY },
    { { L"sdmacopy", L"4096" }, BC250_ESCAPE_RUN_SDMACOPY },
    { { L"sdmaib" }, BC250_ESCAPE_RUN_SDMAIB },
    { { L"sdmaib", L"4096" }, BC250_ESCAPE_RUN_SDMAIB },
    { { L"fbdump", g_bmp }, BC250_ESCAPE_RUN_FBDUMP },
};

// The raw diagnostic verbs (test_lab_verbs.py holds this list to the CLI's dispatch and to test-flavour.ps1).
static const WCHAR *const g_verbs[] = {
    L"read", L"write", L"memory", L"vread", L"vwrite", L"vcompare", L"vtable", L"gart", L"psp", L"gfx", L"ih",
    L"fence", L"ib", L"dcn", L"dcnflip", L"sdmacopy", L"sdmaib", L"fbdump",
};

static int g_checks, g_failures;

static void Check(int ok, const char *what, const WCHAR *const *args)
{
    g_checks++;
    if (ok) return;
    g_failures++;
    fprintf(stderr, "FAIL %s:", what);
    for (int i = 0; i < 5 && args && args[i]; i++) fprintf(stderr, " %ls", args[i]);
    fprintf(stderr, "\n  stdout: %s\n  stderr: %s\n", g_out, g_err);
}

static int Run(const WCHAR *const *args)
{
    WCHAR *argv[8];
    int argc = 0, rc;

    argv[argc++] = L"bc250kmd_cli";
    for (int i = 0; i < 5 && args[i]; i++) argv[argc++] = (WCHAR *)args[i];
    argv[argc] = NULL;
    g_Requested = 0;
    memset(&g_PickBinding, 0, sizeof(g_PickBinding));
    memset(&g_seen, 0, sizeof(g_seen));
    g_outLen = g_errLen = 0;
    g_out[0] = g_err[0] = 0;
    rc = CliMain(argc, argv);
    g_out[g_outLen] = 0;
    g_err[g_errLen] = 0;
    return rc;
}

static int FileExists(const WCHAR *path) { return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES; }

// One command line in one flavour. The verb is typed as given, then once more in upper case: the dispatch compares
// with _wcsicmp, so a release build must refuse "READ" as it refuses "read".
static void Case(const DISPATCH_CASE *c, int upper)
{
    const WCHAR *args[5];
    WCHAR verb[32];
    char expected[64];
    int rc;

    for (int i = 0; i < 5; i++) args[i] = c->Args[i];
    wcscpy_s(verb, ARRAYSIZE(verb), c->Args[0]);
    if (upper) _wcsupr_s(verb, ARRAYSIZE(verb));
    args[0] = verb;
    rc = Run(args);
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    (void)expected;
    Check(rc == 1, "lab: the handler stops at the failed escape, exit 1", args);
    Check(g_seen.Escapes == 1, "lab: exactly one escape reached the adapter", args);
    Check(g_seen.Magic == BC250_ESCAPE_MAGIC && g_seen.Command == c->Command, "lab: the handler's escape command", args);
    Check(g_seen.Opens == 1 && g_seen.Closes == 1, "lab: one adapter opened and closed", args);
    Check(strstr(g_out, "D3DKMTEscape -> 0xC00000BB") != NULL, "lab: the handler reports the escape's status", args);
#else
    sprintf_s(expected, sizeof(expected), "unknown command %ls\n", verb);
    Check(rc == 2, "release: exit 2", args);
    Check(strstr(g_err, expected) != NULL, "release: unknown command", args);
    Check(g_seen.Lists == 0 && g_seen.Opens == 0 && g_seen.Escapes == 0, "release: no adapter list, open or escape", args);
#endif
    Check(!FileExists(g_bmp), "no BMP file written", args);
}

static void ReadCases(const WCHAR *const *info)
{
    D3DKMT_OPENADAPTERFROMDEVICENAME open;
    BC250_PICK_LIST a = {0}, b = {0};
    unsigned long scans;
    a.Count = b.Count = 2;
    b.Rows[1].Id.LowPart = 1;
    Check(!SameDeviceSet(&a, &b) && !SameDeviceSet(&b, &a),
          "two equal rows cannot match one device twice", info);
    a.Rows[0].Id.LowPart = 1;
    Check(SameDeviceSet(&a, &b), "list order does not matter", info);

    fakeOther = 1;
    Check(Run(info) == 1 && !g_seen.Opens && !g_seen.Escapes && strstr(g_err, "BC-250 present"),
          "report a board with a different service", info);
    fakeOther = 0;
    fakeNoService = 1;
    fakePciId = L"pci\\ven_1002&dev_13fe&subsys_00000000";
    Check(Run(info) == 1 && !g_seen.Opens && strstr(g_err, "BC-250 present"),
          "report a board without a service", info);
    fakePciId = L"PCI\\VEN_1002&DEV_13FE0";
    Check(Run(info) == 1 && !g_seen.Opens && strstr(g_err, "No matching"),
          "do not diagnose a longer device ID as the board", info);
    fakeNoService = 0;
    fakePciId = L"PCI\\VEN_1002&DEV_13FE";
    fakeCount = 0;
    memset(&g_LastRead, 0, sizeof(g_LastRead));
    scans = g_seen.Lists;
    for (unsigned i = 0; i < 3; ++i) {
        if (i == 2) g_LastRead.Since -= 2000u;
        Check(OpenTelemetryRead(&open) == BC250_PICK_MISSING && !open.hAdapter &&
              !open.pDeviceName && g_seen.Lists == scans + 1 + (i == 2),
              "bound the lookup rate when no adapter is present", info);
    }
    fakeCount = 1;
    Check(!OpenSelection(NULL, NULL, &open, NULL) && !open.pDeviceName,
          "a full lookup bypasses a previous miss", info);
    if (open.hAdapter) CloseAdapterHandle(open.hAdapter);
    Check(!OpenTelemetryRead(&open) && !open.pDeviceName, "a hit cannot leak the cached path", info);
    if (open.hAdapter) CloseAdapterHandle(open.hAdapter);

    fakePciId = L"PCI\\VEN_1234&DEV_0001";
    scans = g_seen.Lists;
    for (unsigned i = 0; i < 5; ++i) {
        if (i == 2) ++fakeIdOffset;
        if (i == 4) g_PublicRead.Since -= 2000u;
        Check(!TelemetryOpenLocked(L"PCI\\VEN_1234", &open) && !open.pDeviceName &&
              open.AdapterLuid.LowPart == 1 + fakeIdOffset && g_seen.Lists == scans + 1 + i / 2,
              "check the LUID and expire the public path", info);
        if (open.hAdapter) CloseAdapterHandle(open.hAdapter);
    }
    scans = g_seen.Lists;
    for (unsigned i = 0; i < 3; ++i) {
        if (i == 2) g_PublicRead.Since -= 2000u;
        Check(TelemetryOpenLocked(L"PCI\\VEN_9999", &open) == BC250_PICK_MISSING &&
              !open.hAdapter && !open.pDeviceName && g_seen.Lists == scans + 1 + (i == 2),
              "a public miss is specific to one hardware ID and expires", info);
    }
    Check(!TelemetryOpenLocked(L"PCI\\VEN_1234", &open) && g_seen.Lists == scans + 3,
          "a new public key cannot reuse a miss", info);
    if (open.hAdapter) CloseAdapterHandle(open.hAdapter);
    {
        BC250_CONTROL_ADAPTER rows[2];
        ULONG count;
        publicCount = fakeCount = 2;
        Check(!Bc250ListAdapters(rows, sizeof(rows), &count) && count == 2,
              "observe a second matching adapter", info);
        fakeOpened = 0; // The original interface still opens with the original LUID.
        Check(TelemetryOpenLocked(L"PCI\\VEN_1234", &open) == BC250_PICK_AMBIGUOUS && !open.hAdapter,
              "an observed change invalidates the public path", info);
        publicCount = fakeCount = 1;
    }
    Check(g_seen.Opens == g_seen.Closes && !g_seen.Escapes,
          "a public query closes mismatched handles without a private command", info);
    fakePciId = L"PCI\\VEN_1002&DEV_13FE";
    fakeIdOffset = 0;
}

static void AdapterCases(void)
{
    static const WCHAR *const info[] = { L"info", NULL };
    static const WCHAR *const explicitId[] = { L"--adapter", L"00000005-00000002", L"info", NULL };
    static const WCHAR *const badId[] = { L"--adapter", L"00000005-00000002x", L"info", NULL };
    static const WCHAR *const conflict[] = { L"--adapter", L"00000005-00000002", L"info", L"PCI", NULL };
    D3DKMT_HANDLE handle;
    NTSTATUS result;
    LUID id;

    BC250_CONTROL_ADAPTER rows[2];
    BC250_ESCAPE_CLOCK data;
    ULONG count;
    memset(&g_PickBinding, 0, sizeof(g_PickBinding));
    ReadCases(info);
    {
        BC250_PICK_LIST a = {0}, b = {0};
        unsigned opened = g_seen.Opens;
        a.Count = b.Count = 1;
        a.Rows[0].Problem = 31;
        b.Rows[0].Problem = 43;
        Check(!SameDeviceSet(&a, &b), "a new problem on the same offline device changes the set", info);
        fakeServiceType = REG_EXPAND_SZ;
        Check(Bc250ListAdapters(rows, sizeof(rows), &count) == BC250_PICK_INCOMPLETE &&
              g_seen.Opens == opened, "reject a different service value type", info);
        fakeServiceType = REG_SZ;
        fakeTwoPaths = 1;
        Check(!Bc250ListAdapters(rows, sizeof(rows), &count) && count == 1 && !rows[0].Ready &&
              g_seen.Opens == opened, "do not select the first of two interfaces", info);
        fakeTwoPaths = 0;
    }
    {
        D3DKMT_OPENADAPTERFROMDEVICENAME open;
        unsigned long scans = g_seen.Lists;
        g_LastRead.Path[0] = 0;
        for (unsigned i = 0; i < 4; ++i) {
            if (i == 2) fakeIdOffset = 1u;
            if (i == 3) g_LastRead.Since -= 2000u;
            Check(!OpenTelemetryRead(&open) && open.AdapterLuid.LowPart == 1u + fakeIdOffset,
                  "telemetry follows the new default LUID", info);
            if (open.hAdapter) CloseAdapterHandle(open.hAdapter);
            Check(g_seen.Lists == scans + (i == 0 ? 1u : i),
                  "reuse the path only for the same LUID before expiry", info);
        }
        fakeIdOffset = 0u;
        Check(!BeginControlAction(), "acquire action handle", info);
        handle = g_ActionHandle;
        scans = g_seen.Lists;
        Check(!BeginControlAction() && g_ActionDepth == 2 && g_ActionHandle == handle,
              "an inner call borrows the same handle", info);
        EndControlAction();
        Check(g_ActionHandle == handle && g_seen.Lists == scans, "keep the outer action handle", info);
        EndControlAction();
        Check(!g_ActionDepth && !g_ActionHandle && g_seen.Opens == g_seen.Closes,
              "the outer call closes the handle exactly once", info);
    }
    Check(!OpenAdapterById(BC250_DEFAULT_HWID, &handle, &result) && !g_PickBinding.Generation,
          "default does not bind a thread", info);
    if (handle) CloseAdapterHandle(handle);
    fakeIdOffset = 1u;
    Check(!OpenAdapterById(BC250_DEFAULT_HWID, &handle, &result) && !g_PickBinding.Invalid &&
          !g_PickBinding.Generation, "default recovers after a new LUID", info);
    if (handle) CloseAdapterHandle(handle);
    fakeIdOffset = 0u;
    fakeCount = 0;
    Check(Run(info) == 1 && !g_seen.Escapes && strstr(g_err, "No matching"), "missing device", info);
    fakeCount = 1;
    fakeOff = 1;
    Check(Run(info) == 1 && !g_seen.Escapes && strstr(g_err, "present but"), "single broken device", info);
    fakeStartedProblem = 1;
    Check(Run(info) == 1 && !g_seen.Opens && !g_seen.Escapes && strstr(g_err, "present but"),
          "a started device with a problem stays offline", info);
    fakeStartedProblem = 0;
    fakeOff = 0;
    fakeStopped = 1;
    Check(Run(info) == 1 && !g_seen.Opens && !g_seen.Escapes && strstr(g_err, "present but"),
          "a stopped device without a problem stays offline", info);
    fakeStopped = 0;
    fakeOff = 1;
    fakeCount = 2;
    Check(Bc250ListAdapters(NULL, 0, &count) == (LONG)0xC0000023 && count == 2,
          "list capacity counts an offline card", info);
    Check(!Bc250ListAdapters(rows, sizeof(rows), &count) && count == 2 && !rows[0].Ready &&
          rows[0].Problem == 31 && rows[1].Ready && rows[1].High == 5 && rows[1].Low == 2 &&
          g_seen.Opens == g_seen.Closes, "list ready and offline cards", info);
    Check(Run(info) == 1 && !g_seen.Escapes && strstr(g_err, "Multiple") && strstr(g_err, "00000005-00000002") &&
          strstr(g_err, "problem 31") && g_seen.Opens == g_seen.Closes, "count a broken device", info);
    Check(Run(explicitId) == 1 && g_seen.Escapes == 1 && fakeTarget == 1 && g_seen.Opens == g_seen.Closes,
          "explicit choice with a broken peer", explicitId);
    fakeOff = 0;
    for (fakeReverse = 0; fakeReverse <= 1; ++fakeReverse) {
        Check(Run(info) == 1 && !g_seen.Escapes && g_seen.Opens == g_seen.Closes,
              "no choice from enumeration order", info);
        Check(Run(explicitId) == 1 && g_seen.Escapes == 1 && fakeTarget == 1 && g_seen.Opens == g_seen.Closes,
              "choose by both halves of LUID", explicitId);
    }
    fakeReverse = 0;
    Check(Run(badId) == 2 && !g_seen.Opens, "reject malformed LUID", badId);
    Check(Run(conflict) == 2 && !g_seen.Opens, "reject a conflicting id", conflict);
    Check(ParseAdapterLuid(L"FFFFFFFF-89abcdef", &id) && id.HighPart == -1 && id.LowPart == 0x89abcdefUL,
          "full 64-bit LUID", info);
    fakeOther = 1;
    Check(Run(info) == 1 && g_seen.Escapes == 1 && fakeTarget == 1 && g_seen.Opens == g_seen.Closes,
          "ignore a different service", info);
    fakeOther = 2;
    Check(Run(explicitId) == 1 && !g_seen.Escapes && g_seen.Opens == g_seen.Closes &&
          strstr(g_err, "No matching") && !strstr(g_err, "BC-250 present"),
          "a missing LUID does not hide a working driver", explicitId);
    fakeOther = 0;
    fakeFailAt = 1;
    Check(Run(info) == 1 && !g_seen.Escapes && g_seen.Opens == g_seen.Closes,
          "never pick from a partial list", info);
    fakeFailAt = ~0u;
    fakeCount = BC250_PICK_MAX + 1u;
    Check(Run(info) == 1 && !g_seen.Escapes && g_seen.Opens == g_seen.Closes, "refuse overflow", info);
    fakeCount = 2;
    Check(!Bc250SelectAdapter(5, 2), "bind a known device", info);
    fakeReverse = 1;
    Check(!OpenAdapterById(BC250_DEFAULT_HWID, &handle, &result) && handle == 0x40000041,
          "reorder preserves the binding", info);
    if (handle) CloseAdapterHandle(handle);
    fakeReverse = 0;
    fakeCount = 1;
    result = 0;
    handle = 123;
    Check(OpenAdapterById(BC250_DEFAULT_HWID, &handle, &result) && result == BC250_PICK_CHANGED && !handle,
          "removal replaces earlier success before SET", info);
    Check(OpenAdapterById(BC250_DEFAULT_HWID, &handle, &result) && result == BC250_PICK_CHANGED && !handle,
          "stale binding cannot become the default", info);
    Check(!Bc250SelectAdapter(5, 1), "explicitly select the remaining card", info);
    fakeIdOffset = 1;
    Check(OpenAdapterById(BC250_DEFAULT_HWID, &handle, &result) && result == BC250_PICK_CHANGED && !handle,
          "same path but new LUID", info);
    fakeIdOffset = 0;
    Check(Bc250SelectAdapter(4, 1) == BC250_PICK_MISSING &&
          OpenAdapterById(BC250_DEFAULT_HWID, &handle, &result) && !handle, "wrong high part invalidates", info);
    Check(!Bc250SelectAdapter(5, 1), "rebind before arrival", info);
    fakeCount = 2;
    Check(OpenAdapterById(BC250_DEFAULT_HWID, &handle, &result) && result == BC250_PICK_CHANGED && !handle,
          "addition invalidates the old choice", info);
    Check(Bc250ClockControl(BC250_CLOCK_OP_READ, 0, 0, &data, sizeof(data)) == BC250_PICK_CHANGED &&
          !g_seen.Escapes, "clock export refuses an invalidated selection", info);
    Check(!Bc250SelectAdapter(5, 2), "select again after arrival", info);
    fakeOther = 2;
    Check(Bc250ListAdapters(rows, sizeof(rows), &count) == 0 && count == 1, "service changed", info);
    fakeOther = 0;
    Check(OpenAdapterById(BC250_DEFAULT_HWID, &handle, &result) && result == BC250_PICK_CHANGED && !handle,
          "a device returning does not repair an invalidated choice", info);
    Check(g_seen.Opens == g_seen.Closes, "all handles balanced", info);
    fakeCount = 1;
}

static void BoardActionCases(void)
{
    BC250_FAN_REQUEST ask = { 0 };
    BC250_ESCAPE_FAN reply;
    LONG result;

    memset(&g_PickBinding, 0, sizeof(g_PickBinding));
    memset(&g_seen, 0, sizeof(g_seen));
    ask.Size = sizeof(ask);
    result = Bc250Fan(&ask, &reply, sizeof(reply));
    Check(result == STATUS_NOT_SUPPORTED && g_seen.Escapes == 1 && g_seen.Command == BC250_ESCAPE_RUN_FAN &&
          g_seen.Opens == 1 && g_seen.Closes == 1 && !g_ActionDepth && !g_ActionHandle,
          "a fan read holds no action", NULL);

    memset(&g_seen, 0, sizeof(g_seen));
    ask.Op = BC250_FAN_OP_FIXED;
    ask.FixedPct = 50;
    ask.LeaseMs = 1000;
    result = Bc250Fan(&ask, &reply, sizeof(reply));
    Check(result == STATUS_NOT_SUPPORTED && g_seen.Escapes == 1 && g_seen.Command == BC250_ESCAPE_RUN_BOARD_CAPS &&
          g_seen.Opens == 1 && g_seen.Closes == 1 && !g_ActionDepth && !g_ActionHandle,
          "a rejected fan write releases the action", NULL);

    memset(&g_seen, 0, sizeof(g_seen));
    Check(!BeginControlAction() && g_ActionDepth == 1 && g_ActionHandle &&
          FinishBoardAction(ask.Op, STATUS_NOT_SUPPORTED, 0, 0) == STATUS_NOT_SUPPORTED &&
          g_seen.Opens == 1 && g_seen.Closes == 1 && !g_ActionDepth && !g_ActionHandle,
          "a transport error releases a board write", NULL);
}

static void ConfirmCase(enum HealthReply reply, LONG status, unsigned sends, const char *name)
{
    BC250_ESCAPE_START_HEALTH data;
    LONG result;
    memset(&g_seen, 0, sizeof(g_seen));
    g_seen.Health = reply;
    result = Bc250StartHealth(BC250_START_HEALTH_CONFIRM, 0x100000007ULL, 0x200000009ULL, &data, sizeof(data));
    g_seen.Health = HealthIdle;
    Check(result == status && g_seen.Escapes == sends, name, NULL);
    Check(g_seen.Opens == (sends ? 1u : 0u) && g_seen.Opens == g_seen.Closes &&
          !g_seen.Live && !g_ActionHandle && !g_ActionDepth, "CONFIRM releases the action", NULL);
}

static void ConfirmCases(void)
{
    BC250_ESCAPE_START_HEALTH data;
    memset(&g_PickBinding, 0, sizeof(g_PickBinding));
    memset(&g_seen, 0, sizeof(g_seen));
    Check(Bc250StartHealth(BC250_START_HEALTH_CONFIRM, 1, 2, NULL, sizeof(data)) == (LONG)0xC000000D &&
          Bc250StartHealth(BC250_START_HEALTH_CONFIRM, 1, 2, &data, sizeof(data) - 1) == (LONG)0xC000000D &&
          !g_seen.Lists && !g_seen.Escapes && !g_ActionDepth && !g_ActionHandle, "CONFIRM rejects bad output", NULL);
    fakeCount = 0;
    ConfirmCase(HealthOk, BC250_PICK_MISSING, 0, "CONFIRM no device");
    fakeCount = 1;
    ConfirmCase(HealthTransport, (LONG)0xC000009D, 1, "CONFIRM transport error");
    ConfirmCase(HealthUnknown, STATUS_NOT_SUPPORTED, 1, "CONFIRM unknown command");
    ConfirmCase(HealthRefused, (LONG)0xC0000185, 1, "CONFIRM driver refusal");
    ConfirmCase(HealthNotReady, (LONG)0xC00000A3, 1, "CONFIRM refusal without status");
    ConfirmCase(HealthBadAbi, (LONG)0xC000000D, 1, "CONFIRM invalid reply");
    ConfirmCase(HealthStale, (LONG)0xC00000A3, 1, "CONFIRM stale epoch");
    ConfirmCase(HealthOk, STATUS_SUCCESS, 1, "CONFIRM current driver");
    ConfirmCase(HealthLegacy, STATUS_SUCCESS, 2, "CONFIRM legacy retry");
    ConfirmCase(HealthCached, STATUS_SUCCESS, 1, "CONFIRM cached legacy uses a fresh handle");
    Check(!Bc250SelectAdapter(5, 1), "select again before failed retry", NULL);
    ConfirmCase(HealthLostOnRetry, (LONG)0xC000009D, 2, "CONFIRM device lost on retry");
    Check(!Bc250SelectAdapter(5, 1), "select again after failed retry", NULL);
    ConfirmCase(HealthOk, STATUS_SUCCESS, 1, "CONFIRM recovers on the same thread");
}

int main(void)
{
    static const WCHAR *const info[] = { L"info", NULL };
    DWORD n;
    WCHAR *slash;
    int rc;

#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    for (size_t i = 0; g_RegNames[0].Name[i] && i + 1 < ARRAYSIZE(g_regName); i++) g_regName[i] = (WCHAR)g_RegNames[0].Name[i];
#else
    wcscpy_s(g_regName, ARRAYSIZE(g_regName), L"GRBM_STATUS");
#endif
    n = GetModuleFileNameW(NULL, g_bmp, ARRAYSIZE(g_bmp));
    slash = wcsrchr(g_bmp, L'\\');
    if (n == 0 || n >= ARRAYSIZE(g_bmp) || slash == NULL || wcslen(g_bmp) + 32 >= ARRAYSIZE(g_bmp)) {
        fprintf(stderr, "verbs_test: no path for the BMP file\n");
        return 1;
    }
    wcscpy_s(slash + 1, ARRAYSIZE(g_bmp) - (size_t)(slash + 1 - g_bmp), L"verbs_test.bmp");
    DeleteFileW(g_bmp);

    // The control: a release verb reaches the fake adapter in either flavour.
    rc = Run(info);
    Check(rc == 1 && g_seen.Lists == 1 && g_seen.Opens == 1 && g_seen.Escapes == 1 &&
          g_seen.Magic == BC250_ESCAPE_MAGIC && g_seen.Command == BC250_ESCAPE_GET_INFO,
          "control: info sends GET_INFO through the fakes", info);

    for (size_t v = 0; v < ARRAYSIZE(g_verbs); v++) {
        const WCHAR *verb[] = { g_verbs[v], NULL };
        int cases = 0;

        for (size_t i = 0; i < ARRAYSIZE(g_cases); i++) cases += !wcscmp(g_cases[i].Args[0], g_verbs[v]);
        Check(cases > 0, "every raw verb has a case", verb);
    }
    for (size_t i = 0; i < ARRAYSIZE(g_cases); i++) {
        Case(&g_cases[i], 0);
        Case(&g_cases[i], 1);
    }

    AdapterCases();
    BoardActionCases();
    ConfirmCases();
    printf("verbs_test (%s): %zu command lines, %d checks, %d failures\n",
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
           "lab",
#else
           "release",
#endif
           2 * ARRAYSIZE(g_cases), g_checks, g_failures);
    return g_failures ? 1 : 0;
}
