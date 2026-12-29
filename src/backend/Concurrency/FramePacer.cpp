#include "FramePacer.h"

#include <algorithm>
#include <thread>

#if defined(_WIN32)
#include <windows.h>
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
#endif

FramePacer::FramePacer(std::int64_t num, std::int64_t den) : num_(std::max<std::int64_t>(num, 1)), den_(std::max<std::int64_t>(den, 1)) {
#if defined(_WIN32)
    timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
#endif
}

FramePacer::~FramePacer() {
#if defined(_WIN32)
    if (timer_) {
        CloseHandle(timer_);
    }
#endif
}

FramePacer::Clock::time_point FramePacer::timeOf(std::int64_t frame) const {
    // Whole seconds apart: exact and without overflow for years.
    const std::int64_t units = frame * den_;
    return start_ + std::chrono::seconds(units / num_) + std::chrono::nanoseconds(units % num_ * 1000000000 / num_);
}

void FramePacer::sleepUntil(Clock::time_point time) {
#if defined(_WIN32)
    const auto left = std::chrono::duration_cast<std::chrono::nanoseconds>(time - Clock::now()).count();
    LARGE_INTEGER due;
    due.QuadPart = -left / 100;
    if (timer_ && left > 0 && SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE)) {
        WaitForSingleObject(timer_, INFINITE);
        return;
    }
#endif
    std::this_thread::sleep_until(time);
}

std::int64_t FramePacer::wait() {
    const Clock::time_point now = Clock::now();
    std::int64_t missed = 0;
    while (timeOf(frame_ + 1) < now) { // it began and is over
        ++frame_;
        ++missed;
    }
    if (timeOf(frame_) > now) {
        sleepUntil(timeOf(frame_));
    }
    ++frame_;
    return missed;
}
