/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM */
/*
 * Persistent ESP configuration (bc250-stage.cfg beside bc250-stage.efi).
 *
 * Plain ASCII key=value lines (max 4096 bytes), read and written via EFI_FILE_PROTOCOL
 * without touching UEFI NVRAM variables (SetVariable is never called).
 *
 * Precedence: built-in defaults < bc250-stage.cfg < UEFI LoadOptions.
 */
#ifndef STAGE_CFG_H
#define STAGE_CFG_H
#include <stddef.h>
#include "stage_options.h"

#define STAGE_CFG_NAME		"bc250-stage.cfg"
#define STAGE_CFG_MAX_BYTES	4096u
#define STAGE_CFG_SERIALIZE_MAX	1024u
#ifndef STAGE_PATH_CHARS
#define STAGE_PATH_CHARS	260u
#endif

enum stage_sb_mode {
	STAGE_SB_AUDIT = 0,
	STAGE_SB_ENFORCE = 1
};

enum stage_sb_windows {
	STAGE_SB_WINDOWS_NONE = 0,
	STAGE_SB_WINDOWS_ON = 1,
	STAGE_SB_WINDOWS_OFF = 2
};

enum stage_log_mode {
	STAGE_LOG_OFF = 0,
	STAGE_LOG_END = 1,
	STAGE_LOG_LINE = 2
};

struct stage_cfg {
	int sb;			/* 0 or 1, default 1 */
	int sb_mode;		/* STAGE_SB_AUDIT or STAGE_SB_ENFORCE, default STAGE_SB_AUDIT */
	int sb_windows;		/* STAGE_SB_WINDOWS_NONE/ON/OFF, default STAGE_SB_WINDOWS_NONE */
	int tpm;		/* 0 or 1, default 1 */
	int unlock;		/* 0 or 1, default 1 */
	int acpi;		/* 0 or 1, default 1 */
	int iommu;		/* 0 or 1, default 1 */
	int log_mode;		/* STAGE_LOG_OFF, STAGE_LOG_END, or STAGE_LOG_LINE, default STAGE_LOG_END */
	int ui_splash;		/* 0 or 1, default 1 */
	unsigned ui_timeout_ms;	/* 1500, 2500, or 4000, default 4000 */
	int ui_holiday;		/* 0 or 1, default 0 (persistent F9 Holiday theme) */
	int ui_mascot;		/* 0 or 1, default 1 (show Nagi mascot on loading screen) */
	char next[STAGE_PATH_CHARS];	/* optional chainload target (e.g. \EFI\systemd\systemd-bootx64.efi), "" = default */
};

/* Fills cfg with the built-in stage defaults. */
void stage_cfg_defaults(struct stage_cfg *cfg);

/* 1 when a and b have identical configuration values, 0 otherwise. */
int stage_cfg_equal(const struct stage_cfg *a, const struct stage_cfg *b);

/* Normalizes a timeout value to 1500, 2500, or 4000 (fallback 4000). */
unsigned stage_cfg_normalize_timeout(unsigned ms);

/* Normalizes a log mode value to STAGE_LOG_OFF, STAGE_LOG_END, or STAGE_LOG_LINE (fallback STAGE_LOG_END). */
int stage_cfg_normalize_log_mode(int mode);

/* Normalizes an sb.windows value to STAGE_SB_WINDOWS_NONE/ON/OFF (fallback STAGE_SB_WINDOWS_NONE). */
int stage_cfg_normalize_sb_windows(int mode);

/* 1 when path is a safe absolute UEFI file path for next= (leading \, length < STAGE_PATH_CHARS,
 * printable non-space ASCII, no /, \\, trailing \, . or .. segments, or :*?"<>|). */
int stage_cfg_valid_next_path(const char *path);

/* Parses plain ASCII key=value lines (at most STAGE_CFG_MAX_BYTES) onto *cfg.
 * Unrecognized keys, comments (#), blank lines, and invalid values are ignored.
 * Returns the number of valid recognized entries applied. */
unsigned stage_cfg_parse(const unsigned char *data, size_t bytes, struct stage_cfg *cfg);

/* Serializes *cfg as canonical ASCII key=value\n lines into out (NUL-terminated).
 * Returns byte length written (excluding NUL), or 0 if capacity is insufficient. */
size_t stage_cfg_serialize(const struct stage_cfg *cfg, char *out, size_t capacity);

/* Computes effective configuration with precedence: defaults < file_cfg < options.
 * Does not mutate options->option[].claimed. */
void stage_cfg_resolve(const struct stage_cfg *file_cfg, const struct stage_options *options, struct stage_cfg *out);

/* Returns the configured default for a module off_switch, or builtin_default if not in cfg. */
int stage_cfg_module_default(const struct stage_cfg *cfg, const char *off_switch, int builtin_default);

/* Reads and claims ui.timeout_ms from options, falling back to fallback_ms. */
unsigned stage_cfg_timeout_option(struct stage_options *options, unsigned fallback_ms);

#endif
