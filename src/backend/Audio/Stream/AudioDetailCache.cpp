#include "AudioDetailCache.h"

#include "backend/Audio/Decode/AudioSourceReader.h"

#include <QMetaObject>

#include <algorithm>
#include <utility>

AudioDetailCache::AudioDetailCache(QObject* parent) : QObject(parent), worker_([this] { run(); }) {}

AudioDetailCache::~AudioDetailCache() {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_one();
    worker_.join();
}

AudioDetailCache::Block AudioDetailCache::find(const AudioSourceRef& source, qint64 index, int sampleRate) {
    const Key key{source, index, sampleRate};
    const auto found = std::find_if(blocks_.begin(), blocks_.end(), [&](const Entry& entry) { return entry.key == key; });
    if (found != blocks_.end()) {
        blocks_.splice(blocks_.begin(), blocks_, found);
        return found->block;
    }
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        for (const std::vector<Key>* keys : {&requests_, &underway_}) {
            if (std::find(keys->begin(), keys->end(), key) != keys->end()) {
                return nullptr;
            }
        }
        if (requests_.size() == MaximumRequests) {
            requests_.erase(requests_.begin());
        }
        requests_.push_back(key);
    }
    wake_.notify_one();
    return nullptr;
}

void AudioDetailCache::forget(const QString& path) {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        ++revision_;
    }
    for (auto entry = blocks_.begin(); entry != blocks_.end();) {
        if (entry->key.source.path == path) {
            bytes_ -= entry->block->bytes();
            entry = blocks_.erase(entry);
        } else {
            ++entry;
        }
    }
}

void AudioDetailCache::store(const Key& key, Block block, std::uint64_t revision) {
    bool outdated = false;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        underway_.erase(std::remove(underway_.begin(), underway_.end(), key), underway_.end());
        outdated = revision != revision_;
    }
    if (!outdated) { // else who still wants it asks again
        bytes_ += block->bytes();
        blocks_.push_front({key, std::move(block)});
    }
    while (bytes_ > MaximumBytes && blocks_.size() > 1) {
        bytes_ -= blocks_.back().block->bytes();
        blocks_.pop_back();
    }
    if (ready_) {
        ready_();
    }
}

void AudioDetailCache::run() {
    // Stays open: the next block is usually of the same file.
    AudioSourceReader reader;
    AudioSourceRef opened;
    std::uint64_t openedRevision = 0;
    std::vector<float> samples;
    while (true) {
        Key key;
        std::uint64_t revision = 0;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait(lock, [this] { return stopping_ || !requests_.empty(); });
            if (stopping_) {
                return;
            }
            key = requests_.back();
            requests_.pop_back();
            underway_.push_back(key);
            revision = revision_;
        }
        auto block = std::make_shared<AudioPeaks>();
        block->path = key.source.path;
        block->sampleRate = key.sampleRate;
        block->framesPerPeak = FramesPerPeak;
        block->firstFrame = key.index * BlockFrames;
        if (!reader.isOpen() || openedRevision != revision || opened != key.source || reader.sampleRate() != key.sampleRate) {
            reader.open(key.source, key.sampleRate, AudioSourceReader::ChannelMode::Native);
            opened = key.source;
            openedRevision = revision;
        }
        if (reader.isOpen() && (reader.position() == block->firstFrame || reader.seek(block->firstFrame))) {
            block->source = reader.channels();
            block->width = block->source.mono ? 1 : block->source.count;
            samples.resize(static_cast<std::size_t>(BlockFrames) * static_cast<std::size_t>(block->source.count));
            const int frames = reader.read(samples.data(), BlockFrames);
            block->values.reserve(static_cast<std::size_t>(BlockFrames / FramesPerPeak * block->width));
            block->append(samples.data(), frames, block->source.count);
        } else {
            block->error = reader.error();
            reader.close();
        }
        QMetaObject::invokeMethod(
            this, [this, key, revision, block = Block(std::move(block))] { store(key, block, revision); }, Qt::QueuedConnection);
    }
}
