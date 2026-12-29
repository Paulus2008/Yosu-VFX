#include "VulkanColorLut.h"

#include <QFloat16>

#include <cstring>
#include <limits>
#include <vector>

namespace {

constexpr VkFormat LutFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
constexpr int IdentitySize = 2;

QString vkFailure(const char* operation, VkResult result) {
    return QStringLiteral("%1 failed with Vulkan error %2")
        .arg(QString::fromLatin1(operation))
        .arg(static_cast<int>(result));
}

} // namespace

VulkanColorLut::~VulkanColorLut() {
    destroy();
}

bool VulkanColorLut::create(VkDevice device, VkPhysicalDevice physicalDevice,
                            QString* error) {
    destroy();
    device_ = device;
    physicalDevice_ = physicalDevice;

    VkFormatProperties properties{};
    vkGetPhysicalDeviceFormatProperties(physicalDevice_, LutFormat, &properties);
    const VkFormatFeatureFlags required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                          VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    if ((properties.optimalTilingFeatures & required) != required) {
        *error = QStringLiteral("The Vulkan device cannot filter RGBA16F 3D LUTs.");
        return false;
    }

    VkSamplerCreateInfo samplerInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    samplerInfo.magFilter = VK_FILTER_LINEAR;
    samplerInfo.minFilter = VK_FILTER_LINEAR;
    samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.maxLod = 0.0F;
    const VkResult result = vkCreateSampler(device_, &samplerInfo, nullptr, &sampler_);
    if (result != VK_SUCCESS) {
        *error = vkFailure("vkCreateSampler", result);
        return false;
    }
    return createImage(IdentitySize, error);
}

void VulkanColorLut::destroy() {
    if (device_ == VK_NULL_HANDLE) {
        return;
    }
    destroyImage();
    destroyStaging();
    if (sampler_ != VK_NULL_HANDLE) {
        vkDestroySampler(device_, sampler_, nullptr);
    }
    sampler_ = VK_NULL_HANDLE;
    device_ = VK_NULL_HANDLE;
    physicalDevice_ = VK_NULL_HANDLE;
    uploaded_ = false;
}

bool VulkanColorLut::update(VkCommandBuffer commandBuffer, const ColorPipelineLuts& luts,
                            quint64 serial, QString* error) {
    if (device_ == VK_NULL_HANDLE) {
        return true;
    }
    if (uploaded_ && serial == uploadedSerial_) {
        return true;
    }
    // Both stages share one lattice size; a stage that is missing or does not
    // match is bypassed (identity, no clamp).
    const ColorLut3D* stageLuts[StageCount] = {luts.toWorking.get(), luts.toOutput.get()};
    int size = IdentitySize;
    for (const ColorLut3D* lut : stageLuts) {
        if (lut && lut->isValid()) {
            size = lut->size;
            break;
        }
    }
    StageParameters parameters[StageCount];
    for (int stage = 0; stage < StageCount; ++stage) {
        const ColorLut3D* lut = stageLuts[stage];
        if (lut && lut->isValid() && lut->size == size) {
            parameters[stage] = {static_cast<float>(lut->shaper.kind), lut->shaper.minimum,
                                 lut->shaper.maximum, static_cast<float>(size)};
        } else {
            stageLuts[stage] = nullptr;
            parameters[stage] = {0.0F, 0.0F, 1.0F, static_cast<float>(size)};
        }
    }
    const std::size_t points = static_cast<std::size_t>(size) * size * size;
    const VkDeviceSize bytes =
        static_cast<VkDeviceSize>(points * StageCount * 4 * sizeof(qfloat16));

    // Earlier frames may still sample the image or read the staging buffer.
    // LUT changes are rare (settings), so a full wait is acceptable.
    if (uploaded_) {
        vkDeviceWaitIdle(device_);
    }
    if (size != size_ && !createImage(size, error)) {
        return false;
    }
    if (!ensureStaging(bytes, error)) {
        return false;
    }

    auto* destination = static_cast<qfloat16*>(stagingMapped_);
    // Stage s occupies depth slices [s * size, (s + 1) * size).
    std::vector<float> rgba(points * StageCount * 4);
    for (int stage = 0; stage < StageCount; ++stage) {
        const ColorLut3D* lut = stageLuts[stage];
        float* out = rgba.data() + static_cast<std::size_t>(stage) * points * 4;
        for (std::size_t index = 0; index < points; ++index) {
            if (lut) {
                out[index * 4] = lut->rgb[index * 3];
                out[index * 4 + 1] = lut->rgb[index * 3 + 1];
                out[index * 4 + 2] = lut->rgb[index * 3 + 2];
            } else {
                // Unused (bypassed) stage: identity lattice.
                out[index * 4] = static_cast<float>(index % size) / (size - 1);
                out[index * 4 + 1] = static_cast<float>((index / size) % size) / (size - 1);
                out[index * 4 + 2] = static_cast<float>(index / (size * size)) / (size - 1);
            }
            out[index * 4 + 3] = 1.0F;
        }
    }
    qFloatToFloat16(destination, rgba.data(), static_cast<qsizetype>(rgba.size()));
    if (!stagingCoherent_) {
        VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = stagingMemory_;
        range.size = VK_WHOLE_SIZE;
        const VkResult result = vkFlushMappedMemoryRanges(device_, 1, &range);
        if (result != VK_SUCCESS) {
            *error = vkFailure("vkFlushMappedMemoryRanges", result);
            return false;
        }
    }

    VkImageMemoryBarrier toTransfer{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    toTransfer.srcAccessMask = 0;
    toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toTransfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toTransfer.image = image_;
    toTransfer.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_HOST_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr,
                         1, &toTransfer);

    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {static_cast<std::uint32_t>(size),
                        static_cast<std::uint32_t>(size),
                        static_cast<std::uint32_t>(size * StageCount)};
    vkCmdCopyBufferToImage(commandBuffer, staging_, image_,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);

    VkImageMemoryBarrier toSampled = toTransfer;
    toSampled.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toSampled.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    toSampled.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toSampled.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &toSampled);
    for (int stage = 0; stage < StageCount; ++stage) {
        stages_[stage] = parameters[stage];
    }
    uploadedSerial_ = serial;
    uploaded_ = true;
    return true;
}

