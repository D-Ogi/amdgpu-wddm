/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The first part of step 1 of the device admission (ADR 0022): the kernel side of device_admission.h. It asks Windows
// for the hardware IDs of the device object and decides. No configuration read, no mapping and no other access to the function.
#include "bc250kmd.h"
#include <initguid.h>
#include <devpkey.h>
#include "device_admission.h"

// The list holds at most six strings of the PCI format (identifiers-for-pci-devices.md), each below 64 characters.
#define ADMISSION_ID_CHARACTERS 512

NTSTATUS DeviceAdmit(PDEVICE_OBJECT PhysicalDeviceObject, const BC250_DEVICE_PROFILE** Row, PCWSTR* Refusal)
{
    static const PCWSTR reasons[] = { NULL, L"HardwareIdFormat", L"DeviceRow", L"DeviceRowBoard", L"StartProcedure" };
    C_ASSERT(RTL_NUMBER_OF(reasons) == BC250_ADMISSION_ANSWERS);
    BC250_PCI_IDENTITY id;
    DEVPROPTYPE type = 0;
    BC250_ADMISSION answer;
    ULONG bytes = 0;
    WCHAR* ids;
    NTSTATUS status;

    *Row = NULL;
    *Refusal = L"DeviceAdmit";
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !PhysicalDeviceObject) return STATUS_INVALID_DEVICE_STATE;
    *Refusal = L"ExAllocatePool2";
    ids = (WCHAR*)ExAllocatePool2(POOL_FLAG_PAGED, ADMISSION_ID_CHARACTERS * sizeof(WCHAR), BC250_TAG);
    if (!ids) return STATUS_INSUFFICIENT_RESOURCES;
    *Refusal = L"HardwareIds";
    status = IoGetDevicePropertyData(PhysicalDeviceObject, &DEVPKEY_Device_HardwareIds, LOCALE_NEUTRAL, 0,
                                     ADMISSION_ID_CHARACTERS * sizeof(WCHAR), ids, &bytes, &type);
    if (NT_SUCCESS(status) && (type != DEVPROP_TYPE_STRING_LIST || bytes > ADMISSION_ID_CHARACTERS * sizeof(WCHAR)))
        status = STATUS_DEVICE_CONFIGURATION_ERROR;
    if (NT_SUCCESS(status)) {
        answer = Bc250DeviceAdmit(Bc250PciIdentityParse(ids, bytes / sizeof(WCHAR), &id) ? &id : NULL, Row);
        *Refusal = reasons[answer];
        if (answer != BC250_ADMISSION_ADMITTED) status = STATUS_NOT_SUPPORTED;
        if (answer == BC250_ADMISSION_NO_IDENTITY)
            GuardLog("admission: no PCI hardware ID, refused before any access");
        else
            GuardLog("admission: PCI %04X:%04X subsystem %08X revision %02X, %ws", id.Vendor, id.Device, id.Subsystem,
                     id.Revision, answer == BC250_ADMISSION_ADMITTED ? L"admitted" : reasons[answer]);
    }
    ExFreePoolWithTag(ids, BC250_TAG);
    return status;
}
