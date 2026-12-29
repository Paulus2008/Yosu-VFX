#include "VulkanFrameUploader.h"

#include "VideoConvertSetup.h"

#include "backend/RenderCore/Color/VulkanColorLut.h"
#include "backend/RenderCore/Device/GpuTimer.h"
#include "backend/RenderCore/Frames/DeviceImageVulkan.h"
#include "backend/RenderCore/Frames/VideoFrameProcessing.h"
#include "backend/RenderCore/Effects/VulkanEffectProcessor.h"
#include "backend/RenderCore/Frames/VulkanHostFramePool.h"
#include "backend/RenderCore/Display/VulkanVideoSettings.h"

#include <QElapsedTimer>
#include <QLoggingCategory>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <limits>
#include <map>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace {

Q_LOGGING_CATEGORY(lcUpload, "fx.video.upload")

constexpr int SlotCount = 3;
constexpr std::size_t CacheCapacity = 16;
constexpr int PushConstantInts = VideoConvert::PushConstantInts;
// A glow pyramid alone needs about ten sizes per frame in flight.
constexpr std::size_t MaximumFreeImages = 48;
constexpr VkDeviceSize MaximumFreeBytes = VkDeviceSize{800} * 1024 * 1024;

VkFormat formatFor(VulkanWorkingPrecision precision) {
    switch (precision) {
    case VulkanWorkingPrecision::Rgba16F: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case VulkanWorkingPrecision::Rgba32F: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case VulkanWorkingPrecision::Rgba8: break;
    }
    return VK_FORMAT_R8G8B8A8_UNORM;
}

QString shaderVariant(const char* baseName, VulkanWorkingPrecision precision) {
    const QString base = QString::fromLatin1(baseName);
    switch (precision) {
    case VulkanWorkingPrecision::Rgba16F: return base + QStringLiteral(".rgba16f.comp.spv");
    case VulkanWorkingPrecision::Rgba32F: return base + QStringLiteral(".rgba32f.comp.spv");
    case VulkanWorkingPrecision::Rgba8: break;
    }
    return base + QStringLiteral(".comp.spv");
}

const char* precisionName(VulkanWorkingPrecision precision) {
    switch (precision) {
    case VulkanWorkingPrecision::Rgba16F: return "RGBA16F";
    case VulkanWorkingPrecision::Rgba32F: return "RGBA32F";
    case VulkanWorkingPrecision::Rgba8: break;
    }
    return "RGBA8";
}

std::mutex sharedMutex;
std::weak_ptr<VulkanFrameUploader> sharedUploader;

} // namespace

// --- Converted images ------------------------------------------------------

// Recycles converted images by size and format (the conversion format and
// the float format of effect results). Shared with every live
// GpuVideoFrame, so images released on any thread find their way back.
struct ImagePool {
    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        QSize size;
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkDeviceSize bytes = 0;
    };

    std::shared_ptr<VulkanContext> context;
    std::mutex mutex;
    VkFormat currentFormat = VK_FORMAT_UNDEFINED;
    VkFormat effectFormat = VK_FORMAT_UNDEFINED;
    std::vector<Image> freeImages;

    void destroy(Image& image) {
        VkDevice device = context->device();
        if (image.view != VK_NULL_HANDLE) vkDestroyImageView(device, image.view, nullptr);
        if (image.image != VK_NULL_HANDLE) vkDestroyImage(device, image.image, nullptr);
        if (image.memory != VK_NULL_HANDLE) vkFreeMemory(device, image.memory, nullptr);
        image = {};
    }

    void release(Image image) {
        std::lock_guard<std::mutex> lock(mutex);
        if (image.format != currentFormat && image.format != effectFormat) {
            destroy(image);
            return;
        }
        // The longest unused images (sizes no longer needed) go first.
        freeImages.push_back(image);
        VkDeviceSize bytes = 0;
        for (const Image& entry : freeImages) {
            bytes += entry.bytes;
        }
        while (freeImages.size() > MaximumFreeImages ||
               (bytes > MaximumFreeBytes && freeImages.size() > 1)) {
            bytes -= freeImages.front().bytes;
            destroy(freeImages.front());
            freeImages.erase(freeImages.begin());
        }
    }

    void setFormats(VkFormat format, VkFormat effects) {
        std::lock_guard<std::mutex> lock(mutex);
        currentFormat = format;
        effectFormat = effects;
        for (Image& image : freeImages) {
            destroy(image);
        }
        freeImages.clear();
    }

    // Device memory for the images of one frame: what is free, with a
    // reserve for the driver, and what the pool would give back.
    std::uint64_t available() {
        std::uint64_t free = context->availableDeviceMemory();
        std::lock_guard<std::mutex> lock(mutex);
        for (const Image& image : freeImages) {
            free += image.bytes;
        }
        return free - free / 8;
    }

    bool acquire(const QSize& size, VkFormat format, Image* output, QString* error) {
        const std::uint32_t limit = context->limits().maxImageDimension2D;
        if (static_cast<std::uint32_t>(std::max(size.width(), size.height())) > limit) {
            *error = QStringLiteral("The picture (%1 x %2) exceeds the Vulkan image limit of %3 pixels.")
                         .arg(size.width()).arg(size.height()).arg(limit);
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            auto match = std::find_if(freeImages.begin(), freeImages.end(),
                                      [&](const Image& image) {
                                          return image.size == size &&
                                                 image.format == format;
                                      });
            if (match != freeImages.end()) {
                *output = *match;
                freeImages.erase(match);
                return true;
            }
        }
        Image image;
        image.size = size;
        image.format = format;
        VkDevice device = context->device();
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = image.format;
        info.extent = {static_cast<std::uint32_t>(size.width()),
                       static_cast<std::uint32_t>(size.height()), 1};
        info.mipLevels = 1;
        info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_OPTIMAL;
        info.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkResult result = vkCreateImage(device, &info, nullptr, &image.image);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreateImage", result);
            return false;
        }
        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(device, image.image, &requirements);
        VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocation.allocationSize = requirements.size;
        image.bytes = requirements.size;
        allocation.memoryTypeIndex = context->findMemoryType(
            requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (allocation.memoryTypeIndex == std::numeric_limits<std::uint32_t>::max()) {
            destroy(image);
            *error = QStringLiteral("No device-local memory for a video frame.");
            return false;
        }
        result = vkAllocateMemory(device, &allocation, nullptr, &image.memory);
        if (result != VK_SUCCESS) {
            // Out of memory: without the images kept for later frames.
            std::lock_guard<std::mutex> lock(mutex);
            for (Image& kept : freeImages) {
                destroy(kept);
            }
            freeImages.clear();
            result = vkAllocateMemory(device, &allocation, nullptr, &image.memory);
        }
        if (result != VK_SUCCESS) {
            destroy(image);
            *error = VulkanContext::vkFailure("vkAllocateMemory", result);
            return false;
        }
        vkBindImageMemory(device, image.image, image.memory, 0);
        VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        viewInfo.image = image.image;
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = image.format;
        viewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        result = vkCreateImageView(device, &viewInfo, nullptr, &image.view);
        if (result != VK_SUCCESS) {
            destroy(image);
            *error = VulkanContext::vkFailure("vkCreateImageView", result);
            return false;
        }
        *output = image;
        return true;
    }
};

