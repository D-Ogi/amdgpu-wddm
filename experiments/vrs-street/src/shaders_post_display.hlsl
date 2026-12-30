/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * World S1..S6 Post-Processing and Display-Encoding Shaders (SM 5.0 DXBC + SPIR-V 1.1).
 * Also included by shaders_post_world_sm69.hlsl so World SM 5.0 and SM 6.9/6.8 share
 * WorldMotionHistory (gMotion t4), RoadOptics / StreetDepthMatch, and EncodeDisplay.
 *
 * Concert post-processing lives separately in shaders_post_concert.hlsl and
 * shaders_post_sm69.hlsl with zero gMotion / RoadOptics / StreetDepthMatch overhead.
 */

#ifndef NAGI_SHADERS_POST_DISPLAY_HLSL
#define NAGI_SHADERS_POST_DISPLAY_HLSL

#include "shaders_cb.hlsli"

// Keep the road centerline helper available for road_optics.hlsl.
float DriveCenter(float z)
{
    return 16.0 * sin(z * 0.01178097245) + 4.5 * sin(z * 0.02748893572);
}

#include "road_optics.hlsl"

float LinearizeDepth(float hwDepth)
{
    float zn = max(gPostParams1.y, 0.01);
    float zf = max(gPostParams1.z, 10.0);
    return (zn * zf) / max(zf - hwDepth * (zf - zn), 1e-4);
}

// =========================================================================
// World Vehicle/Wheel/Caliper Previous-Shutter History via gMotion (t4)
// =========================================================================
float3 WorldMotionHistory(float2 uv, float3 wp, inout float mbStrength)
{
    // Negative alpha is an exact rigid-body / wheel / caliper ID in binary16. Read without filtering.
    float3 result = wp;
    int2 px = clamp(int2(uv * gResAspect.xy), int2(0, 0), max(int2(gResAspect.xy) - 1, int2(0, 0)));
    float tag = gTex0.Load(int3(px, 0)).a;
    if (tag < -0.5) {
        bool resolved = false;
        uint motionCount = min((uint)round(max(gMotionParams.x, 0.0)), MotionCapacity);
        uint id = (uint)round(-tag) - 1u;
        if (id < MotionCodeCount && motionCount > 0u) {
            uint car  = MotionSlot(id);
            uint part = MotionPart(id);
            if (car < motionCount) {
                MotionPair pair = gMotion[car];
                if (dot(pair.current.xRow.xyz, pair.current.xRow.xyz) > 0.25) {
                    result = PartHistory(wp, pair, part);
                    resolved = true;
                }
            }
        }
        if (!resolved) {
            mbStrength = 0.0;
        }
    }
    return result;
}

// =========================================================================
// PASS 2B (World): Hardware-Depth Bokeh DoF + Vehicle/Camera Motion Blur + RoadOptics
// =========================================================================
float4 PS_OpticsDofMotion_World(VSFullOut i) : SV_Target
{
    float4 center = gTex0.SampleLevel(gLinearClamp, i.uv, 0.0);
    float hwDepth = gTex1.SampleLevel(gLinearClamp, i.uv, 0.0).r;
    float zView   = LinearizeDepth(hwDepth);

    // 1. Dynamic Circle-of-Confusion (CoC) anchored to focus distance
    float focusDist = max(gPostParams0.x, 1.0);
    float aperture  = gPostParams0.y;
    float deadzone = lerp(0.55, 3.20, saturate((focusDist - 4.0) / 6.0));
    float deltaZ   = max(abs(zView - focusDist) - deadzone, 0.0);
    float coc      = saturate((deltaZ / max(zView, 0.8)) * aperture * 2.4);
    if (zView < focusDist) coc *= 0.45;

    // 2. Screen-space velocity reconstructed from hardware Depth + invViewProj + gMotion -> prevViewProj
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

    float3 outCol = center.rgb;

    // Bokeh Depth-of-Field golden-angle Vogel disc with daylight silhouette depth match
    if (coc > 0.015) {
        float quality = gPostParams1.w;
        int taps = (quality < 0.5) ? 8 : ((quality < 1.5) ? 12 : ((quality < 2.5) ? 16 : 24));
        float maxPx = lerp(7.5, 20.0, saturate(quality / 3.0));
        float2 radiusUv = gResAspect.zw * (coc * maxPx);

        float3 acc = center.rgb;
        float  wSum = 1.0;
        for (int k = 0; k < 24; ++k) {
            if (k >= taps) break;
            float fk = (float)k;
            float r  = sqrt((fk + 0.5) / (float)taps);
            float a  = fk * 2.3999632;
            float hex = 1.0 + 0.07 * cos(a * 6.0);
            float2 off = float2(cos(a), sin(a)) * (r * hex) * radiusUv;
            float2 suv = clamp(i.uv + off, float2(0.001, 0.001), float2(0.999, 0.999));

            float3 sCol = gTex0.SampleLevel(gLinearClamp, suv, 0.0).rgb;
            float  sZ   = LinearizeDepth(gTex1.SampleLevel(gLinearClamp, suv, 0.0).r);
            float bgGate = (zView > focusDist + deadzone) ? smoothstep(focusDist - 0.5, focusDist + 1.5, sZ) : 1.0;
            float luma   = dot(sCol, float3(0.2126, 0.7152, 0.0722));
            float bokehBoost = 1.0 + saturate(luma - 0.85) * 0.55;
            if (gSun.w > 0.0 && !StreetDepthMatch(zView, sZ)) bgGate = 0.0;
            float w = bgGate * bokehBoost;
            acc  += sCol * w;
            wSum += w;
        }
        outCol = acc / max(wSum, 1e-4);
    }

    // Subtle filmic directional camera/vehicle motion blur with motion-tag and depth gating
    float vMag = length(vel);
    if (vMag > 0.0008) {
        float3 mbAcc = outCol;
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
            mbAcc += (same ? tap.rgb : center.rgb);
        }
        outCol = lerp(outCol, mbAcc / 6.0, saturate(vMag * 90.0));
    }

    return float4(RoadOptics(i.uv, hwDepth, center, outCol), center.a);
}

