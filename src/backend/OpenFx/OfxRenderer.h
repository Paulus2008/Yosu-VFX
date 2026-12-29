#pragma once

#include "OfxRecipe.h"
#include "backend/Memory/MemoryTierManager.h"
#include "backend/RenderCore/Frames/DeviceReadback.h"
#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"

#include <QSize>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

class OfxInstance;

// Renders the pictures of OpenFX nodes on a thread of its own, one after the other.
// A picture leaves the GPU by one copy into memory both see; the plugin reads and
// writes there, and the viewer or the export reads the result there again. Results
// are kept under the budget of the MemoryTierManager.
class OfxRenderer final {
public:
    using Frame = std::shared_ptr<const VideoFrameDescriptor>;
    struct Job {
        std::shared_ptr<const OfxRecipe> recipe;
        std::vector<std::shared_ptr<const DeviceImage>> pictures; // rows of the recipe
        QSize size; // while there is no picture
        std::uint64_t identity = 0; // of all that decides what comes out
    };
    struct Result {
        Frame frame;
        QString error;
        bool exact = true; // false: the picture of the node before this one
    };

    // `memory`: of whoever reads the results (null: they are copied there).
    OfxRenderer(std::shared_ptr<VulkanContext> context, VulkanContext::Queue queue, std::shared_ptr<VulkanHostFramePool> memory);
    ~OfxRenderer(); // waits for a render to stop
    OfxRenderer(const OfxRenderer&) = delete;
    OfxRenderer& operator=(const OfxRenderer&) = delete;

    // Known and at hand: `result` is set. Never waits.
    bool find(std::uint64_t identity, Result* result);
    // Waits for it.
    Result render(Job job);
    // Never waits: starts it, calls `ready` from its thread when it is there, and
    // gives the last picture of the node until then.
    Result start(Job job, std::function<void()> ready);

private:
    struct Entry {
        std::uint64_t identity = 0;
        std::uint64_t node = 0;
        QSize size;
        TierBlock block; // empty: `error`
        std::size_t bytes = 0;
        QString error;
        std::weak_ptr<const VideoFrameDescriptor> live; // one descriptor for all readers
        std::uint64_t lastUsed = 0;
    };
    struct Task {
        Job job;
        std::function<void()> ready;
    };
    struct Running {
        std::uint64_t node = 0;
        std::shared_ptr<const OfxPluginInfo> plugin;
        std::unique_ptr<OfxInstance> instance;
        std::uint64_t lastUsed = 0;
    };

    void work();
    // Worker, without the lock.
    std::shared_ptr<FrameBufferBlock> compute(const Job& job, QSize* size, QString* error);
    OfxInstance* instanceFor(const OfxRecipe& recipe, QString* error);
    std::shared_ptr<FrameBufferBlock> allocate(std::size_t bytes);
    // With the lock.
    Frame frameOf(Entry& entry);
    void trim();

    const std::shared_ptr<VulkanContext> context_;
    std::shared_ptr<VulkanHostFramePool> memory_;
    std::shared_ptr<VulkanHostFramePool> own_; // where memory_ has no more
    DeviceReadback readback_;
    std::shared_ptr<MemoryTierManager> tiers_ = MemoryTierManager::shared();
    std::vector<Running> running_; // of the worker
    std::uint64_t instanceUses_ = 0;

    std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<Task> tasks_;
    std::uint64_t current_ = 0; // identity under way
    std::vector<Entry> entries_;
    std::uint64_t uses_ = 0;
    std::atomic<bool> closing_{false};
    std::thread worker_; // last: it uses all of them
};
