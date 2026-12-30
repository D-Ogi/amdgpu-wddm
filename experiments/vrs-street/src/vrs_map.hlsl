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

// Probes occupy the right half of the mask. Only the left half changes
// during Classify, so all lanes of a tile see the same decision.
uint2 ProbeAddress(uint2 tile) {
    return tile + uint2((sizePx.x + tileSize - 1) / tileSize, 0);
}

// Monotone in d only when 0 < planes.y < planes.z.
float LinearDepth(float d) {
    return planes.y * planes.z / max(planes.z - d * (planes.z - planes.y), 1e-4);
}

bool Blurred(float nearest) {
    float focus = max(optics.x, 1.0);
    float deadzone = lerp(0.55, 3.2, saturate((focus - 4.0) / 6.0));
    float blur = max(nearest - focus - deadzone, 0.0) * optics.y * 2.4 / max(nearest, 0.8);
    return blur > 0.015;
}

bool Stable(uint2 center, float d) {
    float2 ndc = (float2(center) + 0.5) / sizePx * float2(2,-2) + float2(-1,1);
    float4 world = mul(float4(ndc, d, 1), invVP);
    float4 old = mul(world, prevVP);
    float2 shift = abs(old.xy / max(old.w, 1e-6) - ndc) * 0.5 * sizePx;
    return old.w > 0 && all(shift < 0.5 * tileSize);
}

// HDR is RGBA16F and the scene depth is in [0,1]. Both transforms are
// monotone, so only the extrema need tone mapping and depth conversion.
void Include(float4 color, float d, inout float4 low, inout float4 high) {
    float4 value = float4(color.rgb, d);
    low = min(low, value);
    high = max(high, value);
    // Negative alpha tags a moving car part. Force the color test to fail.
    if (color.a < -0.5 || !all(isfinite(color)) || !isfinite(d)) {
        low.x = 0;
        high.x = 1e30;
    }
}

bool SafeRange(float4 low, float4 high) {
    float3 a = max(low.rgb, 0.0);
    float3 b = max(high.rgb, 0.0);
    float3 span = b / (1.0 + b) - a / (1.0 + a);
    float nearest = LinearDepth(low.w);
    float farthest = LinearDepth(high.w);
    return all(span < 0.075) && farthest - nearest < 0.1 * nearest &&
           isfinite(nearest) && isfinite(farthest) && Blurred(nearest);
}

// One thread per tile. Adding samples cannot narrow the range or move
// the nearest surface farther away. A subset can only reject a tile.
[numthreads(8,8,1)]
void Probe(uint3 tid : SV_DispatchThreadID) {
    uint2 start = tid.xy * tileSize;
    if (any(start >= sizePx)) return;
    uint2 dst = ProbeAddress(tid.xy);
    if (resetHistory != 0) {
        candidates[dst] = 0;
        return;
    }
    uint2 center = min(start + tileSize / 2, sizePx - 1u);
    float d = depth[center];
    [branch] if (!isfinite(d) || !Blurred(LinearDepth(d)) || !Stable(center, d)) {
        candidates[dst] = 0;
        return;
    }

    uint2 first = max(start, 1u) - 1u;
    uint2 last = min(start + tileSize, sizePx - 1u);
    float4 low = 1e30, high = -1e30;
    Include(hdr[center], d, low, high);
    [unroll] for (uint i = 0; i < 4; ++i) {
        uint2 p = uint2((i & 1) ? last.x : first.x, (i & 2) ? last.y : first.y);
        Include(hdr[p], depth[p], low, high);
    }
    candidates[dst] = SafeRange(low, high) ? 1u : 0u;
}

groupshared float4 lo[32];
groupshared float4 hi[32];

// Only a complete scan of the tile and its one-pixel border can pass.
[numthreads(8,4,1)]
void Classify(uint3 tile : SV_GroupID, uint3 lane : SV_GroupThreadID, uint i : SV_GroupIndex) {
    [branch] if (!candidates[ProbeAddress(tile.xy)]) {
        if (i == 0) candidates[tile.xy] = 0;
        return;
    }
    uint2 start = tile.xy * tileSize;
    uint2 end = min(start + tileSize + 1, sizePx);
    uint2 begin = max(start, 1u) - 1u;
    float4 low = 1e30, high = -1e30;
    for (uint y = begin.y + lane.y; y < end.y; y += 4) {
        for (uint x = begin.x + lane.x; x < end.x; x += 8) {
            uint2 p = uint2(x,y);
            Include(hdr[p], depth[p], low, high);
        }
    }

    // Reduce four rows, then eight columns. No wave size assumption.
    lo[i] = low;
    hi[i] = high;
    GroupMemoryBarrierWithGroupSync();
    if (i < 8) {
        [unroll] for (uint j = 8; j < 32; j += 8) {
            low = min(low, lo[i+j]);
            high = max(high, hi[i+j]);
        }
        lo[i] = low;
        hi[i] = high;
    }
    GroupMemoryBarrierWithGroupSync();
    if (i != 0) return;
    [unroll] for (uint k = 1; k < 8; ++k) {
        low = min(low, lo[k]);
        high = max(high, hi[k]);
    }
    candidates[tile.xy] = SafeRange(low, high) ? 1u : 0u;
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
