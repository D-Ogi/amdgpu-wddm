/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM */
/* Synchronized log stream for tpmcored so shutdown never closes a FILE under a detached thread. */
#ifndef BC250_TPM_LOG_STREAM_H
#define BC250_TPM_LOG_STREAM_H

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>

struct tpm_log_stream {
	SRWLOCK lock;
	FILE *file;
	int to_console;
};

#define TPM_LOG_STREAM_INIT { SRWLOCK_INIT, NULL, 0 }

void tpm_log_stream_set_console(struct tpm_log_stream *s, int enabled);
void tpm_log_stream_attach(struct tpm_log_stream *s, FILE *file);
void tpm_log_stream_write(struct tpm_log_stream *s, const SYSTEMTIME *t, const char *line);
void tpm_log_stream_close(struct tpm_log_stream *s);

#endif
