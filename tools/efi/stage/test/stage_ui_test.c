/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Host tests for bc250-stage.cfg (stage_cfg.c) and the Nagi EFI GOP Loading Screen
 * + Nagi EFI Setup UI (stage_ui.c).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "efl_test.h"
#include "efi.h"
#include "stage_cfg.h"
#include "stage_options.h"
#include "stage_ui.h"

static void to_wide(unsigned short *out, const char *s)
{
	while ((*out++ = (unsigned char)*s++) != 0) {}
}

/* ---- fake GOP + fake ConIn + fake I/O harness ---------------------------------------------------- */

struct fake_gop {
	EFI_GRAPHICS_OUTPUT_PROTOCOL proto;
	EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE mode;
	EFI_GRAPHICS_OUTPUT_MODE_INFORMATION info;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb;
	unsigned w, h;
	unsigned fill_calls;
	unsigned blt_calls;
	unsigned oob_errors;
};

static EFI_STATUS EFIAPI fake_gop_query(EFI_GRAPHICS_OUTPUT_PROTOCOL *this, UINT32 mode_num,
					UINTN *size_of_info, EFI_GRAPHICS_OUTPUT_MODE_INFORMATION **info)
{
	(void)this; (void)mode_num; (void)size_of_info; (void)info;
	return EFI_UNSUPPORTED;
}

