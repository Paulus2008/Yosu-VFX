#include "VulkanScopeMeter.h"

#include "backend/RenderCore/Upload/VulkanFrameUploader.h"

#include <QLoggingCategory>

#include <algorithm>
#include <cstring>
#include <limits>
#include <vector>

Q_LOGGING_CATEGORY(lcScopes, "fx.video.scopes")

namespace {

// Push constants of scopes.comp.
struct Parameters {
    VulkanColorLut::StageParameters toWorking;
    VulkanColorLut::StageParameters toOutput;
    float x[4];
    float y[4];
    float z[4];
    std::int32_t size[4];
    std::int32_t scale;
    float blue;
};
static_assert(sizeof(Parameters) == 104, "push constant layout of scopes.comp");

struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
};

constexpr std::uint32_t Group = 8;
const VkDeviceSize Capacity = VideoScopes::Layout::size(VideoScopes::MaximumColumns) * sizeof(std::uint32_t);

} // namespace

class VulkanScopeMeter::Impl final {
public:
    explicit Impl(std::shared_ptr<VulkanContext> shared) : context(std::move(shared)), device(context->device()) {}

    ~Impl() {
        if (busy) {
            context->wait(fence);
        }
        vkDestroyQueryPool(device, clock, nullptr);
        vkDestroyFence(device, fence, nullptr);
        vkDestroyCommandPool(device, commands, nullptr);
        vkDestroyPipeline(device, pipeline, nullptr);
        vkDestroyPipelineLayout(device, layout, nullptr);
        vkDestroyDescriptorPool(device, descriptors, nullptr);
        vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
        vkDestroySampler(device, sampler, nullptr);
        for (const Buffer& each : {counts, readback}) {
            vkDestroyBuffer(device, each.buffer, nullptr);
            vkFreeMemory(device, each.memory, nullptr);
        }
    }

    bool fail(const QString& text) {
        failed = true;
        error = text;
        qCWarning(lcScopes) << "Video scopes:" << text;
        return false;
    }

    bool check(VkResult result, const char* what) { return result == VK_SUCCESS || fail(VulkanContext::vkFailure(what, result)); }

