#include "VulkanExportRenderer.h"

#include "backend/Color/ColorManagement.h"

#include "ExportMemory.h"
#include "backend/Concurrency/IndexPool.h"
#include "backend/RenderCore/Upload/VideoConvertSetup.h"
#include "backend/RenderCore/Color/VulkanColorStages.h"
#include "backend/RenderCore/Device/GpuTimer.h"
#include "backend/RenderCore/Device/VulkanContext.h"
#include "backend/RenderCore/Frames/DeviceImageVulkan.h"
#include "backend/RenderCore/Frames/VulkanHostFramePool.h"
#include "backend/RenderCore/Effects/VulkanEffectProcessor.h"
#include "backend/RenderCore/Device/VulkanShaderCompiler.h"

#include <QFile>
#include <QElapsedTimer>
#include <QLoggingCategory>
#include <QObject>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <limits>

Q_LOGGING_CATEGORY(lcExport, "fx.export")

namespace {

// Push constants of video_export.comp.
struct ExportParameters {
    std::int32_t pass = 0;
    std::int32_t sourceWidth = 0;
    std::int32_t sourceHeight = 0;
    std::int32_t outputWidth = 0;
    std::int32_t outputHeight = 0;
    std::int32_t contentX = 0;
    std::int32_t contentY = 0;
    std::int32_t contentWidth = 0;
    std::int32_t contentHeight = 0;
    std::int32_t alphaOutput = 0;
    std::int32_t outputBits = 8;
    std::int32_t lutSize = 2;
    std::int32_t mode0 = 0;
    std::int32_t mode1 = 0;
    std::int32_t offset0 = 0;
    std::int32_t offset1 = 0;
    float minimum0 = 0.0F;
    float maximum0 = 1.0F;
    float minimum1 = 0.0F;
    float maximum1 = 1.0F;
    std::int32_t inputBits = 8;
    SignalLimiter limiter;
};
static_assert(sizeof(ExportParameters) == 100, "push constant layout of video_export.comp");

QByteArray shaderText(const char* name) {
    QFile file(QStringLiteral(":/shaders/") + QLatin1String(name));
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// Push constants of export_pack.comp.
struct PackParameters {
    std::int32_t width = 0;
    std::int32_t height = 0;
    std::int32_t model = 0;
    std::int32_t bits = 8;
    std::int32_t sampleShift = 0;
    std::int32_t chromaShiftX = 0;
    std::int32_t chromaShiftY = 0;
    std::int32_t interleaved = 0;
    std::array<std::int32_t, 4> offset{};
    std::array<std::int32_t, 4> stride{};
    VideoSignal::Weights weights;
};
static_assert(sizeof(PackParameters) == 72, "push constant layout of export_pack.comp");

// Descriptor sets of one frame, all given back at once.
struct DescriptorArena {
    static constexpr std::uint32_t SetsPerPool = 32;
    std::vector<VkDescriptorPool> pools;
    std::size_t current = 0;
};

// What one frame in flight owns. Reused as a whole when its fence is done.
struct FrameSlot {
    VkCommandBuffer command = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    bool submitted = false; // the fence belongs to a submission, running or done
    DescriptorArena descriptors;
    std::vector<ExportBuffer> uploads; // one per copied source, reused in order
    std::size_t usedUploads = 0;
    std::unique_ptr<VulkanEffectProcessor::Frame> effects;
    // Decoder memory and device images the GPU reads in place.
    std::vector<std::shared_ptr<const VideoFrameDescriptor>> sources;
};

struct PooledImage {
    ExportImage image;
    quint64 lastFrame = 0;
    std::weak_ptr<const DeviceImage> lent; // renderPicture(): not free while somebody has it
};

// A pooled image somebody else reads.
class LentImage final : public DeviceImage {
public:
    LentImage(std::shared_ptr<const void> owner, VkDevice device, const ExportImage& image)
        : owner_(std::move(owner)), device_(device), image_(image) {}

    std::uint64_t imageHandle() const noexcept override { return DeviceImageVulkan::toValue(image_.image); }
    std::uint64_t viewHandle() const noexcept override { return DeviceImageVulkan::toValue(image_.view); }
    std::uint64_t deviceHandle() const noexcept override { return DeviceImageVulkan::deviceValue(device_); }
    QSize size() const noexcept override { return image_.size; }
    int bitsPerChannel() const noexcept override { return 32; }
    std::uint64_t byteSize() const noexcept override {
        return static_cast<std::uint64_t>(image_.size.width()) * static_cast<std::uint64_t>(image_.size.height()) * 16;
    }
    QImage readback(QString* error) const override {
        if (error) {
            *error = QObject::tr("The picture of a 3D surface stays on the GPU.");
        }
        return {};
    }

private:
    std::shared_ptr<const void> owner_; // the pool
    VkDevice device_;
    ExportImage image_;
};

int bytesPerPixel(int bits) {
    return bits == 32 ? 16 : bits == 16 ? 8 : 4;
}

QImage::Format formatFor(int bits) {
    return bits == 32 ? QImage::Format_RGBA32FPx4
         : bits == 16 ? QImage::Format_RGBA64
                      : QImage::Format_RGBA8888;
}

} // namespace

class VulkanExportRenderer::Impl final : public std::enable_shared_from_this<Impl> {
public:
    explicit Impl(VulkanContext::Queue queue) : queue_(queue) {}
    ~Impl() { destroy(); }

    bool configure(const ExportRenderSettings& requested, QString* error) {
        if (requested.outputSize.isEmpty() ||
            (requested.outputBits != 8 && requested.outputBits != 16 && requested.outputBits != 32) ||
            (requested.layout && requested.outputBits != std::max(16, requested.layout->bits)) || requested.outputs < 1 ||
            requested.outputs > IndexPool::Maximum) {
            *error = QObject::tr("Invalid export render settings.");
            return false;
        }
        if (!ready_ && !initialize(error)) {
            return false;
        }
        drain();
        settings_ = requested;
        const bool useProgram = settings_.program && !settings_.program->isIdentity();
        if (useProgram) {
            settings_.color = {};
            if (settings_.program != program_ && !buildProgramPipeline(error)) {
                settings_.program.reset();
                return false;
            }
        } else {
            settings_.program.reset();
        }
        return uploadLuts(error) && createOutputs(error);
    }

