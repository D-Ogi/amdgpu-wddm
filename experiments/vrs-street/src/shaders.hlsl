/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Single-source HLSL shaders for Nagi Bench (compiled to DXBC SM 5.0 for D3D11/D3D12
 * and SPIR-V 1.3 via glslc -x hlsl for Vulkan).
 *
 * Optical Showcase Stage:
 *  - Mirror-chrome sphere with real-time analytical ray-traced stage reflections
 *  - Beveled crystal glass cube with 3-channel RGB chromatic refraction + vivid radial floor rainbow caustics
 *  - Smooth ivory/pearl satin sphere demonstrating multi-source indirect/GI bounce lighting
 *  - Standing rose-gold metallic torus with Schlick-Fresnel metallic stage reflections
 *  - Dark glossy tiled mirror floor with planar reflections, glowing concentric neon rings & PCF soft shadows
 *  - Dramatic upper-right volumetric god-rays, giant glowing golden arch, tilted cyan/magenta oval,
 *    dense tapered neon-grid spire cones, and floating faceted diamond shards.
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
    float4 gCamPosTime;       // xyz = camera world pos, w = time
    float4 gResAspect;        // x = w, y = h, z = 1/w, w = 1/h
    float4 gCorePosPower;     // xyz = golden arch center, w = pulse
    float4 gLightPos[4];      // xyz = stage light pos, w = radius
    float4 gLightColor[4];    // rgb = HDR color, w = intensity
    float4 gBloomParams;      // x = threshold, y = intensity, z = blurScale, w = chromatic
    float4 gDancerPos[3];     // xyz = live dancer pelvis world pos, w = scale (0 = inactive)
    float4 gStageParams;      // x = preset (0..3), y = studioActive, z = volIntensity, w = dancerCount
    float4 gHeroChromeSphere; // xyz = chrome sphere center, w = radius
    float4 gHeroSatinSphere;  // xyz = satin sphere center, w = radius
    float4 gHeroGlassCube;    // xyz = glass cube center, w = halfSize
    float4 gHeroGlassRot;     // x = cos(yaw), y = sin(yaw), z = yaw, w = bevelRatio
    float4 gHeroRoseTorus;    // xyz = rose-gold torus center, w = majorR
    float4 gHeroTorusParams;  // x = cos(yaw), y = sin(yaw), z = minorR, w = yaw
    float4 gVolLightDirPos;   // xyz = upper-right volumetric light origin, w = beamStrength
    float4 gStageCenter;      // xyz = stage floor ring center, w = ringPulse
    float4 gHeroWaterSphere;  // xyz = floating glass water sphere center, w = radius
    float4 gCubePassParams;   // x = isCubemapPass (0/1), y = cubemapActive (0/1), z = faceIdx, w = 0
    row_major float4x4 gPrevViewProj; // previous frame viewProj for camera/radial motion blur
    float4 gPostParams0;      // x = focusDist, y = dofAperture, z = motionBlurStrength, w = anamorphicStrength
    float4 gPostParams1;      // x = ssssWidth, y = nearZ, z = farZ, w = presetQuality (0..3)
};

VK_BIND(1, 0) cbuffer HudCB : register(b1)
{
    float4 gHudRect;
    float4 gHudFlags;
    float4 gAccentColor;
    uint4  gChars[8];
    float4 gSpark[16];
};

VK_BIND(5, 0) cbuffer BoneCB : register(b2)
{
    float4 gBoneCols[576]; // 192 joints x 3 columns
    float4 gNagiTransform; // xyz = world pos, w = uniform scale
    float4 gNagiParams;    // x = yaw rad, y = mirrorY (+1 normal, -1 floor reflection), z = rimBoost, w = tintMix
};

VK_BIND(2, 0) Texture2D<float4>   gTex0 : register(t0);
VK_BIND(3, 0) Texture2D<float4>   gTex1 : register(t1);
VK_BIND(4, 0) SamplerState        gLinearClamp : register(s0);
VK_BIND(6, 0) TextureCube<float4> gEnvCube : register(t2);
VK_BIND(7, 0) Texture2D<float4>   gTex2 : register(t3);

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

// Smooth vivid physical rainbow spectrum (u in [0, 1]: violet -> blue -> cyan -> green -> yellow -> orange -> red)
float3 SpectralColor(float u)
{
    float x = saturate(u) * 6.0;
    float r = saturate(abs(x - 3.0) - 1.0);
    float g = saturate(2.0 - abs(x - 2.0));
    float b = saturate(2.0 - abs(x - 4.0));
    // Reorder so 0 = violet/blue, 0.5 = green/cyan, 1.0 = orange/red
    float3 c = float3(
        saturate(1.6 * exp(-pow((u - 0.88) * 3.8, 2.0)) + 0.55 * exp(-pow((u - 0.08) * 5.0, 2.0))),
        saturate(1.3 * exp(-pow((u - 0.52) * 3.5, 2.0)) + 0.45 * exp(-pow((u - 0.72) * 4.5, 2.0))),
        saturate(1.5 * exp(-pow((u - 0.22) * 3.8, 2.0)) + 0.65 * exp(-pow((u - 0.05) * 4.5, 2.0)))
    );
    return lerp(float3(b, g, r), c, 0.65);
}

float3 EvalSkyColor(float3 rd, float t)
{
    rd = normalize(rd);
    float horizon = saturate(1.0 - abs(rd.y));
    float upMask  = saturate(rd.y);

    // Deep pitch-obsidian night amphitheater sky so neon spires, crystals & golden god-rays pop dramatically
    float3 zenith = float3(0.001, 0.002, 0.007);
    float3 midSky = float3(0.003, 0.007, 0.020);
    float3 horCol = float3(0.012, 0.018, 0.044);
    float3 col = lerp(zenith, midSky, pow(horizon, 2.0));
    col = lerp(col, horCol, pow(horizon, 5.5));

    if (rd.y > -0.08) {
        float2 skyUv = rd.xz / (max(rd.y, 0.08) + 0.38);
        float n1 = Fbm(skyUv * 1.1 + float2(t * 0.03, -t * 0.02));
        float n2 = Fbm(skyUv * 2.1 - float2(t * 0.025, t * 0.04) + n1 * 1.2);
        float ribbon = smoothstep(0.58, 0.90, n2) * smoothstep(-0.02, 0.28, rd.y) * (1.0 - 0.60 * upMask);
        float3 aurCol = lerp(float3(0.04, 0.78, 0.92), float3(0.88, 0.16, 0.60), smoothstep(0.35, 0.75, n1));
        col += aurCol * ribbon * 0.12;

        // Crisp sparkling distant bokeh stars in the upper amphitheater sky
        float2 starCell = floor(skyUv * 115.0);
        float st = Hash21(starCell);
        if (st > 0.988) {
            float tw = 0.55 + 0.45 * sin(t * 3.2 + st * 420.0);
            float3 sCol = (st > 0.996) ? float3(1.0, 0.85, 0.45) :
                          ((st > 0.992) ? float3(1.0, 0.35, 0.75) : float3(0.35, 0.92, 1.0));
            col += sCol * tw * smoothstep(0.04, 0.32, rd.y) * 1.15;
        }
    }

    // Upper-right dramatic volumetric light source & crisp diagonal god-rays behind the Golden Arch
    float3 volDir = normalize(gVolLightDirPos.xyz - gCamPosTime.xyz);
    float sunDot  = saturate(dot(rd, volDir));
    float3 sideAxis = normalize(cross(float3(0.0, 1.0, 0.0), volDir));
    float3 upAxis   = cross(volDir, sideAxis);
    float2 relAng   = float2(dot(rd, sideAxis), dot(rd, upAxis));
    float rayAng    = atan2(relAng.y, relAng.x);

    // Crisp sharply-defined volumetric god-ray fan concentrated in upper-right
    float fan1 = pow(saturate(0.5 + 0.5 * sin(rayAng * 15.0 + 0.4)), 4.0);
    float fan2 = pow(saturate(0.5 + 0.5 * sin(rayAng * 29.0 - 1.1 + t * 0.16)), 5.0);
    float fan3 = pow(saturate(0.5 + 0.5 * cos(rayAng * 9.0 + 0.8)), 3.0);
    float godRays = (0.20 + 0.80 * (fan1 * 0.58 + fan2 * 0.32 + fan3 * 0.30));

    float volScale = max(gVolLightDirPos.w, 0.5);
    col += float3(0.96, 0.82, 0.54) * pow(sunDot, 10.0) * (0.34 * godRays) * volScale;
    col += float3(0.36, 0.82, 1.00) * pow(sunDot, 14.0) * (0.30 * fan1)    * volScale;
    col += float3(1.00, 0.90, 0.66) * pow(sunDot, 36.0) * (0.80 * godRays) * volScale;
    col += float3(1.00, 0.96, 0.86) * pow(sunDot, 160.0) * 1.65            * volScale;

    return col;
}

float3 EvaluatePointLights(float3 wp, float3 N, float3 V, float3 albedo, float metallic, float rough)
{
    float3 sum = float3(0.0, 0.0, 0.0);
    float3 F0 = lerp(float3(0.04, 0.04, 0.04), albedo, metallic);
    float specPow = lerp(16.0, 220.0, 1.0 - rough);

    [unroll]
    for (int i = 0; i < 4; ++i) {
        float3 Lvec = gLightPos[i].xyz - wp;
        float dist2 = max(dot(Lvec, Lvec), 2.0);
        float3 L = normalize(Lvec);
        float3 H = normalize(L + V);
        float ndl = saturate(dot(N, L));
        float ndh = saturate(dot(N, H));
        float atten = gLightColor[i].w / (dist2 + 8.0);
        float3 spec = F0 * pow(ndh, specPow) * (specPow * 0.025 + 0.42);
        sum += (albedo * (1.0 - metallic * 0.8) * ndl + spec) * gLightColor[i].rgb * atten;
    }
    return sum;
}

// ---- Vivid Rainbow Caustic Light Rays on the Floor around the Beveled Glass Cube ----
float3 EvalFloorCaustics(float2 pXZ, float t)
{
    float2 d = pXZ - gHeroGlassCube.xz;
    float r2 = dot(d, d);
    if (r2 > 34.0) return float3(0.0, 0.0, 0.0);

    // Rotate into glass cube's local 2D frame
    float c = gHeroGlassRot.x;
    float s = gHeroGlassRot.y;
    float2 q = float2(d.x * c - d.y * s, d.x * s + d.y * c);
    float hs = gHeroGlassCube.w;

    float2 boxDistVec = max(abs(q) - float2(hs, hs), 0.0);
    float dBox = length(boxDistVec);
    float rad  = max(length(q), 0.001);
    float ang  = atan2(q.y, q.x);

    // Direction away from upper-right volumetric light (strongest forward-left caustic burst!)
    float2 light2D = normalize(gHeroGlassCube.xz - gVolLightDirPos.xz);
    float fwdAlign = saturate(dot(d / max(length(d), 0.001), light2D) * 0.5 + 0.5);
    float dirBoost = 0.55 + 0.95 * pow(fwdAlign, 1.4);

    float3 causticSum = float3(0.0, 0.0, 0.0);
    // 7-wavelength chromatic spectral dispersion creating razor-crisp prismatic rainbow sunburst rays!
    [unroll]
    for (int k = 0; k < 7; ++k) {
        float u = (float)k / 6.0; // 0 = violet/blue .. 1 = orange/red
        float dispAng = ang + (u - 0.5) * 0.34;
        float dispRad = dBox * (1.0 + (u - 0.5) * 0.18);

        // Crisp optical prism starburst beams fanning out radially from all 4 faces & 4 beveled corners!
        float b1 = pow(saturate(0.5 + 0.5 * cos(dispAng * 4.0 + 0.7854)), 8.0);
        float b2 = pow(saturate(0.5 + 0.5 * cos(dispAng * 8.0 + 0.35 + 0.08 * sin(t * 0.7))), 14.0);
        float b3 = pow(saturate(0.5 + 0.5 * sin(dispAng * 14.0 - 0.5)), 20.0);
        float rays = (b1 * 1.15 + b2 * 1.05 + b3 * 0.75) * dirBoost;

        float outerEnv = exp(-dispRad * 0.82) * smoothstep(0.0, 0.10, dBox + 0.04);
        float hotEdge  = exp(-dispRad * 3.0)  * (0.40 + 0.60 * b1);

        float ripple = 0.86 + 0.14 * sin(rad * 4.6 - u * 3.2 - t * 1.2);
        causticSum += SpectralColor(u) * (rays * outerEnv + hotEdge * 0.85) * ripple;
    }

    // Subtle luminous base rim right underneath the glass cube (keep caustics vividly saturated, never white-clipped!)
    float innerMask = smoothstep(0.12, 0.0, dBox);
    float3 innerGlow = float3(0.18, 0.72, 0.98) * innerMask * 0.25;

    return min(causticSum * 0.68, float3(2.2, 2.2, 2.2)) + innerGlow;
}

