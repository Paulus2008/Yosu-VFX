#include "VulkanMaskCache.h"

#include <algorithm>
#include <limits>

namespace {

constexpr std::size_t SeenKeys = 32;

} // namespace

VulkanMaskCache::Picture::~Picture() {
    if (view != VK_NULL_HANDLE) vkDestroyImageView(context->device(), view, nullptr);
    if (image != VK_NULL_HANDLE) vkDestroyImage(context->device(), image, nullptr);
    if (memory != VK_NULL_HANDLE) vkFreeMemory(context->device(), memory, nullptr);
}

VulkanMaskCache::PicturePtr VulkanMaskCache::find(const Key& key) {
    const auto found = std::find_if(entries_.begin(), entries_.end(),
                                    [&key](const Entry& entry) { return entry.key == key; });
    if (found == entries_.end()) {
        return nullptr;
    }
    entries_.splice(entries_.begin(), entries_, found);
    ++statistics_.hits;
    return entries_.front().picture;
}

VulkanMaskCache::PicturePtr VulkanMaskCache::add(const Key& key, const QSize& size, VkFormat format, bool lasting) {
    if (!lasting && !seenBefore(key)) {
        return nullptr;
    }
    PicturePtr picture = create(size, format);
    if (!picture) {
        return nullptr;
    }
    while (!entries_.empty() && used_ + picture->bytes > Budget) {
        used_ -= entries_.back().picture->bytes;
        entries_.pop_back();
    }
    used_ += picture->bytes;
    entries_.push_front({key, picture});
    ++statistics_.stored;
    return picture;
}

void VulkanMaskCache::remove(const PicturePtr& picture) {
    const auto found = std::find_if(entries_.begin(), entries_.end(), [&picture](const Entry& entry) {
        return entry.picture == picture;
    });
    if (found != entries_.end()) {
        used_ -= picture->bytes;
        entries_.erase(found);
    }
}

bool VulkanMaskCache::seenBefore(const Key& key) {
    const auto found = std::find(seen_.begin(), seen_.end(), key);
    if (found != seen_.end()) {
        seen_.erase(found);
        return true;
    }
    seen_.push_front(key);
    if (seen_.size() > SeenKeys) {
        seen_.pop_back();
    }
    return false;
}

VulkanMaskCache::PicturePtr VulkanMaskCache::create(const QSize& size, VkFormat format) const {
    const VkDevice device = context_->device();
    auto picture = std::make_shared<Picture>();
    picture->context = context_;
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {static_cast<std::uint32_t>(size.width()), static_cast<std::uint32_t>(size.height()), 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(device, &info, nullptr, &picture->image) != VK_SUCCESS) {
        return nullptr;
    }
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(device, picture->image, &requirements);
    picture->bytes = requirements.size;
    if (picture->bytes > Budget) {
        return nullptr;
    }
    VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex =
        context_->findMemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (allocation.memoryTypeIndex == std::numeric_limits<std::uint32_t>::max() ||
        vkAllocateMemory(device, &allocation, nullptr, &picture->memory) != VK_SUCCESS ||
        vkBindImageMemory(device, picture->image, picture->memory, 0) != VK_SUCCESS) {
        return nullptr;
    }
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = picture->image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = format;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(device, &view, nullptr, &picture->view) != VK_SUCCESS) {
        return nullptr;
    }
    return picture;
}
