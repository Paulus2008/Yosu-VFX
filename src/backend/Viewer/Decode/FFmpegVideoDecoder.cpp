#include "FFmpegVideoDecoder.h"

#include "DecodedFrameQueue.h"
#include "BackgroundDecoder.h"
#include "GopCache.h"
#include "VideoStreamDecoder.h"

#include <QMutexLocker>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <list>
#include <optional>
#include <utility>

namespace {

constexpr unsigned long DriveWaitMs = 4;

} // namespace

// Everything the decoder thread owns. Runs without the lock; the shared
// request and cut come in through deliver() / prepare().
class FFmpegVideoDecoder::Worker final {
public:
    explicit Worker(FFmpegVideoDecoder& owner)
        : owner_(owner), memory_(owner.options_.gopCacheBytes > 0 ? MemoryTierManager::shared() : nullptr),
          ready_(MaximumPrefetchFrames, prefetchBytes(memory_.get())),
          cache_(owner.options_.gopCacheBytes, memory_) {}

    void setScale(int scale) noexcept { scale_ = scale; }
    int scale() const noexcept { return scale_; }
    // A decoder of the wanted size is on its way.
    bool switches() const { return successor_ && !successor_->failed(); }

    // The wanted size at once: for a picture that stands still or a jump.
    // Pictures the hardware does not scale stay as they are, with all that is
    // decoded ahead.
    void dropOutdated() {
        retire(successor_);
        if (cutDecoder_ && cutDecoder_->scale() != scale_) {
            retire(cutDecoder_);
        }
        if (std::none_of(sessions_.begin(), sessions_.end(),
                         [this](const Session& session) { return isOutdated(session); })) {
            return;
        }
        for (const Session& session : sessions_) {
            closedSeeks_ += session.decoder->seeks();
        }
        sessions_.clear();
        ready_.clear();
        cache_.reset({});
        shown_ = {};
        prefetchUs_ = -1;
        gopComplete_ = false;
    }

    void deliver(const Request& request) {
        const bool reverse = request.speed < 0.0 ||
                             (request.speed == 0.0 && request.path == shown_.path &&
                              request.positionUs < shown_.positionUs);
        const bool playing = request.speed > 0.0 && request.speed <= MaximumFullFrameSpeed;
        const bool shuttle = std::abs(request.speed) > MaximumFullFrameSpeed;
        // From the last request: another size may then come a little later,
        // without a stop. Second pictures are asked for without a speed.
        const bool goesOn = playing || (owner_.options_.gopCacheBytes <= 0 && request.path == shown_.path &&
                                        request.positionUs > shown_.positionUs &&
                                        request.positionUs - shown_.positionUs <= AdjoiningUs);
        if (!goesOn) {
            dropOutdated();
        }
        if (cutDecoder_ && request.path == cutDecoder_->path() &&
            std::llabs(request.positionUs - cutDecoder_->positionUs()) < frameUs(cutDecoder_->path())) {
            cutDecoder_->wait(); // the cut is here: nothing gets there sooner
        }
        takeCut();
        prefetchUs_ = -1;
        fillForward_ = false;
        fillBackward_ = false;
        shown_.positionUs = request.positionUs;

        DecodedFrame frame;
        QString error;
        Session* session = nullptr;
        if (const std::optional<DecodedFrame> known = lookUp(request, goesOn)) {
            frame = *known;
        } else {
            session = goesOn ? playingSession(request.path, request.positionUs, &error)
                             : sessionFor(request.path, request.positionUs, &error);
            if (!session || !decode(*session, request, playing, shuttle, &frame, &error)) {
                shown_.path.clear();
                emit owner_.decodeFailed(request.path, request.generation, error);
                return;
            }
        }
        shown_.path = request.path;
        shown_.frame = frame;

        if (playing) {
            if (request.path == cut_.path && request.positionUs >= cut_.positionUs &&
                request.positionUs - cut_.positionUs < AdjoiningUs) {
                cut_ = {}; // passed: its frame is an ordinary one now
            }
            cache_.reset({});
            ready_.retainWindow(request.path, frame.picture.ptsUs, MaximumPrefetchFrames * frame.durationUs,
                                cut_.path, cut_.positionUs);
            prefetchUs_ = frame.durationUs > 0 ? frame.picture.ptsUs + frame.durationUs : -1;
        } else {
            ready_.clear();
            if (!shuttle && cachesGops(request.path)) {
                fillBackward_ = reverse;
                // Only a decoder that stands behind the shown frame can go on
                // to the end of its GOP; a hit leaves the state as it was.
                fillForward_ = request.speed == 0.0 && !gopComplete_;
            }
        }
        frame.picture.sequence = ++sequence_;
        emit owner_.frameDecoded(request.path, request.generation, frame.picture);
    }

