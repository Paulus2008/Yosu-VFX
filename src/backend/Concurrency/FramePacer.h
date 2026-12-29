#pragma once

#include <chrono>
#include <cstdint>

// The clock of an output without one of its own: waits for the start of one
// frame after the other, counted from the first, so that no error adds up. One
// thread. After a hang it goes on with the frame that is due and leaves out
// what is over.
class FramePacer final {
public:
    FramePacer(std::int64_t num, std::int64_t den); // frames per second
    ~FramePacer();
    FramePacer(const FramePacer&) = delete;
    FramePacer& operator=(const FramePacer&) = delete;

    // Waits for the next frame; returns how many were left out.
    std::int64_t wait();

private:
    using Clock = std::chrono::steady_clock;
    Clock::time_point timeOf(std::int64_t frame) const;
    void sleepUntil(Clock::time_point time);

    std::int64_t num_;
    std::int64_t den_;
    std::int64_t frame_ = 0;
    Clock::time_point start_ = Clock::now();
    void* timer_ = nullptr; // Windows: its sleep is only good for 15 ms
};
