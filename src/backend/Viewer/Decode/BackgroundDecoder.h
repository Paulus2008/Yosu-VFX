#pragma once

#include "VideoStreamDecoder.h"

#include <QString>

#include <atomic>
#include <functional>
#include <memory>
#include <thread>

// Brings a decoder to a place in a file on a thread of its own, while another
// one plays on: at another size, ahead of the playing one (Job::Overtake), or
// at the first frame after a cut (Job::Cut). Used from one thread; only wait()
// and the destructor wait, the latter not once finished().
class BackgroundDecoder final {
public:
    enum class Job {
        Overtake, // a little further than follow() says, which moves on
        Cut,      // exactly the first place; its frame is kept
    };
    // `decoder`: an open one of this file to go on with, or null.
    // `finished`: called at the end, on the other thread.
    BackgroundDecoder(Job job, QString path, VideoStreamDecoder::Options options, qint64 positionUs,
                      std::unique_ptr<VideoStreamDecoder> decoder = {}, std::function<void()> finished = {});
    ~BackgroundDecoder();
    BackgroundDecoder(const BackgroundDecoder&) = delete;
    BackgroundDecoder& operator=(const BackgroundDecoder&) = delete;

    const QString& path() const noexcept { return path_; }
    int scale() const noexcept { return scale_; } // asked for
    qint64 positionUs() const noexcept { return wantedUs_.load(std::memory_order_relaxed); }

    // The place the playing decoder has reached.
    void follow(qint64 positionUs) noexcept { wantedUs_.store(positionUs, std::memory_order_relaxed); }
    // `positionUs` is the next this one would decode, or shortly after.
    bool reaches(qint64 positionUs) const;
    // Done, but for a place more than a second from `positionUs`.
    bool missed(qint64 positionUs) const;

    // Job::Cut, once finished() and not failed().
    const DecodedFrame& frame() const noexcept { return frame_; }
    // Once, when finished().
    std::unique_ptr<VideoStreamDecoder> take() { return std::move(decoder_); }

    bool finished() const noexcept { return state_.load(std::memory_order_acquire) != State::Running; }
    bool failed() const noexcept { return state_.load(std::memory_order_acquire) == State::Failed; }
    void cancel() noexcept { cancelled_.store(true, std::memory_order_relaxed); }
    void wait();

private:
    enum class State { Running, Ready, Failed };
    static constexpr int LeadFrames = 2; // Job::Overtake

    void run();
    bool reachPlace();

    Job job_;
    QString path_;
    int scale_;
    bool open_; // `decoder` was given
    std::function<void()> finished_;
    std::unique_ptr<VideoStreamDecoder> decoder_; // the thread's until finished(), as is frame_
    DecodedFrame frame_;
    std::atomic<qint64> wantedUs_;
    std::atomic<bool> cancelled_{false};
    std::atomic<State> state_{State::Running};
    std::thread thread_;
};
