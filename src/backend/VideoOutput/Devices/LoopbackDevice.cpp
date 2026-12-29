#include "LoopbackDevice.h"

#include <iterator>

bool LoopbackDevice::start(const OutputFormat& format, int channels, Callbacks callbacks, QString*) {
    stop();
    channels_ = channels;
    take();
    run(format, std::move(callbacks));
    return true;
}

void LoopbackDevice::deliver(const Frame& frame) {
    Captured captured{frame.picture, frame.timecode, {}};
    if (frame.samples) {
        captured.samples.assign(frame.samples, frame.samples + static_cast<std::ptrdiff_t>(frame.sampleFrames) * channels_);
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    captured_.push_back(std::move(captured));
    if (captured_.size() > KeptPictures) {
        captured_[captured_.size() - 1 - KeptPictures].picture.reset();
    }
    if (captured_.size() > KeptFrames) {
        captured_.pop_front();
    }
}

std::vector<LoopbackDevice::Captured> LoopbackDevice::take() {
    std::deque<Captured> taken;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        taken.swap(captured_);
    }
    return {std::make_move_iterator(taken.begin()), std::make_move_iterator(taken.end())};
}
