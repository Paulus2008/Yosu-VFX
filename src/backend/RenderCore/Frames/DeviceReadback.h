#pragma once

#include "DeviceImage.h"
#include "VulkanHostFramePool.h"

#include <vulkan/vulkan.h>

#include <memory>

// Pictures of the GPU as memory of the host: one copy by the GPU into a block of the
// frame pool, which the CPU reads in place and the uploader could read again without
// another one. For one thread, which waits for it.
class DeviceReadback final {
public:
    // `queue`: the one the pictures were rendered on.
    DeviceReadback(std::shared_ptr<VulkanContext> context, VulkanContext::Queue queue) : context_(std::move(context)), queue_(queue) {}
    ~DeviceReadback();
    DeviceReadback(const DeviceReadback&) = delete;
    DeviceReadback& operator=(const DeviceReadback&) = delete;

    // The rows of `image` one after the other, `bitsPerChannel()` as they are, in a
    // block of `pool`. Null with `error`.
    std::shared_ptr<FrameBufferBlock> read(const DeviceImage& image, VulkanHostFramePool& pool, QString* error);

private:
    bool prepare(QString* error);

    std::shared_ptr<VulkanContext> context_;
    VulkanContext::Queue queue_;
    VkCommandPool commands_ = VK_NULL_HANDLE;
    VkCommandBuffer command_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;
};
