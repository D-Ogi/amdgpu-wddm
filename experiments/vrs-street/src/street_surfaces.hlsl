// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0

// Approximate the area of each sign marking inside a pixel.
float SignBox(float2 p, float2 lo, float2 hi, float2 footprint)
{
    float2 size = max(0.0, min(p + footprint * 0.5, hi) - max(p - footprint * 0.5, lo));
    float2 coverage = saturate(size / footprint);
    return coverage.x * coverage.y;
}

float SignRow(float x, float width, float count, float shift)
{
    // Integrate the bright part of a repeating cell. This also handles a
    // pixel wider than a cell without an oscillating threshold.
    float2 ends = (x + float2(-0.5, 0.5) * width) * count + shift;
    float2 area = floor(ends) * 0.68 + max(0.0, frac(ends) - 0.32);
    return saturate((area.y - area.x) / (width * count));
}

float3 EnamelSign(float2 uv)
{
    float2 p = float2(uv.x, (uv.y - 0.56) / 0.18);
    float2 fw = max(fwidth(p), 0.0001);
    float border = SignBox(p, 0.0, 1.0, fw) -
                   SignBox(p, float2(0.013,0.038), float2(0.987,0.962), fw);
    float shield = SignBox(p,float2(0.07,0.54),float2(0.22,0.86),fw)
                 - SignBox(p,float2(0.095,0.61),float2(0.195,0.79),fw);
    float letters = SignBox(p,float2(0.28,0.70),float2(0.88,0.81),fw) * SignRow(p.x,fw.x,16,0)
                  + SignBox(p,float2(0.28,0.53),float2(0.72,0.62),fw) * SignRow(p.x,fw.x,22,0.30);
    float arrows = 0.0;
    [unroll]
    for (int j = 0; j < 2; ++j) {
        float x = 0.34 + 0.38 * j;
        float reach = 0.068 * saturate((p.y - 0.09) / 0.17);
        float stem = SignBox(p, float2(x-0.017,0.19), float2(x+0.017,0.42), fw);
        float head = SignBox(p, float2(x-reach,0.09), float2(x+reach,0.26), fw);
        arrows += max(stem,head);
    }
    if (Daylight()) {
        float ink = saturate(border + letters + shield + arrows);
        return lerp(float3(0.012,0.091,0.086),float3(0.68,0.77,0.77),ink);
    }
    float3 enamel = float3(0.004,0.045,0.073) * (0.70 + p.y);
    return enamel + float3(0.73,0.87,0.97) * (border + 1.25 * letters)
         + float3(0.06,0.89,1.0) * shield + float3(1.0,0.84,0.36) * arrows * 1.75;
}

// Match RoadYaw in the scene builder. The barrier cross section is
// extruded along the road, so its horizontal normal follows the tangent.
float DriveSlope(float z)
{
    return 0.18849556 * cos(z * 0.01178097245) + 0.12370021 * cos(z * 0.02748893572);
}

// Use a volume in metres. A two-axis projection stretches marks at
// bevels and turns the flat cap of a support into a single row of pores.
float ConcreteGrain(float3 p)
{
    float width = max(length(ddx(p)),length(ddy(p)));
    float fade = 1.0 - smoothstep(0.004,0.013,width);
    float3 q = p * 116.0;
    float z = floor(q.z);
    float t = frac(q.z);
    float2 stepXY = float2(1.71,2.39);
    float a = ValueNoise(q.xy + z * stepXY);
    float b = ValueNoise(q.xy + (z + 1.0) * stepXY);
    return (lerp(a,b,t*t*(3.0-2.0*t)) - 0.5) * fade;
}

float RainMark(float2 p)
{
    float f = max(fwidth(p.x),0.001);
    float v = ValueNoise(p * float2(9.0,1.4));
    return smoothstep(0.69,0.94,v) * (1.0 - smoothstep(0.025,0.11,f));
}

