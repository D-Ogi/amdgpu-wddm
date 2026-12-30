/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Lean Concert & Shared Post-Processing Shaders (SM 5.0 DXBC + SPIR-V 1.1).
 * Zero dependency on shaders_post_display.hlsl, gMotion, RoadOptics, or StreetDepthMatch.
 * Matches nagi-bench Concert post-processing math and binding layout 1:1.
 */

#ifdef NAGI_SPIRV
#define VK_BIND(b, s) [[vk::binding(b, s)]]
#else
#define VK_BIND(b, s)
#endif

VK_BIND(0, 0) cbuffer FrameCB : register(b0)
{
    row_major float4x4 gViewProj;
    row_major float4x4 gInvViewProj;
    float4 gCamPosTime;
    float4 gResAspect;
    float4 gCorePosPower;
    float4 gLightPos[4];
    float4 gLightColor[4];
    float4 gBloomParams;
    float4 gDancerPos[3];
    float4 gStageParams;
    float4 gHeroChromeSphere;
    float4 gHeroSatinSphere;
    float4 gHeroGlassCube;
    float4 gHeroGlassRot;
    float4 gHeroRoseTorus;
    float4 gHeroTorusParams;
    float4 gVolLightDirPos;
    float4 gStageCenter;
    float4 gHeroWaterSphere;
    float4 gCubePassParams;
    row_major float4x4 gPrevViewProj;
    float4 gPostParams0; // x = focusDist, y = dofAperture, z = motionBlurStrength, w = anamorphicStrength
    float4 gPostParams1; // x = ssssWidth, y = nearZ, z = farZ, w = presetQuality (0..3)
};

VK_BIND(1, 0) cbuffer HudCB : register(b1)
{
    float4 gHudRect;
    float4 gHudFlags;
    float4 gAccentColor;
    uint4  gChars[8];
    float4 gSpark[16];
};

VK_BIND(2, 0) Texture2D<float4> gTex0        : register(t0);
VK_BIND(3, 0) Texture2D<float4> gTex1        : register(t1);
VK_BIND(7, 0) Texture2D<float4> gTex2        : register(t3);
VK_BIND(4, 0) SamplerState      gLinearClamp : register(s0);

