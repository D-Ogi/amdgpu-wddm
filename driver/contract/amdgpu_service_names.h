/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Canonical kernel-mode display driver service names and priority-ordered
   rank lookup shared across user-mode state and discovery code. */
#pragma once

#include <stddef.h>
#include <wchar.h>

#define AMDGPU_KMD_SERVICE_COUNT 2u

#if defined(__cplusplus)
#define AMDGPU_KMD_SERVICE_INLINE static inline
#elif defined(_MSC_VER) && !defined(__clang__)
#define AMDGPU_KMD_SERVICE_INLINE static __inline
#else
#define AMDGPU_KMD_SERVICE_INLINE static inline
#endif

/* Priority-ordered kernel-mode display driver service names:
   index 0 is the primary name ("nagyu"); index 1 is the legacy name
   ("bc250kmd") retained during migration and rollback. */
AMDGPU_KMD_SERVICE_INLINE const wchar_t *amdgpu_kmd_service_name(size_t index)
{
    static const wchar_t *const kNames[AMDGPU_KMD_SERVICE_COUNT] = {
        L"nagyu",
        L"bc250kmd",
    };
    return index < AMDGPU_KMD_SERVICE_COUNT ? kNames[index] : NULL;
}

/* Locale-independent ASCII case-insensitive exact wide-string comparison. */
AMDGPU_KMD_SERVICE_INLINE int amdgpu_kmd_ascii_ieq_w(const wchar_t *a, const wchar_t *b)
{
    size_t i;
    if (!a || !b) {
        return 0;
    }
    for (i = 0;; ++i) {
        wchar_t ca = a[i];
        wchar_t cb = b[i];
        if (ca >= L'A' && ca <= L'Z') {
            ca = (wchar_t)(ca - L'A' + L'a');
        }
        if (cb >= L'A' && cb <= L'Z') {
            cb = (wchar_t)(cb - L'A' + L'a');
        }
        if (ca != cb) {
            return 0;
        }
        if (ca == L'\0') {
            return 1;
        }
    }
}

/* Priority rank of a service name: 0 for primary ("nagyu"), 1 for legacy
   ("bc250kmd"), or -1 when NULL, empty, or not one of our KMD services. */
AMDGPU_KMD_SERVICE_INLINE int amdgpu_kmd_service_rank(const wchar_t *service)
{
    size_t i;
    if (!service || !service[0]) {
        return -1;
    }
    for (i = 0; i < AMDGPU_KMD_SERVICE_COUNT; ++i) {
        if (amdgpu_kmd_ascii_ieq_w(service, amdgpu_kmd_service_name(i))) {
            return (int)i;
        }
    }
    return -1;
}
