/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM */
/*
 * Host unit tests for core/log_stream.c: post-close silence, concurrent writer vs close race, and edge cases
 * (unattached writes, double close, re-attach).
 *
 *   log_stream_test.exe <empty directory>
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../core/log_stream.h"

#define RACE_CYCLES 250u
#define WAIT_TIMEOUT_MS 5000u
#define JOIN_TIMEOUT_MS 10000u

static unsigned checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

static wchar_t g_dir[MAX_PATH];

static const SYSTEMTIME k_stamp = { 2026, 12, 3, 30, 12, 34, 56, 789 };

static void make_path(wchar_t out[MAX_PATH], const wchar_t *name)
{
	_snwprintf(out, MAX_PATH, L"%ls\\%ls", g_dir, name);
	out[MAX_PATH - 1] = L'\0';
}

static char *read_text(const wchar_t *path, size_t *out_bytes)
{
	FILE *f;
	long n;
	char *buf;

	*out_bytes = 0;
	f = _wfopen(path, L"rb");
	if (f == NULL) return NULL;
	if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
	n = ftell(f);
	if (n < 0 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
	buf = (char *)malloc((size_t)n + 1u);
	if (buf == NULL) { fclose(f); return NULL; }
	*out_bytes = fread(buf, 1, (size_t)n, f);
	buf[*out_bytes] = '\0';
	fclose(f);
	return buf;
}

static int file_size(const wchar_t *path, unsigned long long *out_bytes)
{
	WIN32_FILE_ATTRIBUTE_DATA data;
	if (!GetFileAttributesExW(path, GetFileExInfoStandard, &data)) return 0;
	*out_bytes = ((unsigned long long)data.nFileSizeHigh << 32) | data.nFileSizeLow;
	return 1;
}

static void test_edge_cases(void)
{
	struct tpm_log_stream s = TPM_LOG_STREAM_INIT;
	wchar_t p1[MAX_PATH], p2[MAX_PATH], p3[MAX_PATH];
	FILE *f;
	char *text;
	size_t n = 0;

	/* Write and double close on an unattached stream must be safe no-ops; close also disables console output. */
	tpm_log_stream_write(&s, &k_stamp, "ignored-unattached");
	tpm_log_stream_set_console(&s, 1);
	CHECK(s.to_console == 1);
	tpm_log_stream_close(&s);
	tpm_log_stream_close(&s);
	CHECK(s.file == NULL && s.to_console == 0);

	/* Re-attach after close writes only to the newly attached file. */
	make_path(p1, L"reattach-1.log");
	make_path(p2, L"reattach-2.log");
	make_path(p3, L"reattach-3.log");
	DeleteFileW(p1);
	DeleteFileW(p2);
	DeleteFileW(p3);

	f = _wfopen(p1, L"w");
	CHECK(f != NULL);
	tpm_log_stream_attach(&s, f);
	tpm_log_stream_write(&s, &k_stamp, "first-file");
	tpm_log_stream_close(&s);
	tpm_log_stream_close(&s); /* double close after attach */

	f = _wfopen(p2, L"w");
	CHECK(f != NULL);
	tpm_log_stream_attach(&s, f);
	tpm_log_stream_write(&s, &k_stamp, "second-file");

	/* Attaching a third file over an open stream closes the previous stream cleanly. */
	f = _wfopen(p3, L"w");
	CHECK(f != NULL);
	tpm_log_stream_attach(&s, f);
	tpm_log_stream_write(&s, &k_stamp, "third-file");
	tpm_log_stream_close(&s);

	text = read_text(p1, &n);
	CHECK(text != NULL && strstr(text, "first-file") != NULL && strstr(text, "second-file") == NULL);
	free(text);

	text = read_text(p2, &n);
	CHECK(text != NULL && strstr(text, "second-file") != NULL && strstr(text, "third-file") == NULL);
	free(text);

	text = read_text(p3, &n);
	CHECK(text != NULL && strstr(text, "third-file") != NULL && strstr(text, "second-file") == NULL);
	free(text);

	CHECK(DeleteFileW(p1) != 0);
	CHECK(DeleteFileW(p2) != 0);
	CHECK(DeleteFileW(p3) != 0);
}

static void test_post_close_silence(void)
{
	struct tpm_log_stream s = TPM_LOG_STREAM_INIT;
	wchar_t path[MAX_PATH];
	FILE *f;
	char *before_text, *after_text;
	size_t before_bytes = 0, after_bytes = 0;
	unsigned i;

	make_path(path, L"silence.log");
	DeleteFileW(path);
	f = _wfopen(path, L"w");
	CHECK(f != NULL);
	if (f == NULL) return;

	tpm_log_stream_attach(&s, f);
	tpm_log_stream_write(&s, &k_stamp, "before");
	tpm_log_stream_close(&s);

	before_text = read_text(path, &before_bytes);
	CHECK(before_text != NULL && before_bytes > 0 && strstr(before_text, "before") != NULL);

	for (i = 0; i < 64u; i++) tpm_log_stream_write(&s, &k_stamp, "after");

	after_text = read_text(path, &after_bytes);
	CHECK(after_text != NULL && after_bytes == before_bytes);
	CHECK(after_text != NULL && strstr(after_text, "before") != NULL && strstr(after_text, "after") == NULL);

	free(before_text);
	free(after_text);
	CHECK(DeleteFileW(path) != 0);
}