// Project a point on the road up to the nearest arch. Widen the
// shadow with the distance between the surface and the light blocker.
float DayRoadLight(float3 world, float lat, float z)
{
    float span = saturate(abs(lat)/11.45);
    float h = 8.45 * pow(max(0.0,1.0-pow(span,3.2)),0.42);
    float2 q = world.xz + gSun.xz * (h / gSun.y);
    float rayZ = q.y - gStageParams.w;
    float arch = -18.0 + 32.0 * floor((rayZ+18.0)/32.0 + 0.5);
    float d = rayZ - arch + DriveSlope(arch) * (q.x - DriveCenter(arch));
    float penumbra = 0.57 + 0.18*h;
    float occlusion = exp2(-d*d/(penumbra*penumbra));
    float side = abs(lat);
    float barrier = 1.0-smoothstep(0.28,1.85,side) + smoothstep(9.35,10.96,side);
    return (1.0 - 0.34*barrier) * (1.0 - 0.44*occlusion);
}

float3 BarrierFinish(VSSceneOut i, float3 view, float3 n, float t)
{
    float z = i.worldPos.z - gStageParams.w;
    // The vertex shader changes X after the profile normals were built.
    n = normalize(float3(n.xy, -n.x * DriveSlope(z)));
    float h = i.localPos.y;
    float tag = i.uv.x;
    float width = max(fwidth(z), 0.001);
    // Each four metre panel starts halfway between the supports.
    // Key the surface to its place along the 1600 metre loop.
    float panel = floor((z+2.0) * 0.25);
    float local = z - panel * 4.0;
    float key = panel - floor(panel / 400.0) * 400.0;
    float lateral = i.worldPos.x - DriveCenter(z);
    float3 p = float3(lateral,h,local);
    p.x += frac(key * 0.83) * 2.0;
    float streak = RainMark(p.zy + float2(key * 0.83,tag * 13.0));
    float grit = ConcreteGrain(p);
    float gap = FrameCoverage(2.0 - abs(local), 0.018, width);
    float lip = FrameCoverage(local + 1.966, 0.009, width);
    float rail = step(0.75,tag);
    float damp = saturate(0.49 + 0.22 * streak + 0.32 * grit);
    float rough = lerp(0.64,0.29,damp) * (1.0 - 0.46 * rail);
    float3 base = lerp(float3(0.028,0.029,0.034),float3(0.088,0.106,0.12),rail);
    base *= (1.0 - 0.22 * streak + 0.32 * grit);
    float3 normal = normalize(n + float3(0,0,grit * 0.052));
    float edge = pow(1.0 - saturate(dot(normal,view)), 3.0);
    float3 sky = EvalSkyColor(reflect(-view,normal), t);
    float3 col = base * 0.40 + sky * (0.075 + 0.33 * edge + 0.21 * rail);
    col += EvaluatePointLights(i.worldPos,normal,view,base,0.12+0.72*rail,rough) * 0.72;

    // Arch instances start at -18 m, spaced 32 m apart. Fade the lobe
    // before either the colour or the index of the closest arch changes.
    float number = floor((-z - 18.0) / 32.0 + 0.5);
    float archZ = -18.0 - 32.0 * number;
    float slope = DriveSlope(archZ);
    float d = (z - archZ + slope * (i.worldPos.x - DriveCenter(archZ))) * rsqrt(1.0 + slope*slope);
    float warm = number - floor(0.5 * number) * 2.0;
    float3 neon = lerp(float3(0.04,0.92,1.0),float3(1.0,0.78,0.28),warm);
    float lobe = exp2(-d*d * (0.045 + 0.29 * rail));
    lobe *= 1.0 - smoothstep(11.0,16.0,abs(z-archZ));
    float grazing = (0.18 + 0.82 * edge) * (0.30 + damp);
    float falloff = exp2(-abs(h-0.78)*10.0);
    col += neon * lobe * grazing * (0.034 + 0.23 * falloff + 0.36 * rail);
    float3 strip = lerp(float3(0.06,0.92,1.0),float3(1.0,0.18,0.62),step(0.56,tag));
    float y = i.uv.y;
    float dy = max(fwidth(y),0.001);
    if (tag < 0.30) {
        float amber = FrameCoverage(abs(y-0.5)-0.18,0.016,dy);
        col += float3(1.0,0.65,0.15) * amber * 1.4;
    } else {
        col += strip * (0.033 + 0.072 * rail) * damp * falloff;
        col += strip * FrameCoverage(y-0.38,0.022,dy) * (1.0-rail) * 1.45;
    }
    if (Daylight()) {
        float runoff = ValueNoise(float2(local*3.1+key,h*0.73));
        float patch = smoothstep(0.36,0.83,runoff + 0.18*(1.0-saturate(h)));
        float3 concrete = float3(0.22,0.22,0.21) * (1.0 + 0.41*grit - 0.40*streak - 0.36*patch);
        float3 steel = float3(0.15,0.17,0.18) + sky * 0.13;
        col = lerp(concrete,steel,rail) * DayDiffuse(n) * (0.66 + 0.34*saturate(h));
        if (tag >= 0.30)
            col = lerp(col,0.23 + strip * 0.18,FrameCoverage(y-0.38,0.022,dy)*(1.0-rail));
        else
            col += float3(0.63,0.29,0.02)*FrameCoverage(abs(y-0.5)-0.18,0.016,dy);
    }
    return col * (1.0 - gap * 0.84) + lip * (0.029 + 0.070 * rail);
}

