#pragma once

#include "backend/RenderCore/Device/VulkanContext.h"

#include <QSize>
#include <QString>

#include <cstdint>
#include <list>
#include <memory>
#include <vector>

// Masks kept in VRAM across frames: a mask whose passes and parameters do
// not change is rendered once and only read from then on. Keyed by content
// (kernels, parameters, size, format), so an edit simply misses. Least
// recently used pictures go once the budget is reached.
class VulkanMaskCache final {
public:
    using Key = std::vector<float>;

    // One picture with its memory. Frames in flight share it, so it outlives
    // its eviction until the GPU is done.
    struct Picture {
        std::shared_ptr<VulkanContext> context;
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize bytes = 0;
        ~Picture();
    };
    using PicturePtr = std::shared_ptr<const Picture>;

    struct Statistics {
        std::uint64_t hits = 0;   // read instead of rendered
        std::uint64_t stored = 0; // rendered into the cache
    };

    static constexpr VkDeviceSize Budget = VkDeviceSize{256} * 1024 * 1024;

    explicit VulkanMaskCache(std::shared_ptr<VulkanContext> context) : context_(std::move(context)) {}

    // The picture of `key`, or null.
    PicturePtr find(const Key& key);
    // A new picture for `key` (layout UNDEFINED; the caller renders it), or
    // null: the first request of a key (an animated mask never repeats one),
    // over budget or out of memory. The mask is then rendered as usual.
    // `lasting`: known to be read again, so already the first request counts.
    PicturePtr add(const Key& key, const QSize& size, VkFormat format, bool lasting = false);
    // Forgets a picture whose commands never ran.
    void remove(const PicturePtr& picture);
    Statistics statistics() const noexcept { return statistics_; }

private:
    struct Entry {
        Key key;
        PicturePtr picture;
    };
    PicturePtr create(const QSize& size, VkFormat format) const;
    bool seenBefore(const Key& key);

    std::shared_ptr<VulkanContext> context_;
    std::list<Entry> entries_; // most recently used first
    std::list<Key> seen_;      // keys requested once, newest first
    VkDeviceSize used_ = 0;
    Statistics statistics_;
};
