/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
static float StreetZ(float z, float travel, float span) {
    // Keep an interval behind the camera so the reset is out of view.
    const float v = z + travel;
    return v - span * std::floor((v + span - 16.0f) / span);
}

static Float3 DrivePos(float distance, float z, float lateral, float y) {
    return { RoadCenterX(z - distance) + lateral, y, z };
}

struct DriveView { Float3 eye, target; };
#include "chase_camera.inl"
static DriveView ConcertBaseCamera(float distance) {
    // Look down the tangent with a little anticipation of the next bend.
    const float turn = RoadSlope(kHeroCarZ - distance);
    const float offset = 2.75f / std::sqrt(1.0f + turn * turn);
    const Float3 eye = DrivePos(distance, 3.90f, kHeroCarLat + offset, 1.24f);
    const Float3 ahead = DrivePos(distance, -45.0f, 1.8f, 5.15f);
    return {eye, {0.72f * (eye.x - 48.9f * turn - 3.3f) + 0.28f * ahead.x, ahead.y, ahead.z}};
}

static DriveView DriveCamera(float distance) {
    // Keep the chase offset in the road frame. A fixed world Z gap moves
    // the camera towards the bumper as the tangent changes.
    const float z = kHeroCarZ - distance;
    const Float3 anchor = DrivePos(distance,kHeroCarZ,kHeroCarLat,0.f);
    const float yaw = RoadYaw(z);
    const Float3 eye = Add3(anchor,RotateYLocal({2.54f,1.24f,7.15f},yaw));
    const float bend = RoadCenterX(z-44.f) - RoadCenterX(z) + 44.f*RoadSlope(z);
    const Float3 aim = RotateYLocal({-3.55f + 0.12f*bend,3.91f,-51.f},yaw);
    return {eye,Add3(eye,aim)};
}

static float TrafficZ(float z, float lateral, float distance) {
    // Oncoming cars pass on the left. The inside lane holds pace with
    // the camera car. Only the outside lane is overtaken.
    float speed = lateral < 0.f ? 1.875f : lateral > 5.f ? 0.125f : 0.f;
    return StreetZ(z, distance * speed, 200.f);
}

struct CarPose { Float3 p; float yaw; };
static CarPose Pose(unsigned car, float d) {
    if (!car) return {DrivePos(d,kHeroCarZ,kHeroCarLat,0), RoadYaw(kHeroCarZ-d)+kHeroCarDriftYaw};
    const auto& spec = kTraffic[car-1];
    const float z = TrafficZ(spec.z,spec.lat,d);
    return {DrivePos(d,z,spec.lat,0), RoadYaw(z-d) + (spec.oncoming ? kPi : 0.f)};
}

static void VehicleHistory(float d, FrameCB& frame) {
    static_assert(std::size(kTraffic) <= std::size(FrameCB{}.trafficPose));
    frame.trafficOptions = {1,1,0,0};
    static_assert(1+std::size(kTraffic) <= std::size(FrameCB{}.vehiclePrev));
    for (unsigned j = 0; j <= std::size(kTraffic); ++j) {
        const auto now = Pose(j,d), prev = Pose(j,d-kStreetStep);
        if (j) frame.trafficPose[j-1] = {now.p.x, now.p.z, std::cos(now.yaw), std::sin(now.yaw)};
        if (std::abs(now.p.z-prev.p.z)>100.f) {
            frame.vehiclePrev[j] = {};
            continue;
        }
        float turn = prev.yaw-now.yaw;
        const Float3 offset = Sub3(prev.p, RotateYLocal(now.p,turn));
        frame.vehiclePrev[j] = {std::cos(turn),std::sin(turn),offset.x,offset.z+kStreetStep};
    }
}

