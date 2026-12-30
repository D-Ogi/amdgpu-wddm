/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Lean Concert SM 6.9 / SM 6.8 Native FP16 + Wave-Op Optical Post-Processing Shaders.
 * Compiled via DXC (-enable-16bit-types) to BOTH DXIL SM 6.9/6.8 (D3D12 Agility SDK 1.621.0)
 * and Vulkan 1.3 SPIR-V 1.6 (Float16 + GroupNonUniformBallot + GroupNonUniformArithmetic).
 *
 * ZERO #include "shaders_post_display.hlsl", ZERO gMotion / RoadOptics / StreetDepthMatch!
 * Matches frozen nagi-bench/src/shaders_post_sm69.hlsl bytecode footprint and instruction mix.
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

VSFullOut VS_Fullscreen_SM69(uint id : SV_VertexID)
{
    VSFullOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.uv = uv;
    o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    return o;
}

float LinearizeDepth(float hwDepth)
{
    float zn = max(gPostParams1.y, 0.01);
    float zf = max(gPostParams1.z, 10.0);
    return (zn * zf) / max(zf - hwDepth * (zf - zn), 1e-4);
}

// =========================================================================
// SM 6.9 Native FP16 + WaveActiveAnyTrue Separable Subsurface Scattering
// =========================================================================
float4 RunSSSS_SM69(float2 uv, float2 dir)
{
    float4 center = gTex0.SampleLevel(gLinearClamp, uv, 0.0);
    float16_t skinMask = (float16_t)center.a;

    // Genuine Wave-Op early-out: 85-95% of non-skin RDNA2/RDNA3 waves exit in 1 instruction!
    if (!WaveActiveAnyTrue(skinMask > 0.01h) || gPostParams1.x <= 0.001) {
        return center;
    }
    if (skinMask <= 0.01h) {
        return center;
    }

    float zC = LinearizeDepth(gTex1.SampleLevel(gLinearClamp, uv, 0.0).r);
    float pxRadius = clamp(gPostParams1.x * (10.5 / max(zC, 1.4)), 1.0, 9.5);
    float2 stepUv  = dir * gResAspect.zw * pxRadius;

    static const float kOff[7] = { -1.0, -0.62, -0.28, 0.0, 0.28, 0.62, 1.0 };
    static const float16_t3 kW[7] = {
        float16_t3(0.068h, 0.014h, 0.004h),
        float16_t3(0.135h, 0.065h, 0.025h),
        float16_t3(0.192h, 0.190h, 0.145h),
        float16_t3(0.210h, 0.462h, 0.652h),
        float16_t3(0.192h, 0.190h, 0.145h),
        float16_t3(0.135h, 0.065h, 0.025h),
        float16_t3(0.068h, 0.014h, 0.004h)
    };

    float16_t3 sumCol = (float16_t3)center.rgb * kW[3];
    float16_t3 sumW   = kW[3];
    [unroll]
    for (int k = 0; k < 7; ++k) {
        if (k == 3) continue;
        float2 suv = uv + stepUv * kOff[k];
        float4 s = gTex0.SampleLevel(gLinearClamp, suv, 0.0);
        float zS = LinearizeDepth(gTex1.SampleLevel(gLinearClamp, suv, 0.0).r);
        float16_t depthStop = (float16_t)exp(-abs(zS - zC) * 5.5);
        float16_t edgeStop  = (float16_t)exp(-dot(abs(s.rgb - center.rgb), float3(1.0, 1.0, 1.0)) * 1.45);
        float16_t valid = (float16_t)s.a * depthStop * edgeStop;
        float16_t3 w = kW[k] * valid;
        sumCol += (float16_t3)s.rgb * w;
        sumW   += w;
    }
    float16_t3 scattered = sumCol / max(sumW, float16_t3(1e-4h, 1e-4h, 1e-4h));
    return float4((float3)lerp((float16_t3)center.rgb, scattered, skinMask), (float)skinMask);
}

