#pragma once

#include "backend/RenderCore/Scene3D/SceneGpu.h"
#include "backend/Simulation/SimulationFrame.h"

#include <array>
#include <cstdint>

// Sand or snow at a step on the GPU (Shaders/Simulation/grains.glsl). What is seen of it,
// and baked, are the particles of a system (ParticleSystem); this is what it takes to go on.
struct GrainState {
    static constexpr std::size_t Words = 23;     // of a grain
    static constexpr std::size_t PushWords = 24; // of a body

    SimulationGrid grid;     // whole blocks; only those round grains have memory
    std::int32_t room = 0;   // for so many grains
    std::int32_t bodies = 0; // rigid ones it pushes
    float spare = 1.0F;      // of what seems to be needed: more after it was not enough
    GpuBuffer grains;        // Words streams of `room`
    GpuBuffer head;          // counts, workgroups
    GpuBuffer pushes;        // what each body felt in the last step

    // What the GPU says about a step once it is done.
    static constexpr std::size_t Reports = 8;
    struct Sent {
        std::uint64_t frame = 0; // submission; 0: none yet
        std::int32_t step = 0;
    };
    GpuBuffer reports; // mapped: count, blocks there was no room for
    std::array<Sent, Reports> sent{};
    // Up to the latest step done with submission `finished`: more than none, and all since is wrong.
    std::uint32_t lost(std::uint64_t finished) const;

    bool isEmpty() const noexcept { return grid.isEmpty(); }
    std::uint64_t bytes() const noexcept { return grains.size + head.size + pushes.size; }
};