// ---- Animated Cyan Water Caustic Web (Projected from Floating Water Sphere onto Satin Sphere & Floor!) ----
float WaterCausticWeb(float2 p, float t)
{
    // Domain-warped cellular interference produces crisp organic glowing aquatic caustic filaments
    float2 w1 = p * 2.5 + float2(t * 0.65, -t * 0.45);
    float2 w2 = p * 3.1 + float2(-t * 0.52, t * 0.72);
    float2 warp = float2(sin(w1.y + cos(w2.x)), cos(w2.y - sin(w1.x))) * 0.65;
    float2 q = p * 3.2 + warp;

    float c1 = abs(sin(q.x + t * 0.85) + cos(q.y - t * 0.70));
    float2 qRot = float2(q.x * 0.78 - q.y * 0.62, q.x * 0.62 + q.y * 0.78) * 1.18;
    float c2 = abs(sin(qRot.x - t * 0.92 + 1.4) + cos(qRot.y + t * 0.62));
    float2 qRot2 = float2(q.x * 0.50 + q.y * 0.86, -q.x * 0.86 + q.y * 0.50) * 1.42;
    float c3 = abs(sin(qRot2.x + t * 0.55) + cos(qRot2.y - t * 0.80));

    float net1 = pow(saturate(1.0 - c1 * 0.62), 5.0);
    float net2 = pow(saturate(1.0 - c2 * 0.62), 5.5);
    float net3 = pow(saturate(1.0 - c3 * 0.65), 6.0);
    return saturate((net1 + net2 * 0.85 + net3 * 0.55) * 0.95);
}

float3 EvalWaterCausticsOnFloor(float2 pXZ, float t)
{
    // Projected slightly down-front-right from the floating water sphere onto the floor between satin sphere & center ring
    float2 projCenter = gHeroWaterSphere.xz + float2(0.45, 0.85);
    float2 d = pXZ - projCenter;
    float r2 = dot(d, d);
    if (r2 > 14.0) return float3(0.0, 0.0, 0.0);

    float env = exp(-r2 * 0.42);
    float web = WaterCausticWeb(d * 1.15, t);
    float softPool = exp(-r2 * 0.55) * 0.22;
    float3 aqua = lerp(float3(0.06, 0.88, 1.00), float3(0.72, 1.00, 1.00), web * 0.65);
    return aqua * (web * env * 1.65 + softPool);
}

// Animated wave height inside unit floating water sphere (used by VS_Scene for liquid bowl + cresting wave + bubbles)
float EvalWaterWaveY(float2 xz, float t)
{
    // Smooth graceful dip on the left sweeping up into a dramatic curling cresting ocean wave on the right!
    float baseTilt = -0.09 + xz.x * 0.22 + 0.045 * sin(t * 1.65);
    float ripples = sin(xz.x * 5.2 - t * 2.6) * 0.055
                  + cos(xz.y * 4.6 + t * 2.1) * 0.032
                  + sin((xz.x - xz.y) * 7.8 - t * 3.4) * 0.020;
    float crest = smoothstep(0.14, 0.72, xz.x) * exp(-xz.y * xz.y * 2.2);
    float crestPulse = 0.42 + 0.065 * sin(t * 2.35 + xz.y * 1.8);
    return clamp(baseTilt + ripples + crest * crestPulse, -0.58, 0.62);
}

// ---- Analytical Soft PCF Shadows on the Stage Floor ----
float RaySphereShadowHit(float3 ro, float3 rd, float3 sc, float sr)
{
    float3 oc = ro - sc;
    float b = dot(oc, rd);
    if (b > 0.0) return 0.0;
    float c = dot(oc, oc) - sr * sr;
    float h = b * b - c;
    return (h > 0.0) ? 1.0 : 0.0;
}

float RayCapsuleShadowHit(float3 ro, float3 rd, float3 pXZ_y0, float hTop, float rad)
{
    // Intersect ray with vertical cylinder [0, hTop] around dancer center
    float2 oc = ro.xz - pXZ_y0.xz;
    float a = dot(rd.xz, rd.xz);
    if (a < 1e-5) return 0.0;
    float b = dot(oc, rd.xz);
    float c = dot(oc, oc) - rad * rad;
    float disc = b * b - a * c;
    if (disc < 0.0) return 0.0;
    float tHit = (-b - sqrt(disc)) / a;
    if (tHit < 0.0) return 0.0;
    float yHit = ro.y + rd.y * tHit;
    return (yHit >= 0.02 && yHit <= hTop) ? 1.0 : 0.0;
}

float RayTorusShadowHit(float3 ro, float3 rd)
{
    // Intersect ray with standing rose-gold torus plane & ring thickness
    float3 tc = gHeroRoseTorus.xyz;
    float majorR = gHeroRoseTorus.w;
    float minorR = gHeroTorusParams.z;
    // Torus lies in its local XY plane rotated by yaw around Y -> plane normal is local Z = (sin(yaw), 0, cos(yaw))
    float3 pn = float3(gHeroTorusParams.y, 0.0, gHeroTorusParams.x);
    float denom = dot(rd, pn);
    if (abs(denom) < 1e-4) return 0.0;
    float tHit = dot(tc - ro, pn) / denom;
    if (tHit <= 0.0) return 0.0;
    float3 hit = ro + rd * tHit;
    float dRing = abs(length(hit - tc) - majorR);
    return smoothstep(minorR * 1.45, minorR * 0.55, dRing);
}

float EvalFloorSoftShadows(float2 pXZ)
{
    float3 wp = float3(pXZ.x, 0.02, pXZ.y);
    float3 toL = gVolLightDirPos.xyz - wp;
    float3 Ldir = normalize(toL);
    float3 tang = normalize(cross(float3(0.0, 1.0, 0.0), Ldir));
    float3 bitg = cross(Ldir, tang);

    // Preset-scaled soft PCF area shadow taps (Low=4, Med=8, High=12, Ultra=16)
    int tapCount = (gStageParams.x < 0.5) ? 4 : ((gStageParams.x < 1.5) ? 8 : ((gStageParams.x < 2.5) ? 12 : 16));
    float coneRadius = 0.095; // soft studio area-light penumbra width

    float occ = 0.0;
    for (int k = 0; k < 16; ++k) {
        if (k >= tapCount) break;
        float fk = (float)k;
        float r  = sqrt((fk + 0.5) / (float)tapCount);
        float a  = fk * 2.3999632; // golden angle Vogel disk!
        float3 rd = normalize(Ldir + (tang * cos(a) + bitg * sin(a)) * (r * coneRadius));

        float h = 0.0;
        h = max(h, RaySphereShadowHit(wp, rd, gHeroChromeSphere.xyz, gHeroChromeSphere.w));
        h = max(h, RaySphereShadowHit(wp, rd, gHeroSatinSphere.xyz,  gHeroSatinSphere.w));
        h = max(h, RayTorusShadowHit(wp, rd));
        // Glass cube casts a soft partial refractive shadow
        h = max(h, RaySphereShadowHit(wp, rd, gHeroGlassCube.xyz, gHeroGlassCube.w * 1.05) * 0.38);

        // Dynamic Nagi Studio dancers cast soft shadows onto the stage!
        [unroll]
        for (int d = 0; d < 3; ++d) {
            if (gDancerPos[d].w > 0.01) {
                h = max(h, RayCapsuleShadowHit(wp, rd, gDancerPos[d].xyz, 4.35 * gDancerPos[d].w, 0.52 * gDancerPos[d].w) * 0.85);
            }
        }
        occ += h;
    }
    occ /= (float)tapCount;

    // Grounded soft contact ambient occlusion directly beneath every hero prop & dancer!
    float dChrome = length(pXZ - gHeroChromeSphere.xz);
    float aoChrome = smoothstep(gHeroChromeSphere.w * 0.25, gHeroChromeSphere.w * 1.45, dChrome);

    float dSatin = length(pXZ - gHeroSatinSphere.xz);
    float aoSatin = smoothstep(gHeroSatinSphere.w * 0.20, gHeroSatinSphere.w * 1.50, dSatin);

    float dTorus = length(pXZ - gHeroRoseTorus.xz);
    float aoTorus = smoothstep(0.18, 1.35, dTorus);

    float aoDancer = 1.0;
    [unroll]
    for (int d = 0; d < 3; ++d) {
        if (gDancerPos[d].w > 0.01) {
            float dd = length(pXZ - gDancerPos[d].xz);
            aoDancer = min(aoDancer, lerp(0.45, 1.0, smoothstep(0.15, 1.35 * gDancerPos[d].w, dd)));
        }
    }

    float contactAO = min(min(lerp(0.22, 1.0, aoChrome), lerp(0.26, 1.0, aoSatin)),
                          min(lerp(0.32, 1.0, aoTorus), aoDancer));
    return saturate((1.0 - occ * 0.62) * contactAO);
}

// ---- Shared Glossy Tiled Mirror Floor Evaluator (used by real floor AND ray-traced reflections/refractions!) ----
float3 EvalFloorSurface(float2 pXZ, float dist, float t, bool includeShadows, out float ringGlowMask)
{
    float2 rel = pXZ - gStageCenter.xz;
    float r = length(rel);
    float aa = max(0.016, dist * 0.0022);

    // Glossy obsidian square tile panels with crisp specular seams (matching reference floor tiles!)
    float tileSize = 2.65;
    float2 tileUv = (pXZ - gStageCenter.xz) / tileSize;
    float2 tileF  = abs(frac(tileUv - 0.5) - 0.5) * tileSize;
    float seamDist = min(tileF.x, tileF.y);
    float seamLine = 1.0 - smoothstep(0.0, aa * 1.8 + 0.018, seamDist);
    float tileBevel = smoothstep(0.09, 0.015, seamDist) * (1.0 - seamLine);

    // Subtle per-tile obsidian sheen variation
    float2 tileId = floor(tileUv);
    float tileVar = 0.85 + 0.30 * Hash21(tileId);
    float3 baseDark = float3(0.006, 0.009, 0.019) * tileVar;

    // Warm golden volumetric pool spilling diagonally onto the floor from upper-right
    float2 poolCenter = gStageCenter.xz + float2(2.8, -1.6);
    float poolMask = exp(-dot(pXZ - poolCenter, pXZ - poolCenter) * 0.016);
    float3 col = baseDark + float3(0.065, 0.052, 0.036) * poolMask * max(gVolLightDirPos.w, 0.5);

    // Subtle glossy tile seam glint
    col += float3(0.09, 0.14, 0.22) * tileBevel * 0.35 * exp(-r * 0.045);
    col *= (1.0 - seamLine * 0.65);

    // Apply real-time soft shadows BEFORE self-emissive neon rings & rainbow caustics!
    float shadow = includeShadows ? EvalFloorSoftShadows(pXZ) : 1.0;
    col *= shadow;

    // Concentric glowing neon stage rings (Inner Cyan around hero dancer + Mid/Outer Hot Magenta + Outer Cyan)
    float pulse = gStageCenter.w;
    float ringInnerCyan = smoothstep(0.075 + aa, 0.0, abs(r - 2.65));
    float ringInnerHalo = exp(-abs(r - 2.65) * 3.8) * 0.32;

    float ringMidPink   = smoothstep(0.095 + aa, 0.0, abs(r - 5.35));
    float ringMidHalo   = exp(-abs(r - 5.35) * 3.0) * 0.36;

    float ringOuterPink = smoothstep(0.115 + aa, 0.0, abs(r - 8.85));
    float ringOuterHalo = exp(-abs(r - 8.85) * 2.4) * 0.22;

    float ringFarCyan   = smoothstep(0.14 + aa, 0.0, abs(r - 13.80));
    float ringFarHalo   = exp(-abs(r - 13.80) * 2.0) * 0.16;

    float3 cyanNeon = float3(0.06, 0.94, 1.00);
    float3 pinkNeon = float3(1.00, 0.16, 0.64);
    float3 goldNeon = float3(1.00, 0.80, 0.32);

    float3 rings = cyanNeon * (ringInnerCyan * 2.8 + ringInnerHalo + ringFarCyan * 1.4 + ringFarHalo)
                 + pinkNeon * (ringMidPink * 2.6 + ringMidHalo + ringOuterPink * 1.8 + ringOuterHalo);
    // Subtle golden reflection shimmer beneath the Giant Golden Arch
    float archFloorDist = abs(length(pXZ - gCorePosPower.xz) - 7.65);
    rings += goldNeon * exp(-archFloorDist * 0.65) * 0.22;

    // Vivid rainbow caustics around the Glass Cube + Animated Cyan Water Caustics under the Floating Water Sphere!
    float3 caustics = EvalFloorCaustics(pXZ, t) + EvalWaterCausticsOnFloor(pXZ, t);

    // Subtle shadow tinting on neon glow only slightly (neon rings are self-luminous!)
    col += rings * pulse * lerp(0.75, 1.0, shadow) + caustics;

    ringGlowMask = saturate(ringInnerCyan + ringMidPink + ringOuterPink + ringFarCyan + length(caustics) * 0.65);
    return col;
}

