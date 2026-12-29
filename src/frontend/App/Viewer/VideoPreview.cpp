#include "VideoPreview.h"

#include "backend/Viewer/Decode/FFmpegVideoDecoder.h"

#include <QLoggingCategory>

#include <algorithm>
#include <cmath>
#include <utility>

namespace {

Q_LOGGING_CATEGORY(lcPlayback, "fx.video.playback")

constexpr qint64 StarvingMs = 250;
constexpr qint64 StatisticsMs = 2000;

} // namespace

VideoPreview::VideoPreview(std::shared_ptr<FrameBufferAllocator> allocator, Handlers handlers, QObject* parent)
    : QObject(parent), decoder_(new FFmpegVideoDecoder(this)), handlers_(std::move(handlers)) {
    decoder_->setFrameAllocator(std::move(allocator));
    QObject::connect(decoder_, &FFmpegVideoDecoder::frameDecoded, this,
                     [this](const QString& path, quint64 generation, const VideoFrameDescriptor& frame) {
                         receive(path, generation, frame);
                     });
    QObject::connect(decoder_, &FFmpegVideoDecoder::decodeFailed, this,
                     [this](const QString& path, quint64 generation, const QString& message) {
                         if (path != path_ || generation != generation_) {
                             return;
                         }
                         handlers_.loading(false);
                         handlers_.failed(message);
                     });
    decoder_->startProcessing();
}

void VideoPreview::show(const QString& path, qint64 positionUs, qint64 frameDurationUs, double speed) {
    if (path.isEmpty()) {
        clear();
        return;
    }
    const bool sourceChanged = path != path_;
    const qint64 step = positionUs - positionUs_;
    if (!sourceChanged && step == 0 && speed == 0.0 && speed_ == 0.0) {
        return; // on screen, or on its way
    }
    // During playback the playhead moves in small steps (several frames at
    // once if the GUI thread was late). That is not a seek: frames being
    // decoded are still useful. Everything else makes them stale.
    const double direction = speed < 0.0 ? -1.0 : 1.0;
    const double forward = static_cast<double>(step) * direction;
    const bool continues = !sourceChanged && speed != 0.0 && speed * speed_ > 0.0 && forward >= 0.0 &&
                           forward <= 1000000.0 * std::max(1.0, std::abs(speed));
    if (!continues) {
        ++generation_;
    }
    path_ = path;
    positionUs_ = positionUs;
    frameDurationUs_ = std::max<qint64>(1, frameDurationUs);
    speed_ = speed;
    ready_ = ready_ && !sourceChanged;
    if (!ready_ || (!continues && speed == 0.0)) {
        handlers_.loading(true);
    }
    decoder_->enqueueFrame(path, positionUs, generation_, speed);
}

void VideoPreview::setResolution(DecodeResolutionPolicy resolution, bool playing) {
    if (resolution == resolution_) {
        return;
    }
    resolution_ = resolution;
    decoder_->setResolution(resolution, playing);
    if (!path_.isEmpty() && !playing) {
        decoder_->enqueueFrame(path_, positionUs_, ++generation_, speed_);
    }
}

void VideoPreview::prepareCut(const QString& path, qint64 positionUs) {
    decoder_->prepareSource(path, positionUs);
}

void VideoPreview::clear() {
    ++generation_;
    decoder_->discardQueuedFrames();
    path_.clear();
    positionUs_ = -1;
    speed_ = 0.0;
    ready_ = false;
    handlers_.loading(false);
}

void VideoPreview::receive(const QString& path, quint64 generation, const VideoFrameDescriptor& frame) {
    if (path != path_ || generation != generation_) {
        ++statistics_.stale;
        return;
    }
    if (!isTimely(frame)) {
        ++statistics_.late;
        return;
    }
    if (!handlers_.present(frame)) {
        return;
    }
    ++statistics_.shown;
    sinceShown_.start();
    if (!ready_) {
        ready_ = true;
        handlers_.ready();
    }
    logStatistics();
}

bool VideoPreview::isTimely(const VideoFrameDescriptor& frame) {
    // Shuttling shows what there is, keyframes far from the clock included.
    const bool shuttle = std::abs(speed_) > FFmpegVideoDecoder::MaximumFullFrameSpeed;
    const qint64 clockUs = speed_ == 0.0 || shuttle ? -1 : handlers_.clockUs();
    if (clockUs < 0 || frame.ptsUs < 0) {
        return true;
    }
    const qint64 direction = speed_ < 0.0 ? -1 : 1;
    const qint64 lagUs = (clockUs - frame.ptsUs) * direction; // positive: behind the sound
    statistics_.lagSumUs += lagUs;
    statistics_.lagMaximumUs = std::max(statistics_.lagMaximumUs, lagUs);
    const bool late = lagUs > 2 * frameDurationUs_;
    const bool newerPending = (positionUs_ - frame.ptsUs) * direction > frameDurationUs_ / 2;
    const bool starving = sinceShown_.isValid() && sinceShown_.elapsed() > StarvingMs;
    return !late || !newerPending || starving;
}

void VideoPreview::logStatistics() {
    if (speed_ == 0.0 || !statistics_.window.isValid()) {
        statistics_ = {};
        statistics_.window.start();
        return;
    }
    const qint64 elapsedMs = statistics_.window.elapsed();
    if (elapsedMs < StatisticsMs) {
        return;
    }
    const double perSecond = 1000.0 / static_cast<double>(elapsedMs);
    const FFmpegVideoDecoder::Statistics decoder = decoder_->statistics();
    qCInfo(lcPlayback).nospace() << "Preview: shown " << statistics_.shown * perSecond << " fps, stale "
                                 << statistics_.stale * perSecond << " fps, late " << statistics_.late * perSecond
                                 << " fps, lag avg " << statistics_.lagSumUs / 1000 / std::max(1, statistics_.shown)
                                 << " ms, max " << statistics_.lagMaximumUs / 1000 << " ms, "
                                 << (decoder.hardware ? "hardware" : "software") << " decoder, "
                                 << decoder.readyFrames << " frames ahead, " << decoder.cachedFrames << " cached";
    statistics_ = {};
    statistics_.window.start();
}
