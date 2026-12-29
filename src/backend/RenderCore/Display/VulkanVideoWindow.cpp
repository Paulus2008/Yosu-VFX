#include "VulkanVideoWindow.h"

#include "ScreenLight.h"
#include "VulkanVideoSettings.h"
#include "backend/Color/Signal/SignalMapping.h"

#include <QExposeEvent>
#include <QLoggingCategory>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QPlatformSurfaceEvent>
#include <QPointer>
#include <QThread>
#include <QVulkanInstance>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

namespace {

Q_LOGGING_CATEGORY(lcVideoWindow, "fx.video.viewer")

constexpr int FramesInFlight = 2;
constexpr int GrabSet = FramesInFlight; // slot of the descriptor sets used by grabPicture()
constexpr int Sides = 2;                // pictures of a split window

// Push constants of video_viewer.frag (std430 layout, 112 bytes).
struct DisplayPushConstants {
    float toWorking[4];
    float toOutput[4];
    std::int32_t view[4]; // channel, checkerboard, cell pixels, unused
    float viewport[4];    // picture origin in framebuffer pixels; peaks of picture and screen / 100 nits
    float mapping[3][4];  // SignalMapping: rows of the primaries; curve from, to; converts
};
static_assert(sizeof(DisplayPushConstants) == 112, "push constant layout");

void put(const SignalMapping& mapping, DisplayPushConstants* constants) {
    constants->viewport[2] = mapping.sourcePeakNits / VideoSignal::WhiteNits;
    constants->viewport[3] = mapping.targetPeakNits / VideoSignal::WhiteNits;
    for (std::size_t row = 0; row < 3; ++row) {
        std::copy_n(mapping.primaries.data() + row * 3, 3, constants->mapping[row]);
    }
    constants->mapping[0][3] = static_cast<float>(mapping.from.transfer);
    constants->mapping[1][3] = static_cast<float>(mapping.to.transfer);
    constants->mapping[2][3] = mapping.converts ? 1.0F : 0.0F;
}

// Render passes and pipelines for one kind of picture.
struct Passes {
    VkSurfaceFormatKHR format{};
    VideoSignal signal; // the codes it takes
    VkRenderPass present = VK_NULL_HANDLE;
    VkRenderPass grab = VK_NULL_HANDLE;
    VkPipeline picture = VK_NULL_HANDLE;
    VkPipeline overlay = VK_NULL_HANDLE;
};

struct InFlight {
    VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkSemaphore imageAvailable = VK_NULL_HANDLE;
    // Kept until the fence signals: the GPU still samples them.
    std::array<std::shared_ptr<const GpuVideoFrame>, Sides> frames;
    std::shared_ptr<const GpuColorPipeline> lut;
};

// What one drawing of the window shows.
struct Shown {
    std::array<std::shared_ptr<const GpuVideoFrame>, Sides> frames;
    bool split = false; // otherwise only frames[0], over the whole target
};

// The overlay picture (setOverlay) of one in-flight slot or of grab():
// a sampled BGRA image, its host staging buffer and its descriptor set.
struct OverlayTexture {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkBuffer staging = VK_NULL_HANDLE;
    VkDeviceMemory stagingMemory = VK_NULL_HANDLE;
    void* mapped = nullptr;
    QSize size;
    quint64 serial = 0;
    VkDescriptorSet set = VK_NULL_HANDLE;
};

struct SwapchainImage {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    VkSemaphore renderFinished = VK_NULL_HANDLE;
};

} // namespace

class VulkanVideoWindow::Impl final {
public:
    Impl(VulkanVideoWindow* window, std::shared_ptr<VulkanFrameUploader> uploader)
        : window(window),
          uploader(std::move(uploader)),
          context(this->uploader->context()),
          device(context->device()) {}

