#pragma once

#include "RigidSolid.h"

#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

// Where a body is and how it moves: a point p of the shape at rest is at
// rotation * p + position now.
struct RigidMotion {
    float rotation[4] = {0.0F, 0.0F, 0.0F, 1.0F}; // quaternion, w last
    Vec3 position;
    Vec3 centre;   // of its mass, in the world
    Vec3 velocity; // of that, m / s
    Vec3 spin;     // rad / s

    Mat4 place() const;
    // Where it gets to within `seconds` if nothing stops it: what its velocity says.
    Mat4 placeAfter(float seconds) const;
    Vec3 velocityAt(const Vec3& point) const { return velocity + cross(spin, point - centre); }
};
static_assert(sizeof(RigidMotion) == 64, "written to files as it is");

// How it gives way to a force, in the world: 1 / mass and 1 / inertia; 0: it does not.
struct RigidYield {
    float mass = 0.0F;
    float inertia[3][3] = {};
};

// Which pieces make up which body. The same one for all frames between two breaks.
struct RigidLayout {
    struct Body {
        std::int32_t object = 0; // of the simulation: its materials
        std::int32_t solid = 0;
        std::int32_t first = 0; // of `pieces`
        std::int32_t count = 0;
    };
    std::vector<RigidSolidHandle> solids;
    std::vector<Body> bodies;
    std::vector<std::int32_t> pieces; // of the solid of their body
};

// Something broke or hit something: where debris comes from.
struct RigidEvent {
    enum Kind : std::int32_t { Break = 0, Impact = 1 };
    Vec3 point;
    float area = 0.0F; // of the crack, m^2; of an impact a square of the size of the smaller body
    Vec3 normal;
    float impulse = 0.0F; // N s
    Vec3 velocity;
    std::int32_t kind = Break;
    std::int32_t object = 0;
};
static_assert(sizeof(RigidEvent) == 52, "written to files as it is");

// All bodies of a simulation at one step.
struct RigidFrame {
    std::int32_t step = 0;
    std::shared_ptr<const RigidLayout> layout;
    std::vector<RigidMotion> motions; // by RigidLayout::bodies
    std::vector<RigidEvent> events;   // of the way here from the step before
    std::vector<RigidYield> yields;   // by body; empty: it comes from a file, where nothing pushes it any more

    std::size_t bytes() const noexcept { return motions.size() * sizeof(RigidMotion) + events.size() * sizeof(RigidEvent) + yields.size() * sizeof(RigidYield); }
    bool sameMotion(const RigidFrame& o) const { // bit by bit
        const auto same = [](const auto& a, const auto& b) {
            return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(a[0])) == 0);
        };
        return step == o.step && same(motions, o.motions) && same(events, o.events) && layout && o.layout && same(layout->bodies, o.layout->bodies) &&
               same(layout->pieces, o.layout->pieces);
    }
};
using RigidFrameHandle = std::shared_ptr<const RigidFrame>;
