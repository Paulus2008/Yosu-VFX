#pragma once

#include "backend/Simulation/Fields/SimulationField.h"

#include <cstdint>
#include <vector>

// The forces of a simulation on the CPU: the same formulas as in
// Shaders/particles.comp, noise bit for bit in the same cells, so debris and dust fly in
// one wind.
struct RigidPush {
    Vec3 acceleration;     // m / s^2
    Vec3 flow;             // response times the speed of the flow
    float response = 0.0F; // 1 / s: how fast flows take it along
};
// Adds what `force` does to something at `place`; `field`: that of ForceRecord::Field.
void addForce(const ForceRecord& force, const std::optional<SimulationField>& field, const FieldPlace& place, RigidPush* push);
// `velocity` after `seconds` under `push`: exact while it holds.
Vec3 pushed(const Vec3& velocity, const RigidPush& push, float seconds);
