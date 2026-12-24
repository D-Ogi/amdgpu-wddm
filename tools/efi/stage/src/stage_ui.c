/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM */
/*
 * Nagi EFI GOP Loading Screen and Nagi EFI Setup UI v2 (stage_ui.h).
 *
 * Pure rendering + state machine + UEFI GOP/ConIn/CMOS session loop. Never calls
 * GOP SetMode and never calls RuntimeServices SetVariable.
 */
#include <stddef.h>
#include <string.h>
#include "efi.h"
#include "efl_acpi.h"
#include "efl_text.h"
#include "stage.h"
#include "stage_cfg.h"
#include "stage_uma.h"
#include "stage_ui.h"
#include "stage_ui_font.h"
#include "stage_ui_art.generated.h"

#define UI_SPLASH_TICK_MS	33u
#define UI_SETUP_POLL_US	50000u
#define UI_SETUP_PULSE_POLLS	10u	/* 10 * 50 ms = 500 ms status dot pulse */
#define UI_SETUP_SNOW_POLLS	2u	/* 2 * 50 ms = 100 ms gentle holiday snowfall */
#define UI_STRIP_LOGICAL_ROWS	4u
#define UI_DRAIN_LIMIT		256u

static const EFI_GUID gop_guid = EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
static const EFI_GUID mp_services_guid = EFI_MP_SERVICES_PROTOCOL_GUID;

/* Static BSS decode buffers for RLE art (avoid large UEFI stack frames). */
static unsigned char pose_decode_buf[NAGI_ART_WIDTH * NAGI_ART_HEIGHT];
static unsigned char fullbody_decode_buf[NAGI_FULLBODY_W * NAGI_FULLBODY_H];
static int fullbody_decoded;
static unsigned char holiday_fullbody_decode_buf[NAGI_FULLBODY_W * NAGI_FULLBODY_H];
static int holiday_fullbody_decoded;

/* ---- color palette & theme ----------------------------------------------------------------------- */

static EFI_GRAPHICS_OUTPUT_BLT_PIXEL px_rgb(unsigned r, unsigned g, unsigned b)
{
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL p;
	p.Blue = (UINT8)b;
	p.Green = (UINT8)g;
	p.Red = (UINT8)r;
	p.Reserved = 0;
	return p;
}

struct ui_theme {
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL bg;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL panel;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL panel_deep;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL row_focus;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL border;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL primary;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL primary_dim;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL primary_bg;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL accent;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL accent_dim;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL accent_bg;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL caution;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL caution_bg;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL muted_bg;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL text;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL muted;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL dim;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL shadow;
};

static struct ui_theme ui_theme_get(int holiday)
{
	struct ui_theme t;
	if (holiday) {
		t.bg          = px_rgb(0x16u, 0x0Du, 0x12u);	/* #160D12 deep plum canvas */
		t.panel       = px_rgb(0x24u, 0x14u, 0x1Cu);	/* #24141C festive card */
		t.panel_deep  = px_rgb(0x1Bu, 0x0Fu, 0x15u);	/* recessed plum inner box */
		t.row_focus   = px_rgb(0x36u, 0x1Au, 0x27u);	/* focused row fill */
		t.border      = px_rgb(0x4Du, 0x24u, 0x36u);	/* warm plum border */
		t.primary     = px_rgb(0xE1u, 0x1Du, 0x48u);	/* #E11D48 holly crimson */
		t.primary_dim = px_rgb(0x88u, 0x14u, 0x30u);	/* dimmed crimson pulse dot */
		t.primary_bg  = px_rgb(0x3Au, 0x11u, 0x20u);	/* dark crimson pill fill */
		t.accent      = px_rgb(0xF5u, 0x9Eu, 0x0Bu);	/* #F59E0B festive gold */
		t.accent_dim  = px_rgb(0x94u, 0x60u, 0x0Cu);	/* dimmed gold pulse dot */
		t.accent_bg   = px_rgb(0x36u, 0x23u, 0x0Eu);	/* dark gold pill fill */
		t.caution     = px_rgb(0xFBu, 0x71u, 0x85u);	/* bright rose warning */
		t.caution_bg  = px_rgb(0x3Du, 0x12u, 0x21u);	/* dark rose pill fill */
		t.muted_bg    = px_rgb(0x2Bu, 0x18u, 0x21u);	/* muted pill fill */
		t.text        = px_rgb(0xF8u, 0xFAu, 0xFCu);	/* #F8FAFC snow white */
		t.muted       = px_rgb(0xD6u, 0xB8u, 0xC4u);	/* warm snow muted text */
		t.dim         = px_rgb(0x7Au, 0x55u, 0x66u);	/* disabled control text */
		t.shadow      = px_rgb(0x0Bu, 0x06u, 0x09u);	/* modal shadow */
		return t;
	}
	t.bg          = px_rgb(0x0Eu, 0x13u, 0x1Du);	/* #0E131D dark slate canvas */
	t.panel       = px_rgb(0x15u, 0x1Du, 0x2Bu);	/* #151D2B card panel */
	t.panel_deep  = px_rgb(0x11u, 0x18u, 0x25u);	/* recessed inner box */
	t.row_focus   = px_rgb(0x1Bu, 0x27u, 0x3Au);	/* focused row fill */
	t.border      = px_rgb(0x23u, 0x33u, 0x49u);	/* #233349 border */
	t.primary     = px_rgb(0x38u, 0xBDu, 0xF8u);	/* #38BDF8 cyan accent / security */
	t.primary_dim = px_rgb(0x1Du, 0x6Au, 0x8Eu);	/* soft dimmed cyan pulse dot */
	t.primary_bg  = px_rgb(0x10u, 0x28u, 0x3Au);	/* dark cyan pill fill */
	t.accent      = px_rgb(0xF5u, 0x9Eu, 0x0Bu);	/* #F59E0B warm amber Nagi / power */
	t.accent_dim  = px_rgb(0x88u, 0x5Au, 0x10u);	/* soft dimmed amber pulse dot */
	t.accent_bg   = px_rgb(0x2Bu, 0x21u, 0x12u);	/* dark amber pill fill */
	t.caution     = px_rgb(0xF4u, 0x3Fu, 0x5Eu);	/* #F43F5E caution / warning */
	t.caution_bg  = px_rgb(0x2Du, 0x14u, 0x20u);	/* dark rose pill fill */
	t.muted_bg    = px_rgb(0x1Au, 0x22u, 0x32u);	/* muted pill fill */
	t.text        = px_rgb(0xE2u, 0xE8u, 0xF0u);	/* #E2E8F0 primary text */
	t.muted       = px_rgb(0x94u, 0xA3u, 0xB8u);	/* #94A3B8 muted text */
	t.dim         = px_rgb(0x52u, 0x62u, 0x7Au);	/* disabled control text */
	t.shadow      = px_rgb(0x06u, 0x09u, 0x0Eu);	/* modal shadow */
	return t;
}

/* ---- art & RLE decoder --------------------------------------------------------------------------- */

_Static_assert((unsigned)NAGI_HOLIDAY_POSE_DEFAULT == (unsigned)NAGI_POSE_DEFAULT &&
	       (unsigned)NAGI_HOLIDAY_POSE_SECURITY == (unsigned)NAGI_POSE_SECURITY &&
	       (unsigned)NAGI_HOLIDAY_POSE_CAUTION == (unsigned)NAGI_POSE_CAUTION &&
	       (unsigned)NAGI_HOLIDAY_POSE_POWER == (unsigned)NAGI_POSE_POWER &&
	       (unsigned)NAGI_HOLIDAY_POSE_COUNT == (unsigned)NAGI_POSE_COUNT,
	       "holiday pose enum must match normal pose enum");

const struct nagi_pose_art *stage_ui_art_get(enum nagi_pose pose)
{
	if ((unsigned)pose >= NAGI_POSE_COUNT) return NULL;
	return &nagi_pose_table[pose];
}

const struct nagi_pose_art *stage_ui_holiday_art_get(enum nagi_holiday_pose pose)
{
	if ((unsigned)pose >= NAGI_HOLIDAY_POSE_COUNT) return NULL;
	return &nagi_holiday_pose_table[pose];
}

const struct nagi_pose_art *stage_ui_idle_art_get(unsigned frame)
{
	if (frame >= NAGI_IDLE_FRAMES) return NULL;
	return &nagi_idle_table[frame];
}

const struct nagi_pose_art *stage_ui_fullbody_art_get(void)
{
	return &nagi_fullbody_art;
}

const struct nagi_pose_art *stage_ui_holiday_fullbody_art_get(void)
{
	return &nagi_holiday_fullbody_art;
}

unsigned stage_ui_idle_frame(unsigned elapsed_ms)
{
	unsigned t = elapsed_ms % STAGE_UI_IDLE_CYCLE_MS;
	if (t < STAGE_UI_IDLE_F0_MS)
		return 0u;
	t -= STAGE_UI_IDLE_F0_MS;
	if (t < STAGE_UI_IDLE_F1_MS)
		return 1u;
	t -= STAGE_UI_IDLE_F1_MS;
	if (t < STAGE_UI_IDLE_F2_MS)
		return 2u;
	return 3u;
}

static int ensure_fullbody_decoded(int holiday)
{
	if (holiday) {
		if (holiday_fullbody_decoded) return 1;
		if (!stage_ui_rle_decode(nagi_holiday_fullbody_art.rle, nagi_holiday_fullbody_art.rle_bytes,
					 holiday_fullbody_decode_buf, sizeof(holiday_fullbody_decode_buf)))
			return 0;
		holiday_fullbody_decoded = 1;
		return 1;
	}
	if (fullbody_decoded) return 1;
	if (!stage_ui_rle_decode(nagi_fullbody_art.rle, nagi_fullbody_art.rle_bytes,
				 fullbody_decode_buf, sizeof(fullbody_decode_buf)))
		return 0;
	fullbody_decoded = 1;
	return 1;
}

unsigned stage_ui_pan_y(unsigned elapsed_ms, unsigned total_ms, unsigned max_y)
{
	unsigned long long pan_ms, rem_fp, num;
	if (max_y == 0u || total_ms == 0u) return 0u;
	pan_ms = ((unsigned long long)total_ms * (unsigned long long)STAGE_UI_PAN_PCT) / 100ull;
	if (pan_ms == 0ull || (unsigned long long)elapsed_ms >= pan_ms) return 0u;
	if (elapsed_ms == 0u) return max_y;
	/* Cubic ease-out: 1 - (1 - t)^3 maps t in [0..1] from y=max_y down to y=0 -> y = max_y * (1 - t)^3. */
	rem_fp = ((pan_ms - (unsigned long long)elapsed_ms) * 4096ull) / pan_ms;
	num = (unsigned long long)max_y * rem_fp * rem_fp * rem_fp;
	return (unsigned)((num + (1ull << 35)) >> 36);
}

static int loading_is_finale(const struct stage_ui_state *st)
{
	unsigned long long pan_ms;
	if (st == NULL || st->timeout_ms == 0u) return 1;
	pan_ms = ((unsigned long long)st->timeout_ms * (unsigned long long)STAGE_UI_PAN_PCT) / 100ull;
	return (unsigned long long)st->elapsed_ms >= pan_ms ? 1 : 0;
}

int stage_ui_rle_decode(const unsigned char *src, size_t src_bytes, unsigned char *dst, size_t dst_bytes)
{
	size_t si = 0, di = 0;
	if (src == NULL || dst == NULL) return 0;
	while (si < src_bytes) {
		unsigned hdr = src[si++];
		if (hdr & 0x80u) {
			size_t cnt = (hdr & 0x7Fu) + 3u;
			unsigned char val;
			if (si >= src_bytes || di + cnt > dst_bytes) return 0;
			val = src[si++];
			memset(dst + di, val, cnt);
			di += cnt;
		} else {
			size_t cnt = hdr + 1u;
			if (si + cnt > src_bytes || di + cnt > dst_bytes) return 0;
			memcpy(dst + di, src + si, cnt);
			si += cnt;
			di += cnt;
		}
	}
	return di == dst_bytes ? 1 : 0;
}

/* ---- helpers ------------------------------------------------------------------------------------- */

static int uma_is_ready(const struct stage_ui_state *st)
{
	return st != NULL && st->hw.uma.state == STAGE_UMA_READY &&
	       (st->saved_vram_mib == STAGE_UMA_VRAM_8GB || st->saved_vram_mib == STAGE_UMA_VRAM_12GB);
}

static int uma_split_changed(const struct stage_ui_state *st)
{
	return uma_is_ready(st) && st->edit_vram_mib != st->saved_vram_mib;
}

static int can_restore_cmos(const struct stage_ui_state *st)
{
	return uma_is_ready(st) && st->hw.uma.board_qualified && st->hw.uma.backup_present;
}

static void set_error_modal(struct stage_ui_state *st, const char *title, const char *msg)
{
	st->modal = STAGE_UI_MODAL_SAVE_ERROR;
	efl_format(st->error_title, sizeof(st->error_title), "%s", title ? title : "OPERATION FAILED");
	efl_format(st->error_msg, sizeof(st->error_msg), "%s", msg ? msg : "Could not complete requested action.");
}

/* ---- reactive pose selection --------------------------------------------------------------------- */

enum nagi_pose stage_ui_select_pose(const struct stage_ui_state *st)
{
	int security_weak;
	if (st == NULL) return NAGI_POSE_DEFAULT;
	if (st->screen == STAGE_UI_SCREEN_LOADING) return NAGI_POSE_DEFAULT;

	if (st->modal == STAGE_UI_MODAL_CONFIRM_DISCARD ||
	    st->modal == STAGE_UI_MODAL_CONFIRM_SAFE_BOOT ||
	    st->modal == STAGE_UI_MODAL_CONFIRM_RESTORE ||
	    st->modal == STAGE_UI_MODAL_SAVE_ERROR)
		return NAGI_POSE_CAUTION;

	if (st->modal == STAGE_UI_MODAL_CONFIRM_SAVE) {
		if (uma_split_changed(st))
			return NAGI_POSE_CAUTION;
		security_weak = (!st->edit.sb || st->edit.sb_mode == STAGE_SB_AUDIT || !st->edit.tpm);
		return security_weak ? NAGI_POSE_CAUTION : NAGI_POSE_SECURITY;
	}

