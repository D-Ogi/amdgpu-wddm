// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef NAGI_WHEEL_HISTORY
#define NAGI_WHEEL_HISTORY
#include "wheel_pose.h"
#ifdef __cplusplus
namespace nagi::vehicle {
using WheelIndex = unsigned int;
#else
typedef uint WheelIndex;
#endif
// Invert the current rigid transform of a depth sample. Both poses
// already share the same origin. The camera transform is applied later.
inline float3 WorldToBody(float3 p, BodyPose pose)
{
    float x=p.x-pose.xRow.w, y=p.y-pose.yRow.w, z=p.z-pose.zRow.w;
    float3 q;
    q.x=x*pose.xRow.x+y*pose.yRow.x+z*pose.zRow.x;
    q.y=x*pose.xRow.y+y*pose.yRow.y+z*pose.zRow.y;
    q.z=x*pose.xRow.z+y*pose.yRow.z+z*pose.zRow.z;
    return q;
}

inline float3 WheelHistory(float3 p, MotionPair car, WheelIndex k, bool spin)
{
    float3 q=WorldToBody(p,car.current);
    WheelPose wheel=car.current.wheels[k];
    WheelPose prior=car.previous.wheels[k];
    if(!spin) {
        wheel.rotation.x=prior.rotation.x=1;
        wheel.rotation.y=prior.rotation.y=0;
    }
    float x=q.x-wheel.hub.x, y=q.y-wheel.hub.y, z=q.z-wheel.hub.z;
    float4 r=wheel.rotation;
    float unsteered=r.z*z-r.w*x;
    q.x=r.z*x+r.w*z;
    q.y=r.x*y-r.y*unsteered;
    q.z=r.y*y+r.x*unsteered;
    return BodyToWorld(WheelToBody(q,prior,1),car.previous,1);
}
static const WheelIndex MotionCapacity = 256u;
static const WheelIndex CaliperBase = MotionCapacity * 5u;
static const WheelIndex MotionCodeCount = CaliperBase + 4u;
#ifdef __cplusplus
static_assert(MotionCodeCount <= 2048u, "Motion IDs must be exact in binary16");
#endif
// Slots 0..255 have a body and four wheels. Only slot 0 (hero)
// has separate calipers. All 1284 negative integers fit binary16.
inline float MotionAlpha(WheelIndex car, WheelIndex part)
{
    if(car>=MotionCapacity || part>8u || (car!=0u && part>4u)) return 0.0f;
    return -float(part<5u ? car*5u+part+1u : CaliperBase+part-4u);
}
inline WheelIndex MotionSlot(WheelIndex code)
{
    return code<CaliperBase ? code/5u : 0u;
}
inline WheelIndex MotionPart(WheelIndex code)
{
    return code<CaliperBase ? code%5u : code-CaliperBase+5u;
}
inline float3 PartHistory(float3 p, MotionPair car, WheelIndex part)
{
    if(part==0u) return BodyToWorld(WorldToBody(p,car.current),car.previous,1);
    WheelIndex k=(part-1u)%4u;
    return WheelHistory(p,car,k,part<=4u);
}
#ifdef __cplusplus
} // namespace nagi::vehicle
#endif
#endif

