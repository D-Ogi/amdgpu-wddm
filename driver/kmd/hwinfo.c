/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// BD-245: HardwareInformation registry values for the display adapter.
// Written once per start, after the board identity and VRAM are known.
#include "bc250kmd.h"
#include <ntstrsafe.h>
#include "chip_table_gen.h"

#define ATOM_STRING_COUNT_OFFSET 0x2fu
#define ATOM_STRING_START_OFFSET 0x6eu

static NTSTATUS WriteString(HANDLE Key, PCWSTR Name, PCWSTR Value)
{
    UNICODE_STRING name;
    RtlInitUnicodeString(&name, Name);
    return ZwSetValueKey(Key, &name, 0, REG_BINARY, (PVOID)Value,
                         (ULONG)((wcslen(Value) + 1) * sizeof(WCHAR)));
}

static PCWSTR VbiosPartNumber(const UCHAR *Rom, ULONG Length,
                              WCHAR *Buffer, SIZE_T Count)
{
    USHORT strOff;
    SIZE_T i;
    if (!Rom || Length < ATOM_STRING_START_OFFSET + 2) return NULL;
    if (Rom[ATOM_STRING_COUNT_OFFSET] == 0) return NULL;
    strOff = (USHORT)Rom[ATOM_STRING_START_OFFSET] |
             ((USHORT)Rom[ATOM_STRING_START_OFFSET + 1] << 8);
    if (strOff == 0 || strOff >= Length) return NULL;
    for (i = 0; i < Count - 1 && strOff + i < Length; i++) {
        UCHAR ch = Rom[strOff + (USHORT)i];
        if (ch < ' ' || ch > 'z') break;
        Buffer[i] = ch;
    }
    if (i == 0) return NULL;
    Buffer[i] = L'\0';
    return Buffer;
}

void HardwareInfoWrite(BC250_DEVICE* Device, const UCHAR* VbiosBytes, ULONG VbiosLength)
{
    HANDLE key;
    NTSTATUS status;
    UNICODE_STRING valueName;
    ULONG memorySize;
    ULONGLONG qwMemorySize;
    WCHAR adapter[64];
    WCHAR profileChip[32];
    WCHAR biosStr[128];
    PCWSTR chip;
    PCWSTR bios;
    SIZE_T i;

    // BD-404: the part number is also the BIOS version of DXGKQAITYPE_GPUVERSION (perf_data.c), which dxgkrnl asks
    // for once after the start. Kept whatever happens to the registry below; empty when the image has none, never
    // the registry's placeholder.
    bios = VbiosPartNumber(VbiosBytes, VbiosLength, biosStr, RTL_NUMBER_OF(biosStr));
    for (i = 0; i < RTL_NUMBER_OF(Device->VbiosPartNumber); i++) Device->VbiosPartNumber[i] = L'\0';
    for (i = 0; bios && bios[i] && i < RTL_NUMBER_OF(Device->VbiosPartNumber) - 1; i++)
        Device->VbiosPartNumber[i] = bios[i];

    if (!Device->PhysicalDeviceObject) return;
    status = IoOpenDeviceRegistryKey(Device->PhysicalDeviceObject,
        PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &key);
    if (!NT_SUCCESS(status)) {
        GuardLog("hwinfo: open driver key 0x%08X", (ULONG)status);
        return;
    }

    chip = ChipTableLookup((USHORT)(Device->PciId >> 16));
    if (!chip) {
        if (Device->Profile != NULL && Device->Profile->ChipName != NULL &&
            Device->Profile->ChipName[0] != '\0') {
            for (i = 0; Device->Profile->ChipName[i] != '\0' && i < RTL_NUMBER_OF(profileChip) - 1; i++)
                profileChip[i] = (UCHAR)Device->Profile->ChipName[i];
            profileChip[i] = L'\0';
            chip = profileChip;
        } else {
            chip = L"Radeon Graphics";
        }
    }
    RtlStringCchPrintfW(adapter, RTL_NUMBER_OF(adapter), L"AMD %s", chip);

    (void)WriteString(key, L"HardwareInformation.AdapterString", adapter);
    (void)WriteString(key, L"HardwareInformation.ChipType", chip);
    (void)WriteString(key, L"HardwareInformation.DacType", L"Internal");
    (void)WriteString(key, L"HardwareInformation.BiosString", bios ? bios : L"AMDGPU-WDDM");

    qwMemorySize = Device->VramLength;
    memorySize = qwMemorySize > MAXULONG ? MAXULONG : (ULONG)qwMemorySize;
    RtlInitUnicodeString(&valueName, L"HardwareInformation.MemorySize");
    (void)ZwSetValueKey(key, &valueName, 0, REG_DWORD, &memorySize, sizeof(memorySize));
    RtlInitUnicodeString(&valueName, L"HardwareInformation.qwMemorySize");
    (void)ZwSetValueKey(key, &valueName, 0, REG_QWORD, &qwMemorySize, sizeof(qwMemorySize));

    ZwClose(key);
    GuardLog("hwinfo: %S bios %S memory %llu", adapter, bios ? bios : L"(none)", qwMemorySize);
}

#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
void HardwareInfoWriteExplicit(BC250_DEVICE* Device,
                               PCWSTR AdapterString,
                               PCWSTR ChipType,
                               PCWSTR BiosString)
{
    HANDLE key;
    NTSTATUS status;
    UNICODE_STRING valueName;
    ULONG memorySize;
    ULONGLONG qwMemorySize;
    SIZE_T i;

    if (!Device) return;
    for (i = 0; i < RTL_NUMBER_OF(Device->VbiosPartNumber); i++) Device->VbiosPartNumber[i] = L'\0';
    if (!Device->PhysicalDeviceObject || !AdapterString || !ChipType || !BiosString) return;

    status = IoOpenDeviceRegistryKey(Device->PhysicalDeviceObject,
        PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &key);
    if (!NT_SUCCESS(status)) {
        GuardLog("hwinfo: open driver key 0x%08X", (ULONG)status);
        return;
    }

    (void)WriteString(key, L"HardwareInformation.AdapterString", AdapterString);
    (void)WriteString(key, L"HardwareInformation.ChipType", ChipType);
    (void)WriteString(key, L"HardwareInformation.DacType", L"Internal");
    (void)WriteString(key, L"HardwareInformation.BiosString", BiosString);

    qwMemorySize = Device->VramLength;
    memorySize = qwMemorySize > MAXULONG ? MAXULONG : (ULONG)qwMemorySize;
    RtlInitUnicodeString(&valueName, L"HardwareInformation.MemorySize");
    (void)ZwSetValueKey(key, &valueName, 0, REG_DWORD, &memorySize, sizeof(memorySize));
    RtlInitUnicodeString(&valueName, L"HardwareInformation.qwMemorySize");
    (void)ZwSetValueKey(key, &valueName, 0, REG_QWORD, &qwMemorySize, sizeof(qwMemorySize));

    ZwClose(key);
    GuardLog("hwinfo: %S chip %S bios %S memory %llu", AdapterString, ChipType, BiosString, qwMemorySize);
}
#endif