    ~Impl() {
        waitForFrames();
        releaseSwapchain();
        for (InFlight& frame : inFlight) {
            if (frame.fence != VK_NULL_HANDLE) vkDestroyFence(device, frame.fence, nullptr);
            if (frame.imageAvailable != VK_NULL_HANDLE)
                vkDestroySemaphore(device, frame.imageAvailable, nullptr);
        }
        for (OverlayTexture& texture : overlays) {
            destroyOverlay(texture);
        }
        if (commandPool != VK_NULL_HANDLE) vkDestroyCommandPool(device, commandPool, nullptr);
        for (Passes* passes : {&sdr, &hdr}) {
            destroyPasses(*passes);
        }
        if (pipelineLayout != VK_NULL_HANDLE)
            vkDestroyPipelineLayout(device, pipelineLayout, nullptr);
        if (descriptorPool != VK_NULL_HANDLE)
            vkDestroyDescriptorPool(device, descriptorPool, nullptr);
        if (setLayout != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
        if (linearSampler != VK_NULL_HANDLE) vkDestroySampler(device, linearSampler, nullptr);
        if (nearestSampler != VK_NULL_HANDLE) vkDestroySampler(device, nearestSampler, nullptr);
    }

    // --- Setup ---------------------------------------------------------------

    bool ensureResources() {
        if (failed) {
            return false;
        }
        if (surface == VK_NULL_HANDLE) {
            surface = QVulkanInstance::surfaceForWindow(window);
            if (surface == VK_NULL_HANDLE) {
                return false; // not created yet; retried on the next expose
            }
            if (!context->supportsPresent(window)) {
                fail(QStringLiteral("The shared Vulkan queue cannot present to this window."));
                return false;
            }
        }
        if (sdr.picture == VK_NULL_HANDLE) {
            QString error;
            if (!chooseFormats(&error) || !createLayouts(&error) || !createPasses(sdr, &error) ||
                !createFrameResources(&error)) {
                fail(error);
                return false;
            }
        }
        if (const std::shared_ptr<const GpuColorPipeline> colors = uploader->colorPipeline()) {
            chooseSwapchain(*colors);
        }
        if (swapchain == VK_NULL_HANDLE || swapchainDirty) {
            QString error;
            if (!createSwapchain(&error)) {
                fail(error);
                return false;
            }
        }
        return swapchain != VK_NULL_HANDLE;
    }

    // HDR when the output transform is HDR and the screen can show it. The screen
    // is asked only when something about it has changed (askScreen).
    void chooseSwapchain(const GpuColorPipeline& colors) {
        const HdrScreen use = VulkanVideoSettings::hdrScreen();
        bool wanted = colors.output().isHdr() && hdr.format.format != VK_FORMAT_UNDEFINED && use != HdrScreen::Never;
        if (wanted && use == HdrScreen::Automatic) {
            if (askScreen) {
                screen = ScreenLight::of(*window);
                askScreen = false;
            }
            wanted = !screen.known || screen.hdr;
        }
        QString error;
        if (wanted && hdr.picture == VK_NULL_HANDLE && !createPasses(hdr, &error)) {
            qCWarning(lcVideoWindow).noquote() << "No HDR viewer:" << error;
            destroyPasses(hdr);
            hdr.format = {};
            wanted = false;
        }
        Passes* chosen = wanted ? &hdr : &sdr;
        if (chosen != shownPasses) {
            shownPasses = chosen;
            swapchainDirty = true;
        }
        if (wanted && shownPeakNits != colors.outputPeakNits()) {
            shownPeakNits = colors.outputPeakNits();
            tellScreen();
        }
    }

    // What the pictures on the HDR swapchain hold: Rec.2020, up to the peak of the view.
    void tellScreen() {
        const PFN_vkSetHdrMetadataEXT set = context->setHdrMetadata();
        if (!set || swapchain == VK_NULL_HANDLE || swapchainDirty || shownPasses != &hdr) {
            return;
        }
        VkHdrMetadataEXT data{VK_STRUCTURE_TYPE_HDR_METADATA_EXT};
        data.displayPrimaryRed = {0.708F, 0.292F};
        data.displayPrimaryGreen = {0.170F, 0.797F};
        data.displayPrimaryBlue = {0.131F, 0.046F};
        data.whitePoint = {0.3127F, 0.3290F};
        data.maxLuminance = data.maxContentLightLevel = shownPeakNits;
        data.minLuminance = 0.0001F;
        data.maxFrameAverageLightLevel = shownPeakNits * 0.4F;
        set(device, 1, &swapchain, &data);
    }

    void destroyPasses(Passes& passes) {
        for (VkPipeline* each : {&passes.picture, &passes.overlay}) {
            if (*each != VK_NULL_HANDLE) vkDestroyPipeline(device, *each, nullptr);
            *each = VK_NULL_HANDLE;
        }
        for (VkRenderPass* each : {&passes.present, &passes.grab}) {
            if (*each != VK_NULL_HANDLE) vkDestroyRenderPass(device, *each, nullptr);
            *each = VK_NULL_HANDLE;
        }
    }

    bool createPasses(Passes& passes, QString* error) {
        return createRenderPasses(passes, error) && createPipelines(passes, error);
    }

    bool chooseFormats(QString* error) {
        VkPhysicalDevice physical = context->physicalDevice();
        std::uint32_t count = 0;
        vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &count, nullptr);
        std::vector<VkSurfaceFormatKHR> formats(count);
        vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &count, formats.data());
        if (formats.empty()) {
            *error = QStringLiteral("The window surface reports no formats.");
            return false;
        }
        // UNORM formats: the shader output is already display-encoded (the
        // LUT bakes the view transform), so no sRGB encode may follow.
        sdr.format = formats.front();
        if (sdr.format.format == VK_FORMAT_UNDEFINED) {
            sdr.format.format = VK_FORMAT_B8G8R8A8_UNORM;
        }
        const auto of = [&formats](VkFormat format, VkColorSpaceKHR space) {
            return std::find_if(formats.begin(), formats.end(), [&](const VkSurfaceFormatKHR& each) {
                return each.format == format && each.colorSpace == space;
            });
        };
        for (const VkFormat format : {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM}) {
            if (const auto found = of(format, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR); found != formats.end()) {
                sdr.format = *found; // the last one is the best
            }
        }
        // PQ before HLG: what the screen makes of it depends on nothing else.
        hdr.signal.primaries = SignalPrimaries::Rec2020;
        for (const auto& [space, transfer] : {std::pair(VK_COLOR_SPACE_HDR10_HLG_EXT, SignalTransfer::Hlg),
                                              std::pair(VK_COLOR_SPACE_HDR10_ST2084_EXT, SignalTransfer::Pq)}) {
            for (const VkFormat format : {VK_FORMAT_A2R10G10B10_UNORM_PACK32, VK_FORMAT_A2B10G10R10_UNORM_PACK32}) {
                if (const auto found = of(format, space); found != formats.end()) {
                    hdr.format = *found;
                    hdr.signal.transfer = transfer;
                }
            }
        }
        return true;
    }

    bool createRenderPasses(Passes& passes, QString* error) {
        for (VkRenderPass* pass : {&passes.present, &passes.grab}) {
            VkAttachmentDescription color{};
            color.format = passes.format.format;
            color.samples = VK_SAMPLE_COUNT_1_BIT;
            color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            color.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            color.finalLayout = pass == &passes.present ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR
                                                     : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            VkAttachmentReference reference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            VkSubpassDescription subpass{};
            subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            subpass.colorAttachmentCount = 1;
            subpass.pColorAttachments = &reference;
            // The acquire semaphore waits at COLOR_ATTACHMENT_OUTPUT; the
            // layout transition must happen after it.
            VkSubpassDependency dependencies[2]{};
            VkSubpassDependency& dependency = dependencies[0];
            dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
            dependency.dstSubpass = 0;
            dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
            info.attachmentCount = 1;
            info.pAttachments = &color;
            info.subpassCount = 1;
            info.pSubpasses = &subpass;
            // A grab is copied out right after the pass: not before its last write.
            // Both passes have it, as the pipelines are made for either.
            dependencies[1].srcSubpass = 0;
            dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
            dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            dependencies[1].dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
            dependencies[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            info.dependencyCount = 2;
            info.pDependencies = dependencies;
            const VkResult result = vkCreateRenderPass(device, &info, nullptr, pass);
            if (result != VK_SUCCESS) {
                *error = VulkanContext::vkFailure("vkCreateRenderPass", result);
                return false;
            }
        }
        return true;
    }

    bool createLayouts(QString* error) {
        // Binding 0: converted video frame, binding 1: colour pipeline LUTs.
        VkDescriptorSetLayoutBinding bindings[2]{};
        for (std::uint32_t binding = 0; binding < 2; ++binding) {
            bindings[binding].binding = binding;
            bindings[binding].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            bindings[binding].descriptorCount = 1;
            bindings[binding].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        }
        VkDescriptorSetLayoutCreateInfo layoutInfo{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        layoutInfo.bindingCount = 2;
        layoutInfo.pBindings = bindings;
        VkResult result = vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &setLayout);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreateDescriptorSetLayout", result);
            return false;
        }
        VkPipelineLayoutCreateInfo pipelineLayoutInfo{
            VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pipelineLayoutInfo.setLayoutCount = 1;
        pipelineLayoutInfo.pSetLayouts = &setLayout;
        const VkPushConstantRange pushRange{VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                            sizeof(DisplayPushConstants)};
        pipelineLayoutInfo.pushConstantRangeCount = 1;
        pipelineLayoutInfo.pPushConstantRanges = &pushRange;
        result = vkCreatePipelineLayout(device, &pipelineLayoutInfo, nullptr, &pipelineLayout);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreatePipelineLayout", result);
            return false;
        }
        VkSamplerCreateInfo samplerInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        samplerInfo.magFilter = VK_FILTER_LINEAR;
        samplerInfo.minFilter = VK_FILTER_LINEAR;
        samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (vkCreateSampler(device, &samplerInfo, nullptr, &linearSampler) != VK_SUCCESS) {
            *error = QStringLiteral("Could not create the viewer sampler.");
            return false;
        }
        samplerInfo.magFilter = VK_FILTER_NEAREST;
        samplerInfo.minFilter = VK_FILTER_NEAREST;
        if (vkCreateSampler(device, &samplerInfo, nullptr, &nearestSampler) != VK_SUCCESS) {
            *error = QStringLiteral("Could not create the viewer sampler.");
            return false;
        }
        return true;
    }

    bool createPipelines(Passes& passes, QString* error) {
        const QByteArray vertexCode = context->loadShader(QStringLiteral("video_viewer.vert.spv"), error);
        const QByteArray fragmentCode =
            context->loadShader(QStringLiteral("video_viewer.frag.spv"), error);
        if (vertexCode.isEmpty() || fragmentCode.isEmpty()) {
            return false;
        }
        VkShaderModule vertex = context->createShaderModule(vertexCode, error);
        VkShaderModule fragment = context->createShaderModule(fragmentCode, error);
        if (vertex == VK_NULL_HANDLE || fragment == VK_NULL_HANDLE) {
            if (vertex != VK_NULL_HANDLE) vkDestroyShaderModule(device, vertex, nullptr);
            if (fragment != VK_NULL_HANDLE) vkDestroyShaderModule(device, fragment, nullptr);
            return false;
        }
        const VkPipelineShaderStageCreateInfo stages[] = {
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
             VK_SHADER_STAGE_VERTEX_BIT, vertex, "main", nullptr},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
             VK_SHADER_STAGE_FRAGMENT_BIT, fragment, "main", nullptr}};
        VkPipelineVertexInputStateCreateInfo vertexInput{
            VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo inputAssembly{
            VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo viewportState{
            VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        viewportState.viewportCount = 1;
        viewportState.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rasterization{
            VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rasterization.polygonMode = VK_POLYGON_MODE_FILL;
        rasterization.cullMode = VK_CULL_MODE_NONE;
        rasterization.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rasterization.lineWidth = 1.0F;
        VkPipelineMultisampleStateCreateInfo multisample{
            VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState blendAttachment{};
        blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                         VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo colorBlend{
            VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        colorBlend.attachmentCount = 1;
        colorBlend.pAttachments = &blendAttachment;
        const VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT,
                                                VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamicState{
            VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dynamicState.dynamicStateCount = 2;
        dynamicState.pDynamicStates = dynamicStates;
        VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        info.stageCount = 2;
        info.pStages = stages;
        info.pVertexInputState = &vertexInput;
        info.pInputAssemblyState = &inputAssembly;
        info.pViewportState = &viewportState;
        info.pRasterizationState = &rasterization;
        info.pMultisampleState = &multisample;
        info.pColorBlendState = &colorBlend;
        info.pDynamicState = &dynamicState;
        info.layout = pipelineLayout;
        // Compatible with the grab pass: same attachment format and samples.
        info.renderPass = passes.present;
        VkResult result = vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &passes.picture);
        vkDestroyShaderModule(device, fragment, nullptr);
        if (result != VK_SUCCESS) {
            vkDestroyShaderModule(device, vertex, nullptr);
            *error = VulkanContext::vkFailure("vkCreateGraphicsPipelines", result);
            return false;
        }
        // The overlay: same vertex shader and layout, premultiplied blending.
        const QByteArray overlayCode =
            context->loadShader(QStringLiteral("video_overlay.frag.spv"), error);
        VkShaderModule overlay =
            overlayCode.isEmpty() ? VK_NULL_HANDLE : context->createShaderModule(overlayCode, error);
        if (overlay == VK_NULL_HANDLE) {
            vkDestroyShaderModule(device, vertex, nullptr);
            return false;
        }
        const VkPipelineShaderStageCreateInfo overlayStages[] = {
            stages[0],
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
             VK_SHADER_STAGE_FRAGMENT_BIT, overlay, "main", nullptr}};
        blendAttachment.blendEnable = VK_TRUE;
        blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
        blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blendAttachment.alphaBlendOp = VK_BLEND_OP_ADD;
        info.pStages = overlayStages;
        result = vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr,
                                           &passes.overlay);
        vkDestroyShaderModule(device, vertex, nullptr);
        vkDestroyShaderModule(device, overlay, nullptr);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreateGraphicsPipelines (overlay)", result);
            return false;
        }
        return true;
    }

    bool createFrameResources(QString* error) {
        const VkDescriptorPoolSize sizes[] = {
            {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, (FramesInFlight + 1) * (Sides + 1) * 2},
        };
        VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        poolInfo.maxSets = (FramesInFlight + 1) * (Sides + 1); // frame sets + overlay sets
        poolInfo.poolSizeCount = 1;
        poolInfo.pPoolSizes = sizes;
        if (vkCreateDescriptorPool(device, &poolInfo, nullptr, &descriptorPool) != VK_SUCCESS) {
            *error = QStringLiteral("Could not create the viewer descriptor pool.");
            return false;
        }
        std::array<VkDescriptorSetLayout, FramesInFlight + 1> layouts;
        layouts.fill(setLayout);
        VkDescriptorSetAllocateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        setInfo.descriptorPool = descriptorPool;
        setInfo.descriptorSetCount = static_cast<std::uint32_t>(layouts.size());
        setInfo.pSetLayouts = layouts.data();
        std::array<VkDescriptorSet, FramesInFlight + 1> overlaySets{};
        if (vkAllocateDescriptorSets(device, &setInfo, sets[0].data()) != VK_SUCCESS ||
            vkAllocateDescriptorSets(device, &setInfo, sets[1].data()) != VK_SUCCESS ||
            vkAllocateDescriptorSets(device, &setInfo, overlaySets.data()) != VK_SUCCESS) {
            *error = QStringLiteral("Could not allocate the viewer descriptor sets.");
            return false;
        }
        for (std::size_t i = 0; i < overlays.size(); ++i) {
            overlays[i].set = overlaySets[i];
        }
        VkCommandPoolCreateInfo commandPoolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        commandPoolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        commandPoolInfo.queueFamilyIndex = context->queueFamily();
        if (vkCreateCommandPool(device, &commandPoolInfo, nullptr, &commandPool) != VK_SUCCESS) {
            *error = QStringLiteral("Could not create the viewer command pool.");
            return false;
        }
        for (InFlight& frame : inFlight) {
            VkCommandBufferAllocateInfo commandInfo{
                VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            commandInfo.commandPool = commandPool;
            commandInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            commandInfo.commandBufferCount = 1;
            VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
            VkSemaphoreCreateInfo semaphoreInfo{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            if (vkAllocateCommandBuffers(device, &commandInfo, &frame.commandBuffer) !=
                    VK_SUCCESS ||
                vkCreateFence(device, &fenceInfo, nullptr, &frame.fence) != VK_SUCCESS ||
                vkCreateSemaphore(device, &semaphoreInfo, nullptr, &frame.imageAvailable) !=
                    VK_SUCCESS) {
                *error = QStringLiteral("Could not create the viewer frame resources.");
                return false;
            }
        }
        return true;
    }

    QSize pixelSize() const {
        return window->size() * window->devicePixelRatio();
    }

    bool createSwapchain(QString* error) {
        waitForFrames();
        VkSurfaceCapabilitiesKHR capabilities{};
        vkGetPhysicalDeviceSurfaceCapabilitiesKHR(context->physicalDevice(), surface,
                                                  &capabilities);
        VkExtent2D extent = capabilities.currentExtent;
        if (extent.width == std::numeric_limits<std::uint32_t>::max()) {
            const QSize size = pixelSize();
            extent.width = std::clamp(static_cast<std::uint32_t>(std::max(size.width(), 1)),
                                      capabilities.minImageExtent.width,
                                      capabilities.maxImageExtent.width);
            extent.height = std::clamp(static_cast<std::uint32_t>(std::max(size.height(), 1)),
                                       capabilities.minImageExtent.height,
                                       capabilities.maxImageExtent.height);
        }
        if (extent.width == 0 || extent.height == 0) {
            return true; // minimized; retried on the next expose
        }
        // Mailbox where offered: present replaces the queued image, never
        // waits for the vertical blank. Every viewport presents from the GUI
        // thread; with FIFO each one could block it until the next vsync, so
        // the Node Viewer beside the render output halved the frame rate and
        // delayed input. No tearing either way; FIFO is the fallback.
        std::uint32_t modeCount = 0;
        vkGetPhysicalDeviceSurfacePresentModesKHR(context->physicalDevice(), surface, &modeCount, nullptr);
        std::vector<VkPresentModeKHR> modes(modeCount);
        vkGetPhysicalDeviceSurfacePresentModesKHR(context->physicalDevice(), surface, &modeCount, modes.data());
        presentMode = std::find(modes.begin(), modes.end(), VK_PRESENT_MODE_MAILBOX_KHR) != modes.end()
            ? VK_PRESENT_MODE_MAILBOX_KHR
            : VK_PRESENT_MODE_FIFO_KHR;
        // Mailbox needs a third image to always have one free to render into.
        std::uint32_t imageCount =
            std::max(capabilities.minImageCount + 1, presentMode == VK_PRESENT_MODE_MAILBOX_KHR ? 3U : 2U);
        if (capabilities.maxImageCount > 0) {
            imageCount = std::min(imageCount, capabilities.maxImageCount);
        }
        VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        info.surface = surface;
        info.minImageCount = imageCount;
        info.imageFormat = shownPasses->format.format;
        info.imageColorSpace = shownPasses->format.colorSpace;
        info.imageExtent = extent;
        info.imageArrayLayers = 1;
        info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        info.preTransform = capabilities.currentTransform;
        const VkCompositeAlphaFlagsKHR alphaModes = capabilities.supportedCompositeAlpha;
        // Opaque if possible, otherwise the lowest supported mode.
        info.compositeAlpha = (alphaModes & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)
            ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
            : static_cast<VkCompositeAlphaFlagBitsKHR>(alphaModes & (~alphaModes + 1U));
        info.presentMode = presentMode;
        info.clipped = VK_TRUE;
        VkSwapchainKHR previous = swapchain;
        info.oldSwapchain = previous;
        VkSwapchainKHR created = VK_NULL_HANDLE;
        const VkResult result = vkCreateSwapchainKHR(device, &info, nullptr, &created);
        releaseSwapchain();
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreateSwapchainKHR", result);
            return false;
        }
        swapchain = created;
        swapchainExtent = extent;
        swapchainDirty = false;

        std::uint32_t count = 0;
        vkGetSwapchainImagesKHR(device, swapchain, &count, nullptr);
        std::vector<VkImage> swapchainImages(count);
        vkGetSwapchainImagesKHR(device, swapchain, &count, swapchainImages.data());
        images.resize(count);
        for (std::uint32_t index = 0; index < count; ++index) {
            SwapchainImage& image = images[index];
            image.image = swapchainImages[index];
            if (!createTarget(image.image, &image.view, &image.framebuffer, shownPasses->format.format,
                              shownPasses->present, extent, error)) {
                return false;
            }
            VkSemaphoreCreateInfo semaphoreInfo{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            vkCreateSemaphore(device, &semaphoreInfo, nullptr, &image.renderFinished);
        }
        qCInfo(lcVideoWindow).nospace() << "Viewer swapchain " << extent.width << "x"
                                        << extent.height << ", " << count << " images"
                                        << (shownPasses == &hdr ? ", HDR 10 bit" : "");
        tellScreen();
        return true;
    }

    bool createTarget(VkImage image, VkImageView* view, VkFramebuffer* framebuffer,
                      VkFormat format, VkRenderPass pass, VkExtent2D extent, QString* error) const {
        VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        viewInfo.image = image;
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = format;
        viewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkResult result = vkCreateImageView(device, &viewInfo, nullptr, view);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreateImageView", result);
            return false;
        }
        VkFramebufferCreateInfo framebufferInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        framebufferInfo.renderPass = pass;
        framebufferInfo.attachmentCount = 1;
        framebufferInfo.pAttachments = view;
        framebufferInfo.width = extent.width;
        framebufferInfo.height = extent.height;
        framebufferInfo.layers = 1;
        result = vkCreateFramebuffer(device, &framebufferInfo, nullptr, framebuffer);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreateFramebuffer", result);
            return false;
        }
        return true;
    }

    void releaseSwapchain() {
        waitForFrames();
        if (swapchain != VK_NULL_HANDLE) {
            // The fences say nothing of the presents, which still wait for the
            // semaphores destroyed here.
            context->waitGraphics();
        }
        for (SwapchainImage& image : images) {
            if (image.framebuffer != VK_NULL_HANDLE)
                vkDestroyFramebuffer(device, image.framebuffer, nullptr);
            if (image.view != VK_NULL_HANDLE) vkDestroyImageView(device, image.view, nullptr);
            if (image.renderFinished != VK_NULL_HANDLE)
                vkDestroySemaphore(device, image.renderFinished, nullptr);
        }
        images.clear();
        if (swapchain != VK_NULL_HANDLE) {
            vkDestroySwapchainKHR(device, swapchain, nullptr);
            swapchain = VK_NULL_HANDLE;
        }
    }

    void waitForFrames() {
        for (InFlight& frame : inFlight) {
            if (frame.fence != VK_NULL_HANDLE) {
                context->wait(frame.fence);
            }
            frame.frames = {};
            frame.lut.reset();
        }
    }

    // --- Rendering -----------------------------------------------------------

    // Writes `set` for the frame and LUT; false if there is nothing to draw.
    bool bind(VkDescriptorSet set, const GpuVideoFrame* frame, const GpuColorPipeline* lut) {
        if (!frame || !lut) {
            return false;
        }
        VkDescriptorImageInfo infos[2]{};
        infos[0].sampler = frame->linearFilter() ? linearSampler : nearestSampler;
        infos[0].imageView = frame->imageView();
        infos[0].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        infos[1].sampler = lut->sampler();
        infos[1].imageView = lut->imageView();
        infos[1].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        VkWriteDescriptorSet writes[2]{};
        for (std::uint32_t binding = 0; binding < 2; ++binding) {
            writes[binding].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[binding].dstSet = set;
            writes[binding].dstBinding = binding;
            writes[binding].descriptorCount = 1;
            writes[binding].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[binding].pImageInfo = &infos[binding];
        }
        vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);
        return true;
    }

    // `slot`: whose descriptor sets are free (in-flight slot or GrabSet).
    void record(VkCommandBuffer command, const Passes& passes, bool offscreen, VkFramebuffer framebuffer, int slot,
                const Shown& shown, const GpuColorPipeline* lut, VkExtent2D extent,
                const ChannelView& view, const ViewerTransform& transform, double ratio,
                VkDescriptorSet overlaySet) {
        VkClearValue clear{};
        const SignalMapping mapping = SignalMapping::between(lut ? lut->output() : VideoSignal(), lut ? lut->outputPeakNits() : VideoSignal::WhiteNits, passes.signal);
        const std::array<float, 3> surround = mapping.interfaceColor({0.105F, 0.114F, 0.129F});
        clear.color = {{surround[0], surround[1], surround[2], 1.0F}};
        DisplayPushConstants constants{};
        put(mapping, &constants);
        VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        begin.renderPass = offscreen ? passes.grab : passes.present;
        begin.framebuffer = framebuffer;
        begin.renderArea.extent = extent;
        begin.clearValueCount = 1;
        begin.pClearValues = &clear;
        vkCmdBeginRenderPass(command, &begin, VK_SUBPASS_CONTENTS_INLINE);
        const int areaWidth = static_cast<int>(extent.width) / (shown.split ? Sides : 1);
        for (int side = 0; side < (shown.split ? Sides : 1); ++side) {
            const GpuVideoFrame* frame = shown.frames[static_cast<std::size_t>(side)].get();
            const VkDescriptorSet set = sets[static_cast<std::size_t>(side)][static_cast<std::size_t>(slot)];
            if (!frame || frame->size().isEmpty() || !bind(set, frame, lut)) {
                continue;
            }
            // Letterbox (the frame's aspect ratio inside the target), zoom and
            // pan: ViewerTransform, the geometry the overlay handles use too.
            const int targetWidth = areaWidth;
            const int left = side * areaWidth;
            const int targetHeight = static_cast<int>(extent.height);
            const QRectF picture =
                ViewerMapping(shown.split ? ViewerTransform{} : transform, frame->shownSize(),
                              QSize(targetWidth, targetHeight), ratio)
                    .deviceRect()
                    .translated(left, 0);
            const float x = static_cast<float>(picture.x());
            const float y = static_cast<float>(picture.y());
            const VkViewport viewport{x, y, static_cast<float>(picture.width()),
                                      static_cast<float>(picture.height()), 0.0F, 1.0F};
            const QRect visible = picture.toAlignedRect().intersected(
                QRect(left, 0, targetWidth, targetHeight));
            const VkRect2D scissor{{visible.x(), visible.y()},
                                   {static_cast<std::uint32_t>(std::max(0, visible.width())),
                                    static_cast<std::uint32_t>(std::max(0, visible.height()))}};
            vkCmdSetViewport(command, 0, 1, &viewport);
            vkCmdSetScissor(command, 0, 1, &scissor);
            vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, passes.picture);
            vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0,
                                    1, &set, 0, nullptr);
            for (int stage = 0; stage < VulkanColorLut::StageCount; ++stage) {
                // Frames processed by the effect passes are already in the
                // working space: stage 0 is bypassed for them.
                const VulkanColorLut::StageParameters parameters =
                    !lut || (stage == 0 && frame->workingSpace())
                        ? VulkanColorLut::StageParameters{}
                        : lut->stage(stage);
                float* target = stage == 0 ? constants.toWorking : constants.toOutput;
                target[0] = parameters.mode;
                target[1] = parameters.minimum;
                target[2] = parameters.maximum;
                target[3] = parameters.size;
            }
            constants.view[0] = static_cast<std::int32_t>(view.channel);
            constants.view[1] = view.checkerboard ? 1 : 0;
            constants.view[2] = ChannelView::CheckerCellPixels;
            constants.viewport[0] = x;
            constants.viewport[1] = y;
            vkCmdPushConstants(command, pipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                               sizeof(constants), &constants);
            if (!visible.isEmpty()) {
                vkCmdDraw(command, 3, 1, 0, 0);
            }
        }
        if (overlaySet != VK_NULL_HANDLE) {
            // The overlay covers the whole target, 1:1 device pixels.
            const VkViewport full{0.0F, 0.0F, static_cast<float>(extent.width),
                                  static_cast<float>(extent.height), 0.0F, 1.0F};
            const VkRect2D all{{0, 0}, extent};
            vkCmdSetViewport(command, 0, 1, &full);
            vkCmdSetScissor(command, 0, 1, &all);
            vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, passes.overlay);
            vkCmdPushConstants(command, pipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                               sizeof(constants), &constants);
            vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0,
                                    1, &overlaySet, 0, nullptr);
            vkCmdDraw(command, 3, 1, 0, 0);
        }
        vkCmdEndRenderPass(command);
    }

    void render() {
        updatePending.store(false, std::memory_order_release);
        if (!window->isExposed() || !ensureResources()) {
            return;
        }
        InFlight& slot = inFlight[static_cast<std::size_t>(currentSlot)];
        context->wait(slot.fence);
        slot.frames = {};
        slot.lut.reset();

        std::uint32_t imageIndex = 0;
        VkResult result = vkAcquireNextImageKHR(device, swapchain, UINT64_MAX,
                                                slot.imageAvailable, VK_NULL_HANDLE,
                                                &imageIndex);
        if (result == VK_ERROR_OUT_OF_DATE_KHR) {
            swapchainDirty = true;
            requestUpdate();
            return;
        }
        if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
            fail(VulkanContext::vkFailure("vkAcquireNextImageKHR", result));
            return;
        }

        Shown shown = currentShown();
        std::shared_ptr<const GpuColorPipeline> lut = uploader->colorPipeline();

        VkCommandBuffer command = slot.commandBuffer;
        vkResetCommandBuffer(command, 0);
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(command, &begin);
        const VkDescriptorSet overlaySet =
            prepareOverlay(command, overlays[static_cast<std::size_t>(currentSlot)]);
        record(command, *shownPasses, false, images[imageIndex].framebuffer, currentSlot, shown, lut.get(),
               swapchainExtent, channelView(), viewTransform(), window->devicePixelRatio(),
               overlaySet);
        vkEndCommandBuffer(command);

        const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.waitSemaphoreCount = 1;
        submit.pWaitSemaphores = &slot.imageAvailable;
        submit.pWaitDstStageMask = &waitStage;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &command;
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &images[imageIndex].renderFinished;
        vkResetFences(device, 1, &slot.fence);
        result = context->submit(VulkanContext::Queue::Graphics, submit, slot.fence);
        if (result != VK_SUCCESS) {
            // Nothing will ever signal the reset fence: a signalled one in its
            // place, or closing the window would wait for it forever.
            vkDestroyFence(device, slot.fence, nullptr);
            VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
            if (vkCreateFence(device, &fenceInfo, nullptr, &slot.fence) != VK_SUCCESS) {
                slot.fence = VK_NULL_HANDLE;
            }
            fail(VulkanContext::vkFailure("vkQueueSubmit (viewer)", result));
            return;
        }
        slot.frames = std::move(shown.frames);
        slot.lut = std::move(lut);

        VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        present.waitSemaphoreCount = 1;
        present.pWaitSemaphores = &images[imageIndex].renderFinished;
        present.swapchainCount = 1;
        present.pSwapchains = &swapchain;
        present.pImageIndices = &imageIndex;
        result = context->present(present);
        if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR) {
            swapchainDirty = true;
            if (result == VK_ERROR_OUT_OF_DATE_KHR) {
                requestUpdate(); // the picture was not shown
            }
        } else if (result != VK_SUCCESS) {
            fail(VulkanContext::vkFailure("vkQueuePresentKHR", result));
            return;
        }
        currentSlot = (currentSlot + 1) % FramesInFlight;
        presented.fetch_add(1, std::memory_order_acq_rel);
    }

    QImage grabPicture(int maxWidth) {
        std::shared_ptr<const GpuVideoFrame> frame = currentFrame();
        std::shared_ptr<const GpuColorPipeline> lut = uploader->colorPipeline();
        if (!frame || frame->size().isEmpty() || maxWidth <= 0 || !ensureResources()) {
            return {};
        }
        // The same frame and LUT at the same width: the picture is unchanged.
        if (grabbed.frame.lock() == frame && grabbed.lut.lock() == lut &&
            grabbed.maxWidth == maxWidth && !grabbed.image.isNull()) {
            return grabbed.image;
        }
        // The frame's own aspect ratio: no letterbox in the picture.
        const QSize size = frame->size().width() > maxWidth
            ? QSize(maxWidth, std::max(1, frame->size().height() * maxWidth /
                                              frame->size().width()))
            : frame->size();
        const VkExtent2D extent{static_cast<std::uint32_t>(size.width()),
                                static_cast<std::uint32_t>(size.height())};
        QImage result = renderOffscreen({{frame, nullptr}, false}, lut, sdr, extent,
                                        ChannelView{ViewerChannel::Rgb, false}, false);
        if (!result.isNull()) {
            grabbed = {frame, lut, maxWidth, result};
        }
        return result;
    }

    // The window as the screen shows it (letterbox, channel view), at its
    // pixel size (tests).
    QImage grab() {
        if (!ensureResources()) {
            return {};
        }
        return renderOffscreen(currentShown(), uploader->colorPipeline(), *shownPasses, swapchainExtent,
                               channelView(), true);
    }

    // Renders `shown` like the screen into an offscreen image of `extent`
    // and reads it back (GUI thread, like render(), so the grab set is free).
    QImage renderOffscreen(const Shown& shown,
                           const std::shared_ptr<const GpuColorPipeline>& lut,
                           const Passes& passes, VkExtent2D extent, const ChannelView& channels,
                           bool asShown) {
        QString error;
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory imageMemory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
        VkBuffer readback = VK_NULL_HANDLE;
        VkDeviceMemory readbackMemory = VK_NULL_HANDLE;
        VkCommandBuffer command = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        QImage result;
        const VkDeviceSize bytes =
            static_cast<VkDeviceSize>(extent.width) * extent.height * 4;

        auto cleanup = [&] {
            if (fence != VK_NULL_HANDLE) vkDestroyFence(device, fence, nullptr);
            if (command != VK_NULL_HANDLE) vkFreeCommandBuffers(device, commandPool, 1, &command);
            if (framebuffer != VK_NULL_HANDLE) vkDestroyFramebuffer(device, framebuffer, nullptr);
            if (view != VK_NULL_HANDLE) vkDestroyImageView(device, view, nullptr);
            if (image != VK_NULL_HANDLE) vkDestroyImage(device, image, nullptr);
            if (imageMemory != VK_NULL_HANDLE) vkFreeMemory(device, imageMemory, nullptr);
            if (readback != VK_NULL_HANDLE) vkDestroyBuffer(device, readback, nullptr);
            if (readbackMemory != VK_NULL_HANDLE) vkFreeMemory(device, readbackMemory, nullptr);
        };

        VkImageCreateInfo imageInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        imageInfo.imageType = VK_IMAGE_TYPE_2D;
        imageInfo.format = passes.format.format;
        imageInfo.extent = {extent.width, extent.height, 1};
        imageInfo.mipLevels = 1;
        imageInfo.arrayLayers = 1;
        imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
        imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
        imageInfo.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkMemoryRequirements requirements{};
        VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        bool ok = vkCreateImage(device, &imageInfo, nullptr, &image) == VK_SUCCESS;
        if (ok) {
            vkGetImageMemoryRequirements(device, image, &requirements);
            allocation.allocationSize = requirements.size;
            allocation.memoryTypeIndex = context->findMemoryType(
                requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            ok = vkAllocateMemory(device, &allocation, nullptr, &imageMemory) == VK_SUCCESS &&
                 vkBindImageMemory(device, image, imageMemory, 0) == VK_SUCCESS &&
                 createTarget(image, &view, &framebuffer, passes.format.format, passes.grab, extent, &error);
        }
        VkBufferCreateInfo bufferInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bufferInfo.size = bytes;
        bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        ok = ok && vkCreateBuffer(device, &bufferInfo, nullptr, &readback) == VK_SUCCESS;
        if (ok) {
            vkGetBufferMemoryRequirements(device, readback, &requirements);
            allocation.allocationSize = requirements.size;
            allocation.memoryTypeIndex = context->findMemoryType(
                requirements.memoryTypeBits,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            ok = vkAllocateMemory(device, &allocation, nullptr, &readbackMemory) == VK_SUCCESS &&
                 vkBindBufferMemory(device, readback, readbackMemory, 0) == VK_SUCCESS;
        }
        VkCommandBufferAllocateInfo commandInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        commandInfo.commandPool = commandPool;
        commandInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        commandInfo.commandBufferCount = 1;
        VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        ok = ok && vkAllocateCommandBuffers(device, &commandInfo, &command) == VK_SUCCESS &&
             vkCreateFence(device, &fenceInfo, nullptr, &fence) == VK_SUCCESS;
        if (!ok) {
            cleanup();
            qCWarning(lcVideoWindow).noquote() << "Viewer grab failed" << error;
            return {};
        }

        // The grab set: free, as this runs on the GUI thread like render().
        waitForFrames();
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(command, &begin);
        // As shown (grab): zoom, pan and overlay; the picture alone otherwise.
        const VkDescriptorSet overlaySet =
            asShown ? prepareOverlay(command, overlays[GrabSet]) : VK_NULL_HANDLE;
        record(command, passes, true, framebuffer, GrabSet, shown, lut.get(), extent, channels,
               asShown ? viewTransform() : ViewerTransform{},
               asShown ? window->devicePixelRatio() : 1.0, overlaySet);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {extent.width, extent.height, 1};
        vkCmdCopyImageToBuffer(command, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1,
                               &copy);
        VkBufferMemoryBarrier toHost{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        toHost.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toHost.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toHost.buffer = readback;
        toHost.size = VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                             0, 0, nullptr, 1, &toHost, 0, nullptr);
        vkEndCommandBuffer(command);
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &command;
        if (context->submit(VulkanContext::Queue::Graphics, submit, fence) == VK_SUCCESS &&
            context->wait(fence) == VK_SUCCESS) {
            void* mapped = nullptr;
            if (vkMapMemory(device, readbackMemory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS) {
                // B8G8R8A8 in memory is ARGB32 on little-endian machines.
                const QImage::Format format = passes.format.format == VK_FORMAT_R8G8B8A8_UNORM             ? QImage::Format_RGBA8888
                                              : passes.format.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 ? QImage::Format_BGR30
                                              : passes.format.format == VK_FORMAT_A2R10G10B10_UNORM_PACK32 ? QImage::Format_RGB30
                                                                                                           : QImage::Format_ARGB32;
                result = QImage(static_cast<const uchar*>(mapped),
                                static_cast<int>(extent.width),
                                static_cast<int>(extent.height),
                                static_cast<qsizetype>(extent.width) * 4, format)
                             .copy();
                vkUnmapMemory(device, readbackMemory);
            }
        }
        cleanup();
        return result;
    }

    // --- Overlay (GUI thread) ---------------------------------------------------

    void destroyOverlay(OverlayTexture& texture) {
        if (texture.view != VK_NULL_HANDLE) vkDestroyImageView(device, texture.view, nullptr);
        if (texture.image != VK_NULL_HANDLE) vkDestroyImage(device, texture.image, nullptr);
        if (texture.memory != VK_NULL_HANDLE) vkFreeMemory(device, texture.memory, nullptr);
        if (texture.staging != VK_NULL_HANDLE) vkDestroyBuffer(device, texture.staging, nullptr);
        if (texture.stagingMemory != VK_NULL_HANDLE)
            vkFreeMemory(device, texture.stagingMemory, nullptr);
        const VkDescriptorSet set = texture.set;
        texture = OverlayTexture{};
        texture.set = set;
    }

    bool createOverlay(OverlayTexture& texture, const QSize& size) {
        destroyOverlay(texture);
        VkImageCreateInfo imageInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        imageInfo.imageType = VK_IMAGE_TYPE_2D;
        imageInfo.format = VK_FORMAT_B8G8R8A8_UNORM; // QImage ARGB32 in memory
        imageInfo.extent = {static_cast<std::uint32_t>(size.width()),
                            static_cast<std::uint32_t>(size.height()), 1};
        imageInfo.mipLevels = 1;
        imageInfo.arrayLayers = 1;
        imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
        imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
        imageInfo.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkMemoryRequirements requirements{};
        VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        bool ok = vkCreateImage(device, &imageInfo, nullptr, &texture.image) == VK_SUCCESS;
        if (ok) {
            vkGetImageMemoryRequirements(device, texture.image, &requirements);
            allocation.allocationSize = requirements.size;
            allocation.memoryTypeIndex = context->findMemoryType(
                requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            ok = vkAllocateMemory(device, &allocation, nullptr, &texture.memory) == VK_SUCCESS &&
                 vkBindImageMemory(device, texture.image, texture.memory, 0) == VK_SUCCESS;
        }
        if (ok) {
            VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            viewInfo.image = texture.image;
            viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
            viewInfo.format = VK_FORMAT_B8G8R8A8_UNORM;
            viewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            ok = vkCreateImageView(device, &viewInfo, nullptr, &texture.view) == VK_SUCCESS;
        }
        VkBufferCreateInfo bufferInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bufferInfo.size = static_cast<VkDeviceSize>(size.width()) * size.height() * 4;
        bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        ok = ok && vkCreateBuffer(device, &bufferInfo, nullptr, &texture.staging) == VK_SUCCESS;
        if (ok) {
            vkGetBufferMemoryRequirements(device, texture.staging, &requirements);
            allocation.allocationSize = requirements.size;
            allocation.memoryTypeIndex = context->findMemoryType(
                requirements.memoryTypeBits,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            ok = vkAllocateMemory(device, &allocation, nullptr, &texture.stagingMemory) ==
                     VK_SUCCESS &&
                 vkBindBufferMemory(device, texture.staging, texture.stagingMemory, 0) ==
                     VK_SUCCESS &&
                 vkMapMemory(device, texture.stagingMemory, 0, VK_WHOLE_SIZE, 0,
                             &texture.mapped) == VK_SUCCESS;
        }
        if (!ok) {
            destroyOverlay(texture);
            qCWarning(lcVideoWindow) << "Could not create the viewer overlay texture.";
            return false;
        }
        texture.size = size;
        VkDescriptorImageInfo info{nearestSampler, texture.view,
                                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet writes[2]{};
        for (std::uint32_t binding = 0; binding < 2; ++binding) {
            writes[binding].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[binding].dstSet = texture.set;
            writes[binding].dstBinding = binding;
            writes[binding].descriptorCount = 1;
            writes[binding].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[binding].pImageInfo = &info;
        }
        vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);
        return true;
    }

    // Records the upload of the current overlay into `texture` when it
    // changed (the texture's last use has completed: the caller waited for
    // its fence). Returns its set, or VK_NULL_HANDLE without an overlay.
    VkDescriptorSet prepareOverlay(VkCommandBuffer command, OverlayTexture& texture) {
        if (overlayImage.isNull()) {
            return VK_NULL_HANDLE;
        }
        if (texture.serial == overlaySerial && texture.image != VK_NULL_HANDLE) {
            return texture.set;
        }
        if (texture.size != overlayImage.size() || texture.image == VK_NULL_HANDLE) {
            if (!createOverlay(texture, overlayImage.size())) {
                return VK_NULL_HANDLE;
            }
        }
        const qsizetype rowBytes = static_cast<qsizetype>(overlayImage.width()) * 4;
        for (int row = 0; row < overlayImage.height(); ++row) {
            std::memcpy(static_cast<char*>(texture.mapped) + rowBytes * row,
                        overlayImage.constScanLine(row), static_cast<std::size_t>(rowBytes));
        }
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = texture.image;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                             &barrier);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {static_cast<std::uint32_t>(texture.size.width()),
                            static_cast<std::uint32_t>(texture.size.height()), 1};
        vkCmdCopyBufferToImage(command, texture.staging, texture.image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                             &barrier);
        texture.serial = overlaySerial;
        return texture.set;
    }

    // --- State shared with other threads ------------------------------------

    std::shared_ptr<const GpuVideoFrame> currentFrame() const { return currentShown().frames[0]; }

    Shown currentShown() const {
        QMutexLocker locker(&mutex);
        return shown;
    }

    void requestUpdate() {
        if (updatePending.exchange(true, std::memory_order_acq_rel)) {
            return;
        }
        if (QThread::currentThread() == window->thread()) {
            window->requestUpdate();
            return;
        }
        QPointer<VulkanVideoWindow> guarded(window);
        QMetaObject::invokeMethod(
            window, [guarded] { if (guarded) guarded->requestUpdate(); },
            Qt::QueuedConnection);
    }

    void fail(const QString& message) {
        if (failed) {
            return;
        }
        failed = true;
        qCWarning(lcVideoWindow).noquote() << "Vulkan viewer failed:" << message;
        if (failureHandler) {
            failureHandler(message);
        }
    }

    VulkanVideoWindow* window;
    std::shared_ptr<VulkanFrameUploader> uploader;
    std::shared_ptr<VulkanContext> context;
    VkDevice device;

    VkSurfaceKHR surface = VK_NULL_HANDLE;
    Passes sdr;
    Passes hdr;                   // its format is undefined where the surface has none
    Passes* shownPasses = &sdr;   // those of the swapchain
    ScreenLight screen;
    bool askScreen = true;
    float shownPeakNits = 0.0F;
    // Last picture of grabPicture() (GUI thread).
    struct Grabbed {
        std::weak_ptr<const GpuVideoFrame> frame;
        std::weak_ptr<const GpuColorPipeline> lut;
        int maxWidth = 0;
        QImage image;
    } grabbed;
    VulkanScopeMeter scopes{context};
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    VkPresentModeKHR presentMode = VK_PRESENT_MODE_FIFO_KHR;
    // setOverlay(): premultiplied ARGB, device px; per-slot textures + grab.
    QImage overlayImage;
    quint64 overlaySerial = 0;
    std::array<OverlayTexture, FramesInFlight + 1> overlays{};
    VkSampler linearSampler = VK_NULL_HANDLE;
    VkSampler nearestSampler = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
    // Per side of the window, per slot.
    std::array<std::array<VkDescriptorSet, FramesInFlight + 1>, Sides> sets{};
    VkCommandPool commandPool = VK_NULL_HANDLE;
    std::array<InFlight, FramesInFlight> inFlight;
    int currentSlot = 0;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkExtent2D swapchainExtent{};
    std::vector<SwapchainImage> images;
    bool swapchainDirty = false;
    bool failed = false;

    FailureHandler failureHandler;              // GUI thread
    std::function<void()> firstExposeHandler;   // GUI thread
    bool firstExposeSeen = false;               // GUI thread

    mutable QMutex mutex;
    Shown shown;                                // guarded by mutex
    ChannelView view;                           // guarded by mutex
    ViewerTransform transform;                  // guarded by mutex

    ViewerTransform viewTransform() const {
        QMutexLocker locker(&mutex);
        return transform;
    }

    ChannelView channelView() const {
        QMutexLocker locker(&mutex);
        return view;
    }
    std::atomic<bool> updatePending{false};
    std::atomic<quint64> presented{0};
};

VulkanVideoWindow::VulkanVideoWindow(std::shared_ptr<VulkanFrameUploader> uploader)
    : impl_(std::make_unique<Impl>(this, std::move(uploader))) {
    setSurfaceType(QSurface::VulkanSurface);
    setVulkanInstance(impl_->context->instance());
    connect(this, &QWindow::screenChanged, this, [this] {
        impl_->askScreen = true;
        impl_->requestUpdate();
    });
}

VulkanVideoWindow::~VulkanVideoWindow() = default;

void VulkanVideoWindow::showFrame(std::shared_ptr<const GpuVideoFrame> frame) {
    {
        QMutexLocker locker(&impl_->mutex);
        impl_->shown = {{std::move(frame), nullptr}, false};
    }
    impl_->requestUpdate();
}

void VulkanVideoWindow::showSplitFrame(int side, std::shared_ptr<const GpuVideoFrame> frame) {
    {
        QMutexLocker locker(&impl_->mutex);
        impl_->shown.split = true;
        impl_->shown.frames[static_cast<std::size_t>(side)] = std::move(frame);
    }
    impl_->requestUpdate();
}

std::shared_ptr<const GpuVideoFrame> VulkanVideoWindow::currentFrame() const {
    return impl_->currentFrame();
}

void VulkanVideoWindow::setChannelView(const ChannelView& view) {
    {
        QMutexLocker locker(&impl_->mutex);
        if (impl_->view == view) {
            return;
        }
        impl_->view = view;
    }
    impl_->requestUpdate();
}

ChannelView VulkanVideoWindow::channelView() const {
    return impl_->channelView();
}

void VulkanVideoWindow::setViewTransform(const ViewerTransform& transform) {
    {
        QMutexLocker locker(&impl_->mutex);
        if (impl_->transform == transform) {
            return;
        }
        impl_->transform = transform;
    }
    impl_->requestUpdate();
}

ViewerTransform VulkanVideoWindow::viewTransform() const {
    return impl_->viewTransform();
}

QImage VulkanVideoWindow::setOverlay(QImage overlay) {
    if (overlay.isNull() && impl_->overlayImage.isNull()) {
        return {};
    }
    overlay.convertTo(QImage::Format_ARGB32_Premultiplied);
    std::swap(impl_->overlayImage, overlay);
    ++impl_->overlaySerial;
    impl_->requestUpdate();
    return overlay;
}

void VulkanVideoWindow::scheduleRepaint() {
    impl_->requestUpdate();
}

void VulkanVideoWindow::setFailureHandler(FailureHandler handler) {
    impl_->failureHandler = std::move(handler);
}

void VulkanVideoWindow::setFirstExposeHandler(std::function<void()> handler) {
    impl_->firstExposeHandler = std::move(handler);
}

bool VulkanVideoWindow::showsHdr() const {
    return isValid() && impl_->shownPasses == &impl_->hdr;
}

bool VulkanVideoWindow::isValid() const {
    return !impl_->failed && impl_->swapchain != VK_NULL_HANDLE;
}

quint64 VulkanVideoWindow::presentedFrames() const {
    return impl_->presented.load(std::memory_order_acquire);
}

QImage VulkanVideoWindow::grab() {
    return impl_->grab();
}

QImage VulkanVideoWindow::grabPicture(int maxWidth) {
    return impl_->grabPicture(maxWidth);
}

std::optional<VideoScopes> VulkanVideoWindow::measureScopes(const ScopeRequest& request) {
    const std::shared_ptr<const GpuVideoFrame> frame = impl_->currentFrame();
    std::optional<VideoScopes> result = impl_->scopes.poll(frame, impl_->uploader->colorPipeline(), request);
    return frame ? std::move(result) : VideoScopes();
}

void VulkanVideoWindow::exposeEvent(QExposeEvent*) {
    if (!isExposed()) {
        return;
    }
    impl_->askScreen = true;
    if (!impl_->firstExposeSeen) {
        impl_->firstExposeSeen = true;
        if (impl_->firstExposeHandler) {
            impl_->firstExposeHandler();
        }
    }
    impl_->render();
}

void VulkanVideoWindow::resizeEvent(QResizeEvent*) {
    impl_->swapchainDirty = true;
    impl_->askScreen = true; // HDR may have been switched on or off
    if (isExposed()) {
        impl_->requestUpdate();
    }
}

bool VulkanVideoWindow::event(QEvent* event) {
    switch (event->type()) {
    case QEvent::UpdateRequest:
        impl_->render();
        return true;
    case QEvent::DevicePixelRatioChange:
        // Moved to a screen of another density: the same size in points, but
        // another one in pixels, so no resize event comes.
        impl_->swapchainDirty = true;
        impl_->requestUpdate();
        break;
    case QEvent::PlatformSurface:
        // The swapchain must go before Qt destroys the VkSurfaceKHR.
        if (static_cast<QPlatformSurfaceEvent*>(event)->surfaceEventType() ==
            QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed) {
            impl_->releaseSwapchain();
            impl_->surface = VK_NULL_HANDLE;
        }
        break;
    default:
        break;
    }
    return QWindow::event(event);
}
