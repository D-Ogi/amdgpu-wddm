/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// BD-245: host test for HardwareInfoWrite. Stubs the kernel registry;
// validates that the correct REG_BINARY strings and sizes are written to the
// driver key for known and unknown device IDs.
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "device_profile.h"
#include "test/device_rows.h"
typedef unsigned long ULONG;
typedef unsigned long long ULONGLONG;
typedef long NTSTATUS;
typedef unsigned short USHORT;
typedef unsigned char UCHAR, BOOLEAN, *PUCHAR;
typedef void *HANDLE, *PVOID, *PDEVICE_OBJECT;
typedef const wchar_t *PCWSTR;
typedef ULONG *PULONG;
typedef unsigned long long SIZE_T;
typedef struct { long long QuadPart; } PHYSICAL_ADDRESS, LARGE_INTEGER;
typedef struct { wchar_t *Buffer; unsigned short Length, MaximumLength; } UNICODE_STRING;
#define TRUE 1
#define FALSE 0
#define MAXULONG 0xFFFFFFFFUL
#define STATUS_SUCCESS 0L
#define NT_SUCCESS(s) ((s)>=0)
#define REG_BINARY 3
#define REG_DWORD 4
#define REG_QWORD 11
#define PLUGPLAY_REGKEY_DRIVER 2
#define KEY_SET_VALUE 2
#define RTL_NUMBER_OF(a) (sizeof(a)/sizeof((a)[0]))
#define _countof(a) (sizeof(a)/sizeof((a)[0]))

static unsigned checks, failures;
#define CHECK(x) do{++checks;if(!(x)){++failures;printf("FAIL %u: %s\n",__LINE__,#x);}}while(0)

// Registry model: capture what HardwareInfoWrite writes.
#define MAX_VALUES 8
static struct {
    wchar_t name[80];
    ULONG type;
    UCHAR data[256];
    ULONG bytes;
} regValues[MAX_VALUES];
static unsigned regCount;
static NTSTATUS openKeyStatus;
static HANDLE fakeKey;

static void RtlInitUnicodeString(UNICODE_STRING* s, PCWSTR src) {
    s->Buffer = (wchar_t*)src;
    s->Length = (unsigned short)(wcslen(src) * sizeof(wchar_t));
    s->MaximumLength = s->Length + sizeof(wchar_t);
}
static NTSTATUS IoOpenDeviceRegistryKey(PDEVICE_OBJECT pdo, ULONG type, ULONG access, HANDLE* key) {
    (void)pdo; (void)type; (void)access;
    *key = NT_SUCCESS(openKeyStatus) ? &fakeKey : NULL;
    return openKeyStatus;
}
static NTSTATUS ZwSetValueKey(HANDLE key, UNICODE_STRING* name, ULONG idx, ULONG type, PVOID data, ULONG bytes) {
    (void)key; (void)idx;
    if (regCount >= MAX_VALUES) return (NTSTATUS)-1;
    wcsncpy_s(regValues[regCount].name, 80, name->Buffer, _TRUNCATE);
    regValues[regCount].type = type;
    if (bytes <= 256) memcpy(regValues[regCount].data, data, bytes);
    regValues[regCount].bytes = bytes;
    regCount++;
    return STATUS_SUCCESS;
}
static void ZwClose(HANDLE key) { (void)key; }

static void GuardLog(const char* fmt, ...) { (void)fmt; }

// Minimal device structure matching hwinfo.c's needs. PciId is the identity that pnp.c read at this start. The
// structure has no way into the configuration space, so a second read in hwinfo.c does not compile here.
typedef struct {
    PDEVICE_OBJECT PhysicalDeviceObject;
    ULONG PciId;
    const BC250_DEVICE_PROFILE* Profile;
    ULONGLONG VramLength;
    wchar_t VbiosPartNumber[32];
} BC250_DEVICE;

/* ACTUAL_HWINFO */

static const wchar_t* FindStringValue(const wchar_t* name) {
    unsigned i;
    for (i = 0; i < regCount; i++)
        if (!wcscmp(regValues[i].name, name) && regValues[i].type == REG_BINARY)
            return (const wchar_t*)regValues[i].data;
    return NULL;
}
static int FindDword(const wchar_t* name, ULONG* out) {
    unsigned i;
    for (i = 0; i < regCount; i++)
        if (!wcscmp(regValues[i].name, name) && regValues[i].type == REG_DWORD && regValues[i].bytes == 4) {
            memcpy(out, regValues[i].data, 4);
            return 1;
        }
    return 0;
}
static int FindQword(const wchar_t* name, ULONGLONG* out) {
    unsigned i;
    for (i = 0; i < regCount; i++)
        if (!wcscmp(regValues[i].name, name) && regValues[i].type == REG_QWORD && regValues[i].bytes == 8) {
            memcpy(out, regValues[i].data, 8);
            return 1;
        }
    return 0;
}

static void ResetReg(void) { regCount = 0; memset(regValues, 0, sizeof(regValues)); }