    bool submit(const ExportComposition& frame, Ticket* ticket, QString* error) {
        *ticket = {};
        if (!ready_) {
            *error = QObject::tr("The GPU export renderer is not configured.");
            return false;
        }
        const ExportFrameSource& source = frame.primary;
        if (source.isNull()) {
            *error = QObject::tr("Cannot render an empty export frame.");
            return false;
        }
        if ((source.video ? source.video->outputSize() : source.image.size()).isEmpty()) {
            *error = QObject::tr("The export source frame has no size.");
            return false;
        }
        const int output = freeOutputs_.acquire();
        const int index = output < 0 ? -1 : freeSlots_.acquire();
        if (index < 0) {
            error->clear(); // interrupted
            return false;
        }
        QElapsedTimer timer;
        timer.start();
        FrameSlot& slot = slots_[static_cast<std::size_t>(index)];
        slot_ = &slot;
        effectTimer_.collect(static_cast<std::uint32_t>(index), Probe::GpuEffects); // of its last frame
        if (!beginSlot(slot, error) || !record(frame, index, outputs_[static_cast<std::size_t>(output)], error) ||
            !submitSlot(slot, error)) {
            if (slot.effects) {
                effectProcessor_->discard(*slot.effects);
            }
            freeSlots_.release(index);
            freeOutputs_.release(output);
            return false;
        }
        qCDebug(lcExport, "frame %dx%d: recorded in %.1f ms", settings_.outputSize.width(),
                settings_.outputSize.height(), timer.nsecsElapsed() / 1e6);
        *ticket = {index, output};
        return true;
    }

    bool finish(const Ticket& ticket, ExportPlanes* planes, QString* error) {
        FrameSlot& slot = slots_[static_cast<std::size_t>(ticket.slot)];
        const VkResult result =
            context_->wait(slot.fence);
        slot.sources.clear(); // decoder memory goes back as early as possible
        freeSlots_.release(ticket.slot);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("export submission", result);
            freeOutputs_.release(ticket.output);
            return false;
        }
        const ExportBuffer& output = outputs_[static_cast<std::size_t>(ticket.output)];
        if (output.mapped) {
            memory_->invalidate(output);
        }
        if (planes) {
            planes->data = static_cast<const std::uint8_t*>(output.mapped);
            planes->sharedMemory = output.sharedHandle;
            planes->sharedBytes = output.allocated;
            planes->planes = settings_.layout->planes(settings_.outputSize);
        }
        return true;
    }

    void release(int output) noexcept { freeOutputs_.release(output); }

    std::shared_ptr<const DeviceImage> renderPicture(const std::vector<ExportFrameSource>& media, const EffectChain& chain,
                                                     const QSize& fallback, QString* error) {
        if (!ready_) {
            *error = QObject::tr("The GPU export renderer is not configured.");
            return nullptr;
        }
        nextPicture_ = (nextPicture_ + 1) % FramesInFlight;
        FrameSlot& slot = slots_[static_cast<std::size_t>(nextPicture_)];
        slot_ = &slot;
        if (slot.submitted) {
            context_->wait(slot.fence);
        }
        const PooledImage* result = nullptr;
        std::shared_ptr<const DeviceImage> direct;
        if (!beginSlot(slot, error) || !recordPicture(media, chain, fallback, &result, &direct, error)) {
            if (slot.effects) {
                effectProcessor_->discard(*slot.effects);
            }
            return nullptr;
        }
        if (direct) {
            return direct; // nothing was recorded
        }
        if (!submitSlot(slot, error)) {
            if (slot.effects) {
                effectProcessor_->discard(*slot.effects);
            }
            return nullptr;
        }
        auto lent = std::make_shared<const LentImage>(shared_from_this(), device_, result->image);
        const_cast<PooledImage*>(result)->lent = lent;
        return lent;
    }

    void interrupt() noexcept {
        freeOutputs_.close();
        freeSlots_.close();
    }

    bool render(const ExportComposition& frame, QImage* output, QString* error) {
        Ticket ticket;
        if (settings_.layout) {
            *error = QObject::tr("The GPU export renderer writes encoder samples.");
            return false;
        }
        if (!submit(frame, &ticket, error) || !finish(ticket, nullptr, error)) {
            return false;
        }
        effectTimer_.collect(static_cast<std::uint32_t>(ticket.slot), Probe::GpuEffects);
        QImage result(settings_.outputSize, formatFor(settings_.outputBits));
        if (!result.isNull()) {
            const std::size_t rowBytes =
                static_cast<std::size_t>(result.width()) * bytesPerPixel(settings_.outputBits);
            const auto* bytes =
                static_cast<const char*>(outputs_[static_cast<std::size_t>(ticket.output)].mapped);
            for (int y = 0; y < result.height(); ++y) {
                std::memcpy(result.scanLine(y), bytes + rowBytes * static_cast<std::size_t>(y), rowBytes);
            }
        } else {
            *error = QObject::tr("Could not allocate the export frame.");
        }
        release(ticket.output);
        *output = std::move(result);
        return !output->isNull();
    }

    VulkanMaskCache::Statistics maskCacheStatistics() const {
        return effectProcessor_ ? effectProcessor_->cacheStatistics() : VulkanMaskCache::Statistics();
    }

    bool isLost() const { return context_ && context_->isLost(); }
    VulkanContext::Queue queue() const { return queue_; }

    QString deviceName() const { return context_ ? context_->deviceName() : QString(); }

    QString colorPath() const {
        if (settings_.program) {
            return QStringLiteral("OpenColorIO shader");
        }
        if (settings_.color.toWorking || settings_.color.toOutput) {
            return QStringLiteral("3D LUT %1\u00b3").arg(lutSize_);
        }
        return QStringLiteral("none");
    }

private:
    // --- Setup -------------------------------------------------------------------

    bool initialize(QString* error) {
        context_ = VulkanContext::shared(error);
        if (!context_) {
            return false;
        }
        device_ = context_->device();
        memory_ = std::make_unique<ExportMemory>(context_);
        VkFormatProperties properties{};
        vkGetPhysicalDeviceFormatProperties(context_->physicalDevice(), VK_FORMAT_R32G32B32A32_SFLOAT,
                                            &properties);
        if ((properties.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) == 0) {
            *error = QObject::tr("The Vulkan device cannot store RGBA32F images.");
            return false;
        }

        const auto binding = [](std::uint32_t index, VkDescriptorType type) {
            return VkDescriptorSetLayoutBinding{index, type, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        };
        // Export: working image, LUTs, output, input.
        const VkDescriptorSetLayoutBinding exportBindings[] = {
            binding(0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE), binding(1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER),
            binding(2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER), binding(3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)};
        // Conversion (the viewer's shader, RGBA32F variant).
        const VkDescriptorSetLayoutBinding convertBindings[] = {
            binding(0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER), binding(1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)};
        const VkDescriptorSetLayoutBinding packBindings[] = {
            binding(0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER), binding(1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)};
        if (!createLayout(exportBindings, 4, sizeof(ExportParameters), &exportSetLayout_, &exportLayout_, error) ||
            !createLayout(convertBindings, 2, VideoConvert::PushConstantInts * sizeof(std::int32_t),
                          &convertSetLayout_, &convertLayout_, error) ||
            !createLayout(packBindings, 2, sizeof(PackParameters), &packSetLayout_, &packLayout_, error) ||
            !createPipeline(QStringLiteral("video_export.comp.spv"), exportLayout_, &exportPipeline_, error) ||
            !createPipeline(QStringLiteral("video_convert.rgba32f.comp.spv"), convertLayout_, &convertPipeline_,
                            error) ||
            !createPipeline(QStringLiteral("export_pack.comp.spv"), packLayout_, &packPipeline_, error)) {
            return false;
        }

        VkCommandPoolCreateInfo commandPoolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        commandPoolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        commandPoolInfo.queueFamilyIndex = context_->queueFamily();
        VkResult result = vkCreateCommandPool(device_, &commandPoolInfo, nullptr, &commandPool_);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreateCommandPool (export)", result);
            return false;
        }
        for (FrameSlot& slot : slots_) {
            VkCommandBufferAllocateInfo commandInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            commandInfo.commandPool = commandPool_;
            commandInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            commandInfo.commandBufferCount = 1;
            const VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            result = vkAllocateCommandBuffers(device_, &commandInfo, &slot.command);
            if (result == VK_SUCCESS) {
                result = vkCreateFence(device_, &fenceInfo, nullptr, &slot.fence);
            }
            if (result != VK_SUCCESS) {
                *error = VulkanContext::vkFailure("export frame slots", result);
                return false;
            }
        }
        effectTimer_.create(*context_, FramesInFlight);
        freeSlots_.reset(FramesInFlight);
        ready_ = true;
        qCInfo(lcExport).noquote() << "GPU export on" << context_->deviceName();
        return true;
    }