// Lightweight floor evaluator for ray-traced reflections & refractions (fast, crisp, zero bloat)
float3 EvalFloorFast(float2 pXZ, float dist, float t)
{
    float2 rel = pXZ - gStageCenter.xz;
    float r = length(rel);
    float aa = max(0.024, dist * 0.003);

    float2 tileF = abs(frac(rel / 2.65 - 0.5) - 0.5) * 2.65;
    float seam = 1.0 - smoothstep(0.0, aa * 1.6 + 0.025, min(tileF.x, tileF.y));
    float3 col = float3(0.007, 0.011, 0.022) * (1.0 - seam * 0.6);

    float ringInnerCyan = smoothstep(0.085 + aa, 0.0, abs(r - 2.65)) + exp(-abs(r - 2.65) * 3.5) * 0.28;
    float ringMidPink   = smoothstep(0.105 + aa, 0.0, abs(r - 5.35)) + exp(-abs(r - 5.35) * 2.8) * 0.34;
    float ringOuterPink = smoothstep(0.125 + aa, 0.0, abs(r - 8.85)) + exp(-abs(r - 8.85) * 2.2) * 0.20;
    float ringFarCyan   = smoothstep(0.15  + aa, 0.0, abs(r - 13.80)) * 0.85;

    col += float3(0.06, 0.94, 1.00) * (ringInnerCyan * 2.6 + ringFarCyan * 1.4);
    col += float3(1.00, 0.16, 0.64) * (ringMidPink * 2.5 + ringOuterPink * 1.7);

    // Compact radial rainbow caustic sheen around glass cube + cyan water caustics
    float2 dc = pXZ - gHeroGlassCube.xz;
    float d2 = dot(dc, dc);
    if (d2 < 20.0) {
        float ang = atan2(dc.y, dc.x);
        float fan = pow(saturate(0.5 + 0.5 * cos(ang * 6.0 + 0.4 + t * 0.2)), 4.0);
        col += SpectralColor(frac(ang * 0.6366 + 0.5)) * fan * exp(-sqrt(d2) * 0.55) * 1.45;
    }
    col += EvalWaterCausticsOnFloor(pXZ, t) * 0.75;
    return col;
}

// Fast chromatic ray sample (floor neon rings + golden arch + sky) for RGB glass dispersion split
float3 EvalChromaticRay(float3 ro, float3 rd, float t)
{
    rd = normalize(rd);
    float3 col = float3(0.0, 0.0, 0.0);
    bool hitFloor = false;
    if (rd.y < -0.002) {
        float tF = -ro.y / rd.y;
        if (tF > 0.05 && tF < 120.0) {
            col = EvalFloorFast((ro + rd * tF).xz, tF, t);
            hitFloor = true;
        }
    }
    if (!hitFloor) {
        col = EvalSkyColor(rd, t);
        float3 archN = float3(-0.257, 0.0, 0.966);
        float denom = dot(rd, archN);
        if (abs(denom) > 1e-4) {
            float tA = dot(gCorePosPower.xyz - ro, archN) / denom;
            if (tA > 0.2 && tA < 80.0) {
                float3 hA = ro + rd * tA;
                float dRing = abs(length(hA - gCorePosPower.xyz) - 7.65);
                if (hA.y > 0.0 && dRing < 0.30) {
                    col = float3(1.0, 0.82, 0.38) * 3.6;
                }
            }
        }
    }
    return col;
}

// ---- Real-Time Analytical Stage Reflection Ray-Tracer (Chrome Sphere, Rose-Gold Torus, Glass Cube!) ----
// excludeId: 1 = Chrome Sphere, 2 = Satin Sphere, 3 = Rose-Gold Torus, 4 = Glass Cube
float3 EvalStageReflection(float3 ro, float3 rd, float t, int excludeId)
{
    rd = normalize(rd);
    float bestT = 1e6;
    float3 bestCol = EvalSkyColor(rd, t);

    // Extra dazzling golden starburst specular disc for the upper-right volumetric light source
    float3 volDir = normalize(gVolLightDirPos.xyz - ro);
    float vDot = saturate(dot(rd, volDir));
    bestCol += float3(1.0, 0.94, 0.78) * pow(vDot, 90.0) * 3.8;
    bestCol += float3(1.0, 0.82, 0.48) * pow(vDot, 16.0) * 0.85;

    // 1. Curved Amphitheater Ring of Tapered Neon-Grid Spire Cones (R = 20m & R = 28m around stage center)
    {
        float2 relO = ro.xz - gStageCenter.xz;
        float a = dot(rd.xz, rd.xz);
        if (a > 1e-5) {
            [unroll]
            for (int layer = 0; layer < 2; ++layer) {
                float R = (layer == 0) ? 20.5 : 28.5;
                float b = dot(relO, rd.xz);
                float c = dot(relO, relO) - R * R;
                float disc = b * b - a * c;
                if (disc > 0.0) {
                    float tCyl = (-b + sqrt(disc)) / a;
                    if (tCyl > 0.2 && tCyl < bestT) {
                        float3 hit = ro + rd * tCyl;
                        if (hit.y > 0.0) {
                            float ang = atan2(hit.z - gStageCenter.z, hit.x - gStageCenter.x);
                            float spireFreq = (layer == 0) ? 38.0 : 48.0;
                            float idx = floor((ang + 3.14159265) / 6.2831853 * spireFreq);
                            float cellU = frac((ang + 3.14159265) / 6.2831853 * spireFreq) - 0.5;
                            float hSeed = Hash21(float2(idx, (float)layer * 7.3 + 1.1));
                            float spireH = 12.5 + hSeed * 15.5;
                            float halfW = 0.40 * saturate(1.0 - hit.y / spireH);
                            if (abs(cellU) < halfW && hit.y < spireH) {
                                float normY = hit.y / spireH;
                                // Smooth anti-aliased horizontal/vertical bands for crisp, zero-shimmer sphere reflection
                                float bandH = smoothstep(0.76, 0.96, abs(sin(normY * 32.0)));
                                float bandV = smoothstep(0.78, 0.96, abs(sin((cellU / max(halfW, 0.06)) * 6.28)));
                                float3 sCol = (fmod(idx, 5.0) > 3.8) ? float3(1.0, 0.76, 0.26) :
                                              ((fmod(idx, 2.0) < 0.5) ? float3(0.05, 0.94, 1.0) : float3(1.0, 0.16, 0.62));
                                float3 spireShade = float3(0.006, 0.010, 0.022) + sCol * (bandH * 0.95 + bandV * 0.65 + 0.08);
                                bestT = tCyl;
                                bestCol = spireShade;
                            }
                        }
                    }
                }
            }
        }
    }

    // 2. Giant Glowing Golden Arch Ring (plane at gCorePosPower, yaw = -0.24, R = 7.95)
    {
        float3 archN = float3(-0.238, 0.0, 0.971);
        float denom = dot(rd, archN);
        if (abs(denom) > 1e-4) {
            float tA = dot(gCorePosPower.xyz - ro, archN) / denom;
            if (tA > 0.2 && tA < bestT) {
                float3 hA = ro + rd * tA;
                if (hA.y > 0.0) {
                    float dRing = abs(length(hA - gCorePosPower.xyz) - 7.95);
                    if (dRing < 0.45) {
                        float core = smoothstep(0.45, 0.08, dRing);
                        bestT = tA;
                        bestCol = float3(1.0, 0.76, 0.30) * (3.6 * core + 0.9);
                    }
                }
            }
        }
    }

    // 3. Glossy Tiled Mirror Stage Floor (y = 0)
    if (rd.y < -0.001) {
        float tF = -ro.y / rd.y;
        if (tF > 0.05 && tF < bestT) {
            float3 hF = ro + rd * tF;
            float3 fCol = EvalFloorFast(hF.xz, tF, t);
            float3 fReflSky = EvalSkyColor(float3(rd.x, -rd.y, rd.z), t) * 0.22;
            bestT = tF;
            bestCol = fCol + fReflSky;
        }
    }

    // 4. Hero Ivory Satin Sphere (excludeId != 2)
    if (excludeId != 2) {
        float3 oc = ro - gHeroSatinSphere.xyz;
        float b = dot(oc, rd);
        float c = dot(oc, oc) - gHeroSatinSphere.w * gHeroSatinSphere.w;
        float h = b * b - c;
        if (h > 0.0) {
            float tS = -b - sqrt(h);
            if (tS > 0.05 && tS < bestT) {
                float3 hp = ro + rd * tS;
                float3 hn = normalize(hp - gHeroSatinSphere.xyz);
                float3 kL = normalize(gVolLightDirPos.xyz - hp);
                float ndl = saturate(dot(hn, kL) * 0.65 + 0.35);
                float pinkGI = saturate(dot(hn, normalize(float3(-0.7, -0.5, 0.4)))) * 0.45;
                float cyanGI = saturate(dot(hn, normalize(float3( 0.8, -0.3, 0.3)))) * 0.35;
                bestT = tS;
                bestCol = float3(0.86, 0.83, 0.80) * (0.18 + 0.92 * ndl)
                        + float3(1.0, 0.22, 0.66) * pinkGI + float3(0.08, 0.90, 1.0) * cyanGI;
            }
        }
    }

    // 5. Hero Mirror-Chrome Sphere (excludeId != 1)
    if (excludeId != 1) {
        float3 oc = ro - gHeroChromeSphere.xyz;
        float b = dot(oc, rd);
        float c = dot(oc, oc) - gHeroChromeSphere.w * gHeroChromeSphere.w;
        float h = b * b - c;
        if (h > 0.0) {
            float tC = -b - sqrt(h);
            if (tC > 0.05 && tC < bestT) {
                float3 hp = ro + rd * tC;
                float3 hn = normalize(hp - gHeroChromeSphere.xyz);
                float3 rr = reflect(rd, hn);
                float3 skyR = EvalSkyColor(rr, t);
                float fr = pow(1.0 - saturate(dot(hn, -rd)), 3.0);
                bestT = tC;
                bestCol = skyR * (0.75 + 0.55 * fr) + float3(0.15, 0.85, 1.0) * fr * 0.45;
            }
        }
    }

    // 6. Hero Standing Rose-Gold Torus (excludeId != 3)
    if (excludeId != 3) {
        float3 tc = gHeroRoseTorus.xyz;
        float3 pn = float3(gHeroTorusParams.y, 0.0, gHeroTorusParams.x);
        float denom = dot(rd, pn);
        if (abs(denom) > 1e-4) {
            float tR = dot(tc - ro, pn) / denom;
            if (tR > 0.05 && tR < bestT) {
                float3 hR = ro + rd * tR;
                float dRing = abs(length(hR - tc) - gHeroRoseTorus.w);
                if (dRing < gHeroTorusParams.z * 1.15) {
                    float rim = smoothstep(gHeroTorusParams.z * 1.15, 0.0, dRing);
                    bestT = tR;
                    bestCol = float3(0.96, 0.72, 0.60) * (0.65 + 1.35 * rim);
                }
            }
        }
    }

    // 7. Hero Beveled Glass Cube (excludeId != 4)
    if (excludeId != 4) {
        float3 dO = ro - gHeroGlassCube.xyz;
        float c = gHeroGlassRot.x, s = gHeroGlassRot.y;
        float3 lo = float3(dO.x * c - dO.z * s, dO.y, dO.x * s + dO.z * c);
        float3 ld = float3(rd.x * c - rd.z * s, rd.y, rd.x * s + rd.z * c);
        float3 invD = 1.0 / (ld + (abs(ld) < 1e-5 ? 1e-5 : 0.0));
        float3 hs = float3(gHeroGlassCube.w, gHeroGlassCube.w, gHeroGlassCube.w);
        float3 t0 = (-hs - lo) * invD;
        float3 t1 = ( hs - lo) * invD;
        float3 tminV = min(t0, t1);
        float3 tmaxV = max(t0, t1);
        float tNear = max(max(tminV.x, tminV.y), tminV.z);
        float tFar  = min(min(tmaxV.x, tmaxV.y), tmaxV.z);
        if (tFar > max(tNear, 0.05) && tNear < bestT) {
            float3 hitL = lo + ld * max(tNear, 0.0);
            float3 aH = abs(hitL) / hs;
            // Edge highlight where at least 2 axes are near 1.0
            float eXY = min(aH.x, aH.y);
            float eYZ = min(aH.y, aH.z);
            float eXZ = min(aH.x, aH.z);
            float edge = smoothstep(0.80, 0.99, max(eXY, max(eYZ, eXZ)));
            bestT = max(tNear, 0.05);
            bestCol = lerp(bestCol * 0.65 + float3(0.08, 0.24, 0.34), float3(0.85, 0.96, 1.0) * 1.9, edge);
        }
    }

    // 8. Live Dancing Nagi Studio Figures reflected inside the Chrome Sphere & Rose-Gold Torus!
    [unroll]
    for (int d = 0; d < 3; ++d) {
        if (gDancerPos[d].w > 0.01) {
            float sc = gDancerPos[d].w;
            float3 dc = float3(gDancerPos[d].x, 2.25 * sc, gDancerPos[d].z);
            // Intersect ray with dancer's vertical elliptical bounding capsule
            float2 oc = ro.xz - dc.xz;
            float a = dot(rd.xz, rd.xz);
            if (a > 1e-5) {
                float rad = 0.56 * sc;
                float b = dot(oc, rd.xz);
                float c = dot(oc, oc) - rad * rad;
                float disc = b * b - a * c;
                if (disc > 0.0) {
                    float tD = (-b - sqrt(disc)) / a;
                    if (tD > 0.25 && tD < bestT) {
                        float3 hD = ro + rd * tD;
                        float yN = hD.y / (4.45 * sc);
                        if (yN > 0.02 && yN < 1.0) {
                            // Sculpted figure silhouette profile (feet -> legs -> shimmering white dress -> arms -> blonde hair)
                            float2 localXZ = (hD.xz - dc.xz) / rad;
                            float rLocal = length(localXZ);
                            float widthProf = (yN > 0.85) ? 0.42 :
                                              ((yN > 0.42) ? (0.58 + 0.16 * sin((yN - 0.42) * 8.0)) : 0.38);
                            if (rLocal < widthProf) {
                                float3 figCol;
                                if (yN > 0.86)      figCol = float3(0.92, 0.78, 0.55); // Honey-blonde hair & face
                                else if (yN > 0.46) figCol = float3(1.18, 1.15, 1.22); // Sparkling white sequin dress!
                                else                figCol = float3(0.88, 0.68, 0.58); // Warm studio-lit legs & silver heels
                                float shade = 0.65 + 0.45 * saturate(1.0 - rLocal / max(widthProf, 0.1));
                                bestT = tD;
                                bestCol = figCol * shade;
                            }
                        }
                    }
                }
            }
        }
    }

    return bestCol;
}

