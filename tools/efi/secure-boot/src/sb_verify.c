/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM */
/* The image verdict (sb_verify.h). */
#include <stddef.h>
#include <string.h>
#include "efl_sha256.h"
#include "efl_pe.h"
#include "sb_pkcs7.h"
#include "sb_siglist.h"
#include "sb_verify.h"

#define MAX_CHAIN	8u	/* certificates from the signer up; a longer chain is not followed */

enum chain { CHAIN_UNKNOWN = 0, CHAIN_ALLOWED, CHAIN_FORBIDDEN };

static int digest_listed(const unsigned char *database, size_t bytes, const unsigned char *digest,
			 struct sb_span *entry_out)
{
	struct sb_sig_cursor cursor;
	enum sb_sig_type type;
	struct sb_span entry, data;
	sb_siglist_open(&cursor, database, bytes);
	while (sb_siglist_next_entry(&cursor, &type, &entry, &data) == 1)
		if (type == SB_SIG_SHA256 && !memcmp(data.p, digest, EFL_SHA256_BYTES)) {
			if (entry_out != NULL) *entry_out = entry;
			return 1;
		}
	return 0;
}

/* 1 when the database holds this certificate, byte for byte. */
static int cert_listed(const unsigned char *database, size_t bytes, const struct sb_cert *cert,
		       struct sb_span *entry_out)
{
	struct sb_sig_cursor cursor;
	enum sb_sig_type type;
	struct sb_span entry, data;
	sb_siglist_open(&cursor, database, bytes);
	while (sb_siglist_next_entry(&cursor, &type, &entry, &data) == 1)
		if (type == SB_SIG_X509 && sb_span_equal(&data, &cert->whole)) {
			if (entry_out != NULL) *entry_out = entry;
			return 1;
		}
	return 0;
}

/* 1 when the database holds the SHA-256 digest of the signed part of this certificate. */
static int cert_digest_listed(const unsigned char *database, size_t bytes, const struct sb_cert *cert)
{
	unsigned char digest[EFL_SHA256_BYTES];
	struct sb_sig_cursor cursor;
	enum sb_sig_type type;
	struct sb_span data;
	efl_sha256(cert->tbs.p, cert->tbs.n, digest);
	sb_siglist_open(&cursor, database, bytes);
	while (sb_siglist_next(&cursor, &type, &data) == 1)
		if (type == SB_SIG_X509_SHA256 && !memcmp(data.p, digest, EFL_SHA256_BYTES)) return 1;
	return 0;
}

/* 1 when a certificate of the database signed cert. */
static int cert_issued_by(const unsigned char *database, size_t bytes, const struct sb_cert *cert)
{
	struct sb_sig_cursor cursor;
	enum sb_sig_type type;
	struct sb_span data;
	struct sb_cert issuer;
	sb_siglist_open(&cursor, database, bytes);
	while (sb_siglist_next(&cursor, &type, &data) == 1)
		if (type == SB_SIG_X509 && sb_cert_parse(data.p, data.n, &issuer) && sb_cert_signed_by(cert, &issuer)) return 1;
	return 0;
}

/* One step up: a CA certificate of the signature that signed this one, else a certificate of db that did. The
 * certificates of a signature are not signed data: whoever has the image can leave one out, so db is asked too.
 * 0 at the top. A certificate that signed itself is the top. */
static int next_up(const struct sb_pkcs7 *p7, const struct sb_databases *d, const struct sb_cert *cert,
		   struct sb_cert *next)
{
	struct sb_span certificates = p7->certificates, data;
	struct sb_sig_cursor cursor;
	enum sb_sig_type type;
	while (sb_pkcs7_next_cert(&certificates, next))
		if (next->ca && !sb_span_equal(&next->whole, &cert->whole) && sb_cert_signed_by(cert, next)) return 1;
	sb_siglist_open(&cursor, d->db, d->db_bytes);
	while (sb_siglist_next(&cursor, &type, &data) == 1)
		if (type == SB_SIG_X509 && sb_cert_parse(data.p, data.n, next) &&
		    !sb_span_equal(&next->whole, &cert->whole) && sb_cert_signed_by(cert, next))
			return 1;
	return 0;
}

/* 1 when dbx forbids this certificate or a certificate above it. */
static int revoked(const struct sb_pkcs7 *p7, const struct sb_databases *d, const struct sb_cert *cert)
{
	struct sb_cert current = *cert, next;
	unsigned depth;
	for (depth = 0; depth < MAX_CHAIN; depth++) {
		if (cert_listed(d->dbx, d->dbx_bytes, &current, NULL) || cert_digest_listed(d->dbx, d->dbx_bytes, &current) ||
		    cert_issued_by(d->dbx, d->dbx_bytes, &current))
			return 1;
		if (!next_up(p7, d, &current, &next)) return 0;
		current = next;
	}
	return 0;
}

/* Does a certificate of db that signed cert allow it? Each one is checked against dbx itself: the signature can
 * carry another certificate with the same name and key, and then the walk up does not meet the one of db. */