    // The buffers finished frames are held in, and what they are made from.
    bool createOutputs(QString* error) {
        const QSize size = settings_.outputSize;
        const VkDeviceSize frameBytes = static_cast<VkDeviceSize>(size.width()) *
                                        static_cast<VkDeviceSize>(size.height()) *
                                        static_cast<VkDeviceSize>(bytesPerPixel(settings_.outputBits));
        const VkDeviceSize sampleBytes =
            settings_.layout ? static_cast<VkDeviceSize>(settings_.layout->planes(size).bytes) : 0;
        if (std::max(frameBytes, sampleBytes) > context_->limits().maxStorageBufferRange) {
            *error = QObject::tr("The export frame exceeds the Vulkan storage-buffer limit.");
            return false;
        }
        const VkDeviceSize heldBytes = settings_.layout ? sampleBytes : frameBytes;
        const auto kind = settings_.shareOutputs ? ExportMemory::Kind::Shared : ExportMemory::Kind::Readback;
        const auto count = static_cast<std::size_t>(settings_.outputs);
        if (outputs_.size() != count || outputs_.front().capacity != heldBytes || outputKind_ != kind) {
            for (ExportBuffer& output : outputs_) {
                memory_->destroy(&output);
            }
            outputs_.assign(count, {});
            outputKind_ = kind;
            for (ExportBuffer& output : outputs_) {
                if (!memory_->create(&output, heldBytes, kind, error)) {
                    return false;
                }
            }
        }
        freeOutputs_.reset(settings_.outputs);
        freeSlots_.reset(FramesInFlight);
        // The shaders write device-local memory; one copy moves the frame to
        // host memory (scattered shader writes over PCIe are ~30x slower).
        return ensureBuffer(frame_, frameBytes, ExportMemory::Kind::Device, error) &&
               (!packs() || settings_.shareOutputs ||
                ensureBuffer(samples_, sampleBytes, ExportMemory::Kind::Device, error));
    }