// =========================================================================
// PASS 0 & POST: Fullscreen Triangle Vertex Shader
// =========================================================================
struct VSFullOut
{
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSFullOut VS_Fullscreen(uint vid : SV_VertexID)
{
    VSFullOut o;
    float2 p = float2((vid == 1) ? 3.0 : -1.0, (vid == 2) ? -3.0 : 1.0);
    o.pos = float4(p, 0.99999, 1.0);
    o.uv  = float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5);
    return o;
}

float4 PS_Sky(VSFullOut i) : SV_Target
{
    float2 ndc = float2(i.uv.x * 2.0 - 1.0, 1.0 - i.uv.y * 2.0);
    float4 wp  = mul(float4(ndc, 1.0, 1.0), gInvViewProj);
    float3 rd  = normalize(wp.xyz / wp.w - gCamPosTime.xyz);
    return float4(EvalSkyColor(rd, gCamPosTime.w), 0.0); // a = 0.0 (non-skin mask)
}

// =========================================================================
// PASS 1A & 1D: Skinned Animated 3D Nagi Studio Character (270K Tris, 192 Bones)
// =========================================================================
struct VSNagiIn
{
    float3 pos      : POSITION;
    float3 normal   : NORMAL;
    float2 uv       : TEXCOORD0;
    float4 color    : COLOR0;        // R8G8B8A8_UNORM
    uint4  joints   : BLENDINDICES0; // R8G8B8A8_UINT
    float4 weights  : BLENDWEIGHT0;  // R8G8B8A8_UNORM
    uint4  matFlags : TEXCOORD1;     // x=surfType, y=roughness, z=metallic, w=doubleSided
};

struct VSNagiOut
{
    float4 clipPos  : SV_Position;
    float3 worldPos : TEXCOORD0;
    float3 normal   : TEXCOORD1;
    float2 uv       : TEXCOORD2;
    float4 color    : TEXCOORD3;
    float4 matInfo  : TEXCOORD4;
};

void SkinVertex(float3 p, float3 n, uint4 j, float4 w, out float3 outP, out float3 outN)
{
    float4 p4 = float4(p, 1.0);
    float4 n4 = float4(n, 0.0);

    float4 c0 = gBoneCols[j.x * 3u + 0u] * w.x + gBoneCols[j.y * 3u + 0u] * w.y + gBoneCols[j.z * 3u + 0u] * w.z + gBoneCols[j.w * 3u + 0u] * w.w;
    float4 c1 = gBoneCols[j.x * 3u + 1u] * w.x + gBoneCols[j.y * 3u + 1u] * w.y + gBoneCols[j.z * 3u + 1u] * w.z + gBoneCols[j.w * 3u + 1u] * w.w;
    float4 c2 = gBoneCols[j.x * 3u + 2u] * w.x + gBoneCols[j.y * 3u + 2u] * w.y + gBoneCols[j.z * 3u + 2u] * w.z + gBoneCols[j.w * 3u + 2u] * w.w;

    outP = float3(dot(p4, c0), dot(p4, c1), dot(p4, c2));
    outN = normalize(float3(dot(n4, c0), dot(n4, c1), dot(n4, c2)));
}

VSNagiOut VS_Nagi(VSNagiIn v)
{
    VSNagiOut o;
    float3 sp, sn;
    SkinVertex(v.pos, v.normal, v.joints, v.weights, sp, sn);

    float3x3 ry = RotY(gNagiParams.x);
    float3 wp = mul(sp, ry) * gNagiTransform.w + gNagiTransform.xyz;
    float3 wn = normalize(mul(sn, ry));

    // Mirror across Y = 0 for real-time planar floor reflection pass!
    if (gNagiParams.y < 0.0) {
        wp.y = -wp.y;
        wn.y = -wn.y;
    }

    o.worldPos = wp;
    o.normal   = wn;
    o.uv       = v.uv;
    o.color    = v.color;
    o.matInfo  = float4((float)v.matFlags.x, (float)v.matFlags.y / 255.0, (float)v.matFlags.z / 255.0, gNagiParams.y);
    o.clipPos  = mul(float4(wp, 1.0), gViewProj);
    return o;
}

// GGX microfacet specular NDF*G*F helper for realistic Dual-Lobe Skin Specular
float EvalGgxSpec(float ndh, float ndl, float ndv, float rough)
{
    float a = max(rough * rough, 0.015);
    float a2 = a * a;
    float d = ndh * ndh * (a2 - 1.0) + 1.0;
    float D = a2 / max(3.14159265 * d * d, 1e-5);
    float k = (rough + 1.0);
    k = (k * k) * 0.125;
    float G = (ndl / (ndl * (1.0 - k) + k)) * (ndv / (ndv * (1.0 - k) + k));
    return (D * G) / max(4.0 * ndl * ndv, 0.04);
}

// Procedural high-frequency organic micro-pore normal perturbation for close-up skin realism
float3 PerturbSkinMicroPores(float3 N, float2 uv, float distCam)
{
    float fade = smoothstep(9.0, 1.8, distCam);
    if (fade <= 0.001) return N;
    float2 p = uv * 260.0;
    float p0 = ValueNoise(p) * 0.65 + ValueNoise(p * 2.13 + float2(7.3, 13.1)) * 0.35;
    float px = ValueNoise(p + float2(0.45, 0.0)) * 0.65 + ValueNoise((p + float2(0.45, 0.0)) * 2.13 + float2(7.3, 13.1)) * 0.35;
    float py = ValueNoise(p + float2(0.0, 0.45)) * 0.65 + ValueNoise((p + float2(0.0, 0.45)) * 2.13 + float2(7.3, 13.1)) * 0.35;
    float3 upRef = (abs(N.y) < 0.95) ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    float3 T = normalize(cross(upRef, N));
    float3 B = cross(N, T);
    float amp = 0.055 * fade;
    return normalize(N + (T * (px - p0) + B * (py - p0)) * amp);
}

float4 PS_Nagi(VSNagiOut i, bool isFront : SV_IsFrontFace) : SV_Target
{
    if (i.matInfo.w < 0.0 && i.worldPos.y > 0.02) discard;

    float4 tex = gTex0.Sample(gLinearClamp, i.uv);
    float surfType = i.matInfo.x;
    if (surfType > 4.5 && tex.a < 0.35) discard;

    float3 albedo = pow(max(tex.rgb * i.color.rgb, 0.001), 2.2);
    float rough   = saturate(i.matInfo.y);
    float metal   = saturate(i.matInfo.z);

    float3 N = normalize(i.normal);
    if (!isFront) N = -N;
    float3 V = normalize(gCamPosTime.xyz - i.worldPos);
    float distCam = length(gCamPosTime.xyz - i.worldPos);
    // Screen-space normal variance specular AA (SM 5.0 equivalent of SM 6.6 QuadReadAcrossX/Y)
    float3 dnx = ddx(N);
    float3 dny = ddy(N);
    float roughAA = saturate(sqrt(dot(dnx, dnx) + dot(dny, dny)) * 0.55);

    if (surfType > 0.5 && surfType < 1.5) {
        N = PerturbSkinMicroPores(N, i.uv, distCam);
    }

    float ndv = saturate(dot(N, V));
    float fresnel = pow(1.0 - ndv, 3.2);
    float t = gCamPosTime.w;

    // Warm golden volumetric key from upper-right + soft studio front fill + cyan/magenta rim
    float3 keyDir  = normalize(float3(0.55, 0.72, 0.42));
    float3 fillDir = normalize(float3(-0.55, 0.32, 0.76));
    float3 rimDir  = normalize(float3(0.25, 0.55, -0.80));

    float keyNdl  = dot(N, keyDir);
    float fillNdl = saturate(dot(N, fillDir));
    float rimNdl  = saturate(dot(N, rimDir));

    float3 keyCol  = float3(1.12, 1.00, 0.86) * 0.78;
    float3 fillCol = float3(0.34, 0.46, 0.72) * 0.34;
    float3 ambCol  = lerp(float3(0.04, 0.05, 0.10), float3(0.11, 0.13, 0.20), N.y * 0.5 + 0.5);

    float3 col = albedo * (ambCol + fillCol * fillNdl);

    if (surfType > 0.5 && surfType < 1.5) {
        // 1: Studio Skin — Warm Subsurface Wrap + Dual-Lobe GGX Specular + Micro-Pores + Backlit Peach-Fuzz Sheen!
        float wrap = saturate((keyNdl + 0.42) / 1.42);
        float sss  = pow(saturate(1.0 - abs(keyNdl)), 2.4) * 0.26;
        col += albedo * keyCol * wrap + float3(0.96, 0.36, 0.24) * albedo * sss;

        // Dual-Lobe GGX Specular (tight primary sebum lobe r~0.24 w=0.35 + soft broad epidermis lobe r~0.58 w=0.65)
        float ndlKey = saturate(keyNdl);
        float3 Hk = normalize(keyDir + V);
        float ndhK = saturate(dot(N, Hk));
        float r1 = max(0.24, roughAA);
        float r2 = max(0.58, roughAA);
        float specDual = (0.35 * EvalGgxSpec(ndhK, ndlKey, ndv, r1) + 0.65 * EvalGgxSpec(ndhK, ndlKey, ndv, r2)) * ndlKey;
        float Fskin = 0.028 + 0.972 * pow(1.0 - saturate(dot(Hk, V)), 5.0);
        col += float3(1.08, 0.98, 0.88) * specDual * Fskin * 0.82;

        // Secondary volumetric golden arch specular & backlit Charlie/Velvet Peach-Fuzz grazing sheen!
        float3 Lvol = normalize(gVolLightDirPos.xyz - i.worldPos);
        float3 Hv = normalize(Lvol + V);
        float ndlV = saturate(dot(N, Lvol));
        float specVol = (0.35 * EvalGgxSpec(saturate(dot(N, Hv)), ndlV, ndv, r1) + 0.65 * EvalGgxSpec(saturate(dot(N, Hv)), ndlV, ndv, r2)) * ndlV;
        col += float3(1.05, 0.86, 0.58) * specVol * Fskin * 0.45;

        float peachFuzz = pow(1.0 - ndv, 3.8) * (0.45 + 0.55 * saturate(dot(N, Lvol) * 0.5 + 0.5));
        float3 fuzzCol  = lerp(float3(0.88, 0.80, 0.96), float3(1.05, 0.82, 0.58), saturate(N.x * 0.5 + 0.5));
        col += fuzzCol * peachFuzz * 0.36;
    } else if (surfType > 1.5 && surfType < 2.5) {
        // 2: Honey-blonde Hair with dual-band anisotropic silk sheen
        float wrap = saturate((keyNdl + 0.28) / 1.28);
        float3 H = normalize(keyDir + V);
        float3 T = normalize(cross(N, float3(1.0, 0.0, 0.0)) + float3(0.0, 0.001, 0.0));
        float th = dot(T, H);
        float sinTH = sqrt(saturate(1.0 - th * th));
        float spec1 = pow(sinTH, 28.0) * 0.40;
        float spec2 = pow(sinTH, 88.0) * 0.68;
        col += albedo * keyCol * wrap + (albedo * 1.25 + float3(0.28, 0.22, 0.12)) * (spec1 + spec2);
    } else if (surfType > 2.5 && surfType < 3.5) {
        // 3: Cornea / Eyes / Enamel
        col += albedo * keyCol * saturate(keyNdl * 0.6 + 0.4);
        float3 H1 = normalize(keyDir + V);
        float3 H2 = normalize(fillDir + V);
        col += float3(1.5, 1.5, 1.6) * pow(saturate(dot(N, H1)), 180.0);
        col += float3(0.35, 1.1, 1.4) * pow(saturate(dot(N, H2)), 90.0);
    } else if (surfType > 3.5 && surfType < 4.5) {
        // 4: Metallic Gold / Silver / Crystal Jewelry
        float3 R = reflect(-V, N);
        float3 env = EvalSkyColor(R, t);
        float3 H = normalize(keyDir + V);
        col = env * (albedo * 0.9 + 0.25) + albedo * keyCol * saturate(keyNdl) * 0.45
            + albedo * 1.8 * pow(saturate(dot(N, H)), 140.0);
    } else {
        // 0 / 5: Sparkling White Sequin Dress, Lace, Sandals (with normal-variance specular AA!)
        float wrap = saturate((keyNdl + 0.18) / 1.18);
        float3 H = normalize(keyDir + V);
        float sheen = pow(1.0 - ndv, 3.2) * 0.24;
        float dressExp = lerp(60.0, 18.0, roughAA);
        col += albedo * keyCol * wrap + float3(0.85, 0.90, 1.00) * (pow(saturate(dot(N, H)), dressExp) * 0.24 + sheen);
    }

    // Subtle stage lights + warm golden volumetric rim & neon floor bounce
    col += EvaluatePointLights(i.worldPos, N, V, albedo, metal, rough) * 0.18;
    float3 rimTint = lerp(float3(0.12, 0.88, 1.00), float3(1.00, 0.72, 0.42), saturate(N.x * 0.5 + 0.5));
    col += rimTint * fresnel * (0.28 + 0.48 * rimNdl) * gNagiParams.z;
    float upBounce = saturate(-N.y * 0.6 + 0.35) * exp(-abs(i.worldPos.y) * 0.45);
    col += albedo * lerp(float3(1.0, 0.20, 0.64), float3(0.08, 0.90, 1.0), saturate(N.x * 0.5 + 0.5)) * upBounce * 0.18;

    if (gNagiParams.w > 0.01) {
        col = lerp(col, col * float3(0.94, 0.97, 1.04) + rimTint * 0.06, gNagiParams.w);
    }

    // Fade planar floor reflection smoothly with depth below floor
    if (i.matInfo.w < 0.0) {
        float reflFade = exp(i.worldPos.y * 0.32);
        col *= reflFade * 0.74;
    }

    // Store albedo-aware skinMask in HDR alpha: keeps eyes, eyelashes, eyebrows & lipstick razor-sharp while softening cheeks/forehead/neck/arms via SSSS!
    float srgbLum = dot(tex.rgb, float3(0.299, 0.587, 0.114));
    float eyeBrowProtect = smoothstep(0.32, 0.54, srgbLum);
    float lipProtect     = 1.0 - smoothstep(0.18, 0.34, tex.r - tex.g) * 0.80;
    float skinMask = (surfType > 0.5 && surfType < 1.5 && i.matInfo.w > 0.0) ? (eyeBrowProtect * lipProtect) : 0.0;
    return float4(col, skinMask);
}

