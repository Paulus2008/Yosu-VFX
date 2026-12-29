#include "VulkanColorStages.h"

#include "backend/RenderCore/Device/VulkanContext.h"

#include <QObject>

#include <array>
#include <cstring>
#include <limits>
#include <vector>

namespace {

struct Texture {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    unsigned binding = 0;
};

struct Uniform {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
};

struct StageResources {
    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    Uniform uniform;
    std::vector<Texture> textures;
};

std::string passThrough(const ColorGpuStage& stage) {
    return "vec4 " + stage.functionName + "(vec4 inPixel) {\n    return inPixel;\n}\n";
}

} // namespace

class VulkanColorStages::Impl final {
public:
    explicit Impl(std::shared_ptr<VulkanContext> context)
        : context_(std::move(context)),
          device_(context_->device()) {}

    ~Impl() {
        for (StageResources& stage : stages_) {
            for (Texture& texture : stage.textures) {
                destroyTexture(texture);
            }
            if (stage.uniform.buffer != VK_NULL_HANDLE) {
                vkDestroyBuffer(device_, stage.uniform.buffer, nullptr);
            }
            if (stage.uniform.memory != VK_NULL_HANDLE) {
                vkFreeMemory(device_, stage.uniform.memory, nullptr);
            }
            if (stage.layout != VK_NULL_HANDLE) {
                vkDestroyDescriptorSetLayout(device_, stage.layout, nullptr);
            }
        }
        if (pool_ != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(device_, pool_, nullptr);
        }
    }

    bool create(const ColorGpuProgram& program, QString* error) {
        program_ = program;
        const ColorGpuStage* stages[] = {&program_.toWorking, &program_.toOutput};
        std::uint32_t uniformCount = 0;
        std::uint32_t samplerCount = 0;
        for (int index = 0; index < 2; ++index) {
            const ColorGpuStage& stage = *stages[index];
            if (stage.identity) {
                if (!createLayout(stage, stages_[index], error)) {
                    return false;
                }
                continue;
            }
            uniformCount += stage.uniformBuffer.empty() ? 0 : 1;
            samplerCount += static_cast<std::uint32_t>(stage.textures.size());
            if (!createLayout(stage, stages_[index], error) ||
                !createUniform(stage, stages_[index], error)) {
                return false;
            }
            for (const ColorGpuTexture& texture : stage.textures) {
                Texture created;
                if (!createTexture(texture, &created, error)) {
                    destroyTexture(created);
                    return false;
                }
                stages_[index].textures.push_back(created);
            }
        }
        return createSets(uniformCount, samplerCount, error);
    }

    std::string shaderSource() const {
        std::string source;
        for (const ColorGpuStage* stage : {&program_.toWorking, &program_.toOutput}) {
            source += stage->identity ? passThrough(*stage) : stage->shaderText;
            source += '\n';
        }
        return source;
    }

    const VkDescriptorSetLayout* setLayouts() const {
        layouts_ = {stages_[0].layout, stages_[1].layout};
        return layouts_.data();
    }

    void bind(VkCommandBuffer command, VkPipelineLayout layout) const {
        const VkDescriptorSet sets[] = {stages_[0].set, stages_[1].set};
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 1, 2, sets, 0,
                                nullptr);
    }

