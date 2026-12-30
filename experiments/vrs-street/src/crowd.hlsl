/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Shaders of the CPU-limited segments (concert audience). They are cheap on purpose: the GPU must wait for the CPU.
 * DXBC SM 5.0 for D3D11 and D3D12, SPIR-V through glslc for Vulkan. Alpha 0 = no skin for the scattering pass.
 */

#ifdef NAGI_SPIRV
#define VK_BIND(b, s) [[vk::binding(b, s)]]
#else
#define VK_BIND(b, s)
#endif

VK_BIND(0, 0) cbuffer CrowdView : register(b0)
{
    row_major float4x4 gViewProj;
    row_major float4x4 gLightViewProj;
    float4 gCamPosTime;
    float4 gLightPos[4];   // xyz, w = range
    float4 gLightColor[4]; // rgb, w = intensity
    float4 gSunDir;        // xyz = direction to the shadow light, w = depth bias
};

VK_BIND(1, 0) cbuffer CrowdDraw : register(b1)
{
    float4 gWorld[3];
    float4 gColor;         // rgb, w = glow
    float4 gParams;        // x = uv scale, yzw = light of the person's own light stick
};

VK_BIND(2, 0) Texture2D<float>  gShadow     : register(t2);
VK_BIND(3, 0) SamplerState      gLinearWrap : register(s0);
VK_BIND(0, 1) Texture2D<float4> gAlbedo     : register(t0);
VK_BIND(1, 1) Texture2D<float4> gDetail     : register(t1);

struct VSCrowdOut
{
    float4 clipPos  : SV_Position;
    float3 worldPos : TEXCOORD0;
    float3 normal   : TEXCOORD1;
    float2 uv       : TEXCOORD2;
};

float3 ToWorld(float4 p)
{
    return float3(dot(p, gWorld[0]), dot(p, gWorld[1]), dot(p, gWorld[2]));
}

VSCrowdOut VS_Crowd(float3 pos : POSITION, float3 normal : NORMAL, float2 uv : TEXCOORD0)
{
    VSCrowdOut o;
    o.worldPos = ToWorld(float4(pos, 1.0));
    o.normal   = ToWorld(float4(normal, 0.0));
    o.uv       = uv * gParams.x;
    o.clipPos  = mul(float4(o.worldPos, 1.0), gViewProj);
    return o;
}

float4 VS_CrowdShadow(float3 pos : POSITION) : SV_Position
{
    return mul(float4(ToWorld(float4(pos, 1.0)), 1.0), gLightViewProj);
}

float SunVisibility(float3 worldPos)
{
    float4 p = mul(float4(worldPos, 1.0), gLightViewProj);
    float2 uv = float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5);
    if (any(uv <= 0.001) || any(uv >= 0.999) || p.z >= 1.0) return 1.0;
    float2 texel = uv * 2048.0 - 0.5;
    int2 base = int2(floor(texel));
    float2 f = frac(texel);
    float z = p.z - gSunDir.w;
    float a = (gShadow.Load(int3(base, 0)) >= z) ? 1.0 : 0.0;
    float b = (gShadow.Load(int3(base + int2(1, 0), 0)) >= z) ? 1.0 : 0.0;
    float c = (gShadow.Load(int3(base + int2(0, 1), 0)) >= z) ? 1.0 : 0.0;
    float d = (gShadow.Load(int3(base + int2(1, 1), 0)) >= z) ? 1.0 : 0.0;
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

float3 Shade(VSCrowdOut i, float3 albedo, float wrap, float gloss)
{
    float3 n = normalize(i.normal);
    float3 v = normalize(gCamPosTime.xyz - i.worldPos);

    // Night sky from above, stage light from the front, the own light stick from the hand
    float3 light = lerp(float3(0.010, 0.012, 0.026), float3(0.030, 0.040, 0.085), n.y * 0.5 + 0.5);
    light += gParams.yzw * (0.55 + 0.45 * n.y);
    light += float3(0.24, 0.28, 0.50) * saturate(dot(n, gSunDir.xyz)) * SunVisibility(i.worldPos);

    float3 spec = 0.0;
    [unroll] for (int k = 0; k < 4; ++k) {
        float3 l = gLightPos[k].xyz - i.worldPos;
        float dist2 = dot(l, l);
        l *= rsqrt(max(dist2, 1e-4));
        float range2 = gLightPos[k].w * gLightPos[k].w;
        float atten = saturate(1.0 - dist2 / range2);
        atten *= atten * gLightColor[k].w;
        light += gLightColor[k].rgb * atten * saturate((dot(n, l) + wrap) / (1.0 + wrap));
        spec  += gLightColor[k].rgb * atten * pow(saturate(dot(n, normalize(l + v))), 24.0) * gloss;
    }
    float rim = pow(1.0 - saturate(dot(n, v)), 3.0);
    return albedo * light + spec + rim * gParams.yzw * 0.6;
}

float4 PS_CrowdCloth(VSCrowdOut i) : SV_Target
{
    float3 albedo = gAlbedo.Sample(gLinearWrap, i.uv).rgb * gColor.rgb;
    albedo *= 0.75 + 0.5 * gDetail.Sample(gLinearWrap, i.uv * 4.0).r;
    return float4(Shade(i, albedo, 0.25, 0.06), 0.0);
}

float4 PS_CrowdSkin(VSCrowdOut i) : SV_Target
{
    float3 albedo = gColor.rgb * (0.90 + 0.10 * gAlbedo.Sample(gLinearWrap, i.uv).g);
    albedo *= 0.95 + 0.10 * gDetail.Sample(gLinearWrap, i.uv).r;
    return float4(Shade(i, albedo, 0.45, 0.12), 0.0);
}

float4 PS_CrowdStage(VSCrowdOut i) : SV_Target
{
    float2 uv = (abs(normalize(i.normal).y) > 0.5) ? i.worldPos.xz * 0.12 : i.uv;
    float3 albedo = gColor.rgb * (0.70 + 0.30 * gAlbedo.Sample(gLinearWrap, uv).rgb);
    albedo *= 0.80 + 0.40 * gDetail.Sample(gLinearWrap, uv * 3.0).r;
    return float4(Shade(i, albedo, 0.0, 0.35), 0.0);
}

float4 PS_CrowdGlow(VSCrowdOut i) : SV_Target
{
    float3 c = gColor.rgb * gColor.w;
    c *= 0.80 + 0.40 * gAlbedo.Sample(gLinearWrap, i.uv).r;
    c += 0.25 * gColor.w * gDetail.Sample(gLinearWrap, i.uv).r * saturate(dot(normalize(i.normal), normalize(gCamPosTime.xyz - i.worldPos)));
    return float4(c, 0.0);
}
