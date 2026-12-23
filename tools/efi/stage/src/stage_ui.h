/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM */
/*
 * Nagi EFI GOP Loading Screen and Nagi EFI Setup UI v2 for bc250-stage.
 *
 * Renders to the existing UEFI GOP mode via Blt(EfiBltBufferToVideo) and never
 * calls GOP SetMode or RuntimeServices SetVariable.
 */
#ifndef STAGE_UI_H
#define STAGE_UI_H
#include <stddef.h>
#include "efi.h"
#include "stage_cfg.h"
#include "stage_uma.h"

struct stage;

#define STAGE_UI_CANVAS_W	760u
#define STAGE_UI_CANVAS_H	528u

#define NAGI_ART_WIDTH		192u
#define NAGI_ART_HEIGHT		192u
#define NAGI_ART_COLORS		128u
#define NAGI_FULLBODY_WIDTH	192u
#define NAGI_FULLBODY_HEIGHT	432u
#define STAGE_UI_PAN_PCT	82u
#define NAGI_IDLE_FRAMES	4u
#define STAGE_UI_IDLE_F0_MS	1500u
#define STAGE_UI_IDLE_F1_MS	150u
#define STAGE_UI_IDLE_F2_MS	300u
#define STAGE_UI_IDLE_F3_MS	350u
#define STAGE_UI_IDLE_CYCLE_MS	(STAGE_UI_IDLE_F0_MS + STAGE_UI_IDLE_F1_MS + \
				 STAGE_UI_IDLE_F2_MS + STAGE_UI_IDLE_F3_MS)

/* UEFI 2.10 EFI_INPUT_KEY scan codes (Appendix B). */
#define EFI_SCAN_UP		0x01u
#define EFI_SCAN_DOWN		0x02u
#define EFI_SCAN_RIGHT		0x03u
#define EFI_SCAN_LEFT		0x04u
#define EFI_SCAN_F4		0x0Eu
#define EFI_SCAN_F9		0x13u
#define EFI_SCAN_F10		0x14u
#define EFI_SCAN_ESC		0x17u

enum nagi_pose {
	NAGI_POSE_DEFAULT = 0,
	NAGI_POSE_SECURITY = 1,
	NAGI_POSE_CAUTION = 2,
	NAGI_POSE_POWER = 3,
	NAGI_POSE_COUNT = 4
};

enum nagi_holiday_pose {
	NAGI_HOLIDAY_POSE_DEFAULT = 0,
	NAGI_HOLIDAY_POSE_SECURITY = 1,
	NAGI_HOLIDAY_POSE_CAUTION = 2,
	NAGI_HOLIDAY_POSE_POWER = 3,
	NAGI_HOLIDAY_POSE_COUNT = 4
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
	STAGE_UI_ITEM_MEM_SPLIT = 0,
	STAGE_UI_ITEM_SB = 1,
	STAGE_UI_ITEM_SB_MODE = 2,
	STAGE_UI_ITEM_TPM = 3,
	STAGE_UI_ITEM_UNLOCK = 4,
	STAGE_UI_ITEM_ACPI = 5,
	STAGE_UI_ITEM_IOMMU = 6,
	STAGE_UI_ITEM_LOG = 7,
	STAGE_UI_ITEM_SPLASH = 8,
	STAGE_UI_ITEM_MASCOT = 9,
	STAGE_UI_ITEM_TIMEOUT = 10,
	STAGE_UI_ITEM_SAVE = 11,
	STAGE_UI_ITEM_DISCARD = 12,
	STAGE_UI_ITEM_SAFE_BOOT = 13,
	STAGE_UI_ITEM_RESTORE_CMOS = 14,
	STAGE_UI_ITEM_RESET = 15,
	STAGE_UI_ITEM_COUNT = 16
};

enum stage_ui_modal {
	STAGE_UI_MODAL_NONE = 0,
	STAGE_UI_MODAL_CONFIRM_SAVE = 1,
	STAGE_UI_MODAL_CONFIRM_DISCARD = 2,
	STAGE_UI_MODAL_CONFIRM_SAFE_BOOT = 3,
	STAGE_UI_MODAL_CONFIRM_RESTORE = 4,
	STAGE_UI_MODAL_SAVE_ERROR = 5
};

