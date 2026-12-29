#pragma once

#include "backend/RenderCore/Scene3D/SceneGpu.h"
#include "backend/Simulation/SimulationFrame.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

// A liquid at a step on the GPU (Shaders/Simulation/liquid.glsl): its particles, and on
// the grid the flow and the distance to the surface, which a narrow band needs to go on.
struct LiquidState {
    SimulationGrid grid;
    std::int32_t room = 0; // for so many particles
    float spare = 1.0F;    // of what seems to be needed: more after it was not enough
    GpuBuffer particles;   // LiquidParticles::Words streams of `room`
    GpuBuffer head;        // counts, numbers of the solver, workgroups
    GpuBuffer flow;        // 3 floats a cell, on its lower faces, m / s
    GpuBuffer level;       // a float a cell: distance to the surface in cells, negative inside

    // What the GPU says about a step once it is done.
    struct Report {
        std::uint64_t frame = 0; // submission; 0: none yet
        std::int32_t step = 0;
        std::uint32_t particles = 0;
        std::uint32_t lost = 0; // more came than there is room for: the step is wrong
        std::uint32_t rounds = 0; // of the pressure, in the last part of the step
        std::uint32_t blocks = 0; // of 8^3 cells
        std::uint32_t held = 0;   // a narrow band: particles there would be without it,
        std::uint32_t poured = 0; // and should be
    };
    static constexpr std::size_t Reports = 8;
    struct Sent {
        std::uint64_t frame = 0;
        std::int32_t step = 0;
    };
    GpuBuffer reports; // mapped
    std::array<Sent, Reports> sent{};
    // The latest of those done with submission `finished`.
    Report report(std::uint64_t finished) const;

    bool isEmpty() const noexcept { return grid.isEmpty(); }
    std::uint64_t bytes() const noexcept { return particles.size + head.size + flow.size + level.size; }
};
