#pragma once

#include "backend/RenderCore/Scene3D/SceneGpu.h"
#include "backend/Simulation/SimulationFrame.h"

#include <array>
#include <cstdint>

// A volume at a step on the GPU. Its grid is a domain: only bricks of 8^3 cells that hold
// something, and those round them, have memory (Shaders/Volumes/bricks.glsl). `table` says
// where each brick lies in the atlases; the GPU gives the places out itself (VolumeBricks).
struct VolumeState {
    static constexpr std::int32_t Brick = VolumeFrame::Brick;
    static constexpr std::int32_t Across = 64;           // bricks of an atlas along x and y: broad, as drivers of NVIDIA lose
                                                         // the device in a copy of 256 x 256 x more than 2048
    static constexpr std::int32_t Layer = Across * Across; // room grows by whole layers

    SimulationGrid grid;
    std::int32_t room = 0; // places of the atlases; the first one stays empty
    std::uint64_t file = 0; // SimulationStep::Volume::file it shows; 0: solved
    float spare = 1.0F;    // of what seems to be needed: more after it was not enough
    // GENERAL, half floats: density, temperature, fuel, flame; velocity on the lower faces
    // of a cell, 1 inside a wall. One that another volume moves has neither of the last two.
    GpuImage scalars;
    GpuImage velocity;
    GpuImage pressure;
    GpuImage table;
    GpuBuffer bricks; // counts, workgroups, the list of those in use

    struct Report {
        std::uint64_t frame = 0; // submission; 0: none yet
        std::int32_t step = 0;
        std::uint32_t used = 0;
        std::uint32_t lost = 0; // bricks there was no room for: the step is wrong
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
    std::int32_t across(int axis) const noexcept { return grid.size[axis] / Brick; }
    std::uint64_t domain() const noexcept { return grid.voxels() / (Brick * Brick * Brick); } // bricks
    std::uint64_t bytes() const noexcept { return scalars.bytes + velocity.bytes + pressure.bytes + table.bytes + bricks.size; }
};
