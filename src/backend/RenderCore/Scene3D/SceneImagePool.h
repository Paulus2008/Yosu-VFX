#pragma once

#include "SceneGpu.h"

#include <mutex>
#include <vector>

// Output images of the renderer. The ones handed out come back through
// retire(), from any thread, when their last reader lets go; submissions of the
// viewer or the export may still read them then. A fence behind an empty submit
// on each queue marks when that is over; it is polled, never waited for.
class SceneImagePool final {
public:
    struct Statistics {
        std::uint64_t created = 0;
        std::uint64_t reused = 0;
        std::uint64_t flushes = 0; // batches of retired images made reusable
    };

    explicit SceneImagePool(SceneGpu& gpu) : gpu_(gpu) {}
    ~SceneImagePool(); // the device is idle

    bool acquire(VkFormat format, int width, int height, GpuImage* out, QString* error);
    // Only the renderer's own submissions used it, `frame` the last: free at once.
    void give(const GpuImage& image, std::uint64_t frame);
    void retire(const GpuImage& image); // thread-safe
    void recycle();

    const Statistics& statistics() const noexcept { return statistics_; }

private:
    struct Draining {
        std::vector<GpuImage> images;
        std::vector<VkFence> fences;
    };
    bool isDone(const Draining& batch) const;
    void finish(Draining& batch);

    static constexpr std::uint64_t FlushBytes = std::uint64_t(96) << 20;
    static constexpr std::size_t FlushCount = 8;
    static constexpr std::uint64_t FreeBudget = std::uint64_t(256) << 20;

    SceneGpu& gpu_;
    std::mutex retireMutex_;
    std::vector<GpuImage> retired_;
    std::uint64_t retiredBytes_ = 0;
    std::vector<Draining> draining_;
    struct Free {
        GpuImage image;
        std::uint64_t frame = 0;
    };
    std::vector<Free> free_; // front = longest free
    std::uint64_t freeBytes_ = 0;
    Statistics statistics_;
};
