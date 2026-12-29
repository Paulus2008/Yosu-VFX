#include "VulkanOutputPacker.h"

#include "backend/Color/Signal/SignalMapping.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>

namespace {

// Push constants of video_output.comp.
struct Parameters {
    VulkanColorLut::StageParameters toWorking;
    VulkanColorLut::StageParameters toOutput;
    float mapping[3][4];
    float place[4];
    std::int32_t size[4];
    float signal[4];
};
static_assert(sizeof(Parameters) == 128, "push constant layout of video_output.comp");

constexpr std::uint32_t Group = 8;

// Memory of one picture; it outlives the packer while a device reads it.
struct Memory {
    explicit Memory(std::shared_ptr<VulkanContext> shared) : context(std::move(shared)) {}
    Memory(const Memory&) = delete;
    Memory& operator=(const Memory&) = delete;
    ~Memory() {
        vkDestroyBuffer(context->device(), buffer, nullptr);
        vkFreeMemory(context->device(), memory, nullptr);
    }

    std::shared_ptr<VulkanContext> context;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    std::byte* mapped = nullptr;
};

// Black in video levels: Y 64 and chroma 512, or RGB 64.
void fillBlack(const OutputFormat& format, std::byte* target) {
    const std::uint32_t yuv[4] = {512U | 64U << 10 | 512U << 20, 64U | 512U << 10 | 64U << 20, 512U | 64U << 10 | 512U << 20, 64U | 512U << 10 | 64U << 20};
    const std::uint32_t rgb = 64U << 22 | 64U << 12 | 64U << 2;
    const std::size_t words = format.bytes() / 4;
    for (std::size_t word = 0; word < words; ++word) {
        const std::uint32_t value = format.packing == OutputPacking::Yuv422   ? yuv[word % 4]
                                    : format.packing == OutputPacking::Rgb444 ? rgb
                                    : word < words / 2                        ? 0x10001000U
                                                                              : 0x80008000U;
        std::memcpy(target + word * 4, &value, 4);
    }
}

} // namespace

class VulkanOutputPacker::Impl final {
public:
    explicit Impl(std::shared_ptr<VulkanContext> shared) : context(std::move(shared)), device(context->device()) {}

    ~Impl() {
        vkDestroyFence(device, fence, nullptr);
        vkDestroyCommandPool(device, commands, nullptr);
        vkDestroyPipeline(device, pipeline, nullptr);
        vkDestroyPipelineLayout(device, layout, nullptr);
        vkDestroyDescriptorPool(device, descriptors, nullptr);
        vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
        vkDestroySampler(device, sampler, nullptr);
    }