struct VSFullOut
{
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

// =========================================================================
// PASS 2: HDR Bloom Bright Extract + Separable Wide 13-Tap Gaussian Blur
// =========================================================================
float4 PS_BloomExtract(VSFullOut i) : SV_Target
{
    float2 texel = gResAspect.zw;
    float3 c = 0.25 * (
        gTex0.Sample(gLinearClamp, i.uv + texel * float2(-0.5, -0.5)).rgb +
        gTex0.Sample(gLinearClamp, i.uv + texel * float2( 0.5, -0.5)).rgb +
        gTex0.Sample(gLinearClamp, i.uv + texel * float2(-0.5,  0.5)).rgb +
        gTex0.Sample(gLinearClamp, i.uv + texel * float2( 0.5,  0.5)).rgb
    );
    float lum = dot(c, float3(0.2126, 0.7152, 0.0722));
    float thresh = gBloomParams.x;
    float knee = 0.45;
    float soft = clamp(lum - thresh + knee, 0.0, 2.0 * knee);
    soft = (soft * soft) / (4.0 * knee + 1e-5);
    float contrib = max(soft, lum - thresh) / max(lum, 1e-4);
    return float4(min(c * saturate(contrib), 10.0), 1.0);
}

float4 BlurSeparable(float2 uv, float2 dir)
{
    static const float kOffsets[7] = { 0.0, 1.384615, 3.230769, 5.076923, 6.923077, 8.769231, 10.615385 };
    static const float kWeights[7] = { 0.165, 0.148, 0.118, 0.082, 0.048, 0.024, 0.010 };
    float2 stepUv = dir * gResAspect.zw * 2.0 * gBloomParams.z;
    // Both bloom targets have one mip and linear min/mag filtering. Use
    // level zero in every run so software VRS needs no implicit gradients.
    float3 acc = gTex0.SampleLevel(gLinearClamp, uv, 0.0).rgb * kWeights[0];
    [unroll]
    for (int k = 1; k < 7; ++k) {
        float2 off = stepUv * kOffsets[k];
        acc += gTex0.SampleLevel(gLinearClamp, uv + off, 0.0).rgb * kWeights[k];
        acc += gTex0.SampleLevel(gLinearClamp, uv - off, 0.0).rgb * kWeights[k];
    }
    return float4(acc, 1.0);
}

float4 PS_BloomBlurH(VSFullOut i) : SV_Target { return BlurSeparable(i.uv, float2(1.0, 0.0)); }
float4 PS_BloomBlurV(VSFullOut i) : SV_Target { return BlurSeparable(i.uv, float2(0.0, 1.0)); }

// Compact bloom uses the original half-size textures and a smaller raster area.
// p uses zero-based texel centers. The perpendicular axis is already compact
// when necessary. Only the blur axis can need virtual pair replication.
float3 CompactTap(float2 size, float2 p, float2 axis, bool expandPairs)
{
    if (expandPairs) {
        // For virtual [a,a,b,b,...], interpolate only between pairs.
        float t = dot(p, axis);
        float b = floor(t * .5);
        float q = b + saturate(t - 2 * b - 1);
        // Unused texels beyond the written rectangle may be stale.
        float last = ceil(dot(size, axis) * .5) - 1;
        p = p * (1 - axis) + axis * clamp(q, 0, last);
    }
    return gTex0.SampleLevel(gLinearClamp, (p + .5) / size, 0).rgb;
}

float4 CompactBlur(float2 position, float2 axis, bool expandPairs)
{
    static const float offsets[7] = { 0, 1.384615, 3.230769, 5.076923, 6.923077, 8.769231, 10.615385 };
    static const float weights[7] = { .165, .148, .118, .082, .048, .024, .010 };
    float2 size = max(float2(1, 1), floor(gResAspect.xy * .5));
    float2 stepTexels = (2 * size / gResAspect.xy) * gBloomParams.z;
    float2 center = position - .5;
    if (!expandPairs)
        center += position * axis;  // 2*i + .5, even on a partial final pair
    float3 sum = CompactTap(size, center, axis, expandPairs) * weights[0];
    [unroll]
    for (int k = 1; k < 7; ++k) {
        float2 delta = axis * stepTexels * offsets[k];
        sum += CompactTap(size, center + delta, axis, expandPairs) * weights[k];
        sum += CompactTap(size, center - delta, axis, expandPairs) * weights[k];
    }
    return float4(sum, 1);
}

float4 PS_CompactH1(VSFullOut i) : SV_Target { return CompactBlur(i.pos.xy, float2(1, 0), false); }
float4 PS_CompactV1(VSFullOut i) : SV_Target { return CompactBlur(i.pos.xy, float2(0, 1), false); }
float4 PS_CompactH2(VSFullOut i) : SV_Target { return CompactBlur(i.pos.xy, float2(1, 0), true); }
float4 PS_CompactV2(VSFullOut i) : SV_Target { return CompactBlur(i.pos.xy, float2(0, 1), true); }

// =========================================================================
// PASS 2A: Separable Screen-Space Subsurface Scattering (Concert SSSS, Jimenez RGB)
// =========================================================================
float LinearizeDepth(float hwDepth)
{
    float zn = max(gPostParams1.y, 0.01);
    float zf = max(gPostParams1.z, 10.0);
    return (zn * zf) / max(zf - hwDepth * (zf - zn), 1e-4);
}

float4 RunSSSS(float2 uv, float2 dir)
{
    float4 center = gTex0.SampleLevel(gLinearClamp, uv, 0.0);
    float skinMask = center.a;
    if (skinMask <= 0.01 || gPostParams1.x <= 0.001) {
        return center;
    }

    float zC = LinearizeDepth(gTex1.SampleLevel(gLinearClamp, uv, 0.0).r);
    float pxRadius = clamp(gPostParams1.x * (10.5 / max(zC, 1.4)), 1.0, 9.5);
    float2 stepUv  = dir * gResAspect.zw * pxRadius;

    static const float  kOff[7] = { -1.0, -0.62, -0.28, 0.0, 0.28, 0.62, 1.0 };
    static const float3 kW[7] = {
        float3(0.068, 0.014, 0.004),
        float3(0.135, 0.065, 0.025),
        float3(0.192, 0.190, 0.145),
        float3(0.210, 0.462, 0.652),
        float3(0.192, 0.190, 0.145),
        float3(0.135, 0.065, 0.025),
        float3(0.068, 0.014, 0.004)
    };

    float3 sumCol = center.rgb * kW[3];
    float3 sumW   = kW[3];
    [unroll]
    for (int k = 0; k < 7; ++k) {
        if (k == 3) continue;
        float2 suv = uv + stepUv * kOff[k];
        float4 s = gTex0.SampleLevel(gLinearClamp, suv, 0.0);
        float zS = LinearizeDepth(gTex1.SampleLevel(gLinearClamp, suv, 0.0).r);
        float depthStop = exp(-abs(zS - zC) * 5.5);
        float edgeStop  = exp(-dot(abs(s.rgb - center.rgb), float3(1.0, 1.0, 1.0)) * 1.45);
        float valid = s.a * depthStop * edgeStop;
        float3 w = kW[k] * valid;
        sumCol += s.rgb * w;
        sumW   += w;
    }
    float3 scattered = sumCol / max(sumW, float3(1e-4, 1e-4, 1e-4));
    return float4(lerp(center.rgb, scattered, skinMask), skinMask);
}

float4 PS_SSSS_H(VSFullOut i) : SV_Target { return RunSSSS(i.uv, float2(1.0, 0.0)); }
float4 PS_SSSS_V(VSFullOut i) : SV_Target { return RunSSSS(i.uv, float2(0.0, 1.0)); }

// =========================================================================
// PASS 2B: Concert-Only Bokeh Depth-of-Field + Cut-Safe Camera Motion Blur
// =========================================================================
float4 PS_OpticsDofMotion_Concert(VSFullOut i) : SV_Target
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
            float w = bgGate * bokehBoost;
            acc  += sCol * w;
            wSum += w;
        }
        outCol = acc / max(wSum, 1e-4);
    }

    float vMag = length(vel);
    if (vMag > 0.0008) {
        float3 mbAcc = outCol;
        [unroll]
        for (int m = 1; m <= 5; ++m) {
            float fm = ((float)m / 5.0 - 0.5) * 1.4;
            float2 muv = clamp(i.uv + vel * fm, float2(0.001, 0.001), float2(0.999, 0.999));
            mbAcc += gTex0.SampleLevel(gLinearClamp, muv, 0.0).rgb;
        }
        outCol = lerp(outCol, mbAcc / 6.0, saturate(vMag * 90.0));
    }

    return float4(outCol, center.a);
}

