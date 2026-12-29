#pragma once

#include "AudioPeaks.h"
#include "backend/Audio/Decode/AudioSourceRef.h"

#include <QDateTime>
#include <QHash>
#include <QObject>
#include <QString>
#include <QList>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

// Computes AudioPeaks on a worker thread by streaming the source through
// AudioSourceReader (the same reader as playback and export: nothing is held
// in memory but the peaks) and keeps them in RAM. The cache is regenerable:
// an entry is keyed by source and checked against the file's size and
// modification time, a changed file is analysed again. Results are reported
// on the thread that owns the cache (the GUI thread).
class AudioPeakCache final : public QObject {
public:
    using Result = std::shared_ptr<const AudioPeaks>;
    using ReadyHandler = std::function<void(const AudioSourceRef& source, const Result& peaks)>;

    static constexpr int AnalysisRate = 48000;
    // Memory of all cached envelopes; the least recently used go first.
    static constexpr std::size_t MaximumBytes = 64ULL * 1024 * 1024;

    explicit AudioPeakCache(QObject* parent = nullptr);
    ~AudioPeakCache() override;

    // Every handler hears every result (waveform view and timeline share one
    // cache). The id removes it again; remove before the listener goes.
    int addReadyHandler(ReadyHandler handler);
    void removeReadyHandler(int id);

    // The cached, current envelope of `source`, or null (then request() it).
    Result find(const AudioSourceRef& source);
    // Analyses `source` unless a current envelope is cached; reports it to the
    // ready handlers (also failures, with AudioPeaks::error). A cached one is
    // reported right away (before request() returns).
    void request(const AudioSourceRef& source);
    void cancel(const AudioSourceRef& source);
    // Drops pending requests; the cache stays.
    void cancelAll();
    // Drops the cache and pending requests.
    void clear();
    bool isIdle() const;
    std::size_t cachedBytes() const;
    int analysisCount() const noexcept;

    // Synchronous analysis (worker, tests); `cancel` is polled per block.
    static AudioPeaks analyse(const AudioSourceRef& source, int sampleRate,
                              const std::atomic<bool>* cancel = nullptr);

private:
    struct Entry {
        Result peaks;
        qint64 fileSize = -1;
        QDateTime modified;
        quint64 lastUse = 0;
    };
    struct FileStamp {
        qint64 size = -1;
        QDateTime modified;
    };
    static FileStamp stampOf(const AudioSourceRef& source);
    void run();
    void store(const AudioSourceRef& source, const Result& peaks, const FileStamp& stamp);

    void report(const AudioSourceRef& source, const Result& peaks);

    std::vector<std::pair<int, ReadyHandler>> readyHandlers_;
    int nextHandlerId_ = 0;
    QHash<AudioSourceRef, Entry> cache_; // GUI thread only
    std::size_t cachedBytes_ = 0;
    quint64 useCounter_ = 0;
    std::atomic<int> analysisCount_{0};

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    QList<AudioSourceRef> pending_;
    AudioSourceRef current_;
    QHash<AudioSourceRef, quint64> tickets_;
    quint64 nextTicket_ = 0;
    bool stopping_ = false;
    std::shared_ptr<std::atomic<bool>> currentCancel_;
    std::thread worker_;
};
