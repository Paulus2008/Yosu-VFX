#include "AnalysisSource.h"

#include "backend/Concurrency/Parallel.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace {

// Pixels of a picture as a block of the MemoryTierManager.
struct ImageBlock final : FrameBufferBlock {
    explicit ImageBlock(QImage picture) : image(std::move(picture)) {
        data = const_cast<std::uint8_t*>(image.constBits());
        size = static_cast<std::size_t>(image.sizeInBytes());
    }
    QImage image;
};

} // namespace

QImage AnalysisSource::Entry::image() const {
    if (!block) {
        return direct;
    }
    TierBlock::Data data = block.tryAcquire();
    if (!data) {
        return {};
    }
    const std::uint8_t* pixels = data->data;
    auto* holder = new TierBlock::Data(std::move(data));
    return QImage(pixels, size.width(), size.height(), stride, format, [](void* held) { delete static_cast<TierBlock::Data*>(held); }, holder);
}

AnalysisSource::AnalysisSource(Factory create, std::function<void(bool)> ready, std::size_t cacheBytes,
                               std::shared_ptr<MemoryTierManager> memory)
    : create_(std::move(create)), ready_(std::move(ready)), capacity_(cacheBytes), memory_(std::move(memory)) {}

AnalysisSource::~AnalysisSource() {
    {
        const std::lock_guard lock(mutex_);
        stopping_ = true;
        wanted_.clear();
        ahead_.clear();
    }
    wake_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

bool AnalysisSource::isKnown(const QString& key) const {
    return index_.count(key) != 0 || failed_.count(key) != 0;
}

void AnalysisSource::startWorker() {
    if (!worker_.joinable()) {
        worker_ = std::thread([this] { work(); });
    }
}

AnalysisSource::Picture AnalysisSource::frame(const AnalysisRequest& request) {
    Picture result;
    {
        const std::lock_guard lock(mutex_);
        if (const auto entry = index_.find(request.key); entry != index_.end()) {
            entries_.splice(entries_.begin(), entries_, entry->second);
            if (QImage image = entries_.front().image(); !image.isNull()) {
                ++statistics_.cacheHits;
                return {State::Exact, std::move(image), {}};
            }
            // The worker waits for the drive and reports it.
        }
        if (const auto failure = failed_.find(request.key); failure != failed_.end()) {
            return {State::Failed, {}, failure->second};
        }
        if (request.key == running_) {
            runningWanted_ = true;
        } else {
            const auto same = std::find_if(wanted_.begin(), wanted_.end(), [&](const AnalysisRequest& other) {
                return other.stream == request.stream;
            });
            if (same != wanted_.end()) {
                *same = request;
            } else {
                if (wanted_.size() >= MaximumWanted) {
                    wanted_.erase(wanted_.begin());
                }
                wanted_.push_back(request);
            }
            startWorker();
        }
        std::int64_t nearest = HoldFrames + 1;
        for (const Entry& entry : entries_) {
            const std::int64_t distance = std::abs(entry.sourceFrame - request.sourceFrame);
            if (distance > 0 && distance < nearest && entry.stream == request.stream) {
                if (QImage image = entry.image(); !image.isNull()) {
                    nearest = distance;
                    result = {State::Held, std::move(image), {}};
                }
            }
        }
        if (result.state == State::Held) {
            ++statistics_.held;
        }
    }
    wake_.notify_one();
    return result;
}

void AnalysisSource::prefetch(std::vector<AnalysisRequest> requests) {
    {
        const std::lock_guard lock(mutex_);
        ahead_.clear();
        for (auto request = requests.rbegin(); request != requests.rend(); ++request) {
            if (request->key != running_ && !isKnown(request->key)) {
                ahead_.push_back(std::move(*request));
            }
        }
        if (ahead_.empty()) {
            return;
        }
        startWorker();
    }
    wake_.notify_one();
}

bool AnalysisSource::isSettled(const AnalysisRequest& request) const {
    const std::lock_guard lock(mutex_);
    return isKnown(request.key);
}

std::optional<AnalysisRequest> AnalysisSource::next(bool* wanted) {
    for (std::vector<AnalysisRequest>* jobs : {&wanted_, &ahead_}) {
        while (!jobs->empty()) {
            const auto job = jobs == &wanted_ ? jobs->begin() : std::prev(jobs->end());
            AnalysisRequest request = std::move(*job);
            jobs->erase(job);
            const bool wantedNow = jobs == &wanted_;
            if (!isKnown(request.key) || (wantedNow && index_.count(request.key) != 0)) {
                *wanted = wantedNow;
                return request;
            }
        }
    }
    return std::nullopt;
}

void AnalysisSource::work() {
    lowerThreadPriority(); // interface, playback and audio come first
    std::unique_ptr<FrameAnalysis> analysis; // lives and dies on this thread
    for (;;) {
        std::optional<AnalysisRequest> job;
        const Entry* spilled = nullptr;
        {
            std::unique_lock lock(mutex_);
            const auto work = [this] { return stopping_ || !wanted_.empty() || !ahead_.empty(); };
            if (analysis && !wake_.wait_for(lock, std::chrono::seconds(IdleSeconds), work)) {
                lock.unlock();
                analysis.reset(); // models and decoders; the cache stays
                lock.lock();
            }
            wake_.wait(lock, work);
            if (stopping_) {
                return;
            }
            job = next(&runningWanted_);
            if (!job) {
                continue;
            }
            running_ = job->key;
            if (const auto entry = index_.find(job->key); entry != index_.end()) {
                spilled = &*entry->second; // only this thread removes entries
            }
        }
        if (spilled) {
            const TierBlock::Data data = spilled->block.acquire();
            bool wanted = false;
            {
                const std::lock_guard lock(mutex_);
                running_.clear();
                wanted = runningWanted_;
                if (data || !spilled->block) {
                    ++statistics_.restored;
                } else {
                    remove(index_.find(job->key)->second); // lost: computed when asked again
                }
            }
            if (ready_) {
                ready_(wanted);
            }
            continue;
        }
        if (!analysis) {
            analysis = create_();
        }
        QString error;
        QImage image = analysis->run(*job, &error);
        bool wanted = false;
        {
            const std::lock_guard lock(mutex_);
            running_.clear();
            wanted = runningWanted_;
            if (image.isNull()) {
                // All of them: two failing nodes must not wake each other.
                if (failed_.size() >= MaximumFailures) {
                    failed_.clear();
                }
                failed_.emplace(job->key, error);
            } else {
                ++statistics_.computed;
                store(*job, std::move(image));
            }
            if (stopping_) {
                return;
            }
        }
        if (ready_) {
            ready_(wanted);
        }
    }
}

void AnalysisSource::store(const AnalysisRequest& request, QImage image) {
    Entry entry;
    entry.key = request.key;
    entry.stream = request.stream;
    entry.sourceFrame = request.sourceFrame;
    entry.bytes = static_cast<std::size_t>(image.sizeInBytes());
    entry.size = image.size();
    entry.format = image.format();
    entry.stride = image.bytesPerLine();
    if (memory_) {
        entry.block = memory_->put(std::make_shared<ImageBlock>(image), entry.bytes, nullptr);
    }
    if (!entry.block) {
        entry.direct = std::move(image);
    }
    statistics_.cachedBytes += entry.bytes;
    entries_.push_front(std::move(entry));
    index_.emplace(request.key, entries_.begin());
    while (statistics_.cachedBytes > capacity_ && entries_.size() > 1) {
        remove(std::prev(entries_.end()));
    }
}

void AnalysisSource::remove(Entries::iterator entry) {
    statistics_.cachedBytes -= entry->bytes;
    index_.erase(entry->key);
    entries_.erase(entry);
}

AnalysisSource::Statistics AnalysisSource::statistics() const {
    const std::lock_guard lock(mutex_);
    return statistics_;
}
