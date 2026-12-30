/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM */
/* The production TPM state-store adapter over an in-memory Windows file namespace. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

typedef struct fake_object {
	wchar_t name[128];
	struct fake_object *parent;
	BYTE data[256];
	DWORD bytes;
	DWORD links;
	int directory;
	int reparse;
	int security;	/* 0: exact, 1: Users owner, 2: SYSTEM owner with a broad DACL,
			 * 3 and 4: the same as 0 and 2 with the Administrators group as the owner */
	int exists;
} FAKE_OBJECT;
typedef struct fake_handle {
	FAKE_OBJECT *object;
	DWORD offset;
} FAKE_HANDLE;

static FAKE_OBJECT objects[32];
static unsigned object_count, handle_count, checks, failures, native_opens, blob_opens, security_sets;
static DWORD fake_error;
static HANDLE last_rename_root;
static ULONG last_directory_share, last_directory_options;

static FAKE_OBJECT *find_object(FAKE_OBJECT *parent, const wchar_t *name)
{
	unsigned i;
	for (i = 0; i < object_count; i++)
		if (objects[i].exists && objects[i].parent == parent && _wcsicmp(objects[i].name, name) == 0)
			return &objects[i];
	return NULL;
}

static FAKE_OBJECT *make_object(FAKE_OBJECT *parent, const wchar_t *name, int directory, int security)
{
	FAKE_OBJECT *object;
	if (object_count == sizeof(objects) / sizeof(objects[0])) return NULL;
	object = &objects[object_count++];
	memset(object, 0, sizeof(*object));
	wcsncpy(object->name, name, sizeof(object->name) / sizeof(object->name[0]) - 1);
	object->parent = parent;
	object->directory = directory;
	object->security = security;
	object->links = 1;
	object->exists = 1;
	return object;
}

static HANDLE make_handle(FAKE_OBJECT *object)
{
	FAKE_HANDLE *handle = (FAKE_HANDLE *)calloc(1, sizeof(*handle));
	if (handle == NULL) return INVALID_HANDLE_VALUE;
	handle->object = object;
	handle_count++;
	return handle;
}

static DWORD WINAPI fake_last_error(void) { return fake_error; }

static DWORD WINAPI fake_environment(LPCWSTR name, LPWSTR value, DWORD capacity)
{
	static const wchar_t program_data[] = L"C:\\ProgramData";
	(void)name;
	if (capacity < sizeof(program_data) / sizeof(program_data[0])) return (DWORD)(sizeof(program_data) / sizeof(wchar_t));
	wcscpy(value, program_data);
	return (DWORD)wcslen(value);
}

static HANDLE WINAPI fake_open_path(LPCWSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES security,
	DWORD disposition, DWORD flags, HANDLE template_file)
{
	FAKE_OBJECT *object;
	(void)access; (void)security; (void)disposition; (void)flags; (void)template_file;
	object = find_object(NULL, name);
	if (object == NULL) { fake_error = ERROR_FILE_NOT_FOUND; return INVALID_HANDLE_VALUE; }
	if (share & FILE_SHARE_DELETE) { fake_error = ERROR_INVALID_PARAMETER; return INVALID_HANDLE_VALUE; }
	return make_handle(object);
}

static BOOL WINAPI fake_close(HANDLE value)
{
	if (value == NULL || value == INVALID_HANDLE_VALUE) { fake_error = ERROR_INVALID_HANDLE; return FALSE; }
	free(value);
	handle_count--;
	return TRUE;
}

static BOOL WINAPI fake_tag(HANDLE value, FILE_INFO_BY_HANDLE_CLASS kind, LPVOID buffer, DWORD bytes)
{
	FAKE_OBJECT *object = ((FAKE_HANDLE *)value)->object;
	FILE_ATTRIBUTE_TAG_INFO *tag = (FILE_ATTRIBUTE_TAG_INFO *)buffer;
	(void)kind; (void)bytes;
	tag->FileAttributes = (object->directory ? FILE_ATTRIBUTE_DIRECTORY : 0) |
		(object->reparse ? FILE_ATTRIBUTE_REPARSE_POINT : 0);
	tag->ReparseTag = 0;
	return TRUE;
}

