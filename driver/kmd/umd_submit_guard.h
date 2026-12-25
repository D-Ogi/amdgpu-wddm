/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Pure-C KMD graphics-family admission guard for UMD context creation and virtual IB submission
 * (ADR 0022). Old user-mode clients may still emit GFX10 packets or HIP streams; the kernel
 * driver refuses UMD contexts and virtual submissions for graphics families whose ring submission
 * path is not implemented in this binary. */
#ifndef BC250_UMD_SUBMIT_GUARD_H
#define BC250_UMD_SUBMIT_GUARD_H

#include "asic_ip.h"

#if defined(_MSC_VER)
#define BC250_UMD_GUARD_INLINE static __inline
#else
#define BC250_UMD_GUARD_INLINE static inline
#endif

/* Returns 1 if this KMD's UMD GFX/compute ring submitter supports the given GC IP version.
 * GC 10.1.3 (Cyan Skillfish / Oberon) is supported everywhere; GC 11.0.1 (Phoenix) is admitted
 * only in lab Phoenix KMD builds. */
BC250_UMD_GUARD_INLINE int Bc250UmdSubmitFamilySupported(unsigned gcVersion)
{
    if (gcVersion == BC250_IP_VERSION(10, 1, 3)) return 1;
#if defined(AMDGPU_WDDM_LAB_FLAVOUR) && defined(AMDGPU_WDDM_PHOENIX_KMD)
    if (gcVersion == BC250_IP_VERSION(11, 0, 1)) return 1;
#endif
    return 0;
}

/* Returns 1 if DxgkDdiCreateContext may proceed for the given GC version and context class.
 * Non-UMD contexts (empty private data: GDI, VidMm paging, system) are not gated here. */
BC250_UMD_GUARD_INLINE int Bc250UmdContextAdmitted(unsigned gcVersion, int isUmdContext)
{
    return isUmdContext ? Bc250UmdSubmitFamilySupported(gcVersion) : 1;
}

#endif
