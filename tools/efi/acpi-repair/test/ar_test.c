/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM */
/*
 * Host tests of the ACPI repair: the plan and the table builder (ar_plan.c), checked with the AML name scan and
 * with the checksum rule of the table header.
 *
 * Two sets of stock tables are read:
 * - The dump of unit A outside the repository (the build script gives its directory). When it is not there, that
 *   part is skipped and the test says so.
 * - The same tables as the repository stores them as evidence. The cases that change a table start from these.
 *
 * The APIC IDs of the processors 13 to 16 in the cases with 16 processors are test data. The IDs that the board
 * gives after the core unlock are not measured (docs/linux-session-wishlist.md).
 */
#include "efl_test.h"
#include "ar_plan.h"
#include "efl_amlw.h"

#define CST_BYTES	79u	/* the _CST object of the stock table */
#define SCOPE_BYTES	127u	/* one scope of the stock table */

struct stock {
	unsigned char *dsdt, *ssdt1, *ssdt2, *apic;
	size_t dsdt_bytes, ssdt1_bytes, ssdt2_bytes, apic_bytes;
};

static void fix_checksum(unsigned char *table, size_t bytes)
{
	unsigned char sum = 0;
	size_t i;
	table[9] = 0;
	for (i = 0; i < bytes; i++) sum = (unsigned char)(sum + table[i]);
	table[9] = (unsigned char)(0u - sum);
}

static void set_length(unsigned char *table, size_t bytes)
{
	table[4] = (unsigned char)bytes;
	table[5] = (unsigned char)(bytes >> 8);
	table[6] = (unsigned char)(bytes >> 16);
	table[7] = (unsigned char)(bytes >> 24);
	fix_checksum(table, bytes);
}

static int load_stock(const char *dir, struct stock *s)
{
	memset(s, 0, sizeof(*s));
	s->dsdt = efl_test_load(dir, "DSDT.aml", &s->dsdt_bytes);
	s->ssdt1 = efl_test_load(dir, "SSDT1.aml", &s->ssdt1_bytes);
	s->ssdt2 = efl_test_load(dir, "SSDT2.aml", &s->ssdt2_bytes);
	s->apic = efl_test_load(dir, "APIC.aml", &s->apic_bytes);
	return s->dsdt && s->ssdt1 && s->ssdt2 && s->apic;
}

static void free_stock(struct stock *s)
{
	free(s->dsdt);
	free(s->ssdt1);
	free(s->ssdt2);
	free(s->apic);
}

/* The enabled Local APIC entries of the MADT (ACPI 6.5 section 5.2.12.2: type 0, length 8, UID, APIC ID, flags). */
static unsigned madt_cpus(const unsigned char *apic, size_t bytes, struct ar_cpu *cpu, unsigned capacity)
{
	size_t at = 44;
	unsigned n = 0;
	while (at + 2u <= bytes && apic[at + 1] >= 2u && at + apic[at + 1] <= bytes) {
		if (apic[at] == 0 && apic[at + 1] == 8u && (apic[at + 4] & 1u) && n < capacity) {
			cpu[n].uid = apic[at + 2];
			cpu[n].apic_id = apic[at + 3];
			n++;
		}
		at += apic[at + 1];
	}
	return n;
}

static void stock_input(const struct stock *s, struct ar_input *in)
{
	memset(in, 0, sizeof(*in));
	in->dsdt.bytes = s->dsdt;
	in->dsdt.length = s->dsdt_bytes;
	in->ssdt[0].bytes = s->ssdt1;
	in->ssdt[0].length = s->ssdt1_bytes;
	in->ssdt[1].bytes = s->ssdt2;
	in->ssdt[1].length = s->ssdt2_bytes;
	in->ssdts = 2;
	in->complete = 1;
	in->cpus = madt_cpus(s->apic, s->apic_bytes, in->cpu, AR_MAX_CPUS);
	in->want_idle = 1;
	in->want_stubs = 1;
}

static unsigned count_of(const unsigned char *hay, size_t hay_bytes, const unsigned char *needle, size_t needle_bytes)
{
	unsigned n = 0;
	size_t i;
	for (i = 0; i + needle_bytes <= hay_bytes; i++)
		if (!memcmp(hay + i, needle, needle_bytes)) n++;
	return n;
}

static void save(const char *dir, const char *name, const unsigned char *data, size_t bytes)
{
	char path[1024];
	FILE *f;
	if (dir == NULL) return;
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	f = fopen(path, "wb");
	if (f == NULL) return;
	fwrite(data, 1, bytes, f);
	fclose(f);
}

/* The checks of a built idle table that do not use the builder's own check. */
static void check_idle_table(const struct ar_plan *plan, const unsigned char *table, size_t bytes, unsigned targets)
{
	static struct efl_aml_scan scan;
	unsigned char sum = 0;
	size_t i;
	unsigned k;
	CHECK(bytes >= 36u && table[4] + (table[5] << 8) == (int)bytes && table[6] == 0 && table[7] == 0);
	for (i = 0; i < bytes; i++) sum = (unsigned char)(sum + table[i]);
	CHECK(sum == 0);
	CHECK(!memcmp(table, "SSDT", 4) && !memcmp(table + 10, "BC250 CPUIDLE ", 14));
	CHECK(efl_aml_scan(table, bytes, &scan) == 1);
	CHECK(scan.objects == targets && scan.malformed == 0 && scan.dropped == 0 && scan.processor_objects == 0);
	for (k = 0; k < scan.objects && k < targets; k++) {
		char want[16];
		snprintf(want, sizeof(want), "\\_PR_.P%03X", k);
		CHECK(!strcmp(scan.object[k].path, want));
		CHECK(scan.object[k].kind == EFL_AML_SCOPE);
		CHECK(scan.object[k].names == ((1u << EFL_AML_CST) | (1u << EFL_AML_CSD)));
	}
	/* Every _CST is the firmware's object, byte for byte. */
	CHECK(plan->cst_bytes == CST_BYTES);
	CHECK(count_of(table, bytes, plan->cst, plan->cst_bytes) == targets);
	CHECK(ar_check_idle(plan, table, bytes) == 1);
}

/* The whole repair on the stock tables of one directory. */
/*
 * A small AML interpreter for the _DSM of TPM0. It runs the method body the way an operating system does, for the
 * subset that the builder writes: If (LEqual (ArgN, data)) { ... }, Return (data), and the data objects Integer,
 * String, Buffer and a Package of integers (ACPI 6.5 section 20.2). Any other opcode, a length that does not fit,
 * or a body that ends without Return is a failure. The test thus checks the answers, not the bytes.
 */