    bool createLayout(const VkDescriptorSetLayoutBinding* bindings, std::uint32_t count,
                      std::uint32_t pushBytes, VkDescriptorSetLayout* setLayout,
                      VkPipelineLayout* layout, QString* error) {
        VkDescriptorSetLayoutCreateInfo setInfo{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        setInfo.bindingCount = count;
        setInfo.pBindings = bindings;
        VkResult result = vkCreateDescriptorSetLayout(device_, &setInfo, nullptr, setLayout);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreateDescriptorSetLayout (export)", result);
            return false;
        }
        const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, pushBytes};
        VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        layoutInfo.setLayoutCount = 1;
        layoutInfo.pSetLayouts = setLayout;
        layoutInfo.pushConstantRangeCount = 1;
        layoutInfo.pPushConstantRanges = &range;
        result = vkCreatePipelineLayout(device_, &layoutInfo, nullptr, layout);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreatePipelineLayout (export)", result);
            return false;
        }
        return true;
    }

    bool createPipeline(const QString& shaderFile, VkPipelineLayout layout,
                        VkPipeline* pipeline, QString* error) {
        const QByteArray code = context_->loadShader(shaderFile, error);
        return !code.isEmpty() && createPipelineFromCode(code, layout, pipeline, error);
    }

    bool createPipelineFromCode(const QByteArray& code, VkPipelineLayout layout,
                                VkPipeline* pipeline, QString* error) {
        VkShaderModule module = context_->createShaderModule(code, error);
        if (module == VK_NULL_HANDLE) {
            return false;
        }
        VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        info.stage.module = module;
        info.stage.pName = "main";
        info.layout = layout;
        const VkResult result =
            vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &info, nullptr, pipeline);
        vkDestroyShaderModule(device_, module, nullptr);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreateComputePipelines (export)", result);
            return false;
        }
        return true;
    }

    // --- OpenColorIO shader stages ----------------------------------------------------

    // Inserts OCIO's code into the export shader, compiles it and creates the
    // pipeline with descriptor sets 1 and 2 for the stage resources.
    bool buildProgramPipeline(QString* error) {
        destroyProgramPipeline();
        const QByteArray text = shaderText("video_export.comp").replace("// FX_SIGNAL_SOURCE", shaderText("transfer.glsl"));
        if (text.isEmpty()) {
            *error = QObject::tr("The export shader source is missing.");
            return false;
        }
        std::string source = text.toStdString();
        auto stages = std::make_unique<VulkanColorStages>(context_);
        if (!stages->create(*settings_.program, error)) {
            return false;
        }
        const std::string version = "#version 450\n";
        const std::string marker = "// FX_OCIO_SOURCE";
        const std::size_t versionAt = source.find(version);
        const std::size_t markerAt = source.find(marker);
        if (versionAt == std::string::npos || markerAt == std::string::npos) {
            *error = QObject::tr("The export shader has no color stage marker.");
            return false;
        }
        source.replace(markerAt, marker.size(), stages->shaderSource());
        source.insert(versionAt + version.size(), "#define FX_OCIO_STAGES\n");
        const QByteArray code = VulkanShaderCompiler::compileCompute(source, error);
        if (code.isEmpty()) {
            return false;
        }
        VkDescriptorSetLayout layouts[1 + VulkanColorStages::SetCount] = {exportSetLayout_};
        std::copy_n(stages->setLayouts(), VulkanColorStages::SetCount, layouts + 1);
        const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0,
                                        sizeof(ExportParameters)};
        VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        layoutInfo.setLayoutCount = 1 + VulkanColorStages::SetCount;
        layoutInfo.pSetLayouts = layouts;
        layoutInfo.pushConstantRangeCount = 1;
        layoutInfo.pPushConstantRanges = &range;
        const VkResult result =
            vkCreatePipelineLayout(device_, &layoutInfo, nullptr, &programLayout_);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkCreatePipelineLayout (OCIO export)", result);
            return false;
        }
        if (!createPipelineFromCode(code, programLayout_, &programPipeline_, error)) {
            return false;
        }
        colorStages_ = std::move(stages);
        program_ = settings_.program;
        qCInfo(lcExport) << "OpenColorIO GPU shader compiled for the export";
        return true;
    }

    void destroyProgramPipeline() {
        if (programPipeline_ != VK_NULL_HANDLE) {
            vkDestroyPipeline(device_, programPipeline_, nullptr);
            programPipeline_ = VK_NULL_HANDLE;
        }
        if (programLayout_ != VK_NULL_HANDLE) {
            vkDestroyPipelineLayout(device_, programLayout_, nullptr);
            programLayout_ = VK_NULL_HANDLE;
        }
        colorStages_.reset();
        program_.reset();
    }

    // --- Colour LUTs ---------------------------------------------------------------

    bool uploadLuts(QString* error) {
        const ColorPipelineLuts& color = settings_.color;
        const ColorLut3D* stages[] = {color.toWorking.get(), color.toOutput.get()};
        lutSize_ = 2;
        for (const ColorLut3D* stage : stages) {
            if (stage && stage->isValid()) {
                lutSize_ = stage->size;
            }
        }
        for (const ColorLut3D* stage : stages) {
            if (stage && (!stage->isValid() || stage->size != lutSize_)) {
                *error = QObject::tr("The export color stages have different LUT sizes.");
                return false;
            }
        }
        const std::size_t stageFloats = static_cast<std::size_t>(lutSize_) * lutSize_ * lutSize_ * 3;
        const VkDeviceSize bytes = static_cast<VkDeviceSize>(stageFloats * 2 * sizeof(float));
        // No frame is in flight: slot 0 is free for the copy.
        FrameSlot& slot = slots_.front();
        slot_ = &slot;
        if (!ensureBuffer(luts_, bytes, ExportMemory::Kind::Device, error) || !beginSlot(slot, error)) {
            return false;
        }
        ExportBuffer* upload = nextUpload(bytes, error);
        if (!upload) {
            return false;
        }
        auto* target = static_cast<float*>(upload->mapped);
        for (int index = 0; index < 2; ++index) {
            float* destination = target + stageFloats * static_cast<std::size_t>(index);
            if (stages[index]) {
                std::memcpy(destination, stages[index]->rgb.data(), stageFloats * sizeof(float));
            } else {
                std::fill(destination, destination + stageFloats, 0.0F);
            }
        }
        memory_->flush(*upload);
        const VkBufferCopy copy{0, 0, bytes};
        vkCmdCopyBuffer(slot.command, upload->buffer, luts_.buffer, 1, &copy);
        computeBarrier();
        if (!submitSlot(slot, error)) {
            return false;
        }
        drain();
        return true;
    }

    ExportParameters baseParameters(const QSize& sourceSize) const {
        ExportParameters parameters;
        parameters.sourceWidth = sourceSize.width();
        parameters.sourceHeight = sourceSize.height();
        parameters.outputWidth = settings_.outputSize.width();
        parameters.outputHeight = settings_.outputSize.height();
        // Fit with the aspect ratio kept and centred, as the CPU compositor.
        const QSize fitted = sourceSize.scaled(settings_.outputSize, Qt::KeepAspectRatio);
        parameters.contentWidth = std::max(1, fitted.width());
        parameters.contentHeight = std::max(1, fitted.height());
        parameters.contentX = (settings_.outputSize.width() - fitted.width()) / 2;
        parameters.contentY = (settings_.outputSize.height() - fitted.height()) / 2;
        parameters.alphaOutput = !settings_.alpha ? 0 : takesFrame() ? 2 : 1;
        parameters.outputBits = settings_.outputBits;
        parameters.lutSize = lutSize_;
        const auto stageMode = [](const ColorLut3D* stage) {
            return stage ? static_cast<std::int32_t>(stage->shaper.kind) : 0;
        };
        const ColorLut3D* toWorking = settings_.color.toWorking.get();
        const ColorLut3D* toOutput = settings_.color.toOutput.get();
        parameters.mode0 = stageMode(toWorking);
        parameters.mode1 = stageMode(toOutput);
        if (settings_.program) {
            // Only "stage 0 present" matters: the OCIO shader ignores the modes.
            parameters.mode0 = settings_.program->toWorking.identity ? 0 : 1;
            parameters.limiter = settings_.program->limiter;
        }
        parameters.offset0 = 0;
        parameters.offset1 = lutSize_ * lutSize_ * lutSize_ * 3;
        if (toWorking) {
            parameters.minimum0 = toWorking->shaper.minimum;
            parameters.maximum0 = toWorking->shaper.maximum;
        }
        if (toOutput) {
            parameters.minimum1 = toOutput->shaper.minimum;
            parameters.maximum1 = toOutput->shaper.maximum;
        }
        return parameters;
    }

    // --- Frame slots -----------------------------------------------------------------

    // The slot's last frame is done: everything it owns starts over.
    bool beginSlot(FrameSlot& slot, QString* error) {
        slot.submitted = false;
        slot.usedUploads = 0;
        slot.sources.clear();
        for (VkDescriptorPool pool : slot.descriptors.pools) {
            vkResetDescriptorPool(device_, pool, 0);
        }
        slot.descriptors.current = 0;
        if (slot.effects) {
            slot.effects->reset();
        }
        vkResetCommandBuffer(slot.command, 0);
        VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        const VkResult result = vkBeginCommandBuffer(slot.command, &info);
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("vkBeginCommandBuffer (export)", result);
            return false;
        }
        return true;
    }

    bool submitSlot(FrameSlot& slot, QString* error) {
        VkResult result = vkEndCommandBuffer(slot.command);
        if (result == VK_SUCCESS) {
            vkResetFences(device_, 1, &slot.fence);
            VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &slot.command;
            result = context_->submit(queue_, submit, slot.fence);
        }
        if (result != VK_SUCCESS) {
            *error = VulkanContext::vkFailure("export submission", result);
            return false;
        }
        slot.submitted = true;
        return true;
    }

    // Until the GPU has finished every submitted frame. Afterwards images and
    // buffers shared by the frames may go.
    void drain() {
        for (const FrameSlot& slot : slots_) {
            if (slot.submitted) {
                context_->wait(slot.fence);
            }
        }
    }

    // --- Recording -----------------------------------------------------------------

    // `*direct`: the chain only shows a picture that is on the device already.
    bool recordPicture(const std::vector<ExportFrameSource>& media, const EffectChain& chain, const QSize& fallback,
                       const PooledImage** result, std::shared_ptr<const DeviceImage>* direct, QString* error) {
        ++frameSerial_;
        const std::vector<EffectPass>& passes = chain.passes();
        // One picture as it is: no pass has anything to do.
        const bool plain = passes.size() == 1 && passes.front().kernel == EffectKernel::MediaSource && media.size() == 1 &&
                           !media.front().isNull();
        if (plain) {
            const std::shared_ptr<const VideoFrameDescriptor>& video = media.front().video;
            if (video && video->deviceImage && DeviceImageVulkan::usableOn(*video->deviceImage, device_)) {
                *direct = video->deviceImage;
                return true;
            }
            *result = recordSource(media.front(), error);
        } else {
            VulkanEffectProcessor::Layer start;
            if (!recordMedia(media, &start.media, error)) {
                return false;
            }
            QSize size = fallback;
            for (const VulkanEffectProcessor::Layer& layer : start.media) {
                if (!layer.size.isEmpty()) {
                    size = layer.size;
                    break;
                }
            }
            const PooledImage* blank = acquireImage(size, error);
            if (!blank) {
                return false;
            }
            toGeneral(blank->image.image);
            const VkClearColorValue transparent{};
            const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdClearColorImage(slot_->command, blank->image.image, VK_IMAGE_LAYOUT_GENERAL, &transparent, 1, &all);
            computeBarrier();
            start.view = blank->image.view;
            start.size = size;
            *result = blank;
            FrameComposition composition;
            composition.primary.effects = chain;
            if (!chain.isEmpty() && !recordEffects(composition, start, nullptr, result, error)) {
                return false;
            }
        }
        if (!*result) {
            return false;
        }
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(slot_->command, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &barrier,
                             0, nullptr, 0, nullptr);
        return true;
    }

    bool record(const ExportComposition& frame, int index, const ExportBuffer& output, QString* error) {
        ++frameSerial_;
        VkCommandBuffer command = slot_->command;
        // The canvas of a composition is the output frame.
        FrameComposition composition = frame.composition;
        composition.canvas = settings_.outputSize;
        composition.hasSecondary = composition.hasSecondary && !frame.secondary.isNull();
        const bool useCanvas = composition.usesCanvas();
        const bool useSecondary = useCanvas && composition.hasSecondary;

        // 1. Every source into its own RGBA32F working image, stage 0.
        VulkanEffectProcessor::Layer primary;
        VulkanEffectProcessor::Layer secondary;
        const PooledImage* source = recordSource(frame.primary, error);
        if (!source) {
            return false;
        }
        const PooledImage* result = source;
        primary = {source->image.view, source->image.size, nullptr, {}};
        if (!recordMedia(frame.primaryMedia, &primary.media, error)) {
            return false;
        }
        if (useSecondary) {
            const PooledImage* partner = recordSource(frame.secondary, error);
            if (!partner) {
                return false;
            }
            secondary = {partner->image.view, partner->image.size, nullptr, {}};
            if (!recordMedia(frame.secondaryMedia, &secondary.media, error)) {
                return false;
            }
        }
        computeBarrier();

        // 2. Working-space effects and grade: compute passes on the GPU, the
        //    same recording as the viewer. Nothing to do: no pass at all.
        effectTimer_.begin(command, static_cast<std::uint32_t>(index));
        if (!composition.isEmpty()) {
            if (!recordEffects(composition, primary, useSecondary ? &secondary : nullptr, &result, error)) {
                return false;
            }
        }
        computeBarrier();
        effectTimer_.end(command, static_cast<std::uint32_t>(index));

        // 3. Fit into the frame, stage 1, quantize.
        ExportParameters parameters = baseParameters(result->image.size);
        parameters.pass = 1;
        if (frame.data) {
            parameters.alphaOutput = 3;
        }
        const bool pack = packs();
        if (!dispatchExport(parameters, settings_.outputSize, result->image, frame_.buffer, error)) {
            return false;
        }
        computeBarrier();

        // 4. The encoder's samples, then to host memory (or they stay).
        const ExportBuffer& samples = settings_.shareOutputs ? output : samples_;
        if (pack && !dispatchPack(samples.buffer, error)) {
            return false;
        }
        if (!settings_.shareOutputs) {
            computeBarrier();
            const VkBufferCopy copy{0, 0, output.capacity};
            vkCmdCopyBuffer(command, pack ? samples_.buffer : frame_.buffer, output.buffer, 1, &copy);
            VkMemoryBarrier toHost{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                                 &toHost, 0, nullptr, 0, nullptr);
        }
        return true;
    }

    // Everything written before (transfer or compute, earlier frames
    // included) is visible to the next compute or transfer step.
    void computeBarrier() {
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                                VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        constexpr VkPipelineStageFlags stages =
            VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        vkCmdPipelineBarrier(slot_->command, stages, stages, 0, 1, &barrier, 0, nullptr, 0, nullptr);
    }

    // A pooled image with undefined content; the frame before may still use it.
    void toGeneral(VkImage image) {
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(slot_->command,
                             VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, // lent to the 3D side before
                             VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0,
                             nullptr, 1, &barrier);
    }

    // The source in the working space: decoded YUV through the viewer's
    // conversion shaders and stage 0 in place, images unpacked by pass 2
    // (which applies stage 0 in the same pass). Null with *error.
    const PooledImage* recordSource(const ExportFrameSource& source, QString* error) {
        const VideoFrameDescriptor* video = source.video.get();
        const bool working = source.isWorking(); // then stage 0 is skipped
        if (video && video->deviceImage) {
            // A device image of another device (never in the app): through the CPU.
            ExportFrameSource copy;
            copy.image = video->deviceImage->readback(error);
            copy.workingSpace = working;
            return copy.image.isNull() ? nullptr : recordSource(copy, error);
        }
        const QSize size = video ? video->outputSize() : source.image.size();
        if (size.isEmpty()) {
            *error = QObject::tr("The export source frame has no size.");
            return nullptr;
        }
        const PooledImage* target = acquireImage(size, error);
        if (!target) {
            return nullptr;
        }
        toGeneral(target->image.image);
        ExportParameters parameters = baseParameters(size);
        if (working) {
            parameters.mode0 = 0; // no second input transform
        }
        if (video) {
            if (!recordVideoConversion(source.video, target->image, error)) {
                return nullptr;
            }
            if (parameters.mode0 != 0) {
                computeBarrier();
                if (!dispatchExport(parameters, size, target->image, VK_NULL_HANDLE, error)) {
                    return nullptr;
                }
            }
            return target;
        }
        const ExportBuffer* upload = uploadImage(source.image, &parameters.inputBits, error);
        parameters.pass = 2;
        return upload && dispatchExport(parameters, size, target->image, upload->buffer, error) ? target : nullptr;
    }

    // Media node pictures; a null source is an empty layer (transparent).
    bool recordMedia(const std::vector<ExportFrameSource>& sources,
                     std::vector<VulkanEffectProcessor::Layer>* layers, QString* error) {
        layers->reserve(sources.size());
        for (const ExportFrameSource& source : sources) {
            VulkanEffectProcessor::Layer layer;
            if (source.video && source.video->deviceImage &&
                DeviceImageVulkan::usableOn(*source.video->deviceImage, device_)) {
                // Already on this GPU in the working space (3D render): sampled
                // in place, no upload, no stage 0.
                layer = {DeviceImageVulkan::view(*source.video->deviceImage), source.video->outputSize(), nullptr, {}};
                slot_->sources.push_back(source.video);
            } else if (!source.isNull()) {
                const PooledImage* image = recordSource(source, error);
                if (!image) {
                    return false;
                }
                layer = {image->image.view, image->image.size, nullptr, {}};
            }
            layers->push_back(layer);
        }
        return true;
    }

    // What the images of the effects may take: free memory plus the pooled
    // images this frame does not use yet, with a reserve for the driver.
    std::uint64_t effectMemory() const {
        if (settings_.effectMemory > 0) {
            return settings_.effectMemory;
        }
        std::uint64_t pooled = 0;
        for (const auto& entry : images_) {
            if (entry->lastFrame != frameSerial_ && entry->lent.expired()) {
                pooled += static_cast<std::uint64_t>(entry->image.size.width()) *
                          static_cast<std::uint64_t>(entry->image.size.height()) * 16;
            }
        }
        const std::uint64_t free = context_->availableDeviceMemory() + pooled;
        return free - free / 8;
    }

    // Composition on the GPU (VulkanEffectProcessor). `*result` becomes the
    // image that holds it; it stays if no pass was needed.
    bool recordEffects(const FrameComposition& composition, const VulkanEffectProcessor::Layer& primary,
                       const VulkanEffectProcessor::Layer* secondary, const PooledImage** result,
                       QString* error) {
        if (!effectProcessor_) {
            effectProcessor_ = VulkanEffectProcessor::create(context_, error);
        }
        if (effectProcessor_ && !slot_->effects) {
            slot_->effects = effectProcessor_->createFrame(error);
        }
        if (!slot_->effects) {
            return false;
        }
        const VulkanEffectProcessor::AcquireImage acquire =
            [this](const QSize& size, VulkanEffectProcessor::Image* image, QString* acquireError) {
                const PooledImage* pooled = acquireImage(size, acquireError);
                if (pooled) {
                    *image = {pooled->image.image, pooled->image.view};
                }
                return pooled != nullptr;
            };
        VulkanEffectProcessor::Result processed;
        if (!effectProcessor_->recordComposition(slot_->command, *slot_->effects, composition, primary, secondary,
                                                 acquire, VulkanEffectProcessor::Format::Rgba32F, effectMemory(),
                                                 &processed, error)) {
            return false;
        }
        if (processed.written) {
            const auto found = std::find_if(images_.begin(), images_.end(), [&processed](const auto& entry) {
                return entry->image.image == processed.image.image;
            });
            if (found == images_.end()) {
                *error = QObject::tr("The effects returned an unknown image.");
                return false;
            }
            *result = found->get();
        }
        return true;
    }

    // A set of the slot's arena.
    VkDescriptorSet allocateSet(VkDescriptorSetLayout layout, QString* error) {
        DescriptorArena& arena = slot_->descriptors;
        VkResult result = VK_SUCCESS;
        for (;; ++arena.current) {
            if (arena.current == arena.pools.size()) {
                constexpr std::uint32_t Sets = DescriptorArena::SetsPerPool;
                const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, Sets},
                                                      {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3 * Sets}};
                VkDescriptorPoolCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
                info.maxSets = Sets;
                info.poolSizeCount = 2;
                info.pPoolSizes = sizes;
                VkDescriptorPool pool = VK_NULL_HANDLE;
                result = vkCreateDescriptorPool(device_, &info, nullptr, &pool);
                if (result != VK_SUCCESS) {
                    break;
                }
                arena.pools.push_back(pool);
            }
            VkDescriptorSetAllocateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            info.descriptorPool = arena.pools[arena.current];
            info.descriptorSetCount = 1;
            info.pSetLayouts = &layout;
            VkDescriptorSet set = VK_NULL_HANDLE;
            const bool fresh = arena.current + 1 == arena.pools.size();
            result = vkAllocateDescriptorSets(device_, &info, &set);
            if (result == VK_SUCCESS) {
                return set;
            }
            if (fresh && result != VK_ERROR_OUT_OF_POOL_MEMORY && result != VK_ERROR_FRAGMENTED_POOL) {
                break;
            }
        }
        *error = VulkanContext::vkFailure("descriptor sets (export)", result);
        return VK_NULL_HANDLE;
    }

    void writeImage(VkDescriptorSet set, std::uint32_t binding, VkImageView view) {
        const VkDescriptorImageInfo info{VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = set;
        write.dstBinding = binding;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        write.pImageInfo = &info;
        vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
    }

    void writeBuffer(VkDescriptorSet set, std::uint32_t binding, VkBuffer buffer) {
        const VkDescriptorBufferInfo info{buffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = set;
        write.dstBinding = binding;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &info;
        vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
    }

    // A pass of video_export.comp over `size` pixels. `buffer`: the input of
    // pass 2 or the output of pass 1 (pass 0 has none).
    bool dispatchExport(const ExportParameters& parameters, const QSize& size, const ExportImage& image,
                        VkBuffer buffer, QString* error) {
        const VkDescriptorSet set = allocateSet(exportSetLayout_, error);
        if (set == VK_NULL_HANDLE) {
            return false;
        }
        // Bindings a pass does not touch still have to be valid.
        writeImage(set, 0, image.view);
        writeBuffer(set, 1, luts_.buffer);
        writeBuffer(set, 2, parameters.pass == 1 ? buffer : frame_.buffer);
        writeBuffer(set, 3, parameters.pass == 2 ? buffer : frame_.buffer);
        const bool useProgram = settings_.program != nullptr;
        const VkPipelineLayout layout = useProgram ? programLayout_ : exportLayout_;
        VkCommandBuffer command = slot_->command;
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, useProgram ? programPipeline_ : exportPipeline_);
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
        if (useProgram) {
            colorStages_->bind(command, layout);
        }
        vkCmdPushConstants(command, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(parameters), &parameters);
        dispatch(size, 8, 8);
        return true;
    }

    bool takesFrame() const { return settings_.layout && settings_.layout->model == ExportPixelLayout::Model::Rgba; }
    // The encoder wants other samples than the frame has.
    bool packs() const { return settings_.layout && !takesFrame(); }

    // frame_ -> `samples` in the encoder's layout.
    bool dispatchPack(VkBuffer samples, QString* error) {
        const VkDescriptorSet set = allocateSet(packSetLayout_, error);
        if (set == VK_NULL_HANDLE) {
            return false;
        }
        writeBuffer(set, 0, frame_.buffer);
        writeBuffer(set, 1, samples);
        const ExportPixelLayout& layout = *settings_.layout;
        const QSize size = settings_.outputSize;
        const ExportPixelLayout::Planes planes = layout.planes(size);
        PackParameters parameters;
        parameters.width = size.width();
        parameters.height = size.height();
        parameters.model = static_cast<std::int32_t>(layout.model);
        parameters.bits = layout.bits;
        parameters.sampleShift = layout.sampleShift;
        parameters.chromaShiftX = layout.chromaShiftX;
        parameters.chromaShiftY = layout.chromaShiftY;
        parameters.interleaved = layout.interleavedChroma ? 1 : 0;
        parameters.weights = layout.weights;
        for (std::size_t plane = 0; plane < 4; ++plane) {
            parameters.offset[plane] = planes.offset[plane] / 4;
            parameters.stride[plane] = planes.stride[plane] / 4;
        }
        VkCommandBuffer command = slot_->command;
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, packPipeline_);
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, packLayout_, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(command, packLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(parameters), &parameters);
        dispatch(size, 8 * 16, 2 * 16); // blocks of 8 x 2 pixels, 16 x 16 per group
        return true;
    }

    void dispatch(const QSize& size, int groupWidth, int groupHeight) {
        vkCmdDispatch(slot_->command, static_cast<std::uint32_t>((size.width() + groupWidth - 1) / groupWidth),
                      static_cast<std::uint32_t>((size.height() + groupHeight - 1) / groupHeight), 1);
    }

    bool recordVideoConversion(const std::shared_ptr<const VideoFrameDescriptor>& source,
                               const ExportImage& target, QString* error) {
        const VideoFrameDescriptor& frame = *source;
        const VkDeviceSize limit = context_->limits().maxStorageBufferRange;
        VkBuffer input = VK_NULL_HANDLE;
        VideoConvert::PlaneOffsets offsets = VideoConvert::packedOffsets(frame);
        if (settings_.framePool && frame.planeData.isEmpty() && frame.planeBlock && frame.planeBlock->size <= limit) {
            input = settings_.framePool->bufferFor(frame.planeBlock.get());
        }
        if (input != VK_NULL_HANDLE) {
            // The decoder wrote into GPU-readable memory: nothing to copy.
            offsets = VideoConvert::blockOffsets(frame);
            if (!settings_.framePool->flush(frame.planeBlock.get(), error)) {
                return false;
            }
            slot_->sources.push_back(source);
        } else {
            const auto size = static_cast<VkDeviceSize>(frame.uploadSizeBytes());
            if (size == 0 || size > limit) {
                *error = QObject::tr("The export source frame exceeds the Vulkan buffer limit.");
                return false;
            }
            const ExportBuffer* upload = nextUpload(size, error);
            if (!upload) {
                return false;
            }
            VideoConvert::copyPlanes(frame, static_cast<char*>(upload->mapped));
            memory_->flush(*upload);
            input = upload->buffer;
        }
        const VkDescriptorSet set = allocateSet(convertSetLayout_, error);
        if (set == VK_NULL_HANDLE) {
            return false;
        }
        writeBuffer(set, 0, input);
        writeImage(set, 1, target.view);
        const VideoConvert::PushConstants parameters = VideoConvert::pushConstants(frame, offsets);
        VkCommandBuffer command = slot_->command;
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, convertPipeline_);
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, convertLayout_, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(command, convertLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(parameters),
                           parameters.data());
        dispatch(frame.outputSize(), 8, 8);
        return true;
    }

    // An image at its own depth (straight alpha); pass 2 unpacks it.
    const ExportBuffer* uploadImage(const QImage& image, std::int32_t* bits, QString* error) {
        QImage::Format format = QImage::Format_RGBA8888;
        *bits = 8;
        const QPixelFormat pixelFormat = image.pixelFormat();
        if (pixelFormat.typeInterpretation() == QPixelFormat::FloatingPoint) {
            format = QImage::Format_RGBA32FPx4;
            *bits = 32;
        } else if (image.depth() > 32) {
            format = QImage::Format_RGBA64;
            *bits = 16;
        }
        const QImage pixels = image.convertToFormat(format);
        if (pixels.isNull()) {
            *error = QObject::tr("Could not convert the export source image.");
            return nullptr;
        }
        const std::size_t rowBytes =
            static_cast<std::size_t>(pixels.width()) * static_cast<std::size_t>(*bits / 2);
        const VkDeviceSize size =
            static_cast<VkDeviceSize>(rowBytes) * static_cast<VkDeviceSize>(pixels.height());
        if (size > context_->limits().maxStorageBufferRange) {
            *error = QObject::tr("The export source frame exceeds the Vulkan buffer limit.");
            return nullptr;
        }
        const ExportBuffer* upload = nextUpload(size, error);
        if (!upload) {
            return nullptr;
        }
        auto* target = static_cast<char*>(upload->mapped);
        for (int y = 0; y < pixels.height(); ++y) {
            std::memcpy(target + rowBytes * static_cast<std::size_t>(y), pixels.constScanLine(y), rowBytes);
        }
        memory_->flush(*upload);
        return upload;
    }

    // --- Resources -----------------------------------------------------------------

    // The next upload buffer of the slot, grown to `size`. Only this slot's
    // finished frame used it.
    ExportBuffer* nextUpload(VkDeviceSize size, QString* error) {
        if (slot_->usedUploads == slot_->uploads.size()) {
            slot_->uploads.emplace_back();
        }
        ExportBuffer& buffer = slot_->uploads[slot_->usedUploads++];
        if (buffer.capacity < size) {
            memory_->destroy(&buffer);
            if (!memory_->create(&buffer, size, ExportMemory::Kind::Upload, error)) {
                return nullptr;
            }
        }
        return &buffer;
    }

    // Grows a buffer the frames share; only while no frame is in flight.
    bool ensureBuffer(ExportBuffer& buffer, VkDeviceSize size, ExportMemory::Kind kind, QString* error) {
        if (buffer.capacity >= size) {
            return true;
        }
        memory_->destroy(&buffer);
        return memory_->create(&buffer, size, kind, error);
    }

    // An image no other step of this frame uses. The frames share the pool:
    // the GPU runs them one after the other (toGeneral orders them).
    const PooledImage* acquireImage(const QSize& size, QString* error) {
        for (const auto& entry : images_) {
            if (entry->lastFrame != frameSerial_ && entry->image.size == size && entry->lent.expired()) {
                entry->lastFrame = frameSerial_;
                return entry.get();
            }
        }
        dropImages(ImageLifetimeFrames);
        const std::uint32_t limit = context_->limits().maxImageDimension2D;
        if (static_cast<std::uint32_t>(std::max(size.width(), size.height())) > limit) {
            *error = QObject::tr("The picture (%1 x %2) exceeds the Vulkan image limit of %3 pixels.")
                         .arg(size.width()).arg(size.height()).arg(limit);
            return nullptr;
        }
        auto entry = std::make_unique<PooledImage>();
        entry->lastFrame = frameSerial_;
        if (!memory_->create(&entry->image, size, error)) {
            // Out of memory: without the images only earlier frames needed.
            dropImages(0);
            error->clear();
            if (!memory_->create(&entry->image, size, error)) {
                return nullptr;
            }
        }
        images_.push_back(std::move(entry));
        return images_.back().get();
    }

    // Destroys images unused for more than `age` frames (never this frame's).
    void dropImages(quint64 age) {
        const auto old = [this, age](const std::unique_ptr<PooledImage>& entry) {
            return frameSerial_ - entry->lastFrame > age && entry->lent.expired();
        };
        if (std::none_of(images_.begin(), images_.end(), old)) {
            return;
        }
        drain();
        const auto first = std::stable_partition(images_.begin(), images_.end(),
                                                 [&old](const auto& entry) { return !old(entry); });
        for (auto entry = first; entry != images_.end(); ++entry) {
            memory_->destroy(&(*entry)->image);
        }
        images_.erase(first, images_.end());
    }

    void destroy() {
        if (device_ == VK_NULL_HANDLE) {
            return;
        }
        drain();
        destroyProgramPipeline();
        for (FrameSlot& slot : slots_) {
            slot.effects.reset();
            slot.sources.clear();
            for (VkDescriptorPool pool : slot.descriptors.pools) {
                vkDestroyDescriptorPool(device_, pool, nullptr);
            }
            for (ExportBuffer& upload : slot.uploads) {
                memory_->destroy(&upload);
            }
            if (slot.fence != VK_NULL_HANDLE) {
                vkDestroyFence(device_, slot.fence, nullptr);
            }
        }
        effectProcessor_.reset();
        for (const auto& entry : images_) {
            memory_->destroy(&entry->image);
        }
        for (ExportBuffer& output : outputs_) {
            memory_->destroy(&output);
        }
        for (ExportBuffer* buffer : {&frame_, &samples_, &luts_}) {
            memory_->destroy(buffer);
        }
        for (VkPipeline pipeline : {exportPipeline_, convertPipeline_, packPipeline_}) {
            if (pipeline != VK_NULL_HANDLE) {
                vkDestroyPipeline(device_, pipeline, nullptr);
            }
        }
        for (VkPipelineLayout layout : {exportLayout_, convertLayout_, packLayout_}) {
            if (layout != VK_NULL_HANDLE) {
                vkDestroyPipelineLayout(device_, layout, nullptr);
            }
        }
        for (VkDescriptorSetLayout layout : {exportSetLayout_, convertSetLayout_, packSetLayout_}) {
            if (layout != VK_NULL_HANDLE) {
                vkDestroyDescriptorSetLayout(device_, layout, nullptr);
            }
        }
        if (commandPool_ != VK_NULL_HANDLE) {
            vkDestroyCommandPool(device_, commandPool_, nullptr);
        }
        device_ = VK_NULL_HANDLE;
    }

    // Pooled images stay this many frames without use.
    static constexpr quint64 ImageLifetimeFrames = 32;

    const VulkanContext::Queue queue_;
    std::shared_ptr<VulkanContext> context_;
    std::unique_ptr<ExportMemory> memory_;
    VkDevice device_ = VK_NULL_HANDLE;
    ExportRenderSettings settings_;
    bool ready_ = false;
    int lutSize_ = 2;
    VkDescriptorSetLayout exportSetLayout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout convertSetLayout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout packSetLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout exportLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout convertLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout packLayout_ = VK_NULL_HANDLE;
    VkPipeline exportPipeline_ = VK_NULL_HANDLE;
    VkPipeline convertPipeline_ = VK_NULL_HANDLE;
    VkPipeline packPipeline_ = VK_NULL_HANDLE;
    // OpenColorIO shader variant of the export pipeline (sets 0..2).
    std::shared_ptr<const ColorGpuProgram> program_;
    std::unique_ptr<VulkanColorStages> colorStages_;
    VkPipelineLayout programLayout_ = VK_NULL_HANDLE;
    VkPipeline programPipeline_ = VK_NULL_HANDLE;
    VkCommandPool commandPool_ = VK_NULL_HANDLE;
    GpuTimer effectTimer_; // Probe::GpuEffects

    std::array<FrameSlot, FramesInFlight> slots_;
    FrameSlot* slot_ = nullptr; // being recorded
    int nextPicture_ = 0;       // renderPicture(): the slot used last
    IndexPool freeSlots_;
    std::unique_ptr<VulkanEffectProcessor> effectProcessor_;
    // Working images of every size, shared by the frames in flight.
    std::vector<std::unique_ptr<PooledImage>> images_;
    quint64 frameSerial_ = 0;
    ExportBuffer luts_;
    ExportBuffer frame_;   // the quantized picture, written by pass 1
    ExportBuffer samples_; // the encoder's samples before the copy to an output
    std::vector<ExportBuffer> outputs_;
    ExportMemory::Kind outputKind_ = ExportMemory::Kind::Readback;
    IndexPool freeOutputs_;
};

