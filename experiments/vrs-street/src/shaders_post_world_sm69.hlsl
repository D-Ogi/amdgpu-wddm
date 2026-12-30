/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * World S1..S6 SM 6.9 / SM 6.8 Native FP16 + Wave-Op Optical Post & Display Shaders.
 * Compiled via DXC (-enable-16bit-types) to BOTH DXIL SM 6.9/6.8 and Vulkan 1.3 SPIR-V 1.6.
 *
 * Includes shaders_post_display.hlsl (and shaders_cb.hlsli + road_optics.hlsl) for
 * gMotion (t4) WorldMotionHistory, StreetDepthMatch, RoadOptics, and EncodeDisplay.
 * Concert post-processing stays isolated in shaders_post_sm69.hlsl.
 */

#include "shaders_post_display.hlsl"

// =========================================================================
// SM 6.9 World Native FP16 + WaveActiveMax Bokeh DoF + Vehicle Motion Blur + RoadOptics
// =========================================================================
float4 PS_OpticsDofMotion_World_SM69(VSFullOut i) : SV_Target
{
    float4 center = gTex0.SampleLevel(gLinearClamp, i.uv, 0.0);
    float hwDepth = gTex1.SampleLevel(gLinearClamp, i.uv, 0.0).r;
    float zView   = LinearizeDepth(hwDepth);

    float focusDist = max(gPostParams0.x, 1.0);
    float aperture  = gPostParams0.y;
    float deadzone  = lerp(0.55, 3.20, saturate((focusDist - 4.0) / 6.0));
    float deltaZ    = max(abs(zView - focusDist) - deadzone, 0.0);
    float coc       = saturate((deltaZ / max(zView, 0.8)) * aperture * 2.4);
    if (zView < focusDist) coc *= 0.45;

    float2 vel = float2(0.0, 0.0);
    float mbStrength = gPostParams0.z;
    if (mbStrength > 0.001) {
        float2 ndc = float2(i.uv.x * 2.0 - 1.0, 1.0 - i.uv.y * 2.0);
        float4 wp4 = mul(float4(ndc, hwDepth, 1.0), gInvViewProj);
        float3 wp  = wp4.xyz / max(abs(wp4.w), 1e-5);
        wp = WorldMotionHistory(i.uv, wp, mbStrength);
        float4 prevClip = mul(float4(wp, 1.0), gPrevViewProj);
        if (prevClip.w > 0.05) {
            float2 prevNdc = prevClip.xy / prevClip.w;
            float2 prevUv  = float2(prevNdc.x * 0.5 + 0.5, 0.5 - prevNdc.y * 0.5);
            vel = (i.uv - prevUv) * mbStrength;
            float vLen = length(vel);
            if (vLen > 0.022) vel *= (0.022 / vLen);
        }
    }

    float vMag = length(vel);
    // Wave-coherent early-out: if entire wave is tack-sharp in-focus and static, skip DoF/MB and run RoadOptics.
    if (WaveActiveMax(max(coc, vMag * 20.0)) <= 0.015) {
        return float4(RoadOptics(i.uv, hwDepth, center, center.rgb), center.a);
    }

    float16_t3 outCol16 = (float16_t3)center.rgb;

    if (coc > 0.015) {
        float quality = gPostParams1.w;
        int taps = (quality < 0.5) ? 8 : ((quality < 1.5) ? 12 : ((quality < 2.5) ? 16 : 24));
        float maxPx = lerp(7.5, 20.0, saturate(quality / 3.0));
        float2 radiusUv = gResAspect.zw * (coc * maxPx);

        float16_t3 acc16 = (float16_t3)center.rgb;
        float16_t  wSum16 = 1.0h;
        for (int k = 0; k < 24; ++k) {
            if (k >= taps) break;
            float fk = (float)k;
            float r  = sqrt((fk + 0.5) / (float)taps);
            float a  = fk * 2.3999632;
            float hex = 1.0 + 0.07 * cos(a * 6.0);
            float2 off = float2(cos(a), sin(a)) * (r * hex) * radiusUv;
            float2 suv = clamp(i.uv + off, float2(0.001, 0.001), float2(0.999, 0.999));

            float16_t3 sCol = (float16_t3)gTex0.SampleLevel(gLinearClamp, suv, 0.0).rgb;
            float sZ = LinearizeDepth(gTex1.SampleLevel(gLinearClamp, suv, 0.0).r);
            float16_t bgGate = (zView > focusDist + deadzone) ? (float16_t)smoothstep(focusDist - 0.5, focusDist + 1.5, sZ) : 1.0h;
            float16_t luma   = dot(sCol, float16_t3(0.2126h, 0.7152h, 0.0722h));
            float16_t bokehBoost = 1.0h + saturate(luma - 0.85h) * 0.55h;
            if (gSun.w > 0.0 && !StreetDepthMatch(zView, sZ)) bgGate = 0.0h;
            float16_t w = bgGate * bokehBoost;
            acc16  += sCol * w;
            wSum16 += w;
        }
        outCol16 = acc16 / max(wSum16, 1e-4h);
    }

    if (vMag > 0.0008) {
        float16_t3 mbAcc = outCol16;
        [unroll]
        for (int m = 1; m <= 5; ++m) {
            float fm = ((float)m / 5.0 - 0.5) * 1.4;
            float2 muv = clamp(i.uv + vel * fm, float2(0.001, 0.001), float2(0.999, 0.999));
            float4 tap = gTex0.SampleLevel(gLinearClamp, muv, 0.0);
            bool same = abs(tap.a - center.a) < 0.25;
            if (gSun.w > 0.0 && same) {
                float mz = LinearizeDepth(gTex1.SampleLevel(gLinearClamp, muv, 0.0).r);
                same = StreetDepthMatch(zView, mz);
            }
            mbAcc += (float16_t3)(same ? tap.rgb : center.rgb);
        }
        outCol16 = lerp(outCol16, mbAcc * (1.0h / 6.0h), (float16_t)saturate(vMag * 90.0));
    }

    return float4(RoadOptics(i.uv, hwDepth, center, (float3)outCol16), center.a);
}

// =========================================================================
// SM 6.9 / SM 6.8 World Display Composite (shares exact EncodeDisplay boundary)
// =========================================================================
float4 PS_Composite_World_SM69(VSFullOut i) : SV_Target
{
    return PS_Composite_World(i);
}

float4 PS_Composite_WorldSimple_SM69(VSFullOut i) : SV_Target
{
    return PS_Composite_WorldSimple(i);
}