static BOOL WINAPI fake_basic(HANDLE value, LPBY_HANDLE_FILE_INFORMATION information)
{
	memset(information, 0, sizeof(*information));
	information->nNumberOfLinks = ((FAKE_HANDLE *)value)->object->links;
	return TRUE;
}

static DWORD WINAPI fake_security(HANDLE value, SE_OBJECT_TYPE type, SECURITY_INFORMATION information,
	PSID *owner, PSID *group, PACL *dacl, PACL *sacl, PSECURITY_DESCRIPTOR *descriptor)
{
	FAKE_OBJECT *object = ((FAKE_HANDLE *)value)->object;
	const wchar_t *sddl = L"O:SYG:SYD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)";
	BOOL defaulted, present;
	(void)type; (void)information; (void)group; (void)sacl;
	if (object->security == 1) sddl = L"O:BUG:BUD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)";
	if (object->security == 2) sddl = L"O:SYG:SYD:(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FW;;;BU)";
	if (object->security == 3) sddl = L"O:BAG:SYD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)";
	if (object->security == 4) sddl = L"O:BAG:SYD:AI(A;OICIID;FA;;;SY)(A;OICIID;FA;;;BA)(A;OICIIOID;GA;;;CO)"
		L"(A;OICIID;0x1200a9;;;BU)(A;CIID;DCLCRPCR;;;BU)";
	if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, descriptor, NULL))
		return ERROR_INVALID_SECURITY_DESCR;
	if (owner != NULL) GetSecurityDescriptorOwner(*descriptor, owner, &defaulted);
	if (dacl != NULL) GetSecurityDescriptorDacl(*descriptor, &present, dacl, &defaulted);
	return ERROR_SUCCESS;
}

static DWORD WINAPI fake_set_security(HANDLE value, SE_OBJECT_TYPE type, SECURITY_INFORMATION information,
	PSID owner, PSID group, PACL dacl, PACL sacl)
{
	(void)type; (void)information; (void)owner; (void)group; (void)dacl; (void)sacl;
	((FAKE_HANDLE *)value)->object->security = ((FAKE_HANDLE *)value)->object->security == 4 ? 3 : 0;
	security_sets++;
	return ERROR_SUCCESS;
}

static BOOL WINAPI fake_size(HANDLE value, PLARGE_INTEGER size)
{
	size->QuadPart = ((FAKE_HANDLE *)value)->object->bytes;
	return TRUE;
}

static BOOL WINAPI fake_read(HANDLE value, LPVOID data, DWORD bytes, LPDWORD got, LPOVERLAPPED overlap)
{
	FAKE_HANDLE *handle = (FAKE_HANDLE *)value;
	DWORD left = handle->object->bytes - handle->offset;
	(void)overlap;
	*got = bytes < left ? bytes : left;
	memcpy(data, handle->object->data + handle->offset, *got);
	handle->offset += *got;
	return TRUE;
}

static BOOL WINAPI fake_write(HANDLE value, LPCVOID data, DWORD bytes, LPDWORD put, LPOVERLAPPED overlap)
{
	FAKE_HANDLE *handle = (FAKE_HANDLE *)value;
	(void)overlap;
	if (bytes > sizeof(handle->object->data)) { fake_error = ERROR_DISK_FULL; return FALSE; }
	memcpy(handle->object->data, data, bytes);
	handle->object->bytes = bytes;
	handle->offset = bytes;
	*put = bytes;
	return TRUE;
}

static BOOL WINAPI fake_flush(HANDLE value) { (void)value; return TRUE; }

static LONG NTAPI fake_nt_create(PHANDLE opened, ACCESS_MASK access, void *attributes, void *io_status,
	PLARGE_INTEGER allocation, ULONG file_attributes, ULONG share, ULONG disposition, ULONG options,
	PVOID extended, ULONG extended_bytes);
