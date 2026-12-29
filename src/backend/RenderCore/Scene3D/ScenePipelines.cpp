#include "ScenePipelines.h"

#include <QObject>

#include <algorithm>

namespace {

constexpr VkColorComponentFlags AllChannels =
    VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

// Everything the renderer or a reader of its pictures does with an image. The
// passes of a frame follow each other strictly, so do the submissions on its
// queue; one pair of dependencies covers them all.
constexpr VkPipelineStageFlags PassStages =
    VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
    VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
constexpr VkPipelineStageFlags ImageStages =
    PassStages | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
constexpr VkAccessFlags PassWrites =
    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
constexpr VkAccessFlags ImageWrites = PassWrites | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
constexpr VkAccessFlags AttachmentUse =
    VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
    VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
constexpr VkAccessFlags ImageReads = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;

bool isScreenProgram(SceneProgram program) {
    return program == SceneProgram::Resolve || (program >= SceneProgram::Colour && program <= SceneProgram::Smear);
}

bool isSimulation(SceneProgram program) { return program >= SceneProgram::SphereShadow; }
bool isVolume(SceneProgram program) { return program >= SceneProgram::VolumeData; }
constexpr std::uint32_t MostOpen = 128; // simulations of a render: more would not fit into any memory

} // namespace

ScenePipelines::~ScenePipelines() {
    const VkDevice device = gpu_.device();
    for (const auto& entry : pipelines_) {
        vkDestroyPipeline(device, entry.second, nullptr);
    }
    if (sight_) vkDestroyPipeline(device, sight_, nullptr);
    for (const auto& entry : seenFirst_) {
        vkDestroyPipeline(device, entry.second, nullptr);
    }
    for (VkPipeline pipeline : {sort_, dome_, seenNext_}) {
        if (pipeline) vkDestroyPipeline(device, pipeline, nullptr);
    }
    for (const auto& entry : passes_) {
        vkDestroyRenderPass(device, entry.second, nullptr);
    }
    for (const auto& entry : shaders_) {
        vkDestroyShaderModule(device, entry.second, nullptr);
    }
    for (VkSampler sampler : {nearest_, compare_, environment_, smooth_, tiled_, clamped_}) {
        if (sampler) vkDestroySampler(device, sampler, nullptr);
    }
    for (VkPipelineLayout layout : {meshLayout_, deepLayout_, screenLayout_, simulationLayout_, simulationDeepLayout_, volumeLayout_,
                                    volumeDeepLayout_, sightLayout_, sortLayout_, seenLayout_}) {
        if (layout) vkDestroyPipelineLayout(device, layout, nullptr);
    }
    for (VkDescriptorSetLayout layout : {frameSet_, materialSet_, screenSet_, deepSet_, simulationSet_, fragmentSet_, volumeSet_, sightSet_, seenSet_}) {
        if (layout) vkDestroyDescriptorSetLayout(device, layout, nullptr);
    }
    if (cache_) vkDestroyPipelineCache(device, cache_, nullptr);
}

