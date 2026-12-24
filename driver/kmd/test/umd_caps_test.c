/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The bytes baked into the driver must be the filler's honest blob, not a second transcription.
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "../umd_caps.h"
#include "../../contract/bc250_umd_private.h"
#include "../../../compute/hip/bc250hsa/kmt_blobs.h"
#include "bc250_caps_test.h"

static int g_failures;

#define CHECK(cond) \
    do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_failures++; } } while (0)

int main(void)
{
    uint32_t size = 0;
    const unsigned char* live = (const unsigned char*)bc250_unitA_blob(BC250_MUTATE_NONE, &size);
    const struct bc250_umd_private* baked = (const struct bc250_umd_private*)umd_caps_blob;

    CHECK(offsetof(struct bc250_umd_private, memory.vram.total_heap_size) == UMD_CAPS_VRAM_TOTAL_OFFSET);
    CHECK(offsetof(struct bc250_umd_private, memory.cpu_accessible_vram.total_heap_size) == UMD_CAPS_VISIBLE_VRAM_TOTAL_OFFSET);
    CHECK(size == UMD_CAPS_BYTES);
    CHECK(sizeof(struct bc250_umd_firmware)==64);
    CHECK(offsetof(struct bc250_umd_private,firmware)==UMD_CAPS_FIRMWARE_OFFSET);
    CHECK(sizeof(struct bc250_umd_private) == UMD_CAPS_BYTES);
    CHECK(live != NULL);
    CHECK(memcmp(live, umd_caps_blob, UMD_CAPS_BYTES) == 0);
    CHECK(baked->magic == BC250_UMD_PRIVATE_MAGIC);
    CHECK(baked->version == BC250_UMD_PRIVATE_VERSION);
    CHECK(baked->size == UMD_CAPS_BYTES);
    CHECK(baked->submittable_node_mask == 0x1u);
    CHECK(offsetof(struct bc250_umd_private, flags) == UMD_CAPS_FLAGS_OFFSET);
    CHECK(BC250_UMD_F_MULTI_IB_SUBMIT == UMD_CAPS_F_MULTI_IB_SUBMIT);
    CHECK(offsetof(struct bc250_umd_private, submittable_node_mask) == BC250_UMD_PRIVATE_SIZE_V2);
    CHECK(offsetof(struct bc250_umd_private, submittable_node_mask) == UMD_CAPS_SUBMITTABLE_NODE_MASK_OFFSET);
    // Node 2 opened and multi-IB flag set on a copy: only those fields move, and short buffers are untouched.
    {
        static unsigned char copy[UMD_CAPS_BYTES];
        const struct bc250_umd_private* view = (const struct bc250_umd_private*)copy;
        unsigned i, changed = 0;
        memcpy(copy, umd_caps_blob, UMD_CAPS_BYTES);
        UmdCapsOpenNode(copy, UMD_CAPS_BYTES, 2u);
        CHECK(view->submittable_node_mask == 0x5u);
        for (i = 0; i < UMD_CAPS_BYTES; i++) changed += copy[i] != umd_caps_blob[i];
        CHECK(changed == 1u);
        UmdCapsOpenNode(copy, UMD_CAPS_SUBMITTABLE_NODE_MASK_OFFSET + 3u, 3u);   // too short: no write
        CHECK(view->submittable_node_mask == 0x5u);
        UmdCapsSetFlags(copy, UMD_CAPS_FLAGS_OFFSET + 3u, UMD_CAPS_F_MULTI_IB_SUBMIT);   // too short: no write
        CHECK((view->flags & BC250_UMD_F_MULTI_IB_SUBMIT) == 0u);
        UmdCapsSetFlags(copy, UMD_CAPS_BYTES, UMD_CAPS_F_MULTI_IB_SUBMIT);
        CHECK((view->flags & BC250_UMD_F_MULTI_IB_SUBMIT) == BC250_UMD_F_MULTI_IB_SUBMIT);
        CHECK(view->flags == (baked->flags | BC250_UMD_F_MULTI_IB_SUBMIT));
    }

    // The CU fields cumode.c patches at QueryAdapterInfo, and the stock the template holds there: what
    // bc250_cu_info_from_wgps() yields for WGPs 0-2 of every shader array (cu_mode_test.c checks that side).
    CHECK(offsetof(struct bc250_umd_private, device.cu_active_number) == UMD_CAPS_CU_ACTIVE_OFFSET);
    CHECK(offsetof(struct bc250_umd_private, device.cu_ao_mask) == UMD_CAPS_CU_AO_MASK_OFFSET);
    CHECK(offsetof(struct bc250_umd_private, device.cu_bitmap) == UMD_CAPS_CU_BITMAP_OFFSET);
    CHECK(offsetof(struct bc250_umd_private, device.cu_ao_bitmap) == UMD_CAPS_CU_AO_BITMAP_OFFSET);
    CHECK(sizeof(baked->device.cu_bitmap) == 64 && sizeof(baked->device.cu_ao_bitmap) == 64);
    CHECK(baked->device.cu_active_number == 24u);
    CHECK(baked->device.cu_ao_mask == 0x3F3F3F3Fu);
    {
        unsigned i, j;
        for (i = 0; i < 4; i++)
            for (j = 0; j < 4; j++) {
                CHECK(baked->device.cu_bitmap[i][j] == (i < 2 && j < 2 ? 0x3Fu : 0u));
                CHECK(baked->device.cu_ao_bitmap[i][j] == (i < 2 && j < 2 ? 0x3Fu : 0u));
            }
    }

    // BD-056: CalibrateGpuClock's frequency is this field, read through UmdCapsGpuCounterHz (unit A, E13b4: 100 MHz).
    CHECK(offsetof(struct bc250_umd_private, device.gpu_counter_freq) == UMD_CAPS_GPU_COUNTER_FREQ_OFFSET);
    CHECK(baked->device.gpu_counter_freq == 100000u);
    CHECK(UmdCapsGpuCounterHz() == (unsigned long long)baked->device.gpu_counter_freq * 1000ull);

    // Cross-check bc250hsa restated GC 10.1.3 family-guard offsets and predicate against the real baked BC-250 blob.
    CHECK(offsetof(struct bc250_umd_private, hw_ip[AMDGPU_HW_IP_GFX].ip_discovery_version) ==
          BC250HSA_CAPS_OFF_GFX_IP_DISC_VER);
    CHECK(offsetof(struct bc250_umd_private, hw_ip_mask) == BC250HSA_CAPS_OFF_HW_IP_MASK);
    CHECK(baked->hw_ip[AMDGPU_HW_IP_GFX].ip_discovery_version == BC250HSA_GFX1013_IP_DISC_VER);
    CHECK((baked->hw_ip_mask & (1u << AMDGPU_HW_IP_GFX)) != 0u);
    CHECK(bc250hsa_caps_is_gfx1013(umd_caps_blob) == 1);
    {
        static unsigned char copy[UMD_CAPS_BYTES];
        struct bc250_umd_private* view = (struct bc250_umd_private*)copy;
        memcpy(copy, umd_caps_blob, UMD_CAPS_BYTES);
        view->hw_ip[AMDGPU_HW_IP_GFX].ip_discovery_version = 0x000B0001u;
        CHECK(bc250hsa_caps_is_gfx1013(copy) == 0);
    }

    if (g_failures == 0) { printf("umd_caps_test: all cases passed\n"); return 0; }
    fprintf(stderr, "umd_caps_test: %d case(s) failed\n", g_failures);
    return 1;
}
