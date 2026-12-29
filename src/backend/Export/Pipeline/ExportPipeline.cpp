#include "ExportPipeline.h"

#include "backend/Export/Render/ExportPictureRenderer.h"

#include "backend/Captions/CaptionText.h"
#include "backend/Export/Encode/ExrSequenceWriter.h"
#include "backend/Export/Encode/FFmpegVideoEncoder.h"
#include "backend/Export/Encode/PartedVideoEncoder.h"
#include "backend/Export/Render/CpuExportRenderer.h"
#include "backend/Memory/MemoryTierManager.h"
#include "backend/RenderCore/Device/DriverGuard.h"
#include "backend/RenderCore/Device/GpuWatch.h"
#include "backend/RenderCore/Device/VulkanContext.h"
#include "backend/RenderCore/Frames/VulkanHostFramePool.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QObject>
#include <QSaveFile>

#include <algorithm>

Q_LOGGING_CATEGORY(lcExportPipeline, "fx.export.pipeline")

namespace {

// Decoded frames on their way: two in the ring, one in each stage, and as
// many again for dissolves and the reference frames of the decoders.
constexpr std::size_t DecodeMemoryBytes = std::size_t{1536} * 1024 * 1024;

// The same for float pictures of a large format: what does not fit is copied
// into upload memory, which takes twice as much.
std::size_t decodeMemory(const QSize& size) {
    constexpr std::size_t Pictures = 6;
    return std::max(DecodeMemoryBytes, Pictures * 16 * static_cast<std::size_t>(size.width()) * static_cast<std::size_t>(size.height()));
}

double seconds(std::int64_t ns) { return static_cast<double>(ns) / 1e9; }

// Per channel, before the encoder: pictures in EXR files are rendered in
// float, whatever they are stored in.
int renderedBits(const ExportFormat& format) {
    return exportCodecSpec(format.codec).imageSequence ? 32 : format.bitDepth;
}

std::unique_ptr<VideoEncoder> encoderFor(const ExportPipelineSettings& settings) {
    if (exportCodecSpec(settings.format.codec).imageSequence) {
        return std::make_unique<ExrSequenceWriter>(settings.color.outputColorSpace);
    }
    if (!settings.partsKey.isEmpty()) {
        return std::make_unique<PartedVideoEncoder>(settings.partsKey, PartedVideoEncoder::Limits::of(settings.parts, settings.partSeconds, settings.totalFrames));
    }
    return std::make_unique<FFmpegVideoEncoder>();
}

} // namespace

ExportPipeline::ExportPipeline(ExportPipelineSettings settings, std::unique_ptr<ExportFrameProducer> producer,
                               Events events)
    : settings_(std::move(settings)), producer_(std::move(producer)), events_(std::move(events)),
      simulated_(settings_.simulations),
      cpu_(std::make_unique<CpuExportRenderer>(settings_.color, settings_.format.resolution,
                                               renderedBits(settings_.format), settings_.format.alpha)),
      stallListener_(GpuWatch::instance().listen([status = events_.status](const std::optional<GpuWatch::Stall>& stall) {
          status(stall ? GpuWatch::describe(*stall) : QObject::tr("The GPU goes on."));
      })) {}

ExportPipeline::~ExportPipeline() {
    GpuWatch::instance().leave(stallListener_);
    cancel();
    if (encodeThread_.joinable()) {
        encodeThread_.join(); // joins the other two
    }
    if (caches_) {
        caches_->holdBack(0);
    }
}

void ExportPipeline::start() {
    if (settings_.mostHostBytes > 0) {
        caches_ = MemoryTierManager::shared();
        held_ = settings_.mostHostBytes;
        caches_->holdBack(held_);
    }
    if (settings_.gpu) {
        QString error;
        context_ = VulkanContext::shared(&error);
        if (context_) {
            memory_ = std::make_shared<VulkanHostFramePool>(context_, decodeMemory(settings_.format.resolution));
            gpu_ = std::make_unique<VulkanExportRenderer>();
        } else {
            qCInfo(lcExportPipeline).noquote() << "No Vulkan device, exporting on the CPU:" << error;
        }
    }
    decodeThread_ = std::thread([this] { decode(); });
    renderThread_ = std::thread([this] { render(); });
    encodeThread_ = std::thread([this] { encode(); });
}

void ExportPipeline::cancel() noexcept {
    if (!stopping_.load(std::memory_order_acquire)) {
        cancelled_.store(true, std::memory_order_release);
        stop();
    }
}