struct GpuVideoFrame::Resources {
    std::shared_ptr<ImagePool> pool;
    ImagePool::Image image;
    bool linearFilter = true;
    bool workingSpace = false;
    QSize shownSize;
    const VideoFrameDescriptor* source = nullptr;
};

GpuVideoFrame::GpuVideoFrame(std::unique_ptr<Resources> resources)
    : resources_(std::move(resources)) {}

GpuVideoFrame::~GpuVideoFrame() {
    if (resources_ && resources_->pool) {
        resources_->pool->release(resources_->image);
    }
}

VkImageView GpuVideoFrame::imageView() const noexcept { return resources_->image.view; }
QSize GpuVideoFrame::size() const noexcept { return resources_->image.size; }
QSize GpuVideoFrame::shownSize() const noexcept { return resources_->shownSize; }
bool GpuVideoFrame::linearFilter() const noexcept { return resources_->linearFilter; }
bool GpuVideoFrame::workingSpace() const noexcept { return resources_->workingSpace; }
const VideoFrameDescriptor* GpuVideoFrame::source() const noexcept {
    return resources_->source;
}

QImage GpuVideoFrame::readback(QString* error) const {
    const ImagePool::Image& image = resources_->image;
    if (image.format != VK_FORMAT_R32G32B32A32_SFLOAT) {
        *error = QStringLiteral("The frame is not RGBA32F.");
        return {};
    }
    const VulkanContext& context = *resources_->pool->context;
    const VkDevice device = context.device();
    const VkDeviceSize bytes = VkDeviceSize{16} * static_cast<VkDeviceSize>(image.size.width()) * static_cast<VkDeviceSize>(image.size.height());
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    void* mapped = nullptr;
    const auto done = [&](const char* step, VkResult result) {
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure(step, result);
        }
        return result == VK_SUCCESS;
    };
    const auto copy = [&] {
        VkBufferCreateInfo bufferInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bufferInfo.size = bytes;
        bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (!done("vkCreateBuffer", vkCreateBuffer(device, &bufferInfo, nullptr, &buffer))) {
            return false;
        }
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(device, buffer, &requirements);
        VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = context.findMemoryType(
            requirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (!done("vkAllocateMemory", vkAllocateMemory(device, &allocation, nullptr, &memory)) ||
            !done("vkBindBufferMemory", vkBindBufferMemory(device, buffer, memory, 0)) ||
            !done("vkMapMemory", vkMapMemory(device, memory, 0, bytes, 0, &mapped))) {
            return false;
        }
        VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        poolInfo.queueFamilyIndex = context.queueFamily();
        VkCommandBufferAllocateInfo commandInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        commandInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        commandInfo.commandBufferCount = 1;
        VkCommandBuffer command = VK_NULL_HANDLE;
        if (!done("vkCreateCommandPool", vkCreateCommandPool(device, &poolInfo, nullptr, &pool))) {
            return false;
        }
        commandInfo.commandPool = pool;
        if (!done("vkAllocateCommandBuffers", vkAllocateCommandBuffers(device, &commandInfo, &command))) {
            return false;
        }
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(command, &begin);
        // A viewer may be sampling it: the layout stays.
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image.image;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        barrier.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                             nullptr, 1, &barrier);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {static_cast<std::uint32_t>(image.size.width()), static_cast<std::uint32_t>(image.size.height()), 1};
        vkCmdCopyImageToBuffer(command, image.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &region);
        std::swap(barrier.oldLayout, barrier.newLayout);
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                             nullptr, 1, &barrier);
        vkEndCommandBuffer(command);
        VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VkSubmitInfo submitInfo{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submitInfo.commandBufferCount = 1;
        submitInfo.pCommandBuffers = &command;
        return done("vkCreateFence", vkCreateFence(device, &fenceInfo, nullptr, &fence)) &&
               done("vkQueueSubmit (readback)",
                    resources_->pool->context->submit(VulkanContext::Queue::Upload, submitInfo, fence)) &&
               done("vkWaitForFences", resources_->pool->context->wait(fence));
    };
    QImage pixels;
    if (copy()) {
        pixels = QImage(image.size, QImage::Format_RGBA32FPx4);
        const std::size_t row = static_cast<std::size_t>(image.size.width()) * 16;
        for (int y = 0; y < pixels.height(); ++y) {
            std::memcpy(pixels.scanLine(y), static_cast<const char*>(mapped) + row * static_cast<std::size_t>(y), row);
        }
    }
    if (fence != VK_NULL_HANDLE) vkDestroyFence(device, fence, nullptr);
    if (pool != VK_NULL_HANDLE) vkDestroyCommandPool(device, pool, nullptr);
    if (buffer != VK_NULL_HANDLE) vkDestroyBuffer(device, buffer, nullptr);
    if (memory != VK_NULL_HANDLE) vkFreeMemory(device, memory, nullptr);
    return pixels;
}

struct GpuColorPipeline::Resources {
    std::shared_ptr<VulkanContext> context;
    VulkanColorLut lut;
    VideoSignal output;
    float outputPeakNits = VideoSignal::WhiteNits;
};

GpuColorPipeline::GpuColorPipeline(std::unique_ptr<Resources> resources)
    : resources_(std::move(resources)) {}
GpuColorPipeline::~GpuColorPipeline() = default;
VkImageView GpuColorPipeline::imageView() const noexcept { return resources_->lut.imageView(); }
VkSampler GpuColorPipeline::sampler() const noexcept { return resources_->lut.sampler(); }
VulkanColorLut::StageParameters GpuColorPipeline::stage(int index) const noexcept {
    return resources_->lut.stage(index);
}
const VideoSignal& GpuColorPipeline::output() const noexcept { return resources_->output; }
float GpuColorPipeline::outputPeakNits() const noexcept { return resources_->outputPeakNits; }

// --- Worker ----------------------------------------------------------------

class VulkanFrameUploader::Impl final {
public:
    struct Waiter {
        int requester = 0;
        FrameReady ready;
    };

    struct Job {
        std::shared_ptr<const VideoFrameDescriptor> frame;
        std::vector<Waiter> waiters;
        bool started = false;
    };

    struct Staging {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        void* mapped = nullptr;
        VkDeviceSize capacity = 0;
        bool coherent = false;
    };

