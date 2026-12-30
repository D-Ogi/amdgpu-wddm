// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef NAGI_WHEEL_POSE_H
#define NAGI_WHEEL_POSE_H
#ifdef __cplusplus
#include "traffic_vehicle_mesh.h"
#include <cmath>
#include <cstddef>
namespace nagi::vehicle {
using float3 = Float3;
using float4 = Float4;
#endif

// Pack angles once per wheel and pose. Use the same rotation on normals.
// The hub is in the chassis frame, before roll, pitch and yaw.
struct WheelPose {
    float4 rotation; // cos spin, sin spin, cos steer, sin steer
    float4 hub;
};

inline float3 WheelToBody(float3 p, WheelPose wheel, float w)
{
    float4 r = wheel.rotation;
    float y = r.x*p.y + r.y*p.z;
    float z = r.x*p.z - r.y*p.y;
    float3 q;
    q.x = r.z*p.x - r.w*z + w*wheel.hub.x;
    q.y = y + w*wheel.hub.y;
    q.z = r.w*p.x + r.z*z + w*wheel.hub.z;
    return q;
}

struct BodyPose {
    float4 xRow;
    float4 yRow;
    float4 zRow;
    WheelPose wheels[4];
};
struct MotionPair {
    BodyPose current;
    BodyPose previous;
};
inline float PoseRow(float4 r, float3 p, float w)
{
    return r.x*p.x + r.y*p.y + r.z*p.z + r.w*w;
}
inline float3 BodyToWorld(float3 p, BodyPose pose, float w)
{
    float3 q;
    q.x = PoseRow(pose.xRow,p,w);
    q.y = PoseRow(pose.yRow,p,w);
    q.z = PoseRow(pose.zRow,p,w);
    return q;
}

#ifdef __cplusplus
inline WheelPose PackWheel(WheelLayout spec, const traffic::Pose& pose, unsigned index)
{
    const auto& wheel = pose.wheels[index];
    const float steer = index < 2 ? wheel.steer : 0.f;
    return {{std::cos(wheel.spin), std::sin(wheel.spin), std::cos(steer), std::sin(steer)},
            {index % 2 ? spec.halfTrack : -spec.halfTrack,
             spec.wheelRadius + wheel.compression,
             (index < 2 ? -0.5f : 0.5f)*spec.wheelbase, 0.f}};
}
// Compose roll (+Z), pitch (+X), yaw (-Y) once per pose.
inline BodyPose PackBody(WheelLayout spec, const traffic::Pose& p, float origin)
{
    const float a=std::cos(p.roll), b=std::sin(p.roll);
    const float c=std::cos(p.pitch), d=std::sin(p.pitch);
    const float e=std::cos(p.yaw), f=std::sin(p.yaw);
    BodyPose result{};
    result.xRow={e*a-f*d*b, -e*b-f*d*a, -f*c, p.x};
    result.yRow={c*b, c*a, -d, p.y};
    result.zRow={f*a+e*d*b, -f*b+e*d*a, e*c, p.z+origin};
    for(unsigned i=0;i<4;++i) result.wheels[i]=PackWheel(spec,p,i);
    return result;
}
inline MotionPair PackMotion(const traffic::Vehicle& car, float currentOrigin)
{
    const auto spec=GetWheelLayout(car.model);
    return {PackBody(spec,car.current,currentOrigin),PackBody(spec,car.previous,currentOrigin)};
}
static_assert(sizeof(MotionPair)==352);
static_assert(offsetof(MotionPair,current)==0 && offsetof(MotionPair,previous)==176);
static_assert(sizeof(BodyPose)==176);
static_assert(offsetof(BodyPose,xRow)==0 && offsetof(BodyPose,yRow)==16);
static_assert(offsetof(BodyPose,zRow)==32 && offsetof(BodyPose,wheels)==48);
static_assert(offsetof(WheelPose,rotation)==0 && offsetof(WheelPose,hub)==16);
static_assert(sizeof(WheelPose) == 32);
} // namespace nagi::vehicle
#endif
#endif