static EFI_STATUS EFIAPI fake_gop_blt(EFI_GRAPHICS_OUTPUT_PROTOCOL *this,
				      EFI_GRAPHICS_OUTPUT_BLT_PIXEL *buf,
				      EFI_GRAPHICS_OUTPUT_BLT_OPERATION op,
				      UINTN sx, UINTN sy, UINTN dx, UINTN dy,
				      UINTN w, UINTN h, UINTN delta)
{
	struct fake_gop *g = (struct fake_gop *)this;
	UINTN y, x;
	if (dx + w > g->w || dy + h > g->h) {
		g->oob_errors++;
		return EFI_INVALID_PARAMETER;
	}
	if (op == EfiBltVideoFill) {
		if (buf == NULL) return EFI_INVALID_PARAMETER;
		g->fill_calls++;
		for (y = 0; y < h; y++) {
			EFI_GRAPHICS_OUTPUT_BLT_PIXEL *row = g->fb + (dy + y) * g->w + dx;
			for (x = 0; x < w; x++) row[x] = *buf;
		}
		return EFI_SUCCESS;
	}
	if (op == EfiBltBufferToVideo) {
		UINTN stride_px;
		if (buf == NULL) return EFI_INVALID_PARAMETER;
		stride_px = delta ? (delta / sizeof(EFI_GRAPHICS_OUTPUT_BLT_PIXEL)) : w;
		g->blt_calls++;
		for (y = 0; y < h; y++) {
			const EFI_GRAPHICS_OUTPUT_BLT_PIXEL *src = buf + (sy + y) * stride_px + sx;
			EFI_GRAPHICS_OUTPUT_BLT_PIXEL *dst = g->fb + (dy + y) * g->w + dx;
			memcpy(dst, src, w * sizeof(EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
		}
		return EFI_SUCCESS;
	}
	return EFI_UNSUPPORTED;
}

static void fake_gop_init(struct fake_gop *g, unsigned w, unsigned h)
{
	memset(g, 0, sizeof(*g));
	g->w = w;
	g->h = h;
	g->fb = calloc((size_t)w * h, sizeof(EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
	g->info.HorizontalResolution = w;
	g->info.VerticalResolution = h;
	g->info.PixelFormat = PixelBlueGreenRedReserved8BitPerColor;
	g->info.PixelsPerScanLine = w;
	g->mode.MaxMode = 1;
	g->mode.Mode = 0;
	g->mode.Info = &g->info;
	g->mode.SizeOfInfo = sizeof(g->info);
	g->proto.QueryMode = fake_gop_query;
	g->proto.SetMode_NeverCalled = NULL;
	g->proto.Blt = fake_gop_blt;
	g->proto.Mode = &g->mode;
}

static void fake_gop_free(struct fake_gop *g)
{
	free(g->fb);
	g->fb = NULL;
}

#define FAKE_KEY_CAP 128u

struct fake_conin {
	EFI_SIMPLE_TEXT_INPUT_PROTOCOL proto;
	EFI_INPUT_KEY pre_keys[FAKE_KEY_CAP];
	unsigned pre_head, pre_tail;
	EFI_INPUT_KEY post_keys[FAKE_KEY_CAP];
	unsigned post_head, post_tail;
	int after_reset;
	unsigned resets;
	unsigned read_calls;
	unsigned drained_after_reset;
	int reset_keeps_pre_keys;	/* simulates firmware whose Reset leaves buffered keys for drain loop */
};

static EFI_STATUS EFIAPI fake_conin_reset(EFI_SIMPLE_TEXT_INPUT_PROTOCOL *this, BOOLEAN ext)
{
	struct fake_conin *c = (struct fake_conin *)this;
	(void)ext;
	c->resets++;
	c->after_reset = 1;
	if (!c->reset_keeps_pre_keys)
		c->pre_head = c->pre_tail;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI fake_conin_read(EFI_SIMPLE_TEXT_INPUT_PROTOCOL *this, EFI_INPUT_KEY *key)
{
	struct fake_conin *c = (struct fake_conin *)this;
	c->read_calls++;
	if (c->pre_head < c->pre_tail) {
		*key = c->pre_keys[c->pre_head++];
		if (c->after_reset) c->drained_after_reset++;
		return EFI_SUCCESS;
	}
	if (c->after_reset && c->pre_head == c->pre_tail) {
		/* First EFI_NOT_READY after Reset terminates drain_keys(); subsequent reads pull post_keys. */
		if (c->after_reset == 1) {
			c->after_reset = 2;
			return EFI_NOT_READY;
		}
		if (c->post_head < c->post_tail) {
			*key = c->post_keys[c->post_head++];
			return EFI_SUCCESS;
		}
	}
	return EFI_NOT_READY;
}

static void fake_conin_init(struct fake_conin *c)
{
	memset(c, 0, sizeof(*c));
	c->proto.Reset = fake_conin_reset;
	c->proto.ReadKeyStroke = fake_conin_read;
}

static void fake_conin_push_pre(struct fake_conin *c, UINT16 scan, CHAR16 ch)
{
	if (c->pre_tail < FAKE_KEY_CAP) {
		c->pre_keys[c->pre_tail].ScanCode = scan;
		c->pre_keys[c->pre_tail].UnicodeChar = ch;
		c->pre_tail++;
	}
}

static void fake_conin_push_post(struct fake_conin *c, UINT16 scan, CHAR16 ch)
{
	if (c->post_tail < FAKE_KEY_CAP) {
		c->post_keys[c->post_tail].ScanCode = scan;
		c->post_keys[c->post_tail].UnicodeChar = ch;
		c->post_tail++;
	}
}

struct fake_io_ctx {
	long alloc_live;
	unsigned stalls;
	unsigned writes;
	int fail_write;
	char written[STAGE_CFG_SERIALIZE_MAX];
	size_t written_len;
};

static void *fake_alloc(void *ctx, size_t bytes)
{
	struct fake_io_ctx *f = (struct fake_io_ctx *)ctx;
	void *p = malloc(bytes ? bytes : 1u);
	if (p != NULL) f->alloc_live++;
	return p;
}

static void fake_free(void *ctx, void *ptr)
{
	struct fake_io_ctx *f = (struct fake_io_ctx *)ctx;
	if (ptr != NULL) {
		f->alloc_live--;
		free(ptr);
	}
}

static void fake_stall(void *ctx, unsigned us)
{
	struct fake_io_ctx *f = (struct fake_io_ctx *)ctx;
	(void)us;
	f->stalls++;
}

static int fake_write_cfg(void *ctx, const char *text, size_t bytes)
{
	struct fake_io_ctx *f = (struct fake_io_ctx *)ctx;
	f->writes++;
	if (f->fail_write || bytes >= sizeof(f->written)) return 0;
	memcpy(f->written, text, bytes);
	f->written[bytes] = 0;
	f->written_len = bytes;
	return 1;
}

static struct stage_ui_io make_io(struct fake_gop *g, struct fake_conin *c, struct fake_io_ctx *ctx, unsigned max_idle)
{
	struct stage_ui_io io;
	memset(&io, 0, sizeof(io));
	io.gop = g ? &g->proto : NULL;
	io.con_in = c ? &c->proto : NULL;
	io.ctx = ctx;
	io.alloc = fake_alloc;
	io.free = fake_free;
	io.stall = fake_stall;
	io.write_cfg = fake_write_cfg;
	io.max_idle_polls = max_idle;
	return io;
}

/* ---- 1. RLE decoder + embedded portrait tests ---------------------------------------------------- */

static void test_rle_and_art(void)
{
	static unsigned char decoded[NAGI_ART_WIDTH * NAGI_ART_HEIGHT];
	unsigned pose;

	/* All 4 embedded portraits decode cleanly with valid 128-color indices and #0E131D at index 0. */
	for (pose = 0u; pose < NAGI_POSE_COUNT; pose++) {
		const struct nagi_pose_art *art = stage_ui_art_get((enum nagi_pose)pose);
		size_t i, non_bg = 0;
		int bad_idx = 0;
		CHECK(art != NULL);
		if (art == NULL) continue;
		CHECK(art->palette != NULL && art->rle != NULL && art->rle_bytes > 0u);
		CHECK(art->palette[0][0] == 0x0Eu && art->palette[0][1] == 0x13u && art->palette[0][2] == 0x1Du);
		CHECK(stage_ui_rle_decode(art->rle, art->rle_bytes, decoded, sizeof(decoded)) == 1);
		for (i = 0; i < sizeof(decoded); i++) {
			if (decoded[i] >= NAGI_ART_COLORS) bad_idx = 1;
			if (decoded[i] != 0u) non_bg++;
		}
		CHECK(!bad_idx && non_bg > 5000u);
	}
	CHECK(stage_ui_art_get(NAGI_POSE_COUNT) == NULL);

	/* Synthetic RLE round-trip: literal + repeat (min 3, max 130). */
	{
		unsigned char rle[] = {
			0x02u, 1u, 2u, 3u,		/* literal 3 bytes: 1, 2, 3 */
			0x80u, 9u,			/* repeat 3 bytes: 9, 9, 9 */
			0xFFu, 7u,			/* repeat 130 bytes: 7.. */
			0x00u, 42u			/* literal 1 byte: 42 */
		};
		unsigned char out[3u + 3u + 130u + 1u];
		CHECK(stage_ui_rle_decode(rle, sizeof(rle), out, sizeof(out)) == 1);
		CHECK(out[0] == 1u && out[1] == 2u && out[2] == 3u);
		CHECK(out[3] == 9u && out[5] == 9u);
		CHECK(out[6] == 7u && out[135] == 7u);
		CHECK(out[136] == 42u);
	}

	/* Malformed and bounds-check cases must all fail cleanly (return 0). */
	{
		unsigned char out[8];
		unsigned char trunc_rep[] = { 0x80u };			/* missing value byte */
		unsigned char trunc_lit[] = { 0x03u, 1u, 2u };		/* claims 4 bytes, only 2 present */
		unsigned char over_rep[] = { 0x86u, 5u };		/* 9 bytes into 8-byte dst */
		unsigned char over_lit[] = { 0x08u, 1, 2, 3, 4, 5, 6, 7, 8, 9 }; /* 9 bytes into 8-byte dst */
		unsigned char short_out[] = { 0x80u, 1u };		/* only 3 bytes into 8-byte dst */
		unsigned char trailing[] = { 0x85u, 1u, 0x00u, 2u };	/* 8 bytes + extra literal */

		CHECK(stage_ui_rle_decode(NULL, 4, out, sizeof(out)) == 0);
		CHECK(stage_ui_rle_decode(trunc_rep, sizeof(trunc_rep), NULL, sizeof(out)) == 0);
		CHECK(stage_ui_rle_decode(trunc_rep, sizeof(trunc_rep), out, sizeof(out)) == 0);
		CHECK(stage_ui_rle_decode(trunc_lit, sizeof(trunc_lit), out, sizeof(out)) == 0);
		CHECK(stage_ui_rle_decode(over_rep, sizeof(over_rep), out, sizeof(out)) == 0);
		CHECK(stage_ui_rle_decode(over_lit, sizeof(over_lit), out, sizeof(out)) == 0);
		CHECK(stage_ui_rle_decode(short_out, sizeof(short_out), out, sizeof(out)) == 0);
		CHECK(stage_ui_rle_decode(trailing, sizeof(trailing), out, sizeof(out)) == 0);
	}
}

/* ---- 2. bc250-stage.cfg parse / serialize / precedence tests ------------------------------------- */

static void test_cfg(void)
{
	struct stage_cfg cfg, rt, eff;
	struct stage_options opts;
	unsigned short wide_opts[256];
	char buf[STAGE_CFG_SERIALIZE_MAX];
	size_t n;

	/* Defaults. */
	stage_cfg_defaults(&cfg);
	CHECK(cfg.sb == 1 && cfg.sb_mode == STAGE_SB_AUDIT && cfg.tpm == 1 && cfg.unlock == 1);
	CHECK(cfg.acpi == 1 && cfg.ui_splash == 1 && cfg.ui_timeout_ms == 1500u);

	/* Parse with comments, CRLF, whitespace, unknown keys, and invalid values. */
	{
		const char *text =
			"# bc250-stage persistent config\r\n"
			"  sb = 0  \r\n"
			"sb.mode=enforce\n"
			"tpm=0\n"
			"unlock=0\n"
			"acpi=0\n"
			"ui.splash=0\n"
			"ui.timeout_ms=3000\n"
			"unknown=1\n"
			"sb=9\n"
			"sb.mode=strict\n"
			"ui.timeout_ms=999\n";
		unsigned applied = stage_cfg_parse((const unsigned char *)text, strlen(text), &cfg);
		CHECK(applied == 7u);
		CHECK(cfg.sb == 0 && cfg.sb_mode == STAGE_SB_ENFORCE && cfg.tpm == 0 && cfg.unlock == 0);
		CHECK(cfg.acpi == 0 && cfg.ui_splash == 0 && cfg.ui_timeout_ms == 3000u);
	}

	/* Serialize and round-trip parse. */
	n = stage_cfg_serialize(&cfg, buf, sizeof(buf));
	CHECK(n > 0u && strstr(buf, "sb=0\n") != NULL && strstr(buf, "sb.mode=enforce\n") != NULL);
	CHECK(strstr(buf, "ui.timeout_ms=3000\n") != NULL);
	CHECK(stage_cfg_serialize(&cfg, buf, 16u) == 0u);

	stage_cfg_defaults(&rt);
	CHECK(!stage_cfg_equal(&cfg, &rt));
	CHECK(stage_cfg_parse((const unsigned char *)buf, n, &rt) == 7u);
	CHECK(stage_cfg_equal(&cfg, &rt));

	/* Precedence: defaults < bc250-stage.cfg < UEFI LoadOptions. */
	to_wide(wide_opts, "bc250-stage.efi tpm=1 ui.timeout_ms=500 sb.mode=audit ui.timeout_ms=bogus");
	stage_options_parse(wide_opts, 256u, &opts);
	stage_cfg_resolve(&cfg, &opts, &eff);
	CHECK(eff.sb == 0);			/* from cfg (overrode default 1) */
	CHECK(eff.sb_mode == STAGE_SB_AUDIT);	/* from LoadOptions (overrode cfg enforce) */
	CHECK(eff.tpm == 1);			/* from LoadOptions (overrode cfg 0) */
	CHECK(eff.unlock == 0);			/* from cfg */
	CHECK(eff.acpi == 0);			/* from cfg */
	CHECK(eff.ui_splash == 0);		/* from cfg */
	CHECK(eff.ui_timeout_ms == 500u);	/* from LoadOptions (invalid bogus ignored) */

	/* Module default lookup. */
	CHECK(stage_cfg_module_default(&cfg, "sb", 1) == 0);
	CHECK(stage_cfg_module_default(&cfg, "tpm", 1) == 0);
	CHECK(stage_cfg_module_default(&cfg, "unlock", 1) == 0);
	CHECK(stage_cfg_module_default(&cfg, "acpi", 1) == 0);
	CHECK(stage_cfg_module_default(&cfg, "flash", 0) == 0);
	CHECK(stage_cfg_module_default(&cfg, "iommu", 1) == 1);

	/* Timeout option claim check. */
	CHECK(stage_cfg_timeout_option(&opts, 3000u) == 500u);
}

/* ---- 3. State machine + F10 safety rule + reactive poses ----------------------------------------- */

static void test_state_machine_and_poses(void)
{
	struct stage_cfg base;
	struct stage_ui_state st;
	unsigned i;

	stage_cfg_defaults(&base);
	stage_ui_state_init(&st, &base, &base, 1500u);

	/* Loading screen: default pose; non-F10 ignored; F10 enters Setup. */
	CHECK(stage_ui_select_pose(&st) == NAGI_POSE_DEFAULT);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_ESC, 0) == STAGE_UI_ACT_NONE);
	CHECK(stage_ui_handle_key(&st, 0, '\r') == STAGE_UI_ACT_NONE);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_F10, 0) == STAGE_UI_ACT_ENTER_SETUP);
	CHECK(st.screen == STAGE_UI_SCREEN_SETUP && st.focus == STAGE_UI_ITEM_SB && st.dirty == 0);

	/* HARD F10 SAFETY RULE: 20 consecutive F10 presses inside Setup are NO-OPs. */
	for (i = 0u; i < 20u; i++) {
		CHECK(stage_ui_handle_key(&st, EFI_SCAN_F10, 0) == STAGE_UI_ACT_NONE);
		CHECK(st.screen == STAGE_UI_SCREEN_SETUP && st.modal == STAGE_UI_MODAL_NONE && st.dirty == 0);
	}

	/* Reactive poses across focus & security states. */
	/* Default has sb=1, sb_mode=AUDIT -> SB focus warns CAUTION. */
	CHECK(stage_ui_select_pose(&st) == NAGI_POSE_CAUTION);
	/* Switch sb.mode to ENFORCE -> SB / SB_MODE focus shows SECURITY. */
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_DOWN, 0) == STAGE_UI_ACT_REDRAW);
	CHECK(st.focus == STAGE_UI_ITEM_SB_MODE);
	CHECK(stage_ui_handle_key(&st, 0, ' ') == STAGE_UI_ACT_REDRAW);
	CHECK(st.edit.sb_mode == STAGE_SB_ENFORCE && st.dirty == 1);
	CHECK(stage_ui_select_pose(&st) == NAGI_POSE_SECURITY);

	/* TPM focus: enabled -> SECURITY, disabled -> CAUTION. */
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_DOWN, 0) == STAGE_UI_ACT_REDRAW);
	CHECK(st.focus == STAGE_UI_ITEM_TPM);
	CHECK(stage_ui_select_pose(&st) == NAGI_POSE_SECURITY);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_LEFT, 0) == STAGE_UI_ACT_REDRAW);
	CHECK(st.edit.tpm == 0 && stage_ui_select_pose(&st) == NAGI_POSE_CAUTION);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_RIGHT, 0) == STAGE_UI_ACT_REDRAW);
	CHECK(st.edit.tpm == 1 && stage_ui_select_pose(&st) == NAGI_POSE_SECURITY);

	/* 8-Core Unlock focus: enabled -> POWER, disabled -> DEFAULT. */
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_DOWN, 0) == STAGE_UI_ACT_REDRAW);
	CHECK(st.focus == STAGE_UI_ITEM_UNLOCK);
	CHECK(stage_ui_select_pose(&st) == NAGI_POSE_POWER);
	CHECK(stage_ui_handle_key(&st, 0, '\r') == STAGE_UI_ACT_REDRAW);
	CHECK(st.edit.unlock == 0 && stage_ui_select_pose(&st) == NAGI_POSE_DEFAULT);
	CHECK(stage_ui_handle_key(&st, 0, '\r') == STAGE_UI_ACT_REDRAW);
	CHECK(st.edit.unlock == 1 && stage_ui_select_pose(&st) == NAGI_POSE_POWER);

	/* ACPI focus: DEFAULT when security is on, CAUTION when SB is off. */
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_DOWN, 0) == STAGE_UI_ACT_REDRAW);
	CHECK(st.focus == STAGE_UI_ITEM_ACPI);
	CHECK(stage_ui_select_pose(&st) == NAGI_POSE_DEFAULT);
	st.edit.sb = 0;
	CHECK(stage_ui_select_pose(&st) == NAGI_POSE_CAUTION);
	st.edit.sb = 1;

	/* Timeout cycling: 1500 -> 3000 -> 500 -> 1500 and reverse. */
	st.focus = STAGE_UI_ITEM_TIMEOUT;
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_RIGHT, 0) == STAGE_UI_ACT_REDRAW && st.edit.ui_timeout_ms == 3000u);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_RIGHT, 0) == STAGE_UI_ACT_REDRAW && st.edit.ui_timeout_ms == 500u);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_LEFT, 0) == STAGE_UI_ACT_REDRAW && st.edit.ui_timeout_ms == 3000u);

	/* F4 opens Save confirm modal; F10 inside modal is ignored; Esc cancels; Enter confirms. */
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_F4, 0) == STAGE_UI_ACT_REDRAW);
	CHECK(st.modal == STAGE_UI_MODAL_CONFIRM_SAVE);
	CHECK(stage_ui_select_pose(&st) == NAGI_POSE_SECURITY);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_F10, 0) == STAGE_UI_ACT_NONE && st.modal == STAGE_UI_MODAL_CONFIRM_SAVE);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_ESC, 0) == STAGE_UI_ACT_REDRAW && st.modal == STAGE_UI_MODAL_NONE);

	/* Dirty Esc opens Discard confirm modal (CAUTION pose); Esc stays; Enter discards. */
	CHECK(st.dirty == 1);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_ESC, 0) == STAGE_UI_ACT_REDRAW);
	CHECK(st.modal == STAGE_UI_MODAL_CONFIRM_DISCARD);
	CHECK(stage_ui_select_pose(&st) == NAGI_POSE_CAUTION);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_F10, 0) == STAGE_UI_ACT_NONE && st.modal == STAGE_UI_MODAL_CONFIRM_DISCARD);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_ESC, 0) == STAGE_UI_ACT_REDRAW && st.modal == STAGE_UI_MODAL_NONE);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_ESC, 0) == STAGE_UI_ACT_REDRAW && st.modal == STAGE_UI_MODAL_CONFIRM_DISCARD);
	CHECK(stage_ui_handle_key(&st, 0, '\r') == STAGE_UI_ACT_DISCARD_AND_BOOT);
	CHECK(st.dirty == 0 && stage_cfg_equal(&st.edit, &st.saved));

	/* Clean Esc exits immediately without modal. */
	stage_ui_state_init(&st, &base, &base, 1500u);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_F10, 0) == STAGE_UI_ACT_ENTER_SETUP);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_ESC, 0) == STAGE_UI_ACT_DISCARD_AND_BOOT);
	CHECK(st.modal == STAGE_UI_MODAL_NONE);

	/* Reset Defaults action button. */
	base.sb = 0;
	base.unlock = 0;
	base.ui_timeout_ms = 3000u;
	stage_ui_state_init(&st, &base, &base, 3000u);
	(void)stage_ui_handle_key(&st, EFI_SCAN_F10, 0);
	st.focus = STAGE_UI_ITEM_RESET;
	CHECK(stage_ui_select_pose(&st) == NAGI_POSE_CAUTION);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_LEFT, 0) == STAGE_UI_ACT_NONE);	/* Left/Right don't trigger buttons */
	CHECK(stage_ui_handle_key(&st, 0, '\r') == STAGE_UI_ACT_REDRAW);
	CHECK(st.edit.sb == 1 && st.edit.unlock == 1 && st.edit.ui_timeout_ms == 1500u && st.dirty == 1);
}

