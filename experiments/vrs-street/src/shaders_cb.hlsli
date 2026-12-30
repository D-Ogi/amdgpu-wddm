/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Shared constant buffers, motion structs, and frozen resource bindings
 * for the unified benchmark (Concert + World S1..S6 + Post/Display).
 *
 * FrameCB is exact 1024 bytes:
 *   Offsets   0.. 640: byte-for-byte identical to Concert FrameCB
 *                      (gHeroWaterSphere at 512, gPostParams1 at 624..640).
 *   Offsets 640..1024: World lighting, drive materials, display params,
 *                      motion buffer metadata, shadow params, world extras.
 */

#ifndef NAGI_SHADERS_CB_HLSLI
#define NAGI_SHADERS_CB_HLSLI

#ifdef NAGI_SPIRV
#define VK_BIND(b, s) [[vk::binding(b, s)]]
#else
#define VK_BIND(b, s)
#endif

#include "wheel_pose.h"
#include "wheel_history.h"

VK_BIND(0, 0) cbuffer FrameCB : register(b0)
{
    row_major float4x4 gViewProj;         //   0.. 64
    row_major float4x4 gInvViewProj;      //  64..128
    float4 gCamPosTime;                   // 128..144  xyz = camera world pos, w = time
    float4 gResAspect;                    // 144..160  x = w, y = h, z = 1/w, w = 1/h
    float4 gCorePosPower;                 // 160..176  xyz = golden arch center, w = pulse
    float4 gLightPos[4];                  // 176..240  xyz = stage light pos, w = radius
    float4 gLightColor[4];                // 240..304  rgb = HDR color, w = intensity
    float4 gBloomParams;                  // 304..320  x = threshold, y = intensity, z = blurScale, w = chromatic
    float4 gDancerPos[3];                 // 320..368  xyz = live dancer pelvis world pos, w = scale (0 = inactive)
    float4 gStageParams;                  // 368..384  x = preset (0..3), y = studioActive, z = volIntensity, w = dancerCount / driveDist
    float4 gHeroChromeSphere;             // 384..400  xyz = chrome sphere center, w = radius
    float4 gHeroSatinSphere;              // 400..416  xyz = satin sphere center, w = radius
    float4 gHeroGlassCube;                // 416..432  xyz = glass cube center, w = halfSize
    float4 gHeroGlassRot;                 // 432..448  x = cos(yaw), y = sin(yaw), z = yaw, w = bevelRatio
    float4 gHeroRoseTorus;                // 448..464  xyz = rose-gold torus center, w = majorR
    float4 gHeroTorusParams;              // 464..480  x = cos(yaw), y = sin(yaw), z = minorR, w = yaw
    float4 gVolLightDirPos;               // 480..496  xyz = upper-right volumetric light origin, w = beamStrength
    float4 gStageCenter;                  // 496..512  xyz = stage floor ring center / hero car pos, w = ringPulse / hero yaw
    float4 gHeroWaterSphere;              // 512..528  xyz = floating glass water sphere center, w = radius
    float4 gCubePassParams;               // 528..544  x = isCubemapPass (0/1), y = cubemapActive (0/1), z = faceIdx, w = facePair
    row_major float4x4 gPrevViewProj;     // 544..608  previous frame viewProj for camera/radial motion blur
    float4 gPostParams0;                  // 608..624  x = focusDist, y = dofAperture, z = motionBlurStrength, w = anamorphicStrength
    float4 gPostParams1;                  // 624..640  x = ssssWidth, y = nearZ, z = farZ, w = presetQuality (0..3)
    float4 gTrafficOptions;               // 640..656  x = shadows, y = lamps, z = asphalt, w = night lighting
    float4 gSun;                          // 656..672  StreetLight.sun: xyz = unit direction, w = strength
    float4 gSkyLight;                     // 672..688  StreetLight.zenith: rgb = sky tint, w = cloud cover
    float4 gHaze;                         // 688..704  StreetLight.air: rgb = horizon colour, w = extinction per metre
    float4 gSurface;                      // 704..720  StreetLight.surface: x = exposure, y = neon gain, z = office gain, w = wet fraction
    float4 gDriveMaterials;               // 720..736  x = glass, y = car finish, z = beads, w = steel and concrete
    float4 gDisplayParams;                // 736..752  x = displayMode (0=SDR), y = paperWhiteNits, z = maxNits, w = sceneKind (0=Concert, 1..6=World)
    float4 gMotionParams;                 // 752..768  x = motionCount, y = heroCarIndex, z = flags, w = 0
    float4 gShadowParams[4];              // 768..832  shadow light viewProj rows or cascade parameters
    float4 gWorldExtra[12];               // 832..1024 reserved world scene parameters (total 1024 B)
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
    float4 gMeshParams;    // x = meshletCount, y = meshletView (0/1), z = 0, w = 0
    float4 gBoundsOffset;  // xyz = pelvis delta (model space), w = extra culling radius
};

// Frozen SRV & Sampler table (set 0, bindings 0..19, zero conflicts)
VK_BIND(2, 0)  Texture2D<float4>            gTex0         : register(t0);  // VS + PS
VK_BIND(3, 0)  Texture2D<float4>            gTex1         : register(t1);  // PS
VK_BIND(6, 0)  TextureCube<float4>          gEnvCube      : register(t2);  // PS
VK_BIND(7, 0)  Texture2D<float4>            gTex2         : register(t3);  // PS
VK_BIND(8, 0)  StructuredBuffer<MotionPair> gMotion       : register(t4);  // VS + PS (stride 352 B)
VK_BIND(11, 0) Texture2DArray<float>        gShadowMap    : register(t5);  // PS
VK_BIND(12, 0) Texture2DArray<float4>       gMatBase      : register(t6);  // PS + PS_Shadow
VK_BIND(13, 0) Texture2DArray<float4>       gMatNormal    : register(t7);  // PS
VK_BIND(14, 0) Texture2DArray<float4>       gMatRough     : register(t8);  // PS
VK_BIND(15, 0) Texture2DArray<float4>       gRoomWindows  : register(t9);  // PS
VK_BIND(16, 0) TextureCube<float4>          gSky          : register(t10); // PS (sampled with gLinearClamp s0)
VK_BIND(17, 0) Texture2D<float>             gDepthAo      : register(t11); // PS
VK_BIND(18, 0) Texture2D<float4>            gScreenRefl   : register(t12); // PS
VK_BIND(20, 0) Texture2D<float4> gFoliageAtlas : register(t14);
VK_BIND(19, 0) StructuredBuffer<float4>     gMaterialInfo : register(t13); // PS + PS_Shadow (xy=1/m, z=metallic, w=alphaCutoff)

VK_BIND(4, 0)  SamplerState                 gLinearClamp  : register(s0);  // VS + PS
VK_BIND(9, 0)  SamplerState                 gAnisoWrap    : register(s1);  // PS + PS_Shadow
VK_BIND(10, 0) SamplerComparisonState       gShadowCmp    : register(s2);  // PS

struct VSFullOut
{
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

#endif
