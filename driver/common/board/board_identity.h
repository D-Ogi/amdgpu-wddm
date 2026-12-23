/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include <stddef.h>

typedef enum _BC250_BOARD_CLASS {
    BC250_BOARD_UNKNOWN = 0,
    BC250_BOARD_ASROCK_BC250 = 1,   /* 1002:13FE + subsys 1022:0000 + AMI P2/P3/P5 + ASRock AMD BC-250 */
    BC250_BOARD_PS5_OBERON = 2,     /* 1002:{13FC,13DB,13F9,13FA,13FB}, PCI header type 0 */
    BC250_BOARD_PS5_VIOLA = 3       /* 1002:{13DA,13DC}, PCI header type 0 */
} BC250_BOARD_CLASS;

/* Classifies the board from the 64-byte PCI config header and optional SMBIOS RSMB table.
 * Returns BC250_BOARD_ASROCK_BC250 only when full BoardIdentitySelect() succeeds.
 * Returns BC250_BOARD_PS5_OBERON / BC250_BOARD_PS5_VIOLA from PCI Vendor/Device + header type 0.
 * Sets *reason (if non-NULL): 0 on recognized board, 2 (BOARD) on PCI/board mismatch,
 * 3 (FIRMWARE) on BC-250 BIOS mismatch. */
BC250_BOARD_CLASS BoardIdentityClassify(const unsigned char* pci, size_t pciBytes,
                                        const unsigned char* rsmb, size_t rsmbBytes,
                                        unsigned* reason);

/* Returns 1 only for the documented BC-250 identities; reason is BOARD (2) or FIRMWARE (3). */
unsigned BoardIdentitySelect(const unsigned char* pci, size_t pciBytes,
                             const unsigned char* rsmb, size_t rsmbBytes, unsigned* reason);
/* The same rule without the PCI gate, for a caller that has no PCI configuration access (a TPM filter does not).
 * It checks the SMBIOS strings only: the BIOS entry and the baseboard entry, with the same comparisons. */
unsigned BoardIdentitySelectSmbios(const unsigned char* rsmb, size_t rsmbBytes, unsigned* reason);
/* Qualification only; caller must first accept BoardIdentitySelect. Failure zeros outputs. */
int BoardIdentityQualification(const unsigned char* rsmb, size_t bytes,
                               unsigned* biosId, unsigned char machineId[16]);