	switch (st->focus) {
	case STAGE_UI_ITEM_MEM_SPLIT:
		if (uma_is_ready(st)) {
			if (st->edit_vram_mib == STAGE_UMA_VRAM_12GB)
				return NAGI_POSE_CAUTION;
			return NAGI_POSE_POWER;
		}
		return (!st->edit.sb || !st->edit.tpm) ? NAGI_POSE_CAUTION : NAGI_POSE_DEFAULT;
	case STAGE_UI_ITEM_SB:
	case STAGE_UI_ITEM_SB_MODE:
		if (!st->edit.sb || st->edit.sb_mode == STAGE_SB_AUDIT)
			return NAGI_POSE_CAUTION;
		return NAGI_POSE_SECURITY;
	case STAGE_UI_ITEM_TPM:
		return st->edit.tpm ? NAGI_POSE_SECURITY : NAGI_POSE_CAUTION;
	case STAGE_UI_ITEM_UNLOCK:
		return st->edit.unlock ? NAGI_POSE_POWER : NAGI_POSE_DEFAULT;
	case STAGE_UI_ITEM_IOMMU:
		if (!st->edit.sb || !st->edit.tpm)
			return NAGI_POSE_CAUTION;
		return st->edit.iommu ? NAGI_POSE_SECURITY : NAGI_POSE_DEFAULT;
	case STAGE_UI_ITEM_MASCOT:
		if (!st->edit.sb || !st->edit.tpm)
			return NAGI_POSE_CAUTION;
		return st->edit.ui_mascot ? NAGI_POSE_DEFAULT : NAGI_POSE_CAUTION;
	case STAGE_UI_ITEM_DISCARD:
		return st->dirty ? NAGI_POSE_CAUTION : NAGI_POSE_DEFAULT;
	case STAGE_UI_ITEM_SAVE:
		if (uma_split_changed(st))
			return NAGI_POSE_CAUTION;
		security_weak = (!st->edit.sb || st->edit.sb_mode == STAGE_SB_AUDIT || !st->edit.tpm);
		return security_weak ? NAGI_POSE_CAUTION : NAGI_POSE_SECURITY;
	case STAGE_UI_ITEM_SAFE_BOOT:
		return NAGI_POSE_CAUTION;
	case STAGE_UI_ITEM_RESTORE_CMOS:
		return can_restore_cmos(st) ? NAGI_POSE_CAUTION : NAGI_POSE_DEFAULT;
	case STAGE_UI_ITEM_RESET:
		return NAGI_POSE_CAUTION;
	default:
		if (!st->edit.sb || !st->edit.tpm)
			return NAGI_POSE_CAUTION;
		return NAGI_POSE_DEFAULT;
	}
}

/* ---- state machine ------------------------------------------------------------------------------- */

void stage_ui_state_init(struct stage_ui_state *st, const struct stage_cfg *saved,
			 const struct stage_cfg *effective, const struct stage_ui_hw_info *hw,
			 unsigned timeout_ms)
{
	if (st == NULL) return;
	memset(st, 0, sizeof(*st));
	st->screen = STAGE_UI_SCREEN_LOADING;
	st->focus = STAGE_UI_ITEM_MEM_SPLIT;
	st->modal = STAGE_UI_MODAL_NONE;
	if (saved != NULL) st->saved = *saved;
	else stage_cfg_defaults(&st->saved);
	st->saved.log_mode = stage_cfg_normalize_log_mode(st->saved.log_mode);
	st->saved.ui_timeout_ms = stage_cfg_normalize_timeout(st->saved.ui_timeout_ms);
	st->edit = st->saved;
	if (effective != NULL) st->loading_cfg = *effective;
	else st->loading_cfg = st->saved;
	st->loading_cfg.log_mode = stage_cfg_normalize_log_mode(st->loading_cfg.log_mode);
	st->loading_cfg.ui_timeout_ms = stage_cfg_normalize_timeout(st->loading_cfg.ui_timeout_ms);
	if (hw != NULL) {
		st->hw = *hw;
		if (hw->uma.state == STAGE_UMA_READY &&
		    (hw->uma.current_vram_mib == STAGE_UMA_VRAM_8GB ||
		     hw->uma.current_vram_mib == STAGE_UMA_VRAM_12GB)) {
			st->saved_vram_mib = hw->uma.current_vram_mib;
			st->edit_vram_mib = hw->uma.current_vram_mib;
		}
	} else {
		st->hw.uma.reason = STAGE_UMA_REASON_NOT_BC250;
	}
	st->dirty = 0;
	st->progress_permille = 0;
	st->elapsed_ms = 0;
	st->timeout_ms = stage_cfg_normalize_timeout(timeout_ms);
	st->holiday_mode = st->loading_cfg.ui_holiday ? 1 : 0;
}

static unsigned next_timeout(unsigned cur, int dir)
{
	if (dir < 0) {
		if (cur == 1500u) return 4000u;
		if (cur == 2500u) return 1500u;
		return 2500u;
	}
	if (cur == 1500u) return 2500u;
	if (cur == 2500u) return 4000u;
	return 1500u;
}

static int next_log_mode(int cur, int dir)
{
	int norm = stage_cfg_normalize_log_mode(cur);
	if (dir < 0) {
		if (norm == STAGE_LOG_OFF) return STAGE_LOG_LINE;
		if (norm == STAGE_LOG_END) return STAGE_LOG_OFF;
		return STAGE_LOG_END;
	}
	if (norm == STAGE_LOG_OFF) return STAGE_LOG_END;
	if (norm == STAGE_LOG_END) return STAGE_LOG_LINE;
	return STAGE_LOG_OFF;
}

static void refresh_dirty(struct stage_ui_state *st)
{
	st->dirty = (!stage_cfg_equal(&st->edit, &st->saved) || uma_split_changed(st)) ? 1 : 0;
}

static int is_enter_key(UINT16 scan_code, CHAR16 unicode_char)
{
	return scan_code == 0u && (unicode_char == '\r' || unicode_char == '\n');
}

static int is_space_key(UINT16 scan_code, CHAR16 unicode_char)
{
	return scan_code == 0u && unicode_char == ' ';
}

static int is_esc_key(UINT16 scan_code, CHAR16 unicode_char)
{
	return scan_code == EFI_SCAN_ESC || (scan_code == 0u && unicode_char == 0x1Bu);
}

static int setup_idle_active(const struct stage_ui_state *st)
{
	return st != NULL && st->screen == STAGE_UI_SCREEN_SETUP &&
	       !st->holiday_mode && st->modal == STAGE_UI_MODAL_NONE &&
	       stage_ui_select_pose(st) == NAGI_POSE_DEFAULT;
}

static enum stage_ui_action handle_key_inner(struct stage_ui_state *st, UINT16 scan_code, CHAR16 unicode_char)
{

	if (st->screen == STAGE_UI_SCREEN_LOADING) {
		if (scan_code == EFI_SCAN_F10 || scan_code == EFI_SCAN_F9) {
			st->screen = STAGE_UI_SCREEN_SETUP;
			st->focus = uma_is_ready(st) ? STAGE_UI_ITEM_MEM_SPLIT : STAGE_UI_ITEM_SB;
			st->modal = STAGE_UI_MODAL_NONE;
			st->edit = st->saved;
			st->edit_vram_mib = st->saved_vram_mib;
			if (scan_code == EFI_SCAN_F9)
				st->edit.ui_holiday = st->edit.ui_holiday ? 0 : 1;
			st->holiday_mode = st->edit.ui_holiday ? 1 : 0;
			refresh_dirty(st);
			return STAGE_UI_ACT_ENTER_SETUP;
		}
		if (is_enter_key(scan_code, unicode_char) || is_space_key(scan_code, unicode_char))
			return STAGE_UI_ACT_CONTINUE_BOOT;
		return STAGE_UI_ACT_NONE;
	}

	/* HARD F10 SAFETY RULE: inside Nagi EFI Setup (and all modals), F10 is strictly a NO-OP. */
	if (scan_code == EFI_SCAN_F10)
		return STAGE_UI_ACT_NONE;

	/* Festive Holiday Easter Egg toggle (live inside Setup at any time; persisted on F4 Save). */
	if (scan_code == EFI_SCAN_F9) {
		st->edit.ui_holiday = st->edit.ui_holiday ? 0 : 1;
		st->holiday_mode = st->edit.ui_holiday;
		refresh_dirty(st);
		return STAGE_UI_ACT_TOGGLE_HOLIDAY;
	}

	/* Confirmation and error modals. */
	if (st->modal != STAGE_UI_MODAL_NONE) {
		if (st->modal == STAGE_UI_MODAL_CONFIRM_SAVE) {
			if (is_enter_key(scan_code, unicode_char))
				return STAGE_UI_ACT_SAVE_AND_BOOT;
			if (is_esc_key(scan_code, unicode_char)) {
				st->modal = STAGE_UI_MODAL_NONE;
				return STAGE_UI_ACT_REDRAW;
			}
			return STAGE_UI_ACT_NONE;
		}
		if (st->modal == STAGE_UI_MODAL_CONFIRM_DISCARD) {
			if (is_enter_key(scan_code, unicode_char)) {
				st->edit = st->saved;
				st->edit_vram_mib = st->saved_vram_mib;
				st->holiday_mode = st->edit.ui_holiday ? 1 : 0;
				st->dirty = 0;
				st->modal = STAGE_UI_MODAL_NONE;
				return STAGE_UI_ACT_DISCARD_AND_BOOT;
			}
			if (is_esc_key(scan_code, unicode_char)) {
				st->modal = STAGE_UI_MODAL_NONE;
				return STAGE_UI_ACT_REDRAW;
			}
			return STAGE_UI_ACT_NONE;
		}
		if (st->modal == STAGE_UI_MODAL_CONFIRM_SAFE_BOOT) {
			if (is_enter_key(scan_code, unicode_char)) {
				st->modal = STAGE_UI_MODAL_NONE;
				return STAGE_UI_ACT_SAFE_BOOT;
			}
			if (is_esc_key(scan_code, unicode_char)) {
				st->modal = STAGE_UI_MODAL_NONE;
				return STAGE_UI_ACT_REDRAW;
			}
			return STAGE_UI_ACT_NONE;
		}
		if (st->modal == STAGE_UI_MODAL_CONFIRM_RESTORE) {
			if (is_enter_key(scan_code, unicode_char))
				return STAGE_UI_ACT_RESTORE_CMOS;
			if (is_esc_key(scan_code, unicode_char)) {
				st->modal = STAGE_UI_MODAL_NONE;
				return STAGE_UI_ACT_REDRAW;
			}
			return STAGE_UI_ACT_NONE;
		}
		if (st->modal == STAGE_UI_MODAL_SAVE_ERROR) {
			if (is_enter_key(scan_code, unicode_char) || is_esc_key(scan_code, unicode_char)) {
				st->modal = STAGE_UI_MODAL_NONE;
				return STAGE_UI_ACT_REDRAW;
			}
			return STAGE_UI_ACT_NONE;
		}
		return STAGE_UI_ACT_NONE;
	}

	/* Global Setup shortcuts. */
	if (scan_code == EFI_SCAN_F4) {
		st->modal = STAGE_UI_MODAL_CONFIRM_SAVE;
		return STAGE_UI_ACT_REDRAW;
	}
	if (is_esc_key(scan_code, unicode_char)) {
		if (st->dirty) {
			st->modal = STAGE_UI_MODAL_CONFIRM_DISCARD;
			return STAGE_UI_ACT_REDRAW;
		}
		return STAGE_UI_ACT_DISCARD_AND_BOOT;
	}

	/* Vertical navigation across all rows and buttons. */
	if (scan_code == EFI_SCAN_UP) {
		st->focus = (st->focus == 0) ? (enum stage_ui_item)(STAGE_UI_ITEM_COUNT - 1)
					     : (enum stage_ui_item)(st->focus - 1);
		return STAGE_UI_ACT_REDRAW;
	}
	if (scan_code == EFI_SCAN_DOWN) {
		st->focus = (enum stage_ui_item)(((unsigned)st->focus + 1u) % STAGE_UI_ITEM_COUNT);
		return STAGE_UI_ACT_REDRAW;
	}

	/* Value change (Left/Right/Enter/Space) or action button navigation/activation. */
	{
		int is_left = (scan_code == EFI_SCAN_LEFT);
		int is_right = (scan_code == EFI_SCAN_RIGHT);
		int is_activate = is_enter_key(scan_code, unicode_char) || is_space_key(scan_code, unicode_char);

		if (st->focus < STAGE_UI_ITEM_SAVE) {
			if (!is_left && !is_right && !is_activate) return STAGE_UI_ACT_NONE;
			switch (st->focus) {
			case STAGE_UI_ITEM_MEM_SPLIT:
				if (!uma_is_ready(st)) return STAGE_UI_ACT_NONE;
				st->edit_vram_mib = (st->edit_vram_mib == STAGE_UMA_VRAM_12GB)
							    ? STAGE_UMA_VRAM_8GB
							    : STAGE_UMA_VRAM_12GB;
				break;
			case STAGE_UI_ITEM_SB:
				st->edit.sb = !st->edit.sb;
				break;
			case STAGE_UI_ITEM_SB_MODE:
				st->edit.sb_mode = (st->edit.sb_mode == STAGE_SB_ENFORCE) ? STAGE_SB_AUDIT : STAGE_SB_ENFORCE;
				break;
			case STAGE_UI_ITEM_TPM:
				st->edit.tpm = !st->edit.tpm;
				break;
			case STAGE_UI_ITEM_UNLOCK:
				st->edit.unlock = !st->edit.unlock;
				break;
			case STAGE_UI_ITEM_ACPI:
				st->edit.acpi = !st->edit.acpi;
				break;
			case STAGE_UI_ITEM_IOMMU:
				st->edit.iommu = !st->edit.iommu;
				break;
			case STAGE_UI_ITEM_LOG:
				st->edit.log_mode = next_log_mode(st->edit.log_mode, is_left ? -1 : 1);
				break;
			case STAGE_UI_ITEM_SPLASH:
				st->edit.ui_splash = !st->edit.ui_splash;
				break;
			case STAGE_UI_ITEM_MASCOT:
				st->edit.ui_mascot = !st->edit.ui_mascot;
				break;
			case STAGE_UI_ITEM_TIMEOUT:
				st->edit.ui_timeout_ms = next_timeout(st->edit.ui_timeout_ms, is_left ? -1 : 1);
				break;
			default:
				return STAGE_UI_ACT_NONE;
			}
			refresh_dirty(st);
			return STAGE_UI_ACT_REDRAW;
		}

		/* Horizontal Left/Right between paired action buttons. */
		if (is_left || is_right) {
			if (st->focus == STAGE_UI_ITEM_SAVE && is_right) {
				st->focus = STAGE_UI_ITEM_DISCARD;
				return STAGE_UI_ACT_REDRAW;
			}
			if (st->focus == STAGE_UI_ITEM_DISCARD && is_left) {
				st->focus = STAGE_UI_ITEM_SAVE;
				return STAGE_UI_ACT_REDRAW;
			}
			if (st->focus == STAGE_UI_ITEM_RESTORE_CMOS && is_right) {
				st->focus = STAGE_UI_ITEM_RESET;
				return STAGE_UI_ACT_REDRAW;
			}
			if (st->focus == STAGE_UI_ITEM_RESET && is_left) {
				st->focus = STAGE_UI_ITEM_RESTORE_CMOS;
				return STAGE_UI_ACT_REDRAW;
			}
			return STAGE_UI_ACT_NONE;
		}

		if (!is_activate) return STAGE_UI_ACT_NONE;
		if (st->focus == STAGE_UI_ITEM_SAVE) {
			st->modal = STAGE_UI_MODAL_CONFIRM_SAVE;
			return STAGE_UI_ACT_REDRAW;
		}
		if (st->focus == STAGE_UI_ITEM_DISCARD) {
			if (st->dirty) {
				st->modal = STAGE_UI_MODAL_CONFIRM_DISCARD;
				return STAGE_UI_ACT_REDRAW;
			}
			return STAGE_UI_ACT_DISCARD_AND_BOOT;
		}
		if (st->focus == STAGE_UI_ITEM_SAFE_BOOT) {
			st->modal = STAGE_UI_MODAL_CONFIRM_SAFE_BOOT;
			return STAGE_UI_ACT_REDRAW;
		}
		if (st->focus == STAGE_UI_ITEM_RESTORE_CMOS) {
			if (!can_restore_cmos(st)) return STAGE_UI_ACT_NONE;
			st->modal = STAGE_UI_MODAL_CONFIRM_RESTORE;
			return STAGE_UI_ACT_REDRAW;
		}
		if (st->focus == STAGE_UI_ITEM_RESET) {
			stage_cfg_defaults(&st->edit);
			st->holiday_mode = st->edit.ui_holiday ? 1 : 0;
			if (uma_is_ready(st))
				st->edit_vram_mib = STAGE_UMA_VRAM_8GB;
			refresh_dirty(st);
			return STAGE_UI_ACT_REDRAW;
		}
	}
	return STAGE_UI_ACT_NONE;
}

