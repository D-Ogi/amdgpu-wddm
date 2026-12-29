/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The kept log of guard.c (GuardLogKeep, GuardLogKeepEpisode) on a model of the file system, with the real log ring.
//
// Two threads use it: the start or the stop of the device, and the worker of the connector. The test runs one keep
// and, in front of each of its kernel calls in turn, lets the other thread do its work. A thread that finds the lock
// taken goes on when the lock is free. After that every file must still be a log: a header, then the lines of the
// ring from the first one on, each one time, in order, and not one byte written over another. A second pass fails
// each kernel call in turn: the next keep must bring the same lines.
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "bc250kmd_escape.h"
#include "guard_keep_prune.h"

typedef unsigned long ULONG, KIRQL;
typedef long NTSTATUS, LONG;
typedef unsigned char BOOLEAN, UCHAR;
typedef wchar_t WCHAR;
typedef const wchar_t* PCWSTR;
typedef void *HANDLE, *PVOID;
typedef size_t SIZE_T, ULONG_PTR;
typedef long long LONGLONG;
typedef unsigned long long ULONGLONG;
typedef int KSPIN_LOCK, KMUTEX;
typedef struct { LONGLONG QuadPart; } LARGE_INTEGER;
typedef struct { short Year, Month, Day, Hour, Minute, Second, Milliseconds, Weekday; } TIME_FIELDS;
typedef struct { NTSTATUS Status; ULONG_PTR Information; } IO_STATUS_BLOCK;
typedef struct { const WCHAR* Buffer; } UNICODE_STRING;
typedef struct { const UNICODE_STRING* Name; HANDLE Root; } OBJECT_ATTRIBUTES;
typedef struct { ULONG FileAttributes, ReparseTag; } FILE_ATTRIBUTE_TAG_INFORMATION;
typedef struct { ULONG NextEntryOffset, FileIndex, FileNameLength; WCHAR FileName[1]; } FILE_NAMES_INFORMATION;
#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0L
#define STATUS_FAILED (-1L)
#define STATUS_SHARING_VIOLATION (-2L)
#define STATUS_OBJECT_NAME_NOT_FOUND (-3L)
#define STATUS_NO_MORE_FILES (-4L)
#define STATUS_INSUFFICIENT_RESOURCES (-5L)
#define STATUS_OBJECT_TYPE_MISMATCH (-6L)
#define STATUS_INVALID_DEVICE_STATE (-7L)
#define NT_SUCCESS(s) ((s) >= 0)
#define PASSIVE_LEVEL 0
#define DISPATCH_LEVEL 2
#define DPFLTR_IHVVIDEO_ID 0
#define DPFLTR_ERROR_LEVEL 0
#define Executive 0
#define KernelMode 0
#define BC250_TAG 0
#define POOL_FLAG_NON_PAGED 0
#define POOL_FLAG_PAGED 0
#define OBJ_KERNEL_HANDLE 0
#define OBJ_CASE_INSENSITIVE 0
#define OBJ_DONT_REPARSE 0
#define FILE_LIST_DIRECTORY 0
#define FILE_READ_ATTRIBUTES 0
#define SYNCHRONIZE 0
#define FILE_GENERIC_WRITE 0
#define FILE_ATTRIBUTE_NORMAL 0
#define FILE_ATTRIBUTE_REPARSE_POINT 0x400u
#define FILE_ATTRIBUTE_DIRECTORY 0x10u
#define FILE_SHARE_READ 1
#define FILE_SHARE_WRITE 2
#define FILE_OPEN 1
#define FILE_OPEN_IF 3
#define FILE_OVERWRITE_IF 5
#define FILE_SYNCHRONOUS_IO_NONALERT 0
#define FILE_DIRECTORY_FILE 0
#define FILE_NON_DIRECTORY_FILE 0
#define FILE_OPEN_REPARSE_POINT 0
#define FileAttributeTagInformation 0
#define FileNamesInformation 0
#define RTL_NUMBER_OF(a) (sizeof(a) / sizeof((a)[0]))
#define RtlZeroMemory(p, n) memset(p, 0, n)
#define RtlCopyMemory memcpy
#define RtlInitUnicodeString(u, s) ((u)->Buffer = (s))
#define InitializeObjectAttributes(o, n, a, r, s) ((o)->Name = (n), (o)->Root = (r))
#define KeInitializeSpinLock(l) (*(l) = 0)
#define KeAcquireSpinLock(l, i) (*(i) = 0, *(l) = 1)
#define KeReleaseSpinLock(l, i) ((void)(i), *(l) = 0)
#define InterlockedIncrement(p) (++*(p))
#define KeGetCurrentThread() ((PVOID)1)
#define KeIsExecutingDpc() FALSE
#define DbgPrintEx(...) ((void)0)