    struct Slot {
        VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
        Staging staging;
        // Conversion of the cross-dissolve partner (VideoFrameProcessing).
        VkDescriptorSet secondarySet = VK_NULL_HANDLE;
        Staging secondaryStaging;
        // Conversions of media node pictures (VideoFrameProcessing), grown
        // on demand; sets from mediaPools.
        struct Conversion {
            VkDescriptorSet set = VK_NULL_HANDLE;
            Staging staging;
        };
        std::vector<Conversion> mediaConversions;
        // Set while the GPU works on it, and only under `mutex`: requests of the
        // same frame join it.
        std::shared_ptr<Job> job;
        std::shared_ptr<GpuVideoFrame> output;
        // Effect passes: descriptor sets / parameters, the LUT they sample
        // and the intermediate images, all kept until the fence signals.
        std::unique_ptr<VulkanEffectProcessor::Frame> effectFrame;
        std::shared_ptr<const GpuColorPipeline> effectLut;
        std::vector<ImagePool::Image> scratch;
        quint64 processingKey = 0;
        bool busy = false;
        quint64 order = 0;
    };

    struct CacheEntry {
        std::weak_ptr<const VideoFrameDescriptor> key;
        std::weak_ptr<const GpuVideoFrame> frame;
        // Effect/LUT state the frame was processed with (0 = no effects).
        quint64 processingKey = 0;
    };

    Impl(std::shared_ptr<VulkanContext> context, std::shared_ptr<VulkanHostFramePool> memory)
        : context(std::move(context)),
          images(std::make_shared<ImagePool>()) {
        images->context = this->context;
        hostPool = memory ? std::move(memory) : std::make_shared<VulkanHostFramePool>(this->context);
    }

