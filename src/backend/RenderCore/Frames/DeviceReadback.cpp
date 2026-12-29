#include "DeviceReadback.h"

#include "DeviceImageVulkan.h"

DeviceReadback::~DeviceReadback() {
    // read() waits, so nothing is under way.
    if (fence_) {
        vkDestroyFence(context_->device(), fence_, nullptr);
    }
    if (commands_) {
        vkDestroyCommandPool(context_->device(), commands_, nullptr);
    }
}

bool DeviceReadback::prepare(QString* error) {
    if (fence_) {
        return true;
    }
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.queueFamilyIndex = context_->queueFamily();
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    VkResult result = commands_ ? VK_SUCCESS : vkCreateCommandPool(context_->device(), &pool, nullptr, &commands_);
    if (result == VK_SUCCESS && !command_) {
        VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        info.commandPool = commands_;
        info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        info.commandBufferCount = 1;
        result = vkAllocateCommandBuffers(context_->device(), &info, &command_);
    }
    if (result == VK_SUCCESS) {
        const VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        result = vkCreateFence(context_->device(), &info, nullptr, &fence_);
    }
    if (result != VK_SUCCESS) {
        *error = VulkanContext::vkFailure("readback", result);
    }
    return result == VK_SUCCESS;
}

std::shared_ptr<FrameBufferBlock> DeviceReadback::read(const DeviceImage& image, VulkanHostFramePool& pool, QString* error) {
    if (!DeviceImageVulkan::usableOn(image, context_->device())) {
        *error = QStringLiteral("The picture belongs to another device.");
        return nullptr;
    }
    const QSize size = image.size();
    const std::size_t bytes = static_cast<std::size_t>(size.width()) * static_cast<std::size_t>(size.height()) * static_cast<std::size_t>(image.bitsPerChannel()) / 2;
    std::shared_ptr<FrameBufferBlock> block = prepare(error) ? pool.allocate(bytes) : nullptr;
    const VkBuffer buffer = block ? pool.bufferFor(block.get()) : VK_NULL_HANDLE;
    if (!buffer) {
        *error = error->isEmpty() ? QStringLiteral("There is no memory for the picture.") : *error;
        return nullptr;
    }
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(command_, &begin);
    // It may still be written by what was submitted before.
    VkMemoryBarrier written{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    written.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    written.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(command_, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &written, 0, nullptr, 0, nullptr);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {static_cast<std::uint32_t>(size.width()), static_cast<std::uint32_t>(size.height()), 1};
    vkCmdCopyImageToBuffer(command_, DeviceImageVulkan::image(image), VK_IMAGE_LAYOUT_GENERAL, buffer, 1, &region);
    VkMemoryBarrier copied{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    copied.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    copied.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(command_, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &copied, 0, nullptr, 0, nullptr);
    vkEndCommandBuffer(command_);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command_;
    VkResult result = context_->submit(queue_, submit, fence_);
    if (result == VK_SUCCESS) {
        result = context_->wait(fence_);
        vkResetFences(context_->device(), 1, &fence_);
    }
    if (result != VK_SUCCESS) {
        *error = VulkanContext::vkFailure("readback", result);
        return nullptr;
    }
    return pool.invalidate(block.get(), error) ? block : nullptr;
}