VulkanExportRenderer::VulkanExportRenderer(VulkanContext::Queue queue)
    : impl_(std::make_shared<Impl>(queue)) {}

VulkanExportRenderer::~VulkanExportRenderer() = default;

bool VulkanExportRenderer::configure(const ExportRenderSettings& settings, QString* error) {
    if (impl_->isLost()) {
        impl_ = std::make_shared<Impl>(impl_->queue()); // the driver crashed; pictures keep the old one
    }
    return impl_->configure(settings, error);
}

bool VulkanExportRenderer::configure(ExportRenderSettings settings, const ColorTransformRequest& color, QString* error) {
    const ColorManagement& management = ColorManagement::instance();
    if (!management.isIdentity(color)) {
        // First choice: OpenColorIO's own GPU shader (exact).
        auto program = std::make_shared<ColorGpuProgram>();
        if (management.gpuProgram(color, program.get(), error)) {
            settings.program = program;
            if (configure(settings, error)) {
                return true;
            }
        }
        // Fallback: the stages baked into the largest LUT lattice, interpolated
        // in float in the shader.
        qCWarning(lcExport).noquote() << "OpenColorIO GPU shader unavailable, using baked LUTs:" << *error;
        error->clear();
        settings.program.reset();
        settings.color = management.bakePipeline(color, ColorLut3D::ExportSize, error);
    }
    return error->isEmpty() && configure(settings, error);
}

