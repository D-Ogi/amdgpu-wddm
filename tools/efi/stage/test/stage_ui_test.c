/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM */
/*
 * Host tests for bc250-stage.cfg (stage_cfg.c), BC-250 ABL extended-CMOS UMA split
 * helper (stage_uma.c), and Nagi EFI GOP Loading Screen + Setup UI v2 (stage_ui.c).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "efl_test.h"
#include "efi.h"
#include "stage_cfg.h"
#include "stage_options.h"
#include "stage_uma.h"
#include "stage_ui.h"

static void to_wide(unsigned short *out, const char *s)
{
	while ((*out++ = (unsigned char)*s++) != 0) {}
}

/* ---- fake BC-250 ABL CMOS + ESP backup harness --------------------------------------------------- */

struct fake_cmos {
	unsigned char mem[256];
	unsigned read_calls;
	unsigned write_calls;
	unsigned bad_index_calls;
	unsigned timing_write_attempts;
	int unstable_once;		/* flips byte 26 on the second read pass to test double-read */
	int fail_read_after;		/* if >0, fail read_cmos after this many reads */
	int fail_write_on;		/* if >0, fail write_cmos on this exact 1-based write call */
	int backup_exists;
	int fail_backup_write;
	int corrupt_backup_readback;
	unsigned backup_writes;
	unsigned char backup[STAGE_UMA_BLOCK_BYTES];
};

static void make_valid_abl_block(unsigned char block[STAGE_UMA_BLOCK_BYTES], const char sig[4], unsigned vram_mib)
{
	unsigned i, sum = 0;
	memset(block, 0, STAGE_UMA_BLOCK_BYTES);
	memcpy(block, sig, 4u);
	/* Realistic non-zero timing bytes in offsets 6..25. */
	for (i = 6u; i < 26u; i++)
		block[i] = (unsigned char)(0x10u + i);
	block[26] = (unsigned char)(vram_mib & 0xFFu);
	block[27] = (unsigned char)((vram_mib >> 8) & 0xFFu);
	for (i = 6u; i < STAGE_UMA_BLOCK_BYTES; i++)
		sum += block[i];
	block[4] = (unsigned char)(sum & 0xFFu);
	block[5] = (unsigned char)((sum >> 8) & 0xFFu);
}

static void fake_cmos_init(struct fake_cmos *fc, const char sig[4], unsigned vram_mib)
{
	unsigned char blk[STAGE_UMA_BLOCK_BYTES];
	memset(fc, 0, sizeof(*fc));
	make_valid_abl_block(blk, sig, vram_mib);
	memcpy(fc->mem + STAGE_UMA_CMOS_FIRST_INDEX, blk, STAGE_UMA_BLOCK_BYTES);
}

static int fake_cmos_read(void *ctx, unsigned char index, unsigned char *val)
{
	struct fake_cmos *fc = (struct fake_cmos *)ctx;
	fc->read_calls++;
	if (index < STAGE_UMA_CMOS_FIRST_INDEX || index > STAGE_UMA_CMOS_LAST_INDEX) {
		fc->bad_index_calls++;
		return 0;
	}
	if (fc->fail_read_after > 0 && (int)fc->read_calls > fc->fail_read_after)
		return 0;
	*val = fc->mem[index];
	if (fc->unstable_once && index == STAGE_UMA_CMOS_FIRST_INDEX + 26u &&
	    fc->read_calls > STAGE_UMA_BLOCK_BYTES) {
		*val ^= 0x10u;
		fc->unstable_once = 0;
	}
	return 1;
}

static int fake_cmos_write(void *ctx, unsigned char index, unsigned char val)
{
	struct fake_cmos *fc = (struct fake_cmos *)ctx;
	unsigned offset;
	fc->write_calls++;
	if (index < STAGE_UMA_CMOS_FIRST_INDEX || index > STAGE_UMA_CMOS_LAST_INDEX) {
		fc->bad_index_calls++;
		return 0;
	}
	offset = (unsigned)(index - STAGE_UMA_CMOS_FIRST_INDEX);
	if (offset >= 6u && offset != 26u && offset != 27u) {
		fc->timing_write_attempts++;
		return 0;
	}
	if (fc->fail_write_on > 0 && (int)fc->write_calls == fc->fail_write_on)
		return 0;
	fc->mem[index] = val;
	return 1;
}

static int fake_backup_read(void *ctx, unsigned char out[STAGE_UMA_BLOCK_BYTES])
{
	struct fake_cmos *fc = (struct fake_cmos *)ctx;
	if (!fc->backup_exists) return 0;
	memcpy(out, fc->backup, STAGE_UMA_BLOCK_BYTES);
	if (fc->corrupt_backup_readback)
		out[10] ^= 0xFFu;
	return 1;
}

static int fake_backup_write(void *ctx, const unsigned char data[STAGE_UMA_BLOCK_BYTES])
{
	struct fake_cmos *fc = (struct fake_cmos *)ctx;
	fc->backup_writes++;
	if (fc->fail_backup_write) return 0;
	memcpy(fc->backup, data, STAGE_UMA_BLOCK_BYTES);
	fc->backup_exists = 1;
	return 1;
}

