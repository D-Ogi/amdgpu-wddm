/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM */
/* The protected, handle-relative store for the user-mode TPM state. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "state_store.h"

#define TPM_OBJ_CASE_INSENSITIVE		0x00000040u
#define TPM_FILE_DIRECTORY_FILE		0x00000001u
#define TPM_FILE_WRITE_THROUGH		0x00000002u
#define TPM_FILE_SYNCHRONOUS_IO_NONALERT	0x00000020u
#define TPM_FILE_NON_DIRECTORY_FILE	0x00000040u
#define TPM_FILE_OPEN_REPARSE_POINT	0x00200000u
#define TPM_FILE_OPEN			1u
#define TPM_FILE_OPEN_IF		3u
#define TPM_FILE_OVERWRITE_IF		5u
#define TPM_FILE_CREATED		2u
#define TPM_FILE_RENAME_CLASS	10u
#define TPM_FILE_DISPOSITION_CLASS 13u

typedef LONG TPM_NTSTATUS;
typedef struct tpm_unicode_string {
	USHORT Length;
	USHORT MaximumLength;
	PWSTR Buffer;
} TPM_UNICODE_STRING;
typedef struct tpm_object_attributes {
	ULONG Length;
	HANDLE RootDirectory;
	TPM_UNICODE_STRING *ObjectName;
	ULONG Attributes;
	PVOID SecurityDescriptor;
	PVOID SecurityQualityOfService;
} TPM_OBJECT_ATTRIBUTES;
typedef struct tpm_io_status_block {
	union {
		TPM_NTSTATUS Status;
		PVOID Pointer;
	};
	ULONG_PTR Information;
} TPM_IO_STATUS_BLOCK;
typedef struct tpm_file_rename_information {
	BOOLEAN ReplaceIfExists;
	HANDLE RootDirectory;
	ULONG FileNameLength;
	WCHAR FileName[1];
} TPM_FILE_RENAME_INFORMATION;
typedef struct tpm_file_disposition_information {
	BOOLEAN DeleteFile;
} TPM_FILE_DISPOSITION_INFORMATION;

#ifndef TPM_STATE_STORE_TEST
__declspec(dllimport) TPM_NTSTATUS NTAPI NtCreateFile(PHANDLE, ACCESS_MASK, TPM_OBJECT_ATTRIBUTES *,
	TPM_IO_STATUS_BLOCK *, PLARGE_INTEGER, ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);
__declspec(dllimport) TPM_NTSTATUS NTAPI NtSetInformationFile(HANDLE, TPM_IO_STATUS_BLOCK *, PVOID, ULONG, ULONG);
__declspec(dllimport) ULONG NTAPI RtlNtStatusToDosError(TPM_NTSTATUS);
#endif
#ifndef TPM_STATE_NT_CREATE_FILE
#define TPM_STATE_NT_CREATE_FILE NtCreateFile
#endif
#ifndef TPM_STATE_NT_SET_INFORMATION_FILE
#define TPM_STATE_NT_SET_INFORMATION_FILE NtSetInformationFile
#endif
#ifndef TPM_STATE_NT_ERROR
#define TPM_STATE_NT_ERROR RtlNtStatusToDosError
#endif

static int nt_success(TPM_NTSTATUS status) { return status >= 0; }

static DWORD directory_shape(HANDLE directory)
{
	FILE_ATTRIBUTE_TAG_INFO tag;
	if (!GetFileInformationByHandleEx(directory, FileAttributeTagInfo, &tag, sizeof(tag))) return GetLastError();
	if (!(tag.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
		return ERROR_REPARSE_TAG_INVALID;
	return ERROR_SUCCESS;
}

static DWORD file_shape(HANDLE file)
{
	FILE_ATTRIBUTE_TAG_INFO tag;
	BY_HANDLE_FILE_INFORMATION info;
	if (!GetFileInformationByHandleEx(file, FileAttributeTagInfo, &tag, sizeof(tag))) return GetLastError();
	if ((tag.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0)
		return ERROR_REPARSE_TAG_INVALID;
	if (!GetFileInformationByHandle(file, &info)) return GetLastError();
	return info.nNumberOfLinks == 1 ? ERROR_SUCCESS : ERROR_INVALID_DATA;
}

/* The core runs as SYSTEM, but the default owner of what SYSTEM creates is the Administrators group: the directories
 * of each earlier release belong to that group. A standard user, and an administrator without elevation, cannot give
 * an object either of these owners. */
static BOOL trusted_owner(PSID owner)
{
	return owner != NULL && (IsWellKnownSid(owner, WinLocalSystemSid) || IsWellKnownSid(owner, WinBuiltinAdministratorsSid));
}

