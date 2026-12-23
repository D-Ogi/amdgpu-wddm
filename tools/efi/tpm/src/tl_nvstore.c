/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM */
/* Pre-OS atomic A/B persistent state store (tl_nvstore.h). */
#include <string.h>
#include "efl_sha256.h"
#include "tl_nvstore.h"

static void wipe_bytes(void *p, size_t n)
{
	volatile unsigned char *q = (volatile unsigned char *)p;
	size_t i;
	for (i = 0; i < n; i++) q[i] = 0;
}

void tl_nvstore_init(struct tl_nvstore *s, const unsigned char *key, int chosen_slot,
		     unsigned long long seq_a, unsigned long long seq_b,
		     const unsigned char *loaded_blob, size_t loaded_bytes)
{
	if (s == NULL) return;
	wipe_bytes(s, sizeof(*s));
	s->active_slot = (chosen_slot == 0 || chosen_slot == 1) ? chosen_slot : -1;
	s->seq_a = seq_a;
	s->seq_b = seq_b;
	s->active_seq = s->active_slot == 0 ? seq_a : (s->active_slot == 1 ? seq_b : 0u);
	if (key != NULL) {
		memcpy(s->key, key, sizeof(s->key));
		s->have_key = 1;
	}
	if (s->active_slot >= 0 && loaded_blob != NULL && loaded_bytes > 0) {
		efl_sha256(loaded_blob, loaded_bytes, s->committed_hash);
		s->have_committed = 1;
	}
}

int tl_nvstore_is_dirty(const struct tl_nvstore *s, const unsigned char *perm, size_t perm_bytes)
{
	unsigned char digest[32];
	if (s == NULL || perm == NULL || perm_bytes == 0) return 0;
	if (!s->have_committed) return 1;
	efl_sha256(perm, perm_bytes, digest);
	return memcmp(digest, s->committed_hash, sizeof(digest)) != 0;
}

enum tl_nvstore_status tl_nvstore_commit(struct tl_nvstore *s, const struct tl_nvstore_ops *ops,
					 const unsigned char *perm, size_t perm_bytes,
					 unsigned char *scratch, size_t scratch_cap,
					 int *written_slot, unsigned long long *written_seq)
{
	unsigned char digest[32], nonce[12];
	unsigned long long next_seq = 0;
	int target_slot;
	size_t sealed_bytes;
	int ok;

	if (s == NULL || ops == NULL || perm == NULL || perm_bytes == 0 || scratch == NULL)
		return TL_NVSTORE_ERROR;

	efl_sha256(perm, perm_bytes, digest);
	if (s->have_committed && memcmp(digest, s->committed_hash, sizeof(digest)) == 0)
		return TL_NVSTORE_CLEAN;

	if (!s->have_key) return TL_NVSTORE_NO_KEY;
	if (ops->random == NULL || ops->gcm == NULL || ops->write_slot == NULL)
		return TL_NVSTORE_ERROR;

	target_slot = tpm_statefile_next(s->active_slot, s->seq_a, s->seq_b, &next_seq);
	if (!ops->random(ops->ctx, nonce, sizeof(nonce))) {
		wipe_bytes(nonce, sizeof(nonce));
		return TL_NVSTORE_ERROR;
	}
	sealed_bytes = tpm_statefile_write(scratch, scratch_cap, next_seq, nonce, s->key, perm, perm_bytes, ops->gcm);
	wipe_bytes(nonce, sizeof(nonce));
	if (sealed_bytes == 0) return TL_NVSTORE_ERROR;

	ok = ops->write_slot(ops->ctx, target_slot, scratch, sealed_bytes);
	wipe_bytes(scratch, sealed_bytes);
	if (!ok) return TL_NVSTORE_ERROR;

	s->active_slot = target_slot;
	if (target_slot == 0) s->seq_a = next_seq;
	else s->seq_b = next_seq;
	s->active_seq = next_seq;
	memcpy(s->committed_hash, digest, sizeof(digest));
	s->have_committed = 1;
	if (written_slot != NULL) *written_slot = target_slot;
	if (written_seq != NULL) *written_seq = next_seq;
	return TL_NVSTORE_WRITTEN;
}

void tl_nvstore_wipe(struct tl_nvstore *s)
{
	if (s != NULL) wipe_bytes(s, sizeof(*s));
}