enum stage_ui_action stage_ui_handle_key(struct stage_ui_state *st, UINT16 scan_code, CHAR16 unicode_char)
{
	int was_idle;
	enum stage_ui_action act;
	if (st == NULL) return STAGE_UI_ACT_NONE;
	was_idle = setup_idle_active(st);
	act = handle_key_inner(st, scan_code, unicode_char);
	if (act != STAGE_UI_ACT_NONE) {
		int now_idle = setup_idle_active(st);
		if (!was_idle || !now_idle)
			st->idle_elapsed_ms = 0u;
	}
	return act;
}

/* ---- 2D drawing primitives on the 760x528 logical canvas ----------------------------------------- */

static void draw_pixel(EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb, unsigned x, unsigned y, EFI_GRAPHICS_OUTPUT_BLT_PIXEL c)
{
	if (x < STAGE_UI_CANVAS_W && y < STAGE_UI_CANVAS_H)
		fb[y * STAGE_UI_CANVAS_W + x] = c;
}

static void fill_rect(EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb, unsigned x, unsigned y, unsigned w, unsigned h,
		      EFI_GRAPHICS_OUTPUT_BLT_PIXEL c)
{
	unsigned row, col, x2, y2;
	if (x >= STAGE_UI_CANVAS_W || y >= STAGE_UI_CANVAS_H || w == 0 || h == 0) return;
	x2 = x + w > STAGE_UI_CANVAS_W ? STAGE_UI_CANVAS_W : x + w;
	y2 = y + h > STAGE_UI_CANVAS_H ? STAGE_UI_CANVAS_H : y + h;
	for (row = y; row < y2; row++) {
		EFI_GRAPHICS_OUTPUT_BLT_PIXEL *dst = fb + row * STAGE_UI_CANVAS_W + x;
		for (col = x; col < x2; col++) *dst++ = c;
	}
}

static void stroke_rect(EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb, unsigned x, unsigned y, unsigned w, unsigned h,
			EFI_GRAPHICS_OUTPUT_BLT_PIXEL c)
{
	if (w == 0 || h == 0) return;
	fill_rect(fb, x, y, w, 1u, c);
	fill_rect(fb, x, y + h - 1u, w, 1u, c);
	fill_rect(fb, x, y, 1u, h, c);
	fill_rect(fb, x + w - 1u, y, 1u, h, c);
}

static void draw_card(EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb, unsigned x, unsigned y, unsigned w, unsigned h,
		      EFI_GRAPHICS_OUTPUT_BLT_PIXEL fill, EFI_GRAPHICS_OUTPUT_BLT_PIXEL border,
		      EFI_GRAPHICS_OUTPUT_BLT_PIXEL outer)
{
	fill_rect(fb, x, y, w, h, fill);
	stroke_rect(fb, x, y, w, h, border);
	if (w >= 4u && h >= 4u) {
		draw_pixel(fb, x, y, outer);
		draw_pixel(fb, x + w - 1u, y, outer);
		draw_pixel(fb, x, y + h - 1u, outer);
		draw_pixel(fb, x + w - 1u, y + h - 1u, outer);
	}
}

static void draw_corner_brackets(EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb, unsigned x, unsigned y, unsigned w, unsigned h,
				 unsigned len, EFI_GRAPHICS_OUTPUT_BLT_PIXEL c)
{
	fill_rect(fb, x, y, len, 2u, c);
	fill_rect(fb, x, y, 2u, len, c);
	fill_rect(fb, x + w - len, y, len, 2u, c);
	fill_rect(fb, x + w - 2u, y, 2u, len, c);
	fill_rect(fb, x, y + h - 2u, len, 2u, c);
	fill_rect(fb, x, y + h - len, 2u, len, c);
	fill_rect(fb, x + w - len, y + h - 2u, len, 2u, c);
	fill_rect(fb, x + w - 2u, y + h - len, 2u, len, c);
}

static void draw_char_scaled(EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb, unsigned x, unsigned y, char ch,
			     EFI_GRAPHICS_OUTPUT_BLT_PIXEL fg, unsigned scale)
{
	unsigned uc = (unsigned char)ch;
	const unsigned char *glyph;
	unsigned row, col;
	if (scale == 0) scale = 1u;
	if (uc < STAGE_UI_FONT_FIRST || uc > STAGE_UI_FONT_LAST) uc = '?';
	glyph = stage_ui_font[uc - STAGE_UI_FONT_FIRST];
	for (row = 0; row < STAGE_UI_FONT_H; row++) {
		unsigned char bits = glyph[row];
		if (!bits) continue;
		for (col = 0; col < STAGE_UI_FONT_W; col++) {
			if (bits & (0x80u >> col))
				fill_rect(fb, x + col * scale, y + row * scale, scale, scale, fg);
		}
	}
}

static unsigned text_width(const char *s, unsigned scale)
{
	if (s == NULL) return 0;
	return (unsigned)strlen(s) * STAGE_UI_FONT_W * (scale ? scale : 1u);
}

static void draw_text(EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb, unsigned x, unsigned y, const char *s,
		      EFI_GRAPHICS_OUTPUT_BLT_PIXEL fg, unsigned scale)
{
	unsigned step;
	if (s == NULL) return;
	if (scale == 0) scale = 1u;
	step = STAGE_UI_FONT_W * scale;
	while (*s) {
		draw_char_scaled(fb, x, y, *s++, fg, scale);
		x += step;
	}
}

static void draw_text_centered(EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb, unsigned x, unsigned w, unsigned y,
			       const char *s, EFI_GRAPHICS_OUTPUT_BLT_PIXEL fg, unsigned scale)
{
	unsigned tw = text_width(s, scale);
	unsigned dx = tw < w ? x + (w - tw) / 2u : x;
	draw_text(fb, dx, y, s, fg, scale);
}

static void draw_text_wrapped(EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb, unsigned x, unsigned y, unsigned max_chars,
			      unsigned max_lines, unsigned line_h, const char *s, EFI_GRAPHICS_OUTPUT_BLT_PIXEL fg)
{
	unsigned line = 0;
	if (s == NULL || max_chars == 0) return;
	while (*s && line < max_lines) {
		char buf[64];
		size_t n = 0, break_at = 0;
		size_t limit = max_chars < sizeof(buf) - 1u ? max_chars : sizeof(buf) - 1u;
		while (*s == ' ') s++;
		if (!*s) break;
		while (s[n] && s[n] != '\n' && n < limit) {
			if (s[n] == ' ') break_at = n;
			n++;
		}
		if (s[n] && s[n] != '\n' && s[n] != ' ' && break_at > 0)
			n = break_at;
		memcpy(buf, s, n);
		buf[n] = 0;
		draw_text(fb, x, y + line * line_h, buf, fg, 1u);
		s += n;
		if (*s == '\n' || *s == ' ') s++;
		line++;
	}
}

static void draw_pill(EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb, unsigned x, unsigned y, unsigned w, unsigned h,
		      const char *label, EFI_GRAPHICS_OUTPUT_BLT_PIXEL fg, EFI_GRAPHICS_OUTPUT_BLT_PIXEL bg,
		      EFI_GRAPHICS_OUTPUT_BLT_PIXEL border, EFI_GRAPHICS_OUTPUT_BLT_PIXEL outer, int with_dot)
{
	draw_card(fb, x, y, w, h, bg, border, outer);
	if (with_dot) {
		fill_rect(fb, x + 10u, y + (h - 6u) / 2u, 6u, 6u, fg);
		draw_text_centered(fb, x + 18u, w > 22u ? w - 22u : w, y + (h - STAGE_UI_FONT_H) / 2u, label, fg, 1u);
	} else {
		draw_text_centered(fb, x, w, y + (h - STAGE_UI_FONT_H) / 2u, label, fg, 1u);
	}
}

static void draw_art_portrait(EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb, unsigned x, unsigned y,
			      const struct nagi_pose_art *art, EFI_GRAPHICS_OUTPUT_BLT_PIXEL bg_col,
			      int remap_bg)
{
	unsigned py, px;
	if (art == NULL) return;
	if (!stage_ui_rle_decode(art->rle, art->rle_bytes, pose_decode_buf, sizeof(pose_decode_buf))) {
		fill_rect(fb, x, y, NAGI_ART_WIDTH, NAGI_ART_HEIGHT, bg_col);
		return;
	}
	for (py = 0; py < NAGI_ART_HEIGHT; py++) {
		unsigned dy = y + py;
		const unsigned char *src_row = pose_decode_buf + py * NAGI_ART_WIDTH;
		if (dy >= STAGE_UI_CANVAS_H) break;
		for (px = 0; px < NAGI_ART_WIDTH; px++) {
			unsigned dx = x + px;
			unsigned idx;
			if (dx >= STAGE_UI_CANVAS_W) break;
			idx = src_row[px] & 0x7Fu;
			if (idx == 0u && remap_bg)
				fb[dy * STAGE_UI_CANVAS_W + dx] = bg_col;
			else
				fb[dy * STAGE_UI_CANVAS_W + dx] =
					px_rgb(art->palette[idx][0], art->palette[idx][1], art->palette[idx][2]);
		}
	}
}

static void draw_pose_portrait(EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb, unsigned x, unsigned y,
			       enum nagi_pose pose, EFI_GRAPHICS_OUTPUT_BLT_PIXEL bg_col, int remap_bg)
{
	draw_art_portrait(fb, x, y, stage_ui_art_get(pose), bg_col, remap_bg);
}

static void draw_fullbody_slice(EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb, unsigned x, unsigned y,
				unsigned pan_y, int holiday, EFI_GRAPHICS_OUTPUT_BLT_PIXEL bg_col)
{
	unsigned max_y = NAGI_FULLBODY_H > NAGI_ART_HEIGHT ? (NAGI_FULLBODY_H - NAGI_ART_HEIGHT) : 0u;
	const unsigned char *buf = holiday ? holiday_fullbody_decode_buf : fullbody_decode_buf;
	const unsigned char (*pal)[3] = holiday ? nagi_holiday_fullbody_pal : nagi_fullbody_pal;
	unsigned py, px;
	if (!ensure_fullbody_decoded(holiday)) {
		if (holiday)
			draw_art_portrait(fb, x, y, stage_ui_holiday_art_get(NAGI_HOLIDAY_POSE_DEFAULT), bg_col, 0);
		else
			draw_pose_portrait(fb, x, y, NAGI_POSE_DEFAULT, bg_col, 0);
		return;
	}
	if (pan_y > max_y) pan_y = max_y;
	for (py = 0u; py < NAGI_ART_HEIGHT; py++) {
		unsigned dy = y + py;
		const unsigned char *src_row = buf + (size_t)(pan_y + py) * NAGI_FULLBODY_W;
		if (dy >= STAGE_UI_CANVAS_H) break;
		for (px = 0u; px < NAGI_ART_WIDTH; px++) {
			unsigned dx = x + px;
			unsigned idx;
			if (dx >= STAGE_UI_CANVAS_W) break;
			idx = src_row[px] & 0x7Fu;
			fb[dy * STAGE_UI_CANVAS_W + dx] =
				px_rgb(pal[idx][0], pal[idx][1], pal[idx][2]);
		}
	}
}

/* Subtle deterministic snowfall rendered strictly in the outer margins around the card. */
static void draw_holiday_snow_margins(EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb,
				      unsigned card_x, unsigned card_y, unsigned card_w, unsigned card_h,
				      unsigned frame, EFI_GRAPHICS_OUTPUT_BLT_PIXEL bg_col)
{
	static const unsigned short flakes[48][3] = {
		/* { base_x, base_y, packed: speed(1..3) | (size(1..2) << 4) | (bright(0..1) << 8) } */
		{  12u,  17u, 0x111u }, {  48u,  83u, 0x012u }, {  94u, 211u, 0x121u }, { 142u, 377u, 0x011u },
		{ 188u,  41u, 0x112u }, { 236u, 492u, 0x021u }, { 284u, 155u, 0x111u }, { 332u, 419u, 0x012u },
		{ 380u,  19u, 0x121u }, { 428u, 293u, 0x011u }, { 476u, 505u, 0x112u }, { 524u,  99u, 0x021u },
		{ 572u, 341u, 0x111u }, { 620u,  27u, 0x012u }, { 668u, 463u, 0x121u }, { 716u, 187u, 0x011u },
		{ 748u,  61u, 0x122u }, {   7u, 139u, 0x011u }, {  18u, 257u, 0x121u }, {   5u, 389u, 0x012u },
		{  15u, 471u, 0x111u }, { 742u, 143u, 0x112u }, { 752u, 231u, 0x021u }, { 739u, 317u, 0x111u },
		{ 750u, 403u, 0x012u }, { 744u, 497u, 0x121u }, {  66u, 501u, 0x111u }, { 118u,  11u, 0x022u },
		{ 164u, 513u, 0x112u }, { 212u,  23u, 0x011u }, { 260u, 499u, 0x121u }, { 308u,   9u, 0x012u },
		{ 356u, 517u, 0x111u }, { 404u,  31u, 0x021u }, { 452u, 495u, 0x112u }, { 500u,  15u, 0x011u },
		{ 548u, 511u, 0x121u }, { 596u,  25u, 0x012u }, { 644u, 503u, 0x111u }, { 692u,  13u, 0x021u },
		{  21u,  73u, 0x112u }, {   9u, 319u, 0x021u }, { 737u,  89u, 0x111u }, { 754u, 349u, 0x012u },
		{  34u,   6u, 0x111u }, { 724u, 520u, 0x121u }, {  10u, 199u, 0x012u }, { 746u, 275u, 0x111u }
	};
	const EFI_GRAPHICS_OUTPUT_BLT_PIXEL snow_bright = px_rgb(0xF8u, 0xFAu, 0xFCu);
	const EFI_GRAPHICS_OUTPUT_BLT_PIXEL snow_soft = px_rgb(0xD6u, 0xC2u, 0xCEu);
	unsigned i;

	/* Clear the 4 thin margin strips around the card back to bg_col. */
	if (card_y > 0u)
		fill_rect(fb, 0u, 0u, STAGE_UI_CANVAS_W, card_y, bg_col);
	if (card_y + card_h < STAGE_UI_CANVAS_H)
		fill_rect(fb, 0u, card_y + card_h, STAGE_UI_CANVAS_W, STAGE_UI_CANVAS_H - (card_y + card_h), bg_col);
	if (card_x > 0u)
		fill_rect(fb, 0u, card_y, card_x, card_h, bg_col);
	if (card_x + card_w < STAGE_UI_CANVAS_W)
		fill_rect(fb, card_x + card_w, card_y, STAGE_UI_CANVAS_W - (card_x + card_w), card_h, bg_col);

	/* Plot flakes that fall strictly outside the card rectangle. */
	for (i = 0u; i < 48u; i++) {
		unsigned bx = flakes[i][0];
		unsigned by = flakes[i][1];
		unsigned flags = flakes[i][2];
		unsigned speed = flags & 0x0Fu;
		unsigned sz = (flags >> 4) & 0x0Fu;
		EFI_GRAPHICS_OUTPUT_BLT_PIXEL col = (flags & 0x100u) ? snow_bright : snow_soft;
		unsigned drift = ((frame / 4u + i) % 5u);
		unsigned sx = (bx + (drift > 2u ? 4u - drift : drift)) % STAGE_UI_CANVAS_W;
		unsigned sy = (by + frame * speed) % STAGE_UI_CANVAS_H;
		/* Keep canvas[0] pure bg_col so stage_ui_present(clear_bg=1) always fills with exact bg. */
		if (sx < 2u && sy < 2u) continue;
		if (sx + sz > card_x && sx < card_x + card_w &&
		    sy + sz > card_y && sy < card_y + card_h)
			continue;
		fill_rect(fb, sx, sy, sz, sz, col);
	}
}

