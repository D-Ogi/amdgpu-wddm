/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Shared World Shaders for S1..S6 (PS_WorldSky, VS_WorldScene, PS_WorldRoad,
 * PS_WorldScene, VS_WorldParticles, PS_WorldParticles, VS_Shadow, PS_Shadow).
 *
 * Uses frozen 1024 B FrameCB and bindings t0..t13, s0..s2 from shaders_cb.hlsli:
 *   t4 / gMotion       : StructuredBuffer<MotionPair> (stride 352 B, VS + PS)
 *   t5 / gShadowMap    : Texture2DArray<float> with s2 / gShadowCmp
 *   t6..t8 / gMat*     : MaterialBank Texture2DArray (base, normal, rough) with s1 / gAnisoWrap
 *   t9 / gRoomWindows  : Texture2DArray<float4> interior window atlas
 *   t10 / gSky         : TextureCube<float4> physical sky cube (sampled with s0 / gLinearClamp)
 *   t11 / gDepthAo     : Texture2D<float> screen-space ambient occlusion
 *   t12 / gScreenRefl  : Texture2D<float4> screen-space reflection buffer
 *   t13 / gMaterialInfo: StructuredBuffer<float4> (xy = 1/m, z = metallic, w = alphaCutoff)
 */

#include "shaders_cb.hlsli"

// ---- Utility math, spectral color & procedural noise ----
float Hash21(float2 p)
{
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}

