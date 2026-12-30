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
        // Keep x and y from the same fragment, with zero reserved for "none".
        uint2 pos = uint2(input.clipPos.xy);
        uint packed = ((pos.y << 16) | pos.x) + 1u;
        observed.InterlockedMax(4, packed, unused);
    }
    return color;
}
