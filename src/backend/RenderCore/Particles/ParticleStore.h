#pragma once

#include "backend/Memory/MemoryTierManager.h"
#include "backend/RenderCore/Frames/VulkanHostFramePool.h"
#include "backend/Simulation/ParticleChunk.h"

#include <cstdint>
#include <memory>
#include <vector>

// The particles of a simulation that is too large for the GPU, chunk by chunk: in RAM the
// GPU copies from by itself, and on the scratch drive what of them is not needed soon
// (MemoryTierManager). Reading waits for the drive.
class ParticleStore final : public ParticlePages {
public:
    ParticleStore(std::shared_ptr<MemoryTierManager> memory, std::shared_ptr<VulkanHostFramePool> pool, const std::vector<std::int32_t>& capacities);

    // By the blocks of a frame (SimulationFrame::blockCounts()).
    ParticleBlock read(std::size_t block, QString* error) const override;
    void prefetch(std::size_t block) const override;

    const std::vector<std::int32_t>& capacities() const noexcept { return capacities_; }
    std::uint64_t bytes() const; // in RAM and on the drive

private:
    friend class ParticlePager;
    struct Place {
        std::size_t system = 0;
        std::int32_t chunk = 0;
        std::int32_t count = 0; // particles
    };
    Place placeOf(std::size_t block) const;
    static std::size_t bytesOf(std::int32_t capacity) { return static_cast<std::size_t>(ParticleChunk::spanOf(capacity)) * ParticleChunk::ParticleBytes; }

    std::shared_ptr<MemoryTierManager> memory_;
    std::shared_ptr<VulkanHostFramePool> pool_;
    std::vector<std::int32_t> capacities_;
    std::vector<std::int32_t> used_; // particles by system
    std::vector<std::vector<TierBlock>> chunks_; // by system; empty: no particle was there yet
    bool lastUp_ = false; // the last sweep ended with the last chunk: the next one begins there
};
