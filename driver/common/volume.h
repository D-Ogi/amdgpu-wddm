/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * The identity of a volume: one partition of a disk, as the firmware, the EFI stage and Windows name it.
 * Three users with one structure. The stage reads the identity from the device path of its volume
 * (tools/efi/tpm). The handoff record carries it to the Windows core (driver/tpm/handoff.h). The core and the
 * library of the installer find the volume again in Windows.
 *
 * A GPT partition is its partition GUID. An MBR partition is the 32-bit signature of its disk, the first LBA of
 * the partition and its number: these are the three that the firmware itself puts in the device path.
 *
 * volume.c is pure code without a C library: it builds for the stage, for the host tests and for user mode alike.
 * volume_win32.c, with volume_win32.h, is the Windows side of the contract.
 */
#ifndef BC250_VOLUME_H
#define BC250_VOLUME_H
#include <stddef.h>

#define BC250_VOLUME_NONE	0u	/* the device path names no partition of a layout that this code knows */
#define BC250_VOLUME_GPT	1u
#define BC250_VOLUME_MBR	2u

struct bc250_volume {
	unsigned char kind;		/* BC250_VOLUME_* */
	unsigned char guid[16];		/* GPT: the partition GUID */
	unsigned char signature[4];	/* MBR: the disk signature, in the byte order of the device path */
	unsigned long long start_lba;	/* MBR: the first LBA of the partition */
	unsigned number;		/* MBR: the number of the partition, from 1 */
};

/* Gives the identity of the volume that a device path names. The parser reads at most *bytes* and stops at the
 * end node of the path. The last hard drive node with a known layout wins: a logical partition of an MBR disk
 * has two, and the second one is the volume. Returns 1 with the identity in *out. Returns 0 with
 * BC250_VOLUME_NONE in *out when the path names none. */
int bc250_volume_from_device_path(const unsigned char *path, size_t bytes, struct bc250_volume *out);

/* The 16 bytes of the field "stage volume" of the handoff record, and back. The record tells GPT from MBR with
 * its flag TPM_HANDOFF_VOLUME_MBR (driver/tpm/handoff.h): mbr is 1 when that flag is set. A volume of no known
 * layout packs to 16 zero bytes, which unpack to BC250_VOLUME_NONE. */
void bc250_volume_pack(const struct bc250_volume *v, unsigned char out[16]);
void bc250_volume_unpack(int mbr, const unsigned char in[16], struct bc250_volume *out);

/* 1 when the two identities are of the same layout and name the same volume. */
int bc250_volume_equal(const struct bc250_volume *a, const struct bc250_volume *b);

/* A text for logs: the layout and the identity. The text ends with a null character in every case and is at most
 * cap - 1 characters long. */
void bc250_volume_text(const struct bc250_volume *v, char *out, size_t cap);

/* The Windows side of the contract is in volume_win32.h and volume_win32.c. */

#endif