enum dsm_kind { DSM_NONE, DSM_INTEGER, DSM_STRING, DSM_BUFFER, DSM_PACKAGE };

struct dsm_value {
	enum dsm_kind kind;
	unsigned long long integer;
	const unsigned char *bytes;	/* the payload of a string or a buffer */
	size_t count;			/* the bytes of a string or a buffer, the elements of a package */
	unsigned long long element[4];
};

struct dsm_call {
	const unsigned char *uuid;	/* Arg0 */
	unsigned long long revision;	/* Arg1 */
	unsigned long long function;	/* Arg2 */
};

/* Reads one data object at p. Returns its bytes, 0 when it is not in the subset or does not fit before end. */
static size_t dsm_data(const unsigned char *p, const unsigned char *end, struct dsm_value *v)
{
	size_t length, lb, i, at;
	memset(v, 0, sizeof(*v));
	if (p >= end) return 0;
	switch (*p) {
	case 0x00: v->kind = DSM_INTEGER; v->integer = 0; return 1;		/* ZeroOp */
	case 0x01: v->kind = DSM_INTEGER; v->integer = 1; return 1;		/* OneOp */
	case 0xFF: v->kind = DSM_INTEGER; v->integer = ~0ull; return 1;	/* OnesOp */
	case 0x0A: case 0x0B: case 0x0C: case 0x0E: {			/* Byte, Word, DWord, QWord prefix */
		unsigned width = *p == 0x0A ? 1u : *p == 0x0B ? 2u : *p == 0x0C ? 4u : 8u;
		if ((size_t)(end - p) < 1u + width) return 0;
		v->kind = DSM_INTEGER;
		for (i = 0; i < width; i++) v->integer |= (unsigned long long)p[1 + i] << (8u * i);
		return 1u + width;
	}
	case 0x0D:								/* StringPrefix, NUL terminated */
		for (i = 1; p + i < end; i++)
			if (p[i] == 0) { v->kind = DSM_STRING; v->bytes = p + 1; v->count = i - 1u; return i + 1u; }
		return 0;
	case 0x11: {								/* BufferOp PkgLength BufferSize bytes */
		struct dsm_value size;
		size_t sb;
		lb = efl_aml_pkg_length(p + 1, end, &length);
		if (lb == 0 || length > (size_t)(end - p - 1)) return 0;
		sb = dsm_data(p + 1 + lb, p + 1 + length, &size);
		if (sb == 0 || size.kind != DSM_INTEGER || size.integer != length - lb - sb) return 0;
		v->kind = DSM_BUFFER; v->bytes = p + 1 + lb + sb; v->count = (size_t)size.integer;
		return 1u + length;
	}
	case 0x12:								/* PackageOp PkgLength NumElements elements */
		lb = efl_aml_pkg_length(p + 1, end, &length);
		if (lb == 0 || length > (size_t)(end - p - 1) || length < lb + 1u) return 0;
		v->kind = DSM_PACKAGE; v->count = p[1 + lb];
		if (v->count > 4u) return 0;
		for (i = 0, at = 1 + lb + 1; i < v->count; i++) {
			struct dsm_value e;
			size_t eb = dsm_data(p + at, p + 1 + length, &e);
			if (eb == 0 || e.kind != DSM_INTEGER) return 0;
			v->element[i] = e.integer; at += eb;
		}
		return at == 1u + length ? 1u + length : 0;
	default:
		return 0;
	}
}

/* Runs a term list. Returns 1 at Return (with *out set), 0 at the end of the list, -1 at a fault. */
static int dsm_run(const unsigned char *p, const unsigned char *end, const struct dsm_call *call, struct dsm_value *out)
{
	while (p < end) {
		if (*p == 0xA4)								/* ReturnOp */
			return dsm_data(p + 1, end, out) > 0 ? 1 : -1;
		if (*p == 0xA0) {							/* IfOp PkgLength Predicate TermList */
			size_t length, lb = efl_aml_pkg_length(p + 1, end, &length), db;
			const unsigned char *q, *if_end;
			struct dsm_value operand;
			int equal;
			if (lb == 0 || length > (size_t)(end - p - 1)) return -1;
			if_end = p + 1 + length;
			q = p + 1 + lb;
			if (q + 2 > if_end || q[0] != 0x93 || q[1] < 0x68 || q[1] > 0x6A) return -1;	/* LEqual (Arg0..Arg2, */
			db = dsm_data(q + 2, if_end, &operand);
			if (db == 0) return -1;
			if (q[1] == 0x68)
				equal = operand.kind == DSM_BUFFER && operand.count == 16u && !memcmp(operand.bytes, call->uuid, 16);
			else
				equal = operand.kind == DSM_INTEGER &&
					operand.integer == (q[1] == 0x69 ? call->revision : call->function);
			if (if_end < end && *if_end == 0xA1) return -1;			/* no Else in the subset */
			if (equal) {
				int r = dsm_run(q + 2 + db, if_end, call, out);
				if (r != 0) return r;
			}
			p = if_end;
			continue;
		}
		return -1;
	}
	return 0;
}

static int dsm_eval_revision(const unsigned char *body, const unsigned char *end, const unsigned char *uuid,
			     unsigned long long revision, unsigned long long function, struct dsm_value *out)
{
	struct dsm_call call = { uuid, revision, function };
	return dsm_run(body, end, &call, out) == 1;
}

/* Revision ID 1, as the specification gives it for most functions. */
static int dsm_eval(const unsigned char *body, const unsigned char *end, const unsigned char *uuid,
		    unsigned long long function, struct dsm_value *out)
{
	return dsm_eval_revision(body, end, uuid, 1, function, out);
}

static int dsm_is_integer(const unsigned char *body, const unsigned char *end, const unsigned char *uuid,
			  unsigned function, unsigned long long value)
{
	struct dsm_value v;
	return dsm_eval(body, end, uuid, function, &v) && v.kind == DSM_INTEGER && v.integer == value;
}

static int dsm_is_bytes(const unsigned char *body, const unsigned char *end, const unsigned char *uuid,
			unsigned function, enum dsm_kind kind, const void *bytes, size_t count)
{
	struct dsm_value v;
	return dsm_eval(body, end, uuid, function, &v) && v.kind == kind && v.count == count &&
	       !memcmp(v.bytes, bytes, count);
}