bool VulkanColorLut::createImage(int size, QString* error) {
    destroyImage();
    VkImageCreateInfo imageInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    imageInfo.imageType = VK_IMAGE_TYPE_3D;
    imageInfo.format = LutFormat;
    imageInfo.extent = {static_cast<std::uint32_t>(size),
                        static_cast<std::uint32_t>(size),
                        static_cast<std::uint32_t>(size * StageCount)};
    imageInfo.mipLevels = 1;
    imageInfo.arrayLayers = 1;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkResult result = vkCreateImage(device_, &imageInfo, nullptr, &image_);
    if (result != VK_SUCCESS) {
        *error = vkFailure("vkCreateImage (3D LUT)", result);
        return false;
    }
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(device_, image_, &requirements);
    VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = findMemoryType(requirements.memoryTypeBits,
                                                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (allocation.memoryTypeIndex == std::numeric_limits<std::uint32_t>::max()) {
        *error = QStringLiteral("No device-local memory for the 3D LUT.");
        return false;
    }
    result = vkAllocateMemory(device_, &allocation, nullptr, &imageMemory_);
    if (result != VK_SUCCESS) {
        *error = vkFailure("vkAllocateMemory (3D LUT)", result);
        return false;
    }
    vkBindImageMemory(device_, image_, imageMemory_, 0);

    VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    viewInfo.image = image_;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_3D;
    viewInfo.format = LutFormat;
    viewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    result = vkCreateImageView(device_, &viewInfo, nullptr, &imageView_);
    if (result != VK_SUCCESS) {
        *error = vkFailure("vkCreateImageView (3D LUT)", result);
        return false;
    }
    size_ = size;
    uploaded_ = false;
    return true;
}

bool VulkanColorLut::ensureStaging(VkDeviceSize size, QString* error) {
    if (staging_ != VK_NULL_HANDLE && stagingCapacity_ >= size) {
        return true;
    }
    destroyStaging();
    VkBufferCreateInfo bufferInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bufferInfo.size = size;
    bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkResult result = vkCreateBuffer(device_, &bufferInfo, nullptr, &staging_);
    if (result != VK_SUCCESS) {
        *error = vkFailure("vkCreateBuffer (LUT staging)", result);
        return false;
    }
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device_, staging_, &requirements);
    std::uint32_t memoryType = findMemoryType(
        requirements.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    stagingCoherent_ = memoryType != std::numeric_limits<std::uint32_t>::max();
    if (!stagingCoherent_) {
        memoryType = findMemoryType(requirements.memoryTypeBits,
                                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    }
    if (memoryType == std::numeric_limits<std::uint32_t>::max()) {
        *error = QStringLiteral("No host-visible memory for the LUT upload.");
        return false;
    }
    VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = memoryType;
    result = vkAllocateMemory(device_, &allocation, nullptr, &stagingMemory_);
    if (result != VK_SUCCESS) {
        *error = vkFailure("vkAllocateMemory (LUT staging)", result);
        return false;
    }
    vkBindBufferMemory(device_, staging_, stagingMemory_, 0);
    result = vkMapMemory(device_, stagingMemory_, 0, VK_WHOLE_SIZE, 0, &stagingMapped_);
    if (result != VK_SUCCESS) {
        *error = vkFailure("vkMapMemory (LUT staging)", result);
        return false;
    }
    stagingCapacity_ = size;
    return true;
}

void VulkanColorLut::destroyImage() {
    if (imageView_ != VK_NULL_HANDLE) vkDestroyImageView(device_, imageView_, nullptr);
    if (image_ != VK_NULL_HANDLE) vkDestroyImage(device_, image_, nullptr);
    if (imageMemory_ != VK_NULL_HANDLE) vkFreeMemory(device_, imageMemory_, nullptr);
    imageView_ = VK_NULL_HANDLE;
    image_ = VK_NULL_HANDLE;
    imageMemory_ = VK_NULL_HANDLE;
    size_ = 0;
    uploaded_ = false;
}

void VulkanColorLut::destroyStaging() {
    if (stagingMapped_) vkUnmapMemory(device_, stagingMemory_);
    if (staging_ != VK_NULL_HANDLE) vkDestroyBuffer(device_, staging_, nullptr);
    if (stagingMemory_ != VK_NULL_HANDLE) vkFreeMemory(device_, stagingMemory_, nullptr);
    stagingMapped_ = nullptr;
    staging_ = VK_NULL_HANDLE;
    stagingMemory_ = VK_NULL_HANDLE;
    stagingCapacity_ = 0;
}

std::uint32_t VulkanColorLut::findMemoryType(std::uint32_t typeBits,
                                             VkMemoryPropertyFlags flags) const {
    VkPhysicalDeviceMemoryProperties properties{};
    vkGetPhysicalDeviceMemoryProperties(physicalDevice_, &properties);
    for (std::uint32_t index = 0; index < properties.memoryTypeCount; ++index) {
        if ((typeBits & (1U << index)) != 0 &&
            (properties.memoryTypes[index].propertyFlags & flags) == flags) {
            return index;
        }
    }
    return std::numeric_limits<std::uint32_t>::max();
}
