#include "VulkanEffectProcessor.h"

#include "backend/Effects/Composition/CompositionPlan.h"

#include <QLoggingCategory>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <future>
#include <limits>
#include <vector>

namespace {

Q_LOGGING_CATEGORY(lcEffects, "fx.effects")

constexpr int BindingCount = 6;
// Growth steps of a Frame: descriptor sets per pool, floats per buffer.
constexpr std::uint32_t SetsPerPool = 64;
constexpr int FloatsPerBuffer = 16384;

struct PassConstants {
    std::int32_t kernel = 0;
    std::int32_t offset = 0;
    std::int32_t width = 0;
    std::int32_t height = 0;
    float toWorking[4]{};
    std::int32_t begin[2]{};
    std::int32_t end[2]{};
    std::int32_t targetOrigin[2]{};
    std::int32_t inputOrigins[3][2]{};
};
static_assert(sizeof(PassConstants) == 80, "Push constants must match working_effects.comp");

} // namespace

struct VulkanEffectProcessor::Frame::Resources {
    struct Buffer {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        float* mapped = nullptr;
        int capacity = 0;
    };

    VkDevice device = VK_NULL_HANDLE;
    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    std::vector<VkDescriptorPool> pools;
    std::vector<VkDescriptorSet> sets;
    std::size_t usedSets = 0;
    std::vector<Buffer> buffers;
    std::size_t currentBuffer = 0;
    int usedFloats = 0;
    // Cached masks the submission reads, and those it renders.
    std::vector<VulkanMaskCache::PicturePtr> cached;
    std::vector<VulkanMaskCache::PicturePtr> rendered;

    ~Resources() {
        if (device == VK_NULL_HANDLE) {
            return;
        }
        for (Buffer& buffer : buffers) {
            if (buffer.mapped) vkUnmapMemory(device, buffer.memory);
            if (buffer.buffer != VK_NULL_HANDLE) vkDestroyBuffer(device, buffer.buffer, nullptr);
            if (buffer.memory != VK_NULL_HANDLE) vkFreeMemory(device, buffer.memory, nullptr);
        }
        for (VkDescriptorPool pool : pools) {
            vkDestroyDescriptorPool(device, pool, nullptr);
        }
    }

    void reset() noexcept {
        usedSets = 0;
        currentBuffer = 0;
        usedFloats = 0;
        cached.clear();
        rendered.clear();
    }
};

VulkanEffectProcessor::Frame::Frame(std::unique_ptr<Resources> resources)
    : resources_(std::move(resources)) {}
VulkanEffectProcessor::Frame::~Frame() = default;
void VulkanEffectProcessor::Frame::reset() noexcept { resources_->reset(); }

class VulkanEffectProcessor::Impl final {
public:
    explicit Impl(std::shared_ptr<VulkanContext> context)
        : context(context), maskCache(std::move(context)) {}

