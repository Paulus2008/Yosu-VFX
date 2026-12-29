#pragma once

#include "backend/Scene3D/Math/Matrix4.h"

#include <cstdint>

// The noise of Shaders/Simulation/noise.glsl on the CPU: the same numbers up to rounding.

// Gradient noise that changes with `time` without drifting, about -1..1.
float turningNoise(const Vec3& point, float time, std::uint32_t channel);
// The curl of three of them: a flow without sources.
Vec3 curlNoise(const Vec3& point, float time);
// Octaves of it, each half as strong and twice as fine as the one before.
Vec3 turbulenceAt(const Vec3& point, float frequency, float time, int octaves);