    // Upcoming cut: a decoder in the background decodes its first frame now, so
    // the cut needs neither an open nor a seek, and the clip before it plays on.
    void prepare(const Cut& cut) {
        cut_ = cut;
        if (ready_.contains(cut.path, cut.positionUs) ||
            (cutDecoder_ && cutDecoder_->path() == cut.path && cutDecoder_->positionUs() == cut.positionUs &&
             cutDecoder_->scale() == scale_)) {
            return;
        }
        retire(cutDecoder_);
        // An open decoder of the file goes there, but not the one that plays.
        std::unique_ptr<VideoStreamDecoder> spare;
        const auto playing = bestSession(shown_.path, prefetchUs_ >= 0 ? prefetchUs_ : shown_.positionUs);
        for (auto it = sessions_.begin(); it != sessions_.end(); ++it) {
            if (it != playing && it->path == cut.path && !isOutdated(*it)) {
                closedSeeks_ += it->decoder->seeks();
                spare = std::move(it->decoder);
                sessions_.erase(it);
                break;
            }
        }
        cutDecoder_ = std::make_unique<BackgroundDecoder>(
            BackgroundDecoder::Job::Cut, cut.path, streamOptions(), cut.positionUs, std::move(spare),
            [&owner = owner_] {
                QMutexLocker lock(&owner.mutex_);
                owner.cutReady_ = true;
                owner.condition_.wakeOne();
            });
    }

    bool preparesCut() const { return cutDecoder_ != nullptr; }

    // The prepared cut, once it is there: its decoder becomes a session, its
    // frame waits in the queue.
    void takeCut() {
        if (!cutDecoder_ || !cutDecoder_->finished()) {
            return;
        }
        const std::unique_ptr<BackgroundDecoder> done = std::move(cutDecoder_);
        if (done->failed()) {
            return; // reported when the frame is really asked for
        }
        // Behind the one that plays.
        sessions_.emplace(sessions_.empty() ? sessions_.end() : std::next(sessions_.begin()), done->path(),
                          done->scale(), done->take());
        boundSessions();
        count([](Statistics& statistics) { ++statistics.sessionsOpened; });
        if (!ready_.insert(done->path(), done->frame().durationUs, done->frame().picture, true)) {
            return; // decoded ahead meanwhile
        }
        count([](Statistics& statistics) {
            ++statistics.prefetched;
            ++statistics.prepared;
        });
    }

    bool hasIdleWork() const {
        return (prefetchUs_ >= 0 && !ready_.full()) || fillForward_ || wantsBackwardFill();
    }

    // The next frame for the cache would pass the RAM budget while the drive is
    // still taking older ones: try again shortly instead of giving up. Not for
    // ever, should the drive be full.
    bool waitsForDrive() {
        const bool full = prefetchUs_ < 0 && (fillForward_ || wantsBackwardFill()) && memory_ && memory_->canSpill() &&
                          !memory_->fits(static_cast<std::uint64_t>(shown_.frame.picture.uploadSizeBytes()));
        driveWaits_ = full ? driveWaits_ + 1 : 0;
        return full && driveWaits_ <= MaximumDriveWaits;
    }

    // One step of decoding ahead: a frame, or one GOP in reverse (given up as
    // soon as a request waits).
    void idleStep() {
        if (prefetchUs_ >= 0) {
            prefetch();
        } else if (fillForward_) {
            completeGop();
        } else if (fillBackward_) {
            cachePreviousGop();
        }
    }