    ~Impl() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopping = true;
        }
        condition.notify_all();
        if (worker.joinable()) {
            worker.join();
        }
        VkDevice device = context->device();
        for (Slot& slot : ring) {
            if (slot.fence != VK_NULL_HANDLE) vkDestroyFence(device, slot.fence, nullptr);
            destroyStaging(slot.staging);
            destroyStaging(slot.secondaryStaging);
            for (Slot::Conversion& conversion : slot.mediaConversions) {
                destroyStaging(conversion.staging);
            }
        }
        for (VkDescriptorPool pool : mediaPools) {
            vkDestroyDescriptorPool(device, pool, nullptr);
        }
        destroyPipelines();
        gpuTimer.destroy();
        if (commandPool != VK_NULL_HANDLE) vkDestroyCommandPool(device, commandPool, nullptr);
        if (descriptorPool != VK_NULL_HANDLE)
            vkDestroyDescriptorPool(device, descriptorPool, nullptr);
        if (pipelineLayout != VK_NULL_HANDLE)
            vkDestroyPipelineLayout(device, pipelineLayout, nullptr);
        if (setLayout != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
        effectProcessor.reset();
        images->setFormats(VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED);
    }

    bool initialize(QString* error) {
        VkDevice device = context->device();
        VkDescriptorSetLayoutBinding bindings[2]{};
        bindings[0].binding = 0;
        bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[0].descriptorCount = 1;
        bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        bindings[1].binding = 1;
        bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        bindings[1].descriptorCount = 1;
        bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        VkDescriptorSetLayoutCreateInfo layoutInfo{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        layoutInfo.bindingCount = 2;
        layoutInfo.pBindings = bindings;
        VkResult result = vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &setLayout);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreateDescriptorSetLayout", result);
            return false;
        }
        VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0,
                                 PushConstantInts * sizeof(int)};
        VkPipelineLayoutCreateInfo pipelineLayoutInfo{
            VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pipelineLayoutInfo.setLayoutCount = 1;
        pipelineLayoutInfo.pSetLayouts = &setLayout;
        pipelineLayoutInfo.pushConstantRangeCount = 1;
        pipelineLayoutInfo.pPushConstantRanges = &push;
        result = vkCreatePipelineLayout(device, &pipelineLayoutInfo, nullptr, &pipelineLayout);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreatePipelineLayout", result);
            return false;
        }
        const VkDescriptorPoolSize sizes[] = {
            {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 * SlotCount},
            {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2 * SlotCount}};
        VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        poolInfo.maxSets = 2 * SlotCount;
        poolInfo.poolSizeCount = 2;
        poolInfo.pPoolSizes = sizes;
        result = vkCreateDescriptorPool(device, &poolInfo, nullptr, &descriptorPool);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreateDescriptorPool", result);
            return false;
        }
        VkCommandPoolCreateInfo commandPoolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        commandPoolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        commandPoolInfo.queueFamilyIndex = context->queueFamily();
        result = vkCreateCommandPool(device, &commandPoolInfo, nullptr, &commandPool);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreateCommandPool", result);
            return false;
        }
        for (Slot& slot : ring) {
            VkDescriptorSetAllocateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            setInfo.descriptorPool = descriptorPool;
            setInfo.descriptorSetCount = 1;
            setInfo.pSetLayouts = &setLayout;
            VkCommandBufferAllocateInfo commandInfo{
                VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            commandInfo.commandPool = commandPool;
            commandInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            commandInfo.commandBufferCount = 1;
            VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            if (vkAllocateDescriptorSets(device, &setInfo, &slot.set) != VK_SUCCESS ||
                vkAllocateDescriptorSets(device, &setInfo, &slot.secondarySet) != VK_SUCCESS ||
                vkAllocateCommandBuffers(device, &commandInfo, &slot.commandBuffer) !=
                    VK_SUCCESS ||
                vkCreateFence(device, &fenceInfo, nullptr, &slot.fence) != VK_SUCCESS) {
                *error = QStringLiteral("Could not allocate the upload ring.");
                return false;
            }
        }
        gpuTimer.create(*context, SlotCount);
        if (!selectPrecision(VulkanVideoSettings::workingPrecision(), error)) {
            return false;
        }
        // Effects are optional: without the processor the viewer still works
        // and reports the failure once effects are requested.
        QString effectError;
        effectProcessor = VulkanEffectProcessor::create(context, &effectError);
        for (Slot& slot : ring) {
            if (effectProcessor && !(slot.effectFrame = effectProcessor->createFrame(&effectError))) {
                effectProcessor.reset();
            }
        }
        if (!effectProcessor) {
            effectUnavailable = effectError;
            qCWarning(lcUpload).noquote() << "GPU effects unavailable:" << effectError;
        }
        worker = std::thread([this] { run(); });
        return true;
    }

    // --- Requests (any thread) ---------------------------------------------

    void request(int requester, std::shared_ptr<const VideoFrameDescriptor> frame,
                 FrameReady ready) {
        if (!frame || !ready) {
            return;
        }
        std::shared_ptr<const GpuVideoFrame> cached;
        quint64 key = currentProcessingKey();
        if (frame->processing) {
            quint64 lut = 0;
            VulkanVideoSettings::colorPipeline(&lut);
            key = processingKeyFor(*frame, key, lut);
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            for (const CacheEntry& entry : cache) {
                if (entry.key.lock() == frame && entry.processingKey == key) {
                    cached = entry.frame.lock();
                    break;
                }
            }
            if (cached) {
                ++stats.sharedRequests;
            } else {
                dropPendingRequest(requester);
                auto existing = std::find_if(jobs.begin(), jobs.end(),
                                             [&](const std::shared_ptr<Job>& job) {
                                                 return job->frame == frame;
                                             });
                std::shared_ptr<Job> job;
                if (existing != jobs.end()) {
                    job = *existing;
                } else {
                    for (Slot& slot : ring) {
                        // With the LUT and the effects of now, not those of before.
                        if (slot.job && slot.job->frame == frame && slot.processingKey == key) {
                            job = slot.job;
                        }
                    }
                }
                if (!job) {
                    job = std::make_shared<Job>();
                    job->frame = std::move(frame);
                    jobs.push_back(job);
                } else {
                    ++stats.sharedRequests;
                }
                job->waiters.push_back({requester, std::move(ready)});
            }
        }
        if (cached) {
            ready(cached);
        } else {
            condition.notify_one();
        }
    }

    // Removes the requester from jobs that have not started; jobs nobody
    // waits for any more are dropped. Caller holds `mutex`.
    void dropPendingRequest(int requester) {
        for (auto it = jobs.begin(); it != jobs.end();) {
            auto& waiters = (*it)->waiters;
            const auto before = waiters.size();
            waiters.erase(std::remove_if(waiters.begin(), waiters.end(),
                                         [requester](const Waiter& waiter) {
                                             return waiter.requester == requester;
                                         }),
                          waiters.end());
            if (waiters.size() != before) {
                ++stats.replacedRequests;
            }
            it = waiters.empty() ? jobs.erase(it) : it + 1;
        }
    }

    // --- Worker thread -----------------------------------------------------

    void run() {
        while (true) {
            std::shared_ptr<Job> job;
            {
                std::unique_lock<std::mutex> lock(mutex);
                const bool waitingForGpu = std::any_of(
                    ring.begin(), ring.end(), [](const Slot& slot) { return slot.busy; });
                if (!waitingForGpu) {
                    // Wake regularly so a new display LUT is uploaded even
                    // without frames.
                    condition.wait_for(lock, std::chrono::milliseconds(100), [this] {
                        return stopping || !jobs.empty();
                    });
                }
                if (stopping) {
                    break;
                }
                if (!jobs.empty()) {
                    job = jobs.front();
                    jobs.pop_front();
                    job->started = true;
                }
            }
            applySettings();
            if (job) {
                Slot* slot = freeSlot();
                if (!slot) {
                    retire(true);
                    slot = freeSlot();
                }
                submit(*slot, std::move(job));
            } else {
                retire(true);
            }
            retire(false);
        }
        while (std::any_of(ring.begin(), ring.end(),
                           [](const Slot& slot) { return slot.busy; })) {
            retire(true);
        }
    }

    Slot* freeSlot() {
        for (Slot& slot : ring) {
            if (!slot.busy) {
                return &slot;
            }
        }
        return nullptr;
    }

    // Publishes finished conversions. With `wait`, blocks for the oldest one.
    void retire(bool wait) {
        Slot* oldest = nullptr;
        for (Slot& slot : ring) {
            if (slot.busy && (!oldest || slot.order < oldest->order)) {
                oldest = &slot;
            }
        }
        if (wait && oldest) {
            context->wait(oldest->fence);
        }
        for (Slot& slot : ring) {
            const VkResult state = slot.busy ? context->status(slot.fence) : VK_NOT_READY;
            if (state == VK_NOT_READY) {
                continue;
            }
            if (state != VK_SUCCESS) { // the driver crashed: what is in it is worth nothing
                slot.output.reset();
                fail(VulkanContext::vkFailure("upload", state));
            }
            gpuTimer.collect(static_cast<std::uint32_t>(&slot - ring.data()), Probe::GpuUpload);
            std::shared_ptr<Job> job;
            std::shared_ptr<const GpuVideoFrame> output = std::move(slot.output);
            {
                std::lock_guard<std::mutex> lock(mutex);
                cache.erase(std::remove_if(cache.begin(), cache.end(),
                                           [](const CacheEntry& entry) {
                                               return entry.key.expired() ||
                                                      entry.frame.expired();
                                           }),
                            cache.end());
                if (output) {
                    cache.push_back({slot.job->frame, output, slot.processingKey});
                    if (cache.size() > CacheCapacity) {
                        cache.erase(cache.begin());
                    }
                }
                job = std::move(slot.job); // nobody joins it from here on
            }
            const std::vector<Waiter> waiters = std::move(job->waiters);
            // Frees decoder memory (and pool blocks) as soon as possible.
            job.reset();
            for (const ImagePool::Image& image : slot.scratch) {
                images->release(image);
            }
            slot.scratch.clear();
            slot.effectLut.reset();
            slot.busy = false;
            if (output) {
                for (const Waiter& waiter : waiters) {
                    waiter.ready(output);
                }
            }
        }
    }

    // Records the YUV/RGBA -> RGBA conversion of `frame` into `image` (left
    // in GENERAL). Input: decoder memory in place (zero-copy) or `staging`.
    bool recordConversion(VkCommandBuffer command, const VideoFrameDescriptor& frame,
                          VkDescriptorSet set, Staging& staging, const ImagePool::Image& image,
                          bool* zeroCopy, QString* error) {
        VkBuffer input = VK_NULL_HANDLE;
        VideoConvert::PlaneOffsets offsets = VideoConvert::packedOffsets(frame);
        if (frame.planeData.isEmpty() && frame.planeBlock) {
            input = hostPool->bufferFor(frame.planeBlock.get());
            if (input != VK_NULL_HANDLE) {
                offsets = VideoConvert::blockOffsets(frame);
                if (!hostPool->flush(frame.planeBlock.get(), error)) {
                    return false;
                }
            }
        }
        *zeroCopy = input != VK_NULL_HANDLE;
        if (!*zeroCopy) {
            const VkDeviceSize size = static_cast<VkDeviceSize>(frame.uploadSizeBytes());
            if (!ensureStaging(staging, size, error)) {
                return false;
            }
            VideoConvert::copyPlanes(frame, static_cast<char*>(staging.mapped));
            if (!staging.coherent) {
                VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
                range.memory = staging.memory;
                range.size = VK_WHOLE_SIZE;
                vkFlushMappedMemoryRanges(context->device(), 1, &range);
            }
            input = staging.buffer;
            std::lock_guard<std::mutex> lock(mutex);
            stats.copiedBytes += size;
        }

        VkDescriptorBufferInfo bufferInfo{input, 0, VK_WHOLE_SIZE};
        VkDescriptorImageInfo imageInfo{VK_NULL_HANDLE, image.view, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet writes[2]{};
        writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[0].dstSet = set;
        writes[0].dstBinding = 0;
        writes[0].descriptorCount = 1;
        writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[0].pBufferInfo = &bufferInfo;
        writes[1] = writes[0];
        writes[1].dstBinding = 1;
        writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        writes[1].pBufferInfo = nullptr;
        writes[1].pImageInfo = &imageInfo;
        vkUpdateDescriptorSets(context->device(), 2, writes, 0, nullptr);

        VkBufferMemoryBarrier inputBarrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        inputBarrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
        inputBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        inputBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        inputBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        inputBarrier.buffer = input;
        inputBarrier.size = VK_WHOLE_SIZE;
        VkImageMemoryBarrier toGeneral{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        toGeneral.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        toGeneral.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        toGeneral.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        toGeneral.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toGeneral.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toGeneral.image = image.image;
        toGeneral.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(command,
                             VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 1,
                             &inputBarrier, 1, &toGeneral);

        const QSize outputSize = frame.outputSize();
        const VideoConvert::PushConstants parameters =
            VideoConvert::pushConstants(frame, offsets);
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, convertPipeline);
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 0, 1,
                                &set, 0, nullptr);
        vkCmdPushConstants(command, pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0,
                           sizeof(parameters), parameters.data());
        vkCmdDispatch(command, static_cast<std::uint32_t>((outputSize.width() + 7) / 8),
                      static_cast<std::uint32_t>((outputSize.height() + 7) / 8), 1);
        return true;
    }

    // Cache key of the processing a frame gets: per-frame compositions
    // depend on the display LUT (stage 0) only, the global effects on their
    // serial too; 0 = no effects at all.
    static quint64 processingKeyFor(const VideoFrameDescriptor& frame, quint64 effectsKey,
                                    quint64 lut) {
        return frame.processing ? combineSerials(0xffffffffULL, lut) : effectsKey;
    }

    void releaseAll(std::vector<ImagePool::Image>& list) {
        for (const ImagePool::Image& image : list) {
            images->release(image);
        }
        list.clear();
    }

    // Conversion `index` of `slot` (media node pictures), created on demand.
    Slot::Conversion* mediaConversion(Slot& slot, std::size_t index, QString* error) {
        VkDevice device = context->device();
        while (slot.mediaConversions.size() <= index) {
            VkDescriptorSetAllocateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            setInfo.descriptorSetCount = 1;
            setInfo.pSetLayouts = &setLayout;
            Slot::Conversion conversion;
            VkResult result = VK_ERROR_OUT_OF_POOL_MEMORY;
            if (!mediaPools.empty()) {
                setInfo.descriptorPool = mediaPools.back();
                result = vkAllocateDescriptorSets(device, &setInfo, &conversion.set);
            }
            if (result != VK_SUCCESS) {
                constexpr std::uint32_t SetsPerPool = 8;
                const VkDescriptorPoolSize sizes[] = {
                    {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, SetsPerPool},
                    {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, SetsPerPool}};
                VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
                poolInfo.maxSets = SetsPerPool;
                poolInfo.poolSizeCount = 2;
                poolInfo.pPoolSizes = sizes;
                VkDescriptorPool pool = VK_NULL_HANDLE;
                result = vkCreateDescriptorPool(device, &poolInfo, nullptr, &pool);
                if (result != VK_SUCCESS) {
                    *error = VulkanContext::vkFailure("vkCreateDescriptorPool (media)", result);
                    return nullptr;
                }
                mediaPools.push_back(pool);
                setInfo.descriptorPool = pool;
                result = vkAllocateDescriptorSets(device, &setInfo, &conversion.set);
                if (result != VK_SUCCESS) {
                    *error = VulkanContext::vkFailure("vkAllocateDescriptorSets (media)", result);
                    return nullptr;
                }
            }
            slot.mediaConversions.push_back(conversion);
        }
        return &slot.mediaConversions[index];
    }

    void submit(Slot& slot, std::shared_ptr<Job> job) {
        QString error;
        const VideoFrameDescriptor& frame = *job->frame;
        const VideoFrameProcessing* perFrame = frame.processing.get();
        if (slot.effectFrame) {
            slot.effectFrame->reset(); // the slot's previous submission has completed
        }
        // Everything this submission allocates; released after the fence
        // except the image that is shown.
        std::vector<ImagePool::Image> owned;
        ImagePool::Image image;
        if (!frame.hasGpuData() ||
            !images->acquire(frame.outputSize(), conversionFormat, &image, &error)) {
            fail(error.isEmpty() ? QStringLiteral("The frame has no GPU data.") : error);
            return;
        }
        owned.push_back(image);

        // The composition of this frame: its own (per-frame processing) or
        // the viewer's global effects on the single picture.
        FrameComposition composition;
        if (perFrame) {
            composition = perFrame->composition;
        } else {
            composition.primary.effects = currentEffects;
        }
        const VideoFrameDescriptor* secondaryFrame =
            perFrame && composition.hasSecondary && perFrame->secondary &&
                    perFrame->secondary->hasGpuData()
                ? perFrame->secondary.get()
                : nullptr;
        if (!secondaryFrame) {
            composition.hasSecondary = false;
        }
        const bool runEffects = !composition.isEmpty() && effectProcessor;
        if (!composition.isEmpty() && !effectProcessor && !effectFailureReported) {
            effectFailureReported = true;
            fail(QStringLiteral("GPU effects are unavailable: %1").arg(effectUnavailable));
        }

        VkCommandBuffer command = slot.commandBuffer;
        vkResetCommandBuffer(command, 0);
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(command, &begin);
        const auto slotIndex = static_cast<std::uint32_t>(&slot - ring.data());
        gpuTimer.begin(command, slotIndex);

        bool zeroCopy = false;
        if (!recordConversion(command, frame, slot.set, slot.staging, image, &zeroCopy, &error)) {
            vkEndCommandBuffer(command);
            releaseAll(owned);
            fail(error);
            return;
        }
        ImagePool::Image secondaryImage;
        if (runEffects && secondaryFrame) {
            bool secondaryZeroCopy = false;
            if (!images->acquire(secondaryFrame->outputSize(), conversionFormat, &secondaryImage,
                                 &error) ||
                (owned.push_back(secondaryImage),
                 !recordConversion(command, *secondaryFrame, slot.secondarySet,
                                   slot.secondaryStaging, secondaryImage, &secondaryZeroCopy,
                                   &error))) {
                vkEndCommandBuffer(command);
                releaseAll(owned);
                fail(error);
                return;
            }
        }

        // Working-space effects and composition as compute passes; stage 0
        // (input -> working) runs first on every layer.
        const QSize outputSize = frame.outputSize();
        ImagePool::Image shown = image;
        bool workingSpace = false;
        slot.processingKey = 0;
        if (runEffects) {
            VulkanEffectProcessor::ToWorking toWorking;
            if (currentLut) {
                toWorking = {currentLut->imageView(), currentLut->sampler(), currentLut->stage(0)};
            }
            const VulkanEffectProcessor::ToWorking* stage =
                toWorking.stage.mode > 0.5F ? &toWorking : nullptr;
            // Stage 0 only for pictures in their input colour space.
            const auto stageFor = [stage](const VideoFrameDescriptor& picture) {
                return picture.colorState == VideoFrameDescriptor::ColorState::Input ? stage : nullptr;
            };
            // Media node pictures: converted like the frame, one set each;
            // pictures already on the GPU (DeviceImage) are used in place.
            std::vector<std::shared_ptr<const VideoFrameDescriptor>> hostCopies;
            std::size_t mediaIndex = 0;
            const auto convertMedia =
                [&](const std::vector<std::shared_ptr<const VideoFrameDescriptor>>& sources,
                    std::vector<VulkanEffectProcessor::Layer>* layers) {
                    for (const auto& source : sources) {
                        VulkanEffectProcessor::Layer layer;
                        if (source && source->deviceImage &&
                            DeviceImageVulkan::usableOn(*source->deviceImage, context->device())) {
                            // Already on this GPU (3D render, GENERAL, complete):
                            // sampled as it is, no upload and no conversion.
                            layer = {DeviceImageVulkan::view(*source->deviceImage), source->outputSize(),
                                     stageFor(*source), {}};
                        } else if (source && source->deviceImage) {
                            // Another device (never in the app): through the CPU.
                            const auto packed = VideoFrameDescriptor::fromImage(source->deviceImage->readback());
                            if (packed) {
                                auto copy = std::make_shared<VideoFrameDescriptor>(*packed);
                                copy->colorState = source->colorState;
                                hostCopies.push_back(copy);
                                Slot::Conversion* conversion = mediaConversion(slot, mediaIndex++, &error);
                                ImagePool::Image mediaImage;
                                bool mediaZeroCopy = false;
                                if (!conversion ||
                                    !images->acquire(copy->outputSize(), conversionFormat, &mediaImage, &error)) {
                                    return false;
                                }
                                owned.push_back(mediaImage);
                                if (!recordConversion(command, *copy, conversion->set, conversion->staging,
                                                      mediaImage, &mediaZeroCopy, &error)) {
                                    return false;
                                }
                                layer = {mediaImage.view, copy->outputSize(), stageFor(*copy), {}};
                            }
                        } else if (source && source->hasGpuData()) {
                            Slot::Conversion* conversion =
                                mediaConversion(slot, mediaIndex++, &error);
                            ImagePool::Image mediaImage;
                            bool mediaZeroCopy = false;
                            if (!conversion ||
                                !images->acquire(source->outputSize(), conversionFormat,
                                                 &mediaImage, &error)) {
                                return false;
                            }
                            owned.push_back(mediaImage);
                            if (!recordConversion(command, *source, conversion->set,
                                                  conversion->staging, mediaImage,
                                                  &mediaZeroCopy, &error)) {
                                return false;
                            }
                            // Pictures already in the working space (3D renders)
                            // skip stage 0: nothing is transformed twice.
                            layer = {mediaImage.view, source->outputSize(),
                                     stageFor(*source), {}};
                        }
                        layers->push_back(layer);
                    }
                    return true;
                };
            std::vector<VulkanEffectProcessor::Layer> primaryMedia;
            std::vector<VulkanEffectProcessor::Layer> secondaryMedia;
            if (perFrame && (!convertMedia(perFrame->primaryMedia, &primaryMedia) ||
                             (secondaryFrame &&
                              !convertMedia(perFrame->secondaryMedia, &secondaryMedia)))) {
                vkEndCommandBuffer(command);
                releaseAll(owned);
                fail(error);
                return;
            }
            const VulkanEffectProcessor::Layer primary{image.view, outputSize, stageFor(frame),
                                                       std::move(primaryMedia)};
            const VulkanEffectProcessor::Layer secondary{
                secondaryImage.view, secondaryFrame ? secondaryFrame->outputSize() : QSize(),
                secondaryFrame ? stageFor(*secondaryFrame) : stage, std::move(secondaryMedia)};
            const VulkanEffectProcessor::AcquireImage acquire =
                [this, &owned](const QSize& size, VulkanEffectProcessor::Image* target,
                               QString* acquireError) {
                    ImagePool::Image pooled;
                    if (!images->acquire(size, effectFormat, &pooled, acquireError)) {
                        return false;
                    }
                    owned.push_back(pooled);
                    *target = {pooled.image, pooled.view};
                    return true;
                };
            VulkanEffectProcessor::Result result;
            if (!effectProcessor->recordComposition(command, *slot.effectFrame, composition,
                                                    primary,
                                                    secondaryFrame ? &secondary : nullptr,
                                                    acquire, effectProcessorFormat, images->available(),
                                                    &result, &error)) {
                vkEndCommandBuffer(command);
                releaseAll(owned);
                fail(error);
                return;
            }
            if (result.written) {
                const auto match = std::find_if(owned.begin(), owned.end(),
                                                [&result](const ImagePool::Image& candidate) {
                                                    return candidate.image == result.image.image;
                                                });
                shown = *match;
                workingSpace = true;
                slot.effectLut = currentLut;
            }
            slot.processingKey = processingKeyFor(frame, processingKey, lutSerial);
        } else if (perFrame) {
            slot.processingKey = processingKeyFor(frame, processingKey, lutSerial);
        }
        owned.erase(std::remove_if(owned.begin(), owned.end(),
                                   [&shown](const ImagePool::Image& candidate) {
                                       return candidate.image == shown.image;
                                   }),
                    owned.end());
        slot.scratch = std::move(owned);

        auto resources = std::make_unique<GpuVideoFrame::Resources>();
        resources->pool = images;
        resources->image = shown;
        resources->linearFilter = workingSpace ? effectLinearFilter : linearFilter;
        // A frame that arrived in the working space (ColorState::Working)
        // skips stage 0 in the display shader as well.
        resources->workingSpace =
            workingSpace || frame.colorState == VideoFrameDescriptor::ColorState::Working;
        resources->shownSize = VideoFrameProcessing::shownSize(frame);
        resources->source = job->frame.get();
        auto output = std::make_shared<GpuVideoFrame>(std::move(resources));

        // Viewers sample the image in later submissions (after the fence).
        VkImageMemoryBarrier toSampled{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        toSampled.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toSampled.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toSampled.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        toSampled.image = shown.image;
        toSampled.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        toSampled.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        toSampled.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        toSampled.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1,
                             &toSampled);
        gpuTimer.end(command, slotIndex);
        vkEndCommandBuffer(command);

        vkResetFences(context->device(), 1, &slot.fence);
        VkSubmitInfo submitInfo{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submitInfo.commandBufferCount = 1;
        submitInfo.pCommandBuffers = &command;
        const VkResult result =
            context->submit(VulkanContext::Queue::Upload, submitInfo, slot.fence);
        if (result != VK_SUCCESS) {
            for (const ImagePool::Image& scratch : slot.scratch) {
                images->release(scratch);
            }
            slot.scratch.clear();
            slot.effectLut.reset();
            if (effectProcessor && slot.effectFrame) {
                effectProcessor->discard(*slot.effectFrame);
            }
            fail(VulkanContext::vkFailure("vkQueueSubmit (upload)", result));
            return;
        }
        slot.output = std::move(output);
        slot.busy = true;
        slot.order = ++submissionCounter;
        quint64 conversions = 0;
        {
            std::lock_guard<std::mutex> lock(mutex);
            slot.job = std::move(job);
            conversions = ++stats.conversions;
            if (zeroCopy) {
                ++stats.zeroCopyUploads;
            } else {
                ++stats.copiedUploads;
            }
        }
        if (conversions % 240 == 0) {
            const Statistics snapshot = statistics();
            qCInfo(lcUpload).nospace()
                << snapshot.conversions << " frames converted, "
                << snapshot.zeroCopyUploads << " zero-copy, " << snapshot.copiedUploads
                << " copied (" << snapshot.copiedBytes / (1024 * 1024) << " MiB), "
                << snapshot.sharedRequests << " shared by several viewers, "
                << snapshot.replacedRequests << " replaced before upload";
        }
    }

    // --- Settings ------------------------------------------------------------

    void applySettings() {
        const VulkanWorkingPrecision precision = VulkanVideoSettings::workingPrecision();
        if (precision != requestedPrecision) {
            while (std::any_of(ring.begin(), ring.end(),
                               [](const Slot& slot) { return slot.busy; })) {
                retire(true);
            }
            QString error;
            destroyPipelines();
            if (!selectPrecision(precision, &error)) {
                fail(error);
            }
        }
        quint64 serial = 0;
        const ColorPipelineLuts lut = VulkanVideoSettings::colorPipeline(&serial);
        if (!currentLut || serial != lutSerial) {
            QString error;
            if (!uploadLut(lut, serial, &error)) {
                fail(error);
            }
        }
        quint64 effectsSerial = 0;
        currentEffects = VulkanVideoSettings::workingEffects(&effectsSerial);
        processingKey = currentEffects.isEmpty() ? 0 : combineSerials(effectsSerial, lutSerial);
    }

    static quint64 combineSerials(quint64 effects, quint64 lut) {
        return (effects << 32) ^ lut ^ 1;
    }

    // Key of the current effect/LUT state as the request side sees it.
    static quint64 currentProcessingKey() {
        quint64 effectsSerial = 0;
        if (VulkanVideoSettings::workingEffects(&effectsSerial).isEmpty()) {
            return 0;
        }
        quint64 lutSerial = 0;
        VulkanVideoSettings::colorPipeline(&lutSerial);
        return combineSerials(effectsSerial, lutSerial);
    }

    bool uploadLut(const ColorPipelineLuts& lut, quint64 serial,
                   QString* error) {
        auto resources = std::make_unique<GpuColorPipeline::Resources>();
        resources->context = context;
        resources->output = lut.output;
        resources->outputPeakNits = lut.outputPeakNits;
        if (!resources->lut.create(context->device(), context->physicalDevice(), error)) {
            return false;
        }
        VkCommandBufferAllocateInfo commandInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        commandInfo.commandPool = commandPool;
        commandInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        commandInfo.commandBufferCount = 1;
        VkCommandBuffer command = VK_NULL_HANDLE;
        vkAllocateCommandBuffers(context->device(), &commandInfo, &command);
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(command, &begin);
        const bool recorded = resources->lut.update(command, lut, serial, error);
        vkEndCommandBuffer(command);
        bool succeeded = recorded;
        if (recorded) {
            VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            VkFence fence = VK_NULL_HANDLE;
            vkCreateFence(context->device(), &fenceInfo, nullptr, &fence);
            VkSubmitInfo submitInfo{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            submitInfo.commandBufferCount = 1;
            submitInfo.pCommandBuffers = &command;
            const VkResult result =
                context->submit(VulkanContext::Queue::Upload, submitInfo, fence);
            if (result == VK_SUCCESS) {
                context->wait(fence);
            } else {
                *error = VulkanContext::vkFailure("vkQueueSubmit (LUT)", result);
                succeeded = false;
            }
            vkDestroyFence(context->device(), fence, nullptr);
        }
        vkFreeCommandBuffers(context->device(), commandPool, 1, &command);
        if (!succeeded) {
            return false;
        }
        std::lock_guard<std::mutex> lock(mutex);
        currentLut = std::make_shared<GpuColorPipeline>(std::move(resources));
        lutSerial = serial;
        return true;
    }

    bool supportsPrecision(VulkanWorkingPrecision precision, bool* linear) const {
        VkFormatProperties properties{};
        vkGetPhysicalDeviceFormatProperties(context->physicalDevice(), formatFor(precision),
                                            &properties);
        const VkFormatFeatureFlags required =
            VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
        *linear = (properties.optimalTilingFeatures &
                   VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0;
        return (properties.optimalTilingFeatures & required) == required;
    }

    bool selectPrecision(VulkanWorkingPrecision requested, QString* error) {
        requestedPrecision = requested;
        std::vector<VulkanWorkingPrecision> candidates{requested};
        if (requested == VulkanWorkingPrecision::Rgba32F) {
            candidates.push_back(VulkanWorkingPrecision::Rgba16F);
        }
        if (requested != VulkanWorkingPrecision::Rgba8) {
            candidates.push_back(VulkanWorkingPrecision::Rgba8);
        }
        for (VulkanWorkingPrecision candidate : candidates) {
            bool linear = false;
            if (!supportsPrecision(candidate, &linear)) {
                continue;
            }
            if (candidate != requested) {
                qCWarning(lcUpload).noquote() << precisionName(requested)
                                              << "is not supported, using"
                                              << precisionName(candidate);
            }
            linearFilter = linear;
            conversionFormat = formatFor(candidate);
            // Effect results are float (unclamped working space), 32 bit
            // when the timeline asks for it, 16 bit otherwise.
            const VulkanWorkingPrecision effectPrecision =
                candidate == VulkanWorkingPrecision::Rgba32F ? VulkanWorkingPrecision::Rgba32F
                                                             : VulkanWorkingPrecision::Rgba16F;
            supportsPrecision(effectPrecision, &effectLinearFilter);
            effectFormat = formatFor(effectPrecision);
            effectProcessorFormat = effectPrecision == VulkanWorkingPrecision::Rgba32F
                ? VulkanEffectProcessor::Format::Rgba32F
                : VulkanEffectProcessor::Format::Rgba16F;
            images->setFormats(conversionFormat, effectFormat);
            return createPipeline(shaderVariant("video_convert", candidate), &convertPipeline,
                                  error);
        }
        *error = QStringLiteral("The Vulkan device cannot sample and write RGBA images.");
        return false;
    }

    bool createPipeline(const QString& shaderName, VkPipeline* pipeline, QString* error) {
        const QByteArray code = context->loadShader(shaderName, error);
        if (code.isEmpty()) {
            return false;
        }
        VkShaderModule shader = context->createShaderModule(code, error);
        if (shader == VK_NULL_HANDLE) {
            return false;
        }
        VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        info.stage.module = shader;
        info.stage.pName = "main";
        info.layout = pipelineLayout;
        const VkResult result = vkCreateComputePipelines(context->device(), VK_NULL_HANDLE, 1,
                                                         &info, nullptr, pipeline);
        vkDestroyShaderModule(context->device(), shader, nullptr);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreateComputePipelines", result);
            return false;
        }
        return true;
    }

    void destroyPipelines() {
        if (convertPipeline != VK_NULL_HANDLE)
            vkDestroyPipeline(context->device(), convertPipeline, nullptr);
        convertPipeline = VK_NULL_HANDLE;
    }

    bool ensureStaging(Staging& staging, VkDeviceSize size, QString* error) {
        if (staging.buffer != VK_NULL_HANDLE && staging.capacity >= size) {
            return true;
        }
        destroyStaging(staging);
        VkDevice device = context->device();
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = std::max<VkDeviceSize>(size, 4);
        info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VkResult result = vkCreateBuffer(device, &info, nullptr, &staging.buffer);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreateBuffer (staging)", result);
            return false;
        }
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(device, staging.buffer, &requirements);
        const std::uint32_t type = context->findMemoryType(
            requirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (type == std::numeric_limits<std::uint32_t>::max()) {
            *error = QStringLiteral("No host-visible memory for the upload ring.");
            return false;
        }
        VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = type;
        result = vkAllocateMemory(device, &allocation, nullptr, &staging.memory);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkAllocateMemory (staging)", result);
            return false;
        }
        vkBindBufferMemory(device, staging.buffer, staging.memory, 0);
        result = vkMapMemory(device, staging.memory, 0, VK_WHOLE_SIZE, 0, &staging.mapped);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkMapMemory (staging)", result);
            return false;
        }
        staging.capacity = info.size;
        staging.coherent = (context->memoryTypeFlags(type) &
                            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
        return true;
    }

    void destroyStaging(Staging& staging) {
        VkDevice device = context->device();
        if (staging.mapped) vkUnmapMemory(device, staging.memory);
        if (staging.buffer != VK_NULL_HANDLE) vkDestroyBuffer(device, staging.buffer, nullptr);
        if (staging.memory != VK_NULL_HANDLE) vkFreeMemory(device, staging.memory, nullptr);
        staging = {};
    }

    void fail(const QString& message) {
        std::vector<FailureHandler> handlers;
        {
            std::lock_guard<std::mutex> lock(mutex);
            lastError = message;
            for (const auto& [id, handler] : requesters) {
                handlers.push_back(handler);
            }
        }
        qCWarning(lcUpload).noquote() << "Frame upload failed:" << message;
        for (const FailureHandler& handler : handlers) {
            if (handler) {
                handler(message);
            }
        }
    }

    Statistics statistics() const {
        std::lock_guard<std::mutex> lock(mutex);
        return stats;
    }

    std::shared_ptr<VulkanContext> context;
    std::shared_ptr<ImagePool> images;
    std::shared_ptr<VulkanHostFramePool> hostPool;
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
    std::vector<VkDescriptorPool> mediaPools; // Slot::mediaConversions
    VkCommandPool commandPool = VK_NULL_HANDLE;
    VkPipeline convertPipeline = VK_NULL_HANDLE;
    VulkanWorkingPrecision requestedPrecision = VulkanWorkingPrecision::Rgba8;
    bool linearFilter = true;
    VkFormat conversionFormat = VK_FORMAT_R8G8B8A8_UNORM;
    VkFormat effectFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
    VulkanEffectProcessor::Format effectProcessorFormat = VulkanEffectProcessor::Format::Rgba16F;
    bool effectLinearFilter = true;
    std::unique_ptr<VulkanEffectProcessor> effectProcessor;
    QString effectUnavailable;
    bool effectFailureReported = false;
    // Worker thread only.
    EffectChain currentEffects;
    quint64 processingKey = 0;
    std::array<Slot, SlotCount> ring;
    GpuTimer gpuTimer; // GPU time per conversion submission (Probe::GpuUpload)
    quint64 submissionCounter = 0;
    quint64 lutSerial = 0;

    mutable std::mutex mutex;
    std::condition_variable condition;
    std::deque<std::shared_ptr<Job>> jobs;
    std::vector<CacheEntry> cache;
    std::map<int, FailureHandler> requesters;
    int nextRequester = 1;
    std::shared_ptr<const GpuColorPipeline> currentLut;
    Statistics stats;
    QString lastError;
    bool stopping = false;
    std::thread worker;
};

