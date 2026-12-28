/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* The HIP device and its callers share one address for each profile. */
#include "kmt_blobs.h"

const struct bc250hsa_profile bc250hsa_profiles[] = {
    { BC250HSA_GFX1013_IP_DISC_VER },
    { BC250HSA_GFX1103_IP_DISC_VER }
};

const struct bc250hsa_profile* bc250hsa_caps_profile(const uint8_t* caps, uint32_t bytes)
{
    uint32_t gfx = bc250hsa_caps_discovery(caps, bytes);
    uint32_t i;
    for (i = 0; i < sizeof(bc250hsa_profiles) / sizeof(bc250hsa_profiles[0]); ++i) {
        if (bc250hsa_profiles[i].discovery == gfx) {
            return &bc250hsa_profiles[i];
        }
    }
    return 0;
}
