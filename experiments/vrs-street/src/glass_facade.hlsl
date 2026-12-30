// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Pane coordinates follow each tower in metres. Only the reflection
// and the apparent depth of the room depend on the viewing direction.

float FrameCoverage(float position, float halfWidth, float footprint)
{
    // Filter a bar against the width of one pixel, including narrow bars.
    float extent = max(footprint, 0.001);
    float lo = max(position - extent * 0.5, -halfWidth);
    float hi = min(position + extent * 0.5,  halfWidth);
    return saturate((hi - lo) / extent);
}

float3 GlassFacade(VSSceneOut input, float3 view, float3 normal, float3 sky,
                   float seed, float facing, bool mirrored)
{
    float2 panel = input.localPos.xy / float2(1.48, 2.92);
    float2 width = max(fwidth(panel), 0.001);
    float2 cell = floor(panel);
    float2 uv = frac(panel);
    float2 edge = min(uv, 1.0 - uv);
    float detail = 1.0 - smoothstep(0.18, 0.70, max(width.x, width.y));

    // Adjacent panes can share an office, with separate blind positions.
    float floorKey = Hash21(float2(seed, cell.y));
    float room = Hash21(float2(floor((cell.x + floorKey * 2.0) * 0.5), cell.y) + seed);
    float pane = Hash21(cell + float2(13.0, 29.0) * seed);
    float lit = smoothstep(0.64, 0.82, room + 0.14 * (floorKey - 0.5));
    float3 lamp = lerp(float3(1.00, 0.71, 0.43), float3(0.63, 0.86, 1.00),
                       smoothstep(0.30, 0.80, floorKey));
    lamp = lerp(lamp, input.accent.rgb, 0.75 * step(0.94, pane));

    // Recessed ceiling strip and partition. Project them on the back of
    // the room, leaving the aluminium frame and blind on the front plane.
    float tangent = dot(view.xz, float2(normal.z, -normal.x));
    float up = mirrored ? -view.y : view.y;
    float2 back = uv - float2(tangent, up) * float2(0.21, 0.11) / max(facing, 0.32);
    float ceiling = FrameCoverage(back.y - 0.81, 0.034, width.y);
    float divider = FrameCoverage(back.x - 0.32 - 0.44 * room, 0.023, width.x);
    float blind = smoothstep(0.44 + 0.62 * pane - width.y, 0.44 + 0.62 * pane + width.y, uv.y);
    float wall = 0.31 + 0.69 * smoothstep(0.08, 0.78, back.y);
    float interior = (wall + 0.82 * ceiling) * (1.0 - 0.69 * divider) * (1.0 - 0.79 * blind);
    float openPane = smoothstep(0.14 - width.y, 0.14 + width.y, edge.y)
                   * smoothstep(0.085 - width.x, 0.085 + width.x, edge.x);
    float3 inside = lamp * (lit * openPane * interior * (0.50 + 0.76 * pane));
    float3 distant = lamp * (0.064 + 0.054 * floorKey);
    inside = lerp(distant, inside, detail) * smoothstep(1.6, 4.2, input.localPos.y);

    // Low contrast bands on the glass represent the opposite skyline.
    // The grooves remain visible even on floors with all lights off.
    float3 paneNormal = normal;
    if (Daylight()) {
        // The pane grid is fixed in building space, including in the mirror.
        // Tilt by 1.2 to 2 degrees without quantizing the normal to 8 bits.
        float azimuth = 6.283185307 * pane;
        float slope = lerp(0.020947, 0.034921, Hash21(cell.yx + float2(seed, 17.0)));
        float3 across = float3(normal.z, 0.0, -normal.x);
        across *= rsqrt(max(dot(across, across), 1e-6));
        float3 vertical = cross(normal, across) * (mirrored ? -1.0 : 1.0);
        paneNormal = normalize(normal + slope * (cos(azimuth)*across + sin(azimuth)*vertical));
    }
    float3 reflected = reflect(-view, paneNormal);
    float ray = dot(reflected.xz, float2(normal.z, -normal.x));
    float horizon = 1.0 - smoothstep(0.05, 0.62, abs(reflected.y));
    float strip = 0.5 + 0.5 * cos(37.0 * ray + 1.4 * sin(13.0 * ray));
    float sheen = pow(1.0 - facing, 3.0);
    float3 glass = float3(0.003, 0.007, 0.012) + sky * (0.16 + 0.44 * sheen);
    glass += float3(0.016, 0.036, 0.052) * (strip * horizon * (0.4 + sheen));
    glass *= lerp(1.0, 0.67 + 0.66 * pane, detail);

    float upright = FrameCoverage(edge.x, 0.026, width.x);
    float transom = FrameCoverage(edge.y, 0.023, width.y);
    float horizontal = FrameCoverage(uv.y - 0.77, 0.009, width.y);
    float join = max(upright, max(transom, horizontal));
    float glint = FrameCoverage(uv.x - 0.034, 0.008, width.x);
    float3 metal = float3(0.025, 0.040, 0.053) * (0.5 + 0.8 * sheen);
    if (Daylight()) {
        float3 cloud = CloudLayer(reflected);
        float height = smoothstep(0.04,0.64,reflected.y + 0.14*strip);
        float skyFraction = (0.057 + 0.52*sheen) * (0.39 + 0.61*height);
        glass = float3(0.011,0.020,0.033) + cloud * skyFraction*(1.0+0.06*(pane-0.5)*detail);
        glass *= 1.0 - strip*horizon*0.36;
        metal = float3(0.054,0.069,0.084)*DayDiffuse(normal);
        // Only a few occupied rooms are visible through sunlit glass.
        float occupied = smoothstep(0.93, 0.98, room);
        inside = float3(1.0,0.68,0.39) * (gSurface.z * 0.32 * occupied *
                 openPane * interior * detail * smoothstep(1.6,4.2,input.localPos.y));
    }
    float3 result = lerp(glass + inside, metal, join * detail);
    result += (metal + input.accent.rgb * 0.028) * glint * detail;
    float crown = 1.0 - smoothstep(0.002, 0.012, abs(input.uv.y - 0.89));
    if (Daylight()) {
        result = lerp(result,float3(0.78,0.43,0.52),crown);
        // Foliage against the lowest row of offices.
        float2 p = input.localPos.xy;
        if (p.y < 5.5) {
            float leaf = ValueNoise(p * 4.0);
            float top = 1.4 + 2.8*ValueNoise(float2(p.x*0.23,seed)) + 0.8*leaf;
            float3 green = lerp(float3(0.009,0.022,0.008),float3(0.053,0.079,0.026),leaf);
            result = lerp(result,green,1.0-smoothstep(top-0.18,top+0.18,p.y));
        }
    } else {
        result += input.accent.rgb * (crown * input.extra.z * 0.72);
    }
    return result;
}