static EFI_STATUS present_holiday_snow_margins(EFI_GRAPHICS_OUTPUT_PROTOCOL *gop,
					       const EFI_GRAPHICS_OUTPUT_BLT_PIXEL *canvas,
					       EFI_GRAPHICS_OUTPUT_BLT_PIXEL *strip, unsigned strip_rows,
					       unsigned card_x, unsigned card_y, unsigned card_w, unsigned card_h)
{
	EFI_STATUS s;
	if (card_y > 0u) {
		s = stage_ui_present_rect(gop, canvas, strip, strip_rows, 0u, 0u, STAGE_UI_CANVAS_W, card_y);
		if (EFI_ERROR(s)) return s;
	}
	if (card_y + card_h < STAGE_UI_CANVAS_H) {
		s = stage_ui_present_rect(gop, canvas, strip, strip_rows, 0u, card_y + card_h,
					  STAGE_UI_CANVAS_W, STAGE_UI_CANVAS_H - (card_y + card_h));
		if (EFI_ERROR(s)) return s;
	}
	if (card_x > 0u) {
		s = stage_ui_present_rect(gop, canvas, strip, strip_rows, 0u, card_y, card_x, card_h);
		if (EFI_ERROR(s)) return s;
	}
	if (card_x + card_w < STAGE_UI_CANVAS_W) {
		s = stage_ui_present_rect(gop, canvas, strip, strip_rows, card_x + card_w, card_y,
					  STAGE_UI_CANVAS_W - (card_x + card_w), card_h);
		if (EFI_ERROR(s)) return s;
	}
	return EFI_SUCCESS;
}

static void dim_canvas(EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb)
{
	size_t i, total = (size_t)STAGE_UI_CANVAS_W * (size_t)STAGE_UI_CANVAS_H;
	for (i = 0; i < total; i++) {
		fb[i].Red >>= 1;
		fb[i].Green >>= 1;
		fb[i].Blue >>= 1;
	}
}

static void format_hw_strip(const struct stage_ui_hw_info *hw, char *out, size_t cap)
{
	char board[24];
	char vram[16];
	char cpu[20];

	if (hw != NULL && hw->board_is_bc250) {
		if (hw->bios_id > 0u)
			efl_format(board, sizeof(board), "BC-250 P%u.00", hw->bios_id);
		else
			efl_format(board, sizeof(board), "BC-250");
	} else {
		efl_format(board, sizeof(board), "Generic UEFI");
	}

	if (hw != NULL && hw->uma.state == STAGE_UMA_READY && hw->uma.current_vram_mib > 0u)
		efl_format(vram, sizeof(vram), "%u GB", hw->uma.current_vram_mib / 1024u);
	else
		efl_format(vram, sizeof(vram), "N/A");

	if (hw != NULL && hw->cpu_threads > 0u) {
		if (hw->board_is_bc250 && hw->cpu_threads >= 2u && (hw->cpu_threads % 2u) == 0u)
			efl_format(cpu, sizeof(cpu), " | CPU: %uC/%uT", hw->cpu_threads / 2u, hw->cpu_threads);
		else
			efl_format(cpu, sizeof(cpu), " | CPU: %uT", hw->cpu_threads);
	} else {
		cpu[0] = 0;
	}

	efl_format(out, cap, "BOARD: %s | VRAM: %s%s", board, vram, cpu);
}

/* ---- Loading Screen renderer --------------------------------------------------------------------- */

#define LOAD_OY			14u
#define LOAD_CARD_X		26u
#define LOAD_CARD_Y		(24u + LOAD_OY)
#define LOAD_CARD_W		708u
#define LOAD_CARD_H		452u
#define LOAD_PORTRAIT_X		60u
#define LOAD_PORTRAIT_Y		(132u + LOAD_OY)
#define LOAD_CAPTION_X		52u
#define LOAD_CAPTION_Y		(340u + LOAD_OY)
#define LOAD_CAPTION_W		208u
#define LOAD_CAPTION_H		16u
#define LOAD_COUNTDOWN_X	620u
#define LOAD_COUNTDOWN_Y	(372u + LOAD_OY)
#define LOAD_COUNTDOWN_W	88u
#define LOAD_COUNTDOWN_H	16u
#define LOAD_BAR_X		52u
#define LOAD_BAR_Y		(396u + LOAD_OY)
#define LOAD_BAR_W		656u
#define LOAD_BAR_H		16u

static void render_loading_portrait(const struct stage_ui_state *st, EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb,
				    int redraw_caption)
{
	struct ui_theme th = ui_theme_get(st->holiday_mode);
	int is_finale = loading_is_finale(st);
	if (is_finale) {
		if (st->holiday_mode)
			draw_art_portrait(fb, LOAD_PORTRAIT_X, LOAD_PORTRAIT_Y,
					  stage_ui_holiday_art_get(NAGI_HOLIDAY_POSE_DEFAULT), th.bg, 0);
		else
			draw_pose_portrait(fb, LOAD_PORTRAIT_X, LOAD_PORTRAIT_Y, NAGI_POSE_DEFAULT, th.bg, 0);
	} else {
		unsigned max_y = NAGI_FULLBODY_H > NAGI_ART_HEIGHT ? (NAGI_FULLBODY_H - NAGI_ART_HEIGHT) : 0u;
		unsigned pan_y = stage_ui_pan_y(st->elapsed_ms, st->timeout_ms, max_y);
		draw_fullbody_slice(fb, LOAD_PORTRAIT_X, LOAD_PORTRAIT_Y, pan_y, st->holiday_mode, th.bg);
	}
	if (redraw_caption) {
		fill_rect(fb, LOAD_CAPTION_X, LOAD_CAPTION_Y, LOAD_CAPTION_W, LOAD_CAPTION_H, th.panel);
		if (is_finale)
			draw_text_centered(fb, LOAD_CAPTION_X, LOAD_CAPTION_W, LOAD_CAPTION_Y,
					   st->holiday_mode ? "NAGI // MERRY BOOT!" : "NAGI // BOOT READY",
					   th.accent, 1u);
		else
			draw_text_centered(fb, LOAD_CAPTION_X, LOAD_CAPTION_W, LOAD_CAPTION_Y,
					   st->holiday_mode ? "NAGI // HOLIDAY INIT" : "NAGI // PRE-OS INIT",
					   st->holiday_mode ? th.accent : th.primary, 1u);
	}
}

static void render_loading_progress(const struct stage_ui_state *st, EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb)
{
	struct ui_theme th = ui_theme_get(st->holiday_mode);
	unsigned bar_w = 648u, fill_w;
	unsigned rem_ms;
	char countdown[24];

	rem_ms = st->elapsed_ms < st->timeout_ms ? st->timeout_ms - st->elapsed_ms : 0u;
	efl_format(countdown, sizeof(countdown), "%u.%us", rem_ms / 1000u, (rem_ms % 1000u) / 100u);
	fill_rect(fb, LOAD_COUNTDOWN_X, LOAD_COUNTDOWN_Y, LOAD_COUNTDOWN_W, LOAD_COUNTDOWN_H, th.panel);
	draw_text(fb, 708u - text_width(countdown, 1u), LOAD_COUNTDOWN_Y, countdown, th.muted, 1u);

	draw_card(fb, LOAD_BAR_X, LOAD_BAR_Y, LOAD_BAR_W, LOAD_BAR_H, th.bg, th.border, th.panel);
	fill_w = (bar_w * (st->progress_permille > 1000u ? 1000u : st->progress_permille)) / 1000u;
	if (fill_w > 0u) {
		fill_rect(fb, 56u, 400u + LOAD_OY, fill_w, 8u, th.primary);
		if (fill_w >= 6u)
			fill_rect(fb, 56u + fill_w - 6u, 400u + LOAD_OY, 6u, 8u, th.accent);
	}
}

static void render_loading_screen(const struct stage_ui_state *st, EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb)
{
	struct ui_theme th = ui_theme_get(st->holiday_mode);
	const struct stage_cfg *cfg = &st->loading_cfg;
	const unsigned oy = LOAD_OY;	/* vertically centered inside 760x528 */
	char hw_line[80];

	fill_rect(fb, 0, 0, STAGE_UI_CANVAS_W, STAGE_UI_CANVAS_H, th.bg);
	if (st->holiday_mode)
		draw_holiday_snow_margins(fb, LOAD_CARD_X, LOAD_CARD_Y, LOAD_CARD_W, LOAD_CARD_H,
					  st->snow_frame, th.bg);

	/* Main branding card. */
	draw_card(fb, LOAD_CARD_X, LOAD_CARD_Y, LOAD_CARD_W, LOAD_CARD_H, th.panel, th.border, th.bg);
	/* Top split accent stripe (amber/gold Nagi left, cyan/crimson firmware right). */
	fill_rect(fb, 27u, 25u + oy, 196u, 3u, th.accent);
	fill_rect(fb, 223u, 25u + oy, 510u, 3u, th.primary);

	/* Title bar. */
	draw_text(fb, 52u, 44u + oy, "NAGI", th.accent, 2u);
	draw_text(fb, 52u + 4u * 16u, 44u + oy, " // ", th.primary, 2u);
	draw_text(fb, 52u + 8u * 16u, 44u + oy,
		  st->holiday_mode ? "BC-250 HOLIDAY" : "BC-250 EFI STAGE", th.text, 2u);
	format_hw_strip(&st->hw, hw_line, sizeof(hw_line));
	draw_text(fb, 52u, 82u + oy, hw_line, th.muted, 1u);
	draw_pill(fb, 594u, 48u + oy, 114u, 24u, "PRE-OS v" STAGE_VERSION,
		  st->holiday_mode ? th.accent : th.primary,
		  st->holiday_mode ? th.accent_bg : th.primary_bg,
		  st->holiday_mode ? th.accent : th.primary, th.panel, 0);
	fill_rect(fb, 52u, 108u + oy, 656u, 1u, th.border);

	/* Left column (optional Nagi portrait viewport) + right/full-width boot module status pills. */
	{
		unsigned mod_x = cfg->ui_mascot ? 282u : 52u;
		unsigned mod_w = cfg->ui_mascot ? 426u : 656u;

		if (cfg->ui_mascot) {
			draw_card(fb, 52u, 124u + oy, 208u, 208u, th.bg, th.border, th.panel);
			render_loading_portrait(st, fb, 1);
			draw_corner_brackets(fb, 52u, 124u + oy, 208u, 208u, 12u,
					     st->holiday_mode ? th.accent : th.primary);
		}

		draw_text(fb, mod_x, 124u + oy, "ACTIVE MODULES & BOOT PROFILE", th.muted, 1u);

		/* Pill 1: Secure Boot */
		draw_card(fb, mod_x, 148u + oy, mod_w, 44u, th.panel_deep, th.border, th.panel);
		draw_text(fb, mod_x + 16u, 162u + oy, "Secure Boot", th.text, 1u);
		if (!cfg->sb)
			draw_pill(fb, 574u, 158u + oy, 122u, 24u, "OFF", th.caution, th.caution_bg, th.caution, th.panel_deep, 1);
		else if (cfg->sb_mode == STAGE_SB_ENFORCE)
			draw_pill(fb, 574u, 158u + oy, 122u, 24u, "ENFORCE", th.primary, th.primary_bg, th.primary, th.panel_deep, 1);
		else
			draw_pill(fb, 574u, 158u + oy, 122u, 24u, "AUDIT", th.accent, th.accent_bg, th.accent, th.panel_deep, 1);

		/* Pill 2: Pre-OS TPM */
		draw_card(fb, mod_x, 202u + oy, mod_w, 44u, th.panel_deep, th.border, th.panel);
		draw_text(fb, mod_x + 16u, 216u + oy, "Pre-OS TPM", th.text, 1u);
		if (cfg->tpm)
			draw_pill(fb, 574u, 212u + oy, 122u, 24u, "ENABLED", th.primary, th.primary_bg, th.primary, th.panel_deep, 1);
		else
			draw_pill(fb, 574u, 212u + oy, 122u, 24u, "OFF", th.caution, th.caution_bg, th.caution, th.panel_deep, 1);

		/* Pill 3: 8-Core Unlock */
		draw_card(fb, mod_x, 256u + oy, mod_w, 44u, th.panel_deep, th.border, th.panel);
		draw_text(fb, mod_x + 16u, 270u + oy, "8-Core Unlock", th.text, 1u);
		if (cfg->unlock)
			draw_pill(fb, 574u, 266u + oy, 122u, 24u, "ACTIVE", th.accent, th.accent_bg, th.accent, th.panel_deep, 1);
		else
			draw_pill(fb, 574u, 266u + oy, 122u, 24u, "STOCK 6C", th.muted, th.muted_bg, th.border, th.panel_deep, 1);

		/* Pill 4: ACPI + IOMMU */
		draw_card(fb, mod_x, 310u + oy, mod_w, 44u, th.panel_deep, th.border, th.panel);
		draw_text(fb, mod_x + 16u, 324u + oy, "ACPI & IOMMU", th.text, 1u);
		if (cfg->acpi && cfg->iommu)
			draw_pill(fb, 574u, 320u + oy, 122u, 24u, "ENABLED", th.primary, th.primary_bg, th.primary, th.panel_deep, 1);
		else if (cfg->acpi || cfg->iommu)
			draw_pill(fb, 574u, 320u + oy, 122u, 24u, "PARTIAL", th.accent, th.accent_bg, th.accent, th.panel_deep, 1);
		else
			draw_pill(fb, 574u, 320u + oy, 122u, 24u, "OFF", th.muted, th.muted_bg, th.border, th.panel_deep, 1);
	}

	/* Progress bar. */
	draw_text(fb, 52u, LOAD_COUNTDOWN_Y, "Preparing Windows Boot Manager...", th.text, 1u);
	render_loading_progress(st, fb);

	/* Footer prompt. */
	fill_rect(fb, 52u, 428u + oy, 656u, 1u, th.border);
	{
		const char *p1 = "Press ";
		const char *p2 = "[F10]";
		const char *p3 = " for Nagi EFI Setup  |  ";
		const char *p4 = "[Enter]";
		const char *p5 = "/";
		const char *p6 = "[Space]";
		const char *p7 = " Boot Now";
		unsigned total_w = text_width(p1, 1u) + text_width(p2, 1u) + text_width(p3, 1u) +
				   text_width(p4, 1u) + text_width(p5, 1u) + text_width(p6, 1u) +
				   text_width(p7, 1u);
		unsigned sx = 26u + (708u - total_w) / 2u;
		draw_text(fb, sx, 442u + oy, p1, th.muted, 1u);
		sx += text_width(p1, 1u);
		draw_text(fb, sx, 442u + oy, p2, th.accent, 1u);
		sx += text_width(p2, 1u);
		draw_text(fb, sx, 442u + oy, p3, th.text, 1u);
		sx += text_width(p3, 1u);
		draw_text(fb, sx, 442u + oy, p4, th.accent, 1u);
		sx += text_width(p4, 1u);
		draw_text(fb, sx, 442u + oy, p5, th.muted, 1u);
		sx += text_width(p5, 1u);
		draw_text(fb, sx, 442u + oy, p6, th.accent, 1u);
		sx += text_width(p6, 1u);
		draw_text(fb, sx, 442u + oy, p7, th.muted, 1u);
	}
}