static DWORD exact_directory_security(HANDLE directory, PSECURITY_DESCRIPTOR expected)
{
	PSECURITY_DESCRIPTOR actual = NULL;
	PSID owner = NULL;
	PACL acl = NULL, expected_acl = NULL;
	SECURITY_DESCRIPTOR_CONTROL control;
	DWORD error, revision;
	BOOL defaulted, present;

	error = directory_shape(directory);
	if (error != ERROR_SUCCESS) return error;
	error = GetSecurityInfo(directory, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
		&owner, NULL, &acl, NULL, &actual);
	if (error != ERROR_SUCCESS) return error;
	if (!GetSecurityDescriptorDacl(expected, &present, &expected_acl, &defaulted) || !present || expected_acl == NULL ||
	    !GetSecurityDescriptorControl(actual, &control, &revision)) {
		error = ERROR_INVALID_SECURITY_DESCR;
	} else if (!trusted_owner(owner)) {
		error = ERROR_INVALID_OWNER;
	} else if (!(control & SE_DACL_PROTECTED) || acl == NULL || acl->AclSize != expected_acl->AclSize ||
		   memcmp(acl, expected_acl, acl->AclSize) != 0) {
		error = ERROR_INVALID_SECURITY_DESCR;
	} else {
		error = ERROR_SUCCESS;
	}
	LocalFree(actual);
	return error;
}

/* Only a directory of a trusted owner can be migrated from the older inherited DACL. An attacker-owned object is never
 * taken over: its contents remain untrusted, so startup fails before a blob is opened. */
static DWORD secure_directory(HANDLE directory, PSECURITY_DESCRIPTOR expected)
{
	PSECURITY_DESCRIPTOR actual = NULL;
	PSID owner = NULL;
	PACL expected_acl = NULL;
	DWORD error;
	BOOL defaulted, present;

	error = directory_shape(directory);
	if (error != ERROR_SUCCESS) return error;
	error = GetSecurityInfo(directory, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION, &owner, NULL, NULL, NULL, &actual);
	if (error != ERROR_SUCCESS) return error;
	if (!trusted_owner(owner)) {
		LocalFree(actual);
		return ERROR_INVALID_OWNER;
	}
	LocalFree(actual);
	if (!GetSecurityDescriptorDacl(expected, &present, &expected_acl, &defaulted) || !present || expected_acl == NULL)
		return ERROR_INVALID_SECURITY_DESCR;
	error = SetSecurityInfo(directory, SE_FILE_OBJECT,
		DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, NULL, NULL, expected_acl, NULL);
	if (error != ERROR_SUCCESS) return error;
	return exact_directory_security(directory, expected);
}

static DWORD remember_directory(struct tpm_state_store *store, HANDLE directory)
{
	if (store->directory_count >= MAX_PATH) return ERROR_BUFFER_OVERFLOW;
	store->directories[store->directory_count++] = directory;
	return ERROR_SUCCESS;
}

