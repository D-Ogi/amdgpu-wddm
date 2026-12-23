/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM */
/*
 * The ACPI repair of the BC-250 stage (docs/design/efi-resident-stage.md, "The ACPI repair"): the decision and the
 * table builder. Pure code: the caller gives the bytes of the firmware's tables and the processors of the MADT, and
 * gets a plan and the bytes of the tables to install. src/ar_module.c is the UEFI binding.
 *
 * Three repairs:
 *
 *  - Idle states. The stock firmware publishes one SSDT ("AMD CPU") whose scopes are \_PR_.C000 and up. The DSDT
 *    declares the processors as \_PR_.P000 and up, so that table does not load, and no processor has _CST. The
 *    repair writes one SSDT with the same objects in the scopes that exist. Each _CST object is a copy of the
 *    firmware's own bytes. Nothing in it is a number of this project.
 *  - Method stubs. The stock DSDT calls three methods that no table defines. The repair defines each as an empty
 *    method, so the caller goes on in place of an AE_NOT_FOUND abort.
 *  - The S3 sleep state. The stock DSDT has _S0, _S4 and _S5 and no _S3, so Windows offers no suspend to RAM. The
 *    repair writes one SSDT with Name (\_S3, Package (4) {3, 0, 0, 0}) and with the two sleep methods that the
 *    stock _PTS and _WAK call, so one table owns the state and the two methods that serve it. The method bodies
 *    are empty: the southbridge registers that a real save and restore needs are not facts of this repository
 *    yet. This repair is off until a load option asks for it.
 *
 * It writes no processor performance objects (_PSS, _PCT, _PPC). Their values are not measured on this board
 * (docs/linux-session-wishlist.md).
 *
 * The plan repairs only what it identified: the stock table by its content, the processor objects by their ProcID
 * against the MADT. On any other input the plan says what it found and builds nothing.
 */
#ifndef AR_PLAN_H
#define AR_PLAN_H
#include <stddef.h>
#include "efl_aml.h"

#define AR_MAX_CPUS	32u
#define AR_MAX_SSDTS	16u
#define AR_STUBS	3u

/* The two stub names that the S3 table takes over when the S3 repair is active: the methods that the stock _PTS
 * and _WAK call. Bit 0 is APTS and bit 1 is AWAK (ar_stub_name). */
#define AR_S3_STUB_MASK	((1u << 0) | (1u << 1))

/* The logical processor counts that the stage knows on this board: the stock core set and the set after the core
 * unlock (tools/efi/core-unlock/src/cu_decide.h, the same two counts). The S3 repair acts only on the first. */
#define AR_S3_CPUS_STOCK	12u
#define AR_S3_CPUS_UNLOCKED	16u

struct ar_cpu {
	unsigned uid;		/* the ACPI processor UID of the MADT entry, which is the ProcID of the Processor object */
	unsigned apic_id;
};

struct ar_table {
	const unsigned char *bytes;	/* the whole table, header included */
	size_t length;
};

struct ar_input {
	struct ar_table dsdt;
	unsigned ssdts;
	struct ar_table ssdt[AR_MAX_SSDTS];	/* every SSDT and PSDT of the root table, in its order */
	/* 1 when dsdt and ssdt are the whole set of definition blocks: the root table listed every table, each one
	 * mapped with a right checksum, and each one is here. With 0 the plan does nothing: a table that it cannot
	 * see can define a name that a built table would define a second time. */
	int complete;
	unsigned cpus;				/* the enabled processor entries of the MADT, in its order */
	struct ar_cpu cpu[AR_MAX_CPUS];
	int want_idle;				/* 0: the load option turned this repair off */
	int want_stubs;
	int want_s3;				/* 1: the load option asked for the S3 sleep state; 0 is the default */
	/* 1: the SSDT also carries the experiment device of the TPM work: Device(TPM0) with _HID "BC250001". */
	int want_device;
	int want_hid_msft;
};

enum ar_idle {
	AR_IDLE_REPAIR = 0,		/* build and install the table */
	AR_IDLE_OFF,			/* turned off by the load option */
	AR_IDLE_NO_STOCK_TABLE,		/* no SSDT with the header of the stock CPU table */
	AR_IDLE_NOT_STOCK,		/* a table with that header whose content is not the stock content */
	AR_IDLE_TARGETS_EXIST,		/* an object C000 is defined: the stock table is not defective here */
	AR_IDLE_ALREADY_PRESENT,	/* a processor already has _CST or _CSD in the DSDT or in another table */
	AR_IDLE_NO_PROCESSORS,		/* the MADT lists no enabled processor, or more than AR_MAX_CPUS */
	AR_IDLE_NO_PROCESSOR_OBJECT,	/* an enabled processor has no Processor object in the DSDT */
	AR_IDLE_TABLES_INCOMPLETE,	/* the set of definition blocks is not whole, or one of them does not scan */
	AR_IDLE_COUNT
};

enum ar_stubs {
	AR_STUBS_REPAIR = 0,
	AR_STUBS_OFF,
	AR_STUBS_NOT_STOCK_DSDT,	/* the DSDT does not have the header of the stock DSDT */
	AR_STUBS_NOTHING_MISSING,	/* each method is defined, the DSDT does not name it, or a call has another form */
	AR_STUBS_TABLES_INCOMPLETE,	/* the set of definition blocks is not whole, or one of them does not scan */
	AR_STUBS_COUNT
};