// =========================================================================
// PASS 2C: Anamorphic Lens Flare + Ghosts + Annular Halo + 6-Point Starburst
// =========================================================================
float4 PS_FlareExtract(VSFullOut i) : SV_Target
{
    float2 texel = gResAspect.zw * 2.0;
    float3 c = 0.25 * (
        gTex0.Sample(gLinearClamp, i.uv + texel * float2(-0.5, -0.5)).rgb +
        gTex0.Sample(gLinearClamp, i.uv + texel * float2( 0.5, -0.5)).rgb +
        gTex0.Sample(gLinearClamp, i.uv + texel * float2(-0.5,  0.5)).rgb +
        gTex0.Sample(gLinearClamp, i.uv + texel * float2( 0.5,  0.5)).rgb
    );
    float lum = dot(c, float3(0.2126, 0.7152, 0.0722));
    float thresh = 1.48;
    float knee = 0.55;
    float soft = clamp(lum - thresh + knee, 0.0, 2.0 * knee);
    soft = (soft * soft) / (4.0 * knee + 1e-5);
    float contrib = max(soft, lum - thresh) / max(lum, 1e-4);
    float3 bright = min(c * saturate(contrib), 8.0);
    return float4(bright, 1.0);
}

float4 PS_AnamorphicBlurH(VSFullOut i) : SV_Target
{
    static const float kOff[8] = { 0.0, 1.4, 3.2, 5.4, 8.0, 11.2, 15.0, 19.5 };
    static const float kW[8]   = { 0.16, 0.145, 0.122, 0.095, 0.068, 0.044, 0.025, 0.012 };
    float2 stepUv = float2(gResAspect.z * 3.2, 0.0);
    float3 acc = gTex0.Sample(gLinearClamp, i.uv).rgb * kW[0];
    [unroll]
    for (int k = 1; k < 8; ++k) {
        float2 off = stepUv * kOff[k];
        acc += gTex0.Sample(gLinearClamp, i.uv + off).rgb * kW[k];
        acc += gTex0.Sample(gLinearClamp, i.uv - off).rgb * kW[k];
    }
    return float4(acc, 1.0);
}