struct race_ctx {
	struct tpm_log_stream stream;
	volatile LONG stop;
	volatile LONG writes;
};

static DWORD WINAPI writer_thread(LPVOID param)
{
	struct race_ctx *ctx = (struct race_ctx *)param;
	SYSTEMTIME t = k_stamp;

	while (InterlockedCompareExchange(&ctx->stop, 0, 0) == 0) {
		tpm_log_stream_write(&ctx->stream, &t, "worker-line");
		InterlockedIncrement(&ctx->writes);
	}
	return 0;
}

static int wait_for_writes(volatile LONG *writes, LONG start, LONG min_delta, DWORD timeout_ms)
{
	ULONGLONG t0 = GetTickCount64();

	while ((LONG)(InterlockedCompareExchange(writes, 0, 0) - start) < min_delta) {
		if (GetTickCount64() - t0 >= (ULONGLONG)timeout_ms) return 0;
		SwitchToThread();
	}
	return 1;
}

static void test_concurrent_writer_and_close(void)
{
	static struct race_ctx ctx;
	struct race_ctx init = { TPM_LOG_STREAM_INIT, 0, 0 };
	wchar_t path[MAX_PATH];
	HANDLE thread;
	unsigned cycle, bad_empty = 0, bad_post_write = 0, bad_delete = 0;

	ctx = init;
	make_path(path, L"race.log");
	DeleteFileW(path);

	thread = CreateThread(NULL, 0, writer_thread, &ctx, 0, NULL);
	CHECK(thread != NULL);
	if (thread == NULL) return;

	for (cycle = 0; cycle < RACE_CYCLES; cycle++) {
		FILE *f;
		LONG after_attach, after_close;
		unsigned long long size_closed = 0, size_later = 0;

		f = _wfopen(path, L"w");
		if (f == NULL) { CHECK(f != NULL); break; }

		tpm_log_stream_attach(&ctx.stream, f);
		/* Snapshot after attach: at most one in-flight pre-attach worker call can still increment writes,
		 * so >= 2 increments guarantees at least one write executed while f was attached. */
		after_attach = InterlockedCompareExchange(&ctx.writes, 0, 0);
		if (!wait_for_writes(&ctx.writes, after_attach, 2, WAIT_TIMEOUT_MS)) {
			fprintf(stderr, "FAIL: writer timed out before close at cycle %u; terminating process\n", cycle);
			fflush(stderr);
			ExitProcess(1);
		}

		tpm_log_stream_close(&ctx.stream);
		after_close = InterlockedCompareExchange(&ctx.writes, 0, 0);

		if (!file_size(path, &size_closed) || size_closed == 0) bad_empty++;

		/* Let the worker keep hammering write() while the stream is closed. */
		if (!wait_for_writes(&ctx.writes, after_close, 16, WAIT_TIMEOUT_MS)) {
			fprintf(stderr, "FAIL: writer timed out after close at cycle %u\n", cycle);
			CHECK(0);
			DeleteFileW(path);
			break;
		}

		if (!file_size(path, &size_later) || size_later != size_closed) bad_post_write++;
		if (!DeleteFileW(path)) bad_delete++;
	}

	InterlockedExchange(&ctx.stop, 1);
	if (WaitForSingleObject(thread, JOIN_TIMEOUT_MS) != WAIT_OBJECT_0) {
		fprintf(stderr, "FAIL: writer thread did not exit within %u ms; terminating process\n",
			(unsigned)JOIN_TIMEOUT_MS);
		fflush(stderr);
		ExitProcess(1);
	}
	CHECK(1);
	CloseHandle(thread);

	CHECK(bad_empty == 0);
	CHECK(bad_post_write == 0);
	CHECK(bad_delete == 0);
	CHECK(InterlockedCompareExchange(&ctx.writes, 0, 0) > (LONG)(RACE_CYCLES * 16u));
	printf("race: %u cycles, %ld worker writes (empty=%u, post_write=%u, delete_fail=%u)\n",
	       RACE_CYCLES, InterlockedCompareExchange(&ctx.writes, 0, 0), bad_empty, bad_post_write, bad_delete);
}

int wmain(int argc, wchar_t **argv)
{
	if (argc != 2) {
		printf("usage: log_stream_test <empty directory>\n");
		return 2;
	}
	_snwprintf(g_dir, MAX_PATH, L"%ls", argv[1]);
	g_dir[MAX_PATH - 1] = L'\0';
	CreateDirectoryW(g_dir, NULL);

	test_edge_cases();
	test_post_close_silence();
	test_concurrent_writer_and_close();

	printf("%s: log_stream %u checks, %u failures\n", failures ? "FAIL" : "PASS", checks, failures);
	return failures ? 1 : 0;
}