// =========================================================================
// PASS 1A/1B/1C/1E: Procedural Optical Showcase Stage & Amphitheater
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

VSSceneOut VS_Scene(VSSceneIn v)
{
    VSSceneOut o;
    float t = gCamPosTime.w;
    bool isMirror = (v.instExtra.x < -0.5);
    float meshType = isMirror ? (-v.instExtra.x - 100.0) : v.instExtra.x;
    float3 lp = v.pos;
    float3 ln = v.normal;
    float3 wp = lp;
    float3 wn = ln;

    // Exclude mirror-chrome sphere (meshType == 7) during its own cubemap capture pass so it never self-occludes!
    if (gCubePassParams.x > 0.5 && abs(meshType - 7.0) < 0.5) {
        o.clipPos  = float4(0.0, 0.0, 2.0, 1.0);
        o.worldPos = float3(0.0, 0.0, 0.0);
        o.normal   = float3(0.0, 1.0, 0.0);
        o.uv       = v.uv;
        o.accent   = v.instColEmiss;
        o.extra    = v.instExtra;
        o.localPos = lp;
        return o;
    }

    if (meshType < 0.5) {
        // 0: Flat Glossy Tiled Mirror Stage Floor
        wp = lp;
        wn = float3(0.0, 1.0, 0.0);
    } else if (meshType < 1.5) {
        // 1: Tapered Neon-Grid Spire Cones
        float pulse = 1.0 + 0.035 * sin(t * 1.4 + v.instRotPhase.z);
        float h = v.instPosScale.w * pulse;
        float w = v.instRotPhase.w;
        float3 scaled = float3(lp.x * w, lp.y * h, lp.z * w);
        float3x3 ry = RotY(v.instRotPhase.x);
        wp = mul(scaled, ry) + v.instPosScale.xyz;
        wn = normalize(mul(float3(ln.x / max(w, 0.1), ln.y / max(h, 0.1), ln.z / max(w, 0.1)), ry));
    } else if (meshType < 2.5) {
        // 2: Central Energy Core (--no-model only)
        float disp = 1.0 + 0.08 * sin(lp.x * 5.0 + t * 2.8) * cos(lp.y * 5.0 - t * 2.2);
        float3x3 rot = mul(RotY(t * 0.55), RotX(t * 0.35));
        wp = mul(lp * (v.instPosScale.w * disp), rot) + v.instPosScale.xyz;
        wn = normalize(mul(ln, rot));
    } else if (meshType < 3.5) {
        // 3: Giant Glowing Golden Arch Ring (stands vertically in XY plane, rotated by yaw)
        float3x3 rot = mul(RotX(1.5707963), RotY(v.instRotPhase.x));
        wp = mul(lp * v.instPosScale.w, rot) + v.instPosScale.xyz;
        wn = normalize(mul(ln, rot));
    } else if (meshType < 5.5) {
        // 5: Floating Faceted Diamond / Crystal Shards
        float phase = v.instRotPhase.z;
        float bob = sin(t * 1.35 + phase) * 0.38;
        float3 center = float3(v.instPosScale.x, v.instPosScale.y + bob, v.instPosScale.z);
        float3x3 rot = mul(RotY(t * 0.85 + phase), RotZ(0.28 * sin(t * 0.6 + phase)));
        wp = mul(lp * v.instPosScale.w, rot) + center;
        wn = normalize(mul(ln, rot));
    } else if (meshType < 8.5) {
        // 7: Mirror-Chrome Sphere | 8: Smooth Ivory Satin GI Sphere
        wp = lp * v.instPosScale.w + v.instPosScale.xyz;
        wn = normalize(ln);
    } else if (meshType < 9.5) {
        // 9: Standing Rose-Gold Metallic Torus (vertical 3/4 pose on stage floor)
        float3x3 rot = mul(RotX(1.5707963), RotY(v.instRotPhase.x));
        wp = mul(lp * v.instPosScale.w, rot) + v.instPosScale.xyz;
        wn = normalize(mul(ln, rot));
    } else if (meshType < 10.5) {
        // 10: Tilted Cyan/Magenta Dual-Color Neon Oval Ring (already in XY plane, tilted by Z then yaw Y)
        float3x3 rot = mul(RotZ(v.instRotPhase.y), RotY(v.instRotPhase.x));
        wp = mul(lp * v.instPosScale.w, rot) + v.instPosScale.xyz;
        wn = normalize(mul(ln, rot));
    } else if (meshType < 11.5) {
        // 11: Beveled Crystal-Clear Glass Cube (3/4 rotated pose resting on floor)
        float3x3 ry = RotY(v.instRotPhase.x);
        wp = mul(lp * v.instPosScale.w, ry) + v.instPosScale.xyz;
        wn = normalize(mul(ln, ry));
    } else if (meshType < 12.5) {
        // 12: 3D Volumetric God-Ray Light Shafts fanning down-left from upper-right origin
        float len   = v.instPosScale.w;
        float width = v.instRotPhase.w;
        float3 scaled = float3(lp.x * width, lp.y * len, lp.z * width);
        float sway = 0.025 * sin(t * 0.55 + v.instRotPhase.z);
        float3x3 rot = mul(RotZ(v.instRotPhase.x + sway), RotX(v.instRotPhase.y));
        wp = mul(scaled, rot) + v.instPosScale.xyz;
        wn = normalize(mul(ln, rot));
    } else if (meshType < 13.5) {
        // 13: Floating Water Sphere — Inner Animated Translucent Cyan Liquid & Curling Wave Crest
        float R = v.instPosScale.w;
        float3 pLocal = lp;
        float3 nLocal = ln;
        if (v.uv.y >= 0.50) {
            // Top animated ocean wave surface with right-side curling crest!
            float hC = EvalWaterWaveY(lp.xz, t);
            float hX = EvalWaterWaveY(lp.xz + float2(0.03, 0.0), t);
            float hZ = EvalWaterWaveY(lp.xz + float2(0.0, 0.03), t);
            float crest = smoothstep(0.24, 0.74, lp.x) * exp(-lp.z * lp.z * 2.4);
            float curlIn = crest * crest * (0.20 + 0.04 * sin(t * 2.35));
            pLocal = float3(lp.x - curlIn, hC, lp.z);
            float lLen = length(pLocal);
            if (lLen > 0.955) pLocal *= (0.955 / lLen);
            nLocal = normalize(float3(-(hX - hC) / 0.03 - curlIn * 0.5, 1.0, -(hZ - hC) / 0.03));
        } else {
            // Lower liquid bowl seamlessly stitched to the animated wave perimeter!
            float rimW = pow(saturate(v.uv.y / 0.48), 2.2);
            float hRim = EvalWaterWaveY(lp.xz, t);
            pLocal.y = lerp(lp.y, hRim, rimW);
            float lLen = length(pLocal);
            if (lLen > 0.955) pLocal *= (0.955 / lLen);
            nLocal = normalize(pLocal);
        }
        lp = pLocal;
        wp = pLocal * R + v.instPosScale.xyz;
        wn = normalize(nLocal);
    } else if (meshType < 14.5) {
        // 14: Rising Underwater Air Bubbles & Airborne Wave-Crest Splash Droplets inside Water Sphere
        float R = gHeroWaterSphere.w;
        float phase = v.instRotPhase.z;
        float spd = v.instRotPhase.x;
        float3 off = v.instPosScale.xyz;
        if (v.instRotPhase.w < 0.5) {
            // Underwater rising bubble cycling smoothly inside lower cyan water body
            float yCycle = fmod(off.y / R + 0.90 + t * spd, 0.82) - 0.86;
            float wobX = sin(t * 2.4 + phase) * 0.045 * R;
            float wobZ = cos(t * 2.0 + phase) * 0.045 * R;
            off = float3(off.x + wobX, yCycle * R, off.z + wobZ);
            float waveLim = (EvalWaterWaveY(off.xz / R, t) - 0.06) * R;
            off.y = min(off.y, waveLim);
        } else {
            // Airborne splash droplets arcing gracefully above the curling right wave crest!
            float bobY = sin(t * spd + phase) * 0.075 * R;
            float bobX = cos(t * spd * 0.8 + phase) * 0.055 * R;
            off += float3(bobX, bobY, 0.0);
        }
        float oLen = length(off);
        if (oLen > R * 0.88) off *= (R * 0.88 / oLen);
        wp = lp * v.instPosScale.w + gHeroWaterSphere.xyz + off;
        wn = normalize(ln);
    } else {
        // 15: Floating Water Sphere — Outer Crystal-Clear Glass Shell
        wp = lp * v.instPosScale.w + v.instPosScale.xyz;
        wn = normalize(ln);
    }

    // Mirror across Y = 0 for Pass 1a real-time planar floor reflection!
    if (isMirror) {
        wp.y = -wp.y;
        wn.y = -wn.y;
    }

    o.worldPos = wp;
    o.normal   = wn;
    o.uv       = v.uv;
    o.accent   = v.instColEmiss;
    o.extra    = v.instExtra;
    o.localPos = lp;
    o.clipPos  = mul(float4(wp, 1.0), gViewProj);
    return o;
}

