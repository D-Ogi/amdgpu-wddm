// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once
#include "bench_common.h"
#include "traffic_sim.h"
#include <cmath>
#include <algorithm>

namespace nagi {
// Both poses use the current frame origin. The previous projection
// already accounts for the camera motion during the shutter interval.
inline bool PackTraffic(const std::vector<traffic::Vehicle>& cars, float origin,
                        FrameCB& frame, std::string& error) {
    if (cars.size() > std::size(frame.vehiclePrev)) {
        error = "Traffic exceeds the frame limit of " + std::to_string(NAGI_TRAFFIC_LIMIT) +
                " background vehicles plus the hero. Received " + std::to_string(cars.size()) + " vehicles.";
        return false;
    }
    unsigned heroes=0;
    for (const auto& car:cars) heroes += car.id==traffic::kHeroId;
    if (heroes!=1) {
        error = "Traffic needs exactly one hero vehicle.";
        return false;
    }
    for (auto& pose:frame.trafficPose) pose={};
    for (auto& pose:frame.vehiclePrev) pose={};
    unsigned next=1;
    for (const auto& car:cars) {
        const auto& p=car.current;
        const auto& before=car.previous;
        unsigned index=car.id==traffic::kHeroId ? 0 : next++;
        float z=p.z+origin;
        if (index) frame.trafficPose[index-1]={p.x,z,std::cos(p.yaw),std::sin(p.yaw)};
        else frame.stageCenter={p.x,p.y,z,p.yaw};
        float angle=before.yaw-p.yaw;
        float c=std::cos(angle), s=std::sin(angle);
        frame.vehiclePrev[index]={c,s,before.x-(p.x*c-z*s),before.z+origin-(p.x*s+z*c)};
    }
    return true;
}
namespace chase {
// Advance once per traffic step. Render samples never advance the spring.
struct Spring {
    float offset=0, rate=0;
    void Step(const traffic::Vehicle& car) {
        float acceleration=(car.current.speed-car.previous.speed)*120.f;
        rate+=(acceleration-3.6f*rate-3.24f*offset)/120.f;
        offset+=rate/120.f;
    }
};

// Build once before drawing. The current view and the shutter sample
// can then use the same path in either order, even after a seek.
struct LagTrack {
    static constexpr int ticks=15*120;
    float samples[ticks+1]{};

    template<class VehicleAtTick>
    void Build(VehicleAtTick vehicle) {
        Spring spring{};
        for(int i=1;i<=ticks;++i) {
            spring.Step(vehicle(i));
            samples[i]=spring.offset;
        }
    }

    float At(double seconds) const {
        double tick=std::clamp(seconds*120.,0.,double(ticks));
        int i=int(tick);
        if(i==ticks)return samples[i];
        return samples[i]+float(tick-i)*(samples[i+1]-samples[i]);
    }
};

} // namespace chase

struct DriveShot {
    traffic::Vehicle hero{};
    float origin=0, lag=0, previousLag=0;
    uint32_t RoadStep() const { return uint32_t(origin*StreetTile::ticks/80.f); }
};

// One simulation per renderer. Build the spring before the timer starts.
struct DrivePlayback {
    traffic::TrafficSim sim;
    chase::LagTrack track{};
    std::vector<traffic::Vehicle> cars;
    DriveShot shot{};

    explicit DrivePlayback(const traffic::Config& cfg) : sim(cfg) {
        cars.reserve(sim.Vehicles().size());
        track.Build([&](int) { sim.Step(); return sim.Hero(); });
        sim.Reset();
    }

    bool Sample(double time, std::string& error) {
        sim.SampleAt(time,cars);
        auto hero=std::find_if(cars.begin(),cars.end(),[](const auto& v){return v.id==traffic::kHeroId;});
        if(hero==cars.end()) {
            error="Traffic has no hero vehicle.";
            return false;
        }
        shot={*hero,std::max(0.f,-2.20f-hero->current.z),track.At(time),track.At(time-traffic::kFixedDt)};
        return true;
    }
};
} // namespace nagi
