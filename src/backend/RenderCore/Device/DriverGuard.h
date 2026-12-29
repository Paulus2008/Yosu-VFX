#pragma once

#include <QDateTime>
#include <QObject>
#include <QString>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <vector>

// What this process knows of crashes of the graphics driver. Windows restarts a driver that
// hangs or fails; every Vulkan and CUDA device is lost with it, the program and its RAM and
// files are not. VulkanContext reports a loss here once, with what it found out of the cause.
// Whoever makes work for the GPU asks caution() and gives it less at a time for a while;
// whoever shows pictures listens, goes on with the CPU and takes the new device after pauseMs().
class DriverGuard final {
public:
    enum class Cause {
        Unknown,
        Hang,  // a piece of work took longer than Windows waits
        Memory // the GPU had refused memory just before
    };
    struct Loss {
        Cause cause = Cause::Unknown;
        QString work;   // the last pieces of work, newest first
        QString driver; // what the driver says of it; mostly empty
        QString device;
        qint64 at = 0;  // ms since the epoch
    };
    static constexpr qint64 WindowMs = 10 * 60 * 1000; // losses count for that long
    static constexpr int MostCaution = 4;
    static constexpr int MostPauseMs = 5 * 60 * 1000;

    static DriverGuard& instance() {
        static DriverGuard guard;
        return guard;
    }

    void report(Loss loss) {
        std::vector<std::function<void(const Loss&)>> listeners;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            loss.at = QDateTime::currentMSecsSinceEpoch();
            losses_.push_back(loss);
            for (const auto& [id, listener] : listeners_) {
                listeners.push_back(listener);
            }
        }
        generation_.fetch_add(1, std::memory_order_acq_rel);
        for (const auto& listener : listeners) {
            listener(loss);
        }
    }

    // How often a device was lost: who keeps one of another interface (CUDA) makes it anew
    // when this has changed.
    std::uint64_t generation() const noexcept { return generation_.load(std::memory_order_acquire); }
    // Crashes of the last WindowMs.
    int losses() const { return recent(); }
    // 0: all is well. Work for the GPU is halved that often.
    int caution() const { return std::min(recent(), MostCaution); }
    // `whole` of a piece of work, less after crashes.
    double careful(double whole, double least) const { return std::max(whole / static_cast<double>(1 << caution()), std::min(least, whole)); }
    // Before the next device is asked for: 1 s, twice as long with every crash.
    int pauseMs() const { return static_cast<int>(std::min<qint64>(qint64(1000) << std::clamp(recent() - 1, 0, 20), MostPauseMs)); }
    Loss last() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return losses_.empty() ? Loss() : losses_.back();
    }

    // For the user: what happened and why.
    static QString describe(const Loss& loss) {
        const QString cause = loss.cause == Cause::Hang     ? QObject::tr("a piece of work took longer than Windows waits")
                              : loss.cause == Cause::Memory ? QObject::tr("the memory of the GPU was full")
                                                            : QObject::tr("the driver gives no cause");
        const QString said = loss.driver.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(loss.driver);
        return QObject::tr("The graphics driver crashed: %1%2.").arg(cause, said);
    }

    // `listener` runs on the thread that noticed.
    int listen(std::function<void(const Loss&)> listener) {
        const std::lock_guard<std::mutex> lock(mutex_);
        listeners_.emplace(++next_, std::move(listener));
        return next_;
    }
    void leave(int listener) {
        const std::lock_guard<std::mutex> lock(mutex_);
        listeners_.erase(listener);
    }
    // For tests: as if nothing had happened.
    void forget() {
        const std::lock_guard<std::mutex> lock(mutex_);
        losses_.clear();
    }

private:
    int recent() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        const qint64 since = QDateTime::currentMSecsSinceEpoch() - WindowMs;
        while (!losses_.empty() && losses_.front().at < since) {
            losses_.pop_front();
        }
        return static_cast<int>(losses_.size());
    }

    mutable std::mutex mutex_;
    mutable std::deque<Loss> losses_;
    std::map<int, std::function<void(const Loss&)>> listeners_;
    int next_ = 0;
    std::atomic<std::uint64_t> generation_{0};
};
