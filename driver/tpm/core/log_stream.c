/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM */
/* Synchronized log stream for tpmcored so shutdown never closes a FILE under a detached thread. */
#include "log_stream.h"

void tpm_log_stream_set_console(struct tpm_log_stream *s, int enabled)
{
	if (s == NULL) return;
	AcquireSRWLockExclusive(&s->lock);
	s->to_console = enabled ? 1 : 0;
	ReleaseSRWLockExclusive(&s->lock);
}

void tpm_log_stream_attach(struct tpm_log_stream *s, FILE *file)
{
	if (s == NULL) {
		if (file != NULL) fclose(file);
		return;
	}
	AcquireSRWLockExclusive(&s->lock);
	if (s->file != NULL && s->file != file) fclose(s->file);
	s->file = file;
	ReleaseSRWLockExclusive(&s->lock);
}

void tpm_log_stream_write(struct tpm_log_stream *s, const SYSTEMTIME *t, const char *line)
{
	if (s == NULL || t == NULL || line == NULL) return;
	AcquireSRWLockExclusive(&s->lock);
	if (s->to_console) {
		printf("%02u:%02u:%02u.%03uZ %s\n", t->wHour, t->wMinute, t->wSecond, t->wMilliseconds, line);
		fflush(stdout);
	}
	if (s->file != NULL) {
		fprintf(s->file, "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ %s\n", t->wYear, t->wMonth, t->wDay, t->wHour,
			t->wMinute, t->wSecond, t->wMilliseconds, line);
		fflush(s->file);
	}
	ReleaseSRWLockExclusive(&s->lock);
}

void tpm_log_stream_close(struct tpm_log_stream *s)
{
	if (s == NULL) return;
	AcquireSRWLockExclusive(&s->lock);
	s->to_console = 0;
	if (s->file != NULL) {
		fclose(s->file);
		s->file = NULL;
	}
	ReleaseSRWLockExclusive(&s->lock);
}