    void publishLevels(Statistics* statistics) const {
        statistics->readyFrames = ready_.size();
        statistics->readyBytes = ready_.bytes();
        statistics->cachedFrames = cache_.size();
        statistics->cachedBytes = cache_.bytes();
        statistics->seeks = closedSeeks_;
        for (const Session& session : sessions_) {
            statistics->seeks += session.decoder->seeks();
        }
    }

private:
    // A place this close to another one belongs to the same stretch.
    static constexpr qint64 AdjoiningUs = 1000000;
    static constexpr int MaximumDriveWaits = 1000; // DriveWaitMs each

    struct Session {
        Session(QString path, VideoStreamDecoder::Options options)
            : path(std::move(path)), scale(options.scale),
              decoder(std::make_unique<VideoStreamDecoder>(std::move(options))) {}
        Session(QString path, int scale, std::unique_ptr<VideoStreamDecoder> decoder)
            : path(std::move(path)), scale(scale), decoder(std::move(decoder)) {}
        QString path;
        int scale; // asked for; the hardware may not follow
        std::unique_ptr<VideoStreamDecoder> decoder;
    };
    struct Shown {
        QString path;
        qint64 positionUs = 0;
        DecodedFrame frame;
    };

    template <typename Change>
    void count(Change change) {
        QMutexLocker lock(&owner_.mutex_);
        change(owner_.statistics_);
    }

    // A frame that needs no decoding: the shown one, prefetched or cached.
    // Of another size than wanted only while playing goes on.
    std::optional<DecodedFrame> lookUp(const Request& request, bool goesOn) {
        const auto session = std::find_if(sessions_.begin(), sessions_.end(),
                                          [&](const Session& entry) { return entry.path == request.path; });
        const auto fits = [&](const VideoFrameDescriptor& picture) {
            return goesOn || session == sessions_.end() || picture.storedScale == session->decoder->storedScale();
        };
        if (request.path == shown_.path && shown_.frame.covers(request.positionUs) && fits(shown_.frame.picture)) {
            count([](Statistics& statistics) { ++statistics.cacheHits; });
            return shown_.frame;
        }
        if (const VideoFrameDescriptor* prefetched = ready_.find(request.path, request.positionUs);
            prefetched && fits(*prefetched)) {
            DecodedFrame found;
            found.picture = *prefetched;
            found.durationUs = ready_.durationUs(request.path, request.positionUs);
            count([](Statistics& statistics) { ++statistics.prefetchHits; });
            gopComplete_ = false;
            return found;
        }
        std::optional<DecodedFrame> cached = cache_.find(request.path, request.positionUs);
        if (cached) {
            count([](Statistics& statistics) { ++statistics.cacheHits; });
            cache_.setPlayhead(request.positionUs, request.speed < 0.0);
        }
        return cached;
    }

    bool decode(Session& session, const Request& request, bool playing, bool shuttle, DecodedFrame* frame,
                QString* error) {
        VideoStreamDecoder& decoder = *session.decoder;
        bool keyframeOnly = false;
        bool decoded = false;
        if (shuttle) {
            keyframeOnly = !decoder.intraOnly() && decoder.estimatedCostUs(request.positionUs) > ShuttleBudgetUs;
            decoded = keyframeOnly ? decoder.keyframeAt(request.positionUs, frame, error)
                                   : decoder.frameAt(request.positionUs, frame, error);
        } else if (playing || !cachesGops(request.path)) {
            decoded = decoder.frameAt(request.positionUs, frame, error);
        } else {
            // Another place in the file: the old frames help no more.
            const bool adjoins = cache_.path() == request.path && !cache_.isEmpty() &&
                                 (decoder.continuesTo(request.positionUs) ||
                                  std::abs(request.positionUs - cache_.firstUs()) <= AdjoiningUs);
            if (!adjoins) {
                cache_.reset(request.path);
            }
            cache_.setPlayhead(request.positionUs, request.speed < 0.0);
            decoded = decoder.frameAt(request.positionUs, frame, error, [this](const DecodedFrame& passed) {
                cache_.insert(passed);
                return true;
            });
            if (decoded) {
                cache_.insert(*frame);
                gopComplete_ = false;
            }
        }
        const bool hardware = decoder.usesHardware();
        count([&](Statistics& statistics) {
            statistics.hardware = hardware;
            if (decoded) {
                ++(keyframeOnly ? statistics.keyframeSteps : statistics.decodedOnRequest);
            }
        });
        return decoded;
    }

