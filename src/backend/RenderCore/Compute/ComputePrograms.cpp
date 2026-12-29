#include "ComputePrograms.h"

ComputePrograms::ComputePrograms(SceneGpu& gpu, std::vector<Layout> layouts, std::vector<Shader> shaders)
    : gpu_(gpu), layouts_(std::move(layouts)), shaders_(std::move(shaders)), made_(layouts_.size()), pipelines_(shaders_.size(), VK_NULL_HANDLE) {}

ComputePrograms::~ComputePrograms() {
    for (VkPipeline pipeline : pipelines_) {
        if (pipeline) vkDestroyPipeline(gpu_.device(), pipeline, nullptr);
    }
    for (const Made& made : made_) {
        if (made.layout) vkDestroyPipelineLayout(gpu_.device(), made.layout, nullptr);
        if (made.set) vkDestroyDescriptorSetLayout(gpu_.device(), made.set, nullptr);
    }
}

bool ComputePrograms::prepareLayout(std::size_t index, QString* error) {
    const Layout& wanted = layouts_[index];
    Made& made = made_[index];
    if (made.layout) {
        return true;
    }
    std::vector<VkDescriptorSetLayoutBinding> bindings;
    for (std::uint32_t b = 0; b < wanted.bindings.size(); ++b) {
        bindings.push_back({b, wanted.bindings[b], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
    }
    VkDescriptorSetLayoutCreateInfo set{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set.bindingCount = static_cast<std::uint32_t>(bindings.size());
    set.pBindings = bindings.data();
    if (!made.set && !SceneGpu::check(vkCreateDescriptorSetLayout(gpu_.device(), &set, nullptr, &made.set), "vkCreateDescriptorSetLayout", error)) {
        return false;
    }
    const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, wanted.push};
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &made.set;
    layout.pushConstantRangeCount = wanted.push > 0 ? 1 : 0;
    layout.pPushConstantRanges = &push;
    return SceneGpu::check(vkCreatePipelineLayout(gpu_.device(), &layout, nullptr, &made.layout), "vkCreatePipelineLayout", error);
}

bool ComputePrograms::prepare(std::size_t shader, QString* error) {
    VkPipeline& made = pipelines_[shader];
    if (made) {
        return true;
    }
    if (!prepareLayout(shaders_[shader].layout, error)) {
        return false;
    }
    const QByteArray code = gpu_.context().loadShader(QLatin1String(shaders_[shader].name) + QStringLiteral(".spv"), error);
    const VkShaderModule module = code.isEmpty() ? VK_NULL_HANDLE : gpu_.context().createShaderModule(code, error);
    if (!module) {
        return false;
    }
    VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    info.stage.module = module;
    info.stage.pName = "main";
    info.layout = made_[shaders_[shader].layout].layout;
    const bool ok = SceneGpu::check(vkCreateComputePipelines(gpu_.device(), VK_NULL_HANDLE, 1, &info, nullptr, &made), "vkCreateComputePipelines", error);
    vkDestroyShaderModule(gpu_.device(), module, nullptr);
    return ok;
}

bool ComputePrograms::bind(const ComputeRecording& to, std::size_t layout, const std::vector<ComputeBinding>& bindings, VkDescriptorSet* out, QString* error) {
    if (!prepareLayout(layout, error) || !to.descriptors->allocate(made_[layout].set, out, error)) {
        return false;
    }
    std::vector<VkWriteDescriptorSet> writes(bindings.size());
    for (std::size_t i = 0; i < bindings.size(); ++i) {
        writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[i].dstSet = *out;
        writes[i].dstBinding = static_cast<std::uint32_t>(i);
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = bindings[i].type;
        writes[i].pBufferInfo = &bindings[i].buffer;
        writes[i].pImageInfo = &bindings[i].image;
    }
    vkUpdateDescriptorSets(gpu_.device(), static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);
    return true;
}

void ComputePrograms::set(VkCommandBuffer command, std::size_t shader, VkDescriptorSet set, const void* push) {
    const std::size_t layout = shaders_[shader].layout;
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines_[shader]);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, made_[layout].layout, 0, 1, &set, 0, nullptr);
    if (layouts_[layout].push > 0) {
        vkCmdPushConstants(command, made_[layout].layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, layouts_[layout].push, push);
    }
}
void ComputePrograms::dispatch(VkCommandBuffer command, std::size_t shader, VkDescriptorSet bound, const void* push, std::uint32_t x, std::uint32_t y, std::uint32_t z) {
    set(command, shader, bound, push);
    vkCmdDispatch(command, x, y, z);
}
void ComputePrograms::dispatchIndirect(VkCommandBuffer command, std::size_t shader, VkDescriptorSet bound, const void* push, VkBuffer arguments, VkDeviceSize offset) {
    set(command, shader, bound, push);
    vkCmdDispatchIndirect(command, arguments, offset);
}

void ComputePrograms::barrier(VkCommandBuffer command) {
    VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    memory.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    memory.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT |
                           VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
    constexpr VkPipelineStageFlags Stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT |
                                            VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT;
    // The last picture may still read what is written now in its fragment shaders.
    vkCmdPipelineBarrier(command, Stages, Stages, 0, 1, &memory, 0, nullptr, 0, nullptr);
}
