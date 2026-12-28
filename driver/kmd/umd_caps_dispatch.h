/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Pure-C, WDK-free KMD graphics-family capability dispatch for DXGKQAITYPE_UMDRIVERPRIVATE
 * and per-device GPU timestamp counter frequency (ADR 0022).
 *
 * Keeps Cyan Skillfish / Oberon (GC 10.1.3) byte-identical to umd_caps_blob, dispatches
 * Phoenix / Hawk Point (GC 11.0.x) to bc250_umd_caps_build_phoenix(), and fails closed
 * for any unknown or unimplemented graphics family so BC-250 capability bytes can never
 * leak onto another GPU. */
#ifndef BC250_UMD_CAPS_DISPATCH_H
#define BC250_UMD_CAPS_DISPATCH_H

#include <stddef.h>

#include "asic_ip.h"
#include "gpu_clock.h"
#include "umd_caps.h"
#include "../contract/bc250_umd_caps_phoenix.h"

#if defined(_MSC_VER)
#define BC250_UMD_CAPS_DISPATCH_INLINE static __inline
#else
#define BC250_UMD_CAPS_DISPATCH_INLINE static inline
#endif

typedef enum _BC250_UMD_CAPS_FAMILY {
    BC250_UMD_CAPS_FAMILY_NONE = 0,
    BC250_UMD_CAPS_FAMILY_GC_10_1_3 = 1,
    BC250_UMD_CAPS_FAMILY_PHOENIX = 2
} BC250_UMD_CAPS_FAMILY;

/* Map a profile's packed GC IP version to its UMD capability serialization family.
 * Only Cyan Skillfish / Oberon (GC 10.1.3) and Phoenix / Hawk Point APUs (GC 11.0.1,
 * GC 11.0.4) are admitted; discrete RDNA3 GPUs (GC 11.0.0/2/3) and unknown versions
 * fail closed (BC250_UMD_CAPS_FAMILY_NONE). */
BC250_UMD_CAPS_DISPATCH_INLINE BC250_UMD_CAPS_FAMILY Bc250UmdCapsFamilyOf(unsigned gcVersion)
{
    if (gcVersion == BC250_IP_VERSION(10, 1, 3)) {
        return BC250_UMD_CAPS_FAMILY_GC_10_1_3;
    }
    if (gcVersion == BC250_IP_VERSION(11, 0, 1) || gcVersion == BC250_IP_VERSION(11, 0, 4)) {
        return BC250_UMD_CAPS_FAMILY_PHOENIX;
    }
    return BC250_UMD_CAPS_FAMILY_NONE;
}

BC250_UMD_CAPS_DISPATCH_INLINE int Bc250UmdCapsRangesOverlap(
    const void* a, size_t aBytes, const void* b, size_t bBytes)
{
    size_t aStart = (size_t)a;
    size_t bStart = (size_t)b;
    size_t aEnd = aStart + aBytes;
    size_t bEnd = bStart + bBytes;
    if (aBytes == 0u || bBytes == 0u) {
        return 0;
    }
    /* Reject address wrap-around as unsafe overlap. */
    if (aEnd < aStart || bEnd < bStart) {
        return 1;
    }
    return (aStart < bEnd && bStart < aEnd) ? 1 : 0;
}

/* Build a 1472-byte version-3 Phoenix/Hawk Point capability blob into caller-owned
 * scratch storage and copy it to out only on BC250_PHX_CAPS_OK.
 *
 * On any failure (null pointer, overlapping buffers, short buffer, nodeCount mismatch,
 * or invalid Phoenix caps fields), out is left completely untouched. */
BC250_UMD_CAPS_DISPATCH_INLINE int Bc250UmdCapsFillPhoenix(
    const struct bc250_phoenix_caps_input* in,
    unsigned nodeCount,
    struct bc250_umd_private* scratch,
    void* out,
    unsigned long bytes)
{
    struct bc250_phoenix_caps_input staged;
    unsigned i;
    int rc;

    if (in == 0 || scratch == 0 || out == 0 || bytes < UMD_CAPS_BYTES) {
        return BC250_PHX_CAPS_ERR_NULL;
    }
    if (Bc250UmdCapsRangesOverlap(scratch, sizeof(*scratch), out, UMD_CAPS_BYTES) ||
        Bc250UmdCapsRangesOverlap(in, sizeof(*in), out, UMD_CAPS_BYTES) ||
        Bc250UmdCapsRangesOverlap(in, sizeof(*in), scratch, sizeof(*scratch))) {
        return BC250_PHX_CAPS_ERR_NULL;
    }

    staged = *in;
    if (nodeCount <= 2u) {
        if ((staged.submittable_node_mask & (1u << 2u)) != 0u) {
            return BC250_PHX_CAPS_ERR_NODE_MASK;
        }
    } else if ((staged.submittable_node_mask & (1u << 2u)) == 0u) {
        unsigned anyMaxIbs = 0u;
        for (i = 0u; i < BC250_UMD_HW_IP_MAX; i++) {
            anyMaxIbs |= staged.max_submitted_ibs[i];
        }
        if (anyMaxIbs == 0u || staged.max_submitted_ibs[AMDGPU_HW_IP_COMPUTE] != 0u) {
            staged.submittable_node_mask |= (1u << 2u);
        }
    }
    if (nodeCount <= 3u) {
        if ((staged.submittable_node_mask & (1u << 3u)) != 0u) {
            return BC250_PHX_CAPS_ERR_NODE_MASK;
        }
        staged.expose_vcn_ip = 0u;
        staged.max_submitted_ibs[AMDGPU_HW_IP_VCN_ENC] = 0u;
    } else if (staged.expose_vcn_ip != 0u && staged.vcn_fw_version != 0u) {
        staged.submittable_node_mask |= (1u << 3u);
    }
    if ((staged.flags & ~BC250_PHX_ALLOWED_FLAGS) == 0u) {
        staged.flags |= BC250_UMD_F_MULTI_IB_SUBMIT;
    }

    rc = bc250_umd_caps_build_phoenix(&staged, scratch);
    if (rc != BC250_PHX_CAPS_OK) {
        return rc;
    }
    {
        const unsigned char* src = (const unsigned char*)scratch;
        unsigned char* dst = (unsigned char*)out;
        for (i = 0u; i < (unsigned)sizeof(*scratch); i++) {
            dst[i] = src[i];
        }
    }
    return BC250_PHX_CAPS_OK;
}

/* Per-device GPU timestamp counter frequency in Hz. Uses live Phoenix kHz when valid,
 * Phoenix APU spread-spectrum default (99.81 MHz) for Phoenix/Hawk Point when unset,
 * and the Cyan Skillfish counter frequency for GC 10.1.3 and unknown-family fallbacks. */
BC250_UMD_CAPS_DISPATCH_INLINE unsigned long long Bc250DeviceGpuCounterHz(
    unsigned gcVersion,
    int phoenixCapsValid,
    unsigned phoenixCounterKhz)
{
    if (Bc250UmdCapsFamilyOf(gcVersion) == BC250_UMD_CAPS_FAMILY_PHOENIX) {
        if (phoenixCapsValid != 0 && phoenixCounterKhz != 0u) {
            return UmdCapsDeviceGpuCounterHz(phoenixCounterKhz);
        }
        return BC250_CLOCK_TSC_PHOENIX_SPREAD_HZ;
    }
    return UmdCapsGpuCounterHz();
}

#endif /* BC250_UMD_CAPS_DISPATCH_H */
