#include "AudioPeakCache.h"

#include "backend/Audio/Decode/AudioSourceReader.h"

#include <QFileInfo>
#include <QMetaObject>

#include <algorithm>

AudioPeaks AudioPeakCache::analyse(const AudioSourceRef& source, int sampleRate,
                                   const std::atomic<bool>* cancel) {
    AudioPeaks result;
    result.path = source.path;
    result.sampleRate = sampleRate;
    AudioSourceReader reader;
    if (!reader.open(source, sampleRate, AudioSourceReader::ChannelMode::Native)) {
        result.error = reader.error();
        return result;
    }
    result.source = reader.channels();
    result.width = result.source.mono ? 1 : result.source.count;
    // A whole number of peaks per block: a peak never spans two blocks.
    constexpr int BlockFrames = AudioPeaks::FramesPerPeak * 64;
    std::vector<float> block(static_cast<std::size_t>(BlockFrames) * static_cast<std::size_t>(result.source.count));
    while (!reader.atEnd()) {
        if (cancel && cancel->load(std::memory_order_relaxed)) {
            result.error = QStringLiteral("cancelled");
            return result;
        }
        const int frames = reader.read(block.data(), BlockFrames);
        if (frames <= 0) {
            break;
        }
        result.append(block.data(), frames, result.source.count);
    }
    result.values.shrink_to_fit();
    if (!reader.error().isEmpty()) {
        result.error = reader.error();
    }
    return result;
}

AudioPeakCache::AudioPeakCache(QObject* parent)
    : QObject(parent), worker_([this] { run(); }) {}

AudioPeakCache::~AudioPeakCache() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
        pending_.clear();
        tickets_.clear();
        if (currentCancel_) {
            currentCancel_->store(true);
        }
    }
    wake_.notify_all();
    worker_.join();
}

int AudioPeakCache::addReadyHandler(ReadyHandler handler) {
    readyHandlers_.emplace_back(++nextHandlerId_, std::move(handler));
    return nextHandlerId_;
}

void AudioPeakCache::removeReadyHandler(int id) {
    readyHandlers_.erase(std::remove_if(readyHandlers_.begin(), readyHandlers_.end(),
                                        [id](const auto& entry) { return entry.first == id; }),
                         readyHandlers_.end());
}

void AudioPeakCache::report(const AudioSourceRef& source, const Result& peaks) {
    // A copy: a handler may add or remove handlers.
    const auto handlers = readyHandlers_;
    for (const auto& entry : handlers) {
        if (entry.second) {
            entry.second(source, peaks);
        }
    }
}

AudioPeakCache::FileStamp AudioPeakCache::stampOf(const AudioSourceRef& source) {
    const QFileInfo info(source.path);
    if (!info.exists()) {
        return {};
    }
    return {info.size(), info.lastModified()};
}

AudioPeakCache::Result AudioPeakCache::find(const AudioSourceRef& source) {
    const auto entry = cache_.find(source);
    if (entry == cache_.end()) {
        return nullptr;
    }
    const FileStamp stamp = stampOf(source);
    if (stamp.size != entry->fileSize || stamp.modified != entry->modified) {
        // The file changed (or is gone): regenerate.
        cachedBytes_ -= entry->peaks->bytes();
        cache_.erase(entry);
        return nullptr;
    }
    entry->lastUse = ++useCounter_;
    return entry->peaks;
}

void AudioPeakCache::request(const AudioSourceRef& source) {
    if (source.path.isEmpty()) {
        return;
    }
    if (const Result cached = find(source)) {
        report(source, cached);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (tickets_.contains(source)) {
            return;
        }
        tickets_.insert(source, ++nextTicket_);
        pending_.append(source);
    }
    wake_.notify_one();
}

void AudioPeakCache::cancel(const AudioSourceRef& source) {
    std::lock_guard<std::mutex> lock(mutex_);
    tickets_.remove(source);
    pending_.removeAll(source);
    if (current_ == source && currentCancel_) {
        currentCancel_->store(true);
    }
}

void AudioPeakCache::cancelAll() {
    std::lock_guard<std::mutex> lock(mutex_);
    tickets_.clear();
    pending_.clear();
    if (currentCancel_) {
        currentCancel_->store(true);
    }
}

void AudioPeakCache::clear() {
    cancelAll();
    cache_.clear();
    cachedBytes_ = 0;
}

bool AudioPeakCache::isIdle() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return tickets_.isEmpty();
}

std::size_t AudioPeakCache::cachedBytes() const {
    return cachedBytes_;
}

int AudioPeakCache::analysisCount() const noexcept {
    return analysisCount_.load();
}

void AudioPeakCache::store(const AudioSourceRef& source, const Result& peaks, const FileStamp& stamp) {
    if (const auto old = cache_.find(source); old != cache_.end()) {
        cachedBytes_ -= old->peaks->bytes();
        cache_.erase(old);
    }
    const std::size_t bytes = peaks->bytes();
    while (!cache_.isEmpty() && cachedBytes_ + bytes > MaximumBytes) {
        auto oldest = cache_.begin();
        for (auto entry = cache_.begin(); entry != cache_.end(); ++entry) {
            if (entry->lastUse < oldest->lastUse) {
                oldest = entry;
            }
        }
        cachedBytes_ -= oldest->peaks->bytes();
        cache_.erase(oldest);
    }
    cache_.insert(source, Entry{peaks, stamp.size, stamp.modified, ++useCounter_});
    cachedBytes_ += bytes;
}

void AudioPeakCache::run() {
    while (true) {
        AudioSourceRef source;
        quint64 ticket = 0;
        std::shared_ptr<std::atomic<bool>> cancelled;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait(lock, [this] { return stopping_ || !pending_.isEmpty(); });
            if (stopping_) {
                return;
            }
            source = pending_.takeFirst();
            ticket = tickets_.value(source);
            current_ = source;
            cancelled = std::make_shared<std::atomic<bool>>(false);
            currentCancel_ = cancelled;
        }
        // Stamped before reading: a file changed during the analysis is
        // stale at the next find() and analysed again.
        const FileStamp stamp = stampOf(source);
        auto peaks = std::make_shared<AudioPeaks>(analyse(source, AnalysisRate, cancelled.get()));
        ++analysisCount_;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            current_ = {};
            currentCancel_.reset();
            if (stopping_) {
                return;
            }
        }
        if (cancelled->load()) {
            continue;
        }
        QMetaObject::invokeMethod(
            this,
            [this, source, ticket, stamp, result = Result(std::move(peaks))] {
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (tickets_.value(source) != ticket) {
                        return;
                    }
                    tickets_.remove(source);
                }
                if (result->ok()) {
                    store(source, result, stamp);
                }
                report(source, result);
            },
            Qt::QueuedConnection);
    }
}
