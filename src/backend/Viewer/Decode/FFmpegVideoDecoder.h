#pragma once

#include "DecodeResolution.h"
#include "backend/RenderCore/Frames/FrameBufferAllocator.h"
#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"

#include <QMutex>
#include <QString>
#include <QThread>
#include <QWaitCondition>

#include <memory>
#include <optional>

// Video decoding for viewer and export on its own thread: every codec, in
// hardware where possible (VideoStreamDecoder). Requests never block; only
// the latest one counts.
//
// What the thread does besides the request depends on the speed:
//   0          paused / scrubbing: long-GOP sources keep the frames of the
//              current GOP (GopCache, large ones partly on the scratch
//              drive) and complete it while idle, so moving inside it is a
//              lookup;
//   0 < s <= 2 playback: decodes ahead into a bounded queue
//              (DecodedFrameQueue: MaximumPrefetchFrames / -Bytes);
//   -2 <= s < 0 reverse: decodes GOP by GOP ahead of the playhead into the
//              GopCache, every frame is shown;
//   beyond     shuttle: the exact frame while that costs no more than
//              ShuttleBudgetUs, else only the keyframe before it.
//
// Sessions (open file + codec) are cached, least recently used out;
// prepareSource() opens the session of an upcoming cut and decodes its first
// frame before the playhead gets there, on a second thread (BackgroundDecoder)
// so that the running clip is not held up.
class FFmpegVideoDecoder final : public QThread {
    Q_OBJECT

public:
    static constexpr int MaximumSessions = 4;
    static constexpr int MaximumPrefetchFrames = 8;
    static constexpr qint64 MaximumPrefetchBytes = 256LL * 1024 * 1024; // 4x with a large memory budget
    static constexpr qint64 DefaultGopCacheBytes = 768LL * 1024 * 1024;
    static constexpr double MaximumFullFrameSpeed = 2.0;
    static constexpr qint64 ShuttleBudgetUs = 25000;

    struct Options {
        // 0: no GOP cache (second pictures, export).
        qint64 gopCacheBytes = DefaultGopCacheBytes;
        bool hardware = true;
    };

    explicit FFmpegVideoDecoder(QObject* parent = nullptr);
    FFmpegVideoDecoder(const Options& options, QObject* parent);
    ~FFmpegVideoDecoder() override;

    // Optional: frames in this memory (e.g. GPU-readable host memory), so the
    // viewer uploads without a copy. Takes effect when a source is opened.
    void setFrameAllocator(std::shared_ptr<FrameBufferAllocator> allocator);
    // One of the Force flags: large pictures at a half or a quarter of their
    // size where the hardware scales them (VideoStreamDecoder::Options::scale).
    // Never waits. `playing`: the old size goes on until a second decoder has
    // caught up (Statistics::switching); otherwise the next request already
    // gets the new one.
    void setResolution(DecodeResolutionPolicy resolution, bool playing = false);
    void startProcessing();
    // The frame shown at source time `positionUs` (microseconds from the
    // stream start). `speed`: of the playback, negative = reverse, 0 = still.
    void enqueueFrame(QString sourcePath, qint64 positionUs, quint64 generation, double speed = 0.0);
    // An upcoming cut (see above); its frame is not emitted until requested.
    void prepareSource(QString sourcePath, qint64 positionUs);
    void discardQueuedFrames();

    // Counters for diagnostics and tests.
    struct Statistics {
        int sessionsOpened = 0;
        int seeks = 0;            // of requests, prefetch and GOP fill
        int prefetchHits = 0;     // answered from the queue
        int cacheHits = 0;        // answered from the GOP cache
        int decodedOnRequest = 0;
        int keyframeSteps = 0;    // shuttle answers that were only a keyframe
        int prefetched = 0;
        int prepared = 0;         // first frames of an upcoming cut stored
        int prefetchStops = 0;    // decode-ahead met the end of a stream
        // Fill level of the prefetch queue and the GOP cache.
        int readyFrames = 0;
        qint64 readyBytes = 0;
        int cachedFrames = 0;
        qint64 cachedBytes = 0;
        // Playing, and still at the size before the last setResolution().
        bool switching = false;
        // The thread waits: nothing left to prefetch or to cache.
        bool idle = false;
        // The session of the last decode ran in hardware.
        bool hardware = false;
    };
    Statistics statistics() const;

signals:
    void frameDecoded(const QString& sourcePath, quint64 generation, const VideoFrameDescriptor& frame);
    void decodeFailed(const QString& sourcePath, quint64 generation, const QString& message);

protected:
    void run() override;

private:
    class Worker;
    struct Request {
        QString path;
        qint64 positionUs = 0;
        quint64 generation = 0;
        double speed = 0.0;
    };
    struct Cut {
        QString path;
        qint64 positionUs = 0;
    };

    const Options options_;
    mutable QMutex mutex_;
    QWaitCondition condition_;
    std::optional<Request> request_;
    std::optional<Cut> cut_;
    Statistics statistics_;
    bool stopping_ = false;
    int scale_ = 1;
    bool cutReady_ = false; // the decoder at the cut has finished
    bool atOnce_ = false;   // the new size with the next request
    std::shared_ptr<FrameBufferAllocator> allocator_;
};