static enum chain allowed_by_issuer(const struct sb_pkcs7 *p7, const struct sb_databases *d, const struct sb_cert *cert,
				    struct sb_span *entry_out)
{
	struct sb_sig_cursor cursor;
	enum sb_sig_type type;
	struct sb_span entry, data;
	struct sb_cert issuer;
	enum chain chain = CHAIN_UNKNOWN;
	sb_siglist_open(&cursor, d->db, d->db_bytes);
	while (sb_siglist_next_entry(&cursor, &type, &entry, &data) == 1) {
		if (type != SB_SIG_X509 || !sb_cert_parse(data.p, data.n, &issuer) || !sb_cert_signed_by(cert, &issuer)) continue;
		if (revoked(p7, d, &issuer)) {
			chain = CHAIN_FORBIDDEN;
			continue;
		}
		*entry_out = entry;
		return CHAIN_ALLOWED;
	}
	return chain;
}

/* Walks from the signer's certificate up. dbx is asked for the whole way first, because an entry higher in the chain
 * still forbids an image that db allows. */
static enum chain walk(const struct sb_pkcs7 *p7, const struct sb_cert *signer, const struct sb_databases *d,
		       struct sb_span *authority_out)
{
	struct sb_cert current = *signer, next;
	enum chain chain = CHAIN_UNKNOWN;
	unsigned depth;
	if (revoked(p7, d, signer)) return CHAIN_FORBIDDEN;
	for (depth = 0; depth < MAX_CHAIN; depth++) {
		enum chain step;
		if (cert_listed(d->db, d->db_bytes, &current, authority_out)) return CHAIN_ALLOWED;
		step = allowed_by_issuer(p7, d, &current, authority_out);
		if (step == CHAIN_ALLOWED) return step;
		if (step == CHAIN_FORBIDDEN) chain = step;
		if (!next_up(p7, d, &current, &next)) break;
		current = next;
	}
	return chain;
}

void sb_verify_image(const unsigned char *image, size_t bytes, const struct sb_databases *d, struct sb_result *out)
{
	struct sb_siglist_count count;
	struct efl_pe pe;
	struct sb_span sig_authority = { NULL, 0 }, digest_authority = { NULL, 0 };
	const unsigned char *signature;
	size_t cursor = 0, signature_bytes;
	unsigned valid = 0, allowed = 0, forbidden = 0, seen = 0;
	int more;

	memset(out, 0, sizeof(*out));
	if (!sb_siglist_count(d->db, d->db_bytes, &count) || !sb_siglist_count(d->dbx, d->dbx_bytes, &count)) {
		out->verdict = SB_BAD_DATABASE;
		return;
	}
	if (!efl_pe_read(image, bytes, &pe)) {
		out->verdict = SB_NOT_AN_IMAGE;
		return;
	}
	memcpy(out->digest, pe.digest, sizeof(out->digest));
	if (digest_listed(d->dbx, d->dbx_bytes, pe.digest, NULL)) {
		out->verdict = SB_FORBIDDEN_DIGEST;
		return;
	}
	while ((more = efl_pe_next_signature(image, &pe, &cursor, &signature, &signature_bytes)) == 1) {
		struct sb_pkcs7 p7;
		struct sb_cert signer;
		struct sb_span match = { NULL, 0 };
		enum chain chain;
		seen++;
		if (!sb_pkcs7_parse(signature, signature_bytes, &p7)) continue;
		if (memcmp(p7.image_digest.p, pe.digest, EFL_SHA256_BYTES) != 0) continue;
		if (!sb_pkcs7_signer(&p7, &signer) || !sb_pkcs7_signed_by(&p7, &signer)) continue;
		valid++;
		chain = walk(&p7, &signer, d, &match);
		if (chain == CHAIN_FORBIDDEN) forbidden++;
		else if (chain == CHAIN_ALLOWED) {
			if (!allowed) sig_authority = match;
			allowed++;
		}
	}
	if (forbidden)
		out->verdict = SB_FORBIDDEN_CERTIFICATE;
	else if (allowed) {
		out->verdict = SB_ALLOWED_SIGNATURE;
		out->authority = sig_authority.p;
		out->authority_bytes = sig_authority.n;
	} else if (digest_listed(d->db, d->db_bytes, pe.digest, &digest_authority)) {
		out->verdict = SB_ALLOWED_DIGEST;
		out->authority = digest_authority.p;
		out->authority_bytes = digest_authority.n;
	} else if (valid)
		out->verdict = SB_NOT_TRUSTED;
	else if (seen || more < 0)
		out->verdict = SB_BAD_SIGNATURE;
	else
		out->verdict = SB_NOT_SIGNED;
}

int sb_verdict_allows(enum sb_verdict verdict)
{
	return verdict == SB_ALLOWED_SIGNATURE || verdict == SB_ALLOWED_DIGEST;
}

const char *sb_verdict_text(enum sb_verdict verdict)
{
	switch (verdict) {
	case SB_ALLOWED_SIGNATURE: return "allowed: a signature leads to a certificate of db";
	case SB_ALLOWED_DIGEST: return "allowed: the digest of the image is in db";
	case SB_FORBIDDEN_DIGEST: return "forbidden: the digest of the image is in dbx";
	case SB_FORBIDDEN_CERTIFICATE: return "forbidden: a certificate of its signature is in dbx";
	case SB_NOT_SIGNED: return "not allowed: no signature that this stage reads, and the digest is not in db";
	case SB_NOT_TRUSTED: return "not allowed: the signature is valid and leads to no certificate of db";
	case SB_BAD_SIGNATURE: return "not allowed: no signature of the image verifies";
	case SB_NOT_AN_IMAGE: return "not allowed: not a sound PE image";
	case SB_BAD_DATABASE: return "not allowed: db or dbx is not a well-formed signature database";
	}
	return "not allowed";
}