/* ---- Setup Screen renderer ----------------------------------------------------------------------- */

#define SETUP_CARD_X		14u
#define SETUP_CARD_Y		10u
#define SETUP_CARD_W		732u
#define SETUP_CARD_H		508u
#define SETUP_PORTRAIT_X	522u
#define SETUP_PORTRAIT_Y	93u

static void render_setup_portrait(const struct stage_ui_state *st, EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb,
				  enum nagi_pose pose)
{
	struct ui_theme th = ui_theme_get(st->holiday_mode);
	if (st->holiday_mode) {
		draw_art_portrait(fb, SETUP_PORTRAIT_X, SETUP_PORTRAIT_Y,
				  stage_ui_holiday_art_get((enum nagi_holiday_pose)pose), th.bg, 0);
	} else if (pose == NAGI_POSE_DEFAULT) {
		unsigned frame = stage_ui_idle_frame(st->idle_elapsed_ms);
		draw_art_portrait(fb, SETUP_PORTRAIT_X, SETUP_PORTRAIT_Y,
				  stage_ui_idle_art_get(frame), th.bg, 0);
	} else {
		draw_pose_portrait(fb, SETUP_PORTRAIT_X, SETUP_PORTRAIT_Y, pose, th.bg, 0);
	}
}

static EFI_GRAPHICS_OUTPUT_BLT_PIXEL pose_accent(const struct ui_theme *th, enum nagi_pose pose, int holiday)
{
	switch (pose) {
	case NAGI_POSE_SECURITY: return th->primary;
	case NAGI_POSE_CAUTION: return th->caution;
	case NAGI_POSE_POWER: return th->accent;
	default: return holiday ? th->accent : th->primary;
	}
}

static const char *pose_badge(const struct stage_ui_state *st, enum nagi_pose pose)
{
	if (st != NULL && st->modal == STAGE_UI_MODAL_NONE && st->focus == STAGE_UI_ITEM_MEM_SPLIT && uma_is_ready(st))
		return st->edit_vram_mib == STAGE_UMA_VRAM_12GB ? "NAGI // 4G RAM!" : "NAGI // 8G+8G";
	switch (pose) {
	case NAGI_POSE_SECURITY: return "NAGI // SECURE";
	case NAGI_POSE_CAUTION: return "NAGI // CAUTION";
	case NAGI_POSE_POWER: return "NAGI // 8-CORE";
	default: return (st != NULL && st->holiday_mode) ? "NAGI // MERRY BOOT!" : "NAGI // READY";
	}
}

static const char *log_mode_label(int mode)
{
	int norm = stage_cfg_normalize_log_mode(mode);
	if (norm == STAGE_LOG_OFF) return "Off";
	if (norm == STAGE_LOG_LINE) return "Per-Line";
	return "End";
}

void stage_ui_mem_split_label(const struct stage_ui_state *st, char *out, size_t cap)
{
	if (out == NULL || cap == 0u) return;
	out[0] = 0;
	if (st == NULL || !st->hw.board_is_bc250) {
		efl_format(out, cap, "N/A (not BC-250)");
		return;
	}
	if (uma_is_ready(st)) {
		efl_format(out, cap, "%s",
			   st->edit_vram_mib == STAGE_UMA_VRAM_12GB ? "4 GB / 12 GB" : "8 GB / 8 GB");
		return;
	}
	switch (st->hw.uma.reason) {
	case STAGE_UMA_REASON_NOT_BC250:
		efl_format(out, cap, "N/A (not BC-250)");
		break;
	case STAGE_UMA_REASON_UNQUALIFIED_BIOS:
		efl_format(out, cap, "N/A (BIOS unverified)");
		break;
	case STAGE_UMA_REASON_NO_CMOS_IO:
	case STAGE_UMA_REASON_CMOS_READ_FAIL:
		efl_format(out, cap, "N/A (CMOS read err)");
		break;
	case STAGE_UMA_REASON_INVALID_BLOCK:
		efl_format(out, cap, "N/A (no ABL block)");
		break;
	case STAGE_UMA_REASON_UNSUPPORTED_VRAM:
		if (st->hw.uma.observed_vram_mib > 0u)
			efl_format(out, cap, "N/A (%u MB VRAM)", st->hw.uma.observed_vram_mib);
		else
			efl_format(out, cap, "N/A (custom VRAM)");
		break;
	default:
		if (st->hw.bios_id == 0u)
			efl_format(out, cap, "N/A (BIOS unverified)");
		else
			efl_format(out, cap, "N/A (no ABL block)");
		break;
	}
}

const char *stage_ui_setup_help_text(const struct stage_ui_state *st)
{
	if (st == NULL)
		return "Use arrow keys to navigate and Space/Enter to change values.";
	if (st->modal == STAGE_UI_MODAL_CONFIRM_SAVE) {
		return uma_split_changed(st)
			? "Backs up ABL CMOS to ESP, writes new split, then warm-restarts board."
			: "Confirm to write bc250-stage.cfg on ESP and continue boot.";
	}
	if (st->modal == STAGE_UI_MODAL_CONFIRM_DISCARD)
		return "Your unsaved edits will be discarded and boot will proceed.";
	if (st->modal == STAGE_UI_MODAL_CONFIRM_SAFE_BOOT)
		return "One-time bypass: skips all stage modules without editing config.";
	if (st->modal == STAGE_UI_MODAL_CONFIRM_RESTORE)
		return "Validates abl-cmos.bak, restores ABL CMOS, and restarts board.";
	if (st->modal == STAGE_UI_MODAL_SAVE_ERROR)
		return st->error_msg[0] ? st->error_msg : "Action failed. Check ESP write access.";

	switch (st->focus) {
	case STAGE_UI_ITEM_MEM_SPLIT:
		if (!uma_is_ready(st)) {
			if (!st->hw.board_is_bc250 || st->hw.uma.reason == STAGE_UMA_REASON_NOT_BC250)
				return "BC-250 ABL extended CMOS split unavailable on non-BC-250 hardware.";
			if (st->hw.uma.reason == STAGE_UMA_REASON_UNQUALIFIED_BIOS)
				return "BC-250 detected, but BIOS version is unverified. CMOS writes disabled.";
			if (st->hw.uma.reason == STAGE_UMA_REASON_NO_CMOS_IO ||
			    st->hw.uma.reason == STAGE_UMA_REASON_CMOS_READ_FAIL)
				return "BC-250 ABL CMOS read failed or unstable. Reboot or check BIOS CMOS.";
			if (st->hw.uma.reason == STAGE_UMA_REASON_INVALID_BLOCK)
				return "No valid ABL CMOS block found. Set 8 GB or 12 GB UMA in BIOS first.";
			if (st->hw.uma.reason == STAGE_UMA_REASON_UNSUPPORTED_VRAM)
				return "Only 8 GB / 12 GB ABL CMOS blocks are switchable here. Set in BIOS.";
			return "Only 8 GB / 12 GB ABL CMOS blocks are switchable here. Check BIOS UMA.";
		}
		if (st->edit_vram_mib == STAGE_UMA_VRAM_12GB)
			return "Caution: 4 GB system RAM is tight for Windows. Best for LLM/VRAM workloads!";
		return "Balanced 8 GB RAM / 8 GB VRAM split for everyday Windows & gaming.";
	case STAGE_UI_ITEM_SB:
		return st->edit.sb
			? "Verifies UEFI boot images against db/dbx before Windows starts."
			: "Warning: Secure Boot check is disabled for this boot profile.";
	case STAGE_UI_ITEM_SB_MODE:
		if (!st->edit.sb)
			return "Secure Boot is off. Enable Secure Boot for mode to apply.";
		return st->edit.sb_mode == STAGE_SB_ENFORCE
			? "Enforce blocks untrusted images and fails closed on db defects."
			: "Audit logs verification verdicts without blocking image load.";
	case STAGE_UI_ITEM_TPM:
		return st->edit.tpm
			? "Provides pre-OS SHA-256 TPM 2.0 measurement and OS handoff."
			: "Warning: Pre-OS TPM 2.0 is off. Measured boot is disabled.";
	case STAGE_UI_ITEM_UNLOCK:
		return st->edit.unlock
			? "Unlocks all 8 Zen 2 cores before Windows starts."
			: "Keeps stock 6-core firmware processor configuration.";
	case STAGE_UI_ITEM_ACPI:
		return st->edit.acpi
			? "Repairs BC-250 ACPI CPU idle states and missing DSDT stubs."
			: "Leaves stock firmware ACPI tables unmodified.";
	case STAGE_UI_ITEM_IOMMU:
		return st->edit.iommu
			? "Sets AMD IOMMU MMIO base and IVRS ACPI table if BIOS omitted them."
			: "Disabled: skips AMD IOMMU MMIO base and IVRS ACPI table setup.";
	case STAGE_UI_ITEM_LOG:
		if (st->edit.log_mode == STAGE_LOG_OFF)
			return "Disables bc250-stage.log writes to the ESP partition.";
		if (st->edit.log_mode == STAGE_LOG_LINE)
			return "Flushes every log line immediately (best for hang diagnosis).";
		return "Writes bc250-stage.log once before Windows starts (default).";
	case STAGE_UI_ITEM_SPLASH:
		return st->edit.ui_splash
			? "Shows the Nagi GOP splash screen and F10 setup window at boot."
			: "Skips splash delay for fast boot (tap F10 early to enter Setup).";
	case STAGE_UI_ITEM_MASCOT:
		return "Show or hide Nagi artwork on the pre-OS boot loading screen. Enabled by default.";
	case STAGE_UI_ITEM_TIMEOUT:
		return "Sets loading screen F10 prompt window: 1500, 2500, or 4000 ms.";
	case STAGE_UI_ITEM_SAVE:
		return uma_split_changed(st)
			? "Saves config, backs up + writes ABL CMOS, and warm-restarts board."
			: "Writes bc250-stage.cfg beside bc250-stage.efi and boots Windows.";
	case STAGE_UI_ITEM_DISCARD:
		return st->dirty
			? "Drops unsaved changes and boots Windows with prior settings."
			: "Leaves Setup without changes and boots Windows.";
	case STAGE_UI_ITEM_SAFE_BOOT:
		return "One-time boot straight to Windows skipping ALL stage modules. Config untouched.";
	case STAGE_UI_ITEM_RESTORE_CMOS:
		if (!can_restore_cmos(st))
			return "Disabled: requires qualified BC-250 board and valid abl-cmos.bak on ESP.";
		return "Restores original ABL CMOS block from abl-cmos.bak and warm-restarts.";
	case STAGE_UI_ITEM_RESET:
		return "Resets all settings to BC-250 defaults (not yet saved to ESP or CMOS).";
	default:
		return "Use arrow keys to navigate and Space/Enter to change values.";
	}
}

static void render_setup_row(const struct ui_theme *th, EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb, unsigned y,
			     const char *label, const char *value, EFI_GRAPHICS_OUTPUT_BLT_PIXEL val_col,
			     int focused, int editable, EFI_GRAPHICS_OUTPUT_BLT_PIXEL accent)
{
	char val_buf[36];
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL bg = focused ? th->row_focus : th->panel_deep;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL border = focused ? accent : th->border;

	draw_card(fb, 30u, y, 460u, 23u, bg, border, th->panel);
	if (focused) fill_rect(fb, 31u, y + 3u, 4u, 17u, accent);

	draw_text(fb, 44u, y + 3u, label, focused ? th->text : th->muted, 1u);
	if (focused && editable)
		efl_format(val_buf, sizeof(val_buf), "< %s >", value);
	else
		efl_format(val_buf, sizeof(val_buf), "%s", value);
	draw_text(fb, 478u - text_width(val_buf, 1u), y + 3u, val_buf, val_col, 1u);
}

static void render_action_btn(const struct ui_theme *th, EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb, unsigned x,
			      unsigned y, unsigned w, const char *label, int focused, int enabled,
			      EFI_GRAPHICS_OUTPUT_BLT_PIXEL fg, EFI_GRAPHICS_OUTPUT_BLT_PIXEL bg_focus,
			      EFI_GRAPHICS_OUTPUT_BLT_PIXEL border_focus)
{
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL bg = focused ? (enabled ? bg_focus : th->row_focus) : th->panel_deep;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL border = focused ? (enabled ? border_focus : th->muted) : th->border;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL txt = !enabled ? th->dim : (focused ? fg : th->text);

	draw_card(fb, x, y, w, 27u, bg, border, th->panel);
	if (focused) fill_rect(fb, x + 1u, y + 3u, 4u, 21u, enabled ? border_focus : th->muted);
	draw_text_centered(fb, x, w, y + 5u, label, txt, 1u);
}

