/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Host test of the identity of a volume (volume.h). Part one is pure code: the parser of a device path, the bytes
 * of the handoff record, the comparison and the text. Part two is Windows: for every volume that Windows of this
 * computer names, the identity that Windows gives leads back to the same volume. The second part only reads. The
 * handles open with no access right.
 */
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include <windows.h>
#include "volume_win32.h"

static int failures;
static int checks;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

/* ---- device paths ---------------------------------------------------------------------------------------- */

enum { DP_HARDWARE_PCI = 0x01, DP_ACPI = 0x02, DP_MESSAGING_USB = 0x03, DP_MEDIA = 0x04, DP_END = 0x7F };
enum { DP_PCI = 0x01, DP_HARD_DRIVE = 0x01, DP_USB = 0x05, DP_END_ENTIRE = 0xFF };

/* 1024 bytes hold the longest path of this test: 70 nodes of ten bytes, and the volume after them. */
static unsigned char path[1024];
static size_t path_bytes;

static void begin_path(void)
{
	path_bytes = 0;
	memset(path, 0, sizeof(path));
}

/* Adds one node: type, sub-type, length (the four bytes included), then the body. */
static void add_node(unsigned type, unsigned sub, const unsigned char *body, size_t body_bytes)
{
	path[path_bytes++] = (unsigned char)type;
	path[path_bytes++] = (unsigned char)sub;
	path[path_bytes++] = (unsigned char)(body_bytes + 4u);
	path[path_bytes++] = 0;
	if (body_bytes) memcpy(path + path_bytes, body, body_bytes);
	path_bytes += body_bytes;
}

static void add_end(void)
{
	add_node(DP_END, DP_END_ENTIRE, NULL, 0);
}

static void add_pci(void)
{
	static const unsigned char body[6] = { 0, 0x12, 2, 0, 0, 0 };
	add_node(DP_HARDWARE_PCI, DP_PCI, body, sizeof(body));
}

/* A hard drive node: number (4), first LBA (8), size (8), signature (16), MBRType, SignatureType. body_bytes is
 * 38 for a whole node of 42 bytes, and less for a node that a firmware cut short. */
static void add_hard_drive(unsigned number, unsigned long long start, const unsigned char *signature, unsigned mbr_type,
			   unsigned signature_type, size_t body_bytes)
{
	unsigned char body[38];
	unsigned i;

	memset(body, 0, sizeof(body));
	body[0] = (unsigned char)number;
	for (i = 0; i < 8u; i++) body[4 + i] = (unsigned char)(start >> (8u * i));
	body[12] = 1;			/* the size in blocks */
	if (signature) memcpy(body + 20, signature, 16);
	body[36] = (unsigned char)mbr_type;
	body[37] = (unsigned char)signature_type;
	add_node(DP_MEDIA, DP_HARD_DRIVE, body, body_bytes);
}

/* The bytes of a GUID in the order of the device path. The first three fields are little-endian numbers, so its
 * text form is not the hex of these bytes in their order. */
static const unsigned char guid[16] = { 0xE4, 0x64, 0xF7, 0xED, 0xB1, 0xC4, 0xCD, 0x42, 0x80, 0x03, 0xD9, 0x0E, 0x32, 0x57, 0xD4, 0x8D };
static const char guid_text[] = "GPT partition, GUID edf764e4-c4b1-42cd-8003-d90e3257d48d";
static const unsigned char disk_signature[16] = { 0x78, 0x56, 0x34, 0x12 };

