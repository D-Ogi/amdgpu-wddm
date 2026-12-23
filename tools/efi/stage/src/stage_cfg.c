/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM */
/* Persistent ESP configuration parser, serializer, and precedence resolver (stage_cfg.h). */
#include <stddef.h>
#include <string.h>
#include "efl_text.h"
#include "stage_cfg.h"

static const char *const timeout_names[3] = { "1500", "2500", "4000" };
static const unsigned timeout_values[3] = { 1500u, 2500u, 4000u };

void stage_cfg_defaults(struct stage_cfg *cfg)
{
	if (cfg == NULL) return;
	cfg->sb = 1;
	cfg->sb_mode = STAGE_SB_AUDIT;
	cfg->sb_windows = STAGE_SB_WINDOWS_NONE;
	cfg->tpm = 1;
	cfg->unlock = 1;
	cfg->acpi = 1;
	cfg->iommu = 1;
	cfg->log_mode = STAGE_LOG_END;
	cfg->ui_splash = 1;
	cfg->ui_timeout_ms = 4000u;
	cfg->ui_holiday = 0;
	cfg->ui_mascot = 1;
	cfg->next[0] = 0;
}

unsigned stage_cfg_normalize_timeout(unsigned ms)
{
	if (ms == 1500u || ms == 2500u || ms == 4000u) return ms;
	return 4000u;
}

int stage_cfg_normalize_log_mode(int mode)
{
	if (mode == STAGE_LOG_OFF || mode == STAGE_LOG_END || mode == STAGE_LOG_LINE) return mode;
	return STAGE_LOG_END;
}

int stage_cfg_normalize_sb_windows(int mode)
{
	if (mode == STAGE_SB_WINDOWS_NONE || mode == STAGE_SB_WINDOWS_ON || mode == STAGE_SB_WINDOWS_OFF)
		return mode;
	return STAGE_SB_WINDOWS_NONE;
}