// Store fully computed instances once. The destination can be mapped
// write-combined memory. Do not fetch any data back from it.
void BuildDriveInstances(const SceneGeometry& scene, const FrameCB& frame, void* dst) {
    const float distance = frame.stageParams.w;
    const Float3 hero{frame.stageCenter.x, frame.stageCenter.y, frame.stageCenter.z};
    const float yaw = frame.stageCenter.w;
    auto* out = static_cast<unsigned char*>(dst);
    for (InstanceData id : scene.solidInstances) {
        const int mesh = int(id.extra.x < -0.5f ? -id.extra.x-100.0f : id.extra.x);
        const float z0 = id.posScale.z;
        const float lat = id.posScale.x - RoadCenterX(z0);
        auto place = [&](Float3 p, float angle) {
            id.posScale = {p.x, p.y, p.z, id.posScale.w};
            id.rotPhase.x = angle;
        };
        if (mesh == 4 || mesh == 11) {
            place(hero, yaw);
        } else if (scene.simulatedTraffic && (mesh==13 || (mesh==5 && id.extra.y<1.5f))) {
            const unsigned slot=unsigned(id.extra.z)-(mesh==13 ? 1u : 2u);
            const auto& car=frame.trafficPose[slot];
            if (car.z==0.f && car.w==0.f) place({0,-10000.f,0},0.f);
            else {
                place({car.x,0.f,car.y},std::atan2(car.w,car.z));
                if (mesh==5) id.extra.w=id.rotPhase.z=car.z<0.f ? 1.f : 0.f;
            }
        } else if (mesh == 13) {
            const auto pose = Pose(unsigned(id.extra.z),distance);
            place(pose.p,pose.yaw);
        } else if (mesh == 5 && id.extra.y < 1.5f) {
            const auto pose = Pose(unsigned(id.extra.z)-1u,distance);
            place(pose.p,pose.yaw);
        } else if (mesh == 1 && id.extra.y == 3.f && scene.streetWorld) {
            // Keep the distant skyline beyond the road, including its
            // widest bend. The same transform applies to the mirror pass.
            id.posScale.x = -118.f + .52f*(id.posScale.x+102.f);
            id.posScale.z = z0 + (distance > .5f*kStreetMeters ? distance-kStreetMeters : distance);
        } else if (mesh == 5 && id.extra.y == 2.f) {
            // The deck, both pylons and their reflection share one world
            // origin. Change laps only when the bridge is out of sight.
            float origin = distance > .5f*kStreetMeters ? distance-kStreetMeters : distance;
            id.posScale.z = scene.streetWorld ? z0 + origin : 0.f;
        } else if (mesh == 3 && id.extra.y == 0.f) {
            const int rank = int(id.rotPhase.y);
            const int base = int(std::floor((distance-2.f)/32.f));
            const float z = StreetZ(-18.f,distance,32.f) - 32.f * float(rank);
            place(DrivePos(distance,z,0,0),RoadYaw(z-distance));
            // The ring of instances advances, but each arch keeps its finish.
            id.extra.w = float((base + rank + 50) % 50);
            id.colorEmissive = ((base+rank)%2 == 0) ? Float4{.04f,.92f,1.f,1.f} : Float4{1.f,.78f,.28f,1.f};
        } else if (mesh == 3 && id.extra.y == 4.f) {
            // The barrier spans -285 to +24 m. Wrap behind the camera.
            const float z = StreetZ(z0, distance, 300.f);
            place(DrivePos(distance,z,10.905f,0),RoadYaw(z-distance));
        } else if (mesh == 3 || (mesh == 1 && id.extra.y < 2.5f)) {
            const float z = StreetZ(z0, distance, 320.0f);
            place(DrivePos(distance,z,lat,id.posScale.y), RoadYaw(z-distance) + id.rotPhase.x - RoadYaw(z0));
        } else if (mesh == 12) {
            // The light and the corresponding vehicle or lamp share one anchor.
            const float baseZ = id.extra.z;
            const float side = id.extra.w;
            if (id.extra.y == 0.f) {
                const float z = StreetZ(baseZ, distance, 320.0f);
                place(Add3(DrivePos(distance,z,0,0), RotateYLocal({side*3.12f,6.82f,0},RoadYaw(z-distance))),0);
            } else if (id.extra.y == 1.f) {
                const float z = TrafficZ(baseZ, -1.f, distance);
                const float angle = RoadYaw(z-distance) + kPi;
                place(Add3(DrivePos(distance,z,id.rotPhase.z,0), RotateYLocal({side*0.62f,0.56f,-2.18f},angle)),angle);
            } else {
                place(Add3(hero,RotateYLocal({side*0.68f,0.50f,-2.16f},yaw)),yaw);
            }
        }
        std::memcpy(out, &id, sizeof(id));
        out += sizeof(id);
    }
}
