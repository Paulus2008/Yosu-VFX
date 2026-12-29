#pragma once

#include "backend/Scene3D/Math/Matrix4.h"
#include "backend/Scene3D/Model/MeshData.h"

#include <cstdint>
#include <memory>
#include <vector>

// The shape of a rigid object as it lies at rest: one mesh in world space, cut into
// pieces that fill it without a gap. Bodies only move pieces about, so the mesh goes to
// the GPU once and a piece is a stretch of its indices.
struct RigidSolid {
    static constexpr std::int32_t Inside = -1;
    struct Range { // of the indices that wear one material
        std::int32_t part = 0; // which material of the object, or Inside: where it broke
        std::uint32_t first = 0;
        std::uint32_t count = 0;
    };
    struct Piece {
        Vec3 centre; // of its mass
        Vec3 low;
        Vec3 high;
        float volume = 0.0F;
        std::int32_t firstRange = 0;
        std::int32_t ranges = 0;
        std::int32_t firstPoint = 0;
        std::int32_t points = 0;
        bool closed = false; // it has an inside
        std::int32_t cluster = -1; // the chunk it belongs to; -1: a splinter of its own
    };
    struct Bond { // two pieces that touch
        std::int32_t a = 0;
        std::int32_t b = 0;
        Vec3 centre;
        Vec3 normal; // from a to b
        float area = 0.0F;
    };

    std::uint64_t key = 0;
    MeshHandle mesh;
    std::vector<Range> ranges;
    std::vector<Piece> pieces;
    std::vector<Vec3> points; // the convex hulls of the pieces are around these
    std::vector<Bond> bonds;
};
using RigidSolidHandle = std::shared_ptr<const RigidSolid>;

struct RigidPart {
    MeshHandle mesh;
    Mat4 place;
    std::int32_t material = 0;  // of the object: what its first triangles wear
    std::int32_t materials = 1; // more: one after another for each of the mesh's subMeshes
};
// All parts as one piece; null: nothing there.
RigidSolidHandle solidOf(const std::vector<RigidPart>& parts);

struct RigidFracture {
    std::int32_t pieces = 60;
    std::int32_t clusters = 0;  // chunks of many pieces, 0 = every piece alone
    float splinters = 0.0F;     // share of the pieces that lie between the chunks and go alone
    bool focused = false;       // small near `focus`, large away from it
    Vec3 focus;
    float spread = 0.5F;        // metres
    float uvScale = 1.0F;       // of the inside: uv units a metre
    std::uint32_t seed = 1;
};

// `whole` cut along the walls between random points (Voronoi). Closed meshes give closed
// pieces with flat walls inside, uvs over them in metres; open ones just fall apart. The
// same numbers give the same bits on any number of threads.
RigidSolidHandle shatter(const RigidSolid& whole, const RigidFracture& fracture);