float4 PS_Scene(VSSceneOut i, bool isFront : SV_IsFrontFace) : SV_Target
{
    float t = gCamPosTime.w;
    bool isMirror = (i.extra.x < -0.5);
    float meshType = isMirror ? (-i.extra.x - 100.0) : i.extra.x;
    if (isMirror && i.worldPos.y > 0.02) discard;

    float3 N = normalize(i.normal);
    float3 V = normalize(gCamPosTime.xyz - i.worldPos);
    float ndv = saturate(dot(N, V));
    float fresnel = pow(1.0 - ndv, 4.0);
    float distCam = length(gCamPosTime.xyz - i.worldPos);
    float3 col = float3(0.0, 0.0, 0.0);
    float outAlpha = 1.0;

    if (meshType < 0.5) {
        // ---- 0: Dark Glossy Tiled Mirror-Reflective Stage Floor ----
        float2 pXZ = i.worldPos.xz;
        float rStage = length(pXZ - gStageCenter.xz);

        // Micro-gloss tile normal perturbation for realistic dark glass sheen
        float2 tileF = frac((pXZ - gStageCenter.xz) / 2.65) - 0.5;
        float3 tileN = normalize(float3(tileF.x * 0.014, 1.0, tileF.y * 0.014));
        float fNdv = saturate(dot(tileN, V));
        float fFres = pow(1.0 - fNdv, 3.2);

        float ringGlow = 0.0;
        col = EvalFloorSurface(pXZ, distCam, t, true, ringGlow);

        // Specular sky & volumetric key reflection on the glossy black glass floor
        float3 R = reflect(-V, tileN);
        float3 skyRefl = EvalSkyColor(float3(R.x, abs(R.y), R.z), t);
        col += skyRefl * (0.04 + 0.20 * fFres);
        col += EvaluatePointLights(i.worldPos, tileN, V, float3(0.08, 0.11, 0.18), 0.96, 0.10) * 0.24;

        // Deep glossy obsidian mirror alpha lets Pass 1a planar reflections (dancers, rose-gold torus,
        // chrome & satin spheres, glass cube, golden arch & spires) shine crisply over jet-black tiles!
        float baseAlpha = lerp(0.46, 0.88, smoothstep(8.0, 32.0, rStage));
        outAlpha = saturate(baseAlpha + ringGlow * 0.35 + fFres * 0.10);
    }
    else if (meshType < 1.5) {
        // ---- 1: Tapered Dark-Grid Neon-Striped Spire Cones ----
        float3 R = reflect(-V, N);
        float3 env = EvalSkyColor(R, t) * (0.10 + 0.34 * fresnel);

        // Razor-crisp glowing horizontal neon latitude rings + vertical longitude stripes on dark obsidian cones
        float horizFreq = 16.0 + floor(i.extra.w * 8.0);
        float hPhase = frac(i.uv.y * horizFreq);
        float hBand = smoothstep(0.056, 0.0, min(hPhase, 1.0 - hPhase));

        float vPhase = frac(i.uv.x * 10.0);
        float vBand = smoothstep(0.050, 0.0, min(vPhase, 1.0 - vPhase)) * smoothstep(1.0, 0.88, i.uv.y);

        float tipGlow = smoothstep(0.92, 0.996, i.uv.y) * 0.75;
        float gridGlow = saturate(hBand * 0.92 + vBand * 0.65 + tipGlow);

        // Deep glossy volcanic-glass interior panels contrasting sharply with neon grid lines
        float3 darkGlass = float3(0.005, 0.008, 0.016) + env * 0.32;
        float3 lit = EvaluatePointLights(i.worldPos, N, V, float3(0.03, 0.04, 0.07), 0.92, 0.16) * 0.25;
        col = darkGlass + lit + i.accent.rgb * (gridGlow * 1.15 * i.extra.z + fresnel * 0.14);
    }
    else if (meshType < 2.5) {
        // ---- 2: Luminous Energy Core (--no-model fallback) ----
        float plasma = Fbm(i.uv * 8.0 + float2(t * 0.85, -t * 0.65));
        float3 hotCore = lerp(float3(0.08, 0.88, 1.00), float3(1.00, 0.22, 0.68), smoothstep(0.38, 0.76, plasma));
        col = hotCore * (2.2 + 2.4 * fresnel) * gCorePosPower.w;
    }
    else if (meshType < 3.5) {
        // ---- 3: Giant Glowing Golden Arch Ring ----
        float3 toVol = normalize(gVolLightDirPos.xyz - i.worldPos);
        float hotUpper = smoothstep(-0.2, 0.92, dot(normalize(i.worldPos - gCorePosPower.xyz), float3(0.45, 0.88, -0.1)));
        float coreSpec = pow(saturate(dot(N, normalize(toVol + V))), 32.0);
        float3 goldBase = lerp(float3(1.00, 0.64, 0.16), float3(1.00, 0.90, 0.56), hotUpper * 0.60 + ndv * 0.28);
        col = goldBase * (2.2 + 1.6 * hotUpper + 0.9 * fresnel + 1.2 * coreSpec) * gCorePosPower.w;
    }
    else if (meshType < 5.5) {
        // ---- 5: Floating Faceted Diamond / Crystal Shards (Cyan, Gold, Magenta) ----
        float3 R = reflect(-V, N);
        float3 env = EvalSkyColor(R, t);
        float3 Lvol = normalize(gVolLightDirPos.xyz - i.worldPos);
        float3 Hvol = normalize(Lvol + V);
        float spec = pow(saturate(dot(N, Hvol)), 96.0);
        float facetLit = saturate(dot(N, Lvol) * 0.55 + 0.45);
        float edge = pow(1.0 - ndv, 2.0);
        col = env * 0.40 + i.accent.rgb * (0.55 * facetLit + 1.45 * edge) + float3(1.0, 0.98, 0.94) * spec * 2.4;
    }
    else if (meshType < 7.5) {
        // ---- 7: LARGE MIRROR-CHROME SPHERE WITH REAL LIVE 6-FACE REFLECTION CUBEMAP! ----
        // Reflects ALL 3 real live-skinned dancing Nagi Studio figures, floating water sphere,
        // beveled glass cube, satin sphere, rose-gold torus, giant golden arch, neon floor rings & spires!
        float3 R = reflect(-V, N);
        float3 envRefl;
        if (gCubePassParams.x < 0.5 && gCubePassParams.y > 0.5) {
            // Smooth convex-mirror stage-aligned cubemap lookup so the full stage panorama
            // (all 3 live dancers, golden arch, floating water sphere, glass cube, spires) is framed crisply
            // across the front hemisphere of the chrome sphere instead of empty space behind the camera!
            float3 C_env = float3(gHeroChromeSphere.x, gHeroChromeSphere.y + 0.35, gHeroChromeSphere.z + 1.55);
            float3 camFwd   = normalize(float3(gCamPosTime.x - gHeroChromeSphere.x, 0.0, gCamPosTime.z - gHeroChromeSphere.z));
            float3 stageFwd = normalize(float3((gStageCenter.x + 1.35) - C_env.x, 0.0, (gStageCenter.z - 1.65) - C_env.z));
            float deltaYaw  = atan2(camFwd.x, camFwd.z) - atan2(stageFwd.x, stageFwd.z);
            float3 Rstage   = normalize(mul(R, RotY(deltaYaw)));
            // Slight downward pitch bias (-0.06) so the dancers, cyan floor ring & glass cube sit squarely in frame!
            Rstage = normalize(float3(Rstage.x, Rstage.y - 0.06, Rstage.z));
            // Right-handed cubemap face basis samples at (x, y, -z) across D3D11/D3D12/Vulkan identically!
            envRefl = gEnvCube.Sample(gLinearClamp, float3(Rstage.x, Rstage.y, -Rstage.z)).rgb;
        } else {
            envRefl = EvalStageReflection(i.worldPos + N * 0.008, R, t, 1);
        }

        // Physically accurate Chrome Schlick Fresnel (F0 ~ 0.95 crisp mirror silver)
        float3 F0 = float3(0.95, 0.97, 1.00);
        float3 F  = F0 + (1.0 - F0) * pow(1.0 - ndv, 5.0);
        col = envRefl * F;

        // Blazing warm golden sun catchlight on the upper-left curve (matches reference photo!)
        float3 Lleft = normalize(float3(-0.56, 0.64, 0.52));
        float3 Hleft = normalize(Lleft + V);
        col += float3(1.00, 0.92, 0.72) * (pow(saturate(dot(N, Hleft)), 240.0) * 5.0 + pow(saturate(dot(N, Hleft)), 28.0) * 0.28);

        // Crisp neon magenta (left/bottom) & cyan (right) rim reflections wrapping the chrome sphere
        float3 rimCol = lerp(float3(1.00, 0.16, 0.62), float3(0.08, 0.94, 1.00), saturate(N.x * 0.5 + 0.5));
        col += rimCol * pow(1.0 - ndv, 3.8) * 0.58;

        // Grounded dark contact occlusion where the chrome sphere meets the floor
        float hNorm = saturate(abs(i.worldPos.y) / max(gHeroChromeSphere.w, 0.1));
        col *= lerp(0.36, 1.0, smoothstep(0.0, 0.30, hNorm));
    }
    else if (meshType < 8.5) {
        // ---- 8: SMOOTH IVORY/PEARL SATIN SPHERE DEMONSTRATING INDIRECT LIGHTING + PROJECTED WATER CAUSTICS! ----
        float3 albedo = float3(0.82, 0.78, 0.75);
        float3 Lkey = normalize(float3(-0.30, 0.78, 0.55));
        float3 Lvol = normalize(gVolLightDirPos.xyz - i.worldPos);
        float3 Hkey = normalize(Lkey + V);
        float3 Hvol = normalize(Lvol + V);

        // 1. Sculpted soft-contrast studio key (moderate ceiling so cyan water caustics pop sharply without white-clipping!)
        float keyNdl = saturate(dot(N, Lkey));
        float volNdl = saturate(dot(N, Lvol));
        float3 direct = albedo * (float3(1.05, 0.94, 0.80) * keyNdl * 0.54 + float3(0.95, 0.86, 0.70) * volNdl * 0.24);

        // Broad silky satin specular sheen
        float satinSpec = pow(saturate(dot(N, Hkey)), 24.0) * 0.16 + pow(saturate(dot(N, Hvol)), 20.0) * 0.10;
        float3 specCol = float3(1.00, 0.94, 0.84) * satinSpec;
        float satinSheen = pow(1.0 - ndv, 3.0) * 0.14;

        // 2. Vivid Multi-Source Indirect Bounce Illumination (GI Showcase!):
        float3 pinkDir = normalize(float3(-0.74, -0.32, 0.58));
        float pinkGI   = pow(saturate(dot(N, pinkDir) * 0.72 + 0.28), 1.65) * smoothstep(0.50, -0.50, N.y);
        float3 cyanDir = normalize(float3( 0.82, -0.25, 0.50));
        float cyanGI   = pow(saturate(dot(N, cyanDir) * 0.72 + 0.28), 1.75) * smoothstep(0.55, -0.45, N.y);
        float3 archDir = normalize(gCorePosPower.xyz - i.worldPos);
        float goldGI   = saturate(dot(N, archDir) * 0.55 + 0.45) * smoothstep(-0.2, 0.85, N.y);

        float3 indirectGI = albedo * (
            float3(0.03, 0.04, 0.08)
          + float3(1.00, 0.14, 0.58) * pinkGI * 1.15
          + float3(0.08, 0.90, 0.98) * cyanGI * 0.55
          + float3(1.00, 0.80, 0.42) * goldGI * 0.28
        );

        // 3. Projected Animated Cyan Water Caustic Web from the Floating Glass Water Sphere directly above!
        float3 wpUpright = isMirror ? float3(i.worldPos.x, -i.worldPos.y, i.worldPos.z) : i.worldPos;
        float3 nUpright  = isMirror ? float3(N.x, -N.y, N.z) : N;
        float3 caustDir  = normalize(float3(-0.18, 0.84, 0.51)); // upper-front dome facing both water sphere & camera!
        float topMask    = smoothstep(0.18, 0.78, dot(nUpright, caustDir));
        float2 cUv       = (wpUpright.xz - gHeroSatinSphere.xz) * 2.25;
        float web        = WaterCausticWeb(cUv, t);

        // Subtle cool-teal refraction shadow around the caustic troughs so the glowing bright cyan-white web POPS!
        float3 baseCol = direct + indirectGI + specCol + float3(0.88, 0.92, 1.0) * satinSheen;
        baseCol = lerp(baseCol, baseCol * float3(0.42, 0.76, 0.84), topMask * 0.65);
        float3 waterCaustics = lerp(float3(0.06, 0.92, 1.00), float3(0.88, 1.00, 1.00), web * 0.72) * pow(web, 1.25) * 2.25 * topMask;

        // Velvety dark floor contact AO right at the sphere's resting base
        float hNorm = saturate(abs(i.worldPos.y) / max(gHeroSatinSphere.w, 0.1));
        float contactAO = lerp(0.24, 1.0, smoothstep(0.0, 0.52, hNorm));

        col = (baseCol + waterCaustics) * contactAO;
    }
    else if (meshType < 9.5) {
        // ---- 9: STANDING ROSE-GOLD METALLIC TORUS (Rich Liquid Polished Rose-Gold Metal + Live Cubemap Accent!) ----
        float3 R = reflect(-V, N);
        float3 floorSky = EvalChromaticRay(i.worldPos + N * 0.01, R, t);
        if (gCubePassParams.x < 0.5 && gCubePassParams.y > 0.5) {
            float3 cubeEnv = gEnvCube.Sample(gLinearClamp, float3(R.x, R.y, -R.z)).rgb;
            floorSky = lerp(floorSky, cubeEnv, 0.40);
        }

        // Rich polished Rose-Gold conductor reflectance (warm coppery-rose metallic F0!)
        float3 roseCore = float3(0.98, 0.56, 0.40);
        float3 roseEdge = float3(1.00, 0.84, 0.72);
        float3 F = lerp(roseCore, roseEdge, pow(1.0 - ndv, 4.0));

        // Sculpted studio light-box & neon ring reflection ribbons across the torus tube curvature
        float envBand1 = pow(saturate(0.5 + 0.5 * sin(R.y * 5.2 + R.x * 2.4 + 0.6)), 3.0);
        float envBand2 = pow(saturate(0.5 + 0.5 * cos(R.x * 4.5 - R.z * 3.0)), 4.0);
        float darkCrease = smoothstep(-0.75, 0.55, R.y) * 0.75 + 0.25;
        float3 studioEnv = lerp(float3(0.08, 0.04, 0.03), float3(1.15, 0.82, 0.65), envBand1 * 0.65 + envBand2 * 0.35) * darkCrease;

        // Crisp multi-light rose-gold specular highlights
        float3 Lvol   = normalize(gVolLightDirPos.xyz - i.worldPos);
        float3 Hvol   = normalize(Lvol + V);
        float3 Lfront = normalize(float3(-0.35, 0.55, 0.76));
        float3 Hfront = normalize(Lfront + V);
        float3 Llow   = normalize(float3(0.25, -0.65, 0.72));
        float3 Hlow   = normalize(Llow + V);

        float specSharp = pow(saturate(dot(N, Hvol)), 140.0) * 3.6 + pow(saturate(dot(N, Hfront)), 90.0) * 1.8;
        float specBroad = pow(saturate(dot(N, Hvol)), 18.0)  * 0.85 + pow(saturate(dot(N, Hfront)), 16.0) * 0.55;
        float specRim   = pow(saturate(dot(N, Hlow)), 28.0)  * 0.90;

        // Combine rose-gold tinted floor/arch reflections + silky liquid rose-gold studio bands + blazing highlights!
        col = (floorSky * 0.68 + studioEnv * 0.95) * F
            + roseEdge * specSharp
            + roseCore * (specBroad + specRim);

        // Subtle pink/cyan neon floor-ring grazing glint on the underside
        float floorBounce = saturate(-N.y) * 0.55;
        col += roseCore * lerp(float3(1.0, 0.25, 0.65), float3(0.25, 0.90, 1.0), saturate(N.x * 0.5 + 0.5)) * floorBounce * 0.45;

        // Grounded contact AO where the standing torus touches Y = 0
        float contactAO = lerp(0.50, 1.0, smoothstep(0.0, 0.32, abs(i.worldPos.y)));
        col *= contactAO;
    }
    else if (meshType < 10.5) {
        // ---- 10: TILTED CYAN/MAGENTA DUAL-COLOR NEON OVAL RING ----
        // Dual-layer neon cross-section: hot electric magenta outer sleeve + blazing cyan inner tube!
        float innerMask = smoothstep(-0.25, 0.35, -cos(i.uv.y * 6.2831853));
        float3 neonCol = lerp(float3(1.00, 0.16, 0.64), float3(0.06, 0.96, 1.00), innerMask);
        float core = 0.65 + 0.55 * ndv;
        col = neonCol * (2.6 * core + 1.1 * fresnel) * gCorePosPower.w;
    }
    else if (meshType < 11.5) {
        // ---- 11: BEVELED CRYSTAL-CLEAR GLASS CUBE (Razor-Crisp Optical Glass + RGB Refraction + Bevels!) ----
        // Razor-sharp bevel & edge detector in unit local cube space [-1, 1]^3
        float3 aL = abs(i.localPos);
        float eXY = min(aL.x, aL.y);
        float eYZ = min(aL.y, aL.z);
        float eXZ = min(aL.x, aL.z);
        float edgeMax = max(eXY, max(eYZ, eXZ));
        float bevelEdge = smoothstep(0.925, 0.988, edgeMax);
        float crispEdge = smoothstep(0.960, 0.996, edgeMax);

        if (isMirror) {
            // Mirrored crystal glass cube reflection beneath floor
            float3 R = reflect(-V, N);
            float3 refl = EvalChromaticRay(i.worldPos, R, t);
            col = refl * (0.25 + 0.55 * fresnel) + lerp(float3(0.20, 0.92, 1.0), float3(1.0, 0.30, 0.76), saturate(N.y * 0.5 + 0.5)) * (bevelEdge * 1.1 + crispEdge * 1.3);
            outAlpha = 1.0;
        } else if (!isFront) {
            // Pass 1e-back: crisp internal back crystal walls & razor-thin glowing internal wireframe edges
            float3 bN = -N;
            float bNdv = saturate(dot(bN, V));
            float bFres = pow(1.0 - bNdv, 3.0);
            float3 edgeCol = lerp(float3(0.22, 0.94, 1.0), float3(1.0, 0.30, 0.72), saturate(i.localPos.y * 0.5 + 0.5));
            col = float3(0.02, 0.05, 0.10) * 0.25 + edgeCol * (bevelEdge * 0.95 + crispEdge * 1.45 + bFres * 0.20);
            outAlpha = saturate(0.10 + bevelEdge * 0.42 + crispEdge * 0.35 + bFres * 0.12);
        } else {
            // Pass 1e-front: crystal-clear RGB chromatically dispersed refraction bending the pink floor ring!
            float3 refrR = refract(-V, N, 1.0 / 1.44);
            float3 refrG = refract(-V, N, 1.0 / 1.52);
            float3 refrB = refract(-V, N, 1.0 / 1.62);
            if (dot(refrR, refrR) < 0.01) refrR = reflect(-V, N);
            if (dot(refrG, refrG) < 0.01) refrG = reflect(-V, N);
            if (dot(refrB, refrB) < 0.01) refrB = reflect(-V, N);

            // Step through crystal thickness -> refracts the glossy black floor & vivid magenta neon ring cleanly!
            float thick = gHeroGlassCube.w * 1.45;
            float3 cG = EvalChromaticRay(i.worldPos + refrG * thick, refrG, t);
            float3 cR = EvalChromaticRay(i.worldPos + refrR * thick, refrR, t);
            float3 cB = EvalChromaticRay(i.worldPos + refrB * thick, refrB, t);
            float3 refrCol = float3(cR.r, cG.g, cB.b);

            // Crisp optical glass Fresnel surface reflection
            float3 R = reflect(-V, N);
            float3 reflCol = EvalChromaticRay(i.worldPos + N * 0.01, R, t);
            float fGlass = 0.045 + 0.955 * pow(1.0 - ndv, 4.5);

            // Razor-sharp specular catchlight on glass bevels + prismatic rainbow edge dispersion!
            float3 Lvol = normalize(gVolLightDirPos.xyz - i.worldPos);
            float3 Hvol = normalize(Lvol + V);
            float spec = pow(saturate(dot(N, Hvol)), 220.0) * 4.2;

            float3 prismTint = SpectralColor(frac(dot(N, float3(0.45, 0.7, 0.55)) * 1.3 + 0.50));
            float3 edgeCol = lerp(float3(0.85, 0.96, 1.00), prismTint * 1.45, 0.32);

            // Crystal-clear optical glass: transparent dark interior showing refracted neon pink ring + blazing razor edges!
            col = lerp(refrCol * float3(0.92, 0.98, 1.02), reflCol, saturate(fGlass * 0.78))
                + edgeCol * (bevelEdge * 0.85 + crispEdge * 1.65)
                + float3(1.0, 0.98, 0.94) * spec;

            outAlpha = saturate(0.56 + fGlass * 0.34 + bevelEdge * 0.36);
        }
    }
    else if (meshType < 12.5) {
        // ---- 12: 3D Volumetric God-Ray Light Shafts (Pass 1e Additive) ----
        float u = i.uv.x; // 0..1 across shaft width
        float v = i.uv.y; // 0 at upper-right apex -> 1 at flared stage bottom
        float across = max(sin(saturate(u) * 3.14159265), 0.0);
        across = pow(across, 2.2);
        float along = smoothstep(0.0, 0.14, v) * pow(saturate(1.0 - v), 1.35);

        // Soft edge fade when viewing a beam plane edge-on (eliminates hard plane lines!)
        float viewFade = pow(saturate(abs(dot(N, V))), 0.65);

        // Animated atmospheric dust-mote shimmer inside the volumetric shafts
        float dust = 0.68 + 0.32 * ValueNoise(float2(u * 4.5 + i.extra.w * 7.0, v * 5.0 - t * 0.28));
        float intensity = across * along * viewFade * dust * i.accent.a * max(gVolLightDirPos.w, 0.5);
        return float4(i.accent.rgb * intensity, 1.0);
    }
    else if (meshType < 13.5) {
        // ---- 13: FLOATING WATER SPHERE — CRYSTAL-CLEAR DEEP-TEAL LIQUID & LUMINOUS CURLING WAVE CREST! ----
        float3 wN = isFront ? N : -N;
        float wNdv = saturate(dot(wN, V));
        float wFres = pow(1.0 - wNdv, 2.8);
        bool isWaveTop = (i.uv.y >= 0.50);

        // Deep transparent crystal ocean-teal underwater interior + blazing cyan-aqua caustic crescent at bottom!
        float3 deepTeal   = float3(0.006, 0.10, 0.18);
        float3 midAqua    = float3(0.03,  0.54, 0.72);
        float3 brightCyan = float3(0.12,  0.96, 1.00);
        float depthGrad   = saturate((i.localPos.y + 0.92) / 1.30);
        float3 bodyCol    = lerp(deepTeal, midAqua, depthGrad * 0.65);

        // Internal luminous caustic crescent glowing brightly at the bottom of the water sphere!
        float causticGlow = WaterCausticWeb(i.localPos.xz * 2.6, t);
        float bottomLens  = smoothstep(-0.35, -0.92, i.localPos.y);
        bodyCol += brightCyan * (bottomLens * (0.55 + 1.15 * causticGlow) + wFres * 0.95);

        // Delicate frothy white lace foam along the curling wave crest & water-to-glass meniscus rim!
        float foamNoise = Fbm(i.localPos.xz * 10.5 + float2(-t * 1.4, t * 0.8));
        float crestRidge = smoothstep(0.18, 0.46, i.localPos.y);
        float crestFoam = crestRidge * smoothstep(0.28, 0.76, foamNoise + crestRidge * 0.55);
        float meniscus  = isWaveTop ? smoothstep(0.84, 0.99, (i.uv.y - 0.52) / 0.48) : smoothstep(0.41, 0.48, i.uv.y);
        float totalFoam = saturate(crestFoam * 1.25 + meniscus * (0.45 + 0.55 * foamNoise));

        // Razor-crisp liquid specular glints rolling across the curling ocean wave surface!
        float3 Lvol = normalize(gVolLightDirPos.xyz - i.worldPos);
        float3 Hvol = normalize(Lvol + V);
        float3 Ltop = normalize(float3(-0.35, 0.88, 0.35));
        float3 Htop = normalize(Ltop + V);
        float spec = pow(saturate(dot(wN, Hvol)), 140.0) * 3.4 + pow(saturate(dot(wN, Htop)), 90.0) * 1.8;

        // Luminous aqua surface band right along the top wave skin
        float waveSkin = isWaveTop ? (0.45 + 0.55 * wFres) : 0.0;
        col = lerp(bodyCol + brightCyan * waveSkin * 0.65, float3(0.92, 0.99, 1.00) * 1.55, totalFoam)
            + float3(0.88, 0.99, 1.00) * spec;

        if (isMirror) {
            outAlpha = 1.0;
        } else if (!isFront) {
            // Transparent dark-teal back water wall letting spires faintly shine through!
            col *= 0.55;
            outAlpha = saturate(0.20 + bottomLens * 0.28 + totalFoam * 0.35);
        } else {
            // Crystal-transparent underwater body (0.26 alpha) with bright opaque wave crest & meniscus!
            outAlpha = saturate(0.26 + wFres * 0.42 + bottomLens * 0.32 + waveSkin * 0.32 + totalFoam * 0.55);
        }
    }
    else if (meshType < 14.5) {
        // ---- 14: RISING UNDERWATER BUBBLES & AIRBORNE WAVE-CREST SPLASH DROPLETS ----
        if (!isFront) discard;
        float rim = pow(1.0 - ndv, 2.0);
        float3 Lvol = normalize(gVolLightDirPos.xyz - i.worldPos);
        float3 Hvol = normalize(Lvol + V);
        float spec = pow(saturate(dot(N, Hvol)), 90.0) * 3.5;
        col = i.accent.rgb * (0.35 + 1.85 * rim) + float3(1.0, 1.0, 1.0) * spec;
        outAlpha = saturate(0.28 + rim * 0.68 + spec * 0.4);
    }
    else {
        // ---- 15: FLOATING WATER SPHERE — OUTER CRYSTAL-CLEAR GLASS SHELL! ----
        float3 gN = isFront ? N : -N;
        float gNdv = saturate(dot(gN, V));
        float gFres = pow(1.0 - gNdv, 3.6);
        float thinRim = pow(1.0 - gNdv, 6.5);

        // Signature reference-photo rim colors: hot magenta left rim, electric cyan lower-right rim, crisp white top dome!
        float leftPink  = smoothstep(0.15, -0.78, gN.x) * (0.55 + 0.45 * smoothstep(0.4, -0.5, gN.y));
        float rightCyan = smoothstep(-0.15, 0.78, gN.x) * smoothstep(0.55, -0.65, gN.y);
        float topWhite  = smoothstep(0.20, 0.88, gN.y);

        float3 rimTint = float3(1.00, 0.18, 0.66) * leftPink * 1.45
                       + float3(0.08, 0.96, 1.00) * rightCyan * 1.35
                       + float3(0.94, 0.97, 1.00) * topWhite * 1.10;

        float3 Ltop = normalize(float3(-0.40, 0.82, 0.42));
        float3 Htop = normalize(Ltop + V);
        float3 Lvol = normalize(gVolLightDirPos.xyz - i.worldPos);
        float3 Hvol = normalize(Lvol + V);
        float specTop = pow(saturate(dot(gN, Htop)), 180.0) * 3.8 + pow(saturate(dot(gN, Hvol)), 140.0) * 2.4;

        // Subtle live cubemap reflection glint along the glass shell edge
        float3 R = reflect(-V, gN);
        float3 envGlint = float3(0.0, 0.0, 0.0);
        if (gCubePassParams.x < 0.5 && gCubePassParams.y > 0.5) {
            envGlint = gEnvCube.Sample(gLinearClamp, float3(R.x, R.y, -R.z)).rgb * (gFres * 0.45);
        }

        if (isMirror) {
            col = rimTint * (0.45 + gFres * 1.2) + float3(0.08, 0.72, 0.88) * 0.35;
            outAlpha = 1.0;
        } else if (!isFront) {
            col = rimTint * (gFres * 0.55 + thinRim * 0.65);
            outAlpha = saturate(0.03 + gFres * 0.32);
        } else {
            col = envGlint + rimTint * (gFres * 1.05 + thinRim * 1.65) + float3(1.0, 0.98, 0.96) * specTop;
            // Ultra-clear crystal center (0.04 alpha) so the animated wave & bubbles inside stay 100% sharp!
            outAlpha = saturate(0.04 + gFres * 0.72 + thinRim * 0.28 + saturate(specTop * 0.35));
        }
    }

    // Distance atmospheric depth haze (skip for glass & mirror floor)
    if (meshType >= 0.5 && meshType < 10.5) {
        float fog = 1.0 - exp(-distCam * 0.0075);
        float3 fogCol = EvalSkyColor(normalize(i.worldPos - gCamPosTime.xyz), t);
        col = lerp(col, fogCol, saturate(fog));
    }

    // Smooth depth fade for Pass 1a planar floor reflections
    if (isMirror) {
        float reflFade = exp(i.worldPos.y * 0.24);
        col *= reflFade * 0.72;
        outAlpha = 0.0; // non-skin mask
    } else if (meshType >= 0.5 && meshType < 10.5) {
        outAlpha = 0.0; // opaque non-skin geometry writes skinMask = 0.0 into HDR_Scene.a
    }

    return float4(col, outAlpha);
}

