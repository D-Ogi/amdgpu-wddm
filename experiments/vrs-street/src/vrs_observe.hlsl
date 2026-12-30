/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "shaders_world.hlsl"

// Only diagnostic opaque draws bind this UAV. Each frame has its own record.
// Record the final rate delivered to active lanes, including unexpected codes.
RWByteAddressBuffer observed : register(u0, space1);
float4 PS_Observe(VSSceneOut input, bool front : SV_IsFrontFace,
                  uint rate : SV_ShadingRate) : SV_Target
{
    float4 color = PS_WorldScene(input, front);
    uint mask = rate == 0 ? 1u : (rate == 5 ? 2u : 4u);
    uint unused;
    observed.InterlockedOr(0, mask, unused);
    if (rate == 5) {
        // SV_Position is at the center of the full coarse pixel. At an odd
        // right or bottom edge, report an in-bounds point in the same VRS tile.
        uint2 pos = min(uint2(input.clipPos.xy), uint2(gResAspect.xy) - 1u);
        // Keep x and y together and reserve zero for "none".
        uint packed = ((pos.y << 16) | pos.x) + 1u;
        observed.InterlockedMax(4, packed, unused);
    }
    return color;
}
