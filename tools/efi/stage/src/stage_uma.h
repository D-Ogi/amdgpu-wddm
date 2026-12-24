/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM */
/*
 * Pure-C BC-250 ABL extended-CMOS UMA split helper (ports 0x72/0x73, indices 0x90..0xAB).
 *
 * Reuses the driver's ABL block validator, double-read, atomic-ordered publish, and
 * restore logic (driver/shim/bc250_uma.c) behind injectable hardware and ESP backup
 * callbacks so 100% of safety gates, checksums, backup-before-write enforcement, and
 * rollback behavior are host-tested.
 */
#ifndef STAGE_UMA_H
#define STAGE_UMA_H
#include <stddef.h>
#include "bc250_uma.h"

#define STAGE_UMA_CMOS_INDEX_PORT	0x72u
#define STAGE_UMA_CMOS_DATA_PORT	0x73u
#define STAGE_UMA_CMOS_FIRST_INDEX	0x90u
#define STAGE_UMA_CMOS_LAST_INDEX	(STAGE_UMA_CMOS_FIRST_INDEX + BC250_UMA_BLOCK_BYTES - 1u)
#define STAGE_UMA_BLOCK_BYTES		BC250_UMA_BLOCK_BYTES
#define STAGE_UMA_VRAM_8GB		8192u
#define STAGE_UMA_VRAM_12GB		12288u
#define STAGE_UMA_BACKUP_NAME		"abl-cmos.bak"

enum stage_uma_state {
	STAGE_UMA_UNAVAILABLE = 0,	/* not BC-250, unqualified BIOS, or invalid/unstable ABL block */
	STAGE_UMA_READY = 1		/* valid BC-250 ABL block with 8192 or 12288 MiB VRAM */
};

enum stage_uma_reason {
	STAGE_UMA_REASON_OK = 0,
	STAGE_UMA_REASON_NOT_BC250 = 1,
	STAGE_UMA_REASON_UNQUALIFIED_BIOS = 2,
	STAGE_UMA_REASON_NO_CMOS_IO = 3,
	STAGE_UMA_REASON_CMOS_READ_FAIL = 4,
	STAGE_UMA_REASON_INVALID_BLOCK = 5,
	STAGE_UMA_REASON_UNSUPPORTED_VRAM = 6
};

enum stage_uma_op_status {
	STAGE_UMA_OP_OK = 0,		/* CMOS updated and double-read verified; warm reset required */
	STAGE_UMA_OP_NO_CHANGE = 1,	/* CMOS already matched target; zero writes performed */
	STAGE_UMA_OP_REFUSED = 2,	/* board unqualified, unavailable, or unsupported target */
	STAGE_UMA_OP_BACKUP_FAILED = 3,	/* ESP backup write/verify failed; zero CMOS writes */
	STAGE_UMA_OP_INVALID_BACKUP = 4,/* backup missing, corrupt, or timing bytes mismatched */
	STAGE_UMA_OP_WRITE_FAILED = 5	/* CMOS write or read-back failed (rollback attempted) */
};

/* Injectable hardware and ESP backup I/O callbacks. */
struct stage_uma_hw {
	void *ctx;
	int (*read_cmos)(void *ctx, unsigned char index, unsigned char *val);
	int (*write_cmos)(void *ctx, unsigned char index, unsigned char val);
	/* Returns 1 if exact 28-byte backup was read into out, 0 if absent or read error. */
	int (*read_backup)(void *ctx, unsigned char out[STAGE_UMA_BLOCK_BYTES]);
	/* Returns 1 if exact 28-byte backup was written and flushed to ESP, 0 on failure. */
	int (*write_backup)(void *ctx, const unsigned char data[STAGE_UMA_BLOCK_BYTES]);
};

struct stage_uma_info {
	enum stage_uma_state state;
	enum stage_uma_reason reason;	/* exact probe reason (STAGE_UMA_REASON_OK when READY) */
	int board_qualified;		/* 1 only when BC-250 PCI+SMBIOS + known BIOS qualification pass */
	unsigned bios_id;		/* qualified BIOS major version (e.g. 2, 3, 5), 0 if unknown */
	unsigned current_vram_mib;	/* 8192 or 12288 when READY, else 0 */
	unsigned observed_vram_mib;	/* parsed VRAM MiB from valid ABL block (even when unsupported) */
	int backup_present;		/* 1 when valid abl-cmos.bak exists and matches timing bytes */
	unsigned backup_vram_mib;	/* 8192 or 12288 when backup_present, else 0 */
	unsigned char raw_block[STAGE_UMA_BLOCK_BYTES];
	unsigned char backup_block[STAGE_UMA_BLOCK_BYTES];
};

/* Extracts the 16-bit LE VRAM size (MiB) from an ABL block. */
unsigned stage_uma_vram_mib(const unsigned char block[STAGE_UMA_BLOCK_BYTES]);

/* Probes BC-250 ABL CMOS and optional ESP backup.
 * STRICT SAFETY GATE: never touches CMOS when !board_qualified or bios_id == 0. */
void stage_uma_probe(const struct stage_uma_hw *hw, int board_qualified, unsigned bios_id,
		     struct stage_uma_info *info);

/* Writes target_vram_mib (8192 or 12288) to BC-250 extended CMOS.
 * Enforces ESP backup creation + verification before any CMOS write if no valid backup exists.
 * Returns STAGE_UMA_OP_OK when CMOS changed and double-read verified (caller must warm-reset). */
enum stage_uma_op_status stage_uma_set_vram(const struct stage_uma_hw *hw, struct stage_uma_info *info,
					    unsigned target_vram_mib);

/* Validates ESP abl-cmos.bak and restores it to BC-250 extended CMOS.
 * Returns STAGE_UMA_OP_OK when CMOS restored and verified (caller must warm-reset). */
enum stage_uma_op_status stage_uma_restore_backup(const struct stage_uma_hw *hw, struct stage_uma_info *info);

/* Real x86_64 UEFI freestanding port 0x72/0x73 callbacks (safe no-op stubs in hosted builds). */
int stage_uma_uefi_read_cmos(void *ctx, unsigned char index, unsigned char *val);
int stage_uma_uefi_write_cmos(void *ctx, unsigned char index, unsigned char val);

#endif