void ExportPipeline::stop() noexcept {
    stopping_.store(true, std::memory_order_release);
    prepared_.abort();
    opened_.abort();
    decoded_.abort();
    rendered_.abort();
    if (gpu_) {
        gpu_->interrupt();
    }
}

void ExportPipeline::fail(const QString& error) {
    {
        const std::lock_guard<std::mutex> lock(errorMutex_);
        if (error_.isEmpty()) {
            error_ = error;
        }
    }
    stop();
}

// --- Stage 1 ---------------------------------------------------------------------

void ExportPipeline::decode() {
    std::size_t layers = 0;
    if (!prepared_.pop(&layers)) {
        return;
    }
    QString error;
    for (qint64 frame = first_; frame < settings_.totalFrames; ++frame) {
        for (std::size_t layer = 0; layer < layers; ++layer) {
            ExportJob job;
            job.frame = frame;
            job.last = layer + 1 == layers;
            if (!producer_->produce(frame, layer, memory_, &job, &error)) {
                fail(error);
                return;
            }
            if (!decoded_.push(std::move(job))) {
                return;
            }
        }
    }
    decoded_.close();
}

// --- Stage 2 ---------------------------------------------------------------------

bool ExportPipeline::configureRenderer(const Encoder& encoder) {
    if (!gpu_ || !encoder.layout) {
        return false;
    }
    ExportRenderSettings settings;
    settings.outputSize = settings_.format.resolution;
    settings.outputBits = std::max(16, encoder.layout->bits);
    settings.alpha = settings_.format.alpha;
    settings.framePool = memory_;
    settings.layout = encoder.layout;
    // One being encoded, one waiting for it, one being rendered.
    settings.outputs = std::min(IndexPool::Maximum, VulkanExportRenderer::FramesInFlight + encoder.heldFrames);
    settings.shareOutputs = encoder.deviceMemory;
    QString error;
    if (gpu_->configure(std::move(settings), settings_.color, &error)) {
        return true;
    }
    events_.status(QObject::tr("GPU export unavailable; using CPU rendering: %1").arg(error));
    return false;
}

SceneFrameSource& ExportPipeline::scenes() {
    if (!scenes_) {
        scenes_ = std::make_unique<SceneFrameSource>(std::make_unique<ExportPictureRenderer>(VulkanContext::Queue::Graphics, memory_),
                                                     VulkanContext::Queue::Graphics, context_);
        scenes_->setSettings(settings_.scenes);
        scenes_->adoptSimulations(simulated_);
        simulated_.reset();
    }
    return *scenes_;
}

bool ExportPipeline::startOver(qint64 frame, const QString& why) {
    if (again_ == frame || stopping_.load(std::memory_order_acquire) || (context_ && context_->isLost())) {
        return false;
    }
    again_ = frame;
    events_.status(QObject::tr("Frame %1 once more with less memory: %2").arg(frame).arg(why));
    qCWarning(lcExportPipeline).noquote() << "Frame" << frame << "is rendered again:" << why;
    simulated_ = scenes_ ? scenes_->takeSimulations() : nullptr;
    scenes_.reset();
    if (caches_) {
        held_ = std::max(held_ / 2, std::uint64_t(512) << 20);
        caches_->holdBack(held_);
    }
    return true;
}

std::shared_ptr<const DeepImage> ExportPipeline::samplesOf(const ExportJob& job, QString* error) {
    auto image = std::make_shared<DeepImage>();
    if (job.empty) {
        image->width = settings_.format.resolution.width();
        image->height = settings_.format.resolution.height();
        image->offsets.resize(image->pixels() + 1);
        return image;
    }
    if (!context_) {
        *error = QObject::tr("deep samples need a Vulkan device.");
        return nullptr;
    }
    EffectMediaRequest request = job.deep->request;
    const ColorTransformRequest& color = settings_.color;
    if (!color.outputColorSpace.isEmpty() && color.outputColorSpace != color.workingColorSpace) {
        auto converted = std::make_shared<DeepRecipe>(*request.deep);
        converted->nodes.push_back(DeepRecipeNode::conversion(static_cast<std::int32_t>(converted->nodes.size() - 1),
                                                              color.workingColorSpace.toStdString(), color.outputColorSpace.toStdString()));
        converted->finalize();
        request.deep = std::move(converted);
    }
    return scenes().samples(request, *job.deep->footage, image.get(), error) ? image : nullptr;
}

