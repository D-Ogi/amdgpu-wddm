/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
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

#define UI_SPLASH_TICK_MS	50u
#define UI_SETUP_POLL_US	20000u
#define UI_STRIP_LOGICAL_ROWS	4u
#define UI_DRAIN_LIMIT		256u

static const EFI_GUID gop_guid = EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
static const EFI_GUID mp_services_guid = EFI_MP_SERVICES_PROTOCOL_GUID;

/* Static BSS scratch buffer for decoding a 192x192 portrait (avoids 36 KiB stack frame). */
static unsigned char pose_decode_buf[NAGI_ART_WIDTH * NAGI_ART_HEIGHT];

/* ---- color palette ------------------------------------------------------------------------------- */

static EFI_GRAPHICS_OUTPUT_BLT_PIXEL px_rgb(unsigned r, unsigned g, unsigned b)
{
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL p;
	p.Blue = (UINT8)b;
	p.Green = (UINT8)g;
	p.Red = (UINT8)r;
	p.Reserved = 0;
	return p;
}

#define COL_BG		px_rgb(0x0Eu, 0x13u, 0x1Du)	/* #0E131D dark slate canvas */
#define COL_PANEL	px_rgb(0x15u, 0x1Du, 0x2Bu)	/* #151D2B card panel */
#define COL_PANEL_DEEP	px_rgb(0x11u, 0x18u, 0x25u)	/* recessed inner box */
#define COL_ROW_FOCUS	px_rgb(0x1Bu, 0x27u, 0x3Au)	/* focused row fill */
#define COL_BORDER	px_rgb(0x23u, 0x33u, 0x49u)	/* #233349 border */
#define COL_CYAN	px_rgb(0x38u, 0xBDu, 0xF8u)	/* #38BDF8 cyan accent / security */
#define COL_CYAN_BG	px_rgb(0x10u, 0x28u, 0x3Au)	/* dark cyan pill fill */
#define COL_AMBER	px_rgb(0xF5u, 0x9Eu, 0x0Bu)	/* #F59E0B warm amber Nagi / power */
#define COL_AMBER_BG	px_rgb(0x2Bu, 0x21u, 0x12u)	/* dark amber pill fill */
#define COL_ROSE	px_rgb(0xF4u, 0x3Fu, 0x5Eu)	/* #F43F5E caution / warning */
#define COL_ROSE_BG	px_rgb(0x2Du, 0x14u, 0x20u)	/* dark rose pill fill */
#define COL_MUTED_BG	px_rgb(0x1Au, 0x22u, 0x32u)	/* muted pill fill */
#define COL_TEXT	px_rgb(0xE2u, 0xE8u, 0xF0u)	/* #E2E8F0 primary text */
#define COL_MUTED	px_rgb(0x94u, 0xA3u, 0xB8u)	/* #94A3B8 muted text */
#define COL_DIM		px_rgb(0x52u, 0x62u, 0x7Au)	/* disabled control text */

/* ---- art & RLE decoder --------------------------------------------------------------------------- */

const struct nagi_pose_art *stage_ui_art_get(enum nagi_pose pose)
{
	if ((unsigned)pose >= NAGI_POSE_COUNT) return NULL;
	return &nagi_pose_table[pose];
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
	}
	st->dirty = 0;
	st->progress_permille = 0;
	st->elapsed_ms = 0;
	st->timeout_ms = stage_cfg_normalize_timeout(timeout_ms);
}

static unsigned next_timeout(unsigned cur, int dir)
{
	if (dir < 0) {
		if (cur == 500u) return 3000u;
		if (cur == 1500u) return 500u;
		return 1500u;
	}
	if (cur == 500u) return 1500u;
	if (cur == 1500u) return 3000u;
	return 500u;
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

enum stage_ui_action stage_ui_handle_key(struct stage_ui_state *st, UINT16 scan_code, CHAR16 unicode_char)
{
	if (st == NULL) return STAGE_UI_ACT_NONE;

	if (st->screen == STAGE_UI_SCREEN_LOADING) {
		if (scan_code == EFI_SCAN_F10) {
			st->screen = STAGE_UI_SCREEN_SETUP;
			st->focus = uma_is_ready(st) ? STAGE_UI_ITEM_MEM_SPLIT : STAGE_UI_ITEM_SB;
			st->modal = STAGE_UI_MODAL_NONE;
			st->edit = st->saved;
			st->edit_vram_mib = st->saved_vram_mib;
			st->dirty = 0;
			return STAGE_UI_ACT_ENTER_SETUP;
		}
		return STAGE_UI_ACT_NONE;
	}

	/* HARD F10 SAFETY RULE: inside Nagi EFI Setup (and all modals), F10 is strictly a NO-OP. */
	if (scan_code == EFI_SCAN_F10)
		return STAGE_UI_ACT_NONE;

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
			if (uma_is_ready(st))
				st->edit_vram_mib = STAGE_UMA_VRAM_8GB;
			refresh_dirty(st);
			return STAGE_UI_ACT_REDRAW;
		}
	}
	return STAGE_UI_ACT_NONE;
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