static LONG NTAPI fake_nt_set(HANDLE file, void *io_status, PVOID information, ULONG bytes, ULONG kind);
static ULONG NTAPI fake_nt_error(LONG status);

#define TPM_STATE_STORE_TEST 1
#define TPM_STATE_NT_CREATE_FILE fake_nt_create
#define TPM_STATE_NT_SET_INFORMATION_FILE fake_nt_set
#define TPM_STATE_NT_ERROR fake_nt_error
#define GetLastError fake_last_error
#define GetEnvironmentVariableW fake_environment
#define CreateFileW fake_open_path
#define CloseHandle fake_close
#define GetFileInformationByHandleEx fake_tag
#define GetFileInformationByHandle fake_basic
#define GetSecurityInfo fake_security
#define SetSecurityInfo fake_set_security
#define GetFileSizeEx fake_size
#define ReadFile fake_read
#define WriteFile fake_write
#define FlushFileBuffers fake_flush
#include "../core/state_store.c"
#undef GetLastError

#define STATUS_FAKE_NOT_FOUND ((LONG)0xC0000034L)

static void copy_unicode(wchar_t out[128], const TPM_UNICODE_STRING *name)
{
	size_t chars = name->Length / sizeof(wchar_t);
	if (chars > 127) chars = 127;
	memcpy(out, name->Buffer, chars * sizeof(wchar_t));
	out[chars] = L'\0';
}

static LONG NTAPI fake_nt_create(PHANDLE opened, ACCESS_MASK access, void *raw_attributes, void *raw_io,
	PLARGE_INTEGER allocation, ULONG file_attributes, ULONG share, ULONG disposition, ULONG options,
	PVOID extended, ULONG extended_bytes)
{
	TPM_OBJECT_ATTRIBUTES *attributes = (TPM_OBJECT_ATTRIBUTES *)raw_attributes;
	TPM_IO_STATUS_BLOCK *io = (TPM_IO_STATUS_BLOCK *)raw_io;
	FAKE_OBJECT *parent = ((FAKE_HANDLE *)attributes->RootDirectory)->object;
	FAKE_OBJECT *object;
	wchar_t name[128];
	int directory = !!(options & TPM_FILE_DIRECTORY_FILE);
	int created;
	(void)access; (void)allocation; (void)file_attributes; (void)extended; (void)extended_bytes;
	copy_unicode(name, attributes->ObjectName);
	native_opens++;
	if (!directory) blob_opens++;
	if (directory) { last_directory_share = share; last_directory_options = options; }
	object = find_object(parent, name);
	if (object == NULL && disposition == TPM_FILE_OPEN) return STATUS_FAKE_NOT_FOUND;
	created = object == NULL;
	if (object == NULL) object = make_object(parent, name, directory, 0);
	if (object == NULL) return (LONG)0xC000009AL;
	if (disposition == TPM_FILE_OVERWRITE_IF) object->bytes = 0;
	*opened = make_handle(object);
	if (*opened == INVALID_HANDLE_VALUE) return (LONG)0xC000009AL;
	io->Information = created ? TPM_FILE_CREATED : 1;
	return 0;
}

static LONG NTAPI fake_nt_set(HANDLE value, void *raw_io, PVOID information, ULONG bytes, ULONG kind)
{
	FAKE_HANDLE *handle = (FAKE_HANDLE *)value;
	(void)raw_io; (void)bytes;
	if (kind == TPM_FILE_RENAME_CLASS) {
		TPM_FILE_RENAME_INFORMATION *rename = (TPM_FILE_RENAME_INFORMATION *)information;
		FAKE_OBJECT *parent = ((FAKE_HANDLE *)rename->RootDirectory)->object;
		FAKE_OBJECT *old;
		wchar_t name[128];
		size_t chars = rename->FileNameLength / sizeof(wchar_t);
		if (chars > 127) return (LONG)0xC0000106L;
		memcpy(name, rename->FileName, rename->FileNameLength);
		name[chars] = L'\0';
		old = find_object(parent, name);
		if (old != NULL && old != handle->object) old->exists = 0;
		handle->object->parent = parent;
		wcscpy(handle->object->name, name);
		last_rename_root = rename->RootDirectory;
		return 0;
	}
	if (kind == TPM_FILE_DISPOSITION_CLASS) {
		handle->object->exists = !((TPM_FILE_DISPOSITION_INFORMATION *)information)->DeleteFile;
		return 0;
	}
	return (LONG)0xC000000DL;
}

