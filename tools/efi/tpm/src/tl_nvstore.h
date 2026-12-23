/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM */
/*
 * Pre-OS atomic A/B persistent state store for the BC-250 TPM (docs/design/tpm-preos.md).
 *
 * Tracks the active A/B state-file slot on the EFI system partition, its sequence number, and the
 * SHA-256 digest of the permanent libtpms blob currently committed on disk. When pre-OS activity
 * (new TPM manufacture, PCR_Allocate, Boot Manager / BitLocker / Linux bootloader NV writes)
 * changes the permanent blob, tl_nvstore_commit seals the new blob with AES-256-GCM and writes
 * only the inactive slot with sequence + 1. When the permanent blob is unchanged, no disk write
 * occurs. On any I/O or seal error, the active slot and its metadata remain untouched.
 *
 * Pure code: all cryptography, randomness and storage I/O come through struct tl_nvstore_ops.
 */
#ifndef TL_NVSTORE_H
#define TL_NVSTORE_H
#include <stddef.h>
#include "statefile.h"

enum tl_nvstore_status {
	TL_NVSTORE_CLEAN = 0,	/* permanent blob matches committed hash: disk write skipped */
	TL_NVSTORE_WRITTEN = 1,	/* inactive slot written, flushed, and promoted */
	TL_NVSTORE_NO_KEY = 2,	/* no board key available to seal the state file */
	TL_NVSTORE_ERROR = 3	/* invalid input, entropy/seal failure, or write error; active slot kept */
};

struct tl_nvstore_ops {
	/* Generates n random bytes for the 96-bit GCM nonce. Returns 1 on success. */
	int (*random)(void *ctx, unsigned char *out, size_t n);
	/* AES-256-GCM callback in the contract of tpm_statefile_gcm. */
	tpm_statefile_gcm gcm;
	/* Writes and flushes data[0..bytes-1] to slot (0 = state-a.bin, 1 = state-b.bin).
	 * Must never modify the other slot. Returns 1 on success, 0 on failure. */
	int (*write_slot)(void *ctx, int slot, const unsigned char *data, size_t bytes);
	void *ctx;
};

struct tl_nvstore {
	int have_key;
	unsigned char key[32];
	int active_slot;			/* -1: none on disk, 0: state-a.bin, 1: state-b.bin */
	unsigned long long seq_a;
	unsigned long long seq_b;
	unsigned long long active_seq;		/* 0 when no state file is on disk yet */
	int have_committed;
	unsigned char committed_hash[32];	/* SHA-256 of the permanent blob on active_slot */
};

/* Initializes the store from the state loaded at startup.
 * key may be NULL when the SMBIOS table gave no board key (commits then return TL_NVSTORE_NO_KEY).
 * chosen_slot is the result of tpm_statefile_choose (-1, 0, or 1). */
void tl_nvstore_init(struct tl_nvstore *s, const unsigned char *key, int chosen_slot,
		     unsigned long long seq_a, unsigned long long seq_b,
		     const unsigned char *loaded_blob, size_t loaded_bytes);

/* 1 when perm differs from the committed on-disk state (or no state has been committed yet), 0 when clean. */
int tl_nvstore_is_dirty(const struct tl_nvstore *s, const unsigned char *perm, size_t perm_bytes);

/* Commits perm to the inactive A/B slot if dirty.
 * scratch must hold at least TPM_STATEFILE_HEADER_BYTES + perm_bytes + TPM_STATEFILE_TAG_BYTES bytes.
 * On TL_NVSTORE_WRITTEN, updates active_slot, seq_a/seq_b, active_seq, committed_hash, and sets
 * *written_slot / *written_seq (when non-NULL). On failure, active_slot and metadata are unchanged. */
enum tl_nvstore_status tl_nvstore_commit(struct tl_nvstore *s, const struct tl_nvstore_ops *ops,
					 const unsigned char *perm, size_t perm_bytes,
					 unsigned char *scratch, size_t scratch_cap,
					 int *written_slot, unsigned long long *written_seq);

/* Volatile-zeroes key material and metadata in *s. */
void tl_nvstore_wipe(struct tl_nvstore *s);

#endif