    bool createBuffer(Buffer* target, VkBufferUsageFlags usage, VkMemoryPropertyFlags required, VkMemoryPropertyFlags preferred) {
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = Capacity;
        info.usage = usage;
        if (!check(vkCreateBuffer(device, &info, nullptr, &target->buffer), "vkCreateBuffer")) {
            return false;
        }
        VkMemoryRequirements needs{};
        vkGetBufferMemoryRequirements(device, target->buffer, &needs);
        VkMemoryAllocateInfo memory{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        memory.allocationSize = needs.size;
        memory.memoryTypeIndex = context->findMemoryType(needs.memoryTypeBits, required, preferred);
        return memory.memoryTypeIndex == std::numeric_limits<std::uint32_t>::max() ? fail(QStringLiteral("no memory type"))
                                                    : check(vkAllocateMemory(device, &memory, nullptr, &target->memory), "vkAllocateMemory") &&
                                                          check(vkBindBufferMemory(device, target->buffer, target->memory, 0), "vkBindBufferMemory");
    }

    // Everything a measurement uses, once.
    bool create() {
        if (created || failed) {
            return !failed;
        }
        const QByteArray code = context->loadShader(QStringLiteral("scopes.comp.spv"), &error);
        const VkShaderModule module = code.isEmpty() ? VK_NULL_HANDLE : context->createShaderModule(code, &error);
        if (module == VK_NULL_HANDLE) {
            return fail(error);
        }
        const VkDescriptorSetLayoutBinding bindings[] = {
            {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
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
        VkComputePipelineCreateInfo pipelineInfo{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        pipelineInfo.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, module, "main", nullptr};
        bool ok = check(vkCreateDescriptorSetLayout(device, &setInfo, nullptr, &setLayout), "vkCreateDescriptorSetLayout") &&
                  check(vkCreatePipelineLayout(device, &layoutInfo, nullptr, &layout), "vkCreatePipelineLayout");
        pipelineInfo.layout = layout;
        ok = ok && check(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &pipeline), "vkCreateComputePipelines");
        vkDestroyShaderModule(device, module, nullptr);

        const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
        VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        poolInfo.maxSets = 1;
        poolInfo.poolSizeCount = 2;
        poolInfo.pPoolSizes = sizes;
        ok = ok && check(vkCreateDescriptorPool(device, &poolInfo, nullptr, &descriptors), "vkCreateDescriptorPool");
        VkDescriptorSetAllocateInfo setAllocation{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        setAllocation.descriptorPool = descriptors;
        setAllocation.descriptorSetCount = 1;
        setAllocation.pSetLayouts = &setLayout;
        ok = ok && check(vkAllocateDescriptorSets(device, &setAllocation, &set), "vkAllocateDescriptorSets");

        VkSamplerCreateInfo samplerInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        samplerInfo.addressModeU = samplerInfo.addressModeV = samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        ok = ok && check(vkCreateSampler(device, &samplerInfo, nullptr, &sampler), "vkCreateSampler");
        VkCommandPoolCreateInfo commandInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        commandInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        commandInfo.queueFamilyIndex = context->queueFamily();
        ok = ok && check(vkCreateCommandPool(device, &commandInfo, nullptr, &commands), "vkCreateCommandPool");
        VkCommandBufferAllocateInfo commandAllocation{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        commandAllocation.commandPool = commands;
        commandAllocation.commandBufferCount = 1;
        ok = ok && check(vkAllocateCommandBuffers(device, &commandAllocation, &command), "vkAllocateCommandBuffers");
        const VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        ok = ok && check(vkCreateFence(device, &fenceInfo, nullptr, &fence), "vkCreateFence") &&
             createBuffer(&counts, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0) &&
             createBuffer(&readback, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        void* pointer = nullptr;
        ok = ok && check(vkMapMemory(device, readback.memory, 0, VK_WHOLE_SIZE, 0, &pointer), "vkMapMemory");
        mapped = static_cast<const std::uint32_t*>(pointer);
        createClock();
        created = ok;
        return ok;
    }

    // Optional: without timestamps nothing is timed.
    void createClock() {
        std::uint32_t families = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(context->physicalDevice(), &families, nullptr);
        std::vector<VkQueueFamilyProperties> properties(families);
        vkGetPhysicalDeviceQueueFamilyProperties(context->physicalDevice(), &families, properties.data());
        VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        info.queryType = VK_QUERY_TYPE_TIMESTAMP;
        info.queryCount = 2;
        if (properties[context->queueFamily()].timestampValidBits == 0 || vkCreateQueryPool(device, &info, nullptr, &clock) != VK_SUCCESS) {
            clock = VK_NULL_HANDLE;
        }
    }

    void bind(const GpuVideoFrame& frame, const GpuColorPipeline& colors) {
        const VkDescriptorImageInfo images[] = {{sampler, frame.imageView(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                                {colors.sampler(), colors.imageView(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
        const VkDescriptorBufferInfo buffer{counts.buffer, 0, VK_WHOLE_SIZE};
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
    }

    static Parameters parametersOf(const GpuVideoFrame& frame, const GpuColorPipeline& colors, const ScopeRequest& request, int columns) {
        const ScopeSetup& setup = request.setup;
        const VideoSignal::Matrix m = VideoSignal::toXyz(setup.signal.primaries);
        const VideoSignal::Weights weights = setup.signal.weights();
        Parameters p{};
        p.toWorking = frame.workingSpace() ? VulkanColorLut::StageParameters() : colors.stage(0);
        p.toOutput = request.working ? VulkanColorLut::StageParameters() : colors.stage(1);
        const float rows[3][4] = {{m[0], m[1], m[2], setup.lowest()}, {m[3], m[4], m[5], setup.highest()}, {m[6], m[7], m[8], weights.red}};
        std::memcpy(p.x, rows, sizeof(rows));
        p.size[0] = frame.size().width();
        p.size[1] = frame.size().height();
        p.size[2] = columns;
        p.size[3] = static_cast<std::int32_t>(setup.signal.transfer);
        p.scale = static_cast<std::int32_t>(setup.scale);
        p.blue = weights.blue;
        return p;
    }

    bool start() {
        const int width = shownFrame->size().width();
        columns = std::min(width, VideoScopes::MaximumColumns);
        const VkDeviceSize bytes = VideoScopes::Layout::size(columns) * sizeof(std::uint32_t);
        bind(*shownFrame, *shownColors);
        const Parameters parameters = parametersOf(*shownFrame, *shownColors, asked, columns);

        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (!check(vkBeginCommandBuffer(command, &begin), "vkBeginCommandBuffer")) {
            return false;
        }
        const auto barrier = [this](VkPipelineStageFlags from, VkAccessFlags written, VkPipelineStageFlags to, VkAccessFlags read) {
            VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, written, read};
            vkCmdPipelineBarrier(command, from, to, 0, 1, &memory, 0, nullptr, 0, nullptr);
        };
        if (clock) {
            vkCmdResetQueryPool(command, clock, 0, 2);
            vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, clock, 0);
        }
        vkCmdFillBuffer(command, counts.buffer, 0, bytes, 0);
        barrier(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(command, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(parameters), &parameters);
        vkCmdDispatch(command, (static_cast<std::uint32_t>(parameters.size[0]) + Group - 1) / Group,
                      (static_cast<std::uint32_t>(parameters.size[1]) + Group - 1) / Group, 1);
        barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        const VkBufferCopy copy{0, 0, bytes};
        vkCmdCopyBuffer(command, counts.buffer, readback.buffer, 1, &copy);
        barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
        if (clock) {
            vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, clock, 1);
        }
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &command;
        busy = check(vkEndCommandBuffer(command), "vkEndCommandBuffer") && check(vkResetFences(device, 1, &fence), "vkResetFences") &&
               check(context->submit(VulkanContext::Queue::Graphics, submit, fence), "vkQueueSubmit");
        return busy;
    }

    std::optional<VideoScopes> finished() {
        if (!busy) {
            return std::nullopt;
        }
        const VkResult state = context->status(fence);
        if (state == VK_NOT_READY) {
            return std::nullopt;
        }
        busy = false;
        if (!check(state, "vkGetFenceStatus")) {
            return std::nullopt;
        }
        std::uint64_t times[2] = {};
        if (clock && vkGetQueryPoolResults(device, clock, 0, 2, sizeof(times), times, sizeof(times[0]), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            milliseconds = static_cast<double>(times[1] - times[0]) * static_cast<double>(context->limits().timestampPeriod) * 1e-6;
        }
        std::vector<std::uint32_t> data(mapped, mapped + VideoScopes::Layout::size(columns));
        data[VideoScopes::Layout::Pixels] =
            static_cast<std::uint32_t>(shownFrame->size().width()) * static_cast<std::uint32_t>(shownFrame->size().height());
        // The frame is free again; which one it was stays known.
        lastFrame = shownFrame;
        lastColors = shownColors;
        shownFrame.reset();
        shownColors.reset();
        return VideoScopes::of(asked.setup, columns, std::move(data));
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
    VkFence fence = VK_NULL_HANDLE;
    VkQueryPool clock = VK_NULL_HANDLE;
    Buffer counts;
    Buffer readback;
    const std::uint32_t* mapped = nullptr;
    bool created = false;
    bool failed = false;
    bool busy = false;
    int columns = 0;
    double milliseconds = 0.0;
    QString error;

    ScopeRequest asked;
    std::shared_ptr<const GpuVideoFrame> shownFrame; // being measured
    std::shared_ptr<const GpuColorPipeline> shownColors;
    std::weak_ptr<const GpuVideoFrame> lastFrame;
    std::weak_ptr<const GpuColorPipeline> lastColors;
};

VulkanScopeMeter::VulkanScopeMeter(std::shared_ptr<VulkanContext> context) : impl_(std::make_unique<Impl>(std::move(context))) {}
VulkanScopeMeter::~VulkanScopeMeter() = default;

std::optional<VideoScopes> VulkanScopeMeter::poll(const std::shared_ptr<const GpuVideoFrame>& frame,
                                                  const std::shared_ptr<const GpuColorPipeline>& colors, const ScopeRequest& request) {
    std::optional<VideoScopes> result = impl_->finished();
    if (impl_->busy || !frame || !colors || frame->size().isEmpty()) {
        return result;
    }
    if (impl_->lastFrame.lock() == frame && impl_->lastColors.lock() == colors && impl_->asked == request) {
        return result;
    }
    if (impl_->create()) {
        impl_->asked = request;
        impl_->shownFrame = frame;
        impl_->shownColors = colors;
        impl_->start();
    }
    return result;
}

double VulkanScopeMeter::milliseconds() const noexcept { return impl_->milliseconds; }
const QString& VulkanScopeMeter::error() const noexcept { return impl_->error; }