static void render_modal(const struct stage_ui_state *st, EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb)
{
	struct ui_theme th = ui_theme_get(st->holiday_mode);
	const char *title = "";
	const char *body1 = "";
	const char *body2 = NULL;
	const char *ok_txt = "";
	const char *cancel_txt = "";
	char dyn_line[64];
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL accent = th.primary;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL ok_bg = th.primary_bg;

	if (st->modal == STAGE_UI_MODAL_NONE) return;
	dim_canvas(fb);
	dyn_line[0] = 0;

	if (st->modal == STAGE_UI_MODAL_CONFIRM_SAVE) {
		if (uma_split_changed(st)) {
			title = "CONFIRM SAVE, CMOS WRITE & RESTART";
			body1 = "Writes CMOS (with ESP backup) & restarts board!";
			efl_format(dyn_line, sizeof(dyn_line), "New split: %s",
				   st->edit_vram_mib == STAGE_UMA_VRAM_12GB ? "4 GB RAM / 12 GB VRAM"
									    : "8 GB RAM / 8 GB VRAM");
			body2 = dyn_line;
			ok_txt = "[Enter] Confirm";
			cancel_txt = "[Esc] Cancel";
			accent = th.accent;
			ok_bg = th.accent_bg;
		} else {
			title = "CONFIRM SAVE & BOOT";
			body1 = "Save to bc250-stage.cfg & boot Windows?";
			ok_txt = "[Enter] Confirm";
			cancel_txt = "[Esc] Cancel";
			accent = th.primary;
			ok_bg = th.primary_bg;
		}
	} else if (st->modal == STAGE_UI_MODAL_CONFIRM_DISCARD) {
		title = "DISCARD UNSAVED CHANGES";
		body1 = "Discard unsaved changes & boot Windows?";
		ok_txt = "[Enter] Discard";
		cancel_txt = "[Esc] Stay";
		accent = th.caution;
		ok_bg = th.caution_bg;
	} else if (st->modal == STAGE_UI_MODAL_CONFIRM_SAFE_BOOT) {
		title = "ONE-TIME SAFE BOOT (BYPASS STAGE)";
		body1 = "Boot Windows directly skipping all stage modules?";
		body2 = "One-time only: bc250-stage.cfg is NOT modified.";
		ok_txt = "[Enter] Safe Boot";
		cancel_txt = "[Esc] Cancel";
		accent = th.caution;
		ok_bg = th.caution_bg;
	} else if (st->modal == STAGE_UI_MODAL_CONFIRM_RESTORE) {
		title = "RESTORE ABL CMOS BACKUP";
		body1 = "Restore abl-cmos.bak to CMOS & restart board?";
		efl_format(dyn_line, sizeof(dyn_line), "Backup split: %s",
			   st->hw.uma.backup_vram_mib == STAGE_UMA_VRAM_12GB ? "4 GB RAM / 12 GB VRAM"
									     : "8 GB RAM / 8 GB VRAM");
		body2 = dyn_line;
		ok_txt = "[Enter] Restore";
		cancel_txt = "[Esc] Cancel";
		accent = th.accent;
		ok_bg = th.accent_bg;
	} else {
		title = st->error_title[0] ? st->error_title : "CONFIG WRITE FAILED";
		body1 = st->error_msg[0] ? st->error_msg : "Could not write bc250-stage.cfg to ESP.";
		ok_txt = "[Enter] OK";
		cancel_txt = "[Esc] Close";
		accent = th.caution;
		ok_bg = th.caution_bg;
	}

	/* Shadow + dialog box (528x188 centered on 760x528). */
	fill_rect(fb, 122u, 176u, 524u, 188u, th.shadow);
	draw_card(fb, 116u, 170u, 528u, 188u, th.panel, accent, th.bg);
	fill_rect(fb, 117u, 171u, 526u, 3u, accent);

	draw_text(fb, 140u, 190u, title, accent, 1u);
	fill_rect(fb, 140u, 212u, 480u, 1u, th.border);
	if (body2 != NULL) {
		draw_text_centered(fb, 128u, 504u, 230u, body1, th.text, 1u);
		draw_text_centered(fb, 128u, 504u, 256u, body2, th.muted, 1u);
	} else {
		draw_text_centered(fb, 128u, 504u, 242u, body1, th.text, 1u);
	}

	draw_pill(fb, 184u, 302u, 178u, 32u, ok_txt, accent, ok_bg, accent, th.panel, 0);
	draw_pill(fb, 398u, 302u, 178u, 32u, cancel_txt, th.muted, th.muted_bg, th.border, th.panel, 0);
}

static void render_setup_status_dot(const struct stage_ui_state *st, EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb,
				    unsigned *out_x, unsigned *out_y)
{
	struct ui_theme th = ui_theme_get(st->holiday_mode);
	unsigned dx = st->dirty ? 576u : 592u;
	unsigned dy = 27u;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL col;
	if (st->dirty)
		col = st->pulse_phase ? th.accent_dim : th.accent;
	else
		col = st->pulse_phase ? th.primary_dim : th.primary;
	fill_rect(fb, dx, dy, 6u, 6u, col);
	if (out_x != NULL) *out_x = dx;
	if (out_y != NULL) *out_y = dy;
}

static void render_setup_screen(const struct stage_ui_state *st, EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb)
{
	struct ui_theme th = ui_theme_get(st->holiday_mode);
	enum nagi_pose pose = stage_ui_select_pose(st);
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL accent = pose_accent(&th, pose, st->holiday_mode);
	char hw_line[80];
	char timeout_str[16];
	char mem_val[32];
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL mem_col;
	const char *cmos_tag;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL cmos_tag_col;

	fill_rect(fb, 0, 0, STAGE_UI_CANVAS_W, STAGE_UI_CANVAS_H, th.bg);
	if (st->holiday_mode)
		draw_holiday_snow_margins(fb, SETUP_CARD_X, SETUP_CARD_Y, SETUP_CARD_W, SETUP_CARD_H,
					  st->snow_frame, th.bg);

	/* Main window panel (732x508). */
	draw_card(fb, SETUP_CARD_X, SETUP_CARD_Y, SETUP_CARD_W, SETUP_CARD_H, th.panel, th.border, th.bg);
	fill_rect(fb, 15u, 11u, 210u, 3u, th.accent);
	fill_rect(fb, 225u, 11u, 520u, 3u, accent);

	/* Header bar. */
	if (st->holiday_mode) {
		draw_text(fb, 30u, 22u, "NAGI HOLIDAY SETUP", th.accent, 1u);
		draw_text(fb, 30u + 18u * 8u, 22u, " // BC-250 STAGE v" STAGE_VERSION, th.text, 1u);
	} else {
		draw_text(fb, 30u, 22u, "NAGI EFI SETUP", th.accent, 1u);
		draw_text(fb, 30u + 14u * 8u, 22u, "  //  BC-250 STAGE v" STAGE_VERSION, th.text, 1u);
	}
	if (st->dirty)
		draw_pill(fb, 566u, 18u, 164u, 24u, "UNSAVED CHANGES", th.accent, th.accent_bg, th.accent, th.panel, 1);
	else
		draw_pill(fb, 582u, 18u, 148u, 24u, "SAVED PROFILE", th.primary, th.primary_bg, th.primary, th.panel, 1);
	render_setup_status_dot(st, fb, NULL, NULL);

	/* Live Hardware Info Strip (sub-bar). */
	draw_card(fb, 30u, 47u, 700u, 24u, th.panel_deep, th.border, th.panel);
	fill_rect(fb, 39u, 56u, 6u, 6u, st->hw.board_is_bc250 ? th.primary : th.muted);
	format_hw_strip(&st->hw, hw_line, sizeof(hw_line));
	draw_text(fb, 52u, 51u, hw_line, th.text, 1u);
	if (can_restore_cmos(st)) {
		cmos_tag = "CMOS BAK: READY";
		cmos_tag_col = th.primary;
	} else if (uma_is_ready(st)) {
		cmos_tag = "CMOS BAK: NONE";
		cmos_tag_col = th.muted;
	} else {
		cmos_tag = "CMOS: READ-ONLY";
		cmos_tag_col = th.dim;
	}
	draw_text(fb, 720u - text_width(cmos_tag, 1u), 51u, cmos_tag, cmos_tag_col, 1u);

	/* Left column: 11 hardware & boot configuration rows. */
	draw_text(fb, 32u, 76u, "HARDWARE & BOOT CONFIGURATION", th.muted, 1u);

	stage_ui_mem_split_label(st, mem_val, sizeof(mem_val));
	if (uma_is_ready(st))
		mem_col = (st->edit_vram_mib == STAGE_UMA_VRAM_12GB) ? th.caution : th.accent;
	else
		mem_col = th.dim;
	render_setup_row(&th, fb, 95u, "Memory Split (RAM/VRAM)", mem_val, mem_col,
			 st->focus == STAGE_UI_ITEM_MEM_SPLIT, uma_is_ready(st), accent);

	render_setup_row(&th, fb, 120u, "Secure Boot",
			 st->edit.sb ? "Enabled" : "Disabled",
			 st->edit.sb ? th.primary : th.caution,
			 st->focus == STAGE_UI_ITEM_SB, 1, accent);

	render_setup_row(&th, fb, 145u, "Secure Boot Mode",
			 st->edit.sb_mode == STAGE_SB_ENFORCE ? "Enforce" : "Audit",
			 !st->edit.sb ? th.muted : (st->edit.sb_mode == STAGE_SB_ENFORCE ? th.primary : th.accent),
			 st->focus == STAGE_UI_ITEM_SB_MODE, 1, accent);

	render_setup_row(&th, fb, 170u, "Pre-OS TPM 2.0",
			 st->edit.tpm ? "Enabled" : "Disabled",
			 st->edit.tpm ? th.primary : th.caution,
			 st->focus == STAGE_UI_ITEM_TPM, 1, accent);

	render_setup_row(&th, fb, 195u, "8-Core CPU Unlock",
			 st->edit.unlock ? "Enabled" : "Disabled",
			 st->edit.unlock ? th.accent : th.muted,
			 st->focus == STAGE_UI_ITEM_UNLOCK, 1, accent);

	render_setup_row(&th, fb, 220u, "ACPI Table Repair",
			 st->edit.acpi ? "Enabled" : "Disabled",
			 st->edit.acpi ? th.primary : th.muted,
			 st->focus == STAGE_UI_ITEM_ACPI, 1, accent);

	render_setup_row(&th, fb, 245u, "IOMMU IVRS Setup",
			 st->edit.iommu ? "Enabled" : "Disabled",
			 st->edit.iommu ? th.primary : th.muted,
			 st->focus == STAGE_UI_ITEM_IOMMU, 1, accent);

	render_setup_row(&th, fb, 270u, "Stage Boot Log",
			 log_mode_label(st->edit.log_mode),
			 st->edit.log_mode == STAGE_LOG_OFF ? th.muted : th.text,
			 st->focus == STAGE_UI_ITEM_LOG, 1, accent);

	render_setup_row(&th, fb, 295u, "Boot Splash Screen",
			 st->edit.ui_splash ? "Enabled" : "Disabled",
			 st->edit.ui_splash ? th.primary : th.muted,
			 st->focus == STAGE_UI_ITEM_SPLASH, 1, accent);

	render_setup_row(&th, fb, 320u, "Loader Mascot (Nagi)",
			 st->edit.ui_mascot ? "Enabled" : "Disabled",
			 st->edit.ui_mascot ? th.primary : th.muted,
			 st->focus == STAGE_UI_ITEM_MASCOT, 1, accent);

	efl_format(timeout_str, sizeof(timeout_str), "%u ms", stage_cfg_normalize_timeout(st->edit.ui_timeout_ms));
	render_setup_row(&th, fb, 345u, "Splash Timeout", timeout_str, th.text,
			 st->focus == STAGE_UI_ITEM_TIMEOUT, 1, accent);

	/* Action buttons (2-col primary + full-width Safe Boot + 2-col utilities). */
	fill_rect(fb, 30u, 373u, 460u, 1u, th.border);
	render_action_btn(&th, fb, 30u, 379u, 226u, "[ Save & Boot Windows ]",
			  st->focus == STAGE_UI_ITEM_SAVE, 1, th.primary, th.primary_bg, th.primary);
	render_action_btn(&th, fb, 264u, 379u, 226u, "[ Discard & Boot ]",
			  st->focus == STAGE_UI_ITEM_DISCARD, 1, th.caution, th.caution_bg, th.caution);

	render_action_btn(&th, fb, 30u, 411u, 460u, "[ Safe Boot (Bypass Stage) ]",
			  st->focus == STAGE_UI_ITEM_SAFE_BOOT, 1, th.caution, th.caution_bg, th.caution);

	render_action_btn(&th, fb, 30u, 443u, 254u, "[ Restore CMOS Backup ]",
			  st->focus == STAGE_UI_ITEM_RESTORE_CMOS, can_restore_cmos(st),
			  th.accent, th.accent_bg, th.accent);
	render_action_btn(&th, fb, 292u, 443u, 198u, "[ Reset Defaults ]",
			  st->focus == STAGE_UI_ITEM_RESET, 1, th.accent, th.accent_bg, th.accent);

	/* Right sidebar: Reactive Nagi portrait + contextual help card. */
	draw_card(fb, 506u, 77u, 224u, 397u, th.panel_deep, accent, th.panel);
	draw_card(fb, 518u, 89u, 200u, 200u, th.bg, th.border, th.panel_deep);
	render_setup_portrait(st, fb, pose);
	draw_corner_brackets(fb, 518u, 89u, 200u, 200u, 10u, accent);

	draw_text_centered(fb, 506u, 224u, 297u, pose_badge(st, pose), accent, 1u);
	draw_card(fb, 518u, 320u, 200u, 142u, th.panel, th.border, th.panel_deep);
	draw_text_wrapped(fb, 528u, 330u, 22u, 6u, 20u, stage_ui_setup_help_text(st), th.text);

	/* Footer key legend. */
	fill_rect(fb, 30u, 484u, 700u, 1u, th.border);
	draw_text_centered(fb, 14u, 732u, 494u,
			   "[Up/Dn] Select  [Lt/Rt/Spc] Change  [F4] Save  [Esc] Exit",
			   th.muted, 1u);

	if (st->modal != STAGE_UI_MODAL_NONE)
		render_modal(st, fb);
}

void stage_ui_render_canvas(const struct stage_ui_state *st, EFI_GRAPHICS_OUTPUT_BLT_PIXEL *canvas)
{
	if (st == NULL || canvas == NULL) return;
	if (st->screen == STAGE_UI_SCREEN_LOADING)
		render_loading_screen(st, canvas);
	else
		render_setup_screen(st, canvas);
}

/* ---- GOP scaling & presentation ------------------------------------------------------------------ */

unsigned stage_ui_compute_scale(unsigned screen_w, unsigned screen_h)
{
	unsigned sx, sy, s;
	if (screen_w < STAGE_UI_CANVAS_W || screen_h < STAGE_UI_CANVAS_H) return 0u;
	sx = screen_w / 820u;
	sy = screen_h / 540u;
	s = sx < sy ? sx : sy;
	if (s < 1u) s = 1u;
	if (s > 3u) s = 3u;
	while (s > 1u && (STAGE_UI_CANVAS_W * s > screen_w || STAGE_UI_CANVAS_H * s > screen_h)) s--;
	return s;
}