static struct stage_uma_hw make_uma_hw(struct fake_cmos *fc)
{
	struct stage_uma_hw hw;
	memset(&hw, 0, sizeof(hw));
	hw.ctx = fc;
	hw.read_cmos = fake_cmos_read;
	hw.write_cmos = fake_cmos_write;
	hw.read_backup = fake_backup_read;
	hw.write_backup = fake_backup_write;
	return hw;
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
	int reset_keeps_pre_keys;
	unsigned pre_delay_reads;	/* if >0, return EFI_NOT_READY until read_calls > pre_delay_reads */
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
	if (!c->after_reset && c->pre_delay_reads > 0u && c->read_calls <= c->pre_delay_reads)
		return EFI_NOT_READY;
	if (c->pre_head < c->pre_tail) {
		*key = c->pre_keys[c->pre_head++];
		if (c->after_reset) c->drained_after_reset++;
		return EFI_SUCCESS;
	}
	if (c->after_reset && c->pre_head == c->pre_tail) {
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

static unsigned fake_conout_clear_calls;

static EFI_STATUS EFIAPI fake_conout_clear(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *this)
{
	(void)this;
	fake_conout_clear_calls++;
	return EFI_SUCCESS;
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
	/* Optional wired UMA CMOS backend. */
	struct fake_cmos *cmos;
	struct stage_uma_hw uma_hw;
	struct stage_ui_hw_info hw;
	unsigned apply_calls;
	unsigned restore_calls;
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

static enum stage_uma_op_status fake_apply_vram(void *ctx, unsigned target_vram_mib)
{
	struct fake_io_ctx *f = (struct fake_io_ctx *)ctx;
	f->apply_calls++;
	if (f->cmos == NULL) return STAGE_UMA_OP_REFUSED;
	return stage_uma_set_vram(&f->uma_hw, &f->hw.uma, target_vram_mib);
}

static enum stage_uma_op_status fake_restore_cmos(void *ctx)
{
	struct fake_io_ctx *f = (struct fake_io_ctx *)ctx;
	f->restore_calls++;
	if (f->cmos == NULL) return STAGE_UMA_OP_REFUSED;
	return stage_uma_restore_backup(&f->uma_hw, &f->hw.uma);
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
	if (ctx != NULL && ctx->cmos != NULL) {
		io.apply_vram = fake_apply_vram;
		io.restore_cmos = fake_restore_cmos;
		io.hw = &ctx->hw;
	}
	io.max_idle_polls = max_idle;
	return io;
}

static void setup_bc250_ctx(struct fake_io_ctx *ctx, struct fake_cmos *fc, unsigned bios_id, unsigned cpu_threads)
{
	memset(ctx, 0, sizeof(*ctx));
	ctx->cmos = fc;
	ctx->uma_hw = make_uma_hw(fc);
	ctx->hw.board_is_bc250 = 1;
	ctx->hw.bios_id = bios_id;
	ctx->hw.cpu_threads = cpu_threads;
	stage_uma_probe(&ctx->uma_hw, 1, bios_id, &ctx->hw.uma);
}

/* ---- 1. RLE decoder + embedded portrait tests ---------------------------------------------------- */

static void test_rle_and_art(void)
{
	static unsigned char decoded[NAGI_ART_WIDTH * NAGI_ART_HEIGHT];
	unsigned pose;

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

	{
		unsigned char rle[] = {
			0x02u, 1u, 2u, 3u,
			0x80u, 9u,
			0xFFu, 7u,
			0x00u, 42u
		};
		unsigned char out[3u + 3u + 130u + 1u];
		CHECK(stage_ui_rle_decode(rle, sizeof(rle), out, sizeof(out)) == 1);
		CHECK(out[0] == 1u && out[2] == 3u && out[3] == 9u && out[135] == 7u && out[136] == 42u);
	}

	{
		unsigned char out[8];
		unsigned char trunc_rep[] = { 0x80u };
		unsigned char trunc_lit[] = { 0x03u, 1u, 2u };
		unsigned char over_rep[] = { 0x86u, 5u };
		unsigned char over_lit[] = { 0x08u, 1, 2, 3, 4, 5, 6, 7, 8, 9 };
		unsigned char short_out[] = { 0x80u, 1u };
		unsigned char trailing[] = { 0x85u, 1u, 0x00u, 2u };

		CHECK(stage_ui_rle_decode(NULL, 4, out, sizeof(out)) == 0);
		CHECK(stage_ui_rle_decode(trunc_rep, sizeof(trunc_rep), NULL, sizeof(out)) == 0);
		CHECK(stage_ui_rle_decode(trunc_rep, sizeof(trunc_rep), out, sizeof(out)) == 0);
		CHECK(stage_ui_rle_decode(trunc_lit, sizeof(trunc_lit), out, sizeof(out)) == 0);
		CHECK(stage_ui_rle_decode(over_rep, sizeof(over_rep), out, sizeof(out)) == 0);
		CHECK(stage_ui_rle_decode(over_lit, sizeof(over_lit), out, sizeof(out)) == 0);
		CHECK(stage_ui_rle_decode(short_out, sizeof(short_out), out, sizeof(out)) == 0);
		CHECK(stage_ui_rle_decode(trailing, sizeof(trailing), out, sizeof(out)) == 0);
	}

	/* Full-body 192x432 pan strip RLE round-trip and bounds safety. */
	{
		static unsigned char fb_decoded[NAGI_FULLBODY_WIDTH * NAGI_FULLBODY_HEIGHT];
		const struct nagi_pose_art *fb = stage_ui_fullbody_art_get();
		size_t i, non_bg = 0;
		int bad_idx = 0;
		CHECK(fb != NULL);
		if (fb != NULL) {
			CHECK(fb->palette != NULL && fb->rle != NULL && fb->rle_bytes > 0u);
			CHECK(fb->palette[0][0] == 0x0Eu && fb->palette[0][1] == 0x13u && fb->palette[0][2] == 0x1Du);
			CHECK(stage_ui_rle_decode(fb->rle, fb->rle_bytes, fb_decoded, sizeof(fb_decoded)) == 1);
			CHECK(stage_ui_rle_decode(fb->rle, fb->rle_bytes, fb_decoded, sizeof(fb_decoded) - 1u) == 0);
			CHECK(stage_ui_rle_decode(fb->rle, fb->rle_bytes, fb_decoded, 16u) == 0);
			for (i = 0; i < sizeof(fb_decoded); i++) {
				if (fb_decoded[i] >= NAGI_ART_COLORS) bad_idx = 1;
				if (fb_decoded[i] != 0u) non_bg++;
			}
			CHECK(!bad_idx && non_bg > 15000u);
		}
	}

	/* Holiday full-body 192x432 and all 4 Holiday reactive poses (192x192) RLE round-trip and bounds safety. */
	{
		static unsigned char hfb_decoded[NAGI_FULLBODY_WIDTH * NAGI_FULLBODY_HEIGHT];
		static unsigned char hp_decoded[NAGI_HOLIDAY_POSE_COUNT][NAGI_ART_WIDTH * NAGI_ART_HEIGHT];
		const struct nagi_pose_art *hfb = stage_ui_holiday_fullbody_art_get();
		size_t i, non_bg = 0;
		int bad_idx = 0;
		unsigned hp;
		CHECK(hfb != NULL);
		if (hfb != NULL) {
			CHECK(hfb->palette != NULL && hfb->rle != NULL && hfb->rle_bytes > 0u);
			CHECK(hfb->palette[0][0] == 0x16u && hfb->palette[0][1] == 0x0Du && hfb->palette[0][2] == 0x12u);
			CHECK(stage_ui_rle_decode(hfb->rle, hfb->rle_bytes, hfb_decoded, sizeof(hfb_decoded)) == 1);
			CHECK(stage_ui_rle_decode(hfb->rle, hfb->rle_bytes, hfb_decoded, sizeof(hfb_decoded) - 1u) == 0);
			for (i = 0; i < sizeof(hfb_decoded); i++) {
				if (hfb_decoded[i] >= NAGI_ART_COLORS) bad_idx = 1;
				if (hfb_decoded[i] != 0u) non_bg++;
			}
			CHECK(!bad_idx && non_bg > 15000u);
		}
		for (hp = 0u; hp < NAGI_HOLIDAY_POSE_COUNT; hp++) {
			const struct nagi_pose_art *art = stage_ui_holiday_art_get((enum nagi_holiday_pose)hp);
			non_bg = 0;
			bad_idx = 0;
			CHECK(art != NULL);
			if (art == NULL) continue;
			CHECK(art->palette != NULL && art->rle != NULL && art->rle_bytes > 0u);
			CHECK(art->palette[0][0] == 0x16u && art->palette[0][1] == 0x0Du && art->palette[0][2] == 0x12u);
			CHECK(stage_ui_rle_decode(art->rle, art->rle_bytes, hp_decoded[hp], sizeof(hp_decoded[hp])) == 1);
			CHECK(stage_ui_rle_decode(art->rle, art->rle_bytes, hp_decoded[hp], sizeof(hp_decoded[hp]) - 1u) == 0);
			for (i = 0; i < sizeof(hp_decoded[hp]); i++) {
				if (hp_decoded[hp][i] >= NAGI_ART_COLORS) bad_idx = 1;
				if (hp_decoded[hp][i] != 0u) non_bg++;
			}
			CHECK(!bad_idx && non_bg > 5000u);
		}
		CHECK(stage_ui_holiday_art_get(NAGI_HOLIDAY_POSE_COUNT) == NULL);
		CHECK(memcmp(hp_decoded[NAGI_HOLIDAY_POSE_DEFAULT], hp_decoded[NAGI_HOLIDAY_POSE_SECURITY], sizeof(hp_decoded[0])) != 0);
		CHECK(memcmp(hp_decoded[NAGI_HOLIDAY_POSE_DEFAULT], hp_decoded[NAGI_HOLIDAY_POSE_CAUTION], sizeof(hp_decoded[0])) != 0);
		CHECK(memcmp(hp_decoded[NAGI_HOLIDAY_POSE_DEFAULT], hp_decoded[NAGI_HOLIDAY_POSE_POWER], sizeof(hp_decoded[0])) != 0);
		CHECK(memcmp(hp_decoded[NAGI_HOLIDAY_POSE_SECURITY], hp_decoded[NAGI_HOLIDAY_POSE_POWER], sizeof(hp_decoded[0])) != 0);
	}

	/* 4-frame Setup idle animation: shared 128-color palette (#0E131D index 0), RLE round-trip, distinct frames. */
	{
		static unsigned char idle_decoded[NAGI_IDLE_FRAMES][NAGI_ART_WIDTH * NAGI_ART_HEIGHT];
		const struct nagi_pose_art *f0 = stage_ui_idle_art_get(0u);
		unsigned fi;
		CHECK(f0 != NULL);
		for (fi = 0u; fi < NAGI_IDLE_FRAMES; fi++) {
			const struct nagi_pose_art *art = stage_ui_idle_art_get(fi);
			size_t i, non_bg = 0;
			int bad_idx = 0;
			CHECK(art != NULL);
			if (art == NULL) continue;
			CHECK(art->palette != NULL && f0 != NULL && art->palette == f0->palette);
			CHECK(art->palette[0][0] == 0x0Eu && art->palette[0][1] == 0x13u && art->palette[0][2] == 0x1Du);
			CHECK(art->rle != NULL && art->rle_bytes > 0u);
			CHECK(stage_ui_rle_decode(art->rle, art->rle_bytes, idle_decoded[fi], sizeof(idle_decoded[fi])) == 1);
			CHECK(stage_ui_rle_decode(art->rle, art->rle_bytes, idle_decoded[fi], sizeof(idle_decoded[fi]) - 1u) == 0);
			for (i = 0; i < sizeof(idle_decoded[fi]); i++) {
				if (idle_decoded[fi][i] >= NAGI_ART_COLORS) bad_idx = 1;
				if (idle_decoded[fi][i] != 0u) non_bg++;
			}
			CHECK(!bad_idx && non_bg > 5000u);
		}
		CHECK(stage_ui_idle_art_get(NAGI_IDLE_FRAMES) == NULL);
		CHECK(memcmp(idle_decoded[0], idle_decoded[1], sizeof(idle_decoded[0])) != 0);
		CHECK(memcmp(idle_decoded[0], idle_decoded[2], sizeof(idle_decoded[0])) != 0);
		CHECK(memcmp(idle_decoded[0], idle_decoded[3], sizeof(idle_decoded[0])) != 0);
		CHECK(memcmp(idle_decoded[1], idle_decoded[2], sizeof(idle_decoded[0])) != 0);
	}

	/* stage_ui_idle_frame(): deterministic phase transitions and wrap-around over 2300 ms cycle. */
	{
		CHECK(STAGE_UI_IDLE_CYCLE_MS == 2300u);
		CHECK(stage_ui_idle_frame(0u) == 0u);
		CHECK(stage_ui_idle_frame(750u) == 0u);
		CHECK(stage_ui_idle_frame(1499u) == 0u);
		CHECK(stage_ui_idle_frame(1500u) == 1u);
		CHECK(stage_ui_idle_frame(1649u) == 1u);
		CHECK(stage_ui_idle_frame(1650u) == 2u);
		CHECK(stage_ui_idle_frame(1700u) == 2u);
		CHECK(stage_ui_idle_frame(1949u) == 2u);
		CHECK(stage_ui_idle_frame(1950u) == 3u);
		CHECK(stage_ui_idle_frame(2299u) == 3u);
		CHECK(stage_ui_idle_frame(2300u) == 0u);
		CHECK(stage_ui_idle_frame(2300u + 1500u) == 1u);
		CHECK(stage_ui_idle_frame(2300u + 1650u) == 2u);
		CHECK(stage_ui_idle_frame(2300u * 50u + 1950u) == 3u);
		CHECK(stage_ui_idle_frame(0xFFFFFFFFu) < NAGI_IDLE_FRAMES);
	}

	/* stage_ui_pan_y(): cubic ease-out endpoints, midpoint, monotonicity, and edge cases. */
	{
		const unsigned max_y = NAGI_FULLBODY_HEIGHT - NAGI_ART_HEIGHT;
		unsigned t, prev;
		CHECK(max_y == 240u);
		CHECK(stage_ui_pan_y(0u, 2500u, max_y) == max_y);
		CHECK(stage_ui_pan_y(1025u, 2500u, max_y) == 30u);	/* (1 - 0.5)^3 * 240 = 30 */
		CHECK(stage_ui_pan_y(2050u, 2500u, max_y) == 0u);	/* 82% of 2500 = 2050 */
		CHECK(stage_ui_pan_y(2500u, 2500u, max_y) == 0u);
		CHECK(stage_ui_pan_y(9999u, 2500u, max_y) == 0u);
		CHECK(stage_ui_pan_y(0u, 1500u, max_y) == max_y);
		CHECK(stage_ui_pan_y(1230u, 1500u, max_y) == 0u);
		CHECK(stage_ui_pan_y(0u, 4000u, max_y) == max_y);
		CHECK(stage_ui_pan_y(3280u, 4000u, max_y) == 0u);
		CHECK(stage_ui_pan_y(0u, 0u, max_y) == 0u);
		CHECK(stage_ui_pan_y(500u, 2500u, 0u) == 0u);
		CHECK(stage_ui_pan_y(1000000u, 10000000u, max_y) <= max_y);

		prev = max_y;
		for (t = 0u; t <= 2500u; t++) {
			unsigned y = stage_ui_pan_y(t, 2500u, max_y);
			CHECK(y <= prev);
			prev = y;
		}
		CHECK(prev == 0u);
	}
}

/* ---- 2. bc250-stage.cfg parse / serialize / precedence tests (incl. iommu & log) ----------------- */

static void test_cfg(void)
{
	struct stage_cfg cfg, rt, eff;
	struct stage_options opts;
	unsigned short wide_opts[256];
	char buf[STAGE_CFG_SERIALIZE_MAX];
	size_t n;

	/* Defaults. */
	stage_cfg_defaults(&cfg);
	CHECK(cfg.sb == 1 && cfg.sb_mode == STAGE_SB_AUDIT && cfg.sb_windows == STAGE_SB_WINDOWS_NONE && cfg.tpm == 1 && cfg.unlock == 1);
	CHECK(cfg.acpi == 1 && cfg.iommu == 1 && cfg.log_mode == STAGE_LOG_END);
	CHECK(cfg.ui_splash == 1 && cfg.ui_timeout_ms == 4000u && cfg.ui_holiday == 0 && cfg.ui_mascot == 1);
	CHECK(stage_cfg_normalize_timeout(999u) == 4000u);

	/* Backward compatibility: omitting sb.windows, ui.holiday, and ui.mascot keeps defaults (0, 0, and 1). */
	{
		const char *legacy = "sb=1\nui.splash=1\nui.timeout_ms=2500\n";
		stage_cfg_defaults(&rt);
		CHECK(stage_cfg_parse((const unsigned char *)legacy, strlen(legacy), &rt) == 3u);
		CHECK(rt.sb_windows == STAGE_SB_WINDOWS_NONE && rt.ui_holiday == 0 && rt.ui_mascot == 1);
	}

	/* Parse with comments, CRLF, whitespace, sb.windows, iommu, log, ui.holiday, ui.mascot, unknown keys, and invalid values. */
	{
		const char *text =
			"# bc250-stage persistent config\r\n"
			"  sb = 0  \r\n"
			"sb.mode=enforce\n"
			"sb.windows=1\n"
			"tpm=0\n"
			"unlock=0\n"
			"acpi=0\n"
			"iommu=0\n"
			"log=line\n"
			"ui.splash=0\n"
			"ui.timeout_ms=4000\n"
			"ui.holiday=1\n"
			"ui.mascot=0\n"
			"unknown=1\n"
			"sb=9\n"
			"sb.windows=maybe\n"
			"iommu=maybe\n"
			"log=verbose\n"
			"sb.mode=strict\n"
			"ui.timeout_ms=999\n"
			"ui.holiday=2\n"
			"ui.mascot=yes\n";
		unsigned applied = stage_cfg_parse((const unsigned char *)text, strlen(text), &cfg);
		CHECK(applied == 12u);
		CHECK(cfg.sb == 0 && cfg.sb_mode == STAGE_SB_ENFORCE && cfg.sb_windows == STAGE_SB_WINDOWS_ON && cfg.tpm == 0 && cfg.unlock == 0);
		CHECK(cfg.acpi == 0 && cfg.iommu == 0 && cfg.log_mode == STAGE_LOG_LINE);
		CHECK(cfg.ui_splash == 0 && cfg.ui_timeout_ms == 4000u && cfg.ui_holiday == 1 && cfg.ui_mascot == 0);
	}

	/* Serialize and round-trip parse (sb.windows=1/off/0, ui.holiday=1/0, and ui.mascot=0/1). */
	n = stage_cfg_serialize(&cfg, buf, sizeof(buf));
	CHECK(n > 0u && strstr(buf, "sb=0\n") != NULL && strstr(buf, "sb.mode=enforce\n") != NULL);
	CHECK(strstr(buf, "sb.windows=1\n") != NULL);
	CHECK(strstr(buf, "iommu=0\n") != NULL && strstr(buf, "log=line\n") != NULL);
	CHECK(strstr(buf, "ui.timeout_ms=4000\n") != NULL && strstr(buf, "ui.holiday=1\n") != NULL);
	CHECK(strstr(buf, "ui.mascot=0\n") != NULL);
	CHECK(stage_cfg_serialize(&cfg, buf, 16u) == 0u);

	stage_cfg_defaults(&rt);
	CHECK(!stage_cfg_equal(&cfg, &rt));
	CHECK(stage_cfg_parse((const unsigned char *)buf, n, &rt) == 12u);
	CHECK(stage_cfg_equal(&cfg, &rt) && rt.sb_windows == STAGE_SB_WINDOWS_ON && rt.ui_holiday == 1 && rt.ui_mascot == 0);

	/* Round-trip defaults sb.windows=0, ui.holiday=0 and ui.mascot=1. */
	stage_cfg_defaults(&rt);
	n = stage_cfg_serialize(&rt, buf, sizeof(buf));
	CHECK(n > 0u && strstr(buf, "sb.windows=0\n") != NULL && strstr(buf, "ui.holiday=0\n") != NULL && strstr(buf, "ui.mascot=1\n") != NULL);

	/* Round-trip sb.windows=off. */
	rt.sb_windows = STAGE_SB_WINDOWS_OFF;
	n = stage_cfg_serialize(&rt, buf, sizeof(buf));
	CHECK(n > 0u && strstr(buf, "sb.windows=off\n") != NULL);
	stage_cfg_defaults(&eff);
	CHECK(stage_cfg_parse((const unsigned char *)buf, n, &eff) == 12u && eff.sb_windows == STAGE_SB_WINDOWS_OFF);

	/* Precedence: defaults < bc250-stage.cfg < UEFI LoadOptions (incl. sb.windows, iommu, log, ui.holiday, ui.mascot). */
	to_wide(wide_opts, "bc250-stage.efi tpm=1 iommu=1 log=0 ui.timeout_ms=1500 ui.holiday=0 ui.mascot=1 sb.mode=audit sb.windows=off log=bogus");
	stage_options_parse(wide_opts, 256u, &opts);
	stage_cfg_resolve(&cfg, &opts, &eff);
	CHECK(eff.sb == 0);			/* from cfg */
	CHECK(eff.sb_mode == STAGE_SB_AUDIT);	/* from LoadOptions */
	CHECK(eff.sb_windows == STAGE_SB_WINDOWS_OFF);	/* from LoadOptions (overrode cfg 1) */
	CHECK(eff.tpm == 1);			/* from LoadOptions */
	CHECK(eff.unlock == 0);			/* from cfg */
	CHECK(eff.acpi == 0);			/* from cfg */
	CHECK(eff.iommu == 1);			/* from LoadOptions (overrode cfg 0) */
	CHECK(eff.log_mode == STAGE_LOG_OFF);	/* from LoadOptions (overrode cfg line; bogus ignored) */
	CHECK(eff.ui_splash == 0);		/* from cfg */
	CHECK(eff.ui_timeout_ms == 1500u);	/* from LoadOptions */
	CHECK(eff.ui_holiday == 0);		/* from LoadOptions (overrode cfg 1) */
	CHECK(eff.ui_mascot == 1);		/* from LoadOptions (overrode cfg 0) */

	/* Module default lookup (including iommu). */
	CHECK(stage_cfg_module_default(&cfg, "sb", 1) == 0);
	CHECK(stage_cfg_module_default(&cfg, "tpm", 1) == 0);
	CHECK(stage_cfg_module_default(&cfg, "unlock", 1) == 0);
	CHECK(stage_cfg_module_default(&cfg, "acpi", 1) == 0);
	CHECK(stage_cfg_module_default(&cfg, "iommu", 1) == 0);
	CHECK(stage_cfg_module_default(&eff, "iommu", 0) == 1);
	CHECK(stage_cfg_module_default(&cfg, "flash", 0) == 0);

	/* Timeout option claim check. */
	CHECK(stage_cfg_timeout_option(&opts, 4000u) == 1500u);

	/* Standalone OS-agnostic next= chainload target in bc250-stage.cfg (Linux / custom bootloaders),
	 * including long UKI paths (>63 chars), UTF-8 BOM stripping, and strict path traversal / syntax rejection. */
	{
		static const char long_uki[] =
			"\\EFI\\Linux\\arch-linux-zen-6.12.1-x86_64-unified-kernel-image-fallback.efi";
		static const char linux_cfg[] =
			"\xEF\xBB\xBF"
			"sb=1\n"
			"sb.mode=enforce\n"
			"sb.windows=0\n"
			"tpm=1\n"
			"next=\\EFI\\Linux\\arch-linux-zen-6.12.1-x86_64-unified-kernel-image-fallback.efi\n"
			"next=relative/bad.efi\n"
			"next=\\EFI\\..\\evil.efi\n"
			"next=\\EFI\\Linux\\..\n"
			"next=\\EFI\\.\\boot.efi\n"
			"next=\\EFI\\\\systemd\\boot.efi\n"
			"next=\\EFI\\systemd\\\n"
			"next=\\EFI/systemd/boot.efi\n"
			"next=\\EFI\\bad:char.efi\n"
			"next=\\EFI\\bad*wild.efi\n"
			"next=\\EFI\\bad?q.efi\n"
			"next=\\EFI\\bad\"quote.efi\n"
			"next=\\EFI\\bad<lt.efi\n"
			"next=\\EFI\\bad>gt.efi\n"
			"next=\\EFI\\bad|pipe.efi\n";
		struct stage_cfg lcfg, lrt, leff;
		struct stage_options lopts;
		CHECK(strlen(long_uki) > 63u);
		CHECK(stage_cfg_valid_next_path(long_uki) == 1);
		CHECK(stage_cfg_valid_next_path("\\EFI\\..\\evil.efi") == 0);
		CHECK(stage_cfg_valid_next_path("\\EFI\\foo..bar.efi") == 1);
		CHECK(stage_cfg_valid_next_path("\\EFI\\dir\\") == 0);
		CHECK(stage_cfg_valid_next_path("\\EFI\\\\dir\\a.efi") == 0);
		CHECK(stage_cfg_valid_next_path("\\EFI/dir/a.efi") == 0);
		stage_cfg_defaults(&lcfg);
		CHECK(stage_cfg_parse((const unsigned char *)linux_cfg, strlen(linux_cfg), &lcfg) == 5u);
		CHECK(lcfg.sb == 1 && strcmp(lcfg.next, long_uki) == 0);
		n = stage_cfg_serialize(&lcfg, buf, sizeof(buf));
		CHECK(n > 0u && strstr(buf, long_uki) != NULL);
		/* Overflow check in stage_cfg_serialize when capacity is 1 byte short of next= line. */
		CHECK(stage_cfg_serialize(&lcfg, buf, n) == 0u);
		CHECK(stage_cfg_serialize(&lcfg, buf, n + 1u) == n);
		stage_cfg_defaults(&lrt);
		CHECK(stage_cfg_parse((const unsigned char *)buf, n, &lrt) == 13u && stage_cfg_equal(&lcfg, &lrt));
		/* LoadOptions next= overrides bc250-stage.cfg next= (including long UKI paths). */
		to_wide(wide_opts, "bc250-stage.efi next=\\EFI\\fedora\\grubx64.efi");
		stage_options_parse(wide_opts, 256u, &lopts);
		stage_cfg_resolve(&lcfg, &lopts, &leff);
		CHECK(strcmp(leff.next, "\\EFI\\fedora\\grubx64.efi") == 0);
		/* Invalid traversal in LoadOptions does not overwrite valid cfg.next. */
		to_wide(wide_opts, "bc250-stage.efi next=\\EFI\\..\\evil.efi");
		stage_options_parse(wide_opts, 256u, &lopts);
		stage_cfg_resolve(&lcfg, &lopts, &leff);
		CHECK(strcmp(leff.next, long_uki) == 0);
	}
}

/* ---- 3. BC-250 ABL extended-CMOS helper tests (stage_uma.c) -------------------------------------- */

static void test_uma_cmos(void)
{
	struct fake_cmos fc;
	struct stage_uma_hw hw;
	struct stage_uma_info info;
	unsigned char orig_timing[20];
	unsigned char orig_block[STAGE_UMA_BLOCK_BYTES];

	/* 3a. Non-BC-250 / unqualified BIOS: ZERO CMOS reads or writes! */
	fake_cmos_init(&fc, "$ABL", STAGE_UMA_VRAM_8GB);
	hw = make_uma_hw(&fc);
	stage_uma_probe(&hw, 0, 5u, &info);
	CHECK(info.state == STAGE_UMA_UNAVAILABLE && info.reason == STAGE_UMA_REASON_NOT_BC250);
	CHECK(info.board_qualified == 0 && fc.read_calls == 0u && fc.write_calls == 0u);
	CHECK(stage_uma_set_vram(&hw, &info, STAGE_UMA_VRAM_12GB) == STAGE_UMA_OP_REFUSED);
	CHECK(fc.read_calls == 0u && fc.write_calls == 0u && fc.backup_writes == 0u);

	/* Qualified flag without known BIOS id (0) -> ALSO refused with zero port I/O! */
	stage_uma_probe(&hw, 1, 0u, &info);
	CHECK(info.state == STAGE_UMA_UNAVAILABLE && info.reason == STAGE_UMA_REASON_UNQUALIFIED_BIOS);
	CHECK(info.board_qualified == 0 && fc.read_calls == 0u && fc.write_calls == 0u);

	/* Missing CMOS I/O callback -> NO_CMOS_IO without touching ports. */
	stage_uma_probe(NULL, 1, 3u, &info);
	CHECK(info.state == STAGE_UMA_UNAVAILABLE && info.reason == STAGE_UMA_REASON_NO_CMOS_IO);
	{
		struct stage_uma_hw no_io = hw;
		no_io.read_cmos = NULL;
		stage_uma_probe(&no_io, 1, 3u, &info);
		CHECK(info.state == STAGE_UMA_UNAVAILABLE && info.reason == STAGE_UMA_REASON_NO_CMOS_IO);
	}

	/* 3b. Double-read instability and I/O failure -> CMOS_READ_FAIL. */
	fake_cmos_init(&fc, "$ABL", STAGE_UMA_VRAM_8GB);
	fc.unstable_once = 1;
	hw = make_uma_hw(&fc);
	stage_uma_probe(&hw, 1, 3u, &info);
	CHECK(info.state == STAGE_UMA_UNAVAILABLE && info.reason == STAGE_UMA_REASON_CMOS_READ_FAIL);
	CHECK(fc.read_calls == 2u * STAGE_UMA_BLOCK_BYTES);

	fake_cmos_init(&fc, "$ABL", STAGE_UMA_VRAM_8GB);
	fc.fail_read_after = 4;
	hw = make_uma_hw(&fc);
	stage_uma_probe(&hw, 1, 3u, &info);
	CHECK(info.state == STAGE_UMA_UNAVAILABLE && info.reason == STAGE_UMA_REASON_CMOS_READ_FAIL);

	/* 3c. Bad signature, bad checksum -> INVALID_BLOCK; unsupported VRAM size -> UNSUPPORTED_VRAM. */
	fake_cmos_init(&fc, "NOPE", STAGE_UMA_VRAM_8GB);
	hw = make_uma_hw(&fc);
	stage_uma_probe(&hw, 1, 3u, &info);
	CHECK(info.state == STAGE_UMA_UNAVAILABLE && info.reason == STAGE_UMA_REASON_INVALID_BLOCK);

	fake_cmos_init(&fc, "$ABL", STAGE_UMA_VRAM_8GB);
	fc.mem[STAGE_UMA_CMOS_FIRST_INDEX + 4u] ^= 0x01u;	/* corrupt checksum */
	hw = make_uma_hw(&fc);
	stage_uma_probe(&hw, 1, 3u, &info);
	CHECK(info.state == STAGE_UMA_UNAVAILABLE && info.reason == STAGE_UMA_REASON_INVALID_BLOCK);

	fake_cmos_init(&fc, "$ABL", 4096u);			/* valid ABL size, not 8192/12288 */
	hw = make_uma_hw(&fc);
	stage_uma_probe(&hw, 1, 3u, &info);
	CHECK(info.state == STAGE_UMA_UNAVAILABLE && info.reason == STAGE_UMA_REASON_UNSUPPORTED_VRAM);
	CHECK(info.observed_vram_mib == 4096u && info.current_vram_mib == 0u);

	/* 3d. Valid $ABL, APCB, CMSB blocks with 8192 and 12288 MiB -> READY. */
	fake_cmos_init(&fc, "CMSB", STAGE_UMA_VRAM_12GB);
	hw = make_uma_hw(&fc);
	stage_uma_probe(&hw, 1, 5u, &info);
	CHECK(info.state == STAGE_UMA_READY && info.reason == STAGE_UMA_REASON_OK);
	CHECK(info.current_vram_mib == STAGE_UMA_VRAM_12GB && info.observed_vram_mib == STAGE_UMA_VRAM_12GB);
	CHECK(info.backup_present == 0 && fc.bad_index_calls == 0u);

	/* 3e. Backup-before-write enforcement: if backup write fails -> ZERO CMOS writes! */
	fake_cmos_init(&fc, "$ABL", STAGE_UMA_VRAM_8GB);
	fc.fail_backup_write = 1;
	hw = make_uma_hw(&fc);
	stage_uma_probe(&hw, 1, 5u, &info);
	CHECK(info.state == STAGE_UMA_READY && info.current_vram_mib == STAGE_UMA_VRAM_8GB);
	CHECK(stage_uma_set_vram(&hw, &info, STAGE_UMA_VRAM_12GB) == STAGE_UMA_OP_BACKUP_FAILED);
	CHECK(fc.backup_writes == 1u && fc.write_calls == 0u);
	CHECK(stage_uma_vram_mib(fc.mem + STAGE_UMA_CMOS_FIRST_INDEX) == STAGE_UMA_VRAM_8GB);

	/* Backup read-back verification mismatch -> ALSO refuses CMOS write! */
	fake_cmos_init(&fc, "$ABL", STAGE_UMA_VRAM_8GB);
	fc.corrupt_backup_readback = 1;
	hw = make_uma_hw(&fc);
	stage_uma_probe(&hw, 1, 5u, &info);
	CHECK(stage_uma_set_vram(&hw, &info, STAGE_UMA_VRAM_12GB) == STAGE_UMA_OP_BACKUP_FAILED);
	CHECK(fc.write_calls == 0u);

	/* 3f. Successful 8192 -> 12288 -> 8192 transitions + backup preserved + timing untouched. */
	fake_cmos_init(&fc, "$ABL", STAGE_UMA_VRAM_8GB);
	memcpy(orig_block, fc.mem + STAGE_UMA_CMOS_FIRST_INDEX, STAGE_UMA_BLOCK_BYTES);
	memcpy(orig_timing, orig_block + 6, 20u);
	hw = make_uma_hw(&fc);
	stage_uma_probe(&hw, 1, 5u, &info);
	CHECK(info.state == STAGE_UMA_READY && info.current_vram_mib == STAGE_UMA_VRAM_8GB);

	/* No-op request does zero writes. */
	CHECK(stage_uma_set_vram(&hw, &info, STAGE_UMA_VRAM_8GB) == STAGE_UMA_OP_NO_CHANGE);
	CHECK(fc.write_calls == 0u && fc.backup_writes == 0u);

	/* 8192 -> 12288: creates backup of original $ABL 8192 block, writes APCB 12288, read-back verified. */
	CHECK(stage_uma_set_vram(&hw, &info, STAGE_UMA_VRAM_12GB) == STAGE_UMA_OP_OK);
	CHECK(fc.backup_writes == 1u && fc.backup_exists == 1 && info.backup_present == 1);
	CHECK(memcmp(fc.backup, orig_block, STAGE_UMA_BLOCK_BYTES) == 0);
	CHECK(info.current_vram_mib == STAGE_UMA_VRAM_12GB);
	CHECK(stage_uma_vram_mib(fc.mem + STAGE_UMA_CMOS_FIRST_INDEX) == STAGE_UMA_VRAM_12GB);
	CHECK(bc250_uma_validate(fc.mem + STAGE_UMA_CMOS_FIRST_INDEX) == 1);
	CHECK(memcmp(fc.mem + STAGE_UMA_CMOS_FIRST_INDEX, "APCB", 4u) == 0);
	CHECK(memcmp(fc.mem + STAGE_UMA_CMOS_FIRST_INDEX + 6u, orig_timing, 20u) == 0);
	CHECK(fc.timing_write_attempts == 0u && fc.bad_index_calls == 0u);

	/* Second change (12288 -> 8192) MUST NOT overwrite original backup! */
	CHECK(stage_uma_set_vram(&hw, &info, STAGE_UMA_VRAM_8GB) == STAGE_UMA_OP_OK);
	CHECK(fc.backup_writes == 1u);
	CHECK(memcmp(fc.backup, orig_block, STAGE_UMA_BLOCK_BYTES) == 0);
	CHECK(info.current_vram_mib == STAGE_UMA_VRAM_8GB);

	/* Change back to 12288, then test Restore CMOS Backup -> restores exact original $ABL 8192 block! */
	CHECK(stage_uma_set_vram(&hw, &info, STAGE_UMA_VRAM_12GB) == STAGE_UMA_OP_OK);
	CHECK(stage_uma_restore_backup(&hw, &info) == STAGE_UMA_OP_OK);
	CHECK(info.current_vram_mib == STAGE_UMA_VRAM_8GB);
	CHECK(memcmp(fc.mem + STAGE_UMA_CMOS_FIRST_INDEX, orig_block, STAGE_UMA_BLOCK_BYTES) == 0);

	/* Restore again when already matching -> NO_CHANGE. */
	CHECK(stage_uma_restore_backup(&hw, &info) == STAGE_UMA_OP_NO_CHANGE);

	/* 3g. Corrupt backup / wrong timing bytes -> INVALID_BACKUP with ZERO CMOS writes. */
	fc.write_calls = 0u;
	fc.backup[4] ^= 0xFFu;
	CHECK(stage_uma_restore_backup(&hw, &info) == STAGE_UMA_OP_INVALID_BACKUP);
	CHECK(fc.write_calls == 0u);

	make_valid_abl_block(fc.backup, "$ABL", STAGE_UMA_VRAM_12GB);
	fc.backup[8] ^= 0x55u;	/* timing mismatch + recompute checksum */
	{
		unsigned i, sum = 0;
		for (i = 6u; i < STAGE_UMA_BLOCK_BYTES; i++) sum += fc.backup[i];
		fc.backup[4] = (unsigned char)(sum & 0xFFu);
		fc.backup[5] = (unsigned char)((sum >> 8) & 0xFFu);
	}
	CHECK(bc250_uma_validate(fc.backup) == 1);
	CHECK(stage_uma_restore_backup(&hw, &info) == STAGE_UMA_OP_INVALID_BACKUP);
	CHECK(fc.write_calls == 0u);

	/* 3h. Write failure triggers rollback and reports WRITE_FAILED. */
	fake_cmos_init(&fc, "$ABL", STAGE_UMA_VRAM_8GB);
	fc.fail_write_on = 3;	/* fail mid-transaction */
	hw = make_uma_hw(&fc);
	stage_uma_probe(&hw, 1, 5u, &info);
	CHECK(stage_uma_set_vram(&hw, &info, STAGE_UMA_VRAM_12GB) == STAGE_UMA_OP_WRITE_FAILED);
	/* Rollback restored original block intact. */
	CHECK(bc250_uma_validate(fc.mem + STAGE_UMA_CMOS_FIRST_INDEX) == 1);
	CHECK(stage_uma_vram_mib(fc.mem + STAGE_UMA_CMOS_FIRST_INDEX) == STAGE_UMA_VRAM_8GB);
}

/* ---- 4. State machine + F10 safety rule + reactive poses + new v2 controls ----------------------- */

static void test_state_machine_and_poses(void)
{
	struct stage_cfg base;
	struct stage_ui_state st;
	struct fake_cmos fc;
	struct stage_uma_hw uma_hw;
	struct stage_ui_hw_info hw;
	unsigned i;

	/* 4a. Generic UEFI (no BC-250): Memory Split & Restore CMOS are read-only / disabled. */
	stage_cfg_defaults(&base);
	stage_ui_state_init(&st, &base, &base, NULL, 1500u);

	CHECK(stage_ui_select_pose(&st) == NAGI_POSE_DEFAULT);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_ESC, 0) == STAGE_UI_ACT_NONE);
	CHECK(stage_ui_handle_key(&st, 0, '\r') == STAGE_UI_ACT_CONTINUE_BOOT && st.screen == STAGE_UI_SCREEN_LOADING);
	CHECK(stage_ui_handle_key(&st, 0, ' ') == STAGE_UI_ACT_CONTINUE_BOOT && st.screen == STAGE_UI_SCREEN_LOADING);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_F10, 0) == STAGE_UI_ACT_ENTER_SETUP);
	CHECK(st.screen == STAGE_UI_SCREEN_SETUP && st.focus == STAGE_UI_ITEM_SB && st.dirty == 0);

	/* HARD F10 SAFETY RULE: 20 consecutive F10 presses inside Setup are NO-OPs. */
	for (i = 0u; i < 20u; i++) {
		CHECK(stage_ui_handle_key(&st, EFI_SCAN_F10, 0) == STAGE_UI_ACT_NONE);
		CHECK(st.screen == STAGE_UI_SCREEN_SETUP && st.modal == STAGE_UI_MODAL_NONE && st.dirty == 0);
	}

	/* Focusing Memory Split on Generic UEFI: Enter/Left/Right are no-ops. */
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_UP, 0) == STAGE_UI_ACT_REDRAW);
	CHECK(st.focus == STAGE_UI_ITEM_MEM_SPLIT);
	CHECK(stage_ui_handle_key(&st, 0, ' ') == STAGE_UI_ACT_NONE);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_RIGHT, 0) == STAGE_UI_ACT_NONE);
	CHECK(st.dirty == 0 && st.edit_vram_mib == 0u);

	/* Restore CMOS button on Generic UEFI is disabled (Enter is no-op). */
	st.focus = STAGE_UI_ITEM_RESTORE_CMOS;
	CHECK(stage_ui_handle_key(&st, 0, '\r') == STAGE_UI_ACT_NONE && st.modal == STAGE_UI_MODAL_NONE);

	/* 4b. Qualified BC-250: Memory Split toggles 8GB <-> 12GB with reactive CAUTION / POWER poses! */
	fake_cmos_init(&fc, "$ABL", STAGE_UMA_VRAM_8GB);
	uma_hw = make_uma_hw(&fc);
	memset(&hw, 0, sizeof(hw));
	hw.board_is_bc250 = 1;
	hw.bios_id = 5u;
	hw.cpu_threads = 16u;
	stage_uma_probe(&uma_hw, 1, 5u, &hw.uma);

	stage_cfg_defaults(&base);
	stage_ui_state_init(&st, &base, &base, &hw, 1500u);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_F10, 0) == STAGE_UI_ACT_ENTER_SETUP);
	CHECK(st.focus == STAGE_UI_ITEM_MEM_SPLIT);
	CHECK(st.saved_vram_mib == STAGE_UMA_VRAM_8GB && st.edit_vram_mib == STAGE_UMA_VRAM_8GB);
	CHECK(stage_ui_select_pose(&st) == NAGI_POSE_POWER);

	/* Switch to 4 GB RAM / 12 GB VRAM -> NAGI_POSE_CAUTION + dirty! */
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_RIGHT, 0) == STAGE_UI_ACT_REDRAW);
	CHECK(st.edit_vram_mib == STAGE_UMA_VRAM_12GB && st.dirty == 1);
	CHECK(stage_ui_select_pose(&st) == NAGI_POSE_CAUTION);

	/* F4 with Memory Split changed -> Save confirm modal has CAUTION pose; F10 ignored in modal! */
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_F4, 0) == STAGE_UI_ACT_REDRAW);
	CHECK(st.modal == STAGE_UI_MODAL_CONFIRM_SAVE && stage_ui_select_pose(&st) == NAGI_POSE_CAUTION);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_F10, 0) == STAGE_UI_ACT_NONE && st.modal == STAGE_UI_MODAL_CONFIRM_SAVE);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_ESC, 0) == STAGE_UI_ACT_REDRAW && st.modal == STAGE_UI_MODAL_NONE);

	/* Switch back to 8 GB / 8 GB -> clean again, POWER pose! */
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_LEFT, 0) == STAGE_UI_ACT_REDRAW);
	CHECK(st.edit_vram_mib == STAGE_UMA_VRAM_8GB && st.dirty == 0);
	CHECK(stage_ui_select_pose(&st) == NAGI_POSE_POWER);

	/* IOMMU and Stage Boot Log cycling. */
	st.focus = STAGE_UI_ITEM_IOMMU;
	CHECK(st.edit.iommu == 1 && stage_ui_select_pose(&st) == NAGI_POSE_SECURITY);
	CHECK(stage_ui_handle_key(&st, 0, ' ') == STAGE_UI_ACT_REDRAW && st.edit.iommu == 0 && st.dirty == 1);
	CHECK(stage_ui_handle_key(&st, 0, ' ') == STAGE_UI_ACT_REDRAW && st.edit.iommu == 1 && st.dirty == 0);

	st.focus = STAGE_UI_ITEM_LOG;
	CHECK(st.edit.log_mode == STAGE_LOG_END);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_RIGHT, 0) == STAGE_UI_ACT_REDRAW && st.edit.log_mode == STAGE_LOG_LINE);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_RIGHT, 0) == STAGE_UI_ACT_REDRAW && st.edit.log_mode == STAGE_LOG_OFF);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_LEFT, 0) == STAGE_UI_ACT_REDRAW && st.edit.log_mode == STAGE_LOG_LINE);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_LEFT, 0) == STAGE_UI_ACT_REDRAW && st.edit.log_mode == STAGE_LOG_END);

	/* Safe Boot (Bypass Stage) button -> CAUTION modal -> F10 ignored -> Enter returns SAFE_BOOT! */
	st.focus = STAGE_UI_ITEM_SAFE_BOOT;
	CHECK(stage_ui_select_pose(&st) == NAGI_POSE_CAUTION);
	CHECK(stage_ui_handle_key(&st, 0, '\r') == STAGE_UI_ACT_REDRAW);
	CHECK(st.modal == STAGE_UI_MODAL_CONFIRM_SAFE_BOOT && stage_ui_select_pose(&st) == NAGI_POSE_CAUTION);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_F10, 0) == STAGE_UI_ACT_NONE);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_ESC, 0) == STAGE_UI_ACT_REDRAW && st.modal == STAGE_UI_MODAL_NONE);
	CHECK(stage_ui_handle_key(&st, 0, '\r') == STAGE_UI_ACT_REDRAW);
	CHECK(stage_ui_handle_key(&st, 0, '\r') == STAGE_UI_ACT_SAFE_BOOT);

	/* Loader Mascot (Nagi) toggle: Enabled -> DEFAULT pose, Disabled -> CAUTION pose; Reset Defaults restores 1. */
	st.focus = STAGE_UI_ITEM_MASCOT;
	CHECK(st.edit.ui_mascot == 1 && stage_ui_select_pose(&st) == NAGI_POSE_DEFAULT);
	CHECK(stage_ui_handle_key(&st, 0, ' ') == STAGE_UI_ACT_REDRAW);
	CHECK(st.edit.ui_mascot == 0 && st.dirty == 1 && stage_ui_select_pose(&st) == NAGI_POSE_CAUTION);
	st.focus = STAGE_UI_ITEM_RESET;
	CHECK(stage_ui_handle_key(&st, 0, '\r') == STAGE_UI_ACT_REDRAW);
	CHECK(st.edit.ui_mascot == 1 && st.dirty == 0);

	/* Timeout cycling (1500 <-> 2500 <-> 4000, starting from default 4000). */
	st.focus = STAGE_UI_ITEM_TIMEOUT;
	CHECK(st.edit.ui_timeout_ms == 4000u);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_RIGHT, 0) == STAGE_UI_ACT_REDRAW && st.edit.ui_timeout_ms == 1500u);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_RIGHT, 0) == STAGE_UI_ACT_REDRAW && st.edit.ui_timeout_ms == 2500u);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_LEFT, 0) == STAGE_UI_ACT_REDRAW && st.edit.ui_timeout_ms == 1500u);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_LEFT, 0) == STAGE_UI_ACT_REDRAW && st.edit.ui_timeout_ms == 4000u);

	/* F9 on Normal Loading Screen enters Holiday Setup directly (like F10), marking dirty; F10 remains NO-OP. */
	stage_cfg_defaults(&base);
	stage_ui_state_init(&st, &base, &base, NULL, 2500u);
	CHECK(st.holiday_mode == 0 && st.screen == STAGE_UI_SCREEN_LOADING);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_F9, 0) == STAGE_UI_ACT_ENTER_SETUP);
	CHECK(st.screen == STAGE_UI_SCREEN_SETUP && st.holiday_mode == 1 && st.edit.ui_holiday == 1 && st.dirty == 1);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_F10, 0) == STAGE_UI_ACT_NONE && st.holiday_mode == 1);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_F9, 0) == STAGE_UI_ACT_TOGGLE_HOLIDAY);
	CHECK(st.holiday_mode == 0 && st.edit.ui_holiday == 0 && st.dirty == 0);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_F9, 0) == STAGE_UI_ACT_TOGGLE_HOLIDAY);
	CHECK(st.holiday_mode == 1 && st.edit.ui_holiday == 1 && st.dirty == 1);
	/* Reset Defaults clears ui_holiday back to 0. */
	st.focus = STAGE_UI_ITEM_RESET;
	CHECK(stage_ui_handle_key(&st, 0, '\r') == STAGE_UI_ACT_REDRAW);
	CHECK(st.holiday_mode == 0 && st.edit.ui_holiday == 0 && st.dirty == 0);

	/* Persistent Holiday boot (saved.ui_holiday=1): Loading starts in Holiday, F10 enters Holiday Setup cleanly,
	 * F9 on Holiday Loading Screen enters Normal Setup (dirty=1). */
	stage_cfg_defaults(&base);
	base.ui_holiday = 1;
	stage_ui_state_init(&st, &base, &base, NULL, 2500u);
	CHECK(st.screen == STAGE_UI_SCREEN_LOADING && st.holiday_mode == 1);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_F10, 0) == STAGE_UI_ACT_ENTER_SETUP);
	CHECK(st.screen == STAGE_UI_SCREEN_SETUP && st.holiday_mode == 1 && st.edit.ui_holiday == 1 && st.dirty == 0);

	stage_ui_state_init(&st, &base, &base, NULL, 2500u);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_F9, 0) == STAGE_UI_ACT_ENTER_SETUP);
	CHECK(st.screen == STAGE_UI_SCREEN_SETUP && st.holiday_mode == 0 && st.edit.ui_holiday == 0 && st.dirty == 1);

	/* Idle animation clock transitions in Normal Setup: preserved across DEFAULT->DEFAULT, reset on pose/mode switch. */
	stage_cfg_defaults(&base);
	base.sb_mode = STAGE_SB_ENFORCE;
	stage_ui_state_init(&st, &base, &base, NULL, 2500u);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_F10, 0) == STAGE_UI_ACT_ENTER_SETUP);
	st.focus = STAGE_UI_ITEM_LOG;		/* DEFAULT pose */
	st.idle_elapsed_ms = 1700u;
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_DOWN, 0) == STAGE_UI_ACT_REDRAW);	/* SPLASH (also DEFAULT) */
	CHECK(st.focus == STAGE_UI_ITEM_SPLASH && st.idle_elapsed_ms == 1700u);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_F9, 0) == STAGE_UI_ACT_TOGGLE_HOLIDAY);	/* Holiday ON -> resets idle */
	CHECK(st.idle_elapsed_ms == 0u);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_F9, 0) == STAGE_UI_ACT_TOGGLE_HOLIDAY);	/* Holiday OFF -> starts at 0 */
	CHECK(st.idle_elapsed_ms == 0u);
	st.idle_elapsed_ms = 900u;
	st.focus = STAGE_UI_ITEM_ACPI;		/* DEFAULT */
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_UP, 0) == STAGE_UI_ACT_REDRAW);		/* UNLOCK (POWER) -> resets */
	CHECK(st.focus == STAGE_UI_ITEM_UNLOCK && st.idle_elapsed_ms == 0u);

	/* Paired action button Left/Right switching. */
	st.focus = STAGE_UI_ITEM_SAVE;
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_RIGHT, 0) == STAGE_UI_ACT_REDRAW && st.focus == STAGE_UI_ITEM_DISCARD);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_LEFT, 0) == STAGE_UI_ACT_REDRAW && st.focus == STAGE_UI_ITEM_SAVE);
	st.focus = STAGE_UI_ITEM_RESTORE_CMOS;
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_RIGHT, 0) == STAGE_UI_ACT_REDRAW && st.focus == STAGE_UI_ITEM_RESET);
	CHECK(stage_ui_handle_key(&st, EFI_SCAN_LEFT, 0) == STAGE_UI_ACT_REDRAW && st.focus == STAGE_UI_ITEM_RESTORE_CMOS);
}