/* The answers of the _DSM, function by function. The return values are those of the TCG PC Client Platform
 * Physical Presence Interface Specification, version 1.30 revision 00.52, section 8.1 (functions 1 to 8); function 0
 * is the standard query of ACPI 6.5 section 9.1.1. */
static void check_tpm_dsm(const unsigned char *body, const unsigned char *end, const unsigned char *ppi,
			  const unsigned char *mor)
{
	static const unsigned char ppi_functions[2] = {0xFF, 0x01};	/* functions 0 to 8 */
	static const unsigned char other[16] = {0};
	static const unsigned char zero[1] = {0};
	struct dsm_value v;

	CHECK(dsm_is_bytes(body, end, ppi, 0, DSM_BUFFER, ppi_functions, 2));
	CHECK(dsm_is_bytes(body, end, ppi, 1, DSM_STRING, "1.3", 3));		/* the interface version */
	CHECK(dsm_is_integer(body, end, ppi, 2, 1));				/* 1: not implemented */
	/* Function 3: success, no pending operation; with Revision ID 1 two integers only, with Revision ID 2 also
	 * the parameter of a pending operation. Windows asks with Revision ID 1 and fails on three integers. */
	CHECK(dsm_eval_revision(body, end, ppi, 1, 3, &v) && v.kind == DSM_PACKAGE && v.count == 2 &&
	      v.element[0] == 0 && v.element[1] == 0);
	CHECK(dsm_eval_revision(body, end, ppi, 2, 3, &v) && v.kind == DSM_PACKAGE && v.count == 3 &&
	      v.element[0] == 0 && v.element[1] == 0 && v.element[2] == 0);
	CHECK(dsm_is_integer(body, end, ppi, 4, 0));				/* 0: no action of the OS is necessary */
	/* Function 5: success, no most recent operation, so no response. */
	CHECK(dsm_eval(body, end, ppi, 5, &v) && v.kind == DSM_PACKAGE && v.count == 3 && v.element[0] == 0 &&
	      v.element[1] == 0 && v.element[2] == 0);
	CHECK(dsm_is_integer(body, end, ppi, 6, 3));				/* 3: not implemented */
	CHECK(dsm_is_integer(body, end, ppi, 7, 1));				/* 1: not implemented */
	CHECK(dsm_is_integer(body, end, ppi, 8, 0));				/* 0: not implemented */
	CHECK(dsm_is_bytes(body, end, ppi, 9, DSM_BUFFER, zero, 1));		/* past the last function */

	/* No Memory Clear _DSM: version 1.2 of the Reset Attack Mitigation specification deleted it. */
	CHECK(dsm_is_bytes(body, end, mor, 0, DSM_BUFFER, zero, 1));
	CHECK(dsm_is_bytes(body, end, mor, 1, DSM_BUFFER, zero, 1));

	CHECK(dsm_is_bytes(body, end, other, 0, DSM_BUFFER, zero, 1));		/* an unknown UUID */
}

