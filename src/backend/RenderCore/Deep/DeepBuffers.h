#pragma once

#include "backend/RenderCore/Scene3D/SceneGpu.h"

#include <cstdint>
#include <memory>
#include <vector>

// Storage buffers for deep samples, used again as soon as their last holder lets
// go: also within the same recording, whose steps wait for each other. Belongs to
// the renderer and shares its lock.
class DeepBufferPool final {
public:
    using Buffer = std::shared_ptr<const GpuBuffer>;

    explicit DeepBufferPool(SceneGpu& gpu) : gpu_(gpu) {}
    ~DeepBufferPool(); // the device is idle

    // At least `bytes`; null with an error if there is no room for it.
    Buffer acquire(VkDeviceSize bytes, QString* error);
    // Gives back what lies unused beyond the budget. `frame`: the last one recorded.
    void trim(std::uint64_t frame);
    std::uint64_t created() const noexcept { return created_; }

private:
    // Of what the GPU has free, an eighth stays with us between two pictures.
    static constexpr std::uint64_t FreeShare = 8;

    SceneGpu& gpu_;
    std::vector<GpuBuffer> free_; // front = longest unused
    std::uint64_t freeBytes_ = 0;
    std::uint64_t created_ = 0;
};

// A deep picture on the GPU (Deep/DeepImage.h says what the buffers hold).
struct DeepSamples {
    DeepBufferPool::Buffer offsets; // of each pixel, then the total; behind that room for the sums
    DeepBufferPool::Buffer samples;
    DeepBufferPool::Buffer numbers; // DeepNumbers of each sample; null: not carried
    int width = 0;
    int height = 0;
    std::uint64_t most = 0; // samples there can be at most

    std::uint32_t pixels() const noexcept { return static_cast<std::uint32_t>(width) * static_cast<std::uint32_t>(height); }
    explicit operator bool() const noexcept { return offsets != nullptr; }
};
