/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* For the host tests: the row of the device table for one PCI vendor and device. The driver takes a row only through
 * its admission (device_admission.h), which also compares the board, so it has no such function.
 *
 * Include it behind device_profile.h. A runner can put a changed copy of that header into the build. */
#ifndef BC250_TEST_DEVICE_ROWS_H
#define BC250_TEST_DEVICE_ROWS_H

static __inline const BC250_DEVICE_PROFILE* DeviceRow(unsigned vendor, unsigned device)
{
    return Bc250DeviceProfileLookup(g_Bc250DeviceProfiles,
                                    (unsigned)(sizeof(g_Bc250DeviceProfiles) / sizeof(g_Bc250DeviceProfiles[0])),
                                    vendor, device);
}

#endif