    ~Impl() {
        VkDevice device = context->device();
        for (const std::shared_future<Pipeline>& pipeline : pipelines) {
            if (pipeline.valid() && pipeline.get().handle != VK_NULL_HANDLE) vkDestroyPipeline(device, pipeline.get().handle, nullptr);
        }
        if (pipelineLayout != VK_NULL_HANDLE) vkDestroyPipelineLayout(device, pipelineLayout, nullptr);
        if (setLayout != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
        if (sampler != VK_NULL_HANDLE) vkDestroySampler(device, sampler, nullptr);
        if (dummyView != VK_NULL_HANDLE) vkDestroyImageView(device, dummyView, nullptr);
        if (dummyImage != VK_NULL_HANDLE) vkDestroyImage(device, dummyImage, nullptr);
        if (dummyMemory != VK_NULL_HANDLE) vkFreeMemory(device, dummyMemory, nullptr);
    }

    bool initialize(QString* error) {
        VkDevice device = context->device();
        VkDescriptorSetLayoutBinding bindings[BindingCount]{};
        const VkDescriptorType types[BindingCount] = {
            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
            VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER};
        for (std::uint32_t binding = 0; binding < BindingCount; ++binding) {
            bindings[binding].binding = binding;
            bindings[binding].descriptorType = types[binding];
            bindings[binding].descriptorCount = 1;
            bindings[binding].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        }
        VkDescriptorSetLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        layoutInfo.bindingCount = BindingCount;
        layoutInfo.pBindings = bindings;
        VkResult result = vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &setLayout);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreateDescriptorSetLayout (effects)", result);
            return false;
        }
        const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PassConstants)};
        VkPipelineLayoutCreateInfo pipelineLayoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pipelineLayoutInfo.setLayoutCount = 1;
        pipelineLayoutInfo.pSetLayouts = &setLayout;
        pipelineLayoutInfo.pushConstantRangeCount = 1;
        pipelineLayoutInfo.pPushConstantRanges = &push;
        result = vkCreatePipelineLayout(device, &pipelineLayoutInfo, nullptr, &pipelineLayout);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreatePipelineLayout (effects)", result);
            return false;
        }
        if (!compile(QStringLiteral("working_effects.rgba16f.comp.spv"), &pipelines[0], error) ||
            !compile(QStringLiteral("working_effects.rgba32f.comp.spv"), &pipelines[1], error)) {
            return false;
        }
        VkSamplerCreateInfo samplerInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        samplerInfo.magFilter = VK_FILTER_NEAREST;
        samplerInfo.minFilter = VK_FILTER_NEAREST;
        samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        result = vkCreateSampler(device, &samplerInfo, nullptr, &sampler);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreateSampler (effects)", result);
            return false;
        }
        return createDummyLut(error);
    }

    struct Pipeline {
        VkPipeline handle = VK_NULL_HANDLE;
        QString error;
    };

    // The driver takes seconds for this shader the first time after an installation or a
    // driver update: on a thread of its own, the first composition waits for it.
    bool compile(const QString& shaderName, std::shared_future<Pipeline>* pipeline, QString* error) {
        const QByteArray code = context->loadShader(shaderName, error);
        if (code.isEmpty()) {
            return false;
        }
        *pipeline = std::async(std::launch::async, [this, code] { return compiled(code); }).share();
        return true;
    }

    Pipeline compiled(const QByteArray& code) const {
        Pipeline made;
        VkShaderModule shader = context->createShaderModule(code, &made.error);
        if (shader == VK_NULL_HANDLE) {
            return made;
        }
        VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        info.stage.module = shader;
        info.stage.pName = "main";
        info.layout = pipelineLayout;
        const VkResult result = vkCreateComputePipelines(context->device(), VK_NULL_HANDLE, 1, &info, nullptr, &made.handle);
        vkDestroyShaderModule(context->device(), shader, nullptr);
        if (result != VK_SUCCESS) {
            made.error = VulkanContext::vkFailure("vkCreateComputePipelines (effects)", result);
        }
        return made;
    }

    // Waits for it.
    const Pipeline& pipelineFor(Format format) const { return pipelines[format == Format::Rgba32F ? 1 : 0].get(); }

    // Binding 3 must always hold a valid 3D image; without stage 0 it is
    // this 1x1x1 placeholder, never sampled.
    bool createDummyLut(QString* error) {
        VkDevice device = context->device();
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.imageType = VK_IMAGE_TYPE_3D;
        info.format = VK_FORMAT_R8G8B8A8_UNORM;
        info.extent = {1, 1, 1};
        info.mipLevels = 1;
        info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_OPTIMAL;
        info.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkResult result = vkCreateImage(device, &info, nullptr, &dummyImage);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreateImage (effects placeholder)", result);
            return false;
        }
        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(device, dummyImage, &requirements);
        VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = context->findMemoryType(requirements.memoryTypeBits,
                                                             VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (allocation.memoryTypeIndex == std::numeric_limits<std::uint32_t>::max()) {
            *error = QStringLiteral("No device-local memory for the effect placeholder.");
            return false;
        }
        result = vkAllocateMemory(device, &allocation, nullptr, &dummyMemory);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkAllocateMemory (effects placeholder)", result);
            return false;
        }
        vkBindImageMemory(device, dummyImage, dummyMemory, 0);
        VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        viewInfo.image = dummyImage;
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_3D;
        viewInfo.format = info.format;
        viewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        result = vkCreateImageView(device, &viewInfo, nullptr, &dummyView);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreateImageView (effects placeholder)", result);
            return false;
        }
        return true;
    }

    std::unique_ptr<Frame> createFrame(QString*) {
        auto resources = std::make_unique<Frame::Resources>();
        resources->device = context->device();
        resources->layout = setLayout;
        return std::make_unique<Frame>(std::move(resources));
    }

    // --- Frame arena ---------------------------------------------------------------

    bool nextSet(Frame::Resources& resources, VkDescriptorSet* set, QString* error) {
        if (resources.usedSets == resources.sets.size()) {
            const VkDescriptorPoolSize sizes[] = {
                {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4 * SetsPerPool},
                {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, SetsPerPool},
                {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, SetsPerPool}};
            VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            poolInfo.maxSets = SetsPerPool;
            poolInfo.poolSizeCount = 3;
            poolInfo.pPoolSizes = sizes;
            VkDescriptorPool pool = VK_NULL_HANDLE;
            VkResult result = vkCreateDescriptorPool(resources.device, &poolInfo, nullptr, &pool);
            if (result != VK_SUCCESS) {
                *error = VulkanContext::vkFailure("vkCreateDescriptorPool (effects)", result);
                return false;
            }
            resources.pools.push_back(pool);
            std::vector<VkDescriptorSetLayout> layouts(SetsPerPool, resources.layout);
            std::vector<VkDescriptorSet> sets(SetsPerPool);
            VkDescriptorSetAllocateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            setInfo.descriptorPool = pool;
            setInfo.descriptorSetCount = SetsPerPool;
            setInfo.pSetLayouts = layouts.data();
            result = vkAllocateDescriptorSets(resources.device, &setInfo, sets.data());
            if (result != VK_SUCCESS) {
                *error = VulkanContext::vkFailure("vkAllocateDescriptorSets (effects)", result);
                return false;
            }
            resources.sets.insert(resources.sets.end(), sets.begin(), sets.end());
        }
        *set = resources.sets[resources.usedSets++];
        return true;
    }

    // Copies `count` floats (at least one is reserved) into host-coherent
    // memory; returns the buffer and the first float's index in it.
    bool upload(Frame::Resources& resources, const float* values, int count, VkBuffer* buffer,
                int* offset, QString* error) {
        const int needed = std::max(count, 1);
        while (resources.currentBuffer < resources.buffers.size() &&
               resources.usedFloats + needed >
                   resources.buffers[resources.currentBuffer].capacity) {
            ++resources.currentBuffer;
            resources.usedFloats = 0;
        }
        if (resources.currentBuffer == resources.buffers.size()) {
            Frame::Resources::Buffer created;
            if (!createBuffer(resources.device, std::max(needed, FloatsPerBuffer), &created, error)) {
                return false;
            }
            resources.buffers.push_back(created);
            resources.usedFloats = 0;
        }
        Frame::Resources::Buffer& target = resources.buffers[resources.currentBuffer];
        if (count > 0) {
            std::memcpy(target.mapped + resources.usedFloats, values,
                        static_cast<std::size_t>(count) * sizeof(float));
        } else {
            target.mapped[resources.usedFloats] = 0.0F;
        }
        *buffer = target.buffer;
        *offset = resources.usedFloats;
        resources.usedFloats += needed;
        return true;
    }

    bool createBuffer(VkDevice device, int floats, Frame::Resources::Buffer* buffer,
                      QString* error) {
        VkBufferCreateInfo bufferInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bufferInfo.size = sizeof(float) * static_cast<VkDeviceSize>(floats);
        bufferInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VkResult result = vkCreateBuffer(device, &bufferInfo, nullptr, &buffer->buffer);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreateBuffer (effect parameters)", result);
            return false;
        }
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(device, buffer->buffer, &requirements);
        VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = context->findMemoryType(
            requirements.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
        if (allocation.memoryTypeIndex == std::numeric_limits<std::uint32_t>::max()) {
            vkDestroyBuffer(device, buffer->buffer, nullptr);
            *error = QStringLiteral("No host-visible memory for the effect parameters.");
            return false;
        }
        result = vkAllocateMemory(device, &allocation, nullptr, &buffer->memory);
        if (result != VK_SUCCESS) {
            vkDestroyBuffer(device, buffer->buffer, nullptr);
            *error = VulkanContext::vkFailure("vkAllocateMemory (effect parameters)", result);
            return false;
        }
        vkBindBufferMemory(device, buffer->buffer, buffer->memory, 0);
        void* mapped = nullptr;
        result = vkMapMemory(device, buffer->memory, 0, VK_WHOLE_SIZE, 0, &mapped);
        if (result != VK_SUCCESS) {
            vkDestroyBuffer(device, buffer->buffer, nullptr);
            vkFreeMemory(device, buffer->memory, nullptr);
            *error = VulkanContext::vkFailure("vkMapMemory (effect parameters)", result);
            return false;
        }
        buffer->mapped = static_cast<float*>(mapped);
        buffer->capacity = floats;
        return true;
    }

    // --- Recording -----------------------------------------------------------------

    static void computeBarrier(VkCommandBuffer command, VkPipelineStageFlags sourceStages,
                               VkAccessFlags sourceAccess, VkPipelineStageFlags targetStages,
                               VkAccessFlags targetAccess) {
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        barrier.srcAccessMask = sourceAccess;
        barrier.dstAccessMask = targetAccess;
        vkCmdPipelineBarrier(command, sourceStages, targetStages, 0, 1, &barrier, 0, nullptr, 0,
                             nullptr);
    }

    // State of one recording call.
    struct Recording {
        VkCommandBuffer command = VK_NULL_HANDLE;
        Frame::Resources* resources = nullptr;
        Format format = Format::Rgba32F;
        const CompositionProgram* program = nullptr;
        const CompositionPlan* plan = nullptr;
        const AcquireImage* acquire = nullptr;
        std::vector<const Layer*> layers; // of the program's inputs; null = not there
        std::vector<Image> images;        // of the plan, acquired on first use
        std::vector<VkImageView> views;   // of each value once it is known
        std::vector<VkDescriptorSet> sets; // of each step, shared by its tiles
        VkBuffer parameters = VK_NULL_HANDLE; // of all steps
        int firstParameter = 0;
    };

    void begin(Recording& recording) {
        if (!dummyReady) {
            VkImageMemoryBarrier toReadable{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            toReadable.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            toReadable.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            toReadable.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            toReadable.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            toReadable.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            toReadable.image = dummyImage;
            toReadable.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdPipelineBarrier(recording.command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                                 &toReadable);
            dummyReady = true;
        }
        vkCmdBindPipeline(recording.command, VK_PIPELINE_BIND_POINT_COMPUTE,
                          pipelineFor(recording.format).handle);
    }

    void end(Recording& recording) {
        computeBarrier(recording.command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       VK_ACCESS_SHADER_WRITE_BIT,
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT |
                           VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                       VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                           VK_ACCESS_TRANSFER_READ_BIT);
    }

    // The image of a value a step writes, moved to GENERAL on first use.
    bool target(Recording& recording, int value, QString* error) {
        const auto index = static_cast<std::size_t>(value);
        if (recording.views[index] != VK_NULL_HANDLE) {
            return true;
        }
        const auto number = static_cast<std::size_t>(recording.plan->images[index]);
        Image& image = recording.images[number];
        if (image.view == VK_NULL_HANDLE) {
            if (!(*recording.acquire)(recording.plan->imageSizes[number], &image, error)) {
                if (error->isEmpty()) {
                    *error = QStringLiteral("No image for the effect passes.");
                }
                return false;
            }
            toGeneral(recording, image.image);
        }
        recording.views[index] = image.view;
        return true;
    }

    // A new image (content undefined) into the layout of the passes. The
    // caller may hand out an image an earlier submission still uses (export
    // frames in flight): its work comes first.
    static void toGeneral(Recording& recording, VkImage image) {
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(recording.command,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                             &barrier);
    }

    // The descriptor set of a step: its inputs, its target, the parameters.
    bool bind(Recording& recording, int index, const ToWorking* stage, QString* error) {
        VkDescriptorSet& set = recording.sets[static_cast<std::size_t>(index)];
        if (set != VK_NULL_HANDLE) {
            return true;
        }
        if (!nextSet(*recording.resources, &set, error)) {
            return false;
        }
        const CompositionProgram::Step& step = recording.program->steps[static_cast<std::size_t>(index)];
        const VkImageView target = recording.views[static_cast<std::size_t>(step.output)];
        // A binding must hold a picture even if the kernel does not read it.
        const auto input = [&](std::size_t i) {
            const VkImageView view =
                step.inputs[i] >= 0 ? recording.views[static_cast<std::size_t>(step.inputs[i])] : target;
            return VkDescriptorImageInfo{sampler, view, VK_IMAGE_LAYOUT_GENERAL};
        };
        write(set, input(0), input(1), input(2), target, recording.parameters, stage);
        return true;
    }

    void write(VkDescriptorSet set, const VkDescriptorImageInfo& source, const VkDescriptorImageInfo& second,
               const VkDescriptorImageInfo& third, VkImageView target, VkBuffer parameters, const ToWorking* stage) {
        const VkDescriptorBufferInfo parameterInfo{parameters, 0, VK_WHOLE_SIZE};
        const VkDescriptorImageInfo images[5] = {
            source,
            {VK_NULL_HANDLE, target, VK_IMAGE_LAYOUT_GENERAL},
            stage ? VkDescriptorImageInfo{stage->sampler, stage->lut, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}
                  : VkDescriptorImageInfo{sampler, dummyView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            second,
            third};
        VkWriteDescriptorSet writes[BindingCount]{};
        for (std::uint32_t binding = 0; binding < BindingCount; ++binding) {
            writes[binding].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[binding].dstSet = set;
            writes[binding].dstBinding = binding;
            writes[binding].descriptorCount = 1;
            writes[binding].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        }
        writes[0].pImageInfo = &images[0];
        writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        writes[1].pImageInfo = &images[1];
        writes[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[2].pBufferInfo = &parameterInfo;
        writes[3].pImageInfo = &images[2];
        writes[4].pImageInfo = &images[3];
        writes[5].pImageInfo = &images[4];
        vkUpdateDescriptorSets(context->device(), BindingCount, writes, 0, nullptr);
    }

    bool dispatch(Recording& recording, const CompositionPlan::Dispatch& dispatch, QString* error) {
        const CompositionProgram::Step& step = recording.program->steps[static_cast<std::size_t>(dispatch.step)];
        const ToWorking* stage = step.kernel == CompositionKernel::ToWorking
            ? recording.layers[static_cast<std::size_t>(step.inputs[0])]->toWorking : nullptr;
        if (!target(recording, step.output, error) || !bind(recording, dispatch.step, stage, error)) {
            return false;
        }
        const QSize size = recording.program->sizes[static_cast<std::size_t>(step.output)];
        const PixelRegion& area = dispatch.target;
        PassConstants constants;
        constants.kernel = step.kernel;
        constants.offset = recording.firstParameter + step.parameters;
        constants.width = size.width();
        constants.height = size.height();
        if (stage) {
            constants.toWorking[0] = stage->stage.mode;
            constants.toWorking[1] = stage->stage.minimum;
            constants.toWorking[2] = stage->stage.maximum;
            constants.toWorking[3] = stage->stage.size;
        }
        constants.begin[0] = area.x0;
        constants.begin[1] = area.y0;
        constants.end[0] = area.x1;
        constants.end[1] = area.y1;
        std::copy(dispatch.targetOrigin.begin(), dispatch.targetOrigin.end(), constants.targetOrigin);
        for (std::size_t i = 0; i < dispatch.inputOrigins.size(); ++i) {
            std::copy(dispatch.inputOrigins[i].begin(), dispatch.inputOrigins[i].end(), constants.inputOrigins[i]);
        }
        // Earlier writes (conversion, copies, previous passes) before this
        // pass reads them, and earlier reads before it overwrites the target.
        computeBarrier(recording.command,
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                       VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        vkCmdBindDescriptorSets(recording.command, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 0, 1,
                                &recording.sets[static_cast<std::size_t>(dispatch.step)], 0, nullptr);
        vkCmdPushConstants(recording.command, pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants),
                           &constants);
        vkCmdDispatch(recording.command, static_cast<std::uint32_t>((area.width() + 7) / 8),
                      static_cast<std::uint32_t>((area.height() + 7) / 8), 1);
        return true;
    }

    // --- Mask cache ----------------------------------------------------------------

    static VulkanMaskCache::Key maskKey(const CompositionProgram& program, std::size_t first, std::size_t end,
                                        Format format) {
        const QSize size = program.sizes[static_cast<std::size_t>(program.steps[first].output)];
        VulkanMaskCache::Key key{static_cast<float>(size.width()), static_cast<float>(size.height()),
                                 format == Format::Rgba32F ? 1.0F : 0.0F};
        for (std::size_t i = first; i < end; ++i) {
            const CompositionProgram::Step& step = program.steps[i];
            const auto parameters = program.parameters.begin() + step.parameters;
            key.push_back(static_cast<float>(step.kernel));
            key.push_back(static_cast<float>(step.parameterCount));
            key.insert(key.end(), parameters, parameters + step.parameterCount);
        }
        return key;
    }

    // The mask that starts at step `first`: read from the cache (true: its
    // steps are not needed), or rendered into it for the next frames.
    bool readMask(Recording& recording, std::size_t first, std::size_t end) {
        const CompositionProgram& program = *recording.program;
        const auto value = static_cast<std::size_t>(program.steps[end - 1].output);
        const VulkanMaskCache::Key key = maskKey(program, first, end, recording.format);
        if (VulkanMaskCache::PicturePtr cached = maskCache.find(key)) {
            recording.views[value] = cached->view;
            recording.resources->cached.push_back(std::move(cached));
            return true;
        }
        if (VulkanMaskCache::PicturePtr fresh =
                maskCache.add(key, program.sizes[value],
                              recording.format == Format::Rgba32F ? VK_FORMAT_R32G32B32A32_SFLOAT
                                                                  : VK_FORMAT_R16G16B16A16_SFLOAT)) {
            toGeneral(recording, fresh->image);
            recording.views[value] = fresh->view;
            recording.resources->rendered.push_back(std::move(fresh));
        }
        return false;
    }

    // A table (EffectMediaRequest::table) as a picture: uploaded once, then read from the
    // cache by every frame.
    bool readTable(Recording& recording, const EffectMediaRequest& request, VkImageView* view, QString* error) {
        const QImage& atlas = *request.table;
        VulkanMaskCache::Key key{-1.0F, recording.format == Format::Rgba32F ? 1.0F : 0.0F}; // no size: no mask
        for (const QChar letter : request.media) {
            key.push_back(static_cast<float>(letter.unicode()));
        }
        if (VulkanMaskCache::PicturePtr cached = maskCache.find(key)) {
            *view = cached->view;
            recording.resources->cached.push_back(std::move(cached));
            return true;
        }
        Image target;
        if (VulkanMaskCache::PicturePtr fresh =
                maskCache.add(key, atlas.size(),
                              recording.format == Format::Rgba32F ? VK_FORMAT_R32G32B32A32_SFLOAT
                                                                  : VK_FORMAT_R16G16B16A16_SFLOAT, true)) {
            target = {fresh->image, fresh->view};
            recording.resources->rendered.push_back(std::move(fresh));
        } else if (!(*recording.acquire)(atlas.size(), &target, error)) {
            return false;
        }
        toGeneral(recording, target.image);
        VkBuffer texels = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
        PassConstants constants;
        constants.kernel = CompositionKernel::Table;
        constants.width = constants.end[0] = atlas.width();
        constants.height = constants.end[1] = atlas.height();
        // RGBA32F rows have no padding.
        if (!upload(*recording.resources, reinterpret_cast<const float*>(atlas.constBits()), atlas.width() * atlas.height() * 4,
                    &texels, &constants.offset, error) ||
            !nextSet(*recording.resources, &set, error)) {
            return false;
        }
        write(set, {sampler, target.view, VK_IMAGE_LAYOUT_GENERAL}, {sampler, target.view, VK_IMAGE_LAYOUT_GENERAL},
              {sampler, target.view, VK_IMAGE_LAYOUT_GENERAL}, target.view, texels, nullptr);
        vkCmdBindDescriptorSets(recording.command, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(recording.command, pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants), &constants);
        vkCmdDispatch(recording.command, static_cast<std::uint32_t>((atlas.width() + 7) / 8),
                      static_cast<std::uint32_t>((atlas.height() + 7) / 8), 1);
        *view = target.view;
        return true;
    }

    static CompositionInputs::Picture inputOf(const Layer& layer) {
        return {layer.view != VK_NULL_HANDLE ? layer.size : QSize(), layer.toWorking != nullptr};
    }

    bool recordComposition(VkCommandBuffer command, Frame& frame, const FrameComposition& composition,
                           const Layer& primary, const Layer* secondary, const AcquireImage& acquire,
                           Format format, std::uint64_t memoryBudget, Result* result, QString* error) {
        *result = {};
        CompositionInputs inputs;
        std::vector<const Layer*> layers{&primary, secondary};
        // Slots with tables, by input.
        std::vector<std::pair<std::size_t, EffectMediaRequest>> tables;
        const auto addMedia = [&](const std::vector<EffectMediaRequest>& requests, const std::vector<Layer>& media,
                                  std::vector<CompositionInputs::Picture>* pictures) {
            for (std::size_t slot = 0; slot < std::max(requests.size(), media.size()); ++slot) {
                const Layer* layer = slot < media.size() ? &media[slot] : nullptr;
                if (slot < requests.size() && requests[slot].isTable()) {
                    pictures->push_back({requests[slot].table->size(), false});
                    tables.emplace_back(layers.size(), requests[slot]);
                    layer = nullptr;
                } else {
                    pictures->push_back(layer ? inputOf(*layer) : CompositionInputs::Picture());
                }
                layers.push_back(layer);
            }
        };
        inputs.primary = inputOf(primary);
        addMedia(composition.primaryMedia(), primary.media, &inputs.primaryMedia);
        if (secondary) {
            inputs.secondary = inputOf(*secondary);
            addMedia(composition.secondary.chain().media(), secondary->media, &inputs.secondaryMedia);
        }
        const CompositionProgram program = CompositionProgram::build(composition, inputs);
        if (!program.valid) {
            *error = QStringLiteral("The effect passes read a held picture that is not there.");
            return false;
        }
        if (program.steps.empty()) {
            return true; // the source is the result
        }
        const CompositionPlan plan =
            CompositionPlan::create(program, format == Format::Rgba32F ? 16 : 8, memoryBudget);
        if (plan.isTiled() != tiled) {
            tiled = plan.isTiled();
            qCInfo(lcEffects, "Effects %s: %d x %d tiles, %d stages, %.0f MB of images", tiled ? "in tiles" : "whole",
                   plan.columns, plan.rows, plan.stages, static_cast<double>(plan.bytes) / 1048576.0);
        }

        if (const Pipeline& pipeline = pipelineFor(format); pipeline.handle == VK_NULL_HANDLE) {
            *error = pipeline.error;
            return false;
        }
        Recording recording;
        recording.command = command;
        recording.resources = &frame.resources();
        recording.format = format;
        recording.program = &program;
        recording.plan = &plan;
        recording.acquire = &acquire;
        recording.layers = std::move(layers);
        recording.images.resize(plan.imageSizes.size());
        recording.views.assign(program.sizes.size(), VK_NULL_HANDLE);
        recording.sets.assign(program.steps.size(), VK_NULL_HANDLE);
        for (std::size_t i = 0; i < recording.layers.size(); ++i) {
            recording.views[i] = recording.layers[i] ? recording.layers[i]->view : VK_NULL_HANDLE;
        }
        if (!upload(*recording.resources, program.parameters.data(), static_cast<int>(program.parameters.size()),
                    &recording.parameters, &recording.firstParameter, error)) {
            return false;
        }
        begin(recording);
        for (const auto& [input, request] : tables) {
            if (!readTable(recording, request, &recording.views[input], error)) {
                return false;
            }
        }
        for (std::size_t i = 0; i < plan.dispatches.size(); ++i) {
            const auto step = static_cast<std::size_t>(plan.dispatches[i].step);
            const int run = program.steps[step].maskRun;
            if (run >= 0 && !plan.isTiled() && (step == 0 || program.steps[step - 1].maskRun != run)) {
                std::size_t end = step + 1;
                while (end < program.steps.size() && program.steps[end].maskRun == run) {
                    ++end;
                }
                if (readMask(recording, step, end)) {
                    i += end - step - 1; // one dispatch per step without tiles
                    continue;
                }
            }
            if (!dispatch(recording, plan.dispatches[i], error)) {
                return false;
            }
        }
        end(recording);
        const auto value = static_cast<std::size_t>(program.result);
        *result = {recording.images[static_cast<std::size_t>(plan.images[value])], program.sizes[value], true};
        return true;
    }

    void discard(Frame::Resources& resources) {
        for (const VulkanMaskCache::PicturePtr& picture : resources.rendered) {
            maskCache.remove(picture);
        }
        resources.rendered.clear();
    }

    std::shared_ptr<VulkanContext> context;
    VulkanMaskCache maskCache;
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    std::array<std::shared_future<Pipeline>, 2> pipelines; // half, float
    VkSampler sampler = VK_NULL_HANDLE;
    VkImage dummyImage = VK_NULL_HANDLE;
    VkDeviceMemory dummyMemory = VK_NULL_HANDLE;
    VkImageView dummyView = VK_NULL_HANDLE;
    bool dummyReady = false;
    bool tiled = false; // the last composition, for the log
};

VulkanEffectProcessor::VulkanEffectProcessor(std::unique_ptr<Impl> impl)
    : impl_(std::move(impl)) {}
VulkanEffectProcessor::~VulkanEffectProcessor() = default;

std::unique_ptr<VulkanEffectProcessor> VulkanEffectProcessor::create(
    std::shared_ptr<VulkanContext> context, QString* error) {
    auto impl = std::make_unique<Impl>(std::move(context));
    QString reason;
    if (!impl->initialize(&reason)) {
        if (error) {
            *error = reason;
        }
        return {};
    }
    return std::unique_ptr<VulkanEffectProcessor>(new VulkanEffectProcessor(std::move(impl)));
}

std::unique_ptr<VulkanEffectProcessor::Frame> VulkanEffectProcessor::createFrame(QString* error) {
    return impl_->createFrame(error);
}

bool VulkanEffectProcessor::recordComposition(VkCommandBuffer command, Frame& frame,
                                              const FrameComposition& composition,
                                              const Layer& primary, const Layer* secondary,
                                              const AcquireImage& acquire, Format format,
                                              std::uint64_t memoryBudget, Result* result, QString* error) {
    QString reason;
    const bool ok = impl_->recordComposition(command, frame, composition, primary, secondary,
                                             acquire, format, memoryBudget, result, &reason);
    if (!ok) {
        impl_->discard(frame.resources()); // the caller will not submit it
        if (error) {
            *error = reason.isEmpty() ? QStringLiteral("Could not record the composition.") : reason;
        }
    }
    return ok;
}

void VulkanEffectProcessor::discard(Frame& frame) { impl_->discard(frame.resources()); }

VulkanMaskCache::Statistics VulkanEffectProcessor::cacheStatistics() const {
    return impl_->maskCache.statistics();
}