    bool cachesGops(const QString& path) const {
        if (owner_.options_.gopCacheBytes <= 0) {
            return false;
        }
        const auto session = std::find_if(sessions_.begin(), sessions_.end(),
                                          [&path](const Session& entry) { return entry.path == path; });
        return session != sessions_.end() && !session->decoder->intraOnly();
    }

    void prefetch() {
        while (const VideoFrameDescriptor* known = ready_.find(shown_.path, prefetchUs_)) {
            // Already there, e.g. the prepared first frame of a cut.
            prefetchUs_ = known->ptsUs + ready_.durationUs(shown_.path, prefetchUs_);
        }
        if (ready_.full()) {
            return;
        }
        if (shown_.path == ended_.path && prefetchUs_ >= ended_.positionUs) {
            prefetchUs_ = -1; // asking again would cost a seek each time
            return;
        }
        QString error;
        DecodedFrame frame;
        Session* session = playingSession(shown_.path, prefetchUs_, &error);
        const bool decoded = session && !session->decoder->endsBefore(prefetchUs_) &&
                             session->decoder->frameAt(prefetchUs_, &frame, &error);
        if (decoded && frame.picture.ptsUs + frame.durationUs / 2 < prefetchUs_) {
            ended_ = {shown_.path, prefetchUs_};
        }
        if (!decoded || !frame.covers(prefetchUs_) ||
            !ready_.insert(shown_.path, frame.durationUs, frame.picture)) {
            prefetchUs_ = -1; // end of the stream, or the byte bound
            count([](Statistics& statistics) { ++statistics.prefetchStops; });
            return;
        }
        prefetchUs_ = frame.picture.ptsUs + frame.durationUs;
        count([](Statistics& statistics) { ++statistics.prefetched; });
    }

    // Scrubbing: the rest of the GOP after the shown frame, frame by frame.
    void completeGop() {
        QString error;
        DecodedFrame frame;
        const qint64 followingUs = cache_.lastUs() + shown_.frame.durationUs;
        Session* session = cache_.isEmpty() ? nullptr : sessionFor(shown_.path, followingUs, &error);
        if (!session || !session->decoder->continuesTo(followingUs) || !session->decoder->next(&frame) ||
            !cache_.insert(frame) || frame.keyframe) {
            fillForward_ = false;
            gopComplete_ = true;
        }
    }

    bool wantsBackwardFill() const {
        return fillBackward_ && cache_.firstUs() > 0 &&
               cache_.bytesBeforePlayhead() < cache_.maximumBytes() / 2;
    }

    // Reverse: the frames before the cached ones, up to their keyframe.
    void cachePreviousGop() {
        QString error;
        DecodedFrame frame;
        const qint64 targetUs = std::max<qint64>(0, cache_.firstUs() - shown_.frame.durationUs);
        Session* session = sessionFor(shown_.path, targetUs, &error);
        const qint64 firstBefore = cache_.firstUs();
        const bool decoded =
            session && session->decoder->frameAt(targetUs, &frame, &error, [this](const DecodedFrame& passed) {
                cache_.insert(passed);
                return !requestWaits();
            });
        if (decoded) {
            cache_.insert(frame);
        }
        if (!decoded || cache_.firstUs() >= firstBefore) {
            fillBackward_ = false; // interrupted, or no progress: until the next request
        }
    }

    bool requestWaits() const {
        QMutexLocker lock(&owner_.mutex_);
        return owner_.request_.has_value() || owner_.stopping_;
    }

    bool isOutdated(const Session& session) const {
        return session.scale != scale_ && !session.decoder->suits(scale_);
    }

