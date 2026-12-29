#pragma once

#include "backend/RenderCore/Device/VulkanContext.h"

#include <QSize>
#include <QString>

#include <memory>

// Buffers and images of the export renderer: plain records, created and
// destroyed by ExportMemory. A record is null (default) or complete.
struct ExportBuffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* mapped = nullptr;
    void* sharedHandle = nullptr; // ExportMemory::Kind::Shared
    VkDeviceSize capacity = 0;
    VkDeviceSize allocated = 0;
    bool coherent = true;
};

struct ExportImage {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    QSize size;
};

class ExportMemory final {
public:
    enum class Kind {
        Device,   // VRAM
        Shared,   // VRAM another API may import (VulkanContext::canShareMemory)
        Upload,   // host memory the GPU reads, mapped
        Readback  // host memory the CPU reads fast (cached), mapped
    };

    explicit ExportMemory(std::shared_ptr<VulkanContext> context) : context_(std::move(context)) {}

    // A new buffer of at least `size` bytes in `*buffer` (must be null).
    bool create(ExportBuffer* buffer, VkDeviceSize size, Kind kind, QString* error) const;
    // RGBA32F, storage + sampled (effect passes read it through a sampler).
    bool create(ExportImage* image, const QSize& size, QString* error) const;
    void destroy(ExportBuffer* buffer) const;
    void destroy(ExportImage* image) const;

    // CPU writes visible to the GPU, GPU writes visible to the CPU.
    void flush(const ExportBuffer& buffer) const;
    void invalidate(const ExportBuffer& buffer) const;

private:
    bool allocate(const VkMemoryRequirements& requirements, VkMemoryPropertyFlags required,
                  VkMemoryPropertyFlags preferred, const void* next, VkDeviceMemory* memory,
                  std::uint32_t* type, QString* error) const;

    std::shared_ptr<VulkanContext> context_;
};