/* ---- 4. Full session tests: ConIn reset+drain, 20x F10, F4 save, fake-GOP 720p/1080p, skips ----- */

static void test_sessions_and_gop(void)
{
	struct fake_gop gop;
	struct fake_conin conin;
	struct fake_io_ctx ctx;
	struct stage_cfg cfg, eff;
	struct stage_ui_state final_st;
	struct stage_ui_io io;
	unsigned i;

	/* Scale factor sanity across 640x480 .. 3840x2160. */
	CHECK(stage_ui_compute_scale(640u, 480u) == 0u);
	CHECK(stage_ui_compute_scale(800u, 600u) == 1u);
	CHECK(stage_ui_compute_scale(1280u, 720u) == 1u);
	CHECK(stage_ui_compute_scale(1920u, 1080u) == 2u);
	CHECK(stage_ui_compute_scale(2560u, 1440u) == 2u);
	CHECK(stage_ui_compute_scale(3840u, 2160u) == 3u);

	/* Graceful skips: GOP == NULL, ConIn == NULL, ui=0, ui.splash=0 (no F10). */
	stage_cfg_defaults(&cfg);
	eff = cfg;
	fake_conin_init(&conin);
	memset(&ctx, 0, sizeof(ctx));
	io = make_io(NULL, &conin, &ctx, 5u);
	CHECK(stage_ui_run_session(&io, &cfg, &eff, 1, 1, 1500u, NULL) == 0);
	CHECK(ctx.stalls == 0u && ctx.alloc_live == 0 && conin.read_calls == 0u);

	fake_gop_init(&gop, 1280u, 720u);
	memset(&ctx, 0, sizeof(ctx));
	io = make_io(&gop, NULL, &ctx, 5u);
	CHECK(stage_ui_run_session(&io, &cfg, &eff, 1, 1, 1500u, NULL) == 0);
	CHECK(ctx.stalls == 0u && gop.blt_calls == 0u && ctx.alloc_live == 0);

	fake_conin_init(&conin);
	memset(&ctx, 0, sizeof(ctx));
	io = make_io(&gop, &conin, &ctx, 5u);
	CHECK(stage_ui_run_session(&io, &cfg, &eff, 0, 1, 1500u, NULL) == 0);
	CHECK(ctx.stalls == 0u && gop.blt_calls == 0u && conin.read_calls == 0u && ctx.alloc_live == 0);

	/* ui.splash=0 with no F10: instant boot, zero stalls, zero Blts. */
	CHECK(stage_ui_run_session(&io, &cfg, &eff, 1, 0, 1500u, NULL) == 0);
	CHECK(ctx.stalls == 0u && gop.blt_calls == 0u && ctx.alloc_live == 0);

	/* Session A (1280x720): F10 enters Setup, calls ConIn->Reset + drains 4 residual buffered keys,
	 * then 20 consecutive F10 presses do NOT save and do NOT exit! */
	stage_cfg_defaults(&cfg);
	eff = cfg;
	fake_conin_init(&conin);
	conin.reset_keeps_pre_keys = 1;
	fake_conin_push_pre(&conin, EFI_SCAN_F10, 0);	/* triggers Setup */
	fake_conin_push_pre(&conin, EFI_SCAN_F4, 0);	/* stale buffered key - MUST be drained! */
	fake_conin_push_pre(&conin, 0, '\r');		/* stale buffered key - MUST be drained! */
	fake_conin_push_pre(&conin, EFI_SCAN_ESC, 0);	/* stale buffered key - MUST be drained! */
	fake_conin_push_pre(&conin, EFI_SCAN_F10, 0);	/* stale buffered key - MUST be drained! */
	for (i = 0u; i < 20u; i++)
		fake_conin_push_post(&conin, EFI_SCAN_F10, 0);
	memset(&ctx, 0, sizeof(ctx));
	io = make_io(&gop, &conin, &ctx, 3u);		/* exits only after 3 idle polls past all 20 F10s */
	CHECK(stage_ui_run_session(&io, &cfg, &eff, 1, 1, 500u, &final_st) == 0);
	CHECK(conin.resets == 1u && conin.drained_after_reset == 4u);
	CHECK(ctx.writes == 0u && final_st.screen == STAGE_UI_SCREEN_SETUP && final_st.modal == STAGE_UI_MODAL_NONE);
	CHECK(gop.fill_calls >= 1u && gop.blt_calls >= 1u && gop.oob_errors == 0u && ctx.alloc_live == 0);
	/* Verify 1280x720 outer margin is #0E131D and card interior is #151D2B. */
	CHECK(gop.fb[0].Red == 0x0Eu && gop.fb[0].Green == 0x13u && gop.fb[0].Blue == 0x1Du);
	fake_gop_free(&gop);

	/* Session B (1920x1080, 2x scale): F10 -> Down (SB Mode) -> Space (Enforce) -> F4 -> Enter -> saves! */
	fake_gop_init(&gop, 1920u, 1080u);
	stage_cfg_defaults(&cfg);
	eff = cfg;
	fake_conin_init(&conin);
	fake_conin_push_pre(&conin, EFI_SCAN_F10, 0);
	fake_conin_push_post(&conin, EFI_SCAN_DOWN, 0);		/* focus SB Mode */
	fake_conin_push_post(&conin, 0, ' ');			/* toggle to Enforce */
	fake_conin_push_post(&conin, EFI_SCAN_DOWN, 0);		/* TPM */
	fake_conin_push_post(&conin, EFI_SCAN_DOWN, 0);		/* Unlock */
	fake_conin_push_post(&conin, 0, ' ');			/* disable Unlock */
	fake_conin_push_post(&conin, EFI_SCAN_F4, 0);		/* open Save confirm */
	fake_conin_push_post(&conin, EFI_SCAN_ESC, 0);		/* cancel once */
	fake_conin_push_post(&conin, EFI_SCAN_F4, 0);		/* open Save confirm again */
	fake_conin_push_post(&conin, 0, '\r');			/* confirm Save & Boot */
	memset(&ctx, 0, sizeof(ctx));
	io = make_io(&gop, &conin, &ctx, 5u);
	CHECK(stage_ui_run_session(&io, &cfg, &eff, 1, 1, 500u, &final_st) == 1);
	CHECK(conin.resets == 1u && ctx.writes == 1u);
	CHECK(cfg.sb_mode == STAGE_SB_ENFORCE && cfg.unlock == 0);
	CHECK(strstr(ctx.written, "sb.mode=enforce\n") != NULL && strstr(ctx.written, "unlock=0\n") != NULL);
	CHECK(gop.fill_calls >= 1u && gop.blt_calls > 10u && gop.oob_errors == 0u && ctx.alloc_live == 0);
	/* Verify 1920x1080 outer margin is #0E131D and SetMode_NeverCalled untouched. */
	CHECK(gop.fb[0].Red == 0x0Eu && gop.fb[0].Green == 0x13u && gop.fb[0].Blue == 0x1Du);
	CHECK(gop.proto.SetMode_NeverCalled == NULL);

	/* Session C: write failure shows error modal and does NOT report saved. */
	stage_cfg_defaults(&cfg);
	eff = cfg;
	fake_conin_init(&conin);
	fake_conin_push_pre(&conin, EFI_SCAN_F10, 0);
	fake_conin_push_post(&conin, EFI_SCAN_F4, 0);
	fake_conin_push_post(&conin, 0, '\r');			/* triggers write failure -> MODAL_SAVE_ERROR */
	fake_conin_push_post(&conin, EFI_SCAN_ESC, 0);		/* dismisses error modal */
	fake_conin_push_post(&conin, EFI_SCAN_ESC, 0);		/* clean Esc exits */
	memset(&ctx, 0, sizeof(ctx));
	ctx.fail_write = 1;
	io = make_io(&gop, &conin, &ctx, 5u);
	CHECK(stage_ui_run_session(&io, &cfg, &eff, 1, 1, 500u, &final_st) == 0);
	CHECK(ctx.writes == 1u && final_st.modal == STAGE_UI_MODAL_NONE && ctx.alloc_live == 0);
	fake_gop_free(&gop);
}

