/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* The identity of a volume. The contract is in volume.h. No C library. */
#include "volume.h"

/* A device path node is type, sub-type and length (two bytes, the length included) (UEFI 2.10, section 10.3). */
#define DP_END			0x7fu
#define DP_MEDIA		0x04u
#define DP_MEDIA_HARD_DRIVE	0x01u

/* A hard drive node is 42 bytes. From its start: the partition number (4), the first LBA (8), the size in blocks
 * (8), the signature (16), then MBRType and SignatureType (edk2, MdePkg/Include/Protocol/DevicePath.h,
 * HARDDRIVE_DEVICE_PATH). The two types come from the same header: SIGNATURE_TYPE_MBR puts the 32-bit signature
 * of the disk in the first 4 signature bytes, and SIGNATURE_TYPE_GUID makes the 16 bytes a partition GUID. The
 * nodes that the firmware of unit A builds have these values (Boot0005: GPT, types 2 and 2; the entry of the
 * stick: MBR, types 1 and 1; read on 2026-11-24). */
#define HD_BYTES		42u
#define HD_NUMBER		4u
#define HD_START		8u
#define HD_SIGNATURE		24u
#define HD_MBR_TYPE		40u
#define HD_SIGNATURE_TYPE	41u
#define HD_MBR_TYPE_PCAT	0x01u
#define HD_MBR_TYPE_GPT		0x02u
#define HD_SIGNATURE_MBR	0x01u
#define HD_SIGNATURE_GUID	0x02u

/* A path of a volume has fewer than ten nodes. The count stops a path without a sound end node. */
#define DP_NODES_MAX		64u

static void zero(unsigned char *p, size_t bytes)
{
	size_t i;
	for (i = 0; i < bytes; i++) p[i] = 0;
}

static void copy(unsigned char *to, const unsigned char *from, size_t bytes)
{
	size_t i;
	for (i = 0; i < bytes; i++) to[i] = from[i];
}

static void put(unsigned char *p, unsigned long long v, unsigned bytes)
{
	unsigned i;
	for (i = 0; i < bytes; i++) p[i] = (unsigned char)(v >> (8u * i));
}

static unsigned long long get(const unsigned char *p, unsigned bytes)
{
	unsigned long long v = 0;
	unsigned i;
	for (i = bytes; i-- > 0u;) v = (v << 8) | p[i];
	return v;
}

/* Reads one hard drive node. Returns 1 when the node names a partition of a known layout. */
static int read_hard_drive(const unsigned char *node, unsigned length, struct bc250_volume *v)
{
	if (length < HD_BYTES) return 0;
	if (node[HD_MBR_TYPE] == HD_MBR_TYPE_GPT && node[HD_SIGNATURE_TYPE] == HD_SIGNATURE_GUID) {
		zero((unsigned char *)v, sizeof(*v));
		v->kind = BC250_VOLUME_GPT;
		copy(v->guid, node + HD_SIGNATURE, 16);
		return 1;
	}
	if (node[HD_MBR_TYPE] == HD_MBR_TYPE_PCAT && node[HD_SIGNATURE_TYPE] == HD_SIGNATURE_MBR) {
		zero((unsigned char *)v, sizeof(*v));
		v->kind = BC250_VOLUME_MBR;
		copy(v->signature, node + HD_SIGNATURE, 4);
		v->start_lba = get(node + HD_START, 8);
		v->number = (unsigned)get(node + HD_NUMBER, 4);
		return 1;
	}
	return 0;
}

int bc250_volume_from_device_path(const unsigned char *path, size_t bytes, struct bc250_volume *out)
{
	size_t at = 0;
	unsigned nodes, length;
	struct bc250_volume v;

	if (out == NULL) return 0;
	zero((unsigned char *)out, sizeof(*out));
	if (path == NULL) return 0;
	zero((unsigned char *)&v, sizeof(v));
	for (nodes = 0; nodes < DP_NODES_MAX && at + 4u <= bytes; nodes++) {
		length = path[at + 2] | ((unsigned)path[at + 3] << 8);
		/* A length below 4, or one beyond the bytes that the caller named, ends the path: nothing more is known. */
		if (length < 4u || length > bytes - at) break;
		if (path[at] == DP_END) break;
		if (path[at] == DP_MEDIA && path[at + 1] == DP_MEDIA_HARD_DRIVE) {
			/* A node of a layout that this code does not know leaves the volume as it was. */
			(void)read_hard_drive(path + at, length, &v);
		}
		at += length;
	}
	*out = v;
	return v.kind != BC250_VOLUME_NONE;
}

