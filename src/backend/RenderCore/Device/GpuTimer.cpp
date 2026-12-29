#include "GpuTimer.h"

#include "VulkanContext.h"

GpuTimer::~GpuTimer() {
    destroy();
}

void GpuTimer::create(VulkanContext& context, std::uint32_t slotCount) {
    destroy();
    std::uint32_t families = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(context.physicalDevice(), &families, nullptr);
    std::vector<VkQueueFamilyProperties> properties(families);
    vkGetPhysicalDeviceQueueFamilyProperties(context.physicalDevice(), &families, properties.data());
    const std::uint32_t family = context.queueFamily();
    const std::uint32_t bits = family < families ? properties[family].timestampValidBits : 0;
    if (bits == 0 || context.limits().timestampPeriod <= 0.0F || slotCount == 0) {
        return; // no timestamps on this queue: inactive
    }
    VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    info.queryType = VK_QUERY_TYPE_TIMESTAMP;
    info.queryCount = slotCount * 2;
    if (vkCreateQueryPool(context.device(), &info, nullptr, &pool_) != VK_SUCCESS) {
        pool_ = VK_NULL_HANDLE;
        return;
    }
    device_ = context.device();
    period_ = context.limits().timestampPeriod;
    validMask_ = bits >= 64 ? ~std::uint64_t(0) : (std::uint64_t(1) << bits) - 1;
    written_.assign(slotCount, false);
}

void GpuTimer::destroy() {
    if (pool_) {
        vkDestroyQueryPool(device_, pool_, nullptr);
    }
    pool_ = VK_NULL_HANDLE;
    written_.clear();
}

void GpuTimer::begin(VkCommandBuffer command, std::uint32_t slot) {
    if (!pool_ || slot >= written_.size()) {
        return;
    }
    vkCmdResetQueryPool(command, pool_, slot * 2, 2);
    vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, pool_, slot * 2);
    written_[slot] = false;
}

void GpuTimer::end(VkCommandBuffer command, std::uint32_t slot) {
    if (!pool_ || slot >= written_.size()) {
        return;
    }
    vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool_, slot * 2 + 1);
    written_[slot] = true;
}

bool GpuTimer::collect(std::uint32_t slot, Probe probe, double* milliseconds) {
    if (!pool_ || slot >= written_.size() || !written_[slot]) {
        return false;
    }
    written_[slot] = false;
    std::uint64_t ticks[2]{};
    if (vkGetQueryPoolResults(device_, pool_, slot * 2, 2, sizeof ticks, ticks, sizeof(std::uint64_t),
                              VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) {
        return false; // not available (should not happen after the fence)
    }
    const std::uint64_t elapsed = ((ticks[1] - ticks[0]) & validMask_);
    perf::record(probe, static_cast<std::uint64_t>(static_cast<double>(elapsed) * period_));
    if (milliseconds) {
        *milliseconds = static_cast<double>(elapsed) * period_ / 1e6;
    }
    return true;
}
