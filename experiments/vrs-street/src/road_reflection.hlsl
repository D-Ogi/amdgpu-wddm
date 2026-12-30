// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0

// Only PS_Road reads t1. The input contains reflected geometry without
// the paint, contact shadows, or the car above the road.
float3 FilterRoadLight(float2 uv, float range, float grazing, float pool,
                       float2 slope, float grain)
{
    float nearField = 1.0 - smoothstep(4.0, 62.0, range);
    float spread = (0.32 + 0.68 * nearField) * (0.82 + 0.18 * grazing);
    spread *= lerp(1.0, 0.22, pool);
    float2 texel = 1.0 / max(floor(gResAspect.xy * 0.5), 1.0);
    // Combine adjacent source rows into a bilinear sample. Its location
    // follows the ratio of their weights. A narrow bright line contributes
    // at every subpixel phase, including between two successive pairs.
    float radius = max(2.0, min(31.0, 0.056 / texel.y) * spread);
    float2 centre = uv / texel + float2(2.6, 8.0) * slope * spread - 0.5;
    float first = floor(centre.y - radius);
    float height = floor(gResAspect.y * 0.5);
    float3 light = 0.0;
    float weight = 0.0;
    [loop]
    for (int j = 0; j < 32; ++j) {
        float2 rows = first + 2.0 * j + float2(0, 1);
        if (rows.x > centre.y + radius) break;
        float2 t = (rows - centre.y) / radius;
        float2 w = saturate(1.0 - t * t);
        w *= w;
        weight += w.x + w.y;
        // Outside the image use black, not the last row repeated.
        w *= step(0.0, rows) * step(rows, height - 1.0);
        float pairWeight = w.x + w.y;
        float y = rows.x + w.y / max(pairWeight, 1e-8);
        float2 p = (float2(centre.x, y) + 0.5) * texel;
        light += gTex1.SampleLevel(gLinearClamp, p, 0).rgb * pairWeight;
    }
    float grit = clamp(1.0 + (grain - 0.5) * 2.4 * nearField, 0.22, 1.65);
    return light * (grit / weight);
}