static void draw_pose_portrait(EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb, unsigned x, unsigned y, enum nagi_pose pose)
{
	const struct nagi_pose_art *art = stage_ui_art_get(pose);
	unsigned py, px;
	if (art == NULL) return;
	if (!stage_ui_rle_decode(art->rle, art->rle_bytes, pose_decode_buf, sizeof(pose_decode_buf))) {
		fill_rect(fb, x, y, NAGI_ART_WIDTH, NAGI_ART_HEIGHT, COL_BG);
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
			fb[dy * STAGE_UI_CANVAS_W + dx] =
				px_rgb(art->palette[idx][0], art->palette[idx][1], art->palette[idx][2]);
		}
	}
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

static void render_loading_screen(const struct stage_ui_state *st, EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb)
{
	const struct stage_cfg *cfg = &st->loading_cfg;
	const unsigned oy = 14u;	/* vertically centered inside 760x528 */
	unsigned bar_w = 648u, fill_w;
	unsigned rem_ms;
	char countdown[24];
	char hw_line[80];

	fill_rect(fb, 0, 0, STAGE_UI_CANVAS_W, STAGE_UI_CANVAS_H, COL_BG);

	/* Main branding card. */
	draw_card(fb, 26u, 24u + oy, 708u, 452u, COL_PANEL, COL_BORDER, COL_BG);
	/* Top split accent stripe (amber Nagi left, cyan firmware right). */
	fill_rect(fb, 27u, 25u + oy, 196u, 3u, COL_AMBER);
	fill_rect(fb, 223u, 25u + oy, 510u, 3u, COL_CYAN);

	/* Title bar. */
	draw_text(fb, 52u, 44u + oy, "NAGI", COL_AMBER, 2u);
	draw_text(fb, 52u + 4u * 16u, 44u + oy, " // ", COL_CYAN, 2u);
	draw_text(fb, 52u + 8u * 16u, 44u + oy, "BC-250 EFI STAGE", COL_TEXT, 2u);
	format_hw_strip(&st->hw, hw_line, sizeof(hw_line));
	draw_text(fb, 52u, 82u + oy, hw_line, COL_MUTED, 1u);
	draw_pill(fb, 594u, 48u + oy, 114u, 24u, "PRE-OS v" STAGE_VERSION, COL_CYAN, COL_CYAN_BG, COL_CYAN, COL_PANEL, 0);
	fill_rect(fb, 52u, 108u + oy, 656u, 1u, COL_BORDER);

	/* Left column: Default Nagi portrait frame. */
	draw_card(fb, 52u, 124u + oy, 208u, 208u, COL_BG, COL_BORDER, COL_PANEL);
	draw_pose_portrait(fb, 60u, 132u + oy, NAGI_POSE_DEFAULT);
	draw_corner_brackets(fb, 52u, 124u + oy, 208u, 208u, 12u, COL_CYAN);
	draw_text_centered(fb, 52u, 208u, 340u + oy, "NAGI // BOOT READY", COL_AMBER, 1u);

	/* Right column: 4 boot module status pills. */
	draw_text(fb, 282u, 124u + oy, "ACTIVE MODULES & BOOT PROFILE", COL_MUTED, 1u);

	/* Pill 1: Secure Boot */
	draw_card(fb, 282u, 148u + oy, 426u, 44u, COL_PANEL_DEEP, COL_BORDER, COL_PANEL);
	draw_text(fb, 298u, 162u + oy, "Secure Boot", COL_TEXT, 1u);
	if (!cfg->sb)
		draw_pill(fb, 574u, 158u + oy, 122u, 24u, "OFF", COL_ROSE, COL_ROSE_BG, COL_ROSE, COL_PANEL_DEEP, 1);
	else if (cfg->sb_mode == STAGE_SB_ENFORCE)
		draw_pill(fb, 574u, 158u + oy, 122u, 24u, "ENFORCE", COL_CYAN, COL_CYAN_BG, COL_CYAN, COL_PANEL_DEEP, 1);
	else
		draw_pill(fb, 574u, 158u + oy, 122u, 24u, "AUDIT", COL_AMBER, COL_AMBER_BG, COL_AMBER, COL_PANEL_DEEP, 1);

	/* Pill 2: Pre-OS TPM */
	draw_card(fb, 282u, 202u + oy, 426u, 44u, COL_PANEL_DEEP, COL_BORDER, COL_PANEL);
	draw_text(fb, 298u, 216u + oy, "Pre-OS TPM", COL_TEXT, 1u);
	if (cfg->tpm)
		draw_pill(fb, 574u, 212u + oy, 122u, 24u, "ENABLED", COL_CYAN, COL_CYAN_BG, COL_CYAN, COL_PANEL_DEEP, 1);
	else
		draw_pill(fb, 574u, 212u + oy, 122u, 24u, "OFF", COL_ROSE, COL_ROSE_BG, COL_ROSE, COL_PANEL_DEEP, 1);

	/* Pill 3: 8-Core Unlock */
	draw_card(fb, 282u, 256u + oy, 426u, 44u, COL_PANEL_DEEP, COL_BORDER, COL_PANEL);
	draw_text(fb, 298u, 270u + oy, "8-Core Unlock", COL_TEXT, 1u);
	if (cfg->unlock)
		draw_pill(fb, 574u, 266u + oy, 122u, 24u, "ACTIVE", COL_AMBER, COL_AMBER_BG, COL_AMBER, COL_PANEL_DEEP, 1);
	else
		draw_pill(fb, 574u, 266u + oy, 122u, 24u, "STOCK 6C", COL_MUTED, COL_MUTED_BG, COL_BORDER, COL_PANEL_DEEP, 1);

	/* Pill 4: ACPI + IOMMU */
	draw_card(fb, 282u, 310u + oy, 426u, 44u, COL_PANEL_DEEP, COL_BORDER, COL_PANEL);
	draw_text(fb, 298u, 324u + oy, "ACPI & IOMMU", COL_TEXT, 1u);
	if (cfg->acpi && cfg->iommu)
		draw_pill(fb, 574u, 320u + oy, 122u, 24u, "ENABLED", COL_CYAN, COL_CYAN_BG, COL_CYAN, COL_PANEL_DEEP, 1);
	else if (cfg->acpi || cfg->iommu)
		draw_pill(fb, 574u, 320u + oy, 122u, 24u, "PARTIAL", COL_AMBER, COL_AMBER_BG, COL_AMBER, COL_PANEL_DEEP, 1);
	else
		draw_pill(fb, 574u, 320u + oy, 122u, 24u, "OFF", COL_MUTED, COL_MUTED_BG, COL_BORDER, COL_PANEL_DEEP, 1);

	/* Progress bar. */
	rem_ms = st->elapsed_ms < st->timeout_ms ? st->timeout_ms - st->elapsed_ms : 0u;
	efl_format(countdown, sizeof(countdown), "%u.%us", rem_ms / 1000u, (rem_ms % 1000u) / 100u);
	draw_text(fb, 52u, 372u + oy, "Preparing Windows Boot Manager...", COL_TEXT, 1u);
	draw_text(fb, 708u - text_width(countdown, 1u), 372u + oy, countdown, COL_MUTED, 1u);

	draw_card(fb, 52u, 396u + oy, 656u, 16u, COL_BG, COL_BORDER, COL_PANEL);
	fill_w = (bar_w * (st->progress_permille > 1000u ? 1000u : st->progress_permille)) / 1000u;
	if (fill_w > 0u) {
		fill_rect(fb, 56u, 400u + oy, fill_w, 8u, COL_CYAN);
		if (fill_w >= 6u)
			fill_rect(fb, 56u + fill_w - 6u, 400u + oy, 6u, 8u, COL_AMBER);
	}

	/* Footer prompt. */
	fill_rect(fb, 52u, 428u + oy, 656u, 1u, COL_BORDER);
	{
		const char *p1 = "Press ";
		const char *p2 = "[F10]";
		const char *p3 = " for Nagi EFI Setup";
		unsigned total_w = text_width(p1, 1u) + text_width(p2, 1u) + text_width(p3, 1u);
		unsigned sx = 26u + (708u - total_w) / 2u;
		draw_text(fb, sx, 442u + oy, p1, COL_MUTED, 1u);
		sx += text_width(p1, 1u);
		draw_text(fb, sx, 442u + oy, p2, COL_AMBER, 1u);
		sx += text_width(p2, 1u);
		draw_text(fb, sx, 442u + oy, p3, COL_TEXT, 1u);
	}
}