static void test_stock(const char *dir, const char *label, const char *out_dir)
{
	static struct ar_input in;
	static struct ar_plan plan, again;
	unsigned char table[8192], stubs[256];
	struct stock s;
	size_t bytes, stub_bytes;
	unsigned k;

	if (!load_stock(dir, &s)) {
		printf("SKIP acpi-repair, %s: no DSDT.aml, SSDT1.aml, SSDT2.aml and APIC.aml in %s\n", label,
		       dir ? dir : "(no directory given)");
		free_stock(&s);
		return;
	}
	stock_input(&s, &in);
	CHECK(in.cpus == 12);
	ar_plan_make(&in, &plan);
	CHECK(plan.idle == AR_IDLE_REPAIR && plan.stock_ssdt == 0 && plan.stock_exact == 1);
	CHECK(plan.stock_scopes == 12 && plan.targets == 12 && plan.copied == 12 && plan.derived == 0 && plan.left_out == 0);
	CHECK(plan.stubs == AR_STUBS_REPAIR && plan.stub_mask == 7u);

	bytes = ar_build_idle(&plan, table, sizeof(table));
	/* The same objects in scopes of the same size: the table has the size of the stock table. */
	CHECK(bytes == s.ssdt1_bytes);
	check_idle_table(&plan, table, bytes, 12);
	for (k = 0; k < 12; k++) {
		CHECK(plan.target[k].domain == k / 2u);
		/* Scope k of the built table is scope k of the stock table but for the name of its target. */
		CHECK(!memcmp(table + 36u + k * SCOPE_BYTES + 13u, s.ssdt1 + 36u + k * SCOPE_BYTES + 13u, SCOPE_BYTES - 13u));
		CHECK(table[36u + k * SCOPE_BYTES + 9u] == 'P' && s.ssdt1[36u + k * SCOPE_BYTES + 9u] == 'C');
	}
	CHECK(ar_build_idle(&plan, table, bytes - 1u) == 0);		/* no room */
	bytes = ar_build_idle(&plan, table, sizeof(table));
	save(out_dir, "ar-idle.aml", table, bytes);

	stub_bytes = ar_build_stubs(&plan, stubs, sizeof(stubs));
	CHECK(stub_bytes == 36u + 3u * 7u);
	CHECK(ar_table_sound(stubs, stub_bytes) && ar_check_stubs(&plan, stubs, stub_bytes) == 1);
	CHECK(!memcmp(stubs + 10, "BC250 AMLSTUB ", 14));
	CHECK(!memcmp(stubs + 36, "\x14\x06" "APTS" "\x01" "\x14\x06" "AWAK" "\x01" "\x14\x06" "AFN7" "\x01", 21));
	CHECK(ar_build_stubs(&plan, stubs, 40) == 0);
	stub_bytes = ar_build_stubs(&plan, stubs, sizeof(stubs));
	save(out_dir, "ar-stubs.aml", stubs, stub_bytes);

	/* The TPM experiment: the same table with Device(TPM0) { Name(_HID, "BC250001") } after the stubs. */
	plan.device = 1;
	stub_bytes = ar_build_stubs(&plan, stubs, sizeof(stubs));
	CHECK(stub_bytes == 36u + 3u * 7u + 7u + 7u + 15u);
	CHECK(ar_table_sound(stubs, stub_bytes));
	CHECK(stubs[36u + 21u] == 0x10 && stubs[36u + 28u] == 0x5B && stubs[36u + 29u] == 0x82 && !memcmp(stubs + 36u + 31u, "TPM0", 4));
	CHECK(!memcmp(stubs + 36u + 35u, "\x08_HID\x0d" "BC250001", 15));
	CHECK(ar_build_stubs(&plan, stubs, 50) == 0);		/* no room for the device */
	/* With a reserved page the device carries _CRS: Memory32Fixed of that page, then the end tag. */
	plan.crb_base = 0x12345000ull;
	stub_bytes = ar_build_stubs(&plan, stubs, sizeof(stubs));
	CHECK(stub_bytes == 36u + 3u * 7u + 7u + 7u + 15u + 5u + 18u);
	CHECK(!memcmp(stubs + stub_bytes - 14u, "\x86\x09\x00\x01\x00\x50\x34\x12\x00\x10\x00\x00\x79\x00", 14));
	plan.crb_base = 0;

	/* The ACPI TPM2 table of the experiment: 52 bytes, revision 4, platform class 0, start method 7. */
	plan.crb_base = 0x12345000ull;
	{
		unsigned char tpm2[64];
		size_t n2 = ar_build_tpm2(&plan, tpm2, sizeof(tpm2));
		CHECK(n2 == 64u);
		CHECK(!memcmp(tpm2, "TPM2", 4) && tpm2[8] == 4);
		/* The OEM table ID is the one the install call checks in the root table list. */
		CHECK(!memcmp(tpm2 + 16, AR_TPM2_TABLE_ID, 8));
		CHECK(tpm2[4] == 64 && tpm2[5] == 0 && tpm2[6] == 0 && tpm2[7] == 0);
		CHECK(tpm2[36] == 0 && tpm2[37] == 0);
		CHECK(!memcmp(tpm2 + 40, "\x40\x50\x34\x12\x00\x00\x00\x00", 8));
		CHECK(tpm2[52] == 0 && tpm2[63] == 0);	/* the parameters of revision 4 */
		CHECK(tpm2[48] == 7 && tpm2[49] == 0 && tpm2[50] == 0 && tpm2[51] == 0);
		CHECK(ar_build_tpm2(&plan, tpm2, 40) == 0);
	}
	plan.crb_base = 0;

	/* The servicer experiment: the same device with the identifier that tpm.sys binds to. */
	plan.hid_msft = 1;
	{
		unsigned char t[512];
		size_t nb = ar_build_stubs(&plan, t, sizeof(t));
		/* The header's length field carries the size the builder returns. */
		CHECK(nb > 36u && t[4] == (unsigned char)nb && ar_table_sound(t, nb));
		/* _HID is present wherever the device body puts it, and _DSM follows it when the TPM option is on. */
		{
			size_t q, hit = 0;
			for (q = 36u; q + 15u <= nb; q++)
				if (!memcmp(t + q, "\x08_HID\x0dMSFT0101", 15)) { hit = 1; break; }
			CHECK(hit == 1);
		}
	}
	/* The real case of trial s8: MSFT0101 with the reserved page, so _HID, _CRS and the _DSM methods, and with the
	 * handoff range of the pre-OS TPM. */
	plan.crb_base = 0x12345000ull;
	plan.handoff_base = 0x23456000ull;
	plan.handoff_bytes = 0x80000u;
	{
		static const unsigned char ppi_uuid[16] = {0xA6, 0xFA, 0xDD, 0x3D, 0x1B, 0x36, 0xB4, 0x4E,
							 0xA4, 0x24, 0x8D, 0x10, 0x08, 0x9D, 0x16, 0x53};
		static const unsigned char mor_uuid[16] = {0xED, 0x54, 0x60, 0x37, 0x13, 0xCC, 0x75, 0x46,
							 0x90, 0x1C, 0x47, 0x56, 0xD7, 0xF2, 0xD4, 0x5D};
		unsigned char t[2048];
		size_t nb = ar_build_stubs(&plan, t, sizeof(t));
		size_t at, dev = 0, body, body_end, m = 0, p, plen = 0;
		CHECK(nb > 200u);
		CHECK(ar_table_sound(t, nb));
		/* Locate the device by its encoding, not by an offset: ExtOp, DeviceOp, a package length of one
		 * to four bytes, then "TPM0". The length field grows with the body, so it must be parsed. */
		{
			size_t lb = 0;
			for (at = 36u; at + 8u < nb; at++)
				if (t[at] == 0x5B && t[at + 1] == 0x82 && (lb = efl_aml_pkg_length(t + at + 2u, t + nb, &plen)) > 0 &&
				    !memcmp(t + at + 2u + lb, "TPM0", 4)) { dev = at; break; }
			CHECK(dev != 0);
			if (dev != 0) {
				body = dev + 2u + lb + 4u;
				body_end = (dev + 2u + plen <= nb) ? dev + 2u + plen : nb;
			} else { body = body_end = 0; }
		}
		CHECK(body < body_end && body_end <= nb);
		CHECK(memcmp(t + body, "\x08_HID\x0dMSFT0101", 15) == 0);
		/* The resource template: find a large Memory32Fixed descriptor in the device body and walk the
		 * template from it - the walk a consumer performs, not a compare at a fixed offset. */
		for (p = body; p + 14u <= body_end; p++) {
			const unsigned char *crs = t + p;
			size_t a, seen = 0, base = 0, len = 0, rw = 0, ended = 0;
			if (crs[0] != 0x86 || crs[1] != 0x09) continue;
			for (a = 0; a + 2u <= 14u;) {
				unsigned tag = crs[a] & 0x7Fu, large = (crs[a] & 0x80u) != 0;
				if (!large) {
					if ((crs[a] >> 3) != 0x0Fu) break;
					ended = a + 2u;
					break;
				}
				{
					unsigned dlen = (unsigned)crs[a + 1] | ((unsigned)crs[a + 2] << 8);
					if (tag == 0x06u && dlen == 9) {
						seen++;
						rw = crs[a + 3] & 1u;
						base = (size_t)crs[a + 4] | ((size_t)crs[a + 5] << 8) |
						       ((size_t)crs[a + 6] << 16) | ((size_t)crs[a + 7] << 24);
						len = (size_t)crs[a + 8] | ((size_t)crs[a + 9] << 8) |
						      ((size_t)crs[a + 10] << 16) | ((size_t)crs[a + 11] << 24);
					}
					a += 3u + dlen;
				}
			}
			if (seen == 1 && rw == 1 && base == 0x12345000u && len == 0x1000u && ended == 14u) { m = p; break; }
		}
		CHECK(m != 0);				/* one well-formed template with the page, read-write, End Tag last */
		/* The _DSM method inside the device: MethodOp, then the name, then the flags. */
		{
			size_t meth = 0, meth_end = 0, flen = 0, lb = 0;
			{
				size_t mlen = 0;
				for (at = body; at + 8u < body_end; at++)
					if (t[at] == 0x14 && (lb = efl_aml_pkg_length(t + at + 1u, t + nb, &mlen)) > 0 &&
					    !memcmp(t + at + 1u + lb, "_DSM", 4)) { meth = at; flen = mlen; break; }
			}
			CHECK(meth != 0);
			CHECK((t[meth + 1u + lb + 4u] & 0x07u) == 4u && (t[meth + 1u + lb + 4u] & 0x08u) != 0u);	/* 4 args, serialized */
			meth_end = meth + 1u + flen;
			if (meth_end > nb) meth_end = nb;
			CHECK(meth_end <= body_end);
			if (meth != 0 && meth_end <= body_end)
				check_tpm_dsm(t + meth + 1u + lb + 5u, t + meth_end, ppi_uuid, mor_uuid);
		}
		/* The handoff name inside the device: NameOp "BCHO", PackageOp, a one-byte package length, two elements,
		 * each a DWordPrefix integer. */
		{
			static const unsigned char want[] = {0x08, 'B', 'C', 'H', 'O', 0x12, 0x0C, 0x02, 0x0C, 0x00, 0x60, 0x45,
							     0x23, 0x0C, 0x00, 0x00, 0x08, 0x00};
			size_t found = 0;
			for (p = body; p + sizeof(want) <= body_end; p++)
				if (!memcmp(t + p, want, sizeof(want))) found++;
			CHECK(found == 1);
		}
		/* ACPICA reads this table in the build script, as the second parser of the _DSM and the handoff name. */
		save(out_dir, "ar-stubs-tpm.aml", t, nb);
		/* Without a range there is no name. */
		plan.handoff_base = 0;
		nb = ar_build_stubs(&plan, t, sizeof(t));
		{
			size_t found = 0;
			for (p = 36u; p + 4u <= nb; p++)
				if (!memcmp(t + p, "BCHO", 4)) found++;
			CHECK(nb > 200u && found == 0);
		}
	}
	plan.crb_base = 0;
	plan.hid_msft = 0;
	plan.handoff_bytes = 0;

	/* Device on and no stub needed: the table is still built, and it holds the device alone. */
	{
		enum ar_stubs keep = plan.stubs;
		unsigned keep_mask = plan.stub_mask;
		plan.stubs = AR_STUBS_NOTHING_MISSING;
		plan.stub_mask = 0;
		CHECK(ar_build_stubs(&plan, stubs, sizeof(stubs)) == 36u + 7u + 7u + 15u);
		CHECK(ar_table_sound(stubs, 36u + 7u + 7u + 15u));
		plan.stubs = keep;
		plan.stub_mask = keep_mask;
	}
	plan.device = 0;
	/* The table goes back to the stub-only form that the second-plan checks below expect. */
	stub_bytes = ar_build_stubs(&plan, stubs, sizeof(stubs));

	/* The built table's own check refuses a changed table. */
	table[bytes - 10u] ^= 1u;
	CHECK(ar_check_idle(&plan, table, bytes) == 0);			/* the checksum */
	fix_checksum(table, bytes);
	CHECK(ar_check_idle(&plan, table, bytes) == 0);			/* the content */
	table[bytes - 10u] ^= 1u;
	fix_checksum(table, bytes);
	CHECK(ar_check_idle(&plan, table, bytes) == 1);

	/* A second run in the same start. With the stock table removed there is nothing to repair. With the stock
	 * table still there, the processors already have _CST. The stubs are defined in both cases. */
	in.ssdt[0].bytes = table;
	in.ssdt[0].length = bytes;
	in.ssdt[2].bytes = stubs;
	in.ssdt[2].length = stub_bytes;
	in.ssdts = 3;
	ar_plan_make(&in, &again);
	CHECK(again.idle == AR_IDLE_NO_STOCK_TABLE && again.targets == 0);
	CHECK(again.stubs == AR_STUBS_NOTHING_MISSING && again.stub_mask == 0);
	CHECK(ar_build_idle(&again, table, sizeof(table)) == 0 && ar_build_stubs(&again, stubs, sizeof(stubs)) == 0);
	bytes = ar_build_idle(&plan, table, sizeof(table));
	in.ssdt[0].bytes = s.ssdt1;
	in.ssdt[0].length = s.ssdt1_bytes;
	in.ssdt[2].bytes = table;
	in.ssdt[2].length = bytes;
	ar_plan_make(&in, &again);
	CHECK(again.idle == AR_IDLE_ALREADY_PRESENT);
	free_stock(&s);
}