// =========================================================================
// PASS 3 (World): ACES Filmic Tonemap + Single Display Boundary + GPU Glass HUD
// =========================================================================
float3 AcesFilmic(float3 x)
{
    return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
}

// Convert complete linear HDR scene (with bloom and flare) to SDR display values.
float3 EncodeDisplaySDR(float3 linearRgb)
{
    float3 mapped = AcesFilmic(linearRgb * 1.08);
    return pow(max(mapped, 0.0), 1.0 / 2.2);
}

// Single display-output boundary (P020 Part 6):
//   mode == 0u: SDR (ACES filmic -> gamma 2.2 -> HUD alpha composite).
//   Future HDR10 ST 2084 / BT.2020 output plugs in here without touching scene passes.
float3 EncodeDisplay(float3 linearRgb, float4 hudLinear, uint mode)
{
    float3 displayRgb = EncodeDisplaySDR(linearRgb);
    if (mode == 0u) {
        if (hudLinear.a > 0.0) {
            displayRgb = lerp(displayRgb, hudLinear.rgb, hudLinear.a);
        }
    } else if (hudLinear.a > 0.0) {
        displayRgb = lerp(displayRgb, hudLinear.rgb, hudLinear.a);
    }
    return displayRgb;
}

uint Pack5x6(uint r0, uint r1, uint r2, uint r3, uint r4, uint r5)
{
    return (r0 & 31u) | ((r1 & 31u) << 5) | ((r2 & 31u) << 10) |
           ((r3 & 31u) << 15) | ((r4 & 31u) << 20) | ((r5 & 31u) << 25);
}