/* ---- Setup Screen renderer ----------------------------------------------------------------------- */

static EFI_GRAPHICS_OUTPUT_BLT_PIXEL pose_accent(enum nagi_pose pose)
{
	switch (pose) {
	case NAGI_POSE_SECURITY: return COL_CYAN;
	case NAGI_POSE_CAUTION: return COL_ROSE;
	case NAGI_POSE_POWER: return COL_AMBER;
	default: return COL_CYAN;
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
	default: return "NAGI // READY";
	}
}

static const char *log_mode_label(int mode)
{
	int norm = stage_cfg_normalize_log_mode(mode);
	if (norm == STAGE_LOG_OFF) return "Off";
	if (norm == STAGE_LOG_LINE) return "Per-Line";
	return "End";
}

static const char *setup_help_text(const struct stage_ui_state *st)
{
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
		if (!uma_is_ready(st))
			return "BC-250 ABL extended CMOS split unavailable on this firmware or board.";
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
	case STAGE_UI_ITEM_TIMEOUT:
		return "Sets loading screen F10 prompt window: 500, 1500, or 3000 ms.";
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

static void render_setup_row(EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb, unsigned y, const char *label,
			     const char *value, EFI_GRAPHICS_OUTPUT_BLT_PIXEL val_col,
			     int focused, int editable, EFI_GRAPHICS_OUTPUT_BLT_PIXEL accent)
{
	char val_buf[36];
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL bg = focused ? COL_ROW_FOCUS : COL_PANEL_DEEP;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL border = focused ? accent : COL_BORDER;

	draw_card(fb, 30u, y, 460u, 25u, bg, border, COL_PANEL);
	if (focused) fill_rect(fb, 31u, y + 3u, 4u, 19u, accent);

	draw_text(fb, 44u, y + 4u, label, focused ? COL_TEXT : COL_MUTED, 1u);
	if (focused && editable)
		efl_format(val_buf, sizeof(val_buf), "< %s >", value);
	else
		efl_format(val_buf, sizeof(val_buf), "%s", value);
	draw_text(fb, 478u - text_width(val_buf, 1u), y + 4u, val_buf, val_col, 1u);
}

static void render_action_btn(EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb, unsigned x, unsigned y, unsigned w,
			      const char *label, int focused, int enabled,
			      EFI_GRAPHICS_OUTPUT_BLT_PIXEL fg, EFI_GRAPHICS_OUTPUT_BLT_PIXEL bg_focus,
			      EFI_GRAPHICS_OUTPUT_BLT_PIXEL border_focus)
{
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL bg = focused ? (enabled ? bg_focus : COL_ROW_FOCUS) : COL_PANEL_DEEP;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL border = focused ? (enabled ? border_focus : COL_MUTED) : COL_BORDER;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL txt = !enabled ? COL_DIM : (focused ? fg : COL_TEXT);

	draw_card(fb, x, y, w, 28u, bg, border, COL_PANEL);
	if (focused) fill_rect(fb, x + 1u, y + 3u, 4u, 22u, enabled ? border_focus : COL_MUTED);
	draw_text_centered(fb, x, w, y + 6u, label, txt, 1u);
}

static void render_modal(const struct stage_ui_state *st, EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb)
{
	const char *title = "";
	const char *body1 = "";
	const char *body2 = NULL;
	const char *ok_txt = "";
	const char *cancel_txt = "";
	char dyn_line[64];
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL accent = COL_CYAN;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL ok_bg = COL_CYAN_BG;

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
			accent = COL_AMBER;
			ok_bg = COL_AMBER_BG;
		} else {
			title = "CONFIRM SAVE & BOOT";
			body1 = "Save to bc250-stage.cfg & boot Windows?";
			ok_txt = "[Enter] Confirm";
			cancel_txt = "[Esc] Cancel";
			accent = COL_CYAN;
			ok_bg = COL_CYAN_BG;
		}
	} else if (st->modal == STAGE_UI_MODAL_CONFIRM_DISCARD) {
		title = "DISCARD UNSAVED CHANGES";
		body1 = "Discard unsaved changes & boot Windows?";
		ok_txt = "[Enter] Discard";
		cancel_txt = "[Esc] Stay";
		accent = COL_ROSE;
		ok_bg = COL_ROSE_BG;
	} else if (st->modal == STAGE_UI_MODAL_CONFIRM_SAFE_BOOT) {
		title = "ONE-TIME SAFE BOOT (BYPASS STAGE)";
		body1 = "Boot Windows directly skipping all stage modules?";
		body2 = "One-time only: bc250-stage.cfg is NOT modified.";
		ok_txt = "[Enter] Safe Boot";
		cancel_txt = "[Esc] Cancel";
		accent = COL_ROSE;
		ok_bg = COL_ROSE_BG;
	} else if (st->modal == STAGE_UI_MODAL_CONFIRM_RESTORE) {
		title = "RESTORE ABL CMOS BACKUP";
		body1 = "Restore abl-cmos.bak to CMOS & restart board?";
		efl_format(dyn_line, sizeof(dyn_line), "Backup split: %s",
			   st->hw.uma.backup_vram_mib == STAGE_UMA_VRAM_12GB ? "4 GB RAM / 12 GB VRAM"
									     : "8 GB RAM / 8 GB VRAM");
		body2 = dyn_line;
		ok_txt = "[Enter] Restore";
		cancel_txt = "[Esc] Cancel";
		accent = COL_AMBER;
		ok_bg = COL_AMBER_BG;
	} else {
		title = st->error_title[0] ? st->error_title : "CONFIG WRITE FAILED";
		body1 = st->error_msg[0] ? st->error_msg : "Could not write bc250-stage.cfg to ESP.";
		ok_txt = "[Enter] OK";
		cancel_txt = "[Esc] Close";
		accent = COL_ROSE;
		ok_bg = COL_ROSE_BG;
	}

	/* Shadow + dialog box (528x188 centered on 760x528). */
	fill_rect(fb, 122u, 176u, 524u, 188u, px_rgb(0x06u, 0x09u, 0x0Eu));
	draw_card(fb, 116u, 170u, 528u, 188u, COL_PANEL, accent, COL_BG);
	fill_rect(fb, 117u, 171u, 526u, 3u, accent);

	draw_text(fb, 140u, 190u, title, accent, 1u);
	fill_rect(fb, 140u, 212u, 480u, 1u, COL_BORDER);
	if (body2 != NULL) {
		draw_text_centered(fb, 128u, 504u, 230u, body1, COL_TEXT, 1u);
		draw_text_centered(fb, 128u, 504u, 256u, body2, COL_MUTED, 1u);
	} else {
		draw_text_centered(fb, 128u, 504u, 242u, body1, COL_TEXT, 1u);
	}

	draw_pill(fb, 184u, 302u, 178u, 32u, ok_txt, accent, ok_bg, accent, COL_PANEL, 0);
	draw_pill(fb, 398u, 302u, 178u, 32u, cancel_txt, COL_MUTED, COL_MUTED_BG, COL_BORDER, COL_PANEL, 0);
}

