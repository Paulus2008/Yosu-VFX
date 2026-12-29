#pragma once

#include "backend/RenderCore/Compute/ComputePrograms.h"
#include "backend/Simulation/SimulationStep.h"

#include <vector>

// The blocks of a step on the GPU, bindings 0 to 6 of every solver
// (Shaders/Simulation/simulation.glsl): emitters, forces, colliders, sources, fields,
// triangles, distances.
class SimulationTables final {
public:
    static constexpr std::size_t Count = 7;

    explicit SimulationTables(SceneGpu& gpu) : gpu_(gpu) {}
    ~SimulationTables() { gpu_.destroy(surfaces_); }

    // The bindings hold until the submission of `frame` is done.
    bool upload(const SimulationStep& step, std::uint64_t frame, std::vector<ComputeBinding>* out, QString* error);

private:
    bool uploadSurfaces(const SimulationStep& step, std::uint64_t frame, QString* error);

    SceneGpu& gpu_;
    std::vector<SurfaceHandle> uploaded_; // what surfaces_ holds
    GpuBuffer surfaces_;                  // triangles, then distances
    VkDeviceSize distances_ = 0;          // offset in it
};
