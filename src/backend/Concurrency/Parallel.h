#pragma once

#include <algorithm>
#include <atomic>
#include <thread>

namespace parallel_detail {

// Runs task(context) on `helpers` threads of one process-wide pool while
// the caller runs it too, and returns when all of them are done. False
// (nothing ran) when the pool is busy with another caller's job or the
// caller is itself a pool task: the caller then runs the task alone, so a
// nested or concurrent parallelFor never waits for the pool.
bool runOnPool(int helpers, void (*task)(void*), void* context);

} // namespace parallel_detail

// Lowers the calling thread below normal priority (Windows: below normal,
// macOS: utility QoS, Linux: nice 5). Background analysis threads (the pool
// workers, the tracker workers, the read-ahead) call it first, so a busy
// analysis on all cores never delays the GUI thread, playback or the
// viewer: the scheduler hands them the cores first.
void lowerThreadPriority();

// Runs body(begin, end) over [0, count) in chunks on the hardware threads
// (a persistent pool: no thread is created per call; the caller's thread
// takes part). Small counts run inline. The body must not throw.
template <typename Body>
void parallelFor(int count, Body&& body, int grain = 16) {
    if (count <= 0) {
        return;
    }
    const int hardware = static_cast<int>(std::max(1U, std::thread::hardware_concurrency()));
    const int chunks = std::clamp(count / std::max(1, grain), 1, hardware);
    if (chunks <= 1) {
        body(0, count);
        return;
    }
    struct Job {
        Body* body;
        std::atomic<int> next{0};
        int count;
        int step;
    };
    Job job{&body, {}, count, std::max(1, (count + chunks * 4 - 1) / (chunks * 4))};
    const auto task = [](void* context) {
        Job& j = *static_cast<Job*>(context);
        for (;;) {
            const int begin = j.next.fetch_add(j.step);
            if (begin >= j.count) {
                return;
            }
            (*j.body)(begin, std::min(j.count, begin + j.step));
        }
    };
    if (!parallel_detail::runOnPool(chunks - 1, task, &job)) {
        task(&job);
    }
}
