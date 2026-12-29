#pragma once

#include "TrackAnalyzer.h"

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

// Overlaps decoding with the analysis: after frame f is handed out, the next
// frame showing another source picture is read on a thread of its own, so
// the analysis of f and the decode of f + 1 run at the same time (each about
// 2 ms per frame at 540p). Pictures are identical to the wrapped source's;
// a request for another frame (a jump) waits for the running read and
// reads directly. The wrapped source is only ever used by one thread at a
// time. A thin decorator: the analysis does not know about it.
class PrefetchFrameSource final : public TrackFrameSource {
public:
    explicit PrefetchFrameSource(std::unique_ptr<TrackFrameSource> source);
    ~PrefetchFrameSource() override;
    PrefetchFrameSource(const PrefetchFrameSource&) = delete;
    PrefetchFrameSource& operator=(const PrefetchFrameSource&) = delete;

    std::optional<LumaImage> luma(std::int64_t frame) override;
    std::int64_t sourceFrameOf(std::int64_t frame) const override { return source_->sourceFrameOf(frame); }
    std::uint64_t identity() const override { return source_->identity(); }

    // Tests: frames handed out from the read-ahead.
    int prefetched() const noexcept { return hits_; }

private:
    void loop();
    void waitIdle(std::unique_lock<std::mutex>& lock);

    std::unique_ptr<TrackFrameSource> source_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::int64_t request_ = -1; // frame to read ahead, -1 = none
    std::int64_t ready_ = -1;   // frame in `picture_`
    bool busy_ = false;
    bool stop_ = false;
    std::optional<LumaImage> picture_;
    int hits_ = 0;
    std::thread thread_;
};