EFI_STATUS stage_ui_present_rect(EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, const EFI_GRAPHICS_OUTPUT_BLT_PIXEL *canvas,
				 EFI_GRAPHICS_OUTPUT_BLT_PIXEL *strip, unsigned strip_logical_rows,
				 unsigned rx, unsigned ry, unsigned rw, unsigned rh)
{
	unsigned screen_w, screen_h, scale, out_w, out_h, dst_x, dst_y;
	UINTN sub_out_w;
	EFI_STATUS status;

	if (gop == NULL || gop->Blt == NULL || gop->Mode == NULL || gop->Mode->Info == NULL || canvas == NULL)
		return EFI_INVALID_PARAMETER;

	screen_w = gop->Mode->Info->HorizontalResolution;
	screen_h = gop->Mode->Info->VerticalResolution;
	scale = stage_ui_compute_scale(screen_w, screen_h);
	if (scale == 0u) return EFI_UNSUPPORTED;

	if (rx >= STAGE_UI_CANVAS_W || ry >= STAGE_UI_CANVAS_H || rw == 0u || rh == 0u)
		return EFI_SUCCESS;
	if (rx + rw > STAGE_UI_CANVAS_W) rw = STAGE_UI_CANVAS_W - rx;
	if (ry + rh > STAGE_UI_CANVAS_H) rh = STAGE_UI_CANVAS_H - ry;

	out_w = STAGE_UI_CANVAS_W * scale;
	out_h = STAGE_UI_CANVAS_H * scale;
	dst_x = (screen_w - out_w) / 2u;
	dst_y = (screen_h - out_h) / 2u;

	if (scale == 1u) {
		UINTN delta = (rx == 0u && rw == STAGE_UI_CANVAS_W)
				      ? 0u
				      : (UINTN)STAGE_UI_CANVAS_W * sizeof(EFI_GRAPHICS_OUTPUT_BLT_PIXEL);
		return gop->Blt(gop, (EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)canvas, EfiBltBufferToVideo,
				rx, ry, (UINTN)dst_x + rx, (UINTN)dst_y + ry, rw, rh, delta);
	}

	if (strip == NULL || strip_logical_rows == 0u) return EFI_INVALID_PARAMETER;
	sub_out_w = (UINTN)rw * (UINTN)scale;
	{
		unsigned y = 0u;
		while (y < rh) {
			unsigned chunk = rh - y;
			unsigned ly, lx, sy, sx;
			if (chunk > strip_logical_rows) chunk = strip_logical_rows;
			for (ly = 0u; ly < chunk; ly++) {
				const EFI_GRAPHICS_OUTPUT_BLT_PIXEL *src_row =
					canvas + (size_t)(ry + y + ly) * STAGE_UI_CANVAS_W + rx;
				EFI_GRAPHICS_OUTPUT_BLT_PIXEL *first_dst =
					strip + (size_t)ly * (size_t)scale * (size_t)sub_out_w;
				EFI_GRAPHICS_OUTPUT_BLT_PIXEL *p = first_dst;
				for (lx = 0u; lx < rw; lx++) {
					EFI_GRAPHICS_OUTPUT_BLT_PIXEL px = src_row[lx];
					for (sx = 0u; sx < scale; sx++) *p++ = px;
				}
				for (sy = 1u; sy < scale; sy++) {
					memcpy(first_dst + (size_t)sy * (size_t)sub_out_w, first_dst,
					       (size_t)sub_out_w * sizeof(*first_dst));
				}
			}
			status = gop->Blt(gop, strip, EfiBltBufferToVideo,
					  0, 0,
					  (UINTN)dst_x + (UINTN)rx * (UINTN)scale,
					  (UINTN)dst_y + (UINTN)(ry + y) * (UINTN)scale,
					  sub_out_w, (UINTN)chunk * (UINTN)scale, 0);
			if (EFI_ERROR(status)) return status;
			y += chunk;
		}
	}
	return EFI_SUCCESS;
}

EFI_STATUS stage_ui_present(EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, const EFI_GRAPHICS_OUTPUT_BLT_PIXEL *canvas,
			    EFI_GRAPHICS_OUTPUT_BLT_PIXEL *strip, unsigned strip_logical_rows, int clear_bg)
{
	unsigned screen_w, screen_h, scale;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL bg;
	EFI_STATUS status;

	if (gop == NULL || gop->Blt == NULL || gop->Mode == NULL || gop->Mode->Info == NULL || canvas == NULL)
		return EFI_INVALID_PARAMETER;

	screen_w = gop->Mode->Info->HorizontalResolution;
	screen_h = gop->Mode->Info->VerticalResolution;
	scale = stage_ui_compute_scale(screen_w, screen_h);
	if (scale == 0u) return EFI_UNSUPPORTED;

	if (clear_bg) {
		bg = canvas[0];
		status = gop->Blt(gop, &bg, EfiBltVideoFill, 0, 0, 0, 0, screen_w, screen_h, 0);
		if (EFI_ERROR(status)) return status;
	}

	return stage_ui_present_rect(gop, canvas, strip, strip_logical_rows,
				     0u, 0u, STAGE_UI_CANVAS_W, STAGE_UI_CANVAS_H);
}

/* ---- interactive session loop -------------------------------------------------------------------- */

static void drain_keys(EFI_SIMPLE_TEXT_INPUT_PROTOCOL *con_in)
{
	EFI_INPUT_KEY key;
	unsigned n;
	if (con_in == NULL) return;
	if (con_in->Reset != NULL) (void)con_in->Reset(con_in, 0);
	if (con_in->ReadKeyStroke == NULL) return;
	for (n = 0u; n < UI_DRAIN_LIMIT; n++) {
		if (con_in->ReadKeyStroke(con_in, &key) != EFI_SUCCESS) break;
	}
}

int stage_ui_run_session(const struct stage_ui_io *io, struct stage_cfg *persisted_cfg,
			 const struct stage_cfg *effective_cfg, int ui_enabled, int splash_enabled,
			 unsigned timeout_ms, struct stage_ui_state *final_state,
			 struct stage_ui_result *result)
{
	struct stage_ui_state st;
	struct stage_ui_result res;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL *canvas = NULL, *strip = NULL;
	unsigned scale, strip_rows = UI_STRIP_LOGICAL_ROWS;
	int entered_setup = 0;

	memset(&res, 0, sizeof(res));
	if (result != NULL) *result = res;

	if (!ui_enabled || io == NULL || persisted_cfg == NULL) return 0;
	if (io->gop == NULL || io->gop->Blt == NULL || io->gop->Mode == NULL || io->gop->Mode->Info == NULL)
		return 0;
	if (io->con_in == NULL || io->con_in->ReadKeyStroke == NULL || io->con_in->Reset == NULL)
		return 0;
	if (io->alloc == NULL || io->free == NULL) return 0;

	scale = stage_ui_compute_scale(io->gop->Mode->Info->HorizontalResolution,
				       io->gop->Mode->Info->VerticalResolution);
	if (scale == 0u) return 0;

	stage_ui_state_init(&st, persisted_cfg, effective_cfg, io->hw, timeout_ms);

	/* Fast path when ui.splash=0: check once for queued F10 without stalling or drawing splash. */
	if (!splash_enabled) {
		EFI_INPUT_KEY key;
		unsigned n;
		for (n = 0u; n < 32u; n++) {
			if (io->con_in->ReadKeyStroke(io->con_in, &key) != EFI_SUCCESS) break;
			if (stage_ui_handle_key(&st, key.ScanCode, key.UnicodeChar) == STAGE_UI_ACT_ENTER_SETUP) {
				entered_setup = 1;
				break;
			}
		}
		if (!entered_setup) {
			if (final_state != NULL) *final_state = st;
			if (result != NULL) *result = res;
			return 0;
		}
	}

	canvas = io->alloc(io->ctx, (size_t)STAGE_UI_CANVAS_W * STAGE_UI_CANVAS_H * sizeof(*canvas));
	if (canvas == NULL) {
		if (final_state != NULL) *final_state = st;
		if (result != NULL) *result = res;
		return 0;
	}
	if (scale > 1u) {
		size_t strip_pixels = (size_t)STAGE_UI_CANVAS_W * scale * strip_rows * scale;
		strip = io->alloc(io->ctx, strip_pixels * sizeof(*strip));
		if (strip == NULL) {
			io->free(io->ctx, canvas);
			if (final_state != NULL) *final_state = st;
			if (result != NULL) *result = res;
			return 0;
		}
	}

	/* Phase 1: Loading Screen with smooth 30 FPS bottom-to-top pan, wink finale, F10/F9 Setup entry, and Enter/Space skip. */
	if (!entered_setup) {
		unsigned elapsed = 0u;
		int first_frame = 1;
		int last_finale = 0;
		int skip_splash = 0;
		if (st.loading_cfg.ui_mascot)
			(void)ensure_fullbody_decoded(st.holiday_mode);
		for (;;) {
			EFI_INPUT_KEY key;
			unsigned k;
			int is_finale;
			for (k = 0u; k < 32u; k++) {
				enum stage_ui_action act;
				if (io->con_in->ReadKeyStroke(io->con_in, &key) != EFI_SUCCESS) break;
				act = stage_ui_handle_key(&st, key.ScanCode, key.UnicodeChar);
				if (act == STAGE_UI_ACT_ENTER_SETUP) {
					entered_setup = 1;
					break;
				}
				/* Ignore pre-queued Enter/Space until frame 1 has been drawn on screen. */
				if (act == STAGE_UI_ACT_CONTINUE_BOOT && !first_frame) {
					skip_splash = 1;
					break;
				}
			}
			if (entered_setup || skip_splash) break;

			st.elapsed_ms = elapsed;
			st.progress_permille = st.timeout_ms ? (elapsed * 1000u) / st.timeout_ms : 1000u;
			if (st.progress_permille > 1000u) st.progress_permille = 1000u;
			is_finale = loading_is_finale(&st);

			if (first_frame) {
				stage_ui_render_canvas(&st, canvas);
				if (EFI_ERROR(stage_ui_present(io->gop, canvas, strip, strip_rows, 1))) break;
				res.gop_drawn = 1;
				first_frame = 0;
				last_finale = is_finale;
			} else {
				int transition = (is_finale != last_finale);
				if (st.loading_cfg.ui_mascot && (!is_finale || transition)) {
					render_loading_portrait(&st, canvas, transition);
					if (EFI_ERROR(stage_ui_present_rect(io->gop, canvas, strip, strip_rows,
									    LOAD_PORTRAIT_X, LOAD_PORTRAIT_Y,
									    NAGI_ART_WIDTH, NAGI_ART_HEIGHT)))
						break;
					if (transition) {
						if (EFI_ERROR(stage_ui_present_rect(io->gop, canvas, strip, strip_rows,
										    LOAD_CAPTION_X, LOAD_CAPTION_Y,
										    LOAD_CAPTION_W, LOAD_CAPTION_H)))
							break;
						last_finale = is_finale;
					}
				}
				render_loading_progress(&st, canvas);
				if (EFI_ERROR(stage_ui_present_rect(io->gop, canvas, strip, strip_rows,
								    LOAD_COUNTDOWN_X, LOAD_COUNTDOWN_Y,
								    LOAD_COUNTDOWN_W, LOAD_COUNTDOWN_H)))
					break;
				if (EFI_ERROR(stage_ui_present_rect(io->gop, canvas, strip, strip_rows,
								    LOAD_BAR_X, LOAD_BAR_Y,
								    LOAD_BAR_W, LOAD_BAR_H)))
					break;
				if (st.holiday_mode) {
					struct ui_theme th = ui_theme_get(1);
					st.snow_frame++;
					draw_holiday_snow_margins(canvas, LOAD_CARD_X, LOAD_CARD_Y,
								  LOAD_CARD_W, LOAD_CARD_H, st.snow_frame, th.bg);
					if (EFI_ERROR(present_holiday_snow_margins(io->gop, canvas, strip, strip_rows,
										   LOAD_CARD_X, LOAD_CARD_Y,
										   LOAD_CARD_W, LOAD_CARD_H)))
						break;
				}
			}

			if (elapsed >= st.timeout_ms) break;
			if (io->stall != NULL) io->stall(io->ctx, UI_SPLASH_TICK_MS * 1000u);
			if (elapsed + UI_SPLASH_TICK_MS > st.timeout_ms)
				elapsed = st.timeout_ms;
			else
				elapsed += UI_SPLASH_TICK_MS;
		}
	}