void ExportPipeline::render() {
    Encoder encoder;
    if (!opened_.pop(&encoder)) {
        return;
    }
    bool gpu = configureRenderer(encoder);
    QString gpuError; // why the CPU goes on
    ExportJob job;
    while (decoded_.pop(&job)) {
        for (const ExportJob::Scene& scene : job.scenes) {
            // On the GPU: sampled in place; the CPU path reads it back.
            ExportFrameSource& target =
                (scene.secondary ? job.picture.secondaryMedia : job.picture.primaryMedia)[scene.slot];
            QString missing;
            target.video = scenes().frame(scene.request, *scene.footage, &missing);
            if (!missing.isEmpty() && startOver(job.frame, missing)) {
                target.video = scenes().frame(scene.request, *scene.footage, &missing);
            }
            if (!missing.isEmpty()) { // no file with less than what was asked for
                fail(QObject::tr("Timeline frame %1, %2").arg(job.frame).arg(missing));
                return;
            }
            target.workingSpace = true;
        }
        const FrameComposition& composition = job.picture.composition;
        result_.usedEffects = result_.usedEffects || !composition.primary.isEmpty() ||
                              !composition.timeline.isEmpty() || composition.hasSecondary;
        Rendered frame;
        frame.frame = job.frame;
        frame.last = job.last;
        frame.audio = std::move(job.audio);
        QString error;
        if (settings_.format.exr.layers == ExportExr::Layers::Deep) {
            frame.deep = samplesOf(job, &error);
            if (!frame.deep && startOver(job.frame, error)) {
                frame.deep = samplesOf(job, &error);
            }
            if (!frame.deep) {
                fail(QObject::tr("Timeline frame %1, %2").arg(job.frame).arg(error));
                return;
            }
            result_.gpuFrames += job.empty ? 0 : 1;
        } else if (job.empty) {
            frame.image = cpu_->empty(job.picture.data);
        } else if (gpu && gpu_->submit(job.picture, &frame.ticket, &error)) {
            result_.gpuFrames += job.last;
        } else if (stopping_.load(std::memory_order_acquire)) {
            return;
        } else if (context_ && context_->isLost()) {
            // The pictures on their way are gone with it: another pipeline goes on.
            fail(error);
            return;
        } else {
            if (gpu) {
                gpu = false;
                gpuError = error;
                events_.status(QObject::tr("GPU export failed; using CPU rendering: %1").arg(error));
            }
            frame.image = cpu_->render(job.picture);
            result_.cpuFrames += job.last;
        }
        if (frame.ticket.slot < 0 && frame.image.isNull() && !frame.deep) {
            fail(QObject::tr("Could not render timeline frame %1.").arg(job.frame) + (gpuError.isEmpty() ? QString() : QLatin1Char(' ') + gpuError));
            return;
        }
        if (!rendered_.push(std::move(frame))) {
            return;
        }
    }
    if (gpu_) {
        result_.colorPath = gpu_->colorPath();
    }
    rendered_.close();
}

// --- Stage 3 ---------------------------------------------------------------------

bool ExportPipeline::openEncoder(QString* error) {
    std::vector<ExportLayer> layers{ExportLayer{}};
    if (!producer_->prepare(&layers, cancelled_, error)) {
        return false;
    }
    encoder_ = encoderFor(settings_);
    encoder_->setLayers(layers);
    encoder_->setDelivery({ColorManagement::instance().outputSignal(settings_.color), settings_.timecode,
                           settings_.format.captions == ExportCaptions::Stream ? settings_.captions : TimedTexts(), settings_.captionLanguage});
    if (context_ && context_->canShareMemory()) {
        encoder_->shareDevice(context_->deviceUuid());
    }
    if (!encoder_->open(settings_.path, settings_.format, settings_.frameRate, settings_.audio, error)) {
        return false;
    }
    first_ = std::min(encoder_->firstFrame(), settings_.totalFrames);
    encoded_.store(first_, std::memory_order_relaxed);
    resumed_.store(first_, std::memory_order_relaxed);
    const ExportCodecSpec& spec = exportCodecSpec(settings_.format.codec);
    const QString encoding = QObject::tr("Encoding %1 (%2 bit %3, %4)...").arg(spec.label).arg(settings_.format.bitDepth).arg(spec.chroma, encoder_->encoderName());
    events_.status(first_ > 0 ? encoding + QLatin1Char(' ') + QObject::tr("Going on after %1 of %2 frames.").arg(first_).arg(settings_.totalFrames) : encoding);
    result_.deviceMemory = encoder_->readsDeviceMemory();
    Encoder opened;
    opened.layout = encoder_->pixelLayout();
    opened.deviceMemory = encoder_->readsDeviceMemory();
    opened.heldFrames = encoder_->heldFrames();
    return opened_.push(std::move(opened)) && prepared_.push(layers.size());
}