static void render_setup_screen(const struct stage_ui_state *st, EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb)
{
	enum nagi_pose pose = stage_ui_select_pose(st);
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL accent = pose_accent(pose);
	char hw_line[80];
	char timeout_str[16];
	const char *mem_val;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL mem_col;
	const char *cmos_tag;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL cmos_tag_col;

	fill_rect(fb, 0, 0, STAGE_UI_CANVAS_W, STAGE_UI_CANVAS_H, COL_BG);

	/* Main window panel (732x508). */
	draw_card(fb, 14u, 10u, 732u, 508u, COL_PANEL, COL_BORDER, COL_BG);
	fill_rect(fb, 15u, 11u, 210u, 3u, COL_AMBER);
	fill_rect(fb, 225u, 11u, 520u, 3u, accent);

	/* Header bar. */
	draw_text(fb, 30u, 22u, "NAGI EFI SETUP", COL_AMBER, 1u);
	draw_text(fb, 30u + 14u * 8u, 22u, "  //  BC-250 STAGE v" STAGE_VERSION, COL_TEXT, 1u);
	if (st->dirty)
		draw_pill(fb, 566u, 18u, 164u, 24u, "UNSAVED CHANGES", COL_AMBER, COL_AMBER_BG, COL_AMBER, COL_PANEL, 1);
	else
		draw_pill(fb, 582u, 18u, 148u, 24u, "SAVED PROFILE", COL_CYAN, COL_CYAN_BG, COL_CYAN, COL_PANEL, 1);

	/* Live Hardware Info Strip (sub-bar). */
	draw_card(fb, 30u, 47u, 700u, 24u, COL_PANEL_DEEP, COL_BORDER, COL_PANEL);
	fill_rect(fb, 39u, 56u, 6u, 6u, st->hw.board_is_bc250 ? COL_CYAN : COL_MUTED);
	format_hw_strip(&st->hw, hw_line, sizeof(hw_line));
	draw_text(fb, 52u, 51u, hw_line, COL_TEXT, 1u);
	if (can_restore_cmos(st)) {
		cmos_tag = "CMOS BAK: READY";
		cmos_tag_col = COL_CYAN;
	} else if (uma_is_ready(st)) {
		cmos_tag = "CMOS BAK: NONE";
		cmos_tag_col = COL_MUTED;
	} else {
		cmos_tag = "CMOS: READ-ONLY";
		cmos_tag_col = COL_DIM;
	}
	draw_text(fb, 720u - text_width(cmos_tag, 1u), 51u, cmos_tag, cmos_tag_col, 1u);

	/* Left column: 10 hardware & boot configuration rows. */
	draw_text(fb, 32u, 77u, "HARDWARE & BOOT CONFIGURATION", COL_MUTED, 1u);

	if (uma_is_ready(st)) {
		if (st->edit_vram_mib == STAGE_UMA_VRAM_12GB) {
			mem_val = "4 GB / 12 GB";
			mem_col = COL_ROSE;
		} else {
			mem_val = "8 GB / 8 GB";
			mem_col = COL_AMBER;
		}
	} else {
		mem_val = "N/A (not BC-250)";
		mem_col = COL_DIM;
	}
	render_setup_row(fb, 97u, "Memory Split (RAM/VRAM)", mem_val, mem_col,
			 st->focus == STAGE_UI_ITEM_MEM_SPLIT, uma_is_ready(st), accent);

	render_setup_row(fb, 124u, "Secure Boot",
			 st->edit.sb ? "Enabled" : "Disabled",
			 st->edit.sb ? COL_CYAN : COL_ROSE,
			 st->focus == STAGE_UI_ITEM_SB, 1, accent);

	render_setup_row(fb, 151u, "Secure Boot Mode",
			 st->edit.sb_mode == STAGE_SB_ENFORCE ? "Enforce" : "Audit",
			 !st->edit.sb ? COL_MUTED : (st->edit.sb_mode == STAGE_SB_ENFORCE ? COL_CYAN : COL_AMBER),
			 st->focus == STAGE_UI_ITEM_SB_MODE, 1, accent);

	render_setup_row(fb, 178u, "Pre-OS TPM 2.0",
			 st->edit.tpm ? "Enabled" : "Disabled",
			 st->edit.tpm ? COL_CYAN : COL_ROSE,
			 st->focus == STAGE_UI_ITEM_TPM, 1, accent);

	render_setup_row(fb, 205u, "8-Core CPU Unlock",
			 st->edit.unlock ? "Enabled" : "Disabled",
			 st->edit.unlock ? COL_AMBER : COL_MUTED,
			 st->focus == STAGE_UI_ITEM_UNLOCK, 1, accent);

	render_setup_row(fb, 232u, "ACPI Table Repair",
			 st->edit.acpi ? "Enabled" : "Disabled",
			 st->edit.acpi ? COL_CYAN : COL_MUTED,
			 st->focus == STAGE_UI_ITEM_ACPI, 1, accent);

	render_setup_row(fb, 259u, "IOMMU IVRS Setup",
			 st->edit.iommu ? "Enabled" : "Disabled",
			 st->edit.iommu ? COL_CYAN : COL_MUTED,
			 st->focus == STAGE_UI_ITEM_IOMMU, 1, accent);

	render_setup_row(fb, 286u, "Stage Boot Log",
			 log_mode_label(st->edit.log_mode),
			 st->edit.log_mode == STAGE_LOG_OFF ? COL_MUTED : COL_TEXT,
			 st->focus == STAGE_UI_ITEM_LOG, 1, accent);

	render_setup_row(fb, 313u, "Boot Splash Screen",
			 st->edit.ui_splash ? "Enabled" : "Disabled",
			 st->edit.ui_splash ? COL_CYAN : COL_MUTED,
			 st->focus == STAGE_UI_ITEM_SPLASH, 1, accent);

	efl_format(timeout_str, sizeof(timeout_str), "%u ms", stage_cfg_normalize_timeout(st->edit.ui_timeout_ms));
	render_setup_row(fb, 340u, "Splash Timeout", timeout_str, COL_TEXT,
			 st->focus == STAGE_UI_ITEM_TIMEOUT, 1, accent);

	/* Action buttons (2-col primary + full-width Safe Boot + 2-col utilities). */
	fill_rect(fb, 30u, 371u, 460u, 1u, COL_BORDER);
	render_action_btn(fb, 30u, 378u, 226u, "[ Save & Boot Windows ]",
			  st->focus == STAGE_UI_ITEM_SAVE, 1, COL_CYAN, COL_CYAN_BG, COL_CYAN);
	render_action_btn(fb, 264u, 378u, 226u, "[ Discard & Boot ]",
			  st->focus == STAGE_UI_ITEM_DISCARD, 1, COL_ROSE, COL_ROSE_BG, COL_ROSE);

	render_action_btn(fb, 30u, 412u, 460u, "[ Safe Boot (Bypass Stage) ]",
			  st->focus == STAGE_UI_ITEM_SAFE_BOOT, 1, COL_ROSE, COL_ROSE_BG, COL_ROSE);

	render_action_btn(fb, 30u, 446u, 254u, "[ Restore CMOS Backup ]",
			  st->focus == STAGE_UI_ITEM_RESTORE_CMOS, can_restore_cmos(st),
			  COL_AMBER, COL_AMBER_BG, COL_AMBER);
	render_action_btn(fb, 292u, 446u, 198u, "[ Reset Defaults ]",
			  st->focus == STAGE_UI_ITEM_RESET, 1, COL_AMBER, COL_AMBER_BG, COL_AMBER);

	/* Right sidebar: Reactive Nagi portrait + contextual help card. */
	draw_card(fb, 506u, 77u, 224u, 397u, COL_PANEL_DEEP, accent, COL_PANEL);
	draw_card(fb, 518u, 89u, 200u, 200u, COL_BG, COL_BORDER, COL_PANEL_DEEP);
	draw_pose_portrait(fb, 522u, 93u, pose);
	draw_corner_brackets(fb, 518u, 89u, 200u, 200u, 10u, accent);

	draw_text_centered(fb, 506u, 224u, 297u, pose_badge(st, pose), accent, 1u);
	draw_card(fb, 518u, 320u, 200u, 142u, COL_PANEL, COL_BORDER, COL_PANEL_DEEP);
	draw_text_wrapped(fb, 528u, 330u, 22u, 6u, 20u, setup_help_text(st), COL_TEXT);

	/* Footer key legend. */
	fill_rect(fb, 30u, 484u, 700u, 1u, COL_BORDER);
	draw_text_centered(fb, 14u, 732u, 494u,
			   "[Up/Dn] Select  [Lt/Rt/Spc] Change  [F4] Save  [Esc] Exit",
			   COL_MUTED, 1u);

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

EFI_STATUS stage_ui_present(EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, const EFI_GRAPHICS_OUTPUT_BLT_PIXEL *canvas,
			    EFI_GRAPHICS_OUTPUT_BLT_PIXEL *strip, unsigned strip_logical_rows, int clear_bg)
{
	unsigned screen_w, screen_h, scale, out_w, out_h, dst_x, dst_y;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL bg = COL_BG;
	EFI_STATUS status;

	if (gop == NULL || gop->Blt == NULL || gop->Mode == NULL || gop->Mode->Info == NULL || canvas == NULL)
		return EFI_INVALID_PARAMETER;

	screen_w = gop->Mode->Info->HorizontalResolution;
	screen_h = gop->Mode->Info->VerticalResolution;
	scale = stage_ui_compute_scale(screen_w, screen_h);
	if (scale == 0u) return EFI_UNSUPPORTED;

	if (clear_bg) {
		status = gop->Blt(gop, &bg, EfiBltVideoFill, 0, 0, 0, 0, screen_w, screen_h, 0);
		if (EFI_ERROR(status)) return status;
	}

	out_w = STAGE_UI_CANVAS_W * scale;
	out_h = STAGE_UI_CANVAS_H * scale;
	dst_x = (screen_w - out_w) / 2u;
	dst_y = (screen_h - out_h) / 2u;

	if (scale == 1u) {
		return gop->Blt(gop, (EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)canvas, EfiBltBufferToVideo,
				0, 0, dst_x, dst_y, STAGE_UI_CANVAS_W, STAGE_UI_CANVAS_H, 0);
	}

	if (strip == NULL || strip_logical_rows == 0u) return EFI_INVALID_PARAMETER;
	{
		unsigned y = 0u;
		while (y < STAGE_UI_CANVAS_H) {
			unsigned chunk = STAGE_UI_CANVAS_H - y;
			unsigned ly, lx, sy, sx;
			if (chunk > strip_logical_rows) chunk = strip_logical_rows;
			for (ly = 0u; ly < chunk; ly++) {
				const EFI_GRAPHICS_OUTPUT_BLT_PIXEL *src_row =
					canvas + (size_t)(y + ly) * STAGE_UI_CANVAS_W;
				EFI_GRAPHICS_OUTPUT_BLT_PIXEL *first_dst =
					strip + (size_t)(ly * scale) * out_w;
				EFI_GRAPHICS_OUTPUT_BLT_PIXEL *p = first_dst;
				for (lx = 0u; lx < STAGE_UI_CANVAS_W; lx++) {
					EFI_GRAPHICS_OUTPUT_BLT_PIXEL px = src_row[lx];
					for (sx = 0u; sx < scale; sx++) *p++ = px;
				}
				for (sy = 1u; sy < scale; sy++) {
					memcpy(first_dst + (size_t)sy * out_w, first_dst,
					       (size_t)out_w * sizeof(*first_dst));
				}
			}
			status = gop->Blt(gop, strip, EfiBltBufferToVideo,
					  0, 0, dst_x, dst_y + y * scale, out_w, chunk * scale, 0);
			if (EFI_ERROR(status)) return status;
			y += chunk;
		}
	}
	return EFI_SUCCESS;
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

	/* Phase 1: Loading Screen with smooth progress bar and F10 check. */
	if (!entered_setup) {
		unsigned elapsed = 0u;
		int first_frame = 1;
		for (;;) {
			EFI_INPUT_KEY key;
			unsigned k;
			for (k = 0u; k < 32u; k++) {
				if (io->con_in->ReadKeyStroke(io->con_in, &key) != EFI_SUCCESS) break;
				if (stage_ui_handle_key(&st, key.ScanCode, key.UnicodeChar) == STAGE_UI_ACT_ENTER_SETUP) {
					entered_setup = 1;
					break;
				}
			}
			if (entered_setup) break;

			st.elapsed_ms = elapsed;
			st.progress_permille = st.timeout_ms ? (elapsed * 1000u) / st.timeout_ms : 1000u;
			if (st.progress_permille > 1000u) st.progress_permille = 1000u;
			stage_ui_render_canvas(&st, canvas);
			if (EFI_ERROR(stage_ui_present(io->gop, canvas, strip, strip_rows, first_frame))) break;
			first_frame = 0;

			if (elapsed >= st.timeout_ms) break;
			if (io->stall != NULL) io->stall(io->ctx, UI_SPLASH_TICK_MS * 1000u);
			elapsed += UI_SPLASH_TICK_MS;
		}
	}

	/* Phase 2: Nagi EFI Setup. */
	if (entered_setup) {
		unsigned idle_polls = 0u;
		/* HARD F10 SAFETY RULE: immediately Reset ConIn and drain all remaining queued keys. */
		drain_keys(io->con_in);

		stage_ui_render_canvas(&st, canvas);
		(void)stage_ui_present(io->gop, canvas, strip, strip_rows, 1);

		for (;;) {
			EFI_INPUT_KEY key;
			EFI_STATUS ks = io->con_in->ReadKeyStroke(io->con_in, &key);
			if (ks == EFI_SUCCESS) {
				enum stage_ui_action act = stage_ui_handle_key(&st, key.ScanCode, key.UnicodeChar);
				idle_polls = 0u;
				if (act == STAGE_UI_ACT_REDRAW) {
					stage_ui_render_canvas(&st, canvas);
					(void)stage_ui_present(io->gop, canvas, strip, strip_rows, 0);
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

	/* Always claim UI load options so ui=0 / ui.splash= / ui.timeout_ms= are never flagged unknown. */
	ui_enabled = stage_option_flag(&stage->options, "ui", 1);
	splash_enabled = stage_option_flag(&stage->options, "ui.splash", stage->cfg.ui_splash);
	timeout_ms = stage_cfg_timeout_option(&stage->options, stage->cfg.ui_timeout_ms);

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
	stage_uma_probe(&uc.uma_hw, uc.hw.board_is_bc250 && uc.hw.bios_id != 0u, uc.hw.bios_id, &uc.hw.uma);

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

	stage->ui_bypass_stage = res.bypass_stage;
	stage->ui_needs_reset = res.needs_reset;
	return res.cfg_saved;
}
