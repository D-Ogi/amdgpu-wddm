/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// =========================================================================
// PASS 1A/1B/1C/1E: NAGI NIGHT DRIVE — Iteration 2 High-Contrast Masterpiece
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

// Keep the finite road grid in camera space. The same two periodic
// waves place the CPU instances and bend the road and the barriers.
float DriveCenter(float z) {
    return 16.0 * sin(z * 0.01178097245) + 4.5 * sin(z * 0.02748893572);
}

VSSceneOut VS_Scene(VSSceneIn v)
{
    VSSceneOut o;
    bool isMirror = (v.instExtra.x < -0.5);
    float meshType = isMirror ? (-v.instExtra.x - 100.0) : v.instExtra.x;
    float3 lp = v.pos;
    float3 ln = v.normal;
    float3 wp = lp;
    float3 wn = ln;

    if (gCubePassParams.x > 0.5 && (abs(meshType - 4.0) < 0.5 || abs(meshType - 11.0) < 0.5)) {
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
    } else if (meshType < 3.5) {
        float3x3 ry = RotY(v.instRotPhase.x);
        wp = mul(lp * v.instPosScale.w, ry) + v.instPosScale.xyz;
        wn = normalize(mul(ln, ry));
    } else if (meshType < 4.5 || abs(meshType - 11.0) < 0.5) {
        float3x3 ry = RotY(v.instRotPhase.x);
        wp = mul(lp * v.instPosScale.w, ry) + v.instPosScale.xyz;
        wn = normalize(mul(ln, ry));
    } else if (meshType < 5.5) {
        if (v.instExtra.y >= 1.5) {
            wp = lp;
            wn = normalize(ln);
        } else {
            float3x3 ry = RotY(v.instRotPhase.x);
            wp = mul(lp * v.instPosScale.w, ry) + v.instPosScale.xyz;
            wn = normalize(mul(ln, ry));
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
    }

    if (meshType < 0.5 || abs(meshType - 2.0) < 0.5)
        wp.x += DriveCenter(lp.z - gStageParams.w) - DriveCenter(lp.z);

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

float4 PS_Scene(VSSceneOut i, bool isFront : SV_IsFrontFace) : SV_Target
{
    float t = gCamPosTime.w;
    bool isMirror = (i.extra.x < -0.5);
    float meshType = isMirror ? (-i.extra.x - 100.0) : i.extra.x;
    if (isMirror && i.worldPos.y > 0.03) discard;

    float3 N = normalize(i.normal);
    float3 V = normalize(gCamPosTime.xyz - i.worldPos);
    float ndv = saturate(dot(N, V));
    float fresnel = pow(1.0 - ndv, 4.0);
    float distCam = length(gCamPosTime.xyz - i.worldPos);
    float3 col = float3(0.0, 0.0, 0.0);
    float outAlpha = 1.0;

    if (meshType < 0.5) {
        // =========================================================================
        // 0: TEXTURED RAIN-SLICKED 4-LANE ASPHALT + DARK RIPPLING COASTAL BAY WATER
        // =========================================================================
        float lat   = i.uv.x;
        float roadZ = i.uv.y - gStageParams.w;

        if (lat > 11.45) {
            // ---- Dark Oceanic Coastal Bayshore Water (rippled bridge & aurora reflection!) ----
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

            // Delicate shimmering gold/cyan water glints beneath the twin-pylon bridge
            float rippleSpark = pow(saturate(w2 * 0.55 + w3 * 0.55), 5.0);
            float bridgeZone = exp(-pow((i.worldPos.x - 28.0) / 42.0, 2.0)) * smoothstep(-25.0, -90.0, i.worldPos.z);
            col += lerp(float3(0.06, 0.80, 1.00), float3(1.00, 0.78, 0.30), w1) * rippleSpark * bridgeZone * 0.55;

            outAlpha = saturate(0.28 + 0.24 * (1.0 - wFres));
        }
        else if (lat >= -11.45) {
            // ---- Textured Rain-Slicked 4-Lane Asphalt Expressway ----
            float aa = max(0.014, distCam * 0.0020);

            // Organic lengthwise rain-puddle streaks (0.04 mirror puddles vs 0.38 textured damp asphalt!)
            float pNoise1 = Fbm(float2(lat * 0.36, roadZ * 0.065));
            float pNoise2 = ValueNoise(float2(lat * 1.15, roadZ * 0.22));
            float rutBias = 0.09 * exp(-pow((abs(lat) - 3.2) / 1.1, 2.0))
                          + 0.09 * exp(-pow((abs(lat) - 7.2) / 1.1, 2.0));
            float puddle = smoothstep(0.46, 0.66, pNoise1 * 0.78 + pNoise2 * 0.22 + rutBias);

            // Rich micro-aggregate wet asphalt grain (tactile grit on damp patches, mirror smooth in puddles!)
            float grain1 = ValueNoise(float2(lat * 26.0, roadZ * 26.0));
            float grain2 = ValueNoise(float2(lat * 64.0, roadZ * 64.0));
            float grain  = grain1 * 0.58 + grain2 * 0.42;
            float rough  = lerp(0.38, 0.04, puddle);

            float bumpAmp = lerp(0.090, 0.008, puddle);
            float3 roadN = normalize(float3((grain1 - 0.5) * bumpAmp, 1.0, (grain2 - 0.5) * bumpAmp));
            float rNdv = saturate(dot(roadN, V));
            float rFres = pow(1.0 - rNdv, 3.6);

            // Deep dark rain-soaked asphalt with realistic aggregate sparkle
            float3 asphaltBase = float3(0.007, 0.009, 0.015) * (0.70 + 0.60 * grain);
            asphaltBase = lerp(asphaltBase, float3(0.002, 0.004, 0.008), puddle * 0.65);

            // Crisp road lane markings (high-contrast against dark wet asphalt!)
            float outerLine = smoothstep(0.11 + aa, 0.04, abs(abs(lat) - 9.45));
            float medLine   = smoothstep(0.09 + aa, 0.03, abs(abs(lat) - 1.12));
            float dashCycle = frac(roadZ / 8.0);
            float dashMask  = smoothstep(0.02, 0.08, dashCycle) * smoothstep(0.46, 0.40, dashCycle);
            float laneDash  = smoothstep(0.10 + aa, 0.03, abs(abs(lat) - 5.20)) * dashMask;

            float3 paintCol = float3(0.68, 0.74, 0.82) * (outerLine * 0.88 + laneDash * 1.05)
                            + float3(0.95, 0.68, 0.16) * (medLine * 0.90);

            // Glowing recessed Cat's-Eye road studs every 6 m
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

            // Periodic wet-asphalt reflection pools under arches & streetlights
            float archPool = exp(-pow(abs(frac((roadZ + 34.0) / 32.0) - 0.5) * 32.0 / 9.0, 2.0));
            float archAlt  = step(0.5, frac((roadZ + 34.0) / 64.0));
            float3 archLightCol = lerp(float3(0.05, 0.88, 1.00), float3(1.00, 0.74, 0.26), archAlt);
            col += archLightCol * archPool * lerp(0.06, 0.22, puddle) * (0.40 + 0.60 * rFres);

            // Grounded Hero Coupe soft contact shadow + SMOOTH FEATHERED crimson taillight puddle reflection (ZERO hard cutoff!)
            float2 dHero = i.worldPos.xz - gStageCenter.xz;
            float hy = gStageCenter.w;
            float ch = cos(hy), sh = sin(hy);
            float2 hLoc = float2(dHero.x * ch + dHero.y * sh, -dHero.x * sh + dHero.y * ch);
            float carFoot = length(float2(hLoc.x / 1.18, hLoc.y / 2.52));
            float carShadow = smoothstep(0.76, 1.22, carFoot);
            col *= lerp(0.10, 1.0, carShadow);

            float tailGate = smoothstep(1.40, 2.85, hLoc.y) * exp(-max(hLoc.y - 2.40, 0.0) * 0.32);
            float tailSpill = exp(-pow(hLoc.x / 1.38, 2.0)) * tailGate;
            col += float3(1.15, 0.06, 0.24) * tailSpill * lerp(0.32, 1.05, puddle) * (0.40 + 0.60 * rFres);

            float headGate = smoothstep(-1.40, -2.80, hLoc.y) * exp(-max(-hLoc.y - 2.20, 0.0) * 0.11);
            float beamW = 1.65 + max(-hLoc.y - 2.0, 0.0) * 0.22;
            float headPool = exp(-pow(hLoc.x / beamW, 2.0)) * headGate;
            col += float3(0.32, 0.84, 1.00) * headPool * lerp(0.24, 0.62, puddle);

            // Warm-gold oncoming headlight splash along left lanes
            float oncLane = smoothstep(-0.8, -2.2, lat) * smoothstep(-9.8, -8.0, lat);
            float oncGlow = exp(-pow(abs(frac((roadZ + 14.5) / 22.0) - 0.5) * 22.0 / 6.5, 2.0));
            col += float3(1.00, 0.82, 0.44) * oncLane * oncGlow * lerp(0.14, 0.46, puddle);

            col += studs;

            // Balanced wet-asphalt vs mirror-puddle alpha: crisp reflections in puddles (0.34) & gritty textured asphalt (0.86)!
            float paintOpacity = saturate(outerLine + medLine + laneDash);
            outAlpha = saturate(lerp(0.86, 0.34, puddle) + paintOpacity * 0.18 + (1.0 - carShadow) * 0.38);
        }
        else {
            float3 R = reflect(-V, N);
            col = float3(0.005, 0.008, 0.015) + EvalSkyColor(R, t) * 0.08;
            outAlpha = 0.88;
        }
    }
    else if (meshType < 1.5) {
        // =========================================================================
        // 1: STEPPED BAYSHORE CITY SKYLINE (Integer-Seeded, fwidth Band-Limited Windows — Zero Grain/Shimmer!)
        // =========================================================================
        // Quantize interpolated per-instance seed to an exact integer so Hash21 NEVER amplifies barycentric ULP jitter!
        float seedInt = floor(i.extra.w * 256.0 + 0.5);
        float3 R = reflect(-V, N);
        float3 env = EvalSkyColor(R, t);
        float3 glassBase = float3(0.006, 0.010, 0.020) + env * (0.16 + 0.45 * fresnel);

        bool isRoof    = (i.uv.x > 3.8);
        bool isChamfer = (i.uv.x >= 1.9 && i.uv.x <= 3.8);
        bool isSpire   = (i.uv.y > 0.965);

        if (isSpire) {
            float beacon = smoothstep(0.980, 0.995, i.uv.y);
            col = float3(0.04, 0.06, 0.10) + float3(3.0, 0.16, 0.38) * beacon;
        } else if (isRoof) {
            col = float3(0.008, 0.012, 0.022) + i.accent.rgb * 0.14;
        } else if (isChamfer) {
            float vStrip = smoothstep(0.24, 0.0, abs(frac(i.uv.x) - 0.5)) * smoothstep(0.06, 0.16, i.uv.y);
            float crownBand = smoothstep(0.87, 0.95, i.uv.y);
            col = glassBase + i.accent.rgb * (vStrip * 0.90 + crownBand * 1.15) * i.extra.z;
        } else {
            // Analytic fwidth-filtered multi-floor skyscraper windows (zero pixel grain, zero motion shimmer!)
            float floorH = 2.65;
            float colW   = 1.75;
            float yAbs   = abs(i.worldPos.y);
            float horCoord = dot(i.worldPos.xz, float2(abs(N.z), abs(N.x)));

            float2 winUv   = float2(horCoord / colW, yAbs / floorH);
            float2 fw      = fwidth(winUv);
            float2 cellIdx = floor(winUv);
            float2 cellF   = frac(winUv);

            // Band-limited mullion edges: widen smoothstep edge proportionally to screen-space pixel footprint fw
            float2 aaEdge = clamp(fw * 1.15, float2(0.022, 0.022), float2(0.28, 0.28));
            float winX = smoothstep(0.16 - aaEdge.x, 0.16 + aaEdge.x, cellF.x)
                       * smoothstep(0.84 + aaEdge.x, 0.84 - aaEdge.x, cellF.x);
            float winY = smoothstep(0.22 - aaEdge.y, 0.22 + aaEdge.y, cellF.y)
                       * smoothstep(0.80 + aaEdge.y, 0.80 - aaEdge.y, cellF.y);
            float winMask = winX * winY * smoothstep(2.5, 5.5, yAbs);

            // Strictly integer-input hashes -> 100% uniform, clean, grain-free window panes!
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

            // Smooth Nyquist band-limit for distant / grazing facades: cross-fade into filtered architectural floor bands!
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

        if (matTag > 0.75) {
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
    else if (meshType < 3.5) {
        // =========================================================================
        // 3: SCULPTED OVERHEAD HIGHWAY ARCHES, EXPRESSWAY GANTRIES & STREETLIGHTS
        // =========================================================================
        float3 R = reflect(-V, N);
        float3 env = EvalSkyColor(R, t);

        if (i.uv.y > 0.86) {
            float3 ledCol = i.accent.rgb;
            if (i.extra.y < 0.5) {
                float shoulder = exp(-pow((abs(i.uv.x - 0.5) - 0.32) / 0.07, 2.0));
                ledCol = lerp(ledCol, float3(1.00, 0.18, 0.64), shoulder * 0.75);
            }
            col = ledCol * i.extra.z * (0.85 + 0.40 * ndv);
        } else if (i.uv.y >= 0.54 && i.uv.y <= 0.76) {
            col = EvalExpresswayGantrySign(i.uv);
        } else {
            float3 steel = float3(0.022, 0.030, 0.046);
            col = steel * 0.55 + env * (0.18 + 0.50 * fresnel)
                + EvaluatePointLights(i.worldPos, N, V, steel * 1.8, 0.85, 0.24) * 0.75;
            col += i.accent.rgb * fresnel * 0.18;
        }
    }
    else if (meshType < 4.5) {
        // =========================================================================
        // 4: SCULPTED HERO SPORTS COUPE (RICH DEEP OBSIDIAN-COBALT CLEARCOAT!)
        // =========================================================================
        float matV = i.uv.y;
        float3 R = reflect(-V, N);
        float3 envRefl = EvalSkyColor(R, t);
        if (gCubePassParams.x < 0.5 && gCubePassParams.y > 0.5) {
            envRefl = min(gEnvCube.Sample(gLinearClamp, float3(R.x, R.y, -R.z)).rgb, float3(2.8, 2.8, 2.8));
        }

        if (matV >= 0.89) {
            // Crisp Ice-Cyan / White LED Headlights & Under-Diffuser Accent
            col = float3(0.65, 2.45, 3.40) * (0.90 + 0.35 * ndv);
        } else if (matV >= 0.76) {
            // BLAZING FULL-WIDTH CURVED CRIMSON-MAGENTA HDR LED TAILLIGHT BLADE + RINGS!
            float core = pow(ndv, 1.5);
            col = lerp(float3(4.80, 0.06, 0.24), float3(7.20, 0.32, 0.52), core * 0.50);
        } else if (matV >= 0.70) {
            // Glowing Anodized Rose-Gold / Amber Performance Brake Calipers visible through 10-spoke rims!
            float3 calCol = float3(1.25, 0.48, 0.18);
            col = calCol * (1.05 + 0.85 * fresnel) + envRefl * calCol * 0.25;
        } else if (matV >= 0.58) {
            // Polished Liquid-Chrome Quad Exhausts & 10-Spoke Forged Titanium Wheel Rims
            float3 F0 = float3(0.88, 0.92, 0.98);
            float3 F  = F0 + (1.0 - F0) * pow(1.0 - ndv, 5.0);
            col = envRefl * F * 0.90 + EvaluatePointLights(i.worldPos, N, V, F0, 0.96, 0.08) * 0.80;
            col += float3(0.12, 0.88, 1.00) * fresnel * 0.32;
        } else if (matV >= 0.455) {
            // Satin Matte Carbon-Fiber Aero (Diffuser, GT Wing, Splitter, Side Skirts)
            float3 carb = float3(0.011, 0.013, 0.020);
            float cFres = 0.03 + 0.97 * pow(1.0 - ndv, 4.8);
            col = carb + envRefl * cFres * 0.22
                + EvaluatePointLights(i.worldPos, N, V, carb * 1.4, 0.20, 0.42) * 0.40;
        } else if (matV >= 0.40) {
            // Smooth Wet Performance Tire Rubber (zero specular speckle aliasing!)
            float3 rubber = float3(0.008, 0.009, 0.013);
            col = rubber + float3(0.04, 0.07, 0.12) * pow(1.0 - ndv, 3.5) * 0.35
                + EvaluatePointLights(i.worldPos, N, V, rubber * 1.5, 0.08, 0.55) * 0.35;
        } else {
            // DEEP LIQUID MIDNIGHT OBSIDIAN-COBALT DUAL-LOBE METALLIC CLEARCOAT PAINT!
            // Keep shadows deep obsidian-navy so overhead cyan/gold arch reflections glide like liquid glass!
            float3 basePaint  = float3(0.005, 0.016, 0.055);
            float3 flopShift  = float3(0.018, 0.008, 0.085); // deep sapphire-indigo metallic flop
            float3 paintAlbedo = lerp(basePaint, flopShift, pow(1.0 - ndv, 2.2) * 0.70);

            // Evaluate only overhead cyan arch (0), warm sodium streetlight (2), and oncoming gold (3) —
            // skip road-level taillight spill (1) so the rear body stays DEEP obsidian-cobalt instead of pink!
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
                // Dual-lobe: tight metallic base + razor-sharp crystal clearcoat specular
                float3 metSpec  = paintAlbedo * 3.0 * pow(ndh, 36.0) * 1.2;
                float3 coatSpec = float3(0.95, 0.98, 1.00) * pow(ndh, 240.0) * 4.5;
                directSpec += (paintAlbedo * ndl + metSpec + coatSpec) * gLightColor[li].rgb * atten;
            }

            float Fcoat = 0.04 + 0.96 * pow(1.0 - ndv, 4.6);
            // Attenuate cubemap slightly at straight-on angles so body reads DARK OBSIDIAN-COBALT with gleaming curved highlights!
            col = paintAlbedo * 0.45
                + envRefl * (0.10 + 0.85 * Fcoat)
                + directSpec;

            // Razor-crisp Nagi Electric-Cyan & subtle Magenta rim sculpting the flared haunches & body creases!
            float3 neonRim = lerp(float3(0.05, 0.92, 1.00), float3(1.00, 0.16, 0.58), smoothstep(0.45, 1.85, i.localPos.z));
            col += neonRim * pow(1.0 - ndv, 4.8) * 0.52;

            // Analytic fwidth-antialiased circular dark wheel-well cavity behind the sculpted arch lip (ZERO polygon teeth!)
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
        // 5: 4-LANE DYNAMIC TRAFFIC COUPES + SLEEK TWIN-PYLON SUSPENSION BRIDGE
        // =========================================================================
        float matV = i.uv.y;
        float3 R = reflect(-V, N);
        float3 env = EvalSkyColor(R, t);

        if (i.extra.y >= 1.5) {
            if (matV >= 0.88) {
                // Warm Solar-Gold Bridge Roadway String Lights
                float postPulse = 0.70 + 0.55 * pow(saturate(sin(i.uv.x * 180.0)), 4.0);
                col = float3(2.85, 2.00, 0.82) * postPulse;
            } else if (matV >= 0.79) {
                col = float3(3.80, 0.16, 0.46);
            } else if (matV >= 0.73) {
                // Main Sweeping Catenary Cables: sleek illuminated cyan-gold beaded suspension cables!
                float beads = 0.55 + 0.95 * pow(saturate(sin(i.uv.x * 240.0)), 6.0);
                col = lerp(float3(0.06, 0.95, 1.35), float3(1.80, 1.45, 0.75), beads * 0.45) * (0.75 + 0.55 * beads);
            } else if (matV >= 0.68) {
                // Crisp Slim Electric-Cyan Tower Vertical Accent Rails & Fine Suspender Cables
                col = float3(0.08, 1.15, 1.65);
            } else {
                // Dark Sculpted Steel A-Frame Towers catching cool coastal moonlight & cyan rim!
                float3 steel = float3(0.015, 0.025, 0.044);
                col = steel + env * (0.20 + 0.45 * fresnel) + float3(0.05, 0.52, 0.82) * fresnel * 0.55;
            }
        } else {
            if (matV >= 0.88) {
                // Blazing Oncoming Warm-White/Gold HDR Headlights -> horizontal anamorphic lens flare!
                float boost = (i.extra.w > 0.5) ? 1.35 : 0.75;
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
        if (isMirror) {
            col = float3(0.008, 0.016, 0.032) + envRefl * (0.35 + 0.55 * gFres);
            outAlpha = 1.0;
        } else if (!isFront) {
            col = float3(0.004, 0.008, 0.018);
            outAlpha = 0.72;
        } else {
            col = float3(0.006, 0.014, 0.030) * (1.0 - gFres)
                + envRefl * (0.28 + 0.88 * gFres)
                + float3(0.08, 0.90, 1.00) * pow(1.0 - gNdv, 4.8) * 0.42;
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
        return float4(i.accent.rgb * intensity, 1.0);
    }

    // Crisp midnight coastal atmospheric depth haze (keeps dark blacks rich and unwashed!)
    if (meshType >= 0.5 && meshType < 10.5) {
        float fogDensity = (meshType < 1.5 || (meshType > 4.5 && i.extra.y >= 1.5)) ? 0.0014 : 0.0022;
        float fog = 1.0 - exp(-distCam * fogDensity);
        float3 fogCol = EvalSkyColor(normalize(i.worldPos - gCamPosTime.xyz), t);
        col = lerp(col, fogCol, saturate(fog * 0.68));
    }

    if (isMirror) {
        float reflFade = exp(i.worldPos.y * 0.055);
        col *= reflFade * 0.80;
        outAlpha = 0.0;
    } else if (meshType >= 0.5 && meshType < 10.5) {
        outAlpha = 0.0;
    }

    return float4(col, outAlpha);
}

// =========================================================================
// PASS 1E: DELICATE VELOCITY-STRETCHED MIDNIGHT RAIN STREAKS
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
    float3 basePos   = v.instPosScale.xyz;
    float  streakLen = v.instPosScale.w;
    float  speed     = v.instRotPhase.x;
    float  halfW     = v.instRotPhase.y;

    float yFall = frac((basePos.y - t * speed) / 14.5) * 14.5 + 0.25;
    float3 center = float3(basePos.x, yFall, basePos.z);

    float dist = length(gCamPosTime.xyz - center);
    float nearFade = smoothstep(4.8, 9.5, dist); // never slice thick lines right across the camera lens / hero coupe!

    float3 streakDir = normalize(float3(0.22, -1.0, 0.18));
    float3 viewDir   = normalize(gCamPosTime.xyz - center);
    float3 sideDir   = normalize(cross(viewDir, streakDir));

    float3 wp = center + sideDir * (v.pos.x * halfW) + streakDir * (v.pos.y * streakLen * 0.5);

    o.clipPos = mul(float4(wp, 1.0), gViewProj);
    o.uv      = v.uv * 2.0 - 1.0;
    o.color   = float4(v.instColEmiss.rgb * (v.instColEmiss.a * nearFade), 1.0);
    return o;
}

float4 PS_Particles(VSPartOut i) : SV_Target
{
    float across = exp(-i.uv.x * i.uv.x * 7.5);
    float along  = saturate(1.0 - i.uv.y * i.uv.y);
    float head   = 0.50 + 0.50 * smoothstep(-0.8, 0.7, i.uv.y);
    float mask   = across * along * head;
    if (mask < 0.01) discard;
    return float4(i.color.rgb * mask, 1.0);
}
