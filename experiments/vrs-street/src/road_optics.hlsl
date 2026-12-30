// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Shared by the two optical passes. The floor is y=0 in the main view.
// Reject a sample from a different surface before it can tint the asphalt.
// The sky and static street objects share a motion tag. Do not mix
// their colours at a silhouette. Allow depth variation along the road.
bool StreetDepthMatch(float z, float sampleZ)
{
    return abs(sampleZ - z) <= max(0.30, 0.18 * min(z, sampleZ));
}

float3 RoadPosition(float2 uv, float depth)
{
    float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
    float4 h = mul(float4(ndc, depth, 1.0), gInvViewProj);
    return h.xyz / max(abs(h.w), 1e-5);
}

float AsphaltMask(float3 p)
{
    float z = p.z - gStageParams.w;
    float x = abs(p.x - DriveCenter(z));
    float cycle = frac(z * 0.125);
    float gap = min(abs(x - 9.45), abs(x - 1.12));
    if (cycle < 0.49) gap = min(gap, abs(x - 5.2));
    return (1.0 - smoothstep(0.018, 0.056, abs(p.y)))
         * (1.0 - smoothstep(10.65, 11.1, x)) * smoothstep(0.13, 0.23, gap);
}

// Smooth, periodic variation. The longitudinal frequencies are whole
// multiples of one turn per 1600 metres. No frame-dependent random seed.
float RoadWave(float2 p)
{
    float2 s = sin(p * float2(22.7, 3.14159265) + sin(p.yx * float2(9.42477796, 7.3)));
    return s.x * s.y;
}

float3 RoadOptics(float2 uv, float depth, float4 center, float3 image)
{
    float3 result = image;
    if (gTrafficOptions.z >= 0.5 && gTrafficOptions.z <= 1.5 && depth < 1.0 && abs(center.a) <= 0.01) {
        float3 pos = RoadPosition(uv, depth);
        float mask = AsphaltMask(pos);
        if (mask > 0.0) {
            float3 sight = pos - gCamPosTime.xyz;
            float distance2 = max(dot(sight, sight), 0.01);
            float cosine = saturate(abs(sight.y) * rsqrt(distance2));
            float2 road = float2(pos.x, pos.z - gStageParams.w);
            // Keep the jitter on the road and continuous at the 1600 m loop.
            float ripple = RoadWave(road) * 0.5 * smoothstep(0.025, 0.18, cosine);
            float width = saturate(0.08 + 2.9 * cosine) * (0.89 + 0.22 * ripple);
            float span = lerp(0.008, 0.043, width);
            float3 sum = image * 1.4;
            float total = 1.4;
            [unroll]
            for (int j = 0; j < 6; ++j) {
                float t = (float(j) - 2.5 + ripple * 0.70) / 3.0;
                float2 offset = float2(t * ripple * 0.0030, t * span);
                int2 px = clamp(int2((uv + offset) * gResAspect.xy), int2(0,0), int2(gResAspect.xy) - 1);
                float2 tapUv = (float2(px) + 0.5) * gResAspect.zw;
                float d = gTex1.Load(int3(px, 0)).r;
                float4 tap = gTex0.Load(int3(px, 0));
                float w = AsphaltMask(RoadPosition(tapUv, d));
                w *= (abs(tap.a) < 0.01 && d < 1.0) ? (1.0 - 0.72 * abs(t)) : 0.0;
                sum += w * tap.rgb;
                total += w;
            }
            result = lerp(image, sum / total, mask * 0.89);
        }
    }
    return result;
}