    static bool check(VkResult result, const char* what, QString* error) {
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure(what, result);
        }
        return result == VK_SUCCESS;
    }

    bool create(QString* error) {
        if (fence != VK_NULL_HANDLE) {
            return true;
        }
        const QByteArray code = context->loadShader(QStringLiteral("video_output.comp.spv"), error);
        const VkShaderModule module = code.isEmpty() ? VK_NULL_HANDLE : context->createShaderModule(code, error);
        if (module == VK_NULL_HANDLE) {
            return false;
        }
        const VkDescriptorSetLayoutBinding bindings[] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                                         {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                                         {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
        VkDescriptorSetLayoutCreateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        setInfo.bindingCount = 3;
        setInfo.pBindings = bindings;
        const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Parameters)};
        VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        layoutInfo.setLayoutCount = 1;
        layoutInfo.pSetLayouts = &setLayout;
        layoutInfo.pushConstantRangeCount = 1;
        layoutInfo.pPushConstantRanges = &range;
        bool ok = check(vkCreateDescriptorSetLayout(device, &setInfo, nullptr, &setLayout), "vkCreateDescriptorSetLayout", error) &&
                  check(vkCreatePipelineLayout(device, &layoutInfo, nullptr, &layout), "vkCreatePipelineLayout", error);
        VkComputePipelineCreateInfo pipelineInfo{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        pipelineInfo.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, module, "main", nullptr};
        pipelineInfo.layout = layout;
        ok = ok && check(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &pipeline), "vkCreateComputePipelines", error);
        vkDestroyShaderModule(device, module, nullptr);

        const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
        VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        poolInfo.maxSets = 1;
        poolInfo.poolSizeCount = 2;
        poolInfo.pPoolSizes = sizes;
        ok = ok && check(vkCreateDescriptorPool(device, &poolInfo, nullptr, &descriptors), "vkCreateDescriptorPool", error);
        VkDescriptorSetAllocateInfo setAllocation{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        setAllocation.descriptorPool = descriptors;
        setAllocation.descriptorSetCount = 1;
        setAllocation.pSetLayouts = &setLayout;
        ok = ok && check(vkAllocateDescriptorSets(device, &setAllocation, &set), "vkAllocateDescriptorSets", error);
        VkSamplerCreateInfo samplerInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        samplerInfo.magFilter = samplerInfo.minFilter = VK_FILTER_LINEAR;
        samplerInfo.addressModeU = samplerInfo.addressModeV = samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        VkFormatProperties wide{};
        vkGetPhysicalDeviceFormatProperties(context->physicalDevice(), VK_FORMAT_R32G32B32A32_SFLOAT, &wide);
        if (!(wide.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)) {
            samplerInfo.magFilter = samplerInfo.minFilter = VK_FILTER_NEAREST;
        }
        ok = ok && check(vkCreateSampler(device, &samplerInfo, nullptr, &sampler), "vkCreateSampler", error);
        VkCommandPoolCreateInfo commandInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        commandInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        commandInfo.queueFamilyIndex = context->queueFamily();
        ok = ok && check(vkCreateCommandPool(device, &commandInfo, nullptr, &commands), "vkCreateCommandPool", error);
        VkCommandBufferAllocateInfo commandAllocation{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        commandAllocation.commandPool = commands;
        commandAllocation.commandBufferCount = 1;
        ok = ok && check(vkAllocateCommandBuffers(device, &commandAllocation, &command), "vkAllocateCommandBuffers", error);
        const VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        return ok && check(vkCreateFence(device, &fenceInfo, nullptr, &fence), "vkCreateFence", error);
    }

    // On the device: where the shader packs. Written word by word over the bus it
    // would take a hundred times as long as in one copy.
    // Otherwise: what the output device reads, mapped.
    std::shared_ptr<Memory> allocate(std::size_t bytes, bool onDevice, QString* error) const {
        auto result = std::make_shared<Memory>(context);
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = bytes;
        info.usage = onDevice ? VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT : VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (!check(vkCreateBuffer(device, &info, nullptr, &result->buffer), "vkCreateBuffer", error)) {
            return nullptr;
        }
        VkMemoryRequirements needs{};
        vkGetBufferMemoryRequirements(device, result->buffer, &needs);
        VkMemoryAllocateInfo memory{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        memory.allocationSize = needs.size;
        // Cached: the device reads it, and that would crawl otherwise.
        memory.memoryTypeIndex = onDevice ? context->findMemoryType(needs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)
                                          : context->findMemoryType(needs.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                                                    VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        void* mapped = nullptr;
        if (memory.memoryTypeIndex == std::numeric_limits<std::uint32_t>::max() ||
            !check(vkAllocateMemory(device, &memory, nullptr, &result->memory), "vkAllocateMemory", error) ||
            !check(vkBindBufferMemory(device, result->buffer, result->memory, 0), "vkBindBufferMemory", error) ||
            (!onDevice && !check(vkMapMemory(device, result->memory, 0, VK_WHOLE_SIZE, 0, &mapped), "vkMapMemory", error))) {
            return nullptr;
        }
        result->mapped = static_cast<std::byte*>(mapped);
        return result;
    }

    // One nobody holds; made when all are held and there are fewer than Pictures.
    std::shared_ptr<Memory> freeMemory(std::size_t bytes, QString* error) {
        if (pooledBytes != bytes) {
            pool.clear();
            packed.reset();
            pooledBytes = bytes;
        }
        for (const std::shared_ptr<Memory>& each : pool) {
            if (each.use_count() == 1) {
                std::atomic_thread_fence(std::memory_order_acquire); // after the last read of the device
                return each;
            }
        }
        if (pool.size() >= static_cast<std::size_t>(Pictures)) {
            return nullptr;
        }
        std::shared_ptr<Memory> made = allocate(bytes, false, error);
        if (made) {
            pool.push_back(made);
        }
        return made;
    }

    static Parameters parametersOf(const GpuVideoFrame& frame, const GpuColorPipeline& colors, const OutputFormat& format, const SignalMapping& mapping) {
        Parameters p{};
        p.toWorking = frame.workingSpace() ? VulkanColorLut::StageParameters() : colors.stage(0);
        p.toOutput = colors.stage(1);
        for (std::size_t row = 0; row < 3; ++row) {
            std::copy_n(mapping.primaries.data() + row * 3, 3, p.mapping[row]);
        }
        p.mapping[0][3] = static_cast<float>(mapping.from.transfer);
        p.mapping[1][3] = static_cast<float>(mapping.to.transfer);
        p.mapping[2][3] = mapping.converts ? 1.0F : 0.0F;
        const QSizeF fitted = QSizeF(frame.shownSize()).scaled(QSizeF(format.size), Qt::KeepAspectRatio);
        // On whole pixels: a picture of the size of the format stays untouched.
        const int width = std::max(1, qRound(fitted.width()));
        const int height = std::max(1, qRound(fitted.height()));
        p.place[0] = static_cast<float>((format.size.width() - width) / 2);
        p.place[1] = static_cast<float>((format.size.height() - height) / 2);
        p.place[2] = static_cast<float>(width);
        p.place[3] = static_cast<float>(height);
        p.size[0] = format.size.width();
        p.size[1] = format.size.height();
        p.size[2] = static_cast<std::int32_t>(format.rowBytes() / 4);
        p.size[3] = static_cast<std::int32_t>(format.packing);
        p.signal[0] = mapping.sourcePeakNits / VideoSignal::WhiteNits;
        p.signal[1] = mapping.targetPeakNits / VideoSignal::WhiteNits;
        p.signal[2] = mapping.to.weights().red;
        p.signal[3] = mapping.to.weights().blue;
        return p;
    }

    bool run(const GpuVideoFrame& frame, const GpuColorPipeline& colors, const Memory& target, const Parameters& parameters, QString* error) {
        const VkDescriptorImageInfo images[] = {{sampler, frame.imageView(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                                {colors.sampler(), colors.imageView(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
        if (!packed && !(packed = allocate(pooledBytes, true, error))) {
            return false;
        }
        const VkDescriptorBufferInfo buffer{packed->buffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet writes[3]{};
        for (std::uint32_t binding = 0; binding < 3; ++binding) {
            writes[binding].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[binding].dstSet = set;
            writes[binding].dstBinding = binding;
            writes[binding].descriptorCount = 1;
            writes[binding].descriptorType = binding < 2 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[binding].pImageInfo = binding < 2 ? &images[binding] : nullptr;
            writes[binding].pBufferInfo = binding < 2 ? nullptr : &buffer;
        }
        vkUpdateDescriptorSets(device, 3, writes, 0, nullptr);
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (!check(vkBeginCommandBuffer(command, &begin), "vkBeginCommandBuffer", error)) {
            return false;
        }
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(command, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(parameters), &parameters);
        const std::uint32_t pixels = parameters.size[3] == static_cast<int>(OutputPacking::Yuv422) ? 6 : parameters.size[3] == static_cast<int>(OutputPacking::Rgb444) ? 1 : 2;
        const auto groups = [](std::uint32_t count, std::uint32_t each) { return (count + each - 1) / each; };
        vkCmdDispatch(command, groups(static_cast<std::uint32_t>(parameters.size[0]), pixels * Group), groups(static_cast<std::uint32_t>(parameters.size[1]), Group), 1);
        const VkMemoryBarrier toCopy{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT};
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &toCopy, 0, nullptr, 0, nullptr);
        const VkBufferCopy whole{0, 0, pooledBytes};
        vkCmdCopyBuffer(command, packed->buffer, target.buffer, 1, &whole);
        const VkMemoryBarrier toHost{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &toHost, 0, nullptr, 0, nullptr);
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &command;
        return check(vkEndCommandBuffer(command), "vkEndCommandBuffer", error) && check(vkResetFences(device, 1, &fence), "vkResetFences", error) &&
               check(context->submit(VulkanContext::Queue::Graphics, submit, fence), "vkQueueSubmit (output)", error) &&
               check(context->wait(fence), "vkWaitForFences", error);
    }

    std::shared_ptr<VulkanContext> context;
    VkDevice device;
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkDescriptorPool descriptors = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    VkCommandPool commands = VK_NULL_HANDLE;
    VkCommandBuffer command = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE; // the last one made
    std::vector<std::shared_ptr<Memory>> pool;
    std::size_t pooledBytes = 0;
    std::shared_ptr<Memory> packed; // on the device
};

VulkanOutputPacker::VulkanOutputPacker(std::shared_ptr<VulkanContext> context) : impl_(std::make_unique<Impl>(std::move(context))) {}
VulkanOutputPacker::~VulkanOutputPacker() = default;

std::shared_ptr<const OutputPicture> VulkanOutputPacker::pack(const std::shared_ptr<const GpuVideoFrame>& frame,
                                                              const std::shared_ptr<const GpuColorPipeline>& colors, const OutputFormat& format,
                                                              const OutputTimecode& timecode, QString* error) {
    error->clear();
    const std::shared_ptr<Memory> memory = impl_->freeMemory(format.bytes(), error);
    if (!memory) {
        return nullptr;
    }
    auto picture = std::make_shared<OutputPicture>();
    picture->format = format;
    picture->timecode = timecode;
    if (colors) {
        // HDR goes out in the primaries SDI and HDMI have a name for.
        picture->signal = colors->output().isHdr() ? VideoSignal{colors->output().transfer, SignalPrimaries::Rec2020} : VideoSignal();
        picture->peakNits = colors->outputPeakNits();
    }
    if (!frame || !colors || frame->size().isEmpty()) {
        fillBlack(format, memory->mapped);
    } else {
        const SignalMapping mapping = SignalMapping::between(colors->output(), colors->outputPeakNits(), picture->signal);
        if (!impl_->create(error) || !impl_->run(*frame, *colors, *memory, Impl::parametersOf(*frame, *colors, format, mapping), error)) {
            return nullptr;
        }
    }
    picture->bytes = std::shared_ptr<const std::byte>(memory, memory->mapped);
    return picture;
}
