#pragma once

#include "PathRender.h"

#include "backend/Memory/MemoryTierManager.h"
#include "backend/RenderCore/Frames/DeviceReadback.h"
#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

// Traces the pictures of Render 3D nodes on a thread of its own, one after the other, in
// slices the viewer does not notice. Whoever does not wait sees a picture early and better
// ones after it. Finished pictures are kept in memory under the budget of the
// MemoryTierManager.
class PathTracer final {
public:
    using Frame = std::shared_ptr<const VideoFrameDescriptor>;
    struct Job {
        PathJob path;
        std::uint64_t identity = 0; // of all that decides what comes out
        std::uint64_t node = 0;     // whose picture it is
    };
    struct Result {
        Frame frame;
        QString error;
        bool exact = true; // false: not all samples yet, or the picture of the node before
    };
    struct Statistics {
        std::uint64_t finished = 0;
        std::uint64_t replaced = 0; // by a newer wish of their node
        double milliseconds = 0.0;  // the last finished one took
        bool byGpu = false;         // the GPU follows rays itself
    };

    // `queue`, `memory`: of whoever reads the results (null: they get memory of their
    // own). `byGpu` false: a compute shader follows the rays even where the GPU could.
    PathTracer(std::shared_ptr<VulkanContext> context, VulkanContext::Queue queue, std::shared_ptr<VulkanHostFramePool> memory, bool byGpu = true);
    ~PathTracer(); // waits for a slice
    PathTracer(const PathTracer&) = delete;
    PathTracer& operator=(const PathTracer&) = delete;

    // The finished pictures that are in memory or on the drive, for the tracer after this one
    // (a crash of the driver). Ends this one.
    struct Finished;
    std::shared_ptr<Finished> finish();
    void adopt(std::shared_ptr<Finished> finished);

    // Finished and at hand: `result` is set. Never waits.
    bool find(std::uint64_t identity, Result* result);
    // Waits for all samples.
    Result render(Job job);
    // Never waits: starts it, calls `ready` from its thread whenever there is a better
    // picture, and gives the newest of the node until then.
    Result start(Job job, std::function<void()> ready);

    Statistics statistics() const;
    // For tests: slices of `milliseconds` (0: as usual), and the GPU takes the first `refused`
    // of each picture for too large. The pictures are the same.
    void setSlices(double milliseconds, int refused) noexcept {
        slice_ = milliseconds;
        refused_ = refused;
    }

private:
    struct Entry {
        std::uint64_t identity = 0;
        QSize size;
        TierBlock block; // empty: `error`, or there was no memory to keep it
        std::size_t bytes = 0;
        QString error;
        std::weak_ptr<const VideoFrameDescriptor> live; // one descriptor for all readers
        std::uint64_t lastUsed = 0;
    };
    // The newest picture of a node, on the GPU.
    struct Newest {
        std::uint64_t node = 0;
        Frame frame;
        std::uint64_t lastUsed = 0;
    };
    struct Task {
        Job job;
        std::function<void()> ready;
    };

    void close();
    void work();
    // Worker, without the lock.
    Entry compute(const Task& task, Frame* last, bool* replaced);
    bool forgetOldest(); // false: there is none
    // With the lock.
    std::vector<Entry>::iterator entryOf(std::uint64_t identity);
    Frame frameOf(Entry& entry);
    void show(std::uint64_t node, Frame frame);
    void trim();

    const std::shared_ptr<VulkanContext> context_;
    const VulkanContext::Queue queue_;
    const std::shared_ptr<VulkanHostFramePool> memory_;
    const bool byGpu_;
    std::shared_ptr<MemoryTierManager> tiers_ = MemoryTierManager::shared();
    // Of the worker.
    std::unique_ptr<PathRender> render_;
    DeviceReadback readback_;
    std::shared_ptr<VulkanHostFramePool> own_; // where memory_ has no more

    mutable std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<Task> tasks_;
    std::uint64_t current_ = 0; // identity under way
    std::vector<Entry> entries_;
    std::vector<Newest> newest_;
    std::uint64_t uses_ = 0;
    Statistics statistics_;
    std::atomic<bool> closing_{false};
    std::atomic<double> slice_{0.0}; // setSlices()
    std::atomic<int> refused_{0};
    std::thread worker_; // last: it uses all of them
};

struct PathTracer::Finished {
    std::vector<Entry> entries;
};
