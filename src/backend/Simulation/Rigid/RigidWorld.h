#pragma once

#include "RigidFlow.h"
#include "RigidForces.h"
#include "RigidFrame.h"

#include "backend/Simulation/SimulationParameters.h"

#include <memory>
#include <vector>

// What a world is made of. All of it holds from its first step to its last.
struct RigidObjectSetup {
    std::int32_t object = 0; // whose materials its pieces wear (RigidLayout::Body)
    RigidSolidHandle solid;  // in one piece
    RigidMotionKind kind = RigidMotionKind::Active;
    RigidShapeKind shape = RigidShapeKind::Automatic;
    float density = 1000.0F; // kg / m^3
    float mass = 0.0F;       // kg, of all of it; 0: by the density
    float friction = 0.6F;
    float bounce = 0.2F;
    float linearDamping = 0.02F;
    float angularDamping = 0.05F;
    Vec3 velocity;
    Vec3 spin; // rad / s
    bool asleep = false;       // until something touches it
    std::int32_t release = 0;  // Active: follows its animation up to this step
    // How it breaks.
    bool fractured = false;
    bool onImpact = false;     // whole until an impulse of `threshold`
    float threshold = 0.0F;    // N s
    float chunkImpulse = 0.0F; // that cracks a chunk (RigidFracture::clusters); 0: none does
    RigidFracture fracture;
    bool glued = false;
    float glueImpulse = 0.0F;  // that breaks a bond of average size; 0: none does
    float glueForce = 0.0F;    // N, the same
    float glueRadius = 0.5F;   // metres around a hit that feel it
    std::optional<SimulationField> strength; // x that of the bonds, place by place at rest; 0: loose
};
struct RigidJointSetup {
    RigidJointKind kind = RigidJointKind::Hinge;
    std::int32_t a = 0;  // rows of RigidWorldSetup::objects
    std::int32_t b = -1; // -1: the world
    Vec3 point;          // at rest
    Vec3 otherPoint;     // Spring: where it holds b
    Vec3 axis{0.0F, 1.0F, 0.0F};
    float breakImpulse = 0.0F; // of a step; 0: never
    float breakForce = 0.0F;
    float frequency = 2.0F; // Spring, Hz
    float damping = 0.2F;   // of the critical one
    float low = 0.0F;       // rad or metres; both 0: free
    float high = 0.0F;
    float reach = 0.0F; // Glue to the world: pieces this near to the point are held too
    std::optional<SimulationField> strength; // that glue: x what holds each of them
};
struct RigidWorldSetup {
    std::vector<RigidObjectSetup> objects;
    std::vector<RigidJointSetup> joints;
    bool ground = true;
    float groundHeight = 0.0F;
    float groundFriction = 0.7F;
    float groundBounce = 0.1F;
    float seconds = 1.0F / 24.0F; // of a step
    std::int32_t substeps = 4;
    std::int32_t velocityIterations = 10;
    std::int32_t positionIterations = 3;
    bool sleeping = true;
};

// What may change from one step to the next.
struct RigidDrive {
    struct Force {
        ForceRecord record;             // Explosion: `kind` Blast, speed per second
        std::optional<SimulationField> field;
        std::vector<std::uint8_t> acts; // by object
    };
    static constexpr std::int32_t Blast = 7; // ForceRecord::kind, besides ForceKind
    Vec3 gravity{0.0F, -9.81F, 0.0F};
    std::vector<Force> forces;
    std::vector<Mat4> places; // by object: what its animation makes of the shape at rest
    std::vector<RigidFlow> flows; // by body of the frame before; empty: nothing flows round them
};

// Rigid bodies that fall, collide, hang on each other and break, solved by Jolt Physics.
// The same setup and drives give the same bits, on any number of threads. One caller at
// a time; Jolt and its headers stay in RigidWorld.cpp.
//
// Glue is no constraint: pieces that hold together are one body. An impulse is spread over
// the bonds around the hit, those too weak for it break, and what no longer hangs together
// falls into bodies of its own. A hit takes no more out of the other body than the bonds
// could bear.
class RigidWorld final {
public:
    explicit RigidWorld(RigidWorldSetup setup);
    ~RigidWorld();
    RigidWorld(const RigidWorld&) = delete;
    RigidWorld& operator=(const RigidWorld&) = delete;

    // The bodies now, without events.
    RigidFrame frame() const;
    // One frame on.
    RigidFrame step(const RigidDrive& drive);

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
