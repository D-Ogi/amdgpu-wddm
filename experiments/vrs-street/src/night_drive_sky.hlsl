/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// =========================================================================
// NAGI NIGHT DRIVE — Deep Velvet Coastal Midnight Sky, Vivid Aurora & Stars
// =========================================================================
float3 EvalSkyColor(float3 rd, float t)
{
    rd = normalize(rd);
    float horizon = saturate(1.0 - abs(rd.y));
    float upMask  = saturate(rd.y);

    // True Nagi deep pitch-velvet obsidian midnight sky so neon arches, bridge & taillights pop dramatically!
    float3 zenith = float3(0.001, 0.002, 0.008);
    float3 midSky = float3(0.003, 0.007, 0.022);
    float3 horCol = float3(0.012, 0.022, 0.052);
    float3 col = lerp(zenith, midSky, pow(horizon, 2.0));
    col = lerp(col, horCol, pow(horizon, 5.2));

    // Rich subtle coastal city horizon haze (warm-magenta left city glow + cool teal bay mist on right)
    float landGlow = smoothstep(0.35, -0.55, rd.x) * pow(horizon, 6.2);
    float bayGlow  = smoothstep(-0.15, 0.60, rd.x) * pow(horizon, 6.8);
    col += float3(0.16, 0.04, 0.14) * landGlow * 0.34;
    col += float3(0.20, 0.12, 0.05) * landGlow * 0.22;
    col += float3(0.03, 0.18, 0.28) * bayGlow  * 0.36;

    if (rd.y > -0.05) {
        float2 skyUv = rd.xz / (max(rd.y, 0.06) + 0.30);

        // Signature Nagi Electric-Cyan & Hot-Magenta midnight aurora silk ribbons sweeping above the bay & bridge!
        float n1 = Fbm(skyUv * 1.15 + float2(t * 0.015, -t * 0.010));
        float n2 = Fbm(skyUv * 2.15 - float2(t * 0.016,  t * 0.020) + n1 * 1.35);
        float curtain = smoothstep(0.42, 0.84, n2) * smoothstep(0.05, 0.26, rd.y) * smoothstep(0.72, 0.24, rd.y);
        float3 aurCol = lerp(float3(0.04, 0.88, 1.00), float3(1.00, 0.16, 0.62), smoothstep(0.35, 0.72, n1));
        col += aurCol * curtain * 0.38;

        // Subtle dark moody midnight cloud wisps catching cyan/magenta underglow
        float cloud = smoothstep(0.48, 0.80, Fbm(skyUv * 1.9 + float2(0.8, -0.4)));
        float cloudMask = smoothstep(0.02, 0.16, rd.y) * smoothstep(0.45, 0.12, rd.y);
        float3 cloudLit = lerp(float3(0.015, 0.065, 0.135), float3(0.16, 0.06, 0.12), smoothstep(0.20, -0.45, rd.x));
        col += cloudLit * cloud * cloudMask * 0.32;

        // Fine realistic starfield: two scales, strong power-law brightness, crisp celestial white / pale blue-white (zero neon confetti!)
        float skyFade = smoothstep(0.06, 0.22, rd.y);
        {
            // Octave 1: sparse crisp hero pinpoint stars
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
            // Octave 2: dense faint microscopic star dust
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

    // Subtle cool moonlit glow high behind the seaward suspension bridge
    float3 moonDir = normalize(gVolLightDirPos.xyz - gCamPosTime.xyz);
    float mDot = saturate(dot(rd, moonDir));
    col += float3(0.06, 0.36, 0.56) * pow(mDot, 10.0) * 0.18;
    col += float3(0.65, 0.85, 1.00) * pow(mDot, 64.0) * 0.26;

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
