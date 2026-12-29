#pragma once

#include "backend/Profiling/PerfProbe.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <vector>

class VulkanContext;

// GPU time of recorded work through timestamp queries: one pair of
// queries per slot (a ring slot / in-flight submission). begin() and end()
// go around the work in the command buffer; collect() after its fence
// reads the pair without waiting and records it into a PerfProbe. On a
// queue without timestamps the timer stays inactive and every call is a
// no-op (measuring never breaks rendering).
class GpuTimer final {
public:
    GpuTimer() = default;
    ~GpuTimer();
    GpuTimer(const GpuTimer&) = delete;
    GpuTimer& operator=(const GpuTimer&) = delete;

    void create(VulkanContext& context, std::uint32_t slotCount);
    void destroy();
    bool active() const noexcept { return pool_ != VK_NULL_HANDLE; }

    void begin(VkCommandBuffer command, std::uint32_t slot);
    void end(VkCommandBuffer command, std::uint32_t slot);
    // After the slot's fence: the measured nanoseconds into `probe`; false
    // if the slot has no complete measurement.
    bool collect(std::uint32_t slot, Probe probe, double* milliseconds = nullptr);

private:
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueryPool pool_ = VK_NULL_HANDLE;
    double period_ = 1.0;          // ns per tick
    std::uint64_t validMask_ = ~std::uint64_t(0);
    std::vector<bool> written_;    // end() recorded since the last collect()
};