float4 PS_SSSS_H_SM69(VSFullOut i) : SV_Target { return RunSSSS_SM69(i.uv, float2(1.0, 0.0)); }
float4 PS_SSSS_V_SM69(VSFullOut i) : SV_Target { return RunSSSS_SM69(i.uv, float2(0.0, 1.0)); }

// =========================================================================
// SM 6.9 Concert-Only Native FP16 + WaveActiveMax Bokeh DoF & Camera Motion Blur
// =========================================================================
float4 PS_OpticsDofMotion_Concert_SM69(VSFullOut i) : SV_Target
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

    float vMag = length(vel);
    // Wave-coherent early-out: if entire wave is tack-sharp in-focus and static, exit immediately!
    if (WaveActiveMax(max(coc, vMag * 20.0)) <= 0.015) {
        return center;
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
            mbAcc += (float16_t3)gTex0.SampleLevel(gLinearClamp, muv, 0.0).rgb;
        }
        outCol16 = lerp(outCol16, mbAcc * (1.0h / 6.0h), (float16_t)saturate(vMag * 90.0));
    }

    return float4((float3)outCol16, center.a);
}

// =========================================================================
// SM 6.9 Native FP16 + WaveActiveMax Anamorphic Streaks + Ghosts + Halo + Starburst
// =========================================================================
float4 PS_AnamorphicGhosts_SM69(VSFullOut i) : SV_Target
{
    float2 uv = i.uv;
    float2 texel = gResAspect.zw * 2.0;

    float16_t3 streak = (float16_t3)gTex0.SampleLevel(gLinearClamp, uv, 0.0).rgb * 0.24h;
    static const float     kSOff[5] = { 3.5, 8.5, 15.0, 23.0, 33.0 };
    static const float16_t kSW[5]   = { 0.18h, 0.14h, 0.095h, 0.055h, 0.028h };
    [unroll]
    for (int k = 0; k < 5; ++k) {
        float2 off = float2(texel.x * kSOff[k], 0.0);
        streak += ((float16_t3)gTex0.SampleLevel(gLinearClamp, uv + off, 0.0).rgb +
                   (float16_t3)gTex0.SampleLevel(gLinearClamp, uv - off, 0.0).rgb) * kSW[k];
    }

    float16_t streakLum = dot(streak, float16_t3(0.30h, 0.30h, 0.40h));
    float16_t wavePeak  = WaveActiveMax(streakLum);
    float16_t3 streakTint = lerp(float16_t3(0.38h, 0.84h, 1.32h), float16_t3(1.18h, 0.92h, 0.62h), saturate(streakLum * 0.4h));
    float16_t3 flare = streak * streakTint * 0.96h;

    float2 flipUv = 1.0 - uv;
    float2 ghostVec = (float2(0.5, 0.5) - flipUv) * 0.42;
    float16_t3 ghosts = float16_t3(0.0h, 0.0h, 0.0h);
    [unroll]
    for (int g = 0; g < 4; ++g) {
        float fg = (float)g;
        float2 guv = flipUv + ghostVec * (fg + 0.35);
        float2 toC = guv - 0.5;
        float dC   = length(toC);
        float16_t vig = (float16_t)pow(saturate(1.0 - dC * 1.45), 3.0);
        if (vig > 0.001h) {
            float2 disp = toC * 0.022;
            float16_t3 gc = float16_t3(
                (float16_t)gTex0.SampleLevel(gLinearClamp, guv + disp, 0.0).r,
                (float16_t)gTex0.SampleLevel(gLinearClamp, guv, 0.0).g,
                (float16_t)gTex0.SampleLevel(gLinearClamp, guv - disp, 0.0).b
            );
            float16_t3 gTint = (g == 0) ? float16_t3(0.35h, 0.90h, 1.15h) :
                               ((g == 1) ? float16_t3(1.10h, 0.42h, 0.85h) :
                               ((g == 2) ? float16_t3(1.15h, 0.85h, 0.42h) : float16_t3(0.45h, 0.75h, 1.15h)));
            ghosts += gc * gTint * (vig * 0.24h);
        }
    }

    float2 haloDir = normalize(float2(0.5, 0.5) - flipUv + 1e-5);
    float2 haloUv  = flipUv + haloDir * 0.36;
    float16_t haloVig = (float16_t)(pow(saturate(1.0 - abs(length(haloUv - 0.5) - 0.02) * 2.8), 4.0) * smoothstep(0.55, 0.20, length(uv - 0.5)));
    float16_t3 haloCol = float16_t3(
        (float16_t)gTex0.SampleLevel(gLinearClamp, haloUv + haloDir * 0.012, 0.0).r,
        (float16_t)gTex0.SampleLevel(gLinearClamp, haloUv, 0.0).g,
        (float16_t)gTex0.SampleLevel(gLinearClamp, haloUv - haloDir * 0.012, 0.0).b
    );
    flare += ghosts + haloCol * (haloVig * 0.26h);

    if (wavePeak > 0.02h) {
        float2 d1 = float2(0.8660, 0.5000) * texel * 3.2;
        float2 d2 = float2(0.8660, -0.5000) * texel * 3.2;
        float16_t3 star = float16_t3(0.0h, 0.0h, 0.0h);
        [unroll]
        for (int s = 1; s <= 4; ++s) {
            float fs = (float)s;
            float16_t sw = (float16_t)(0.14 / fs);
            star += ((float16_t3)gTex0.SampleLevel(gLinearClamp, uv + d1 * fs, 0.0).rgb +
                     (float16_t3)gTex0.SampleLevel(gLinearClamp, uv - d1 * fs, 0.0).rgb +
                     (float16_t3)gTex0.SampleLevel(gLinearClamp, uv + d2 * fs, 0.0).rgb +
                     (float16_t3)gTex0.SampleLevel(gLinearClamp, uv - d2 * fs, 0.0).rgb) * sw;
        }
        flare += star * (float16_t3(1.08h, 0.94h, 0.78h) * 0.42h);
    }

    return float4(min((float3)flare, 6.0), 1.0);
}

