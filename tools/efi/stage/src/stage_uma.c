/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM */
/* Pure-C BC-250 ABL extended-CMOS UMA split helper (stage_uma.h). */
#include <stddef.h>
#include <string.h>
#include "stage_uma.h"

static int is_supported_vram(unsigned mib)
{
	return mib == STAGE_UMA_VRAM_8GB || mib == STAGE_UMA_VRAM_12GB;
}

unsigned stage_uma_vram_mib(const unsigned char block[STAGE_UMA_BLOCK_BYTES])
{
	if (block == NULL) return 0u;
	return (unsigned)block[26] | ((unsigned)block[27] << 8);
}

static int cmos_io_read(void *ctx, unsigned int offset, unsigned char *value)
{
	const struct stage_uma_hw *hw = (const struct stage_uma_hw *)ctx;
	unsigned char idx;
	if (hw == NULL || hw->read_cmos == NULL || value == NULL || offset >= STAGE_UMA_BLOCK_BYTES)
		return 0;
	*value = 0;
	idx = (unsigned char)(STAGE_UMA_CMOS_FIRST_INDEX + offset);
	return hw->read_cmos(hw->ctx, idx, value) ? 1 : 0;
}

static int cmos_io_write(void *ctx, unsigned int offset, unsigned char value)
{
	const struct stage_uma_hw *hw = (const struct stage_uma_hw *)ctx;
	unsigned char idx;
	if (hw == NULL || hw->write_cmos == NULL || offset >= STAGE_UMA_BLOCK_BYTES)
		return 0;
	/* Defense in depth: timing bytes 6..25 are never writable. */
	if (offset >= 6u && offset != 26u && offset != 27u)
		return 0;
	idx = (unsigned char)(STAGE_UMA_CMOS_FIRST_INDEX + offset);
	return hw->write_cmos(hw->ctx, idx, value) ? 1 : 0;
}

static void make_bc250_io(const struct stage_uma_hw *hw, struct bc250_uma_io *io)
{
	io->context = (void *)hw;
	io->read = cmos_io_read;
	io->write = cmos_io_write;
}

static int backup_matches_board(const unsigned char raw[STAGE_UMA_BLOCK_BYTES],
				const unsigned char bak[STAGE_UMA_BLOCK_BYTES])
{
	unsigned vram;
	if (!bc250_uma_validate(bak)) return 0;
	vram = stage_uma_vram_mib(bak);
	if (!is_supported_vram(vram)) return 0;
	/* Timing bytes 6..25 must match this board's observed ABL block. */
	if (memcmp(raw + 6, bak + 6, 20u) != 0) return 0;
	return 1;
}

void stage_uma_probe(const struct stage_uma_hw *hw, int board_qualified, unsigned bios_id,
		     struct stage_uma_info *info)
{
	struct bc250_uma_io io;
	unsigned char block[STAGE_UMA_BLOCK_BYTES];
	unsigned char bak[STAGE_UMA_BLOCK_BYTES];
	unsigned vram;

	if (info == NULL) return;
	memset(info, 0, sizeof(*info));
	info->state = STAGE_UMA_UNAVAILABLE;
	info->bios_id = bios_id;

	/* STRICT SAFETY GATE: never touch CMOS ports unless BC-250 + known BIOS qualified. */
	if (!board_qualified) {
		info->reason = STAGE_UMA_REASON_NOT_BC250;
		return;
	}
	if (bios_id == 0u) {
		info->reason = STAGE_UMA_REASON_UNQUALIFIED_BIOS;
		return;
	}
	info->board_qualified = 1;
	if (hw == NULL || hw->read_cmos == NULL) {
		info->reason = STAGE_UMA_REASON_NO_CMOS_IO;
		return;
	}

	make_bc250_io(hw, &io);
	if (bc250_uma_read(&io, block) != BC250_UMA_OK) {
		info->reason = STAGE_UMA_REASON_CMOS_READ_FAIL;
		return;
	}
	if (!bc250_uma_validate(block)) {
		info->reason = STAGE_UMA_REASON_INVALID_BLOCK;
		return;
	}
	vram = stage_uma_vram_mib(block);
	info->observed_vram_mib = vram;
	if (!is_supported_vram(vram)) {
		info->reason = STAGE_UMA_REASON_UNSUPPORTED_VRAM;
		return;
	}

