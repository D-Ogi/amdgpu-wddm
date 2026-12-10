/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * The TPM 2.0 commands that the pre-OS TPM sends itself, and the parse of their answers. The byte layout is that of
 * TPM 2.0 Library Part 3 (Commands), with the constants of edk2 MdePkg/Include/IndustryStandard/Tpm20.h (fetched
 * 2026-11-14); no code is copied. All values on the wire are big-endian.
 *
 * Pure code. Each builder writes into out and returns the command size, 0 when out is too small. Each parser
 * returns the TPM response code (0 = success) or TL_TPM2_MALFORMED.
 */
#ifndef TL_TPM2_H
#define TL_TPM2_H
#include <stddef.h>

#define TL_TPM2_MALFORMED	0xFFFFFFFFu
#define TL_TPM2_SHA256_BYTES	32u
#define TL_TPM2_PCRS		24u

#define TL_TPM_SU_CLEAR		0x0000u
#define TL_TPM_SU_STATE		0x0001u
#define TL_TPM_RC_INITIALIZE	0x0100u		/* TPM2_Startup when the TPM already runs */
#define TL_TPM_RC_VALUE		0x0184u		/* TPM_RCS_VALUE + RC_Startup_startupType (no saved STATE) */

size_t tl_tpm2_startup(unsigned char *out, size_t cap, unsigned startup_type);
size_t tl_tpm2_shutdown(unsigned char *out, size_t cap, unsigned shutdown_type);

enum tl_startup_mode {
	TL_STARTUP_FAILED = 0,
	TL_STARTUP_CLEAR = 1,
	TL_STARTUP_STATE = 2
};

struct tl_startup_result {
	enum tl_startup_mode mode;
	unsigned state_rc;	/* response code of Startup(STATE) if attempted, else 0 */
	unsigned clear_rc;	/* response code of Startup(CLEAR) if attempted, else 0 */
	int tried_state;	/* 1 when Startup(STATE) was attempted */
	int fallback_clear;	/* 1 when Startup(STATE) failed and Startup(CLEAR) succeeded */
};

/* Sends one complete TPM 2.0 command buffer and returns its TPM response code (0 = success). */
typedef unsigned (*tl_tpm2_send_fn)(void *ctx, const unsigned char *cmd, size_t cmd_bytes);

/* Runs TPM2_Startup for pre-OS boot.
 * When try_state is non-zero (loaded persistent state), attempts TPM2_Startup(TPM_SU_STATE) first to
 * restore an orderly S4/Fast Startup saved state. On any non-zero response (such as TPM_RC_VALUE after
 * Shutdown(CLEAR)/unorderly shutdown, TPM_RC_NV_UNINITIALIZED, or TPM_RC_INITIALIZE), falls back cleanly
 * to TPM2_Startup(TPM_SU_CLEAR). When try_state is 0, sends TPM2_Startup(TPM_SU_CLEAR) directly. */
enum tl_startup_mode tl_tpm2_run_startup(tl_tpm2_send_fn send_fn, void *ctx, int try_state,
					 struct tl_startup_result *out);

/* TPM2_PCR_Extend of one PCR in the SHA-256 bank, with an empty password session for the platform-less PCR auth
 * (TPM_RS_PW). */
size_t tl_tpm2_pcr_extend(unsigned char *out, size_t cap, unsigned pcr, const unsigned char digest[TL_TPM2_SHA256_BYTES]);

/* TPM2_PCR_Read of up to 8 PCRs of the SHA-256 bank, first .. first + count - 1. */
size_t tl_tpm2_pcr_read(unsigned char *out, size_t cap, unsigned first, unsigned count);
/* Copies the digests into pcrs[first ..]; *got is the number read. */
unsigned tl_tpm2_pcr_read_answer(const unsigned char *rsp, size_t bytes, unsigned first,
				 unsigned char pcrs[TL_TPM2_PCRS][TL_TPM2_SHA256_BYTES], unsigned *got);

/* TPM2_GetCapability(TPM_CAP_PCRS): the allocated banks. */
size_t tl_tpm2_get_pcrs(unsigned char *out, size_t cap);
/* *sha256_only = 1 when SHA-256 is the only bank with selected PCRs; *sha256_full = 1 when SHA-256 selects all
 * 24 PCRs. */
unsigned tl_tpm2_get_pcrs_answer(const unsigned char *rsp, size_t bytes, int *sha256_only, int *sha256_full);
/* The TPM_ALG_ID of each bank in the same answer, in its order. TL_TPM2_MALFORMED also when more than capacity. */
unsigned tl_tpm2_get_pcrs_banks(const unsigned char *rsp, size_t bytes, unsigned *banks, unsigned capacity, unsigned *count);

/* TPM2_PCR_Allocate with platform auth (empty password): SHA-256 with all 24 PCRs, every other bank of the list
 * with none. It takes effect at the next TPM reset (TPM 2.0 Part 3, section 22.5). */
size_t tl_tpm2_pcr_allocate_sha256(unsigned char *out, size_t cap, const unsigned *other_banks, unsigned other_count);
unsigned tl_tpm2_pcr_allocate_answer(const unsigned char *rsp, size_t bytes, int *allocation_success);

/* TPM2_GetCapability(TPM_CAP_TPM_PROPERTIES) of one property, for example TL_TPM_PT_MANUFACTURER. */
#define TL_TPM_PT_MANUFACTURER	0x00000105u	/* PT_FIXED + 5 */
size_t tl_tpm2_get_property(unsigned char *out, size_t cap, unsigned long property);
unsigned tl_tpm2_get_property_answer(const unsigned char *rsp, size_t bytes, unsigned long property, unsigned long *value);

/* The response code of any answer: 0 = success. */
unsigned tl_tpm2_rc(const unsigned char *rsp, size_t bytes);

#endif