/* The cases that start from the stock tables and change one thing. */
static void test_variants(const char *dir, const char *out_dir)
{
	static struct ar_input in;
	static struct ar_plan plan;
	static unsigned char table[8192], changed[32768], extra[256];
	struct efl_amlw w;
	struct stock s;
	size_t bytes, mark, extra_bytes;
	unsigned k;

	if (!load_stock(dir, &s)) {
		printf("SKIP acpi-repair, changed tables: no stock tables in %s\n", dir ? dir : "(no directory given)");
		free_stock(&s);
		return;
	}

	/* 16 processors, the four new ones in thread pairs: their _CSD follows the rule of the stock scopes. */
	stock_input(&s, &in);
	for (k = 12; k < 16; k++) {
		in.cpu[k].uid = k + 1u;
		in.cpu[k].apic_id = 16u + (k - 12u);
	}
	in.cpus = 16;
	ar_plan_make(&in, &plan);
	CHECK(plan.idle == AR_IDLE_REPAIR && plan.targets == 16 && plan.copied == 12 && plan.derived == 4 && plan.left_out == 0);
	CHECK(plan.target[12].domain == 6 && plan.target[15].domain == 7 && plan.target[15].stock_scope == -1);
	CHECK(!strcmp(plan.target[15].path, "\\_PR_.P00F"));
	bytes = ar_build_idle(&plan, table, sizeof(table));
	check_idle_table(&plan, table, bytes, 16);
	save(out_dir, "ar-idle-16.aml", table, bytes);

	/* 16 processors, the new ones not in pairs: they are left out, and the 12 are repaired. */
	for (k = 12; k < 16; k++) in.cpu[k].apic_id = 16u + 2u * (k - 12u);
	ar_plan_make(&in, &plan);
	CHECK(plan.idle == AR_IDLE_REPAIR && plan.targets == 12 && plan.derived == 0 && plan.left_out == 4);
	bytes = ar_build_idle(&plan, table, sizeof(table));
	check_idle_table(&plan, table, bytes, 12);
	/* 13 processors: the last one has no second thread. */
	in.cpus = 13;
	ar_plan_make(&in, &plan);
	CHECK(plan.idle == AR_IDLE_REPAIR && plan.targets == 12 && plan.left_out == 1);

	/* A stock table with 8 scopes (not the digest of unit A, the stock content). */
	stock_input(&s, &in);
	memcpy(changed, s.ssdt1, 36u + 8u * SCOPE_BYTES);
	set_length(changed, 36u + 8u * SCOPE_BYTES);
	in.ssdt[0].bytes = changed;
	in.ssdt[0].length = 36u + 8u * SCOPE_BYTES;
	ar_plan_make(&in, &plan);
	CHECK(plan.idle == AR_IDLE_REPAIR && plan.stock_exact == 0 && plan.stock_scopes == 8);
	CHECK(plan.targets == 12 && plan.copied == 8 && plan.derived == 4);
	bytes = ar_build_idle(&plan, table, sizeof(table));
	check_idle_table(&plan, table, bytes, 12);

	/* One changed byte in a _CST: not the stock content, so nothing is built. */
	memcpy(changed, s.ssdt1, s.ssdt1_bytes);
	changed[36u + 3u * SCOPE_BYTES + 13u + 40u] ^= 0x10u;
	fix_checksum(changed, s.ssdt1_bytes);
	in.ssdt[0].length = s.ssdt1_bytes;
	ar_plan_make(&in, &plan);
	CHECK(plan.idle == AR_IDLE_NOT_STOCK && plan.targets == 0);
	CHECK(ar_build_idle(&plan, table, sizeof(table)) == 0);
	/* A changed _CSD coordination type. */
	memcpy(changed, s.ssdt1, s.ssdt1_bytes);
	CHECK(count_of(changed + 36u, SCOPE_BYTES, (const unsigned char *)"\x0C\xFE\x00\x00\x00", 5) == 1);
	for (k = 36u; k < 36u + SCOPE_BYTES; k++)
		if (changed[k] == 0x0Cu && changed[k + 1u] == 0xFEu) changed[k + 1u] = 0xFCu;
	fix_checksum(changed, s.ssdt1_bytes);
	ar_plan_make(&in, &plan);
	CHECK(plan.idle == AR_IDLE_NOT_STOCK);
	/* A scope out of order. */
	memcpy(changed, s.ssdt1, s.ssdt1_bytes);
	changed[36u + SCOPE_BYTES + 12u] = '5';
	fix_checksum(changed, s.ssdt1_bytes);
	ar_plan_make(&in, &plan);
	CHECK(plan.idle == AR_IDLE_NOT_STOCK);
	/* A wrong checksum in any definition block: the set does not read whole, so nothing is built. */
	memcpy(changed, s.ssdt1, s.ssdt1_bytes);
	changed[9] ^= 1u;
	ar_plan_make(&in, &plan);
	CHECK(plan.idle == AR_IDLE_TABLES_INCOMPLETE && plan.stubs == AR_STUBS_TABLES_INCOMPLETE);
	CHECK(ar_build_idle(&plan, table, sizeof(table)) == 0 && ar_build_stubs(&plan, table, sizeof(table)) == 0);
	stock_input(&s, &in);
	memcpy(changed, s.ssdt2, s.ssdt2_bytes);
	changed[s.ssdt2_bytes - 1u] ^= 1u;
	in.ssdt[1].bytes = changed;
	ar_plan_make(&in, &plan);
	CHECK(plan.idle == AR_IDLE_TABLES_INCOMPLETE && plan.stubs == AR_STUBS_TABLES_INCOMPLETE);
	/* The caller says that the root table did not give every table. */
	stock_input(&s, &in);
	in.complete = 0;
	ar_plan_make(&in, &plan);
	CHECK(plan.idle == AR_IDLE_TABLES_INCOMPLETE && plan.stubs == AR_STUBS_TABLES_INCOMPLETE && plan.targets == 0);
	/* More definition blocks than the input holds. */
	stock_input(&s, &in);
	in.ssdts = AR_MAX_SSDTS + 1u;
	ar_plan_make(&in, &plan);
	CHECK(plan.idle == AR_IDLE_TABLES_INCOMPLETE && plan.stubs == AR_STUBS_TABLES_INCOMPLETE);
	/* A definition block that is sound as a table and does not scan as AML: its signature is not DSDT or SSDT. */
	stock_input(&s, &in);
	memcpy(changed, s.ssdt2, s.ssdt2_bytes);
	changed[0] = 'X';
	fix_checksum(changed, s.ssdt2_bytes);
	in.ssdt[1].bytes = changed;
	ar_plan_make(&in, &plan);
	CHECK(plan.idle == AR_IDLE_TABLES_INCOMPLETE && plan.stubs == AR_STUBS_TABLES_INCOMPLETE);
	/* The option turns a repair off before the table set matters. */
	in.want_idle = in.want_stubs = 0;
	ar_plan_make(&in, &plan);
	CHECK(plan.idle == AR_IDLE_OFF && plan.stubs == AR_STUBS_OFF);

	/* Another table defines C000: the stock table is not defective on this firmware. */
	stock_input(&s, &in);
	efl_amlw_init(&w, extra, sizeof(extra));
	efl_amlw_table_begin(&w, "SSDT", 2, "TEST", "C000", 1, "BCST", 1);
	mark = efl_amlw_scope_begin(&w, "\\_PR_");
	efl_amlw_name(&w, "C000");
	efl_amlw_integer(&w, 0);
	efl_amlw_end(&w, mark);
	extra_bytes = efl_amlw_table_end(&w);
	CHECK(extra_bytes != 0);
	in.ssdt[2].bytes = extra;
	in.ssdt[2].length = extra_bytes;
	in.ssdts = 3;
	ar_plan_make(&in, &plan);
	CHECK(plan.idle == AR_IDLE_TARGETS_EXIST);

	/* Another table gives a processor a _CSD and no _CST: a built table would define _CSD a second time. */
	efl_amlw_init(&w, extra, sizeof(extra));
	efl_amlw_table_begin(&w, "SSDT", 2, "TEST", "CSD", 1, "BCST", 1);
	mark = efl_amlw_scope_begin(&w, "\\_PR_.P003");
	efl_amlw_name(&w, "_CSD");
	efl_amlw_integer(&w, 0);
	efl_amlw_end(&w, mark);
	extra_bytes = efl_amlw_table_end(&w);
	CHECK(extra_bytes != 0);
	in.ssdt[2].length = extra_bytes;
	ar_plan_make(&in, &plan);
	CHECK(plan.idle == AR_IDLE_ALREADY_PRESENT && plan.targets == 0);

	/* One of the three methods is defined by another table: only the two others get a stub. */
	efl_amlw_init(&w, extra, sizeof(extra));
	efl_amlw_table_begin(&w, "SSDT", 2, "TEST", "AWAK", 1, "BCST", 1);
	efl_amlw_empty_method(&w, "AWAK", 1);
	extra_bytes = efl_amlw_table_end(&w);
	in.ssdt[2].length = extra_bytes;
	ar_plan_make(&in, &plan);
	CHECK(plan.idle == AR_IDLE_REPAIR && plan.stubs == AR_STUBS_REPAIR && plan.stub_mask == 5u);
	bytes = ar_build_stubs(&plan, table, sizeof(table));
	CHECK(bytes == 36u + 2u * 7u && ar_check_stubs(&plan, table, bytes) == 1);

	/* A call of another form: the name with a constant after it, not an ArgN or a LocalN. That method gets no
	 * stub, because the argument count of the call is then not known. */
	stock_input(&s, &in);
	memcpy(changed, s.dsdt, s.dsdt_bytes);
	for (k = 36u; k + 5u <= s.dsdt_bytes; k++)
		if (!memcmp(changed + k, "AWAK", 4)) { changed[k + 4u] = 0x0Au; break; }
	fix_checksum(changed, s.dsdt_bytes);
	in.dsdt.bytes = changed;
	ar_plan_make(&in, &plan);
	CHECK(plan.stubs == AR_STUBS_REPAIR && plan.stub_mask == 5u);

	/* The load options. */
	stock_input(&s, &in);
	in.want_idle = 0;
	ar_plan_make(&in, &plan);
	CHECK(plan.idle == AR_IDLE_OFF && plan.stubs == AR_STUBS_REPAIR);
	in.want_idle = 1;
	in.want_stubs = 0;
	ar_plan_make(&in, &plan);
	CHECK(plan.idle == AR_IDLE_REPAIR && plan.stubs == AR_STUBS_OFF && plan.stub_mask == 0);

	/* The MADT. */
	stock_input(&s, &in);
	in.cpus = 0;
	ar_plan_make(&in, &plan);
	CHECK(plan.idle == AR_IDLE_NO_PROCESSORS);
	stock_input(&s, &in);
	in.cpu[5].uid = 99;
	ar_plan_make(&in, &plan);
	CHECK(plan.idle == AR_IDLE_NO_PROCESSOR_OBJECT && plan.targets == 0);

	/* A DSDT of another firmware: no stubs. The idle repair does not depend on the DSDT header. */
	stock_input(&s, &in);
	memcpy(changed, s.dsdt, s.dsdt_bytes);
	changed[10] = 'X';
	fix_checksum(changed, s.dsdt_bytes);
	in.dsdt.bytes = changed;
	ar_plan_make(&in, &plan);
	CHECK(plan.stubs == AR_STUBS_NOT_STOCK_DSDT && plan.idle == AR_IDLE_REPAIR);
	free_stock(&s);
}