uint GetGlyph(uint ch)
{
    if (ch == '0') return Pack5x6(14,17,19,21,25,14);
    if (ch == '1') return Pack5x6( 4,12, 4, 4, 4,14);
    if (ch == '2') return Pack5x6(14,17, 2, 4, 8,31);
    if (ch == '3') return Pack5x6(30, 1,14, 1,17,14);
    if (ch == '4') return Pack5x6( 2, 6,10,18,31, 2);
    if (ch == '5') return Pack5x6(31,16,30, 1,17,14);
    if (ch == '6') return Pack5x6(14,16,30,17,17,14);
    if (ch == '7') return Pack5x6(31, 1, 2, 4, 8, 8);
    if (ch == '8') return Pack5x6(14,17,14,17,17,14);
    if (ch == '9') return Pack5x6(14,17,15, 1,17,14);
    if (ch == 'A') return Pack5x6(14,17,17,31,17,17);
    if (ch == 'B') return Pack5x6(30,17,30,17,17,30);
    if (ch == 'C') return Pack5x6(14,17,16,16,17,14);
    if (ch == 'D') return Pack5x6(28,18,17,17,18,28);
    if (ch == 'E') return Pack5x6(31,16,30,16,16,31);
    if (ch == 'F') return Pack5x6(31,16,30,16,16,16);
    if (ch == 'G') return Pack5x6(14,16,16,23,17,14);
    if (ch == 'H') return Pack5x6(17,17,31,17,17,17);
    if (ch == 'I') return Pack5x6(14, 4, 4, 4, 4,14);
    if (ch == 'J') return Pack5x6( 7, 2, 2, 2,18,12);
    if (ch == 'K') return Pack5x6(17,18,28,18,17,17);
    if (ch == 'L') return Pack5x6(16,16,16,16,16,31);
    if (ch == 'M') return Pack5x6(17,27,21,17,17,17);
    if (ch == 'N') return Pack5x6(17,25,21,19,17,17);
    if (ch == 'O') return Pack5x6(14,17,17,17,17,14);
    if (ch == 'P') return Pack5x6(30,17,30,16,16,16);
    if (ch == 'Q') return Pack5x6(14,17,17,21,18,13);
    if (ch == 'R') return Pack5x6(30,17,30,20,18,17);
    if (ch == 'S') return Pack5x6(15,16,14, 1,17,14);
    if (ch == 'T') return Pack5x6(31, 4, 4, 4, 4, 4);
    if (ch == 'U') return Pack5x6(17,17,17,17,17,14);
    if (ch == 'V') return Pack5x6(17,17,17,17,10, 4);
    if (ch == 'W') return Pack5x6(17,17,17,21,27,17);
    if (ch == 'X') return Pack5x6(17,10, 4,10,17,17);
    if (ch == 'Y') return Pack5x6(17,10, 4, 4, 4, 4);
    if (ch == 'Z') return Pack5x6(31, 2, 4, 8,16,31);
    if (ch == '.') return Pack5x6( 0, 0, 0, 0, 0, 4);
    if (ch == ':') return Pack5x6( 0, 4, 0, 0, 4, 0);
    if (ch == '-') return Pack5x6( 0, 0,31, 0, 0, 0);
    if (ch == '/') return Pack5x6( 1, 2, 4, 8,16, 0);
    if (ch == '%') return Pack5x6(25,26, 4, 8,11,19);
    if (ch == '(') return Pack5x6( 2, 4, 8, 8, 4, 2);
    if (ch == ')') return Pack5x6( 8, 4, 2, 2, 4, 8);
    if (ch == '+') return Pack5x6( 0, 4,14, 4, 0, 0);
    return 0u;
}

uint FetchHudChar(uint lineIdx, uint colIdx)
{
    uint wordIdx = lineIdx * 8u + (colIdx >> 2);
    uint vecIdx  = wordIdx >> 2;
    uint comp    = wordIdx & 3u;
    uint4 v = gChars[vecIdx];
    uint w = (comp == 0u) ? v.x : ((comp == 1u) ? v.y : ((comp == 2u) ? v.z : v.w));
    return (w >> ((colIdx & 3u) * 8u)) & 0xFFu;
}

float FetchSparkSample(uint idx)
{
    uint vIdx = idx >> 2;
    uint cIdx = idx & 3u;
    float4 v = gSpark[vIdx];
    return (cIdx == 0u) ? v.x : ((cIdx == 1u) ? v.y : ((cIdx == 2u) ? v.z : v.w));
}

