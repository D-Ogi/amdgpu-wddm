/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Single-source SM 6.9 Mesh Shader + Amplification Shader pipeline for Nagi Studio.
 * Compiled via DXC to BOTH DXIL SM 6.9 (D3D12 Agility SDK 1.621.0) and
 * Vulkan 1.3 SPIR-V 1.6 (SPV_EXT_mesh_shader).
 */

#ifdef NAGI_SPIRV
#define VK_BIND(b, s) [[vk::binding(b, s)]]
#else
#define VK_BIND(b, s)
#endif

// Exact 48-byte scalar layout matching C++ NagiVertex in both DXIL and SPIR-V std430
struct NagiVertPacked
{
    float px, py, pz;
    float nx, ny, nz;
    float u, v;
    uint  colorRgba;
    uint  joints;
    uint  weights;
    uint  matFlags;
};

// Exact 32-byte layout matching C++ StudioMeshlet in both DXIL and SPIR-V std430
struct StudioMeshletGpu
{
    uint   vertOffset;
    uint   vertCount;
    uint   primOffset;
    uint   primCount;
    float4 bounds; // xyz = rest-pose center, w = radius (conservative for animation)
};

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
    float4 gPostParams0;
    float4 gPostParams1;
};

VK_BIND(5, 0) cbuffer BoneCB : register(b2)
{
    float4 gBoneCols[576]; // 192 joints x 3 columns
    float4 gNagiTransform; // xyz = world pos, w = uniform scale
    float4 gNagiParams;    // x = yaw rad, y = mirrorY (+1 normal, -1 floor reflection), z = rimBoost, w = tintMix
    float4 gMeshParams;    // x = meshletCount, y = meshletView (0/1), z = 0, w = 0
    float4 gBoundsOffset;  // xyz = pelvis delta (model space), w = extra culling radius
};

VK_BIND(2, 0) Texture2D<float4>                  gTex0         : register(t0);
VK_BIND(4, 0) SamplerState                       gLinearClamp  : register(s0);
VK_BIND(6, 0) StructuredBuffer<NagiVertPacked>   gNagiVerts    : register(t2);
VK_BIND(7, 0) StructuredBuffer<StudioMeshletGpu> gMeshlets     : register(t3);
VK_BIND(8, 0) StructuredBuffer<uint>             gMeshletVerts : register(t4);
VK_BIND(9, 0) StructuredBuffer<uint>             gMeshletPrims : register(t5);

// ---- Utility math & studio lighting helpers (exact parity with shaders.hlsl) ----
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

uint4 UnpackUint4(uint v)
{
    return uint4(v & 0xFFu, (v >> 8u) & 0xFFu, (v >> 16u) & 0xFFu, (v >> 24u) & 0xFFu);
}

float4 UnpackUnorm4(uint v)
{
    return float4(UnpackUint4(v)) * (1.0 / 255.0);
}