void bc250_volume_pack(const struct bc250_volume *v, unsigned char out[16])
{
	zero(out, 16);
	if (v == NULL || v->kind == BC250_VOLUME_NONE) return;
	if (v->kind == BC250_VOLUME_GPT) {
		copy(out, v->guid, 16);
	} else if (v->kind == BC250_VOLUME_MBR) {
		copy(out, v->signature, 4);
		put(out + 4, v->start_lba, 8);
		put(out + 12, v->number, 4);
	}
}

void bc250_volume_unpack(int mbr, const unsigned char in[16], struct bc250_volume *out)
{
	unsigned char any = 0;
	unsigned i;

	if (out == NULL) return;
	zero((unsigned char *)out, sizeof(*out));
	if (in == NULL) return;
	if (mbr) {
		out->kind = BC250_VOLUME_MBR;
		copy(out->signature, in, 4);
		out->start_lba = get(in + 4, 8);
		out->number = (unsigned)get(in + 12, 4);
		return;
	}
	for (i = 0; i < 16; i++) any |= (unsigned char)(in[i] != 0);
	if (!any) return;
	out->kind = BC250_VOLUME_GPT;
	copy(out->guid, in, 16);
}

int bc250_volume_equal(const struct bc250_volume *a, const struct bc250_volume *b)
{
	unsigned char d = 0;
	size_t i;

	if (a == NULL || b == NULL || a->kind != b->kind || a->kind == BC250_VOLUME_NONE) return 0;
	if (a->kind == BC250_VOLUME_GPT) {
		for (i = 0; i < 16; i++) d |= (unsigned char)(a->guid[i] ^ b->guid[i]);
		return d == 0;
	}
	if (a->kind == BC250_VOLUME_MBR) {
		for (i = 0; i < 4; i++) d |= (unsigned char)(a->signature[i] ^ b->signature[i]);
		return d == 0 && a->start_lba == b->start_lba && a->number == b->number;
	}
	return 0;
}

static char hex_digit(unsigned v)
{
	return (char)(v < 10u ? '0' + v : 'a' + (v - 10u));
}

/* Each of the four puts one part at the end of the text and keeps the text terminated. A part that does not fit
 * is left out. */
static void put_char(char *out, size_t *used, size_t cap, char c)
{
	if (*used + 2u > cap) return;
	out[(*used)++] = c;
	out[*used] = 0;
}

static void put_byte(char *out, size_t *used, size_t cap, unsigned char b)
{
	if (*used + 3u > cap) return;
	out[(*used)++] = hex_digit(b >> 4);
	out[(*used)++] = hex_digit(b & 15u);
	out[*used] = 0;
}

static void put_text(char *out, size_t *used, size_t cap, const char *s)
{
	while (*s != 0 && *used + 2u <= cap) out[(*used)++] = *s++;
	out[*used] = 0;
}

static void put_decimal(char *out, size_t *used, size_t cap, unsigned long long v)
{
	char digits[20];
	unsigned n = 0, i;
	do {
		digits[n++] = (char)('0' + (unsigned)(v % 10u));
		v /= 10u;
	} while (v != 0);
	for (i = 0; i < n && *used + 2u <= cap; i++) out[(*used)++] = digits[n - 1u - i];
	out[*used] = 0;
}

void bc250_volume_text(const struct bc250_volume *v, char *out, size_t cap)
{
	size_t used = 0;
	unsigned i, field, k;

	if (out == NULL || cap == 0) return;
	out[0] = 0;
	if (v == NULL || v->kind == BC250_VOLUME_NONE) {
		put_text(out, &used, cap, "no partition of a known layout");
		return;
	}
	if (v->kind == BC250_VOLUME_GPT) {
		/* The text form of a GUID (8-4-4-4-12). The first three fields are little-endian numbers. */
		static const unsigned char field_start[3] = { 0, 4, 6 };
		static const unsigned char field_bytes[3] = { 4, 2, 2 };
		put_text(out, &used, cap, "GPT partition, GUID ");
		for (field = 0; field < 3; field++) {
			for (k = 0; k < field_bytes[field]; k++)
				put_byte(out, &used, cap, v->guid[field_start[field] + field_bytes[field] - 1u - k]);
			put_char(out, &used, cap, '-');
		}
		for (i = 8; i < 10; i++) put_byte(out, &used, cap, v->guid[i]);
		put_char(out, &used, cap, '-');
		for (i = 10; i < 16; i++) put_byte(out, &used, cap, v->guid[i]);
		return;
	}
	put_text(out, &used, cap, "MBR partition ");
	put_decimal(out, &used, cap, v->number);
	put_text(out, &used, cap, " at LBA ");
	put_decimal(out, &used, cap, v->start_lba);
	put_text(out, &used, cap, ", disk signature ");
	for (i = 0; i < 4; i++) put_byte(out, &used, cap, v->signature[i]);
}
