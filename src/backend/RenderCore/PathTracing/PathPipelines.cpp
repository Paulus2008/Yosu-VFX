#include "PathPipelines.h"

#include <algorithm>
#include <map>

namespace {
constexpr auto Storage = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
constexpr auto Uniform = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
constexpr auto Picture = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
constexpr auto Sampler = VK_DESCRIPTOR_TYPE_SAMPLER;
constexpr auto Written = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
constexpr auto World = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
} // namespace

struct PathPipelines::Shape {
    const char* shader;
    std::vector<VkDescriptorType> bindings;
    std::uint32_t push;
};

const PathPipelines::Shape& PathPipelines::shapeOf(Program program) {
    static const std::vector<VkDescriptorType> trace{Uniform, Storage, Storage, Storage, Storage, Uniform, Storage, Storage, Storage, Storage, Storage, Storage, Picture, Sampler, Sampler, Storage};
    static const std::vector<VkDescriptorType> filter{Storage, Storage, Storage, Storage, Written};
    static const std::array<Shape, Programs> shapes{{
        {"path_trace.comp", trace, 28},
        {"path_trace.comp.matter", trace, 28},
        {"path_sky.comp", {Picture, Storage}, 8},
        {"path_relief.comp", {Picture, Storage, Storage}, 24},
        {"volume_most.comp", {Picture, Picture, Picture, Picture, Written}, 32},
        {"path_filter.comp.start", filter, 24},
        {"path_filter.comp", filter, 24},
        {"path_filter.comp.show", filter, 24},
        {"path_filter.comp.show_float", filter, 24},
    }};
    return shapes[static_cast<std::size_t>(program)];
}

