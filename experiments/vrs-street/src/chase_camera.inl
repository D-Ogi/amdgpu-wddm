// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
namespace chase {
inline float Ease(float a,float b,float t) {
    float x=std::clamp((t-a)/(b-a),0.f,1.f);
    return x*x*x*(10.f+x*(6.f*x-15.f));
}



// World coordinates. The renderer subtracts the same origin from this
// view, the previous view and the two vehicle poses.
inline DriveView View(const traffic::Pose& car,float t,float lag) {
    float side=Ease(1.25f,3.95f,t)*Ease(7.25f,4.55f,t);
    float right=2.54f+2.42f*side-1.6f*Ease(6.f,7.5f,t);
    float back=7.15f-5.79f*side+std::clamp(lag,-1.5f,2.f)*(1-side);
    float height=.85f+.39f*Ease(0,.4f,t)-.52f*side+.31f*Ease(11,15,t);
    Float3 eye=Add3({car.x,car.y,car.z},RotateYLocal({right,height,back},car.yaw));
    float lane=Ease(8,10,t), follow=(1-side)*(1-side);
    float pan=car.yaw+std::atan2(-right,back)+(.232f-.107f*lane)*follow-.025f*side;
    float pitch=std::atan2(.65f-height,std::hypot(right,back))+(.125f-.073f*lane)*follow;
    float c=std::cos(pitch);
    Float3 forward{std::sin(pan)*c,std::sin(pitch),-std::cos(pan)*c};
    return {eye,Add3(eye,Mul3(forward,40.f))};
}
} // namespace chase