static ULONG NTAPI fake_nt_error(LONG status)
{
	return status == STATUS_FAKE_NOT_FOUND ? ERROR_FILE_NOT_FOUND : ERROR_GEN_FAILURE;
}

#define CHECK(condition) do { checks++; if (!(condition)) { \
	printf("FAIL %u line %u: %s\n", checks, __LINE__, #condition); failures++; } } while (0)

static FAKE_OBJECT *program_data(void) { return find_object(NULL, L"C:\\ProgramData"); }

static void reset(void)
{
	CHECK(handle_count == 0);
	memset(objects, 0, sizeof(objects));
	object_count = native_opens = blob_opens = security_sets = 0;
	fake_error = 0;
	last_rename_root = NULL;
	last_directory_share = last_directory_options = 0;
	make_object(NULL, L"C:\\", 1, 0);
	make_object(NULL, L"C:\\ProgramData", 1, 0);
}

static void trusted_store(void)
{
	static const unsigned char state[] = { 1, 2, 3, 4 };
	struct tpm_state_store store;
	FAKE_OBJECT *parent, *directory, *blob;
	unsigned char *read = NULL;
	DWORD bytes = 0;

	reset();
	CHECK(tpm_state_store_open(&store) == ERROR_SUCCESS);
	parent = find_object(program_data(), L"BC250");
	directory = find_object(parent, L"tpm");
	CHECK(parent != NULL && directory != NULL && parent->security == 0 && directory->security == 0);
	CHECK(store.directory_count == 4 && !(last_directory_share & FILE_SHARE_DELETE));
	CHECK((last_directory_options & (TPM_FILE_DIRECTORY_FILE | TPM_FILE_OPEN_REPARSE_POINT)) ==
		(TPM_FILE_DIRECTORY_FILE | TPM_FILE_OPEN_REPARSE_POINT));
	CHECK(tpm_state_store_save(&store, "tpm2-00.permall", state, sizeof(state)) == ERROR_SUCCESS);
	blob = find_object(directory, L"tpm2-00.permall");
	CHECK(blob != NULL && blob->bytes == sizeof(state) && memcmp(blob->data, state, sizeof(state)) == 0);
	CHECK(find_object(directory, L"tpm2-00.permall.tmp") == NULL && last_rename_root == store.directories[3]);
	CHECK(tpm_state_store_load(&store, "tpm2-00.permall", &read, &bytes) == ERROR_SUCCESS);
	CHECK(bytes == sizeof(state) && memcmp(read, state, sizeof(state)) == 0);
	free(read);
	CHECK(tpm_state_store_delete(&store, "tpm2-00.permall", TRUE) == ERROR_SUCCESS);
	CHECK(find_object(directory, L"tpm2-00.permall") == NULL);
	CHECK(tpm_state_store_delete(&store, "missing", FALSE) == ERROR_SUCCESS);
	tpm_state_store_close(&store);
	CHECK(handle_count == 0);
}

static void legacy_acl_repair(void)
{
	struct tpm_state_store store;
	FAKE_OBJECT *parent, *directory;
	reset();
	parent = make_object(program_data(), L"BC250", 1, 2);
	directory = make_object(parent, L"tpm", 1, 0);
	CHECK(tpm_state_store_open(&store) == ERROR_SUCCESS);
	CHECK(parent->security == 0 && directory->security == 0 && security_sets == 1);
	tpm_state_store_close(&store);
}

/* The directories of the releases up to 39v10, as read from an installed machine, keep their state. */
static void directories_of_an_earlier_release(void)
{
	static const unsigned char state[] = { 5, 6 };
	struct tpm_state_store store;
	FAKE_OBJECT *parent, *directory, *blob;
	unsigned char *read = NULL;
	DWORD bytes = 0;
	reset();
	parent = make_object(program_data(), L"BC250", 1, 4);
	directory = make_object(parent, L"tpm", 1, 3);
	blob = make_object(directory, L"permall", 0, 0);
	memcpy(blob->data, state, sizeof(state));
	blob->bytes = sizeof(state);
	CHECK(tpm_state_store_open(&store) == ERROR_SUCCESS);
	CHECK(parent->security == 3 && directory->security == 3 && security_sets == 1);
	CHECK(tpm_state_store_load(&store, "permall", &read, &bytes) == ERROR_SUCCESS);
	CHECK(bytes == sizeof(state) && read != NULL && memcmp(read, state, sizeof(state)) == 0);
	free(read);
	tpm_state_store_close(&store);
}

static void hostile_directories(void)
{
	struct tpm_state_store store;
	FAKE_OBJECT *parent;
	reset();
	parent = make_object(program_data(), L"BC250", 1, 1);
	make_object(parent, L"tpm", 1, 1);
	CHECK(tpm_state_store_open(&store) == ERROR_INVALID_OWNER);
	CHECK(blob_opens == 0 && security_sets == 0 && handle_count == 0);
	reset();
	parent = make_object(program_data(), L"BC250", 1, 0);
	parent->reparse = 1;
	CHECK(tpm_state_store_open(&store) == ERROR_REPARSE_TAG_INVALID);
	CHECK(blob_opens == 0 && handle_count == 0);
	reset();
	parent = make_object(program_data(), L"BC250", 1, 2);
	make_object(parent, L"tpm", 1, 2);
	CHECK(tpm_state_store_open(&store) == ERROR_INVALID_SECURITY_DESCR);
	CHECK(blob_opens == 0 && security_sets == 1 && handle_count == 0);
}

static void hostile_blobs(void)
{
	static const unsigned char replacement[] = { 9, 8, 7 };
	struct tpm_state_store store;
	FAKE_OBJECT *parent, *directory, *blob;
	unsigned char *read = NULL;
	DWORD bytes = 0;
	unsigned before;
	reset();
	CHECK(tpm_state_store_open(&store) == ERROR_SUCCESS);
	parent = find_object(program_data(), L"BC250");
	directory = find_object(parent, L"tpm");
	blob = make_object(directory, L"tpm2-00.permall", 0, 0);
	blob->reparse = 1;
	CHECK(tpm_state_store_load(&store, "tpm2-00.permall", &read, &bytes) == ERROR_REPARSE_TAG_INVALID);
	CHECK(tpm_state_store_save(&store, "tpm2-00.permall", replacement, sizeof(replacement)) ==
		ERROR_REPARSE_TAG_INVALID);
	blob->reparse = 0;
	blob->links = 2;
	CHECK(tpm_state_store_load(&store, "tpm2-00.permall", &read, &bytes) == ERROR_INVALID_DATA);
	CHECK(tpm_state_store_save(&store, "tpm2-00.permall", replacement, sizeof(replacement)) == ERROR_INVALID_DATA);
	before = native_opens;
	CHECK(tpm_state_store_load(&store, "..\\outside", &read, &bytes) == ERROR_INVALID_NAME);
	CHECK(native_opens == before);
	tpm_state_store_close(&store);
}

int main(void)
{
	trusted_store();
	legacy_acl_repair();
	directories_of_an_earlier_release();
	hostile_directories();
	hostile_blobs();
	printf("state store: %u checks, %u failures\n", checks, failures);
	return failures != 0;
}