int stage_cfg_valid_next_path(const char *path)
{
	size_t len, i, seg_start;
	if (path == NULL) return 0;
	len = strlen(path);
	if (len < 2u || len >= STAGE_PATH_CHARS) return 0;
	if (path[0] != '\\' || path[len - 1u] == '\\') return 0;
	seg_start = 1u;
	for (i = 0; i < len; i++) {
		unsigned char c = (unsigned char)path[i];
		if (c <= 0x20u || c >= 0x7Fu) return 0;
		if (c == '/' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
			return 0;
		if (c == '\\') {
			if (i + 1u < len && path[i + 1u] == '\\') return 0;
			if (i > 0u) {
				size_t seg_len = i - seg_start;
				if (seg_len == 0u) return 0;
				if ((seg_len == 1u && path[seg_start] == '.') ||
				    (seg_len == 2u && path[seg_start] == '.' && path[seg_start + 1u] == '.'))
					return 0;
			}
			seg_start = i + 1u;
		}
	}
	{
		size_t seg_len = len - seg_start;
		if (seg_len == 0u) return 0;
		if ((seg_len == 1u && path[seg_start] == '.') ||
		    (seg_len == 2u && path[seg_start] == '.' && path[seg_start + 1u] == '.'))
			return 0;
	}
	return 1;
}

int stage_cfg_equal(const struct stage_cfg *a, const struct stage_cfg *b)
{
	if (a == NULL || b == NULL) return 0;
	return (!!a->sb == !!b->sb) &&
	       (!!a->sb_mode == !!b->sb_mode) &&
	       (stage_cfg_normalize_sb_windows(a->sb_windows) == stage_cfg_normalize_sb_windows(b->sb_windows)) &&
	       (!!a->tpm == !!b->tpm) &&
	       (!!a->unlock == !!b->unlock) &&
	       (!!a->acpi == !!b->acpi) &&
	       (!!a->iommu == !!b->iommu) &&
	       (stage_cfg_normalize_log_mode(a->log_mode) == stage_cfg_normalize_log_mode(b->log_mode)) &&
	       (!!a->ui_splash == !!b->ui_splash) &&
	       (stage_cfg_normalize_timeout(a->ui_timeout_ms) == stage_cfg_normalize_timeout(b->ui_timeout_ms)) &&
	       (!!a->ui_holiday == !!b->ui_holiday) &&
	       (!!a->ui_mascot == !!b->ui_mascot) &&
	       (strcmp(a->next, b->next) == 0);
}

static int apply_kv(struct stage_cfg *cfg, const char *key, const char *val)
{
	if (!strcmp(key, "sb")) {
		if (!strcmp(val, "0")) { cfg->sb = 0; return 1; }
		if (!strcmp(val, "1")) { cfg->sb = 1; return 1; }
		return 0;
	}
	if (!strcmp(key, "sb.mode")) {
		if (!strcmp(val, "audit")) { cfg->sb_mode = STAGE_SB_AUDIT; return 1; }
		if (!strcmp(val, "enforce")) { cfg->sb_mode = STAGE_SB_ENFORCE; return 1; }
		return 0;
	}
	if (!strcmp(key, "sb.windows")) {
		if (!strcmp(val, "0")) { cfg->sb_windows = STAGE_SB_WINDOWS_NONE; return 1; }
		if (!strcmp(val, "1")) { cfg->sb_windows = STAGE_SB_WINDOWS_ON; return 1; }
		if (!strcmp(val, "off")) { cfg->sb_windows = STAGE_SB_WINDOWS_OFF; return 1; }
		return 0;
	}
	if (!strcmp(key, "tpm")) {
		if (!strcmp(val, "0")) { cfg->tpm = 0; return 1; }
		if (!strcmp(val, "1")) { cfg->tpm = 1; return 1; }
		return 0;
	}
	if (!strcmp(key, "unlock")) {
		if (!strcmp(val, "0")) { cfg->unlock = 0; return 1; }
		if (!strcmp(val, "1")) { cfg->unlock = 1; return 1; }
		return 0;
	}
	if (!strcmp(key, "acpi")) {
		if (!strcmp(val, "0")) { cfg->acpi = 0; return 1; }
		if (!strcmp(val, "1")) { cfg->acpi = 1; return 1; }
		return 0;
	}
	if (!strcmp(key, "iommu")) {
		if (!strcmp(val, "0")) { cfg->iommu = 0; return 1; }
		if (!strcmp(val, "1")) { cfg->iommu = 1; return 1; }
		return 0;
	}
	if (!strcmp(key, "log")) {
		if (!strcmp(val, "0")) { cfg->log_mode = STAGE_LOG_OFF; return 1; }
		if (!strcmp(val, "1")) { cfg->log_mode = STAGE_LOG_END; return 1; }
		if (!strcmp(val, "line")) { cfg->log_mode = STAGE_LOG_LINE; return 1; }
		return 0;
	}
	if (!strcmp(key, "ui.splash")) {
		if (!strcmp(val, "0")) { cfg->ui_splash = 0; return 1; }
		if (!strcmp(val, "1")) { cfg->ui_splash = 1; return 1; }
		return 0;
	}
	if (!strcmp(key, "ui.timeout_ms")) {
		if (!strcmp(val, "1500")) { cfg->ui_timeout_ms = 1500u; return 1; }
		if (!strcmp(val, "2500")) { cfg->ui_timeout_ms = 2500u; return 1; }
		if (!strcmp(val, "4000")) { cfg->ui_timeout_ms = 4000u; return 1; }
		return 0;
	}
	if (!strcmp(key, "ui.holiday")) {
		if (!strcmp(val, "0")) { cfg->ui_holiday = 0; return 1; }
		if (!strcmp(val, "1")) { cfg->ui_holiday = 1; return 1; }
		return 0;
	}
	if (!strcmp(key, "ui.mascot")) {
		if (!strcmp(val, "0")) { cfg->ui_mascot = 0; return 1; }
		if (!strcmp(val, "1")) { cfg->ui_mascot = 1; return 1; }
		return 0;
	}
	if (!strcmp(key, "next")) {
		if (stage_cfg_valid_next_path(val)) {
			size_t len = strlen(val);
			memcpy(cfg->next, val, len + 1u);
			return 1;
		}
		return 0;
	}
	return 0;
}

static int is_space(unsigned char c)
{
	return c == ' ' || c == '\t' || c == '\r';
}

static int copy_token(char *dst, size_t cap, const unsigned char *src, size_t len)
{
	size_t i;
	if (len == 0 || len >= cap) return 0;
	for (i = 0; i < len; i++) {
		if (src[i] <= 0x20u || src[i] >= 0x7Fu) return 0;
		dst[i] = (char)src[i];
	}
	dst[len] = 0;
	return 1;
}

unsigned stage_cfg_parse(const unsigned char *data, size_t bytes, struct stage_cfg *cfg)
{
	size_t at = 0, limit;
	unsigned applied = 0;

	if (data == NULL || cfg == NULL || bytes == 0) return 0;
	limit = bytes > STAGE_CFG_MAX_BYTES ? STAGE_CFG_MAX_BYTES : bytes;
	/* Strip an optional UTF-8 BOM so editors that save with BOM still parse the first key. */
	if (limit >= 3u && data[0] == 0xEFu && data[1] == 0xBBu && data[2] == 0xBFu) at = 3u;

	while (at < limit) {
		size_t line_start = at;
		size_t line_end, eq = 0, s, e;
		char key[STAGE_OPTION_CHARS], val[STAGE_PATH_CHARS];

		while (at < limit && data[at] != '\n') at++;
		line_end = at;
		if (at < limit && data[at] == '\n') at++;

		s = line_start;
		e = line_end;
		while (s < e && is_space(data[s])) s++;
		while (e > s && is_space(data[e - 1u])) e--;
		if (s == e || data[s] == '#') continue;

		for (eq = s; eq < e; eq++)
			if (data[eq] == '=') break;
		if (eq <= s || eq + 1u >= e) continue;

		{
			size_t ks = s, ke = eq;
			size_t vs = eq + 1u, ve = e;
			while (ke > ks && is_space(data[ke - 1u])) ke--;
			while (vs < ve && is_space(data[vs])) vs++;
			if (!copy_token(key, sizeof(key), data + ks, ke - ks)) continue;
			if (!copy_token(val, sizeof(val), data + vs, ve - vs)) continue;
			if (apply_kv(cfg, key, val)) applied++;
		}
	}
	return applied;
}

static const char *log_mode_str(int mode)
{
	int norm = stage_cfg_normalize_log_mode(mode);
	if (norm == STAGE_LOG_OFF) return "0";
	if (norm == STAGE_LOG_LINE) return "line";
	return "1";
}

static const char *sb_windows_str(int mode)
{
	int norm = stage_cfg_normalize_sb_windows(mode);
	if (norm == STAGE_SB_WINDOWS_ON) return "1";
	if (norm == STAGE_SB_WINDOWS_OFF) return "off";
	return "0";
}

size_t stage_cfg_serialize(const struct stage_cfg *cfg, char *out, size_t capacity)
{
	char tmp[STAGE_CFG_SERIALIZE_MAX];
	size_t n;

	if (cfg == NULL || out == NULL || capacity == 0) return 0;
	n = efl_format(tmp, sizeof(tmp),
		       "sb=%u\n"
		       "sb.mode=%s\n"
		       "sb.windows=%s\n"
		       "tpm=%u\n"
		       "unlock=%u\n"
		       "acpi=%u\n"
		       "iommu=%u\n"
		       "log=%s\n"
		       "ui.splash=%u\n"
		       "ui.timeout_ms=%u\n"
		       "ui.holiday=%u\n"
		       "ui.mascot=%u\n",
		       cfg->sb ? 1u : 0u,
		       cfg->sb_mode == STAGE_SB_ENFORCE ? "enforce" : "audit",
		       sb_windows_str(cfg->sb_windows),
		       cfg->tpm ? 1u : 0u,
		       cfg->unlock ? 1u : 0u,
		       cfg->acpi ? 1u : 0u,
		       cfg->iommu ? 1u : 0u,
		       log_mode_str(cfg->log_mode),
		       cfg->ui_splash ? 1u : 0u,
		       stage_cfg_normalize_timeout(cfg->ui_timeout_ms),
		       cfg->ui_holiday ? 1u : 0u,
		       cfg->ui_mascot ? 1u : 0u);
	if (n == 0 || n + 1u > capacity) return 0;
	if (cfg->next[0] != 0) {
		size_t next_len, need, extra;
		if (!stage_cfg_valid_next_path(cfg->next)) return 0;
		next_len = strlen(cfg->next);
		need = 5u + next_len + 1u;	/* "next=" + path + "\n" */
		if (need >= sizeof(tmp) - n || n + need + 1u > capacity) return 0;
		extra = efl_format(tmp + n, sizeof(tmp) - n, "next=%s\n", cfg->next);
		if (extra != need) return 0;
		n += extra;
	}
	memcpy(out, tmp, n + 1u);
	return n;
}

void stage_cfg_resolve(const struct stage_cfg *file_cfg, const struct stage_options *options, struct stage_cfg *out)
{
	unsigned i;
	if (out == NULL) return;
	if (file_cfg != NULL) {
		*out = *file_cfg;
		out->sb_windows = stage_cfg_normalize_sb_windows(out->sb_windows);
		out->log_mode = stage_cfg_normalize_log_mode(out->log_mode);
		out->ui_timeout_ms = stage_cfg_normalize_timeout(out->ui_timeout_ms);
	} else {
		stage_cfg_defaults(out);
	}
	if (options == NULL) return;
	for (i = 0; i < options->count; i++)
		(void)apply_kv(out, options->option[i].name, options->option[i].value);
}

int stage_cfg_module_default(const struct stage_cfg *cfg, const char *off_switch, int builtin_default)
{
	if (cfg == NULL || off_switch == NULL) return builtin_default;
	if (!strcmp(off_switch, "sb")) return cfg->sb ? 1 : 0;
	if (!strcmp(off_switch, "tpm")) return cfg->tpm ? 1 : 0;
	if (!strcmp(off_switch, "unlock")) return cfg->unlock ? 1 : 0;
	if (!strcmp(off_switch, "acpi")) return cfg->acpi ? 1 : 0;
	if (!strcmp(off_switch, "iommu")) return cfg->iommu ? 1 : 0;
	return builtin_default;
}

unsigned stage_cfg_timeout_option(struct stage_options *options, unsigned fallback_ms)
{
	unsigned def_idx = 2u;
	unsigned norm = stage_cfg_normalize_timeout(fallback_ms);
	unsigned idx;
	if (norm == 1500u) def_idx = 0u;
	else if (norm == 2500u) def_idx = 1u;
	if (options == NULL) return timeout_values[def_idx];
	idx = stage_option_choice(options, "ui.timeout_ms", timeout_names, 3u, def_idx);
	return timeout_values[idx < 3u ? idx : def_idx];
}