    // As sessionFor(), while playing: a decoder of another size than wanted
    // goes on until its successor has caught up with it.
    Session* playingSession(const QString& path, qint64 positionUs, QString* error) {
        Session* session = sessionFor(path, positionUs, error);
        if (!session || !isOutdated(*session)) {
            if (session && successor_ && successor_->path() == path) {
                retire(successor_);
            }
            return session;
        }
        if (successor_ && (successor_->path() != path || successor_->scale() != scale_ || successor_->missed(positionUs))) {
            retire(successor_);
        }
        if (!successor_) {
            successor_ = std::make_unique<BackgroundDecoder>(BackgroundDecoder::Job::Overtake, path, streamOptions(), positionUs);
        }
        successor_->follow(positionUs);
        if (successor_->reaches(positionUs)) {
            closedSeeks_ += session->decoder->seeks();
            session->decoder = successor_->take();
            session->scale = scale_;
            retire(successor_);
            // Others of the old size would only hold graphics memory.
            sessions_.remove_if([this](const Session& entry) {
                closedSeeks_ += isOutdated(entry) ? entry.decoder->seeks() : 0;
                return isOutdated(entry);
            });
            count([](Statistics& statistics) { ++statistics.sessionsOpened; });
        }
        return session;
    }

    // Its thread may still be opening the file: destroyed once it has ended.
    void retire(std::unique_ptr<BackgroundDecoder>& decoder) {
        if (decoder) {
            decoder->cancel();
            retired_.push_back(std::move(decoder));
        }
        retired_.remove_if([](const std::unique_ptr<BackgroundDecoder>& entry) { return entry->finished(); });
    }

    VideoStreamDecoder::Options streamOptions() {
        VideoStreamDecoder::Options options;
        options.hardware = owner_.options_.hardware;
        options.scale = scale_;
        QMutexLocker lock(&owner_.mutex_);
        options.allocator = owner_.allocator_;
        return options;
    }

    // The session of `path` that reaches `positionUs` cheapest: reading on
    // before a seek, then the shorter way.
    std::list<Session>::iterator bestSession(const QString& path, qint64 positionUs) {
        auto best = sessions_.end();
        std::pair<bool, qint64> bestCost;
        for (auto it = sessions_.begin(); it != sessions_.end(); ++it) {
            if (it->path != path) {
                continue;
            }
            const std::pair<bool, qint64> cost(!it->decoder->continuesTo(positionUs),
                                               it->decoder->estimatedCostUs(positionUs));
            if (best == sessions_.end() || cost < bestCost) {
                best = it;
                bestCost = cost;
            }
        }
        return best;
    }

    // Length of a frame of `path`, for comparing places.
    qint64 frameUs(const QString& path) const {
        const auto session = std::find_if(sessions_.begin(), sessions_.end(),
                                          [&path](const Session& entry) { return entry.path == path; });
        return session != sessions_.end() ? std::max<qint64>(1, session->decoder->frameDurationUs()) : 100000;
    }

    void boundSessions() {
        while (static_cast<int>(sessions_.size()) > MaximumSessions) {
            closedSeeks_ += sessions_.back().decoder->seeks();
            sessions_.pop_back();
        }
    }

    // The best session of `path`, opened and cached on first use.
    Session* sessionFor(const QString& path, qint64 positionUs, QString* error) {
        if (const auto found = bestSession(path, positionUs); found != sessions_.end()) {
            sessions_.splice(sessions_.begin(), sessions_, found);
            return &sessions_.front();
        }
        VideoStreamDecoder::Options options = streamOptions();
        cache_.setAllocator(options.allocator);
        sessions_.emplace_front(path, std::move(options));
        if (!sessions_.front().decoder->open(path, error)) {
            sessions_.pop_front();
            return nullptr;
        }
        boundSessions();
        count([](Statistics& statistics) { ++statistics.sessionsOpened; });
        return &sessions_.front();
    }

    // Eight frames ahead also at 8K, where one takes 100 MB and more.
    static qint64 prefetchBytes(const MemoryTierManager* memory) {
        return memory ? std::clamp(static_cast<qint64>(memory->hostBudget() / 8), MaximumPrefetchBytes,
                                   4 * MaximumPrefetchBytes)
                      : MaximumPrefetchBytes;
    }

    FFmpegVideoDecoder& owner_;
    std::shared_ptr<MemoryTierManager> memory_; // null without a GOP cache
    std::list<Session> sessions_; // most recently used first
    std::unique_ptr<BackgroundDecoder> successor_; // of the session that plays
    std::unique_ptr<BackgroundDecoder> cutDecoder_; // at the upcoming cut
    std::list<std::unique_ptr<BackgroundDecoder>> retired_;
    DecodedFrameQueue ready_;     // playback: frames ahead, first frame of the next cut
    GopCache cache_;              // scrubbing and reverse
    Shown shown_;                 // the last answer
    Cut cut_;
    Cut ended_;                   // no frame from here on: the end of a file
    qint64 prefetchUs_ = -1;      // next frame to decode ahead, -1 = none
    bool fillForward_ = false;
    bool fillBackward_ = false;
    bool gopComplete_ = false;    // the cached GOP is decoded to its end
    int scale_ = 1;
    int driveWaits_ = 0;
    int closedSeeks_ = 0;
    quint64 sequence_ = 0;
};