bool ScenePipelines::initialize(QString* error) {
    constexpr VkFormatFeatureFlags Attachment = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (!gpu_.offers(DepthFormat, Attachment | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) {
        *error = QObject::tr("The GPU offers no depth attachment format.");
        return false;
    }
    const VulkanContext& context = gpu_.context();
    if (!context.hasOpenLists() || !context.features().fragmentStoresAndAtomics) {
        *error = QObject::tr("The GPU or its driver is too old for the 3D renderer (descriptor indexing, atomics in fragment shaders).");
        return false;
    }
    const VkPhysicalDeviceLimits& limits = context.limits();
    const std::uint32_t pictures = std::min(limits.maxPerStageDescriptorSampledImages, limits.maxDescriptorSetSampledImages);
    mostVolumes_ = std::clamp((std::max(pictures, 16U) - 13U) / 6U, 1U, MostOpen);
    stencilFormat_ = gpu_.offers(VK_FORMAT_D32_SFLOAT_S8_UINT, Attachment) ? VK_FORMAT_D32_SFLOAT_S8_UINT
                                                                           : VK_FORMAT_D24_UNORM_S8_UINT;
    const VkPipelineCacheCreateInfo cache{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    if (!SceneGpu::check(vkCreatePipelineCache(gpu_.device(), &cache, nullptr, &cache_), "vkCreatePipelineCache", error)) {
        return false;
    }
    constexpr auto Clamp = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    constexpr auto Repeat = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    return createSampler(Clamp, Clamp, false, 0.0F, VK_FILTER_NEAREST, &nearest_, error) &&
           createSampler(Clamp, Clamp, false, 0.0F, VK_FILTER_LINEAR, &smooth_, error) &&
           createSampler(Repeat, Clamp, false, VK_LOD_CLAMP_NONE, VK_FILTER_LINEAR, &environment_, error) &&
           createSampler(Repeat, Repeat, true, VK_LOD_CLAMP_NONE, VK_FILTER_LINEAR, &tiled_, error) &&
           createSampler(Clamp, Clamp, true, VK_LOD_CLAMP_NONE, VK_FILTER_LINEAR, &clamped_, error) &&
           createLayouts(error);
}

bool ScenePipelines::createSampler(VkSamplerAddressMode across, VkSamplerAddressMode down, bool anisotropic,
                                   float levels, VkFilter filter, VkSampler* out, QString* error) {
    VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    info.magFilter = info.minFilter = filter;
    info.mipmapMode = levels > 0.0F ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = across;
    info.addressModeV = info.addressModeW = down;
    info.maxLod = levels;
    info.anisotropyEnable = anisotropic && gpu_.context().features().samplerAnisotropy ? VK_TRUE : VK_FALSE;
    info.maxAnisotropy = std::min(16.0F, gpu_.context().limits().maxSamplerAnisotropy);
    if (!SceneGpu::check(vkCreateSampler(gpu_.device(), &info, nullptr, out), "vkCreateSampler", error)) {
        return false;
    }
    if (compare_) {
        return true;
    }
    info = VkSamplerCreateInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    const bool linear = gpu_.offers(DepthFormat, VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT);
    info.magFilter = info.minFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    info.addressModeU = info.addressModeV = info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.compareEnable = VK_TRUE;
    info.compareOp = VK_COMPARE_OP_GREATER_OR_EQUAL; // reversed depth: lit if nothing is nearer
    return SceneGpu::check(vkCreateSampler(gpu_.device(), &info, nullptr, &compare_), "vkCreateSampler", error);
}

bool ScenePipelines::createLayouts(QString* error) {
    constexpr VkShaderStageFlags Both = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    constexpr VkShaderStageFlags All = Both | VK_SHADER_STAGE_COMPUTE_BIT;
    struct Binding {
        VkDescriptorType type;
        std::uint32_t most = 0; // of the last one, if its number is left open
    };
    const auto setLayout = [&](const std::vector<Binding>& types, VkShaderStageFlags stages, VkDescriptorSetLayout* out) {
        std::vector<VkDescriptorSetLayoutBinding> bindings(types.size());
        for (std::size_t i = 0; i < types.size(); ++i) {
            bindings[i] = {static_cast<std::uint32_t>(i), types[i].type, std::max(types[i].most, 1U), stages, nullptr};
        }
        std::vector<VkDescriptorBindingFlagsEXT> flags(types.size(), 0);
        flags.back() = VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT_EXT | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT_EXT;
        VkDescriptorSetLayoutBindingFlagsCreateInfoEXT open{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO_EXT};
        open.bindingCount = static_cast<std::uint32_t>(flags.size());
        open.pBindingFlags = flags.data();
        VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        info.pNext = types.back().most > 0 ? &open : nullptr;
        info.bindingCount = static_cast<std::uint32_t>(bindings.size());
        info.pBindings = bindings.data();
        return SceneGpu::check(vkCreateDescriptorSetLayout(gpu_.device(), &info, nullptr, out),
                               "vkCreateDescriptorSetLayout", error);
    };
    constexpr Binding Storage{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
    constexpr Binding Picture{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER};
    constexpr Binding Sampler{VK_DESCRIPTOR_TYPE_SAMPLER}; // for a list of any length
    const Binding grids{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2 * mostVolumes_};
    const Binding fields{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 4 * mostVolumes_};
    constexpr Binding Written{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
    if (!setLayout({{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER}, Storage, Storage, Storage, Storage, Picture, Picture, Picture, Storage, Storage,
                    Picture, Picture, Picture, Picture, Sampler, grids},
                   All, &frameSet_) ||
        !setLayout(std::vector<Binding>(MaterialPictures, Picture), Both, &materialSet_) ||
        !setLayout({Picture, Picture, Picture, Picture}, Both, &screenSet_) || !setLayout({Storage, Storage, Storage}, Both, &deepSet_) ||
        !setLayout({Storage, Storage, Storage, Storage, Picture}, Both, &simulationSet_) ||
        !setLayout({Picture, Sampler, fields}, All, &volumeSet_) || !setLayout({Written}, All, &sightSet_) ||
        !setLayout({Picture, Picture, Written, Written}, VK_SHADER_STAGE_COMPUTE_BIT, &seenSet_) ||
        !setLayout({Picture, Picture, Picture, Storage, Storage}, All, &fragmentSet_)) {
        return false;
    }
    const VkPushConstantRange push{Both, 0, sizeof(ScenePush)};
    VkDescriptorSetLayout sets[3] = {frameSet_, materialSet_, fragmentSet_};
    VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    info.setLayoutCount = 3;
    info.pSetLayouts = sets;
    info.pushConstantRangeCount = 1;
    info.pPushConstantRanges = &push;
    const auto layout = [&](VkDescriptorSetLayout second, VkDescriptorSetLayout third, VkPipelineLayout* out) {
        sets[1] = second;
        sets[2] = third;
        return SceneGpu::check(vkCreatePipelineLayout(gpu_.device(), &info, nullptr, out), "vkCreatePipelineLayout", error);
    };
    if (!layout(materialSet_, fragmentSet_, &meshLayout_) || !layout(materialSet_, deepSet_, &deepLayout_) ||
        !layout(simulationSet_, fragmentSet_, &simulationLayout_) || !layout(simulationSet_, deepSet_, &simulationDeepLayout_) ||
        !layout(volumeSet_, fragmentSet_, &volumeLayout_) || !layout(volumeSet_, deepSet_, &volumeDeepLayout_)) {
        return false;
    }
    const VkPushConstantRange computePush{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(ScenePush)};
    info.pPushConstantRanges = &computePush;
    if (!layout(volumeSet_, sightSet_, &sightLayout_) || !layout(volumeSet_, fragmentSet_, &sortLayout_) ||
        !layout(volumeSet_, seenSet_, &seenLayout_)) {
        return false;
    }
    info.setLayoutCount = 1;
    info.pSetLayouts = &screenSet_;
    info.pPushConstantRanges = &push;
    return SceneGpu::check(vkCreatePipelineLayout(gpu_.device(), &info, nullptr, &screenLayout_),
                           "vkCreatePipelineLayout", error);
}

VkPipeline ScenePipelines::sight(QString* error) { return compute("scene3d_volume.comp", sightLayout_, &sight_, error); }
VkPipeline ScenePipelines::sort(QString* error) { return compute("scene3d_sort.comp", sortLayout_, &sort_, error); }

VkPipeline ScenePipelines::dome(QString* error) { return compute("scene3d_dome.comp", sightLayout_, &dome_, error); }
VkPipeline ScenePipelines::seen(bool first, VkSampleCountFlagBits samples, QString* error) {
    if (!first) {
        return compute("scene3d_seen.comp", seenLayout_, &seenNext_, error);
    }
    const bool several = samples != VK_SAMPLE_COUNT_1_BIT;
    return compute(several ? "scene3d_seen.comp.first_ms" : "scene3d_seen.comp.first", seenLayout_, &seenFirst_[samples], error,
                   static_cast<std::int32_t>(samples));
}

VkPipeline ScenePipelines::compute(const char* name, VkPipelineLayout layout, VkPipeline* out, QString* error, std::int32_t samples) {
    if (const VkShaderModule module = *out ? VK_NULL_HANDLE : shader(name, error)) {
        VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        info.stage.module = module;
        info.stage.pName = "main";
        constexpr VkSpecializationMapEntry Entry{0, 0, sizeof samples};
        const VkSpecializationInfo specialization{1, &Entry, sizeof samples, &samples};
        info.stage.pSpecializationInfo = &specialization;
        info.layout = layout;
        SceneGpu::check(vkCreateComputePipelines(gpu_.device(), cache_, 1, &info, nullptr, out), "vkCreateComputePipelines", error);
    }
    return *out;
}

VkShaderModule ScenePipelines::shader(const char* name, QString* error) {
    if (const auto found = shaders_.find(name); found != shaders_.end()) {
        return found->second;
    }
    const QByteArray code = gpu_.context().loadShader(QLatin1String(name) + QStringLiteral(".spv"), error);
    const VkShaderModule module = code.isEmpty() ? VK_NULL_HANDLE : gpu_.context().createShaderModule(code, error);
    if (module) {
        shaders_.emplace(name, module);
    }
    return module;
}

VkRenderPass ScenePipelines::renderPass(const ScenePassKey& key, QString* error) {
    if (const auto found = passes_.find(key); found != passes_.end()) {
        return found->second;
    }
    constexpr VkImageLayout Read = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    constexpr VkImageLayout Output = VK_IMAGE_LAYOUT_GENERAL; // what the 2D chain reads
    std::vector<VkAttachmentDescription> attachments;
    std::vector<VkAttachmentReference> colors;
    VkAttachmentReference depth{VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_UNDEFINED};
    const auto attach = [&](VkFormat format, VkAttachmentLoadOp load, VkImageLayout before, VkImageLayout after) {
        VkAttachmentDescription a{};
        a.format = format;
        a.samples = key.samples;
        a.loadOp = a.stencilLoadOp = load;
        a.storeOp = a.stencilStoreOp =
            after == VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL ? VK_ATTACHMENT_STORE_OP_DONT_CARE
                                                                      : VK_ATTACHMENT_STORE_OP_STORE;
        a.initialLayout = before;
        a.finalLayout = after;
        attachments.push_back(a);
        return static_cast<std::uint32_t>(attachments.size() - 1);
    };
    const auto color = [&](VkAttachmentLoadOp load, VkImageLayout before, VkImageLayout after) {
        colors.push_back({attach(key.format, load, before, after), VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL});
    };
    const auto depthOf = [&](VkFormat format, VkImageLayout after) {
        depth = {attach(format, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_IMAGE_LAYOUT_UNDEFINED, after),
                 VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    };
    constexpr auto Clear = VK_ATTACHMENT_LOAD_OP_CLEAR;
    constexpr auto Nothing = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    constexpr auto Undefined = VK_IMAGE_LAYOUT_UNDEFINED;
    switch (key.pass) {
    case ScenePass::Shadow:
        depthOf(DepthFormat, Read);
        break;
    case ScenePass::Opaque:
        color(Clear, Undefined, Read);
        depthOf(DepthFormat, Read);
        break;
    case ScenePass::Reflect:
        color(VK_ATTACHMENT_LOAD_OP_LOAD, Read, Read);
        depth = {attach(DepthFormat, VK_ATTACHMENT_LOAD_OP_LOAD, Read, Read), VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
        break;
    case ScenePass::Collect:
        break;
    case ScenePass::Discs:
        color(Clear, Undefined, Read);
        break;
    case ScenePass::Resolve:
        color(Nothing, Undefined, Output);
        break;
    case ScenePass::ResolveMore:
        color(VK_ATTACHMENT_LOAD_OP_LOAD, Output, Output);
        break;
    case ScenePass::Texture:
        color(Nothing, Undefined, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        break;
    case ScenePass::DeepSolid:
        color(Clear, Undefined, Read);
        colors.push_back({attach(DistanceFormat, Clear, Undefined, Read), VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL});
        if (key.layers != 0) {
            colors.push_back({attach(NumbersFormat, Clear, Undefined, Read), VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL});
        }
        depthOf(DepthFormat, Read);
        break;
    case ScenePass::DeepLayers: // only looks at the depth
        depth = {attach(DepthFormat, VK_ATTACHMENT_LOAD_OP_LOAD, Read, Read), VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
        break;
    case ScenePass::Data:
        for (std::uint32_t layer = 0; layer < DataLayers; ++layer) {
            if ((key.layers & (1U << layer)) != 0) {
                color(Clear, Undefined, Output);
            } else {
                colors.push_back({VK_ATTACHMENT_UNUSED, Undefined});
            }
        }
        depthOf(stencilFormat_, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
        break;
    }
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = static_cast<std::uint32_t>(colors.size());
    subpass.pColorAttachments = colors.data();
    subpass.pDepthStencilAttachment = depth.attachment == VK_ATTACHMENT_UNUSED ? nullptr : &depth;
    VkSubpassDependency dependencies[2]{};
    dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[0].srcStageMask = ImageStages;
    dependencies[0].srcAccessMask = ImageWrites;
    dependencies[0].dstStageMask = PassStages;
    dependencies[0].dstAccessMask = AttachmentUse | VK_ACCESS_SHADER_READ_BIT;
    dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[1].srcStageMask = PassStages;
    dependencies[1].srcAccessMask = PassWrites;
    dependencies[1].dstStageMask = ImageStages;
    dependencies[1].dstAccessMask = AttachmentUse | ImageReads;
    VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    info.attachmentCount = static_cast<std::uint32_t>(attachments.size());
    info.pAttachments = attachments.data();
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    info.dependencyCount = 2;
    info.pDependencies = dependencies;
    VkRenderPass pass = VK_NULL_HANDLE;
    if (!SceneGpu::check(vkCreateRenderPass(gpu_.device(), &info, nullptr, &pass), "vkCreateRenderPass", error)) {
        return VK_NULL_HANDLE;
    }
    passes_.emplace(key, pass);
    return pass;
}

VkPipeline ScenePipelines::pipeline(const ScenePipelineKey& key, QString* error) {
    if (const auto found = pipelines_.find(key); found != pipelines_.end()) {
        return found->second;
    }
    const bool screen = isScreenProgram(key.program);
    const bool lines = key.program == SceneProgram::Line;
    const bool intoBuffers = key.pass.pass == ScenePass::DeepLayers;
    const bool shadow = key.program == SceneProgram::ShadowSolid || key.program == SceneProgram::ShadowTested ||
                        key.program == SceneProgram::SphereShadow;
    const bool simulated = isSimulation(key.program);
    const bool discs = key.program == SceneProgram::DiscMedia;
    const bool collects = key.program == SceneProgram::Collect;
    const bool resolves = key.program == SceneProgram::Resolve;
    const bool volume = isVolume(key.program);
    const bool data = key.pass.pass == ScenePass::Data;
    const bool multisampled = key.pass.samples != VK_SAMPLE_COUNT_1_BIT;
    const char* vertexName = screen || volume ? "scene3d_screen.vert"
                             : key.program == SceneProgram::SphereShadow ? "scene3d_particle.vert.shadow"
                             : key.program == SceneProgram::DiscMedia ? "scene3d_particle.vert.sorted"
                             : key.program == SceneProgram::DiscCount || key.program == SceneProgram::DiscFill ? "scene3d_particle.vert"
                             : simulated ? "scene3d_particle.vert.solid"
                             : lines ? "scene3d_line.vert"
                             : shadow ? "scene3d_mesh.vert.shadow" : "scene3d_mesh.vert";
    const char* fragmentName = nullptr;
    switch (key.program) {
    case SceneProgram::ShadowSolid: break;
    case SceneProgram::ShadowTested: fragmentName = "scene3d_mesh.frag.shadow"; break;
    case SceneProgram::Surface:
    case SceneProgram::Wire:
    case SceneProgram::Catcher: fragmentName = "scene3d_mesh.frag"; break;
    case SceneProgram::Reflect: fragmentName = "scene3d_mesh.frag.reflect"; break;
    case SceneProgram::Line: fragmentName = "scene3d_line.frag"; break;
    case SceneProgram::Collect: fragmentName = multisampled ? "scene3d_mesh.frag.collect_ms" : "scene3d_mesh.frag.collect"; break;
    case SceneProgram::Resolve:
        fragmentName = (key.parts & ResolveVolumes) != 0 ? (multisampled ? "scene3d_resolve.frag.volumes_ms" : "scene3d_resolve.frag.volumes")
                                                         : (multisampled ? "scene3d_resolve.frag.ms" : "scene3d_resolve.frag");
        break;
    case SceneProgram::DeepSolid: fragmentName = "scene3d_mesh.frag.solid"; break;
    case SceneProgram::DeepCount: fragmentName = "scene3d_mesh.frag.count"; break;
    case SceneProgram::DeepFill: fragmentName = "scene3d_mesh.frag.fill"; break;
    case SceneProgram::Data: fragmentName = "scene3d_mesh.frag.data"; break;
    case SceneProgram::SphereShadow: fragmentName = "scene3d_particle.frag.shadow"; break;
    case SceneProgram::Sphere: fragmentName = multisampled ? "scene3d_particle.frag.ms" : "scene3d_particle.frag"; break;
    case SceneProgram::SphereDeep: fragmentName = multisampled ? "scene3d_particle.frag.deep_ms" : "scene3d_particle.frag.deep"; break;
    case SceneProgram::SphereData: fragmentName = "scene3d_particle.frag.data"; break;
    case SceneProgram::DiscMedia: fragmentName = multisampled ? "scene3d_particle.frag.media_ms" : "scene3d_particle.frag.media"; break;
    case SceneProgram::DiscCount: fragmentName = "scene3d_particle.frag.count"; break;
    case SceneProgram::DiscFill: fragmentName = "scene3d_particle.frag.fill"; break;
    case SceneProgram::VolumeData: fragmentName = "scene3d_volume.frag.data"; break;
    case SceneProgram::VolumeCount: fragmentName = "scene3d_volume.frag.count"; break;
    case SceneProgram::VolumeFill: fragmentName = "scene3d_volume.frag.fill"; break;
    case SceneProgram::Colour:
    case SceneProgram::Numbers:
    case SceneProgram::Straight: fragmentName = "scene3d_picture.frag"; break;
    case SceneProgram::SmearTiles: fragmentName = "scene3d_smear.frag.tiles"; break;
    case SceneProgram::SmearAround: fragmentName = "scene3d_smear.frag.around"; break;
    case SceneProgram::Smear: fragmentName = "scene3d_smear.frag"; break;
    }
    // The resolve reads samples and writes one: its pass has none, its key does.
    ScenePassKey passKey = key.pass;
    if (resolves) {
        passKey.samples = VK_SAMPLE_COUNT_1_BIT;
    }
    const VkRenderPass pass = renderPass(passKey, error);
    const VkShaderModule vertex = pass ? shader(vertexName, error) : VK_NULL_HANDLE;
    const VkShaderModule fragment = vertex && fragmentName ? shader(fragmentName, error) : VK_NULL_HANDLE;
    if (!vertex || (fragmentName && !fragment)) {
        return VK_NULL_HANDLE;
    }

    // By their numbers in the shaders: samples of a pixel, then the parts of the resolve,
    // or whether a picture is premultiplied.
    std::int32_t constants[5] = {static_cast<std::int32_t>(key.pass.samples), (key.parts & ResolveDiscs) != 0 || key.program == SceneProgram::Colour ? 1 : 0,
                                 (key.parts & ResolveSurfaces) != 0 ? 1 : 0, (key.parts & ResolveShares) != 0 ? 1 : 0, (key.parts & ResolveWater) != 0 ? 1 : 0};
    if (key.program == SceneProgram::Straight) {
        constants[1] = 2;
    }
    constexpr VkSpecializationMapEntry Entries[5] = {{0, 0, 4}, {1, 4, 4}, {2, 8, 4}, {3, 12, 4}, {4, 16, 4}};
    const VkSpecializationInfo specialization{5, Entries, sizeof constants, constants};
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertex;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragment;
    stages[0].pName = stages[1].pName = "main";
    stages[1].pSpecializationInfo = &specialization;

    // Meshes: a stream per attribute; those without tangents read one zero for
    // every vertex. Lines: position and colour.
    const VkVertexInputBindingDescription meshBindings[5] = {{0, 12, VK_VERTEX_INPUT_RATE_VERTEX},
                                                             {1, 12, VK_VERTEX_INPUT_RATE_VERTEX},
                                                             {2, 8, VK_VERTEX_INPUT_RATE_VERTEX},
                                                             {3, key.tangents ? 16U : 0U, VK_VERTEX_INPUT_RATE_VERTEX},
                                                             {4, 12, VK_VERTEX_INPUT_RATE_VERTEX}};
    const VkVertexInputAttributeDescription meshAttributes[5] = {{0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0},
                                                                 {1, 1, VK_FORMAT_R32G32B32_SFLOAT, 0},
                                                                 {2, 2, VK_FORMAT_R32G32_SFLOAT, 0},
                                                                 {3, 3, VK_FORMAT_R32G32B32A32_SFLOAT, 0},
                                                                 {4, 4, VK_FORMAT_R32G32B32_SFLOAT, 0}};
    const VkVertexInputBindingDescription lineBinding{0, 24, VK_VERTEX_INPUT_RATE_VERTEX};
    const VkVertexInputAttributeDescription lineAttributes[2] = {{0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0},
                                                                 {1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12}};
    VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    if (!screen && !simulated) {
        input.vertexBindingDescriptionCount = lines ? 1 : 5;
        input.pVertexBindingDescriptions = lines ? &lineBinding : meshBindings;
        input.vertexAttributeDescriptionCount = lines ? 2 : 5;
        input.pVertexAttributeDescriptions = lines ? lineAttributes : meshAttributes;
    }
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = lines ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = key.program == SceneProgram::Wire && gpu_.context().features().fillModeNonSolid
                             ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
    raster.cullMode = screen || lines || simulated || key.culling == CullingMode::DoubleSided ? VK_CULL_MODE_NONE
                      : key.culling == CullingMode::Backface ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_FRONT_BIT;
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0F;
    VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = passKey.samples;

    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthTestEnable = screen || discs || collects || (volume && intoBuffers) ? VK_FALSE : VK_TRUE;
    // Lines and caught shadows never hide what is behind them.
    depth.depthWriteEnable = screen || lines || intoBuffers || discs || collects || key.program == SceneProgram::Catcher ||
                                     key.program == SceneProgram::Reflect ? VK_FALSE : VK_TRUE;
    depth.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL; // reversed Z
    if (data) {
        // A pixel belongs to the first sample position that covers it.
        depth.stencilTestEnable = VK_TRUE;
        depth.front.compareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;
        depth.front.failOp = depth.front.depthFailOp = VK_STENCIL_OP_KEEP;
        depth.front.passOp = VK_STENCIL_OP_REPLACE;
        depth.front.compareMask = depth.front.writeMask = 0xFF;
        depth.back = depth.front;
    }
    VkPipelineColorBlendAttachmentState blend{};
    blend.colorWriteMask = AllChannels;
    blend.colorBlendOp = blend.alphaBlendOp = VK_BLEND_OP_ADD;
    if (key.program == SceneProgram::Catcher) { // over what is there
        blend.blendEnable = VK_TRUE;
        blend.srcColorBlendFactor = blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.dstColorBlendFactor = blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    } else if (discs) { // under it
        blend.blendEnable = VK_TRUE;
        blend.srcColorBlendFactor = blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
        blend.dstColorBlendFactor = blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    } else if ((key.parts & ResolveAdds) != 0 || key.program == SceneProgram::Reflect) {
        // A reflection covers nothing more.
        blend.colorWriteMask = key.program == SceneProgram::Reflect ? AllChannels & ~VkColorComponentFlags(VK_COLOR_COMPONENT_A_BIT) : AllChannels;
        blend.blendEnable = VK_TRUE;
        blend.srcColorBlendFactor = blend.srcAlphaBlendFactor = blend.dstColorBlendFactor = blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    }
    const std::vector<VkPipelineColorBlendAttachmentState> blends(
        shadow || intoBuffers || collects ? 0 : data ? DataLayers : key.pass.pass == ScenePass::DeepSolid ? (key.pass.layers != 0 ? 3 : 2) : 1, blend);
    VkPipelineColorBlendStateCreateInfo blending{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blending.attachmentCount = static_cast<std::uint32_t>(blends.size());
    blending.pAttachments = blends.data();
    const VkDynamicState states[3] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
                                      VK_DYNAMIC_STATE_STENCIL_REFERENCE};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = data ? 3 : 2;
    dynamic.pDynamicStates = states;

    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.stageCount = fragment ? 2 : 1;
    info.pStages = stages;
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pDepthStencilState = &depth;
    info.pColorBlendState = &blending;
    info.pDynamicState = &dynamic;
    info.layout = resolves ? volumeLayout_ : volume ? (intoBuffers ? volumeDeepLayout_ : volumeLayout_) : simulated ? (intoBuffers ? simulationDeepLayout_ : simulationLayout_) : screen ? screenLayout_ : intoBuffers ? deepLayout_ : meshLayout_;
    info.renderPass = pass;
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (!SceneGpu::check(vkCreateGraphicsPipelines(gpu_.device(), cache_, 1, &info, nullptr, &pipeline),
                         "vkCreateGraphicsPipelines", error)) {
        return VK_NULL_HANDLE;
    }
    pipelines_.emplace(key, pipeline);
    return pipeline;
}