bool ExportPipeline::encodeFrame(Rendered& frame, QString* error) {
    if (frame.deep) {
        return encoder_->encodeDeep(*frame.deep, frame.frame, error);
    }
    if (frame.ticket.slot >= 0) {
        ExportPlanes planes;
        if (!gpu_->finish(frame.ticket, &planes, error)) {
            return false;
        }
        const int output = frame.ticket.output;
        if (!encoder_->encodePlanes(planes, frame.frame, [this, output] { gpu_->release(output); }, error)) {
            return false;
        }
    } else if (!encoder_->encodeVideoFrame(frame.image, frame.frame, error)) {
        return false;
    }
    return frame.audio.empty() ||
           encoder_->encodeAudioSamples(frame.audio.data(),
                                        static_cast<qint64>(frame.audio.size()) /
                                            speakerCount(settings_.format.audio.layout), error);
}

bool ExportPipeline::writeCaptionFile(QString* error) const {
    const ExportCaptionsSpec& form = exportCaptionForms()[static_cast<int>(settings_.format.captions)];
    if (!form.suffix || settings_.captions.empty()) {
        return true;
    }
    const QFileInfo picture(settings_.path);
    QSaveFile file(picture.dir().filePath(picture.completeBaseName() + QLatin1Char('.') + QLatin1String(form.suffix)));
    const QByteArray text = CaptionText::write(settings_.captions, form.captions == ExportCaptions::WebVtt ? CaptionText::Form::WebVtt
                                                                                                         : CaptionText::Form::SubRip);
    if (!file.open(QIODevice::WriteOnly) || file.write(text) != text.size() || !file.commit()) {
        *error = QObject::tr("Could not write the captions: %1").arg(file.errorString());
        return false;
    }
    return true;
}

void ExportPipeline::encode() {
    QElapsedTimer timer;
    timer.start();
    QString error;
    if (!openEncoder(&error)) {
        fail(error);
    }
    Rendered frame;
    while (rendered_.pop(&frame)) {
        if (!encodeFrame(frame, &error)) {
            fail(error);
            break;
        }
        if (frame.last) {
            encoded_.fetch_add(1, std::memory_order_relaxed);
        }
    }
    if (!stopping_.load(std::memory_order_acquire)) {
        events_.status(QObject::tr("Finalizing file..."));
        if (!encoder_->finish(&error) || !writeCaptionFile(&error)) {
            fail(error);
        }
    }
    // The other stages have ended or are about to; `finished` comes last.
    decodeThread_.join();
    renderThread_.join();
    {
        const std::lock_guard<std::mutex> lock(errorMutex_);
        result_.error = error_;
        result_.driverCrashed = !error_.isEmpty() && context_ && context_->isLost();
        if (result_.driverCrashed) {
            result_.error = DriverGuard::describe(DriverGuard::instance().last());
        }
    }
    // A cancel after the last byte does not undo a finished file.
    result_.succeeded = result_.error.isEmpty() && encoded_.load() == settings_.totalFrames &&
                        !stopping_.load(std::memory_order_acquire);
    result_.cancelled = !result_.succeeded && cancelled_.load(std::memory_order_acquire);
    if (!result_.succeeded && encoder_) {
        encoder_->discard();
    }
    qCInfo(lcExportPipeline, "%lld frames in %.2f s (%lld GPU, %lld CPU%s); waiting: decode %.2f s for the renderer, "
           "render %.2f s for pictures and %.2f s for the encoder, encode %.2f s for the renderer",
           static_cast<long long>(encoded_.load()), static_cast<double>(timer.nsecsElapsed()) / 1e9,
           static_cast<long long>(result_.gpuFrames), static_cast<long long>(result_.cpuFrames),
           result_.deviceMemory ? ", frames stay in VRAM" : "", seconds(decoded_.producerWaitNs()),
           seconds(decoded_.consumerWaitNs()), seconds(rendered_.producerWaitNs()),
           seconds(rendered_.consumerWaitNs()));
    events_.finished();
}
