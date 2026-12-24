/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* The first part of step 1 of the device admission (ADR 0022): which PCI function this driver may start, decided from
 * the text that Windows gives and before any access to the function. Pure C and WDK-free, so the host test runs the
 * same code.
 *
 * Two questions, in this order:
 *   1. Which function is it? Bc250PciIdentityParse reads the first hardware ID of the PCI bus driver, whose format
 *      Microsoft documents (identifiers-for-pci-devices.md): PCI\VEN_v(4)&DEV_d(4)&SUBSYS_s(4)n(4)&REV_r(2).
 *   2. May it start? Bc250DeviceAdmit needs a row of device_profile.h whose conditions hold, and a start procedure
 *      for the block versions of that row. A row alone does not admit: a known name is not a known chip.
 *
 * Each refusal has its own reason, so that a report names the missing thing. */
#ifndef BC250_DEVICE_ADMISSION_H
#define BC250_DEVICE_ADMISSION_H

#include "device_profile.h"

typedef enum _BC250_ADMISSION {
    BC250_ADMISSION_ADMITTED = 0,
    BC250_ADMISSION_NO_IDENTITY,       /* Windows gave no hardware ID in the documented PCI format */
    BC250_ADMISSION_NO_ROW,            /* the device table has no row for this vendor and device */
    BC250_ADMISSION_OTHER_BOARD,       /* rows exist, and none allows this subsystem or this revision */
    BC250_ADMISSION_NO_PROCEDURE,      /* a row exists, and no start procedure covers its block versions */
    BC250_ADMISSION_ANSWERS            /* no answer, but their number. device_admission.c has one name for each */
} BC250_ADMISSION;

/* The value of the upper-case or lower-case hexadecimal digit c, or 16 when it is none. */
static __inline unsigned Bc250HexDigit(unsigned c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10u;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10u;
    return 16u;
}

/* Reads name (upper-case ASCII) and then exactly digits hexadecimal characters from text at *at. A letter of the
 * text matches in both cases, because the documented format fixes none. 1 and *at behind the field, or 0. */
static __inline int Bc250HardwareIdField(const unsigned short* text, unsigned characters, unsigned* at,
                                         const char* name, unsigned digits, unsigned* value)
{
    unsigned i = *at, n, v = 0;
    for (; *name; name++, i++) {
        unsigned c = i < characters ? text[i] : 0u;
        if (c >= 'a' && c <= 'z') c = c - 'a' + 'A';
        if (c != (unsigned)(unsigned char)*name) return 0;
    }
    for (n = 0; n < digits; n++, i++) {
        unsigned digit = i < characters ? Bc250HexDigit(text[i]) : 16u;
        if (digit > 15u) return 0;
        v = v << 4 | digit;
    }
    *at = i;
    *value = v;
    return 1;
}

/* The identity in the first string of the hardware ID list. characters counts the characters that the list holds.
 * The first string is the most specific one, so it must have all four fields and nothing behind them: a shorter
 * string leaves the subsystem or the revision unknown, and an unknown value must never look like a zero. */
static __inline int Bc250PciIdentityParse(const unsigned short* text, unsigned characters,
                                          BC250_PCI_IDENTITY* out)
{
    BC250_PCI_IDENTITY id;
    unsigned at = 0;
    if (!text || !out) return 0;
    if (!Bc250HardwareIdField(text, characters, &at, "PCI\\VEN_", 4u, &id.Vendor) ||
        !Bc250HardwareIdField(text, characters, &at, "&DEV_", 4u, &id.Device) ||
        !Bc250HardwareIdField(text, characters, &at, "&SUBSYS_", 8u, &id.Subsystem) ||
        !Bc250HardwareIdField(text, characters, &at, "&REV_", 2u, &id.Revision)) return 0;
    if (at >= characters || text[at] != 0) return 0;
    *out = id;
    return 1;
}

/* The decision over one table. *row gets the admitted row, and NULL with every other answer. */
static __inline BC250_ADMISSION Bc250DeviceAdmitFrom(const BC250_DEVICE_PROFILE* rows, unsigned count,
                                                     const BC250_PCI_IDENTITY* id,
                                                     const BC250_DEVICE_PROFILE** row)
{
    const BC250_DEVICE_PROFILE* found;
    *row = 0;
    if (!id) return BC250_ADMISSION_NO_IDENTITY;
    if (!Bc250DeviceProfileLookup(rows, count, id->Vendor, id->Device)) return BC250_ADMISSION_NO_ROW;
    found = Bc250DeviceProfileMatch(rows, count, id);
    if (!found) return BC250_ADMISSION_OTHER_BOARD;
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    if (Bc250StartProcedureOf(found) == BC250_PROCEDURE_NONE &&
        !(found->InventoryOnly == 1u && found->Inventory == BC250_INVENTORY_TABLE))
        return BC250_ADMISSION_NO_PROCEDURE;
#else
    if (Bc250StartProcedureOf(found) == BC250_PROCEDURE_NONE) return BC250_ADMISSION_NO_PROCEDURE;
#endif
    *row = found;
    return BC250_ADMISSION_ADMITTED;
}

/* The decision over the table of this driver. */
static __inline BC250_ADMISSION Bc250DeviceAdmit(const BC250_PCI_IDENTITY* id, const BC250_DEVICE_PROFILE** row)
{
    return Bc250DeviceAdmitFrom(g_Bc250DeviceProfiles,
                                (unsigned)(sizeof(g_Bc250DeviceProfiles) / sizeof(g_Bc250DeviceProfiles[0])),
                                id, row);
}

#endif
