// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0

// Approximate the angular spread of light in the outer coat. Use the
// existing environment map without rebuilding a mip chain on each turn.
float3 FilteredEnvironment(float3 reflected, float3 centre, float spread)
{
    if (gCubePassParams.x > 0.5 || gCubePassParams.y < 0.5) return centre;
    float3 r = reflected * float3(1,1,-1);
    float3 axis = abs(r.y) < 0.95 ? float3(0,1,0) : float3(1,0,0);
    float3 u = normalize(cross(r, axis)) * spread;
    float3 v = cross(r, u);
    float3 sum = min(gEnvCube.SampleLevel(gLinearClamp, r + u, 0).rgb, 2.8)
               + min(gEnvCube.SampleLevel(gLinearClamp, r - u, 0).rgb, 2.8)
               + min(gEnvCube.SampleLevel(gLinearClamp, r + v, 0).rgb, 2.8)
               + min(gEnvCube.SampleLevel(gLinearClamp, r - v, 0).rgb, 2.8);
    float3 average = min(centre, 2.8) * 0.20 + sum * 0.20;
    return average / (1.0 + 1.65 * max(average.r, max(average.g, average.b)));
}

// Long strips along the rail and skyline subtend a narrow angle in
// elevation. Use the reflected direction, including the turn of the car.
// Widen the lobe for pixels that cover a steep change of curvature.
float StripLight(float offset, float width)
{
    float w = width + min(0.35, 0.31 * fwidth(offset));
    return (width / w) * exp2(-offset * offset / (w*w));
}

float3 ReflectedStrips(float3 reflected, bool mirrored)
{
    if (Daylight()) return 0.0;
    if (mirrored) reflected.y = -reflected.y;
    float3 r = mul(reflected, RotY(-gStageCenter.w));
    float side = smoothstep(0.0, 0.42, abs(r.x));
    float back = smoothstep(0.1, 0.8, r.z);
    float rail = StripLight(r.y + 0.048, 0.017);
    float roof = StripLight(r.y - 0.40, 0.024);
    float rear = StripLight(r.y - 0.16, 0.028);
    return float3(0.018,0.70,0.98) * (rail * side + roof * (1.0 - back) * side)
         + float3(0.98,0.028,0.37) * (rear * back + 0.32 * roof * back);
}

// Project on the three faces of the body and weight by the local normal.
// The droplets stay fixed to the car as it turns. Filter small highlights.
float BeadGlint(float2 surface)
{
    float2 p = mul(surface, float2x2(0.8,-0.6,0.6,0.8)) * 43.0;
    p += 0.41 * sin(0.57 * p.yx);
    float footprint = max(length(fwidth(p)), 0.012);
    float2 cell = floor(p);
    float2 centre = 0.15 + 0.70 * float2(Hash21(cell), Hash21(cell + 17.1));
    float2 d = frac(p) - centre;
    float radius = 0.045 + 0.090 * Hash21(cell + 31.7);
    float edge = 1.0 - smoothstep(radius - footprint, radius + footprint, length(d));
    float spec = 1.0 - smoothstep(0.0, 0.55 * radius + footprint,
                                  length(d - radius * float2(-0.33,0.42)));
    return edge * spec * (1.0 - smoothstep(0.32, 1.0, footprint))
         * smoothstep(0.84, 0.95, Hash21(cell + 47.6));
}

float3 WetCoupe(VSSceneOut i, float3 n, float3 view, float ndv, float3 env, bool mirrored)
{
    float3 localNormal = mul(float3(n.x, mirrored ? -n.y : n.y, n.z), RotY(-gStageCenter.w));
    float3 weights = localNormal * localNormal;
    float beads = dot(weights, float3(BeadGlint(i.localPos.zy), BeadGlint(i.localPos.xz),
                                     BeadGlint(i.localPos.xy)));
    if (gDriveMaterials.z < 0.5) beads = 0.0;
    float edge = pow(1.0 - ndv, 4.0);
    float3 pigment = lerp(float3(0.007,0.010,0.031), float3(0.033,0.013,0.057), 1.0 - ndv);
    float3 diffuse = pigment * 0.66;
    float3 specular = 0.0;
    [unroll]
    for (int j = 0; j < 4; ++j) {
        if (j == 1) continue;
        float3 delta = gLightPos[j].xyz - i.worldPos;
        float3 l = normalize(delta);
        float3 h = normalize(l + view);
        float nh = saturate(dot(n, h));
        float3 energy = gLightColor[j].rgb * (gLightColor[j].w / (max(dot(delta,delta),4.0) + 16.0));
        diffuse += pigment * energy * (saturate(dot(n,l)) + 2.1 * pow(nh,32.0));
        specular += energy * pow(nh,160.0) * (0.62 + 1.25 * edge) * saturate(3.0 * dot(n,l));
    }
    // Compress the direct highlight while retaining its colour.
    float peak = max(specular.r, max(specular.g, specular.b));
    float3 ray = reflect(-view,n);
    float3 coat = FilteredEnvironment(ray,env,0.022) * (0.13 + 0.41 * edge)
                + ReflectedStrips(ray,mirrored) * (0.20 + 0.52 * edge);
    if (Daylight()) {
        float3 navy = lerp(float3(0.014,0.040,0.115),float3(0.038,0.042,0.105),edge);
        diffuse = navy * (0.19 + 0.92*DayDiffuse(n));
        float sky = smoothstep(0.06,0.55,ray.y);
        float3 ambient = FilteredEnvironment(ray,env,0.016);
        float3 clear = lerp(ambient,CloudLayer(ray),0.68*sky);
        coat = clear * (0.073 + 0.57*edge) * (0.38 + 0.62*sky);
    }
    if (gStageParams.y < 0.0) coat = 0.0;
    float3 highlight = specular / (1.0 + 2.4 * peak);
    float3 paint = diffuse + highlight + coat;
    float tail = smoothstep(1.88,2.25,i.localPos.z);
    float dy = i.localPos.y - 0.74;
    if (!Daylight()) paint += float3(0.17,0.002,0.016) * tail * exp(-dy*dy*68.0);
    paint += beads * (1.8 * coat + 1.2 * highlight);
    return paint;
}
