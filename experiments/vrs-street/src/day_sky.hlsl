// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0

bool Daylight() { return gSun.w > 0.0; }

float3 DaySky(float3 ray)
{
    float h = max(0.0, ray.y);
    float3 sky = lerp(gHaze.rgb,gSkyLight.rgb,smoothstep(0.0,0.41,h));
    float lobe = pow(saturate(dot(ray,gSun.xyz)),9.0);
    return sky + gSun.w * lobe * float3(1.0,0.91,0.78);
}

// Project onto a high cloud layer. Use the same field on the visible sky,
// the cube faces and windows. Keep the low frequency colour on rough surfaces.
float3 CloudLayer(float3 ray)
{
    float h = max(0.0,ray.y);
    float2 uv = ray.xz * (5.6 / (0.23 + h));
    float density = Fbm(uv + 0.36 * ValueNoise(uv*1.6));
    density += 0.085 * (ValueNoise(uv*14.0)-0.5);
    float opacity = smoothstep(0.36,0.66,density + gSkyLight.w - 0.50);
    float3 cloud = lerp(float3(1.71,1.76,1.82),float3(0.65,0.76,0.91),smoothstep(0.49,0.83,density));
    return lerp(DaySky(ray),cloud,opacity*smoothstep(0.0,0.19,h));
}

float3 DayAir(float3 col, float distanceMetres)
{
    // Keep the near facades clear. Gradually increase extinction beyond
    // the bridge. Apply scattering once on the final camera ray.
    float travel = max(0.0,distanceMetres - 54.0);
    float opticalDepth = gHaze.w * travel * (0.22 + 1.28*smoothstep(0.0,240.0,travel));
    float fog = 1.0 - exp(-opticalDepth);
    return lerp(col,gHaze.rgb*float3(0.58,0.65,0.75),fog);
}

float DayDiffuse(float3 n)
{
    return 0.37 + 0.22*n.y + 1.42*gSun.w*saturate(dot(gSun.xyz,n));
}
