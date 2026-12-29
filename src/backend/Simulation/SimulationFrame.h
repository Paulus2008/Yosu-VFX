#pragma once

#include "ParticleChunk.h"

#include "backend/Scene3D/Math/Matrix4.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

// The grid of a volume.
struct SimulationGrid {
    std::int32_t size[3] = {0, 0, 0};
    float voxel = 0.0F;
    Vec3 origin; // its lower corner
    bool isEmpty() const noexcept { return size[0] == 0; }
    std::uint64_t voxels() const noexcept {
        return static_cast<std::uint64_t>(size[0]) * static_cast<std::uint64_t>(size[1]) * static_cast<std::uint64_t>(size[2]);
    }
    bool operator==(const SimulationGrid& o) const noexcept {
        return size[0] == o.size[0] && size[1] == o.size[1] && size[2] == o.size[2] && voxel == o.voxel && origin == o.origin;
    }
};

// The particles of a liquid as they lie on the GPU, one stream after another: place in
// cells of its grid, velocity, and how that changes round them, in halves.
struct LiquidParticles {
    static constexpr int Words = 11;
};
// A liquid at one step, enough to go on from there.
struct LiquidFrame {
    SimulationGrid grid;
    std::int32_t particles = 0;
    std::array<std::uint32_t, 20> counts{};  // of the solver (Shaders/Simulation/liquid.glsl)
    std::vector<std::uint32_t> words;        // LiquidParticles::Words streams of `particles`
    std::vector<std::int32_t> bricks;        // of 8^3 cells near it: index x + y * across + z * across * up
    std::vector<float> cells;                // 4 a cell: flow, distance to the surface; brick by brick

    bool isEmpty() const noexcept { return grid.isEmpty(); }
    std::uint64_t bytes() const noexcept { return (words.size() + bricks.size() + cells.size()) * 4; }
    bool operator==(const LiquidFrame& o) const { // bit by bit
        return grid == o.grid && particles == o.particles && counts == o.counts && words == o.words && bricks == o.bricks && cells.size() == o.cells.size() &&
               (cells.empty() || std::memcmp(cells.data(), o.cells.data(), cells.size() * sizeof(float)) == 0);
    }
};

// A volume at one step: only the bricks (8^3 cells) that hold something.
struct VolumeFrame {
    static constexpr int Brick = 8;
    static constexpr std::size_t BrickBytes = std::size_t(Brick) * Brick * Brick * 4 * sizeof(std::uint16_t);
    SimulationGrid grid;
    std::vector<std::int32_t> bricks;    // index x + y * across + z * across * up
    std::vector<std::uint16_t> scalars;  // half floats, 4 a cell, brick by brick
    std::vector<std::uint16_t> velocity; // the same; none: it does not say
    bool isEmpty() const noexcept { return grid.isEmpty(); }
    std::uint64_t bytes() const noexcept { return bricks.size() * sizeof(std::int32_t) + (scalars.size() + velocity.size()) * sizeof(std::uint16_t); }
    bool operator==(const VolumeFrame& o) const { return grid == o.grid && bricks == o.bricks && scalars == o.scalars && velocity == o.velocity; }
};

// What a simulation is at one step, in memory: exactly the numbers of the GPU.
struct SimulationFrame {
    struct System {
        std::int32_t capacity = 0;
        std::int32_t used = 0; // particles there are
        bool operator==(const System& o) const { return capacity == o.capacity && used == o.used; }
    };
    std::int32_t step = 0;
    float share = 1.0F; // each particle stands for so many
    std::vector<System> systems;
    // The particles, the systems one after another, each in chunks. More than fit into
    // memory are read from `pages` one by one; `blocks` is empty then.
    std::vector<ParticleBlock> blocks;
    std::shared_ptr<const ParticlePages> pages;
    std::vector<VolumeFrame> volumes; // by SimulationMoment::volumes
    LiquidFrame liquid;
    std::vector<float> deformer; // DeformableModel::stateFloats

    // Particles of each block.
    std::vector<std::int32_t> blockCounts() const {
        std::vector<std::int32_t> counts;
        for (const System& system : systems) {
            for (std::int32_t from = 0; from < system.used; from += ParticleChunk::Particles) {
                counts.push_back(std::min(system.used - from, ParticleChunk::Particles));
            }
        }
        return counts;
    }
    ParticleBlock block(std::size_t index, QString* error) const { return pages ? pages->read(index, error) : blocks[index]; }
    std::int64_t particles() const noexcept {
        std::int64_t sum = 0;
        for (const System& system : systems) {
            sum += system.used;
        }
        return sum;
    }
    // One more system.
    void add(const std::vector<ParticleRecord>& records, std::int32_t capacity) {
        systems.push_back({capacity, static_cast<std::int32_t>(records.size())});
        for (std::size_t from = 0; from < records.size(); from += static_cast<std::size_t>(ParticleChunk::Particles)) {
            const std::size_t to = std::min(records.size(), from + static_cast<std::size_t>(ParticleChunk::Particles));
            blocks.push_back(ParticleBlock::of({records.begin() + static_cast<std::ptrdiff_t>(from), records.begin() + static_cast<std::ptrdiff_t>(to)}));
        }
    }
    // Those in memory taken together.
    std::vector<ParticleRecord> records() const {
        std::vector<ParticleRecord> all;
        for (const ParticleBlock& block : blocks) {
            for (std::int32_t i = 0; i < block.count; ++i) {
                all.push_back(block.at(i));
            }
        }
        return all;
    }

    std::uint64_t bytes() const noexcept {
        std::uint64_t sum = static_cast<std::uint64_t>(particles()) * ParticleChunk::ParticleBytes + liquid.bytes() + deformer.size() * sizeof(float);
        for (const VolumeFrame& volume : volumes) {
            sum += volume.bytes();
        }
        return sum;
    }
    bool operator==(const SimulationFrame& o) const { // bit by bit; not of pages
        return step == o.step && systems == o.systems && blocks == o.blocks && volumes == o.volumes && liquid == o.liquid && deformer.size() == o.deformer.size() &&
               (deformer.empty() || std::memcmp(deformer.data(), o.deformer.data(), deformer.size() * sizeof(float)) == 0);
    }
};