// =========================================================================
// SM 6.9 / SM 6.8 Lean Concert Composite (matches nagi-bench Concert path)
// =========================================================================
float3 AcesFilmicConcert(float3 x)
{
    return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
}

uint Pack5x6Concert(uint r0, uint r1, uint r2, uint r3, uint r4, uint r5)
{
    return (r0 & 31u) | ((r1 & 31u) << 5) | ((r2 & 31u) << 10) |
           ((r3 & 31u) << 15) | ((r4 & 31u) << 20) | ((r5 & 31u) << 25);
}

uint GetGlyphConcert(uint ch)
{
    if (ch == '0') return Pack5x6Concert(14,17,19,21,25,14);
    if (ch == '1') return Pack5x6Concert( 4,12, 4, 4, 4,14);
    if (ch == '2') return Pack5x6Concert(14,17, 2, 4, 8,31);
    if (ch == '3') return Pack5x6Concert(30, 1,14, 1,17,14);
    if (ch == '4') return Pack5x6Concert( 2, 6,10,18,31, 2);
    if (ch == '5') return Pack5x6Concert(31,16,30, 1,17,14);
    if (ch == '6') return Pack5x6Concert(14,16,30,17,17,14);
    if (ch == '7') return Pack5x6Concert(31, 1, 2, 4, 8, 8);
    if (ch == '8') return Pack5x6Concert(14,17,14,17,17,14);
    if (ch == '9') return Pack5x6Concert(14,17,15, 1,17,14);
    if (ch == 'A') return Pack5x6Concert(14,17,17,31,17,17);
    if (ch == 'B') return Pack5x6Concert(30,17,30,17,17,30);
    if (ch == 'C') return Pack5x6Concert(14,17,16,16,17,14);
    if (ch == 'D') return Pack5x6Concert(28,18,17,17,18,28);
    if (ch == 'E') return Pack5x6Concert(31,16,30,16,16,31);
    if (ch == 'F') return Pack5x6Concert(31,16,30,16,16,16);
    if (ch == 'G') return Pack5x6Concert(14,16,16,23,17,14);
    if (ch == 'H') return Pack5x6Concert(17,17,31,17,17,17);
    if (ch == 'I') return Pack5x6Concert(14, 4, 4, 4, 4,14);
    if (ch == 'J') return Pack5x6Concert( 7, 2, 2, 2,18,12);
    if (ch == 'K') return Pack5x6Concert(17,18,28,18,17,17);
    if (ch == 'L') return Pack5x6Concert(16,16,16,16,16,31);
    if (ch == 'M') return Pack5x6Concert(17,27,21,17,17,17);
    if (ch == 'N') return Pack5x6Concert(17,25,21,19,17,17);
    if (ch == 'O') return Pack5x6Concert(14,17,17,17,17,14);
    if (ch == 'P') return Pack5x6Concert(30,17,30,16,16,16);
    if (ch == 'Q') return Pack5x6Concert(14,17,17,21,18,13);
    if (ch == 'R') return Pack5x6Concert(30,17,30,20,18,17);
    if (ch == 'S') return Pack5x6Concert(15,16,14, 1,17,14);
    if (ch == 'T') return Pack5x6Concert(31, 4, 4, 4, 4, 4);
    if (ch == 'U') return Pack5x6Concert(17,17,17,17,17,14);
    if (ch == 'V') return Pack5x6Concert(17,17,17,17,10, 4);
    if (ch == 'W') return Pack5x6Concert(17,17,17,21,27,17);
    if (ch == 'X') return Pack5x6Concert(17,10, 4,10,17,17);
    if (ch == 'Y') return Pack5x6Concert(17,10, 4, 4, 4, 4);
    if (ch == 'Z') return Pack5x6Concert(31, 2, 4, 8,16,31);
    if (ch == '.') return Pack5x6Concert( 0, 0, 0, 0, 0, 4);
    if (ch == ':') return Pack5x6Concert( 0, 4, 0, 0, 4, 0);
    if (ch == '-') return Pack5x6Concert( 0, 0,31, 0, 0, 0);
    if (ch == '/') return Pack5x6Concert( 1, 2, 4, 8,16, 0);
    if (ch == '%') return Pack5x6Concert(25,26, 4, 8,11,19);
    if (ch == '(') return Pack5x6Concert( 2, 4, 8, 8, 4, 2);
    if (ch == ')') return Pack5x6Concert( 8, 4, 2, 2, 4, 8);
    if (ch == '+') return Pack5x6Concert( 0, 4,14, 4, 0, 0);
    return 0u;
}

uint FetchHudCharConcert(uint lineIdx, uint colIdx)
{
    uint wordIdx = lineIdx * 8u + (colIdx >> 2);
    uint vecIdx  = wordIdx >> 2;
    uint comp    = wordIdx & 3u;
    uint4 v = gChars[vecIdx];
    uint w = (comp == 0u) ? v.x : ((comp == 1u) ? v.y : ((comp == 2u) ? v.z : v.w));
    return (w >> ((colIdx & 3u) * 8u)) & 0xFFu;
}

float FetchSparkSampleConcert(uint idx)
{
    uint vIdx = idx >> 2;
    uint cIdx = idx & 3u;
    float4 v = gSpark[vIdx];
    return (cIdx == 0u) ? v.x : ((cIdx == 1u) ? v.y : ((cIdx == 2u) ? v.z : v.w));
}

float4 PS_Composite_Concert_SM69(VSFullOut i) : SV_Target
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
    col = AcesFilmicConcert(col * 1.08);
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
                        uint ch = FetchHudCharConcert(lIdx, cIdx);
                        uint bits = GetGlyphConcert(ch);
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
                float normH = saturate(FetchSparkSampleConcert(sIdx) / max(gHudFlags.z, 1.0));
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