float3 PortalTint(float h)
{
    return lerp(float3(0.008,0.62,0.79),float3(0.94,0.018,0.32),smoothstep(2.6,6.6,h));
}

float3 FormedSteel(VSSceneOut i, float3 n, float3 view, float3 sky, float edge)
{
    float3 p = i.localPos;
    bool portal = i.extra.y < 0.5;
    bool support = portal && i.uv.y <= 0.21;
    float3 ray = reflect(-view,n);
    float along = i.uv.x * 32.0;
    float width = max(fwidth(along),0.001);
    float3 col = 0.0;
    if (support) {
        float grit = ConcreteGrain(p);
        float mark = RainMark(float2(p.x+p.z,p.y));
        float3 base = float3(0.042,0.044,0.050) * (1.0 + 0.33*grit - 0.23*mark);
        col = base * 0.31 + sky * (0.068 + 0.17 * edge);
        col += EvaluatePointLights(i.worldPos,n,view,base,0.05,0.48) * 0.55;
        float glow = exp2(-abs(11.45 - abs(p.x))*3.8) * saturate(p.y*0.49);
        col += i.accent.rgb * glow * (0.04 + 0.08*edge);
        if (Daylight())
            col = float3(0.31,0.30,0.28) * (1.0 + 0.29*grit - 0.32*mark) * DayDiffuse(n);
    } else {
        // Only the curved cladding has seams.
        float3 metal = float3(0.022,0.029,0.041);
        col = metal * 0.34 + sky * (0.15 + 0.32 * edge);
        col += EvaluatePointLights(i.worldPos,n,view,metal * 1.9,0.87,0.23) * 0.67;
        float band = (ray.y - 0.16) / 0.062;
        float glint = exp2(-band*band) * (0.11 + 0.25 * edge);
        if (Daylight())
            col = float3(0.14,0.136,0.129) * DayDiffuse(n) + sky * (0.012 + 0.071*edge);
        if (portal) {
            float joint = frac(along * 0.5 + 0.5)*2.0 - 1.0;
            float seam = FrameCoverage(joint,0.009,width);
            float lip = FrameCoverage(joint + 0.022,0.005,width);
            float3 light = i.accent.rgb;
            if (i.extra.w < 0.5) light = PortalTint(p.y);
            if (Daylight()) light *= gSurface.y;
            col += light * (0.018 + 0.10 * edge + glint);
            col = col * (1.0 - 0.84 * seam) + lip * 0.055;
        } else {
            col += float3(0.72,0.87,1.0) * glint;
            if (!Daylight()) col += i.accent.rgb * edge * 0.041;
        }
    }
    return col;
}