static DWORD open_ancestor(struct tpm_state_store *store, const wchar_t *path)
{
	HANDLE directory = CreateFileW(path, FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
		NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
	DWORD error;
	if (directory == INVALID_HANDLE_VALUE) return GetLastError();
	error = directory_shape(directory);
	if (error == ERROR_SUCCESS) error = remember_directory(store, directory);
	if (error != ERROR_SUCCESS) CloseHandle(directory);
	return error;
}

static void unicode_name(TPM_UNICODE_STRING *name, wchar_t *text)
{
	size_t chars = wcslen(text);
	name->Length = (USHORT)(chars * sizeof(wchar_t));
	name->MaximumLength = name->Length;
	name->Buffer = text;
}

static DWORD nt_error(TPM_NTSTATUS status)
{
	return (DWORD)TPM_STATE_NT_ERROR(status);
}

static DWORD open_relative(HANDLE root, wchar_t *name, ACCESS_MASK access, ULONG share, ULONG disposition,
	ULONG options, PSECURITY_DESCRIPTOR security, HANDLE *opened, ULONG_PTR *information)
{
	TPM_UNICODE_STRING unicode;
	TPM_OBJECT_ATTRIBUTES attributes;
	TPM_IO_STATUS_BLOCK io;
	TPM_NTSTATUS status;

	*opened = NULL;
	unicode_name(&unicode, name);
	memset(&attributes, 0, sizeof(attributes));
	attributes.Length = sizeof(attributes);
	attributes.RootDirectory = root;
	attributes.ObjectName = &unicode;
	attributes.Attributes = TPM_OBJ_CASE_INSENSITIVE;
	attributes.SecurityDescriptor = security;
	memset(&io, 0, sizeof(io));
	status = TPM_STATE_NT_CREATE_FILE(opened, access | SYNCHRONIZE, &attributes, &io, NULL, FILE_ATTRIBUTE_NORMAL,
		share, disposition, options | TPM_FILE_SYNCHRONOUS_IO_NONALERT | TPM_FILE_OPEN_REPARSE_POINT, NULL, 0);
	if (!nt_success(status)) {
		*opened = NULL;
		return nt_error(status);
	}
	if (information != NULL) *information = io.Information;
	return ERROR_SUCCESS;
}

static DWORD secure_child(HANDLE parent, wchar_t *name, PSECURITY_DESCRIPTOR security, BOOL repair_existing,
	HANDLE *child)
{
	ULONG_PTR information = 0;
	DWORD error = open_relative(parent, name,
		FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES | READ_CONTROL | WRITE_DAC,
		FILE_SHARE_READ | FILE_SHARE_WRITE, TPM_FILE_OPEN_IF, TPM_FILE_DIRECTORY_FILE, security, child, &information);
	if (error != ERROR_SUCCESS) return error;
	/* Never repair an existing leaf: changing its DACL cannot revoke an attacker handle opened before repair. The
	 * legacy parent can be repaired because every blob operation is rooted in the separately verified leaf. */
	if (information == TPM_FILE_CREATED || !repair_existing)
		error = exact_directory_security(*child, security);
	else
		error = secure_directory(*child, security);
	if (error != ERROR_SUCCESS) {
		CloseHandle(*child);
		*child = NULL;
	}
	return error;
}

static DWORD open_program_data(struct tpm_state_store *store)
{
	wchar_t environment[MAX_PATH], full[MAX_PATH], path[MAX_PATH];
	wchar_t *part, *slash;
	DWORD n, error;
	size_t used;

	n = GetEnvironmentVariableW(L"ProgramData", environment, MAX_PATH);
	if (n == 0 || n >= MAX_PATH) return n == 0 ? GetLastError() : ERROR_FILENAME_EXCED_RANGE;
	n = GetFullPathNameW(environment, MAX_PATH, full, NULL);
	if (n == 0 || n >= MAX_PATH) return n == 0 ? GetLastError() : ERROR_FILENAME_EXCED_RANGE;
	if (n > 3 && full[n - 1] == L'\\') full[--n] = L'\0';
	if (n < 4 || !((full[0] >= L'A' && full[0] <= L'Z') || (full[0] >= L'a' && full[0] <= L'z')) ||
	    full[1] != L':' || full[2] != L'\\')
		return ERROR_BAD_PATHNAME;
	path[0] = full[0]; path[1] = L':'; path[2] = L'\\'; path[3] = L'\0';
	error = open_ancestor(store, path);
	if (error != ERROR_SUCCESS) return error;
	part = full + 3;
	while (*part != L'\0') {
		slash = wcschr(part, L'\\');
		if (slash != NULL) *slash = L'\0';
		used = wcslen(path);
		if (part[0] == L'\0' || wcscmp(part, L".") == 0 || wcscmp(part, L"..") == 0 ||
		    wcschr(part, L':') != NULL || wcschr(part, L'/') != NULL || part[wcslen(part) - 1] == L'.' ||
		    part[wcslen(part) - 1] == L' ' || used + wcslen(part) + 2 > MAX_PATH)
			return ERROR_BAD_PATHNAME;
		if (used > 3) path[used++] = L'\\';
		wcscpy(path + used, part);
		error = open_ancestor(store, path);
		if (error != ERROR_SUCCESS) return error;
		if (slash == NULL) break;
		*slash = L'\\';
		part = slash + 1;
	}
	return ERROR_SUCCESS;
}

DWORD tpm_state_store_open(struct tpm_state_store *store)
{
	static const wchar_t sddl[] = L"O:SYG:SYD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)";
	PSECURITY_DESCRIPTOR security = NULL;
	HANDLE child = NULL;
	DWORD error;

	if (store == NULL) return ERROR_INVALID_PARAMETER;
	memset(store, 0, sizeof(*store));
	error = open_program_data(store);
	if (error != ERROR_SUCCESS) goto fail;
	if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &security, NULL)) {
		error = GetLastError();
		goto fail;
	}
	error = secure_child(store->directories[store->directory_count - 1], L"BC250", security, TRUE, &child);
	if (error != ERROR_SUCCESS) goto fail;
	error = remember_directory(store, child);
	if (error != ERROR_SUCCESS) { CloseHandle(child); goto fail; }
	child = NULL;
	error = secure_child(store->directories[store->directory_count - 1], L"tpm", security, FALSE, &child);
	if (error != ERROR_SUCCESS) goto fail;
	error = remember_directory(store, child);
	if (error != ERROR_SUCCESS) { CloseHandle(child); goto fail; }
	LocalFree(security);
	return ERROR_SUCCESS;