#define DIRECTORY ((HANDLE)1000)
typedef struct { WCHAR Name[64]; char* Data; SIZE_T Bytes; int Open; } FILE_MODEL;
static FILE_MODEL files[8];
static unsigned fileCount, checks, failures, handles, blocks, overwrites;
static unsigned step, stopAt, waited;      // the kernel call that the other thread overtakes, or that fails
static int failing, inside, other;
static jmp_buf otherWaits;
static LONGLONG clock100ns;
static NTSTATUS kept;
static HANDLE g_KeepRoot = (HANDLE)1;
static KMUTEX g_KeepLock;
static const char* const Others[] = { "opens an episode", "keeps the log", "opens an episode and keeps the log" };
#define CHECK(x) do { checks++; if (!(x)) { if (failures++ < 12) printf("FAIL line %d (call %u, the other thread %s%s): %s\n", \
    __LINE__, stopAt, failing ? "is not there, the call fails" : Others[other], "", #x); } } while (0)

static void OtherRuns(void);
// In front of each kernel call. TRUE: the call fails.
static BOOLEAN Call(void)
{
    if (inside || ++step != stopAt) return FALSE;
    if (failing) return TRUE;
    OtherRuns();
    return FALSE;
}
static NTSTATUS KeWaitForSingleObject(KMUTEX* m, int r, int mode, BOOLEAN alert, void* timeout)
{
    (void)r; (void)mode; (void)alert; (void)timeout;
    if (*m && inside) longjmp(otherWaits, 1);
    CHECK(!*m);
    *m = 1;
    return STATUS_SUCCESS;
}
static LONG KeReleaseMutex(KMUTEX* m, BOOLEAN wait)
{
    (void)wait;
    CHECK(*m);
    *m = 0;
    if (waited && !inside) { waited = 0; OtherRuns(); }
    return 0;
}
static int KeGetCurrentIrql(void) { return PASSIVE_LEVEL; }
static ULONGLONG KeQueryInterruptTime(void) { return clock100ns += 10000; }
static void KeQuerySystemTime(LARGE_INTEGER* now) { now->QuadPart = clock100ns += 10000; }
static void RtlTimeToTimeFields(const LARGE_INTEGER* now, TIME_FIELDS* t)
{
    LONGLONG ms = now->QuadPart / 10000;
    memset(t, 0, sizeof(*t));
    t->Milliseconds = (short)(ms % 1000); t->Second = (short)(ms / 1000 % 60); t->Minute = (short)(ms / 60000 % 60);
}
static NTSTATUS RtlStringCchVPrintfA(char* d, SIZE_T n, const char* f, va_list a)
{ return _vsnprintf_s(d, n, _TRUNCATE, f, a) < 0 ? STATUS_FAILED : STATUS_SUCCESS; }
static NTSTATUS RtlStringCchPrintfW(WCHAR* d, SIZE_T n, const WCHAR* f, ...)
{ int r; va_list a; va_start(a, f); r = _vsnwprintf_s(d, n, _TRUNCATE, f, a); va_end(a); return r < 0 ? STATUS_FAILED : STATUS_SUCCESS; }
static NTSTATUS RtlStringCchPrintfExA(char* d, SIZE_T n, char** end, SIZE_T* left, ULONG flags, const char* f, ...)
{
    int r; va_list a; (void)flags;
    va_start(a, f); r = _vsnprintf_s(d, n, _TRUNCATE, f, a); va_end(a);
    if (r < 0) r = (int)strlen(d);
    *end = d + r; *left = n - r; return STATUS_SUCCESS;
}
static void* ExAllocatePool2(ULONG flags, SIZE_T bytes, ULONG tag)
{ void* p; (void)flags; (void)tag; if (Call()) return NULL; p = calloc(1, bytes); blocks++; return p; }
static void ExFreePoolWithTag(void* p, ULONG tag) { (void)tag; blocks--; free(p); }
static NTSTATUS ZwCreateFile(HANDLE* out, ULONG access, OBJECT_ATTRIBUTES* oa, IO_STATUS_BLOCK* io, void* size,
    ULONG attributes, ULONG share, ULONG disposition, ULONG options, void* ea, ULONG eaBytes)
{
    unsigned i;
    (void)access; (void)io; (void)size; (void)attributes; (void)share; (void)options; (void)ea; (void)eaBytes;
    if (Call()) return STATUS_FAILED;
    if (oa->Root == g_KeepRoot) { handles++; *out = DIRECTORY; return STATUS_SUCCESS; }
    CHECK(oa->Root == DIRECTORY);
    for (i = 0; i < fileCount && wcscmp(files[i].Name, oa->Name->Buffer); i++) {}
    if (i == fileCount) {
        if (disposition == FILE_OPEN) return STATUS_OBJECT_NAME_NOT_FOUND;
        if (i == RTL_NUMBER_OF(files)) exit(2);
        wcscpy_s(files[i].Name, 64, oa->Name->Buffer);
        files[i].Data = calloc(1, 1u << 20);
        fileCount++;
    }
    if (files[i].Open) return STATUS_SHARING_VIOLATION;     // the driver opens it for writing and shares reading only
    if (disposition == FILE_OVERWRITE_IF) files[i].Bytes = 0;
    files[i].Open = 1; handles++;
    *out = (HANDLE)(SIZE_T)(i + 1);
    return STATUS_SUCCESS;
}
static NTSTATUS ZwQueryInformationFile(HANDLE h, IO_STATUS_BLOCK* io, void* data, ULONG bytes, int kind)
{
    (void)io; (void)bytes; (void)kind;
    ((FILE_ATTRIBUTE_TAG_INFORMATION*)data)->FileAttributes = h == DIRECTORY ? FILE_ATTRIBUTE_DIRECTORY : 0;
    return Call() ? STATUS_FAILED : STATUS_SUCCESS;
}
static NTSTATUS ZwQueryDirectoryFile(HANDLE h, void* e, void* apc, void* context, IO_STATUS_BLOCK* io, void* data,
    ULONG bytes, int kind, BOOLEAN one, UNICODE_STRING* pattern, BOOLEAN restart)
{
    (void)h; (void)e; (void)apc; (void)context; (void)io; (void)data; (void)bytes; (void)kind; (void)one; (void)pattern;
    (void)restart; (void)Call();
    return STATUS_NO_MORE_FILES;    // keep_prune_test.c holds the choice of the files that go
}
static NTSTATUS ZwDeleteFile(OBJECT_ATTRIBUTES* oa) { (void)oa; return STATUS_FAILED; }
static NTSTATUS ZwWriteFile(HANDLE h, void* e, void* apc, void* context, IO_STATUS_BLOCK* io, const void* data, ULONG bytes,
    LARGE_INTEGER* offset, void* key)
{
    FILE_MODEL* f;
    (void)e; (void)apc; (void)context; (void)key;
    if (Call()) { io->Information = bytes; return STATUS_FAILED; }     // a refused write must not count
    f = &files[(SIZE_T)h - 1];
    CHECK(f->Open);
    if ((SIZE_T)offset->QuadPart != f->Bytes) overwrites++;     // not at the end of the file
    memcpy(f->Data + offset->QuadPart, data, bytes);
    if ((SIZE_T)offset->QuadPart + bytes > f->Bytes) f->Bytes = (SIZE_T)offset->QuadPart + bytes;
    io->Information = bytes;
    return STATUS_SUCCESS;
}
static NTSTATUS ZwFlushBuffersFile(HANDLE h, IO_STATUS_BLOCK* io) { (void)h; (void)io; return Call() ? STATUS_FAILED : STATUS_SUCCESS; }
static NTSTATUS ZwClose(HANDLE h) { handles--; if (h != DIRECTORY) files[(SIZE_T)h - 1].Open = 0; return STATUS_SUCCESS; }
#include "../state/dword_keys.generated.h"
static const AMDGPU_STATE_SPEC keepSpec = {0};
const AMDGPU_STATE_SPEC *const AmdgpuDword_KeepLog = &keepSpec;
static ULONG GuardReadDword(const AMDGPU_STATE_SPEC *key, ULONG fallback) { return key == &keepSpec && !fallback; }
static void KeepStatus(NTSTATUS status) { kept = status; }
/* ACTUAL_RING */
/* ACTUAL_KEEP */