float4 PS_AnamorphicGhosts(VSFullOut i) : SV_Target
{
    float2 uv = i.uv;
    float2 texel = gResAspect.zw * 2.0;

    float3 streak = gTex0.SampleLevel(gLinearClamp, uv, 0.0).rgb * 0.24;
    static const float kSOff[5] = { 3.5, 8.5, 15.0, 23.0, 33.0 };
    static const float kSW[5]   = { 0.18, 0.14, 0.095, 0.055, 0.028 };
    [unroll]
    for (int k = 0; k < 5; ++k) {
        float2 off = float2(texel.x * kSOff[k], 0.0);
        streak += (gTex0.SampleLevel(gLinearClamp, uv + off, 0.0).rgb +
                   gTex0.SampleLevel(gLinearClamp, uv - off, 0.0).rgb) * kSW[k];
    }
    float3 streakTint = lerp(float3(0.38, 0.84, 1.32), float3(1.18, 0.92, 0.62), saturate(dot(streak, float3(0.3, 0.3, 0.4)) * 0.4));
    float3 flare = streak * streakTint * 0.96;

    float2 flipUv = 1.0 - uv;
    float2 ghostVec = (float2(0.5, 0.5) - flipUv) * 0.42;
    float3 ghosts = float3(0.0, 0.0, 0.0);
    [unroll]
    for (int g = 0; g < 4; ++g) {
        float fg = (float)g;
        float2 guv = flipUv + ghostVec * (fg + 0.35);
        float2 toC = guv - 0.5;
        float dC   = length(toC);
        float vig  = pow(saturate(1.0 - dC * 1.45), 3.0);
        if (vig > 0.001) {
            float2 disp = toC * 0.022;
            float3 gc;
            gc.r = gTex0.SampleLevel(gLinearClamp, guv + disp, 0.0).r;
            gc.g = gTex0.SampleLevel(gLinearClamp, guv, 0.0).g;
            gc.b = gTex0.SampleLevel(gLinearClamp, guv - disp, 0.0).b;
            float3 gTint = (g == 0) ? float3(0.35, 0.90, 1.15) :
                           ((g == 1) ? float3(1.10, 0.42, 0.85) :
                           ((g == 2) ? float3(1.15, 0.85, 0.42) : float3(0.45, 0.75, 1.15)));
            ghosts += gc * gTint * vig * 0.24;
        }
    }

    float2 haloDir = normalize(float2(0.5, 0.5) - flipUv + 1e-5);
    float2 haloUv  = flipUv + haloDir * 0.36;
    float  haloVig = pow(saturate(1.0 - abs(length(haloUv - 0.5) - 0.02) * 2.8), 4.0) * smoothstep(0.55, 0.20, length(uv - 0.5));
    float3 haloCol;
    haloCol.r = gTex0.SampleLevel(gLinearClamp, haloUv + haloDir * 0.012, 0.0).r;
    haloCol.g = gTex0.SampleLevel(gLinearClamp, haloUv, 0.0).g;
    haloCol.b = gTex0.SampleLevel(gLinearClamp, haloUv - haloDir * 0.012, 0.0).b;
    flare += ghosts + haloCol * haloVig * 0.26;

    float2 d1 = float2(0.8660, 0.5000) * texel * 3.2;
    float2 d2 = float2(0.8660, -0.5000) * texel * 3.2;
    float3 star = float3(0.0, 0.0, 0.0);
    [unroll]
    for (int s = 1; s <= 4; ++s) {
        float fs = (float)s;
        float sw = 0.14 / fs;
        star += (gTex0.SampleLevel(gLinearClamp, uv + d1 * fs, 0.0).rgb +
                 gTex0.SampleLevel(gLinearClamp, uv - d1 * fs, 0.0).rgb +
                 gTex0.SampleLevel(gLinearClamp, uv + d2 * fs, 0.0).rgb +
                 gTex0.SampleLevel(gLinearClamp, uv - d2 * fs, 0.0).rgb) * sw;
    }
    flare += star * float3(1.08, 0.94, 0.78) * 0.42;

    return float4(min(flare, 6.0), 1.0);
}