// Build a minimal fake VBIOS image with a part number in the ATOM string area.
// OFFSET_TO_GET_ATOMBIOS_NUMBER_OF_STRINGS = 0x2f
// OFFSET_TO_GET_ATOMBIOS_STRING_START = 0x6e
static void BuildFakeVbios(UCHAR *buf, ULONG size, const char *partNumber)
{
    ULONG i;
    USHORT strOff = 0x80;
    memset(buf, 0, size);
    buf[0x2f] = 1;
    buf[0x6e] = (UCHAR)(strOff & 0xFF);
    buf[0x6f] = (UCHAR)(strOff >> 8);
    for (i = 0; partNumber[i] && strOff + i < size - 1; i++)
        buf[strOff + i] = (UCHAR)partNumber[i];
}

int main(void)
{
    BC250_DEVICE dev;
    const wchar_t *s;
    ULONG mem32; ULONGLONG mem64;
    int pdo = 1;
    UCHAR fakeVbios[256];

    // Case 1: BC-250 (device 0x13FE, Cyan Skillfish), 8 GiB VRAM, with VBIOS
    ResetReg();
    memset(&dev, 0, sizeof(dev));
    dev.PhysicalDeviceObject = &pdo;
    dev.Profile = DeviceRow(0x1002u, 0x13FEu);
    dev.VramLength = 8ull << 30;
    dev.PciId = 0x13FE1002;
    openKeyStatus = STATUS_SUCCESS;
    BuildFakeVbios(fakeVbios, sizeof(fakeVbios), "113-AMDRBN-003");
    HardwareInfoWrite(&dev, fakeVbios, sizeof(fakeVbios));
    CHECK(regCount == 6);
    s = FindStringValue(L"HardwareInformation.AdapterString");
    CHECK(s && !wcscmp(s, L"AMD Cyan Skillfish"));
    s = FindStringValue(L"HardwareInformation.ChipType");
    CHECK(s && !wcscmp(s, L"Cyan Skillfish"));
    s = FindStringValue(L"HardwareInformation.DacType");
    CHECK(s && !wcscmp(s, L"Internal"));
    s = FindStringValue(L"HardwareInformation.BiosString");
    CHECK(s && !wcscmp(s, L"113-AMDRBN-003"));
    CHECK(!wcscmp(dev.VbiosPartNumber, L"113-AMDRBN-003"));   // BD-404: kept for DXGKQAITYPE_GPUVERSION
    CHECK(FindDword(L"HardwareInformation.MemorySize", &mem32) && mem32 == MAXULONG);
    CHECK(FindQword(L"HardwareInformation.qwMemorySize", &mem64) && mem64 == (8ull << 30));

    // Case 2: Navi 10 (device 0x731F, from pciidlist), no VBIOS
    ResetReg();
    dev.PciId = 0x731F1002;
    dev.VramLength = 4ull << 30;
    HardwareInfoWrite(&dev, NULL, 0);
    s = FindStringValue(L"HardwareInformation.AdapterString");
    CHECK(s && !wcscmp(s, L"AMD Navi 10"));
    s = FindStringValue(L"HardwareInformation.ChipType");
    CHECK(s && !wcscmp(s, L"Navi 10"));
    s = FindStringValue(L"HardwareInformation.BiosString");
    CHECK(s && !wcscmp(s, L"AMDGPU-WDDM"));
    CHECK(dev.VbiosPartNumber[0] == L'\0');     // no part number: no BIOS version, not the registry's placeholder

    // Case 3: Renoir (device 0x1638, from pciidlist), with VBIOS
    ResetReg();
    dev.PciId = 0x16381002;
    dev.VramLength = 2ull << 30;
    BuildFakeVbios(fakeVbios, sizeof(fakeVbios), "113-RAVEN-001");
    HardwareInfoWrite(&dev, fakeVbios, sizeof(fakeVbios));
    s = FindStringValue(L"HardwareInformation.AdapterString");
    CHECK(s && !wcscmp(s, L"AMD Renoir"));
    s = FindStringValue(L"HardwareInformation.ChipType");
    CHECK(s && !wcscmp(s, L"Renoir"));
    s = FindStringValue(L"HardwareInformation.BiosString");
    CHECK(s && !wcscmp(s, L"113-RAVEN-001"));

    // Case 4: Viola (device 0x13DA, not in chip_table_gen.h), with VBIOS. The name of the row of the device stands in.
    ResetReg();
    dev.PciId = 0x13DA1002;
    dev.Profile = DeviceRow(0x1002u, 0x13DAu);
    dev.VramLength = 4ull << 30;
    BuildFakeVbios(fakeVbios, sizeof(fakeVbios), "113-PHXGENERIC-001");
    HardwareInfoWrite(&dev, fakeVbios, sizeof(fakeVbios));
    s = FindStringValue(L"HardwareInformation.AdapterString");
    CHECK(s && !wcscmp(s, L"AMD Viola"));
    s = FindStringValue(L"HardwareInformation.ChipType");
    CHECK(s && !wcscmp(s, L"Viola"));
    s = FindStringValue(L"HardwareInformation.BiosString");
    CHECK(s && !wcscmp(s, L"113-PHXGENERIC-001"));

    // Case 5: unknown device ID, no VBIOS. The name of the row stands in.
    ResetReg();
    dev.PciId = 0xBEEF1002;
    dev.VramLength = 4ull << 30;
    HardwareInfoWrite(&dev, NULL, 0);
    s = FindStringValue(L"HardwareInformation.AdapterString");
    CHECK(s && !wcscmp(s, L"AMD Viola"));
    s = FindStringValue(L"HardwareInformation.ChipType");
    CHECK(s && !wcscmp(s, L"Viola"));
    s = FindStringValue(L"HardwareInformation.BiosString");
    CHECK(s && !wcscmp(s, L"AMDGPU-WDDM"));
    CHECK(FindDword(L"HardwareInformation.MemorySize", &mem32) && mem32 == MAXULONG);
    CHECK(FindQword(L"HardwareInformation.qwMemorySize", &mem64) && mem64 == (4ull << 30));

    // Case 6: no memory
    ResetReg();
    dev.VramLength = 0;
    HardwareInfoWrite(&dev, NULL, 0);
    CHECK(FindDword(L"HardwareInformation.MemorySize", &mem32) && mem32 == 0);

    // Case 7: IoOpenDeviceRegistryKey fails
    ResetReg();
    openKeyStatus = (NTSTATUS)-1;
    HardwareInfoWrite(&dev, NULL, 0);
    CHECK(regCount == 0);

    // Case 8: NULL PDO. The registry is not written; the GPU version cache still follows this start.
    ResetReg();
    dev.PhysicalDeviceObject = NULL;
    openKeyStatus = STATUS_SUCCESS;
    BuildFakeVbios(fakeVbios, sizeof(fakeVbios), "113-AMDRBN-003");
    HardwareInfoWrite(&dev, fakeVbios, sizeof(fakeVbios));
    CHECK(regCount == 0);
    CHECK(!wcscmp(dev.VbiosPartNumber, L"113-AMDRBN-003"));

    // Case 8b: a part number longer than DXGK_MAX_GPUVERSION_NAME_LENGTH - 1 is cut, and always terminated.
    BuildFakeVbios(fakeVbios, sizeof(fakeVbios), "113-0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ");
    HardwareInfoWrite(&dev, fakeVbios, sizeof(fakeVbios));
    CHECK(wcslen(dev.VbiosPartNumber) == 31u);
    CHECK(!wcsncmp(dev.VbiosPartNumber, L"113-0123456789ABCDEFGHIJKLMNOPQ", 31));

    // Case 9: VBIOS too short for string area
    ResetReg();
    dev.PhysicalDeviceObject = &pdo;
    dev.PciId = 0x13FE1002;
    {
        UCHAR tiny[32] = {0};
        HardwareInfoWrite(&dev, tiny, sizeof(tiny));
    }
    s = FindStringValue(L"HardwareInformation.BiosString");
    CHECK(s && !wcscmp(s, L"AMDGPU-WDDM"));

#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    // Case 10: Phoenix live start explicit hardware info overwrites stale vendor strings
    ResetReg();
    dev.PhysicalDeviceObject = &pdo;
    dev.PciId = 0x15BF1002;
    dev.VramLength = 3ull << 30;
    wcscpy_s(dev.VbiosPartNumber, RTL_NUMBER_OF(dev.VbiosPartNumber), L"113-PHXGENERIC-001");
    HardwareInfoWriteExplicit(&dev,
                              L"AMD Radeon Graphics",
                              L"AMD Radeon Graphics (GC 11.0.1)",
                              L"Nagi (amdgpu-wddm)");
    CHECK(regCount == 6);
    s = FindStringValue(L"HardwareInformation.AdapterString");
    CHECK(s && !wcscmp(s, L"AMD Radeon Graphics"));
    s = FindStringValue(L"HardwareInformation.ChipType");
    CHECK(s && !wcscmp(s, L"AMD Radeon Graphics (GC 11.0.1)"));
    s = FindStringValue(L"HardwareInformation.DacType");
    CHECK(s && !wcscmp(s, L"Internal"));
    s = FindStringValue(L"HardwareInformation.BiosString");
    CHECK(s && !wcscmp(s, L"Nagi (amdgpu-wddm)"));
    CHECK(dev.VbiosPartNumber[0] == L'\0');
    CHECK(FindDword(L"HardwareInformation.MemorySize", &mem32) && mem32 == (ULONG)(3ull << 30));
    CHECK(FindQword(L"HardwareInformation.qwMemorySize", &mem64) && mem64 == (3ull << 30));

    // NULL PDO / NULL string safety on explicit write
    ResetReg();
    dev.PhysicalDeviceObject = NULL;
    HardwareInfoWriteExplicit(&dev, L"AMD Radeon Graphics", L"Chip", L"Nagi (amdgpu-wddm)");
    CHECK(regCount == 0);
    dev.PhysicalDeviceObject = &pdo;
    HardwareInfoWriteExplicit(&dev, NULL, L"Chip", L"Nagi (amdgpu-wddm)");
    CHECK(regCount == 0);
#endif

    printf("%u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
