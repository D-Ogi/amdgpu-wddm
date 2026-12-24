/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * The identity of a volume as Windows gives it, and the search of a volume by its identity (volume.h). This is
 * the Windows side of the contract, for the TPM core and for the library of the installer.
 *
 * Every handle opens with no access right: the reads below need none. The identity comes from the same data that
 * the firmware puts in the device path. For an MBR partition, the disk signature is not in the data of the
 * partition: it is read from the layout of the disk that holds the volume.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <wchar.h>
#include "volume_win32.h"

/* The layout of a disk: the header and one entry per partition. The buffer holds some hundred entries. */
#define LAYOUT_BYTES	16384u

/* A volume name ends with a backslash. The device opens without it. */
static HANDLE open_volume(const wchar_t *name)
{
	wchar_t device[MAX_PATH];
	size_t n = 0;

	while (name[n] != 0 && n < MAX_PATH - 1u) {
		device[n] = name[n];
		n++;
	}
	device[n] = 0;
	if (n == 0) return INVALID_HANDLE_VALUE;
	if (device[n - 1u] == L'\\') device[n - 1u] = 0;
	return CreateFileW(device, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
}

/* The 32-bit signature of the MBR disk that holds the volume, into out. Returns 1 when it was read. */
static int disk_signature(HANDLE volume, unsigned char out[4])
{
	STORAGE_DEVICE_NUMBER number;
	DRIVE_LAYOUT_INFORMATION_EX *layout;
	unsigned char buffer[LAYOUT_BYTES] = { 0 };
	wchar_t disk[MAX_PATH];
	DWORD got = 0;
	HANDLE handle;
	int ok;

	if (!DeviceIoControl(volume, IOCTL_STORAGE_GET_DEVICE_NUMBER, NULL, 0, &number, sizeof(number), &got, NULL) ||
	    got < sizeof(number))
		return 0;
	if (_snwprintf(disk, MAX_PATH, L"\\\\.\\PhysicalDrive%u", (unsigned)number.DeviceNumber) <= 0) return 0;
	disk[MAX_PATH - 1u] = 0;
	handle = CreateFileW(disk, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
	if (handle == INVALID_HANDLE_VALUE) return 0;
	layout = (DRIVE_LAYOUT_INFORMATION_EX *)buffer;
	ok = DeviceIoControl(handle, IOCTL_DISK_GET_DRIVE_LAYOUT_EX, NULL, 0, buffer, sizeof(buffer), &got, NULL) &&
	     got >= sizeof(DRIVE_LAYOUT_INFORMATION_EX) && layout->PartitionStyle == PARTITION_STYLE_MBR;
	if (ok) CopyMemory(out, &layout->Mbr.Signature, 4);
	SecureZeroMemory(buffer, sizeof(buffer));
	CloseHandle(handle);
	return ok;
}

/* The identity of the volume that an open handle names. Returns 1 when the volume is a GPT partition or an MBR
 * partition of this disk set, 0 when it is of another kind or does not answer. */
static int identify(HANDLE volume, struct bc250_volume *out)
{
	PARTITION_INFORMATION_EX info;
	DISK_GEOMETRY_EX geometry;
	DWORD got = 0;

	ZeroMemory(out, sizeof(*out));
	if (!DeviceIoControl(volume, IOCTL_DISK_GET_PARTITION_INFO_EX, NULL, 0, &info, sizeof(info), &got, NULL) ||
	    got < sizeof(info))
		return 0;
	if (info.PartitionStyle == PARTITION_STYLE_GPT) {
		out->kind = BC250_VOLUME_GPT;
		CopyMemory(out->guid, &info.Gpt.PartitionId, 16);
		return 1;
	}
	if (info.PartitionStyle != PARTITION_STYLE_MBR || info.PartitionNumber == 0) return 0;
	if (!DeviceIoControl(volume, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, NULL, 0, &geometry, sizeof(geometry), &got, NULL) ||
	    got < sizeof(DISK_GEOMETRY) || geometry.Geometry.BytesPerSector == 0)
		return 0;
	/* The firmware counts blocks. An offset that is not a whole number of blocks is not a partition start. */
	if ((unsigned long long)info.StartingOffset.QuadPart % geometry.Geometry.BytesPerSector != 0) return 0;
	out->kind = BC250_VOLUME_MBR;
	out->number = info.PartitionNumber;
	out->start_lba = (unsigned long long)info.StartingOffset.QuadPart / geometry.Geometry.BytesPerSector;
	if (!disk_signature(volume, out->signature)) {
		ZeroMemory(out, sizeof(*out));
		return 0;
	}
	return 1;
}

int bc250_volume_of(const wchar_t *name, struct bc250_volume *out)
{
	HANDLE volume = open_volume(name);
	int ok;

	if (volume == INVALID_HANDLE_VALUE) return 0;
	ok = identify(volume, out);
	CloseHandle(volume);
	return ok;
}

int bc250_volume_locate(const struct bc250_volume *v, wchar_t *out, size_t cap)
{
	wchar_t name[MAX_PATH];
	HANDLE find, volume;
	int found = 0;
	size_t n;

	/* A buffer that gets no name reads as an empty name, whatever the identity is. */
	if (out == NULL || cap == 0) return 0;
	out[0] = 0;
	if (v == NULL || v->kind == BC250_VOLUME_NONE) return 0;
	find = FindFirstVolumeW(name, MAX_PATH);
	if (find == INVALID_HANDLE_VALUE) return 0;
	do {
		struct bc250_volume seen;
		n = wcslen(name);
		if (n == 0 || name[n - 1u] != L'\\') continue;
		volume = open_volume(name);
		if (volume == INVALID_HANDLE_VALUE) continue;
		if (identify(volume, &seen) && bc250_volume_equal(v, &seen) && n < cap) {
			CopyMemory(out, name, (n + 1u) * sizeof(wchar_t));
			found = 1;
		}
		CloseHandle(volume);
	} while (!found && FindNextVolumeW(find, name, MAX_PATH));
	FindVolumeClose(find);
	return found;
}
