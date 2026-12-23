/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * The Windows side of the identity of a volume (volume.h): volume_win32.c. The TPM core and the library of the
 * installer use it. The stage does not: it has no C library with wide characters.
 */
#ifndef BC250_VOLUME_WIN32_H
#define BC250_VOLUME_WIN32_H
#include <stddef.h>
#include <wchar.h>
#include "volume.h"

/* Gives the identity of the volume that a volume name opens (\\?\Volume{...}\). Returns 1 when the volume is a
 * GPT partition or an MBR partition of this computer, 0 when it is of another kind or does not answer. */
int bc250_volume_of(const wchar_t *name, struct bc250_volume *out);

/* Writes the volume name (\\?\Volume{...}\) of the volume with this identity into out, cap wide characters at
 * most. Returns 1 when a volume of this computer has the identity. The name ends with a backslash. */
int bc250_volume_locate(const struct bc250_volume *v, wchar_t *out, size_t cap);

#endif
