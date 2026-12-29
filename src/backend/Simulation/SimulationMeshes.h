#pragma once

#include "backend/Scene3D/Model/MeshData.h"

#include <cstdint>
#include <memory>
#include <vector>

// A mesh a simulation has made, in its space.
struct MovingMesh {
    MeshHandle mesh; // null: there is none
    MeshHandle next; // the same vertices where they will be a frame later
    std::vector<float> velocities; // 3 a vertex, m / s
};
struct DeformedMesh : MovingMesh {
    std::vector<std::int32_t> materials; // of its subMeshes
};

// What is seen of a simulation as meshes at a step, besides rigid bodies.
struct SimulationMeshes {
    std::int32_t step = 0;
    std::uint64_t content = 0; // equal: the same meshes
    MovingMesh liquid; // the surface round it; its uv.x: how much it foams
    std::vector<DeformedMesh> deformables; // by SimulationMoment::Deformer::objects
};
using SimulationMeshesHandle = std::shared_ptr<const SimulationMeshes>;