/* Tables that have nothing of the stock firmware. */
static void test_foreign(void)
{
	static struct ar_input in;
	static struct ar_plan plan;
	unsigned char dsdt[128], ssdt[128], out[256];
	struct efl_amlw w;
	size_t mark;

	efl_amlw_init(&w, dsdt, sizeof(dsdt));
	efl_amlw_table_begin(&w, "DSDT", 2, "OTHER", "BOARD", 1, "BCST", 1);
	efl_amlw_empty_method(&w, "APTS", 1);
	memset(&in, 0, sizeof(in));
	in.dsdt.bytes = dsdt;
	in.dsdt.length = efl_amlw_table_end(&w);
	efl_amlw_init(&w, ssdt, sizeof(ssdt));
	efl_amlw_table_begin(&w, "SSDT", 2, "OTHER", "CPU", 1, "BCST", 1);
	mark = efl_amlw_scope_begin(&w, "\\_PR_.C000");
	efl_amlw_name(&w, "_CST");
	efl_amlw_integer(&w, 0);
	efl_amlw_end(&w, mark);
	in.ssdt[0].bytes = ssdt;
	in.ssdt[0].length = efl_amlw_table_end(&w);
	in.ssdts = 1;
	in.cpus = 2;
	in.cpu[0].uid = 1;
	in.cpu[1].uid = 2;
	in.cpu[1].apic_id = 1;
	in.complete = 1;
	in.want_idle = in.want_stubs = 1;
	ar_plan_make(&in, &plan);
	CHECK(plan.idle == AR_IDLE_NO_STOCK_TABLE && plan.stubs == AR_STUBS_NOT_STOCK_DSDT);
	CHECK(ar_build_idle(&plan, out, sizeof(out)) == 0 && ar_build_stubs(&plan, out, sizeof(out)) == 0);

	/* No tables at all. */
	memset(&in, 0, sizeof(in));
	in.want_idle = in.want_stubs = 1;
	ar_plan_make(&in, &plan);
	CHECK(plan.idle == AR_IDLE_TABLES_INCOMPLETE && plan.stubs == AR_STUBS_TABLES_INCOMPLETE);
	CHECK(ar_table_sound(NULL, 0) == 0 && ar_table_sound(dsdt, 20) == 0);
	CHECK(ar_idle_text(AR_IDLE_COUNT) != NULL && ar_stubs_text(AR_STUBS_COUNT) != NULL && ar_stub_name(AR_STUBS) != NULL);
}