// =========================================================================
// PASS 1E: Additive Luminous Bokeh Sparkles
// =========================================================================
struct VSPartOut
{
    float4 clipPos : SV_Position;
    float2 uv      : TEXCOORD0;
    float4 color   : TEXCOORD1;
};

VSPartOut VS_Particles(VSSceneIn v)
{
    VSPartOut o;
    float t = gCamPosTime.w;
    float rad   = v.instPosScale.x;
    float y0    = v.instPosScale.y;
    float ang0  = v.instPosScale.z;
    float sz    = v.instPosScale.w;
    float spd   = v.instRotPhase.x;
    float phase = v.instRotPhase.z;

    float ang = ang0 + t * spd;
    float y   = fmod(y0 + t * (0.28 + 0.35 * v.instExtra.w), 13.5) + 0.25;
    float spiralRad = rad * (0.88 + 0.12 * sin(t * 0.55 + phase));
    float3 center = float3(gStageCenter.x + cos(ang) * spiralRad, y, gStageCenter.z + sin(ang) * spiralRad);

    float3 right = normalize(float3(gViewProj[0][0], gViewProj[1][0], gViewProj[2][0]));
    float3 up    = normalize(float3(gViewProj[0][1], gViewProj[1][1], gViewProj[2][1]));
    float twinkle = 0.50 + 0.50 * sin(t * 5.2 + phase * 3.0);
    float3 wp = center + (right * v.pos.x + up * v.pos.y) * sz * (0.72 + 0.45 * twinkle);

    o.clipPos = mul(float4(wp, 1.0), gViewProj);
    o.uv      = v.uv * 2.0 - 1.0;
    o.color   = float4(v.instColEmiss.rgb * v.instColEmiss.a * twinkle, 1.0);
    return o;
}