// =========================================================================
// PASS 3: Lean Concert ACES Filmic Tonemap + Chromatic Edge Fringe + GPU Glass HUD
// =========================================================================
float3 AcesFilmic(float3 x)
{
    return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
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

float4 PS_Composite_Concert(VSFullOut i) : SV_Target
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

    col *= saturate(1.06 - r2 * 0.44);
    col = AcesFilmic(col * 1.08);
    col = pow(max(col, 0.0), 1.0 / 2.2);

    if (gHudFlags.x > 0.5) {
        float2 px  = i.uv * gResAspect.xy;
        float2 rel = px - gHudRect.xy;
        float2 sz  = gHudRect.zw;
        if (rel.x >= 0.0 && rel.y >= 0.0 && rel.x < sz.x && rel.y < sz.y) {
            float border  = (rel.x < 1.5 || rel.y < 1.5 || rel.x > sz.x - 1.5 || rel.y > sz.y - 1.5) ? 1.0 : 0.0;
            float leftBar = (rel.x < 4.5) ? 1.0 : 0.0;
            float3 glassBg = float3(0.025, 0.035, 0.062);
            col = lerp(col, glassBg, gAccentColor.a);
            col = lerp(col, gAccentColor.rgb, leftBar * 0.92 + border * 0.35);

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
                            col = (lIdx == 0u) ? gAccentColor.rgb : float3(0.94, 0.97, 1.0);
                        }
                    }
                }
            }

            float2 spOrg = float2(14.0, sz.y - 52.0);
            float2 spSz  = float2(sz.x - 28.0, 34.0);
            float2 spRel = rel - spOrg;
            if (spRel.x >= 0.0 && spRel.y >= 0.0 && spRel.x < spSz.x && spRel.y < spSz.y) {
                col = lerp(col, float3(0.01, 0.015, 0.03), 0.7);
                uint sIdx = min((uint)((spRel.x / spSz.x) * 64.0), 63u);
                float normH = saturate(FetchSparkSample(sIdx) / max(gHudFlags.z, 1.0));
                float yFromBot = 1.0 - (spRel.y / spSz.y);
                if (yFromBot <= normH) {
                    float edge = smoothstep(normH - 0.14, normH, yFromBot);
                    col = lerp(gAccentColor.rgb * 0.42, gAccentColor.rgb * 1.25, edge);
                }
            }

            if (rel.y >= sz.y - 6.0 && rel.y < sz.y - 2.0 && rel.x >= 14.0 && rel.x < sz.x - 14.0) {
                float p = (rel.x - 14.0) / max(sz.x - 28.0, 1.0);
                col = (p <= gHudFlags.y) ? gAccentColor.rgb : float3(0.10, 0.14, 0.22);
            }
        }
    }
    return float4(col, 1.0);
}