// Evaluates the GPU Glass HUD as a single (rgb, alpha) overlay passed to EncodeDisplay.
float4 EvalHudOverlay(float2 uv)
{
    float4 overlay = float4(0.0, 0.0, 0.0, 0.0);
    if (gHudFlags.x > 0.5) {
        float2 px  = uv * gResAspect.xy;
        float2 rel = px - gHudRect.xy;
        float2 sz  = gHudRect.zw;
        if (rel.x >= 0.0 && rel.y >= 0.0 && rel.x < sz.x && rel.y < sz.y) {
            float border  = (rel.x < 1.5 || rel.y < 1.5 || rel.x > sz.x - 1.5 || rel.y > sz.y - 1.5) ? 1.0 : 0.0;
            float leftBar = (rel.x < 4.5) ? 1.0 : 0.0;
            float3 glassBg = float3(0.025, 0.035, 0.062);

            float a1 = gAccentColor.a;
            float a2 = leftBar * 0.92 + border * 0.35;
            float oneMinusA = (1.0 - a1) * (1.0 - a2);
            float3 premul = glassBg * (a1 * (1.0 - a2)) + gAccentColor.rgb * a2;

            float charScale = (sz.x > 480.0) ? 2.5 : 2.0;
            float cellW = 6.0 * charScale;
            float cellH = 8.5 * charScale;
            float2 tp = rel - float2(14.0, 12.0);
            if (tp.x >= 0.0 && tp.y >= 0.0) {
                uint cIdx = (uint)(tp.x / cellW);
                uint lIdx = (uint)(tp.y / cellH);
                if (lIdx < 4u && cIdx < 32u) {
                    float2 sub = float2(fmod(tp.x, cellW), fmod(tp.y, cellH)) / charScale;
                    uint gx = (uint)sub.x;
                    uint gy = (uint)sub.y;
                    if (gx < 5u && gy < 6u) {
                        uint ch = FetchHudChar(lIdx, cIdx);
                        uint bits = GetGlyph(ch);
                        if (((bits >> (gy * 5u + (4u - gx))) & 1u) != 0u) {
                            premul = (lIdx == 0u) ? gAccentColor.rgb : float3(0.94, 0.97, 1.0);
                            oneMinusA = 0.0;
                        }
                    }
                }
            }

            float2 spOrg = float2(14.0, sz.y - 52.0);
            float2 spSz  = float2(sz.x - 28.0, 34.0);
            float2 spRel = rel - spOrg;
            if (spRel.x >= 0.0 && spRel.y >= 0.0 && spRel.x < spSz.x && spRel.y < spSz.y) {
                premul = premul * 0.3 + float3(0.01, 0.015, 0.03) * 0.7;
                oneMinusA *= 0.3;
                uint sIdx = min((uint)((spRel.x / spSz.x) * 64.0), 63u);
                float normH = saturate(FetchSparkSample(sIdx) / max(gHudFlags.z, 1.0));
                float yFromBot = 1.0 - (spRel.y / spSz.y);
                if (yFromBot <= normH) {
                    float edge = smoothstep(normH - 0.14, normH, yFromBot);
                    premul = lerp(gAccentColor.rgb * 0.42, gAccentColor.rgb * 1.25, edge);
                    oneMinusA = 0.0;
                }
            }

            if (rel.y >= sz.y - 6.0 && rel.y < sz.y - 2.0 && rel.x >= 14.0 && rel.x < sz.x - 14.0) {
                float p = (rel.x - 14.0) / max(sz.x - 28.0, 1.0);
                premul = (p <= gHudFlags.y) ? gAccentColor.rgb : float3(0.10, 0.14, 0.22);
                oneMinusA = 0.0;
            }

            float alpha = 1.0 - oneMinusA;
            float3 hudRgb = (abs(alpha) > 1e-6) ? (premul / alpha) : float3(0.0, 0.0, 0.0);
            overlay = float4(hudRgb, alpha);
        }
    }
    return overlay;
}

float4 FinishWorldComposite(float2 uv, float r2, float3 col)
{
    if (gSun.w > 0.0) {
        // Deepen dark contact regions while preserving sky detail.
        float peak = max(col.r, max(col.g, col.b));
        col *= gSurface.x * lerp(0.64, 1.0, smoothstep(0.002, 0.085, peak));
    } else if (gTrafficOptions.w > 0.5) {
        // Attenuate the ambient wash without clipping reflected highlights.
        float peak = max(col.r, max(col.g, col.b));
        col *= lerp(0.54, 1.0, smoothstep(0.005, 0.22, peak));
    }

    col *= saturate(1.06 - r2 * 0.44);

    float4 hudOverlay = EvalHudOverlay(uv);
    uint displayMode = (uint)round(max(gDisplayParams.x, 0.0));
    return float4(EncodeDisplay(col, hudOverlay, displayMode), 1.0);
}

float4 PS_Composite_World(VSFullOut i) : SV_Target
{
    float2 fromCenter = i.uv - 0.5;
    float r2 = dot(fromCenter, fromCenter);
    float2 caOff = fromCenter * r2 * gBloomParams.w * 2.0;

    float3 hdr;
    hdr.r = gTex0.Sample(gLinearClamp, i.uv + caOff).r;
    hdr.g = gTex0.Sample(gLinearClamp, i.uv).g;
    hdr.b = gTex0.Sample(gLinearClamp, i.uv - caOff).b;

    float3 bloom = gTex1.Sample(gLinearClamp, i.uv).rgb;
    float3 flare = gTex2.Sample(gLinearClamp, i.uv).rgb;
    float3 col = hdr + bloom * gBloomParams.y + flare * (gPostParams0.w * 0.42);
    return FinishWorldComposite(i.uv, r2, col);
}

// With zero flare strength and chromatic offset all three HDR channels share a UV.
// Keep t3 out of this entry point so the renderer can skip the flare draws.
float4 PS_Composite_WorldSimple(VSFullOut i) : SV_Target
{
    float2 fromCenter = i.uv - 0.5;
    float3 hdr = gTex0.Sample(gLinearClamp, i.uv).rgb;
    float3 bloom = gTex1.Sample(gLinearClamp, i.uv).rgb;
    return FinishWorldComposite(i.uv, dot(fromCenter, fromCenter), hdr + bloom * gBloomParams.y);
}

#endif