	/* Phase 2: Nagi EFI Setup. */
	if (entered_setup) {
		unsigned idle_polls = 0u;
		unsigned pulse_ticks = 0u;
		unsigned snow_ticks = 0u;
		/* HARD F10 SAFETY RULE: immediately Reset ConIn and drain all remaining queued keys. */
		drain_keys(io->con_in);

		st.pulse_phase = 0u;
		st.idle_elapsed_ms = 0u;
		stage_ui_render_canvas(&st, canvas);
		if (!EFI_ERROR(stage_ui_present(io->gop, canvas, strip, strip_rows, 1)))
			res.gop_drawn = 1;

		for (;;) {
			EFI_INPUT_KEY key;
			EFI_STATUS ks = io->con_in->ReadKeyStroke(io->con_in, &key);
			if (ks == EFI_SUCCESS) {
				int prev_holiday = st.holiday_mode;
				enum stage_ui_action act = stage_ui_handle_key(&st, key.ScanCode, key.UnicodeChar);
				idle_polls = 0u;
				if (act == STAGE_UI_ACT_REDRAW || act == STAGE_UI_ACT_TOGGLE_HOLIDAY) {
					pulse_ticks = 0u;
					snow_ticks = 0u;
					st.pulse_phase = 0u;
					stage_ui_render_canvas(&st, canvas);
					(void)stage_ui_present(io->gop, canvas, strip, strip_rows,
							       (act == STAGE_UI_ACT_TOGGLE_HOLIDAY ||
								st.holiday_mode != prev_holiday) ? 1 : 0);
				} else if (act == STAGE_UI_ACT_SAVE_AND_BOOT) {
					char cfg_text[STAGE_CFG_SERIALIZE_MAX];
					size_t cfg_len = stage_cfg_serialize(&st.edit, cfg_text, sizeof(cfg_text));
					if (cfg_len == 0u || io->write_cfg == NULL ||
					    !io->write_cfg(io->ctx, cfg_text, cfg_len)) {
						set_error_modal(&st, "CONFIG WRITE FAILED",
								"Could not write bc250-stage.cfg to ESP.");
						stage_ui_render_canvas(&st, canvas);
						(void)stage_ui_present(io->gop, canvas, strip, strip_rows, 0);
						continue;
					}
					*persisted_cfg = st.edit;
					st.saved = st.edit;
					res.cfg_saved = 1;

					if (uma_split_changed(&st)) {
						enum stage_uma_op_status us = STAGE_UMA_OP_REFUSED;
						if (io->apply_vram != NULL)
							us = io->apply_vram(io->ctx, st.edit_vram_mib);
						if (us == STAGE_UMA_OP_OK) {
							st.saved_vram_mib = st.edit_vram_mib;
							st.hw.uma.current_vram_mib = st.edit_vram_mib;
							st.hw.uma.backup_present = 1;
							res.needs_reset = 1;
						} else if (us != STAGE_UMA_OP_NO_CHANGE) {
							if (us == STAGE_UMA_OP_BACKUP_FAILED)
								set_error_modal(&st, "CMOS BACKUP FAILED",
										"ESP abl-cmos.bak write failed. CMOS untouched!");
							else if (us == STAGE_UMA_OP_WRITE_FAILED)
								set_error_modal(&st, "CMOS WRITE FAILED",
										"CMOS write/verify failed. Rollback attempted.");
							else
								set_error_modal(&st, "CMOS WRITE REFUSED",
										"Board or ABL CMOS state not qualified.");
							refresh_dirty(&st);
							stage_ui_render_canvas(&st, canvas);
							(void)stage_ui_present(io->gop, canvas, strip, strip_rows, 0);
							continue;
						}
					}

					st.dirty = 0;
					st.modal = STAGE_UI_MODAL_NONE;
					break;
				} else if (act == STAGE_UI_ACT_RESTORE_CMOS) {
					enum stage_uma_op_status us = STAGE_UMA_OP_REFUSED;
					if (io->restore_cmos != NULL)
						us = io->restore_cmos(io->ctx);
					if (us == STAGE_UMA_OP_OK) {
						res.needs_reset = 1;
						res.cmos_restored = 1;
						st.modal = STAGE_UI_MODAL_NONE;
						break;
					}
					if (us == STAGE_UMA_OP_NO_CHANGE) {
						set_error_modal(&st, "CMOS ALREADY MATCHES BACKUP",
								"Current CMOS already equals abl-cmos.bak.");
					} else if (us == STAGE_UMA_OP_INVALID_BACKUP) {
						set_error_modal(&st, "INVALID CMOS BACKUP",
								"abl-cmos.bak invalid or mismatched. CMOS untouched.");
					} else if (us == STAGE_UMA_OP_WRITE_FAILED) {
						set_error_modal(&st, "CMOS RESTORE FAILED",
								"CMOS restore/verify failed. Rollback attempted.");
					} else {
						set_error_modal(&st, "CMOS RESTORE REFUSED",
								"Board or ABL CMOS state not qualified.");
					}
					stage_ui_render_canvas(&st, canvas);
					(void)stage_ui_present(io->gop, canvas, strip, strip_rows, 0);
				} else if (act == STAGE_UI_ACT_SAFE_BOOT) {
					res.bypass_stage = 1;
					break;
				} else if (act == STAGE_UI_ACT_DISCARD_AND_BOOT) {
					break;
				}
			} else {
				idle_polls++;
				if (io->max_idle_polls > 0u && idle_polls >= io->max_idle_polls)
					break;
				if (io->stall != NULL) io->stall(io->ctx, UI_SETUP_POLL_US);
				pulse_ticks++;
				if (pulse_ticks >= UI_SETUP_PULSE_POLLS) {
					pulse_ticks = 0u;
					st.pulse_phase ^= 1u;
					if (st.modal == STAGE_UI_MODAL_NONE) {
						unsigned dx = 0u, dy = 0u;
						render_setup_status_dot(&st, canvas, &dx, &dy);
						(void)stage_ui_present_rect(io->gop, canvas, strip, strip_rows,
									    dx, dy, 6u, 6u);
					}
				}
				if (st.holiday_mode && st.modal == STAGE_UI_MODAL_NONE) {
					snow_ticks++;
					if (snow_ticks >= UI_SETUP_SNOW_POLLS) {
						struct ui_theme th = ui_theme_get(1);
						snow_ticks = 0u;
						st.snow_frame++;
						draw_holiday_snow_margins(canvas, SETUP_CARD_X, SETUP_CARD_Y,
									  SETUP_CARD_W, SETUP_CARD_H,
									  st.snow_frame, th.bg);
						(void)present_holiday_snow_margins(io->gop, canvas, strip, strip_rows,
										   SETUP_CARD_X, SETUP_CARD_Y,
										   SETUP_CARD_W, SETUP_CARD_H);
					}
				} else if (setup_idle_active(&st)) {
					unsigned prev_frame = stage_ui_idle_frame(st.idle_elapsed_ms);
					unsigned next_frame;
					st.idle_elapsed_ms =
						(st.idle_elapsed_ms + (UI_SETUP_POLL_US / 1000u)) %
						STAGE_UI_IDLE_CYCLE_MS;
					next_frame = stage_ui_idle_frame(st.idle_elapsed_ms);
					if (next_frame != prev_frame) {
						render_setup_portrait(&st, canvas, NAGI_POSE_DEFAULT);
						(void)stage_ui_present_rect(io->gop, canvas, strip, strip_rows,
									    SETUP_PORTRAIT_X, SETUP_PORTRAIT_Y,
									    NAGI_ART_WIDTH, NAGI_ART_HEIGHT);
					}
				}
			}
		}
	}

	if (strip != NULL) io->free(io->ctx, strip);
	io->free(io->ctx, canvas);
	if (final_state != NULL) *final_state = st;
	if (result != NULL) *result = res;
	return res.cfg_saved;
}

/* ---- UEFI binding -------------------------------------------------------------------------------- */

struct uefi_ui_ctx {
	struct stage *stage;
	struct stage_ui_hw_info hw;
	struct stage_uma_hw uma_hw;
};

static void *uefi_alloc(void *ctx, size_t bytes)
{
	return stage_alloc(((struct uefi_ui_ctx *)ctx)->stage, bytes);
}

static void uefi_free(void *ctx, void *ptr)
{
	stage_free(((struct uefi_ui_ctx *)ctx)->stage, ptr);
}

static void uefi_stall(void *ctx, unsigned microseconds)
{
	struct stage *stage = ((struct uefi_ui_ctx *)ctx)->stage;
	if (stage->bs != NULL && stage->bs->Stall != NULL)
		(void)stage->bs->Stall((UINTN)microseconds);
}

static int uefi_write_sibling_file(struct stage *stage, const char *name, const void *data, size_t bytes)
{
	unsigned short path[STAGE_PATH_CHARS];
	EFI_FILE_PROTOCOL *file = NULL;
	EFI_STATUS status;
	UINTN count = bytes;
	const UINT64 rw = EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE;

	if (stage->root == NULL || !stage_sibling(stage, name, path, STAGE_PATH_CHARS))
		return 0;
	/* Replace any earlier file cleanly so trailing bytes from a longer file cannot remain. */
	if (!EFI_ERROR(stage->root->Open(stage->root, &file, path, rw, 0)) && file != NULL)
		(void)file->Delete(file);
	file = NULL;
	status = stage->root->Open(stage->root, &file, path, rw | EFI_FILE_MODE_CREATE, 0);
	if (!EFI_ERROR(status) && file == NULL) status = EFI_NOT_FOUND;
	if (!EFI_ERROR(status)) {
		status = file->Write(file, &count, (VOID *)data);
		if (!EFI_ERROR(status) && count != bytes) status = EFI_VOLUME_FULL;
		if (!EFI_ERROR(status)) status = file->Flush(file);
		file->Close(file);
	}
	if (EFI_ERROR(status)) {
		stage_sayf(stage, "ui", "%s did not write, status 0x%llx", name, (unsigned long long)status);
		return 0;
	}
	return 1;
}

static int uefi_write_cfg(void *ctx, const char *text, size_t bytes)
{
	struct stage *stage = ((struct uefi_ui_ctx *)ctx)->stage;
	if (!uefi_write_sibling_file(stage, STAGE_CFG_NAME, text, bytes))
		return 0;
	stage_say(stage, "ui", "saved configuration to " STAGE_CFG_NAME);
	return 1;
}

static int uefi_read_uma_backup(void *ctx, unsigned char out[STAGE_UMA_BLOCK_BYTES])
{
	struct stage *stage = (struct stage *)ctx;
	unsigned short path[STAGE_PATH_CHARS];
	unsigned char *data = NULL;
	size_t bytes = 0;

	if (stage == NULL || stage->root == NULL || out == NULL)
		return 0;
	if (!stage_sibling(stage, STAGE_UMA_BACKUP_NAME, path, STAGE_PATH_CHARS))
		return 0;
	if (stage_read_file(stage, path, STAGE_UMA_BLOCK_BYTES, &data, &bytes) != STAGE_READ_OK)
		return 0;
	if (bytes != STAGE_UMA_BLOCK_BYTES || data == NULL) {
		stage_free(stage, data);
		return 0;
	}
	memcpy(out, data, STAGE_UMA_BLOCK_BYTES);
	stage_free(stage, data);
	return 1;
}

static int uefi_write_uma_backup(void *ctx, const unsigned char data[STAGE_UMA_BLOCK_BYTES])
{
	struct stage *stage = (struct stage *)ctx;
	if (stage == NULL || data == NULL) return 0;
	if (!uefi_write_sibling_file(stage, STAGE_UMA_BACKUP_NAME, data, STAGE_UMA_BLOCK_BYTES))
		return 0;
	stage_say(stage, "uma", "saved ABL CMOS backup to " STAGE_UMA_BACKUP_NAME);
	return 1;
}

static enum stage_uma_op_status uefi_apply_vram(void *ctx, unsigned target_vram_mib)
{
	struct uefi_ui_ctx *uc = (struct uefi_ui_ctx *)ctx;
	enum stage_uma_op_status st = stage_uma_set_vram(&uc->uma_hw, &uc->hw.uma, target_vram_mib);
	stage_sayf(uc->stage, "uma", "set VRAM=%u MiB -> status %u", target_vram_mib, (unsigned)st);
	return st;
}

static enum stage_uma_op_status uefi_restore_cmos(void *ctx)
{
	struct uefi_ui_ctx *uc = (struct uefi_ui_ctx *)ctx;
	enum stage_uma_op_status st = stage_uma_restore_backup(&uc->uma_hw, &uc->hw.uma);
	stage_sayf(uc->stage, "uma", "restore " STAGE_UMA_BACKUP_NAME " -> status %u", (unsigned)st);
	return st;
}

static unsigned uefi_probe_cpu_threads(struct stage *stage)
{
	EFI_MP_SERVICES_PROTOCOL *mp = NULL;
	struct efl_acpi acpi;
	UINTN all = 0, enabled = 0;
	unsigned madt = 0;

	if (!EFI_ERROR(stage->bs->LocateProtocol(&mp_services_guid, NULL, (VOID **)&mp)) && mp != NULL &&
	    mp->GetNumberOfProcessors != NULL &&
	    !EFI_ERROR(mp->GetNumberOfProcessors(mp, &all, &enabled)) && enabled > 0u)
		return (unsigned)enabled;

	stage_acpi(stage, &acpi);
	if (efl_acpi_madt_processors(&acpi, &madt) == EFL_ACPI_OK && madt > 0u)
		return madt;
	return 0u;
}

void stage_ui_clear_console(EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *con_out)
{
	if (gop != NULL && gop->Blt != NULL && gop->Mode != NULL && gop->Mode->Info != NULL &&
	    gop->Mode->Info->HorizontalResolution > 0u && gop->Mode->Info->VerticalResolution > 0u) {
		EFI_GRAPHICS_OUTPUT_BLT_PIXEL black = px_rgb(0u, 0u, 0u);
		(void)gop->Blt(gop, &black, EfiBltVideoFill, 0u, 0u, 0u, 0u,
			       gop->Mode->Info->HorizontalResolution,
			       gop->Mode->Info->VerticalResolution, 0u);
	}
	if (con_out != NULL && con_out->ClearScreen != NULL)
		(void)con_out->ClearScreen(con_out);
}

int stage_ui_run(struct stage *stage)
{
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop = NULL;
	struct stage_cfg effective;
	struct uefi_ui_ctx uc;
	struct stage_ui_io io;
	struct stage_ui_result res;
	int ui_enabled, splash_enabled;
	unsigned timeout_ms;

	if (stage == NULL || stage->st == NULL || stage->bs == NULL) return 0;

	/* Always claim UI load options so ui=0 / ui.splash= / ui.timeout_ms= / ui.holiday= / ui.mascot= are never flagged unknown. */
	ui_enabled = stage_option_flag(&stage->options, "ui", 1);
	splash_enabled = stage_option_flag(&stage->options, "ui.splash", stage->cfg.ui_splash);
	timeout_ms = stage_cfg_timeout_option(&stage->options, stage->cfg.ui_timeout_ms);
	(void)stage_option_flag(&stage->options, "ui.holiday", stage->cfg.ui_holiday);
	(void)stage_option_flag(&stage->options, "ui.mascot", stage->cfg.ui_mascot);

	if (!ui_enabled) return 0;
	if (stage->st->ConIn == NULL) return 0;
	if (EFI_ERROR(stage->bs->LocateProtocol(&gop_guid, NULL, (VOID **)&gop)) || gop == NULL)
		return 0;

	memset(&uc, 0, sizeof(uc));
	uc.stage = stage;
	uc.uma_hw.ctx = stage;
	uc.uma_hw.read_cmos = stage_uma_uefi_read_cmos;
	uc.uma_hw.write_cmos = stage_uma_uefi_write_cmos;
	uc.uma_hw.read_backup = uefi_read_uma_backup;
	uc.uma_hw.write_backup = uefi_write_uma_backup;

	/* Probe board identity, CPU threads, and (ONLY if qualified BC-250) ABL extended CMOS. */
	uc.hw.board_is_bc250 = stage_board_bc250(stage);
	uc.hw.bios_id = stage->board_bios_id;
	uc.hw.cpu_threads = uefi_probe_cpu_threads(stage);
	stage_uma_probe(&uc.uma_hw, uc.hw.board_is_bc250, uc.hw.bios_id, &uc.hw.uma);

	stage_cfg_resolve(&stage->cfg, &stage->options, &effective);

	memset(&io, 0, sizeof(io));
	io.gop = gop;
	io.con_in = stage->st->ConIn;
	io.ctx = &uc;
	io.alloc = uefi_alloc;
	io.free = uefi_free;
	io.stall = uefi_stall;
	io.write_cfg = uefi_write_cfg;
	io.apply_vram = uefi_apply_vram;
	io.restore_cmos = uefi_restore_cmos;
	io.hw = &uc.hw;
	io.max_idle_polls = 0u;

	memset(&res, 0, sizeof(res));
	(void)stage_ui_run_session(&io, &stage->cfg, &effective, ui_enabled, splash_enabled,
				   timeout_ms, NULL, &res);

	if (res.gop_drawn)
		stage_ui_clear_console(gop, stage->st->ConOut);

	stage->ui_bypass_stage = res.bypass_stage;
	stage->ui_needs_reset = res.needs_reset;
	return res.cfg_saved;
}
