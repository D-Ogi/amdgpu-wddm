/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Nagi EFI GOP Loading Screen and Nagi EFI Setup UI for bc250-stage.
 *
 * Renders to the existing UEFI GOP mode via Blt(EfiBltBufferToVideo) and never
 * calls GOP SetMode or RuntimeServices SetVariable.
 */
#ifndef STAGE_UI_H
#define STAGE_UI_H
#include <stddef.h>
#include "efi.h"
#include "stage_cfg.h"

struct stage;

#define STAGE_UI_CANVAS_W	760u
#define STAGE_UI_CANVAS_H	500u

#define NAGI_ART_WIDTH		192u
#define NAGI_ART_HEIGHT		192u
#define NAGI_ART_COLORS		128u

/* UEFI 2.10 EFI_INPUT_KEY scan codes (Appendix B). */
#define EFI_SCAN_UP		0x01u
#define EFI_SCAN_DOWN		0x02u
#define EFI_SCAN_RIGHT		0x03u
#define EFI_SCAN_LEFT		0x04u
#define EFI_SCAN_F4		0x0Eu
#define EFI_SCAN_F10		0x14u
#define EFI_SCAN_ESC		0x17u

enum nagi_pose {
	NAGI_POSE_DEFAULT = 0,
	NAGI_POSE_SECURITY = 1,
	NAGI_POSE_CAUTION = 2,
	NAGI_POSE_POWER = 3,
	NAGI_POSE_COUNT = 4
};

struct nagi_pose_art {
	const unsigned char (*palette)[3];	/* 128 x { R, G, B }, index 0 = #0E131D */
	const unsigned char *rle;
	unsigned rle_bytes;
};

enum stage_ui_screen {
	STAGE_UI_SCREEN_LOADING = 0,
	STAGE_UI_SCREEN_SETUP = 1
};

enum stage_ui_item {
	STAGE_UI_ITEM_SB = 0,
	STAGE_UI_ITEM_SB_MODE = 1,
	STAGE_UI_ITEM_TPM = 2,
	STAGE_UI_ITEM_UNLOCK = 3,
	STAGE_UI_ITEM_ACPI = 4,
	STAGE_UI_ITEM_SPLASH = 5,
	STAGE_UI_ITEM_TIMEOUT = 6,
	STAGE_UI_ITEM_SAVE = 7,
	STAGE_UI_ITEM_DISCARD = 8,
	STAGE_UI_ITEM_RESET = 9,
	STAGE_UI_ITEM_COUNT = 10
};

enum stage_ui_modal {
	STAGE_UI_MODAL_NONE = 0,
	STAGE_UI_MODAL_CONFIRM_SAVE = 1,
	STAGE_UI_MODAL_CONFIRM_DISCARD = 2,
	STAGE_UI_MODAL_SAVE_ERROR = 3
};

enum stage_ui_action {
	STAGE_UI_ACT_NONE = 0,
	STAGE_UI_ACT_ENTER_SETUP = 1,
	STAGE_UI_ACT_REDRAW = 2,
	STAGE_UI_ACT_SAVE_AND_BOOT = 3,
	STAGE_UI_ACT_DISCARD_AND_BOOT = 4
};

struct stage_ui_state {
	enum stage_ui_screen screen;
	enum stage_ui_item focus;
	enum stage_ui_modal modal;
	struct stage_cfg loading_cfg;		/* effective boot profile shown on loading screen */
	struct stage_cfg saved;			/* last saved persistent cfg */
	struct stage_cfg edit;			/* in-progress Setup edits */
	int dirty;
	unsigned progress_permille;		/* 0..1000 */
	unsigned elapsed_ms;
	unsigned timeout_ms;
};

/* I/O abstraction for running the UI loop on real UEFI or in host tests. */
struct stage_ui_io {
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop;
	EFI_SIMPLE_TEXT_INPUT_PROTOCOL *con_in;
	void *ctx;
	void *(*alloc)(void *ctx, size_t bytes);
	void (*free)(void *ctx, void *ptr);
	void (*stall)(void *ctx, unsigned microseconds);
	int (*write_cfg)(void *ctx, const char *text, size_t bytes);	/* 1 on success, 0 on failure */
	unsigned max_idle_polls;		/* 0 = unlimited (real UEFI); >0 bounds host test loops */
};

/* Returns embedded portrait metadata for pose, or NULL if out of range. */
const struct nagi_pose_art *stage_ui_art_get(enum nagi_pose pose);

/* Decodes PackBits-style RLE into dst (exact dst_bytes). Returns 1 on success, 0 on malformed input. */
int stage_ui_rle_decode(const unsigned char *src, size_t src_bytes, unsigned char *dst, size_t dst_bytes);

/* Pure reactive portrait selector based on screen, focus, security state, and active modal. */
enum nagi_pose stage_ui_select_pose(const struct stage_ui_state *st);

/* Initializes UI state for the loading screen. */
void stage_ui_state_init(struct stage_ui_state *st, const struct stage_cfg *saved,
			 const struct stage_cfg *effective, unsigned timeout_ms);

/* Processes one keystroke through the loading/setup state machine.
 * Inside Setup, F10 (ScanCode == 0x14) is always ignored (NO-OP). */
enum stage_ui_action stage_ui_handle_key(struct stage_ui_state *st, UINT16 scan_code, CHAR16 unicode_char);

/* Computes integer scale factor (1..3) for screen_w x screen_h, or 0 if screen is too small. */
unsigned stage_ui_compute_scale(unsigned screen_w, unsigned screen_h);

/* Renders the current UI state into a 760x500 EFI_GRAPHICS_OUTPUT_BLT_PIXEL canvas. */
void stage_ui_render_canvas(const struct stage_ui_state *st, EFI_GRAPHICS_OUTPUT_BLT_PIXEL *canvas);

/* Presents a 760x500 canvas centered onto gop using Blt (never SetMode). */
EFI_STATUS stage_ui_present(EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, const EFI_GRAPHICS_OUTPUT_BLT_PIXEL *canvas,
			    EFI_GRAPHICS_OUTPUT_BLT_PIXEL *strip, unsigned strip_logical_rows, int clear_bg);

/* Runs the complete loading screen + optional interactive Setup session.
 * Updates *persisted_cfg if the user confirms Save & Boot.
 * Returns 1 if configuration was saved, 0 otherwise. */
int stage_ui_run_session(const struct stage_ui_io *io, struct stage_cfg *persisted_cfg,
			 const struct stage_cfg *effective_cfg, int ui_enabled, int splash_enabled,
			 unsigned timeout_ms, struct stage_ui_state *final_state);

/* UEFI entry point called by main.c before modules execute. */
void stage_ui_run(struct stage *stage);

#endif
