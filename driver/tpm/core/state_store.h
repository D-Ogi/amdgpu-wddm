/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM */
/* The protected, handle-relative store for the user-mode TPM state. */
#ifndef BC250_TPM_STATE_STORE_H
#define BC250_TPM_STATE_STORE_H

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

/* Every component from the volume root through the state directory stays open without delete sharing. */
struct tpm_state_store {
	HANDLE directories[MAX_PATH];
	unsigned directory_count;
};

/* Opens %ProgramData% one component at a time, then creates or opens BC250\tpm. Existing components must be owned
 * by SYSTEM or by the Administrators group, the default owner of what SYSTEM creates. The legacy BC250 parent DACL is repaired, while an existing tpm leaf must already have the exact
 * protected SYSTEM/Administrators DACL. A non-directory, reparse point, or lower-trust owner fails closed. */
DWORD tpm_state_store_open(struct tpm_state_store *store);
void tpm_state_store_close(struct tpm_state_store *store);

/* Blob names are single ASCII path components. All operations resolve them relative to the retained tpm handle. */
DWORD tpm_state_store_load(struct tpm_state_store *store, const char *name, unsigned char **data, DWORD *bytes);
DWORD tpm_state_store_save(struct tpm_state_store *store, const char *name, const unsigned char *data, DWORD bytes);
DWORD tpm_state_store_delete(struct tpm_state_store *store, const char *name, BOOL must_exist);

/* Opens core.log for append relative to the same retained directory. The caller owns the returned handle. */
DWORD tpm_state_store_open_log(struct tpm_state_store *store, HANDLE *handle);

#endif
