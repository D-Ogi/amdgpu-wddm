/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Base caps template for DXGKQAITYPE_UMDRIVERPRIVATE. WDDM replaces its historical
// firmware, CU and local memory fields with this session's metadata and geometry.
//
// The bytes live in umd_caps.c. They are bc250_unitA_blob(BC250_MUTATE_NONE) from
// driver/contract/test/bc250_caps_unitA.c, copied once, not retyped. driver/kmd/test/run_umd_caps.ps1
// builds that filler and refuses the run if these bytes are no longer what it produces.
// Do not edit umd_caps.c by hand. Regenerate it with that script's -Generate switch.
#pragma once
#include "../contract/bc250_adapter_identity.h"
#include "../contract/bc250_caps_query.h"

#define UMD_CAPS_BYTES 1472u
// offsetof(bc250_umd_private, firmware), checked by umd_caps_test.c.
#define UMD_CAPS_FIRMWARE_OFFSET 1208u
// The CU fields of the device block, which follow the CU mode (cumode.c). offsetof(bc250_umd_private,
// device.cu_active_number, .cu_ao_mask, .cu_bitmap, .cu_ao_bitmap), checked by umd_caps_test.c.
#define UMD_CAPS_CU_ACTIVE_OFFSET 64u
#define UMD_CAPS_CU_AO_MASK_OFFSET 68u
#define UMD_CAPS_CU_BITMAP_OFFSET 72u
#define UMD_CAPS_CU_AO_BITMAP_OFFSET 288u

// offsetof(bc250_umd_private, memory.{vram,cpu_accessible_vram}.total_heap_size),
// checked by umd_caps_test.c. WDDM replaces these capture values with the
// application segment's capacity. CPU-visible VRAM is the same pool, not extra memory.
#define UMD_CAPS_VRAM_TOTAL_OFFSET 464u
#define UMD_CAPS_VISIBLE_VRAM_TOTAL_OFFSET 496u

// offsetof(bc250_umd_private, device.gpu_counter_freq) in kHz, checked by umd_caps_test.c. The UMD reads its
// timestamp frequency from here, so CalibrateGpuClock (wddm.c, BD-056) reports the same number from the same bytes
// instead of a second literal.
#define UMD_CAPS_GPU_COUNTER_FREQ_OFFSET 44u

// offsetof(bc250_umd_private, flags), checked by umd_caps_test.c. WDDM sets runtime capability bits
// (such as multi-IB BC2S submission) at query time while keeping umd_caps_blob byte-identical to unit A.
#define UMD_CAPS_FLAGS_OFFSET 12u
#define UMD_CAPS_F_MULTI_IB_SUBMIT 0x00000010u

// offsetof(bc250_umd_private, submittable_node_mask), checked by umd_caps_test.c. The template says node 0 only;
// WDDM sets the bit of each further node a UMD may submit to at query time (wddm.c, node 2).
#define UMD_CAPS_SUBMITTABLE_NODE_MASK_OFFSET 1408u

extern const unsigned char umd_caps_blob[UMD_CAPS_BYTES];

// Set FlagBits in flags of a caps copy of Bytes bytes (little-endian, as the UMD reads it).
static __inline void UmdCapsSetFlags(void* Caps, unsigned long Bytes, unsigned long FlagBits)
{
    unsigned char* p;
    unsigned long cur;
    if (Caps == 0 || Bytes < UMD_CAPS_FLAGS_OFFSET + 4u) return;
    p = (unsigned char*)Caps + UMD_CAPS_FLAGS_OFFSET;
    cur = (unsigned long)p[0] | ((unsigned long)p[1] << 8) | ((unsigned long)p[2] << 16) |
          ((unsigned long)p[3] << 24);
    cur |= FlagBits;
    p[0] = (unsigned char)(cur & 0xFFu);
    p[1] = (unsigned char)((cur >> 8) & 0xFFu);
    p[2] = (unsigned char)((cur >> 16) & 0xFFu);
    p[3] = (unsigned char)((cur >> 24) & 0xFFu);
}

// Set Node's bit in submittable_node_mask of a caps copy of Bytes bytes (little-endian, as the UMD reads it).
static __inline void UmdCapsOpenNode(void* Caps, unsigned long Bytes, unsigned Node)
{
    unsigned char* p;
    if (Caps == 0 || Node >= 32u || Bytes < UMD_CAPS_SUBMITTABLE_NODE_MASK_OFFSET + 4u) return;
    p = (unsigned char*)Caps + UMD_CAPS_SUBMITTABLE_NODE_MASK_OFFSET;
    p[Node / 8u] |= (unsigned char)(1u << (Node % 8u));
}

// device.gpu_counter_freq in Hz (the blob is little-endian, as the UMD reads it).
static __inline unsigned long long UmdCapsGpuCounterHz(void)
{
    const unsigned char* p = umd_caps_blob + UMD_CAPS_GPU_COUNTER_FREQ_OFFSET;
    return ((unsigned long long)p[0] | (unsigned long long)p[1] << 8 | (unsigned long long)p[2] << 16 |
            (unsigned long long)p[3] << 24) * 1000ull;
}

// Per-device GPU timestamp counter frequency in Hz: live non-zero kHz when populated by the
// adapter start procedure, otherwise the 100 MHz baseline from umd_caps_blob. Safe at any IRQL.
static __inline unsigned long long UmdCapsDeviceGpuCounterHz(unsigned counterFreqKhz)
{
    return counterFreqKhz != 0u ? (unsigned long long)counterFreqKhz * 1000ull : UmdCapsGpuCounterHz();
}

#if UMD_CAPS_BYTES != BC250_ADAPTER_IDENTITY_OFFSET
#error Adapter identity trailer must follow the legacy caps exactly
#endif