PathPipelines::Resource PathPipelines::Resource::storage(VkBuffer buffer, VkDeviceSize offset, VkDeviceSize range) {
    Resource made;
    made.buffer = {buffer, offset, range};
    return made;
}
PathPipelines::Resource PathPipelines::Resource::uniform(VkBuffer buffer, VkDeviceSize offset, VkDeviceSize range) {
    Resource made = storage(buffer, offset, range);
    made.type = Uniform;
    return made;
}
PathPipelines::Resource PathPipelines::Resource::sampled(VkImageView view, VkSampler sampler, VkImageLayout layout) {
    Resource made;
    made.type = Picture;
    made.image = {sampler, view, layout};
    return made;
}
PathPipelines::Resource PathPipelines::Resource::sampler(VkSampler sampler) {
    Resource made;
    made.type = Sampler;
    made.image = {sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
    return made;
}
PathPipelines::Resource PathPipelines::Resource::written(VkImageView view) {
    Resource made;
    made.type = Written;
    made.image = {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
    return made;
}
PathPipelines::Resource PathPipelines::Resource::world(VkAccelerationStructureKHR structure) {
    Resource made;
    made.type = World;
    made.structure = structure;
    return made;
}

PathPipelines::~PathPipelines() {
    drop();
    const VkDevice device = gpu_.device();
    for (VkPipeline pipeline : pipelines_) {
        if (pipeline) vkDestroyPipeline(device, pipeline, nullptr);
    }
    for (VkPipelineLayout layout : layouts_) {
        if (layout) vkDestroyPipelineLayout(device, layout, nullptr);
    }
    for (VkDescriptorSetLayout set : sets_) {
        if (set) vkDestroyDescriptorSetLayout(device, set, nullptr);
    }
    for (VkDescriptorSetLayout set : {bufferSet_, pictureSet_, matterSet_}) {
        if (set) vkDestroyDescriptorSetLayout(device, set, nullptr);
    }
}

bool PathPipelines::layout(const std::vector<VkDescriptorSetLayoutBinding>& bindings, bool open, VkDescriptorSetLayout* out, QString* error) {
    // `open`: the last of them.
    std::vector<VkDescriptorBindingFlagsEXT> each(bindings.size(), 0);
    each.back() = VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT_EXT | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT_EXT;
    VkDescriptorSetLayoutBindingFlagsCreateInfoEXT flags{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO_EXT};
    flags.bindingCount = static_cast<std::uint32_t>(each.size());
    flags.pBindingFlags = each.data();
    VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    info.pNext = open ? &flags : nullptr;
    info.bindingCount = static_cast<std::uint32_t>(bindings.size());
    info.pBindings = bindings.data();
    return SceneGpu::check(vkCreateDescriptorSetLayout(gpu_.device(), &info, nullptr, out), "vkCreateDescriptorSetLayout", error);
}

bool PathPipelines::initialize(QString* error) {
    const VulkanContext& context = gpu_.context();
    if (!context.hasOpenLists()) {
        *error = QStringLiteral("The GPU or its driver is too old for path tracing (descriptor indexing).");
        return false;
    }
    // Next to what set 0 takes; more than any scene needs.
    const VkPhysicalDeviceLimits& limits = context.limits();
    mostBuffers_ = std::min(std::min(limits.maxPerStageDescriptorStorageBuffers, limits.maxDescriptorSetStorageBuffers) - std::min(limits.maxPerStageDescriptorStorageBuffers, 14U),
                            16384U);
    mostPictures_ = std::min(std::min(limits.maxPerStageDescriptorSampledImages, limits.maxDescriptorSetSampledImages) - 1U - MostFields, 4096U);
    if (mostBuffers_ < 2 || !layout({{0, Storage, mostBuffers_, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}}, true, &bufferSet_, error) ||
        !layout({{0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, mostPictures_, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}}, true, &pictureSet_, error) ||
        !layout({{0, Storage, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}, {1, Storage, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}, {2, Sampler, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                 {3, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, MostFields, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}}, true, &matterSet_, error)) {
        return false;
    }
    for (std::size_t i = 0; i < Programs; ++i) {
        const auto program = static_cast<Program>(i);
        const Shape& shape = shapeOf(program);
        std::vector<VkDescriptorSetLayoutBinding> bindings;
        for (const VkDescriptorType type : shape.bindings) {
            bindings.push_back({static_cast<std::uint32_t>(bindings.size()), type, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
        }
        if (traces(program) && byGpu_) {
            bindings.back().descriptorType = World;
        }
        if (!layout(bindings, false, &sets_[i], error)) {
            return false;
        }
        const VkDescriptorSetLayout sets[] = {sets_[i], bufferSet_, pictureSet_, matterSet_};
        const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, shape.push};
        VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        info.setLayoutCount = traces(program) ? 4 : 1;
        info.pSetLayouts = sets;
        info.pushConstantRangeCount = 1;
        info.pPushConstantRanges = &push;
        if (!SceneGpu::check(vkCreatePipelineLayout(gpu_.device(), &info, nullptr, &layouts_[i]), "vkCreatePipelineLayout", error)) {
            return false;
        }
    }
    return true;
}

bool PathPipelines::pool(const std::vector<VkDescriptorPoolSize>& sizes, VkDescriptorPool* out, QString* error) {
    VkDescriptorPoolCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    info.maxSets = 1;
    info.poolSizeCount = static_cast<std::uint32_t>(sizes.size());
    info.pPoolSizes = sizes.data();
    if (!SceneGpu::check(vkCreateDescriptorPool(gpu_.device(), &info, nullptr, out), "vkCreateDescriptorPool", error)) {
        return false;
    }
    pools_.push_back(*out);
    return true;
}

void PathPipelines::drop() {
    for (VkDescriptorPool each : pools_) {
        vkDestroyDescriptorPool(gpu_.device(), each, nullptr);
    }
    pools_.clear();
}

bool PathPipelines::bind(Program program, const std::vector<Resource>& resources, VkDescriptorSet* out, QString* error) {
    std::map<VkDescriptorType, std::uint32_t> counts;
    for (const Resource& resource : resources) {
        ++counts[resource.type];
    }
    std::vector<VkDescriptorPoolSize> sizes;
    for (const auto& [type, count] : counts) {
        sizes.push_back({type, count});
    }
    VkDescriptorPool from = VK_NULL_HANDLE;
    if (!pool(sizes, &from, error)) {
        return false;
    }
    VkDescriptorSetAllocateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    info.descriptorPool = from;
    info.descriptorSetCount = 1;
    info.pSetLayouts = &sets_[static_cast<std::size_t>(program)];
    if (!SceneGpu::check(vkAllocateDescriptorSets(gpu_.device(), &info, out), "vkAllocateDescriptorSets", error)) {
        return false;
    }
    std::vector<VkWriteDescriptorSet> writes(resources.size());
    std::vector<VkWriteDescriptorSetAccelerationStructureKHR> structures(resources.size());
    for (std::size_t i = 0; i < resources.size(); ++i) {
        VkWriteDescriptorSet& write = writes[i];
        write = VkWriteDescriptorSet{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = *out;
        write.dstBinding = static_cast<std::uint32_t>(i);
        write.descriptorCount = 1;
        write.descriptorType = resources[i].type;
        write.pBufferInfo = &resources[i].buffer;
        write.pImageInfo = &resources[i].image;
        if (resources[i].type == World) {
            structures[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR, nullptr, 1, &resources[i].structure};
            write.pNext = &structures[i];
        }
    }
    vkUpdateDescriptorSets(gpu_.device(), static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);
    return true;
}

bool PathPipelines::lists(const std::vector<VkBuffer>& buffers, const std::vector<VkImageView>& pictures, Lists* out, QString* error) {
    const auto allocate = [&](VkDescriptorType type, std::size_t entries, VkDescriptorSetLayout layout, VkDescriptorSet* set) {
        const auto count = static_cast<std::uint32_t>(entries);
        VkDescriptorPool from = VK_NULL_HANDLE;
        if (!pool({{type, count}}, &from, error)) {
            return false;
        }
        VkDescriptorSetVariableDescriptorCountAllocateInfoEXT open{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO_EXT};
        open.descriptorSetCount = 1;
        open.pDescriptorCounts = &count;
        VkDescriptorSetAllocateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        info.pNext = &open;
        info.descriptorPool = from;
        info.descriptorSetCount = 1;
        info.pSetLayouts = &layout;
        return SceneGpu::check(vkAllocateDescriptorSets(gpu_.device(), &info, set), "vkAllocateDescriptorSets", error);
    };
    if (buffers.empty() || pictures.empty() || !allocate(Storage, buffers.size(), bufferSet_, &out->buffers) ||
        !allocate(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, pictures.size(), pictureSet_, &out->pictures)) {
        return false;
    }
    std::vector<VkDescriptorBufferInfo> storage;
    for (VkBuffer buffer : buffers) {
        storage.push_back({buffer, 0, VK_WHOLE_SIZE});
    }
    std::vector<VkDescriptorImageInfo> images;
    for (VkImageView view : pictures) {
        images.push_back({VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
    }
    std::array<VkWriteDescriptorSet, 2> writes{};
    for (VkWriteDescriptorSet& write : writes) {
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    }
    writes[0].dstSet = out->buffers;
    writes[0].descriptorCount = static_cast<std::uint32_t>(storage.size());
    writes[0].descriptorType = Storage;
    writes[0].pBufferInfo = storage.data();
    writes[1].dstSet = out->pictures;
    writes[1].descriptorCount = static_cast<std::uint32_t>(images.size());
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    writes[1].pImageInfo = images.data();
    vkUpdateDescriptorSets(gpu_.device(), 2, writes.data(), 0, nullptr);
    return true;
}

bool PathPipelines::matter(const Resource& volumes, const Resource& crowds, VkSampler sampler, const std::vector<VkImageView>& fields, VkDescriptorSet* out, QString* error) {
    const auto count = std::max<std::uint32_t>(static_cast<std::uint32_t>(fields.size()), 1);
    VkDescriptorPool from = VK_NULL_HANDLE;
    if (!pool({{Storage, 2}, {Sampler, 1}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, count}}, &from, error)) {
        return false;
    }
    VkDescriptorSetVariableDescriptorCountAllocateInfoEXT open{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO_EXT};
    open.descriptorSetCount = 1;
    open.pDescriptorCounts = &count;
    VkDescriptorSetAllocateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    info.pNext = &open;
    info.descriptorPool = from;
    info.descriptorSetCount = 1;
    info.pSetLayouts = &matterSet_;
    if (!SceneGpu::check(vkAllocateDescriptorSets(gpu_.device(), &info, out), "vkAllocateDescriptorSets", error)) {
        return false;
    }
    const VkDescriptorImageInfo with{sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
    std::vector<VkDescriptorImageInfo> images;
    for (VkImageView view : fields) {
        images.push_back({VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL});
    }
    std::array<VkWriteDescriptorSet, 4> writes{};
    for (std::uint32_t b = 0; b < writes.size(); ++b) {
        writes[b].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[b].dstSet = *out;
        writes[b].dstBinding = b;
        writes[b].descriptorCount = b == 3 ? static_cast<std::uint32_t>(images.size()) : 1;
        writes[b].descriptorType = b < 2 ? Storage : b == 2 ? Sampler : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        writes[b].pBufferInfo = b == 0 ? &volumes.buffer : &crowds.buffer;
        writes[b].pImageInfo = b == 2 ? &with : images.data();
    }
    vkUpdateDescriptorSets(gpu_.device(), images.empty() ? 3 : 4, writes.data(), 0, nullptr);
    return true;
}

VkPipeline PathPipelines::pipeline(Program program, QString* error) {
    const auto i = static_cast<std::size_t>(program);
    if (pipelines_[i]) {
        return pipelines_[i];
    }
    const QString name = QLatin1String(shapeOf(program).shader) + (traces(program) && byGpu_ ? QStringLiteral(".query") : QString()) + QStringLiteral(".spv");
    const QByteArray code = gpu_.context().loadShader(name, error);
    const VkShaderModule module = code.isEmpty() ? VK_NULL_HANDLE : gpu_.context().createShaderModule(code, error);
    if (!module) {
        return VK_NULL_HANDLE;
    }
    VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    info.stage.module = module;
    info.stage.pName = "main";
    info.layout = layouts_[i];
    SceneGpu::check(vkCreateComputePipelines(gpu_.device(), VK_NULL_HANDLE, 1, &info, nullptr, &pipelines_[i]), "vkCreateComputePipelines", error);
    vkDestroyShaderModule(gpu_.device(), module, nullptr);
    return pipelines_[i];
}

bool PathPipelines::run(VkCommandBuffer command, Program program, const std::vector<VkDescriptorSet>& sets, const void* push, std::uint32_t pushBytes,
                        std::uint32_t x, std::uint32_t y, QString* error, std::uint32_t z) {
    const VkPipeline with = pipeline(program, error);
    if (!with) {
        return false;
    }
    const VkPipelineLayout layout = layouts_[static_cast<std::size_t>(program)];
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, with);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, static_cast<std::uint32_t>(sets.size()), sets.data(), 0, nullptr);
    vkCmdPushConstants(command, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, pushBytes, push);
    vkCmdDispatch(command, x, y, z);
    return true;
}
