// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once
#include <cstdint>

namespace nagi::traffic {
// Metres, seconds and radians. World coordinates before camera rebasing.
// +X right, +Y up, -Z forward. Apply body roll, pitch, then yaw.
// Positive roll raises the right side, pitch raises the nose, yaw turns right.
enum class Model : std::uint32_t {
    GT, SilverCoupe, OrangeSUV, Classic, YellowCoupe, DarkSUV, Sedan, Van,
    Hatchback, Estate, Pickup
};
enum Light : std::uint32_t {
    Head = 1u, Tail = 2u, Brake = 4u, Left = 8u, Right = 16u, Reverse = 32u
};
struct Wheel {
    float steer;       // positive to the right
    float spin;        // positive forward, continuous across full turns
    float compression; // metres up from nominal hub in the body frame
};
struct Pose {
    float x, y, z; // body origin at road level at rest, midway between axles
    float yaw, pitch, roll;
    float speed;   // signed forward speed in m/s
    Wheel wheels[4]; // front left, front right, rear left, rear right
    std::uint32_t lights; // active bits, including current indicator phase
};
struct Vehicle {
    std::uint32_t id; // stable across frames, unique in the scene
    Model model;
    std::uint32_t appearanceSeed;
    Pose previous, current; // previous = current on spawn, reset or teleport
};
} // namespace nagi::traffic
