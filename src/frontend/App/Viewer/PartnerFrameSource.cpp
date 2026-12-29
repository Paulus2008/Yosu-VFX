#include "PartnerFrameSource.h"

#include "backend/Viewer/Decode/FFmpegVideoDecoder.h"

#include <cstdlib>
#include <utility>

namespace {

FFmpegVideoDecoder::Options secondPicture() {
    FFmpegVideoDecoder::Options options;
    options.gopCacheBytes = 0; // memory belongs to the main picture
    return options;
}

} // namespace

PartnerFrameSource::PartnerFrameSource(std::shared_ptr<FrameBufferAllocator> allocator, QObject* parent)
    : QObject(parent), decoder_(new FFmpegVideoDecoder(secondPicture(), this)) {
    decoder_->setFrameAllocator(std::move(allocator));
    QObject::connect(decoder_, &FFmpegVideoDecoder::frameDecoded, this,
                     [this](const QString& path, quint64 generation, const VideoFrameDescriptor& frame) {
                         if (generation != generation_ || path != requestedPath_) {
                             return;
                         }
                         latestPath_ = path;
                         latestUs_ = requestedUs_;
                         latest_ = std::make_shared<const VideoFrameDescriptor>(frame);
                         if (readyHandler_) {
                             readyHandler_();
                         }
                     });
    decoder_->startProcessing();
}

void PartnerFrameSource::setReadyHandler(ReadyHandler handler) {
    readyHandler_ = std::move(handler);
}

std::shared_ptr<const VideoFrameDescriptor> PartnerFrameSource::frame(const QString& path, qint64 positionUs,
                                                                      qint64 toleranceUs) {
    if (path != requestedPath_ || positionUs != requestedUs_) {
        requestedPath_ = path;
        requestedUs_ = positionUs;
        decoder_->enqueueFrame(path, positionUs, ++generation_);
    }
    if (latestPath_ != path || (toleranceUs >= 0 && std::llabs(latestUs_ - positionUs) > toleranceUs)) {
        return nullptr; // not the wanted frame: no stand-in from another time
    }
    return latest_;
}

void PartnerFrameSource::setResolution(DecodeResolutionPolicy resolution, bool playing) {
    if (resolution == resolution_) {
        return;
    }
    resolution_ = resolution;
    decoder_->setResolution(resolution, playing);
    if (!requestedPath_.isEmpty() && !playing) {
        decoder_->enqueueFrame(requestedPath_, requestedUs_, ++generation_);
    }
}

void PartnerFrameSource::clear() {
    ++generation_;
    decoder_->discardQueuedFrames();
    requestedPath_.clear();
    requestedUs_ = -1;
    latestPath_.clear();
    latestUs_ = -1;
    latest_.reset();
}