private:
    bool createLayout(const ColorGpuStage& stage, StageResources& resources, QString* error) {
        std::vector<VkDescriptorSetLayoutBinding> bindings;
        if (!stage.identity && !stage.uniformBuffer.empty()) {
            bindings.push_back(
                {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
        }
        if (!stage.identity) {
            for (const ColorGpuTexture& texture : stage.textures) {
                bindings.push_back({texture.binding, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                    1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
            }
        }
        VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        info.bindingCount = static_cast<std::uint32_t>(bindings.size());
        info.pBindings = bindings.data();
        const VkResult result = vkCreateDescriptorSetLayout(device_, &info, nullptr,
                                                            &resources.layout);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreateDescriptorSetLayout (OCIO)", result);
            return false;
        }
        return true;
    }

    bool allocate(const VkMemoryRequirements& requirements, VkMemoryPropertyFlags required,
                  VkDeviceMemory* memory, QString* error) {
        const std::uint32_t type =
            context_->findMemoryType(requirements.memoryTypeBits, required);
        if (type == std::numeric_limits<std::uint32_t>::max()) {
            *error = QObject::tr("No Vulkan memory type for the color shader resources.");
            return false;
        }
        VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        info.allocationSize = requirements.size;
        info.memoryTypeIndex = type;
        const VkResult result = vkAllocateMemory(device_, &info, nullptr, memory);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkAllocateMemory (OCIO)", result);
            return false;
        }
        return true;
    }

    bool createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer* buffer,
                      VkDeviceMemory* memory, const void* contents, QString* error) {
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = size;
        info.usage = usage;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VkResult result = vkCreateBuffer(device_, &info, nullptr, buffer);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreateBuffer (OCIO)", result);
            return false;
        }
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(device_, *buffer, &requirements);
        if (!allocate(requirements,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      memory, error)) {
            return false;
        }
        vkBindBufferMemory(device_, *buffer, *memory, 0);
        void* mapped = nullptr;
        result = vkMapMemory(device_, *memory, 0, VK_WHOLE_SIZE, 0, &mapped);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkMapMemory (OCIO)", result);
            return false;
        }
        std::memcpy(mapped, contents, static_cast<std::size_t>(size));
        vkUnmapMemory(device_, *memory);
        return true;
    }

    bool createUniform(const ColorGpuStage& stage, StageResources& resources, QString* error) {
        if (stage.uniformBuffer.empty()) {
            return true;
        }
        return createBuffer(stage.uniformBuffer.size(), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                            &resources.uniform.buffer, &resources.uniform.memory,
                            stage.uniformBuffer.data(), error);
    }

    bool createTexture(const ColorGpuTexture& source, Texture* texture, QString* error) {
        // RGB tables are padded to RGBA: three-channel float formats are rarely
        // sampleable.
        const VkFormat format =
            source.channels == 1 ? VK_FORMAT_R32_SFLOAT : VK_FORMAT_R32G32B32A32_SFLOAT;
        VkFormatProperties properties{};
        vkGetPhysicalDeviceFormatProperties(context_->physicalDevice(), format, &properties);
        const VkFormatFeatureFlags needed =
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
            (source.linear ? VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT : 0);
        if ((properties.optimalTilingFeatures & needed) != needed) {
            *error = QObject::tr("The Vulkan device cannot filter float lookup textures.");
            return false;
        }
        const std::size_t texels =
            static_cast<std::size_t>(source.width) * source.height * source.depth;
        const int components = source.channels == 1 ? 1 : 4;
        std::vector<float> pixels(texels * static_cast<std::size_t>(components), 0.0F);
        for (std::size_t texel = 0; texel < texels; ++texel) {
            for (int channel = 0; channel < source.channels; ++channel) {
                pixels[texel * components + static_cast<std::size_t>(channel)] =
                    source.values[texel * static_cast<std::size_t>(source.channels) +
                                  static_cast<std::size_t>(channel)];
            }
            if (components == 4) {
                pixels[texel * 4 + 3] = 1.0F;
            }
        }

        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.imageType = source.is3D() ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
        info.format = format;
        info.extent = {static_cast<std::uint32_t>(source.width),
                       static_cast<std::uint32_t>(source.height),
                       static_cast<std::uint32_t>(source.depth)};
        info.mipLevels = 1;
        info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_OPTIMAL;
        info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkResult result = vkCreateImage(device_, &info, nullptr, &texture->image);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreateImage (OCIO)", result);
            return false;
        }
        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(device_, texture->image, &requirements);
        if (!allocate(requirements, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &texture->memory,
                      error)) {
            return false;
        }
        vkBindImageMemory(device_, texture->image, texture->memory, 0);
        if (!upload(*texture, info.extent, pixels, error)) {
            return false;
        }

        VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        viewInfo.image = texture->image;
        viewInfo.viewType = source.is3D() ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = format;
        viewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        result = vkCreateImageView(device_, &viewInfo, nullptr, &texture->view);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreateImageView (OCIO)", result);
            return false;
        }
        VkSamplerCreateInfo samplerInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        samplerInfo.magFilter = source.linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        samplerInfo.minFilter = samplerInfo.magFilter;
        samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.maxLod = 0.0F;
        result = vkCreateSampler(device_, &samplerInfo, nullptr, &texture->sampler);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreateSampler (OCIO)", result);
            return false;
        }
        texture->binding = source.binding;
        return true;
    }

    // Staging copy into the texture, which ends in SHADER_READ_ONLY_OPTIMAL.
    bool upload(const Texture& texture, const VkExtent3D& extent,
                const std::vector<float>& pixels, QString* error) {
        VkBuffer staging = VK_NULL_HANDLE;
        VkDeviceMemory stagingMemory = VK_NULL_HANDLE;
        VkCommandPool pool = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        const auto cleanup = [&] {
            if (fence != VK_NULL_HANDLE) {
                vkDestroyFence(device_, fence, nullptr);
            }
            if (pool != VK_NULL_HANDLE) {
                vkDestroyCommandPool(device_, pool, nullptr);
            }
            if (staging != VK_NULL_HANDLE) {
                vkDestroyBuffer(device_, staging, nullptr);
            }
            if (stagingMemory != VK_NULL_HANDLE) {
                vkFreeMemory(device_, stagingMemory, nullptr);
            }
        };
        const VkDeviceSize bytes = pixels.size() * sizeof(float);
        if (!createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &staging, &stagingMemory,
                          pixels.data(), error)) {
            cleanup();
            return false;
        }
        VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        poolInfo.queueFamilyIndex = context_->queueFamily();
        VkCommandBuffer command = VK_NULL_HANDLE;
        VkCommandBufferAllocateInfo commandInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        commandInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        commandInfo.commandBufferCount = 1;
        VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VkResult result = vkCreateCommandPool(device_, &poolInfo, nullptr, &pool);
        if (result == VK_SUCCESS) {
            commandInfo.commandPool = pool;
            result = vkAllocateCommandBuffers(device_, &commandInfo, &command);
        }
        if (result == VK_SUCCESS) {
            result = vkCreateFence(device_, &fenceInfo, nullptr, &fence);
        }
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("OCIO texture upload setup", result);
            cleanup();
            return false;
        }
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(command, &begin);
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.srcAccessMask = 0;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = texture.image;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                             &barrier);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = extent;
        vkCmdCopyBufferToImage(command, staging, texture.image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                             &barrier);
        vkEndCommandBuffer(command);
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &command;
        result = context_->submit(VulkanContext::Queue::Graphics, submit, fence);
        if (result == VK_SUCCESS) {
            result = context_->wait(fence);
        }
        cleanup();
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("OCIO texture upload", result);
            return false;
        }
        return true;
    }

    bool createSets(std::uint32_t uniformCount, std::uint32_t samplerCount, QString* error) {
        std::vector<VkDescriptorPoolSize> sizes;
        if (uniformCount > 0) {
            sizes.push_back({VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, uniformCount});
        }
        if (samplerCount > 0) {
            sizes.push_back({VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, samplerCount});
        }
        if (sizes.empty()) {
            // A pool needs one size entry even for empty sets.
            sizes.push_back({VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1});
        }
        VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        poolInfo.maxSets = 2;
        poolInfo.poolSizeCount = static_cast<std::uint32_t>(sizes.size());
        poolInfo.pPoolSizes = sizes.data();
        VkResult result = vkCreateDescriptorPool(device_, &poolInfo, nullptr, &pool_);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreateDescriptorPool (OCIO)", result);
            return false;
        }
        const VkDescriptorSetLayout layouts[] = {stages_[0].layout, stages_[1].layout};
        VkDescriptorSet sets[2] = {};
        VkDescriptorSetAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        allocateInfo.descriptorPool = pool_;
        allocateInfo.descriptorSetCount = 2;
        allocateInfo.pSetLayouts = layouts;
        result = vkAllocateDescriptorSets(device_, &allocateInfo, sets);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkAllocateDescriptorSets (OCIO)", result);
            return false;
        }
        for (int index = 0; index < 2; ++index) {
            StageResources& stage = stages_[index];
            stage.set = sets[index];
            std::vector<VkDescriptorBufferInfo> buffers;
            std::vector<VkDescriptorImageInfo> images;
            buffers.reserve(1);
            images.reserve(stage.textures.size());
            std::vector<VkWriteDescriptorSet> writes;
            if (stage.uniform.buffer != VK_NULL_HANDLE) {
                buffers.push_back({stage.uniform.buffer, 0, VK_WHOLE_SIZE});
                VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                write.dstSet = stage.set;
                write.dstBinding = 0;
                write.descriptorCount = 1;
                write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
                write.pBufferInfo = &buffers.back();
                writes.push_back(write);
            }
            for (const Texture& texture : stage.textures) {
                images.push_back(
                    {texture.sampler, texture.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
                VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                write.dstSet = stage.set;
                write.dstBinding = texture.binding;
                write.descriptorCount = 1;
                write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                write.pImageInfo = &images.back();
                writes.push_back(write);
            }
            if (!writes.empty()) {
                vkUpdateDescriptorSets(device_, static_cast<std::uint32_t>(writes.size()),
                                       writes.data(), 0, nullptr);
            }
        }
        return true;
    }

    void destroyTexture(Texture& texture) {
        if (texture.sampler != VK_NULL_HANDLE) {
            vkDestroySampler(device_, texture.sampler, nullptr);
        }
        if (texture.view != VK_NULL_HANDLE) {
            vkDestroyImageView(device_, texture.view, nullptr);
        }
        if (texture.image != VK_NULL_HANDLE) {
            vkDestroyImage(device_, texture.image, nullptr);
        }
        if (texture.memory != VK_NULL_HANDLE) {
            vkFreeMemory(device_, texture.memory, nullptr);
        }
        texture = Texture{};
    }

    std::shared_ptr<VulkanContext> context_;
    VkDevice device_ = VK_NULL_HANDLE;
    ColorGpuProgram program_;
    std::array<StageResources, 2> stages_;
    mutable std::array<VkDescriptorSetLayout, 2> layouts_{};
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
};

VulkanColorStages::VulkanColorStages(std::shared_ptr<VulkanContext> context)
    : impl_(std::make_unique<Impl>(std::move(context))) {}

VulkanColorStages::~VulkanColorStages() = default;

bool VulkanColorStages::create(const ColorGpuProgram& program, QString* error) {
    return impl_->create(program, error);
}

std::string VulkanColorStages::shaderSource() const {
    return impl_->shaderSource();
}

const VkDescriptorSetLayout* VulkanColorStages::setLayouts() const {
    return impl_->setLayouts();
}

void VulkanColorStages::bind(VkCommandBuffer command, VkPipelineLayout layout) const {
    impl_->bind(command, layout);
}
