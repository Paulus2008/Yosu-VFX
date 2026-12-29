#pragma once

#include "SceneGpu.h"
#include "ScenePipelines.h"

#include "backend/RenderCore/Frames/DeviceImage.h"

#include <cstdint>
#include <memory>
#include <vector>

// A picture the surfaces of a scene wear: an image the 2D side (or a file) left
// on the GPU, complete for submissions on the renderer's queue.
struct ScenePicture {
    std::shared_ptr<const DeviceImage> image; // null: transparent
    std::uint64_t identity = 0;               // equal = the same pixels
    bool data = false;                        // numbers, not colours: never premultiplied
    bool texture = false;                     // made by SceneTextureCache::finished(): worn as it is
};

// Pictures as textures with all their smaller levels, made on the GPU from the
// image itself. Kept by identity; one that nobody used for some frames lends its
// memory to the next of its size (live clips), the ones not used for longest go
// when the budget is passed.
class SceneTextureCache final {
public:
    SceneTextureCache(SceneGpu& gpu, ScenePipelines& pipelines) : gpu_(gpu), pipelines_(pipelines) {}
    ~SceneTextureCache();

    // The view of `picture` for `frame`; missing ones are recorded into
    // `command`. `precise`: 32 bit per channel (depth maps).
    bool prepare(VkCommandBuffer command, SceneDescriptors& descriptors, std::uint64_t frame,
                 const ScenePicture& picture, bool precise, VkImageView* out, QString* error);
    // `picture`, of a file with 8 bits a channel, as a texture for good: all its levels in a
    // fifth of the memory, for every renderer of the device. The picture may go when
    // `command` is done.
    bool finished(VkCommandBuffer command, SceneDescriptors& descriptors, std::uint64_t frame, const ScenePicture& picture,
                  std::shared_ptr<const DeviceImage>* out, QString* error);
    // One white and one transparent pixel, for pictures that are not there.
    bool prepareBlanks(VkCommandBuffer command, std::uint64_t frame, QString* error);
    // `frame` was never submitted: what it was to fill goes again.
    void discard(std::uint64_t frame);
    void trim(std::uint64_t frame, bool all = false); // all: whatever `frame` does not need, else only what is over the budget

    VkImageView white() const noexcept { return blanks_[0].view; }
    VkImageView transparent() const noexcept { return blanks_[1].view; }
    std::uint64_t bytes() const noexcept { return bytes_; }
    std::uint64_t builds() const noexcept { return builds_; }

private:
    struct Entry {
        std::uint64_t identity = 0;
        bool precise = false;
        bool data = false;
        GpuImage image;
        std::uint32_t levels = 1;
        VkImageView first = VK_NULL_HANDLE; // the finest level, rendered into
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
        std::uint64_t filled = 0; // the frame that made it
        std::uint64_t lastUsed = 0;
    };
    // Frames in flight and a few nodes that render in turn.
    static constexpr std::uint64_t IdleFrames = 8;

    // `lasts`: finished()
    bool create(int width, int height, bool precise, VkFormat format, Entry* out, QString* error, bool lasts = false);
    bool fill(VkCommandBuffer command, SceneDescriptors& descriptors, const Entry& entry, const ScenePicture& picture,
              QString* error);
    void release(std::size_t index);
    std::uint64_t budget() const;

    SceneGpu& gpu_;
    ScenePipelines& pipelines_;
    std::vector<Entry> entries_;
    GpuImage blanks_[2];
    std::uint64_t blanksMade_ = 0; // the frame that cleared them
    std::uint64_t bytes_ = 0;
    std::uint64_t builds_ = 0;
};