/* ---- 5. Full session tests: F10 safety, Safe Boot, CMOS save+reset, CMOS restore, 4 resolutions -- */

static void test_sessions_and_gop(void)
{
	struct fake_gop gop;
	struct fake_conin conin;
	struct fake_io_ctx ctx;
	struct fake_cmos fc;
	struct stage_cfg cfg, eff;
	struct stage_ui_state final_st;
	struct stage_ui_result res;
	struct stage_ui_io io;
	unsigned i;

	/* Scale factor sanity across 640x480 .. 3840x2160. */
	CHECK(stage_ui_compute_scale(640u, 480u) == 0u);
	CHECK(stage_ui_compute_scale(800u, 600u) == 1u);
	CHECK(stage_ui_compute_scale(1280u, 720u) == 1u);
	CHECK(stage_ui_compute_scale(1280u, 800u) == 1u);
	CHECK(stage_ui_compute_scale(1920u, 1080u) == 2u);
	CHECK(stage_ui_compute_scale(2560u, 1440u) == 2u);
	CHECK(stage_ui_compute_scale(3840u, 2160u) == 3u);

	/* Graceful skips: GOP == NULL, ConIn == NULL, ui=0, ui.splash=0 (no F10). */
	stage_cfg_defaults(&cfg);
	eff = cfg;
	fake_conin_init(&conin);
	memset(&ctx, 0, sizeof(ctx));
	io = make_io(NULL, &conin, &ctx, 5u);
	CHECK(stage_ui_run_session(&io, &cfg, &eff, 1, 1, 1500u, NULL, &res) == 0);
	CHECK(ctx.stalls == 0u && ctx.alloc_live == 0 && conin.read_calls == 0u);

	fake_gop_init(&gop, 1280u, 720u);
	memset(&ctx, 0, sizeof(ctx));
	io = make_io(&gop, NULL, &ctx, 5u);
	CHECK(stage_ui_run_session(&io, &cfg, &eff, 1, 1, 1500u, NULL, &res) == 0);
	CHECK(ctx.stalls == 0u && gop.blt_calls == 0u && ctx.alloc_live == 0);

	fake_conin_init(&conin);
	memset(&ctx, 0, sizeof(ctx));
	io = make_io(&gop, &conin, &ctx, 5u);
	CHECK(stage_ui_run_session(&io, &cfg, &eff, 0, 1, 1500u, NULL, &res) == 0);
	CHECK(ctx.stalls == 0u && gop.blt_calls == 0u && conin.read_calls == 0u && ctx.alloc_live == 0);

	CHECK(stage_ui_run_session(&io, &cfg, &eff, 1, 0, 1500u, NULL, &res) == 0);
	CHECK(ctx.stalls == 0u && gop.blt_calls == 0u && ctx.alloc_live == 0);

	/* Session A (800x600): F10 enters Setup, calls ConIn->Reset + drains 4 stale keys,
	 * then 20 consecutive F10 presses stay safely in Setup (zero writes, zero resets). */
	fake_gop_free(&gop);
	fake_gop_init(&gop, 800u, 600u);
	stage_cfg_defaults(&cfg);
	eff = cfg;
	fake_conin_init(&conin);
	conin.reset_keeps_pre_keys = 1;
	fake_conin_push_pre(&conin, EFI_SCAN_F10, 0);
	fake_conin_push_pre(&conin, EFI_SCAN_F4, 0);
	fake_conin_push_pre(&conin, 0, '\r');
	fake_conin_push_pre(&conin, EFI_SCAN_ESC, 0);
	fake_conin_push_pre(&conin, EFI_SCAN_F10, 0);
	for (i = 0u; i < 20u; i++)
		fake_conin_push_post(&conin, EFI_SCAN_F10, 0);
	memset(&ctx, 0, sizeof(ctx));
	io = make_io(&gop, &conin, &ctx, 3u);
	CHECK(stage_ui_run_session(&io, &cfg, &eff, 1, 1, 500u, &final_st, &res) == 0);
	CHECK(conin.resets == 1u && conin.drained_after_reset == 4u);
	CHECK(ctx.writes == 0u && res.cfg_saved == 0 && res.bypass_stage == 0 && res.needs_reset == 0);
	CHECK(final_st.screen == STAGE_UI_SCREEN_SETUP && final_st.modal == STAGE_UI_MODAL_NONE);
	CHECK(gop.oob_errors == 0u && ctx.alloc_live == 0);
	fake_gop_free(&gop);

	/* Session B (1920x1080, 2x scale): toggle IOMMU off, Log=Per-Line, Save & Boot! */
	fake_gop_init(&gop, 1920u, 1080u);
	stage_cfg_defaults(&cfg);
	eff = cfg;
	fake_conin_init(&conin);
	fake_conin_push_pre(&conin, EFI_SCAN_F10, 0);
	/* Generic UEFI starts focus at SB (item 1). Move 5 downs to IOMMU (item 6). */
	for (i = 0u; i < 5u; i++) fake_conin_push_post(&conin, EFI_SCAN_DOWN, 0);
	fake_conin_push_post(&conin, 0, ' ');			/* IOMMU -> 0 */
	fake_conin_push_post(&conin, EFI_SCAN_DOWN, 0);		/* Stage Boot Log (item 7) */
	fake_conin_push_post(&conin, EFI_SCAN_RIGHT, 0);	/* End -> Per-Line */
	fake_conin_push_post(&conin, EFI_SCAN_F4, 0);		/* Save confirm */
	fake_conin_push_post(&conin, 0, '\r');			/* Confirm */
	memset(&ctx, 0, sizeof(ctx));
	io = make_io(&gop, &conin, &ctx, 5u);
	CHECK(stage_ui_run_session(&io, &cfg, &eff, 1, 1, 500u, &final_st, &res) == 1);
	CHECK(res.cfg_saved == 1 && res.bypass_stage == 0 && res.needs_reset == 0);
	CHECK(cfg.iommu == 0 && cfg.log_mode == STAGE_LOG_LINE);
	CHECK(strstr(ctx.written, "iommu=0\n") != NULL && strstr(ctx.written, "log=line\n") != NULL);
	CHECK(gop.oob_errors == 0u && gop.proto.SetMode_NeverCalled == NULL && ctx.alloc_live == 0);
	fake_gop_free(&gop);

	/* Session C (1280x800): One-Time Safe Boot (Bypass Stage) without touching bc250-stage.cfg! */
	fake_gop_init(&gop, 1280u, 800u);
	stage_cfg_defaults(&cfg);
	eff = cfg;
	fake_conin_init(&conin);
	fake_conin_push_pre(&conin, EFI_SCAN_F10, 0);
	/* Start at SB (1), navigate 3 ups to SAFE_BOOT (12): 1 -> 0 -> 14 -> 13 -> 12 (4 ups). */
	for (i = 0u; i < 4u; i++) fake_conin_push_post(&conin, EFI_SCAN_UP, 0);
	fake_conin_push_post(&conin, 0, '\r');			/* open Safe Boot confirm modal */
	fake_conin_push_post(&conin, 0, '\r');			/* confirm Safe Boot */
	memset(&ctx, 0, sizeof(ctx));
	io = make_io(&gop, &conin, &ctx, 5u);
	CHECK(stage_ui_run_session(&io, &cfg, &eff, 1, 1, 500u, &final_st, &res) == 0);
	CHECK(res.bypass_stage == 1 && res.cfg_saved == 0 && res.needs_reset == 0);
	CHECK(ctx.writes == 0u && gop.oob_errors == 0u && ctx.alloc_live == 0);
	fake_gop_free(&gop);

	/* Session D (1280x720, BC-250 P5.00): change Memory Split 8->12 GB + Save -> backup + CMOS write + needs_reset=1! */
	fake_gop_init(&gop, 1280u, 720u);
	fake_cmos_init(&fc, "$ABL", STAGE_UMA_VRAM_8GB);
	setup_bc250_ctx(&ctx, &fc, 5u, 16u);
	stage_cfg_defaults(&cfg);
	eff = cfg;
	fake_conin_init(&conin);
	fake_conin_push_pre(&conin, EFI_SCAN_F10, 0);		/* enters Setup focused on MEM_SPLIT (0) */
	fake_conin_push_post(&conin, EFI_SCAN_RIGHT, 0);	/* 8 GB -> 12 GB */
	fake_conin_push_post(&conin, EFI_SCAN_F4, 0);		/* opens CMOS save & restart modal */
	fake_conin_push_post(&conin, 0, '\r');			/* confirms */
	io = make_io(&gop, &conin, &ctx, 5u);
	CHECK(stage_ui_run_session(&io, &cfg, &eff, 1, 1, 500u, &final_st, &res) == 1);
	CHECK(res.cfg_saved == 1 && res.needs_reset == 1 && res.cmos_restored == 0);
	CHECK(ctx.writes == 1u && ctx.apply_calls == 1u && fc.backup_writes == 1u && fc.backup_exists == 1);
	CHECK(stage_uma_vram_mib(fc.mem + STAGE_UMA_CMOS_FIRST_INDEX) == STAGE_UMA_VRAM_12GB);
	CHECK(gop.oob_errors == 0u && ctx.alloc_live == 0);

	/* Session E (BC-250 P5.00 with backup present): [ Restore CMOS Backup ] -> restores 8 GB + needs_reset=1! */
	setup_bc250_ctx(&ctx, &fc, 5u, 16u);			/* fc now has 12 GB in CMOS + 8 GB in backup */
	CHECK(ctx.hw.uma.current_vram_mib == STAGE_UMA_VRAM_12GB && ctx.hw.uma.backup_present == 1);
	fake_conin_init(&conin);
	fake_conin_push_pre(&conin, EFI_SCAN_F10, 0);		/* focus MEM_SPLIT (0) */
	fake_conin_push_post(&conin, EFI_SCAN_UP, 0);		/* RESET (14) */
	fake_conin_push_post(&conin, EFI_SCAN_LEFT, 0);		/* RESTORE_CMOS (13) */
	fake_conin_push_post(&conin, 0, '\r');			/* open Restore confirm modal */
	fake_conin_push_post(&conin, 0, '\r');			/* confirm Restore */
	io = make_io(&gop, &conin, &ctx, 5u);
	CHECK(stage_ui_run_session(&io, &cfg, &eff, 1, 1, 500u, &final_st, &res) == 0);
	CHECK(res.needs_reset == 1 && res.cmos_restored == 1 && ctx.restore_calls == 1u);
	CHECK(stage_uma_vram_mib(fc.mem + STAGE_UMA_CMOS_FIRST_INDEX) == STAGE_UMA_VRAM_8GB);
	CHECK(memcmp(fc.mem + STAGE_UMA_CMOS_FIRST_INDEX, "$ABL", 4u) == 0);
	CHECK(gop.oob_errors == 0u && ctx.alloc_live == 0);

	/* Session F (BC-250): backup write fails during Save -> shows error modal, ZERO CMOS writes, needs_reset=0! */
	fake_cmos_init(&fc, "$ABL", STAGE_UMA_VRAM_8GB);
	fc.fail_backup_write = 1;
	setup_bc250_ctx(&ctx, &fc, 5u, 16u);
	stage_cfg_defaults(&cfg);
	eff = cfg;
	fake_conin_init(&conin);
	fake_conin_push_pre(&conin, EFI_SCAN_F10, 0);
	fake_conin_push_post(&conin, EFI_SCAN_RIGHT, 0);	/* 8 GB -> 12 GB */
	fake_conin_push_post(&conin, EFI_SCAN_F4, 0);
	fake_conin_push_post(&conin, 0, '\r');			/* fails backup -> error modal */
	fake_conin_push_post(&conin, EFI_SCAN_ESC, 0);		/* dismiss error modal */
	fake_conin_push_post(&conin, EFI_SCAN_ESC, 0);		/* dirty -> discard modal */
	fake_conin_push_post(&conin, 0, '\r');			/* confirm discard */
	io = make_io(&gop, &conin, &ctx, 5u);
	(void)stage_ui_run_session(&io, &cfg, &eff, 1, 1, 500u, &final_st, &res);
	CHECK(res.needs_reset == 0 && fc.write_calls == 0u);
	CHECK(stage_uma_vram_mib(fc.mem + STAGE_UMA_CMOS_FIRST_INDEX) == STAGE_UMA_VRAM_8GB);
	CHECK(ctx.alloc_live == 0);
	fake_gop_free(&gop);

	/* Session G (1280x720): Pressing F10 mid-pan immediately enters Setup with ConIn->Reset + drain! */
	fake_gop_init(&gop, 1280u, 720u);
	stage_cfg_defaults(&cfg);
	eff = cfg;
	fake_conin_init(&conin);
	conin.reset_keeps_pre_keys = 1;
	conin.pre_delay_reads = 20u;				/* wait 20 pan ticks (~660 ms) before F10 arrives */
	fake_conin_push_pre(&conin, EFI_SCAN_F10, 0);
	fake_conin_push_pre(&conin, EFI_SCAN_F4, 0);		/* stale key that must be drained on Reset */
	fake_conin_push_pre(&conin, 0, '\r');
	memset(&ctx, 0, sizeof(ctx));
	io = make_io(&gop, &conin, &ctx, 12u);			/* 12 idle polls also exercises 500ms status dot pulse */
	CHECK(stage_ui_run_session(&io, &cfg, &eff, 1, 1, 2500u, &final_st, &res) == 0);
	CHECK(conin.resets == 1u && conin.drained_after_reset == 2u);
	CHECK(final_st.screen == STAGE_UI_SCREEN_SETUP && final_st.modal == STAGE_UI_MODAL_NONE);
	CHECK(final_st.elapsed_ms > 0u && final_st.elapsed_ms < 2500u);
	CHECK(final_st.pulse_phase == 1u);			/* toggled once after 10 idle polls */
	CHECK(gop.fill_calls == 2u && gop.blt_calls > 20u);
	CHECK(gop.oob_errors == 0u && gop.proto.SetMode_NeverCalled == NULL && ctx.alloc_live == 0);
	fake_gop_free(&gop);

	/* Session H (1920x1080, 2x scale): Complete 1500ms pan + wink finale without F10. */
	fake_gop_init(&gop, 1920u, 1080u);
	stage_cfg_defaults(&cfg);
	eff = cfg;
	fake_conin_init(&conin);
	memset(&ctx, 0, sizeof(ctx));
	io = make_io(&gop, &conin, &ctx, 5u);
	CHECK(stage_ui_run_session(&io, &cfg, &eff, 1, 1, 1500u, &final_st, &res) == 0);
	CHECK(final_st.screen == STAGE_UI_SCREEN_LOADING && final_st.progress_permille == 1000u);
	CHECK(final_st.elapsed_ms == 1500u && ctx.stalls >= 40u);
	CHECK(gop.fill_calls == 1u && gop.blt_calls > 100u && gop.oob_errors == 0u && ctx.alloc_live == 0);
	fake_gop_free(&gop);

	/* Session I (1280x800): F9 mid-pan enters Holiday Setup directly (ConIn->Reset + drain), F10 NO-OP, F4 saves ui.holiday=1! */
	fake_gop_init(&gop, 1280u, 800u);
	stage_cfg_defaults(&cfg);
	cfg.sb_mode = STAGE_SB_ENFORCE;
	eff = cfg;
	fake_conin_init(&conin);
	conin.reset_keeps_pre_keys = 1;
	conin.pre_delay_reads = 8u;
	fake_conin_push_pre(&conin, EFI_SCAN_F9, 0);		/* F9 directly opens Holiday Setup */
	fake_conin_push_pre(&conin, EFI_SCAN_ESC, 0);		/* stale key drained on Reset */
	fake_conin_push_post(&conin, EFI_SCAN_F10, 0);		/* F10 NO-OP inside Holiday Setup */
	fake_conin_push_post(&conin, EFI_SCAN_F4, 0);		/* Save confirm modal */
	fake_conin_push_post(&conin, 0, '\r');			/* Confirm Save -> writes ui.holiday=1 */
	memset(&ctx, 0, sizeof(ctx));
	io = make_io(&gop, &conin, &ctx, 6u);
	CHECK(stage_ui_run_session(&io, &cfg, &eff, 1, 1, 2500u, &final_st, &res) == 1);
	CHECK(conin.resets == 1u && conin.drained_after_reset == 1u);
	CHECK(res.cfg_saved == 1 && cfg.ui_holiday == 1 && strstr(ctx.written, "ui.holiday=1\n") != NULL);
	CHECK(final_st.screen == STAGE_UI_SCREEN_SETUP && final_st.holiday_mode == 1);
	CHECK(gop.fb[0].Red == 0x16u && gop.fb[0].Green == 0x0Du && gop.fb[0].Blue == 0x12u);
	CHECK(gop.oob_errors == 0u && gop.proto.SetMode_NeverCalled == NULL && ctx.alloc_live == 0);

	/* Session J (1280x800): Next boot with persisted ui.holiday=1 starts in Holiday Loading + F10 enters Holiday Setup cleanly + snow! */
	eff = cfg;
	fake_conin_init(&conin);
	conin.pre_delay_reads = 6u;
	fake_conin_push_pre(&conin, EFI_SCAN_F10, 0);		/* F10 enters Holiday Setup cleanly (dirty=0) */
	fake_conin_push_post(&conin, EFI_SCAN_DOWN, 0);		/* SB_MODE (SECURITY) */
	fake_conin_push_post(&conin, EFI_SCAN_DOWN, 0);		/* TPM (SECURITY) */
	fake_conin_push_post(&conin, EFI_SCAN_DOWN, 0);		/* UNLOCK (POWER) */
	fake_conin_push_post(&conin, EFI_SCAN_DOWN, 0);		/* ACPI (DEFAULT) */
	memset(&ctx, 0, sizeof(ctx));
	io = make_io(&gop, &conin, &ctx, 6u);			/* exercises holiday snowfall idle ticks */
	CHECK(stage_ui_run_session(&io, &cfg, &eff, 1, 1, 2500u, &final_st, &res) == 0);
	CHECK(conin.resets == 1u && final_st.screen == STAGE_UI_SCREEN_SETUP);
	CHECK(final_st.holiday_mode == 1 && final_st.dirty == 0 && final_st.snow_frame > 0u);
	CHECK(gop.fb[0].Red == 0x16u && gop.fb[0].Green == 0x0Du && gop.fb[0].Blue == 0x12u);
	CHECK(gop.oob_errors == 0u && gop.proto.SetMode_NeverCalled == NULL && ctx.alloc_live == 0);
	fake_gop_free(&gop);

	/* Session K (1280x800): Normal Setup on DEFAULT row cycles 4-frame idle animation via partial GOP Blt! */
	fake_gop_init(&gop, 1280u, 800u);
	stage_cfg_defaults(&cfg);
	cfg.sb_mode = STAGE_SB_ENFORCE;
	eff = cfg;
	fake_conin_init(&conin);
	fake_conin_push_pre(&conin, EFI_SCAN_F10, 0);		/* enters Setup at SB (SECURITY) */
	fake_conin_push_post(&conin, EFI_SCAN_UP, 0);		/* MEM_SPLIT on Generic UEFI -> DEFAULT pose */
	memset(&ctx, 0, sizeof(ctx));
	io = make_io(&gop, &conin, &ctx, 48u);			/* 47 * 50 ms = 2350 ms -> completes full 4-frame cycle + wrap */
	CHECK(stage_ui_run_session(&io, &cfg, &eff, 1, 1, 500u, &final_st, &res) == 0);
	CHECK(final_st.screen == STAGE_UI_SCREEN_SETUP && final_st.holiday_mode == 0);
	CHECK(stage_ui_select_pose(&final_st) == NAGI_POSE_DEFAULT);
	CHECK(final_st.idle_elapsed_ms == 50u && stage_ui_idle_frame(final_st.idle_elapsed_ms) == 0u);
	/* 1 full setup frame + 1 redraw (Up) + 4 pulse dots + 4 idle portrait transitions = 10 Blt calls, 1 fill. */
	CHECK(gop.fill_calls == 1u && gop.blt_calls >= 10u && gop.oob_errors == 0u && ctx.alloc_live == 0);
	fake_gop_free(&gop);

	/* Session L (1280x800): Loading Screen with ui.mascot=0 skips portrait & pan blits cleanly! */
	{
		unsigned mascot_on_blts, mascot_off_blts;
		fake_gop_init(&gop, 1280u, 800u);
		stage_cfg_defaults(&cfg);
		cfg.ui_mascot = 1;
		eff = cfg;
		fake_conin_init(&conin);
		memset(&ctx, 0, sizeof(ctx));
		io = make_io(&gop, &conin, &ctx, 5u);
		CHECK(stage_ui_run_session(&io, &cfg, &eff, 1, 1, 1500u, &final_st, &res) == 0);
		mascot_on_blts = gop.blt_calls;
		CHECK(gop.oob_errors == 0u && ctx.alloc_live == 0);
		fake_gop_free(&gop);

		fake_gop_init(&gop, 1280u, 800u);
		stage_cfg_defaults(&cfg);
		cfg.ui_mascot = 0;
		eff = cfg;
		fake_conin_init(&conin);
		memset(&ctx, 0, sizeof(ctx));
		io = make_io(&gop, &conin, &ctx, 5u);
		CHECK(stage_ui_run_session(&io, &cfg, &eff, 1, 1, 1500u, &final_st, &res) == 0);
		mascot_off_blts = gop.blt_calls;
		/* Every frame after frame 0 updates ONLY countdown + progress bar (2 blits), zero pan/portrait blits! */
		CHECK(final_st.screen == STAGE_UI_SCREEN_LOADING && final_st.progress_permille == 1000u);
		CHECK(mascot_off_blts == 1u + 2u * ctx.stalls);
		CHECK(mascot_off_blts < mascot_on_blts);
		CHECK(res.gop_drawn == 1);
		CHECK(gop.fill_calls == 1u && gop.oob_errors == 0u && ctx.alloc_live == 0);
		/* Clearing GOP + ConOut resets full framebuffer to black before verbose text logs. */
		{
			EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL conout;
			unsigned px_i;
			int all_black = 1;
			memset(&conout, 0, sizeof(conout));
			conout.ClearScreen = fake_conout_clear;
			fake_conout_clear_calls = 0u;
			stage_ui_clear_console(&gop.proto, &conout);
			for (px_i = 0u; px_i < gop.w * gop.h; px_i++) {
				if (gop.fb[px_i].Red != 0u || gop.fb[px_i].Green != 0u || gop.fb[px_i].Blue != 0u) {
					all_black = 0;
					break;
				}
			}
			CHECK(all_black == 1 && gop.fill_calls == 2u && fake_conout_clear_calls == 1u);
		}
		fake_gop_free(&gop);
	}

	/* Session M (1280x720): Pressing Enter or Space mid-splash (4000ms default) skips wait and boots immediately,
	 * while a pre-queued Enter/Space before frame 1 is discarded so frame 1 is always presented on screen! */
	{
		static const CHAR16 skip_keys[2] = { '\r', ' ' };
		unsigned ki;
		for (ki = 0u; ki < 2u; ki++) {
			/* Sub-case 1: pre-queued Enter/Space at entry (pre_delay_reads = 0) does NOT skip frame 1. */
			fake_gop_init(&gop, 1280u, 720u);
			stage_cfg_defaults(&cfg);
			eff = cfg;
			fake_conin_init(&conin);
			conin.pre_delay_reads = 0u;
			fake_conin_push_pre(&conin, 0u, skip_keys[ki]);
			memset(&ctx, 0, sizeof(ctx));
			io = make_io(&gop, &conin, &ctx, 5u);
			CHECK(stage_ui_run_session(&io, &cfg, &eff, 1, 1, cfg.ui_timeout_ms, &final_st, &res) == 0);
			CHECK(res.gop_drawn >= 1 && gop.blt_calls >= 1u);
			CHECK(final_st.screen == STAGE_UI_SCREEN_LOADING && final_st.timeout_ms == 4000u);
			CHECK(final_st.elapsed_ms == 4000u && final_st.progress_permille == 1000u);
			CHECK(res.cfg_saved == 0 && res.bypass_stage == 0);
			CHECK(gop.oob_errors == 0u && ctx.alloc_live == 0);
			fake_gop_free(&gop);

			/* Sub-case 2: Enter/Space pressed after frame 1 skips remaining splash wait immediately. */
			fake_gop_init(&gop, 1280u, 720u);
			stage_cfg_defaults(&cfg);
			eff = cfg;
			fake_conin_init(&conin);
			conin.pre_delay_reads = 8u;
			fake_conin_push_pre(&conin, 0u, skip_keys[ki]);
			memset(&ctx, 0, sizeof(ctx));
			io = make_io(&gop, &conin, &ctx, 5u);
			CHECK(stage_ui_run_session(&io, &cfg, &eff, 1, 1, cfg.ui_timeout_ms, &final_st, &res) == 0);
			CHECK(final_st.screen == STAGE_UI_SCREEN_LOADING && final_st.timeout_ms == 4000u);
			CHECK(final_st.elapsed_ms > 0u && final_st.elapsed_ms < 4000u);
			CHECK(res.cfg_saved == 0 && res.bypass_stage == 0 && res.gop_drawn == 1);
			CHECK(gop.oob_errors == 0u && ctx.alloc_live == 0);
			fake_gop_free(&gop);
		}
	}

	/* Direct canvas render checks: Normal idle f0 vs f2 distinct, Holiday all 4 reactive poses distinct. */
	{
		EFI_GRAPHICS_OUTPUT_BLT_PIXEL *c1 = malloc((size_t)STAGE_UI_CANVAS_W * STAGE_UI_CANVAS_H * sizeof(*c1));
		EFI_GRAPHICS_OUTPUT_BLT_PIXEL *c2 = malloc((size_t)STAGE_UI_CANVAS_W * STAGE_UI_CANVAS_H * sizeof(*c2));
		struct stage_ui_state s1;
		CHECK(c1 != NULL && c2 != NULL);
		if (c1 != NULL && c2 != NULL) {
			stage_cfg_defaults(&cfg);
			cfg.sb_mode = STAGE_SB_ENFORCE;
			stage_ui_state_init(&s1, &cfg, &cfg, NULL, 2500u);
			(void)stage_ui_handle_key(&s1, EFI_SCAN_F10, 0);
			s1.focus = STAGE_UI_ITEM_ACPI;		/* DEFAULT */
			s1.idle_elapsed_ms = 0u;
			stage_ui_render_canvas(&s1, c1);
			s1.idle_elapsed_ms = 1700u;		/* idle frame 2 (closed-eye smile + cyan ring) */
			stage_ui_render_canvas(&s1, c2);
			CHECK(memcmp(c1, c2, (size_t)STAGE_UI_CANVAS_W * STAGE_UI_CANVAS_H * sizeof(*c1)) != 0);

			/* Holiday Setup: SECURITY vs POWER vs CAUTION vs DEFAULT all render distinct portraits. */
			s1.holiday_mode = 1;
			s1.edit.ui_holiday = 1;
			s1.focus = STAGE_UI_ITEM_SB;		/* SECURITY */
			stage_ui_render_canvas(&s1, c1);
			s1.focus = STAGE_UI_ITEM_UNLOCK;	/* POWER */
			stage_ui_render_canvas(&s1, c2);
			CHECK(memcmp(c1, c2, (size_t)STAGE_UI_CANVAS_W * STAGE_UI_CANVAS_H * sizeof(*c1)) != 0);

			s1.focus = STAGE_UI_ITEM_SAFE_BOOT;	/* CAUTION */
			stage_ui_render_canvas(&s1, c1);
			s1.focus = STAGE_UI_ITEM_ACPI;		/* DEFAULT */
			stage_ui_render_canvas(&s1, c2);
			CHECK(memcmp(c1, c2, (size_t)STAGE_UI_CANVAS_W * STAGE_UI_CANVAS_H * sizeof(*c1)) != 0);
		}
		free(c1);
		free(c2);
	}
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
	struct fake_cmos fc;
	struct stage_uma_hw uma_hw;
	struct stage_ui_hw_info hw;
	char path[1024];
	int ok = 1;

	if (out_dir == NULL || !out_dir[0]) return 0;
	canvas = malloc((size_t)STAGE_UI_CANVAS_W * STAGE_UI_CANVAS_H * sizeof(*canvas));
	if (canvas == NULL) return 0;

	/* Simulated qualified BC-250 P5.00 with 8 GB/8 GB CMOS + valid ESP backup. */
	fake_cmos_init(&fc, "$ABL", STAGE_UMA_VRAM_8GB);
	memcpy(fc.backup, fc.mem + STAGE_UMA_CMOS_FIRST_INDEX, STAGE_UMA_BLOCK_BYTES);
	fc.backup_exists = 1;
	uma_hw = make_uma_hw(&fc);
	memset(&hw, 0, sizeof(hw));
	hw.board_is_bc250 = 1;
	hw.bios_id = 5u;
	hw.cpu_threads = 16u;
	stage_uma_probe(&uma_hw, 1, 5u, &hw.uma);

	/* Frame 1: Loading Screen pan keyframes (1280x720, simulated BC-250 P5.00). */
	fake_gop_init(&gop, 1280u, 720u);
	stage_cfg_defaults(&saved);
	saved.sb_mode = STAGE_SB_ENFORCE;
	eff = saved;
	stage_ui_state_init(&st, &saved, &eff, &hw, 2500u);
	st.elapsed_ms = 0u;
	st.progress_permille = 0u;
	stage_ui_render_canvas(&st, canvas);
	(void)stage_ui_present(&gop.proto, canvas, NULL, 0u, 1);
	snprintf(path, sizeof(path), "%s/rendered-pan-1-feet.ppm", out_dir);
	if (!write_ppm(path, gop.fb, gop.w, gop.h)) ok = 0;

	st.elapsed_ms = 420u;
	st.progress_permille = 168u;
	stage_ui_render_canvas(&st, canvas);
	(void)stage_ui_present(&gop.proto, canvas, NULL, 0u, 1);
	snprintf(path, sizeof(path), "%s/rendered-pan-2-mid.ppm", out_dir);
	if (!write_ppm(path, gop.fb, gop.w, gop.h)) ok = 0;

	st.elapsed_ms = 2250u;
	st.progress_permille = 900u;
	stage_ui_render_canvas(&st, canvas);
	(void)stage_ui_present(&gop.proto, canvas, NULL, 0u, 1);
	snprintf(path, sizeof(path), "%s/rendered-loading.ppm", out_dir);
	if (!write_ppm(path, gop.fb, gop.w, gop.h)) ok = 0;

	/* Frame 2: Simulated BC-250 Setup (1280x720) focused on Memory Split: 4 GB / 12 GB + Caution pose! */
	stage_cfg_defaults(&saved);
	saved.sb_mode = STAGE_SB_ENFORCE;
	stage_ui_state_init(&st, &saved, &saved, &hw, 1500u);
	(void)stage_ui_handle_key(&st, EFI_SCAN_F10, 0);
	(void)stage_ui_handle_key(&st, EFI_SCAN_RIGHT, 0);	/* 8 GB -> 4 GB RAM / 12 GB VRAM -> CAUTION */
	stage_ui_render_canvas(&st, canvas);
	(void)stage_ui_present(&gop.proto, canvas, NULL, 0u, 1);
	snprintf(path, sizeof(path), "%s/rendered-setup-bc250-12gb.ppm", out_dir);
	if (!write_ppm(path, gop.fb, gop.w, gop.h)) ok = 0;

	/* Frame 3: CMOS Save & Restart confirmation modal (1280x720). */
	(void)stage_ui_handle_key(&st, EFI_SCAN_F4, 0);
	stage_ui_render_canvas(&st, canvas);
	(void)stage_ui_present(&gop.proto, canvas, NULL, 0u, 1);
	snprintf(path, sizeof(path), "%s/rendered-modal-cmos-save.ppm", out_dir);
	if (!write_ppm(path, gop.fb, gop.w, gop.h)) ok = 0;
	fake_gop_free(&gop);

	/* Frame 4: Simulated BC-250 P3.00 Setup at 1280x800 (8 GB / 8 GB + Power pose). */
	fake_gop_init(&gop, 1280u, 800u);
	hw.bios_id = 3u;
	stage_cfg_defaults(&saved);
	saved.sb_mode = STAGE_SB_ENFORCE;
	stage_ui_state_init(&st, &saved, &saved, &hw, 1500u);
	(void)stage_ui_handle_key(&st, EFI_SCAN_F10, 0);
	stage_ui_render_canvas(&st, canvas);
	(void)stage_ui_present(&gop.proto, canvas, NULL, 0u, 1);
	snprintf(path, sizeof(path), "%s/rendered-setup-1280x800.ppm", out_dir);
	if (!write_ppm(path, gop.fb, gop.w, gop.h)) ok = 0;
	fake_gop_free(&gop);

	free(canvas);
	return ok;
}