float4 PS_Particles(VSPartOut i) : SV_Target
{
    float r2 = dot(i.uv, i.uv);
    if (r2 > 1.0) discard;
    float core = exp(-r2 * 7.5);
    float halo = pow(saturate(1.0 - r2), 2.5) * 0.36;
    return float4(i.color.rgb * (core + halo), 1.0);
}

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
    float3 acc = gTex0.Sample(gLinearClamp, uv).rgb * kWeights[0];
    [unroll]
    for (int k = 1; k < 7; ++k) {
        float2 off = stepUv * kOffsets[k];
        acc += gTex0.Sample(gLinearClamp, uv + off).rgb * kWeights[k];
        acc += gTex0.Sample(gLinearClamp, uv - off).rgb * kWeights[k];
    }
    return float4(acc, 1.0);
}

float4 PS_BloomBlurH(VSFullOut i) : SV_Target { return BlurSeparable(i.uv, float2(1.0, 0.0)); }
float4 PS_BloomBlurV(VSFullOut i) : SV_Target { return BlurSeparable(i.uv, float2(0.0, 1.0)); }

// =========================================================================
// PASS 2A: Separable Screen-Space Subsurface Scattering (SSSS, Jimenez RGB)
// =========================================================================
float LinearizeDepth(float hwDepth)
{
    float zn = max(gPostParams1.y, 0.01);
    float zf = max(gPostParams1.z, 10.0);
    return (zn * zf) / max(zf - hwDepth * (zf - zn), 1e-4);
}

float4 RunSSSS(float2 uv, float2 dir)
{
    float4 center = gTex0.Sample(gLinearClamp, uv);
    float skinMask = center.a;
    if (skinMask <= 0.01 || gPostParams1.x <= 0.001) {
        return center;
    }

    float zC = LinearizeDepth(gTex1.Sample(gLinearClamp, uv).r);
    // Perspective-scaled screen-space scatter radius (silky subsurface on close-ups, zero feature smear!)
    float pxRadius = clamp(gPostParams1.x * (10.5 / max(zC, 1.4)), 1.0, 9.5);
    float2 stepUv  = dir * gResAspect.zw * pxRadius;

    // Jimenez-style separable RGB skin scattering profile (wide warm red, medium green, tight blue)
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
        float4 s = gTex0.Sample(gLinearClamp, suv);
        float zS = LinearizeDepth(gTex1.Sample(gLinearClamp, suv).r);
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
// PASS 2B: Hardware-Depth Bokeh Depth-of-Field + Cut-Safe Camera Motion Blur
// =========================================================================
float4 PS_OpticsDofMotion(VSFullOut i) : SV_Target
{
    float4 center = gTex0.Sample(gLinearClamp, i.uv);
    float hwDepth = gTex1.Sample(gLinearClamp, i.uv).r;
    float zView   = LinearizeDepth(hwDepth);

    // 1. Dynamic Circle-of-Confusion (CoC) anchored to lead Nagi dancer's head/torso
    float focusDist = max(gPostParams0.x, 1.0);
    float aperture  = gPostParams0.y;
    // Focus deadzone keeps Nagi & nearby showcase optics tack-sharp on wide angles, tighter on close-ups!
    float deadzone = lerp(0.55, 3.20, saturate((focusDist - 4.0) / 6.0));
    float deltaZ   = max(abs(zView - focusDist) - deadzone, 0.0);
    float coc      = saturate((deltaZ / max(zView, 0.8)) * aperture * 2.4);
    // Keep foreground slightly gentler than background bokeh
    if (zView < focusDist) coc *= 0.45;

    // 2. Screen-space camera velocity reconstructed from hardware Depth + invViewProj -> prevViewProj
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

    // Bokeh Depth-of-Field golden-angle Vogel disc with bright bokeh highlight preservation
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
            // Subtle hexagonal cinema iris shaping on outer bokeh ring
            float hex = 1.0 + 0.07 * cos(a * 6.0);
            float2 off = float2(cos(a), sin(a)) * (r * hex) * radiusUv;
            float2 suv = clamp(i.uv + off, float2(0.001, 0.001), float2(0.999, 0.999));

            float3 sCol = gTex0.SampleLevel(gLinearClamp, suv, 0.0).rgb;
            float  sZ   = LinearizeDepth(gTex1.SampleLevel(gLinearClamp, suv, 0.0).r);
            // Prevent crisp in-focus foreground dancer from bleeding onto blurred background!
            float bgGate = (zView > focusDist + deadzone) ? smoothstep(focusDist - 0.5, focusDist + 1.5, sZ) : 1.0;
            float luma   = dot(sCol, float3(0.2126, 0.7152, 0.0722));
            float bokehBoost = 1.0 + saturate(luma - 0.85) * 0.55;
            float w = bgGate * bokehBoost;
            acc  += sCol * w;
            wSum += w;
        }
        outCol = acc / max(wSum, 1e-4);
    }

    // Subtle filmic directional camera motion blur
    float vMag = length(vel);
    if (vMag > 0.0008) {
        float3 mbAcc = outCol;
        [unroll]
        for (int m = 1; m <= 5; ++m) {
            float fm = ((float)m / 5.0 - 0.5) * 1.4;
            float2 muv = clamp(i.uv + vel * fm, float2(0.001, 0.001), float2(0.999, 0.999));
            mbAcc += gTex0.Sample(gLinearClamp, muv).rgb;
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
    // Keep high-energy peaks rich in cyan-gold cinematic spectrum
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

    // 1. Wide horizontal anamorphic cyan-blue / warm-gold cinematic streaks (pass 2 widening)
    float3 streak = gTex0.Sample(gLinearClamp, uv).rgb * 0.24;
    static const float kSOff[5] = { 3.5, 8.5, 15.0, 23.0, 33.0 };
    static const float kSW[5]   = { 0.18, 0.14, 0.095, 0.055, 0.028 };
    [unroll]
    for (int k = 0; k < 5; ++k) {
        float2 off = float2(texel.x * kSOff[k], 0.0);
        streak += (gTex0.Sample(gLinearClamp, uv + off).rgb + gTex0.Sample(gLinearClamp, uv - off).rgb) * kSW[k];
    }
    // Signature anamorphic optical coating tint (cool sapphire-cyan edges + warm gold core)
    float3 streakTint = lerp(float3(0.38, 0.84, 1.32), float3(1.18, 0.92, 0.62), saturate(dot(streak, float3(0.3, 0.3, 0.4)) * 0.4));
    float3 flare = streak * streakTint * 0.96;

    // 2. Multi-element reflected chromatic lens ghosts across screen center (1 - uv)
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
            gc.r = gTex0.Sample(gLinearClamp, guv + disp).r;
            gc.g = gTex0.Sample(gLinearClamp, guv).g;
            gc.b = gTex0.Sample(gLinearClamp, guv - disp).b;
            float3 gTint = (g == 0) ? float3(0.35, 0.90, 1.15) :
                           ((g == 1) ? float3(1.10, 0.42, 0.85) :
                           ((g == 2) ? float3(1.15, 0.85, 0.42) : float3(0.45, 0.75, 1.15)));
            ghosts += gc * gTint * vig * 0.24;
        }
    }

    // 3. Annular chromatic lens halo ring
    float2 haloDir = normalize(float2(0.5, 0.5) - flipUv + 1e-5);
    float2 haloUv  = flipUv + haloDir * 0.36;
    float  haloVig = pow(saturate(1.0 - abs(length(haloUv - 0.5) - 0.02) * 2.8), 4.0) * smoothstep(0.55, 0.20, length(uv - 0.5));
    float3 haloCol;
    haloCol.r = gTex0.Sample(gLinearClamp, haloUv + haloDir * 0.012).r;
    haloCol.g = gTex0.Sample(gLinearClamp, haloUv).g;
    haloCol.b = gTex0.Sample(gLinearClamp, haloUv - haloDir * 0.012).b;
    flare += ghosts + haloCol * haloVig * 0.26;

    // 4. Delicate 6-point diagonal starburst glints on ultra-bright specular peaks
    float2 d1 = float2(0.8660, 0.5000) * texel * 3.2;
    float2 d2 = float2(0.8660, -0.5000) * texel * 3.2;
    float3 star = float3(0.0, 0.0, 0.0);
    [unroll]
    for (int s = 1; s <= 4; ++s) {
        float fs = (float)s;
        float sw = 0.14 / fs;
        star += (gTex0.Sample(gLinearClamp, uv + d1 * fs).rgb + gTex0.Sample(gLinearClamp, uv - d1 * fs).rgb +
                 gTex0.Sample(gLinearClamp, uv + d2 * fs).rgb + gTex0.Sample(gLinearClamp, uv - d2 * fs).rgb) * sw;
    }
    flare += star * float3(1.08, 0.94, 0.78) * 0.42;

    return float4(min(flare, 6.0), 1.0);
}

// =========================================================================
// PASS 3: ACES Filmic Tonemap + Chromatic Edge Fringe + Crisp GPU Glass HUD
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

float4 PS_Composite(VSFullOut i) : SV_Target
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
        float2 px = i.uv * gResAspect.xy;
        float2 rel = px - gHudRect.xy;
        float2 sz  = gHudRect.zw;
        if (rel.x >= 0.0 && rel.y >= 0.0 && rel.x < sz.x && rel.y < sz.y) {
            float border = (rel.x < 1.5 || rel.y < 1.5 || rel.x > sz.x - 1.5 || rel.y > sz.y - 1.5) ? 1.0 : 0.0;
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
