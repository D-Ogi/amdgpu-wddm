/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Build the next street frame's rate image from the current HDR and depth.
// Offsets in FrameCB are checked in bench_common.h.
cbuffer FrameCB : register(b0) {
    row_major float4x4 invVP : packoffset(c4);
    row_major float4x4 prevVP : packoffset(c34);
    float4 optics : packoffset(c38);
    float4 planes : packoffset(c39);
};
cbuffer MapCB : register(b1) {
    uint2 sizePx;
    uint tileSize;
    uint resetHistory;
};
Texture2D<float4> hdr : register(t0);
Texture2D<float> depth : register(t1);
RWTexture2D<uint> candidates : register(u0);
RWTexture2D<uint> rates : register(u1);

groupshared float4 lo[64];
groupshared float4 hi[64];

// Sample the full tile with a one-pixel overlap to catch aligned edges.
// A negative alpha tags a moving car part. Keep all such pixels at 1x1.
[numthreads(8,8,1)]
void Classify(uint3 tile : SV_GroupID, uint3 lane : SV_GroupThreadID, uint i : SV_GroupIndex) {
    if (resetHistory != 0) {
        if (i == 0) candidates[tile.xy] = 0;
        return;
    }
    uint2 start = tile.xy * tileSize;
    uint2 end = min(start + tileSize + 1, sizePx);
    uint2 begin = max(start, 1u) - 1u;
    float4 low = 1e30, high = -1e30;
    for (uint y = begin.y + lane.y; y < end.y; y += 8) {
        for (uint x = begin.x + lane.x; x < end.x; x += 8) {
            uint2 p = uint2(x,y);
            float4 color = hdr[p];
            float d = depth[p];
            float z = planes.y * planes.z / max(planes.z - d * (planes.z - planes.y), 1e-4);
            float3 rgb = max(color.rgb, 0.0);
            float4 sampleValue = float4(rgb / (1.0 + rgb), z);
            if (color.a < -0.5 || !all(isfinite(color)) || !isfinite(z)) {
                low = 0;
                high = 1e30;
            }
            low = min(low, sampleValue);
            high = max(high, sampleValue);
        }
    }
    lo[i] = low;
    hi[i] = high;
    [unroll] for (uint step = 32; step > 0; step >>= 1) {
        GroupMemoryBarrierWithGroupSync();
        if (i < step) {
            lo[i] = min(lo[i], lo[i + step]);
            hi[i] = max(hi[i], hi[i + step]);
        }
    }
    if (i != 0) return;
    float4 span = hi[0] - lo[0];
    float nearest = lo[0].w;
    float focus = max(optics.x, 1.0);
    float deadzone = lerp(0.55, 3.2, saturate((focus - 4.0) / 6.0));
    float blur = max(nearest - focus - deadzone, 0.0) * optics.y * 2.4 / max(nearest, 0.8);
    uint2 center = min(start + tileSize / 2, sizePx - 1u);
    float2 ndc = (float2(center) + 0.5) / sizePx * float2(2,-2) + float2(-1,1);
    float4 world = mul(float4(ndc, depth[center], 1), invVP);
    float4 old = mul(world, prevVP);
    float2 shift = abs(old.xy / max(old.w, 1e-6) - ndc) * 0.5 * sizePx;
    bool safe = all(span.rgb < 0.075) && span.w < 0.1 * nearest &&
                blur > 0.015 && old.w > 0 && all(shift < 0.5 * tileSize);
    candidates[tile.xy] = safe ? 1u : 0u;
}

// Dispatch after a UAV barrier on candidates. A single detailed neighbor
// protects this tile too. The D3D12 backend supplies the native rate code.
cbuffer RateCB : register(b2) { uint coarseCode; };
[numthreads(8,8,1)]
void ExpandDetail(uint3 tid : SV_DispatchThreadID) {
    uint2 grid = (sizePx + tileSize - 1) / tileSize;
    if (any(tid.xy >= grid)) return;
    uint safe = 1;
    [unroll] for (int dy = -1; dy <= 1; ++dy)
        [unroll] for (int dx = -1; dx <= 1; ++dx)
            safe &= candidates[clamp(int2(tid.xy) + int2(dx,dy), 0, int2(grid)-1)];
    rates[tid.xy] = safe ? coarseCode : 0;
}
