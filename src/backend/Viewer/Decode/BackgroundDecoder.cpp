#include "BackgroundDecoder.h"

#include <cstdlib>
#include <utility>

BackgroundDecoder::BackgroundDecoder(Job job, QString path, VideoStreamDecoder::Options options, qint64 positionUs,
                                     std::unique_ptr<VideoStreamDecoder> decoder, std::function<void()> finished)
    : job_(job), path_(std::move(path)), scale_(options.scale), open_(decoder != nullptr),
      finished_(std::move(finished)),
      decoder_(decoder ? std::move(decoder) : std::make_unique<VideoStreamDecoder>(std::move(options))),
      wantedUs_(positionUs), thread_([this] { run(); }) {}

BackgroundDecoder::~BackgroundDecoder() {
    cancel();
    wait();
}

void BackgroundDecoder::wait() {
    if (thread_.joinable()) {
        thread_.join();
    }
}

bool BackgroundDecoder::reaches(qint64 positionUs) const {
    return finished() && !failed() && decoder_->continuesTo(positionUs);
}

bool BackgroundDecoder::missed(qint64 positionUs) const {
    return finished() && !failed() && !decoder_->continuesTo(positionUs) &&
           std::llabs(positionUs - frame_.picture.ptsUs) > 1000000;
}

void BackgroundDecoder::run() {
    state_.store(reachPlace() ? State::Ready : State::Failed, std::memory_order_release);
    if (finished_) {
        finished_();
    }
}

bool BackgroundDecoder::reachPlace() {
    QString error; // reported when the place is really asked for
    const auto goesOn = [this](const DecodedFrame&) { return !cancelled_.load(std::memory_order_relaxed); };
    if (!open_ && !decoder_->open(path_, &error)) {
        return false;
    }
    if (job_ == Job::Cut) {
        return decoder_->frameAt(positionUs(), &frame_, &error, goesOn);
    }
    while (!cancelled_.load(std::memory_order_relaxed)) {
        const qint64 target = positionUs() + LeadFrames * decoder_->frameDurationUs();
        if (!decoder_->frameAt(target, &frame_, &error, goesOn)) {
            return false;
        }
        // The end of the file: nothing further to reach.
        const bool end = frame_.picture.ptsUs + frame_.durationUs / 2 < target;
        if (end || frame_.picture.ptsUs >= positionUs()) {
            return true;
        }
    }
    return false;
}