fail:
	if (security != NULL) LocalFree(security);
	tpm_state_store_close(store);
	return error;
}

void tpm_state_store_close(struct tpm_state_store *store)
{
	if (store == NULL) return;
	while (store->directory_count != 0) {
		HANDLE directory = store->directories[--store->directory_count];
		store->directories[store->directory_count] = NULL;
		if (directory != NULL && directory != INVALID_HANDLE_VALUE) CloseHandle(directory);
	}
}

static HANDLE state_directory(struct tpm_state_store *store)
{
	return store != NULL && store->directory_count != 0 ? store->directories[store->directory_count - 1] : NULL;
}

static DWORD blob_name(const char *name, const wchar_t *suffix, wchar_t out[128])
{
	size_t i, suffix_chars;
	if (name == NULL || name[0] == '\0') return ERROR_INVALID_NAME;
	for (i = 0; name[i] != '\0'; i++) {
		unsigned char c = (unsigned char)name[i];
		if (i + 1 >= 128 || !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
			(c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.'))
			return ERROR_INVALID_NAME;
		out[i] = (wchar_t)c;
	}
	if ((i == 1 && out[0] == L'.') || (i == 2 && out[0] == L'.' && out[1] == L'.'))
		return ERROR_INVALID_NAME;
	if (out[0] == L'.' || out[i - 1] == L'.') return ERROR_INVALID_NAME;
	suffix_chars = wcslen(suffix);
	if (i + suffix_chars >= 128) return ERROR_FILENAME_EXCED_RANGE;
	wcscpy(out + i, suffix);
	return ERROR_SUCCESS;
}

static DWORD open_blob(struct tpm_state_store *store, wchar_t *name, ACCESS_MASK access, ULONG share,
	ULONG disposition, ULONG options, HANDLE *file)
{
	HANDLE directory = state_directory(store);
	DWORD error;
	if (directory == NULL) return ERROR_INVALID_HANDLE;
	error = open_relative(directory, name, access | FILE_READ_ATTRIBUTES, share, disposition,
		options | TPM_FILE_NON_DIRECTORY_FILE,
		NULL, file, NULL);
	if (error == ERROR_SUCCESS) {
		error = file_shape(*file);
		if (error != ERROR_SUCCESS) { CloseHandle(*file); *file = NULL; }
	}
	return error;
}

DWORD tpm_state_store_load(struct tpm_state_store *store, const char *name, unsigned char **data, DWORD *bytes)
{
	wchar_t leaf[128];
	HANDLE file = NULL;
	LARGE_INTEGER size;
	DWORD error, got = 0;

	if (data == NULL || bytes == NULL) return ERROR_INVALID_PARAMETER;
	*data = NULL;
	*bytes = 0;
	error = blob_name(name, L"", leaf);
	if (error != ERROR_SUCCESS) return error;
	error = open_blob(store, leaf, GENERIC_READ, FILE_SHARE_READ, TPM_FILE_OPEN, 0, &file);
	if (error != ERROR_SUCCESS) return error;
	if (!GetFileSizeEx(file, &size)) error = GetLastError();
	else if (size.QuadPart <= 0 || size.QuadPart > 0x1000000) error = ERROR_INVALID_DATA;
	else {
		*data = (unsigned char *)malloc((size_t)size.QuadPart);
		if (*data == NULL) error = ERROR_NOT_ENOUGH_MEMORY;
		else if (!ReadFile(file, *data, (DWORD)size.QuadPart, &got, NULL)) error = GetLastError();
		else if (got != (DWORD)size.QuadPart) error = ERROR_READ_FAULT;
	}
	CloseHandle(file);
	if (error != ERROR_SUCCESS) {
		free(*data);
		*data = NULL;
		return error;
	}
	*bytes = got;
	return ERROR_SUCCESS;
}

static DWORD set_disposition(HANDLE file)
{
	TPM_FILE_DISPOSITION_INFORMATION disposition = { TRUE };
	TPM_IO_STATUS_BLOCK io;
	TPM_NTSTATUS status;
	memset(&io, 0, sizeof(io));
	status = TPM_STATE_NT_SET_INFORMATION_FILE(file, &io, &disposition, sizeof(disposition),
		TPM_FILE_DISPOSITION_CLASS);
	return nt_success(status) ? ERROR_SUCCESS : nt_error(status);
}

static DWORD rename_blob(HANDLE file, HANDLE directory, const wchar_t *name)
{
	size_t name_bytes = wcslen(name) * sizeof(wchar_t);
	size_t bytes = offsetof(TPM_FILE_RENAME_INFORMATION, FileName) + name_bytes;
	TPM_FILE_RENAME_INFORMATION *rename;
	TPM_IO_STATUS_BLOCK io;
	TPM_NTSTATUS status;
	DWORD error;

	if (bytes > MAXDWORD) return ERROR_BUFFER_OVERFLOW;
	rename = (TPM_FILE_RENAME_INFORMATION *)malloc(bytes);
	if (rename == NULL) return ERROR_NOT_ENOUGH_MEMORY;
	memset(rename, 0, bytes);
	rename->ReplaceIfExists = TRUE;
	rename->RootDirectory = directory;
	rename->FileNameLength = (ULONG)name_bytes;
	memcpy(rename->FileName, name, name_bytes);
	memset(&io, 0, sizeof(io));
	status = TPM_STATE_NT_SET_INFORMATION_FILE(file, &io, rename, (ULONG)bytes, TPM_FILE_RENAME_CLASS);
	error = nt_success(status) ? ERROR_SUCCESS : nt_error(status);
	free(rename);
	return error;
}

static DWORD validate_optional_blob(struct tpm_state_store *store, wchar_t *name)
{
	HANDLE file = NULL;
	DWORD error = open_blob(store, name, FILE_READ_ATTRIBUTES, FILE_SHARE_READ, TPM_FILE_OPEN, 0, &file);
	if (error == ERROR_FILE_NOT_FOUND) return ERROR_SUCCESS;
	if (error != ERROR_SUCCESS) return error;
	return CloseHandle(file) ? ERROR_SUCCESS : GetLastError();
}

DWORD tpm_state_store_save(struct tpm_state_store *store, const char *name, const unsigned char *data, DWORD bytes)
{
	wchar_t leaf[128], temporary[128];
	HANDLE directory = state_directory(store), file = NULL;
	DWORD error, put = 0;

	if (directory == NULL || (data == NULL && bytes != 0)) return ERROR_INVALID_PARAMETER;
	error = blob_name(name, L"", leaf);
	if (error != ERROR_SUCCESS) return error;
	error = blob_name(name, L".tmp", temporary);
	if (error != ERROR_SUCCESS) return error;
	error = validate_optional_blob(store, leaf);
	if (error != ERROR_SUCCESS) return error;
	error = validate_optional_blob(store, temporary);
	if (error != ERROR_SUCCESS) return error;
	error = open_blob(store, temporary, GENERIC_WRITE | DELETE, 0, TPM_FILE_OVERWRITE_IF,
		TPM_FILE_WRITE_THROUGH, &file);
	if (error != ERROR_SUCCESS) return error;
	if (!WriteFile(file, data, bytes, &put, NULL)) error = GetLastError();
	else if (put != bytes) error = ERROR_WRITE_FAULT;
	else if (!FlushFileBuffers(file)) error = GetLastError();
	else error = rename_blob(file, directory, leaf);
	if (error != ERROR_SUCCESS) (void)set_disposition(file);
	if (!CloseHandle(file) && error == ERROR_SUCCESS) error = GetLastError();
	return error;
}

DWORD tpm_state_store_delete(struct tpm_state_store *store, const char *name, BOOL must_exist)
{
	wchar_t leaf[128];
	HANDLE file = NULL;
	DWORD error;

	error = blob_name(name, L"", leaf);
	if (error != ERROR_SUCCESS) return error;
	error = open_blob(store, leaf, DELETE, 0, TPM_FILE_OPEN, 0, &file);
	if (error == ERROR_FILE_NOT_FOUND && !must_exist) return ERROR_SUCCESS;
	if (error != ERROR_SUCCESS) return error;
	error = set_disposition(file);
	if (!CloseHandle(file) && error == ERROR_SUCCESS) error = GetLastError();
	return error;
}

DWORD tpm_state_store_open_log(struct tpm_state_store *store, HANDLE *handle)
{
	wchar_t leaf[] = L"core.log";
	if (handle == NULL) return ERROR_INVALID_PARAMETER;
	return open_blob(store, leaf, FILE_APPEND_DATA, FILE_SHARE_READ, TPM_FILE_OPEN_IF, 0, handle);
}