static void test_device_path(void)
{
	struct bc250_volume v;
	char text[96];
	unsigned i;

	/* No path, no output, or no bytes: no volume, and an output that gets no identity reads as no volume. */
	memset(&v, 0x5A, sizeof(v));
	CHECK(bc250_volume_from_device_path(NULL, 16, &v) == 0 && v.kind == BC250_VOLUME_NONE);
	CHECK(bc250_volume_from_device_path(path, 0, &v) == 0 && v.kind == BC250_VOLUME_NONE);
	CHECK(bc250_volume_from_device_path(path, 16, NULL) == 0);

	/* An empty path names no volume. */
	begin_path();
	add_end();
	CHECK(bc250_volume_from_device_path(path, path_bytes, &v) == 0 && v.kind == BC250_VOLUME_NONE);
	bc250_volume_text(&v, text, sizeof(text));
	CHECK(!strcmp(text, "no partition of a known layout"));

	/* A GPT partition behind the nodes of its controller. */
	begin_path();
	add_pci();
	add_node(DP_MESSAGING_USB, DP_USB, disk_signature, 2);
	add_hard_drive(2, 0x1000ull, guid, 2, 2, 38);
	add_end();
	CHECK(bc250_volume_from_device_path(path, path_bytes, &v) == 1 && v.kind == BC250_VOLUME_GPT);
	CHECK(!memcmp(v.guid, guid, 16) && v.start_lba == 0 && v.number == 0);
	bc250_volume_text(&v, text, sizeof(text));
	CHECK(!strcmp(text, guid_text));

	/* An MBR partition: the node of the stick of unit A (partition 1 at LBA 2048, types 1 and 1). */
	begin_path();
	add_pci();
	add_hard_drive(1, 2048ull, disk_signature, 1, 1, 38);
	add_end();
	CHECK(bc250_volume_from_device_path(path, path_bytes, &v) == 1 && v.kind == BC250_VOLUME_MBR);
	CHECK(!memcmp(v.signature, disk_signature, 4) && v.start_lba == 2048ull && v.number == 1u);
	bc250_volume_text(&v, text, sizeof(text));
	CHECK(!strcmp(text, "MBR partition 1 at LBA 2048, disk signature 78563412"));

	/* A logical partition of an MBR disk: the hard drive node of the extended partition comes first, and the
	 * second one is the volume. */
	begin_path();
	add_hard_drive(4, 0x100000ull, disk_signature, 1, 1, 38);
	add_hard_drive(6, 0x100800ull, disk_signature, 1, 1, 38);
	add_end();
	CHECK(bc250_volume_from_device_path(path, path_bytes, &v) == 1 && v.kind == BC250_VOLUME_MBR);
	CHECK(v.start_lba == 0x100800ull && v.number == 6u);

	/* A GPT node followed by an MBR node clears the GPT fields before filling the MBR identity. */
	begin_path();
	add_hard_drive(2, 0x1000ull, guid, 2, 2, 38);
	add_hard_drive(1, 2048ull, disk_signature, 1, 1, 38);
	add_end();
	CHECK(bc250_volume_from_device_path(path, path_bytes, &v) == 1 && v.kind == BC250_VOLUME_MBR);
	CHECK(!memcmp(v.signature, disk_signature, 4) && v.start_lba == 2048ull && v.number == 1u);
	for (i = 0; i < 16u; i++) CHECK(v.guid[i] == 0);

	/* A known node followed by a node of another kind keeps the known one. */
	begin_path();
	add_hard_drive(4, 0x100000ull, disk_signature, 1, 1, 38);
	add_hard_drive(6, 0x100800ull, disk_signature, 1, 1, 38);
	add_hard_drive(1, 0ull, guid, 0, 2, 38);
	add_end();
	CHECK(bc250_volume_from_device_path(path, path_bytes, &v) == 1 && v.kind == BC250_VOLUME_MBR);
	CHECK(v.start_lba == 0x100800ull && v.number == 6u);

	/* 16 signature bytes on a node that is not of a GPT (a CD-ROM in edk2) name no partition. */
	begin_path();
	add_hard_drive(1, 0ull, guid, 0, 2, 38);
	add_end();
	CHECK(bc250_volume_from_device_path(path, path_bytes, &v) == 0 && v.kind == BC250_VOLUME_NONE);

	/* An MBR node without a signature (a whole disk) names no partition. */
	begin_path();
	add_hard_drive(0, 0ull, NULL, 1, 0, 38);
	add_end();
	CHECK(bc250_volume_from_device_path(path, path_bytes, &v) == 0 && v.kind == BC250_VOLUME_NONE);

	/* The two types must agree: each pair of different layouts names no partition. */
	begin_path();
	add_hard_drive(1, 2048ull, disk_signature, 1, 2, 38);
	add_end();
	CHECK(bc250_volume_from_device_path(path, path_bytes, &v) == 0);
	begin_path();
	add_hard_drive(1, 2048ull, disk_signature, 2, 1, 38);
	add_end();
	CHECK(bc250_volume_from_device_path(path, path_bytes, &v) == 0);

	/* A hard drive node that a firmware cut short names no partition. */
	begin_path();
	add_hard_drive(2, 0x1000ull, guid, 2, 2, 37);
	add_end();
	CHECK(bc250_volume_from_device_path(path, path_bytes, &v) == 0 && v.kind == BC250_VOLUME_NONE);

	/* The bytes that the caller names end inside the node: nothing is read beyond them. */
	begin_path();
	add_pci();
	add_hard_drive(2, 0x1000ull, guid, 2, 2, 38);
	add_end();
	CHECK(bc250_volume_from_device_path(path, 13, &v) == 0 && v.kind == BC250_VOLUME_NONE);

	/* A length below four ends the path. */
	begin_path();
	path[path_bytes++] = DP_MEDIA;
	path[path_bytes++] = DP_HARD_DRIVE;
	path[path_bytes++] = 0;
	path[path_bytes++] = 0;
	add_hard_drive(2, 0x1000ull, guid, 2, 2, 38);
	CHECK(bc250_volume_from_device_path(path, path_bytes, &v) == 0 && v.kind == BC250_VOLUME_NONE);

	/* A path without an end node gives what the bytes that the caller names hold. */
	begin_path();
	add_pci();
	add_hard_drive(2, 0x1000ull, guid, 2, 2, 38);
	CHECK(bc250_volume_from_device_path(path, path_bytes, &v) == 1 && v.kind == BC250_VOLUME_GPT);

	/* A path of nothing but nodes ends the search after a bounded count of them. */
	begin_path();
	for (i = 0; i < 70u; i++) add_pci();
	add_hard_drive(2, 0x1000ull, guid, 2, 2, 38);
	CHECK(bc250_volume_from_device_path(path, path_bytes, &v) == 0 && v.kind == BC250_VOLUME_NONE);
}

