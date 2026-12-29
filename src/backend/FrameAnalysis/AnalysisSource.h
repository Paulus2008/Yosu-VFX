#pragma once

#include "AnalysisRequest.h"
#include "backend/Memory/MemoryTierManager.h"
#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"

#include <QImage>
#include <QString>

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <vector>

// Analysis pictures (mattes, clean plates) for the viewer: one worker thread
// with a bounded cache. No call waits for the worker. Pictures unused for
// long may lie on the scratch drive (MemoryTierManager); the worker fetches
// them like a job, far quicker than computing them again.
//
// Order of work: first what the shown frame needs (one job per stream, the
// newest: a scrub does not queue up), then the frames of prefetch() in the
// order given. While the wanted frame is not there, the nearest finished one
// of the same stream is handed out (hold).
class AnalysisSource final {
public:
    static constexpr std::size_t DefaultCacheBytes = std::size_t(96) << 20;
    static constexpr std::size_t SpilledCacheBytes = std::size_t(1) << 30; // with a scratch drive
    static constexpr std::size_t MaximumFailures = 1024;
    static constexpr std::size_t MaximumWanted = 8;
    static constexpr std::int64_t HoldFrames = 24; // source frames a held picture may be away
    static constexpr int IdleSeconds = 30; // then models and decoders are released

    using Factory = std::function<std::unique_ptr<FrameAnalysis>()>;

    // `create` and `ready` run on the worker thread; `ready` after every
    // finished job, `wanted` = the shown frame asked for it.
    AnalysisSource(Factory create, std::function<void(bool wanted)> ready,
                   std::size_t cacheBytes = DefaultCacheBytes,
                   std::shared_ptr<MemoryTierManager> memory = MemoryTierManager::shared());
    ~AnalysisSource(); // waits for the running job, at most one
    AnalysisSource(const AnalysisSource&) = delete;
    AnalysisSource& operator=(const AnalysisSource&) = delete;

    enum class State {
        Exact,   // of this frame
        Held,    // of a frame near it; the exact one is wanted
        Pending, // nothing to show yet; wanted
        Failed   // cannot be computed
    };
    struct Picture {
        State state = State::Pending;
        QImage image;  // Exact, Held
        QString error; // Failed: why
    };
    Picture frame(const AnalysisRequest& request);
    // Replaces the frames to compute ahead.
    void prefetch(std::vector<AnalysisRequest> requests);
    // True if waiting for `request` is over: computed or failed.
    bool isSettled(const AnalysisRequest& request) const;

    struct Statistics {
        std::uint64_t computed = 0;
        std::uint64_t cacheHits = 0;
        std::uint64_t held = 0;
        std::uint64_t restored = 0; // fetched back from the scratch drive
        std::size_t cachedBytes = 0;
    };
    Statistics statistics() const;

private:
    struct Entry {
        QString key;
        QString stream;
        std::int64_t sourceFrame = 0;
        QSize size;
        QImage::Format format = QImage::Format_Invalid;
        qsizetype stride = 0;
        std::size_t bytes = 0;
        TierBlock block;
        QImage direct; // the pixels if the manager takes no more blocks

        // Null: on the drive (on its way back now).
        QImage image() const;
    };
    using Entries = std::list<Entry>;

    void work();
    std::optional<AnalysisRequest> next(bool* wanted); // under mutex_
    bool isKnown(const QString& key) const;            // under mutex_
    void store(const AnalysisRequest& request, QImage image); // under mutex_
    void remove(Entries::iterator entry);              // under mutex_
    void startWorker();                                // under mutex_

    const Factory create_;
    const std::function<void(bool)> ready_;
    const std::size_t capacity_;
    const std::shared_ptr<MemoryTierManager> memory_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    bool stopping_ = false;
    std::vector<AnalysisRequest> wanted_;
    std::vector<AnalysisRequest> ahead_; // last = next
    QString running_;
    bool runningWanted_ = false;
    std::unordered_map<QString, QString> failed_; // key -> why; not tried again until the key changes
    Entries entries_; // most recently used first
    std::unordered_map<QString, Entries::iterator> index_;
    Statistics statistics_;
    std::thread worker_; // started with the first job
};
