#include "MediaFrameSources.h"

#include "PartnerFrameSource.h"

#include "backend/Profiling/PerfProbe.h"

#include <QTimer>

#include <algorithm>
#include <cstdlib>
#include <utility>

namespace {

// Composed frames after which an unused decoder gives its pictures back.
constexpr quint64 IdleFrames = 100;

} // namespace

MediaFrameSources::MediaFrameSources(std::shared_ptr<FrameBufferAllocator> allocator, QObject* parent)
    : QObject(parent), allocator_(std::move(allocator)), gather_(new QTimer(this)) {
    gather_->setSingleShot(true);
    gather_->setInterval(GatherMs);
    QObject::connect(gather_, &QTimer::timeout, this, [this] {
        if (readyHandler_) {
            readyHandler_();
        }
    });
}

MediaFrameSources::~MediaFrameSources() = default;

void MediaFrameSources::beginFrame() {
    ++frame_;
    for (Source& source : sources_) {
        if (source.used + IdleFrames == frame_) {
            source.decoder->clear();
            source.path.clear();
        }
    }
}

MediaFrameSources::Source* MediaFrameSources::sourceFor(const QString& path, qint64 positionUs) {
    // The same picture twice is one; else the decoder of this video that is
    // nearest and not taken by another layer of this frame.
    Source* best = nullptr;
    for (Source& source : sources_) {
        if (source.path != path || (source.used == frame_ && source.positionUs != positionUs)) {
            continue;
        }
        if (!best || std::llabs(source.positionUs - positionUs) < std::llabs(best->positionUs - positionUs)) {
            best = &source;
        }
    }
    if (best) {
        return best;
    }
    if (static_cast<int>(sources_.size()) >= KeptSources) {
        for (Source& source : sources_) {
            if (source.used + 1 < frame_ && (!best || source.used < best->used)) {
                best = &source;
            }
        }
        if (best) {
            perf::record(Probe::DecoderReuse, 0);
            best->decoder->clear();
            best->path = path;
            return best;
        }
        if (static_cast<int>(sources_.size()) >= MaximumSources) {
            return nullptr;
        }
    }
    Source created;
    created.path = path;
    created.decoder = new PartnerFrameSource(allocator_, this);
    created.decoder->setResolution(resolution_, false);
    created.decoder->setReadyHandler([this] { arrived(); });
    sources_.push_back(std::move(created));
    return &sources_.back();
}

std::shared_ptr<const VideoFrameDescriptor> MediaFrameSources::frame(const QString& path, qint64 positionUs,
                                                                      qint64 toleranceUs) {
    Source* source = sourceFor(path, positionUs);
    if (!source) {
        return nullptr;
    }
    source->used = frame_;
    source->positionUs = positionUs;
    return source->decoder->frame(path, positionUs, toleranceUs);
}

void MediaFrameSources::prepare(const QString& path, qint64 positionUs) {
    frame(path, positionUs); // on its way; what is there already stays
}

void MediaFrameSources::arrived() {
    const bool more = std::any_of(sources_.begin(), sources_.end(), [this](const Source& source) {
        return source.used == frame_ && source.decoder->isWaiting();
    });
    if (more) {
        if (!gather_->isActive()) {
            gather_->start();
        }
        return;
    }
    gather_->stop();
    if (readyHandler_) {
        readyHandler_();
    }
}

void MediaFrameSources::setResolution(DecodeResolutionPolicy resolution, bool playing) {
    resolution_ = resolution;
    for (Source& source : sources_) {
        source.decoder->setResolution(resolution, playing);
    }
}

void MediaFrameSources::clear() {
    gather_->stop();
    for (Source& source : sources_) {
        source.decoder->clear();
        source.path.clear();
    }
}