// --- Public API ------------------------------------------------------------

VulkanFrameUploader::VulkanFrameUploader(std::shared_ptr<Impl> impl)
    : impl_(std::move(impl)) {}

VulkanFrameUploader::~VulkanFrameUploader() = default;

std::shared_ptr<VulkanFrameUploader> VulkanFrameUploader::shared(QString* error) {
    std::lock_guard<std::mutex> lock(sharedMutex);
    const std::shared_ptr<VulkanFrameUploader> existing = sharedUploader.lock();
    if (existing && !existing->context()->isLost()) {
        return existing;
    }
    std::shared_ptr<VulkanContext> context = VulkanContext::shared(error);
    if (!context) {
        return {};
    }
    auto impl = std::make_shared<Impl>(std::move(context), existing ? existing->hostFramePool() : nullptr);
    QString reason;
    if (!impl->initialize(&reason)) {
        if (error) {
            *error = reason;
        }
        return {};
    }
    std::shared_ptr<VulkanFrameUploader> uploader(new VulkanFrameUploader(std::move(impl)));
    sharedUploader = uploader;
    return uploader;
}

std::shared_ptr<VulkanContext> VulkanFrameUploader::context() const {
    return impl_->context;
}

std::shared_ptr<VulkanHostFramePool> VulkanFrameUploader::hostFramePool() const {
    return impl_->hostPool;
}

int VulkanFrameUploader::registerRequester(FailureHandler onFailure) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const int id = impl_->nextRequester++;
    impl_->requesters.emplace(id, std::move(onFailure));
    return id;
}

void VulkanFrameUploader::unregisterRequester(int requester) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->requesters.erase(requester);
    impl_->dropPendingRequest(requester);
    // Started jobs may still call back; drop those waiters as well.
    for (auto& slot : impl_->ring) {
        if (slot.busy && slot.job) {
            auto& waiters = slot.job->waiters;
            waiters.erase(std::remove_if(waiters.begin(), waiters.end(),
                                         [requester](const Impl::Waiter& waiter) {
                                             return waiter.requester == requester;
                                         }),
                          waiters.end());
        }
    }
}

void VulkanFrameUploader::request(int requester,
                                  std::shared_ptr<const VideoFrameDescriptor> frame,
                                  FrameReady ready) {
    impl_->request(requester, std::move(frame), std::move(ready));
}

std::shared_ptr<const GpuColorPipeline> VulkanFrameUploader::colorPipeline() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->currentLut;
}

VulkanFrameUploader::Statistics VulkanFrameUploader::statistics() const {
    return impl_->statistics();
}

QString VulkanFrameUploader::lastError() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->lastError;
}
