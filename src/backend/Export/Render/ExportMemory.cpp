#include "ExportMemory.h"

#include <QObject>

#include <limits>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

bool ExportMemory::allocate(const VkMemoryRequirements& requirements, VkMemoryPropertyFlags required,
                            VkMemoryPropertyFlags preferred, const void* next, VkDeviceMemory* memory,
                            std::uint32_t* type, QString* error) const {
    *type = context_->findMemoryType(requirements.memoryTypeBits, required, preferred);
    if (*type == std::numeric_limits<std::uint32_t>::max()) {
        *error = QObject::tr("No Vulkan memory type for the export.");
        return false;
    }
    VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    info.pNext = next;
    info.allocationSize = requirements.size;
    info.memoryTypeIndex = *type;
    VkResult result = vkAllocateMemory(context_->device(), &info, nullptr, memory);
    if (const std::uint32_t slower = context_->sharedMemoryType(requirements.memoryTypeBits);
        result == VK_ERROR_OUT_OF_DEVICE_MEMORY && required == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT && !next &&
        slower != std::numeric_limits<std::uint32_t>::max() && context_->availableSharedMemory() >= requirements.size) {
        info.memoryTypeIndex = *type = slower; // over the bus, but the film goes on
        result = vkAllocateMemory(context_->device(), &info, nullptr, memory);
    }
    if (result != VK_SUCCESS) {
        *error = VulkanContext::vkFailure("vkAllocateMemory (export)", result);
        return false;
    }
    return true;
}

bool ExportMemory::create(ExportBuffer* buffer, VkDeviceSize size, Kind kind, QString* error) const {
    VkDevice device = context_->device();
    const bool shared = kind == Kind::Shared;
    VkExternalMemoryBufferCreateInfo external{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
    external.handleTypes = VulkanContext::SharedHandleType;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.pNext = shared ? &external : nullptr;
    info.size = size;
    info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                 VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkResult result = vkCreateBuffer(device, &info, nullptr, &buffer->buffer);
    if (result != VK_SUCCESS) {
        *error = VulkanContext::vkFailure("vkCreateBuffer (export)", result);
        return false;
    }
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device, buffer->buffer, &requirements);
    VkExportMemoryAllocateInfo exported{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};
    exported.handleTypes = VulkanContext::SharedHandleType;
    const bool host = kind == Kind::Upload || kind == Kind::Readback;
    const VkMemoryPropertyFlags required =
        host ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    const VkMemoryPropertyFlags preferred = kind == Kind::Upload ? VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
        : kind == Kind::Readback ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : 0;
    std::uint32_t type = 0;
    if (!allocate(requirements, required, preferred, shared ? &exported : nullptr, &buffer->memory, &type, error)) {
        destroy(buffer);
        return false;
    }
    vkBindBufferMemory(device, buffer->buffer, buffer->memory, 0);
    buffer->capacity = size;
    buffer->allocated = requirements.size;
    buffer->coherent = (context_->memoryTypeFlags(type) & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
    if (host) {
        result = vkMapMemory(device, buffer->memory, 0, VK_WHOLE_SIZE, 0, &buffer->mapped);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkMapMemory (export)", result);
            destroy(buffer);
            return false;
        }
    }
    if (shared) {
        buffer->sharedHandle = context_->sharedHandle(buffer->memory);
        if (!buffer->sharedHandle) {
            *error = QObject::tr("The driver does not share the export memory.");
            destroy(buffer);
            return false;
        }
    }
    return true;
}

bool ExportMemory::create(ExportImage* image, const QSize& size, QString* error) const {
    VkDevice device = context_->device();
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_R32G32B32A32_SFLOAT;
    info.extent = {static_cast<std::uint32_t>(size.width()), static_cast<std::uint32_t>(size.height()), 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                 VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkResult result = vkCreateImage(device, &info, nullptr, &image->image);
    if (result != VK_SUCCESS) {
        *error = VulkanContext::vkFailure("vkCreateImage (export)", result);
        return false;
    }
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(device, image->image, &requirements);
    std::uint32_t type = 0;
    if (!allocate(requirements, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, nullptr, &image->memory, &type, error)) {
        destroy(image);
        return false;
    }
    vkBindImageMemory(device, image->image, image->memory, 0);
    VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    viewInfo.image = image->image;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = info.format;
    viewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    result = vkCreateImageView(device, &viewInfo, nullptr, &image->view);
    if (result != VK_SUCCESS) {
        *error = VulkanContext::vkFailure("vkCreateImageView (export)", result);
        destroy(image);
        return false;
    }
    image->size = size;
    return true;
}

void ExportMemory::destroy(ExportBuffer* buffer) const {
    VkDevice device = context_->device();
#if defined(_WIN32)
    if (buffer->sharedHandle) {
        CloseHandle(buffer->sharedHandle);
    }
#endif
    if (buffer->mapped) {
        vkUnmapMemory(device, buffer->memory);
    }
    if (buffer->buffer != VK_NULL_HANDLE) {
        vkDestroyBuffer(device, buffer->buffer, nullptr);
    }
    if (buffer->memory != VK_NULL_HANDLE) {
        vkFreeMemory(device, buffer->memory, nullptr);
    }
    *buffer = {};
}

void ExportMemory::destroy(ExportImage* image) const {
    VkDevice device = context_->device();
    if (image->view != VK_NULL_HANDLE) {
        vkDestroyImageView(device, image->view, nullptr);
    }
    if (image->image != VK_NULL_HANDLE) {
        vkDestroyImage(device, image->image, nullptr);
    }
    if (image->memory != VK_NULL_HANDLE) {
        vkFreeMemory(device, image->memory, nullptr);
    }
    *image = {};
}

void ExportMemory::flush(const ExportBuffer& buffer) const {
    if (!buffer.coherent) {
        VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = buffer.memory;
        range.size = VK_WHOLE_SIZE;
        vkFlushMappedMemoryRanges(context_->device(), 1, &range);
    }
}

void ExportMemory::invalidate(const ExportBuffer& buffer) const {
    if (!buffer.coherent) {
        VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = buffer.memory;
        range.size = VK_WHOLE_SIZE;
        vkInvalidateMappedMemoryRanges(context_->device(), 1, &range);
    }
}