	info->state = STAGE_UMA_READY;
	info->reason = STAGE_UMA_REASON_OK;
	info->current_vram_mib = vram;
	memcpy(info->raw_block, block, STAGE_UMA_BLOCK_BYTES);

	if (hw->read_backup != NULL && hw->read_backup(hw->ctx, bak) && backup_matches_board(block, bak)) {
		info->backup_present = 1;
		info->backup_vram_mib = stage_uma_vram_mib(bak);
		memcpy(info->backup_block, bak, STAGE_UMA_BLOCK_BYTES);
	}
}

enum stage_uma_op_status stage_uma_set_vram(const struct stage_uma_hw *hw, struct stage_uma_info *info,
					    unsigned target_vram_mib)
{
	struct bc250_uma_io io;
	struct bc250_uma_result res;
	unsigned char existing_bak[STAGE_UMA_BLOCK_BYTES];
	unsigned char verified[STAGE_UMA_BLOCK_BYTES];
	int have_valid_backup = 0;
	int status;

	if (hw == NULL || info == NULL || !info->board_qualified || info->bios_id == 0u ||
	    info->state != STAGE_UMA_READY || hw->read_cmos == NULL || hw->write_cmos == NULL)
		return STAGE_UMA_OP_REFUSED;
	if (!is_supported_vram(target_vram_mib) || !bc250_uma_validate(info->raw_block))
		return STAGE_UMA_OP_REFUSED;
	if (target_vram_mib == info->current_vram_mib)
		return STAGE_UMA_OP_NO_CHANGE;

	/* Check if a valid original ESP backup already exists so we never overwrite it. */
	if (hw->read_backup != NULL && hw->read_backup(hw->ctx, existing_bak) &&
	    backup_matches_board(info->raw_block, existing_bak)) {
		have_valid_backup = 1;
		info->backup_present = 1;
		info->backup_vram_mib = stage_uma_vram_mib(existing_bak);
		memcpy(info->backup_block, existing_bak, STAGE_UMA_BLOCK_BYTES);
	}

	/* Backup-before-write enforcement: refuse CMOS write if ESP backup fails or does not read back. */
	if (!have_valid_backup) {
		if (hw->write_backup == NULL)
			return STAGE_UMA_OP_BACKUP_FAILED;
		if (!hw->write_backup(hw->ctx, info->raw_block))
			return STAGE_UMA_OP_BACKUP_FAILED;
		if (hw->read_backup != NULL) {
			unsigned char check_bak[STAGE_UMA_BLOCK_BYTES];
			if (!hw->read_backup(hw->ctx, check_bak) ||
			    memcmp(check_bak, info->raw_block, STAGE_UMA_BLOCK_BYTES) != 0)
				return STAGE_UMA_OP_BACKUP_FAILED;
		}
		info->backup_present = 1;
		info->backup_vram_mib = info->current_vram_mib;
		memcpy(info->backup_block, info->raw_block, STAGE_UMA_BLOCK_BYTES);
	}

	make_bc250_io(hw, &io);
	memset(&res, 0, sizeof(res));
	status = bc250_uma_apply(&io, info->raw_block, target_vram_mib, &res);
	if (status == BC250_UMA_NO_CHANGE)
		return STAGE_UMA_OP_NO_CHANGE;
	if (status != BC250_UMA_OK)
		return STAGE_UMA_OP_WRITE_FAILED;

	/* Re-read double-checked block and confirm target VRAM size. */
	if (bc250_uma_read(&io, verified) != BC250_UMA_OK || !bc250_uma_validate(verified) ||
	    stage_uma_vram_mib(verified) != target_vram_mib)
		return STAGE_UMA_OP_WRITE_FAILED;

	memcpy(info->raw_block, verified, STAGE_UMA_BLOCK_BYTES);
	info->current_vram_mib = target_vram_mib;
	return STAGE_UMA_OP_OK;
}

