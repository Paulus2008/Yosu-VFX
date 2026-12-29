#pragma once

#include "backend/RenderCore/Scene3D/SceneGpu.h"
#include "backend/Simulation/Deformable/DeformableModel.h"

#include <array>
#include <vector>

// Cloth, ropes and soft bodies at a step on the GPU (Shaders/Simulation/deform.glsl).
struct DeformerState {
    static constexpr std::int32_t BodyWords = 64;
    using Rows = std::vector<std::array<std::int32_t, 3>>;
    DeformableModelHandle model;
    std::int32_t bodies = 0; // rigid ones they push, room for
    Rows rows;               // which body each row of `pushes` is of: BodyRecord::key
    GpuBuffer state;         // DeformableModel::stateFloats
    GpuBuffer pushes;        // what each body felt in the last step and how it gave way

    bool isEmpty() const noexcept { return !model || model->points.empty(); }
    std::uint64_t bytes() const noexcept { return state.size + pushes.size; }
};