std::shared_ptr<const DeviceImage> VulkanExportRenderer::renderPicture(const std::vector<ExportFrameSource>& media,
                                                                       const EffectChain& chain, const QSize& fallback,
                                                                       QString* error) {
    return impl_->renderPicture(media, chain, fallback, error);
}

bool VulkanExportRenderer::submit(const ExportComposition& frame, Ticket* ticket, QString* error) {
    return impl_->submit(frame, ticket, error);
}

bool VulkanExportRenderer::finish(const Ticket& ticket, ExportPlanes* planes, QString* error) {
    return impl_->finish(ticket, planes, error);
}

void VulkanExportRenderer::release(int output) noexcept { impl_->release(output); }

void VulkanExportRenderer::interrupt() noexcept { impl_->interrupt(); }

bool VulkanExportRenderer::render(const ExportComposition& frame, QImage* output, QString* error) {
    return impl_->render(frame, output, error);
}

bool VulkanExportRenderer::render(const ExportFrameSource& source, const EffectChain& effects,
                                  QImage* output, QString* error) {
    ExportComposition frame;
    frame.primary = source;
    frame.composition.primary.effects = effects;
    return impl_->render(frame, output, error);
}

QString VulkanExportRenderer::deviceName() const { return impl_->deviceName(); }

QString VulkanExportRenderer::colorPath() const { return impl_->colorPath(); }

VulkanMaskCache::Statistics VulkanExportRenderer::maskCacheStatistics() const {
    return impl_->maskCacheStatistics();
}