static int mem_split_row_pixels_differ(const EFI_GRAPHICS_OUTPUT_BLT_PIXEL *a,
				       const EFI_GRAPHICS_OUTPUT_BLT_PIXEL *b)
{
	unsigned y, x;
	for (y = 95u; y < 118u; y++) {
		for (x = 230u; x < 480u; x++) {
			const EFI_GRAPHICS_OUTPUT_BLT_PIXEL *pa = &a[(size_t)y * STAGE_UI_CANVAS_W + x];
			const EFI_GRAPHICS_OUTPUT_BLT_PIXEL *pb = &b[(size_t)y * STAGE_UI_CANVAS_W + x];
			if (pa->Red != pb->Red || pa->Green != pb->Green || pa->Blue != pb->Blue)
				return 1;
		}
	}
	return 0;
}

static void test_uma_unavailable_reasons_ui(void)
{
	struct stage_cfg base;
	struct stage_ui_state st;
	struct fake_cmos fc;
	struct stage_uma_hw uma_hw;
	struct stage_ui_hw_info hw;
	char label[32];
	const char *help;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL *c_not_bc250 = NULL;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL *c_unqual = NULL;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL *c_cmos_err = NULL;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL *c_no_abl = NULL;
	EFI_GRAPHICS_OUTPUT_BLT_PIXEL *c_vram_4096 = NULL;
	const size_t fb_bytes = (size_t)STAGE_UI_CANVAS_W * STAGE_UI_CANVAS_H * sizeof(*c_not_bc250);

	stage_cfg_defaults(&base);
	c_not_bc250 = malloc(fb_bytes);
	c_unqual = malloc(fb_bytes);
	c_cmos_err = malloc(fb_bytes);
	c_no_abl = malloc(fb_bytes);
	c_vram_4096 = malloc(fb_bytes);
	CHECK(c_not_bc250 != NULL && c_unqual != NULL && c_cmos_err != NULL &&
	      c_no_abl != NULL && c_vram_4096 != NULL);

	/* 1. Generic UEFI (NOT_BC250) -> "N/A (not BC-250)". */
	stage_ui_state_init(&st, &base, &base, NULL, 1500u);
	(void)stage_ui_handle_key(&st, EFI_SCAN_F10, 0);
	st.focus = STAGE_UI_ITEM_MEM_SPLIT;
	stage_ui_mem_split_label(&st, label, sizeof(label));
	CHECK(strcmp(label, "N/A (not BC-250)") == 0);
	help = stage_ui_setup_help_text(&st);
	CHECK(help != NULL && strstr(help, "non-BC-250") != NULL);
	if (c_not_bc250 != NULL) stage_ui_render_canvas(&st, c_not_bc250);

	/* 2. Real BC-250 with unverified BIOS (bios_id == 0) -> "N/A (BIOS unverified)". */
	fake_cmos_init(&fc, "$ABL", STAGE_UMA_VRAM_8GB);
	uma_hw = make_uma_hw(&fc);
	memset(&hw, 0, sizeof(hw));
	hw.board_is_bc250 = 1;
	hw.bios_id = 0u;
	hw.cpu_threads = 16u;
	stage_uma_probe(&uma_hw, 1, 0u, &hw.uma);
	CHECK(hw.uma.reason == STAGE_UMA_REASON_UNQUALIFIED_BIOS && fc.read_calls == 0u);
	stage_ui_state_init(&st, &base, &base, &hw, 1500u);
	(void)stage_ui_handle_key(&st, EFI_SCAN_F10, 0);
	st.focus = STAGE_UI_ITEM_MEM_SPLIT;
	stage_ui_mem_split_label(&st, label, sizeof(label));
	CHECK(strcmp(label, "N/A (BIOS unverified)") == 0);
	CHECK(strcmp(label, "N/A (not BC-250)") != 0);
	help = stage_ui_setup_help_text(&st);
	CHECK(help != NULL && strstr(help, "unverified") != NULL);
	if (c_unqual != NULL) stage_ui_render_canvas(&st, c_unqual);

	/* 3. Qualified BC-250 P3.00 with CMOS read failure -> "N/A (CMOS read err)". */
	fake_cmos_init(&fc, "$ABL", STAGE_UMA_VRAM_8GB);
	fc.fail_read_after = 2;
	uma_hw = make_uma_hw(&fc);
	memset(&hw, 0, sizeof(hw));
	hw.board_is_bc250 = 1;
	hw.bios_id = 3u;
	hw.cpu_threads = 16u;
	stage_uma_probe(&uma_hw, 1, 3u, &hw.uma);
	CHECK(hw.uma.reason == STAGE_UMA_REASON_CMOS_READ_FAIL);
	stage_ui_state_init(&st, &base, &base, &hw, 1500u);
	(void)stage_ui_handle_key(&st, EFI_SCAN_F10, 0);
	st.focus = STAGE_UI_ITEM_MEM_SPLIT;
	stage_ui_mem_split_label(&st, label, sizeof(label));
	CHECK(strcmp(label, "N/A (CMOS read err)") == 0);
	CHECK(strcmp(label, "N/A (not BC-250)") != 0);
	help = stage_ui_setup_help_text(&st);
	CHECK(help != NULL && strstr(help, "CMOS read") != NULL);
	if (c_cmos_err != NULL) stage_ui_render_canvas(&st, c_cmos_err);

	/* Also NO_CMOS_IO maps to "N/A (CMOS read err)". */
	stage_uma_probe(NULL, 1, 3u, &hw.uma);
	CHECK(hw.uma.reason == STAGE_UMA_REASON_NO_CMOS_IO);
	stage_ui_state_init(&st, &base, &base, &hw, 1500u);
	stage_ui_mem_split_label(&st, label, sizeof(label));
	CHECK(strcmp(label, "N/A (CMOS read err)") == 0);

	/* 4. Qualified BC-250 P3.00 with invalid/absent ABL CMOS block -> "N/A (no ABL block)". */
	fake_cmos_init(&fc, "NOPE", STAGE_UMA_VRAM_8GB);
	uma_hw = make_uma_hw(&fc);
	stage_uma_probe(&uma_hw, 1, 3u, &hw.uma);
	CHECK(hw.uma.reason == STAGE_UMA_REASON_INVALID_BLOCK);
	stage_ui_state_init(&st, &base, &base, &hw, 1500u);
	(void)stage_ui_handle_key(&st, EFI_SCAN_F10, 0);
	st.focus = STAGE_UI_ITEM_MEM_SPLIT;
	stage_ui_mem_split_label(&st, label, sizeof(label));
	CHECK(strcmp(label, "N/A (no ABL block)") == 0);
	CHECK(strcmp(label, "N/A (not BC-250)") != 0);
	help = stage_ui_setup_help_text(&st);
	CHECK(help != NULL && strstr(help, "ABL CMOS block") != NULL);
	if (c_no_abl != NULL) stage_ui_render_canvas(&st, c_no_abl);

	/* 5. Qualified BC-250 P3.00 with valid ABL block at 4096 MiB -> "N/A (4096 MB VRAM)". */
	fake_cmos_init(&fc, "$ABL", 4096u);
	uma_hw = make_uma_hw(&fc);
	stage_uma_probe(&uma_hw, 1, 3u, &hw.uma);
	CHECK(hw.uma.reason == STAGE_UMA_REASON_UNSUPPORTED_VRAM && hw.uma.observed_vram_mib == 4096u);
	stage_ui_state_init(&st, &base, &base, &hw, 1500u);
	(void)stage_ui_handle_key(&st, EFI_SCAN_F10, 0);
	st.focus = STAGE_UI_ITEM_MEM_SPLIT;
	stage_ui_mem_split_label(&st, label, sizeof(label));
	CHECK(strcmp(label, "N/A (4096 MB VRAM)") == 0);
	CHECK(strcmp(label, "N/A (not BC-250)") != 0);
	help = stage_ui_setup_help_text(&st);
	CHECK(help != NULL && strstr(help, "8 GB / 12 GB") != NULL);
	if (c_vram_4096 != NULL) stage_ui_render_canvas(&st, c_vram_4096);

	/* 6. UNSUPPORTED_VRAM with observed_vram_mib == 0 (defensive fallback) -> "N/A (custom VRAM)",
	 * while a 0 MiB CMOS block fails bc250_uma_validate -> INVALID_BLOCK ("N/A (no ABL block)"). */
	fake_cmos_init(&fc, "$ABL", 0u);
	uma_hw = make_uma_hw(&fc);
	stage_uma_probe(&uma_hw, 1, 3u, &hw.uma);
	CHECK(hw.uma.reason == STAGE_UMA_REASON_INVALID_BLOCK && hw.uma.observed_vram_mib == 0u);
	stage_ui_state_init(&st, &base, &base, &hw, 1500u);
	stage_ui_mem_split_label(&st, label, sizeof(label));
	CHECK(strcmp(label, "N/A (no ABL block)") == 0);

	hw.uma.reason = STAGE_UMA_REASON_UNSUPPORTED_VRAM;
	hw.uma.observed_vram_mib = 0u;
	stage_ui_state_init(&st, &base, &base, &hw, 1500u);
	stage_ui_mem_split_label(&st, label, sizeof(label));
	CHECK(strcmp(label, "N/A (custom VRAM)") == 0);
	CHECK(strcmp(label, "N/A (not BC-250)") != 0);

	/* Verify rendered Setup canvas Memory Split row is visually distinct from "N/A (not BC-250)" for every BC-250 reason. */
	if (c_not_bc250 != NULL && c_unqual != NULL && c_cmos_err != NULL &&
	    c_no_abl != NULL && c_vram_4096 != NULL) {
		CHECK(mem_split_row_pixels_differ(c_not_bc250, c_unqual) == 1);
		CHECK(mem_split_row_pixels_differ(c_not_bc250, c_cmos_err) == 1);
		CHECK(mem_split_row_pixels_differ(c_not_bc250, c_no_abl) == 1);
		CHECK(mem_split_row_pixels_differ(c_not_bc250, c_vram_4096) == 1);
		CHECK(mem_split_row_pixels_differ(c_no_abl, c_vram_4096) == 1);
		CHECK(mem_split_row_pixels_differ(c_cmos_err, c_no_abl) == 1);
	}

	free(c_not_bc250);
	free(c_unqual);
	free(c_cmos_err);
	free(c_no_abl);
	free(c_vram_4096);
}

unsigned stage_ui_tests(unsigned *check_count)
{
	test_rle_and_art();
	test_cfg();
	test_uma_cmos();
	test_uma_unavailable_reasons_ui();
	test_state_machine_and_poses();
	test_sessions_and_gop();
	*check_count = checks;
	return failures;
}