/* ---- the bytes of the handoff record --------------------------------------------------------------------- */

static void test_record(void)
{
	static const unsigned char zeros[16] = { 0 };
	struct bc250_volume v, back;
	unsigned char bytes[16];
	char small[1], text[96];

	memset(&v, 0, sizeof(v));

	/* A volume of no layout packs to 16 zero bytes, and so does no volume at all. The bytes come back as no
	 * volume when the record does not set the MBR flag. */
	v.kind = BC250_VOLUME_NONE;
	bc250_volume_pack(&v, bytes);
	CHECK(!memcmp(bytes, zeros, 16));
	bc250_volume_pack(NULL, bytes);
	CHECK(!memcmp(bytes, zeros, 16));
	memset(&back, 0x5A, sizeof(back));
	bc250_volume_unpack(0, bytes, &back);
	CHECK(back.kind == BC250_VOLUME_NONE && !bc250_volume_equal(&v, &back));

	/* A GPT partition: the GUID is the record. Without the MBR flag it comes back as a GPT partition. */
	v.kind = BC250_VOLUME_GPT;
	memcpy(v.guid, guid, 16);
	bc250_volume_pack(&v, bytes);
	CHECK(!memcmp(bytes, guid, 16));
	bc250_volume_unpack(0, bytes, &back);
	CHECK(back.kind == BC250_VOLUME_GPT && bc250_volume_equal(&v, &back));

	/* An MBR partition: signature (4), first LBA (8), number (4). With the flag it comes back. */
	memset(&v, 0, sizeof(v));
	v.kind = BC250_VOLUME_MBR;
	memcpy(v.signature, disk_signature, 4);
	v.start_lba = 0x1122334455667788ull;
	v.number = 7;
	bc250_volume_pack(&v, bytes);
	CHECK(bytes[0] == 0x78 && bytes[3] == 0x12 && bytes[4] == 0x88 && bytes[11] == 0x11);
	CHECK(bytes[12] == 7 && bytes[13] == 0 && bytes[15] == 0);
	bc250_volume_unpack(1, bytes, &back);
	CHECK(back.kind == BC250_VOLUME_MBR && bc250_volume_equal(&v, &back));

	/* The same bytes read without the flag are a GUID: another volume. */
	bc250_volume_unpack(0, bytes, &back);
	CHECK(back.kind == BC250_VOLUME_GPT && !bc250_volume_equal(&v, &back));

	/* Two equal MBR volumes ignore any unused guid[] bytes. */
	{
		struct bc250_volume a = v, b = v;
		memset(a.guid, 0xA5, sizeof(a.guid));
		memset(b.guid, 0x3C, sizeof(b.guid));
		CHECK(bc250_volume_equal(&a, &b) == 1);
	}

	/* One field different is another volume, and two volumes of no layout are never equal. */
	back = v;
	back.number = 8;
	CHECK(!bc250_volume_equal(&v, &back));
	back = v;
	back.start_lba--;
	CHECK(!bc250_volume_equal(&v, &back));
	back = v;
	back.signature[1] ^= 1;
	CHECK(!bc250_volume_equal(&v, &back));
	CHECK(!bc250_volume_equal(&v, NULL) && !bc250_volume_equal(NULL, &v));
	memset(&back, 0, sizeof(back));
	CHECK(back.kind == BC250_VOLUME_NONE && !bc250_volume_equal(&back, &back));

	/* No input is no volume. */
	memset(&back, 0x5A, sizeof(back));
	bc250_volume_unpack(1, NULL, &back);
	CHECK(back.kind == BC250_VOLUME_NONE);
	bc250_volume_unpack(1, bytes, NULL);

	/* The text: a buffer of no room gets nothing written, a buffer of one character only the end, and a text
	 * that does not fit into 16 bytes ends inside the buffer. The text of a GPT partition is 67 characters. */
	small[0] = 'x';
	bc250_volume_text(&v, small, 0);
	CHECK(small[0] == 'x');
	bc250_volume_text(&v, small, 1);
	CHECK(small[0] == 0);
	memset(bytes, 0xAA, sizeof(bytes));
	bc250_volume_text(&v, (char *)bytes, sizeof(bytes));
	CHECK(bytes[sizeof(bytes) - 1u] == 0);
	memset(bytes, 0xAA, sizeof(bytes));
	bc250_volume_text(&v, (char *)bytes, sizeof(bytes));
	CHECK(bytes[sizeof(bytes) - 1u] == 0);
	bc250_volume_text(NULL, text, sizeof(text));
	CHECK(!strcmp(text, "no partition of a known layout"));
}

