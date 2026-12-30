/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */

// Store a planar pose as x, z, cos(yaw), sin(yaw).
float2 RoadToCar(float2 worldDelta, float2 basis)
{
    return float2(dot(worldDelta, basis), dot(worldDelta, float2(-basis.y, basis.x)));
}

float BodyCoverage(float2 p, float2 halfExtent, float blur)
{
    float2 q = abs(p) - halfExtent + 0.26;
    float sd = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - 0.26;
    return 1.0 - smoothstep(-blur, blur, sd);
}

// Project the top of the cabin from a raised light onto the flat road.
// Stretch a soft footprint between this projection and the tire contacts.
float CabinShadow(float2 p, float4 car, float3 lamp)
{
    float2 delta = car.xy - lamp.xz;
    float range = dot(delta, delta);
    float falloff = 1.0 - smoothstep(25.0, 400.0, range);
    float2 offset = RoadToCar(delta, car.zw) * (1.18 / (lamp.y - 1.18));
    float2 cabin = float2(0.0, 0.26) + offset;
    float u = saturate(dot(p, cabin) / max(dot(cabin, cabin), 0.01));
    float2 extent = lerp(float2(0.90, 2.10), float2(0.78, 1.25), u);
    return falloff * BodyCoverage(p - cabin * u, extent, 0.14 + 0.40 * u);
}

float3 LampPair(float2 p, float2 viewXZ, float viewY, float wet, float rough)
{
    bool front = p.y < 0.0;
    float along = abs(p.y) - (front ? 2.18 : 2.16);
    float reach = front ? 16.0 : 4.0;
    float gate = smoothstep(-0.2, 0.4, along) * (1.0 - smoothstep(reach * 0.6, reach, along));
    float width = (front ? 0.52 : 0.42) + max(along, 0.0) * (front ? 0.23 : 0.4);
    float height = front ? 0.56 : 0.69;
    float side = front ? 0.62 : 0.58;
    float2 across = float2(-side, side) - p.x;
    float2 radius2 = across*across + along*along + height*height;
    float2 beam = exp2(-1.45 * across*across / (width*width));
    // View reflected about the horizontal road normal in car space.
    float2 rv = (-viewXZ.x * across + (front ? -along : along)*viewXZ.y + height*viewY)
              * rsqrt(radius2);
    float2 gloss = pow(saturate(rv), lerp(96.0, 14.0, rough));
    float2 energy = gate * beam * (0.32 + gloss * (1.0 + 2.0 * wet)) / (1.0 + radius2);
    return (front ? float3(1.0,0.82,0.50) : float3(0.64,0.025,0.045)) * (energy.x + energy.y);
}

float4 TrafficOnRoad(float2 world, float3 V, float wet, float rough)
{
    float shade = 0.0;
    float3 light = 0.0;
    uint count = min((uint)round(max(gMotionParams.x, 0.0)), MotionCapacity);
    uint heroIdx = (uint)round(max(gMotionParams.y, 0.0));
    [loop] for (uint j = 0u; j < count; ++j) {
        if (j == heroIdx) continue;
        BodyPose pose = gMotion[j].current;
        float2 yawVec = float2(pose.zRow.z, -pose.xRow.z);
        float yawLen2 = dot(yawVec, yawVec);
        if (yawLen2 < 1e-4) continue; // Empty or inactive vehicle slot.
        float2 basis = yawVec * rsqrt(yawLen2);
        float4 car = float4(pose.xRow.w, pose.zRow.w, basis.x, basis.y);
        float2 delta = world - car.xy;
        if (dot(delta, delta) > 400.0) continue;
        float2 p = RoadToCar(delta, car.zw);
        if (gTrafficOptions.x > 0.5 && dot(p, p) < 49.0) {
            float contact = BodyCoverage(p, float2(0.97, 2.14), 0.32);
            float arch = CabinShadow(p, car, gLightPos[0].xyz);
            float lamp = CabinShadow(p, car, gLightPos[2].xyz);
            if (Daylight()) {
                float2 offset = RoadToCar(gSun.xz / gSun.y, car.zw);
                arch = BodyCoverage(p + offset, float2(0.94, 1.90), 0.60);
                lamp = 0.0;
            }
            shade = max(shade, 0.82 * contact + (1.0 - contact) * (0.20 * arch + 0.16 * lamp));
        }
        if (!Daylight() && gTrafficOptions.y > 0.5)
            light += LampPair(p, RoadToCar(V.xz, car.zw), V.y, wet, rough);
    }
    return float4(light, shade);
}
