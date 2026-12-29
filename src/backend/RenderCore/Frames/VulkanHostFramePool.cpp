#include "VulkanHostFramePool.h"

#include <QLoggingCategory>
#include <QMutex>
#include <QMutexLocker>

#include <algorithm>
#include <limits>
#include <map>
#include <utility>
#include <vector>

namespace {

Q_LOGGING_CATEGORY(lcFramePool, "fx.video.upload")

// Sizes are rounded up so frames of one source share blocks.
constexpr std::size_t Granularity = 1024 * 1024;

struct Allocation {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    std::uint8_t* mapped = nullptr;
    std::size_t size = 0;
    bool coherent = false;
};

} // namespace

class VulkanHostFramePool::Impl final {
public:
    Impl(std::shared_ptr<VulkanContext> context, std::size_t budget)
        : context(std::move(context)), budget(budget) {}

    ~Impl() {
        for (auto& [size, allocations] : freeBlocks) {
            for (Allocation& allocation : allocations) {
                destroy(allocation);
            }
        }
    }

    bool create(std::size_t size, Allocation* allocation) {
        VkDevice device = context->device();
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = size;
        info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        context->shareWithTransfer(&info);
        if (vkCreateBuffer(device, &info, nullptr, &allocation->buffer) != VK_SUCCESS) {
            return false;
        }
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(device, allocation->buffer, &requirements);
        // FFmpeg also reads its frame memory (prediction, slice borders), so
        // cached memory matters: write-combined memory reads are very slow.
        const VkMemoryPropertyFlags visible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
        std::uint32_t type = context->findMemoryType(
            requirements.memoryTypeBits, visible | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (type == std::numeric_limits<std::uint32_t>::max()) {
            type = context->findMemoryType(requirements.memoryTypeBits, visible,
                                           VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        }
        if (type == std::numeric_limits<std::uint32_t>::max()) {
            destroy(*allocation);
            return false;
        }
        VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocate.allocationSize = requirements.size;
        allocate.memoryTypeIndex = type;
        void* mapped = nullptr;
        if (vkAllocateMemory(device, &allocate, nullptr, &allocation->memory) != VK_SUCCESS ||
            vkBindBufferMemory(device, allocation->buffer, allocation->memory, 0) != VK_SUCCESS ||
            vkMapMemory(device, allocation->memory, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) {
            destroy(*allocation);
            return false;
        }
        allocation->mapped = static_cast<std::uint8_t*>(mapped);
        allocation->size = size;
        allocation->coherent =
            (context->memoryTypeFlags(type) & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
        return true;
    }

    void destroy(Allocation& allocation) {
        VkDevice device = context->device();
        if (allocation.mapped) vkUnmapMemory(device, allocation.memory);
        if (allocation.buffer != VK_NULL_HANDLE) vkDestroyBuffer(device, allocation.buffer, nullptr);
        if (allocation.memory != VK_NULL_HANDLE) vkFreeMemory(device, allocation.memory, nullptr);
        allocation = {};
    }

    std::shared_ptr<VulkanContext> context;
    std::size_t budget = 0;
    mutable QMutex mutex;
    std::map<std::size_t, std::vector<Allocation>> freeBlocks;
    std::size_t allocatedBytes = 0;
    std::size_t idleBytes = 0;
    bool budgetWarningShown = false;
};

namespace {

struct VulkanHostBlock final : FrameBufferBlock {
    std::shared_ptr<VulkanHostFramePool::Impl> pool;
    Allocation allocation;

    ~VulkanHostBlock() override {
        QMutexLocker locker(&pool->mutex);
        if (pool->idleBytes + allocation.size <= VulkanHostFramePool::MaximumIdleBytes) {
            pool->idleBytes += allocation.size;
            pool->freeBlocks[allocation.size].push_back(allocation);
            return;
        }
        pool->allocatedBytes -= allocation.size;
        locker.unlock();
        pool->destroy(allocation);
    }
};

} // namespace

VulkanHostFramePool::VulkanHostFramePool(std::shared_ptr<VulkanContext> context,
                                         std::size_t budgetBytes)
    : impl_(std::make_shared<Impl>(std::move(context), budgetBytes)) {}

VulkanHostFramePool::~VulkanHostFramePool() = default;

std::shared_ptr<VulkanHostFramePool::Impl> VulkanHostFramePool::now() const {
    const std::lock_guard<std::mutex> lock(moving_);
    return impl_;
}
std::shared_ptr<VulkanHostFramePool::Impl> VulkanHostFramePool::alive() {
    const std::lock_guard<std::mutex> lock(moving_);
    if (impl_->context->isLost()) {
        QString error;
        std::shared_ptr<VulkanContext> next = VulkanContext::shared(&error);
        if (!next) {
            return nullptr;
        }
        QMutexLocker old(&impl_->mutex);
        const std::size_t budget = impl_->budget;
        old.unlock();
        impl_ = std::make_shared<Impl>(std::move(next), budget); // its blocks keep the old one
    }
    return impl_;
}

std::shared_ptr<FrameBufferBlock> VulkanHostFramePool::allocate(std::size_t size) {
    if (size == 0) {
        return {};
    }
    const std::size_t rounded = (size + Granularity - 1) / Granularity * Granularity;
    const std::shared_ptr<Impl> impl = alive();
    if (!impl) {
        return {};
    }
    QMutexLocker locker(&impl->mutex);
    Allocation allocation;
    auto reusable = impl->freeBlocks.find(rounded);
    if (reusable != impl->freeBlocks.end() && !reusable->second.empty()) {
        allocation = reusable->second.back();
        reusable->second.pop_back();
        impl->idleBytes -= allocation.size;
    } else {
        // Make room by dropping idle blocks of other sizes (source change).
        for (auto it = impl->freeBlocks.begin();
             impl->allocatedBytes + rounded > impl->budget && it != impl->freeBlocks.end();
             ++it) {
            while (!it->second.empty() &&
                   impl->allocatedBytes + rounded > impl->budget) {
                impl->allocatedBytes -= it->second.back().size;
                impl->idleBytes -= it->second.back().size;
                impl->destroy(it->second.back());
                it->second.pop_back();
            }
        }
        if (impl->allocatedBytes + rounded > impl->budget) {
            if (!impl->budgetWarningShown) {
                impl->budgetWarningShown = true;
                qCInfo(lcFramePool) << "Host frame pool budget reached;"
                                    << "further frames are copied";
            }
            return {};
        }
        if (!impl->create(rounded, &allocation)) {
            return {};
        }
        impl->allocatedBytes += rounded;
    }
    auto block = std::make_shared<VulkanHostBlock>();
    block->pool = impl;
    block->allocation = allocation;
    block->data = allocation.mapped;
    block->size = allocation.size;
    return block;
}

void VulkanHostFramePool::setBudget(std::size_t bytes) {
    const std::shared_ptr<Impl> impl = now();
    QMutexLocker locker(&impl->mutex);
    impl->budget = std::max(bytes, DefaultBudgetBytes);
    impl->budgetWarningShown = false;
}

VkBuffer VulkanHostFramePool::bufferFor(const FrameBufferBlock* block) const {
    const auto* hostBlock = dynamic_cast<const VulkanHostBlock*>(block);
    return hostBlock && hostBlock->pool == now() ? hostBlock->allocation.buffer
                                                 : VK_NULL_HANDLE;
}

namespace {

// The whole block, one way or the other; nothing to do for coherent memory.
template <typename Bring>
bool bring(const FrameBufferBlock* block, Bring function, const char* name, QString* error) {
    const auto* hostBlock = dynamic_cast<const VulkanHostBlock*>(block);
    if (!hostBlock || hostBlock->allocation.coherent) {
        return true;
    }
    VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
    range.memory = hostBlock->allocation.memory;
    range.size = VK_WHOLE_SIZE;
    const VkResult result = function(hostBlock->pool->context->device(), 1, &range);
    if (result != VK_SUCCESS) {
        *error = VulkanContext::vkFailure(name, result);
        return false;
    }
    return true;
}

} // namespace

bool VulkanHostFramePool::flush(const FrameBufferBlock* block, QString* error) const {
    return bring(block, vkFlushMappedMemoryRanges, "vkFlushMappedMemoryRanges", error);
}
bool VulkanHostFramePool::invalidate(const FrameBufferBlock* block, QString* error) const {
    return bring(block, vkInvalidateMappedMemoryRanges, "vkInvalidateMappedMemoryRanges", error);
}

std::size_t VulkanHostFramePool::allocatedBytes() const {
    const std::shared_ptr<Impl> impl = now();
    QMutexLocker locker(&impl->mutex);
    return impl->allocatedBytes;
}

std::size_t VulkanHostFramePool::idleBytes() const {
    const std::shared_ptr<Impl> impl = now();
    QMutexLocker locker(&impl->mutex);
    return impl->idleBytes;
}
