#include "DeepBuffers.h"

#include <QObject>

#include <algorithm>

DeepBufferPool::~DeepBufferPool() {
    for (GpuBuffer& buffer : free_) {
        gpu_.destroy(buffer);
    }
}

DeepBufferPool::Buffer DeepBufferPool::acquire(VkDeviceSize bytes, QString* error) {
    // In steps of an eighth, so a picture with a few samples more finds its buffer again.
    VkDeviceSize step = 65536;
    while (step * 16 < bytes) {
        step *= 2;
    }
    const VkDeviceSize size = (std::max<VkDeviceSize>(bytes, 1) + step - 1) / step * step;
    auto best = free_.end();
    for (auto it = free_.begin(); it != free_.end(); ++it) {
        if (it->size >= size && it->size <= size * 2 && (best == free_.end() || it->size < best->size)) {
            best = it;
        }
    }
    GpuBuffer buffer;
    if (best != free_.end()) {
        buffer = *best;
        freeBytes_ -= buffer.size;
        free_.erase(best);
    } else {
        const VkPhysicalDeviceLimits& limits = gpu_.context().limits();
        if (size > limits.maxStorageBufferRange || size > gpu_.roomForFields()) {
            *error = QObject::tr("The picture needs %1 MB in one piece, more than the GPU has free.").arg(size >> 20);
            return nullptr;
        }
        if (!gpu_.createBuffer(size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                         VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
                               gpu_.memoryFor(size), &buffer, error)) {
            return nullptr;
        }
        ++created_;
    }
    return Buffer(new GpuBuffer(buffer), [this](const GpuBuffer* done) {
        free_.push_back(*done);
        freeBytes_ += done->size;
        delete done;
    });
}

void DeepBufferPool::trim(std::uint64_t frame) {
    constexpr std::uint64_t Always = std::uint64_t(256) << 20;
    if (freeBytes_ <= Always) {
        return;
    }
    const std::uint64_t budget = std::max(Always, (gpu_.context().availableDeviceMemory() + freeBytes_) / FreeShare);
    while (freeBytes_ > budget) {
        freeBytes_ -= free_.front().size;
        gpu_.retire(free_.front(), frame);
        free_.erase(free_.begin());
    }
}