enum ar_s3 {
	AR_S3_REPAIR = 0,		/* build and install the table */
	AR_S3_OFF,			/* turned off by the load option, which is off until an operator asks */
	AR_S3_NOT_STOCK_DSDT,		/* the DSDT does not have the header of the stock DSDT */
	AR_S3_ALREADY_PRESENT,		/* a table defines _S3: the firmware offers the state itself */
	/* The two sleep methods would stay without a definition, so _PTS would abort on the way into the state. The
	 * S3 repair needs the stub repair, which owns the test that a method is called and not defined. */
	AR_S3_NEEDS_STUBS,
	AR_S3_CORES_UNLOCKED,		/* 16 logical processors: the firmware starts six cores on the way back */
	AR_S3_CORES_UNKNOWN,		/* a count that is neither the stock set nor the unlocked set */
	AR_S3_TABLES_INCOMPLETE,	/* the set of definition blocks is not whole, or one of them does not scan */
	AR_S3_COUNT
};

struct ar_target {
	char path[EFL_AML_PATH_CHARS];	/* the Processor object of the DSDT, "\_PR_.P000" form */
	int stock_scope;		/* the scope of the stock table whose _CSD is copied, or -1: _CSD is derived */
	unsigned domain;		/* the _CSD domain */
};

struct ar_plan {
	enum ar_idle idle;
	int stock_ssdt;			/* the index in ar_input.ssdt of the stock CPU table, or -1 */
	int stock_exact;		/* the whole table has the digest of the table stored from unit A */
	unsigned stock_scopes;
	const unsigned char *cst;	/* the firmware's _CST object: NameOp, the name and the package */
	size_t cst_bytes;
	const unsigned char *csd[AR_MAX_CPUS];	/* per stock scope: the firmware's _CSD object */
	size_t csd_bytes[AR_MAX_CPUS];
	unsigned targets;		/* processors that get the objects */
	unsigned copied;		/* of them: both objects are copies of a stock scope */
	unsigned derived;		/* of them: _CST is a copy, _CSD follows the rule that the stock scopes obey */
	unsigned left_out;		/* enabled processors past the stock scopes that the rule does not cover */
	struct ar_target target[AR_MAX_CPUS];

	enum ar_stubs stubs;
	unsigned stub_mask;		/* bit i: ar_stub_name(i) gets an empty method */
	int device;			/* 1: ar_build_stubs writes the experiment device */
	int hid_msft;			/* 1: the device carries _HID MSFT0101 instead of the experiment ID */
	unsigned long long crb_base;	/* the reserved page that _CRS describes, 0 when no page is reserved */
	/* The handoff range of the pre-OS TPM (stage->tpm_handoff), written as Name (BCHO, Package () {base,
	 * length}) in the MSFT0101 device; 0 when there is none. It is not a resource of the device: the filter reads
	 * the name and maps the range itself. */
	unsigned long long handoff_base;
	unsigned handoff_bytes;

	enum ar_s3 s3;
	/* The stub names that the S3 table defines in place of the stub table. The plan takes these bits out of
	 * stub_mask, so each name keeps exactly one definition. 0 when the S3 repair is not active. */
	unsigned s3_stub_mask;
};

void ar_plan_make(const struct ar_input *in, struct ar_plan *plan);
const char *ar_idle_text(enum ar_idle state);
const char *ar_stubs_text(enum ar_stubs state);
const char *ar_s3_text(enum ar_s3 state);
const char *ar_stub_name(unsigned index);

/* The OEM table IDs of the three tables that the repair installs. */
#define AR_OEM_ID		"BC250"
#define AR_IDLE_TABLE_ID	"CPUIDLE"
#define AR_STUB_TABLE_ID	"AMLSTUB"
#define AR_S3_TABLE_ID		"S3SLEEP"
#define AR_TPM2_TABLE_ID	"BC250TPM"

/* The bytes of the table, 0 when the plan does not ask for it or it does not fit in capacity. */
size_t ar_build_idle(const struct ar_plan *plan, unsigned char *out, size_t capacity);
size_t ar_build_stubs(const struct ar_plan *plan, unsigned char *out, size_t capacity);

/* The S3 table: Name (\_S3, Package (4) {3, 0, 0, 0}) and one empty method for each bit of s3_stub_mask. */
size_t ar_build_s3(const struct ar_plan *plan, unsigned char *out, size_t capacity);

/* The ACPI TPM2 table of the experiment: 52 bytes, platform class 0 (PC client), the control address of the
 * reserved page, start method 7 (CRB). Revision 4, as the ACPI table of a CRB TPM carries. */
size_t ar_build_tpm2(const struct ar_plan *plan, unsigned char *out, size_t capacity);

/* The check of a built table before it is installed: the length field, the checksum, and a name scan that must
 * find exactly what the plan asked for. 1 when the table is right. */
int ar_check_idle(const struct ar_plan *plan, const unsigned char *table, size_t bytes);
int ar_check_stubs(const struct ar_plan *plan, const unsigned char *table, size_t bytes);
int ar_check_s3(const struct ar_plan *plan, const unsigned char *table, size_t bytes);

/* 1 when the bytes are a table whose length field equals bytes and whose checksum is right. */
int ar_table_sound(const unsigned char *table, size_t bytes);

#endif
