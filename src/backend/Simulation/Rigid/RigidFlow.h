#pragma once

#include "RigidFrame.h"

#include "backend/Simulation/SimulationRecipe.h"

#include <cstdint>
#include <vector>

// What air, liquid, grains and what bends round a body are doing (std430, Shaders/body_probe.comp).
// It is measured on the GPU, and what it does to the body is worked out in small steps
// next to its collisions: so neither a light body nor a strong wind lets it swing up.
struct RigidFlow {
    Vec3 air;             // mean velocity round it, m / s
    float push = 0.0F;    // x what air does; 0: there is none
    Vec3 turn;            // rad / s, of the air
    float level = 0.0F;   // height of the liquid at its middle, metres
    Vec3 liquid;          // mean velocity of that round it
    float density = 0.0F; // of the liquid, kg / m^3; 0: there is none
    float slope[2] = {};  // of its surface along x and z
    float unused[2] = {};
    Vec3 press;           // force of the grains that touch it, N
    float touched = 0.0F; // 1: something does
    Vec3 twist;           // its torque round the centre of the mass, N m
    float free = 0.0F;
    Vec3 drift;           // mean velocity of that
    float weight = 0.0F;  // how much of it there is
    Vec3 pull;            // force of cloth, ropes and soft bodies: they reckon with the body giving way, N
    float held = 0.0F;    // 1: there are some
    Vec3 wrench;          // its torque round the centre of the mass, N m
    float unusedWrench = 0.0F;
    Vec3 kick;            // what it became faster in the step before than it was thought to be, m / s
    float unusedKick = 0.0F;
    Vec3 whirl;           // rad / s, as that
    float unusedWhirl = 0.0F;
    Vec3 shift;           // how much farther it got, m
    float unusedShift = 0.0F;
    Vec3 twirl;           // rad
    float unusedTwirl = 0.0F;
};
static_assert(sizeof(RigidFlow) == 208, "std430 layout of RigidFlow");

// Air, a liquid or grains push its bodies, which are in the way of it.
bool isTwoWay(const SimulationMoment& moment);

// The bodies of such a simulation go hand in hand with what flows round them: those of a
// step follow from the flow of the step before, and that from them.
class BodyExchange {
public:
    virtual ~BodyExchange() = default;
    // The bodies at `step`; null: the flow of the step before is missing.
    virtual RigidFrameHandle solved(const SimulationRecipe& recipe, std::int32_t step) = 0;
    // The flow round each of solved(step). What is known already stays.
    virtual void feed(const SimulationRecipe& recipe, std::int32_t step, std::vector<RigidFlow> flows) = 0;
    // The flow was wrong: all begins again.
    virtual void forget(const SimulationRecipe& recipe) = 0;
};