enum stage_ui_action {
	STAGE_UI_ACT_NONE = 0,
	STAGE_UI_ACT_ENTER_SETUP = 1,
	STAGE_UI_ACT_REDRAW = 2,
	STAGE_UI_ACT_SAVE_AND_BOOT = 3,
	STAGE_UI_ACT_DISCARD_AND_BOOT = 4,
	STAGE_UI_ACT_SAFE_BOOT = 5,
	STAGE_UI_ACT_RESTORE_CMOS = 6,
	STAGE_UI_ACT_TOGGLE_HOLIDAY = 7,
	STAGE_UI_ACT_CONTINUE_BOOT = 8
};

/* Live hardware telemetry displayed in Setup header strip and used for UMA split control. */
struct stage_ui_hw_info {
	int board_is_bc250;		/* 1 when BC-250 PCI+SMBIOS matched */
	unsigned bios_id;		/* qualified BIOS major (e.g. 2, 3, 5), 0 if unknown */
	unsigned cpu_threads;		/* enabled logical processors (0 if unknown) */
	struct stage_uma_info uma;	/* BC-250 ABL CMOS state + ESP backup status */
};

/* Session outcomes returned to the caller (main.c or host tests). */
struct stage_ui_result {
	int cfg_saved;			/* 1 when bc250-stage.cfg was written */
	int bypass_stage;		/* 1 when one-time Safe Boot (Bypass Stage) was confirmed */
	int needs_reset;		/* 1 when CMOS split was changed or restored -> warm reset */
	int cmos_restored;		/* 1 when Restore CMOS Backup succeeded */
	int gop_drawn;			/* 1 when GOP framebuffer was drawn by the UI */
};

struct stage_ui_state {
	enum stage_ui_screen screen;
	enum stage_ui_item focus;
	enum stage_ui_modal modal;
	struct stage_cfg loading_cfg;		/* effective boot profile shown on loading screen */
	struct stage_cfg saved;			/* last saved persistent cfg */
	struct stage_cfg edit;			/* in-progress Setup edits */
	struct stage_ui_hw_info hw;		/* live hardware info + UMA CMOS state */
	unsigned saved_vram_mib;		/* observed CMOS VRAM split (8192/12288), 0 if N/A */
	unsigned edit_vram_mib;			/* in-progress Setup VRAM split, 0 if N/A */
	int dirty;
	unsigned progress_permille;		/* 0..1000 */
	unsigned elapsed_ms;
	unsigned timeout_ms;
	unsigned pulse_phase;			/* 0 = bright, 1 = soft dimmed Setup status dot */
	int holiday_mode;			/* 1 when F9 Holiday Easter Egg theme is active */
	unsigned snow_frame;			/* deterministic snowfall animation tick counter */
	unsigned idle_elapsed_ms;		/* Setup normal-mode DEFAULT idle animation clock (mod cycle) */
	char error_title[48];
	char error_msg[64];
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
	enum stage_uma_op_status (*apply_vram)(void *ctx, unsigned target_vram_mib);
	enum stage_uma_op_status (*restore_cmos)(void *ctx);
	const struct stage_ui_hw_info *hw;	/* optional live HW info (NULL = generic UEFI / N/A) */
	unsigned max_idle_polls;		/* 0 = unlimited (real UEFI); >0 bounds host test loops */
};

/* Returns embedded portrait metadata for pose, or NULL if out of range. */
const struct nagi_pose_art *stage_ui_art_get(enum nagi_pose pose);

/* Returns embedded Holiday portrait metadata for pose, or NULL if out of range. */
const struct nagi_pose_art *stage_ui_holiday_art_get(enum nagi_holiday_pose pose);

/* Returns embedded Setup idle animation frame metadata (0..NAGI_IDLE_FRAMES-1), or NULL if out of range. */
const struct nagi_pose_art *stage_ui_idle_art_get(unsigned frame);

/* Returns embedded 192x432 full-body pan strip metadata. */
const struct nagi_pose_art *stage_ui_fullbody_art_get(void);