float3 EvalSkyColor(float3 rd, float t)
{
    rd = normalize(rd);
    float horizon = saturate(1.0 - abs(rd.y));
    float upMask  = saturate(rd.y);

    float3 zenith = float3(0.004, 0.007, 0.024);
    float3 midSky = float3(0.010, 0.022, 0.058);
    float3 horCol = float3(0.036, 0.058, 0.125);
    float3 col = lerp(zenith, midSky, pow(horizon, 1.7));
    col = lerp(col, horCol, pow(horizon, 4.5));

    if (rd.y > -0.05) {
        float2 skyUv = rd.xz / (max(rd.y, 0.05) + 0.35);
        float n1 = Fbm(skyUv * 1.15 + float2(t * 0.055, -t * 0.032));
        float n2 = Fbm(skyUv * 2.25 - float2(t * 0.045, t * 0.065) + n1 * 1.4);
        float ribbon = smoothstep(0.50, 0.86, n2) * smoothstep(-0.02, 0.25, rd.y) * (1.0 - 0.55 * upMask);
        float3 aurCyan = float3(0.04, 0.86, 0.92);
        float3 aurMag  = float3(0.92, 0.16, 0.64);
        float3 aurCol  = lerp(aurCyan, aurMag, smoothstep(0.32, 0.72, n1));
        col += aurCol * ribbon * 0.42;

        float2 starCell = floor(skyUv * 125.0);
        float st = Hash21(starCell);
        if (st > 0.992) {
            float tw = 0.55 + 0.45 * sin(t * 3.5 + st * 420.0);
            col += float3(0.85, 0.94, 1.0) * tw * smoothstep(0.08, 0.35, rd.y) * 1.15;
        }
    }

    float3 coreDir = normalize(gCorePosPower.xyz - gCamPosTime.xyz);
    float sunDot = saturate(dot(rd, coreDir));
    float rays = 0.65 + 0.35 * sin(atan2(rd.y - coreDir.y, rd.x - coreDir.x) * 10.0 + t * 0.7);
    col += float3(0.08, 0.65, 0.98) * pow(sunDot, 18.0) * (0.20 + 0.20 * rays);
    col += float3(0.95, 0.25, 0.65) * pow(sunDot, 48.0) * 0.28;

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

// =========================================================================
// STAGE 1: SM 6.9 Amplification / Task Shader (GPU Frustum Culling + WaveOps)
// =========================================================================
struct Payload
{
    uint meshletIndices[32];
};

groupshared Payload s_Payload;

bool SphereInFrustum(float3 center, float radius)
{
    // Extract 6 Gribb-Hartmann planes for row-vector mul(float4(wp, 1.0), gViewProj)
    float4 c0 = float4(gViewProj[0][0], gViewProj[1][0], gViewProj[2][0], gViewProj[3][0]);
    float4 c1 = float4(gViewProj[0][1], gViewProj[1][1], gViewProj[2][1], gViewProj[3][1]);
    float4 c2 = float4(gViewProj[0][2], gViewProj[1][2], gViewProj[2][2], gViewProj[3][2]);
    float4 c3 = float4(gViewProj[0][3], gViewProj[1][3], gViewProj[2][3], gViewProj[3][3]);

    float4 planes[6];
    planes[0] = c3 + c0; // Left   (clip.x >= -clip.w)
    planes[1] = c3 - c0; // Right  (clip.x <=  clip.w)
    planes[2] = c3 + c1; // Bottom (clip.y >= -clip.w)
    planes[3] = c3 - c1; // Top    (clip.y <=  clip.w)
    planes[4] = c2;      // Near   (clip.z >=  0)
    planes[5] = c3 - c2; // Far    (clip.z <=  clip.w)

    float4 p4 = float4(center, 1.0);
    [unroll]
    for (int i = 0; i < 6; ++i) {
        float4 pl = planes[i];
        float invLen = rsqrt(max(dot(pl.xyz, pl.xyz), 1e-12));
        if (dot(p4, pl) * invLen < -radius) {
            return false;
        }
    }
    return true;
}

[numthreads(32, 1, 1)]
void AS_Nagi(uint gtid : SV_GroupThreadID, uint gid : SV_GroupID)
{
    uint meshletCount = (uint)gMeshParams.x;
    uint mId = gtid + gid * 32u;
    bool visible = false;

    if (mId < meshletCount) {
        StudioMeshletGpu ml = gMeshlets[mId];
        float3x3 ry = RotY(gNagiParams.x);
        float3 center = mul(ml.bounds.xyz + gBoundsOffset.xyz, ry) * gNagiTransform.w + gNagiTransform.xyz;
        if (gNagiParams.y < 0.0) {
            center.y = -center.y;
        }
        // Conservative world-space radius with animation & 360-deg spin margin so limbs never pop
        float radius = (ml.bounds.w + gBoundsOffset.w) * abs(gNagiTransform.w) + 0.55;
        visible = SphereInFrustum(center, radius);
    }

    uint dst = WavePrefixCountBits(visible);
    uint visibleCount = WaveActiveCountBits(visible);
    if (visible) {
        s_Payload.meshletIndices[dst] = mId;
    }

    DispatchMesh(visibleCount, 1u, 1u, s_Payload);
}

// =========================================================================
// STAGE 2: SM 6.9 Mesh Shader (64 Verts, 126 Prims, GPU 4-Bone Skinning)
// =========================================================================
struct VSNagiOut
{
    float4               clipPos   : SV_Position;
    float3               worldPos  : TEXCOORD0;
    float3               normal    : TEXCOORD1;
    float2               uv        : TEXCOORD2;
    float4               color     : TEXCOORD3;
    float4               matInfo   : TEXCOORD4;
    nointerpolation uint meshletId : TEXCOORD5;
};

[outputtopology("triangle")]
[numthreads(64, 1, 1)]
void MS_Nagi(
    in payload Payload pay,
    uint gid  : SV_GroupID,
    uint gtid : SV_GroupThreadID,
    out vertices VSNagiOut verts[64],
    out indices  uint3     tris[126])
{
    uint meshletId = pay.meshletIndices[gid];
    StudioMeshletGpu ml = gMeshlets[meshletId];
    SetMeshOutputCounts(ml.vertCount, ml.primCount);

    if (gtid < ml.vertCount) {
        uint vIdx = gMeshletVerts[ml.vertOffset + gtid];
        NagiVertPacked v = gNagiVerts[vIdx];

        float3 pos = float3(v.px, v.py, v.pz);
        float3 nrm = float3(v.nx, v.ny, v.nz);
        uint4  j   = UnpackUint4(v.joints);
        float4 w   = UnpackUnorm4(v.weights);
        float4 col = UnpackUnorm4(v.colorRgba);
        uint4  mf  = UnpackUint4(v.matFlags);

        float3 sp, sn;
        SkinVertex(pos, nrm, j, w, sp, sn);

        float3x3 ry = RotY(gNagiParams.x);
        float3 wp = mul(sp, ry) * gNagiTransform.w + gNagiTransform.xyz;
        float3 wn = normalize(mul(sn, ry));

        if (gNagiParams.y < 0.0) {
            wp.y = -wp.y;
            wn.y = -wn.y;
        }

        VSNagiOut o;
        o.worldPos  = wp;
        o.normal    = wn;
        o.uv        = float2(v.u, v.v);
        o.color     = col;
        o.matInfo   = float4((float)mf.x, (float)mf.y / 255.0, (float)mf.z / 255.0, gNagiParams.y);
        o.clipPos   = mul(float4(wp, 1.0), gViewProj);
        o.meshletId = meshletId;
        verts[gtid] = o;
    }

    for (uint p = gtid; p < ml.primCount; p += 64u) {
        uint pk = gMeshletPrims[ml.primOffset + p];
        tris[p] = uint3(pk & 0xFFu, (pk >> 8u) & 0xFFu, (pk >> 16u) & 0xFFu);
    }
}

// =========================================================================
// STAGE 3: SM 6.9 Pixel Shader (Studio Lighting + Optional Meshlet View)
// =========================================================================
float3 MeshletPastelColor(uint id)
{
    uint h = id * 747796405u + 2891336453u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    h = (h >> 22u) ^ h;
    float3 c = float3(
        (float)(h & 0xFFu),
        (float)((h >> 8u) & 0xFFu),
        (float)((h >> 16u) & 0xFFu)
    ) * (1.0 / 255.0);
    return 0.28 + 0.72 * c;
}

// Native FP16 GGX microfacet specular for Dual-Lobe Skin BRDF (SM 6.9 -enable-16bit-types)
float16_t EvalGgxSpec16(float16_t ndh, float16_t ndl, float16_t ndv, float16_t rough)
{
    float16_t a  = max(rough * rough, (float16_t)0.016);
    float16_t a2 = a * a;
    float16_t d  = ndh * ndh * (a2 - (float16_t)1.0) + (float16_t)1.0;
    float16_t D  = a2 / max((float16_t)3.14159 * d * d, (float16_t)1e-4);
    float16_t k  = (rough + (float16_t)1.0);
    k = (k * k) * (float16_t)0.125;
    float16_t G  = (ndl / (ndl * ((float16_t)1.0 - k) + k)) * (ndv / (ndv * ((float16_t)1.0 - k) + k));
    return (D * G) / max((float16_t)4.0 * ndl * ndv, (float16_t)0.04);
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

float4 PS_Nagi_SM69(VSNagiOut i, bool isFront : SV_IsFrontFace) : SV_Target
{
    // Clip reflection strictly below floor
    if (i.matInfo.w < 0.0 && i.worldPos.y > 0.02) discard;

    float4 tex = gTex0.Sample(gLinearClamp, i.uv);
    float surfType = i.matInfo.x;
    if (surfType > 4.5 && tex.a < 0.35) discard; // crisp lace/lining alpha cutout

    // Convert sRGB atlas albedo to linear HDR
    float3 albedo = pow(max(tex.rgb * i.color.rgb, 0.001), 2.2);
    float rough   = saturate(i.matInfo.y);
    float metal   = saturate(i.matInfo.z);

    float3 N = normalize(i.normal);
    if (!isFront) N = -N;

    // SM 6.6+ Quad Ops (QuadReadAcrossX / QuadReadAcrossY) for real quad-space normal variance specular AA!
    // Eliminates specular shimmering on skin micro-pores AND the white sequined dress!
    float3 qDx = N - QuadReadAcrossX(N);
    float3 qDy = N - QuadReadAcrossY(N);
    float16_t quadRoughAA = (float16_t)saturate(sqrt(dot(qDx, qDx) + dot(qDy, qDy)) * 0.55);

    float3 V = normalize(gCamPosTime.xyz - i.worldPos);
    float distCam = length(gCamPosTime.xyz - i.worldPos);
    if (surfType > 0.5 && surfType < 1.5) {
        N = PerturbSkinMicroPores(N, i.uv, distCam);
    }

    float16_t ndv = (float16_t)saturate(dot(N, V));
    float16_t fresnel = (float16_t)pow(max(1.0 - (float)ndv, 0.0), 3.2);
    float t = gCamPosTime.w;

    // Warm golden volumetric key from upper-right + soft studio front fill + cyan/magenta rim
    float3 keyDir  = normalize(float3(0.55, 0.72, 0.42));
    float3 fillDir = normalize(float3(-0.55, 0.32, 0.76));
    float3 rimDir  = normalize(float3(0.25, 0.55, -0.80));

    float16_t keyNdl  = (float16_t)dot(N, keyDir);
    float16_t fillNdl = (float16_t)saturate(dot(N, fillDir));
    float16_t rimNdl  = (float16_t)saturate(dot(N, rimDir));

    float16_t3 alb16   = (float16_t3)albedo;
    float16_t3 keyCol  = float16_t3(1.12h, 1.00h, 0.86h) * 0.78h;
    float16_t3 fillCol = float16_t3(0.34h, 0.46h, 0.72h) * 0.34h;
    float16_t3 ambCol  = lerp(float16_t3(0.04h, 0.05h, 0.10h), float16_t3(0.11h, 0.13h, 0.20h), (float16_t)(N.y * 0.5 + 0.5));

    float16_t3 col16 = alb16 * (ambCol + fillCol * fillNdl);

    if (surfType > 0.5 && surfType < 1.5) {
        // 1: SM 6.9 Native FP16 Studio Skin — Subsurface Wrap + Dual-Lobe GGX Specular + Micro-Pores + Peach-Fuzz!
        float16_t wrap = saturate((keyNdl + 0.42h) / 1.42h);
        float16_t sss  = (float16_t)pow(saturate(1.0 - abs((float)keyNdl)), 2.4) * 0.26h;
        col16 += alb16 * keyCol * wrap + float16_t3(0.96h, 0.36h, 0.24h) * alb16 * sss;

        // Dual-Lobe GGX Specular in native FP16 (tight sebum lobe r~0.24 w=0.35 + broad epidermis lobe r~0.58 w=0.65)
        float16_t ndlKey = saturate(keyNdl);
        float3 Hk = normalize(keyDir + V);
        float16_t ndhK = (float16_t)saturate(dot(N, Hk));
        float16_t r1 = max(0.24h, quadRoughAA);
        float16_t r2 = max(0.58h, quadRoughAA);
        float16_t specDual = (0.35h * EvalGgxSpec16(ndhK, ndlKey, ndv, r1) + 0.65h * EvalGgxSpec16(ndhK, ndlKey, ndv, r2)) * ndlKey;
        float16_t Fskin = 0.028h + 0.972h * (float16_t)pow(saturate(1.0 - dot(Hk, V)), 5.0);
        col16 += float16_t3(1.08h, 0.98h, 0.88h) * (specDual * Fskin * 0.82h);

        // Secondary volumetric golden arch specular + backlit Charlie/Velvet Peach-Fuzz grazing sheen!
        float3 Lvol = normalize(gVolLightDirPos.xyz - i.worldPos);
        float3 Hv = normalize(Lvol + V);
        float16_t ndlV = (float16_t)saturate(dot(N, Lvol));
        float16_t ndhV = (float16_t)saturate(dot(N, Hv));
        float16_t specVol = (0.35h * EvalGgxSpec16(ndhV, ndlV, ndv, r1) + 0.65h * EvalGgxSpec16(ndhV, ndlV, ndv, r2)) * ndlV;
        col16 += float16_t3(1.05h, 0.86h, 0.58h) * (specVol * Fskin * 0.45h);

        float16_t peachFuzz = (float16_t)pow(max(1.0 - (float)ndv, 0.0), 3.8) * (0.45h + 0.55h * (float16_t)saturate(dot(N, Lvol) * 0.5 + 0.5));
        float16_t3 fuzzCol  = lerp(float16_t3(0.88h, 0.80h, 0.96h), float16_t3(1.05h, 0.82h, 0.58h), (float16_t)saturate(N.x * 0.5 + 0.5));
        col16 += fuzzCol * (peachFuzz * 0.36h);
    } else if (surfType > 1.5 && surfType < 2.5) {
        // 2: Honey-blonde Hair with dual-band anisotropic silk sheen
        float16_t wrap = saturate((keyNdl + 0.28h) / 1.28h);
        float3 H = normalize(keyDir + V);
        float3 T = normalize(cross(N, float3(1.0, 0.0, 0.0)) + float3(0.0, 0.001, 0.0));
        float th = dot(T, H);
        float sinTH = sqrt(saturate(1.0 - th * th));
        float16_t spec1 = (float16_t)(pow(sinTH, 28.0) * 0.40);
        float16_t spec2 = (float16_t)(pow(sinTH, 88.0) * 0.68);
        col16 += alb16 * keyCol * wrap + (alb16 * 1.25h + float16_t3(0.28h, 0.22h, 0.12h)) * (spec1 + spec2);
    } else if (surfType > 2.5 && surfType < 3.5) {
        // 3: Cornea / Eyes / Enamel
        col16 += alb16 * keyCol * saturate(keyNdl * 0.6h + 0.4h);
        float3 H1 = normalize(keyDir + V);
        float3 H2 = normalize(fillDir + V);
        col16 += float16_t3(1.5h, 1.5h, 1.6h) * (float16_t)pow(saturate(dot(N, H1)), 180.0);
        col16 += float16_t3(0.35h, 1.1h, 1.4h) * (float16_t)pow(saturate(dot(N, H2)), 90.0);
    } else if (surfType > 3.5 && surfType < 4.5) {
        // 4: Metallic Gold / Silver / Crystal Jewelry
        float3 R = reflect(-V, N);
        float16_t3 env = (float16_t3)EvalSkyColor(R, t);
        float3 H = normalize(keyDir + V);
        col16 = env * (alb16 * 0.9h + 0.25h) + alb16 * keyCol * saturate(keyNdl) * 0.45h
              + alb16 * 1.8h * (float16_t)pow(saturate(dot(N, H)), 140.0);
    } else {
        // 0 / 5: Sparkling White Sequin Dress, Lace, Sandals (QuadReadAcrossX/Y Specular AA!)
        float16_t wrap = saturate((keyNdl + 0.18h) / 1.18h);
        float3 H = normalize(keyDir + V);
        float16_t sheen = (float16_t)pow(max(1.0 - (float)ndv, 0.0), 3.2) * 0.24h;
        float dressExp = lerp(60.0, 18.0, (float)quadRoughAA);
        col16 += alb16 * keyCol * wrap + float16_t3(0.85h, 0.90h, 1.00h) * ((float16_t)(pow(saturate(dot(N, H)), dressExp) * 0.24) + sheen);
    }

    float3 col = (float3)col16;

    // Subtle stage lights + warm golden volumetric rim & neon floor bounce
    col += EvaluatePointLights(i.worldPos, N, V, albedo, metal, rough) * 0.18;
    float3 rimTint = lerp(float3(0.12, 0.88, 1.00), float3(1.00, 0.72, 0.42), saturate(N.x * 0.5 + 0.5));
    col += rimTint * (float)fresnel * (0.28 + 0.48 * (float)rimNdl) * gNagiParams.z;
    float upBounce = saturate(-N.y * 0.6 + 0.35) * exp(-abs(i.worldPos.y) * 0.45);
    col += albedo * lerp(float3(1.0, 0.20, 0.64), float3(0.08, 0.90, 1.0), saturate(N.x * 0.5 + 0.5)) * upBounce * 0.18;

    if (gNagiParams.w > 0.01) {
        col = lerp(col, col * float3(0.94, 0.97, 1.04) + rimTint * 0.06, gNagiParams.w);
    }

    // Per-meshlet diagnostic visualization (--meshlet-view / M key)
    if (gMeshParams.y > 0.5) {
        float3 mCol = MeshletPastelColor(i.meshletId);
        float mShade = saturate((float)keyNdl * 0.55 + 0.45) + (float)fresnel * 0.32;
        col = lerp(col, mCol * mShade * 1.12, 0.80);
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
