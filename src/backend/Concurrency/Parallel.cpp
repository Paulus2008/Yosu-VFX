#include "Parallel.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <pthread.h>
#elif defined(__linux__)
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__)
#include <immintrin.h>
#define FX_PAUSE() _mm_pause()
#else
#define FX_PAUSE() std::this_thread::yield()
#endif

namespace parallel_detail {

namespace {

// True on pool threads and while the caller runs its share: a parallelFor
// from inside a task runs inline instead of waiting for the busy pool.
thread_local bool insideTask = false;

// Spins of a waiting thread before it sleeps (about 0.1 ms): the analysis
// calls parallelFor many times per frame, back to back; a sleeping worker
// costs ~20 us to wake, a spinning one ~1 us. After a job the pool sleeps.
constexpr int SpinLimit = 4000;

// hardware_concurrency() - 1 threads that sleep between bursts of jobs.
// Never destroyed (detached threads): no join at process exit.
class Pool {
public:
    static Pool& instance() {
        static Pool* pool = new Pool();
        return *pool;
    }

    bool run(int helpers, void (*task)(void*), void* context) {
        if (insideTask || workers_ <= 0) {
            return false;
        }
        std::unique_lock<std::mutex> job(jobMutex_, std::try_to_lock);
        if (!job.owns_lock()) {
            return false; // another thread's job: run alone
        }
        helpers = std::clamp(helpers, 0, workers_);
        {
            // A sequence lock: odd while the job is written, even once it is
            // published, so a worker never takes half of two jobs. Under the
            // mutex: a worker that just found no new job cannot miss this
            // one before it sleeps.
            std::lock_guard<std::mutex> lock(mutex_);
            generation_.fetch_add(1, std::memory_order_acq_rel);
            task_.store(task, std::memory_order_relaxed);
            context_.store(context, std::memory_order_relaxed);
            helpers_.store(helpers, std::memory_order_relaxed);
            pending_.store(helpers, std::memory_order_relaxed);
            generation_.fetch_add(1, std::memory_order_release);
        }
        wake_.notify_all();
        insideTask = true;
        task(context);
        insideTask = false;
        for (int spin = 0; spin < SpinLimit && pending_.load(std::memory_order_acquire) != 0; ++spin) {
            FX_PAUSE();
        }
        if (pending_.load(std::memory_order_acquire) != 0) {
            std::unique_lock<std::mutex> lock(mutex_);
            done_.wait(lock, [this] { return pending_.load(std::memory_order_acquire) == 0; });
        }
        return true;
    }

private:
    Pool() : workers_(static_cast<int>(std::max(1U, std::thread::hardware_concurrency())) - 1) {
        for (int index = 0; index < workers_; ++index) {
            std::thread([this, index] { loop(index); }).detach();
        }
    }

    void loop(int index) {
        lowerThreadPriority(); // analysis work: the GUI and playback come first
        insideTask = true;
        std::uint64_t seen = 0;
        const auto fresh = [&](std::uint64_t value) { return value != seen && (value & 1U) == 0; };
        for (;;) {
            std::uint64_t now = generation_.load(std::memory_order_acquire);
            for (int spin = 0; spin < SpinLimit && !fresh(now); ++spin) {
                FX_PAUSE();
                now = generation_.load(std::memory_order_acquire);
            }
            if (!fresh(now)) {
                std::unique_lock<std::mutex> lock(mutex_);
                wake_.wait(lock, [&] { return fresh(generation_.load(std::memory_order_acquire)); });
                now = generation_.load(std::memory_order_acquire);
            }
            void (*task)(void*) = task_.load(std::memory_order_relaxed);
            void* context = context_.load(std::memory_order_relaxed);
            const int helpers = helpers_.load(std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_acquire);
            if (generation_.load(std::memory_order_relaxed) != now) {
                continue; // the next job was being written: read it again
            }
            seen = now;
            // A job starts only when every helper of the last one is done,
            // so a skipped generation never had this worker as a helper.
            if (index >= helpers) {
                continue;
            }
            task(context);
            if (pending_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
                std::lock_guard<std::mutex> lock(mutex_);
                done_.notify_one();
            }
        }
    }

    const int workers_;
    std::mutex jobMutex_; // one job at a time
    std::mutex mutex_;
    std::condition_variable wake_;
    std::condition_variable done_;
    std::atomic<std::uint64_t> generation_{0};
    std::atomic<int> pending_{0};
    // The job, guarded by the sequence in generation_.
    std::atomic<void (*)(void*)> task_{nullptr};
    std::atomic<void*> context_{nullptr};
    std::atomic<int> helpers_{0};
};

} // namespace

bool runOnPool(int helpers, void (*task)(void*), void* context) {
    return Pool::instance().run(helpers, task, context);
}

} // namespace parallel_detail

void lowerThreadPriority() {
#if defined(_WIN32)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#elif defined(__APPLE__)
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
#elif defined(__linux__)
    setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), 5); // per thread on Linux
#endif
}
