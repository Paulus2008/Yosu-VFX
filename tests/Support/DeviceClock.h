#pragma once

#include <chrono>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#endif

namespace fxtest {

// Wakes the thread of a device in memory on time. Windows puts ordinary sleeps
// together and may wake them 30 to 80 ms late; a real device wakes its thread
// by an event of its own.
class DeviceClock {
public:
    DeviceClock() = default;
    DeviceClock(const DeviceClock&) = delete;
    DeviceClock& operator=(const DeviceClock&) = delete;

#ifdef _WIN32
    ~DeviceClock() {
        if (timer_) {
            CloseHandle(timer_);
        }
    }
    void sleepUntil(std::chrono::steady_clock::time_point due) {
        using Ticks = std::chrono::duration<long long, std::ratio<1, 10000000>>;
        LARGE_INTEGER wait;
        wait.QuadPart = -std::chrono::duration_cast<Ticks>(due - std::chrono::steady_clock::now()).count();
        if (wait.QuadPart >= 0) {
            return;
        }
        if (timer_ && SetWaitableTimer(timer_, &wait, 0, nullptr, nullptr, FALSE)) {
            WaitForSingleObject(timer_, INFINITE);
        } else {
            std::this_thread::sleep_until(due);
        }
    }

private:
    // 2: CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, missing in older headers.
    HANDLE timer_ = CreateWaitableTimerExW(nullptr, nullptr, 2, TIMER_ALL_ACCESS);
#else
    void sleepUntil(std::chrono::steady_clock::time_point due) { std::this_thread::sleep_until(due); }
#endif
};

} // namespace fxtest
