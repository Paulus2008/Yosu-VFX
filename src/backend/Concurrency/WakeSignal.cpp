#include "WakeSignal.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <dispatch/dispatch.h>
#else
#include <cerrno>
#include <ctime>
#include <semaphore.h>
#endif

WakeSignal::WakeSignal() {
#if defined(_WIN32)
    handle_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
#elif defined(__APPLE__)
    handle_ = dispatch_semaphore_create(0);
#else
    auto* semaphore = new sem_t;
    sem_init(semaphore, 0, 0);
    handle_ = semaphore;
#endif
}

WakeSignal::~WakeSignal() {
#if defined(_WIN32)
    CloseHandle(static_cast<HANDLE>(handle_));
#elif defined(__APPLE__)
    dispatch_release(static_cast<dispatch_semaphore_t>(handle_));
#else
    auto* semaphore = static_cast<sem_t*>(handle_);
    sem_destroy(semaphore);
    delete semaphore;
#endif
}

void WakeSignal::notify() noexcept {
    if (pending_.exchange(true, std::memory_order_acq_rel)) {
        return; // already signalled, the worker has not woken yet
    }
#if defined(_WIN32)
    SetEvent(static_cast<HANDLE>(handle_));
#elif defined(__APPLE__)
    dispatch_semaphore_signal(static_cast<dispatch_semaphore_t>(handle_));
#else
    sem_post(static_cast<sem_t*>(handle_));
#endif
}

bool WakeSignal::wait(int timeoutMs) noexcept {
    if (!pending_.load(std::memory_order_acquire)) {
#if defined(_WIN32)
        WaitForSingleObject(static_cast<HANDLE>(handle_), static_cast<DWORD>(timeoutMs));
#elif defined(__APPLE__)
        dispatch_semaphore_wait(static_cast<dispatch_semaphore_t>(handle_),
                                dispatch_time(DISPATCH_TIME_NOW,
                                              static_cast<int64_t>(timeoutMs) * 1000000));
#else
        timespec deadline{};
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_sec += timeoutMs / 1000;
        deadline.tv_nsec += static_cast<long>(timeoutMs % 1000) * 1000000L;
        if (deadline.tv_nsec >= 1000000000L) {
            deadline.tv_sec += 1;
            deadline.tv_nsec -= 1000000000L;
        }
        while (sem_timedwait(static_cast<sem_t*>(handle_), &deadline) != 0 && errno == EINTR) {
        }
#endif
    }
    // A notify() between the flag test and the wait leaves the event set:
    // the next wait() returns at once, nothing is lost.
    return pending_.exchange(false, std::memory_order_acq_rel);
}
