#include "VideoExport.h"

#include "TimelineFrameProducer.h"
#include "backend/RenderCore/Device/VulkanContext.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QIODevice>
#include <QTimer>

#include <algorithm>
#include <utility>

namespace {

// Of all that decides what is in the file: another project or format does not go on with
// the parts of this one. How many parts it is does not matter.
QByteArray keyOf(const VideoExportRequest& request) {
    QByteArray all;
    QDataStream out(&all, QIODevice::WriteOnly);
    const ExportFormat& format = request.format;
    const ColorTransformRequest& color = request.color;
    out << QStringLiteral("parts 1") << request.identity << request.totalFrames << request.frameRate.num << request.frameRate.den << exportCodecSpec(format.codec).id
        << format.container << format.resolution << format.bitDepth << format.alpha << static_cast<int>(format.audio.codec) << static_cast<int>(format.audio.layout)
        << static_cast<double>(format.audio.targetLufs.value_or(0.0F)) << format.audio.targetLufs.has_value() << static_cast<int>(format.captions)
        << color.outputColorSpace << static_cast<int>(color.limit) << static_cast<int>(request.renderer);
    return QCryptographicHash::hash(all, QCryptographicHash::Sha256).toHex();
}

std::unique_ptr<ExportPipeline> pipelineFor(VideoExportRequest request, const QString& path, bool onCpu, std::shared_ptr<SimulationStates::Saved> simulations,
                                            ExportPipeline::Events events) {
    request.format = request.format.normalized();
    request.color.floatPrecision = request.color.floatPrecision || request.format.bitDepth > 8;
    if (exportCodecSpec(request.format.codec).imageSequence && request.color.outputColorSpace.isEmpty()) {
        // Pictures for compositing: as worked on, no display transform and no legalizer.
        request.color.limit = SignalLimit::Off;
        request.color.outputColorSpace = ColorManagement::instance().resolved(request.color).workingColorSpace;
    }
    ExportPipelineSettings settings;
    settings.path = path;
    settings.frameRate = request.frameRate;
    settings.totalFrames = request.totalFrames;
    settings.timecode = request.timeline.timecode().at(0);
    if (const CaptionTrack& captions = *request.timeline.captions(); !captions.captions.empty()) {
        settings.captions = captions.texts(request.frameRate, request.totalFrames);
        settings.captionLanguage = captions.language;
        if (captions.shown != (request.format.captions == ExportCaptions::Picture)) {
            CaptionTrack placed = captions;
            placed.shown = !captions.shown;
            request.timeline.setCaptions(std::move(placed));
        }
    }
    if (!request.identity.isEmpty() && !exportCodecSpec(request.format.codec).imageSequence) {
        settings.partsKey = keyOf(request);
        settings.parts = std::clamp(request.parts, 0, VideoExportRequest::MostParts);
        settings.partSeconds = request.partSeconds;
    }
    settings.mostHostBytes = request.mostHostBytes;
    settings.scenes = request.scene3d.sourceSettings(request.format.resolution, false);
    settings.gpu = request.renderer != VideoExportRequest::Renderer::Cpu && !onCpu;
    settings.simulations = std::move(simulations);
    auto producer = std::make_unique<TimelineFrameProducer>(std::move(request), events.status);
    settings.format = producer->format();
    settings.color = producer->color();
    settings.scenes.color = settings.color;
    settings.audio = producer->hasAudio();
    return std::make_unique<ExportPipeline>(std::move(settings), std::move(producer), std::move(events));
}

constexpr std::uint64_t LeastHostBytes = std::uint64_t(512) << 20;
constexpr int DriverMs = 2000; // between two looks for the driver
constexpr int PauseMs = 1500; // for memory others let go, longer each time

} // namespace

VideoExport::VideoExport(VideoExportRequest request, QString path, ExportPipeline::Events events)
    : request_(std::move(request)), path_(std::move(path)), events_(std::move(events)), pipeline_(pipeline()) {}
VideoExport::~VideoExport() = default;

std::unique_ptr<ExportPipeline> VideoExport::pipeline() const {
    return pipelineFor(request_, path_, onCpu_, simulations_, {events_.status, [self = const_cast<VideoExport*>(this)] { self->ended(); }});
}

void VideoExport::cancel() noexcept {
    cancelled_.store(true, std::memory_order_release);
    pipeline_->cancel();
}

void VideoExport::ended() {
    result_ = pipeline_->result();
    const qint64 first = pipeline_->resumedFrames();
    // What fails before the first frame is wrong for good: a file that is missing, a place
    // nobody may write to.
    const bool began = restarts_ > 0 || pipeline_->encodedFrames() > 0 || result_.driverCrashed;
    if (first > reached_) {
        reached_ = first;
        tries_ = 0;
    }
    if (result_.succeeded || result_.cancelled || cancelled_.load(std::memory_order_acquire) || request_.identity.isEmpty() || !began) {
        events_.finished();
        return;
    }
    if (++tries_ >= request_.mostTries) {
        gaveUp_ = true;
        result_.error = QObject::tr("Given up at frame %1 after %2 tries. %3").arg(pipeline_->encodedFrames()).arg(tries_).arg(result_.error);
        events_.finished();
        return;
    }
    // Once the GPU has had half of the tries, the CPU composes; only 3D scenes still need it.
    onCpu_ = onCpu_ || (result_.driverCrashed && tries_ > request_.mostTries / 2);
    events_.status(QObject::tr("Try %1 of %2: the export stopped and goes on after its last finished part. %3").arg(tries_ + 1).arg(request_.mostTries).arg(result_.error));
    QMetaObject::invokeMethod(this, [this] { QTimer::singleShot(PauseMs * tries_, this, [this] { goOn(); }); }, Qt::QueuedConnection);
}

void VideoExport::goOn() {
    if (cancelled_.load(std::memory_order_acquire)) { // meanwhile
        result_.cancelled = true;
        events_.finished();
        return;
    }
    QString error;
    if (result_.driverCrashed && request_.renderer != VideoExportRequest::Renderer::Cpu && !VulkanContext::shared(&error) && ++waits_ < request_.mostTries * 4) {
        events_.status(QObject::tr("Waiting for the graphics driver: %1").arg(error));
        QTimer::singleShot(DriverMs, this, [this] { goOn(); });
        return;
    }
    waits_ = 0;
    // What stopped it is mostly a lack of memory: less at a time, and less is lost.
    request_.mostHostBytes = std::max(request_.mostHostBytes / 2, LeastHostBytes);
    request_.parts = std::min(request_.parts * 2, VideoExportRequest::MostParts);
    request_.partSeconds = std::max(request_.partSeconds / 2.0, 10.0);
    simulations_ = pipeline_->takeSimulations();
    pipeline_.reset(); // all of its memory before the next one takes some
    pipeline_ = pipeline();
    simulations_.reset();
    ++restarts_;
    pipeline_->start();
}

std::unique_ptr<VideoExport> makeVideoExport(VideoExportRequest request, const QString& path, ExportPipeline::Events events) {
    if (request.totalFrames <= 0 || request.format.resolution.isEmpty()) {
        return nullptr;
    }
    return std::make_unique<VideoExport>(std::move(request), path, std::move(events));
}
