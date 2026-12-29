#pragma once

#include "DeviceImage.h"

#include <vulkan/vulkan.h>

#include <cstdint>

// Vulkan side of DeviceImage: handles back to their Vulkan types. Only for
// code that already links Vulkan (uploader, export renderer, producers).
namespace DeviceImageVulkan {

template <typename Handle>
Handle fromValue(std::uint64_t value) {
#if defined(VK_USE_64_BIT_PTR_DEFINES) && VK_USE_64_BIT_PTR_DEFINES == 1
    return reinterpret_cast<Handle>(static_cast<std::uintptr_t>(value));
#else
    return static_cast<Handle>(value);
#endif
}

template <typename Handle>
std::uint64_t toValue(Handle handle) {
#if defined(VK_USE_64_BIT_PTR_DEFINES) && VK_USE_64_BIT_PTR_DEFINES == 1
    return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(handle));
#else
    return static_cast<std::uint64_t>(handle);
#endif
}

inline VkImageView view(const DeviceImage& image) { return fromValue<VkImageView>(image.viewHandle()); }
inline VkImage image(const DeviceImage& image) { return fromValue<VkImage>(image.imageHandle()); }

// VkDevice is a dispatchable handle: always a pointer.
inline std::uint64_t deviceValue(VkDevice device) {
    return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(device));
}

// True if `image` can be read directly on `device` (same VkDevice).
inline bool usableOn(const DeviceImage& image, VkDevice device) {
    return image.deviceHandle() == deviceValue(device) && image.viewHandle() != 0;
}

} // namespace DeviceImageVulkan
