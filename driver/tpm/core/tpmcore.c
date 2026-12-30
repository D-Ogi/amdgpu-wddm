/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM */
/* The TPM 2.0 core of the servicer. The contract is in tpmcore.h. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include "libtpms/tpm_library.h"
#include "libtpms/tpm_error.h"
#include "libtpms/tpm_nvfilename.h"
#include "tpmcore.h"
#include "state_store.h"

#define TPM_RC_INITIALIZE	0x100u	/* TPM2_Startup after a successful one: the TPM already runs */

static struct tpm_state_store *g_store;
static void (*g_on_permanent)(const unsigned char *blob, unsigned bytes);

void tpmcore_on_permanent(void (*fn)(const unsigned char *blob, unsigned bytes)) { g_on_permanent = fn; }

static TPM_RESULT nv_init(void) { return TPM_SUCCESS; }

/* libtpms frees the buffer with free(); it links into this image with the same C runtime. */
static TPM_RESULT nv_load(unsigned char **data, uint32_t *length, uint32_t tpm_number, const char *name)
{
	DWORD bytes = 0;
	DWORD error;

	(void)tpm_number;
	*data = NULL;
	*length = 0;
	error = tpm_state_store_load(g_store, name, data, &bytes);
	if (error == ERROR_FILE_NOT_FOUND) return TPM_RETRY;	/* manufacture a new TPM */
	if (error != ERROR_SUCCESS) return TPM_FAIL;
	*length = bytes;
	return TPM_SUCCESS;
}

/* Write to name.tmp, flush, then replace: a power cut leaves the old blob or the new one, never half of one. */
static TPM_RESULT nv_store(const unsigned char *data, uint32_t length, uint32_t tpm_number, const char *name)
{
	(void)tpm_number;
	if (tpm_state_store_save(g_store, name, data, length) != ERROR_SUCCESS) return TPM_FAIL;
	if (g_on_permanent != NULL && strcmp(name, TPM_PERMANENT_ALL_NAME) == 0) g_on_permanent(data, length);
	return TPM_SUCCESS;
}

static TPM_RESULT nv_delete(uint32_t tpm_number, const char *name, TPM_BOOL must_exist)
{
	(void)tpm_number;
	return tpm_state_store_delete(g_store, name, must_exist) == ERROR_SUCCESS ? TPM_SUCCESS : TPM_FAIL;
}

static TPM_RESULT io_init(void) { return TPM_SUCCESS; }

/* Every command arrives through the locality 0 page (crb.h). */
static TPM_RESULT io_locality(TPM_MODIFIER_INDICATOR *locality, uint32_t tpm_number)
{
	(void)tpm_number;
	*locality = 0;
	return TPM_SUCCESS;
}

/* No physical presence signal exists on this platform. */
static TPM_RESULT io_presence(TPM_BOOL *present, uint32_t tpm_number)
{
	(void)tpm_number;
	*present = FALSE;
	return TPM_SUCCESS;
}

static unsigned be32(const unsigned char *p)
{
	return ((unsigned)p[0] << 24) | ((unsigned)p[1] << 16) | ((unsigned)p[2] << 8) | (unsigned)p[3];
}

/* The steps before _TPM_Init that both starts share. */
static TPM_RESULT prepare(struct tpm_state_store *store, unsigned max_buffer)
{
	static struct libtpms_callbacks cb = {
		sizeof(struct libtpms_callbacks), nv_init, nv_load, nv_store, nv_delete, io_init, io_locality, io_presence,
	};
	uint32_t min_size = 0, max_size = 0;
	TPM_RESULT r;

	if (store == NULL) return TPM_FAIL;
	g_store = store;
	/* First: a change of the TPM version clears the cached states of libtpms. */
	r = TPMLIB_ChooseTPMVersion(TPMLIB_TPM_VERSION_2);
	if (r != TPM_SUCCESS) return r;
	r = TPMLIB_RegisterCallbacks(&cb);
	if (r != TPM_SUCCESS) return r;
	return TPMLIB_SetBufferSize(max_buffer, &min_size, &max_size) == max_buffer ? TPM_SUCCESS : TPM_FAIL;
}

unsigned tpmcore_resume(struct tpm_state_store *store, unsigned max_buffer, const unsigned char *permanent,
			unsigned permanent_bytes, const unsigned char *volatile_state, unsigned volatile_bytes)
{
	TPM_RESULT r = prepare(store, max_buffer);
	if (r != TPM_SUCCESS) return r;
	/* The permanent state first: TPMLIB_SetState(VOLATILE) reads the permanent state to check the volatile one.
	 * TPMLIB_MainInit then takes both from the cache instead of nv_load, and the TPM runs on without Startup. */
	r = TPMLIB_SetState(TPMLIB_STATE_PERMANENT, permanent, permanent_bytes);
	if (r == TPM_SUCCESS) r = TPMLIB_SetState(TPMLIB_STATE_VOLATILE, volatile_state, volatile_bytes);
	if (r == TPM_SUCCESS) r = TPMLIB_MainInit();
	return r;
}

unsigned tpmcore_start(struct tpm_state_store *store, unsigned max_buffer)
{
	/* TPM2_Startup(TPM_SU_CLEAR): the platform's duty at every TPM reset, which a start of this core is. */
	static const unsigned char startup[12] = {0x80, 0x01, 0x00, 0x00, 0x00, 0x0C, 0x00, 0x00, 0x01, 0x44, 0x00, 0x00};
	unsigned char rsp[16];
	TPM_RESULT r;
	size_t n;

	r = prepare(store, max_buffer);
	if (r != TPM_SUCCESS) return r;
	r = TPMLIB_MainInit();
	if (r != TPM_SUCCESS) return r;
	n = tpmcore_process(startup, sizeof(startup), rsp, sizeof(rsp));
	if (n < 10) return TPM_FAIL;
	r = be32(rsp + 6);
	return (r == 0 || r == TPM_RC_INITIALIZE) ? 0 : r;
}

size_t tpmcore_process(const unsigned char *command, size_t command_bytes, unsigned char *response, size_t capacity)
{
	unsigned char *out = NULL;
	uint32_t out_bytes = 0, out_cap = 0;
	unsigned char *in;
	size_t n = 0;

	/* TPMLIB_Process takes a non-const buffer; give it a copy so the caller's command stays as it was. */
	in = (unsigned char *)malloc(command_bytes);
	if (in == NULL) return 0;
	memcpy(in, command, command_bytes);
	if (TPMLIB_Process(&out, &out_bytes, &out_cap, in, (uint32_t)command_bytes) == TPM_SUCCESS && out != NULL &&
	    out_bytes >= 10 && out_bytes <= capacity) {
		memcpy(response, out, out_bytes);
		n = out_bytes;
	}
	free(in);
	free(out);
	return n;
}

void tpmcore_stop(void)
{
	/* TPM2_Shutdown(TPM_SU_CLEAR): the next start is a TPM2_Startup(CLEAR) in any case, and an orderly shutdown
	 * keeps the dictionary-attack logic from counting every service stop as an unorderly one. If tpm.sys sent
	 * its own shutdown already, the answer is an error code and nothing changes. */
	static const unsigned char shutdown[12] = {0x80, 0x01, 0x00, 0x00, 0x00, 0x0C, 0x00, 0x00, 0x01, 0x45, 0x00, 0x00};
	unsigned char rsp[16];
	(void)tpmcore_process(shutdown, sizeof(shutdown), rsp, sizeof(rsp));
	TPMLIB_Terminate();
	g_store = NULL;
}