float ValueNoise(float2 p)
{
    float2 i = floor(p);
    float2 f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = Hash21(i);
    float b = Hash21(i + float2(1.0, 0.0));
    float c = Hash21(i + float2(0.0, 1.0));
    float d = Hash21(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

float Fbm(float2 p)
{
    float v = 0.0;
    float a = 0.5;
    float2x2 rot = float2x2(0.8, 0.6, -0.6, 0.8);
    [unroll]
    for (int i = 0; i < 4; ++i) {
        v += a * ValueNoise(p);
        p = mul(p, rot) * 2.04 + float2(17.1, 31.7);
        a *= 0.5;
    }
    return v;
}

float3x3 RotY(float a)
{
    float c = cos(a), s = sin(a);
    return float3x3(c, 0, s,  0, 1, 0,  -s, 0, c);
}

float3x3 RotX(float a)
{
    float c = cos(a), s = sin(a);
    return float3x3(1, 0, 0,  0, c, -s,  0, s, c);
}

float3x3 RotZ(float a)
{
    float c = cos(a), s = sin(a);
    return float3x3(c, -s, 0,  s, c, 0,  0, 0, 1);
}

float3 SpectralColor(float u)
{
    float x = saturate(u) * 6.0;
    float r = saturate(abs(x - 3.0) - 1.0);
    float g = saturate(2.0 - abs(x - 2.0));
    float b = saturate(2.0 - abs(x - 4.0));
    float3 c = float3(
        saturate(1.6 * exp(-pow((u - 0.88) * 3.8, 2.0)) + 0.55 * exp(-pow((u - 0.08) * 5.0, 2.0))),
        saturate(1.3 * exp(-pow((u - 0.52) * 3.5, 2.0)) + 0.45 * exp(-pow((u - 0.72) * 4.5, 2.0))),
        saturate(1.5 * exp(-pow((u - 0.22) * 3.8, 2.0)) + 0.65 * exp(-pow((u - 0.05) * 4.5, 2.0)))
    );
    return lerp(float3(b, g, r), c, 0.65);
}

// =========================================================================
// WORLD SKY - Daylight & Coastal Midnight Sky
// =========================================================================
#include "day_sky.hlsl"

float3 EvalSkyColor(float3 rd, float t)
{
    rd = normalize(rd);
    float3 col = float3(0.0, 0.0, 0.0);
    if (gWorldExtra[1].y > 0.5) {
        col = gSky.SampleLevel(gLinearClamp, rd, 0.0).rgb;
    } else if (Daylight()) {
        col = DaySky(rd);
    } else {
        float horizon = saturate(1.0 - abs(rd.y));

        // A low cloud deck picks up the horizon light. Keep the sky neutral
        // above it and limit the width of the glow behind the bridge.
        if (gTrafficOptions.w > 0.5) {
            float2 cloudUv = rd.xz / (0.32 + max(0.0, rd.y));
            float cloud = Fbm(cloudUv * 2.8 + float2(t * 0.006, -0.5));
            float rim = pow(horizon, 9.0);
            float back = saturate(dot(rd, normalize(gVolLightDirPos.xyz - gCamPosTime.xyz)));
            float3 dark = float3(0.0016, 0.0030, 0.0048);
            float3 light = float3(0.036, 0.052, 0.064) * rim
                         + float3(0.034, 0.095, 0.139) * pow(back, 24.0);
            col = dark + light * (0.36 + 1.05 * smoothstep(0.24, 0.76, cloud));
        } else {
            float3 zenith = float3(0.001, 0.002, 0.008);
            float3 midSky = float3(0.003, 0.007, 0.022);
            float3 horCol = float3(0.012, 0.022, 0.052);
            col = lerp(zenith, midSky, pow(horizon, 2.0));
            col = lerp(col, horCol, pow(horizon, 5.2));

            float landGlow = smoothstep(0.35, -0.55, rd.x) * pow(horizon, 6.2);
            float bayGlow  = smoothstep(-0.15, 0.60, rd.x) * pow(horizon, 6.8);
            col += float3(0.16, 0.04, 0.14) * landGlow * 0.34;
            col += float3(0.20, 0.12, 0.05) * landGlow * 0.22;
            col += float3(0.03, 0.18, 0.28) * bayGlow  * 0.36;

            if (rd.y > -0.05) {
                float2 skyUv = rd.xz / (max(rd.y, 0.06) + 0.30);

                float n1 = Fbm(skyUv * 1.15 + float2(t * 0.015, -t * 0.010));
                float n2 = Fbm(skyUv * 2.15 - float2(t * 0.016,  t * 0.020) + n1 * 1.35);
                float curtain = smoothstep(0.42, 0.84, n2) * smoothstep(0.05, 0.26, rd.y) * smoothstep(0.72, 0.24, rd.y);
                float3 aurCol = lerp(float3(0.04, 0.88, 1.00), float3(1.00, 0.16, 0.62), smoothstep(0.35, 0.72, n1));
                col += aurCol * curtain * 0.38;

                float cloud = smoothstep(0.48, 0.80, Fbm(skyUv * 1.9 + float2(0.8, -0.4)));
                float cloudMask = smoothstep(0.02, 0.16, rd.y) * smoothstep(0.45, 0.12, rd.y);
                float3 cloudLit = lerp(float3(0.015, 0.065, 0.135), float3(0.16, 0.06, 0.12), smoothstep(0.20, -0.45, rd.x));
                col += cloudLit * cloud * cloudMask * 0.32;

                float skyFade = smoothstep(0.06, 0.22, rd.y);
                {
                    float2 g1 = skyUv * 155.0;
                    float2 c1 = floor(g1);
                    float2 l1 = frac(g1) - 0.5;
                    float s1 = Hash21(c1);
                    if (s1 > 0.986) {
                        float2 jit = (float2(Hash21(c1 + 13.7), Hash21(c1 + 29.3)) - 0.5) * 0.62;
                        float d2 = dot(l1 - jit, l1 - jit);
                        float pin = exp(-d2 * 380.0);
                        float mag = pow(Hash21(c1 + 53.1), 3.4);
                        float temp = Hash21(c1 + 77.9);
                        float3 sCol = lerp(float3(0.80, 0.90, 1.00), float3(1.00, 0.96, 0.90), temp);
                        col += sCol * (pin * (0.28 + 1.85 * mag) * skyFade);
                    }
                    float2 g2 = skyUv * 290.0 + float2(17.3, 41.9);
                    float2 c2 = floor(g2);
                    float2 l2 = frac(g2) - 0.5;
                    float s2 = Hash21(c2);
                    if (s2 > 0.962) {
                        float2 jit = (float2(Hash21(c2 + 19.1), Hash21(c2 + 43.7)) - 0.5) * 0.64;
                        float d2 = dot(l2 - jit, l2 - jit);
                        float pin = exp(-d2 * 480.0);
                        float mag = pow(Hash21(c2 + 91.7), 4.2);
                        float3 sCol = lerp(float3(0.76, 0.88, 1.00), float3(0.97, 0.98, 1.00), Hash21(c2 + 61.3));
                        col += sCol * (pin * (0.10 + 0.55 * mag) * skyFade);
                    }
                }
            }

            float3 moonDir = normalize(gVolLightDirPos.xyz - gCamPosTime.xyz);
            float mDot = saturate(dot(rd, moonDir));
            col += float3(0.06, 0.36, 0.56) * pow(mDot, 10.0) * 0.18;
            col += float3(0.65, 0.85, 1.00) * pow(mDot, 64.0) * 0.26;
        }
    }

    return col;
}

float3 EvaluatePointLights(float3 wp, float3 N, float3 V, float3 albedo, float metallic, float rough)
{
    float3 sum = float3(0.0, 0.0, 0.0);
    float3 F0 = lerp(float3(0.04, 0.04, 0.04), albedo, metallic);
    float specPow = lerp(18.0, 240.0, 1.0 - rough);

    [unroll]
    for (int i = 0; i < 4; ++i) {
        float3 Lvec = gLightPos[i].xyz - wp;
        float dist2 = max(dot(Lvec, Lvec), 2.5);
        float3 L = normalize(Lvec);
        float3 H = normalize(L + V);
        float ndl = saturate(dot(N, L));
        float ndh = saturate(dot(N, H));
        float atten = gLightColor[i].w / (dist2 + 10.0);
        float3 spec = F0 * pow(ndh, specPow) * (specPow * 0.025 + 0.42);
        sum += (albedo * (1.0 - metallic * 0.82) * ndl + spec) * gLightColor[i].rgb * atten;
    }
    return sum;
}

float4 PS_WorldSky(VSFullOut i) : SV_Target
{
    float2 ndc = float2(i.uv.x * 2.0 - 1.0, 1.0 - i.uv.y * 2.0);
    float4 wp  = mul(float4(ndc, 1.0, 1.0), gInvViewProj);
    float3 rd  = normalize(wp.xyz / wp.w - gCamPosTime.xyz);
    float3 skyCol;
    if (gWorldExtra[1].y > 0.5) {
        skyCol = gSky.SampleLevel(gLinearClamp, rd, 0.0).rgb;
    } else if (Daylight()) {
        skyCol = CloudLayer(rd);
    } else {
        skyCol = EvalSkyColor(rd, gCamPosTime.w);
    }
    return float4(skyCol, 0.0);
}

// =========================================================================
// WORLD GEOMETRY & SHADOW VERTEX STRUCTURES
// =========================================================================
struct VSSceneIn
{
    float3 pos           : POSITION;
    float3 normal        : NORMAL;
    float2 uv            : TEXCOORD0;
    float4 instPosScale  : TEXCOORD1;
    float4 instRotPhase  : TEXCOORD2;
    float4 instColEmiss  : TEXCOORD3;
    float4 instExtra     : TEXCOORD4;
};

struct VSSceneOut
{
    float4 clipPos  : SV_Position;
    float3 worldPos : TEXCOORD0;
    float3 normal   : TEXCOORD1;
    float2 uv       : TEXCOORD2;
    float4 accent   : TEXCOORD3;
    float4 extra    : TEXCOORD4;
    float3 localPos : TEXCOORD5;
};

struct VSShadowOut
{
    float4 clipPos              : SV_Position;
    float2 uv                   : TEXCOORD0;
    nointerpolation uint matIdx : TEXCOORD1;
};

// Keep the finite road grid in camera space. The same two periodic
// waves place the CPU instances and bend the road and the barriers.
// Positive travel is along -Z. Ten slots divide the 20-tile route.
// Sample between texel centres, including the duplicate end row.
float4 StreetSample(float lateral, float travel)
{
    float chunk = travel / 80.0;
    float slot = floor(chunk);
    slot -= floor(slot / 10.0) * 10.0;
    float y = slot * 513.0 + frac(chunk) * 512.0;
    float2 uv = (float2(saturate(lateral) * 255.0, y) + 0.5) / float2(256.0, 5130.0);
    return gTex0.SampleLevel(gLinearClamp, uv, 0.0);
}

float DriveCenter(float z)
{
    return 16.0 * sin(z * 0.01178097245) + 4.5 * sin(z * 0.02748893572);
}

// Shared world-space vertex transform for VS_WorldScene and VS_Shadow.
// Vehicle transforms read gMotion[carIdx].current (stride 352 B, t4) when motionCount > 0.
// The shadow and colour passes transform the same local vertex before projection.
float3 EvalFoliageWind(float3 localPos, float packedWind, float phase, bool cutout)
{
    float weight = cutout ? saturate(localPos.y * 0.9 + length(localPos.xz) * 0.16)
                          : fmod(packedWind, 256.0) / 255.0;
    float twig = cutout ? localPos.x + localPos.z : floor(packedWind / 256.0) / 255.0;
    float gust = gCamPosTime.w * 1.65 + phase * 6.2831853;
    return weight * float3(0.028 * sin(gust) + 0.007 * sin(2.4 * gust + twig),
                           0.0, 0.012 * cos(gust + twig));
}

float3 SampleSprig(float2 uv, float2 dx, float2 dy)
{
    float4 sprig = gFoliageAtlas.SampleGrad(gLinearClamp, uv, dx, dy);
    clip(sprig.a - 0.5);
    return sprig.rgb;
}

void TransformWorldVertex(VSSceneIn v, out float3 wp, out float3 wn,
                          out float meshType, out bool isMirror,
                          out bool hideVert, out float oncomingFlag)
{
    isMirror = (v.instExtra.x < -0.5);
    meshType = isMirror ? (-v.instExtra.x - 100.0) : v.instExtra.x;
    hideVert = false;
    oncomingFlag = v.instExtra.w;

    float3 lp = v.pos;
    float3 ln = v.normal;
    wp = lp;
    wn = ln;

    uint motionCount = min((uint)round(max(gMotionParams.x, 0.0)), MotionCapacity);

    if (meshType < 0.5) {
        wp = lp;
        wn = float3(0.0, 1.0, 0.0);
    } else if (meshType < 1.5) {
        float h = v.instPosScale.w;
        float w = v.instRotPhase.w;
        float3 scaled = float3(lp.x * w, lp.y * h, lp.z * w);
        float3x3 ry = RotY(v.instRotPhase.x);
        wp = mul(scaled, ry) + v.instPosScale.xyz;
        wn = normalize(mul(float3(ln.x / max(w, 0.5), ln.y / max(h, 0.5), ln.z / max(w, 0.5)), ry));
    } else if (meshType < 2.5) {
        wp = lp;
        wn = normalize(ln);
    } else if (meshType < 3.5 && v.instExtra.y >= 5.5) {
        float3 scale = float3(v.instPosScale.w, v.instRotPhase.y, v.instRotPhase.w);
        float3x3 ry = RotY(v.instRotPhase.x);
        wp = mul(lp * scale, ry) + v.instPosScale.xyz
           + EvalFoliageWind(lp, v.uv.y, v.instRotPhase.z, v.instExtra.y > 7.5);
        wn = normalize(mul(ln / max(scale, 0.001), ry));
    } else if (meshType < 3.5) {
        float3x3 ry = RotY(v.instRotPhase.x);
        wp = mul(lp * v.instPosScale.w, ry) + v.instPosScale.xyz;
        wn = normalize(mul(ln, ry));
    } else if (meshType < 4.5 || abs(meshType - 11.0) < 0.5) {
        if (motionCount > 0u) {
            uint rawTag = (uint)round(max(v.instExtra.z, 1.0));
            uint carIdx = rawTag - 1u;
            if (carIdx < motionCount) {
                BodyPose pose = gMotion[carIdx].current;
                if (dot(pose.xRow.xyz, pose.xRow.xyz) > 0.25) {
                    wp = BodyToWorld(lp * v.instPosScale.w, pose, 1.0);
                    wn = normalize(BodyToWorld(ln, pose, 0.0));
                } else {
                    hideVert = true;
                }
            } else {
                hideVert = true;
            }
        } else {
            float3x3 ry = RotY(v.instRotPhase.x);
            wp = mul(lp * v.instPosScale.w, ry) + v.instPosScale.xyz;
            wn = normalize(mul(ln, ry));
        }
    } else if (meshType < 5.5) {
        if (v.instExtra.y >= 1.5) {
            wp = lp;
            wp.z += v.instPosScale.z;
            wn = normalize(ln);
        } else if (motionCount > 0u) {
            uint rawTag = (uint)round(max(v.instExtra.z, 1.0));
            uint carIdx = rawTag - 1u;
            if (carIdx < motionCount) {
                BodyPose pose = gMotion[carIdx].current;
                if (dot(pose.xRow.xyz, pose.xRow.xyz) > 0.25) {
                    wp = BodyToWorld(lp * v.instPosScale.w, pose, 1.0);
                    wn = normalize(BodyToWorld(ln, pose, 0.0));
                    oncomingFlag = (pose.zRow.z < 0.0) ? 1.0 : 0.0;
                } else {
                    hideVert = true;
                }
            } else {
                hideVert = true;
            }
        } else {
            float3x3 ry = RotY(v.instRotPhase.x);
            wp = mul(lp * v.instPosScale.w, ry) + v.instPosScale.xyz;
            wn = normalize(mul(ln, ry));
        }
    } else if (abs(meshType - 13.0) < 0.5) {
        if (motionCount > 0u) {
            uint carIdx = (uint)round(max(v.instExtra.z, 0.0));
            if (carIdx < motionCount) {
                BodyPose pose = gMotion[carIdx].current;
                if (dot(pose.xRow.xyz, pose.xRow.xyz) > 0.25) {
                    wp = BodyToWorld(lp, pose, 1.0);
                    wn = normalize(BodyToWorld(ln, pose, 0.0));
                } else {
                    hideVert = true;
                }
            } else {
                hideVert = true;
            }
        } else {
            float3x3 ry = RotY(v.instRotPhase.x);
            wp = mul(lp, ry) + v.instPosScale.xyz;
            wn = mul(ln, ry);
        }
    } else if (abs(meshType - 12.0) < 0.5) {
        float len = v.instPosScale.w;
        float rad = v.instRotPhase.w;
        float3 scaled = float3(lp.x * rad, lp.y * len, lp.z * rad);
        if (v.instExtra.y < 0.5) {
            wp = scaled + v.instPosScale.xyz;
            wn = normalize(ln);
        } else {
            float3x3 rot = mul(RotX(-v.instRotPhase.y), RotY(v.instRotPhase.x));
            wp = mul(scaled, rot) + v.instPosScale.xyz;
            wn = normalize(mul(ln, rot));
        }
    } else if (abs(meshType - 14.0) < 0.5) {
        // World PBR MaterialBank geometry (buildings, props, foliage, road overlays)
        float3x3 ry = RotY(v.instRotPhase.x);
        wp = mul(lp * v.instPosScale.w, ry) + v.instPosScale.xyz;
        wn = normalize(mul(ln, ry));
    }

    if (meshType < 0.5 || abs(meshType - 2.0) < 0.5) {
        wp.x += DriveCenter(lp.z - gStageParams.w) - DriveCenter(lp.z);
    }
    if (meshType < 0.5 && v.uv.x < -11.8) {
        float bank = -v.uv.x - 11.8;
        float relief = StreetSample(bank / 112.0, gStageParams.w - lp.z).b;
        wp.y += smoothstep(0.0, 36.0, bank) * (0.25 + 4.25 * relief);
    }
}

VSSceneOut VS_WorldScene(VSSceneIn v)
{
    VSSceneOut o;
    float3 wp, wn;
    float meshType, oncomingFlag;
    bool isMirror, hideVert;
    TransformWorldVertex(v, wp, wn, meshType, isMirror, hideVert, oncomingFlag);

    if (hideVert || (gCubePassParams.x > 0.5 && (abs(meshType - 4.0) < 0.5 || abs(meshType - 11.0) < 0.5))) {
        o.clipPos  = float4(0.0, 0.0, 2.0, 1.0);
        o.worldPos = float3(0.0, 0.0, 0.0);
        o.normal   = float3(0.0, 1.0, 0.0);
        o.uv       = v.uv;
        o.accent   = v.instColEmiss;
        o.extra    = v.instExtra;
        o.localPos = v.pos;
        return o;
    }

    if (isMirror) {
        wp.y = -wp.y;
        wn.y = -wn.y;
    }

    o.worldPos = wp;
    o.normal   = wn;
    o.uv       = v.uv;
    o.accent   = v.instColEmiss;
    o.extra    = float4(v.instExtra.xyz, oncomingFlag);
    o.localPos = v.pos;
    if (meshType >= 0.5 && meshType < 1.5) {
        float along = dot(v.pos.xz, float2(v.normal.z, -v.normal.x));
        o.localPos.xy = float2(along * v.instRotPhase.w, v.pos.y * v.instPosScale.w);
    }
    o.clipPos  = mul(float4(wp, 1.0), gViewProj);
    return o;
}

// =========================================================================
// DEPTH-ONLY SHADOW PASS (VS_Shadow / PS_Shadow)
// Transforms by gShadowParams[0..3] light VP (fallback gViewProj).
// PS_Shadow supports alpha-tested foliage cutout via gMatBase + gMaterialInfo + gAnisoWrap.
// =========================================================================
VSShadowOut VS_Shadow(VSSceneIn v)
{
    VSShadowOut o;
    float3 wp, wn;
    float meshType, oncomingFlag;
    bool isMirror, hideVert;
    TransformWorldVertex(v, wp, wn, meshType, isMirror, hideVert, oncomingFlag);

    if (isMirror || hideVert || abs(meshType - 12.0) < 0.5 || abs(meshType - 13.0) < 0.5) {
        o.clipPos = float4(0.0, 0.0, 2.0, 1.0);
        o.uv      = float2(0.0, 0.0);
        o.matIdx  = 0xFFFFFFFFu;
        return o;
    }

    if (dot(gShadowParams[3], gShadowParams[3]) > 0.0001) {
        float4x4 lightVP = float4x4(gShadowParams[0], gShadowParams[1], gShadowParams[2], gShadowParams[3]);
        o.clipPos = mul(float4(wp, 1.0), lightVP);
    } else {
        o.clipPos = mul(float4(wp, 1.0), gViewProj);
    }
    o.uv     = v.uv;
    if (abs(meshType - 3.0) < 0.5 && v.instExtra.y > 7.5) {
        o.matIdx = 0xFFFFFFFEu;
        return o;
    }
    o.matIdx = (abs(meshType - 14.0) < 0.5) ? (uint)round(max(v.instExtra.y, 0.0)) : 0xFFFFFFFFu;
    return o;
}

void PS_Shadow(VSShadowOut i)
{
    float2 ddxUv = ddx(i.uv);
    float2 ddyUv = ddy(i.uv);
    uint matCount = (uint)round(max(gWorldExtra[1].x, 0.0));
    if (i.matIdx == 0xFFFFFFFEu) {
        SampleSprig(i.uv, ddxUv, ddyUv);
        return;
    }
    if (i.matIdx < matCount) {
        float4 info = gMaterialInfo[i.matIdx];
        float cutoff = info.w;
        if (cutoff > 0.0) {
            float2 tileUv = i.uv * info.xy;
            float alpha = gMatBase.SampleGrad(gAnisoWrap, float3(tileUv, (float)i.matIdx),
                                              ddxUv * info.xy, ddyUv * info.xy).a;
            if (alpha < cutoff) {
                discard;
            }
        }
    }
}

VSShadowOut VS_Shadow_SM69(VSSceneIn v) { return VS_Shadow(v); }
void PS_Shadow_SM69(VSShadowOut i) { PS_Shadow(i); }

// =========================================================================
// WORLD SHADOW MAP LOOKUP (gShadowMap t5 + gShadowCmp s2)
// =========================================================================
float EvalWorldShadow(float3 worldPos, float cascadeIdx)
{
    float vis = 1.0;
    if (gWorldExtra[0].x >= 0.5) {
        float4x4 lightVP = float4x4(gShadowParams[0], gShadowParams[1], gShadowParams[2], gShadowParams[3]);
        float4 lp = mul(float4(worldPos, 1.0), lightVP);
        if (lp.w > 1e-5) {
            float3 ndc = lp.xyz / lp.w;
            float2 uv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
            if (uv.x > 0.001 && uv.y > 0.001 && uv.x < 0.999 && uv.y < 0.999 && ndc.z > 0.0 && ndc.z < 1.0) {
                float bias = max(gWorldExtra[0].y, 0.0005);
                vis = gShadowMap.SampleCmpLevelZero(gShadowCmp, float3(uv, cascadeIdx), ndc.z - bias);
            }
        }
    }
    return vis;
}

float3 EvalExpresswayGantrySign(float2 uv)
{
    float2 p = float2(uv.x, saturate((uv.y - 0.56) / 0.18));
    float3 bg = lerp(float3(0.006, 0.11, 0.17), float3(0.012, 0.20, 0.28), p.y);
    float bx = min(p.x, 1.0 - p.x);
    float by = min(p.y, 1.0 - p.y);
    float border = saturate((1.0 - smoothstep(0.020, 0.032, bx)) + (1.0 - smoothstep(0.040, 0.062, by)));

    float shield = step(0.07, p.x) * step(p.x, 0.22) * step(0.54, p.y) * step(p.y, 0.86);
    float shieldInner = step(0.095, p.x) * step(p.x, 0.195) * step(0.61, p.y) * step(p.y, 0.79);
    float3 col = bg;
    col = lerp(col, float3(0.06, 0.92, 1.00) * 1.35, shield);
    col = lerp(col, float3(0.015, 0.10, 0.18), shieldInner);

    float row1 = step(0.28, p.x) * step(p.x, 0.88) * step(0.70, p.y) * step(p.y, 0.81);
    float row2 = step(0.28, p.x) * step(p.x, 0.72) * step(0.53, p.y) * step(p.y, 0.62);
    float textMask = saturate(row1 * smoothstep(0.18, 0.32, frac(p.x * 16.0)) + row2 * smoothstep(0.22, 0.38, frac(p.x * 22.0 + 0.3)) * 0.85);

    float arrows = 0.0;
    [unroll]
    for (int k = 0; k < 2; ++k) {
        float cx = (k == 0) ? 0.34 : 0.72;
        float dx = abs(p.x - cx);
        float stem = step(dx, 0.018) * step(0.18, p.y) * step(p.y, 0.42);
        float headY = saturate((p.y - 0.09) / 0.17);
        float head = step(dx, headY * 0.065) * step(0.09, p.y) * step(p.y, 0.26);
        arrows = max(arrows, max(stem, head));
    }

    col += float3(0.88, 0.96, 1.00) * (border * 1.30 + textMask * 1.40);
    col += float3(1.00, 0.82, 0.30) * (arrows * 2.00);
    return col;
}

#include "traffic_road.hlsl"
#include "glass_facade.hlsl"
#include "street_surfaces.hlsl"
#include "coupe_finish.hlsl"
#include "road_reflection.hlsl"

float4 ShadeFloor(VSSceneOut i, float3 N, float3 V, float distCam, float t, bool filteredFloor)
{
    float3 col = 0.0;
    float outAlpha = 1.0;
    // =========================================================================
    // 0: TEXTURED RAIN-SLICKED 4-LANE ASPHALT + DARK RIPPLING COASTAL BAY WATER
    // =========================================================================
    float lat   = i.uv.x;
    float roadZ = i.uv.y - gStageParams.w;

    if (lat > 11.45) {
        float2 wUv = i.worldPos.xz * 0.18;
        float w1 = sin(wUv.x * 4.4 + wUv.y * 1.8 + t * 1.4) * 0.5 + 0.5;
        float w2 = Fbm(wUv * 2.8 + float2(t * 0.22, -t * 0.35));
        float w3 = Fbm(wUv * 6.5 - float2(t * 0.30,  t * 0.18));
        float3 waterN = normalize(float3((w2 - 0.5) * 0.18 + (w3 - 0.5) * 0.09, 1.0, (w1 - 0.5) * 0.22 + (w3 - 0.5) * 0.12));
        float wNdv = saturate(dot(waterN, V));
        float wFres = pow(1.0 - wNdv, 3.8);

        float3 R = reflect(-V, waterN);
        float3 skyRefl = EvalSkyColor(float3(R.x, abs(R.y) + 0.02, R.z), t);
        float3 deepSea = float3(0.001, 0.005, 0.014);
        col = deepSea + skyRefl * (0.24 + 0.72 * wFres);

        float rippleSpark = pow(saturate(w2 * 0.55 + w3 * 0.55), 5.0);
        float bridgeZone = exp(-pow((i.worldPos.x - 28.0) / 42.0, 2.0)) * smoothstep(-25.0, -90.0, i.worldPos.z);
        col += lerp(float3(0.06, 0.80, 1.00), float3(1.00, 0.78, 0.30), w1) * rippleSpark * bridgeZone * 0.55;

        outAlpha = saturate(0.28 + 0.24 * (1.0 - wFres));
        if (filteredFloor) {
            float2 screen = i.clipPos.xy * gResAspect.zw;
            float3 reflected = gTex1.SampleLevel(gLinearClamp, screen + waterN.xz * 0.036, 0).rgb;
            col = lerp(reflected, col, outAlpha);
            outAlpha = 1.0;
        }
    }
    else if (lat >= -11.45) {
        float aa = max(0.014, distCam * 0.0020);

        float2 weather = StreetSample(lat / 23.0 + 0.5, -roadZ).rg;
        float pNoise1 = weather.r;
        float pNoise2 = weather.g;
        float rutBias = 0.09 * exp(-pow((abs(lat) - 3.2) / 1.1, 2.0))
                      + 0.09 * exp(-pow((abs(lat) - 7.2) / 1.1, 2.0));
        float puddle = smoothstep(0.46, 0.66, pNoise1 * 0.78 + pNoise2 * 0.22 + rutBias);

        float grain1 = ValueNoise(float2(lat * 26.0, roadZ * 26.0));
        float grain2 = ValueNoise(float2(lat * 64.0, roadZ * 64.0));
        float grain  = grain1 * 0.46 + grain2 * 0.32 + weather.g * 0.22;
        bool wetRoad = gTrafficOptions.z > 0.5;
        float gravel = 1.0;
        if (wetRoad) {
            float track = abs(frac((abs(lat) - 1.2) * 0.25) - 0.5) * 4.0;
            float tire = 1.0 - smoothstep(0.10, 0.34, abs(track - 0.78));
            float drain = ValueNoise(float2(lat * 2.3, roadZ * 0.53));
            float film = 0.62 * weather.r + 0.21 * weather.g + 0.17 * drain;
            puddle = smoothstep(0.57, 0.78, film + 0.055 * tire);
            float fine = 1.0 - smoothstep(5.5, 16.0, distCam);
            float mid = 1.0 - smoothstep(12.0, 42.0, distCam);
            grain1 = lerp(0.5, grain1, mid);
            grain2 = lerp(0.5, grain2, fine);
            grain = 0.48 * grain1 + 0.27 * grain2 + 0.25 * drain;
            gravel = clamp(1.0 + (grain - 0.5) * 2.15 + 0.14 * tire, 0.33, 1.75);
        }
        float rough = wetRoad ? lerp(0.51 - 0.19 * grain, 0.065, puddle)
                              : lerp(0.38, 0.04, puddle);

        float bumpAmp = lerp(0.090, 0.008, puddle);
        float3 roadN = normalize(float3((grain1 - 0.5) * bumpAmp, 1.0, (grain2 - 0.5) * bumpAmp));
        float rNdv = saturate(dot(roadN, V));
        float rFres = pow(1.0 - rNdv, 3.6);

        float3 asphaltBase = float3(0.007, 0.009, 0.015) * (0.70 + 0.60 * grain);
        asphaltBase = lerp(asphaltBase, float3(0.002, 0.004, 0.008), puddle * 0.65);

        if (wetRoad)
            asphaltBase = float3(0.0033, 0.0043, 0.0051) * gravel * (1.0 - 0.55 * puddle);

        float outerLine = smoothstep(0.11 + aa, 0.04, abs(abs(lat) - 9.45));
        float medLine   = smoothstep(0.09 + aa, 0.03, abs(abs(lat) - 1.12));
        float dashCycle = frac(roadZ / 8.0);
        float dashMask  = smoothstep(0.02, 0.08, dashCycle) * smoothstep(0.46, 0.40, dashCycle);
        float laneDash  = smoothstep(0.10 + aa, 0.03, abs(abs(lat) - 5.20)) * dashMask;

        float3 paintCol = float3(0.68, 0.74, 0.82) * (outerLine * 0.88 + laneDash * 1.05)
                        + float3(0.95, 0.68, 0.16) * (medLine * 0.90);

        float studZ = abs(frac(roadZ / 5.0) - 0.5) * 5.0;
        float studCenter = smoothstep(0.16 + aa, 0.0, abs(abs(lat) - 5.20)) * smoothstep(0.24 + aa, 0.0, studZ);
        float studEdge   = smoothstep(0.16 + aa, 0.0, abs(abs(lat) - 1.25)) * smoothstep(0.24 + aa, 0.0, studZ);
        float studOuter  = smoothstep(0.16 + aa, 0.0, abs(abs(lat) - 9.55)) * smoothstep(0.24 + aa, 0.0, studZ);
        float3 studs = float3(0.06, 0.94, 1.00) * studCenter * 2.5
                     + float3(1.00, 0.72, 0.18) * (studEdge * 2.3 + studOuter * 1.8);

        float3 R = reflect(-V, roadN);
        float3 skyRefl = EvalSkyColor(float3(R.x, abs(R.y), R.z), t);
        col = asphaltBase + paintCol * 0.30;
        col += skyRefl * lerp(0.06, 0.30, puddle) * (0.20 + 0.80 * rFres);
        col += EvaluatePointLights(i.worldPos, roadN, V, asphaltBase + paintCol * 0.50, lerp(0.14, 0.82, puddle), rough) * 0.85;

        float archPool = exp(-pow(abs(frac((roadZ + 34.0) / 32.0) - 0.5) * 32.0 / 9.0, 2.0));
        float archAlt  = step(0.5, frac((roadZ + 34.0) / 64.0));
        float3 archLightCol = lerp(float3(0.05, 0.88, 1.00), float3(1.00, 0.74, 0.26), archAlt);
        col += archLightCol * archPool * lerp(0.06, 0.22, puddle) * (0.40 + 0.60 * rFres);

        if (wetRoad) {
            float3 base = asphaltBase + paintCol * 0.30;
            col = base + (col - base) * (0.095 + 0.19 * puddle) * gravel;
            col += paintCol * 0.36;
        }

        float2 dHero = i.worldPos.xz - gStageCenter.xz;
        float hy = gStageCenter.w;
        float ch = cos(hy), sh = sin(hy);
        float2 hLoc = float2(dHero.x * ch + dHero.y * sh, -dHero.x * sh + dHero.y * ch);
        float carFoot = length(float2(hLoc.x / 1.18, hLoc.y / 2.52));
        float carShadow = smoothstep(0.76, 1.22, carFoot);
        col *= lerp(0.10, 1.0, carShadow);

        float tailGate = smoothstep(1.40, 2.85, hLoc.y) * exp(-max(hLoc.y - 2.40, 0.0) * 0.32);
        float tailSpill = exp(-pow(hLoc.x / 1.38, 2.0)) * tailGate;
        if (wetRoad) {
            float strip = abs(abs(hLoc.x) - 0.70);
            float lamps = exp(-strip * strip * 9.0) * tailGate;
            tailSpill = (0.14 * tailSpill + 0.61 * lamps) * gravel;
        }
        col += float3(1.15, 0.06, 0.24) * tailSpill * lerp(0.32, 1.05, puddle) * (0.40 + 0.60 * rFres);

        float headGate = smoothstep(-1.40, -2.80, hLoc.y) * exp(-max(-hLoc.y - 2.20, 0.0) * 0.11);
        float beamW = 1.65 + max(-hLoc.y - 2.0, 0.0) * 0.22;
        float headPool = exp(-pow(hLoc.x / beamW, 2.0)) * headGate;
        if (wetRoad) headPool *= 0.065 * gravel;
        col += float3(0.32, 0.84, 1.00) * headPool * lerp(0.24, 0.62, puddle);

        float oncLane = smoothstep(-0.8, -2.2, lat) * smoothstep(-9.8, -8.0, lat);
        float oncGlow = exp(-pow(abs(frac((roadZ + 14.5) / 22.0) - 0.5) * 22.0 / 6.5, 2.0));
        if (gTrafficOptions.y < 0.5)
            col += float3(1.00, 0.82, 0.44) * oncLane * oncGlow * lerp(0.14, 0.46, puddle);
        if (gTrafficOptions.x + gTrafficOptions.y > 0.5) {
            float4 traffic = TrafficOnRoad(i.worldPos.xz, V, puddle, rough);
            col = (col + traffic.rgb) * (1.0 - traffic.a);
            carShadow = min(carShadow, 1.0 - traffic.a);
        }

        col += studs;
        if (Daylight()) {
            float offset = abs(frac((abs(lat)-1.2)*0.25)-0.5)*4.0;
            float track = 1.0 - smoothstep(0.045,0.41,abs(offset-0.78));
            float film = smoothstep(0.27,0.68,weather.r);
            float wet = saturate(gSurface.w * (0.13 + 0.86*film + 0.38*smoothstep(0.61,0.82,weather.r)
                         + track*(0.14 + 0.21*weather.g)));
            float3 base = float3(0.089,0.092,0.098) * (0.69 + 0.57*grain - 0.31*wet);
            float3 sky = DaySky(float3(R.x,abs(R.y),R.z));
            float3 reflection = sky;
            if (filteredFloor && wetRoad) {
                float2 screen = i.clipPos.xy * gResAspect.zw;
                float2 slope = float2(grain1,grain2) - 0.5;
                reflection = FilterRoadLight(screen,distCam,rFres,wet,slope,grain);
            }
            float markings = saturate(outerLine + medLine + laneDash);
            float grazing = smoothstep(0.08,0.84,rFres);
            float spec = (0.009 + 0.38*wet*wet) * (0.11 + 0.89*grazing);
            float3 reflectedRoad = lerp(sky,reflection,0.34 + 0.40*wet);
            float shadowVis = EvalWorldShadow(i.worldPos, 0.0);
            col = base + reflectedRoad*spec*(1.0 - 0.89*markings) + 0.41*paintCol;
            col *= DayRoadLight(i.worldPos,lat,roadZ) * lerp(0.046,1.0,carShadow) * lerp(0.45, 1.0, shadowVis);
        }

        float paintOpacity = saturate(outerLine + medLine + laneDash);
        outAlpha = saturate(lerp(0.86, 0.34, puddle) + paintOpacity * 0.18 + (1.0 - carShadow) * 0.38);
        if (Daylight()) {
            outAlpha = 1.0;
        } else if (wetRoad) {
            float spec = (0.115 + 0.28 * rFres + 0.19 * puddle) * gravel;
            outAlpha = 1.0 - min(0.64, spec) * (1.0 - 0.92 * paintOpacity) * carShadow;
            if (filteredFloor) {
                float2 screen = i.clipPos.xy * gResAspect.zw;
                float2 slope = float2(grain1, grain2) - 0.5;
                float3 reflected = FilterRoadLight(screen, distCam, rFres, puddle, slope, grain);
                col += reflected * (1.0 - outAlpha) * 1.45;
                outAlpha = 1.0;
            }
        }
    }
    else {
        float3 R = reflect(-V, N);
        float sand = StreetSample((-lat - 11.8) / 112.0, -roadZ).a;
        float3 strata = lerp(float3(0.004, 0.007, 0.013), float3(0.023, 0.019, 0.032), sand);
        col = strata + EvalSkyColor(R, t) * 0.08;
        outAlpha = 0.88;
        if (Daylight()) {
            col = lerp(float3(0.030,0.064,0.025),float3(0.134,0.19,0.071),sand);
            outAlpha = 1.0;
        }
    }
    if (Daylight()) col = DayAir(col, distCam);
    return float4(col, outAlpha);
}

float4 PS_WorldRoad(VSSceneOut i) : SV_Target
{
    float3 ray = gCamPosTime.xyz - i.worldPos;
    return ShadeFloor(i, normalize(i.normal), normalize(ray), length(ray), gCamPosTime.w, true);
}

float4 PS_WorldScene(VSSceneOut i, bool isFront : SV_IsFrontFace) : SV_Target
{
    // Compute screen-space UV gradients before branches for SampleGrad MaterialBank paths.
    float2 ddxUv = ddx(i.uv);
    float2 ddyUv = ddy(i.uv);

    float t = gCamPosTime.w;
    bool isMirror = (i.extra.x < -0.5);
    float meshType = isMirror ? (-i.extra.x - 100.0) : i.extra.x;
    if (isMirror && i.worldPos.y > 0.03) discard;
    if (abs(meshType - 13.0) < 0.5) {
        float2 uv = i.uv;
        float mist = Fbm(float2(uv.x*3.0 + i.extra.z, uv.y*7.0 - t*3.0));
        float w = saturate(4.0*uv.x*(1.0-uv.x));
        float fade = smoothstep(0.0,0.12,uv.y)*(1.0-smoothstep(0.18,1.0,uv.y));
        return float4(i.accent.rgb, i.accent.a * fade * w * saturate(1.7*mist-0.18));
    }

    float3 N = normalize(i.normal);
    float3 V = normalize(gCamPosTime.xyz - i.worldPos);
    float ndv = saturate(dot(N, V));
    float fresnel = pow(1.0 - ndv, 4.0);
    float distCam = length(gCamPosTime.xyz - i.worldPos);
    float3 col = float3(0.0, 0.0, 0.0);
    float outAlpha = 1.0;

    if (meshType < 0.5) return ShadeFloor(i, N, V, distCam, t, false);
    else if (meshType < 1.5) {
        // =========================================================================
        // 1: STEPPED BAYSHORE CITY SKYLINE
        // =========================================================================
        float seedInt = floor(i.extra.w * 256.0 + 0.5);
        float3 R = reflect(-V, N);
        float3 env = EvalSkyColor(R, t);
        float3 glassBase = float3(0.006, 0.010, 0.020) + env * (0.16 + 0.45 * fresnel);

        bool isRoof    = (i.uv.x > 3.8);
        bool isChamfer = (i.uv.x >= 1.9 && i.uv.x <= 3.8);
        bool isSpire   = (i.uv.y > 0.965);

        if (Daylight() && (isSpire || isRoof || isChamfer)) {
            col = float3(0.10,0.13,0.15) * DayDiffuse(N) + env * 0.056;
        } else if (isSpire) {
            float beacon = smoothstep(0.980, 0.995, i.uv.y);
            col = float3(0.04, 0.06, 0.10) + float3(3.0, 0.16, 0.38) * beacon;
        } else if (isRoof) {
            col = float3(0.008, 0.012, 0.022) + i.accent.rgb * 0.14;
        } else if (isChamfer) {
            float vStrip = smoothstep(0.24, 0.0, abs(frac(i.uv.x) - 0.5)) * smoothstep(0.06, 0.16, i.uv.y);
            float crownBand = smoothstep(0.87, 0.95, i.uv.y);
            col = glassBase + i.accent.rgb * (vStrip * 0.90 + crownBand * 1.15) * i.extra.z;
        } else if (gDriveMaterials.x > 0.5) {
            col = GlassFacade(i, V, N, env, seedInt, ndv, isMirror);
            if (gWorldExtra[2].x > 0.5) {
                float2 bay = i.localPos.xy / float2(2.96, 2.92);
                float2 roomUv = frac(bay);
                roomUv.y = 1.0 - roomUv.y;
                float layer = floor(frac(seedInt * 0.37 + floor(bay.y) * 0.19) * 16.0);
                float3 roomTex = gRoomWindows.SampleLevel(gLinearClamp, float3(roomUv, layer), 0.0).rgb;
                col += roomTex * (saturate(ndv) * gWorldExtra[2].y);
            }
        } else {
            float floorH = 2.65;
            float colW   = 1.75;
            float yAbs   = abs(i.worldPos.y);
            float horCoord = dot(i.worldPos.xz, float2(abs(N.z), abs(N.x)));

            float2 winUv   = float2(horCoord / colW, yAbs / floorH);
            float2 fw      = fwidth(winUv);
            float2 cellIdx = floor(winUv);
            float2 cellF   = frac(winUv);

            float2 aaEdge = clamp(fw * 1.15, float2(0.022, 0.022), float2(0.28, 0.28));
            float winX = smoothstep(0.16 - aaEdge.x, 0.16 + aaEdge.x, cellF.x)
                       * smoothstep(0.84 + aaEdge.x, 0.84 - aaEdge.x, cellF.x);
            float winY = smoothstep(0.22 - aaEdge.y, 0.22 + aaEdge.y, cellF.y)
                       * smoothstep(0.80 + aaEdge.y, 0.80 - aaEdge.y, cellF.y);
            float winMask = winX * winY * smoothstep(2.5, 5.5, yAbs);

            float floorOcc = Hash21(float2(cellIdx.y + seedInt * 13.0, seedInt * 7.0 + 3.0));
            float floorOccInt = floor(floorOcc * 16.0);
            float roomHash = Hash21(float2(cellIdx.x + seedInt * 29.0, cellIdx.y + floorOccInt * 17.0));
            float litRoom  = step(0.71 - 0.14 * step(0.68, floorOcc), roomHash);

            float3 winCol;
            if (roomHash > 0.965)     winCol = i.accent.rgb * 1.18;
            else if (roomHash > 0.87) winCol = float3(0.48, 0.86, 1.00);
            else if (roomHash > 0.78) winCol = float3(1.00, 0.76, 0.38);
            else                      winCol = float3(0.92, 0.85, 0.70);

            float interiorGrad = 0.56 + 0.44 * smoothstep(0.22, 0.78, cellF.y);
            float3 crispWin = winCol * (winMask * litRoom * interiorGrad * 0.88);

            float bandFreq = max(fw.x, fw.y);
            float bandMix  = smoothstep(0.28, 0.85, bandFreq);
            float3 floorBandTint = lerp(float3(0.92, 0.80, 0.56), float3(0.55, 0.84, 1.00), floorOcc);
            float floorBandLit   = (0.16 + 0.20 * step(0.55, floorOcc)) * smoothstep(2.5, 5.5, yAbs);
            float3 filteredBand  = floorBandTint * (floorBandLit * lerp(winY, 0.58, smoothstep(0.35, 0.90, fw.y)) * 0.88);

            float crownRing = smoothstep(0.030, 0.0, abs(i.uv.y - 0.89)) + smoothstep(0.022, 0.0, abs(i.uv.y - 0.73));

            col = glassBase
                + lerp(crispWin, filteredBand, bandMix)
                + i.accent.rgb * (crownRing * 0.95 * i.extra.z);
        }
    }
    else if (meshType < 2.5) {
        // =========================================================================
        // 2: SCULPTED CONCRETE JERSEY BARRIERS, SEAWALL & GUARDRAILS
        // =========================================================================
        float matTag = i.uv.x;
        float vProf  = i.uv.y;
        float3 R = reflect(-V, N);
        float3 env = EvalSkyColor(R, t);

        if (gDriveMaterials.w > 0.5) {
            col = BarrierFinish(i, V, N, t);
        } else if (matTag > 0.75) {
            float3 steel = float3(0.09, 0.12, 0.17);
            col = steel * 0.20 + env * (0.35 + 0.45 * fresnel)
                + EvaluatePointLights(i.worldPos, N, V, steel, 0.88, 0.22) * 0.75;
        } else {
            float seam = 1.0 - smoothstep(0.04, 0.0, abs(frac((i.worldPos.z - gStageParams.w) * 0.22) - 0.5)) * 0.35;
            float wetVar = ValueNoise(i.worldPos.xz * 0.8 + i.worldPos.y * 2.0);
            float3 conc = float3(0.020, 0.024, 0.034) * seam * (0.85 + 0.30 * wetVar);
            col = conc + env * (0.04 + 0.18 * fresnel)
                + EvaluatePointLights(i.worldPos, N, V, conc * 1.4, 0.16, 0.34) * 0.65;

            if (matTag < 0.30) {
                float strip = smoothstep(0.040, 0.0, abs(vProf - 0.32)) + smoothstep(0.040, 0.0, abs(vProf - 0.68));
                float dash  = 0.55 + 0.45 * smoothstep(0.15, 0.35, frac((i.worldPos.z - gStageParams.w) * 0.25));
                col += float3(1.00, 0.72, 0.18) * strip * dash * 1.80;
            } else {
                float strip = smoothstep(0.050, 0.0, abs(vProf - 0.38));
                float3 eCol = (matTag < 0.56) ? float3(0.06, 0.92, 1.00) : float3(1.00, 0.18, 0.62);
                col += eCol * strip * 1.35;
            }
        }
    }
    else if (meshType < 3.5 && i.extra.y >= 5.5) {
        float3 albedo = (i.extra.y < 6.5 ? float3(0.13, 0.078, 0.042)
                                         : float3(0.105, 0.17, 0.048)) * saturate(i.uv.x);
        if (i.extra.y > 7.5) albedo = SampleSprig(i.uv, ddxUv, ddyUv);
        albedo *= i.accent.x * float3(1.0 + i.accent.y, 1.0, 1.0 - i.accent.y);
        float sky = 0.34 + 0.22 * N.y;
        float direct = saturate(dot(N, gSun.xyz)) * gSun.w * EvalWorldShadow(i.worldPos, 0.0);
        col = albedo * (Daylight() ? sky + 1.32 * direct : 0.14);
    }
    else if (meshType < 3.5) {
        // =========================================================================
        // 3: SCULPTED OVERHEAD HIGHWAY ARCHES, EXPRESSWAY GANTRIES & STREETLIGHTS
        // =========================================================================
        float3 R = reflect(-V, N);
        float3 env = EvalSkyColor(R, t);

        if (i.uv.y > 0.86) {
            float3 ledCol = i.accent.rgb;
            if (i.extra.y < 0.5) {
                float shoulder = (abs(i.uv.x - 0.5) - 0.32) / 0.07;
                if (gDriveMaterials.w > 0.5 && i.extra.w < 0.5) {
                    ledCol = PortalTint(i.localPos.y);
                } else if (gDriveMaterials.w > 0.5) {
                    if (i.accent.r > 0.5)
                        ledCol = lerp(float3(1.0,0.83,0.61),float3(0.98,0.21,0.42),exp(-shoulder*shoulder));
                    else
                        ledCol = float3(0.014,0.72,0.92);
                } else {
                    ledCol = lerp(ledCol, float3(1.00, 0.18, 0.64), exp(-shoulder*shoulder)*0.75);
                }
            }
            col = ledCol * i.extra.z * (0.85 + 0.40 * ndv);
            if (Daylight()) {
                float3 stripe = lerp(float3(0.16,0.34,0.33),float3(0.49,0.25,0.29),
                                     smoothstep(2.6,6.6,i.localPos.y));
                col = stripe * DayDiffuse(N) + col*gSurface.y;
            }
        } else if (i.uv.y >= 0.54 && i.uv.y <= 0.76) {
            if (gDriveMaterials.w > 0.5) col = EnamelSign(i.uv);
            else col = EvalExpresswayGantrySign(i.uv);
        } else if (gDriveMaterials.w > 0.5) {
            col = FormedSteel(i, N, V, env, fresnel);
        } else {
            float3 steel = float3(0.022, 0.030, 0.046);
            col = steel * 0.55 + env * (0.18 + 0.50 * fresnel)
                + EvaluatePointLights(i.worldPos, N, V, steel * 1.8, 0.85, 0.24) * 0.75;
            col += i.accent.rgb * fresnel * 0.18;
        }
    }
    else if (meshType < 4.5) {
        // =========================================================================
        // 4: SCULPTED HERO SPORTS COUPE
        // =========================================================================
        float matV = i.uv.y;
        float3 R = reflect(-V, N);
        float3 envRefl = EvalSkyColor(R, t);
        if (gCubePassParams.x < 0.5 && gCubePassParams.y > 0.5) {
            envRefl = min(gEnvCube.Sample(gLinearClamp, float3(R.x, R.y, -R.z)).rgb, float3(2.8, 2.8, 2.8));
        }

        if (Daylight() && matV >= 0.89 && i.localPos.z > 0.0) {
            col = float3(0.005,0.006,0.008);
        } else if (Daylight() && matV >= 0.76) {
            col = lerp(float3(2.2,0.012,0.021),float3(0.39,0.45,0.51),step(0.89,matV));
        } else if (matV >= 0.89) {
            col = float3(0.65, 2.45, 3.40) * (0.90 + 0.35 * ndv);
        } else if (matV >= 0.76) {
            float core = pow(ndv, 1.5);
            col = lerp(float3(4.80, 0.06, 0.24), float3(7.20, 0.32, 0.52), core * 0.50);
        } else if (gDriveMaterials.y > 0.5 && matV >= 0.55) {
            if (matV < 0.58) {
                col = float3(0.0014,0.0016,0.002) * (1.0 + fresnel);
            } else {
                bool caliper = matV >= 0.70;
                bool rotor = matV < 0.63;
                float3 alloy = caliper ? float3(0.43,0.12,0.032) :
                               rotor ? float3(0.21,0.23,0.26) : float3(0.56,0.59,0.63);
                float rough = caliper ? 0.36 : rotor ? 0.42 : 0.23;
                col = alloy * (0.092 + (0.49 + 0.45 * fresnel) * envRefl)
                    + EvaluatePointLights(i.worldPos,N,V,alloy,0.87,rough) * 0.38;
            }
        } else if (matV >= 0.70) {
            float3 calCol = float3(1.25, 0.48, 0.18);
            col = calCol * (1.05 + 0.85 * fresnel) + envRefl * calCol * 0.25;
        } else if (matV >= 0.58) {
            float3 F0 = float3(0.88, 0.92, 0.98);
            float3 F  = F0 + (1.0 - F0) * pow(1.0 - ndv, 5.0);
            col = envRefl * F * 0.90 + EvaluatePointLights(i.worldPos, N, V, F0, 0.96, 0.08) * 0.80;
            col += float3(0.12, 0.88, 1.00) * fresnel * 0.32;
        } else if (matV >= 0.455) {
            float3 carb = float3(0.011, 0.013, 0.020);
            float cFres = 0.03 + 0.97 * pow(1.0 - ndv, 4.8);
            col = carb + envRefl * cFres * 0.22
                + EvaluatePointLights(i.worldPos, N, V, carb * 1.4, 0.20, 0.42) * 0.40;
        } else if (matV >= 0.40) {
            float3 rubber = float3(0.003, 0.0032, 0.0036);
            float light = smoothstep(0.01, 0.32, i.localPos.y);
            col = rubber + light * (0.008 * fresnel
                + EvaluatePointLights(i.worldPos, N, V, rubber, 0.04, 0.58) * 0.28);
        } else {
            if (gDriveMaterials.y > 0.5) {
                col = WetCoupe(i, N, V, ndv, envRefl, isMirror);
            } else {
                float3 basePaint  = float3(0.005, 0.016, 0.055);
                float3 flopShift  = float3(0.018, 0.008, 0.085);
                float3 paintAlbedo = lerp(basePaint, flopShift, pow(1.0 - ndv, 2.2) * 0.70);

                float3 directSpec = float3(0.0, 0.0, 0.0);
                [unroll]
                for (int li = 0; li < 4; ++li) {
                    if (li == 1) continue;
                    float3 Lvec = gLightPos[li].xyz - i.worldPos;
                    float dist2 = max(dot(Lvec, Lvec), 4.0);
                    float3 L = normalize(Lvec);
                    float3 H = normalize(L + V);
                    float ndl = saturate(dot(N, L));
                    float ndh = saturate(dot(N, H));
                    float atten = gLightColor[li].w / (dist2 + 16.0);
                    float3 metSpec  = paintAlbedo * 3.0 * pow(ndh, 36.0) * 1.2;
                    float3 coatSpec = float3(0.95, 0.98, 1.00) * pow(ndh, 240.0) * 4.5;
                    directSpec += (paintAlbedo * ndl + metSpec + coatSpec) * gLightColor[li].rgb * atten;
                }

                float Fcoat = 0.04 + 0.96 * pow(1.0 - ndv, 4.6);
                col = paintAlbedo * 0.45
                    + envRefl * (gStageParams.y < 0.0 ? 0.0 : 0.10 + 0.85 * Fcoat)
                    + directSpec;

                float3 neonRim = lerp(float3(0.05, 0.92, 1.00), float3(1.00, 0.16, 0.58), smoothstep(0.45, 1.85, i.localPos.z));
                col += neonRim * pow(1.0 - ndv, 4.8) * 0.52;
            }
            float rFrontW = length(float2(i.localPos.z + 1.36, i.localPos.y - 0.34));
            float rRearW  = length(float2(i.localPos.z - 1.36, i.localPos.y - 0.35));
            float rArch   = min(rFrontW, rRearW);
            float archAA  = max(fwidth(rArch) * 1.25, 0.004);
            float wellMask = (1.0 - smoothstep(0.385 - archAA, 0.402 + archAA, rArch)) * smoothstep(0.70, 0.82, abs(i.localPos.x));
            col = lerp(col, float3(0.004, 0.005, 0.009), wellMask);
        }
    }
    else if (meshType < 5.5) {
        // =========================================================================
        // 5: 4-LANE DYNAMIC TRAFFIC COUPES + TWIN-PYLON SUSPENSION BRIDGE
        // =========================================================================
        float matV = i.uv.y;
        float3 R = reflect(-V, N);
        float3 env = EvalSkyColor(R, t);

        if (Daylight() && i.extra.y >= 1.5) {
            col = float3(0.10,0.16,0.19) * DayDiffuse(N) + env * (0.04 + 0.11*fresnel);
        } else if (Daylight() && matV >= 0.78) {
            col = lerp(float3(1.40,0.022,0.030),float3(0.50,0.47,0.40),step(0.88,matV));
        } else if (Daylight()) {
            float glazing = smoothstep(0.29,0.55,matV) * smoothstep(0.63,0.85,i.localPos.y);
            float rubber = step(0.40,matV)*(1.0-smoothstep(0.62,0.73,i.localPos.y));
            float3 paint = (0.013 + 0.24*i.accent.rgb)*DayDiffuse(N);
            float3 window = float3(0.010,0.016,0.024);
            float shine = (0.043 + 0.38*fresnel)*smoothstep(-0.2,0.62,R.y);
            col = lerp(paint,window,glazing) + env * shine;
            col = lerp(col,float3(0.004,0.005,0.006),rubber);
        } else if (i.extra.y >= 1.5) {
            if (matV >= 0.88) {
                float postPulse = 0.70 + 0.55 * pow(saturate(sin(i.uv.x * 180.0)), 4.0);
                col = float3(2.85, 2.00, 0.82) * postPulse;
            } else if (matV >= 0.79) {
                col = float3(3.80, 0.16, 0.46);
            } else if (matV >= 0.73) {
                float beads = 0.55 + 0.95 * pow(saturate(sin(i.uv.x * 240.0)), 6.0);
                col = lerp(float3(0.06, 0.95, 1.35), float3(1.80, 1.45, 0.75), beads * 0.45) * (0.75 + 0.55 * beads);
            } else if (matV >= 0.68) {
                col = float3(0.08, 1.15, 1.65);
            } else {
                float3 steel = float3(0.015, 0.025, 0.044);
                col = steel + env * (0.20 + 0.45 * fresnel) + float3(0.05, 0.52, 0.82) * fresnel * 0.55;
            }
        } else {
            if (matV >= 0.88) {
                float boost = 1.35 - 0.60 * step(i.extra.w, 0.5);
                col = float3(5.60, 4.30, 2.55) * boost;
            } else if (matV >= 0.78) {
                col = float3(4.20, 0.08, 0.22);
            } else if (matV >= 0.50) {
                col = float3(0.006, 0.010, 0.020) + env * (0.30 + 0.65 * fresnel);
            } else if (matV >= 0.40) {
                col = float3(0.010, 0.012, 0.016);
            } else {
                float F = 0.05 + 0.95 * pow(1.0 - ndv, 4.5);
                col = i.accent.rgb * 0.35 + env * (0.16 + 0.72 * F)
                    + EvaluatePointLights(i.worldPos, N, V, i.accent.rgb * 1.6, 0.65, 0.22) * 0.70;
            }
        }
    }
    else if (abs(meshType - 11.0) < 0.5) {
        // =========================================================================
        // 11: HERO SPORTS COUPE CURVED GLASS CANOPY (Pass 1e 2-Pass Back/Front)
        // =========================================================================
        float3 gN = isFront ? N : -N;
        float gNdv = saturate(dot(gN, V));
        float gFres = 0.06 + 0.94 * pow(1.0 - gNdv, 3.8);
        float3 R = reflect(-V, gN);
        float3 envRefl = EvalSkyColor(R, t);
        if (gCubePassParams.x < 0.5 && gCubePassParams.y > 0.5) {
            envRefl = gEnvCube.Sample(gLinearClamp, float3(R.x, R.y, -R.z)).rgb;
        }
        if (gDriveMaterials.y > 0.5) {
            float bend = max(length(ddx(R)),length(ddy(R)));
            float low = smoothstep(0.025,0.15,bend);
            float3 broad = EvalSkyColor(R,t);
            float3 filtered = FilteredEnvironment(R,envRefl,0.034);
            envRefl = lerp(filtered,broad * 0.43,0.26+0.74*low)
                    + 0.12 * ReflectedStrips(R,isMirror) * (1.0-low);
            if (Daylight()) {
                float sky = smoothstep(0.02,0.58,R.y);
                envRefl = lerp(filtered * 0.54,CloudLayer(R),sky*0.68);
            }
        }
        if (isMirror) {
            col = float3(0.008, 0.016, 0.032) + envRefl * (0.35 + 0.55 * gFres);
            outAlpha = 1.0;
        } else if (!isFront) {
            col = float3(0.004, 0.008, 0.018);
            outAlpha = 0.72;
        } else {
            col = float3(0.006, 0.014, 0.030) * (1.0 - gFres)
                + envRefl * (0.21 + 0.51 * gFres);
            outAlpha = saturate(0.58 + gFres * 0.38);
        }
    }
    else if (abs(meshType - 12.0) < 0.5) {
        // =========================================================================
        // 12: ADDITIVE VOLUMETRIC STREETLIGHT & HEADLIGHT CONES (Pass 1e Additive)
        // =========================================================================
        float v = i.uv.y;
        float along = smoothstep(0.0, 0.16, v) * pow(saturate(1.0 - v), 1.65);
        float softEdge = pow(saturate(abs(dot(N, V))), 1.85);
        float mist = 0.82 + 0.18 * ValueNoise(float2(i.uv.x * 6.0, v * 4.0 - t * 0.35));
        float intensity = along * softEdge * mist * i.accent.a * max(gVolLightDirPos.w, 0.6);
        if (Daylight()) intensity *= gSurface.y;
        else if (gTrafficOptions.w > 0.5) intensity *= 0.29;
        return float4(i.accent.rgb * intensity, 1.0);
    }
    else if (abs(meshType - 14.0) < 0.5) {
        // =========================================================================
        // 14: WORLD PBR MATERIAL BANK SURFACE (t6..t8, t13, s1, t5/s2, t10..t12)
        // =========================================================================
        uint matCount = (uint)round(max(gWorldExtra[1].x, 0.0));
        uint matIdx = (uint)round(max(i.extra.y, 0.0));
        float3 albedo = i.accent.rgb;
        float rough = 0.55;
        float metal = 0.0;
        float3 surfN = isFront ? N : -N;

        if (matIdx < matCount) {
            float4 info = gMaterialInfo[matIdx];
            float2 tileUv = i.uv * info.xy;
            float2 gx = ddxUv * info.xy;
            float2 gy = ddyUv * info.xy;
            float4 baseTex = gMatBase.SampleGrad(gAnisoWrap, float3(tileUv, (float)matIdx), gx, gy);
            if (info.w > 0.0 && baseTex.a < info.w) {
                discard;
            }
            float2 nXY = gMatNormal.SampleGrad(gAnisoWrap, float3(tileUv, (float)matIdx), gx, gy).rg * 2.0 - 1.0;
            float nZ = sqrt(saturate(1.0 - dot(nXY, nXY)));
            float3 upRef = (abs(surfN.y) < 0.95) ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
            float3 T = normalize(cross(upRef, surfN));
            float3 B = cross(surfN, T);
            surfN = normalize(T * nXY.x + B * (-nXY.y) + surfN * nZ);
            albedo = baseTex.rgb * i.accent.rgb;
            rough = saturate(gMatRough.SampleGrad(gAnisoWrap, float3(tileUv, (float)matIdx), gx, gy).r);
            metal = saturate(info.z);
        }

        float2 screenUv = i.clipPos.xy * gResAspect.zw;
        float ao = (gWorldExtra[1].z > 0.5) ? gDepthAo.SampleLevel(gLinearClamp, screenUv, 0.0).r : 1.0;
        float shadowVis = EvalWorldShadow(i.worldPos, 0.0);
        float3 R = reflect(-V, surfN);
        float3 env = EvalSkyColor(R, t);
        if (gWorldExtra[1].w > 0.5) {
            float4 ssr = gScreenRefl.SampleLevel(gLinearClamp, screenUv, 0.0);
            env = lerp(env, ssr.rgb, saturate(ssr.a));
        }

        float sNdv = saturate(dot(surfN, V));
        float3 F0 = lerp(float3(0.04, 0.04, 0.04), albedo, metal);
        float3 F = F0 + (1.0 - F0) * pow(1.0 - sNdv, 5.0);
        float sunNdl = saturate(dot(surfN, gSun.xyz));
        float3 directSun = Daylight()
            ? (albedo * (1.0 - metal) * (1.42 * gSun.w * sunNdl * shadowVis) +
               F * (pow(saturate(dot(surfN, normalize(gSun.xyz + V))), lerp(128.0, 8.0, rough)) * gSun.w * shadowVis))
            : EvaluatePointLights(i.worldPos, surfN, V, albedo, metal, rough);
        float3 skyAmb = albedo * (1.0 - metal) * (0.37 + 0.22 * surfN.y) * ao;
        col = skyAmb + directSun + env * F * (1.0 - rough * 0.85) * ao;
        outAlpha = 0.0;
    }

    if (Daylight()) {
        col = DayAir(col, distCam);
    } else if (meshType >= 0.5 && meshType < 10.5) {
        float fogDensity = (meshType < 1.5 || (meshType > 4.5 && i.extra.y >= 1.5)) ? 0.0014 : 0.0022;
        float fog = 1.0 - exp(-distCam * fogDensity);
        float3 fogCol = EvalSkyColor(normalize(i.worldPos - gCamPosTime.xyz), t);
        col = lerp(col, fogCol, saturate(fog * (gTrafficOptions.w > 0.5 ? 0.42 : 0.68)));
    }

    if (isMirror) {
        float reflFade = exp(i.worldPos.y * 0.055);
        col *= reflFade * 0.80;
        outAlpha = 0.0;
    } else if (meshType >= 0.5 && meshType < 10.5) {
        bool vehicle = abs(meshType - 4.0) < 0.5 || (abs(meshType - 5.0) < 0.5 && i.extra.y < 1.5);
        if (vehicle) {
            uint rawTag = (uint)round(max(i.extra.z, 1.0));
            uint carIdx = rawTag - 1u;
            outAlpha = MotionAlpha(carIdx, 0u);
        } else {
            outAlpha = 0.0;
        }
    }

    return float4(col, outAlpha);
}

// =========================================================================
// PASS 1E: VELOCITY-STRETCHED RAIN STREAKS
// =========================================================================
struct VSPartOut
{
    float4 clipPos : SV_Position;
    float2 uv      : TEXCOORD0;
    float4 color   : TEXCOORD1;
};

VSPartOut VS_WorldParticles(VSSceneIn v)
{
    VSPartOut o;
    float t = gCamPosTime.w;
    float3 basePos   = v.instPosScale.xyz;
    float  streakLen = v.instPosScale.w;
    float  speed     = v.instRotPhase.x;
    float  halfW     = v.instRotPhase.y;

    float yFall = frac((basePos.y - t * speed) / 14.5) * 14.5 + 0.25;
    float3 center = float3(basePos.x, yFall, basePos.z);

    float dist = length(gCamPosTime.xyz - center);
    float nearFade = smoothstep(4.8, 9.5, dist);

    float3 streakDir = normalize(float3(0.22, -1.0, 0.18));
    float3 viewDir   = normalize(gCamPosTime.xyz - center);
    float3 sideDir   = normalize(cross(viewDir, streakDir));

    float3 wp = center + sideDir * (v.pos.x * halfW) + streakDir * (v.pos.y * streakLen * 0.5);

    o.clipPos = mul(float4(wp, 1.0), gViewProj);
    o.uv      = v.uv * 2.0 - 1.0;
    o.color   = float4(v.instColEmiss.rgb * (v.instColEmiss.a * nearFade), 1.0);
    return o;
}

float4 PS_WorldParticles(VSPartOut i) : SV_Target
{
    float across = exp(-i.uv.x * i.uv.x * 7.5);
    float along  = saturate(1.0 - i.uv.y * i.uv.y);
    float head   = 0.50 + 0.50 * smoothstep(-0.8, 0.7, i.uv.y);
    float mask   = across * along * head;
    if (Daylight() || mask < 0.01) discard;
    return float4(i.color.rgb * mask, 1.0);
}
