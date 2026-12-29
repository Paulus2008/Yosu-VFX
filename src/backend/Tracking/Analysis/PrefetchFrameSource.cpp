#include "PrefetchFrameSource.h"

#include "backend/Concurrency/Parallel.h"

namespace {

// How far ahead the next different source picture is looked for (a 120 fps
// timeline over 24 fps footage repeats a picture 5 times).
constexpr std::int64_t LookAhead = 8;

} // namespace

PrefetchFrameSource::PrefetchFrameSource(std::unique_ptr<TrackFrameSource> source)
    : source_(std::move(source)), thread_([this] { loop(); }) {}

PrefetchFrameSource::~PrefetchFrameSource() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    changed_.notify_all();
    thread_.join();
}

void PrefetchFrameSource::waitIdle(std::unique_lock<std::mutex>& lock) {
    changed_.wait(lock, [this] { return !busy_ && request_ < 0; });
}

void PrefetchFrameSource::loop() {
    lowerThreadPriority(); // background decoding
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        changed_.wait(lock, [this] { return stop_ || request_ >= 0; });
        if (stop_) {
            return;
        }
        const std::int64_t frame = request_;
        request_ = -1;
        busy_ = true;
        lock.unlock();
        std::optional<LumaImage> picture = source_->luma(frame);
        lock.lock();
        picture_ = std::move(picture);
        ready_ = frame;
        busy_ = false;
        changed_.notify_all();
    }
}

std::optional<LumaImage> PrefetchFrameSource::luma(std::int64_t frame) {
    std::optional<LumaImage> result;
    std::unique_lock<std::mutex> lock(mutex_);
    waitIdle(lock); // the read-ahead is done: the source is free
    if (ready_ == frame) {
        result = std::move(picture_);
        ++hits_;
    } else {
        lock.unlock();
        result = source_->luma(frame);
        lock.lock();
    }
    picture_.reset();
    ready_ = -1;
    // The next frame that shows another picture (repeats are not read).
    const std::int64_t shown = source_->sourceFrameOf(frame);
    std::int64_t next = frame + 1;
    while (next < frame + LookAhead && source_->sourceFrameOf(next) == shown) {
        ++next;
    }
    request_ = next;
    changed_.notify_all();
    return result;
}