/* Returns embedded 192x432 Holiday full-body pan strip metadata. */
const struct nagi_pose_art *stage_ui_holiday_fullbody_art_get(void);

/* Pure idle animation frame selector (0..3) over the 2300 ms blink/breeze cycle. */
unsigned stage_ui_idle_frame(unsigned elapsed_ms);

/* Decodes PackBits-style RLE into dst (exact dst_bytes). Returns 1 on success, 0 on malformed input. */
int stage_ui_rle_decode(const unsigned char *src, size_t src_bytes, unsigned char *dst, size_t dst_bytes);

/* Cubic ease-out bottom-to-top camera pan offset (max_y at t=0 down to 0 at >=82% of total_ms). */
unsigned stage_ui_pan_y(unsigned elapsed_ms, unsigned total_ms, unsigned max_y);

/* Pure reactive portrait selector based on screen, focus, security/UMA state, and active modal. */
enum nagi_pose stage_ui_select_pose(const struct stage_ui_state *st);

/* Initializes UI state for the loading screen (hw may be NULL for generic UEFI). */
void stage_ui_state_init(struct stage_ui_state *st, const struct stage_cfg *saved,
			 const struct stage_cfg *effective, const struct stage_ui_hw_info *hw,
			 unsigned timeout_ms);

/* Processes one keystroke through the loading/setup state machine.
 * Inside Setup (including all modals), F10 (ScanCode == 0x14) is always ignored (NO-OP). */
enum stage_ui_action stage_ui_handle_key(struct stage_ui_state *st, UINT16 scan_code, CHAR16 unicode_char);

/* Computes integer scale factor (1..3) for screen_w x screen_h, or 0 if screen is too small. */
unsigned stage_ui_compute_scale(unsigned screen_w, unsigned screen_h);

/* Formats the Memory Split (RAM/VRAM) Setup row value (active split or exact N/A reason). */
void stage_ui_mem_split_label(const struct stage_ui_state *st, char *out, size_t cap);

/* Returns the contextual right-panel help text for the current Setup focus or modal. */
const char *stage_ui_setup_help_text(const struct stage_ui_state *st);

/* Renders the current UI state into a 760x528 EFI_GRAPHICS_OUTPUT_BLT_PIXEL canvas. */
void stage_ui_render_canvas(const struct stage_ui_state *st, EFI_GRAPHICS_OUTPUT_BLT_PIXEL *canvas);

/* Presents a 760x528 canvas centered onto gop using Blt (never SetMode). */
EFI_STATUS stage_ui_present(EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, const EFI_GRAPHICS_OUTPUT_BLT_PIXEL *canvas,
			    EFI_GRAPHICS_OUTPUT_BLT_PIXEL *strip, unsigned strip_logical_rows, int clear_bg);

/* Presents only the logical sub-rectangle (rx, ry, rw, rh) of canvas onto gop using Blt. */
EFI_STATUS stage_ui_present_rect(EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, const EFI_GRAPHICS_OUTPUT_BLT_PIXEL *canvas,
				 EFI_GRAPHICS_OUTPUT_BLT_PIXEL *strip, unsigned strip_logical_rows,
				 unsigned rx, unsigned ry, unsigned rw, unsigned rh);

/* Runs the complete loading screen + optional interactive Setup session.
 * Updates *persisted_cfg if the user confirms Save & Boot. Populates *result if non-NULL.
 * Returns 1 if configuration was saved, 0 otherwise. */
int stage_ui_run_session(const struct stage_ui_io *io, struct stage_cfg *persisted_cfg,
			 const struct stage_cfg *effective_cfg, int ui_enabled, int splash_enabled,
			 unsigned timeout_ms, struct stage_ui_state *final_state,
			 struct stage_ui_result *result);

/* Clears the GOP framebuffer to black and resets ConOut before verbose text logs resume. */
void stage_ui_clear_console(EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *con_out);

/* UEFI entry point called by main.c before modules execute. Returns 1 if stage->cfg was saved. */
int stage_ui_run(struct stage *stage);

#endif