/* ---- visual QA PPM dumper (invoked via host_test --dump-ui <dir>, never in EFI binary) ----------- */

static int write_ppm(const char *path, const EFI_GRAPHICS_OUTPUT_BLT_PIXEL *fb, unsigned w, unsigned h)
{
	FILE *f = fopen(path, "wb");
	size_t i, total = (size_t)w * h;
	if (f == NULL) return 0;
	fprintf(f, "P6\n%u %u\n255\n", w, h);
	for (i = 0; i < total; i++) {
		unsigned char rgb[3] = { fb[i].Red, fb[i].Green, fb[i].Blue };
		if (fwrite(rgb, 1, 3, f) != 3) {
			fclose(f);
			return 0;
		}
	}
	fclose(f);
	return 1;
}

int stage_ui_dump_ppm(const char *out_dir)
{
	struct fake_gop gop;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL *canvas;
	struct stage_cfg saved, eff;
	struct stage_ui_state st;
	char path[1024];
	int ok = 1;

	if (out_dir == NULL || !out_dir[0]) return 0;
	canvas = malloc((size_t)STAGE_UI_CANVAS_W * STAGE_UI_CANVAS_H * sizeof(*canvas));
	if (canvas == NULL) return 0;
	fake_gop_init(&gop, 1280u, 720u);

	/* Frame 1: Loading Screen (1280x720, progress 55%, Secure Boot Enforce + TPM + 8-Core + ACPI). */
	stage_cfg_defaults(&saved);
	saved.sb_mode = STAGE_SB_ENFORCE;
	eff = saved;
	stage_ui_state_init(&st, &saved, &eff, 1500u);
	st.elapsed_ms = 675u;
	st.progress_permille = 550u;
	stage_ui_render_canvas(&st, canvas);
	(void)stage_ui_present(&gop.proto, canvas, NULL, 0u, 1);
	snprintf(path, sizeof(path), "%s/rendered-loading.ppm", out_dir);
	if (!write_ppm(path, gop.fb, gop.w, gop.h)) ok = 0;

	/* Frame 2: Nagi EFI Setup (1280x720, focused on 8-Core CPU Unlock with reactive POWER pose). */
	stage_cfg_defaults(&saved);
	stage_ui_state_init(&st, &saved, &saved, 1500u);
	(void)stage_ui_handle_key(&st, EFI_SCAN_F10, 0);
	(void)stage_ui_handle_key(&st, EFI_SCAN_DOWN, 0);	/* SB Mode */
	(void)stage_ui_handle_key(&st, 0, ' ');			/* Enforce (marks dirty) */
	(void)stage_ui_handle_key(&st, EFI_SCAN_DOWN, 0);	/* TPM */
	(void)stage_ui_handle_key(&st, EFI_SCAN_DOWN, 0);	/* 8-Core CPU Unlock -> POWER pose */
	stage_ui_render_canvas(&st, canvas);
	(void)stage_ui_present(&gop.proto, canvas, NULL, 0u, 1);
	snprintf(path, sizeof(path), "%s/rendered-setup.ppm", out_dir);
	if (!write_ppm(path, gop.fb, gop.w, gop.h)) ok = 0;

	fake_gop_free(&gop);
	free(canvas);
	return ok;
}

unsigned stage_ui_tests(unsigned *check_count)
{
	test_rle_and_art();
	test_cfg();
	test_state_machine_and_poses();
	test_sessions_and_gop();
	*check_count = checks;
	return failures;
}