/* ---- Windows ---------------------------------------------------------------------------------------------- */

static int last_char_is_slash(const wchar_t *name)
{
	size_t n = wcslen(name);
	return n != 0 && name[n - 1u] == L'\\';
}

/* Every volume of this computer: the identity that Windows gives leads back to the same volume name. Returns 1
 * when Windows named no volume at all, which makes the checks below meaningless. */
static int test_windows_round_trip(unsigned *identified, unsigned *mbr)
{
	wchar_t name[MAX_PATH], again[MAX_PATH];
	struct bc250_volume v;
	HANDLE find;
	unsigned named = 0, found = 0;

	*identified = 0;
	*mbr = 0;
	find = FindFirstVolumeW(name, MAX_PATH);
	if (find == INVALID_HANDLE_VALUE) {
		printf("SKIP the Windows part: FindFirstVolume failed (%lu)\n", GetLastError());
		return 1;
	}
	do {
		if (!last_char_is_slash(name)) continue;
		named++;
		if (!bc250_volume_of(name, &v)) continue;
		(*identified)++;
		if (v.kind == BC250_VOLUME_MBR) (*mbr)++;
		again[0] = 0;
		if (bc250_volume_locate(&v, again, MAX_PATH) && !wcscmp(again, name)) found++;
	} while (FindNextVolumeW(find, name, MAX_PATH));
	FindVolumeClose(find);
	printf("Windows volumes: %u named, %u with an identity (%u of them MBR), %u found again\n", named, *identified, *mbr,
	       found);
	CHECK(named > 0 && found == *identified);
	return named == 0;
}

static void test_windows(void)
{
	wchar_t name[MAX_PATH], again[MAX_PATH];
	struct bc250_volume v;
	HANDLE find;
	unsigned identified, mbr;

	if (test_windows_round_trip(&identified, &mbr)) return;

	/* A search for a volume of no known layout finds none. */
	memset(&v, 0, sizeof(v));
	again[0] = L'x';
	CHECK(bc250_volume_locate(&v, again, MAX_PATH) == 0 && again[0] == 0);
	CHECK(bc250_volume_locate(NULL, again, MAX_PATH) == 0);

	/* The first volume with an identity: a name that is empty names none, a buffer that is too short gets only
	 * the end of a string, and a search of it with room finds a volume. */
	find = FindFirstVolumeW(name, MAX_PATH);
	if (find == INVALID_HANDLE_VALUE) return;
	memset(&v, 0, sizeof(v));
	do {
		if (last_char_is_slash(name) && bc250_volume_of(name, &v)) break;
	} while (FindNextVolumeW(find, name, MAX_PATH));
	FindVolumeClose(find);
	if (v.kind == BC250_VOLUME_NONE) return;
	CHECK(bc250_volume_of(L"", &v) == 0);
	again[0] = L'x';
	CHECK(bc250_volume_locate(&v, again, 1) == 0 && again[0] == 0);
	CHECK(bc250_volume_locate(&v, NULL, MAX_PATH) == 0);
}

int main(void)
{
	test_device_path();
	test_record();
	test_windows();
	printf("volume_test: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}
