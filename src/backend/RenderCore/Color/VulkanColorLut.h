#pragma once

#include "backend/Color/ColorLut3D.h"

#include <vulkan/vulkan.h>

#include <QString>

#include <cstdint>
#include <memory>

// GPU copy of the colour pipeline LUTs for one Vulkan device: one RGBA16F
// 3D image of size x size x (2 * size) with a linear clamp sampler. Stage 0
// (input -> working) fills the lower depth half, stage 1 (working -> output)
// the upper half; the shader samples texel centres inside a half only, so
// the stages never bleed into each other. Values are float16: outputs above
// 1.0 (up to 65504) survive.
class VulkanColorLut final {
public:
    static constexpr int StageCount = 2;
    // Push-constant form of one stage: mode 0 = bypass (identity, no clamp),
    // 1 = linear shaper, 2 = log2 shaper (ColorLutShaper::Kind); shaper
    // domain [minimum, maximum]; lattice size.
    struct StageParameters {
        float mode = 0.0F;
        float minimum = 0.0F;
        float maximum = 1.0F;
        float size = 2.0F;
    };

    VulkanColorLut() = default;
    ~VulkanColorLut();
    VulkanColorLut(const VulkanColorLut&) = delete;
    VulkanColorLut& operator=(const VulkanColorLut&) = delete;

    bool create(VkDevice device, VkPhysicalDevice physicalDevice, QString* error);
    void destroy();

    // Records the upload of both stages (null = bypass) into commandBuffer if
    // `serial` differs from the uploaded one. Waits for the device to go idle
    // before replacing resources that earlier frames may still read, so it
    // must run outside a render pass. Returns false on a Vulkan failure.
    bool update(VkCommandBuffer commandBuffer, const ColorPipelineLuts& luts, quint64 serial,
                QString* error);
    const StageParameters& stage(int index) const noexcept { return stages_[index]; }

    // Changes whenever the image is recreated; descriptor sets must be rewritten.
    VkImageView imageView() const noexcept { return imageView_; }
    VkSampler sampler() const noexcept { return sampler_; }
    int size() const noexcept { return size_; }

private:
    bool createImage(int size, QString* error);
    bool ensureStaging(VkDeviceSize size, QString* error);
    void destroyImage();
    void destroyStaging();
    std::uint32_t findMemoryType(std::uint32_t typeBits, VkMemoryPropertyFlags flags) const;

    VkDevice device_ = VK_NULL_HANDLE;
    VkPhysicalDevice physicalDevice_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkImage image_ = VK_NULL_HANDLE;
    VkDeviceMemory imageMemory_ = VK_NULL_HANDLE;
    VkImageView imageView_ = VK_NULL_HANDLE;
    VkBuffer staging_ = VK_NULL_HANDLE;
    VkDeviceMemory stagingMemory_ = VK_NULL_HANDLE;
    VkDeviceSize stagingCapacity_ = 0;
    void* stagingMapped_ = nullptr;
    bool stagingCoherent_ = false;
    int size_ = 0;
    StageParameters stages_[StageCount];
    quint64 uploadedSerial_ = 0;
    bool uploaded_ = false;
};