/* The third repair: the S3 sleep state and the two sleep methods that serve it. */
static void test_s3(const char *dir, const char *out_dir)
{
	static struct ar_input in;
	static struct ar_plan plan;
	static unsigned char changed[32768];
	static const char *const watch[3] = { "_S3_", "APTS", "AWAK" };
	static struct efl_aml_scan scan;
	unsigned char table[256], extra[256];
	struct efl_amlw w;
	struct stock s;
	size_t bytes, mark;
	unsigned k;

	if (!load_stock(dir, &s)) {
		printf("SKIP acpi-repair, the S3 sleep state: no stock tables in %s\n", dir ? dir : "(no directory given)");
		free_stock(&s);
		return;
	}

	/* The load option is off, which is its default: nothing changes, and the stub table keeps all three names. */
	stock_input(&s, &in);
	ar_plan_make(&in, &plan);
	CHECK(plan.s3 == AR_S3_OFF && plan.s3_stub_mask == 0 && plan.stub_mask == 7u);
	CHECK(ar_build_s3(&plan, table, sizeof(table)) == 0);

	/* The stock tables with the stock core set: the repair runs, and it takes the two sleep methods out of the
	 * stub mask, so each name keeps exactly one definition. */
	in.want_s3 = 1;
	ar_plan_make(&in, &plan);
	CHECK(in.cpus == AR_S3_CPUS_STOCK);
	CHECK(plan.s3 == AR_S3_REPAIR);
	CHECK(plan.s3_stub_mask == AR_S3_STUB_MASK && plan.stub_mask == (1u << 2));
	CHECK(plan.stubs == AR_STUBS_REPAIR);		/* AFN7 is not a sleep method: the stub table keeps it */

	bytes = ar_build_s3(&plan, table, sizeof(table));
	/* The header, then Name (\_S3, Package (4) {3, 0, 0, 0}) in 13 bytes, then two empty methods of 7 bytes. */
	CHECK(bytes == 36u + 13u + 2u * 7u);
	CHECK(ar_table_sound(table, bytes) && ar_check_s3(&plan, table, bytes) == 1);
	CHECK(!memcmp(table + 10, "BC250 S3SLEEP ", 14));
	CHECK(!memcmp(table + 36, "\x08_S3_\x12\x07\x04\x0a\x03\x00\x00\x00", 13));
	CHECK(!memcmp(table + 49, "\x14\x06" "APTS" "\x01" "\x14\x06" "AWAK" "\x01", 14));
	CHECK(ar_build_s3(&plan, table, 40) == 0);			/* no room */
	/* The stub table of the same plan now holds AFN7 alone, so the two tables define no name twice. */
	CHECK(ar_build_stubs(&plan, extra, sizeof(extra)) == 36u + 7u);
	CHECK(!memcmp(extra + 36, "\x14\x06" "AFN7" "\x01", 7));
	CHECK(ar_check_stubs(&plan, extra, 36u + 7u) == 1);
	save(out_dir, "ar-stubs-s3.aml", extra, 36u + 7u);

	/* No table of the firmware defines a name of the built table. */
	for (k = 0; k <= in.ssdts; k++) {
		const struct ar_table *t = k == 0 ? &in.dsdt : &in.ssdt[k - 1u];
		CHECK(efl_aml_scan_watch(t->bytes, t->length, watch, 3, &scan) == 1);
		CHECK(scan.watched[0] == 0 && scan.watched[1] == 0 && scan.watched[2] == 0);
	}
	bytes = ar_build_s3(&plan, table, sizeof(table));
	save(out_dir, "ar-s3.aml", table, bytes);

	/* 16 logical processors: after S3 the firmware starts six cores, and Windows cannot take a processor
	 * offline, so the state is left out. */
	for (k = 12; k < 16; k++) {
		in.cpu[k].uid = k + 1u;
		in.cpu[k].apic_id = 16u + (k - 12u);
	}
	in.cpus = AR_S3_CPUS_UNLOCKED;
	ar_plan_make(&in, &plan);
	CHECK(plan.s3 == AR_S3_CORES_UNLOCKED && plan.s3_stub_mask == 0 && plan.stub_mask == 7u);
	CHECK(ar_build_s3(&plan, table, sizeof(table)) == 0);

	/* A count that is neither the stock set nor the unlocked set: the fail-open rule of the stage. */
	in.cpus = 13;
	ar_plan_make(&in, &plan);
	CHECK(plan.s3 == AR_S3_CORES_UNKNOWN && plan.s3_stub_mask == 0 && plan.stub_mask == 7u);

	/* Without the stub repair the two sleep methods get no definition, so _PTS would abort on the way in. */
	stock_input(&s, &in);
	in.want_s3 = 1;
	in.want_stubs = 0;
	ar_plan_make(&in, &plan);
	CHECK(plan.stubs == AR_STUBS_OFF && plan.s3 == AR_S3_NEEDS_STUBS);
	CHECK(ar_build_s3(&plan, table, sizeof(table)) == 0);

	/* A table that defines _S3 already: the firmware offers the state itself. */
	stock_input(&s, &in);
	in.want_s3 = 1;
	efl_amlw_init(&w, extra, sizeof(extra));
	efl_amlw_table_begin(&w, "SSDT", 2, "OTHER", "SLEEP", 1, "BCST", 1);
	efl_amlw_name(&w, "_S3_");
	mark = efl_amlw_package_begin(&w, 4);
	for (k = 0; k < 4u; k++) efl_amlw_integer(&w, 0);
	efl_amlw_end(&w, mark);
	in.ssdt[in.ssdts].bytes = extra;
	in.ssdt[in.ssdts].length = efl_amlw_table_end(&w);
	in.ssdts++;
	ar_plan_make(&in, &plan);
	CHECK(plan.s3 == AR_S3_ALREADY_PRESENT && plan.s3_stub_mask == 0 && plan.stub_mask == 7u);

	/* A DSDT of another firmware: the repair identified nothing, so it builds nothing. */
	stock_input(&s, &in);
	in.want_s3 = 1;
	memcpy(changed, s.dsdt, s.dsdt_bytes);
	changed[10] = 'X';
	fix_checksum(changed, s.dsdt_bytes);
	in.dsdt.bytes = changed;
	ar_plan_make(&in, &plan);
	CHECK(plan.s3 == AR_S3_NOT_STOCK_DSDT);

	/* No tables at all: a name collision cannot be excluded. */
	memset(&in, 0, sizeof(in));
	in.want_s3 = in.want_stubs = 1;
	ar_plan_make(&in, &plan);
	CHECK(plan.s3 == AR_S3_TABLES_INCOMPLETE);
	CHECK(ar_s3_text(AR_S3_REPAIR) != NULL && ar_s3_text(AR_S3_COUNT) != NULL);
	free_stock(&s);
}

unsigned ar_tests(const char *evidence_dir, const char *dump_dir, const char *out_dir, unsigned *check_count)
{
	test_foreign();
	test_stock(evidence_dir, "the tables stored as evidence", NULL);
	test_stock(dump_dir, "the dump of unit A", out_dir);
	test_variants(evidence_dir, out_dir);
	test_s3(evidence_dir, out_dir);
	*check_count = checks;
	return failures;
}
