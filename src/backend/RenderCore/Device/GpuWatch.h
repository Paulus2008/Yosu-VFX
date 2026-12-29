#pragma once

#include <QObject>
#include <QString>

#include <functional>
#include <map>
#include <mutex>
#include <optional>

// Whether the GPU is stuck in one piece of work: it still runs, but nothing moves for the user.
// Nothing fails then. When its memory is full, Windows moves what does not fit to the RAM and
// back, a hundred times slower, and tells nobody. VulkanContext::wait() reports it here;
// whoever talks to the user listens.
class GpuWatch final {
public:
    struct Stall {
        double seconds = 0.0; // so far
        bool memoryFull = false;
    };
    // The stall, and nothing once the GPU goes on. On the thread that waits; it only
    // passes it on.
    using Listener = std::function<void(const std::optional<Stall>&)>;
    static constexpr double StallSeconds = 10.0;

    static GpuWatch& instance() {
        static GpuWatch watch;
        return watch;
    }

    void stalled(const Stall& stall) {
        const std::lock_guard<std::mutex> lock(mutex_);
        ++stalls_;
        tell(stall);
    }
    // The end of one stalled(); with the last of them the GPU goes on.
    void wentOn() {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (--stalls_ == 0) {
            tell(std::nullopt);
        }
    }

    int listen(Listener listener) {
        const std::lock_guard<std::mutex> lock(mutex_);
        listeners_.emplace(++next_, std::move(listener));
        return next_;
    }
    void leave(int listener) {
        const std::lock_guard<std::mutex> lock(mutex_);
        listeners_.erase(listener);
    }

    // For the user: what is going on and what helps.
    static QString describe(const Stall& stall) {
        return stall.memoryFull ? QObject::tr("The memory of the GPU is full, so this step takes very long. A lower resolution, smaller textures or fewer volumes at a time help.")
                                : QObject::tr("The GPU has been working on one step for %1 s. It still goes on.").arg(static_cast<int>(stall.seconds));
    }

private:
    void tell(const std::optional<Stall>& stall) const { // mutex_ is held: who has left hears nothing more
        for (const auto& [id, listener] : listeners_) {
            listener(stall);
        }
    }

    std::mutex mutex_;
    std::map<int, Listener> listeners_;
    int next_ = 0;
    int stalls_ = 0;
};