static void OtherRuns(void)
{
    inside = 1;
    if (setjmp(otherWaits) == 0) {
        if (other != 1) GuardLogKeepEpisode(L"stop");
        if (other != 0) GuardLogKeep();
    } else waited = 1;
    inside = 0;
}
static void Lines(unsigned count) { while (count--) GuardLog("line %lu", GuardLogSequence()); }
// Every file is a log from the first line of the ring on. Returns the sequence after the last line of the newest file.
static ULONG Files(void)
{
    unsigned i;
    ULONG next = 0;
    for (i = 0; i < fileCount; i++) {
        const char* wrong = NULL;
        const char* p = files[i].Data;
        const char* end = p + files[i].Bytes;
        next = 0;
        if (files[i].Bytes == 0) continue;
        CHECK(!strncmp(p, "bc250kmd 0x", 11));
        while (p < end && !wrong) {
            const char* line = p;
            char expected[64];
            p = memchr(p, '\n', (SIZE_T)(end - p));
            if (p == NULL) { wrong = "a line has no end"; break; }
            p++;
            if (line == files[i].Data || !strncmp(line, "-- keep ", 8)) continue;
            sprintf_s(expected, sizeof(expected), " line %lu\r\n", next);
            if (strtoul(line, NULL, 10) != next || (SIZE_T)(p - line) < strlen(expected) ||
                strncmp(p - strlen(expected), expected, strlen(expected))) wrong = "a line is lost, changed or there twice";
            next++;
        }
        if (wrong && failures < 12) printf("file %u: %s\n", i, wrong);
        CHECK(!wrong);
    }
    return next;
}
// One keep into a new file, or one that appends to the file of the episode.
static unsigned Run(BOOLEAN append)
{
    unsigned calls;
    while (fileCount) free(files[--fileCount].Data);
    memset(files, 0, sizeof(files)); memset(g_Log, 0, sizeof(g_Log));
    g_LogNext = g_LogLost = 0; g_LogStart = (ULONGLONG)clock100ns; g_LogReady = TRUE;
    overwrites = waited = 0; step = 1u << 20;
    GuardLogKeepEpisode(L"start");
    Lines(150);
    if (append) { GuardLogKeep(); Lines(70); }
    step = 0;
    GuardLogKeep();
    calls = step; step = 1u << 20;
    CHECK(failing || NT_SUCCESS(kept));
    Lines(3);
    GuardLogKeep();
    CHECK(NT_SUCCESS(kept) && Files() == GuardLogSequence() && !overwrites);
    CHECK(!handles && !blocks && !g_KeepLock);
    return calls;
}
int main(void)
{
    unsigned append, calls, runs = 0;
    for (append = 0; append < 2; append++) {
        stopAt = 0;
        calls = Run((BOOLEAN)append);
        CHECK(fileCount == 1 && calls > 8);
        for (failing = 0; failing < 2; failing++)
            for (other = 0; other < (failing ? 1 : 3); other++)
                for (stopAt = 1; stopAt <= calls; stopAt++, runs++) (void)Run((BOOLEAN)append);
        failing = other = 0;
    }
    printf("kept log: %u runs, %u checks, %u failures\n", runs, checks, failures);
    return failures ? 1 : 0;
}
