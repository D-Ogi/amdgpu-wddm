/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM */
/*
 * RSA signature verification, RSASSA-PKCS1-v1_5 with SHA-256 (RFC 8017, section 8.2.2, with the EMSA-PKCS1-v1_5
 * encoding of section 9.2). Public key operation only: this code holds no private key and has no signing
 * function. Written from the RFC. No code is copied from an implementation.
 *
 * Limits: a modulus of 2048 to 4096 bits, a public exponent of at most 32 bits.
 *
 * A shared part of the stage: the Secure Boot module verifies the signatures of certificates with it, and the
 * flash job the signature of a package.
 */
#ifndef EFL_RSA_H
#define EFL_RSA_H
#include <stddef.h>

#define EFL_RSA_MIN_BYTES	256u
#define EFL_RSA_MAX_BYTES	512u

struct efl_rsa_key {
	const unsigned char *modulus;	/* big endian, as in the certificate. Leading zero octets are allowed */
	size_t modulus_bytes;
	const unsigned char *exponent;	/* big endian */
	size_t exponent_bytes;
};

/* 1 when signature is a valid signature of the SHA-256 digest under the key. */
int efl_rsa_verify_sha256(const struct efl_rsa_key *key, const unsigned char *signature, size_t signature_bytes,
			 const unsigned char digest[32]);

#endif
