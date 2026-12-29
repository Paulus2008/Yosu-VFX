#pragma once

#include <atomic>

// Wakes a waiting worker thread from any thread, the audio thread included:
// notify() never blocks and takes no lock. It sets an atomic flag and, only
// on its transition to set, signals an operating-system event (Windows: an
// auto-reset event, SetEvent; Linux: a POSIX semaphore, sem_post; macOS: a
// dispatch semaphore), all of which return at once and are used from
// real-time audio callbacks. Repeated notify() calls before the worker wakes
// cost one atomic exchange each.
//
// wait() is for one waiting thread: it returns as soon as notify() was
// called (also before wait() began) or after `timeoutMs`, and clears the
// flag; true if it was notified.
class WakeSignal final {
public:
    WakeSignal();
    ~WakeSignal();
    WakeSignal(const WakeSignal&) = delete;
    WakeSignal& operator=(const WakeSignal&) = delete;

    void notify() noexcept;
    bool wait(int timeoutMs) noexcept;

private:
    std::atomic<bool> pending_{false};
    void* handle_ = nullptr;
};