FFmpegVideoDecoder::FFmpegVideoDecoder(QObject* parent) : FFmpegVideoDecoder(Options(), parent) {}

FFmpegVideoDecoder::FFmpegVideoDecoder(const Options& options, QObject* parent)
    : QThread(parent), options_(options) {
    qRegisterMetaType<VideoFrameDescriptor>("VideoFrameDescriptor");
}

FFmpegVideoDecoder::~FFmpegVideoDecoder() {
    {
        QMutexLocker lock(&mutex_);
        stopping_ = true;
        request_.reset();
        condition_.wakeOne();
    }
    wait();
}

void FFmpegVideoDecoder::setFrameAllocator(std::shared_ptr<FrameBufferAllocator> allocator) {
    QMutexLocker lock(&mutex_);
    allocator_ = std::move(allocator);
}

void FFmpegVideoDecoder::setResolution(DecodeResolutionPolicy resolution, bool playing) {
    QMutexLocker lock(&mutex_);
    const int scale = decodeScale(resolution);
    statistics_.switching = playing && (statistics_.switching || scale != scale_);
    atOnce_ = !playing;
    scale_ = scale;
}

void FFmpegVideoDecoder::startProcessing() {
    if (!isRunning()) {
        start();
    }
}

void FFmpegVideoDecoder::enqueueFrame(QString sourcePath, qint64 positionUs, quint64 generation,
                                      double speed) {
    QMutexLocker lock(&mutex_);
    request_ = Request{std::move(sourcePath), std::max<qint64>(0, positionUs), generation, speed};
    statistics_.idle = false;
    condition_.wakeOne();
}

void FFmpegVideoDecoder::prepareSource(QString sourcePath, qint64 positionUs) {
    if (sourcePath.isEmpty()) {
        return;
    }
    QMutexLocker lock(&mutex_);
    cut_ = Cut{std::move(sourcePath), std::max<qint64>(0, positionUs)};
    statistics_.idle = false;
    condition_.wakeOne();
}

void FFmpegVideoDecoder::discardQueuedFrames() {
    QMutexLocker lock(&mutex_);
    request_.reset();
}

FFmpegVideoDecoder::Statistics FFmpegVideoDecoder::statistics() const {
    QMutexLocker lock(&mutex_);
    return statistics_;
}

void FFmpegVideoDecoder::run() {
    Worker worker(*this);
    for (;;) {
        std::optional<Request> request;
        std::optional<Cut> cut;
        int scale = 1;
        bool atOnce = false;
        {
            const bool work = worker.hasIdleWork();
            QMutexLocker lock(&mutex_);
            worker.publishLevels(&statistics_);
            if (worker.scale() == scale_) {
                statistics_.switching = worker.switches();
            }
            if (work && !request_ && !cut_ && !stopping_ && !cutReady_ && worker.waitsForDrive()) {
                condition_.wait(&mutex_, DriveWaitMs); // a request wakes it at once
                continue;
            }
            while (!request_ && !cut_ && !stopping_ && !work && !cutReady_) {
                statistics_.idle = !worker.preparesCut();
                condition_.wait(&mutex_);
            }
            if (stopping_) {
                return;
            }
            cutReady_ = false; // looked at in every round
            // A request first; the cut waits for the next round.
            if (request_) {
                request.swap(request_);
                atOnce = std::exchange(atOnce_, false);
            } else {
                cut.swap(cut_);
            }
            scale = scale_;
        }
        if (request) {
            worker.setScale(scale);
            if (atOnce) {
                worker.dropOutdated();
            }
            worker.deliver(*request);
        } else if (cut) {
            worker.prepare(*cut);
        } else {
            worker.takeCut();
            worker.idleStep();
        }
    }
}