enum stage_uma_op_status stage_uma_restore_backup(const struct stage_uma_hw *hw, struct stage_uma_info *info)
{
	struct bc250_uma_io io;
	struct bc250_uma_result res;
	unsigned char bak[STAGE_UMA_BLOCK_BYTES];
	unsigned char verified[STAGE_UMA_BLOCK_BYTES];
	unsigned bak_vram;
	int status;

	if (hw == NULL || info == NULL || !info->board_qualified || info->bios_id == 0u ||
	    info->state != STAGE_UMA_READY || hw->read_cmos == NULL || hw->write_cmos == NULL)
		return STAGE_UMA_OP_REFUSED;
	if (hw->read_backup == NULL || !hw->read_backup(hw->ctx, bak))
		return STAGE_UMA_OP_INVALID_BACKUP;
	if (!backup_matches_board(info->raw_block, bak))
		return STAGE_UMA_OP_INVALID_BACKUP;

	bak_vram = stage_uma_vram_mib(bak);
	make_bc250_io(hw, &io);
	memset(&res, 0, sizeof(res));
	status = bc250_uma_restore(&io, info->raw_block, bak, &res);
	if (status == BC250_UMA_NO_CHANGE)
		return STAGE_UMA_OP_NO_CHANGE;
	if (status != BC250_UMA_OK)
		return STAGE_UMA_OP_WRITE_FAILED;

	if (bc250_uma_read(&io, verified) != BC250_UMA_OK ||
	    memcmp(verified, bak, STAGE_UMA_BLOCK_BYTES) != 0)
		return STAGE_UMA_OP_WRITE_FAILED;

	memcpy(info->raw_block, verified, STAGE_UMA_BLOCK_BYTES);
	info->current_vram_mib = bak_vram;
	info->backup_present = 1;
	info->backup_vram_mib = bak_vram;
	memcpy(info->backup_block, bak, STAGE_UMA_BLOCK_BYTES);
	return STAGE_UMA_OP_OK;
}

int stage_uma_uefi_read_cmos(void *ctx, unsigned char index, unsigned char *val)
{
	(void)ctx;
	if (val == NULL || index < STAGE_UMA_CMOS_FIRST_INDEX || index > STAGE_UMA_CMOS_LAST_INDEX)
		return 0;
	*val = 0;
#if defined(__x86_64__) && (!defined(__STDC_HOSTED__) || __STDC_HOSTED__ == 0)
	{
		unsigned char v = 0;
		__asm__ __volatile__("outb %0, %1"
				     :
				     : "a"(index), "Nd"((unsigned short)STAGE_UMA_CMOS_INDEX_PORT));
		__asm__ __volatile__("inb %1, %0"
				     : "=a"(v)
				     : "Nd"((unsigned short)STAGE_UMA_CMOS_DATA_PORT));
		*val = v;
		return 1;
	}
#else
	return 0;
#endif
}

int stage_uma_uefi_write_cmos(void *ctx, unsigned char index, unsigned char val)
{
	unsigned offset;
	(void)ctx;
	if (index < STAGE_UMA_CMOS_FIRST_INDEX || index > STAGE_UMA_CMOS_LAST_INDEX)
		return 0;
	offset = (unsigned)(index - STAGE_UMA_CMOS_FIRST_INDEX);
	if (offset >= 6u && offset != 26u && offset != 27u)
		return 0;
#if defined(__x86_64__) && (!defined(__STDC_HOSTED__) || __STDC_HOSTED__ == 0)
	__asm__ __volatile__("outb %0, %1"
			     :
			     : "a"(index), "Nd"((unsigned short)STAGE_UMA_CMOS_INDEX_PORT));
	__asm__ __volatile__("outb %0, %1"
			     :
			     : "a"(val), "Nd"((unsigned short)STAGE_UMA_CMOS_DATA_PORT));
	return 1;
#else
	(void)val;
	return 0;
#endif
}
